#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "app/editor/system/session/project_manager.h"
#include "core/project.h"
#include "gtest/gtest.h"
#include "rom/expanded_tables_descriptor.h"
#include "rom/rom.h"
#include "rom/snes.h"
#include "zelda3/dungeon/dungeon_rom_addresses.h"
#include "zelda3/dungeon/dungeon_wall_kit_metadata.h"
#include "zelda3/gfx_sheet_storage.h"
#include "zelda3/overworld/overworld_entrance.h"
#include "zelda3/overworld/overworld_layout.h"
#include "zelda3/overworld/overworld_version_helper.h"

namespace yaze::project {
namespace {

TEST(ProjectCapabilityProfileTest, InfersAndAppliesAllThreeTiersAndCustom) {
  core::FeatureFlags::Flags flags;

  ApplyCapabilityTier(ProjectCapabilityTier::kVanilla, &flags);
  EXPECT_EQ(InferCapabilityTier(flags), ProjectCapabilityTier::kVanilla);
  EXPECT_FALSE(flags.overworld.kLoadCustomOverworld);
  EXPECT_FALSE(flags.overworld.kEnableSpecialWorldExpansion);
  EXPECT_FALSE(flags.kEnableExpandedGraphicsSheets);
  EXPECT_FALSE(flags.kEnableExpandedEntrances);
  EXPECT_FALSE(flags.kEnableExpandedTransports);
  EXPECT_FALSE(flags.kEnableCompiledWallKits);

  flags.overworld.kApplyZSCustomOverworldASM = true;
  ApplyCapabilityTier(ProjectCapabilityTier::kZScreamCompatible, &flags);
  EXPECT_FALSE(flags.overworld.kApplyZSCustomOverworldASM);
  EXPECT_EQ(InferCapabilityTier(flags),
            ProjectCapabilityTier::kZScreamCompatible);
  EXPECT_TRUE(flags.overworld.kLoadCustomOverworld);
  EXPECT_FALSE(flags.kEnableExpandedGraphicsSheets);

  ApplyCapabilityTier(ProjectCapabilityTier::kYazeExpanded, &flags);
  EXPECT_EQ(InferCapabilityTier(flags), ProjectCapabilityTier::kYazeExpanded);
  EXPECT_TRUE(flags.overworld.kLoadCustomOverworld);
  EXPECT_TRUE(flags.overworld.kEnableSpecialWorldExpansion);
  EXPECT_TRUE(flags.kEnableExpandedGraphicsSheets);
  EXPECT_TRUE(flags.kEnableExpandedEntrances);
  EXPECT_TRUE(flags.kEnableExpandedTransports);
  EXPECT_TRUE(flags.kEnableCompiledWallKits);
  EXPECT_TRUE(flags.kEnableCustomObjects);

  // Toggling off one modular flag transitions cleanly into Custom tier.
  flags.kEnableExpandedTransports = false;
  EXPECT_EQ(InferCapabilityTier(flags), ProjectCapabilityTier::kCustom);
}

TEST(ProjectCapabilityProfileTest, TemplatesExposeYazeExpandedAlongsideLegacy) {
  const auto core_templates = ProjectManager::GetProjectTemplates();
  const auto has_core = [&](const std::string& name) {
    return std::any_of(core_templates.begin(), core_templates.end(),
                       [&](const auto& t) { return t.name == name; });
  };
  EXPECT_TRUE(has_core("Vanilla ROM Hack"));
  EXPECT_TRUE(has_core("ZSCustomOverworld v3"));
  for (const auto& t : core_templates) {
    if (t.name == "Vanilla ROM Hack" || t.name == "ZSCustomOverworld v2" ||
        t.name == "ZSCustomOverworld v3") {
      EXPECT_FALSE(t.template_project.feature_flags.overworld
                       .kApplyZSCustomOverworldASM);
    }
  }
  EXPECT_TRUE(has_core("Yaze Expanded"));

  const auto zso_templates = editor::ProjectManager::GetZsoTemplates();
  const auto it =
      std::find_if(zso_templates.begin(), zso_templates.end(),
                   [](const auto& t) { return t.name == "Yaze Expanded"; });
  ASSERT_NE(it, zso_templates.end());
  EXPECT_EQ(InferCapabilityTier(it->template_project.feature_flags),
            ProjectCapabilityTier::kYazeExpanded);
}

TEST(ProjectCapabilityProfileTest, PersistsModularFlagsInYazeFileRoundTrip) {
  const auto proj_path =
      std::filesystem::temp_directory_path() / "yaze_test_capability_tier.yaze";
  std::error_code ec;
  std::filesystem::remove(proj_path, ec);

  YazeProject saved;
  saved.name = "Expanded Tier Test";
  saved.filepath = proj_path.string();
  ApplyCapabilityTier(ProjectCapabilityTier::kYazeExpanded,
                      &saved.feature_flags);
  saved.feature_flags.kEnableExpandedEntrances =
      false;  // Verify false persists
  ASSERT_TRUE(saved.Save().ok());

  YazeProject loaded;
  ASSERT_TRUE(loaded.Open(proj_path.string()).ok());
  std::filesystem::remove(proj_path, ec);

  EXPECT_TRUE(loaded.feature_flags.overworld.kLoadCustomOverworld);
  EXPECT_TRUE(loaded.feature_flags.overworld.kEnableSpecialWorldExpansion);
  EXPECT_TRUE(loaded.feature_flags.kEnableExpandedGraphicsSheets);
  EXPECT_FALSE(loaded.feature_flags.kEnableExpandedEntrances);
  EXPECT_TRUE(loaded.feature_flags.kEnableExpandedTransports);
  EXPECT_TRUE(loaded.feature_flags.kEnableCompiledWallKits);
  EXPECT_EQ(InferCapabilityTier(loaded.feature_flags),
            ProjectCapabilityTier::kCustom);
}

TEST(ProjectCapabilityProfileTest,
     ResolvesOutputRomAndDetectsExpansionsWithoutOptInFlags) {
  namespace fs = std::filesystem;
  const auto nonce = static_cast<uint64_t>(
      std::chrono::steady_clock::now().time_since_epoch().count());
  const fs::path root =
      fs::temp_directory_path() / ("yaze_cap_detect_" + std::to_string(nonce));
  std::error_code ec;
  fs::remove_all(root, ec);
  ASSERT_TRUE(fs::create_directories(root / "Roms", ec));
  ASSERT_TRUE(fs::create_directories(root / "Data/overworld", ec));
  ASSERT_TRUE(fs::create_directories(root / "Dungeons/Objects/Data", ec));

  auto write_text = [](const fs::path& p, const std::string& text) {
    std::ofstream out(p, std::ios::binary | std::ios::trunc);
    ASSERT_TRUE(out.is_open());
    out << text;
    ASSERT_TRUE(out.good());
  };

  // Dev ROM: vanilla/unpatched markers except ZS v3 byte.
  std::vector<uint8_t> dev_bytes(0x400000, 0x00);
  dev_bytes[0x7FD9] = 0x01;
  dev_bytes[zelda3::OverworldCustomASMHasBeenApplied] = 0xFF;
  dev_bytes[zelda3::kOverworldEntranceExpandedFlagPos] = 0xB8;
  {
    std::ofstream out(root / "rom", std::ios::binary | std::ios::trunc);
    ASSERT_TRUE(out.is_open());
    out.write(reinterpret_cast<const char*>(dev_bytes.data()),
              static_cast<std::streamsize>(dev_bytes.size()));
    ASSERT_TRUE(out.good());
  }

  // Output ROM: ZSO v3, OOSG window header, OOSX 256 entrances, WKPM wall-kit,
  // compiled 16-slot 0x32 dispatch, and water fill table.
  std::vector<uint8_t> out_bytes(0x400000, 0x00);
  out_bytes[0x7FD9] = 0x01;
  out_bytes[zelda3::OverworldCustomASMHasBeenApplied] = 0x03;
  // EA marker + blank 192 streams? No, test OOSG, OOSX, WKPM, 0x32, water fill:
  // OOSG header at PC 0x07FED0
  out_bytes[zelda3::kGfxSheetWindowHeaderPc + 0] = 'O';
  out_bytes[zelda3::kGfxSheetWindowHeaderPc + 1] = 'O';
  out_bytes[zelda3::kGfxSheetWindowHeaderPc + 2] = 'S';
  out_bytes[zelda3::kGfxSheetWindowHeaderPc + 3] = 'G';
  out_bytes[zelda3::kGfxSheetWindowHeaderPc + 4] = 0x01;   // version = 1
  out_bytes[zelda3::kGfxSheetWindowHeaderPc + 6] = 0xDF;   // base
  out_bytes[zelda3::kGfxSheetWindowHeaderPc + 7] = 0x20;   // count = 32
  out_bytes[zelda3::kGfxSheetWindowHeaderPc + 8] = 0x04;   // worlds = 4
  out_bytes[zelda3::kGfxSheetWindowHeaderPc + 10] = 0x80;  // plane_stride = 128
  auto put_le32 = [&](size_t off, uint32_t v) {
    out_bytes[off + 0] = static_cast<uint8_t>(v & 0xFF);
    out_bytes[off + 1] = static_cast<uint8_t>((v >> 8) & 0xFF);
    out_bytes[off + 2] = static_cast<uint8_t>((v >> 16) & 0xFF);
    out_bytes[off + 3] = static_cast<uint8_t>((v >> 24) & 0xFF);
  };
  auto put_le16 = [&](size_t off, uint16_t v) {
    out_bytes[off + 0] = static_cast<uint8_t>(v & 0xFF);
    out_bytes[off + 1] = static_cast<uint8_t>((v >> 8) & 0xFF);
  };
  put_le32(zelda3::kGfxSheetWindowHeaderPc + 12, 0x5DFC00);
  put_le32(zelda3::kGfxSheetWindowHeaderPc + 16, 0x23FD00);
  put_le32(zelda3::kGfxSheetWindowHeaderPc + 20, 0x23FE00);
  put_le32(zelda3::kGfxSheetWindowHeaderPc + 24, 0x23FF00);

  // Expanded entrance flag != 0xB8
  out_bytes[zelda3::kOverworldEntranceExpandedFlagPos] = 0x00;

  // Compiled WKPM v1 dispatch hook at 0x6636 -> JML $2C:8000 -> "WKPM" + "WSR1"
  out_bytes[zelda3::DungeonWallKitMetadata::kDispatchPc + 0] = 0x5C;
  out_bytes[zelda3::DungeonWallKitMetadata::kDispatchPc + 1] = 0x00;
  out_bytes[zelda3::DungeonWallKitMetadata::kDispatchPc + 2] = 0x80;
  out_bytes[zelda3::DungeonWallKitMetadata::kDispatchPc + 3] = 0x2C;
  const size_t wk_pc = SnesToPc(0x2C8000);
  out_bytes[wk_pc + 0] = 0x80;  // BRA +8
  out_bytes[wk_pc + 1] = 0x08;
  out_bytes[wk_pc + 2] = 'W';
  out_bytes[wk_pc + 3] = 'K';
  out_bytes[wk_pc + 4] = 'P';
  out_bytes[wk_pc + 5] = 'M';
  out_bytes[wk_pc + 6] = 1;
  out_bytes[wk_pc + 7] = 0x10;
  out_bytes[wk_pc + 8] = 0x80;
  out_bytes[wk_pc + 9] = 0x2C;
  const size_t desc_pc = SnesToPc(0x2C8010);
  out_bytes[desc_pc + 0] = 'W';
  out_bytes[desc_pc + 1] = 'S';
  out_bytes[desc_pc + 2] = 'R';
  out_bytes[desc_pc + 3] = '1';
  put_le16(desc_pc + 4, 296);  // room_count
  out_bytes[desc_pc + 6] = 1;  // class_count
  out_bytes[desc_pc + 7] = 1;  // profile_count
  out_bytes[desc_pc + 8] = 0;  // kit_row_base
  out_bytes[desc_pc + 9] = 0;  // routed_kits
  for (size_t i = 0; i < 10; ++i) {
    out_bytes[desc_pc + 10 + i * 3 + 0] = 0x00;
    out_bytes[desc_pc + 10 + i * 3 + 1] = 0x81;
    out_bytes[desc_pc + 10 + i * 3 + 2] = 0x2C;
  }

  // Water fill zone table header with 2 zones
  out_bytes[zelda3::kWaterFillTableStart] = 0x02;

  // Compiled 16-slot 0x32 dispatch at 0x8264
  constexpr size_t kWrapper = 0xB541;
  put_le16(0x8264, static_cast<uint16_t>(kWrapper));
  out_bytes[kWrapper + 0] = 0x22;
  out_bytes[kWrapper + 1] = 0x00;
  out_bytes[kWrapper + 2] = 0x81;
  out_bytes[kWrapper + 3] = 0x2D;
  out_bytes[kWrapper + 4] = 0x60;
  const size_t bank_pc = 0x2D * 0x8000;
  const size_t handler_pc = bank_pc + 0x0100;
  const std::vector<uint8_t> prologue = {0xA5, 0xB2, 0x0A, 0x0A, 0x05,
                                         0xB4, 0x0A, 0xAA, 0xBD};
  std::copy(prologue.begin(), prologue.end(), out_bytes.begin() + handler_pc);
  put_le16(handler_pc + 9, 0x8200);
  out_bytes[handler_pc + 11] = 0xAA;
  out_bytes[handler_pc + 12] = 0xBD;
  put_le16(handler_pc + 13, 0x8220);  // 16 slots -> 32 bytes table
  for (size_t i = 0; i < 16; ++i) {
    put_le16(bank_pc + 0x0200 + 2 * i, static_cast<uint16_t>(i * 6));
    out_bytes[bank_pc + 0x0220 + i * 6 + 0] = 0x01;
    out_bytes[bank_pc + 0x0220 + i * 6 + 1] = 0x00;
    out_bytes[bank_pc + 0x0220 + i * 6 + 2] = static_cast<uint8_t>(0x30 + i);
    out_bytes[bank_pc + 0x0220 + i * 6 + 3] = 0x28;
    out_bytes[bank_pc + 0x0220 + i * 6 + 4] = 0x00;
    out_bytes[bank_pc + 0x0220 + i * 6 + 5] = 0x00;
  }

  {
    std::ofstream out(root / "Roms/patched.sfc",
                      std::ios::binary | std::ios::trunc);
    ASSERT_TRUE(out.is_open());
    out.write(reinterpret_cast<const char*>(out_bytes.data()),
              static_cast<std::streamsize>(out_bytes.size()));
    ASSERT_TRUE(out.good());
  }

  write_text(root / "Data/overworld/magic_bean_spots.json", "{}");
  write_text(root / "Roms/hack_manifest.json",
             R"({"manifest_version": 2, "hack_name": "CapTest",
          "build_pipeline": {"dev_rom": "rom", "patched_rom": "Roms/patched.sfc"}})");
  std::vector<std::string> obj32_files;
  for (size_t i = 0; i < 16; ++i) {
    const std::string name = "slot_" + std::to_string(i) + ".bin";
    obj32_files.push_back(name);
    std::ofstream out(root / "Dungeons/Objects/Data" / name,
                      std::ios::binary | std::ios::trunc);
    const std::array<uint8_t, 6> bin = {
        0x01, 0x00, static_cast<uint8_t>(0x30 + i), 0x28, 0x00, 0x00};
    out.write(reinterpret_cast<const char*>(bin.data()), bin.size());
  }

  YazeProject project;
  project.name = "Capability Detection Test";
  project.filepath = (root / "project.yaze").string();
  project.rom_filename = "rom";
  project.code_folder = ".";
  project.output_folder = "Roms";
  project.hack_manifest_file = "Roms/hack_manifest.json";
  project.custom_objects_folder = "Dungeons/Objects/Data";
  project.custom_object_files[0x32] = obj32_files;
  project.custom_collision_json = "Data/custom_collision.json";
  project.dungeon_tile_patterns = "Dungeons/house_walls.asm";
  project.graphics_sheets.source_spec =
      "Data/graphics/source_sprite_sheets.json";
  ApplyCapabilityTier(ProjectCapabilityTier::kVanilla, &project.feature_flags);
  project.feature_flags.dungeon.kSaveCollision = false;
  project.feature_flags.dungeon.kSaveWaterFillZones = false;
  ASSERT_TRUE(project.Save().ok());

  YazeProject reopened;
  ASSERT_TRUE(reopened.Open(project.filepath).ok());
  const std::string resolved_output = reopened.ResolveConfiguredOutputRomPath();
  EXPECT_EQ(fs::path(resolved_output).filename(), "patched.sfc");

  const auto report = InspectProjectCapabilities(reopened);
  EXPECT_EQ(report.opted_in_tier, ProjectCapabilityTier::kVanilla);
  EXPECT_TRUE(report.HasUnoptedDetectedExpansions());
  EXPECT_TRUE(report.custom_overworld.detected_in_output_rom);
  EXPECT_TRUE(report.expanded_graphics_sheets.detected_in_output_rom);
  EXPECT_TRUE(report.expanded_entrances.detected_in_output_rom);
  EXPECT_TRUE(report.expanded_transports.detected_in_project);
  EXPECT_TRUE(report.compiled_wall_kits.detected_in_output_rom);
  EXPECT_TRUE(report.custom_objects.detected_in_output_rom);
  EXPECT_TRUE(report.object32_compiled_in_output_rom);
  EXPECT_EQ(report.object32_detected_slots, 16);
  EXPECT_TRUE(report.dungeon_collision.detected_in_project);
  EXPECT_TRUE(report.water_fill_zones.detected_in_output_rom);
  EXPECT_EQ(report.expanded_graphics_sheets.state(),
            CapabilityState::kDetectedInProjectOrOutputRom);

  EXPECT_GT(
      SyncFeatureFlagsToDetectedCapabilities(report, &reopened.feature_flags),
      0);
  EXPECT_TRUE(reopened.feature_flags.overworld.kLoadCustomOverworld);
  EXPECT_TRUE(reopened.feature_flags.kEnableExpandedGraphicsSheets);
  EXPECT_TRUE(reopened.feature_flags.kEnableExpandedEntrances);
  EXPECT_TRUE(reopened.feature_flags.kEnableExpandedTransports);
  EXPECT_TRUE(reopened.feature_flags.kEnableCompiledWallKits);
  EXPECT_TRUE(reopened.feature_flags.kEnableCustomObjects);
  EXPECT_TRUE(reopened.feature_flags.dungeon.kSaveCollision);
  EXPECT_TRUE(reopened.feature_flags.dungeon.kSaveWaterFillZones);
  EXPECT_FALSE(reopened.feature_flags.kEnableObject32PrisonSlots);

  const auto synced = InspectProjectCapabilities(reopened);
  EXPECT_FALSE(synced.HasUnoptedDetectedExpansions());
  EXPECT_EQ(synced.expanded_graphics_sheets.state(), CapabilityState::kActive);

  fs::remove_all(root, ec);
}

}  // namespace
}  // namespace yaze::project
