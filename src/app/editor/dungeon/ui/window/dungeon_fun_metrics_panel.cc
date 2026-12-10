#include "app/editor/dungeon/ui/window/dungeon_fun_metrics_panel.h"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <string>
#include <vector>

#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "app/editor/dungeon/dungeon_project_labels.h"
#include "app/gui/core/icons.h"
#include "app/gui/core/ui_helpers.h"
#include "imgui/imgui.h"
#include "util/file_util.h"
#include "util/i18n/tr.h"
#include "zelda3/dungeon/dungeon_room_layout.h"

namespace yaze::editor {

namespace {

gui::ButtonType SeverityToBadgeType(zelda3::FunMetricSeverity severity) {
  switch (severity) {
    case zelda3::FunMetricSeverity::kOk:
      return gui::ButtonType::Success;
    case zelda3::FunMetricSeverity::kWarn:
      return gui::ButtonType::Warning;
    case zelda3::FunMetricSeverity::kFail:
      return gui::ButtonType::Error;
  }
  return gui::ButtonType::Default;
}

ImVec4 SeverityToColor(zelda3::FunMetricSeverity severity) {
  switch (severity) {
    case zelda3::FunMetricSeverity::kOk:
      return gui::GetSuccessColor();
    case zelda3::FunMetricSeverity::kWarn:
      return gui::GetWarningColor();
    case zelda3::FunMetricSeverity::kFail:
      return gui::GetErrorColor();
  }
  return gui::GetDisabledColor();
}

std::string RegistryDisplayFilename(const std::string& path_str) {
  if (path_str.empty()) {
    return "custom_registry.json";
  }
  const std::filesystem::path p(path_str);
  const std::string name = p.filename().string();
  return name.empty() ? path_str : name;
}

}  // namespace

void DungeonFunMetricsPanel::SetRom(Rom* rom) {
  if (rom_ != rom) {
    rom_ = rom;
    tables_loaded_ = false;
    registry_checked_ = false;
    rom_snapshot_cache_.clear();
    entry_profiles_path_.clear();
    entry_profile_.reset();
    entry_profile_error_.clear();
    measured_route_.reset();
    baseline_route_.reset();
    route_error_.clear();
    route_plan_name_.clear();
    route_plan_error_.clear();
    route_legs_.clear();
    route_sequence_[0] = '\0';
  }
}

void DungeonFunMetricsPanel::SetProject(project::YazeProject* project) {
  if (project_ != project) {
    project_ = project;
    entry_profiles_path_.clear();
    entry_profile_.reset();
    entry_profile_error_.clear();
    route_plan_name_.clear();
    route_plan_error_.clear();
    route_legs_.clear();
    registry_checked_ = false;
    measured_route_.reset();
    baseline_route_.reset();
  }
}

void DungeonFunMetricsPanel::ReloadSpriteRegistry() {
  measured_route_.reset();
  baseline_route_.reset();
  registry_checked_ = false;
  sprite_registry_.reset();
  registry_status_error_.clear();
  EnsureRegistryAndTablesLoaded();
}

void DungeonFunMetricsPanel::EnsureRegistryAndTablesLoaded() {
  if (!tables_loaded_) {
    if (rom_ != nullptr && rom_->is_loaded()) {
      property_table_ = zelda3::SpritePropertyTable::FromRom(rom_);
    } else {
      property_table_ = zelda3::SpritePropertyTable::FromVanillaDefaults();
    }
    tables_loaded_ = true;
  }

  if (registry_checked_) {
    return;
  }
  registry_checked_ = true;
  sprite_registry_.reset();
  registry_status_error_.clear();

  std::vector<std::filesystem::path> hints;
  if (project_ != nullptr) {
    if (!project_->code_folder.empty()) {
      hints.emplace_back(project_->GetAbsolutePath(project_->code_folder));
    }
    if (!project_->filepath.empty()) {
      hints.emplace_back(project_->filepath);
    }
    if (!project_->rom_filename.empty()) {
      hints.emplace_back(project_->GetAbsolutePath(project_->rom_filename));
    }
  }
  if (rom_ != nullptr && !rom_->filename().empty()) {
    hints.emplace_back(rom_->filename());
  }

  for (const auto& hint : hints) {
    if (hint.empty()) {
      continue;
    }
    auto discovered =
        zelda3::SpriteMetricsRegistry::FindDefaultRegistryPath(hint);
    if (!discovered.has_value()) {
      continue;
    }
    auto loaded = zelda3::SpriteMetricsRegistry::LoadFromFile(*discovered);
    if (loaded.ok()) {
      sprite_registry_ = std::move(*loaded);
      return;
    }
    registry_status_error_ = std::string(loaded.status().message());
    return;
  }
}

zelda3::FunMetricsOptions DungeonFunMetricsPanel::BuildOptions() const {
  zelda3::FunMetricsOptions opts;
  opts.expected_hearts = expected_hearts_;
  opts.mail_tier = mail_tier_;
  opts.vanilla_mode = vanilla_mode_;
  opts.property_table = &property_table_;
  if (!vanilla_mode_ && sprite_registry_.has_value()) {
    opts.registry = &(*sprite_registry_);
  }
  return opts;
}

const zelda3::VanillaDungeonReference&
DungeonFunMetricsPanel::ResolveVanillaReference(
    const core::DungeonEntry* active_dungeon) const {
  const auto& refs = zelda3::GetVanillaDungeonReferences();
  if (vanilla_ref_index_ >= 1 &&
      vanilla_ref_index_ <= static_cast<int>(refs.size())) {
    return refs[static_cast<size_t>(vanilla_ref_index_ - 1)];
  }

  // Auto mode: match by active dungeon ID/name first, then closest expected
  // hearts & mail tier.
  if (active_dungeon != nullptr) {
    if (auto by_id = zelda3::FindVanillaDungeonReference(active_dungeon->id);
        by_id.has_value()) {
      for (const auto& ref : refs) {
        if (ref.id == by_id->id) {
          return ref;
        }
      }
    }
    if (auto by_name =
            zelda3::FindVanillaDungeonReference(active_dungeon->name);
        by_name.has_value()) {
      for (const auto& ref : refs) {
        if (ref.id == by_name->id) {
          return ref;
        }
      }
    }
  }

  const zelda3::VanillaDungeonReference* best = &refs[0];
  int best_cost = 100000;
  for (const auto& ref : refs) {
    const int heart_diff = std::abs(ref.expected_hearts - expected_hearts_);
    const int mail_penalty = (ref.expected_mail == mail_tier_) ? 0 : 4;
    const int cost = heart_diff * 2 + mail_penalty;
    if (cost < best_cost) {
      best_cost = cost;
      best = &ref;
    }
  }
  return *best;
}

void DungeonFunMetricsPanel::Draw(bool* /*p_open*/) {
  if (rooms_ == nullptr) {
    ImGui::TextDisabled("%s", tr("No room data available."));
    return;
  }

  EnsureRegistryAndTablesLoaded();

  const core::DungeonEntry* active_dungeon =
      current_room_id_ >= 0 ? dungeon_project_labels::FindDungeonForRoom(
                                  project_, current_room_id_)
                            : nullptr;

  DrawHeaderAndRegistryBadge(active_dungeon);
  ImGui::Separator();
  const auto old_mail = mail_tier_;
  const int old_hearts = expected_hearts_;
  const bool old_vanilla = vanilla_mode_;
  DrawWhatIfControls(active_dungeon);
  if (old_mail != mail_tier_ || old_hearts != expected_hearts_ ||
      old_vanilla != vanilla_mode_) {
    measured_route_.reset();
    baseline_route_.reset();
  }
  ImGui::Separator();

  const zelda3::Room* active_room =
      current_room_id_ >= 0 ? rooms_->GetIfLoaded(current_room_id_) : nullptr;
  if (active_room == nullptr) {
    ImGui::TextDisabled(
        "%s", tr("Select a loaded dungeon room to view live metrics."));
    return;
  }

  const zelda3::FunMetricsOptions options = BuildOptions();
  const zelda3::RoomFunMetrics room_metrics =
      zelda3::EvaluateRoomFunMetrics(*active_room, options);

  DrawRoomScorecard(room_metrics);
  DrawRoutePacing(options);
  ImGui::Spacing();
  DrawDoorwayHazards(room_metrics);
  DrawTagWarnings(room_metrics);
  ImGui::Spacing();
  DrawPerSpriteTable(room_metrics);
  ImGui::Spacing();
  DrawDungeonRollup(active_dungeon, options);
}

void DungeonFunMetricsPanel::DrawHeaderAndRegistryBadge(
    const core::DungeonEntry* active_dungeon) {
  if (current_room_id_ >= 0) {
    const std::string room_label =
        dungeon_project_labels::GetRoomLabel(project_, current_room_id_);
    ImGui::Text("Room 0x%03X", current_room_id_);
    if (!room_label.empty()) {
      ImGui::SameLine();
      ImGui::TextDisabled("- %s", room_label.c_str());
    }
    if (active_dungeon != nullptr) {
      const std::string dungeon_name =
          dungeon_project_labels::FormatDungeonName(*active_dungeon);
      ImGui::TextDisabled("%s %s", ICON_MD_ACCOUNT_BALANCE,
                          dungeon_name.c_str());
    }
  } else {
    ImGui::TextDisabled("%s", tr("No active room"));
  }

  // Sprite registry status pill + reload button.
  if (vanilla_mode_) {
    gui::StatusBadge("Vanilla Tables", gui::ButtonType::Default);
  } else if (sprite_registry_.has_value()) {
    const std::string badge = absl::StrFormat(
        "Registry: %s (%zu)",
        RegistryDisplayFilename(sprite_registry_->source_path()),
        sprite_registry_->size());
    gui::StatusBadge(badge.c_str(), gui::ButtonType::Info);
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip("Loaded custom sprite registry:\n%s",
                        sprite_registry_->source_path().c_str());
    }
  } else if (!registry_status_error_.empty()) {
    gui::StatusBadge("Registry Error", gui::ButtonType::Warning);
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip("Failed to load sprite registry:\n%s",
                        registry_status_error_.c_str());
    }
  } else {
    gui::StatusBadge("Vanilla Tables", gui::ButtonType::Default);
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip(
          "No Data/qa/*sprite_registry.json found in project/ROM parents; "
          "using ROM/vanilla damage tables.");
    }
  }

  ImGui::SameLine();
  if (ImGui::SmallButton(ICON_MD_REFRESH " Reload##ReloadSpriteRegistry")) {
    ReloadSpriteRegistry();
  }
  if (ImGui::IsItemHovered()) {
    ImGui::SetTooltip("Reload sprite registry from project/ROM directory");
  }
}

void DungeonFunMetricsPanel::DrawWhatIfControls(
    const core::DungeonEntry* active_dungeon) {
  const float avail_w = ImGui::GetContentRegionAvail().x;
  const float field_w = std::max(100.0f, std::min(160.0f, avail_w * 0.55f));

  // Mail tier selector.
  static constexpr const char* kMailNames[] = {"Green", "Blue", "Red"};
  int mail_idx = static_cast<int>(mail_tier_);
  ImGui::SetNextItemWidth(field_w);
  if (ImGui::Combo("Mail", &mail_idx, kMailNames, 3)) {
    mail_tier_ = static_cast<zelda3::MailTier>(mail_idx);
  }

  // Expected hearts slider (3..20).
  ImGui::SetNextItemWidth(field_w);
  ImGui::SliderInt("Expected Hearts", &expected_hearts_, 3, 20, "%d H");

  // Vanilla Reference dropdown (Auto + EP..GT).
  const auto& refs = zelda3::GetVanillaDungeonReferences();
  const auto& resolved_ref = ResolveVanillaReference(active_dungeon);
  std::string preview_label;
  if (vanilla_ref_index_ == 0) {
    preview_label =
        absl::StrFormat("Auto (%.*s)", static_cast<int>(resolved_ref.id.size()),
                        resolved_ref.id.data());
  } else {
    const auto& selected = refs[static_cast<size_t>(vanilla_ref_index_ - 1)];
    preview_label = absl::StrFormat(
        "%.*s - %.*s", static_cast<int>(selected.id.size()), selected.id.data(),
        static_cast<int>(selected.name.size()), selected.name.data());
  }

  ImGui::SetNextItemWidth(field_w);
  if (ImGui::BeginCombo("Vanilla Ref", preview_label.c_str())) {
    const bool auto_selected = (vanilla_ref_index_ == 0);
    if (ImGui::Selectable("Auto (Closest Match)", auto_selected)) {
      vanilla_ref_index_ = 0;
    }
    if (auto_selected) {
      ImGui::SetItemDefaultFocus();
    }
    for (size_t i = 0; i < refs.size(); ++i) {
      const auto& ref = refs[i];
      const std::string item_label = absl::StrFormat(
          "%.*s - %.*s (%dH, %s)", static_cast<int>(ref.id.size()),
          ref.id.data(), static_cast<int>(ref.name.size()), ref.name.data(),
          ref.expected_hearts, zelda3::MailTierName(ref.expected_mail));
      const bool is_selected = (vanilla_ref_index_ == static_cast<int>(i + 1));
      if (ImGui::Selectable(item_label.c_str(), is_selected)) {
        vanilla_ref_index_ = static_cast<int>(i + 1);
      }
      if (is_selected) {
        ImGui::SetItemDefaultFocus();
      }
    }
    ImGui::EndCombo();
  }
  ImGui::SameLine();
  if (ImGui::SmallButton("Use Ref##ApplyVanillaRef")) {
    expected_hearts_ = resolved_ref.expected_hearts;
    mail_tier_ = resolved_ref.expected_mail;
  }
  if (ImGui::IsItemHovered()) {
    ImGui::SetTooltip("Set Expected Hearts (%dH) and Mail (%s) from %.*s",
                      resolved_ref.expected_hearts,
                      zelda3::MailTierName(resolved_ref.expected_mail),
                      static_cast<int>(resolved_ref.id.size()),
                      resolved_ref.id.data());
  }

  if (sprite_registry_.has_value()) {
    ImGui::Checkbox("Vanilla scoring mode (ignore custom registry)",
                    &vanilla_mode_);
  }
}

void DungeonFunMetricsPanel::DrawRoomScorecard(
    const zelda3::RoomFunMetrics& metrics) {
  gui::SeparatorText("Room Scorecard");

  // Row 1: Max Hit & Dmg/Heart + Severity Badge.
  gui::StatusBadge(zelda3::FunMetricSeverityName(metrics.severity),
                   SeverityToBadgeType(metrics.severity));
  ImGui::SameLine();
  ImGui::Text("Max Hit: %.2fH  |  Dmg/Heart: ", metrics.max_hit_hearts);
  ImGui::SameLine(0.0f, 0.0f);
  ImGui::TextColored(SeverityToColor(metrics.severity), "%.3f",
                     metrics.damage_to_heart_ratio);
  if (ImGui::IsItemHovered()) {
    ImGui::SetTooltip(
        "OK <= %.2f | WARN <= %.2f | FAIL > %.2f\n"
        "Max hit: %d/8 hearts vs %d expected hearts (%s mail)",
        zelda3::kDamageRatioOkMax, zelda3::kDamageRatioWarnMax,
        zelda3::kDamageRatioWarnMax, metrics.max_hit_hp,
        metrics.expected_hearts, zelda3::MailTierName(metrics.mail_tier));
  }

  // Row 2: Rest Beat / Combat status pill.
  if (metrics.is_zero_enemy_rest_beat) {
    gui::StatusBadge("Zero-Enemy Rest Beat", gui::ButtonType::Success);
  } else if (metrics.is_low_threat_breather) {
    gui::StatusBadge("Low-Threat Breather", gui::ButtonType::Info);
    ImGui::SameLine();
    ImGui::TextDisabled("(%d %s)", metrics.enemy_count,
                        metrics.enemy_count == 1 ? "enemy" : "enemies");
  } else {
    gui::StatusBadge("Combat Room", gui::ButtonType::Default);
    ImGui::SameLine();
    ImGui::TextDisabled("(%d %s)", metrics.enemy_count,
                        metrics.enemy_count == 1 ? "enemy" : "enemies");
  }

  // Row 3: Sprite Slot budget (N/16).
  gui::StatusBadge(zelda3::FunMetricSeverityName(metrics.sprite_slot_severity),
                   SeverityToBadgeType(metrics.sprite_slot_severity));
  ImGui::SameLine();
  ImGui::Text("Sprite Slots: ");
  ImGui::SameLine(0.0f, 0.0f);
  ImGui::TextColored(SeverityToColor(metrics.sprite_slot_severity), "%d / %d",
                     metrics.sprite_slot_count,
                     zelda3::kSpriteSlotErrorThreshold);
  if (ImGui::IsItemHovered()) {
    ImGui::SetTooltip("SNES sprite slot cap is %d (warn >= %d)",
                      zelda3::kSpriteSlotErrorThreshold,
                      zelda3::kSpriteSlotWarnThreshold);
  }
}

void DungeonFunMetricsPanel::DrawRoutePacing(
    const zelda3::FunMetricsOptions& options) {
  if (!ImGui::CollapsingHeader("Route pacing") || !rom_)
    return;
  if (ImGui::TreeNode("Dungeon entry kit")) {
    bool reload =
        ImGui::InputText("Dungeon stop", entry_stop_, sizeof(entry_stop_));
    if (ImGui::Button("Open entry profiles...")) {
      util::FileDialogOptions dialog;
      dialog.filters.push_back({"Dungeon entry profiles", "json"});
      auto path = util::FileDialogWrapper::ShowOpenFileDialog(dialog);
      if (!path.empty()) {
        entry_profiles_path_ = path;
        reload = true;
      }
    }
    if (reload && !entry_profiles_path_.empty()) {
      auto read =
          zelda3::ReadDungeonEntryProfile(entry_profiles_path_, entry_stop_);
      entry_profile_.reset();
      entry_profile_error_.clear();
      if (read.ok()) {
        entry_profile_ = std::move(*read);
        entry_hp_ = entry_profile_->capacity_reference * 8;
        entry_magic_ = entry_profile_->magic_max;
      } else
        entry_profile_error_ = std::string(read.status().message());
    }
    if (!entry_profile_error_.empty())
      ImGui::TextWrapped("%s", entry_profile_error_.c_str());
    if (entry_profile_) {
      const auto& p = *entry_profile_;
      ImGui::Text("%s: %d to %d hearts, reference %d", p.name.c_str(),
                  p.capacity_min, p.capacity_max, p.capacity_reference);
      ImGui::TextWrapped("Entry items: %s",
                         absl::StrJoin(p.available_items, ", ").c_str());
      ImGui::TextWrapped("Optional pickups: %s",
                         absl::StrJoin(p.optional_items, ", ").c_str());
      ImGui::TextWrapped("Earned inside: %s",
                         absl::StrJoin(p.earned_inside, ", ").c_str());
      ImGui::TextWrapped("%s", p.source.c_str());
      ImGui::SliderInt("Remaining HP (eighth hearts)", &entry_hp_,
                       p.current_hp_min, p.capacity_max * 8);
      ImGui::SliderInt("Remaining magic", &entry_magic_, p.magic_min,
                       p.magic_max);
      for (const auto& a : p.actions) {
        ImGui::TextWrapped("%s (requires %s)", a.name.c_str(), a.item.c_str());
        for (const auto& u : p.magic_upgrades)
          ImGui::BulletText("%s magic: %d uses", u.c_str(),
                            a.UsesAt(entry_magic_, u));
      }
    }
    ImGui::TreePop();
  }
  if (ImGui::Button("Open route plan...")) {
    util::FileDialogOptions dialog;
    dialog.filters.push_back({"Dungeon route plans", "json"});
    auto path = util::FileDialogWrapper::ShowOpenFileDialog(dialog);
    if (!path.empty()) {
      auto legs = zelda3::LoadDungeonRouteLegs(
          path, zelda3::ResolveRoomCount(rom_->vector()));
      route_plan_error_.clear();
      if (legs.ok()) {
        route_plan_name_ = std::filesystem::path(path).filename().string();
        route_legs_ = std::move(*legs);
      } else {
        route_plan_error_ = std::string(legs.status().message());
      }
    }
  }
  if (!route_plan_name_.empty()) {
    ImGui::SameLine();
    ImGui::TextUnformatted(route_plan_name_.c_str());
  }
  if (!route_plan_error_.empty())
    ImGui::TextWrapped("%s", route_plan_error_.c_str());
  if (ImGui::InputTextWithHint("Visit order", "CC,12F,CC,DC", route_sequence_,
                               sizeof(route_sequence_))) {
    measured_route_.reset();
    baseline_route_.reset();
    route_error_.clear();
  }
  if (ImGui::Button("Measure route")) {
    measured_route_.reset();
    route_error_.clear();
    auto visits = zelda3::ParseDungeonRouteVisits(
        route_sequence_, zelda3::ResolveRoomCount(rom_->vector()));
    if (!visits.ok()) {
      route_error_ = std::string(visits.status().message());
    } else {
      std::vector<zelda3::RoomFunMetrics> metrics;
      for (int id : *visits) {
        const auto* room = GetOrLoadRoomSnapshot(id);
        if (!room || !room->object_load_status().ok() ||
            !room->AreSpritesLoaded()) {
          route_error_ = absl::StrFormat("Room $%03X roster unavailable", id);
          break;
        }
        metrics.push_back(zelda3::EvaluateRoomFunMetrics(*room, options));
      }
      if (route_error_.empty())
        measured_route_ = zelda3::DescribeDungeonRoutePacing(metrics);
    }
  }
  if (!route_error_.empty())
    ImGui::TextWrapped("%s", route_error_.c_str());
  if (!measured_route_)
    return;
  ImGui::SameLine();
  if (ImGui::Button("Keep as baseline"))
    baseline_route_ = measured_route_;
  ImGui::Text(
      "Last measurement: %zu visits, %d revisits, up to %d consecutive "
      "visits with enemies",
      measured_route_->visits.size(), measured_route_->revisits,
      measured_route_->longest_encounter_stretch);
  if (baseline_route_)
    ImGui::TextDisabled("Baseline: up to %d consecutive visits with enemies",
                        baseline_route_->longest_encounter_stretch);
  for (size_t i = 0; i < measured_route_->visits.size(); ++i) {
    const auto& v = measured_route_->visits[i];
    ImGui::PushID(static_cast<int>(i));
    if (ImGui::SmallButton(absl::StrFormat("$%03X", v.room_id).c_str()) &&
        on_jump_to_room_)
      on_jump_to_room_(v.room_id);
    ImGui::SameLine();
    ImGui::Text("%zu. %d enemies, peak %.2f hearts, %d doorway hazards", i + 1,
                v.enemy_count, v.peak_hit_hearts, v.doorway_hazards);
    if (v.previous_visit >= 0) {
      ImGui::SameLine();
      ImGui::TextDisabled("(previously visit %d)", v.previous_visit + 1);
    }
    if (entry_profile_ && v.peak_hit_hearts > 0.0) {
      int damage = static_cast<int>(std::round(v.peak_hit_hearts * 8));
      ImGui::TextDisabled("One peak hit with %s mail: %d HP remaining from %d",
                          zelda3::MailTierName(options.mail_tier),
                          std::max(0, entry_hp_ - damage), entry_hp_);
    }
    if (baseline_route_) {
      const auto& b = baseline_route_->visits[i];
      if (b.enemy_count != v.enemy_count ||
          b.peak_hit_hearts != v.peak_hit_hearts ||
          b.doorway_hazards != v.doorway_hazards)
        ImGui::TextDisabled(
            "Previously %d enemies, %.2f hearts, %d doorway hazards",
            b.enemy_count, b.peak_hit_hearts, b.doorway_hazards);
    }
    const auto declared = route_legs_.find(v.room_id);
    if (declared != route_legs_.end() &&
        ImGui::TreeNode("Authored route legs")) {
      for (const auto& leg : declared->second) {
        ImGui::TextWrapped("%s%s", leg.id.c_str(),
                           leg.advisory ? " (advisory)" : "");
        ImGui::TextWrapped("%s to %s", leg.from.c_str(), leg.to.c_str());
        if (!leg.mechanic.empty())
          ImGui::TextWrapped("Mechanic: %s", leg.mechanic.c_str());
        if (!leg.note.empty())
          ImGui::TextWrapped("%s", leg.note.c_str());
        if (!leg.known_issue.empty())
          ImGui::TextWrapped("%s", leg.known_issue.c_str());
        if (!leg.evidence.empty())
          ImGui::TextWrapped("Source: %s", leg.evidence.c_str());
        for (const auto& ref : leg.references) {
          ImGui::TextWrapped("%s / %s", ref.work.c_str(), ref.example.c_str());
          ImGui::TextWrapped("%s", ref.player_action.c_str());
          ImGui::TextWrapped("%s", ref.review_question.c_str());
          ImGui::TextWrapped("Source: %s", ref.source.c_str());
        }
      }
      ImGui::TreePop();
    }
    ImGui::PopID();
  }
}

void DungeonFunMetricsPanel::DrawDoorwayHazards(
    const zelda3::RoomFunMetrics& metrics) {
  if (metrics.doorway_hazards.empty()) {
    ImGui::TextDisabled("%s No doorway hazards", ICON_MD_CHECK_CIRCLE);
    return;
  }

  ImGui::TextColored(gui::GetWarningColor(), "%s Doorway Hazards (%zu)",
                     ICON_MD_WARNING, metrics.doorway_hazards.size());
  ImGui::Indent();
  for (const auto& haz : metrics.doorway_hazards) {
    ImGui::TextWrapped(
        "%s ($%02X) at (%d,%d) - %d tiles from doorway (%d,%d), %.2fH (%s)",
        haz.name.c_str(), haz.sprite_id, haz.x, haz.y, haz.distance,
        haz.anchor_x, haz.anchor_y, haz.hit_hearts, haz.reason.c_str());
  }
  ImGui::Unindent();
}

void DungeonFunMetricsPanel::DrawTagWarnings(
    const zelda3::RoomFunMetrics& metrics) {
  if (metrics.tag_warnings.empty()) {
    return;
  }

  ImGui::TextColored(gui::GetWarningColor(), "%s Tag Warnings (%zu)",
                     ICON_MD_LABEL_IMPORTANT, metrics.tag_warnings.size());
  ImGui::Indent();
  for (const auto& warn : metrics.tag_warnings) {
    ImGui::TextWrapped("Tag%d ($%02X %s): %s", warn.tag_slot,
                       static_cast<unsigned>(warn.tag_value),
                       warn.tag_name.c_str(), warn.message.c_str());
  }
  ImGui::Unindent();
}

void DungeonFunMetricsPanel::DrawPerSpriteTable(
    const zelda3::RoomFunMetrics& metrics) {
  const std::string header =
      absl::StrFormat("Per-Sprite Breakdown (%zu)##FunMetricsSprites",
                      metrics.per_sprite_breakdown.size());
  const ImGuiTreeNodeFlags flags = metrics.per_sprite_breakdown.empty()
                                       ? ImGuiTreeNodeFlags_None
                                       : ImGuiTreeNodeFlags_DefaultOpen;
  if (!ImGui::CollapsingHeader(header.c_str(), flags)) {
    return;
  }

  if (metrics.per_sprite_breakdown.empty()) {
    ImGui::TextDisabled("No sprites placed in this room.");
    return;
  }

  const ImGuiTableFlags table_flags =
      ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg |
      ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_Resizable;
  if (!ImGui::BeginTable("##FunMetricsSpriteTable", 4, table_flags)) {
    return;
  }

  ImGui::TableSetupColumn("Sprite", ImGuiTableColumnFlags_WidthStretch, 2.2f);
  ImGui::TableSetupColumn("Pos", ImGuiTableColumnFlags_WidthFixed, 46.0f);
  ImGui::TableSetupColumn("Dmg", ImGuiTableColumnFlags_WidthFixed, 54.0f);
  ImGui::TableSetupColumn("HP", ImGuiTableColumnFlags_WidthFixed, 34.0f);
  ImGui::TableHeadersRow();

  for (const auto& sp : metrics.per_sprite_breakdown) {
    ImGui::TableNextRow();

    // Column 0: Sprite name + ID + status pills.
    ImGui::TableSetColumnIndex(0);
    ImGui::Text("$%02X %s", sp.sprite_id, sp.name.c_str());
    if (sp.harmless) {
      ImGui::SameLine();
      gui::StatusBadge("decor", gui::ButtonType::Default);
    }
    if (sp.hazard_exempt) {
      ImGui::SameLine();
      gui::StatusBadge("exempt", gui::ButtonType::Info);
    }
    if (sp.is_overlord) {
      ImGui::SameLine();
      gui::StatusBadge("overlord", gui::ButtonType::Warning);
    }

    // Column 1: Tile position.
    ImGui::TableSetColumnIndex(1);
    ImGui::TextDisabled("%d,%d", sp.x, sp.y);

    // Column 2: Effective damage for selected mail.
    ImGui::TableSetColumnIndex(2);
    if (sp.harmless || sp.effective_damage <= 0.0) {
      ImGui::TextDisabled("0.00H");
    } else {
      const double ratio =
          expected_hearts_ > 0 ? sp.effective_damage / expected_hearts_ : 0.0;
      const auto sev = zelda3::ClassifyDamageRatio(ratio);
      ImGui::TextColored(SeverityToColor(sev), "%.2fH", sp.effective_damage);
    }
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip(
          "Green: %.2fH | Blue: %.2fH | Red: %.2fH\n"
          "Damage class: %d%s",
          sp.damage_green, sp.damage_blue, sp.damage_red, sp.damage_class,
          sp.from_registry ? " (registry)" : " (ROM/vanilla)");
    }

    // Column 3: HP.
    ImGui::TableSetColumnIndex(3);
    if (sp.hp > 0) {
      ImGui::Text("%d", sp.hp);
    } else {
      ImGui::TextDisabled("-");
    }
  }

  ImGui::EndTable();
}

const zelda3::Room* DungeonFunMetricsPanel::GetOrLoadRoomSnapshot(int room_id) {
  if (rooms_ != nullptr) {
    if (const zelda3::Room* live = rooms_->GetIfLoaded(room_id)) {
      return live;
    }
  }
  if (rom_ == nullptr || !rom_->is_loaded()) {
    return nullptr;
  }
  auto it = rom_snapshot_cache_.find(room_id);
  if (it == rom_snapshot_cache_.end()) {
    zelda3::Room snapshot = zelda3::LoadRoomFromRom(rom_, room_id);
    snapshot.LoadSprites(/*resolve_names=*/false);
    auto [inserted, _] =
        rom_snapshot_cache_.emplace(room_id, std::move(snapshot));
    it = inserted;
  }
  return &it->second;
}

void DungeonFunMetricsPanel::DrawDungeonRollup(
    const core::DungeonEntry* active_dungeon,
    const zelda3::FunMetricsOptions& options) {
  const std::string scope_label =
      active_dungeon != nullptr
          ? absl::StrFormat(
                "%s (%zu rooms)",
                dungeon_project_labels::FormatDungeonName(*active_dungeon),
                active_dungeon->rooms.size())
          : absl::StrFormat("Loaded Rooms (%d)", rooms_->LoadedCount());

  const std::string header =
      absl::StrFormat("Dungeon Rollup: %s##FunMetricsRollup", scope_label);
  if (!ImGui::CollapsingHeader(header.c_str())) {
    return;
  }

  std::vector<const zelda3::Room*> rollup_rooms;
  if (active_dungeon != nullptr && !active_dungeon->rooms.empty()) {
    rollup_rooms.reserve(active_dungeon->rooms.size());
    for (const auto& entry : active_dungeon->rooms) {
      if (const zelda3::Room* r = GetOrLoadRoomSnapshot(entry.id)) {
        rollup_rooms.push_back(r);
      }
    }
  } else {
    rooms_->ForEachLoaded([&rollup_rooms](int, const zelda3::Room& room) {
      rollup_rooms.push_back(&room);
    });
  }

  if (rollup_rooms.empty()) {
    ImGui::TextDisabled("No rooms available for rollup.");
    return;
  }

  const zelda3::DungeonFunRollup rollup =
      zelda3::EvaluateDungeonFunRollup(rollup_rooms, options);
  const auto& ref = ResolveVanillaReference(active_dungeon);

  // Top rollup status badges.
  gui::StatusBadge(zelda3::FunMetricSeverityName(rollup.peak_severity),
                   SeverityToBadgeType(rollup.peak_severity));
  ImGui::SameLine();
  ImGui::Text("Peak Dmg/Heart: ");
  ImGui::SameLine(0.0f, 0.0f);
  ImGui::TextColored(SeverityToColor(rollup.peak_severity), "%.3f",
                     rollup.peak_damage_to_heart);
  ImGui::SameLine();
  ImGui::TextDisabled("(%.2fH)", rollup.peak_hit_hearts);

  ImGui::Text("Flagged Rooms: %d / %d  |  Hazards: %d  |  Tag Warns: %d",
              rollup.flagged_rooms, rollup.room_count,
              rollup.total_doorway_hazards, rollup.total_tag_warnings);

  ImGui::Spacing();

  // Side-by-side comparison table against selected Vanilla ALTTP benchmark.
  const ImGuiTableFlags cmp_flags = ImGuiTableFlags_Borders |
                                    ImGuiTableFlags_RowBg |
                                    ImGuiTableFlags_SizingStretchProp;
  if (ImGui::BeginTable("##FunMetricsVanillaCmp", 3, cmp_flags)) {
    const std::string ref_col = absl::StrFormat(
        "Vanilla %.*s", static_cast<int>(ref.id.size()), ref.id.data());
    ImGui::TableSetupColumn("Metric", ImGuiTableColumnFlags_WidthStretch, 1.5f);
    ImGui::TableSetupColumn("Current", ImGuiTableColumnFlags_WidthStretch,
                            1.0f);
    ImGui::TableSetupColumn(ref_col.c_str(), ImGuiTableColumnFlags_WidthStretch,
                            1.0f);
    ImGui::TableHeadersRow();

    auto row = [](const char* label, const std::string& cur,
                  const std::string& base,
                  std::optional<ImVec4> cur_color = std::nullopt) {
      ImGui::TableNextRow();
      ImGui::TableSetColumnIndex(0);
      ImGui::TextUnformatted(label);
      ImGui::TableSetColumnIndex(1);
      if (cur_color.has_value()) {
        ImGui::TextColored(*cur_color, "%s", cur.c_str());
      } else {
        ImGui::TextUnformatted(cur.c_str());
      }
      ImGui::TableSetColumnIndex(2);
      ImGui::TextDisabled("%s", base.c_str());
    };

    row("Rooms", absl::StrFormat("%d", rollup.room_count),
        absl::StrFormat("%d", ref.room_count));
    row("Hearts / Mail",
        absl::StrFormat("%dH / %s", expected_hearts_,
                        zelda3::MailTierName(mail_tier_)),
        absl::StrFormat("%dH / %s", ref.expected_hearts,
                        zelda3::MailTierName(ref.expected_mail)));
    row("Peak Dmg/Heart", absl::StrFormat("%.3f", rollup.peak_damage_to_heart),
        absl::StrFormat("%.3f", ref.damage_to_heart_ratio),
        SeverityToColor(rollup.peak_severity));
    row("Peak Hit", absl::StrFormat("%.2fH", rollup.peak_hit_hearts),
        absl::StrFormat("%.2fH", ref.max_hit_hearts));
    row("Combat/Rest Rhythm",
        absl::StrFormat("%.0f%% (%d/%d)", rollup.combat_rest_rhythm * 100.0,
                        rollup.zero_enemy_rooms, rollup.room_count),
        absl::StrFormat("%.0f%%", ref.combat_rest_rhythm * 100.0));
    row("Breather Ratio",
        absl::StrFormat("%.0f%% (%d/%d)", rollup.breather_ratio * 100.0,
                        rollup.low_threat_rooms, rollup.room_count),
        absl::StrFormat("%.0f%%", ref.breather_ratio * 100.0));
    row("Max Pressure Streak",
        absl::StrFormat("%d", rollup.max_pressure_streak),
        absl::StrFormat("%d", ref.max_pressure_streak));
    row("Flagged Rooms", absl::StrFormat("%d", rollup.flagged_rooms),
        absl::StrFormat("%d", ref.flagged_rooms),
        rollup.flagged_rooms > 0 ? std::optional<ImVec4>(gui::GetWarningColor())
                                 : std::nullopt);

    ImGui::EndTable();
  }

  // Clickable flagged rooms list for quick navigation.
  if (rollup.flagged_rooms > 0) {
    ImGui::Spacing();
    ImGui::TextColored(gui::GetWarningColor(), "Flagged Rooms:");
    for (const auto& rm : rollup.rooms) {
      if (!rm.flagged) {
        continue;
      }
      const std::string btn =
          absl::StrFormat("0x%03X##JumpFlagged%d", rm.room_id, rm.room_id);
      if (on_jump_to_room_) {
        if (ImGui::SmallButton(btn.c_str())) {
          on_jump_to_room_(rm.room_id);
        }
        ImGui::SameLine();
      } else {
        ImGui::Text("0x%03X", rm.room_id);
        ImGui::SameLine();
      }
      ImGui::TextDisabled(
          "%s | %.2fH (%.3f) | %d/%d slots | %zu haz",
          zelda3::FunMetricSeverityName(rm.severity), rm.max_hit_hearts,
          rm.damage_to_heart_ratio, rm.sprite_slot_count,
          zelda3::kSpriteSlotErrorThreshold, rm.doorway_hazards.size());
    }
  }
}

}  // namespace yaze::editor
