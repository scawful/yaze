#include "app/editor/menu/activity_bar.h"

#include "app/editor/layout/chrome_layout_solver.h"
#include "app/gui/layout/viewport_layout_state.h"
#include "imgui/imgui_internal.h"
#include "util/i18n/tr.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <functional>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

#include "absl/strings/str_format.h"
#include "app/editor/editor.h"
#include "app/editor/layout/chrome_layout_solver.h"
#include "app/editor/menu/activity_bar_actions_registry.h"
#include "app/editor/menu/status_bar.h"
#include "app/editor/system/editor_registry.h"
#include "app/editor/system/session/user_settings.h"
#include "app/editor/system/shortcut_manager.h"
#include "app/editor/system/workspace/workspace_window_manager.h"
#include "app/gui/canvas/item_context_menu.h"
#include "app/gui/core/icons.h"
#include "app/gui/core/layout_helpers.h"
#include "app/gui/core/platform_keys.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/theme_manager.h"
#include "app/gui/core/ui_config.h"
#include "app/gui/core/ui_helpers.h"
#include "app/gui/widgets/themed_widgets.h"
#include "core/color.h"
#include "imgui/imgui.h"

namespace yaze {
namespace editor {

namespace {
constexpr const char* kSidebarDragPayload = "YAZE_SIDEBAR_CAT";

void PersistSettings(UserSettings* settings) {
  if (!settings)
    return;
  (void)settings->Save();
}

std::string ResolveShortcutHint(const ShortcutManager* shortcut_manager,
                                const std::string& action,
                                const std::string& fallback) {
  if (shortcut_manager != nullptr && !action.empty()) {
    const std::string display = shortcut_manager->GetDisplayString(action);
    if (!display.empty()) {
      return display;
    }
  }
  return fallback;
}

std::string ResolveCategoryShortcutHint(const ShortcutManager* shortcut_manager,
                                        const std::string& category) {
  if (category == "Agent") {
    return ResolveShortcutHint(shortcut_manager, "Agent Editor",
                               gui::FormatCtrlShiftShortcut(ImGuiKey_A));
  }

  struct CategoryKey {
    EditorType type;
    ImGuiKey key;
  };
  static constexpr CategoryKey kEditorCategoryKeys[] = {
      {EditorType::kOverworld, ImGuiKey_1},
      {EditorType::kDungeon, ImGuiKey_2},
      {EditorType::kGraphics, ImGuiKey_3},
      {EditorType::kSprite, ImGuiKey_4},
      {EditorType::kMessage, ImGuiKey_5},
      {EditorType::kMusic, ImGuiKey_6},
      {EditorType::kPalette, ImGuiKey_7},
      {EditorType::kScreen, ImGuiKey_8},
      {EditorType::kAssembly, ImGuiKey_9},
      {EditorType::kSettings, ImGuiKey_Comma},
  };
  const EditorType type = EditorRegistry::GetEditorTypeFromCategory(category);
  for (const auto& entry : kEditorCategoryKeys) {
    if (entry.type == type) {
      const std::string action =
          absl::StrFormat("switch.%d", static_cast<int>(entry.type));
      return ResolveShortcutHint(shortcut_manager, action,
                                 gui::FormatCtrlShortcut(entry.key));
    }
  }
  return {};
}

std::string ResolveMoreActionShortcut(const ShortcutManager* shortcut_manager,
                                      const MoreAction& action) {
  if (!action.shortcut.empty()) {
    return WindowSidebar::FormatShortcutHint(action.shortcut);
  }
  if (shortcut_manager == nullptr) {
    return {};
  }
  if (action.id == "command_palette") {
    return shortcut_manager->GetDisplayString("Command Palette");
  }
  if (action.id == "keyboard_shortcuts") {
    return shortcut_manager->GetDisplayString("Keyboard Shortcuts");
  }
  if (action.id == "open_rom_project") {
    return shortcut_manager->GetDisplayString("Open");
  }
  if (action.id == "settings") {
    return shortcut_manager->GetDisplayString(
        absl::StrFormat("switch.%d", static_cast<int>(EditorType::kSettings)));
  }
  return {};
}
}  // namespace

ActivityBar::ActivityBar(
    WorkspaceWindowManager& window_manager,
    std::function<bool()> is_dungeon_workbench_mode,
    std::function<void(bool)> set_dungeon_workflow_mode,
    std::function<EditorContextSnapshot(const std::string&)> context_provider)
    : window_manager_(window_manager),
      is_dungeon_workbench_mode_(is_dungeon_workbench_mode),
      set_dungeon_workflow_mode_(set_dungeon_workflow_mode),
      window_browser_(window_manager),
      window_sidebar_(
          window_manager, std::move(is_dungeon_workbench_mode),
          std::move(set_dungeon_workflow_mode),
          [this]() { return GetBottomReservedHeight(); },
          std::move(context_provider)),
      actions_registry_(std::make_unique<MoreActionsRegistry>()) {}

ActivityBar::~ActivityBar() = default;

bool ActivityBar::IsCategoryRomRequired(const std::string& category) {
  return StatusBar::IsCategoryRomRequired(category);
}

float ActivityBar::GetScaledBarWidth() {
  const ImVec2 icon_size = gui::IconSize::ActivityBar();
  // Round up to whole pixels so ImGui window sizing never truncates below
  // icon_size.x (e.g., 43.2px -> 43px at 0.9x).
  return std::ceil(
      std::max(gui::ScaledPx(gui::UIConfig::kActivityBarWidth), icon_size.x));
}

float ActivityBar::GetBottomReservedHeight() const {
  if (!user_settings_ || !user_settings_->prefs().show_status_bar) {
    return 0.0f;
  }
  return StatusBar::GetScaledHeight();
}

std::vector<std::string> ActivityBar::SortCategories(
    const std::vector<std::string>& input,
    const std::vector<std::string>& order,
    const std::unordered_set<std::string>& pinned,
    const std::unordered_set<std::string>& hidden) {
  // visible preserves input order, filters hidden.
  std::vector<std::string> visible;
  visible.reserve(input.size());
  std::unordered_set<std::string> visible_set;
  visible_set.reserve(input.size());
  for (const auto& c : input) {
    if (hidden.count(c))
      continue;
    visible.push_back(c);
    visible_set.insert(c);
  }

  // Pinned ∩ visible, in input order.
  std::vector<std::string> pinned_visible;
  std::unordered_set<std::string> pinned_visible_set;
  for (const auto& c : input) {
    if (visible_set.count(c) && pinned.count(c)) {
      pinned_visible.push_back(c);
      pinned_visible_set.insert(c);
    }
  }

  // When the user has never customized the order, preserve the canonical
  // input ordering for every non-pinned visible entry. Only once `order` has
  // content do we split into "explicit order" + "true newcomers alphabetical".
  std::vector<std::string> ordered;
  std::vector<std::string> newcomers;

  if (order.empty()) {
    for (const auto& c : visible) {
      if (pinned_visible_set.count(c))
        continue;
      ordered.push_back(c);
    }
  } else {
    std::unordered_set<std::string> ordered_set;
    for (const auto& c : order) {
      if (!visible_set.count(c))
        continue;
      if (pinned_visible_set.count(c))
        continue;
      ordered.push_back(c);
      ordered_set.insert(c);
    }
    std::unordered_set<std::string> order_set(order.begin(), order.end());
    for (const auto& c : visible) {
      if (pinned_visible_set.count(c))
        continue;
      if (order_set.count(c))
        continue;
      newcomers.push_back(c);
    }
    std::sort(newcomers.begin(), newcomers.end());
  }

  std::vector<std::string> result;
  result.reserve(pinned_visible.size() + ordered.size() + newcomers.size());
  result.insert(result.end(), pinned_visible.begin(), pinned_visible.end());
  result.insert(result.end(), ordered.begin(), ordered.end());
  result.insert(result.end(), newcomers.begin(), newcomers.end());
  return result;
}

void ActivityBar::Render(
    size_t session_id, const std::string& active_category,
    const std::vector<std::string>& all_categories,
    const std::unordered_set<std::string>& active_editor_categories,
    std::function<bool()> has_rom, std::function<bool()> is_rom_dirty,
    std::function<int()> pending_dungeon_rooms) {
  window_sidebar_.DrawContextDetailsWindow(session_id);
  if (!window_manager_.IsSidebarVisible())
    return;

  const ImGuiViewport* viewport = ImGui::GetMainViewport();
  const ImVec2 viewport_size =
      viewport ? viewport->WorkSize : ImVec2(1280.0f, 720.0f);
  const float font_size =
      ImGui::GetCurrentContext() && ImGui::GetFontSize() > 0.0f
          ? ImGui::GetFontSize()
          : 13.0f;
  const gui::ViewportLayoutState viewport_state =
      gui::ResolveActiveViewportLayoutState(viewport_size, font_size);
  const float scaled_bar_width = GetScaledBarWidth();
  const ChromeLayoutMetrics chrome = ChromeLayoutSolver::SolveWorkspaceChrome(
      ChromeLayoutInput{.viewport = viewport_state,
                        .activity_bar_width = scaled_bar_width});

  // Dashboard suppresses the panel without changing the expanded preference.
  const bool dashboard_active =
      (active_category == WorkspaceWindowManager::kDashboardCategory);
  bool panel_suppressed_by_drawer = false;
  if (window_manager_.IsSidebarExpanded() && !dashboard_active) {
    const float viewport_width = viewport_size.x;
    const auto* drawer = ImGui::FindWindowByName("##RightPanel");
    if (drawer && drawer->Active) {
      ChromeLayoutInput overlap_input;
      overlap_input.viewport = viewport_state;
      overlap_input.activity_bar_width = chrome.effective_activity_bar_width;
      overlap_input.left_panel_width =
          window_manager_.GetActiveSidePanelWidth(viewport_width);
      overlap_input.right_drawer_width = drawer->SizeFull.x;
      overlap_input.right_drawer_budget_width = drawer->SizeFull.x;
      panel_suppressed_by_drawer =
          ChromeLayoutSolver::SolveWorkspaceChrome(overlap_input)
              .side_panels_overlay;
    }
  }

  if (chrome.show_activity_bar) {
    DrawActivityBarStrip(
        session_id, active_category, all_categories, active_editor_categories,
        has_rom, std::move(is_rom_dirty), std::move(pending_dungeon_rooms),
        panel_suppressed_by_drawer);
  }

  if (window_manager_.IsSidebarExpanded() && !dashboard_active &&
      !panel_suppressed_by_drawer) {
    DrawSidePanel(session_id, active_category, has_rom);
  }
}

void ActivityBar::DrawCategoryContextMenu(const std::string& category,
                                          size_t session_id,
                                          const std::string& active_category,
                                          bool rom_loaded) {
  // ImGui generates a stable popup id from the last item by default, but we
  // pass an explicit id so the popup survives ImGui::PushID changes.
  std::string popup_id = absl::StrFormat("##SidebarCtx_%s", category);
  if (!ImGui::BeginPopupContextItem(popup_id.c_str()))
    return;

  const std::string icon = WorkspaceWindowManager::GetCategoryIcon(category);
  const std::string header =
      icon.empty() ? category
                   : absl::StrFormat("%s %s", icon.c_str(), category.c_str());
  gui::ColoredText(header.c_str(), gui::GetPrimaryVec4());
  ImGui::Separator();

  const bool is_active = (category == active_category);
  const bool category_enabled = rom_loaded || !IsCategoryRomRequired(category);
  const bool sidebar_expanded = window_manager_.IsSidebarExpanded();
  const bool has_category_windows =
      !window_manager_.GetWindowsInCategory(session_id, category).empty();

  std::vector<gui::MenuItemSpec> items;

  if (!is_active) {
    gui::MenuItemSpec switch_item(
        absl::StrFormat("Switch to %s", category.c_str()), ICON_MD_SWAP_HORIZ,
        [this, category]() {
          window_manager_.SetActiveCategory(category);
          window_manager_.TriggerCategorySelected(category);
        });
    switch_item.enabled_condition = [category_enabled]() {
      return category_enabled;
    };
    if (!category_enabled) {
      switch_item.tooltip = "Open ROM required";
      switch_item.color = gui::GetWarningVec4();
    }
    items.push_back(std::move(switch_item));
  }

  {
    gui::MenuItemSpec show_all(
        absl::StrFormat("Show All Windows in %s", category.c_str()),
        ICON_MD_VISIBILITY, [this, session_id, category]() {
          window_manager_.ShowAllWindowsInCategory(session_id, category);
        });
    show_all.enabled_condition = [has_category_windows]() {
      return has_category_windows;
    };
    items.push_back(std::move(show_all));

    gui::MenuItemSpec hide_all(
        absl::StrFormat("Hide All Windows in %s", category.c_str()),
        ICON_MD_VISIBILITY_OFF, [this, session_id, category]() {
          window_manager_.HideAllWindowsInCategory(session_id, category);
        });
    hide_all.enabled_condition = [has_category_windows]() {
      return has_category_windows;
    };
    hide_all.separator_after = true;
    items.push_back(std::move(hide_all));
  }

  items.emplace_back(sidebar_expanded ? "Collapse Sidebar" : "Expand Sidebar",
                     sidebar_expanded ? ICON_MD_CHEVRON_LEFT
                                      : ICON_MD_CHEVRON_RIGHT,
                     [this, sidebar_expanded]() {
                       window_manager_.SetSidebarExpanded(!sidebar_expanded);
                     });
  items.back().separator_after = true;

  if (user_settings_) {
    auto& prefs = user_settings_->prefs();
    const bool is_pinned = prefs.sidebar_pinned.count(category) > 0;
    const bool is_hidden = prefs.sidebar_hidden.count(category) > 0;
    const size_t hidden_count = prefs.sidebar_hidden.size();
    const bool order_empty = prefs.sidebar_order.empty();
    const bool none_hidden = prefs.sidebar_hidden.empty();

    items.emplace_back(is_pinned ? "Unpin from Top" : "Pin to Top",
                       ICON_MD_PUSH_PIN,
                       [&prefs, category, is_pinned, this]() {
                         if (is_pinned) {
                           prefs.sidebar_pinned.erase(category);
                         } else {
                           prefs.sidebar_pinned.insert(category);
                         }
                         PersistSettings(user_settings_);
                       });
    items.emplace_back(is_hidden ? "Show on Sidebar" : "Hide from Sidebar",
                       is_hidden ? ICON_MD_VISIBILITY : ICON_MD_VISIBILITY_OFF,
                       [&prefs, category, is_hidden, this]() {
                         if (is_hidden) {
                           prefs.sidebar_hidden.erase(category);
                         } else {
                           prefs.sidebar_hidden.insert(category);
                         }
                         PersistSettings(user_settings_);
                       });
    items.back().separator_after = true;

    gui::MenuItemSpec reset_order(tr("Reset Sidebar Order"), ICON_MD_RESTORE,
                                  [&prefs, this]() {
                                    prefs.sidebar_order.clear();
                                    PersistSettings(user_settings_);
                                  });
    reset_order.enabled_condition = [order_empty]() { return !order_empty; };
    items.push_back(std::move(reset_order));

    gui::MenuItemSpec show_hidden(
        absl::StrFormat("Show All Hidden Categories (%zu)", hidden_count),
        ICON_MD_VISIBILITY, [&prefs, this]() {
          prefs.sidebar_hidden.clear();
          PersistSettings(user_settings_);
        });
    show_hidden.enabled_condition = [none_hidden]() { return !none_hidden; };
    items.push_back(std::move(show_hidden));
  }

  gui::RenderMenuItems(items);
  ImGui::EndPopup();
}

void ActivityBar::DrawActivityBarBackgroundContextMenu() {
  if (!ImGui::BeginPopupContextWindow(
          "##ActivityBarBgCtx",
          ImGuiPopupFlags_MouseButtonRight |
              ImGuiPopupFlags_NoOpenOverItems)) {
    return;
  }

  const bool sidebar_expanded = window_manager_.IsSidebarExpanded();
  std::vector<gui::MenuItemSpec> items;
  items.emplace_back(sidebar_expanded ? "Collapse Sidebar" : "Expand Sidebar",
                     sidebar_expanded ? ICON_MD_CHEVRON_LEFT
                                      : ICON_MD_CHEVRON_RIGHT,
                     [this, sidebar_expanded]() {
                       window_manager_.SetSidebarExpanded(!sidebar_expanded);
                     });

  if (user_settings_) {
    auto& prefs = user_settings_->prefs();
    const size_t hidden_count = prefs.sidebar_hidden.size();
    const bool order_empty = prefs.sidebar_order.empty();
    const bool none_hidden = prefs.sidebar_hidden.empty();
    items.back().separator_after = true;

    gui::MenuItemSpec reset_order(tr("Reset Sidebar Order"), ICON_MD_RESTORE,
                                  [&prefs, this]() {
                                    prefs.sidebar_order.clear();
                                    PersistSettings(user_settings_);
                                  });
    reset_order.enabled_condition = [order_empty]() { return !order_empty; };
    items.push_back(std::move(reset_order));

    gui::MenuItemSpec show_hidden(
        absl::StrFormat("Show All Hidden Categories (%zu)", hidden_count),
        ICON_MD_VISIBILITY, [&prefs, this]() {
          prefs.sidebar_hidden.clear();
          PersistSettings(user_settings_);
        });
    show_hidden.enabled_condition = [none_hidden]() { return !none_hidden; };
    items.push_back(std::move(show_hidden));
  }

  gui::RenderMenuItems(items);
  ImGui::EndPopup();
}

std::vector<std::string> ActivityBar::ReorderCategories(
    const std::vector<std::string>& visible_categories,
    const std::vector<std::string>& current_order,
    const std::unordered_set<std::string>& pinned,
    const std::string& source_category, const std::string& target_category,
    bool insert_after) {
  if (source_category == target_category ||
      pinned.count(source_category) > 0 || pinned.count(target_category) > 0) {
    return current_order;
  }

  auto in_visible = [&visible_categories](const std::string& name) {
    return std::find(visible_categories.begin(), visible_categories.end(),
                     name) != visible_categories.end();
  };
  if (!in_visible(source_category) || !in_visible(target_category)) {
    return current_order;
  }

  std::vector<std::string> next_order;
  std::unordered_set<std::string> seen;
  next_order.reserve(visible_categories.size() + current_order.size());

  // Seed from visible unpinned items in current display order so untouched
  // icons remain anchored instead of falling back to alphabetical sorting.
  for (const auto& cat : visible_categories) {
    if (pinned.count(cat) == 0 && seen.insert(cat).second) {
      next_order.push_back(cat);
    }
  }
  // Preserve tracked hidden/offscreen items at the tail.
  for (const auto& cat : current_order) {
    if (pinned.count(cat) == 0 && seen.insert(cat).second) {
      next_order.push_back(cat);
    }
  }

  auto rm = std::remove(next_order.begin(), next_order.end(), source_category);
  if (rm != next_order.end()) {
    next_order.erase(rm, next_order.end());
  }

  auto dst = std::find(next_order.begin(), next_order.end(), target_category);
  if (dst == next_order.end()) {
    return current_order;
  }
  if (insert_after) {
    ++dst;
  }
  next_order.insert(dst, source_category);
  return next_order;
}

void ActivityBar::HandleReorderDragAndDrop(
    const std::string& category,
    const std::vector<std::string>& visible_categories) {
  if (!user_settings_)
    return;
  auto& prefs = user_settings_->prefs();

  // Pinned items participate in pin grouping but not in drag-reorder — the
  // pin block's order is driven by the registry's canonical order.
  const bool is_pinned = prefs.sidebar_pinned.count(category) > 0;
  const ImVec2 rect_min = ImGui::GetItemRectMin();
  const ImVec2 rect_max = ImGui::GetItemRectMax();

  if (!is_pinned &&
      ImGui::BeginDragDropSource(ImGuiDragDropFlags_SourceAllowNullID)) {
    ImGui::SetDragDropPayload(kSidebarDragPayload, category.data(),
                              category.size());
    ImGui::TextUnformatted(category.c_str());
    ImGui::EndDragDropSource();
  }

  if (ImGui::BeginDragDropTarget()) {
    const ImGuiPayload* payload = ImGui::AcceptDragDropPayload(
        kSidebarDragPayload, ImGuiDragDropFlags_AcceptBeforeDelivery |
                                 ImGuiDragDropFlags_AcceptNoDrawDefaultRect);
    if (payload != nullptr && payload->Data != nullptr) {
      std::string src(static_cast<const char*>(payload->Data),
                      static_cast<size_t>(payload->DataSize));
      if (src != category && !prefs.sidebar_pinned.count(src) &&
          !prefs.sidebar_pinned.count(category)) {
        const float mid_y = (rect_min.y + rect_max.y) * 0.5f;
        const bool insert_after = ImGui::GetMousePos().y >= mid_y;
        const float line_y = insert_after ? rect_max.y : rect_min.y;
        ImGui::GetWindowDrawList()->AddLine(
            ImVec2(rect_min.x + 2.0f, line_y),
            ImVec2(rect_max.x - 2.0f, line_y),
            ImGui::GetColorU32(gui::GetPrimaryVec4()), 2.0f);
        if (payload->IsDelivery()) {
          prefs.sidebar_order = ReorderCategories(
              visible_categories, prefs.sidebar_order, prefs.sidebar_pinned,
              src, category, insert_after);
          PersistSettings(user_settings_);
        }
      }
    }
    ImGui::EndDragDropTarget();
  }
}

void ActivityBar::DrawActivityBarStrip(
    size_t session_id, const std::string& active_category,
    const std::vector<std::string>& all_categories,
    const std::unordered_set<std::string>& active_editor_categories,
    std::function<bool()> has_rom, std::function<bool()> is_rom_dirty,
    std::function<int()> pending_dungeon_rooms,
    bool panel_suppressed_by_drawer) {

  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  const ImGuiViewport* viewport = ImGui::GetMainViewport();
  const ImVec2 work_pos = viewport ? viewport->WorkPos : ImVec2(0.0f, 0.0f);
  const ImVec2 work_size =
      viewport ? viewport->WorkSize : ImVec2(1280.0f, 720.0f);
  const float top_inset = gui::LayoutHelpers::GetTopInset();
  const auto safe_area = gui::LayoutHelpers::GetSafeAreaInsets();
  const float bottom_reserved = GetBottomReservedHeight();
  const float viewport_height =
      std::max(0.0f, work_size.y - top_inset - safe_area.bottom -
                         bottom_reserved);
  const ImVec2 icon_size = gui::IconSize::ActivityBar();
  const float bar_width = GetScaledBarWidth();

  constexpr ImGuiWindowFlags kExtraFlags =
      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoFocusOnAppearing |
      ImGuiWindowFlags_NoNavFocus | ImGuiWindowFlags_NoBringToFrontOnFocus;

  gui::FixedPanel bar(
      "##ActivityBar",
      ImVec2(work_pos.x, work_pos.y + top_inset),
      ImVec2(bar_width, viewport_height),
      {.bg = gui::ConvertColorToImVec4(theme.surface),
       .border = gui::ConvertColorToImVec4(theme.text_disabled),
       .padding = {0.0f, gui::ScaledPx(6.0f)},
       .spacing = {0.0f, gui::ScaledPx(4.0f)},
       .border_size = 0.0f,
       .rounding = 0.0f},
      kExtraFlags);

  if (bar) {

    // Global Search / Command Palette at top
    const std::string search_shortcut =
        ResolveShortcutHint(shortcut_manager_, "Global Search",
                            gui::FormatCtrlShiftShortcut(ImGuiKey_K));
    const std::string search_tooltip =
        search_shortcut.empty()
            ? std::string("Global Search")
            : absl::StrFormat("Global Search (%s)", search_shortcut.c_str());
    if (gui::TransparentIconButton(ICON_MD_SEARCH, icon_size,
                                   search_tooltip.c_str(), false,
                                   ImVec4{}, "activity_bar", "search")) {
      window_manager_.TriggerShowSearch();
    }

    // Separator
    ImGui::Spacing();
    ImVec2 sep_p1 = ImGui::GetCursorScreenPos();
    ImVec2 sep_p2 = ImVec2(sep_p1.x + bar_width, sep_p1.y);
    ImGui::GetWindowDrawList()->AddLine(
        sep_p1, sep_p2,
        ImGui::ColorConvertFloat4ToU32(gui::ConvertColorToImVec4(theme.border)),
        1.0f);
    ImGui::Spacing();

    bool rom_loaded = has_rom ? has_rom() : false;

    // Apply per-user pin/order/hide prefs if available. Dashboard category
    // always stays excluded regardless of prefs so we strip it first.
    std::vector<std::string> filtered_input;
    filtered_input.reserve(all_categories.size());
    for (const auto& cat : all_categories) {
      if (cat == WorkspaceWindowManager::kDashboardCategory)
        continue;
      filtered_input.push_back(cat);
    }

    std::vector<std::string> effective = filtered_input;
    if (user_settings_) {
      const auto& prefs = user_settings_->prefs();
      effective = SortCategories(filtered_input, prefs.sidebar_order,
                                 prefs.sidebar_pinned, prefs.sidebar_hidden);

      // Empty-state guard: if the user hid every category, silently reset
      // the hidden set so the rail stays usable.
      if (effective.empty() && !filtered_input.empty()) {
        user_settings_->prefs().sidebar_hidden.clear();
        PersistSettings(user_settings_);
        effective = filtered_input;
      }
    }

    // Draw categories in a scrollable child region so short heights (e.g.
    // < 730px) never overlap the pinned bottom More Actions button.
    const ImVec2 more_btn_size = gui::IconSize::Large();
    const float footer_reserve = more_btn_size.y + gui::ScaledPx(4.0f);
    const float scroll_height = std::max(
        1.0f, viewport_height - ImGui::GetCursorPosY() - footer_reserve);
    if (ImGui::BeginChild(
            "##ActivityBarCategories", ImVec2(bar_width, scroll_height),
            ImGuiChildFlags_None, ImGuiWindowFlags_NoBackground)) {
      const std::string sidebar_shortcut = ResolveShortcutHint(
          shortcut_manager_, "view.toggle_side_panel",
          gui::FormatShortcut({ImGuiMod_Ctrl, ImGuiMod_Alt, ImGuiKey_E}));
      const bool rom_dirty = is_rom_dirty ? is_rom_dirty() : false;

      // Draw categories in effective order.
      for (const auto& cat : effective) {
        const bool is_selected = (cat == active_category);
        const bool panel_expanded =
            window_manager_.IsSidebarExpanded() && !panel_suppressed_by_drawer;
        const bool has_active_editor = active_editor_categories.count(cat) > 0;

        // Emulator, Agent and Planning work without a ROM.
        const bool category_enabled = rom_loaded || !IsCategoryRomRequired(cat);
        const bool is_active_icon = is_selected && category_enabled;

        const EditorType editor_type =
            EditorRegistry::GetEditorTypeFromCategory(cat);
        const bool experiments_enabled =
            user_settings_ && user_settings_->prefs().show_experimental_editors;
        const bool experimental_warning =
            EditorRegistry::ShouldWarnAboutExperimentalEditor(
                editor_type, experiments_enabled);

        // Get category-specific theme colors for expressive appearance
        auto cat_theme = WorkspaceWindowManager::GetCategoryTheme(cat);
        ImVec4 cat_color(cat_theme.r, cat_theme.g, cat_theme.b, cat_theme.a);
        ImVec4 glow_color(cat_theme.glow_r, cat_theme.glow_g, cat_theme.glow_b,
                          1.0f);

        // Active Indicator with category-specific colors
        if (is_selected && category_enabled && panel_expanded) {
          ImVec2 pos = ImGui::GetCursorScreenPos();
          const float px1 = gui::ScaledPx(1.0f);

          // Outer glow shadow (subtle, category color at 15% opacity)
          ImVec4 outer_glow = glow_color;
          outer_glow.w = 0.15f;
          ImGui::GetWindowDrawList()->AddRectFilled(
              ImVec2(pos.x - px1, pos.y - px1),
              ImVec2(pos.x + icon_size.x + px1, pos.y + icon_size.y + px1),
              ImGui::ColorConvertFloat4ToU32(outer_glow), gui::ScaledPx(4.0f));

          // Background highlight (category glow at 30% opacity)
          ImVec4 highlight = glow_color;
          highlight.w = 0.30f;
          ImGui::GetWindowDrawList()->AddRectFilled(
              pos, ImVec2(pos.x + icon_size.x, pos.y + icon_size.y),
              ImGui::ColorConvertFloat4ToU32(highlight), gui::ScaledPx(2.0f));

          // Left accent border (4px scaled, category-specific color)
          ImGui::GetWindowDrawList()->AddRectFilled(
              pos, ImVec2(pos.x + gui::ScaledPx(4.0f), pos.y + icon_size.y),
              ImGui::ColorConvertFloat4ToU32(cat_color));
        }

        std::string icon = WorkspaceWindowManager::GetCategoryIcon(cat);

        // Subtle indicator even when collapsed
        if (is_selected && category_enabled && !panel_expanded) {
          ImVec2 pos = ImGui::GetCursorScreenPos();
          ImVec4 highlight = glow_color;
          highlight.w = 0.15f;
          ImGui::GetWindowDrawList()->AddRectFilled(
              pos, ImVec2(pos.x + icon_size.x, pos.y + icon_size.y),
              ImGui::ColorConvertFloat4ToU32(highlight), gui::ScaledPx(2.0f));
          ImVec4 accent = cat_color;
          accent.w = 0.6f;
          ImGui::GetWindowDrawList()->AddRectFilled(
              pos, ImVec2(pos.x + gui::ScaledPx(3.0f), pos.y + icon_size.y),
              ImGui::ColorConvertFloat4ToU32(accent));
        }

        // Dim indicator for categories whose editor is open but not currently
        // selected. Makes "what's open" readable at a glance without competing
        // with the full selection glow above.
        if (!is_selected && category_enabled && has_active_editor) {
          ImVec2 pos = ImGui::GetCursorScreenPos();
          ImVec4 dim_accent = cat_color;
          dim_accent.w = 0.35f;
          const float inset_y = gui::ScaledPx(8.0f);
          const float bar_w = gui::ScaledPx(3.0f);
          ImGui::GetWindowDrawList()->AddRectFilled(
              ImVec2(pos.x + icon_size.x - bar_w, pos.y + inset_y),
              ImVec2(pos.x + icon_size.x, pos.y + icon_size.y - inset_y),
              ImGui::ColorConvertFloat4ToU32(dim_accent), gui::ScaledPx(1.5f));
        }

        // Pinned badge — small tick in the top-left corner.
        bool is_pinned = user_settings_ &&
                         user_settings_->prefs().sidebar_pinned.count(cat) > 0;

        // Always pass category color so inactive icons remain visible
        ImVec4 icon_color = cat_color;
        {
          gui::DisabledScope disabled(!category_enabled);
          if (gui::TransparentIconButton(icon.c_str(), icon_size, nullptr,
                                         is_active_icon, icon_color,
                                         "activity_bar", cat.c_str())) {
            if (category_enabled) {
              if (cat == active_category) {
                // Explicit toggle only — selecting a category must not auto-open
                // WindowSidebar (ActivityBar-only default).
                window_manager_.ToggleSidebarExpanded();
              } else {
                window_manager_.SetActiveCategory(cat);
                window_manager_.TriggerCategorySelected(cat);
              }
            }
          }
        }

        // Context menu + drag-drop anchor on the icon's last-drawn rect.
        DrawCategoryContextMenu(cat, session_id, active_category, rom_loaded);
        HandleReorderDragAndDrop(cat, effective);

        if (is_pinned) {
          ImVec2 pin_min = ImGui::GetItemRectMin();
          ImVec4 pin_color = cat_color;
          pin_color.w = 0.85f;
          const float pin_offset = gui::ScaledPx(6.0f);
          ImGui::GetWindowDrawList()->AddCircleFilled(
              ImVec2(pin_min.x + pin_offset, pin_min.y + pin_offset),
              gui::ScaledPx(2.5f), ImGui::ColorConvertFloat4ToU32(pin_color));
        }

        const int pending_rooms =
            (cat == "Dungeon" && pending_dungeon_rooms)
                ? pending_dungeon_rooms()
                : 0;
        const bool dungeon_pending = cat == "Dungeon" && pending_rooms > 0;

        // Dirty-ROM dot badge on the currently selected category's icon.
        // We draw after the button so it paints on top.
        if (is_selected && category_enabled && rom_dirty) {
          ImVec2 last_min = ImGui::GetItemRectMin();
          ImVec2 last_max = ImGui::GetItemRectMax();
          const float dot_offset = gui::ScaledPx(7.0f);
          ImVec2 dot_center(last_max.x - dot_offset, last_min.y + dot_offset);
          ImVec4 dot_color = gui::ConvertColorToImVec4(theme.warning);
          ImGui::GetWindowDrawList()->AddCircleFilled(
              dot_center, gui::ScaledPx(3.5f),
              ImGui::ColorConvertFloat4ToU32(dot_color));
        }

        if (category_enabled && dungeon_pending) {
          ImVec2 last_min = ImGui::GetItemRectMin();
          const float dot_offset = gui::ScaledPx(7.0f);
          ImVec2 pending_center(last_min.x + dot_offset,
                                last_min.y + dot_offset);
          ImVec4 pending_color = gui::ConvertColorToImVec4(theme.warning);
          ImGui::GetWindowDrawList()->AddCircleFilled(
              pending_center, gui::ScaledPx(3.0f),
              ImGui::ColorConvertFloat4ToU32(pending_color));
        }

        // Tooltip with status information
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
          const std::string cat_shortcut =
              ResolveCategoryShortcutHint(shortcut_manager_, cat);
          ImGui::BeginTooltip();
          if (cat_shortcut.empty()) {
            ImGui::Text("%s %s", icon.c_str(), cat.c_str());
          } else {
            ImGui::Text("%s %s (%s)", icon.c_str(), cat.c_str(),
                        cat_shortcut.c_str());
          }
          if (!category_enabled) {
            gui::ColoredText("Open ROM required",
                             gui::ConvertColorToImVec4(theme.warning));
          } else if (experimental_warning) {
            gui::ColoredText(
                "Experimental — available with defensive save safeguards",
                gui::ConvertColorToImVec4(theme.warning));
          } else if (has_active_editor) {
            gui::ColoredText(
                is_selected ? "Active editor" : "Editor open (click to focus)",
                gui::ConvertColorToImVec4(theme.success));
          } else {
            gui::ColoredText(is_selected ? "Selected category"
                                         : "Click to view windows",
                             gui::GetTextSecondaryVec4());
          }
          if (is_selected && category_enabled) {
            if (panel_suppressed_by_drawer) {
              gui::ColoredText("Sidebar hidden while Right Drawer is open",
                               gui::GetTextSecondaryVec4());
            } else if (!sidebar_shortcut.empty()) {
              gui::ColoredTextF(gui::GetTextSecondaryVec4(),
                                panel_expanded
                                    ? "Click or %s to collapse sidebar"
                                    : "Click or %s to expand sidebar",
                                sidebar_shortcut.c_str());
            } else {
              gui::ColoredText(panel_expanded ? "Click to collapse sidebar"
                                              : "Click to expand sidebar",
                               gui::GetTextSecondaryVec4());
            }
          }
          if (is_pinned) {
            gui::ColoredText("Pinned (right-click to unpin)",
                             gui::GetTextSecondaryVec4());
          } else if (user_settings_) {
            gui::ColoredText("Right-click for options • drag to reorder",
                             gui::GetTextSecondaryVec4());
          }
          if (is_selected && rom_dirty) {
            gui::ColoredText("ROM has unsaved changes",
                             gui::ConvertColorToImVec4(theme.warning));
          }
          if (dungeon_pending) {
            gui::ColoredTextF(gui::ConvertColorToImVec4(theme.warning),
                              "%d dungeon room%s pending apply", pending_rooms,
                              pending_rooms == 1 ? "" : "s");
          }
          ImGui::EndTooltip();
        }
      }

      // Empty-space right-click inside the category strip.
      DrawActivityBarBackgroundContextMenu();
    }
    ImGui::EndChild();

    // Draw "More Actions" button pinned at the bottom inside the bar window.
    ImGui::SetCursorPosY(std::max(0.0f, viewport_height - more_btn_size.y));

    const bool more_menu_open = ImGui::IsPopupOpen("ActivityBarMoreMenu");
    if (gui::TransparentIconButton(ICON_MD_MORE_HORIZ, more_btn_size,
                                   "More Actions", more_menu_open, ImVec4{},
                                   "activity_bar", "more_actions")) {
      ImGui::OpenPopup("ActivityBarMoreMenu");
    }

    if (ImGui::BeginPopup("ActivityBarMoreMenu")) {
      const bool has_registry_actions =
          actions_registry_ && !actions_registry_->empty();
      if (has_registry_actions) {
        actions_registry_->ForEach([this](const MoreAction& action) {
          std::string label;
          if (action.icon != nullptr) {
            label = absl::StrFormat("%s %s", action.icon, action.label);
          } else {
            label = action.label;
          }
          const std::string shortcut =
              ResolveMoreActionShortcut(shortcut_manager_, action);
          const char* shortcut_cstr =
              shortcut.empty() ? nullptr : shortcut.c_str();
          bool enabled = !action.enabled_fn || action.enabled_fn();
          if (ImGui::MenuItem(label.c_str(), shortcut_cstr,
                              /*selected=*/false, enabled)) {
            if (action.on_invoke)
              action.on_invoke();
          }
        });
        ImGui::Separator();
      }
      const std::string hide_shortcut =
          ResolveShortcutHint(shortcut_manager_, "view.toggle_activity_bar",
                              gui::FormatCtrlShortcut(ImGuiKey_B));
      if (ImGui::MenuItem(ICON_MD_VISIBILITY_OFF " Hide Activity Bar",
                          hide_shortcut.empty() ? nullptr
                                                : hide_shortcut.c_str())) {
        window_manager_.ToggleSidebarVisibility();
      }
      ImGui::EndPopup();
    }

    // Empty-space right-click on ActivityBar chrome (footer / padding).
    DrawActivityBarBackgroundContextMenu();
  }
  // FixedPanel destructor handles End() + PopStyleVar/PopStyleColor
}

void ActivityBar::DrawSidePanel(size_t session_id, const std::string& category,
                                std::function<bool()> has_rom) {
  window_sidebar_.Draw(session_id, category, std::move(has_rom));
}

void ActivityBar::DrawWindowBrowser(size_t session_id, bool* p_open) {
  window_browser_.Draw(session_id, p_open);
}

}  // namespace editor
}  // namespace yaze
