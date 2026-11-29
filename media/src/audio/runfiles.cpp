#include "audio/voice.hpp"

#include <cstdlib>
#include <filesystem>
#include <string>
#include <unistd.h>
#include <vector>

namespace voice {
namespace {

void add_root(std::vector<std::string> &roots, const char *path) {
  if (path != nullptr && path[0] != '\0') roots.emplace_back(path);
}

}  // namespace

std::string find_data_file(const std::string &name) {
  std::vector<std::string> roots;
  add_root(roots, std::getenv("RUNFILES_DIR"));
  add_root(roots, std::getenv("TEST_SRCDIR"));
  char exe[4096];
  const ssize_t n = ::readlink("/proc/self/exe", exe, sizeof(exe) - 1);
  if (n > 0) {
    exe[n] = '\0';
    roots.emplace_back(std::string(exe) + ".runfiles");
  }
  namespace fs = std::filesystem;
  for (const std::string &root : roots) {
    std::error_code ec;
    if (!fs::exists(root, ec)) continue;
    for (auto it = fs::recursive_directory_iterator(root, fs::directory_options::skip_permission_denied, ec);
         it != fs::recursive_directory_iterator(); it.increment(ec)) {
      if (ec) {
        ec.clear();
        continue;
      }
      if (!it->is_regular_file(ec)) continue;
      if (it->path().filename() == name) return it->path().string();
    }
  }
  return {};
}

}  // namespace voice
