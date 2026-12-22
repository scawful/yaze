#include "core/custom_gfx_manifest.h"

#include <array>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "core/project.h"
#include "gtest/gtest.h"

namespace yaze::core {
namespace {

namespace fs = std::filesystem;

void WriteBytes(const fs::path& path, const std::string& bytes) {
  fs::create_directories(path.parent_path());
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  out.write(bytes.data(), bytes.size());
  ASSERT_TRUE(out.good());
}

class CustomGfxManifestTest : public testing::Test {
 protected:
  void SetUp() override {
    root_ = fs::temp_directory_path() /
            ("yaze-custom-gfx-manifest-" +
             std::to_string(
                 std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(root_ / "Data/graphics/custom");
  }

  void TearDown() override {
    std::error_code ec;
    fs::remove_all(root_, ec);
  }

  fs::path root_;
};

TEST_F(CustomGfxManifestTest, ParsesV1ManifestWithCompanionPalettesAndGuards) {
  const std::string doc = R"json({
    "schema_version": 1,
    "description": "Test v1 custom manifest",
    "assets": [
      {
        "id": "boat_mount",
        "label": "Sail Boat Mount",
        "compiled_4bpp": "Data/graphics/custom/boat.4bpp",
        "editable_png": "Data/graphics/custom/boat_editable.png",
        "yaze_4bpp_bin": "Data/graphics/custom/boat_yaze_4bpp.bin",
        "yaze_pal": "Data/graphics/custom/boat_primary.pal",
        "companion_pals": {
          "alt": "Data/graphics/custom/boat_alt.pal"
        },
        "palette_spec": {
          "label": "Custom OBJ palette",
          "editable_palette": true
        },
        "tile_layout": {
          "sheet_width": 128,
          "sheet_height": 64,
          "pages": [
            {"offset": 0, "hex": "0x0000", "palette": "primary", "label": "Hull Frames"},
            {"offset": 2048, "hex": "0x0800", "palette": "alt", "label": "Sail Frames"}
          ]
        },
        "guardrails": {
          "max_bytes": 4096,
          "allowed_indices": [0, 9, 10, 11, 12, 13, 14, 15],
          "dma_budget": "512 B/frame"
        }
      }
    ]
  })json";

  const auto manifest_path =
      root_ / "Data/graphics/yaze_editable_manifest.json";
  auto parsed = CustomGfxManifest::Parse(doc, manifest_path, root_);
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  ASSERT_EQ(parsed->schema_version, 1);
  ASSERT_EQ(parsed->assets.size(), 1u);

  const auto& asset = parsed->assets[0];
  EXPECT_EQ(asset.id, "boat_mount");
  EXPECT_EQ(asset.label, "Sail Boat Mount");
  EXPECT_TRUE(asset.editable_palette);
  EXPECT_EQ(asset.pages.size(), 2u);
  EXPECT_EQ(asset.pages[0].offset, 0u);
  EXPECT_EQ(asset.pages[1].offset, 2048u);
  EXPECT_EQ(asset.pages[1].palette_key, "alt");

  EXPECT_TRUE(IsCustomGfxIndexAllowed(asset, 0));
  EXPECT_FALSE(IsCustomGfxIndexAllowed(asset, 1));
  EXPECT_FALSE(IsCustomGfxIndexAllowed(asset, 8));
  EXPECT_TRUE(IsCustomGfxIndexAllowed(asset, 9));
  EXPECT_TRUE(IsCustomGfxIndexAllowed(asset, 15));
  EXPECT_EQ(FormatAllowedIndexSummary(asset.allowed_index_mask, 4), "0, 9-15");

  auto primary_pal =
      ResolveCustomGfxPalettePath(*parsed, asset, asset.pages[0]);
  ASSERT_TRUE(primary_pal.ok()) << primary_pal.status();
  EXPECT_EQ(primary_pal->filename(), "boat_primary.pal");

  auto alt_pal = ResolveCustomGfxPalettePath(*parsed, asset, asset.pages[1]);
  ASSERT_TRUE(alt_pal.ok()) << alt_pal.status();
  EXPECT_EQ(alt_pal->filename(), "boat_alt.pal");

  auto sync_cmd = BuildCustomGfxSyncCommand(*parsed, asset);
  ASSERT_TRUE(sync_cmd.ok()) << sync_cmd.status();
  EXPECT_EQ(*sync_cmd,
            "python3 Scripts/Generate/sync_yaze_editable_art.py --import "
            "boat_mount --from-yaze-4bpp");
}

TEST_F(CustomGfxManifestTest,
       ParsesV2ManifestWithCategorySyncCommandForbiddenIndicesAndAlias) {
  const std::string doc = R"json({
    "schema_version": 2,
    "default_sync_command": "python3 tools/sync.py --asset {id}",
    "assets": [
      {
        "id": "hero_roll",
        "label": "Hero Ground Roll",
        "category": "Player",
        "yaze_4bpp_bin": "Data/graphics/custom/roll.bin",
        "yaze_palette": "Data/graphics/custom/roll.pal",
        "tile_layout": {"sheet_width": 128, "sheet_height": 64},
        "guardrails": {"forbidden_indices": [15]}
      },
      {
        "id": "boss_eye",
        "label": "Boss Eye",
        "category": "Enemies",
        "yaze_4bpp_bin": "Data/graphics/custom/eye.bin",
        "sync_command": "python3 tools/custom_eye.py --sync {id}"
      }
    ]
  })json";

  const auto manifest_path = root_ / "Data/graphics/custom_manifest.json";
  auto parsed = CustomGfxManifest::Parse(doc, manifest_path, root_);
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  ASSERT_EQ(parsed->assets.size(), 2u);

  const auto& hero = parsed->assets[0];
  EXPECT_EQ(hero.category, "Player");
  EXPECT_EQ(hero.yaze_pal, "Data/graphics/custom/roll.pal");
  // Pages synthesized from sheet_height=64 -> 2 pages at 0x0000 and 0x0800.
  ASSERT_EQ(hero.pages.size(), 2u);
  EXPECT_EQ(hero.pages[0].offset, 0u);
  EXPECT_EQ(hero.pages[1].offset, 2048u);
  EXPECT_TRUE(IsCustomGfxIndexAllowed(hero, 14));
  EXPECT_FALSE(IsCustomGfxIndexAllowed(hero, 15));
  EXPECT_EQ(FormatAllowedIndexSummary(hero.allowed_index_mask, 4), "0-14");

  auto hero_cmd = BuildCustomGfxSyncCommand(*parsed, hero);
  ASSERT_TRUE(hero_cmd.ok());
  EXPECT_EQ(*hero_cmd, "python3 tools/sync.py --asset hero_roll");

  const auto& boss = parsed->assets[1];
  EXPECT_EQ(boss.category, "Enemies");
  auto boss_cmd = BuildCustomGfxSyncCommand(*parsed, boss);
  ASSERT_TRUE(boss_cmd.ok());
  EXPECT_EQ(*boss_cmd, "python3 tools/custom_eye.py --sync boss_eye");
}

TEST_F(CustomGfxManifestTest, RejectsUnsafeIdsAndPathTraversal) {
  EXPECT_TRUE(IsSafeCustomGfxAssetId("valid_asset-01"));
  EXPECT_FALSE(IsSafeCustomGfxAssetId(""));
  EXPECT_FALSE(IsSafeCustomGfxAssetId("bad;rm -rf /"));
  EXPECT_FALSE(IsSafeCustomGfxAssetId("space id"));
  EXPECT_FALSE(IsSafeCustomGfxAssetId("../escape"));

  const auto manifest_path = root_ / "Data/graphics/manifest.json";
  const std::string bad_id = R"json({
    "schema_version": 1,
    "assets": [{"id": "bad;cmd", "yaze_4bpp_bin": "Data/graphics/custom/a.bin"}]
  })json";
  EXPECT_FALSE(CustomGfxManifest::Parse(bad_id, manifest_path, root_).ok());

  const std::string bad_traversal = R"json({
    "schema_version": 1,
    "assets": [{"id": "ok_id", "yaze_4bpp_bin": "../../outside.bin"}]
  })json";
  EXPECT_FALSE(
      CustomGfxManifest::Parse(bad_traversal, manifest_path, root_).ok());

  CustomGfxManifest empty_manifest;
  CustomGfxAsset unsafe_asset;
  unsafe_asset.id = "bad$(whoami)";
  EXPECT_FALSE(BuildCustomGfxSyncCommand(empty_manifest, unsafe_asset).ok());
}

TEST_F(CustomGfxManifestTest, LoadsAndValidates32ByteBgr555PaletteFile) {
  std::string pal_bytes(32, '\0');
  // Index 0 = $0000, Index 1 = $001F (red), Index 9 = $7FFF (white, bit 15
  // set in raw file to test masking).
  pal_bytes[2] = 0x1F;
  pal_bytes[3] = 0x00;
  pal_bytes[18] = static_cast<char>(0xFF);
  pal_bytes[19] = static_cast<char>(0xFF);

  const auto pal_path = root_ / "Data/graphics/custom/test.pal";
  WriteBytes(pal_path, pal_bytes);

  auto loaded = LoadBgr555PaletteFile(pal_path);
  ASSERT_TRUE(loaded.ok()) << loaded.status();
  EXPECT_EQ((*loaded)[0], 0x0000u);
  EXPECT_EQ((*loaded)[1], 0x001Fu);
  EXPECT_EQ((*loaded)[9], 0x7FFFu);

  const auto bad_pal = root_ / "Data/graphics/custom/short.pal";
  WriteBytes(bad_pal, std::string(31, '\0'));
  EXPECT_FALSE(LoadBgr555PaletteFile(bad_pal).ok());
}

TEST_F(CustomGfxManifestTest,
       ProjectCustomGfxManifestSettingRoundTripsAndAutoDiscovers) {
  const std::string default_doc = R"json({
    "schema_version": 1,
    "assets": [{"id": "default_asset", "yaze_4bpp_bin": "Data/graphics/custom/default.bin"}]
  })json";
  const std::string explicit_doc = R"json({
    "schema_version": 2,
    "assets": [{"id": "explicit_asset", "yaze_4bpp_bin": "Data/graphics/custom/explicit.bin"}]
  })json";
  WriteBytes(root_ / CustomGfxManifest::kDefaultRelativePath, default_doc);
  WriteBytes(root_ / "Data/graphics/alt_manifest.json", explicit_doc);

  project::YazeProject proj;
  proj.filepath = (root_ / "project.yaze").string();
  proj.code_folder = root_.string();
  proj.name = "Custom Manifest Project";
  ASSERT_TRUE(proj.Save().ok());

  // Auto-discovers default manifest when custom_gfx_manifest is unset.
  auto auto_loaded = CustomGfxManifest::Load(proj);
  ASSERT_TRUE(auto_loaded.ok()) << auto_loaded.status();
  ASSERT_EQ(auto_loaded->assets.size(), 1u);
  EXPECT_EQ(auto_loaded->assets[0].id, "default_asset");

  // Explicit setting in [graphics_sheets] persists and takes precedence.
  proj.graphics_sheets.custom_gfx_manifest = "Data/graphics/alt_manifest.json";
  ASSERT_TRUE(proj.Save().ok());

  project::YazeProject reopened;
  ASSERT_TRUE(reopened.Open(proj.filepath).ok());
  EXPECT_EQ(reopened.graphics_sheets.custom_gfx_manifest,
            "Data/graphics/alt_manifest.json");

  auto explicit_loaded = CustomGfxManifest::Load(reopened);
  ASSERT_TRUE(explicit_loaded.ok()) << explicit_loaded.status();
  ASSERT_EQ(explicit_loaded->assets.size(), 1u);
  EXPECT_EQ(explicit_loaded->assets[0].id, "explicit_asset");
  EXPECT_TRUE(explicit_loaded->assets[0].preview_poses.empty());
}

TEST_F(CustomGfxManifestTest,
       ParsesOptionalPreviewPosesAndRejectsMalformedEntries) {
  const std::string json = R"json({
    "schema_version": 2,
    "assets": [
      {
        "id": "npc_walker",
        "label": "NPC Walker",
        "bpp": 4,
        "yaze_4bpp_bin": "Data/graphics/custom/walker.bin",
        "preview_poses": [
          {
            "name": "Walk South",
            "width_tiles": 2,
            "height_tiles": 3,
            "frames": [
              {
                "frame_ms": 150,
                "tiles": [0, 1, 16, {"tile": 1, "h_flip": true, "page": 1}, 32, -1]
              },
              {
                "tiles": [2, {"tile": 2, "h_flip": true, "v_flip": true}, 18, 19]
              }
            ]
          }
        ]
      }
    ]
  })json";

  auto parsed = CustomGfxManifest::Parse(
      json, root_ / "Data/graphics/yaze_editable_manifest.json", root_);
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  ASSERT_EQ(parsed->assets.size(), 1u);
  ASSERT_EQ(parsed->assets[0].preview_poses.size(), 1u);

  const auto& pose = parsed->assets[0].preview_poses[0];
  EXPECT_EQ(pose.name, "Walk South");
  EXPECT_EQ(pose.width_tiles, 2);
  EXPECT_EQ(pose.height_tiles, 3);
  ASSERT_EQ(pose.frames.size(), 2u);

  EXPECT_EQ(pose.frames[0].frame_ms, 150);
  ASSERT_EQ(pose.frames[0].tiles.size(), 6u);
  EXPECT_EQ(pose.frames[0].tiles[0].tile, 0);
  EXPECT_FALSE(pose.frames[0].tiles[0].h_flip);
  EXPECT_EQ(pose.frames[0].tiles[3].tile, 1);
  EXPECT_TRUE(pose.frames[0].tiles[3].h_flip);
  EXPECT_EQ(pose.frames[0].tiles[3].page, 1);
  EXPECT_EQ(pose.frames[0].tiles[5].tile, -1);

  EXPECT_EQ(pose.frames[1].frame_ms, 180);
  ASSERT_EQ(pose.frames[1].tiles.size(), 6u);
  EXPECT_TRUE(pose.frames[1].tiles[1].h_flip);
  EXPECT_TRUE(pose.frames[1].tiles[1].v_flip);
  // Short frame arrays pad trailing slots as transparent (-1).
  EXPECT_EQ(pose.frames[1].tiles[4].tile, -1);
  EXPECT_EQ(pose.frames[1].tiles[5].tile, -1);

  const std::string bad_empty_frames = R"json({
    "schema_version": 2,
    "assets": [{
      "id": "bad_pose",
      "yaze_4bpp_bin": "Data/graphics/custom/bad.bin",
      "preview_poses": [{"name": "Broken", "frames": []}]
    }]
  })json";
  EXPECT_FALSE(
      CustomGfxManifest::Parse(bad_empty_frames, root_ / "m.json", root_).ok());

  const std::string bad_overflow_tiles = R"json({
    "schema_version": 2,
    "assets": [{
      "id": "bad_tiles",
      "yaze_4bpp_bin": "Data/graphics/custom/bad.bin",
      "preview_poses": [{
        "name": "Overflow",
        "width_tiles": 1,
        "height_tiles": 1,
        "frames": [{"tiles": [0, 1]}]
      }]
    }]
  })json";
  EXPECT_FALSE(
      CustomGfxManifest::Parse(bad_overflow_tiles, root_ / "m.json", root_)
          .ok());
}

TEST_F(CustomGfxManifestTest, ParsesPreviewPosePieces) {
  const auto parse = [&](const std::string& frame) {
    return CustomGfxManifest::Parse(
        R"json({"schema_version": 2, "assets": [{
          "id": "peddler", "bpp": 4,
          "yaze_4bpp_bin": "Data/graphics/custom/peddler.bin",
          "companion_pals": {"sp2": "Data/graphics/custom/sp2.pal"},
          "preview_poses": [{"name": "Idle", "width_tiles": 4,
                             "height_tiles": 6, "frames": [)json" +
            frame + "]}]}]}",
        root_ / "m.json", root_);
  };
  const auto parsed = parse(R"json({"frame_ms": 200, "pieces": [
      {"tile": 2, "x": 8, "y": 9, "size": 16, "palette": "sp2"},
      {"tile": 46, "x": 16, "y": 32, "size": 16, "h_flip": true,
       "v_flip": true, "palette": "primary", "page": 0},
      {"tile": 63, "x": 24, "y": 40, "size": 8}]})json");
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  const auto& frame = parsed->assets[0].preview_poses[0].frames[0];
  EXPECT_EQ(frame.frame_ms, 200);
  EXPECT_TRUE(frame.tiles.empty());
  ASSERT_EQ(frame.pieces.size(), 3u);
  EXPECT_EQ(frame.pieces[0].tile, 2);
  EXPECT_EQ(frame.pieces[0].x, 8);
  EXPECT_EQ(frame.pieces[0].y, 9);
  EXPECT_EQ(frame.pieces[0].size, 16);
  EXPECT_FALSE(frame.pieces[0].h_flip);
  EXPECT_EQ(frame.pieces[0].page, -1);
  EXPECT_EQ(frame.pieces[0].palette, "sp2");
  EXPECT_TRUE(frame.pieces[1].h_flip);
  EXPECT_TRUE(frame.pieces[1].v_flip);
  EXPECT_EQ(frame.pieces[1].page, 0);
  EXPECT_EQ(frame.pieces[2].palette, "");

  // `tiles` may stay beside `pieces` for builds that only know the grid.
  const auto both = parse(
      R"json({"tiles": [0, 1],
              "pieces": [{"tile": 0, "x": 0, "y": 0, "size": 8}]})json");
  ASSERT_TRUE(both.ok()) << both.status();
  const auto& both_frame = both->assets[0].preview_poses[0].frames[0];
  EXPECT_EQ(both_frame.tiles.size(), 24u);
  EXPECT_EQ(both_frame.pieces.size(), 1u);

  for (const std::string bad : {
           R"({"pieces": []})",
           R"({"pieces": [{"tile": 0, "x": 0, "y": 0}]})",
           R"({"pieces": [{"tile": 0, "x": 0, "y": 0, "size": 24}]})",
           R"({"pieces": [{"tile": -1, "x": 0, "y": 0, "size": 8}]})",
           R"({"pieces": [{"tile": 15, "x": 0, "y": 0, "size": 16}]})",
           R"({"pieces": [{"tile": 48, "x": 0, "y": 0, "size": 16}]})",
           R"({"pieces": [{"tile": 0, "x": 17, "y": 0, "size": 16}]})",
           R"({"pieces": [{"tile": 0, "x": 0, "y": -1, "size": 8}]})",
           R"({"pieces": [{"tile": 0, "x": 0, "y": 0, "size": 8,
                           "palette": "sp9"}]})",
       }) {
    EXPECT_FALSE(parse(bad).ok()) << bad;
  }
}

TEST_F(CustomGfxManifestTest, ParsesOptionalAssociationsBlock) {
  WriteBytes(root_ / "Data/graphics/custom/linked_tiles.bin",
             std::string(2048, '\0'));
  const std::string doc = R"json({
    "schema_version": 2,
    "assets": [{
      "id": "linked_tiles",
      "label": "Linked Tiles",
      "yaze_4bpp_bin": "Data/graphics/custom/linked_tiles.bin",
      "associations": {
        "maps": [{"id": "0x25", "name": "South Coast"}],
        "rooms": ["0x104", 261],
        "sprites": [82],
        "sheets": ["0xE0"],
        "planning_targets": ["overworld:0x25", "room:0x104"]
      }
    }]
  })json";

  auto parsed = CustomGfxManifest::Parse(doc, root_ / "m.json", root_);
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  ASSERT_EQ(parsed->assets.size(), 1u);
  const auto& assoc = parsed->assets[0].associations;
  EXPECT_FALSE(assoc.empty());
  ASSERT_EQ(assoc.maps.size(), 1u);
  EXPECT_EQ(assoc.maps[0].id, 0x25);
  EXPECT_EQ(assoc.maps[0].name, "South Coast");
  ASSERT_EQ(assoc.rooms.size(), 2u);
  EXPECT_EQ(assoc.rooms[0].id, 0x104);
  EXPECT_EQ(assoc.rooms[1].id, 261);
  ASSERT_EQ(assoc.sprites.size(), 1u);
  EXPECT_EQ(assoc.sprites[0].id, 82);
  ASSERT_EQ(assoc.sheets.size(), 1u);
  EXPECT_EQ(assoc.sheets[0].id, 0xE0);
  ASSERT_EQ(assoc.planning_targets.size(), 2u);
  EXPECT_EQ(assoc.planning_targets[0], "overworld:0x25");
}

}  // namespace
}  // namespace yaze::core
