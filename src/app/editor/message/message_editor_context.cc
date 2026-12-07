// "Where it's used" and shared per-message notes for the Dialogue Review
// panel. The index itself lives in message_context_index.{h,cc}.
#include "message_editor.h"

#include <algorithm>
#include <filesystem>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "absl/time/clock.h"
#include "absl/time/time.h"
#include "app/editor/events/core_events.h"
#include "app/editor/message/message_list_query.h"
#include "app/editor/registry/content_registry.h"
#include "app/editor/registry/event_bus.h"
#include "app/editor/shell/feedback/toast_manager.h"
#include "app/gui/core/icons.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/ui_helpers.h"
#include "app/gui/widgets/centered_icon_button.h"
#include "imgui.h"
#include "imgui/misc/cpp/imgui_stdlib.h"
#include "util/i18n/tr.h"
#include "zelda3/dungeon/dungeon_room_layout.h"
#include "zelda3/overworld/overworld_version_helper.h"
#include "zelda3/resource_labels.h"

namespace yaze::editor {

namespace {

constexpr size_t kMaxIndicesShown = 12;

std::string JoinIndices(const std::vector<int>& indices,
                        std::string (*label)(int)) {
  std::vector<std::string> parts;
  for (size_t i = 0; i < indices.size() && i < kMaxIndicesShown; ++i) {
    const int value = indices[i];
    std::string part = absl::StrFormat("$%02X", value);
    if (label != nullptr) {
      const std::string name = label(value);
      if (!name.empty()) {
        absl::StrAppend(&part, " ", name);
      }
    }
    parts.push_back(std::move(part));
  }
  std::string joined = absl::StrJoin(parts, ", ");
  if (indices.size() > kMaxIndicesShown) {
    absl::StrAppendFormat(&joined, ", +%zu more",
                          indices.size() - kMaxIndicesShown);
  }
  return joined;
}

std::string AreaLabel(int id) {
  return zelda3::GetOverworldMapLabel(id);
}
std::string RoomLabel(int id) {
  return zelda3::GetRoomLabel(id);
}
std::string ItemLabel(int id) {
  return zelda3::GetItemReceiptLabel(static_cast<uint8_t>(id));
}

template <typename EventT>
void PublishNavigationEvent(EventT event) {
  if (auto* bus = ContentRegistry::Context::event_bus()) {
    bus->Publish(event);
  }
}

// Plain-language lines for one reference, shown under its location.
std::vector<std::string> DescribeReference(const MessageReference& ref) {
  std::vector<std::string> lines;
  if (ref.kind == MessageRefKind::kNpcRoster) {
    if (!ref.npc_id.empty()) {
      std::string npc_line = absl::StrCat("NPC: ", ref.npc_id);
      if (!ref.npc_role.empty()) {
        absl::StrAppend(&npc_line, " (", ref.npc_role, ")");
      }
      if (ref.subtype >= 0) {
        absl::StrAppendFormat(&npc_line, "  sub $%02X", ref.subtype & 0xFF);
      }
      lines.push_back(std::move(npc_line));
    }
    if (ref.trade_step >= 0) {
      lines.push_back(ref.trade_step_label.empty()
                          ? absl::StrFormat("Trade step: $%02X", ref.trade_step)
                          : absl::StrFormat("Trade step: $%02X (%s)",
                                            ref.trade_step,
                                            ref.trade_step_label));
    }
  }
  if (ref.kind == MessageRefKind::kQuest) {
    if (!ref.quest_id.empty() || !ref.quest_category.empty()) {
      std::string qline = absl::StrCat("Quest ID: ", ref.quest_id);
      if (!ref.quest_category.empty()) {
        absl::StrAppend(&qline, " [", ref.quest_category, "]");
      }
      if (!ref.npc_id.empty()) {
        absl::StrAppend(&qline, "  NPC: ", ref.npc_id);
      }
      lines.push_back(std::move(qline));
    }
    if (!ref.required_items.empty()) {
      lines.push_back(
          absl::StrCat("Requires: ", absl::StrJoin(ref.required_items, ", ")));
    }
  }
  if (ref.kind == MessageRefKind::kStoryEvent) {
    if (!ref.scripts.empty()) {
      lines.push_back(
          absl::StrCat("Scripts: ", absl::StrJoin(ref.scripts, ", ")));
    }
  }
  if (ref.sprite_id >= 0 || !ref.sprite_expr.empty()) {
    std::string name = ref.sprite_expr;
    if (name.empty()) {
      name = zelda3::GetSpriteLabel(ref.sprite_id);
    }
    lines.push_back(ref.sprite_id >= 0 ? absl::StrFormat("Sprite: %s ($%02X)",
                                                         name, ref.sprite_id)
                                       : absl::StrFormat("Sprite: %s", name));
  }
  if (!ref.overworld_areas.empty()) {
    lines.push_back(
        absl::StrCat("Area: ", JoinIndices(ref.overworld_areas, &AreaLabel)));
  }
  if (!ref.rooms.empty()) {
    lines.push_back(absl::StrCat("Room: ", JoinIndices(ref.rooms, &RoomLabel)));
  }
  if (!ref.indices.empty()) {
    switch (ref.kind) {
      case MessageRefKind::kSign:
        lines.push_back(
            absl::StrCat("Areas: ", JoinIndices(ref.indices, &AreaLabel)));
        break;
      case MessageRefKind::kTelepathy:
        lines.push_back(
            absl::StrCat("Rooms: ", JoinIndices(ref.indices, &RoomLabel)));
        break;
      case MessageRefKind::kItem:
        lines.push_back(
            absl::StrCat("Items: ", JoinIndices(ref.indices, &ItemLabel)));
        break;
      default:
        lines.push_back(
            absl::StrCat("Entry: ", JoinIndices(ref.indices, nullptr)));
        break;
    }
  }
  if (!ref.gates.empty()) {
    lines.push_back(absl::StrCat("When: ", absl::StrJoin(ref.gates, "; ")));
  }
  if (!ref.comment.empty()) {
    lines.push_back(absl::StrCat("Comment: ", ref.comment));
  }
  return lines;
}

std::string ReferenceSummary(const MessageReference& ref) {
  std::string text =
      absl::StrFormat("%s  %s", MessageRefKindName(ref.kind), ref.Location());
  if (!ref.routine.empty()) {
    absl::StrAppend(&text, "  ", ref.routine);
  }
  if (!ref.detail.empty()) {
    absl::StrAppend(&text, "  (", ref.detail, ")");
  }
  for (const auto& line : DescribeReference(ref)) {
    absl::StrAppend(&text, "\n    ", line);
  }
  if (ref.high_byte_assumed) {
    absl::StrAppend(&text, "\n    High byte not loaded here; assumed $00");
  }
  return text;
}

}  // namespace

std::optional<std::filesystem::path> MessageEditor::ContextSourceRoot() const {
  const auto* project = dependencies_.project;
  if (project != nullptr && !project->code_folder.empty()) {
    const std::filesystem::path folder(
        project->GetAbsolutePath(project->code_folder));
    std::error_code error;
    if (std::filesystem::is_directory(folder, error)) {
      return folder;
    }
  }
  return ProjectRootPath();
}

std::string MessageEditor::ContextIndexKey() const {
  const auto root = ContextSourceRoot();
  return absl::StrFormat(
      "%s|%s|%p",
      dependencies_.project ? dependencies_.project->filepath : std::string(),
      root ? root->string() : std::string(), static_cast<const void*>(rom_));
}

void MessageEditor::EnsureContextIndexBuilt() {
  if (context_index_built_ && context_index_key_ == ContextIndexKey()) {
    return;
  }
  RebuildContextIndex();
}

void MessageEditor::RebuildContextIndex() {
  const absl::Time start = absl::Now();
  context_index_built_ = true;
  context_index_key_ = ContextIndexKey();
  context_index_.Clear();

  size_t files = 0;
  if (const auto root = ContextSourceRoot()) {
    const auto sources = CollectAsmSources(*root);
    files = sources.size();
    context_index_.AddAsmSources(sources);
    context_index_.LoadProjectDataFiles(*root);
  }
  if (context_index_.registry_entries().empty() && HasMessageSourceLayout()) {
    if (const auto bundle = ResolveCanonicalBundlePath(); bundle.ok()) {
      context_index_.LoadMessageRegistryFile(bundle->parent_path() /
                                             "message_registry.json");
    }
  }
  bool rom_tables = false;
  if (rom_ != nullptr && rom_->is_loaded()) {
    const bool expanded_signs =
        zelda3::OverworldVersionHelper::SupportsExpandedSpace(
            zelda3::OverworldVersionHelper::GetVersion(*rom_));
    const auto room_layout = zelda3::ResolveDungeonRoomLayout(rom_->vector());
    context_index_.AddRomTables(
        rom_->data(), rom_->size(),
        room_layout.ok() ? DefaultMessageRomTables(expanded_signs, *room_layout)
                         : DefaultMessageRomTables(expanded_signs));
    rom_tables = true;
  }
  context_index_status_ =
      absl::StrFormat("%zu references from %zu ASM files%s%s (%.2f s)",
                      context_index_.references().size(), files,
                      rom_tables ? ", ROM tables" : "",
                      !context_index_.quests().empty() ||
                              !context_index_.registry_entries().empty()
                          ? ", project JSON metadata"
                          : "",
                      absl::ToDoubleSeconds(absl::Now() - start));
  LoadMessageNotes();
}

std::string MessageEditor::SharedNoteFor(int display_id) const {
  const auto it = message_notes_.find(display_id);
  return it != message_notes_.end() ? it->second : std::string();
}

bool MessageEditor::RowPassesUsageFilter(const MessageRow& row) const {
  const auto filter = static_cast<MessageUsageFilter>(list_usage_filter_);
  if (filter == MessageUsageFilter::kAll) {
    return true;
  }
  const int id = row.display_id;
  const std::string_view contents = ContentsForDisplayId(id);
  const bool has_sprite_or_npc = context_index_.HasSpriteOrNpcRef(id);
  const bool has_quest_or_story = context_index_.HasQuestOrStoryRef(id);
  const bool has_shared_note = !SharedNoteFor(id).empty();
  const bool is_placeholder = IsPlaceholderMessageText(contents) ||
                              catalog_.IsReservedSlot(id) ||
                              context_index_.IsRegistryPlaceholder(id);
  const bool has_any_ref = context_index_.HasAnyRef(id);

  const auto* compare_layer = ActiveCompareLayer();
  const auto* target_layer = ActiveTargetLocaleLayer();
  const bool changed_vs_compare =
      MessageDiffersFromVersion(contents, compare_layer, id);
  const bool is_untranslated =
      MessageIsUntranslated(contents, target_layer, id);

  bool has_token_mismatch = false;
  bool has_pixel_overflow = false;
  if (filter == MessageUsageFilter::kTokenMismatch) {
    if (target_layer != nullptr) {
      if (const std::string* target_text = target_layer->Find(id)) {
        has_token_mismatch =
            !CheckMessageTokenParity(contents, *target_text).ok;
      }
    } else if (compare_layer != nullptr) {
      if (const std::string* compare_text = compare_layer->Find(id)) {
        has_token_mismatch =
            !CheckMessageTokenParity(*compare_text, contents).ok;
      }
    }
  } else if (filter == MessageUsageFilter::kPixelOverflow) {
    std::string_view measured = contents;
    const MessageCharmap* charmap =
        active_charmap_.empty() ? nullptr : &active_charmap_;
    if (target_layer != nullptr) {
      if (const std::string* target_text = target_layer->Find(id)) {
        measured = *target_text;
        if (!target_layer->charmap.empty()) {
          charmap = &target_layer->charmap;
        }
      }
    }
    has_pixel_overflow =
        HasMessagePixelOverflow(measured, message_preview_.width_array, charmap,
                                &message_preview_.all_dictionaries_);
  }

  return MessageUsageFilterMatches(
      filter, has_sprite_or_npc, has_quest_or_story, has_shared_note,
      is_placeholder, has_any_ref, changed_vs_compare, is_untranslated,
      has_token_mismatch, has_pixel_overflow);
}

void MessageEditor::LoadMessageNotes() {
  message_notes_.clear();
  message_notes_path_.clear();
  message_notes_problem_.clear();
  notes_buffer_id_ = -1;
  if (!HasMessageSourceLayout()) {
    message_notes_problem_ =
        tr("Notes need a project with a canonical message source.");
    return;
  }
  const auto bundle = ResolveCanonicalBundlePath();
  if (!bundle.ok()) {
    message_notes_problem_ = std::string(bundle.status().message());
    return;
  }
  const auto path = bundle->parent_path() / kMessageNotesFileName;
  auto notes = LoadMessageNotesFile(path);
  if (!notes.ok()) {
    // Keep the path empty so a save cannot replace a file we could not read.
    message_notes_problem_ =
        absl::StrCat("Notes are read-only until this file is fixed: ",
                     notes.status().message());
    return;
  }
  message_notes_ = *std::move(notes);
  message_notes_path_ = path;
}

void MessageEditor::CommitMessageNote(int display_id) {
  if (message_notes_path_.empty()) {
    return;
  }
  const auto it = message_notes_.find(display_id);
  const std::string previous =
      it == message_notes_.end() ? std::string() : it->second;
  if (previous == notes_buffer_) {
    return;
  }
  auto updated = message_notes_;
  if (notes_buffer_.empty()) {
    updated.erase(display_id);
  } else {
    updated[display_id] = notes_buffer_;
  }
  const auto status = SaveMessageNotesFile(message_notes_path_, updated);
  if (status.ok()) {
    message_notes_ = std::move(updated);
  }
  if (dependencies_.toast_manager == nullptr) {
    return;
  }
  if (!status.ok()) {
    dependencies_.toast_manager->Show(
        absl::StrFormat("Note not saved; it is kept in the editor. %s",
                        status.message()),
        ToastType::kError);
    return;
  }
  dependencies_.toast_manager->Show(
      absl::StrFormat("Saved note for $%04X to %s", display_id & 0xFFFF,
                      message_notes_path_.filename().string()),
      ToastType::kSuccess);
}

void MessageEditor::DrawMessageReferences(int display_id) {
  EnsureContextIndexBuilt();
  const auto refs = context_index_.ReferencesFor(display_id);
  const std::string header = absl::StrFormat(
      "%s (%zu)###message_where_used", tr("Where it's used"), refs.size());
  if (!ImGui::CollapsingHeader(header.c_str(),
                               ImGuiTreeNodeFlags_DefaultOpen)) {
    return;
  }
  if (ImGui::SmallButton(ICON_MD_REFRESH " Rescan")) {
    RebuildContextIndex();
    if (dependencies_.toast_manager) {
      dependencies_.toast_manager->Show(context_index_status_,
                                        ToastType::kInfo);
    }
  }
  if (ImGui::IsItemHovered()) {
    ImGui::SetTooltip("%s", tr("Scan the project's ASM files and the ROM "
                               "tables again, for example after a code "
                               "change."));
  }
  if (!refs.empty()) {
    ImGui::SameLine();
    if (ImGui::SmallButton(ICON_MD_CONTENT_COPY " Copy all")) {
      std::vector<std::string> blocks;
      blocks.reserve(refs.size());
      for (const auto* ref : refs) {
        blocks.push_back(ReferenceSummary(*ref));
      }
      const std::string text = absl::StrFormat(
          "$%04X\n%s\n", display_id & 0xFFFF, absl::StrJoin(blocks, "\n"));
      ImGui::SetClipboardText(text.c_str());
      if (dependencies_.toast_manager) {
        dependencies_.toast_manager->Show(
            absl::StrFormat("Copied %zu references", refs.size()),
            ToastType::kSuccess);
      }
    }
  }

  if (refs.empty()) {
    gui::TextWrapScope wrap_scope(0.0f);
    ImGui::TextDisabled(
        "%s", tr("No references found. Code that picks the ID at run time "
                 "(for example from a computed table index) is not listed."));
  }

  for (size_t i = 0; i < refs.size(); ++i) {
    const MessageReference& ref = *refs[i];
    gui::IdScope ref_id(static_cast<int>(i));
    ImGui::TextColored(gui::GetInfoColor(), "%s",
                       tr(MessageRefKindName(ref.kind)));
    if (!ref.routine.empty()) {
      ImGui::SameLine();
      ImGui::TextUnformatted(ref.routine.c_str());
    }
    if (!ref.detail.empty()) {
      ImGui::SameLine();
      ImGui::TextDisabled("%s", ref.detail.c_str());
    }

    const std::string location = ref.Location();
    ImGui::Indent();
    if (gui::SmallIconButton(ICON_MD_CONTENT_COPY "##copy_ref_loc")) {
      ImGui::SetClipboardText(location.c_str());
      if (dependencies_.toast_manager) {
        dependencies_.toast_manager->Show(
            absl::StrFormat("Copied %s", location), ToastType::kSuccess);
      }
    }
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip("%s", tr("Copy the file and line"));
    }
    ImGui::SameLine();
    ImGui::TextUnformatted(location.c_str());
    if (!ref.source_line.empty() && ImGui::IsItemHovered()) {
      ImGui::SetTooltip("%s", ref.source_line.c_str());
    }

    // Inline clickable jump chips for cross-editor navigation.
    bool drew_chip = false;
    auto next_chip = [&]() {
      if (drew_chip) {
        const float avail = ImGui::GetContentRegionAvail().x;
        if (avail > 72.0f) {
          ImGui::SameLine(0.0f, 4.0f);
        }
      }
      drew_chip = true;
    };

    if (ref.sprite_id >= 0 && ref.sprite_id <= 0xFF) {
      next_chip();
      const std::string chip = absl::StrFormat(
          "Sprite $%02X##jump_spr_%d", ref.sprite_id & 0xFF, ref.sprite_id);
      if (ImGui::SmallButton(chip.c_str())) {
        PublishNavigationEvent(JumpToSpriteDirectoryRequestEvent::Create(
            ref.sprite_id, dependencies_.session_id));
      }
      if (ImGui::IsItemHovered()) {
        const std::string name = zelda3::GetSpriteLabel(ref.sprite_id);
        ImGui::SetTooltip("Open Sprite Directory at $%02X%s%s",
                          ref.sprite_id & 0xFF, name.empty() ? "" : " ",
                          name.c_str());
      }
    }

    std::vector<int> map_targets = ref.overworld_areas;
    if (ref.kind == MessageRefKind::kSign) {
      for (int area : ref.indices) {
        if (std::find(map_targets.begin(), map_targets.end(), area) ==
            map_targets.end()) {
          map_targets.push_back(area);
        }
      }
    }
    for (size_t m = 0; m < map_targets.size() && m < kMaxIndicesShown; ++m) {
      const int area = map_targets[m];
      if (area < 0)
        continue;
      next_chip();
      const std::string chip =
          absl::StrFormat("Map $%02X##jump_map_%zu", area & 0xFF, m);
      if (ImGui::SmallButton(chip.c_str())) {
        PublishNavigationEvent(
            JumpToMapRequestEvent::Create(area, dependencies_.session_id));
      }
      if (ImGui::IsItemHovered()) {
        const std::string name = AreaLabel(area);
        ImGui::SetTooltip("Jump to Overworld Map $%02X%s%s", area & 0xFF,
                          name.empty() ? "" : " ", name.c_str());
      }
    }

    std::vector<int> room_targets = ref.rooms;
    if (ref.kind == MessageRefKind::kTelepathy) {
      for (int room : ref.indices) {
        if (std::find(room_targets.begin(), room_targets.end(), room) ==
            room_targets.end()) {
          room_targets.push_back(room);
        }
      }
    }
    for (size_t r = 0; r < room_targets.size() && r < kMaxIndicesShown; ++r) {
      const int room = room_targets[r];
      if (room < 0)
        continue;
      next_chip();
      const std::string chip =
          absl::StrFormat("Room $%03X##jump_room_%zu", room & 0xFFF, r);
      if (ImGui::SmallButton(chip.c_str())) {
        PublishNavigationEvent(
            JumpToRoomRequestEvent::Create(room, dependencies_.session_id));
      }
      if (ImGui::IsItemHovered()) {
        const std::string name = RoomLabel(room);
        ImGui::SetTooltip("Jump to Dungeon Room $%03X%s%s", room & 0xFFF,
                          name.empty() ? "" : " ", name.c_str());
      }
    }

    if (ref.kind == MessageRefKind::kStoryEvent && !ref.event_id.empty()) {
      next_chip();
      const std::string chip =
          absl::StrFormat("Event %s##jump_ev", ref.event_id);
      if (ImGui::SmallButton(chip.c_str())) {
        PublishNavigationEvent(JumpToStoryEventRequestEvent::Create(
            ref.event_id, dependencies_.session_id));
      }
      if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("Open Story Event Graph at %s (%s)",
                          ref.event_id.c_str(), ref.event_name.c_str());
      }
    }

    if (!ref.from_rom() && !ref.from_json() && !ref.routine.empty()) {
      next_chip();
      if (ImGui::SmallButton("ASM##jump_asm")) {
        PublishNavigationEvent(JumpToAssemblySymbolRequestEvent::Create(
            ref.routine, dependencies_.session_id));
      }
      if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("Jump to ASM symbol %s", ref.routine.c_str());
      }
    } else if (ref.kind == MessageRefKind::kStoryEvent &&
               !ref.scripts.empty()) {
      for (size_t s = 0; s < ref.scripts.size() && s < 4; ++s) {
        next_chip();
        const std::string chip = absl::StrFormat("ASM##jump_script_%zu", s);
        if (ImGui::SmallButton(chip.c_str())) {
          PublishNavigationEvent(JumpToAssemblySymbolRequestEvent::Create(
              ref.scripts[s], dependencies_.session_id));
        }
        if (ImGui::IsItemHovered()) {
          ImGui::SetTooltip("Jump to ASM script %s", ref.scripts[s].c_str());
        }
      }
    }

    {
      gui::TextWrapScope wrap_scope(0.0f);
      for (const auto& line : DescribeReference(ref)) {
        ImGui::TextDisabled("%s", line.c_str());
      }
      if (ref.high_byte_assumed) {
        ImGui::TextColored(gui::GetWarningColor(), "%s",
                           tr("The code loads only the low byte here; the high "
                              "byte is assumed to be $00."));
      }
    }
    ImGui::Unindent();
  }
  if (!context_index_status_.empty()) {
    ImGui::TextDisabled("%s", context_index_status_.c_str());
  }
}

void MessageEditor::DrawMessageNotes(int display_id) {
  EnsureContextIndexBuilt();
  if (!ImGui::CollapsingHeader(tr("Shared note"),
                               ImGuiTreeNodeFlags_DefaultOpen)) {
    return;
  }
  if (message_notes_path_.empty()) {
    gui::TextWrapScope wrap_scope(0.0f);
    ImGui::TextColored(gui::GetWarningColor(), "%s",
                       message_notes_problem_.c_str());
    return;
  }
  if (notes_buffer_id_ != display_id) {
    const auto it = message_notes_.find(display_id);
    notes_buffer_ = it == message_notes_.end() ? std::string() : it->second;
    notes_buffer_id_ = display_id;
  }
  ImGui::InputTextMultiline("##message_shared_note", &notes_buffer_,
                            ImVec2(-1.0f, ImGui::GetTextLineHeight() * 3.0f));
  if (ImGui::IsItemDeactivatedAfterEdit()) {
    CommitMessageNote(display_id);
  }
  if (ImGui::IsItemHovered()) {
    ImGui::SetTooltip(
        "%s", tr("Context for everyone, such as who says this and when. "
                 "Saved when you leave the box. Your review comment above "
                 "stays in your own review file."));
  }
  ImGui::TextDisabled("%s", message_notes_path_.filename().string().c_str());
}

}  // namespace yaze::editor
