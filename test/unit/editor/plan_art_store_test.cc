#include "app/editor/overworld/plan_art_store.h"
#include "app/editor/overworld/plan_art_review.h"

#include <atomic>
#include <iterator>

#include "gtest/gtest.h"

namespace yaze::editor::plan_art {
namespace {
namespace fs = std::filesystem;
using Json = nlohmann::json;

class PlanArtStoreTest : public ::testing::Test {
 protected:
  void SetUp() override {
    static std::atomic<unsigned> next{0};
    root = fs::temp_directory_path() /
           ("yaze-plan-" +
            std::to_string(
                std::chrono::steady_clock::now().time_since_epoch().count()) +
            "-" + std::to_string(next++));
    ASSERT_TRUE(fs::create_directory(root));
    created = true;
    ASSERT_TRUE(store.Load(root).ok());
    file = store.path();
  }
  void TearDown() override {
    std::error_code ec;
    if (created)
      fs::remove_all(root, ec);
  }
  std::string Read() const {
    std::ifstream input(file, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(input), {});
  }
  void Write(const std::string& data) const {
    std::ofstream out(file, std::ios::binary | std::ios::trunc);
    ASSERT_TRUE(out << data);
  }
  Placement Sample() const {
    Placement p;
    p.asset_id = "sample.bank";
    p.catalog_path = "assets/examples/catalog.json";
    p.asset_sha256 = std::string(64, 'b');
    p.src_w = 32;
    p.src_h = 16;
    p.bpp = 4;
    p.map_id = 161;
    p.x = 5;
    p.y = 6;
    p.width = 2;
    p.height = 1;
    p.before = {299, 700};
    p.mask = {1, 0};
    p.palette = 6;
    p.sheets = {68, 78};
    return p;
  }
  Store store;
  fs::path root, file;
  bool created = false;
};

TEST_F(PlanArtStoreTest, SurfaceBriefRequiresCurrentLayerAndSavedBytes) {
  Surface layer{Surface::Kind::kRelocated, 4, 4, true, false,
                std::string(64, 'b')};
  SurfacePlane plane{layer, std::vector<int>(1024, 3), 6, {68, 78}};
  plane.tiles[6 * 32 + 5] = 299;
  plane.tiles[6 * 32 + 6] = 700;
  ASSERT_FALSE(store.SurfaceBrief(plane).ok());
  Store drawing;
  ASSERT_TRUE(drawing.LoadSurface(root, {}, layer).ok());
  auto row = Sample();
  row.surface = layer;
  row.map_id = layer.page;
  ASSERT_TRUE(drawing.Add(row).ok());
  EXPECT_FALSE(drawing.SurfaceBrief(plane).ok());
  ASSERT_TRUE(drawing.SaveSurface(0, layer).ok());
  auto receipt = drawing.SurfaceBrief(plane);
  ASSERT_TRUE(receipt.ok());
  const auto doc = Json::parse(*receipt);
  EXPECT_EQ(doc.at("surface"), layer.Identity());
  EXPECT_EQ(doc.at("revision"), 1);
  EXPECT_EQ(doc.at("count"), 1);
  EXPECT_EQ(doc.at("tiles_sha256"), BeforeSha256(plane.tiles));
  file = drawing.path();
  EXPECT_EQ(doc.at("plan_sha256"), core::ComputeSourceArtifactSha256(Read()));
  auto edited = drawing;
  ASSERT_TRUE(edited.Add(row).ok());
  EXPECT_FALSE(edited.SurfaceBrief(plane).ok());
  auto wrong = plane;
  wrong.target.background = false;
  EXPECT_FALSE(drawing.SurfaceBrief(wrong).ok());
  wrong = plane;
  wrong.tiles[6 * 32 + 6] = 699;
  EXPECT_FALSE(drawing.SurfaceBrief(wrong).ok());
  wrong = plane;
  wrong.sheets[1] = 22;
  EXPECT_FALSE(drawing.SurfaceBrief(wrong).ok());
  Write(Read() + " ");
  EXPECT_FALSE(drawing.SurfaceBrief(plane).ok());
}

TEST_F(PlanArtStoreTest, SurfaceRefreshArchivesExactBytesAndKeepsOrder) {
  for (auto kind : {Surface::Kind::kMinish, Surface::Kind::kRelocated}) {
    const int page = kind == Surface::Kind::kMinish ? 192 : 4;
    Surface old{kind, page, page, false, false, std::string(64, 'a')};
    SurfacePlane plane{old, std::vector<int>(1024, 0), 9, {33, 44}};
    plane.tiles[6 * 32 + 5] = 299;
    plane.tiles[6 * 32 + 6] = 700;
    Store initial;
    ASSERT_TRUE(initial.LoadSurface(root, {}, old).ok());
    for (const auto& id : {"lower", "upper"}) {
      auto p = Sample();
      p.surface = old;
      p.map_id = page;
      p.id = id;
      ASSERT_TRUE(initial.Add(p).ok());
    }
    ASSERT_TRUE(initial.SaveSurface(0, old).ok());
    file = initial.path();
    const auto original = Read();
    const auto archive = initial.OriginalPath();
    plane.target.source_sha256[0] = 'b';
    Store preview;
    ASSERT_FALSE(preview.LoadSurface(root, {}, plane.target).ok());
    ASSERT_TRUE(preview.InspectPreviousSurface(root, {}, plane.target).ok());
    EXPECT_FALSE(preview.BoundTo(old));
    EXPECT_FALSE(preview.SaveSurface(1, old).ok());
    EXPECT_FALSE(preview.Remove("upper").ok());
    EXPECT_TRUE(preview.CheckRefresh(plane).ok());
    auto changed = plane;
    changed.tiles[6 * 32 + 6] = 701;  // Transparent half of the crop.
    EXPECT_FALSE(preview.ConfirmRefresh(changed, plane.target).ok());
    changed = plane;
    changed.target.source_sha256[2] = 'c';
    EXPECT_FALSE(preview.ConfirmRefresh(changed, plane.target).ok());
    changed = plane;
    changed.target.background = true;
    EXPECT_FALSE(preview.CheckRefresh(changed).ok());
    EXPECT_FALSE(fs::exists(archive));
    EXPECT_EQ(Read(), original);
    ASSERT_TRUE(preview.ConfirmRefresh(plane, plane.target).ok());
    EXPECT_TRUE(preview.BoundTo(plane.target));
    Store reopened;
    ASSERT_TRUE(reopened.LoadSurface(root, {}, plane.target).ok());
    ASSERT_EQ(reopened.revision(), 2u);
    auto expected = initial.placements();
    for (auto& p : expected) {
      p.surface = plane.target;
      p.palette = plane.palette;
      p.sheets = plane.sheets;
    }
    EXPECT_EQ(reopened.placements(), expected);
    EXPECT_FALSE(initial.SaveSurface(1, old).ok());
    file = archive;
    EXPECT_EQ(Read(), original);
  }
}

TEST_F(PlanArtStoreTest, SurfaceRefreshRefusesArchiveAndRevisionConflicts) {
  Surface old{Surface::Kind::kMinish, 192, 192, false, false,
              std::string(64, 'a')};
  SurfacePlane plane{old, std::vector<int>(1024, 0), 3, {5}};
  Store initial;
  ASSERT_TRUE(initial.LoadSurface(root, {}, old).ok());
  ASSERT_TRUE(initial.SaveSurface(0, old).ok());
  plane.target.source_sha256[0] = 'f';
  Store preview;
  ASSERT_TRUE(preview.InspectPreviousSurface(root, {}, plane.target).ok());
  file = preview.OriginalPath();
  Write("unrelated drawing");
  EXPECT_FALSE(preview.ConfirmRefresh(plane, plane.target).ok());
  EXPECT_EQ(Read(), "unrelated drawing");
  ASSERT_TRUE(initial.CheckSaved(1).ok());
  ASSERT_TRUE(initial.SaveSurface(1, old).ok());
  EXPECT_FALSE(preview.CheckRefresh(plane).ok());
  EXPECT_FALSE(preview.ConfirmRefresh(plane, plane.target).ok());
  EXPECT_TRUE(initial.CheckSaved(2).ok());
}

TEST_F(PlanArtStoreTest, SurfaceCaptureUsesOnlyResolvedCells) {
  for (auto kind : {Surface::Kind::kMinish, Surface::Kind::kRelocated}) {
    const int page = kind == Surface::Kind::kMinish ? 0xcf : 0x94;
    Surface target{kind, page, page, false, false, std::string(64, 'a')};
    SurfacePlane plane{target, std::vector<int>(1024, 11), 7, {22, 31}};
    plane.tiles.back() = 47;
    auto p = Sample();
    p.x = p.y = 31;
    const auto old = p;
    EXPECT_FALSE(plane.Capture(target, p).ok());
    EXPECT_EQ(p, old);
    p.x = 30;
    ASSERT_TRUE(plane.Capture(target, p).ok());
    EXPECT_EQ(p.before, (std::vector<int>{11, 47}));
    EXPECT_EQ(p.sheets, plane.sheets);
    EXPECT_EQ(p.palette, 7);
    EXPECT_EQ(p.map_id, page);
    EXPECT_EQ(p.surface, target);
    const auto captured = p;
    p.x = 31;
    p.width = 1;
    ASSERT_TRUE(plane.Capture(target, p).ok());
    EXPECT_EQ(p.before, (std::vector<int>{47}));
    p = captured;
    plane.target.source_sha256[0] = 'b';
    EXPECT_FALSE(plane.Capture(target, p).ok());
    plane.target = target;
    plane.tiles.pop_back();
    EXPECT_FALSE(plane.Capture(target, p).ok());
    EXPECT_EQ(p, captured);
  }
}

TEST_F(PlanArtStoreTest, SurfaceDrawingsStayOutOfPlayablePlans) {
  auto p = Sample();
  p.id = "first";
  p.map_id = 0x94;
  ASSERT_TRUE(store.Add(p).ok());
  ASSERT_TRUE(store.Save().ok());
  const auto ordinary = Read();
  const std::string sha(64, 'a');
  using Kind = Surface::Kind;
  const Surface overlay{Kind::kRelocated, 0x94, 0x94, true, false, sha};
  const Surface cases[] = {overlay,
                           {Kind::kRelocated, 0x94, 0x94, false, false, sha},
                           {Kind::kRelocated, 5, 0x94, true, false, sha},
                           {Kind::kRelocated, 5, 0x94, true, true, sha},
                           {Kind::kRelocated, 5, 0x94, false, true, sha},
                           {Kind::kLegacy, 5, 0x94, true, false, sha},
                           {Kind::kLegacy, 5, 0x94, false, false, sha},
                           {Kind::kMinish, 0xc0, 0xc0, false, false, sha},
                           {Kind::kMinish, 0xcf, 0xcf, false, false, sha}};
  std::set<fs::path> paths{file};
  for (const auto& destination : cases) {
    SCOPED_TRACE(destination.Key());
    Store layer;
    ASSERT_TRUE(layer.LoadSurface(root, {}, destination).ok());
    EXPECT_TRUE(layer.BoundTo(destination));
    EXPECT_FALSE(layer.BoundTo(std::nullopt));
    ASSERT_TRUE(paths.insert(layer.path()).second);
    ASSERT_TRUE(layer.placements().empty());
    ASSERT_FALSE(layer.Add(p).ok());
    auto item = p;
    item.surface = destination;
    item.map_id = destination.page;
    const auto detached = detail::Encode(item);
    ASSERT_EQ(detached.at("surface"), destination.Identity());
    Placement ordinary_stamp;
    EXPECT_FALSE(detail::Decode(detached, ordinary_stamp));
    Placement recovered;
    ASSERT_TRUE(detail::DecodeSurfaceRecovery(detached, recovered, destination));
    EXPECT_EQ(recovered, item);
    EXPECT_FALSE(detail::DecodeSurfaceRecovery(detail::Encode(p), recovered,
                                               destination));
    for (const auto& foreign : cases) {
      if (foreign != destination)
        EXPECT_FALSE(detail::DecodeSurfaceRecovery(detached, recovered, foreign));
    }
    auto invalid = detached;
    invalid["surface"]["page"] = static_cast<double>(destination.page);
    EXPECT_FALSE(detail::DecodeSurfaceRecovery(invalid, recovered, destination));
    invalid = detached;
    invalid["surface"]["extra"] = 1;
    EXPECT_FALSE(detail::DecodeSurfaceRecovery(invalid, recovered, destination));
    invalid = detached;
    invalid["before_sha256"] = std::string(64, '0');
    EXPECT_FALSE(detail::DecodeSurfaceRecovery(invalid, recovered, destination));
    EXPECT_EQ(recovered, item);
    EXPECT_TRUE(detail::Decode(detail::Encode(p), ordinary_stamp));
    EXPECT_EQ(ordinary_stamp, p);
    EXPECT_FALSE(store.Update(item).ok());
    ASSERT_TRUE(layer.Add(item).ok());
    EXPECT_FALSE(layer.RemoveSnapshot(p).ok());
    EXPECT_FALSE(store.RemoveSnapshot(item).ok());
    auto moved = item;
    ++moved.x;
    EXPECT_FALSE(layer.RemoveSnapshot(moved).ok());
    EXPECT_FALSE(layer.Update(moved).ok());
    EXPECT_FALSE(layer.Remove(item.id).ok());
    EXPECT_FALSE(layer.UpdateSnapshot(p, moved).ok());
    EXPECT_FALSE(layer.UpdateSnapshot(item, p).ok());
    ASSERT_TRUE(layer.UpdateSnapshot(item, moved).ok());
    EXPECT_FALSE(layer.UpdateSnapshot(item, item).ok());
    ASSERT_TRUE(layer.UpdateSnapshot(moved, item).ok());
    auto top = item;
    top.id = "second";
    ASSERT_TRUE(layer.Add(top).ok());
    ASSERT_TRUE(layer.RemoveSnapshot(item).ok());
    ASSERT_TRUE(layer.Add(item, 0).ok());
    EXPECT_FALSE(layer.Save().ok());
    EXPECT_FALSE(fs::exists(layer.path()));
    ASSERT_TRUE(layer.SaveSurface(0, destination).ok());
    Store reopened;
    ASSERT_TRUE(reopened.LoadSurface(root, {}, destination).ok());
    EXPECT_TRUE(layer.SameSavedDocument(reopened));
    EXPECT_EQ(reopened.placements(), (std::vector<Placement>{item, top}));
    Review review{item, 1};
    EXPECT_EQ(review.Check(reopened, {}).code(),
              absl::StatusCode::kFailedPrecondition);
    auto changed = destination;
    changed.source_sha256[0] = 'b';
    EXPECT_EQ(changed.Key(), destination.Key());
    EXPECT_FALSE(detail::DecodeSurfaceRecovery(detached, recovered, changed));
    EXPECT_FALSE(reopened.BoundTo(changed));
    EXPECT_FALSE(reopened.SaveSurface(1, changed).ok());
    Store wrong = reopened;
    EXPECT_FALSE(wrong.LoadSurface(root, {}, changed).ok());
    EXPECT_TRUE(wrong.path().empty());
    EXPECT_TRUE(wrong.placements().empty());
    EXPECT_EQ(wrong.revision(), 0u);
    EXPECT_FALSE(wrong.BoundTo(destination));
    EXPECT_FALSE(wrong.CheckSaved(1).ok());
    EXPECT_FALSE(wrong.SaveSurface(1, destination).ok());
    EXPECT_FALSE(wrong.SameSavedDocument(reopened));
    ASSERT_TRUE(wrong.LoadSurface(root, {}, destination).ok());
    EXPECT_TRUE(wrong.SameSavedDocument(reopened));
    EXPECT_TRUE(layer.CheckSaved(1).ok());
    ASSERT_TRUE(layer.RemoveSnapshot(top).ok());
    ASSERT_TRUE(layer.SaveSurface(1, destination).ok());
    EXPECT_FALSE(reopened.SaveSurface(1, destination).ok());
    EXPECT_EQ(reopened.placements().size(), 2u);
    EXPECT_EQ(Read(), ordinary);
  }
  // Revisit each document after its sibling was edited at the same cell.
  for (const auto& destination : cases) {
    SCOPED_TRACE(destination.Key());
    Store reopened;
    ASSERT_TRUE(reopened.LoadSurface(root, {}, destination).ok());
    ASSERT_EQ(reopened.placements().size(), 1u);
    EXPECT_EQ(reopened.placements().front().surface, destination);
    EXPECT_EQ(reopened.revision(), 2u);
  }
}

TEST_F(PlanArtStoreTest, SurfaceLimitsAndHostChangesFailClosed) {
  Surface screen{Surface::Kind::kLegacy, 5, 0x80, false, false,
                 std::string(64, 'a')};
  for (int id : {0, 0x7f, 0x80, 0x9f, 0xa0, 0xbf}) {
    screen.source = id;
    EXPECT_EQ(screen.Valid(), id >= 0x80 && id < 0xa0);
  }
  screen.source = screen.page = 0x94;
  EXPECT_FALSE(screen.Valid());
  screen.kind = Surface::Kind::kRelocated;
  EXPECT_TRUE(screen.Valid());
  for (int id : {0xff, 0xffff}) {
    screen.source = id;
    EXPECT_FALSE(screen.Valid());
  }
  screen.source = 0x94;
  screen.source_sha256 = std::string(64, 'A');
  EXPECT_FALSE(screen.Valid());
  screen.source_sha256 = std::string(63, 'a');
  EXPECT_FALSE(screen.Valid());
  const Surface target{Surface::Kind::kMinish, 0xcf, 0xcf, false, false,
                       std::string(64, 'f')};
  Store plan;
  auto bad = target;
  bad.page = bad.source = 0xd0;
  EXPECT_FALSE(plan.LoadSurface(root, {}, bad).ok());
  bad.page = bad.source = 0xbf;
  EXPECT_FALSE(plan.LoadSurface(root, {}, bad).ok());
  ASSERT_TRUE(plan.LoadSurface(root, {}, target).ok());
  auto item = Sample();
  item.surface = target;
  item.map_id = 0xc0;
  EXPECT_FALSE(plan.Add(item).ok());
  item.map_id = 0xcf;
  item.x = item.y = 31;
  EXPECT_FALSE(plan.Add(item).ok());
  item.x = 30;
  ASSERT_TRUE(plan.Add(item).ok());
  ASSERT_TRUE(plan.SaveSurface(0, target).ok());
  EXPECT_FALSE(store.SaveSurface(0, target).ok());
  auto failed = plan;
  EXPECT_FALSE(failed.LoadSurface(root, {}, bad).ok());
  EXPECT_TRUE(failed.path().empty());
  EXPECT_TRUE(failed.placements().empty());
  EXPECT_EQ(failed.revision(), 0u);
  for (bool weather : {false, true}) {
    auto invalid = target;
    invalid.weather = weather;
    invalid.background = !weather;
    EXPECT_FALSE(invalid.Valid());
  }
  file = plan.path();
  auto doc = Json::parse(Read());
  doc["placements"][0]["map_id"] = 0xc0;
  Write(doc.dump());
  Store reader;
  EXPECT_FALSE(reader.LoadSurface(root, {}, target).ok());
  EXPECT_FALSE(plan.SaveSurface(1, target).ok());
}

TEST_F(PlanArtStoreTest, RestoreOverlappingStampKeepsPaintOrderAfterReopen) {
  for (const char* id : {"ground", "wall", "vine"}) {
    auto p = Sample();
    p.id = id;
    p.asset_id = id;
    ASSERT_TRUE(store.Add(p).ok());
  }
  ASSERT_TRUE(store.Save().ok());
  const auto original = store.placements();
  ASSERT_TRUE(store.Remove("wall").ok());
  ASSERT_TRUE(store.Save().ok());
  EXPECT_FALSE(store.Add(original[1], 3).ok());
  ASSERT_EQ(store.placements().size(), 2u);
  auto restored = store.Add(original[1], 1);
  ASSERT_TRUE(restored.ok());
  EXPECT_EQ(*restored, "wall");
  ASSERT_TRUE(store.Save().ok());
  Store reopened;
  ASSERT_TRUE(reopened.Load(root).ok());
  ASSERT_EQ(reopened.placements(), original);
  EXPECT_EQ(reopened.placements().back().id, "vine");
}

TEST_F(PlanArtStoreTest, ReviewedRowsCannotBePlacedEvenWithMatchingCells) {
  ASSERT_TRUE(store.Add(Sample()).ok());
  const CatalogDropCell first{161, {5, 6, 299, 400}};
  for (const char* state : {"blocked", "resolved", "pending"}) {
    auto item = store.placements().front();
    item.state = state;
    item.reason = item.state == "pending" ? "" : "Palette reviewed";
    ASSERT_TRUE(store.Update(item).ok());
    ASSERT_TRUE(store.Save().ok());
    const auto before = Read();
    const Review review{item, store.revision()};
    const auto status = review.Check(store, {first});
    if (item.state == "pending") {
      EXPECT_TRUE(status.ok());
    } else {
      EXPECT_TRUE(absl::IsFailedPrecondition(status));
    }
    EXPECT_EQ(Read(), before);
  }
}

TEST_F(PlanArtStoreTest, ReviewBindsActualCropToSavedPaletteAndPixels) {
  auto item = Sample();
  item.asset_sha256 =
      "e5030ab8e82f900e2b8a7beefcebddb3baa31098d3ac8cd3fe69b959470d6233";
  ASSERT_TRUE(store.Add(item).ok());
  ASSERT_TRUE(store.Save().ok());
  const Review review{store.placements().front(), store.revision()};
  CatalogAssetPreview art;
  art.width = 32;
  art.height = 16;
  art.bpp = 4;
  art.palette = {0, 31};
  for (int i = 0; i < 512; ++i)
    art.indexed_pixels.push_back(i % 32 < 16 ? 1 : 0);
  ASSERT_TRUE(review.CheckCrop(art).ok());
  art.palette[1] = 32;
  EXPECT_TRUE(absl::IsAborted(review.CheckCrop(art)));
  art.palette[1] = 31;
  art.indexed_pixels[7] = 0;
  EXPECT_TRUE(absl::IsAborted(review.CheckCrop(art)));
  art.indexed_pixels[7] = 1;
  art.bpp = 3;
  EXPECT_TRUE(absl::IsAborted(review.CheckCrop(art)));
  art.bpp = 4;
  EXPECT_TRUE(review.CheckCrop(art).ok());
  art.indexed_pixels.pop_back();
  EXPECT_FALSE(review.CheckCrop(art).ok());
  art.is_rgba = true;
  art.rgba_pixels.resize(2048);
  EXPECT_TRUE(absl::IsFailedPrecondition(review.CheckCrop(art)));
  EXPECT_TRUE(store.CheckSaved(review.revision).ok());
}

TEST_F(PlanArtStoreTest, PlaceRequiresExactSavedSketchAndOpaqueCells) {
  ASSERT_TRUE(store.Add(Sample()).ok());
  ASSERT_TRUE(store.Save().ok());
  const Review review{store.placements().front(), store.revision()};
  const CatalogDropCell first{161, {5, 6, 299, 400}};
  const CatalogDropCell hole{161, {6, 6, 700, 401}};
  EXPECT_TRUE(review.Check(store, {first}).ok());
  EXPECT_FALSE(review.Check(store, {}).ok());
  EXPECT_FALSE(review.Check(store, {first, hole}).ok());
  EXPECT_FALSE(review.Check(store, {first, first}).ok());
  auto different = first;
  different.map_id = 160;
  EXPECT_FALSE(review.Check(store, {different}).ok());
  different = first;
  different.cell.expected = 298;
  EXPECT_FALSE(review.Check(store, {different}).ok());
  different = first;
  different.cell.x = 4;
  EXPECT_FALSE(review.Check(store, {different}).ok());
  const auto bytes = Read();
  Write(bytes + " ");
  EXPECT_TRUE(absl::IsAborted(review.Check(store, {first})));
  EXPECT_EQ(Read(), bytes + " ");
  Write(bytes);
  Store peer;
  ASSERT_TRUE(peer.Load(root).ok());
  ASSERT_TRUE(peer.Remove(review.placement.id).ok());
  ASSERT_TRUE(peer.Save().ok());
  EXPECT_TRUE(absl::IsAborted(review.Check(store, {first})));
  ASSERT_TRUE(store.Load(root).ok());
  EXPECT_TRUE(absl::IsAborted(review.Check(store, {first})));
  ASSERT_TRUE(store.Add(review.placement).ok());
  ASSERT_TRUE(store.Save().ok());
  EXPECT_TRUE(absl::IsAborted(review.Check(store, {first})));
  const Review current{store.placements().front(), store.revision()};
  EXPECT_TRUE(current.Check(store, {first}).ok());
}

TEST_F(PlanArtStoreTest, RoundTripTwoMovesRemoveAndRestoreMissingSource) {
  EXPECT_TRUE(fs::is_empty(root));
  EXPECT_EQ(store.revision(), 0u);
  ASSERT_TRUE(store.placements().empty());
  auto id = store.Add(Sample());
  ASSERT_TRUE(id.ok()) << id.status();
  auto original = store.placements().front();
  EXPECT_EQ(original.id, *id);
  ASSERT_TRUE(store.Save(0).ok());
  const auto doc = Json::parse(Read());
  EXPECT_EQ(doc["schema"], "yaze.plan_art.v1");
  EXPECT_EQ(doc["placements"][0]["before_sha256"],
            "5fac2ddab79e0e92dd2c15835d2052b8b2e7e535df79cf7f7cb21aced723e42e");
  auto move = original;
  for (int x : {11, 17}) {
    move.x = x;
    move.before = {x, 0};
    ASSERT_TRUE(store.Update(move).ok());
    ASSERT_TRUE(store.Save().ok());
  }
  ASSERT_TRUE(store.Remove(*id).ok());
  ASSERT_TRUE(store.Save(3).ok());
  EXPECT_TRUE(store.placements().empty());
  ASSERT_TRUE(store.Add(move).ok());
  EXPECT_FALSE(store.Add(move).ok());
  ASSERT_TRUE(store.Save(4).ok());
  Store reopened;
  ASSERT_TRUE(reopened.Load(root).ok());
  ASSERT_EQ(reopened.placements().size(), 1u);
  EXPECT_EQ(reopened.placements().front(), move);
  EXPECT_EQ(reopened.revision(), 5u);
  EXPECT_FALSE(fs::exists(root / original.catalog_path));
  move.state = "blocked";
  move.reason = "Missing source";
  ASSERT_TRUE(reopened.Update(move).ok());
  ASSERT_TRUE(reopened.Save().ok());
  ASSERT_TRUE(store.Load(root).ok());
  EXPECT_EQ(store.placements().front(), move);
  EXPECT_FALSE(fs::exists(root / "rom"));
  EXPECT_FALSE(
      fs::exists(file.parent_path().parent_path() / "proposal-queue.json"));
}

TEST_F(PlanArtStoreTest, CopiedBriefIdentifiesExactSavedBytes) {
  Store same;
  ASSERT_TRUE(same.Load(root).ok());
  EXPECT_FALSE(store.SameSavedDocument(same));
  EXPECT_FALSE(store.SavedDigest(0).ok());
  ASSERT_TRUE(store.Add(Sample()).ok());
  ASSERT_TRUE(store.Save().ok());
  const auto initial = Read();
  const auto digest = store.SavedDigest(1);
  ASSERT_TRUE(digest.ok());
  EXPECT_EQ(*digest, core::ComputeSourceArtifactSha256(initial));
  EXPECT_TRUE(absl::IsAborted(store.SavedDigest(2).status()));
  ASSERT_TRUE(same.Load(root).ok());
  EXPECT_TRUE(store.SameSavedDocument(same));
  Write(initial + " ");
  EXPECT_TRUE(absl::IsAborted(store.SavedDigest(1).status()));
  Store reopened;
  ASSERT_TRUE(reopened.Load(root).ok());
  const auto replacement = reopened.SavedDigest(1);
  ASSERT_TRUE(replacement.ok());
  EXPECT_NE(*replacement, *digest);
  EXPECT_FALSE(store.SameSavedDocument(reopened));
  EXPECT_EQ(Read(), initial + " ");
}

TEST_F(PlanArtStoreTest, RefusesStaleRevisionAndSameRevisionEdits) {
  Store other;
  ASSERT_TRUE(other.Load(root).ok());
  ASSERT_TRUE(store.Add(Sample()).ok());
  ASSERT_TRUE(other.Add(Sample()).ok());
  ASSERT_TRUE(store.Save().ok());
  const auto initial = Read();
  EXPECT_TRUE(absl::IsAborted(other.Save()));
  EXPECT_TRUE(absl::IsAborted(store.Save(0)));
  EXPECT_EQ(Read(), initial);
  EXPECT_EQ(other.placements().size(), 1u);
  ASSERT_TRUE(other.Load(root).ok());
  auto edit = other.placements().front();
  edit.x++;
  ASSERT_TRUE(other.Update(edit).ok());
  Write(initial + " ");
  EXPECT_TRUE(absl::IsAborted(other.Save(1)));
  EXPECT_EQ(Read(), initial + " ");
  EXPECT_EQ(other.placements().front(), edit);
  EXPECT_EQ(other.revision(), 1u);
  Write(initial);
  ASSERT_TRUE(store.Save().ok());
  EXPECT_TRUE(absl::IsAborted(other.Save()));
}

TEST_F(PlanArtStoreTest, RejectsAmbiguousFieldsWithoutReplacingTheFile) {
  ASSERT_TRUE(store.Add(Sample()).ok());
  ASSERT_TRUE(store.Add(Sample()).ok());
  ASSERT_TRUE(store.Save().ok());
  const auto original = Read();
  ASSERT_TRUE(store.Load(root).ok());
  EXPECT_EQ(store.placements().size(), 2u);
  const auto reject = [&](const std::string& input) {
    Write(input);
    EXPECT_TRUE(absl::IsDataLoss(store.Load(root)));
    EXPECT_FALSE(store.Save().ok());
    EXPECT_EQ(Read(), input);
  };
  reject(std::string(R"({"revision":99,)") + original.substr(1));
  auto nested = original;
  const auto key = nested.find("\"map_id\"");
  ASSERT_NE(key, std::string::npos);
  // JSON escaping must not hide a second spelling of the same key.
  nested.insert(key, R"("map_\u0069d":0,)");
  reject(nested);
  reject(original + std::string(1, '\0') + "{}");
  Write(original);
  ASSERT_TRUE(store.Load(root).ok());
  EXPECT_EQ(store.placements().size(), 2u);
}

TEST_F(PlanArtStoreTest, RejectsBadIntentAndDoesNotOverwriteUnknownData) {
  ASSERT_TRUE(store.Add(Sample()).ok());
  ASSERT_TRUE(store.Save().ok());
  const auto bytes = Read();
  auto bad = Sample();
  bad.x = 31;
  EXPECT_FALSE(store.Add(bad).ok());
  bad = Sample();
  bad.src_h = 17;
  EXPECT_FALSE(store.Add(bad).ok());
  bad = Sample();
  bad.mask = {0, 0};
  EXPECT_FALSE(store.Add(bad).ok());
  bad = Sample();
  bad.before = {4096, 0};
  EXPECT_FALSE(store.Add(bad).ok());
  bad = Sample();
  bad.asset_sha256 = "short";
  EXPECT_FALSE(store.Add(bad).ok());
  bad = Sample();
  bad.map_id = 192;
  EXPECT_FALSE(store.Add(bad).ok());
  EXPECT_EQ(store.placements().size(), 1u);
  const auto reject = [&](std::string text) {
    Write(text);
    EXPECT_FALSE(store.Load(root).ok());
    EXPECT_FALSE(store.Save().ok());
    EXPECT_EQ(Read(), text);
  };
  reject("{");
  for (int test = 0; test < 9; ++test) {
    auto doc = Json::parse(bytes);
    auto& p = doc["placements"][0];
    switch (test) {
      case 0:
        p["before"][1] = 1;
        break;
      case 1:
        p["x"] = 4294967301ULL;
        break;
      case 2:
        p["mask"] = {1, 2};
        break;
      case 3:
        doc["revision"] = 0;
        break;
      case 4:
        p["state"] = "apply";
        break;
      case 5:
        doc["placements"].push_back(Json(p));
        break;
      case 6:
        doc["schema"] = "yaze.plan_art.v2";
        break;
      case 7:
        p["new_field"] = true;
        break;
      case 8:
        p["width"] = 2.0;
        break;
    }
    reject(doc.dump());
  }
}

TEST_F(PlanArtStoreTest, HonorsProjectLocalProposalDirectoryAndLinks) {
  Store custom;
  EXPECT_FALSE(custom.Load(root, root.parent_path()).ok());
  ASSERT_TRUE(custom.Load(root, root / "reviews").ok());
  auto p = Sample();
  p.mask.clear();
  ASSERT_TRUE(custom.Add(p).ok());
  EXPECT_EQ(custom.placements().front().mask, (std::vector<int>{1, 1}));
  ASSERT_TRUE(custom.Save().ok());
  EXPECT_EQ(custom.path(),
            fs::canonical(root) / "reviews" / "plan-art" / "placements.json");
  EXPECT_FALSE(fs::exists(file));
  std::error_code ec;
  fs::create_directory_symlink(root / "reviews", root / ".workspace", ec);
  if (ec)
    GTEST_SKIP() << "Directory links unavailable";
  EXPECT_FALSE(store.Save().ok());
  EXPECT_FALSE(store.Load(root).ok());
  EXPECT_FALSE(fs::exists(root / "reviews" / "proposals"));
}
}  // namespace
}  // namespace yaze::editor::plan_art
