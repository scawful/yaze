#ifndef YAZE_APP_EDITOR_DUNGEON_DUNGEON_MECHANIC_SOURCE_H_
#define YAZE_APP_EDITOR_DUNGEON_DUNGEON_MECHANIC_SOURCE_H_

#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>

#include "absl/strings/ascii.h"

namespace yaze::editor {

// A source compatibility marker, never evidence that a cartridge was built.
// Read on project bind or refresh, not on each draw. Ignore comments.
inline bool HasMechanicDefinition(const std::filesystem::path& file,
                                  std::string_view key,
                                  std::string_view value) {
  std::ifstream stream(file);
  std::string line;
  while (std::getline(stream, line)) {
    const auto code = std::string_view(line).substr(0, line.find(';'));
    const auto equals = code.find('=');
    if (equals != code.npos &&
        absl::StripAsciiWhitespace(code.substr(0, equals)) == key &&
        absl::StripAsciiWhitespace(code.substr(equals + 1)) == value)
      return true;
  }
  return false;
}

}  // namespace yaze::editor

#endif  // YAZE_APP_EDITOR_DUNGEON_DUNGEON_MECHANIC_SOURCE_H_
