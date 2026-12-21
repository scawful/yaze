#include "zelda3/overworld/overworld_area_split.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include "absl/strings/match.h"
#include "rom/rom.h"
#include "zelda3/overworld/overworld.h"
#include "zelda3/overworld/overworld_geometry.h"

namespace yaze::zelda3 {
namespace {

using Geometry = std::vector<OverworldAreaGeometry>;

// The 192-screen allocation of the saved project the split was requested for:
// every multi-screen area by owner, all other screens small.
Geometry SavedAllocation() {
  Geometry maps;
  for (int id = 0; id < 192; ++id)
    maps.push_back({id, AreaSizeEnum::SmallArea, 0});
  for (int parent : {0x00, 0x0B, 0x18, 0x1E, 0x23, 0x33, 0x36, 0x40, 0x4B, 0x58,
                     0x5E, 0x63, 0x70, 0x73, 0x76, 0x81, 0xA6, 0xB0, 0xB3}) {
    const std::array<int, 4> offsets = {0, 1, 8, 9};
    for (int quadrant = 0; quadrant < 4; ++quadrant)
      maps[parent + offsets[quadrant]] = {parent, AreaSizeEnum::LargeArea,
                                          quadrant};
  }
  for (int parent : {0x30, 0x38, 0x84, 0xA0, 0xA8, 0xBE}) {
    maps[parent] = {parent, AreaSizeEnum::WideArea, 0};
    maps[parent + 1] = {parent, AreaSizeEnum::WideArea, 1};
  }
  for (int parent : {0x83, 0x90, 0xAD, 0xB2}) {
    maps[parent] = {parent, AreaSizeEnum::TallArea, 0};
    maps[parent + 8] = {parent, AreaSizeEnum::TallArea, 2};
  }
  return maps;
}

struct RowChange {
  int parent_before;
  int parent_after;
  // Directory table number to {before, after}.
  std::map<int, std::pair<int, int>> words;
  bool operator==(const RowChange&) const = default;
};

TEST(OverworldAreaSplitGeometryTest, SavedLargeAreaChangesExactlyFiveRows) {
  const Geometry before = SavedAllocation();
  const auto split = SplitLargeAreaIntoWides(before, 0x76);
  ASSERT_TRUE(split.ok()) << split.status();
  const Geometry& after = *split;
  ASSERT_EQ(after.size(), 192u);
  EXPECT_EQ(after[0x76],
            (OverworldAreaGeometry{0x76, AreaSizeEnum::WideArea, 0}));
  EXPECT_EQ(after[0x77],
            (OverworldAreaGeometry{0x76, AreaSizeEnum::WideArea, 1}));
  EXPECT_EQ(after[0x7E],
            (OverworldAreaGeometry{0x7E, AreaSizeEnum::WideArea, 0}));
  EXPECT_EQ(after[0x7F],
            (OverworldAreaGeometry{0x7E, AreaSizeEnum::WideArea, 1}));
  for (int id = 0; id < 192; ++id) {
    if (id == 0x76 || id == 0x77 || id == 0x7E || id == 0x7F)
      continue;
    EXPECT_EQ(after[id], before[id]) << "map " << id;
  }

  const auto rows_before = PlanExpandedOverworldGeometry(before);
  const auto rows_after = PlanExpandedOverworldGeometry(after);
  ASSERT_TRUE(rows_before.ok()) << rows_before.status();
  ASSERT_TRUE(rows_after.ok()) << rows_after.status();
  std::map<int, RowChange> changes;
  for (int id = 0; id < 192; ++id) {
    const auto& was = (*rows_before)[id];
    const auto& now = (*rows_after)[id];
    if (was == now)
      continue;
    RowChange change{was.parent, now.parent, {}};
    for (int word = 0; word < 8; ++word)
      if (was.words[word] != now.words[word])
        change.words[word + 8] = {was.words[word], now.words[word]};
    changes[id] = change;
  }
  // The underwater neighbor $7D keeps its owner and only its east edge moves.
  const std::map<int, RowChange> expected = {
      {0x76, {0x76, 0x76, {{11, {0x2000, 0x1000}}}}},
      {0x77, {0x76, 0x76, {{11, {0x2040, 0x1000}}}}},
      {0x7D, {0x7D, 0x7D, {{9, {0xF040, 0x0040}}}}},
      {0x7E,
       {0x76,
        0x7E,
        {{8, {0x1060, 0x0060}},
         {9, {0x1080, 0x0080}},
         {11, {0x2000, 0x1000}},
         {12, {0x0C00, 0x0E00}},
         {14, {0x0B20, 0x0D20}}}}},
      {0x7F,
       {0x76,
        0x7E,
        {{8, {0x1060, 0x0060}},
         {9, {0x1080, 0x0080}},
         {10, {0x1840, 0x1800}},
         {11, {0x2040, 0x1040}},
         {12, {0x0C00, 0x0E00}},
         {14, {0x0B20, 0x0D20}}}}},
  };
  EXPECT_EQ(changes, expected);
  EXPECT_EQ((*rows_after)[0x6F], (*rows_before)[0x6F]);
}

TEST(OverworldAreaSplitGeometryTest, RejectsHalfSplitsAndNonOwners) {
  const Geometry saved = SavedAllocation();
  // A child, a wide owner, a small screen and a tall owner are not large
  // owners.
  for (int map : {0x77, 0x7E, 0x7F, 0x30, 0x7D, 0x90}) {
    const auto split = SplitLargeAreaIntoWides(saved, map);
    EXPECT_FALSE(split.ok()) << "map " << map;
  }
  // Only the lower half regrouped: the remaining upper half is not an area.
  Geometry half = saved;
  half[0x7E] = {0x7E, AreaSizeEnum::WideArea, 0};
  half[0x7F] = {0x7E, AreaSizeEnum::WideArea, 1};
  EXPECT_FALSE(PlanExpandedOverworldGeometry(half).ok());
  EXPECT_FALSE(SplitLargeAreaIntoWides(half, 0x76).ok());
  // One member already released.
  Geometry partial = saved;
  partial[0x7F] = {0x7F, AreaSizeEnum::SmallArea, 0};
  EXPECT_FALSE(SplitLargeAreaIntoWides(partial, 0x76).ok());
}

TEST(OverworldAreaSplitGeometryTest, RejectsEdgesRangeAndForeignClaims) {
  const Geometry saved = SavedAllocation();
  for (int map : {-1, 192, 0x07, 0x3F, 0xBF, 0xB8})
    EXPECT_FALSE(SplitLargeAreaIntoWides(saved, map).ok()) << "map " << map;
  // A screen outside the footprint that names the same owner is an alias.
  Geometry alias = saved;
  alias[0x75] = {0x76, AreaSizeEnum::LargeArea, 0};
  EXPECT_FALSE(SplitLargeAreaIntoWides(alias, 0x76).ok());
  // Splitting twice is refused: the first result has no large area left.
  const auto once = SplitLargeAreaIntoWides(saved, 0x76);
  ASSERT_TRUE(once.ok()) << once.status();
  EXPECT_FALSE(SplitLargeAreaIntoWides(*once, 0x76).ok());
  EXPECT_FALSE(SplitLargeAreaIntoWides(*once, 0x7E).ok());
}

// Model tests need a native-layout ROM that has a complete large area. Set
// YAZE_TEST_ROM_OOS to a private copy; YAZE_TEST_SPLIT_AREA picks
// the owner (hex, default 76).
struct NativeModel {
  Rom rom;
  std::unique_ptr<Overworld> overworld;
  int parent = 0x76;
};

std::unique_ptr<NativeModel> LoadNativeModel() {
  const char* path = std::getenv("YAZE_TEST_ROM_OOS");
  if (!path || !std::filesystem::exists(path))
    return nullptr;
  std::ifstream input(path, std::ios::binary);
  const std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(input)), {});
  auto model = std::make_unique<NativeModel>();
  Rom::LoadOptions options;
  options.load_resource_labels = false;
  if (!model->rom.LoadFromData(bytes, options).ok())
    return nullptr;
  model->rom.EnableExperimentalPageTile16();
  model->overworld = std::make_unique<Overworld>(&model->rom);
  if (!model->overworld->Load(&model->rom).ok())
    return nullptr;
  if (const char* area = std::getenv("YAZE_TEST_SPLIT_AREA"))
    model->parent = static_cast<int>(std::strtol(area, nullptr, 16));
  const auto areas = model->overworld->CaptureNativeAreaSnapshot();
  if (!areas.ok() ||
      !SplitLargeAreaIntoWides(areas->geometry, model->parent).ok())
    return nullptr;
  return model;
}

#define LOAD_NATIVE_MODEL_OR_SKIP(model)                   \
  auto model = LoadNativeModel();                          \
  if (!model)                                              \
  GTEST_SKIP() << "Set YAZE_TEST_ROM_OOS to a native ROM " \
                  "with a complete large area"

// Every stored value the split may touch, for exact before/after comparison.
struct ModelState {
  OverworldAreaSnapshot areas;
  std::vector<std::array<int, 5>> entrances;
  std::vector<std::array<int, 5>> holes;
  std::vector<std::array<int, 12>> returns;
  bool operator==(const ModelState&) const = default;
};

ModelState Capture(Overworld& overworld) {
  ModelState state;
  auto areas = overworld.CaptureNativeAreaSnapshot();
  EXPECT_TRUE(areas.ok()) << areas.status();
  if (areas.ok())
    state.areas = *areas;
  auto entrance_rows = [](const std::vector<OverworldEntrance>& list) {
    std::vector<std::array<int, 5>> rows;
    for (const auto& e : list)
      rows.push_back({e.map_id_, e.map_pos_, e.entrance_id_, e.x_, e.y_});
    return rows;
  };
  state.entrances = entrance_rows(overworld.entrances());
  state.holes = entrance_rows(overworld.holes());
  for (const auto& e : *overworld.mutable_exits())
    state.returns.push_back({e.room_id_, e.map_id_, e.map_pos_, e.x_scroll_,
                             e.y_scroll_, e.x_camera_, e.y_camera_, e.x_player_,
                             e.y_player_, e.x_, e.y_, e.is_automatic_});
  return state;
}

TEST(OverworldAreaSplitModelTest, KeepsEndpointsInPlaceAndReframesReturns) {
  LOAD_NATIVE_MODEL_OR_SKIP(model);
  auto& overworld = *model->overworld;
  const int parent = model->parent;
  const ModelState before = Capture(overworld);
  const auto split = overworld.SplitNativeLargeAreaIntoWides(parent, true);
  ASSERT_TRUE(split.ok()) << split.status();
  EXPECT_EQ(split->north, parent);
  EXPECT_EQ(split->south, parent + 8);
  const ModelState after = Capture(overworld);
  EXPECT_EQ(after.areas, split->after);
  EXPECT_EQ(before.areas, split->before);

  // Only the four members regroup. The neighbors keep owner, size and pages.
  for (size_t id = 0; id < before.areas.geometry.size(); ++id) {
    const int map = static_cast<int>(id);
    if (map == parent || map == parent + 1 || map == parent + 8 ||
        map == parent + 9)
      continue;
    EXPECT_EQ(after.areas.geometry[id], before.areas.geometry[id]) << map;
    EXPECT_EQ(after.areas.profiles[id], before.areas.profiles[id]) << map;
  }
  EXPECT_EQ(after.areas.pages, before.areas.pages);
  // The south owner shows the terrain and plays the music it did as a child.
  // Its sprite sets may fall back to its own stored slots, and every such
  // difference is reported.
  const auto* north_map = overworld.overworld_map(parent);
  const auto* south_map = overworld.overworld_map(parent + 8);
  EXPECT_EQ(south_map->area_graphics(), north_map->area_graphics());
  EXPECT_EQ(south_map->area_palette(), north_map->area_palette());
  for (int phase = 0; phase < 4; ++phase)
    EXPECT_EQ(south_map->area_music(phase), north_map->area_music(phase));
  using Field = OverworldAreaSplitAppearance::Field;
  for (int phase = 0; phase < 3; ++phase) {
    EXPECT_EQ(north_map->sprite_graphics(phase),
              before.areas.profiles[parent].sprite_graphics[phase]);
    for (Field field : {Field::kSpriteGraphics, Field::kSpritePalette}) {
      const bool graphics = field == Field::kSpriteGraphics;
      const int shown = graphics ? north_map->sprite_graphics(phase)
                                 : north_map->sprite_palette(phase);
      const int now = graphics ? south_map->sprite_graphics(phase)
                               : south_map->sprite_palette(phase);
      const auto reported = std::find_if(
          split->appearance.begin(), split->appearance.end(),
          [&](const auto& c) { return c.field == field && c.phase == phase; });
      if (shown == now) {
        EXPECT_EQ(reported, split->appearance.end()) << phase;
      } else {
        ASSERT_NE(reported, split->appearance.end()) << phase;
        EXPECT_EQ(reported->before, shown);
        EXPECT_EQ(reported->after, now);
      }
    }
  }

  const int top = (parent % 64) / 8 * 512;
  const int left = (parent % 8) * 512;
  for (const auto& endpoint : split->endpoints) {
    SCOPED_TRACE(testing::Message()
                 << "endpoint row " << endpoint.row << " id " << endpoint.id);
    const bool north = endpoint.world_y < top + 512;
    const int owner = north ? parent : parent + 8;
    const int area_top = north ? top : top + 512;
    EXPECT_EQ(endpoint.before.map, parent);
    EXPECT_EQ(endpoint.after.map, owner);
    if (endpoint.kind != OverworldAreaSplitEndpoint::Kind::kReturn) {
      const int x = (endpoint.world_x - left) / 16;
      const int y = (endpoint.world_y - area_top) / 16;
      EXPECT_EQ(endpoint.after.position, ((y << 6) | x) << 1);
      if (north)
        EXPECT_EQ(endpoint.after, endpoint.before);
      continue;
    }
    // Automatic wide framing from the unchanged landing position.
    EXPECT_EQ(endpoint.after.x_scroll, endpoint.before.x_scroll);
    EXPECT_EQ(endpoint.after.x_camera, endpoint.before.x_camera);
    EXPECT_EQ(endpoint.after.y_scroll,
              std::clamp(endpoint.world_y - 80, area_top, area_top + 256 + 32));
    EXPECT_EQ(endpoint.after.y_camera,
              std::clamp(endpoint.world_y + 31, area_top + 111,
                         area_top + 143 + 256));
    EXPECT_EQ(endpoint.after.position,
              (((endpoint.after.y_scroll - area_top) & 0xFFF0) << 3) |
                  (((endpoint.after.x_scroll - left) & 0xFFF0) >> 3));
  }
  // World positions and row identity never move.
  ASSERT_EQ(after.returns.size(), before.returns.size());
  for (size_t row = 0; row < before.returns.size(); ++row) {
    EXPECT_EQ(after.returns[row][0], before.returns[row][0]) << row;
    for (int field = 7; field < 12; ++field)
      EXPECT_EQ(after.returns[row][field], before.returns[row][field]) << row;
  }
  ASSERT_EQ(after.entrances.size(), before.entrances.size());
  for (size_t row = 0; row < before.entrances.size(); ++row)
    for (int field = 2; field < 5; ++field)
      EXPECT_EQ(after.entrances[row][field], before.entrances[row][field])
          << row;

  // Sprites and items below the seam move to the south owner and keep their
  // world position and authoring identity. Nothing else moves.
  std::set<std::tuple<int, size_t>> moved;
  for (const auto& actor : split->actors) {
    EXPECT_EQ(actor.before.owner, parent);
    EXPECT_EQ(actor.after.owner, parent + 8);
    EXPECT_EQ(actor.after.x, actor.before.x);
    EXPECT_EQ(actor.after.y + 32, actor.before.y);
    EXPECT_EQ(actor.after.placement_id, actor.before.placement_id);
    moved.emplace(actor.phase, actor.row);
  }
  for (int phase = 0; phase < 3; ++phase)
    for (size_t row = 0; row < before.areas.sprites[phase].size(); ++row) {
      const auto& was = before.areas.sprites[phase][row];
      const auto& now = after.areas.sprites[phase][row];
      if (was.owner == parent && was.y >= 32) {
        EXPECT_EQ(now.owner, parent + 8) << phase << ":" << row;
        EXPECT_EQ(now.placement_id, was.placement_id) << phase << ":" << row;
      } else {
        EXPECT_EQ(now, was) << phase << ":" << row;
      }
    }
  for (const auto& item : split->items) {
    EXPECT_EQ(item.before.owner, parent);
    EXPECT_EQ(item.after.owner, parent + 8);
    EXPECT_EQ(item.after.x, item.before.x);
    EXPECT_EQ(item.after.y + 32, item.before.y);
  }
}

// The exact values of the saved beach area this operation was requested for.
// They hold on that private ROM only, so the test skips anywhere else.
TEST(OverworldAreaSplitModelTest, SavedBeachRegression) {
  LOAD_NATIVE_MODEL_OR_SKIP(model);
  auto& overworld = *model->overworld;
  const auto& exits = *overworld.mutable_exits();
  const auto beach_return =
      std::find_if(exits.begin(), exits.end(), [](const OverworldExit& e) {
        return !e.deleted_ && e.room_id_ == 0x117 && e.map_id_ == 0x76 &&
               e.x_ == 3760 && e.y_ == 3488;
      });
  if (model->parent != 0x76 || beach_return == exits.end())
    GTEST_SKIP() << "Not the saved beach ROM";
  // $7E stores sprite graphics set $1A where the beach draws with $16, and
  // four phase-2 sprites move there: refused until that is accepted.
  const ModelState untouched = Capture(overworld);
  const auto refused = overworld.SplitNativeLargeAreaIntoWides(0x76);
  ASSERT_FALSE(refused.ok());
  EXPECT_TRUE(absl::StrContains(refused.status().message(), "sprite graphics"))
      << refused.status();
  EXPECT_EQ(Capture(overworld), untouched);
  const auto split = overworld.SplitNativeLargeAreaIntoWides(0x76, true);
  ASSERT_TRUE(split.ok()) << split.status();
  const auto sprite_set = std::find_if(
      split->appearance.begin(), split->appearance.end(), [](const auto& c) {
        return c.field ==
                   OverworldAreaSplitAppearance::Field::kSpriteGraphics &&
               c.phase == 2;
      });
  ASSERT_NE(sprite_set, split->appearance.end());
  EXPECT_EQ(sprite_set->before, 0x16);
  EXPECT_EQ(sprite_set->after, 0x1A);
  EXPECT_EQ(sprite_set->moved_sprites, 4);
  EXPECT_EQ(overworld.overworld_map(0x7E)->area_music(0), 0x09);
  using Kind = OverworldAreaSplitEndpoint::Kind;
  auto find = [&](Kind kind, int id) {
    return std::find_if(
        split->endpoints.begin(), split->endpoints.end(),
        [&](const auto& e) { return e.kind == kind && e.id == id; });
  };
  const auto back = find(Kind::kReturn, 0x117);
  ASSERT_NE(back, split->endpoints.end());
  EXPECT_EQ(back->before.y_scroll, 3408);
  EXPECT_EQ(back->before.y_camera, 3519);
  EXPECT_EQ(back->before.position, 0x0AC6);
  EXPECT_EQ(back->after.map, 0x76);
  EXPECT_EQ(back->after.y_scroll, 3360);
  EXPECT_EQ(back->after.y_camera, 3471);
  EXPECT_EQ(back->after.position, 0x0946);
  EXPECT_EQ(back->after.x_scroll, 3640);
  EXPECT_EQ(back->after.x_camera, 3767);
  EXPECT_EQ(back->world_x, 3760);
  EXPECT_EQ(back->world_y, 3488);
  // Both upper entrances stay on the north owner at their tiles.
  for (const auto& [id, x, y] :
       {std::tuple{0x53, 54, 11}, std::tuple{0x41, 43, 27}}) {
    const auto entrance = find(Kind::kEntrance, id);
    ASSERT_NE(entrance, split->endpoints.end()) << id;
    EXPECT_EQ(entrance->after, entrance->before) << id;
    EXPECT_EQ(entrance->after.map, 0x76) << id;
    EXPECT_EQ(entrance->after.position, ((y << 6) | x) << 1) << id;
  }
  // The four phase-2 actors of the lower half become south locals.
  std::set<std::pair<int, int>> locals;
  for (const auto& actor : split->actors)
    if (actor.phase == 2) {
      EXPECT_EQ(actor.after.owner, 0x7E);
      EXPECT_EQ(actor.after.placement_id, actor.before.placement_id);
      locals.emplace(actor.after.x, actor.after.y);
    }
  EXPECT_EQ(locals, (std::set<std::pair<int, int>>{
                        {5, 26}, {48, 0}, {41, 25}, {10, 3}}));
  // Protected neighbors: glacier $6F and underwater $7D keep their grouping.
  EXPECT_EQ(split->after.geometry[0x6F], split->before.geometry[0x6F]);
  EXPECT_EQ(split->after.geometry[0x7D], split->before.geometry[0x7D]);
  EXPECT_EQ(split->after.geometry[0xBE], split->before.geometry[0xBE]);
  EXPECT_EQ(split->after.geometry[0xBF], split->before.geometry[0xBF]);
}

TEST(OverworldAreaSplitModelTest, UndoRestoresExactStateAndRefusesLaterEdits) {
  LOAD_NATIVE_MODEL_OR_SKIP(model);
  auto& overworld = *model->overworld;
  const ModelState before = Capture(overworld);
  const auto split =
      overworld.SplitNativeLargeAreaIntoWides(model->parent, true);
  ASSERT_TRUE(split.ok()) << split.status();
  const ModelState after = Capture(overworld);
  EXPECT_NE(after, before);
  EXPECT_EQ(after.areas, split->after);
  ASSERT_TRUE(overworld.UndoNativeAreaSplit(*split).ok());
  EXPECT_EQ(Capture(overworld), before);
  // A second undo has nothing to undo and changes nothing.
  EXPECT_FALSE(overworld.UndoNativeAreaSplit(*split).ok());
  EXPECT_EQ(Capture(overworld), before);

  // Redo, then edit an endpoint of the area: undo must refuse, not clobber.
  const auto again =
      overworld.SplitNativeLargeAreaIntoWides(model->parent, true);
  ASSERT_TRUE(again.ok()) << again.status();
  EXPECT_EQ(Capture(overworld), after);
  if (!again->rows_after.returns.empty()) {
    auto& moved =
        (*overworld.mutable_exits())[again->rows_after.returns[0].first];
    moved.y_scroll_ += 16;
    const ModelState edited = Capture(overworld);
    EXPECT_FALSE(overworld.UndoNativeAreaSplit(*again).ok());
    EXPECT_EQ(Capture(overworld), edited);
    moved.y_scroll_ -= 16;
  }
  ASSERT_TRUE(overworld.UndoNativeAreaSplit(*again).ok());
  EXPECT_EQ(Capture(overworld), before);
}

TEST(OverworldAreaSplitModelTest, RejectionsLeaveTheModelUntouched) {
  LOAD_NATIVE_MODEL_OR_SKIP(model);
  auto& overworld = *model->overworld;
  const int parent = model->parent;
  const ModelState before = Capture(overworld);
  // Half splits and non-owners.
  for (int map : {parent + 1, parent + 8, parent + 9, -1, 0x1000}) {
    EXPECT_FALSE(overworld.SplitNativeLargeAreaIntoWides(map, true).ok())
        << map;
    EXPECT_EQ(Capture(overworld), before) << map;
  }
  // A hand-framed return has no rule for where its frame should go.
  auto& exits = *overworld.mutable_exits();
  const auto framed =
      std::find_if(exits.begin(), exits.end(), [&](const OverworldExit& e) {
        return !e.deleted_ && e.map_id_ == parent;
      });
  if (framed != exits.end()) {
    framed->y_scroll_ += 8;
    const ModelState tuned = Capture(overworld);
    const auto status =
        overworld.SplitNativeLargeAreaIntoWides(parent, true).status();
    EXPECT_FALSE(status.ok());
    EXPECT_TRUE(absl::StrContains(status.message(), "hand-set")) << status;
    EXPECT_EQ(Capture(overworld), tuned);
    framed->y_scroll_ -= 8;
  }
  // An entrance stored on a child instead of the owner is an unsafe alias.
  auto& entrances = overworld.entrances();
  const auto stored = std::find_if(entrances.begin(), entrances.end(),
                                   [&](const OverworldEntrance& e) {
                                     return !e.deleted && e.map_id_ == parent;
                                   });
  if (stored != entrances.end()) {
    stored->map_id_ = static_cast<uint16_t>(parent + 1);
    const ModelState aliased = Capture(overworld);
    const auto status =
        overworld.SplitNativeLargeAreaIntoWides(parent, true).status();
    EXPECT_FALSE(status.ok());
    EXPECT_TRUE(absl::StrContains(status.message(), "child map")) << status;
    EXPECT_EQ(Capture(overworld), aliased);
    stored->map_id_ = static_cast<uint16_t>(parent);
  }
  EXPECT_EQ(Capture(overworld), before);
  EXPECT_TRUE(overworld.SplitNativeLargeAreaIntoWides(parent, true).ok());
}

}  // namespace
}  // namespace yaze::zelda3
