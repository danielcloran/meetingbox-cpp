#include "graphics/graphics.hpp"
#include "graphics/renderer.hpp"

#include "led-matrix.h"

#include <chrono>
#include <iostream>
#include <string>
#include <thread>

extern rgb_matrix::RGBMatrix *canvas;

namespace graphics {
namespace {
std::string present_mode = "check";
}

std::unique_ptr<GraphicsContext> context_;
std::atomic<bool> quit_{false};

void request_present(const std::string &mode) { present_mode = mode; }

void hub75_anchor() {
  // Taking the address keeps Renderer::initialize, and the FM6126A option
  // strings inside it, in this binary. check mode does not call it.
  auto init = &::Renderer::initialize;
  auto stop = &::Renderer::quit;
  if (init == nullptr || stop == nullptr) {
    std::cerr << "hub75_renderer=missing\n";
  }
}

bool hub75_device_open() { return canvas != nullptr; }

void hub75_blit(const GraphicsContext &strip) {
  if (canvas == nullptr) return;
  const auto &pixels = strip.get_pixels();
  const int w = strip.get_width();
  const int h = strip.get_height();
  for (int y = 0; y < h; ++y) {
    for (int x = 0; x < w; ++x) {
      const Pixel &p = pixels[static_cast<size_t>(y) * w + x];
      canvas->SetPixel(x, y, p.r, p.g, p.b);
    }
  }
}

void initialize() {
  context_ = std::make_unique<GraphicsContext>(LED_WIDTH, LED_HEIGHT);
  std::cerr << "present=hub75 driver=rpi-rgb-led-matrix mode=" << present_mode << std::endl;
  hub75_anchor();
  if (present_mode == "check") {
    std::cerr << "hub75_device=closed\n";
    return;
  }
  ::Renderer::initialize();
  std::cerr << "hub75_device=" << (canvas != nullptr ? "open" : "closed") << std::endl;
}

void loop() {
  if (!context_) return;
  while (!quit_) {
    hub75_blit(*context_);
    std::this_thread::sleep_for(std::chrono::milliseconds(33));
  }
}

void quit() {
  quit_ = true;
  if (canvas != nullptr) {
    ::Renderer::quit();
  }
}

void display_message(const std::string &message) {
  if (!context_) return;
  context_->clear();
  context_->draw_text(message, 10, 10, Pixel(255, 255, 255));
}

void display_loading() {
  if (!context_) return;
  context_->clear();
  context_->draw_text("Loading...", 10, 10, Pixel(0, 255, 0));
}

void display_timer(int minutes, int seconds) {
  if (!context_) return;
  context_->clear();
  const std::string time_str = std::to_string(minutes) + ":" + (seconds < 10 ? "0" : "") +
                               std::to_string(seconds);
  context_->draw_text(time_str, 15, 30, Pixel(0, 255, 0));
}

}  // namespace graphics
