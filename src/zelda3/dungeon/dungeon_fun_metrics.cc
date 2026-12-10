#include "zelda3/dungeon/dungeon_fun_metrics.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <limits>
#include <set>
#include <sstream>
#include <tuple>
#include <utility>

#include "absl/status/status.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_split.h"
#include "nlohmann/json.hpp"
#include "rom/rom.h"
#include "util/hex.h"
#include "zelda3/dungeon/room.h"
#include "zelda3/sprite/sprite.h"
#include "zelda3/sprite/sprite_directory.h"

namespace yaze {
namespace zelda3 {

namespace {

constexpr double kRatioEpsilon = 1e-6;

constexpr std::array<BumpDamageGroup, 10> kVanillaBumpDamageGroups = {{
    {0x02, 0x01, 0x01},  // 0: 0.25 / 0.125 / 0.125 hearts
    {0x04, 0x04, 0x04},  // 1: 0.50 / 0.50 / 0.50
    {0x00, 0x00, 0x00},  // 2: 0.00 (custom/projectile-only)
    {0x08, 0x04, 0x02},  // 3: 1.00 / 0.50 / 0.25
    {0x08, 0x08, 0x08},  // 4: 1.00 / 1.00 / 1.00
    {0x10, 0x08, 0x04},  // 5: 2.00 / 1.00 / 0.50
    {0x20, 0x10, 0x08},  // 6: 4.00 / 2.00 / 1.00
    {0x20, 0x18, 0x10},  // 7: 4.00 / 3.00 / 2.00
    {0x18, 0x10, 0x08},  // 8: 3.00 / 2.00 / 1.00
    {0x40, 0x30, 0x18},  // 9: 8.00 / 6.00 / 3.00
}};

// Vanilla ALTTP US 1.0 sprite health ($0DB173) and bump ($0DB266) tables.
constexpr std::array<uint8_t, 256> kVanillaSpriteHealthTable = {{
    0x0C, 0x06, 0xFF, 0x03, 0x03, 0x03, 0x03, 0x03, 0x02, 0x0C, 0x04, 0xFF,
    0x00, 0x03, 0x0C, 0x02, 0x00, 0x14, 0x04, 0x04, 0x00, 0xFF, 0x00, 0x02,
    0x03, 0x08, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x08, 0x03, 0x08, 0x02,
    0x02, 0x00, 0x03, 0xFF, 0x00, 0x03, 0x03, 0x03, 0x03, 0x03, 0x03, 0x03,
    0x03, 0x00, 0x03, 0x00, 0x03, 0x03, 0x03, 0x00, 0x03, 0x00, 0x00, 0x00,
    0x00, 0x03, 0x02, 0xFF, 0x02, 0x06, 0x04, 0x08, 0x06, 0x08, 0x06, 0x04,
    0x08, 0x08, 0x08, 0x04, 0x04, 0x02, 0x02, 0x02, 0xFF, 0x08, 0xFF, 0x30,
    0x10, 0x08, 0x08, 0xFF, 0x02, 0x00, 0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
    0xFF, 0xFF, 0xFF, 0xFF, 0x04, 0x04, 0xFF, 0xFF, 0xFF, 0xFF, 0x10, 0x03,
    0x00, 0x02, 0x04, 0x01, 0xFF, 0x04, 0xFF, 0x00, 0x00, 0x00, 0x00, 0xFF,
    0x00, 0x00, 0x60, 0xFF, 0x18, 0xFF, 0xFF, 0xFF, 0x03, 0x04, 0xFF, 0x10,
    0x08, 0x08, 0x00, 0xFF, 0x20, 0x20, 0x20, 0x20, 0x20, 0x08, 0x08, 0x04,
    0x08, 0x40, 0x30, 0xFF, 0x02, 0xFF, 0xFF, 0xFF, 0xFF, 0x10, 0x04, 0x02,
    0x04, 0x04, 0x08, 0x08, 0x08, 0x10, 0x40, 0x40, 0x08, 0x04, 0x08, 0x04,
    0x04, 0x08, 0x0C, 0x10, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x80, 0x30, 0xFF,
    0xFF, 0xFF, 0xFF, 0x08, 0x00, 0x00, 0x00, 0x20, 0x00, 0x08, 0x05, 0x28,
    0x28, 0x28, 0x5A, 0x10, 0x18, 0x40, 0x00, 0x04, 0x00, 0x00, 0xFF, 0xFF,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00,
}};

constexpr std::array<uint8_t, 256> kVanillaSpriteBumpTable = {{
    0x83, 0x83, 0x81, 0x02, 0x02, 0x02, 0x02, 0x02, 0x01, 0x13, 0x01, 0x01,
    0x01, 0x01, 0x08, 0x01, 0x01, 0x08, 0x05, 0x03, 0x40, 0x04, 0x00, 0x02,
    0x03, 0x85, 0x00, 0x01, 0x00, 0x40, 0x00, 0x00, 0x06, 0x00, 0x05, 0x03,
    0x01, 0x00, 0x00, 0x03, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x40, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x02, 0x02, 0x00, 0x01, 0x01, 0x03, 0x01, 0x03, 0x01, 0x01,
    0x03, 0x03, 0x03, 0x01, 0x03, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x11,
    0x14, 0x01, 0x01, 0x02, 0x05, 0x00, 0x00, 0x04, 0x04, 0x08, 0x08, 0x08,
    0x08, 0x04, 0x00, 0x04, 0x03, 0x02, 0x02, 0x02, 0x02, 0x02, 0x03, 0x01,
    0x00, 0x00, 0x01, 0x80, 0x05, 0x01, 0x00, 0x00, 0x00, 0x40, 0x00, 0x04,
    0x00, 0x00, 0x14, 0x04, 0x06, 0x04, 0x04, 0x04, 0x04, 0x03, 0x04, 0x04,
    0x04, 0x01, 0x04, 0x04, 0x15, 0x05, 0x04, 0x05, 0x15, 0x15, 0x03, 0x05,
    0x00, 0x05, 0x15, 0x05, 0x05, 0x06, 0x06, 0x06, 0x06, 0x05, 0x03, 0x06,
    0x05, 0x05, 0x03, 0x03, 0x03, 0x06, 0x17, 0x15, 0x15, 0x05, 0x05, 0x01,
    0x85, 0x83, 0x05, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x17, 0x17, 0x05,
    0x05, 0x05, 0x04, 0x03, 0x02, 0x10, 0x00, 0x06, 0x00, 0x05, 0x07, 0x17,
    0x17, 0x17, 0x15, 0x07, 0x06, 0x10, 0x00, 0x03, 0x03, 0x00, 0x19, 0x19,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x10, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00,
}};

// Vanilla ALTTP static/trap/corridor-blocking hazard sprite IDs.
constexpr std::array<int, 11> kVanillaHazardSpriteIds = {
    0x65, 0x66, 0x67,  // Wall cannons / fireball shooters
    0x8A,              // SpikeBlock (moving spike trap)
    0x94, 0x95, 0x96,  // EyeLaser / Firebar / Pirogusu
    0xA1,              // Freezor / IceMan
    0xC7, 0xCA,        // FuzzyStack / ChainChomp
    0xEF,              // Poltergeist (0-HP awake trap)
};

// Standard ALTTP doorway / stair-throat border anchors in 16x16 sprite grid.
constexpr std::array<std::pair<int, int>, 12> kDefaultDoorAnchors = {{
    {7, 3},
    {15, 3},
    {24, 3},  // North doors
    {7, 28},
    {15, 28},
    {24, 28},  // South doors
    {3, 7},
    {3, 15},
    {3, 24},  // West doors
    {28, 7},
    {28, 15},
    {28, 24},  // East doors
}};

// Embedded static reference table of the 12 main vanilla ALTTP dungeons
// (derived from vanilla US 1.0 baseline analysis).
constexpr std::array<VanillaDungeonReference, 12> kVanillaDungeonReferences = {{
    {"EP", "Eastern Palace", "LW", "early", 13, "Bow", 3, MailTier::kGreen,
     0.333, 1.0, 0.231, 0.6923, 5, 5, 5, 3},
    {"DP", "Desert Palace", "LW", "early", 10, "Power Glove", 4,
     MailTier::kGreen, 0.250, 1.0, 0.000, 0.6000, 6, 0, 0, 0},
    {"TH", "Tower of Hera", "LW", "early", 7, "Moon Pearl", 5, MailTier::kGreen,
     0.200, 1.0, 0.143, 0.4286, 5, 0, 0, 0},
    {"AT", "Agahnim's Tower", "LW", "mid", 7, "None (Master Sword gate)", 6,
     MailTier::kGreen, 0.167, 1.0, 0.143, 0.5714, 5, 0, 0, 0},
    {"PD", "Palace of Darkness", "DW", "mid", 14, "Magic Hammer", 7,
     MailTier::kGreen, 0.286, 2.0, 0.071, 0.4286, 9, 3, 1, 2},
    {"SP", "Swamp Palace", "DW", "mid", 13, "Hookshot", 8, MailTier::kGreen,
     0.250, 2.0, 0.000, 0.4615, 13, 0, 0, 0},
    {"SW", "Skull Woods", "DW", "mid", 9, "Fire Rod", 9, MailTier::kGreen,
     0.222, 2.0, 0.000, 0.5556, 8, 2, 0, 2},
    {"TT", "Thieves' Town", "DW", "mid", 12, "Titan's Mitt", 10,
     MailTier::kGreen, 0.200, 2.0, 0.000, 0.5000, 6, 2, 0, 2},
    {"IP", "Ice Palace", "DW", "late", 22, "Blue Mail", 11, MailTier::kGreen,
     0.364, 4.0, 0.136, 0.6364, 8, 6, 6, 2},
    {"MM", "Misery Mire", "DW", "late", 18, "Cane of Somaria", 12,
     MailTier::kBlue, 0.250, 3.0, 0.222, 0.6667, 5, 1, 0, 1},
    {"TR", "Turtle Rock", "DW", "late", 17, "Mirror Shield", 13,
     MailTier::kBlue, 0.231, 3.0, 0.471, 0.8235, 3, 3, 0, 3},
    {"GT", "Ganon's Tower", "DW", "endgame", 26, "Red Mail", 14,
     MailTier::kBlue, 0.143, 2.0, 0.185, 0.4074, 11, 5, 0, 5},
}};

bool ParseHexOrIntValue(const nlohmann::json& value, int* out) {
  if (value.is_number_integer()) {
    *out = value.get<int>();
    return true;
  }
  if (!value.is_string()) {
    return false;
  }
  const std::string raw = value.get<std::string>();
  std::string text(absl::StripAsciiWhitespace(raw));
  if (text.empty()) {
    return false;
  }
  int base = 10;
  if (text[0] == '$') {
    text = text.substr(1);
    base = 16;
  } else if (text.size() >= 2 && text[0] == '0' &&
             (text[1] == 'x' || text[1] == 'X')) {
    text = text.substr(2);
    base = 16;
  }
  if (text.empty()) {
    return false;
  }
  char* end = nullptr;
  const long parsed = std::strtol(text.c_str(), &end, base);
  if (end == nullptr || *end != '\0') {
    return false;
  }
  *out = static_cast<int>(parsed);
  return true;
}

bool ParseHexKey(std::string_view key, int* out) {
  std::string text(absl::StripAsciiWhitespace(key));
  if (text.empty()) {
    return false;
  }
  if (text[0] == '$') {
    text = text.substr(1);
  } else if (text.size() >= 2 && text[0] == '0' &&
             (text[1] == 'x' || text[1] == 'X')) {
    text = text.substr(2);
  }
  if (text.empty()) {
    return false;
  }
  char* end = nullptr;
  const long parsed = std::strtol(text.c_str(), &end, 16);
  if (end == nullptr || *end != '\0') {
    return false;
  }
  *out = static_cast<int>(parsed);
  return true;
}

// Extracts the preferred display name from a registry JSON object. Supports
// generic keys ("display_name", "custom_name", "name") as well as any
// hack-prefixed "*_name" key other than "vanilla_name".
std::optional<std::string> ExtractRegistryDisplayName(
    const nlohmann::json& obj) {
  if (!obj.is_object()) {
    return std::nullopt;
  }
  for (const char* key : {"display_name", "custom_name", "name"}) {
    if (obj.contains(key) && obj[key].is_string()) {
      const std::string val = obj[key].get<std::string>();
      if (!val.empty()) {
        return val;
      }
    }
  }
  for (auto it = obj.begin(); it != obj.end(); ++it) {
    const std::string& key = it.key();
    if (key != "vanilla_name" && absl::EndsWith(key, "_name") &&
        it.value().is_string()) {
      const std::string val = it.value().get<std::string>();
      if (!val.empty()) {
        return val;
      }
    }
  }
  return std::nullopt;
}

bool IsVanillaHazardSprite(int sprite_id) {
  return std::find(kVanillaHazardSpriteIds.begin(),
                   kVanillaHazardSpriteIds.end(),
                   sprite_id) != kVanillaHazardSpriteIds.end();
}

bool IsKillGatedTag(TagKey tag) {
  switch (tag) {
    case TagKey::NW_Kill_Enemy_to_Open:
    case TagKey::NE_Kill_Enemy_to_Open:
    case TagKey::SW_Kill_Enemy_to_Open:
    case TagKey::SE_Kill_Enemy_to_Open:
    case TagKey::W_Kill_Enemy_to_Open:
    case TagKey::E_Kill_Enemy_to_Open:
    case TagKey::N_Kill_Enemy_to_Open:
    case TagKey::S_Kill_Enemy_to_Open:
    case TagKey::Clear_Quadrant_to_Open:
    case TagKey::Clear_Room_to_Open:
    case TagKey::Clear_Level_to_Open:
    case TagKey::Kill_Enemy_to_clear_level:
    case TagKey::SE_Kill_Enemy_to_Move_Block:
    case TagKey::NW_Kill_Enemy_for_Chest:
    case TagKey::NE_Kill_Enemy_for_Chest:
    case TagKey::SW_Kill_Enemy_for_Chest:
    case TagKey::SE_Kill_Enemy_for_Chest:
    case TagKey::W_Kill_Enemy_for_Chest:
    case TagKey::E_Kill_Enemy_for_Chest:
    case TagKey::N_Kill_Enemy_for_Chest:
    case TagKey::S_Kill_Enemy_for_Chest:
    case TagKey::Clear_Quadrant_for_Chest:
    case TagKey::Clear_Room_for_Chest:
    case TagKey::Kill_to_open_Ganon_Door:
    case TagKey::Kill_boss_Again:
      return true;
    default:
      return false;
  }
}

std::string TagKeyDisplayName(TagKey tag) {
  switch (tag) {
    case TagKey::NW_Kill_Enemy_to_Open:
      return "NW Kill Enemy to Open";
    case TagKey::NE_Kill_Enemy_to_Open:
      return "NE Kill Enemy to Open";
    case TagKey::SW_Kill_Enemy_to_Open:
      return "SW Kill Enemy to Open";
    case TagKey::SE_Kill_Enemy_to_Open:
      return "SE Kill Enemy to Open";
    case TagKey::W_Kill_Enemy_to_Open:
      return "W Kill Enemy to Open";
    case TagKey::E_Kill_Enemy_to_Open:
      return "E Kill Enemy to Open";
    case TagKey::N_Kill_Enemy_to_Open:
      return "N Kill Enemy to Open";
    case TagKey::S_Kill_Enemy_to_Open:
      return "S Kill Enemy to Open";
    case TagKey::Clear_Quadrant_to_Open:
      return "Clear Quadrant to Open";
    case TagKey::Clear_Room_to_Open:
      return "Clear Room to Open";
    case TagKey::Clear_Level_to_Open:
      return "Clear Level to Open";
    case TagKey::Crash1:
      return "Crash1";
    case TagKey::Crash2:
      return "Crash2";
    case TagKey::Kill_Enemy_to_clear_level:
      return "Kill Enemy to Clear Level";
    case TagKey::SE_Kill_Enemy_to_Move_Block:
      return "SE Kill Enemy to Move Block";
    case TagKey::NW_Kill_Enemy_for_Chest:
      return "NW Kill Enemy for Chest";
    case TagKey::NE_Kill_Enemy_for_Chest:
      return "NE Kill Enemy for Chest";
    case TagKey::SW_Kill_Enemy_for_Chest:
      return "SW Kill Enemy for Chest";
    case TagKey::SE_Kill_Enemy_for_Chest:
      return "SE Kill Enemy for Chest";
    case TagKey::W_Kill_Enemy_for_Chest:
      return "W Kill Enemy for Chest";
    case TagKey::E_Kill_Enemy_for_Chest:
      return "E Kill Enemy for Chest";
    case TagKey::N_Kill_Enemy_for_Chest:
      return "N Kill Enemy for Chest";
    case TagKey::S_Kill_Enemy_for_Chest:
      return "S Kill Enemy for Chest";
    case TagKey::Clear_Quadrant_for_Chest:
      return "Clear Quadrant for Chest";
    case TagKey::Clear_Room_for_Chest:
      return "Clear Room for Chest";
    case TagKey::Kill_to_open_Ganon_Door:
      return "Kill to Open Ganon Door";
    case TagKey::Kill_boss_Again:
      return "Kill Boss Again";
    default:
      return absl::StrFormat("Tag 0x%02X", static_cast<uint8_t>(tag));
  }
}

std::vector<std::pair<int, int>> CollectRoomDoorAnchors(const Room& room) {
  std::vector<std::pair<int, int>> anchors;
  for (const auto& door : room.GetDoors()) {
    const auto [tx, ty] = door.GetTileCoords();
    anchors.emplace_back(std::clamp(tx / 2, 0, 31), std::clamp(ty / 2, 0, 31));
  }
  // Include spiral stair objects (0x138 / 0x139) as entry/exit anchors.
  for (const auto& obj : room.GetTileObjects()) {
    if (obj.id_ == 0x138 || obj.id_ == 0x139) {
      anchors.emplace_back(std::clamp(static_cast<int>(obj.x_) / 2, 0, 31),
                           std::clamp(static_cast<int>(obj.y_) / 2, 0, 31));
    }
  }
  if (anchors.empty()) {
    anchors.assign(kDefaultDoorAnchors.begin(), kDefaultDoorAnchors.end());
  }
  return anchors;
}

std::pair<std::pair<int, int>, int> FindNearestAnchor(
    int x, int y, const std::vector<std::pair<int, int>>& anchors) {
  std::pair<int, int> best = anchors.front();
  int best_dist = std::numeric_limits<int>::max();
  for (const auto& anchor : anchors) {
    const int dist = std::abs(x - anchor.first) + std::abs(y - anchor.second);
    if (dist < best_dist) {
      best_dist = dist;
      best = anchor;
    }
  }
  return {best, best_dist};
}

bool IsNonCombatCategory(std::string_view category) {
  const std::string lower = absl::AsciiStrToLower(category);
  return lower == "npc" || lower == "object" || lower == "decor" ||
         lower == "utility" || lower == "item" || lower == "switch" ||
         lower == "prop";
}

bool IsCombatCategory(std::string_view category) {
  const std::string lower = absl::AsciiStrToLower(category);
  return lower == "enemy" || lower == "boss" || lower == "miniboss";
}

}  // namespace

const char* MailTierName(MailTier mail) {
  switch (mail) {
    case MailTier::kBlue:
      return "blue";
    case MailTier::kRed:
      return "red";
    case MailTier::kGreen:
    default:
      return "green";
  }
}

std::optional<MailTier> ParseMailTier(std::string_view text) {
  const std::string lower =
      absl::AsciiStrToLower(absl::StripAsciiWhitespace(text));
  if (lower == "green" || lower == "g") {
    return MailTier::kGreen;
  }
  if (lower == "blue" || lower == "b") {
    return MailTier::kBlue;
  }
  if (lower == "red" || lower == "r") {
    return MailTier::kRed;
  }
  return std::nullopt;
}

const char* FunMetricSeverityName(FunMetricSeverity severity) {
  switch (severity) {
    case FunMetricSeverity::kFail:
      return "FAIL";
    case FunMetricSeverity::kWarn:
      return "WARN";
    case FunMetricSeverity::kOk:
    default:
      return "OK";
  }
}

FunMetricSeverity ClassifyDamageRatio(double ratio) {
  if (ratio <= kDamageRatioOkMax + kRatioEpsilon) {
    return FunMetricSeverity::kOk;
  }
  if (ratio <= kDamageRatioWarnMax + kRatioEpsilon) {
    return FunMetricSeverity::kWarn;
  }
  return FunMetricSeverity::kFail;
}

FunMetricSeverity ClassifySpriteSlotCount(int sprite_count) {
  if (sprite_count >= kSpriteSlotErrorThreshold) {
    return FunMetricSeverity::kFail;
  }
  if (sprite_count >= kSpriteSlotWarnThreshold) {
    return FunMetricSeverity::kWarn;
  }
  return FunMetricSeverity::kOk;
}

SpritePropertyTable SpritePropertyTable::FromVanillaDefaults() {
  SpritePropertyTable table;
  table.damage_groups = kVanillaBumpDamageGroups;
  table.sprite_hp = kVanillaSpriteHealthTable;
  table.sprite_bump = kVanillaSpriteBumpTable;
  table.loaded_from_rom = false;
  return table;
}

SpritePropertyTable SpritePropertyTable::FromRom(const Rom* rom) {
  SpritePropertyTable table = FromVanillaDefaults();
  if (rom == nullptr || !rom->is_loaded()) {
    return table;
  }
  const auto& bytes = rom->vector();
  if (bytes.size() >= kBumpDamageGroupsPc + 30) {
    for (size_t i = 0; i < table.damage_groups.size(); ++i) {
      const size_t base = kBumpDamageGroupsPc + i * 3;
      table.damage_groups[i] = {bytes[base], bytes[base + 1], bytes[base + 2]};
    }
  }
  if (bytes.size() >= kSpriteHealthTablePc + 256 &&
      bytes.size() >= kSpriteBumpTablePc + 256) {
    for (size_t i = 0; i < 256; ++i) {
      table.sprite_hp[i] = bytes[kSpriteHealthTablePc + i];
      table.sprite_bump[i] = bytes[kSpriteBumpTablePc + i];
    }
    table.loaded_from_rom = true;
  }
  return table;
}

int SpritePropertyTable::DamageClassToHp(int damage_class,
                                         MailTier mail) const {
  if (damage_class < 0 ||
      damage_class >= static_cast<int>(damage_groups.size())) {
    return 0;
  }
  return damage_groups[static_cast<size_t>(damage_class)].ForMail(mail);
}

double SpritePropertyTable::DamageClassToHearts(int damage_class,
                                                MailTier mail) const {
  return static_cast<double>(DamageClassToHp(damage_class, mail)) / 8.0;
}

uint8_t SpritePropertyTable::HealthFor(int sprite_id) const {
  if (sprite_id < 0 || sprite_id >= 256) {
    return 0;
  }
  return sprite_hp[static_cast<size_t>(sprite_id)];
}

int SpritePropertyTable::DamageClassFor(int sprite_id) const {
  if (sprite_id < 0 || sprite_id >= 256) {
    return 0;
  }
  return static_cast<int>(sprite_bump[static_cast<size_t>(sprite_id)] & 0x0Fu);
}

absl::StatusOr<SpriteMetricsRegistry> SpriteMetricsRegistry::LoadFromFile(
    const std::filesystem::path& path) {
  std::ifstream in(path);
  if (!in.is_open()) {
    return absl::NotFoundError(
        absl::StrFormat("Failed to open sprite registry: %s", path.string()));
  }
  std::ostringstream buffer;
  buffer << in.rdbuf();
  return LoadFromJsonString(buffer.str(), path.string());
}

absl::StatusOr<SpriteMetricsRegistry> SpriteMetricsRegistry::LoadFromJsonString(
    std::string_view json_text, std::string source_label) {
  nlohmann::json root;
  try {
    root = nlohmann::json::parse(json_text.begin(), json_text.end());
  } catch (const nlohmann::json::exception& e) {
    return absl::InvalidArgumentError(
        absl::StrFormat("Invalid sprite registry JSON: %s", e.what()));
  }
  if (!root.is_object()) {
    return absl::InvalidArgumentError(
        "Sprite registry JSON root must be an object.");
  }

  SpriteMetricsRegistry registry;
  registry.source_path_ = std::move(source_label);

  if (root.contains("hazard_exempt_ids") &&
      root["hazard_exempt_ids"].is_array()) {
    for (const auto& item : root["hazard_exempt_ids"]) {
      int sid = 0;
      if (ParseHexOrIntValue(item, &sid) && sid >= 0 && sid <= 0xFF) {
        registry.hazard_exempt_ids_.insert(sid);
      }
    }
  }

  if (root.contains("sprites") && root["sprites"].is_object()) {
    for (auto it = root["sprites"].begin(); it != root["sprites"].end(); ++it) {
      int sid = 0;
      if (!ParseHexKey(it.key(), &sid) || sid < 0 || sid > 0xFF) {
        continue;
      }
      const auto& obj = it.value();
      if (!obj.is_object()) {
        continue;
      }

      SpriteMetricsEntry entry;
      entry.sprite_id = sid;
      if (auto name = ExtractRegistryDisplayName(obj); name.has_value()) {
        entry.display_name = std::move(*name);
      }
      if (obj.contains("vanilla_name") && obj["vanilla_name"].is_string()) {
        entry.vanilla_name = obj["vanilla_name"].get<std::string>();
      }
      if (obj.contains("category") && obj["category"].is_string()) {
        entry.category = obj["category"].get<std::string>();
      }
      if (obj.contains("hijacked_vanilla") &&
          obj["hijacked_vanilla"].is_boolean()) {
        entry.hijacked_vanilla = obj["hijacked_vanilla"].get<bool>();
      }
      if (obj.contains("harmless") && obj["harmless"].is_boolean()) {
        entry.harmless = obj["harmless"].get<bool>();
      }
      if (obj.contains("hazard_exempt") && obj["hazard_exempt"].is_boolean()) {
        entry.hazard_exempt = obj["hazard_exempt"].get<bool>();
      }
      if (obj.contains("damage_class") &&
          obj["damage_class"].is_number_integer()) {
        entry.damage_class = obj["damage_class"].get<int>();
      }
      if (obj.contains("damage_hearts_green") &&
          obj["damage_hearts_green"].is_number()) {
        entry.damage_hearts_green = obj["damage_hearts_green"].get<double>();
      }
      if (obj.contains("damage_hearts_blue") &&
          obj["damage_hearts_blue"].is_number()) {
        entry.damage_hearts_blue = obj["damage_hearts_blue"].get<double>();
      }
      if (obj.contains("damage_hearts_red") &&
          obj["damage_hearts_red"].is_number()) {
        entry.damage_hearts_red = obj["damage_hearts_red"].get<double>();
      }
      if (obj.contains("hp") && obj["hp"].is_number_integer()) {
        entry.hp = obj["hp"].get<int>();
      }
      if (obj.contains("notes") && obj["notes"].is_string()) {
        entry.notes = obj["notes"].get<std::string>();
      }

      if (obj.contains("subtypes") && obj["subtypes"].is_object()) {
        for (auto sit = obj["subtypes"].begin(); sit != obj["subtypes"].end();
             ++sit) {
          int sub_id = 0;
          if (!ParseHexKey(sit.key(), &sub_id) || !sit.value().is_object()) {
            continue;
          }
          const auto& sobj = sit.value();
          SpriteMetricsSubtypeOverride sub;
          sub.display_name = ExtractRegistryDisplayName(sobj);
          if (sobj.contains("category") && sobj["category"].is_string()) {
            sub.category = sobj["category"].get<std::string>();
          }
          if (sobj.contains("harmless") && sobj["harmless"].is_boolean()) {
            sub.harmless = sobj["harmless"].get<bool>();
          }
          if (sobj.contains("hazard_exempt") &&
              sobj["hazard_exempt"].is_boolean()) {
            sub.hazard_exempt = sobj["hazard_exempt"].get<bool>();
          }
          if (sobj.contains("damage_class") &&
              sobj["damage_class"].is_number_integer()) {
            sub.damage_class = sobj["damage_class"].get<int>();
          }
          if (sobj.contains("damage_hearts_green") &&
              sobj["damage_hearts_green"].is_number()) {
            sub.damage_hearts_green = sobj["damage_hearts_green"].get<double>();
          }
          if (sobj.contains("damage_hearts_blue") &&
              sobj["damage_hearts_blue"].is_number()) {
            sub.damage_hearts_blue = sobj["damage_hearts_blue"].get<double>();
          }
          if (sobj.contains("damage_hearts_red") &&
              sobj["damage_hearts_red"].is_number()) {
            sub.damage_hearts_red = sobj["damage_hearts_red"].get<double>();
          }
          if (sobj.contains("hp") && sobj["hp"].is_number_integer()) {
            sub.hp = sobj["hp"].get<int>();
          }
          if (sobj.contains("room_ids") && sobj["room_ids"].is_array()) {
            for (const auto& rid_val : sobj["room_ids"]) {
              int rid = 0;
              if (ParseHexOrIntValue(rid_val, &rid)) {
                sub.room_ids.push_back(rid);
              }
            }
          }
          entry.subtypes.emplace(sub_id, std::move(sub));
        }
      }

      if (entry.hazard_exempt) {
        registry.hazard_exempt_ids_.insert(sid);
      }
      registry.entries_.emplace(sid, std::move(entry));
    }
  }

  return registry;
}

std::optional<std::filesystem::path>
SpriteMetricsRegistry::FindDefaultRegistryPath(
    const std::filesystem::path& hint_path) {
  if (hint_path.empty()) {
    return std::nullopt;
  }
  std::error_code ec;
  std::filesystem::path dir = std::filesystem::is_directory(hint_path, ec)
                                  ? hint_path
                                  : hint_path.parent_path();
  for (int depth = 0; depth < 6 && !dir.empty(); ++depth) {
    const std::filesystem::path qa_dir = dir / "Data" / "qa";
    if (std::filesystem::is_directory(qa_dir, ec)) {
      const std::filesystem::path direct = qa_dir / "sprite_registry.json";
      if (std::filesystem::is_regular_file(direct, ec)) {
        return direct;
      }
      std::vector<std::filesystem::path> candidates;
      for (const auto& entry :
           std::filesystem::directory_iterator(qa_dir, ec)) {
        if (!entry.is_regular_file(ec)) {
          continue;
        }
        const std::string fname = entry.path().filename().string();
        if (absl::EndsWith(fname, "_sprite_registry.json")) {
          candidates.push_back(entry.path());
        }
      }
      if (!candidates.empty()) {
        std::sort(candidates.begin(), candidates.end());
        return candidates.front();
      }
    }
    const std::filesystem::path parent = dir.parent_path();
    if (parent == dir) {
      break;
    }
    dir = parent;
  }
  return std::nullopt;
}

bool SpriteMetricsRegistry::IsHazardExempt(int sprite_id) const {
  if (hazard_exempt_ids_.contains(sprite_id)) {
    return true;
  }
  const auto it = entries_.find(sprite_id);
  return it != entries_.end() &&
         (it->second.hazard_exempt || it->second.harmless);
}

std::optional<SpriteMetricsEntry> SpriteMetricsRegistry::Resolve(
    int sprite_id, std::optional<int> subtype,
    std::optional<int> room_id) const {
  const auto it = entries_.find(sprite_id);
  if (it == entries_.end()) {
    return std::nullopt;
  }
  SpriteMetricsEntry resolved = it->second;
  const SpriteMetricsSubtypeOverride* matched_sub = nullptr;
  if (subtype.has_value()) {
    const auto sit = resolved.subtypes.find(*subtype);
    if (sit != resolved.subtypes.end()) {
      matched_sub = &sit->second;
    }
  } else if (room_id.has_value()) {
    for (const auto& [sub_id, sub_entry] : resolved.subtypes) {
      if (std::find(sub_entry.room_ids.begin(), sub_entry.room_ids.end(),
                    *room_id) != sub_entry.room_ids.end()) {
        matched_sub = &sub_entry;
        break;
      }
    }
  }

  if (matched_sub != nullptr) {
    if (matched_sub->display_name.has_value()) {
      resolved.display_name = *matched_sub->display_name;
    }
    if (matched_sub->category.has_value()) {
      resolved.category = *matched_sub->category;
    }
    if (matched_sub->harmless.has_value()) {
      resolved.harmless = *matched_sub->harmless;
    }
    if (matched_sub->hazard_exempt.has_value()) {
      resolved.hazard_exempt = *matched_sub->hazard_exempt;
    }
    if (matched_sub->damage_class.has_value()) {
      resolved.damage_class = *matched_sub->damage_class;
    }
    if (matched_sub->damage_hearts_green.has_value()) {
      resolved.damage_hearts_green = *matched_sub->damage_hearts_green;
    }
    if (matched_sub->damage_hearts_blue.has_value()) {
      resolved.damage_hearts_blue = *matched_sub->damage_hearts_blue;
    }
    if (matched_sub->damage_hearts_red.has_value()) {
      resolved.damage_hearts_red = *matched_sub->damage_hearts_red;
    }
    if (matched_sub->hp.has_value()) {
      resolved.hp = *matched_sub->hp;
    }
  }

  return resolved;
}

RoomFunMetrics EvaluateRoomFunMetrics(const Room& room,
                                      const FunMetricsOptions& options) {
  RoomFunMetrics result;
  result.room_id = room.id();
  result.expected_hearts = std::max(1, options.expected_hearts);
  result.mail_tier = options.mail_tier;

  SpritePropertyTable owned_table;
  const SpritePropertyTable* prop_table = options.property_table;
  if (prop_table == nullptr) {
    owned_table = SpritePropertyTable::FromRom(room.rom());
    prop_table = &owned_table;
  }

  const SpriteMetricsRegistry* eff_registry =
      options.vanilla_mode ? nullptr : options.registry;

  const double max_hp = static_cast<double>(result.expected_hearts * 8);
  const double threshold_hp = max_hp * options.one_hit_threshold;
  const auto anchors = CollectRoomDoorAnchors(room);

  std::set<std::tuple<int, int, int>> seen_hazards;

  for (const auto& sprite : room.GetSprites()) {
    if (sprite.deleted()) {
      continue;
    }
    ++result.sprite_slot_count;

    const int sid = static_cast<int>(sprite.id());
    const int sub = static_cast<int>(sprite.subtype());
    const int sx = static_cast<int>(sprite.x());
    const int sy = static_cast<int>(sprite.y());
    const int layer = static_cast<int>(sprite.layer());
    const bool is_overlord =
        sprite.IsOverlord() || ((sub & 0x07) == 0x07 && sid > 0 && sid <= 0x1A);

    SpriteMetricBreakdown item;
    item.sprite_id = sid;
    item.subtype = sub;
    item.x = sx;
    item.y = sy;
    item.layer = layer;
    item.is_overlord = is_overlord;

    std::string fallback_name = sprite.name();
    if (fallback_name.empty()) {
      fallback_name = ResolveSpriteName(static_cast<uint16_t>(sid));
    }
    item.name = CleanVanillaSpriteName(fallback_name);
    if (item.name.empty()) {
      item.name = absl::StrFormat("Sprite_%02X", sid);
    }

    int hp = static_cast<int>(prop_table->HealthFor(sid));
    int dclass = prop_table->DamageClassFor(sid);
    double dmg_green =
        prop_table->DamageClassToHearts(dclass, MailTier::kGreen);
    double dmg_blue = prop_table->DamageClassToHearts(dclass, MailTier::kBlue);
    double dmg_red = prop_table->DamageClassToHearts(dclass, MailTier::kRed);

    bool harmless = false;
    bool hazard_exempt = false;
    bool from_registry = false;
    std::string category;

    if (eff_registry != nullptr && !is_overlord) {
      if (eff_registry->IsHazardExempt(sid)) {
        hazard_exempt = true;
      }
      if (const auto meta = eff_registry->Resolve(sid, sub, result.room_id);
          meta.has_value()) {
        from_registry = true;
        if (!meta->display_name.empty()) {
          item.name = meta->display_name;
        }
        category = meta->category;
        harmless = meta->harmless;
        hazard_exempt = hazard_exempt || meta->hazard_exempt;
        if (meta->hp.has_value()) {
          hp = *meta->hp;
        }
        if (meta->damage_class.has_value()) {
          dclass = *meta->damage_class;
          dmg_green = prop_table->DamageClassToHearts(dclass, MailTier::kGreen);
          dmg_blue = prop_table->DamageClassToHearts(dclass, MailTier::kBlue);
          dmg_red = prop_table->DamageClassToHearts(dclass, MailTier::kRed);
        }
        if (meta->damage_hearts_green.has_value()) {
          dmg_green = *meta->damage_hearts_green;
        }
        if (meta->damage_hearts_blue.has_value()) {
          dmg_blue = *meta->damage_hearts_blue;
        }
        if (meta->damage_hearts_red.has_value()) {
          dmg_red = *meta->damage_hearts_red;
        }
      }
    }

    double eff_dmg = dmg_green;
    if (options.mail_tier == MailTier::kBlue) {
      eff_dmg = dmg_blue;
    } else if (options.mail_tier == MailTier::kRed) {
      eff_dmg = dmg_red;
    }
    const int hit_hp = static_cast<int>(std::lround(eff_dmg * 8.0));

    bool is_enemy = false;
    if (!is_overlord && !harmless && !hazard_exempt) {
      if (from_registry && !category.empty()) {
        if (IsCombatCategory(category)) {
          is_enemy = true;
        } else if (IsNonCombatCategory(category)) {
          is_enemy = false;
        } else {
          is_enemy = (hp > 0 && hp < 255);
        }
      } else {
        is_enemy = (hp > 0 && hp < 255);
      }
    }

    item.damage_class = dclass;
    item.damage_green = dmg_green;
    item.damage_blue = dmg_blue;
    item.damage_red = dmg_red;
    item.effective_damage = eff_dmg;
    item.hp = hp;
    item.is_enemy = is_enemy;
    item.harmless = harmless;
    item.hazard_exempt = hazard_exempt;
    item.from_registry = from_registry;
    result.per_sprite_breakdown.push_back(item);

    if (is_enemy) {
      ++result.enemy_count;
      if (hit_hp > result.max_hit_hp) {
        result.max_hit_hp = hit_hp;
        result.max_hit_hearts = eff_dmg;
      }
    }

    // Doorway hazard check (both static trap sprites and high-damage enemies).
    const bool is_hazard_type =
        !is_overlord && !harmless && !hazard_exempt &&
        IsVanillaHazardSprite(sid) &&
        !(eff_registry != nullptr && eff_registry->IsHazardExempt(sid));
    const bool is_one_hit =
        is_enemy && (static_cast<double>(hit_hp) > threshold_hp);

    if (is_hazard_type || is_one_hit) {
      const auto [best_anchor, dist] = FindNearestAnchor(sx, sy, anchors);
      if (dist <= options.doorway_hazard_radius) {
        const auto key = std::make_tuple(sid, sx, sy);
        if (seen_hazards.insert(key).second) {
          DoorwayHazard haz;
          haz.sprite_id = sid;
          haz.name = item.name;
          haz.x = sx;
          haz.y = sy;
          haz.anchor_x = best_anchor.first;
          haz.anchor_y = best_anchor.second;
          haz.distance = dist;
          haz.hit_hearts = eff_dmg;
          haz.reason = is_hazard_type ? "hazard_sprite_near_doorway"
                                      : "high_dmg_enemy_near_doorway";
          result.doorway_hazards.push_back(std::move(haz));
        }
      }
    }
  }

  // Room tag sanity checks (kill-gated tags with 0 enemies, crash tags).
  const auto check_tag = [&](int slot, TagKey tag) {
    if (tag == TagKey::Nothing) {
      return;
    }
    if (tag == TagKey::Crash1 || tag == TagKey::Crash2) {
      TagWarning warn;
      warn.tag_slot = slot;
      warn.tag_value = static_cast<uint8_t>(tag);
      warn.tag_name = TagKeyDisplayName(tag);
      warn.code = "invalid_crash_tag";
      warn.message = absl::StrFormat(
          "Tag %d is '%s' (0x%02X), which crashes on room load.", slot,
          warn.tag_name, warn.tag_value);
      result.tag_warnings.push_back(std::move(warn));
      return;
    }
    if (IsKillGatedTag(tag) && result.enemy_count == 0) {
      TagWarning warn;
      warn.tag_slot = slot;
      warn.tag_value = static_cast<uint8_t>(tag);
      warn.tag_name = TagKeyDisplayName(tag);
      warn.code = "kill_tag_zero_enemies";
      warn.message = absl::StrFormat(
          "Tag %d is kill-gated ('%s') but room has 0 combat enemies.", slot,
          warn.tag_name);
      result.tag_warnings.push_back(std::move(warn));
    }
  };
  check_tag(1, room.tag1());
  check_tag(2, room.tag2());

  result.damage_to_heart_ratio =
      result.max_hit_hearts / static_cast<double>(result.expected_hearts);
  result.severity = ClassifyDamageRatio(result.damage_to_heart_ratio);
  result.is_zero_enemy_rest_beat = (result.enemy_count == 0);
  result.is_low_threat_breather =
      result.is_zero_enemy_rest_beat ||
      (result.enemy_count <= 2 &&
       result.damage_to_heart_ratio <= 0.25 + kRatioEpsilon &&
       result.doorway_hazards.empty());
  result.sprite_slot_severity =
      ClassifySpriteSlotCount(result.sprite_slot_count);
  result.flagged = (result.severity == FunMetricSeverity::kFail) ||
                   !result.doorway_hazards.empty() ||
                   !result.tag_warnings.empty() ||
                   (result.sprite_slot_severity == FunMetricSeverity::kFail);

  return result;
}

DungeonFunRollup EvaluateDungeonFunRollup(const std::vector<const Room*>& rooms,
                                          const FunMetricsOptions& options) {
  std::vector<RoomFunMetrics> per_room;
  per_room.reserve(rooms.size());
  for (const Room* room : rooms) {
    if (room == nullptr) {
      continue;
    }
    per_room.push_back(EvaluateRoomFunMetrics(*room, options));
  }
  return ComputeDungeonFunRollup(std::move(per_room));
}

DungeonFunRollup ComputeDungeonFunRollup(
    std::vector<RoomFunMetrics> room_metrics) {
  DungeonFunRollup rollup;
  rollup.room_count = static_cast<int>(room_metrics.size());

  int current_streak = 0;
  for (const auto& rm : room_metrics) {
    if (rm.flagged) {
      ++rollup.flagged_rooms;
    }
    if (rm.is_zero_enemy_rest_beat) {
      ++rollup.zero_enemy_rooms;
      current_streak = 0;
    } else {
      ++current_streak;
      if (current_streak > rollup.max_pressure_streak) {
        rollup.max_pressure_streak = current_streak;
      }
    }
    if (rm.is_low_threat_breather) {
      ++rollup.low_threat_rooms;
    }
    if (rm.max_hit_hearts > rollup.peak_hit_hearts) {
      rollup.peak_hit_hearts = rm.max_hit_hearts;
    }
    if (rm.damage_to_heart_ratio > rollup.peak_damage_to_heart) {
      rollup.peak_damage_to_heart = rm.damage_to_heart_ratio;
    }
    rollup.total_doorway_hazards += static_cast<int>(rm.doorway_hazards.size());
    rollup.total_tag_warnings += static_cast<int>(rm.tag_warnings.size());
  }

  rollup.peak_severity = ClassifyDamageRatio(rollup.peak_damage_to_heart);
  if (rollup.room_count > 0) {
    const double denom = static_cast<double>(rollup.room_count);
    rollup.combat_rest_rhythm =
        static_cast<double>(rollup.zero_enemy_rooms) / denom;
    rollup.breather_ratio =
        static_cast<double>(rollup.low_threat_rooms) / denom;
  }
  rollup.rooms = std::move(room_metrics);
  return rollup;
}

absl::StatusOr<std::vector<int>> ParseDungeonRouteVisits(
    std::string_view sequence, int room_count) {
  std::vector<int> visits;
  for (absl::string_view token : absl::StrSplit(sequence, ',')) {
    int room_id;
    if (!yaze::util::ParseHexString(token, &room_id) || room_id < 0 ||
        room_id >= room_count) {
      return absl::InvalidArgumentError(absl::StrFormat(
          "Invalid room '%s' at visit %d (expected hex 0..%03X)", token,
          visits.size() + 1, room_count - 1));
    }
    visits.push_back(room_id);
  }
  return visits;
}

int DungeonEntryProfile::Action::UsesAt(int magic,
                                        std::string_view upgrade) const {
  const int tier =
      upgrade == "normal"
          ? 0
          : (upgrade == "half" ? 1 : (upgrade == "quarter" ? 2 : -1));
  if (tier < 0 || magic < 0 || magic_cost[tier] <= 0)
    return 0;
  return std::min(repetition_limit, magic / magic_cost[tier]);
}

absl::StatusOr<DungeonEntryProfile> ReadDungeonEntryProfile(
    const std::filesystem::path& path, const std::string& stop) {
  std::ifstream input(path);
  if (!input)
    return absl::NotFoundError("Cannot open entry profiles " + path.string());
  try {
    const auto catalog = nlohmann::json::parse(input);
    if (catalog.at("schema_version") != 1 || !catalog.at("stops").is_object())
      return absl::InvalidArgumentError(
          "Expected v1 entry profiles with named stops");
    DungeonEntryProfile p;
    p.stop = stop;
    if (!catalog.at("stops").contains(stop))
      return absl::NotFoundError("Unknown entry stop " + stop);
    const auto& row = catalog.at("stops").at(stop);
    p.source = catalog.at("source");
    p.name = row.at("name");
    p.available_items =
        row.at("available_items").get<std::vector<std::string>>();
    p.optional_items = row.at("optional_items").get<std::vector<std::string>>();
    p.earned_inside = row.at("earned_inside").get<std::vector<std::string>>();
    std::set<std::string> ids;
    for (const auto* group :
         {&p.available_items, &p.optional_items, &p.earned_inside}) {
      for (const auto& item : *group) {
        if (item.empty() || !ids.insert(item).second)
          return absl::InvalidArgumentError(
              "Empty or overlapping entry item in " + stop);
      }
    }
    const auto& cap = row.at("capacity_hearts");
    p.capacity_min = cap.at(0);
    p.capacity_reference = cap.at(1);
    p.capacity_max = cap.at(2);
    p.current_hp_min = row.at("minimum_current_hp");
    p.magic_min = row.at("magic_meter").at(0);
    p.magic_max = row.at("magic_meter").at(1);
    if (!cap.is_array() || cap.size() != 3 || p.capacity_min < 1 ||
        p.capacity_reference < p.capacity_min ||
        p.capacity_max < p.capacity_reference || p.capacity_max > 20 ||
        p.current_hp_min < 1 || p.current_hp_min > 8 * p.capacity_min ||
        p.magic_min < 0 || p.magic_min > p.magic_max || p.magic_max > 128)
      return absl::InvalidArgumentError("Invalid HP or magic range in " + stop);
    for (const auto& name : row.at("mail").get<std::vector<std::string>>()) {
      auto tier = ParseMailTier(name);
      if (!tier ||
          std::find(p.mail.begin(), p.mail.end(), *tier) != p.mail.end())
        return absl::InvalidArgumentError("Invalid or duplicate mail in " +
                                          stop);
      p.mail.push_back(*tier);
    }
    p.magic_upgrades = row.at("magic_upgrades").get<std::vector<std::string>>();
    std::set<std::string> upgrades;
    for (const auto& mode : p.magic_upgrades)
      if ((mode != "normal" && mode != "half" && mode != "quarter") ||
          !upgrades.insert(mode).second)
        return absl::InvalidArgumentError("Invalid magic upgrade in " + stop);
    if (p.mail.empty() || p.magic_upgrades.empty() || p.name.empty() ||
        p.source.empty())
      return absl::InvalidArgumentError("Incomplete entry profile " + stop);
    for (const auto& a : catalog.at("actions")) {
      DungeonEntryProfile::Action action;
      action.item = a.at("item");
      if (!ids.contains(action.item) ||
          std::find(p.earned_inside.begin(), p.earned_inside.end(),
                    action.item) != p.earned_inside.end())
        continue;
      action.name = a.at("name");
      action.source = a.at("source");
      const auto& costs = a.at("magic_cost");
      if (!costs.is_array() || costs.size() != 3)
        return absl::InvalidArgumentError("Expected three magic costs for " +
                                          action.name);
      action.magic_cost = costs.get<std::array<int, 3>>();
      action.repetition_limit = a.at("repetition_limit");
      if (action.name.empty() || action.source.empty() ||
          action.repetition_limit < 1 ||
          std::any_of(
              action.magic_cost.begin(), action.magic_cost.end(),
              [](int v) { return v < 1 || v > 128; }))
        return absl::InvalidArgumentError("Invalid action budget " +
                                          action.name);
      p.actions.push_back(std::move(action));
    }
    return p;
  } catch (const nlohmann::json::exception& e) {
    return absl::InvalidArgumentError(
        absl::StrFormat("Invalid entry profile %s: %s", stop, e.what()));
  }
}

absl::StatusOr<DungeonRouteLegs> LoadDungeonRouteLegs(
    const std::filesystem::path& path, int room_count) {
  std::ifstream input(path);
  if (!input)
    return absl::NotFoundError("Cannot open route plan " + path.string());
  try {
    const auto plan = nlohmann::json::parse(input);
    if (plan.at("schema_version") != 1 || !plan.at("legs").is_array())
      return absl::InvalidArgumentError(
          "Expected a v1 dungeon route plan with legs");
    const auto defaults =
        plan.value("default_capabilities", std::vector<std::string>{"foot"});
    DungeonRouteLegs legs;
    std::set<std::string> ids;
    for (const auto& row : plan.at("legs")) {
      DungeonRouteLeg leg;
      leg.id = row.at("id").get<std::string>();
      leg.from = row.at("from").get<std::string>();
      leg.to = row.at("to").get<std::string>();
      auto room = row.value("room", leg.from.substr(0, leg.from.find(':')));
      int id;
      if (!yaze::util::ParseHexString(room, &id) || id < 0 ||
          id >= room_count || leg.from.empty() || leg.to.empty() ||
          leg.id.empty() || !ids.insert(leg.id).second)
        return absl::InvalidArgumentError("Invalid or duplicate route leg " +
                                          leg.id);
      leg.capabilities = row.value("capabilities", defaults);
      leg.mechanic = row.value("mechanic", "");
      leg.note = row.value("note", "");
      leg.evidence = row.value("evidence", "");
      leg.known_issue = row.value("known_issue", "");
      leg.advisory = row.value("advisory", false);
      if (row.contains("design_references")) {
        const auto& refs = row.at("design_references");
        if (!refs.is_array()) {
          return absl::InvalidArgumentError(
              "Expected design_references array in " + leg.id);
        }
        for (const auto& ref : refs) {
          DungeonRouteLeg::Reference r{
              ref.at("work"), ref.at("example"), ref.at("player_action"),
              ref.at("review_question"), ref.at("source")};
          if (r.work.empty() || r.example.empty() || r.player_action.empty() ||
              r.review_question.empty() || r.source.empty()) {
            return absl::InvalidArgumentError(
                "Incomplete design reference in " + leg.id);
          }
          leg.references.push_back(std::move(r));
        }
      }
      legs[id].push_back(std::move(leg));
    }
    return legs;
  } catch (const nlohmann::json::exception& e) {
    return absl::InvalidArgumentError(
        absl::StrFormat("Invalid route plan %s: %s", path.string(), e.what()));
  }
}

DungeonRoutePacing DescribeDungeonRoutePacing(
    const std::vector<RoomFunMetrics>& visits) {
  DungeonRoutePacing result;
  std::map<int, int> last_visit;
  int stretch = 0;
  for (const auto& room : visits) {
    auto [last, first] = last_visit.try_emplace(room.room_id, -1);
    result.visits.push_back({room.room_id, last->second, room.enemy_count,
                             room.max_hit_hearts,
                             static_cast<int>(room.doorway_hazards.size())});
    last->second = static_cast<int>(result.visits.size()) - 1;
    if (!first)
      ++result.revisits;
    stretch = room.enemy_count > 0 ? stretch + 1 : 0;
    result.longest_encounter_stretch =
        std::max(result.longest_encounter_stretch, stretch);
  }
  return result;
}

const std::array<VanillaDungeonReference, 12>& GetVanillaDungeonReferences() {
  return kVanillaDungeonReferences;
}

std::optional<VanillaDungeonReference> FindVanillaDungeonReference(
    std::string_view id_or_name) {
  const std::string needle =
      absl::AsciiStrToLower(absl::StripAsciiWhitespace(id_or_name));
  if (needle.empty()) {
    return std::nullopt;
  }
  for (const auto& ref : kVanillaDungeonReferences) {
    if (absl::AsciiStrToLower(ref.id) == needle ||
        absl::AsciiStrToLower(ref.name) == needle) {
      return ref;
    }
  }
  return std::nullopt;
}

}  // namespace zelda3
}  // namespace yaze
