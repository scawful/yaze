#include "cli/handlers/game/dungeon_edit_commands_internal.h"

namespace yaze {
namespace cli {
namespace handlers {

using namespace dungeon_edit_internal;

namespace {

struct PotItemManifestContext {
  core::HackManifest manifest;
  zelda3::DungeonStreamLayout layout;
};

absl::StatusOr<PotItemManifestContext> LoadPotItemManifestContext(
    const resources::ArgumentParser& parser) {
  std::string manifest_path;
  ASSIGN_OR_RETURN(manifest_path, GetRequiredString(parser, "manifest"));

  PotItemManifestContext context;
  RETURN_IF_ERROR(context.manifest.LoadFromFile(manifest_path));
  const core::DungeonStreamLayout* manifest_layout =
      context.manifest.GetDungeonStreamLayout(
          core::DungeonStreamType::kPotItems);
  if (manifest_layout == nullptr) {
    return absl::FailedPreconditionError(
        "Manifest does not define dungeon_stream_regions.pot_items");
  }
  ASSIGN_OR_RETURN(context.layout,
                   core::ToDungeonStreamAllocatorLayout(
                       core::DungeonStreamType::kPotItems, *manifest_layout));
  return context;
}

struct PotItemEntryView {
  int index = -1;
  zelda3::PotItem item;
  uint32_t entry_pc = 0;
  uint32_t item_pc = 0;
};

struct PotItemStreamView {
  uint32_t pointer_slot_pc = 0;
  uint32_t stream_pc = 0;
  uint32_t stream_end_pc = 0;
  std::vector<PotItemEntryView> entries;
};

absl::StatusOr<PotItemStreamView> ResolveRuntimePotItemStream(Rom* rom,
                                                              int room_id) {
  if (rom == nullptr || !rom->is_loaded()) {
    return absl::InvalidArgumentError("ROM not loaded");
  }

  const int room_count = zelda3::ResolveContiguousRoomCount(rom->vector());
  if (room_id < 0 || room_id >= room_count) {
    return absl::FailedPreconditionError("Room has no pot-item pointer slot");
  }
  const uint64_t pointer_table_end =
      static_cast<uint64_t>(zelda3::kRoomItemsPointers) +
      static_cast<uint64_t>(room_count) * 2u;
  if (pointer_table_end > rom->size()) {
    return absl::OutOfRangeError(
        "Complete pot-item pointer table is outside ROM");
  }
  const uint32_t pointer_slot_pc =
      zelda3::kRoomItemsPointers + static_cast<uint32_t>(room_id) * 2u;
  uint16_t pointer_word = 0;
  ASSIGN_OR_RETURN(pointer_word,
                   rom->ReadWord(static_cast<int>(pointer_slot_pc)));
  // RevealPotItem supplies the data bank from its operand at PC 0xE6C8.
  const uint8_t data_bank = zelda3::ResolveRoomItemsDataBank(rom->vector());
  const uint32_t pointer_snes =
      (static_cast<uint32_t>(data_bank) << 16) | pointer_word;
  if (!zelda3::IsRoomItemsDataBankReadable(data_bank) ||
      !IsLoRomDataPointer(pointer_snes)) {
    return absl::FailedPreconditionError(absl::StrFormat(
        "Selected pot-item pointer 0x%04X is not a valid LoROM pointer in "
        "pot-item data bank 0x%02X (RevealPotItem operand at PC 0x%06X)",
        pointer_word, data_bank, zelda3::kRoomItemsBankOperand));
  }
  const uint32_t stream_pc = SnesToPc(pointer_snes);
  const uint64_t bank_end =
      (static_cast<uint64_t>(stream_pc) / 0x8000u + 1u) * 0x8000u;
  const uint32_t parse_end =
      static_cast<uint32_t>(std::min<uint64_t>(rom->size(), bank_end));
  if (stream_pc >= parse_end) {
    return absl::OutOfRangeError("Selected pot-item stream is outside ROM");
  }

  PotItemStreamView view;
  view.pointer_slot_pc = pointer_slot_pc;
  view.stream_pc = stream_pc;

  uint32_t cursor = stream_pc;
  while (true) {
    if (static_cast<uint64_t>(cursor) + 2u > parse_end) {
      return absl::DataLossError("Pot-item stream has no 0xFFFF terminator");
    }
    uint16_t position = 0;
    ASSIGN_OR_RETURN(position, rom->ReadWord(static_cast<int>(cursor)));
    if (position == 0xFFFFu) {
      view.stream_end_pc = cursor + 2u;
      break;
    }
    if (static_cast<uint64_t>(cursor) + 3u > parse_end) {
      return absl::DataLossError("Pot-item stream has a truncated record");
    }
    uint8_t item = 0;
    ASSIGN_OR_RETURN(item, rom->ReadByte(static_cast<int>(cursor + 2u)));
    view.entries.push_back({.index = static_cast<int>(view.entries.size()),
                            .item = {.position = position, .item = item},
                            .entry_pc = cursor,
                            .item_pc = cursor + 2u});
    cursor += 3u;
  }

  zelda3::Room room(room_id, rom);
  room.LoadPotItems();
  if (!room.ArePotItemsLoaded() ||
      room.GetPotItems().size() != view.entries.size()) {
    return absl::DataLossError(
        "Pot-item room model count does not match the raw stream");
  }
  for (size_t index = 0; index < view.entries.size(); ++index) {
    const zelda3::PotItem& model = room.GetPotItems()[index];
    if (model.position != view.entries[index].item.position ||
        model.item != view.entries[index].item.item) {
      return absl::DataLossError(
          "Pot-item room model does not match the raw stream");
    }
  }
  return view;
}

// Only slots 0-15 get a liftable attribute (0x70-0x7F); later ones reach 0x80+.
constexpr int kLiftableAttributeSlots = 16;

const char* ManipulableKind(uint16_t type) {
  switch (type & 0xF0F0) {
    case 0x0000:
      return "pushable_block";
    case 0x1010:
      return "pot";
    case 0x2020:
      return "big_gray_rock";
    case 0x3030:
      return "bombable_floor";
    case 0x4040:
      return "hammer_peg";
    default:
      return "other";
  }
}

const char* PotWordPlane(uint16_t word) {
  return (word & 0x2000) != 0 ? "lower" : "upper";
}

// The bank-01 draw routines the replay models (usdasm), keyed by object ID.
struct ModeledLiftableRoutine {
  int object_id;
  uint32_t routine;
};
constexpr ModeledLiftableRoutine kModeledLiftableRoutines[] = {
    {0x095, 0x01B381},  // RoomDraw_DownwardsPots2x2_1to16
    {0x096, 0x01B47F},  // RoomDraw_DownwardsHammerPegs2x2_1to16
    {0x0BC, 0x01B376},  // RoomDraw_RightwardsPots2x2_1to16
    {0x0BD, 0x01B474},  // RoomDraw_RightwardsHammerPegs2x2_1to16
    {0xF96, 0x01B493},  // RoomDraw_HammerPegSingle
    {0xFAB, 0x01B306},  // RoomDraw_WeirdGloveRequiredPot
    {0xFAC, 0x01B310},  // RoomDraw_BigGrayRock
    {0xFAF, 0x01B395},  // RoomDraw_SinglePot
    {0xFB0, 0x01B30B},  // RoomDraw_WeirdUglyPot
    {0xFC7, 0x01B3E1},  // RoomDraw_BombableFloor
};
// A row this close (tiles right/down) to an expanded-code object's origin is
// reported against that object instead of as orphaned.
constexpr int kUnmodeledObjectReach = 4;

// Pairs the pot-item rows with the room's replayed $0500/$0540 list the way
// Underworld_LiftAndReplaceLiftable (#_01D9EC) and RevealPotItem (#_01E6B2)
// do: a pot reveals the row equal to its own $0540, a big gray rock the row
// equal to its first segment's.
struct LiftablePairing {
  std::vector<zelda3::ManipulableSlot> slots;
  std::vector<zelda3::RoomObject> objects;
  std::vector<int> anchor;     // per slot: slot whose word it reveals, or -1
  std::vector<int> slot_drop;  // per anchor slot: first exact row, or -1
  // Per slot: the loaded ROM's routine for a dispatched object (blocks have
  // none) and whether it differs from the modeled vanilla routine.
  std::vector<std::optional<uint32_t>> slot_routine;
  std::vector<bool> slot_hooked;
  // Stream objects whose routine jumps to expanded code: they may record
  // liftables the vanilla replay cannot see.
  std::vector<zelda3::ObjectDrawCode> unmodeled_code;
  std::vector<size_t> unmodeled_objects;
  std::vector<std::string> item_status;
  std::vector<int> item_slot;       // per row: slot it was classified against
  std::vector<int> item_unmodeled;  // per row: unmodeled object index, or -1
};

LiftablePairing PairLiftables(Rom* rom, int room_id,
                              const std::vector<PotItemEntryView>& entries) {
  const zelda3::Room room = zelda3::LoadRoomFromRom(rom, room_id);
  LiftablePairing pairing;
  const zelda3::RoomCollisionInput input =
      zelda3::MakeRoomCollisionInput(room, zelda3::RoomTilemaps{});
  pairing.objects = input.objects;
  pairing.slots = zelda3::ResolveVanillaManipulables(*rom, input);

  std::map<int, zelda3::ObjectDrawCode> draw_code;
  for (const zelda3::ObjectDrawCode& code : zelda3::ReadObjectDrawCode(*rom)) {
    draw_code[code.object_id] = code;
  }
  for (const zelda3::ManipulableSlot& slot : pairing.slots) {
    const zelda3::RoomObject& object = pairing.objects[slot.object_index];
    std::optional<uint32_t> routine;
    bool hooked = false;
    if (zelda3::UsesRoomObjectStream(object)) {
      const auto code = draw_code.find(object.id_);
      routine = code == draw_code.end() ? 0 : code->second.routine_start;
      hooked = true;
      for (const auto& modeled : kModeledLiftableRoutines) {
        if (modeled.object_id == object.id_) {
          hooked = modeled.routine != *routine;
        }
      }
    }
    pairing.slot_routine.push_back(routine);
    pairing.slot_hooked.push_back(hooked);
  }
  for (size_t i = 0; i < pairing.objects.size(); ++i) {
    const zelda3::RoomObject& object = pairing.objects[i];
    const auto code = draw_code.find(object.id_);
    if (zelda3::UsesRoomObjectStream(object) && code != draw_code.end() &&
        code->second.jumps_to_expanded_code) {
      pairing.unmodeled_objects.push_back(i);
      pairing.unmodeled_code.push_back(code->second);
    }
  }

  const auto& slots = pairing.slots;
  pairing.anchor.assign(slots.size(), -1);
  pairing.slot_drop.assign(slots.size(), -1);
  for (size_t i = 0; i < slots.size(); ++i) {
    const uint16_t kind = slots[i].type & 0xF0F0;
    if (kind == 0x1010) {
      pairing.anchor[i] = static_cast<int>(i);
    } else if (kind == 0x2020) {
      const int base = static_cast<int>(i) - (slots[i].type & 0x000F);
      if (base >= 0 && (slots[base].type & 0xF0F0) == 0x2020) {
        pairing.anchor[i] = base;
      }
    }
  }
  const auto is_anchor = [&](size_t i) {
    return pairing.anchor[i] == static_cast<int>(i);
  };
  const auto anchor_reachable = [&](size_t a) {
    for (size_t i = 0; i < slots.size(); ++i) {
      if (pairing.anchor[i] == static_cast<int>(a) &&
          slots[i].slot < kLiftableAttributeSlots) {
        return true;
      }
    }
    return false;
  };
  const auto tile = [](uint16_t word) {
    return std::pair<int, int>((word >> 1) & 63, (word >> 7) & 63);
  };

  for (const PotItemEntryView& entry : entries) {
    const uint16_t word = entry.item.position & 0x7FFF;
    const auto drop_tile = tile(word);
    const int x = drop_tile.first;
    const int y = drop_tile.second;
    std::string status = "orphaned";
    int match = -1;
    const auto find = [&](auto&& predicate) {
      for (size_t i = 0; i < slots.size(); ++i) {
        if (predicate(i)) {
          return static_cast<int>(i);
        }
      }
      return -1;
    };
    const auto same_plane = [&](size_t i) {
      return ((slots[i].position ^ word) & 0x2000) == 0;
    };
    const auto same_tile = [&](size_t i) {
      return ((slots[i].position ^ word) & zelda3::kPotItemCoordinateMask) == 0;
    };
    if ((match = find([&](size_t i) {
           return is_anchor(i) && slots[i].position == word;
         })) >= 0) {
      status = anchor_reachable(match) ? "paired" : "unreachable_slot";
      if (pairing.slot_drop[match] < 0) {
        pairing.slot_drop[match] = entry.index;
      }
    } else if ((match = find([&](size_t i) {
                  return is_anchor(i) && same_tile(i) && same_plane(i);
                })) >= 0) {
      status = "extra_bits";
    } else if ((match = find([&](size_t i) {
                  return is_anchor(i) && same_tile(i);
                })) >= 0) {
      status = "plane_mismatch";
    } else if ((match = find([&](size_t i) {
                  if (!is_anchor(i) || !same_plane(i)) {
                    return false;
                  }
                  const int size = (slots[i].type & 0xF0F0) == 0x2020 ? 4 : 2;
                  const auto [ax, ay] = tile(slots[i].position);
                  return x >= ax && x < ax + size && y >= ay && y < ay + size;
                })) >= 0) {
      status = "off_anchor";
    } else if ((match = find([&](size_t i) {
                  return pairing.anchor[i] < 0 && same_tile(i) && same_plane(i);
                })) >= 0) {
      status = "non_revealing_target";
    }
    int unmodeled = -1;
    if (status == "orphaned") {
      for (const size_t index : pairing.unmodeled_objects) {
        const zelda3::RoomObject& object = pairing.objects[index];
        if (x >= object.x() && x < object.x() + kUnmodeledObjectReach &&
            y >= object.y() && y < object.y() + kUnmodeledObjectReach) {
          status = "unmodeled_target";
          unmodeled = static_cast<int>(index);
          break;
        }
      }
    }
    pairing.item_status.push_back(status);
    pairing.item_slot.push_back(match);
    pairing.item_unmodeled.push_back(unmodeled);
  }
  return pairing;
}

// The runtime pot table covers rooms 0x000..0x13F on OOSR ROMs. A manifest
// made from the dev ROM declares the legacy 296 entries. Rows past the
// manifest hold the shared $FFFE bank-end sentinel or a live list the
// manifest does not cover. Live lists are returned as reserved [begin, end)
// ranges: an in-place edit must not touch them, and an allocating edit
// (allow_uncovered_live_lists = false) is refused, because the manifest's
// allocation space could cover them.
struct UncoveredPotList {
  int room_id = 0;
  uint32_t begin = 0;
  uint32_t end = 0;
};

absl::StatusOr<std::vector<UncoveredPotList>> CheckPotItemManifestCoversTable(
    const Rom& rom, const zelda3::DungeonStreamLayout& layout, int room_id,
    bool allow_uncovered_live_lists) {
  const int runtime = zelda3::ResolveContiguousRoomCount(rom.vector());
  const uint32_t declared = layout.pointer_count;
  const bool legacy = declared == static_cast<uint32_t>(zelda3::kNumberOfRooms);
  if (declared != static_cast<uint32_t>(runtime) && !legacy) {
    return absl::FailedPreconditionError(absl::StrFormat(
        "Dungeon pot-item manifest pointer_count must equal %s rooms (got %u)",
        runtime == zelda3::kNumberOfRooms
            ? absl::StrFormat("%d", runtime)
            : absl::StrFormat("%d or %d", zelda3::kNumberOfRooms, runtime),
        declared));
  }
  if (room_id < 0 || static_cast<uint32_t>(room_id) >= declared) {
    return absl::FailedPreconditionError(absl::StrFormat(
        "Room 0x%03X is outside the manifest's %u-room pot-item table", room_id,
        declared));
  }
  std::vector<UncoveredPotList> uncovered;
  for (int id = static_cast<int>(declared); id < runtime; ++id) {
    ASSIGN_OR_RETURN(const uint16_t word,
                     rom.ReadWord(zelda3::kRoomItemsPointers + 2 * id));
    if (word == 0xFFFE) {
      continue;
    }
    if (!allow_uncovered_live_lists) {
      return absl::FailedPreconditionError(absl::StrFormat(
          "Pot-item table room 0x%03X has a live list (pointer 0x%04X) the "
          "manifest does not cover; an allocating edit could overwrite it",
          id, word));
    }
    if (word < 0x8000) {
      return absl::FailedPreconditionError(absl::StrFormat(
          "Pot-item table room 0x%03X has an invalid pointer 0x%04X", id,
          word));
    }
    const uint32_t begin =
        SnesToPc((static_cast<uint32_t>(layout.pointer_bank) << 16) | word);
    const uint32_t bank_end = (begin / 0x8000 + 1) * 0x8000;
    uint32_t pc = begin;
    while (true) {
      if (pc + 2 > bank_end || pc + 2 > rom.size()) {
        return absl::FailedPreconditionError(absl::StrFormat(
            "Pot-item list for uncovered room 0x%03X at PC 0x%06X has no "
            "terminator",
            id, begin));
      }
      ASSIGN_OR_RETURN(const uint16_t position, rom.ReadWord(pc));
      if (position == 0xFFFF) {
        break;
      }
      pc += 3;
    }
    uncovered.push_back({id, begin, pc + 2});
  }
  return uncovered;
}

struct PotItemTarget {
  PotItemEntryView entry;
  uint32_t pointer_slot_pc = 0;
  uint32_t stream_pc = 0;
  uint32_t stream_end_pc = 0;
};

absl::StatusOr<PotItemTarget> ResolvePotItemTarget(
    Rom* rom, int room_id, int index,
    const PotItemManifestContext& manifest_context) {
  std::vector<UncoveredPotList> uncovered;
  ASSIGN_OR_RETURN(uncovered, CheckPotItemManifestCoversTable(
                                  *rom, manifest_context.layout, room_id,
                                  /*allow_uncovered_live_lists=*/true));

  zelda3::DungeonStreamInventory inventory;
  ASSIGN_OR_RETURN(inventory, zelda3::InventoryDungeonStreams(
                                  *rom, manifest_context.layout));
  if (static_cast<size_t>(room_id) >= inventory.streams.size()) {
    return absl::FailedPreconditionError(
        "Selected room is absent from the pot-item stream inventory");
  }
  if (!inventory.issues.empty()) {
    const auto& issue = inventory.issues.front();
    return absl::FailedPreconditionError(absl::StrFormat(
        "Pot-item stream inventory is invalid at room 0x%03X: %s",
        issue.room_id, issue.message));
  }

  const auto& stream = inventory.streams[room_id];
  if (!stream.valid) {
    return absl::FailedPreconditionError("Selected pot-item stream is invalid");
  }
  for (const auto& alias : inventory.aliases) {
    if (ContainsRoomId(alias.room_ids, room_id)) {
      return absl::FailedPreconditionError(absl::StrFormat(
          "Selected pot-item stream at PC 0x%06X is shared by %d rooms",
          alias.data_pc, static_cast<int>(alias.room_ids.size())));
    }
  }
  for (const auto& overlap : inventory.overlaps) {
    if (ContainsRoomId(overlap.first_room_ids, room_id) ||
        ContainsRoomId(overlap.second_room_ids, room_id)) {
      return absl::FailedPreconditionError(absl::StrFormat(
          "Selected pot-item stream overlaps PC range [0x%06X, 0x%06X)",
          overlap.intersection.begin, overlap.intersection.end));
    }
  }
  for (const auto& list : uncovered) {
    if (list.begin < stream.logical_end_pc && stream.data_pc < list.end) {
      return absl::FailedPreconditionError(absl::StrFormat(
          "Selected pot-item stream [0x%06X, 0x%06X) overlaps the live list "
          "of room 0x%03X [0x%06X, 0x%06X), which the manifest does not "
          "cover",
          stream.data_pc, stream.logical_end_pc, list.room_id, list.begin,
          list.end));
    }
  }
  for (const auto& other_stream : inventory.streams) {
    if (other_stream.room_id == static_cast<uint32_t>(room_id)) {
      continue;
    }
    if (other_stream.data_pc >= stream.data_pc &&
        other_stream.data_pc < stream.logical_end_pc) {
      return absl::FailedPreconditionError(absl::StrFormat(
          "Room 0x%03X pot-item pointer PC 0x%06X starts inside selected "
          "pot-item stream [0x%06X, 0x%06X)",
          other_stream.room_id, other_stream.data_pc, stream.data_pc,
          stream.logical_end_pc));
    }
  }

  PotItemStreamView runtime;
  ASSIGN_OR_RETURN(runtime, ResolveRuntimePotItemStream(rom, room_id));
  if (runtime.pointer_slot_pc != stream.pointer_slot_pc ||
      runtime.stream_pc != stream.data_pc ||
      runtime.stream_end_pc != stream.logical_end_pc ||
      runtime.entries.size() * 3u + 2u != stream.encoded_stream.size()) {
    return absl::DataLossError(
        "Runtime pot-item stream does not match the manifest inventory");
  }
  if (index < 0 || index >= static_cast<int>(runtime.entries.size())) {
    return absl::OutOfRangeError(
        absl::StrFormat("Pot-item index %d out of range (room has %d entries)",
                        index, static_cast<int>(runtime.entries.size())));
  }

  const PotItemEntryView& entry = runtime.entries[index];
  const auto conflicts = manifest_context.manifest.AnalyzePcWriteRanges(
      {{entry.item_pc, entry.item_pc + 1u}});
  if (!conflicts.empty()) {
    return absl::PermissionDeniedError(absl::StrFormat(
        "Pot-item byte at PC 0x%06X conflicts with Hack Manifest (%s)",
        entry.item_pc,
        core::AddressOwnershipToString(conflicts.front().ownership)));
  }

  return PotItemTarget{
      .entry = entry,
      .pointer_slot_pc = runtime.pointer_slot_pc,
      .stream_pc = runtime.stream_pc,
      .stream_end_pc = runtime.stream_end_pc,
  };
}

std::string HashEncodedStream(const std::vector<uint8_t>& bytes) {
  return core::ComputeSourceArtifactSha256(std::string_view(
      reinterpret_cast<const char*>(bytes.data()), bytes.size()));
}

std::vector<std::pair<uint32_t, uint32_t>> RangesFromDungeonStreamPlan(
    const zelda3::DungeonStreamWritePlan& plan) {
  std::vector<std::pair<uint32_t, uint32_t>> ranges;
  const auto add = [&](const zelda3::DungeonStreamWrite& write) {
    ranges.emplace_back(write.address, write.address + static_cast<uint32_t>(
                                                           write.bytes.size()));
  };
  for (const auto& write : plan.payload_writes)
    add(write);
  for (const auto& write : plan.pointer_writes)
    add(write);
  for (const auto& write : plan.auxiliary_pointer_writes)
    add(write);
  return ranges;
}

struct AppendPotItemContext {
  PotItemManifestContext manifest_context;
  zelda3::DungeonStreamInventory inventory;
  PotItemStreamView runtime;
  const zelda3::DungeonStreamRecord* record = nullptr;
  bool aliased = false;
  size_t alias_room_count = 1;
};

// Unlike ResolvePotItemTarget, append may own an exact alias of an empty
// terminator so copy-on-write can give the room a unique stream.
absl::StatusOr<AppendPotItemContext> PrepareAppendPotItemContext(
    Rom* rom, int room_id, const resources::ArgumentParser& parser) {
  AppendPotItemContext context;
  ASSIGN_OR_RETURN(context.manifest_context,
                   LoadPotItemManifestContext(parser));
  RETURN_IF_ERROR(CheckPotItemManifestCoversTable(
                      *rom, context.manifest_context.layout, room_id,
                      /*allow_uncovered_live_lists=*/false)
                      .status());
  ASSIGN_OR_RETURN(
      context.inventory,
      zelda3::InventoryDungeonStreams(*rom, context.manifest_context.layout));
  if (!context.inventory.issues.empty()) {
    const auto& issue = context.inventory.issues.front();
    return absl::FailedPreconditionError(absl::StrFormat(
        "Pot-item stream inventory is invalid at room 0x%03X: %s",
        issue.room_id, issue.message));
  }
  if (static_cast<size_t>(room_id) >= context.inventory.streams.size()) {
    return absl::FailedPreconditionError(
        "Selected room is absent from the pot-item stream inventory");
  }
  context.record = &context.inventory.streams[room_id];
  if (!context.record->valid) {
    return absl::FailedPreconditionError("Selected pot-item stream is invalid");
  }
  for (const auto& alias : context.inventory.aliases) {
    if (ContainsRoomId(alias.room_ids, room_id)) {
      context.aliased = true;
      context.alias_room_count = alias.room_ids.size();
      break;
    }
  }
  for (const auto& overlap : context.inventory.overlaps) {
    if (ContainsRoomId(overlap.first_room_ids, room_id) ||
        ContainsRoomId(overlap.second_room_ids, room_id)) {
      return absl::FailedPreconditionError(absl::StrFormat(
          "Selected pot-item stream overlaps PC range [0x%06X, 0x%06X)",
          overlap.intersection.begin, overlap.intersection.end));
    }
  }
  for (const auto& other_stream : context.inventory.streams) {
    if (other_stream.room_id == static_cast<uint32_t>(room_id)) {
      continue;
    }
    // Exact aliases share data_pc; those rooms are owned via COW, not refused.
    if (other_stream.data_pc == context.record->data_pc) {
      continue;
    }
    if (other_stream.data_pc > context.record->data_pc &&
        other_stream.data_pc < context.record->logical_end_pc) {
      return absl::FailedPreconditionError(absl::StrFormat(
          "Room 0x%03X pot-item pointer PC 0x%06X starts inside selected "
          "pot-item stream [0x%06X, 0x%06X)",
          other_stream.room_id, other_stream.data_pc, context.record->data_pc,
          context.record->logical_end_pc));
    }
  }
  ASSIGN_OR_RETURN(context.runtime, ResolveRuntimePotItemStream(rom, room_id));
  if (context.runtime.pointer_slot_pc != context.record->pointer_slot_pc ||
      context.runtime.stream_pc != context.record->data_pc ||
      context.runtime.stream_end_pc != context.record->logical_end_pc ||
      context.runtime.entries.size() * 3u + 2u !=
          context.record->encoded_stream.size()) {
    return absl::DataLossError(
        "Runtime pot-item stream does not match the manifest inventory");
  }
  return context;
}

}  // namespace

absl::Status DungeonListPotItemsCommandHandler::Execute(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  int room_id = 0;
  ASSIGN_OR_RETURN(room_id, GetRequiredHex(parser, "room"));
  RETURN_IF_ERROR(ValidateRoomId(room_id, rom));

  return WriteDungeonPotItems(*rom, room_id, parser.HasFlag("pair-liftables"),
                              "Dungeon Pot Items", formatter);
}

absl::Status WriteDungeonPotItems(Rom& rom, int room_id, bool pair_liftables,
                                  const std::string& section,
                                  resources::OutputFormatter& formatter) {
  RETURN_IF_ERROR(ValidateRoomId(room_id, &rom));
  // OOSR2_LoadPotPtr returns an empty list for split rooms. Bytes after
  // the primary table belong to other data, even if they look like pointers.
  const bool implicit_empty =
      room_id >= zelda3::ResolveContiguousRoomCount(rom.vector());
  PotItemStreamView stream;
  if (!implicit_empty) {
    ASSIGN_OR_RETURN(stream, ResolveRuntimePotItemStream(&rom, room_id));
  }
  std::optional<LiftablePairing> pairing;
  if (pair_liftables) {
    pairing = PairLiftables(&rom, room_id, stream.entries);
  }

  formatter.BeginObject(section);
  formatter.AddHexField("room_id", room_id, 3);
  if (implicit_empty) {
    formatter.AddField("implicit_empty", true);
  } else {
    formatter.AddHexField("pointer_slot_pc", stream.pointer_slot_pc, 6);
    formatter.AddHexField("stream_pc", stream.stream_pc, 6);
    formatter.AddHexField("stream_end_pc", stream.stream_end_pc, 6);
  }
  formatter.AddField("item_count", static_cast<int>(stream.entries.size()));
  formatter.BeginArray("items");
  for (const PotItemEntryView& entry : stream.entries) {
    formatter.BeginObject();
    formatter.AddField("index", entry.index);
    formatter.AddHexField("position", entry.item.position, 4);
    formatter.AddField("tile_x", entry.item.GetTileX());
    formatter.AddField("tile_y", entry.item.GetTileY());
    formatter.AddHexField("item_id", entry.item.item, 2);
    formatter.AddHexField("item_pc", entry.item_pc, 6);
    formatter.AddHexField("item_snes", PcToSnes(entry.item_pc), 6);
    if (pairing) {
      formatter.AddField("plane", PotWordPlane(entry.item.position));
      formatter.AddField("pixel_x", entry.item.GetPixelX());
      formatter.AddField("pixel_y", entry.item.GetPixelY());
      formatter.AddField("pair_status", pairing->item_status[entry.index]);
      const int slot = pairing->item_slot[entry.index];
      if (slot >= 0) {
        formatter.AddField("liftable_slot", slot);
        if (pairing->slot_hooked[slot]) {
          formatter.AddField("liftable_routine_hooked", true);
        }
      }
      if (pairing->item_unmodeled[entry.index] >= 0) {
        formatter.AddField("unmodeled_object_index",
                           pairing->item_unmodeled[entry.index]);
      }
    }
    formatter.EndObject();
  }
  formatter.EndArray();
  if (pairing) {
    int paired = 0;
    int without_drop = 0;
    int hooked = 0;
    for (const std::string& status : pairing->item_status) {
      paired += status == "paired";
    }
    formatter.BeginObject("liftables");
    formatter.AddField("model",
                       "vanilla Underworld_LoadRoom replay ($0500 type, $0540 "
                       "position), new-file load state");
    formatter.AddField(
        "units",
        "tile_x/tile_y: 8-pixel tiles of the 64x64 room tilemap; "
        "object_x/object_y: object grid (8-pixel tiles); position: $0540 "
        "tilemap byte index, bit 13 = lower plane (COLMAPB)");
    formatter.AddField("object_index_domain", "decoded_room_objects");
    formatter.BeginArray("slots");
    for (size_t i = 0; i < pairing->slots.size(); ++i) {
      const zelda3::ManipulableSlot& slot = pairing->slots[i];
      const zelda3::RoomObject& object = pairing->objects[slot.object_index];
      formatter.BeginObject();
      formatter.AddField("slot", slot.slot);
      formatter.AddHexField("attribute", 0x70 + slot.slot, 2);
      formatter.AddField("reachable", slot.slot < kLiftableAttributeSlots);
      formatter.AddField("kind", ManipulableKind(slot.type));
      formatter.AddHexField("type", slot.type, 4);
      formatter.AddHexField("position", slot.position, 4);
      formatter.AddField("plane", PotWordPlane(slot.position));
      formatter.AddField("tile_x", (slot.position >> 1) & 63);
      formatter.AddField("tile_y", (slot.position >> 7) & 63);
      formatter.AddField("object_index", static_cast<int>(slot.object_index));
      if (zelda3::UsesRoomObjectStream(object)) {
        formatter.AddField("object_source", "room_object_stream");
      } else {
        formatter.AddField("object_source", "pushable_block_table");
        formatter.AddField("global_block_index", object.block_load_order());
      }
      formatter.AddHexField("object_id", static_cast<uint16_t>(object.id_), 3);
      formatter.AddField("object_x", static_cast<int>(object.x()));
      formatter.AddField("object_y", static_cast<int>(object.y()));
      formatter.AddField("object_list", object.GetLayerValue());
      if (pairing->slot_routine[i]) {
        formatter.AddField("draw_routine",
                           pairing->slot_hooked[i] ? "hooked" : "vanilla");
        formatter.AddHexField("routine", *pairing->slot_routine[i], 6);
        hooked += pairing->slot_hooked[i];
      } else {
        formatter.AddField("draw_routine", "pushable_block_table");
      }
      const int anchor = pairing->anchor[i];
      if (anchor >= 0 && anchor != static_cast<int>(i)) {
        formatter.AddField("anchor_slot", anchor);
      } else if (anchor == static_cast<int>(i)) {
        const int drop = pairing->slot_drop[i];
        formatter.AddField("drop", drop >= 0 ? "paired" : "no_drop_row");
        if (drop >= 0) {
          formatter.AddField("drop_index", drop);
        } else {
          ++without_drop;
        }
      }
      formatter.EndObject();
    }
    formatter.EndArray();
    formatter.AddField("paired_drops", paired);
    formatter.AddField("unpaired_drops",
                       static_cast<int>(stream.entries.size()) - paired);
    formatter.AddField("liftables_without_drop", without_drop);
    formatter.AddField("hooked_slots", hooked);
    formatter.BeginArray("unmodeled_objects");
    for (size_t u = 0; u < pairing->unmodeled_objects.size(); ++u) {
      const size_t index = pairing->unmodeled_objects[u];
      const zelda3::RoomObject& object = pairing->objects[index];
      const zelda3::ObjectDrawCode& code = pairing->unmodeled_code[u];
      formatter.BeginObject();
      formatter.AddField("object_index", static_cast<int>(index));
      formatter.AddHexField("object_id", static_cast<uint16_t>(object.id_), 3);
      formatter.AddField("object_x", static_cast<int>(object.x()));
      formatter.AddField("object_y", static_cast<int>(object.y()));
      formatter.AddField("object_list", object.GetLayerValue());
      formatter.AddHexField("routine", code.routine_start, 6);
      formatter.AddHexField("jump_target", code.jump_target, 6);
      formatter.EndObject();
    }
    formatter.EndArray();
    formatter.EndObject();
  }
  formatter.AddField("status", "success");
  formatter.EndObject();
  return absl::OkStatus();
}

// ---------------------------------------------------------------------------
// dungeon-set-pot-item
// ---------------------------------------------------------------------------

absl::Status DungeonSetPotItemCommandHandler::Execute(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  int room_id = 0;
  int index = 0;
  int expected_position = 0;
  int expected_item = 0;
  int new_item = 0;
  ASSIGN_OR_RETURN(room_id, GetRequiredHex(parser, "room"));
  RETURN_IF_ERROR(ValidateRoomId(room_id, rom));
  if (room_id >= zelda3::ResolveContiguousRoomCount(rom->vector())) {
    return absl::FailedPreconditionError("Room has no pot-item pointer slot");
  }
  ASSIGN_OR_RETURN(index, GetRequiredInt(parser, "index"));
  ASSIGN_OR_RETURN(expected_position,
                   GetRequiredHex(parser, "expect-position"));
  ASSIGN_OR_RETURN(expected_item, GetRequiredHex(parser, "expect-item"));
  ASSIGN_OR_RETURN(new_item, GetRequiredHex(parser, "item"));
  if (expected_position < 0 || expected_position > 0xFFFF) {
    return absl::InvalidArgumentError(
        "--expect-position must be in range 0x0000-0xFFFF");
  }
  if (expected_item < 0 || expected_item > 0xFF) {
    return absl::InvalidArgumentError(
        "--expect-item must be in range 0x00-0xFF");
  }
  if (new_item < 0 || new_item > 0xFF) {
    return absl::InvalidArgumentError("--item must be in range 0x00-0xFF");
  }

  PotItemManifestContext manifest_context;
  ASSIGN_OR_RETURN(manifest_context, LoadPotItemManifestContext(parser));
  PotItemTarget target;
  ASSIGN_OR_RETURN(target,
                   ResolvePotItemTarget(rom, room_id, index, manifest_context));
  if (target.entry.item.position != expected_position ||
      target.entry.item.item != expected_item) {
    return absl::FailedPreconditionError(absl::StrFormat(
        "Pot-item compare-and-swap failed at index %d: expected "
        "position/item 0x%04X/0x%02X, found 0x%04X/0x%02X",
        index, expected_position, expected_item, target.entry.item.position,
        target.entry.item.item));
  }
  int new_position = expected_position;
  if (parser.GetString("new-position").has_value() ||
      parser.HasFlag("new-position")) {
    ASSIGN_OR_RETURN(new_position, GetRequiredHex(parser, "new-position"));
    if (new_position < 0 || new_position >= 0xFFFF) {
      return absl::InvalidArgumentError(
          "--new-position must be in range 0x0000-0xFFFE");
    }
    const auto encoded = zelda3::EncodePotItemPosition(
        zelda3::PotItemPixelX(static_cast<uint16_t>(new_position)),
        zelda3::PotItemPixelY(static_cast<uint16_t>(new_position)),
        target.entry.item.position);
    if (!encoded.has_value() || *encoded != new_position) {
      return absl::InvalidArgumentError(
          "--new-position must preserve the pot item's layer/control bits");
    }
  }
  const bool move_position = new_position != expected_position;
  if (new_item == expected_item && !move_position) {
    return absl::InvalidArgumentError(
        "Pot-item edit must change its position or item");
  }
  if (move_position) {
    ASSIGN_OR_RETURN(const auto stream,
                     ResolveRuntimePotItemStream(rom, room_id));
    for (const auto& entry : stream.entries) {
      // RevealPotItem ignores bit15, but layer/control bits remain meaningful.
      if (entry.index != index &&
          (entry.item.position & 0x7FFF) == (new_position & 0x7FFF)) {
        return absl::FailedPreconditionError(
            "Pot-item destination is occupied by another item row");
      }
    }
  }
  RETURN_IF_ERROR(RefuseInvalidDungeonLayout(*rom));
  const bool native = IsNativeDungeonLayout(*rom);
  const uint32_t write_begin =
      native || move_position ? target.entry.entry_pc : target.entry.item_pc;
  const uint32_t write_end = target.entry.item_pc + 1u;
  const auto conflicts = manifest_context.manifest.AnalyzePcWriteRanges(
      {{write_begin, write_end}});
  if (!conflicts.empty()) {
    return absl::PermissionDeniedError(
        "Pot-item row conflicts with Hack Manifest");
  }

  const bool do_write = parser.HasFlag("write");
  if (do_write && rom->filename().empty()) {
    return absl::FailedPreconditionError("Write mode requires a ROM filename");
  }

  formatter.BeginObject("Set Pot Item");
  formatter.AddHexField("room_id", room_id, 3);
  formatter.AddField("index", index);
  formatter.AddHexField("position", target.entry.item.position, 4);
  formatter.AddField("tile_x", target.entry.item.GetTileX());
  formatter.AddField("tile_y", target.entry.item.GetTileY());
  formatter.AddHexField("new_position", new_position, 4);
  formatter.AddHexField("entry_pc", target.entry.entry_pc, 6);
  formatter.AddHexField("old_item", expected_item, 2);
  formatter.AddHexField("new_item", new_item, 2);
  formatter.AddHexField("pointer_slot_pc", target.pointer_slot_pc, 6);
  formatter.AddHexField("stream_pc", target.stream_pc, 6);
  formatter.AddHexField("stream_end_pc", target.stream_end_pc, 6);
  formatter.AddHexField("item_pc", target.entry.item_pc, 6);
  formatter.AddHexField("item_snes", PcToSnes(target.entry.item_pc), 6);
  formatter.AddField("manifest", *parser.GetString("manifest"));
  formatter.AddField("manifest_write_policy", "block");
  formatter.AddField("stream_alias_status", "unique");
  formatter.AddField("mode", do_write ? "write" : "dry-run");
  formatter.AddField("preflight_status", "success");

  const auto finish_error = [&formatter](const absl::Status& status,
                                         const char* field) -> absl::Status {
    formatter.AddField("status", "error");
    formatter.AddField(field, std::string(status.message()));
    formatter.EndObject();
    return status;
  };
  const auto verify_readback =
      [&target, new_item,
       new_position](const PotItemTarget& readback) -> absl::Status {
    if (readback.entry.index != target.entry.index ||
        readback.entry.entry_pc != target.entry.entry_pc ||
        readback.entry.item_pc != target.entry.item_pc ||
        readback.entry.item.position != new_position ||
        readback.entry.item.item != new_item ||
        readback.stream_pc != target.stream_pc ||
        readback.stream_end_pc != target.stream_end_pc) {
      return absl::DataLossError(
          "Pot-item readback does not match the requested change");
    }
    return absl::OkStatus();
  };

  const std::vector<uint8_t> before = rom->vector();
  auto candidate = before;
  candidate[target.entry.entry_pc] = static_cast<uint8_t>(new_position);
  candidate[target.entry.entry_pc + 1u] =
      static_cast<uint8_t>(new_position >> 8);
  candidate[target.entry.item_pc] = static_cast<uint8_t>(new_item);
  if (native) {
    formatter.AddField("layout", "native");
    const auto status = CommitNativeDungeonCandidate(
        rom, before, std::move(candidate), {{write_begin, write_end}},
        &manifest_context.manifest, do_write, formatter,
        [&](const std::vector<uint8_t>& image) -> absl::Status {
          ASSIGN_OR_RETURN(auto reopened, LoadScratchRom(image));
          ASSIGN_OR_RETURN(const auto readback,
                           ResolvePotItemTarget(reopened.get(), room_id, index,
                                                manifest_context));
          return verify_readback(readback);
        });
    formatter.AddField("status", status.ok() ? "success" : "error");
    formatter.EndObject();
    return status;
  }

  if (!do_write) {
    formatter.AddField("write_status", "not_requested");
    formatter.AddField("save_status", "not_requested");
    formatter.AddField("readback_status", "not_requested");
    formatter.AddField("status", "success");
    formatter.EndObject();
    return absl::OkStatus();
  }

  rom::WriteFence write_fence;
  const absl::Status allow_status =
      write_fence.Allow(write_begin, write_end, "dungeon pot item");
  if (!allow_status.ok()) {
    return finish_error(allow_status, "write_error");
  }

  ScopedRomTransaction transaction(*rom);
  {
    rom::ScopedWriteFence write_scope(rom, &write_fence);
    if (move_position) {
      const auto position_status =
          rom->WriteWord(static_cast<int>(target.entry.entry_pc),
                         static_cast<uint16_t>(new_position));
      if (!position_status.ok()) {
        return finish_error(position_status, "write_error");
      }
    }
    const absl::Status write_status = rom->WriteByte(
        static_cast<int>(target.entry.item_pc), static_cast<uint8_t>(new_item));
    if (!write_status.ok()) {
      return finish_error(write_status, "write_error");
    }
  }

  if (rom->size() != before.size()) {
    return finish_error(
        absl::DataLossError("Pot-item edit unexpectedly resized the ROM"),
        "write_error");
  }
  if (rom->vector() != candidate) {
    return finish_error(
        absl::DataLossError(
            "Pot-item edit differs from the exact row candidate"),
        "write_error");
  }

  auto memory_readback =
      ResolvePotItemTarget(rom, room_id, index, manifest_context);
  if (!memory_readback.ok()) {
    return finish_error(memory_readback.status(), "readback_error");
  }
  const absl::Status memory_verify = verify_readback(*memory_readback);
  if (!memory_verify.ok()) {
    return finish_error(memory_verify, "readback_error");
  }
  formatter.AddField("readback_status", "pre_save_verified");
  formatter.AddField("write_status", "success");

  const absl::Status save_status = SaveRomWithBackup(rom, formatter);
  if (!save_status.ok()) {
    formatter.AddField("status", "error");
    formatter.EndObject();
    return save_status;
  }

  transaction.Commit();
  if (move_position) {
    Rom disk;
    const auto reopen_status = disk.LoadFromFile(rom->filename());
    if (!reopen_status.ok()) {
      return finish_error(reopen_status, "readback_error");
    }
    if (disk.vector() != rom->vector()) {
      return finish_error(absl::DataLossError("Saved pot-item ROM differs"),
                          "readback_error");
    }
    const auto disk_target =
        ResolvePotItemTarget(&disk, room_id, index, manifest_context);
    if (!disk_target.ok()) {
      return finish_error(disk_target.status(), "readback_error");
    }
    const auto disk_verify = verify_readback(*disk_target);
    if (!disk_verify.ok()) {
      return finish_error(disk_verify, "readback_error");
    }
    formatter.AddField("verified_reload", true);
  }
  formatter.AddField("status", "success");
  formatter.EndObject();
  return absl::OkStatus();
}

// ---------------------------------------------------------------------------
// dungeon-append-pot-item
// ---------------------------------------------------------------------------

absl::Status DungeonAppendPotItemCommandHandler::Execute(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  if (rom == nullptr || !rom->is_loaded()) {
    return absl::FailedPreconditionError("ROM not loaded");
  }
  int room_id = 0;
  int tile_x = 0;
  int tile_y = 0;
  int item = 0;
  int expect_count = 0;
  ASSIGN_OR_RETURN(room_id, GetRequiredHex(parser, "room"));
  RETURN_IF_ERROR(ValidateRoomId(room_id, rom));
  if (room_id >= zelda3::ResolveContiguousRoomCount(rom->vector())) {
    return absl::FailedPreconditionError("Room has no pot-item pointer slot");
  }
  ASSIGN_OR_RETURN(tile_x, GetRequiredInt(parser, "x"));
  ASSIGN_OR_RETURN(tile_y, GetRequiredInt(parser, "y"));
  ASSIGN_OR_RETURN(item, GetRequiredHex(parser, "item"));
  ASSIGN_OR_RETURN(expect_count, GetRequiredInt(parser, "expect-count"));
  std::string expect_stream_sha256;
  ASSIGN_OR_RETURN(expect_stream_sha256,
                   GetRequiredString(parser, "expect-stream-sha256"));
  if (tile_x < 0 || tile_x > 63 || tile_y < 0 || tile_y > 63) {
    return absl::InvalidArgumentError(
        "Pot-item tile coordinates must be in range 0-63");
  }
  if (item < 0 || item > 0xFF) {
    return absl::InvalidArgumentError("--item must be in range 0x00-0xFF");
  }
  if (expect_count < 0) {
    return absl::InvalidArgumentError("--expect-count must be non-negative");
  }
  const auto encoded_position =
      zelda3::EncodePotItemPosition(tile_x * 8, tile_y * 8);
  if (!encoded_position.has_value()) {
    return absl::InvalidArgumentError(
        "Unable to encode pot-item position from tile coordinates");
  }

  AppendPotItemContext context;
  ASSIGN_OR_RETURN(context, PrepareAppendPotItemContext(rom, room_id, parser));
  if (static_cast<int>(context.runtime.entries.size()) != expect_count) {
    return absl::FailedPreconditionError(absl::StrFormat(
        "Pot-item count compare-and-swap failed: expected %d, found %d",
        expect_count, static_cast<int>(context.runtime.entries.size())));
  }
  const std::string actual_stream_sha256 =
      HashEncodedStream(context.record->encoded_stream);
  if (actual_stream_sha256 != expect_stream_sha256) {
    return absl::FailedPreconditionError(absl::StrFormat(
        "Pot-item stream sha256 compare-and-swap failed: expected %s, found %s",
        expect_stream_sha256, actual_stream_sha256));
  }
  for (const auto& entry : context.runtime.entries) {
    if ((entry.item.position & 0x7FFF) == (*encoded_position & 0x7FFF)) {
      return absl::FailedPreconditionError(
          "Pot-item destination is occupied by another item row");
    }
  }

  std::vector<uint8_t> encoded = context.record->encoded_stream;
  if (encoded.size() < 2 || encoded[encoded.size() - 2] != 0xFF ||
      encoded[encoded.size() - 1] != 0xFF) {
    return absl::DataLossError(
        "Selected pot-item stream is missing its 0xFFFF terminator");
  }
  encoded.pop_back();
  encoded.pop_back();
  encoded.push_back(static_cast<uint8_t>(*encoded_position));
  encoded.push_back(static_cast<uint8_t>(*encoded_position >> 8));
  encoded.push_back(static_cast<uint8_t>(item));
  encoded.push_back(0xFF);
  encoded.push_back(0xFF);

  ASSIGN_OR_RETURN(
      const auto plan,
      zelda3::PlanDungeonStreamWrites(
          context.inventory, {{static_cast<uint32_t>(room_id), encoded}}));
  if (plan.payload_writes.size() != 1 || plan.pointer_writes.size() != 1) {
    return absl::DataLossError(
        "Pot-item append plan did not produce one payload and one pointer "
        "write");
  }
  if (context.aliased &&
      plan.payload_writes[0].address == context.record->data_pc) {
    return absl::FailedPreconditionError(
        "Refusing in-place append onto a shared pot-item stream");
  }
  const auto ranges = RangesFromDungeonStreamPlan(plan);
  const auto conflicts =
      context.manifest_context.manifest.AnalyzePcWriteRanges(ranges);
  if (!conflicts.empty()) {
    return absl::PermissionDeniedError(
        "Pot-item append conflicts with Hack Manifest");
  }

  RETURN_IF_ERROR(RefuseInvalidDungeonLayout(*rom));
  const bool do_write = parser.HasFlag("write");
  if (do_write && rom->filename().empty()) {
    return absl::FailedPreconditionError("Write mode requires a ROM filename");
  }

  const std::vector<uint8_t> baseline = rom->vector();
  auto candidate = baseline;
  RETURN_IF_ERROR(zelda3::StageDungeonStreamWritePlan(*rom, plan, candidate));

  // Shared empty terminator must stay byte-identical for every alias peer.
  if (context.aliased) {
    for (uint32_t pc = context.record->data_pc;
         pc < context.record->logical_end_pc; ++pc) {
      if (candidate[pc] != baseline[pc]) {
        return absl::FailedPreconditionError(
            "Pot-item append mutated the shared empty stream target");
      }
    }
  }

  const uint32_t planned_pc = plan.payload_writes[0].address;
  const auto verify_readback =
      [&](const std::vector<uint8_t>& image) -> absl::Status {
    ASSIGN_OR_RETURN(auto scratch, LoadScratchRom(image));
    ASSIGN_OR_RETURN(const auto runtime,
                     ResolveRuntimePotItemStream(scratch.get(), room_id));
    if (runtime.stream_pc != planned_pc ||
        runtime.entries.size() != static_cast<size_t>(expect_count) + 1u) {
      return absl::DataLossError(
          "Pot-item append readback count/pointer mismatch");
    }
    const auto& added = runtime.entries.back();
    if (added.item.position != *encoded_position || added.item.item != item) {
      return absl::DataLossError(
          "Pot-item append readback does not match the requested row");
    }
    if (context.aliased) {
      for (const auto& alias : context.inventory.aliases) {
        if (!ContainsRoomId(alias.room_ids, room_id)) {
          continue;
        }
        for (const uint32_t peer : alias.room_ids) {
          if (peer == static_cast<uint32_t>(room_id)) {
            continue;
          }
          ASSIGN_OR_RETURN(const auto peer_runtime,
                           ResolveRuntimePotItemStream(scratch.get(),
                                                       static_cast<int>(peer)));
          if (peer_runtime.stream_pc != context.record->data_pc ||
              !peer_runtime.entries.empty()) {
            return absl::DataLossError(
                "Pot-item append disturbed an aliased peer room");
          }
        }
      }
    }
    return absl::OkStatus();
  };

  formatter.BeginObject("Append Pot Item");
  formatter.AddHexField("room_id", room_id, 3);
  formatter.AddField("x", tile_x);
  formatter.AddField("y", tile_y);
  formatter.AddHexField("position", *encoded_position, 4);
  formatter.AddHexField("item", item, 2);
  formatter.AddField("expect_count", expect_count);
  formatter.AddField("entries_after", expect_count + 1);
  formatter.AddField("source_stream_sha256", actual_stream_sha256);
  formatter.AddHexField("source_stream_pc", context.record->data_pc, 6);
  formatter.AddHexField("planned_stream_pc", planned_pc, 6);
  formatter.AddHexField("pointer_slot_pc", context.runtime.pointer_slot_pc, 6);
  formatter.AddField("stream_alias_status",
                     context.aliased ? "exact_alias" : "unique");
  formatter.AddField("alias_room_count",
                     static_cast<int>(context.alias_room_count));
  formatter.AddField("storage_strategy", "copy_on_write");
  formatter.AddField("planned_stream_bytes", static_cast<int>(encoded.size()));
  formatter.AddField("manifest", *parser.GetString("manifest"));
  formatter.AddField("manifest_write_policy", "block");
  formatter.AddField("mode", do_write ? "write" : "dry-run");
  formatter.AddField("allocator_capability", "copy_on_write");

  if (IsNativeDungeonLayout(*rom)) {
    const auto status =
        CommitNativeDungeonCandidate(rom, baseline, std::move(candidate),
                                     ranges, &context.manifest_context.manifest,
                                     do_write, formatter, verify_readback);
    formatter.AddField("layout", "native");
    formatter.AddField("status", status.ok() ? "success" : "error");
    formatter.EndObject();
    return status;
  }

  formatter.AddField("layout", "legacy");
  const absl::Status preview = verify_readback(candidate);
  if (!preview.ok()) {
    formatter.AddField("preflight_status", "failed");
    formatter.AddField("preflight_error", std::string(preview.message()));
    formatter.AddField("status", "error");
    formatter.EndObject();
    return preview;
  }
  formatter.AddField("preflight_status", "passed");
  formatter.BeginArray("write_ranges");
  for (const auto& [begin, end] : ranges) {
    formatter.BeginObject();
    formatter.AddHexField("begin", begin, 6);
    formatter.AddHexField("end", end, 6);
    formatter.EndObject();
  }
  formatter.EndArray();
  if (!do_write) {
    formatter.AddField("write_status", "not_requested");
    formatter.AddField("save_status", "not_requested");
    formatter.AddField("status", "success");
    formatter.EndObject();
    return absl::OkStatus();
  }

  const absl::Status write_status =
      MutateAndSaveRomWithBackup(rom, formatter, [&]() {
        RETURN_IF_ERROR(zelda3::ApplyDungeonStreamWritePlan(rom, plan));
        return verify_readback(rom->vector());
      });
  if (!write_status.ok()) {
    formatter.AddField("status", "error");
    formatter.EndObject();
    return write_status;
  }
  Rom disk;
  RETURN_IF_ERROR(disk.LoadFromFile(rom->filename()));
  RETURN_IF_ERROR(verify_readback(disk.vector()));
  formatter.AddField("verified_reload", true);
  formatter.AddField("status", "success");
  formatter.EndObject();
  return absl::OkStatus();
}

// ---------------------------------------------------------------------------
// dungeon-set-collision-tile
// ---------------------------------------------------------------------------

}  // namespace handlers
}  // namespace cli
}  // namespace yaze
