#include "zelda3/sprite/sprite_frame_ownership.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>

#include "absl/strings/str_format.h"
#include "util/macro.h"
#include "util/rom_hash.h"
#include "zelda3/dungeon/dungeon_room_layout.h"
#include "zelda3/dungeon/room.h"
#include "zelda3/sprite/sprite_oam_tables.h"
#include "zelda3/sprite/sprite_sheet_slots.h"

namespace yaze::zelda3 {
namespace {
using Json = nlohmann::json;
using absl::StrFormat;

absl::StatusOr<int> Field(const Json& row, const char* key, int max) {
  const auto it = row.find(key);
  if (it == row.end() || !it->is_number_integer() || *it < 0 || *it > max)
    return absl::InvalidArgumentError(
        StrFormat("Expected %s in 0..%d", key, max));
  return it->get<int>();
}

absl::Status ParseFrame(const Json& doc, const FrameOwnershipRequest& request,
                        std::vector<FramePiece>& pieces,
                        std::map<int, Json>& writers) {
  ASSIGN_OR_RETURN(const int room, Field(doc, "room", 65535));
  ASSIGN_OR_RETURN(const int id, Field(doc, "id", 255));
  RETURN_IF_ERROR(Field(doc, "frame", 2147483647).status());
  if (request.room != room || request.id != id)
    return absl::InvalidArgumentError(
        "Frame room or actor does not match request");
  if (!doc.contains("oam") || !doc["oam"].is_array() || doc["oam"].size() > 128)
    return absl::InvalidArgumentError("Expected up to 128 OAM entries");
  std::set<int> indices;
  for (const auto& row : doc["oam"]) {
    ASSIGN_OR_RETURN(const int index, Field(row, "index", 127));
    if (!indices.insert(index).second)
      return absl::InvalidArgumentError("Duplicate OAM index");
    ASSIGN_OR_RETURN(const int x, Field(row, "x_low", 255));
    ASSIGN_OR_RETURN(const int y, Field(row, "y", 255));
    ASSIGN_OR_RETURN(const int tile, Field(row, "tile", 255));
    ASSIGN_OR_RETURN(const int attr, Field(row, "attr", 255));
    ASSIGN_OR_RETURN(const int ext, Field(row, "ext", 3));
    pieces.push_back({tile | ((attr & 1) << 8), (ext & 2) != 0,
                      x - ((ext & 1) ? 256 : 0), y, (attr >> 1) & 7,
                      (attr >> 4) & 3, index});
  }
  if (!doc.contains("writers"))
    return absl::OkStatus();
  if (!doc["writers"].is_array() || doc["writers"].size() > 512)
    return absl::InvalidArgumentError(
        "Expected final writers keyed by OBJ tile");
  for (const auto& row : doc["writers"]) {
    ASSIGN_OR_RETURN(const int tile, Field(row, "tile", 511));
    if (!row.contains("source") || !row["source"].is_string() ||
        row["source"].get_ref<const std::string&>().empty())
      return absl::InvalidArgumentError("Writer needs trace source");
    Json writer = {{"source", row["source"]}};
    for (const auto* key : {"sheet", "actor"}) {
      if (row.contains(key)) {
        ASSIGN_OR_RETURN(writer[key], Field(row, key, 255));
      }
    }
    if (!writers.emplace(tile, std::move(writer)).second)
      return absl::InvalidArgumentError("Duplicate final writer for tile");
  }
  return absl::OkStatus();
}

std::string LoadStatus(SpriteLoadStatus status) {
  switch (status) {
    case SpriteLoadStatus::kSatisfied:
      return "satisfied";
    case SpriteLoadStatus::kMissingSheet:
      return "missing_sheet";
    case SpriteLoadStatus::kExemptPage0:
      return "fixed_page";
    case SpriteLoadStatus::kExemptDynamic:
      return "dynamic";
    case SpriteLoadStatus::kExemptOverride:
      return "override";
    default:
      return "unknown";
  }
}

std::string SheetList(const std::vector<uint8_t>& sheets) {
  std::string out;
  for (int sheet : sheets)
    out += StrFormat("%s$%02X", out.empty() ? "" : "/", sheet);
  return out.empty() ? "unknown" : out;
}

std::vector<uint8_t> Expected(const SpriteLoadEvaluation& eval, int slot) {
  std::vector<uint8_t> sheets;
  for (auto* rule : {&eval.expected_primary, &eval.expected_alt})
    if (*rule && (*rule)->slot == slot)
      sheets.insert(sheets.end(), (*rule)->allowed_sheets.begin(),
                    (*rule)->allowed_sheets.end());
  return sheets;
}

bool Claims(const SpriteDynamicVramInfo& info, int slot) {
  return std::ranges::contains(info.vram_slots, slot) ||
         std::ranges::contains(info.reads_slots, slot) ||
         std::ranges::contains(info.full_slots, slot);
}
}  // namespace

absl::StatusOr<FrameOwnershipReport> AnalyzeSpriteFrame(
    const FrameOwnershipRequest& request, const SpriteLocationContext& context,
    const std::vector<uint8_t>& placements,
    const SpriteRequirementsCatalog* catalog, const Json* evidence,
    std::optional<uint8_t> header_spriteset) {
  if (request.room != context.context_id || request.id < 0 ||
      request.id > 255 ||
      (request.expected_sheet &&
       (*request.expected_sheet < 0 || *request.expected_sheet > 255)))
    return absl::InvalidArgumentError(
        "Invalid room, sprite ID or expected sheet");
  auto eval = EvaluateSpriteLocationLoad(request.id, context, catalog);
  const auto* entry = catalog ? catalog->Find(request.id) : nullptr;
  std::vector<FramePiece> pose = request.pose;
  std::string source =
      request.pose_source.empty() ? "unknown" : request.pose_source;
  std::map<int, Json> writers;
  if (evidence) {
    if (!pose.empty())
      return absl::InvalidArgumentError("Conflicting pose and frame");
    RETURN_IF_ERROR(ParseFrame(*evidence, request, pose, writers));
    source = "supplied_oam";
  } else if (pose.empty() && request.pose_source.empty() && entry &&
             !eval.matched_override) {
    for (const auto& group : entry->specific_tiles) {
      for (int tile : group.tiles) {
        if (tile / 64 != group.slot)
          return absl::InvalidArgumentError("Catalog tile and slot disagree");
        const bool relocated = context.spark_slot2_draw && request.id == 0x5C &&
                               group.slot == 0 && eval.expected_primary &&
                               eval.expected_primary->slot == 2;
        pose.push_back({.tile = 0x100 + tile + (relocated ? 0x80 : 0)});
        if (relocated)
          source = "compiled_spark_tiles";
      }
    }
    if (!pose.empty() && source != "compiled_spark_tiles")
      source = "catalog_tiles";
  } else if (pose.empty() && request.pose_source.empty() && !catalog) {
    if (auto* layout = SpriteOamRegistry::GetLayout(request.id)) {
      for (const auto& part : layout->tiles)
        pose.push_back({part.tile_id, part.size_16x16, part.x_offset,
                        part.y_offset, part.palette});
      source = "vanilla_preview";
    } else {
      eval.status = SpriteLoadStatus::kUnmapped;
    }
  }
  FrameOwnershipReport report;
  if (!catalog && !SpriteOamRegistry::GetLayout(request.id))
    eval.status = SpriteLoadStatus::kUnmapped;
  auto& out = report.data;
  auto& text = report.text;
  const auto fixed = SpriteSheetSlots({}, true);
  const auto& sheets = context.effective_sheets;
  const int placed =
      std::count(placements.begin(), placements.end(), request.id);
  out = {
      {"room", request.room},
      {"id", request.id},
      {"name", eval.resolved_name},
      {"placements", placed},
      {"spriteset", header_spriteset ? Json(*header_spriteset) : Json(nullptr)},
      {"effective_spr_gfx", context.effective_spr_gfx},
      {"page0", Json::array({fixed[0], fixed[1], fixed[2], fixed[3]})},
      {"raw_page1", context.raw_sheets},
      {"compiled_spark_slot2_draw", context.spark_slot2_draw},
      {"page1", sheets},
      {"requirements", catalog ? catalog->source_path() : "vanilla preview"},
      {"load_status", LoadStatus(eval.status)},
      {"pose_source", source},
      {"pieces", Json::array()},
      {"peers", Json::array()},
      {"writer_evidence", writers.empty() ? "unknown" : "supplied_per_tile"}};
  text = StrFormat(
      "Room $%03X | $%02X %s (%d placed) | header spriteset %s | "
      "effective_spr_gfx $%02X\nPage 1 slots 0-3: $%02X "
      "$%02X $%02X $%02X (00 unassigned)\n%s | %s\n",
      request.room, request.id, eval.resolved_name, placed,
      header_spriteset ? StrFormat("$%02X", *header_spriteset) : "unknown",
      context.effective_spr_gfx, sheets[0], sheets[1], sheets[2], sheets[3],
      LoadStatus(eval.status), source);
  if (context.raw_sheets != sheets)
    text +=
        StrFormat("Raw page 1 before load overrides: $%02X $%02X $%02X $%02X\n",
                  context.raw_sheets[0], context.raw_sheets[1],
                  context.raw_sheets[2], context.raw_sheets[3]);
  if (evidence) {
    out["frame"] = evidence->at("frame");
    text += StrFormat("Supplied frame %d. X signed, Y raw.\n",
                      evidence->at("frame").get<int>());
  }
  if (pose.empty())
    text += "Pose unknown. Supply a tile or a frame.\n";
  if (eval.palette_row) {
    out["expected_palette"] = *eval.palette_row;
    text += StrFormat("Expected palette %d\n", *eval.palette_row);
  }
  if (eval.oam_tiles_max) {
    out["oam_limit"] = *eval.oam_tiles_max;
    if (evidence && pose.size() > static_cast<size_t>(*eval.oam_tiles_max))
      text += StrFormat("OAM count %d exceeds catalog limit %d\n", pose.size(),
                        *eval.oam_tiles_max);
  }
  if (writers.empty())
    text += "Runtime writers unknown. Sheets describe room load only.\n";
  std::set<int> slots;
  if (catalog && eval.expected_primary) {
    const auto& rule = *eval.expected_primary;
    slots.insert(rule.slot);
    out["expected_slot"] = rule.slot;
    out["allowed_sheets"] = rule.allowed_sheets;
    text += StrFormat("Slot %d expects %s\n", rule.slot,
                      SheetList(rule.allowed_sheets));
    if (eval.expected_alt) {
      if (eval.matched_slot >= 0)
        slots.insert(eval.matched_slot);
      out["alternate_slot"] = eval.expected_alt->slot;
      out["alternate_sheets"] = eval.expected_alt->allowed_sheets;
      text += StrFormat("Alternate slot %d: %s\n", eval.expected_alt->slot,
                        SheetList(eval.expected_alt->allowed_sheets));
    }
  }
  int conflicts = 0;
  for (const auto& piece : pose) {
    if (piece.tile < 0 || piece.tile > 511)
      return absl::InvalidArgumentError("OBJ tile must be 0x000..0x1FF");
    Json part = {
        {"tile", piece.tile}, {"large", piece.large}, {"cells", Json::array()}};
    if (piece.index)
      part["index"] = *piece.index;
    text += StrFormat("$%03X %s", piece.tile, piece.large ? "16x16" : "8x8");
    if (piece.x && piece.y) {
      part["x"] = *piece.x;
      part["y"] = *piece.y;
      text += StrFormat(" %s(%d,%d)", evidence ? "screen" : "offset", *piece.x,
                        *piece.y);
    }
    if (piece.palette) {
      part["palette"] = *piece.palette;
      text += StrFormat(" PAL %d", *piece.palette);
      if (eval.palette_row && *piece.palette != *eval.palette_row)
        text += " (differs from catalog)";
    }
    if (piece.priority) {
      part["priority"] = *piece.priority;
      text += StrFormat(" PRI %d", *piece.priority);
    }
    text += "\n";
    // OBJ tile coordinates wrap independently inside their 16x16 name table.
    for (int n = 0; n < (piece.large ? 4 : 1); ++n) {
      const int tile = (piece.tile & 0x100) | ((piece.tile + (n & 1)) & 15) |
                       ((piece.tile + 16 * (n / 2)) & 0xF0);
      const int page = tile >> 8, slot = SpriteSlotForTile(tile) % 4;
      if (page)
        slots.insert(slot);
      const int sheet = page ? sheets[slot] : fixed[slot];
      auto expected =
          (page && catalog) ? Expected(eval, slot) : std::vector<uint8_t>{};
      if (request.expected_sheet)
        expected = {static_cast<uint8_t>(*request.expected_sheet)};
      const bool mismatch =
          !expected.empty() && !std::ranges::contains(expected, sheet);
      conflicts += mismatch;
      Json cell = {{"tile", tile},
                   {"page", page},
                   {"slot", slot},
                   {"sheet", sheet},
                   {"sheet_tile", tile % 64},
                   {"expected", expected},
                   {"writer", nullptr},
                   {"sheet_check", expected.empty() ? "unknown"
                                   : mismatch       ? "conflict"
                                                    : "match"}};
      text += StrFormat("  $%03X P%d.%d -> $%02X +$%02X", tile, page, slot,
                        sheet, tile % 64);
      if (mismatch)
        text += " CONFLICT expected " + SheetList(expected);
      if (auto it = writers.find(tile); it != writers.end()) {
        cell["writer"] = it->second;
        text += " Writer: " + it->second.at("source").get<std::string>();
        if (it->second.contains("actor"))
          text += StrFormat(" actor $%02X", it->second.at("actor").get<int>());
        if (it->second.contains("sheet")) {
          const int written = it->second.at("sheet").get<int>();
          const bool conflict =
              !expected.empty() && !std::ranges::contains(expected, written);
          cell["writer_sheet_check"] = expected.empty() ? "unknown"
                                       : conflict       ? "conflict"
                                                        : "match";
          cell["writer_differs_from_load"] = written != sheet;
          text += StrFormat(" sheet $%02X", written);
          if (conflict)
            text += " (writer conflicts with expected sheet)";
          else if (written != sheet)
            text += " (differs from room load)";
        }
      } else if (!writers.empty())
        text += " Writer unknown";
      text += "\n";
      part["cells"].push_back(std::move(cell));
    }
    out["pieces"].push_back(std::move(part));
  }
  out["conflicting_cells"] = conflicts;
  // Actor requirements indicate potential sharing, never a DMA observation.
  std::map<int, int> counts;
  for (int id : placements)
    if (id != request.id)
      ++counts[id];
  for (auto [id, count] : counts) {
    const auto peer = EvaluateSpriteLocationLoad(id, context, catalog);
    const auto* rule = catalog ? catalog->Find(id) : nullptr;
    Json other = {{"id", id},
                  {"name", peer.resolved_name},
                  {"placements", count},
                  {"shared_slots", Json::array()}};
    text += StrFormat("$%02X %s x%d", id, peer.resolved_name, count);
    bool known = false;
    for (int slot : slots) {
      auto allowed = catalog ? Expected(peer, slot) : std::vector<uint8_t>{};
      const bool dynamic =
          rule && rule->dynamic_vram && Claims(*rule->dynamic_vram, slot);
      if (allowed.empty() && !dynamic)
        continue;
      known = true;
      other["shared_slots"].push_back({{"slot", slot},
                                       {"allowed_sheets", allowed},
                                       {"dynamic_claim", dynamic},
                                       {"matched", peer.matched_slot == slot}});
      text += StrFormat(" %s slot %d (%s%s)",
                        peer.matched_slot == slot ? "shares" : "may use", slot,
                        SheetList(allowed), dynamic ? ", dynamic claim" : "");
    }
    if (!known)
      text += " no confirmed shared slot";
    text += "\n";
    out["peers"].push_back(std::move(other));
  }
  return report;
}

absl::StatusOr<FrameOwnershipReport> InspectSpriteFrame(
    Rom& rom, const FrameOwnershipRequest& request) {
  if (!rom.is_loaded())
    return absl::FailedPreconditionError("Load a ROM first");
  auto header = ResolveRoomHeaderPc(rom.vector(), request.room);
  if (!header.ok())
    return header.status();
  auto room = LoadRoomHeaderFromRom(&rom, request.room);
  room.LoadSprites(false);
  if (!room.AreSpritesLoaded())
    return absl::FailedPreconditionError("Cannot read room sprite stream");
  std::vector<uint8_t> placements;
  for (const auto& sprite : room.GetSprites())
    if (!sprite.deleted() && !sprite.IsOverlord())
      placements.push_back(sprite.id());
  std::optional<SpriteRequirementsCatalog> catalog;
  if (!request.requirements_path.empty()) {
    const std::filesystem::path path(request.requirements_path);
    ASSIGN_OR_RETURN(catalog, LoadSpriteRequirementsFromFile(path));
  }
  ASSIGN_OR_RETURN(
      auto context,
      BuildDungeonSpriteLocationContext(
          rom, request.room, room.spriteset(), placements, catalog.has_value(),
          catalog ? &catalog->contracts() : nullptr));
  Json evidence;
  const bool supplied = !request.evidence_path.empty();
  const auto sha = util::ComputeSha1Hex(rom.data(), rom.size());
  if (supplied) {
    std::ifstream in(request.evidence_path, std::ios::binary | std::ios::ate);
    if (!in || in.tellg() <= 0 || in.tellg() > 1024 * 1024)
      return absl::InvalidArgumentError(
          "Frame file missing, empty or over 1 MiB");
    in.seekg(0);
    evidence = Json::parse(in, nullptr, false);
    if (!evidence.is_object())
      return absl::InvalidArgumentError("Invalid frame JSON");
    if (evidence.contains("rom_sha1") && evidence["rom_sha1"] != sha)
      return absl::FailedPreconditionError("Frame ROM SHA-1 mismatch");
  }
  ASSIGN_OR_RETURN(
      auto report,
      AnalyzeSpriteFrame(request, context, placements,
                         catalog ? &*catalog : nullptr,
                         supplied ? &evidence : nullptr, room.spriteset()));
  report.data["rom_sha1"] = sha;
  if (supplied) {
    const bool matched = evidence.contains("rom_sha1");
    report.data["frame_rom_verified"] = matched;
    report.text +=
        matched ? "Frame ROM hash matches." : "Frame ROM hash not supplied.";
  }
  return report;
}
}  // namespace yaze::zelda3
