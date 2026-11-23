#include "app/editor/dungeon/custom_object_create_dialog.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iterator>

#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/ui_helpers.h"
#include "imgui/imgui.h"
#include "util/i18n/tr.h"
#include "zelda3/dungeon/custom_object.h"

namespace yaze::editor {
namespace {

namespace fs = std::filesystem;
using zelda3::CustomObjectManager;
using zelda3::CustomObjectSlotState;

constexpr const char* kPopupId = "New custom object##custom_object_create";

std::string IdLabel(int object_id) {
  return absl::StrFormat("0x%02X  %s", object_id,
                         zelda3::CustomObjectHandlerLabel(object_id));
}

const char* StateLabel(CustomObjectSlotState state) {
  switch (state) {
    case CustomObjectSlotState::kSourceAndMapping:
      return tr("In source");
    case CustomObjectSlotState::kSourceOnly:
      return tr("Source only");
    case CustomObjectSlotState::kMappingOnly:
      return tr("Pending source");
  }
  return "";
}

void WrappedColored(const ImVec4& color, const std::string& text) {
  gui::StyleColorGuard color_guard(ImGuiCol_Text, color);
  gui::TextWrapScope wrap;
  ImGui::TextUnformatted(text.c_str());
}

// Read-only block with a Copy button.
void CopyableBlock(const char* id, const std::string& text) {
  ImGui::PushID(id);
  const float lines =
      static_cast<float>(std::count(text.begin(), text.end(), '\n') + 1);
  const float height = ImGui::GetTextLineHeightWithSpacing() * lines +
                       ImGui::GetStyle().WindowPadding.y * 2.0f;
  if (ImGui::BeginChild("##block", ImVec2(-1.0f, height),
                        ImGuiChildFlags_Borders,
                        ImGuiWindowFlags_HorizontalScrollbar)) {
    ImGui::TextUnformatted(text.c_str());
  }
  ImGui::EndChild();
  if (ImGui::SmallButton(tr("Copy"))) {
    ImGui::SetClipboardText(text.c_str());
  }
  ImGui::PopID();
}

}  // namespace

void CustomObjectCreateDialog::Open(int object_id) {
  object_id_ = object_id;
  open_requested_ = true;
}

void CustomObjectCreateDialog::Refresh() {
  paths_ = host_.project_paths
               ? host_.project_paths()
               : absl::StatusOr<CustomObjectProjectPaths>(
                     absl::FailedPreconditionError("Open a project first"));
  source_.reset();
  source_error_.clear();
  if (paths_.ok()) {
    if (paths_->code_folder.empty()) {
      source_error_ =
          "The project has no code folder, so object_handler.asm cannot be "
          "read or edited.";
    } else {
      auto tables = zelda3::LoadCustomObjectHandlerSource(paths_->code_folder);
      if (tables.ok()) {
        source_ = std::move(*tables);
      } else {
        source_error_ = std::string(tables.status().message());
      }
    }
  }

  const auto& manager = CustomObjectManager::Get();
  const zelda3::CustomObjectSourceTable* table =
      source_ ? source_->Find(object_id_) : nullptr;
  report_ = zelda3::BuildCustomObjectSlotReport(
      object_id_, table, manager.GetEffectiveFileList(object_id_));

  copy_choices_.clear();
  for (int id : CustomObjectManager::RuntimeObjectIds()) {
    const auto files = manager.GetEffectiveFileList(id);
    for (int s = 0; s < static_cast<int>(files.size()); ++s) {
      copy_choices_.push_back({id, s, files[s]});
    }
  }
  copy_index_ =
      std::clamp(copy_index_, 0,
                 std::max(0, static_cast<int>(copy_choices_.size()) - 1));
}

void CustomObjectCreateDialog::PlanSource() {
  plan_.reset();
  plan_error_.clear();
  if (!paths_.ok() || paths_->code_folder.empty()) {
    plan_error_ = source_error_.empty() ? "No code folder" : source_error_;
    return;
  }
  const fs::path handler =
      zelda3::CustomObjectHandlerSourcePath(paths_->code_folder);
  std::ifstream in(handler, std::ios::binary);
  if (!in) {
    plan_error_ = absl::StrCat("Cannot read ", handler.string());
    return;
  }
  const std::string text((std::istreambuf_iterator<char>(in)),
                         std::istreambuf_iterator<char>());
  auto plan = zelda3::PlanCustomObjectSourcePatch(
      text, object_id_, pending_subtype_, pending_filename_, pending_label_);
  if (plan.ok()) {
    plan_ = std::move(*plan);
  } else {
    plan_error_ = std::string(plan.status().message());
  }
}

bool CustomObjectCreateDialog::SubtypeAdmitted() const {
  return pending_subtype_ >= 0 &&
         pending_subtype_ <
             CustomObjectManager::RuntimeSubtypeCountForObject(object_id_);
}

absl::StatusOr<std::vector<uint8_t>> CustomObjectCreateDialog::BuildPayload()
    const {
  if (copy_existing_) {
    if (copy_index_ < 0 ||
        copy_index_ >= static_cast<int>(copy_choices_.size())) {
      return absl::FailedPreconditionError("Pick an object to copy");
    }
    const auto& choice = copy_choices_[copy_index_];
    auto asset = zelda3::LoadCustomObjectAsset(paths_->custom_objects_folder,
                                               choice.filename);
    if (!asset.ok()) return asset.status();
    return asset->source_bytes;
  }
  auto blank = zelda3::MakeBlankCustomObject(width_, height_);
  if (!blank.ok()) return blank.status();
  return zelda3::EncodeCustomObjectBinary(*blank);
}

void CustomObjectCreateDialog::Create() {
  error_.clear();
  status_.clear();
  auto bytes = BuildPayload();
  if (!bytes.ok()) {
    error_ = std::string(bytes.status().message());
    return;
  }
  zelda3::NewCustomObjectRequest request;
  request.custom_objects_folder = paths_->custom_objects_folder;
  request.object_id = object_id_;
  request.display_name = name_buffer_;
  request.bytes = std::move(*bytes);
  request.source = source_ ? source_->Find(object_id_) : nullptr;
  request.effective_mapping =
      CustomObjectManager::Get().GetEffectiveFileList(object_id_);
  const int id = object_id_;
  auto created = zelda3::CreateNewCustomObject(
      request, [this, id](const std::vector<std::string>& mapping) {
        return host_.commit_mapping(id, mapping);
      });
  if (!created.ok()) {
    error_ = std::string(created.status().message());
    return;
  }
  pending_subtype_ = created->subtype;
  pending_filename_ = created->names.filename;
  pending_label_ = created->names.label;
  created_path_ = created->path.string();
  status_ = absl::StrFormat(
      "Created %s as object 0x%02X subtype %02X. The project maps it now; "
      "save the project to keep the mapping.",
      created_path_, id, pending_subtype_);
  Refresh();
  PlanSource();
  stage_ = Stage::kSource;
}

std::optional<std::pair<int, int>> CustomObjectCreateDialog::Draw() {
  if (open_requested_) {
    ImGui::OpenPopup(kPopupId);
    open_requested_ = false;
  }
  ImGui::SetNextWindowSize(ImVec2(ImGui::GetFontSize() * 36.0f, 0.0f),
                           ImGuiCond_Appearing);
  if (!ImGui::BeginPopupModal(kPopupId, nullptr)) {
    return std::nullopt;
  }
  if (ImGui::IsWindowAppearing()) {
    stage_ = Stage::kConfigure;
    name_buffer_[0] = '\0';
    error_.clear();
    status_.clear();
    pending_subtype_ = -1;
    Refresh();
  }

  std::optional<std::pair<int, int>> result;
  if (stage_ == Stage::kConfigure) {
    DrawConfigure();
  } else {
    result = DrawSource();
  }
  ImGui::EndPopup();
  return result;
}

void CustomObjectCreateDialog::DrawOccupants() {
  const std::string header = absl::StrFormat(
      "%s (%d of %d)###occupants", tr("Subtypes in use"),
      static_cast<int>(report_.occupants.size()), report_.capacity);
  ImGui::SetNextItemOpen(!report_.next_free.has_value(), ImGuiCond_Appearing);
  if (!ImGui::CollapsingHeader(header.c_str())) return;
  if (report_.occupants.empty()) {
    ImGui::TextDisabled("%s", tr("No subtypes yet"));
    return;
  }
  constexpr ImGuiTableFlags kFlags = ImGuiTableFlags_RowBg |
                                     ImGuiTableFlags_BordersInnerH |
                                     ImGuiTableFlags_ScrollY;
  const float height = ImGui::GetTextLineHeightWithSpacing() *
                       std::min<float>(8.5f, report_.occupants.size() + 1.5f);
  if (!ImGui::BeginTable("##occupants", 4, kFlags, ImVec2(0.0f, height))) {
    return;
  }
  ImGui::TableSetupScrollFreeze(0, 1);
  ImGui::TableSetupColumn(tr("Sub"), ImGuiTableColumnFlags_WidthFixed);
  ImGui::TableSetupColumn(tr("Label"));
  ImGui::TableSetupColumn(tr("File"));
  ImGui::TableSetupColumn(tr("State"), ImGuiTableColumnFlags_WidthFixed);
  ImGui::TableHeadersRow();
  for (const auto& occupant : report_.occupants) {
    ImGui::PushID(occupant.subtype);
    ImGui::TableNextRow();
    ImGui::TableNextColumn();
    ImGui::Text("%02X", occupant.subtype);
    ImGui::TableNextColumn();
    ImGui::TextUnformatted(occupant.label.c_str());
    ImGui::TableNextColumn();
    ImGui::TextUnformatted(occupant.filename.c_str());
    ImGui::TableNextColumn();
    if (occupant.state == CustomObjectSlotState::kMappingOnly) {
      if (ImGui::SmallButton(tr("Pending source"))) {
        pending_subtype_ = occupant.subtype;
        pending_filename_ = occupant.filename;
        pending_label_ = occupant.label;
        created_path_.clear();
        status_.clear();
        error_.clear();
        PlanSource();
        stage_ = Stage::kSource;
      }
      if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("%s", tr("Show the Oracle source lines that declare "
                                   "this subtype"));
      }
    } else {
      ImGui::TextDisabled("%s", StateLabel(occupant.state));
    }
    ImGui::PopID();
  }
  ImGui::EndTable();
}

void CustomObjectCreateDialog::DrawConfigure() {
  if (!paths_.ok()) {
    WrappedColored(gui::GetErrorColor(), std::string(paths_.status().message()));
    if (ImGui::Button(tr("Close"))) ImGui::CloseCurrentPopup();
    return;
  }

  // 1. Object ID.
  ImGui::SetNextItemWidth(ImGui::GetFontSize() * 16.0f);
  if (ImGui::BeginCombo(tr("Object ID"), IdLabel(object_id_).c_str())) {
    for (int id : CustomObjectManager::RuntimeObjectIds()) {
      if (ImGui::Selectable(IdLabel(id).c_str(), id == object_id_) &&
          id != object_id_) {
        object_id_ = id;
        error_.clear();
        Refresh();
      }
    }
    ImGui::EndCombo();
  }

  if (report_.next_free.has_value()) {
    WrappedColored(gui::GetSuccessColor(),
                   absl::StrFormat("New subtype: %02X (%d of %d in use)",
                                   *report_.next_free,
                                   static_cast<int>(report_.occupants.size()),
                                   report_.capacity));
  } else {
    WrappedColored(gui::GetErrorColor(), report_.full_reason);
    gui::TextWrapScope wrap;
    ImGui::TextDisabled("%s",
                        zelda3::CustomObjectExpansionNote(object_id_).c_str());
  }
  if (!source_error_.empty()) {
    WrappedColored(gui::GetWarningColor(),
                   absl::StrCat(source_error_,
                                " Subtype checks use the yaze mapping only."));
  }
  DrawOccupants();

  const bool full = !report_.next_free.has_value();
  ImGui::Separator();
  {
    gui::DisabledScope disabled(full);
    // 2. Name.
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 16.0f);
    if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
    ImGui::InputTextWithHint(tr("Name"), tr("e.g. Crystal Pillar"),
                             name_buffer_, sizeof(name_buffer_));
  }
  auto names = zelda3::MakeCustomObjectNames(name_buffer_);
  if (name_buffer_[0] != '\0') {
    if (names.ok()) {
      ImGui::TextDisabled("%s", absl::StrFormat("File %s   Label .%s",
                                                names->filename, names->label)
                                    .c_str());
    } else {
      WrappedColored(gui::GetWarningColor(),
                     std::string(names.status().message()));
    }
  }

  // 3. Start blank or copy.
  {
    gui::DisabledScope disabled(full);
    int start = copy_existing_ ? 1 : 0;
    ImGui::RadioButton(tr("Blank"), &start, 0);
    ImGui::SameLine();
    {
      gui::DisabledScope no_copies(copy_choices_.empty());
      ImGui::RadioButton(tr("Copy of an existing object"), &start, 1);
    }
    copy_existing_ = start == 1;
    if (copy_existing_) {
      ImGui::SetNextItemWidth(ImGui::GetFontSize() * 20.0f);
      const std::string preview =
          copy_choices_.empty()
              ? std::string()
              : absl::StrFormat("0x%02X:%02X  %s",
                                copy_choices_[copy_index_].object_id,
                                copy_choices_[copy_index_].subtype,
                                copy_choices_[copy_index_].filename);
      if (ImGui::BeginCombo(tr("Copy from"), preview.c_str())) {
        for (int i = 0; i < static_cast<int>(copy_choices_.size()); ++i) {
          const auto& choice = copy_choices_[i];
          const std::string label =
              absl::StrFormat("0x%02X:%02X  %s##%d", choice.object_id,
                              choice.subtype, choice.filename, i);
          if (ImGui::Selectable(label.c_str(), i == copy_index_)) {
            copy_index_ = i;
          }
        }
        ImGui::EndCombo();
      }
    } else {
      ImGui::SetNextItemWidth(ImGui::GetFontSize() * 10.0f);
      ImGui::SliderInt(tr("Width (tiles)"), &width_, 1,
                       zelda3::kNewCustomObjectMaxTiles);
      ImGui::SetNextItemWidth(ImGui::GetFontSize() * 10.0f);
      ImGui::SliderInt(tr("Height (tiles)"), &height_, 1,
                       zelda3::kNewCustomObjectMaxTiles);
    }
  }

  ImGui::Separator();
  if (!error_.empty()) WrappedColored(gui::GetErrorColor(), error_);

  std::string blocked;
  if (full) {
    blocked = report_.full_reason;
  } else if (!names.ok()) {
    blocked = std::string(names.status().message());
  }
  {
    gui::DisabledScope disabled(!blocked.empty());
    if (ImGui::Button(tr("Create"))) Create();
  }
  if (!blocked.empty() &&
      ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
    ImGui::SetTooltip("%s", blocked.c_str());
  } else if (blocked.empty() && ImGui::IsItemHovered()) {
    ImGui::SetTooltip("%s", absl::StrFormat("Writes %s/%s and adds it to the "
                                            "project's [custom_objects] list",
                                            paths_->custom_objects_folder,
                                            names.ok() ? names->filename : "")
                                .c_str());
  }
  ImGui::SameLine();
  if (ImGui::Button(tr("Cancel"))) ImGui::CloseCurrentPopup();
}

std::optional<std::pair<int, int>> CustomObjectCreateDialog::DrawSource() {
  std::optional<std::pair<int, int>> result;
  if (!status_.empty()) WrappedColored(gui::GetSuccessColor(), status_);
  ImGui::Text("%s", absl::StrFormat("Object 0x%02X subtype %02X  .%s  (%s)",
                                    object_id_, pending_subtype_,
                                    pending_label_, pending_filename_)
                        .c_str());

  const bool admitted = SubtypeAdmitted();
  if (admitted) {
    WrappedColored(gui::GetSuccessColor(),
                   "object_handler.asm declares this subtype. It can be "
                   "edited and placed.");
  } else {
    WrappedColored(
        gui::GetWarningColor(),
        absl::StrFormat(
            "Pending source: until object_handler.asm declares subtype %02X, "
            "neither the game nor yaze can draw it, so it cannot be edited "
            "or placed yet.",
            pending_subtype_));
  }

  if (plan_.has_value()) {
    const std::string handler =
        zelda3::CustomObjectHandlerSourcePath(paths_->code_folder).string();
    const std::string data =
        (zelda3::CustomObjectSourceDataFolder(paths_->code_folder) /
         pending_filename_)
            .string();
    ImGui::SeparatorText(tr("Oracle source lines"));
    ImGui::TextDisabled("%s", absl::StrFormat("1. In %s, after the last dw "
                                              "line of %s.ObjOffset:",
                                              handler,
                                              zelda3::CustomObjectHandlerLabel(
                                                  object_id_))
                                  .c_str());
    CopyableBlock("offset", plan_->offset_line);
    ImGui::TextDisabled("%s", tr("2. After the last incbin of the same "
                                 "handler:"));
    CopyableBlock("data", plan_->data_lines);
    {
      gui::TextWrapScope wrap;
      ImGui::TextDisabled(
          "%s", absl::StrFormat("3. Copy the .bin to %s. The ROM build reads "
                                "that copy; later tile edits save to the "
                                "project bundle.",
                                data)
                    .c_str());
    }
    if (object_id_ == 0x32) {
      WrappedColored(gui::GetWarningColor(),
                     "yaze admits new 0x32 subtypes from the built ROM: "
                     "rebuild and reload the ROM after adding the source.");
    }

    const std::string button = absl::StrFormat(
        "Add to %s and Data/%s", handler, pending_filename_);
    if (ImGui::Button(button.c_str())) {
      error_.clear();
      auto asset = zelda3::LoadCustomObjectAsset(paths_->custom_objects_folder,
                                                 pending_filename_);
      if (!asset.ok()) {
        error_ = std::string(asset.status().message());
      } else {
        zelda3::CustomObjectSourceApplyRequest request;
        request.code_folder = paths_->code_folder;
        request.object_id = object_id_;
        request.subtype = pending_subtype_;
        request.filename = pending_filename_;
        request.label = pending_label_;
        request.asset_bytes = asset->source_bytes;
        auto applied = zelda3::ApplyCustomObjectSourcePatch(request);
        if (!applied.ok()) {
          error_ = std::string(applied.status().message());
        } else {
          host_.refresh_slots();
          status_ = absl::StrFormat(
              "Wrote %s%s.", applied->handler_path.string(),
              applied->data_created
                  ? absl::StrCat(" and ", applied->data_path.string())
                  : std::string(" (Data copy already identical)"));
          Refresh();
          PlanSource();
          if (SubtypeAdmitted()) {
            result = std::make_pair(object_id_, pending_subtype_);
            ImGui::CloseCurrentPopup();
          } else if (object_id_ != 0x32) {
            error_ =
                "The source was written but yaze did not admit the subtype; "
                "check that the project mapping matches object_handler.asm.";
          }
        }
      }
    }
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip("%s", tr("Edits Oracle source in the project's code "
                                 "folder. Nothing else is written."));
    }
  } else if (!admitted) {
    WrappedColored(gui::GetWarningColor(),
                   absl::StrCat("Source lines unavailable: ", plan_error_));
  }

  if (!error_.empty()) WrappedColored(gui::GetErrorColor(), error_);

  ImGui::Separator();
  {
    gui::DisabledScope disabled(!admitted);
    if (ImGui::Button(tr("Edit tiles"))) {
      result = std::make_pair(object_id_, pending_subtype_);
      ImGui::CloseCurrentPopup();
    }
  }
  if (!admitted && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
    ImGui::SetTooltip("%s", tr("Add the source lines first"));
  }
  ImGui::SameLine();
  if (ImGui::Button(tr("Back"))) {
    stage_ = Stage::kConfigure;
    error_.clear();
    Refresh();
  }
  ImGui::SameLine();
  if (ImGui::Button(tr("Close"))) ImGui::CloseCurrentPopup();
  return result;
}

}  // namespace yaze::editor
