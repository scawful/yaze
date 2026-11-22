#include "zelda3/cutscene/attract_scene.h"

#include <cctype>
#include <initializer_list>
#include <set>
#include <string>

#include "absl/strings/str_format.h"
#include "nlohmann/json.hpp"

namespace yaze::zelda3 {

namespace {

using ordered_json = nlohmann::ordered_json;

std::string Hex2(int value) {
  return absl::StrFormat("0x%02X", value);
}
std::string Hex4(int value) {
  return absl::StrFormat("0x%04X", value);
}

absl::Status FieldError(const std::string& where, const std::string& what) {
  return absl::InvalidArgumentError(
      absl::StrFormat("attract scenes: %s %s", where, what));
}

bool ValidName(const std::string& name) {
  if (name.empty()) {
    return false;
  }
  for (const char c : name) {
    if (!std::isalnum(static_cast<unsigned char>(c)) && c != '_') {
      return false;
    }
  }
  return true;
}

absl::Status RequireObject(const ordered_json& value,
                           const std::string& where) {
  if (!value.is_object()) {
    return FieldError(where, "must be an object");
  }
  return absl::OkStatus();
}

// Unknown keys are errors: a typo must not silently drop authored data.
absl::Status RejectUnknownKeys(const ordered_json& object,
                               const std::string& where,
                               std::initializer_list<const char*> known) {
  for (auto it = object.begin(); it != object.end(); ++it) {
    bool found = false;
    for (const char* key : known) {
      if (it.key() == key) {
        found = true;
        break;
      }
    }
    if (!found) {
      return FieldError(where,
                        absl::StrFormat("has unknown key \"%s\"", it.key()));
    }
  }
  return absl::OkStatus();
}

// Accepts an integer or a string ("0x2D" or "45").
absl::StatusOr<int> ValueToInt(const ordered_json& value,
                               const std::string& where, const char* key,
                               int min, int max) {
  long long parsed = 0;
  if (value.is_number_integer()) {
    parsed = value.get<long long>();
  } else if (value.is_string()) {
    const std::string text = value.get<std::string>();
    size_t used = 0;
    try {
      parsed = std::stoll(text, &used, 0);
    } catch (const std::exception&) {
      used = 0;
    }
    if (text.empty() || used != text.size()) {
      return FieldError(
          where, absl::StrFormat("\"%s\" is not a number: \"%s\"", key, text));
    }
  } else {
    return FieldError(where, absl::StrFormat("\"%s\" must be a number", key));
  }
  if (parsed < min || parsed > max) {
    return FieldError(where, absl::StrFormat("\"%s\" %lld is outside %d-%d",
                                             key, parsed, min, max));
  }
  return static_cast<int>(parsed);
}

absl::StatusOr<int> ReadInt(const ordered_json& object, const char* key,
                            const std::string& where, int min, int max) {
  if (!object.contains(key)) {
    return FieldError(where, absl::StrFormat("is missing \"%s\"", key));
  }
  return ValueToInt(object[key], where, key, min, max);
}

absl::StatusOr<std::optional<int>> ReadOptionalInt(const ordered_json& object,
                                                   const char* key,
                                                   const std::string& where,
                                                   int min, int max) {
  if (!object.contains(key)) {
    return std::optional<int>();
  }
  auto value = ValueToInt(object[key], where, key, min, max);
  if (!value.ok()) {
    return value.status();
  }
  return std::optional<int>(*value);
}

absl::StatusOr<std::string> ReadString(const ordered_json& object,
                                       const char* key,
                                       const std::string& where,
                                       bool required) {
  if (!object.contains(key)) {
    if (required) {
      return FieldError(where, absl::StrFormat("is missing \"%s\"", key));
    }
    return std::string();
  }
  if (!object[key].is_string()) {
    return FieldError(where, absl::StrFormat("\"%s\" must be a string", key));
  }
  return object[key].get<std::string>();
}

absl::StatusOr<bool> ReadBool(const ordered_json& object, const char* key,
                              const std::string& where, bool fallback) {
  if (!object.contains(key)) {
    return fallback;
  }
  if (!object[key].is_boolean()) {
    return FieldError(where,
                      absl::StrFormat("\"%s\" must be true or false", key));
  }
  return object[key].get<bool>();
}

absl::StatusOr<const ordered_json*> ReadArray(const ordered_json& object,
                                              const char* key,
                                              const std::string& where) {
  if (!object.contains(key) || !object[key].is_array()) {
    return FieldError(where, absl::StrFormat("needs a \"%s\" array", key));
  }
  return &object[key];
}

bool ValidSheet(const std::string& sheet) {
  if (sheet == "NPC") {
    return true;
  }
  if (sheet.size() != 2) {
    return false;
  }
  return std::isxdigit(static_cast<unsigned char>(sheet[0])) &&
         std::isxdigit(static_cast<unsigned char>(sheet[1]));
}

#define ATTRACT_ASSIGN(lhs, expr)     \
  do {                                \
    auto _attract_value = (expr);     \
    if (!_attract_value.ok()) {       \
      return _attract_value.status(); \
    }                                 \
    lhs = *_attract_value;            \
  } while (false)

#define ATTRACT_CHECK(expr)                      \
  do {                                           \
    const absl::Status _attract_status = (expr); \
    if (!_attract_status.ok()) {                 \
      return _attract_status;                    \
    }                                            \
  } while (false)

absl::StatusOr<AttractPosePiece> ParsePiece(const ordered_json& json,
                                            const std::string& where) {
  ATTRACT_CHECK(RequireObject(json, where));
  ATTRACT_CHECK(RejectUnknownKeys(json, where,
                                  {"oam", "sheet", "tile", "x", "y", "size",
                                   "flip", "palette", "kind", "palette_half"}));
  AttractPosePiece piece;
  ATTRACT_ASSIGN(piece.oam, ReadInt(json, "oam", where, 0, 255));
  ATTRACT_ASSIGN(piece.sheet, ReadString(json, "sheet", where, true));
  if (!ValidSheet(piece.sheet)) {
    return FieldError(where,
                      "\"sheet\" must be \"NPC\" or two hexadecimal digits");
  }
  ATTRACT_ASSIGN(piece.tile, ReadInt(json, "tile", where, 0, 0xFF));
  ATTRACT_ASSIGN(piece.x, ReadInt(json, "x", where, -256, 255));
  ATTRACT_ASSIGN(piece.y, ReadInt(json, "y", where, -256, 255));
  ATTRACT_ASSIGN(piece.size, ReadInt(json, "size", where, 8, 16));
  if (piece.size != 8 && piece.size != 16) {
    return FieldError(where, "\"size\" must be 8 or 16");
  }
  ATTRACT_ASSIGN(piece.flip, ReadInt(json, "flip", where, 0, 0xC0));
  if ((piece.flip & ~0xC0) != 0) {
    return FieldError(where, "\"flip\" must be 0x00, 0x40, 0x80 or 0xC0");
  }
  ATTRACT_ASSIGN(piece.palette, ReadInt(json, "palette", where, 0, 7));
  ATTRACT_ASSIGN(piece.kind, ReadString(json, "kind", where, false));
  ATTRACT_ASSIGN(piece.palette_half,
                 ReadOptionalInt(json, "palette_half", where, 0, 15));
  return piece;
}

absl::StatusOr<AttractPose> ParsePose(const ordered_json& json, size_t index) {
  std::string where = absl::StrFormat("pose %zu", index);
  ATTRACT_CHECK(RequireObject(json, where));
  AttractPose pose;
  ATTRACT_ASSIGN(pose.name, ReadString(json, "name", where, true));
  if (!ValidName(pose.name)) {
    return FieldError(where, "\"name\" must use only letters, digits and _");
  }
  where = absl::StrFormat("pose \"%s\"", pose.name);
  ATTRACT_CHECK(RejectUnknownKeys(
      json, where, {"name", "origin", "pixel_sha256", "pieces"}));
  if (!json.contains("origin") || !json["origin"].is_array() ||
      json["origin"].size() != 2) {
    return FieldError(where, "needs an \"origin\" array of [x, y]");
  }
  ATTRACT_ASSIGN(pose.origin_x,
                 ValueToInt(json["origin"][0], where, "origin", -256, 255));
  ATTRACT_ASSIGN(pose.origin_y,
                 ValueToInt(json["origin"][1], where, "origin", -256, 255));
  ATTRACT_ASSIGN(pose.pixel_sha256,
                 ReadString(json, "pixel_sha256", where, false));
  const ordered_json* pieces = nullptr;
  ATTRACT_ASSIGN(pieces, ReadArray(json, "pieces", where));
  for (size_t i = 0; i < pieces->size(); ++i) {
    AttractPosePiece piece;
    ATTRACT_ASSIGN(
        piece,
        ParsePiece((*pieces)[i], absl::StrFormat("%s piece %zu", where, i)));
    pose.pieces.push_back(std::move(piece));
  }
  return pose;
}

absl::StatusOr<AttractSceneGraphics> ParseGraphics(const ordered_json& json,
                                                   const std::string& where) {
  ATTRACT_CHECK(RequireObject(json, where));
  ATTRACT_CHECK(RejectUnknownKeys(
      json, where,
      {"main_group", "sub_group", "spriteset", "common_sprite_sheet",
       "sprite_palettes", "actor_window_bytes", "palette_edits"}));
  AttractSceneGraphics graphics;
  ATTRACT_ASSIGN(graphics.main_group,
                 ReadOptionalInt(json, "main_group", where, 0, 0xFE));
  ATTRACT_ASSIGN(graphics.sub_group,
                 ReadOptionalInt(json, "sub_group", where, 0, 0xFE));
  ATTRACT_ASSIGN(graphics.spriteset,
                 ReadInt(json, "spriteset", where, 0, 0xFF));
  ATTRACT_ASSIGN(graphics.common_sprite_sheet,
                 ReadInt(json, "common_sprite_sheet", where, 0, 0xFF));
  if (!json.contains("sprite_palettes") ||
      !json["sprite_palettes"].is_array() ||
      json["sprite_palettes"].size() != 3) {
    return FieldError(where, "needs a \"sprite_palettes\" array of 3 values");
  }
  for (size_t i = 0; i < 3; ++i) {
    ATTRACT_ASSIGN(graphics.sprite_palettes[i],
                   ValueToInt(json["sprite_palettes"][i], where,
                              "sprite_palettes", 0, 0xFF));
  }
  ATTRACT_ASSIGN(graphics.actor_window_bytes,
                 ReadInt(json, "actor_window_bytes", where, 0, 0x2000));
  if ((graphics.actor_window_bytes & 0xFF) != 0) {
    return FieldError(where,
                      "\"actor_window_bytes\" must be a multiple of 0x100");
  }
  const ordered_json* edits = nullptr;
  ATTRACT_ASSIGN(edits, ReadArray(json, "palette_edits", where));
  for (size_t i = 0; i < edits->size(); ++i) {
    const std::string edit_where =
        absl::StrFormat("%s palette edit %zu", where, i);
    const ordered_json& edit_json = (*edits)[i];
    ATTRACT_CHECK(RequireObject(edit_json, edit_where));
    ATTRACT_CHECK(RejectUnknownKeys(edit_json, edit_where, {"cgram", "color"}));
    AttractPaletteEdit edit;
    ATTRACT_ASSIGN(edit.cgram, ReadInt(edit_json, "cgram", edit_where, 0, 255));
    ATTRACT_ASSIGN(edit.color,
                   ReadInt(edit_json, "color", edit_where, 0, 0x7FFF));
    graphics.palette_edits.push_back(edit);
  }
  return graphics;
}

absl::StatusOr<AttractTrack> ParseTrack(const ordered_json& json,
                                        const std::string& where) {
  ATTRACT_CHECK(RequireObject(json, where));
  ATTRACT_CHECK(RejectUnknownKeys(json, where,
                                  {"actor", "always", "start", "end", "dx",
                                   "dy", "pose", "flags", "shift", "shadow"}));
  AttractTrack track;
  ATTRACT_ASSIGN(track.actor, ReadString(json, "actor", where, true));
  ATTRACT_ASSIGN(track.always, ReadBool(json, "always", where, false));
  if (track.always) {
    if (json.contains("start") || json.contains("end")) {
      return FieldError(where,
                        "is \"always\" and must not set \"start\" or \"end\"");
    }
  } else {
    ATTRACT_ASSIGN(track.start, ReadInt(json, "start", where, -0xFFFF, 0xFFFF));
    ATTRACT_ASSIGN(track.end, ReadInt(json, "end", where, -0xFFFF, 0xFFFF));
    if (track.end < track.start) {
      return FieldError(where, "\"end\" is before \"start\"");
    }
  }
  if (json.contains("dx")) {
    ATTRACT_ASSIGN(track.dx, ReadInt(json, "dx", where, -128, 127));
  }
  if (json.contains("dy")) {
    ATTRACT_ASSIGN(track.dy, ReadInt(json, "dy", where, -128, 127));
  }
  ATTRACT_ASSIGN(track.pose, ReadString(json, "pose", where, false));
  if (json.contains("flags")) {
    if (!json["flags"].is_array()) {
      return FieldError(where, "\"flags\" must be an array of flag names");
    }
    for (const auto& flag_json : json["flags"]) {
      if (!flag_json.is_string()) {
        return FieldError(where, "\"flags\" must be an array of flag names");
      }
      const std::string flag = flag_json.get<std::string>();
      bool found = false;
      for (const auto& known : kAttractTrackFlagNames) {
        if (flag == known.name) {
          track.flags |= known.bit;
          found = true;
          break;
        }
      }
      if (!found) {
        return FieldError(where,
                          absl::StrFormat("has unknown flag \"%s\"", flag));
      }
    }
  }
  ATTRACT_ASSIGN(track.shift, ReadOptionalInt(json, "shift", where, 0, 255));
  if (track.shift.has_value() && *track.shift > 7 && *track.shift != 255) {
    return FieldError(where, "\"shift\" must be 0-7 or 255");
  }
  if (json.contains("shadow")) {
    bool shadow = false;
    ATTRACT_ASSIGN(shadow, ReadBool(json, "shadow", where, false));
    track.shadow = shadow;
  }
  return track;
}

absl::StatusOr<AttractScene> ParseScene(const ordered_json& json,
                                        size_t index) {
  std::string where = absl::StrFormat("scene %zu", index);
  ATTRACT_CHECK(RequireObject(json, where));
  AttractScene scene;
  ATTRACT_ASSIGN(scene.id, ReadString(json, "id", where, true));
  if (!ValidName(scene.id)) {
    return FieldError(where, "\"id\" must use only letters, digits and _");
  }
  where = absl::StrFormat("scene \"%s\"", scene.id);
  ATTRACT_CHECK(
      RejectUnknownKeys(json, where,
                        {"id", "scene_index", "entrance", "room", "camera",
                         "frames", "message", "graphics", "actors", "tracks"}));
  ATTRACT_ASSIGN(scene.scene_index,
                 ReadInt(json, "scene_index", where, 0, 0xFF));
  ATTRACT_ASSIGN(scene.entrance, ReadInt(json, "entrance", where, 0, 0xFF));
  ATTRACT_ASSIGN(scene.room, ReadInt(json, "room", where, 0, 0xFFFF));
  if (!json.contains("camera") || !json["camera"].is_object()) {
    return FieldError(where, "needs a \"camera\" object");
  }
  ATTRACT_CHECK(
      RejectUnknownKeys(json["camera"], where + " camera", {"x", "y"}));
  ATTRACT_ASSIGN(scene.camera_x,
                 ReadInt(json["camera"], "x", where + " camera", 0, 0xFFFF));
  ATTRACT_ASSIGN(scene.camera_y,
                 ReadInt(json["camera"], "y", where + " camera", 0, 0xFFFF));
  ATTRACT_ASSIGN(scene.frames, ReadInt(json, "frames", where, 1, 0xFFFE));
  ATTRACT_ASSIGN(scene.message, ReadInt(json, "message", where, 0, 0xFFFF));
  if (!json.contains("graphics")) {
    return FieldError(where, "is missing \"graphics\"");
  }
  ATTRACT_ASSIGN(scene.graphics,
                 ParseGraphics(json["graphics"], where + " graphics"));

  const ordered_json* actors = nullptr;
  ATTRACT_ASSIGN(actors, ReadArray(json, "actors", where));
  std::set<std::string> ids;
  for (size_t i = 0; i < actors->size(); ++i) {
    std::string actor_where = absl::StrFormat("%s actor %zu", where, i);
    const ordered_json& actor_json = (*actors)[i];
    ATTRACT_CHECK(RequireObject(actor_json, actor_where));
    ATTRACT_CHECK(RejectUnknownKeys(actor_json, actor_where,
                                    {"id", "pose", "x", "y", "shadow"}));
    AttractActor actor;
    ATTRACT_ASSIGN(actor.id, ReadString(actor_json, "id", actor_where, true));
    if (!ValidName(actor.id)) {
      return FieldError(actor_where,
                        "\"id\" must use only letters, digits and _");
    }
    if (!ids.insert(actor.id).second) {
      return FieldError(where,
                        absl::StrFormat("repeats actor id \"%s\"", actor.id));
    }
    actor_where = absl::StrFormat("%s actor \"%s\"", where, actor.id);
    ATTRACT_ASSIGN(actor.pose,
                   ReadString(actor_json, "pose", actor_where, true));
    ATTRACT_ASSIGN(actor.x, ReadInt(actor_json, "x", actor_where, 0, 0xFFFF));
    ATTRACT_ASSIGN(actor.y, ReadInt(actor_json, "y", actor_where, 0, 0xFFFF));
    ATTRACT_ASSIGN(actor.shadow,
                   ReadBool(actor_json, "shadow", actor_where, true));
    scene.actors.push_back(std::move(actor));
  }

  const ordered_json* tracks = nullptr;
  ATTRACT_ASSIGN(tracks, ReadArray(json, "tracks", where));
  for (size_t i = 0; i < tracks->size(); ++i) {
    const std::string track_where = absl::StrFormat("%s track %zu", where, i);
    AttractTrack track;
    ATTRACT_ASSIGN(track, ParseTrack((*tracks)[i], track_where));
    if (ids.count(track.actor) == 0) {
      return FieldError(
          track_where,
          absl::StrFormat("names missing actor \"%s\"", track.actor));
    }
    scene.tracks.push_back(std::move(track));
  }
  return scene;
}

ordered_json PieceToJson(const AttractPosePiece& piece) {
  ordered_json json;
  json["oam"] = piece.oam;
  json["sheet"] = piece.sheet;
  json["tile"] = Hex2(piece.tile);
  json["x"] = piece.x;
  json["y"] = piece.y;
  json["size"] = piece.size;
  json["flip"] = Hex2(piece.flip);
  json["palette"] = piece.palette;
  if (!piece.kind.empty()) {
    json["kind"] = piece.kind;
  }
  if (piece.palette_half.has_value()) {
    json["palette_half"] = *piece.palette_half;
  }
  return json;
}

ordered_json SceneToJson(const AttractScene& scene) {
  ordered_json json;
  json["id"] = scene.id;
  json["scene_index"] = scene.scene_index;
  json["entrance"] = Hex2(scene.entrance);
  json["room"] = Hex2(scene.room);
  json["camera"] = ordered_json::object();
  json["camera"]["x"] = scene.camera_x;
  json["camera"]["y"] = scene.camera_y;
  json["frames"] = scene.frames;
  json["message"] = Hex4(scene.message);

  ordered_json graphics;
  if (scene.graphics.main_group.has_value()) {
    graphics["main_group"] = Hex2(*scene.graphics.main_group);
  }
  if (scene.graphics.sub_group.has_value()) {
    graphics["sub_group"] = Hex2(*scene.graphics.sub_group);
  }
  graphics["spriteset"] = Hex2(scene.graphics.spriteset);
  graphics["common_sprite_sheet"] = Hex2(scene.graphics.common_sprite_sheet);
  graphics["sprite_palettes"] = ordered_json::array();
  for (const int palette : scene.graphics.sprite_palettes) {
    graphics["sprite_palettes"].push_back(Hex2(palette));
  }
  graphics["actor_window_bytes"] = Hex4(scene.graphics.actor_window_bytes);
  graphics["palette_edits"] = ordered_json::array();
  for (const auto& edit : scene.graphics.palette_edits) {
    ordered_json edit_json;
    edit_json["cgram"] = Hex2(edit.cgram);
    edit_json["color"] = Hex4(edit.color);
    graphics["palette_edits"].push_back(std::move(edit_json));
  }
  json["graphics"] = std::move(graphics);

  json["actors"] = ordered_json::array();
  for (const auto& actor : scene.actors) {
    ordered_json actor_json;
    actor_json["id"] = actor.id;
    actor_json["pose"] = actor.pose;
    actor_json["x"] = actor.x;
    actor_json["y"] = actor.y;
    actor_json["shadow"] = actor.shadow;
    json["actors"].push_back(std::move(actor_json));
  }

  json["tracks"] = ordered_json::array();
  for (const auto& track : scene.tracks) {
    ordered_json track_json;
    track_json["actor"] = track.actor;
    if (track.always) {
      track_json["always"] = true;
    } else {
      track_json["start"] = track.start;
      track_json["end"] = track.end;
    }
    if (track.dx != 0) {
      track_json["dx"] = track.dx;
    }
    if (track.dy != 0) {
      track_json["dy"] = track.dy;
    }
    if (!track.pose.empty()) {
      track_json["pose"] = track.pose;
    }
    if (track.flags != 0) {
      track_json["flags"] = ordered_json::array();
      for (const auto& known : kAttractTrackFlagNames) {
        if ((track.flags & known.bit) != 0) {
          track_json["flags"].push_back(known.name);
        }
      }
    }
    if (track.shift.has_value()) {
      track_json["shift"] = *track.shift;
    }
    if (track.shadow.has_value()) {
      track_json["shadow"] = *track.shadow;
    }
    json["tracks"].push_back(std::move(track_json));
  }
  return json;
}

}  // namespace

int FindAttractPose(const AttractSceneSet& set, std::string_view name) {
  for (size_t i = 0; i < set.poses.size(); ++i) {
    if (set.poses[i].name == name) {
      return static_cast<int>(i);
    }
  }
  return -1;
}

int FindAttractScene(const AttractSceneSet& set, std::string_view id) {
  for (size_t i = 0; i < set.scenes.size(); ++i) {
    if (set.scenes[i].id == id) {
      return static_cast<int>(i);
    }
  }
  return -1;
}

int FindAttractActor(const AttractScene& scene, std::string_view id) {
  for (size_t i = 0; i < scene.actors.size(); ++i) {
    if (scene.actors[i].id == id) {
      return static_cast<int>(i);
    }
  }
  return -1;
}

absl::StatusOr<AttractSceneSet> ParseAttractScenes(std::string_view json) {
  const ordered_json root = ordered_json::parse(json, nullptr, false);
  if (root.is_discarded() || !root.is_object()) {
    return absl::InvalidArgumentError("attract scenes: not a JSON object");
  }
  if (!root.contains("version") || !root["version"].is_number_integer() ||
      root["version"].get<long long>() != 1) {
    return absl::InvalidArgumentError(
        "attract scenes: \"version\" must be the integer 1");
  }
  if (!root.contains("kind") || !root["kind"].is_string() ||
      root["kind"].get<std::string>() != "attract_scene_set") {
    return absl::InvalidArgumentError(
        "attract scenes: \"kind\" must be \"attract_scene_set\"");
  }
  const std::string where = "document";
  ATTRACT_CHECK(
      RejectUnknownKeys(root, where,
                        {"version", "kind", "name", "host", "actor_window",
                         "shadow_pose", "poses", "scenes"}));
  AttractSceneSet set;
  ATTRACT_ASSIGN(set.name, ReadString(root, "name", where, true));
  if (!ValidName(set.name)) {
    return FieldError(where, "\"name\" must use only letters, digits and _");
  }
  ATTRACT_ASSIGN(set.host, ReadString(root, "host", where, true));
  if (set.host != "attract" && set.host != "arrival" &&
      set.host != "gameplay") {
    return FieldError(where, "\"host\" must be attract, arrival or gameplay");
  }
  if (!root.contains("actor_window") || !root["actor_window"].is_object()) {
    return FieldError(where, "needs an \"actor_window\" object");
  }
  const ordered_json& window = root["actor_window"];
  const std::string window_where = "actor_window";
  ATTRACT_CHECK(
      RejectUnknownKeys(window, window_where, {"path", "sha256", "vram_word"}));
  ATTRACT_ASSIGN(set.actor_window_path,
                 ReadString(window, "path", window_where, true));
  ATTRACT_ASSIGN(set.actor_window_sha256,
                 ReadString(window, "sha256", window_where, false));
  ATTRACT_ASSIGN(set.actor_window_vram,
                 ReadInt(window, "vram_word", window_where, 0, 0x7FFF));
  ATTRACT_ASSIGN(set.shadow_pose,
                 ReadString(root, "shadow_pose", where, false));

  const ordered_json* poses = nullptr;
  ATTRACT_ASSIGN(poses, ReadArray(root, "poses", where));
  std::set<std::string> pose_names;
  for (size_t i = 0; i < poses->size(); ++i) {
    AttractPose pose;
    ATTRACT_ASSIGN(pose, ParsePose((*poses)[i], i));
    if (!pose_names.insert(pose.name).second) {
      return FieldError(where,
                        absl::StrFormat("repeats pose \"%s\"", pose.name));
    }
    set.poses.push_back(std::move(pose));
  }
  if (!set.shadow_pose.empty() && pose_names.count(set.shadow_pose) == 0) {
    return FieldError(where, absl::StrFormat("\"shadow_pose\" names missing "
                                             "pose \"%s\"",
                                             set.shadow_pose));
  }

  const ordered_json* scenes = nullptr;
  ATTRACT_ASSIGN(scenes, ReadArray(root, "scenes", where));
  std::set<std::string> scene_ids;
  std::set<int> scene_indexes;
  for (size_t i = 0; i < scenes->size(); ++i) {
    AttractScene scene;
    ATTRACT_ASSIGN(scene, ParseScene((*scenes)[i], i));
    const std::string scene_where = absl::StrFormat("scene \"%s\"", scene.id);
    if (!scene_ids.insert(scene.id).second) {
      return FieldError(where,
                        absl::StrFormat("repeats scene \"%s\"", scene.id));
    }
    if (!scene_indexes.insert(scene.scene_index).second) {
      return FieldError(
          scene_where,
          absl::StrFormat("repeats \"scene_index\" %d", scene.scene_index));
    }
    for (const auto& actor : scene.actors) {
      if (pose_names.count(actor.pose) == 0) {
        return FieldError(scene_where,
                          absl::StrFormat("actor \"%s\" names missing pose "
                                          "\"%s\"",
                                          actor.id, actor.pose));
      }
      if (actor.shadow && set.shadow_pose.empty()) {
        return FieldError(scene_where,
                          absl::StrFormat("actor \"%s\" has a shadow but the "
                                          "set has no \"shadow_pose\"",
                                          actor.id));
      }
    }
    for (size_t t = 0; t < scene.tracks.size(); ++t) {
      const auto& track = scene.tracks[t];
      if (!track.pose.empty() && pose_names.count(track.pose) == 0) {
        return FieldError(scene_where,
                          absl::StrFormat("track %zu names missing pose "
                                          "\"%s\"",
                                          t, track.pose));
      }
    }
    set.scenes.push_back(std::move(scene));
  }
  return set;
}

absl::StatusOr<std::string> SerializeAttractScenes(const AttractSceneSet& set) {
  ordered_json root;
  root["version"] = 1;
  root["kind"] = "attract_scene_set";
  root["name"] = set.name;
  root["host"] = set.host;
  root["actor_window"] = ordered_json::object();
  root["actor_window"]["path"] = set.actor_window_path;
  if (!set.actor_window_sha256.empty()) {
    root["actor_window"]["sha256"] = set.actor_window_sha256;
  }
  root["actor_window"]["vram_word"] = Hex4(set.actor_window_vram);
  if (!set.shadow_pose.empty()) {
    root["shadow_pose"] = set.shadow_pose;
  }
  root["poses"] = ordered_json::array();
  for (const auto& pose : set.poses) {
    ordered_json pose_json;
    pose_json["name"] = pose.name;
    pose_json["origin"] = ordered_json::array({pose.origin_x, pose.origin_y});
    if (!pose.pixel_sha256.empty()) {
      pose_json["pixel_sha256"] = pose.pixel_sha256;
    }
    pose_json["pieces"] = ordered_json::array();
    for (const auto& piece : pose.pieces) {
      pose_json["pieces"].push_back(PieceToJson(piece));
    }
    root["poses"].push_back(std::move(pose_json));
  }
  root["scenes"] = ordered_json::array();
  for (const auto& scene : set.scenes) {
    root["scenes"].push_back(SceneToJson(scene));
  }
  std::string text = root.dump(2) + "\n";
  // A set that would not parse back is a caller error; report it here, not
  // on the next load.
  auto check = ParseAttractScenes(text);
  if (!check.ok()) {
    return check.status();
  }
  return text;
}

#undef ATTRACT_ASSIGN
#undef ATTRACT_CHECK

}  // namespace yaze::zelda3
