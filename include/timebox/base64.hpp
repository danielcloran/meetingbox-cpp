#ifndef TIMEBOX_BASE64_HPP
#define TIMEBOX_BASE64_HPP

#include <cstdint>
#include <string>
#include <vector>

// Shared by the MCP server and the low-latency stream. Whitespace is ignored.
// The decoder rejects characters outside the standard alphabet.

inline int timebox_b64_value(char c) {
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

inline bool timebox_base64_decode(const std::string &in, std::vector<uint8_t> &out,
                                  std::string &error) {
  std::string text;
  text.reserve(in.size());
  for (char c : in) {
    if (c == '=' || timebox_b64_value(c) >= 0)
      text.push_back(c);
    else if (c == '\n' || c == '\r' || c == ' ' || c == '\t')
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
        n[j] = timebox_b64_value(text[i + j]);
        if (n[j] < 0 || pad > 0) {
          error = "bad base64";
          return false;
        }
      }
    }
    if (pad > 2) {
      error = "bad base64";
      return false;
    }
    out.push_back(static_cast<uint8_t>((n[0] << 2) | (n[1] >> 4)));
    if (pad < 2)
      out.push_back(static_cast<uint8_t>(((n[1] & 15) << 4) | (n[2] >> 2)));
    if (pad < 1)
      out.push_back(static_cast<uint8_t>(((n[2] & 3) << 6) | n[3]));
  }
  return true;
}

inline std::string timebox_base64_encode(const uint8_t *data, size_t n) {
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

#endif
