#include "timebox/talker.hpp"

#include "json/json.h"
#include "timebox/kind.hpp"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cmath>
#include <cstring>
#include <memory>

namespace talker {
namespace {

struct Stop {
  double r;
  double g;
  double b;
  double val;
};

// 2020 createDefaultHeatMapGradient. The comment in that file says the first
// stop is blue; the components are black.
constexpr Stop kStops[] = {
    {0, 0, 0, 0.0},
    {0, 1, 1, 0.25},
    {0, 1, 0, 0.5},
    {1, 1, 0, 0.75},
    {1, 0, 0, 1.0},
};

bool parse_json_value(const char *begin, const char *end, Json::Value &root, std::string &error) {
  Json::CharReaderBuilder builder;
  builder["collectComments"] = false;
  const std::unique_ptr<Json::CharReader> reader(builder.newCharReader());
  return reader->parse(begin, end, &root, &error);
}

float numeric_field(const Json::Value &item, const char *key, bool &ok) {
  if (!item.isMember(key) || !item[key].isNumeric()) {
    ok = false;
    return 0;
  }
  return item[key].asFloat();
}

ParsedFrame frame_from_json(const Json::Value &root) {
  ParsedFrame frame;
  if (!root.isObject() || !root.isMember("src") || !root["src"].isArray())
    return frame;
  const Json::Value &src = root["src"];
  for (Json::ArrayIndex i = 0; i < src.size(); ++i) {
    const Json::Value &item = src[i];
    if (!item.isObject())
      continue;
    Source source;
    if (item.isMember("id") && item["id"].isNumeric())
      source.id = item["id"].asInt();
    bool has_x = true;
    bool has_y = true;
    source.x = numeric_field(item, "x", has_x);
    source.y = numeric_field(item, "y", has_y);
    if (!has_x || !has_y)
      continue;
    bool has_z = true;
    bool has_activity = true;
    const float z = numeric_field(item, "z", has_z);
    const float activity = numeric_field(item, "activity", has_activity);
    if (has_z)
      source.z = z;
    if (has_activity)
      source.activity = activity;
    frame.sources.push_back(source);
  }
  return frame;
}

// End offset of the object that opens at `open`, or npos when the closer
// has not arrived yet. Strings and escapes are skipped so a brace inside
// a tag cannot close the object.
size_t object_end(const std::string &in, size_t open) {
  int depth = 0;
  bool in_string = false;
  bool escape = false;
  for (size_t i = open; i < in.size(); ++i) {
    const char c = in[i];
    if (in_string) {
      if (escape) {
        escape = false;
        continue;
      }
      if (c == '\\') {
        escape = true;
        continue;
      }
      if (c == '"')
        in_string = false;
      continue;
    }
    if (c == '"') {
      in_string = true;
      continue;
    }
    if (c == '{') {
      ++depth;
    } else if (c == '}') {
      --depth;
      if (depth == 0)
        return i + 1;
    }
  }
  return std::string::npos;
}

void paint_column(std::vector<uint8_t> &frame, int column, int y0, int y1, uint8_t r, uint8_t g,
                  uint8_t b) {
  const int x = strip_x_for_column(column);
  if (x < 0)
    return;
  if (y0 < 0)
    y0 = 0;
  if (y1 > ProcessKind::kHeight)
    y1 = ProcessKind::kHeight;
  for (int y = y0; y < y1; ++y) {
    uint8_t *px = frame.data() + (static_cast<size_t>(y) * ProcessKind::kWidth + static_cast<size_t>(x)) * 3;
    px[0] = r;
    px[1] = g;
    px[2] = b;
  }
}

void smoothed_columns(const std::vector<float> &heat, std::vector<float> &out) {
  const int n = static_cast<int>(heat.size());
  out.assign(static_cast<size_t>(n), 0);
  if (n == 0)
    return;
  const int half = kSmoothingWidth / 2;
  float sum = 0;
  for (int index = 0; index < n; ++index) {
    if (index == 0) {
      for (int tap = -half; tap <= half; ++tap)
        sum += heat[static_cast<size_t>(circular_index(index + tap, n))];
    } else {
      // Same sliding update as the 2020 draw: add the tap entering on the
      // right, drop the tap that left on the left.
      sum += heat[static_cast<size_t>(circular_index(index + half, n))];
      sum -= heat[static_cast<size_t>(circular_index((index - half) - 1, n))];
    }
    out[static_cast<size_t>(index)] = sum / static_cast<float>(kSmoothingWidth + 1);
  }
}

}  // namespace

int circular_index(int index, int size) {
  if (size <= 0)
    return 0;
  int mod = index % size;
  if (mod < 0)
    mod += size;
  return mod;
}

int column_for_xy(float x, float y, int columns, bool mic_flip, int face_offset) {
  if (columns <= 0)
    return 0;
  int angle = static_cast<int>(std::atan2(static_cast<double>(y), static_cast<double>(x)) * 180.0 / kPi);
  if (angle < 0)
    angle += 360;
  if (angle >= 360)
    angle -= 360;
  int column = (angle * columns) / 360;
  if (column >= columns)
    column = columns - 1;
  if (column < 0)
    column = 0;
  if (mic_flip)
    column = (columns - 1) - column;
  return circular_index(column - face_offset, columns);
}

int strip_x_for_column(int column) {
  if (column < 0 || column >= kColumns)
    return -1;
  // Left 0..63 and Front 64..127 sit at the start of the strip. Right and
  // Back follow the lid, so they shift by one panel.
  if (column < kWall * 2)
    return column;
  return column + kWall;
}

void heatmap_color(float value, uint8_t &r, uint8_t &g, uint8_t &b) {
  double red = 0;
  double green = 0;
  double blue = 0;
  bool matched = false;
  constexpr int nstops = static_cast<int>(sizeof kStops / sizeof kStops[0]);
  for (int i = 0; i < nstops; ++i) {
    const Stop &curr = kStops[i];
    if (value < curr.val) {
      const Stop &prev = kStops[std::max(0, i - 1)];
      const double value_diff = prev.val - curr.val;
      const double fract = value_diff == 0 ? 0 : (static_cast<double>(value) - curr.val) / value_diff;
      red = (prev.r - curr.r) * fract + curr.r;
      green = (prev.g - curr.g) * fract + curr.g;
      blue = (prev.b - curr.b) * fract + curr.b;
      matched = true;
      break;
    }
  }
  if (!matched) {
    red = kStops[nstops - 1].r;
    green = kStops[nstops - 1].g;
    blue = kStops[nstops - 1].b;
  }
  r = static_cast<uint8_t>(255.0 * red);
  g = static_cast<uint8_t>(255.0 * green);
  b = static_cast<uint8_t>(255.0 * blue);
}

std::string consume_sst_stream(std::string &pending, std::vector<ParsedFrame> &frames) {
  frames.clear();
  std::string error;
  size_t from = 0;
  while (from < pending.size()) {
    while (from < pending.size() &&
           std::isspace(static_cast<unsigned char>(pending[from])))
      ++from;
    if (from >= pending.size())
      break;
    if (pending[from] != '{') {
      ++from;
      continue;
    }
    const size_t end = object_end(pending, from);
    if (end == std::string::npos)
      break;
    Json::Value root;
    std::string parse_error;
    if (!parse_json_value(pending.data() + from, pending.data() + end, root, parse_error) ||
        !root.isObject()) {
      error = parse_error.empty() ? "sst json is not an object" : "sst json: " + parse_error;
      from = end;
      continue;
    }
    frames.push_back(frame_from_json(root));
    from = end;
  }
  pending.erase(0, from);
  constexpr size_t kMaxPending = 256 * 1024;
  if (pending.size() > kMaxPending) {
    pending.clear();
    error = "sst json object is too large";
  }
  return error;
}

Tracker::Tracker(bool mic_flip, int face_offset, int row_ms, const std::string &view)
    : mic_flip_(mic_flip),
      face_offset_(face_offset),
      row_ms_(row_ms),
      timeline_(view == "timeline"),
      heatmap_(static_cast<size_t>(kColumns), 0),
      open_(static_cast<size_t>(kColumns), 0) {}

void Tracker::set_calibration(bool mic_flip, int face_offset) {
  std::lock_guard<std::mutex> lock(mu_);
  mic_flip_ = mic_flip;
  face_offset_ = face_offset;
}

void Tracker::set_view(const std::string &view) {
  std::lock_guard<std::mutex> lock(mu_);
  timeline_ = view == "timeline";
}

void Tracker::set_row_ms(int row_ms) {
  std::lock_guard<std::mutex> lock(mu_);
  row_ms_ = row_ms;
}

std::string Tracker::view() const {
  std::lock_guard<std::mutex> lock(mu_);
  return timeline_ ? "timeline" : "cumulative";
}

bool Tracker::mic_flip() const {
  std::lock_guard<std::mutex> lock(mu_);
  return mic_flip_;
}

int Tracker::face_offset() const {
  std::lock_guard<std::mutex> lock(mu_);
  return face_offset_;
}

int Tracker::row_ms() const {
  std::lock_guard<std::mutex> lock(mu_);
  return row_ms_;
}

void Tracker::ingest_frame(const std::vector<Source> &sources) {
  std::lock_guard<std::mutex> lock(mu_);
  ingest_frame_unlocked(sources);
}

void Tracker::ingest_frame_unlocked(const std::vector<Source> &sources) {
  live_.clear();
  for (const Source &source : sources) {
    if (source.id == 0)
      continue;
    const int column = column_for_xy(source.x, source.y, kColumns, mic_flip_, face_offset_);
    heatmap_[static_cast<size_t>(column)] += source.activity;
    open_[static_cast<size_t>(column)] += source.activity;
    live_.push_back(column);
  }
  ++frames_seen_;
}

std::string Tracker::ingest_bytes(const char *data, size_t n) {
  std::lock_guard<std::mutex> lock(mu_);
  if (data != nullptr && n > 0)
    pending_.append(data, n);
  std::vector<ParsedFrame> frames;
  const std::string error = consume_sst_stream(pending_, frames);
  for (const ParsedFrame &frame : frames)
    ingest_frame_unlocked(frame.sources);
  return error;
}

void Tracker::advance(long long dt_ms) {
  std::lock_guard<std::mutex> lock(mu_);
  advance_unlocked(dt_ms);
}

void Tracker::advance_unlocked(long long dt_ms) {
  if (dt_ms <= 0 || row_ms_ <= 0)
    return;
  constexpr long long kDayMs = 24LL * 3600 * 1000;
  if (dt_ms > kDayMs)
    dt_ms = kDayMs;
  pending_ms_ += dt_ms;
  const long long steps = pending_ms_ / row_ms_;
  pending_ms_ %= row_ms_;
  if (steps <= 0)
    return;
  // A jump longer than the visible height scrolls every current row off.
  // Storing those empty rows would only pad the vector.
  if (steps >= ProcessKind::kHeight) {
    rows_.clear();
    std::fill(open_.begin(), open_.end(), 0);
    return;
  }
  for (long long i = 0; i < steps; ++i)
    commit_row_unlocked();
}

void Tracker::commit_row_unlocked() {
  rows_.push_back(open_);
  std::fill(open_.begin(), open_.end(), 0);
  // The open row occupies the bottom pixel, so 63 closed rows fill the rest.
  constexpr size_t kClosedCap = static_cast<size_t>(ProcessKind::kHeight - 1);
  if (rows_.size() > kClosedCap)
    rows_.erase(rows_.begin());
}

void Tracker::render(std::vector<uint8_t> &frame) const {
  std::lock_guard<std::mutex> lock(mu_);
  render_unlocked(frame);
}

void Tracker::render_unlocked(std::vector<uint8_t> &frame) const {
  frame.assign(static_cast<size_t>(ProcessKind::kBytes), 0);
  if (!timeline_) {
    std::vector<float> smooth;
    smoothed_columns(heatmap_, smooth);
    float highest = 0;
    float lowest = 100000;  // 2020 sentinel. Values above it take the other branch.
    for (float average : smooth) {
      if (average > highest)
        highest = average;
      else if (average < lowest)
        lowest = average;
    }
    const float range = highest - lowest;
    for (int column = 0; column < kColumns; ++column) {
      const float average = smooth[static_cast<size_t>(column)];
      float percent = 0;
      if (average > 0) {
        // A flat positive field makes the 2020 divisor zero. Paint it hot.
        if (range == 0)
          percent = 1;
        else
          percent = (average - lowest) / range;
      }
      if (percent < 0)
        percent = 0;
      if (percent > 1)
        percent = 1;
      uint8_t r = 0;
      uint8_t g = 0;
      uint8_t b = 0;
      heatmap_color(percent, r, g, b);
      paint_column(frame, column, 0, ProcessKind::kHeight, r, g, b);
    }
    for (int column : live_)
      paint_column(frame, column, 0, ProcessKind::kHeight, 0, 255, 0);
    return;
  }

  const int closed = static_cast<int>(rows_.size());
  const int shown = closed + 1;
  const int y0 = ProcessKind::kHeight - shown;
  float hottest = 0;
  for (const auto &row : rows_) {
    for (float value : row)
      hottest = std::max(hottest, value);
  }
  for (float value : open_)
    hottest = std::max(hottest, value);
  auto paint_row = [&](const std::vector<float> &row, int y, bool live_row) {
    for (int column = 0; column < kColumns; ++column) {
      const float value = row[static_cast<size_t>(column)];
      float percent = 0;
      if (value > 0 && hottest > 0)
        percent = value / hottest;
      if (percent < 0)
        percent = 0;
      if (percent > 1)
        percent = 1;
      uint8_t r = 0;
      uint8_t g = 0;
      uint8_t b = 0;
      heatmap_color(percent, r, g, b);
      paint_column(frame, column, y, y + 1, r, g, b);
    }
    if (live_row) {
      for (int column : live_)
        paint_column(frame, column, y, y + 1, 0, 255, 0);
    }
  };
  for (int i = 0; i < closed; ++i)
    paint_row(rows_[static_cast<size_t>(i)], y0 + i, false);
  paint_row(open_, y0 + closed, true);
}

std::vector<float> Tracker::heatmap() const {
  std::lock_guard<std::mutex> lock(mu_);
  return heatmap_;
}

std::vector<int> Tracker::live_columns() const {
  std::lock_guard<std::mutex> lock(mu_);
  return live_;
}

int Tracker::frames_seen() const {
  std::lock_guard<std::mutex> lock(mu_);
  return frames_seen_;
}

SstListener::SstListener(Tracker &tracker, int port, std::string &error) : tracker_(tracker) {
  if (port < 0) {
    error = "sst port is not a listen port";
    return;
  }
  listen_fd_ = ::socket(AF_INET, SOCK_STREAM, 0);
  if (listen_fd_ < 0) {
    error = "sst socket failed";
    return;
  }
  const int yes = 1;
  ::setsockopt(listen_fd_, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof yes);
  sockaddr_in addr;
  std::memset(&addr, 0, sizeof addr);
  addr.sin_family = AF_INET;
  addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  addr.sin_port = htons(static_cast<uint16_t>(port));
  if (::bind(listen_fd_, reinterpret_cast<sockaddr *>(&addr), sizeof addr) != 0) {
    error = "sst bind failed on port " + std::to_string(port) + ": " + std::strerror(errno);
    ::close(listen_fd_);
    listen_fd_ = -1;
    return;
  }
  if (::listen(listen_fd_, 4) != 0) {
    error = "sst listen failed: " + std::string(std::strerror(errno));
    ::close(listen_fd_);
    listen_fd_ = -1;
    return;
  }
  sockaddr_in bound;
  socklen_t bound_len = sizeof bound;
  std::memset(&bound, 0, sizeof bound);
  if (::getsockname(listen_fd_, reinterpret_cast<sockaddr *>(&bound), &bound_len) != 0) {
    error = "sst getsockname failed";
    ::close(listen_fd_);
    listen_fd_ = -1;
    return;
  }
  port_ = ntohs(bound.sin_port);
  thread_ = std::thread([this] { accept_loop(); });
}

SstListener::~SstListener() {
  stop_.store(true);
  const int client = client_fd_.exchange(-1);
  if (client >= 0)
    ::shutdown(client, SHUT_RDWR);
  if (listen_fd_ >= 0) {
    ::shutdown(listen_fd_, SHUT_RDWR);
    ::close(listen_fd_);
    listen_fd_ = -1;
  }
  if (thread_.joinable())
    thread_.join();
}

void SstListener::accept_loop() {
  while (!stop_.load()) {
    const int fd = ::accept(listen_fd_, nullptr, nullptr);
    if (fd < 0)
      break;
    const int one = 1;
    ::setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
    client_fd_.store(fd);
    client_loop(fd);
    int expected = fd;
    client_fd_.compare_exchange_strong(expected, -1);
    ::close(fd);
  }
}

void SstListener::client_loop(int fd) {
  char buf[4096];
  while (!stop_.load()) {
    const ssize_t n = ::recv(fd, buf, sizeof buf, 0);
    if (n <= 0)
      break;
    tracker_.ingest_bytes(buf, static_cast<size_t>(n));
  }
}

}  // namespace talker
