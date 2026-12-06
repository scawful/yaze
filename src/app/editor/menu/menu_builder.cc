#include "app/editor/menu/menu_builder.h"

#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "app/editor/layout/chrome_layout_solver.h"
#include "app/gui/automation/widget_auto_register.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/layout/viewport_layout_state.h"
#include "util/i18n/tr.h"

namespace yaze {
namespace editor {

MenuBuilder& MenuBuilder::BeginMenu(const char* label, const char* icon) {
  if (!label) {
    return *this;
  }
  Menu menu;
  menu.label = label;
  if (icon) {
    menu.icon = icon;
  }
  menus_.push_back(menu);
  current_menu_ = &menus_.back();
  return *this;
}

MenuBuilder& MenuBuilder::BeginSubMenu(const char* label, const char* icon,
                                       EnabledCheck enabled) {
  if (!current_menu_ || !label)
    return *this;

  MenuItem item;
  item.type = MenuItem::Type::kSubMenuBegin;
  item.label = label;
  if (icon) {
    item.icon = icon;
  }
  item.enabled = enabled;
  current_menu_->items.push_back(item);
  return *this;
}

MenuBuilder& MenuBuilder::EndMenu() {
  if (!current_menu_)
    return *this;

  // Drop trailing separators before closing a submenu or top-level menu.
  while (!current_menu_->items.empty() &&
         current_menu_->items.back().type == MenuItem::Type::kSeparator) {
    current_menu_->items.pop_back();
  }

  // Check if we're ending a submenu or top-level menu
  // We need to track nesting depth to handle nested submenus correctly
  bool is_submenu = false;
  int depth = 0;

  for (auto it = current_menu_->items.rbegin();
       it != current_menu_->items.rend(); ++it) {
    if (it->type == MenuItem::Type::kSubMenuEnd) {
      depth++;  // Found an end, so we need to skip its matching begin
    } else if (it->type == MenuItem::Type::kSubMenuBegin) {
      if (depth == 0) {
        // Found an unmatched begin - this is what we're closing
        is_submenu = true;
        break;
      }
      depth--;  // This begin matches a previous end
    }
  }

  if (is_submenu) {
    MenuItem item;
    item.type = MenuItem::Type::kSubMenuEnd;
    current_menu_->items.push_back(item);
  } else {
    current_menu_ = nullptr;
  }

  return *this;
}

MenuBuilder& MenuBuilder::Item(const char* label, const char* icon,
                               Callback callback, const char* shortcut,
                               EnabledCheck enabled, EnabledCheck checked) {
  if (!current_menu_ || !label)
    return *this;

  MenuItem item;
  item.type = MenuItem::Type::kItem;
  item.label = label;
  if (icon) {
    item.icon = icon;
  }
  if (shortcut && shortcut[0] != '\0') {
    item.shortcut = shortcut;
  }
  item.callback = callback;
  item.enabled = enabled;
  item.checked = checked;
  current_menu_->items.push_back(item);
  return *this;
}

MenuBuilder& MenuBuilder::Item(const char* label, Callback callback,
                               const char* shortcut, EnabledCheck enabled) {
  return Item(label, nullptr, callback, shortcut, enabled, nullptr);
}

MenuBuilder& MenuBuilder::Separator() {
  if (!current_menu_)
    return *this;

  // Avoid leading, consecutive, or submenu-opening separators.
  if (current_menu_->items.empty()) {
    return *this;
  }
  const auto last_type = current_menu_->items.back().type;
  if (last_type == MenuItem::Type::kSeparator ||
      last_type == MenuItem::Type::kSubMenuBegin) {
    return *this;
  }

  MenuItem item;
  item.type = MenuItem::Type::kSeparator;
  current_menu_->items.push_back(item);
  return *this;
}

MenuBuilder& MenuBuilder::DisabledItem(const char* label, const char* icon) {
  if (!current_menu_ || !label)
    return *this;

  MenuItem item;
  item.type = MenuItem::Type::kDisabled;
  item.label = label;
  if (icon) {
    item.icon = icon;
  }
  current_menu_->items.push_back(item);
  return *this;
}

MenuBuilder& MenuBuilder::CustomMenu(const char* label,
                                     Callback draw_callback) {
  if (!label) {
    return *this;
  }
  Menu menu;
  menu.label = label;
  menu.custom_draw = draw_callback;
  menu.is_custom = true;
  menus_.push_back(menu);
  current_menu_ = nullptr;  // Custom menus don't use the builder pattern
  return *this;
}

MenuBuilder& MenuBuilder::CustomItems(Callback draw_callback) {
  if (!current_menu_)
    return *this;

  MenuItem item;
  item.type = MenuItem::Type::kCustom;
  item.callback = draw_callback;
  current_menu_->items.push_back(item);
  return *this;
}

void MenuBuilder::DrawMenuTree(const Menu& menu) {
  std::string menu_label = tr(menu.label.c_str());

  const bool open = ImGui::BeginMenu(menu_label.c_str());
  gui::WidgetIdRegistry::Instance().RegisterWidget(
      std::string("MainMenu/menu:") + menu.label, "menu", ImGui::GetItemID());
  if (!open)
    return;
  if (menu.is_custom) {
    if (menu.custom_draw)
      menu.custom_draw();
  } else if (menu.items.empty()) {
    ImGui::TextDisabled("%s", tr("(empty)"));
  } else {
    submenu_stack_.clear();
    skip_depth_ = 0;
    for (const auto& item : menu.items)
      DrawMenuItem(item);
  }
  ImGui::EndMenu();
}

void MenuBuilder::Draw() {
  if (menus_.empty()) {
    return;
  }

  const ImGuiViewport* viewport = ImGui::GetMainViewport();
  const ImVec2 viewport_size =
      viewport ? viewport->WorkSize : ImVec2(1280.0f, 720.0f);
  const float font_size =
      ImGui::GetCurrentContext() && ImGui::GetFontSize() > 0.0f
          ? ImGui::GetFontSize()
          : 13.0f;
  const gui::ViewportLayoutState viewport_state =
      gui::ResolveActiveViewportLayoutState(viewport_size, font_size);

  const ImGuiStyle& style = ImGui::GetStyle();
  const float frame_pad_x = style.FramePadding.x;
  const float item_spacing_x = style.ItemSpacing.x;
  std::vector<float> item_widths;
  item_widths.reserve(menus_.size());
  for (const auto& menu : menus_) {
    const char* translated = tr(menu.label.c_str());
    item_widths.push_back(ImGui::CalcTextSize(translated).x +
                          frame_pad_x * 2.0f + item_spacing_x);
  }

  const float bar_width = std::max(0.0f, ImGui::GetWindowWidth());
  const float right_reserve = right_extras_reserve_px_ > 0.0f
                                  ? right_extras_reserve_px_
                                  : std::max(108.0f, 8.5f * font_size);
  const float overflow_btn_width = ImGui::CalcTextSize(ICON_MD_MORE_HORIZ).x +
                                   frame_pad_x * 2.0f + item_spacing_x;
  const MenuBarLayoutPlan plan = ChromeLayoutSolver::ResolveMenuBarLayout(
      bar_width, right_reserve, overflow_btn_width, item_widths,
      viewport_state);

  if (plan.collapse_all_to_hamburger) {
    const std::string compact_label =
        absl::StrFormat("%s %s###MainMenuHamburger", ICON_MD_MENU, tr("Menu"));
    const bool open = ImGui::BeginMenu(compact_label.c_str());
    gui::WidgetIdRegistry::Instance().RegisterWidget(
        "MainMenu/menu:CompactMenu", "menu", ImGui::GetItemID());
    if (open) {
      for (const auto& menu : menus_) {
        DrawMenuTree(menu);
      }
      ImGui::EndMenu();
    }
    return;
  }

  const size_t inline_count = std::min(plan.visible_menu_count, menus_.size());
  for (size_t i = 0; i < inline_count; ++i) {
    DrawMenuTree(menus_[i]);
  }

  if (plan.has_overflow_menu && inline_count < menus_.size()) {
    const bool open = ImGui::BeginMenu(
        absl::StrFormat("%s###MainMenuOverflow", ICON_MD_MORE_HORIZ).c_str());
    gui::WidgetIdRegistry::Instance().RegisterWidget(
        "MainMenu/menu:OverflowMenu", "menu", ImGui::GetItemID());
    if (open) {
      for (size_t i = inline_count; i < menus_.size(); ++i) {
        DrawMenuTree(menus_[i]);
      }
      ImGui::EndMenu();
    }
  }
}

void MenuBuilder::DrawMenuItem(const MenuItem& item) {
  switch (item.type) {
    case MenuItem::Type::kSeparator:
      if (skip_depth_ == 0) {
        ImGui::Separator();
      }
      break;

    case MenuItem::Type::kCustom:
      if (skip_depth_ == 0 && item.callback) {
        item.callback();
      }
      break;

    case MenuItem::Type::kDisabled: {
      if (skip_depth_ == 0) {
        std::string label =
            item.icon.empty()
                ? std::string(tr(item.label.c_str()))
                : absl::StrCat(item.icon, " ", tr(item.label.c_str()));
        gui::DisabledScope disabled;
        ImGui::MenuItem(label.c_str(), nullptr, false, false);
      }
      break;
    }

    case MenuItem::Type::kSubMenuBegin: {
      // If we're already skipping, increment skip depth and continue
      if (skip_depth_ > 0) {
        skip_depth_++;
        submenu_stack_.push_back(false);
        break;
      }

      std::string label =
          item.icon.empty()
              ? std::string(tr(item.label.c_str()))
              : absl::StrCat(item.icon, " ", tr(item.label.c_str()));

      bool enabled = !item.enabled || item.enabled();
      bool opened = false;

      if (!enabled) {
        // Disabled submenu - show as disabled item but don't open
        {
          gui::DisabledScope disabled;
          ImGui::MenuItem(label.c_str(), nullptr, false, false);
        }
        submenu_stack_.push_back(false);
        skip_depth_++;  // Skip contents of disabled submenu
      } else {
        // BeginMenu returns true if submenu is currently open/visible
        opened = ImGui::BeginMenu(label.c_str());
        submenu_stack_.push_back(opened);
        if (!opened) {
          skip_depth_++;  // Skip contents of closed submenu
        }
      }
      break;
    }

    case MenuItem::Type::kSubMenuEnd:
      // Decrement skip depth if we were skipping
      if (skip_depth_ > 0) {
        skip_depth_--;
      }

      // Pop the stack and call EndMenu only if submenu was opened
      if (!submenu_stack_.empty()) {
        bool was_opened = submenu_stack_.back();
        submenu_stack_.pop_back();
        if (was_opened && skip_depth_ == 0) {
          ImGui::EndMenu();
        }
      }
      break;

    case MenuItem::Type::kItem: {
      if (skip_depth_ > 0) {
        break;  // Skip items in closed submenus
      }

      std::string label =
          item.icon.empty()
              ? std::string(tr(item.label.c_str()))
              : absl::StrCat(item.icon, " ", tr(item.label.c_str()));

      bool enabled = !item.enabled || item.enabled();
      bool checked = item.checked && item.checked();

      const char* shortcut_str =
          item.shortcut.empty() ? nullptr : item.shortcut.c_str();

      const bool activated =
          ImGui::MenuItem(label.c_str(), shortcut_str, checked, enabled);
      if (item.label == "Save" || item.label == "Save ROM" ||
          item.label == "Save Project" || item.label == "Quit" ||
          item.label == "Project Management...") {
        gui::AutoRegisterLastItem("menuitem", item.label,
                                  "Stable file-menu harness action");
      }
      if (activated) {
        if (item.callback) {
          item.callback();
        }
      }
      break;
    }
  }
}

void MenuBuilder::Clear() {
  menus_.clear();
  current_menu_ = nullptr;
}

}  // namespace editor
}  // namespace yaze
