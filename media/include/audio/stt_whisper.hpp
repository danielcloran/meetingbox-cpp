#ifndef TIMEBOX_STT_WHISPER_HPP
#define TIMEBOX_STT_WHISPER_HPP

#include <cstddef>
#include <cstdint>
#include <string>

namespace voice {
std::string whisper_transcribe(const std::string &model, const int16_t *samples, size_t n);
}
#endif
