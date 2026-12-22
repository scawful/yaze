#include "rom/expanded_overworld_layout_descriptor.h"

#include <algorithm>
#include <array>
#include <map>
#include <set>
#include <utility>
#include <vector>

#include "absl/strings/str_format.h"
#include "rom/expanded_tables_descriptor.h"
#include "rom/native_overworld_authoring_metadata.h"
#include "rom/native_overworld_storage.h"

namespace yaze::rom {
namespace {
const LyraLayoutEntry& Entry(const LyraLayoutInspection& layout, uint16_t id) {
  return *std::find_if(layout.entries.begin(), layout.entries.end(),
                       [id](const auto& e) { return e.id == id; });
}
uint16_t Word(const std::vector<uint8_t>& bytes, size_t pc) {
  return bytes[pc] | (bytes[pc + 1] << 8);
}
bool Intersects(size_t start, size_t length, size_t other,
                size_t other_length) {
  return start < other + other_length && other < start + length;
}
// The descriptor cannot grant permission to overwrite the original engine's
// shorter tables. Exact sprite pointer mirrors are the only permitted aliases.
absl::Status CheckStorage(const LyraLayoutInspection& layout, size_t start,
                          size_t length, uint16_t id, bool native_mirror) {
  if (id != 0 && Intersects(start, length, 0x4C881, 0x4D62E - 0x4C881))
    return absl::PermissionDeniedError(
        "Native sprite allocation aliases original sprite storage");
  for (const auto& native_ranges :
       {std::span<const internal::NativeOverworldTableStorage>(
            internal::kProperties),
        std::span<const internal::NativeOverworldTableStorage>(
            internal::kOtherNativeStorage)}) {
    for (const auto& native : native_ranges) {
      if (native.native_pc == 0)
        continue;
      const size_t stride =
          native.id >= 500 ? 1 : Entry(layout, native.id).stride;
      const size_t size = native.native_count * stride;
      if (!Intersects(start, length, native.native_pc, size))
        continue;
      if (id != native.id || id < 16 || id > 18 || start != native.native_pc ||
          length != size)
        return absl::PermissionDeniedError(
            "Native sprite allocation aliases another original table");
    }
  }
  for (const auto& other : layout.entries) {
    if (!Intersects(start, length, other.pc_address,
                    other.count * other.stride))
      continue;
    // A mirror may coincide with its own 160-row directory table, but must
    // never overlap a different allocation or a relocated part of that table.
    if (other.id != id ||
        (native_mirror &&
         (start != other.pc_address || length != other.count * other.stride)))
      return absl::PermissionDeniedError(
          "Native sprite storage overlaps another directory allocation");
  }
  return absl::OkStatus();
}

absl::Status ValidateSpritePlacementWitnessForPartition(
    const NativeOverworldAuthoringMetadata& witness,
    const std::array<std::vector<std::vector<uint8_t>>, 3>& lists, size_t first,
    size_t count, uint16_t capacity) {
  for (const auto& placement : witness.placements) {
    if (placement.state != NativePlacementState::kBound)
      continue;
    const auto* sprite =
        std::get_if<NativeAuthoringSpritePlacement>(&placement.value);
    if (!sprite)
      continue;
    if (sprite->phase > 2 || sprite->owner_map >= capacity)
      return absl::FailedPreconditionError(
          "Native placement witness references a map outside the current "
          "sprite partition");
    if (sprite->owner_map < first || sprite->owner_map >= first + count)
      continue;
    const auto& list = lists[sprite->phase][sprite->owner_map - first];
    if (list.empty() || list.back() != 0xFF)
      return absl::FailedPreconditionError(
          "Native sprite stream missing terminator for placement witness");
    const size_t triples = (list.size() - 1) / 3;
    if (sprite->ordinal >= triples)
      return absl::FailedPreconditionError(
          "Native placement ordinal exceeds proposed sprite stream");
    for (int i = 0; i < 3; ++i) {
      if (list[sprite->ordinal * 3 + i] != sprite->packed[i])
        return absl::FailedPreconditionError(
            "Native placement witness disagrees with proposed sprite stream");
    }
  }
  return absl::OkStatus();
}

using SpriteEditMap =
    std::map<std::pair<uint16_t, uint16_t>, const std::vector<uint8_t>*>;
constexpr std::array<size_t, 3> kSpritePointerMirrors = {0x141438, 0x141578,
                                                         0x1416B8};

absl::StatusOr<SpriteEditMap> IndexSpriteEdits(
    std::span<const NativeOverworldSpriteEdit> edits, uint16_t capacity) {
  SpriteEditMap changed;
  for (const auto& edit : edits) {
    if (edit.phase >= 3 || edit.map_id >= capacity || edit.value.empty() ||
        edit.value.size() > 128 * 3 + 1 || edit.value.size() % 3 != 1 ||
        edit.value.back() != 0xFF ||
        !changed.emplace(std::pair{edit.phase, edit.map_id}, &edit.value)
             .second)
      return absl::InvalidArgumentError(
          "Invalid or duplicate native sprite edit");
    for (size_t i = 0; i + 1 < edit.value.size(); i += 3)
      if (edit.value[i] == 0xFF)
        return absl::InvalidArgumentError(
            "Native sprite Y byte collides with terminator");
  }
  return changed;
}

// Partition 0 is the original bank09 pool for maps $00-$9F; partition 1 is the
// tail pool. `lists` holds each map's stream with the edits applied.
struct SpritePartition {
  size_t first = 0;
  size_t count = 0;
  size_t begin = 0;
  size_t end = 0;
  int bank_base = 0;
  std::array<std::vector<std::vector<uint8_t>>, 3> lists;
  bool any_change = false;
};

absl::StatusOr<SpritePartition> ReadSpritePartition(
    const std::vector<uint8_t>& baseline, const LyraLayoutInspection& layout,
    const SpriteEditMap& changed, int partition) {
  const auto& actors = Entry(layout, 100);
  SpritePartition result;
  const size_t first = result.first = partition == 0 ? 0 : 160;
  const size_t count = result.count =
      partition == 0 ? 160 : layout.capacity - 160;
  const size_t begin = result.begin =
      partition == 0 ? 0x4C881 : actors.pc_address;
  size_t end = partition == 0 ? 0x4D62E : begin + actors.count;
  const int bank_base = result.bank_base =
      partition == 0 ? 0x40000
                     : (layout.tail_actor_bank & 0x7F) * 0x8000 - 0x8000;
  if (partition == 0) {
    const auto room_table = Word(baseline, 0x4C298);
    if (room_table >= 0x8000 && 0x40000 + room_table >= begin &&
        0x40000 + room_table < end)
      end = 0x40000 + room_table;
  }
  if (end <= begin || end > baseline.size())
    return absl::FailedPreconditionError(
        "Native sprite storage is empty or truncated");
  result.end = end;
  for (int phase = 0; phase < 3; ++phase) {
    const auto& pointers = Entry(layout, 16 + phase);
    if (partition == 0 &&
        !std::equal(baseline.begin() + pointers.pc_address,
                    baseline.begin() + pointers.pc_address + 160 * 2,
                    baseline.begin() + kSpritePointerMirrors[phase]))
      return absl::FailedPreconditionError(
          "Native sprite pointer mirrors disagree before Save");
    for (size_t map = first; map < first + count; ++map) {
      const auto pointer = Word(baseline, pointers.pc_address + map * 2);
      size_t at = bank_base + pointer;
      if (pointer < 0x8000 || at < begin || at >= end)
        return absl::FailedPreconditionError(
            "Native sprite pointer outside its declared storage");
      const size_t start = at;
      while (at < end && baseline[at] != 0xFF) {
        if (end - at < 3)
          return absl::FailedPreconditionError(
              "Native sprite stream is truncated");
        at += 3;
      }
      if (at >= end)
        return absl::FailedPreconditionError(
            "Native sprite stream is unterminated");
      std::vector<uint8_t> bytes(baseline.begin() + start,
                                 baseline.begin() + at + 1);
      const auto edit = changed.find({phase, static_cast<uint16_t>(map)});
      if (edit != changed.end()) {
        result.any_change |= bytes != *edit->second;
        bytes = *edit->second;
      }
      result.lists[phase].push_back(std::move(bytes));
    }
  }
  return result;
}

// A list in a later phase can also be an input to a source patch. Keep the
// existing locations of unchanged streams when possible. A fully packed save
// is still available if the gaps cannot accommodate all the changed lists.
using SpritePointers = std::map<std::vector<uint8_t>, uint16_t>;
void TryToKeepMainSpriteLocations(const std::vector<uint8_t>& baseline,
                                  const LyraLayoutInspection& layout,
                                  const SpritePartition& pool,
                                  SpritePointers& shared,
                                  std::vector<uint8_t>& payload) {
  const size_t size = pool.end - pool.begin;
  std::vector<uint8_t> occupied(size, 0);
  SpritePointers assigned;
  for (size_t phase = 0; phase < pool.lists.size(); ++phase) {
    const auto table = Entry(layout, 16 + phase).pc_address;
    for (size_t map = 0; map < pool.count; ++map) {
      const auto& bytes = pool.lists[phase][map];
      auto& pointer = assigned[bytes];
      if (pointer != 0)
        continue;
      // ReadSpritePartition already checked all original pointers and mirrors.
      const auto old = Word(baseline, table + map * 2);
      const size_t at = pool.bank_base + old;
      if (bytes.size() > pool.end - at ||
          !std::equal(bytes.begin(), bytes.end(), baseline.begin() + at))
        continue;
      auto pos = occupied.begin() + (at - pool.begin);
      if (std::find(pos, pos + bytes.size(), 1) != pos + bytes.size())
        return;
      std::fill_n(pos, bytes.size(), 1);
      pointer = old;
    }
  }
  // Place the largest new lists first. A shared list consumes one slot, even
  // if several maps or phases start using it in the same edit.
  std::vector<SpritePointers::iterator> pending;
  for (auto it = assigned.begin(); it != assigned.end(); ++it)
    if (it->second == 0)
      pending.push_back(it);
  std::stable_sort(pending.begin(), pending.end(), [](auto a, auto b) {
    return a->first.size() > b->first.size();
  });
  for (const auto it : pending) {
    const auto length = it->first.size();
    const auto pos = std::search_n(occupied.begin(), occupied.end(), length, 0);
    if (pos == occupied.end())
      return;
    std::fill_n(pos, length, 1);
    it->second = static_cast<uint16_t>(pool.begin - pool.bank_base +
                                       (pos - occupied.begin()));
  }
  // Keep holes byte-for-byte intact. They are available to a later edit,
  // and are not counted by MeasureNativeMainSpriteData.
  const auto used_end = std::find(occupied.rbegin(), occupied.rend(), 1).base();
  payload.assign(baseline.begin() + pool.begin,
                 baseline.begin() + pool.begin + (used_end - occupied.begin()));
  for (const auto it : pending)
    std::copy(it->first.begin(), it->first.end(),
              payload.begin() + (pool.bank_base + it->second - pool.begin));
  shared = std::move(assigned);
}
}  // namespace

absl::StatusOr<NativeSpriteDataRoom> MeasureNativeMainSpriteData(
    const std::vector<uint8_t>& baseline,
    std::span<const NativeOverworldSpriteEdit> edits) {
  const auto layout = InspectLyraLayout(baseline.data(), baseline.size());
  if (layout.presence != LyraLayoutPresence::kValid ||
      !IsNativeSpecialOverworldLayout(layout))
    return absl::FailedPreconditionError(
        "Native sprite data requires a valid native special-overworld "
        "directory");
  const auto changed = IndexSpriteEdits(edits, layout.capacity);
  if (!changed.ok())
    return changed.status();
  const auto pool = ReadSpritePartition(baseline, layout, *changed, 0);
  if (!pool.ok())
    return pool.status();
  // Save stores identical lists once.
  std::set<std::vector<uint8_t>> unique;
  for (const auto& phase : pool->lists)
    unique.insert(phase.begin(), phase.end());
  NativeSpriteDataRoom room;
  room.total = static_cast<int>(pool->end - pool->begin);
  for (const auto& bytes : unique)
    room.used += static_cast<int>(bytes.size());
  return room;
}

absl::StatusOr<std::vector<NativeOverworldSpriteWrite>>
PlanNativeOverworldSpriteSave(
    const std::vector<uint8_t>& baseline,
    std::span<const NativeOverworldSpriteEdit> edits,
    const NativeOverworldAuthoringMetadata* placement_witness) {
  std::vector<NativeOverworldSpriteWrite> plan;
  if (edits.empty() && !placement_witness)
    return plan;
  const auto layout = InspectLyraLayout(baseline.data(), baseline.size());
  if (layout.presence != LyraLayoutPresence::kValid ||
      !IsNativeSpecialOverworldLayout(layout))
    return absl::FailedPreconditionError(
        "Native sprite planning requires a valid native special-overworld "
        "directory");
  if (placement_witness && !layout.has_authoring_metadata)
    return absl::InvalidArgumentError(
        "Native placement witness requires authoring metadata in layout");
  if (placement_witness) {
    const auto expanded_tables = InspectExpandedTables(baseline);
    if (!expanded_tables.ok())
      return expanded_tables.status();
    const uint16_t max_return_count =
        (expanded_tables->has_value() && (*expanded_tables)->has_exits_256())
            ? (*expanded_tables)->exit_capacity
            : 0x4F;
    const auto encoded = EncodeNativeOverworldAuthoringMetadata(
        *placement_witness, layout.capacity, max_return_count);
    if (!encoded.ok())
      return encoded.status();
    const auto& metadata = Entry(layout, kNativeAuthoringMetadataTableId);
    const auto storage =
        CheckStorage(layout, metadata.pc_address, kNativeAuthoringMetadataSize,
                     metadata.id, false);
    if (!storage.ok())
      return storage;
  }
  const auto indexed = IndexSpriteEdits(edits, layout.capacity);
  if (!indexed.ok())
    return indexed.status();
  const auto& changed = *indexed;
  const auto& actors = Entry(layout, 100);
  for (int partition = 0; partition < (layout.capacity == 192 ? 2 : 1);
       ++partition) {
    const auto pool = ReadSpritePartition(baseline, layout, changed, partition);
    if (!pool.ok())
      return pool.status();
    const auto& [first, count, begin, end, bank_base, lists, any_change] =
        *pool;
    // Tail lists may grow table 100 into the free (00/FF) bytes that follow
    // it, up to the next directory allocation, the end of its bank, or 32 KiB.
    // This is the rule Oracle's tail_sprite_append.py applies.
    size_t limit = end;
    if (partition == 1) {
      size_t stop = std::min({static_cast<size_t>(bank_base) + 0x10000,
                              begin + 0x8000, baseline.size()});
      for (const auto& other : layout.entries)
        if (other.pc_address >= end && other.pc_address < stop)
          stop = other.pc_address;
      while (limit < stop &&
             (baseline[limit] == 0x00 || baseline[limit] == 0xFF))
        ++limit;
    }
    if (placement_witness) {
      auto status = ValidateSpritePlacementWitnessForPartition(
          *placement_witness, lists, first, count, layout.capacity);
      if (!status.ok())
        return status;
    }
    if (layout.has_authoring_metadata && any_change && !placement_witness)
      return absl::FailedPreconditionError(
          "Authoring metadata sprite Save requires stable placement-ID "
          "binding");
    if (!any_change)
      continue;
    const auto data_status = CheckStorage(layout, begin, end - begin,
                                          partition == 0 ? 0 : 100, false);
    if (!data_status.ok())
      return data_status;
    SpritePointers shared;
    std::vector<uint8_t> payload;
    if (partition == 0)
      TryToKeepMainSpriteLocations(baseline, layout, *pool, shared, payload);
    for (int phase = 0; phase < 3; ++phase) {
      const auto& table = Entry(layout, 16 + phase);
      const size_t at = table.pc_address + first * 2;
      const auto status = CheckStorage(layout, at, count * 2, table.id, false);
      if (!status.ok())
        return status;
      std::vector<uint8_t> pointers;
      for (const auto& bytes : lists[phase]) {
        auto found = shared.find(bytes);
        if (found == shared.end()) {
          if (payload.size() + bytes.size() > limit - begin) {
            if (partition == 0)
              return absl::ResourceExhaustedError(
                  "Native sprite data exceeds declared storage; no bytes "
                  "written");
            return absl::ResourceExhaustedError(absl::StrFormat(
                "Native tail sprite data does not fit. Table 100 holds %d "
                "bytes and can grow only to %d: at PC $%06X the next byte is "
                "in use, another table starts, or bank $%02X ends. No bytes "
                "written",
                end - begin, limit - begin, limit, layout.tail_actor_bank));
          }
          const size_t address = begin + payload.size() - bank_base;
          if (address < 0x8000 || address > 0xFFFF)
            return absl::FailedPreconditionError(
                "Native sprite pointer crosses its bank");
          found = shared.emplace(bytes, static_cast<uint16_t>(address)).first;
          payload.insert(payload.end(), bytes.begin(), bytes.end());
        }
        pointers.push_back(static_cast<uint8_t>(found->second));
        pointers.push_back(static_cast<uint8_t>(found->second >> 8));
      }
      if (partition == 0) {
        const auto mirror_status = CheckStorage(
            layout, kSpritePointerMirrors[phase], 320, table.id, true);
        if (!mirror_status.ok())
          return mirror_status;
        plan.push_back(
            {static_cast<int>(kSpritePointerMirrors[phase]), pointers});
      }
      plan.push_back({static_cast<int>(at), std::move(pointers)});
    }
    if (partition == 1 && payload.size() > end - begin) {
      // Grow table 100. The count never shrinks; the caller reseals CRCs.
      const auto grown_status =
          CheckStorage(layout, begin, payload.size(), 100, false);
      if (!grown_status.ok())
        return grown_status;
      const size_t row =
          0x147000 + 32 +
          static_cast<size_t>(&actors - layout.entries.data()) * 16;
      if (Word(baseline, row) != 100 || Word(baseline, row + 8) != actors.count)
        return absl::FailedPreconditionError(
            "Native actor directory row does not match table 100");
      const auto grown = static_cast<uint16_t>(payload.size());
      plan.push_back(
          {static_cast<int>(row + 8),
           {static_cast<uint8_t>(grown), static_cast<uint8_t>(grown >> 8)}});
    }
    plan.push_back({static_cast<int>(begin), std::move(payload)});
  }
  return plan;
}
}  // namespace yaze::rom
