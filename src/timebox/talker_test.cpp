#include "timebox/host.hpp"
#include "timebox/talker.hpp"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <chrono>
#include <cmath>
#include <cstring>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

namespace {

int g_failures = 0;

void expect(bool cond, const std::string &message) {
  if (!cond) {
    std::cerr << "FAIL " << message << "\n";
    ++g_failures;
  }
}

const uint8_t *pixel(const std::vector<uint8_t> &frame, int x, int y) {
  return frame.data() + (static_cast<size_t>(y) * TimeboxHost::kWidth + static_cast<size_t>(x)) * 3;
}

bool is_rgb(const uint8_t *px, int r, int g, int b) {
  return px[0] == r && px[1] == g && px[2] == b;
}

bool send_all(int fd, const std::string &bytes) {
  size_t sent = 0;
  while (sent < bytes.size()) {
    const ssize_t n = ::send(fd, bytes.data() + sent, bytes.size() - sent, MSG_NOSIGNAL);
    if (n <= 0)
      return false;
    sent += static_cast<size_t>(n);
  }
  return true;
}

int connect_local(int port) {
  const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
  if (fd < 0)
    return -1;
  sockaddr_in addr;
  std::memset(&addr, 0, sizeof addr);
  addr.sin_family = AF_INET;
  addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  addr.sin_port = htons(static_cast<uint16_t>(port));
  if (::connect(fd, reinterpret_cast<sockaddr *>(&addr), sizeof addr) != 0) {
    ::close(fd);
    return -1;
  }
  return fd;
}

bool wait_frames(talker::Tracker &tracker, int count, int timeout_ms) {
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
  while (std::chrono::steady_clock::now() < deadline) {
    if (tracker.frames_seen() >= count)
      return true;
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  return tracker.frames_seen() >= count;
}

void test_column_mapping_flip_and_offset() {
  expect(talker::circular_index(-1, 256) == 255, "negative index wraps");
  expect(talker::circular_index(-64, 256) == 192, "negative offset wraps by a face");
  expect(talker::circular_index(256, 256) == 0, "256 wraps to 0");
  expect(talker::circular_index(257, 256) == 1, "257 wraps to 1");

  // Cardinal unit vectors, mic upside down, face offset 64.
  // atan2 bins: +x 0, +y 64, -x 128, -y 192. Flip is 255 - bin, then -64.
  expect(talker::column_for_xy(1, 0) == 191, "+x with flip and offset 64");
  expect(talker::column_for_xy(0, 1) == 127, "+y with flip and offset 64");
  expect(talker::column_for_xy(-1, 0) == 63, "-x with flip and offset 64");
  expect(talker::column_for_xy(0, -1) == 255, "-y with flip and offset 64");

  expect(talker::column_for_xy(1, 0, 256, false, 0) == 0, "+x with flip off and no offset");
  expect(talker::column_for_xy(0, 1, 256, false, 0) == 64, "+y with flip off and no offset");
  expect(talker::column_for_xy(-1, 0, 256, false, 0) == 128, "-x with flip off and no offset");
  expect(talker::column_for_xy(0, -1, 256, false, 0) == 192, "-y with flip off and no offset");

  expect(talker::column_for_xy(1, 0, 256, false, 64) == 192, "offset without the flip");
  expect(talker::column_for_xy(0, 1, 256, true, 0) == 191, "flip without the offset");

  // Mid-wall directions used by the synthetic feeder (3-decimal ODAS coords).
  expect(talker::column_for_xy(-0.730f, -0.683f) == 32, "left wall");
  expect(talker::column_for_xy(-0.696f, 0.718f) == 96, "front wall");
  expect(talker::column_for_xy(0.719f, 0.695f) == 160, "right wall");
  expect(talker::column_for_xy(0.683f, -0.730f) == 224, "back wall");

  expect(talker::strip_x_for_column(0) == 0, "column 0 is the left edge");
  expect(talker::strip_x_for_column(127) == 127, "front stays before the lid");
  expect(talker::strip_x_for_column(128) == 192, "right skips the lid");
  expect(talker::strip_x_for_column(255) == 319, "back ends at the strip");
  expect(talker::strip_x_for_column(-1) == -1, "negative column is not a pixel");
  expect(talker::strip_x_for_column(256) == -1, "256 is not a column");
}

void test_heatmap_stops() {
  uint8_t r = 9;
  uint8_t g = 9;
  uint8_t b = 9;
  talker::heatmap_color(0, r, g, b);
  expect(r == 0 && g == 0 && b == 0, "0 is black");
  talker::heatmap_color(0.125f, r, g, b);
  expect(r == 0 && g == 127 && b == 127, "halfway to cyan");
  talker::heatmap_color(0.25f, r, g, b);
  expect(r == 0 && g == 255 && b == 255, "cyan stop");
  talker::heatmap_color(0.5f, r, g, b);
  expect(r == 0 && g == 255 && b == 0, "green stop");
  talker::heatmap_color(0.75f, r, g, b);
  expect(r == 255 && g == 255 && b == 0, "yellow stop");
  talker::heatmap_color(1, r, g, b);
  expect(r == 255 && g == 0 && b == 0, "red stop");
}

void test_accumulation_and_render() {
  talker::Tracker tracker;
  talker::Source idle;
  idle.id = 0;
  idle.x = 1;
  idle.activity = 5;
  talker::Source ada;
  ada.id = 1;
  ada.x = -0.730f;
  ada.y = -0.683f;
  ada.activity = 4;
  tracker.ingest_frame({ada, idle});
  const std::vector<float> heat = tracker.heatmap();
  expect(heat[32] == 4, "activity sums on the mapped column");
  int nonzero = 0;
  for (float value : heat) {
    if (value != 0)
      ++nonzero;
  }
  expect(nonzero == 1, "id 0 does not accumulate");
  expect(tracker.live_columns().size() == 1 && tracker.live_columns()[0] == 32, "live column is ada");

  tracker.ingest_frame({ada});
  expect(tracker.heatmap()[32] == 8, "a second frame adds");

  // Silence clears the live line and leaves the sum.
  tracker.ingest_frame({idle});
  expect(tracker.live_columns().empty(), "an empty frame clears live talkers");
  expect(tracker.heatmap()[32] == 8, "silence does not erase the sum");

  std::vector<uint8_t> frame;
  tracker.render(frame);
  expect(frame.size() == static_cast<size_t>(TimeboxHost::kFrameBytes), "frame is 320x64");
  // One spike lights the 5-tap smooth window at full heat. The center is not
  // green because nobody is live.
  expect(is_rgb(pixel(frame, 32, 0), 255, 0, 0), "quiet hot column is red");
  expect(is_rgb(pixel(frame, 32, 63), 255, 0, 0), "cumulative bar is full height");
  expect(is_rgb(pixel(frame, 30, 10), 255, 0, 0), "smooth window reaches -2");
  expect(is_rgb(pixel(frame, 34, 10), 255, 0, 0), "smooth window reaches +2");
  expect(is_rgb(pixel(frame, 29, 10), 0, 0, 0), "outside the window stays black");
  for (int x = 128; x < 192; ++x) {
    if (!is_rgb(pixel(frame, x, 0), 0, 0, 0) || !is_rgb(pixel(frame, x, 40), 0, 0, 0)) {
      expect(false, "lid pixel is lit at x " + std::to_string(x));
      break;
    }
  }

  tracker.ingest_frame({ada});
  tracker.render(frame);
  expect(is_rgb(pixel(frame, 32, 0), 0, 255, 0), "live talker is a green line");
  expect(is_rgb(pixel(frame, 32, 63), 0, 255, 0), "green line covers the column");
  expect(is_rgb(pixel(frame, 30, 20), 255, 0, 0), "neighbors stay on the heatmap");
}

void test_timeline_scrolls() {
  talker::Tracker tracker(true, 64, 1000, "timeline");
  talker::Source ada;
  ada.id = 1;
  ada.x = -0.730f;
  ada.y = -0.683f;
  ada.activity = 1;
  tracker.ingest_frame({ada});
  tracker.advance(1000);
  talker::Source ben;
  ben.id = 2;
  ben.x = -0.696f;
  ben.y = 0.718f;
  ben.activity = 1;
  tracker.ingest_frame({ben});

  std::vector<uint8_t> frame;
  tracker.render(frame);
  // One closed row plus the open row sit on the bottom. Ada is history, Ben is now.
  expect(is_rgb(pixel(frame, 32, 62), 255, 0, 0), "older row keeps ada in red");
  expect(is_rgb(pixel(frame, 32, 63), 0, 0, 0), "ada is not on the newest row");
  expect(is_rgb(pixel(frame, 96, 63), 0, 255, 0), "newest row marks ben in green");
  expect(is_rgb(pixel(frame, 96, 62), 0, 0, 0), "ben was not in the closed row");
  expect(is_rgb(pixel(frame, 32, 0), 0, 0, 0), "the top of a short meeting is still black");
  expect(is_rgb(pixel(frame, 150, 30), 0, 0, 0), "timeline leaves the lid black");

  tracker.advance(64LL * 1000);
  tracker.render(frame);
  // The closed rows scrolled off. The last frame is still "now", so the
  // bottom pixel of that column stays green and the rows above it do not.
  expect(is_rgb(pixel(frame, 96, 63), 0, 255, 0), "the latest talker stays on the bottom row");
  expect(is_rgb(pixel(frame, 96, 62), 0, 0, 0), "history above the live row scrolled off");
  expect(is_rgb(pixel(frame, 32, 62), 0, 0, 0), "ada scrolled off");
}

void test_sst_json_stream() {
  const std::string first =
      "{\"timeStamp\":1,\"src\":[{\"id\":1,\"tag\":\"dynamic\",\"x\":1.000,\"y\":0.000,\"z\":0.100,"
      "\"activity\":0.500},{\"id\":0,\"tag\":\"\",\"x\":0,\"y\":0,\"z\":0,\"activity\":0}]}";
  std::string pending = first.substr(0, 24);
  std::vector<talker::ParsedFrame> frames;
  std::string error = talker::consume_sst_stream(pending, frames);
  expect(error.empty(), "a split object is not an error");
  expect(frames.empty(), "a split object waits for the closer");
  expect(!pending.empty(), "the tail is kept");
  pending += first.substr(24);
  pending += "{\"timeStamp\":2,\"src\":[{\"id\":2,\"x\":0,\"y\":1,\"z\":0,\"activity\":0.25}]}";
  error = talker::consume_sst_stream(pending, frames);
  expect(error.empty(), "two objects parse: " + error);
  expect(frames.size() == 2, "concatenated objects both count");
  expect(frames[0].sources.size() == 2 && frames[0].sources[0].id == 1, "first source id");
  expect(frames[0].sources[0].activity == 0.5f, "activity is read");
  expect(frames[0].sources[1].id == 0, "id 0 is kept for the caller to skip");
  expect(frames[1].sources.size() == 1 && frames[1].sources[0].id == 2, "second object");
  expect(pending.empty(), "a finished stream leaves no tail");

  pending = "{not json}{\"src\":[{\"id\":3,\"x\":-1,\"y\":0,\"activity\":1}]}";
  error = talker::consume_sst_stream(pending, frames);
  expect(!error.empty(), "a broken object is reported");
  expect(frames.size() == 1 && frames[0].sources[0].id == 3, "the next object is still read");

  talker::Tracker tracker;
  const std::string bytes =
      std::string("  \n") + first + "{\"src\":[{\"id\":0,\"x\":1,\"y\":0,\"activity\":9}]}";
  expect(tracker.ingest_bytes(bytes.data(), bytes.size()).empty(), "ingest bytes");
  expect(tracker.frames_seen() == 2, "both frames were ingested");
  expect(tracker.heatmap()[191] == 0.5f, "parsed activity landed on +x");
  expect(tracker.live_columns().empty(), "a later id-0 frame clears the live line");
}

void test_listener_accepts_a_split_frame() {
  talker::Tracker tracker;
  std::string error;
  talker::SstListener listener(tracker, 0, error);
  expect(error.empty(), "listen: " + error);
  expect(listener.port() > 0, "ephemeral port was assigned");
  const int fd = connect_local(listener.port());
  expect(fd >= 0, "connect to the sst port");
  const std::string payload =
      "{\"timeStamp\":1,\"src\":[{\"id\":1,\"x\":1.0,\"y\":0.0,\"z\":0.0,\"activity\":1.0},"
      "{\"id\":0,\"x\":0,\"y\":0,\"z\":0,\"activity\":0}]}";
  expect(send_all(fd, payload.substr(0, 17)), "send the first slice");
  std::this_thread::sleep_for(std::chrono::milliseconds(50));
  expect(tracker.frames_seen() == 0, "a partial object does not ingest");
  expect(send_all(fd, payload.substr(17)), "send the rest");
  expect(wait_frames(tracker, 1, 1000), "the completed object is ingested");
  expect(tracker.heatmap()[191] == 1, "socket frame mapped +x");
  ::close(fd);

  talker::SstListener again(tracker, listener.port(), error);
  expect(!error.empty(), "a second listener cannot take the same port");
}

void test_talker_is_not_reaped() {
  TimeboxHost host;
  TalkerOptions opt;
  opt.sst_port = -1;
  TimeboxProcess created;
  expect(host.start_process("talker", "talker", -1, true, &created, 60, "left", true, 10, false, &opt)
             .empty(),
         "start talker without the indefinite flag");
  expect(created.indefinite && !created.done, "a talker has no expiry");
  expect(created.kind == "talker", "kind is talker");
  expect(created.sst_port == -1, "sst_port -1 does not listen");
  expect(created.talker_view == "cumulative", "default view");

  TimeboxProcess flagged;
  TalkerOptions flagged_opt;
  flagged_opt.sst_port = -1;
  expect(host.start_process("talker", "flagged", -1, false, &flagged, 60, "left", false, 10, true,
                            &flagged_opt)
             .empty(),
         "indefinite true is allowed on a talker");
  expect(flagged.indefinite, "the flag does not change a talker");
  expect(host.stop_process(0, "flagged", nullptr).empty(), "stop the extra talker");

  TimeboxProcess timer;
  expect(host.start_process("timer", "soon", 1, false, &timer).empty(), "timer beside the talker");
  for (int hour = 0; hour < 24 * 30; ++hour)
    host.advance_timers(3600LL * 1000);
  host.advance_timers(10LL * 24 * 3600 * 1000);
  bool found = false;
  for (const auto &process : host.list_processes()) {
    expect(process.name != "soon", "the timer is reaped during the long run");
    if (process.name != "talker")
      continue;
    found = true;
    expect(process.id == created.id, "the talker keeps its id");
    expect(process.indefinite && !process.done, "30 days does not finish a talker");
  }
  expect(found, "30 days does not reap a talker");

  TimeboxParams expiry;
  expiry.has_loop = true;
  expiry.loop = false;
  const std::string rejected = host.set_params(created.id, expiry, nullptr);
  expect(rejected.find("no expiry") != std::string::npos, "a talker cannot be given an expiry");

  TimeboxParams view;
  view.has_view = true;
  view.view = "timeline";
  TimeboxProcess updated;
  expect(host.set_params(created.id, view, &updated).empty(), "switch view");
  expect(updated.talker_view == "timeline", "set_params reports the timeline");
  view.view = "nope";
  expect(host.set_params(created.id, view, nullptr).find("view") != std::string::npos, "bad view");

  for (int i = 0; i < 7; ++i) {
    TalkerOptions extra;
    extra.sst_port = -1;
    const std::string name = "hold" + std::to_string(i);
    expect(host.start_process("talker", name, -1, false, nullptr, 60, "left", true, 10, false, &extra)
               .empty(),
           "talker fills a slot: " + name);
  }
  expect(host.status().process_count == 8, "eight talkers fill the table");
  expect(host.start_process("paint", "extra", -1, false, nullptr) == "process table full (8)",
         "talkers count against the 8 slots");
  TimeboxProcess stopped;
  expect(host.stop_process(0, "talker", &stopped).empty(), "timebox_stop talker by name");
  expect(stopped.id == created.id, "stop returns the talker");
  expect(host.stop_process(0, "talker", nullptr).find("no such") != std::string::npos,
         "a second stop does not invent a process");
  expect(host.list_processes().size() == 7, "stop frees one slot");
}

void test_host_socket_paints_a_green_line() {
  TimeboxHost host;
  TalkerOptions opt;
  opt.sst_port = 0;
  TimeboxProcess created;
  expect(host.start_process("talker", "talker", -1, true, &created, 60, "left", true, 10, false, &opt)
             .empty(),
         "start a listening talker");
  expect(created.sst_port > 0, "the bound port is reported");
  const int fd = connect_local(created.sst_port);
  expect(fd >= 0, "feeder connects");
  const std::string payload =
      "{\"src\":[{\"id\":1,\"x\":1,\"y\":0,\"z\":0,\"activity\":1},{\"id\":0,\"x\":0,\"y\":0,\"z\":0,"
      "\"activity\":0}]}";
  expect(send_all(fd, payload), "send one sst object");
  ::close(fd);
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  bool green = false;
  while (std::chrono::steady_clock::now() < deadline) {
    host.advance_timers(20);
    std::vector<uint8_t> frame;
    expect(host.snapshot(created.id, "", &frame, nullptr).empty(), "snapshot");
    if (is_rgb(pixel(frame, talker::strip_x_for_column(191), 0), 0, 255, 0)) {
      green = true;
      for (int x = 128; x < 192; ++x)
        expect(is_rgb(pixel(frame, x, 20), 0, 0, 0), "host frame leaves the lid dark");
      break;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  expect(green, "the host paints the live column green");
  expect(host.stop_process(created.id, "", nullptr).empty(), "stop the listener");
}

}  // namespace

int run_talker_tests() {
  test_column_mapping_flip_and_offset();
  test_heatmap_stops();
  test_accumulation_and_render();
  test_timeline_scrolls();
  test_sst_json_stream();
  test_listener_accepts_a_split_frame();
  test_talker_is_not_reaped();
  test_host_socket_paints_a_green_line();
  if (g_failures == 0)
    std::cout << "PASS talker column, accumulate, json, timeline, indefinite\n";
  return g_failures;
}
