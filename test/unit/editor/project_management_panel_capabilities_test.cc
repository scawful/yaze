#include "app/editor/shell/windows/project_management_panel.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "absl/cleanup/cleanup.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "app/editor/editor_manager.h"
#include "app/gfx/backend/null_renderer.h"
#include "app/gui/automation/widget_id_registry.h"
#include "core/features.h"
#include "core/project.h"
#include "editor_test_support.h"
#include "imgui/imgui.h"
#include "imgui/imgui_internal.h"
#include "rom/rom.h"
#include "rom/snes.h"
#include "testing.h"
#include "unique_temp_path.h"
#include "zelda3/dungeon/custom_object.h"
#include "zelda3/dungeon/dungeon_rom_addresses.h"
#include "zelda3/dungeon/dungeon_wall_kit_metadata.h"
#include "zelda3/gfx_sheet_storage.h"
#include "zelda3/overworld/overworld_entrance.h"
#include "zelda3/overworld/overworld_version_helper.h"

namespace yaze::editor {
namespace {

namespace fs = std::filesystem;

struct ScopedImGuiContext {
  ScopedImGuiContext() {
    context = ImGui::CreateContext();
    ImGui::SetCurrentContext(context);
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = ImVec2(1280.0f, 3200.0f);
    io.DeltaTime = 1.0f / 60.0f;
    io.Fonts->AddFontDefault();
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
  }

  ~ScopedImGuiContext() {
    gui::WidgetIdRegistry::Instance().Clear();
    if (context != nullptr) {
      ImGui::DestroyContext(context);
      context = nullptr;
    }
  }

  ImGuiContext* context = nullptr;
};

struct FeatureFlagsGuard {
  core::FeatureFlags::Flags previous = core::FeatureFlags::get();
  ~FeatureFlagsGuard() { core::FeatureFlags::get() = previous; }
};

struct ScopedCustomObjectManagerState {
  std::optional<uint64_t> previous_context_id =
      zelda3::CustomObjectManager::Get().active_runtime_context_id();
  zelda3::CustomObjectManager::State previous =
      zelda3::CustomObjectManager::Get().SnapshotState();
  ~ScopedCustomObjectManagerState() {
    auto& manager = zelda3::CustomObjectManager::Get();
    if (previous_context_id.has_value()) {
      manager.ActivateRuntimeContext(*previous_context_id, previous);
    } else {
      manager.ActivateStandaloneContext();
      manager.RestoreState(previous);
    }
  }
};

struct ScopedTempDir {
  fs::path path;
  explicit ScopedTempDir(fs::path p) : path(std::move(p)) {
    fs::create_directories(path);
  }
  ~ScopedTempDir() {
    std::error_code ec;
    fs::remove_all(path, ec);
  }
};

void WriteBinaryFile(const fs::path& path, const std::vector<uint8_t>& bytes) {
  fs::create_directories(path.parent_path());
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  ASSERT_TRUE(out.is_open()) << path;
  out.write(reinterpret_cast<const char*>(bytes.data()),
            static_cast<std::streamsize>(bytes.size()));
  ASSERT_TRUE(out.good()) << path;
}

void WriteTextFile(const fs::path& path, const std::string& text) {
  fs::create_directories(path.parent_path());
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  ASSERT_TRUE(out.is_open()) << path;
  out << text;
  ASSERT_TRUE(out.good()) << path;
}

std::vector<uint8_t> BuildDevSfcBytes() {
  std::vector<uint8_t> bytes(0x400000, 0x00);
  const std::string title = "ORACLE DEV TEST";
  for (size_t i = 0; i < title.size(); ++i) {
    bytes[0x7FC0 + i] = static_cast<uint8_t>(title[i]);
  }
  bytes[0x7FD9] = 0x01;
  bytes[zelda3::OverworldCustomASMHasBeenApplied] = 0xFF;
  bytes[zelda3::kOverworldEntranceExpandedFlagPos] = 0xB8;
  return bytes;
}

std::vector<uint8_t> BuildExpandedOutputSfcBytes(
    const std::vector<std::vector<uint8_t>>& obj32_payloads) {
  std::vector<uint8_t> out = BuildDevSfcBytes();
  auto put_le16 = [&](size_t off, uint16_t v) {
    out[off + 0] = static_cast<uint8_t>(v & 0xFF);
    out[off + 1] = static_cast<uint8_t>((v >> 8) & 0xFF);
  };
  auto put_le32 = [&](size_t off, uint32_t v) {
    out[off + 0] = static_cast<uint8_t>(v & 0xFF);
    out[off + 1] = static_cast<uint8_t>((v >> 8) & 0xFF);
    out[off + 2] = static_cast<uint8_t>((v >> 16) & 0xFF);
    out[off + 3] = static_cast<uint8_t>((v >> 24) & 0xFF);
  };

  out[zelda3::OverworldCustomASMHasBeenApplied] = 0x03;

  // OOSG v1 window header
  out[zelda3::kGfxSheetWindowHeaderPc + 0] = 'O';
  out[zelda3::kGfxSheetWindowHeaderPc + 1] = 'O';
  out[zelda3::kGfxSheetWindowHeaderPc + 2] = 'S';
  out[zelda3::kGfxSheetWindowHeaderPc + 3] = 'G';
  out[zelda3::kGfxSheetWindowHeaderPc + 4] = 0x01;
  out[zelda3::kGfxSheetWindowHeaderPc + 6] = 0xDF;
  out[zelda3::kGfxSheetWindowHeaderPc + 7] = 0x20;
  out[zelda3::kGfxSheetWindowHeaderPc + 8] = 0x04;
  out[zelda3::kGfxSheetWindowHeaderPc + 10] = 0x80;
  put_le32(zelda3::kGfxSheetWindowHeaderPc + 12, 0x5DFC00);
  put_le32(zelda3::kGfxSheetWindowHeaderPc + 16, 0x23FD00);
  put_le32(zelda3::kGfxSheetWindowHeaderPc + 20, 0x23FE00);
  put_le32(zelda3::kGfxSheetWindowHeaderPc + 24, 0x23FF00);

  // Expanded entrance flag != 0xB8
  out[zelda3::kOverworldEntranceExpandedFlagPos] = 0x00;

  // Compiled WKPM v1 hook at 0x6636 -> JML $2C:8000 -> "WKPM" + "WSR1"
  out[zelda3::DungeonWallKitMetadata::kDispatchPc + 0] = 0x5C;
  out[zelda3::DungeonWallKitMetadata::kDispatchPc + 1] = 0x00;
  out[zelda3::DungeonWallKitMetadata::kDispatchPc + 2] = 0x80;
  out[zelda3::DungeonWallKitMetadata::kDispatchPc + 3] = 0x2C;
  const size_t wk_pc = SnesToPc(0x2C8000);
  out[wk_pc + 0] = 0x80;
  out[wk_pc + 1] = 0x08;
  out[wk_pc + 2] = 'W';
  out[wk_pc + 3] = 'K';
  out[wk_pc + 4] = 'P';
  out[wk_pc + 5] = 'M';
  out[wk_pc + 6] = 1;
  out[wk_pc + 7] = 0x10;
  out[wk_pc + 8] = 0x80;
  out[wk_pc + 9] = 0x2C;
  const size_t desc_pc = SnesToPc(0x2C8010);
  out[desc_pc + 0] = 'W';
  out[desc_pc + 1] = 'S';
  out[desc_pc + 2] = 'R';
  out[desc_pc + 3] = '1';
  put_le16(desc_pc + 4, 296);
  out[desc_pc + 6] = 1;
  out[desc_pc + 7] = 1;
  out[desc_pc + 8] = 0;
  out[desc_pc + 9] = 0;
  for (size_t i = 0; i < 10; ++i) {
    out[desc_pc + 10 + i * 3 + 0] = 0x00;
    out[desc_pc + 10 + i * 3 + 1] = 0x81;
    out[desc_pc + 10 + i * 3 + 2] = 0x2C;
  }

  // Water fill zone table header
  out[zelda3::kWaterFillTableStart] = 0x02;

  // Compiled 16-slot 0x32 dispatch in bank 0x2D
  constexpr size_t kWrapper = 0xB541;
  put_le16(0x8264, static_cast<uint16_t>(kWrapper));
  out[kWrapper + 0] = 0x22;
  out[kWrapper + 1] = 0x00;
  out[kWrapper + 2] = 0x81;
  out[kWrapper + 3] = 0x2D;
  out[kWrapper + 4] = 0x60;

  const size_t bank_pc = 0x2D * 0x8000;
  const size_t handler_pc = bank_pc + 0x0100;
  const std::vector<uint8_t> prologue = {0xA5, 0xB2, 0x0A, 0x0A, 0x05,
                                         0xB4, 0x0A, 0xAA, 0xBD};
  std::copy(prologue.begin(), prologue.end(), out.begin() + handler_pc);
  put_le16(handler_pc + 9, 0x8200);
  out[handler_pc + 11] = 0xAA;
  out[handler_pc + 12] = 0xBD;
  const uint16_t data_base =
      static_cast<uint16_t>(0x8200 + 2 * obj32_payloads.size());
  put_le16(handler_pc + 13, data_base);

  size_t cursor_pc = bank_pc + 0x0200 + 2 * obj32_payloads.size();
  for (size_t i = 0; i < obj32_payloads.size(); ++i) {
    put_le16(bank_pc + 0x0200 + 2 * i,
             static_cast<uint16_t>(
                 cursor_pc - (bank_pc + 0x0200 + 2 * obj32_payloads.size())));
    std::copy(obj32_payloads[i].begin(), obj32_payloads[i].end(),
              out.begin() + cursor_pc);
    cursor_pc += obj32_payloads[i].size();
  }
  return out;
}

std::vector<std::string> SkyObject32Filenames() {
  return {
      "furnace.bin",
      "firewood.bin",
      "ice_chair.bin",
      "track_floor_T_N.bin",
      "track_floor_T_S.bin",
      "track_floor_T_E.bin",
      "track_floor_T_W.bin",
      "track_T_N.bin",
      "track_T_S.bin",
      "track_T_E.bin",
      "track_T_W.bin",
      "timber_kettle.bin",
      "sky_crack_hairline.bin",
      "sky_crack_vent.bin",
      "sky_crack_fissure.bin",
      "sky_crack_diag.bin",
  };
}

std::vector<std::vector<uint8_t>> SkyObject32Payloads() {
  std::vector<std::vector<uint8_t>> payloads;
  for (size_t i = 0; i < 16; ++i) {
    payloads.push_back(
        {0x01, 0x00, static_cast<uint8_t>(0x30 + i), 0x28, 0x00, 0x00});
  }
  return payloads;
}

std::string BuildSkyObjectHandlerSource(const std::vector<std::string>& files) {
  std::string text =
      "; Object handler\norg $2C8017\n\nCustomObjectHandler2:\n{\n"
      "  PHB : PHK : PLB\n  RTL\n\n  .ObjOffset\n";
  for (size_t i = 0; i < files.size(); ++i) {
    text += absl::StrFormat("    dw .Slot%02zu-.ObjData ; %02X\n", i, i);
  }
  text += "\n  .ObjData\n";
  for (size_t i = 0; i < files.size(); ++i) {
    text += absl::StrFormat("    .Slot%02zu\n      incbin Data/%s\n", i,
                            files[i].c_str());
  }
  text += "}\n";
  return text;
}

std::optional<gui::WidgetIdRegistry::WidgetInfo> FindWidgetByLabel(
    const std::string& normalized_label) {
  for (const auto& [path, info] :
       gui::WidgetIdRegistry::Instance().GetAllWidgets()) {
    if (info.label == normalized_label) {
      return info;
    }
  }
  return std::nullopt;
}

TEST(ProjectManagementPanelCapabilitiesTest,
     LayoutScalesCleanlyAcrossFontScalesAndWidths) {
  ScopedImGuiContext imgui;
  ScopedTempDir temp(::yaze::test::UniqueTempPath("yaze_pmp_scale"));

  const auto filenames = SkyObject32Filenames();
  const auto payloads = SkyObject32Payloads();
  for (size_t i = 0; i < filenames.size(); ++i) {
    WriteBinaryFile(temp.path / "Dungeons/Objects/Data" / filenames[i],
                    payloads[i]);
  }
  WriteBinaryFile(temp.path / "rom", BuildDevSfcBytes());
  WriteBinaryFile(temp.path / "Roms/patched.sfc",
                  BuildExpandedOutputSfcBytes(payloads));
  WriteTextFile(temp.path / "Roms/hack_manifest.json",
                R"({"manifest_version": 2, "hack_name": "ScaleTest",
          "build_pipeline": {"dev_rom": "rom", "patched_rom": "Roms/patched.sfc"}})");
  WriteTextFile(temp.path / "Data/overworld/magic_bean_spots.json", "{}");
  WriteTextFile(temp.path / "Data/graphics/source_sprite_sheets.json",
                R"({"sheets": []})");

  project::YazeProject proj;
  proj.name = "Scale Test Project";
  proj.filepath = (temp.path / "project.yaze").string();
  proj.rom_filename = "rom";
  proj.code_folder = ".";
  proj.output_folder = "Roms";
  proj.hack_manifest_file = "Roms/hack_manifest.json";
  proj.custom_objects_folder = "Dungeons/Objects/Data";
  proj.custom_object_files[0x32] = filenames;
  proj.custom_collision_json = "Data/custom_collision.json";
  proj.dungeon_tile_patterns = "Dungeons/house_walls.asm";
  proj.graphics_sheets.source_spec = "Data/graphics/source_sprite_sheets.json";
  project::ApplyCapabilityTier(project::ProjectCapabilityTier::kVanilla,
                               &proj.feature_flags);
  proj.feature_flags.dungeon.kSaveCollision = false;
  proj.feature_flags.dungeon.kSaveWaterFillZones = false;
  ASSERT_OK(proj.Save());

  project::YazeProject reopened;
  ASSERT_OK(reopened.Open(proj.filepath));

  Rom dev_rom;
  ASSERT_OK(dev_rom.LoadFromFile((temp.path / "rom").string()));

  ProjectManagementPanel panel;
  panel.SetProject(&reopened);
  panel.SetRom(&dev_rom);
  panel.SetBuildLogOutput("Assembling project...\nBuild complete.");

  const auto draw_at = [&](float width, float scale) {
    ImGui::GetStyle().FontScaleMain = scale;
    ImGui::GetIO().DisplaySize = ImVec2(1280.0f, 3200.0f);
    gui::WidgetIdRegistry::Instance().Clear();
    ImGui::NewFrame();
    ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f));
    ImGui::SetNextWindowSize(ImVec2(width, 3000.0f));
    ImGui::Begin("ProjectPanelHost", nullptr, ImGuiWindowFlags_NoSavedSettings);
    panel.Draw();
    ImGuiWindow* win = ImGui::GetCurrentWindow();
    const ImRect inner = win->InnerRect;
    const float max_x = win->DC.CursorMaxPos.x;
    ImGui::End();
    ImGui::Render();
    return std::pair<ImRect, float>{inner, max_x};
  };

  for (float scale : {0.9f, 1.0f, 1.25f, 1.5f}) {
    for (float width : {320.0f, 440.0f}) {
      SCOPED_TRACE(::testing::Message()
                   << "width=" << width << " scale=" << scale);
      const auto [inner, max_x] = draw_at(width, scale);
      EXPECT_LE(max_x, inner.Max.x + 2.0f);

      for (const char* label :
           {"Vanilla", "ZScream", "Yaze Expanded", "Sync Detected Flags",
            "Save Project", "Build Project", "Run Project Output"}) {
        const auto widget = FindWidgetByLabel(label);
        ASSERT_TRUE(widget.has_value()) << label;
        EXPECT_TRUE(widget->visible);
        EXPECT_TRUE(widget->bounds.valid);
        EXPECT_GE(widget->bounds.min_x, inner.Min.x - 1.0f) << label;
        EXPECT_LE(widget->bounds.max_x, inner.Max.x + 1.0f) << label;
        EXPECT_GT(widget->bounds.max_x - widget->bounds.min_x, 12.0f) << label;
        EXPECT_GT(widget->bounds.max_y - widget->bounds.min_y, 10.0f) << label;
      }
    }
  }

  // Narrow width at 1.5x should stack tier buttons; wide at 1.0x lays one row.
  draw_at(280.0f, 1.5f);
  const auto narrow_v = FindWidgetByLabel("Vanilla");
  const auto narrow_y = FindWidgetByLabel("Yaze Expanded");
  ASSERT_TRUE(narrow_v.has_value());
  ASSERT_TRUE(narrow_y.has_value());
  EXPECT_GT(narrow_y->bounds.min_y, narrow_v->bounds.min_y + 4.0f);

  draw_at(500.0f, 1.0f);
  const auto wide_v = FindWidgetByLabel("Vanilla");
  const auto wide_y = FindWidgetByLabel("Yaze Expanded");
  ASSERT_TRUE(wide_v.has_value());
  ASSERT_TRUE(wide_y.has_value());
  EXPECT_NEAR(wide_v->bounds.min_y, wide_y->bounds.min_y, 2.0f);
}

TEST(ProjectManagementPanelCapabilitiesTest,
     SyncDetectedFlagsUpdatesDirtyStateAndInvokesCallback) {
  ScopedImGuiContext imgui;
  ScopedTempDir temp(::yaze::test::UniqueTempPath("yaze_pmp_sync"));

  const auto filenames = SkyObject32Filenames();
  const auto payloads = SkyObject32Payloads();
  for (size_t i = 0; i < filenames.size(); ++i) {
    WriteBinaryFile(temp.path / "Dungeons/Objects/Data" / filenames[i],
                    payloads[i]);
  }
  WriteBinaryFile(temp.path / "rom", BuildDevSfcBytes());
  WriteBinaryFile(temp.path / "Roms/patched.sfc",
                  BuildExpandedOutputSfcBytes(payloads));
  WriteTextFile(temp.path / "Roms/hack_manifest.json",
                R"({"manifest_version": 2, "hack_name": "SyncTest",
          "build_pipeline": {"dev_rom": "rom", "patched_rom": "Roms/patched.sfc"}})");
  WriteTextFile(temp.path / "Data/overworld/magic_bean_spots.json", "{}");
  WriteTextFile(temp.path / "Data/graphics/source_sprite_sheets.json",
                R"({"sheets": []})");

  project::YazeProject proj;
  proj.name = "Sync Test";
  proj.filepath = (temp.path / "project.yaze").string();
  proj.rom_filename = "rom";
  proj.code_folder = ".";
  proj.output_folder = "Roms";
  proj.hack_manifest_file = "Roms/hack_manifest.json";
  proj.custom_objects_folder = "Dungeons/Objects/Data";
  proj.custom_object_files[0x32] = filenames;
  proj.custom_collision_json = "Data/custom_collision.json";
  proj.dungeon_tile_patterns = "Dungeons/house_walls.asm";
  proj.graphics_sheets.source_spec = "Data/graphics/source_sprite_sheets.json";
  project::ApplyCapabilityTier(project::ProjectCapabilityTier::kVanilla,
                               &proj.feature_flags);
  proj.feature_flags.dungeon.kSaveCollision = false;
  proj.feature_flags.dungeon.kSaveWaterFillZones = false;
  ASSERT_OK(proj.Save());

  project::YazeProject reopened;
  ASSERT_OK(reopened.Open(proj.filepath));

  Rom dev_rom;
  ASSERT_OK(dev_rom.LoadFromFile((temp.path / "rom").string()));

  ProjectManagementPanel panel;
  panel.SetProject(&reopened);
  panel.SetRom(&dev_rom);
  int callback_count = 0;
  panel.SetFeatureFlagsChangedCallback([&] { ++callback_count; });

  const auto frame = [&]() {
    ImGui::GetStyle().FontScaleMain = 1.0f;
    ImGui::GetIO().DisplaySize = ImVec2(1280.0f, 3200.0f);
    gui::WidgetIdRegistry::Instance().Clear();
    ImGui::NewFrame();
    ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f));
    ImGui::SetNextWindowSize(ImVec2(420.0f, 3000.0f));
    ImGui::Begin("ProjectSyncHost", nullptr, ImGuiWindowFlags_NoSavedSettings);
    panel.Draw();
    ImGui::End();
    ImGui::Render();
  };

  frame();
  const auto sync_btn = FindWidgetByLabel("Sync Detected Flags");
  ASSERT_TRUE(sync_btn.has_value());
  ASSERT_TRUE(sync_btn->bounds.valid);
  const float cx = (sync_btn->bounds.min_x + sync_btn->bounds.max_x) * 0.5f;
  const float cy = (sync_btn->bounds.min_y + sync_btn->bounds.max_y) * 0.5f;

  ImGuiIO& io = ImGui::GetIO();
  io.AddMousePosEvent(cx, cy);
  frame();
  io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
  frame();
  io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
  frame();
  // Next frame draws the synced report without the Sync button.
  frame();

  EXPECT_EQ(callback_count, 1);
  EXPECT_TRUE(panel.IsProjectDirty());
  EXPECT_TRUE(reopened.feature_flags.overworld.kLoadCustomOverworld);
  EXPECT_TRUE(reopened.feature_flags.kEnableExpandedGraphicsSheets);
  EXPECT_TRUE(reopened.feature_flags.kEnableExpandedEntrances);
  EXPECT_TRUE(reopened.feature_flags.kEnableExpandedTransports);
  EXPECT_TRUE(reopened.feature_flags.kEnableCompiledWallKits);
  EXPECT_TRUE(reopened.feature_flags.kEnableCustomObjects);
  EXPECT_TRUE(reopened.feature_flags.dungeon.kSaveCollision);
  EXPECT_TRUE(reopened.feature_flags.dungeon.kSaveWaterFillZones);
  EXPECT_FALSE(reopened.feature_flags.kEnableObject32PrisonSlots);
  EXPECT_FALSE(FindWidgetByLabel("Sync Detected Flags").has_value());
}

TEST(ProjectManagementPanelCapabilitiesTest,
     EditorManagerAdmitsSkyObject32FromOutputRomWhenActiveRomIsDev) {
  FeatureFlagsGuard flag_guard;
  ScopedCustomObjectManagerState obj_guard;
  ScopedImGuiContext imgui;
  ScopedTempDir temp(::yaze::test::UniqueTempPath("yaze_mgr_obj32_out"));

  const auto filenames = SkyObject32Filenames();
  const auto payloads = SkyObject32Payloads();
  for (size_t i = 0; i < filenames.size(); ++i) {
    WriteBinaryFile(temp.path / "Dungeons/Objects/Data" / filenames[i],
                    payloads[i]);
  }
  WriteBinaryFile(temp.path / "rom", BuildDevSfcBytes());
  WriteBinaryFile(temp.path / "Roms/patched.sfc",
                  BuildExpandedOutputSfcBytes(payloads));
  WriteTextFile(temp.path / "Roms/hack_manifest.json",
                R"({"manifest_version": 2, "hack_name": "Obj32OutTest",
          "build_pipeline": {"dev_rom": "rom", "patched_rom": "Roms/patched.sfc"}})");

  project::YazeProject proj;
  proj.name = "Sky Output ROM Test";
  proj.filepath = (temp.path / "project.yaze").string();
  proj.rom_filename = "rom";
  proj.code_folder = ".";
  proj.output_folder = "Roms";
  proj.hack_manifest_file = "Roms/hack_manifest.json";
  proj.custom_objects_folder = "Dungeons/Objects/Data";
  proj.custom_object_files[0x32] = filenames;
  project::ApplyCapabilityTier(project::ProjectCapabilityTier::kVanilla,
                               &proj.feature_flags);
  proj.feature_flags.kEnableObject32PrisonSlots = false;
  ASSERT_OK(proj.Save());

  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  ASSERT_OK(manager->OpenRomOrProject(proj.filepath));

  EXPECT_EQ(zelda3::CustomObjectManager::RuntimeSubtypeCountForObject(0x32),
            16);
  for (int subtype = 0x0B; subtype <= 0x0F; ++subtype) {
    const auto obj =
        zelda3::CustomObjectManager::Get().GetObjectInternal(0x32, subtype);
    ASSERT_TRUE(obj.ok()) << subtype << ": " << obj.status();
    ASSERT_EQ((*obj)->tiles.size(), 1u);
    EXPECT_EQ((*obj)->tiles[0].tile_data, 0x2830 + subtype);
  }
}

TEST(ProjectManagementPanelCapabilitiesTest,
     EditorManagerAdmitsSkyObject32FromSourceHandlerWithoutOutputRom) {
  FeatureFlagsGuard flag_guard;
  ScopedCustomObjectManagerState obj_guard;
  ScopedImGuiContext imgui;
  ScopedTempDir temp(::yaze::test::UniqueTempPath("yaze_mgr_obj32_src"));

  const auto filenames = SkyObject32Filenames();
  const auto payloads = SkyObject32Payloads();
  for (size_t i = 0; i < filenames.size(); ++i) {
    WriteBinaryFile(temp.path / "Dungeons/Objects/Data" / filenames[i],
                    payloads[i]);
  }
  WriteTextFile(temp.path / "Dungeons/Objects/object_handler.asm",
                BuildSkyObjectHandlerSource(filenames));
  WriteBinaryFile(temp.path / "rom", BuildDevSfcBytes());

  project::YazeProject proj;
  proj.name = "Sky Source Fallback Test";
  proj.filepath = (temp.path / "project.yaze").string();
  proj.rom_filename = "rom";
  proj.code_folder = ".";
  proj.custom_objects_folder = "Dungeons/Objects/Data";
  proj.custom_object_files[0x32] = filenames;
  project::ApplyCapabilityTier(project::ProjectCapabilityTier::kVanilla,
                               &proj.feature_flags);
  proj.feature_flags.kEnableCustomObjects = true;
  proj.feature_flags.kEnableObject32PrisonSlots = false;
  ASSERT_OK(proj.Save());

  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  ASSERT_OK(manager->OpenRomOrProject(proj.filepath));

  EXPECT_EQ(zelda3::CustomObjectManager::RuntimeSubtypeCountForObject(0x32),
            16);
  for (int subtype = 0x0B; subtype <= 0x0F; ++subtype) {
    const auto obj =
        zelda3::CustomObjectManager::Get().GetObjectInternal(0x32, subtype);
    ASSERT_TRUE(obj.ok()) << subtype << ": " << obj.status();
    ASSERT_EQ((*obj)->tiles.size(), 1u);
    EXPECT_EQ((*obj)->tiles[0].tile_data, 0x2830 + subtype);
  }
}

TEST(ProjectManagementPanelCapabilitiesTest,
     SoftwareUpdateGuardsUnsavedEditsAndSupportsCheckInstallAndRollback) {
  ScopedImGuiContext imgui;
  ScopedTempDir temp(::yaze::test::UniqueTempPath("yaze_pmp_updates"));

  const fs::path rel_prev =
      temp.path / "dev" / "releases" / "20261203-100000.prev";
  const fs::path rel_curr =
      temp.path / "dev" / "releases" / "20261204-120000.curr";
  const fs::path prev_bin =
      rel_prev / "yaze.app" / "Contents" / "MacOS" / "yaze";
  const fs::path curr_bin =
      rel_curr / "yaze.app" / "Contents" / "MacOS" / "yaze";
  WriteTextFile(prev_bin, "previous-binary-bytes");
  WriteTextFile(curr_bin, "current-binary-bytes-newer");

  const std::string running_sha(64, '1');
  const std::string prev_sha(64, 'a');
  const std::string curr_sha(64, 'b');

  WriteTextFile(rel_prev / "yaze.sha256", prev_sha + "  yaze.app\n");
  WriteTextFile(rel_prev / "BUILD_INFO.txt",
                "commit=aaaaaaa1111111\n"
                "describe=v0.9.0-gaaaaaaa\n"
                "version=0.9.0\n"
                "build_number=410\n"
                "channel=dev\n");
  WriteTextFile(rel_prev / "CHANGES.txt",
                "# channel=dev\n## Fixes\n1111111 fix: previous patch\n");

  WriteTextFile(rel_curr / "yaze.sha256", curr_sha + "  yaze.app\n");
  WriteTextFile(rel_curr / "BUILD_INFO.txt",
                "commit=bbbbbbb2222222\n"
                "describe=v0.9.0-gbbbbbbb\n"
                "version=0.9.0\n"
                "build_number=420\n"
                "channel=dev\n");
  WriteTextFile(rel_curr / "CHANGES.txt",
                "# channel=dev\n## Features\n2222222 feat(ui): update panel\n");

  const fs::path current_link = temp.path / "dev" / "current";
  const fs::path previous_link = temp.path / "dev" / "previous";
  fs::create_directory_symlink(rel_curr, current_link);
  fs::create_directory_symlink(rel_prev, previous_link);

  project::YazeProject proj;
  proj.name = "Update Test";
  proj.filepath = (temp.path / "project.yaze").string();
  ASSERT_OK(proj.Save());

  ProjectManagementPanel panel;
  panel.SetProject(&proj, /*dirty=*/true);
  util::BuildIdentity running_id;
  running_id.version = "0.9.0";
  running_id.build_number = "415";
  running_id.git_sha = "1111111";
  running_id.channel = "dev";
  panel.SetUpdateBuildIdentityOverride(running_id);
  panel.SetUpdateChannelDirOverride(current_link, running_sha);

  int save_calls = 0;
  int install_relaunch_calls = 0;
  int rollback_relaunch_calls = 0;
  panel.SetSaveProjectCallback([&]() {
    ++save_calls;
    return absl::OkStatus();
  });
  panel.SetUpdateRelaunchCallback(
      [&](const core::LocalUpdateStatus&, bool is_rollback) {
        if (is_rollback) {
          ++rollback_relaunch_calls;
        } else {
          ++install_relaunch_calls;
        }
        return absl::OkStatus();
      });

  const auto frame = [&]() {
    ImGui::GetStyle().FontScaleMain = 1.0f;
    ImGui::GetIO().DisplaySize = ImVec2(1280.0f, 3200.0f);
    gui::WidgetIdRegistry::Instance().Clear();
    ImGui::NewFrame();
    ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f));
    ImGui::SetNextWindowSize(ImVec2(420.0f, 3000.0f));
    ImGui::Begin("ProjectUpdateHost", nullptr,
                 ImGuiWindowFlags_NoSavedSettings);
    panel.Draw();
    ImGui::End();
    ImGui::Render();
  };

  const auto click_button = [&](const char* label) {
    frame();
    const auto btn = FindWidgetByLabel(label);
    ASSERT_TRUE(btn.has_value()) << label;
    ASSERT_TRUE(btn->bounds.valid) << label;
    const float cx = (btn->bounds.min_x + btn->bounds.max_x) * 0.5f;
    const float cy = (btn->bounds.min_y + btn->bounds.max_y) * 0.5f;
    ImGuiIO& io = ImGui::GetIO();
    io.AddMousePosEvent(cx, cy);
    frame();
    io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
    frame();
    io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
    frame();
    frame();
  };

  click_button("Check Now");
  ASSERT_TRUE(panel.update_status().has_value());
  ASSERT_TRUE(panel.update_status()->ok());
  EXPECT_TRUE((*panel.update_status())->update_available);
  EXPECT_EQ((*panel.update_status())->build_number, 420);
  EXPECT_TRUE((*panel.update_status())->has_previous_release);

  // Dirty project: clicking Install & Relaunch must refuse and prompt to save.
  click_button("Install & Relaunch");
  EXPECT_EQ(install_relaunch_calls, 0);
  EXPECT_NE(panel.update_action_message().find("Unsaved edits"),
            std::string::npos);
  ASSERT_TRUE(FindWidgetByLabel("Save & Continue").has_value());

  // Saving clears dirty and proceeds with Install & Relaunch.
  click_button("Save & Continue");
  EXPECT_EQ(save_calls, 1);
  EXPECT_FALSE(panel.IsProjectDirty());
  EXPECT_EQ(install_relaunch_calls, 1);

  // Dirty again via callback: Rollback to Previous refuses until saved/clean.
  bool external_dirty = true;
  panel.SetHasUnsavedEditsCallback([&]() { return external_dirty; });
  click_button("Rollback to Previous");
  EXPECT_EQ(rollback_relaunch_calls, 0);
  EXPECT_EQ(fs::weakly_canonical(current_link), fs::weakly_canonical(rel_curr));
  EXPECT_NE(panel.update_action_message().find("Unsaved edits"),
            std::string::npos);
  click_button("Cancel Update Action");

#ifdef _WIN32
  // RollbackLocalUpdateChannel needs an atomic symlink swap, which the local
  // update channel only implements on POSIX hosts.
  GTEST_SKIP() << "Atomic symlink swap is not supported on Windows";
#endif
  // Clean session: Rollback to Previous asks for confirmation, then swaps.
  external_dirty = false;
  click_button("Rollback to Previous");
  EXPECT_EQ(rollback_relaunch_calls, 0);
  ASSERT_TRUE(FindWidgetByLabel("Confirm Rollback").has_value());
  click_button("Confirm Rollback");
  EXPECT_EQ(rollback_relaunch_calls, 1);
  EXPECT_EQ(fs::weakly_canonical(current_link), fs::weakly_canonical(rel_prev));
  EXPECT_EQ(fs::weakly_canonical(previous_link),
            fs::weakly_canonical(rel_curr));
  ASSERT_TRUE(panel.update_status().has_value());
  ASSERT_TRUE(panel.update_status()->ok());
  EXPECT_EQ((*panel.update_status())->build_number, 410);
}

TEST(ProjectManagementPanelCapabilitiesTest,
     SoftwareUpdateRendersCleanlyWithoutLoadedProject) {
  ScopedImGuiContext imgui;
  ProjectManagementPanel panel;
  util::BuildIdentity running_id;
  running_id.version = "0.9.0";
  running_id.build_number = "415";
  running_id.git_sha = "1111111";
  running_id.channel = "dev";
  panel.SetUpdateBuildIdentityOverride(running_id);
  panel.SetUpdateChannelDirOverride(
      ::yaze::test::UniqueTempPath("yaze_pmp_missing_channel"),
      std::string(64, '0'));

  for (float scale : {0.9f, 1.0f, 1.25f, 1.5f}) {
    for (float width : {320.0f, 440.0f}) {
      SCOPED_TRACE(::testing::Message()
                   << "width=" << width << " scale=" << scale);
      ImGui::GetStyle().FontScaleMain = scale;
      ImGui::GetIO().DisplaySize = ImVec2(1280.0f, 1200.0f);
      gui::WidgetIdRegistry::Instance().Clear();
      ImGui::NewFrame();
      ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f));
      ImGui::SetNextWindowSize(ImVec2(width, 1000.0f));
      ImGui::Begin("NoProjectUpdateHost", nullptr,
                   ImGuiWindowFlags_NoSavedSettings);
      panel.Draw();
      ImGuiWindow* win = ImGui::GetCurrentWindow();
      const ImRect inner = win->InnerRect;
      const float max_x = win->DC.CursorMaxPos.x;
      ImGui::End();
      ImGui::Render();

      EXPECT_LE(max_x, inner.Max.x + 2.0f);
      for (const char* label :
           {"Check Now", "Install & Relaunch", "Rollback to Previous"}) {
        const auto widget = FindWidgetByLabel(label);
        ASSERT_TRUE(widget.has_value()) << label;
        EXPECT_TRUE(widget->visible) << label;
        EXPECT_TRUE(widget->bounds.valid) << label;
        EXPECT_GE(widget->bounds.min_x, inner.Min.x - 1.0f) << label;
        EXPECT_LE(widget->bounds.max_x, inner.Max.x + 1.0f) << label;
      }
    }
  }
}

}  // namespace
}  // namespace yaze::editor
