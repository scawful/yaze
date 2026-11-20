#include "zelda3/overworld/overworld_flight_path.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <limits>
#include <set>
#include <system_error>
#include <tuple>

#if defined(_WIN32)
#include <windows.h>
#endif

#include "absl/strings/ascii.h"
#include "absl/strings/str_format.h"
#include "nlohmann/json.hpp"
#include "zelda3/common.h"
#include "zelda3/overworld/overworld.h"

namespace yaze::zelda3 {
namespace {

using ordered_json = nlohmann::ordered_json;

constexpr int kWorldPixelExtent = 4096;
constexpr int kTile16Pixels = 16;
constexpr int kTilesPerMapAxis = 32;
constexpr int kAnchorSpriteSearchRadiusPx = 48;   // 3 tiles
constexpr double kPreferredCruiseSpeedQ4 = 24.0;  // 1.5 px/frame

enum class QuadrantTerrainClass : uint8_t {
  kWalkable = 0,
  kShallowWater = 1,
  kDeepWater = 2,
  kPit = 3,
  kLedge = 4,
  kInteractive = 5,
  kSolid = 6,
};

QuadrantTerrainClass ClassifyTileTypeByte(uint8_t tt) {
  switch (tt) {
    case 0x08:
    case 0x4B:
    case 0x80:
      return QuadrantTerrainClass::kDeepWater;
    case 0x09:
      return QuadrantTerrainClass::kShallowWater;
    case 0x20:
      return QuadrantTerrainClass::kPit;
    case 0x28:
    case 0x29:
    case 0x2A:
    case 0x2B:
    case 0x2C:
    case 0x2D:
    case 0x2E:
    case 0x2F:
      return QuadrantTerrainClass::kLedge;
    case 0x50:
    case 0x51:
    case 0x52:
    case 0x53:
    case 0x54:
    case 0x55:
    case 0x56:
    case 0x57:
      return QuadrantTerrainClass::kInteractive;
    case 0x00:
    case 0x05:
    case 0x06:
    case 0x07:
    case 0x0E:
    case 0x0F:
    case 0x14:
    case 0x15:
    case 0x16:
    case 0x17:
    case 0x21:
    case 0x22:
    case 0x23:
    case 0x24:
    case 0x25:
    case 0x26:
    case 0x40:
    case 0x46:
    case 0x48:
    case 0x4A:
    case 0x4F:
    case 0x64:
    case 0x65:
      return QuadrantTerrainClass::kWalkable;
    default:
      if (tt >= 0x30 && tt <= 0x3F) {
        return QuadrantTerrainClass::kWalkable;
      }
      return QuadrantTerrainClass::kSolid;
  }
}

// Exact 65816 Sprite_MoveHoriz / Sprite_MoveVert one-axis single-frame step:
//   LDA SprSpeed, X : BEQ .no_velocity
//     ASL #4 : CLC : ADC SprRound, X : STA SprRound, X
//     LDY #$00 : LDA SprSpeed, X : PHP : LSR #4 : PLP : BPL ++
//       ORA #$F0 : DEY
//     ++ ADC SprCoordLo, X : STA SprCoordLo, X
//     TYA : ADC SprCoordHi, X : STA SprCoordHi, X
void StepSpriteAxis(int& coord, uint8_t& round_acc, int8_t speed) {
  const uint8_t u = static_cast<uint8_t>(speed);
  if (u == 0) {
    return;
  }
  const uint16_t sub_sum =
      static_cast<uint16_t>((static_cast<uint16_t>(u) << 4) & 0xFFu) +
      static_cast<uint16_t>(round_acc);
  round_acc = static_cast<uint8_t>(sub_sum & 0xFFu);
  const int carry = static_cast<int>((sub_sum >> 8) & 1u);
  int whole = static_cast<int>(u >> 4);
  if (speed < 0) {
    whole |= ~0x0F;
  }
  coord += whole + carry;
}

// Fast exact equivalent of running StepSpriteAxis `frames` times.
void StepSpriteAxisFrames(int& coord, uint8_t& round_acc, int8_t speed,
                          int frames) {
  if (speed == 0 || frames <= 0) {
    return;
  }
  const int64_t q8 = (static_cast<int64_t>(coord) << 8) +
                     static_cast<int64_t>(round_acc) +
                     static_cast<int64_t>(speed) * 16 * frames;
  // Arithmetic floor division by 256 so round_acc stays in [0, 255].
  int64_t next_coord = q8 >> 8;
  int64_t rem = q8 - (next_coord << 8);
  if (rem < 0) {
    rem += 256;
    next_coord -= 1;
  }
  coord = static_cast<int>(next_coord);
  round_acc = static_cast<uint8_t>(rem & 0xFF);
}

absl::Status FieldError(std::string_view label, std::string_view detail) {
  return absl::InvalidArgumentError(
      absl::StrFormat("overworld flight paths: %s: %s", label, detail));
}

absl::StatusOr<int64_t> ParseStrictInteger(const ordered_json& value,
                                           std::string_view label) {
  if (value.is_boolean() || !value.is_number_integer()) {
    return FieldError(label, "expected integer");
  }
  if (value.is_number_unsigned()) {
    const uint64_t u = value.get<uint64_t>();
    if (u > static_cast<uint64_t>(std::numeric_limits<int64_t>::max())) {
      return FieldError(label, "integer overflow");
    }
    return static_cast<int64_t>(u);
  }
  return value.get<int64_t>();
}

absl::StatusOr<int64_t> ParseIntOrHex(const ordered_json& value,
                                      std::string_view label) {
  if (value.is_boolean()) {
    return FieldError(label, "expected int or hex string, got boolean");
  }
  if (value.is_number_integer()) {
    return ParseStrictInteger(value, label);
  }
  if (value.is_string()) {
    std::string text = std::string(
        absl::StripAsciiWhitespace(value.get_ref<const std::string&>()));
    if (text.empty()) {
      return FieldError(label, "empty numeric string");
    }
    int base = 0;
    std::string parse_str = text;
    if (text[0] == '$') {
      base = 16;
      parse_str = text.substr(1);
      if (parse_str.empty()) {
        return FieldError(label, "invalid hex string");
      }
    }
    try {
      size_t used = 0;
      const long long parsed = std::stoll(parse_str, &used, base);
      if (used != parse_str.size()) {
        return FieldError(label, absl::StrFormat("invalid number '%s'", text));
      }
      return static_cast<int64_t>(parsed);
    } catch (...) {
      return FieldError(label, absl::StrFormat("invalid number '%s'", text));
    }
  }
  return FieldError(label, "expected int or hex string");
}

std::string HexByte(uint8_t value) {
  return absl::StrFormat("0x%02X", value);
}

std::string HexWord(uint16_t value) {
  return absl::StrFormat("0x%04X", value);
}

std::filesystem::path MakeAtomicTempPath(const std::filesystem::path& target) {
  static std::atomic<uint64_t> counter{0};
  const uint64_t seq = counter.fetch_add(1, std::memory_order_relaxed);
  return target.parent_path() /
         (target.filename().string() + ".yaze-tmp." + std::to_string(seq));
}

absl::Status AtomicWriteFile(const std::filesystem::path& path,
                             std::string_view contents) {
  std::error_code ec;
  if (!path.parent_path().empty()) {
    std::filesystem::create_directories(path.parent_path(), ec);
    if (ec) {
      return absl::InternalError(
          absl::StrFormat("Could not create directory '%s': %s",
                          path.parent_path().string(), ec.message()));
    }
  }
  const std::filesystem::path temp = MakeAtomicTempPath(path);
  {
    std::ofstream out(temp, std::ios::binary | std::ios::trunc);
    if (!out) {
      return absl::InternalError(
          absl::StrFormat("Could not open temp file '%s'", temp.string()));
    }
    out.write(contents.data(), static_cast<std::streamsize>(contents.size()));
    out.flush();
    if (!out) {
      out.close();
      std::filesystem::remove(temp, ec);
      return absl::InternalError(
          absl::StrFormat("Failed writing temp file '%s'", temp.string()));
    }
  }
#if defined(_WIN32)
  if (!MoveFileExW(temp.c_str(), path.c_str(),
                   MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
    const DWORD err = GetLastError();
    std::filesystem::remove(temp, ec);
    return absl::InternalError(absl::StrFormat(
        "Could not replace '%s' (Win32 error %lu)", path.string(), err));
  }
#else
  std::filesystem::rename(temp, path, ec);
  if (ec) {
    std::error_code rm_ec;
    std::filesystem::remove(temp, rm_ec);
    return absl::InternalError(absl::StrFormat(
        "Could not atomically replace '%s': %s", path.string(), ec.message()));
  }
#endif
  return absl::OkStatus();
}

struct AxisFitResult {
  int8_t speed = 0;
  int end_coord = 0;
  uint8_t end_round = 0;
  int abs_err = 0;
};

AxisFitResult BestSpeedForAxis(int start_coord, uint8_t start_round,
                               int target_coord, int timer) {
  const int64_t start_q8 = (static_cast<int64_t>(start_coord) << 8) +
                           static_cast<int64_t>(start_round);
  const int64_t target_q8 = static_cast<int64_t>(target_coord) << 8;
  const double ideal_speed =
      static_cast<double>(target_q8 - start_q8) / (16.0 * timer);
  const int center =
      std::clamp(static_cast<int>(std::llround(ideal_speed)), -128, 127);

  AxisFitResult best;
  bool has_best = false;
  for (int delta = -2; delta <= 2; ++delta) {
    const int cand_int = std::clamp(center + delta, -128, 127);
    const auto cand_speed = static_cast<int8_t>(cand_int);
    int end_coord = start_coord;
    uint8_t end_round = start_round;
    StepSpriteAxisFrames(end_coord, end_round, cand_speed, timer);
    const int err = std::abs(end_coord - target_coord);
    if (!has_best ||
        std::tie(err, end_round) < std::tie(best.abs_err, best.end_round)) {
      best = AxisFitResult{cand_speed, end_coord, end_round, err};
      has_best = true;
    }
  }
  return best;
}

std::vector<FlightPoint> NormalizeWaypointsForLegCount(
    int home_x, int home_y, absl::Span<const FlightPoint> waypoints,
    int legs_per_spot) {
  std::vector<FlightPoint> result;
  if (legs_per_spot <= 0) {
    return result;
  }
  if (waypoints.empty()) {
    result.assign(static_cast<size_t>(legs_per_spot),
                  FlightPoint{home_x, home_y});
    return result;
  }
  if (static_cast<int>(waypoints.size()) == legs_per_spot) {
    result.assign(waypoints.begin(), waypoints.end());
    return result;
  }

  // Build polyline [home, waypoints[0], ..., waypoints.back()] and resample
  // evenly by cumulative arc length so the final endpoint always matches
  // waypoints.back().
  std::vector<FlightPoint> poly;
  poly.reserve(waypoints.size() + 1);
  poly.push_back(FlightPoint{home_x, home_y});
  for (const auto& pt : waypoints) {
    poly.push_back(pt);
  }
  std::vector<double> cum_len(poly.size(), 0.0);
  for (size_t i = 1; i < poly.size(); ++i) {
    const double dx = static_cast<double>(poly[i].x - poly[i - 1].x);
    const double dy = static_cast<double>(poly[i].y - poly[i - 1].y);
    cum_len[i] = cum_len[i - 1] + std::hypot(dx, dy);
  }
  const double total_len = cum_len.back();
  result.reserve(static_cast<size_t>(legs_per_spot));
  if (total_len <= 1e-6) {
    result.assign(static_cast<size_t>(legs_per_spot), waypoints.back());
    return result;
  }
  for (int k = 1; k <= legs_per_spot; ++k) {
    if (k == legs_per_spot) {
      result.push_back(waypoints.back());
      continue;
    }
    const double target_dist =
        total_len * static_cast<double>(k) / static_cast<double>(legs_per_spot);
    size_t seg = 1;
    while (seg + 1 < cum_len.size() && cum_len[seg] < target_dist) {
      ++seg;
    }
    const double seg_len = cum_len[seg] - cum_len[seg - 1];
    const double t =
        seg_len > 1e-6 ? (target_dist - cum_len[seg - 1]) / seg_len : 1.0;
    const int px = static_cast<int>(
        std::llround(poly[seg - 1].x + t * (poly[seg].x - poly[seg - 1].x)));
    const int py = static_cast<int>(
        std::llround(poly[seg - 1].y + t * (poly[seg].y - poly[seg - 1].y)));
    result.push_back(FlightPoint{px, py});
  }
  return result;
}

FlightPathAnchorSpriteMatch MatchPhaseAnchorSprite(
    const std::vector<Sprite>& sprites, int expected_parent_map, int target_x,
    int target_y, uint8_t sprite_id) {
  FlightPathAnchorSpriteMatch best;
  int best_dist = std::numeric_limits<int>::max();
  for (size_t i = 0; i < sprites.size(); ++i) {
    const auto& spr = sprites[i];
    if (spr.deleted() || spr.id() != sprite_id ||
        spr.map_id() != expected_parent_map) {
      continue;
    }
    const int dx = spr.x() - target_x;
    const int dy = spr.y() - target_y;
    if (std::abs(dx) > kAnchorSpriteSearchRadiusPx ||
        std::abs(dy) > kAnchorSpriteSearchRadiusPx) {
      continue;
    }
    const int manhattan = std::abs(dx) + std::abs(dy);
    if (!best.present || manhattan < best_dist) {
      best.present = true;
      best.exact_aligned = (dx == 0 && dy == 0);
      best.sprite_index = static_cast<int>(i);
      best.sprite_x = spr.x();
      best.sprite_y = spr.y();
      best.delta_x = dx;
      best.delta_y = dy;
      best_dist = manhattan;
    }
  }
  return best;
}

}  // namespace

const char* FlightDragDirectionName(uint8_t drag_dir) {
  switch (drag_dir) {
    case 0:
      return "Up";
    case 1:
      return "Down";
    case 2:
      return "Left";
    case 3:
      return "Right";
    default:
      return "Invalid";
  }
}

const char* FlightLandingVerdictName(FlightLandingVerdict verdict) {
  switch (verdict) {
    case FlightLandingVerdict::kWalkable:
      return "Walkable";
    case FlightLandingVerdict::kShallowWater:
      return "Shallow Water";
    case FlightLandingVerdict::kBlockedSolid:
      return "Blocked (Solid/Cliff)";
    case FlightLandingVerdict::kBlockedDeepWater:
      return "Blocked (Deep Water)";
    case FlightLandingVerdict::kBlockedPit:
      return "Blocked (Pit)";
    case FlightLandingVerdict::kBlockedLedge:
      return "Blocked (Ledge)";
    case FlightLandingVerdict::kBlockedInteractive:
      return "Warning (Bush/Rock/Sign)";
    case FlightLandingVerdict::kOutOfBounds:
      return "Out of Bounds";
    case FlightLandingVerdict::kUnavailable:
    default:
      return "Unavailable";
  }
}

absl::Status ValidateFlightPathData(const OverworldFlightPathData& data) {
  if (data.schema_version != kFlightPathSchemaVersion) {
    return FieldError(
        "schema_version",
        absl::StrFormat("must be %d, got %d", kFlightPathSchemaVersion,
                        data.schema_version));
  }
  if (data.legs_per_spot != kDefaultFlightPathLegsPerSpot) {
    return FieldError(
        "legs_per_spot",
        absl::StrFormat("must be %d, got %d", kDefaultFlightPathLegsPerSpot,
                        data.legs_per_spot));
  }
  if (data.spots.empty()) {
    return FieldError("spots", "must be a non-empty list");
  }
  if (static_cast<int>(data.spots.size()) > kMaxFlightPathSpots) {
    return FieldError(
        "spots", absl::StrFormat("too many spots (%zu > %d)", data.spots.size(),
                                 kMaxFlightPathSpots));
  }

  std::set<uint8_t> seen_sram;
  for (size_t i = 0; i < data.spots.size(); ++i) {
    const auto& spot = data.spots[i];
    const std::string prefix = absl::StrFormat("spot[%zu]", i);
    if (spot.index != static_cast<int>(i)) {
      return FieldError(
          prefix + ".index",
          absl::StrFormat("must equal %zu, got %d", i, spot.index));
    }
    if (spot.parent_map > kMaxFlightPathMapId) {
      return FieldError(prefix + ".parent_map",
                        absl::StrFormat("0x%02X outside 0x00..0x%02X",
                                        spot.parent_map, kMaxFlightPathMapId));
    }
    if (!seen_sram.insert(spot.sram_low).second) {
      return FieldError(
          prefix + ".sram_low",
          absl::StrFormat("duplicate sram_low 0x%02X", spot.sram_low));
    }
    if (spot.home_x < 0 || spot.home_x > kMaxFlightPathCoord ||
        spot.home_y < 0 || spot.home_y > kMaxFlightPathCoord) {
      return FieldError(
          prefix, absl::StrFormat("home (%d, %d) outside 0..%d", spot.home_x,
                                  spot.home_y, kMaxFlightPathCoord));
    }
    if (static_cast<int>(spot.legs.size()) != data.legs_per_spot) {
      return FieldError(prefix + ".legs",
                        absl::StrFormat("must have exactly %d entries, got %zu",
                                        data.legs_per_spot, spot.legs.size()));
    }
    for (size_t k = 0; k < spot.legs.size(); ++k) {
      const auto& leg = spot.legs[k];
      if (leg.drag_dir > 3) {
        return FieldError(absl::StrFormat("%s.legs[%zu].drag_dir", prefix, k),
                          absl::StrFormat("%u outside [0, 3]", leg.drag_dir));
      }
    }
  }
  return absl::OkStatus();
}

absl::StatusOr<OverworldFlightPathData> ParseFlightPathsJson(
    std::string_view json_text) {
  const ordered_json root = ordered_json::parse(json_text, nullptr, false);
  if (root.is_discarded() || !root.is_object()) {
    return absl::InvalidArgumentError(
        "overworld flight paths: invalid JSON root object");
  }

  OverworldFlightPathData data;
  if (!root.contains("schema_version")) {
    return FieldError("schema_version", "missing required field");
  }
  auto schema_version =
      ParseStrictInteger(root.at("schema_version"), "schema_version");
  if (!schema_version.ok()) {
    return schema_version.status();
  }
  if (*schema_version != kFlightPathSchemaVersion) {
    return FieldError("schema_version",
                      absl::StrFormat("must be %d", kFlightPathSchemaVersion));
  }
  data.schema_version = static_cast<int>(*schema_version);

  if (!root.contains("legs_per_spot")) {
    return FieldError("legs_per_spot", "missing required field");
  }
  auto legs_per_spot =
      ParseStrictInteger(root.at("legs_per_spot"), "legs_per_spot");
  if (!legs_per_spot.ok()) {
    return legs_per_spot.status();
  }
  if (*legs_per_spot != kDefaultFlightPathLegsPerSpot) {
    return FieldError(
        "legs_per_spot",
        absl::StrFormat("must be %d", kDefaultFlightPathLegsPerSpot));
  }
  data.legs_per_spot = static_cast<int>(*legs_per_spot);

  if (root.contains("sram_bank")) {
    auto bank = ParseIntOrHex(root.at("sram_bank"), "sram_bank");
    if (!bank.ok()) {
      return bank.status();
    }
    if (*bank < 0 || *bank > 0xFFFF) {
      return FieldError("sram_bank", "outside 0x0000..0xFFFF");
    }
    data.sram_bank = static_cast<uint16_t>(*bank);
  }

  if (!root.contains("spots") || !root.at("spots").is_array()) {
    return FieldError("spots", "must be a non-empty list");
  }
  const auto& spots_json = root.at("spots");
  if (spots_json.empty()) {
    return FieldError("spots", "must be a non-empty list");
  }
  if (static_cast<int>(spots_json.size()) > kMaxFlightPathSpots) {
    return FieldError(
        "spots", absl::StrFormat("too many spots (%zu > %d)", spots_json.size(),
                                 kMaxFlightPathSpots));
  }

  data.spots.reserve(spots_json.size());
  for (size_t i = 0; i < spots_json.size(); ++i) {
    const std::string prefix = absl::StrFormat("spot[%zu]", i);
    const auto& entry = spots_json[i];
    if (!entry.is_object()) {
      return FieldError(prefix, "must be an object");
    }

    FlightPathSpot spot;
    if (!entry.contains("index")) {
      return FieldError(prefix + ".index", "missing required field");
    }
    auto idx = ParseStrictInteger(entry.at("index"), prefix + ".index");
    if (!idx.ok()) {
      return idx.status();
    }
    spot.index = static_cast<int>(*idx);

    if (entry.contains("name")) {
      if (!entry.at("name").is_string()) {
        return FieldError(prefix + ".name", "must be a string");
      }
      spot.name = entry.at("name").get<std::string>();
    } else {
      spot.name = absl::StrFormat("Spot %zu", i);
    }

    if (!entry.contains("parent_map")) {
      return FieldError(prefix + ".parent_map", "missing required field");
    }
    auto parent_map =
        ParseIntOrHex(entry.at("parent_map"), prefix + ".parent_map");
    if (!parent_map.ok()) {
      return parent_map.status();
    }
    if (*parent_map < 0 || *parent_map > kMaxFlightPathMapId) {
      return FieldError(
          prefix + ".parent_map",
          absl::StrFormat("0x%llX outside 0x00..0x%02X",
                          static_cast<unsigned long long>(*parent_map),
                          kMaxFlightPathMapId));
    }
    spot.parent_map = static_cast<uint8_t>(*parent_map);

    if (!entry.contains("sram_low")) {
      return FieldError(prefix + ".sram_low", "missing required field");
    }
    auto sram_low = ParseIntOrHex(entry.at("sram_low"), prefix + ".sram_low");
    if (!sram_low.ok()) {
      return sram_low.status();
    }
    if (*sram_low < 0 || *sram_low > 0xFF) {
      return FieldError(prefix + ".sram_low", "outside 0x00..0xFF");
    }
    spot.sram_low = static_cast<uint8_t>(*sram_low);

    if (!entry.contains("home_x") || !entry.contains("home_y")) {
      return FieldError(prefix, "missing home_x or home_y");
    }
    auto hx = ParseIntOrHex(entry.at("home_x"), prefix + ".home_x");
    if (!hx.ok()) {
      return hx.status();
    }
    auto hy = ParseIntOrHex(entry.at("home_y"), prefix + ".home_y");
    if (!hy.ok()) {
      return hy.status();
    }
    if (*hx < 0 || *hx > kMaxFlightPathCoord || *hy < 0 ||
        *hy > kMaxFlightPathCoord) {
      return FieldError(
          prefix,
          absl::StrFormat("home (%lld, %lld) outside 0..%d",
                          static_cast<long long>(*hx),
                          static_cast<long long>(*hy), kMaxFlightPathCoord));
    }
    spot.home_x = static_cast<int>(*hx);
    spot.home_y = static_cast<int>(*hy);

    if (!entry.contains("legs") || !entry.at("legs").is_array()) {
      return FieldError(prefix + ".legs", "must be an array");
    }
    const auto& legs_json = entry.at("legs");
    if (static_cast<int>(legs_json.size()) != data.legs_per_spot) {
      return FieldError(
          prefix + ".legs",
          absl::StrFormat("must have exactly %d entries", data.legs_per_spot));
    }
    spot.legs.reserve(legs_json.size());
    for (size_t k = 0; k < legs_json.size(); ++k) {
      const std::string leg_prefix = absl::StrFormat("%s.legs[%zu]", prefix, k);
      const auto& leg_json = legs_json[k];
      if (!leg_json.is_object()) {
        return FieldError(leg_prefix, "must be an object");
      }
      if (!leg_json.contains("x_speed") || !leg_json.contains("y_speed") ||
          !leg_json.contains("timer") || !leg_json.contains("drag_dir")) {
        return FieldError(leg_prefix,
                          "missing x_speed, y_speed, timer, or drag_dir");
      }
      auto vx =
          ParseStrictInteger(leg_json.at("x_speed"), leg_prefix + ".x_speed");
      if (!vx.ok()) {
        return vx.status();
      }
      if (*vx < -128 || *vx > 127) {
        return FieldError(leg_prefix + ".x_speed",
                          absl::StrFormat("%lld outside [-128, 127]",
                                          static_cast<long long>(*vx)));
      }
      auto vy =
          ParseStrictInteger(leg_json.at("y_speed"), leg_prefix + ".y_speed");
      if (!vy.ok()) {
        return vy.status();
      }
      if (*vy < -128 || *vy > 127) {
        return FieldError(leg_prefix + ".y_speed",
                          absl::StrFormat("%lld outside [-128, 127]",
                                          static_cast<long long>(*vy)));
      }
      auto tm = ParseStrictInteger(leg_json.at("timer"), leg_prefix + ".timer");
      if (!tm.ok()) {
        return tm.status();
      }
      if (*tm < 0 || *tm > 255) {
        return FieldError(leg_prefix + ".timer",
                          absl::StrFormat("%lld outside [0, 255]",
                                          static_cast<long long>(*tm)));
      }
      auto dd =
          ParseStrictInteger(leg_json.at("drag_dir"), leg_prefix + ".drag_dir");
      if (!dd.ok()) {
        return dd.status();
      }
      if (*dd < 0 || *dd > 3) {
        return FieldError(leg_prefix + ".drag_dir",
                          absl::StrFormat("%lld outside [0, 3]",
                                          static_cast<long long>(*dd)));
      }
      spot.legs.push_back(FlightPathLeg{
          .x_speed = static_cast<int8_t>(*vx),
          .y_speed = static_cast<int8_t>(*vy),
          .timer = static_cast<uint8_t>(*tm),
          .drag_dir = static_cast<uint8_t>(*dd),
      });
    }
    data.spots.push_back(std::move(spot));
  }

  const absl::Status validation = ValidateFlightPathData(data);
  if (!validation.ok()) {
    return validation;
  }
  return data;
}

absl::StatusOr<std::string> SerializeFlightPathsJson(
    const OverworldFlightPathData& data) {
  const absl::Status validation = ValidateFlightPathData(data);
  if (!validation.ok()) {
    return validation;
  }

  ordered_json root = ordered_json::object();
  root["schema_version"] = data.schema_version;
  root["legs_per_spot"] = data.legs_per_spot;
  root["sram_bank"] = HexWord(data.sram_bank);
  ordered_json spots_arr = ordered_json::array();
  for (const auto& spot : data.spots) {
    ordered_json s = ordered_json::object();
    s["index"] = spot.index;
    s["name"] = spot.name;
    s["parent_map"] = HexByte(spot.parent_map);
    s["sram_low"] = HexByte(spot.sram_low);
    s["home_x"] = spot.home_x;
    s["home_y"] = spot.home_y;
    ordered_json legs_arr = ordered_json::array();
    for (const auto& leg : spot.legs) {
      ordered_json l = ordered_json::object();
      l["x_speed"] = static_cast<int>(leg.x_speed);
      l["y_speed"] = static_cast<int>(leg.y_speed);
      l["timer"] = static_cast<int>(leg.timer);
      l["drag_dir"] = static_cast<int>(leg.drag_dir);
      legs_arr.push_back(std::move(l));
    }
    s["legs"] = std::move(legs_arr);
    spots_arr.push_back(std::move(s));
  }
  root["spots"] = std::move(spots_arr);
  return root.dump(2) + "\n";
}

absl::StatusOr<OverworldFlightPathData> LoadFlightPathsFromFile(
    const std::filesystem::path& path) {
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    return absl::NotFoundError(
        absl::StrFormat("Could not open flight path file '%s'", path.string()));
  }
  const std::string contents((std::istreambuf_iterator<char>(in)), {});
  if (in.bad()) {
    return absl::InternalError(
        absl::StrFormat("Failed reading flight path file '%s'", path.string()));
  }
  return ParseFlightPathsJson(contents);
}

absl::Status SaveFlightPathsToFile(const std::filesystem::path& path,
                                   const OverworldFlightPathData& data) {
  auto serialized = SerializeFlightPathsJson(data);
  if (!serialized.ok()) {
    return serialized.status();
  }
  return AtomicWriteFile(path, *serialized);
}

FlightTrajectory SimulateFlightTrajectory(const FlightPathSpot& spot) {
  FlightTrajectory traj;
  traj.home = FlightPoint{spot.home_x, spot.home_y};
  traj.waypoints.reserve(spot.legs.size() + 1);
  traj.leg_traces.reserve(spot.legs.size());
  traj.waypoints.push_back(traj.home);

  int x = spot.home_x;
  int y = spot.home_y;
  uint8_t x_round = 0;
  uint8_t y_round = 0;

  for (size_t k = 0; k < spot.legs.size(); ++k) {
    const auto& leg = spot.legs[k];
    const FlightPoint start{x, y};
    if (leg.timer == 0 && (leg.x_speed != 0 || leg.y_speed != 0)) {
      traj.has_zero_timer_velocity_quirk = true;
    }
    // Step frame-by-frame with exact 65816 Sprite_MoveHoriz/Sprite_MoveVert
    // carry-over of SprXRound / SprYRound across legs.
    for (int f = 0; f < static_cast<int>(leg.timer); ++f) {
      StepSpriteAxis(x, x_round, leg.x_speed);
      StepSpriteAxis(y, y_round, leg.y_speed);
    }
    const FlightPoint end{x, y};
    traj.leg_traces.push_back(FlightLegTrace{
        .leg_index = static_cast<int>(k),
        .start = start,
        .end = end,
        .dx = end.x - start.x,
        .dy = end.y - start.y,
        .frames = static_cast<int>(leg.timer),
        .drag_dir = leg.drag_dir,
        .end_x_round = x_round,
        .end_y_round = y_round,
    });
    traj.waypoints.push_back(end);
    traj.total_frames += static_cast<int>(leg.timer);
  }

  traj.landing = FlightPoint{x, y};
  traj.total_dx = x - spot.home_x;
  traj.total_dy = y - spot.home_y;
  return traj;
}

uint8_t ComputeFlightDragDir(int dx, int dy, uint8_t fallback) {
  if (dx == 0 && dy == 0) {
    return fallback <= 3 ? fallback : 0;
  }
  if (std::abs(dx) >= std::abs(dy)) {
    return dx >= 0 ? static_cast<uint8_t>(FlightDragDirection::kRight)
                   : static_cast<uint8_t>(FlightDragDirection::kLeft);
  }
  return dy >= 0 ? static_cast<uint8_t>(FlightDragDirection::kDown)
                 : static_cast<uint8_t>(FlightDragDirection::kUp);
}

std::vector<FlightPathLeg> FitLegsToWaypoints(
    int home_x, int home_y, absl::Span<const FlightPoint> waypoints,
    int legs_per_spot) {
  std::vector<FlightPathLeg> legs;
  if (legs_per_spot <= 0) {
    return legs;
  }
  const std::vector<FlightPoint> targets =
      NormalizeWaypointsForLegCount(home_x, home_y, waypoints, legs_per_spot);

  legs.reserve(static_cast<size_t>(legs_per_spot));
  int cur_x = home_x;
  int cur_y = home_y;
  uint8_t x_round = 0;
  uint8_t y_round = 0;
  uint8_t last_drag_dir = 0;

  for (int k = 0; k < legs_per_spot; ++k) {
    const FlightPoint target = targets[static_cast<size_t>(k)];
    const int dx = target.x - cur_x;
    const int dy = target.y - cur_y;
    const uint8_t drag_dir = ComputeFlightDragDir(dx, dy, last_drag_dir);
    last_drag_dir = drag_dir;

    if (dx == 0 && dy == 0) {
      legs.push_back(FlightPathLeg{
          .x_speed = 0,
          .y_speed = 0,
          .timer = 0,
          .drag_dir = drag_dir,
      });
      continue;
    }

    struct Candidate {
      int err_l1 = std::numeric_limits<int>::max();
      int err_l2 = std::numeric_limits<int>::max();
      int round_penalty = std::numeric_limits<int>::max();
      double cruise_penalty = std::numeric_limits<double>::max();
      int8_t vx = 0;
      int8_t vy = 0;
      uint8_t timer = 1;
      int end_x = 0;
      int end_y = 0;
      uint8_t end_xr = 0;
      uint8_t end_yr = 0;
    };

    Candidate best;
    for (int t = 1; t <= 255; ++t) {
      const AxisFitResult fx = BestSpeedForAxis(cur_x, x_round, target.x, t);
      const AxisFitResult fy = BestSpeedForAxis(cur_y, y_round, target.y, t);
      const int err_l1 = fx.abs_err + fy.abs_err;
      const int err_l2 = fx.abs_err * fx.abs_err + fy.abs_err * fy.abs_err;
      const int max_speed = std::max(std::abs(static_cast<int>(fx.speed)),
                                     std::abs(static_cast<int>(fy.speed)));
      const double cruise_penalty =
          std::abs(static_cast<double>(max_speed) - kPreferredCruiseSpeedQ4);
      const int round_penalty =
          (fx.end_round == 0 ? 0 : 1) + (fy.end_round == 0 ? 0 : 1);

      const bool better =
          (err_l1 < best.err_l1) ||
          (err_l1 == best.err_l1 && err_l2 < best.err_l2) ||
          (err_l1 == best.err_l1 && err_l2 == best.err_l2 &&
           cruise_penalty + 1e-6 < best.cruise_penalty) ||
          (err_l1 == best.err_l1 && err_l2 == best.err_l2 &&
           std::abs(cruise_penalty - best.cruise_penalty) <= 1e-6 &&
           round_penalty < best.round_penalty) ||
          (err_l1 == best.err_l1 && err_l2 == best.err_l2 &&
           std::abs(cruise_penalty - best.cruise_penalty) <= 1e-6 &&
           round_penalty == best.round_penalty && t > best.timer);
      if (better) {
        best = Candidate{
            .err_l1 = err_l1,
            .err_l2 = err_l2,
            .round_penalty = round_penalty,
            .cruise_penalty = cruise_penalty,
            .vx = fx.speed,
            .vy = fy.speed,
            .timer = static_cast<uint8_t>(t),
            .end_x = fx.end_coord,
            .end_y = fy.end_coord,
            .end_xr = fx.end_round,
            .end_yr = fy.end_round,
        };
      }
    }

    legs.push_back(FlightPathLeg{
        .x_speed = best.vx,
        .y_speed = best.vy,
        .timer = best.timer,
        .drag_dir = drag_dir,
    });
    cur_x = best.end_x;
    cur_y = best.end_y;
    x_round = best.end_xr;
    y_round = best.end_yr;
  }

  return legs;
}

FlightLandingReport ValidateLandingTile(const Overworld& overworld, int end_x,
                                        int end_y, int world) {
  FlightLandingReport report;
  report.world = world;

  if (world < 0 || world > 2 || end_x < 0 || end_y < 0 ||
      end_x >= kWorldPixelExtent || end_y >= kWorldPixelExtent) {
    report.verdict = FlightLandingVerdict::kOutOfBounds;
    report.summary =
        absl::StrFormat("Landing (%d, %d) is outside world %d bounds (0..4095)",
                        end_x, end_y, world);
    return report;
  }

  const int world_tx = end_x / kTile16Pixels;
  const int world_ty = end_y / kTile16Pixels;
  const int map_gx = world_tx / kTilesPerMapAxis;
  const int map_gy = world_ty / kTilesPerMapAxis;
  const int target_map = world * kNumMapsPerWorld + map_gy * 8 + map_gx;
  const int local_tx = world_tx % kTilesPerMapAxis;
  const int local_ty = world_ty % kTilesPerMapAxis;

  report.target_map_id = target_map;
  report.local_tile_x = local_tx;
  report.local_tile_y = local_ty;
  report.world_tile_x = world_tx;
  report.world_tile_y = world_ty;

  if (target_map < 0 || target_map > kMaxFlightPathMapId) {
    report.verdict = FlightLandingVerdict::kOutOfBounds;
    report.summary =
        absl::StrFormat("Map 0x%02X is outside valid map range", target_map);
    return report;
  }
  if (overworld.is_loaded() && target_map >= overworld.inspected_map_count()) {
    report.verdict = FlightLandingVerdict::kOutOfBounds;
    report.summary =
        absl::StrFormat("Map 0x%02X exceeds loaded overworld capacity (%d)",
                        target_map, overworld.inspected_map_count());
    return report;
  }

  const OverworldMapTiles tiles = overworld.map_tiles();
  const OverworldBlockset& blockset =
      (world == 0) ? tiles.light_world
                   : (world == 1 ? tiles.dark_world : tiles.special_world);
  if (world_tx >= static_cast<int>(blockset.size()) ||
      world_ty >= static_cast<int>(blockset[world_tx].size())) {
    report.verdict = FlightLandingVerdict::kUnavailable;
    report.summary =
        absl::StrFormat("Map tiles unavailable for map 0x%02X (%d, %d)",
                        target_map, local_tx, local_ty);
    return report;
  }

  const uint16_t tile16_id = blockset[world_tx][world_ty];
  report.tile16_id = tile16_id;

  gfx::Tile16 tile16;
  bool have_tile16 = false;
  if (auto page_override =
          overworld.FindPageTile16Definition(target_map, tile16_id);
      page_override.has_value()) {
    tile16 = *page_override;
    have_tile16 = true;
  } else if (tile16_id < overworld.tiles16().size()) {
    tile16 = overworld.tiles16()[tile16_id];
    have_tile16 = true;
  }
  if (!have_tile16) {
    report.verdict = FlightLandingVerdict::kUnavailable;
    report.summary =
        absl::StrFormat("Tile16 0x%03X definition unavailable on map 0x%02X",
                        tile16_id, target_map);
    return report;
  }

  std::array<uint8_t, kNumTileTypes> tile_types{};
  bool have_tile_types = false;
  if (auto resolved = overworld.GetTile8CollisionTypes(target_map);
      resolved.ok()) {
    tile_types = *resolved;
    have_tile_types = true;
  } else if (overworld.rom() == nullptr || !overworld.rom()->is_loaded()) {
    // ROM-less unit tests populate overworld.mutable_all_tiles_types() directly.
    tile_types = overworld.all_tiles_types();
    have_tile_types = true;
  }
  if (!have_tile_types) {
    report.verdict = FlightLandingVerdict::kUnavailable;
    report.summary = absl::StrFormat(
        "Tile8 collision table unavailable for map 0x%02X", target_map);
    return report;
  }

  const std::array<uint16_t, 4> quad_ids = {
      tile16.tile0_.id_, tile16.tile1_.id_, tile16.tile2_.id_,
      tile16.tile3_.id_};
  std::array<QuadrantTerrainClass, 4> classes{};
  for (size_t q = 0; q < 4; ++q) {
    const uint16_t idx = quad_ids[q] & 0x1FFu;
    const uint8_t tt = tile_types[idx];
    report.quadrant_tile_types[q] = tt;
    classes[q] = ClassifyTileTypeByte(tt);
  }

  auto count_class = [&](QuadrantTerrainClass c) {
    return static_cast<int>(std::count(classes.begin(), classes.end(), c));
  };
  const int walkable_count = count_class(QuadrantTerrainClass::kWalkable);
  const int shallow_count = count_class(QuadrantTerrainClass::kShallowWater);
  const int deep_count = count_class(QuadrantTerrainClass::kDeepWater);
  const int pit_count = count_class(QuadrantTerrainClass::kPit);
  const int solid_count = count_class(QuadrantTerrainClass::kSolid);
  const int ledge_count = count_class(QuadrantTerrainClass::kLedge);
  const int interactive_count = count_class(QuadrantTerrainClass::kInteractive);

  // Summarize the 4 quadrants using ALTTP's arrival-tile classification rules.
  if (pit_count > 0 && walkable_count == 0) {
    report.verdict = FlightLandingVerdict::kBlockedPit;
  } else if (deep_count == 4 || (deep_count > 0 && walkable_count == 0)) {
    report.verdict = FlightLandingVerdict::kBlockedDeepWater;
  } else if (shallow_count + deep_count == 4 ||
             (shallow_count > 0 && solid_count == 0 && pit_count == 0)) {
    report.verdict = FlightLandingVerdict::kShallowWater;
  } else if (walkable_count == 4) {
    report.verdict = FlightLandingVerdict::kWalkable;
  } else if (solid_count + pit_count > 0) {
    if (solid_count + pit_count >= 2 || walkable_count == 0) {
      report.verdict = pit_count > solid_count
                           ? FlightLandingVerdict::kBlockedPit
                           : FlightLandingVerdict::kBlockedSolid;
    } else {
      report.verdict = FlightLandingVerdict::kWalkable;
    }
  } else if (ledge_count > 0) {
    report.verdict = FlightLandingVerdict::kBlockedLedge;
  } else if (interactive_count > 0) {
    report.verdict = FlightLandingVerdict::kBlockedInteractive;
  } else {
    report.verdict = FlightLandingVerdict::kWalkable;
  }

  // Pick a representative TileType matching the verdict for compact UI display.
  report.primary_tile_type = report.quadrant_tile_types[0];
  for (size_t q = 0; q < 4; ++q) {
    const auto c = classes[q];
    if ((report.verdict == FlightLandingVerdict::kBlockedDeepWater &&
         c == QuadrantTerrainClass::kDeepWater) ||
        (report.verdict == FlightLandingVerdict::kBlockedPit &&
         c == QuadrantTerrainClass::kPit) ||
        (report.verdict == FlightLandingVerdict::kBlockedSolid &&
         c == QuadrantTerrainClass::kSolid) ||
        (report.verdict == FlightLandingVerdict::kBlockedLedge &&
         c == QuadrantTerrainClass::kLedge) ||
        (report.verdict == FlightLandingVerdict::kBlockedInteractive &&
         c == QuadrantTerrainClass::kInteractive) ||
        (report.verdict == FlightLandingVerdict::kShallowWater &&
         c == QuadrantTerrainClass::kShallowWater)) {
      report.primary_tile_type = report.quadrant_tile_types[q];
      break;
    }
  }

  report.summary = absl::StrFormat(
      "Map 0x%02X (%d, %d) Tile16 0x%03X TT 0x%02X: %s", target_map, local_tx,
      local_ty, tile16_id, report.primary_tile_type,
      FlightLandingVerdictName(report.verdict));
  return report;
}

FlightLandingReport ValidateSpotLanding(const Overworld& overworld,
                                        const FlightPathSpot& spot) {
  const FlightTrajectory traj = SimulateFlightTrajectory(spot);
  return ValidateLandingTile(overworld, traj.landing.x, traj.landing.y,
                             WorldForOverworldMap(spot.parent_map));
}

FlightPathSpriteSyncReport InspectFlightPathAnchorSprites(
    const Overworld& overworld, const FlightPathSpot& spot, uint8_t sprite_id) {
  FlightPathSpriteSyncReport report;
  report.sprite_id = sprite_id;
  report.target_x = (spot.home_x / kTile16Pixels) * kTile16Pixels;
  report.target_y = (spot.home_y / kTile16Pixels) * kTile16Pixels;

  const int world = WorldForOverworldMap(spot.parent_map);
  const int map_gx = std::clamp(report.target_x / 512, 0, 7);
  const int map_gy = std::clamp(report.target_y / 512, 0, 7);
  report.physical_map_id = world * kNumMapsPerWorld + map_gy * 8 + map_gx;
  report.expected_parent_map = spot.parent_map;
  if (const auto* map = overworld.overworld_map(report.physical_map_id);
      map != nullptr) {
    report.expected_parent_map = map->parent();
  }

  report.phase1 =
      MatchPhaseAnchorSprite(overworld.sprites(1), report.expected_parent_map,
                             report.target_x, report.target_y, sprite_id);
  report.phase2 =
      MatchPhaseAnchorSprite(overworld.sprites(2), report.expected_parent_map,
                             report.target_x, report.target_y, sprite_id);
  return report;
}

uint8_t FindNextAvailableSramLow(const OverworldFlightPathData& data,
                                 uint8_t preferred_start) {
  std::set<uint8_t> used;
  for (const auto& spot : data.spots) {
    used.insert(spot.sram_low);
  }
  for (int offset = 0; offset < 256; ++offset) {
    const uint8_t candidate = static_cast<uint8_t>(
        (static_cast<int>(preferred_start) + offset) & 0xFF);
    if (!used.count(candidate)) {
      return candidate;
    }
  }
  return preferred_start;
}

}  // namespace yaze::zelda3
