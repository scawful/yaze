#include "zelda3/screen/dungeon_map_labels.h"

#include "absl/strings/str_format.h"
#include "absl/strings/string_view.h"

namespace yaze::zelda3 {
namespace {

const core::DungeonEntry* FindRegistryDungeon(
    const core::ProjectRegistry* registry, absl::string_view registry_id) {
  if (!registry || registry_id.empty()) {
    return nullptr;
  }
  for (const auto& dungeon : registry->dungeons) {
    if (dungeon.id == registry_id) {
      return &dungeon;
    }
  }
  return nullptr;
}

}  // namespace

std::string ResolveDungeonMapSlotLabel(int slot,
                                       const core::ProjectRegistry* registry) {
  const auto& info = GetDungeonMapSlotInfo(slot);
  if (const auto* entry = FindRegistryDungeon(registry, info.registry_id);
      entry != nullptr && !entry->name.empty()) {
    if (!entry->id.empty()) {
      return absl::StrFormat("%s %s", entry->id, entry->name);
    }
    return entry->name;
  }
  if (info.used && info.registry_id[0] != '\0') {
    return absl::StrFormat("%s %s", info.registry_id, info.default_name);
  }
  return info.default_name;
}

std::string FormatDungeonMapSlotIdentity(int slot) {
  const auto& info = GetDungeonMapSlotInfo(slot);
  if (info.used && info.registry_id[0] != '\0') {
    return absl::StrFormat("%s · $040C=$%02X · slot %d · vanilla %s",
                           info.registry_id, info.dungeon_id_040c, info.slot,
                           info.vanilla_name);
  }
  return absl::StrFormat("unused · slot %d · vanilla %s", info.slot,
                         info.vanilla_name);
}

std::array<std::string, kNumDungeons> ResolveDungeonMapSlotLabels(
    const core::ProjectRegistry* registry) {
  std::array<std::string, kNumDungeons> labels;
  for (int i = 0; i < kNumDungeons; ++i) {
    labels[static_cast<size_t>(i)] = ResolveDungeonMapSlotLabel(i, registry);
  }
  return labels;
}

}  // namespace yaze::zelda3
