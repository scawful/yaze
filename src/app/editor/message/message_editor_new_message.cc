// New Message form: create an expanded message with a speaker sprite, a
// purpose, a draft and a shared note in one step. Sprite Directory ideas
// open this form through CreateMessageRequestEvent.

#include "message_editor.h"

#include <array>
#include <string>
#include <utility>
#include <vector>

#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "app/editor/shell/feedback/toast_manager.h"
#include "app/gui/core/icons.h"
#include "app/gui/core/ui_helpers.h"
#include "imgui.h"
#include "imgui/misc/cpp/imgui_stdlib.h"
#include "util/i18n/tr.h"

namespace yaze::editor {

namespace {

constexpr std::array<const char*, 4> kPurposePresets = {
    "Hint NPC", "Small quest NPC", "Sign", "Other"};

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
