#include "graphics/graphics.hpp"

#ifndef TIMEBOX_HUB75
#error //src:pi_meetingbox must be built with --config=pi so the HUB75 driver is selected
#endif

#include <chrono>
#include <iostream>
#include <string>
#include <thread>

namespace {

std::string flag_value(int argc, char **argv, const std::string &key, const std::string &fallback) {
  const std::string prefix = key + "=";
  for (int i = 1; i < argc; ++i) {
    const std::string arg = argv[i];
    if (arg.rfind(prefix, 0) == 0) return arg.substr(prefix.size());
  }
  return fallback;
}

}  // namespace

int main(int argc, char **argv) {
  const std::string present = flag_value(argc, argv, "--present", "check");
  graphics::request_present(present);
  graphics::initialize();
  if (present == "pattern" || present == "hub75") {
    if (!graphics::hub75_device_open()) {
      std::cerr << "hub75_pattern=not_opened\n";
      return 1;
    }
    graphics::GraphicsContext strip(320, 64);
    graphics::paint_graphics_test_pattern(strip);
    graphics::hub75_blit(strip);
    std::cerr << "hub75_pattern=FM6126A chain=2 parallel=3\n";
    std::this_thread::sleep_for(std::chrono::seconds(8));
  }
  graphics::quit();
  return 0;
}
