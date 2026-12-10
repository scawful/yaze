#include "app/emu/ui/debugger_ui.h"

#include <algorithm>
#include <cctype>
#include <string>

#include "absl/strings/ascii.h"
#include "absl/strings/str_format.h"
#include "app/emu/cpu/cpu.h"
#include "app/emu/debug/breakpoint_manager.h"
#include "app/emu/emulator.h"
#include "app/gui/core/color.h"
#include "app/gui/core/font_roles.h"
#include "app/gui/core/icons.h"
#include "app/gui/core/input.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/theme_manager.h"
#include "app/gui/core/ui_helpers.h"
#include "app/gui/imgui_memory_editor.h"
#include "imgui/imgui.h"
#include "util/log.h"

namespace yaze {
namespace emu {
namespace ui {

using namespace yaze::gui;

namespace {
// UI Constants
constexpr float kStandardSpacing = 8.0f;
constexpr float kButtonHeight = 30.0f;
constexpr float kLargeButtonHeight = 35.0f;

void AddSpacing() {
  ImGui::Spacing();
  ImGui::Spacing();
}
void AddSectionSpacing() {
  ImGui::Spacing();
  ImGui::Separator();
  ImGui::Spacing();
}

int HexNibble(char ch) {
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

bool HasEnabledCpuBreakpoint(const BreakpointManager& bp_manager) {
  for (const auto& bp :
       bp_manager.GetBreakpoints(BreakpointManager::CpuType::CPU_65816)) {
    if (bp.enabled) {
      return true;
    }
  }
  return false;
}

const char* CpuTypeShortLabel(BreakpointManager::CpuType cpu_type) {
  return cpu_type == BreakpointManager::CpuType::SPC700 ? "SPC700" : "65816";
}

}  // namespace

std::optional<uint32_t> ParseBreakpointAddress(std::string_view raw) {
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
  if (text.empty() || text.size() > 6) {
    return std::nullopt;
  }
  uint32_t value = 0;
  for (char ch : text) {
    const int nibble = HexNibble(ch);
    if (nibble < 0) {
      return std::nullopt;
    }
    value = (value << 4) | static_cast<uint32_t>(nibble);
  }
  if (value > 0xFFFFFFu) {
    return std::nullopt;
  }
  return value;
}

void RenderModernCpuDebugger(Emulator* emu) {
  if (!emu)
    return;

  auto& theme_manager = ThemeManager::Get();
  const auto& theme = theme_manager.GetCurrentTheme();

  gui::StyledChild cpu_child("##CPUDebugger", ImVec2(0, 0),
                             {.bg = ConvertColorToImVec4(theme.child_bg)},
                             true);

  // Title with icon
  ImGui::TextColored(ConvertColorToImVec4(theme.accent),
                     ICON_MD_DEVELOPER_BOARD " 65816 CPU Debugger");
  AddSectionSpacing();

  auto& cpu = emu->snes().cpu();

  // Debugger Controls
  if (ImGui::CollapsingHeader(ICON_MD_SETTINGS " Controls",
                              ImGuiTreeNodeFlags_DefaultOpen)) {
    gui::StyleVarGuard frame_padding(ImGuiStyleVar_FramePadding, ImVec2(8, 6));
    const bool is_running = emu->running();

    {
      gui::DisabledScope disable_step(is_running);
      if (ImGui::Button(ICON_MD_SKIP_NEXT " Step",
                        ImVec2(100, kButtonHeight))) {
        cpu.RunOpcode();
      }
    }
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
      ImGui::SetTooltip(is_running
                            ? "Pause emulation before stepping one instruction"
                            : "Execute single 65816 instruction");
    }

    ImGui::SameLine();
    const bool has_enabled_bp =
        HasEnabledCpuBreakpoint(emu->breakpoint_manager());
    const bool can_run_to_bp = !is_running && has_enabled_bp;
    {
      gui::DisabledScope disabled_run_to_bp(!can_run_to_bp);
      if (ImGui::Button(ICON_MD_FAST_FORWARD " Run to BP",
                        ImVec2(120, kButtonHeight))) {
        emu->set_running(true);
      }
    }
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
      if (is_running) {
        ImGui::SetTooltip("Emulation is already running");
      } else if (!has_enabled_bp) {
        ImGui::SetTooltip("Add and enable a 65816 execute breakpoint first");
      } else {
        ImGui::SetTooltip(
            "Resume execution until an enabled 65816 breakpoint hits");
      }
    }
  }

  AddSpacing();

  // CPU Registers
  if (ImGui::CollapsingHeader(ICON_MD_MEMORY " Registers",
                              ImGuiTreeNodeFlags_DefaultOpen)) {
    if (ImGui::BeginTable("CPU_Registers", 4,
                          ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg)) {
      ImGui::TableSetupColumn("Reg", ImGuiTableColumnFlags_WidthFixed, 40.0f);
      ImGui::TableSetupColumn("Value", ImGuiTableColumnFlags_WidthFixed, 70.0f);
      ImGui::TableSetupColumn("Reg", ImGuiTableColumnFlags_WidthFixed, 40.0f);
      ImGui::TableSetupColumn("Value", ImGuiTableColumnFlags_WidthFixed, 70.0f);
      ImGui::TableHeadersRow();

      gui::ScopedTabularFont tabular;

      // Row 1: A, X
      ImGui::TableNextRow();
      ImGui::TableNextColumn();
      ImGui::TextColored(ConvertColorToImVec4(theme.text_secondary), "A:");
      ImGui::TableNextColumn();
      ImGui::TextColored(ConvertColorToImVec4(theme.accent), "$%04X", cpu.A);
      ImGui::TableNextColumn();
      ImGui::TextColored(ConvertColorToImVec4(theme.text_secondary), "X:");
      ImGui::TableNextColumn();
      ImGui::TextColored(ConvertColorToImVec4(theme.accent), "$%04X", cpu.X);

      // Row 2: Y, D
      ImGui::TableNextRow();
      ImGui::TableNextColumn();
      ImGui::TextColored(ConvertColorToImVec4(theme.text_secondary), "Y:");
      ImGui::TableNextColumn();
      ImGui::TextColored(ConvertColorToImVec4(theme.accent), "$%04X", cpu.Y);
      ImGui::TableNextColumn();
      ImGui::TextColored(ConvertColorToImVec4(theme.text_secondary), "D:");
      ImGui::TableNextColumn();
      ImGui::TextColored(ConvertColorToImVec4(theme.accent), "$%04X", cpu.D);

      // Row 3: DB, PB
      ImGui::TableNextRow();
      ImGui::TableNextColumn();
      ImGui::TextColored(ConvertColorToImVec4(theme.text_secondary), "DB:");
      ImGui::TableNextColumn();
      ImGui::TextColored(ConvertColorToImVec4(theme.accent), "$%02X", cpu.DB);
      ImGui::TableNextColumn();
      ImGui::TextColored(ConvertColorToImVec4(theme.text_secondary), "PB:");
      ImGui::TableNextColumn();
      ImGui::TextColored(ConvertColorToImVec4(theme.accent), "$%02X", cpu.PB);

      // Row 4: PC, SP
      ImGui::TableNextRow();
      ImGui::TableNextColumn();
      ImGui::TextColored(ConvertColorToImVec4(theme.text_secondary), "PC:");
      ImGui::TableNextColumn();
      ImGui::TextColored(ConvertColorToImVec4(theme.warning), "$%04X", cpu.PC);
      ImGui::TableNextColumn();
      ImGui::TextColored(ConvertColorToImVec4(theme.text_secondary), "SP:");
      ImGui::TableNextColumn();
      ImGui::TextColored(ConvertColorToImVec4(theme.accent), "$%04X", cpu.SP());

      ImGui::EndTable();
    }

    AddSpacing();

    // Status Flags (visual checkboxes)
    ImGui::TextColored(ConvertColorToImVec4(theme.text_secondary),
                       ICON_MD_FLAG " Flags:");
    ImGui::Indent();

    auto RenderFlag = [&](const char* name, bool value) {
      ImVec4 color = value ? ConvertColorToImVec4(theme.success)
                           : ConvertColorToImVec4(theme.text_disabled);
      ImGui::TextColored(
          color, "%s %s",
          value ? ICON_MD_CHECK_BOX : ICON_MD_CHECK_BOX_OUTLINE_BLANK, name);
      if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("%s: %s", name, value ? "Set" : "Clear");
      }
      ImGui::SameLine();
    };

    RenderFlag("N", cpu.GetNegativeFlag());
    RenderFlag("V", cpu.GetOverflowFlag());
    RenderFlag("D", cpu.GetDecimalFlag());
    RenderFlag("I", cpu.GetInterruptFlag());
    RenderFlag("Z", cpu.GetZeroFlag());
    RenderFlag("C", cpu.GetCarryFlag());
    ImGui::NewLine();

    ImGui::Unindent();
  }

  AddSpacing();

  // Breakpoint Management (wired to live BreakpointManager checked by CPU)
  if (ImGui::CollapsingHeader(ICON_MD_STOP_CIRCLE " Breakpoints")) {
    static char bp_input[16] = "00FFD9";
    static bool confirm_clear_cpu_bps = false;
    auto& bp_manager = emu->breakpoint_manager();
    auto breakpoints =
        bp_manager.GetBreakpoints(BreakpointManager::CpuType::CPU_65816);

    const auto parsed_addr = ParseBreakpointAddress(bp_input);
    bool submit_add = false;
    {
      gui::ScopedTabularFont tabular;
      ImGui::SetNextItemWidth(130);
      if (ImGui::InputTextWithHint("##BP", "$00FFD9", bp_input,
                                   sizeof(bp_input),
                                   ImGuiInputTextFlags_CharsUppercase |
                                       ImGuiInputTextFlags_EnterReturnsTrue)) {
        submit_add = true;
      }
    }
    ImGui::SameLine();
    {
      gui::DisabledScope disabled_add_bp(!parsed_addr.has_value());
      if (ImGui::Button(ICON_MD_ADD " Add")) {
        submit_add = true;
      }
    }
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
      ImGui::SetTooltip(
          parsed_addr.has_value()
              ? "Add 65816 execute breakpoint at this 24-bit SNES address"
              : "Enter a valid 24-bit hex address (e.g. $00FFD9)");
    }

    if (submit_add && parsed_addr.has_value()) {
      bp_manager.AddBreakpoint(*parsed_addr, BreakpointManager::Type::EXECUTE,
                               BreakpointManager::CpuType::CPU_65816, "",
                               absl::StrFormat("BP at $%06X", *parsed_addr));
      confirm_clear_cpu_bps = false;
    }

    ImGui::SameLine();
    if (!confirm_clear_cpu_bps) {
      gui::DisabledScope disabled_clear(breakpoints.empty());
      if (ImGui::Button(ICON_MD_CLEAR_ALL " Clear All")) {
        confirm_clear_cpu_bps = true;
      }
      if (breakpoints.empty() &&
          ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
        ImGui::SetTooltip("No 65816 breakpoints to clear");
      }
    } else {
      if (gui::ColoredButton(ICON_MD_WARNING " Confirm Clear",
                             gui::ButtonType::Warning)) {
        bp_manager.ClearAll(BreakpointManager::CpuType::CPU_65816);
        confirm_clear_cpu_bps = false;
      }
      ImGui::SameLine();
      if (ImGui::Button("Cancel##clear_cpu_bp")) {
        confirm_clear_cpu_bps = false;
      }
    }

    AddSpacing();

    // List breakpoints
    if (!breakpoints.empty()) {
      ImGui::BeginChild("##BPList", ImVec2(0, 150), ImGuiChildFlags_Borders);
      for (const auto& bp : breakpoints) {
        gui::IdScope bp_id(static_cast<int>(bp.id));

        bool enabled = bp.enabled;
        if (ImGui::Checkbox("##en", &enabled)) {
          bp_manager.SetEnabled(bp.id, enabled);
        }
        ImGui::SameLine();
        {
          gui::ScopedTabularFont tabular;
          ImGui::TextColored(
              ConvertColorToImVec4(bp.enabled ? theme.accent
                                              : theme.text_disabled),
              ICON_MD_STOP " $%06X", bp.address);
          ImGui::SameLine();
          ImGui::TextDisabled("(hits: %u)", bp.hit_count);
        }
        ImGui::SameLine();
        if (ImGui::SmallButton(ICON_MD_DELETE " Remove")) {
          bp_manager.RemoveBreakpoint(bp.id);
        }
      }
      ImGui::EndChild();
    } else {
      ImGui::TextColored(ConvertColorToImVec4(theme.text_disabled),
                         "No breakpoints set");
    }
  }
}

void RenderBreakpointList(Emulator* emu) {
  if (!emu)
    return;

  auto& theme_manager = ThemeManager::Get();
  const auto& theme = theme_manager.GetCurrentTheme();

  gui::StyledChild bp_child("##BreakpointList", ImVec2(0, 0),
                            {.bg = ConvertColorToImVec4(theme.child_bg)}, true);

  ImGui::TextColored(ConvertColorToImVec4(theme.accent),
                     ICON_MD_STOP_CIRCLE " Breakpoint Manager");
  AddSectionSpacing();

  auto& bp_manager = emu->breakpoint_manager();
  auto breakpoints = bp_manager.GetAllBreakpoints();

  {
    gui::ScopedTabularFont tabular;
    ImGui::Text("Active Breakpoints: %zu", breakpoints.size());
  }

  static char bp_addr_input[16] = "00FFD9";
  static char bp_condition_input[64] = "";
  static bool confirm_clear_all = false;
  bool submit_add = false;

  {
    gui::ScopedTabularFont tabular;
    ImGui::SetNextItemWidth(std::min(140.0f, ImGui::GetContentRegionAvail().x));
    if (ImGui::InputTextWithHint("##bp_mgr_addr", "$00FFD9", bp_addr_input,
                                 sizeof(bp_addr_input),
                                 ImGuiInputTextFlags_CharsUppercase |
                                     ImGuiInputTextFlags_EnterReturnsTrue)) {
      submit_add = true;
    }
  }
  ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x);
  if (ImGui::InputTextWithHint("##bp_mgr_condition", "Condition (optional)",
                               bp_condition_input, sizeof(bp_condition_input),
                               ImGuiInputTextFlags_EnterReturnsTrue)) {
    submit_add = true;
  }
  if (ImGui::IsItemHovered()) {
    ImGui::SetTooltip(
        "Compare A, X, Y, or PC, e.g. A == $0010. A/X/Y are "
        "full 16-bit register values.");
  }

  const auto parsed_addr = ParseBreakpointAddress(bp_addr_input);
  const bool valid_condition = BreakpointManager::IsValidCondition(
      BreakpointManager::Type::EXECUTE, bp_condition_input);
  const bool can_add = parsed_addr.has_value() && valid_condition;
  {
    gui::DisabledScope disabled_add_bp(!can_add);
    if (ImGui::Button(ICON_MD_ADD " Add Breakpoint")) {
      submit_add = true;
    }
  }
  if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
    ImGui::SetTooltip(can_add ? "Add a 65816 execute breakpoint"
                              : "Enter a valid address and optional condition");
  }

  if (submit_add && can_add) {
    bp_manager.AddBreakpoint(*parsed_addr, BreakpointManager::Type::EXECUTE,
                             BreakpointManager::CpuType::CPU_65816,
                             bp_condition_input,
                             absl::StrFormat("BP at $%06X", *parsed_addr));
    confirm_clear_all = false;
  }

  if (!confirm_clear_all) {
    gui::DisabledScope disabled_clear(breakpoints.empty());
    if (ImGui::Button(ICON_MD_CLEAR_ALL " Clear All")) {
      confirm_clear_all = true;
    }
    if (breakpoints.empty() &&
        ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
      ImGui::SetTooltip("No breakpoints to clear");
    }
  } else {
    if (gui::ColoredButton(ICON_MD_WARNING " Confirm Clear",
                           gui::ButtonType::Warning)) {
      bp_manager.ClearAll();
      confirm_clear_all = false;
    }
    if (ImGui::Button("Cancel##clear_all_bp")) {
      confirm_clear_all = false;
    }
  }

  if (!parsed_addr.has_value() && bp_addr_input[0] != '\0') {
    ImGui::TextColored(
        ConvertColorToImVec4(theme.error), ICON_MD_ERROR_OUTLINE
        " Invalid 24-bit hex address (expected $000000-$FFFFFF)");
  }
  if (!valid_condition) {
    ImGui::TextColored(ConvertColorToImVec4(theme.error),
                       "Invalid condition. Try A == $0010 or X >= 16.");
  }
  AddSpacing();

  breakpoints = bp_manager.GetAllBreakpoints();
  if (!breakpoints.empty()) {
    if (ImGui::BeginTable("BreakpointTable", 6,
                          ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg)) {
      ImGui::TableSetupColumn("On", ImGuiTableColumnFlags_WidthFixed, 34);
      ImGui::TableSetupColumn("CPU", ImGuiTableColumnFlags_WidthFixed, 56);
      ImGui::TableSetupColumn("Address", ImGuiTableColumnFlags_WidthFixed, 84);
      ImGui::TableSetupColumn("Condition", ImGuiTableColumnFlags_WidthStretch);
      ImGui::TableSetupColumn("Hits", ImGuiTableColumnFlags_WidthFixed, 54);
      ImGui::TableSetupColumn("Actions", ImGuiTableColumnFlags_WidthStretch);
      ImGui::TableHeadersRow();

      for (const auto& bp : breakpoints) {
        gui::IdScope bp_id(static_cast<int>(bp.id));
        ImGui::TableNextRow();

        ImGui::TableNextColumn();
        bool enabled = bp.enabled;
        if (ImGui::Checkbox("##bp_enabled", &enabled)) {
          bp_manager.SetEnabled(bp.id, enabled);
        }

        ImGui::TableNextColumn();
        ImGui::TextDisabled("%s", CpuTypeShortLabel(bp.cpu));

        ImGui::TableNextColumn();
        {
          gui::ScopedTabularFont tabular;
          ImGui::TextColored(
              ConvertColorToImVec4(bp.enabled ? theme.accent
                                              : theme.text_disabled),
              "$%06X", bp.address);
        }

        ImGui::TableNextColumn();
        if (bp.condition.empty()) {
          ImGui::TextDisabled("None");
        } else {
          ImGui::TextUnformatted(bp.condition.c_str());
        }

        ImGui::TableNextColumn();
        {
          gui::ScopedTabularFont tabular;
          ImGui::Text("%u", bp.hit_count);
        }

        ImGui::TableNextColumn();
        if (ImGui::SmallButton(ICON_MD_DELETE " Remove")) {
          bp_manager.RemoveBreakpoint(bp.id);
        }
      }

      ImGui::EndTable();
    }
  } else {
    ImGui::TextColored(ConvertColorToImVec4(theme.text_disabled),
                       ICON_MD_INFO " No breakpoints set");
  }
}

void RenderMemoryViewer(Emulator* emu) {
  if (!emu)
    return;

  auto& theme_manager = ThemeManager::Get();
  const auto& theme = theme_manager.GetCurrentTheme();

  static yaze::gui::MemoryEditorWidget mem_edit;

  gui::StyledChild mem_child("##MemoryViewer", ImVec2(0, 0),
                             {.bg = ConvertColorToImVec4(theme.child_bg)},
                             true);

  ImGui::TextColored(ConvertColorToImVec4(theme.accent),
                     ICON_MD_STORAGE " Memory Viewer");
  AddSectionSpacing();

  // Memory region selector
  static int region = 2;
  const char* regions[] = {"RAM ($0000-$1FFF)", "ROM Bank 0",
                           "WRAM ($7E0000-$7FFFFF)", "SRAM"};

  {
    gui::DisabledScope disabled_region(true);
    ImGui::SetNextItemWidth(250);
    ImGui::Combo(ICON_MD_MAP " Region", &region, regions,
                 IM_ARRAYSIZE(regions));
  }
  if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
    ImGui::SetTooltip(
        "Region switching is not yet implemented (showing WRAM "
        "$7E0000-$7FFFFF)");
  }

  AddSpacing();

  // Render memory editor
  uint8_t* memory_base = emu->snes().get_ram();
  size_t memory_size = 0x20000;
  if (memory_base == nullptr) {
    ImGui::TextDisabled("No emulator RAM available");
    return;
  }

  mem_edit.DrawContents(memory_base, memory_size, 0x0000);
}

void RenderCpuInstructionLog(Emulator* emu, uint32_t log_size) {
  if (!emu)
    return;

  auto& theme_manager = ThemeManager::Get();
  const auto& theme = theme_manager.GetCurrentTheme();

  gui::StyledChild log_child("##InstructionLog", ImVec2(0, 0),
                             {.bg = ConvertColorToImVec4(theme.child_bg)},
                             true);

  ImGui::TextColored(ConvertColorToImVec4(theme.warning),
                     ICON_MD_WARNING " Legacy Instruction Log");
  ImGui::TextColored(ConvertColorToImVec4(theme.text_disabled),
                     "Deprecated - Use Disassembly Viewer instead");
  AddSectionSpacing();

  // Show DisassemblyViewer stats instead
  ImGui::Text(ICON_MD_INFO " DisassemblyViewer Active:");
  {
    gui::ScopedTabularFont tabular;
    ImGui::BulletText("Unique addresses: %zu",
                      emu->disassembly_viewer().GetInstructionCount());
  }
  ImGui::BulletText("Recording: %s",
                    emu->disassembly_viewer().IsRecording() ? "ON" : "OFF");
  ImGui::BulletText("Auto-scroll: Available in viewer");

  AddSpacing();

  {
    gui::DisabledScope disabled_open(true);
    ImGui::Button(ICON_MD_OPEN_IN_NEW " Open Disassembly Viewer",
                  ImVec2(-1, kLargeButtonHeight));
  }
  if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
    ImGui::SetTooltip(
        "Disassembly Viewer cannot be opened from here; open it from the "
        "Window menu");
  }
}

void RenderApuDebugger(Emulator* emu) {
  if (!emu)
    return;

  auto& theme_manager = ThemeManager::Get();
  const auto& theme = theme_manager.GetCurrentTheme();

  gui::StyledChild apu_child("##ApuDebugger", ImVec2(0, 0),
                             {.bg = ConvertColorToImVec4(theme.child_bg)},
                             true);

  // Title
  ImGui::TextColored(ConvertColorToImVec4(theme.accent),
                     ICON_MD_MUSIC_NOTE " APU / SPC700 Debugger");
  AddSectionSpacing();

  auto& tracker = emu->snes().apu_handshake_tracker();

  // Handshake Status with enhanced visuals
  if (ImGui::CollapsingHeader(ICON_MD_HANDSHAKE " Handshake Status",
                              ImGuiTreeNodeFlags_DefaultOpen)) {
    // Phase with icon and color
    auto phase_str = tracker.GetPhaseString();
    ImVec4 phase_color;
    const char* phase_icon;

    if (phase_str == "RUNNING") {
      phase_color = ConvertColorToImVec4(theme.success);
      phase_icon = ICON_MD_CHECK_CIRCLE;
    } else if (phase_str == "TRANSFER_ACTIVE") {
      phase_color = ConvertColorToImVec4(theme.info);
      phase_icon = ICON_MD_SYNC;
    } else if (phase_str == "WAITING_BBAA" || phase_str == "IPL_BOOT") {
      phase_color = ConvertColorToImVec4(theme.warning);
      phase_icon = ICON_MD_PENDING;
    } else {
      phase_color = ConvertColorToImVec4(theme.error);
      phase_icon = ICON_MD_ERROR;
    }

    ImGui::Text(ICON_MD_SETTINGS " Phase:");
    ImGui::SameLine();
    ImGui::TextColored(phase_color, "%s %s", phase_icon, phase_str.c_str());

    // Handshake complete indicator
    ImGui::Text(ICON_MD_LINK " Handshake:");
    ImGui::SameLine();
    if (tracker.IsHandshakeComplete()) {
      ImGui::TextColored(ConvertColorToImVec4(theme.success),
                         ICON_MD_CHECK_CIRCLE " Complete");
    } else {
      ImGui::TextColored(ConvertColorToImVec4(theme.warning),
                         ICON_MD_HOURGLASS_EMPTY " Waiting");
    }

    // Transfer progress
    if (tracker.IsTransferActive() || tracker.GetBytesTransferred() > 0) {
      AddSpacing();
      ImGui::Text(ICON_MD_CLOUD_UPLOAD " Transfer Progress:");
      ImGui::Indent();
      {
        gui::ScopedTabularFont tabular;
        ImGui::BulletText("Bytes: %d", tracker.GetBytesTransferred());
        ImGui::BulletText("Blocks: %d", tracker.GetBlockCount());
      }

      auto progress = tracker.GetTransferProgress();
      if (!progress.empty()) {
        ImGui::TextColored(ConvertColorToImVec4(theme.info), "%s",
                           progress.c_str());
      }
      ImGui::Unindent();
    }

    // Status summary
    AddSectionSpacing();
    ImGui::TextWrapped("%s", tracker.GetStatusSummary().c_str());
  }

  // Port Activity Log
  if (ImGui::CollapsingHeader(ICON_MD_LIST " Port Activity Log",
                              ImGuiTreeNodeFlags_DefaultOpen)) {
    ImGui::BeginChild("##PortLog", ImVec2(0, 200), ImGuiChildFlags_Borders);

    const auto& history = tracker.GetPortHistory();

    if (history.empty()) {
      ImGui::TextColored(ConvertColorToImVec4(theme.text_disabled),
                         ICON_MD_INFO " No port activity yet");
    } else {
      // Show last 50 entries
      gui::ScopedTabularFont tabular;
      int start_idx = std::max(0, static_cast<int>(history.size()) - 50);
      for (size_t i = start_idx; i < history.size(); ++i) {
        const auto& entry = history[i];

        ImVec4 color = entry.is_cpu ? ConvertColorToImVec4(theme.accent)
                                    : ConvertColorToImVec4(theme.info);
        const char* icon =
            entry.is_cpu ? ICON_MD_ARROW_FORWARD : ICON_MD_ARROW_BACK;

        ImGui::TextColored(color, "[%04llu] %s %s F%d = $%02X @ PC=$%04X %s",
                           entry.timestamp, entry.is_cpu ? "CPU" : "SPC", icon,
                           entry.port + 4, entry.value, entry.pc,
                           entry.description.c_str());
      }

      // Auto-scroll
      if (ImGui::GetScrollY() >= ImGui::GetScrollMaxY()) {
        ImGui::SetScrollHereY(1.0f);
      }
    }

    ImGui::EndChild();
  }

  // Current Port Values
  if (ImGui::CollapsingHeader(ICON_MD_SETTINGS_INPUT_COMPONENT
                              " Current Port Values",
                              ImGuiTreeNodeFlags_DefaultOpen)) {
    if (ImGui::BeginTable("APU_Ports", 4,
                          ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg)) {
      ImGui::TableSetupColumn("Port", ImGuiTableColumnFlags_WidthFixed, 50);
      ImGui::TableSetupColumn("CPU → SPC", ImGuiTableColumnFlags_WidthFixed,
                              80);
      ImGui::TableSetupColumn("SPC → CPU", ImGuiTableColumnFlags_WidthFixed,
                              80);
      ImGui::TableSetupColumn("Address", ImGuiTableColumnFlags_WidthStretch);
      ImGui::TableHeadersRow();

      gui::ScopedTabularFont tabular;
      for (int i = 0; i < 4; ++i) {
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        ImGui::Text(ICON_MD_SETTINGS " F%d", i + 4);

        ImGui::TableNextColumn();
        ImGui::TextColored(ConvertColorToImVec4(theme.accent), "$%02X",
                           emu->snes().apu().in_ports_[i]);

        ImGui::TableNextColumn();
        ImGui::TextColored(ConvertColorToImVec4(theme.info), "$%02X",
                           emu->snes().apu().out_ports_[i]);

        ImGui::TableNextColumn();
        ImGui::TextDisabled("$214%d / $F%d", i, i + 4);
      }

      ImGui::EndTable();
    }
  }

  // Quick Actions
  if (ImGui::CollapsingHeader(ICON_MD_BUILD " Quick Actions",
                              ImGuiTreeNodeFlags_DefaultOpen)) {
    ImGui::TextColored(ConvertColorToImVec4(theme.warning),
                       ICON_MD_WARNING " Manual Testing Tools");
    AddSpacing();

    // Full handshake test
    if (ImGui::Button(ICON_MD_PLAY_CIRCLE " Full Handshake Test",
                      ImVec2(-1, kLargeButtonHeight))) {
      LOG_INFO("APU_DEBUG", "=== MANUAL HANDSHAKE TEST ===");
      emu->snes().Write(0x002140, 0xCC);
      emu->snes().Write(0x002141, 0x01);
      emu->snes().Write(0x002142, 0x00);
      emu->snes().Write(0x002143, 0x02);
      LOG_INFO("APU_DEBUG", "Handshake sequence executed");
    }
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip(
          "Execute full handshake sequence:\n"
          "$CC → F4, $01 → F5, $00 → F6, $02 → F7");
    }

    AddSpacing();

    // Manual port writes
    if (ImGui::TreeNode(ICON_MD_EDIT " Manual Port Writes")) {
      static uint8_t port_values[4] = {0xCC, 0x01, 0x00, 0x02};

      for (int i = 0; i < 4; ++i) {
        gui::IdScope port_id(i);
        ImGui::Text("F%d ($214%d):", i + 4, i);
        ImGui::SameLine();
        ImGui::SetNextItemWidth(80);
        ImGui::InputScalar("##val", ImGuiDataType_U8, &port_values[i], NULL,
                           NULL, "%02X", ImGuiInputTextFlags_CharsHexadecimal);
        ImGui::SameLine();
        if (ImGui::Button(ICON_MD_SEND " Write", ImVec2(100, 0))) {
          emu->snes().Write(0x002140 + i, port_values[i]);
          LOG_INFO("APU_DEBUG", "Wrote $%02X to F%d", port_values[i], i + 4);
        }
      }

      ImGui::TreePop();
    }

    AddSectionSpacing();

    // System controls
    if (ImGui::Button(ICON_MD_RESTART_ALT " Reset APU",
                      ImVec2(-1, kButtonHeight))) {
      emu->snes().apu().Reset();
      LOG_INFO("APU_DEBUG", "APU reset");
    }

    if (ImGui::Button(ICON_MD_CLEAR_ALL " Clear Port History",
                      ImVec2(-1, kButtonHeight))) {
      tracker.Reset();
      LOG_INFO("APU_DEBUG", "Port history cleared");
    }
  }

  ImGui::Separator();
  ImGui::Text("Audio Resampling");

  // Combo box for interpolation type
  const char* items[] = {"Linear", "Hermite", "Cosine", "Cubic"};
  int current_item =
      static_cast<int>(emu->snes().apu().dsp().interpolation_type);
  if (ImGui::Combo("Interpolation", &current_item, items,
                   IM_ARRAYSIZE(items))) {
    emu->snes().apu().dsp().interpolation_type =
        static_cast<InterpolationType>(current_item);
  }
}

void RenderAIAgentPanel(Emulator* emu) {
  if (!emu)
    return;

  auto& theme_manager = ThemeManager::Get();
  const auto& theme = theme_manager.GetCurrentTheme();

  gui::StyledChild ai_child("##AIAgent", ImVec2(0, 0),
                            {.bg = ConvertColorToImVec4(theme.child_bg)}, true);

  ImGui::TextColored(ConvertColorToImVec4(theme.accent),
                     ICON_MD_SMART_TOY " AI Agent Integration");
  AddSectionSpacing();

  // Agent status
  bool agent_ready = emu->IsEmulatorReady();
  ImVec4 status_color = agent_ready ? ConvertColorToImVec4(theme.success)
                                    : ConvertColorToImVec4(theme.error);

  ImGui::Text("Status:");
  ImGui::SameLine();
  ImGui::TextColored(status_color, "%s %s",
                     agent_ready ? ICON_MD_CHECK_CIRCLE : ICON_MD_ERROR,
                     agent_ready ? "Ready" : "Not Ready");

  AddSpacing();

  // Emulator metrics for agents
  if (ImGui::CollapsingHeader(ICON_MD_DATA_OBJECT " Metrics",
                              ImGuiTreeNodeFlags_DefaultOpen)) {
    auto metrics = emu->GetMetrics();

    {
      gui::ScopedTabularFont tabular;
      ImGui::BulletText("FPS: %.2f", metrics.fps);
      ImGui::BulletText("Cycles: %llu", metrics.cycles);
      ImGui::BulletText("CPU PC: $%02X:%04X", metrics.cpu_pb, metrics.cpu_pc);
      ImGui::BulletText("Audio Queued: %u frames", metrics.audio_frames_queued);
    }
    ImGui::BulletText("Running: %s", metrics.is_running ? "YES" : "NO");
  }

  // Agent controls
  if (ImGui::CollapsingHeader(ICON_MD_PLAY_CIRCLE " Agent Controls")) {
    {
      gui::DisabledScope disabled_start(true);
      ImGui::Button(ICON_MD_PLAY_ARROW " Start Agent Session",
                    ImVec2(-1, kLargeButtonHeight));
    }
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
      ImGui::SetTooltip("Emulator agent session controls are not yet wired");
    }

    {
      gui::DisabledScope disabled_stop(true);
      ImGui::Button(ICON_MD_STOP " Stop Agent", ImVec2(-1, kButtonHeight));
    }
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
      ImGui::SetTooltip("Emulator agent session controls are not yet wired");
    }
  }
}

}  // namespace ui
}  // namespace emu
}  // namespace yaze
