#include "zelda3/overworld/overworld_sprite_io.h"

#include <algorithm>
#include <map>
#include "absl/strings/str_format.h"
#include "rom/expanded_overworld_layout_descriptor.h"
#include "rom/native_overworld_authoring_metadata.h"
#include "rom/snes.h"
#include "rom/transaction.h"
#include "rom/write_fence.h"
#include "util/macro.h"
#include "zelda3/dungeon/dungeon_rom_addresses.h"
#include "zelda3/dungeon/room.h"
#include "zelda3/overworld/overworld_layout.h"
#include "zelda3/overworld/overworld_version_helper.h"

namespace yaze::zelda3 {
OverworldSpriteLayout GetOverworldSpriteLayout(const Rom& rom) {
  return ResolveOverworldSpriteLayout(
      InspectOverworldLayout(rom, OverworldLayoutOptions::Defaults()));
}

OverworldSpriteLayout ResolveOverworldSpriteLayout(
    const OverworldLayout& layout) {
  if (rom::IsNativeSpecialOverworldLayout(layout.lyra_layout)) {
    OverworldSpriteLayout result{{}, {}, 0x4C881};
    for (int state = 0; state < 3; ++state) {
      for (const auto& e : layout.lyra_layout.entries) {
        if (e.id == 16 + state) {
          result.tables[state] = e.pc_address;
          result.counts[state] = e.count;
          break;
        }
      }
    }
    return result;
  }
  if (layout.supports_area_enum || layout.uses_zs_v3_catalogue()) {
    return {{{0x141438, 0x141578, 0x1416B8}}, {{160, 160, 160}}, 0x4C881};
  }
  return {{{0x4C881, 0x4C901, 0x4CA21}},
          {{64, 144, 144}},
          kOverworldSpriteDataStart};
}

namespace {
int SpriteRegionEnd(const Rom& rom, int data_start) {
  if (rom.size() < kOverworldSpriteDataEnd)
    return kOverworldSpriteDataEnd;
  const auto& data = rom.vector();
  const int pointer = data[kRoomSpritePointerTableOperand] |
                      (data[kRoomSpritePointerTableOperand + 1] << 8);
  const int table_pc = 0x40000 + pointer;
  // A table at data_start leaves no overworld sprite region: return that
  // empty end so every read and write fails closed, instead of falling back
  // to kOverworldSpriteDataEnd and letting sprite writes overwrite the table.
  if (pointer >= 0x8000 && table_pc >= data_start &&
      table_pc < kOverworldSpriteDataEnd) {
    return table_pc;
  }
  return kOverworldSpriteDataEnd;
}
}  // namespace

int GetOverworldSpriteRegionEnd(const Rom& rom) {
  return SpriteRegionEnd(rom, GetOverworldSpriteLayout(rom).data_start);
}

namespace {
struct ListSpan {
  int start = 0;
  int size = 0;  // includes the 0xFF terminator
};

absl::StatusOr<ListSpan> ReadListSpan(const std::vector<uint8_t>& data,
                                      int pointer_address, int data_start,
                                      int region_end, int bank_base = 0x40000) {
  if (pointer_address < 0 ||
      pointer_address > static_cast<int>(data.size()) - 2 ||
      static_cast<int>(data.size()) < kOverworldSpriteDataEnd ||
      data_start < 0 || region_end < data_start ||
      region_end > static_cast<int>(data.size())) {
    return absl::FailedPreconditionError(
        "Overworld sprite region is truncated");
  }
  const int pointer = data[pointer_address] | (data[pointer_address + 1] << 8);
  const int start = bank_base + pointer;
  // Bank-$09 dungeon sprite tail. Save relocates lists here when the reserved
  // overworld region cannot hold the repacked streams. 16-bit pointers can
  // address it; the room pointer table below kSpritesData stays rejected.
  const bool relocated_tail = bank_base == 0x40000 && start >= kSpritesData &&
                              start < kSpritesDataEndExclusive &&
                              start < static_cast<int>(data.size());
  int limit = region_end;
  if (relocated_tail) {
    limit = std::min(kSpritesDataEndExclusive, static_cast<int>(data.size()));
  } else if (pointer < 0x8000 || start < data_start || start >= region_end) {
    return absl::FailedPreconditionError(
        "Overworld sprite pointer outside reserved region");
  }
  for (int pos = start; pos < limit;) {
    if (data[pos] == 0xFF)
      return ListSpan{start, pos - start + 1};
    if (pos + 3 > limit)
      break;
    pos += 3;
  }
  return absl::FailedPreconditionError(
      "Overworld sprite list has no terminator within reserved region");
}
}  // namespace

absl::StatusOr<OverworldSpriteBytes> ReadOverworldSpriteList(
    const Rom& rom, int pointer_address) {
  const auto layout = GetOverworldSpriteLayout(rom);
  const auto& data = rom.vector();
  // The reserved overworld region is the repack target. A list that did not
  // fit is stored in the bank-$09 sprite tail, the same free space
  // RelocateSpriteData appends to, and must still read back.
  auto span = ReadListSpan(data, pointer_address, layout.data_start,
                           GetOverworldSpriteRegionEnd(rom));
  if (!span.ok() && pointer_address >= 0 &&
      pointer_address + 1 < static_cast<int>(data.size())) {
    const int pointer =
        data[pointer_address] | (data[pointer_address + 1] << 8);
    const int start = 0x40000 + pointer;
    const int tail_end =
        std::min(kSpritesDataEndExclusive, static_cast<int>(data.size()));
    if (pointer >= 0x8000 && start >= kSpritesData && start < tail_end) {
      span = ReadListSpan(data, pointer_address, kSpritesData, tail_end);
    }
  }
  if (!span.ok())
    return span.status();
  return OverworldSpriteBytes(data.begin() + span->start,
                              data.begin() + span->start + span->size);
}

absl::StatusOr<OverworldSpriteBytes> ReadOverworldSpriteList(
    const Rom& rom, const rom::LyraLayoutInspection& layout, int state,
    int map) {
  if (!rom::IsNativeSpecialOverworldLayout(layout) || state < 0 || state >= 3 ||
      map < 0 || map >= layout.capacity) {
    return absl::FailedPreconditionError(
        "Native sprite map or phase unavailable");
  }
  const auto record =
      rom::LyraLayoutRecord(layout, rom.data(), rom.size(), 16 + state, map);
  if (!record || record->size() != 2)
    return absl::FailedPreconditionError("Native sprite pointer unavailable");
  const int pointer_pc = static_cast<int>(record->data() - rom.data());
  int begin = 0x4C881;
  int end = SpriteRegionEnd(rom, begin);
  int bank_base = 0x40000;
  if (map >= 0xA0) {
    const auto actor =
        std::find_if(layout.entries.begin(), layout.entries.end(),
                     [](const auto& e) { return e.id == 100; });
    if (actor == layout.entries.end())
      return absl::FailedPreconditionError("Native actor storage unavailable");
    const size_t length = static_cast<size_t>(actor->count) * actor->stride;
    if (actor->pc_address > rom.vector().size() ||
        length > rom.vector().size() - actor->pc_address)
      return absl::FailedPreconditionError("Native actor storage is truncated");
    begin = actor->pc_address;
    end = begin + length;
    bank_base = (layout.tail_actor_bank & 0x7F) * 0x8000 - 0x8000;
  }
  ASSIGN_OR_RETURN(
      auto span, ReadListSpan(rom.vector(), pointer_pc, begin, end, bank_base));
  return OverworldSpriteBytes(rom.vector().begin() + span.start,
                              rom.vector().begin() + span.start + span.size);
}

const char* OverworldSpriteEditStrategyName(OverworldSpriteEditStrategy s) {
  switch (s) {
    case OverworldSpriteEditStrategy::kNoChange:
      return "no-change";
    case OverworldSpriteEditStrategy::kInPlace:
      return "in-place";
    case OverworldSpriteEditStrategy::kGrowInPlace:
      return "grow-in-place";
    case OverworldSpriteEditStrategy::kRelocate:
      return "relocate";
  }
  return "unknown";
}

absl::StatusOr<OverworldSpriteListEditPlan> PlanOverworldSpriteListEdit(
    const Rom& rom, int state, int map,
    const OverworldSpriteBytes& replacement) {
  const auto ow_layout =
      InspectOverworldLayout(rom, OverworldLayoutOptions::Defaults());
  if (ow_layout.lyra_layout.presence != rom::LyraLayoutPresence::kAbsent)
    return absl::FailedPreconditionError(
        "Native sprite edits must use the normal overworld Save transaction");
  RETURN_IF_ERROR(ow_layout.CheckOperation(
      OverworldLayoutDomain::kSprites, OverworldLayoutOperation::kMutateModel,
      map, state));
  const auto layout = ResolveOverworldSpriteLayout(ow_layout);
  if (state < 0 || state >= 3 || map < 0 || map >= layout.counts[state]) {
    return absl::InvalidArgumentError(
        "Sprite map is not supported in this game state");
  }
  if (replacement.empty() || replacement.back() != 0xFF ||
      replacement.size() % 3 != 1) {
    return absl::InvalidArgumentError("Invalid overworld sprite stream");
  }
  for (size_t i = 0; i + 1 < replacement.size(); i += 3) {
    if (replacement[i] == 0xFF)
      return absl::InvalidArgumentError(
          "Sprite Y byte collides with terminator");
  }
  const int region_start = layout.data_start;
  const int region_end = GetOverworldSpriteRegionEnd(rom);
  const auto& data = rom.vector();

  // Inventory every pointer slot; any malformed list fails closed.
  std::vector<uint8_t> referenced(region_end - region_start, 0);
  std::vector<std::pair<std::pair<int, int>, ListSpan>> spans;
  for (int s = 0; s < 3; ++s) {
    for (int m = 0; m < layout.counts[s]; ++m) {
      ASSIGN_OR_RETURN(auto span, ReadListSpan(data, layout.tables[s] + m * 2,
                                               region_start, region_end));
      for (int i = span.start; i < span.start + span.size; ++i) {
        if (i >= region_start && i < region_end)
          referenced[i - region_start] = 1;
      }
      spans.push_back({{s, m}, span});
    }
  }

  OverworldSpriteListEditPlan plan;
  plan.pointer_pc = layout.tables[state] + map * 2;
  plan.region_start = region_start;
  plan.region_end = region_end;
  plan.unreferenced_bytes = static_cast<int>(
      std::count(referenced.begin(), referenced.end(), uint8_t{0}));
  ListSpan target;
  for (const auto& [slot, span] : spans) {
    if (slot == std::make_pair(state, map))
      target = span;
  }
  plan.old_list_pc = target.start;
  plan.old_bytes.assign(data.begin() + target.start,
                        data.begin() + target.start + target.size);
  plan.new_bytes = replacement;
  plan.new_list_pc = target.start;
  for (const auto& [slot, span] : spans) {
    if (slot == std::make_pair(state, map))
      continue;
    if (span.start < target.start + target.size &&
        target.start < span.start + span.size) {
      plan.sharers.push_back(slot);
    }
  }
  if (replacement == plan.old_bytes)
    return plan;

  const int new_size = static_cast<int>(replacement.size());
  auto is_free = [&](int pc) {
    return pc >= region_start && pc < region_end &&
           !referenced[pc - region_start];
  };
  if (plan.sharers.empty()) {
    if (new_size <= target.size) {
      plan.strategy = OverworldSpriteEditStrategy::kInPlace;
    } else {
      bool fits = true;
      for (int pc = target.start + target.size; pc < target.start + new_size;
           ++pc) {
        fits &= is_free(pc);
      }
      if (fits)
        plan.strategy = OverworldSpriteEditStrategy::kGrowInPlace;
    }
  }
  if (plan.strategy == OverworldSpriteEditStrategy::kNoChange) {
    // Copy-on-write into the smallest unreferenced run that fits. The old
    // list's own bytes count as free only when no other slot uses them.
    auto usable = [&](int pc) {
      if (is_free(pc))
        return true;
      return plan.sharers.empty() && pc >= target.start &&
             pc < target.start + target.size;
    };
    int best = -1;
    int best_len = 0;
    for (int pc = region_start; pc < region_end;) {
      if (!usable(pc)) {
        ++pc;
        continue;
      }
      int end = pc;
      while (end < region_end && usable(end))
        ++end;
      const int len = end - pc;
      if (len >= new_size && (best < 0 || len < best_len)) {
        best = pc;
        best_len = len;
      }
      pc = end;
    }
    if (best < 0) {
      return absl::ResourceExhaustedError(absl::StrFormat(
          "Overworld sprite list for state %d map $%02X cannot grow in place "
          "and no unreferenced run of %d bytes exists in PC $%06X-$%06X "
          "(%d unreferenced bytes total); no bytes written",
          state, map, new_size, region_start, region_end,
          plan.unreferenced_bytes));
    }
    plan.strategy = OverworldSpriteEditStrategy::kRelocate;
    plan.new_list_pc = best;
  }

  if (plan.strategy == OverworldSpriteEditStrategy::kRelocate) {
    plan.writes.push_back({plan.new_list_pc, replacement});
    const uint16_t pointer = static_cast<uint16_t>(plan.new_list_pc - 0x40000);
    plan.writes.push_back({plan.pointer_pc,
                           {static_cast<uint8_t>(pointer & 0xFF),
                            static_cast<uint8_t>(pointer >> 8)}});
  } else {
    plan.writes.push_back({target.start, replacement});
  }

  // Simulate on a copy: the target must read back as the replacement and
  // every other slot must read back unchanged.
  std::vector<uint8_t> sim = data;
  for (const auto& write : plan.writes)
    std::copy(write.bytes.begin(), write.bytes.end(),
              sim.begin() + write.address);
  for (const auto& [slot, span] : spans) {
    ASSIGN_OR_RETURN(
        auto after,
        ReadListSpan(sim, layout.tables[slot.first] + slot.second * 2,
                     region_start, region_end));
    const OverworldSpriteBytes got(sim.begin() + after.start,
                                   sim.begin() + after.start + after.size);
    const OverworldSpriteBytes want =
        slot == std::make_pair(state, map)
            ? replacement
            : OverworldSpriteBytes(data.begin() + span.start,
                                   data.begin() + span.start + span.size);
    if (got != want) {
      return absl::InternalError(absl::StrFormat(
          "Sprite edit plan would change state %d map $%02X; no bytes written",
          slot.first, slot.second));
    }
  }
  return plan;
}

namespace {
int MeasureOverworldListBytes(const std::vector<uint8_t>& data, int start,
                              int hard_end) {
  if (start < 0 || start >= hard_end ||
      start >= static_cast<int>(data.size())) {
    return 0;
  }
  for (int pos = start; pos < hard_end;) {
    if (data[pos] == 0xFF)
      return pos - start + 1;
    if (pos + 3 > hard_end)
      return 0;
    pos += 3;
  }
  return 0;
}

// Lists already stored at or after the dungeon sprite data start. A repack may
// overwrite them; bytes outside these spans must be unused tail slack.
std::vector<std::pair<int, int>> OverworldTailListSpans(
    const Rom& rom, const OverworldSpriteLayout& layout) {
  std::vector<std::pair<int, int>> spans;
  const auto& data = rom.vector();
  const int hard_end =
      std::min(static_cast<int>(data.size()), kSpritesDataEndExclusive);
  for (int state = 0; state < 3; ++state) {
    for (int map = 0; map < layout.counts[state]; ++map) {
      const int slot = layout.tables[state] + map * 2;
      if (slot < 0 || slot + 1 >= static_cast<int>(data.size()))
        continue;
      const int pointer = data[slot] | (data[slot + 1] << 8);
      if (pointer < 0x8000)
        continue;
      const int start = 0x40000 + pointer;
      if (start < kSpritesData || start >= hard_end)
        continue;
      const int size = MeasureOverworldListBytes(data, start, hard_end);
      if (size > 0)
        spans.emplace_back(start, start + size);
    }
  }
  return spans;
}
}  // namespace

absl::StatusOr<OverworldSpriteSavePlan> PlanOverworldSpriteSave(
    const Rom& rom, const OverworldSpriteEdits& edits,
    const rom::NativeOverworldAuthoringMetadata* placement_witness) {
  const auto ow_layout =
      InspectOverworldLayout(rom, OverworldLayoutOptions::Defaults());
  if (rom::IsNativeSpecialOverworldLayout(ow_layout.lyra_layout)) {
    std::vector<rom::NativeOverworldSpriteEdit> native;
    for (uint16_t phase = 0; phase < 3; ++phase)
      for (uint16_t map = 0; map < edits[phase].size(); ++map)
        if (edits[phase][map])
          native.push_back({phase, map, *edits[phase][map]});
    return rom::PlanNativeOverworldSpriteSave(rom.vector(), native,
                                              placement_witness);
  }
  RETURN_IF_ERROR(ow_layout.CheckOperation(OverworldLayoutDomain::kSprites,
                                           OverworldLayoutOperation::kSerialize,
                                           -1, 0));
  const auto layout = ResolveOverworldSpriteLayout(ow_layout);
  const int region_end = GetOverworldSpriteRegionEnd(rom);
  std::vector<OverworldSpriteBytes> lists;
  bool changed = false;
  for (int state = 0; state < 3; ++state) {
    for (int map = 0; map < static_cast<int>(edits[state].size()); ++map) {
      if (map >= layout.counts[state]) {
        if (edits[state][map])
          return absl::InvalidArgumentError(
              "Sprite map is not supported in this game state");
        continue;
      }
      ASSIGN_OR_RETURN(auto bytes, ReadOverworldSpriteList(
                                       rom, layout.tables[state] + map * 2));
      if (edits[state][map]) {
        const auto& replacement = *edits[state][map];
        if (replacement.empty() || replacement.back() != 0xFF ||
            replacement.size() % 3 != 1) {
          return absl::InvalidArgumentError("Invalid overworld sprite stream");
        }
        for (size_t i = 0; i + 1 < replacement.size(); i += 3) {
          if (replacement[i] == 0xFF)
            return absl::InvalidArgumentError(
                "Sprite Y byte collides with terminator");
        }
        changed |= replacement != bytes;
        bytes = replacement;
      }
      lists.push_back(std::move(bytes));
    }
  }
  if (!changed)
    return OverworldSpriteSavePlan{};
  const int region_capacity = region_end - layout.data_start;
  if (region_capacity < 0) {
    return absl::FailedPreconditionError(
        "Overworld sprite region is truncated");
  }
  const auto tail_lists = OverworldTailListSpans(rom, layout);
  std::map<OverworldSpriteBytes, uint16_t> shared;
  std::vector<uint8_t> payload;
  std::vector<uint8_t> tail_bytes;
  int tail_pc = -1;
  auto place =
      [&](const OverworldSpriteBytes& bytes) -> absl::StatusOr<uint16_t> {
    if (const auto it = shared.find(bytes); it != shared.end())
      return it->second;
    if (static_cast<int>(payload.size() + bytes.size()) <= region_capacity) {
      const auto pointer = static_cast<uint16_t>(
          layout.data_start + static_cast<int>(payload.size()) - 0x40000);
      payload.insert(payload.end(), bytes.begin(), bytes.end());
      return shared.emplace(bytes, pointer).first->second;
    }
    if (tail_pc < 0) {
      tail_pc = FindMaxUsedSpriteAddress(const_cast<Rom*>(&rom));
      if (tail_pc < kSpritesData || tail_pc >= kSpritesDataEndExclusive) {
        return absl::ResourceExhaustedError(
            "Overworld sprite data exceeds reserved region and bank $09 has "
            "no free sprite tail; no bytes written");
      }
    }
    const int pc = tail_pc + static_cast<int>(tail_bytes.size());
    const int end = pc + static_cast<int>(bytes.size());
    if (end > kSpritesDataEndExclusive ||
        end > static_cast<int>(rom.vector().size())) {
      return absl::ResourceExhaustedError(
          "Overworld sprite data exceeds reserved region and bank $09 sprite "
          "tail; no bytes written");
    }
    for (int i = pc; i < end; ++i) {
      const uint8_t byte = rom.vector()[static_cast<size_t>(i)];
      const bool slack = byte == 0x00 || byte == 0xFF;
      const bool owned = std::any_of(
          tail_lists.begin(), tail_lists.end(),
          [i](const auto& span) { return i >= span.first && i < span.second; });
      if (!slack && !owned) {
        return absl::ResourceExhaustedError(
            "Overworld sprite data exceeds reserved region and bank $09 "
            "sprite tail is not free; no bytes written");
      }
    }
    const auto pointer = static_cast<uint16_t>(pc - 0x40000);
    if (pointer < 0x8000) {
      return absl::FailedPreconditionError(
          "Overworld sprite tail crossed bank $09; no bytes written");
    }
    tail_bytes.insert(tail_bytes.end(), bytes.begin(), bytes.end());
    return shared.emplace(bytes, pointer).first->second;
  };

  OverworldSpriteSavePlan plan;
  size_t list_index = 0;
  for (int state = 0; state < 3; ++state) {
    std::vector<uint8_t> pointers;
    for (int map = 0; map < layout.counts[state]; ++map) {
      ASSIGN_OR_RETURN(const uint16_t pointer, place(lists[list_index++]));
      pointers.push_back(static_cast<uint8_t>(pointer & 0xFF));
      pointers.push_back(static_cast<uint8_t>(pointer >> 8));
    }
    plan.push_back({layout.tables[state], std::move(pointers)});
  }
  if (!payload.empty())
    plan.push_back({layout.data_start, std::move(payload)});
  if (!tail_bytes.empty())
    plan.push_back({tail_pc, std::move(tail_bytes)});
  return plan;
}

absl::Status ApplyOverworldSpriteSave(Rom& rom,
                                      const OverworldSpriteSavePlan& plan) {
  if (plan.empty())
    return absl::OkStatus();
  const auto ow_layout =
      InspectOverworldLayout(rom, OverworldLayoutOptions::Defaults());
  RETURN_IF_ERROR(ow_layout.CheckOperation(OverworldLayoutDomain::kSprites,
                                           OverworldLayoutOperation::kSerialize,
                                           -1, 0));
  const auto layout = ResolveOverworldSpriteLayout(ow_layout);
  rom::WriteFence fence;
  RETURN_IF_ERROR(fence.Allow(layout.data_start,
                              GetOverworldSpriteRegionEnd(rom),
                              "overworld sprite data"));
  for (int state = 0; state < 3; ++state) {
    RETURN_IF_ERROR(fence.Allow(layout.tables[state],
                                layout.tables[state] + layout.counts[state] * 2,
                                "overworld sprite pointers"));
  }
  const int sprite_region_end = GetOverworldSpriteRegionEnd(rom);
  for (const auto& write : plan) {
    const int begin = write.address;
    const int end = begin + static_cast<int>(write.bytes.size());
    if (end <= begin)
      continue;
    const bool in_region =
        begin >= layout.data_start && end <= sprite_region_end;
    bool in_pointers = false;
    for (int state = 0; state < 3; ++state) {
      const int table = layout.tables[state];
      const int table_end = table + layout.counts[state] * 2;
      in_pointers = in_pointers || (begin >= table && end <= table_end);
    }
    if (in_region || in_pointers)
      continue;
    if (begin >= kSpritesData && end <= kSpritesDataEndExclusive) {
      RETURN_IF_ERROR(fence.Allow(static_cast<uint32_t>(begin),
                                  static_cast<uint32_t>(end),
                                  "overworld sprite free tail"));
    }
  }
  ScopedRomTransaction transaction(rom);
  rom::ScopedWriteFence scope(&rom, &fence);
  for (const auto& write : plan) {
    RETURN_IF_ERROR(rom.WriteVector(write.address, write.bytes));
  }
  transaction.Commit();
  return absl::OkStatus();
}
}  // namespace yaze::zelda3
