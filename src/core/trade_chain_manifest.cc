#include "core/trade_chain_manifest.h"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <iterator>
#include <limits>
#include <set>
#include <string>
#include <utility>

#include "absl/strings/str_format.h"
#include "core/project.h"
#include "core/source_artifact_publisher.h"
#include "nlohmann/json.hpp"
#include "util/hex.h"
#include "util/macro.h"

namespace yaze::core {
namespace {

namespace fs = std::filesystem;
using Json = nlohmann::json;

constexpr uint64_t kMaxManifestBytes = 4 * 1024 * 1024;

absl::Status BadManifest(const std::string& message) {
  return absl::InvalidArgumentError("Trade chain manifest: " + message);
}

absl::StatusOr<fs::path> ResolveCodeRoot(const project::YazeProject& project) {
  if (project.code_folder.empty()) {
    return absl::NotFoundError("Project has no code_folder configured");
  }
  std::error_code ec;
  const fs::path raw = project.GetAbsolutePath(project.code_folder);
  const fs::path canonical = fs::canonical(raw, ec);
  if (ec || !fs::is_directory(canonical, ec)) {
    return absl::NotFoundError("Project code_folder is unavailable: " +
                               raw.string());
  }
  return canonical;
}

absl::StatusOr<std::string> ReadTextFile(const fs::path& path) {
  std::error_code ec;
  if (!fs::is_regular_file(path, ec) || ec) {
    return absl::NotFoundError("Trade chain manifest file not found: " +
                               path.string());
  }
  const auto size = fs::file_size(path, ec);
  if (ec || size > kMaxManifestBytes) {
    return absl::ResourceExhaustedError(
        "Trade chain manifest is unreadable or exceeds 4 MiB: " +
        path.string());
  }
  std::ifstream input(path, std::ios::binary);
  if (!input) {
    return absl::PermissionDeniedError("Cannot open trade chain manifest: " +
                                       path.string());
  }
  std::string content{std::istreambuf_iterator<char>(input), {}};
  if (input.bad()) {
    return absl::DataLossError("Incomplete read of trade chain manifest: " +
                               path.string());
  }
  return content;
}

bool ContainsNul(std::string_view text) {
  return text.find('\0') != std::string_view::npos;
}

absl::StatusOr<int> ParseStrictIntField(const Json& value,
                                        const char* field_name,
                                        bool allow_hex_string = false) {
  if (value.is_number_integer() && !value.is_boolean()) {
    const int64_t raw = value.get<int64_t>();
    if (raw < std::numeric_limits<int>::min() ||
        raw > std::numeric_limits<int>::max()) {
      return BadManifest(std::string(field_name) + " integer out of range");
    }
    return static_cast<int>(raw);
  }
  if (allow_hex_string && value.is_string()) {
    const std::string raw = value.get<std::string>();
    if (raw == "-1") {
      return -1;
    }
    int parsed = 0;
    if (util::ParseHexString(raw, &parsed)) {
      return parsed;
    }
  }
  return BadManifest(std::string(field_name) + " must be an integer");
}

absl::StatusOr<uint32_t> ParseStrictAddressField(const Json& value,
                                                 const char* field_name) {
  if (value.is_number_integer() && !value.is_boolean()) {
    const int64_t raw = value.get<int64_t>();
    if (raw < 0 ||
        raw > static_cast<int64_t>(TradeChainManifest::kMaxSaveAddress)) {
      return BadManifest(std::string(field_name) +
                         " address out of 24-bit range");
    }
    return static_cast<uint32_t>(raw);
  }
  if (value.is_string()) {
    uint32_t parsed = 0;
    if (!util::ParseHexString(value.get<std::string>(), &parsed) ||
        parsed > TradeChainManifest::kMaxSaveAddress) {
      return BadManifest(std::string(field_name) +
                         " hex address is invalid or out of range");
    }
    return parsed;
  }
  return BadManifest(std::string(field_name) +
                     " must be an integer or hex string");
}

absl::Status ValidateStepFields(const TradeChainDefinition& chain,
                                const TradeChainStep& step, size_t pos,
                                int* prev_step_index,
                                const std::string& code_root) {
  if (step.step_index < 0 || step.step_index > chain.max_steps) {
    return BadManifest(absl::StrFormat(
        "chain '%s' step #%zu has out-of-range step_index %d (expected 0..%d)",
        chain.id, pos, step.step_index, chain.max_steps));
  }
  if (pos > 0 && step.step_index <= *prev_step_index) {
    return BadManifest(absl::StrFormat(
        "chain '%s' step_index must be strictly monotonic and unique "
        "(step #%zu has %d after %d)",
        chain.id, pos, step.step_index, *prev_step_index));
  }
  *prev_step_index = step.step_index;

  if (step.label.empty() || ContainsNul(step.label)) {
    return BadManifest(
        absl::StrFormat("chain '%s' step %d requires a non-empty label",
                        chain.id, step.step_index));
  }
  if (!step.icon_asset_id.empty() && !IsSafeTradeChainId(step.icon_asset_id)) {
    return BadManifest(
        absl::StrFormat("chain '%s' step %d has invalid icon_asset_id '%s'",
                        chain.id, step.step_index, step.icon_asset_id));
  }
  if (!step.icon_source.empty()) {
    RETURN_IF_ERROR(
        ValidateTradeChainRelativePath(step.icon_source, "icon_source"));
    if (!code_root.empty()) {
      RETURN_IF_ERROR(
          ResolveTradeChainAssetPath(fs::path(code_root), step.icon_source)
              .status());
    }
  }
  if (step.icon_tiles.size() > TradeChainManifest::kMaxIconTileCount) {
    return BadManifest(absl::StrFormat(
        "chain '%s' step %d icon_tiles count %zu exceeds limit %zu", chain.id,
        step.step_index, step.icon_tiles.size(),
        TradeChainManifest::kMaxIconTileCount));
  }
  for (int tile_id : step.icon_tiles) {
    if (tile_id < 0 || tile_id > TradeChainManifest::kMaxIconTileId) {
      return BadManifest(absl::StrFormat(
          "chain '%s' step %d icon tile %d out of range 0..%d", chain.id,
          step.step_index, tile_id, TradeChainManifest::kMaxIconTileId));
    }
  }
  if (step.icon_palette < 0 ||
      step.icon_palette > TradeChainManifest::kMaxIconPalette) {
    return BadManifest(
        absl::StrFormat("chain '%s' step %d icon_palette %d out of range 0..%d",
                        chain.id, step.step_index, step.icon_palette,
                        TradeChainManifest::kMaxIconPalette));
  }
  if (step.giver_sprite_id < -1 ||
      step.giver_sprite_id > TradeChainManifest::kMaxSpriteId) {
    return BadManifest(absl::StrFormat(
        "chain '%s' step %d giver_sprite_id %d out of range (-1 or 0..%d)",
        chain.id, step.step_index, step.giver_sprite_id,
        TradeChainManifest::kMaxSpriteId));
  }
  if (step.giver_subtype < 0 ||
      step.giver_subtype > TradeChainManifest::kMaxSpriteSubtype) {
    return BadManifest(absl::StrFormat(
        "chain '%s' step %d giver_subtype %d out of range 0..%d", chain.id,
        step.step_index, step.giver_subtype,
        TradeChainManifest::kMaxSpriteSubtype));
  }
  if (!step.giver_asset_id.empty() &&
      !IsSafeTradeChainId(step.giver_asset_id)) {
    return BadManifest(
        absl::StrFormat("chain '%s' step %d has invalid giver_asset_id '%s'",
                        chain.id, step.step_index, step.giver_asset_id));
  }
  const int max_loc = step.location_kind == TradeLocationKind::kOverworld
                          ? TradeChainManifest::kMaxOverworldMapId
                          : TradeChainManifest::kMaxRoomId;
  if (step.location_id < 0 || step.location_id > max_loc) {
    return BadManifest(absl::StrFormat(
        "chain '%s' step %d %s location_id 0x%X out of range 0..0x%X", chain.id,
        step.step_index, TradeLocationKindToString(step.location_kind),
        step.location_id, max_loc));
  }
  if (step.dialogue_id < -1 ||
      step.dialogue_id > TradeChainManifest::kMaxDialogueId) {
    return BadManifest(absl::StrFormat(
        "chain '%s' step %d dialogue_id %d out of range (-1 or 0..0x%X)",
        chain.id, step.step_index, step.dialogue_id,
        TradeChainManifest::kMaxDialogueId));
  }
  if (step.reward_item_id < -1 ||
      step.reward_item_id > TradeChainManifest::kMaxRewardItemId) {
    return BadManifest(absl::StrFormat(
        "chain '%s' step %d reward_item_id %d out of range (-1 or 0..0x%X)",
        chain.id, step.step_index, step.reward_item_id,
        TradeChainManifest::kMaxRewardItemId));
  }
  if (ContainsNul(step.notes)) {
    return BadManifest(
        absl::StrFormat("chain '%s' step %d notes must not contain NUL bytes",
                        chain.id, step.step_index));
  }
  return absl::OkStatus();
}

}  // namespace

std::string_view TradeLocationKindToString(TradeLocationKind kind) {
  switch (kind) {
    case TradeLocationKind::kOverworld:
      return "overworld";
    case TradeLocationKind::kRoom:
      return "room";
  }
  return "overworld";
}

absl::StatusOr<TradeLocationKind> ParseTradeLocationKind(std::string_view raw) {
  if (raw == "overworld") {
    return TradeLocationKind::kOverworld;
  }
  if (raw == "room") {
    return TradeLocationKind::kRoom;
  }
  return BadManifest(absl::StrFormat(
      "location_kind must be 'overworld' or 'room' (got '%s')", raw));
}

bool IsSafeTradeChainId(std::string_view id) {
  if (id.empty() || id.size() > 128) {
    return false;
  }
  return std::all_of(id.begin(), id.end(), [](unsigned char c) {
    return std::isalnum(c) || c == '_' || c == '-';
  });
}

absl::Status ValidateTradeChainRelativePath(const std::string& value,
                                            const char* field_name) {
  if (value.empty() || ContainsNul(value)) {
    return BadManifest(std::string("invalid ") + field_name + " path");
  }
  if (value.front() == '/' || value.front() == '\\') {
    return BadManifest(std::string(field_name) + " must be a relative path");
  }
  if (value.size() >= 2 && std::isalpha(static_cast<unsigned char>(value[0])) &&
      value[1] == ':') {
    return BadManifest(std::string(field_name) + " must be a relative path");
  }
  const fs::path rel(value);
  if (rel.is_absolute()) {
    return BadManifest(std::string(field_name) + " must be a relative path");
  }
  for (const auto& part : rel) {
    if (part == "..") {
      return BadManifest(std::string(field_name) +
                         " must not traverse outside code_folder");
    }
  }
  size_t pos = 0;
  while (pos < value.size()) {
    const size_t sep = value.find_first_of("/\\", pos);
    const std::string_view segment =
        sep == std::string::npos
            ? std::string_view(value).substr(pos)
            : std::string_view(value).substr(pos, sep - pos);
    if (segment == "..") {
      return BadManifest(std::string(field_name) +
                         " must not traverse outside code_folder");
    }
    if (sep == std::string::npos) {
      break;
    }
    pos = sep + 1;
  }
  return absl::OkStatus();
}

absl::StatusOr<fs::path> ResolveTradeChainAssetPath(
    const fs::path& code_root, const std::string& relative_path) {
  RETURN_IF_ERROR(
      ValidateTradeChainRelativePath(relative_path, "trade_chain_asset"));
  if (code_root.empty()) {
    return BadManifest("code_root is empty");
  }
  std::error_code ec;
  const fs::path canonical_root = fs::weakly_canonical(code_root, ec);
  if (ec) {
    return BadManifest("cannot canonicalize code_root: " + ec.message());
  }
  const fs::path combined = canonical_root / fs::path(relative_path);
  const fs::path resolved = fs::weakly_canonical(combined, ec);
  if (ec) {
    return BadManifest("cannot resolve asset path: " + ec.message());
  }
  const fs::path rel = resolved.lexically_relative(canonical_root);
  if (rel.empty() || *rel.begin() == "..") {
    return BadManifest("asset path escapes code_folder: " + relative_path);
  }
  return resolved;
}

std::string FormatTradeChainMenuBanner(std::string_view label,
                                       size_t max_chars) {
  if (max_chars == 0) {
    return {};
  }
  if (label.size() <= max_chars) {
    return std::string(label);
  }
  return std::string(label.substr(0, max_chars));
}

bool SwapTradeChainSteps(TradeChainDefinition* chain, size_t index_a,
                         size_t index_b) {
  if (chain == nullptr || index_a >= chain->steps.size() ||
      index_b >= chain->steps.size() || index_a == index_b) {
    return false;
  }
  const int slot_index_a = chain->steps[index_a].step_index;
  const int slot_index_b = chain->steps[index_b].step_index;
  std::swap(chain->steps[index_a], chain->steps[index_b]);
  chain->steps[index_a].step_index = slot_index_a;
  chain->steps[index_b].step_index = slot_index_b;
  return true;
}

bool ReindexTradeChainSteps(TradeChainDefinition* chain, int start_index) {
  if (chain == nullptr || start_index < 0) {
    return false;
  }
  for (size_t i = 0; i < chain->steps.size(); ++i) {
    chain->steps[i].step_index = start_index + static_cast<int>(i);
  }
  return true;
}

absl::Status TradeChainManifest::Validate() const {
  if (schema_version != kSchemaVersion) {
    return BadManifest(
        absl::StrFormat("unsupported schema_version %d", schema_version));
  }
  if (ContainsNul(description)) {
    return BadManifest("description must not contain NUL bytes");
  }
  std::set<std::string> seen_chain_ids;
  for (const auto& chain : chains) {
    if (!IsSafeTradeChainId(chain.id)) {
      return BadManifest("invalid chain id: " + chain.id);
    }
    if (!seen_chain_ids.insert(chain.id).second) {
      return BadManifest("duplicate chain id: " + chain.id);
    }
    if (chain.title.empty() || ContainsNul(chain.title)) {
      return BadManifest("chain '" + chain.id + "' requires a non-empty title");
    }
    if (chain.save_address > kMaxSaveAddress) {
      return BadManifest(
          absl::StrFormat("chain '%s' save_address 0x%X exceeds 24-bit range",
                          chain.id, chain.save_address));
    }
    if (chain.max_steps < kMinMaxSteps || chain.max_steps > kMaxMaxSteps) {
      return BadManifest(absl::StrFormat(
          "chain '%s' max_steps %d out of range %d..%d", chain.id,
          chain.max_steps, kMinMaxSteps, kMaxMaxSteps));
    }
    if (chain.steps.size() > static_cast<size_t>(chain.max_steps)) {
      return BadManifest(
          absl::StrFormat("chain '%s' has %zu steps exceeding max_steps %d",
                          chain.id, chain.steps.size(), chain.max_steps));
    }
    int prev_step_index = -1;
    for (size_t i = 0; i < chain.steps.size(); ++i) {
      RETURN_IF_ERROR(ValidateStepFields(chain, chain.steps[i], i,
                                         &prev_step_index, code_root));
    }
  }
  return absl::OkStatus();
}

std::string TradeChainManifest::Serialize() const {
  Json root = Json::object();
  root["schema_version"] = schema_version;
  if (!description.empty()) {
    root["description"] = description;
  }
  Json chains_json = Json::array();
  for (const auto& chain : chains) {
    Json chain_json = Json::object();
    chain_json["id"] = chain.id;
    chain_json["title"] = chain.title;
    chain_json["save_address"] = absl::StrFormat("0x%06X", chain.save_address);
    chain_json["max_steps"] = chain.max_steps;
    Json steps_json = Json::array();
    for (const auto& step : chain.steps) {
      Json step_json = Json::object();
      step_json["step_index"] = step.step_index;
      step_json["label"] = step.label;
      if (!step.icon_asset_id.empty()) {
        step_json["icon_asset_id"] = step.icon_asset_id;
      }
      if (!step.icon_source.empty()) {
        step_json["icon_source"] = step.icon_source;
      }
      step_json["icon_tiles"] = step.icon_tiles;
      step_json["icon_palette"] = step.icon_palette;
      step_json["giver_sprite_id"] = step.giver_sprite_id;
      step_json["giver_subtype"] = step.giver_subtype;
      if (!step.giver_asset_id.empty()) {
        step_json["giver_asset_id"] = step.giver_asset_id;
      }
      step_json["location_kind"] =
          std::string(TradeLocationKindToString(step.location_kind));
      step_json["location_id"] = step.location_id;
      step_json["dialogue_id"] = step.dialogue_id;
      step_json["reward_item_id"] = step.reward_item_id;
      if (!step.notes.empty()) {
        step_json["notes"] = step.notes;
      }
      steps_json.push_back(std::move(step_json));
    }
    chain_json["steps"] = std::move(steps_json);
    chains_json.push_back(std::move(chain_json));
  }
  root["chains"] = std::move(chains_json);
  return root.dump(2) + "\n";
}

absl::StatusOr<fs::path> TradeChainManifest::DefaultManifestPath(
    const project::YazeProject& project) {
  ASSIGN_OR_RETURN(const fs::path code_root, ResolveCodeRoot(project));
  return code_root / fs::path(kDefaultRelativePath);
}

absl::StatusOr<fs::path> TradeChainManifest::ResolveManifestPath(
    const project::YazeProject& project) {
  ASSIGN_OR_RETURN(const fs::path code_root, ResolveCodeRoot(project));
  const fs::path candidate = code_root / fs::path(kDefaultRelativePath);
  std::error_code ec;
  if (fs::is_regular_file(candidate, ec) && !ec) {
    return fs::weakly_canonical(candidate, ec);
  }
  return absl::NotFoundError("No trade chain manifest found in " +
                             code_root.string());
}

absl::StatusOr<TradeChainManifest> TradeChainManifest::Parse(
    const std::string& json_text, const fs::path& manifest_path,
    const fs::path& code_root) {
  Json root;
  try {
    root = Json::parse(json_text);
  } catch (const std::exception& e) {
    return BadManifest(std::string("JSON parse error: ") + e.what());
  }
  if (!root.is_object()) {
    return BadManifest("root must be a JSON object");
  }

  TradeChainManifest manifest;
  manifest.manifest_path = manifest_path.string();
  manifest.code_root = code_root.string();

  if (root.contains("schema_version")) {
    ASSIGN_OR_RETURN(
        manifest.schema_version,
        ParseStrictIntField(root.at("schema_version"), "schema_version"));
    if (manifest.schema_version != kSchemaVersion) {
      return BadManifest(absl::StrFormat("unsupported schema_version %d",
                                         manifest.schema_version));
    }
  }
  if (root.contains("description")) {
    if (!root.at("description").is_string()) {
      return BadManifest("description must be a string");
    }
    manifest.description = root.at("description").get<std::string>();
  }
  if (!root.contains("chains") || !root.at("chains").is_array()) {
    return BadManifest("missing chains array");
  }

  for (const auto& chain_json : root.at("chains")) {
    if (!chain_json.is_object()) {
      return BadManifest("chain entry must be an object");
    }
    if (!chain_json.contains("id") || !chain_json.at("id").is_string()) {
      return BadManifest("chain entry missing string id");
    }
    TradeChainDefinition chain;
    chain.id = chain_json.at("id").get<std::string>();
    if (chain_json.contains("title")) {
      if (!chain_json.at("title").is_string()) {
        return BadManifest("chain title must be a string: " + chain.id);
      }
      chain.title = chain_json.at("title").get<std::string>();
    } else {
      chain.title = chain.id;
    }
    if (chain_json.contains("save_address")) {
      ASSIGN_OR_RETURN(chain.save_address,
                       ParseStrictAddressField(chain_json.at("save_address"),
                                               "save_address"));
    }
    if (chain_json.contains("max_steps")) {
      ASSIGN_OR_RETURN(
          chain.max_steps,
          ParseStrictIntField(chain_json.at("max_steps"), "max_steps"));
    }
    if (!chain_json.contains("steps") || !chain_json.at("steps").is_array()) {
      return BadManifest("chain missing steps array: " + chain.id);
    }

    for (const auto& step_json : chain_json.at("steps")) {
      if (!step_json.is_object()) {
        return BadManifest("step entry must be an object: " + chain.id);
      }
      if (!step_json.contains("step_index")) {
        return BadManifest("step entry missing step_index: " + chain.id);
      }
      TradeChainStep step;
      ASSIGN_OR_RETURN(
          step.step_index,
          ParseStrictIntField(step_json.at("step_index"), "step_index"));

      if (!step_json.contains("label") || !step_json.at("label").is_string()) {
        return BadManifest("step entry missing string label: " + chain.id);
      }
      step.label = step_json.at("label").get<std::string>();

      if (step_json.contains("icon_asset_id")) {
        if (!step_json.at("icon_asset_id").is_string()) {
          return BadManifest("icon_asset_id must be a string");
        }
        step.icon_asset_id = step_json.at("icon_asset_id").get<std::string>();
      }
      if (step_json.contains("icon_source")) {
        if (!step_json.at("icon_source").is_string()) {
          return BadManifest("icon_source must be a string");
        }
        step.icon_source = step_json.at("icon_source").get<std::string>();
      }
      if (step_json.contains("icon_tiles")) {
        if (!step_json.at("icon_tiles").is_array()) {
          return BadManifest("icon_tiles must be an array");
        }
        for (const auto& tile_val : step_json.at("icon_tiles")) {
          ASSIGN_OR_RETURN(const int tile_id,
                           ParseStrictIntField(tile_val, "icon_tiles[]",
                                               /*allow_hex_string=*/true));
          step.icon_tiles.push_back(tile_id);
        }
      }
      if (step_json.contains("icon_palette")) {
        ASSIGN_OR_RETURN(
            step.icon_palette,
            ParseStrictIntField(step_json.at("icon_palette"), "icon_palette"));
      }
      if (step_json.contains("giver_sprite_id")) {
        ASSIGN_OR_RETURN(
            step.giver_sprite_id,
            ParseStrictIntField(step_json.at("giver_sprite_id"),
                                "giver_sprite_id", /*allow_hex_string=*/true));
      }
      if (step_json.contains("giver_subtype")) {
        ASSIGN_OR_RETURN(
            step.giver_subtype,
            ParseStrictIntField(step_json.at("giver_subtype"), "giver_subtype",
                                /*allow_hex_string=*/true));
      }
      if (step_json.contains("giver_asset_id")) {
        if (!step_json.at("giver_asset_id").is_string()) {
          return BadManifest("giver_asset_id must be a string");
        }
        step.giver_asset_id = step_json.at("giver_asset_id").get<std::string>();
      }
      if (step_json.contains("location_kind")) {
        if (!step_json.at("location_kind").is_string()) {
          return BadManifest("location_kind must be a string");
        }
        ASSIGN_OR_RETURN(step.location_kind,
                         ParseTradeLocationKind(
                             step_json.at("location_kind").get<std::string>()));
      }
      if (step_json.contains("location_id")) {
        ASSIGN_OR_RETURN(
            step.location_id,
            ParseStrictIntField(step_json.at("location_id"), "location_id",
                                /*allow_hex_string=*/true));
      }
      if (step_json.contains("dialogue_id")) {
        ASSIGN_OR_RETURN(
            step.dialogue_id,
            ParseStrictIntField(step_json.at("dialogue_id"), "dialogue_id",
                                /*allow_hex_string=*/true));
      }
      if (step_json.contains("reward_item_id")) {
        ASSIGN_OR_RETURN(
            step.reward_item_id,
            ParseStrictIntField(step_json.at("reward_item_id"),
                                "reward_item_id", /*allow_hex_string=*/true));
      }
      if (step_json.contains("notes")) {
        if (!step_json.at("notes").is_string()) {
          return BadManifest("notes must be a string");
        }
        step.notes = step_json.at("notes").get<std::string>();
      }

      chain.steps.push_back(std::move(step));
    }

    manifest.chains.push_back(std::move(chain));
  }

  RETURN_IF_ERROR(manifest.Validate());
  return manifest;
}

absl::StatusOr<TradeChainManifest> TradeChainManifest::LoadFromFile(
    const fs::path& manifest_path, const fs::path& code_root) {
  ASSIGN_OR_RETURN(const std::string content, ReadTextFile(manifest_path));
  return Parse(content, manifest_path, code_root);
}

absl::StatusOr<TradeChainManifest> TradeChainManifest::Load(
    const project::YazeProject& project) {
  ASSIGN_OR_RETURN(const fs::path code_root, ResolveCodeRoot(project));
  ASSIGN_OR_RETURN(const fs::path manifest_path, ResolveManifestPath(project));
  return LoadFromFile(manifest_path, code_root);
}

absl::Status TradeChainManifest::SaveToFile(const fs::path& path) const {
  if (path.empty()) {
    return BadManifest("cannot save manifest to an empty path");
  }
  RETURN_IF_ERROR(Validate());
  std::error_code ec;
  if (fs::is_directory(path, ec)) {
    return BadManifest("manifest path refers to a directory: " + path.string());
  }
  if (!path.parent_path().empty()) {
    fs::create_directories(path.parent_path(), ec);
    if (ec) {
      return absl::InternalError(
          "Cannot create parent directory for trade chain manifest: " +
          ec.message());
    }
  }
  const std::string serialized = Serialize();
  RETURN_IF_ERROR(Parse(serialized, path, code_root).status());
  RETURN_IF_ERROR(project::WriteProjectFileAtomically(
      path.string(), serialized, /*replace_existing=*/true));
  return LoadFromFile(path, code_root).status();
}

absl::Status TradeChainManifest::SaveToFile(
    const fs::path& path,
    const std::optional<std::string>& expected_bytes) const {
  if (path.empty()) {
    return BadManifest("cannot save manifest to an empty path");
  }
  RETURN_IF_ERROR(Validate());
  std::error_code ec;
  if (fs::is_directory(path, ec)) {
    return BadManifest("manifest path refers to a directory: " + path.string());
  }
  if (!path.parent_path().empty()) {
    fs::create_directories(path.parent_path(), ec);
    if (ec) {
      return absl::InternalError(
          "Cannot create parent directory for trade chain manifest: " +
          ec.message());
    }
  }
  const std::string serialized = Serialize();
  RETURN_IF_ERROR(Parse(serialized, path, code_root).status());

#ifndef __EMSCRIPTEN__
  ASSIGN_OR_RETURN(
      auto lock, AcquireSourceArtifactPublicationLock(
                     {path}, {"trade chain manifest", "trade chain manifest"}));
  const bool exists = fs::exists(path, ec);
  if (ec || exists != expected_bytes.has_value()) {
    return absl::AbortedError(
        "Trade chain manifest changed outside this editor; reload before "
        "saving");
  }
  if (exists) {
    ASSIGN_OR_RETURN(const std::string on_disk, ReadTextFile(path));
    if (on_disk != *expected_bytes) {
      return absl::AbortedError(
          "Trade chain manifest changed outside this editor; reload before "
          "saving");
    }
    return PublishSourceArtifacts(
        *lock, {{path, on_disk, serialized}},
        ComputeSourceArtifactSha256(on_disk),
        [&]() { return LoadFromFile(path, code_root).status(); });
  }
  RETURN_IF_ERROR(project::WriteProjectFileAtomically(
      path.string(), serialized, /*replace_existing=*/false));
#else
  const bool exists = fs::exists(path, ec);
  if (ec || exists != expected_bytes.has_value()) {
    return absl::AbortedError(
        "Trade chain manifest changed outside this editor; reload before "
        "saving");
  }
  if (exists) {
    ASSIGN_OR_RETURN(const std::string on_disk, ReadTextFile(path));
    if (on_disk != *expected_bytes) {
      return absl::AbortedError(
          "Trade chain manifest changed outside this editor; reload before "
          "saving");
    }
  }
  RETURN_IF_ERROR(project::WriteProjectFileAtomically(
      path.string(), serialized, /*replace_existing=*/exists));
#endif
  return LoadFromFile(path, code_root).status();
}

}  // namespace yaze::core
