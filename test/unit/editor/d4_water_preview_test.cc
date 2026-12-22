#include "app/editor/dungeon/d4_water_preview.h"
#include "app/editor/dungeon/d4_sluice_footing.h"
#include "app/editor/dungeon/d4_spillway_marks.h"

#include <algorithm>
#include <array>
#include <vector>

#include "gtest/gtest.h"

namespace yaze::editor::d4_water {
namespace {

struct Object {
  int id_, col, row;
  int layer = 0;
  bool is_expanded_ = false;
  int x() const { return col; }
  int y() const { return row; }
  int GetLayerValue() const { return layer; }
};

class WaterPreviewTest : public testing::Test {
 protected:
  std::vector<Object> objects{{0xFB3, 50, 39}, {0x11F, 51, 47}};
  std::array<uint8_t, 8192> map{};
  Preview state;
};

TEST_F(WaterPreviewTest, QuickViewsCompareOneFootWithoutChangingTheDraft) {
  std::fill(map.begin() + 4096, map.end(), 0x08);
  state.surging = true;
  state.steering = 4;
  state.drained = true;
  const auto before = map;
  const auto bend = CompareAtFoot(0x37, 200, 320, state, map, false);
  EXPECT_EQ(bend.flowing.flow, Flow::kWest);
  EXPECT_EQ(bend.calm.flow, Flow::kStill);
  EXPECT_EQ(bend.dive.flow, Flow::kWest);
  EXPECT_TRUE(state.surging);
  EXPECT_FALSE(state.enabled);
  SetView(state, View::kCalm);
  EXPECT_TRUE(state.calm);
  EXPECT_FALSE(state.surging);
  SetView(state, View::kDive);
  EXPECT_TRUE(state.enabled && state.calm && state.diving && state.drained);
  EXPECT_EQ(state.steering, 4);
  EXPECT_EQ(CompareAtFoot(0x37, 200, 320, state, map, false).dive.flow,
            Flow::kStill);
  EXPECT_FALSE(CompareAtFoot(0x36, 208, 256, state, map, false).dive.barrier);
  state.drained = false;
  EXPECT_TRUE(CompareAtFoot(0x36, 208, 256, state, map, false).dive.barrier);
  EXPECT_FALSE(CompareAtFoot(0x36, 296, 256, state, map, false).dive.barrier);
  SetView(state, View::kFlow);
  EXPECT_FALSE(state.diving || state.calm);
  EXPECT_EQ(CompareAtFoot(0x38, 408, 76, state, map, false).flowing.flow,
            Flow::kSouth);
  EXPECT_EQ(CompareAtFoot(0x38, 407, 76, state, map, false).flowing.flow,
            Flow::kStill);
  EXPECT_EQ(map, before);
}

TEST_F(WaterPreviewTest, ActivationFollowsTwoMovesAndReorder) {
  auto star = FindSluice(0x38, objects);
  ASSERT_TRUE(star.valid());
  EXPECT_EQ(star.index, 1u);
  EXPECT_TRUE(Footing(star, 376, 348, map));
  EXPECT_TRUE(Footing(star, 439, 411, map));
  EXPECT_FALSE(Footing(star, 440, 376, map));
  EXPECT_FALSE(Footing(star, 412, 412, map));
  EXPECT_FALSE(Footing(star, 368, 376, map));
  objects[1] = {0x11F, 48, 45};
  star = FindSluice(0x38, objects);
  EXPECT_TRUE(Footing(star, 368, 376, map));
  EXPECT_FALSE(Footing(star, 424, 376, map));
  EXPECT_TRUE(Footing(star, 400, 336, map));
  objects[1] = {0x11F, 46, 47};
  std::reverse(objects.begin(), objects.end());
  star = FindSluice(0x38, objects);
  EXPECT_EQ(star.index, 0u);
  EXPECT_TRUE(Footing(star, 368, 376, map));
  EXPECT_FALSE(Footing(star, 400, 336, map));
  EXPECT_FALSE(Footing(star, 408, 376, map));
}

TEST_F(WaterPreviewTest, RequiresOneUpperNativeStarInAqueduct) {
  EXPECT_FALSE(FindSluice(0x37, objects).valid());
  objects.emplace_back(Object{0x11F, 12, 13});
  EXPECT_EQ(FindSluice(0x38, objects).binding, Binding::kAmbiguous);
  objects.back().is_expanded_ = true;
  EXPECT_TRUE(FindSluice(0x38, objects).valid());
  objects[1].layer = 1;
  EXPECT_EQ(FindSluice(0x38, objects).binding, Binding::kLower);
  objects[1].layer = 2;
  EXPECT_TRUE(FindSluice(0x38, objects).valid());
  objects[1].row = 63;
  EXPECT_EQ(FindSluice(0x38, objects).binding, Binding::kOutside);
  objects[1].id_ = 0x11E;
  EXPECT_EQ(FindSluice(0x38, objects).binding, Binding::kMissing);
}

TEST_F(WaterPreviewTest, LegacySourceKeepsOldFootprintEvenWithoutArt) {
  objects[1] = {0x11F, 46, 47};
  const auto star = FindSluice(0x38, objects);
  EXPECT_FALSE(Footing(SwitchForSource(Source::kStar, star), 424, 376, map));
  EXPECT_TRUE(Footing(SwitchForSource(Source::kFixed, star), 424, 376, map));
  EXPECT_TRUE(Footing(SwitchForSource(Source::kFixed, {}), 424, 376, map));
  EXPECT_FALSE(SwitchForSource(Source::kDisabled, star).valid());
  EXPECT_FALSE(SwitchForSource(Source::kUnavailable, star).valid());
  EXPECT_FALSE(SwitchForSource(Source::kStar, {}).valid());
}

TEST_F(WaterPreviewTest, DryApproachNeedsTwoClearTilesFromStair) {
  map.fill(2);
  for (int y = 43; y <= 49; ++y)
    for (int x = 51; x <= 52; ++x)
      map[y * 64 + x] = y >= 47 ? 0x3B : 0;
  const auto star = FindSluice(0x38, objects);
  EXPECT_TRUE(DeckFromStairs(objects, map).test(47 * 64 + 51));
  EXPECT_TRUE(Footing(star, 408, 376, map));
  map[45 * 64 + 52] = 0x09;
  EXPECT_FALSE(DeckFromStairs(objects, map).test(47 * 64 + 51));
  EXPECT_FALSE(Footing(star, 408, 360, map));
  EXPECT_FALSE(Dry(-1, 0, map));
  EXPECT_FALSE(Dry(0, 497, map));
}

TEST_F(WaterPreviewTest, EditableBankCanUndercountBuildFooting) {
  // A south swim stair, dry deck and 2x2 head. The editable estimate loses
  // the south row and part of the east edge. Keep the activation independent
  // of the collision source, and never promote an estimate to a Build result.
  map.fill(2);
  map[42 * 64 + 51] = map[42 * 64 + 52] = 0;
  for (int x = 50; x <= 53; ++x)
    map[43 * 64 + x] = 0;
  for (int y = 44; y <= 50; ++y) {
    for (int x = 45; x <= 58; ++x) {
      if ((x != 56 && x != 57) || (y != 48 && y != 49))
        map[y * 64 + x] = 0;
    }
  }
  auto editable = map;
  for (int x = 45; x <= 58; ++x)
    editable[50 * 64 + x] = 1;
  for (int y : {44, 46, 48})
    editable[y * 64 + 58] = 0x2A;
  const auto accepted = [&](Attributes attributes) {
    const auto star = FindSluice(0x38, objects);
    auto clear = DeckFromStairs(objects, attributes);
    for (int i = 0; i < 4096; ++i) {
      if (!Footing(star, i % 64 * 8, i / 64 * 8, attributes))
        clear.reset(i);
    }
    return clear;
  };
  const auto pixels = [&](Attributes attributes, int expected) {
    const auto star = FindSluice(0x38, objects);
    const auto deck = DeckFromStairs(objects, attributes);
    std::bitset<512 * 512> drawn;
    for (int i = 0; i < 4096; ++i) {
      if (!deck.test(i))
        continue;
      VisitDryOrigins(star, i % 64 * 8, i / 64 * 8, attributes, [&](Rect r) {
        for (int y = r.top; y < r.bottom; ++y) {
          for (int x = r.left; x < r.right; ++x) {
            ASSERT_FALSE(drawn.test(y * 512 + x));
            drawn.set(y * 512 + x);
          }
        }
      });
    }
    EXPECT_EQ(drawn.count(), static_cast<size_t>(expected));
    for (int y = 0; y < 512; ++y) {
      for (int x = 0; x < 512; ++x) {
        const bool hover =
            deck.test(y / 8 * 64 + x / 8) && Footing(star, x, y, attributes);
        const auto hint = CheckSluiceApproach(star, x, y, attributes, deck);
        if ((hint == SluiceHint::kReachable) != hover)
          FAIL() << "A prompt and footing differ at " << x << "," << y;
        if (drawn.test(y * 512 + x) != hover)
          FAIL() << "Tint and hover differ at " << x << "," << y;
      }
    }
    if (objects[1].x() == 46) {
      EXPECT_EQ(drawn.test(392 * 512 + 360), expected == 1640);
      EXPECT_FALSE(drawn.test(393 * 512 + 360));
      EXPECT_EQ(
          CheckSluiceApproach(star, 360, 392, attributes, deck),
          expected == 1640 ? SluiceHint::kReachable : SluiceHint::kNoFooting);
      EXPECT_EQ(CheckSluiceApproach(star, 360, 393, attributes, deck),
                SluiceHint::kNoFooting);
      EXPECT_EQ(CheckSluiceApproach(star, 427, 379, attributes, deck),
                SluiceHint::kTooFar);
      EXPECT_EQ(CheckSluiceApproach(star, 371, 379, attributes, deck),
                SluiceHint::kReachable);
      auto isolated = deck;
      isolated.reset(47 * 64 + 46);
      EXPECT_EQ(CheckSluiceApproach(star, 371, 379, attributes, isolated),
                SluiceHint::kDisconnected);
      EXPECT_EQ(CheckSluiceApproach(star, -1, -1, attributes, deck),
                SluiceHint::kNone);
    }
  };
  struct Position {
    int x, y;
    size_t estimate, compiled;
    int estimate_pixels, compiled_pixels;
  };
  for (const Position p : {Position{51, 47, 40, 48, 2068, 2524},
                           Position{48, 45, 38, 45, 1984, 2432},
                           Position{46, 47, 25, 30, 1320, 1640}}) {
    SCOPED_TRACE(p.x);
    objects[1] = {0x11F, p.x, p.y};
    pixels(editable, p.estimate_pixels);
    pixels(map, p.compiled_pixels);
    const auto estimate = accepted(editable);
    const auto compiled = accepted(map);
    EXPECT_EQ(estimate.count(), p.estimate);
    EXPECT_EQ(compiled.count(), p.compiled);
    EXPECT_TRUE((estimate & ~compiled).none());
    EXPECT_EQ(compiled.test(47 * 64 + 53), p.x == 51);
    EXPECT_EQ(compiled.test(47 * 64 + 46), p.x != 51);
  }
}

TEST_F(WaterPreviewTest, GreenOriginsFollowFootprintAndUnalignedSwitchBox) {
  map.fill(0);
  // Wall below the last dry row, and a corner touching only diagonally.
  map[51 * 64 + 45] = 2;
  map[49 * 64 + 51] = 2;
  const auto check = [&](int x, int y, int expected) {
    const auto star = FindSluice(0x38, objects);
    std::array<int, 64> hits{};
    VisitDryOrigins(star, x, y, map, [&](Rect r) {
      ASSERT_GE(r.left, x);
      ASSERT_GE(r.top, y);
      ASSERT_LE(r.right, x + 8);
      ASSERT_LE(r.bottom, y + 8);
      for (int v = r.top; v < r.bottom; ++v)
        for (int u = r.left; u < r.right; ++u)
          ++hits[(v - y) * 8 + u - x];
    });
    for (int i = 0; i < 64; ++i)
      EXPECT_EQ(hits[i], Footing(star, x + i % 8, y + i / 8, map) ? 1 : 0);
    EXPECT_EQ(std::count(hits.begin(), hits.end(), 1), expected);
  };
  check(400, 344, 32);  // Original A range starts at y348.
  check(392, 376, 15);  // Only top row and left column avoid (51,49).
  objects[1] = {0x11F, 46, 47};
  check(360, 392, 8);  // Any positive y offset touches row 51.
  check(400, 376, 0);  // Exclusive right edge after the second move.
  objects[1] = {0x11F, 48, 45};
  check(384, 392, 32);  // Exclusive bottom edge at y396.
}

TEST_F(WaterPreviewTest, NoPushInWadingPoolOrStillEastCanal) {
  map.fill(9);
  EXPECT_EQ(Sample(0x38, 400, 64, state, map).flow, Flow::kStill);
  EXPECT_TRUE(Sample(0x38, 400, 64, state, map).shallow);
  std::fill(map.begin() + 4096, map.end(), 8);
  EXPECT_EQ(Sample(0x36, 400, 64, state, map).flow, Flow::kStill);
  EXPECT_EQ(Sample(0x38, 400, 64, state, map).flow, Flow::kSouth);
  EXPECT_EQ(Sample(0x38, 455, 327, state, map).flow, Flow::kSouth);
  EXPECT_EQ(Sample(0x38, 456, 327, state, map).flow, Flow::kStill);
  EXPECT_EQ(Sample(0x38, 400, 328, state, map).flow, Flow::kStill);
  state.surging = true;
  EXPECT_EQ(Sample(0x38, 400, 64, state, map).flow, Flow::kStill);
  state.surging = false;
  state.calm = true;
  EXPECT_EQ(Sample(0x38, 400, 64, state, map).flow, Flow::kStill);
  EXPECT_EQ(Sample(0x37, 208, 300, state, map).flow, Flow::kStill);
}

TEST_F(WaterPreviewTest, SpillwayWallStairAndSteeringReleasePush) {
  map.fill(8);
  EXPECT_EQ(Sample(0x37, 208, 300, state, map).flow, Flow::kWest);
  EXPECT_TRUE(Sample(0x37, 104, 302, state, map).sheltered);
  EXPECT_FALSE(Sample(0x37, 112, 302, state, map).sheltered);
  map[4096 + 39 * 64 + 25] = 2;  // x-2,y+15 probe
  EXPECT_TRUE(Sample(0x37, 208, 300, state, map).sheltered);
  EXPECT_FALSE(Sample(0x37, 160, 390, state, map).sheltered);
  state.steering = 1;
  EXPECT_TRUE(Sample(0x37, 160, 390, state, map).sheltered);
  map[4096 + 53 * 64 + 27] = 1;
  EXPECT_TRUE(Sample(0x37, 200, 400, state, map).sheltered);
  state.steering = 0;
  EXPECT_FALSE(Sample(0x37, 200, 400, state, map).sheltered);
}

TEST_F(WaterPreviewTest, SpillwaySpikeMarksResolveSinglePixelBoundaries) {
  map.fill(0x08);
  // Northwest corner of the actual $37 spike at Tile8 (37,18).
  map[4096 + 18 * 64 + 37] = 0x44;
  state.diving = true;
  EXPECT_FALSE(Sample(0x37, 284, 128, state, map).blocked_surface);
  EXPECT_TRUE(Sample(0x37, 284, 129, state, map).blocked_surface);
  for (bool calm : {false, true}) {
    state.calm = calm;
    for (int y = 128; y <= 160; y += 8) {
      for (int x = 280; x <= 312; x += 8) {
        std::array<int, 64> marks{};
        VisitSpillwaySpikeMarks(x, y, state, map, [&](Rect r) {
          ASSERT_GE(r.left, x);
          ASSERT_GT(r.right, r.left);
          ASSERT_LE(r.right, x + 8);
          ASSERT_GE(r.top, y);
          ASSERT_GT(r.bottom, r.top);
          ASSERT_LE(r.bottom, y + 8);
          for (int fy = r.top; fy < r.bottom; ++fy)
            for (int fx = r.left; fx < r.right; ++fx)
              ++marks[(fy - y) * 8 + fx - x];
        });
        for (int i = 0; i < 64; ++i) {
          const auto cell =
              Sample(0x37, x + i % 8 - 8, y + i / 8 - 12, state, map);
          EXPECT_EQ(marks[i], cell.deep && cell.blocked_surface ? 1 : 0)
              << x << "," << y << " offset " << i;
        }
      }
    }
  }
  state.diving = false;
  VisitSpillwaySpikeMarks(288, 136, state, map,
                          [](Rect) { ADD_FAILURE() << "surface mark"; });
}

TEST_F(WaterPreviewTest, DiveUsesFootCenterAndFourSpikeCorners) {
  state.diving = true;
  map.fill(8);
  EXPECT_EQ(Sample(0x38, 400, 64, state, map).flow, Flow::kStill);
  EXPECT_EQ(Sample(0x37, 55, 268, state, map).flow, Flow::kStill);
  EXPECT_EQ(Sample(0x37, 56, 268, state, map).flow, Flow::kWest);
  EXPECT_FALSE(Sample(0x37, 56, 268, state, map).blocked_surface);
  map[4096 + 34 * 64 + 7] = 0x44;
  EXPECT_TRUE(Sample(0x37, 56, 268, state, map).blocked_surface);
  state.calm = true;
  EXPECT_EQ(Sample(0x37, 56, 268, state, map).flow, Flow::kStill);
  EXPECT_TRUE(Sample(0x37, 56, 268, state, map).blocked_surface);
}

TEST_F(WaterPreviewTest, CalmAndDrainAreIndependentOfDiveCurtains) {
  state.diving = state.calm = true;
  EXPECT_TRUE(Sample(0x36, 200, 244, state, map).blocked_surface);
  state.drained = true;
  EXPECT_FALSE(Sample(0x36, 200, 244, state, map).blocked_surface);
  EXPECT_TRUE(Sample(0x44, 320, 340, state, map).barrier);
  EXPECT_FALSE(Sample(0x44, 320, 450, state, map).blocked_surface);
  EXPECT_TRUE(Sample(0x44, 320, 450, state, map, true).blocked_surface);
  EXPECT_TRUE(Sample(0x45, 232, 308, state, map).barrier);
  EXPECT_FALSE(Sample(0x45, 344, 308, state, map).barrier);
  EXPECT_FALSE(Sample(0x131, 232, 308, state, map).blocked_surface);
}

TEST_F(WaterPreviewTest, CalmingUndertowLeavesTheSameCoveredPassage) {
  state.diving = true;
  const auto active = Sample(0x37, 90, 300, state, map);
  EXPECT_TRUE(active.in_undertow);
  EXPECT_TRUE(active.blocked_surface);
  EXPECT_EQ(active.flow, Flow::kWest);
  state.calm = true;
  const auto still = Sample(0x37, 90, 300, state, map);
  EXPECT_TRUE(still.in_undertow);
  EXPECT_TRUE(still.blocked_surface);
  EXPECT_EQ(still.flow, Flow::kStill);
  EXPECT_FALSE(Sample(0x37, 304, 300, state, map).in_undertow);
  EXPECT_FALSE(Sample(0x38, 90, 300, state, map).in_undertow);
}

TEST_F(WaterPreviewTest, Room36ControlsMatchHardCodedAsmRectsAndStates) {
  const auto controls = Room36Controls();
  ASSERT_EQ(controls.size(), 2u);
  EXPECT_EQ(controls[0].rect.left, 0x00D8);
  EXPECT_EQ(controls[0].rect.top, 0x0138);
  EXPECT_EQ(controls[0].rect.right, 0x0118);
  EXPECT_EQ(controls[0].rect.bottom, 0x0170);
  EXPECT_EQ(controls[1].rect.left, 0x00A0);
  EXPECT_EQ(controls[1].rect.top, 0x009C);
  EXPECT_EQ(controls[1].rect.right, 0x00D0);
  EXPECT_EQ(controls[1].rect.bottom, 0x00CC);

  // Flooded surface: drain plug inactive (needs dive), rim valve inactive.
  state.drained = false;
  state.diving = false;
  auto plug = CheckRoom36Control(state, 0x00D8, 0x0138);
  EXPECT_EQ(plug.kind, Room36ControlKind::kDrainPlug);
  EXPECT_FALSE(plug.active);
  EXPECT_EQ(CheckRoom36Control(state, 0x0118, 0x0138).kind,
            Room36ControlKind::kNone);
  EXPECT_FALSE(CheckRoom36Control(state, 0x00A0, 0x009C).active);

  // Flooded diving: drain plug becomes active.
  state.diving = true;
  EXPECT_TRUE(CheckRoom36Control(state, 0x0117, 0x016F).active);
  EXPECT_FALSE(CheckRoom36Control(state, 0x00A0, 0x009C).active);

  // Drained diving: neither active; rim valve requires surfacing.
  state.drained = true;
  EXPECT_FALSE(CheckRoom36Control(state, 0x00E0, 0x0140).active);
  EXPECT_FALSE(CheckRoom36Control(state, 0x00A0, 0x009C).active);

  // Drained surface: rim valve becomes active (exclusive right/bottom).
  state.diving = false;
  auto valve = CheckRoom36Control(state, 0x00CF, 0x00CB);
  EXPECT_EQ(valve.kind, Room36ControlKind::kRimValve);
  EXPECT_TRUE(valve.active);
  EXPECT_EQ(CheckRoom36Control(state, 0x00D0, 0x009C).kind,
            Room36ControlKind::kNone);
}

}  // namespace
}  // namespace yaze::editor::d4_water
