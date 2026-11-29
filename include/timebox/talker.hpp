#ifndef TIMEBOX_TALKER_HPP
#define TIMEBOX_TALKER_HPP

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

// Direction heatmap from the October 2020 TalkerTrackerProcess
// (64x64_TimeBox talkerTrackerProcess.cc, commit a227de74) and the later
// TimeBox_Xcode copy, which sets WIDTH to 256.
//
// ODAS SST (odaslive, respeaker_usb_4_mic_array.cfg) writes one JSON object
// per hop on 127.0.0.1:9002. A source with id 0 is an empty slot. The rest
// are atan2(y, x), in degrees, mapped onto 256 columns around the four
// 64-pixel walls. The lid is strip x 128..191 and is not a direction.
//
// Calibration, from the 2020 comments:
//   mic_flip (default true). The ReSpeaker was mounted upside down, so the
//     column is reversed: (columns - 1) - column. For 256 columns that is
//     255 - column, the expression in the 2020 source.
//   face_offset (default 64). Subtracted after the flip, then wrapped.
//     64 is one wall, the 2020 "offset for current box design".
// The 2020 wrap used modulo 255, so column 255 never accumulated and the
// circle was one short of the strip. This port wraps on 256 so each wall
// stays 64 columns and an offset of 64 is one face.

namespace talker {

constexpr int kColumns = 256;
constexpr int kWall = 64;
constexpr int kDefaultFaceOffset = 64;
constexpr int kDefaultRowMs = 1000;
constexpr int kDefaultSstPort = 9002;
// 2020 smoothingWidth. The window is -width/2..+width/2 inclusive (5 taps).
constexpr int kSmoothingWidth = 4;
// Same pi constant as talkerTrackerProcess.cc, not a longer expansion.
constexpr double kPi = 3.14159265;

struct Source {
  int id = 0;
  float x = 0;
  float y = 0;
  float z = 0;
  float activity = 0;
};

struct ParsedFrame {
  std::vector<Source> sources;
};

// Positive modulo. size <= 0 returns 0.
int circular_index(int index, int size);

// Integer degrees, truncating toward zero the way the 2020 cast does, then
// folded into 0..359. A negative fraction that truncates to 0 stays 0.
int column_for_xy(float x, float y, int columns = kColumns, bool mic_flip = true,
                  int face_offset = kDefaultFaceOffset);

// 256 direction columns land on Left, Front, Right, Back. The lid (strip
// x 128..191) is skipped. Returns -1 when column is outside 0..255.
int strip_x_for_column(int column);

// 2020 default heatmap: black, cyan, green, yellow, red. value is 0..1.
// Channels are int(255.0 * component), matching the 2020 cast.
void heatmap_color(float value, uint8_t &r, uint8_t &g, uint8_t &b);

// Pull every complete JSON object out of a byte stream. ODAS concatenates
// objects and a TCP read can split one. The unclosed tail stays in pending.
// A balanced object that is not JSON is skipped and described in the
// returned string. id 0 is kept; the tracker drops it.
std::string consume_sst_stream(std::string &pending, std::vector<ParsedFrame> &frames);

// Sums and the timeline. The listener and the host tick share one mutex.
class Tracker {
 public:
  Tracker(bool mic_flip = true, int face_offset = kDefaultFaceOffset,
          int row_ms = kDefaultRowMs, const std::string &view = "cumulative");

  void set_calibration(bool mic_flip, int face_offset);
  void set_view(const std::string &view);
  void set_row_ms(int row_ms);
  std::string view() const;
  bool mic_flip() const;
  int face_offset() const;
  int row_ms() const;

  // One ODAS frame. id 0 is ignored. An empty frame clears the live columns
  // and leaves the sums in place.
  void ingest_frame(const std::vector<Source> &sources);
  // Append socket bytes and ingest every complete object.
  std::string ingest_bytes(const char *data, size_t n);

  // Close timeline rows. A jump of 64 or more row periods drops history that
  // would already have scrolled off the 64-pixel height.
  void advance(long long dt_ms);

  // 320x64 RGB888. cumulative is the 2020 full-height bars plus a green line
  // on the latest talkers. timeline is one row per row_ms, newest at the
  // bottom, same gradient, green on the newest row's talkers.
  void render(std::vector<uint8_t> &frame) const;

  std::vector<float> heatmap() const;
  std::vector<int> live_columns() const;
  int frames_seen() const;

 private:
  void ingest_frame_unlocked(const std::vector<Source> &sources);
  void advance_unlocked(long long dt_ms);
  void commit_row_unlocked();
  void render_unlocked(std::vector<uint8_t> &frame) const;

  bool mic_flip_ = true;
  int face_offset_ = kDefaultFaceOffset;
  int row_ms_ = kDefaultRowMs;
  bool timeline_ = false;
  std::vector<float> heatmap_;
  std::vector<float> open_;
  std::vector<std::vector<float>> rows_;
  std::vector<int> live_;
  long long pending_ms_ = 0;
  int frames_seen_ = 0;
  std::string pending_;
  mutable std::mutex mu_;
};

// Listens on 127.0.0.1. port 0 asks the kernel for a free port. One client
// at a time; when it drops, the next connection is accepted. ODAS is the
// client. The destructor closes the socket and joins the thread.
class SstListener {
 public:
  SstListener(Tracker &tracker, int port, std::string &error);
  ~SstListener();

  SstListener(const SstListener &) = delete;
  SstListener &operator=(const SstListener &) = delete;

  int port() const { return port_; }

 private:
  void accept_loop();
  void client_loop(int fd);

  Tracker &tracker_;
  int listen_fd_ = -1;
  int port_ = -1;
  std::atomic<bool> stop_{false};
  std::atomic<int> client_fd_{-1};
  std::thread thread_;
};

}  // namespace talker

#endif
