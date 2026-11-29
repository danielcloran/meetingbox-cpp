#include "timebox/base64.hpp"
#include "timebox/font8x16.hpp"
#include "timebox/host.hpp"
#include "timebox/mcp.hpp"

#include "json/json.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cstring>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

namespace {

int g_failures = 0;

void expect(bool cond, const std::string &message) {
  if (!cond) {
    std::cerr << "FAIL " << message << "\n";
    ++g_failures;
  }
}

std::string dump(const Json::Value &value) {
  Json::StreamWriterBuilder builder;
  builder["indentation"] = "";
  std::string text = Json::writeString(builder, value);
  while (!text.empty() && (text.back() == '\n' || text.back() == '\r'))
    text.pop_back();
  return text;
}

bool parse_json(const std::string &text, Json::Value &root) {
  Json::CharReaderBuilder builder;
  const std::unique_ptr<Json::CharReader> reader(builder.newCharReader());
  std::string error;
  return reader->parse(text.data(), text.data() + text.size(), &root, &error);
}

struct ToolResult {
  bool is_error = false;
  std::string error;
  Json::Value payload;
};

ToolResult call_tool(TimeboxHost &host, const std::string &name, const Json::Value &args) {
  Json::Value request;
  request["jsonrpc"] = "2.0";
  request["id"] = 7;
  request["method"] = "tools/call";
  request["params"]["name"] = name;
  request["params"]["arguments"] = args;
  ToolResult result;
  Json::Value root;
  const std::string response = handle_mcp_message(host, dump(request));
  if (!parse_json(response, root) || !root.isMember("result")) {
    result.is_error = true;
    result.error = "bad rpc";
    return result;
  }
  result.is_error = root["result"]["isError"].asBool();
  const std::string text = root["result"]["content"][0]["text"].asString();
  if (result.is_error) {
    result.error = text;
    return result;
  }
  if (!parse_json(text, result.payload)) {
    result.is_error = true;
    result.error = "tool text is not json";
  }
  return result;
}

std::vector<uint8_t> column_strip(int width) {
  std::vector<uint8_t> strip(static_cast<size_t>(width) * TimeboxHost::kHeight * 3, 0);
  for (int y = 0; y < TimeboxHost::kHeight; ++y) {
    for (int x = 0; x < width; ++x) {
      uint8_t *px = strip.data() + (static_cast<size_t>(y) * static_cast<size_t>(width) + x) * 3;
      px[0] = static_cast<uint8_t>((x + 1) & 255);
      px[1] = 0;
      px[2] = 40;
    }
  }
  return strip;
}

uint8_t frame_r(const std::vector<uint8_t> &frame, int x) { return frame[static_cast<size_t>(x) * 3]; }

bool stream_call(int port, const std::string &line, Json::Value &ack) {
  const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
  if (fd < 0)
    return false;
  sockaddr_in addr;
  std::memset(&addr, 0, sizeof addr);
  addr.sin_family = AF_INET;
  addr.sin_port = htons(static_cast<uint16_t>(port));
  addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  if (::connect(fd, reinterpret_cast<sockaddr *>(&addr), sizeof addr) != 0) {
    ::close(fd);
    return false;
  }
  std::string payload = line;
  if (payload.empty() || payload.back() != '\n')
    payload.push_back('\n');
  bool sent = ::send(fd, payload.data(), payload.size(), MSG_NOSIGNAL) == static_cast<ssize_t>(payload.size());
  std::string response;
  char buf[4096];
  while (sent && response.find('\n') == std::string::npos) {
    const ssize_t n = ::recv(fd, buf, sizeof buf, 0);
    if (n <= 0)
      break;
    response.append(buf, static_cast<size_t>(n));
  }
  ::close(fd);
  return sent && parse_json(response, ack);
}

bool upload_all(TimeboxHost &host, int id, const std::vector<uint8_t> &bytes, int width) {
  bool complete = false;
  const std::string error =
      host.upload_chunk(id, 0, static_cast<int>(bytes.size()), width, bytes.data(), bytes.size(), &complete, nullptr);
  return error.empty() && complete;
}

std::vector<uint8_t> solid_frame(uint8_t r, uint8_t g, uint8_t b) {
  std::vector<uint8_t> frame(static_cast<size_t>(TimeboxHost::kFrameBytes), 0);
  for (size_t i = 0; i < frame.size(); i += 3) {
    frame[i] = r;
    frame[i + 1] = g;
    frame[i + 2] = b;
  }
  return frame;
}

void test_tape_offset_matches_speed_times_dt() {
  TimeboxHost host;
  TimeboxProcess tape;
  expect(host.start_process("tape", "band", -1, true, &tape, 50, "left", true).empty(), "start tape");
  const std::vector<uint8_t> strip = column_strip(8);
  expect(upload_all(host, tape.id, strip, 8), "upload 8-column tape");

  std::vector<uint8_t> frame;
  TimeboxProcess info;
  expect(host.snapshot(tape.id, "", &frame, &info).empty(), "snapshot before tick");
  expect(info.scroll_px == 0, "offset starts at 0");
  expect(frame_r(frame, 0) == 1, "column 0 shows strip column 0");

  host.advance_timers(20);
  expect(host.snapshot(tape.id, "", &frame, &info).empty(), "snapshot after 20 ms");
  expect(info.scroll_px == 1, "50 px/s * 20 ms = 1 px");
  expect(frame_r(frame, 0) == 2, "left edge advanced one column");
  expect(frame_r(frame, 319) == 1, "column 319 wraps to strip column 0");

  TimeboxProcess right;
  expect(host.start_process("tape", "back", -1, false, &right, 50, "right", true).empty(), "start right tape");
  expect(upload_all(host, right.id, strip, 8), "upload right tape");
  host.advance_timers(20);
  expect(host.snapshot(right.id, "", &frame, &info).empty(), "snapshot right");
  expect(info.scroll_px == 7, "right 50 px/s * 20 ms wraps to column 7");
  expect(frame_r(frame, 0) == 8, "right motion shows the last strip column");
  expect(info.id == right.id, "right tape kept its id");
}

void test_tape_wraps_and_loops() {
  TimeboxHost host;
  TimeboxProcess tape;
  expect(host.start_process("tape", "loop", -1, true, &tape, 50, "left", true).empty(), "start looping tape");
  expect(upload_all(host, tape.id, column_strip(8), 8), "upload looping tape");
  for (int i = 0; i < 8; ++i)
    host.advance_timers(20);
  std::vector<uint8_t> frame;
  TimeboxProcess info;
  expect(host.snapshot(tape.id, "", &frame, &info).empty(), "snapshot after one width");
  expect(info.scroll_px == 0, "8 px of travel on an 8 px tape wraps to 0");
  expect(frame_r(frame, 0) == 1, "wrapped column matches the start of the strip");
  expect(host.list_processes().size() == 1, "a looping tape is not reaped");

  host.advance_timers(20);
  expect(host.snapshot(tape.id, "", &frame, &info).empty(), "snapshot past the seam");
  expect(info.scroll_px == 1, "the next tick continues after the wrap");
  expect(frame_r(frame, 0) == 2, "pixels follow the wrapped offset");
}

void test_tape_once_reaps_without_touching_paint() {
  TimeboxHost host;
  TimeboxProcess splash;
  TimeboxProcess tape;
  expect(host.start_process("paint", "splash", -1, true, &splash).empty(), "start paint");
  std::vector<uint8_t> marker(static_cast<size_t>(TimeboxHost::kFrameBytes), 0);
  marker[1] = 180;
  expect(host.paint_frame(splash.id, marker.data(), marker.size(), nullptr).empty(), "paint marker");
  expect(host.start_process("tape", "once", -1, false, &tape, 1000, "left", false).empty(), "start once tape");
  expect(upload_all(host, tape.id, column_strip(4), 4), "upload once tape");

  host.advance_timers(3);
  TimeboxProcess still = {};
  for (const auto &process : host.list_processes()) {
    if (process.name == "once")
      still = process;
  }
  expect(still.id == tape.id && still.scroll_px == 3 && !still.done, "3 ms at 1000 px/s is 3 px and still live");

  host.advance_timers(1);
  bool found = false;
  for (const auto &process : host.list_processes()) {
    if (process.name == "once")
      found = true;
    expect(!process.done, "a finished tape is not left in the table");
  }
  expect(!found, "origin 4 on a 4 px tape reaps it");
  expect(host.stop_process(tape.id, "", nullptr).find("no such") != std::string::npos, "reaped tape is already gone");
  std::vector<uint8_t> splash_frame;
  expect(host.snapshot(splash.id, "", &splash_frame, nullptr).empty(), "paint snapshot");
  expect(splash_frame == marker, "reaping a tape does not clear a paint slot");
  expect(host.status().focused_id == splash.id, "an unfocused tape finishing leaves focus alone");
  const std::string rejected = host.paint_frame(splash.id == tape.id ? 0 : splash.id, marker.data(), 3, nullptr);
  expect(rejected.find("61440") != std::string::npos, "paint_frame still rejects a short buffer");

  TimeboxProcess again;
  expect(host.start_process("tape", "nope", -1, false, &again).empty(), "start tape for paint_frame rejection");
  std::vector<uint8_t> full(static_cast<size_t>(TimeboxHost::kFrameBytes), 1);
  const std::string not_paint = host.paint_frame(again.id, full.data(), full.size(), nullptr);
  expect(not_paint == "process is not a paint process", "paint_frame still rejects a non-paint process");
}

void test_sequence_timing_and_host_rate_cap() {
  const std::vector<uint8_t> red = solid_frame(200, 0, 0);
  const std::vector<uint8_t> green = solid_frame(0, 180, 0);
  const std::vector<uint8_t> blue = solid_frame(0, 0, 160);
  std::vector<uint8_t> clip = red;
  clip.insert(clip.end(), green.begin(), green.end());
  clip.insert(clip.end(), blue.begin(), blue.end());

  TimeboxHost host;
  TimeboxProcess seq;
  expect(host.start_process("sequence", "spin", -1, true, &seq, 60, "left", true, 50).empty(), "start 50 fps sequence");
  expect(upload_all(host, seq.id, clip, 0), "upload 3 frames");
  std::vector<uint8_t> frame;
  expect(host.snapshot(seq.id, "", &frame, nullptr).empty(), "snapshot sequence");
  expect(frame == red, "playback starts on frame 0");

  host.advance_timers(19);
  expect(host.snapshot(seq.id, "", &frame, nullptr).empty(), "snapshot inside the frame");
  expect(frame == red, "19 ms is not yet the next 20 ms frame");
  host.advance_timers(1);
  expect(host.snapshot(seq.id, "", &frame, nullptr).empty(), "snapshot at 20 ms");
  expect(frame == green, "50 fps advances one frame per 20 ms");
  host.advance_timers(20);
  expect(host.snapshot(seq.id, "", &frame, nullptr).empty(), "snapshot frame 2");
  expect(frame == blue, "second step shows frame 2");
  host.advance_timers(20);
  expect(host.snapshot(seq.id, "", &frame, nullptr).empty(), "snapshot wrap");
  expect(frame == red, "loop returns to frame 0");

  TimeboxProcess fast;
  expect(host.start_process("sequence", "fast", -1, false, &fast, 60, "left", true, 100).empty(),
         "start 100 fps sequence");
  expect(upload_all(host, fast.id, clip, 0), "upload fast sequence");
  host.advance_timers(20);
  expect(host.snapshot(fast.id, "", &frame, nullptr).empty(), "snapshot capped sequence");
  expect(frame == green, "100 fps is capped to one frame per host tick, not two");

  TimeboxParams slower;
  slower.has_fps = true;
  slower.fps = 10;
  expect(host.set_params(fast.id, slower, nullptr).empty(), "set fps to 10");
  host.advance_timers(99);
  expect(host.snapshot(fast.id, "", &frame, nullptr).empty(), "snapshot during 10 fps hold");
  expect(frame == green, "99 ms does not advance a 10 fps sequence");
  host.advance_timers(1);
  expect(host.snapshot(fast.id, "", &frame, nullptr).empty(), "snapshot at 100 ms");
  expect(frame == blue, "10 fps advances on the 100 ms boundary");
}

void test_sequence_once_reaps_and_frees_the_table() {
  TimeboxHost host;
  TimeboxProcess splash;
  expect(host.start_process("paint", "splash", -1, false, &splash).empty(), "paint holds a seat");
  std::vector<uint8_t> marker = solid_frame(0, 9, 0);
  marker[0] = 4;
  expect(host.paint_frame(splash.id, marker.data(), marker.size(), nullptr).empty(), "paint a marker");

  TimeboxProcess looping;
  expect(host.start_process("sequence", "keeps", -1, true, &looping, 60, "left", true, 50).empty(),
         "looping sequence stays");
  const std::vector<uint8_t> one = solid_frame(1, 2, 3);
  expect(upload_all(host, looping.id, one, 0), "upload looping frame");

  for (int i = 0; i < TimeboxHost::kCapacity - 2; ++i) {
    TimeboxProcess once;
    const std::string name = "once" + std::to_string(i);
    expect(host.start_process("sequence", name, -1, false, &once, 60, "left", false, 50).empty(), "start " + name);
    expect(upload_all(host, once.id, one, 0), "upload " + name);
  }
  expect(host.list_processes().size() == static_cast<size_t>(TimeboxHost::kCapacity), "paint, loop, and once fill 8");
  expect(host.start_process("paint", "ninth", -1, false, nullptr).find("process table full (8)") != std::string::npos,
         "a live table still rejects the ninth");

  host.advance_timers(20);
  expect(host.status().process_count == 2, "played-once sequences are reaped together");
  expect(host.status().focused_id == looping.id, "the looping sequence keeps focus");
  bool once_left = false;
  for (const auto &process : host.list_processes()) {
    if (process.name.find("once") == 0)
      once_left = true;
    expect(!process.done, "reaped sequences are not listed");
  }
  expect(!once_left, "every once sequence left the table");
  std::vector<uint8_t> splash_frame;
  expect(host.snapshot(splash.id, "", &splash_frame, nullptr).empty(), "paint still snapshotted");
  expect(splash_frame == marker, "reaping sequences does not clear paint");
  std::vector<uint8_t> loop_frame;
  expect(host.snapshot(looping.id, "", &loop_frame, nullptr).empty(), "loop snapshot");
  expect(loop_frame == one, "a looping sequence is not reaped at the frame boundary");
  expect(host.start_process("timer", "after", 30, false, nullptr).empty(), "a freed slot accepts a timer");

  TimeboxHost full;
  for (int i = 0; i < TimeboxHost::kCapacity; ++i) {
    TimeboxProcess once;
    expect(full.start_process("sequence", "m" + std::to_string(i), -1, i == 0, &once, 60, "left", false, 50).empty(),
           "fill with once sequences");
    expect(upload_all(full, once.id, one, 0), "upload fill frame");
  }
  full.advance_timers(20);
  expect(full.list_processes().empty(), "a full table of finished sequences frees every slot");
  expect(full.status().focused_id == 0, "focus clears when the focused sequence finishes");
  TimeboxProcess next;
  expect(full.start_process("paint", "next", -1, true, &next).empty(), "start works after the reap");
  expect(full.status().focused_name == "next", "the new process can take focus");
}

void test_live_update_text_patch_and_params() {
  TimeboxHost host;
  TimeboxProcess tape;
  expect(host.start_process("tape", "live", -1, true, &tape, 0, "left", true).empty(), "start paused tape");
  std::vector<uint8_t> strip(32 * TimeboxHost::kHeight * 3, 255);
  expect(upload_all(host, tape.id, strip, 32), "upload white tape");
  const int id = tape.id;

  TimeboxParams tint;
  tint.has_color = true;
  tint.r = 0;
  tint.g = 0;
  tint.b = 255;
  TimeboxProcess updated;
  expect(host.set_params(id, tint, &updated).empty(), "set color");
  expect(updated.id == id, "set_params keeps the process");
  std::vector<uint8_t> frame;
  expect(host.snapshot(id, "", &frame, nullptr).empty(), "snapshot tint");
  expect(frame[0] == 0 && frame[1] == 0 && frame[2] == 255, "white times blue is blue");

  tint.r = 255;
  tint.g = 255;
  tint.b = 255;
  expect(host.set_params(id, tint, nullptr).empty(), "restore identity tint");

  TimeboxText text;
  text.x = 0;
  text.y = 0;
  text.text = "A";
  text.r = 255;
  text.g = 0;
  text.b = 0;
  expect(host.update_text(id, text, &updated).empty(), "update text");
  expect(updated.id == id, "update_text does not restart");
  expect(host.snapshot(id, "", &frame, nullptr).empty(), "snapshot text");
  int gx = -1;
  const uint8_t row = kFont8x16['A' - kFontFirst][4];
  for (int bit = 0; bit < 8; ++bit) {
    if (row & (0x80 >> bit)) {
      gx = bit;
      break;
    }
  }
  expect(gx >= 0, "the font has an ink pixel on row 4 of A");
  const size_t at = (static_cast<size_t>(4) * TimeboxHost::kWidth + static_cast<size_t>(gx)) * 3;
  expect(frame[at] == 255 && frame[at + 1] == 0 && frame[at + 2] == 0, "glyph pixel is the text color");

  TimeboxPatch patch;
  patch.x = 16;
  patch.y = 0;
  patch.w = 2;
  patch.h = 1;
  const uint8_t px[6] = {1, 2, 3, 4, 5, 6};
  patch.rgb = px;
  patch.nbytes = 6;
  expect(host.patch_region(id, patch, &updated).empty(), "patch region");
  expect(host.snapshot(id, "", &frame, nullptr).empty(), "snapshot patch");
  expect(frame[16 * 3] == 1 && frame[16 * 3 + 1] == 2 && frame[16 * 3 + 2] == 3, "patch writes the first pixel");
  expect(frame[17 * 3] == 4 && frame[17 * 3 + 1] == 5 && frame[17 * 3 + 2] == 6, "patch writes the second pixel");

  host.advance_timers(1000);
  TimeboxProcess paused;
  for (const auto &process : host.list_processes()) {
    if (process.id == id)
      paused = process;
  }
  expect(paused.scroll_px == 0, "speed 0 does not move");
  TimeboxParams speed;
  speed.has_speed = true;
  speed.speed_px_s = 50;
  expect(host.set_params(id, speed, nullptr).empty(), "set speed");
  host.advance_timers(20);
  paused = TimeboxProcess{};
  for (const auto &process : host.list_processes()) {
    if (process.id == id)
      paused = process;
  }
  expect(paused.scroll_px == 1, "50 px/s applies on the next 20 ms tick");

  TimeboxProcess seq;
  expect(host.start_process("sequence", "frames", -1, false, &seq, 60, "left", true, 50).empty(), "start sequence");
  std::vector<uint8_t> clip = solid_frame(10, 0, 0);
  const std::vector<uint8_t> second = solid_frame(0, 10, 0);
  clip.insert(clip.end(), second.begin(), second.end());
  expect(upload_all(host, seq.id, clip, 0), "upload two frames");
  const uint8_t swapped[3] = {9, 8, 7};
  TimeboxPatch one;
  one.x = 0;
  one.y = 0;
  one.w = 1;
  one.h = 1;
  one.rgb = swapped;
  one.nbytes = 3;
  one.frame_index = 1;
  expect(host.patch_region(seq.id, one, nullptr).empty(), "swap one pixel of frame 1");
  expect(host.snapshot(seq.id, "", &frame, nullptr).empty(), "frame 0 unchanged");
  expect(frame[0] == 10 && frame[1] == 0 && frame[2] == 0, "patching frame 1 does not change frame 0");
  host.advance_timers(20);
  expect(host.snapshot(seq.id, "", &frame, nullptr).empty(), "frame 1 is showing");
  expect(frame[0] == 9 && frame[1] == 8 && frame[2] == 7, "the swapped frame is the one on screen");
}

const uint8_t *test_glyph(uint32_t cp) {
  if (cp >= static_cast<uint32_t>(kFontFirst) && cp <= static_cast<uint32_t>(kFontLast))
    return kFont8x16[cp - kFontFirst];
  if (cp == 0x25B2)
    return kFontArrowUp;
  if (cp == 0x25BC)
    return kFontArrowDown;
  return nullptr;
}

// Independent of TimeboxHost. Paints the full 8x16 cell, and clears box_w when
// that is wider than the new text, matching a from-scratch render of the tape.
std::string paint_glyph_box(std::vector<uint8_t> &buf, int buf_w, int x, int y, const std::string &text,
                            int box_w, uint8_t r, uint8_t g, uint8_t b) {
  std::vector<uint32_t> glyphs;
  size_t index = 0;
  while (index < text.size()) {
    const auto byte = static_cast<unsigned char>(text[index]);
    uint32_t cp = 0;
    if (byte < 0x80) {
      cp = byte;
      ++index;
    } else if ((byte & 0xF0) == 0xE0 && index + 2 < text.size()) {
      cp = (static_cast<uint32_t>(byte & 0x0F) << 12) |
           (static_cast<uint32_t>(static_cast<unsigned char>(text[index + 1]) & 0x3F) << 6) |
           static_cast<uint32_t>(static_cast<unsigned char>(text[index + 2]) & 0x3F);
      index += 3;
    } else {
      return "bad oracle text";
    }
    if (test_glyph(cp) == nullptr)
      return "bad oracle glyph";
    glyphs.push_back(cp);
  }
  const int text_w = static_cast<int>(glyphs.size()) * kFontW;
  const int clear_w = box_w == 0 ? text_w : box_w;
  for (int gy = 0; gy < kFontH; ++gy) {
    for (int gx = 0; gx < clear_w; ++gx) {
      uint8_t *px = buf.data() + (static_cast<size_t>(y + gy) * static_cast<size_t>(buf_w) +
                                  static_cast<size_t>(x + gx)) *
                                     3;
      px[0] = px[1] = px[2] = 0;
    }
  }
  for (size_t i = 0; i < glyphs.size(); ++i) {
    const uint8_t *rows = test_glyph(glyphs[i]);
    for (int gy = 0; gy < kFontH; ++gy) {
      const uint8_t bits = rows[gy];
      for (int gx = 0; gx < kFontW; ++gx) {
        if ((bits & (0x80 >> gx)) == 0)
          continue;
        uint8_t *px = buf.data() + (static_cast<size_t>(y + gy) * static_cast<size_t>(buf_w) +
                                    static_cast<size_t>(x + static_cast<int>(i) * kFontW + gx)) *
                                       3;
        px[0] = r;
        px[1] = g;
        px[2] = b;
      }
    }
  }
  return {};
}

std::vector<uint8_t> crop_box(const std::vector<uint8_t> &src, int buf_w, int x, int y, int w, int h) {
  std::vector<uint8_t> out(static_cast<size_t>(w) * static_cast<size_t>(h) * 3);
  for (int row = 0; row < h; ++row) {
    std::memcpy(out.data() + static_cast<size_t>(row) * static_cast<size_t>(w) * 3,
                src.data() + (static_cast<size_t>(y + row) * static_cast<size_t>(buf_w) + static_cast<size_t>(x)) * 3,
                static_cast<size_t>(w) * 3);
  }
  return out;
}

void test_glyph_box_matches_full_render() {
  constexpr int kStripW = 320;
  constexpr int kTextY = 8;
  constexpr int kPriceX = 40;
  constexpr int kFieldW = 8 * kFontW;
  constexpr int kSuffixX = kPriceX + kFieldW;
  const std::string suffix_up = " \xE2\x96\xB2" "1.2%";
  const std::string suffix_down = " \xE2\x96\xBC" "0.2%";

  auto quote = [&](const std::string &price, const std::string &suffix) {
    std::vector<uint8_t> strip(static_cast<size_t>(kStripW) * TimeboxHost::kHeight * 3, 0);
    expect(paint_glyph_box(strip, kStripW, 0, kTextY, "AAPL ", 0, 255, 170, 0).empty(), "oracle symbol");
    expect(paint_glyph_box(strip, kStripW, kPriceX, kTextY, price, kFieldW, 230, 230, 230).empty(), "oracle price");
    expect(paint_glyph_box(strip, kStripW, kSuffixX, kTextY, suffix, 0, 0, 230, 60).empty(), "oracle suffix");
    return strip;
  };

  const std::vector<uint8_t> original = quote("358.54", suffix_up);
  const std::vector<uint8_t> same_width = quote("361.20", suffix_up);
  const std::vector<uint8_t> narrower = quote("9.50", suffix_up);
  const std::vector<uint8_t> wider = quote("1234.50", suffix_up);
  const std::vector<uint8_t> with_down = quote("361.20", suffix_down);

  TimeboxHost host;
  TimeboxProcess tape;
  expect(host.start_process("tape", "glyphs", -1, true, &tape, 0, "left", true).empty(), "start glyph tape");
  expect(upload_all(host, tape.id, original, kStripW), "upload the original quote");
  std::vector<uint8_t> frame;
  expect(host.snapshot(tape.id, "", &frame, nullptr).empty(), "snapshot original");
  expect(frame == original, "a full-width strip at offset 0 is the rendered frame");

  auto replace_price = [&](const std::string &price) {
    TimeboxText text;
    text.x = kPriceX;
    text.y = kTextY;
    text.text = price;
    text.box_w = kFieldW;
    text.r = 230;
    text.g = 230;
    text.b = 230;
    return host.update_text(tape.id, text, nullptr);
  };

  expect(replace_price("361.20").empty(), "update_text same-width price");
  expect(host.snapshot(tape.id, "", &frame, nullptr).empty(), "snapshot 361.20");
  expect(frame == same_width, "361.20 matches a full re-render, including the decimal");

  const int dot_cell = kPriceX + 3 * kFontW;
  const uint8_t dot_row = kFont8x16['.' - kFontFirst][10];
  int dot_bit = -1;
  for (int bit = 0; bit < 8; ++bit) {
    if (dot_row & (0x80 >> bit)) {
      dot_bit = bit;
      break;
    }
  }
  expect(dot_bit >= 0, "the decimal glyph has ink");
  const size_t dot_at =
      (static_cast<size_t>(kTextY + 10) * kStripW + static_cast<size_t>(dot_cell + dot_bit)) * 3;
  expect(frame[dot_at] == 230 && frame[dot_at + 1] == 230 && frame[dot_at + 2] == 230,
         "the decimal point is inside the glyph cell");

  expect(replace_price("9.50").empty(), "update_text narrower price");
  expect(host.snapshot(tape.id, "", &frame, nullptr).empty(), "snapshot narrower");
  expect(frame == narrower, "a narrower price clears the old glyphs");

  expect(replace_price("1234.50").empty(), "update_text wider price");
  expect(host.snapshot(tape.id, "", &frame, nullptr).empty(), "snapshot wider");
  expect(frame == wider, "a wider price is not clipped by the old box");

  TimeboxText too_small = {};
  too_small.x = kPriceX;
  too_small.y = kTextY;
  too_small.text = "1234.50";
  too_small.box_w = kFontW;
  const std::string rejected = host.update_text(tape.id, too_small, nullptr);
  expect(rejected.find("glyph box") != std::string::npos, "a short box is rejected: " + rejected);
  expect(host.snapshot(tape.id, "", &frame, nullptr).empty(), "snapshot after reject");
  expect(frame == wider, "a rejected update leaves the tape alone");

  const std::vector<uint8_t> price_box = crop_box(same_width, kStripW, kPriceX, kTextY, kFieldW, kFontH);
  TimeboxPatch patch;
  patch.x = kPriceX;
  patch.y = kTextY;
  patch.w = kFieldW;
  patch.h = kFontH;
  patch.rgb = price_box.data();
  patch.nbytes = price_box.size();
  expect(host.patch_region(tape.id, patch, nullptr).empty(), "patch_region the full price box");
  expect(host.snapshot(tape.id, "", &frame, nullptr).empty(), "snapshot patched price");
  expect(frame == same_width, "patch_region of the full glyph box matches the re-render");

  const std::vector<uint8_t> narrow_box = crop_box(narrower, kStripW, kPriceX, kTextY, kFieldW, kFontH);
  patch.rgb = narrow_box.data();
  patch.nbytes = narrow_box.size();
  expect(host.patch_region(tape.id, patch, nullptr).empty(), "patch a narrower price box");
  expect(host.snapshot(tape.id, "", &frame, nullptr).empty(), "snapshot patched narrower");
  expect(frame == narrower, "a narrower patch covers the old wider glyphs");

  TimeboxText arrow;
  arrow.x = kSuffixX;
  arrow.y = kTextY;
  arrow.text = suffix_down;
  arrow.r = 0;
  arrow.g = 230;
  arrow.b = 60;
  // Same glyph count as " ▲1.2%": space, arrow, digit, dot, digit, percent.
  arrow.box_w = 6 * kFontW;
  expect(host.update_text(tape.id, arrow, nullptr).empty(), "update_text the arrow");
  // The price is still the narrower "9.50" from the patch above, and the suffix changes.
  const std::vector<uint8_t> narrow_down = quote("9.50", suffix_down);
  expect(host.snapshot(tape.id, "", &frame, nullptr).empty(), "snapshot arrow");
  expect(frame == narrow_down, "▲ and ▼ replacements match a full re-render");

  int arrow_bit = -1;
  for (int bit = 0; bit < 8; ++bit) {
    if (kFontArrowDown[6] & (0x80 >> bit)) {
      arrow_bit = bit;
      break;
    }
  }
  expect(arrow_bit >= 0, "the down arrow has ink");
  const size_t arrow_at =
      (static_cast<size_t>(kTextY + 6) * kStripW + static_cast<size_t>(kSuffixX + kFontW + arrow_bit)) * 3;
  expect(frame[arrow_at] == 0 && frame[arrow_at + 1] == 230 && frame[arrow_at + 2] == 60,
         "the ▼ glyph is fully inside its cell");
}

void test_chunked_upload_and_stream() {
  TimeboxHost host;
  TimeboxProcess tape;
  expect(host.start_process("tape", "chunk", -1, true, &tape, 0, "left", true).empty(), "start chunk tape");
  const std::vector<uint8_t> strip = column_strip(6);
  const int mid = 100;
  bool complete = false;
  expect(host.upload_chunk(tape.id, mid, static_cast<int>(strip.size()), 6, strip.data() + mid, strip.size() - mid,
                           &complete, nullptr)
             .empty(),
         "second chunk first");
  expect(!complete, "a short chunk does not commit");
  std::vector<uint8_t> early;
  expect(host.snapshot(tape.id, "", &early, nullptr).empty(), "snapshot during upload");
  expect(early == std::vector<uint8_t>(static_cast<size_t>(TimeboxHost::kFrameBytes), 0),
         "the old frame stays up until the upload finishes");
  expect(host.upload_chunk(tape.id, 0, static_cast<int>(strip.size()), 6, strip.data(), mid, &complete, nullptr).empty(),
         "first chunk last");
  expect(complete, "the last byte commits");
  std::vector<uint8_t> frame;
  expect(host.snapshot(tape.id, "", &frame, nullptr).empty(), "snapshot committed tape");
  expect(frame_r(frame, 0) == 1 && frame_r(frame, 5) == 6, "out-of-order chunks reassemble");

  Json::Value args;
  args["kind"] = "tape";
  args["name"] = "mcp";
  args["focus"] = false;
  args["speed_px_s"] = 0;
  ToolResult started = call_tool(host, "timebox_start", args);
  expect(!started.is_error, "mcp start tape: " + started.error);
  const int id = started.payload["id"].asInt();
  const std::string encoded = timebox_base64_encode(strip.data(), strip.size());
  const int split = 200;
  Json::Value chunk;
  chunk["process_id"] = id;
  chunk["width"] = 6;
  chunk["total_bytes"] = static_cast<int>(strip.size());
  chunk["offset"] = split;
  chunk["data_base64"] = timebox_base64_encode(strip.data() + split, strip.size() - split);
  ToolResult second = call_tool(host, "timebox_upload", chunk);
  expect(!second.is_error && !second.payload["complete"].asBool(), "mcp partial upload: " + second.error);
  chunk["offset"] = 0;
  chunk["data_base64"] = timebox_base64_encode(strip.data(), split);
  ToolResult first = call_tool(host, "timebox_upload", chunk);
  expect(!first.is_error && first.payload["complete"].asBool(), "mcp upload completes: " + first.error);

  TimeboxProcess stream_tape;
  expect(host.start_process("tape", "stream", -1, false, &stream_tape, 0, "left", true).empty(), "start stream tape");
  expect(upload_all(host, stream_tape.id, column_strip(32), 32), "upload stream tape");
  host.start(false, false, 0);
  const int port = host.stream_port();
  expect(port > 0, "stream picked a port");
  const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
  expect(fd >= 0, "socket");
  sockaddr_in addr;
  std::memset(&addr, 0, sizeof addr);
  addr.sin_family = AF_INET;
  addr.sin_port = htons(static_cast<uint16_t>(port));
  addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  expect(::connect(fd, reinterpret_cast<sockaddr *>(&addr), sizeof addr) == 0, "connect stream");
  const std::string line = "{\"op\":\"update_text\",\"process_id\":" + std::to_string(stream_tape.id) +
                           ",\"x\":0,\"y\":0,\"text\":\"Z\",\"r\":0,\"g\":255,\"b\":0}\n";
  expect(::send(fd, line.data(), line.size(), MSG_NOSIGNAL) == static_cast<ssize_t>(line.size()), "send update");
  std::string response;
  char buf[1024];
  while (response.find('\n') == std::string::npos) {
    const ssize_t n = ::recv(fd, buf, sizeof buf, 0);
    if (n <= 0)
      break;
    response.append(buf, static_cast<size_t>(n));
  }
  ::close(fd);
  Json::Value ack;
  expect(parse_json(response, ack) && ack["ok"].asBool(), "stream ack: " + response);
  expect(ack["id"].asInt() == stream_tape.id, "stream update kept the process id");
  expect(host.snapshot(stream_tape.id, "", &frame, nullptr).empty(), "snapshot after stream");
  int zx = -1;
  const uint8_t zrow = kFont8x16['Z' - kFontFirst][4];
  for (int bit = 0; bit < 8; ++bit) {
    if (zrow & (0x80 >> bit)) {
      zx = bit;
      break;
    }
  }
  expect(zx >= 0, "Z has ink");
  const size_t zat = (static_cast<size_t>(4) * TimeboxHost::kWidth + static_cast<size_t>(zx)) * 3;
  expect(frame[zat] == 0 && frame[zat + 1] == 255 && frame[zat + 2] == 0, "stream text is in the slot");
  host.shutdown();
}

void test_indefinite_tape_is_not_reaped() {
  TimeboxHost host;
  TimeboxProcess ticker;
  expect(host.start_process("tape", "ticker", -1, true, &ticker, 50, "left", true, 10.0, true).empty(),
         "start indefinite ticker");
  expect(ticker.indefinite && !ticker.done, "a new ticker has no expiry");
  expect(upload_all(host, ticker.id, column_strip(8), 8), "upload ticker");

  TimeboxProcess timer;
  expect(host.start_process("timer", "soon", 1, false, &timer).empty(), "start a timer beside the ticker");
  for (int hour = 0; hour < 24 * 30; ++hour)
    host.advance_timers(3600LL * 1000);
  host.advance_timers(1000);

  bool found = false;
  for (const auto &process : host.list_processes()) {
    expect(process.name != "soon", "the one-second timer is reaped during the long run");
    if (process.name != "ticker")
      continue;
    found = true;
    expect(process.id == ticker.id, "indefinite ticker keeps its id");
    expect(process.indefinite && !process.done, "indefinite ticker is not done after 30 days");
    expect(process.scroll_px == 2, "30 days plus one second at 50 px/s wraps to column 2");
  }
  expect(found, "30 days does not reap an indefinite tape");
  expect(host.status().process_count == 1, "only the ticker remains");

  host.advance_timers(10LL * 24 * 3600 * 1000);
  found = false;
  for (const auto &process : host.list_processes()) {
    if (process.name == "ticker") {
      found = true;
      expect(process.scroll_px == 2, "a multi-day tick is clamped and still wraps");
    }
  }
  expect(found, "a tick longer than a day does not reap an indefinite tape");

  TimeboxParams once;
  once.has_loop = true;
  once.loop = false;
  const std::string rejected = host.set_params(ticker.id, once, nullptr);
  expect(rejected.find("no expiry") != std::string::npos, "cannot arm expiry on an indefinite tape");
  host.advance_timers(24LL * 3600 * 1000);
  expect(host.list_processes().size() == 1, "a rejected loop change does not reap the ticker");

  for (int i = 0; i < 7; ++i) {
    const std::string name = "hold" + std::to_string(i);
    expect(host.start_process("tape", name, -1, false, nullptr, 0, "left", true, 10.0, true).empty(),
           "indefinite tape fills a slot: " + name);
  }
  expect(host.status().process_count == 8, "eight indefinite tapes fill the table");
  expect(host.start_process("paint", "extra", -1, false, nullptr) == "process table full (8)",
         "indefinite tapes count against the 8 slots");

  TimeboxProcess stopped;
  expect(host.stop_process(0, "ticker", &stopped).empty(), "timebox_stop ticker by name");
  expect(stopped.id == ticker.id && stopped.name == "ticker", "stop by name returns the ticker");
  expect(host.status().process_count == 7, "stop frees one slot");
  expect(host.stop_process(0, "ticker", nullptr).find("no such") != std::string::npos, "ticker stays gone");

  expect(host.start_process("timer", "blink", 1, false, nullptr).empty(), "reuse the freed slot");
  expect(host.status().process_count == 8, "the table is full again");
  expect(host.start_process("tape", "ninth", -1, false, nullptr, 0, "left", true, 10.0, true) ==
             "process table full (8)",
         "a full table of indefinite tapes still rejects a start");
  host.advance_timers(1000);
  int indefinite_left = 0;
  for (const auto &process : host.list_processes()) {
    expect(process.indefinite, "reap leaves indefinite tapes");
    expect(process.name != "ticker" && process.name != "blink", "stop and reap both stay gone");
    ++indefinite_left;
  }
  expect(indefinite_left == 7, "seven indefinite tapes survived the reap");

  TimeboxProcess mortal;
  expect(host.start_process("tape", "mortal", -1, false, &mortal, 1000, "left", true).empty(),
         "start a looping tape that is not indefinite");
  expect(!mortal.indefinite, "loop alone is not indefinite");
  expect(upload_all(host, mortal.id, column_strip(4), 4), "upload mortal tape");
  TimeboxParams arm;
  arm.has_loop = true;
  arm.loop = false;
  expect(host.set_params(mortal.id, arm, nullptr).empty(), "a normal tape can be set to play once");
  host.advance_timers(4);
  bool mortal_found = false;
  for (const auto &process : host.list_processes()) {
    if (process.name == "mortal")
      mortal_found = true;
  }
  expect(!mortal_found, "a tape that is not indefinite is reaped when it finishes");
  expect(host.status().process_count == 7, "reaping that tape leaves the indefinite ones");
}

void test_indefinite_stop_by_name_on_mcp_and_stream() {
  TimeboxHost host;
  Json::Value bad;
  bad["kind"] = "timer";
  bad["name"] = "nope";
  bad["seconds"] = 1;
  bad["indefinite"] = true;
  ToolResult rejected = call_tool(host, "timebox_start", bad);
  expect(rejected.is_error && rejected.error.find("indefinite") != std::string::npos,
         "a timer cannot be indefinite: " + rejected.error);

  Json::Value args;
  args["kind"] = "tape";
  args["name"] = "ticker";
  args["indefinite"] = true;
  args["loop"] = false;
  args["speed_px_s"] = 0;
  ToolResult started = call_tool(host, "timebox_start", args);
  expect(!started.is_error, "mcp start indefinite ticker: " + started.error);
  expect(started.payload["indefinite"].asBool(), "mcp reports indefinite");
  expect(started.payload["name"].asString() == "ticker", "mcp name is ticker");
  Json::Value stop_args;
  stop_args["name"] = "ticker";
  ToolResult stopped = call_tool(host, "timebox_stop", stop_args);
  expect(!stopped.is_error, "mcp timebox_stop ticker: " + stopped.error);
  expect(stopped.payload["name"].asString() == "ticker", "mcp stop returns the name");
  expect(host.list_processes().empty(), "mcp stop by name removes the ticker");

  TimeboxProcess stream_ticker;
  expect(host.start_process("tape", "ticker", -1, true, &stream_ticker, 0, "left", false, 10.0, true).empty(),
         "start ticker for the stream");
  expect(stream_ticker.indefinite, "stream ticker is indefinite");
  host.start(false, false, 0);
  const int port = host.stream_port();
  expect(port > 0, "stream picked a port");
  Json::Value listed;
  expect(stream_call(port, "{\"op\":\"list\"}", listed) && listed["ok"].asBool(), "stream list");
  expect(listed["process_count"].asInt() == 1, "one process on the stream");
  bool saw = false;
  const Json::Value &processes = listed["processes"];
  for (Json::ArrayIndex i = 0; i < processes.size(); ++i) {
    const Json::Value &item = processes[i];
    if (item["name"].asString() == "ticker") {
      saw = true;
      expect(item["indefinite"].asBool(), "stream list says indefinite");
      expect(item["id"].asInt() == stream_ticker.id, "stream list keeps the id");
    }
  }
  expect(saw, "stream list includes ticker");
  Json::Value ack;
  expect(stream_call(port, "{\"op\":\"stop\",\"name\":\"ticker\"}", ack) && ack["ok"].asBool(),
         "stream stop by name: " + dump(ack));
  expect(ack["stopped_id"].asInt() == stream_ticker.id, "stream stop returns the ticker id");
  expect(host.list_processes().empty(), "stream timebox_stop ticker removes it");
  Json::Value again;
  expect(stream_call(port, "{\"op\":\"stop\",\"name\":\"ticker\"}", again) && again["ok"].isBool() &&
             !again["ok"].asBool(),
         "a second stop does not invent a process");
  host.shutdown();
}

}  // namespace

int run_kind_tests() {
  test_tape_offset_matches_speed_times_dt();
  test_tape_wraps_and_loops();
  test_tape_once_reaps_without_touching_paint();
  test_indefinite_tape_is_not_reaped();
  test_indefinite_stop_by_name_on_mcp_and_stream();
  test_sequence_timing_and_host_rate_cap();
  test_sequence_once_reaps_and_frees_the_table();
  test_live_update_text_patch_and_params();
  test_glyph_box_matches_full_render();
  test_chunked_upload_and_stream();
  if (g_failures == 0)
    std::cout << "PASS tape offset, wrap, indefinite, sequence timing, reap, live update, stream\n";
  return g_failures;
}
