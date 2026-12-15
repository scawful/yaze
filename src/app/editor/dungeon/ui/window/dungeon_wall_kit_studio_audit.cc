#include "app/editor/dungeon/ui/window/dungeon_wall_kit_studio_panel.h"

#include <memory>
#include <optional>
#include <set>
#include <string>

#include "rom/rom.h"
#include "zelda3/dungeon/dungeon_room_diagnostics.h"
#include "zelda3/dungeon/room_census.h"
#include "zelda3/dungeon/room_links.h"

namespace yaze::editor {

const zelda3::Room* DungeonWallKitStudioPanel::LookupRoomForAudit(int room_id) {
  const int room_count = rooms_
                             ? static_cast<int>(rooms_->size())
                             : (rom_ && rom_->is_loaded()
                                    ? zelda3::ResolveRoomCount(rom_->vector())
                                    : zelda3::kNumberOfRooms);
  if (room_id < 0 || room_id >= room_count) {
    return nullptr;
  }
  if (rooms_ != nullptr) {
    if (const auto* loaded = rooms_->GetIfLoaded(room_id); loaded != nullptr) {
      return loaded;
    }
  }
  if (rom_ == nullptr || !rom_->is_loaded()) {
    return nullptr;
  }
  if (static_cast<int>(header_fallback_cache_.size()) < room_count) {
    header_fallback_cache_.resize(room_count);
  }
  if (!header_fallback_cache_[static_cast<size_t>(room_id)]) {
    header_fallback_cache_[static_cast<size_t>(room_id)] =
        std::make_unique<zelda3::Room>(
            zelda3::LoadRoomHeaderFromRom(rom_, room_id));
  }
  return header_fallback_cache_[static_cast<size_t>(room_id)].get();
}

zelda3::RoomStairSlotUsesResolution
DungeonWallKitStudioPanel::LookupRoomStairSlotUsesForAudit(
    int room_id, const std::set<uint8_t>& warp_tags) {
  const int room_count = rooms_
                             ? static_cast<int>(rooms_->size())
                             : (rom_ && rom_->is_loaded()
                                    ? zelda3::ResolveRoomCount(rom_->vector())
                                    : zelda3::kNumberOfRooms);
  if (rom_ == nullptr || !rom_->is_loaded()) {
    return zelda3::RoomStairSlotUsesResolution::Unclassified("no ROM loaded");
  }
  if (room_id < 0 || room_id >= room_count) {
    return zelda3::RoomStairSlotUsesResolution::Unclassified(
        "room ID out of range");
  }
  if (rooms_ != nullptr) {
    if (const auto* loaded = rooms_->GetIfLoaded(room_id); loaded != nullptr) {
      if (!loaded->object_load_status().ok()) {
        return zelda3::RoomStairSlotUsesResolution::Unclassified(
            std::string(loaded->object_load_status().message()));
      }
      if (loaded->AreObjectsLoaded()) {
        const auto facts = zelda3::CollectRoomLinkFacts(rom_, *loaded, nullptr);
        if (!facts.ok()) {
          return zelda3::RoomStairSlotUsesResolution::Unclassified(
              std::string(facts.status().message()));
        }
        return zelda3::ClassifyRoomStairSlots(*facts, warp_tags, room_count);
      }
    }
  }
  if (stair_slot_uses_cache_warp_tags_ != warp_tags) {
    stair_slot_uses_cache_.clear();
    stair_slot_uses_cache_warp_tags_ = warp_tags;
  }
  if (static_cast<int>(stair_slot_uses_cache_.size()) < room_count) {
    stair_slot_uses_cache_.resize(static_cast<size_t>(room_count));
  }
  auto& entry = stair_slot_uses_cache_[static_cast<size_t>(room_id)];
  if (!entry.populated) {
    entry.populated = true;
    zelda3::Room loaded_room = zelda3::LoadRoomHeaderFromRom(rom_, room_id);
    loaded_room.LoadObjects();
    if (!loaded_room.object_load_status().ok()) {
      entry.result = zelda3::RoomStairSlotUsesResolution::Unclassified(
          std::string(loaded_room.object_load_status().message()));
    } else if (!loaded_room.AreObjectsLoaded()) {
      entry.result = zelda3::RoomStairSlotUsesResolution::Unclassified(
          "room objects not loaded");
    } else {
      const auto facts =
          zelda3::CollectRoomLinkFacts(rom_, loaded_room, nullptr);
      if (!facts.ok()) {
        entry.result = zelda3::RoomStairSlotUsesResolution::Unclassified(
            std::string(facts.status().message()));
      } else {
        entry.result =
            zelda3::ClassifyRoomStairSlots(*facts, warp_tags, room_count);
      }
    }
  }
  return entry.result;
}

void DungeonWallKitStudioPanel::RefreshRoomAudits() {
  audit_dirty_ = false;
  stair_audit_ = {};
  stair_slot_use_error_.clear();
  pit_audit_ = {};
  construction_findings_.clear();
  custom_collision_count_ = 0;

  if (rooms_ == nullptr || current_room_id_ < 0 ||
      current_room_id_ >= static_cast<int>(rooms_->size())) {
    return;
  }
  const auto* room = rooms_->GetIfMaterialized(current_room_id_);
  if (room == nullptr) {
    return;
  }

  // Which slots a stair, teleport door or warp tag reads, by the same rules
  // as the connected room graph. Without this, unused header bytes would be
  // reported as broken stairs and offered a Fix.
  const std::set<uint8_t> warp_tags =
      project_ ? zelda3::RoomCensusWarpTagsFromManifest(project_->hack_manifest)
               : std::set<uint8_t>{};
  std::optional<zelda3::RoomStairSlotUses> slot_uses;
  if (rom_ && rom_->is_loaded()) {
    if (!room->object_load_status().ok()) {
      stair_slot_use_error_ = std::string(room->object_load_status().message());
    } else {
      const auto facts = zelda3::CollectRoomLinkFacts(rom_, *room, nullptr);
      if (facts.ok()) {
        slot_uses = zelda3::ClassifyRoomStairSlots(
            *facts, warp_tags, static_cast<int>(rooms_->size()));
      } else {
        stair_slot_use_error_ = std::string(facts.status().message());
      }
    }
  } else {
    stair_slot_use_error_ = "no ROM loaded";
  }
  stair_audit_ = zelda3::AuditRoomStairs(
      current_room_id_, [this](int id) { return LookupRoomForAudit(id); },
      slot_uses ? &*slot_uses : nullptr,
      [this, &warp_tags,
       &slot_uses](int id) -> zelda3::RoomStairSlotUsesResolution {
        if (id == current_room_id_) {
          return slot_uses ? zelda3::RoomStairSlotUsesResolution(*slot_uses)
                           : zelda3::RoomStairSlotUsesResolution::Unclassified(
                                 stair_slot_use_error_);
        }
        return LookupRoomStairSlotUsesForAudit(id, warp_tags);
      });
  pit_audit_ = zelda3::AuditRoomPits(rom_, *room);
  if (rom_ && rom_->is_loaded())
    construction_findings_ = zelda3::ReviewRoomConstruction(*rom_, *room);
  custom_collision_count_ = zelda3::CountRoomCustomCollisionOverrides(*room);
}

}  // namespace yaze::editor
