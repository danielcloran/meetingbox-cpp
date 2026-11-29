#include "whisper.h"

#include <cmath>
#include <string>
#include <vector>

namespace voice {
namespace {

void silent_log(enum ggml_log_level, const char *, void *) {}

std::string transcribe_pcm(const std::string &model, const int16_t *samples, size_t n) {
  whisper_log_set(silent_log, nullptr);
  whisper_context_params cparams = whisper_context_default_params();
  cparams.use_gpu = false;
  whisper_context *ctx = whisper_init_from_file_with_params(model.c_str(), cparams);
  if (ctx == nullptr) return {};
  std::vector<float> pcm(n);
  for (size_t i = 0; i < n; ++i) pcm[i] = static_cast<float>(samples[i]) / 32768.f;
  whisper_full_params wparams = whisper_full_default_params(WHISPER_SAMPLING_GREEDY);
  wparams.print_progress = false;
  wparams.print_realtime = false;
  wparams.print_timestamps = false;
  wparams.print_special = false;
  wparams.no_timestamps = true;
  wparams.language = "en";
  wparams.n_threads = 2;
  wparams.suppress_blank = true;
  const int rc = whisper_full(ctx, wparams, pcm.data(), static_cast<int>(pcm.size()));
  std::string text;
  if (rc == 0) {
    const int segments = whisper_full_n_segments(ctx);
    for (int i = 0; i < segments; ++i) {
      const char *seg = whisper_full_get_segment_text(ctx, i);
      if (seg == nullptr) continue;
      if (!text.empty()) text.push_back(' ');
      text += seg;
    }
  }
  whisper_free(ctx);
  return text;
}

}  // namespace

std::string whisper_transcribe(const std::string &model, const int16_t *samples, size_t n) {
  return transcribe_pcm(model, samples, n);
}

}  // namespace voice
