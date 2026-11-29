#ifndef TIMEBOX_STREAM_HPP
#define TIMEBOX_STREAM_HPP

#include <atomic>
#include <string>
#include <thread>

class TimeboxHost;

// One TCP connection at a time, newline-delimited JSON. Same updates as the
// MCP tools, without a JSON-RPC envelope, so a price change is one write.
// Also start, stop (by id or name), list, snapshot, status, and ping.
// Bound to 127.0.0.1. port 0 asks the kernel for a free port.
class TimeboxStream {
 public:
  explicit TimeboxStream(TimeboxHost &host);
  ~TimeboxStream();

  TimeboxStream(const TimeboxStream &) = delete;
  TimeboxStream &operator=(const TimeboxStream &) = delete;

  bool listen(int port, std::string &error);
  void shutdown();
  int port() const { return port_; }

 private:
  void accept_loop();
  void client_loop(int fd);

  TimeboxHost &host_;
  std::atomic<bool> stop_{false};
  std::atomic<int> client_fd_{-1};
  int listen_fd_ = -1;
  int port_ = -1;
  std::thread accept_thread_;
};

#endif
