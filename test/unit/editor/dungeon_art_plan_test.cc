#include "app/editor/dungeon/dungeon_art_picker.h"

#include <chrono>
#include <cstdlib>
#include "absl/cleanup/cleanup.h"
#include "gtest/gtest.h"

namespace yaze::editor::dungeon_art {
namespace {
class DungeonArtPlanTest : public testing::Test {
 protected:
  fs::path dir =
      fs::temp_directory_path() /
      ("yaze-art-" +
       std::to_string(
           std::chrono::steady_clock::now().time_since_epoch().count()));
  void SetUp() override { ASSERT_TRUE(fs::create_directory(dir)); }
  void TearDown() override { fs::remove_all(dir); }
  Stamp sample{"fixture", std::string(64, 'a'), 8, 8, 24, 16, 488, 496};
};

TEST_F(DungeonArtPlanTest, MoveUndoRedoSaveReopenAndIsolateRooms) {
  Plan p;
  ASSERT_TRUE(p.Open(dir, {}, 0x38, "dry").ok());
  EXPECT_TRUE(fs::is_empty(dir));
  ASSERT_TRUE(p.Edit({sample}));
  auto moved = sample;
  moved.x = 136;
  ASSERT_TRUE(p.Edit({moved}));
  moved.y = 112;
  ASSERT_TRUE(p.Edit({moved}));
  p.Undo();
  EXPECT_EQ(p.items().front().y, 496);
  p.Redo();
  EXPECT_EQ(p.items().front(), moved);
  EXPECT_FALSE(p.Save("flooded").ok());
  EXPECT_TRUE(p.dirty());
  ASSERT_TRUE(p.Save("dry").ok());
  Plan reopened;
  ASSERT_TRUE(reopened.Open(dir, {}, 0x38, "dry").ok());
  EXPECT_EQ(reopened.items(), p.items());
  EXPECT_FALSE(reopened.dirty());
  EXPECT_FALSE(reopened.Open(dir, {}, 0x38, "changed").ok());
  ASSERT_TRUE(reopened.Open(dir, {}, 0x77, "dry").ok());
  EXPECT_TRUE(reopened.items().empty());
}

TEST_F(DungeonArtPlanTest, RefuseConflictsOutsideRootAndOverflow) {
  Plan a, b;
  EXPECT_FALSE(a.Open(dir, "../escape", 1, "a").ok());
  ASSERT_TRUE(a.Open(dir, {}, 1, "a").ok());
  ASSERT_TRUE(b.Open(dir, {}, 1, "a").ok());
  ASSERT_TRUE(a.Edit({sample}));
  ASSERT_TRUE(a.Save("a").ok());
  sample.x += 8;
  EXPECT_FALSE(b.Edit({sample}));
  sample.x = 1;
  EXPECT_FALSE(b.Edit({sample}));
  sample.x = 8;
  ASSERT_TRUE(b.Edit({sample}));
  EXPECT_FALSE(b.Save("a").ok());
  EXPECT_TRUE(b.dirty());
  EXPECT_TRUE(b.Open(dir, {}, 1, "a").ok());
  EXPECT_EQ(b.items(), a.items());
}

TEST_F(DungeonArtPlanTest, AmbiguousPlanRetainsDraftAndOriginalBytes) {
  Plan plan;
  ASSERT_TRUE(plan.Open(dir, {}, 56, "dry").ok());
  ASSERT_TRUE(plan.Edit({sample}));
  ASSERT_TRUE(plan.Save("dry").ok());
  auto moved = sample;
  moved.x = 120;
  ASSERT_TRUE(plan.Edit({moved}));
  const auto file = dir / ".workspace/proposals/dungeon-plan-art/room-56.json";
  auto read = [&] {
    std::ifstream in(file, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), {});
  };
  const auto original = read();
  ASSERT_FALSE(original.empty());
  auto duplicate = original;
  auto key = duplicate.find("\"x\"");
  ASSERT_NE(key, std::string::npos);
  duplicate.insert(key, R"("x":8,)");
  for (const auto& text : {duplicate, original + std::string(1, '\0') + "{}"}) {
    std::ofstream(file, std::ios::binary | std::ios::trunc) << text;
    EXPECT_TRUE(absl::IsDataLoss(plan.Open(dir, {}, 56, "dry")));
    ASSERT_EQ(plan.items().size(), 1u);
    EXPECT_EQ(plan.items().front(), moved);
    EXPECT_TRUE(plan.dirty());
    EXPECT_TRUE(absl::IsAborted(plan.Save("dry")));
    EXPECT_EQ(read(), text);
  }
}

TEST_F(DungeonArtPlanTest, RefusesPathTraversalAndMalformedFile) {
  Plan p;
  auto path = dir / ".workspace/proposals/dungeon-plan-art";
  fs::create_directories(path);
  auto file = path / "room-56.json";
  std::ofstream(file) << "invalid";
  EXPECT_FALSE(p.Open(dir, {}, 56, "zora").ok());
  std::error_code ec;
  fs::remove(file);
  fs::create_symlink(dir / "other", file, ec);
  if (!ec)
    EXPECT_FALSE(p.Open(dir, {}, 56, "zora").ok());
}

TEST_F(DungeonArtPlanTest, SaveRefusesMissingLibraryAndKeepsMoveHistory) {
  Picker picker;
  ASSERT_TRUE(picker.plan.Open(dir, {}, 56, "dry").ok());
  auto a = std::make_unique<Art>();
  a->catalog = dir / "absent.catalog.json";
  a->source_id = "fixture";
  a->digest = sample.digest;
  a->width = 64;
  a->height = 64;
  ASSERT_TRUE(a->Matches(sample));
  picker.art.emplace(sample.asset, std::move(a));
  ASSERT_TRUE(picker.plan.Edit({sample}));
  auto moved = sample;
  moved.x = 72;
  ASSERT_TRUE(picker.plan.Edit({moved}));
  EXPECT_FALSE(picker.SavePlan("dry").ok());
  EXPECT_TRUE(picker.plan.dirty());
  EXPECT_EQ(picker.plan.items().front(), moved);
  EXPECT_TRUE(fs::is_empty(dir));
  picker.plan.Undo();
  EXPECT_EQ(picker.plan.items().front(), sample);
  picker.plan.Redo();
  EXPECT_EQ(picker.plan.items().front(), moved);
}

TEST_F(DungeonArtPlanTest, RoomCanvasClickPlacesAndMovesWithoutTouchingRoom) {
  auto* ctx = ImGui::CreateContext();
  absl::Cleanup cleanup = [&] {
    ImGui::DestroyContext(ctx);
  };
  auto& io = ImGui::GetIO();
  io.IniFilename = nullptr;
  io.DisplaySize = {960, 900};
  io.DeltaTime = 1.f / 60;
  io.ConfigInputTrickleEventQueue = false;
  io.Fonts->AddFontDefault();
  io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
  Picker picker;
  gfx::Bitmap base;
  picker.brush = sample;
  picker.armed = true;
  auto frame = [&](float x, float y, bool down) {
    io.AddMousePosEvent(x, y);
    io.AddMouseButtonEvent(0, down);
    ImGui::NewFrame();
    ImGui::SetNextWindowPos({0, 0});
    ImGui::SetNextWindowSize({600, 800});
    ImGui::Begin("Test");
    picker.Canvas(base);
    ImGui::End();
    ImGui::Render();
  };
  frame(150, 150, false);
  frame(150, 150, true);
  frame(150, 150, false);
  ASSERT_EQ(1, picker.plan.items().size());
  auto first = picker.plan.items().front();
  EXPECT_EQ(0, first.x % 8);
  EXPECT_EQ(0, first.y % 8);
  picker.moving = 0;
  picker.armed = true;
  frame(260, 260, true);
  frame(260, 260, false);
  ASSERT_EQ(1, picker.plan.items().size());
  EXPECT_NE(first, picker.plan.items().front());
  picker.plan.Undo();
  EXPECT_EQ(first, picker.plan.items().front());
  EXPECT_EQ(base.size(), 0);
}

TEST_F(DungeonArtPlanTest, RealCatalogWhenAvailable) {
  const char* path = std::getenv("YAZE_TEST_MINISH_CATALOG");
  if (!path)
    GTEST_SKIP() << "Set YAZE_TEST_MINISH_CATALOG";
  Picker p;
  ASSERT_TRUE(p.LoadLibrary(path)) << p.status;
  std::cout << "dungeon assets " << p.art.size() << " groups "
            << p.groups.size() << std::endl;
  for (auto g : {"Cave of Flames", "Temple of Droplets", "Deepwood Shrine",
                 "Palace of Winds"})
    EXPECT_TRUE(p.groups.count(g)) << g;
  auto id = "minish.mc-templeofdroplets-upper";
  ASSERT_TRUE(p.art.count(id));
  p.Select(id);
  EXPECT_FALSE(p.armed);
  auto& a = *p.art.at(id);
  EXPECT_EQ(a.width, 256);
  EXPECT_EQ(a.height, 128);
  p.brush.sx = 8;
  p.brush.w = 24;
  p.brush.h = 32;
  EXPECT_TRUE(a.Matches(p.brush));
  p.brush.digest = std::string(64, '0');
  EXPECT_FALSE(a.Matches(p.brush));
}
TEST_F(DungeonArtPlanTest, DragCropOnActualSheetAndReopenPlan) {
  const char* path = std::getenv("YAZE_TEST_MINISH_CATALOG");
  if (!path)
    GTEST_SKIP() << "Set YAZE_TEST_MINISH_CATALOG";
  auto* ctx = ImGui::CreateContext();
  absl::Cleanup cleanup = [&] {
    gfx::Arena::Get().ClearTextureQueue();
    ImGui::DestroyContext(ctx);
  };
  auto& io = ImGui::GetIO();
  io.IniFilename = nullptr;
  io.DisplaySize = {960, 900};
  io.DeltaTime = 1.f / 60;
  io.ConfigInputTrickleEventQueue = false;
  io.Fonts->AddFontDefault();
  io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
  Picker p;
  ASSERT_TRUE(p.LoadLibrary(path)) << p.status;
  p.group = "Temple of Droplets";
  ImVec2 start, extent;
  auto frame = [&](float x, float y, bool down) {
    io.AddMousePosEvent(x, y);
    io.AddMouseButtonEvent(0, down);
    ImGui::NewFrame();
    ImGui::SetNextWindowPos({0, 0});
    ImGui::SetNextWindowSize({372, 780});
    ImGui::Begin("Choose");
    p.Source();
    start = ImGui::GetItemRectMin();
    extent = ImGui::GetItemRectSize();
    ImGui::End();
    ImGui::Render();
  };
  frame(90, 124, false);
  frame(90, 124, true);
  frame(90, 124, false);
  ASSERT_FALSE(p.selected.empty());
  frame(0, 0, false);
  float scale = extent.x / 256.f;
  auto mouse = [&](float x, float y, bool down) {
    frame(start.x + x * scale, start.y + y * scale, down);
  };
  mouse(9, 17, true);
  mouse(31, 47, true);
  mouse(31, 47, false);
  ASSERT_TRUE(p.armed);
  EXPECT_EQ(p.brush.sx, 8);
  EXPECT_EQ(p.brush.sy, 16);
  EXPECT_EQ(p.brush.w, 24);
  EXPECT_EQ(p.brush.h, 32);
  ASSERT_TRUE(p.plan.Open(dir, {}, 0x14f, "before").ok());
  ASSERT_TRUE(p.plan.Edit({p.brush}));
  ASSERT_TRUE(p.SavePlan("before").ok());
  // Simulate a cached asset and stamp that agree with one another but no
  // longer match the library. Leave the private source files untouched.
  auto& cached = *p.art.at(p.selected);
  const auto original = cached.digest;
  auto stale = p.brush;
  stale.digest = cached.digest = std::string(64, '0');
  ASSERT_TRUE(cached.Matches(stale));
  ASSERT_TRUE(p.plan.Edit({stale}));
  EXPECT_TRUE(absl::IsAborted(p.SavePlan("before")));
  EXPECT_TRUE(p.plan.dirty());
  EXPECT_EQ(p.plan.items().front(), stale);
  cached.digest = original;
  Plan reopened;
  ASSERT_TRUE(reopened.Open(dir, {}, 0x14f, "before").ok());
  ASSERT_EQ(1, reopened.items().size());
  EXPECT_TRUE(p.art.at(p.selected)->Matches(reopened.items().front()));
}
TEST_F(DungeonArtPlanTest, PrivateShelvesWhenAvailable) {
  const char* path = std::getenv("YAZE_TEST_ART_SHELVES");
  if (!path)
    GTEST_SKIP() << "Set YAZE_TEST_ART_SHELVES";
  Picker p;
  p.Discover(dir);
  EXPECT_TRUE(p.shelves.empty());
  p.Discover(path);
  ASSERT_EQ(9, p.shelves.size());
  int four = 0;
  for (auto& [key, title] : p.shelves) {
    auto n = p.art.size();
    EXPECT_TRUE(p.LoadShelf(key)) << title << " " << p.status;
    std::cout << title << " " << p.art.size() - n << std::endl;
  }
  for (const auto& [id, a] : p.art)
    if (a->bpp == 4 && id.starts_with("01/"))
      ++four;
  EXPECT_GT(four, 0);
}
}  // namespace
}  // namespace yaze::editor::dungeon_art
