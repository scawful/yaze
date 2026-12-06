#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "absl/strings/str_format.h"
#include "app/editor/dungeon/dungeon_editor_v2.h"
#include "app/editor/editor_manager.h"
#include "app/editor/menu/menu_builder.h"
#include "app/editor/overworld/overworld_editor.h"
#include "app/editor/palette/palette_group_panel.h"
#include "app/editor/ui/project_management_panel.h"
#include "app/gfx/backend/null_renderer.h"
#include "app/gfx/types/snes_color.h"
#include "app/gfx/types/snes_palette.h"
#include "app/gfx/util/palette_manager.h"
#include "app/startup_flags.h"
#include "core/features.h"
#include "core/rom_settings.h"
#include "editor_test_support.h"
#include "rom/rom_diff.h"
#include "rom/snes.h"
#include "rom/write_fence.h"
#include "test_utils/dungeon_editor_v2_regular_entrance_test_peer.h"
#include "testing.h"
#include "zelda3/dungeon/custom_object.h"
#include "zelda3/dungeon/draw_routines/draw_routine_registry.h"
#include "zelda3/dungeon/dungeon_rom_addresses.h"

#include "imgui/imgui.h"

namespace yaze::editor {

class ProjectUiTestPeer {
 public:
  static void ExpectProjectCommandsEnabled(const MenuBuilder& builder,
                                           bool expected) {
    const auto file =
        std::find_if(builder.menus_.begin(), builder.menus_.end(),
                     [](const auto& menu) { return menu.label == "File"; });
    ASSERT_NE(file, builder.menus_.end());
    for (const auto* label :
         {"Save Project", "Save Project As...", "Project Management..."}) {
      const auto item = std::find_if(
          file->items.begin(), file->items.end(),
          [label](const auto& item) { return item.label == label; });
      ASSERT_NE(item, file->items.end()) << label;
      ASSERT_TRUE(item->enabled) << label;
      EXPECT_EQ(item->enabled(), expected) << label;
    }

    const auto view =
        std::find_if(builder.menus_.begin(), builder.menus_.end(),
                     [](const auto& menu) { return menu.label == "View"; });
    ASSERT_NE(view, builder.menus_.end());
    const auto proposals = std::find_if(
        view->items.begin(), view->items.end(),
        [](const auto& item) { return item.label == "Proposals"; });
    ASSERT_NE(proposals, view->items.end()) << "View -> Proposals";
    ASSERT_TRUE(proposals->enabled) << "View -> Proposals";
    EXPECT_EQ(proposals->enabled(), expected) << "View -> Proposals";
  }

  static const project::YazeProject* PanelProject(
      const ProjectManagementPanel& panel) {
    return panel.project_;
  }
};

namespace {

struct FeatureFlagsGuard {
  core::FeatureFlags::Flags prev = core::FeatureFlags::get();
  ~FeatureFlagsGuard() { core::FeatureFlags::get() = prev; }
};

struct ScopedFileCleanup {
  std::filesystem::path path;
  ~ScopedFileCleanup() {
    std::error_code ec;
    std::filesystem::remove(path, ec);
  }
};

struct ScopedDirectoryCleanup {
  std::filesystem::path path;
  ~ScopedDirectoryCleanup() {
    std::error_code ec;
    std::filesystem::remove_all(path, ec);
  }
};

struct ProjectRuntimeGuard {
  core::RomAddressOverrides address_overrides =
      core::RomSettings::Get().address_overrides();
  zelda3::CustomObjectManager::State custom_objects =
      zelda3::CustomObjectManager::Get().SnapshotState();
  ~ProjectRuntimeGuard() {
    core::RomSettings::Get().SetAddressOverrides(address_overrides);
    zelda3::CustomObjectManager::Get().RestoreState(custom_objects);
  }
};

struct ScopedImGuiContext {
  ImGuiContext* ctx = nullptr;
  ScopedImGuiContext() {
    ctx = ImGui::CreateContext();
    ImGui::SetCurrentContext(ctx);
    ImGuiIO& io = ImGui::GetIO();
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
  }
  ~ScopedImGuiContext() {
    if (ctx) {
      ImGui::DestroyContext(ctx);
      ctx = nullptr;
    }
  }
};

std::filesystem::path MakeTempFilePath(const std::string& basename) {
  const auto nonce = static_cast<uint64_t>(
      std::chrono::high_resolution_clock::now().time_since_epoch().count());
  return std::filesystem::temp_directory_path() /
         (basename + "_" + std::to_string(nonce));
}

std::vector<uint8_t> ReadBytes(const std::filesystem::path& path) {
  std::ifstream in(path, std::ios::binary);
  return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

uint8_t ReadByteAt(const std::filesystem::path& path, std::streamoff offset) {
  std::ifstream file(path, std::ios::binary);
  EXPECT_TRUE(file.is_open());
  file.seekg(offset, std::ios::beg);
  char b = 0;
  file.read(&b, 1);
  EXPECT_TRUE(file.good());
  return static_cast<uint8_t>(b);
}

void DisableRomWritesForTest() {
  auto& flags = core::FeatureFlags::get();
  flags.kSaveDungeonMaps = false;
  flags.kSaveGraphicsSheet = false;
  flags.kSaveMessages = false;

  auto& d = flags.dungeon;
  d.kSaveObjects = false;
  d.kSaveSprites = false;
  d.kSaveRoomHeaders = false;
  d.kSaveTorches = false;
  d.kSavePits = false;
  d.kSaveBlocks = false;
  d.kSaveCollision = false;
  d.kSaveChests = false;
  d.kSavePotItems = false;
  d.kSavePalettes = false;

  auto& o = flags.overworld;
  o.kSaveOverworldMaps = false;
  o.kSaveOverworldEntrances = false;
  o.kSaveOverworldExits = false;
  o.kSaveOverworldItems = false;
  o.kSaveOverworldProperties = false;
  o.kSaveOverworldSprites = false;
}

std::filesystem::path CreateMinimalRomFile(const std::string& basename,
                                           const std::string& title,
                                           size_t rom_size = 512 * 1024) {
  const std::filesystem::path rom_path = MakeTempFilePath(basename);
  std::vector<uint8_t> rom_data(rom_size, 0x00);
  for (size_t i = 0; i < title.size() && (0x7FC0 + i) < rom_data.size(); ++i) {
    rom_data[0x7FC0 + i] = static_cast<uint8_t>(title[i]);
  }

  std::ofstream out(rom_path, std::ios::binary | std::ios::trunc);
  EXPECT_TRUE(out.is_open());
  out.write(reinterpret_cast<const char*>(rom_data.data()),
            static_cast<std::streamsize>(rom_data.size()));
  EXPECT_TRUE(out.good());
  return rom_path;
}

std::filesystem::path CreateProjectFile(
    const std::string& basename, const std::string& name,
    const std::filesystem::path& rom_path,
    const project::WorkspaceSettings& workspace_settings,
    const std::filesystem::path& git_repository) {
  std::filesystem::path project_path = git_repository / (basename + ".yaze");

  project::YazeProject project;
  project.name = name;
  project.filepath = project_path.string();
  project.rom_filename = rom_path.string();
  project.workspace_settings = workspace_settings;
  project.git_repository = git_repository.string();
  EXPECT_OK(project.Save());
  return project_path;
}

void MarkCurrentDungeonRoomPending(EditorManager* manager) {
  auto* editor_set = manager->GetCurrentEditorSet();
  ASSERT_NE(editor_set, nullptr);
  auto* dungeon =
      editor_set->GetEditorAs<DungeonEditorV2>(EditorType::kDungeon);
  ASSERT_NE(dungeon, nullptr);
  dungeon->rooms()[0].SetPalette(0x2A);
  EXPECT_EQ(dungeon->PendingRoomCount(), 1);
}

void MarkCurrentDungeonEntrancePending(EditorManager* manager) {
  auto* editor_set = manager->GetCurrentEditorSet();
  ASSERT_NE(editor_set, nullptr);
  auto* dungeon =
      editor_set->GetEditorAs<DungeonEditorV2>(EditorType::kDungeon);
  ASSERT_NE(dungeon, nullptr);
  auto& entrance =
      DungeonEditorV2RegularEntranceTestPeer::RegularEntrance(*dungeon, 0);
  entrance.MarkDirty();
  EXPECT_EQ(dungeon->PendingRoomCount(), 0);
  EXPECT_TRUE(dungeon->HasPendingDungeonChanges());
}

void SeedCurrentDungeonPalette(EditorManager* manager, uint16_t seed) {
  ASSERT_NE(manager, nullptr);
  auto* game_data = manager->GetCurrentGameData();
  ASSERT_NE(game_data, nullptr);
  auto* group = game_data->palette_groups.get_group("dungeon_main");
  ASSERT_NE(group, nullptr);
  group->clear();
  gfx::SnesPalette palette;
  palette.AddColor(gfx::SnesColor(seed));
  group->AddPalette(palette);
  gfx::PaletteManager::Get().Initialize(game_data);
}

void DrawPalettePanelOnce(DungeonMainPalettePanel* panel) {
  ASSERT_NE(panel, nullptr);
  ImGuiIO& io = ImGui::GetIO();
  io.DisplaySize = ImVec2(1280.0f, 720.0f);
  io.DeltaTime = 1.0f / 60.0f;
  ImGui::NewFrame();
  panel->Draw(nullptr);
  ImGui::EndFrame();
}

void UpdateSessionEditorsFrame(EditorManager* manager) {
  ASSERT_NE(manager, nullptr);
  ASSERT_NE(manager->session_coordinator(), nullptr);
  ImGuiIO& io = ImGui::GetIO();
  io.DisplaySize = ImVec2(1280.0f, 720.0f);
  io.DeltaTime = 1.0f / 60.0f;
  ImGui::NewFrame();
  manager->session_coordinator()->UpdateSessions();
  ImGui::EndFrame();
}

void WriteLongPointer(std::vector<uint8_t>* data, int offset, uint32_t value) {
  ASSERT_NE(data, nullptr);
  ASSERT_GE(offset, 0);
  ASSERT_LT(offset + 2, static_cast<int>(data->size()));
  (*data)[offset] = static_cast<uint8_t>(value & 0xFF);
  (*data)[offset + 1] = static_cast<uint8_t>((value >> 8) & 0xFF);
  (*data)[offset + 2] = static_cast<uint8_t>((value >> 16) & 0xFF);
}

void SetupSharedPotItemTable(std::vector<uint8_t>* data) {
  ASSERT_NE(data, nullptr);
  constexpr int kSharedStreamPc = 0xE000;
  const uint16_t pointer = static_cast<uint16_t>(PcToSnes(kSharedStreamPc));
  for (int room_id = 0; room_id < zelda3::kNumberOfRooms; ++room_id) {
    const int slot = zelda3::kRoomItemsPointers + room_id * 2;
    ASSERT_LT(slot + 1, static_cast<int>(data->size()));
    (*data)[slot] = pointer & 0xFF;
    (*data)[slot + 1] = (pointer >> 8) & 0xFF;
  }
  (*data)[kSharedStreamPc] = 0xFF;
  (*data)[kSharedStreamPc + 1] = 0xFF;
}

TEST(EditorManagerWriteConflictTest,
     LyraInspectionOnlyRefusesSaveAndSaveAsBeforeSerialization) {
  const char* fixture_dir = std::getenv("YAZE_EXPANDED_OVERWORLD_FIXTURE_DIR");
  if (fixture_dir == nullptr || fixture_dir[0] == '\0') {
    fixture_dir = std::getenv("YAZE_LYRA_FIXTURE_DIR");
  }
  if (fixture_dir == nullptr || fixture_dir[0] == '\0')
    GTEST_SKIP() << "Set YAZE_EXPANDED_OVERWORLD_FIXTURE_DIR";
  FeatureFlagsGuard flags_guard;
  ProjectRuntimeGuard runtime_guard;
  ScopedImGuiContext imgui;
  gfx::NullRenderer renderer;
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, &renderer);
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  const auto source = MakeTempFilePath("yaze_lyra_inspection.sfc");
  const auto legacy_source = MakeTempFilePath("yaze_lyra_legacy_session.sfc");
  const auto destination = MakeTempFilePath("yaze_lyra_destination.sfc");
  ScopedFileCleanup source_cleanup{source};
  ScopedFileCleanup legacy_cleanup{legacy_source};
  ScopedFileCleanup destination_cleanup{destination};
  std::filesystem::copy_file(
      std::filesystem::path(fixture_dir) / "OFFLINE_ONLY.bin", source);
  std::filesystem::copy_file(
      std::filesystem::path(fixture_dir) / "legacy_160_input.bin",
      legacy_source);
  const std::vector<uint8_t> destination_bytes(64, 0xA5);
  {
    std::ofstream out(destination, std::ios::binary);
    out.write(reinterpret_cast<const char*>(destination_bytes.data()),
              destination_bytes.size());
  }
  const auto source_bytes = ReadBytes(source);
  ASSERT_OK(manager->OpenRomOrProject(source.string()));
  ASSERT_OK(manager->OpenRomOrProject(legacy_source.string()));
  EXPECT_EQ(manager->GetCurrentRom()->InspectLyraLayout().presence,
            yaze::rom::LyraLayoutPresence::kAbsent);
  EXPECT_TRUE(manager->GetCurrentRom()->CheckLayoutWritable().ok());
  manager->SwitchToSession(0);
  DisableRomWritesForTest();  // In particular, overworld serialization is off.
  ASSERT_NE(manager->GetCurrentProject(), nullptr);
  manager->GetCurrentProject()->rom_metadata.write_policy =
      project::RomWritePolicy::kAllow;  // Project policy cannot authorize Lyra.
  auto* rom = manager->GetCurrentRom();
  ASSERT_NE(rom, nullptr);
  ASSERT_EQ(rom->InspectLyraLayout().presence,
            yaze::rom::LyraLayoutPresence::kValid);
  ASSERT_OK(manager->EnsureEditorAssetsLoaded(EditorType::kDungeon));
  auto* dungeon = manager->GetCurrentEditorSet()->GetEditorAs<DungeonEditorV2>(
      EditorType::kDungeon);
  ASSERT_NE(dungeon, nullptr);
  auto& room = dungeon->rooms()[0];
  room = zelda3::LoadRoomHeaderFromRom(rom, 0);
  room.SetLoaded(true);
  room.SetTileObjects({});
  room.LoadChests();
  room.ClearSaveDirtyState();
  const int new_tag = static_cast<int>(room.tag1()) == 1 ? 2 : 1;
  ASSERT_OK(dungeon->EditRoomMetadata(0, {RoomMetadataField::kTag1, new_tag}));
  ASSERT_TRUE(dungeon->CanUndo());
  rom->set_dirty(true);
  const auto in_memory = rom->vector();
  const auto bound_filename = rom->filename();
  const auto session_index = manager->GetCurrentSessionIndex();
  const std::string undo_before = dungeon->GetUndoDescription();

  const auto save_as = manager->SaveRomAs(destination.string());
  EXPECT_EQ(save_as.code(), absl::StatusCode::kFailedPrecondition) << save_as;
  EXPECT_NE(std::string(save_as.message()).find("inspection-only"),
            std::string::npos);
  const auto save = manager->SaveRom();
  EXPECT_EQ(save.code(), absl::StatusCode::kFailedPrecondition) << save;
  EXPECT_EQ(rom->vector(), in_memory);
  EXPECT_TRUE(rom->dirty());
  EXPECT_EQ(rom->filename(), bound_filename);
  EXPECT_EQ(manager->GetCurrentSessionIndex(), session_index);
  EXPECT_TRUE(dungeon->CanUndo());
  EXPECT_EQ(dungeon->GetUndoDescription(), undo_before);
  EXPECT_EQ(static_cast<int>(room.tag1()), new_tag);
  EXPECT_EQ(ReadBytes(source), source_bytes);
  EXPECT_EQ(ReadBytes(destination), destination_bytes);
}

TEST(EditorManagerWriteConflictTest,
     LyraCanvasReplacementFailureRestoresBoundSession) {
  const char* fixture_dir = std::getenv("YAZE_EXPANDED_OVERWORLD_FIXTURE_DIR");
  if (fixture_dir == nullptr || fixture_dir[0] == '\0') {
    fixture_dir = std::getenv("YAZE_LYRA_FIXTURE_DIR");
  }
  if (fixture_dir == nullptr || fixture_dir[0] == '\0')
    GTEST_SKIP() << "Set YAZE_EXPANDED_OVERWORLD_FIXTURE_DIR";
  FeatureFlagsGuard flags_guard;
  ProjectRuntimeGuard runtime_guard;
  ScopedImGuiContext imgui;
  gfx::NullRenderer renderer;
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, &renderer);
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  const auto source = MakeTempFilePath("yaze_lyra_canvas_replacement.sfc");
  ScopedFileCleanup cleanup{source};
  const auto generic_preview = std::filesystem::path(fixture_dir) /
                               "EXPANDED_OVERWORLD_PREVIEW_A0_A1.bin";
  const auto preview_fixture =
      std::filesystem::exists(generic_preview)
          ? generic_preview
          : std::filesystem::path(fixture_dir) / "LYRA_PREVIEW_A0_A1.bin";
  std::filesystem::copy_file(preview_fixture, source);
  ASSERT_OK(manager->OpenRomOrProject(source.string()));
  ASSERT_OK(manager->EnsureEditorAssetsLoaded(EditorType::kOverworld));
  auto* editor = manager->GetCurrentEditorSet()->GetEditorAs<OverworldEditor>(
      EditorType::kOverworld);
  ASSERT_NE(editor, nullptr);
  ASSERT_TRUE(editor->is_lyra_preview());
  editor->JumpToMap(0xA1);
  ASSERT_EQ(editor->current_map_id(), 0xA1);
  const auto before = manager->GetCurrentRom()->vector();
  const auto session_index = manager->GetCurrentSessionIndex();

  auto changed_disk = ReadBytes(source);
  ASSERT_EQ(changed_disk.size(), before.size());
  changed_disk[0x100] ^= 1;
  {
    std::ofstream out(source, std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char*>(changed_disk.data()),
              static_cast<std::streamsize>(changed_disk.size()));
  }
  const auto refused = manager->RevertRomToSaved();
  EXPECT_EQ(refused.code(), absl::StatusCode::kFailedPrecondition) << refused;
  EXPECT_EQ(manager->GetCurrentSessionIndex(), session_index);
  EXPECT_EQ(manager->GetCurrentRom()->vector(), before);
  EXPECT_EQ(editor->current_map_id(), 0xA1);
  EXPECT_TRUE(editor->is_lyra_preview());
  EXPECT_TRUE(manager->EnsureEditorAssetsLoaded(EditorType::kOverworld).ok());
  EXPECT_FALSE(manager->GetCurrentRom()->CheckLayoutWritable().ok());
}

TEST(EditorManagerWriteConflictTest, SaveRomBlocksAndAllowsBypass) {
  FeatureFlagsGuard guard;

  ScopedImGuiContext imgui;

  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  // Create a minimal ROM file that satisfies RomFileManager's size checks.
  const std::filesystem::path rom_path =
      MakeTempFilePath("yaze_write_conflict_test.sfc");
  ScopedFileCleanup cleanup{rom_path};
  std::vector<uint8_t> rom_data(512 * 1024, 0x00);
  const std::string title = "YAZE TEST ROM";
  for (size_t i = 0; i < title.size() && (0x7FC0 + i) < rom_data.size(); ++i) {
    rom_data[0x7FC0 + i] = static_cast<uint8_t>(title[i]);
  }
  {
    std::ofstream out(rom_path, std::ios::binary | std::ios::trunc);
    ASSERT_TRUE(out.is_open());
    out.write(reinterpret_cast<const char*>(rom_data.data()),
              static_cast<std::streamsize>(rom_data.size()));
    ASSERT_TRUE(out.good());
  }

  ASSERT_OK(manager->OpenRomOrProject(rom_path.string()));

  // OpenRomOrProject resets global flags from the project defaults. Override to
  // keep SaveRom() deterministic and to avoid unrelated save-time prompts.
  DisableRomWritesForTest();

  // Mark a project as opened so EditorManager's save-time write conflict
  // protection is active.
  auto* project = manager->GetCurrentProject();
  ASSERT_NE(project, nullptr);
  project->name = "WriteConflictTest";
  project->filepath = (rom_path.parent_path() / "project.yaze").string();
  project->workspace_settings.backup_on_save = false;
  project->rom_metadata.expected_hash.clear();  // Avoid hash-mismatch prompts.
  EXPECT_TRUE(project->project_opened());

  // Reserve a protected region that includes our modified PC address.
  constexpr uint32_t kPcOffset = 0x1234;
  const uint32_t snes_addr = PcToSnes(kPcOffset);
  const std::string manifest_json =
      absl::StrFormat(R"json(
{
  "manifest_version": 1,
  "hack_name": "unit_test",
  "protected_regions": {
    "total_hooks": 1,
    "regions": [
      { "start": "0x%06X", "end": "0x%06X", "hook_count": 1, "module": "unit_test" }
    ]
  }
}
)json",
                      snes_addr - 0x10, snes_addr + 0x10);
  ASSERT_OK(project->hack_manifest.LoadFromString(manifest_json));
  ASSERT_TRUE(project->hack_manifest.loaded());

  Rom* rom = manager->GetCurrentRom();
  ASSERT_NE(rom, nullptr);
  ASSERT_TRUE(rom->is_loaded());

  const uint8_t original = rom_data[kPcOffset];
  const uint8_t mutated = static_cast<uint8_t>(original ^ 0xFF);
  ASSERT_OK(rom->WriteByte(static_cast<int>(kPcOffset), mutated));

  // Sanity checks: the diff and the manifest analysis should both detect the
  // mutation at this PC offset.
  const auto diff = yaze::rom::ComputeDiffRanges(rom_data, rom->vector());
  ASSERT_FALSE(diff.ranges.empty());
  EXPECT_EQ(diff.ranges[0].first, kPcOffset);
  EXPECT_EQ(diff.ranges[0].second, kPcOffset + 1);

  const auto direct_conflicts =
      project->hack_manifest.AnalyzePcWriteRanges({{kPcOffset, kPcOffset + 1}});
  ASSERT_FALSE(direct_conflicts.empty());
  EXPECT_EQ(direct_conflicts[0].address, snes_addr);

  // Mirror EditorManager's preferred disk-vs-memory diff path. Close the read
  // handle before manager->SaveRom() below: on Windows an open handle without
  // FILE_SHARE_DELETE blocks the atomic move of the saved ROM into place.
  std::vector<uint8_t> disk_data;
  {
    std::ifstream disk_file(rom->filename(), std::ios::binary);
    ASSERT_TRUE(disk_file.is_open());
    disk_file.seekg(0, std::ios::end);
    const std::streampos disk_end = disk_file.tellg();
    ASSERT_GE(disk_end, 0);
    disk_data.resize(static_cast<size_t>(disk_end));
    disk_file.seekg(0, std::ios::beg);
    disk_file.read(reinterpret_cast<char*>(disk_data.data()),
                   static_cast<std::streamsize>(disk_data.size()));
    ASSERT_TRUE(disk_file.good());
  }

  // Sanity check: on-disk byte is still the original value before SaveRom().
  EXPECT_EQ(disk_data[kPcOffset], original);

  const auto disk_diff = yaze::rom::ComputeDiffRanges(disk_data, rom->vector());
  ASSERT_FALSE(disk_diff.ranges.empty());
  EXPECT_EQ(disk_diff.ranges[0].first, kPcOffset);
  EXPECT_EQ(disk_diff.ranges[0].second, kPcOffset + 1);

  const auto disk_conflicts =
      project->hack_manifest.AnalyzePcWriteRanges(disk_diff.ranges);
  ASSERT_FALSE(disk_conflicts.empty());
  EXPECT_EQ(disk_conflicts[0].address, snes_addr);

  // First save attempt should be blocked by write conflict protection.
  auto status = manager->SaveRom();
  EXPECT_EQ(status.code(), absl::StatusCode::kCancelled) << status;
  ASSERT_FALSE(manager->pending_write_conflicts().empty());
  EXPECT_EQ(manager->pending_write_conflicts()[0].address, snes_addr);

  // Ensure no on-disk write occurred.
  EXPECT_EQ(ReadByteAt(rom_path, static_cast<std::streamoff>(kPcOffset)),
            original);

  // Bypass once and retry: should save successfully.
  manager->BypassWriteConflictOnce();
  auto status2 = manager->SaveRom();
  EXPECT_TRUE(status2.ok()) << status2.message();
  EXPECT_TRUE(manager->pending_write_conflicts().empty());
  EXPECT_EQ(ReadByteAt(rom_path, static_cast<std::streamoff>(kPcOffset)),
            mutated);
}

TEST(EditorManagerWriteConflictTest,
     LateConflictRollsBackSerializedRomAndDungeonDirtyState) {
  FeatureFlagsGuard guard;
  ScopedImGuiContext imgui;

  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  constexpr int kHeaderTablePc = 0x10000;
  constexpr int kHeaderPc = 0x12000;
  constexpr uint32_t kProtectedPc = 0x1234;
  const std::filesystem::path rom_path =
      MakeTempFilePath("yaze_transaction_rollback_test.sfc");
  ScopedFileCleanup cleanup{rom_path};
  std::vector<uint8_t> rom_data(512 * 1024, 0x00);
  WriteLongPointer(&rom_data, zelda3::kRoomHeaderPointer,
                   PcToSnes(kHeaderTablePc));
  const uint32_t header_snes = PcToSnes(kHeaderPc);
  rom_data[zelda3::kRoomHeaderPointerBank] =
      static_cast<uint8_t>((header_snes >> 16) & 0xFF);
  rom_data[kHeaderTablePc] = static_cast<uint8_t>(header_snes & 0xFF);
  rom_data[kHeaderTablePc + 1] =
      static_cast<uint8_t>((header_snes >> 8) & 0xFF);
  {
    std::ofstream out(rom_path, std::ios::binary | std::ios::trunc);
    ASSERT_TRUE(out.is_open());
    out.write(reinterpret_cast<const char*>(rom_data.data()),
              static_cast<std::streamsize>(rom_data.size()));
    ASSERT_TRUE(out.good());
  }

  ASSERT_OK(manager->OpenRomOrProject(rom_path.string()));
  DisableRomWritesForTest();
  core::FeatureFlags::get().dungeon.kSaveRoomHeaders = true;

  auto* project = manager->GetCurrentProject();
  ASSERT_NE(project, nullptr);
  project->name = "TransactionRollbackTest";
  project->filepath = (rom_path.parent_path() / "project.yaze").string();
  project->workspace_settings.backup_on_save = false;
  project->rom_metadata.expected_hash.clear();
  const uint32_t protected_snes = PcToSnes(kProtectedPc);
  ASSERT_OK(project->hack_manifest.LoadFromString(absl::StrFormat(
      R"json({
        "manifest_version": 1,
        "hack_name": "transaction_test",
        "protected_regions": {
          "regions": [
            {"start": "0x%06X", "end": "0x%06X", "module": "test"}
          ]
        }
      })json",
      protected_snes, protected_snes + 1)));

  auto* editor_set = manager->GetCurrentEditorSet();
  ASSERT_NE(editor_set, nullptr);
  auto* dungeon =
      editor_set->GetEditorAs<DungeonEditorV2>(EditorType::kDungeon);
  ASSERT_NE(dungeon, nullptr);
  auto& room = dungeon->rooms()[0];
  room.SetLoaded(true);
  room.SetPalette(0x2A);
  ASSERT_TRUE(room.header_dirty());

  Rom* rom = manager->GetCurrentRom();
  ASSERT_NE(rom, nullptr);
  ASSERT_OK(rom->WriteByte(kProtectedPc, 0xA5));
  const auto before_save = rom->vector();

  const auto blocked = manager->SaveRom();
  EXPECT_EQ(blocked.code(), absl::StatusCode::kCancelled) << blocked;
  EXPECT_EQ(rom->vector(), before_save);
  EXPECT_TRUE(room.header_dirty());
  EXPECT_EQ(rom->data()[kHeaderPc + 1], 0x00);
  EXPECT_EQ(ReadByteAt(rom_path, kProtectedPc), 0x00);
  EXPECT_EQ(ReadByteAt(rom_path, kHeaderPc + 1), 0x00);

  manager->BypassWriteConflictOnce();
  ASSERT_OK(manager->SaveRom());
  EXPECT_FALSE(room.header_dirty());
  EXPECT_EQ(ReadByteAt(rom_path, kProtectedPc), 0xA5);
  EXPECT_EQ(ReadByteAt(rom_path, kHeaderPc + 1), 0x2A);
}

TEST(EditorManagerWriteConflictTest,
     DiskReplacementFailurePreservesDungeonRetryAndSaveAsSource) {
  FeatureFlagsGuard guard;
  ScopedImGuiContext imgui;
  ScopedDirectoryCleanup cleanup{MakeTempFilePath("yaze_staging_rollback")};
  ASSERT_TRUE(std::filesystem::create_directory(cleanup.path));
  const auto source = cleanup.path / "source.sfc";
  const auto blocked_target = cleanup.path / "blocked.sfc";
  const auto legacy_temp = cleanup.path / "blocked.sfc.tmp";
  ASSERT_TRUE(std::filesystem::create_directory(blocked_target));

  constexpr int kHeaderTablePc = 0x10000;
  constexpr int kHeaderPc = 0x12000;
  std::vector<uint8_t> source_bytes(512 * 1024, 0x00);
  WriteLongPointer(&source_bytes, zelda3::kRoomHeaderPointer,
                   PcToSnes(kHeaderTablePc));
  const auto header_snes = PcToSnes(kHeaderPc);
  source_bytes[zelda3::kRoomHeaderPointerBank] = (header_snes >> 16) & 0xFF;
  source_bytes[kHeaderTablePc] = header_snes & 0xFF;
  source_bytes[kHeaderTablePc + 1] = (header_snes >> 8) & 0xFF;
  {
    std::ofstream out(source, std::ios::binary);
    out.write(reinterpret_cast<const char*>(source_bytes.data()),
              source_bytes.size());
    ASSERT_TRUE(out.good());
  }
  // The former predictable staging path aliases the source ROM. A failed
  // Save As must not write the serialized header through this link.
  std::filesystem::create_hard_link(source, legacy_temp);
  const auto read_bytes = [](const std::filesystem::path& path) {
    std::ifstream input(path, std::ios::binary);
    return std::vector<uint8_t>(std::istreambuf_iterator<char>(input),
                                std::istreambuf_iterator<char>());
  };

  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);
  ASSERT_OK(manager->OpenRomOrProject(source.string()));
  // This raw-ROM session uses user backup preferences. Reach disk replacement
  // rather than rejecting the directory while trying to back it up.
  manager->user_settings().prefs().backup_before_save = false;
  DisableRomWritesForTest();
  core::FeatureFlags::get().dungeon.kSaveRoomHeaders = true;
  auto* project = manager->GetCurrentProject();
  ASSERT_NE(project, nullptr);
  project->name = "StagingRollbackTest";
  project->filepath = (cleanup.path / "project.yaze").string();
  project->workspace_settings.backup_on_save = false;
  project->rom_metadata.expected_hash.clear();
  auto* dungeon = manager->GetCurrentEditorSet()->GetEditorAs<DungeonEditorV2>(
      EditorType::kDungeon);
  ASSERT_NE(dungeon, nullptr);
  auto& room = dungeon->rooms()[0];
  room.SetLoaded(true);
  room.SetPalette(0x2A);
  auto* rom = manager->GetCurrentRom();
  ASSERT_NE(rom, nullptr);
  const auto before_save = rom->vector();
  const auto before_filename = rom->filename();
  const bool before_dirty = rom->dirty();
  rom::WriteFence observed;
  ASSERT_OK(observed.Allow(0, rom->size(), "Observe save serialization"));
  rom::ScopedWriteFence observe(rom, &observed);

  const auto blocked = manager->SaveRomAs(blocked_target.string());

  EXPECT_FALSE(blocked.ok());
  EXPECT_NE(blocked.message().find("Failed to move temp ROM into place"),
            absl::string_view::npos)
      << blocked;
  EXPECT_TRUE(std::any_of(observed.written_ranges().begin(),
                          observed.written_ranges().end(), [](const auto& r) {
                            return r.first <= kHeaderPc + 1 &&
                                   r.second > kHeaderPc + 1;
                          }));
  EXPECT_EQ(rom->vector(), before_save);
  EXPECT_EQ(rom->filename(), before_filename);
  EXPECT_EQ(rom->dirty(), before_dirty);
  EXPECT_TRUE(room.header_dirty());
  EXPECT_EQ(read_bytes(source), source_bytes);
  EXPECT_EQ(read_bytes(legacy_temp), source_bytes);
  EXPECT_TRUE(std::filesystem::is_directory(blocked_target));
  EXPECT_EQ(std::distance(std::filesystem::directory_iterator(cleanup.path),
                          std::filesystem::directory_iterator()),
            3);

  const auto retry_target = cleanup.path / "retry.sfc";
  ASSERT_OK(manager->SaveRomAs(retry_target.string()));
  EXPECT_FALSE(room.header_dirty());
  auto expected = source_bytes;
  expected[kHeaderPc + 1] = 0x2A;
  EXPECT_EQ(read_bytes(retry_target), expected);
  EXPECT_EQ(read_bytes(source), source_bytes);
  EXPECT_EQ(read_bytes(legacy_temp), source_bytes);
  EXPECT_EQ(rom->filename(), retry_target.string());
}

TEST(EditorManagerWriteConflictTest,
     UnreadableDiskUsesPreSerializationDungeonWriteRangeSnapshot) {
  FeatureFlagsGuard guard;
  ScopedImGuiContext imgui;

  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  constexpr int kHeaderTablePc = 0x10000;
  constexpr int kHeaderPc = 0x12000;
  const std::filesystem::path rom_path =
      MakeTempFilePath("yaze_unreadable_disk_conflict_test.sfc");
  ScopedFileCleanup cleanup{rom_path};
  std::vector<uint8_t> rom_data(512 * 1024, 0x00);
  WriteLongPointer(&rom_data, zelda3::kRoomHeaderPointer,
                   PcToSnes(kHeaderTablePc));
  const uint32_t header_snes = PcToSnes(kHeaderPc);
  rom_data[zelda3::kRoomHeaderPointerBank] =
      static_cast<uint8_t>((header_snes >> 16) & 0xFF);
  rom_data[kHeaderTablePc] = static_cast<uint8_t>(header_snes & 0xFF);
  rom_data[kHeaderTablePc + 1] =
      static_cast<uint8_t>((header_snes >> 8) & 0xFF);
  {
    std::ofstream out(rom_path, std::ios::binary | std::ios::trunc);
    ASSERT_TRUE(out.is_open());
    out.write(reinterpret_cast<const char*>(rom_data.data()),
              static_cast<std::streamsize>(rom_data.size()));
    ASSERT_TRUE(out.good());
  }

  ASSERT_OK(manager->OpenRomOrProject(rom_path.string()));
  DisableRomWritesForTest();
  core::FeatureFlags::get().dungeon.kSaveRoomHeaders = true;

  auto* project = manager->GetCurrentProject();
  ASSERT_NE(project, nullptr);
  project->name = "UnreadableDiskConflictTest";
  project->filepath = (rom_path.parent_path() / "project.yaze").string();
  project->workspace_settings.backup_on_save = false;
  project->rom_metadata.expected_hash.clear();
  ASSERT_OK(project->hack_manifest.LoadFromString(absl::StrFormat(
      R"json({
        "manifest_version": 1,
        "hack_name": "unreadable_disk_test",
        "protected_regions": {
          "regions": [
            {"start": "0x%06X", "end": "0x%06X", "module": "test"}
          ]
        }
      })json",
      header_snes, header_snes + 14)));

  auto* editor_set = manager->GetCurrentEditorSet();
  ASSERT_NE(editor_set, nullptr);
  auto* dungeon =
      editor_set->GetEditorAs<DungeonEditorV2>(EditorType::kDungeon);
  ASSERT_NE(dungeon, nullptr);
  auto& room = dungeon->rooms()[0];
  room.SetLoaded(true);
  room.SetPalette(0x2A);
  ASSERT_TRUE(room.header_dirty());
  ASSERT_FALSE(dungeon->CollectWriteRanges().empty());
  const auto before_save = manager->GetCurrentRom()->vector();

  std::error_code remove_error;
  ASSERT_TRUE(std::filesystem::remove(rom_path, remove_error));
  ASSERT_FALSE(remove_error) << remove_error.message();
  ASSERT_FALSE(std::filesystem::exists(rom_path));

  const auto blocked = manager->SaveRom();

  EXPECT_EQ(blocked.code(), absl::StatusCode::kCancelled) << blocked;
  ASSERT_FALSE(manager->pending_write_conflicts().empty());
  EXPECT_EQ(manager->pending_write_conflicts()[0].address, header_snes);
  EXPECT_EQ(manager->GetCurrentRom()->vector(), before_save);
  EXPECT_TRUE(room.header_dirty());
  EXPECT_FALSE(std::filesystem::exists(rom_path));
}

TEST(EditorManagerWriteConflictTest,
     PotRepackLateConflictRestoresRomAndDirtyState) {
  FeatureFlagsGuard guard;
  ScopedImGuiContext imgui;

  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  const std::filesystem::path rom_path =
      MakeTempFilePath("yaze_pot_repack_rollback_test.sfc");
  ScopedFileCleanup cleanup{rom_path};
  std::vector<uint8_t> rom_data(512 * 1024, 0x00);
  SetupSharedPotItemTable(&rom_data);
  {
    std::ofstream out(rom_path, std::ios::binary | std::ios::trunc);
    ASSERT_TRUE(out.is_open());
    out.write(reinterpret_cast<const char*>(rom_data.data()),
              static_cast<std::streamsize>(rom_data.size()));
    ASSERT_TRUE(out.good());
  }

  ASSERT_OK(manager->OpenRomOrProject(rom_path.string()));
  DisableRomWritesForTest();
  core::FeatureFlags::get().dungeon.kSavePotItems = true;

  auto* project = manager->GetCurrentProject();
  ASSERT_NE(project, nullptr);
  project->name = "PotRepackRollbackTest";
  project->filepath = (rom_path.parent_path() / "project.yaze").string();
  project->workspace_settings.backup_on_save = false;
  project->rom_metadata.expected_hash.clear();
  project->rom_metadata.write_policy = project::RomWritePolicy::kAllow;
  ASSERT_OK(project->hack_manifest.LoadFromString(R"json(
{
  "manifest_version": 3,
  "hack_name": "pot_repack_rollback_test",
  "protected_regions": {
    "regions": [
      {"start": "0x01E100", "end": "0x01E140", "module": "test"}
    ]
  },
  "dungeon_stream_regions": {
    "pot_items": {
      "pointer_table": "0x01DB69",
      "pointer_count": 296,
      "pointer_encoding": "bank16",
      "pointer_bank": "0x01",
      "strategy": "repack_all",
      "data_regions": [
        {"start": "0x01E000", "end": "0x01E140"}
      ],
      "allocation_regions": [
        {"start": "0x01E100", "end": "0x01E140"}
      ]
    }
  }
}
)json"));

  auto* editor_set = manager->GetCurrentEditorSet();
  ASSERT_NE(editor_set, nullptr);
  auto* dungeon =
      editor_set->GetEditorAs<DungeonEditorV2>(EditorType::kDungeon);
  ASSERT_NE(dungeon, nullptr);
  auto& room = dungeon->rooms()[0];
  room.GetPotItems().push_back(zelda3::PotItem{0x1234, 0x56});
  room.MarkPotItemsDirty();
  ASSERT_TRUE(room.pot_items_dirty());

  Rom* rom = manager->GetCurrentRom();
  ASSERT_NE(rom, nullptr);
  const auto before_save = rom->vector();

  // Sparse pot saves need no load-all prompt. Missing disk evidence must still
  // use the declared repack range and reject its protected allocation.
  std::error_code remove_error;
  ASSERT_TRUE(std::filesystem::remove(rom_path, remove_error));
  ASSERT_FALSE(remove_error) << remove_error.message();
  const auto blocked = manager->SaveRom();
  EXPECT_FALSE(blocked.ok());
  EXPECT_FALSE(manager->HasPendingPotItemSaveConfirmation());
  const auto predicted_ranges = dungeon->CollectWriteRanges();
  EXPECT_NE(std::find(predicted_ranges.begin(), predicted_ranges.end(),
                      std::pair<uint32_t, uint32_t>{0x00E100, 0x00E140}),
            predicted_ranges.end());
  ASSERT_FALSE(manager->pending_write_conflicts().empty());
  EXPECT_EQ(manager->pending_write_conflicts()[0].address, 0x01E100u);
  EXPECT_EQ(rom->vector(), before_save);
  EXPECT_TRUE(room.pot_items_dirty());
  EXPECT_FALSE(std::filesystem::exists(rom_path));
}

TEST(EditorManagerWriteConflictTest,
     FrameSessionIterationPreservesSaveConfirmationAndActiveEditor) {
  FeatureFlagsGuard guard;
  ScopedImGuiContext imgui;

  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  const auto rom_a =
      CreateMinimalRomFile("yaze_frame_context_a.sfc", "FRAME CONTEXT A");
  const auto rom_b =
      CreateMinimalRomFile("yaze_frame_context_b.sfc", "FRAME CONTEXT B");
  ScopedFileCleanup cleanup_a{rom_a};
  ScopedFileCleanup cleanup_b{rom_b};

  ASSERT_OK(manager->OpenRomOrProject(rom_a.string()));
  ASSERT_OK(manager->OpenRomOrProject(rom_b.string()));

  auto* inactive_dungeon =
      manager->GetCurrentEditorSet()->GetEditorAs<DungeonEditorV2>(
          EditorType::kDungeon);
  ASSERT_NE(inactive_dungeon, nullptr);
  *inactive_dungeon->active() = true;

  manager->SwitchToSession(0);
  ASSERT_EQ(manager->GetCurrentSessionIndex(), 0u);
  auto* active_rom = manager->GetCurrentRom();
  auto* active_dungeon =
      manager->GetCurrentEditorSet()->GetEditorAs<DungeonEditorV2>(
          EditorType::kDungeon);
  ASSERT_NE(active_rom, nullptr);
  ASSERT_NE(active_dungeon, nullptr);
  manager->SetCurrentEditor(active_dungeon);

  DisableRomWritesForTest();
  auto* project = manager->GetCurrentProject();
  ASSERT_NE(project, nullptr);
  project->name = "FrameContextTest";
  project->filepath =
      (rom_a.parent_path() / "frame_context_project.yaze").string();
  project->workspace_settings.backup_on_save = false;
  project->rom_metadata.write_policy = project::RomWritePolicy::kWarn;
  project->rom_metadata.expected_hash = "deadbeef";
  ASSERT_TRUE(manager->IsRomHashMismatch());
  ASSERT_OK(active_rom->WriteByte(0x1234, 0x7F));

  const auto paused = manager->SaveRom();
  ASSERT_EQ(paused.code(), absl::StatusCode::kCancelled) << paused;
  ASSERT_TRUE(manager->IsRomWriteConfirmPending());

  UpdateSessionEditorsFrame(manager.get());

  EXPECT_EQ(manager->GetCurrentSessionIndex(), 0u);
  EXPECT_EQ(manager->GetCurrentRom(), active_rom);
  EXPECT_TRUE(manager->IsRomWriteConfirmPending());
  EXPECT_EQ(manager->GetCurrentEditor(), active_dungeon);
  EXPECT_EQ(ContentRegistry::Context::current_editor(), active_dungeon);
}

TEST(EditorManagerWriteConflictTest,
     SessionSwitchRestoresExactProjectPolicyFlagsAndRuntime) {
  FeatureFlagsGuard flags_guard;
  ProjectRuntimeGuard runtime_guard;
  ScopedImGuiContext imgui;

  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);
  manager->user_settings().prefs().backup_before_save = false;

  const auto rom_a =
      CreateMinimalRomFile("yaze_project_context_a.sfc", "PROJECT CONTEXT A");
  const auto rom_b =
      CreateMinimalRomFile("yaze_project_context_b.sfc", "PROJECT CONTEXT B");
  ScopedFileCleanup cleanup_a{rom_a};
  ScopedFileCleanup cleanup_b{rom_b};

  ASSERT_OK(manager->OpenRomOrProject(rom_a.string()));
  DisableRomWritesForTest();
  auto* project_a = manager->GetCurrentProject();
  ASSERT_NE(project_a, nullptr);
  project_a->name = "Session Context A";
  project_a->filepath =
      (rom_a.parent_path() / "session_context_a.yaze").string();
  project_a->rom_filename = "different-a.sfc";
  project_a->workspace_settings.backup_on_save = false;
  project_a->rom_metadata.write_policy = project::RomWritePolicy::kAllow;
  project_a->rom_metadata.expected_hash = "deadbeef";
  project_a->rom_address_overrides.addresses["session_probe"] = 0x111111;
  project_a->custom_objects_folder = "objects-a";
  core::FeatureFlags::get().kEnableCustomObjects = false;

  ASSERT_OK(manager->OpenRomOrProject(rom_b.string()));
  DisableRomWritesForTest();
  auto* project_b = manager->GetCurrentProject();
  ASSERT_NE(project_b, nullptr);
  project_b->name = "Session Context B";
  project_b->filepath =
      (rom_b.parent_path() / "session_context_b.yaze").string();
  project_b->rom_filename = "different-b.sfc";
  project_b->workspace_settings.backup_on_save = false;
  project_b->rom_metadata.write_policy = project::RomWritePolicy::kBlock;
  project_b->rom_metadata.expected_hash = "deadbeef";
  project_b->rom_address_overrides.addresses["session_probe"] = 0x222222;
  project_b->custom_objects_folder = "objects-b";
  core::FeatureFlags::get().kEnableCustomObjects = true;

  manager->SwitchToSession(0);
  ASSERT_EQ(manager->GetCurrentSessionId(), 0u);
  EXPECT_EQ(manager->GetCurrentProject()->name, "Session Context A");
  EXPECT_EQ(manager->GetProjectRomWritePolicy(),
            project::RomWritePolicy::kAllow);
  EXPECT_FALSE(core::FeatureFlags::get().kEnableCustomObjects);
  EXPECT_EQ(
      core::RomSettings::Get().address_overrides().GetAddress("session_probe"),
      0x111111u);
  EXPECT_EQ(zelda3::CustomObjectManager::Get().GetBasePath(),
            (rom_a.parent_path() / "objects-a").string());
  ASSERT_EQ(zelda3::CustomObjectManager::Get().active_runtime_context_id(), 0u);

  ASSERT_OK(manager->GetCurrentRom()->WriteByte(0x2345, 0x6A));
  ASSERT_OK(manager->SaveRom());
  EXPECT_EQ(ReadByteAt(rom_a, 0x2345), 0x6A);

  manager->SwitchToSession(1);
  ASSERT_EQ(manager->GetCurrentSessionId(), 1u);
  EXPECT_EQ(manager->GetCurrentProject()->name, "Session Context B");
  EXPECT_EQ(manager->GetProjectRomWritePolicy(),
            project::RomWritePolicy::kBlock);
  EXPECT_TRUE(core::FeatureFlags::get().kEnableCustomObjects);
  EXPECT_EQ(
      core::RomSettings::Get().address_overrides().GetAddress("session_probe"),
      0x222222u);
  EXPECT_EQ(zelda3::CustomObjectManager::Get().GetBasePath(),
            (rom_b.parent_path() / "objects-b").string());
  ASSERT_EQ(zelda3::CustomObjectManager::Get().active_runtime_context_id(), 1u);

  const uint64_t session_b_generation =
      zelda3::CustomObjectManager::Get().asset_generation();
  UpdateSessionEditorsFrame(manager.get());
  EXPECT_EQ(manager->GetCurrentSessionId(), 1u);
  EXPECT_EQ(zelda3::CustomObjectManager::Get().active_runtime_context_id(), 1u);
  EXPECT_EQ(zelda3::CustomObjectManager::Get().asset_generation(),
            session_b_generation);
  EXPECT_EQ(zelda3::CustomObjectManager::Get().GetBasePath(),
            (rom_b.parent_path() / "objects-b").string());
  EXPECT_TRUE(core::FeatureFlags::get().kEnableCustomObjects);
  EXPECT_EQ(zelda3::DrawRoutineRegistry::Get().GetRoutineIdForObject(0x31),
            zelda3::DrawRoutineIds::kCustomObject);

  ASSERT_OK(manager->GetCurrentRom()->WriteByte(0x2345, 0x7B));
  const auto blocked = manager->SaveRom();
  EXPECT_EQ(blocked.code(), absl::StatusCode::kPermissionDenied) << blocked;
  EXPECT_EQ(ReadByteAt(rom_b, 0x2345), 0x00);
}

TEST(EditorManagerWriteConflictTest,
     ProjectDependenciesAndVersionManagersRemainSessionOwned) {
  ScopedImGuiContext imgui;

  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  const auto rom_a =
      CreateMinimalRomFile("yaze_owned_context_a.sfc", "OWNED CONTEXT A");
  const auto rom_b =
      CreateMinimalRomFile("yaze_owned_context_b.sfc", "OWNED CONTEXT B");
  const auto git_a = MakeTempFilePath("yaze_owned_context_git_a");
  const auto git_b = MakeTempFilePath("yaze_owned_context_git_b");
  ASSERT_TRUE(std::filesystem::create_directories(git_a));
  ASSERT_TRUE(std::filesystem::create_directories(git_b));
  // Opening a project does not run `git init`. Mark both folders as existing
  // repositories so IsGitInitialized() below has a .git entry to find.
  ASSERT_TRUE(std::filesystem::create_directories(git_a / ".git"));
  ASSERT_TRUE(std::filesystem::create_directories(git_b / ".git"));
  const auto project_a =
      CreateProjectFile("yaze_owned_context_a", "Owned Project A", rom_a,
                        project::WorkspaceSettings{}, git_a);
  const auto project_b =
      CreateProjectFile("yaze_owned_context_b", "Owned Project B", rom_b,
                        project::WorkspaceSettings{}, git_b);
  ScopedFileCleanup cleanup_rom_a{rom_a};
  ScopedFileCleanup cleanup_rom_b{rom_b};
  ScopedFileCleanup cleanup_project_a{project_a};
  ScopedFileCleanup cleanup_project_b{project_b};
  ScopedDirectoryCleanup cleanup_git_a{git_a};
  ScopedDirectoryCleanup cleanup_git_b{git_b};

  ASSERT_OK(manager->OpenRomOrProject(project_a.string()));
  auto* session_a =
      static_cast<RomSession*>(manager->session_coordinator()->GetSession(0));
  ASSERT_NE(session_a, nullptr);
  ASSERT_TRUE(session_a->project_context.has_value());
  ASSERT_NE(session_a->version_manager, nullptr);
  auto* dungeon_a =
      session_a->editors.GetEditorAs<DungeonEditorV2>(EditorType::kDungeon);
  ASSERT_NE(dungeon_a, nullptr);
  auto* project_ptr_a = &*session_a->project_context;
  auto* version_ptr_a = session_a->version_manager.get();
  EXPECT_EQ(dungeon_a->project(), project_ptr_a);
  EXPECT_EQ(dungeon_a->version_manager(), version_ptr_a);

  ASSERT_OK(manager->OpenRomOrProject(project_b.string()));
  auto* session_b =
      static_cast<RomSession*>(manager->session_coordinator()->GetSession(1));
  ASSERT_NE(session_b, nullptr);
  ASSERT_TRUE(session_b->project_context.has_value());
  ASSERT_NE(session_b->version_manager, nullptr);
  auto* dungeon_b =
      session_b->editors.GetEditorAs<DungeonEditorV2>(EditorType::kDungeon);
  ASSERT_NE(dungeon_b, nullptr);

  EXPECT_EQ(&*session_a->project_context, project_ptr_a);
  EXPECT_EQ(session_a->version_manager.get(), version_ptr_a);
  EXPECT_EQ(dungeon_a->project(), project_ptr_a);
  EXPECT_EQ(dungeon_a->version_manager(), version_ptr_a);
  EXPECT_EQ(dungeon_b->project(), &*session_b->project_context);
  EXPECT_EQ(dungeon_b->version_manager(), session_b->version_manager.get());
  EXPECT_NE(dungeon_a->project(), dungeon_b->project());
  EXPECT_NE(dungeon_a->version_manager(), dungeon_b->version_manager());
  EXPECT_EQ(manager->GetVersionManager(), session_b->version_manager.get());

  manager->SwitchToSession(0);
  EXPECT_EQ(manager->GetVersionManager(), version_ptr_a);
  EXPECT_EQ(manager->GetCurrentProject()->name, "Owned Project A");
  // This call dereferences VersionManager's cached project pointer and would
  // be a use-after-free when opening Project B replaced global ownership.
  EXPECT_TRUE(version_ptr_a->IsGitInitialized());
}

TEST(EditorManagerWriteConflictTest,
     RawRomOpenedFromProjectGetsNeutralSessionContext) {
  ScopedImGuiContext imgui;

  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  const auto project_rom =
      CreateMinimalRomFile("yaze_project_then_raw_a.sfc", "PROJECT THEN RAW A");
  const auto raw_rom =
      CreateMinimalRomFile("yaze_project_then_raw_b.sfc", "PROJECT THEN RAW B");
  const auto git_root = MakeTempFilePath("yaze_project_then_raw_git");
  ASSERT_TRUE(std::filesystem::create_directories(git_root));
  project::WorkspaceSettings project_workspace;
  project_workspace.font_global_scale = 1.75f;
  const auto project_path = CreateProjectFile(
      "yaze_project_then_raw", "Project Context Must Not Leak", project_rom,
      project_workspace, git_root);
  ScopedFileCleanup cleanup_project_rom{project_rom};
  ScopedFileCleanup cleanup_raw_rom{raw_rom};
  ScopedFileCleanup cleanup_project{project_path};
  ScopedDirectoryCleanup cleanup_git{git_root};

  ASSERT_OK(manager->OpenRomOrProject(project_path.string()));
  auto* project_session =
      static_cast<RomSession*>(manager->session_coordinator()->GetSession(0));
  ASSERT_NE(project_session, nullptr);
  ASSERT_TRUE(project_session->project_context.has_value());
  project_session->project_context->custom_objects_folder = "project-objects";
  project_session->project_context->rom_address_overrides.addresses["probe"] =
      0x123456;

  ASSERT_OK(manager->OpenRomOrProject(raw_rom.string()));
  auto* raw_session =
      static_cast<RomSession*>(manager->session_coordinator()->GetSession(1));
  ASSERT_NE(raw_session, nullptr);
  ASSERT_TRUE(raw_session->project_context.has_value());
  EXPECT_FALSE(raw_session->project_context->project_opened());
  EXPECT_TRUE(raw_session->project_context->name.empty());
  EXPECT_TRUE(raw_session->project_context->filepath.empty());
  EXPECT_TRUE(raw_session->project_context->rom_filename.empty());
  EXPECT_TRUE(raw_session->project_context->custom_objects_folder.empty());
  EXPECT_TRUE(
      raw_session->project_context->rom_address_overrides.addresses.empty());

  auto* raw_dungeon =
      raw_session->editors.GetEditorAs<DungeonEditorV2>(EditorType::kDungeon);
  ASSERT_NE(raw_dungeon, nullptr);
  EXPECT_EQ(raw_dungeon->project(), &*raw_session->project_context);
  EXPECT_EQ(raw_dungeon->version_manager(), raw_session->version_manager.get());
  EXPECT_NE(raw_dungeon->project(), &*project_session->project_context);
}

TEST(EditorManagerWriteConflictTest,
     RawRomOpenedAfterClosingLastProjectGetsNeutralSessionContext) {
  FeatureFlagsGuard flags_guard;
  ProjectRuntimeGuard runtime_guard;
  ScopedImGuiContext imgui;

  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  const auto project_rom =
      CreateMinimalRomFile("yaze_closed_project_a.sfc", "CLOSED PROJECT A");
  const auto raw_rom =
      CreateMinimalRomFile("yaze_after_close_raw.sfc", "AFTER CLOSE RAW");
  const auto project_root = MakeTempFilePath("yaze_closed_project_root");
  ScopedFileCleanup cleanup_project_rom{project_rom};
  ScopedFileCleanup cleanup_raw_rom{raw_rom};
  ScopedDirectoryCleanup cleanup_project_root{project_root};
  ASSERT_TRUE(std::filesystem::create_directories(project_root));
  const auto project_path = CreateProjectFile(
      "closed_project", "Closed Project Must Not Leak", project_rom,
      project::WorkspaceSettings{}, project_root);
  {
    project::YazeProject project;
    ASSERT_OK(project.Open(project_path.string()));
    project.palette_catalog_file = "project-only-catalog.json";
    ASSERT_OK(project.Save());
  }

  ASSERT_OK(manager->OpenRomOrProject(project_path.string()));
  ASSERT_EQ(manager->GetActiveSessionCount(), 1u);
  const size_t closed_session_id = manager->GetCurrentSessionId();
  ASSERT_TRUE(
      manager->IsCurrentProjectContextOwnedBySession(closed_session_id));
  ASSERT_EQ(manager->GetCurrentProject()->filepath, project_path.string());
  ASSERT_EQ(manager->GetCurrentProject()->palette_catalog_file,
            (project_root / "project-only-catalog.json").string());
  // Build the production menu before inspecting its live enabled callbacks.
  ImGui::GetIO().DisplaySize = ImVec2(1280, 720);
  ImGui::NewFrame();
  ImGui::SetNextWindowSize(ImVec2(800, 600));
  ImGui::Begin("Project menu regression", nullptr,
               ImGuiWindowFlags_MenuBar | ImGuiWindowFlags_NoSavedSettings);
  manager->DrawMainMenuBar();
  ImGui::End();
  ImGui::Render();
  ProjectUiTestPeer::ExpectProjectCommandsEnabled(manager->menu_builder(),
                                                  true);
  manager->ShowProjectManagement();
  manager->ShowProjectFileEditor();
  ASSERT_EQ(manager->project_file_editor()->filepath(), project_path.string());
  ASSERT_TRUE(manager->project_file_editor()->is_active());
  ASSERT_EQ(
      ProjectUiTestPeer::PanelProject(*manager->project_management_panel()),
      manager->GetCurrentProject());

  manager->CloseRom();
  ASSERT_FALSE(manager->HasPendingUnsavedSessionAction());
  ASSERT_EQ(manager->GetActiveSessionCount(), 0u);
  ASSERT_EQ(manager->GetCurrentRom(), nullptr);
  EXPECT_FALSE(
      manager->IsCurrentProjectContextOwnedBySession(closed_session_id));
  // Check before another open can mask a missing null-session cleanup.
  EXPECT_TRUE(manager->project_file_editor()->filepath().empty());
  EXPECT_FALSE(manager->project_file_editor()->IsInitialized());
  EXPECT_FALSE(manager->project_file_editor()->is_active());
  EXPECT_EQ(
      ProjectUiTestPeer::PanelProject(*manager->project_management_panel()),
      nullptr);
  ProjectUiTestPeer::ExpectProjectCommandsEnabled(manager->menu_builder(),
                                                  false);

  ASSERT_OK(manager->OpenRomOrProject(raw_rom.string()));
  ASSERT_EQ(manager->GetActiveSessionCount(), 1u);
  auto* raw_session = manager->session_coordinator()->GetActiveRomSession();
  ASSERT_NE(raw_session, nullptr);
  ASSERT_TRUE(raw_session->project_context.has_value());
  EXPECT_NE(raw_session->session_id(), closed_session_id);
  EXPECT_TRUE(SessionCoordinator::PathsReferToSameBackingFile(
      raw_session->rom.filename(), raw_rom.string()));
  EXPECT_TRUE(manager->IsCurrentProjectContextOwnedBySession(
      raw_session->session_id()));

  const auto* current_project = manager->GetCurrentProject();
  EXPECT_FALSE(current_project->project_opened());
  EXPECT_TRUE(current_project->name.empty());
  EXPECT_TRUE(current_project->filepath.empty());
  EXPECT_TRUE(current_project->rom_filename.empty());
  EXPECT_TRUE(current_project->palette_catalog_file.empty());
  EXPECT_FALSE(raw_session->project_context->project_opened());
  EXPECT_TRUE(raw_session->project_context->name.empty());
  EXPECT_TRUE(raw_session->project_context->filepath.empty());
  EXPECT_TRUE(raw_session->project_context->rom_filename.empty());
  EXPECT_TRUE(raw_session->project_context->palette_catalog_file.empty());
  ProjectUiTestPeer::ExpectProjectCommandsEnabled(manager->menu_builder(),
                                                  false);

  const auto project_b =
      CreateProjectFile("closed_project_b", "Project B", project_rom,
                        project::WorkspaceSettings{}, project_root);
  ASSERT_OK(manager->OpenRomOrProject(project_b.string()));
  ProjectUiTestPeer::ExpectProjectCommandsEnabled(manager->menu_builder(),
                                                  true);
  manager->SwitchToSession(0);
  ProjectUiTestPeer::ExpectProjectCommandsEnabled(manager->menu_builder(),
                                                  false);
  manager->SwitchToSession(1);
  ProjectUiTestPeer::ExpectProjectCommandsEnabled(manager->menu_builder(),
                                                  true);
  manager->CloseRom();
  ASSERT_FALSE(manager->HasPendingUnsavedSessionAction());
  ProjectUiTestPeer::ExpectProjectCommandsEnabled(manager->menu_builder(),
                                                  false);
}

TEST(EditorManagerWriteConflictTest,
     ProjectWorkspaceSettingsStayIsolatedAcrossSessionSave) {
  ScopedImGuiContext imgui;

  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  const auto rom_a =
      CreateMinimalRomFile("yaze_workspace_a.sfc", "WORKSPACE A");
  const auto rom_b =
      CreateMinimalRomFile("yaze_workspace_b.sfc", "WORKSPACE B");
  const auto git_a = MakeTempFilePath("yaze_workspace_git_a");
  const auto git_b = MakeTempFilePath("yaze_workspace_git_b");
  ASSERT_TRUE(std::filesystem::create_directories(git_a));
  ASSERT_TRUE(std::filesystem::create_directories(git_b));

  project::WorkspaceSettings workspace_a;
  workspace_a.font_global_scale = 1.1f;
  workspace_a.autosave_enabled = true;
  workspace_a.autosave_interval_secs = 101.0f;
  workspace_a.backup_on_save = true;
  project::WorkspaceSettings workspace_b;
  workspace_b.font_global_scale = 1.6f;
  workspace_b.autosave_enabled = false;
  workspace_b.autosave_interval_secs = 202.0f;
  workspace_b.backup_on_save = false;
  const auto project_a = CreateProjectFile(
      "yaze_workspace_a", "Workspace Project A", rom_a, workspace_a, git_a);
  const auto project_b = CreateProjectFile(
      "yaze_workspace_b", "Workspace Project B", rom_b, workspace_b, git_b);
  ScopedFileCleanup cleanup_rom_a{rom_a};
  ScopedFileCleanup cleanup_rom_b{rom_b};
  ScopedFileCleanup cleanup_project_a{project_a};
  ScopedFileCleanup cleanup_project_b{project_b};
  ScopedDirectoryCleanup cleanup_git_a{git_a};
  ScopedDirectoryCleanup cleanup_git_b{git_b};

  ASSERT_OK(manager->OpenRomOrProject(project_a.string()));
  manager->user_settings().prefs().font_global_scale = 1.25f;
  manager->user_settings().prefs().autosave_enabled = false;
  manager->user_settings().prefs().autosave_interval = 111.0f;
  manager->user_settings().prefs().backup_before_save = false;

  ASSERT_OK(manager->OpenRomOrProject(project_b.string()));
  EXPECT_FLOAT_EQ(manager->user_settings().prefs().font_global_scale, 1.6f);
  EXPECT_FALSE(manager->user_settings().prefs().autosave_enabled);
  EXPECT_FLOAT_EQ(manager->user_settings().prefs().autosave_interval, 202.0f);
  EXPECT_FALSE(manager->user_settings().prefs().backup_before_save);
  manager->user_settings().prefs().font_global_scale = 1.75f;
  manager->user_settings().prefs().autosave_enabled = true;
  manager->user_settings().prefs().autosave_interval = 222.0f;
  manager->user_settings().prefs().backup_before_save = true;

  manager->SwitchToSession(0);
  EXPECT_FLOAT_EQ(manager->user_settings().prefs().font_global_scale, 1.25f);
  EXPECT_FALSE(manager->user_settings().prefs().autosave_enabled);
  EXPECT_FLOAT_EQ(manager->user_settings().prefs().autosave_interval, 111.0f);
  EXPECT_FALSE(manager->user_settings().prefs().backup_before_save);
  ASSERT_OK(manager->SaveProject());

  manager->SwitchToSession(1);
  EXPECT_FLOAT_EQ(manager->user_settings().prefs().font_global_scale, 1.75f);
  EXPECT_TRUE(manager->user_settings().prefs().autosave_enabled);
  EXPECT_FLOAT_EQ(manager->user_settings().prefs().autosave_interval, 222.0f);
  EXPECT_TRUE(manager->user_settings().prefs().backup_before_save);
  ASSERT_OK(manager->SaveProject());

  project::YazeProject saved_a;
  project::YazeProject saved_b;
  ASSERT_OK(saved_a.Open(project_a.string()));
  ASSERT_OK(saved_b.Open(project_b.string()));
  EXPECT_FLOAT_EQ(saved_a.workspace_settings.font_global_scale, 1.25f);
  EXPECT_FALSE(saved_a.workspace_settings.autosave_enabled);
  EXPECT_FLOAT_EQ(saved_a.workspace_settings.autosave_interval_secs, 111.0f);
  EXPECT_FALSE(saved_a.workspace_settings.backup_on_save);
  EXPECT_FLOAT_EQ(saved_b.workspace_settings.font_global_scale, 1.75f);
  EXPECT_TRUE(saved_b.workspace_settings.autosave_enabled);
  EXPECT_FLOAT_EQ(saved_b.workspace_settings.autosave_interval_secs, 222.0f);
  EXPECT_TRUE(saved_b.workspace_settings.backup_on_save);
}

// Closing the last ROM must end the project's workspace overlay. Otherwise the
// project's values stay live with no project open, and Save() keeps writing
// the pre-project values over global changes made afterwards.
TEST(EditorManagerWriteConflictTest,
     ClosingLastProjectRomRestoresGlobalPreferences) {
  ScopedImGuiContext imgui;

  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  auto& settings = manager->user_settings();
  settings.prefs().font_global_scale = 1.0f;
  settings.prefs().autosave_enabled = false;
  settings.prefs().autosave_interval = 300.0f;
  settings.prefs().backup_before_save = true;
  ASSERT_OK(settings.Save());

  const auto rom =
      CreateMinimalRomFile("yaze_workspace_close.sfc", "WORKSPACE CLOSE");
  const auto git = MakeTempFilePath("yaze_workspace_close_git");
  ASSERT_TRUE(std::filesystem::create_directories(git));
  project::WorkspaceSettings workspace;
  workspace.font_global_scale = 1.5f;
  workspace.autosave_enabled = true;
  workspace.autosave_interval_secs = 120.0f;
  workspace.backup_on_save = false;
  const auto project_path = CreateProjectFile(
      "yaze_workspace_close", "Workspace Close", rom, workspace, git);
  ScopedFileCleanup cleanup_rom{rom};
  ScopedFileCleanup cleanup_project{project_path};
  ScopedDirectoryCleanup cleanup_git{git};

  ASSERT_OK(manager->OpenRomOrProject(project_path.string()));
  ASSERT_TRUE(settings.HasWorkspaceOverrides());
  EXPECT_FLOAT_EQ(settings.prefs().font_global_scale, 1.5f);
  EXPECT_TRUE(settings.prefs().autosave_enabled);
  EXPECT_FLOAT_EQ(ImGui::GetStyle().FontScaleMain, 1.5f);

  manager->CloseRom();
  ASSERT_FALSE(manager->HasPendingUnsavedSessionAction());
  ASSERT_FALSE(manager->CanCloseRom());
  EXPECT_FALSE(settings.HasWorkspaceOverrides());
  EXPECT_FLOAT_EQ(settings.prefs().font_global_scale, 1.0f);
  EXPECT_FALSE(settings.prefs().autosave_enabled);
  EXPECT_FLOAT_EQ(settings.prefs().autosave_interval, 300.0f);
  EXPECT_TRUE(settings.prefs().backup_before_save);
  EXPECT_FLOAT_EQ(ImGui::GetStyle().FontScaleMain, 1.0f);

  // A global change made with no project open must reach the settings file.
  settings.prefs().font_global_scale = 1.25f;
  settings.prefs().autosave_interval = 45.0f;
  ASSERT_OK(settings.Save());

  UserSettings reloaded;
  reloaded.SetSettingsFilePathForTesting(settings.settings_file_path());
  ASSERT_OK(reloaded.Load());
  EXPECT_FLOAT_EQ(reloaded.prefs().font_global_scale, 1.25f);
  EXPECT_FLOAT_EQ(reloaded.prefs().autosave_interval, 45.0f);
  EXPECT_FALSE(reloaded.prefs().autosave_enabled);
  EXPECT_TRUE(reloaded.prefs().backup_before_save);
}

TEST(EditorManagerWriteConflictTest,
     MultiSessionQuitSavesEachRomWithItsOwnBackupContext) {
  FeatureFlagsGuard flags_guard;
  ProjectRuntimeGuard runtime_guard;
  ScopedImGuiContext imgui;

  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  const auto rom_a =
      CreateMinimalRomFile("yaze_quit_context_a.sfc", "QUIT CONTEXT A");
  const auto rom_b =
      CreateMinimalRomFile("yaze_quit_context_b.sfc", "QUIT CONTEXT B");
  const auto backup_a = MakeTempFilePath("yaze_backups_context_a");
  const auto backup_b = MakeTempFilePath("yaze_backups_context_b");
  ScopedFileCleanup cleanup_a{rom_a};
  ScopedFileCleanup cleanup_b{rom_b};
  ScopedDirectoryCleanup cleanup_backup_a{backup_a};
  ScopedDirectoryCleanup cleanup_backup_b{backup_b};

  ASSERT_OK(manager->OpenRomOrProject(rom_a.string()));
  DisableRomWritesForTest();
  auto* project_a = manager->GetCurrentProject();
  ASSERT_NE(project_a, nullptr);
  project_a->name = "Quit Context A";
  project_a->filepath = (rom_a.parent_path() / "quit_context_a.yaze").string();
  project_a->workspace_settings.backup_on_save = true;
  project_a->rom_backup_folder = backup_a.string();
  project_a->rom_metadata.write_policy = project::RomWritePolicy::kAllow;

  ASSERT_OK(manager->OpenRomOrProject(rom_b.string()));
  DisableRomWritesForTest();
  auto* project_b = manager->GetCurrentProject();
  ASSERT_NE(project_b, nullptr);
  project_b->name = "Quit Context B";
  project_b->filepath = (rom_b.parent_path() / "quit_context_b.yaze").string();
  project_b->workspace_settings.backup_on_save = true;
  project_b->rom_backup_folder = backup_b.string();
  project_b->rom_metadata.write_policy = project::RomWritePolicy::kAllow;

  manager->SwitchToSession(0);
  ASSERT_OK(manager->GetCurrentRom()->WriteByte(0x3456, 0x4A));
  manager->SwitchToSession(1);
  ASSERT_TRUE(manager->HasPendingUnsavedSessionAction());
  manager->ConfirmPendingUnsavedSessionActionDiscardAndContinue();
  ASSERT_EQ(manager->GetCurrentSessionId(), 1u);
  ASSERT_OK(manager->GetCurrentRom()->WriteByte(0x3456, 0x5B));

  manager->Quit();
  ASSERT_TRUE(manager->HasPendingUnsavedSessionAction());
  manager->ConfirmPendingUnsavedSessionActionSaveAndContinue();

  EXPECT_TRUE(manager->quit());
  EXPECT_EQ(ReadByteAt(rom_a, 0x3456), 0x4A);
  EXPECT_EQ(ReadByteAt(rom_b, 0x3456), 0x5B);
  EXPECT_EQ(std::distance(std::filesystem::directory_iterator(backup_a),
                          std::filesystem::directory_iterator()),
            1);
  EXPECT_EQ(std::distance(std::filesystem::directory_iterator(backup_b),
                          std::filesystem::directory_iterator()),
            1);
}

TEST(EditorManagerWriteConflictTest,
     SaveFailsClosedWhenSessionProjectContextIsUnresolved) {
  FeatureFlagsGuard flags_guard;
  ProjectRuntimeGuard runtime_guard;
  ScopedImGuiContext imgui;

  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  const auto rom_a =
      CreateMinimalRomFile("yaze_resolved_context.sfc", "RESOLVED CONTEXT");
  const auto rom_b =
      CreateMinimalRomFile("yaze_unresolved_context.sfc", "NO CONTEXT");
  ScopedFileCleanup cleanup_a{rom_a};
  ScopedFileCleanup cleanup_b{rom_b};

  ASSERT_OK(manager->OpenRomOrProject(rom_a.string()));
  ASSERT_OK(manager->OpenRomOrProject(rom_b.string()));
  manager->SwitchToSession(0);

  auto* unresolved =
      static_cast<RomSession*>(manager->session_coordinator()->GetSession(1));
  ASSERT_NE(unresolved, nullptr);
  unresolved->project_context.reset();

  manager->SwitchToSession(1);
  ASSERT_EQ(manager->GetCurrentSessionId(), 1u);
  ASSERT_OK(manager->GetCurrentRom()->WriteByte(0x2345, 0x6A));
  const auto status = manager->SaveRom();
  EXPECT_EQ(status.code(), absl::StatusCode::kFailedPrecondition) << status;
  EXPECT_EQ(ReadByteAt(rom_b, 0x2345), 0x00);
}

TEST(EditorManagerWriteConflictTest,
     OpenRomOrProjectDefersWhileSessionHasPendingDungeonChanges) {
  ScopedImGuiContext imgui;

  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  const auto rom_a = CreateMinimalRomFile("yaze_guard_a.sfc", "GUARD ROM A");
  const auto rom_b = CreateMinimalRomFile("yaze_guard_b.sfc", "GUARD ROM B");
  ScopedFileCleanup cleanup_a{rom_a};
  ScopedFileCleanup cleanup_b{rom_b};

  ASSERT_OK(manager->OpenRomOrProject(rom_a.string()));
  MarkCurrentDungeonRoomPending(manager.get());

  ASSERT_OK(manager->OpenRomOrProject(rom_b.string()));
  EXPECT_TRUE(manager->HasPendingUnsavedSessionAction());
  ASSERT_NE(manager->popup_manager(), nullptr);
  EXPECT_TRUE(
      manager->popup_manager()->IsVisible(PopupID::kUnsavedSessionChanges));
  EXPECT_EQ(manager->GetActiveSessionCount(), 1u);

  manager->ConfirmPendingUnsavedSessionActionDiscardAndContinue();

  EXPECT_FALSE(manager->HasPendingUnsavedSessionAction());
  EXPECT_EQ(manager->GetActiveSessionCount(), 2u);
  ASSERT_NE(manager->GetCurrentRom(), nullptr);
  EXPECT_EQ(manager->GetCurrentRom()->filename(), rom_b.string());
}

TEST(EditorManagerWriteConflictTest,
     SwitchAndCloseSessionDeferWhileCurrentSessionHasPendingDungeonMetadata) {
  ScopedImGuiContext imgui;

  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  const auto rom_a =
      CreateMinimalRomFile("yaze_guard_switch_a.sfc", "GUARD SWITCH A");
  const auto rom_b =
      CreateMinimalRomFile("yaze_guard_switch_b.sfc", "GUARD SWITCH B");
  ScopedFileCleanup cleanup_a{rom_a};
  ScopedFileCleanup cleanup_b{rom_b};

  ASSERT_OK(manager->OpenRomOrProject(rom_a.string()));
  ASSERT_OK(manager->OpenRomOrProject(rom_b.string()));
  ASSERT_EQ(manager->GetCurrentSessionIndex(), 1u);

  MarkCurrentDungeonEntrancePending(manager.get());
  EXPECT_TRUE(manager->session_coordinator()->IsSessionModified(1));

  manager->SwitchToSession(0);
  EXPECT_TRUE(manager->HasPendingUnsavedSessionAction());
  EXPECT_EQ(manager->GetCurrentSessionIndex(), 1u);

  manager->ConfirmPendingUnsavedSessionActionDiscardAndContinue();
  EXPECT_EQ(manager->GetCurrentSessionIndex(), 0u);

  manager->SwitchToSession(1);
  EXPECT_EQ(manager->GetCurrentSessionIndex(), 1u);
  MarkCurrentDungeonEntrancePending(manager.get());

  manager->session_coordinator()->RequestCloseCurrentSession();
  EXPECT_TRUE(manager->HasPendingUnsavedSessionAction());
  EXPECT_EQ(manager->GetActiveSessionCount(), 2u);

  manager->ConfirmPendingUnsavedSessionActionDiscardAndContinue();
  EXPECT_EQ(manager->GetActiveSessionCount(), 1u);
}

TEST(EditorManagerWriteConflictTest,
     CreateAndDuplicateSessionsUseFullSwitchLifecycle) {
  ScopedImGuiContext imgui;
  gfx::PaletteManager::Get().ResetForTesting();

  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  const auto rom_path =
      CreateMinimalRomFile("yaze_create_rebind.sfc", "CREATE REBIND");
  ScopedFileCleanup cleanup{rom_path};
  ASSERT_OK(manager->OpenRomOrProject(rom_path.string()));

  manager->window_manager().SetActiveCategory("Dungeon", /*notify=*/false);
  Editor* first_dungeon =
      manager->GetCurrentEditorSet()->GetEditor(EditorType::kDungeon);
  ASSERT_NE(first_dungeon, nullptr);
  manager->SetCurrentEditor(first_dungeon);

  auto* properties_panel = manager->right_drawer_manager()->properties_panel();
  ASSERT_NE(properties_panel, nullptr);
  int first_selection = 0;
  SelectionContext selection;
  selection.type = SelectionType::kDungeonObject;
  selection.data = &first_selection;
  properties_panel->SetSelection(selection);

  manager->CreateNewSession();

  ASSERT_EQ(manager->GetActiveSessionCount(), 2u);
  EXPECT_EQ(manager->GetCurrentSessionIndex(), 1u);
  EXPECT_EQ(manager->GetCurrentSessionId(), 1u);
  EXPECT_EQ(manager->window_manager().GetActiveSessionId(), 1u);
  auto* created_rom = manager->GetCurrentRom();
  auto* created_game_data = manager->GetCurrentGameData();
  Editor* created_dungeon =
      manager->GetCurrentEditorSet()->GetEditor(EditorType::kDungeon);
  auto* created_settings = manager->GetCurrentEditorSet()->GetSettingsPanel();
  ASSERT_NE(created_rom, nullptr);
  ASSERT_NE(created_game_data, nullptr);
  ASSERT_NE(created_dungeon, nullptr);
  ASSERT_NE(created_settings, nullptr);
  EXPECT_EQ(ContentRegistry::Context::rom(), created_rom);
  EXPECT_EQ(ContentRegistry::Context::game_data(), created_game_data);
  EXPECT_EQ(manager->GetCurrentEditor(), created_dungeon);
  EXPECT_EQ(ContentRegistry::Context::current_editor(), created_dungeon);
  EXPECT_EQ(ContentRegistry::Context::editor_window_context("Dungeon"),
            created_dungeon);
  EXPECT_EQ(manager->right_drawer_manager()->settings_panel(),
            created_settings);
  EXPECT_FALSE(properties_panel->HasSelection());

  SeedCurrentDungeonPalette(manager.get(), 0x0100);
  ASSERT_TRUE(gfx::PaletteManager::Get().IsManaging(created_game_data));
  int created_selection = 0;
  selection.data = &created_selection;
  properties_panel->SetSelection(selection);

  manager->DuplicateCurrentSession();

  ASSERT_EQ(manager->GetActiveSessionCount(), 3u);
  EXPECT_EQ(manager->GetCurrentSessionIndex(), 2u);
  EXPECT_EQ(manager->GetCurrentSessionId(), 2u);
  EXPECT_EQ(manager->window_manager().GetActiveSessionId(), 2u);
  auto* duplicated_rom = manager->GetCurrentRom();
  auto* duplicated_game_data = manager->GetCurrentGameData();
  Editor* duplicated_dungeon =
      manager->GetCurrentEditorSet()->GetEditor(EditorType::kDungeon);
  auto* duplicated_settings =
      manager->GetCurrentEditorSet()->GetSettingsPanel();
  ASSERT_NE(duplicated_rom, nullptr);
  ASSERT_NE(duplicated_game_data, nullptr);
  ASSERT_NE(duplicated_dungeon, nullptr);
  ASSERT_NE(duplicated_settings, nullptr);
  EXPECT_NE(duplicated_rom, created_rom);
  EXPECT_NE(duplicated_game_data, created_game_data);
  EXPECT_EQ(ContentRegistry::Context::rom(), duplicated_rom);
  EXPECT_EQ(ContentRegistry::Context::game_data(), duplicated_game_data);
  EXPECT_EQ(manager->GetCurrentEditor(), duplicated_dungeon);
  EXPECT_EQ(ContentRegistry::Context::current_editor(), duplicated_dungeon);
  EXPECT_EQ(ContentRegistry::Context::editor_window_context("Dungeon"),
            duplicated_dungeon);
  EXPECT_EQ(manager->right_drawer_manager()->settings_panel(),
            duplicated_settings);
  EXPECT_FALSE(properties_panel->HasSelection());
  EXPECT_FALSE(gfx::PaletteManager::Get().IsManaging(created_game_data));

  manager.reset();
  gfx::PaletteManager::Get().ResetForTesting();
}

TEST(EditorManagerWriteConflictTest, FirstCreatedSessionBindsEditorContext) {
  ScopedImGuiContext imgui;

  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);
  manager->window_manager().SetActiveCategory("Dungeon", /*notify=*/false);

  manager->CreateNewSession();

  ASSERT_EQ(manager->GetActiveSessionCount(), 1u);
  EXPECT_EQ(manager->GetCurrentSessionId(), 0u);
  EXPECT_EQ(manager->window_manager().GetActiveSessionId(), 0u);
  EXPECT_EQ(ContentRegistry::Context::rom(), manager->GetCurrentRom());
  EXPECT_EQ(ContentRegistry::Context::game_data(),
            manager->GetCurrentGameData());
  Editor* dungeon =
      manager->GetCurrentEditorSet()->GetEditor(EditorType::kDungeon);
  auto* settings = manager->GetCurrentEditorSet()->GetSettingsPanel();
  ASSERT_NE(dungeon, nullptr);
  ASSERT_NE(settings, nullptr);
  EXPECT_EQ(manager->GetCurrentEditor(), dungeon);
  EXPECT_EQ(ContentRegistry::Context::current_editor(), dungeon);
  EXPECT_EQ(ContentRegistry::Context::editor_window_context("Dungeon"),
            dungeon);
  EXPECT_EQ(manager->right_drawer_manager()->settings_panel(), settings);
}

TEST(EditorManagerWriteConflictTest,
     CreatedSessionActivationHonorsUnsavedWorkGuard) {
  ScopedImGuiContext imgui;

  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  const auto rom_path =
      CreateMinimalRomFile("yaze_create_guard.sfc", "CREATE GUARD");
  ScopedFileCleanup cleanup{rom_path};
  ASSERT_OK(manager->OpenRomOrProject(rom_path.string()));
  Rom* source_rom = manager->GetCurrentRom();
  auto* source_game_data = manager->GetCurrentGameData();
  ASSERT_NE(source_rom, nullptr);
  ASSERT_NE(source_game_data, nullptr);
  MarkCurrentDungeonRoomPending(manager.get());

  manager->CreateNewSession();

  EXPECT_EQ(manager->GetActiveSessionCount(), 2u);
  EXPECT_EQ(manager->GetCurrentSessionId(), 0u);
  EXPECT_EQ(manager->GetCurrentRom(), source_rom);
  EXPECT_EQ(ContentRegistry::Context::rom(), source_rom);
  EXPECT_EQ(ContentRegistry::Context::game_data(), source_game_data);
  EXPECT_TRUE(manager->HasPendingUnsavedSessionAction());

  manager->ConfirmPendingUnsavedSessionActionDiscardAndContinue();

  EXPECT_FALSE(manager->HasPendingUnsavedSessionAction());
  EXPECT_EQ(manager->GetCurrentSessionId(), 1u);
  EXPECT_EQ(ContentRegistry::Context::rom(), manager->GetCurrentRom());
  EXPECT_EQ(ContentRegistry::Context::game_data(),
            manager->GetCurrentGameData());
}

TEST(EditorManagerWriteConflictTest,
     QuitDefersWhileAnySessionHasPendingDungeonChanges) {
  ScopedImGuiContext imgui;

  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  const auto rom_a =
      CreateMinimalRomFile("yaze_guard_quit_a.sfc", "GUARD QUIT A");
  ScopedFileCleanup cleanup_a{rom_a};

  ASSERT_OK(manager->OpenRomOrProject(rom_a.string()));
  MarkCurrentDungeonRoomPending(manager.get());

  manager->Quit();
  EXPECT_FALSE(manager->quit());
  EXPECT_TRUE(manager->HasPendingUnsavedSessionAction());

  manager->ConfirmPendingUnsavedSessionActionDiscardAndContinue();
  EXPECT_TRUE(manager->quit());
}

TEST(EditorManagerWriteConflictTest,
     PaletteOnlyChangesPromptAndSurviveSwitchAndCloseLifecycle) {
  ScopedImGuiContext imgui;
  gfx::PaletteManager::Get().ResetForTesting();

  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  const auto rom_a =
      CreateMinimalRomFile("yaze_palette_guard_a.sfc", "PALETTE GUARD A");
  const auto rom_b =
      CreateMinimalRomFile("yaze_palette_guard_b.sfc", "PALETTE GUARD B");
  ScopedFileCleanup cleanup_a{rom_a};
  ScopedFileCleanup cleanup_b{rom_b};

  ASSERT_OK(manager->OpenRomOrProject(rom_a.string()));
  auto* first_game_data = manager->GetCurrentGameData();
  SeedCurrentDungeonPalette(manager.get(), 0x0100);
  ASSERT_TRUE(gfx::PaletteManager::Get()
                  .SetColor("dungeon_main", 0, 0, gfx::SnesColor(0x1111))
                  .ok());

  ASSERT_OK(manager->OpenRomOrProject(rom_b.string()));
  EXPECT_TRUE(manager->HasPendingUnsavedSessionAction());
  EXPECT_NE(manager->GetPendingUnsavedSessionActionPrompt().find(
                "1 unapplied palette color"),
            std::string::npos);
  EXPECT_EQ(manager->GetActiveSessionCount(), 1u);

  manager->ConfirmPendingUnsavedSessionActionDiscardAndContinue();
  ASSERT_EQ(manager->GetActiveSessionCount(), 2u);
  ASSERT_EQ(manager->GetCurrentSessionIndex(), 1u);
  auto* second_game_data = manager->GetCurrentGameData();
  SeedCurrentDungeonPalette(manager.get(), 0x0200);
  ASSERT_TRUE(gfx::PaletteManager::Get()
                  .SetColor("dungeon_main", 0, 0, gfx::SnesColor(0x2222))
                  .ok());

  manager->SwitchToSession(0);
  EXPECT_TRUE(manager->HasPendingUnsavedSessionAction());
  EXPECT_EQ(manager->GetCurrentSessionIndex(), 1u);
  manager->ConfirmPendingUnsavedSessionActionDiscardAndContinue();

  ASSERT_EQ(manager->GetCurrentSessionIndex(), 0u);
  EXPECT_TRUE(gfx::PaletteManager::Get().IsManaging(first_game_data));
  EXPECT_EQ(gfx::PaletteManager::Get().GetColor("dungeon_main", 0, 0).snes(),
            0x1111);
  EXPECT_TRUE(gfx::PaletteManager::Get().HasUnsavedChanges(first_game_data));
  EXPECT_TRUE(gfx::PaletteManager::Get().HasUnsavedChanges(second_game_data));

  manager->SwitchToSession(1);
  EXPECT_TRUE(manager->HasPendingUnsavedSessionAction());
  manager->ConfirmPendingUnsavedSessionActionDiscardAndContinue();
  ASSERT_EQ(manager->GetCurrentSessionIndex(), 1u);
  EXPECT_TRUE(gfx::PaletteManager::Get().IsManaging(second_game_data));
  EXPECT_EQ(gfx::PaletteManager::Get().GetColor("dungeon_main", 0, 0).snes(),
            0x2222);

  manager->CloseCurrentSession();
  EXPECT_TRUE(manager->HasPendingUnsavedSessionAction());
  manager->ConfirmPendingUnsavedSessionActionDiscardAndContinue();

  ASSERT_EQ(manager->GetActiveSessionCount(), 1u);
  ASSERT_EQ(manager->GetCurrentSessionIndex(), 0u);
  EXPECT_TRUE(gfx::PaletteManager::Get().IsManaging(first_game_data));
  EXPECT_EQ(gfx::PaletteManager::Get().GetColor("dungeon_main", 0, 0).snes(),
            0x1111);
  EXPECT_TRUE(gfx::PaletteManager::Get().HasUnsavedChanges(first_game_data));

  manager.reset();
  gfx::PaletteManager::Get().ResetForTesting();
}

TEST(EditorManagerWriteConflictTest,
     ActiveCloseFullyRebindsSurvivingSessionContext) {
  ScopedImGuiContext imgui;
  gfx::PaletteManager::Get().ResetForTesting();

  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  const auto rom_a =
      CreateMinimalRomFile("yaze_close_rebind_a.sfc", "CLOSE REBIND A");
  const auto rom_b =
      CreateMinimalRomFile("yaze_close_rebind_b.sfc", "CLOSE REBIND B");
  ScopedFileCleanup cleanup_a{rom_a};
  ScopedFileCleanup cleanup_b{rom_b};

  ASSERT_OK(manager->OpenRomOrProject(rom_a.string()));
  SeedCurrentDungeonPalette(manager.get(), 0x0100);
  Rom* first_rom = manager->GetCurrentRom();
  auto* first_game_data = manager->GetCurrentGameData();
  Editor* first_dungeon =
      manager->GetCurrentEditorSet()->GetEditor(EditorType::kDungeon);
  ASSERT_NE(first_rom, nullptr);
  ASSERT_NE(first_game_data, nullptr);
  ASSERT_NE(first_dungeon, nullptr);

  ASSERT_OK(manager->OpenRomOrProject(rom_b.string()));
  SeedCurrentDungeonPalette(manager.get(), 0x0200);
  Rom* second_rom = manager->GetCurrentRom();
  auto* second_game_data = manager->GetCurrentGameData();
  Editor* second_dungeon =
      manager->GetCurrentEditorSet()->GetEditor(EditorType::kDungeon);
  auto* second_settings = manager->GetCurrentEditorSet()->GetSettingsPanel();
  ASSERT_NE(second_rom, nullptr);
  ASSERT_NE(second_game_data, nullptr);
  ASSERT_NE(second_dungeon, nullptr);
  ASSERT_NE(second_settings, nullptr);

  manager->SwitchToSession(0);
  ASSERT_EQ(manager->GetCurrentRom(), first_rom);
  manager->window_manager().SetActiveCategory("Dungeon", /*notify=*/false);
  manager->SetCurrentEditor(first_dungeon);
  ASSERT_NE(manager->right_drawer_manager(), nullptr);
  auto* properties_panel = manager->right_drawer_manager()->properties_panel();
  ASSERT_NE(properties_panel, nullptr);
  int closing_selection = 0;
  SelectionContext selection;
  selection.type = SelectionType::kDungeonObject;
  selection.data = &closing_selection;
  properties_panel->SetSelection(selection);
  ASSERT_TRUE(properties_panel->HasSelection());

  manager->CloseCurrentSession();

  ASSERT_EQ(manager->GetActiveSessionCount(), 1u);
  EXPECT_EQ(manager->GetCurrentSessionIndex(), 0u);
  EXPECT_EQ(manager->GetCurrentSessionId(), 1u);
  EXPECT_EQ(manager->window_manager().GetActiveSessionId(), 1u);
  EXPECT_EQ(manager->GetCurrentRom(), second_rom);
  EXPECT_EQ(manager->GetCurrentGameData(), second_game_data);
  EXPECT_EQ(ContentRegistry::Context::rom(), second_rom);
  EXPECT_EQ(ContentRegistry::Context::game_data(), second_game_data);
  EXPECT_EQ(manager->GetCurrentEditor(), second_dungeon);
  EXPECT_EQ(ContentRegistry::Context::current_editor(), second_dungeon);
  EXPECT_EQ(ContentRegistry::Context::editor_window_context("Dungeon"),
            second_dungeon);
  EXPECT_EQ(manager->right_drawer_manager()->settings_panel(), second_settings);
  EXPECT_FALSE(properties_panel->HasSelection());
  EXPECT_TRUE(gfx::PaletteManager::Get().IsManaging(second_game_data));

  manager.reset();
  gfx::PaletteManager::Get().ResetForTesting();
}

TEST(EditorManagerWriteConflictTest,
     SavingAndClosingInactiveSessionPreservesActiveStableSession) {
  FeatureFlagsGuard guard;
  ScopedImGuiContext imgui;

  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);
  manager->user_settings().prefs().backup_before_save = false;

  const auto rom_a =
      CreateMinimalRomFile("yaze_inactive_close_a.sfc", "INACTIVE CLOSE A");
  const auto rom_b =
      CreateMinimalRomFile("yaze_inactive_close_b.sfc", "INACTIVE CLOSE B");
  const auto rom_c =
      CreateMinimalRomFile("yaze_inactive_close_c.sfc", "INACTIVE CLOSE C");
  ScopedFileCleanup cleanup_a{rom_a};
  ScopedFileCleanup cleanup_b{rom_b};
  ScopedFileCleanup cleanup_c{rom_c};

  ASSERT_OK(manager->OpenRomOrProject(rom_a.string()));
  ASSERT_OK(manager->OpenRomOrProject(rom_b.string()));
  ASSERT_OK(manager->OpenRomOrProject(rom_c.string()));
  ASSERT_EQ(manager->GetCurrentSessionId(), 2u);

  manager->SwitchToSession(1);
  ASSERT_EQ(manager->GetCurrentSessionId(), 1u);
  // Save controls are session-owned; configure the inactive target before
  // leaving it rather than relying on the active session's globals.
  DisableRomWritesForTest();
  ASSERT_OK(manager->GetCurrentRom()->WriteByte(0x2345, 0x6A));
  manager->SwitchToSession(2);
  ASSERT_TRUE(manager->HasPendingUnsavedSessionAction());
  manager->ConfirmPendingUnsavedSessionActionDiscardAndContinue();
  ASSERT_EQ(manager->GetCurrentSessionId(), 2u);
  Rom* active_rom = manager->GetCurrentRom();
  Editor* active_dungeon =
      manager->GetCurrentEditorSet()->GetEditor(EditorType::kDungeon);
  ASSERT_NE(active_rom, nullptr);
  ASSERT_NE(active_dungeon, nullptr);
  manager->window_manager().SetActiveCategory("Dungeon", /*notify=*/false);
  manager->SetCurrentEditor(active_dungeon);

  manager->RemoveSession(1);
  ASSERT_TRUE(manager->HasPendingUnsavedSessionAction());
  manager->ConfirmPendingUnsavedSessionActionSaveAndContinue();

  EXPECT_FALSE(manager->HasPendingUnsavedSessionAction());
  EXPECT_EQ(manager->GetActiveSessionCount(), 2u);
  EXPECT_EQ(manager->GetCurrentSessionIndex(), 1u);
  EXPECT_EQ(manager->GetCurrentSessionId(), 2u);
  EXPECT_EQ(manager->window_manager().GetActiveSessionId(), 2u);
  EXPECT_EQ(manager->GetCurrentRom(), active_rom);
  EXPECT_EQ(manager->GetCurrentRom()->filename(), rom_c.string());
  EXPECT_EQ(manager->GetCurrentEditor(), active_dungeon);
  EXPECT_EQ(ContentRegistry::Context::current_editor(), active_dungeon);
  EXPECT_EQ(ReadByteAt(rom_b, 0x2345), 0x6A);
}

TEST(EditorManagerWriteConflictTest,
     InactiveSaveAndClosePreservesResumableWriteConfirmation) {
  FeatureFlagsGuard guard;
  ScopedImGuiContext imgui;

  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);
  manager->user_settings().prefs().backup_before_save = false;

  const auto rom_a =
      CreateMinimalRomFile("yaze_inactive_confirm_a.sfc", "INACTIVE CONFIRM A");
  const auto rom_b =
      CreateMinimalRomFile("yaze_inactive_confirm_b.sfc", "INACTIVE CONFIRM B");
  ScopedFileCleanup cleanup_a{rom_a};
  ScopedFileCleanup cleanup_b{rom_b};

  ASSERT_OK(manager->OpenRomOrProject(rom_a.string()));
  ASSERT_OK(manager->OpenRomOrProject(rom_b.string()));

  manager->SwitchToSession(0);
  DisableRomWritesForTest();
  auto* project = manager->GetCurrentProject();
  ASSERT_NE(project, nullptr);
  project->name = "InactiveConfirmationTest";
  project->filepath =
      (rom_a.parent_path() / "inactive_confirmation_project.yaze").string();
  project->workspace_settings.backup_on_save = false;
  project->rom_metadata.write_policy = project::RomWritePolicy::kWarn;
  project->rom_metadata.expected_hash = "deadbeef";

  ASSERT_OK(manager->GetCurrentRom()->WriteByte(0x2345, 0x6A));
  manager->SwitchToSession(1);
  ASSERT_TRUE(manager->HasPendingUnsavedSessionAction());
  manager->ConfirmPendingUnsavedSessionActionDiscardAndContinue();
  ASSERT_EQ(manager->GetCurrentSessionId(), 1u);

  manager->RemoveSession(0);
  ASSERT_TRUE(manager->HasPendingUnsavedSessionAction());
  manager->ConfirmPendingUnsavedSessionActionSaveAndContinue();

  EXPECT_FALSE(manager->HasPendingUnsavedSessionAction());
  EXPECT_EQ(manager->GetActiveSessionCount(), 2u);
  EXPECT_EQ(manager->GetCurrentSessionId(), 0u);
  EXPECT_TRUE(manager->IsRomWriteConfirmPending());
  ASSERT_NE(manager->popup_manager(), nullptr);
  EXPECT_TRUE(manager->popup_manager()->IsVisible(PopupID::kRomWriteConfirm));

  manager->ConfirmRomWrite();
  ASSERT_OK(manager->ResumePendingRomSave());
  EXPECT_FALSE(manager->IsRomWriteConfirmPending());
  EXPECT_EQ(manager->GetCurrentSessionId(), 0u);
  EXPECT_EQ(ReadByteAt(rom_a, 0x2345), 0x6A);
  EXPECT_EQ(ReadByteAt(rom_b, 0x2345), 0x00);
}

TEST(EditorManagerWriteConflictTest,
     PendingInactiveCloseTracksStableTargetAcrossIndexCompaction) {
  ScopedImGuiContext imgui;

  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  const auto rom_a =
      CreateMinimalRomFile("yaze_stable_close_a.sfc", "STABLE CLOSE A");
  const auto rom_b =
      CreateMinimalRomFile("yaze_stable_close_b.sfc", "STABLE CLOSE B");
  const auto rom_c =
      CreateMinimalRomFile("yaze_stable_close_c.sfc", "STABLE CLOSE C");
  ScopedFileCleanup cleanup_a{rom_a};
  ScopedFileCleanup cleanup_b{rom_b};
  ScopedFileCleanup cleanup_c{rom_c};

  ASSERT_OK(manager->OpenRomOrProject(rom_a.string()));
  ASSERT_OK(manager->OpenRomOrProject(rom_b.string()));
  ASSERT_OK(manager->OpenRomOrProject(rom_c.string()));
  Rom* surviving_rom = manager->GetCurrentRom();
  ASSERT_NE(surviving_rom, nullptr);

  manager->SwitchToSession(1);
  ASSERT_OK(manager->GetCurrentRom()->WriteByte(0x2345, 0x6A));
  manager->SwitchToSession(0);
  ASSERT_TRUE(manager->HasPendingUnsavedSessionAction());
  manager->ConfirmPendingUnsavedSessionActionDiscardAndContinue();
  ASSERT_EQ(manager->GetCurrentSessionId(), 0u);

  manager->RemoveSession(1);
  ASSERT_TRUE(manager->HasPendingUnsavedSessionAction());

  // The pending target is stable session 1. Closing stable session 0 compacts
  // that target from UI index 1 to UI index 0 while the popup remains open.
  manager->CloseCurrentSession();
  ASSERT_TRUE(manager->HasPendingUnsavedSessionAction());
  ASSERT_EQ(manager->GetActiveSessionCount(), 2u);
  ASSERT_EQ(manager->GetCurrentSessionId(), 1u);

  manager->ConfirmPendingUnsavedSessionActionDiscardAndContinue();

  EXPECT_FALSE(manager->HasPendingUnsavedSessionAction());
  EXPECT_EQ(manager->GetActiveSessionCount(), 1u);
  EXPECT_EQ(manager->GetCurrentSessionId(), 2u);
  EXPECT_EQ(manager->GetCurrentRom(), surviving_rom);
  EXPECT_EQ(manager->GetCurrentRom()->filename(), rom_c.string());
  EXPECT_EQ(ReadByteAt(rom_b, 0x2345), 0x00);
}

TEST(EditorManagerWriteConflictTest,
     SaveAndContinueRefusesToDiscardDisabledPaletteWrites) {
  ScopedImGuiContext imgui;
  FeatureFlagsGuard flags_guard;
  gfx::PaletteManager::Get().ResetForTesting();

  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);
  manager->user_settings().prefs().backup_before_save = false;

  const auto rom_a =
      CreateMinimalRomFile("yaze_palette_disabled_a.sfc", "PALETTE DISABLED A");
  const auto rom_b =
      CreateMinimalRomFile("yaze_palette_disabled_b.sfc", "PALETTE DISABLED B");
  ScopedFileCleanup cleanup_a{rom_a};
  ScopedFileCleanup cleanup_b{rom_b};

  ASSERT_OK(manager->OpenRomOrProject(rom_a.string()));
  ASSERT_OK(manager->OpenRomOrProject(rom_b.string()));
  manager->SwitchToSession(0);
  ASSERT_EQ(manager->GetCurrentSessionIndex(), 0u);
  DisableRomWritesForTest();

  auto* first_game_data = manager->GetCurrentGameData();
  SeedCurrentDungeonPalette(manager.get(), 0x0100);
  ASSERT_TRUE(gfx::PaletteManager::Get()
                  .SetColor("dungeon_main", 0, 0, gfx::SnesColor(0x1111))
                  .ok());
  // Refuse before writing a file that would omit the pending palette edits.
  const auto save_status = manager->SaveRom();
  EXPECT_EQ(save_status.code(), absl::StatusCode::kFailedPrecondition);
  EXPECT_NE(
      std::string(save_status.message()).find("palette saving is disabled"),
      std::string::npos);
  ASSERT_TRUE(gfx::PaletteManager::Get().HasUnsavedChanges(first_game_data));

  manager->SwitchToSession(1);
  ASSERT_TRUE(manager->HasPendingUnsavedSessionAction());
  manager->ConfirmPendingUnsavedSessionActionSaveAndContinue();
  EXPECT_FALSE(manager->HasPendingUnsavedSessionAction());
  EXPECT_EQ(manager->GetCurrentSessionIndex(), 0u);
  EXPECT_EQ(manager->GetActiveSessionCount(), 2u);
  EXPECT_TRUE(gfx::PaletteManager::Get().HasUnsavedChanges(first_game_data));

  manager->CloseCurrentSession();
  ASSERT_TRUE(manager->HasPendingUnsavedSessionAction());
  manager->ConfirmPendingUnsavedSessionActionSaveAndContinue();
  EXPECT_EQ(manager->GetCurrentSessionIndex(), 0u);
  EXPECT_EQ(manager->GetActiveSessionCount(), 2u);
  EXPECT_TRUE(gfx::PaletteManager::Get().HasUnsavedChanges(first_game_data));

  manager->Quit();
  ASSERT_TRUE(manager->HasPendingUnsavedSessionAction());
  manager->ConfirmPendingUnsavedSessionActionSaveAndContinue();
  EXPECT_FALSE(manager->quit());
  EXPECT_EQ(manager->GetActiveSessionCount(), 2u);
  EXPECT_TRUE(gfx::PaletteManager::Get().HasUnsavedChanges(first_game_data));

  manager.reset();
  gfx::PaletteManager::Get().ResetForTesting();
}

TEST(EditorManagerWriteConflictTest,
     PalettePanelsRemainSessionOwnedAcrossSwitchAndCloseDraw) {
  ScopedImGuiContext imgui;
  gfx::PaletteManager::Get().ResetForTesting();

  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  const auto rom_a = CreateMinimalRomFile("yaze_palette_panels_a.sfc",
                                          "PALETTE PANELS A", 1024 * 1024);
  const auto rom_b = CreateMinimalRomFile("yaze_palette_panels_b.sfc",
                                          "PALETTE PANELS B", 1024 * 1024);
  ScopedFileCleanup cleanup_a{rom_a};
  ScopedFileCleanup cleanup_b{rom_b};

  ASSERT_OK(manager->OpenRomOrProject(rom_a.string()));
  ASSERT_OK(manager->EnsureEditorAssetsLoaded(EditorType::kPalette));
  auto* first_panel = dynamic_cast<DungeonMainPalettePanel*>(
      manager->window_manager().GetWindowContent(0, "palette.dungeon_main"));
  ASSERT_NE(first_panel, nullptr);

  ASSERT_OK(manager->OpenRomOrProject(rom_b.string()));
  ASSERT_OK(manager->EnsureEditorAssetsLoaded(EditorType::kPalette));
  auto* second_panel = dynamic_cast<DungeonMainPalettePanel*>(
      manager->window_manager().GetWindowContent(1, "palette.dungeon_main"));
  ASSERT_NE(second_panel, nullptr);
  EXPECT_NE(first_panel, second_panel);

  manager->SwitchToSession(0);
  ASSERT_EQ(manager->GetCurrentSessionIndex(), 0u);
  EXPECT_EQ(
      manager->window_manager().GetWindowContent(0, "palette.dungeon_main"),
      first_panel);

  manager->SwitchToSession(1);
  ASSERT_EQ(manager->GetCurrentSessionIndex(), 1u);
  manager->CloseCurrentSession();
  ASSERT_EQ(manager->GetActiveSessionCount(), 1u);
  ASSERT_EQ(manager->GetCurrentSessionIndex(), 0u);
  EXPECT_EQ(
      manager->window_manager().GetWindowContent(0, "palette.dungeon_main"),
      first_panel);

  DrawPalettePanelOnce(first_panel);

  manager.reset();
  gfx::PaletteManager::Get().ResetForTesting();
}

TEST(EditorManagerWriteConflictTest,
     ConfigureSessionKeepsPaletteEditorSaveActive) {
  ScopedImGuiContext imgui;
  gfx::PaletteManager::Get().ResetForTesting();

  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  const auto rom_path = CreateMinimalRomFile(
      "yaze_palette_dependency_rebind.sfc", "PALETTE REBIND", 1024 * 1024);
  ScopedFileCleanup cleanup{rom_path};

  ASSERT_OK(manager->OpenRomOrProject(rom_path.string()));
  ASSERT_OK(manager->EnsureEditorAssetsLoaded(EditorType::kPalette));
  auto* palette_editor =
      manager->GetCurrentEditorSet()->GetExistingEditor(EditorType::kPalette);
  auto* game_data = manager->GetCurrentGameData();
  auto* session = manager->session_coordinator()->GetActiveRomSession();
  ASSERT_NE(palette_editor, nullptr);
  ASSERT_NE(game_data, nullptr);
  ASSERT_NE(session, nullptr);
  ASSERT_EQ(palette_editor->game_data(), game_data);

  manager->ConfigureSession(session);

  EXPECT_EQ(palette_editor->game_data(), game_data);
  EXPECT_OK(palette_editor->Save());

  manager.reset();
  gfx::PaletteManager::Get().ResetForTesting();
}

TEST(EditorManagerWriteConflictTest,
     PalettePanelsSurviveCloseFirstThenOpenNewSession) {
  ScopedImGuiContext imgui;
  gfx::PaletteManager::Get().ResetForTesting();

  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  const auto rom_a = CreateMinimalRomFile("yaze_palette_close_first_a.sfc",
                                          "PALETTE CLOSE FIRST A", 1024 * 1024);
  const auto rom_b = CreateMinimalRomFile("yaze_palette_close_first_b.sfc",
                                          "PALETTE CLOSE FIRST B", 1024 * 1024);
  const auto rom_c = CreateMinimalRomFile("yaze_palette_close_first_c.sfc",
                                          "PALETTE CLOSE FIRST C", 1024 * 1024);
  ScopedFileCleanup cleanup_a{rom_a};
  ScopedFileCleanup cleanup_b{rom_b};
  ScopedFileCleanup cleanup_c{rom_c};

  ASSERT_OK(manager->OpenRomOrProject(rom_a.string()));
  ASSERT_OK(manager->EnsureEditorAssetsLoaded(EditorType::kPalette));
  ASSERT_NE(manager->window_manager().GetWindowContent(
                manager->GetCurrentSessionId(), "palette.dungeon_main"),
            nullptr);

  ASSERT_OK(manager->OpenRomOrProject(rom_b.string()));
  ASSERT_OK(manager->EnsureEditorAssetsLoaded(EditorType::kPalette));
  ASSERT_EQ(manager->GetCurrentSessionIndex(), 1u);
  ASSERT_EQ(manager->GetCurrentSessionId(), 1u);
  auto* second_panel = dynamic_cast<DungeonMainPalettePanel*>(
      manager->window_manager().GetWindowContent(1, "palette.dungeon_main"));
  ASSERT_NE(second_panel, nullptr);

  manager->RemoveSession(0);
  ASSERT_EQ(manager->GetActiveSessionCount(), 1u);
  ASSERT_EQ(manager->GetCurrentSessionIndex(), 0u);
  ASSERT_EQ(manager->GetCurrentSessionId(), 1u);
  EXPECT_EQ(manager->window_manager().GetActiveSessionId(), 1u);
  EXPECT_EQ(
      manager->window_manager().GetWindowContent(1, "palette.dungeon_main"),
      second_panel);
  EXPECT_EQ(
      manager->window_manager().GetWindowContent(0, "palette.dungeon_main"),
      nullptr);

  ASSERT_OK(manager->OpenRomOrProject(rom_c.string()));
  ASSERT_OK(manager->EnsureEditorAssetsLoaded(EditorType::kPalette));
  ASSERT_EQ(manager->GetCurrentSessionIndex(), 1u);
  ASSERT_EQ(manager->GetCurrentSessionId(), 2u);
  auto* third_panel = dynamic_cast<DungeonMainPalettePanel*>(
      manager->window_manager().GetWindowContent(2, "palette.dungeon_main"));
  ASSERT_NE(third_panel, nullptr);
  EXPECT_NE(third_panel, second_panel);
  EXPECT_EQ(
      manager->window_manager().GetWindowContent(1, "palette.dungeon_main"),
      second_panel);

  manager->SwitchToSession(0);
  ASSERT_EQ(manager->GetCurrentSessionId(), 1u);
  DrawPalettePanelOnce(second_panel);

  manager.reset();
  gfx::PaletteManager::Get().ResetForTesting();
}

TEST(EditorManagerWriteConflictTest,
     PalettePanelsSurviveCloseMiddleThenOpenNewSession) {
  ScopedImGuiContext imgui;
  gfx::PaletteManager::Get().ResetForTesting();

  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  const auto rom_a = CreateMinimalRomFile(
      "yaze_palette_close_middle_a.sfc", "PALETTE CLOSE MIDDLE A", 1024 * 1024);
  const auto rom_b = CreateMinimalRomFile(
      "yaze_palette_close_middle_b.sfc", "PALETTE CLOSE MIDDLE B", 1024 * 1024);
  const auto rom_c = CreateMinimalRomFile(
      "yaze_palette_close_middle_c.sfc", "PALETTE CLOSE MIDDLE C", 1024 * 1024);
  const auto rom_d = CreateMinimalRomFile(
      "yaze_palette_close_middle_d.sfc", "PALETTE CLOSE MIDDLE D", 1024 * 1024);
  ScopedFileCleanup cleanup_a{rom_a};
  ScopedFileCleanup cleanup_b{rom_b};
  ScopedFileCleanup cleanup_c{rom_c};
  ScopedFileCleanup cleanup_d{rom_d};

  ASSERT_OK(manager->OpenRomOrProject(rom_a.string()));
  ASSERT_OK(manager->EnsureEditorAssetsLoaded(EditorType::kPalette));
  auto* first_panel = dynamic_cast<DungeonMainPalettePanel*>(
      manager->window_manager().GetWindowContent(0, "palette.dungeon_main"));
  ASSERT_NE(first_panel, nullptr);

  ASSERT_OK(manager->OpenRomOrProject(rom_b.string()));
  ASSERT_OK(manager->EnsureEditorAssetsLoaded(EditorType::kPalette));
  ASSERT_NE(
      manager->window_manager().GetWindowContent(1, "palette.dungeon_main"),
      nullptr);

  ASSERT_OK(manager->OpenRomOrProject(rom_c.string()));
  ASSERT_OK(manager->EnsureEditorAssetsLoaded(EditorType::kPalette));
  auto* third_panel = dynamic_cast<DungeonMainPalettePanel*>(
      manager->window_manager().GetWindowContent(2, "palette.dungeon_main"));
  ASSERT_NE(third_panel, nullptr);
  ASSERT_EQ(manager->GetCurrentSessionIndex(), 2u);
  ASSERT_EQ(manager->GetCurrentSessionId(), 2u);

  manager->RemoveSession(1);
  ASSERT_EQ(manager->GetActiveSessionCount(), 2u);
  ASSERT_EQ(manager->GetCurrentSessionIndex(), 1u);
  ASSERT_EQ(manager->GetCurrentSessionId(), 2u);
  EXPECT_EQ(manager->window_manager().GetActiveSessionId(), 2u);
  EXPECT_EQ(
      manager->window_manager().GetWindowContent(0, "palette.dungeon_main"),
      first_panel);
  EXPECT_EQ(
      manager->window_manager().GetWindowContent(2, "palette.dungeon_main"),
      third_panel);
  EXPECT_EQ(
      manager->window_manager().GetWindowContent(1, "palette.dungeon_main"),
      nullptr);

  ASSERT_OK(manager->OpenRomOrProject(rom_d.string()));
  ASSERT_OK(manager->EnsureEditorAssetsLoaded(EditorType::kPalette));
  ASSERT_EQ(manager->GetCurrentSessionIndex(), 2u);
  ASSERT_EQ(manager->GetCurrentSessionId(), 3u);
  auto* fourth_panel = dynamic_cast<DungeonMainPalettePanel*>(
      manager->window_manager().GetWindowContent(3, "palette.dungeon_main"));
  ASSERT_NE(fourth_panel, nullptr);
  EXPECT_NE(fourth_panel, third_panel);
  EXPECT_EQ(
      manager->window_manager().GetWindowContent(2, "palette.dungeon_main"),
      third_panel);

  manager->SwitchToSession(1);
  ASSERT_EQ(manager->GetCurrentSessionId(), 2u);
  DrawPalettePanelOnce(third_panel);

  manager.reset();
  gfx::PaletteManager::Get().ResetForTesting();
}

TEST(EditorManagerWriteConflictTest,
     DirtyExternalConflictReloadGuardAndDiscardAndReload) {
  FeatureFlagsGuard guard;
  ProjectRuntimeGuard runtime_guard;
  ScopedImGuiContext imgui;

  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  const auto rom_path =
      CreateMinimalRomFile("yaze_dirty_discard_reload.sfc", "DISCARD RELOAD");
  const auto project_dir = MakeTempFilePath("yaze_dirty_discard_proj");
  ASSERT_TRUE(std::filesystem::create_directories(project_dir));
  const auto project_path =
      CreateProjectFile("discard_reload", "Discard Reload Test", rom_path,
                        project::WorkspaceSettings{}, project_dir);
  ScopedFileCleanup cleanup_rom{rom_path};
  ScopedFileCleanup cleanup_project{project_path};
  ScopedDirectoryCleanup cleanup_dir{project_dir};

  ASSERT_OK(manager->OpenRomOrProject(project_path.string()));
  DisableRomWritesForTest();
  ASSERT_NE(manager->GetCurrentProject(), nullptr);
  manager->GetCurrentProject()->workspace_settings.backup_on_save = false;
  manager->GetCurrentProject()->rom_metadata.expected_hash.clear();
  manager->SetAutoReloadCleanOnExternalChange(true);

  manager->PollExternalRomChangeForTest();
  ASSERT_FALSE(manager->external_rom_dirty_conflict_pending());

  Rom* rom = manager->GetCurrentRom();
  ASSERT_NE(rom, nullptr);
  const uint8_t original_disk_byte = rom->vector()[0x1234];
  const uint8_t dirty_byte = static_cast<uint8_t>(rom->vector()[0x1235] ^ 0x33);
  ASSERT_OK(rom->WriteByte(0x1235, dirty_byte));
  auto* session = static_cast<RomSession*>(
      manager->session_coordinator()->GetActiveRomSession());
  ASSERT_NE(session, nullptr);
  session->project_dirty = true;

  std::vector<uint8_t> updated_disk = ReadBytes(rom_path);
  updated_disk[0x1234] = static_cast<uint8_t>(original_disk_byte ^ 0x5A);
  {
    std::ofstream out(rom_path, std::ios::binary | std::ios::trunc);
    ASSERT_TRUE(out.is_open());
    out.write(reinterpret_cast<const char*>(updated_disk.data()),
              static_cast<std::streamsize>(updated_disk.size()));
    ASSERT_TRUE(out.good());
  }
  std::error_code ec;
  const auto bumped =
      std::filesystem::last_write_time(rom_path, ec) + std::chrono::seconds(5);
  std::filesystem::last_write_time(rom_path, bumped, ec);

  manager->PollExternalRomChangeForTest();
  EXPECT_TRUE(manager->external_rom_dirty_conflict_pending());
  EXPECT_EQ(manager->GetCurrentRom()->vector()[0x1234], original_disk_byte);
  EXPECT_EQ(manager->GetCurrentRom()->vector()[0x1235], dirty_byte);
  ASSERT_TRUE(manager->status_bar()->has_notification_for_test());
  EXPECT_THAT(manager->status_bar()->notification_for_test(),
              ::testing::HasSubstr("New agent revision on disk"));

  // Standalone ReloadProjectRom() still refuses while dirty edits exist.
  const auto blocked_reload = manager->ReloadProjectRom();
  EXPECT_EQ(blocked_reload.code(), absl::StatusCode::kFailedPrecondition);

  // Show diff populates byte differences without discarding edits.
  ASSERT_OK(manager->ShowExternalRomDiff());
  EXPECT_TRUE(manager->external_rom_diff_visible());

  // Explicit discard-and-reload replaces session ROM with disk bytes cleanly.
  ASSERT_OK(manager->DiscardAndReloadExternalRomNow());
  Rom* reloaded_rom = manager->GetCurrentRom();
  ASSERT_NE(reloaded_rom, nullptr);
  EXPECT_EQ(reloaded_rom->vector()[0x1234], updated_disk[0x1234]);
  EXPECT_EQ(reloaded_rom->vector()[0x1235], updated_disk[0x1235]);
  EXPECT_FALSE(reloaded_rom->dirty());
  EXPECT_FALSE(manager->external_rom_dirty_conflict_pending());
  EXPECT_FALSE(manager->external_rom_diff_visible());
  EXPECT_FALSE(manager->status_bar()->has_notification_for_test());
  EXPECT_FALSE(
      manager->session_coordinator()->GetActiveRomSession()->project_dirty);
}

TEST(EditorManagerWriteConflictTest,
     KeepExternalRomEditsSuppressesReloadAndPromptsOnceOnSave) {
  FeatureFlagsGuard guard;
  ProjectRuntimeGuard runtime_guard;
  ScopedImGuiContext imgui;

  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  const auto rom_path =
      CreateMinimalRomFile("yaze_keep_prompt_once.sfc", "KEEP PROMPT ONCE");
  const auto project_dir = MakeTempFilePath("yaze_keep_prompt_proj");
  ASSERT_TRUE(std::filesystem::create_directories(project_dir));
  const auto project_path =
      CreateProjectFile("keep_prompt", "Keep Prompt Test", rom_path,
                        project::WorkspaceSettings{}, project_dir);
  ScopedFileCleanup cleanup_rom{rom_path};
  ScopedFileCleanup cleanup_project{project_path};
  ScopedDirectoryCleanup cleanup_dir{project_dir};

  ASSERT_OK(manager->OpenRomOrProject(project_path.string()));
  DisableRomWritesForTest();
  ASSERT_NE(manager->GetCurrentProject(), nullptr);
  manager->GetCurrentProject()->workspace_settings.backup_on_save = false;
  manager->GetCurrentProject()->rom_metadata.expected_hash.clear();
  manager->SetAutoReloadCleanOnExternalChange(true);

  manager->PollExternalRomChangeForTest();

  Rom* rom = manager->GetCurrentRom();
  ASSERT_NE(rom, nullptr);
  const uint8_t dirty_byte = static_cast<uint8_t>(rom->vector()[0x1235] ^ 0x44);
  ASSERT_OK(rom->WriteByte(0x1235, dirty_byte));

  std::vector<uint8_t> updated_disk = ReadBytes(rom_path);
  updated_disk[0x1234] ^= 0x5A;
  {
    std::ofstream out(rom_path, std::ios::binary | std::ios::trunc);
    ASSERT_TRUE(out.is_open());
    out.write(reinterpret_cast<const char*>(updated_disk.data()),
              static_cast<std::streamsize>(updated_disk.size()));
    ASSERT_TRUE(out.good());
  }
  std::error_code ec;
  const auto bumped =
      std::filesystem::last_write_time(rom_path, ec) + std::chrono::seconds(5);
  std::filesystem::last_write_time(rom_path, bumped, ec);

  manager->PollExternalRomChangeForTest();
  ASSERT_TRUE(manager->external_rom_dirty_conflict_pending());

  manager->KeepExternalRomEdits();
  EXPECT_FALSE(manager->external_rom_dirty_conflict_pending());
  EXPECT_TRUE(manager->kept_external_rom_overwrite_prompt_pending());
  EXPECT_FALSE(manager->status_bar()->has_notification_for_test());

  // Suppressed disk revision stays quiet on subsequent polls.
  manager->PollExternalRomChangeForTest();
  EXPECT_FALSE(manager->external_rom_dirty_conflict_pending());

  // Saving after Keep prompts once before overwriting the newer disk revision.
  const auto blocked_save = manager->SaveRom();
  EXPECT_EQ(blocked_save.code(), absl::StatusCode::kCancelled);
  EXPECT_TRUE(manager->pending_external_rom_save_overwrite_confirm());
  EXPECT_EQ(ReadByteAt(rom_path, 0x1235), updated_disk[0x1235]);

  manager->ConfirmOverwriteExternalRomSave();
  EXPECT_FALSE(manager->pending_external_rom_save_overwrite_confirm());
  ASSERT_OK(manager->SaveRom());
  EXPECT_EQ(ReadByteAt(rom_path, 0x1235), dirty_byte);
  EXPECT_FALSE(manager->kept_external_rom_overwrite_prompt_pending());

  // Subsequent local edits save without re-prompting once acknowledged.
  const uint8_t next_dirty_byte =
      static_cast<uint8_t>(rom->vector()[0x1236] ^ 0x22);
  ASSERT_OK(manager->GetCurrentRom()->WriteByte(0x1236, next_dirty_byte));
  ASSERT_OK(manager->SaveRom());
  EXPECT_EQ(ReadByteAt(rom_path, 0x1236), next_dirty_byte);
}

}  // namespace
}  // namespace yaze::editor
