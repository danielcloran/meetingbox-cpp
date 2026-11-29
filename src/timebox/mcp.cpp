#include "timebox/mcp.hpp"

#include "json/json.h"

#include <initializer_list>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace {

constexpr const char *kProtocol = "2024-11-05";

std::string dump(const Json::Value &value) {
  Json::StreamWriterBuilder builder;
  builder["indentation"] = "";
  builder["commentStyle"] = "None";
  std::string text = Json::writeString(builder, value);
  while (!text.empty() && (text.back() == '\n' || text.back() == '\r'))
    text.pop_back();
  return text;
}

bool parse_json(const std::string &line, Json::Value &root, std::string &error) {
  Json::CharReaderBuilder builder;
  builder["collectComments"] = false;
  const std::unique_ptr<Json::CharReader> reader(builder.newCharReader());
  return reader->parse(line.data(), line.data() + line.size(), &root, &error);
}

Json::Value rpc_error(const Json::Value &id, int code, const std::string &message) {
  Json::Value value;
  value["jsonrpc"] = "2.0";
  value["id"] = id;
  value["error"]["code"] = code;
  value["error"]["message"] = message;
  return value;
}

Json::Value tool_text(const Json::Value &id, const std::string &text, bool is_error) {
  Json::Value value;
  value["jsonrpc"] = "2.0";
  value["id"] = id;
  value["result"]["content"][0]["type"] = "text";
  value["result"]["content"][0]["text"] = text;
  value["result"]["isError"] = is_error;
  return value;
}

Json::Value tool_ok(const Json::Value &id, const Json::Value &payload) {
  return tool_text(id, dump(payload), false);
}

Json::Value tool_fail(const Json::Value &id, const std::string &message) {
  return tool_text(id, message, true);
}

int b64_value(char c) {
  if (c >= 'A' && c <= 'Z')
    return c - 'A';
  if (c >= 'a' && c <= 'z')
    return c - 'a' + 26;
  if (c >= '0' && c <= '9')
    return c - '0' + 52;
  if (c == '+')
    return 62;
  if (c == '/')
    return 63;
  return -1;
}

bool base64_decode(const std::string &in, std::vector<uint8_t> &out, std::string &error) {
  std::string text;
  text.reserve(in.size());
  for (char c : in) {
    if (c == '=' || b64_value(c) >= 0)
      text.push_back(c);
    else if (c == '\n' || c == '\r' || c == ' ')
      continue;
    else {
      error = "bad base64";
      return false;
    }
  }
  if (text.size() % 4 != 0) {
    error = "bad base64";
    return false;
  }
  out.clear();
  out.reserve(text.size() / 4 * 3);
  for (size_t i = 0; i < text.size(); i += 4) {
    int n[4] = {0, 0, 0, 0};
    int pad = 0;
    for (int j = 0; j < 4; ++j) {
      if (text[i + j] == '=') {
        ++pad;
      } else {
        n[j] = b64_value(text[i + j]);
        if (n[j] < 0 || pad > 0) {
          error = "bad base64";
          return false;
        }
      }
    }
    out.push_back(static_cast<uint8_t>((n[0] << 2) | (n[1] >> 4)));
    if (pad < 2)
      out.push_back(static_cast<uint8_t>(((n[1] & 15) << 4) | (n[2] >> 2)));
    if (pad < 1)
      out.push_back(static_cast<uint8_t>(((n[2] & 3) << 6) | n[3]));
  }
  return true;
}

std::string base64_encode(const uint8_t *data, size_t n) {
  static const char *table = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  std::string out;
  out.reserve((n + 2) / 3 * 4);
  size_t i = 0;
  for (; i + 3 <= n; i += 3) {
    const unsigned value = (static_cast<unsigned>(data[i]) << 16) |
                           (static_cast<unsigned>(data[i + 1]) << 8) |
                           static_cast<unsigned>(data[i + 2]);
    out.push_back(table[(value >> 18) & 63]);
    out.push_back(table[(value >> 12) & 63]);
    out.push_back(table[(value >> 6) & 63]);
    out.push_back(table[value & 63]);
  }
  if (n - i == 1) {
    const unsigned value = static_cast<unsigned>(data[i]) << 16;
    out.push_back(table[(value >> 18) & 63]);
    out.push_back(table[(value >> 12) & 63]);
    out.push_back('=');
    out.push_back('=');
  } else if (n - i == 2) {
    const unsigned value = (static_cast<unsigned>(data[i]) << 16) |
                           (static_cast<unsigned>(data[i + 1]) << 8);
    out.push_back(table[(value >> 18) & 63]);
    out.push_back(table[(value >> 12) & 63]);
    out.push_back(table[(value >> 6) & 63]);
    out.push_back('=');
  }
  return out;
}

Json::Value process_json(const TimeboxProcess &process) {
  Json::Value value;
  value["id"] = process.id;
  value["name"] = process.name;
  value["kind"] = process.kind;
  value["focused"] = process.focused;
  value["seconds"] = process.seconds;
  value["remaining_ms"] = process.remaining_ms;
  value["frame_seq"] = static_cast<Json::UInt64>(process.frame_seq);
  value["done"] = process.done;
  value["indefinite"] = process.indefinite;
  value["scroll_px"] = process.scroll_px;
  value["content_width"] = process.content_width;
  if (process.kind == "talker") {
    value["sst_port"] = process.sst_port;
    value["view"] = process.talker_view;
  }
  return value;
}

Json::Value prop(const char *type, const char *description) {
  Json::Value value;
  value["type"] = type;
  if (description)
    value["description"] = description;
  return value;
}

Json::Value schema(Json::Value properties, std::initializer_list<const char *> required) {
  Json::Value value;
  value["type"] = "object";
  value["properties"] = std::move(properties);
  value["required"] = Json::Value(Json::arrayValue);
  for (const char *name : required)
    value["required"].append(name);
  return value;
}

Json::Value tool_list() {
  Json::Value tools(Json::arrayValue);

  auto add = [&](const char *name, const char *description, Json::Value input) {
    Json::Value tool;
    tool["name"] = name;
    tool["description"] = description;
    tool["inputSchema"] = std::move(input);
    tools.append(std::move(tool));
  };

  add("timebox_status",
      "Report which process owns the LEDs, how many are running, and how many frames the present thread has shown.",
      schema(Json::Value(Json::objectValue), {}));

  add("timebox_list_processes",
      "List running processes. Finished timers are removed. Unfocused processes keep running until they finish or are stopped.",
      schema(Json::Value(Json::objectValue), {}));

  Json::Value start_props;
  start_props["kind"] = prop("string", "timer, paint, tape, sequence, or talker");
  start_props["kind"]["enum"] = Json::Value(Json::arrayValue);
  start_props["kind"]["enum"].append("timer");
  start_props["kind"]["enum"].append("paint");
  start_props["kind"]["enum"].append("tape");
  start_props["kind"]["enum"].append("sequence");
  start_props["kind"]["enum"].append("talker");
  start_props["name"] = prop("string", "Unique process name");
  start_props["seconds"] = prop("integer", "Timer length. Default 60. Ignored for paint, tape, and sequence.");
  start_props["focus"] = prop("boolean", "Show this process on the LEDs. Default true. Does not stop others.");
  start_props["speed_px_s"] = prop("number", "Tape scroll speed in pixels per second. Default 60. Ignored for other kinds.");
  start_props["direction"] = prop("string", "Tape direction: left (content moves left) or right. Default left.");
  start_props["loop"] = prop("boolean", "Tape and sequence. true repeats. false plays once, then the slot is reaped. Default true. Ignored when indefinite is true.");
  start_props["indefinite"] = prop(
      "boolean",
      "Tape only. true loops with no expiry: the reap path never removes it, and it still uses one of the 8 slots until timebox_stop. Default false. A talker is indefinite either way.");
  start_props["fps"] = prop("number", "Sequence playback rate, capped at the 50 Hz host tick. Default 10.");
  start_props["view"] = prop("string", "Talker picture: cumulative (2020 column bars) or timeline (time vs direction). Default cumulative.");
  start_props["mic_flip"] = prop(
      "boolean",
      "Talker calibration. true reverses the column because the ReSpeaker was mounted upside down. Default true.");
  start_props["face_offset"] = prop(
      "integer",
      "Talker calibration. Columns subtracted after the flip, then wrapped on 256. Default 64, one wall.");
  start_props["row_ms"] = prop(
      "integer",
      "Talker timeline row length in milliseconds, 20..3600000. Default 1000. The newest 64 rows stay on screen.");
  start_props["sst_port"] = prop(
      "integer",
      "Talker ODAS SST listen port on 127.0.0.1. Default 9002. 0 picks a free port. -1 does not listen.");
  add("timebox_start",
      "Start a timer, paint, tape, sequence, or talker process. At most 8 run at once. Finished timers, tapes, and sequences are dropped first so their slots can be reused; an indefinite tape is not finished and is not dropped. A talker has no expiry and is not dropped. Eight live processes still fail. focus defaults to true and does not stop other processes. Tape and sequence pixels arrive through timebox_upload. A talker reads ODAS SST JSON on 127.0.0.1:9002.",
      schema(std::move(start_props), {"kind", "name"}));

  Json::Value id_name;
  id_name["id"] = prop("integer", "Process id");
  id_name["name"] = prop("string", "Process name");
  add("timebox_stop",
      "Stop one process by id or name. Others keep running. Use this for a live process; a finished timer is already gone.",
      schema(id_name, {}));

  Json::Value show_props = id_name;
  add("timebox_show",
      "Focus the LEDs on a process by id or name. Does not stop the others.",
      schema(std::move(show_props), {}));

  Json::Value paint_props;
  paint_props["process_id"] = prop("integer", "Paint process id");
  paint_props["frame_base64"] = prop(
      "string", "Packed RGB888, 320x64, panels Left|Front|Top|Right|Back. Lid is panel 2.");
  add("timebox_paint_frame",
      "Store one RGB888 frame on a paint process. Works while that process is unfocused. Tape and sequence do not accept this; upload those once and then patch.",
      schema(std::move(paint_props), {"process_id", "frame_base64"}));

  Json::Value upload_props;
  upload_props["process_id"] = prop("integer", "Tape or sequence process id");
  upload_props["data_base64"] = prop("string", "Chunk of packed RGB888. Tape is one strip, height 64. Sequence is concatenated 320x64 frames.");
  upload_props["offset"] = prop("integer", "Byte offset of this chunk. Default 0. Chunks may arrive in any order.");
  upload_props["total_bytes"] = prop("integer", "Full payload size. Tape: width*64*3, width 1..8192. Sequence: N*61440, N 1..64.");
  upload_props["width"] = prop("integer", "Tape width in pixels. Required for tape. Ignored for sequence.");
  add("timebox_upload",
      "Upload tape or sequence pixels, in chunks when the strip is large. The previous frame stays up until the last byte arrives. A later upload replaces the pixels without restarting the process or resetting the scroll.",
      schema(std::move(upload_props), {"process_id", "data_base64", "total_bytes"}));

  Json::Value text_props;
  text_props["process_id"] = prop("integer", "Running process id");
  text_props["x"] = prop("integer", "Left edge, in source pixels. Tape uses strip coordinates.");
  text_props["y"] = prop("integer", "Top edge, in source pixels.");
  text_props["text"] = prop("string", "Printable ASCII, drawn in the host 8x16 font. The cell is cleared to the background first.");
  text_props["r"] = prop("integer", "Glyph red 0..255. Default 255.");
  text_props["g"] = prop("integer", "Glyph green 0..255. Default 255.");
  text_props["b"] = prop("integer", "Glyph blue 0..255. Default 255.");
  text_props["bg_r"] = prop("integer", "Cell background red. Default 0.");
  text_props["bg_g"] = prop("integer", "Cell background green. Default 0.");
  text_props["bg_b"] = prop("integer", "Cell background blue. Default 0.");
  text_props["frame_index"] = prop("integer", "Sequence frame to edit. Default -1, the frame on screen.");
  text_props["box_w"] = prop(
      "integer",
      "Glyph box to clear, in pixels. 0 uses the new text width. Set this to the old width when the new text is narrower so leftover glyphs are erased. Must be at least the new text width. Each glyph is a full 8x16 cell, including '.' and ▲/▼.");
  add("timebox_update_text",
      "Change text on a running tape, sequence, or paint process. Clears the full glyph box (the wider of the old and new strings, every row of the 8x16 cell) and draws into it. The present thread shows it on the next tick. Does not re-upload or restart.",
      schema(std::move(text_props), {"process_id", "text"}));

  Json::Value patch_props;
  patch_props["process_id"] = prop("integer", "Running process id");
  patch_props["x"] = prop("integer", "Left edge of the rectangle.");
  patch_props["y"] = prop("integer", "Top edge of the rectangle.");
  patch_props["w"] = prop("integer", "Width in pixels.");
  patch_props["h"] = prop("integer", "Height in pixels.");
  patch_props["pixels_base64"] = prop("string", "Packed RGB888, w*h*3 bytes, row-major.");
  patch_props["frame_index"] = prop("integer", "Sequence frame to edit. Default -1, the frame on screen. Use this to swap one frame.");
  add("timebox_patch_region",
      "Replace a rectangle of source pixels on a running process. For a price, w and h are the full glyph box of the wider string, not the tight ink of either price. Applied before the call returns; the next present shows it.",
      schema(std::move(patch_props), {"process_id", "w", "h", "pixels_base64"}));

  Json::Value param_props;
  param_props["process_id"] = prop("integer", "Running process id");
  param_props["speed_px_s"] = prop("number", "Tape speed in pixels per second, 0..100000.");
  param_props["direction"] = prop("string", "Tape direction, left or right.");
  param_props["loop"] = prop("boolean", "Tape and sequence loop flag.");
  param_props["fps"] = prop("number", "Sequence rate, 1..240, capped at the host tick.");
  Json::Value color_props;
  color_props["r"] = prop("integer", "Red 0..255");
  color_props["g"] = prop("integer", "Green 0..255");
  color_props["b"] = prop("integer", "Blue 0..255");
  param_props["color"] = schema(std::move(color_props), {});
  param_props["color"]["description"] =
      "Multiply source channels by color/255. 255,255,255 is identity. Black stays black.";
  param_props["view"] = prop("string", "Talker view: cumulative or timeline. Does not clear the sums.");
  param_props["mic_flip"] = prop("boolean", "Talker mic-upside-down flip. Applies to later SST frames.");
  param_props["face_offset"] = prop("integer", "Talker face offset in columns. Applies to later SST frames.");
  param_props["row_ms"] = prop("integer", "Talker timeline milliseconds per row, 20..3600000.");
  add("timebox_set_params",
      "Change speed, direction, loop, fps, or color on a running process, or the talker view and calibration. The slot is rebuilt before the call returns. Playback continues from the current offset or frame. A talker cannot be given an expiry.",
      schema(std::move(param_props), {"process_id"}));

  add("timebox_snapshot",
      "Return the latest RGB888 frame for the focused process, or the one named by id or name.",
      schema(id_name, {}));

  Json::Value result;
  result["tools"] = std::move(tools);
  return result;
}

int arg_id(const Json::Value &args) {
  if (args.isMember("process_id") && args["process_id"].isInt())
    return args["process_id"].asInt();
  if (args.isMember("id") && args["id"].isInt())
    return args["id"].asInt();
  return 0;
}

std::string arg_name(const Json::Value &args) {
  if (args.isMember("name") && args["name"].isString())
    return args["name"].asString();
  return {};
}

Json::Value call_tool(TimeboxHost &host, const Json::Value &id, const Json::Value &params) {
  if (!params.isMember("name") || !params["name"].isString())
    return tool_fail(id, "tools/call requires a name");
  const std::string name = params["name"].asString();
  Json::Value args(Json::objectValue);
  if (params.isMember("arguments") && params["arguments"].isObject())
    args = params["arguments"];

  if (name == "timebox_status") {
    const TimeboxStatus status = host.status();
    Json::Value payload;
    payload["focused_id"] = status.focused_id;
    payload["focused_name"] = status.focused_name;
    payload["process_count"] = status.process_count;
    payload["capacity"] = status.capacity;
    payload["present_count"] = static_cast<Json::UInt64>(status.present_count);
    payload["present_running"] = status.present_running;
    return tool_ok(id, payload);
  }

  if (name == "timebox_list_processes") {
    Json::Value payload;
    payload["processes"] = Json::Value(Json::arrayValue);
    for (const auto &process : host.list_processes())
      payload["processes"].append(process_json(process));
    return tool_ok(id, payload);
  }

  if (name == "timebox_start") {
    if (!args.isMember("kind") || !args["kind"].isString())
      return tool_fail(id, "kind must be timer, paint, tape, sequence, or talker");
    if (!args.isMember("name") || !args["name"].isString())
      return tool_fail(id, "name is required");
    int seconds = -1;
    if (args.isMember("seconds") && !args["seconds"].isNull()) {
      if (!args["seconds"].isInt())
        return tool_fail(id, "seconds must be an integer");
      seconds = args["seconds"].asInt();
    }
    const bool focus = args.isMember("focus") ? args["focus"].asBool() : true;
    double speed = 60;
    if (args.isMember("speed_px_s") && !args["speed_px_s"].isNull()) {
      if (!args["speed_px_s"].isNumeric())
        return tool_fail(id, "speed_px_s must be a number");
      speed = args["speed_px_s"].asDouble();
    }
    std::string direction = "left";
    if (args.isMember("direction") && !args["direction"].isNull()) {
      if (!args["direction"].isString())
        return tool_fail(id, "direction must be left or right");
      direction = args["direction"].asString();
    }
    bool loop = true;
    if (args.isMember("loop") && !args["loop"].isNull()) {
      if (!args["loop"].isBool())
        return tool_fail(id, "loop must be a boolean");
      loop = args["loop"].asBool();
    }
    bool indefinite = false;
    if (args.isMember("indefinite") && !args["indefinite"].isNull()) {
      if (!args["indefinite"].isBool())
        return tool_fail(id, "indefinite must be a boolean");
      indefinite = args["indefinite"].asBool();
    }
    double fps = 10;
    if (args.isMember("fps") && !args["fps"].isNull()) {
      if (!args["fps"].isNumeric())
        return tool_fail(id, "fps must be a number");
      fps = args["fps"].asDouble();
    }
    const std::string kind = args["kind"].asString();
    TalkerOptions talker_opt;
    const TalkerOptions *talker = nullptr;
    if (kind == "talker") {
      if (args.isMember("view") && !args["view"].isNull()) {
        if (!args["view"].isString())
          return tool_fail(id, "view must be cumulative or timeline");
        talker_opt.view = args["view"].asString();
      }
      if (args.isMember("mic_flip") && !args["mic_flip"].isNull()) {
        if (!args["mic_flip"].isBool())
          return tool_fail(id, "mic_flip must be a boolean");
        talker_opt.mic_flip = args["mic_flip"].asBool();
      }
      if (args.isMember("face_offset") && !args["face_offset"].isNull()) {
        if (!args["face_offset"].isInt())
          return tool_fail(id, "face_offset must be an integer");
        talker_opt.face_offset = args["face_offset"].asInt();
      }
      if (args.isMember("row_ms") && !args["row_ms"].isNull()) {
        if (!args["row_ms"].isInt())
          return tool_fail(id, "row_ms must be an integer");
        talker_opt.row_ms = args["row_ms"].asInt();
      }
      if (args.isMember("sst_port") && !args["sst_port"].isNull()) {
        if (!args["sst_port"].isInt())
          return tool_fail(id, "sst_port must be an integer");
        talker_opt.sst_port = args["sst_port"].asInt();
      }
      talker = &talker_opt;
    }
    TimeboxProcess created;
    const std::string error = host.start_process(kind, args["name"].asString(), seconds, focus, &created, speed,
                                                 direction, loop, fps, indefinite, talker);
    if (!error.empty())
      return tool_fail(id, error);
    return tool_ok(id, process_json(created));
  }

  if (name == "timebox_stop") {
    TimeboxProcess stopped;
    const std::string error = host.stop_process(arg_id(args), arg_name(args), &stopped);
    if (!error.empty())
      return tool_fail(id, error);
    Json::Value payload = process_json(stopped);
    payload["stopped_id"] = stopped.id;
    return tool_ok(id, payload);
  }

  if (name == "timebox_show") {
    TimeboxProcess focused;
    const std::string error = host.show_process(arg_id(args), arg_name(args), &focused);
    if (!error.empty())
      return tool_fail(id, error);
    Json::Value payload;
    payload["focused_id"] = focused.id;
    payload["focused_name"] = focused.name;
    payload["kind"] = focused.kind;
    return tool_ok(id, payload);
  }

  if (name == "timebox_paint_frame") {
    const int id_arg = args.isMember("process_id") && args["process_id"].isInt()
                           ? args["process_id"].asInt()
                           : 0;
    if (id_arg == 0)
      return tool_fail(id, "process_id is required");
    if (!args.isMember("frame_base64") || !args["frame_base64"].isString())
      return tool_fail(id, "frame_base64 is required");
    std::vector<uint8_t> rgb;
    std::string error;
    if (!base64_decode(args["frame_base64"].asString(), rgb, error))
      return tool_fail(id, error);
    TimeboxProcess updated;
    error = host.paint_frame(id_arg, rgb.data(), rgb.size(), &updated);
    if (!error.empty())
      return tool_fail(id, error);
    Json::Value payload;
    payload["process_id"] = updated.id;
    payload["frame_seq"] = static_cast<Json::UInt64>(updated.frame_seq);
    payload["focused"] = updated.focused;
    return tool_ok(id, payload);
  }

  if (name == "timebox_upload") {
    const int id_arg = args.isMember("process_id") && args["process_id"].isInt() ? args["process_id"].asInt() : 0;
    if (id_arg == 0)
      return tool_fail(id, "process_id is required");
    if (!args.isMember("data_base64") || !args["data_base64"].isString())
      return tool_fail(id, "data_base64 is required");
    if (!args.isMember("total_bytes") || !args["total_bytes"].isInt())
      return tool_fail(id, "total_bytes is required");
    int offset = 0;
    if (args.isMember("offset") && !args["offset"].isNull()) {
      if (!args["offset"].isInt())
        return tool_fail(id, "offset must be an integer");
      offset = args["offset"].asInt();
    }
    int width = 0;
    if (args.isMember("width") && !args["width"].isNull()) {
      if (!args["width"].isInt())
        return tool_fail(id, "width must be an integer");
      width = args["width"].asInt();
    }
    std::vector<uint8_t> rgb;
    std::string error;
    if (!base64_decode(args["data_base64"].asString(), rgb, error))
      return tool_fail(id, error);
    bool complete = false;
    TimeboxProcess updated;
    error = host.upload_chunk(id_arg, offset, args["total_bytes"].asInt(), width, rgb.data(), rgb.size(),
                              &complete, &updated);
    if (!error.empty())
      return tool_fail(id, error);
    Json::Value payload = process_json(updated);
    payload["complete"] = complete;
    return tool_ok(id, payload);
  }

  if (name == "timebox_update_text") {
    const int id_arg = args.isMember("process_id") && args["process_id"].isInt() ? args["process_id"].asInt() : 0;
    if (id_arg == 0)
      return tool_fail(id, "process_id is required");
    if (!args.isMember("text") || !args["text"].isString())
      return tool_fail(id, "text is required");
    auto channel = [&](const char *key, int fallback, uint8_t &out) -> std::string {
      if (!args.isMember(key) || args[key].isNull()) {
        out = static_cast<uint8_t>(fallback);
        return {};
      }
      if (!args[key].isInt())
        return std::string(key) + " must be an integer";
      const int n = args[key].asInt();
      if (n < 0 || n > 255)
        return std::string(key) + " must be 0..255";
      out = static_cast<uint8_t>(n);
      return {};
    };
    TimeboxText text;
    text.text = args["text"].asString();
    text.x = args.isMember("x") && args["x"].isInt() ? args["x"].asInt() : 0;
    text.y = args.isMember("y") && args["y"].isInt() ? args["y"].asInt() : 0;
    text.frame_index = args.isMember("frame_index") && args["frame_index"].isInt() ? args["frame_index"].asInt() : -1;
    text.box_w = args.isMember("box_w") && args["box_w"].isInt() ? args["box_w"].asInt() : 0;
    std::string error = channel("r", 255, text.r);
    if (error.empty())
      error = channel("g", 255, text.g);
    if (error.empty())
      error = channel("b", 255, text.b);
    if (error.empty())
      error = channel("bg_r", 0, text.bg_r);
    if (error.empty())
      error = channel("bg_g", 0, text.bg_g);
    if (error.empty())
      error = channel("bg_b", 0, text.bg_b);
    if (!error.empty())
      return tool_fail(id, error);
    TimeboxProcess updated;
    error = host.update_text(id_arg, text, &updated);
    if (!error.empty())
      return tool_fail(id, error);
    return tool_ok(id, process_json(updated));
  }

  if (name == "timebox_patch_region") {
    const int id_arg = args.isMember("process_id") && args["process_id"].isInt() ? args["process_id"].asInt() : 0;
    if (id_arg == 0)
      return tool_fail(id, "process_id is required");
    if (!args.isMember("pixels_base64") || !args["pixels_base64"].isString())
      return tool_fail(id, "pixels_base64 is required");
    if (!args.isMember("w") || !args["w"].isInt() || !args.isMember("h") || !args["h"].isInt())
      return tool_fail(id, "w and h are required");
    std::vector<uint8_t> rgb;
    std::string error;
    if (!base64_decode(args["pixels_base64"].asString(), rgb, error))
      return tool_fail(id, error);
    TimeboxPatch patch;
    patch.x = args.isMember("x") && args["x"].isInt() ? args["x"].asInt() : 0;
    patch.y = args.isMember("y") && args["y"].isInt() ? args["y"].asInt() : 0;
    patch.w = args["w"].asInt();
    patch.h = args["h"].asInt();
    patch.rgb = rgb.data();
    patch.nbytes = rgb.size();
    patch.frame_index = args.isMember("frame_index") && args["frame_index"].isInt() ? args["frame_index"].asInt() : -1;
    TimeboxProcess updated;
    error = host.patch_region(id_arg, patch, &updated);
    if (!error.empty())
      return tool_fail(id, error);
    return tool_ok(id, process_json(updated));
  }

  if (name == "timebox_set_params") {
    const int id_arg = args.isMember("process_id") && args["process_id"].isInt() ? args["process_id"].asInt() : 0;
    if (id_arg == 0)
      return tool_fail(id, "process_id is required");
    TimeboxParams params;
    if (args.isMember("speed_px_s") && !args["speed_px_s"].isNull()) {
      if (!args["speed_px_s"].isNumeric())
        return tool_fail(id, "speed_px_s must be a number");
      params.has_speed = true;
      params.speed_px_s = args["speed_px_s"].asDouble();
    }
    if (args.isMember("direction") && !args["direction"].isNull()) {
      if (!args["direction"].isString())
        return tool_fail(id, "direction must be left or right");
      params.has_direction = true;
      params.direction = args["direction"].asString();
    }
    if (args.isMember("loop") && !args["loop"].isNull()) {
      if (!args["loop"].isBool())
        return tool_fail(id, "loop must be a boolean");
      params.has_loop = true;
      params.loop = args["loop"].asBool();
    }
    if (args.isMember("fps") && !args["fps"].isNull()) {
      if (!args["fps"].isNumeric())
        return tool_fail(id, "fps must be a number");
      params.has_fps = true;
      params.fps = args["fps"].asDouble();
    }
    if (args.isMember("color") && !args["color"].isNull()) {
      const Json::Value &color = args["color"];
      if (!color.isObject())
        return tool_fail(id, "color must be {r,g,b}");
      auto channel = [&](const char *key, uint8_t &out) -> std::string {
        if (!color.isMember(key)) {
          out = 255;
          return {};
        }
        if (!color[key].isInt())
          return std::string(key) + " must be an integer";
        const int n = color[key].asInt();
        if (n < 0 || n > 255)
          return std::string(key) + " must be 0..255";
        out = static_cast<uint8_t>(n);
        return {};
      };
      params.has_color = true;
      std::string error = channel("r", params.r);
      if (error.empty())
        error = channel("g", params.g);
      if (error.empty())
        error = channel("b", params.b);
      if (!error.empty())
        return tool_fail(id, error);
    }
    if (args.isMember("view") && !args["view"].isNull()) {
      if (!args["view"].isString())
        return tool_fail(id, "view must be cumulative or timeline");
      params.has_view = true;
      params.view = args["view"].asString();
    }
    if (args.isMember("mic_flip") && !args["mic_flip"].isNull()) {
      if (!args["mic_flip"].isBool())
        return tool_fail(id, "mic_flip must be a boolean");
      params.has_mic_flip = true;
      params.mic_flip = args["mic_flip"].asBool();
    }
    if (args.isMember("face_offset") && !args["face_offset"].isNull()) {
      if (!args["face_offset"].isInt())
        return tool_fail(id, "face_offset must be an integer");
      params.has_face_offset = true;
      params.face_offset = args["face_offset"].asInt();
    }
    if (args.isMember("row_ms") && !args["row_ms"].isNull()) {
      if (!args["row_ms"].isInt())
        return tool_fail(id, "row_ms must be an integer");
      params.has_row_ms = true;
      params.row_ms = args["row_ms"].asInt();
    }
    TimeboxProcess updated;
    const std::string error = host.set_params(id_arg, params, &updated);
    if (!error.empty())
      return tool_fail(id, error);
    return tool_ok(id, process_json(updated));
  }

  if (name == "timebox_snapshot") {
    std::vector<uint8_t> frame;
    TimeboxProcess info;
    const std::string error = host.snapshot(arg_id(args), arg_name(args), &frame, &info);
    if (!error.empty())
      return tool_fail(id, error);
    Json::Value payload = process_json(info);
    payload["width"] = TimeboxHost::kWidth;
    payload["height"] = TimeboxHost::kHeight;
    payload["encoding"] = "rgb888";
    payload["frame_base64"] = base64_encode(frame.data(), frame.size());
    return tool_ok(id, payload);
  }

  return tool_fail(id, "unknown tool: " + name);
}

}  // namespace

std::string handle_mcp_message(TimeboxHost &host, const std::string &line) {
  std::string text = line;
  while (!text.empty() && (text.back() == '\n' || text.back() == '\r' || text.back() == ' '))
    text.pop_back();
  if (text.empty())
    return {};

  Json::Value root;
  std::string error;
  if (!parse_json(text, root, error) || !root.isObject())
    return dump(rpc_error(Json::Value(), -32700, "parse error"));

  const bool notification = !root.isMember("id") || root["id"].isNull();
  const Json::Value id = notification ? Json::Value() : root["id"];
  if (!root.isMember("method") || !root["method"].isString()) {
    if (notification)
      return {};
    return dump(rpc_error(id, -32600, "invalid request"));
  }
  const std::string method = root["method"].asString();
  Json::Value params(Json::objectValue);
  if (root.isMember("params") && root["params"].isObject())
    params = root["params"];

  if (method == "notifications/initialized" || method == "initialized" ||
      method.rfind("notifications/", 0) == 0) {
    if (notification)
      return {};
    Json::Value response;
    response["jsonrpc"] = "2.0";
    response["id"] = id;
    response["result"] = Json::Value(Json::objectValue);
    return dump(response);
  }

  if (method == "initialize") {
    Json::Value result;
    std::string version = kProtocol;
    if (params.isMember("protocolVersion") && params["protocolVersion"].isString() &&
        !params["protocolVersion"].asString().empty()) {
      version = params["protocolVersion"].asString();
    }
    result["protocolVersion"] = version;
    result["capabilities"]["tools"]["listChanged"] = false;
    result["serverInfo"]["name"] = "timebox";
    result["serverInfo"]["version"] = "0.1.0";
    Json::Value response;
    response["jsonrpc"] = "2.0";
    response["id"] = id;
    response["result"] = std::move(result);
    return dump(response);
  }

  if (method == "ping") {
    Json::Value response;
    response["jsonrpc"] = "2.0";
    response["id"] = id;
    response["result"] = Json::Value(Json::objectValue);
    return dump(response);
  }

  if (method == "tools/list") {
    Json::Value response;
    response["jsonrpc"] = "2.0";
    response["id"] = id;
    response["result"] = tool_list();
    return dump(response);
  }

  if (method == "tools/call")
    return dump(call_tool(host, id, params));

  if (notification)
    return {};
  return dump(rpc_error(id, -32601, "method not found"));
}
