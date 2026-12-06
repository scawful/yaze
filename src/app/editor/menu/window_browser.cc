#include "app/editor/menu/window_browser.h"
#include "util/i18n/tr.h"

#include <algorithm>
#include <cctype>
#include <string>
#include <utility>
#include <vector>

#include "absl/strings/str_format.h"
#include "app/editor/layout/chrome_layout_solver.h"
#include "app/editor/menu/window_sidebar.h"
#include "app/editor/system/shortcut_manager.h"
#include "app/editor/system/workspace/workspace_window_manager.h"
#include "app/gui/core/icons.h"
#include "app/gui/core/layout_helpers.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/theme_manager.h"
#include "app/gui/core/ui_config.h"
#include "app/gui/core/ui_helpers.h"
#include "app/gui/widgets/empty_state.h"
#include "app/gui/widgets/panel_splitter.h"
#include "app/gui/widgets/themed_widgets.h"
#include "imgui/imgui.h"

namespace yaze {
namespace editor {

namespace {

std::string LowercaseCopy(std::string value) {
  std::transform(
      value.begin(), value.end(), value.begin(),
      [](unsigned char c) { return static_cast<char>(::tolower(c)); });
  return value;
}

bool MatchesWindowSearch(const std::string& query,
                         const WindowDescriptor& window) {
  if (query.empty()) {
    return true;
  }

  const std::string search_str = LowercaseCopy(query);
  return LowercaseCopy(window.display_name).find(search_str) !=
             std::string::npos ||
         LowercaseCopy(window.card_id).find(search_str) != std::string::npos ||
         LowercaseCopy(window.shortcut_hint).find(search_str) !=
             std::string::npos;
}

}  // namespace

WindowBrowser::WindowBrowser(WorkspaceWindowManager& window_manager)
    : window_manager_(window_manager) {}

void WindowBrowser::Draw(size_t session_id, bool* p_open) {
  const ImGuiViewport* viewport = ImGui::GetMainViewport();
  const ImVec2 work_size =
      viewport ? viewport->WorkSize : ImVec2(1280.0f, 720.0f);
  const ImVec2 desired_size(
      viewport ? std::max(720.0f, work_size.x * 0.72f) : 1080.0f,
      viewport ? std::max(540.0f, work_size.y * 0.76f) : 700.0f);
  const auto bounds = ChromeLayoutSolver::ConstrainModalSize(
      desired_size, ImVec2(280.0f, 260.0f), work_size, 0.95f);
  if (viewport) {
    const ImVec2 center(viewport->WorkPos.x + viewport->WorkSize.x * 0.5f,
                        viewport->WorkPos.y + viewport->WorkSize.y * 0.5f);
    ImGui::SetNextWindowPos(center, ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
  }

  ImGui::SetNextWindowSize(bounds.initial_size, ImGuiCond_Appearing);
  ImGui::SetNextWindowSizeConstraints(bounds.min_size, bounds.max_size);

  if (ImGui::Begin(
          absl::StrFormat("%s Window Browser", ICON_MD_DASHBOARD).c_str(),
          p_open, ImGuiWindowFlags_NoDocking)) {
    std::vector<std::string> categories =
        window_manager_.GetAllWindowCategories(session_id);
    std::sort(categories.begin(), categories.end());
    if (category_filter_ != "All" &&
        std::find(categories.begin(), categories.end(), category_filter_) ==
            categories.end()) {
      category_filter_ = "All";
    }

    const auto all_windows = window_manager_.GetWindowsInSession(session_id);
    auto count_windows = [&](const std::string& category,
                             bool visible_only) -> int {
      int count = 0;
      for (const auto& window_id : all_windows) {
        const auto* window =
            window_manager_.GetWindowDescriptor(session_id, window_id);
        if (!window) {
          continue;
        }
        if (!window->IsListedInWindowBrowser()) {
          continue;
        }
        if (category != "All" && window->category != category) {
          continue;
        }
        const bool visible =
            window->visibility_flag && *window->visibility_flag;
        if (!visible_only || visible) {
          ++count;
        }
      }
      return count;
    };
    auto set_filtered_windows_visible = [&](const std::string& category,
                                            bool visible) {
      for (const auto& window_id : all_windows) {
        const auto* window =
            window_manager_.GetWindowDescriptor(session_id, window_id);
        if (!window) {
          continue;
        }
        if (!window->IsListedInWindowBrowser()) {
          continue;
        }
        if (category != "All" && window->category != category) {
          continue;
        }
        if (visible) {
          window_manager_.OpenWindow(session_id, window->card_id);
        } else {
          window_manager_.CloseWindow(session_id, window->card_id);
        }
      }
    };

    const float item_spacing_x = ImGui::GetStyle().ItemSpacing.x;
    const float frame_pad_x = ImGui::GetStyle().FramePadding.x * 2.0f;
    const char* clear_label = ICON_MD_CLEAR " Clear";
    const char* show_label = category_filter_ == "All"
                                 ? ICON_MD_VISIBILITY " Show All"
                                 : ICON_MD_VISIBILITY " Show Category";
    const char* hide_label = category_filter_ == "All"
                                 ? ICON_MD_VISIBILITY_OFF " Hide All"
                                 : ICON_MD_VISIBILITY_OFF " Hide Category";
    const float clear_w = ImGui::CalcTextSize(clear_label).x + frame_pad_x;
    const float show_w = ImGui::CalcTextSize(show_label).x + frame_pad_x;
    const float hide_w = ImGui::CalcTextSize(hide_label).x + frame_pad_x;
    const float avail_toolbar_w =
        std::max(1.0f, ImGui::GetContentRegionAvail().x);
    const float min_search_w = gui::ScaledPx(140.0f);
    const float inline_buttons_w =
        clear_w + show_w + hide_w + item_spacing_x * 3.0f;
    const bool single_row_toolbar =
        avail_toolbar_w >= (min_search_w + inline_buttons_w);

    const float search_width =
        single_row_toolbar
            ? std::max(min_search_w, avail_toolbar_w - inline_buttons_w)
            : std::max(gui::ScaledPx(64.0f),
                       avail_toolbar_w - clear_w - item_spacing_x);
    ImGui::SetNextItemWidth(search_width);
    ImGui::InputTextWithHint(
        "##Search",
        absl::StrFormat("%s Search windows...", ICON_MD_SEARCH).c_str(),
        search_filter_, sizeof(search_filter_));
    ImGui::SameLine();
    {
      gui::DisabledScope clear_disabled(search_filter_[0] == '\0');
      if (ImGui::Button(clear_label)) {
        search_filter_[0] = '\0';
      }
    }

    const int category_window_count = count_windows(category_filter_, false);
    if (single_row_toolbar) {
      ImGui::SameLine();
    }
    {
      gui::DisabledScope bulk_disabled(category_window_count == 0);
      const float bulk_row_w =
          single_row_toolbar
              ? 0.0f
              : (show_w + hide_w + item_spacing_x <= avail_toolbar_w
                     ? std::max(1.0f, (avail_toolbar_w - item_spacing_x) * 0.5f)
                     : avail_toolbar_w);
      const ImVec2 bulk_btn_size(bulk_row_w, 0.0f);
      if (ImGui::Button(show_label, bulk_btn_size)) {
        set_filtered_windows_visible(category_filter_, true);
      }
      if (single_row_toolbar || bulk_row_w < avail_toolbar_w) {
        ImGui::SameLine();
      }
      if (ImGui::Button(hide_label, bulk_btn_size)) {
        set_filtered_windows_visible(category_filter_, false);
      }
    }

    ImGui::Separator();

    const float avail_width = ImGui::GetContentRegionAvail().x;
    const bool stacked_categories = avail_width < gui::ScaledPx(540.0f);
    auto draw_category_selectable = [&](const std::string& label, bool selected,
                                        const char* category_value) {
      std::optional<gui::StyleColorGuard> active_color;
      if (selected) {
        active_color.emplace(ImGuiCol_Text, gui::GetPrimaryVec4());
      }
      if (ImGui::Selectable(label.c_str(), selected)) {
        category_filter_ = category_value;
      }
    };
    if (stacked_categories) {
      const std::string active_icon =
          category_filter_ == "All"
              ? ICON_MD_DASHBOARD
              : WorkspaceWindowManager::GetCategoryIcon(category_filter_);
      const std::string active_name =
          category_filter_ == "All" ? "All Windows" : category_filter_;
      std::string active_label = absl::StrFormat(
          "%s %s (%d/%d)", active_icon.c_str(), active_name.c_str(),
          count_windows(category_filter_, true),
          count_windows(category_filter_, false));
      ImGui::SetNextItemWidth(-1.0f);
      if (ImGui::BeginCombo("##WindowBrowserCatCombo", active_label.c_str())) {
        std::string all_label = absl::StrFormat(
            "%s All Windows (%d/%d)", ICON_MD_DASHBOARD,
            count_windows("All", true), count_windows("All", false));
        draw_category_selectable(all_label, category_filter_ == "All", "All");
        ImGui::Separator();
        for (const auto& category : categories) {
          const int category_total = count_windows(category, false);
          if (category_total <= 0) {
            continue;
          }
          const int visible_in_category = count_windows(category, true);
          const std::string icon =
              WorkspaceWindowManager::GetCategoryIcon(category);
          std::string label =
              absl::StrFormat("%s %s (%d/%d)", icon.c_str(), category.c_str(),
                              visible_in_category, category_total);
          draw_category_selectable(label, category_filter_ == category,
                                   category.c_str());
        }
        ImGui::EndCombo();
      }
      ImGui::Spacing();
    } else {
      const float content_height =
          std::max(120.0f, ImGui::GetContentRegionAvail().y);
      const float max_sidebar_width = std::max(140.0f, avail_width * 0.45f);
      const float min_sidebar_width =
          std::min(gui::ScaledPx(180.0f), max_sidebar_width);
      float category_sidebar_width =
          std::clamp(window_manager_.GetWindowBrowserCategoryWidth(),
                     min_sidebar_width, max_sidebar_width);

      if (ImGui::BeginChild("##WindowBrowserCategories",
                            ImVec2(category_sidebar_width, content_height),
                            ImGuiChildFlags_Borders)) {
        const int visible_total = count_windows("All", true);
        const int filtered_total = count_windows("All", false);
        std::string all_label =
            absl::StrFormat("%s All Windows (%d/%d)", ICON_MD_DASHBOARD,
                            visible_total, filtered_total);
        draw_category_selectable(all_label, category_filter_ == "All", "All");
        ImGui::Separator();

        for (const auto& category : categories) {
          const int category_total = count_windows(category, false);
          if (category_total <= 0) {
            continue;
          }
          const int visible_in_category = count_windows(category, true);
          const std::string icon =
              WorkspaceWindowManager::GetCategoryIcon(category);
          std::string label =
              absl::StrFormat("%s %s (%d/%d)", icon.c_str(), category.c_str(),
                              visible_in_category, category_total);
          draw_category_selectable(label, category_filter_ == category,
                                   category.c_str());
        }
      }
      ImGui::EndChild();

      ImGui::SameLine(0.0f, 0.0f);

      gui::VerticalPanelSplitterOptions splitter_opts;
      splitter_opts.width = gui::ScaledPx(gui::UIConfig::kSplitterWidth);
      splitter_opts.reset_value =
          WorkspaceWindowManager::GetDefaultWindowBrowserCategoryWidth();
      const gui::PanelSplitterResult split_res = gui::DrawVerticalPanelSplitter(
          "##WindowBrowserSplitter", content_height, &category_sidebar_width,
          min_sidebar_width, max_sidebar_width, splitter_opts);
      if (split_res.reset_requested) {
        window_manager_.SetWindowBrowserCategoryWidth(
            WorkspaceWindowManager::GetDefaultWindowBrowserCategoryWidth());
      } else if (split_res.dragging) {
        window_manager_.SetWindowBrowserCategoryWidth(category_sidebar_width);
      }

      ImGui::SameLine(0.0f, 0.0f);
    }

    auto windows =
        (category_filter_ == "All") ? all_windows : std::vector<std::string>{};
    if (category_filter_ != "All") {
      auto category_windows =
          window_manager_.GetWindowsInCategory(session_id, category_filter_);
      windows.reserve(category_windows.size());
      for (const auto& window : category_windows) {
        if (!window.IsListedInWindowBrowser()) {
          continue;
        }
        windows.push_back(window.card_id);
      }
    }

    std::vector<const WindowDescriptor*> matched_windows;
    matched_windows.reserve(windows.size());
    for (const auto& window_id : windows) {
      const auto* window =
          window_manager_.GetWindowDescriptor(session_id, window_id);
      if (!window || !window->IsListedInWindowBrowser()) {
        continue;
      }
      if (!MatchesWindowSearch(search_filter_, *window)) {
        continue;
      }
      matched_windows.push_back(window);
    }

    const float table_height =
        std::max(120.0f, ImGui::GetContentRegionAvail().y);
    if (ImGui::BeginChild("##WindowBrowserTable", ImVec2(0, table_height),
                          ImGuiChildFlags_None)) {
      if (matched_windows.empty()) {
        gui::EmptyStateOptions empty_opts;
        if (search_filter_[0] != '\0') {
          empty_opts.icon = ICON_MD_SEARCH_OFF;
          empty_opts.title = "No matching windows";
          empty_opts.detail =
              "No windows match the current search filter or category.";
          empty_opts.action_label = "Clear Filter";
          empty_opts.compact = true;
          if (gui::DrawEmptyState(empty_opts)) {
            search_filter_[0] = '\0';
          }
        } else {
          empty_opts.icon = ICON_MD_INBOX;
          empty_opts.title = "No windows available";
          empty_opts.detail =
              "No dockable windows are currently registered in this category.";
          empty_opts.compact = true;
          gui::DrawEmptyState(empty_opts);
        }
      } else {
        const float table_avail_w = ImGui::GetContentRegionAvail().x;
        const bool show_category_col = (category_filter_ == "All") &&
                                       table_avail_w >= gui::ScaledPx(500.0f);
        const bool show_shortcut_col = table_avail_w >= gui::ScaledPx(360.0f);
        const int col_count =
            3 + (show_category_col ? 1 : 0) + (show_shortcut_col ? 1 : 0);

        if (ImGui::BeginTable("##WindowTable", col_count,
                              ImGuiTableFlags_ScrollY | ImGuiTableFlags_RowBg |
                                  ImGuiTableFlags_Borders |
                                  ImGuiTableFlags_Resizable)) {
          const float visible_col_w = std::max(
              gui::ScaledPx(54.0f), ImGui::CalcTextSize("Visible").x +
                                        ImGui::GetStyle().CellPadding.x * 2.0f);
          const ImVec2 action_btn_size = gui::ScaledSize(26.0f, 26.0f);
          const float actions_col_w = action_btn_size.x * 2.0f +
                                      ImGui::GetStyle().ItemSpacing.x +
                                      ImGui::GetStyle().CellPadding.x * 2.0f;

          ImGui::TableSetupColumn("Visible", ImGuiTableColumnFlags_WidthFixed,
                                  visible_col_w);
          ImGui::TableSetupColumn("Actions", ImGuiTableColumnFlags_WidthFixed,
                                  actions_col_w);
          ImGui::TableSetupColumn("Name", ImGuiTableColumnFlags_WidthStretch);
          if (show_category_col) {
            ImGui::TableSetupColumn("Category",
                                    ImGuiTableColumnFlags_WidthFixed,
                                    gui::ScaledPx(130.0f));
          }
          if (show_shortcut_col) {
            ImGui::TableSetupColumn("Shortcut",
                                    ImGuiTableColumnFlags_WidthFixed,
                                    gui::ScaledPx(110.0f));
          }
          ImGui::TableHeadersRow();

          const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
          const ImVec4 disabled_text =
              ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled);
          ImVec4 active_row_bg = gui::GetPrimaryVec4();
          active_row_bg.w = 0.08f;

          for (const WindowDescriptor* window : matched_windows) {
            const bool visible =
                window->visibility_flag && *window->visibility_flag;
            const bool window_enabled =
                !window->enabled_condition || window->enabled_condition();
            const bool is_pinned =
                window_manager_.IsWindowPinned(window->card_id);
            const bool can_popout = window->IsAdmitted();
            const bool popped_out =
                can_popout &&
                window_manager_.IsWindowPoppedOut(session_id, window->card_id);
            const std::string formatted_shortcut =
                WindowSidebar::FormatShortcutHint(window->shortcut_hint);

            ImGui::TableNextRow();
            if (visible && window_enabled) {
              ImGui::TableSetBgColor(ImGuiTableBgTarget_RowBg0,
                                     ImGui::GetColorU32(active_row_bg));
            }

            ImGui::TableNextColumn();
            if (window->visibility_flag) {
              gui::DisabledScope vis_disabled(!window_enabled);
              bool checked = visible;
              if (ImGui::Checkbox(
                      absl::StrFormat("##vis_%s", window->card_id).c_str(),
                      &checked)) {
                window_manager_.ToggleWindow(session_id, window->card_id);
              }
            }

            ImGui::TableNextColumn();
            {
              ImVec4 pin_color = is_pinned ? gui::GetPrimaryVec4()
                                           : gui::GetTextSecondaryVec4();
              if (!is_pinned) {
                pin_color.w *= 0.72f;
              }
              gui::IdScope pin_scope(
                  absl::StrFormat("browser_pin_%s", window->card_id).c_str());
              if (gui::TransparentIconButton(
                      ICON_MD_PUSH_PIN, action_btn_size,
                      is_pinned ? "Unpin window" : "Pin window", is_pinned,
                      pin_color, "window_browser", window->card_id.c_str())) {
                window_manager_.SetWindowPinned(session_id, window->card_id,
                                                !is_pinned);
              }
            }
            if (can_popout) {
              ImGui::SameLine(0.0f, ImGui::GetStyle().ItemInnerSpacing.x);
              ImVec4 popout_color = popped_out ? gui::GetPrimaryVec4()
                                               : gui::GetTextSecondaryVec4();
              if (!popped_out) {
                popout_color.w *= 0.72f;
              }
              gui::IdScope popout_scope(
                  absl::StrFormat("browser_popout_%s", window->card_id)
                      .c_str());
              if (gui::TransparentIconButton(
                      popped_out ? ICON_MD_CALL_MERGE : ICON_MD_OPEN_IN_NEW,
                      action_btn_size,
                      popped_out ? "Dock back into main window"
                                 : "Pop out into separate window",
                      popped_out, popout_color, "window_browser_popout",
                      window->card_id.c_str())) {
                if (popped_out) {
                  window_manager_.DockWindowToMain(session_id, window->card_id);
                } else {
                  window_manager_.PopOutWindow(session_id, window->card_id);
                }
              }
            }

            ImGui::TableNextColumn();
            {
              gui::IdScope name_scope(
                  absl::StrFormat("browser_name_%s", window->card_id).c_str());
              gui::DisabledScope name_disabled(!window_enabled);
              const ImVec4 text_col =
                  !window_enabled ? disabled_text
                                  : (visible ? gui::GetOnSurfaceVec4()
                                             : gui::GetTextSecondaryVec4());
              gui::StyleColorGuard text_guard(ImGuiCol_Text, text_col);
              const std::string row_label = absl::StrFormat(
                  "%s %s", window->icon.c_str(), window->display_name.c_str());
              if (ImGui::Selectable(row_label.c_str(),
                                    visible && window_enabled,
                                    ImGuiSelectableFlags_AllowDoubleClick) &&
                  ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) &&
                  window_enabled) {
                window_manager_.OpenWindow(session_id, window->card_id);
                const std::string window_name =
                    window_manager_.GetWorkspaceWindowName(*window);
                if (!window_name.empty()) {
                  ImGui::SetWindowFocus(window_name.c_str());
                }
              }
              if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
                ImGui::BeginTooltip();
                if (!formatted_shortcut.empty()) {
                  ImGui::Text("%s (%s)", window->display_name.c_str(),
                              formatted_shortcut.c_str());
                } else {
                  ImGui::TextUnformatted(window->display_name.c_str());
                }
                gui::ColoredTextF(gui::GetTextSecondaryVec4(), "Category: %s",
                                  window->category.c_str());
                if (!window_enabled) {
                  const char* reason = !window->disabled_tooltip.empty()
                                           ? window->disabled_tooltip.c_str()
                                           : "Currently unavailable";
                  gui::ColoredText(reason,
                                   gui::ConvertColorToImVec4(theme.warning));
                } else if (popped_out) {
                  gui::ColoredText("Popped out in separate window",
                                   gui::GetPrimaryVec4());
                } else {
                  gui::ColoredText(visible ? "Open • double-click to focus"
                                           : "Hidden • double-click to open",
                                   gui::GetTextSecondaryVec4());
                }
                ImGui::EndTooltip();
              }
              if (ImGui::BeginPopupContextItem(
                      absl::StrFormat("##BrowserRowCtx_%s", window->card_id)
                          .c_str())) {
                if (ImGui::MenuItem(visible ? ICON_MD_VISIBILITY_OFF " Hide"
                                            : ICON_MD_VISIBILITY " Show",
                                    formatted_shortcut.empty()
                                        ? nullptr
                                        : formatted_shortcut.c_str(),
                                    false, window_enabled)) {
                  window_manager_.ToggleWindow(session_id, window->card_id);
                }
                if (ImGui::MenuItem(is_pinned ? ICON_MD_PUSH_PIN " Unpin window"
                                              : ICON_MD_PUSH_PIN
                                        " Pin window")) {
                  window_manager_.SetWindowPinned(session_id, window->card_id,
                                                  !is_pinned);
                }
                if (can_popout &&
                    ImGui::MenuItem(popped_out ? ICON_MD_CALL_MERGE
                                        " Dock back into main window"
                                               : ICON_MD_OPEN_IN_NEW
                                        " Pop out into separate window",
                                    nullptr, false,
                                    window_enabled || popped_out)) {
                  if (popped_out) {
                    window_manager_.DockWindowToMain(session_id,
                                                     window->card_id);
                  } else {
                    window_manager_.PopOutWindow(session_id, window->card_id);
                  }
                }
                ImGui::EndPopup();
              }
            }

            if (show_category_col) {
              ImGui::TableNextColumn();
              const std::string cat_icon =
                  WorkspaceWindowManager::GetCategoryIcon(window->category);
              ImGui::Text("%s %s", cat_icon.c_str(), window->category.c_str());
            }

            if (show_shortcut_col) {
              ImGui::TableNextColumn();
              if (formatted_shortcut.empty()) {
                ImGui::TextDisabled("-");
              } else {
                ImGui::TextDisabled("%s", formatted_shortcut.c_str());
              }
            }
          }

          ImGui::EndTable();
        }
      }
    }
    ImGui::EndChild();
  }
  ImGui::End();
}

}  // namespace editor
}  // namespace yaze
