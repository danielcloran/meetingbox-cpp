#ifndef TIMEBOX_KIND_HPP
#define TIMEBOX_KIND_HPP

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

// One process kind. The host owns eight of these in the process table and
// calls advance() from the same tick that already drives timers. render()
// fills the 320x64 slot the present thread copies. A future kind is a new
// subclass; the tick, focus, and reap paths do not grow a switch on it.

struct TimeboxText {
  int x = 0;
  int y = 0;
  std::string text;
  uint8_t r = 255;
  uint8_t g = 255;
  uint8_t b = 255;
  uint8_t bg_r = 0;
  uint8_t bg_g = 0;
  uint8_t bg_b = 0;
  // Sequence frame to edit. -1 is the frame on screen. Tape ignores this.
  int frame_index = -1;
  // Glyph box to clear before drawing, in pixels. 0 uses the new text's own
  // width. A narrower replacement sets this to the old text's width so the
  // leftover cells are erased. It must be at least the new text's width.
  int box_w = 0;
};

struct TimeboxPatch {
  int x = 0;
  int y = 0;
  int w = 0;
  int h = 0;
  const uint8_t *rgb = nullptr;
  size_t nbytes = 0;
  int frame_index = -1;
};

struct TimeboxParams {
  bool has_speed = false;
  double speed_px_s = 0;
  bool has_direction = false;
  std::string direction;
  bool has_loop = false;
  bool loop = true;
  bool has_fps = false;
  double fps = 0;
  bool has_color = false;
  uint8_t r = 255;
  uint8_t g = 255;
  uint8_t b = 255;
  // Talker tracker. Ignored by timer, paint, tape, and sequence.
  bool has_view = false;
  std::string view;
  bool has_mic_flip = false;
  bool mic_flip = true;
  bool has_face_offset = false;
  int face_offset = 64;
  bool has_row_ms = false;
  int row_ms = 1000;
};

class ProcessKind {
 public:
  static constexpr int kWidth = 320;
  static constexpr int kHeight = 64;
  static constexpr int kBytes = kWidth * kHeight * 3;
  static constexpr int kMaxTapeWidth = 8192;
  static constexpr int kMaxSequenceFrames = 64;
  static constexpr int kMaxTextChars = 128;

  virtual ~ProcessKind() = default;

  virtual const char *name() const = 0;
  virtual void advance(long long dt_ms) = 0;
  virtual bool finished() const = 0;
  // No expiry. reap skips these even if finished() is true. They still
  // occupy a slot until stop_process. Tape sets this from its start flag.
  // Talker is always indefinite: a meeting has no end frame.
  virtual bool indefinite() const { return false; }
  // TCP port the talker is reading ODAS SST from. -1 when this kind does
  // not listen. 0 is not returned; the bound port is.
  virtual int sst_port() const { return -1; }
  // "cumulative" or "timeline" for a talker. Empty for every other kind.
  virtual std::string talker_view() const { return {}; }
  // Writes exactly kBytes. Black where this kind has no pixels yet.
  virtual void render(std::vector<uint8_t> &frame) const = 0;

  virtual bool accepts_paint() const { return false; }
  virtual int total_ms() const { return 0; }
  virtual int remaining_ms() const { return 0; }
  // Strip column at the left edge of the window. 0 when this kind does not scroll.
  virtual int scroll_px() const { return 0; }
  virtual int content_width() const { return 0; }

  // Append or replace pixels. complete is set when the buffer is full and
  // has been committed. A short chunk leaves the previous frame up.
  virtual std::string upload(int offset, int total_bytes, int width, const uint8_t *data,
                             size_t nbytes, bool &complete) {
    (void)offset;
    (void)total_bytes;
    (void)width;
    (void)data;
    (void)nbytes;
    complete = false;
    return "this process does not take an upload";
  }
  virtual std::string update_text(const TimeboxText &text) {
    (void)text;
    return "this process does not take text";
  }
  virtual std::string patch_region(const TimeboxPatch &patch) {
    (void)patch;
    return "this process does not take a patch";
  }
  virtual std::string set_params(const TimeboxParams &params) {
    (void)params;
    return "this process does not take params";
  }

  // paint_frame writes the source image. Only paint accepts it.
  virtual std::string paint(const uint8_t *rgb, size_t nbytes) {
    (void)rgb;
    (void)nbytes;
    return "process is not a paint process";
  }
};

// Talker start options. sst_port 9002 is the ODAS SST port. 0 picks a free
// port. -1 does not listen (tests feed frames in process). mic_flip and
// face_offset are the 2020 calibration; see timebox/talker.hpp.
struct TalkerOptions {
  std::string view = "cumulative";
  bool mic_flip = true;
  int face_offset = 64;
  int row_ms = 1000;
  int sst_port = 9002;
};

// seconds < 0 selects the timer default. direction is "left" or "right"
// (content motion). host_period_ms is the present/tick period; a sequence
// will not play faster than that. indefinite is valid for tape (the strip
// loops until stop) and for talker (always, the flag is not required).
// talker is read only when kind is "talker"; null uses TalkerOptions{}.
std::unique_ptr<ProcessKind> create_process_kind(const std::string &kind, int seconds,
                                                double speed_px_s, const std::string &direction,
                                                bool loop, double fps, int host_period_ms,
                                                bool indefinite, std::string &error,
                                                const TalkerOptions *talker = nullptr);

#endif
