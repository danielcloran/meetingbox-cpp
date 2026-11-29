#ifndef TIMEBOX_OPENWAKEWORD_HPP
#define TIMEBOX_OPENWAKEWORD_HPP

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

// Apache-2.0 openWakeWord 0.4.0 "hey_jarvis" streaming detector.
// The mel, embedding, and classifier graphs are the upstream ONNX models.
// Scores follow the reference library's 1280-sample frames, including the
// five-frame warmup that the reference forces to zero.
namespace voice {

class HeyJarvisDetector {
 public:
  // Returns an empty string on success, otherwise the reason the models
  // could not be loaded. Does not read or log any access key.
  std::string load(const std::string &melspec_path, const std::string &embedding_path,
                   const std::string &classifier_path);

  // Feed one 16 kHz mono s16 frame. n must be 1280 (80 ms), matching
  // openwakeword.Model.predict. Returns the post-warmup score in [0, 1].
  float push_frame(const int16_t *samples, size_t n);

  // First frame whose score is >= threshold, or -1. sample_at is the
  // start of that 1280-sample frame in the stream.
  int detect(const int16_t *samples, size_t n, size_t &sample_at, float threshold = 0.5f);

  const char *name() const { return "openwakeword-hey_jarvis_v0.1"; }
  const char *phrase() const { return "hey jarvis"; }

 private:
  struct OrtState;
  OrtState *ort_ = nullptr;
  std::vector<float> mel_;       // rows * 32, starts as 76 ones
  int mel_rows_ = 76;
  std::vector<float> features_;  // rows * 96
  int feature_rows_ = 0;
  std::vector<int16_t> raw_;
  int accumulated_ = 0;
  int frames_scored_ = 0;
  static constexpr int kMelMaxRows = 970;
  static constexpr int kFeatureMaxRows = 120;
  static constexpr int kClassifierFrames = 16;

  void streaming_melspec(int n_samples);
  void streaming_features(const int16_t *samples, size_t n);
  std::vector<float> melspec_of(const int16_t *samples, size_t n) const;
  std::vector<float> embed_windows(const float *mel, int rows) const;
  float classify() const;
};

}  // namespace voice

#endif
