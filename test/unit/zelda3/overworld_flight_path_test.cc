#include "zelda3/overworld/overworld_flight_path.h"

#include <gtest/gtest.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "app/gfx/types/snes_tile.h"
#include "rom/rom.h"
#include "zelda3/overworld/overworld.h"
#include "zelda3/sprite/sprite.h"

namespace yaze::zelda3 {
namespace {

constexpr const char* kRealFourSpotJson = R"json({
  "schema_version": 1,
  "legs_per_spot": 3,
  "sram_bank": "0x7EF3",
  "spots": [
    {
      "index": 0,
      "name": "Toto Ranch",
      "parent_map": "0x00",
      "sram_low": "0x9B",
      "home_x": 576,
      "home_y": 208,
      "legs": [
        { "x_speed": 12, "y_speed": -4, "timer": 48, "drag_dir": 3 },
        { "x_speed": 24, "y_speed": 14, "timer": 128, "drag_dir": 3 },
        { "x_speed": 24, "y_speed": 14, "timer": 128, "drag_dir": 3 }
      ]
    },
    {
      "index": 1,
      "name": "Tail Pond",
      "parent_map": "0x2D",
      "sram_low": "0xC0",
      "home_x": 2976,
      "home_y": 2752,
      "legs": [
        { "x_speed": -16, "y_speed": -16, "timer": 48, "drag_dir": 2 },
        { "x_speed": -24, "y_speed": -4, "timer": 112, "drag_dir": 2 },
        { "x_speed": -8, "y_speed": -4, "timer": 80, "drag_dir": 2 }
      ]
    },
    {
      "index": 2,
      "name": "Mountainside",
      "parent_map": "0x15",
      "sram_low": "0xC1",
      "home_x": 2960,
      "home_y": 1472,
      "legs": [
        { "x_speed": -8, "y_speed": -24, "timer": 64, "drag_dir": 0 },
        { "x_speed": 0, "y_speed": -24, "timer": 128, "drag_dir": 0 },
        { "x_speed": -8, "y_speed": -20, "timer": 64, "drag_dir": 0 }
      ]
    },
    {
      "index": 3,
      "name": "Loom Beach",
      "parent_map": "0x33",
      "sram_low": "0xC2",
      "home_x": 1856,
      "home_y": 3632,
      "legs": [
        { "x_speed": 8, "y_speed": -24, "timer": 96, "drag_dir": 0 },
        { "x_speed": 8, "y_speed": -24, "timer": 128, "drag_dir": 0 },
        { "x_speed": 16, "y_speed": -24, "timer": 96, "drag_dir": 0 }
      ]
    }
  ]
})json";

struct ScopedTempDir {
  std::filesystem::path dir;
  explicit ScopedTempDir(const std::string& tag) {
    const auto stamp =
        std::chrono::steady_clock::now().time_since_epoch().count();
    dir = std::filesystem::temp_directory_path() /
          ("yaze_flight_path_test_" + tag + "_" + std::to_string(stamp));
    std::filesystem::create_directories(dir);
  }
  ~ScopedTempDir() {
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
  }
};

gfx::Tile16 MakeUniformTile16(uint16_t tile8_id) {
  const gfx::TileInfo info(tile8_id, 0, false, false, false);
  return gfx::Tile16(info, info, info, info);
}

TEST(OverworldFlightPathTest, RoundTripFourRealSpotsZeroSemanticDrift) {
  auto parsed = ParseFlightPathsJson(kRealFourSpotJson);
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  ASSERT_EQ(parsed->schema_version, 1);
  ASSERT_EQ(parsed->legs_per_spot, 3);
  ASSERT_EQ(parsed->sram_bank, 0x7EF3);
  ASSERT_EQ(parsed->spots.size(), 4u);

  EXPECT_EQ(parsed->spots[0].name, "Toto Ranch");
  EXPECT_EQ(parsed->spots[0].parent_map, 0x00);
  EXPECT_EQ(parsed->spots[0].sram_low, 0x9B);
  EXPECT_EQ(parsed->spots[0].home_x, 576);
  EXPECT_EQ(parsed->spots[0].home_y, 208);

  EXPECT_EQ(parsed->spots[3].name, "Loom Beach");
  EXPECT_EQ(parsed->spots[3].parent_map, 0x33);
  EXPECT_EQ(parsed->spots[3].sram_low, 0xC2);

  ScopedTempDir temp("roundtrip");
  const auto out_path = temp.dir / "Data" / "overworld" / "flight_spots.json";
  ASSERT_TRUE(SaveFlightPathsToFile(out_path, *parsed).ok());

  auto reloaded = LoadFlightPathsFromFile(out_path);
  ASSERT_TRUE(reloaded.ok()) << reloaded.status();
  EXPECT_EQ(*reloaded, *parsed);

  // Confirm serialized text preserves canonical hex formatting and fields.
  auto serialized = SerializeFlightPathsJson(*reloaded);
  ASSERT_TRUE(serialized.ok());
  EXPECT_NE(serialized->find("\"sram_bank\": \"0x7EF3\""), std::string::npos);
  EXPECT_NE(serialized->find("\"parent_map\": \"0x2D\""), std::string::npos);
  EXPECT_NE(serialized->find("\"sram_low\": \"0x9B\""), std::string::npos);
}

TEST(OverworldFlightPathTest, AcceptsDollarHexAndRejectsInvalidInputs) {
  const char* kDollarHexJson = R"json({
    "schema_version": 1,
    "legs_per_spot": 3,
    "sram_bank": "$7EF3",
    "spots": [
      {
        "index": 0,
        "name": "Dollar Hex Spot",
        "parent_map": "$2D",
        "sram_low": "$C0",
        "home_x": "$0240",
        "home_y": 208,
        "legs": [
          { "x_speed": 0, "y_speed": 0, "timer": 0, "drag_dir": 0 },
          { "x_speed": 127, "y_speed": -128, "timer": 255, "drag_dir": 3 },
          { "x_speed": 0, "y_speed": 0, "timer": 0, "drag_dir": 1 }
        ]
      }
    ]
  })json";
  auto ok_data = ParseFlightPathsJson(kDollarHexJson);
  ASSERT_TRUE(ok_data.ok()) << ok_data.status();
  EXPECT_EQ(ok_data->spots[0].parent_map, 0x2D);
  EXPECT_EQ(ok_data->spots[0].sram_low, 0xC0);
  EXPECT_EQ(ok_data->spots[0].home_x, 0x0240);

  // Duplicate sram_low must be rejected.
  OverworldFlightPathData dup = *ok_data;
  FlightPathSpot second = dup.spots[0];
  second.index = 1;
  dup.spots.push_back(second);
  EXPECT_FALSE(ValidateFlightPathData(dup).ok());

  // Out-of-range parent_map (> 0xBF) must be rejected.
  OverworldFlightPathData bad_map = *ok_data;
  bad_map.spots[0].parent_map = 0xC0;
  EXPECT_FALSE(ValidateFlightPathData(bad_map).ok());

  // Out-of-range home coord (> 4095) must be rejected.
  OverworldFlightPathData bad_home = *ok_data;
  bad_home.spots[0].home_x = 4096;
  EXPECT_FALSE(ValidateFlightPathData(bad_home).ok());

  // Out-of-range drag_dir (> 3) must be rejected.
  OverworldFlightPathData bad_dir = *ok_data;
  bad_dir.spots[0].legs[0].drag_dir = 4;
  EXPECT_FALSE(ValidateFlightPathData(bad_dir).ok());

  // Out-of-range x_speed (128) in JSON must be rejected.
  const char* kBadSpeedJson = R"json({
    "schema_version": 1,
    "legs_per_spot": 3,
    "spots": [{
      "index": 0, "name": "Bad", "parent_map": "0x00", "sram_low": "0x9B",
      "home_x": 0, "home_y": 0,
      "legs": [
        { "x_speed": 128, "y_speed": 0, "timer": 10, "drag_dir": 0 },
        { "x_speed": 0, "y_speed": 0, "timer": 0, "drag_dir": 0 },
        { "x_speed": 0, "y_speed": 0, "timer": 0, "drag_dir": 0 }
      ]
    }]
  })json";
  EXPECT_FALSE(ParseFlightPathsJson(kBadSpeedJson).ok());

  // Boolean for timer in JSON must be rejected.
  const char* kBoolTimerJson = R"json({
    "schema_version": 1,
    "legs_per_spot": 3,
    "spots": [{
      "index": 0, "name": "Bad", "parent_map": "0x00", "sram_low": "0x9B",
      "home_x": 0, "home_y": 0,
      "legs": [
        { "x_speed": 0, "y_speed": 0, "timer": true, "drag_dir": 0 },
        { "x_speed": 0, "y_speed": 0, "timer": 0, "drag_dir": 0 },
        { "x_speed": 0, "y_speed": 0, "timer": 0, "drag_dir": 0 }
      ]
    }]
  })json";
  EXPECT_FALSE(ParseFlightPathsJson(kBoolTimerJson).ok());
}

TEST(OverworldFlightPathTest,
     SimulateTrajectoryMatches65816ForAllFourRealSpots) {
  auto parsed = ParseFlightPathsJson(kRealFourSpotJson);
  ASSERT_TRUE(parsed.ok()) << parsed.status();

  // Spot 0: Toto Ranch (576,208) -> (996,420) [+420, +212], 304 frames
  {
    const auto t = SimulateFlightTrajectory(parsed->spots[0]);
    ASSERT_EQ(t.waypoints.size(), 4u);
    EXPECT_EQ(t.waypoints[0], (FlightPoint{576, 208}));
    EXPECT_EQ(t.waypoints[1], (FlightPoint{612, 196}));
    EXPECT_EQ(t.waypoints[2], (FlightPoint{804, 308}));
    EXPECT_EQ(t.waypoints[3], (FlightPoint{996, 420}));
    EXPECT_EQ(t.landing, (FlightPoint{996, 420}));
    EXPECT_EQ(t.total_dx, 420);
    EXPECT_EQ(t.total_dy, 212);
    EXPECT_EQ(t.total_frames, 304);
    EXPECT_FALSE(t.has_zero_timer_velocity_quirk);
  }

  // Spot 1: Tail Pond (2976,2752) -> (2720,2656) [-256, -96], 240 frames
  {
    const auto t = SimulateFlightTrajectory(parsed->spots[1]);
    ASSERT_EQ(t.waypoints.size(), 4u);
    EXPECT_EQ(t.waypoints[1], (FlightPoint{2928, 2704}));
    EXPECT_EQ(t.waypoints[2], (FlightPoint{2760, 2676}));
    EXPECT_EQ(t.landing, (FlightPoint{2720, 2656}));
    EXPECT_EQ(t.total_dx, -256);
    EXPECT_EQ(t.total_dy, -96);
    EXPECT_EQ(t.total_frames, 240);
  }

  // Spot 2: Mountainside (2960,1472) -> (2896,1104) [-64, -368], 256 frames
  {
    const auto t = SimulateFlightTrajectory(parsed->spots[2]);
    ASSERT_EQ(t.waypoints.size(), 4u);
    EXPECT_EQ(t.waypoints[1], (FlightPoint{2928, 1376}));
    EXPECT_EQ(t.waypoints[2], (FlightPoint{2928, 1184}));
    EXPECT_EQ(t.landing, (FlightPoint{2896, 1104}));
    EXPECT_EQ(t.total_dx, -64);
    EXPECT_EQ(t.total_dy, -368);
    EXPECT_EQ(t.total_frames, 256);
  }

  // Spot 3: Loom Beach (1856,3632) -> (2064,3152) [+208, -480], 320 frames
  {
    const auto t = SimulateFlightTrajectory(parsed->spots[3]);
    ASSERT_EQ(t.waypoints.size(), 4u);
    EXPECT_EQ(t.waypoints[1], (FlightPoint{1904, 3488}));
    EXPECT_EQ(t.waypoints[2], (FlightPoint{1968, 3296}));
    EXPECT_EQ(t.landing, (FlightPoint{2064, 3152}));
    EXPECT_EQ(t.total_dx, 208);
    EXPECT_EQ(t.total_dy, -480);
    EXPECT_EQ(t.total_frames, 320);
  }
}

TEST(OverworldFlightPathTest,
     SimulateSubpixelCarryAcrossLegsAndNegativeVelocities) {
  // Verify SprXRound/SprYRound carry continuously across legs just like
  // MagicBean_DragPlayer (cleared only in MagicBean_Finished).
  FlightPathSpot spot;
  spot.home_x = 100;
  spot.home_y = 200;
  spot.legs = {
      // 5 * 3 = 15 subpixels (0 px, round = 0xF0); y: 3 * -4 = -12 subpixels
      // (-1 px, round = 0x40)
      FlightPathLeg{.x_speed = 3, .y_speed = -4, .timer = 5, .drag_dir = 3},
      // +1 subpixel X -> 16/16 = +1 px (round 0x00);
      // Y: +1 * -4 -> -16/16 = -1 px (round 0x00)? Wait: 5*-4 = -20 -> -2 px,
      // round = 0xC0; +1 * -4 = -24 -> -2 px, round = 0x80.
      FlightPathLeg{.x_speed = 1, .y_speed = -4, .timer = 1, .drag_dir = 3},
      // Zero timer with non-zero velocity sets the 65816 quirk flag.
      FlightPathLeg{.x_speed = 8, .y_speed = 0, .timer = 0, .drag_dir = 3},
  };

  const auto traj = SimulateFlightTrajectory(spot);
  ASSERT_EQ(traj.leg_traces.size(), 3u);
  EXPECT_EQ(traj.leg_traces[0].end, (FlightPoint{100, 198}));
  EXPECT_EQ(traj.leg_traces[0].end_x_round, 0xF0);
  EXPECT_EQ(traj.leg_traces[0].end_y_round, 0xC0);

  // Carry-over from leg 0 into leg 1 ticks X from 100 to 101!
  EXPECT_EQ(traj.leg_traces[1].end, (FlightPoint{101, 198}));
  EXPECT_EQ(traj.leg_traces[1].end_x_round, 0x00);
  EXPECT_EQ(traj.leg_traces[1].end_y_round, 0x80);
  EXPECT_TRUE(traj.has_zero_timer_velocity_quirk);
}

TEST(OverworldFlightPathTest, FitLegsToWaypointsInverseAccuracy) {
  auto parsed = ParseFlightPathsJson(kRealFourSpotJson);
  ASSERT_TRUE(parsed.ok());

  // 1. All 4 real spot trajectories inverse-fit with 0-pixel error and exact
  // drag_dir parity.
  for (const auto& spot : parsed->spots) {
    const auto orig = SimulateFlightTrajectory(spot);
    std::vector<FlightPoint> targets(orig.waypoints.begin() + 1,
                                     orig.waypoints.end());
    auto fitted_legs = FitLegsToWaypoints(spot.home_x, spot.home_y, targets, 3);
    ASSERT_EQ(fitted_legs.size(), 3u);

    FlightPathSpot rebuilt = spot;
    rebuilt.legs = fitted_legs;
    const auto sim = SimulateFlightTrajectory(rebuilt);
    for (size_t k = 0; k < targets.size(); ++k) {
      EXPECT_EQ(sim.waypoints[k + 1], targets[k])
          << "Spot " << spot.name << " leg " << k;
      EXPECT_EQ(fitted_legs[k].drag_dir, spot.legs[k].drag_dir)
          << "Spot " << spot.name << " leg " << k;
    }
  }

  // 2. Arbitrary non-aligned diagonal drag waypoints hit target pixels cleanly.
  const std::vector<FlightPoint> arbitrary = {
      {643, 171}, {789, 255}, {912, 333}};
  auto fitted = FitLegsToWaypoints(576, 208, arbitrary, 3);
  ASSERT_EQ(fitted.size(), 3u);
  FlightPathSpot custom;
  custom.home_x = 576;
  custom.home_y = 208;
  custom.legs = fitted;
  const auto sim = SimulateFlightTrajectory(custom);
  for (size_t k = 0; k < arbitrary.size(); ++k) {
    EXPECT_LE(std::abs(sim.waypoints[k + 1].x - arbitrary[k].x), 1);
    EXPECT_LE(std::abs(sim.waypoints[k + 1].y - arbitrary[k].y), 1);
  }
  EXPECT_EQ(sim.landing, arbitrary.back());

  // 3. Single target waypoint resamples cleanly into 3 legs ending at target.
  const std::vector<FlightPoint> single = {{1000, 500}};
  auto split = FitLegsToWaypoints(400, 200, single, 3);
  ASSERT_EQ(split.size(), 3u);
  FlightPathSpot split_spot;
  split_spot.home_x = 400;
  split_spot.home_y = 200;
  split_spot.legs = split;
  EXPECT_EQ(SimulateFlightTrajectory(split_spot).landing, single.back());
}

TEST(OverworldFlightPathTest, ValidateLandingTileClassifiesTerrainCorrectly) {
  Rom rom;
  Overworld overworld(&rom);
  auto& tiles = *overworld.mutable_map_tiles();
  tiles.light_world.assign(256, std::vector<uint16_t>(256, 0));
  tiles.dark_world = tiles.light_world;
  tiles.special_world = tiles.light_world;

  auto& tile16s = *overworld.mutable_tiles16();
  tile16s.resize(16);
  tile16s[0] = MakeUniformTile16(0);  // Walkable floor ($00)
  tile16s[1] = MakeUniformTile16(1);  // Solid cliff ($01)
  tile16s[2] = MakeUniformTile16(2);  // Deep water ($08)
  tile16s[3] = MakeUniformTile16(3);  // Shallow water ($09)
  tile16s[4] = MakeUniformTile16(4);  // Pit ($20)
  tile16s[5] = MakeUniformTile16(5);  // North ledge ($28)
  tile16s[6] = MakeUniformTile16(6);  // Bush interactive ($50)

  auto& types = *overworld.mutable_all_tiles_types();
  types.fill(0x00);
  types[0] = 0x00;
  types[1] = 0x01;
  types[2] = 0x08;
  types[3] = 0x09;
  types[4] = 0x20;
  types[5] = 0x28;
  types[6] = 0x50;

  // Map 0x01 starts at world tile X=32, Y=0 (world px 512, 0).
  tiles.light_world[34][5] = 0;  // (544, 80) -> Walkable
  tiles.light_world[35][5] = 1;  // (560, 80) -> Solid
  tiles.light_world[36][5] = 2;  // (576, 80) -> Deep Water
  tiles.light_world[37][5] = 3;  // (592, 80) -> Shallow Water
  tiles.light_world[38][5] = 4;  // (608, 80) -> Pit
  tiles.light_world[39][5] = 5;  // (624, 80) -> Ledge
  tiles.light_world[40][5] = 6;  // (640, 80) -> Interactive bush

  const auto walkable = ValidateLandingTile(overworld, 544, 80, 0);
  EXPECT_EQ(walkable.verdict, FlightLandingVerdict::kWalkable);
  EXPECT_TRUE(walkable.IsSafeLanding());
  EXPECT_EQ(walkable.target_map_id, 0x01);
  EXPECT_EQ(walkable.local_tile_x, 2);
  EXPECT_EQ(walkable.local_tile_y, 5);
  EXPECT_EQ(walkable.tile16_id, 0);

  const auto solid = ValidateLandingTile(overworld, 560, 80, 0);
  EXPECT_EQ(solid.verdict, FlightLandingVerdict::kBlockedSolid);
  EXPECT_FALSE(solid.IsSafeLanding());
  EXPECT_EQ(solid.tile16_id, 1);

  const auto deep_water = ValidateLandingTile(overworld, 576, 80, 0);
  EXPECT_EQ(deep_water.verdict, FlightLandingVerdict::kBlockedDeepWater);
  EXPECT_FALSE(deep_water.IsSafeLanding());

  const auto shallow = ValidateLandingTile(overworld, 592, 80, 0);
  EXPECT_EQ(shallow.verdict, FlightLandingVerdict::kShallowWater);
  EXPECT_TRUE(shallow.IsSafeLanding());

  const auto pit = ValidateLandingTile(overworld, 608, 80, 0);
  EXPECT_EQ(pit.verdict, FlightLandingVerdict::kBlockedPit);
  EXPECT_FALSE(pit.IsSafeLanding());

  const auto ledge = ValidateLandingTile(overworld, 624, 80, 0);
  EXPECT_EQ(ledge.verdict, FlightLandingVerdict::kBlockedLedge);
  EXPECT_FALSE(ledge.IsSafeLanding());

  const auto bush = ValidateLandingTile(overworld, 640, 80, 0);
  EXPECT_EQ(bush.verdict, FlightLandingVerdict::kBlockedInteractive);
  EXPECT_FALSE(bush.IsSafeLanding());

  const auto oob_neg = ValidateLandingTile(overworld, -16, 80, 0);
  EXPECT_EQ(oob_neg.verdict, FlightLandingVerdict::kOutOfBounds);
  EXPECT_FALSE(oob_neg.IsSafeLanding());

  const auto oob_hi = ValidateLandingTile(overworld, 4096, 80, 0);
  EXPECT_EQ(oob_hi.verdict, FlightLandingVerdict::kOutOfBounds);
  EXPECT_FALSE(oob_hi.IsSafeLanding());
}

TEST(OverworldFlightPathTest, InspectAnchorSpritesDetectsPhase1And2Parity) {
  Rom rom;
  Overworld overworld(&rom);
  FlightPathSpot spot;
  spot.index = 0;
  spot.name = "Toto Ranch";
  spot.parent_map = 0x00;
  spot.home_x = 576;
  spot.home_y = 208;

  // Initially missing in both P1 and P2.
  auto missing = InspectFlightPathAnchorSprites(overworld, spot);
  EXPECT_FALSE(missing.phase1.present);
  EXPECT_FALSE(missing.phase2.present);
  EXPECT_FALSE(missing.BothPresent());
  EXPECT_FALSE(missing.BothAligned());

  // Add aligned Sprite $07 on P1, offset Sprite $07 (+16, 0) on P2.
  const std::vector<uint8_t> empty_gfx;
  overworld.mutable_sprites(1)->emplace_back(empty_gfx, 0x00, 0x07, 36, 13, 576,
                                             208);
  overworld.mutable_sprites(2)->emplace_back(empty_gfx, 0x00, 0x07, 37, 13, 592,
                                             208);

  auto mixed = InspectFlightPathAnchorSprites(overworld, spot);
  EXPECT_TRUE(mixed.BothPresent());
  EXPECT_FALSE(mixed.BothAligned());
  EXPECT_TRUE(mixed.phase1.exact_aligned);
  EXPECT_FALSE(mixed.phase2.exact_aligned);
  EXPECT_EQ(mixed.phase2.delta_x, 16);
  EXPECT_EQ(mixed.phase2.delta_y, 0);
}

}  // namespace
}  // namespace yaze::zelda3
