#include "app/editor/dungeon/dungeon_mechanic_collision.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <set>
#include <string_view>

#include "absl/cleanup/cleanup.h"
#include "app/editor/dungeon/castle_guard_preview.h"
#include "app/editor/dungeon/castle_guard_view.h"
#include "app/emu/render/underworld_tile_type_replay.h"
#include "core/native_save_receipt.h"
#include "core/project.h"
#include "core/source_artifact_publisher.h"
#include "gtest/gtest.h"
#include "test_utils/scoped_env.h"

namespace yaze::editor {
namespace {

TEST(BuildFootprintsTest, RequiresCurrentNativeSaveAndDropsStaleOverlay) {
  namespace fs = std::filesystem;
  const char* input = std::getenv("YAZE_FOOTPRINT_PRIVATE_PROJECT");
  const char* context_file = std::getenv("YAZE_FOOTPRINT_PRIVATE_CONTEXT");
  if (!input && !context_file)
    GTEST_SKIP() << "Supply the private Save fixture";
  ASSERT_TRUE(input && context_file);
  const fs::path root(input);
  const auto descriptor = root / "project.yaze";
  std::ifstream stream(descriptor, std::ios::binary);
  ASSERT_TRUE(stream);
  const std::string content((std::istreambuf_iterator<char>(stream)), {});
  project::YazeProject project;
  ASSERT_TRUE(
      project.LoadDescriptorFromString(content, descriptor.string()).ok());
  ASSERT_TRUE(
      project.hack_manifest
          .LoadFromFile(project.GetAbsolutePath(project.hack_manifest_file))
          .ok());
  ASSERT_TRUE(project.IsOracleCompatible());
  const auto base = project.GetAbsolutePath(project.rom_filename);
  auto rom = std::make_unique<Rom>();
  ASSERT_TRUE(rom->LoadFromFile(base).ok());
  auto room = zelda3::LoadRoomFromRom(rom.get(), 0x4b);
  ASSERT_TRUE(room.object_load_status().ok());
  const auto original = room.EncodeObjects();

  // Never retire the fixture's own context. Use a new app-data root, and
  // require the destination not to exist before copying the exact bytes.
  const auto dir =
      fs::temp_directory_path() /
      ("footprints-" +
       std::to_string(
           std::chrono::steady_clock::now().time_since_epoch().count()));
  ASSERT_TRUE(fs::create_directory(dir));
  test::ScopedEnvVar isolated("YAZE_APP_DATA_DIR", dir.string());
  const auto context = core::GetNativeSaveContext(base, project.filepath);
  ASSERT_TRUE(context.ok()) << context.status();
  ASSERT_EQ(context->path.parent_path(), fs::canonical(dir) / "native-saves");
  DungeonMechanicCollision view;
  view.UseFootprints(project, room);
  EXPECT_EQ(view.Footprints(room), nullptr);
  EXPECT_FALSE(view.build_warning().empty());
  ASSERT_TRUE(fs::copy_file(context_file, context->path));
  ASSERT_FALSE(fs::equivalent(context_file, context->path));

  view.UseFootprints(project, room);
  const auto* grotto = view.Footprints(room);
  ASSERT_NE(grotto, nullptr) << view.build_warning();
  EXPECT_EQ(grotto->count, 5);
  EXPECT_EQ(grotto->cells.at(15 * 64 + 19).stamp, 0x27);
  EXPECT_EQ(view.build_sha(), "ac46ea4edead");
  EXPECT_EQ(room.EncodeObjects(), original);
  room.MarkTileObjectCollectionDirty();
  ASSERT_TRUE(room.object_stream_dirty());
  EXPECT_EQ(view.Footprints(room), nullptr);
  EXPECT_TRUE(view.build_sha().empty());
  view.UseFootprints(project, room);
  EXPECT_EQ(view.Footprints(room), nullptr);

  auto house = zelda3::LoadRoomFromRom(rom.get(), 0x14d);
  ASSERT_TRUE(house.object_load_status().ok());
  view.UseFootprints(project, house);
  const auto* furniture = view.Footprints(house);
  ASSERT_NE(furniture, nullptr) << view.build_warning();
  EXPECT_EQ(furniture->count, 12);
  EXPECT_EQ(furniture->cells.at(40 * 64 + 14).stamp_id, 0x22);
  const auto previous_time = fs::last_write_time(context->path);
  ASSERT_TRUE(core::RetireNativeSaveContext(*context, "session_changed").ok());
  fs::last_write_time(context->path, previous_time);
  EXPECT_EQ(view.Footprints(house), nullptr);
  EXPECT_TRUE(view.build_sha().empty());
  view.UseFootprints(project, house);
  EXPECT_EQ(view.Footprints(house), nullptr);
  EXPECT_FALSE(view.build_warning().empty());
  EXPECT_FALSE(rom->dirty());
}

TEST(BuildFootprintsTest, RejectsUnboundAndIncompleteInput) {
  DungeonMechanicCollision view;
  project::YazeProject project;
  zelda3::Room room;
  view.UseFootprints(project, room);
  EXPECT_EQ(view.Footprints(room), nullptr);
  EXPECT_FALSE(view.build_warning().empty());
  EXPECT_TRUE(view.build_sha().empty());
  view.Reset();
  EXPECT_TRUE(view.build_warning().empty());
  EXPECT_FALSE(AuthoredFootprints::Decode({}, 0x4b, 0, 0, 0).error.empty());
}

TEST(BuildFootprintsTest, ResolvesIndependentLastWriters) {
  const char* path = std::getenv("YAZE_B112_SELECTION_ROM");
  if (!path)
    GTEST_SKIP() << "Use retained b112 selection fixture";
  std::ifstream input(path, std::ios::binary);
  ASSERT_TRUE(input);
  std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(input)), {});
  auto read = [&](int room) {
    return AuthoredFootprints::Decode(bytes, room, 0x73a07e, 0x73a120,
                                      0x73a13a);
  };
  const auto pot = read(0x4b);
  ASSERT_TRUE(pot.error.empty()) << pot.error;
  ASSERT_EQ(pot.count, 5);
  ASSERT_EQ(pot.cells.size(), 64u);
  EXPECT_EQ(pot.cells.at(15 * 64 + 19).word, -1);
  EXPECT_EQ(pot.cells.at(15 * 64 + 19).stamp, 0x27);
  EXPECT_EQ(pot.cells.at(16 * 64 + 20).stamp, 0x64);
  const auto house = read(0x14d);
  ASSERT_TRUE(house.error.empty()) << house.error;
  ASSERT_EQ(house.count, 12);
  ASSERT_EQ(house.cells.size(), 247u);
  const auto& overlap = house.cells.at(40 * 64 + 14);
  EXPECT_EQ(overlap.art_id, 0x28);
  EXPECT_EQ(overlap.art_record, 6);
  EXPECT_EQ(overlap.word, 0x1544);
  EXPECT_EQ(overlap.stamp_id, 0x22);
  EXPECT_EQ(overlap.stamp_record, 5);
  EXPECT_EQ(overlap.stamp, 1);
  const auto& clear = house.cells.at(54 * 64 + 11);
  EXPECT_EQ(clear.stamp, 0);
  EXPECT_EQ(clear.art_id, -1);
  EXPECT_TRUE(read(0x4c).cells.empty());
  bytes[0x8875] ^= 1;
  const auto stale = read(0x4b);
  EXPECT_FALSE(stale.error.empty());
  EXPECT_TRUE(stale.cells.empty());
}

TEST(CastleGuardBuildTest, RefusesAbsentRoom) {
  auto rom = std::make_unique<Rom>();
  EXPECT_FALSE(DungeonMechanicCollision::BuildMaps(*rom, 0x64).ok());
  EXPECT_FALSE(DungeonMechanicCollision::BuildMaps(*rom, 0x36).ok());
  EXPECT_FALSE(DungeonMechanicCollision::BuildMaps(*rom, 0x37).ok());
}

TEST(CastleGuardBuildTest, ProjectBindsThreeGuardTiersAndAllFourDirections) {
  const char* root = std::getenv("YAZE_TEST_PROJECT_OOS_GUARD");
  if (!root || !*root)
    GTEST_SKIP() << "No Castle Dev project supplied";
  const auto path = std::filesystem::path(root);
  project::YazeProject project;
  project.filepath = (path / "project.yaze").string();
  project.code_folder = (path / "compiler-source").string();
  const auto manifest = project.hack_manifest.LoadFromFile(
      (path / "source-native/Roms/hack_manifest.json").string());
  ASSERT_TRUE(manifest.ok()) << manifest;
  CastleGuardView guard;
  guard.Bind(&project);
  ASSERT_TRUE(guard.active());
  ASSERT_TRUE(guard.three_samples());
  ASSERT_TRUE(guard.tagged());
  ASSERT_EQ(guard.page().size(), 0x2000u);
  auto rom = std::make_unique<Rom>();
  ASSERT_TRUE(rom->LoadFromFile((path / "rom").string()).ok());
  for (int room : {0x64, 0x14a}) {
    const auto header = zelda3::LoadRoomHeaderFromRom(rom.get(), room);
    EXPECT_TRUE(guard.HasGuardSheet(header));
  }
  std::vector<uint8_t> blank(0x10000);
  std::set<std::vector<uint8_t>> distinct;
  // Each native pose carries the same silhouette across all three uniforms.
  // Reading the packed 16x16 source as a contiguous OBJ page instead would
  // scramble the helmet and import high palette colors into the warden.
  constexpr int kVisiblePixels[] = {332, 332, 364, 328};
  for (int id : {0x41, 0x42, 0x43}) {
    for (int facing = 0; facing < 4; ++facing) {
      zelda3::Sprite sprite(id, 15, 6, 0, 0);
      const auto& layout =
          guard.BoundLayout(id, static_cast<castle_guard::Facing>(facing));
      sprite.RenderPreviewGraphics(blank, &layout, guard.page());
      EXPECT_FALSE(sprite.preview_is_placeholder());
      const auto& pixels = *sprite.preview_graphics();
      const auto in_row = [&](int row) {
        return std::count_if(
            pixels.begin(), pixels.end(),
            [row](uint8_t color) { return (color >> 4) == row; });
      };
      EXPECT_GT(in_row(9), 16);
      EXPECT_GT(in_row(id == 0x41 ? 10 : id == 0x42 ? 12 : 13), 16);
      EXPECT_EQ(std::count_if(pixels.begin(), pixels.end(),
                              [](uint8_t c) { return c != 0; }),
                kVisiblePixels[facing]);
      if (id == 0x43) {
        EXPECT_TRUE(std::none_of(pixels.begin(), pixels.end(),
                                 [](uint8_t c) { return c >= 0xd8; }));
      }
      distinct.emplace(pixels.begin(), pixels.end());
    }
  }
  EXPECT_EQ(distinct.size(), 12u);
  project.code_folder = (path / "missing-source").string();
  guard.Bind(&project);
  EXPECT_TRUE(guard.page().empty());
  EXPECT_FALSE(guard.three_samples());
  EXPECT_FALSE(guard.sight_supported());
  EXPECT_FALSE(guard.tagged());
  guard.Bind(nullptr);
  EXPECT_FALSE(guard.active());
}

TEST(CastleGuardBuildTest, PortUsesBetaDomeWithoutEnablingLegacySight) {
  const char* root = std::getenv("YAZE_TEST_PROJECT_OOS_GUARD");
  const char* port = std::getenv("YAZE_TEST_OOS_GUARD_PORT");
  const char* legacy = std::getenv("YAZE_TEST_OOS_GUARD_LEGACY");
  if (!root || !port || !legacy)
    GTEST_SKIP() << "No private project, port and legacy sources supplied";
  const auto path = std::filesystem::path(root);
  project::YazeProject project;
  project.filepath = (path / "project.yaze").string();
  ASSERT_TRUE(project.hack_manifest
                  .LoadFromFile(
                      (path / "source-native/Roms/hack_manifest.json").string())
                  .ok());
  CastleGuardView guard;
  project.code_folder = legacy;
  guard.Bind(&project);
  EXPECT_FALSE(guard.tagged());
  EXPECT_TRUE(guard.three_samples());
  EXPECT_EQ(guard.sight_rule(), castle_guard::SightRule::kThreeSamples);
  EXPECT_FALSE(guard.page().empty());
  project.code_folder = port;
  guard.Bind(&project);
  EXPECT_TRUE(guard.tagged());
  EXPECT_FALSE(guard.three_samples());
  EXPECT_TRUE(guard.sight_supported());
  EXPECT_EQ(guard.sight_rule(), castle_guard::SightRule::kStepped);
  ASSERT_TRUE(guard.native_jobs());
  ASSERT_EQ(guard.page().size(), 0x2000u);
  const auto page = guard.page();
  EXPECT_EQ(core::ComputeSourceArtifactSha256(std::string_view(
                reinterpret_cast<const char*>(page.data()), page.size())),
            "5a912369b1d35e1b0ce6f29f4aff5cbb08dc45771f7ce77abcbd8160c8396ccf");
  constexpr int visible[] = {332, 332, 364, 333};
  std::vector<uint8_t> blank(0x10000);
  for (int id : {0x41, 0x42, 0x43}) {
    for (int dir = 0; dir < 4; ++dir) {
      const auto facing = static_cast<castle_guard::Facing>(dir);
      const auto& layout = guard.BoundLayout(id, facing);
      if (facing == castle_guard::Facing::kNorth) {
        ASSERT_EQ(layout.tiles.size(), 4u);
        EXPECT_EQ(layout.tiles.front().tile_id, 0x140);
      }
      zelda3::Sprite sprite(id, 15, 6, 0, 0);
      sprite.RenderPreviewGraphics(blank, &layout, page);
      ASSERT_FALSE(sprite.preview_is_placeholder());
      const auto& pixels = *sprite.preview_graphics();
      EXPECT_EQ(std::count_if(pixels.begin(), pixels.end(),
                              [](uint8_t c) { return c != 0; }),
                visible[dir]);
    }
  }
  project.code_folder = (path / "compiler-source").string();
  guard.Bind(&project);
  EXPECT_TRUE(guard.tagged());
  EXPECT_TRUE(guard.three_samples());
  EXPECT_EQ(guard.sight_rule(), castle_guard::SightRule::kThreeSamples);
  EXPECT_FALSE(guard.page().empty());
  EXPECT_EQ(guard.BoundLayout(0x43, castle_guard::Facing::kNorth)
                .tiles.front()
                .tile_id,
            0x144);
  guard.Bind(nullptr);
  EXPECT_FALSE(guard.native_jobs());
  EXPECT_TRUE(guard.page().empty());
}

// Read-only opt-in check against the private Dev guard fixture. Static map
// reconstruction only. No input tape, emulator session or game state.
TEST(CastleGuardBuildTest, MatchesFullTileWordRenderAndPatrolTurns) {
  const char* file = std::getenv("YAZE_TEST_ROM_OOS_GUARD");
  if (!file || !*file)
    GTEST_SKIP() << "No Castle Dev fixture supplied";
  auto rom = std::make_unique<Rom>();
  ASSERT_TRUE(rom->LoadFromFile(file).ok());
  emu::RegisterUnderworldTileTypeReplayer();
  const absl::Cleanup reset = [] {
    zelda3::SetUnderworldTileTypeReplayer(nullptr);
  };
  using namespace castle_guard;
  const auto map = DungeonMechanicCollision::BuildMaps(*rom, 0x64);
  ASSERT_TRUE(map.ok()) << map.status();
  const auto wing = DungeonMechanicCollision::BuildMaps(*rom, 0x14a);
  ASSERT_TRUE(wing.ok()) << wing.status();
  const auto digest = [](const zelda3::RoomCollisionMaps& cover) {
    return core::ComputeSourceArtifactSha256(
        std::string_view(reinterpret_cast<const char*>(cover.attributes.data()),
                         zelda3::kCollisionMapTiles));
  };
  // dungeon-tile-types --oracle-custom-collision --layer=upper, full graphics
  // and project context. Room $64 and $14A each exercise all 4096 cells.
  EXPECT_EQ(digest(*map),
            "aafe8e831d9e5dbe634db969207653090ff3f859cab939421aeccb4455348b61");
  EXPECT_EQ(digest(*wing),
            "13dc6bd4768571aac726761c9a5c6fc5e87daef382612325a8deecfbe65689c6");
  auto turns = [&](int tag, int x, int y, int first, int last) {
    const auto span =
        Travel(Resolve(0x64, 0x41, tag, x, y, 0), map->attributes);
    ASSERT_TRUE(span.known);
    EXPECT_EQ(span.first, first);
    EXPECT_EQ(span.last, last);
  };
  turns(0x11, 14, 6, 234, 281);
  turns(0x14, 9, 23, 114, 208);
  turns(0x11, 14, 8, 64, 384);
  turns(0x14, 10, 24, 96, 224);
  const auto east =
      Travel(Resolve(0x14a, 0x41, 0, 16, 20, 0), wing->attributes);
  const auto north =
      Travel(Resolve(0x14a, 0x42, 0, 23, 18, 1), wing->attributes);
  const auto short_east =
      Travel(Resolve(0x14a, 0x41, 0, 19, 8, 2), wing->attributes);
  EXPECT_EQ(east.first, 50);
  EXPECT_EQ(east.last, 447);
  EXPECT_EQ(north.first, 108);
  EXPECT_EQ(north.last, 423);
  EXPECT_EQ(short_east.first, 50);
  EXPECT_EQ(short_east.last, 425);
}

}  // namespace
}  // namespace yaze::editor
