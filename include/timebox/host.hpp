#ifndef TIMEBOX_HOST_HPP
#define TIMEBOX_HOST_HPP

#include "timebox/kind.hpp"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

class TimeboxStream;

// Latest-frame slots for a dumb box. One present thread copies the focused
// slot and draws it. Control calls only write slots; they do not wait for SDL.
// A missing or late frame keeps the pixels already on the LEDs.
//
// Every kind shares one tick. A timer, a tape that has scrolled off, or a
// sequence that played once is removed on the tick that finishes it, which
// frees its slot. An indefinite tape has no expiry: the reap path never
// removes it, and it still occupies one of the eight slots until
// timebox_stop. A talker is the same kind of process: it listens for ODAS
// until timebox_stop and is never reaped. If a finished process was focused,
// focus clears and the last frame stays on the LEDs until the next show or
// start. Paint stays until timebox_stop. Unfocused processes keep running
// until they finish or are stopped.

struct TimeboxProcess {
  int id = 0;
  std::string name;
  std::string kind;
  bool focused = false;
  int seconds = 0;
  int remaining_ms = 0;
  uint64_t frame_seq = 0;
  bool done = false;
  // Tape with no expiry. Stays until stop and still counts as a live slot.
  bool indefinite = false;
  // Tape column at the left of the window. 0 for kinds that do not scroll.
  int scroll_px = 0;
  int content_width = 0;
  // Talker SST listen port. -1 for every other kind, and for a talker that
  // was started with sst_port -1.
  int sst_port = -1;
  // "cumulative" or "timeline" when kind is talker. Empty otherwise.
  std::string talker_view;
};

struct TimeboxStatus {
  int focused_id = 0;
  std::string focused_name;
  int process_count = 0;
  int capacity = 0;
  uint64_t present_count = 0;
  bool present_running = false;
  bool sdl_ok = false;
};

// One present, stamped when the frame is published. Latency is measured from
// the update call to the first mark whose frame_seq includes that update.
struct TimeboxPresentMark {
  uint64_t count = 0;
  uint64_t frame_seq = 0;
  int64_t steady_ns = 0;
  int64_t system_ns = 0;
};

struct TimeboxPresented {
  std::vector<uint8_t> frame;
  uint64_t count = 0;
  uint64_t frame_seq = 0;
  int64_t steady_ns = 0;
  int64_t system_ns = 0;
};

class TimeboxHost {
 public:
  static constexpr int kCapacity = 8;
  static constexpr int kWidth = 320;
  static constexpr int kHeight = 64;
  static constexpr int kFrameBytes = kWidth * kHeight * 3;
  // Same 20 ms step as the timer demo's InterruptTimer (50 Hz).
  static constexpr int kPresentPeriodMs = 20;
  static constexpr int kDefaultTimerSeconds = 60;

  TimeboxHost();
  ~TimeboxHost();

  TimeboxHost(const TimeboxHost &) = delete;
  TimeboxHost &operator=(const TimeboxHost &) = delete;

  // present_loop draws the focused slot. timer_loop ticks every kind.
  // stream_port < 0 leaves the low-latency channel off. 0 picks a free port.
  void start(bool present_loop = true, bool timer_loop = true, int stream_port = -1);
  void shutdown();
  int stream_port() const;

  // seconds < 0 uses kDefaultTimerSeconds for a timer and is ignored otherwise.
  // speed, direction, and loop apply to tape. fps and loop apply to sequence.
  // indefinite applies to tape: no expiry, loops, and reap will not take the
  // slot. A talker is indefinite either way; the flag is not required.
  // talker is used only when kind is "talker". focus switches the LEDs and
  // does not stop any other process. Finished processes are dropped before
  // the name check and the slot allocation. Indefinite processes are not
  // finished, so they are not dropped. Eight live processes, indefinite or
  // not, still return "process table full (8)".
  std::string start_process(const std::string &kind, const std::string &name, int seconds, bool focus,
                            TimeboxProcess *created, double speed_px_s = 60.0,
                            const std::string &direction = "left", bool loop = true, double fps = 10.0,
                            bool indefinite = false, const TalkerOptions *talker = nullptr);
  std::string stop_process(int id, const std::string &name, TimeboxProcess *stopped);
  std::string show_process(int id, const std::string &name, TimeboxProcess *focused);
  // rgb is packed RGB888, kWidth * kHeight, no padding. Paint slots only.
  std::string paint_frame(int id, const uint8_t *rgb, size_t nbytes, TimeboxProcess *updated);

  // Chunked RGB888. width is the tape width; sequence ignores it and uses
  // total_bytes / kFrameBytes. complete is true once the buffer is committed
  // and the slot frame has been rebuilt.
  std::string upload_chunk(int id, int offset, int total_bytes, int width, const uint8_t *data,
                           size_t nbytes, bool *complete, TimeboxProcess *updated);
  // Applied to the source before this call returns. The present thread shows
  // the new pixels on its next iteration.
  std::string update_text(int id, const TimeboxText &text, TimeboxProcess *updated);
  std::string patch_region(int id, const TimeboxPatch &patch, TimeboxProcess *updated);
  std::string set_params(int id, const TimeboxParams &params, TimeboxProcess *updated);

  // id 0 and an empty name read the focused process.
  std::string snapshot(int id, const std::string &name, std::vector<uint8_t> *frame, TimeboxProcess *info);

  std::vector<TimeboxProcess> list_processes() const;
  TimeboxStatus status() const;

  // Test clock. The live loop uses InterruptTimer::tick instead.
  // Both paths remove a finished process on the tick that reaches the end.
  void advance_timers(long long dt_ms);

  uint64_t present_count() const;
  std::vector<uint8_t> presented_frame() const;
  TimeboxPresented presented() const;
  std::vector<TimeboxPresentMark> present_marks_since(uint64_t count) const;
  bool wait_present_count(uint64_t target, int timeout_ms) const;

  // Sleep inside the present thread after it has released the slot mutex.
  // host_test uses this to show paint_frame does not wait on present.
  void set_present_stall_ms(int ms);
  bool wait_until_present_busy(int timeout_ms) const;

 private:
  struct Slot {
    bool alive = false;
    int id = 0;
    std::string name;
    std::unique_ptr<ProcessKind> proc;
    std::vector<uint8_t> frame;
    uint64_t frame_seq = 0;
  };

  TimeboxProcess view_locked(const Slot &slot) const;
  int index_locked(int id, const std::string &name, std::string &error) const;
  // Caller holds mu_. Clears focus when the focused process is the one removed.
  std::vector<std::pair<std::string, int>> reap_done_locked();
  // Caller holds mu_. Rebuilds slot.frame from the kind. force_seq bumps
  // frame_seq even when the pixels did not change (an explicit update).
  void publish_locked(Slot &slot, bool force_seq);
  void on_tick(long long dt_ms);
  void present_loop();
  void timer_loop();
  bool wait_stop(int ms, const std::atomic<bool> &flag);

  mutable std::mutex mu_;
  Slot slots_[kCapacity];
  int next_id_ = 1;
  int focus_id_ = 0;
  bool loops_started_ = false;

  std::atomic<bool> stop_present_{false};
  std::atomic<bool> stop_timers_{false};
  std::mutex stop_mu_;
  std::condition_variable stop_cv_;

  mutable std::mutex present_mu_;
  mutable std::condition_variable present_cv_;
  std::vector<uint8_t> presented_;
  uint64_t present_count_ = 0;
  uint64_t present_frame_seq_ = 0;
  int64_t present_steady_ns_ = 0;
  int64_t present_system_ns_ = 0;
  std::deque<TimeboxPresentMark> present_marks_;
  std::atomic<bool> present_running_{false};
  std::atomic<bool> sdl_ok_{false};
  std::atomic<int> present_stall_ms_{0};
  std::atomic<bool> present_busy_{false};

  std::thread present_thread_;
  std::thread timer_thread_;
  std::unique_ptr<TimeboxStream> stream_;
};

#endif
