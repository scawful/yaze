// New Message form: create an expanded message with a speaker sprite, a
// purpose, a draft and a shared note in one step. Sprite Directory ideas
// open this form through CreateMessageRequestEvent.

#include "message_editor.h"

#include <array>
#include <cstdlib>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "app/editor/message/message_list_query.h"
#include "app/editor/shell/feedback/toast_manager.h"
#include "app/gui/core/icons.h"
#include "app/gui/core/ui_helpers.h"
#include "imgui.h"
#include "imgui/misc/cpp/imgui_stdlib.h"
#include "util/i18n/tr.h"
#include "zelda3/resource_labels.h"

namespace yaze::editor {

namespace {

constexpr std::array<const char*, 5> kPurposePresets = {
    "Hint NPC", "Small quest NPC", "Story Event", "Sign", "Other"};

std::optional<int> ParseOptionalHexRange(std::string_view raw, int min_val,
                                         int max_val, bool* has_text) {
  raw = absl::StripAsciiWhitespace(raw);
  if (has_text != nullptr) {
    *has_text = !raw.empty();
  }
  if (raw.empty()) {
    return std::nullopt;
  }
  if (raw.size() >= 2 && raw[0] == '0' && (raw[1] == 'x' || raw[1] == 'X')) {
    raw.remove_prefix(2);
  } else if (raw[0] == '$') {
    raw.remove_prefix(1);
  }
  if (raw.empty()) {
    return std::nullopt;
  }
  const std::string digits(raw);
  char* end = nullptr;
  const long value = std::strtol(digits.c_str(), &end, 16);
  if (end == nullptr || *end != '\0' || value < min_val || value > max_val) {
    return std::nullopt;
  }
  return static_cast<int>(value);
}

const zelda3::SpriteDirectoryVariant* FindVariant(
    const zelda3::SpriteDirectoryEntry& entry, int subtype) {
  for (const auto& variant : entry.variants) {
    if (variant.subtype == subtype) {
      return &variant;
    }
  }
  return nullptr;
}

// "$73 Uncle", "$F5 Example (New)", "$73.02 Farore".
std::string SpeakerLabel(const zelda3::SpriteDirectoryEntry& entry,
                         int subtype) {
  if (subtype >= 0) {
    const auto* variant = FindVariant(entry, subtype);
    const std::string name = variant != nullptr && !variant->label.empty()
                                 ? variant->label
                                 : entry.DisplayName();
    return absl::StrFormat("$%02X.%02X %s", entry.id, subtype, name);
  }
  if (entry.status == zelda3::SpriteIdStatus::kVanilla) {
    return absl::StrFormat("$%02X %s", entry.id, entry.DisplayName());
  }
  return absl::StrFormat("$%02X %s (%s)", entry.id, entry.DisplayName(),
                         zelda3::SpriteIdStatusName(entry.status));
}

bool MatchesFilter(const std::string& lowered_filter, const std::string& text) {
  return lowered_filter.empty() ||
         absl::StrContains(absl::AsciiStrToLower(text), lowered_filter);
}

}  // namespace

void MessageEditor::OpenNewMessageForm() {
  OpenNewMessageForm(NewMessageRequest{});
}

void MessageEditor::OpenNewMessageForm(NewMessageRequest request) {
  if (request.author.empty()) {
    request.author = new_message_form_.last_author;
  }
  new_message_form_.map_id_input =
      request.overworld_map_id >= 0 && request.overworld_map_id <= 0xBF
          ? absl::StrFormat("$%02X", request.overworld_map_id)
          : std::string();
  new_message_form_.room_id_input =
      request.dungeon_room_id >= 0 && request.dungeon_room_id <= 0x13F
          ? absl::StrFormat("$%03X", request.dungeon_room_id)
          : std::string();
  new_message_form_.request = std::move(request);
  new_message_form_.speaker_filter.clear();
  new_message_form_.error.clear();
  new_message_form_.open = true;
  new_message_form_.focus_text = true;
}

const std::vector<zelda3::SpriteDirectoryEntry>&
MessageEditor::SpeakerDirectory() {
  const auto root = ContextSourceRoot();
  const std::string key = root.has_value() ? root->string() : std::string();
  if (speaker_directory_.empty() || key != speaker_directory_key_) {
    speaker_directory_problem_.clear();
    speaker_directory_ = zelda3::LoadSpriteDirectoryForCodeRoot(
        root.value_or(std::filesystem::path()), &speaker_directory_problem_);
    speaker_directory_key_ = key;
  }
  return speaker_directory_;
}

std::string MessageEditor::NewMessageNoteText() const {
  const auto& request = new_message_form_.request;
  std::vector<std::string> parts;
  if (request.sprite_id >= 0 && request.sprite_id < 256 &&
      speaker_directory_.size() == 256) {
    parts.push_back(absl::StrCat(
        "Speaker: ",
        SpeakerLabel(speaker_directory_[request.sprite_id], request.subtype)));
  } else if (request.sprite_id >= 0) {
    parts.push_back(absl::StrFormat("Speaker: $%02X", request.sprite_id));
  }
  if (!request.purpose.empty()) {
    parts.push_back(request.purpose);
  }
  if (request.overworld_map_id >= 0 && request.overworld_map_id <= 0xBF) {
    const std::string area =
        zelda3::GetOverworldMapLabel(request.overworld_map_id);
    parts.push_back(
        area.empty()
            ? absl::StrFormat("Map: $%02X", request.overworld_map_id)
            : absl::StrFormat("Map: $%02X %s", request.overworld_map_id, area));
  }
  if (request.dungeon_room_id >= 0 && request.dungeon_room_id <= 0x13F) {
    const std::string room = zelda3::GetRoomLabel(request.dungeon_room_id);
    parts.push_back(
        room.empty()
            ? absl::StrFormat("Room: $%03X", request.dungeon_room_id)
            : absl::StrFormat("Room: $%03X %s", request.dungeon_room_id, room));
  }
  if (!request.quest_or_event.empty()) {
    parts.push_back(absl::StrCat("Quest/Event: ", request.quest_or_event));
  }
  if (!request.where.empty()) {
    parts.push_back(absl::StrCat("Where: ", request.where));
  }
  if (!request.author.empty()) {
    parts.push_back(absl::StrCat("By ", request.author));
  }
  std::string text = absl::StrJoin(parts, " | ");
  if (!request.note.empty()) {
    if (!text.empty()) {
      text.push_back('\n');
    }
    absl::StrAppend(&text, request.note);
  }
  return text;
}

absl::StatusOr<int> MessageEditor::CreateMessageFromForm() {
  auto& form = new_message_form_;
  auto display_id_or = AddNewExpandedMessage();
  if (!display_id_or.ok()) {
    return display_id_or.status();
  }
  const int display_id = *display_id_or;
  std::vector<std::string> warnings;

  if (!form.request.text.empty()) {
    const auto status = PasteTextIntoCurrentMessage(form.request.text);
    if (!status.ok()) {
      warnings.push_back(
          absl::StrCat("Draft text not added: ", status.message()));
    }
  }

  const std::string note = NewMessageNoteText();
  if (!note.empty()) {
    if (message_notes_path_.empty()) {
      LoadMessageNotes();
    }
    if (message_notes_path_.empty()) {
      warnings.push_back(
          absl::StrCat("Note not saved: ", message_notes_problem_));
    } else {
      auto updated = message_notes_;
      updated[display_id] = note;
      const auto status = SaveMessageNotesFile(message_notes_path_, updated);
      if (status.ok()) {
        message_notes_ = std::move(updated);
        if (notes_buffer_id_ == display_id) {
          notes_buffer_id_ = -1;  // Reload the box from the saved note.
        }
      } else {
        warnings.push_back(absl::StrCat("Note not saved: ", status.message()));
      }
    }
  }

  if (form.request.on_created) {
    form.request.on_created(display_id);
  }
  if (!form.request.author.empty()) {
    form.last_author = form.request.author;
  }

  if (dependencies_.toast_manager != nullptr) {
    const std::string keep = ExpandedEditsAreSourceOwned()
                                 ? "Preview and Publish the ASM source to "
                                   "keep it"
                                 : "Save the ROM to keep it";
    std::string message =
        absl::StrFormat("Added message $%04X. %s.", display_id & 0xFFFF, keep);
    for (const auto& warning : warnings) {
      absl::StrAppend(&message, " ", warning);
    }
    dependencies_.toast_manager->Show(
        message, warnings.empty() ? ToastType::kSuccess : ToastType::kWarning,
        warnings.empty() ? 4.0f : 8.0f);
  }
  return display_id;
}

void MessageEditor::DrawNewMessageForm() {
  auto& form = new_message_form_;
  if (!form.open) {
    return;
  }
  auto& request = form.request;
  const auto& directory = SpeakerDirectory();

  const ImGuiViewport* viewport = ImGui::GetMainViewport();
  ImGui::SetNextWindowPos(viewport->GetCenter(), ImGuiCond_Appearing,
                          ImVec2(0.5f, 0.5f));
  ImGui::SetNextWindowSize(ImVec2(560.0f, 0.0f), ImGuiCond_Appearing);
  bool keep_open = true;
  const std::string title = absl::StrCat(
      ICON_MD_ADD_COMMENT " ", tr("New message"), "###message_new_form");
  if (!ImGui::Begin(
          title.c_str(), &keep_open,
          ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_AlwaysAutoResize)) {
    ImGui::End();
    form.open = keep_open;
    return;
  }

  ImGui::TextDisabled(
      "%s", tr("Adds a message after the last expanded ID. The speaker, "
               "purpose and note are saved as the message's shared note."));

  // Speaker: every sprite ID $00-$FF, with project variants under each.
  std::string preview = tr("None");
  if (request.sprite_id >= 0 && request.sprite_id < 256 &&
      directory.size() == 256) {
    preview = SpeakerLabel(directory[request.sprite_id], request.subtype);
  }
  if (ImGui::BeginCombo(tr("Speaker"), preview.c_str(),
                        ImGuiComboFlags_HeightLarge)) {
    if (ImGui::IsWindowAppearing()) {
      ImGui::SetKeyboardFocusHere();
    }
    ImGui::SetNextItemWidth(-1.0f);
    ImGui::InputTextWithHint("##speaker_filter", tr("Filter by ID or name"),
                             &form.speaker_filter);
    const std::string filter = absl::AsciiStrToLower(form.speaker_filter);
    if (ImGui::Selectable(tr("None"), request.sprite_id < 0)) {
      request.sprite_id = -1;
      request.subtype = -1;
    }
    for (const auto& entry : directory) {
      const std::string label = SpeakerLabel(entry, -1);
      bool any_variant_matches = false;
      for (const auto& variant : entry.variants) {
        any_variant_matches |= MatchesFilter(filter, variant.label);
      }
      if (!MatchesFilter(filter, label) && !any_variant_matches) {
        continue;
      }
      ImGui::PushID(entry.id);
      if (ImGui::Selectable(label.c_str(), request.sprite_id == entry.id &&
                                               request.subtype < 0)) {
        request.sprite_id = entry.id;
        request.subtype = -1;
      }
      for (const auto& variant : entry.variants) {
        const std::string variant_label =
            absl::StrCat("    ", SpeakerLabel(entry, variant.subtype));
        ImGui::PushID(variant.subtype);
        if (ImGui::Selectable(variant_label.c_str(),
                              request.sprite_id == entry.id &&
                                  request.subtype == variant.subtype)) {
          request.sprite_id = entry.id;
          request.subtype = variant.subtype;
        }
        if (!variant.placement_notes.empty() && ImGui::IsItemHovered()) {
          ImGui::SetTooltip("%s", variant.placement_notes.c_str());
        }
        ImGui::PopID();
      }
      ImGui::PopID();
    }
    ImGui::EndCombo();
  }
  if (!speaker_directory_problem_.empty()) {
    ImGui::TextColored(gui::GetWarningColor(), "%s",
                       speaker_directory_problem_.c_str());
  }

  const char* purpose_preview =
      request.purpose.empty() ? tr("Choose...") : request.purpose.c_str();
  if (ImGui::BeginCombo(tr("Purpose"), purpose_preview)) {
    for (const char* preset : kPurposePresets) {
      if (ImGui::Selectable(preset, request.purpose == preset)) {
        request.purpose = preset;
      }
    }
    ImGui::EndCombo();
  }
  ImGui::InputTextWithHint(tr("Where"), tr("Area, room or quest step"),
                           &request.where);

  const float half_field =
      std::max(100.0f, (ImGui::GetContentRegionAvail().x - 16.0f) * 0.35f);
  ImGui::SetNextItemWidth(half_field);
  ImGui::InputTextWithHint(tr("Overworld Map ID"), "$00-$BF",
                           &form.map_id_input);
  bool has_map_input = false;
  const auto parsed_map =
      ParseOptionalHexRange(form.map_id_input, 0x00, 0xBF, &has_map_input);
  request.overworld_map_id = parsed_map.value_or(-1);
  if (has_map_input && !parsed_map.has_value()) {
    ImGui::SameLine();
    ImGui::TextColored(gui::GetWarningColor(), "%s", tr("Range $00-$BF"));
  } else if (parsed_map.has_value()) {
    const std::string map_name = zelda3::GetOverworldMapLabel(*parsed_map);
    if (!map_name.empty()) {
      ImGui::SameLine();
      ImGui::TextDisabled("%s", map_name.c_str());
    }
  }

  ImGui::SetNextItemWidth(half_field);
  ImGui::InputTextWithHint(tr("Dungeon Room ID"), "$000-$13F",
                           &form.room_id_input);
  bool has_room_input = false;
  const auto parsed_room =
      ParseOptionalHexRange(form.room_id_input, 0x000, 0x13F, &has_room_input);
  request.dungeon_room_id = parsed_room.value_or(-1);
  if (has_room_input && !parsed_room.has_value()) {
    ImGui::SameLine();
    ImGui::TextColored(gui::GetWarningColor(), "%s", tr("Range $000-$13F"));
  } else if (parsed_room.has_value()) {
    const std::string room_name = zelda3::GetRoomLabel(*parsed_room);
    if (!room_name.empty()) {
      ImGui::SameLine();
      ImGui::TextDisabled("%s", room_name.c_str());
    }
  }

  ImGui::InputTextWithHint(tr("Quest / Story Event"),
                           tr("e.g. EV-011 or side_ranch_powdered_malon"),
                           &request.quest_or_event);
  ImGui::InputTextWithHint(tr("Author"), tr("Who proposed it"),
                           &request.author);

  ImGui::TextUnformatted(tr("Draft text"));
  if (form.focus_text) {
    ImGui::SetKeyboardFocusHere();
    form.focus_text = false;
  }
  ImGui::InputTextMultiline("##new_message_text", &request.text,
                            ImVec2(-1.0f, ImGui::GetTextLineHeight() * 6.0f));
  ImGui::TextDisabled(
      "%s", tr("Same markup as the editor, e.g. [K] waits for a button. "
               "Leave empty to write it later."));

  // Live ALTTP Text Validator & 1-click smart-punctuation normalization.
  const auto unsupported = FindUnsupportedMessageChars(request.text);
  const auto line_warnings = ValidateMessageLineWidths(request.text);
  const std::string normalized_draft = NormalizeAlttpPunctuation(request.text);
  const bool can_normalize_draft = normalized_draft != request.text;
  if (!unsupported.empty() || !line_warnings.empty()) {
    if (!unsupported.empty()) {
      ImGui::TextColored(gui::GetWarningColor(),
                         tr("Unsupported ALTTP characters (%zu):"),
                         unsupported.size());
      if (can_normalize_draft) {
        ImGui::SameLine();
        if (ImGui::SmallButton(ICON_MD_AUTO_FIX_HIGH
                               " Normalize punctuation##new_msg_norm")) {
          request.text = normalized_draft;
        }
      }
      for (size_t i = 0; i < unsupported.size() && i < 6; ++i) {
        const auto& issue = unsupported[i];
        if (!issue.suggestion.empty()) {
          ImGui::BulletText("Line %d: '%s' -> '%s'", issue.line,
                            issue.sequence.c_str(), issue.suggestion.c_str());
        } else {
          ImGui::BulletText("Line %d: '%s' (not in ALTTP font)", issue.line,
                            issue.sequence.c_str());
        }
      }
      if (unsupported.size() > 6) {
        ImGui::TextDisabled("+%zu more unsupported characters",
                            unsupported.size() - 6);
      }
    }
    if (!line_warnings.empty()) {
      ImGui::TextColored(gui::GetWarningColor(), tr("Lines over 32 chars:"));
      for (const auto& warning : line_warnings) {
        ImGui::BulletText("%s", warning.c_str());
      }
    }
  } else if (!request.text.empty()) {
    ImGui::TextColored(gui::GetSuccessColor(), ICON_MD_CHECK_CIRCLE " %s",
                       tr("ALTTP font & 32-char line width OK"));
  }
  ImGui::TextUnformatted(tr("Note"));
  ImGui::InputTextMultiline("##new_message_note", &request.note,
                            ImVec2(-1.0f, ImGui::GetTextLineHeight() * 3.0f));

  const std::string note_preview = NewMessageNoteText();
  if (!note_preview.empty()) {
    ImGui::TextDisabled("%s", tr("Shared note:"));
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextWrapped("%s", note_preview.c_str());
    ImGui::PopTextWrapPos();
  }

  const std::string blocked = NewMessageBlockedReason();
  if (!blocked.empty()) {
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextColored(gui::GetWarningColor(), "%s", blocked.c_str());
    ImGui::PopTextWrapPos();
  }
  if (!form.error.empty()) {
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextColored(gui::GetErrorColor(), "%s", form.error.c_str());
    ImGui::PopTextWrapPos();
  }

  ImGui::Separator();
  ImGui::BeginDisabled(!blocked.empty());
  const std::string create_label =
      absl::StrCat(ICON_MD_ADD " ", tr("Create message"));
  const bool create = ImGui::Button(create_label.c_str());
  ImGui::EndDisabled();
  ImGui::SameLine();
  const bool cancel =
      ImGui::Button(tr("Cancel")) ||
      (ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) &&
       ImGui::IsKeyPressed(ImGuiKey_Escape, false));
  ImGui::End();

  if (create) {
    const auto result = CreateMessageFromForm();
    if (result.ok()) {
      form.open = false;
      form.request = {};
      form.map_id_input.clear();
      form.room_id_input.clear();
    } else {
      form.error = std::string(result.status().message());
    }
    return;
  }
  if (cancel || !keep_open) {
    form.open = false;
  }
}

}  // namespace yaze::editor
