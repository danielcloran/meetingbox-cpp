#include "audio/voice.hpp"
#include "graphics/graphics.hpp"
#include "graphics/timebox_timer.hpp"

#include <iostream>
#include <string>

namespace {

int g_failures = 0;

void expect(bool cond, const std::string &message) {
  if (!cond) {
    std::cerr << "FAIL " << message << "\n";
    ++g_failures;
  } else {
    std::cerr << "ok " << message << "\n";
  }
}

voice::Paths test_paths() {
  voice::Paths paths;
  paths.melspec = voice::find_data_file("melspectrogram.onnx");
  paths.embedding = voice::find_data_file("embedding_model.onnx");
  paths.classifier = voice::find_data_file("hey_jarvis_v0.1.onnx");
  paths.whisper = voice::find_data_file("ggml-tiny-q8_0.bin");
  paths.tflite = voice::find_data_file("hey_jarvis.tflite");
  paths.tflite_json = voice::find_data_file("hey_jarvis.json");
  paths.tflite_so = voice::find_data_file("libtensorflowlite_c.so");
  return paths;
}

}  // namespace

int main() {
  const voice::Paths paths = test_paths();
  expect(!paths.classifier.empty(), "hey_jarvis onnx model is in runfiles");
  expect(!paths.tflite.empty() && !paths.tflite_so.empty(), "microWakeWord tflite runtime is in runfiles");
  expect(!paths.whisper.empty(), "whisper tiny q8 model is in runfiles");
  if (g_failures) return 1;

  const std::string positive = voice::find_data_file("hey_jarvis_start_timer_guy.wav");
  const std::string negative = voice::find_data_file("no_wake_hey_google_jenny.wav");
  const std::string red = voice::find_data_file("hey_jarvis_show_red_jenny.wav");
  expect(!positive.empty() && !negative.empty() && !red.empty(), "wav fixtures are in runfiles");
  if (g_failures) return 1;

  const voice::Result start = voice::run_wav(positive, paths);
  expect(start.error.empty(), "start timer pipeline error: " + start.error);
  expect(start.wake, "hey jarvis detected on the start-timer clip");
  expect(start.wake_engine == "microwakeword-hey_jarvis", "default wake engine is microWakeWord hey_jarvis");
  const voice::Result oww = voice::run_wav(positive, paths, "openwakeword");
  expect(oww.wake, "openWakeWord still accepts the same clip");
  expect(oww.wake_engine == "openwakeword-hey_jarvis_v0.1", "openwakeword flag selects the ONNX graphs");
  expect(start.command == "start_timer", "command is start_timer, transcript=\"" + start.transcript + "\"");

  const voice::Result show = voice::run_wav(red, paths);
  expect(show.wake, "hey jarvis detected on the show-red clip");
  expect(show.command == "show_red", "command is show_red, transcript=\"" + show.transcript + "\"");

  const voice::Result miss = voice::run_wav(negative, paths);
  expect(!miss.wake, "hey google is not hey jarvis");
  expect(miss.command == "none", "no command without the wake word");

  graphics::GraphicsContext idle(320, 64);
  idle.clear(graphics::Pixel(8, 8, 8));
  graphics::GraphicsContext shown(320, 64);
  voice::paint_command("start_timer", shown);
  int blue = 0;
  const auto &pixels = shown.get_pixels();
  for (const auto &p : pixels) {
    if (p.b > 40) ++blue;
  }
  expect(blue > 1000, "start_timer paints the meeting-timer blue field");
  expect(idle.get_pixels()[0].b < 20, "idle frame stays dim");

  std::cerr << (g_failures ? "FAILED\n" : "PASSED\n");
  return g_failures ? 1 : 0;
}
