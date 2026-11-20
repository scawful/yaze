#include "zelda3/overworld/fly_locations.h"

#include "rom/rom.h"
#include "rom/snes.h"
#include "zelda3/overworld/overworld_exit.h"
#include "zelda3/resource_labels.h"

namespace yaze::zelda3 {
namespace {

static_assert(OWExitMapIdWhirlpool ==
              static_cast<int>(kFlyTransportScreenIdPc));
static_assert(OWExitYPlayerWhirlpool == static_cast<int>(kFlyTransportLinkYPc));
static_assert(OWExitXPlayerWhirlpool == static_cast<int>(kFlyTransportLinkXPc));
static_assert(kFlyTransportLinkYPc - kFlyTransportScreenIdPc ==
              4 * kLoadTransportTableBytes);
static_assert(kFlyTransportLinkXPc - kFlyTransportLinkYPc ==
              kLoadTransportTableBytes);

std::string MapLabel(int map_id) {
  return GetResourceLabels().GetLabel(ResourceType::kOverworldMap, map_id);
}

absl::StatusOr<FlyLocation> ReadVanillaPin(const Rom& rom, int pin) {
  const int offset = pin * 2;
  auto screen =
      rom.ReadWord(static_cast<int>(kFlyTransportScreenIdPc) + offset);
  auto link_y = rom.ReadWord(static_cast<int>(kFlyTransportLinkYPc) + offset);
  auto link_x = rom.ReadWord(static_cast<int>(kFlyTransportLinkXPc) + offset);
  if (!screen.ok()) {
    return screen.status();
  }
  if (!link_y.ok()) {
    return link_y.status();
  }
  if (!link_x.ok()) {
    return link_x.status();
  }
  FlyLocation location;
  location.pin_index = pin;
  location.map_id = *screen;
  location.world = FlyWorldForMap(location.map_id);
  location.x = *link_x;
  location.y = *link_y;
  location.label = MapLabel(location.map_id);
  location.source = FlyLocationSource::kVanilla;
  return location;
}

uint16_t ReadLeWord(const std::vector<uint8_t>& bytes, int offset) {
  return static_cast<uint16_t>(bytes[offset] |
                               (static_cast<uint16_t>(bytes[offset + 1]) << 8));
}

// The areas symbol has to land in this world's map range before its cache
// records are trusted. The list is variable length: masks sit immediately
// after it in the known tables, so the byte count is masks - areas when that
// gap is a short table. It is never "eight screen ids".
bool AreasCoverWorld(const Rom& rom, uint32_t areas_pc,
                     std::optional<uint32_t> masks_pc, int map_min,
                     int map_max) {
  uint32_t length = 1;
  if (masks_pc.has_value()) {
    const uint32_t masks = SnesToPc(*masks_pc);
    if (masks > areas_pc && masks - areas_pc <= 256) {
      length = masks - areas_pc;
    }
  }
  auto bytes = rom.ReadByteVector(areas_pc, length);
  if (!bytes.ok() || bytes->empty()) {
    return false;
  }
  for (uint8_t map_id : *bytes) {
    if (map_id >= map_min && map_id < map_max) {
      return true;
    }
  }
  return false;
}

void AppendExpandedWorld(const Rom& rom, const ExpandedFlyTable& table,
                         const FlySymbolLookup& symbols,
                         std::vector<FlyLocation>* locations, bool* loaded) {
  if (table.areas_symbol == nullptr || table.areas_symbol[0] == '\0' ||
      table.caches_symbol == nullptr || table.caches_symbol[0] == '\0') {
    return;
  }
  const std::optional<uint32_t> areas = symbols(table.areas_symbol);
  const std::optional<uint32_t> caches = symbols(table.caches_symbol);
  if (!areas.has_value() || !caches.has_value()) {
    return;
  }
  std::optional<uint32_t> masks;
  if (table.masks_symbol != nullptr && table.masks_symbol[0] != '\0') {
    masks = symbols(table.masks_symbol);
  }
  const uint32_t areas_pc = SnesToPc(*areas);
  if (!AreasCoverWorld(rom, areas_pc, masks, table.map_id_min,
                       table.map_id_max)) {
    return;
  }
  auto records = rom.ReadByteVector(
      SnesToPc(*caches),
      static_cast<uint32_t>(kExpandedFlyPinCount * kCachedExitRecordBytes));
  if (!records.ok() ||
      records->size() <
          static_cast<size_t>(kExpandedFlyPinCount * kCachedExitRecordBytes)) {
    return;
  }
  for (int pin = 0; pin < kExpandedFlyPinCount; ++pin) {
    const int base = pin * kCachedExitRecordBytes;
    const int map_id = ReadLeWord(*records, base + kCachedExitScreenOffset);
    if (map_id < table.map_id_min || map_id >= table.map_id_max) {
      continue;
    }
    FlyLocation location;
    location.world = FlyWorldForMap(map_id);
    location.pin_index = pin;
    location.map_id = map_id;
    location.y = ReadLeWord(*records, base + kCachedExitLinkYOffset);
    location.x = ReadLeWord(*records, base + kCachedExitLinkXOffset);
    location.label = MapLabel(map_id);
    location.source = FlyLocationSource::kExpanded;
    locations->push_back(std::move(location));
    *loaded = true;
  }
}

}  // namespace

absl::StatusOr<FlyLocationLoadResult> LoadFlyLocations(
    const Rom& rom, absl::Span<const ExpandedFlyTable> expanded_tables,
    const FlySymbolLookup& symbols) {
  FlyLocationLoadResult result;
  result.locations.reserve(kVanillaFlyDestinationCount +
                           expanded_tables.size() * kExpandedFlyPinCount);
  for (int pin = 0; pin < kVanillaFlyDestinationCount; ++pin) {
    auto location = ReadVanillaPin(rom, pin);
    if (!location.ok()) {
      return location.status();
    }
    if (location->world < 0) {
      continue;
    }
    result.locations.push_back(*std::move(location));
  }

  bool expanded_loaded = false;
  if (symbols) {
    for (const ExpandedFlyTable& table : expanded_tables) {
      AppendExpandedWorld(rom, table, symbols, &result.locations,
                          &expanded_loaded);
    }
  }
  result.expanded_unavailable = !expanded_tables.empty() && !expanded_loaded;
  return result;
}

}  // namespace yaze::zelda3
