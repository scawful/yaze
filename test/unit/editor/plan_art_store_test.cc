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
