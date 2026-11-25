#include "app/editor/sprite/sprite_talk_npc_wizard.h"

#include <algorithm>
#include <cctype>
#include <sstream>
#include <utility>

#include "absl/strings/ascii.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "app/editor/events/core_events.h"
#include "app/editor/message/message_list_query.h"
#include "app/editor/registry/content_registry.h"
#include "app/editor/registry/event_bus.h"
#include "app/gui/automation/widget_auto_register.h"
#include "app/gui/core/icons.h"
#include "app/gui/core/layout_helpers.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/ui_helpers.h"
#include "app/gui/widgets/centered_icon_button.h"
#include "imgui.h"
#include "imgui/misc/cpp/imgui_stdlib.h"
#include "nlohmann/json.hpp"
#include "util/i18n/tr.h"

namespace yaze::editor {
namespace {

std::string SanitizeIdentifier(std::string_view raw,
                               std::string_view fallback) {
  std::string out;
  out.reserve(raw.size());
  for (unsigned char ch : raw) {
    if (std::isalnum(ch) || ch == '_') {
      out.push_back(static_cast<char>(ch));
    } else if (ch == ' ' || ch == '-') {
      out.push_back('_');
    }
  }
  if (out.empty()) {
    return std::string(fallback);
  }
  if (std::isdigit(static_cast<unsigned char>(out.front()))) {
    out.insert(out.begin(), '_');
  }
  return out;
}

std::string DecodeSnippet(
    const std::function<std::string_view(int)>& dialogue_text, int message_id) {
  if (!dialogue_text) {
    return {};
  }
  const std::string_view text = dialogue_text(message_id);
  if (text.empty()) {
    return {};
  }
  const size_t page_end = text.find("[K]");
  std::string preview = MessageListPreview(text.substr(0, page_end), 128);
  if (preview.empty()) {
    preview = MessageListPreview(text, 128);
  } else if (page_end != std::string_view::npos && page_end + 3 < text.size() &&
             !preview.empty() && absl::ascii_isalnum(preview.back())) {
    preview += "...";
  }
  return preview;
}

}  // namespace

std::string GenerateNpcRosterEntryJson(
    const TalkNpcDraftSpec& spec, const zelda3::OamFootprintPlan& oam_plan) {
  nlohmann::ordered_json entry;
  entry["npc_id"] = spec.npc_id.empty() ? "town_npc" : spec.npc_id;
  entry["label"] = spec.label.empty() ? "Town NPC" : spec.label;
  entry["sprite_id"] =
      absl::StrFormat("$%02X", std::clamp(spec.sprite_id, 0, 255));
  const int subtype = std::clamp(spec.subtype, 0, 255);
  entry["subtype"] = subtype;
  entry["subtype_hex"] = absl::StrFormat("$%02X", subtype);
  if (!spec.subtype_const.empty()) {
    entry["subtype_const"] = spec.subtype_const;
  }
  entry["active"] = true;
  entry["size_px"] = {oam_plan.spec.width_px, oam_plan.spec.height_px};
  entry["oam_slots"] = oam_plan.OamSlotCount();
  if (!spec.npc_role.empty()) {
    entry["npc_role"] = spec.npc_role;
  }
  entry["message_ids"] = nlohmann::ordered_json::array();
  for (int id : spec.message_ids) {
    if (id >= 0 && id <= 0xFFFF) {
      entry["message_ids"].push_back(absl::StrFormat("$%04X", id));
    }
  }
  if (!spec.schedule.empty()) {
    entry["schedule"] = nlohmann::ordered_json::array();
    for (const auto& slot : spec.schedule) {
      nlohmann::ordered_json sj;
      sj["area"] = slot.area.empty() ? "$00" : slot.area;
      sj["start_hour"] = std::clamp(slot.start_hour, 0, 23);
      sj["end_hour"] = std::clamp(slot.end_hour, 0, 23);
      sj["flags_req"] = slot.flags_req.empty() ? "$00" : slot.flags_req;
      sj["facing"] = std::clamp(slot.facing, 0, 1);
      sj["x"] = slot.x.empty() ? "$0000" : slot.x;
      sj["y"] = slot.y.empty() ? "$0000" : slot.y;
      entry["schedule"].push_back(std::move(sj));
    }
  }
  if (!spec.notes.empty()) {
    entry["notes"] = spec.notes;
  }
  return entry.dump(2) + "\n";
}

std::string GenerateTalkNpcAsm(const TalkNpcDraftSpec& spec,
                               const zelda3::OamFootprintPlan& oam_plan) {
  const std::string sym = SanitizeIdentifier(
      spec.npc_id.empty() ? spec.label : spec.npc_id, "TalkNpc");
  const std::string fn = absl::StrCat("Sprite_", sym);
  const int subtype = std::clamp(spec.subtype, 0, 255);
  const std::string subtype_expr = spec.subtype_const.empty()
                                       ? absl::StrFormat("$%02X", subtype)
                                       : spec.subtype_const;
  const int frame_end = std::max(0, std::clamp(spec.frame_count, 1, 16) - 1);
  const int frame_speed = std::clamp(spec.frame_speed, 1, 255);
  const int primary_msg = spec.message_ids.empty()
                              ? 0x0001
                              : std::clamp(spec.message_ids.front(), 0, 0xFFFF);

  std::ostringstream out;
  out << "; Talk-NPC ASM candidate (read-only export; review bank and RAM "
         "before integration).\n"
      << "; Sprite ID: " << absl::StrFormat("$%02X", spec.sprite_id & 0xFF)
      << "  Subtype: " << absl::StrFormat("$%02X", subtype) << " ("
      << subtype_expr << ")\n"
      << "; Footprint: " << oam_plan.spec.width_px << "x"
      << oam_plan.spec.height_px << " (" << oam_plan.OamSlotCount()
      << " OAM slots)\n\n"
      << fn << "_Dispatch:\n"
      << "  LDA.w SprSubtype, X\n"
      << "  CMP.b #" << subtype_expr << "\n"
      << "  BNE .not_matched\n"
      << "  JSR " << fn << "_Main\n"
      << "  SEC\n"
      << "  RTS\n"
      << ".not_matched\n"
      << "  CLC\n"
      << "  RTS\n\n"
      << fn << "_Main:\n"
      << "  %PlayAnimation(0, " << frame_end << ", " << frame_speed << ")\n"
      << "  JSR " << fn << "_Draw\n";
  if (spec.block_player) {
    out << "  JSL Sprite_PlayerCantPassThrough\n";
  }
  out << "  %ShowSolicitedMessage(" << absl::StrFormat("$%04X", primary_msg)
      << ") : BCC .done\n";
  if (spec.message_ids.size() > 1) {
    out << "  ; Additional message variants configured in roster:\n";
    for (size_t i = 1; i < spec.message_ids.size(); ++i) {
      out << "  ;   %ShowSolicitedMessage("
          << absl::StrFormat("$%04X", spec.message_ids[i] & 0xFFFF) << ")\n";
    }
  }
  out << ".done\n"
      << "  RTS\n\n"
      << fn << "_Draw:\n"
      << "  JSL Sprite_PrepOamCoord\n"
      << "  LDA.b #" << sym << "_OamTileCount\n"
      << "  JSL Sprite_OAM_AllocateDeferToPlayer\n"
      << "  REP #$20\n"
      << "  LDA.w #" << sym << "_OamTable\n"
      << "  STA.b $08\n"
      << "  SEP #$20\n"
      << "  LDA.b #" << sym << "_OamTileCount\n"
      << "  JSL Sprite_DrawMultiple\n";
  if (spec.show_shadow) {
    out << "  JSL Sprite_DrawShadow\n";
  }
  out << "  RTS\n\n" << zelda3::ExportOamDrawMultipleAsm(oam_plan, sym);
  return out.str();
}

void SpriteTalkNpcWizard::SyncFromDirectoryEntry(
    const zelda3::SpriteDirectoryEntry& entry) {
  if (last_synced_sprite_id_ == entry.id) {
    return;
  }
  last_synced_sprite_id_ = entry.id;
  draft_.sprite_id = entry.id;
}

void SpriteTalkNpcWizard::Draw(
    const zelda3::SpriteDirectoryEntry* selected_entry,
    const zelda3::OamFootprintPlan& oam_plan, size_t session_id,
    const std::function<std::string_view(int)>& dialogue_text,
    bool show_hover_details) {
  gui::AutoWidgetScope scope("Sprite/TalkNpcWizard");
  gui::IdScope wizard_scope("TalkNpcWizard");

  ImGui::TextWrapped(
      "%s", tr("Non-destructive Talk-NPC builder. Linked to the OAM Re-Slicer "
               "footprint; emits copyable JSON roster and 65816 ASM candidates "
               "without touching files on disk."));
  ImGui::Separator();

  if (selected_entry != nullptr) {
    if (ImGui::SmallButton(
            absl::StrFormat("Use Selected ($%02X)", selected_entry->id & 0xFF)
                .c_str())) {
      draft_.sprite_id = selected_entry->id;
      if (draft_.label == "Town NPC" &&
          !selected_entry->DisplayName().empty()) {
        draft_.label = selected_entry->DisplayName();
      }
    }
    ImGui::SameLine();
  }
  ImGui::TextDisabled("Linked OAM: %dx%d px (%d slots)", oam_plan.spec.width_px,
                      oam_plan.spec.height_px, oam_plan.OamSlotCount());

  const float field_w =
      std::min(ImGui::GetContentRegionAvail().x, ImGui::GetFontSize() * 18.0f);
  ImGui::SetNextItemWidth(field_w);
  ImGui::InputText(tr("NPC ID"), &draft_.npc_id);
  ImGui::SetNextItemWidth(field_w);
  ImGui::InputText(tr("Display Label"), &draft_.label);

  ImGui::SetNextItemWidth(gui::LayoutHelpers::GetCompactInputWidth());
  if (ImGui::InputScalar(tr("Sprite ID ($00-$FF)"), ImGuiDataType_S32,
                         &draft_.sprite_id, nullptr, nullptr, "%02X",
                         ImGuiInputTextFlags_CharsHexadecimal)) {
    draft_.sprite_id = std::clamp(draft_.sprite_id, 0, 255);
  }
  ImGui::SameLine();
  ImGui::SetNextItemWidth(gui::LayoutHelpers::GetCompactInputWidth());
  if (ImGui::InputScalar(tr("Subtype ($00-$FF)"), ImGuiDataType_S32,
                         &draft_.subtype, nullptr, nullptr, "%02X",
                         ImGuiInputTextFlags_CharsHexadecimal)) {
    draft_.subtype = std::clamp(draft_.subtype, 0, 255);
  }

  ImGui::SetNextItemWidth(field_w);
  ImGui::InputText(tr("Subtype Const"), &draft_.subtype_const);
  ImGui::SetNextItemWidth(field_w);
  ImGui::InputText(tr("NPC Role"), &draft_.npc_role);

  ImGui::SetNextItemWidth(gui::LayoutHelpers::GetCompactInputWidth());
  if (ImGui::InputInt(tr("Frames"), &draft_.frame_count)) {
    draft_.frame_count = std::clamp(draft_.frame_count, 1, 16);
  }
  ImGui::SameLine();
  ImGui::SetNextItemWidth(gui::LayoutHelpers::GetCompactInputWidth());
  if (ImGui::InputInt(tr("Speed (ticks)"), &draft_.frame_speed)) {
    draft_.frame_speed = std::clamp(draft_.frame_speed, 1, 255);
  }

  ImGui::Checkbox(tr("Block player (Sprite_PlayerCantPassThrough)"),
                  &draft_.block_player);
  ImGui::SameLine();
  ImGui::Checkbox(tr("Draw shadow"), &draft_.show_shadow);

  // Solicited message IDs + live decoded dialogue preview.
  if (ImGui::CollapsingHeader(tr("Solicited Messages"),
                              ImGuiTreeNodeFlags_DefaultOpen)) {
    ImGui::SetNextItemWidth(gui::LayoutHelpers::GetHexInputWidth() * 1.4f);
    if (ImGui::InputScalar("##new_npc_msg", ImGuiDataType_S32, &new_message_id_,
                           nullptr, nullptr, "%04X",
                           ImGuiInputTextFlags_CharsHexadecimal)) {
      new_message_id_ = std::clamp(new_message_id_, 0, 0xFFFF);
    }
    ImGui::SameLine();
    if (ImGui::SmallButton(ICON_MD_ADD " Add Message")) {
      if (std::find(draft_.message_ids.begin(), draft_.message_ids.end(),
                    new_message_id_) == draft_.message_ids.end()) {
        draft_.message_ids.push_back(new_message_id_);
      }
    }

    int erase_msg = -1;
    for (size_t i = 0; i < draft_.message_ids.size(); ++i) {
      gui::IdScope msg_scope(static_cast<int>(i));
      const int msg_id = draft_.message_ids[i];
      if (ImGui::SmallButton(
              absl::StrFormat("Open $%04X", msg_id & 0xFFFF).c_str())) {
        if (auto* bus = ContentRegistry::Context::event_bus()) {
          bus->Publish(JumpToMessageRequestEvent::Create(msg_id, session_id));
        }
      }
      ImGui::SameLine();
      if (gui::CenteredIconButton(ICON_MD_DELETE "##rm_msg",
                                  ImGui::GetFrameHeight())) {
        erase_msg = static_cast<int>(i);
      }
      if ((show_hover_details || ImGui::GetIO().KeyAlt) &&
          ImGui::IsItemHovered()) {
        ImGui::SetTooltip("%s", tr("Remove message ID from draft"));
      }
      const std::string snippet = DecodeSnippet(dialogue_text, msg_id);
      ImGui::SameLine();
      if (!snippet.empty()) {
        ImGui::TextWrapped("\"%s\"", snippet.c_str());
      } else {
        ImGui::TextDisabled("%s", tr("(no decoded preview)"));
      }
    }
    if (erase_msg >= 0) {
      draft_.message_ids.erase(draft_.message_ids.begin() + erase_msg);
    }
  }

  // Optional schedule slots.
  if (ImGui::CollapsingHeader(tr("Optional Schedule Slots"))) {
    if (ImGui::SmallButton(ICON_MD_ADD " Add Schedule Slot")) {
      zelda3::NpcScheduleEntry slot;
      slot.area = "$00";
      slot.start_hour = 6;
      slot.end_hour = 18;
      slot.flags_req = "$00";
      slot.facing = 0;
      slot.x = "$0080";
      slot.y = "$0080";
      draft_.schedule.push_back(std::move(slot));
    }
    int erase_slot = -1;
    for (size_t i = 0; i < draft_.schedule.size(); ++i) {
      gui::IdScope slot_scope(static_cast<int>(i));
      auto& slot = draft_.schedule[i];
      ImGui::Separator();
      ImGui::SetNextItemWidth(gui::LayoutHelpers::GetHexInputWidth());
      ImGui::InputText(tr("Area"), &slot.area);
      ImGui::SameLine();
      ImGui::SetNextItemWidth(gui::LayoutHelpers::GetHexInputWidth());
      if (ImGui::InputInt(tr("Start h"), &slot.start_hour, 1, 4)) {
        slot.start_hour = std::clamp(slot.start_hour, 0, 23);
      }
      ImGui::SameLine();
      ImGui::SetNextItemWidth(gui::LayoutHelpers::GetHexInputWidth());
      if (ImGui::InputInt(tr("End h"), &slot.end_hour, 1, 4)) {
        slot.end_hour = std::clamp(slot.end_hour, 0, 23);
      }
      ImGui::SameLine();
      if (gui::CenteredIconButton(ICON_MD_DELETE "##rm_slot",
                                  ImGui::GetFrameHeight())) {
        erase_slot = static_cast<int>(i);
      }
      ImGui::SetNextItemWidth(gui::LayoutHelpers::GetHexInputWidth());
      ImGui::InputText(tr("X"), &slot.x);
      ImGui::SameLine();
      ImGui::SetNextItemWidth(gui::LayoutHelpers::GetHexInputWidth());
      ImGui::InputText(tr("Y"), &slot.y);
      ImGui::SameLine();
      ImGui::SetNextItemWidth(gui::LayoutHelpers::GetHexInputWidth());
      if (ImGui::InputInt(tr("Facing"), &slot.facing, 1, 1)) {
        slot.facing = std::clamp(slot.facing, 0, 1);
      }
      ImGui::SameLine();
      ImGui::SetNextItemWidth(gui::LayoutHelpers::GetCompactInputWidth());
      ImGui::InputText(tr("Flags"), &slot.flags_req);
    }
    if (erase_slot >= 0) {
      draft_.schedule.erase(draft_.schedule.begin() + erase_slot);
    }
  }

  ImGui::SetNextItemWidth(-1.0f);
  ImGui::InputTextWithHint("##wizard_notes", tr("Design / placement notes"),
                           &draft_.notes);

  ImGui::Separator();
  const std::string json_text = GenerateNpcRosterEntryJson(draft_, oam_plan);
  const std::string asm_text = GenerateTalkNpcAsm(draft_, oam_plan);

  if (ImGui::Button(ICON_MD_CONTENT_COPY " Copy Roster JSON")) {
    ImGui::SetClipboardText(json_text.c_str());
  }
  ImGui::SameLine();
  if (ImGui::Button(ICON_MD_CONTENT_COPY " Copy Talk-NPC ASM")) {
    ImGui::SetClipboardText(asm_text.c_str());
  }

  if (ImGui::CollapsingHeader(tr("Roster JSON Candidate"),
                              ImGuiTreeNodeFlags_DefaultOpen)) {
    if (ImGui::BeginChild("##wizard_json_out",
                          ImVec2(-1.0f, ImGui::GetTextLineHeight() * 9.0f),
                          ImGuiChildFlags_Borders,
                          ImGuiWindowFlags_HorizontalScrollbar)) {
      ImGui::TextUnformatted(json_text.c_str());
    }
    ImGui::EndChild();
  }
  if (ImGui::CollapsingHeader(tr("Talk-NPC 65816 ASM Candidate"))) {
    if (ImGui::BeginChild("##wizard_asm_out",
                          ImVec2(-1.0f, ImGui::GetTextLineHeight() * 14.0f),
                          ImGuiChildFlags_Borders,
                          ImGuiWindowFlags_HorizontalScrollbar)) {
      ImGui::TextUnformatted(asm_text.c_str());
    }
    ImGui::EndChild();
  }
}

}  // namespace yaze::editor
