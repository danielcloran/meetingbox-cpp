#include "audio/openwakeword.hpp"

#include "onnxruntime_cxx_api.h"

#include <algorithm>
#include <cmath>
#include <memory>
#include <stdexcept>

namespace voice {
namespace {

constexpr int kMelBins = 32;
constexpr int kEmbedDim = 96;
constexpr int kWindow = 76;
constexpr int kStep = 8;

std::vector<float> squeeze_mel(const float *data, const std::vector<int64_t> &shape) {
  // Reference: np.squeeze of (time, 1, frames, 32) or (1, 1, frames, 32).
  int64_t frames = 1;
  int64_t bins = kMelBins;
  if (shape.size() == 4) {
    frames = shape[2];
    bins = shape[3];
  } else if (shape.size() == 2) {
    frames = shape[0];
    bins = shape[1];
  } else if (shape.size() == 1) {
    frames = 1;
    bins = shape[0];
  }
  if (bins != kMelBins) {
    throw std::runtime_error("melspectrogram bins are not 32");
  }
  std::vector<float> out(static_cast<size_t>(frames) * kMelBins);
  if (shape.size() == 4) {
    const int64_t stride = shape[1] * shape[2] * shape[3];
    (void)stride;
    for (int64_t t = 0; t < frames; ++t) {
      const float *src = data + t * bins;
      // Layout (1, 1, frames, 32) is contiguous frames-major.
      std::copy(data + t * bins, data + (t + 1) * bins, out.begin() + t * bins);
      (void)src;
    }
  } else {
    std::copy(data, data + frames * bins, out.begin());
  }
  for (float &v : out) {
    v = v / 10.f + 2.f;
  }
  return out;
}

}  // namespace

struct HeyJarvisDetector::OrtState {
  Ort::Env env{ORT_LOGGING_LEVEL_ERROR, "timebox-oww"};
  Ort::SessionOptions options;
  std::unique_ptr<Ort::Session> mel;
  std::unique_ptr<Ort::Session> embed;
  std::unique_ptr<Ort::Session> cls;
  std::string cls_input;
  Ort::MemoryInfo mem = Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);
};

std::string HeyJarvisDetector::load(const std::string &melspec_path, const std::string &embedding_path,
                                    const std::string &classifier_path) {
  try {
    auto *st = new OrtState();
    st->options.SetIntraOpNumThreads(1);
    st->options.SetInterOpNumThreads(1);
    st->options.SetGraphOptimizationLevel(GraphOptimizationLevel::ORT_ENABLE_EXTENDED);
    st->mel = std::make_unique<Ort::Session>(st->env, melspec_path.c_str(), st->options);
    st->embed = std::make_unique<Ort::Session>(st->env, embedding_path.c_str(), st->options);
    st->cls = std::make_unique<Ort::Session>(st->env, classifier_path.c_str(), st->options);
    Ort::AllocatorWithDefaultOptions alloc;
    auto name = st->cls->GetInputNameAllocated(0, alloc);
    st->cls_input = name.get();
    ort_ = st;

    mel_.assign(static_cast<size_t>(kWindow) * kMelBins, 1.f);
    mel_rows_ = kWindow;
    std::vector<int16_t> zeros(160000, 0);
    features_ = embed_windows(nullptr, 0);
    // Match AudioFeatures.__init__: embeddings of 10 seconds of zeros.
    auto init_mel = melspec_of(zeros.data(), zeros.size());
    const int init_rows = static_cast<int>(init_mel.size() / kMelBins);
    features_ = embed_windows(init_mel.data(), init_rows);
    feature_rows_ = static_cast<int>(features_.size() / kEmbedDim);
    if (feature_rows_ > kFeatureMaxRows) {
      features_.erase(features_.begin(), features_.end() - static_cast<size_t>(kFeatureMaxRows) * kEmbedDim);
      feature_rows_ = kFeatureMaxRows;
    }
    return {};
  } catch (const std::exception &ex) {
    return std::string("openWakeWord load failed: ") + ex.what();
  }
}

std::vector<float> HeyJarvisDetector::melspec_of(const int16_t *samples, size_t n) const {
  std::vector<float> input(n);
  for (size_t i = 0; i < n; ++i) input[i] = static_cast<float>(samples[i]);
  const int64_t shape[2] = {1, static_cast<int64_t>(n)};
  Ort::Value tensor = Ort::Value::CreateTensor<float>(ort_->mem, input.data(), input.size(), shape, 2);
  const char *in_names[] = {"input"};
  const char *out_names[] = {"output"};
  auto out = ort_->mel->Run(Ort::RunOptions{nullptr}, in_names, &tensor, 1, out_names, 1);
  auto info = out[0].GetTensorTypeAndShapeInfo();
  return squeeze_mel(out[0].GetTensorData<float>(), info.GetShape());
}

std::vector<float> HeyJarvisDetector::embed_windows(const float *mel, int rows) const {
  if (mel == nullptr || rows < kWindow) return {};
  const int nwin = (rows - kWindow) / kStep + 1;
  std::vector<float> batch(static_cast<size_t>(nwin) * kWindow * kMelBins);
  for (int w = 0; w < nwin; ++w) {
    const float *src = mel + static_cast<size_t>(w * kStep) * kMelBins;
    std::copy(src, src + kWindow * kMelBins, batch.begin() + static_cast<size_t>(w) * kWindow * kMelBins);
  }
  const int64_t shape[4] = {nwin, kWindow, kMelBins, 1};
  Ort::Value tensor = Ort::Value::CreateTensor<float>(ort_->mem, batch.data(), batch.size(), shape, 4);
  const char *in_names[] = {"input_1"};
  const char *out_names[] = {"conv2d_19"};
  auto out = ort_->embed->Run(Ort::RunOptions{nullptr}, in_names, &tensor, 1, out_names, 1);
  const float *data = out[0].GetTensorData<float>();
  auto dims = out[0].GetTensorTypeAndShapeInfo().GetShape();
  int64_t count = 1;
  for (auto d : dims) count *= d;
  std::vector<float> flat(static_cast<size_t>(count));
  std::copy(data, data + count, flat.begin());
  // (N, 1, 1, 96) -> N rows of 96.
  if (count == static_cast<int64_t>(nwin) * kEmbedDim) return flat;
  std::vector<float> rows_out(static_cast<size_t>(nwin) * kEmbedDim);
  // Fall back to the last 96 values of each contiguous block if the layout differs.
  const int64_t stride = count / nwin;
  for (int i = 0; i < nwin; ++i) {
    std::copy(data + (i + 1) * stride - kEmbedDim, data + (i + 1) * stride,
              rows_out.begin() + static_cast<size_t>(i) * kEmbedDim);
  }
  return rows_out;
}

void HeyJarvisDetector::streaming_melspec(int n_samples) {
  const int take = n_samples + 160 * 3;
  const int have = static_cast<int>(raw_.size());
  const int use = std::min(have, take);
  auto spec = melspec_of(raw_.data() + (have - use), static_cast<size_t>(use));
  const int add_rows = static_cast<int>(spec.size() / kMelBins);
  mel_.insert(mel_.end(), spec.begin(), spec.end());
  mel_rows_ += add_rows;
  if (mel_rows_ > kMelMaxRows) {
    const int drop = mel_rows_ - kMelMaxRows;
    mel_.erase(mel_.begin(), mel_.begin() + static_cast<size_t>(drop) * kMelBins);
    mel_rows_ = kMelMaxRows;
  }
}

void HeyJarvisDetector::streaming_features(const int16_t *samples, size_t n) {
  raw_.insert(raw_.end(), samples, samples + n);
  if (raw_.size() > 160000) {
    raw_.erase(raw_.begin(), raw_.end() - 160000);
  }
  accumulated_ += static_cast<int>(n);
  if (accumulated_ < 1280) return;
  streaming_melspec(accumulated_);
  const int groups = accumulated_ / 1280;
  for (int i = groups - 1; i >= 0; --i) {
    int ndx = -kStep * i;
    if (ndx == 0) ndx = mel_rows_;
    const int start = ndx - kWindow;
    if (start < 0 || ndx > mel_rows_) continue;
    const float *window = mel_.data() + static_cast<size_t>(start) * kMelBins;
    auto emb = embed_windows(window, kWindow);
    if (emb.size() == kEmbedDim) {
      features_.insert(features_.end(), emb.begin(), emb.end());
      feature_rows_ += 1;
    }
  }
  accumulated_ = 0;
  if (feature_rows_ > kFeatureMaxRows) {
    const int drop = feature_rows_ - kFeatureMaxRows;
    features_.erase(features_.begin(), features_.begin() + static_cast<size_t>(drop) * kEmbedDim);
    feature_rows_ = kFeatureMaxRows;
  }
}

float HeyJarvisDetector::classify() const {
  if (feature_rows_ < kClassifierFrames) return 0.f;
  std::vector<float> input(static_cast<size_t>(kClassifierFrames) * kEmbedDim);
  const float *src = features_.data() + static_cast<size_t>(feature_rows_ - kClassifierFrames) * kEmbedDim;
  std::copy(src, src + input.size(), input.begin());
  const int64_t shape[3] = {1, kClassifierFrames, kEmbedDim};
  Ort::Value tensor = Ort::Value::CreateTensor<float>(ort_->mem, input.data(), input.size(), shape, 3);
  const char *in_names[] = {ort_->cls_input.c_str()};
  Ort::AllocatorWithDefaultOptions alloc;
  auto out_name = ort_->cls->GetOutputNameAllocated(0, alloc);
  const char *out_names[] = {out_name.get()};
  auto out = ort_->cls->Run(Ort::RunOptions{nullptr}, in_names, &tensor, 1, out_names, 1);
  return out[0].GetTensorData<float>()[0];
}

float HeyJarvisDetector::push_frame(const int16_t *samples, size_t n) {
  if (ort_ == nullptr || n == 0) return 0.f;
  streaming_features(samples, n);
  float score = classify();
  if (frames_scored_ < 5) score = 0.f;
  frames_scored_ += 1;
  return score;
}

int HeyJarvisDetector::detect(const int16_t *samples, size_t n, size_t &sample_at, float threshold) {
  sample_at = 0;
  constexpr size_t kFrame = 1280;
  for (size_t i = 0; i + kFrame <= n; i += kFrame) {
    const float score = push_frame(samples + i, kFrame);
    if (score >= threshold) {
      sample_at = i;
      return 1;
    }
  }
  return 0;
}

}  // namespace voice
