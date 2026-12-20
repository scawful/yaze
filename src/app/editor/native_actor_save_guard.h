#pragma once
#include <algorithm>
#include "core/hack_manifest.h"
#include "rom/expanded_overworld_layout_descriptor.h"

namespace yaze::editor {
using ActorSaveRanges = std::vector<std::pair<uint32_t, uint32_t>>;

// Suppress bank-level conflicts only for the exact re-pack produced by moving
// bound actors within one list. Both images must independently satisfy
// the native directory, CRC, placement and pointer contracts. Other ranges
// still go to normal manifest analysis, including any protected hook.
inline bool FilterReplayedActorMove(const core::HackManifest& manifest,
                                    const std::vector<uint8_t>& before,
                                    const std::vector<uint8_t>& after,
                                    ActorSaveRanges& ranges) {
  constexpr uint32_t start = 0x260000;
  if (before.size() != after.size() ||
      manifest.hack_name() != "Oracle of Secrets" ||
      !std::any_of(ranges.begin(), ranges.end(), [](auto r) {
        return r.first < 0x261000 && r.second > start;
      }))
    return false;
  auto a = rom::InspectLyraLayout(before.data(), before.size());
  auto b = rom::InspectLyraLayout(after.data(), after.size());
  auto valid = [](const auto& l) {
    return rom::IsNativeSpecialOverworldLayout(l) && l.revision == 5 &&
           l.capacity == 192 && l.tail_actor_bank == 0x4C &&
           l.has_authoring_metadata && !l.has_stale_crcs();
  };
  if (!valid(a) || !valid(b) || a.entries.size() != b.entries.size())
    return false;
  const rom::LyraLayoutEntry *actors = nullptr, *metadata = nullptr;
  std::array<const rom::LyraLayoutEntry*, 3> tables{};
  for (size_t i = 0; i < a.entries.size(); ++i) {
    const auto& old = a.entries[i];
    const auto& now = b.entries[i];
    if (old.id != now.id || old.kind != now.kind ||
        old.pc_address != now.pc_address ||
        old.snes_address != now.snes_address || old.stride != now.stride ||
        old.count != now.count)
      return false;
    if (old.id == 100)
      actors = &old;
    if (old.id == rom::kNativeAuthoringMetadataTableId)
      metadata = &old;
    if (old.id >= 16 && old.id <= 18)
      tables[old.id - 16] = &old;
  }
  if (!actors || actors->pc_address != start || actors->stride != 1 ||
      actors->count > 4096 || !metadata ||
      metadata->count * size_t(metadata->stride) !=
          rom::kNativeAuthoringMetadataSize)
    return false;
  const auto end = start + actors->count;
  if (end > before.size() ||
      metadata->pc_address + rom::kNativeAuthoringMetadataSize > before.size())
    return false;
  auto decode = [&](const auto& bytes) {
    return rom::DecodeNativeOverworldAuthoringMetadata(
        {bytes.data() + metadata->pc_address,
         rom::kNativeAuthoringMetadataSize},
        a.capacity, 256);
  };
  auto old = decode(before), now = decode(after);
  if (!old.ok() || !now.ok() ||
      old->placements.size() != now->placements.size() ||
      old->next_placement_id != now->next_placement_id ||
      old->schema_version != now->schema_version ||
      !rom::PlanNativeOverworldSpriteSave(before, {}, &*old).ok() ||
      !rom::PlanNativeOverworldSpriteSave(after, {}, &*now).ok())
    return false;
  std::optional<rom::NativeOverworldSpriteEdit> edit;
  for (size_t i = 0; i < old->placements.size(); ++i) {
    auto& prev = old->placements[i];
    auto& next = now->placements[i];
    if (prev == next)
      continue;
    if (prev.id != next.id || prev.state != rom::NativePlacementState::kBound ||
        prev.state != next.state)
      return false;
    const auto* from =
        std::get_if<rom::NativeAuthoringSpritePlacement>(&prev.value);
    const auto* to =
        std::get_if<rom::NativeAuthoringSpritePlacement>(&next.value);
    if (!from || !to || from->owner_map < 160 || from->owner_map >= 192 ||
        from->phase >= 3 || from->owner_map != to->owner_map ||
        from->phase != to->phase || from->ordinal != to->ordinal ||
        from->packed[2] != to->packed[2])
      return false;
    // Rebuild this list once from the on-disk source. Apply each matching
    // placement to that same copy, never to the already edited byte stream.
    if (edit) {
      if (edit->phase != from->phase || edit->map_id != from->owner_map)
        return false;
    } else {
      auto* t = tables[from->phase];
      if (!t || t->count != 192 || t->stride != 2)
        return false;
      size_t ptr = t->pc_address + 2 * from->owner_map;
      if (ptr + 1 >= before.size())
        return false;
      auto word = before[ptr] + 256 * before[ptr + 1];
      if (word < 0x8000)
        return false;
      size_t at = start + (word - 0x8000);
      auto first = at;
      while (at < end && before[at] != 255)
        at += 3;
      if (at >= end || at - first < 3u * (from->ordinal + 1))
        return false;
      edit.emplace();
      edit->phase = from->phase;
      edit->map_id = from->owner_map;
      edit->value.assign(before.begin() + first, before.begin() + at + 1);
    }
    const size_t offset = 3u * from->ordinal;
    if (offset + 3 >= edit->value.size() ||
        !std::equal(from->packed.begin(), from->packed.end(),
                    edit->value.begin() + offset))
      return false;
    std::copy(to->packed.begin(), to->packed.end(),
              edit->value.begin() + offset);
  }
  if (!edit)
    return false;
  auto replay = rom::PlanNativeOverworldSpriteSave(before, {&*edit, 1}, &*now);
  if (!replay.ok())
    return false;
  size_t payload = 0;
  for (const auto& write : *replay) {
    if (write.address < 0 ||
        size_t(write.address) + write.bytes.size() > after.size() ||
        !std::equal(write.bytes.begin(), write.bytes.end(),
                    after.begin() + write.address))
      return false;
    if (write.address == start)
      payload = write.bytes.size();
  }
  if (payload == 0 || payload > actors->count ||
      !std::equal(before.begin() + start + payload, before.begin() + end,
                  after.begin() + start + payload))
    return false;
  for (size_t i = 0; i < payload; ++i)
    if (manifest.ClassifyAddress(0x4C8000 + i) !=
        core::AddressOwnership::kAsmOwned)
      return false;
  ActorSaveRanges kept;
  for (auto [lo, hi] : ranges) {
    if (lo >= hi)
      return false;
    if (hi <= start || lo >= start + payload) {
      kept.emplace_back(lo, hi);
      continue;
    }
    if (lo < start)
      kept.emplace_back(lo, start);
    if (hi > start + payload)
      kept.emplace_back(start + payload, hi);
  }
  ranges = std::move(kept);
  return true;
}
}  // namespace yaze::editor
