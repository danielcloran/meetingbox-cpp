#include "audio/microwakeword.hpp"

#include <dlfcn.h>

#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <fstream>
#include <sstream>
#include <vector>

extern "C" {
#include "tensorflow/lite/experimental/microfrontend/lib/frontend.h"
#include "tensorflow/lite/experimental/microfrontend/lib/frontend_util.h"
}

namespace voice {
namespace {

constexpr int kSampleRate = 16000;
constexpr int kChunk = 160;  // 10 ms, MicroWakeWordFeatures
constexpr float kFloatScale = 0.0390625f;

float json_number(const std::string &text, const char *key, float fallback) {
  const std::string needle = std::string("\"") + key + "\"";
  const size_t at = text.find(needle);
  if (at == std::string::npos) return fallback;
  const size_t colon = text.find(':', at + needle.size());
  if (colon == std::string::npos) return fallback;
  return std::strtof(text.c_str() + colon + 1, nullptr);
}

// numpy.round is half-to-even. The quantized features sit on that rounding.
int round_half_even(float value) {
  const float floor = std::floor(value);
  const float diff = value - floor;
  if (diff > 0.5f) return static_cast<int>(floor) + 1;
  if (diff < 0.5f) return static_cast<int>(floor);
  const int base = static_cast<int>(floor);
  if ((base & 1) == 0) return base;
  return base + 1;
}

using ModelCreate = void *(*)(const char *);
using ModelDelete = void (*)(void *);
using InterpCreate = void *(*)(void *, void *);
using InterpDelete = void (*)(void *);
using StatusFn = int (*)(void *);
using TensorFn = void *(*)(void *, int);
using DimFn = int (*)(void *, int);
using NumDimsFn = int (*)(void *);
using TypeFn = int (*)(void *);
using ByteSizeFn = size_t (*)(void *);
struct Quant {
  float scale;
  int32_t zero_point;
};
using QuantFn = Quant (*)(void *);
using CopyFrom = int (*)(void *, const void *, size_t);
using CopyTo = int (*)(void *, void *, size_t);

struct Api {
  void *so = nullptr;
  ModelCreate model_create = nullptr;
  ModelDelete model_delete = nullptr;
  InterpCreate interp_create = nullptr;
  InterpDelete interp_delete = nullptr;
  StatusFn allocate = nullptr;
  StatusFn invoke = nullptr;
  TensorFn input = nullptr;
  TensorFn output = nullptr;
  DimFn dim = nullptr;
  TypeFn type = nullptr;
  ByteSizeFn bytes = nullptr;
  QuantFn quant = nullptr;
  CopyFrom copy_from = nullptr;
  CopyTo copy_to = nullptr;
};

template <typename T>
bool bind(void *so, const char *name, T &out) {
  out = reinterpret_cast<T>(dlsym(so, name));
  return out != nullptr;
}

}  // namespace

struct MicroHeyJarvis::State {
  Api api;
  void *model = nullptr;
  void *interp = nullptr;
  void *input = nullptr;
  void *output = nullptr;
  int stride = 3;
  float in_scale = 1;
  int in_zp = 0;
  float out_scale = 1;
  int out_zp = 0;
  bool in_int8 = true;
  bool out_uint8 = true;
  FrontendState frontend{};
  bool frontend_ready = false;
  std::vector<int16_t> pending;
  std::vector<float> features;
  std::deque<float> scores;
};

MicroHeyJarvis::~MicroHeyJarvis() {
  if (state_ == nullptr) return;
  if (state_->frontend_ready) FrontendFreeStateContents(&state_->frontend);
  if (state_->interp != nullptr) state_->api.interp_delete(state_->interp);
  if (state_->model != nullptr) state_->api.model_delete(state_->model);
  if (state_->api.so != nullptr) dlclose(state_->api.so);
  delete state_;
  state_ = nullptr;
}

std::string MicroHeyJarvis::load(const std::string &model_path, const std::string &json_path,
                                 const std::string &tflite_so) {
  if (state_ != nullptr) return "microwakeword already loaded";
  std::ifstream json_in(json_path);
  if (!json_in) return "cannot read " + json_path;
  std::stringstream json_buf;
  json_buf << json_in.rdbuf();
  const std::string json = json_buf.str();
  cutoff_ = json_number(json, "probability_cutoff", 0.97f);
  window_ = static_cast<int>(json_number(json, "sliding_window_size", 5));
  if (window_ < 1) window_ = 1;

  state_ = new State();
  state_->api.so = dlopen(tflite_so.c_str(), RTLD_NOW | RTLD_LOCAL);
  if (state_->api.so == nullptr) {
    const std::string why = dlerror() != nullptr ? dlerror() : "dlopen failed";
    delete state_;
    state_ = nullptr;
    return "tflite runtime: " + why;
  }
  Api &api = state_->api;
  const bool ok = bind(api.so, "TfLiteModelCreateFromFile", api.model_create) &&
                  bind(api.so, "TfLiteModelDelete", api.model_delete) &&
                  bind(api.so, "TfLiteInterpreterCreate", api.interp_create) &&
                  bind(api.so, "TfLiteInterpreterDelete", api.interp_delete) &&
                  bind(api.so, "TfLiteInterpreterAllocateTensors", api.allocate) &&
                  bind(api.so, "TfLiteInterpreterInvoke", api.invoke) &&
                  bind(api.so, "TfLiteInterpreterGetInputTensor", api.input) &&
                  bind(api.so, "TfLiteInterpreterGetOutputTensor", api.output) &&
                  bind(api.so, "TfLiteTensorDim", api.dim) &&
                  bind(api.so, "TfLiteTensorType", api.type) &&
                  bind(api.so, "TfLiteTensorByteSize", api.bytes) &&
                  bind(api.so, "TfLiteTensorQuantizationParams", api.quant) &&
                  bind(api.so, "TfLiteTensorCopyFromBuffer", api.copy_from) &&
                  bind(api.so, "TfLiteTensorCopyToBuffer", api.copy_to);
  if (!ok) {
    dlclose(api.so);
    delete state_;
    state_ = nullptr;
    return "tflite runtime is missing a C API symbol";
  }
  state_->model = api.model_create(model_path.c_str());
  if (state_->model == nullptr) {
    dlclose(api.so);
    delete state_;
    state_ = nullptr;
    return "cannot load " + model_path;
  }
  state_->interp = api.interp_create(state_->model, nullptr);
  if (state_->interp == nullptr || api.allocate(state_->interp) != 0) {
    if (state_->interp != nullptr) api.interp_delete(state_->interp);
    api.model_delete(state_->model);
    dlclose(api.so);
    delete state_;
    state_ = nullptr;
    return "tflite interpreter failed to allocate";
  }
  state_->input = api.input(state_->interp, 0);
  state_->output = api.output(state_->interp, 0);
  state_->stride = api.dim(state_->input, 1);
  if (state_->stride < 1) state_->stride = 1;
  const Quant in_q = api.quant(state_->input);
  const Quant out_q = api.quant(state_->output);
  state_->in_scale = in_q.scale == 0 ? 1.f : in_q.scale;
  state_->in_zp = in_q.zero_point;
  state_->out_scale = out_q.scale;
  state_->out_zp = out_q.zero_point;
  // kTfLiteUInt8 == 3, kTfLiteInt8 == 9.
  state_->in_int8 = api.type(state_->input) == 9;
  state_->out_uint8 = api.type(state_->output) == 3;

  FrontendConfig cfg;
  cfg.window.size_ms = 30;
  cfg.window.step_size_ms = 10;
  cfg.filterbank.num_channels = 40;
  cfg.filterbank.lower_band_limit = 125.0f;
  cfg.filterbank.upper_band_limit = 7500.0f;
  cfg.noise_reduction.smoothing_bits = 10;
  cfg.noise_reduction.even_smoothing = 0.025f;
  cfg.noise_reduction.odd_smoothing = 0.06f;
  cfg.noise_reduction.min_signal_remaining = 0.05f;
  cfg.pcan_gain_control.enable_pcan = 1;
  cfg.pcan_gain_control.strength = 0.95f;
  cfg.pcan_gain_control.offset = 80.0f;
  cfg.pcan_gain_control.gain_bits = 21;
  cfg.log_scale.enable_log = 1;
  cfg.log_scale.scale_shift = 6;
  if (!FrontendPopulateState(&cfg, &state_->frontend, kSampleRate)) {
    api.interp_delete(state_->interp);
    api.model_delete(state_->model);
    dlclose(api.so);
    delete state_;
    state_ = nullptr;
    return "micro frontend failed to initialise";
  }
  state_->frontend_ready = true;
  return {};
}

int MicroHeyJarvis::detect(const int16_t *samples, size_t n, size_t &sample_at) {
  sample_at = 0;
  if (state_ == nullptr || samples == nullptr) return -1;
  State &st = *state_;
  st.pending.assign(samples, samples + n);
  size_t offset = 0;
  while (st.pending.size() - offset >= static_cast<size_t>(kChunk)) {
    size_t read = 0;
    const FrontendOutput out = FrontendProcessSamples(
        &st.frontend, st.pending.data() + offset, static_cast<size_t>(kChunk), &read);
    if (read == 0) break;
    const size_t chunk_at = offset;
    offset += read;
    if (out.size == 0 || out.values == nullptr) continue;
    for (size_t i = 0; i < out.size; ++i) {
      st.features.push_back(static_cast<float>(out.values[i]) * kFloatScale);
    }
    if (static_cast<int>(st.features.size()) < st.stride * static_cast<int>(out.size)) continue;
    // One new feature row per yield. The model wants `stride` rows.
    const int bins = static_cast<int>(out.size);
    const int rows = static_cast<int>(st.features.size()) / bins;
    if (rows < st.stride) continue;
    std::vector<int8_t> quant(static_cast<size_t>(st.stride) * static_cast<size_t>(bins));
    const int start_row = rows - st.stride;
    for (int r = 0; r < st.stride; ++r) {
      for (int b = 0; b < bins; ++b) {
        const float v = st.features[static_cast<size_t>((start_row + r) * bins + b)];
        int q = round_half_even(v / st.in_scale + static_cast<float>(st.in_zp));
        if (st.in_int8) {
          if (q > 127) q = 127;
          if (q < -128) q = -128;
        } else {
          if (q > 255) q = 255;
          if (q < 0) q = 0;
        }
        quant[static_cast<size_t>(r * bins + b)] = static_cast<int8_t>(q);
      }
    }
    // Python clears the feature list after each stride, it does not roll.
    st.features.clear();
    if (st.api.copy_from(st.input, quant.data(), quant.size()) != 0) continue;
    if (st.api.invoke(st.interp) != 0) continue;
    uint8_t raw = 0;
    if (st.api.copy_to(st.output, &raw, 1) != 0) continue;
    float prob = 0;
    if (st.out_uint8) {
      prob = (static_cast<float>(raw) - static_cast<float>(st.out_zp)) * st.out_scale;
    } else {
      prob = (static_cast<float>(static_cast<int8_t>(raw)) - static_cast<float>(st.out_zp)) * st.out_scale;
    }
    st.scores.push_back(prob);
    while (static_cast<int>(st.scores.size()) > window_) st.scores.pop_front();
    if (static_cast<int>(st.scores.size()) < window_) continue;
    float mean = 0;
    for (float s : st.scores) mean += s;
    mean /= static_cast<float>(st.scores.size());
    if (mean >= cutoff_) {
      sample_at = chunk_at;
      return 1;
    }
  }
  return -1;
}

const char *default_wake_engine() { return "microwakeword"; }

}  // namespace voice
