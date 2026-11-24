#ifndef YAZE_APP_PLATFORM_FONTLOADER_H
#define YAZE_APP_PLATFORM_FONTLOADER_H

#include <string>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "imgui/imgui.h"

namespace yaze {

struct FontConfig {
  const char* font_path;
  float font_size;
  ImFontConfig im_font_config;
  ImFontConfig jp_conf_config;
};

struct FontState {
  std::vector<FontConfig> fonts;
};

inline FontState font_registry;

absl::Status LoadPackageFonts();

absl::Status ReloadPackageFont(const FontConfig& config);

// Sets ImGui::GetIO().FontDefault to the font at `index`. Out-of-range
// indices fall back to Fonts[0]. Safe to call before fonts are loaded
// (in that case it no-ops).
void SetActiveFontIndex(int index);

absl::Status LoadFontFromMemory(const std::string& name,
                                const std::string& data, float size_pixels);

void LoadSystemFonts();

// A font file installed on this machine (system or user font folder).
struct InstalledFont {
  std::string name;  // File name without extension, e.g. "SourceCodePro".
  std::string path;
};

// Lists .ttf/.otf/.ttc files in the platform's system and user font folders,
// sorted by name. Scans the disk on every call; callers cache the result.
std::vector<InstalledFont> DiscoverInstalledFonts();

// Adds an installed font file to the atlas (with the icon and Japanese
// merges the bundled fonts get) and returns its index in
// ImGui::GetIO().Fonts->Fonts. A path already loaded returns its existing
// index. Call between frames (e.g. from util::UiThreadQueue).
absl::StatusOr<int> LoadInstalledFont(const std::string& path);

}  // namespace yaze

#endif  // YAZE_APP_PLATFORM_FONTLOADER_H
