#include "timebox/stream.hpp"

#include "json/json.h"
#include "timebox/base64.hpp"
#include "timebox/host.hpp"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cstring>
#include <memory>
#include <string>
#include <vector>

namespace {

constexpr size_t kMaxLineBytes = 6 * 1024 * 1024;

std::string dump(const Json::Value &value) {
  Json::StreamWriterBuilder builder;
  builder["indentation"] = "";
  builder["commentStyle"] = "None";
  std::string text = Json::writeString(builder, value);
  while (!text.empty() && (text.back() == '\n' || text.back() == '\r'))
    text.pop_back();
  return text;
}

bool parse_json(const std::string &line, Json::Value &root) {
  Json::CharReaderBuilder builder;
  builder["collectComments"] = false;
  const std::unique_ptr<Json::CharReader> reader(builder.newCharReader());
  std::string error;
  return reader->parse(line.data(), line.data() + line.size(), &root, &error) && root.isObject();
}

Json::Value fail(const std::string &message) {
  Json::Value value;
  value["ok"] = false;
  value["error"] = message;
  return value;
}

Json::Value ok_process(const TimeboxProcess &process, bool complete = true) {
  Json::Value value;
  value["ok"] = true;
  value["id"] = process.id;
  value["name"] = process.name;
  value["kind"] = process.kind;
  value["focused"] = process.focused;
  value["frame_seq"] = static_cast<Json::UInt64>(process.frame_seq);
  value["scroll_px"] = process.scroll_px;
  value["content_width"] = process.content_width;
  value["indefinite"] = process.indefinite;
  value["done"] = process.done;
  value["complete"] = complete;
  if (process.kind == "talker") {
    value["sst_port"] = process.sst_port;
    value["view"] = process.talker_view;
  }
  return value;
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

int field_int(const Json::Value &root, const char *key, int fallback) {
  if (root.isMember(key) && root[key].isInt())
    return root[key].asInt();
  return fallback;
}

bool color_byte(const Json::Value &value, uint8_t &out, std::string &error) {
  if (!value.isInt()) {
    error = "color channels must be integers";
    return false;
  }
  const int n = value.asInt();
  if (n < 0 || n > 255) {
    error = "color channels must be 0..255";
    return false;
  }
  out = static_cast<uint8_t>(n);
  return true;
}

std::string handle_line(TimeboxHost &host, const std::string &line) {
  Json::Value root;
  if (!parse_json(line, root))
    return dump(fail("parse error"));
  if (!root.isMember("op") || !root["op"].isString())
    return dump(fail("op is required"));
  const std::string op = root["op"].asString();

  if (op == "ping") {
    Json::Value value;
    value["ok"] = true;
    return dump(value);
  }

  if (op == "status" || op == "list") {
    const TimeboxStatus status = host.status();
    Json::Value value;
    value["ok"] = true;
    value["focused_id"] = status.focused_id;
    value["focused_name"] = status.focused_name;
    value["process_count"] = status.process_count;
    value["capacity"] = status.capacity;
    value["present_count"] = static_cast<Json::UInt64>(status.present_count);
    value["present_running"] = status.present_running;
    if (op == "list") {
      value["processes"] = Json::Value(Json::arrayValue);
      for (const auto &process : host.list_processes()) {
        Json::Value item = ok_process(process);
        value["processes"].append(std::move(item));
      }
    }
    return dump(value);
  }

  if (op == "start") {
    if (!root.isMember("kind") || !root["kind"].isString())
      return dump(fail("kind must be timer, paint, tape, sequence, or talker"));
    if (!root.isMember("name") || !root["name"].isString())
      return dump(fail("name is required"));
    int seconds = -1;
    if (root.isMember("seconds") && !root["seconds"].isNull()) {
      if (!root["seconds"].isInt())
        return dump(fail("seconds must be an integer"));
      seconds = root["seconds"].asInt();
    }
    const bool focus = !(root.isMember("focus") && root["focus"].isBool()) || root["focus"].asBool();
    double speed = 60;
    if (root.isMember("speed_px_s") && !root["speed_px_s"].isNull()) {
      if (!root["speed_px_s"].isNumeric())
        return dump(fail("speed_px_s must be a number"));
      speed = root["speed_px_s"].asDouble();
    }
    std::string direction = "left";
    if (root.isMember("direction") && !root["direction"].isNull()) {
      if (!root["direction"].isString())
        return dump(fail("direction must be left or right"));
      direction = root["direction"].asString();
    }
    bool loop = !(root.isMember("loop") && root["loop"].isBool()) || root["loop"].asBool();
    double fps = 10;
    if (root.isMember("fps") && !root["fps"].isNull()) {
      if (!root["fps"].isNumeric())
        return dump(fail("fps must be a number"));
      fps = root["fps"].asDouble();
    }
    bool indefinite = root.isMember("indefinite") && root["indefinite"].isBool() && root["indefinite"].asBool();
    const std::string kind = root["kind"].asString();
    TalkerOptions talker_opt;
    const TalkerOptions *talker = nullptr;
    if (kind == "talker") {
      if (root.isMember("view") && !root["view"].isNull()) {
        if (!root["view"].isString())
          return dump(fail("view must be cumulative or timeline"));
        talker_opt.view = root["view"].asString();
      }
      if (root.isMember("mic_flip") && !root["mic_flip"].isNull()) {
        if (!root["mic_flip"].isBool())
          return dump(fail("mic_flip must be a boolean"));
        talker_opt.mic_flip = root["mic_flip"].asBool();
      }
      if (root.isMember("face_offset") && !root["face_offset"].isNull()) {
        if (!root["face_offset"].isInt())
          return dump(fail("face_offset must be an integer"));
        talker_opt.face_offset = root["face_offset"].asInt();
      }
      if (root.isMember("row_ms") && !root["row_ms"].isNull()) {
        if (!root["row_ms"].isInt())
          return dump(fail("row_ms must be an integer"));
        talker_opt.row_ms = root["row_ms"].asInt();
      }
      if (root.isMember("sst_port") && !root["sst_port"].isNull()) {
        if (!root["sst_port"].isInt())
          return dump(fail("sst_port must be an integer"));
        talker_opt.sst_port = root["sst_port"].asInt();
      }
      talker = &talker_opt;
    }
    TimeboxProcess created;
    const std::string error = host.start_process(kind, root["name"].asString(), seconds, focus, &created, speed,
                                                 direction, loop, fps, indefinite, talker);
    if (!error.empty())
      return dump(fail(error));
    return dump(ok_process(created));
  }

  if (op == "stop" || op == "snapshot") {
    const int id = field_int(root, "process_id", field_int(root, "id", 0));
    std::string name;
    if (root.isMember("name") && root["name"].isString())
      name = root["name"].asString();
    if (op == "stop") {
      TimeboxProcess stopped;
      const std::string error = host.stop_process(id, name, &stopped);
      if (!error.empty())
        return dump(fail(error));
      Json::Value value = ok_process(stopped);
      value["stopped_id"] = stopped.id;
      return dump(value);
    }
    std::vector<uint8_t> frame;
    TimeboxProcess info;
    const std::string error = host.snapshot(id, name, &frame, &info);
    if (!error.empty())
      return dump(fail(error));
    Json::Value value = ok_process(info);
    value["width"] = TimeboxHost::kWidth;
    value["height"] = TimeboxHost::kHeight;
    value["encoding"] = "rgb888";
    value["frame_base64"] = timebox_base64_encode(frame.data(), frame.size());
    return dump(value);
  }

  const int id = field_int(root, "process_id", field_int(root, "id", 0));
  if (id == 0)
    return dump(fail("process_id is required"));

  if (op == "update_text") {
    if (!root.isMember("text") || !root["text"].isString())
      return dump(fail("text is required"));
    TimeboxText text;
    text.x = field_int(root, "x", 0);
    text.y = field_int(root, "y", 0);
    text.text = root["text"].asString();
    text.frame_index = field_int(root, "frame_index", -1);
    text.box_w = field_int(root, "box_w", 0);
    std::string error;
    if (root.isMember("r") || root.isMember("g") || root.isMember("b")) {
      if (!color_byte(root.get("r", 255), text.r, error) || !color_byte(root.get("g", 255), text.g, error) ||
          !color_byte(root.get("b", 255), text.b, error))
        return dump(fail(error));
    }
    if (root.isMember("bg_r") || root.isMember("bg_g") || root.isMember("bg_b")) {
      if (!color_byte(root.get("bg_r", 0), text.bg_r, error) ||
          !color_byte(root.get("bg_g", 0), text.bg_g, error) ||
          !color_byte(root.get("bg_b", 0), text.bg_b, error))
        return dump(fail(error));
    }
    TimeboxProcess updated;
    error = host.update_text(id, text, &updated);
    if (!error.empty())
      return dump(fail(error));
    return dump(ok_process(updated));
  }

  if (op == "patch_region") {
    if (!root.isMember("pixels_base64") || !root["pixels_base64"].isString())
      return dump(fail("pixels_base64 is required"));
    std::vector<uint8_t> rgb;
    std::string error;
    if (!timebox_base64_decode(root["pixels_base64"].asString(), rgb, error))
      return dump(fail(error));
    TimeboxPatch patch;
    patch.x = field_int(root, "x", 0);
    patch.y = field_int(root, "y", 0);
    patch.w = field_int(root, "w", 0);
    patch.h = field_int(root, "h", 0);
    patch.rgb = rgb.data();
    patch.nbytes = rgb.size();
    patch.frame_index = field_int(root, "frame_index", -1);
    TimeboxProcess updated;
    error = host.patch_region(id, patch, &updated);
    if (!error.empty())
      return dump(fail(error));
    return dump(ok_process(updated));
  }

  if (op == "set_params") {
    TimeboxParams params;
    std::string error;
    if (root.isMember("speed_px_s") && !root["speed_px_s"].isNull()) {
      if (!root["speed_px_s"].isNumeric())
        return dump(fail("speed_px_s must be a number"));
      params.has_speed = true;
      params.speed_px_s = root["speed_px_s"].asDouble();
    }
    if (root.isMember("direction") && !root["direction"].isNull()) {
      if (!root["direction"].isString())
        return dump(fail("direction must be left or right"));
      params.has_direction = true;
      params.direction = root["direction"].asString();
    }
    if (root.isMember("loop") && !root["loop"].isNull()) {
      if (!root["loop"].isBool())
        return dump(fail("loop must be a boolean"));
      params.has_loop = true;
      params.loop = root["loop"].asBool();
    }
    if (root.isMember("fps") && !root["fps"].isNull()) {
      if (!root["fps"].isNumeric())
        return dump(fail("fps must be a number"));
      params.has_fps = true;
      params.fps = root["fps"].asDouble();
    }
    if (root.isMember("color") && !root["color"].isNull()) {
      const Json::Value &color = root["color"];
      if (!color.isObject())
        return dump(fail("color must be {r,g,b}"));
      params.has_color = true;
      if (!color_byte(color.get("r", 255), params.r, error) ||
          !color_byte(color.get("g", 255), params.g, error) ||
          !color_byte(color.get("b", 255), params.b, error))
        return dump(fail(error));
    }
    if (root.isMember("view") && !root["view"].isNull()) {
      if (!root["view"].isString())
        return dump(fail("view must be cumulative or timeline"));
      params.has_view = true;
      params.view = root["view"].asString();
    }
    if (root.isMember("mic_flip") && !root["mic_flip"].isNull()) {
      if (!root["mic_flip"].isBool())
        return dump(fail("mic_flip must be a boolean"));
      params.has_mic_flip = true;
      params.mic_flip = root["mic_flip"].asBool();
    }
    if (root.isMember("face_offset") && !root["face_offset"].isNull()) {
      if (!root["face_offset"].isInt())
        return dump(fail("face_offset must be an integer"));
      params.has_face_offset = true;
      params.face_offset = root["face_offset"].asInt();
    }
    if (root.isMember("row_ms") && !root["row_ms"].isNull()) {
      if (!root["row_ms"].isInt())
        return dump(fail("row_ms must be an integer"));
      params.has_row_ms = true;
      params.row_ms = root["row_ms"].asInt();
    }
    TimeboxProcess updated;
    error = host.set_params(id, params, &updated);
    if (!error.empty())
      return dump(fail(error));
    return dump(ok_process(updated));
  }

  if (op == "upload") {
    if (!root.isMember("data_base64") || !root["data_base64"].isString())
      return dump(fail("data_base64 is required"));
    if (!root.isMember("total_bytes") || !root["total_bytes"].isInt())
      return dump(fail("total_bytes is required"));
    std::vector<uint8_t> rgb;
    std::string error;
    if (!timebox_base64_decode(root["data_base64"].asString(), rgb, error))
      return dump(fail(error));
    bool complete = false;
    TimeboxProcess updated;
    error = host.upload_chunk(id, field_int(root, "offset", 0), root["total_bytes"].asInt(),
                              field_int(root, "width", 0), rgb.data(), rgb.size(), &complete, &updated);
    if (!error.empty())
      return dump(fail(error));
    return dump(ok_process(updated, complete));
  }

  return dump(fail("unknown op: " + op));
}

}  // namespace

TimeboxStream::TimeboxStream(TimeboxHost &host) : host_(host) {}

TimeboxStream::~TimeboxStream() { shutdown(); }

bool TimeboxStream::listen(int port, std::string &error) {
  listen_fd_ = ::socket(AF_INET, SOCK_STREAM, 0);
  if (listen_fd_ < 0) {
    error = "socket failed";
    return false;
  }
  const int yes = 1;
  ::setsockopt(listen_fd_, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof yes);
  sockaddr_in addr;
  std::memset(&addr, 0, sizeof addr);
  addr.sin_family = AF_INET;
  addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  addr.sin_port = htons(static_cast<uint16_t>(port < 0 ? 0 : port));
  if (::bind(listen_fd_, reinterpret_cast<sockaddr *>(&addr), sizeof addr) != 0) {
    error = "bind failed";
    ::close(listen_fd_);
    listen_fd_ = -1;
    return false;
  }
  if (::listen(listen_fd_, 4) != 0) {
    error = "listen failed";
    ::close(listen_fd_);
    listen_fd_ = -1;
    return false;
  }
  sockaddr_in bound;
  socklen_t bound_len = sizeof bound;
  std::memset(&bound, 0, sizeof bound);
  if (::getsockname(listen_fd_, reinterpret_cast<sockaddr *>(&bound), &bound_len) != 0) {
    error = "getsockname failed";
    ::close(listen_fd_);
    listen_fd_ = -1;
    return false;
  }
  port_ = ntohs(bound.sin_port);
  accept_thread_ = std::thread([this] { accept_loop(); });
  return true;
}

void TimeboxStream::shutdown() {
  stop_.store(true);
  const int client = client_fd_.exchange(-1);
  if (client >= 0)
    ::shutdown(client, SHUT_RDWR);
  if (listen_fd_ >= 0) {
    ::shutdown(listen_fd_, SHUT_RDWR);
    ::close(listen_fd_);
    listen_fd_ = -1;
  }
  if (accept_thread_.joinable())
    accept_thread_.join();
}

void TimeboxStream::accept_loop() {
  while (!stop_.load()) {
    const int fd = ::accept(listen_fd_, nullptr, nullptr);
    if (fd < 0)
      break;
    const int one = 1;
    ::setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
    client_fd_.store(fd);
    client_loop(fd);
    client_fd_.store(-1);
    ::close(fd);
  }
}

void TimeboxStream::client_loop(int fd) {
  std::string pending;
  char buf[8192];
  while (!stop_.load()) {
    const ssize_t n = ::recv(fd, buf, sizeof buf, 0);
    if (n <= 0)
      break;
    pending.append(buf, static_cast<size_t>(n));
    if (pending.size() > kMaxLineBytes) {
      send_all(fd, "{\"ok\":false,\"error\":\"line too long\"}\n");
      break;
    }
    size_t nl = pending.find('\n');
    while (nl != std::string::npos) {
      std::string line = pending.substr(0, nl);
      pending.erase(0, nl + 1);
      if (!line.empty() && line.back() == '\r')
        line.pop_back();
      if (!line.empty()) {
        std::string response = handle_line(host_, line);
        response.push_back('\n');
        if (!send_all(fd, response))
          return;
      }
      nl = pending.find('\n');
    }
  }
}
