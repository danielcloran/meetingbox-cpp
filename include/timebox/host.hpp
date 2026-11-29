#ifndef TIMEBOX_HOST_HPP
#define TIMEBOX_HOST_HPP

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

// Latest-frame slots for a dumb box. One present thread copies the focused
// slot and draws it through //media:present (HUB75 RpiRenderer on the Pi,
// SdlRenderer on the demo host). Control calls only write slots; they do not
// wait for present.
// A missing or late frame keeps the pixels already on the LEDs.
//
// A timer that reaches remaining_ms == 0 is removed on that tick, which frees
// its slot. If it was focused, focus clears and the last frame stays on the
// LEDs until the next show or start. Paint processes stay until timebox_stop.
// Unfocused processes keep running until they finish or are stopped.

struct TimeboxProcess {
  int id = 0;
  std::string name;
  std::string kind;
  bool focused = false;
  int seconds = 0;
  int remaining_ms = 0;
  uint64_t frame_seq = 0;
  bool done = false;
};

struct TimeboxStatus {
  int focused_id = 0;
  std::string focused_name;
  int process_count = 0;
  int capacity = 0;
  uint64_t present_count = 0;
  bool present_running = false;
  // Selected present backend finished init. Default host: headless SdlRenderer.
  bool sdl_ok = false;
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

  // present_loop draws the focused slot. timer_loop ticks InterruptTimer and
  // repaints every timer into its own slot, focused or not. A timer that
  // reaches zero is removed on that tick.
  void start(bool present_loop = true, bool timer_loop = true);
  void shutdown();

  // seconds < 0 uses kDefaultTimerSeconds for a timer and is ignored for paint.
  // focus switches the LEDs and does not stop any other process.
  // Finished timers are dropped before the name check and the slot allocation.
  // Eight live (not finished) processes still return "process table full (8)".
  std::string start_process(const std::string &kind, const std::string &name,
                            int seconds, bool focus, TimeboxProcess *created);
  // Removes a process that is still listed, live or not yet reaped.
  std::string stop_process(int id, const std::string &name, TimeboxProcess *stopped);
  std::string show_process(int id, const std::string &name, TimeboxProcess *focused);
  // rgb is packed RGB888, kWidth * kHeight, no padding. Paint slots only.
  std::string paint_frame(int id, const uint8_t *rgb, size_t nbytes,
                          TimeboxProcess *updated);
  // id 0 and an empty name read the focused process.
  std::string snapshot(int id, const std::string &name, std::vector<uint8_t> *frame,
                       TimeboxProcess *info);

  std::vector<TimeboxProcess> list_processes() const;
  TimeboxStatus status() const;

  // Test clock. The live loop uses InterruptTimer::tick instead.
  // Both paths remove a timer on the tick that reaches remaining_ms == 0.
  void advance_timers(long long dt_ms);

  uint64_t present_count() const;
  std::vector<uint8_t> presented_frame() const;
  bool wait_present_count(uint64_t target, int timeout_ms) const;

  // Sleep inside the present thread after it has released the slot mutex.
  // host_test uses this to show paint_frame does not wait on present.
  void set_present_stall_ms(int ms);
  bool wait_until_present_busy(int timeout_ms) const;

 private:
  enum class Kind { Timer, Paint };

  struct Slot {
    bool alive = false;
    int id = 0;
    std::string name;
    Kind kind = Kind::Paint;
    int total_ms = 0;
    int remaining_ms = 0;
    std::vector<uint8_t> frame;
    uint64_t frame_seq = 0;
  };

  TimeboxProcess view_locked(const Slot &slot) const;
  int index_locked(int id, const std::string &name, std::string &error) const;
  // Matches TimeboxProcess.done. Paint slots are never finished.
  bool finished_timer(const Slot &slot) const;
  // Caller holds mu_. Clears focus when the focused timer is the one removed.
  std::vector<std::pair<std::string, int>> reap_done_locked();
  void on_timer_draw(long long dt_ms);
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
  std::atomic<bool> present_running_{false};
  std::atomic<bool> sdl_ok_{false};
  std::atomic<int> present_stall_ms_{0};
  std::atomic<bool> present_busy_{false};

  std::thread present_thread_;
  std::thread timer_thread_;
};

#endif
