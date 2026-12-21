#pragma once

#include <algorithm>
#include <array>
#include <filesystem>
#include <fstream>
#include <string>

namespace yaze::editor {

// Only track the small native Save pointer. The native receipt verifier
// authenticates its contents and the referenced artifacts when opening.
class FootprintSaveContext {
 public:
  bool Capture(const std::filesystem::path& path) {
    path_ = path;
    bytes_.clear();
    std::error_code ec;
    const auto size = std::filesystem::file_size(path, ec);
    if (ec || !size || size > 1024 * 1024)
      return false;
    std::ifstream in(path, std::ios::binary);
    bytes_.resize(size);
    return in.read(bytes_.data(), size) &&
           in.peek() == std::char_traits<char>::eof() && !in.bad();
  }

  bool Matches() const {
    if (bytes_.empty())
      return false;
    // A session rebound can keep the same timestamp as the committed
    // pointer. Compare bytes without rehashing the ROM or the producer.
    std::ifstream in(path_, std::ios::binary);
    std::array<char, 4096> buf;
    for (size_t i = 0; i < bytes_.size(); i += buf.size()) {
      const auto n = std::min(buf.size(), bytes_.size() - i);
      if (!in.read(buf.data(), n) || bytes_.compare(i, n, buf.data(), n) != 0)
        return false;
    }
    return in.peek() == std::char_traits<char>::eof() && !in.bad();
  }

 private:
  std::filesystem::path path_;
  std::string bytes_;
};

}  // namespace yaze::editor
