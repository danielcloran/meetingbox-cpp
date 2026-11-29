#include "audio/voice.hpp"
#include "graphics/graphics.hpp"

#include <cstdlib>
#include <iostream>
#include <string>

namespace {

voice::Paths paths_from_runfiles() {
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

std::string flag_value(int argc, char **argv, const std::string &key) {
  const std::string prefix = key + "=";
  for (int i = 1; i < argc; ++i) {
    const std::string arg = argv[i];
    if (arg.rfind(prefix, 0) == 0) return arg.substr(prefix.size());
  }
  return {};
}

}  // namespace

int main(int argc, char **argv) {
  const std::string mic = flag_value(argc, argv, "--mic");
  const std::string frames = flag_value(argc, argv, "--frames");
  const std::string wake_flag = flag_value(argc, argv, "--wake");
#ifdef TIMEBOX_HUB75
  graphics::request_present("hub75");
  graphics::initialize();
#endif
  if (mic.rfind("file:", 0) != 0) {
    std::cerr << "usage: voice_path --mic=file:CLIP.wav [--frames=DIR] [--wake=microwakeword|openwakeword]\n"
              << "The default wake engine is microwakeword. --wake=openwakeword selects the ONNX graphs.\n"
              << "Live ALSA is arecord into this file driver. See scripts/pi_bringup.sh.\n";
    return mic.empty() ? 2 : 2;
  }
  const std::string wav = mic.substr(5);
  voice::Paths paths = paths_from_runfiles();
  if (paths.melspec.empty() || paths.embedding.empty() || paths.classifier.empty() || paths.whisper.empty() ||
      paths.tflite.empty() || paths.tflite_json.empty() || paths.tflite_so.empty()) {
    std::cerr << "missing model in runfiles"
              << " melspec=" << paths.melspec
              << " embedding=" << paths.embedding
              << " classifier=" << paths.classifier
              << " whisper=" << paths.whisper
              << " tflite=" << paths.tflite
              << " tflite_so=" << paths.tflite_so << "\n";
    return 1;
  }

  graphics::GraphicsContext idle(320, 64);
  idle.clear(graphics::Pixel(8, 8, 8));
  graphics::GraphicsContext shown(320, 64);

  const voice::Result result = voice::run_wav(wav, paths, wake_flag);
  if (!result.error.empty()) {
    std::cerr << "voice_error=" << result.error << "\n";
    return 1;
  }
  voice::paint_command(result.command, shown);
  std::cerr << "mic=file wake=" << (result.wake ? "hit" : "miss")
            << " command=" << result.command << "\n";

  if (!frames.empty()) {
#ifndef TIMEBOX_HUB75
    std::string error;
    graphics::GraphicsContext box(graphics::kBoxWidth, graphics::kBoxHeight);
    if (!graphics::capture_painted_box(idle, box, error) || !box.save_to_ppm(frames + "/idle.ppm")) {
      std::cerr << "idle capture failed: " << error << "\n";
      return 1;
    }
    if (!graphics::capture_painted_box(shown, box, error) || !box.save_to_ppm(frames + "/command.ppm")) {
      std::cerr << "command capture failed: " << error << "\n";
      return 1;
    }
    std::cerr << "frames=" << frames << " renderer=sdl\n";
#else
    idle.save_to_ppm(frames + "/idle.ppm");
    shown.save_to_ppm(frames + "/command.ppm");
    std::cerr << "frames=" << frames << " renderer=hub75\n";
#endif
  }
#ifdef TIMEBOX_HUB75
  if (graphics::hub75_device_open()) {
    graphics::hub75_blit(shown);
    std::cerr << "hub75_blit=command\n";
  }
  graphics::quit();
#endif
  return result.command == "none" && result.wake == false ? 0 : (result.command == "none" ? 3 : 0);
}
