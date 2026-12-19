#define IMGUI_DEFINE_MATH_OPERATORS
#include "palette_group_panel.h"
#include "util/i18n/tr.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "app/editor/palette/palette_utility.h"
#include "app/editor/shell/feedback/toast_manager.h"
#include "app/editor/system/session/hack_manifest_save_validation.h"
#include "app/gfx/types/snes_palette.h"
#include "app/gfx/util/palette_manager.h"
#include "app/gui/automation/widget_auto_register.h"
#include "app/gui/core/color.h"
#include "app/gui/core/icons.h"
#include "app/gui/core/layout_helpers.h"
#include "app/gui/core/search.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/theme_manager.h"
#include "app/gui/core/ui_helpers.h"
#include "app/gui/widgets/themed_widgets.h"
#include "core/palette_catalog.h"
#include "imgui/imgui.h"
#include "imgui/imgui_internal.h"
#include "util/json.h"
#include "zelda3/palette_constants.h"

namespace yaze {
namespace editor {

using namespace yaze::gui;
using gui::DangerButton;
using gui::PrimaryButton;
using gui::SectionHeader;
using gui::ThemedButton;
using gui::ThemedIconButton;

namespace {

absl::StatusOr<uint16_t> ParseSnesHexToken(std::string token) {
  token = std::string(absl::StripAsciiWhitespace(token));
  if (token.empty()) {
    return absl::InvalidArgumentError("Empty color token");
  }

  if (token[0] == '#') {
    token.erase(0, 1);
    if (token.size() != 6) {
      return absl::InvalidArgumentError(
          absl::StrCat("Expected 6-digit #RRGGBB hex color, got: #", token));
    }
    for (char ch : token) {
      if (!std::isxdigit(static_cast<unsigned char>(ch))) {
        return absl::InvalidArgumentError(
            absl::StrCat("Invalid hex digit in #RRGGBB color: #", token));
      }
    }
    uint32_t rgb = 0;
    try {
      rgb = static_cast<uint32_t>(std::stoul(token, nullptr, 16));
    } catch (const std::exception&) {
      return absl::InvalidArgumentError(
          absl::StrCat("Failed to parse #RRGGBB color: #", token));
    }
    const uint16_t r5 = static_cast<uint16_t>(((rgb >> 16) & 0xFF) >> 3);
    const uint16_t g5 = static_cast<uint16_t>(((rgb >> 8) & 0xFF) >> 3);
    const uint16_t b5 = static_cast<uint16_t>((rgb & 0xFF) >> 3);
    return static_cast<uint16_t>((b5 << 10) | (g5 << 5) | r5);
  }

  if (token[0] == '$') {
    token.erase(0, 1);
  } else if (token.size() > 2 &&
             (token.rfind("0x", 0) == 0 || token.rfind("0X", 0) == 0)) {
    token.erase(0, 2);
  }

  if (token.empty()) {
    return absl::InvalidArgumentError("Color token is missing hex digits");
  }

  for (char ch : token) {
    if (!std::isxdigit(static_cast<unsigned char>(ch))) {
      return absl::InvalidArgumentError(
          absl::StrCat("Invalid hex digit in color token: ", token));
    }
  }

  if (token.size() > 4) {
    return absl::InvalidArgumentError(
        absl::StrCat("Color token is too long for SNES color: ", token));
  }

  uint32_t value = 0;
  try {
    value = static_cast<uint32_t>(std::stoul(token, nullptr, 16));
  } catch (const std::exception&) {
    return absl::InvalidArgumentError(
        absl::StrCat("Failed to parse color token: ", token));
  }

  if (value > 0x7FFF) {
    return absl::InvalidArgumentError(
        absl::StrCat("SNES color out of range (0x0000-0x7FFF): ", token));
  }

  return static_cast<uint16_t>(value);
}

absl::StatusOr<std::vector<uint16_t>> ParseClipboardColors(
    const std::string& clipboard) {
  std::vector<uint16_t> colors;
  for (const auto& raw_token : absl::StrSplit(
           clipboard, absl::ByAnyChar(", \n\r\t"), absl::SkipEmpty())) {
    const std::string token =
        std::string(absl::StripAsciiWhitespace(raw_token));
    if (token.empty()) {
      continue;
    }
    auto color_or = ParseSnesHexToken(token);
    if (!color_or.ok()) {
      return color_or.status();
    }
    colors.push_back(*color_or);
  }

  if (colors.empty()) {
    return absl::InvalidArgumentError("No colors found in clipboard data");
  }

  return colors;
}

#if defined(YAZE_WITH_JSON)
absl::StatusOr<uint16_t> ParseSnesColorJson(const yaze::Json& value) {
  if (value.is_string()) {
    return ParseSnesHexToken(value.get<std::string>());
  }
  if (value.is_number_integer()) {
    int parsed = value.get<int>();
    if (parsed < 0 || parsed > 0x7FFF) {
      return absl::InvalidArgumentError(
          absl::StrFormat("SNES color out of range: %d", parsed));
    }
    return static_cast<uint16_t>(parsed);
  }
  if (value.is_number_unsigned()) {
    uint32_t parsed = value.get<uint32_t>();
    if (parsed > 0x7FFF) {
      return absl::InvalidArgumentError(
          absl::StrFormat("SNES color out of range: %u", parsed));
    }
    return static_cast<uint16_t>(parsed);
  }
  return absl::InvalidArgumentError(
      "Invalid color value type (expected string or number)");
}
#endif

std::string ToLowerAscii(std::string_view text) {
  std::string out(text);
  std::transform(out.begin(), out.end(), out.begin(), [](unsigned char c) {
    return static_cast<char>(std::tolower(c));
  });
  return out;
}

bool ContainsInsensitive(std::string_view haystack, std::string_view needle) {
  if (needle.empty()) {
    return true;
  }
  return ToLowerAscii(haystack).find(ToLowerAscii(needle)) != std::string::npos;
}

bool MatchesIndexTokens(int index, std::string_view query) {
  if (query.empty()) {
    return true;
  }
  const std::string hex_tokens =
      absl::StrFormat("%d %02x $%02x 0x%02x", index, index, index, index);
  return ContainsInsensitive(hex_tokens, query);
}

void CopyBufferText(char* dst, size_t dst_size, std::string_view text) {
  if (!dst || dst_size == 0) {
    return;
  }
  const size_t n = std::min(dst_size - 1, text.size());
  if (n > 0) {
    std::memcpy(dst, text.data(), n);
  }
  dst[n] = '\0';
}

}  // namespace

PaletteGroupPanel::PaletteGroupPanel(const std::string& group_name,
                                     const std::string& display_name, Rom* rom,
                                     zelda3::GameData* game_data)
    : group_name_(group_name),
      display_name_(display_name),
      rom_(rom),
      game_data_(game_data) {
  // Note: We can't call GetPaletteGroup() here because it's a pure virtual
  // function and the derived class isn't fully constructed yet. Original
  // palettes will be loaded on first Draw() call instead.
}

void PaletteGroupPanel::Draw(bool* /*p_open*/) {
  DrawContent(false);
}

void PaletteGroupPanel::DrawEmbedded() {
  DrawContent(true);
}

void PaletteGroupPanel::SetSelectedPaletteIndex(int index) {
  const auto* group = GetPaletteGroup();
  selected_palette_ =
      group && group->size() > 0
          ? std::clamp(index, 0, static_cast<int>(group->size()) - 1)
          : 0;
  selected_color_ = -1;
  focused_row_ = -1;
  CancelInlineRenames();
}

std::string PaletteGroupPanel::ResolvePaletteLabel(int palette_index) const {
  if (label_bridge_.get_palette_label) {
    return label_bridge_.get_palette_label(group_name_, palette_index);
  }
  return core::PaletteCatalog::DefaultPaletteName(group_name_, palette_index);
}

std::string PaletteGroupPanel::ResolveSubpaletteLabel(int palette_index,
                                                      int row) const {
  if (label_bridge_.get_subpalette_label) {
    return label_bridge_.get_subpalette_label(group_name_, palette_index, row);
  }
  return core::PaletteCatalog::DefaultSubpaletteName(group_name_, palette_index,
                                                     row);
}

bool PaletteGroupPanel::HasCustomPaletteLabel(int palette_index) const {
  return label_bridge_.has_custom_palette_label &&
         label_bridge_.has_custom_palette_label(group_name_, palette_index);
}

bool PaletteGroupPanel::HasCustomSubpaletteLabel(int palette_index,
                                                 int row) const {
  return label_bridge_.has_custom_subpalette_label &&
         label_bridge_.has_custom_subpalette_label(group_name_, palette_index,
                                                   row);
}

int PaletteGroupPanel::GetRowCountForPalette(int palette_index) const {
  const auto* group = GetPaletteGroup();
  if (!group || palette_index < 0 ||
      palette_index >= static_cast<int>(group->size())) {
    return 0;
  }
  const int pal_size =
      static_cast<int>(group->palette_ref(palette_index).size());
  const int cols = std::max(1, GetColorsPerRow());
  return std::max(1, (pal_size + cols - 1) / cols);
}

void PaletteGroupPanel::SetSelectedRowIndex(int row) {
  const int row_count = GetRowCountForPalette(selected_palette_);
  if (row_count <= 0) {
    focused_row_ = -1;
    return;
  }
  focused_row_ = std::clamp(row, 0, row_count - 1);
  const auto* pal = GetMutablePalette(selected_palette_);
  if (pal && !pal->empty()) {
    const int idx = focused_row_ * std::max(1, GetColorsPerRow());
    if (idx >= 0 && idx < static_cast<int>(pal->size())) {
      selected_color_ = idx;
    }
  }
}

void PaletteGroupPanel::BeginRenamePalette(int palette_index) {
  const int target = palette_index >= 0 ? palette_index : selected_palette_;
  editing_row_palette_ = -1;
  editing_row_index_ = -1;
  editing_palette_index_ = target;
  focus_palette_rename_ = true;
  CopyBufferText(palette_rename_buf_, sizeof(palette_rename_buf_),
                 ResolvePaletteLabel(target));
}

void PaletteGroupPanel::BeginRenameSubpaletteRow(int palette_index, int row) {
  editing_palette_index_ = -1;
  editing_row_palette_ = palette_index;
  editing_row_index_ = row;
  focused_row_ = row;
  focus_row_rename_ = true;
  CopyBufferText(row_rename_buf_, sizeof(row_rename_buf_),
                 ResolveSubpaletteLabel(palette_index, row));
}

void PaletteGroupPanel::CancelInlineRenames() {
  editing_palette_index_ = -1;
  focus_palette_rename_ = false;
  editing_row_palette_ = -1;
  editing_row_index_ = -1;
  focus_row_rename_ = false;
}

absl::Status PaletteGroupPanel::CommitPaletteLabel(int palette_index,
                                                   const std::string& label) {
  if (!label_bridge_.set_palette_label) {
    return absl::FailedPreconditionError(
        "Palette label editing requires an active PaletteEditor catalog");
  }
  const auto st =
      label_bridge_.set_palette_label(group_name_, palette_index, label);
  if (!st.ok() && toast_manager_) {
    toast_manager_->Show(std::string(st.message()), ToastType::kError);
  }
  return st;
}

absl::Status PaletteGroupPanel::CommitSubpaletteLabel(
    int palette_index, int row, const std::string& label) {
  if (!label_bridge_.set_subpalette_label) {
    return absl::FailedPreconditionError(
        "Subpalette label editing requires an active PaletteEditor catalog");
  }
  const auto st = label_bridge_.set_subpalette_label(group_name_, palette_index,
                                                     row, label);
  if (!st.ok() && toast_manager_) {
    toast_manager_->Show(std::string(st.message()), ToastType::kError);
  }
  return st;
}

void PaletteGroupPanel::CopyRowToClipboard(int palette_index, int row) const {
  const auto* group = GetPaletteGroup();
  if (!group || palette_index < 0 ||
      palette_index >= static_cast<int>(group->size())) {
    return;
  }
  const auto& palette = group->palette_ref(palette_index);
  const int cols = std::max(1, GetColorsPerRow());
  const int start = row * cols;
  const int end = std::min(static_cast<int>(palette.size()), start + cols);
  if (start >= end) {
    return;
  }
  std::string out;
  for (int i = start; i < end; ++i) {
    if (i > start) {
      out += ",";
    }
    out += absl::StrFormat("$%04X", palette[i].snes());
  }
  ImGui::SetClipboardText(out.c_str());
  if (toast_manager_) {
    toast_manager_->Show(
        absl::StrFormat("Copied %d colors from Row %d", end - start, row + 1),
        ToastType::kInfo);
  }
}

absl::Status PaletteGroupPanel::PasteRowFromClipboard(int palette_index,
                                                      int row) {
  if (!IsManagedSession()) {
    return absl::FailedPreconditionError(
        "Cannot paste colors into an inactive ROM session");
  }
  auto* palette = GetMutablePalette(palette_index);
  if (!palette) {
    return absl::NotFoundError("Target palette not found");
  }
  const int cols = std::max(1, GetColorsPerRow());
  const int start = row * cols;
  const int end = std::min(static_cast<int>(palette->size()), start + cols);
  if (start >= end) {
    return absl::InvalidArgumentError("Invalid subpalette row");
  }
  const char* clipboard = ImGui::GetClipboardText();
  if (!clipboard || clipboard[0] == '\0') {
    return absl::InvalidArgumentError("Clipboard is empty");
  }
  auto colors_or = ParseClipboardColors(clipboard);
  if (!colors_or.ok()) {
    return colors_or.status();
  }
  const int expected = end - start;
  if (static_cast<int>(colors_or->size()) != expected) {
    return absl::InvalidArgumentError(
        absl::StrFormat("Clipboard has %zu colors but Row %d expects %d",
                        colors_or->size(), row + 1, expected));
  }
  auto& manager = gfx::PaletteManager::Get();
  manager.BeginBatch();
  for (int i = 0; i < expected; ++i) {
    auto st = manager.SetColor(group_name_, palette_index, start + i,
                               gfx::SnesColor((*colors_or)[i]));
    if (!st.ok()) {
      manager.EndBatch();
      return st;
    }
  }
  manager.EndBatch();
  return absl::OkStatus();
}

void PaletteGroupPanel::DrawContent(bool embedded) {
  if (!IsManagedSession() || !rom_ || !rom_->is_loaded())
    return;
  if (const auto* group = GetPaletteGroup(); group && group->size() > 0) {
    selected_palette_ =
        std::clamp(selected_palette_, 0, static_cast<int>(group->size()) - 1);
  }
  if (editing_palette_index_ < 0 && editing_row_index_ < 0 &&
      gui::EditorKeyGuard::CanProcessShortcuts() &&
      ImGui::IsKeyPressed(ImGuiKey_F2, false)) {
    if (focused_row_ >= 0) {
      BeginRenameSubpaletteRow(selected_palette_, focused_row_);
    } else if (selected_color_ >= 0) {
      const int row = selected_color_ / std::max(1, GetColorsPerRow());
      BeginRenameSubpaletteRow(selected_palette_, row);
    } else {
      BeginRenamePalette(selected_palette_);
    }
  }

  if (!embedded)
    DrawToolbar();
  DrawPaletteSelector();
  bool batch_requested = false;
  if (embedded) {
    ImGui::SameLine();
    if (ThemedIconButton(ICON_MD_MORE_HORIZ, "Selected palette tools"))
      ImGui::OpenPopup("SelectedPaletteTools");
    if (ImGui::BeginPopup("SelectedPaletteTools")) {
      if (label_bridge_.set_palette_label &&
          ImGui::MenuItem(tr("Rename palette..."), "F2")) {
        BeginRenamePalette(selected_palette_);
      }
      if (HasCustomPaletteLabel(selected_palette_) &&
          ImGui::MenuItem(tr("Reset palette label"))) {
        (void)CommitPaletteLabel(selected_palette_, "");
      }
      if (label_bridge_.set_palette_label) {
        ImGui::Separator();
      }
      if (ImGui::MenuItem(tr("Copy colors")))
        ExportToClipboard();
      if (ImGui::MenuItem(tr("Paste colors"))) {
        auto result = ImportFromClipboard();
        if (toast_manager_) {
          if (result.ok()) {
            toast_manager_->Show(
                absl::StrFormat("Pasted colors into %s", display_name_),
                ToastType::kSuccess);
          } else {
            toast_manager_->Show(std::string(result.message()),
                                 ToastType::kError);
          }
        }
      }
      if (ImGui::MenuItem(tr("Batch operations...")))
        batch_requested = true;
      ImGui::EndPopup();
    }
  }

  // Inline palette title / rename strip (double-click or F2 to rename).
  if (editing_palette_index_ == selected_palette_) {
    const float icon_btn = ImGui::GetFrameHeight();
    const float spacing = ImGui::GetStyle().ItemSpacing.x;
    const bool has_custom = HasCustomPaletteLabel(selected_palette_);
    const int btn_count = has_custom ? 3 : 2;
    const float input_w =
        std::max(80.0f, ImGui::GetContentRegionAvail().x -
                            (icon_btn * btn_count + spacing * btn_count));
    ImGui::SetNextItemWidth(input_w);
    if (focus_palette_rename_) {
      ImGui::SetKeyboardFocusHere();
      focus_palette_rename_ = false;
    }
    const bool commit_enter =
        ImGui::InputText("##InlinePaletteRename", palette_rename_buf_,
                         sizeof(palette_rename_buf_),
                         ImGuiInputTextFlags_EnterReturnsTrue |
                             ImGuiInputTextFlags_AutoSelectAll);
    const bool cancel_esc =
        ImGui::IsItemFocused() && ImGui::IsKeyPressed(ImGuiKey_Escape, false);
    ImGui::SameLine();
    const bool commit_btn =
        ThemedIconButton(ICON_MD_CHECK, "Save palette name (Enter)");
    ImGui::SameLine();
    const bool cancel_btn =
        ThemedIconButton(ICON_MD_CLOSE, "Cancel rename (Esc)");
    bool reset_btn = false;
    if (has_custom) {
      ImGui::SameLine();
      reset_btn =
          ThemedIconButton(ICON_MD_RESTORE, "Reset to default palette name");
    }
    if (commit_enter || commit_btn) {
      (void)CommitPaletteLabel(selected_palette_, palette_rename_buf_);
      editing_palette_index_ = -1;
    } else if (cancel_esc || cancel_btn) {
      editing_palette_index_ = -1;
    } else if (reset_btn) {
      (void)CommitPaletteLabel(selected_palette_, "");
      editing_palette_index_ = -1;
    }
  } else {
    const std::string pal_name = ResolvePaletteLabel(selected_palette_);
    const bool is_custom = HasCustomPaletteLabel(selected_palette_);
    const int rows = GetRowCountForPalette(selected_palette_);
    const auto* pal = GetMutablePalette(selected_palette_);
    const int color_count = pal ? static_cast<int>(pal->size()) : 0;
    const std::string title =
        absl::StrFormat("$%02X  %s", selected_palette_, pal_name);
    const float title_w = std::max(40.0f, ImGui::GetContentRegionAvail().x);
    const std::string visible_title =
        palette_utility::EllipsizeTextToWidth(title, title_w);
    {
      std::optional<gui::StyleColorGuard> text_guard;
      if (is_custom) {
        text_guard.emplace(ImGuiCol_Text, gui::GetPrimaryVec4());
      }
      ImGui::Selectable(
          absl::StrFormat("%s##PaletteTitleStrip", visible_title).c_str(),
          false, ImGuiSelectableFlags_AllowDoubleClick, ImVec2(title_w, 0.0f));
    }
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip(
          tr("%s (%d %s, %d colors)\nDouble-click or press F2 to rename"),
          title.c_str(), rows, rows == 1 ? "row" : "rows", color_count);
      if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) &&
          label_bridge_.set_palette_label) {
        BeginRenamePalette(selected_palette_);
      }
    }
    if (ImGui::BeginPopupContextItem("PaletteTitleCtx")) {
      if (label_bridge_.set_palette_label &&
          ImGui::MenuItem(tr("Rename palette..."), "F2")) {
        BeginRenamePalette(selected_palette_);
      }
      if (is_custom && ImGui::MenuItem(tr("Reset to default name"))) {
        (void)CommitPaletteLabel(selected_palette_, "");
      }
      ImGui::Separator();
      if (ImGui::MenuItem(tr("Copy palette colors"))) {
        ExportToClipboard();
      }
      if (ImGui::MenuItem(tr("Paste palette colors"))) {
        auto res = ImportFromClipboard();
        if (toast_manager_) {
          if (res.ok()) {
            toast_manager_->Show(
                absl::StrFormat("Pasted colors into %s", display_name_),
                ToastType::kSuccess);
          } else {
            toast_manager_->Show(std::string(res.message()), ToastType::kError);
          }
        }
      }
      ImGui::EndPopup();
    }
  }

  ImGui::Separator();
  const bool columns =
      ImGui::GetContentRegionAvail().x >= ImGui::GetFontSize() * 44;
  const auto draw_grid = [this]() {
    DrawPaletteGrid();
    ImGui::Spacing();
    if (ImGui::CollapsingHeader(tr("Details"))) {
      DrawMetadataInfo();
      DrawCustomPanels();
    }
  };
  const auto draw_picker = [this]() {
    if (selected_color_ >= 0) {
      DrawColorPicker();
      if (ImGui::CollapsingHeader(tr("Color values")))
        DrawColorInfo();
    } else {
      ImGui::TextDisabled("%s", tr("Select a color to edit"));
    }
  };
  if (columns &&
      ImGui::BeginTable("PaletteContent", 2, ImGuiTableFlags_Resizable)) {
    ImGui::TableSetupColumn("Colors", ImGuiTableColumnFlags_WidthStretch, 0.6f);
    ImGui::TableSetupColumn("Edit", ImGuiTableColumnFlags_WidthStretch, 0.4f);
    ImGui::TableNextColumn();
    draw_grid();
    ImGui::TableNextColumn();
    draw_picker();
    ImGui::EndTable();
  } else if (!columns) {
    draw_grid();
    ImGui::Spacing();
    draw_picker();
  }
  if (batch_requested)
    ImGui::OpenPopup("BatchOperations");
  DrawBatchOperationsPopup();
  // Opened here, not inside the batch popup, so the modal and its OpenPopup
  // share one ID-stack level.
  if (reset_all_requested_) {
    reset_all_requested_ = false;
    ImGui::OpenPopup(kResetAllPopupId);
  }
  const std::string reset_message = absl::StrFormat(
      "Discard every unapplied change in %s? Applied changes stay.",
      display_name_);
  if (gui::ConfirmationDialog(kResetAllPopupId, "Reset all palettes?",
                              reset_message.c_str(), "Reset All", "Cancel")) {
    DiscardChanges();
    if (toast_manager_) {
      toast_manager_->Show(
          absl::StrFormat("Discarded unsaved %s palette changes",
                          display_name_),
          ToastType::kInfo);
    }
  }
}

void PaletteGroupPanel::DrawPaletteGrid() {
  auto* palette = GetMutablePalette(selected_palette_);
  if (!palette || palette->empty())
    return;
  const int columns = std::max(1, GetColorsPerRow());
  const int total_colors = static_cast<int>(palette->size());
  const int row_count = (total_colors + columns - 1) / columns;
  const float spacing = ImGui::GetStyle().ItemSpacing.x;
  const float avail = ImGui::GetContentRegionAvail().x;
  const float cell =
      std::clamp(std::floor((avail - (columns - 1) * spacing) / columns), 12.0f,
                 ImGui::GetFrameHeight() * 1.35f);

  const int active_color_row =
      selected_color_ >= 0 ? (selected_color_ / columns) : -1;

  for (int r = 0; r < row_count; ++r) {
    gui::IdScope row_scope(r);
    const int row_start = r * columns;
    const int row_end = std::min(total_colors, row_start + columns);

    const std::string row_label = ResolveSubpaletteLabel(selected_palette_, r);
    const bool is_custom_row = HasCustomSubpaletteLabel(selected_palette_, r);
    const bool is_active_row = (r == active_color_row) || (r == focused_row_);
    const bool row_matches_filter =
        !filter_query_.empty() &&
        (ContainsInsensitive(row_label, filter_query_) ||
         ContainsInsensitive(absl::StrFormat("r%d row %d", r + 1, r + 1),
                             filter_query_));

    bool row_modified = false;
    for (int i = row_start; i < row_end; ++i) {
      if (IsColorModified(selected_palette_, i)) {
        row_modified = true;
        break;
      }
    }

    if (r > 0) {
      ImGui::Spacing();
    }

    const float row_avail = ImGui::GetContentRegionAvail().x;
    if (editing_row_palette_ == selected_palette_ && editing_row_index_ == r) {
      const float icon_btn = ImGui::GetFrameHeight();
      const int btn_count = is_custom_row ? 3 : 2;
      const float input_w = std::max(
          64.0f, row_avail - (icon_btn * btn_count + spacing * btn_count));
      ImGui::SetNextItemWidth(input_w);
      if (focus_row_rename_) {
        ImGui::SetKeyboardFocusHere();
        focus_row_rename_ = false;
      }
      const bool commit_enter = ImGui::InputText(
          "##InlineRowRename", row_rename_buf_, sizeof(row_rename_buf_),
          ImGuiInputTextFlags_EnterReturnsTrue |
              ImGuiInputTextFlags_AutoSelectAll);
      const bool cancel_esc =
          ImGui::IsItemFocused() && ImGui::IsKeyPressed(ImGuiKey_Escape, false);
      ImGui::SameLine();
      const bool commit_btn =
          ThemedIconButton(ICON_MD_CHECK, "Save subpalette label (Enter)");
      ImGui::SameLine();
      const bool cancel_btn =
          ThemedIconButton(ICON_MD_CLOSE, "Cancel rename (Esc)");
      bool reset_btn = false;
      if (is_custom_row) {
        ImGui::SameLine();
        reset_btn =
            ThemedIconButton(ICON_MD_RESTORE, "Reset row to default label");
      }
      if (commit_enter || commit_btn) {
        (void)CommitSubpaletteLabel(selected_palette_, r, row_rename_buf_);
        editing_row_index_ = -1;
        editing_row_palette_ = -1;
      } else if (cancel_esc || cancel_btn) {
        editing_row_index_ = -1;
        editing_row_palette_ = -1;
      } else if (reset_btn) {
        (void)CommitSubpaletteLabel(selected_palette_, r, "");
        editing_row_index_ = -1;
        editing_row_palette_ = -1;
      }
    } else {
      const float edit_btn_w = label_bridge_.set_subpalette_label
                                   ? (ImGui::GetFrameHeight() + spacing)
                                   : 0.0f;
      const float label_w = std::max(40.0f, row_avail - edit_btn_w);
      const std::string header_text = absl::StrFormat(
          "R%d · %s%s", r + 1, row_label, row_modified ? " *" : "");
      const std::string visible_header =
          palette_utility::EllipsizeTextToWidth(header_text, label_w);
      {
        std::optional<gui::StyleColorGuard> text_guard;
        if (is_custom_row || row_matches_filter || is_active_row) {
          text_guard.emplace(ImGuiCol_Text, gui::GetPrimaryVec4());
        } else {
          text_guard.emplace(ImGuiCol_Text, gui::GetDisabledColor());
        }
        if (ImGui::Selectable(
                absl::StrFormat("%s##RowHdr", visible_header).c_str(),
                is_active_row, ImGuiSelectableFlags_AllowDoubleClick,
                ImVec2(label_w, 0.0f))) {
          focused_row_ = r;
          if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) &&
              label_bridge_.set_subpalette_label) {
            BeginRenameSubpaletteRow(selected_palette_, r);
          }
        }
      }
      if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip(
            tr("Row %d: %s\nClick to focus row · Double-click or F2 to "
               "rename"),
            r + 1, row_label.c_str());
      }
      if (ImGui::BeginPopupContextItem("RowContextMenu")) {
        if (label_bridge_.set_subpalette_label &&
            ImGui::MenuItem(tr("Rename subpalette row..."), "F2")) {
          BeginRenameSubpaletteRow(selected_palette_, r);
        }
        if (is_custom_row && ImGui::MenuItem(tr("Reset row label"))) {
          (void)CommitSubpaletteLabel(selected_palette_, r, "");
        }
        if (label_bridge_.set_subpalette_label) {
          ImGui::Separator();
        }
        if (ImGui::MenuItem(tr("Copy row colors"))) {
          CopyRowToClipboard(selected_palette_, r);
        }
        if (ImGui::MenuItem(tr("Paste row colors"))) {
          auto st = PasteRowFromClipboard(selected_palette_, r);
          if (toast_manager_) {
            if (st.ok()) {
              toast_manager_->Show(
                  absl::StrFormat("Pasted colors into Row %d", r + 1),
                  ToastType::kSuccess);
            } else {
              toast_manager_->Show(std::string(st.message()),
                                   ToastType::kError);
            }
          }
        }
        ImGui::EndPopup();
      }
      if (label_bridge_.set_subpalette_label) {
        ImGui::SameLine();
        const ImVec2 small_sz(ImGui::GetFrameHeight(), ImGui::GetFrameHeight());
        if (ThemedIconButton(ICON_MD_EDIT,
                             "Rename subpalette row (F2 or double-click)",
                             small_sz)) {
          BeginRenameSubpaletteRow(selected_palette_, r);
        }
      }
    }

    for (int i = row_start; i < row_end; ++i) {
      {
        gui::IdScope color_id(i);
        if (gui::PaletteColorButton(
                "##color", (*palette)[i], i == selected_color_,
                IsColorModified(selected_palette_, i), ImVec2(cell, cell))) {
          selected_color_ = i;
          focused_row_ = r;
        }
        gui::AutoRegisterLastItem("button",
                                  absl::StrFormat("Palette color %d", i));
        if (ImGui::IsItemHovered()) {
          const auto rgb = (*palette)[i].rgb();
          ImGui::SetTooltip(
              tr("Color %d (Row %d: %s)\nSNES $%04X · #%02X%02X%02X"), i, r + 1,
              row_label.c_str(), (*palette)[i].snes(), static_cast<int>(rgb.x),
              static_cast<int>(rgb.y), static_cast<int>(rgb.z));
        }
      }
      if (i + 1 < row_end) {
        ImGui::SameLine();
      }
    }
  }
}

void PaletteGroupPanel::DrawToolbar() {
  // Query PaletteManager for group-specific modification status
  bool has_changes = gfx::PaletteManager::Get().IsGroupModified(group_name_);

  // Save button (primary action)
  {
    gui::DisabledScope disabled(!has_changes);
    if (PrimaryButton(
            absl::StrFormat("%s Apply to buffer", ICON_MD_SAVE).c_str())) {
      auto status = SaveToRom();
      if (!status.ok()) {
        if (toast_manager_) {
          toast_manager_->Show(absl::StrFormat("Failed to save %s: %s",
                                               display_name_, status.message()),
                               ToastType::kError);
        }
      } else if (toast_manager_) {
        toast_manager_->Show(
            absl::StrFormat("Applied %s changes to the ROM buffer; save the "
                            "ROM to write them to disk",
                            display_name_),
            ToastType::kSuccess);
      }
    }
  }
  if (!has_changes &&
      ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
    ImGui::SetTooltip("%s", tr("No palette changes to apply"));
  }

  ImGui::SameLine();

  // Discard button (danger action)
  {
    gui::DisabledScope disabled(!has_changes);
    if (DangerButton(absl::StrFormat("%s Discard", ICON_MD_UNDO).c_str())) {
      reset_all_requested_ = true;  // same confirm as Reset All Palettes
    }
  }
  if (!has_changes &&
      ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
    ImGui::SetTooltip("%s", tr("No palette changes to discard"));
  }

  ImGui::SameLine();

  // Modified indicator badge (show modified color count for this group)
  if (has_changes) {
    size_t modified_count = 0;
    auto* group = GetPaletteGroup();
    if (group) {
      for (int p = 0; p < static_cast<int>(group->size()); p++) {
        if (gfx::PaletteManager::Get().IsPaletteModified(group_name_, p)) {
          modified_count++;
        }
      }
    }
    ImGui::TextColored(gui::GetWarningColor(), tr("%s %zu modified"),
                       ICON_MD_EDIT, modified_count);
  }

  ImGui::SameLine();
  ImGui::Dummy(ImVec2(20, 0));  // Spacer
  ImGui::SameLine();

  // Undo/Redo (global operations via PaletteManager)
  bool can_undo = gfx::PaletteManager::Get().CanUndo();
  {
    gui::DisabledScope disabled(!can_undo);
    if (ThemedIconButton(ICON_MD_UNDO, "Undo")) {
      Undo();
    }
  }
  if (!can_undo && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
    ImGui::SetTooltip("%s", tr("Nothing to undo"));
  }

  ImGui::SameLine();
  bool can_redo = gfx::PaletteManager::Get().CanRedo();
  {
    gui::DisabledScope disabled(!can_redo);
    if (ThemedIconButton(ICON_MD_REDO, "Redo")) {
      Redo();
    }
  }
  if (!can_redo && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
    ImGui::SetTooltip("%s", tr("Nothing to redo"));
  }

  ImGui::SameLine();
  ImGui::Dummy(ImVec2(8, 0));  // Spacer
  ImGui::SameLine();

  if (ThemedIconButton(ICON_MD_MORE_VERT, "Palette actions & batch tools")) {
    ImGui::OpenPopup("BatchOperations");
  }

  // Custom toolbar buttons from derived classes
  DrawCustomToolbarButtons();
}

void PaletteGroupPanel::DrawPaletteSelector() {
  auto* palette_group = GetPaletteGroup();
  if (!palette_group)
    return;

  const int num_palettes = static_cast<int>(palette_group->size());
  if (num_palettes <= 0)
    return;
  selected_palette_ = std::clamp(selected_palette_, 0, num_palettes - 1);

  ImGui::Text("%s", tr("Palette:"));
  ImGui::SameLine();

  const bool has_rename = static_cast<bool>(label_bridge_.set_palette_label);
  const float btn_step =
      ImGui::GetFrameHeight() + ImGui::GetStyle().ItemSpacing.x;
  const float trailing_w = btn_step * (has_rename ? 3.1f : 2.1f);
  ImGui::SetNextItemWidth(
      std::min(LayoutHelpers::GetStandardInputWidth() * 1.25f,
               std::max(80.0f, ImGui::GetContentRegionAvail().x - trailing_w)));

  const std::string current_label = ResolvePaletteLabel(selected_palette_);
  const std::string preview =
      absl::StrFormat("$%02X  %s%s", selected_palette_, current_label,
                      IsPaletteModified(selected_palette_) ? " *" : "");

  const bool selector_open =
      ImGui::BeginCombo("##PaletteSelect", preview.c_str());
  gui::AutoRegisterLastItem("combo", "Palette record");
  if (selector_open) {
    if (num_palettes > 6) {
      ImGui::SetNextItemWidth(-1.0f);
      ImGui::InputTextWithHint("##ComboFilter", tr("Filter name, row, $hex..."),
                               selector_filter_buf_,
                               sizeof(selector_filter_buf_));
    } else {
      selector_filter_buf_[0] = '\0';
    }
    const std::string query(selector_filter_buf_);
    const int row_count = GetRowCountForPalette(selected_palette_);

    auto matches = [&](int i) {
      if (query.empty()) {
        return true;
      }
      if (MatchesIndexTokens(i, query) ||
          ContainsInsensitive(ResolvePaletteLabel(i), query)) {
        return true;
      }
      const int rows = std::max(1, row_count);
      for (int r = 0; r < rows; ++r) {
        if (ContainsInsensitive(ResolveSubpaletteLabel(i, r), query)) {
          return true;
        }
      }
      return false;
    };

    for (int i = 0; i < num_palettes; ++i) {
      if (!matches(i)) {
        continue;
      }
      gui::IdScope item_scope(i);
      const bool is_selected = (selected_palette_ == i);
      const bool is_modified = IsPaletteModified(i);
      const bool is_custom = HasCustomPaletteLabel(i);

      palette_utility::DrawCompactSwatchStrip(palette_group->palette_ref(i), 5,
                                              ImVec2(10, 10));
      ImGui::SameLine();

      std::string label =
          absl::StrFormat("$%02X  %s", i, ResolvePaletteLabel(i));
      if (is_modified) {
        label += " *";
      }
      std::optional<gui::StyleColorGuard> text_guard;
      if (is_custom) {
        text_guard.emplace(ImGuiCol_Text, gui::GetPrimaryVec4());
      }
      if (ImGui::Selectable(label.c_str(), is_selected)) {
        SetSelectedPaletteIndex(i);
      }
      if (is_selected) {
        ImGui::SetItemDefaultFocus();
      }
    }
    ImGui::EndCombo();
  }

  if (has_rename) {
    ImGui::SameLine();
    if (ThemedIconButton(ICON_MD_EDIT,
                         "Rename palette (F2 or double-click title)")) {
      BeginRenamePalette(selected_palette_);
    }
  }

  // Show reset button for current palette
  ImGui::SameLine();
  {
    gui::DisabledScope disabled(!IsPaletteModified(selected_palette_));
    if (ThemedIconButton(ICON_MD_RESTORE, "Reset palette to original")) {
      ResetPalette(selected_palette_);
    }
  }
}

void PaletteGroupPanel::DrawColorPicker() {
  if (selected_color_ < 0)
    return;

  auto* palette = GetMutablePalette(selected_palette_);
  if (!palette)
    return;

  SectionHeader("Color Editor");

  if (selected_color_ >= static_cast<int>(palette->size()))
    return;
  auto original = GetOriginalColor(selected_palette_, selected_color_);

  auto& manager = gfx::PaletteManager::Get();
  const ImGuiID picker_id = ImGui::GetID("##picker");
  if (active_picker_ == picker_id &&
      ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
    manager.CancelColorEdit(picker_id);
    picker_cancelled_ = true;
  }

  // Read current model state so Undo/Redo and comparison windows stay in sync.
  ImGui::SetNextItemWidth(
      std::min(ImGui::GetContentRegionAvail().x, ImGui::GetFontSize() * 19));
  ImVec4 col = ConvertSnesColorToImVec4((*palette)[selected_color_]);
  bool changed = false;
  bool active = false;
  {
    gui::DisabledScope disabled(picker_cancelled_ &&
                                active_picker_ == picker_id);
    changed = ImGui::ColorPicker4(
        "##picker", &col.x,
        ImGuiColorEditFlags_NoAlpha | ImGuiColorEditFlags_PickerHueWheel |
            ImGuiColorEditFlags_DisplayRGB | ImGuiColorEditFlags_DisplayHSV);
    active = ImGui::IsItemActive();
    // ColorPicker is a group with ID zero while idle; register its actual bounds
    // with our stable ID so automation can discover it before starting a drag.
    gui::WidgetIdRegistry::WidgetMetadata picker_metadata;
    picker_metadata.label = "Palette color picker";
    picker_metadata.window_name = ImGui::GetCurrentWindow()->Name;
    picker_metadata.visible = ImGui::IsItemVisible();
    picker_metadata.enabled = !picker_cancelled_;
    const auto min = ImGui::GetItemRectMin();
    const auto max = ImGui::GetItemRectMax();
    picker_metadata.bounds = {min.x, min.y, max.x, max.y, true};
    gui::WidgetIdRegistry::Instance().RegisterWidget(
        absl::StrCat("Palette/picker:", picker_id), "color", picker_id,
        "Drag to preview; release commits one Undo step; Escape cancels",
        picker_metadata);
  }
  if (!picker_cancelled_) {
    if (active &&
        (active_picker_ != picker_id || !manager.HasColorEdit(picker_id))) {
      const auto status = manager.BeginColorEdit(group_name_, selected_palette_,
                                                 selected_color_, picker_id);
      if (status.ok()) {
        active_picker_ = picker_id;
      }
    }
    if (changed) {
      SetColor(selected_palette_, selected_color_,
               ConvertImVec4ToSnesColor(col));
    }
    if (!active && active_picker_ == picker_id) {
      manager.CommitColorEdit(picker_id);
      active_picker_ = 0;
    }
  } else if (active_picker_ == picker_id && !ImGui::IsMouseDown(0)) {
    // Keep a held mouse from starting another edit immediately after Escape.
    picker_cancelled_ = false;
    active_picker_ = 0;
  }
  col = ConvertSnesColorToImVec4((*palette)[selected_color_]);

  char snes[5];
  absl::SNPrintF(snes, sizeof(snes), "%04X",
                 (*palette)[selected_color_].snes());
  ImGui::SetNextItemWidth(ImGui::GetFontSize() * 7);
  if (ImGui::InputText("SNES", snes, sizeof(snes),
                       ImGuiInputTextFlags_CharsHexadecimal |
                           ImGuiInputTextFlags_EnterReturnsTrue)) {
    const auto parsed = ParseSnesHexToken(snes);
    if (parsed.ok()) {
      SetColor(selected_palette_, selected_color_, gfx::SnesColor(*parsed));
    } else if (toast_manager_) {
      toast_manager_->Show(std::string(parsed.status().message()),
                           ToastType::kError);
    }
  }
  gui::AutoRegisterLastItem("input", "SNES color");

  // Current vs Original comparison
  ImGui::Separator();
  ImGui::Text("%s", tr("Current vs Original"));

  ImGui::ColorButton("##current", col,
                     ImGuiColorEditFlags_NoAlpha | ImGuiColorEditFlags_NoPicker,
                     ImVec2(60, 40));

  gui::AutoRegisterLastItem("color", "Current palette color");

  ImGui::SameLine();

  ImVec4 orig_col = ConvertSnesColorToImVec4(original);
  if (ImGui::ColorButton(
          "##original", orig_col,
          ImGuiColorEditFlags_NoAlpha | ImGuiColorEditFlags_NoPicker,
          ImVec2(60, 40))) {
    // Click to restore original
    SetColor(selected_palette_, selected_color_, original);
  }

  if (ImGui::IsItemHovered()) {
    ImGui::SetTooltip("%s", tr("Click to restore original color"));
  }

  gui::AutoRegisterLastItem("button", "Restore original palette color");

  // Reset button
  {
    gui::DisabledScope disabled(
        !IsColorModified(selected_palette_, selected_color_));
    if (ThemedButton(absl::StrFormat("%s Reset", ICON_MD_RESTORE).c_str(),
                     ImVec2(-1, 0))) {
      ResetColor(selected_palette_, selected_color_);
    }
  }
}

void PaletteGroupPanel::DrawColorInfo() {
  if (selected_color_ < 0)
    return;

  SectionHeader("Color Information");

  const auto* palette = GetMutablePalette(selected_palette_);
  if (!palette || selected_color_ >= static_cast<int>(palette->size()))
    return;
  const auto color = (*palette)[selected_color_];
  auto col = color.rgb();
  int r = static_cast<int>(col.x);
  int g = static_cast<int>(col.y);
  int b = static_cast<int>(col.z);

  // RGB values
  ImGui::Text(tr("RGB (0-255): (%d, %d, %d)"), r, g, b);
  if (ImGui::IsItemClicked()) {
    ImGui::SetClipboardText(absl::StrFormat("(%d, %d, %d)", r, g, b).c_str());
  }

  // SNES BGR555 value
  if (show_snes_format_) {
    ImGui::Text(tr("SNES BGR555: $%04X"), color.snes());
    if (ImGui::IsItemClicked()) {
      ImGui::SetClipboardText(absl::StrFormat("$%04X", color.snes()).c_str());
    }
  }

  // Hex value
  if (show_hex_format_) {
    ImGui::Text(tr("Hex: #%02X%02X%02X"), r, g, b);
    if (ImGui::IsItemClicked()) {
      ImGui::SetClipboardText(
          absl::StrFormat("#%02X%02X%02X", r, g, b).c_str());
    }
  }

  ImGui::TextDisabled("%s", tr("Click any value to copy"));
}

void PaletteGroupPanel::DrawMetadataInfo() {
  const auto& metadata = GetMetadata();
  if (selected_palette_ >= static_cast<int>(metadata.palettes.size()))
    return;

  const auto& pal_meta = metadata.palettes[selected_palette_];
  const std::string resolved_name = ResolvePaletteLabel(selected_palette_);

  SectionHeader("Palette Metadata");

  // Palette ID
  ImGui::Text(tr("Palette ID: %d ($%02X)"), pal_meta.palette_id,
              pal_meta.palette_id);

  // Resolved Name (Catalog/User label + default fallback)
  ImGui::Text(tr("Label: %s"), resolved_name.c_str());
  if (!pal_meta.name.empty() && pal_meta.name != resolved_name) {
    ImGui::TextDisabled(tr("Default: %s"), pal_meta.name.c_str());
  }

  // Description
  if (!pal_meta.description.empty()) {
    ImGui::TextWrapped("%s", pal_meta.description.c_str());
  }

  ImGui::Separator();

  // Palette dimensions and color depth
  ImGui::Text(tr("Dimensions: %d colors (%dx%d)"), metadata.colors_per_palette,
              metadata.colors_per_row,
              (metadata.colors_per_palette + metadata.colors_per_row - 1) /
                  metadata.colors_per_row);

  ImGui::Text(tr("Color Depth: %d BPP (4-bit SNES)"), 4);
  ImGui::TextDisabled("%s", tr("(16 colors per palette possible)"));

  ImGui::Separator();

  // ROM Address
  ImGui::Text(tr("ROM Address: $%06X"), pal_meta.rom_address);
  if (ImGui::IsItemClicked()) {
    ImGui::SetClipboardText(
        absl::StrFormat("$%06X", pal_meta.rom_address).c_str());
  }
  if (ImGui::IsItemHovered()) {
    ImGui::SetTooltip("%s", tr("Click to copy address"));
  }

  // VRAM Address (if applicable)
  if (pal_meta.vram_address > 0) {
    ImGui::Text(tr("VRAM Address: $%04X"), pal_meta.vram_address);
    if (ImGui::IsItemClicked()) {
      ImGui::SetClipboardText(
          absl::StrFormat("$%04X", pal_meta.vram_address).c_str());
    }
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip("%s", tr("Click to copy VRAM address"));
    }
  }

  // Usage notes
  if (!pal_meta.usage_notes.empty()) {
    ImGui::Separator();
    ImGui::TextDisabled("%s", tr("Usage Notes:"));
    ImGui::TextWrapped("%s", pal_meta.usage_notes.c_str());
  }
}

void PaletteGroupPanel::DrawBatchOperationsPopup() {
  if (ImGui::BeginPopup("BatchOperations")) {
    SectionHeader("Batch Operations");

    if (ThemedButton("Copy Current Palette", ImVec2(-1, 0))) {
      ExportToClipboard();
      ImGui::CloseCurrentPopup();
    }

    if (ThemedButton("Paste to Current Palette", ImVec2(-1, 0))) {
      auto st = ImportFromClipboard();
      if (toast_manager_) {
        if (st.ok()) {
          toast_manager_->Show(
              absl::StrFormat("Pasted colors into %s", display_name_),
              ToastType::kSuccess);
        } else {
          toast_manager_->Show(std::string(st.message()), ToastType::kError);
        }
      }
      ImGui::CloseCurrentPopup();
    }

    ImGui::Separator();

    const bool has_changes =
        gfx::PaletteManager::Get().IsGroupModified(group_name_);
    {
      gui::DisabledScope disabled(!has_changes);
      if (ThemedButton("Reset All Palettes", ImVec2(-1, 0))) {
        reset_all_requested_ = true;
        ImGui::CloseCurrentPopup();
      }
    }
    if (!has_changes &&
        ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
      ImGui::SetTooltip("%s", tr("No palette changes to reset"));
    }

    ImGui::EndPopup();
  }
}

// ========== Palette Operations ==========

void PaletteGroupPanel::SetColor(int palette_index, int color_index,
                                 const gfx::SnesColor& new_color) {
  if (!IsManagedSession()) {
    if (toast_manager_) {
      toast_manager_->Show("Cannot edit palettes from an inactive ROM session",
                           ToastType::kError);
    }
    return;
  }

  // Delegate to PaletteManager for centralized tracking and undo/redo
  auto status = gfx::PaletteManager::Get().SetColor(group_name_, palette_index,
                                                    color_index, new_color);
  if (!status.ok()) {
    if (toast_manager_) {
      toast_manager_->Show(
          absl::StrFormat("Failed to set color: %s", status.message()),
          ToastType::kError);
    }
    return;
  }
}

absl::Status PaletteGroupPanel::SaveToRom() {
  if (!IsManagedSession()) {
    return absl::FailedPreconditionError(
        "Cannot save palettes from an inactive ROM session");
  }
  auto& palette_manager = gfx::PaletteManager::Get();
  const auto ranges =
      palette_manager.GetModifiedGroupColorWriteRanges(group_name_);
  if (!ranges.ok()) {
    return ranges.status();
  }
  if (project_ != nullptr && project_->hack_manifest.loaded()) {
    if (!ranges->empty()) {
      const absl::Status preflight = ValidateHackManifestSaveConflicts(
          project_->hack_manifest, project_->rom_metadata.write_policy, *ranges,
          display_name_, "PaletteGroupPanel", toast_manager_);
      if (!preflight.ok()) {
        return preflight;
      }
    }
  }

  // Delegate to PaletteManager for centralized save operation.
  return palette_manager.SaveGroup(group_name_);
}

void PaletteGroupPanel::DiscardChanges() {
  if (!IsManagedSession()) {
    return;
  }
  // Delegate to PaletteManager for centralized discard operation
  gfx::PaletteManager::Get().DiscardGroup(group_name_);

  // Reset selection
  selected_color_ = -1;
}

void PaletteGroupPanel::ResetPalette(int palette_index) {
  if (!IsManagedSession()) {
    return;
  }
  // Delegate to PaletteManager for centralized reset operation
  if (auto st =
          gfx::PaletteManager::Get().ResetPalette(group_name_, palette_index);
      !st.ok() && toast_manager_) {
    toast_manager_->Show(std::string(st.message()), ToastType::kError);
  }
}

void PaletteGroupPanel::ResetColor(int palette_index, int color_index) {
  if (!IsManagedSession()) {
    return;
  }
  // Delegate to PaletteManager for centralized reset operation
  if (auto st = gfx::PaletteManager::Get().ResetColor(
          group_name_, palette_index, color_index);
      !st.ok() && toast_manager_) {
    toast_manager_->Show(std::string(st.message()), ToastType::kError);
  }
}

// ========== History Management ==========

void PaletteGroupPanel::Undo() {
  if (!IsManagedSession()) {
    return;
  }
  // Delegate to PaletteManager's global undo system
  gfx::PaletteManager::Get().Undo();
}

void PaletteGroupPanel::Redo() {
  if (!IsManagedSession()) {
    return;
  }
  // Delegate to PaletteManager's global redo system
  gfx::PaletteManager::Get().Redo();
}

void PaletteGroupPanel::ClearHistory() {
  if (!IsManagedSession()) {
    return;
  }
  // Delegate to PaletteManager's global history
  gfx::PaletteManager::Get().ClearHistory();
}

// ========== State Queries ==========

bool PaletteGroupPanel::IsPaletteModified(int palette_index) const {
  if (!IsManagedSession()) {
    return false;
  }
  // Query PaletteManager for modification status
  return gfx::PaletteManager::Get().IsPaletteModified(group_name_,
                                                      palette_index);
}

bool PaletteGroupPanel::IsColorModified(int palette_index,
                                        int color_index) const {
  if (!IsManagedSession()) {
    return false;
  }
  // Query PaletteManager for modification status
  return gfx::PaletteManager::Get().IsColorModified(group_name_, palette_index,
                                                    color_index);
}

bool PaletteGroupPanel::HasUnsavedChanges() const {
  if (!IsManagedSession()) {
    return false;
  }
  // Query PaletteManager for group-specific modification status
  return gfx::PaletteManager::Get().IsGroupModified(group_name_);
}

bool PaletteGroupPanel::CanUndo() const {
  if (!IsManagedSession()) {
    return false;
  }
  // Query PaletteManager for global undo availability
  return gfx::PaletteManager::Get().CanUndo();
}

bool PaletteGroupPanel::CanRedo() const {
  if (!IsManagedSession()) {
    return false;
  }
  // Query PaletteManager for global redo availability
  return gfx::PaletteManager::Get().CanRedo();
}

// ========== Helper Methods ==========

gfx::SnesPalette* PaletteGroupPanel::GetMutablePalette(int index) {
  auto* palette_group = GetPaletteGroup();
  if (!palette_group || index < 0 ||
      index >= static_cast<int>(palette_group->size())) {
    return nullptr;
  }
  return palette_group->mutable_palette(index);
}

gfx::SnesColor PaletteGroupPanel::GetOriginalColor(int palette_index,
                                                   int color_index) const {
  // Get original color from PaletteManager's snapshots
  return gfx::PaletteManager::Get().GetOriginalColor(group_name_, palette_index,
                                                     color_index);
}

bool PaletteGroupPanel::IsManagedSession() const {
  return game_data_ != nullptr &&
         gfx::PaletteManager::Get().IsManaging(game_data_);
}

// MarkModified and ClearModified removed - PaletteManager handles tracking now

// ========== Export/Import ==========

std::string PaletteGroupPanel::ExportToJson() const {
#if defined(YAZE_WITH_JSON)
  auto* palette_group = GetPaletteGroup();
  if (!palette_group) {
    return "{}";
  }

  yaze::Json root = yaze::Json::object();
  root["version"] = 1;
  root["group"] = group_name_;
  root["display_name"] = display_name_;
  root["palettes"] = yaze::Json::array();

  for (size_t palette_index = 0; palette_index < palette_group->size();
       palette_index++) {
    const auto& palette =
        palette_group->palette_ref(static_cast<int>(palette_index));
    yaze::Json palette_json = yaze::Json::object();
    palette_json["index"] = static_cast<int>(palette_index);
    palette_json["colors"] = yaze::Json::array();

    for (size_t color_index = 0; color_index < palette.size(); color_index++) {
      palette_json["colors"].push_back(
          absl::StrFormat("$%04X", palette[color_index].snes()));
    }

    root["palettes"].push_back(palette_json);
  }

  return root.dump(2);
#else
  return "{}";
#endif
}

absl::Status PaletteGroupPanel::ImportFromJson(const std::string& json) {
  if (!IsManagedSession()) {
    return absl::FailedPreconditionError(
        "Cannot import palettes into an inactive ROM session");
  }
#if !defined(YAZE_WITH_JSON)
  return absl::UnimplementedError("JSON support is disabled");
#else
  auto* palette_group = GetPaletteGroup();
  if (!palette_group) {
    return absl::FailedPreconditionError("Palette group is unavailable");
  }

  yaze::Json root;
  try {
    root = yaze::Json::parse(json);
  } catch (const std::exception& e) {
    return absl::InvalidArgumentError(
        absl::StrCat("Failed to parse palette JSON: ", e.what()));
  }

  if (!root.is_object()) {
    return absl::InvalidArgumentError("Palette JSON must be an object");
  }

  if (root.contains("version")) {
    const auto& version_value = root["version"];
    if (!version_value.is_number_integer() &&
        !version_value.is_number_unsigned()) {
      return absl::InvalidArgumentError(
          "Palette JSON 'version' must be an integer");
    }
    int version = version_value.get<int>();
    if (version != 1) {
      return absl::InvalidArgumentError(
          absl::StrFormat("Unsupported palette JSON version: %d", version));
    }
  }

  if (root.contains("group")) {
    const auto& group_value = root["group"];
    if (!group_value.is_string()) {
      return absl::InvalidArgumentError(
          "Palette JSON 'group' must be a string");
    }
    const std::string group = group_value.get<std::string>();
    if (group != group_name_) {
      return absl::InvalidArgumentError(absl::StrFormat(
          "Palette JSON group '%s' does not match '%s'", group, group_name_));
    }
  }

  if (!root.contains("palettes") || !root["palettes"].is_array()) {
    return absl::InvalidArgumentError(
        "Palette JSON must contain a 'palettes' array");
  }

  struct PaletteImport {
    int index;
    std::vector<uint16_t> colors;
  };

  std::vector<PaletteImport> imports;
  for (const auto& palette_json : root["palettes"]) {
    if (!palette_json.is_object()) {
      return absl::InvalidArgumentError("Palette entry must be a JSON object");
    }

    if (!palette_json.contains("index") ||
        !palette_json["index"].is_number_integer()) {
      return absl::InvalidArgumentError(
          "Palette entry is missing integer 'index'");
    }

    int palette_index = palette_json["index"].get<int>();
    if (palette_index < 0 ||
        palette_index >= static_cast<int>(palette_group->size())) {
      return absl::InvalidArgumentError(absl::StrFormat(
          "Palette index %d out of range [0, %d)", palette_index,
          static_cast<int>(palette_group->size())));
    }

    if (!palette_json.contains("colors") ||
        !palette_json["colors"].is_array()) {
      return absl::InvalidArgumentError(
          "Palette entry is missing 'colors' array");
    }

    std::vector<uint16_t> colors;
    colors.reserve(palette_json["colors"].size());
    for (const auto& color_json : palette_json["colors"]) {
      auto color_or = ParseSnesColorJson(color_json);
      if (!color_or.ok()) {
        return color_or.status();
      }
      colors.push_back(*color_or);
    }

    const auto& palette = palette_group->palette_ref(palette_index);
    if (colors.size() != palette.size()) {
      return absl::InvalidArgumentError(absl::StrFormat(
          "Palette %d expects %d colors but received %d", palette_index,
          static_cast<int>(palette.size()), static_cast<int>(colors.size())));
    }

    imports.push_back({palette_index, std::move(colors)});
  }

  auto& manager = gfx::PaletteManager::Get();
  manager.BeginBatch();
  for (const auto& import : imports) {
    for (size_t color_index = 0; color_index < import.colors.size();
         color_index++) {
      auto status = manager.SetColor(
          group_name_, import.index, static_cast<int>(color_index),
          gfx::SnesColor(import.colors[color_index]));
      if (!status.ok()) {
        manager.EndBatch();
        return status;
      }
    }
  }
  manager.EndBatch();

  return absl::OkStatus();
#endif
}

std::string PaletteGroupPanel::ExportToClipboard() const {
  auto* palette_group = GetPaletteGroup();
  if (!palette_group || selected_palette_ < 0 ||
      selected_palette_ >= static_cast<int>(palette_group->size())) {
    return "";
  }

  auto palette = palette_group->palette(selected_palette_);
  std::string result;

  for (size_t i = 0; i < palette.size(); i++) {
    result += absl::StrFormat("$%04X", palette[i].snes());
    if (i < palette.size() - 1) {
      result += ",";
    }
  }

  ImGui::SetClipboardText(result.c_str());
  return result;
}

absl::Status PaletteGroupPanel::ImportFromClipboard() {
  if (!IsManagedSession()) {
    return absl::FailedPreconditionError(
        "Cannot import palettes into an inactive ROM session");
  }
  auto* palette = GetMutablePalette(selected_palette_);
  if (!palette) {
    return absl::FailedPreconditionError("No palette selected");
  }

  const char* clipboard = ImGui::GetClipboardText();
  if (!clipboard || clipboard[0] == '\0') {
    return absl::InvalidArgumentError("Clipboard is empty");
  }

  auto colors_or = ParseClipboardColors(clipboard);
  if (!colors_or.ok()) {
    return colors_or.status();
  }

  const auto& colors = *colors_or;
  if (colors.size() != palette->size()) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "Clipboard contains %d colors but palette expects %d",
        static_cast<int>(colors.size()), static_cast<int>(palette->size())));
  }

  auto& manager = gfx::PaletteManager::Get();
  manager.BeginBatch();
  for (size_t color_index = 0; color_index < colors.size(); color_index++) {
    auto status = manager.SetColor(group_name_, selected_palette_,
                                   static_cast<int>(color_index),
                                   gfx::SnesColor(colors[color_index]));
    if (!status.ok()) {
      manager.EndBatch();
      return status;
    }
  }
  manager.EndBatch();

  return absl::OkStatus();
}

absl::StatusOr<std::string> PaletteGroupPanel::CopySelectionToClipboard()
    const {
  auto* palette_group = GetPaletteGroup();
  if (!palette_group || selected_palette_ < 0 ||
      selected_palette_ >= static_cast<int>(palette_group->size())) {
    return absl::FailedPreconditionError("No palette selected");
  }
  const auto palette = palette_group->palette(selected_palette_);
  if (palette.empty()) {
    return absl::FailedPreconditionError("Selected palette is empty");
  }
  if (selected_color_ >= 0 &&
      selected_color_ < static_cast<int>(palette.size())) {
    const uint16_t snes = palette[selected_color_].snes();
    const std::string hex = absl::StrFormat("$%04X", snes);
    ImGui::SetClipboardText(hex.c_str());
    return absl::StrFormat("Copied color %s", hex);
  }
  const std::string exported = ExportToClipboard();
  if (exported.empty()) {
    return absl::FailedPreconditionError("Failed to export palette");
  }
  return absl::StrFormat("Copied %zu palette colors", palette.size());
}

absl::StatusOr<std::string> PaletteGroupPanel::PasteSelectionFromClipboard() {
  if (!IsManagedSession()) {
    return absl::FailedPreconditionError(
        "Cannot paste palettes into an inactive ROM session");
  }
  auto* palette = GetMutablePalette(selected_palette_);
  if (!palette || palette->empty()) {
    return absl::FailedPreconditionError("No palette selected");
  }
  const char* clipboard = ImGui::GetClipboardText();
  if (!clipboard || clipboard[0] == '\0') {
    return absl::InvalidArgumentError("Clipboard is empty");
  }
  auto colors_or = ParseClipboardColors(clipboard);
  if (!colors_or.ok()) {
    return colors_or.status();
  }
  const auto& colors = *colors_or;
  if (colors.size() == 1 && selected_color_ >= 0 &&
      selected_color_ < static_cast<int>(palette->size())) {
    SetColor(selected_palette_, selected_color_, gfx::SnesColor(colors[0]));
    return absl::StrFormat("Pasted color $%04X", colors[0]);
  }
  const int row_width = std::max(1, GetColorsPerRow());
  if (static_cast<int>(colors.size()) == row_width &&
      colors.size() != palette->size() && selected_color_ >= 0 &&
      selected_color_ < static_cast<int>(palette->size())) {
    const int row = selected_color_ / row_width;
    auto st = PasteRowFromClipboard(selected_palette_, row);
    if (!st.ok()) {
      return st;
    }
    return absl::StrFormat("Pasted %d colors into Row %d", row_width, row + 1);
  }
  if (colors.size() == palette->size()) {
    auto st = ImportFromClipboard();
    if (!st.ok()) {
      return st;
    }
    return absl::StrFormat("Pasted %zu palette colors", colors.size());
  }
  return absl::InvalidArgumentError(absl::StrFormat(
      "Clipboard has %zu color(s); select a color for single/row paste or copy "
      "%zu colors for full palette",
      colors.size(), palette->size()));
}

// ============================================================================
// Concrete Palette Panel Implementations
// ============================================================================

namespace {

const PaletteGroupMetadata& PopulateOverworldMetadata(
    PaletteGroupMetadata& metadata, const char* group_name,
    const char* display_name, const char* description, const char* usage_notes,
    const char* item_prefix, int colors_per_palette,
    gfx::palette_group_internal::OverworldPaletteKind kind,
    const gfx::PaletteGroup* group, const Rom* rom,
    const zelda3::GameData* game_data) {
  metadata = {group_name, display_name, {}, colors_per_palette, 7};
  if (!group || !rom || !game_data) {
    return metadata;
  }

  using gfx::palette_group_internal::OverworldPaletteLayout;
  const auto layout = game_data->overworld_palette_layout.value_or(
      OverworldPaletteLayout::Legacy());
  for (int i = 0; i < static_cast<int>(group->size()); ++i) {
    const auto record = layout.Resolve(kind, i, rom->size());
    if (!record.ok()) {
      break;
    }
    metadata.palettes.push_back({i, absl::StrFormat("%s %02d", item_prefix, i),
                                 description, record->pc_address(), 0,
                                 usage_notes});
  }
  return metadata;
}

}  // namespace

// ========== Overworld Main Palette Panel ==========

OverworldMainPalettePanel::OverworldMainPalettePanel(
    Rom* rom, zelda3::GameData* game_data)
    : PaletteGroupPanel("ow_main", "Overworld Main Palettes", rom, game_data) {}

gfx::PaletteGroup* OverworldMainPalettePanel::GetPaletteGroup() {
  if (!game_data_)
    return nullptr;
  return game_data_->palette_groups.get_group("ow_main");
}

const gfx::PaletteGroup* OverworldMainPalettePanel::GetPaletteGroup() const {
  if (!game_data_)
    return nullptr;
  return const_cast<zelda3::GameData*>(game_data_)
      ->palette_groups.get_group("ow_main");
}

const PaletteGroupMetadata& OverworldMainPalettePanel::GetMetadata() const {
  return PopulateOverworldMetadata(
      metadata_, "ow_main", "Overworld Main Palettes",
      "BG main palette set (35 colors = 5x7, transparent slots are implicit)",
      "Loaded by PaletteLoad_OWBGMain to CGRAM $0042 (rows 2-6, cols 1-7); "
      "extended slots resolve from the session layout.",
      "Overworld Main", 35,
      gfx::palette_group_internal::OverworldPaletteKind::kMain,
      GetPaletteGroup(), rom_, game_data_);
}

// ========== Overworld Auxiliary Palette Panel ==========

OverworldAuxPalettePanel::OverworldAuxPalettePanel(Rom* rom,
                                                   zelda3::GameData* game_data)
    : PaletteGroupPanel("ow_aux", "Overworld Auxiliary Palettes", rom,
                        game_data) {}

gfx::PaletteGroup* OverworldAuxPalettePanel::GetPaletteGroup() {
  return game_data_ ? game_data_->palette_groups.get_group("ow_aux") : nullptr;
}

const gfx::PaletteGroup* OverworldAuxPalettePanel::GetPaletteGroup() const {
  return game_data_ ? game_data_->palette_groups.get_group("ow_aux") : nullptr;
}

const PaletteGroupMetadata& OverworldAuxPalettePanel::GetMetadata() const {
  return PopulateOverworldMetadata(
      metadata_, "ow_aux", "Overworld Auxiliary Palettes",
      "Auxiliary palette record (3 sub-palettes of 7 colors)",
      "Uses the open session's resolved overworld palette layout.",
      "Overworld Auxiliary", 21,
      gfx::palette_group_internal::OverworldPaletteKind::kAuxiliary,
      GetPaletteGroup(), rom_, game_data_);
}

// ========== Overworld Animated Palette Panel ==========

OverworldAnimatedPalettePanel::OverworldAnimatedPalettePanel(
    Rom* rom, zelda3::GameData* game_data)
    : PaletteGroupPanel("ow_animated", "Overworld Animated Palettes", rom,
                        game_data) {}

gfx::PaletteGroup* OverworldAnimatedPalettePanel::GetPaletteGroup() {
  if (!game_data_)
    return nullptr;
  return game_data_->palette_groups.get_group("ow_animated");
}

const gfx::PaletteGroup* OverworldAnimatedPalettePanel::GetPaletteGroup()
    const {
  if (!game_data_)
    return nullptr;
  return const_cast<zelda3::GameData*>(game_data_)
      ->palette_groups.get_group("ow_animated");
}

const PaletteGroupMetadata& OverworldAnimatedPalettePanel::GetMetadata() const {
  return PopulateOverworldMetadata(
      metadata_, "ow_animated", "Overworld Animated Palettes",
      "Animated overlay palette (7 colors, transparent slot is implicit)",
      "Loaded by PaletteLoad_OWBG3 to CGRAM $00E2 (row 7, cols 1-7); "
      "extended slots resolve from the session layout.",
      "OW Anim", 7,
      gfx::palette_group_internal::OverworldPaletteKind::kAnimated,
      GetPaletteGroup(), rom_, game_data_);
}

// ========== Dungeon Main Palette Panel ==========

const PaletteGroupMetadata DungeonMainPalettePanel::metadata_ =
    DungeonMainPalettePanel::InitializeMetadata();

DungeonMainPalettePanel::DungeonMainPalettePanel(Rom* rom,
                                                 zelda3::GameData* game_data)
    : PaletteGroupPanel("dungeon_main", "Dungeon Main Palettes", rom,
                        game_data) {}

PaletteGroupMetadata DungeonMainPalettePanel::InitializeMetadata() {
  PaletteGroupMetadata metadata;
  metadata.group_name = "dungeon_main";
  metadata.display_name = "Dungeon Main Palettes";
  metadata.colors_per_palette = 90;
  metadata.colors_per_row = 15;

  // Dungeon palettes (0-19)
  const char* dungeon_names[] = {
      "Sewers",          "Hyrule Castle", "Eastern Palace",     "Desert Palace",
      "Agahnim's Tower", "Swamp Palace",  "Palace of Darkness", "Misery Mire",
      "Skull Woods",     "Ice Palace",    "Tower of Hera",      "Thieves' Town",
      "Turtle Rock",     "Ganon's Tower", "Generic 1",          "Generic 2",
      "Generic 3",       "Generic 4",     "Generic 5",          "Generic 6"};

  for (int i = 0; i < 20; i++) {
    PaletteMetadata pal;
    pal.palette_id = i;
    pal.name = dungeon_names[i];
    pal.description = absl::StrFormat("Dungeon palette %d", i);
    pal.rom_address = gfx::kDungeonMainPalettes + (i * (90 * 2));
    pal.vram_address = 0;
    pal.usage_notes =
        "90 colors = 6 CGRAM banks x 15 colors (transparent slot per bank is "
        "implicit).";
    metadata.palettes.push_back(pal);
  }

  return metadata;
}

gfx::PaletteGroup* DungeonMainPalettePanel::GetPaletteGroup() {
  if (!game_data_)
    return nullptr;
  return game_data_->palette_groups.get_group("dungeon_main");
}

const gfx::PaletteGroup* DungeonMainPalettePanel::GetPaletteGroup() const {
  if (!game_data_)
    return nullptr;
  return const_cast<zelda3::GameData*>(game_data_)
      ->palette_groups.get_group("dungeon_main");
}

// ========== Sprite Palette Panel ==========

const PaletteGroupMetadata SpritePalettePanel::metadata_ =
    SpritePalettePanel::InitializeMetadata();

SpritePalettePanel::SpritePalettePanel(Rom* rom, zelda3::GameData* game_data)
    : PaletteGroupPanel("global_sprites", "Sprite Palettes", rom, game_data) {}

PaletteGroupMetadata SpritePalettePanel::InitializeMetadata() {
  PaletteGroupMetadata metadata;
  metadata.group_name = "global_sprites";
  metadata.display_name = "Global Sprite Palettes";
  metadata.colors_per_palette =
      60;  // 4 sprite banks x 15 colors (transparent is implicit)
  metadata.colors_per_row = 15;  // Display as 4 rows of 15 to match ROM layout

  // 2 palette sets: Light World and Dark World
  const char* sprite_names[] = {"Global Sprites (Light World)",
                                "Global Sprites (Dark World)"};

  for (int i = 0; i < 2; i++) {
    PaletteMetadata pal;
    pal.palette_id = i;
    pal.name = sprite_names[i];
    pal.description =
        "60 colors = 4 sprite banks x 15 colors (transparent slots are "
        "implicit)";
    pal.rom_address =
        (i == 0) ? gfx::kGlobalSpritesLW : gfx::kGlobalSpritePalettesDW;
    pal.vram_address = 0;  // Palettes reside in PPU CGRAM (not VRAM)
    pal.usage_notes =
        "Loaded into CGRAM rows 9-12, cols 1-15 (row col0 is transparent).";
    metadata.palettes.push_back(pal);
  }

  return metadata;
}

gfx::PaletteGroup* SpritePalettePanel::GetPaletteGroup() {
  if (!game_data_)
    return nullptr;
  return game_data_->palette_groups.get_group("global_sprites");
}

const gfx::PaletteGroup* SpritePalettePanel::GetPaletteGroup() const {
  if (!game_data_)
    return nullptr;
  return const_cast<zelda3::GameData*>(game_data_)
      ->palette_groups.get_group("global_sprites");
}

void SpritePalettePanel::DrawCustomPanels() {
  SectionHeader("CGRAM Placement");
  ImGui::TextWrapped(
      "%s",
      tr("Global sprite palettes are stored in ROM as 4 banks of 15 colors "
         "(transparent is implicit) and loaded to PPU CGRAM rows 9-12, cols "
         "1-15."));
  ImGui::TextDisabled("%s", tr("Note: Palettes live in CGRAM, not VRAM."));
}

// ========== Equipment Palette Panel ==========

const PaletteGroupMetadata EquipmentPalettePanel::metadata_ =
    EquipmentPalettePanel::InitializeMetadata();

EquipmentPalettePanel::EquipmentPalettePanel(Rom* rom,
                                             zelda3::GameData* game_data)
    : PaletteGroupPanel("armors", "Equipment Palettes", rom, game_data) {}

PaletteGroupMetadata EquipmentPalettePanel::InitializeMetadata() {
  PaletteGroupMetadata metadata;
  metadata.group_name = "armors";
  metadata.display_name = "Equipment Palettes";
  metadata.colors_per_palette = 15;
  metadata.colors_per_row = 15;

  const char* armor_names[] = {"Green Mail", "Blue Mail", "Red Mail", "Bunny",
                               "Electrocuted"};

  for (int i = 0; i < 5; i++) {
    PaletteMetadata pal;
    pal.palette_id = i;
    pal.name = armor_names[i];
    pal.description = absl::StrFormat("Link appearance: %s", armor_names[i]);
    pal.rom_address = gfx::kArmorPalettes + (i * (15 * 2));
    pal.vram_address = 0;
    pal.usage_notes =
        "15 colors per set (transparent slot is implicit when loaded into "
        "CGRAM).";
    metadata.palettes.push_back(pal);
  }

  return metadata;
}

gfx::PaletteGroup* EquipmentPalettePanel::GetPaletteGroup() {
  if (!game_data_)
    return nullptr;
  return game_data_->palette_groups.get_group("armors");
}

const gfx::PaletteGroup* EquipmentPalettePanel::GetPaletteGroup() const {
  if (!game_data_)
    return nullptr;
  return const_cast<zelda3::GameData*>(game_data_)
      ->palette_groups.get_group("armors");
}

// ========== Sprites Aux1 Palette Panel ==========

const PaletteGroupMetadata SpritesAux1PalettePanel::metadata_ =
    SpritesAux1PalettePanel::InitializeMetadata();

SpritesAux1PalettePanel::SpritesAux1PalettePanel(Rom* rom,
                                                 zelda3::GameData* game_data)
    : PaletteGroupPanel("sprites_aux1", "Sprites Aux 1", rom, game_data) {}

PaletteGroupMetadata SpritesAux1PalettePanel::InitializeMetadata() {
  PaletteGroupMetadata metadata;
  metadata.group_name = "sprites_aux1";
  metadata.display_name = "Sprites Aux 1";
  metadata.colors_per_palette = 7;
  metadata.colors_per_row = 7;

  for (int i = 0; i < 12; i++) {
    PaletteMetadata pal;
    pal.palette_id = i;
    pal.name = absl::StrFormat("Sprites Aux1 %02d", i);
    pal.description =
        "Auxiliary sprite palette (7 colors, transparent is implicit)";
    pal.rom_address = 0xDD39E + (i * 14);  // 7 colors * 2 bytes
    pal.vram_address = 0;
    pal.usage_notes =
        "Loaded into CGRAM with an implicit transparent slot at index 0 of the "
        "bank.";
    metadata.palettes.push_back(pal);
  }

  return metadata;
}

gfx::PaletteGroup* SpritesAux1PalettePanel::GetPaletteGroup() {
  if (!game_data_)
    return nullptr;
  return game_data_->palette_groups.get_group("sprites_aux1");
}

const gfx::PaletteGroup* SpritesAux1PalettePanel::GetPaletteGroup() const {
  if (!game_data_)
    return nullptr;
  return const_cast<zelda3::GameData*>(game_data_)
      ->palette_groups.get_group("sprites_aux1");
}

// ========== Sprites Aux2 Palette Panel ==========

const PaletteGroupMetadata SpritesAux2PalettePanel::metadata_ =
    SpritesAux2PalettePanel::InitializeMetadata();

SpritesAux2PalettePanel::SpritesAux2PalettePanel(Rom* rom,
                                                 zelda3::GameData* game_data)
    : PaletteGroupPanel("sprites_aux2", "Sprites Aux 2", rom, game_data) {}

PaletteGroupMetadata SpritesAux2PalettePanel::InitializeMetadata() {
  PaletteGroupMetadata metadata;
  metadata.group_name = "sprites_aux2";
  metadata.display_name = "Sprites Aux 2";
  metadata.colors_per_palette = 7;
  metadata.colors_per_row = 7;

  for (int i = 0; i < 11; i++) {
    PaletteMetadata pal;
    pal.palette_id = i;
    pal.name = absl::StrFormat("Sprites Aux2 %02d", i);
    pal.description =
        "Auxiliary sprite palette (7 colors, transparent is implicit)";
    pal.rom_address = 0xDD446 + (i * 14);  // 7 colors * 2 bytes
    pal.vram_address = 0;
    pal.usage_notes =
        "Loaded into CGRAM with an implicit transparent slot at index 0 of the "
        "bank.";
    metadata.palettes.push_back(pal);
  }

  return metadata;
}

gfx::PaletteGroup* SpritesAux2PalettePanel::GetPaletteGroup() {
  if (!game_data_)
    return nullptr;
  return game_data_->palette_groups.get_group("sprites_aux2");
}

const gfx::PaletteGroup* SpritesAux2PalettePanel::GetPaletteGroup() const {
  if (!game_data_)
    return nullptr;
  return const_cast<zelda3::GameData*>(game_data_)
      ->palette_groups.get_group("sprites_aux2");
}

// ========== Sprites Aux3 Palette Panel ==========

const PaletteGroupMetadata SpritesAux3PalettePanel::metadata_ =
    SpritesAux3PalettePanel::InitializeMetadata();

SpritesAux3PalettePanel::SpritesAux3PalettePanel(Rom* rom,
                                                 zelda3::GameData* game_data)
    : PaletteGroupPanel("sprites_aux3", "Sprites Aux 3", rom, game_data) {}

PaletteGroupMetadata SpritesAux3PalettePanel::InitializeMetadata() {
  PaletteGroupMetadata metadata;
  metadata.group_name = "sprites_aux3";
  metadata.display_name = "Sprites Aux 3";
  metadata.colors_per_palette = 7;
  metadata.colors_per_row = 7;

  for (int i = 0; i < 24; i++) {
    PaletteMetadata pal;
    pal.palette_id = i;
    pal.name = absl::StrFormat("Sprites Aux3 %02d", i);
    pal.description =
        "Auxiliary sprite palette (7 colors, transparent is implicit)";
    pal.rom_address = 0xDD4E0 + (i * 14);  // 7 colors * 2 bytes
    pal.vram_address = 0;
    pal.usage_notes =
        "Loaded into CGRAM with an implicit transparent slot at index 0 of the "
        "bank.";
    metadata.palettes.push_back(pal);
  }

  return metadata;
}

gfx::PaletteGroup* SpritesAux3PalettePanel::GetPaletteGroup() {
  if (!game_data_)
    return nullptr;
  return game_data_->palette_groups.get_group("sprites_aux3");
}

const gfx::PaletteGroup* SpritesAux3PalettePanel::GetPaletteGroup() const {
  if (!game_data_)
    return nullptr;
  return const_cast<zelda3::GameData*>(game_data_)
      ->palette_groups.get_group("sprites_aux3");
}

// ========== HUD Palette Panel ==========

const PaletteGroupMetadata HudPalettePanel::metadata_ =
    HudPalettePanel::InitializeMetadata();

HudPalettePanel::HudPalettePanel(Rom* rom, zelda3::GameData* game_data)
    : PaletteGroupPanel("hud", "HUD Palettes", rom, game_data) {}

PaletteGroupMetadata HudPalettePanel::InitializeMetadata() {
  PaletteGroupMetadata metadata;
  metadata.group_name = "hud";
  metadata.display_name = "HUD Palettes";
  metadata.colors_per_palette = 32;
  metadata.colors_per_row = 16;

  const char* hud_names[] = {"HUD Main", "HUD Alternate"};
  for (int i = 0; i < 2; ++i) {
    PaletteMetadata pal;
    pal.palette_id = i;
    pal.name = hud_names[i];
    pal.description = "2bpp HUD & Menu palette bank (2 rows of 16 colors)";
    pal.rom_address = zelda3::PaletteAddress::kHud + (i * 32 * 2);
    pal.vram_address = 0;
    pal.usage_notes =
        "Loaded to CGRAM rows 0-1 (colors 0 and 16 are transparent slots).";
    metadata.palettes.push_back(pal);
  }
  return metadata;
}

gfx::PaletteGroup* HudPalettePanel::GetPaletteGroup() {
  return game_data_ ? game_data_->palette_groups.get_group("hud") : nullptr;
}

const gfx::PaletteGroup* HudPalettePanel::GetPaletteGroup() const {
  return game_data_ ? game_data_->palette_groups.get_group("hud") : nullptr;
}

// ========== Swords Palette Panel ==========

const PaletteGroupMetadata SwordsPalettePanel::metadata_ =
    SwordsPalettePanel::InitializeMetadata();

SwordsPalettePanel::SwordsPalettePanel(Rom* rom, zelda3::GameData* game_data)
    : PaletteGroupPanel("swords", "Sword Palettes", rom, game_data) {}

PaletteGroupMetadata SwordsPalettePanel::InitializeMetadata() {
  PaletteGroupMetadata metadata;
  metadata.group_name = "swords";
  metadata.display_name = "Sword Palettes";
  metadata.colors_per_palette = 3;
  metadata.colors_per_row = 3;

  const char* sword_names[] = {"Fighter Sword", "Master Sword",
                               "Tempered Sword", "Golden Sword"};
  for (int i = 0; i < 4; ++i) {
    PaletteMetadata pal;
    pal.palette_id = i;
    pal.name = sword_names[i];
    pal.description = absl::StrFormat("Sword blade colors: %s", sword_names[i]);
    pal.rom_address = zelda3::PaletteAddress::kSwords + (i * 3 * 2);
    pal.vram_address = 0;
    pal.usage_notes = "Loaded into OAM SP5 colors 9-11 ($01B2).";
    metadata.palettes.push_back(pal);
  }
  return metadata;
}

gfx::PaletteGroup* SwordsPalettePanel::GetPaletteGroup() {
  return game_data_ ? game_data_->palette_groups.get_group("swords") : nullptr;
}

const gfx::PaletteGroup* SwordsPalettePanel::GetPaletteGroup() const {
  return game_data_ ? game_data_->palette_groups.get_group("swords") : nullptr;
}

// ========== Shields Palette Panel ==========

const PaletteGroupMetadata ShieldsPalettePanel::metadata_ =
    ShieldsPalettePanel::InitializeMetadata();

ShieldsPalettePanel::ShieldsPalettePanel(Rom* rom, zelda3::GameData* game_data)
    : PaletteGroupPanel("shields", "Shield Palettes", rom, game_data) {}

PaletteGroupMetadata ShieldsPalettePanel::InitializeMetadata() {
  PaletteGroupMetadata metadata;
  metadata.group_name = "shields";
  metadata.display_name = "Shield Palettes";
  metadata.colors_per_palette = 4;
  metadata.colors_per_row = 4;

  const char* shield_names[] = {"Fighter Shield", "Fire Shield",
                                "Mirror Shield"};
  for (int i = 0; i < 3; ++i) {
    PaletteMetadata pal;
    pal.palette_id = i;
    pal.name = shield_names[i];
    pal.description = absl::StrFormat("Shield colors: %s", shield_names[i]);
    pal.rom_address = zelda3::PaletteAddress::kShields + (i * 4 * 2);
    pal.vram_address = 0;
    pal.usage_notes = "Loaded into OAM SP5 colors 12-15 ($01B8).";
    metadata.palettes.push_back(pal);
  }
  return metadata;
}

gfx::PaletteGroup* ShieldsPalettePanel::GetPaletteGroup() {
  return game_data_ ? game_data_->palette_groups.get_group("shields") : nullptr;
}

const gfx::PaletteGroup* ShieldsPalettePanel::GetPaletteGroup() const {
  return game_data_ ? game_data_->palette_groups.get_group("shields") : nullptr;
}

// ========== Grass Palette Panel ==========

const PaletteGroupMetadata GrassPalettePanel::metadata_ =
    GrassPalettePanel::InitializeMetadata();

GrassPalettePanel::GrassPalettePanel(Rom* rom, zelda3::GameData* game_data)
    : PaletteGroupPanel("grass", "Grass Palettes", rom, game_data) {}

PaletteGroupMetadata GrassPalettePanel::InitializeMetadata() {
  PaletteGroupMetadata metadata;
  metadata.group_name = "grass";
  metadata.display_name = "Grass Palettes";
  metadata.colors_per_palette = 3;
  metadata.colors_per_row = 3;

  PaletteMetadata pal;
  pal.palette_id = 0;
  pal.name = "Grass Colors (LW / DW / Special)";
  pal.description =
      "Hardcoded overworld grass colors (0=LW, 1=DW, 2=Special World)";
  pal.rom_address = zelda3::PaletteAddress::kGrassLW;
  pal.vram_address = 0;
  pal.usage_notes = "Single-color entries stored at $5FEA9, $5FEB3, $75640.";
  metadata.palettes.push_back(pal);
  return metadata;
}

gfx::PaletteGroup* GrassPalettePanel::GetPaletteGroup() {
  return game_data_ ? game_data_->palette_groups.get_group("grass") : nullptr;
}

const gfx::PaletteGroup* GrassPalettePanel::GetPaletteGroup() const {
  return game_data_ ? game_data_->palette_groups.get_group("grass") : nullptr;
}

// ========== 3D Object Palette Panel ==========

const PaletteGroupMetadata Object3DPalettePanel::metadata_ =
    Object3DPalettePanel::InitializeMetadata();

Object3DPalettePanel::Object3DPalettePanel(Rom* rom,
                                           zelda3::GameData* game_data)
    : PaletteGroupPanel("3d_object", "3D Object Palettes", rom, game_data) {}

PaletteGroupMetadata Object3DPalettePanel::InitializeMetadata() {
  PaletteGroupMetadata metadata;
  metadata.group_name = "3d_object";
  metadata.display_name = "3D Object Palettes";
  metadata.colors_per_palette = 8;
  metadata.colors_per_row = 8;

  const char* names[] = {"Triforce", "Crystal"};
  const uint32_t addrs[] = {zelda3::PaletteAddress::kTriforce,
                            zelda3::PaletteAddress::kCrystal};
  for (int i = 0; i < 2; ++i) {
    PaletteMetadata pal;
    pal.palette_id = i;
    pal.name = names[i];
    pal.description = absl::StrFormat("3D object palette: %s", names[i]);
    pal.rom_address = addrs[i];
    pal.vram_address = 0;
    pal.usage_notes = "Used for rotating 3D polyhedral title/ending objects.";
    metadata.palettes.push_back(pal);
  }
  return metadata;
}

gfx::PaletteGroup* Object3DPalettePanel::GetPaletteGroup() {
  return game_data_ ? game_data_->palette_groups.get_group("3d_object")
                    : nullptr;
}

const gfx::PaletteGroup* Object3DPalettePanel::GetPaletteGroup() const {
  return game_data_ ? game_data_->palette_groups.get_group("3d_object")
                    : nullptr;
}

// ========== Overworld Mini-Map Palette Panel ==========

const PaletteGroupMetadata OverworldMiniMapPalettePanel::metadata_ =
    OverworldMiniMapPalettePanel::InitializeMetadata();

OverworldMiniMapPalettePanel::OverworldMiniMapPalettePanel(
    Rom* rom, zelda3::GameData* game_data)
    : PaletteGroupPanel("ow_mini_map", "Overworld Mini Map", rom, game_data) {}

PaletteGroupMetadata OverworldMiniMapPalettePanel::InitializeMetadata() {
  PaletteGroupMetadata metadata;
  metadata.group_name = "ow_mini_map";
  metadata.display_name = "Overworld Mini Map";
  metadata.colors_per_palette = 128;
  metadata.colors_per_row = 16;

  const char* map_names[] = {"Light World Mini-Map", "Dark World Mini-Map"};
  for (int i = 0; i < 2; ++i) {
    PaletteMetadata pal;
    pal.palette_id = i;
    pal.name = map_names[i];
    pal.description = "128 colors (8 CGRAM rows of 16 colors)";
    pal.rom_address = zelda3::PaletteAddress::kOverworldMiniMap + (i * 256);
    pal.vram_address = 0;
    pal.usage_notes = "Used on the world map screen.";
    metadata.palettes.push_back(pal);
  }
  return metadata;
}

gfx::PaletteGroup* OverworldMiniMapPalettePanel::GetPaletteGroup() {
  return game_data_ ? game_data_->palette_groups.get_group("ow_mini_map")
                    : nullptr;
}

const gfx::PaletteGroup* OverworldMiniMapPalettePanel::GetPaletteGroup() const {
  return game_data_ ? game_data_->palette_groups.get_group("ow_mini_map")
                    : nullptr;
}

}  // namespace editor
}  // namespace yaze
