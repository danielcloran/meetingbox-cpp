#include "audio/voice.hpp"
#include "audio/microwakeword.hpp"
#include "audio/openwakeword.hpp"
#include "audio/stt_whisper.hpp"

#include <iostream>

namespace voice {

Result run_pcm(const int16_t *samples, size_t n, const Paths &paths, const std::string &engine) {
  Result result;
  const std::string which = engine.empty() ? default_wake_engine() : engine;
  size_t at = 0;
  if (which == "openwakeword") {
    HeyJarvisDetector wake;
    const std::string load_error = wake.load(paths.melspec, paths.embedding, paths.classifier);
    if (!load_error.empty()) {
      result.error = load_error;
      return result;
    }
    result.wake_engine = wake.name();
    result.wake_phrase = wake.phrase();
    result.wake = wake.detect(samples, n, at) == 1;
  } else if (which == "microwakeword") {
    MicroHeyJarvis wake;
    const std::string load_error = wake.load(paths.tflite, paths.tflite_json, paths.tflite_so);
    if (!load_error.empty()) {
      result.error = load_error;
      return result;
    }
    result.wake_engine = wake.name();
    result.wake_phrase = wake.phrase();
    result.wake = wake.detect(samples, n, at) == 1;
  } else {
    result.error = "unknown wake engine " + which;
    return result;
  }
  if (!result.wake) {
    result.command = "none";
    std::cerr << "wake=miss engine=" << result.wake_engine << " phrase=\"" << result.wake_phrase << "\"\n";
    return result;
  }
  result.wake_s = static_cast<double>(at) / 16000.0;
  std::cerr << "wake=hit engine=" << result.wake_engine << " phrase=\"" << result.wake_phrase
            << "\" t_s=" << result.wake_s << "\n";
  if (at >= n) {
    result.error = "wake hit at end of audio";
    return result;
  }
  result.transcript = whisper_transcribe(paths.whisper, samples + at, n - at);
  // Trim a single leading space whisper sometimes emits.
  while (!result.transcript.empty() && result.transcript.front() == ' ') result.transcript.erase(result.transcript.begin());
  result.command = parse_command(result.transcript);
  std::cerr << "stt=whisper.cpp model=tiny-q8_0 transcript=\"" << result.transcript
            << "\" command=" << result.command << "\n";
  return result;
}

Result run_wav(const std::string &path, const Paths &paths, const std::string &engine) {
  std::vector<int16_t> samples;
  const std::string err = read_wav_s16(path, samples);
  if (!err.empty()) {
    Result result;
    result.error = err;
    return result;
  }
  std::cerr << "mic=file path=" << path << " samples=" << samples.size() << "\n";
  Result result = run_pcm(samples.data(), samples.size(), paths, engine);
  result.mic = "file";
  return result;
}

}  // namespace voice
