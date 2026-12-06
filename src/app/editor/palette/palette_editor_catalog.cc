#include "app/editor/palette/palette_editor.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

#include "absl/strings/str_format.h"
#include "app/editor/palette/palette_category.h"
#include "app/editor/palette/palette_utility.h"
#include "app/editor/shell/feedback/toast_manager.h"
#include "app/gfx/resource/arena.h"
#include "app/gfx/util/palette_manager.h"
#include "app/gui/automation/widget_auto_register.h"
#include "app/gui/core/color.h"
#include "app/gui/core/icons.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/theme_manager.h"
#include "app/gui/core/ui_helpers.h"
#include "app/gui/widgets/themed_widgets.h"
#include "core/project.h"
#include "imgui/misc/cpp/imgui_stdlib.h"
#include "util/i18n/tr.h"
#include "zelda3/game_data.h"
#include "zelda3/palette_constants.h"

namespace yaze::editor {
namespace {

struct PresetTargetSpan {
  int palette_offset = 0;
  int target_count = 0;
  size_t preset_offset = 0;
};

int RowWidthForGroup(const std::string& group_name, int palette_size) {
  if (const auto* meta = zelda3::GetPaletteGroupMetadata(group_name.c_str())) {
    if (meta->colors_per_row > 0 && meta->colors_per_row <= palette_size) {
      return meta->colors_per_row;
    }
  }
  return std::max(0, palette_size);
}

bool GroupHasExplicitTransparent(const std::string& group_name) {
  return group_name == "hud" || group_name == "ow_mini_map";
}

PresetTargetSpan ComputePresetTargetSpan(const std::string& group_name,
                                         int palette_size, int selected_color,
                                         size_t preset_color_count) {
  PresetTargetSpan span;
  if (palette_size <= 0 || preset_color_count == 0) {
    return span;
  }
  const int row_width = RowWidthForGroup(group_name, palette_size);
  if (static_cast<int>(preset_color_count) > row_width + 1) {
    span.palette_offset = 0;
    span.target_count =
        std::min(palette_size, static_cast<int>(preset_color_count));
    span.preset_offset = 0;
    return span;
  }
  const int row_index =
      (selected_color >= 0 && selected_color < palette_size && row_width > 0)
          ? (selected_color / row_width)
          : 0;
  span.palette_offset = std::min(row_index * row_width, palette_size - 1);
  const bool skip_leading_transparent =
      !GroupHasExplicitTransparent(group_name) &&
      (row_width == 7 || row_width == 15) &&
      static_cast<int>(preset_color_count) == row_width + 1;
  span.preset_offset = skip_leading_transparent ? 1 : 0;
  const int available_palette = palette_size - span.palette_offset;
  const int available_preset =
      static_cast<int>(preset_color_count - span.preset_offset);
  span.target_count =
      std::min({row_width, available_palette, available_preset});
  return span;
}

}  // namespace

void PaletteEditor::RefreshPaletteCatalogIfChanged() {
  const auto* owner = project();
  const std::string path = owner ? owner->palette_catalog_file : "";
  const std::string descriptor = owner ? owner->filepath : "";
  if (owner != catalog_project_ || path != catalog_path_ ||
      descriptor != catalog_project_file_ ||
      dependencies_.session_id != catalog_session_id_)
    (void)ReloadPaletteCatalog();
}

absl::Status PaletteEditor::ReloadPaletteCatalog() {
  // Clear first: missing/invalid metadata cannot retain a prior session's names.
  palette_catalog_.reset();
  session_label_catalog_ = core::PaletteCatalog{};
  catalog_dirty_ = false;
  catalog_edit_key_.clear();
  catalog_edit_row_ = -1;
  list_rename_group_.clear();
  list_rename_index_ = -1;
  catalog_query_[0] = '\0';
  catalog_world_ = 0;
  catalog_use_ = 0;
  catalog_project_ = project();
  catalog_session_id_ = dependencies_.session_id;
  catalog_path_ = project() ? project()->palette_catalog_file : "";
  catalog_project_file_ = project() ? project()->filepath : "";
  if (catalog_path_.empty()) {
    catalog_status_ = absl::FailedPreconditionError(
        "No palette catalog is attached to this project.");
  } else {
    auto loaded = core::PaletteCatalog::LoadForProject(catalog_project_file_,
                                                       catalog_path_);
    catalog_status_ = loaded.status();
    if (loaded.ok()) {
      palette_catalog_ = std::move(*loaded);
    }
  }
  return catalog_status_;
}

const core::PaletteCatalog* PaletteEditor::ActiveLabelCatalog() const {
  return palette_catalog_ ? &*palette_catalog_ : &session_label_catalog_;
}

std::string PaletteEditor::GetPaletteLabel(const std::string& group_name,
                                           int palette_index) const {
  return ActiveLabelCatalog()->GetPaletteLabel(group_name, palette_index);
}

std::string PaletteEditor::GetSubpaletteLabel(const std::string& group_name,
                                              int palette_index,
                                              int row) const {
  return ActiveLabelCatalog()->GetSubpaletteLabel(group_name, palette_index,
                                                  row);
}

bool PaletteEditor::HasCustomPaletteLabel(const std::string& group_name,
                                          int palette_index) const {
  return ActiveLabelCatalog()->HasCustomPaletteLabel(group_name, palette_index);
}

bool PaletteEditor::HasCustomSubpaletteLabel(const std::string& group_name,
                                             int palette_index, int row) const {
  return ActiveLabelCatalog()->HasCustomSubpaletteLabel(group_name,
                                                        palette_index, row);
}

absl::Status PaletteEditor::SavePaletteCatalog() {
  if (catalog_project_file_.empty() || catalog_path_.empty()) {
    return absl::FailedPreconditionError(
        "No palette_catalog_file is configured for this project.");
  }
  if (!palette_catalog_) {
    if (!catalog_status_.ok() && !absl::IsNotFound(catalog_status_)) {
      return catalog_status_;
    }
    palette_catalog_ = session_label_catalog_;
    if (project() && !project()->name.empty()) {
      palette_catalog_->set_game_id(project()->name);
    }
    catalog_status_ = absl::OkStatus();
  }
  const auto status =
      palette_catalog_->SaveForProject(catalog_project_file_, catalog_path_);
  if (status.ok()) {
    catalog_dirty_ = false;
  } else {
    catalog_dirty_ = true;
  }
  return status;
}

absl::Status PaletteEditor::SetPaletteLabel(const std::string& group_name,
                                            int palette_index,
                                            const std::string& label) {
  if (!palette_catalog_ && !catalog_project_file_.empty() &&
      !catalog_path_.empty() && absl::IsNotFound(catalog_status_)) {
    palette_catalog_ = session_label_catalog_;
    if (project() && !project()->name.empty()) {
      palette_catalog_->set_game_id(project()->name);
    }
    catalog_status_ = absl::OkStatus();
  }
  if (palette_catalog_) {
    const auto st =
        palette_catalog_->SetPaletteLabel(group_name, palette_index, label);
    if (!st.ok()) {
      return st;
    }
    if (!catalog_project_file_.empty() && !catalog_path_.empty()) {
      return SavePaletteCatalog();
    }
    catalog_dirty_ = true;
    return absl::OkStatus();
  }
  return session_label_catalog_.SetPaletteLabel(group_name, palette_index,
                                                label);
}

absl::Status PaletteEditor::SetSubpaletteLabel(const std::string& group_name,
                                               int palette_index, int row,
                                               const std::string& label) {
  if (!palette_catalog_ && !catalog_project_file_.empty() &&
      !catalog_path_.empty() && absl::IsNotFound(catalog_status_)) {
    palette_catalog_ = session_label_catalog_;
    if (project() && !project()->name.empty()) {
      palette_catalog_->set_game_id(project()->name);
    }
    catalog_status_ = absl::OkStatus();
  }
  if (palette_catalog_) {
    const auto st = palette_catalog_->SetSubpaletteLabel(
        group_name, palette_index, row, label);
    if (!st.ok()) {
      return st;
    }
    if (!catalog_project_file_.empty() && !catalog_path_.empty()) {
      return SavePaletteCatalog();
    }
    catalog_dirty_ = true;
    return absl::OkStatus();
  }
  return session_label_catalog_.SetSubpaletteLabel(group_name, palette_index,
                                                   row, label);
}

void PaletteEditor::DrawPaletteCatalog() {
  if (ImGui::Button(tr("Reload catalog")))
    (void)ReloadPaletteCatalog();
  gui::AutoRegisterLastItem("button", "Reload palette catalog");
  ImGui::SameLine();
  if (!catalog_path_.empty() && absl::IsNotFound(catalog_status_)) {
    if (ImGui::Button(tr("Create palette_catalog.json"))) {
      const auto st = SavePaletteCatalog();
      if (!st.ok() && dependencies_.toast_manager) {
        dependencies_.toast_manager->Show(std::string(st.message()),
                                          ToastType::kError);
      }
    }
    ImGui::SameLine();
  }
  if (catalog_dirty_) {
    if (ImGui::Button(ICON_MD_SAVE " Save catalog")) {
      const auto st = SavePaletteCatalog();
      if (!st.ok() && dependencies_.toast_manager) {
        dependencies_.toast_manager->Show(std::string(st.message()),
                                          ToastType::kError);
      }
    }
    ImGui::SameLine();
  }
  ImGui::TextDisabled("%s", catalog_path_.empty()
                                ? tr("Session labels (no catalog attached)")
                                : catalog_path_.c_str());
  if (!catalog_status_.ok() && !palette_catalog_) {
    ImGui::TextWrapped("%s", std::string(catalog_status_.message()).c_str());
    return;
  }
  const auto* catalog = ActiveLabelCatalog();

  gui::SearchBox("##PaletteCatalogSearch", catalog_query_,
                 sizeof(catalog_query_),
                 tr("Search names, subpalettes, $hex, or sprites..."), -1.0f);
  static constexpr const char* worlds[] = {
      "", "light_world", "dark_world", "underworld", "special", "shared"};
  static constexpr const char* uses[] = {"",        "link_items", "npcs",
                                         "enemies", "bosses",     "environment",
                                         "hud",     "effects",    "mixed"};
  if (ImGui::CollapsingHeader(tr("Filters (World & Use)"))) {
    const float width = ImGui::GetContentRegionAvail().x;
    ImGui::SetNextItemWidth(width * 0.48f);
    ImGui::Combo(
        "World##PaletteCatalog", &catalog_world_,
        "All worlds\0Light World\0Dark World\0Underworld\0Special\0Shared\0");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(width * 0.48f);
    ImGui::Combo(
        "Use##PaletteCatalog", &catalog_use_,
        "All uses\0Link and "
        "items\0NPCs\0Enemies\0Bosses\0Environment\0HUD\0Effects\0Mixed\0");
  }
  const auto entries = catalog->Filter(catalog_query_, worlds[catalog_world_],
                                       uses[catalog_use_]);
  ImGui::TextDisabled(tr("%zu catalogued palette entries"), entries.size());
  ImGui::BeginChild("PaletteCatalogEntries");
  for (const auto* entry : entries) {
    gui::IdScope entry_scope(entry->key.c_str());
    const std::string header = absl::StrFormat("%s  [%s $%02X]", entry->name,
                                               entry->group, entry->index);
    const bool open = ImGui::CollapsingHeader(header.c_str());
    if (game_data()) {
      if (const auto* grp = game_data()->palette_groups.get_group(entry->group);
          grp && entry->index >= 0 &&
          entry->index < static_cast<int>(grp->size())) {
        palette_utility::DrawCompactSwatchStrip(grp->palette_ref(entry->index),
                                                8, ImVec2(12, 12));
      }
    }
    if (open) {
      // Inline palette name editor
      if (catalog_edit_key_ == entry->key && catalog_edit_row_ == -1) {
        ImGui::SetNextItemWidth(std::max(
            100.0f,
            ImGui::GetContentRegionAvail().x - ImGui::GetFrameHeight() * 2.5f));
        if (focus_catalog_edit_) {
          ImGui::SetKeyboardFocusHere();
          focus_catalog_edit_ = false;
        }
        const bool enter = ImGui::InputText(
            "##CatPalRename", catalog_edit_buf_, sizeof(catalog_edit_buf_),
            ImGuiInputTextFlags_EnterReturnsTrue |
                ImGuiInputTextFlags_AutoSelectAll);
        const bool esc = ImGui::IsItemFocused() &&
                         ImGui::IsKeyPressed(ImGuiKey_Escape, false);
        ImGui::SameLine();
        const bool ok_btn =
            gui::ThemedIconButton(ICON_MD_CHECK, "Save palette name");
        ImGui::SameLine();
        const bool cancel_btn =
            gui::ThemedIconButton(ICON_MD_CLOSE, "Cancel rename");
        if (enter || ok_btn) {
          const auto st =
              SetPaletteLabel(entry->group, entry->index, catalog_edit_buf_);
          if (!st.ok() && dependencies_.toast_manager) {
            dependencies_.toast_manager->Show(std::string(st.message()),
                                              ToastType::kError);
          }
          catalog_edit_key_.clear();
        } else if (esc || cancel_btn) {
          catalog_edit_key_.clear();
        }
      } else {
        ImGui::TextColored(gui::GetPrimaryVec4(), "%s", entry->name.c_str());
        ImGui::SameLine();
        if (gui::ThemedIconButton(ICON_MD_EDIT, "Rename palette")) {
          catalog_edit_key_ = entry->key;
          catalog_edit_row_ = -1;
          focus_catalog_edit_ = true;
          const size_t n =
              std::min(sizeof(catalog_edit_buf_) - 1, entry->name.size());
          std::memcpy(catalog_edit_buf_, entry->name.data(), n);
          catalog_edit_buf_[n] = '\0';
        }
      }

      const int row_count =
          core::PaletteCatalog::DefaultSubpaletteCount(entry->group);
      if (ImGui::TreeNode("Subpalette Row Labels")) {
        for (int r = 0; r < row_count; ++r) {
          gui::IdScope row_scope(r);
          const std::string cur_row_label =
              GetSubpaletteLabel(entry->group, entry->index, r);
          const bool custom_row =
              HasCustomSubpaletteLabel(entry->group, entry->index, r);
          if (catalog_edit_key_ == entry->key && catalog_edit_row_ == r) {
            ImGui::SetNextItemWidth(
                std::max(100.0f, ImGui::GetContentRegionAvail().x -
                                     ImGui::GetFrameHeight() * 2.5f));
            if (focus_catalog_edit_) {
              ImGui::SetKeyboardFocusHere();
              focus_catalog_edit_ = false;
            }
            const bool enter = ImGui::InputText(
                "##CatRowRename", catalog_edit_buf_, sizeof(catalog_edit_buf_),
                ImGuiInputTextFlags_EnterReturnsTrue |
                    ImGuiInputTextFlags_AutoSelectAll);
            const bool esc = ImGui::IsItemFocused() &&
                             ImGui::IsKeyPressed(ImGuiKey_Escape, false);
            ImGui::SameLine();
            const bool ok_btn =
                gui::ThemedIconButton(ICON_MD_CHECK, "Save row label");
            ImGui::SameLine();
            const bool cancel_btn =
                gui::ThemedIconButton(ICON_MD_CLOSE, "Cancel");
            if (enter || ok_btn) {
              const auto st = SetSubpaletteLabel(entry->group, entry->index, r,
                                                 catalog_edit_buf_);
              if (!st.ok() && dependencies_.toast_manager) {
                dependencies_.toast_manager->Show(std::string(st.message()),
                                                  ToastType::kError);
              }
              catalog_edit_key_.clear();
              catalog_edit_row_ = -1;
            } else if (esc || cancel_btn) {
              catalog_edit_key_.clear();
              catalog_edit_row_ = -1;
            }
          } else {
            if (custom_row) {
              ImGui::TextColored(gui::GetPrimaryVec4(), "Row %d: %s", r + 1,
                                 cur_row_label.c_str());
            } else {
              ImGui::TextDisabled("Row %d: %s", r + 1, cur_row_label.c_str());
            }
            ImGui::SameLine();
            if (gui::ThemedIconButton(ICON_MD_EDIT, "Rename row")) {
              catalog_edit_key_ = entry->key;
              catalog_edit_row_ = r;
              focus_catalog_edit_ = true;
              const size_t n =
                  std::min(sizeof(catalog_edit_buf_) - 1, cur_row_label.size());
              std::memcpy(catalog_edit_buf_, cur_row_label.data(), n);
              catalog_edit_buf_[n] = '\0';
            }
            if (custom_row) {
              ImGui::SameLine();
              if (gui::ThemedIconButton(ICON_MD_RESTORE,
                                        "Reset row to default")) {
                (void)SetSubpaletteLabel(entry->group, entry->index, r, "");
              }
            }
          }
        }
        ImGui::TreePop();
      }

      if (ImGui::TreeNode("Usages & Technical Provenance")) {
        ImGui::Text("%s[%d] ($%02X)  |  %s  |  %s", entry->group.c_str(),
                    entry->index, entry->index, entry->world.c_str(),
                    entry->use.c_str());
        ImGui::TextWrapped("%s", entry->description.c_str());
        if (entry->ownership == "asm")
          ImGui::TextWrapped(
              "%s",
              tr("Source-owned colors: a ROM palette edit may be replaced by "
                 "the next game build."));
        ImGui::TextWrapped(tr("Provenance: %s"), entry->provenance.c_str());
        for (const auto& usage : entry->usages) {
          ImGui::Separator();
          ImGui::Text("%s  |  OBJ row %d  |  %s", usage.name.c_str(),
                      usage.obj_row, usage.use.c_str());
          ImGui::TextWrapped(tr("Context: %s"), usage.context.c_str());
          if (!usage.sprite_sheets.empty()) {
            ImGui::TextUnformatted(
                tr("Sprite sheet values / Yaze gfx indices:"));
            for (const int sheet : usage.sprite_sheets) {
              ImGui::BulletText("$%02X / $%02X", sheet, sheet + 0x73);
            }
          }
          if (!usage.sheets.empty()) {
            ImGui::TextUnformatted(tr("Direct Yaze gfx sheets:"));
            for (const int sheet : usage.sheets) {
              ImGui::BulletText("$%02X", sheet);
            }
          }
          ImGui::TextWrapped(tr("Source: %s"), usage.source.c_str());
        }
        ImGui::TreePop();
      }

      const bool available = GetPanelForGroup(entry->group) != nullptr;
      {
        gui::DisabledScope disabled(!available ||
                                    !dependencies_.window_manager);
        if (ImGui::Button(tr("Open palette"))) {
          JumpToPalette(entry->group, entry->index);
          control_tab_ = 0;
        }
        gui::AutoRegisterLastItem("button", "Open catalog palette");
      }
      if (!available)
        ImGui::TextDisabled("%s",
                            tr("This palette group has no editing panel."));
    }
  }
  ImGui::EndChild();
}

void PaletteEditor::RefreshPalettePresetsIfChanged() {
  const auto* owner = project();
  const std::string dir =
      (owner && !owner->filepath.empty())
          ? core::PalettePresetLibrary::DefaultDirectoryForProject(
                std::filesystem::path(owner->filepath).parent_path())
                .string()
          : "";
  const std::string code_root = (owner && !owner->code_folder.empty())
                                    ? owner->GetAbsolutePath(owner->code_folder)
                                    : "";
  if (owner != preset_project_ || dir != preset_dir_ ||
      code_root != preset_code_root_) {
    (void)ReloadPalettePresets();
  }
}

absl::Status PaletteEditor::ReloadPalettePresets() {
  EndPresetAudition();
  preset_library_ = core::PalettePresetLibrary{};
  preset_project_ = project();
  preset_zone_index_ = 0;
  preset_query_[0] = '\0';
  preset_dir_.clear();
  preset_code_root_.clear();
  if (!preset_project_ || preset_project_->filepath.empty()) {
    preset_status_ = absl::FailedPreconditionError(
        "Open a project to manage writable palette presets.");
    return preset_status_;
  }
  const std::filesystem::path project_root =
      std::filesystem::path(preset_project_->filepath).parent_path();
  const std::filesystem::path code_root =
      !preset_project_->code_folder.empty()
          ? std::filesystem::path(
                preset_project_->GetAbsolutePath(preset_project_->code_folder))
          : std::filesystem::path{};
  preset_dir_ =
      core::PalettePresetLibrary::DefaultDirectoryForProject(project_root)
          .string();
  preset_code_root_ = code_root.string();
  auto loaded = core::PalettePresetLibrary::LoadFromDirectories(
      core::PalettePresetLibrary::CandidateDirectoriesForProject(project_root,
                                                                 code_root));
  preset_status_ = loaded.status();
  if (loaded.ok()) {
    preset_library_ = std::move(*loaded);
  }
  return preset_status_;
}

std::pair<std::string, int> PaletteEditor::ActivePresetTarget() const {
  if (!game_data()) {
    return {"", -1};
  }
  const std::string group =
      selected_group_.empty() ? "dungeon_main" : selected_group_;
  auto* self = const_cast<PaletteEditor*>(this);
  self->RefreshPanelReferences();
  int index = 0;
  if (const auto* panel = self->GetPanelForGroup(group)) {
    index = std::max(0, panel->GetSelectedPaletteIndex());
  }
  const auto* pal_group = game_data()->palette_groups.get_group(group);
  if (!pal_group || pal_group->size() == 0) {
    return {"", -1};
  }
  index = std::clamp(index, 0, static_cast<int>(pal_group->size()) - 1);
  return {group, index};
}

absl::Status PaletteEditor::BeginOrUpdatePresetAudition(
    const core::PalettePresetEntry& preset) {
  if (preset.bgr555_colors.empty()) {
    return absl::InvalidArgumentError("Preset contains no colors to audition");
  }
  const auto target = ActivePresetTarget();
  if (target.first.empty() || target.second < 0 || !game_data()) {
    return absl::FailedPreconditionError(
        "No active ROM palette target selected for audition");
  }
  if (audition_.active && (audition_.group_name != target.first ||
                           audition_.palette_index != target.second)) {
    EndPresetAudition();
  }
  auto* group = game_data()->palette_groups.get_group(target.first);
  if (!group || target.second >= static_cast<int>(group->size())) {
    return absl::NotFoundError("Active palette target is unavailable");
  }
  auto* palette = group->mutable_palette(target.second);
  if (!palette) {
    return absl::NotFoundError("Active palette row is unavailable");
  }

  if (!audition_.active) {
    audition_.active = true;
    audition_.group_name = target.first;
    audition_.palette_index = target.second;
    audition_.original_snes_colors.resize(palette->size());
    audition_.original_modified_flags.resize(palette->size());
    for (size_t i = 0; i < palette->size(); ++i) {
      audition_.original_snes_colors[i] = (*palette)[i].snes();
      audition_.original_modified_flags[i] = (*palette)[i].is_modified();
    }
  } else {
    for (size_t i = 0;
         i < palette->size() && i < audition_.original_snes_colors.size();
         ++i) {
      (*palette)[i] = gfx::SnesColor(audition_.original_snes_colors[i]);
      (*palette)[i].set_modified(audition_.original_modified_flags[i]);
    }
  }

  RefreshPanelReferences();
  int selected_color = 0;
  if (const auto* panel = GetPanelForGroup(target.first)) {
    selected_color = panel->GetSelectedColorIndex();
  }
  const PresetTargetSpan span =
      ComputePresetTargetSpan(target.first, static_cast<int>(palette->size()),
                              selected_color, preset.bgr555_colors.size());
  for (int i = 0; i < span.target_count; ++i) {
    const int pal_idx = span.palette_offset + i;
    const size_t src_idx = span.preset_offset + static_cast<size_t>(i);
    (*palette)[pal_idx] = gfx::SnesColor(preset.bgr555_colors[src_idx]);
    if (static_cast<size_t>(pal_idx) <
        audition_.original_modified_flags.size()) {
      (*palette)[pal_idx].set_modified(
          audition_.original_modified_flags[pal_idx]);
    }
  }
  audition_.preset_id = preset.id;
  gfx::Arena::Get().NotifyPaletteModified(audition_.group_name,
                                          audition_.palette_index);
  return absl::OkStatus();
}

void PaletteEditor::EndPresetAudition() {
  if (!audition_.active) {
    return;
  }
  if (game_data()) {
    if (auto* group =
            game_data()->palette_groups.get_group(audition_.group_name);
        group && audition_.palette_index >= 0 &&
        audition_.palette_index < static_cast<int>(group->size())) {
      if (auto* palette = group->mutable_palette(audition_.palette_index)) {
        const size_t limit =
            std::min(palette->size(), audition_.original_snes_colors.size());
        for (size_t i = 0; i < limit; ++i) {
          (*palette)[i] = gfx::SnesColor(audition_.original_snes_colors[i]);
          if (i < audition_.original_modified_flags.size()) {
            (*palette)[i].set_modified(audition_.original_modified_flags[i]);
          }
        }
        gfx::Arena::Get().NotifyPaletteModified(audition_.group_name,
                                                audition_.palette_index);
      }
    }
  }
  audition_ = PaletteAuditionState{};
}

absl::Status PaletteEditor::ApplyPresetToActiveRow(
    const core::PalettePresetEntry& preset) {
  if (preset.bgr555_colors.empty()) {
    return absl::InvalidArgumentError("Preset contains no colors to apply");
  }
  EndPresetAudition();
  const auto target = ActivePresetTarget();
  if (target.first.empty() || target.second < 0 || !game_data()) {
    return absl::FailedPreconditionError(
        "No active ROM palette target selected");
  }
  auto& manager = gfx::PaletteManager::Get();
  if (!manager.IsManaging(game_data())) {
    return absl::FailedPreconditionError(
        "PaletteManager is not managing active ROM session");
  }
  const auto* group = game_data()->palette_groups.get_group(target.first);
  if (!group || target.second >= static_cast<int>(group->size())) {
    return absl::NotFoundError("Active palette target is unavailable");
  }
  const auto& palette = group->palette_ref(target.second);
  RefreshPanelReferences();
  int selected_color = 0;
  if (const auto* panel = GetPanelForGroup(target.first)) {
    selected_color = panel->GetSelectedColorIndex();
  }
  const PresetTargetSpan span =
      ComputePresetTargetSpan(target.first, static_cast<int>(palette.size()),
                              selected_color, preset.bgr555_colors.size());
  if (span.target_count <= 0) {
    return absl::InvalidArgumentError(
        "Preset has no overlapping slots for target palette");
  }

  manager.BeginBatch();
  absl::Status status = absl::OkStatus();
  for (int i = 0; i < span.target_count; ++i) {
    status.Update(manager.SetColor(
        target.first, target.second, span.palette_offset + i,
        gfx::SnesColor(preset.bgr555_colors[span.preset_offset +
                                            static_cast<size_t>(i)])));
  }
  manager.EndBatch();
  if (!status.ok()) {
    return status;
  }
  return manager.ApplyPreviewChanges();
}

absl::Status PaletteEditor::SaveActiveRowAsPreset(const std::string& name,
                                                  const std::string& zone,
                                                  const std::string& notes) {
  if (preset_dir_.empty()) {
    return absl::FailedPreconditionError(
        "Open a project before saving palette presets");
  }
  if (name.empty()) {
    return absl::InvalidArgumentError("Preset name is required");
  }
  const auto target = ActivePresetTarget();
  if (target.first.empty() || target.second < 0 || !game_data()) {
    return absl::FailedPreconditionError(
        "No active ROM palette target selected");
  }
  const auto* group = game_data()->palette_groups.get_group(target.first);
  if (!group || target.second >= static_cast<int>(group->size())) {
    return absl::NotFoundError("Active palette target is unavailable");
  }
  const auto& palette = group->palette_ref(target.second);
  if (palette.size() == 0) {
    return absl::FailedPreconditionError("Active palette is empty");
  }

  RefreshPanelReferences();
  int selected_color = 0;
  if (const auto* panel = GetPanelForGroup(target.first)) {
    selected_color = panel->GetSelectedColorIndex();
  }
  const int row_width =
      RowWidthForGroup(target.first, static_cast<int>(palette.size()));
  const int row_index =
      (selected_color >= 0 &&
       selected_color < static_cast<int>(palette.size()) && row_width > 0)
          ? (selected_color / row_width)
          : 0;
  const int row_start =
      std::min(row_index * row_width, static_cast<int>(palette.size()) - 1);
  const int row_end =
      std::min(row_start + row_width, static_cast<int>(palette.size()));

  core::PalettePresetEntry entry;
  entry.name = name;
  entry.zone = zone.empty() ? "Custom" : zone;
  entry.group = target.first;
  entry.notes = notes;
  entry.bgr555_colors.reserve(static_cast<size_t>(row_end - row_start));
  for (int i = row_start; i < row_end; ++i) {
    entry.bgr555_colors.push_back(palette[i].snes());
  }
  return preset_library_.SavePreset(preset_dir_, std::move(entry));
}

void PaletteEditor::DrawPalettePresets() {
  if (ImGui::Button(tr("Reload presets"))) {
    (void)ReloadPalettePresets();
  }
  gui::AutoRegisterLastItem("button", "Reload palette presets");
  ImGui::SameLine();
  const auto target = ActivePresetTarget();
  if (!target.first.empty()) {
    ImGui::TextDisabled("Target: %s[%d]", target.first.c_str(), target.second);
  } else {
    ImGui::TextDisabled("No active ROM target");
  }

  if (!preset_status_.ok() && preset_dir_.empty()) {
    ImGui::TextWrapped("%s", std::string(preset_status_.message()).c_str());
    return;
  }

  if (audition_.active) {
    ImGui::TextColored(gui::GetWarningColor(),
                       "Live Audition Active: %s on %s[%d]",
                       audition_.preset_id.c_str(),
                       audition_.group_name.c_str(), audition_.palette_index);
    ImGui::SameLine();
    if (ImGui::SmallButton("Stop Audition")) {
      live_audition_enabled_ = false;
      EndPresetAudition();
    }
  }

  if (ImGui::Checkbox("Live Audition (non-destructive hover/click)",
                      &live_audition_enabled_) &&
      !live_audition_enabled_) {
    EndPresetAudition();
  }

  ImGui::SetNextItemWidth(-1);
  ImGui::InputTextWithHint("##PalettePresetSearch",
                           tr("Search presets by name, zone, or notes"),
                           preset_query_, sizeof(preset_query_));

  std::vector<std::string> zones = {"All"};
  for (const auto& z : preset_library_.Zones(true)) {
    zones.push_back(z);
  }
  if (preset_zone_index_ < 0 ||
      preset_zone_index_ >= static_cast<int>(zones.size())) {
    preset_zone_index_ = 0;
  }
  const std::string selected_zone =
      preset_zone_index_ == 0 ? "" : zones[preset_zone_index_];
  if (ImGui::BeginCombo("Zone##PresetFilterZone",
                        zones[preset_zone_index_].c_str())) {
    for (int i = 0; i < static_cast<int>(zones.size()); ++i) {
      if (ImGui::Selectable(zones[i].c_str(), i == preset_zone_index_)) {
        preset_zone_index_ = i;
      }
    }
    ImGui::EndCombo();
  }

  if (ImGui::CollapsingHeader("Save Active Palette Row as Preset")) {
    ImGui::InputText("Name##NewPresetName", new_preset_name_,
                     sizeof(new_preset_name_));
    static constexpr const char* kZoneItems[] = {
        "Prison", "Keep", "Basement", "Spire", "Overworld", "Custom"};
    ImGui::Combo("Zone##NewPresetZone", &new_preset_zone_idx_, kZoneItems,
                 IM_ARRAYSIZE(kZoneItems));
    if (new_preset_zone_idx_ == 5) {
      ImGui::InputText("Custom Zone##NewPresetCustomZone",
                       new_preset_custom_zone_,
                       sizeof(new_preset_custom_zone_));
    }
    ImGui::InputText("Notes##NewPresetNotes", new_preset_notes_,
                     sizeof(new_preset_notes_));
    if (ImGui::Button(ICON_MD_SAVE " Save Preset")) {
      const std::string chosen_zone =
          new_preset_zone_idx_ == 5 && new_preset_custom_zone_[0] != '\0'
              ? std::string(new_preset_custom_zone_)
              : std::string(kZoneItems[std::clamp(new_preset_zone_idx_, 0, 5)]);
      const auto save_status = SaveActiveRowAsPreset(
          new_preset_name_, chosen_zone, new_preset_notes_);
      if (!save_status.ok()) {
        if (dependencies_.toast_manager) {
          dependencies_.toast_manager->Show(std::string(save_status.message()),
                                            ToastType::kError);
        }
      } else {
        if (dependencies_.toast_manager) {
          dependencies_.toast_manager->Show("Saved palette preset.",
                                            ToastType::kSuccess);
        }
        new_preset_name_[0] = '\0';
        new_preset_notes_[0] = '\0';
      }
    }
  }

  const auto entries = preset_library_.Filter(selected_zone, preset_query_);
  ImGui::TextDisabled("%zu preset(s)", entries.size());
  ImGui::BeginChild("PalettePresetEntries");
  for (const auto* entry : entries) {
    gui::IdScope entry_scope(entry->id.c_str());
    const bool is_auditioning =
        audition_.active && audition_.preset_id == entry->id;
    ImGui::Text("%s  [%s] (%zu colors)", entry->name.c_str(),
                entry->zone.c_str(), entry->bgr555_colors.size());
    if (!entry->notes.empty()) {
      ImGui::TextDisabled("%s", entry->notes.c_str());
    }
    for (size_t c = 0; c < entry->bgr555_colors.size(); ++c) {
      if (c > 0 && (c % 16) != 0) {
        ImGui::SameLine(0.0f, 2.0f);
      }
      ImGui::PushID(static_cast<int>(c));
      const ImVec4 swatch = gui::ConvertSnesColorToImVec4(
          gfx::SnesColor(entry->bgr555_colors[c]));
      ImGui::ColorButton("##PresetSwatch", swatch,
                         ImGuiColorEditFlags_NoAlpha |
                             ImGuiColorEditFlags_NoPicker |
                             ImGuiColorEditFlags_NoTooltip,
                         ImVec2(14.0f, 14.0f));
      ImGui::PopID();
    }
    if (ImGui::SmallButton(is_auditioning ? "Stop Audition" : "Audition")) {
      if (is_auditioning) {
        EndPresetAudition();
      } else {
        const auto st = BeginOrUpdatePresetAudition(*entry);
        if (!st.ok() && dependencies_.toast_manager) {
          dependencies_.toast_manager->Show(std::string(st.message()),
                                            ToastType::kError);
        }
      }
    }
    if (live_audition_enabled_ && ImGui::IsItemHovered() && !is_auditioning) {
      (void)BeginOrUpdatePresetAudition(*entry);
    }
    ImGui::SameLine();
    if (ImGui::SmallButton("Apply")) {
      const auto st = ApplyPresetToActiveRow(*entry);
      if (!st.ok() && dependencies_.toast_manager) {
        dependencies_.toast_manager->Show(std::string(st.message()),
                                          ToastType::kError);
      }
    }
    ImGui::SameLine();
    if (ImGui::SmallButton("Delete")) {
      if (audition_.active && audition_.preset_id == entry->id) {
        EndPresetAudition();
      }
      const auto st = preset_library_.RemovePreset(preset_dir_, entry->id);
      if (!st.ok() && dependencies_.toast_manager) {
        dependencies_.toast_manager->Show(std::string(st.message()),
                                          ToastType::kError);
      }
      break;
    }
    ImGui::Separator();
  }
  ImGui::EndChild();
}

}  // namespace yaze::editor
