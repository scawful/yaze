#include "app/editor/menu/ui_component_browser.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string_view>
#include "app/gui/core/ui_helpers.h"

#include "absl/functional/function_ref.h"
#include "absl/strings/match.h"
#include "app/gui/core/icons.h"
#include "app/gui/core/input.h"
#include "app/gui/widgets/themed_widgets.h"
#include "imgui/imgui.h"
#include "imgui/misc/cpp/imgui_stdlib.h"
#include "util/i18n/tr.h"

namespace yaze::editor {
namespace {
void SizeBrowser() {
  const float em = ImGui::GetFontSize();
  const auto available = ImGui::GetMainViewport()->WorkSize;
  ImGui::SetNextWindowSize(ImVec2(std::min(60 * em, available.x * .9f),
                                  std::min(45 * em, available.y * .85f)),
                           ImGuiCond_Appearing);
}
}  // namespace

void UiComponentBrowser::DrawWindow(bool* open) {
  SizeBrowser();
  if (ImGui::Begin("UI Components##UiAreaAnnotatorComponents", open,
                   ImGuiWindowFlags_NoSavedSettings)) {
    DrawExamples(nullptr);
  }
  ImGui::End();
}

void UiComponentBrowser::DrawPicker(std::string* key) {
  SizeBrowser();
  bool open = true;
  if (ImGui::BeginPopupModal("Components##UiAreaAnnotatorPicker", &open,
                             ImGuiWindowFlags_NoSavedSettings)) {
    const bool nested = ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId);
    DrawExamples(key);
    if (!nested && ImGui::IsKeyPressed(ImGuiKey_Escape, false))
      ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
  }
}

void UiComponentBrowser::DrawExamples(std::string* selection) {
  const float em = ImGui::GetFontSize();
  const auto& style = ImGui::GetStyle();
  const float spacing = style.ItemSpacing.x;
  const float available = ImGui::GetContentRegionAvail().x;
  const char* hint =
      selection ? tr("Click a key to use it") : tr("Click a key to copy it");
  const float hint_width = ImGui::CalcTextSize(hint).x;
  const bool inline_hint = available > hint_width + 14 * em;
  ImGui::SetNextItemWidth(inline_hint ? available - hint_width - spacing
                                      : -FLT_MIN);
  if (ImGui::IsWindowAppearing())
    ImGui::SetKeyboardFocusHere();
  const bool filtered = ImGui::InputTextWithHint(
      "##filter", tr("Search controls or keys"), &filter_);
  if (inline_hint)
    ImGui::SameLine();
  ImGui::TextDisabled("%s", hint);

  const char* groups[] = {"Inputs", "Buttons",      "Choices",
                          "Tables", "Tabs & menus", "Layout",
                          "Colors", "Feedback",     "Overview"};
  bool reset = filtered;
  for (int slot = 0; slot < IM_ARRAYSIZE(groups); ++slot) {
    const int i = (slot + Overview) % IM_ARRAYSIZE(groups);
    if (slot && ImGui::GetContentRegionAvail().x > 0 &&
        ImGui::GetItemRectMax().x + spacing + ImGui::CalcTextSize(groups[i]).x +
                2 * style.FramePadding.x <=
            ImGui::GetCursorScreenPos().x + available)
      ImGui::SameLine();
    if (gui::ToggleButton(groups[i], category_ == i && filter_.empty())) {
      SelectGroup(static_cast<Group>(i));
      reset = true;
    }
  }
  ImGui::Spacing();
  if (reset)
    ImGui::SetNextWindowScroll(ImVec2(0, 0));
  if (ImGui::BeginChild("##examples")) {
    const float gap = em * .5f;
    const float pad = em * .5f;
    const float header = ImGui::GetFrameHeight() + em * .45f;
    const auto origin = ImGui::GetCursorScreenPos();
    const float space = ImGui::GetContentRegionAvail().x;
    int count = 0, column = 0;
    float y = origin.y, last_height = 0;
    Group section = Inputs;
    auto example = [&](Group group, const char* key, const char* name,
                       absl::FunctionRef<void(float)> draw) {
      constexpr std::string_view highlights[] = {
          "yaze.input_hex_byte",       "yaze.input_hex_word",
          "yaze.input_hex_byte_plain", "imgui.combo",
          "imgui.radio_button",        "imgui.checkbox",
          "imgui.table_resize",        "yaze.property_table",
          "imgui.tabs_reorder",        "imgui.tabs_scroll"};
      const bool overview = category_ == Overview && filter_.empty();
      if (filter_.empty()
              ? (overview
                     ? std::find(std::begin(highlights), std::end(highlights),
                                 key) == std::end(highlights)
                     : category_ != group)
              : !absl::StrContainsIgnoreCase(key, filter_) &&
                    !absl::StrContainsIgnoreCase(name, filter_) &&
                    !absl::StrContainsIgnoreCase(groups[group], filter_))
        return;
      const bool large = group == Tables || group == Tabs || group == Layout ||
                         group == Colors;
      const std::string_view id(key);
      const float body =
          group == Colors
              ? (id == "imgui.color_edit" || id == "imgui.color_hex" ? 2.45f
                                                                     : 11.5f)
          : large ? (overview ? 7.7f : 8.5f)
                  : 2.45f;
      const float height = header + body * em + 2 * pad;
      const float minimum =
          large ? 21 * em
                : std::max(14.5f * em,
                           ImGui::CalcTextSize("yaze.input_hex_byte_plain").x +
                               2 * pad);
      const int columns =
          std::clamp(int((space + gap) / (minimum + gap)), 1, large ? 2 : 3);
      const float cell = std::floor((space - (columns - 1) * gap) / columns);
      if (section != group || column >= columns) {
        if (count)
          y += last_height + gap;
        section = group;
        column = 0;
      }
      last_height = column ? std::max(last_height, height) : height;
      ++count;
      const ImVec2 pos(origin.x + column++ * (cell + gap), y);
      ImGui::PushID(key);
      ImGui::SetCursorScreenPos(pos);
      const bool picked = selection ? *selection == key : copied_ == key;
      const bool activated = ImGui::InvisibleButton("##key", {cell, header},
                                                    ImGuiButtonFlags_EnableNav);
      const bool hover = ImGui::IsItemHovered() || ImGui::IsItemFocused();
      auto* ink = ImGui::GetWindowDrawList();
      const float radius = em * .48f;
      ink->AddRectFilled(pos, {pos.x + cell, pos.y + height},
                         ImGui::GetColorU32(ImGuiCol_WindowBg), radius);
      const auto tint =
          key[0] == 'y' ? ImGuiCol_CheckMark : ImGuiCol_TextDisabled;
      ink->AddRectFilled(pos, {pos.x + cell, pos.y + header},
                         ImGui::GetColorU32(tint, hover ? .35f : .14f), radius,
                         ImDrawFlags_RoundTop);
      ink->AddRect(
          pos, {pos.x + cell, pos.y + height},
          ImGui::GetColorU32(picked ? ImGuiCol_CheckMark : ImGuiCol_Border),
          radius);
      const float top = pos.y + (header - em) * .5f;
      ink->PushClipRect(pos, {pos.x + cell - pad, pos.y + header}, true);
      ink->AddText({pos.x + pad, top}, ImGui::GetColorU32(ImGuiCol_Text), key);
      if (picked && ImGui::CalcTextSize(key).x + 2 * pad + em < cell)
        ink->AddText({pos.x + cell - pad - em, top},
                     ImGui::GetColorU32(ImGuiCol_CheckMark), ICON_MD_CHECK);
      ink->PopClipRect();
      if (ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip))
        ImGui::SetTooltip("%s\n%s", key, name);
      if (activated) {
        if (selection) {
          *selection = key;
          ImGui::CloseCurrentPopup();
        } else {
          ImGui::SetClipboardText(key);
          copied_ = key;
        }
      }
      const float width = std::max(1.f, cell - 2 * pad);
      ImGui::SetCursorScreenPos({pos.x + pad, pos.y + header + pad});
      if (ImGui::BeginChild("##sample", {width, height - header - 2 * pad}, 0,
                            ImGuiWindowFlags_NoSavedSettings)) {
        if (body < 3)
          ImGui::SetCursorPosY(
              std::max(0.f, (2.45f * em - ImGui::GetFrameHeight()) * .5f));
        const float inner = ImGui::GetContentRegionAvail().x;
        ImGui::PushItemWidth(inner);
        draw(inner);
        ImGui::PopItemWidth();
      }
      ImGui::EndChild();
      ImGui::PopID();
    };
    example(Inputs, "yaze.input_hex_byte", "InputHexByte · 2 digits",
            [&](float w) {
              gui::InputHexByte(
                  "##value", &byte_,
                  std::max(1.f, w - 2 * ImGui::GetFrameHeightWithSpacing()));
            });
    example(Inputs, "yaze.input_hex_word", "InputHexWord · 4 digits",
            [&](float w) {
              gui::InputHexWord(
                  "##value", &word_,
                  std::max(1.f, w - 2 * ImGui::GetFrameHeightWithSpacing()));
            });
    example(Inputs, "yaze.input_hex_byte_plain",
            "InputHexByte · no step buttons",
            [&](float w) { gui::InputHexByte("##value", &byte_, w, true); });
    example(Inputs, "imgui.input_int", "InputInt",
            [&](float) { ImGui::InputInt("##value", &number_); });
    example(Inputs, "imgui.drag_int", "DragInt",
            [&](float) { ImGui::DragInt("##value", &number_, 1, 0, 255); });
    example(Inputs, "imgui.slider_int", "SliderInt",
            [&](float) { ImGui::SliderInt("##value", &number_, 0, 255); });
    example(Inputs, "imgui.input_text", "InputText",
            [&](float) { ImGui::InputText("##value", &text_); });
    example(
        Inputs, "imgui.input_multiline", "InputTextMultiline", [&](float w) {
          ImGui::SetCursorPosY(ImGui::GetCursorPosY() +
                               (ImGui::GetFrameHeight() - 2.45f * em) * .5f);
          ImGui::InputTextMultiline("##value", &text_, ImVec2(w, 2.45f * em));
        });
    example(Inputs, "imgui.input_hint", "InputTextWithHint search", [&](float) {
      ImGui::InputTextWithHint("##text", "Find a room", &search_sample_);
    });
    example(Inputs, "yaze.slider_int_wheel", "SliderIntWheel",
            [&](float) { gui::SliderIntWheel("##value", &number_, 0, 255); });
    example(Inputs, "yaze.slider_float_wheel", "SliderFloatWheel",
            [&](float) { gui::SliderFloatWheel("##value", &amount_, 0, 1); });
    example(Inputs, "yaze.input_deferred", "InputScalarDeferred apply on blur",
            [&](float) {
              gui::InputScalarDeferred("##value", ImGuiDataType_S32, &number_);
            });
    example(Inputs, "imgui.input_int2", "InputInt2 coordinates",
            [&](float) { ImGui::InputInt2("##xy", point_); });
    example(Inputs, "imgui.drag_range", "DragFloatRange2", [&](float) {
      ImGui::DragFloatRange2("##bounds", bounds_, bounds_ + 1, 1, 0, 100,
                             "%.0f");
    });
    example(Inputs, "imgui.input_float", "InputFloat",
            [&](float) { ImGui::InputFloat("##value", &amount_, .1f); });
    example(Inputs, "yaze.input_hex_word_plain", "InputHexWord no step",
            [&](float w) { gui::InputHexWord("##value", &word_, w, true); });
    example(Inputs, "yaze.input_hex_byte_ex", "InputHexByteEx",
            [&](float w) { gui::InputHexByteEx("##value", &byte_, w * .55f); });
    example(Inputs, "yaze.input_hex_word_ex", "InputHexWordEx",
            [&](float w) { gui::InputHexWordEx("##value", &word_, w * .55f); });
    example(Buttons, "yaze.icon_button", "ThemedIconButton", [&](float) {
      if (gui::ThemedIconButton(ICON_MD_VISIBILITY, "Toggle preview",
                                ImVec2(0, 0), checked_))
        checked_ = !checked_;
    });
    example(Buttons, "yaze.primary_button", "PrimaryButton", [&](float) {
      if (gui::PrimaryButton("Apply"))
        ++clicks_;
    });
    example(Buttons, "yaze.themed_button", "ThemedButton", [&](float) {
      if (gui::ThemedButton("Preview"))
        ++clicks_;
    });
    example(Buttons, "imgui.button", "Button", [&](float) {
      if (ImGui::Button("Reset count"))
        clicks_ = 0;
    });
    example(Buttons, "yaze.success_button", "SuccessButton", [&](float) {
      if (gui::SuccessButton("Confirm"))
        ++clicks_;
    });
    example(Buttons, "yaze.danger_button", "DangerButton", [&](float) {
      if (gui::DangerButton("Clear count"))
        clicks_ = 0;
    });
    example(Buttons, "yaze.toolbar_icon", "ToolbarIconButton", [&](float) {
      if (gui::ToolbarIconButton(ICON_MD_GRID_ON, "Show grid", checked_))
        checked_ = !checked_;
    });
    example(Buttons, "yaze.inline_icon", "InlineIconButton", [&](float) {
      if (gui::InlineIconButton(ICON_MD_UNDO, "Undo sample"))
        clicks_ = 0;
    });
    example(Buttons, "yaze.transparent_icon", "TransparentIconButton",
            [&](float) {
              if (gui::TransparentIconButton(ICON_MD_SETTINGS, {2 * em, 2 * em},
                                             "Settings", checked_))
                checked_ = !checked_;
            });
    example(Buttons, "imgui.small_button", "SmallButton", [&](float) {
      if (ImGui::SmallButton("Sample"))
        ++clicks_;
    });
    example(Buttons, "imgui.arrow_button", "ArrowButton", [&](float) {
      if (ImGui::ArrowButton("prev", ImGuiDir_Left))
        --clicks_;
      ImGui::SameLine();
      ImGui::Text("%d", clicks_);
      ImGui::SameLine();
      if (ImGui::ArrowButton("next", ImGuiDir_Right))
        ++clicks_;
    });
    example(Buttons, "yaze.toggle_button", "ToggleButton", [&](float) {
      if (gui::ToggleButton("Snap", checked_))
        checked_ = !checked_;
    });
    example(Choices, "imgui.combo", "Combo · dropdown", [&](float) {
      const char* choices[] = {"Floor", "Walls", "Objects"};
      ImGui::Combo("##value", &choice_, choices, IM_ARRAYSIZE(choices));
    });
    example(Choices, "imgui.radio_button", "RadioButton", [&](float) {
      ImGui::RadioButton("Floor", &choice_, 0);
      ImGui::SameLine();
      ImGui::RadioButton("Walls", &choice_, 1);
    });
    example(Choices, "imgui.checkbox", "Checkbox",
            [&](float) { ImGui::Checkbox("Show grid", &checked_); });
    example(Choices, "imgui.selectable", "Selectable", [&](float w) {
      ImGui::Selectable("Layer 1", &checked_, 0, {w, 0});
    });
    example(Choices, "yaze.toggle_icon", "ToggleIconButton", [&](float) {
      gui::ToggleIconButton(ICON_MD_VISIBILITY, ICON_MD_VISIBILITY_OFF,
                            &checked_, "Show objects");
    });
    example(Choices, "imgui.combo_search", "BeginCombo with filter",
            [&](float) {
              const char* items[] = {"Floor", "Walls", "Objects"};
              if (ImGui::BeginCombo("##layer", items[choice_])) {
                ImGui::InputTextWithHint("##search", "Filter", &search_sample_);
                for (int i = 0; i < 3; ++i)
                  if (absl::StrContainsIgnoreCase(items[i], search_sample_) &&
                      ImGui::Selectable(items[i], choice_ == i))
                    choice_ = i;
                ImGui::EndCombo();
              }
            });
    example(Choices, "imgui.checkbox_flags", "CheckboxFlags bit mask",
            [&](float) {
              ImGui::CheckboxFlags("BG1", &point_[0], 1);
              ImGui::SameLine();
              ImGui::CheckboxFlags("BG2", &point_[0], 2);
            });
    example(Choices, "imgui.segmented", "Linked mode buttons", [&](float) {
      int i = 0;
      for (auto label : {"Draw", "Fill", "Pick"}) {
        if (i)
          ImGui::SameLine(0, 2);
        if (gui::ToggleButton(label, choice_ == i))
          choice_ = i;
        ++i;
      }
    });
    example(Choices, "imgui.popup_picker", "OpenPopup grid", [&](float) {
      if (ImGui::Button("Pick tile"))
        ImGui::OpenPopup("tiles");
      ImGui::SameLine();
      ImGui::Text("$%02X", byte_);
      if (ImGui::BeginPopup("tiles")) {
        for (int i = 0; i < 16; i++) {
          if (i % 4)
            ImGui::SameLine();
          char id[4];
          std::snprintf(id, sizeof(id), "%02X", i);
          if (ImGui::Button(id)) {
            byte_ = i;
            ImGui::CloseCurrentPopup();
          }
        }
        ImGui::EndPopup();
      }
    });
    const char* rooms[] = {"Castle", "Zora", "Mines"};
    const int ids[] = {0x64, 0x38, 0x88};
    auto table = [&](ImGuiTableFlags flags) {
      const bool scroll = flags & ImGuiTableFlags_ScrollY;
      if (!ImGui::BeginTable("rooms", 3,
                             flags | ImGuiTableFlags_NoSavedSettings |
                                 ImGuiTableFlags_BordersInnerV |
                                 ImGuiTableFlags_RowBg |
                                 ImGuiTableFlags_SizingStretchProp,
                             {0, scroll ? 7.8f * em : 0}))
        return;
      ImGui::TableSetupColumn("Room", 0, 2);
      ImGui::TableSetupColumn("ID", 0, 1);
      ImGui::TableSetupColumn("Layer", ImGuiTableColumnFlags_NoSort, 1);
      if (scroll)
        ImGui::TableSetupScrollFreeze(0, 1);
      ImGui::TableHeadersRow();
      if (flags & ImGuiTableFlags_Sortable) {
        auto* sort = ImGui::TableGetSortSpecs();
        if (sort && sort->SpecsDirty && sort->SpecsCount) {
          const auto spec = sort->Specs[0];
          std::sort(rows_, rows_ + 3, [&](int a, int b) {
            if (spec.SortDirection == ImGuiSortDirection_Descending)
              std::swap(a, b);
            return spec.ColumnIndex == 0 ? std::string_view(rooms[a]) < rooms[b]
                                         : ids[a] < ids[b];
          });
          sort->SpecsDirty = false;
        }
      }
      for (int i = 0; i < (scroll ? 24 : 3); ++i) {
        int index = (flags & ImGuiTableFlags_Sortable) ? rows_[i] : i % 3;
        ImGui::PushID(i);
        ImGui::TableNextColumn();
        if (ImGui::Selectable(rooms[index], selected_row_ == index + i / 3 * 3,
                              ImGuiSelectableFlags_SpanAllColumns))
          selected_row_ = index + i / 3 * 3;
        ImGui::TableNextColumn();
        ImGui::Text("$%02X", ids[index] + i / 3);
        ImGui::TableNextColumn();
        ImGui::Text("BG%d", 1 + index % 2);
        ImGui::PopID();
      }
      ImGui::EndTable();
    };
    example(Tables, "imgui.table_resize", "Drag column dividers",
            [&](float) { table(ImGuiTableFlags_Resizable); });
    example(Tables, "imgui.table_sort", "Click a header to sort",
            [&](float) { table(ImGuiTableFlags_Sortable); });
    example(Tables, "imgui.table_freeze", "Scroll with frozen headers",
            [&](float) { table(ImGuiTableFlags_ScrollY); });
    example(Tables, "imgui.table_reorder",
            "Drag headers or right-click to hide", [&](float) {
              table(ImGuiTableFlags_Reorderable | ImGuiTableFlags_Hideable);
            });
    example(Tables, "yaze.property_table", "BeginPropertyTable PropertyRowHex",
            [&](float) {
              if (gui::BeginPropertyTable("area", 2,
                                          ImGuiTableFlags_NoSavedSettings)) {
                gui::PropertyRow("World", "Light");
                gui::PropertyRowHex("GFX", byte_);
                gui::PropertyRowHex("Tile16", word_);
                gui::EndPropertyTable();
              }
            });
    example(Tables, "imgui.table_edit", "Editable table cells", [&](float) {
      if (ImGui::BeginTable(
              "fields", 2,
              ImGuiTableFlags_NoSavedSettings | ImGuiTableFlags_Borders)) {
        for (int i = 0; i < 2; i++) {
          ImGui::TableNextColumn();
          ImGui::TextUnformatted(i ? "Y" : "X");
          ImGui::TableNextColumn();
          ImGui::SetNextItemWidth(-FLT_MIN);
          ImGui::InputInt(i ? "##Y" : "##X", point_ + i);
        }
        ImGui::EndTable();
      }
    });
    auto tabs = [&](ImGuiTabBarFlags flags, bool close, bool themed) {
      if (themed ? gui::BeginThemedTabBar("rooms", flags)
                 : ImGui::BeginTabBar("rooms", flags)) {
        for (int i = 0; i < 3; ++i) {
          if (ImGui::BeginTabItem(rooms[i], close ? tabs_ + i : nullptr)) {
            ImGui::Text("Room $%02X", ids[i]);
            ImGui::EndTabItem();
          }
        }
        if (themed)
          gui::EndThemedTabBar();
        else
          ImGui::EndTabBar();
      }
      if (close && ImGui::SmallButton("Restore tabs"))
        std::fill_n(tabs_, 3, true);
    };
    example(Tabs, "imgui.tabs", "BeginTabBar",
            [&](float) { tabs(0, false, false); });
    example(Tabs, "yaze.themed_tabs", "BeginThemedTabBar",
            [&](float) { tabs(0, false, true); });
    example(Tabs, "imgui.tabs_reorder", "Drag to reorder, close or restore",
            [&](float) { tabs(ImGuiTabBarFlags_Reorderable, true, false); });
    example(Tabs, "imgui.tabs_scroll", "Tab list popup and overflow arrows",
            [&](float) {
              if (ImGui::BeginTabBar("overflow",
                                     ImGuiTabBarFlags_FittingPolicyScroll |
                                         ImGuiTabBarFlags_TabListPopupButton)) {
                for (auto tab : {"Tile16", "Scratch Space", "Graphics",
                                 "Map Properties", "Entrances", "Exits"}) {
                  if (ImGui::BeginTabItem(tab)) {
                    ImGui::TextUnformatted(tab);
                    ImGui::EndTabItem();
                  }
                }
                ImGui::EndTabBar();
              }
            });
    auto menu = [&]() {
      ImGui::MenuItem("Grid", nullptr, &checked_);
      if (ImGui::BeginMenu("Layer")) {
        if (ImGui::MenuItem("BG1", nullptr, choice_ == 0))
          choice_ = 0;
        if (ImGui::MenuItem("BG2", nullptr, choice_ == 1))
          choice_ = 1;
        ImGui::EndMenu();
      }
    };
    example(Tabs, "imgui.menu_bar", "Menu bar and submenu", [&](float) {
      if (ImGui::BeginChild("bar", {0, 0}, 0, ImGuiWindowFlags_MenuBar)) {
        if (ImGui::BeginMenuBar()) {
          if (ImGui::BeginMenu("View")) {
            menu();
            ImGui::EndMenu();
          }
          ImGui::EndMenuBar();
        }
        ImGui::Text("Grid %s", checked_ ? "on" : "off");
      }
      ImGui::EndChild();
    });
    example(Tabs, "imgui.context_menu", "Right click menu", [&](float) {
      ImGui::Button("Right-click here");
      if (ImGui::BeginPopupContextItem()) {
        menu();
        ImGui::EndPopup();
      }
    });
    example(Layout, "imgui.tree", "TreeNode hierarchy", [&](float) {
      ImGui::SetNextItemOpen(true, ImGuiCond_Once);
      if (ImGui::TreeNode("Rooms")) {
        for (auto room : rooms)
          ImGui::BulletText("%s", room);
        ImGui::TreePop();
      }
    });
    example(Layout, "imgui.collapsing_header", "CollapsingHeader", [&](float) {
      if (ImGui::CollapsingHeader("Layers", ImGuiTreeNodeFlags_DefaultOpen))
        ImGui::Checkbox("Foreground", &checked_);
    });
    example(Layout, "imgui.child_scroll", "Scrollable child with border",
            [&](float) {
              if (ImGui::BeginChild("scroll", {0, 0}, ImGuiChildFlags_Borders))
                for (int i = 0; i < 25; ++i)
                  ImGui::Text("Tile $%03X", i);
              ImGui::EndChild();
            });
    example(Layout, "imgui.list_box", "ListBox",
            [&](float) { ImGui::ListBox("##rooms", &choice_, rooms, 3, 3); });
    example(Layout, "imgui.split", "Drag the divider to resize panes",
            [&](float w) {
              if (ImGui::BeginChild(
                      "left", {w * .4f, 0},
                      ImGuiChildFlags_ResizeX | ImGuiChildFlags_Borders))
                ImGui::TextUnformatted("Tools");
              ImGui::EndChild();
              ImGui::SameLine();
              ImGui::TextUnformatted("Canvas");
            });
    example(Layout, "yaze.field", "BeginField label and input", [&](float) {
      gui::BeginField("Name", em * 4);
      ImGui::InputText("##name", &text_);
      gui::EndField();
    });
    example(Colors, "imgui.color_edit", "ColorEdit4 RGBA",
            [&](float) { ImGui::ColorEdit4("##rgba", color_); });
    example(Colors, "imgui.color_hex", "ColorEdit4 hex", [&](float) {
      ImGui::ColorEdit4("##hex", color_, ImGuiColorEditFlags_DisplayHex);
    });
    example(Colors, "imgui.color_wheel", "ColorPicker4 hue wheel",
            [&](float w) {
              ImGui::SetNextItemWidth(std::min(w, 12 * em));
              ImGui::ColorPicker4("##wheel", color_,
                                  ImGuiColorEditFlags_PickerHueWheel |
                                      ImGuiColorEditFlags_NoSidePreview |
                                      ImGuiColorEditFlags_NoInputs);
            });
    example(Colors, "imgui.color_bar", "ColorPicker4 hue and alpha bar",
            [&](float w) {
              ImGui::SetNextItemWidth(std::min(w, 13 * em));
              ImGui::ColorPicker4("##bar", color_,
                                  ImGuiColorEditFlags_AlphaBar |
                                      ImGuiColorEditFlags_NoSidePreview |
                                      ImGuiColorEditFlags_NoInputs |
                                      ImGuiColorEditFlags_PickerHueBar);
            });
    example(Colors, "imgui.swatches", "ColorButton grid", [&](float w) {
      const float side = std::min(2.2f * em, (w - 7 * spacing) / 8);
      for (int i = 0; i < 32; ++i) {
        if (i % 8)
          ImGui::SameLine();
        ImGui::PushID(i);
        ImColor swatch = ImColor::HSV((i % 8) / 8.f, .65f, 1.f - .2f * (i / 8));
        if (ImGui::ColorButton("##slot", swatch, 0, {side, side}))
          std::copy_n(&swatch.Value.x, 3, color_);
        ImGui::PopID();
      }
    });
    example(Colors, "imgui.color_hsv", "ColorEdit3 HSV", [&](float) {
      ImGui::ColorEdit3("##hsv", color_, ImGuiColorEditFlags_DisplayHSV);
    });
    example(Feedback, "yaze.status_badge", "StatusBadge", [&](float) {
      gui::StatusBadge("Saved", gui::ButtonType::Success);
    });
    example(Feedback, "yaze.status_indicator", "StatusIndicator",
            [&](float) { gui::StatusIndicator("Grid", checked_); });
    example(Feedback, "yaze.lock_indicator", "LockIndicator",
            [&](float) { gui::LockIndicator(checked_, "Map"); });
    example(Feedback, "yaze.help_marker", "HelpMarker tooltip", [&](float) {
      gui::HelpMarker("Select a tile to start painting.");
    });
    example(Feedback, "imgui.progress", "ProgressBar",
            [&](float w) { ImGui::ProgressBar(amount_, {w, 0}); });
    example(Feedback, "imgui.tooltip", "Hover help", [&](float) {
      ImGui::TextUnformatted("Hover here");
      ImGui::SetItemTooltip("Room $64");
    });
    example(Feedback, "imgui.plot_lines", "PlotLines", [&](float w) {
      const float data[] = {2, 4, 3, 6, 9, 5};
      ImGui::PlotLines("##plot", data, 6, 0, nullptr, 0, 10, {w, 1.8f * em});
    });
    example(Feedback, "imgui.histogram", "PlotHistogram", [&](float w) {
      const float data[] = {2, 4, 3, 6, 9, 5};
      ImGui::PlotHistogram("##hist", data, 6, 0, nullptr, 0, 10,
                           {w, 1.8f * em});
    });
    example(Feedback, "imgui.disabled", "Disabled action", [&](float) {
      ImGui::BeginDisabled();
      ImGui::Button("Unavailable");
      ImGui::EndDisabled();
    });
    if (!count)
      ImGui::TextWrapped("No matches. Try hex, table or tab.");
    else {
      ImGui::SetCursorScreenPos({origin.x, y + last_height});
      ImGui::Dummy({0, 0});
    }
  }
  ImGui::EndChild();
}
}  // namespace yaze::editor
