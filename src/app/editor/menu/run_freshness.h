#ifndef YAZE_APP_EDITOR_MENU_RUN_FRESHNESS_H_
#define YAZE_APP_EDITOR_MENU_RUN_FRESHNESS_H_

#include <cstdint>
#include <string>
#include <string_view>

namespace yaze::editor::run_freshness {

// Oracle version_stamp.py writes message $C7, line 2. Text earlier in the
// bank can move the message. Skip command arguments just as the game does.
inline std::string ReadVersion(std::string_view rom) {
  constexpr size_t kLengths = 0x07536B;
  constexpr size_t kText = 0x0E0000;
  if (rom.size() <= kText)
    return {};
  int message = 0;
  bool reading = false;
  std::string text;
  for (size_t i = kText; i < rom.size() && i < kText + 0x8000;) {
    const uint8_t c = rom[i];
    if (c == 0x80)
      return {};
    if (c == 0x7F) {
      if (++message > 0xC7)
        return {};
      ++i;
      continue;
    }
    if (message == 0xC7) {
      if (c == 0x75 && !reading) {
        reading = true;
      } else if (reading) {
        if (c == 0x76) {
          const auto dash = text.find('-');
          if (text.empty() || text[0] != 'v' || dash == std::string::npos ||
              dash + 2 >= text.size() ||
              (text[dash + 1] != 'b' && text[dash + 1] != 'l') ||
              text.find_first_not_of("0123456789.", 1) != dash ||
              text.find_first_not_of("0123456789", dash + 2) !=
                  std::string::npos)
            return {};
          return text;
        }
        if (c >= 0x34 && c <= 0x3D)
          text += '0' + c - 0x34;
        else if (c == 0x2F)
          text += 'v';
        else if (c == 0x1B)
          text += 'b';
        else if (c == 0x25)
          text += 'l';
        else if (c == 0x40)
          text += '-';
        else if (c == 0x41)
          text += '.';
        else if (c != 0x59 && c != 0x88 && c != 0x89)
          return {};
        if (text.size() > 32)
          return {};
      }
    }
    const size_t step =
        c >= 0x67 && c < 0x80 ? static_cast<uint8_t>(rom[kLengths + c]) : 1;
    if (!step)
      return {};
    i += step;
  }
  return {};
}

struct Status {
  std::string label;
  std::string detail;
  bool included = false;
};

inline Status Describe(const std::string& version, bool draft, bool building,
                       bool missing, bool saved_matches, bool output_matches,
                       const std::string& run_error) {
  std::string prefix = "Run ";
  if (!missing)
    prefix += version.empty() ? "?" : version.substr(version.find('-') + 1);
  prefix += missing ? "" : "  |  ";
  if (draft)
    return {prefix + "Save + build",
            "Unsaved edits are outside the current cartridge. In Open Oracle "
            "(Development), Run saves and builds as needed."};
  if (building)
    return {prefix + "Building…", "Wait for the new output before running."};
  if (missing)
    return {"Run  |  Build needed",
            "No Run cartridge found. Use File > Build Project."};
  if (!saved_matches)
    return {prefix + "Build needed",
            "The last build cannot be matched to your saved ROM. Use File > "
            "Build Project."};
  if (!output_matches)
    return {prefix + "Unverified",
            "The build receipt does not verify this Run cartridge. Rebuild the "
            "project."};
  if (!run_error.empty())
    return {prefix + "Save matched, Run blocked",
            "This cartridge was built from your saved ROM. Yaze cannot launch "
            "it yet. " +
                run_error};
  return {prefix + "Edits included",
          "Run matches your saved ROM and passed Yaze’s Run checks.", true};
}

}  // namespace yaze::editor::run_freshness
#endif
