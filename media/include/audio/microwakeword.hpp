#ifndef TIMEBOX_MICROWAKEWORD_HPP
#define TIMEBOX_MICROWAKEWORD_HPP

#include <cstddef>
#include <cstdint>
#include <string>

// Apache-2.0 microWakeWord "hey_jarvis" (Kevin Ahrendt), TFLite C runtime.
// The frontend is the TFLite Micro frontend pymicro-features 2.0.2 builds,
// with that package's window, filterbank, PCAN, and log settings. Scores
// follow MicroWakeWord.process_streaming_prob: stride from the model, a
// sliding mean, and the cutoff in hey_jarvis.json (0.97).
namespace voice {

class MicroHeyJarvis {
 public:
  MicroHeyJarvis() = default;
  ~MicroHeyJarvis();
  MicroHeyJarvis(const MicroHeyJarvis &) = delete;
  MicroHeyJarvis &operator=(const MicroHeyJarvis &) = delete;

  // Empty string on success. Does not read or log any access key.
  std::string load(const std::string &model_path, const std::string &json_path,
                   const std::string &tflite_so);

  // First chunk whose sliding score is >= the model cutoff, or -1.
  // sample_at is the start of that 10 ms chunk in the stream.
  int detect(const int16_t *samples, size_t n, size_t &sample_at);

  const char *name() const { return "microwakeword-hey_jarvis"; }
  const char *phrase() const { return "hey jarvis"; }
  float cutoff() const { return cutoff_; }

 private:
  struct State;
  State *state_ = nullptr;
  float cutoff_ = 0.97f;
  int window_ = 5;
};

}  // namespace voice

#endif
