#include "app/emu/debug/disassembly_viewer.h"

#include <algorithm>
#include <string>
#include <vector>

#include "absl/strings/str_format.h"
#include "app/gui/core/font_roles.h"
#include "app/gui/core/icons.h"
#include "app/gui/core/style.h"
#include "app/gui/core/style_guard.h"
#include "imgui/imgui.h"

namespace yaze {
namespace emu {
namespace debug {

namespace {

// Color scheme for retro hacker aesthetic
constexpr ImVec4 kColorAddress(0.4f, 0.8f, 1.0f, 1.0f);  // Cyan for addresses
constexpr ImVec4 kColorOpcode(0.8f, 0.8f, 0.8f,
                              1.0f);  // Light gray for opcodes
constexpr ImVec4 kColorMnemonic(1.0f, 0.8f, 0.2f, 1.0f);  // Gold for mnemonics
constexpr ImVec4 kColorOperand(0.6f, 1.0f, 0.6f,
                               1.0f);  // Light green for operands
constexpr ImVec4 kColorComment(0.5f, 0.5f, 0.5f, 1.0f);    // Gray for comments
constexpr ImVec4 kColorCurrentPC(1.0f, 0.3f, 0.3f, 1.0f);  // Red for current PC
constexpr ImVec4 kColorBreakpoint(1.0f, 0.0f, 0.0f,
                                  1.0f);  // Bright red for breakpoints
constexpr ImVec4 kColorHotPath(1.0f, 0.6f, 0.0f, 1.0f);  // Orange for hot paths

ImVec4 GetAddressColor(const DisassemblyEntry& entry) {
  if (entry.is_current_pc) {
    return kColorCurrentPC;
  }
  if (entry.is_breakpoint) {
    return kColorBreakpoint;
  }
  return kColorAddress;
}

ImVec4 GetMnemonicColor(const DisassemblyEntry& entry) {
  // Color-code by instruction type
  const std::string& mnemonic = entry.mnemonic;

  // Branches and jumps
  if (mnemonic.find('B') == 0 || mnemonic == "JMP" || mnemonic == "JSR" ||
      mnemonic == "RTL" || mnemonic == "RTS" || mnemonic == "RTI") {
    return ImVec4(0.8f, 0.4f, 1.0f, 1.0f);  // Purple for control flow
  }

  // Loads
  if (mnemonic.find("LD") == 0) {
    return ImVec4(0.4f, 1.0f, 0.4f, 1.0f);  // Green for loads
  }

  // Stores
  if (mnemonic.find("ST") == 0) {
    return ImVec4(1.0f, 0.6f, 0.4f, 1.0f);  // Orange for stores
  }

  return kColorMnemonic;
}

}  // namespace

void DisassemblyViewer::Render(uint32_t current_pc,
                               const std::vector<uint32_t>& breakpoints) {
  // Update current PC and breakpoint flags
  for (auto& [addr, entry] : instructions_) {
    entry.is_current_pc = (addr == current_pc);
    entry.is_breakpoint = std::find(breakpoints.begin(), breakpoints.end(),
                                    addr) != breakpoints.end();
  }

  RenderToolbar();
  RenderSearchBar();
  RenderDisassemblyTable(current_pc, breakpoints);
}

void DisassemblyViewer::RenderToolbar() {
  if (ImGui::BeginTable("##DisasmToolbar", 6, ImGuiTableFlags_None)) {
    ImGui::TableNextColumn();
    if (ImGui::Button(ICON_MD_CLEAR_ALL " Clear")) {
      Clear();
    }
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip("Clear all recorded instructions");
    }

    ImGui::TableNextColumn();
    if (ImGui::Button(ICON_MD_SAVE " Export")) {
      // TODO: Open file dialog and export
      ExportToFile("disassembly.asm");
    }
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip("Export disassembly to file");
    }

    ImGui::TableNextColumn();
    if (ImGui::Checkbox("Auto-scroll", &auto_scroll_)) {
      // Toggle auto-scroll
    }
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip("Auto-scroll to current PC");
    }

    ImGui::TableNextColumn();
    if (ImGui::Checkbox("Exec Count", &show_execution_counts_)) {
      // Toggle execution count display
    }
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip("Show execution counts");
    }

    ImGui::TableNextColumn();
    if (ImGui::Checkbox("Hex Dump", &show_hex_dump_)) {
      // Toggle hex dump display
    }
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip("Show hex dump of instruction bytes");
    }

    ImGui::TableNextColumn();
    ImGui::Text(ICON_MD_MEMORY " %zu instructions", instructions_.size());

    ImGui::EndTable();
  }

  ImGui::Separator();
}

void DisassemblyViewer::RenderSearchBar() {
  ImGui::PushItemWidth(-1.0f);
  if (ImGui::InputTextWithHint("##DisasmSearch",
                               ICON_MD_SEARCH
                               " Search (address, mnemonic, operand)...",
                               search_filter_, IM_ARRAYSIZE(search_filter_))) {
    // Search filter updated
  }
  ImGui::PopItemWidth();
}

void DisassemblyViewer::RenderDisassemblyTable(
    uint32_t current_pc, const std::vector<uint32_t>& breakpoints) {
  (void)breakpoints;
  // Addresses, hex bytes and operands line up only in a fixed-width font.
  gui::FontScope mono_font(gui::GetMonoFont());
  // Table flags for professional disassembly view
  ImGuiTableFlags flags = ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg |
                          ImGuiTableFlags_ScrollY | ImGuiTableFlags_Resizable |
                          ImGuiTableFlags_Sortable |
                          ImGuiTableFlags_Reorderable |
                          ImGuiTableFlags_Hideable;

  // Calculate column count based on optional columns
  int column_count = 4;  // BP, Address, Mnemonic, Operand (always shown)
  if (show_hex_dump_)
    column_count++;
  if (show_execution_counts_)
    column_count++;

  if (!ImGui::BeginTable("##DisasmTable", column_count, flags,
                         ImVec2(0.0f, 0.0f))) {
    return;
  }

  // Setup columns
  ImGui::TableSetupColumn(ICON_MD_CIRCLE, ImGuiTableColumnFlags_WidthFixed,
                          25.0f);  // Breakpoint indicator
  ImGui::TableSetupColumn("Address", ImGuiTableColumnFlags_WidthFixed, 80.0f);
  if (show_hex_dump_) {
    ImGui::TableSetupColumn("Hex", ImGuiTableColumnFlags_WidthFixed, 100.0f);
  }
  ImGui::TableSetupColumn("Mnemonic", ImGuiTableColumnFlags_WidthFixed, 80.0f);
  ImGui::TableSetupColumn("Operand", ImGuiTableColumnFlags_WidthStretch);
  if (show_execution_counts_) {
    ImGui::TableSetupColumn(ICON_MD_TRENDING_UP " Count",
                            ImGuiTableColumnFlags_WidthFixed, 80.0f);
  }

  ImGui::TableSetupScrollFreeze(0, 1);  // Freeze header row
  ImGui::TableHeadersRow();

  // Render instructions
  ImGuiListClipper clipper;
  auto sorted_addrs = GetSortedAddresses();
  clipper.Begin(sorted_addrs.size());

  while (clipper.Step()) {
    for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; row++) {
      uint32_t addr = sorted_addrs[row];
      const auto& entry = instructions_[addr];

      // Skip if doesn't pass filter
      if (!PassesFilter(entry)) {
        continue;
      }

      ImGui::TableNextRow();

      // Highlight current PC row
      if (entry.is_current_pc) {
        ImGui::TableSetBgColor(
            ImGuiTableBgTarget_RowBg0,
            ImGui::GetColorU32(ImVec4(0.3f, 0.0f, 0.0f, 0.5f)));
      }

      // Column 0: Breakpoint indicator
      ImGui::TableNextColumn();
      if (entry.is_breakpoint) {
        ImGui::TextColored(kColorBreakpoint, ICON_MD_STOP);
      } else {
        ImGui::TextDisabled(" ");
      }

      // Column 1: Address (clickable)
      ImGui::TableNextColumn();
      ImVec4 addr_color = GetAddressColor(entry);
      (void)addr_color;

      std::string addr_str =
          absl::StrFormat("$%02X:%04X", (addr >> 16) & 0xFF, addr & 0xFFFF);
      if (ImGui::Selectable(addr_str.c_str(), selected_address_ == addr,
                            ImGuiSelectableFlags_SpanAllColumns)) {
        selected_address_ = addr;
      }

      // Context menu on right-click
      if (ImGui::BeginPopupContextItem()) {
        RenderContextMenu(addr);
        ImGui::EndPopup();
      }

      // Column 2: Hex dump (optional)
      if (show_hex_dump_) {
        ImGui::TableNextColumn();
        ImGui::TextColored(kColorOpcode, "%s", FormatHexDump(entry).c_str());
      }

      // Column 3: Mnemonic (clickable for documentation)
      ImGui::TableNextColumn();
      ImVec4 mnemonic_color = GetMnemonicColor(entry);
      (void)mnemonic_color;
      if (ImGui::Selectable(entry.mnemonic.c_str(), false)) {
        // TODO: Open documentation for this mnemonic
      }
      if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("Click for instruction documentation");
      }

      // Column 4: Operand (clickable for jump-to-address)
      ImGui::TableNextColumn();
      ImGui::TextColored(kColorOperand, "%s", entry.operand_str.c_str());

      // Column 5: Execution count (optional)
      if (show_execution_counts_) {
        ImGui::TableNextColumn();

        // Color-code by execution frequency (hot path highlighting)
        ImVec4 count_color = kColorComment;
        if (entry.execution_count > 10000) {
          count_color = kColorHotPath;
        } else if (entry.execution_count > 1000) {
          count_color = ImVec4(0.8f, 0.8f, 0.3f, 1.0f);  // Yellow
        }

        ImGui::TextColored(count_color, "%llu", entry.execution_count);
      }
    }
  }

  // Auto-scroll to current PC
  if (auto_scroll_ && scroll_to_address_ != current_pc) {
    // Find row index of current PC
    auto it = std::find(sorted_addrs.begin(), sorted_addrs.end(), current_pc);
    if (it != sorted_addrs.end()) {
      int row_index = std::distance(sorted_addrs.begin(), it);
      ImGui::SetScrollY((row_index * ImGui::GetTextLineHeightWithSpacing()) -
                        (ImGui::GetWindowHeight() * 0.5f));
      scroll_to_address_ = current_pc;
    }
  }

  ImGui::EndTable();
}

void DisassemblyViewer::RenderContextMenu(uint32_t address) {
  auto& entry = instructions_[address];

  if (ImGui::MenuItem(ICON_MD_FLAG " Toggle Breakpoint")) {
    // TODO: Implement breakpoint toggle callback
  }

  if (ImGui::MenuItem(ICON_MD_MY_LOCATION " Jump to Address")) {
    JumpToAddress(address);
  }

  ImGui::Separator();

  if (ImGui::MenuItem(ICON_MD_CONTENT_COPY " Copy Address")) {
    ImGui::SetClipboardText(absl::StrFormat("$%06X", address).c_str());
  }

  if (ImGui::MenuItem(ICON_MD_CONTENT_COPY " Copy Instruction")) {
    std::string instr = absl::StrFormat("%s %s", entry.mnemonic.c_str(),
                                        entry.operand_str.c_str());
    ImGui::SetClipboardText(instr.c_str());
  }

  ImGui::Separator();

  if (ImGui::MenuItem(ICON_MD_INFO " Show Info")) {
    // TODO: Show detailed instruction info
  }
}

}  // namespace debug
}  // namespace emu
}  // namespace yaze
