#ifndef YAZE_APP_GUI_CORE_FONT_ROLES_H
#define YAZE_APP_GUI_CORE_FONT_ROLES_H

#include "imgui/imgui.h"

namespace yaze {
namespace gui {

// Bundled font files. The loader (app/platform/font_loader.cc) adds them to
// the atlas by these names; ImGui names each font after its file basename.
inline constexpr char kUiFontFile[] = "Inter-Regular.ttf";
inline constexpr char kMonoFontFile[] = "JetBrainsMono-Regular.ttf";
inline constexpr char kFallbackMonoFontFile[] = "Cousine-Regular.ttf";

// Returns the atlas font loaded from `file_name` (a basename such as
// "Inter-Regular.ttf"), or nullptr when no ImGui context exists or the font
// is not loaded.
ImFont* FindLoadedFont(const char* file_name);

// The fixed-width font for code, hex and disassembly views: JetBrains Mono,
// else Cousine, else nullptr. Push it with size 0 so it keeps the user's
// current text size: `FontScope mono(GetMonoFont());`. A nullptr font pushes
// the current font, so callers do not need to check.
ImFont* GetMonoFont();

}  // namespace gui
}  // namespace yaze

#endif  // YAZE_APP_GUI_CORE_FONT_ROLES_H
