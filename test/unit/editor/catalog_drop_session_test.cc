// Tests for the pure catalog-drop review/commit rules. The resolver and the
// planner are injected, so nothing here needs catalog files, a ROM, ImGui or
// the planner's implementation.

#include "app/editor/overworld/catalog_drop_session.h"

#include <cstdint>
#include <cstdio>
#include <functional>
#include <string>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/strings/match.h"
#include "gtest/gtest.h"
#include "zelda3/overworld/tile_brush.h"

namespace yaze::editor {
namespace {

const zelda3::GameData* const kOwnerA =
    reinterpret_cast<const zelda3::GameData*>(static_cast<uintptr_t>(0x1000));
const zelda3::GameData* const kOwnerB =
    reinterpret_cast<const zelda3::GameData*>(static_cast<uintptr_t>(0x2000));

ProjectGraphicsImportContext MakeContext(int width = 32, int height = 32) {
  ProjectGraphicsImportContext context;
  context.owner = kOwnerA;
  context.characters.resize(4);
  context.definitions.resize(16);
  context.grid_width = width;
  context.grid_height = height;
  context.grid.resize(static_cast<size_t>(width) * height);
  for (size_t i = 0; i < context.grid.size(); ++i) {
    context.grid[i] = static_cast<uint16_t>(100 + i % 50);
  }
  return context;
}

CatalogAssetPreview MakeAsset(int width = 64, int height = 32) {
  CatalogAssetPreview asset;
  asset.width = width;
  asset.height = height;
  asset.bpp = 3;
  asset.palette = {0, 1, 2, 3, 4, 5, 6, 7};
  asset.indexed_pixels.resize(static_cast<size_t>(width) * height);
  for (size_t i = 0; i < asset.indexed_pixels.size(); ++i) {
    asset.indexed_pixels[i] = static_cast<uint8_t>(i % 8);
  }
  return asset;
}

gui::CatalogArtDragPayload MakePayload(int x = 0, int y = 0, int w = 32,
                                       int h = 32) {
  gui::CatalogArtDragPayload payload;
  std::snprintf(payload.catalog_path, sizeof(payload.catalog_path), "%s",
                "catalog/page_a.png");
  std::snprintf(payload.source_id, sizeof(payload.source_id), "%s", "sheet1");
  payload.x = x;
  payload.y = y;
  payload.width = w;
  payload.height = h;
  payload.bpp = 3;
  return payload;
}

CatalogDropTarget MakeTarget(int map_id, int parent, int tile_x, int tile_y) {
  CatalogDropTarget target;
  target.map_id = map_id;
  target.parent_map_id = parent;
  target.world = parent / 64;
  target.tile_x = tile_x;
  target.tile_y = tile_y;
  return target;
}

// A resolver and planner that count calls and can be bent by each test.
struct Fakes {
  int resolves = 0;
  int plans = 0;
  CatalogAssetPreview asset = MakeAsset();
  absl::Status resolve_error;
  absl::Status plan_error;
  std::function<void(CatalogDropPlan&)> tweak;
  int tile_id = 7;

  CatalogDropServices Services() {
    CatalogDropServices services;
    services.resolve_art = [this](const gui::CatalogArtDragPayload&)
        -> absl::StatusOr<CatalogAssetPreview> {
      ++resolves;
      if (!resolve_error.ok())
        return resolve_error;
      return asset;
    };
    services.plan = [this](const CatalogAssetPreview& art,
                           const ProjectGraphicsImportContext&, int,
                           int) -> absl::StatusOr<CatalogDropPlan> {
      ++plans;
      if (!plan_error.ok())
        return plan_error;
      CatalogDropPlan plan;
      const int cells_w = (art.width + 15) / 16;
      const int cells_h = (art.height + 15) / 16;
      plan.result.stamp.width = cells_w;
      plan.result.stamp.height = cells_h;
      plan.result.stamp.tile_ids.assign(static_cast<size_t>(cells_w) * cells_h,
                                        tile_id);
      plan.rgba.assign(static_cast<size_t>(cells_w) * 16 * cells_h * 16 * 4,
                       0x80);
      plan.reused_cells = cells_w * cells_h;
      plan.reused_characters = 4;
      plan.can_place = true;
      if (tweak)
        tweak(plan);
      return plan;
    };
    return services;
  }
};

CatalogDropReview BuildOk(Fakes& fakes,
                          ProjectGraphicsImportContext context = MakeContext(),
                          CatalogDropTarget target = MakeTarget(0, 0, 4, 5)) {
  auto review = BuildCatalogDropReview(MakePayload(), target,
                                       std::move(context), fakes.Services());
  EXPECT_TRUE(review.ok()) << review.status();
  return review.ok() ? *std::move(review) : CatalogDropReview();
}

bool Mentions(const absl::Status& status, const std::string& text) {
  return absl::StrContains(status.message(), text);
}

// --- Destination fidelity -----------------------------------------------------

TEST(CatalogDropDestination, AcceptsAFullyResolvedMap) {
  CatalogDropDestinationFacts facts;
  facts.map_present = true;
  facts.map_built = true;
  facts.graphics_loaded = true;
  EXPECT_FALSE(CatalogDropDestinationRefusal(facts).has_value());
}

TEST(CatalogDropDestination, EachUnsupportedFactIsRefusedWithAReason) {
  const auto ok = [] {
    CatalogDropDestinationFacts facts;
    facts.map_present = true;
    facts.map_built = true;
    facts.graphics_loaded = true;
    return facts;
  };
  const std::vector<std::function<void(CatalogDropDestinationFacts&)>> bends = {
      [](auto& f) { f.lyra_preview = true; },
      [](auto& f) { f.project_terrain = true; },
      [](auto& f) { f.map_present = false; },
      [](auto& f) { f.world_displayed = false; },
      [](auto& f) { f.map_built = false; },
      [](auto& f) { f.graphics_loaded = false; },
      [](auto& f) { f.graphics_display_override = true; },
      [](auto& f) { f.unpublished_graphics_draft = true; },
  };
  for (size_t i = 0; i < bends.size(); ++i) {
    auto facts = ok();
    bends[i](facts);
    const auto refusal = CatalogDropDestinationRefusal(facts);
    ASSERT_TRUE(refusal.has_value()) << "fact " << i;
    EXPECT_FALSE(refusal->empty()) << "fact " << i;
  }
}

// --- Geometry ---------------------------------------------------------------

TEST(CatalogDropGeometry, AnchorsRelativeToTheParentAreaOrigin) {
  // Parent 9 sits at area column 1, row 1: world cells (32, 32).
  const auto g =
      ResolveCatalogDropGeometry(MakeTarget(10, 9, 40, 34), 32, 32, 32, 16);
  ASSERT_TRUE(g.ok()) << g.status();
  EXPECT_EQ(g->origin_x, 32);
  EXPECT_EQ(g->origin_y, 32);
  EXPECT_EQ(g->anchor_x, 8);
  EXPECT_EQ(g->anchor_y, 2);
  EXPECT_EQ(g->cells_w, 2);
  EXPECT_EQ(g->cells_h, 1);
  EXPECT_EQ(g->world, 0);
}

TEST(CatalogDropGeometry, RoundsPartialCellsUp) {
  const auto g =
      ResolveCatalogDropGeometry(MakeTarget(0, 0, 0, 0), 32, 32, 17, 1);
  ASSERT_TRUE(g.ok());
  EXPECT_EQ(g->cells_w, 2);
  EXPECT_EQ(g->cells_h, 1);
}

TEST(CatalogDropGeometry, RefusesAFootprintThatLeavesTheArea) {
  const auto spill =
      ResolveCatalogDropGeometry(MakeTarget(0, 0, 31, 0), 32, 32, 32, 16);
  EXPECT_EQ(spill.status().code(), absl::StatusCode::kOutOfRange);
  // The same drop fits in a 64-wide area.
  EXPECT_TRUE(
      ResolveCatalogDropGeometry(MakeTarget(0, 0, 31, 0), 64, 64, 32, 16).ok());
}

TEST(CatalogDropGeometry, RefusesAPointOutsideTheParentArea) {
  EXPECT_FALSE(
      ResolveCatalogDropGeometry(MakeTarget(0, 0, 40, 0), 32, 32, 16, 16).ok());
  EXPECT_FALSE(
      ResolveCatalogDropGeometry(MakeTarget(0, 9, 0, 0), 32, 32, 16, 16).ok());
}

TEST(CatalogDropGeometry, RefusesAMapFromAnotherWorld) {
  auto target = MakeTarget(70, 64, 0, 0);
  target.world = 0;  // Parent 64 is world 1.
  EXPECT_FALSE(ResolveCatalogDropGeometry(target, 32, 32, 16, 16).ok());
}

// --- Crop -----------------------------------------------------------------------

TEST(CatalogDropCrop, CopiesExactlyThePayloadRectangle) {
  CatalogAssetPreview asset = MakeAsset(64, 32);
  asset.page_ids = {"water", "shore"};
  asset.source_cells = {{3, 2, 0, 2}, {4, 2, 1, 9, true}, {6, 2, 0, 5}};
  const auto cropped =
      CropCatalogAssetToPayload(asset, MakePayload(32, 16, 16, 8));
  ASSERT_TRUE(cropped.ok()) << cropped.status();
  EXPECT_EQ(cropped->width, 16);
  EXPECT_EQ(cropped->height, 8);
  ASSERT_EQ(cropped->indexed_pixels.size(), 16u * 8u);
  for (int y = 0; y < 8; ++y) {
    for (int x = 0; x < 16; ++x) {
      EXPECT_EQ(cropped->indexed_pixels[y * 16 + x],
                asset.indexed_pixels[(16 + y) * 64 + 32 + x]);
    }
  }
  EXPECT_EQ(cropped->palette, asset.palette);
  EXPECT_EQ(cropped->page_ids, asset.page_ids);
  ASSERT_EQ(cropped->source_cells.size(), 1u);
  EXPECT_EQ(cropped->source_cells.front(), asset.source_cells[1]);
}

TEST(CatalogDropCrop, RefusesOutOfBoundsAndMalformedAssets) {
  const CatalogAssetPreview asset = MakeAsset(64, 32);
  EXPECT_FALSE(CropCatalogAssetToPayload(asset, MakePayload(60, 0, 8, 8)).ok());
  EXPECT_FALSE(CropCatalogAssetToPayload(asset, MakePayload(0, 0, 0, 8)).ok());
  EXPECT_FALSE(CropCatalogAssetToPayload(asset, MakePayload(-1, 0, 8, 8)).ok());
  CatalogAssetPreview broken = asset;
  broken.indexed_pixels.pop_back();
  EXPECT_FALSE(CropCatalogAssetToPayload(broken, MakePayload()).ok());
}

// --- Review -----------------------------------------------------------------

TEST(CatalogDropReview, BuildsAReadOnlyReviewFromOneResolveAndOnePlan) {
  Fakes fakes;
  auto context = MakeContext();
  const auto grid_before = context.grid;
  const CatalogDropReview review = BuildOk(fakes, std::move(context));
  EXPECT_EQ(fakes.resolves, 1);
  EXPECT_EQ(fakes.plans, 1);
  EXPECT_FALSE(review.blocked.has_value());
  EXPECT_TRUE(review.preview_valid);
  EXPECT_EQ(review.preview_width, 32);
  EXPECT_EQ(review.preview_height, 32);
  EXPECT_EQ(review.geometry.anchor_x, 4);
  EXPECT_EQ(review.geometry.anchor_y, 5);
  EXPECT_EQ(review.art.width, 32);  // Cropped from the 64-wide asset.
  EXPECT_EQ(review.context.grid, grid_before);  // Nothing was written.
}

TEST(CatalogDropReview, ResolveAndGeometryFailuresAreReturned) {
  Fakes fakes;
  fakes.resolve_error = absl::NotFoundError("page missing");
  EXPECT_EQ(BuildCatalogDropReview(MakePayload(), MakeTarget(0, 0, 0, 0),
                                   MakeContext(), fakes.Services())
                .status()
                .code(),
            absl::StatusCode::kNotFound);
  Fakes spill;
  EXPECT_FALSE(BuildCatalogDropReview(MakePayload(), MakeTarget(0, 0, 31, 31),
                                      MakeContext(), spill.Services())
                   .ok());
  EXPECT_EQ(spill.plans, 0);  // Never planned a footprint outside the area.
}

TEST(CatalogDropReview, MissingContextIsRefused) {
  Fakes fakes;
  auto context = MakeContext();
  context.owner = nullptr;
  EXPECT_FALSE(BuildCatalogDropReview(MakePayload(), MakeTarget(0, 0, 0, 0),
                                      std::move(context), fakes.Services())
                   .ok());
  EXPECT_EQ(fakes.resolves, 0);
}

TEST(CatalogDropReview, PlannerFailureBecomesTheBlockedReason) {
  Fakes fakes;
  fakes.plan_error = absl::FailedPreconditionError("palette is full");
  const auto review = BuildCatalogDropReview(
      MakePayload(), MakeTarget(0, 0, 0, 0), MakeContext(), fakes.Services());
  ASSERT_TRUE(review.ok());
  ASSERT_TRUE(review->blocked.has_value());
  EXPECT_EQ(*review->blocked, "palette is full");
  EXPECT_FALSE(review->preview_valid);
  EXPECT_FALSE(BuildCatalogDropStencil(*review).ok());
}

struct BlockCase {
  const char* name;
  std::function<void(CatalogDropPlan&)> tweak;
  const char* expect;
};

TEST(CatalogDropReview, BlocksEverythingThatIsNotExactReuse) {
  const std::vector<BlockCase> cases = {
      {"planner reason",
       [](auto& p) {
         p.can_place = false;
         p.reason = "needs 3 colors";
       },
       "needs 3 colors"},
      {"planner no reason", [](auto& p) { p.can_place = false; },
       "planner blocked"},
      {"new characters", [](auto& p) { p.new_characters = 2; }, "new graphics"},
      {"new definitions", [](auto& p) { p.new_definitions = 1; },
       "new Tile16 definition"},
      {"resource changed", [](auto& p) { p.result.resource_after = {1, 2, 3}; },
       "graphics resource"},
      {"palette changed",
       [](auto& p) { p.result.palette_changes.emplace_back(); }, "palette"},
      {"empty stamp", [](auto& p) { p.result.stamp = zelda3::TileBrush(); },
       "no opaque Tile16"},
      {"wrong stamp size",
       [](auto& p) {
         p.result.stamp.width = 1;
         p.result.stamp.height = 1;
         p.result.stamp.tile_ids = {7};
       },
       "footprint"},
      {"tile outside page", [](auto& p) { p.result.stamp.tile_ids[0] = 500; },
       "outside the destination"},
      {"wrong preview size", [](auto& p) { p.rgba.pop_back(); }, "wrong size"},
  };
  for (const auto& c : cases) {
    Fakes fakes;
    fakes.tweak = c.tweak;
    const auto review = BuildCatalogDropReview(
        MakePayload(), MakeTarget(0, 0, 0, 0), MakeContext(), fakes.Services());
    ASSERT_TRUE(review.ok()) << c.name;
    ASSERT_TRUE(review->blocked.has_value()) << c.name;
    EXPECT_TRUE(absl::StrContains(*review->blocked, c.expect))
        << c.name << ": " << *review->blocked;
    EXPECT_FALSE(BuildCatalogDropStencil(*review).ok()) << c.name;
  }
}

TEST(CatalogDropReview, BlocksARedefinedExistingTile16) {
  Fakes fakes;
  fakes.tweak = [](CatalogDropPlan& plan) {
    // A definition whose quadrants differ from the live one.
    Tile16Commit commit;
    commit.tile_id = 3;
    commit.tile_data = gfx::Tile16(gfx::TileInfo(5, 1, false, false, false),
                                   gfx::TileInfo(0, 0, false, false, false),
                                   gfx::TileInfo(0, 0, false, false, false),
                                   gfx::TileInfo(0, 0, false, false, false));
    plan.result.definitions.push_back(commit);
  };
  const auto review = BuildCatalogDropReview(
      MakePayload(), MakeTarget(0, 0, 0, 0), MakeContext(), fakes.Services());
  ASSERT_TRUE(review.ok());
  ASSERT_TRUE(review->blocked.has_value());
  EXPECT_TRUE(absl::StrContains(*review->blocked, "redefine"));
}

TEST(CatalogDropReview, CountsLineNamesEveryCount) {
  CatalogDropPlan plan;
  plan.reused_cells = 12;
  plan.reused_characters = 9;
  plan.new_characters = 1;
  plan.new_definitions = 2;
  const std::string line = CatalogDropCountsLine(plan);
  EXPECT_TRUE(absl::StrContains(line, "reused cells 12"));
  EXPECT_TRUE(absl::StrContains(line, "reused characters 9"));
  EXPECT_TRUE(absl::StrContains(line, "new characters 1"));
  EXPECT_TRUE(absl::StrContains(line, "new definitions 2"));
}

// --- Stencil ------------------------------------------------------------------

TEST(CatalogDropStencil, GuardsEveryCellWithItsLiveTile) {
  Fakes fakes;
  const CatalogDropReview review = BuildOk(fakes);
  const auto cells = BuildCatalogDropStencil(review);
  ASSERT_TRUE(cells.ok()) << cells.status();
  ASSERT_EQ(cells->size(), 4u);  // 2x2 footprint.
  for (const CatalogDropCell& cell : *cells) {
    EXPECT_EQ(cell.map_id, 0);
    EXPECT_EQ(cell.cell.proposed, 7);
    const size_t index =
        static_cast<size_t>(cell.cell.y) * review.context.grid_width +
        cell.cell.x;
    EXPECT_EQ(cell.cell.expected, review.context.grid[index]);
  }
  EXPECT_EQ((*cells)[0].cell.x, 4);
  EXPECT_EQ((*cells)[0].cell.y, 5);
  EXPECT_EQ((*cells)[3].cell.x, 5);
  EXPECT_EQ((*cells)[3].cell.y, 6);
}

TEST(CatalogDropStencil, SplitsAcrossMapsOfALargeArea) {
  Fakes fakes;
  // A 64x64 parent area (maps 0, 1, 8, 9); the art straddles all four.
  const CatalogDropReview review =
      BuildOk(fakes, MakeContext(64, 64), MakeTarget(0, 0, 31, 31));
  const auto cells = BuildCatalogDropStencil(review);
  ASSERT_TRUE(cells.ok()) << cells.status();
  ASSERT_EQ(cells->size(), 4u);
  EXPECT_EQ((*cells)[0].map_id, 0);
  EXPECT_EQ((*cells)[0].cell.x, 31);
  EXPECT_EQ((*cells)[0].cell.y, 31);
  EXPECT_EQ((*cells)[1].map_id, 1);
  EXPECT_EQ((*cells)[1].cell.x, 0);
  EXPECT_EQ((*cells)[2].map_id, 8);
  EXPECT_EQ((*cells)[2].cell.y, 0);
  EXPECT_EQ((*cells)[3].map_id, 9);
  EXPECT_EQ((*cells)[3].cell.x, 0);
  EXPECT_EQ((*cells)[3].cell.y, 0);
  EXPECT_EQ((*cells)[3].cell.expected, review.context.grid[32 * 64 + 32]);
}

TEST(CatalogDropStencil, UsesTheDestinationWorldsMapNumbers) {
  Fakes fakes;
  // Parent 0x43 is in world 1 (dark): maps 64..127, area column 3, row 0, so
  // its world cells start at (96, 0).
  const CatalogDropReview review =
      BuildOk(fakes, MakeContext(), MakeTarget(0x43, 0x43, 96 + 2, 4));
  const auto cells = BuildCatalogDropStencil(review);
  ASSERT_TRUE(cells.ok()) << cells.status();
  EXPECT_EQ((*cells)[0].map_id, 0x43);
}

TEST(CatalogDropStencil, TransparentCellsKeepTheirCurrentTile) {
  Fakes fakes;
  fakes.tweak = [](CatalogDropPlan& plan) {
    plan.result.stamp.tile_ids[1] = zelda3::TileBrush::kTransparentTile;
  };
  const CatalogDropReview review = BuildOk(fakes);
  const auto cells = BuildCatalogDropStencil(review);
  ASSERT_TRUE(cells.ok());
  EXPECT_EQ(cells->size(), 3u);
}

TEST(CatalogDropStencil, AFullyTransparentStampIsRefused) {
  Fakes fakes;
  fakes.tweak = [](CatalogDropPlan& plan) {
    for (int& id : plan.result.stamp.tile_ids) {
      id = zelda3::TileBrush::kTransparentTile;
    }
  };
  const auto review = BuildCatalogDropReview(
      MakePayload(), MakeTarget(0, 0, 0, 0), MakeContext(), fakes.Services());
  ASSERT_TRUE(review.ok());
  EXPECT_TRUE(review->blocked.has_value());  // "no opaque Tile16 to place"
}

// --- Commit-time recheck ----------------------------------------------------------

TEST(CatalogDropRecheck, UnchangedDestinationReturnsTheFreshReview) {
  Fakes fakes;
  const CatalogDropReview reviewed = BuildOk(fakes);
  const auto fresh =
      RecheckCatalogDropReview(reviewed, MakeContext(), fakes.Services());
  ASSERT_TRUE(fresh.ok()) << fresh.status();
  EXPECT_EQ(fakes.resolves, 2);  // Re-resolved ...
  EXPECT_EQ(fakes.plans, 2);     // ... and re-planned, not reused.
  EXPECT_TRUE(fresh->fingerprint == reviewed.fingerprint);
}

TEST(CatalogDropRecheck, RejectsAChangedOwner) {
  Fakes fakes;
  const CatalogDropReview reviewed = BuildOk(fakes);
  auto context = MakeContext();
  context.owner = kOwnerB;
  const auto fresh =
      RecheckCatalogDropReview(reviewed, std::move(context), fakes.Services());
  ASSERT_FALSE(fresh.ok());
  EXPECT_TRUE(Mentions(fresh.status(), "graphics owner"));
  EXPECT_TRUE(Mentions(fresh.status(), "Nothing was placed"));
}

TEST(CatalogDropRecheck, RejectsChangedCatalogPixels) {
  Fakes fakes;
  const CatalogDropReview reviewed = BuildOk(fakes);
  fakes.asset.indexed_pixels[0] ^= 1;
  const auto fresh =
      RecheckCatalogDropReview(reviewed, MakeContext(), fakes.Services());
  ASSERT_FALSE(fresh.ok());
  EXPECT_TRUE(Mentions(fresh.status(), "catalog art pixels"));
}

TEST(CatalogDropRecheck, RejectsPixelsOutsideTheCropAsUnchanged) {
  Fakes fakes;
  const CatalogDropReview reviewed = BuildOk(fakes);
  // Column 40 is outside the dragged 0..31 crop: the review stays valid.
  fakes.asset.indexed_pixels[40] ^= 1;
  EXPECT_TRUE(
      RecheckCatalogDropReview(reviewed, MakeContext(), fakes.Services()).ok());
}

TEST(CatalogDropRecheck, RejectsAResolverThatNowFails) {
  Fakes fakes;
  const CatalogDropReview reviewed = BuildOk(fakes);
  fakes.resolve_error = absl::NotFoundError("page removed");
  const auto fresh =
      RecheckCatalogDropReview(reviewed, MakeContext(), fakes.Services());
  ASSERT_FALSE(fresh.ok());
  EXPECT_TRUE(Mentions(fresh.status(), "Stale preview"));
}

TEST(CatalogDropRecheck, RejectsChangedDestinationGraphicsPaletteOrTile16s) {
  Fakes fakes;
  const CatalogDropReview reviewed = BuildOk(fakes);
  {
    auto context = MakeContext();
    context.characters[1][3] = 9;
    const auto fresh = RecheckCatalogDropReview(reviewed, std::move(context),
                                                fakes.Services());
    ASSERT_FALSE(fresh.ok());
    EXPECT_TRUE(Mentions(fresh.status(), "destination graphics"));
  }
  {
    auto context = MakeContext();
    context.character_sources = {"Sheet $39"};
    EXPECT_FALSE(
        RecheckCatalogDropReview(reviewed, std::move(context), fakes.Services())
            .ok());
  }
  {
    auto context = MakeContext();
    context.palette[2] = 0x1234;
    EXPECT_FALSE(
        RecheckCatalogDropReview(reviewed, std::move(context), fakes.Services())
            .ok());
  }
  {
    auto context = MakeContext();
    context.definitions.resize(17);
    EXPECT_FALSE(
        RecheckCatalogDropReview(reviewed, std::move(context), fakes.Services())
            .ok());
  }
}

TEST(CatalogDropRecheck, RejectsAChangedAreaSize) {
  Fakes fakes;
  const CatalogDropReview reviewed = BuildOk(fakes);
  const auto fresh =
      RecheckCatalogDropReview(reviewed, MakeContext(64, 64), fakes.Services());
  ASSERT_FALSE(fresh.ok());
  EXPECT_TRUE(Mentions(fresh.status(), "area size"));
}

TEST(CatalogDropRecheck, RejectsChangedCellsUnderTheFootprint) {
  Fakes fakes;
  const CatalogDropReview reviewed = BuildOk(fakes);
  auto context = MakeContext();
  context.grid[5 * 32 + 4] ^= 1;  // Anchor cell (4, 5).
  const auto fresh =
      RecheckCatalogDropReview(reviewed, std::move(context), fakes.Services());
  ASSERT_FALSE(fresh.ok());
  EXPECT_TRUE(Mentions(fresh.status(), "under the footprint"));
}

TEST(CatalogDropRecheck, RejectsChangedCellsElsewhereInTheArea) {
  Fakes fakes;
  const CatalogDropReview reviewed = BuildOk(fakes);
  auto context = MakeContext();
  context.grid[20 * 32 + 20] ^= 1;
  const auto fresh =
      RecheckCatalogDropReview(reviewed, std::move(context), fakes.Services());
  ASSERT_FALSE(fresh.ok());
  EXPECT_TRUE(Mentions(fresh.status(), "map cells"));
}

TEST(CatalogDropRecheck, RejectsAChangedPlan) {
  Fakes fakes;
  const CatalogDropReview reviewed = BuildOk(fakes);
  fakes.tweak = [](CatalogDropPlan& plan) {
    plan.rgba[0] ^= 0xFF;
  };
  const auto fresh =
      RecheckCatalogDropReview(reviewed, MakeContext(), fakes.Services());
  ASSERT_FALSE(fresh.ok());
  EXPECT_TRUE(Mentions(fresh.status(), "planned pixels"));
}

TEST(CatalogDropRecheck, RefusesAReviewThatWasAlreadyBlocked) {
  Fakes fakes;
  fakes.plan_error = absl::FailedPreconditionError("blocked at review");
  const auto reviewed = BuildCatalogDropReview(
      MakePayload(), MakeTarget(0, 0, 0, 0), MakeContext(), fakes.Services());
  ASSERT_TRUE(reviewed.ok());
  fakes.plan_error = absl::OkStatus();
  const auto fresh =
      RecheckCatalogDropReview(*reviewed, MakeContext(), fakes.Services());
  ASSERT_FALSE(fresh.ok());
  EXPECT_TRUE(Mentions(fresh.status(), "blocked at review"));
  EXPECT_EQ(fakes.plans, 1);  // The blocked review is never re-planned.
}

TEST(CatalogDropRecheck, ARecomputedBlockerStopsThePlacement) {
  Fakes fakes;
  const CatalogDropReview reviewed = BuildOk(fakes);
  fakes.tweak = [](CatalogDropPlan& plan) {
    plan.new_characters = 1;
  };
  EXPECT_FALSE(
      RecheckCatalogDropReview(reviewed, MakeContext(), fakes.Services()).ok());
}

// --- Fingerprint names -----------------------------------------------------------

TEST(CatalogDropStale, NamesTheFirstDifferingMember) {
  Fakes fakes;
  const CatalogDropFingerprint base = BuildOk(fakes).fingerprint;
  EXPECT_FALSE(CatalogDropStaleReason(base, base).has_value());

  const auto reason = [&](auto&& bend) {
    CatalogDropFingerprint other = base;
    bend(other);
    return CatalogDropStaleReason(base, other).value_or("");
  };
  EXPECT_TRUE(absl::StrContains(
      reason([](auto& f) { f.catalog_path = "catalog/page_b.png"; }),
      "catalog page"));
  EXPECT_TRUE(absl::StrContains(reason([](auto& f) { f.source_id = "x"; }),
                                "catalog page"));
  EXPECT_TRUE(absl::StrContains(reason([](auto& f) { f.src_x += 1; }),
                                "catalog page or crop"));
  EXPECT_TRUE(absl::StrContains(reason([](auto& f) { f.src_w += 1; }), "crop"));
  EXPECT_TRUE(
      absl::StrContains(reason([](auto& f) { f.anchor_x += 1; }), "anchor"));
  EXPECT_TRUE(
      absl::StrContains(reason([](auto& f) { f.anchor_y += 1; }), "anchor"));
  EXPECT_TRUE(
      absl::StrContains(reason([](auto& f) { f.map_id += 1; }), "anchor"));
  EXPECT_TRUE(absl::StrContains(reason([](auto& f) { f.parent_map_id += 1; }),
                                "anchor"));
  EXPECT_TRUE(
      absl::StrContains(reason([](auto& f) { f.world += 1; }), "anchor"));
}

}  // namespace
}  // namespace yaze::editor
