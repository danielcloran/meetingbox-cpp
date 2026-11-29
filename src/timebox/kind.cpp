#include "timebox/kind.hpp"

#include "graphics/graphics.hpp"
#include "graphics/timebox_timer.hpp"
#include "timebox/font8x16.hpp"
#include "timebox/talker.hpp"

#include <cmath>
#include <cstring>
#include <memory>

namespace {

constexpr int64_t kMicro = 1000000;
constexpr int kMaxTimerSeconds = 24 * 3600;
constexpr int kDefaultTimerSeconds = 60;
constexpr size_t kMaxChunkBytes = 4 * 1024 * 1024;

int64_t floor_div(int64_t a, int64_t b) {
  int64_t q = a / b;
  int64_t r = a % b;
  if (r != 0 && ((a < 0) != (b < 0)))
    --q;
  return q;
}

int positive_mod(int64_t value, int mod) {
  int64_t r = value % mod;
  if (r < 0)
    r += mod;
  return static_cast<int>(r);
}

uint8_t scale_channel(uint8_t sample, uint8_t tint) {
  return static_cast<uint8_t>((static_cast<unsigned>(sample) * tint) / 255);
}

struct Ingest {
  bool active = false;
  int total = 0;
  int width = 0;
  int filled = 0;
  std::vector<uint8_t> data;
  std::vector<uint8_t> got;
};

std::string ingest_chunk(Ingest &ingest, int offset, int total, int width, const uint8_t *data,
                         size_t nbytes, bool &complete) {
  complete = false;
  if (total <= 0)
    return "total_bytes must be positive";
  if (data == nullptr || nbytes == 0)
    return "empty upload chunk";
  if (nbytes > kMaxChunkBytes)
    return "upload chunk is too large";
  if (offset < 0 || static_cast<size_t>(offset) > static_cast<size_t>(total) ||
      nbytes > static_cast<size_t>(total) - static_cast<size_t>(offset))
    return "upload offset out of range";
  if (!ingest.active) {
    ingest.active = true;
    ingest.total = total;
    ingest.width = width;
    ingest.filled = 0;
    ingest.data.assign(static_cast<size_t>(total), 0);
    ingest.got.assign(static_cast<size_t>(total), 0);
  } else if (ingest.total != total || ingest.width != width) {
    return "upload total_bytes does not match";
  }
  for (size_t i = 0; i < nbytes; ++i) {
    const size_t at = static_cast<size_t>(offset) + i;
    if (!ingest.got[at]) {
      ingest.got[at] = 1;
      ++ingest.filled;
    }
    ingest.data[at] = data[i];
  }
  complete = ingest.filled == ingest.total;
  return {};
}

// One glyph. ASCII uses the 8x16 table. ▲ and ▼ are the extra cells.
const uint8_t *glyph_rows(uint32_t cp) {
  if (cp >= static_cast<uint32_t>(kFontFirst) && cp <= static_cast<uint32_t>(kFontLast))
    return kFont8x16[cp - kFontFirst];
  if (cp == 0x25B2)
    return kFontArrowUp;
  if (cp == 0x25BC)
    return kFontArrowDown;
  return nullptr;
}

bool next_codepoint(const std::string &text, size_t &index, uint32_t &cp) {
  if (index >= text.size())
    return false;
  const auto byte = static_cast<unsigned char>(text[index]);
  if (byte < 0x80) {
    cp = byte;
    ++index;
    return true;
  }
  if ((byte & 0xF0) == 0xE0 && index + 2 < text.size()) {
    const auto b1 = static_cast<unsigned char>(text[index + 1]);
    const auto b2 = static_cast<unsigned char>(text[index + 2]);
    if ((b1 & 0xC0) != 0x80 || (b2 & 0xC0) != 0x80)
      return false;
    cp = (static_cast<uint32_t>(byte & 0x0F) << 12) | (static_cast<uint32_t>(b1 & 0x3F) << 6) |
         static_cast<uint32_t>(b2 & 0x3F);
    index += 3;
    return true;
  }
  return false;
}

std::string decode_glyphs(const std::string &text, std::vector<uint32_t> &glyphs) {
  glyphs.clear();
  size_t index = 0;
  while (index < text.size()) {
    uint32_t cp = 0;
    if (!next_codepoint(text, index, cp) || glyph_rows(cp) == nullptr)
      return "text must be printable ASCII or ▲/▼";
    glyphs.push_back(cp);
    if (glyphs.size() > static_cast<size_t>(ProcessKind::kMaxTextChars))
      return "text is too long";
  }
  if (glyphs.empty())
    return "text is empty";
  return {};
}

// Clears the union of the old and new glyph boxes, then draws every row of
// each cell. A tight ink crop drops the baseline, which is where '.' lives
// and where '2' and '0' differ from '7' and 'A'.
std::string draw_text_rgb(std::vector<uint8_t> &buf, int buf_w, int buf_h, const TimeboxText &text) {
  std::vector<uint32_t> glyphs;
  const std::string decoded = decode_glyphs(text.text, glyphs);
  if (!decoded.empty())
    return decoded;
  const int text_w = static_cast<int>(glyphs.size()) * kFontW;
  if (text.box_w < 0)
    return "glyph box does not cover the text";
  const int clear_w = text.box_w == 0 ? text_w : text.box_w;
  if (clear_w < text_w)
    return "glyph box does not cover the text";
  if (text.x < 0 || text.y < 0 || text.x > buf_w - clear_w || text.y > buf_h - kFontH)
    return "text does not fit";
  for (int gy = 0; gy < kFontH; ++gy) {
    uint8_t *row = buf.data() + (static_cast<size_t>(text.y + gy) * static_cast<size_t>(buf_w) +
                                 static_cast<size_t>(text.x)) *
                                    3;
    for (int gx = 0; gx < clear_w; ++gx) {
      row[gx * 3] = text.bg_r;
      row[gx * 3 + 1] = text.bg_g;
      row[gx * 3 + 2] = text.bg_b;
    }
  }
  for (size_t i = 0; i < glyphs.size(); ++i) {
    const uint8_t *rows = glyph_rows(glyphs[i]);
    for (int gy = 0; gy < kFontH; ++gy) {
      const uint8_t bits = rows[gy];
      for (int gx = 0; gx < kFontW; ++gx) {
        if ((bits & (0x80 >> gx)) == 0)
          continue;
        uint8_t *px = buf.data() + (static_cast<size_t>(text.y + gy) * static_cast<size_t>(buf_w) +
                                    static_cast<size_t>(text.x + static_cast<int>(i) * kFontW + gx)) *
                                       3;
        px[0] = text.r;
        px[1] = text.g;
        px[2] = text.b;
      }
    }
  }
  return {};
}

// Copies every row of the rectangle. For a text change the rectangle is the
// full glyph box of the wider string (cell width times the longer length,
// and the full cell height), not the tight ink of either string.
std::string patch_rgb(std::vector<uint8_t> &buf, int buf_w, int buf_h, const TimeboxPatch &patch) {
  if (patch.w <= 0 || patch.h <= 0)
    return "patch does not fit";
  if (patch.x < 0 || patch.y < 0 || patch.x > buf_w - patch.w || patch.y > buf_h - patch.h)
    return "patch does not fit";
  const size_t need = static_cast<size_t>(patch.w) * static_cast<size_t>(patch.h) * 3;
  if (patch.rgb == nullptr || patch.nbytes != need)
    return "patch bytes do not match w*h*3";
  for (int row = 0; row < patch.h; ++row) {
    uint8_t *dst = buf.data() + (static_cast<size_t>(patch.y + row) * static_cast<size_t>(buf_w) +
                                 static_cast<size_t>(patch.x)) *
                                    3;
    const uint8_t *src = patch.rgb + static_cast<size_t>(row) * static_cast<size_t>(patch.w) * 3;
    std::memcpy(dst, src, static_cast<size_t>(patch.w) * 3);
  }
  return {};
}

void tint_copy(const uint8_t *src, uint8_t *dst, size_t n, uint8_t r, uint8_t g, uint8_t b) {
  if (r == 255 && g == 255 && b == 255) {
    std::memcpy(dst, src, n);
    return;
  }
  for (size_t i = 0; i < n; i += 3) {
    dst[i] = scale_channel(src[i], r);
    dst[i + 1] = scale_channel(src[i + 1], g);
    dst[i + 2] = scale_channel(src[i + 2], b);
  }
}

class TimerKind : public ProcessKind {
 public:
  explicit TimerKind(int total_ms) : total_ms_(total_ms), remaining_ms_(total_ms) {}

  const char *name() const override { return "timer"; }
  int total_ms() const override { return total_ms_; }
  int remaining_ms() const override { return remaining_ms_; }
  bool finished() const override { return total_ms_ > 0 && remaining_ms_ <= 0; }

  void advance(long long dt_ms) override {
    if (dt_ms < 0)
      dt_ms = 0;
    if (total_ms_ > 0 && dt_ms > 0 && remaining_ms_ > 0) {
      if (dt_ms >= remaining_ms_)
        remaining_ms_ = 0;
      else
        remaining_ms_ -= static_cast<int>(dt_ms);
    }
  }

  void render(std::vector<uint8_t> &frame) const override {
    graphics::GraphicsContext ctx(kWidth, kHeight);
    graphics::paint_timebox_timer(ctx, remaining_ms_, total_ms_);
    const auto &px = ctx.get_pixels();
    frame.resize(static_cast<size_t>(kBytes));
    for (size_t i = 0; i < px.size(); ++i) {
      frame[i * 3] = px[i].r;
      frame[i * 3 + 1] = px[i].g;
      frame[i * 3 + 2] = px[i].b;
    }
  }

 private:
  int total_ms_ = 0;
  int remaining_ms_ = 0;
};

class PaintKind : public ProcessKind {
 public:
  PaintKind() : source_(static_cast<size_t>(kBytes), 0) {}

  const char *name() const override { return "paint"; }
  bool accepts_paint() const override { return true; }
  bool finished() const override { return false; }
  void advance(long long) override {}
  int content_width() const override { return kWidth; }

  void render(std::vector<uint8_t> &frame) const override {
    frame.resize(static_cast<size_t>(kBytes));
    tint_copy(source_.data(), frame.data(), source_.size(), tint_r_, tint_g_, tint_b_);
  }

  std::string paint(const uint8_t *rgb, size_t nbytes) override {
    if (rgb == nullptr || nbytes != static_cast<size_t>(kBytes))
      return "frame must be 320x64 RGB888 (61440 bytes)";
    std::memcpy(source_.data(), rgb, static_cast<size_t>(kBytes));
    return {};
  }

  std::string update_text(const TimeboxText &text) override {
    if (text.frame_index > 0)
      return "paint has no frames";
    return draw_text_rgb(source_, kWidth, kHeight, text);
  }

  std::string patch_region(const TimeboxPatch &patch) override {
    if (patch.frame_index > 0)
      return "paint has no frames";
    return patch_rgb(source_, kWidth, kHeight, patch);
  }

  std::string set_params(const TimeboxParams &params) override {
    if (params.has_speed || params.has_direction || params.has_loop || params.has_fps)
      return "paint has no playback params";
    if (!params.has_color)
      return "no params";
    tint_r_ = params.r;
    tint_g_ = params.g;
    tint_b_ = params.b;
    return {};
  }

 private:
  std::vector<uint8_t> source_;
  uint8_t tint_r_ = 255;
  uint8_t tint_g_ = 255;
  uint8_t tint_b_ = 255;
};

class TapeKind : public ProcessKind {
 public:
  TapeKind(double speed_px_s, int direction, bool loop, bool indefinite)
      : direction_(direction),
        loop_(loop || indefinite),
        indefinite_(indefinite),
        speed_upx_s_(speed_to_micro(speed_px_s)) {}

  const char *name() const override { return "tape"; }
  bool indefinite() const override { return indefinite_; }
  bool finished() const override { return indefinite_ ? false : finished_; }
  int content_width() const override { return width_; }

  int scroll_px() const override {
    if (width_ <= 0)
      return 0;
    const int64_t origin = floor_div(offset_upx_, kMicro);
    if (loop_ || indefinite_)
      return positive_mod(origin, width_);
    if (origin > 1000000000 || origin < -1000000000)
      return 0;
    return static_cast<int>(origin);
  }

  void advance(long long dt_ms) override {
    if ((!indefinite_ && finished_) || width_ <= 0 || dt_ms <= 0 || speed_upx_s_ == 0)
      return;
    if (dt_ms > 24LL * 3600 * 1000)
      dt_ms = 24LL * 3600 * 1000;
    const __int128 delta = static_cast<__int128>(direction_) * speed_upx_s_ * dt_ms / 1000;
    offset_upx_ += static_cast<int64_t>(delta);
    // Indefinite tapes loop forever. They never set finished_, so the reap
    // path has nothing to remove until timebox_stop.
    if (loop_ || indefinite_) {
      wrap_offset();
      return;
    }
    // Left: the strip's right edge has left the window. Right: its left edge
    // has left the far side of the 320-wide window, so the window is empty.
    const int64_t origin = floor_div(offset_upx_, kMicro);
    if ((direction_ > 0 && origin >= width_) ||
        (direction_ < 0 && origin <= -static_cast<int64_t>(kWidth)))
      finished_ = true;
  }

  void render(std::vector<uint8_t> &frame) const override {
    frame.assign(static_cast<size_t>(kBytes), 0);
    if (width_ <= 0 || strip_.size() != static_cast<size_t>(width_) * kHeight * 3)
      return;
    const int64_t origin = floor_div(offset_upx_, kMicro);
    for (int y = 0; y < kHeight; ++y) {
      for (int x = 0; x < kWidth; ++x) {
        const int64_t src = origin + x;
        int sx = 0;
        if (loop_ || indefinite_) {
          sx = positive_mod(src, width_);
        } else if (src < 0 || src >= width_) {
          continue;
        } else {
          sx = static_cast<int>(src);
        }
        const uint8_t *sample =
            strip_.data() + (static_cast<size_t>(y) * static_cast<size_t>(width_) + static_cast<size_t>(sx)) * 3;
        uint8_t *out =
            frame.data() + (static_cast<size_t>(y) * static_cast<size_t>(kWidth) + static_cast<size_t>(x)) * 3;
        out[0] = scale_channel(sample[0], tint_r_);
        out[1] = scale_channel(sample[1], tint_g_);
        out[2] = scale_channel(sample[2], tint_b_);
      }
    }
  }

  std::string upload(int offset, int total_bytes, int width, const uint8_t *data, size_t nbytes,
                     bool &complete) override {
    complete = false;
    if (width < 1 || width > kMaxTapeWidth)
      return "tape width must be 1..8192";
    const int expect = width * kHeight * 3;
    if (total_bytes != expect)
      return "tape must be width*64*3 bytes";
    std::string error = ingest_chunk(ingest_, offset, total_bytes, width, data, nbytes, complete);
    if (!error.empty() || !complete)
      return error;
    strip_ = std::move(ingest_.data);
    width_ = width;
    ingest_ = Ingest{};
    finished_ = false;
    wrap_offset();
    return {};
  }

  std::string update_text(const TimeboxText &text) override {
    if (width_ <= 0)
      return "tape has no pixels yet";
    if (text.frame_index > 0)
      return "tape has no frames";
    return draw_text_rgb(strip_, width_, kHeight, text);
  }

  std::string patch_region(const TimeboxPatch &patch) override {
    if (width_ <= 0)
      return "tape has no pixels yet";
    if (patch.frame_index > 0)
      return "tape has no frames";
    return patch_rgb(strip_, width_, kHeight, patch);
  }

  std::string set_params(const TimeboxParams &params) override {
    if (params.has_fps)
      return "tape has no fps";
    if (params.has_loop && indefinite_ && !params.loop)
      return "indefinite tape has no expiry";
    if (!params.has_speed && !params.has_direction && !params.has_loop && !params.has_color)
      return "no params";
    if (params.has_speed) {
      if (!(params.speed_px_s >= 0 && params.speed_px_s <= 100000))
        return "speed_px_s must be 0..100000";
      speed_upx_s_ = speed_to_micro(params.speed_px_s);
    }
    if (params.has_direction) {
      const int dir = direction_from(params.direction);
      if (dir == 0)
        return "direction must be left or right";
      direction_ = dir;
    }
    if (params.has_loop)
      loop_ = params.loop;
    if (params.has_color) {
      tint_r_ = params.r;
      tint_g_ = params.g;
      tint_b_ = params.b;
    }
    if (loop_)
      wrap_offset();
    return {};
  }

 private:
  static int64_t speed_to_micro(double px_s) { return static_cast<int64_t>(std::llround(px_s * kMicro)); }

  static int direction_from(const std::string &text) {
    if (text == "left")
      return 1;
    if (text == "right")
      return -1;
    return 0;
  }

  void wrap_offset() {
    if (width_ <= 0)
      return;
    const int64_t span = static_cast<int64_t>(width_) * kMicro;
    offset_upx_ %= span;
    if (offset_upx_ < 0)
      offset_upx_ += span;
  }

  int direction_ = 1;
  bool loop_ = true;
  bool indefinite_ = false;
  bool finished_ = false;
  int width_ = 0;
  int64_t speed_upx_s_ = 0;
  int64_t offset_upx_ = 0;
  uint8_t tint_r_ = 255;
  uint8_t tint_g_ = 255;
  uint8_t tint_b_ = 255;
  std::vector<uint8_t> strip_;
  Ingest ingest_;
};

class SequenceKind : public ProcessKind {
 public:
  SequenceKind(double fps, bool loop, int host_period_ms) : loop_(loop) { apply_fps(fps, host_period_ms); }

  const char *name() const override { return "sequence"; }
  bool finished() const override { return finished_; }
  int content_width() const override { return count_ > 0 ? kWidth : 0; }

  void advance(long long dt_ms) override {
    if (finished_ || count_ <= 0 || dt_ms <= 0 || period_us_ <= 0)
      return;
    if (dt_ms > 24LL * 3600 * 1000)
      dt_ms = 24LL * 3600 * 1000;
    accum_us_ += dt_ms * 1000;
    if (accum_us_ < period_us_)
      return;
    const int64_t steps = accum_us_ / period_us_;
    accum_us_ %= period_us_;
    if (loop_) {
      const int64_t sum = static_cast<int64_t>(index_) + steps;
      index_ = static_cast<int>(sum % count_);
      return;
    }
    if (static_cast<int64_t>(index_) + steps >= count_) {
      finished_ = true;
      index_ = count_ - 1;
      return;
    }
    index_ += static_cast<int>(steps);
  }

  void render(std::vector<uint8_t> &frame) const override {
    frame.assign(static_cast<size_t>(kBytes), 0);
    if (count_ <= 0 || index_ < 0 || index_ >= count_)
      return;
    const uint8_t *src = frames_.data() + static_cast<size_t>(index_) * static_cast<size_t>(kBytes);
    tint_copy(src, frame.data(), static_cast<size_t>(kBytes), tint_r_, tint_g_, tint_b_);
  }

  std::string upload(int offset, int total_bytes, int width, const uint8_t *data, size_t nbytes,
                     bool &complete) override {
    complete = false;
    (void)width;
    if (total_bytes <= 0 || total_bytes % kBytes != 0)
      return "sequence must be 1..64 frames of 320x64 RGB888";
    const int frames = total_bytes / kBytes;
    if (frames < 1 || frames > kMaxSequenceFrames)
      return "sequence must be 1..64 frames of 320x64 RGB888";
    std::string error = ingest_chunk(ingest_, offset, total_bytes, 0, data, nbytes, complete);
    if (!error.empty() || !complete)
      return error;
    frames_ = std::move(ingest_.data);
    count_ = frames;
    index_ = 0;
    accum_us_ = 0;
    finished_ = false;
    ingest_ = Ingest{};
    return {};
  }

  std::string update_text(const TimeboxText &text) override {
    uint8_t *frame = mutable_frame(text.frame_index);
    if (frame == nullptr)
      return count_ <= 0 ? "sequence has no pixels yet" : "frame_index out of range";
    std::vector<uint8_t> view(frame, frame + kBytes);
    const std::string error = draw_text_rgb(view, kWidth, kHeight, text);
    if (error.empty())
      std::memcpy(frame, view.data(), static_cast<size_t>(kBytes));
    return error;
  }

  std::string patch_region(const TimeboxPatch &patch) override {
    uint8_t *frame = mutable_frame(patch.frame_index);
    if (frame == nullptr)
      return count_ <= 0 ? "sequence has no pixels yet" : "frame_index out of range";
    std::vector<uint8_t> view(frame, frame + kBytes);
    const std::string error = patch_rgb(view, kWidth, kHeight, patch);
    if (error.empty())
      std::memcpy(frame, view.data(), static_cast<size_t>(kBytes));
    return error;
  }

  std::string set_params(const TimeboxParams &params) override {
    if (params.has_speed || params.has_direction)
      return "sequence has no scroll params";
    if (!params.has_fps && !params.has_loop && !params.has_color)
      return "no params";
    if (params.has_fps) {
      if (!(params.fps >= 1.0 && params.fps <= 240.0))
        return "fps must be 1..240";
      apply_fps(params.fps, host_period_ms_);
    }
    if (params.has_loop)
      loop_ = params.loop;
    if (params.has_color) {
      tint_r_ = params.r;
      tint_g_ = params.g;
      tint_b_ = params.b;
    }
    return {};
  }

 private:
  uint8_t *mutable_frame(int frame_index) {
    if (count_ <= 0)
      return nullptr;
    int index = frame_index < 0 ? index_ : frame_index;
    if (index < 0 || index >= count_)
      return nullptr;
    return frames_.data() + static_cast<size_t>(index) * static_cast<size_t>(kBytes);
  }

  void apply_fps(double fps, int host_period_ms) {
    host_period_ms_ = host_period_ms > 0 ? host_period_ms : 20;
    const double host_fps = 1000.0 / static_cast<double>(host_period_ms_);
    double play = fps;
    if (play > host_fps)
      play = host_fps;
    if (play < 1.0)
      play = 1.0;
    period_us_ = static_cast<int64_t>(std::llround(1000000.0 / play));
    if (period_us_ < 1)
      period_us_ = 1;
  }

  bool loop_ = true;
  bool finished_ = false;
  int count_ = 0;
  int index_ = 0;
  int host_period_ms_ = 20;
  int64_t period_us_ = 20000;
  int64_t accum_us_ = 0;
  uint8_t tint_r_ = 255;
  uint8_t tint_g_ = 255;
  uint8_t tint_b_ = 255;
  std::vector<uint8_t> frames_;
  Ingest ingest_;
};

class TalkerKind : public ProcessKind {
 public:
  TalkerKind(const TalkerOptions &opt, std::string &error)
      : tracker_(opt.mic_flip, opt.face_offset, opt.row_ms, opt.view) {
    if (opt.sst_port >= 0) {
      listener_ = std::make_unique<talker::SstListener>(tracker_, opt.sst_port, error);
      if (!error.empty())
        listener_.reset();
    }
  }

  const char *name() const override { return "talker"; }
  bool indefinite() const override { return true; }
  bool finished() const override { return false; }
  int sst_port() const override { return listener_ ? listener_->port() : -1; }
  std::string talker_view() const override { return tracker_.view(); }

  void advance(long long dt_ms) override { tracker_.advance(dt_ms); }

  void render(std::vector<uint8_t> &frame) const override { tracker_.render(frame); }

  std::string set_params(const TimeboxParams &params) override {
    if (params.has_speed || params.has_direction || params.has_fps || params.has_color)
      return "talker has no playback params";
    if (params.has_loop && !params.loop)
      return "talker has no expiry";
    if (!params.has_view && !params.has_mic_flip && !params.has_face_offset && !params.has_row_ms) {
      if (params.has_loop)
        return {};
      return "no params";
    }
    if (params.has_view && params.view != "cumulative" && params.view != "timeline")
      return "view must be cumulative or timeline";
    if (params.has_row_ms && (params.row_ms < 20 || params.row_ms > 3600000))
      return "row_ms must be 20..3600000";
    if (params.has_view)
      tracker_.set_view(params.view);
    if (params.has_mic_flip || params.has_face_offset) {
      const bool flip = params.has_mic_flip ? params.mic_flip : tracker_.mic_flip();
      const int offset = params.has_face_offset ? params.face_offset : tracker_.face_offset();
      // Later frames use the new calibration. Columns already summed stay
      // where they were written.
      tracker_.set_calibration(flip, offset);
    }
    if (params.has_row_ms)
      tracker_.set_row_ms(params.row_ms);
    return {};
  }

 private:
  // tracker_ is declared first so the listener thread is joined before the
  // tracker mutex is destroyed.
  talker::Tracker tracker_;
  std::unique_ptr<talker::SstListener> listener_;
};

int direction_value(const std::string &text, std::string &error) {
  if (text.empty() || text == "left")
    return 1;
  if (text == "right")
    return -1;
  error = "direction must be left or right";
  return 0;
}

}  // namespace

std::unique_ptr<ProcessKind> create_process_kind(const std::string &kind, int seconds,
                                                double speed_px_s, const std::string &direction,
                                                bool loop, double fps, int host_period_ms,
                                                bool indefinite, std::string &error,
                                                const TalkerOptions *talker) {
  if (indefinite && kind != "tape" && kind != "talker") {
    error = "only a tape or a talker can be indefinite";
    return nullptr;
  }
  if (kind == "timer") {
    const int sec = seconds < 0 ? kDefaultTimerSeconds : seconds;
    if (sec <= 0 || sec > kMaxTimerSeconds) {
      error = "seconds must be 1..86400";
      return nullptr;
    }
    return std::make_unique<TimerKind>(sec * 1000);
  }
  if (kind == "paint")
    return std::make_unique<PaintKind>();
  if (kind == "tape") {
    if (!(speed_px_s >= 0.0 && speed_px_s <= 100000.0)) {
      error = "speed_px_s must be 0..100000";
      return nullptr;
    }
    const int dir = direction_value(direction, error);
    if (!error.empty())
      return nullptr;
    return std::make_unique<TapeKind>(speed_px_s, dir, loop, indefinite);
  }
  if (kind == "sequence") {
    if (!(fps >= 1.0 && fps <= 240.0)) {
      error = "fps must be 1..240";
      return nullptr;
    }
    return std::make_unique<SequenceKind>(fps, loop, host_period_ms);
  }
  if (kind == "talker") {
    TalkerOptions opt = talker != nullptr ? *talker : TalkerOptions{};
    if (opt.view != "cumulative" && opt.view != "timeline") {
      error = "view must be cumulative or timeline";
      return nullptr;
    }
    if (opt.row_ms < 20 || opt.row_ms > 3600000) {
      error = "row_ms must be 20..3600000";
      return nullptr;
    }
    if (opt.sst_port < -1 || opt.sst_port > 65535) {
      error = "sst_port must be -1, 0, or 1..65535";
      return nullptr;
    }
    auto proc = std::make_unique<TalkerKind>(opt, error);
    if (!error.empty())
      return nullptr;
    return proc;
  }
  error = "kind must be timer, paint, tape, sequence, or talker";
  return nullptr;
}
