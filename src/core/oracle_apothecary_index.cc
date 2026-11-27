#include "core/oracle_apothecary_index.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <ctime>
#include <fstream>
#include <iomanip>
#include <set>
#include <sstream>
#include <system_error>

#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_split.h"
#include "app/gfx/types/snes_color.h"
#include "app/gfx/types/snes_palette.h"
#include "core/source_artifact_publisher.h"
#include "nlohmann/json.hpp"
#include "rom/expanded_tables_descriptor.h"
#include "rom/rom.h"
#include "rom/snes.h"
#include "util/macro.h"
#include "zelda3/common.h"
#include "zelda3/dungeon/dungeon_rom_addresses.h"
#include "zelda3/dungeon/room.h"
#include "zelda3/game_data.h"
#include "zelda3/graphics/project_graphics_asset_catalog.h"
#include "zelda3/overworld/overworld.h"
#include "zelda3/overworld/overworld_map.h"
#include "zelda3/overworld/overworld_sprite_io.h"
#include "zelda3/sprite/sprite.h"
#include "zelda3/sprite/sprite_oam_tables.h"
#include "zelda3/sprite/sprite_preview_export.h"
#include "zelda3/zelda3_labels.h"

namespace yaze::core {
namespace {

using json = nlohmann::json;

std::string CurrentUtcIso8601() {
  const auto now = std::chrono::system_clock::now();
  const std::time_t tt = std::chrono::system_clock::to_time_t(now);
  std::tm utc_tm{};
#if defined(_WIN32)
  gmtime_s(&utc_tm, &tt);
#else
  gmtime_r(&tt, &utc_tm);
#endif
  char buf[32]{};
  std::snprintf(buf, sizeof(buf), "%04d-%02d-%02dT%02d:%02d:%02dZ",
                utc_tm.tm_year + 1900, utc_tm.tm_mon + 1, utc_tm.tm_mday,
                utc_tm.tm_hour, utc_tm.tm_min, utc_tm.tm_sec);
  return std::string(buf);
}

std::string Trim(std::string_view sv) {
  return std::string(absl::StripAsciiWhitespace(sv));
}

std::string Lower(std::string_view sv) {
  return absl::AsciiStrToLower(sv);
}

std::string NormalizeAlnumLower(std::string_view sv) {
  std::string out;
  out.reserve(sv.size());
  for (unsigned char ch : sv) {
    if (std::isalnum(ch)) {
      out.push_back(static_cast<char>(std::tolower(ch)));
    }
  }
  return out;
}

std::optional<int> ParseHexInt(std::string_view sv) {
  std::string clean = Trim(sv);
  if (clean.empty())
    return std::nullopt;
  if (clean.front() == '$') {
    clean.erase(clean.begin());
  } else if (absl::StartsWithIgnoreCase(clean, "0x")) {
    clean.erase(0, 2);
  }
  if (clean.empty())
    return std::nullopt;
  for (unsigned char ch : clean) {
    if (!std::isxdigit(ch))
      return std::nullopt;
  }
  try {
    return std::stoi(clean, nullptr, 16);
  } catch (...) {
    return std::nullopt;
  }
}

std::string WorldForOverworldArea(int map_id) {
  if (map_id >= 0x80)
    return "sky";
  if (map_id >= 0x40)
    return "world1";
  return "world0";
}

void AppendUnique(std::vector<std::string>* target, std::string_view value) {
  if (!target || value.empty())
    return;
  for (const auto& existing : *target) {
    if (existing == value)
      return;
  }
  target->emplace_back(value);
}

std::vector<std::string> ParseCsvRow(std::string_view line) {
  std::vector<std::string> cells;
  std::string current;
  bool in_quotes = false;
  for (size_t i = 0; i < line.size(); ++i) {
    const char ch = line[i];
    if (ch == '"') {
      if (in_quotes && i + 1 < line.size() && line[i + 1] == '"') {
        current.push_back('"');
        ++i;
      } else {
        in_quotes = !in_quotes;
      }
    } else if (ch == ',' && !in_quotes) {
      cells.push_back(current);
      current.clear();
    } else {
      current.push_back(ch);
    }
  }
  cells.push_back(current);
  return cells;
}

std::vector<std::string> SplitPipeList(std::string_view text) {
  std::vector<std::string> out;
  for (std::string_view part : absl::StrSplit(text, '|')) {
    std::string trimmed = Trim(part);
    if (!trimmed.empty())
      out.push_back(std::move(trimmed));
  }
  return out;
}

absl::StatusOr<std::vector<uint8_t>> ReadBinaryFile(
    const std::filesystem::path& path) {
  std::ifstream in(path, std::ios::binary | std::ios::ate);
  if (!in.is_open()) {
    return absl::NotFoundError(
        absl::StrFormat("Cannot open file: %s", path.string()));
  }
  const std::streamoff size = in.tellg();
  if (size < 0) {
    return absl::InternalError(
        absl::StrFormat("Failed to size file: %s", path.string()));
  }
  in.seekg(0, std::ios::beg);
  std::vector<uint8_t> bytes(static_cast<size_t>(size));
  if (!bytes.empty()) {
    in.read(reinterpret_cast<char*>(bytes.data()), size);
  }
  return bytes;
}

std::array<uint16_t, 16> BuildFallbackGrayscaleBgr555(int bpp) {
  std::array<uint16_t, 16> words{};
  const int count = std::clamp(1 << std::clamp(bpp, 2, 4), 4, 16);
  for (int i = 1; i < count; ++i) {
    const uint16_t level =
        static_cast<uint16_t>((i * 31) / std::max(1, count - 1));
    words[static_cast<size_t>(i)] =
        static_cast<uint16_t>(level | (level << 5) | (level << 10));
  }
  return words;
}

ApothecaryRgba Bgr555ToRgba(uint16_t word, bool transparent) {
  if (transparent)
    return {};
  return {
      static_cast<uint8_t>((word & 31) * 255 / 31),
      static_cast<uint8_t>(((word >> 5) & 31) * 255 / 31),
      static_cast<uint8_t>(((word >> 10) & 31) * 255 / 31),
      255,
  };
}

void CopyPaletteIntoCgram(const gfx::SnesPalette& pal, size_t cgram_offset,
                          size_t max_colors, zelda3::SpriteCgram* cgram) {
  if (!cgram || cgram_offset >= cgram->size())
    return;
  const size_t n =
      std::min({pal.size(), max_colors, cgram->size() - cgram_offset});
  for (size_t i = 0; i < n; ++i) {
    const auto rgb = pal[i].rgb();
    (*cgram)[cgram_offset + i] = {
        static_cast<uint8_t>(std::clamp(rgb.x, 0.0f, 255.0f)),
        static_cast<uint8_t>(std::clamp(rgb.y, 0.0f, 255.0f)),
        static_cast<uint8_t>(std::clamp(rgb.z, 0.0f, 255.0f)),
        255,
    };
  }
}

ApothecaryCategory InferCategoryFromMetadata(
    const std::vector<std::string>& paths, std::string_view name,
    std::string_view label, std::string_view compiled_path = {}) {
  std::string joined;
  for (const auto& p : paths) {
    joined.append(p);
    joined.push_back(' ');
  }
  joined.append(compiled_path);
  joined.push_back(' ');
  joined.append(name);
  joined.push_back(' ');
  joined.append(label);
  const std::string low = Lower(joined);

  if (absl::StrContains(low, "/bosses/") || absl::StrContains(low, "boss") ||
      absl::StrContains(low, "kydrog") || absl::StrContains(low, "dodongo") ||
      absl::StrContains(low, "ganon") || absl::StrContains(low, "twinrova") ||
      absl::StrContains(low, "manhandla") ||
      absl::StrContains(low, "kydreeok") || absl::StrContains(low, "arrghus") ||
      absl::StrContains(low, "warden") || absl::StrContains(low, "octoboss") ||
      absl::StrContains(low, "manta") || absl::StrContains(low, "moldorm") ||
      absl::StrContains(low, "vitreous")) {
    return ApothecaryCategory::kBoss;
  }
  if (absl::StrContains(low, "/items/") ||
      absl::StrContains(low, "mask") && !absl::StrContains(low, "salesman") ||
      absl::StrContains(low, "slingshot") || absl::StrContains(low, "korl") ||
      absl::StrContains(low, "mushroom_item")) {
    return ApothecaryCategory::kItem;
  }
  if (absl::StrContains(low, "/enemies/") ||
      absl::StrContains(low, "darknut") || absl::StrContains(low, "moblin") ||
      absl::StrContains(low, "octorok") || absl::StrContains(low, "chuchu") ||
      absl::StrContains(low, "poe") || absl::StrContains(low, "baba") ||
      absl::StrContains(low, "keese") || absl::StrContains(low, "leever") ||
      absl::StrContains(low, "stalfos") || absl::StrContains(low, "goriya") ||
      absl::StrContains(low, "ghost") || absl::StrContains(low, "kirby") ||
      absl::StrContains(low, "puffstool") || absl::StrContains(low, "scrub") ||
      absl::StrContains(low, "guard") || absl::StrContains(low, "soldier") ||
      absl::StrContains(low, "wizzrobe") || absl::StrContains(low, "gibdo")) {
    return ApothecaryCategory::kEnemy;
  }
  if (absl::StrContains(low, "/objects/") ||
      absl::StrContains(low, "/mounts/") || absl::StrContains(low, "portal") ||
      absl::StrContains(low, "minecart") || absl::StrContains(low, "switch") ||
      absl::StrContains(low, "flower") || absl::StrContains(low, "diamond") ||
      absl::StrContains(low, "bridge") || absl::StrContains(low, "lily") ||
      absl::StrContains(low, "web") || absl::StrContains(low, "pedestal") ||
      absl::StrContains(low, "collectible")) {
    return ApothecaryCategory::kObject;
  }
  return ApothecaryCategory::kNpc;
}

void ClassifyVariantScopes(const std::vector<ApothecaryVariant>& variants,
                           std::vector<std::string>* worlds) {
  for (const auto& v : variants) {
    const std::string ws = Lower(v.world_scope);
    if (absl::StrContains(ws, "lw") || absl::StrContains(ws, "world0")) {
      AppendUnique(worlds, "world0");
    }
    if (absl::StrContains(ws, "dw") || absl::StrContains(ws, "abyss") ||
        absl::StrContains(ws, "world1")) {
      AppendUnique(worlds, "world1");
    }
    if (absl::StrContains(ws, "special") || absl::StrContains(ws, "sky")) {
      AppendUnique(worlds, "sky");
    }
    if (absl::StrContains(ws, "uw") || absl::StrContains(ws, "d1") ||
        absl::StrContains(ws, "d4") || absl::StrContains(ws, "d6") ||
        absl::StrContains(ws, "d8") || absl::StrContains(ws, "room")) {
      AppendUnique(worlds, "uw");
    }
    const std::string rs = Lower(v.room_scope);
    if (absl::StrContains(rs, "ow $8") || absl::StrContains(rs, "sky")) {
      AppendUnique(worlds, "sky");
    } else if (absl::StrContains(rs, "ow")) {
      AppendUnique(worlds, "world0");
    } else if (absl::StrContains(rs, "room") ||
               absl::StrContains(rs, "dungeon")) {
      AppendUnique(worlds, "uw");
    }
  }
}

void InferBeatsFromText(std::string_view blob,
                        const std::vector<std::string>& rooms,
                        const std::vector<std::string>& areas,
                        std::vector<std::string>* out_beats) {
  std::string combined(blob);
  for (const auto& r : rooms) {
    combined.push_back(' ');
    combined.append(r);
  }
  for (const auto& a : areas) {
    combined.push_back(' ');
    combined.append(a);
  }
  const std::string low = Lower(combined);

  struct BeatRule {
    const char* beat_id;
    std::initializer_list<const char*> keywords;
  };
  static constexpr BeatRule kRules[] = {
      {"B01_INTRO",
       {"intro", "kydrog", "farore", "forest of dreams", "girl maku", "$5a",
        "impa", "glade", "storm"}},
      {"B02_D1",
       {"d1", "mushroom", "toadstool", "manhandla", "grotto", "slingshot",
        "lamp"}},
      {"B03_POST_D1",
       {"deku", "ranch", "malon", "talon", "wayward", "ocarina", "tail pond",
        "mask salesman", "maple", "cucco", "cat", "running man", "postman"}},
      {"B04_D2", {"tail palace", "d2", "moldorm", "lanmola"}},
      {"B05_D3", {"kalyxo castle", "d3", "darknut", "castle"}},
      {"B06_HARBOR_S1", {"harbor", "shrine of wisdom", "lyra"}},
      {"B07_D4", {"zora", "d4", "pressure warden", "arrghus", "water gate"}},
      {"B08_MID_EXPLORE",
       {"snowpeak", "glacia", "twinrova", "ice", "wolfos", "pyramid",
        "chuchu"}},
      {"B09_S2_D6", {"goron", "dodongo", "minecart", "d6", "garo"}},
      {"B10_D7", {"dread galleon", "d7", "korl", "sea"}},
      {"B11_GARRISON_S3", {"garrison", "courage", "vaati", "vitreous"}},
      {"B12_SKY_D8",
       {"sky", "loomi", "wind tribe", "$84", "$85", "$86", "0x84", "0x85",
        "0x86", "$00f7", "0x00f7", "manta", "gyorg", "d8", "aether", "lakitu"}},
      {"B13_FORTRESS_FINALE",
       {"fortress", "ganon", "ganondorf", "finale", "zelda"}},
  };

  for (const auto& rule : kRules) {
    for (const char* kw : rule.keywords) {
      if (absl::StrContains(low, kw)) {
        AppendUnique(out_beats, rule.beat_id);
        break;
      }
    }
  }
}

struct SeedCandidateDef {
  const char* id;
  std::initializer_list<const char*> match_ids;
  const char* title;
  const char* queue_status;
  const char* category;
  std::initializer_list<const char*> worlds;
  std::initializer_list<const char*> beats;
  const char* minish_rel;
  const char* code_rel;
  const char* preview_rel;
  const char* note;
};

static constexpr SeedCandidateDef kSeedCandidates[] = {
    {"cand-darknut",
     {"sprite-$2d", "sprite-darknut", "asset-darknut"},
     "Darknut (Minish Cap)",
     "approved",
     "Enemy",
     {"uw", "world0"},
     {"B05_D3", "B11_GARRISON_S3"},
     "Game Boy Advance - The Legend of Zelda_ The Minish Cap - Enemies - "
     "Darknut.png",
     nullptr,
     nullptr,
     "Dungeon/Garrison knight upgrade to 4BPP (lw_sp4 + sp1)."},
    {"cand-king-dodongo",
     {"sprite-$8d", "sprite-kingdodongo", "asset-gbc_dodongo"},
     "King Dodongo (Goron Mines Full-Room Helmasaur+ALTTP Synthesis)",
     "approved",
     "Boss",
     {"uw", "world1"},
     {"B09_S2_D6"},
     "Custom _ Edited - The Legend of Zelda Customs - Bosses - King Dodongo "
     "(A Link to the Past-Style).gif",
     nullptr,
     nullptr,
     "Synthesize Goron Mines King Helmasaur + ALTTP King Dodongo poses into "
     "full-room boss arena."},
    {"cand-kydrog",
     {"sprite-$7b", "sprite-kydrognpc", "sprite-kydrogboss", "sprite-$cb",
      "sprite-$cc"},
     "Kydrog (Flagship 4BPP Shade Pass)",
     "approved",
     "Boss",
     {"world0", "uw"},
     {"B01_INTRO", "B11_GARRISON_S3", "B13_FORTRESS_FINALE"},
     nullptr,
     nullptr,
     nullptr,
     "Upgrade dark crimson/indigo cape shading to full 4BPP."},
    {"cand-d4-warden",
     {"sprite-d4_pressure_warden", "sprite-$d4", "sprite-pressurewarden"},
     "D4 Pressure Warden",
     "approved",
     "Boss",
     {"uw"},
     {"B07_D4"},
     nullptr,
     nullptr,
     nullptr,
     "Upgrade metallic Zora brass, glowing jade valves & steam/water tells to "
     "4BPP."},
    {"cand-d8-mantas-gyorg",
     {"sprite-$c3", "sprite-d8skyboss", "asset-twin_cloud_mantas"},
     "D8 Twin Cloud Mantas + MC Gyorg Pair Hybrid",
     "approved",
     "Boss",
     {"sky", "uw"},
     {"B12_SKY_D8"},
     "Game Boy Advance - The Legend of Zelda_ The Minish Cap - Bosses - Gyorg "
     "Pair.png",
     nullptr,
     "d8_boss_vs_mc_gyorg_audition.png",
     "Keep BG2 Solar Mother + OBJ Gale Manta engine; swap OBJ -> Blue Male "
     "Gyorg."},
    {"cand-impa-zelda",
     {"sprite-$cf", "sprite-impa"},
     "Impa + Revealed Princess Zelda (ALTTP-MC Base + WW-MC Bow)",
     "approved",
     "NPC",
     {"world0", "uw"},
     {"B01_INTRO", "B06_HARBOR_S1", "B13_FORTRESS_FINALE"},
     "Custom _ Edited - The Legend of Zelda Customs - Princess Zelda - Zelda "
     "(A Link to the Past, A Minish Cap-Style).png",
     nullptr,
     "zelda_alttp_mc_vs_ww_mc_compare.png",
     "Anchor on ALTTP-MC blue/blonde palette + harvest bow/action frames."},
    {"cand-running-man",
     {"sprite-$74", "sprite-runningman", "sprite-postman"},
     "Running Man ($74 -> MC Postman Slot 3)",
     "previewed",
     "NPC",
     {"world0"},
     {"B03_POST_D1"},
     nullptr,
     "Data/graphics/npcs/mc_running_man_4bpp_editable.png",
     "mc_running_man_4bpp_preview_board.png",
     "Stream 2048 B to Slot 3 ($C0-$FF) on OW $00; zero Slot-1 contention."},
    {"cand-cats-cuccos",
     {"sprite-$0b", "sprite-$28", "sprite-cucco", "sprite-cat"},
     "Village Cats & Cuccos (4BPP freeing $BC/$4E 3BPP)",
     "approved",
     "NPC",
     {"world0"},
     {"B01_INTRO", "B03_POST_D1"},
     "Game Boy Advance - The Legend of Zelda_ The Minish Cap - Non-Playable "
     "Characters - Cats.gif",
     nullptr,
     nullptr,
     "Migrating Cats to 4BPP reclaims existing 3BPP cat slots in $BC ($4E)."},
    {"cand-old-man",
     {"sprite-$f3", "sprite-$73", "sprite-oldman"},
     "Old Man (MC-Style Vanilla Replacement)",
     "approved_candidate",
     "NPC",
     {"world0", "uw"},
     {"B01_INTRO", "B02_D1"},
     "Custom _ Edited - The Legend of Zelda Customs - Other Characters - Old "
     "Man (The Minish Cap-Style).gif",
     nullptr,
     nullptr,
     "Replace one vanilla old man NPC cleanly on lw_sp4_universal."},
    {"cand-lakitu-cloud",
     {"sprite-$2f", "sprite-loomi", "asset-sky_loomi_4bpp"},
     "Lakitu (Cloud Perspective Ref & Sky Enemy)",
     "approved_ref",
     "Enemy",
     {"sky"},
     {"B12_SKY_D8"},
     "Game Boy Advance - The Legend of Zelda_ The Minish Cap - Enemies - "
     "Lakitu.png",
     nullptr,
     nullptr,
     "Perspective reference for Sky Loomi clouds + potential Sky Dungeon "
     "enemy."},
    {"cand-deku-flowers",
     {"asset-deku_flower", "asset-deku_flower_wings", "item-deku_mask"},
     "Deku Flowers for Deku Link",
     "approved",
     "Object",
     {"world0", "world1", "uw"},
     {"B03_POST_D1"},
     nullptr,
     "Data/graphics/editable/deku_flower/deku_flower_editable.png",
     nullptr,
     "Enhance Deku Flower pad + propeller wings palette/shading."},
    {"cand-toadstool-mushrooms",
     {"asset-deku_baba"},
     "Toadstool Woods / Mushroom Grotto MC Mushrooms",
     "approved_region_ref",
     "Object",
     {"world0", "uw"},
     {"B02_D1"},
     "Game Boy Advance - The Legend of Zelda_ The Minish Cap - Miscellaneous "
     "- Mushroom.png",
     nullptr,
     nullptr,
     "Interactive MC mushrooms & mushroom dungeon entrance/region styling."},
    {"cand-hw-items",
     {},
     "Hyrule Warriors Items (MC-Style)",
     "approved_ref",
     "Item",
     {"any"},
     {"B03_POST_D1", "B08_MID_EXPLORE"},
     "Custom _ Edited - The Legend of Zelda Customs - Items - Items (Hyrule "
     "Warriors, Minish Cap-Style).png",
     nullptr,
     nullptr,
     "In-game item sprite references."},
    {"cand-spear-moblin",
     {"sprite-$d0", "sprite-pigmoblin", "asset-pig_moblin"},
     "Spear Moblin & Multi-Moblin Variants",
     "idea",
     "Enemy",
     {"world0", "world1", "uw"},
     {"B08_MID_EXPLORE", "B11_GARRISON_S3"},
     "Game Boy Advance - The Legend of Zelda_ The Minish Cap - Enemies - Spear "
     "Moblin.png",
     nullptr,
     nullptr,
     "Support multiple Moblin archetypes across late-game OW and dungeons."},
    {"cand-skull-kid",
     {},
     "Skull Kid (Toadstool Woods / Deku Curse Twist)",
     "idea",
     "NPC",
     {"world0", "world1"},
     {"B02_D1", "B03_POST_D1"},
     "Custom _ Edited - The Legend of Zelda Customs - Skull Kid - Skull "
     "Kid.png",
     nullptr,
     nullptr,
     "Idea 1: map past Lost Woods. Idea 2: steals Deku Mask & curses Link."},
    {"cand-vaati-courage",
     {},
     "Vaati (Shrine of Courage Trial Upgrade Ref)",
     "idea_ref",
     "Boss",
     {"uw"},
     {"B11_GARRISON_S3"},
     "Custom _ Edited - The Legend of Zelda Customs - Bosses - Vaati (Zelda "
     "Oracles of-Style).png",
     nullptr,
     nullptr,
     "Upgrade Shrine of Courage fight into Phantom-Link / Dagobah trial."},
    {"cand-big-red-chuchu",
     {"sprite-helmetchuchu"},
     "Big Red (Rock) Chuchu (Desert Minish Mini-Boss)",
     "idea",
     "Boss",
     {"world1", "uw"},
     {"B08_MID_EXPLORE"},
     "Custom _ Edited - The Legend of Zelda Customs - Bosses - Big Red (Rock) "
     "Chuchu.png",
     nullptr,
     nullptr,
     "Potential Desert Minish-form mini-boss encounter."},
    {"cand-big-manhandla",
     {"asset-manhandla", "sprite-manhandla"},
     "Big Manhandla (Four Swords - Toadstool Swarm Split)",
     "deferred_to_toadstool_swarm",
     "Boss",
     {"uw"},
     {"B02_D1"},
     "Game Boy Advance - The Legend of Zelda_ Four Swords - Enemies & Bosses - "
     "Big Manhandla.png",
     nullptr,
     nullptr,
     "Evaluate separating Manhandla vs Minish Big Chuchu fight cleanly."},
    {"cand-capless-link",
     {},
     "Capless Link (Lost Hat Quest Idea)",
     "idea",
     "Object",
     {"world0"},
     {"B03_POST_D1"},
     "Game Boy Advance - The Legend of Zelda_ The Minish Cap - Playable "
     "Characters - Link (Capless).png",
     nullptr,
     nullptr,
     "Optional quest where Link temporarily loses his hat."},
    {"cand-keaton",
     {"sprite-churchcast", "asset-church_cast"},
     "Keaton (Open Clarification: Church Keaton vs MC Enemy)",
     "needs_clarification",
     "Enemy",
     {"world0", "uw"},
     {"B08_MID_EXPLORE"},
     "Game Boy Advance - The Legend of Zelda_ The Minish Cap - Enemies - "
     "Keaton.png",
     nullptr,
     nullptr,
     "Clarify keeping current church_cast Keaton vs adopting MC Keaton."},
};

std::string ExistingFilePath(const std::filesystem::path& path) {
  if (path.empty())
    return {};
  std::error_code ec;
  if (std::filesystem::is_regular_file(path, ec)) {
    return path.string();
  }
  return {};
}

std::string Slugify(std::string_view text) {
  std::string out;
  bool prev_dash = true;
  for (unsigned char ch : text) {
    if (std::isalnum(ch)) {
      out.push_back(static_cast<char>(std::tolower(ch)));
      prev_dash = false;
    } else if (!prev_dash) {
      out.push_back('-');
      prev_dash = true;
    }
  }
  while (!out.empty() && out.back() == '-')
    out.pop_back();
  return out;
}

bool SpriteAsmUses4Bpp(const std::filesystem::path& code_root,
                       const std::vector<std::string>& paths) {
  if (code_root.empty())
    return false;
  std::error_code ec;
  for (const auto& rel : paths) {
    const auto full = code_root / rel;
    if (!std::filesystem::is_regular_file(full, ec))
      continue;
    std::ifstream in(full);
    if (!in.is_open())
      continue;
    std::string line;
    while (std::getline(in, line)) {
      const std::string low = Lower(line);
      if (absl::StrContains(low, ".4bpp") ||
          (absl::StrContains(low, "incbin") &&
           (absl::StrContains(low, ".bin") ||
            absl::StrContains(low, "4bpp")))) {
        return true;
      }
    }
  }
  return false;
}

const CustomGfxAsset* FindMatchingManifestAsset(
    const CustomGfxManifest& manifest, std::string_view group,
    const std::vector<std::string>& paths) {
  std::string stem;
  if (!paths.empty()) {
    stem = Lower(std::filesystem::path(paths.front()).stem().string());
  }
  const std::string group_low = Lower(group);
  for (const auto& asset : manifest.assets) {
    const std::string aid = Lower(asset.id);
    const std::string comp = Lower(asset.compiled_4bpp);
    if (!group_low.empty() &&
        (group_low == aid || absl::StrContains(aid, group_low) ||
         absl::StrContains(group_low, aid) ||
         absl::StrContains(comp, group_low))) {
      return &asset;
    }
    if (!stem.empty() && absl::StrContains(aid, stem)) {
      return &asset;
    }
  }
  return nullptr;
}

struct SpriteCatalogItem {
  std::string id_hex;
  int numeric_id = -1;
  std::string primary_name;
  std::string yaze_label;
  std::string group;
  std::vector<std::string> paths;
  std::vector<ApothecaryVariant> variants;
};

void LoadSpriteCatalogJson(const std::filesystem::path& path,
                           std::map<std::string, SpriteCatalogItem>* out,
                           std::vector<std::string>* warnings) {
  std::ifstream in(path);
  if (!in.is_open())
    return;
  try {
    json doc = json::parse(in);
    if (!doc.contains("sprites") || !doc["sprites"].is_object())
      return;
    for (auto it = doc["sprites"].begin(); it != doc["sprites"].end(); ++it) {
      if (!it.value().is_object())
        continue;
      const auto& sp = it.value();
      SpriteCatalogItem item;
      item.id_hex = absl::AsciiStrToUpper(sp.value("id_hex", it.key()));
      if (auto parsed = ParseHexInt(item.id_hex)) {
        item.numeric_id = *parsed;
        item.id_hex = absl::StrFormat("$%02X", item.numeric_id);
      } else {
        item.numeric_id = sp.value("id_dec", -1);
      }
      item.primary_name = sp.value("primary_name", item.id_hex);
      item.yaze_label = sp.value("yaze_label", std::string{});
      item.group = sp.value("group", std::string{});
      if (sp.contains("paths") && sp["paths"].is_array()) {
        for (const auto& p : sp["paths"]) {
          if (p.is_string())
            item.paths.push_back(p.get<std::string>());
        }
      }
      if (sp.contains("variants") && sp["variants"].is_array()) {
        for (const auto& v : sp["variants"]) {
          if (!v.is_object())
            continue;
          ApothecaryVariant var;
          var.name = v.value("name", std::string{});
          var.display_label = v.value("display_label", std::string{});
          var.world_scope = v.value("world_scope", std::string{});
          var.room_scope = v.value("room_scope", std::string{});
          var.subtype = v.value("subtype", std::string{});
          var.notes = v.value("notes", std::string{});
          item.variants.push_back(std::move(var));
        }
      }
      (*out)[item.id_hex] = std::move(item);
    }
  } catch (const std::exception& e) {
    if (warnings) {
      warnings->push_back(
          absl::StrFormat("sprite_catalog.json parse error: %s", e.what()));
    }
  }
}

void LoadSpriteRegistryCsv(const std::filesystem::path& path,
                           std::map<std::string, SpriteCatalogItem>* out) {
  std::ifstream in(path);
  if (!in.is_open())
    return;
  std::string line;
  std::map<std::string, size_t> col;
  bool header_done = false;
  while (std::getline(in, line)) {
    if (line.empty())
      continue;
    const auto cells = ParseCsvRow(line);
    if (!header_done) {
      for (size_t i = 0; i < cells.size(); ++i) {
        col[Lower(Trim(cells[i]))] = i;
      }
      header_done = true;
      continue;
    }
    auto get = [&](std::string_view key) -> std::string {
      auto it = col.find(std::string(key));
      if (it == col.end() || it->second >= cells.size())
        return {};
      return Trim(cells[it->second]);
    };
    const std::string raw_id = get("id");
    auto numeric = ParseHexInt(raw_id);
    if (!numeric.has_value())
      continue;
    const std::string hex = absl::StrFormat("$%02X", *numeric);
    auto& item = (*out)[hex];
    item.id_hex = hex;
    item.numeric_id = *numeric;
    if (item.primary_name.empty())
      item.primary_name = get("name");
    if (item.yaze_label.empty())
      item.yaze_label = get("display_label");
    if (item.group.empty())
      item.group = get("group");
    for (const auto& p : SplitPipeList(get("paths"))) {
      AppendUnique(&item.paths, p);
    }
    ApothecaryVariant var;
    var.name = get("name");
    var.display_label = get("display_label");
    var.world_scope = get("world_scope");
    var.room_scope = get("room_scope");
    var.subtype = get("subtype");
    var.notes = get("notes");
    if (!var.name.empty() || !var.display_label.empty()) {
      item.variants.push_back(std::move(var));
    }
  }
}

}  // namespace

std::vector<uint8_t> ApothecaryPixelSheet::ToRgbaBytes() const {
  if (!valid())
    return {};
  std::vector<uint8_t> rgba(indexed_pixels.size() * 4, 0);
  for (size_t i = 0; i < indexed_pixels.size(); ++i) {
    const uint8_t idx = indexed_pixels[i];
    if (idx < palette_rgba.size()) {
      const auto& c = palette_rgba[idx];
      rgba[i * 4 + 0] = c.r;
      rgba[i * 4 + 1] = c.g;
      rgba[i * 4 + 2] = c.b;
      rgba[i * 4 + 3] = c.a;
    }
  }
  return rgba;
}

const std::vector<ApothecaryBeatInfo>& CanonicalApothecaryBeats() {
  static const std::vector<ApothecaryBeatInfo>* beats =
      new std::vector<ApothecaryBeatInfo>{
          {"B01_INTRO", "B01 Intro", "Storm / Loom / Forest of Dreams / Impa"},
          {"B02_D1", "B02 D1", "D1 Mushroom Grotto & Toadstool Woods"},
          {"B03_POST_D1", "B03 Post-D1",
           "Ranch, Deku Mask, Tail Pond, Village"},
          {"B04_D2", "B04 D2", "D2 Tail Palace"},
          {"B05_D3", "B05 D3", "D3 Kalyxo Castle"},
          {"B06_HARBOR_S1", "B06 Harbor/S1", "Harbor, Lyra & Shrine of Wisdom"},
          {"B07_D4", "B07 D4", "D4 Zora Temple"},
          {"B08_MID_EXPLORE", "B08 Mid Explore", "Snowpeak / Glacia / D5"},
          {"B09_S2_D6", "B09 S2/D6", "Goron Mines & Shrine of Power"},
          {"B10_D7", "B10 D7", "D7 Dread Galleon"},
          {"B11_GARRISON_S3", "B11 Garrison/S3",
           "Kalyxo Garrison & Shrine of Courage"},
          {"B12_SKY_D8", "B12 Sky/D8", "Sky Realm, Loomi & D8"},
          {"B13_FORTRESS_FINALE", "B13 Finale",
           "Fortress & Final Confrontation"},
  };
  return *beats;
}

bool IsApothecaryBeatSatisfied(std::string_view beat_id,
                               const OracleProgressionState& state) {
  if (beat_id == "B01_INTRO") {
    return state.game_state >= 1 || state.oosprog != 0;
  }
  if (beat_id == "B02_D1") {
    return state.IsDungeonComplete(1);
  }
  if (beat_id == "B03_POST_D1") {
    return state.IsDungeonComplete(1) &&
           (state.game_state >= 2 || (state.oosprog & 0x0F) != 0);
  }
  if (beat_id == "B04_D2") {
    return state.IsDungeonComplete(2);
  }
  if (beat_id == "B05_D3") {
    return state.IsDungeonComplete(3);
  }
  if (beat_id == "B06_HARBOR_S1") {
    return (state.pendants & 0x01) != 0 || (state.oosprog & 0x10) != 0;
  }
  if (beat_id == "B07_D4") {
    return state.IsDungeonComplete(4);
  }
  if (beat_id == "B08_MID_EXPLORE") {
    return state.IsDungeonComplete(5);
  }
  if (beat_id == "B09_S2_D6") {
    return state.IsDungeonComplete(6);
  }
  if (beat_id == "B10_D7") {
    return state.IsDungeonComplete(7);
  }
  if (beat_id == "B11_GARRISON_S3") {
    return (state.pendants & 0x04) != 0 || (state.oosprog2 & 0x04) != 0;
  }
  if (beat_id == "B12_SKY_D8") {
    return (state.oosprog2 & 0x10) != 0 || state.GetCrystalCount() >= 7;
  }
  if (beat_id == "B13_FORTRESS_FINALE") {
    return state.game_state >= 3 && state.GetCrystalCount() >= 7;
  }
  return false;
}

const std::vector<std::string>& ValidApothecaryVerdicts() {
  static const std::vector<std::string>* verdicts =
      new std::vector<std::string>{
          "",     "approve_4bpp", "keep_current",        "audition",
          "idea", "skip",         "needs_clarification",
  };
  return *verdicts;
}

std::string ApothecaryVerdictLabel(std::string_view verdict) {
  if (verdict == "approve_4bpp")
    return "Approve 4BPP Upgrade";
  if (verdict == "keep_current")
    return "Keep Current";
  if (verdict == "audition")
    return "Stage Audition";
  if (verdict == "idea")
    return "Queue Idea";
  if (verdict == "skip")
    return "Skip";
  if (verdict == "needs_clarification")
    return "Needs Clarification";
  return "(No verdict)";
}

std::string ApothecaryCategoryName(ApothecaryCategory category) {
  switch (category) {
    case ApothecaryCategory::kAll:
      return "All";
    case ApothecaryCategory::kBoss:
      return "Boss";
    case ApothecaryCategory::kEnemy:
      return "Enemy";
    case ApothecaryCategory::kNpc:
      return "NPC";
    case ApothecaryCategory::kObject:
      return "Object";
    case ApothecaryCategory::kItem:
      return "Item";
  }
  return "NPC";
}

ApothecaryCategory ParseApothecaryCategory(std::string_view value) {
  const std::string low = Lower(value);
  if (low == "all")
    return ApothecaryCategory::kAll;
  if (low == "boss")
    return ApothecaryCategory::kBoss;
  if (low == "enemy")
    return ApothecaryCategory::kEnemy;
  if (low == "object")
    return ApothecaryCategory::kObject;
  if (low == "item")
    return ApothecaryCategory::kItem;
  return ApothecaryCategory::kNpc;
}

std::string ApothecaryFormatName(ApothecaryFormat format) {
  switch (format) {
    case ApothecaryFormat::k4Bpp:
      return "4bpp";
    case ApothecaryFormat::k3Bpp:
      return "3bpp";
    case ApothecaryFormat::kCandidate:
      return "candidate";
  }
  return "3bpp";
}

absl::StatusOr<ApothecaryPixelSheet> DecodeCustomGfxLiveSheet(
    const CustomGfxManifest& manifest, const CustomGfxAsset& asset,
    size_t page_index) {
  const std::filesystem::path code_root(manifest.code_root);
  if (code_root.empty()) {
    return absl::FailedPreconditionError(
        "CustomGfxManifest code_root is empty");
  }

  const int bpp = std::clamp(asset.bpp, 2, 4);
  const size_t bytes_per_tile = static_cast<size_t>(8 * bpp);

  std::filesystem::path bin_path;
  if (!asset.yaze_4bpp_bin.empty()) {
    auto resolved = ResolveCustomGfxAssetPath(code_root, asset.yaze_4bpp_bin);
    if (resolved.ok() && std::filesystem::is_regular_file(*resolved)) {
      bin_path = *resolved;
    }
  }
  if (bin_path.empty() && !asset.compiled_4bpp.empty()) {
    auto resolved = ResolveCustomGfxAssetPath(code_root, asset.compiled_4bpp);
    if (resolved.ok() && std::filesystem::is_regular_file(*resolved)) {
      bin_path = *resolved;
    }
  }
  if (bin_path.empty()) {
    return absl::NotFoundError(
        absl::StrFormat("No binary 4BPP/3BPP file resolved for %s", asset.id));
  }

  ASSIGN_OR_RETURN(auto raw_bytes, ReadBinaryFile(bin_path));
  size_t offset = 0;
  size_t slice_bytes = raw_bytes.size();
  CustomGfxPage page{};
  bool have_page = false;
  if (!asset.pages.empty() && page_index < asset.pages.size()) {
    page = asset.pages[page_index];
    have_page = true;
    offset = static_cast<size_t>(page.offset);
    if (offset >= raw_bytes.size()) {
      return absl::OutOfRangeError(absl::StrFormat(
          "Page offset 0x%X beyond EOF (%zu) for %s",
          static_cast<unsigned>(offset), raw_bytes.size(), asset.id));
    }
    const size_t std_page_bytes = static_cast<size_t>(64) * bytes_per_tile;
    slice_bytes = std::min(std_page_bytes, raw_bytes.size() - offset);
  } else {
    slice_bytes = std::min<size_t>(raw_bytes.size(), 8 * 64 * bytes_per_tile);
  }

  slice_bytes = (slice_bytes / bytes_per_tile) * bytes_per_tile;
  if (slice_bytes == 0) {
    return absl::InvalidArgumentError(
        absl::StrFormat("Zero planar tiles in %s", bin_path.string()));
  }

  ASSIGN_OR_RETURN(
      auto decoded,
      zelda3::DecodePlanarSnesGraphics(
          std::span<const uint8_t>(raw_bytes.data() + offset, slice_bytes), bpp,
          16));

  std::array<uint16_t, 16> bgr_words = BuildFallbackGrayscaleBgr555(bpp);
  std::string pal_source = "Fallback Grayscale";
  if (have_page) {
    auto pal_path = ResolveCustomGfxPalettePath(manifest, asset, page);
    if (pal_path.ok()) {
      auto words = LoadBgr555PaletteFile(*pal_path);
      if (words.ok()) {
        bgr_words = *words;
        pal_source = pal_path->filename().string();
      }
    }
  } else if (!asset.yaze_pal.empty()) {
    auto pal_path = ResolveCustomGfxAssetPath(code_root, asset.yaze_pal);
    if (pal_path.ok()) {
      auto words = LoadBgr555PaletteFile(*pal_path);
      if (words.ok()) {
        bgr_words = *words;
        pal_source = pal_path->filename().string();
      }
    }
  }

  ApothecaryPixelSheet sheet;
  sheet.width = decoded.width;
  sheet.height = decoded.height;
  sheet.bpp = bpp;
  sheet.indexed_pixels = std::move(decoded.pixels);
  sheet.bgr555_words.assign(bgr_words.begin(), bgr_words.end());
  sheet.palette_rgba.resize(16);
  for (size_t i = 0; i < 16; ++i) {
    sheet.palette_rgba[i] = Bgr555ToRgba(bgr_words[i], i == 0);
  }
  sheet.source_label =
      absl::StrFormat("Live %dBPP: %s", bpp, bin_path.filename().string());
  sheet.palette_label = pal_source;
  return sheet;
}

absl::StatusOr<ApothecaryPixelSheet> DecodeRomSpriteLiveSheet(
    int sprite_id, Rom* rom, const zelda3::GameData* game_data,
    const ApothecaryPlacement* hint_placement,
    const zelda3::Overworld* cached_overworld, std::string_view hack_name) {
  if (sprite_id < 0 || sprite_id > 0xFF) {
    return absl::InvalidArgumentError("Sprite ID out of 0x00..0xFF range");
  }
  if ((!rom || !rom->is_loaded()) && !game_data) {
    return absl::FailedPreconditionError(
        "ROM or GameData must be loaded for live sprite decoding");
  }

  const uint8_t sid = static_cast<uint8_t>(sprite_id);
  const uint8_t subtype =
      hint_placement ? static_cast<uint8_t>(hint_placement->subtype) : 0;
  zelda3::Sprite sp(sid, 0, 0, subtype, 0, true);

  std::vector<uint8_t> gfx_buffer(0x10000, 0);
  zelda3::SpriteCgram cgram{};
  bool buffer_ready = false;
  std::string ctx_source = "Live ROM 3BPP";

  if (hint_placement &&
      hint_placement->kind == ApothecaryPlacement::Kind::kUnderworld && rom &&
      rom->is_loaded() && game_data) {
    auto room = zelda3::LoadRoomFromRom(rom, hint_placement->map_or_room_id);
    room.SetGameData(const_cast<zelda3::GameData*>(game_data));
    room.LoadRoomGraphics();
    const auto& room_gfx = room.get_gfx_buffer();
    std::copy(room_gfx.begin(), room_gfx.end(), gfx_buffer.begin());
    cgram = zelda3::BuildDungeonSpriteRenderPalette(room, game_data);
    ctx_source =
        absl::StrFormat("Live Room $%03X OAM", hint_placement->map_or_room_id);
    buffer_ready = true;
  } else if (hint_placement &&
             hint_placement->kind == ApothecaryPlacement::Kind::kOverworld &&
             cached_overworld && hint_placement->map_or_room_id >= 0 &&
             hint_placement->map_or_room_id < zelda3::kExpandedMapCount) {
    const auto* ow_map =
        cached_overworld->overworld_map(hint_placement->map_or_room_id);
    if (ow_map && !ow_map->current_graphics().empty()) {
      const size_t copy_len =
          std::min(gfx_buffer.size(), ow_map->current_graphics().size());
      std::copy_n(ow_map->current_graphics().data(), copy_len,
                  gfx_buffer.begin());
      cgram = zelda3::SpriteCgramFromPalette(ow_map->current_palette());
      ctx_source =
          absl::StrFormat("Live OW $%02X OAM", hint_placement->map_or_room_id);
      buffer_ready = true;
    }
  }

  if (!buffer_ready && game_data) {
    // Assemble sprite slots 8..15 from loaded GameData sheets and global/aux
    // sprite palettes so any ROM sprite renders live without static PNGs.
    std::array<uint8_t, 8> slots = {0x52, 0x53, 0x56, 0x57,
                                    0x58, 0x59, 0x5A, 0x5B};
    if (auto req = zelda3::SpriteOamRegistry::GetRequiredSheets(sid)) {
      for (size_t i = 0; i < 4; ++i) {
        if ((*req)[i] != 0)
          slots[i] = (*req)[i];
      }
    }
    for (size_t s = 0; s < slots.size(); ++s) {
      const uint8_t sheet_id = slots[s];
      if (sheet_id < game_data->raw_gfx_sheets.size() &&
          !game_data->raw_gfx_sheets[sheet_id].empty()) {
        const size_t dst = (8 + s) * 0x1000;
        const size_t n = std::min<size_t>(
            0x1000, game_data->raw_gfx_sheets[sheet_id].size());
        std::copy_n(game_data->raw_gfx_sheets[sheet_id].data(), n,
                    gfx_buffer.data() + dst);
      }
    }
    if (game_data->palette_groups.global_sprites.size() > 0) {
      CopyPaletteIntoCgram(game_data->palette_groups.global_sprites.palette(0),
                           144, 60, &cgram);
    }
    if (game_data->palette_groups.sprites_aux1.size() > 0) {
      CopyPaletteIntoCgram(game_data->palette_groups.sprites_aux1.palette(0),
                           208, 15, &cgram);
    }
    if (game_data->palette_groups.sprites_aux2.size() > 0) {
      CopyPaletteIntoCgram(game_data->palette_groups.sprites_aux2.palette(0),
                           224, 15, &cgram);
    }
    if (game_data->palette_groups.sprites_aux3.size() > 0) {
      CopyPaletteIntoCgram(game_data->palette_groups.sprites_aux3.palette(0),
                           128, 15, &cgram);
    }
    buffer_ready = true;
  }

  if (buffer_ready) {
    const auto* layout =
        zelda3::SpriteOamRegistry::GetPreviewOverride(sid, hack_name);
    if (!layout)
      layout = zelda3::SpriteOamRegistry::GetLayout(sid);
    const auto preview = zelda3::RenderSpritePreview(sp, gfx_buffer, layout);
    if (preview.status == zelda3::SpritePreviewStatus::kOk &&
        preview.width > 0 && preview.height > 0 &&
        preview.indices.size() == static_cast<size_t>(preview.width) *
                                      static_cast<size_t>(preview.height)) {
      ApothecaryPixelSheet out;
      out.width = preview.width;
      out.height = preview.height;
      out.bpp = 8;
      out.indexed_pixels = std::move(preview.indices);
      out.palette_rgba.resize(256);
      for (size_t i = 0; i < 256; ++i) {
        const bool clear = (i == 0 || (i % 16) == 0);
        out.palette_rgba[i] = {cgram[i].r, cgram[i].g, cgram[i].b,
                               static_cast<uint8_t>(clear ? 0 : 255)};
      }
      if (game_data && game_data->palette_groups.global_sprites.size() > 0) {
        const auto& gpal = game_data->palette_groups.global_sprites.palette(0);
        for (size_t i = 0; i < std::min<size_t>(16, gpal.size()); ++i) {
          out.bgr555_words.push_back(gpal[i].snes());
        }
      }
      out.source_label = ctx_source;
      out.palette_label = "ROM Sprite CGRAM";
      return out;
    }
  }

  // Raw live ROM sheet fallback (for custom 65816 sprites without C++ OAM table)
  if (game_data) {
    int chosen_sheet = -1;
    if (auto req = zelda3::SpriteOamRegistry::GetRequiredSheets(sid)) {
      if ((*req)[0] < game_data->raw_gfx_sheets.size() &&
          !game_data->raw_gfx_sheets[(*req)[0]].empty()) {
        chosen_sheet = (*req)[0];
      }
    }
    if (chosen_sheet < 0) {
      // Pick sprite sheet slot near 0x52+ if present, otherwise first non-empty
      for (int cand : {0x52 + (sid % 0x30), 0x52, 0x53, 0x56}) {
        if (cand >= 0 &&
            cand < static_cast<int>(game_data->raw_gfx_sheets.size()) &&
            !game_data->raw_gfx_sheets[static_cast<size_t>(cand)].empty()) {
          chosen_sheet = cand;
          break;
        }
      }
    }
    if (chosen_sheet >= 0) {
      const auto& raw =
          game_data->raw_gfx_sheets[static_cast<size_t>(chosen_sheet)];
      if (raw.size() >= 128 * 32) {
        ApothecaryPixelSheet out;
        out.width = 128;
        out.height = 32;
        out.bpp = 3;
        out.indexed_pixels.assign(raw.begin(), raw.begin() + 128 * 32);
        auto fallback = BuildFallbackGrayscaleBgr555(3);
        out.bgr555_words.assign(fallback.begin(), fallback.begin() + 8);
        if (game_data->palette_groups.global_sprites.size() > 0) {
          const auto& gpal =
              game_data->palette_groups.global_sprites.palette(0);
          out.bgr555_words.clear();
          for (size_t i = 0; i < std::min<size_t>(16, gpal.size()); ++i) {
            out.bgr555_words.push_back(gpal[i].snes());
          }
        }
        out.palette_rgba.resize(16);
        for (size_t i = 0; i < out.bgr555_words.size() && i < 16; ++i) {
          out.palette_rgba[i] = Bgr555ToRgba(out.bgr555_words[i], i == 0);
        }
        out.source_label =
            absl::StrFormat("Live ROM Sheet $%02X", chosen_sheet);
        out.palette_label = "Global Sprites CGRAM";
        return out;
      }
    }
  }

  return absl::NotFoundError(absl::StrFormat(
      "No live ROM sprite buffer decoded for $%02X", sprite_id));
}

absl::StatusOr<ApothecaryPixelSheet> DecodeRomItemSheet(
    uint8_t item_id, const zelda3::GameData* game_data) {
  if (!game_data) {
    return absl::FailedPreconditionError(
        "GameData must be loaded to decode live item sheets");
  }
  // HUD / Item / Pickups reside in vanilla sheets $6C-$6F and $36-$37.
  for (int sheet_id : {0x6E, 0x6F, 0x6C, 0x6D, 0x36}) {
    if (sheet_id < static_cast<int>(game_data->raw_gfx_sheets.size()) &&
        game_data->raw_gfx_sheets[static_cast<size_t>(sheet_id)].size() >=
            128 * 32) {
      const auto& raw =
          game_data->raw_gfx_sheets[static_cast<size_t>(sheet_id)];
      ApothecaryPixelSheet out;
      out.width = 128;
      out.height = 32;
      out.bpp = 3;
      out.indexed_pixels.assign(raw.begin(), raw.begin() + 128 * 32);
      auto fallback = BuildFallbackGrayscaleBgr555(3);
      out.bgr555_words.assign(fallback.begin(), fallback.end());
      if (game_data->palette_groups.hud.size() > 0) {
        const auto& hpal = game_data->palette_groups.hud.palette(0);
        out.bgr555_words.clear();
        for (size_t i = 0; i < std::min<size_t>(16, hpal.size()); ++i) {
          out.bgr555_words.push_back(hpal[i].snes());
        }
      }
      out.palette_rgba.resize(16);
      for (size_t i = 0; i < out.bgr555_words.size() && i < 16; ++i) {
        out.palette_rgba[i] = Bgr555ToRgba(out.bgr555_words[i], i == 0);
      }
      out.source_label = absl::StrFormat(
          "Live ROM Item Sheet $%02X (ID 0x%02X)", sheet_id, item_id);
      out.palette_label = "ROM HUD Palette";
      return out;
    }
  }
  return absl::NotFoundError("ROM item graphics sheets not loaded");
}

absl::StatusOr<std::vector<ApothecaryChestRecord>> ScanRomChests(
    const Rom* rom) {
  if (!rom || !rom->is_loaded()) {
    return absl::InvalidArgumentError("ROM must be loaded to scan chests");
  }
  const auto& rom_data = rom->vector();
  std::vector<ApothecaryChestRecord> out;
  if (zelda3::kChestsDataPointer1 + 2 >= static_cast<int>(rom_data.size()) ||
      zelda3::kChestsLengthPointer + 1 >= static_cast<int>(rom_data.size())) {
    return out;
  }

  const auto expanded = rom::InspectExpandedTables(rom_data);
  if (!expanded.ok()) {
    return expanded.status();
  }
  const size_t capacity_records =
      (expanded->has_value() && (*expanded)->has_chests_512())
          ? static_cast<size_t>((*expanded)->chest_capacity)
          : static_cast<size_t>(zelda3::kChestTableCapacityRecords);

  const uint32_t snes_ptr =
      (static_cast<uint32_t>(rom_data[zelda3::kChestsDataPointer1 + 2]) << 16) |
      (static_cast<uint32_t>(rom_data[zelda3::kChestsDataPointer1 + 1]) << 8) |
      static_cast<uint32_t>(rom_data[zelda3::kChestsDataPointer1]);
  if (snes_ptr == 0)
    return out;
  const int cpos = static_cast<int>(SnesToPc(snes_ptr));
  if (cpos < 0 || static_cast<size_t>(cpos) >= rom_data.size()) {
    return out;
  }

  const size_t byte_length =
      (static_cast<size_t>(rom_data[zelda3::kChestsLengthPointer + 1]) << 8) |
      static_cast<size_t>(rom_data[zelda3::kChestsLengthPointer]);
  const size_t bounded_len = std::min<size_t>(
      byte_length, rom_data.size() - static_cast<size_t>(cpos));
  const size_t record_count = std::min<size_t>(
      bounded_len / zelda3::kChestTableRecordSize, capacity_records);

  out.reserve(record_count);
  for (size_t i = 0; i < record_count; ++i) {
    const size_t off =
        static_cast<size_t>(cpos) + (i * zelda3::kChestTableRecordSize);
    if (off + 2 >= rom_data.size())
      break;
    const uint16_t raw_room = static_cast<uint16_t>(rom_data[off]) |
                              (static_cast<uint16_t>(rom_data[off + 1]) << 8);
    ApothecaryChestRecord rec;
    rec.room_id = raw_room & 0x7FFF;
    rec.big_chest = (raw_room & 0x8000) != 0;
    rec.item_id = rom_data[off + 2];
    out.push_back(rec);
  }
  return out;
}

absl::StatusOr<ApothecaryRomScanResult> ScanRomPlacements(
    Rom* rom, const zelda3::Overworld* cached_overworld) {
  if (!rom || !rom->is_loaded()) {
    return absl::InvalidArgumentError(
        "ROM must be loaded to scan OW/UW placements");
  }

  ApothecaryRomScanResult result;
  result.rom_loaded = true;
  result.rom_title = rom->title();

  // 1. Scan Overworld 0x00..0xBF across phases 0..2
  if (cached_overworld && cached_overworld->is_loaded()) {
    result.ow_maps_scanned = zelda3::kExpandedMapCount;
    for (int phase = 0; phase < 3; ++phase) {
      const auto& sprites = cached_overworld->sprites(phase);
      for (const auto& sp : sprites) {
        if (sp.deleted())
          continue;
        const int map_id = sp.map_id();
        if (map_id < 0 || map_id >= zelda3::kExpandedMapCount)
          continue;
        ApothecaryPlacement p;
        p.kind = ApothecaryPlacement::Kind::kOverworld;
        p.map_or_room_id = map_id;
        p.phase = phase;
        p.x = sp.nx();
        p.y = sp.ny();
        p.sprite_id = sp.id();
        p.subtype = sp.subtype();
        p.world = WorldForOverworldArea(map_id);
        p.target = absl::StrFormat("ow:0x%02X", map_id);
        p.label =
            absl::StrFormat("OW $%02X P%d (%d,%d)", map_id, phase, p.x, p.y);
        result.placements_by_sprite[p.sprite_id].push_back(std::move(p));
        ++result.total_ow_placements;
      }
    }
  } else {
    const auto ow_layout = zelda3::GetOverworldSpriteLayout(*rom);
    int max_ow = 0;
    for (int phase = 0; phase < 3; ++phase) {
      const int table_pc = ow_layout.tables[phase];
      const int count =
          std::clamp(ow_layout.counts[phase], 0, zelda3::kExpandedMapCount);
      max_ow = std::max(max_ow, count);
      if (table_pc <= 0)
        continue;
      for (int map_id = 0; map_id < count; ++map_id) {
        const int ptr_pc = table_pc + map_id * 2;
        if (ptr_pc + 1 >= static_cast<int>(rom->size()))
          break;
        auto bytes_or = zelda3::ReadOverworldSpriteList(*rom, ptr_pc);
        if (!bytes_or.ok())
          continue;
        const auto& bytes = *bytes_or;
        for (size_t pos = 0; pos + 2 < bytes.size(); pos += 3) {
          if (bytes[pos] == 0xFF)
            break;
          ApothecaryPlacement p;
          p.kind = ApothecaryPlacement::Kind::kOverworld;
          p.map_or_room_id = map_id;
          p.phase = phase;
          p.y = bytes[pos] & 0x3F;
          p.x = bytes[pos + 1] & 0x3F;
          p.sprite_id = bytes[pos + 2];
          p.world = WorldForOverworldArea(map_id);
          p.target = absl::StrFormat("ow:0x%02X", map_id);
          p.label =
              absl::StrFormat("OW $%02X P%d (%d,%d)", map_id, phase, p.x, p.y);
          result.placements_by_sprite[p.sprite_id].push_back(std::move(p));
          ++result.total_ow_placements;
        }
      }
    }
    result.ow_maps_scanned = max_ow;
  }

  // 2. Scan Underworld 0x000..ResolveRoomCount(rom)-1
  const int room_count = std::min(zelda3::ResolveRoomCount(rom), 0x140);
  result.uw_rooms_scanned = room_count;
  for (int room_id = 0; room_id < room_count; ++room_id) {
    zelda3::Room room(room_id, rom);
    room.LoadSprites(/*resolve_names=*/false);
    for (const auto& sp : room.GetSprites()) {
      if (sp.deleted())
        continue;
      ApothecaryPlacement p;
      p.kind = ApothecaryPlacement::Kind::kUnderworld;
      p.map_or_room_id = room_id;
      p.x = sp.nx();
      p.y = sp.ny();
      p.sprite_id = sp.id();
      p.subtype = sp.subtype();
      p.world = "uw";
      p.target = absl::StrFormat("room:0x%03X", room_id);
      p.label = absl::StrFormat("Room $%03X (%d,%d)", room_id, p.x, p.y);
      result.placements_by_sprite[p.sprite_id].push_back(std::move(p));
      ++result.total_uw_placements;
    }
  }

  // 3. Scan Chest table once
  auto chests_or = ScanRomChests(rom);
  if (chests_or.ok()) {
    result.all_chests = std::move(*chests_or);
    for (const auto& chest : result.all_chests) {
      result.chests_by_room[chest.room_id].push_back(chest);
    }
  }

  return result;
}

absl::StatusOr<std::vector<ApothecaryCandidate>> ParseIntakeQueueMarkdown(
    const std::filesystem::path& queue_md_path,
    const std::filesystem::path& minish_dir,
    const std::filesystem::path& brain_media_dir,
    const std::filesystem::path& code_root) {
  std::vector<ApothecaryCandidate> out;
  std::set<std::string> seen_norm_titles;

  auto resolve_opt = [](const std::filesystem::path& base,
                        const char* rel) -> std::string {
    if (!rel || base.empty())
      return {};
    return ExistingFilePath(base / rel);
  };

  for (const auto& seed : kSeedCandidates) {
    ApothecaryCandidate c;
    c.id = seed.id;
    c.title = seed.title;
    c.queue_status = seed.queue_status;
    c.category = seed.category;
    c.note = seed.note;
    for (const char* m : seed.match_ids)
      c.match_ids.emplace_back(m);
    for (const char* w : seed.worlds)
      c.worlds.emplace_back(w);
    for (const char* b : seed.beats)
      c.beat_ids.emplace_back(b);
    if (seed.minish_rel)
      c.sheet_path = resolve_opt(minish_dir, seed.minish_rel);
    if (c.sheet_path.empty() && seed.code_rel) {
      c.sheet_path = resolve_opt(code_root, seed.code_rel);
    }
    if (seed.preview_rel) {
      c.preview_override_path = resolve_opt(brain_media_dir, seed.preview_rel);
    }
    seen_norm_titles.insert(NormalizeAlnumLower(c.title));
    out.push_back(std::move(c));
  }

  if (queue_md_path.empty())
    return out;
  std::ifstream in(queue_md_path);
  if (!in.is_open())
    return out;

  std::string section_status = "idea";
  std::string line;
  while (std::getline(in, line)) {
    const std::string trimmed = Trim(line);
    if (absl::StartsWith(trimmed, "## ")) {
      const std::string low = Lower(trimmed);
      if (absl::StrContains(low, "active")) {
        section_status = "previewed";
      } else if (absl::StrContains(low, "approved")) {
        section_status = "approved";
      } else if (absl::StrContains(low, "clarification")) {
        section_status = "needs_clarification";
      } else if (absl::StrContains(low, "already imported") ||
                 absl::StrContains(low, "skipped")) {
        section_status = "resolved";
      } else {
        section_status = "idea";
      }
      continue;
    }
    if (section_status == "resolved")
      continue;
    if (!absl::StartsWith(trimmed, "|"))
      continue;
    if (absl::StrContains(trimmed, "---"))
      continue;

    std::vector<std::string> cols;
    for (std::string_view part : absl::StrSplit(trimmed, '|')) {
      std::string cell = Trim(part);
      if (!cell.empty())
        cols.push_back(std::move(cell));
    }
    if (cols.size() < 2)
      continue;
    const std::string col0_low = Lower(cols[0]);
    if (col0_low == "item" || col0_low == "candidate" || col0_low == "asset") {
      continue;
    }

    // Strip markdown bold/code markers
    std::string title = cols[0];
    std::string cleaned;
    for (char ch : title) {
      if (ch != '*' && ch != '`')
        cleaned.push_back(ch);
    }
    cleaned = Trim(cleaned);
    if (cleaned.empty())
      continue;

    const std::string norm = NormalizeAlnumLower(cleaned);
    bool duplicate = false;
    for (const auto& seen : seen_norm_titles) {
      if (!norm.empty() && !seen.empty() &&
          (absl::StrContains(seen, norm) || absl::StrContains(norm, seen))) {
        duplicate = true;
        break;
      }
    }
    if (duplicate)
      continue;
    seen_norm_titles.insert(norm);

    ApothecaryCandidate extra;
    extra.id = "cand-" + Slugify(cleaned);
    extra.title = cleaned;
    extra.queue_status = section_status;
    extra.category =
        ApothecaryCategoryName(InferCategoryFromMetadata({}, cleaned, cleaned));
    extra.note = cols.size() >= 3 ? cols.back() : cols[1];
    InferBeatsFromText(cleaned + " " + extra.note, {}, {}, &extra.beat_ids);
    extra.worlds.push_back("world0");
    out.push_back(std::move(extra));
  }

  return out;
}

absl::Status ValidateApothecaryFeedback(
    std::string_view entry_id, const ApothecaryFeedbackRecord& record) {
  const std::string eid = Trim(entry_id);
  if (eid.empty() || eid.size() > 96) {
    return absl::InvalidArgumentError("Invalid apothecary entry ID length");
  }
  for (unsigned char ch : eid) {
    const bool ok = std::isalnum(ch) || ch == '.' || ch == '_' || ch == '$' ||
                    ch == ':' || ch == '-';
    if (!ok) {
      return absl::InvalidArgumentError(
          absl::StrFormat("Invalid character in entry ID: %s", eid));
    }
  }
  const auto& valid = ValidApothecaryVerdicts();
  if (std::find(valid.begin(), valid.end(), record.verdict) == valid.end()) {
    return absl::InvalidArgumentError(
        absl::StrFormat("Unsupported apothecary verdict: %s", record.verdict));
  }
  return absl::OkStatus();
}

absl::StatusOr<std::map<std::string, ApothecaryFeedbackRecord>>
LoadApothecaryFeedback(const std::filesystem::path& feedback_path) {
  std::map<std::string, ApothecaryFeedbackRecord> out;
  std::error_code ec;
  if (!std::filesystem::is_regular_file(feedback_path, ec)) {
    return out;
  }
  std::ifstream in(feedback_path);
  if (!in.is_open()) {
    return absl::PermissionDeniedError(
        absl::StrFormat("Unable to open %s", feedback_path.string()));
  }
  try {
    json raw = json::parse(in);
    if (!raw.is_object())
      return absl::DataLossError("Apothecary feedback must be a JSON object");
    for (auto it = raw.begin(); it != raw.end(); ++it) {
      if (!it.value().is_object())
        continue;
      ApothecaryFeedbackRecord rec;
      rec.verdict = it.value().value("verdict", std::string{});
      rec.beat_id = it.value().value("beat_id", std::string{});
      rec.target_world = it.value().value("target_world", std::string{});
      rec.note = it.value().value("note", std::string{});
      rec.updated_at = it.value().value("updated_at", std::string{});
      out[it.key()] = std::move(rec);
    }
  } catch (const std::exception& e) {
    return absl::DataLossError(absl::StrFormat(
        "Failed parsing %s: %s", feedback_path.string(), e.what()));
  }
  return out;
}

absl::Status SaveApothecaryFeedback(
    const std::filesystem::path& feedback_path,
    const std::map<std::string, ApothecaryFeedbackRecord>& records) {
  if (feedback_path.empty()) {
    return absl::InvalidArgumentError("Feedback file path is empty");
  }
  std::error_code ec;
  std::filesystem::create_directories(feedback_path.parent_path(), ec);
  if (ec) {
    return absl::InternalError(
        absl::StrFormat("Failed creating directory %s: %s",
                        feedback_path.parent_path().string(), ec.message()));
  }

  json root = json::object();
  for (const auto& [eid, rec] : records) {
    root[eid] = json{
        {"verdict", rec.verdict},           {"beat_id", rec.beat_id},
        {"target_world", rec.target_world}, {"note", rec.note},
        {"updated_at", rec.updated_at},
    };
  }

  const auto tmp_path =
      feedback_path.parent_path() /
      absl::StrFormat(".%s.tmp", feedback_path.filename().string());
  {
    std::ofstream out(tmp_path, std::ios::binary | std::ios::trunc);
    if (!out.is_open()) {
      return absl::PermissionDeniedError(absl::StrFormat(
          "Cannot write temp feedback file: %s", tmp_path.string()));
    }
    out << root.dump(2) << '\n';
    out.flush();
    if (!out.good()) {
      return absl::InternalError(absl::StrFormat(
          "Failed writing feedback JSON to %s", tmp_path.string()));
    }
  }
  std::filesystem::rename(tmp_path, feedback_path, ec);
  if (ec) {
    return absl::InternalError(absl::StrFormat(
        "Atomic rename failed (%s -> %s): %s", tmp_path.string(),
        feedback_path.string(), ec.message()));
  }
  return absl::OkStatus();
}

absl::Status AppendApothecaryUpdateJsonl(
    const std::filesystem::path& updates_path, std::string_view entry_id,
    const ApothecaryFeedbackRecord& record) {
  if (updates_path.empty()) {
    return absl::InvalidArgumentError("Updates jsonl path is empty");
  }
  std::error_code ec;
  std::filesystem::create_directories(updates_path.parent_path(), ec);
  if (ec) {
    return absl::InternalError(ec.message());
  }

  std::vector<std::string> summary_parts;
  summary_parts.push_back(absl::StrFormat("Apothecary [%s]", entry_id));
  if (!record.verdict.empty()) {
    summary_parts.push_back("verdict=" + record.verdict);
  }
  if (!record.beat_id.empty()) {
    summary_parts.push_back("beat=" + record.beat_id);
  }
  if (!record.target_world.empty()) {
    summary_parts.push_back("target=" + record.target_world);
  }
  if (!record.note.empty()) {
    summary_parts.push_back(record.note.substr(0, 180));
  }

  std::string joined;
  for (size_t i = 0; i < summary_parts.size(); ++i) {
    if (i > 0)
      joined += " · ";
    joined += summary_parts[i];
  }

  json ids = json::array();
  if (!record.beat_id.empty())
    ids.push_back(record.beat_id);
  ids.push_back(std::string(entry_id));

  const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                      std::chrono::system_clock::now().time_since_epoch())
                      .count();
  json row = {
      {"id", absl::StrFormat("u-%lld", static_cast<long long>(ms))},
      {"ts",
       record.updated_at.empty() ? CurrentUtcIso8601() : record.updated_at},
      {"agent", "scawful"},
      {"status", "note"},
      {"text", joined},
      {"ids", ids},
      {"ref", absl::StrFormat("/apothecary?q=%s", entry_id)},
  };

  std::ofstream out(updates_path, std::ios::app | std::ios::binary);
  if (!out.is_open()) {
    return absl::PermissionDeniedError(absl::StrFormat(
        "Cannot append updates.jsonl: %s", updates_path.string()));
  }
  out << row.dump() << '\n';
  out.flush();
  return out.good() ? absl::OkStatus()
                    : absl::InternalError("Failed appending updates.jsonl");
}

ApothecaryFeedbackSubmitResult SubmitApothecaryFeedback(
    const std::filesystem::path& board_dir, std::string_view entry_id,
    ApothecaryFeedbackRecord record, ApothecaryHttpPostFn http_post,
    std::string_view base_url) {
  ApothecaryFeedbackSubmitResult res;
  const std::string eid = Trim(entry_id);
  record.verdict = Trim(record.verdict);
  record.beat_id = Trim(record.beat_id);
  record.target_world = Trim(record.target_world).substr(0, 80);
  record.note = Trim(record.note).substr(0, 1000);
  if (record.updated_at.empty()) {
    record.updated_at = CurrentUtcIso8601();
  }
  res.record = record;

  if (auto valid = ValidateApothecaryFeedback(eid, record); !valid.ok()) {
    res.message = std::string(valid.message());
    return res;
  }

  std::string http_error;
  if (http_post) {
    std::string url(base_url);
    while (!url.empty() && url.back() == '/')
      url.pop_back();
    url += "/api/apothecary/feedback";
    json body = {
        {"entry_id", eid},           {"verdict", record.verdict},
        {"beat_id", record.beat_id}, {"target_world", record.target_world},
        {"note", record.note},
    };
    auto post_or = http_post(url, body.dump());
    if (post_or.ok() && post_or->first >= 200 && post_or->first < 300) {
      try {
        json resp = json::parse(post_or->second);
        if (resp.value("ok", false)) {
          if (resp.contains("feedback") && resp["feedback"].is_object()) {
            const auto& fb = resp["feedback"];
            res.record.verdict = fb.value("verdict", record.verdict);
            res.record.beat_id = fb.value("beat_id", record.beat_id);
            res.record.target_world =
                fb.value("target_world", record.target_world);
            res.record.note = fb.value("note", record.note);
            res.record.updated_at = fb.value("updated_at", record.updated_at);
          }
          res.ok = true;
          res.synced_remote = true;
          res.saved_local = true;
          res.message = "Synced feedback to Planning Board (" + url + ")";
          return res;
        }
        http_error = resp.value("error", "Planning Board returned ok=false");
      } catch (const std::exception& e) {
        http_error = std::string("Invalid JSON response: ") + e.what();
      }
    } else if (!post_or.ok()) {
      http_error = std::string(post_or.status().message());
    } else {
      http_error = absl::StrFormat("HTTP %d", post_or->first);
    }
  }

  // Fallback / offline persistence directly to board_dir files
  if (board_dir.empty()) {
    res.message = http_error.empty()
                      ? "No Planning Board directory configured for local save"
                      : "Board sync failed: " + http_error;
    return res;
  }

  const auto fb_path = board_dir / "apothecary_feedback.json";
  const auto updates_path = board_dir / "updates.jsonl";
  std::error_code ec;
  std::filesystem::create_directories(board_dir, ec);
  if (ec) {
    res.message = ec.message();
    return res;
  }
  // board.py takes this same lock before changing the feedback store.
  auto status =
      WithSourceFileLock(board_dir / ".board.lock", [&]() -> absl::Status {
        ASSIGN_OR_RETURN(auto store, LoadApothecaryFeedback(fb_path));
        store[eid] = res.record;
        RETURN_IF_ERROR(SaveApothecaryFeedback(fb_path, store));
        res.saved_local = true;
        return AppendApothecaryUpdateJsonl(updates_path, eid, res.record);
      });
  if (!status.ok()) {
    res.message =
        res.saved_local
            ? absl::StrFormat("Feedback saved. Activity log update failed: %s",
                              status.message())
            : std::string(status.message());
    return res;
  }

  res.ok = true;
  res.synced_remote = false;
  res.saved_local = true;
  res.message = http_error.empty()
                    ? "Saved feedback locally to apothecary_feedback.json"
                    : absl::StrFormat(
                          "Board offline (%s); saved locally to "
                          "apothecary_feedback.json",
                          http_error);
  return res;
}

absl::StatusOr<ApothecaryIndex> ApothecaryIndex::Load(
    const ApothecaryIndexLoadOptions& opts) {
  ApothecaryIndex idx;
  idx.generated_at = CurrentUtcIso8601();
  idx.code_root = opts.code_root.string();
  idx.board_dir = opts.board_dir.string();

  // 1. Custom 4BPP manifest (Data/graphics/yaze_editable_manifest.json)
  if (!opts.code_root.empty()) {
    const auto manifest_path =
        opts.code_root / CustomGfxManifest::kDefaultRelativePath;
    std::error_code ec;
    if (std::filesystem::is_regular_file(manifest_path, ec)) {
      auto manifest_or =
          CustomGfxManifest::LoadFromFile(manifest_path, opts.code_root);
      if (manifest_or.ok()) {
        idx.custom_gfx_manifest = std::move(*manifest_or);
      } else {
        idx.warnings.push_back(std::string(manifest_or.status().message()));
      }
    }
  }

  // 2. Sprite catalog JSON + optional registry CSV fallback
  std::map<std::string, SpriteCatalogItem> sprite_catalog;
  if (!opts.code_root.empty()) {
    const auto catalog_path = opts.code_root / "Data/sprite_catalog.json";
    std::error_code ec;
    if (std::filesystem::is_regular_file(catalog_path, ec)) {
      LoadSpriteCatalogJson(catalog_path, &sprite_catalog, &idx.warnings);
    }
    const auto registry_path = opts.code_root / "Sprites/registry.csv";
    if (std::filesystem::is_regular_file(registry_path, ec)) {
      LoadSpriteRegistryCsv(registry_path, &sprite_catalog);
    }
  }

  // 3. Tracker items from board_dir/atlas.json (optional metadata + SRAM IDs)
  struct TrackerRow {
    std::string id;
    std::string name;
    std::string beat;
    std::string location;
    std::string receipt;
    std::string sram;
    std::string note;
  };
  std::vector<TrackerRow> tracker_rows;
  if (!opts.board_dir.empty()) {
    const auto atlas_path = opts.board_dir / "atlas.json";
    std::error_code ec;
    if (std::filesystem::is_regular_file(atlas_path, ec)) {
      std::ifstream in(atlas_path);
      if (in.is_open()) {
        try {
          json atlas = json::parse(in);
          if (atlas.contains("tracker") && atlas["tracker"].contains("items") &&
              atlas["tracker"]["items"].is_array()) {
            for (const auto& item : atlas["tracker"]["items"]) {
              if (!item.is_object())
                continue;
              TrackerRow row;
              row.id = item.value("id", std::string{});
              row.name = item.value("name", row.id);
              row.beat = item.value("beat", std::string{});
              row.location = item.value("location", std::string{});
              row.receipt = item.value("receipt", std::string{});
              row.sram = item.value("sram", std::string{});
              row.note = item.value("note", std::string{});
              if (!row.id.empty())
                tracker_rows.push_back(std::move(row));
            }
          }
        } catch (const std::exception& e) {
          idx.warnings.push_back(
              absl::StrFormat("atlas.json parse error: %s", e.what()));
        }
      }
    }
  }

  // 4. Live ROM OW/UW/Chest Scan
  ApothecaryRomScanResult rom_scan;
  if (opts.rom && opts.rom->is_loaded()) {
    idx.rom_loaded = true;
    idx.rom_title = opts.rom->title();
    if (opts.scan_rom_placements) {
      auto scan_or = ScanRomPlacements(opts.rom, opts.cached_overworld);
      if (scan_or.ok()) {
        rom_scan = std::move(*scan_or);
      } else {
        idx.warnings.push_back(std::string(scan_or.status().message()));
      }
    }
  }

  // 5. QUEUE.md / Donor Candidates (disk PNGs ONLY for unlanded candidates)
  auto cand_or = ParseIntakeQueueMarkdown(opts.queue_md_path, opts.minish_dir,
                                          opts.brain_media_dir, opts.code_root);
  if (cand_or.ok()) {
    idx.queue_candidates = std::move(*cand_or);
  }
  std::map<std::string, const ApothecaryCandidate*> cand_by_match;
  for (const auto& c : idx.queue_candidates) {
    for (const auto& m : c.match_ids) {
      cand_by_match[Lower(m)] = &c;
    }
  }
  std::set<std::string> used_candidate_ids;
  std::set<std::string> used_manifest_ids;

  auto attach_candidate = [&](std::initializer_list<std::string> keys)
      -> std::optional<ApothecaryCandidate> {
    for (const auto& key : keys) {
      if (key.empty())
        continue;
      auto it = cand_by_match.find(Lower(key));
      if (it != cand_by_match.end()) {
        used_candidate_ids.insert(it->second->id);
        return *(it->second);
      }
    }
    return std::nullopt;
  };

  auto attach_tracker_matches =
      [&](std::string_view blob, std::vector<ApothecaryTrackerItem>* out_items,
          std::vector<std::string>* out_beats) {
        const std::string low_blob = Lower(blob);
        for (const auto& tr : tracker_rows) {
          const std::string tname = Lower(tr.name);
          const std::string tid = Lower(tr.id);
          if ((!tname.empty() && absl::StrContains(low_blob, tname)) ||
              (!tid.empty() && absl::StrContains(low_blob, tid))) {
            ApothecaryTrackerItem ti;
            ti.id = tr.id;
            ti.name = tr.name;
            ti.beat_id = tr.beat;
            ti.location = tr.location;
            ti.receipt_hex = tr.receipt;
            ti.sram_label = tr.sram;
            out_items->push_back(std::move(ti));
            if (!tr.beat.empty())
              AppendUnique(out_beats, tr.beat);
          }
        }
      };

  auto populate_rom_placements_for_entry = [&](ApothecaryEntry* ent) {
    if (ent->numeric_sprite_id < 0 || !rom_scan.rom_loaded)
      return;
    auto it = rom_scan.placements_by_sprite.find(ent->numeric_sprite_id);
    if (it == rom_scan.placements_by_sprite.end())
      return;
    ent->live_rom_scanned = true;
    for (const auto& p : it->second) {
      ent->placements.push_back(p);
      AppendUnique(&ent->worlds, p.world);
      if (p.kind == ApothecaryPlacement::Kind::kOverworld) {
        AppendUnique(&ent->areas, absl::StrFormat("0x%02X", p.map_or_room_id));
      } else if (p.kind == ApothecaryPlacement::Kind::kUnderworld) {
        AppendUnique(&ent->rooms, absl::StrFormat("0x%03X", p.map_or_room_id));
      }
    }
    if (!ent->placements.empty() && ent->primary_target.empty()) {
      ent->primary_target = ent->placements.front().target;
    }
  };

  // Entry group 1: Custom/Hybrid Actors from Data/sprite_catalog.json + CSV
  std::set<int> catalog_numeric_ids;
  for (const auto& [sid_hex, sp] : sprite_catalog) {
    if (sp.numeric_id >= 0)
      catalog_numeric_ids.insert(sp.numeric_id);

    ApothecaryEntry ent;
    ent.id = "sprite-" + Lower(sid_hex);
    ent.sprite_id = sid_hex;
    ent.numeric_sprite_id = sp.numeric_id;
    ent.title = sp.yaze_label.empty() ? sp.primary_name : sp.yaze_label;
    ent.subtitle = sp.primary_name;
    ent.category =
        InferCategoryFromMetadata(sp.paths, sp.primary_name, ent.title);
    ent.variants = sp.variants;
    ent.paths = sp.paths;
    if (!sp.variants.empty())
      ent.notes = sp.variants.front().notes;

    const auto* matched_asset =
        FindMatchingManifestAsset(idx.custom_gfx_manifest, sp.group, sp.paths);
    if (matched_asset) {
      ent.manifest_id = matched_asset->id;
      used_manifest_ids.insert(matched_asset->id);
    }
    const bool has_4bpp =
        matched_asset != nullptr || SpriteAsmUses4Bpp(opts.code_root, sp.paths);
    ent.format = has_4bpp ? ApothecaryFormat::k4Bpp : ApothecaryFormat::k3Bpp;
    ent.format_label = has_4bpp ? "4BPP" : "3BPP / Vanilla";

    ClassifyVariantScopes(sp.variants, &ent.worlds);
    populate_rom_placements_for_entry(&ent);
    if (ent.worlds.empty())
      ent.worlds.push_back("world0");
    if (ent.primary_target.empty() && sp.numeric_id >= 0) {
      ent.primary_target = absl::StrFormat("sprite:0x%02X", sp.numeric_id);
    }

    ent.candidate = attach_candidate({
        ent.id,
        "sprite-" + NormalizeAlnumLower(
                        absl::StrContains(Lower(sp.primary_name), "sprite_")
                            ? Lower(sp.primary_name)
                            : sp.primary_name),
        sp.group.empty() ? std::string{} : "sprite-" + Lower(sp.group),
        matched_asset ? "asset-" + Lower(matched_asset->id) : std::string{},
    });

    std::string blob = sp.primary_name + " " + ent.title + " " + sp.group;
    for (const auto& p : sp.paths) {
      blob.push_back(' ');
      blob.append(p);
    }
    for (const auto& v : sp.variants) {
      blob.push_back(' ');
      blob.append(v.display_label);
      blob.push_back(' ');
      blob.append(v.room_scope);
    }
    InferBeatsFromText(blob, ent.rooms, ent.areas, &ent.beat_ids);
    attach_tracker_matches(blob, &ent.tracker_items, &ent.beat_ids);
    if (ent.candidate) {
      for (const auto& b : ent.candidate->beat_ids) {
        AppendUnique(&ent.beat_ids, b);
      }
    }
    idx.entries.push_back(std::move(ent));
  }

  // Entry group 2: Vanilla ROM Sprites discovered in live OW/UW scans
  if (opts.include_vanilla_rom_sprites && rom_scan.rom_loaded) {
    const auto& vanilla_names = zelda3::Zelda3Labels::GetSpriteNames();
    for (const auto& [sid, placements] : rom_scan.placements_by_sprite) {
      if (catalog_numeric_ids.contains(sid))
        continue;
      if (placements.empty())
        continue;

      ApothecaryEntry ent;
      const std::string hex = absl::StrFormat("$%02X", sid);
      std::string vname = hex;
      if (sid >= 0 && static_cast<size_t>(sid) < vanilla_names.size() &&
          !vanilla_names[static_cast<size_t>(sid)].empty()) {
        vname = vanilla_names[static_cast<size_t>(sid)];
      }
      ent.id = "sprite-" + Lower(hex);
      ent.sprite_id = hex;
      ent.numeric_sprite_id = sid;
      ent.title = absl::StrFormat("%s (Vanilla %s)", vname, hex);
      ent.subtitle = absl::StrFormat("Live ROM Sprite %s", hex);
      ent.category = InferCategoryFromMetadata({}, vname, vname);
      ent.format = ApothecaryFormat::k3Bpp;
      ent.format_label = "3BPP / Vanilla";
      ent.live_rom_scanned = true;
      populate_rom_placements_for_entry(&ent);
      if (ent.worlds.empty())
        ent.worlds.push_back("world0");
      ent.notes = absl::StrFormat("Placed across %zu live ROM context(s).",
                                  ent.placements.size());
      ent.candidate =
          attach_candidate({ent.id, "sprite-" + NormalizeAlnumLower(vname)});
      InferBeatsFromText(vname, ent.rooms, ent.areas, &ent.beat_ids);
      if (ent.candidate) {
        for (const auto& b : ent.candidate->beat_ids) {
          AppendUnique(&ent.beat_ids, b);
        }
      }
      idx.entries.push_back(std::move(ent));
    }
  }

  // Entry group 3: Standalone 4BPP Assets from yaze_editable_manifest.json
  for (const auto& asset : idx.custom_gfx_manifest.assets) {
    if (used_manifest_ids.contains(asset.id))
      continue;
    const std::string cpath = Lower(asset.compiled_4bpp);
    if (absl::StrContains(cpath, "/link/"))
      continue;

    ApothecaryEntry ent;
    ent.id = "asset-" + asset.id;
    ent.sprite_id = asset.bpp == 3 ? "3BPP" : "4BPP";
    ent.title = asset.label.empty() ? asset.id : asset.label;
    ent.subtitle = "Manifest Asset: " + asset.id;
    ent.category =
        InferCategoryFromMetadata({}, asset.id, ent.title, asset.compiled_4bpp);
    ent.format =
        asset.bpp == 3 ? ApothecaryFormat::k3Bpp : ApothecaryFormat::k4Bpp;
    ent.format_label = asset.bpp == 3 ? "3BPP" : "4BPP";
    ent.manifest_id = asset.id;
    if (!asset.compiled_4bpp.empty())
      ent.paths.push_back(asset.compiled_4bpp);
    if (!asset.yaze_4bpp_bin.empty())
      ent.paths.push_back(asset.yaze_4bpp_bin);
    ent.notes = asset.palette_label;

    const std::string aid_low = Lower(asset.id);
    if (absl::StrContains(aid_low, "abyss") ||
        absl::StrContains(aid_low, "gbc")) {
      ent.worlds.push_back("world1");
    } else if (absl::StrContains(aid_low, "sky") ||
               absl::StrContains(aid_low, "d8") ||
               absl::StrContains(aid_low, "manta")) {
      ent.worlds.push_back("sky");
    } else {
      ent.worlds.push_back("world0");
    }
    ent.primary_target = "asset:" + asset.id;
    ent.candidate = attach_candidate({ent.id});
    InferBeatsFromText(asset.id + " " + ent.title, {}, {}, &ent.beat_ids);
    attach_tracker_matches(asset.id + " " + ent.title, &ent.tracker_items,
                           &ent.beat_ids);
    if (ent.candidate) {
      for (const auto& b : ent.candidate->beat_ids) {
        AppendUnique(&ent.beat_ids, b);
      }
    }
    idx.entries.push_back(std::move(ent));
  }

  // Entry group 4: Progression Items from tracker + ROM Chest Reconciliation
  for (const auto& tr : tracker_rows) {
    ApothecaryEntry ent;
    ent.id = "item-" + tr.id;
    ent.sprite_id = tr.receipt.empty() ? "ITEM" : tr.receipt;
    ent.title = tr.name;
    ent.subtitle =
        absl::StrFormat("SRAM %s · Receipt %s", tr.sram.empty() ? "-" : tr.sram,
                        tr.receipt.empty() ? "-" : tr.receipt);
    ent.category = ApothecaryCategory::kItem;
    const bool is_4bpp = absl::StrContains(Lower(tr.id), "deku") ||
                         absl::StrContains(Lower(tr.id), "korl");
    ent.format = is_4bpp ? ApothecaryFormat::k4Bpp : ApothecaryFormat::k3Bpp;
    ent.format_label = is_4bpp ? "4BPP Item" : "Progression Item";
    ent.notes = tr.note;
    if (!tr.beat.empty())
      ent.beat_ids.push_back(tr.beat);

    const std::string loc_low = Lower(tr.location);
    if (absl::StrContains(loc_low, "abyss")) {
      ent.worlds.push_back("world1");
    } else if (absl::StrContains(loc_low, "sky") ||
               absl::StrContains(loc_low, "d8")) {
      ent.worlds.push_back("sky");
    } else {
      ent.worlds.push_back("world0");
    }
    if (absl::StrContains(loc_low, "room") ||
        absl::StrContains(loc_low, "d1") || absl::StrContains(loc_low, "d2") ||
        absl::StrContains(loc_low, "d4") || absl::StrContains(loc_low, "d6")) {
      AppendUnique(&ent.worlds, "uw");
    }

    ApothecaryTrackerItem ti;
    ti.id = tr.id;
    ti.name = tr.name;
    ti.beat_id = tr.beat;
    ti.location = tr.location;
    ti.receipt_hex = tr.receipt;
    ti.sram_label = tr.sram;
    if (auto receipt_val = ParseHexInt(tr.receipt);
        receipt_val.has_value() && rom_scan.rom_loaded) {
      for (const auto& chest : rom_scan.all_chests) {
        if (chest.item_id == static_cast<uint8_t>(*receipt_val)) {
          ti.room_id = chest.room_id;
          ti.rom_chest_item_id = chest.item_id;
          ti.reconciled_with_rom = true;
          ApothecaryPlacement cp;
          cp.kind = ApothecaryPlacement::Kind::kChest;
          cp.map_or_room_id = chest.room_id;
          cp.chest_item_id = chest.item_id;
          cp.big_chest = chest.big_chest;
          cp.world = "uw";
          cp.target = absl::StrFormat("room:0x%03X", chest.room_id);
          cp.label =
              absl::StrFormat("Chest Room $%03X (Item 0x%02X%s)", chest.room_id,
                              chest.item_id, chest.big_chest ? ", Big" : "");
          ent.placements.push_back(std::move(cp));
          AppendUnique(&ent.rooms, absl::StrFormat("0x%03X", chest.room_id));
          AppendUnique(&ent.worlds, "uw");
          ent.live_rom_scanned = true;
        }
      }
    }
    if (!ent.placements.empty()) {
      ent.primary_target = ent.placements.front().target;
    }
    ent.tracker_items.push_back(std::move(ti));
    ent.candidate = attach_candidate({ent.id});
    idx.entries.push_back(std::move(ent));
  }

  // Entry group 5: Standalone unlanded QUEUE.md candidates
  for (const auto& c : idx.queue_candidates) {
    if (used_candidate_ids.contains(c.id))
      continue;
    ApothecaryEntry ent;
    ent.id = c.id;
    ent.sprite_id = "QUEUE";
    ent.title = c.title;
    ent.subtitle = absl::StrFormat("QUEUE.md (%s)", c.queue_status);
    ent.category = ParseApothecaryCategory(c.category);
    ent.format = ApothecaryFormat::kCandidate;
    ent.format_label = absl::StrFormat("Candidate (%s)", c.queue_status);
    ent.worlds =
        c.worlds.empty() ? std::vector<std::string>{"world0"} : c.worlds;
    ent.beat_ids = c.beat_ids;
    ent.notes = c.note;
    ent.candidate = c;
    idx.entries.push_back(std::move(ent));
  }

  // Merge existing feedback store
  if (!opts.board_dir.empty()) {
    auto fb_or =
        LoadApothecaryFeedback(opts.board_dir / "apothecary_feedback.json");
    if (fb_or.ok()) {
      idx.feedback_by_id = std::move(*fb_or);
    } else {
      idx.warnings.push_back(std::string(fb_or.status().message()));
    }
  }
  for (auto& ent : idx.entries) {
    if (auto it = idx.feedback_by_id.find(ent.id);
        it != idx.feedback_by_id.end()) {
      ent.feedback = it->second;
      if (!it->second.beat_id.empty()) {
        AppendUnique(&ent.beat_ids, it->second.beat_id);
      }
    }
  }

  idx.RecomputeCounts();
  return idx;
}

void ApothecaryIndex::RecomputeCounts() {
  counts = ApothecaryCounts{};
  counts.total = static_cast<int>(entries.size());
  for (const auto& e : entries) {
    switch (e.category) {
      case ApothecaryCategory::kBoss:
        ++counts.boss;
        break;
      case ApothecaryCategory::kEnemy:
        ++counts.enemy;
        break;
      case ApothecaryCategory::kNpc:
        ++counts.npc;
        break;
      case ApothecaryCategory::kObject:
        ++counts.object;
        break;
      case ApothecaryCategory::kItem:
        ++counts.item;
        break;
      case ApothecaryCategory::kAll:
        break;
    }
    if (e.format == ApothecaryFormat::k4Bpp) {
      ++counts.four_bpp;
    } else if (e.format == ApothecaryFormat::k3Bpp) {
      ++counts.three_bpp;
    } else {
      ++counts.candidate_only;
    }
    if (e.candidate.has_value())
      ++counts.has_candidate;
    if (e.feedback.has_value() &&
        (!e.feedback->verdict.empty() || !e.feedback->note.empty())) {
      ++counts.has_feedback;
    }
    for (const auto& p : e.placements) {
      if (p.kind == ApothecaryPlacement::Kind::kOverworld) {
        ++counts.live_ow_placements;
      } else if (p.kind == ApothecaryPlacement::Kind::kUnderworld) {
        ++counts.live_uw_placements;
      } else if (p.kind == ApothecaryPlacement::Kind::kChest) {
        ++counts.live_chests;
      }
    }
  }
}

const ApothecaryEntry* ApothecaryIndex::FindEntry(std::string_view id) const {
  for (const auto& e : entries) {
    if (e.id == id)
      return &e;
  }
  return nullptr;
}

ApothecaryEntry* ApothecaryIndex::FindMutableEntry(std::string_view id) {
  for (auto& e : entries) {
    if (e.id == id)
      return &e;
  }
  return nullptr;
}

}  // namespace yaze::core
