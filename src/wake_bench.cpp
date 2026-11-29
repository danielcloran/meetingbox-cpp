// Scans the fixture clips with both wake engines and prints one JSON object.
// Exit 0 when microWakeWord matches the published gate on the original ten
// clips: 5/5 true accept, 0/5 false accept. Harder negatives are reported
// and do not change that gate. --wake=openwakeword stays available.

#include "audio/microwakeword.hpp"
#include "audio/openwakeword.hpp"
#include "audio/voice.hpp"

#include <cstdlib>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <sys/resource.h>
#include <vector>

namespace {

struct Clip {
  std::string file;
  bool wake = false;
  bool hard = false;
};

std::string read_file(const std::string &path) {
  std::ifstream in(path);
  std::stringstream buf;
  buf << in.rdbuf();
  return buf.str();
}

std::string json_string_after(const std::string &obj, const std::string &key) {
  const std::string needle = "\"" + key + "\"";
  const size_t at = obj.find(needle);
  if (at == std::string::npos) return {};
  const size_t colon = obj.find(':', at + needle.size());
  if (colon == std::string::npos) return {};
  const size_t q1 = obj.find('"', colon + 1);
  if (q1 == std::string::npos) return {};
  const size_t q2 = obj.find('"', q1 + 1);
  if (q2 == std::string::npos) return {};
  return obj.substr(q1 + 1, q2 - q1 - 1);
}

bool json_bool_after(const std::string &obj, const std::string &key, bool fallback) {
  const std::string needle = "\"" + key + "\"";
  const size_t at = obj.find(needle);
  if (at == std::string::npos) return fallback;
  const size_t colon = obj.find(':', at + needle.size());
  if (colon == std::string::npos) return fallback;
  const std::string rest = obj.substr(colon + 1, 12);
  if (rest.find("true") != std::string::npos) return true;
  if (rest.find("false") != std::string::npos) return false;
  return fallback;
}

std::vector<Clip> load_manifest(const std::string &path) {
  const std::string text = read_file(path);
  std::vector<Clip> clips;
  size_t at = 0;
  while (true) {
    const size_t open = text.find('{', at);
    if (open == std::string::npos) break;
    const size_t close = text.find('}', open);
    if (close == std::string::npos) break;
    const std::string obj = text.substr(open, close - open + 1);
    at = close + 1;
    if (obj.find("\"file\"") == std::string::npos) continue;
    Clip clip;
    clip.file = json_string_after(obj, "file");
    clip.wake = json_bool_after(obj, "wake", false);
    clip.hard = json_string_after(obj, "group") == "hard";
    if (!clip.file.empty()) clips.push_back(clip);
  }
  return clips;
}

struct Hit {
  bool hit = false;
  double at_s = -1;
};

Hit run_openwakeword(const voice::Paths &paths, const std::vector<int16_t> &pcm) {
  voice::HeyJarvisDetector det;
  Hit hit;
  if (!det.load(paths.melspec, paths.embedding, paths.classifier).empty()) return hit;
  size_t at = 0;
  if (det.detect(pcm.data(), pcm.size(), at) == 1) {
    hit.hit = true;
    hit.at_s = static_cast<double>(at) / 16000.0;
  }
  return hit;
}

Hit run_micro(const voice::Paths &paths, const std::vector<int16_t> &pcm) {
  voice::MicroHeyJarvis det;
  Hit hit;
  if (!det.load(paths.tflite, paths.tflite_json, paths.tflite_so).empty()) return hit;
  size_t at = 0;
  if (det.detect(pcm.data(), pcm.size(), at) == 1) {
    hit.hit = true;
    hit.at_s = static_cast<double>(at) / 16000.0;
  }
  return hit;
}

}  // namespace

int main() {
  voice::Paths paths;
  paths.melspec = voice::find_data_file("melspectrogram.onnx");
  paths.embedding = voice::find_data_file("embedding_model.onnx");
  paths.classifier = voice::find_data_file("hey_jarvis_v0.1.onnx");
  paths.tflite = voice::find_data_file("hey_jarvis.tflite");
  paths.tflite_json = voice::find_data_file("hey_jarvis.json");
  paths.tflite_so = voice::find_data_file("libtensorflowlite_c.so");
  const std::string manifest = voice::find_data_file("manifest.json");
  if (paths.classifier.empty() || paths.tflite.empty() || paths.tflite_so.empty() || manifest.empty()) {
    std::cerr << "missing wake models or manifest\n";
    return 1;
  }
  const std::vector<Clip> clips = load_manifest(manifest);
  int mww_ta = 0, mww_fa = 0, mww_pos = 0, mww_neg = 0;
  int oww_ta = 0, oww_fa = 0, oww_pos = 0, oww_neg = 0;
  int hard_mww = 0, hard_oww = 0, hard_n = 0;
  std::cout << "{\n  \"clips\": [\n";
  bool first = true;
  for (const Clip &clip : clips) {
    const std::string wav = voice::find_data_file(clip.file);
    std::vector<int16_t> pcm;
    const std::string err = voice::read_wav_s16(wav, pcm);
    if (!err.empty()) {
      std::cerr << err << "\n";
      return 1;
    }
    const Hit micro = run_micro(paths, pcm);
    const Hit open = run_openwakeword(paths, pcm);
    if (!clip.hard) {
      if (clip.wake) {
        ++mww_pos;
        ++oww_pos;
        if (micro.hit) ++mww_ta;
        if (open.hit) ++oww_ta;
      } else {
        ++mww_neg;
        ++oww_neg;
        if (micro.hit) ++mww_fa;
        if (open.hit) ++oww_fa;
      }
    } else {
      ++hard_n;
      if (micro.hit) ++hard_mww;
      if (open.hit) ++hard_oww;
    }
    if (!first) std::cout << ",\n";
    first = false;
    std::cout << "    {\"file\": \"" << clip.file << "\", \"expect\": " << (clip.wake ? "true" : "false")
              << ", \"hard\": " << (clip.hard ? "true" : "false")
              << ", \"microwakeword\": " << (micro.hit ? "true" : "false")
              << ", \"openwakeword\": " << (open.hit ? "true" : "false") << "}";
  }
  struct rusage usage;
  getrusage(RUSAGE_SELF, &usage);
  std::cout << "\n  ],\n"
            << "  \"microwakeword_true_accept\": \"" << mww_ta << "/" << mww_pos << "\",\n"
            << "  \"microwakeword_false_accept\": \"" << mww_fa << "/" << mww_neg << "\",\n"
            << "  \"openwakeword_true_accept\": \"" << oww_ta << "/" << oww_pos << "\",\n"
            << "  \"openwakeword_false_accept\": \"" << oww_fa << "/" << oww_neg << "\",\n"
            << "  \"hard_microwakeword_false_accept\": \"" << hard_mww << "/" << hard_n << "\",\n"
            << "  \"hard_openwakeword_false_accept\": \"" << hard_oww << "/" << hard_n << "\",\n"
            << "  \"rss_kb\": " << usage.ru_maxrss << ",\n"
            << "  \"default_engine\": \"" << voice::default_wake_engine() << "\"\n}\n";
  if (mww_pos != 5 || mww_neg != 5 || mww_ta != 5 || mww_fa != 0) {
    std::cerr << "microWakeWord did not match 5/5 true accept and 0/5 false accept\n";
    return 1;
  }
  return 0;
}
