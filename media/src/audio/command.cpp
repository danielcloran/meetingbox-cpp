#include "audio/voice.hpp"

#include "graphics/graphics.hpp"
#include "graphics/timebox_timer.hpp"

#include <cctype>
#include <string>

namespace voice {
namespace {

std::string lower(std::string text) {
  for (char &c : text) {
    if (static_cast<unsigned char>(c) < 128) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  }
  return text;
}

}  // namespace

std::string parse_command(const std::string &transcript) {
  const std::string text = lower(transcript);
  if (text.find("start") != std::string::npos && text.find("timer") != std::string::npos) {
    return "start_timer";
  }
  if (text.find("red") != std::string::npos) return "show_red";
  if (text.find("green") != std::string::npos) return "show_green";
  if (text.find("stop") != std::string::npos) return "stop";
  return "none";
}

void paint_command(const std::string &command, graphics::GraphicsContext &strip) {
  if (command == "start_timer") {
    graphics::paint_timebox_timer(strip, 45000, 60000);
    return;
  }
  if (command == "show_red") {
    strip.clear(graphics::Pixel(0, 0, 0));
    strip.draw_rectangle(64, 0, 64, 64, graphics::Pixel(255, 0, 0));
    return;
  }
  if (command == "show_green") {
    strip.clear(graphics::Pixel(0, 0, 0));
    strip.draw_rectangle(64, 0, 64, 64, graphics::Pixel(0, 255, 0));
    return;
  }
  strip.clear(graphics::Pixel(8, 8, 8));
}

}  // namespace voice
