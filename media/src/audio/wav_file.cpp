#include "audio/voice.hpp"

#include <cstdint>
#include <fstream>
#include <string>
#include <vector>

namespace voice {
namespace {

uint32_t read_u32(const unsigned char *p) {
  return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
         (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
}
uint16_t read_u16(const unsigned char *p) {
  return static_cast<uint16_t>(p[0] | (p[1] << 8));
}

}  // namespace

std::string read_wav_s16(const std::string &path, std::vector<int16_t> &samples) {
  std::ifstream in(path, std::ios::binary);
  if (!in) return "cannot open " + path;
  std::vector<unsigned char> buf((std::istreambuf_iterator<char>(in)), {});
  if (buf.size() < 44) return "wav too small: " + path;
  if (std::string(reinterpret_cast<char *>(buf.data()), 4) != "RIFF" ||
      std::string(reinterpret_cast<char *>(buf.data() + 8), 4) != "WAVE") {
    return "not a RIFF WAVE file: " + path;
  }
  size_t i = 12;
  const unsigned char *data = nullptr;
  uint32_t data_bytes = 0;
  uint16_t channels = 0;
  uint32_t rate = 0;
  uint16_t bits = 0;
  while (i + 8 <= buf.size()) {
    const std::string id(reinterpret_cast<char *>(buf.data() + i), 4);
    const uint32_t size = read_u32(buf.data() + i + 4);
    i += 8;
    if (i + size > buf.size()) return "truncated wav chunk " + id;
    if (id == "fmt ") {
      if (size < 16) return "short fmt chunk";
      channels = read_u16(buf.data() + i + 2);
      rate = read_u32(buf.data() + i + 4);
      bits = read_u16(buf.data() + i + 14);
    } else if (id == "data") {
      data = buf.data() + i;
      data_bytes = size;
    }
    i += size + (size & 1u);
  }
  if (data == nullptr) return "wav has no data chunk: " + path;
  if (channels != 1 || rate != 16000 || bits != 16) {
    return "wav must be 16 kHz mono s16, got rate=" + std::to_string(rate) +
           " channels=" + std::to_string(channels) + " bits=" + std::to_string(bits);
  }
  samples.resize(data_bytes / 2);
  for (size_t s = 0; s < samples.size(); ++s) {
    samples[s] = static_cast<int16_t>(data[s * 2] | (data[s * 2 + 1] << 8));
  }
  return {};
}

}  // namespace voice
