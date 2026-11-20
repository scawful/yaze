#ifndef YAZE_ZELDA3_SCREEN_DUNGEON_MAP_LABELS_H
#define YAZE_ZELDA3_SCREEN_DUNGEON_MAP_LABELS_H

#include <array>
#include <string>

#include "core/hack_manifest.h"
#include "zelda3/screen/dungeon_map.h"

namespace yaze::zelda3 {

/**
 * @brief Fixed pause-map slot identity for Oracle of Secrets.
 *
 * Slot index matches bank $0A dungeon-map tables and `$040C / 2`. Registry
 * ids follow Scripts/Generate/dungeon_maps.py SLOTS. Unused slots keep a clear
 * vanilla husk label so authors do not confuse them with live OoS dungeons.
 */
struct DungeonMapSlotInfo {
  int slot = 0;
  const char* registry_id = "";  // "" for unused slots
  const char* default_name = "";
  const char* vanilla_name = "";
  int dungeon_id_040c =
      0;  // even runtime dungeon id; unused when registry_id empty
  bool used = false;
};

constexpr std::array<DungeonMapSlotInfo, kNumDungeons> kOracleDungeonMapSlots{{
    {0, "SOC", "Shrine of Courage", "Sewers/Sanctuary", 0x00, true},
    {1, "", "Unused (vanilla Hyrule Castle)", "Hyrule Castle", 0x02, false},
    {2, "D8", "Sky Tower", "Eastern Palace", 0x04, true},
    {3, "SOP", "Shrine of Power", "Desert Palace", 0x06, true},
    {4, "", "Unused (vanilla Tower of Hera)", "Tower of Hera", 0x08, false},
    {5, "D2", "Tail Palace", "Agahnim's Tower", 0x0A, true},
    {6, "D1", "Mushroom Grotto", "Palace of Darkness", 0x0C, true},
    {7, "D6", "Goron Mines", "Swamp Palace", 0x0E, true},
    {8, "D3", "Kalyxo Castle", "Skull Woods", 0x10, true},
    {9, "D5", "Glacia Estate", "Thieves' Town", 0x12, true},
    {10, "SOW", "Shrine of Wisdom", "Ice Palace", 0x14, true},
    {11, "D4", "Zora Temple", "Misery Mire", 0x16, true},
    {12, "D7", "Dragon Ship", "Turtle Rock", 0x18, true},
    {13, "FOS", "Fortress of Secrets", "Ganon's Tower", 0x1A, true},
}};

inline const DungeonMapSlotInfo& GetDungeonMapSlotInfo(int slot) {
  if (slot < 0 || slot >= kNumDungeons) {
    return kOracleDungeonMapSlots[0];
  }
  return kOracleDungeonMapSlots[static_cast<size_t>(slot)];
}

// Project registry name when DungeonEntry.id matches the slot; else default.
std::string ResolveDungeonMapSlotLabel(
    int slot, const core::ProjectRegistry* registry = nullptr);

// Secondary identity line for the Screen Editor selection pane.
std::string FormatDungeonMapSlotIdentity(int slot);

// Default display names for all 14 slots (registry overlay applied when set).
std::array<std::string, kNumDungeons> ResolveDungeonMapSlotLabels(
    const core::ProjectRegistry* registry = nullptr);

}  // namespace yaze::zelda3

#endif  // YAZE_ZELDA3_SCREEN_DUNGEON_MAP_LABELS_H
