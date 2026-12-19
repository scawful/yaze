#include "app/editor/code/memory_editor.h"
#include "util/i18n/tr.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>

#include "absl/strings/ascii.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "app/editor/shell/feedback/toast_manager.h"
#include "app/gui/core/font_roles.h"
#include "app/gui/core/icons.h"
#include "app/gui/core/layout_helpers.h"
#include "app/gui/core/platform_keys.h"
#include "app/gui/core/style.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/ui_config.h"
#include "app/gui/core/ui_helpers.h"
#include "imgui/imgui.h"
#include "util/file_util.h"

namespace yaze {
namespace editor {
namespace {

int HexDigitValue(char ch) {
  if (ch >= '0' && ch <= '9') {
    return ch - '0';
  }
  if (ch >= 'a' && ch <= 'f') {
    return 10 + (ch - 'a');
  }
  if (ch >= 'A' && ch <= 'F') {
    return 10 + (ch - 'A');
  }
  return -1;
}

std::optional<uint32_t> ParseHexAddress(std::string_view raw) {
  std::string_view text = absl::StripAsciiWhitespace(raw);
  if (text.empty()) {
    return std::nullopt;
  }
  if (text.front() == '$') {
    text.remove_prefix(1);
  } else if (text.size() >= 2 && text[0] == '0' &&
             (text[1] == 'x' || text[1] == 'X')) {
    text.remove_prefix(2);
  }
  if (text.empty() || text.size() > 8) {
    return std::nullopt;
  }
  uint32_t value = 0;
  for (char ch : text) {
    const int nibble = HexDigitValue(ch);
    if (nibble < 0) {
      return std::nullopt;
    }
    value = (value << 4) | static_cast<uint32_t>(nibble);
  }
  return value;
}

}  // namespace

absl::StatusOr<std::vector<uint8_t>> ParseHexBytePattern(
    std::string_view query) {
  std::string digits;
  digits.reserve(query.size());
  for (size_t i = 0; i < query.size(); ++i) {
    const char ch = query[i];
    if (std::isspace(static_cast<unsigned char>(ch)) || ch == ',' ||
        ch == '$' || ch == '-' || ch == ':') {
      continue;
    }
    if (ch == '0' && i + 1 < query.size() &&
        (query[i + 1] == 'x' || query[i + 1] == 'X')) {
      ++i;
      continue;
    }
    if (HexDigitValue(ch) < 0) {
      return absl::InvalidArgumentError(
          absl::StrFormat("Invalid hex character '%c' in pattern", ch));
    }
    digits.push_back(ch);
  }
  if (digits.empty()) {
    return absl::InvalidArgumentError("Enter one or more hex bytes to search");
  }
  if ((digits.size() % 2) != 0) {
    return absl::InvalidArgumentError(
        "Hex byte pattern must have an even number of hex digits");
  }
  std::vector<uint8_t> bytes;
  bytes.reserve(digits.size() / 2);
  for (size_t i = 0; i < digits.size(); i += 2) {
    const uint8_t hi = static_cast<uint8_t>(HexDigitValue(digits[i]));
    const uint8_t lo = static_cast<uint8_t>(HexDigitValue(digits[i + 1]));
    bytes.push_back(static_cast<uint8_t>((hi << 4) | lo));
  }
  return bytes;
}

std::optional<size_t> FindPatternInBuffer(const uint8_t* data, size_t size,
                                          const std::vector<uint8_t>& needle,
                                          size_t start_offset, bool forward,
                                          bool wrap) {
  if (!data || needle.empty() || needle.size() > size) {
    return std::nullopt;
  }
  const size_t max_start = size - needle.size();
  auto matches_at = [&](size_t pos) {
    return std::equal(needle.begin(), needle.end(), data + pos);
  };

  if (forward) {
    const size_t first = std::min(start_offset, size);
    for (size_t pos = first; pos <= max_start; ++pos) {
      if (matches_at(pos)) {
        return pos;
      }
    }
    if (wrap && first > 0) {
      const size_t limit = std::min(first - 1, max_start);
      for (size_t pos = 0; pos <= limit; ++pos) {
        if (matches_at(pos)) {
          return pos;
        }
      }
    }
    return std::nullopt;
  }

  const size_t first = std::min(start_offset, max_start);
  for (size_t pos = first + 1; pos > 0; --pos) {
    if (matches_at(pos - 1)) {
      return pos - 1;
    }
  }
  if (wrap && first < max_start) {
    for (size_t pos = max_start + 1; pos > first + 1; --pos) {
      if (matches_at(pos - 1)) {
        return pos - 1;
      }
    }
  }
  return std::nullopt;
}

std::optional<size_t> FindAsciiInBuffer(const uint8_t* data, size_t size,
                                        std::string_view needle,
                                        size_t start_offset,
                                        bool case_sensitive, bool forward,
                                        bool wrap) {
  if (!data || needle.empty() || needle.size() > size) {
    return std::nullopt;
  }
  const size_t max_start = size - needle.size();
  auto matches_at = [&](size_t pos) {
    for (size_t i = 0; i < needle.size(); ++i) {
      unsigned char a = data[pos + i];
      unsigned char b = static_cast<unsigned char>(needle[i]);
      if (!case_sensitive) {
        a = static_cast<unsigned char>(std::tolower(a));
        b = static_cast<unsigned char>(std::tolower(b));
      }
      if (a != b) {
        return false;
      }
    }
    return true;
  };

  if (forward) {
    const size_t first = std::min(start_offset, size);
    for (size_t pos = first; pos <= max_start; ++pos) {
      if (matches_at(pos)) {
        return pos;
      }
    }
    if (wrap && first > 0) {
      const size_t limit = std::min(first - 1, max_start);
      for (size_t pos = 0; pos <= limit; ++pos) {
        if (matches_at(pos)) {
          return pos;
        }
      }
    }
    return std::nullopt;
  }

  const size_t first = std::min(start_offset, max_start);
  for (size_t pos = first + 1; pos > 0; --pos) {
    if (matches_at(pos - 1)) {
      return pos - 1;
    }
  }
  if (wrap && first < max_start) {
    for (size_t pos = max_start + 1; pos > first + 1; --pos) {
      if (matches_at(pos - 1)) {
        return pos - 1;
      }
    }
  }
  return std::nullopt;
}

absl::Status MemoryEditor::Find() {
  open_search_popup_ = true;
  return absl::OkStatus();
}

absl::Status MemoryEditor::Update() {
  if (!active_) {
    return absl::OkStatus();
  }

  ImGui::Begin("Hex Editor", &active_);
  if (!rom_ || !rom_->is_loaded()) {
    ImGui::TextDisabled("%s", tr("No ROM loaded"));
    ImGui::End();
    return absl::OkStatus();
  }

  if (ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) &&
      !ImGui::IsPopupOpen(
          "", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel)) {
    const ImGuiIO& io = ImGui::GetIO();
    const bool primary_mod = (io.KeyCtrl || io.KeySuper) && !io.KeyAlt;
    if (primary_mod && ImGui::IsKeyPressed(ImGuiKey_F, false)) {
      (void)Find();
    } else if ((primary_mod && ImGui::IsKeyPressed(ImGuiKey_G, false)) ||
               (!io.KeyAlt && ImGui::IsKeyPressed(ImGuiKey_F3, false))) {
      if (search_query_[0] == '\0') {
        (void)Find();
      } else {
        (void)Search(search_query_, search_ascii_mode_, !io.KeyShift,
                     search_case_sensitive_);
      }
    } else if (primary_mod && ImGui::IsKeyPressed(ImGuiKey_L, false)) {
      jump_error_.clear();
      ImGui::OpenPopup("JumpToAddress");
    }
  }

  DrawToolbar();
  if (ImGui::Button(tr("Compare Rom"))) {
    LoadComparisonRom(util::FileDialogWrapper::ShowOpenFileDialog());
  }
  if (!compare_status_.empty()) {
    ImGui::SameLine();
    const char* icon =
        compare_status_is_error_ ? ICON_MD_ERROR_OUTLINE : ICON_MD_CHECK_CIRCLE;
    const ImVec4 color = compare_status_is_error_ ? gui::GetErrorColor()
                                                  : gui::GetSuccessColor();
    gui::StyleColorGuard status_guard(ImGuiCol_Text, color);
    ImGui::Text("%s %s", icon, compare_status_.c_str());
  }

  {
    gui::ScopedTabularFont tabular;
    gui::InputHex("SNES to PC", &convert_address_, 6, 200.f);
    SameLine();
    Text("0x%06X", SnesToPc(static_cast<uint32_t>(convert_address_)));
  }

  BEGIN_TABLE("Memory Comparison", 2, ImGuiTableFlags_Resizable);
  SETUP_COLUMN("Source")
  SETUP_COLUMN("Dest")

  NEXT_COLUMN()
  Text("%s", rom()->filename().data());
  memory_widget_.DrawContents(rom()->mutable_data(), rom()->size());

  NEXT_COLUMN()
  if (show_compare_rom_ && comparison_rom_.is_loaded()) {
    comparison_widget_.SetComparisonData(rom()->data());
    ImGui::BeginGroup();
    ImGui::BeginChild("Comparison ROM");
    Text("%s", comparison_rom_.filename().data());
    comparison_widget_.DrawContents(comparison_rom_.mutable_data(),
                                    comparison_rom_.size());
    ImGui::EndChild();
    ImGui::EndGroup();
  }
  END_TABLE()

  ImGui::End();

  return absl::OkStatus();
}

bool MemoryEditor::LoadComparisonRom(const std::string& path) {
  // A cancelled file dialog returns an empty path; keep the current comparison.
  if (path.empty()) {
    return false;
  }
  const absl::Status status = comparison_rom_.LoadFromFile(path);
  if (!status.ok()) {
    PRINT_IF_ERROR(status);
    compare_status_ =
        absl::StrCat("Failed to load comparison ROM: ", status.message());
    compare_status_is_error_ = true;
    if (dependencies_.toast_manager) {
      dependencies_.toast_manager->Show(compare_status_, ToastType::kError);
    }
    return false;
  }
  show_compare_rom_ = true;
  compare_status_ = absl::StrCat("Comparing with ",
                                 util::GetFileName(comparison_rom_.filename()));
  compare_status_is_error_ = false;
  if (dependencies_.toast_manager) {
    dependencies_.toast_manager->Show(compare_status_, ToastType::kSuccess);
  }
  return true;
}

std::optional<size_t> MemoryEditor::Search(std::string_view query,
                                           bool ascii_mode, bool forward,
                                           bool case_sensitive) {
  if (!rom_ || !rom_->is_loaded() || rom_->size() == 0) {
    search_status_ = "Load a ROM before searching";
    search_status_is_error_ = true;
    return std::nullopt;
  }

  if (query != last_search_query_ || ascii_mode != last_search_was_ascii_) {
    last_search_match_.reset();
    last_search_query_ = std::string(query);
    last_search_was_ascii_ = ascii_mode;
  }

  size_t start_offset = 0;
  if (last_search_match_.has_value()) {
    if (forward) {
      start_offset = *last_search_match_ + 1;
      if (start_offset >= rom_->size()) {
        start_offset = 0;
      }
    } else {
      start_offset = *last_search_match_ > 0 ? (*last_search_match_ - 1)
                                             : (rom_->size() - 1);
    }
  } else {
    start_offset = std::min<size_t>(current_address_, rom_->size() - 1);
  }

  std::optional<size_t> match;
  size_t match_len = 0;
  if (ascii_mode) {
    if (query.empty()) {
      search_status_ = "Enter ASCII text to search";
      search_status_is_error_ = true;
      return std::nullopt;
    }
    match = FindAsciiInBuffer(rom_->data(), rom_->size(), query, start_offset,
                              case_sensitive, forward, /*wrap=*/true);
    match_len = query.size();
  } else {
    auto bytes_or = ParseHexBytePattern(query);
    if (!bytes_or.ok()) {
      search_status_ = std::string(bytes_or.status().message());
      search_status_is_error_ = true;
      return std::nullopt;
    }
    match = FindPatternInBuffer(rom_->data(), rom_->size(), *bytes_or,
                                start_offset, forward, /*wrap=*/true);
    match_len = bytes_or->size();
  }

  if (!match.has_value()) {
    last_search_match_.reset();
    last_search_length_ = 0;
    search_status_ = "No matches found in ROM";
    search_status_is_error_ = true;
    return std::nullopt;
  }

  last_search_match_ = *match;
  last_search_length_ = match_len;
  current_address_ = static_cast<uint32_t>(*match);
  memory_widget_.GotoAddrAndHighlight(*match, *match + match_len);
  search_status_ =
      absl::StrFormat("Match at 0x%06X (%zu %s)", current_address_, match_len,
                      match_len == 1 ? "byte" : "bytes");
  search_status_is_error_ = false;
  return match;
}

void MemoryEditor::DrawToolbar() {
  // Gentle compaction only; preserve theme ItemSpacing.x for SameLine() gaps.
  {
    const ImGuiStyle& style = ImGui::GetStyle();
    gui::StyleVarGuard toolbar_vars(
        {{ImGuiStyleVar_FramePadding,
          ImVec2(std::max(4.0f, style.FramePadding.x),
                 std::max(3.0f, style.FramePadding.y - 1.0f))},
         {ImGuiStyleVar_ItemSpacing,
          ImVec2(std::max(4.0f, style.ItemSpacing.x),
                 std::max(3.0f, style.ItemSpacing.y - 1.0f))}});

    if (ImGui::Button(ICON_MD_LOCATION_SEARCHING " Jump")) {
      jump_error_.clear();
      ImGui::OpenPopup("JumpToAddress");
    }
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip("Jump to specific address (%s+L)",
                        gui::GetCtrlDisplayName());
    }

    ImGui::SameLine();
    if (ImGui::Button(ICON_MD_SEARCH " Search")) {
      open_search_popup_ = true;
    }
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip(
          "Search ROM for hex byte patterns or ASCII text (%s+F, %s+G next)",
          gui::GetCtrlDisplayName(), gui::GetCtrlDisplayName());
    }

    ImGui::SameLine();
    if (ImGui::Button(ICON_MD_BOOKMARK " Bookmarks")) {
      confirm_clear_bookmarks_ = false;
      ImGui::OpenPopup("Bookmarks");
    }
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip(tr("Manage address bookmarks"));
    }

    ImGui::SameLine();
    ImGui::Text(ICON_MD_MORE_VERT);
    ImGui::SameLine();

    // Show current address using tabular digits.
    if (current_address_ != 0) {
      gui::ScopedTabularFont tabular;
      ImGui::TextColored(gui::GetInfoColor(), ICON_MD_LOCATION_ON " 0x%06X",
                         current_address_);
    }
  }

  ImGui::Separator();

  if (open_search_popup_) {
    open_search_popup_ = false;
    ImGui::OpenPopup("SearchMemory");
  }
  DrawJumpToAddressPopup();
  DrawSearchPopup();
  DrawBookmarksPopup();
}

void MemoryEditor::DrawJumpToAddressPopup() {
  if (ImGui::BeginPopupModal("JumpToAddress", nullptr,
                             ImGuiWindowFlags_AlwaysAutoResize)) {
    ImGui::TextColored(gui::GetInfoColor(),
                       ICON_MD_LOCATION_SEARCHING " Jump to Address");
    ImGui::Separator();
    ImGui::Spacing();

    auto try_jump = [&]() {
      const auto parsed = ParseHexAddress(jump_address_);
      if (!parsed.has_value()) {
        jump_error_ = "Enter a valid hexadecimal address (e.g. 0x1C800)";
        return false;
      }
      if (rom_ && rom_->is_loaded() && *parsed >= rom_->size()) {
        jump_error_ =
            absl::StrFormat("Address 0x%06X exceeds ROM size 0x%06X", *parsed,
                            static_cast<uint32_t>(rom_->size()));
        return false;
      }
      jump_error_.clear();
      current_address_ = *parsed;
      memory_widget_.GotoAddrAndHighlight(*parsed, *parsed + 1);
      return true;
    };

    {
      gui::ScopedTabularFont tabular;
      if (ImGui::IsWindowAppearing()) {
        ImGui::SetKeyboardFocusHere();
      }
      ImGui::SetNextItemWidth(gui::ScaledPx(200));
      if (ImGui::InputText("##jump_addr", jump_address_,
                           IM_ARRAYSIZE(jump_address_),
                           ImGuiInputTextFlags_EnterReturnsTrue)) {
        if (try_jump()) {
          ImGui::CloseCurrentPopup();
        }
      }
    }
    ImGui::TextDisabled(tr("Format: 0x1C800, $1C800, or 1C800"));
    if (!jump_error_.empty()) {
      gui::ColoredTextF(gui::GetErrorColor(), "%s %s", ICON_MD_ERROR_OUTLINE,
                        jump_error_.c_str());
    }

    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();

    if (ImGui::Button(ICON_MD_CHECK " Go", ImVec2(120, 0))) {
      if (try_jump()) {
        ImGui::CloseCurrentPopup();
      }
    }
    ImGui::SameLine();
    if (ImGui::Button(ICON_MD_CANCEL " Cancel", ImVec2(120, 0)) ||
        ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
      jump_error_.clear();
      ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
  }
}

void MemoryEditor::DrawSearchPopup() {
  if (ImGui::BeginPopupModal("SearchMemory", nullptr,
                             ImGuiWindowFlags_AlwaysAutoResize)) {
    ImGui::TextColored(gui::GetInfoColor(),
                       ICON_MD_SEARCH " Search ROM Memory");
    ImGui::Separator();
    ImGui::Spacing();

    int mode = search_ascii_mode_ ? 1 : 0;
    if (ImGui::RadioButton(tr("Hex Bytes"), &mode, 0)) {
      search_ascii_mode_ = false;
      last_search_match_.reset();
    }
    ImGui::SameLine();
    if (ImGui::RadioButton(tr("ASCII Text"), &mode, 1)) {
      search_ascii_mode_ = true;
      last_search_match_.reset();
    }
    if (search_ascii_mode_) {
      ImGui::SameLine();
      ImGui::Checkbox(tr("Match case"), &search_case_sensitive_);
    }

    {
      gui::ScopedTabularFont tabular;
      if (ImGui::IsWindowAppearing()) {
        ImGui::SetKeyboardFocusHere();
      }
      ImGui::SetNextItemWidth(gui::ScaledPx(280));
      const bool enter = ImGui::InputTextWithHint(
          "##search_pattern",
          search_ascii_mode_ ? tr("ASCII string (e.g. ZELDA)")
                             : tr("Hex bytes (e.g. A9 01 8D or A9018D)"),
          search_query_, IM_ARRAYSIZE(search_query_),
          ImGuiInputTextFlags_EnterReturnsTrue);
      if (ImGui::IsItemEdited()) {
        last_search_match_.reset();
      }
      if (enter) {
        (void)Search(search_query_, search_ascii_mode_, /*forward=*/true,
                     search_case_sensitive_);
      }
    }

    if (!search_status_.empty()) {
      const char* icon = search_status_is_error_ ? ICON_MD_ERROR_OUTLINE
                                                 : ICON_MD_CHECK_CIRCLE;
      const ImVec4 color = search_status_is_error_ ? gui::GetErrorColor()
                                                   : gui::GetSuccessColor();
      gui::ScopedTabularFont tabular;
      gui::StyleColorGuard status_guard(ImGuiCol_Text, color);
      ImGui::Text("%s %s", icon, search_status_.c_str());
    }

    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();

    if (ImGui::Button(ICON_MD_KEYBOARD_ARROW_UP " Prev", ImVec2(100, 0))) {
      (void)Search(search_query_, search_ascii_mode_, /*forward=*/false,
                   search_case_sensitive_);
    }
    ImGui::SameLine();
    if (ImGui::Button(ICON_MD_KEYBOARD_ARROW_DOWN " Next", ImVec2(100, 0))) {
      (void)Search(search_query_, search_ascii_mode_, /*forward=*/true,
                   search_case_sensitive_);
    }
    ImGui::SameLine();
    if (ImGui::Button(ICON_MD_CLOSE " Close", ImVec2(90, 0)) ||
        ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
      ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
  }
}

void MemoryEditor::DrawBookmarksPopup() {
  if (ImGui::BeginPopupModal("Bookmarks", nullptr,
                             ImGuiWindowFlags_AlwaysAutoResize)) {
    ImGui::TextColored(gui::GetWarningColor(),
                       ICON_MD_BOOKMARK " Memory Bookmarks");
    ImGui::Separator();
    ImGui::Spacing();

    if (bookmarks_.empty()) {
      ImGui::TextDisabled(ICON_MD_INFO " No bookmarks yet");
      ImGui::Spacing();
      ImGui::Separator();
      ImGui::Spacing();

      if (ImGui::Button(ICON_MD_ADD " Add Current Address", ImVec2(250, 0))) {
        Bookmark new_bookmark;
        new_bookmark.address = current_address_;
        new_bookmark.name =
            absl::StrFormat("Bookmark %zu", bookmarks_.size() + 1);
        new_bookmark.description = "User-defined bookmark";
        bookmarks_.push_back(new_bookmark);
      }
    } else {
      // Bookmarks table
      ImGui::BeginChild("##bookmarks_list", ImVec2(0, 300),
                        ImGuiChildFlags_Borders);
      if (ImGui::BeginTable("##bookmarks_table", 3,
                            ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg |
                                ImGuiTableFlags_Resizable)) {
        ImGui::TableSetupColumn("Name", ImGuiTableColumnFlags_WidthFixed,
                                gui::ScaledPx(150));
        ImGui::TableSetupColumn("Address", ImGuiTableColumnFlags_WidthFixed,
                                100);
        ImGui::TableSetupColumn("Description",
                                ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableHeadersRow();

        for (size_t i = 0; i < bookmarks_.size(); ++i) {
          const auto& bm = bookmarks_[i];
          gui::IdScope bookmark_scope(static_cast<int>(i));

          ImGui::TableNextRow();
          ImGui::TableNextColumn();
          if (ImGui::Selectable(bm.name.c_str(), false,
                                ImGuiSelectableFlags_SpanAllColumns)) {
            current_address_ = bm.address;
            memory_widget_.GotoAddrAndHighlight(bm.address, bm.address + 1);
            ImGui::CloseCurrentPopup();
          }

          ImGui::TableNextColumn();
          {
            gui::ScopedTabularFont tabular;
            ImGui::TextColored(gui::GetInfoColor(), tr("0x%06X"), bm.address);
          }

          ImGui::TableNextColumn();
          ImGui::TextDisabled("%s", bm.description.c_str());
        }
        ImGui::EndTable();
      }
      ImGui::EndChild();

      ImGui::Spacing();
      if (ImGui::Button(ICON_MD_ADD " Add Bookmark", ImVec2(150, 0))) {
        Bookmark new_bookmark;
        new_bookmark.address = current_address_;
        new_bookmark.name =
            absl::StrFormat("Bookmark %zu", bookmarks_.size() + 1);
        new_bookmark.description = "User-defined bookmark";
        bookmarks_.push_back(new_bookmark);
        confirm_clear_bookmarks_ = false;
      }
      ImGui::SameLine();
      if (!confirm_clear_bookmarks_) {
        if (ImGui::Button(ICON_MD_CLEAR_ALL " Clear All", ImVec2(150, 0))) {
          confirm_clear_bookmarks_ = true;
        }
      } else {
        if (gui::ColoredButton(ICON_MD_WARNING " Confirm Clear",
                               gui::ButtonType::Warning, ImVec2(150, 0))) {
          bookmarks_.clear();
          confirm_clear_bookmarks_ = false;
        }
        ImGui::SameLine();
        if (ImGui::Button(tr("Cancel"), ImVec2(80, 0))) {
          confirm_clear_bookmarks_ = false;
        }
      }
    }

    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();

    if (ImGui::Button(ICON_MD_CLOSE " Close", ImVec2(250, 0))) {
      ImGui::CloseCurrentPopup();
    }

    ImGui::EndPopup();
  }
}

}  // namespace editor
}  // namespace yaze
