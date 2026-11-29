#include "timebox/host.hpp"

#include "json/json.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <fstream>
#include <iostream>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace {

int64_t system_ns() {
  timespec ts;
  clock_gettime(CLOCK_REALTIME, &ts);
  return static_cast<int64_t>(ts.tv_sec) * 1000000000LL + ts.tv_nsec;
}

std::string read_file(const std::string &path) {
  std::ifstream in(path, std::ios::binary);
  std::ostringstream ss;
  ss << in.rdbuf();
  return ss.str();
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

std::string recv_line(int fd) {
  std::string line;
  char buf[1024];
  while (line.find('\n') == std::string::npos) {
    const ssize_t n = ::recv(fd, buf, sizeof buf, 0);
    if (n <= 0)
      break;
    line.append(buf, static_cast<size_t>(n));
    if (line.size() > 1024 * 1024)
      break;
  }
  return line;
}

int connect_stream(int port) {
  const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
  if (fd < 0)
    return -1;
  const int one = 1;
  ::setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
  sockaddr_in addr;
  std::memset(&addr, 0, sizeof addr);
  addr.sin_family = AF_INET;
  addr.sin_port = htons(static_cast<uint16_t>(port));
  addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  if (::connect(fd, reinterpret_cast<sockaddr *>(&addr), sizeof addr) != 0) {
    ::close(fd);
    return -1;
  }
  return fd;
}

double percentile(std::vector<double> values, double p) {
  if (values.empty())
    return -1;
  std::sort(values.begin(), values.end());
  const double rank = std::ceil(p / 100.0 * static_cast<double>(values.size()));
  size_t index = static_cast<size_t>(rank);
  if (index == 0)
    index = 1;
  if (index > values.size())
    index = values.size();
  return values[index - 1];
}

struct FpsResult {
  double fps = 0;
  uint64_t frames = 0;
  int64_t span_ns = 0;
  int64_t first_ns = 0;
  int64_t last_ns = 0;
};

FpsResult fps_from_marks(const std::vector<TimeboxPresentMark> &marks) {
  FpsResult result;
  if (marks.size() < 2)
    return result;
  result.frames = marks.back().count - marks.front().count;
  result.span_ns = marks.back().steady_ns - marks.front().steady_ns;
  result.first_ns = marks.front().steady_ns;
  result.last_ns = marks.back().steady_ns;
  if (result.span_ns > 0)
    result.fps = static_cast<double>(result.frames) * 1e9 / static_cast<double>(result.span_ns);
  return result;
}

bool upload_bytes(TimeboxHost &host, int id, const std::vector<uint8_t> &bytes, int width) {
  constexpr int kChunk = 48 * 1024;
  bool complete = false;
  for (size_t offset = 0; offset < bytes.size();) {
    const size_t n = std::min(static_cast<size_t>(kChunk), bytes.size() - offset);
    const std::string error =
        host.upload_chunk(id, static_cast<int>(offset), static_cast<int>(bytes.size()), width, bytes.data() + offset,
                          n, &complete, nullptr);
    if (!error.empty()) {
      std::cerr << "upload: " << error << "\n";
      return false;
    }
    offset += n;
  }
  return complete;
}

int run_fps(bool window, int seconds) {
  if (window) {
    ::unsetenv("SDL_VIDEODRIVER");
    ::setenv("TIMEBOX_WINDOW", "1", 1);
  }
  TimeboxHost host;
  host.start(true, true, -1);
  if (!host.wait_present_count(2, 5000)) {
    std::cerr << "present loop did not start\n";
    return 1;
  }
  TimeboxProcess tape;
  if (!host.start_process("tape", "fps", -1, true, &tape, 80, "left", true).empty())
    return 1;
  const int width = 640;
  std::vector<uint8_t> strip(static_cast<size_t>(width) * TimeboxHost::kHeight * 3, 0);
  for (int y = 0; y < TimeboxHost::kHeight; ++y) {
    for (int x = 0; x < width; ++x) {
      uint8_t *px = strip.data() + (static_cast<size_t>(y) * width + x) * 3;
      px[0] = static_cast<uint8_t>(x & 255);
      px[1] = static_cast<uint8_t>((x / 8) & 255);
      px[2] = 40;
    }
  }
  if (!upload_bytes(host, tape.id, strip, width))
    return 1;
  std::this_thread::sleep_for(std::chrono::milliseconds(200));
  const uint64_t start_count = host.present_count();
  std::this_thread::sleep_for(std::chrono::seconds(seconds));
  std::vector<TimeboxPresentMark> marks = host.present_marks_since(start_count);
  const FpsResult fps = fps_from_marks(marks);
  std::cout << "fps_window=" << (window ? "sdl" : "headless") << " fps=" << fps.fps
            << " frames=" << fps.frames << " span_ns=" << fps.span_ns << " marks=" << marks.size()
            << " sdl_ok=" << host.status().sdl_ok << "\n";
  host.shutdown();
  return fps.fps >= 45.0 ? 0 : 2;
}

struct Trial {
  double ms = 0;
  bool ok = false;
};

Trial one_update(TimeboxHost &host, int fd, const std::string &line, uint64_t &count_before) {
  Trial trial;
  count_before = host.present_count();
  const int64_t t0 = system_ns();
  if (!send_all(fd, line))
    return trial;
  const std::string response = recv_line(fd);
  Json::Value ack;
  Json::CharReaderBuilder builder;
  std::string error;
  const std::unique_ptr<Json::CharReader> reader(builder.newCharReader());
  if (!reader->parse(response.data(), response.data() + response.size(), &ack, &error) || !ack["ok"].asBool())
    return trial;
  const uint64_t seq = ack["frame_seq"].asUInt64();
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
  while (std::chrono::steady_clock::now() < deadline) {
    const std::vector<TimeboxPresentMark> marks = host.present_marks_since(count_before);
    for (const auto &mark : marks) {
      if (mark.frame_seq >= seq && mark.system_ns >= t0) {
        trial.ok = true;
        trial.ms = static_cast<double>(mark.system_ns - t0) / 1e6;
        return trial;
      }
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  return trial;
}

int run_latency(int trials) {
  ::unsetenv("TIMEBOX_WINDOW");
  TimeboxHost host;
  host.start(true, true, 0);
  if (!host.wait_present_count(2, 5000)) {
    std::cerr << "present loop did not start\n";
    return 1;
  }
  TimeboxProcess tape;
  if (!host.start_process("tape", "lat", -1, true, &tape, 0, "left", true).empty())
    return 1;
  const int width = 64;
  std::vector<uint8_t> strip(static_cast<size_t>(width) * TimeboxHost::kHeight * 3, 255);
  if (!upload_bytes(host, tape.id, strip, width))
    return 1;
  const int fd = connect_stream(host.stream_port());
  if (fd < 0) {
    std::cerr << "stream connect failed\n";
    return 1;
  }
  std::this_thread::sleep_for(std::chrono::milliseconds(100));

  std::vector<double> text_ms;
  std::vector<double> param_ms;
  int text_fail = 0;
  int param_fail = 0;
  uint64_t cursor = 0;
  const int warmup = 20;
  for (int i = 0; i < trials + warmup; ++i) {
    const bool red = (i % 2) == 0;
    const std::string text_line = std::string("{\"op\":\"update_text\",\"process_id\":") + std::to_string(tape.id) +
                                  ",\"x\":0,\"y\":16,\"text\":\"" + (red ? "A" : "B") + "\",\"r\":" +
                                  (red ? "255" : "0") + ",\"g\":0,\"b\":" + (red ? "0" : "255") + ",\"bg_r\":0,\"bg_g\":0,\"bg_b\":0}\n";
    Trial text = one_update(host, fd, text_line, cursor);
    if (i >= warmup) {
      if (text.ok)
        text_ms.push_back(text.ms);
      else
        ++text_fail;
    }
    const std::string param_line = std::string("{\"op\":\"set_params\",\"process_id\":") + std::to_string(tape.id) +
                                   ",\"color\":{\"r\":" + (red ? "0" : "255") + ",\"g\":0,\"b\":" +
                                   (red ? "255" : "0") + "}}\n";
    Trial param = one_update(host, fd, param_line, cursor);
    if (i >= warmup) {
      if (param.ok)
        param_ms.push_back(param.ms);
      else
        ++param_fail;
    }
  }
  ::close(fd);

  auto report = [](const char *name, const std::vector<double> &ms, int failed) {
    std::cout << name << " n=" << ms.size() << " fail=" << failed << " p50=" << percentile(ms, 50)
              << " p95=" << percentile(ms, 95) << " p99=" << percentile(ms, 99);
    if (!ms.empty()) {
      const auto mm = std::minmax_element(ms.begin(), ms.end());
      std::cout << " min=" << *mm.first << " max=" << *mm.second;
    }
    std::cout << "\n";
  };
  report("update_text", text_ms, text_fail);
  report("set_params", param_ms, param_fail);

  Json::Value out;
  auto dump_list = [&](const char *key, const std::vector<double> &ms, int failed) {
    out[key]["p50_ms"] = percentile(ms, 50);
    out[key]["p95_ms"] = percentile(ms, 95);
    out[key]["p99_ms"] = percentile(ms, 99);
    out[key]["fail"] = failed;
    out[key]["samples_ms"] = Json::Value(Json::arrayValue);
    for (double sample : ms)
      out[key]["samples_ms"].append(sample);
  };
  dump_list("update_text", text_ms, text_fail);
  dump_list("set_params", param_ms, param_fail);
  if (const char *path = std::getenv("TIMEBOX_LATENCY_JSON")) {
    std::ofstream file(path);
    Json::StreamWriterBuilder builder;
    builder["indentation"] = "  ";
    file << Json::writeString(builder, out);
  }
  host.shutdown();
  const bool ok = text_fail == 0 && param_fail == 0 && percentile(text_ms, 95) <= 100.0 &&
                  percentile(param_ms, 95) <= 100.0;
  return ok ? 0 : 3;
}

int run_ticker(const std::string &strip_path, const std::string &patch_path, int patch_x, int patch_y, int patch_w,
               int patch_h, int seconds, double change_at, const std::string &frames_dir, const std::string &stats_path,
               const std::string &live_fifo) {
  const std::string strip_bytes = read_file(strip_path);
  const std::string patch_bytes = read_file(patch_path);
  if (strip_bytes.size() % (TimeboxHost::kHeight * 3) != 0 || strip_bytes.empty()) {
    std::cerr << "strip size " << strip_bytes.size() << " is not width*64*3\n";
    return 1;
  }
  if (patch_bytes.size() != static_cast<size_t>(patch_w) * static_cast<size_t>(patch_h) * 3) {
    std::cerr << "patch size mismatch\n";
    return 1;
  }
  const int width = static_cast<int>(strip_bytes.size() / (TimeboxHost::kHeight * 3));
  TimeboxHost host;
  host.start(true, true, -1);
  if (!host.wait_present_count(2, 5000)) {
    std::cerr << "present loop did not start\n";
    return 1;
  }
  TimeboxProcess tape;
  const std::string started = host.start_process("tape", "nyse", -1, true, &tape, 48, "left", true);
  if (!started.empty()) {
    std::cerr << started << "\n";
    return 1;
  }
  std::vector<uint8_t> strip(strip_bytes.begin(), strip_bytes.end());
  if (!upload_bytes(host, tape.id, strip, width))
    return 1;
  std::cerr << "ticker uploaded width=" << width << " id=" << tape.id << "\n";

  std::mutex live_mu;
  std::vector<uint8_t> live_frame;
  uint64_t live_count = 0;
  std::atomic<bool> stop{false};
  std::thread live_writer;
  if (!live_fifo.empty()) {
    live_writer = std::thread([&, live_fifo] {
      const int fd = ::open(live_fifo.c_str(), O_WRONLY);
      if (fd < 0) {
        std::cerr << "live fifo open failed\n";
        return;
      }
      uint64_t sent = 0;
      std::vector<uint8_t> copy;
      while (!stop.load()) {
        {
          std::lock_guard<std::mutex> lock(live_mu);
          if (live_count != sent && live_frame.size() == static_cast<size_t>(TimeboxHost::kFrameBytes)) {
            copy = live_frame;
            sent = live_count;
          } else {
            copy.clear();
          }
        }
        if (copy.empty()) {
          std::this_thread::sleep_for(std::chrono::milliseconds(2));
          continue;
        }
        const uint8_t *bytes = copy.data();
        size_t left = copy.size();
        bool failed = false;
        while (left > 0) {
          const ssize_t n = ::write(fd, bytes, left);
          if (n < 0) {
            failed = true;
            break;
          }
          bytes += n;
          left -= static_cast<size_t>(n);
        }
        if (failed)
          break;
      }
      ::close(fd);
    });
  }

  std::vector<std::vector<uint8_t>> frames;
  std::vector<TimeboxPresentMark> captured;
  std::mutex frame_mu;
  std::thread recorder([&] {
    uint64_t seen = 0;
    while (!stop.load()) {
      TimeboxPresented sample = host.presented();
      if (sample.count > seen && sample.frame.size() == static_cast<size_t>(TimeboxHost::kFrameBytes)) {
        {
          std::lock_guard<std::mutex> lock(frame_mu);
          frames.push_back(sample.frame);
          captured.push_back(TimeboxPresentMark{sample.count, sample.frame_seq, sample.steady_ns, sample.system_ns});
        }
        {
          std::lock_guard<std::mutex> lock(live_mu);
          live_frame = sample.frame;
          live_count = sample.count;
        }
        seen = sample.count;
      } else {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
      }
    }
  });

  const auto t0 = std::chrono::steady_clock::now();
  std::this_thread::sleep_for(std::chrono::milliseconds(static_cast<int>(change_at * 1000)));
  const int64_t change_ns = system_ns();
  TimeboxPatch patch;
  patch.x = patch_x;
  patch.y = patch_y;
  patch.w = patch_w;
  patch.h = patch_h;
  std::vector<uint8_t> patch_rgb(patch_bytes.begin(), patch_bytes.end());
  patch.rgb = patch_rgb.data();
  patch.nbytes = patch_rgb.size();
  TimeboxProcess updated;
  const std::string patched = host.patch_region(tape.id, patch, &updated);
  if (!patched.empty())
    std::cerr << "patch: " << patched << "\n";
  else
    std::cerr << "price patched frame_seq=" << updated.frame_seq << " scroll_px=" << updated.scroll_px << "\n";
  const auto left = std::chrono::seconds(seconds) - (std::chrono::steady_clock::now() - t0);
  if (left.count() > 0)
    std::this_thread::sleep_for(left);
  stop.store(true);
  recorder.join();
  if (live_writer.joinable())
    live_writer.join();

  const uint64_t begin = captured.empty() ? 0 : captured.front().count;
  std::vector<TimeboxPresentMark> marks = host.present_marks_since(begin > 0 ? begin - 1 : 0);
  if (marks.size() > 10)
    marks.erase(marks.begin(), marks.begin() + 10);
  const FpsResult fps = fps_from_marks(marks);

  if (!frames_dir.empty()) {
    std::ofstream index(frames_dir + "/index.tsv");
    for (size_t i = 0; i < frames.size(); ++i) {
      const std::string path = frames_dir + "/f" + std::to_string(i) + ".rgb";
      std::ofstream out(path, std::ios::binary);
      out.write(reinterpret_cast<const char *>(frames[i].data()), static_cast<std::streamsize>(frames[i].size()));
      index << i << "\t" << captured[i].count << "\t" << captured[i].steady_ns << "\t" << captured[i].system_ns
            << "\t" << captured[i].frame_seq << "\n";
    }
  }

  Json::Value stats;
  stats["fps"] = fps.fps;
  stats["frames"] = static_cast<Json::UInt64>(fps.frames);
  stats["span_ns"] = static_cast<Json::Int64>(fps.span_ns);
  stats["captured_frames"] = static_cast<Json::UInt64>(frames.size());
  stats["change_unix_ns"] = static_cast<Json::Int64>(change_ns);
  stats["patch_error"] = patched;
  stats["width"] = width;
  stats["sdl_ok"] = host.status().sdl_ok;
  Json::StreamWriterBuilder builder;
  builder["indentation"] = "  ";
  const std::string json = Json::writeString(builder, stats);
  std::cout << json;
  if (!stats_path.empty()) {
    std::ofstream out(stats_path);
    out << json;
  }
  host.shutdown();
  return patched.empty() && fps.fps >= 45.0 ? 0 : 4;
}

}  // namespace

int main(int argc, char **argv) {
  std::string mode = "all";
  bool window = false;
  int seconds = 3;
  int trials = 100;
  std::string strip;
  std::string patch;
  int patch_x = 0, patch_y = 0, patch_w = 0, patch_h = 0;
  double change_at = 2.0;
  std::string frames_dir;
  std::string stats_path;
  std::string live_fifo;
  for (int i = 1; i < argc; ++i) {
    const std::string arg = argv[i];
    auto need = [&](const std::string &flag) {
      if (i + 1 >= argc) {
        std::cerr << "missing value for " << flag << "\n";
        std::exit(2);
      }
      return std::string(argv[++i]);
    };
    if (arg == "fps" || arg == "latency" || arg == "ticker" || arg == "all")
      mode = arg;
    else if (arg == "--window")
      window = true;
    else if (arg == "--seconds")
      seconds = std::atoi(need(arg).c_str());
    else if (arg == "--trials")
      trials = std::atoi(need(arg).c_str());
    else if (arg == "--strip")
      strip = need(arg);
    else if (arg == "--patch")
      patch = need(arg);
    else if (arg == "--patch-box") {
      const std::string box = need(arg);
      if (std::sscanf(box.c_str(), "%d,%d,%d,%d", &patch_x, &patch_y, &patch_w, &patch_h) != 4)
        return 2;
    } else if (arg == "--change-at")
      change_at = std::atof(need(arg).c_str());
    else if (arg == "--frames")
      frames_dir = need(arg);
    else if (arg == "--stats")
      stats_path = need(arg);
    else if (arg == "--live-fifo")
      live_fifo = need(arg);
    else {
      std::cerr << "unknown arg " << arg << "\n";
      return 2;
    }
  }
  if (mode == "fps")
    return run_fps(window, seconds);
  if (mode == "latency")
    return run_latency(trials);
  if (mode == "ticker")
    return run_ticker(strip, patch, patch_x, patch_y, patch_w, patch_h, seconds, change_at, frames_dir, stats_path,
                      live_fifo);
  const int fps_code = run_fps(false, seconds);
  const int lat_code = run_latency(trials);
  return fps_code != 0 ? fps_code : lat_code;
}
