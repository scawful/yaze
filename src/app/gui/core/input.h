#ifndef YAZE_APP_CORE_INPUT_H
#define YAZE_APP_CORE_INPUT_H

#define IMGUI_DEFINE_MATH_OPERATORS

#include <cctype>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <variant>
#include <vector>

#include "absl/strings/string_view.h"
#include "app/gfx/types/snes_tile.h"
#include "app/gui/core/ui_config.h"
#include "imgui/imgui.h"

namespace yaze {
namespace gui {

constexpr ImVec2 kDefaultModalSize = ImVec2(200, 0);
constexpr ImVec2 kZeroPos = ImVec2(0, 0);

// Returns kDefaultModalSize scaled by the active effective UI scale
// (FontScaleMain * FontScaleDpi) so modal action buttons do not clip at 1.25x+.
inline ImVec2 DefaultModalSize() {
  return ImVec2(ScaledPx(kDefaultModalSize.x), ScaledPx(kDefaultModalSize.y));
}

IMGUI_API bool InputHex(const char* label, uint64_t* data);
IMGUI_API bool InputHex(const char* label, int* data, int num_digits = 4,
                        float input_width = 50.f);

IMGUI_API bool InputHexShort(const char* label, uint32_t* data);
IMGUI_API bool InputHexWord(const char* label, uint16_t* data,
                            float input_width = 50.f, bool no_step = false);
IMGUI_API bool InputHexWord(const char* label, int16_t* data,
                            float input_width = 50.f, bool no_step = false);
IMGUI_API bool InputHexByte(const char* label, uint8_t* data,
                            float input_width = 50.f, bool no_step = false);

IMGUI_API bool InputHexByte(const char* label, uint8_t* data, uint8_t max_value,
                            float input_width = 50.f, bool no_step = false);

/**
 * @brief Draw a scalar editor that commits the model value atomically.
 *
 * Runs ImGui::InputScalar on a candidate value kept per ImGuiID and copies the
 * candidate to @p data only when the item is deactivated after an edit (Enter,
 * Tab, or focus loss). Escape discards the candidate. Returns true only when
 * that copy changed @p data. EnterReturnsTrue is removed from @p flags; ImGui
 * Test Engine's ItemInputValue still commits because Enter deactivates the
 * input.
 *
 * ImGui 1.93 InputScalar also waits for Enter, Tab, or focus loss by default
 * (ImGuiItemFlags_LiveEditOnInputScalar is off). The separate candidate lets
 * this helper refuse a commit when the model or @p target_identity changed
 * while the edit was active.
 *
 * Pending state is discarded if the widget disappears for a frame, its data
 * type changes, the backing model changes, or @p target_identity changes while
 * an edit is active. Supplying semantic identity keeps a stable automation ID
 * from carrying pending text across rooms, selections, or palette targets.
 */
// Semantic identity is independent of the ImGuiID so automation selectors stay
// stable while pending edits remain bound to their room/entity/component.
struct InputScalarTargetIdentity {
  uint64_t context = 0;
  uint64_t container = 0;
  uint64_t element = 0;
  uint64_t component = 0;

  bool operator==(const InputScalarTargetIdentity& other) const {
    return context == other.context && container == other.container &&
           element == other.element && component == other.component;
  }
};

IMGUI_API bool InputScalarDeferred(
    const char* label, ImGuiDataType data_type, void* data,
    const char* format = nullptr, ImGuiInputTextFlags flags = 0,
    InputScalarTargetIdentity target_identity = {});

// Result type for InputHex functions that need to distinguish between
// immediate changes (button/wheel) and text-edit changes (deferred)
struct InputHexResult {
  bool changed;         // Value was modified (any source)
  bool immediate;       // Change was from button/wheel (apply now)
  bool text_committed;  // Change was from text edit and committed (deactivated)

  // Convenience: true if change should be applied immediately
  // Use this instead of: InputHex(...) && IsItemDeactivatedAfterEdit()
  bool ShouldApply() const { return immediate || text_committed; }

  // Implicit bool conversion for backwards compatibility
  operator bool() const { return changed; }
};

// New API that properly reports change source
IMGUI_API InputHexResult InputHexByteEx(const char* label, uint8_t* data,
                                        float input_width = 50.f,
                                        bool no_step = false);
IMGUI_API InputHexResult InputHexByteEx(const char* label, uint8_t* data,
                                        uint8_t max_value,
                                        float input_width = 50.f,
                                        bool no_step = false);
IMGUI_API InputHexResult InputHexWordEx(const char* label, uint16_t* data,
                                        float input_width = 50.f,
                                        bool no_step = false);

// Custom hex input functions that properly respect width
IMGUI_API bool InputHexByteCustom(const char* label, uint8_t* data,
                                  float input_width = 50.f);
IMGUI_API bool InputHexWordCustom(const char* label, uint16_t* data,
                                  float input_width = 70.f);

IMGUI_API void Paragraph(const std::string& text);

IMGUI_API bool ClickableText(const std::string& text);

IMGUI_API bool ListBox(const char* label, int* current_item,
                       const std::vector<std::string>& items,
                       int height_in_items = -1);

bool InputTileInfo(const char* label, gfx::TileInfo* tile_info);

using ItemLabelFlags = enum ItemLabelFlag {
  Left = 1u << 0u,
  Right = 1u << 1u,
  Default = Left,
};

void ItemLabel(absl::string_view title, ItemLabelFlags flags);

ImGuiID GetID(const std::string& id);

ImGuiKey MapKeyToImGuiKey(char key);

using GuiElement = std::variant<std::function<void()>, std::string>;

struct Table {
  const char* id;
  int num_columns;
  ImGuiTableFlags flags;
  ImVec2 size;
  std::vector<std::string> column_labels;
  std::vector<GuiElement> column_contents;
};

void AddTableColumn(Table& table, const std::string& label, GuiElement element);

IMGUI_API bool OpenUrl(const std::string& url);

void MemoryEditorPopup(const std::string& label, std::span<uint8_t> memory);

// Slider with mouse wheel support
IMGUI_API bool SliderFloatWheel(const char* label, float* v, float v_min,
                                float v_max, const char* format = "%.3f",
                                float wheel_step = 0.05f,
                                ImGuiSliderFlags flags = 0);
IMGUI_API bool SliderIntWheel(const char* label, int* v, int v_min, int v_max,
                              const char* format = "%d", int wheel_step = 1,
                              ImGuiSliderFlags flags = 0);

}  // namespace gui
}  // namespace yaze

#endif
