#include "app/editor/dungeon/dungeon_editor_v2.h"

#include <algorithm>
#include <chrono>
#include <memory>
#include <utility>

#include "app/editor/dungeon/dungeon_project_labels.h"
#include "app/editor/dungeon/workspace/room_matrix_content.h"
#include "core/project.h"
#include "core/rom_settings.h"
#include "util/log.h"
#include "zelda3/dungeon/custom_object.h"
#include "zelda3/dungeon/draw_routines/draw_routine_registry.h"
#include "zelda3/dungeon/entrance_layout.h"
#include "zelda3/dungeon/room.h"
#include "zelda3/dungeon/room_default_entrance.h"

namespace yaze::editor {

std::vector<DungeonRenderEntranceCandidate>
DungeonEditorV2::BuildDungeonRenderEntranceCandidates() const {
  std::vector<DungeonRenderEntranceCandidate> candidates;
  candidates.reserve(entrances_.size());
  for (int slot = 0; slot < zelda3::kNumDungeonSpawnPoints; ++slot) {
    const auto& spawn = spawn_points_[slot];
    if (spawn.spawn_id() != slot) {
      continue;
    }
    candidates.push_back({
        .slot = slot,
        .room_id = spawn.room_id,
        .main_gfx = spawn.main_gfx,
    });
  }
  int active_entrances = zelda3::kNumRegularDungeonEntrances;
  if (rom_ && rom_->is_loaded()) {
    if (auto layout = zelda3::ResolveEntranceLayout(
            rom_->vector(), zelda3::EntranceLayoutAccess::kInspect);
        layout.ok()) {
      active_entrances = zelda3::ActiveRegularEntranceCount(*layout);
    } else {
      active_entrances = 0;
    }
  }
  const int total_slots =
      std::min(static_cast<int>(entrances_.size()),
               zelda3::kNumDungeonSpawnPoints + active_entrances);
  for (int slot = zelda3::kNumDungeonSpawnPoints; slot < total_slots; ++slot) {
    const auto& entrance = entrances_[slot];
    candidates.push_back({
        .slot = slot,
        .room_id = entrance.room_,
        .main_gfx = entrance.blockset_,
    });
  }
  return candidates;
}

const zelda3::RoomCensus* DungeonEditorV2::GetDungeonRenderContextCensus()
    const {
  if (dungeon_render_context_census_shutdown_) {
    return nullptr;
  }
  if (dungeon_render_context_census_pending_.valid()) {
    if (dungeon_render_context_census_pending_.wait_for(
            std::chrono::seconds(0)) != std::future_status::ready) {
      return nullptr;
    }
    auto census = dungeon_render_context_census_pending_.get();
    if (dungeon_render_context_pending_generation_ ==
        dungeon_render_context_census_generation_) {
      if (census.ok()) {
        dungeon_render_context_census_ = std::move(census).value();
        dungeon_render_context_census_error_.clear();
        ++dungeon_render_context_census_revision_;
      } else {
        dungeon_render_context_census_.reset();
        dungeon_render_context_census_error_ =
            std::string(census.status().message());
        LOG_WARN("DungeonEditorV2", "Render-context census failed: %s",
                 dungeon_render_context_census_error_);
      }
    } else {
      dungeon_render_context_census_attempted_ = false;
    }
  }
  if (dungeon_render_context_census_.has_value()) {
    return &*dungeon_render_context_census_;
  }
  if (dungeon_render_context_census_attempted_) {
    return nullptr;
  }
  dungeon_render_context_census_attempted_ = true;
  dungeon_render_context_census_error_.clear();
  if (rom_ == nullptr || !rom_->is_loaded()) {
    dungeon_render_context_census_error_ = "ROM is not loaded";
    return nullptr;
  }
  if (dependencies_.project == nullptr ||
      !dependencies_.project->hack_manifest.loaded()) {
    return nullptr;
  }

  // Capture while this session owns the runtime context. The worker must not
  // consult another session's assets or settings after a tab switch/teardown.
  // Registry construction reads the initial feature mode on this thread.
  (void)zelda3::DrawRoutineRegistry::Get();
  auto custom_objects =
      zelda3::CustomObjectManager::Get().CaptureRenderSnapshot(
          core::FeatureFlags::get().kEnableCustomObjects);
  auto addresses = core::RomSettings::Get().address_overrides();
  auto rom_copy = std::make_shared<Rom>(*rom_);
  core::ProjectRegistry project_registry =
      dependencies_.project->hack_manifest.project_registry();
  core::HackManifest manifest = dependencies_.project->hack_manifest;
  dungeon_render_context_pending_generation_ =
      dungeon_render_context_census_generation_;
  dungeon_render_context_census_stop_ = util::StopSource{};
  dungeon_render_context_census_pending_ = std::async(
      std::launch::async,
      [rom_copy, project_registry = std::move(project_registry),
       manifest = std::move(manifest),
       custom_objects = std::move(custom_objects),
       addresses = std::move(addresses),
       stop_token = dungeon_render_context_census_stop_.get_token()]() mutable {
        zelda3::RoomCensusOptions options;
        options.stop_token = stop_token;
        options.project = &project_registry;
        options.manifest = &manifest;
        options.custom_objects = &custom_objects;
        options.address_overrides = &addresses;
        options.resolve_sprite_names = false;
        return zelda3::ComputeRoomCensus(rom_copy.get(), options);
      });
  return nullptr;
}

void DungeonEditorV2::InvalidateDungeonRenderContextCensus() {
  dungeon_render_context_census_stop_.request_stop();
  if (workbench_matrix_) {
    workbench_matrix_->census_overlay().Invalidate();
  }
  if (room_matrix_panel_) {
    room_matrix_panel_->census_overlay().Invalidate();
  }
  dungeon_render_context_census_.reset();
  dungeon_render_context_census_attempted_ = false;
  ++dungeon_render_context_census_generation_;
  dungeon_render_context_census_error_.clear();
}

DungeonRenderContext DungeonEditorV2::ResolveDungeonRenderContextForRoom(
    int room_id) const {
  uint8_t room_header_blockset = 0xFF;
  if (room_id >= 0 && room_id < static_cast<int>(rooms_.size())) {
    if (const auto* room = rooms_.GetIfMaterialized(room_id)) {
      room_header_blockset = room->blockset();
    } else if (rom_ != nullptr && rom_->is_loaded()) {
      room_header_blockset =
          zelda3::LoadRoomHeaderFromRom(rom_, room_id).blockset();
    }
  }
  const auto candidates = BuildDungeonRenderEntranceCandidates();
  zelda3::RoomDefaultEntrance default_entrance;
  if (game_data_ != nullptr && room_id >= 0 &&
      room_id < static_cast<int>(game_data_->room_default_entrances.size())) {
    default_entrance = game_data_->room_default_entrances[room_id];
    if (default_entrance.main_blockset >=
        game_data_->main_blockset_ids.size()) {
      default_entrance = {};
    }
  }
  const auto* dungeon = dungeon_project_labels::FindDungeonForRoom(
      dependencies_.project, room_id);
  auto context = ResolveDungeonRenderContext(
      room_id, SelectedEntranceSlotForRoom(room_id), room_header_blockset,
      dungeon ? nullptr : GetDungeonRenderContextCensus(), candidates,
      default_entrance, dungeon);
  // A late census can fall back to the room's secondary group. An
  // out-of-range main ID still renders using the same fallback as LoadRoomGraphics.
  // Compare that resolved ID so a metadata refresh alone cannot drop cover.
  const auto* active = rooms_.GetIfMaterialized(room_id);
  const auto* data =
      active && active->game_data() ? active->game_data() : game_data_;
  if (!context.uses_entrance() && data && !data->main_blockset_ids.empty() &&
      context.effective_blockset() >= data->main_blockset_ids.size()) {
    const auto resolved = zelda3::ResolveRoomMainBlockset(
        room_id, room_header_blockset, context.effective_blockset(), *data);
    context.default_entrance.main_blockset = resolved.main_blockset;
  }
  return context;
}

void DungeonEditorV2::DropLocalEntranceContext() {
  const int previous_room = local_entrance_room_;
  local_entrance_slot_ = -1;
  local_entrance_room_ = -1;
  if (previous_room >= 0) {
    ApplyEntranceRenderContext(previous_room);
  }
}

void DungeonEditorV2::ApplyEntranceRenderContextToLoadedRooms() {
  // Collect first: applying a context must not run inside the room iteration.
  std::vector<int> loaded_room_ids;
  rooms_.ForEachMaterialized(
      [&loaded_room_ids](int room_id, const zelda3::Room& room) {
        if (room.IsLoaded()) {
          loaded_room_ids.push_back(room_id);
        }
      });
  for (const int room_id : loaded_room_ids) {
    // Resolves per room: a room with no entrance or an ambiguous owner keeps
    // its header fallback; nothing here picks an entrance for it.
    ApplyEntranceRenderContext(room_id);
  }
}

}  // namespace yaze::editor
