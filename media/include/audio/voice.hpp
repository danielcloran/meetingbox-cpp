#ifndef TIMEBOX_VOICE_HPP
#define TIMEBOX_VOICE_HPP

#include <cstdint>
#include <string>
#include <vector>

namespace graphics {
class GraphicsContext;
}

namespace voice {

struct Paths {
  std::string melspec;
  std::string embedding;
  std::string classifier;
  std::string whisper;
  std::string tflite;
  std::string tflite_json;
  std::string tflite_so;
};

// microwakeword when the fixture accepts match openWakeWord. Override with
// --wake=openwakeword.
const char *default_wake_engine();

struct Result {
  std::string mic = "file";
  std::string wake_engine;
  std::string wake_phrase = "hey jarvis";
  bool wake = false;
  double wake_s = -1;
  std::string transcript;
  // start_timer, show_red, show_green, stop, or none
  std::string command = "none";
  std::string error;
};

// 16 kHz mono PCM WAV. Empty string on success.
std::string read_wav_s16(const std::string &path, std::vector<int16_t> &samples);

// Wake word, then whisper.cpp tiny on the audio after the hit.
// engine is "microwakeword", "openwakeword", or empty for the default.
// No injected wake word.
Result run_pcm(const int16_t *samples, size_t n, const Paths &paths,
               const std::string &engine = "");
Result run_wav(const std::string &path, const Paths &paths, const std::string &engine = "");

std::string parse_command(const std::string &transcript);

// First file under the Bazel runfiles tree whose basename is `name`.
std::string find_data_file(const std::string &name);

// Meeting-timer paint for start_timer, a red front panel for show_red,
// a green front panel for show_green, and a dim strip for stop / none.
void paint_command(const std::string &command, graphics::GraphicsContext &strip);

}  // namespace voice

#endif
