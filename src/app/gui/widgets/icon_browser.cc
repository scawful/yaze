#include "app/gui/widgets/icon_browser.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <string>
#include <vector>

#include "app/gui/core/common_icons.h"
#include "app/gui/core/font_roles.h"
#include "app/gui/core/icons.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/widgets/centered_icon_button.h"
#include "app/gui/widgets/empty_state.h"
#include "imgui/imgui.h"
#include "imgui/misc/cpp/imgui_stdlib.h"

namespace yaze {
namespace gui {
namespace icon_browser_internal {

namespace {

thread_local std::string g_icon_browser_query;

bool ContainsIgnoreCase(const char* haystack, const char* needle,
                        std::size_t needle_len) {
  if (needle_len == 0)
    return true;
  const std::size_t hay_len = std::strlen(haystack);
  if (hay_len < needle_len)
    return false;
  for (std::size_t i = 0; i + needle_len <= hay_len; ++i) {
    bool match = true;
    for (std::size_t j = 0; j < needle_len; ++j) {
      const unsigned char hc = static_cast<unsigned char>(haystack[i + j]);
      const unsigned char nc = static_cast<unsigned char>(needle[j]);
      if (std::tolower(hc) != std::tolower(nc)) {
        match = false;
        break;
      }
    }
    if (match)
      return true;
  }
  return false;
}

}  // namespace

bool MatchesQuery(const char* search_key, const char* query) {
  if (query == nullptr || query[0] == '\0')
    return true;
  if (search_key == nullptr)
    return false;

  // Split query on whitespace; every term must be found in search_key.
  const std::size_t qlen = std::strlen(query);
  std::size_t i = 0;
  while (i < qlen) {
    while (i < qlen && std::isspace(static_cast<unsigned char>(query[i])))
      ++i;
    const std::size_t start = i;
    while (i < qlen && !std::isspace(static_cast<unsigned char>(query[i])))
      ++i;
    const std::size_t term_len = i - start;
    if (term_len == 0)
      continue;
    if (!ContainsIgnoreCase(search_key, query + start, term_len))
      return false;
  }
  return true;
}

int CountMatches(const char* query) {
  int count = 0;
  for (int i = 0; i < kCommonIconCount; ++i) {
    if (MatchesQuery(kCommonIcons[i].search_key, query)) {
      ++count;
    }
  }
  return count;
}

void SetQueryForTest(const char* query) {
  g_icon_browser_query = query ? query : "";
}

}  // namespace icon_browser_internal

const char* IconBrowser(const char* label) {
  if (label == nullptr)
    label = "##icon_browser";
  IdScope browser_id(label);

  std::string& query = icon_browser_internal::g_icon_browser_query;
  static thread_local bool s_refocus_search = false;

  const bool has_query = !query.empty();
  const float clear_btn_w =
      has_query ? (ImGui::GetFrameHeight() + ImGui::GetStyle().ItemSpacing.x)
                : 0.0f;

  // Search box — auto-focused when the window appears or after Clear filter.
  if (ImGui::IsWindowAppearing() || s_refocus_search) {
    ImGui::SetKeyboardFocusHere();
    s_refocus_search = false;
  }
  ImGui::SetNextItemWidth(
      std::max(1.0f, ImGui::GetContentRegionAvail().x - clear_btn_w));
  ImGui::InputTextWithHint("##search", "Search icons...", &query);
  if (has_query && ImGui::IsItemActive() &&
      ImGui::IsKeyPressed(ImGuiKey_Escape, /*repeat=*/false)) {
    query.clear();
  }
  if (has_query) {
    ImGui::SameLine();
    if (SmallIconButton(ICON_MD_CLOSE "##clear_icon_search")) {
      query.clear();
      s_refocus_search = true;
    }
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip("Clear search filter");
    }
  }

  std::vector<int> matching_indices;
  matching_indices.reserve(kCommonIconCount);
  for (int i = 0; i < kCommonIconCount; ++i) {
    if (icon_browser_internal::MatchesQuery(kCommonIcons[i].search_key,
                                            query.c_str())) {
      matching_indices.push_back(i);
    }
  }

  {
    ScopedTabularFont tabular;
    ImGui::TextDisabled("%d / %d icons",
                        static_cast<int>(matching_indices.size()),
                        kCommonIconCount);
  }

  if (matching_indices.empty()) {
    EmptyStateOptions empty;
    empty.icon = ICON_MD_SEARCH_OFF;
    empty.title = "No matching icons";
    empty.detail = "Try a different keyword or clear the search filter.";
    empty.action_label = ICON_MD_CLOSE " Clear filter";
    empty.compact = true;
    empty.on_action = [&]() {
      query.clear();
      s_refocus_search = true;
    };
    DrawEmptyState(empty);
    return nullptr;
  }

  const char* selected_glyph = nullptr;

  const float avail_x = ImGui::GetContentRegionAvail().x;
  const float cell_size =
      ImGui::GetFontSize() * 2.0f + ImGui::GetStyle().FramePadding.y * 2.0f;
  const float spacing = ImGui::GetStyle().ItemSpacing.x;
  const int columns = std::max(
      1, static_cast<int>((avail_x + spacing) / (cell_size + spacing)));
  const int match_count = static_cast<int>(matching_indices.size());
  const int row_count = (match_count + columns - 1) / columns;

  ImGuiListClipper clipper;
  clipper.Begin(row_count, cell_size + ImGui::GetStyle().ItemSpacing.y);
  while (clipper.Step()) {
    for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; ++row) {
      for (int col = 0; col < columns; ++col) {
        const int match_idx = row * columns + col;
        if (match_idx >= match_count)
          break;
        if (col > 0)
          ImGui::SameLine();
        const int catalog_idx = matching_indices[match_idx];
        const CommonIcon& icon = kCommonIcons[catalog_idx];
        IdScope cell_id(catalog_idx);
        if (CenteredIconButton(icon.glyph, cell_size)) {
          selected_glyph = icon.glyph;
        }
        if (ImGui::IsItemHovered()) {
          ImGui::SetTooltip("%s\nCategory: %s", icon.macro_name, icon.category);
        }
      }
    }
  }

  return selected_glyph;
}

}  // namespace gui
}  // namespace yaze
