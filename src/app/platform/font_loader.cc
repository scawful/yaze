#include "app/platform/font_loader.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <map>
#include <string>
#include <vector>

#include "absl/status/status.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "app/gui/core/font_roles.h"
#include "app/gui/core/icons.h"
#include "imgui/imgui.h"
#ifdef IMGUI_ENABLE_FREETYPE
#include "imgui/misc/freetype/imgui_freetype.h"
#endif
#ifdef __APPLE__
#include <TargetConditionals.h>
#endif
#include "util/file_util.h"
#include "util/macro.h"
#include "util/platform_paths.h"

namespace yaze {

static const char* INTER_REGULAR = gui::kUiFontFile;
static const char* JETBRAINS_MONO = gui::kMonoFontFile;
static const char* KARLA_REGULAR = "Karla-Regular.ttf";
static const char* ROBOTO_MEDIUM = "Roboto-Medium.ttf";
static const char* COUSINE_REGULAR = gui::kFallbackMonoFontFile;
static const char* DROID_SANS = "DroidSans.ttf";
static const char* NOTO_SANS_JP = "NotoSansJP.ttf";
static const char* IBM_PLEX_JP = "IBMPlexSansJP-Bold.ttf";

static const float FONT_SIZE_DEFAULT = 16.0F;
static const float FONT_SIZE_DROID_SANS = 18.0F;
// Yaze's Material Icons use the BMP private-use area. ImGui's dynamic
// loader tries sources in order and only honors GlyphRanges for legacy baking.
constexpr ImWchar kIconRange[] = {ICON_MIN_MD, 0xf8ff, 0};
constexpr ImWchar kOutsideIconRange[] = {1, ICON_MIN_MD - 1, 0xf900,
                                         IM_UNICODE_CODEPOINT_MAX, 0};

namespace {

std::string ResolveRepoFontPath(const std::string& font_path) {
  // Prefer the robust asset search (exe-dir, ~/.yaze, /usr/share, repo-relative)
  // so installed binaries and .desktop/double-click launches (CWD=$HOME or /)
  // still find bundled fonts at startup.
  auto found = util::PlatformPaths::FindAsset("font/" + font_path);
  if (found.ok()) {
    return found->string();
  }
  // Fallback: CWD-relative probes for running directly from the repo/build dir.
  const std::vector<std::filesystem::path> candidates = {
      std::filesystem::path("assets/font") / font_path,
      std::filesystem::path("../assets/font") / font_path,
      std::filesystem::path("../../assets/font") / font_path,
      std::filesystem::path("../../../assets/font") / font_path,
  };
  for (const auto& candidate : candidates) {
    if (std::filesystem::exists(candidate)) {
      return candidate.string();
    }
  }
  return (std::filesystem::path("assets/font") / font_path).string();
}

std::string SetFontPath(const std::string& font_path) {
#ifdef __APPLE__
  const std::filesystem::path bundle = util::GetBundleResourcePath();
#if TARGET_OS_IOS
  const auto resources = bundle;
#else
  const auto resources = bundle / "Contents" / "Resources";
#endif
  for (const auto& dir :
       {resources / "assets" / "font", resources / "font", resources}) {
    const auto candidate = dir / font_path;
    std::error_code ec;
    if (std::filesystem::is_regular_file(candidate, ec)) {
      return candidate.string();
    }
  }
#endif
  return ResolveRepoFontPath(font_path);
}

ImFontConfig TextConfig() {
  ImFontConfig config;
  config.GlyphExcludeRanges = kIconRange;
  config.Flags |= ImFontFlags_NoLoadError;
#ifdef IMGUI_ENABLE_FREETYPE
  config.FontLoaderFlags = ImGuiFreeTypeLoaderFlags_LightHinting;
#endif
  return config;
}

// Merged sources must outlive every atlas that uses them. Share each file's
// bytes across faces and retry the read if the package was incomplete.
absl::Status MergeSharedFont(ImFont* font, float size, const char* file_name,
                             std::vector<char>& bytes, ImFontConfig config) {
  if (bytes.empty()) {
    const std::string path = SetFontPath(file_name);
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    const std::streamsize length = file.tellg();
    if (length <= 100 || length > std::numeric_limits<int>::max()) {
      return absl::InternalError(absl::StrCat("Cannot read font: ", path));
    }
    bytes.resize(static_cast<size_t>(length));
    file.seekg(0);
    if (!file.read(bytes.data(), length)) {
      bytes.clear();
      return absl::InternalError(absl::StrCat("Incomplete font: ", path));
    }
  }

  config.MergeMode = true;
  config.DstFont = font;
  config.FontDataOwnedByAtlas = false;
  std::strncpy(config.Name, file_name, sizeof(config.Name) - 1);
  if (!font->OwnerAtlas->AddFontFromMemoryTTF(
          bytes.data(), static_cast<int>(bytes.size()), size, &config)) {
    return absl::InternalError(absl::StrCat("Failed to merge ", file_name));
  }
  return absl::OkStatus();
}

absl::Status AddFallbacks(ImFont* font, float size) {
  static std::vector<char> icon_data;
  static std::vector<char> japanese_data;
  ImFontConfig icons;
  icons.GlyphRanges = kIconRange;
  icons.GlyphExcludeRanges = kOutsideIconRange;
  // The Material em square ends at the baseline. Measure the base ascent at
  // a larger size so pixel rounding at 16px doesn't compound at heading sizes.
  constexpr float kMetricsSize = 128.0f;
  const ImFontBaked* metrics = font->GetFontBaked(kMetricsSize);
  if (!metrics) {
    return absl::InternalError("Cannot read base font metrics");
  }
  icons.GlyphOffset.y = size * (1.0f - metrics->Ascent / kMetricsSize);
  icons.PixelSnapH = true;
  RETURN_IF_ERROR(
      MergeSharedFont(font, size, FONT_ICON_FILE_NAME_MD, icon_data, icons));
  return MergeSharedFont(font, size, NOTO_SANS_JP, japanese_data, TextConfig());
}

// Return only complete faces to callers. A failed merge must not leave a
// selectable, partially configured font behind.
absl::Status FinishFont(ImFont* font, float size) {
  auto status = AddFallbacks(font, size);
  if (!status.ok()) {
    font->OwnerAtlas->RemoveFont(font);
  }
  return status;
}

}  // namespace

absl::Status LoadPackageFonts() {
  if (font_registry.fonts.empty()) {
    // The picker persists these indices. Append new faces after the old ones.
    font_registry.fonts = {
        FontConfig{INTER_REGULAR, FONT_SIZE_DEFAULT, {}, {}},
        FontConfig{ROBOTO_MEDIUM, FONT_SIZE_DEFAULT, {}, {}},
        FontConfig{COUSINE_REGULAR, FONT_SIZE_DEFAULT, {}, {}},
        FontConfig{IBM_PLEX_JP, FONT_SIZE_DEFAULT, {}, {}},
        FontConfig{DROID_SANS, FONT_SIZE_DROID_SANS, {}, {}},
        FontConfig{KARLA_REGULAR, FONT_SIZE_DEFAULT, {}, {}},
        FontConfig{JETBRAINS_MONO, FONT_SIZE_DEFAULT, {}, {}},
        FontConfig{
            "AtkinsonHyperlegible-Regular.ttf", FONT_SIZE_DEFAULT, {}, {}},
    };
  }

  const int original_count = ImGui::GetIO().Fonts->Fonts.Size;
  for (const auto& font_config : font_registry.fonts) {
    const auto status = ReloadPackageFont(font_config);
    if (!status.ok()) {
      // Keep the original atlas and saved bundled indices valid on retry.
      auto* atlas = ImGui::GetIO().Fonts;
      while (atlas->Fonts.Size > original_count) {
        atlas->RemoveFont(atlas->Fonts.back());
      }
      return status;
    }
  }
  return absl::OkStatus();
}

void SetActiveFontIndex(int index) {
  ImGuiIO& io = ImGui::GetIO();
  if (io.Fonts == nullptr || io.Fonts->Fonts.Size == 0) {
    return;
  }
  if (index < 0 || index >= io.Fonts->Fonts.Size) {
    index = 0;
  }
  io.FontDefault = io.Fonts->Fonts[index];
}

absl::Status ReloadPackageFont(const FontConfig& config) {
  ImGuiIO& imgui_io = ImGui::GetIO();
  std::string actual_font_path = SetFontPath(config.font_path);
  auto source = TextConfig();
  ImFont* font = imgui_io.Fonts->AddFontFromFileTTF(actual_font_path.c_str(),
                                                    config.font_size, &source);
  if (!font) {
    return absl::InternalError(
        absl::StrCat("Failed to load ", actual_font_path));
  }
  return FinishFont(font, config.font_size);
}

absl::Status LoadFontFromMemory(const std::string& name,
                                const std::string& data, float size_pixels) {
  if (data.size() <= 100 || data.size() > std::numeric_limits<int>::max() ||
      !std::isfinite(size_pixels) || size_pixels < 1.0f) {
    return absl::InvalidArgumentError("Invalid font data length or size");
  }
  auto config = TextConfig();
  std::strncpy(config.Name, name.c_str(), sizeof(config.Name) - 1);
  void* font_data = ImGui::MemAlloc(data.size());
  if (!font_data) {
    return absl::ResourceExhaustedError("Failed to allocate font data");
  }
  std::memcpy(font_data, data.data(), data.size());

  // AddFontFromMemoryTTF owns the copy even if the parser rejects it.
  auto& io = ImGui::GetIO();
  const bool assert_on_error = io.ConfigErrorRecoveryEnableAssert;
  io.ConfigErrorRecoveryEnableAssert = false;
  ImFont* font = io.Fonts->AddFontFromMemoryTTF(
      font_data, static_cast<int>(data.size()), size_pixels, &config);
  io.ConfigErrorRecoveryEnableAssert = assert_on_error;
  if (!font) {
    return absl::InvalidArgumentError(absl::StrCat("Failed to load ", name));
  }
  return FinishFont(font, size_pixels);
}

std::vector<InstalledFont> DiscoverInstalledFonts() {
  namespace fs = std::filesystem;
  std::vector<fs::path> roots;
  auto add_home = [&roots](const char* suffix) {
    if (const char* home = std::getenv("HOME")) {
      roots.push_back(fs::path(home) / suffix);
    }
  };
#if defined(__APPLE__)
  roots.push_back("/System/Library/Fonts");
  roots.push_back("/System/Library/Fonts/Supplemental");
  roots.push_back("/Library/Fonts");
  add_home("Library/Fonts");
#elif defined(_WIN32)
  if (const char* windir = std::getenv("WINDIR")) {
    roots.push_back(fs::path(windir) / "Fonts");
  }
  if (const char* local = std::getenv("LOCALAPPDATA")) {
    roots.push_back(fs::path(local) / "Microsoft/Windows/Fonts");
  }
#else
  roots.push_back("/usr/share/fonts");
  roots.push_back("/usr/local/share/fonts");
  add_home(".local/share/fonts");
  add_home(".fonts");
#endif
  (void)add_home;

  std::map<std::string, InstalledFont> by_path;
  for (const auto& root : roots) {
    std::error_code ec;
    if (!fs::is_directory(root, ec)) {
      continue;
    }
    // Linux keeps fonts in nested family folders; the macOS and Windows
    // folders are flat, so a shallow walk is enough there.
    fs::recursive_directory_iterator it(
        root, fs::directory_options::skip_permission_denied, ec);
    for (; !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
      if (it.depth() > 2) {
        it.disable_recursion_pending();
      }
      if (!it->is_regular_file(ec)) {
        continue;
      }
      std::string ext = it->path().extension().string();
      std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
      });
      if (ext != ".ttf" && ext != ".otf" && ext != ".ttc") {
        continue;
      }
      const std::string path = it->path().string();
      by_path.emplace(path, InstalledFont{it->path().stem().string(), path});
    }
  }

  std::vector<InstalledFont> fonts;
  fonts.reserve(by_path.size());
  for (auto& [path, font] : by_path) {
    fonts.push_back(std::move(font));
  }
  std::sort(fonts.begin(), fonts.end(),
            [](const InstalledFont& a, const InstalledFont& b) {
              return a.name < b.name;
            });
  return fonts;
}

absl::StatusOr<int> LoadInstalledFont(const std::string& path) {
  static std::map<std::string, int> loaded;
  ImGuiIO& io = ImGui::GetIO();
  if (io.Fonts == nullptr) {
    return absl::FailedPreconditionError("No font atlas");
  }
  if (auto it = loaded.find(path);
      it != loaded.end() && it->second < io.Fonts->Fonts.Size) {
    return it->second;
  }
  std::error_code ec;
  if (path.empty() || !std::filesystem::is_regular_file(path, ec)) {
    return absl::NotFoundError(
        absl::StrFormat("Font file %s does not exist", path));
  }

  auto config = TextConfig();
  const std::string name = std::filesystem::path(path).stem().string();
  std::strncpy(config.Name, name.c_str(), sizeof(config.Name) - 1);
  config.Name[sizeof(config.Name) - 1] = 0;
  // A file the font parser rejects (color emoji, some .ttc collections) is
  // a recoverable error: ImGui removes the font again and returns null, but
  // Debug builds assert on recoverable errors. Report it instead.
  const bool assert_on_error = io.ConfigErrorRecoveryEnableAssert;
  io.ConfigErrorRecoveryEnableAssert = false;
  ImFont* font =
      io.Fonts->AddFontFromFileTTF(path.c_str(), FONT_SIZE_DEFAULT, &config);
  io.ConfigErrorRecoveryEnableAssert = assert_on_error;
  if (font == nullptr) {
    return absl::InvalidArgumentError(
        absl::StrFormat("%s is not a font yaze can read", name));
  }
  const int index = io.Fonts->Fonts.Size - 1;
  RETURN_IF_ERROR(FinishFont(font, FONT_SIZE_DEFAULT));
  loaded[path] = index;
  return index;
}

#ifdef __linux__
void LoadSystemFonts() {
  // Load Linux System Fonts into ImGui
  // System font loading is now handled by NFD (Native File Dialog)
  // This function is kept for compatibility but does nothing
}
#endif

}  // namespace yaze
