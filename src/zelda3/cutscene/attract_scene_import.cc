#include "zelda3/cutscene/attract_scene_import.h"

#include <cctype>
#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "absl/strings/str_format.h"
#include "nlohmann/json.hpp"

namespace yaze::zelda3 {

namespace {

using ordered_json = nlohmann::ordered_json;

constexpr char kSetName[] = "AttractRoyal";
constexpr char kLoadRoutine[] = "AttractRoyal_LoadCard";
constexpr char kUploadRoutine[] = "AttractRoyal_UploadGfx";
constexpr char kActorWindowPath[] = "Dungeons/Data/attract_royal.4bpp";
constexpr char kShadowPose[] = "ground_shadow";
// The cast generator gives every actor a shadow except this pose.
constexpr char kNoShadowPose[] = "king";

absl::Status ImportError(const std::string& what) {
  return absl::InvalidArgumentError(
      absl::StrFormat("attract import: %s", what));
}

std::string Trim(std::string_view text) {
  size_t begin = 0;
  size_t end = text.size();
  while (begin < end && std::isspace(static_cast<unsigned char>(text[begin]))) {
    ++begin;
  }
  while (end > begin &&
         std::isspace(static_cast<unsigned char>(text[end - 1]))) {
    --end;
  }
  return std::string(text.substr(begin, end - begin));
}

std::vector<std::string> SplitLines(std::string_view text) {
  std::vector<std::string> lines;
  size_t begin = 0;
  while (begin <= text.size()) {
    size_t end = text.find('\n', begin);
    if (end == std::string_view::npos) {
      end = text.size();
    }
    std::string line(text.substr(begin, end - begin));
    if (!line.empty() && line.back() == '\r') {
      line.pop_back();
    }
    lines.push_back(std::move(line));
    begin = end + 1;
  }
  return lines;
}

std::string StripComment(const std::string& line) {
  const size_t comment = line.find(';');
  return comment == std::string::npos ? line : line.substr(0, comment);
}

// One assembler statement. Asar separates statements on a line with " : ".
struct Statement {
  std::string op;    // "LDA.b", "db", ".label", "org", ...
  std::string args;  // rest of the statement, trimmed
  int line = 0;      // 1-based source line
};

std::vector<Statement> StatementsOfLine(const std::string& raw, int line) {
  std::vector<Statement> out;
  const std::string text = StripComment(raw);
  size_t begin = 0;
  while (begin <= text.size()) {
    size_t end = text.find(" : ", begin);
    const bool last = end == std::string::npos;
    if (last) {
      end = text.size();
    }
    const std::string part = Trim(text.substr(begin, end - begin));
    if (!part.empty()) {
      Statement statement;
      statement.line = line;
      const size_t space = part.find_first_of(" \t");
      if (space == std::string::npos) {
        statement.op = part;
      } else {
        statement.op = part.substr(0, space);
        statement.args = Trim(part.substr(space));
      }
      out.push_back(std::move(statement));
    }
    if (last) {
      break;
    }
    begin = end + 3;
  }
  return out;
}

using Defines = std::map<std::string, int>;

std::optional<int> ParseNumber(const std::string& token,
                               const Defines& defines) {
  const std::string text = Trim(token);
  if (text.empty()) {
    return std::nullopt;
  }
  if (text[0] == '!') {
    const auto it = defines.find(text.substr(1));
    if (it == defines.end()) {
      return std::nullopt;
    }
    return it->second;
  }
  int base = 10;
  size_t begin = 0;
  if (text[0] == '$') {
    base = 16;
    begin = 1;
  }
  if (begin >= text.size()) {
    return std::nullopt;
  }
  long long value = 0;
  for (size_t i = begin; i < text.size(); ++i) {
    const unsigned char c = static_cast<unsigned char>(text[i]);
    int digit = -1;
    if (std::isdigit(c)) {
      digit = c - '0';
    } else if (base == 16 && std::isxdigit(c)) {
      digit = std::tolower(c) - 'a' + 10;
    }
    if (digit < 0) {
      return std::nullopt;
    }
    value = value * base + digit;
    if (value > 0xFFFFFF) {
      return std::nullopt;
    }
  }
  return static_cast<int>(value);
}

// "!Name = $1234" lines.
void CollectDefines(const std::vector<std::string>& lines, Defines* defines) {
  for (const std::string& raw : lines) {
    const std::string text = Trim(StripComment(raw));
    if (text.empty() || text[0] != '!') {
      continue;
    }
    const size_t equals = text.find('=');
    if (equals == std::string::npos) {
      continue;
    }
    const std::string name = Trim(text.substr(1, equals - 1));
    const auto value = ParseNumber(text.substr(equals + 1), *defines);
    if (!name.empty() && value.has_value()) {
      (*defines)[name] = *value;
    }
  }
}

// Statements between "Name:" + "{" and the closing "}" in column 0.
absl::StatusOr<std::vector<Statement>> RoutineBody(
    const std::vector<std::string>& lines, const std::string& name,
    const std::string& file) {
  const std::string header = name + ":";
  size_t i = 0;
  for (; i < lines.size(); ++i) {
    if (Trim(StripComment(lines[i])) == header) {
      break;
    }
  }
  if (i == lines.size()) {
    return ImportError(absl::StrFormat("%s has no routine %s", file, name));
  }
  ++i;
  if (i >= lines.size() || Trim(StripComment(lines[i])) != "{") {
    return ImportError(
        absl::StrFormat("%s: %s is not followed by a { block", file, name));
  }
  ++i;
  std::vector<Statement> body;
  for (; i < lines.size(); ++i) {
    if (!lines[i].empty() && lines[i][0] == '}') {
      return body;
    }
    for (auto& statement :
         StatementsOfLine(lines[i], static_cast<int>(i) + 1)) {
      body.push_back(std::move(statement));
    }
  }
  return ImportError(
      absl::StrFormat("%s: %s block has no closing }", file, name));
}

// What the routine walk learned.
struct Store {
  int address = 0;
  int value = 0;
  std::optional<int> card;  // attract scene number the store is limited to
  int line = 0;
};

struct RoutineFacts {
  std::vector<Store> stores;             // immediate stores, in source order
  std::map<int, std::string> table_for;  // destination address -> table label
  std::string entrance_table;            // table read before the room load
  std::map<std::string, std::vector<int>> tables;  // local label -> values
  std::vector<Store> x_loads;     // LDX immediates (address unused)
  std::optional<int> scene_base;  // SBC operand after LDA.b $23
  std::vector<std::string> unknown_conditions;
};

constexpr int kSceneNumberAddress = 0x23;

std::optional<int> ImmediateOperand(const std::string& args,
                                    const Defines& defines) {
  if (args.empty() || args[0] != '#') {
    return std::nullopt;
  }
  return ParseNumber(args.substr(1), defines);
}

std::optional<int> AddressOperand(const std::string& args,
                                  const Defines& defines) {
  if (args.empty() || args[0] != '$') {
    return std::nullopt;
  }
  return ParseNumber(args, defines);
}

std::string OpBase(const std::string& op) {
  const size_t dot = op.find('.');
  return dot == std::string::npos || dot == 0 ? op : op.substr(0, dot);
}

RoutineFacts WalkRoutine(const std::vector<Statement>& body,
                         const Defines& defines) {
  RoutineFacts facts;
  std::optional<int> a_value;
  bool a_is_scene = false;
  std::string a_table;
  std::optional<int> compare;
  std::optional<int> card;
  std::string card_label;
  std::string data_label;

  for (const Statement& statement : body) {
    const std::string base = OpBase(statement.op);
    if (statement.op.size() > 1 && statement.op[0] == '.' &&
        statement.args.empty()) {
      // A local label ends the branch that skipped to it and starts a table.
      if (statement.op == card_label) {
        card.reset();
        card_label.clear();
      }
      data_label = statement.op;
      continue;
    }
    if (base == "db" || base == "dw") {
      if (data_label.empty()) {
        continue;
      }
      size_t begin = 0;
      while (begin <= statement.args.size()) {
        size_t end = statement.args.find(',', begin);
        if (end == std::string::npos) {
          end = statement.args.size();
        }
        const auto value =
            ParseNumber(statement.args.substr(begin, end - begin), defines);
        facts.tables[data_label].push_back(value.value_or(-1));
        begin = end + 1;
      }
      continue;
    }
    if (base == "LDA") {
      a_value.reset();
      a_is_scene = false;
      a_table.clear();
      compare.reset();
      if (const auto immediate = ImmediateOperand(statement.args, defines)) {
        a_value = immediate;
      } else if (!statement.args.empty() && statement.args[0] == '.') {
        const size_t comma = statement.args.find(',');
        a_table = Trim(statement.args.substr(0, comma));
      } else if (AddressOperand(statement.args, defines) ==
                 kSceneNumberAddress) {
        a_is_scene = true;
      }
      continue;
    }
    if (base == "CMP") {
      compare.reset();
      if (a_is_scene) {
        compare = ImmediateOperand(statement.args, defines);
      }
      continue;
    }
    if (base == "BNE") {
      if (compare.has_value()) {
        card = compare;
        card_label = Trim(statement.args);
      } else {
        facts.unknown_conditions.push_back(
            absl::StrFormat("line %d: BNE %s", statement.line, statement.args));
      }
      compare.reset();
      continue;
    }
    if (base == "SBC") {
      if (a_is_scene && !facts.scene_base.has_value()) {
        facts.scene_base = ImmediateOperand(statement.args, defines);
      }
      a_is_scene = false;
      a_value.reset();
      continue;
    }
    if (base == "ASL" || base == "PLA" || base == "TXA" || base == "TYA" ||
        base == "ADC" || base == "AND" || base == "ORA" || base == "EOR") {
      a_is_scene = false;
      a_value.reset();
      a_table.clear();
      continue;
    }
    if (base == "LDX") {
      if (const auto immediate = ImmediateOperand(statement.args, defines)) {
        facts.x_loads.push_back({.address = 0,
                                 .value = *immediate,
                                 .card = card,
                                 .line = statement.line});
      }
      continue;
    }
    if (base == "STA" || base == "STZ") {
      const auto address = AddressOperand(statement.args, defines);
      if (!address.has_value()) {
        continue;
      }
      if (base == "STZ") {
        facts.stores.push_back({.address = *address,
                                .value = 0,
                                .card = card,
                                .line = statement.line});
      } else if (a_value.has_value()) {
        facts.stores.push_back({.address = *address,
                                .value = *a_value,
                                .card = card,
                                .line = statement.line});
      } else if (!a_table.empty()) {
        facts.table_for[*address] = a_table;
      }
      continue;
    }
    if (base == "JSL" && !a_table.empty() &&
        statement.args == "Underworld_LoadAndDrawEntranceRoom") {
      facts.entrance_table = a_table;
      continue;
    }
  }
  return facts;
}

// Addresses the card loader always sets the same way. They are engine setup,
// not card data, so the import reports them once instead of per address.
bool IsFixedSetupAddress(int address) {
  static const std::set<int> kFixed = {
      0x13,   0x2100, 0x420C, 0x9B,   0x99,   0x9A,   0x94,   0x2105, 0x2107,
      0x2108, 0x2109, 0x210B, 0x210C, 0x0AA9, 0x1CD8, 0x50,   0x51,   0x52,
      0x5E,   0x5F,   0x25,   0xE2,   0x011E, 0x0120, 0xE8,   0x0122, 0x0124,
      0x2115, 0x4305, 0x4300, 0x4302, 0x4304, 0x420B, 0x2116, 0x1CF1,
  };
  return kFixed.count(address) != 0;
}

std::string CardText(const std::optional<int>& card) {
  return card.has_value() ? absl::StrFormat("only when $23 == $%02X", *card)
                          : std::string("for every card");
}

absl::StatusOr<int> JsonInt(const ordered_json& value,
                            const std::string& where) {
  if (value.is_number_integer()) {
    return value.get<int>();
  }
  if (value.is_string()) {
    std::string text = value.get<std::string>();
    if (!text.empty() && text[0] == '$') {
      text = "0x" + text.substr(1);
    }
    size_t used = 0;
    long long parsed = 0;
    try {
      parsed = std::stoll(text, &used, 0);
    } catch (const std::exception&) {
      used = 0;
    }
    if (!text.empty() && used == text.size()) {
      return static_cast<int>(parsed);
    }
  }
  return ImportError(absl::StrFormat("cast JSON %s is not a number", where));
}

struct CastActor {
  std::string pose;
  int x = 0;
  int y = 0;
  std::string given_id;
  std::string id;  // id written to the document
};

// Same rule as generate_attract_cast.py resolve_actor(): an integer indexes
// the actor list; a string matches one actor id, else one actor pose.
absl::StatusOr<size_t> ResolveActor(const ordered_json& ref,
                                    const std::vector<CastActor>& actors,
                                    const std::string& where) {
  if (ref.is_number_integer()) {
    const long long index = ref.get<long long>();
    if (index < 0 || index >= static_cast<long long>(actors.size())) {
      return ImportError(
          absl::StrFormat("%s actor index %d is out of range", where, index));
    }
    return static_cast<size_t>(index);
  }
  if (!ref.is_string()) {
    return ImportError(
        absl::StrFormat("%s \"actor\" must be an index or a name", where));
  }
  const std::string name = ref.get<std::string>();
  std::vector<size_t> matches;
  for (size_t i = 0; i < actors.size(); ++i) {
    if (actors[i].given_id == name) {
      matches.push_back(i);
    }
  }
  if (matches.empty()) {
    for (size_t i = 0; i < actors.size(); ++i) {
      if (actors[i].pose == name) {
        matches.push_back(i);
      }
    }
  }
  if (matches.size() != 1) {
    return ImportError(absl::StrFormat("%s actor \"%s\" matches %d actors",
                                       where, name, matches.size()));
  }
  return matches[0];
}

void AddNote(AttractImportResult* result, AttractImportNoteKind kind,
             std::string text) {
  result->notes.push_back({.kind = kind, .text = std::move(text)});
}

}  // namespace

const char* AttractImportNoteKindName(AttractImportNoteKind kind) {
  switch (kind) {
    case AttractImportNoteKind::kFromCode:
      return "from_code";
    case AttractImportNoteKind::kNotImported:
      return "not_imported";
    case AttractImportNoteKind::kMismatch:
      return "mismatch";
  }
  return "unknown";
}

absl::StatusOr<AttractImportResult> ImportAttractScenes(
    const AttractImportSources& sources) {
  AttractImportResult result;
  AttractSceneSet& set = result.set;
  set.name = kSetName;
  set.host = "attract";
  set.actor_window_path = kActorWindowPath;

  // --- Assembler sources -------------------------------------------------
  const std::vector<std::string> royal_lines =
      SplitLines(sources.royal_scenes_asm);
  const std::vector<std::string> attract_lines =
      SplitLines(sources.attract_scenes_asm);
  Defines defines;
  CollectDefines(attract_lines, &defines);
  CollectDefines(royal_lines, &defines);

  auto load_body =
      RoutineBody(royal_lines, kLoadRoutine, "attract_royal_scenes.asm");
  if (!load_body.ok()) {
    return load_body.status();
  }
  auto upload_body =
      RoutineBody(royal_lines, kUploadRoutine, "attract_royal_scenes.asm");
  if (!upload_body.ok()) {
    return upload_body.status();
  }
  const RoutineFacts load = WalkRoutine(*load_body, defines);
  const RoutineFacts upload = WalkRoutine(*upload_body, defines);

  const auto table =
      [&](const std::string& label,
          const char* purpose) -> absl::StatusOr<std::vector<int>> {
    const auto it = load.tables.find(label);
    if (label.empty() || it == load.tables.end() || it->second.empty()) {
      return ImportError(absl::StrFormat("%s has no table for the card %s",
                                         kLoadRoutine, purpose));
    }
    for (const int value : it->second) {
      if (value < 0) {
        return ImportError(absl::StrFormat(
            "%s table %s has a value that is not a number or a known define",
            kLoadRoutine, label));
      }
    }
    return it->second;
  };
  const auto table_label = [&](int address) {
    const auto it = load.table_for.find(address);
    return it == load.table_for.end() ? std::string() : it->second;
  };

  auto entrances = table(load.entrance_table, "entrance");
  if (!entrances.ok()) {
    return entrances.status();
  }
  auto camera_ys = table(table_label(0xE6), "camera Y ($E6)");
  if (!camera_ys.ok()) {
    return camera_ys.status();
  }
  auto frames = table(table_label(0x64), "length ($64)");
  if (!frames.ok()) {
    return frames.status();
  }
  auto messages = table(table_label(0x1CF0), "narration message ($1CF0)");
  if (!messages.ok()) {
    return messages.status();
  }
  const size_t card_count = entrances->size();
  if (camera_ys->size() != card_count || frames->size() != card_count ||
      messages->size() != card_count) {
    return ImportError(absl::StrFormat(
        "%s tables have different lengths (entrance %d, camera_y %d, frames "
        "%d, message %d)",
        kLoadRoutine, card_count, camera_ys->size(), frames->size(),
        messages->size()));
  }

  int scene_base = 2;
  if (load.scene_base.has_value()) {
    scene_base = *load.scene_base;
  } else {
    AddNote(&result, AttractImportNoteKind::kNotImported,
            absl::StrFormat("%s does not subtract a first scene number from "
                            "$23; the document assumes 2.",
                            kLoadRoutine));
  }

  // --- Cast JSON -----------------------------------------------------------
  const ordered_json cast =
      ordered_json::parse(sources.cast_json, nullptr, false);
  if (cast.is_discarded() || !cast.is_object()) {
    return ImportError("cast JSON is not a JSON object");
  }
  if (!cast.contains("schema") || !cast["schema"].is_number_integer() ||
      cast["schema"].get<int>() != 1) {
    return ImportError("cast JSON \"schema\" must be 1");
  }
  if (!cast.contains("poses") || !cast["poses"].is_object() ||
      !cast.contains("scenes") || !cast["scenes"].is_array()) {
    return ImportError("cast JSON needs \"poses\" and \"scenes\"");
  }
  if (cast.contains("actorWindowSha256") &&
      cast["actorWindowSha256"].is_string()) {
    set.actor_window_sha256 = cast["actorWindowSha256"].get<std::string>();
  }

  for (auto it = cast["poses"].begin(); it != cast["poses"].end(); ++it) {
    const std::string where = absl::StrFormat("pose \"%s\"", it.key());
    const ordered_json& pose_json = it.value();
    AttractPose pose;
    pose.name = it.key();
    if (!pose_json.is_object() || !pose_json.contains("origin") ||
        !pose_json["origin"].is_array() || pose_json["origin"].size() != 2 ||
        !pose_json.contains("pieces") || !pose_json["pieces"].is_array()) {
      return ImportError(absl::StrFormat(
          "cast JSON %s needs \"origin\" and \"pieces\"", where));
    }
    auto origin_x = JsonInt(pose_json["origin"][0], where + " origin");
    auto origin_y = JsonInt(pose_json["origin"][1], where + " origin");
    if (!origin_x.ok())
      return origin_x.status();
    if (!origin_y.ok())
      return origin_y.status();
    pose.origin_x = *origin_x;
    pose.origin_y = *origin_y;
    if (pose_json.contains("indexedPixelSha256") &&
        pose_json["indexedPixelSha256"].is_string()) {
      pose.pixel_sha256 = pose_json["indexedPixelSha256"].get<std::string>();
    }
    for (const auto& piece_json : pose_json["pieces"]) {
      AttractPosePiece piece;
      const struct {
        const char* key;
        int* target;
      } fields[] = {
          {"oam", &piece.oam},
          {"char", &piece.tile},
          {"x", &piece.x},
          {"y", &piece.y},
          {"size", &piece.size},
          {"flip", &piece.flip},
          {"palette", &piece.palette},
      };
      for (const auto& field : fields) {
        if (!piece_json.is_object() || !piece_json.contains(field.key)) {
          return ImportError(absl::StrFormat(
              "cast JSON %s has a piece without \"%s\"", where, field.key));
        }
        auto value = JsonInt(piece_json[field.key],
                             absl::StrFormat("%s %s", where, field.key));
        if (!value.ok())
          return value.status();
        *field.target = *value;
      }
      if (!piece_json.contains("sheet") || !piece_json["sheet"].is_string()) {
        return ImportError(absl::StrFormat(
            "cast JSON %s has a piece without \"sheet\"", where));
      }
      piece.sheet = piece_json["sheet"].get<std::string>();
      if (piece_json.contains("kind") && piece_json["kind"].is_string()) {
        piece.kind = piece_json["kind"].get<std::string>();
      }
      if (piece_json.contains("paletteHalf")) {
        auto half = JsonInt(piece_json["paletteHalf"], where + " paletteHalf");
        if (!half.ok())
          return half.status();
        piece.palette_half = *half;
      }
      pose.pieces.push_back(std::move(piece));
    }
    set.poses.push_back(std::move(pose));
  }
  if (FindAttractPose(set, kShadowPose) >= 0) {
    set.shadow_pose = kShadowPose;
  }

  if (cast["scenes"].size() != card_count) {
    return ImportError(
        absl::StrFormat("cast JSON has %d scenes but %s has %d cards",
                        cast["scenes"].size(), kLoadRoutine, card_count));
  }

  // --- Values shared by every card, read from the routine ------------------
  std::optional<int> camera_x;
  std::optional<int> message_high;
  for (const Store& store : load.stores) {
    if (store.card.has_value()) {
      continue;
    }
    if (store.address == 0xE0) {
      camera_x = store.value;
    } else if (store.address == 0x1CF1) {
      message_high = store.value;
    }
  }
  if (!camera_x.has_value()) {
    return ImportError(absl::StrFormat(
        "%s does not store an immediate camera X to $E0", kLoadRoutine));
  }
  if (!message_high.has_value()) {
    AddNote(&result, AttractImportNoteKind::kNotImported,
            absl::StrFormat("%s does not store a message high byte to $1CF1; "
                            "the document assumes 0.",
                            kLoadRoutine));
  }
  std::optional<int> vram_word;
  for (const Store& store : upload.stores) {
    if (store.address == 0x2116 && !store.card.has_value()) {
      vram_word = store.value;
    }
  }
  if (vram_word.has_value()) {
    set.actor_window_vram = *vram_word;
  } else {
    AddNote(&result, AttractImportNoteKind::kNotImported,
            absl::StrFormat("%s does not store an immediate VRAM address to "
                            "$2116; the document assumes $5000.",
                            kUploadRoutine));
  }

  // --- Scenes ---------------------------------------------------------------
  for (size_t index = 0; index < card_count; ++index) {
    const ordered_json& scene_json = cast["scenes"][index];
    AttractScene scene;
    if (!scene_json.is_object() || !scene_json.contains("id") ||
        !scene_json["id"].is_string()) {
      return ImportError(
          absl::StrFormat("cast JSON scene %d has no \"id\"", index));
    }
    scene.id = scene_json["id"].get<std::string>();
    const std::string where = absl::StrFormat("scene \"%s\"", scene.id);
    scene.scene_index = scene_base + static_cast<int>(index);
    scene.entrance = (*entrances)[index];
    scene.camera_x = *camera_x;
    scene.camera_y = (*camera_ys)[index];
    scene.frames = (*frames)[index];
    scene.message =
        (message_high.value_or(0) << 8) | ((*messages)[index] & 0xFF);
    if (!scene_json.contains("room")) {
      return ImportError(
          absl::StrFormat("cast JSON %s has no \"room\"", where));
    }
    auto room = JsonInt(scene_json["room"], where + " room");
    if (!room.ok())
      return room.status();
    scene.room = *room;

    if (scene_json.contains("camera") && scene_json["camera"].is_array() &&
        scene_json["camera"].size() == 4) {
      int camera[4] = {0, 0, 0, 0};
      for (size_t i = 0; i < 4; ++i) {
        auto value = JsonInt(scene_json["camera"][i], where + " camera");
        if (!value.ok())
          return value.status();
        camera[i] = *value;
      }
      if (camera[0] != scene.camera_x || camera[1] != scene.camera_y) {
        AddNote(&result, AttractImportNoteKind::kMismatch,
                absl::StrFormat(
                    "%s: cast JSON camera is (%d, %d) but %s scrolls to "
                    "(%d, %d). The document uses the routine's values, which "
                    "the game uses; the cast generator still subtracts the "
                    "JSON camera.",
                    where, camera[0], camera[1], kLoadRoutine, scene.camera_x,
                    scene.camera_y));
      }
      if (camera[2] != kAttractViewportWidth ||
          camera[3] != kAttractViewportHeight) {
        AddNote(&result, AttractImportNoteKind::kMismatch,
                absl::StrFormat("%s: cast JSON camera size is %dx%d; the "
                                "document always uses %dx%d.",
                                where, camera[2], camera[3],
                                kAttractViewportWidth, kAttractViewportHeight));
      }
    } else {
      return ImportError(absl::StrFormat(
          "cast JSON %s needs a \"camera\" array of [x, y, w, h]", where));
    }

    // Graphics: defaults stored for every card, then this card's special
    // cases.
    AttractSceneGraphics& graphics = scene.graphics;
    for (const Store& store : load.stores) {
      if (store.card.has_value() && *store.card != scene.scene_index) {
        continue;
      }
      switch (store.address) {
        case 0x0AA1:
          graphics.main_group = store.value;
          break;
        case 0x0AA2:
          graphics.sub_group = store.value;
          break;
        case 0x0AA3:
          graphics.spriteset = store.value;
          break;
        case 0x0AA4:
          graphics.common_sprite_sheet = store.value;
          break;
        case 0x0AAC:
          graphics.sprite_palettes[0] = store.value;
          break;
        case 0x0AAD:
          graphics.sprite_palettes[1] = store.value;
          break;
        case 0x0AAE:
          graphics.sprite_palettes[2] = store.value;
          break;
        default:
          if (store.address >= 0x7EC500 && store.address < 0x7EC700 &&
              (store.address & 1) == 0) {
            const int cgram = (store.address - 0x7EC500) / 2;
            bool replaced = false;
            for (auto& edit : graphics.palette_edits) {
              if (edit.cgram == cgram) {
                edit.color = store.value;
                replaced = true;
              }
            }
            if (!replaced) {
              graphics.palette_edits.push_back(
                  {.cgram = cgram, .color = store.value});
            }
          }
          break;
      }
    }
    for (const Store& load_x : upload.x_loads) {
      if (!load_x.card.has_value() || *load_x.card == scene.scene_index) {
        graphics.actor_window_bytes = load_x.value << 8;
      }
    }

    // Actors.
    if (!scene_json.contains("actors") || !scene_json["actors"].is_array()) {
      return ImportError(
          absl::StrFormat("cast JSON %s has no \"actors\"", where));
    }
    std::vector<CastActor> actors;
    for (const auto& actor_json : scene_json["actors"]) {
      if (!actor_json.is_array() ||
          (actor_json.size() != 3 && actor_json.size() != 4) ||
          !actor_json[0].is_string()) {
        return ImportError(absl::StrFormat(
            "cast JSON %s has an actor that is not [pose, x, y] or "
            "[pose, x, y, id]",
            where));
      }
      CastActor actor;
      actor.pose = actor_json[0].get<std::string>();
      auto x = JsonInt(actor_json[1], where + " actor x");
      auto y = JsonInt(actor_json[2], where + " actor y");
      if (!x.ok())
        return x.status();
      if (!y.ok())
        return y.status();
      actor.x = *x;
      actor.y = *y;
      if (actor_json.size() == 4) {
        if (!actor_json[3].is_string()) {
          return ImportError(
              absl::StrFormat("cast JSON %s has a non-text actor id", where));
        }
        actor.given_id = actor_json[3].get<std::string>();
      }
      if (FindAttractPose(set, actor.pose) < 0) {
        return ImportError(absl::StrFormat(
            "cast JSON %s actor names missing pose \"%s\"", where, actor.pose));
      }
      actors.push_back(std::move(actor));
    }
    // Document ids: the given id; else the pose name when no other actor
    // could be meant by it; else pose_N.
    std::set<std::string> used;
    for (const CastActor& actor : actors) {
      if (!actor.given_id.empty()) {
        used.insert(actor.given_id);
      }
    }
    for (size_t i = 0; i < actors.size(); ++i) {
      CastActor& actor = actors[i];
      if (!actor.given_id.empty()) {
        actor.id = actor.given_id;
        continue;
      }
      std::string candidate = actor.pose;
      for (int suffix = 2; used.count(candidate) != 0; ++suffix) {
        candidate = absl::StrFormat("%s_%d", actor.pose, suffix);
      }
      used.insert(candidate);
      actor.id = candidate;
    }
    bool any_shadow_rule = false;
    for (const CastActor& actor : actors) {
      AttractActor doc_actor;
      doc_actor.id = actor.id;
      doc_actor.pose = actor.pose;
      doc_actor.x = actor.x;
      doc_actor.y = actor.y;
      doc_actor.shadow =
          !set.shadow_pose.empty() && actor.pose != kNoShadowPose;
      any_shadow_rule = any_shadow_rule || !doc_actor.shadow;
      scene.actors.push_back(std::move(doc_actor));
    }
    if (any_shadow_rule) {
      AddNote(&result, AttractImportNoteKind::kFromCode,
              absl::StrFormat(
                  "%s: generate_attract_cast.py skips the shadow for pose "
                  "\"%s\"; the document stores \"shadow\": false on that "
                  "actor.",
                  where, kNoShadowPose));
    }

    // Tracks.
    if (!scene_json.contains("tracks") || !scene_json["tracks"].is_array()) {
      return ImportError(
          absl::StrFormat("cast JSON %s has no \"tracks\" list", where));
    }
    size_t track_index = 0;
    for (const auto& track_json : scene_json["tracks"]) {
      const std::string track_where =
          absl::StrFormat("%s track %d", where, track_index++);
      if (!track_json.is_object() || !track_json.contains("actor") ||
          !track_json.contains("t_start") || !track_json.contains("t_end")) {
        return ImportError(absl::StrFormat(
            "cast JSON %s needs \"actor\", \"t_start\" and \"t_end\"",
            track_where));
      }
      auto actor_index = ResolveActor(track_json["actor"], actors, track_where);
      if (!actor_index.ok())
        return actor_index.status();
      auto t_start = JsonInt(track_json["t_start"], track_where + " t_start");
      auto t_end = JsonInt(track_json["t_end"], track_where + " t_end");
      if (!t_start.ok())
        return t_start.status();
      if (!t_end.ok())
        return t_end.status();
      if (*t_start < 0 || *t_start > 0xFFFF || *t_end < 0 || *t_end > 0xFFFF ||
          *t_end > *t_start) {
        return ImportError(absl::StrFormat(
            "cast JSON %s timers must be 0-0xFFFF with t_end <= t_start",
            track_where));
      }
      AttractTrack track;
      track.actor = actors[*actor_index].id;
      if (*t_start == 0xFFFF && *t_end == 0xFFFF) {
        track.always = true;
      } else {
        track.start = scene.frames - *t_start;
        track.end = scene.frames - *t_end;
      }
      if (track_json.contains("dx")) {
        auto dx = JsonInt(track_json["dx"], track_where + " dx");
        if (!dx.ok())
          return dx.status();
        track.dx = *dx;
      }
      if (track_json.contains("dy")) {
        auto dy = JsonInt(track_json["dy"], track_where + " dy");
        if (!dy.ok())
          return dy.status();
        track.dy = *dy;
      }
      if (track_json.contains("pose_end") &&
          !track_json["pose_end"].is_null()) {
        if (!track_json["pose_end"].is_string()) {
          return ImportError(absl::StrFormat(
              "cast JSON %s \"pose_end\" must be a pose name", track_where));
        }
        track.pose = track_json["pose_end"].get<std::string>();
      }
      if (track_json.contains("flags")) {
        if (!track_json["flags"].is_array()) {
          return ImportError(absl::StrFormat(
              "cast JSON %s \"flags\" must be a list", track_where));
        }
        for (const auto& flag_json : track_json["flags"]) {
          const std::string flag =
              flag_json.is_string() ? flag_json.get<std::string>() : "";
          bool found = false;
          for (const auto& known : kAttractTrackFlagNames) {
            if (flag == known.name) {
              track.flags |= known.bit;
              found = true;
            }
          }
          if (!found) {
            return ImportError(absl::StrFormat(
                "cast JSON %s has unknown flag \"%s\"", track_where, flag));
          }
        }
      }
      if (track_json.contains("shift") && !track_json["shift"].is_null()) {
        auto shift = JsonInt(track_json["shift"], track_where + " shift");
        if (!shift.ok())
          return shift.status();
        track.shift = *shift;
      }
      if (track_json.contains("shadow") && !track_json["shadow"].is_null()) {
        if (!track_json["shadow"].is_boolean()) {
          return ImportError(absl::StrFormat(
              "cast JSON %s \"shadow\" must be true or false", track_where));
        }
        track.shadow = track_json["shadow"].get<bool>();
      }
      scene.tracks.push_back(std::move(track));
    }
    set.scenes.push_back(std::move(scene));
  }

  // --- Report -----------------------------------------------------------------
  AddNote(&result, AttractImportNoteKind::kFromCode,
          absl::StrFormat(
              "Entrance, camera Y, length and narration message came from the "
              "four tables at the end of %s (%s, %s, %s, %s); camera X came "
              "from its immediate store to $E0.",
              kLoadRoutine, load.entrance_table, table_label(0xE6),
              table_label(0x64), table_label(0x1CF0)));
  for (const Store& store : load.stores) {
    const bool graphics_address =
        (store.address >= 0x0AA1 && store.address <= 0x0AA4) ||
        (store.address >= 0x0AAC && store.address <= 0x0AAE) ||
        (store.address >= 0x7EC500 && store.address < 0x7EC700);
    if (graphics_address && store.card.has_value()) {
      AddNote(&result, AttractImportNoteKind::kFromCode,
              absl::StrFormat("%s line %d: store of $%02X to $%04X %s is now "
                              "that card's graphics data.",
                              kLoadRoutine, store.line, store.value,
                              store.address, CardText(store.card)));
    } else if (!graphics_address && store.address != 0xE0 &&
               !IsFixedSetupAddress(store.address)) {
      AddNote(&result, AttractImportNoteKind::kNotImported,
              absl::StrFormat("%s line %d: store of $%02X to $%04X %s has no "
                              "document field.",
                              kLoadRoutine, store.line, store.value,
                              store.address, CardText(store.card)));
    } else if (!graphics_address && store.card.has_value()) {
      AddNote(&result, AttractImportNoteKind::kNotImported,
              absl::StrFormat("%s line %d: engine setup store to $%04X is "
                              "limited to one card (%s) and has no document "
                              "field.",
                              kLoadRoutine, store.line, store.address,
                              CardText(store.card)));
    }
  }
  for (const Store& load_x : upload.x_loads) {
    if (load_x.card.has_value()) {
      AddNote(&result, AttractImportNoteKind::kFromCode,
              absl::StrFormat("%s line %d: upload of $%02X00 bytes %s is now "
                              "that card's \"actor_window_bytes\".",
                              kUploadRoutine, load_x.line, load_x.value,
                              CardText(load_x.card)));
    }
  }
  for (const std::string& condition : load.unknown_conditions) {
    AddNote(&result, AttractImportNoteKind::kNotImported,
            absl::StrFormat("%s has a branch the importer does not "
                            "understand (%s); stores after it were read as "
                            "unconditional.",
                            kLoadRoutine, condition));
  }
  for (const std::string& condition : upload.unknown_conditions) {
    AddNote(&result, AttractImportNoteKind::kNotImported,
            absl::StrFormat("%s has a branch the importer does not "
                            "understand (%s).",
                            kUploadRoutine, condition));
  }

  AddNote(&result, AttractImportNoteKind::kNotImported,
          absl::StrFormat(
              "Fixed engine setup in %s stays code: forced blank and fade "
              "state ($13, $2100), HDMA off ($420C, $9B), BG mode and tilemap "
              "bases ($2105, $2107-$210C, $94), $0AA9, text state ($1CD8, "
              "$1CF1), scratch ($50-$52, $5E, $5F, $25) and the saved Link "
              "position ($20, $22).",
              kLoadRoutine));
  AddNote(&result, AttractImportNoteKind::kNotImported,
          "Fade-in and fade-out timing and the narration text routine live "
          "in AttractRoyal_DrawCard; the document holds only the card length "
          "and the message ID.");
  AddNote(&result, AttractImportNoteKind::kNotImported,
          "The hook vectors that route attract scenes to the card routines "
          "(org $0CEEF0 and org $0CF120) fix how many cards exist and which "
          "scene numbers they use.");
  AddNote(&result, AttractImportNoteKind::kNotImported,
          "Narration text is not part of the document; a card stores a "
          "message ID.");

  // Other attract scenes are data words patched into vanilla code.
  for (size_t i = 0; i < attract_lines.size(); ++i) {
    const std::string& raw = attract_lines[i];
    const size_t hook = raw.find("@hook");
    if (hook == std::string::npos ||
        raw.find("kind=data") == std::string::npos) {
      continue;
    }
    const auto statements = StatementsOfLine(raw, static_cast<int>(i) + 1);
    std::string org;
    std::string word;
    for (const Statement& statement : statements) {
      if (statement.op == "org") {
        org = statement.args;
      } else if (statement.op == "dw" || statement.op == "db") {
        word = statement.args;
      }
    }
    std::string name;
    const size_t name_at = raw.find("name=", hook);
    if (name_at != std::string::npos) {
      const size_t end = raw.find_first_of(" \t", name_at);
      name = raw.substr(name_at + 5, end == std::string::npos
                                         ? std::string::npos
                                         : end - (name_at + 5));
    }
    if (!org.empty() && !word.empty()) {
      AddNote(
          &result, AttractImportNoteKind::kNotImported,
          absl::StrFormat("attract_scenes.asm line %d: %s = %s at %s "
                          "belongs to a scene that is not a room card "
                          "(storybook or world map).",
                          i + 1, name.empty() ? "data word" : name, word, org));
    }
  }
  for (const std::string& raw : royal_lines) {
    if (Trim(StripComment(raw)) == "AttractMap_Keyframes:") {
      AddNote(&result, AttractImportNoteKind::kNotImported,
              "AttractMap_Keyframes and AttractMap_Pan (world map pan) are a "
              "Mode 7 scene, not a room card.");
      break;
    }
  }
  for (const char* key : {"scope", "sourceROM"}) {
    if (cast.contains(key)) {
      AddNote(&result, AttractImportNoteKind::kNotImported,
              absl::StrFormat("Cast JSON \"%s\" is provenance text and is "
                              "not carried into the document.",
                              key));
    }
  }

  // The document must be valid before anyone edits it.
  auto text = SerializeAttractScenes(set);
  if (!text.ok()) {
    return text.status();
  }
  return result;
}

}  // namespace yaze::zelda3
