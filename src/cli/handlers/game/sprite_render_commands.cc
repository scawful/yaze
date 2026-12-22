#include "cli/handlers/game/sprite_render_commands.h"

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include "absl/strings/numbers.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_split.h"
#include "cli/handlers/game/overworld_render_commands.h"
#include "core/project.h"
#include "nlohmann/json.hpp"
#include "rom/rom.h"
#include "util/hex.h"
#include "util/indexed_png.h"
#include "util/macro.h"
#include "util/rom_hash.h"
#include "zelda3/dungeon/dungeon_room_layout.h"
#include "zelda3/dungeon/room.h"
#include "zelda3/game_data.h"
#include "zelda3/overworld/overworld.h"
#include "zelda3/overworld/overworld_map.h"
#include "zelda3/resource_labels.h"
#include "zelda3/sprite/sprite.h"
#include "zelda3/sprite/sprite_oam_tables.h"
#include "zelda3/sprite/sprite_preview_export.h"

namespace yaze {
namespace cli {
namespace handlers {

namespace {

using Json = nlohmann::ordered_json;

constexpr const char* kManifestSchema = "z3ed.sprite-render.v1";
constexpr const char* kCoordinates =
    "Place a PNG with its top-left at (x + offset_x, y + offset_y). Room "
    "placements: x, y = tile * 16 in room pixels. Area placements: x, y are "
    "area-local pixels (world position minus the area's 512px screen "
    "origin), as overworld-render markers use.";

std::string Hex2(int value) {
  return absl::StrFormat("0x%02X", value);
}
std::string Hex3(int value) {
  return absl::StrFormat("0x%03X", value);
}

// Graphics and colors one room or area (and phase) loads for its sprites.
struct SpriteContext {
  std::string key;   // "room:0x012" or "area:0x1B:phase0"
  std::string kind;  // "room" or "area"
  int id = 0;
  int phase = -1;
  int spriteset = 0;  // room header spriteset or area sprite graphics id
  int palette = 0;    // room header palette or area sprite palette id
  const zelda3::GameData* game_data = nullptr;
  std::vector<uint8_t> graphics;
  zelda3::SpriteCgram cgram{};
  std::string warning;

  Json ToJson() const {
    Json out;
    out["key"] = key;
    out["kind"] = kind;
    if (kind == "room") {
      out["room"] = Hex3(id);
      out["spriteset"] = Hex2(spriteset);
      out["palette"] = Hex2(palette);
    } else {
      out["area"] = Hex2(id);
      out["phase"] = phase;
      out["sprite_graphics"] = Hex2(spriteset);
      out["sprite_palette"] = Hex2(palette);
    }
    if (!warning.empty())
      out["warning"] = warning;
    return out;
  }
};

// Loads the room header and sprite list.
zelda3::Room LoadRoomSprites(Rom* rom, zelda3::GameData& game_data,
                             int room_id) {
  zelda3::Room room = zelda3::LoadRoomFromRom(rom, room_id);
  room.SetGameData(&game_data);
  room.LoadSprites();
  return room;
}

// Loads the room's sprite sheets and OBJ palette, as the dungeon canvas does.
SpriteContext LoadRoomContext(zelda3::Room& room,
                              const zelda3::GameData& game_data) {
  SpriteContext context;
  context.key = absl::StrFormat("room:%s", Hex3(room.id()));
  context.kind = "room";
  context.id = room.id();
  context.spriteset = room.spriteset();
  context.palette = room.palette();
  context.game_data = &game_data;
  // The canvas reads Room::get_gfx_buffer() after these two steps.
  room.LoadRoomGraphics();
  room.CopyRoomGraphicsToBuffer();
  const auto& buffer = room.get_gfx_buffer();
  context.graphics.assign(buffer.begin(), buffer.end());
  context.cgram = zelda3::BuildDungeonSpriteRenderPalette(room, &game_data);
  return context;
}

absl::StatusOr<SpriteContext> LoadAreaContext(zelda3::Overworld& overworld,
                                              const zelda3::GameData& game_data,
                                              int area, int phase) {
  if (area < 0 || area >= overworld.materialized_map_count()) {
    return absl::OutOfRangeError(
        absl::StrFormat("Overworld area %s is not loaded", Hex2(area)));
  }
  RETURN_IF_ERROR(overworld.EnsureMapBuilt(area));
  auto* map = overworld.mutable_overworld_map(area);
  if (map == nullptr) {
    return absl::InternalError("Overworld map missing after build");
  }
  // Sprite sheets (slots 8-15) and OBJ palettes follow the phase's sprite
  // graphics and palette ids, as the game loads them for that state.
  map->set_game_state(phase);
  map->LoadAreaGraphics();
  RETURN_IF_ERROR(map->BuildTileset());
  RETURN_IF_ERROR(map->LoadPalette());
  SpriteContext context;
  context.key = absl::StrFormat("area:%s:phase%d", Hex2(area), phase);
  context.kind = "area";
  context.id = area;
  context.phase = phase;
  context.game_data = &game_data;
  context.spriteset = map->sprite_graphics(phase);
  context.palette = map->sprite_palette(phase);
  context.graphics = map->current_graphics();
  context.cgram = zelda3::SpriteCgramFromPalette(map->current_palette());
  context.warning = map->sprite_palette_warning();
  return context;
}

struct RenderedSprite {
  zelda3::SpritePreviewImage image;
  std::string file;  // set for status ok
  std::string name;
};

// Renders previews. With an out_dir (batch mode) it also writes each
// distinct image there once; single mode writes its own --out instead.
class SpritePreviewWriter {
 public:
  SpritePreviewWriter(const project::YazeProject* project,
                      std::optional<std::filesystem::path> out_dir,
                      const resources::CommandInvocationContext& invocation)
      : out_dir_(std::move(out_dir)), invocation_(invocation) {
    if (project != nullptr && project->hack_manifest.loaded()) {
      hack_name_ = project->hack_manifest.hack_name();
    }
    resources_.SetContext(
        project ? project->filepath : std::string{},
        project ? project->GetAbsolutePath(project->assets_folder)
                : std::string{},
        hack_name_,
        project ? project->GetAbsolutePath(project->code_folder)
                : std::string{});
  }

  const std::string& hack_name() const { return hack_name_; }

  absl::StatusOr<const RenderedSprite*> Render(const SpriteContext& context,
                                               const zelda3::Sprite& sprite) {
    zelda3::SpritePreviewPlacement placement{
        zelda3::SpritePreviewScope::kOverworld, std::nullopt,
        static_cast<uint16_t>(context.id),
        std::pair{int{sprite.nx()}, int{sprite.ny()}}};
    if (context.kind == "room") {
      // Overworld sprite records carry no subtype.
      placement.scope = zelda3::SpritePreviewScope::kDungeon;
      placement.subtype = sprite.subtype();
    }
    const auto* layout = zelda3::SpriteOamRegistry::ResolvePreviewLayout(
        sprite.id(), hack_name_, placement);
    const CacheKey cache_key{
        context.key,
        sprite.id(),
        sprite.subtype(),
        sprite.IsOverlord(),
        zelda3::SpriteOamRegistry::UsesAlternateStalfosPalette(sprite.id(),
                                                               sprite.nx()),
        layout};
    if (const auto it = cache_.find(cache_key); it != cache_.end()) {
      return &it->second;
    }
    RenderedSprite rendered;
    rendered.name = layout != nullptr ? std::string(layout->name)
                                      : zelda3::GetSpriteLabel(sprite.id());
    rendered.image = zelda3::RenderSpritePreview(
        sprite, context.graphics, layout,
        resources_.GetGraphics(layout, context.game_data));
    if (rendered.image.status == zelda3::SpritePreviewStatus::kOk) {
      const std::string digest =
          zelda3::SpritePreviewDigest(rendered.image, context.cgram);
      rendered.file =
          absl::StrFormat("sprite_%02X_%s.png", sprite.id(), digest);
      if (out_dir_.has_value() && !images_.contains(rendered.file)) {
        RETURN_IF_ERROR(
            WritePngTo(*out_dir_ / rendered.file, rendered.image, context));
        Json& image = images_[rendered.file];
        image["file"] = rendered.file;
        image["id"] = Hex2(sprite.id());
        image["name"] = rendered.name;
        image["source"] = rendered.image.source;
        image["width"] = rendered.image.width;
        image["height"] = rendered.image.height;
        image["offset_x"] = rendered.image.offset_x;
        image["offset_y"] = rendered.image.offset_y;
        image["contexts"] = Json::array();
      }
      if (const auto it = images_.find(rendered.file); it != images_.end()) {
        AddUnique(it->second["contexts"], context.key);
      }
    } else {
      const auto key = std::make_pair(
          static_cast<int>(sprite.id()),
          std::string(zelda3::SpritePreviewStatusName(rendered.image.status)));
      auto& entry = unsupported_[key];
      if (entry.is_null()) {
        entry["id"] = Hex2(sprite.id());
        entry["name"] = rendered.name;
        entry["status"] = key.second;
        entry["reason"] = rendered.image.reason;
        entry["source"] = rendered.image.source;
        entry["placements"] = 0;
        entry["contexts"] = Json::array();
      }
      AddUnique(entry["contexts"], context.key);
    }
    return &cache_.emplace(cache_key, std::move(rendered)).first->second;
  }

  void CountUnsupportedPlacement(const zelda3::Sprite& sprite,
                                 const RenderedSprite& rendered) {
    const auto key = std::make_pair(
        static_cast<int>(sprite.id()),
        std::string(zelda3::SpritePreviewStatusName(rendered.image.status)));
    if (auto it = unsupported_.find(key); it != unsupported_.end()) {
      it->second["placements"] = it->second["placements"].get<int>() + 1;
    }
  }

  absl::Status WritePngTo(const std::filesystem::path& path,
                          const zelda3::SpritePreviewImage& image,
                          const SpriteContext& context) {
    RETURN_IF_ERROR(
        resources::RejectArtifactRomAliases("--out", path, invocation_));
    ASSIGN_OR_RETURN(const auto png,
                     zelda3::EncodeSpritePreviewPng(image, context.cgram));
    return util::WriteBinaryFile(path.string(), png);
  }

  Json ImagesJson() const {
    Json out = Json::array();
    for (const auto& [file, image] : images_) {
      (void)file;
      out.push_back(image);
    }
    return out;
  }

  Json UnsupportedJson() const {
    Json out = Json::array();
    for (const auto& [key, entry] : unsupported_) {
      (void)key;
      out.push_back(entry);
    }
    return out;
  }

  size_t image_count() const { return images_.size(); }

 private:
  using CacheKey = std::tuple<std::string, int, int, bool, bool,
                              const zelda3::SpriteOamLayout*>;

  static void AddUnique(Json& array, const std::string& value) {
    for (const auto& item : array) {
      if (item == value)
        return;
    }
    array.push_back(value);
  }

  std::optional<std::filesystem::path> out_dir_;
  const resources::CommandInvocationContext& invocation_;
  std::string hack_name_;
  zelda3::SpritePreviewResourceCache resources_;
  std::map<CacheKey, RenderedSprite> cache_;
  std::map<std::string, Json> images_;
  std::map<std::pair<int, std::string>, Json> unsupported_;
};

Json PlacementStatus(const RenderedSprite& rendered) {
  Json out;
  out["status"] = zelda3::SpritePreviewStatusName(rendered.image.status);
  if (rendered.image.status == zelda3::SpritePreviewStatus::kOk) {
    out["image"] = rendered.file;
    out["offset_x"] = rendered.image.offset_x;
    out["offset_y"] = rendered.image.offset_y;
  } else {
    out["reason"] = rendered.image.reason;
  }
  return out;
}

// Defaults to every room the ROM's dungeon layout holds (0x000-0x127, or
// up to 0x13F on expanded ROMs).
absl::StatusOr<std::pair<int, int>> ParseRoomRange(
    const resources::ArgumentParser& parser, int room_count) {
  std::pair<int, int> range{0, room_count - 1};
  const auto text = parser.GetString("rooms");
  if (!text.has_value())
    return range;
  const std::vector<std::string> parts = absl::StrSplit(*text, '-');
  int lo = 0;
  int hi = 0;
  if (parts.size() != 2 || !yaze::util::ParseHexString(parts[0], &lo) ||
      !yaze::util::ParseHexString(parts[1], &hi) || lo < 0 || hi < lo ||
      hi >= room_count) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "--rooms must be <lo>-<hi> in hex within this ROM's rooms 0x000-0x%03X",
        room_count - 1));
  }
  return std::make_pair(lo, hi);
}

absl::StatusOr<int> ParsePhase(const resources::ArgumentParser& parser) {
  if (!parser.GetString("phase").has_value())
    return 0;
  ASSIGN_OR_RETURN(const int phase, parser.GetInt("phase"));
  if (phase < 0 || phase > 2) {
    return absl::InvalidArgumentError("--phase must be 0, 1 or 2");
  }
  return phase;
}

}  // namespace

absl::Status SpriteRenderCommandHandler::ValidateArgs(
    const resources::ArgumentParser& parser) {
  if (parser.HasFlag("all-used")) {
    if (parser.GetString("id").has_value() ||
        parser.GetString("out").has_value()) {
      return absl::InvalidArgumentError(
          "--all-used writes to --out-dir; it takes no --id or --out");
    }
    return parser.RequireArgs({"out-dir"});
  }
  RETURN_IF_ERROR(parser.RequireArgs({"id", "out"}));
  const bool room = parser.GetString("room").has_value();
  const bool area = parser.GetString("area").has_value();
  if (room == area) {
    return absl::InvalidArgumentError(
        "Give exactly one context: --room=<hex> or --area=<hex>");
  }
  if (room && parser.GetString("phase").has_value()) {
    return absl::InvalidArgumentError("--phase applies to --area only");
  }
  return absl::OkStatus();
}

absl::Status SpriteRenderCommandHandler::Execute(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  resources::CommandInvocationContext invocation_context;
  if (rom != nullptr && !rom->filename().empty()) {
    invocation_context.source_rom_path = std::filesystem::path(rom->filename());
    invocation_context.active_rom_path = std::filesystem::path(rom->filename());
  }
  return ExecuteWithContext(rom, parser, formatter, invocation_context);
}

absl::Status SpriteRenderCommandHandler::ExecuteWithContext(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter,
    const resources::CommandInvocationContext& invocation_context) {
  RETURN_IF_ERROR(ValidateArgs(parser));
  if (rom == nullptr || !rom->is_loaded()) {
    return absl::FailedPreconditionError("ROM not loaded");
  }

  // Refuse ROM-aliasing outputs before any loading.
  const bool batch = parser.HasFlag("all-used");
  std::filesystem::path out;
  std::filesystem::path out_dir;
  if (batch) {
    // Artifact paths resolve against an existing parent, so the output
    // directory has to exist before its manifest path is checked.
    std::error_code ec;
    std::filesystem::create_directories(*parser.GetString("out-dir"), ec);
    if (ec) {
      return absl::InternalError(
          absl::StrFormat("Cannot create --out-dir %s: %s",
                          *parser.GetString("out-dir"), ec.message()));
    }
    ASSIGN_OR_RETURN(out_dir, resources::ResolveStableArtifactPath(
                                  *parser.GetString("out-dir")));
    RETURN_IF_ERROR(resources::RejectArtifactRomAliases(
        "--out-dir", out_dir / "manifest.json", invocation_context));
  } else {
    ASSIGN_OR_RETURN(
        out, resources::ResolveStableArtifactPath(*parser.GetString("out")));
    RETURN_IF_ERROR(
        resources::RejectArtifactRomAliases("--out", out, invocation_context));
  }

  // One project-bound GameData for rooms and areas: the graphics layout and
  // source the editor binds when it opens this project.
  auto game_data = std::make_unique<zelda3::GameData>();
  RETURN_IF_ERROR(LoadNativeSourceGameData(*rom, project_, *game_data));
  // Malformed expanded-room metadata fails closed, as the editor does.
  ASSIGN_OR_RETURN(const auto room_layout,
                   zelda3::ResolveDungeonRoomLayout(*rom));

  // ---------------------------------------------------------------- single
  if (!batch) {
    ASSIGN_OR_RETURN(const int id, parser.GetHex("id"));
    if (id < 0 || id > 0xFF) {
      return absl::OutOfRangeError("--id must be a sprite id 0x00-0xFF");
    }
    int subtype = 0;
    if (parser.GetString("subtype").has_value()) {
      ASSIGN_OR_RETURN(subtype, parser.GetHex("subtype"));
      if (subtype < 0 || subtype > 0xFF) {
        return absl::OutOfRangeError("--subtype must be 0x00-0xFF");
      }
    }
    SpriteContext context;
    std::optional<zelda3::Overworld> overworld;
    if (parser.GetString("room").has_value()) {
      ASSIGN_OR_RETURN(const int room_id, parser.GetHex("room"));
      if (!room_layout.contains_room(room_id)) {
        return absl::OutOfRangeError(
            absl::StrFormat("--room must be 0x000-0x%03X for this ROM",
                            room_layout.room_count - 1));
      }
      zelda3::Room room = LoadRoomSprites(rom, *game_data, room_id);
      context = LoadRoomContext(room, *game_data);
    } else {
      ASSIGN_OR_RETURN(const int area, parser.GetHex("area"));
      ASSIGN_OR_RETURN(const int phase, ParsePhase(parser));
      overworld.emplace(rom, game_data.get());
      RETURN_IF_ERROR(overworld->Load(rom));
      ASSIGN_OR_RETURN(context,
                       LoadAreaContext(*overworld, *game_data, area, phase));
      // Overworld sprites have no subtype or overlord byte.
      subtype = 0;
    }

    const zelda3::Sprite sprite(static_cast<uint8_t>(id), 0, 0,
                                static_cast<uint8_t>(subtype), 0);
    SpritePreviewWriter writer(project_, std::nullopt, invocation_context);
    ASSIGN_OR_RETURN(const auto* rendered, writer.Render(context, sprite));
    const auto& image = rendered->image;
    if (image.status == zelda3::SpritePreviewStatus::kOk) {
      RETURN_IF_ERROR(writer.WritePngTo(out, image, context));
    }

    formatter.AddField("id", Hex2(id));
    formatter.AddField("subtype", Hex2(subtype));
    formatter.AddField("name", rendered->name);
    formatter.AddField("context", context.key);
    formatter.AddField("spriteset", Hex2(context.spriteset));
    formatter.AddField("palette", Hex2(context.palette));
    formatter.AddField("hack", writer.hack_name());
    formatter.AddField(
        "status", std::string(zelda3::SpritePreviewStatusName(image.status)));
    formatter.AddField("source", image.source);
    if (image.status == zelda3::SpritePreviewStatus::kOk) {
      formatter.AddField("output", out.string());
      formatter.AddField("width", image.width);
      formatter.AddField("height", image.height);
      formatter.AddField("offset_x", image.offset_x);
      formatter.AddField("offset_y", image.offset_y);
      formatter.AddField("coordinates", std::string(kCoordinates));
    } else {
      formatter.AddField("reason", image.reason);
    }
    if (!context.warning.empty())
      formatter.AddField("warning", context.warning);
    return absl::OkStatus();
  }

  // ----------------------------------------------------------------- batch
  const auto manifest_path = out_dir / "manifest.json";
  ASSIGN_OR_RETURN(const auto room_range,
                   ParseRoomRange(parser, room_layout.room_count));

  SpritePreviewWriter writer(project_, out_dir, invocation_context);
  Json contexts = Json::array();
  Json placements = Json::array();
  int ok_placements = 0;
  int unsupported_placements = 0;
  std::set<uint8_t> unsupported_ids;

  const auto add_placement = [&](Json placement, const zelda3::Sprite& sprite,
                                 const RenderedSprite& rendered) {
    const Json status = PlacementStatus(rendered);
    for (auto it = status.begin(); it != status.end(); ++it) {
      placement[it.key()] = it.value();
    }
    if (rendered.image.status == zelda3::SpritePreviewStatus::kOk) {
      ++ok_placements;
    } else {
      ++unsupported_placements;
      unsupported_ids.insert(sprite.id());
      writer.CountUnsupportedPlacement(sprite, rendered);
    }
    placements.push_back(std::move(placement));
  };

  if (!parser.HasFlag("skip-rooms")) {
    for (int room_id = room_range.first; room_id <= room_range.second;
         ++room_id) {
      zelda3::Room room = LoadRoomSprites(rom, *game_data, room_id);
      bool any = false;
      for (const auto& sprite : room.GetSprites()) {
        any = any || !sprite.deleted();
      }
      if (!any)
        continue;
      const SpriteContext context = LoadRoomContext(room, *game_data);
      contexts.push_back(context.ToJson());
      const auto& sprites = room.GetSprites();
      for (size_t index = 0; index < sprites.size(); ++index) {
        const auto& sprite = sprites[index];
        if (sprite.deleted())
          continue;
        ASSIGN_OR_RETURN(const auto* rendered, writer.Render(context, sprite));
        Json placement;
        placement["context"] = context.key;
        placement["room"] = Hex3(room_id);
        placement["index"] = static_cast<int>(index);
        placement["id"] = Hex2(sprite.id());
        placement["name"] = rendered->name;
        placement["subtype"] = Hex2(sprite.subtype());
        placement["overlord"] = sprite.IsOverlord();
        placement["layer"] = sprite.layer();
        placement["tile_x"] = sprite.x();
        placement["tile_y"] = sprite.y();
        placement["x"] = sprite.x() * 16;
        placement["y"] = sprite.y() * 16;
        add_placement(std::move(placement), sprite, *rendered);
      }
    }
  }

  if (!parser.HasFlag("skip-areas")) {
    zelda3::Overworld overworld(rom, game_data.get());
    RETURN_IF_ERROR(overworld.Load(rom));
    for (int phase = 0; phase < 3; ++phase) {
      const auto sprites = overworld.sprites(phase);
      // list_index matches overworld-list-sprites: per area, deleted rows
      // included, in list order.
      std::map<int, std::vector<std::pair<int, const zelda3::Sprite*>>> by_area;
      std::map<int, int> next_index;
      for (const auto& sprite : sprites) {
        const int list_index = next_index[sprite.map_id()]++;
        if (!sprite.deleted())
          by_area[sprite.map_id()].emplace_back(list_index, &sprite);
      }
      for (const auto& [area, placed] : by_area) {
        auto context = LoadAreaContext(overworld, *game_data, area, phase);
        if (!context.ok()) {
          // Keep the placements visible: report every one as unsupported.
          SpriteContext failed;
          failed.key = absl::StrFormat("area:%s:phase%d", Hex2(area), phase);
          failed.kind = "area";
          failed.id = area;
          failed.phase = phase;
          failed.warning = std::string(context.status().message());
          contexts.push_back(failed.ToJson());
          for (const auto& [list_index, sprite] : placed) {
            Json placement;
            placement["context"] = failed.key;
            placement["area"] = Hex2(area);
            placement["phase"] = phase;
            placement["list_index"] = list_index;
            placement["id"] = Hex2(sprite->id());
            placement["status"] = "context_error";
            placement["reason"] = failed.warning;
            ++unsupported_placements;
            unsupported_ids.insert(sprite->id());
            placements.push_back(std::move(placement));
          }
          continue;
        }
        contexts.push_back(context->ToJson());
        const int origin_x = (area % 8) * 512;
        const int origin_y = ((area % 64) / 8) * 512;
        for (const auto& [list_index, sprite] : placed) {
          ASSIGN_OR_RETURN(const auto* rendered,
                           writer.Render(*context, *sprite));
          Json placement;
          placement["context"] = context->key;
          placement["area"] = Hex2(area);
          placement["phase"] = phase;
          placement["list_index"] = list_index;
          placement["id"] = Hex2(sprite->id());
          placement["name"] = rendered->name;
          placement["world_x"] = sprite->x();
          placement["world_y"] = sprite->y();
          placement["x"] = sprite->x() - origin_x;
          placement["y"] = sprite->y() - origin_y;
          placement["tile_x"] = (sprite->x() - origin_x) / 16;
          placement["tile_y"] = (sprite->y() - origin_y) / 16;
          add_placement(std::move(placement), *sprite, *rendered);
        }
      }
    }
  }

  Json manifest;
  manifest["schema"] = kManifestSchema;
  manifest["rom"] = rom->filename();
  manifest["rom_sha1"] = util::ComputeSha1Hex(rom->data(), rom->size());
  manifest["project"] = project_ ? project_->filepath : std::string{};
  manifest["hack"] = writer.hack_name();
  manifest["coordinates"] = kCoordinates;
  if (!parser.HasFlag("skip-rooms")) {
    manifest["room_range"] = {Hex3(room_range.first), Hex3(room_range.second)};
  }
  manifest["png_format"] =
      "8-bit indexed; PLTE is the context's 256-color CGRAM, index 0 "
      "transparent; cropped to opaque pixels";
  manifest["notes"] = Json::array(
      {"Subtype does not change the static preview; placements keep it.",
       "Images are shared by every context that renders identical pixels "
       "and colors."});
  manifest["summary"] = {{"contexts", contexts.size()},
                         {"placements", placements.size()},
                         {"ok_placements", ok_placements},
                         {"unsupported_placements", unsupported_placements},
                         {"images", writer.image_count()},
                         {"unsupported_sprites", unsupported_ids.size()}};
  manifest["images"] = writer.ImagesJson();
  manifest["unsupported"] = writer.UnsupportedJson();
  manifest["contexts"] = std::move(contexts);
  manifest["placements"] = std::move(placements);

  const std::string text = manifest.dump(2) + "\n";
  RETURN_IF_ERROR(util::WriteBinaryFile(
      manifest_path.string(), std::vector<uint8_t>(text.begin(), text.end())));

  formatter.AddField("out_dir", out_dir.string());
  formatter.AddField("manifest", manifest_path.string());
  formatter.AddField("hack", writer.hack_name());
  formatter.AddField("contexts", manifest["summary"]["contexts"].get<int>());
  formatter.AddField("placements",
                     manifest["summary"]["placements"].get<int>());
  formatter.AddField("ok_placements", ok_placements);
  formatter.AddField("unsupported_placements", unsupported_placements);
  formatter.AddField("images", static_cast<int>(writer.image_count()));
  formatter.AddField("unsupported_sprites",
                     static_cast<int>(unsupported_ids.size()));
  return absl::OkStatus();
}

}  // namespace handlers
}  // namespace cli
}  // namespace yaze
