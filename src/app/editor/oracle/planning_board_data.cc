#include "app/editor/oracle/planning_board_data.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <fstream>
#include <iomanip>
#include <iterator>
#include <limits>
#include <queue>
#include <sstream>
#include <unordered_set>

#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "app/editor/oracle/story_event_graph_navigation.h"
#include "core/oracle_apothecary_index.h"
#include "nlohmann/json.hpp"
#include "rom/rom.h"
#include "util/indexed_png.h"
#include "util/platform_paths.h"
#include "zelda3/dungeon/room.h"
#include "zelda3/overworld/overworld.h"
#include "zelda3/overworld/overworld_entrance.h"
#include "zelda3/overworld/overworld_item.h"
#include "zelda3/overworld/overworld_map.h"
#include "zelda3/overworld/overworld_sprite_io.h"
#include "zelda3/zelda3_labels.h"

namespace yaze::editor {
namespace {

namespace fs = std::filesystem;
using nlohmann::json;

constexpr std::array<const char*, 13> kShortBeatLabels = {
    "Intro",    "D1",      "Post-D1", "D2",        "D3",       "S1",       "D4",
    "Mid / D5", "S2 / D6", "D7",      "Garr / S3", "Sky / D8", "Fortress",
};

constexpr std::array<const char*, 13> kBeatNeeds = {
    "Start of game",
    "Fighter Sword & Shield",
    "D1 clear (Mushroom -> Powder)",
    "Deku Mask",
    "Pegasus Boots + Book of Secrets",
    "D3 clear",
    "S1 Flippers",
    "D3 for mini-dungeons; D4 for D5",
    "S1 -> S2 Glove -> Garo Mask",
    "D5 + D6",
    "D7 + Garrison Gust Jar",
    "S3 -> Master Sword",
    "D8 Mirror Shield",
};

const std::array<const char*, 14> kDungeonOrder = {
    "Mushroom Grotto",  "Tail Palace",         "Kalyxo Castle",
    "Zora Temple",      "Glacia Estate",       "Goron Mines",
    "Dragon Ship",      "Fortress of Secrets", "Sky Tower",
    "Shrine of Wisdom", "Shrine of Power",     "Shrine of Courage",
    "Frostpeak Cave",   "Hall of Secrets",
};

constexpr const char* kOtherRoomsGroup = "Houses, caves & other rooms";

std::string JsonString(const json& obj, const char* key,
                       const std::string& fallback = "") {
  if (!obj.is_object() || !obj.contains(key) || obj.at(key).is_null()) {
    return fallback;
  }
  const auto& v = obj.at(key);
  if (v.is_string()) {
    return v.get<std::string>();
  }
  if (v.is_number_integer()) {
    return std::to_string(v.get<int64_t>());
  }
  return fallback;
}

int JsonInt(const json& obj, const char* key, int fallback = 0) {
  if (!obj.is_object() || !obj.contains(key) || obj.at(key).is_null()) {
    return fallback;
  }
  const auto& v = obj.at(key);
  if (v.is_number_integer()) {
    return v.get<int>();
  }
  if (v.is_number()) {
    return static_cast<int>(std::lround(v.get<double>()));
  }
  return fallback;
}

float JsonFloat(const json& obj, const char* key, float fallback = 0.0f) {
  if (!obj.is_object() || !obj.contains(key) || obj.at(key).is_null()) {
    return fallback;
  }
  const auto& v = obj.at(key);
  if (v.is_number()) {
    return static_cast<float>(v.get<double>());
  }
  return fallback;
}

bool JsonBool(const json& obj, const char* key, bool fallback = false) {
  if (!obj.is_object() || !obj.contains(key) || obj.at(key).is_null()) {
    return fallback;
  }
  const auto& v = obj.at(key);
  if (v.is_boolean()) {
    return v.get<bool>();
  }
  return fallback;
}

std::vector<std::string> JsonStringArray(const json& obj, const char* key) {
  std::vector<std::string> out;
  if (!obj.is_object() || !obj.contains(key) || !obj.at(key).is_array()) {
    return out;
  }
  for (const auto& item : obj.at(key)) {
    if (item.is_string()) {
      out.push_back(item.get<std::string>());
    }
  }
  return out;
}

absl::StatusOr<json> ParseJsonFile(const fs::path& path) {
  std::error_code ec;
  if (!fs::is_regular_file(path, ec) || ec) {
    return absl::NotFoundError("File not found: " + path.string());
  }
  std::ifstream in(path, std::ios::binary);
  if (!in.is_open()) {
    return absl::PermissionDeniedError("Cannot open: " + path.string());
  }
  std::string contents((std::istreambuf_iterator<char>(in)),
                       std::istreambuf_iterator<char>());
  if (contents.empty()) {
    return absl::InvalidArgumentError("Empty JSON file: " + path.string());
  }
  try {
    return json::parse(contents);
  } catch (const std::exception& ex) {
    return absl::InvalidArgumentError(
        absl::StrCat("JSON parse error in ", path.string(), ": ", ex.what()));
  }
}

bool ContainsTokenCaseInsensitive(std::string_view haystack,
                                  std::string_view word) {
  const std::string h = absl::AsciiStrToLower(haystack);
  const std::string w = absl::AsciiStrToLower(word);
  size_t pos = 0;
  while ((pos = h.find(w, pos)) != std::string::npos) {
    const bool left_ok =
        pos == 0 || !std::isalnum(static_cast<unsigned char>(h[pos - 1]));
    const size_t end = pos + w.size();
    const bool right_ok =
        end >= h.size() || !std::isalnum(static_cast<unsigned char>(h[end]));
    if (left_ok && right_ok) {
      return true;
    }
    pos += 1;
  }
  return false;
}

std::string MakeShortItemName(const std::string& name) {
  std::string stripped;
  stripped.reserve(name.size());
  int paren_depth = 0;
  for (char c : name) {
    if (c == '(') {
      ++paren_depth;
      continue;
    }
    if (c == ')') {
      if (paren_depth > 0) {
        --paren_depth;
      }
      continue;
    }
    if (paren_depth == 0 && c != '!') {
      stripped.push_back(c);
    }
  }
  std::string collapsed;
  collapsed.reserve(stripped.size());
  bool prev_space = true;
  for (char c : stripped) {
    if (std::isspace(static_cast<unsigned char>(c))) {
      if (!prev_space) {
        collapsed.push_back(' ');
        prev_space = true;
      }
    } else {
      collapsed.push_back(c);
      prev_space = false;
    }
  }
  while (!collapsed.empty() && collapsed.back() == ' ') {
    collapsed.pop_back();
  }
  return collapsed.empty() ? name : collapsed;
}

std::string ToUpperHexPadded(int val, int width) {
  std::ostringstream ss;
  ss << std::uppercase << std::hex << std::setw(width) << std::setfill('0')
     << val;
  return ss.str();
}

std::optional<int> ParseHexDigits(std::string_view digits) {
  if (digits.empty() || digits.size() > 6) {
    return std::nullopt;
  }
  int value = 0;
  for (char c : digits) {
    const unsigned char uc = static_cast<unsigned char>(c);
    if (!std::isxdigit(uc)) {
      return std::nullopt;
    }
    value <<= 4;
    if (c >= '0' && c <= '9') {
      value |= (c - '0');
    } else if (c >= 'a' && c <= 'f') {
      value |= (10 + (c - 'a'));
    } else {
      value |= (10 + (c - 'A'));
    }
  }
  return value;
}

std::vector<NpcScheduleSlot> ParseScheduleArray(const json& arr) {
  std::vector<NpcScheduleSlot> out;
  if (!arr.is_array()) {
    return out;
  }
  for (const auto& item : arr) {
    if (!item.is_object()) {
      continue;
    }
    NpcScheduleSlot slot;
    slot.area = JsonString(item, "area");
    slot.map_key = JsonString(item, "map_key");
    slot.map_label = JsonString(item, "map_label");
    slot.start_hour = JsonInt(item, "start_hour", 0);
    slot.end_hour = JsonInt(item, "end_hour", 23);
    slot.flags_req = JsonString(item, "flags_req");
    slot.facing = JsonInt(item, "facing", 0);
    slot.world_x = JsonFloat(item, "world_x");
    slot.world_y = JsonFloat(item, "world_y");
    slot.local_x = JsonFloat(item, "local_x");
    slot.local_y = JsonFloat(item, "local_y");
    slot.norm_x = JsonFloat(item, "norm_x");
    slot.norm_y = JsonFloat(item, "norm_y");
    out.push_back(std::move(slot));
  }
  return out;
}

std::vector<DialogueSnippet> ParseMessagesArray(const json& arr) {
  std::vector<DialogueSnippet> out;
  if (!arr.is_array()) {
    return out;
  }
  for (const auto& item : arr) {
    if (!item.is_object()) {
      continue;
    }
    DialogueSnippet msg;
    msg.id = JsonString(item, "id");
    msg.text = JsonString(item, "text");
    out.push_back(std::move(msg));
  }
  return out;
}

bool DirectoryLooksLikeBoard(const fs::path& dir) {
  std::error_code ec;
  if (dir.empty() || !fs::is_directory(dir, ec) || ec) {
    return false;
  }
  return fs::is_regular_file(dir / "atlas.json", ec) ||
         fs::is_regular_file(dir / "atlas" / "index.json", ec) ||
         fs::is_regular_file(dir / "pins.json", ec) ||
         fs::is_regular_file(dir / "world_life.json", ec);
}

std::string CurrentUtcIsoTimestamp() {
  const auto now = std::chrono::system_clock::now();
  const std::time_t t = std::chrono::system_clock::to_time_t(now);
  std::tm utc_tm{};
#ifdef _WIN32
  gmtime_s(&utc_tm, &t);
#else
  gmtime_r(&t, &utc_tm);
#endif
  char buf[32];
  std::strftime(buf, sizeof(buf), "%Y-%m-%dT%H:%M:%SZ", &utc_tm);
  return std::string(buf);
}

std::string GeneratePinId() {
  static std::atomic<uint64_t> counter{1};
  const uint64_t ticks = static_cast<uint64_t>(
      std::chrono::steady_clock::now().time_since_epoch().count());
  const uint64_t seq = counter.fetch_add(1, std::memory_order_relaxed);
  const uint64_t mixed =
      (ticks ^ (seq * 0x9E3779B97F4A7C15ULL)) & 0xFFFFFFFFFFULL;
  return absl::StrFormat("%010llx", static_cast<unsigned long long>(mixed));
}

int DungeonOrderRank(const std::string& name) {
  for (size_t i = 0; i < kDungeonOrder.size(); ++i) {
    if (name == kDungeonOrder[i]) {
      return static_cast<int>(i);
    }
  }
  return 100;
}

}  // namespace

// ============================================================================
// PlanningBoardSnapshot Lookup Helpers
// ============================================================================

const TrackerEntry* PlanningBoardSnapshot::FindEntry(
    const std::string& id) const {
  auto it = entry_index_by_id.find(id);
  if (it == entry_index_by_id.end() || it->second >= entries.size()) {
    return nullptr;
  }
  return &entries[it->second];
}

const TrackerBeat* PlanningBoardSnapshot::FindBeat(
    const std::string& id) const {
  auto it = beat_index_by_id.find(id);
  if (it == beat_index_by_id.end() || it->second < 0 ||
      static_cast<size_t>(it->second) >= beats.size()) {
    return nullptr;
  }
  return &beats[static_cast<size_t>(it->second)];
}

const AtlasRoom* PlanningBoardSnapshot::FindRoom(
    const std::string& hex_id) const {
  auto it = room_index_by_id.find(absl::AsciiStrToUpper(hex_id));
  if (it == room_index_by_id.end() || it->second >= rooms.size()) {
    return nullptr;
  }
  return &rooms[it->second];
}

const AtlasArea* PlanningBoardSnapshot::FindArea(
    const std::string& hex_id) const {
  auto it = area_index_by_id.find(absl::AsciiStrToUpper(hex_id));
  if (it == area_index_by_id.end() || it->second >= areas.size()) {
    return nullptr;
  }
  return &areas[it->second];
}

const WorldNpc* PlanningBoardSnapshot::FindNpc(
    const std::string& npc_id) const {
  for (const auto& npc : npcs) {
    if (npc.npc_id == npc_id) {
      return &npc;
    }
  }
  return nullptr;
}

// ============================================================================
// Image & Base64 Decoders
// ============================================================================

absl::StatusOr<std::vector<uint8_t>> DecodeBase64(std::string_view input) {
  static constexpr auto kTable = []() {
    std::array<int8_t, 256> t{};
    t.fill(-1);
    for (int i = 'A'; i <= 'Z'; ++i)
      t[static_cast<size_t>(i)] = i - 'A';
    for (int i = 'a'; i <= 'z'; ++i)
      t[static_cast<size_t>(i)] = 26 + (i - 'a');
    for (int i = '0'; i <= '9'; ++i)
      t[static_cast<size_t>(i)] = 52 + (i - '0');
    t[static_cast<size_t>('+')] = 62;
    t[static_cast<size_t>('-')] = 62;  // URL-safe base64 support
    t[static_cast<size_t>('/')] = 63;
    t[static_cast<size_t>('_')] = 63;
    t[static_cast<size_t>('=')] = -3;
    for (unsigned char c : {' ', '\t', '\r', '\n'}) {
      t[static_cast<size_t>(c)] = -2;
    }
    return t;
  }();

  std::vector<uint8_t> out;
  out.reserve((input.size() * 3) / 4);
  uint32_t accum = 0;
  int bits = 0;
  bool seen_pad = false;

  for (unsigned char ch : input) {
    const int8_t val = kTable[static_cast<size_t>(ch)];
    if (val == -2) {
      continue;
    }
    if (val == -3) {
      seen_pad = true;
      continue;
    }
    if (val < 0 || seen_pad) {
      return absl::InvalidArgumentError("Invalid base64 character");
    }
    accum = (accum << 6) | static_cast<uint32_t>(val);
    bits += 6;
    if (bits >= 8) {
      bits -= 8;
      out.push_back(static_cast<uint8_t>((accum >> bits) & 0xFFu));
    }
  }
  return out;
}

absl::StatusOr<DecodedRgbaImage> DecodePngBytesToRgba(
    const std::vector<uint8_t>& png_bytes) {
  if (png_bytes.empty()) {
    return absl::InvalidArgumentError("Empty PNG payload");
  }
  auto png = util::DecodePng(png_bytes);
  if (!png.ok()) {
    return png.status();
  }
  if (png->width <= 0 || png->height <= 0) {
    return absl::InvalidArgumentError("Invalid decoded PNG dimensions");
  }
  DecodedRgbaImage out;
  out.width = png->width;
  out.height = png->height;
  const size_t pixel_count =
      static_cast<size_t>(png->width) * static_cast<size_t>(png->height);
  if (png->indexed) {
    if (png->indices.size() < pixel_count) {
      return absl::InvalidArgumentError("Truncated indexed PNG pixels");
    }
    out.rgba.resize(pixel_count * 4u);
    for (size_t i = 0; i < pixel_count; ++i) {
      const uint8_t idx = png->indices[i];
      const std::array<uint8_t, 4> color =
          idx < png->palette.size() ? png->palette[idx]
                                    : std::array<uint8_t, 4>{0, 0, 0, 0};
      out.rgba[i * 4u + 0] = color[0];
      out.rgba[i * 4u + 1] = color[1];
      out.rgba[i * 4u + 2] = color[2];
      out.rgba[i * 4u + 3] = color[3];
    }
  } else {
    if (png->rgba.size() < pixel_count * 4u) {
      return absl::InvalidArgumentError("Truncated RGBA PNG pixels");
    }
    out.rgba = std::move(png->rgba);
  }
  return out;
}

absl::StatusOr<DecodedRgbaImage> DecodeBase64PngDataUri(
    std::string_view data_uri) {
  if (data_uri.empty()) {
    return absl::InvalidArgumentError("Empty data URI");
  }
  std::string_view payload = data_uri;
  if (absl::StartsWith(data_uri, "data:")) {
    const size_t comma = data_uri.find(',');
    if (comma == std::string_view::npos) {
      return absl::InvalidArgumentError("Malformed data URI (missing comma)");
    }
    payload = data_uri.substr(comma + 1);
  }
  auto raw_bytes = DecodeBase64(payload);
  if (!raw_bytes.ok()) {
    return raw_bytes.status();
  }
  return DecodePngBytesToRgba(*raw_bytes);
}

absl::StatusOr<DecodedRgbaImage> LoadPngFileToRgba(const fs::path& path) {
  auto bytes_or = util::ReadBinaryFile(path.string());
  if (!bytes_or.ok()) {
    return bytes_or.status();
  }
  return DecodePngBytesToRgba(*bytes_or);
}

// ============================================================================
// Directory Resolution & Snapshot Loaders
// ============================================================================

namespace {

std::string NormalizeProjectSlug(std::string_view raw) {
  std::string out;
  out.reserve(raw.size());
  bool prev_dash = false;
  for (unsigned char ch : raw) {
    if (std::isalnum(ch)) {
      out.push_back(static_cast<char>(std::tolower(ch)));
      prev_dash = false;
    } else if (!out.empty() && !prev_dash &&
               (ch == ' ' || ch == '-' || ch == '_' || ch == '.')) {
      out.push_back('-');
      prev_dash = true;
    }
  }
  while (!out.empty() && out.back() == '-') {
    out.pop_back();
  }
  return out;
}

std::string NormalizeUpdateStatus(std::string_view raw) {
  std::string out;
  out.reserve(raw.size());
  for (unsigned char ch :
       absl::AsciiStrToLower(absl::StripAsciiWhitespace(raw))) {
    if (ch == '_' || ch == ' ') {
      out.push_back('-');
    } else {
      out.push_back(static_cast<char>(ch));
    }
  }
  if (out.empty()) {
    return "note";
  }
  return out;
}

}  // namespace

fs::path ResolvePlanningBoardDir(const project::YazeProject* project) {
  std::error_code ec;
  for (const char* env_var :
       {"YAZE_PLANNING_BOARD_DIR", "ORACLE_PLANNING_BOARD_DIR"}) {
    if (const char* env_dir = std::getenv(env_var);
        env_dir != nullptr && env_dir[0] != '\0') {
      fs::path p(env_dir);
      if (fs::is_directory(p, ec) && !ec) {
        return fs::weakly_canonical(p, ec);
      }
    }
  }

  std::vector<fs::path> candidates;
  auto push_dir_variants = [&candidates](const fs::path& base) {
    if (base.empty()) {
      return;
    }
    candidates.push_back(base);
    candidates.push_back(base / "planning_board");
    candidates.push_back(base / "scratchpad" / "planning_board");
    candidates.push_back(base.parent_path());
    candidates.push_back(base.parent_path() / "planning_board");
    candidates.push_back(base.parent_path() / "scratchpad" / "planning_board");
    candidates.push_back(base.parent_path().parent_path() / "planning_board");
    candidates.push_back(base.parent_path().parent_path() / "scratchpad" /
                         "planning_board");
  };

  if (project != nullptr) {
    std::vector<std::string> slugs;
    auto push_slug = [&slugs](std::string_view label) {
      std::string s = NormalizeProjectSlug(label);
      if (!s.empty() &&
          std::find(slugs.begin(), slugs.end(), s) == slugs.end()) {
        slugs.push_back(std::move(s));
      }
    };
    if (!project->name.empty()) {
      push_slug(project->name);
    }
    if (!project->filepath.empty()) {
      fs::path fp(project->filepath);
      push_slug(fp.stem().string());
      if (!fp.parent_path().empty()) {
        push_slug(fp.parent_path().filename().string());
      }
    }
    if (!project->code_folder.empty()) {
      fs::path cf(project->GetAbsolutePath(project->code_folder));
      if (!cf.filename().empty()) {
        push_slug(cf.filename().string());
      }
    }

    if (const std::string plan_path = project->PlanningFilePath();
        !plan_path.empty()) {
      push_dir_variants(fs::path(plan_path).parent_path());
    }
    for (const std::string& rel :
         {project->planning.file, project->planning.queue_file,
          project->planning.locks_file, project->planning.checkpoints_file,
          project->planning.expectations_file}) {
      if (!rel.empty()) {
        push_dir_variants(
            fs::path(project->GetAbsolutePath(rel)).parent_path());
      }
    }
    if (!project->planning.proposals_dir.empty()) {
      push_dir_variants(
          fs::path(project->GetAbsolutePath(project->planning.proposals_dir)));
    }
    if (!project->planning.review_boards_dir.empty()) {
      push_dir_variants(fs::path(
          project->GetAbsolutePath(project->planning.review_boards_dir)));
    }
    const std::string resolved_boards = project->ReviewBoardsDirectoryPath();
    if (!resolved_boards.empty()) {
      push_dir_variants(fs::path(resolved_boards));
    }

    auto push_ancestors = [&candidates, &slugs](fs::path start) {
      for (int depth = 0; depth < 6 && !start.empty(); ++depth) {
        candidates.push_back(start / "planning_board");
        candidates.push_back(start / "scratchpad" / "planning_board");
        candidates.push_back(start / ".context" / "planning_board");
        candidates.push_back(start / ".context" / "scratchpad" /
                             "planning_board");
        for (const auto& slug : slugs) {
          candidates.push_back(start / ".context" / "projects" / slug /
                               "scratchpad" / "planning_board");
        }
        fs::path next = start.parent_path();
        if (next == start) {
          break;
        }
        start = std::move(next);
      }
    };
    if (!project->filepath.empty()) {
      push_ancestors(fs::path(project->filepath).parent_path());
    }
    if (!project->code_folder.empty()) {
      push_ancestors(fs::path(project->GetAbsolutePath(project->code_folder)));
    }

    const fs::path home = util::PlatformPaths::GetHomeDirectory();
    if (!home.empty()) {
      for (const auto& slug : slugs) {
        candidates.push_back(home / ".context" / "projects" / slug /
                             "scratchpad" / "planning_board");
      }
    }
  }

  for (const auto& cand : candidates) {
    if (DirectoryLooksLikeBoard(cand)) {
      fs::path canon = fs::weakly_canonical(cand, ec);
      return ec ? cand : canon;
    }
  }

  return {};
}

const std::vector<ActMetadata>& GetTrackerActsMetadata() {
  static const std::vector<ActMetadata> kActs = {
      {1, "ACT I", "The Island's Wounds"},
      {2, "ACT II", "Lyra Sea, Abyss & Mid-World"},
      {3, "ACT III", "Farore, Sky & Finale"},
  };
  return kActs;
}

const std::vector<LaneMetadata>& GetTrackerLanesMetadata() {
  static const std::vector<LaneMetadata> kLanes = {
      {"Required", {"required"}},
      {"Songs", {"song"}},
      {"Mini-dungeons", {"optional_mini"}},
      {"Side quests", {"optional"}},
      {"Rings · Magic · Bottles", {"ring", "magic", "bottle"}},
      {"Story events", {"maple"}},
  };
  return kLanes;
}

std::vector<UpgradeGroup> BuildDefaultUpgradeGroups(
    const std::vector<TrackerEntry>& entries) {
  std::vector<UpgradeGroup> groups = {
      {"sword",
       "Sword",
       "required",
       false,
       "",
       {{"fighter_gear", "meadow_blade", "greatblade", "master_sword"}},
       {}},
      {"bow",
       "Bow",
       "required",
       false,
       "",
       {{"slingshot", "bow", "silver_bow"}},
       {}},
      {"shield",
       "Shield",
       "required",
       false,
       "",
       {{"fighter_gear", "fire_shield", "mirror_shield"}},
       {}},
      {"mail", "Mail", "optional", false, "", {{"blue_mail", "red_mail"}}, {}},
      {"glove",
       "Gloves",
       "required",
       false,
       "",
       {{"power_glove", "titans_mitt"}},
       {}},
      {"boom",
       "Boomerang",
       "optional_mini",
       false,
       "",
       {{"blue_boom", "red_boom"}},
       {}},
      {"masks",
       "Masks",
       "optional",
       false,
       "",
       {{"deku_mask", "bunny_hood", "wolf_mask", "zora_mask", "frog_mask",
         "stalfos_mask", "garo_mask", "stone_mask", "fd_mask"}},
       {}},
      {"songs",
       "Songs",
       "song",
       false,
       "",
       {{"ocarina_epona", "song_soaring", "song_healing", "song_time",
         "song_storms", "song_tides", "sky_soaring"}},
       {}},
      {"pendants",
       "Pendants",
       "required",
       false,
       "",
       {{"wisdom_pendant", "power_pendant", "courage_pendant"}},
       {}},
      {"magicup",
       "Magic",
       "magic",
       false,
       "",
       {{"half_magic", "quarter_magic"}},
       {}},
      {"rings",
       "Rings",
       "ring",
       false,
       "",
       {{"power_ring", "charge_ring", "mana_ring", "whisp_ring"}},
       {}},
      {"bottles",
       "Bottles",
       "bottle",
       false,
       "",
       {{"bottle1", "bottle2", "bottle3", "bottle4"}},
       {}},
      {"maple",
       "Maple",
       "maple",
       false,
       "",
       {{"maple_t0", "maple_t1", "maple_t2", "maple_t3"}},
       {}},
      {"slots",
       "Separate slots",
       "optional_mini",
       true,
       "",
       {{"hookshot", "switch_hook"},
        {"fishing_rod", "portal_rod"},
        {"flippers", "zora_mask"},
        {"somaria", "byrna"}},
       {}},
      {"open", "OPEN", "open", false, "open", {}, {}},
      {"landed", "Landed", "landed", false, "landed", {}, {}},
  };

  for (auto& g : groups) {
    if (!g.chains.empty()) {
      std::unordered_set<std::string> seen;
      for (const auto& chain : g.chains) {
        for (const auto& id : chain) {
          if (seen.insert(id).second) {
            g.ids.push_back(id);
          }
        }
      }
    } else if (g.status_filter == "open") {
      for (const auto& e : entries) {
        if (e.is_open) {
          g.ids.push_back(e.id);
        }
      }
    } else if (g.status_filter == "landed") {
      for (const auto& e : entries) {
        if (e.is_landed) {
          g.ids.push_back(e.id);
        }
      }
    }
  }
  return groups;
}

std::vector<OpenCall> BuildDefaultOpenCalls() {
  return {
      {"song-time-trigger",
       "Song of Time second dream: what triggers it (next Dream Hut sleep "
       "after "
       "\"The Sealing War\", or a story flag)?",
       {"song_time", "wisdom_pendant"}},
      {"mask-second-slot",
       "Mask second item slot: what each mask puts in the blank slot, and "
       "which "
       "masks keep sword and shield (Wolf: B-button claw, dig).",
       {"wolf_mask", "deku_mask", "zora_mask", "garo_mask"}},
      {"third-bottle",
       "Bottle 3: where does it move so Bottles 3 and 4 do not both land at "
       "D7?",
       {"bottle3", "bottle4"}},
      {"ice-rod-use",
       "Ice Rod: what is it for? Early Snowpeak climb, Abyss water routes, and "
       "a map-edge rule for frozen water.",
       {"ice_rod", "flippers"}},
      {"goldstar-reward",
       "Goldstar (old man escort on the climb to Glacia Estate): required, or "
       "an optional combat reward?",
       {"ice_rod", "wolf_mask"}},
      {"mask-quests",
       "Quests: Wolf Mask hidden quest line, Bunny Hood quest, and Stone Mask "
       "required or optional.",
       {"wolf_mask", "bunny_hood", "stone_mask", "fd_mask"}},
      {"room-ownership",
       "Room ownership: Abyss Volcanic rooms, Blue Mail cave, Garrison Armory, "
       "Hylian Shield room near D3, and Fortress 0x05C Portal Rod landing.",
       {"byrna", "blue_mail", "gust_jar", "fire_shield", "portal_rod"}},
  };
}

absl::Status LoadPlanningBoardSnapshot(const fs::path& board_dir,
                                       PlanningBoardSnapshot* out) {
  if (out == nullptr) {
    return absl::InvalidArgumentError("Snapshot output pointer is null");
  }
  *out = PlanningBoardSnapshot{};
  out->board_dir = board_dir;
  out->open_calls = BuildDefaultOpenCalls();

  std::error_code ec;
  out->board_dir_exists = !board_dir.empty() && fs::is_directory(board_dir, ec);
  if (!out->board_dir_exists) {
    out->upgrade_groups = BuildDefaultUpgradeGroups(out->entries);
    out->warnings.push_back(board_dir.empty()
                                ? "Planning board directory not resolved."
                                : "Planning board directory missing: " +
                                      board_dir.string());
    return absl::OkStatus();
  }

  // 1. atlas.json (tracker + icons)
  if (auto j_or = ParseJsonFile(board_dir / "atlas.json"); j_or.ok()) {
    const auto& root = *j_or;
    if (root.contains("tracker") && root.at("tracker").is_object()) {
      const auto& tr = root.at("tracker");
      out->tracker_updated = JsonString(tr, "updated");
      out->tracker_description = JsonString(tr, "description");
      if (tr.contains("beats") && tr.at("beats").is_array()) {
        int idx = 0;
        for (const auto& jb : tr.at("beats")) {
          if (!jb.is_object())
            continue;
          TrackerBeat b;
          b.id = JsonString(jb, "id");
          b.act = JsonInt(jb, "act", 1);
          b.label = JsonString(jb, "label");
          b.subtitle = JsonString(jb, "subtitle");
          b.index = idx;
          b.short_label = idx < static_cast<int>(kShortBeatLabels.size())
                              ? kShortBeatLabels[static_cast<size_t>(idx)]
                              : b.id;
          b.needs = idx < static_cast<int>(kBeatNeeds.size())
                        ? kBeatNeeds[static_cast<size_t>(idx)]
                        : "";
          out->beat_index_by_id[b.id] = idx;
          out->beats.push_back(std::move(b));
          ++idx;
        }
      }
      if (tr.contains("entries") && tr.at("entries").is_array()) {
        for (const auto& je : tr.at("entries")) {
          if (!je.is_object())
            continue;
          TrackerEntry e;
          e.id = JsonString(je, "id");
          e.name = JsonString(je, "name");
          e.short_name = MakeShortItemName(e.name);
          e.icon = JsonString(je, "icon");
          e.act = JsonInt(je, "act", 1);
          e.beat = JsonString(je, "beat");
          e.earliest = JsonString(je, "earliest", e.beat);
          e.kind = JsonString(je, "kind", "optional");
          e.location = JsonString(je, "location");
          e.receipt = JsonString(je, "receipt");
          e.sram = JsonString(je, "sram");
          e.note = JsonString(je, "note");
          auto beat_it = out->beat_index_by_id.find(e.beat);
          e.beat_index =
              beat_it != out->beat_index_by_id.end() ? beat_it->second : 0;
          auto early_it = out->beat_index_by_id.find(e.earliest);
          e.earliest_index = early_it != out->beat_index_by_id.end()
                                 ? std::min(early_it->second, e.beat_index)
                                 : e.beat_index;
          const std::string text_lower = absl::AsciiStrToLower(
              absl::StrCat(e.name, " ", e.location, " ", e.note));
          e.is_open = ContainsTokenCaseInsensitive(text_lower, "open") ||
                      ContainsTokenCaseInsensitive(text_lower, "tbd") ||
                      absl::StrContains(text_lower, "awaits");
          e.is_landed = absl::StrContains(text_lower, "landed");
          e.is_event = (e.kind == "maple");

          out->entry_index_by_id[e.id] = out->entries.size();
          out->entries.push_back(std::move(e));
        }
      }
      if (tr.contains("flags") && tr.at("flags").is_array()) {
        for (const auto& jf : tr.at("flags")) {
          if (!jf.is_object())
            continue;
          TrackerFlag fl;
          fl.id = JsonString(jf, "id");
          fl.name = JsonString(jf, "name");
          fl.sram = JsonString(jf, "sram");
          fl.beat = JsonString(jf, "beat");
          fl.clear_through = JsonString(jf, "clear_through");
          fl.evidence = JsonString(jf, "evidence");
          out->flags.push_back(std::move(fl));
        }
      }
      if (tr.contains("early_allowed") && tr.at("early_allowed").is_array()) {
        for (const auto& jea : tr.at("early_allowed")) {
          if (!jea.is_object())
            continue;
          EarlyAllowedEntry ea;
          ea.entry = JsonString(jea, "entry");
          ea.reason = JsonString(jea, "reason");
          out->early_allowed.push_back(std::move(ea));
        }
      }
    }
    if (root.contains("icons") && root.at("icons").is_object()) {
      for (const auto& [k, v] : root.at("icons").items()) {
        if (v.is_string()) {
          out->icon_data_uris[k] = v.get<std::string>();
        }
      }
    }
    out->atlas_loaded = true;
  } else if (!absl::IsNotFound(j_or.status())) {
    out->warnings.push_back(std::string(j_or.status().message()));
  }
  out->upgrade_groups = BuildDefaultUpgradeGroups(out->entries);

  // 2. atlas/index.json
  if (auto j_or = ParseJsonFile(board_dir / "atlas" / "index.json");
      j_or.ok()) {
    const auto& root = *j_or;
    out->atlas_built = JsonString(root, "built");
    out->atlas_rom_sha256 = JsonString(root, "rom_sha256");
    out->atlas_rom_sha1 = JsonString(root, "rom_sha1");
    out->screen_size = std::max(1, JsonInt(root, "screen", 512));

    if (root.contains("worlds") && root.at("worlds").is_array()) {
      for (const auto& jw : root.at("worlds")) {
        if (!jw.is_object())
          continue;
        AtlasWorld w;
        w.id = JsonString(jw, "id");
        w.label = JsonString(jw, "label");
        w.first = JsonString(jw, "first");
        w.first_int = ParseHexDigits(w.first).value_or(0);
        out->worlds.push_back(std::move(w));
      }
    }
    if (root.contains("areas") && root.at("areas").is_array()) {
      for (const auto& ja : root.at("areas")) {
        if (!ja.is_object())
          continue;
        AtlasArea a;
        a.id = absl::AsciiStrToUpper(JsonString(ja, "id"));
        a.world = JsonString(ja, "world");
        a.size = JsonString(ja, "size", "small");
        a.col = JsonInt(ja, "col", 0);
        a.row = JsonInt(ja, "row", 0);
        a.w = std::max(1, JsonInt(ja, "w", 1));
        a.h = std::max(1, JsonInt(ja, "h", 1));
        a.img = JsonString(ja, "img");
        a.sprites = JsonInt(ja, "sprites", 0);
        a.entrances = JsonInt(ja, "entrances", 0);
        a.holes = JsonInt(ja, "holes", 0);
        out->area_index_by_id[a.id] = out->areas.size();
        out->areas.push_back(std::move(a));
      }
    }
    if (root.contains("markers") && root.at("markers").is_array()) {
      for (const auto& jm : root.at("markers")) {
        if (!jm.is_object())
          continue;
        AtlasMarker m;
        m.layer = JsonString(jm, "layer");
        m.world = JsonString(jm, "world");
        m.map = absl::AsciiStrToUpper(JsonString(jm, "map"));
        m.x = JsonFloat(jm, "x", 0.0f);
        m.y = JsonFloat(jm, "y", 0.0f);
        m.id = JsonString(jm, "id");
        m.label = JsonString(jm, "label");
        m.detail = JsonString(jm, "detail");
        m.room = absl::AsciiStrToUpper(JsonString(jm, "room"));
        m.dest_area = absl::AsciiStrToUpper(JsonString(jm, "dest_area"));
        m.dest_map = absl::AsciiStrToUpper(JsonString(jm, "dest_map"));
        if (jm.contains("phase") && !jm.at("phase").is_null()) {
          m.phase = JsonInt(jm, "phase", -1);
        }
        m.cat = JsonString(jm, "cat");
        m.cat_src = JsonString(jm, "cat_src");
        out->markers.push_back(std::move(m));
      }
    }
    if (root.contains("rooms") && root.at("rooms").is_array()) {
      for (const auto& jr : root.at("rooms")) {
        if (!jr.is_object())
          continue;
        AtlasRoom r;
        r.id = absl::AsciiStrToUpper(JsonString(jr, "id"));
        r.id_int = ParseHexDigits(r.id).value_or(0);
        r.label = JsonString(jr, "label");
        r.dungeon = JsonString(jr, "dungeon");
        r.img = JsonString(jr, "img");
        r.gfx = JsonString(jr, "gfx");
        r.img_rom = JsonString(jr, "img_rom");
        r.err = JsonString(jr, "err");
        if (jr.contains("chests") && jr.at("chests").is_array()) {
          for (const auto& jc : jr.at("chests")) {
            if (!jc.is_object())
              continue;
            AtlasRoomChest ch;
            ch.item = JsonString(jc, "item");
            ch.big = JsonBool(jc, "big", false);
            ch.vanilla_name = JsonString(jc, "vanilla_name");
            r.chests.push_back(std::move(ch));
          }
        }
        if (jr.contains("sprites") && jr.at("sprites").is_array()) {
          for (const auto& js : jr.at("sprites")) {
            if (!js.is_object())
              continue;
            AtlasRoomSprite sp;
            sp.id = JsonString(js, "id");
            sp.x = JsonInt(js, "x", 0);
            sp.y = JsonInt(js, "y", 0);
            sp.name = JsonString(js, "name");
            sp.cat = JsonString(js, "cat", "enemy");
            sp.cat_src = JsonString(js, "cat_src");
            r.sprites.push_back(std::move(sp));
          }
        }
        out->room_index_by_id[r.id] = out->rooms.size();
        out->rooms.push_back(std::move(r));
      }
    }
    out->index_loaded = true;
  } else if (!absl::IsNotFound(j_or.status())) {
    out->warnings.push_back(std::string(j_or.status().message()));
  }

  // 3. pins.json
  if (auto j_or = ParseJsonFile(board_dir / "pins.json"); j_or.ok()) {
    if (j_or->is_array()) {
      for (const auto& jp : *j_or) {
        if (!jp.is_object())
          continue;
        AtlasPin p;
        p.id = JsonString(jp, "id");
        p.world = JsonString(jp, "world", "kalyxo");
        p.x = JsonFloat(jp, "x", 0.0f);
        p.y = JsonFloat(jp, "y", 0.0f);
        p.kind = JsonString(jp, "kind", "note");
        p.text = JsonString(jp, "text");
        p.author = JsonString(jp, "author", "scawful");
        p.ts = JsonString(jp, "ts");
        p.done = JsonBool(jp, "done", false);
        p.ref = JsonString(jp, "ref");
        p.review_status = JsonString(jp, "review_status");
        p.raw_json = jp.dump();
        out->pins.push_back(std::move(p));
      }
      out->pins_loaded = true;
    } else {
      out->warnings.push_back("pins.json is not a JSON array");
    }
  } else if (!absl::IsNotFound(j_or.status())) {
    out->warnings.push_back(std::string(j_or.status().message()));
  }

  // 4. regions.json
  if (auto j_or = ParseJsonFile(board_dir / "regions.json"); j_or.ok()) {
    if (j_or->is_array()) {
      for (const auto& jr : *j_or) {
        if (!jr.is_object())
          continue;
        AtlasRegion reg;
        reg.id = JsonString(jr, "id");
        reg.name = JsonString(jr, "name");
        reg.type = JsonString(jr, "type");
        reg.maps = JsonStringArray(jr, "maps");
        reg.revision = JsonInt(jr, "revision", 1);
        out->regions.push_back(std::move(reg));
      }
      out->regions_loaded = true;
    } else {
      out->warnings.push_back("regions.json is not a JSON array");
    }
  } else if (!absl::IsNotFound(j_or.status())) {
    out->warnings.push_back(std::string(j_or.status().message()));
  }

  // 5. world_life.json
  if (auto j_or = ParseJsonFile(board_dir / "world_life.json"); j_or.ok()) {
    const auto& root = *j_or;
    if (root.contains("quests") && root.at("quests").is_array()) {
      for (const auto& jq : root.at("quests")) {
        if (!jq.is_object())
          continue;
        WorldQuest q;
        q.quest_id = JsonString(jq, "quest_id");
        q.label = JsonString(jq, "label");
        q.category = JsonString(jq, "category");
        q.status = JsonString(jq, "status");
        q.sram_address = JsonString(jq, "sram_address");
        q.bitmask = JsonString(jq, "bitmask");
        q.sram_symbol = JsonString(jq, "sram_symbol");
        q.map_keys = JsonStringArray(jq, "map_keys");
        q.has_schedule = JsonBool(jq, "has_schedule", false);
        q.notes = JsonString(jq, "notes");
        if (jq.contains("sram_claims") && jq.at("sram_claims").is_array()) {
          for (const auto& jc : jq.at("sram_claims")) {
            if (!jc.is_object())
              continue;
            QuestSramClaim c;
            c.symbol = JsonString(jc, "symbol");
            c.address = JsonString(jc, "address");
            c.bitmask = JsonString(jc, "bitmask");
            c.bit_const = JsonString(jc, "bit_const");
            c.exclusive = JsonBool(jc, "exclusive", false);
            c.ownership_mode = JsonString(jc, "ownership_mode");
            q.sram_claims.push_back(std::move(c));
          }
        }
        if (jq.contains("npcs") && jq.at("npcs").is_array()) {
          for (const auto& jn : jq.at("npcs")) {
            if (!jn.is_object())
              continue;
            QuestNpcRef ref;
            ref.npc_id = JsonString(jn, "npc_id");
            ref.label = JsonString(jn, "label");
            ref.icon_url = JsonString(jn, "icon_url");
            ref.has_schedule = JsonBool(jn, "has_schedule", false);
            ref.schedule_summary = JsonString(jn, "schedule_summary");
            q.npcs.push_back(std::move(ref));
          }
        }
        if (jq.contains("stages") && jq.at("stages").is_array()) {
          for (const auto& js : jq.at("stages")) {
            if (!js.is_object())
              continue;
            QuestStage st;
            st.stage_id = JsonString(js, "stage_id");
            st.label = JsonString(js, "label");
            st.npc_id = JsonString(js, "npc_id");
            st.npc_label = JsonString(js, "npc_label");
            st.location_kind = JsonString(js, "location_kind");
            st.location_id = JsonString(js, "location_id");
            st.map_key = JsonString(js, "map_key");
            st.map_label = JsonString(js, "map_label");
            st.map_img = JsonString(js, "map_img");
            q.stages.push_back(std::move(st));
          }
        }
        out->quests.push_back(std::move(q));
      }
    }
    if (root.contains("trading_chain") && root.at("trading_chain").is_array()) {
      for (const auto& jt : root.at("trading_chain")) {
        if (!jt.is_object())
          continue;
        TradingStep t;
        t.step = JsonInt(jt, "step", 0);
        t.hex = JsonString(jt, "hex");
        t.item_label = JsonString(jt, "item_label");
        t.const_name = JsonString(jt, "const");
        t.npc_id = JsonString(jt, "npc_id");
        t.npc_label = JsonString(jt, "npc_label");
        t.icon_url = JsonString(jt, "icon_url");
        t.is_dedicated_npc = JsonBool(jt, "is_dedicated_npc", false);
        t.map_key = JsonString(jt, "map_key");
        t.map_label = JsonString(jt, "map_label");
        t.map_img = JsonString(jt, "map_img");
        t.status = JsonString(jt, "status");
        t.stage_label = JsonString(jt, "stage_label");
        if (jt.contains("schedule")) {
          t.schedule = ParseScheduleArray(jt.at("schedule"));
        }
        if (jt.contains("messages")) {
          t.messages = ParseMessagesArray(jt.at("messages"));
        }
        out->trading_chain.push_back(std::move(t));
      }
    }
    if (root.contains("npcs") && root.at("npcs").is_array()) {
      for (const auto& jn : root.at("npcs")) {
        if (!jn.is_object())
          continue;
        WorldNpc n;
        n.npc_id = JsonString(jn, "npc_id");
        n.label = JsonString(jn, "label");
        n.sprite_id = JsonString(jn, "sprite_id");
        n.subtype_hex = JsonString(jn, "subtype_hex");
        n.npc_role = JsonString(jn, "npc_role");
        n.region = JsonString(jn, "region");
        n.status = JsonString(jn, "status");
        n.icon_url = JsonString(jn, "icon_url");
        if (jn.contains("schedule")) {
          n.schedule = ParseScheduleArray(jn.at("schedule"));
        }
        n.map_keys = JsonStringArray(jn, "map_keys");
        n.quest_ids = JsonStringArray(jn, "quest_ids");
        n.sram_flags = JsonStringArray(jn, "sram_flags");
        n.source_asm = JsonString(jn, "source_asm");
        n.notes = JsonString(jn, "notes");
        if (jn.contains("messages")) {
          n.messages = ParseMessagesArray(jn.at("messages"));
        }
        out->npcs.push_back(std::move(n));
      }
    }
    out->scheduled_npc_ids = JsonStringArray(root, "scheduled_npcs");
    out->areas_with_day_night_diff =
        JsonStringArray(root, "areas_with_day_night_diff");
    if (root.contains("maps") && root.at("maps").is_object()) {
      for (const auto& [mk, jm] : root.at("maps").items()) {
        if (!jm.is_object())
          continue;
        WorldLifeMapDiff m;
        m.map_key = JsonString(jm, "key", mk);
        m.kind = JsonString(jm, "kind");
        m.id = JsonString(jm, "id");
        m.label = JsonString(jm, "label");
        m.world = JsonString(jm, "world");
        m.img = JsonString(jm, "img");
        if (jm.contains("phases") && jm.at("phases").is_object()) {
          const auto& ph = jm.at("phases");
          if (ph.contains("0") && ph.at("0").is_array()) {
            m.intro_count = static_cast<int>(ph.at("0").size());
          }
          if (ph.contains("1") && ph.at("1").is_array()) {
            m.day_count = static_cast<int>(ph.at("1").size());
          }
          if (ph.contains("2") && ph.at("2").is_array()) {
            m.night_count = static_cast<int>(ph.at("2").size());
          }
        }
        if (jm.contains("scheduled_npcs") &&
            jm.at("scheduled_npcs").is_array()) {
          m.scheduled_npc_count =
              static_cast<int>(jm.at("scheduled_npcs").size());
        }
        if (jm.contains("night_diff") && jm.at("night_diff").is_object()) {
          const auto& nd = jm.at("night_diff");
          m.has_diff = JsonBool(nd, "has_diff", false);
          auto parse_diff_arr = [](const json& arr) {
            std::vector<NightDiffEntry> list;
            if (!arr.is_array())
              return list;
            for (const auto& x : arr) {
              if (!x.is_object())
                continue;
              NightDiffEntry de;
              de.id = JsonString(x, "id");
              de.name = JsonString(x, "name");
              de.category = JsonString(x, "category");
              de.delta = JsonInt(x, "delta", 0);
              list.push_back(std::move(de));
            }
            return list;
          };
          if (nd.contains("added")) {
            m.added = parse_diff_arr(nd.at("added"));
          }
          if (nd.contains("removed")) {
            m.removed = parse_diff_arr(nd.at("removed"));
          }
        }
        out->world_life_maps.push_back(std::move(m));
      }
      std::sort(out->world_life_maps.begin(), out->world_life_maps.end(),
                [](const WorldLifeMapDiff& a, const WorldLifeMapDiff& b) {
                  return a.map_key < b.map_key;
                });
    }
    out->world_life_loaded = true;
  } else if (!absl::IsNotFound(j_or.status())) {
    out->warnings.push_back(std::string(j_or.status().message()));
  }

  // 6. updates.jsonl (agent update feed, newest first)
  {
    const fs::path updates_path = board_dir / "updates.jsonl";
    std::error_code updates_ec;
    if (fs::exists(updates_path, updates_ec) && !updates_ec) {
      std::ifstream in(updates_path, std::ios::binary);
      if (!in.is_open()) {
        out->warnings.push_back("Cannot open updates.jsonl: " +
                                updates_path.string());
      } else {
        std::string line;
        while (std::getline(in, line)) {
          const std::string_view trimmed = absl::StripAsciiWhitespace(line);
          if (trimmed.empty()) {
            continue;
          }
          json ju = json::parse(trimmed, nullptr, /*allow_exceptions=*/false);
          if (ju.is_discarded() || !ju.is_object()) {
            out->warnings.push_back("Malformed line in updates.jsonl skipped");
            continue;
          }
          PlanningBoardUpdate u;
          u.id = JsonString(ju, "id");
          u.ts = JsonString(ju, "ts");
          u.agent = JsonString(ju, "agent");
          u.status = NormalizeUpdateStatus(JsonString(ju, "status", "note"));
          u.text = JsonString(ju, "text");
          u.ids = JsonStringArray(ju, "ids");
          u.ref = JsonString(ju, "ref");
          u.board = JsonString(ju, "board");
          if (u.board.empty() && ju.contains("review_board") &&
              ju.at("review_board").is_object()) {
            const auto& rb = ju.at("review_board");
            u.board = JsonString(rb, "id");
            if (u.board.empty()) {
              u.board = JsonString(rb, "board");
            }
          }
          u.folder = JsonString(ju, "folder");
          out->updates.push_back(std::move(u));
        }
        // Reverse file order before stable_sort so equal/empty timestamps stay
        // newest-first as appended to the ledger.
        std::reverse(out->updates.begin(), out->updates.end());
        std::stable_sort(
            out->updates.begin(), out->updates.end(),
            [](const PlanningBoardUpdate& a, const PlanningBoardUpdate& b) {
              return a.ts > b.ts;
            });
        out->updates_loaded = true;
      }
    }
  }

  return absl::OkStatus();
}

namespace {

absl::Status WriteJsonArrayAtomically(const fs::path& target_path,
                                      const json& array_json) {
  std::error_code ec;
  fs::create_directories(target_path.parent_path(), ec);
  if (ec) {
    return absl::InternalError(absl::StrCat("Failed to create directory for ",
                                            target_path.string(), ": ",
                                            ec.message()));
  }
  static std::atomic<uint64_t> tmp_seq{1};
  const fs::path tmp_path =
      target_path.parent_path() /
      absl::StrFormat("%s.tmp.%llu", target_path.filename().string(),
                      static_cast<unsigned long long>(tmp_seq.fetch_add(1)));
  {
    std::ofstream out(tmp_path, std::ios::binary | std::ios::trunc);
    if (!out.is_open()) {
      return absl::PermissionDeniedError("Cannot open temp file: " +
                                         tmp_path.string());
    }
    const std::string serialized = array_json.dump(1) + "\n";
    out.write(serialized.data(),
              static_cast<std::streamsize>(serialized.size()));
    out.flush();
    if (!out.good()) {
      out.close();
      fs::remove(tmp_path, ec);
      return absl::InternalError("Failed writing temp pin file: " +
                                 tmp_path.string());
    }
  }
  fs::rename(tmp_path, target_path, ec);
  if (ec) {
    fs::remove(tmp_path, ec);
    return absl::InternalError(absl::StrCat(
        "Atomic rename failed for ", target_path.string(), ": ", ec.message()));
  }
  return absl::OkStatus();
}

}  // namespace

absl::Status SaveAtlasPin(const fs::path& board_dir, const AtlasPin& pin,
                          AtlasPin* saved_out) {
  if (board_dir.empty()) {
    return absl::InvalidArgumentError("Planning board directory is empty");
  }
  const fs::path pins_path = board_dir / "pins.json";
  json arr = json::array();
  std::error_code ec;
  if (fs::exists(pins_path, ec) && !ec) {
    auto parsed = ParseJsonFile(pins_path);
    if (!parsed.ok()) {
      return parsed.status();
    }
    if (!parsed->is_array()) {
      return absl::InvalidArgumentError("pins.json must be a JSON array");
    }
    arr = std::move(*parsed);
  }

  AtlasPin normalized = pin;
  if (normalized.id.empty()) {
    normalized.id = GeneratePinId();
  }
  if (normalized.ts.empty()) {
    normalized.ts = CurrentUtcIsoTimestamp();
  }
  if (normalized.kind.empty()) {
    normalized.kind = "note";
  }
  if (normalized.author.empty()) {
    normalized.author = "scawful";
  }
  if (normalized.world.empty()) {
    normalized.world = "kalyxo";
  }

  json* target_obj = nullptr;
  for (auto& entry : arr) {
    if (entry.is_object() && JsonString(entry, "id") == normalized.id) {
      target_obj = &entry;
      break;
    }
  }
  if (target_obj == nullptr) {
    json fresh = json::object();
    if (!normalized.raw_json.empty()) {
      try {
        json parsed_raw = json::parse(normalized.raw_json);
        if (parsed_raw.is_object()) {
          fresh = std::move(parsed_raw);
        }
      } catch (...) {}
    }
    arr.push_back(std::move(fresh));
    target_obj = &arr.back();
  }

  (*target_obj)["id"] = normalized.id;
  (*target_obj)["world"] = normalized.world;
  (*target_obj)["x"] = std::lround(normalized.x);
  (*target_obj)["y"] = std::lround(normalized.y);
  (*target_obj)["kind"] = normalized.kind;
  (*target_obj)["text"] = normalized.text;
  (*target_obj)["author"] = normalized.author;
  (*target_obj)["ts"] = normalized.ts;
  (*target_obj)["done"] = normalized.done;
  if (!normalized.ref.empty()) {
    (*target_obj)["ref"] = normalized.ref;
  }
  if (!normalized.review_status.empty()) {
    (*target_obj)["review_status"] = normalized.review_status;
  }

  normalized.raw_json = target_obj->dump();
  auto write_status = WriteJsonArrayAtomically(pins_path, arr);
  if (!write_status.ok()) {
    return write_status;
  }
  if (saved_out != nullptr) {
    *saved_out = std::move(normalized);
  }
  return absl::OkStatus();
}

absl::Status ToggleAtlasPinDone(const fs::path& board_dir,
                                const std::string& pin_id, bool* new_done_out) {
  if (board_dir.empty() || pin_id.empty()) {
    return absl::InvalidArgumentError(
        "board_dir and pin_id are required to toggle pin");
  }
  const fs::path pins_path = board_dir / "pins.json";
  auto parsed = ParseJsonFile(pins_path);
  if (!parsed.ok()) {
    return parsed.status();
  }
  if (!parsed->is_array()) {
    return absl::InvalidArgumentError("pins.json must be a JSON array");
  }
  json& arr = *parsed;
  for (auto& entry : arr) {
    if (entry.is_object() && JsonString(entry, "id") == pin_id) {
      const bool next_done = !JsonBool(entry, "done", false);
      entry["done"] = next_done;
      auto status = WriteJsonArrayAtomically(pins_path, arr);
      if (status.ok() && new_done_out != nullptr) {
        *new_done_out = next_done;
      }
      return status;
    }
  }
  return absl::NotFoundError("Pin id not found: " + pin_id);
}

// ============================================================================
// Navigation Target Extraction
// ============================================================================

std::string FormatMapHexId(int map_id) {
  return ToUpperHexPadded(std::max(0, map_id), 2);
}

std::string FormatRoomHexId(int room_id) {
  return ToUpperHexPadded(std::max(0, room_id), 3);
}

std::vector<NavigationTarget> ExtractNavigationTargets(
    const std::string& location_or_text, const core::HackManifest* manifest,
    const std::string& hint_beat_id) {
  std::vector<NavigationTarget> targets;
  std::unordered_set<std::string> seen;
  auto add_target = [&](NavigationTarget::Kind kind, const std::string& target,
                        const std::string& label, int numeric_id) {
    if (target.empty() || !seen.insert(target).second) {
      return;
    }
    targets.push_back(NavigationTarget{kind, target, label, numeric_id});
  };
  auto add_room = [&](int room_id, const std::string& custom_label = "") {
    if (room_id < 0 || room_id > 0x13F) {
      return;
    }
    const std::string hex = FormatRoomHexId(room_id);
    add_target(NavigationTarget::Kind::kDungeonRoom, "room:0x" + hex,
               custom_label.empty() ? ("Room $" + hex) : custom_label, room_id);
  };
  auto add_ow = [&](int map_id, const std::string& custom_label = "") {
    if (map_id < 0 || map_id >= 0xC0) {
      return;
    }
    const std::string hex = FormatMapHexId(map_id);
    add_target(NavigationTarget::Kind::kOverworldMap, "ow:0x" + hex,
               custom_label.empty() ? ("OW $" + hex) : custom_label, map_id);
  };
  auto add_dungeon = [&](const std::string& id_or_name,
                         const std::string& label) {
    add_target(NavigationTarget::Kind::kDungeonArea, "dungeon:" + id_or_name,
               label, -1);
  };

  const std::string lower = absl::AsciiStrToLower(location_or_text);

  // 1. Scan explicit "ow:0xXX", "map:0xXX", "room:0xXXX", "0x...", "$..."
  const size_t n = location_or_text.size();
  for (size_t i = 0; i < n; ++i) {
    // Explicit prefixed targets like room:0x04B or ow:0x3A or ow:3A
    if ((i + 5 < n &&
         absl::StartsWith(std::string_view(lower).substr(i), "room:")) ||
        (i + 3 < n &&
         absl::StartsWith(std::string_view(lower).substr(i), "ow:")) ||
        (i + 4 < n &&
         absl::StartsWith(std::string_view(lower).substr(i), "map:"))) {
      const bool is_room = lower[i] == 'r';
      size_t p = location_or_text.find(':', i) + 1;
      if (p + 1 < n && location_or_text[p] == '0' &&
          (location_or_text[p + 1] == 'x' || location_or_text[p + 1] == 'X')) {
        p += 2;
      } else if (p < n && location_or_text[p] == '$') {
        p += 1;
      }
      size_t end = p;
      while (end < n &&
             std::isxdigit(static_cast<unsigned char>(location_or_text[end]))) {
        ++end;
      }
      if (end > p) {
        if (auto val = ParseHexDigits(
                std::string_view(location_or_text).substr(p, end - p))) {
          if (is_room) {
            add_room(*val);
          } else {
            add_ow(*val);
          }
          i = end - 1;
          continue;
        }
      }
    }

    const bool is_0x =
        (i + 2 < n && location_or_text[i] == '0' &&
         (location_or_text[i + 1] == 'x' || location_or_text[i + 1] == 'X') &&
         (i == 0 ||
          !std::isalnum(static_cast<unsigned char>(location_or_text[i - 1]))));
    const bool is_dollar = (location_or_text[i] == '$');
    if (!is_0x && !is_dollar) {
      continue;
    }
    const size_t digits_start = i + (is_0x ? 2 : 1);
    size_t digits_end = digits_start;
    while (digits_end < n && std::isxdigit(static_cast<unsigned char>(
                                 location_or_text[digits_end]))) {
      ++digits_end;
    }
    const size_t digit_len = digits_end - digits_start;
    if (digit_len == 0 || digit_len > 4) {
      // Skip 5-6 hex digit SRAM addresses like $7EF357
      continue;
    }
    if (digits_end < n && std::isalnum(static_cast<unsigned char>(
                              location_or_text[digits_end]))) {
      continue;
    }

    const auto parsed = ParseHexDigits(
        std::string_view(location_or_text).substr(digits_start, digit_len));
    if (!parsed.has_value()) {
      continue;
    }

    const size_t ctx_start = i > 18 ? i - 18 : 0;
    const std::string pre_ctx = absl::AsciiStrToLower(
        location_or_text.substr(ctx_start, i - ctx_start));
    const std::string post_ctx = absl::AsciiStrToLower(location_or_text.substr(
        digits_end, std::min<size_t>(14, n - digits_end)));

    // Guard against non-location hex tokens (SRAM, OOSD indices, sprite subs,
    // Maple event hex, receipts).
    if (absl::StrContains(pre_ctx, "oosd") ||
        absl::StrContains(pre_ctx, "receipt") ||
        absl::StrContains(pre_ctx, "maple") ||
        absl::StrContains(pre_ctx, "$7e") ||
        absl::StrContains(pre_ctx, "$7f") ||
        absl::StrContains(post_ctx, " sub")) {
      i = digits_end - 1;
      continue;
    }
    const bool explicit_ow = absl::StrContains(pre_ctx, "ow ") ||
                             absl::StrContains(pre_ctx, "ow$") ||
                             absl::StrContains(pre_ctx, "abyss ") ||
                             absl::StrContains(pre_ctx, "lyra ");
    const bool explicit_room = absl::StrContains(pre_ctx, "rm ") ||
                               absl::StrContains(pre_ctx, "room ");

    if (explicit_ow && *parsed < 0xC0) {
      add_ow(*parsed);
    } else if (explicit_room && *parsed <= 0x13F) {
      add_room(*parsed);
    } else if (digit_len >= 3 && *parsed <= 0x13F) {
      add_room(*parsed);
    } else if (digit_len == 2) {
      if (*parsed >= 0xC0 && *parsed <= 0x13F) {
        add_room(*parsed);
      } else if (*parsed < 0xC0 &&
                 (is_dollar || absl::StrContains(post_ctx, " "))) {
        add_ow(*parsed);
      }
    }
    i = digits_end - 1;
  }

  // 2. Named dungeons and shrines
  struct DungeonMatchRule {
    const char* token;
    const char* dungeon_id;
    const char* label;
  };
  static constexpr std::array<DungeonMatchRule, 20> kDungeonRules = {{
      {"mushroom grotto", "D1", "D1 Mushroom Grotto"},
      {"d1", "D1", "D1 Mushroom Grotto"},
      {"tail palace", "D2", "D2 Tail Palace"},
      {"d2", "D2", "D2 Tail Palace"},
      {"kalyxo castle", "D3", "D3 Kalyxo Castle"},
      {"d3", "D3", "D3 Kalyxo Castle"},
      {"zora temple", "D4", "D4 Zora Temple"},
      {"d4", "D4", "D4 Zora Temple"},
      {"glacia", "D5", "D5 Glacia Estate"},
      {"d5", "D5", "D5 Glacia Estate"},
      {"goron mines", "D6", "D6 Goron Mines"},
      {"d6", "D6", "D6 Goron Mines"},
      {"dread galleon", "D7", "D7 Dread Galleon"},
      {"dragon ship", "D7", "D7 Dragon Ship"},
      {"d7", "D7", "D7 Dragon Ship"},
      {"aether spire", "D8", "D8 Sky Tower"},
      {"sky tower", "D8", "D8 Sky Tower"},
      {"d8", "D8", "D8 Sky Tower"},
      {"shrine of wisdom", "Shrine of Wisdom", "S1 Shrine of Wisdom"},
      {"shrine of power", "Shrine of Power", "S2 Shrine of Power"},
  }};
  for (const auto& rule : kDungeonRules) {
    if (ContainsTokenCaseInsensitive(lower, rule.token)) {
      add_dungeon(rule.dungeon_id, rule.label);
    }
  }
  if (ContainsTokenCaseInsensitive(lower, "s1")) {
    add_dungeon("Shrine of Wisdom", "S1 Shrine of Wisdom");
  }
  if (ContainsTokenCaseInsensitive(lower, "s2")) {
    add_dungeon("Shrine of Power", "S2 Shrine of Power");
  }
  if (ContainsTokenCaseInsensitive(lower, "s3") ||
      ContainsTokenCaseInsensitive(lower, "shrine of courage")) {
    add_dungeon("Shrine of Courage", "S3 Shrine of Courage");
  }
  if (ContainsTokenCaseInsensitive(lower, "fortress of secrets") ||
      ContainsTokenCaseInsensitive(lower, "fortress")) {
    add_dungeon("Fortress of Secrets", "Fortress of Secrets");
  }
  if (ContainsTokenCaseInsensitive(lower, "hall of secrets") ||
      ContainsTokenCaseInsensitive(lower, "hos")) {
    add_dungeon("Hall of Secrets", "Hall of Secrets");
  }

  // 3. Well-known Oracle of Secrets landmark fallbacks
  struct OwKeywordRule {
    const char* keyword;
    int map_id;
    const char* label;
  };
  static constexpr std::array<OwKeywordRule, 14> kOwKeywordRules = {{
      {"docks", 0x30, "OW $30 Kalyxo Docks"},
      {"loom beach", 0x33, "OW $33 Loom Beach"},
      {"intro", 0x33, "OW $33 Loom Beach"},
      {"wayward", 0x23, "OW $23 Wayward Village"},
      {"village library", 0x23, "OW $23 Wayward Village"},
      {"toto ranch", 0x00, "OW $00 Toto Ranch"},
      {"witch hut", 0x0D, "OW $0D Witch Hut"},
      {"tail pond", 0x2D, "OW $2D Tail Pond"},
      {"graveyard", 0x0F, "OW $0F Graveyard"},
      {"forest of dreams", 0x50, "OW $50 Forest of Dreams"},
      {"garrison", 0x83, "OW $83 Hyrule Garrison"},
      {"fishing village", 0xA0, "OW $A0 Lyra Fishing Village"},
      {"lyra sea", 0xA0, "OW $A0 Lyra Sea"},
      {"desert", 0x36, "OW $36 Red Rock Desert"},
  }};
  for (const auto& rule : kOwKeywordRules) {
    if (ContainsTokenCaseInsensitive(lower, rule.keyword)) {
      add_ow(rule.map_id, rule.label);
    }
  }

  // 4. Optional HackManifest matches (overworld areas, dungeon names, story)
  if (manifest != nullptr &&
      (manifest->loaded() || manifest->HasProjectRegistry())) {
    for (const auto& area : manifest->project_registry().overworld_areas) {
      if (!area.name.empty() && area.area_id >= 0 && area.area_id < 0xC0 &&
          ContainsTokenCaseInsensitive(lower, area.name)) {
        add_ow(area.area_id,
               absl::StrFormat("OW $%02X %s", area.area_id, area.name));
      }
    }
    for (const auto& d : manifest->project_registry().dungeons) {
      if (!d.name.empty() && ContainsTokenCaseInsensitive(lower, d.name)) {
        add_dungeon(d.id.empty() ? d.name : d.id, d.name);
      }
    }
    const auto& graph = manifest->project_registry().story_events;
    if (graph.loaded()) {
      const std::string beat_lower = absl::AsciiStrToLower(hint_beat_id);
      for (const auto& node : graph.nodes()) {
        const std::string nid_lower = absl::AsciiStrToLower(node.id);
        const std::string nname_lower = absl::AsciiStrToLower(node.name);
        const bool match_beat =
            !beat_lower.empty() && (nid_lower == beat_lower ||
                                    absl::StrContains(beat_lower, nid_lower));
        const bool match_text =
            !node.name.empty() &&
            ContainsTokenCaseInsensitive(lower, nname_lower);
        if (match_beat || match_text) {
          add_target(NavigationTarget::Kind::kStoryEvent, "story:" + node.id,
                     "Story: " + node.name, -1);
        }
      }
    }
  }

  return targets;
}

std::vector<NavigationTarget> ExtractNavigationTargetsForEntry(
    const TrackerEntry& entry, const core::HackManifest* manifest) {
  std::string combined = entry.location;
  if (!entry.note.empty()) {
    absl::StrAppend(&combined, " ", entry.note);
  }
  return ExtractNavigationTargets(combined, manifest, entry.beat);
}

std::vector<NavigationTarget> ExtractNavigationTargetsForBeat(
    const TrackerBeat& beat, const std::vector<TrackerEntry>& entries,
    const core::HackManifest* manifest) {
  std::vector<NavigationTarget> result;
  std::unordered_set<std::string> seen;
  auto push_all = [&](const std::vector<NavigationTarget>& list) {
    for (const auto& t : list) {
      if (seen.insert(t.target).second) {
        result.push_back(t);
      }
    }
  };
  push_all(ExtractNavigationTargets(
      absl::StrCat(beat.label, " ", beat.subtitle), manifest, beat.id));
  for (const auto& entry : entries) {
    if (entry.beat == beat.id) {
      push_all(ExtractNavigationTargetsForEntry(entry, manifest));
    }
  }
  return result;
}

std::vector<NavigationTarget> ExtractNavigationTargetsForQuest(
    const WorldQuest& quest, const core::HackManifest* manifest) {
  std::vector<NavigationTarget> result;
  std::unordered_set<std::string> seen;
  auto push_all = [&](const std::vector<NavigationTarget>& list) {
    for (const auto& t : list) {
      if (seen.insert(t.target).second) {
        result.push_back(t);
      }
    }
  };
  for (const auto& mk : quest.map_keys) {
    push_all(ExtractNavigationTargets(mk, manifest));
  }
  for (const auto& st : quest.stages) {
    push_all(ExtractNavigationTargets(
        absl::StrCat(st.map_key, " ", st.location_id, " ", st.map_label),
        manifest));
  }
  push_all(ExtractNavigationTargets(absl::StrCat(quest.label, " ", quest.notes),
                                    manifest));
  return result;
}

std::vector<NavigationTarget> ExtractNavigationTargetsForTradingStep(
    const TradingStep& step, const core::HackManifest* manifest) {
  return ExtractNavigationTargets(
      absl::StrCat(step.map_key, " ", step.map_label, " ", step.stage_label),
      manifest);
}

const AtlasArea* FindAreaForOverworldMap(const PlanningBoardSnapshot& snapshot,
                                         int map_id) {
  if (map_id < 0 || map_id >= 0xC0) {
    return nullptr;
  }
  std::string world_id;
  int first_int = 0;
  if (!snapshot.worlds.empty()) {
    for (const auto& w : snapshot.worlds) {
      if (map_id >= w.first_int && map_id < w.first_int + 64) {
        world_id = w.id;
        first_int = w.first_int;
        break;
      }
    }
  }
  if (world_id.empty()) {
    if (map_id < 0x40) {
      world_id = "kalyxo";
      first_int = 0x00;
    } else if (map_id < 0x80) {
      world_id = "abyss";
      first_int = 0x40;
    } else {
      world_id = "special";
      first_int = 0x80;
    }
  }
  const int local = map_id - first_int;
  const int col = local % 8;
  const int row = local / 8;
  for (const auto& area : snapshot.areas) {
    if (area.world == world_id && col >= area.col && col < area.col + area.w &&
        row >= area.row && row < area.row + area.h) {
      return &area;
    }
  }
  return snapshot.FindArea(FormatMapHexId(map_id));
}

const AtlasArea* FindAreaAtWorldPixel(const PlanningBoardSnapshot& snapshot,
                                      const std::string& world, float x,
                                      float y) {
  const float s = static_cast<float>(std::max(1, snapshot.screen_size));
  const int col = static_cast<int>(std::floor(x / s));
  const int row = static_cast<int>(std::floor(y / s));
  if (col < 0 || col >= 8 || row < 0 || row >= 8) {
    return nullptr;
  }
  for (const auto& area : snapshot.areas) {
    if (area.world == world && col >= area.col && col < area.col + area.w &&
        row >= area.row && row < area.row + area.h) {
      return &area;
    }
  }
  return nullptr;
}

std::optional<int> OverworldMapIdFromWorldPixel(
    const PlanningBoardSnapshot& snapshot, const std::string& world, float x,
    float y) {
  if (world == "dungeon" || x < 0.0f || y < 0.0f) {
    return std::nullopt;
  }
  const float s = static_cast<float>(std::max(1, snapshot.screen_size));
  const int col = static_cast<int>(std::floor(x / s));
  const int row = static_cast<int>(std::floor(y / s));
  if (col < 0 || col >= 8 || row < 0 || row >= 8) {
    return std::nullopt;
  }
  int first_int = -1;
  for (const auto& w : snapshot.worlds) {
    if (w.id == world) {
      first_int = w.first_int;
      break;
    }
  }
  if (first_int < 0) {
    const std::string lower = absl::AsciiStrToLower(world);
    if (lower == "kalyxo" || lower == "light" || lower == "lw") {
      first_int = 0x00;
    } else if (lower == "abyss" || lower == "dark" || lower == "dw") {
      first_int = 0x40;
    } else if (lower == "special" || lower == "sw") {
      first_int = 0x80;
    } else {
      return std::nullopt;
    }
  }
  return first_int + row * 8 + col;
}

std::optional<int> RoomNumericIdFromDungeonPixel(float x, float y) {
  if (x < 0.0f || y < 0.0f) {
    return std::nullopt;
  }
  constexpr float kRoomSize = 512.0f;
  const int col =
      std::max(0, std::min(15, static_cast<int>(std::floor(x / kRoomSize))));
  const int row = std::max(0, static_cast<int>(std::floor(y / kRoomSize)));
  return row * 16 + col;
}

std::string RoomIdFromDungeonPixel(float x, float y) {
  constexpr float kRoomSize = 512.0f;
  const int col =
      std::max(0, std::min(15, static_cast<int>(std::floor(x / kRoomSize))));
  const int row = std::max(0, static_cast<int>(std::floor(y / kRoomSize)));
  const int room_num = row * 16 + col;
  return FormatRoomHexId(room_num);
}

// ============================================================================
// Pure Testable Graph & Atlas Geometry
// ============================================================================

BeatPhaseGraphLayout ComputeBeatPhaseGraphLayout(
    const PlanningBoardSnapshot& snapshot, float column_width, float column_gap,
    float card_height, float card_gap, float header_height) {
  BeatPhaseGraphLayout layout;
  if (snapshot.beats.empty()) {
    return layout;
  }

  constexpr float kActBannerH = 38.0f;
  constexpr float kActGapY = 10.0f;
  constexpr float kPadX = 16.0f;
  constexpr float kPadY = 16.0f;

  // Group entries by beat and partition events (maple) vs inventory items.
  std::vector<std::vector<const TrackerEntry*>> items_by_beat(
      snapshot.beats.size());
  std::vector<std::vector<const TrackerEntry*>> events_by_beat(
      snapshot.beats.size());

  for (const auto& entry : snapshot.entries) {
    const int bi = std::clamp(entry.beat_index, 0,
                              static_cast<int>(snapshot.beats.size()) - 1);
    if (entry.is_event) {
      events_by_beat[static_cast<size_t>(bi)].push_back(&entry);
    } else {
      items_by_beat[static_cast<size_t>(bi)].push_back(&entry);
    }
  }

  size_t max_items_in_beat = 0;
  size_t max_events_in_beat = 0;
  for (size_t i = 0; i < snapshot.beats.size(); ++i) {
    max_items_in_beat = std::max(max_items_in_beat, items_by_beat[i].size());
    max_events_in_beat = std::max(max_events_in_beat, events_by_beat[i].size());
  }

  const float items_area_h =
      std::max(1.0f, static_cast<float>(max_items_in_beat)) *
          (card_height + card_gap) +
      16.0f;
  const float col_top_y = kPadY + kActBannerH + kActGapY;
  const float col_body_top = col_top_y + header_height + 8.0f;
  const float col_h = header_height + 8.0f + items_area_h;

  layout.beats.reserve(snapshot.beats.size());
  for (size_t i = 0; i < snapshot.beats.size(); ++i) {
    const auto& b = snapshot.beats[i];
    const float x = kPadX + static_cast<float>(i) * (column_width + column_gap);
    BeatColumnLayout col;
    col.beat_id = b.id;
    col.beat_index = static_cast<int>(i);
    col.act = b.act;
    col.column_rect = {x, col_top_y, column_width, col_h};
    col.header_rect = {x, col_top_y, column_width, header_height};

    for (size_t j = 0; j < items_by_beat[i].size(); ++j) {
      const auto* e = items_by_beat[i][j];
      const float cy =
          col_body_top + static_cast<float>(j) * (card_height + card_gap);
      col.items.push_back(BeatCardLayout{
          e->id, e->beat_index, e->earliest_index,
          RectF{x + 6.0f, cy, column_width - 12.0f, card_height}});
    }
    layout.beats.push_back(std::move(col));
  }

  // Event band (Maple story events) below beat columns
  layout.event_band_y = col_top_y + col_h + 18.0f;
  layout.event_band_h = max_events_in_beat > 0
                            ? 28.0f +
                                  static_cast<float>(max_events_in_beat) *
                                      (card_height + card_gap) +
                                  12.0f
                            : 0.0f;
  if (max_events_in_beat > 0) {
    const float ev_cards_top = layout.event_band_y + 28.0f;
    for (size_t i = 0; i < snapshot.beats.size(); ++i) {
      const float x = layout.beats[i].column_rect.x;
      for (size_t j = 0; j < events_by_beat[i].size(); ++j) {
        const auto* e = events_by_beat[i][j];
        const float cy =
            ev_cards_top + static_cast<float>(j) * (card_height + card_gap);
        layout.beats[i].events.push_back(BeatCardLayout{
            e->id, e->beat_index, e->earliest_index,
            RectF{x + 6.0f, cy, column_width - 12.0f, card_height}});
      }
    }
  }

  // Act banners spanning contiguous beats of each act
  const auto& acts_meta = GetTrackerActsMetadata();
  for (const auto& act : acts_meta) {
    int first_idx = -1;
    int last_idx = -1;
    for (size_t i = 0; i < layout.beats.size(); ++i) {
      if (layout.beats[i].act == act.act) {
        if (first_idx < 0)
          first_idx = static_cast<int>(i);
        last_idx = static_cast<int>(i);
      }
    }
    if (first_idx >= 0) {
      const float x0 =
          layout.beats[static_cast<size_t>(first_idx)].column_rect.x;
      const float x1 =
          layout.beats[static_cast<size_t>(last_idx)].column_rect.x +
          column_width;
      layout.acts.push_back(
          ActBannerLayout{act.act, act.name, act.subtitle,
                          RectF{x0, kPadY, x1 - x0, kActBannerH}});
    }
  }

  // Sequential + known cross-beat prerequisite edges
  auto add_edge = [&](int from_idx, int to_idx) {
    if (from_idx < 0 || to_idx < 0 ||
        static_cast<size_t>(from_idx) >= layout.beats.size() ||
        static_cast<size_t>(to_idx) >= layout.beats.size()) {
      return;
    }
    const auto& a = layout.beats[static_cast<size_t>(from_idx)].header_rect;
    const auto& b = layout.beats[static_cast<size_t>(to_idx)].header_rect;
    layout.edges.push_back(BeatEdgeLayout{from_idx, to_idx,
                                          ImVec2(a.x + a.w, a.y + a.h * 0.5f),
                                          ImVec2(b.x, b.y + b.h * 0.5f)});
  };
  for (size_t i = 0; i + 1 < layout.beats.size(); ++i) {
    add_edge(static_cast<int>(i), static_cast<int>(i + 1));
  }
  // Cross-beat prerequisites reflected in NEEDS (e.g. D3->Mid/D5, S1->S2, D5+D6->D7)
  if (layout.beats.size() >= 13) {
    add_edge(4, 7);    // D3 -> Mid / D5
    add_edge(5, 8);    // S1 -> S2 / D6
    add_edge(7, 9);    // Mid / D5 -> D7
    add_edge(10, 12);  // Garr / S3 -> Fortress
  }

  layout.total_width =
      kPadX * 2.0f + static_cast<float>(layout.beats.size()) * column_width +
      static_cast<float>(std::max<size_t>(0, layout.beats.size() - 1)) *
          column_gap;
  layout.total_height =
      (max_events_in_beat > 0 ? layout.event_band_y + layout.event_band_h
                              : col_top_y + col_h) +
      kPadY;
  return layout;
}

UpgradeLadderLayout ComputeUpgradeLadderLayout(
    const PlanningBoardSnapshot& snapshot, float track_label_width,
    float node_width, float node_height, float node_gap_x, float row_gap_y) {
  UpgradeLadderLayout layout;
  constexpr float kPadX = 16.0f;
  constexpr float kPadY = 16.0f;
  constexpr float kChainGapY = 8.0f;

  float cur_y = kPadY;
  float max_w = track_label_width + kPadX * 2.0f;

  for (const auto& group : snapshot.upgrade_groups) {
    if (group.chains.empty()) {
      continue;
    }
    LadderTrackLayout track;
    track.group_id = group.id;
    track.label = group.label;
    track.kind = group.kind;
    track.dashed = group.dashed;

    std::unordered_map<std::string, ImVec2> center_in;
    std::unordered_map<std::string, ImVec2> center_out;
    float track_max_x = kPadX + track_label_width;
    float chain_y = cur_y + 8.0f;
    size_t drawn_chains = 0;

    for (size_t ci = 0; ci < group.chains.size(); ++ci) {
      const auto& chain = group.chains[ci];
      std::vector<const TrackerEntry*> resolved;
      for (const auto& id : chain) {
        if (const auto* e = snapshot.FindEntry(id)) {
          resolved.push_back(e);
        }
      }
      if (resolved.empty()) {
        continue;
      }
      float node_x = kPadX + track_label_width + 16.0f;
      for (size_t si = 0; si < resolved.size(); ++si) {
        const auto* e = resolved[si];
        std::string bshort =
            (e->beat_index >= 0 &&
             static_cast<size_t>(e->beat_index) < snapshot.beats.size())
                ? snapshot.beats[static_cast<size_t>(e->beat_index)].short_label
                : e->beat;

        RectF rect{node_x, chain_y, node_width, node_height};
        track.nodes.push_back(LadderNodeLayout{e->id, ci, si, e->beat_index,
                                               std::move(bshort), rect});
        const std::string key = absl::StrCat(ci, ":", si, ":", e->id);
        center_in[key] = ImVec2(rect.x, rect.y + rect.h * 0.5f);
        center_out[key] = ImVec2(rect.x + rect.w, rect.y + rect.h * 0.5f);

        if (si > 0) {
          const auto* prev = resolved[si - 1];
          const std::string prev_key =
              absl::StrCat(ci, ":", si - 1, ":", prev->id);
          track.links.push_back(LadderLinkLayout{prev->id, e->id,
                                                 center_out[prev_key],
                                                 center_in[key], group.dashed});
        }
        track_max_x = std::max(track_max_x, node_x + node_width);
        node_x += node_width + node_gap_x;
      }
      chain_y += node_height + kChainGapY;
      ++drawn_chains;
    }

    if (drawn_chains == 0) {
      continue;
    }
    const float track_h = std::max(node_height + 16.0f, chain_y - cur_y);
    track.rect = {kPadX, cur_y, track_max_x - kPadX + 16.0f, track_h};
    max_w = std::max(max_w, track_max_x + kPadX + 16.0f);
    cur_y += track_h + row_gap_y;
    layout.tracks.push_back(std::move(track));
  }

  layout.total_width = max_w;
  layout.total_height = std::max(cur_y + kPadY, 120.0f);
  return layout;
}

DungeonClusterLayout ComputeDungeonClusterLayout(
    const std::vector<AtlasRoom>& rooms,
    const std::vector<core::DungeonEntry>& registry_dungeons,
    const std::string& filter_dungeon, bool grid_mode) {
  DungeonClusterLayout out;
  out.grid_mode = grid_mode;

  constexpr float kS = 512.0f;
  constexpr float kCG = kS * 0.5f;
  constexpr float kGG = kS;
  constexpr float kHead = 230.0f;
  constexpr float kWrap = 34.0f * kS;

  std::unordered_map<std::string, const AtlasRoom*> by_id;
  std::unordered_map<int, const AtlasRoom*> by_num;
  for (const auto& r : rooms) {
    by_id[r.id] = &r;
    by_num[r.id_int] = &r;
  }

  // Resolve display labels & registry membership (matching atlas.html:304-326).
  std::unordered_set<std::string> reg_room_ids;
  for (const auto& d : registry_dungeons) {
    for (const auto& dr : d.rooms) {
      if (dr.id >= 0) {
        const std::string hex = FormatRoomHexId(dr.id);
        reg_room_ids.insert(hex);
        if (!dr.name.empty()) {
          out.room_display_labels[hex] = dr.name;
        }
      }
    }
  }

  auto display_label_for = [&](const AtlasRoom& r) -> std::string {
    auto it = out.room_display_labels.find(r.id);
    if (it != out.room_display_labels.end() && !it->second.empty()) {
      return it->second;
    }
    return r.label;
  };
  for (const auto& r : rooms) {
    if (!out.room_display_labels.contains(r.id)) {
      out.room_display_labels[r.id] = r.label;
    }
  }

  std::unordered_set<std::string> reg_names;
  for (const auto& d : registry_dungeons) {
    DungeonGroupInfo grp;
    grp.name = d.name;
    grp.id = d.id;
    grp.kind = "dungeon";
    grp.source = "registry";
    reg_names.insert(grp.name);
    for (const auto& dr : d.rooms) {
      if (dr.id < 0)
        continue;
      const std::string hex = FormatRoomHexId(dr.id);
      if (by_id.contains(hex)) {
        grp.room_ids.push_back(hex);
        out.room_group_names[hex] = grp.name;
      }
    }
    out.groups.push_back(std::move(grp));
  }

  std::map<std::string, std::vector<const AtlasRoom*>> by_prefix;
  for (const auto& r : rooms) {
    if (reg_room_ids.contains(r.id)) {
      continue;
    }
    const std::string lbl = display_label_for(r);
    std::string prefix;
    const size_t sep = lbl.find(" — ");
    if (sep != std::string::npos) {
      prefix = lbl.substr(0, sep);
    } else if (!r.dungeon.empty()) {
      prefix = r.dungeon;
    }
    const std::string group_key =
        (!prefix.empty() && prefix != "Unassigned") ? prefix : kOtherRoomsGroup;
    by_prefix[group_key].push_back(&r);
  }

  std::vector<std::pair<std::string, std::vector<const AtlasRoom*>>>
      prefix_groups;
  std::vector<const AtlasRoom*> other_rooms;
  if (auto it = by_prefix.find(kOtherRoomsGroup); it != by_prefix.end()) {
    other_rooms = std::move(it->second);
    by_prefix.erase(it);
  }
  for (auto& [prefix, list] : by_prefix) {
    if (list.size() < 2) {
      other_rooms.insert(other_rooms.end(), list.begin(), list.end());
    } else {
      prefix_groups.emplace_back(prefix, std::move(list));
    }
  }

  std::sort(prefix_groups.begin(), prefix_groups.end(),
            [](const auto& a, const auto& b) {
              const int ra = DungeonOrderRank(a.first);
              const int rb = DungeonOrderRank(b.first);
              if (ra != rb)
                return ra < rb;
              if (a.second.size() != b.second.size()) {
                return a.second.size() > b.second.size();
              }
              return a.first < b.first;
            });

  for (const auto& [name, list] : prefix_groups) {
    DungeonGroupInfo grp;
    grp.name = reg_names.contains(name) ? (name + " (labels)") : name;
    grp.kind = "label";
    grp.source = "labels";
    for (const auto* r : list) {
      grp.room_ids.push_back(r->id);
      out.room_group_names[r->id] = grp.name;
    }
    out.groups.push_back(std::move(grp));
  }

  if (!other_rooms.empty()) {
    std::sort(other_rooms.begin(), other_rooms.end(),
              [](const AtlasRoom* a, const AtlasRoom* b) {
                return a->id_int < b->id_int;
              });
    DungeonGroupInfo grp;
    grp.name = kOtherRoomsGroup;
    grp.kind = "other";
    grp.source = "other";
    for (const auto* r : other_rooms) {
      grp.room_ids.push_back(r->id);
      out.room_group_names[r->id] = grp.name;
    }
    out.groups.push_back(std::move(grp));
  }

  if (grid_mode) {
    int max_id = 0;
    for (const auto& r : rooms) {
      max_id = std::max(max_id, r.id_int);
      const float x = static_cast<float>(r.id_int % 16) * kS;
      const float y = static_cast<float>(r.id_int / 16) * kS;
      out.room_positions[r.id] = ImVec2(x, y);
    }
    const int rows = std::max(20, (max_id / 16) + 1);
    out.total_width = 16.0f * kS;
    out.total_height = static_cast<float>(rows) * kS;
    return out;
  }

  struct Cluster {
    std::vector<int> ids;
    int c0 = 0;
    int r0 = 0;
    int min_id = 0;
    float w = 0.0f;
    float h = 0.0f;
  };

  auto build_clusters = [&](const DungeonGroupInfo& g) {
    std::unordered_map<int, const AtlasRoom*> have;
    std::vector<int> sorted_ids;
    for (const auto& hex : g.room_ids) {
      if (auto it = by_id.find(hex); it != by_id.end()) {
        have[it->second->id_int] = it->second;
        sorted_ids.push_back(it->second->id_int);
      }
    }
    std::sort(sorted_ids.begin(), sorted_ids.end());

    std::unordered_set<int> seen;
    std::vector<Cluster> clusters;
    for (int n0 : sorted_ids) {
      if (seen.contains(n0))
        continue;
      std::queue<int> q;
      q.push(n0);
      seen.insert(n0);
      Cluster cl;
      cl.min_id = n0;
      int min_c = 16;
      int max_c = 0;
      int min_r = std::numeric_limits<int>::max();
      int max_r = 0;
      while (!q.empty()) {
        const int n = q.front();
        q.pop();
        cl.ids.push_back(n);
        cl.min_id = std::min(cl.min_id, n);
        const int col = n % 16;
        const int row = n >> 4;
        min_c = std::min(min_c, col);
        max_c = std::max(max_c, col);
        min_r = std::min(min_r, row);
        max_r = std::max(max_r, row);

        const std::array<int, 4> neighbors = {
            (col > 0) ? (n - 1) : -1,
            (col < 15) ? (n + 1) : -1,
            n - 16,
            n + 16,
        };
        for (int m : neighbors) {
          if (m >= 0 && have.contains(m) && !seen.contains(m)) {
            seen.insert(m);
            q.push(m);
          }
        }
      }
      cl.c0 = min_c;
      cl.r0 = min_r;
      cl.w = static_cast<float>(max_c - min_c + 1) * kS;
      cl.h = static_cast<float>(max_r - min_r + 1) * kS;
      clusters.push_back(std::move(cl));
    }

    std::sort(clusters.begin(), clusters.end(),
              [](const Cluster& a, const Cluster& b) {
                if (a.ids.size() != b.ids.size()) {
                  return a.ids.size() > b.ids.size();
                }
                return a.min_id < b.min_id;
              });
    return clusters;
  };

  auto pack_group = [&](const DungeonGroupInfo& g, float ox, float oy,
                        bool commit_positions) -> ImVec2 {
    const auto clusters = build_clusters(g);
    float wrap = 10.0f * kS;
    for (const auto& c : clusters) {
      wrap = std::max(wrap, c.w);
    }
    float x = 0.0f;
    float y = 0.0f;
    float row_h = 0.0f;
    float max_w = 0.0f;
    for (const auto& c : clusters) {
      if (x > 0.0f && x + c.w > wrap) {
        x = 0.0f;
        y += row_h + kCG;
        row_h = 0.0f;
      }
      if (commit_positions) {
        for (int n : c.ids) {
          const std::string hex = FormatRoomHexId(n);
          const float rx = ox + x + static_cast<float>((n % 16) - c.c0) * kS;
          const float ry =
              oy + kHead + y + static_cast<float>((n >> 4) - c.r0) * kS;
          out.room_positions[hex] = ImVec2(rx, ry);
        }
      }
      x += c.w + kCG;
      row_h = std::max(row_h, c.h);
      max_w = std::max(max_w, x - kCG);
    }
    return ImVec2(max_w, kHead + y + row_h);
  };

  float x = 0.0f;
  float y = 0.0f;
  float row_h = 0.0f;
  for (const auto& g : out.groups) {
    if (!filter_dungeon.empty() && g.name != filter_dungeon) {
      continue;
    }
    if (g.room_ids.empty()) {
      continue;
    }
    const ImVec2 probe = pack_group(g, 0.0f, 0.0f, /*commit_positions=*/false);
    if (x > 0.0f && x + probe.x > kWrap) {
      x = 0.0f;
      y += row_h + kGG;
      row_h = 0.0f;
    }
    const ImVec2 bounds = pack_group(g, x, y, /*commit_positions=*/true);
    out.headers.push_back(DungeonGroupHeaderLayout{
        g.name, g.id, g.kind, g.source, static_cast<int>(g.room_ids.size()), x,
        y, bounds.x});
    x += bounds.x + kGG;
    row_h = std::max(row_h, bounds.y);
    out.total_width = std::max(out.total_width, x - kGG);
    out.total_height = std::max(out.total_height, y + row_h);
  }
  return out;
}

ImVec2 ComputeZoomToCursorPan(float current_zoom, ImVec2 current_pan,
                              ImVec2 cursor_rel, float new_zoom) {
  if (current_zoom <= 0.0f || new_zoom <= 0.0f ||
      !std::isfinite(current_zoom) || !std::isfinite(new_zoom)) {
    return current_pan;
  }
  const float ratio = new_zoom / current_zoom;
  return ImVec2(cursor_rel.x - (cursor_rel.x - current_pan.x) * ratio,
                cursor_rel.y - (cursor_rel.y - current_pan.y) * ratio);
}

void ComputeFitZoomAndPan(ImVec2 bounds_min, ImVec2 bounds_max,
                          ImVec2 viewport_size, float* out_zoom,
                          ImVec2* out_pan, float padding_ratio, float min_zoom,
                          float max_zoom) {
  const float bw = std::max(1.0f, bounds_max.x - bounds_min.x);
  const float bh = std::max(1.0f, bounds_max.y - bounds_min.y);
  const float vw = std::max(1.0f, viewport_size.x);
  const float vh = std::max(1.0f, viewport_size.y);

  const float z = std::clamp(std::min(vw / bw, vh / bh) * padding_ratio,
                             min_zoom, max_zoom);
  const float px = (vw - bw * z) * 0.5f - bounds_min.x * z;
  const float py = (vh - bh * z) * 0.5f - bounds_min.y * z;
  if (out_zoom != nullptr) {
    *out_zoom = z;
  }
  if (out_pan != nullptr) {
    *out_pan = ImVec2(px, py);
  }
}

ImVec2 ComputeAtlasWorldOrigin(const std::string& view_mode,
                               const std::string& world_id, float screen_size) {
  if (view_mode == "island") {
    if (world_id == "special") {
      return ImVec2(8.0f * screen_size, 0.0f);
    }
    if (world_id == "kalyxo") {
      return ImVec2(0.0f, 0.0f);
    }
  }
  return ImVec2(0.0f, 0.0f);
}

absl::StatusOr<RomReconciliationSummary> ReconcilePlanningBoardWithRom(
    PlanningBoardSnapshot* snapshot, Rom* rom,
    const zelda3::Overworld* overworld, zelda3::GameData* /*game_data*/,
    const core::HackManifest* /*manifest*/) {
  if (!snapshot) {
    return absl::InvalidArgumentError("PlanningBoardSnapshot pointer is null");
  }
  if (!rom || !rom->is_loaded()) {
    return absl::FailedPreconditionError(
        "ROM must be loaded to reconcile Planning Board data");
  }

  RomReconciliationSummary summary;
  summary.rom_loaded = true;
  summary.rom_title = rom->title();

  auto world_id_for_area = [](int map_id) -> std::string {
    if (map_id >= 0x80)
      return "special";
    if (map_id >= 0x40)
      return "abyss";
    return "kalyxo";
  };

  auto ensure_default_worlds = [&]() {
    if (!snapshot->worlds.empty())
      return;
    snapshot->worlds = {
        {"kalyxo", "Kalyxo (Light World)", "00", 0},
        {"abyss", "Abyss (Dark World)", "40", 0x40},
        {"special", "Special / Sky / Sea", "80", 0x80},
    };
  };
  ensure_default_worlds();

  // Build map lookup for existing areas
  std::unordered_map<int, size_t> area_pos_by_int;
  for (size_t i = 0; i < snapshot->areas.size(); ++i) {
    if (auto id_or = ParseStoryEventIntLoose("0x" + snapshot->areas[i].id)) {
      area_pos_by_int[*id_or] = i;
    }
  }

  auto ensure_area = [&](int map_id) -> AtlasArea& {
    if (auto it = area_pos_by_int.find(map_id); it != area_pos_by_int.end()) {
      return snapshot->areas[it->second];
    }
    AtlasArea area;
    area.id = absl::StrFormat("%02X", map_id);
    area.world = world_id_for_area(map_id);
    const int local = map_id % 0x40;
    area.col = local % 8;
    area.row = local / 8;
    area.size = "small";
    area.w = 1;
    area.h = 1;
    if (overworld && overworld->is_loaded()) {
      if (const auto* ow_map = overworld->overworld_map(map_id)) {
        switch (ow_map->area_size()) {
          case zelda3::AreaSizeEnum::LargeArea:
            area.size = "large";
            area.w = 2;
            area.h = 2;
            break;
          case zelda3::AreaSizeEnum::WideArea:
            area.size = "wide";
            area.w = 2;
            area.h = 1;
            break;
          case zelda3::AreaSizeEnum::TallArea:
            area.size = "tall";
            area.w = 1;
            area.h = 2;
            break;
          case zelda3::AreaSizeEnum::SmallArea:
            area.size = "small";
            area.w = 1;
            area.h = 1;
            break;
        }
      }
    }
    const size_t idx = snapshot->areas.size();
    snapshot->areas.push_back(std::move(area));
    area_pos_by_int[map_id] = idx;
    return snapshot->areas[idx];
  };

  // Ensure all 0x00..0xBF parent/playable areas exist when no board cache
  // populated them (or fill missing areas).
  if (snapshot->areas.empty()) {
    for (int map_id = 0; map_id < zelda3::kExpandedMapCount; ++map_id) {
      if (overworld && overworld->is_loaded()) {
        const auto* m = overworld->overworld_map(map_id);
        if (m && m->parent() != map_id && m->parent() >= 0)
          continue;
      }
      (void)ensure_area(map_id);
    }
  }

  // Per-area live accumulators
  std::array<int, zelda3::kExpandedMapCount> area_sprites{};
  std::array<int, zelda3::kExpandedMapCount> area_entrances{};
  std::array<int, zelda3::kExpandedMapCount> area_holes{};
  std::array<int, zelda3::kExpandedMapCount> area_items{};

  // Preserve non-ROM marker categories (e.g. warp, secret, heart); rebuild
  // live sprite, entrance, hole, item markers cleanly from ROM.
  std::vector<AtlasMarker> next_markers;
  next_markers.reserve(snapshot->markers.size());
  for (const auto& m : snapshot->markers) {
    if (m.layer == "warp" || m.layer == "secret" || m.layer == "heart") {
      next_markers.push_back(m);
    }
  }

  const auto& sprite_names = zelda3::Zelda3Labels::GetSpriteNames();
  auto resolve_sprite_name = [&](int sid) -> std::string {
    if (sid >= 0 && static_cast<size_t>(sid) < sprite_names.size() &&
        !sprite_names[static_cast<size_t>(sid)].empty()) {
      return sprite_names[static_cast<size_t>(sid)];
    }
    return absl::StrFormat("Sprite $%02X", sid);
  };
  auto infer_marker_layer = [](std::string_view name) -> std::string {
    const std::string low = absl::AsciiStrToLower(name);
    if (absl::StrContains(low, "boss") || absl::StrContains(low, "kydrog") ||
        absl::StrContains(low, "dodongo") || absl::StrContains(low, "ganon") ||
        absl::StrContains(low, "manta") ||
        absl::StrContains(low, "manhandla")) {
      return "boss";
    }
    if (absl::StrContains(low, "switch") || absl::StrContains(low, "portal") ||
        absl::StrContains(low, "flower") ||
        absl::StrContains(low, "minecart")) {
      return "object";
    }
    if (absl::StrContains(low, "npc") || absl::StrContains(low, "girl") ||
        absl::StrContains(low, "maiden") || absl::StrContains(low, "man") ||
        absl::StrContains(low, "impa") || absl::StrContains(low, "deku") ||
        absl::StrContains(low, "salesman") || absl::StrContains(low, "cat") ||
        absl::StrContains(low, "cucco") || absl::StrContains(low, "chicken")) {
      return "npc";
    }
    return "enemy";
  };

  auto resolve_parent_area = [&](int map_id) -> int {
    if (map_id < 0 || map_id >= zelda3::kExpandedMapCount)
      return -1;
    if (overworld && overworld->is_loaded()) {
      if (const auto* m = overworld->overworld_map(map_id)) {
        if (m->parent() >= 0 && m->parent() < zelda3::kExpandedMapCount) {
          return m->parent();
        }
      }
    }
    return map_id;
  };

  // 1. Overworld Sprites + Day/Night phase reconciliation
  std::map<int, std::vector<std::pair<int, std::string>>> phase1_by_area;
  std::map<int, std::vector<std::pair<int, std::string>>> phase2_by_area;

  auto record_ow_sprite = [&](int phase, int map_id, int sid, int nx, int ny,
                              std::optional<int> world_x,
                              std::optional<int> world_y) {
    if (map_id < 0 || map_id >= zelda3::kExpandedMapCount)
      return;
    const int owner = resolve_parent_area(map_id);
    if (owner < 0 || owner >= zelda3::kExpandedMapCount)
      return;
    const std::string sname = resolve_sprite_name(sid);

    if (phase == 1) {
      ++area_sprites[owner];
      ++summary.ow_sprites_found;
      phase1_by_area[owner].emplace_back(sid, sname);
    } else if (phase == 2) {
      phase2_by_area[owner].emplace_back(sid, sname);
    }

    const int local = map_id % 0x40;
    const float wx = world_x.has_value()
                         ? static_cast<float>(*world_x)
                         : static_cast<float>((local % 8) * 512 + nx * 16);
    const float wy = world_y.has_value()
                         ? static_cast<float>(*world_y)
                         : static_cast<float>((local / 8) * 512 + ny * 16);
    AtlasMarker m;
    m.layer = infer_marker_layer(sname);
    m.world = world_id_for_area(owner);
    m.map = absl::StrFormat("%02X", owner);
    m.x = wx;
    m.y = wy;
    m.id = absl::StrFormat("%02X", sid);
    m.label = sname;
    m.detail = absl::StrFormat("Live ROM $%02X · Phase %d (%d,%d)", sid, phase,
                               nx, ny);
    m.phase = phase;
    m.cat = m.layer;
    m.cat_src = "live_rom";
    next_markers.push_back(std::move(m));
  };

  if (overworld && overworld->is_loaded()) {
    for (int phase = 0; phase < 3; ++phase) {
      for (const auto& sp : overworld->sprites(phase)) {
        if (sp.deleted())
          continue;
        record_ow_sprite(phase, sp.map_id(), sp.id(), sp.nx(), sp.ny(),
                         sp.map_x(), sp.map_y());
      }
    }
    for (const auto& ent : overworld->entrances()) {
      if (ent.deleted)
        continue;
      const int owner = resolve_parent_area(ent.map_id_);
      if (owner < 0 || owner >= zelda3::kExpandedMapCount)
        continue;
      ++area_entrances[owner];
      ++summary.ow_entrances_found;
      AtlasMarker m;
      m.layer = "entrance";
      m.world = world_id_for_area(owner);
      m.map = absl::StrFormat("%02X", owner);
      m.x = static_cast<float>(ent.x_);
      m.y = static_cast<float>(ent.y_);
      m.id = absl::StrFormat("%02X", ent.entrance_id_);
      m.label = absl::StrFormat("Entrance $%02X", ent.entrance_id_);
      m.detail = absl::StrFormat("Live ROM Entrance $%02X on OW $%02X",
                                 ent.entrance_id_, ent.map_id_);
      m.cat = "entrance";
      m.cat_src = "live_rom";
      next_markers.push_back(std::move(m));
    }
    for (const auto& hole : overworld->holes()) {
      if (hole.deleted)
        continue;
      const int owner = resolve_parent_area(hole.map_id_);
      if (owner < 0 || owner >= zelda3::kExpandedMapCount)
        continue;
      ++area_holes[owner];
      ++summary.ow_holes_found;
      AtlasMarker m;
      m.layer = "hole";
      m.world = world_id_for_area(owner);
      m.map = absl::StrFormat("%02X", owner);
      m.x = static_cast<float>(hole.x_);
      m.y = static_cast<float>(hole.y_);
      m.id = absl::StrFormat("%02X", hole.entrance_id_);
      m.label = absl::StrFormat("Hole $%02X", hole.entrance_id_);
      m.detail = absl::StrFormat("Live ROM Hole $%02X on OW $%02X",
                                 hole.entrance_id_, hole.map_id_);
      m.cat = "hole";
      m.cat_src = "live_rom";
      next_markers.push_back(std::move(m));
    }
    for (const auto& item : overworld->all_items()) {
      if (item.deleted)
        continue;
      const int owner = resolve_parent_area(item.room_map_id_);
      if (owner < 0 || owner >= zelda3::kExpandedMapCount)
        continue;
      ++area_items[owner];
      ++summary.ow_items_found;
      AtlasMarker m;
      m.layer = "item";
      m.world = world_id_for_area(owner);
      m.map = absl::StrFormat("%02X", owner);
      m.x = static_cast<float>(item.x_);
      m.y = static_cast<float>(item.y_);
      m.id = absl::StrFormat("%02X", item.id_);
      const std::string item_name =
          (item.id_ < zelda3::kSecretItemNames.size())
              ? zelda3::kSecretItemNames[item.id_]
              : absl::StrFormat("Secret 0x%02X", item.id_);
      m.label = item_name;
      m.detail = absl::StrFormat("Live ROM OW Item $%02X on OW $%02X", item.id_,
                                 item.room_map_id_);
      m.cat = "item";
      m.cat_src = "live_rom";
      next_markers.push_back(std::move(m));
    }
  } else {
    const auto ow_layout = zelda3::GetOverworldSpriteLayout(*rom);
    for (int phase = 0; phase < 3; ++phase) {
      const int table_pc = ow_layout.tables[phase];
      const int count =
          std::clamp(ow_layout.counts[phase], 0, zelda3::kExpandedMapCount);
      if (table_pc <= 0)
        continue;
      for (int map_id = 0; map_id < count; ++map_id) {
        const int ptr_pc = table_pc + map_id * 2;
        if (ptr_pc + 1 >= static_cast<int>(rom->size()))
          break;
        auto bytes_or = zelda3::ReadOverworldSpriteList(*rom, ptr_pc);
        if (!bytes_or.ok())
          continue;
        for (size_t pos = 0; pos + 2 < bytes_or->size(); pos += 3) {
          if ((*bytes_or)[pos] == 0xFF)
            break;
          record_ow_sprite(phase, map_id, (*bytes_or)[pos + 2],
                           (*bytes_or)[pos + 1] & 0x3F, (*bytes_or)[pos] & 0x3F,
                           std::nullopt, std::nullopt);
        }
      }
    }
    if (auto ent_or = zelda3::LoadEntrances(rom); ent_or.ok()) {
      for (const auto& ent : *ent_or) {
        if (ent.deleted || ent.map_id_ < 0 ||
            ent.map_id_ >= zelda3::kExpandedMapCount) {
          continue;
        }
        ++area_entrances[ent.map_id_];
        ++summary.ow_entrances_found;
      }
    }
    if (auto hole_or = zelda3::LoadHoles(rom); hole_or.ok()) {
      for (const auto& hole : *hole_or) {
        if (hole.deleted || hole.map_id_ < 0 ||
            hole.map_id_ >= zelda3::kExpandedMapCount) {
          continue;
        }
        ++area_holes[hole.map_id_];
        ++summary.ow_holes_found;
      }
    }
  }

  for (auto& area : snapshot->areas) {
    auto id_or = ParseStoryEventIntLoose("0x" + area.id);
    if (!id_or.has_value() || *id_or < 0 ||
        *id_or >= zelda3::kExpandedMapCount) {
      continue;
    }
    const int aid = *id_or;
    area.sprites = area_sprites[aid];
    area.entrances = area_entrances[aid];
    area.holes = area_holes[aid];
    area.items = area_items[aid];
    area.live_rom_reconciled = true;
    ++summary.ow_areas_updated;
  }
  snapshot->markers = std::move(next_markers);

  // Reconcile day (phase 1) vs night (phase 2) OW sprite diffs dynamically
  snapshot->areas_with_day_night_diff.clear();
  for (int map_id = 0; map_id < zelda3::kExpandedMapCount; ++map_id) {
    const auto it1 = phase1_by_area.find(map_id);
    const auto it2 = phase2_by_area.find(map_id);
    const int c1 =
        it1 == phase1_by_area.end() ? 0 : static_cast<int>(it1->second.size());
    const int c2 =
        it2 == phase2_by_area.end() ? 0 : static_cast<int>(it2->second.size());
    std::map<int, int> hist1, hist2;
    std::map<int, std::string> names_by_id;
    if (it1 != phase1_by_area.end()) {
      for (const auto& [sid, sname] : it1->second) {
        ++hist1[sid];
        names_by_id[sid] = sname;
      }
    }
    if (it2 != phase2_by_area.end()) {
      for (const auto& [sid, sname] : it2->second) {
        ++hist2[sid];
        names_by_id[sid] = sname;
      }
    }
    if (hist1 != hist2) {
      const std::string hex_id = absl::StrFormat("%02X", map_id);
      snapshot->areas_with_day_night_diff.push_back(hex_id);
      ++summary.day_night_diff_areas;

      WorldLifeMapDiff* target_diff = nullptr;
      for (auto& existing : snapshot->world_life_maps) {
        if (absl::EqualsIgnoreCase(existing.id, hex_id) &&
            (existing.kind.empty() || existing.kind == "ow")) {
          target_diff = &existing;
          break;
        }
      }
      if (!target_diff) {
        snapshot->world_life_maps.emplace_back();
        target_diff = &snapshot->world_life_maps.back();
        target_diff->map_key = "ow_" + hex_id;
        target_diff->kind = "ow";
        target_diff->id = hex_id;
        target_diff->label = absl::StrFormat("OW $%s", hex_id);
        target_diff->world = world_id_for_area(map_id);
      }
      target_diff->day_count = c1;
      target_diff->night_count = c2;
      target_diff->has_diff = true;
      target_diff->added.clear();
      target_diff->removed.clear();
      for (const auto& [sid, name] : names_by_id) {
        const int delta = hist2[sid] - hist1[sid];
        if (delta > 0) {
          target_diff->added.push_back(
              {absl::StrFormat("%02X", sid), name, "sprite", delta});
        } else if (delta < 0) {
          target_diff->removed.push_back(
              {absl::StrFormat("%02X", sid), name, "sprite", -delta});
        }
      }
    }
  }

  // 2. Underworld Rooms & Chests reconciliation
  std::map<int, std::vector<core::ApothecaryChestRecord>> chests_by_room;
  if (auto chests_or = core::ScanRomChests(rom); chests_or.ok()) {
    for (const auto& ch : *chests_or) {
      chests_by_room[ch.room_id].push_back(ch);
      ++summary.uw_chests_found;
    }
  }

  std::unordered_map<int, size_t> room_pos_by_int;
  for (size_t i = 0; i < snapshot->rooms.size(); ++i) {
    room_pos_by_int[snapshot->rooms[i].id_int] = i;
  }

  const auto& room_names = zelda3::Zelda3Labels::GetRoomNames();
  const auto& receipt_names = zelda3::Zelda3Labels::GetItemReceiptNames();
  const int room_count = std::min(zelda3::ResolveRoomCount(rom), 0x140);

  for (int room_id = 0; room_id < room_count; ++room_id) {
    zelda3::Room room(room_id, rom);
    room.LoadSprites(/*resolve_names=*/false);

    const auto chest_it = chests_by_room.find(room_id);
    const bool has_chests =
        chest_it != chests_by_room.end() && !chest_it->second.empty();
    const bool has_sprites = !room.GetSprites().empty();
    auto existing_it = room_pos_by_int.find(room_id);

    if (existing_it == room_pos_by_int.end() && !has_chests && !has_sprites &&
        snapshot->index_loaded) {
      continue;
    }

    AtlasRoom* target = nullptr;
    if (existing_it != room_pos_by_int.end()) {
      target = &snapshot->rooms[existing_it->second];
    } else {
      AtlasRoom created;
      created.id = absl::StrFormat("%03X", room_id);
      created.id_int = room_id;
      if (static_cast<size_t>(room_id) < room_names.size() &&
          !room_names[static_cast<size_t>(room_id)].empty()) {
        created.label = room_names[static_cast<size_t>(room_id)];
      } else {
        created.label = absl::StrFormat("Room $%03X", room_id);
      }
      room_pos_by_int[room_id] = snapshot->rooms.size();
      snapshot->rooms.push_back(std::move(created));
      target = &snapshot->rooms.back();
    }

    target->sprites.clear();
    for (const auto& sp : room.GetSprites()) {
      if (sp.deleted())
        continue;
      AtlasRoomSprite rsp;
      rsp.id = absl::StrFormat("%02X", sp.id());
      rsp.x = sp.nx();
      rsp.y = sp.ny();
      rsp.name = resolve_sprite_name(sp.id());
      rsp.cat = infer_marker_layer(rsp.name);
      rsp.cat_src = "live_rom";
      target->sprites.push_back(std::move(rsp));
      ++summary.uw_sprites_found;
    }

    target->chests.clear();
    if (has_chests) {
      for (const auto& ch : chest_it->second) {
        AtlasRoomChest rch;
        rch.item = absl::StrFormat("0x%02X", ch.item_id);
        rch.big = ch.big_chest;
        if (ch.item_id < receipt_names.size() &&
            !receipt_names[ch.item_id].empty()) {
          rch.vanilla_name = receipt_names[ch.item_id];
        } else {
          rch.vanilla_name = absl::StrFormat("Item $%02X", ch.item_id);
        }
        target->chests.push_back(std::move(rch));
      }
    }
    target->live_rom_reconciled = true;
    ++summary.uw_rooms_updated;
  }

  // 3. Reconcile Tracker Entries against ROM Chest receipts
  for (auto& entry : snapshot->entries) {
    entry.rom_reconciled = false;
    entry.rom_chest_room = -1;
    if (entry.receipt.empty())
      continue;
    if (auto receipt_val = ParseStoryEventIntLoose(entry.receipt)) {
      const uint8_t target_item = static_cast<uint8_t>(*receipt_val);
      for (const auto& [rid, rchests] : chests_by_room) {
        for (const auto& ch : rchests) {
          if (ch.item_id == target_item) {
            entry.rom_reconciled = true;
            entry.rom_chest_room = rid;
            ++summary.tracker_items_reconciled;
            break;
          }
        }
        if (entry.rom_reconciled)
          break;
      }
    }
  }

  // Rebuild lookup maps
  snapshot->area_index_by_id.clear();
  for (size_t i = 0; i < snapshot->areas.size(); ++i) {
    snapshot->area_index_by_id[snapshot->areas[i].id] = i;
  }
  snapshot->room_index_by_id.clear();
  for (size_t i = 0; i < snapshot->rooms.size(); ++i) {
    snapshot->room_index_by_id[snapshot->rooms[i].id] = i;
  }

  snapshot->rom_reconciled = true;
  snapshot->rom_summary = summary;
  return summary;
}

}  // namespace yaze::editor
