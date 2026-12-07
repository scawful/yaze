#include "app/gui/widgets/font_picker.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "app/gui/core/font_roles.h"
#include "app/gui/core/icons.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/ui_helpers.h"
#include "app/gui/widgets/empty_state.h"
#include "imgui/imgui.h"
#include "imgui/imgui_internal.h"
#include "imgui/misc/cpp/imgui_stdlib.h"

namespace yaze {
namespace gui {
namespace font_picker_internal {

const char* FontNameAt(int index) {
  static thread_local std::array<char, 64> fallback_name;
  ImGuiIO& io = ImGui::GetIO();
  if (io.Fonts == nullptr || index < 0 || index >= io.Fonts->Fonts.Size) {
    std::snprintf(fallback_name.data(), fallback_name.size(), "Font #%d",
                  index);
    return fallback_name.data();
  }
  const ImFont* font = io.Fonts->Fonts[index];
  if (font == nullptr) {
    std::snprintf(fallback_name.data(), fallback_name.size(), "Font #%d",
                  index);
    return fallback_name.data();
  }
  const char* name = font->GetDebugName();
  if (name != nullptr && name[0] != '\0' &&
      // GetDebugName() returns "<unknown>" when no ImFontConfig::Name was set.
      std::string_view(name) != "<unknown>") {
    return name;
  }
  std::snprintf(fallback_name.data(), fallback_name.size(), "Font #%d", index);
  return fallback_name.data();
}

int RegisteredFontCount() {
  ImGuiContext* ctx = ImGui::GetCurrentContext();
  if (ctx == nullptr)
    return 0;
  ImGuiIO& io = ImGui::GetIO();
  if (io.Fonts == nullptr)
    return 0;
  return io.Fonts->Fonts.Size;
}

bool MatchesFontFilter(const char* font_name, const char* query) {
  if (query == nullptr || query[0] == '\0') {
    return true;
  }
  if (font_name == nullptr) {
    return false;
  }
  std::string needle(query);
  size_t start = 0;
  while (start < needle.size() &&
         std::isspace(static_cast<unsigned char>(needle[start]))) {
    ++start;
  }
  size_t end = needle.size();
  while (end > start &&
         std::isspace(static_cast<unsigned char>(needle[end - 1]))) {
    --end;
  }
  needle = needle.substr(start, end - start);
  if (needle.empty()) {
    return true;
  }
  std::transform(
      needle.begin(), needle.end(), needle.begin(),
      [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  std::string hay(font_name);
  std::transform(hay.begin(), hay.end(), hay.begin(), [](unsigned char c) {
    return static_cast<char>(std::tolower(c));
  });
  return hay.find(needle) != std::string::npos;
}

}  // namespace font_picker_internal

bool FontPicker(const char* label, int* index, int max_fonts) {
  if (index == nullptr)
    return false;

  int count = font_picker_internal::RegisteredFontCount();
  if (max_fonts >= 0) {
    count = std::min(count, max_fonts);
  }
  if (count <= 0) {
    {
      DisabledScope disabled;
      int dummy = 0;
      ImGui::Combo(label, &dummy, "(no fonts loaded)\0\0");
    }
    DisabledTooltip("No fonts are available in the active ImGui font atlas.");
    return false;
  }

  const int current = (*index < 0 || *index >= count) ? 0 : *index;
  const char* preview_name = font_picker_internal::FontNameAt(current);

  bool changed = false;
  static thread_local std::string s_font_filter;
  constexpr int kSearchThreshold = 6;
  if (ImGui::BeginCombo(label, preview_name)) {
    ImGuiIO& io = ImGui::GetIO();
    if (ImGui::IsWindowAppearing()) {
      s_font_filter.clear();
    }
    const bool searchable = count > kSearchThreshold;
    if (searchable) {
      if (ImGui::IsWindowAppearing()) {
        ImGui::SetKeyboardFocusHere();
      }
      ImGui::SetNextItemWidth(-FLT_MIN);
      ImGui::InputTextWithHint("##font_filter", "Filter fonts...",
                               &s_font_filter);
      if (!s_font_filter.empty() && ImGui::IsItemActive() &&
          ImGui::IsKeyPressed(ImGuiKey_Escape, /*repeat=*/false)) {
        s_font_filter.clear();
      }
    }

    std::vector<int> matching;
    matching.reserve(count);
    for (int i = 0; i < count; ++i) {
      const char* name = font_picker_internal::FontNameAt(i);
      if (!searchable || font_picker_internal::MatchesFontFilter(
                             name, s_font_filter.c_str())) {
        matching.push_back(i);
      }
    }

    if (searchable) {
      ScopedTabularFont tabular;
      ImGui::TextDisabled("%d / %d fonts", static_cast<int>(matching.size()),
                          count);
      ImGui::Separator();
    }

    if (matching.empty()) {
      EmptyStateOptions empty;
      empty.icon = ICON_MD_SEARCH_OFF;
      empty.title = "No matching fonts";
      empty.detail = "Clear the filter to see all loaded fonts.";
      empty.action_label = ICON_MD_CLOSE " Clear filter";
      empty.compact = true;
      empty.on_action = [&]() {
        s_font_filter.clear();
      };
      DrawEmptyState(empty);
    } else {
      ImGuiListClipper clipper;
      clipper.Begin(static_cast<int>(matching.size()));
      while (clipper.Step()) {
        for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; ++row) {
          const int i = matching[row];
          const bool is_selected = (i == current);
          const char* name = font_picker_internal::FontNameAt(i);
          IdScope font_id(i);

          ImFont* font = io.Fonts->Fonts[i];
          std::optional<FontScope> font_scope;
          if (font != nullptr) {
            font_scope.emplace(font, font->LegacySize);
          }
          const bool picked = ImGui::Selectable(name, is_selected);
          font_scope.reset();
          if (font != nullptr && ImGui::IsItemHovered()) {
            ScopedTabularFont tabular;
            ImGui::SetTooltip("%s (%.0fpx)", name, font->LegacySize);
          }
          if (picked && i != current) {
            *index = i;
            changed = true;
          }
          if (is_selected) {
            ImGui::SetItemDefaultFocus();
          }
        }
      }
    }
    ImGui::EndCombo();
  }
  return changed;
}

}  // namespace gui
}  // namespace yaze
