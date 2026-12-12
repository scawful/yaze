#include "app/editor/dungeon/dungeon_abyss_gbc_controls.h"

#include <algorithm>
#include <system_error>

#include "absl/strings/str_format.h"
#include "app/gui/core/icons.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/ui_helpers.h"
#include "app/gui/widgets/centered_icon_button.h"
#include "core/project.h"
#include "hacks/oracle/room_preview_rules.h"
#include "imgui/imgui.h"
#include "zelda3/dungeon/room.h"

namespace yaze {
namespace editor {

namespace abyss = zelda3::abyss_gbc;

void DungeonAbyssGbcController::SetProject(
    const project::YazeProject* project) {
  project_ = project;
  abyss_override_.reset();
  loaded_ = false;
  config_.reset();
  coverage_.reset();
  views_.clear();
  view_errors_.clear();
  edit_room_ = -1;
  message_.clear();
  ++generation_;
}

bool DungeonAbyssGbcController::available() {
  EnsureLoaded();
  return config_.has_value();
}

bool DungeonAbyssGbcController::UsesAbyssWorld(int room_id) {
  EnsureLoaded();
  if (!config_)
    return false;
  if (abyss_override_.has_value())
    return *abyss_override_;
  return config_->StyleForRoom(room_id).style != nullptr;
}

void DungeonAbyssGbcController::SetWorldOverride(std::optional<bool> abyss) {
  if (abyss_override_ != abyss) {
    abyss_override_ = abyss;
    ++generation_;
  }
}

void DungeonAbyssGbcController::EnsureLoaded() {
  if (!loaded_) {
    Reload();
  }
}

void DungeonAbyssGbcController::Reload() {
  loaded_ = true;
  config_.reset();
  coverage_.reset();
  views_.clear();
  view_errors_.clear();
  data_dir_.clear();
  ++generation_;
  if (project_ == nullptr || project_->code_folder.empty()) {
    load_status_ = absl::NotFoundError("No project code folder");
    return;
  }
  data_dir_ =
      std::filesystem::path(project_->GetAbsolutePath(project_->code_folder)) /
      abyss::kDataDirRelative;
  std::error_code ec;
  if (!std::filesystem::exists(data_dir_ / abyss::kStylesFileName, ec)) {
    load_status_ = absl::NotFoundError("No Abyss GBC styles.json");
    return;
  }
  auto config =
      abyss::StyleConfig::LoadFile(data_dir_ / abyss::kStylesFileName);
  if (!config.ok()) {
    load_status_ = config.status();
    return;
  }
  config_ = std::move(*config);
  auto coverage =
      abyss::Coverage::LoadFile(data_dir_ / abyss::kCoverageFileName);
  if (coverage.ok()) {
    coverage_ = std::move(*coverage);
    load_status_ = absl::OkStatus();
  } else {
    // styles.json alone still supports editing; the view needs coverage.
    load_status_ = coverage.status();
  }
}

std::shared_ptr<const abyss::StyleView> DungeonAbyssGbcController::ViewForStyle(
    const std::string& name) {
  if (auto it = views_.find(name); it != views_.end()) {
    return it->second;
  }
  if (view_errors_.count(name) != 0 || !coverage_.has_value()) {
    return nullptr;
  }
  const auto* coverage_style = coverage_->FindStyle(name);
  if (coverage_style == nullptr) {
    view_errors_[name] = absl::FailedPreconditionError(absl::StrFormat(
        "coverage.json has no '%s' style yet; regenerate", name));
    return nullptr;
  }
  auto view = abyss::BuildStyleView(data_dir_, *coverage_style);
  if (!view.ok()) {
    view_errors_[name] = view.status();
    return nullptr;
  }
  return views_
      .emplace(name, std::make_shared<const abyss::StyleView>(std::move(*view)))
      .first->second;
}

std::string DungeonAbyssGbcController::GeneratedStyleForRoom(
    int room_id) const {
  if (!coverage_.has_value()) {
    return "";
  }
  for (const auto& [name, style] : coverage_->styles()) {
    if (std::find(style.rooms.begin(), style.rooms.end(), room_id) !=
        style.rooms.end()) {
      return name;
    }
  }
  return "";
}

void DungeonAbyssGbcController::ApplyToRoom(zelda3::Room& room) {
  const bool abyss = UsesAbyssWorld(room.id());
  auto& applied = applied_[room.id()];
  if (applied.generation != generation_ || applied.rom != room.rom()) {
    applied.view.reset();
    if (abyss) {
      const auto assignment = config_->StyleForRoom(room.id());
      if (assignment.style)
        applied.view = ViewForStyle(assignment.style->name);
      if (applied.view && room.id() == 0xAC && room.rom() && project_) {
        auto meta = zelda3::LoadWallKitMetadata(*room.rom());
        if (meta.ok()) {
          auto header = zelda3::room_preview_rules::AbyssHeader(
              room.id(), room.rom()->vector(), *meta,
              project_->GetAbsolutePath(project_->code_folder));
          if (header) {
            auto local = std::make_shared<abyss::StyleView>(*applied.view);
            local->header = header;
            applied.view = std::move(local);
          }
        }
      }
    }
    applied.generation = generation_;
    applied.rom = room.rom();
  }
  room.SetAbyssWorldPreview(abyss);
  room.SetAbyssStylePreview(applied.view);
}

absl::Status DungeonAbyssGbcController::ApplyNamedStylePreview(
    zelda3::Room& room, std::string_view style_name) {
  EnsureLoaded();
  if (style_name.empty()) {
    room.SetAbyssStylePreview(nullptr);
    room.LoadRoomGraphics();
    room.RenderRoomGraphics();
    return absl::OkStatus();
  }
  const std::string key(style_name);
  auto view = ViewForStyle(key);
  if (!view) {
    if (auto it = view_errors_.find(key); it != view_errors_.end()) {
      return it->second;
    }
    return absl::NotFoundError(
        absl::StrFormat("Style '%s' is unavailable", key));
  }
  room.SetAbyssStylePreview(std::move(view));
  room.LoadRoomGraphics();
  room.RenderRoomGraphics();
  return absl::OkStatus();
}

void DungeonAbyssGbcController::DrawRoomControls(zelda3::Room& room,
                                                 bool read_only) {
  EnsureLoaded();
  if (!config_.has_value()) {
    return;  // Not an Oracle project with Abyss GBC data.
  }
  // Open by default so the GBC/Kalyxo radio is obvious when Abyss data exists.
  if (!ImGui::CollapsingHeader(ICON_MD_GAMEPAD " Eon Abyss GBC##AbyssGbc",
                               ImGuiTreeNodeFlags_DefaultOpen)) {
    return;
  }
  const int room_id = room.id();
  const auto assignment = config_->StyleForRoom(room_id);
  const std::string current =
      assignment.style != nullptr ? assignment.style->name : "";

  // Explicit choices follow the global world flag ($7EF3CA == $40).
  ImGui::TextUnformatted("View:");
  ImGui::SameLine();
  if (ImGui::RadioButton("Auto##AbyssView", !abyss_override_.has_value())) {
    SetWorldOverride(std::nullopt);
  }
  if (ImGui::IsItemHovered()) {
    ImGui::SetTooltip(
        "Use Eon Abyss for rooms with an assigned GBC style "
        "and Kalyxo for all other rooms.");
  }
  ImGui::SameLine();
  if (ImGui::RadioButton("Kalyxo (SNES)##AbyssView",
                         abyss_override_ == false)) {
    SetWorldOverride(false);
  }
  ImGui::SameLine();
  if (ImGui::RadioButton("Eon Abyss (GBC)##AbyssView",
                         abyss_override_ == true)) {
    SetWorldOverride(true);
  }
  if (ImGui::IsItemHovered()) {
    ImGui::SetTooltip(
        "Preview only: swaps in the room style's generated GBC sheets and "
        "palette. Room data and the ROM are unchanged.");
  }
  const bool abyss = UsesAbyssWorld(room_id);
  if (abyss && !current.empty() && views_.count(current) == 0) {
    if (auto it = view_errors_.find(current); it != view_errors_.end()) {
      ImGui::TextColored(gui::GetWarningColor(), "%s",
                         std::string(it->second.message()).c_str());
    }
  }
  if (abyss && current.empty()) {
    ImGui::TextDisabled(
        "No GBC style assigned. Choose Kalyxo for primary-world overrides.");
  }

  // 2. Style assignment (styles.json).
  if (edit_room_ != room_id) {
    edit_room_ = room_id;
    edit_style_index_ = 0;
    const auto& styles = config_->styles();
    for (size_t i = 0; i < styles.size(); ++i) {
      if (styles[i].name == current) {
        edit_style_index_ = static_cast<int>(i) + 1;
      }
    }
    edit_voter_ = assignment.voter;
    message_.clear();
  }
  const auto& styles = config_->styles();
  auto style_label = [&](int index) -> std::string {
    if (index <= 0) {
      return "none (Kalyxo)";
    }
    const auto& style = styles[static_cast<size_t>(index - 1)];
    return absl::StrFormat("%s (style %d)", style.name, style.style_id);
  };

  {
    gui::DisabledScope disable_read_only(read_only);
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 12.0f);
    if (ImGui::BeginCombo("Style##AbyssStyle",
                          style_label(edit_style_index_).c_str())) {
      for (int i = 0; i <= static_cast<int>(styles.size()); ++i) {
        if (ImGui::Selectable(style_label(i).c_str(), edit_style_index_ == i)) {
          edit_style_index_ = i;
        }
      }
      ImGui::EndCombo();
    }
    ImGui::SameLine();
    {
      gui::DisabledScope disable_voter(edit_style_index_ == 0);
      ImGui::Checkbox("Voter##AbyssVoter", &edit_voter_);
    }
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
      ImGui::SetTooltip(
          "Voter rooms ('rooms') choose the style's shared GBC palette. "
          "Others ('more_rooms') only draw with it.");
    }

    const std::string target =
        edit_style_index_ == 0
            ? ""
            : styles[static_cast<size_t>(edit_style_index_ - 1)].name;
    const bool target_voter = !target.empty() && edit_voter_;
    const bool unchanged = target == current &&
                           (target.empty() || target_voter == assignment.voter);
    ImGui::SameLine();
    {
      gui::DisabledScope disable_apply(unchanged);
      if (ImGui::Button(ICON_MD_SAVE " Apply##AbyssApply")) {
        auto result = abyss::SetRoomStyleInFile(
            data_dir_ / abyss::kStylesFileName, room_id, target, target_voter);
        if (result.ok()) {
          message_ok_ = true;
          message_ = absl::StrFormat("styles.json: room %s -> %s",
                                     abyss::FormatRoomId(room_id),
                                     target.empty() ? "none" : target);
          Reload();
          edit_room_ = room_id;  // Keep the message for this room.
        } else {
          message_ok_ = false;
          message_ = std::string(result.status().message());
        }
      }
    }
  }
  ImGui::SameLine();
  if (gui::SmallIconButton(ICON_MD_REFRESH "##AbyssReload")) {
    Reload();
    edit_room_ = -1;
  }
  if (ImGui::IsItemHovered()) {
    ImGui::SetTooltip("Reload styles.json and coverage.json");
  }

  if (!message_.empty()) {
    ImGui::TextColored(
        message_ok_ ? gui::GetSuccessColor() : gui::GetErrorColor(), "%s",
        message_.c_str());
  }

  // 3. Generated data out of date for this room.
  const std::string generated = GeneratedStyleForRoom(room_id);
  if (coverage_.has_value() && generated != current) {
    ImGui::TextColored(gui::GetWarningColor(),
                       ICON_MD_WARNING
                       " Built data has %s; styles.json has %s. Regenerate:",
                       generated.empty() ? "none" : generated.c_str(),
                       current.empty() ? "none" : current.c_str());
  } else if (!coverage_.has_value()) {
    ImGui::TextColored(gui::GetWarningColor(),
                       ICON_MD_WARNING " coverage.json missing (%s)",
                       std::string(load_status_.message()).c_str());
  }
  if (!coverage_.has_value() || generated != current) {
    ImGui::TextDisabled("%s", abyss::kRegenerateCommand);
    ImGui::SameLine();
    if (gui::SmallIconButton(ICON_MD_CONTENT_COPY "##AbyssCopyRegen")) {
      ImGui::SetClipboardText(abyss::kRegenerateCommand);
    }
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip("Copy; run it from the Oracle of Secrets folder");
    }
  }
}

}  // namespace editor
}  // namespace yaze
