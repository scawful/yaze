#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>

#include "absl/cleanup/cleanup.h"
#include "absl/status/status.h"
#include "absl/strings/str_format.h"
#include "app/editor/agent/review_board.h"
#include "app/editor/agent/ui/review_boards/review_boards_view.h"
#include "app/editor/core/content_registry.h"
#include "app/editor/dungeon/dungeon_editor_v2.h"
#include "app/editor/dungeon/dungeon_project_labels.h"
#include "app/editor/editor_manager.h"
#include "app/editor/graphics/graphics_editor.h"
#include "app/editor/message/message_editor.h"
#include "app/editor/overworld/overworld_editor.h"
#include "app/editor/shell/dialogs/rom_load_options_dialog.h"
#include "app/editor/shell/feedback/toast_manager.h"
#include "app/editor/shell/windows/project_management_panel.h"
#include "app/editor/shell/windows/proposal_inbox_panel.h"
#include "app/editor/sprite/sprite_editor.h"
#include "app/editor/system/session/project_build_workflow.h"
#include "app/gfx/backend/null_renderer.h"
#include "app/gfx/resource/arena.h"
#include "app/gfx/util/palette_manager.h"
#include "app/gui/core/icons.h"
#include "core/features.h"
#include "core/native_save_receipt.h"
#include "core/palette_catalog.h"
#include "core/project.h"
#include "core/proposal_workspace.h"
#include "core/source_artifact_publisher.h"
#include "editor_test_support.h"
#include "project_management_panel_test_peer.h"
#include "rom/rom.h"
#include "test_utils.h"
#include "testing.h"
#include "unit/zelda3/gfx_sheet_test_rom.h"
#include "util/file_util.h"
#include "util/i18n/tr.h"
#include "util/indexed_png.h"
#include "util/platform_paths.h"
#include "util/rom_hash.h"
#include "zelda3/dungeon/custom_object.h"
#include "zelda3/overworld/overworld_version_helper.h"
#include "zelda3/resource_labels.h"

#include "imgui/imgui.h"
#include "imgui/imgui_internal.h"
#include "nlohmann/json.hpp"

namespace yaze::editor {

namespace {
// The Proposal Inbox reads the planning board when one answers on localhost.
// Keep these tests on the local queue; the board tests set their own URL.
void SetPlanningBoardUrl(const char* value) {
#ifdef _WIN32
  _putenv_s("YAZE_PLANNING_BOARD_URL", value);
#else
  setenv("YAZE_PLANNING_BOARD_URL", value, 1);
#endif
}
const bool kPlanningBoardOff = (SetPlanningBoardUrl("off"), true);
}  // namespace

struct ProposalInboxPanelTestPeer {
  using Action = ProposalInboxPanel::Action;
  static absl::Status Act(ProposalInboxPanel& panel,
                          core::ProposalQueueEntry entry, Action action) {
    panel.RunAction(entry, action);
    return panel.action_error_.empty()
               ? absl::OkStatus()
               : absl::FailedPreconditionError(panel.action_error_);
  }
  static bool InHistory(const ProposalInboxPanel& panel) {
    return panel.history_;
  }
  static bool Selected(const ProposalInboxPanel& panel,
                       const core::ProposalQueueEntry& row) {
    return panel.selected_id_ == row.id && panel.selected_kind_ == row.kind;
  }
  static void ExpirePoll(ProposalInboxPanel& panel) { panel.next_check_ = {}; }
  static const std::string& ActionError(const ProposalInboxPanel& panel) {
    return panel.action_error_;
  }
  static bool BoardRefreshRequested(const ProposalInboxPanel& panel) {
    return panel.board_refresh_requested_;
  }
  static int FirstBoardQuestionCount(const ProposalInboxPanel& panel) {
    return panel.board_ && !panel.board_->items.empty()
               ? panel.board_->items.front().question_count
               : -1;
  }
};
namespace {

#ifdef _WIN32
std::string WinCopyRomCommand(const std::filesystem::path& source,
                              const std::filesystem::path& output) {
  return "cmd /c copy /Y \"" + source.string() + "\" \"" + output.string() +
         "\" >nul";
}

std::string WinCaptureProjectOutputCommand(
    const std::filesystem::path& capture_path) {
  const auto script = capture_path.parent_path() / "capture-output.ps1";
  std::string quoted_name;
  for (char character : capture_path.filename().string()) {
    quoted_name += character;
    if (character == '\'')
      quoted_name += '\'';
  }
  std::ofstream out(script);
  out << "[IO.File]::WriteAllText((Join-Path $PSScriptRoot '" << quoted_name
      << "'), $env:YAZE_PROJECT_OUTPUT)\n";
  out.close();
  EXPECT_FALSE(out.fail());
  return "powershell.exe -NoLogo -NoProfile -NonInteractive "
         "-ExecutionPolicy Bypass -File \"" +
         script.string() + "\"";
}

#endif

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
    }
  }
};

struct ScopedTempDir {
  std::filesystem::path path;
  bool retain_on_success = false;
  explicit ScopedTempDir(std::filesystem::path p) : path(std::move(p)) {
    std::filesystem::create_directories(path);
  }
  ~ScopedTempDir() {
    if (retain_on_success && !::testing::Test::HasFailure() &&
        !::testing::Test::IsSkipped()) {
      ::testing::Test::RecordProperty("lyra_authoring_retained_root",
                                      path.string());
      return;
    }
    std::error_code ec;
    std::filesystem::remove_all(path, ec);
  }
};

std::filesystem::path MakeTempDir(const std::string& stem) {
  const auto nonce = static_cast<uint64_t>(
      std::chrono::high_resolution_clock::now().time_since_epoch().count());
  return std::filesystem::temp_directory_path() /
         (stem + "_" + std::to_string(nonce));
}

void WriteRomFile(const std::filesystem::path& path,
                  const std::string& title = "YAZE TEST ROM") {
  std::vector<uint8_t> rom_data(512 * 1024, 0x00);
  for (size_t i = 0; i < title.size() && (0x7FC0 + i) < rom_data.size(); ++i) {
    rom_data[0x7FC0 + i] = static_cast<uint8_t>(title[i]);
  }

  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  ASSERT_TRUE(out.is_open());
  out.write(reinterpret_cast<const char*>(rom_data.data()),
            static_cast<std::streamsize>(rom_data.size()));
  ASSERT_TRUE(out.good());
}

std::string CopyCommand(const std::filesystem::path& source,
                        const std::filesystem::path& output) {
#ifdef _WIN32
  return "cmd /c copy /Y \"" + source.string() + "\" \"" + output.string() +
         "\" >nul";
#else
  return "cp \"" + source.string() + "\" \"" + output.string() + "\"";
#endif
}

absl::Status SaveProjectFixture(project::YazeProject& project) {
  if (project.metadata.project_id.empty()) {
    project.metadata.project_id =
        "fixture_" + std::to_string(std::hash<std::string>{}(project.filepath));
  }
  return project.Save();
}

std::string ReadFile(const std::filesystem::path& path) {
  std::ifstream in(path);
  EXPECT_TRUE(in.is_open());
  return std::string((std::istreambuf_iterator<char>(in)),
                     std::istreambuf_iterator<char>());
}

std::string LoadedLoRomSha256(EditorManager& manager, size_t rom_size) {
  std::string bytes(rom_size, '\0');
  auto& memory = manager.emulator().snes().memory();
  for (size_t offset = 0; offset < bytes.size(); ++offset) {
    bytes[offset] = static_cast<char>(
        memory.cart_read(static_cast<uint8_t>(offset / 0x8000),
                         static_cast<uint16_t>(0x8000 | (offset & 0x7fff))));
  }
  return core::ComputeSourceArtifactSha256(bytes);
}

std::string ProjectFileContents(const std::string& name,
                                const std::filesystem::path& rom_path) {
  return "[project]\nname=" + name + "\n\n" +
         "[files]\nrom_filename=" + rom_path.string() + "\n" +
         "rom_backup_folder=backups\n" +
         "code_folder=\nassets_folder=\npatches_folder=\n" +
         "labels_filename=labels.txt\n" +
         "symbols_filename=symbols.txt\noutput_folder=build\n\n" +
         "[workspace]\nautosave_enabled=false\n" +
         "autosave_interval_secs=300\nbackup_on_save=false\n";
}

void WriteProjectFile(const std::filesystem::path& path,
                      const std::string& name,
                      const std::filesystem::path& rom_path) {
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  ASSERT_TRUE(out.is_open());
  out << ProjectFileContents(name, rom_path);
  ASSERT_TRUE(out.good());
}

ProjectFileEditorState MakeModifiedProjectDraft(ProjectFileEditor* editor,
                                                project::YazeProject* project,
                                                const std::string& contents) {
  ProjectFileEditorState state = editor->CaptureState();
  state.text = contents;
  state.initialized = true;
  state.modified = true;
  state.active = true;
  editor->RestoreState(state, project);
  return state;
}

class LyraActionCallbackEditor : public Editor {
 public:
  explicit LyraActionCallbackEditor(std::function<absl::Status()> callback)
      : callback_(std::move(callback)) {
    type_ = EditorType::kDungeon;
    active_ = true;
  }
  void Initialize() override {}
  absl::Status Load() override { return absl::OkStatus(); }
  absl::Status Save() override { return absl::OkStatus(); }
  absl::Status Update() override { return callback_(); }
  absl::Status Cut() override { return absl::OkStatus(); }
  absl::Status Copy() override { return absl::OkStatus(); }
  absl::Status Paste() override { return absl::OkStatus(); }
  absl::Status Undo() override { return absl::OkStatus(); }
  absl::Status Redo() override { return absl::OkStatus(); }
  absl::Status Find() override { return absl::OkStatus(); }

 private:
  std::function<absl::Status()> callback_;
};

TEST(EditorManagerProjectActionsTest,
     LyraTerrainActionsRequireSavedProjectAndLoadedRom) {
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);
  ScopedTempDir directory(MakeTempDir("yaze_lyra_project_gate"));
  const auto rom_path = directory.path / "game.sfc";
  const auto project_path = directory.path / "game.yaze";
  const auto source_path = directory.path / "terrain.json";
  auto expect_refused = [&](const char* reason) {
    const auto create = manager->CreateLyraTerrain();
    EXPECT_TRUE(absl::IsFailedPrecondition(create)) << create;
    EXPECT_NE(create.message().find(reason), absl::string_view::npos) << create;
    const auto open = manager->OpenLyraTerrainFromPath(source_path.string());
    EXPECT_TRUE(absl::IsFailedPrecondition(open)) << open;
    EXPECT_NE(open.message().find(reason), absl::string_view::npos) << open;
    EXPECT_TRUE(manager->GetCurrentProject()->lyra_terrain_file.empty());
    EXPECT_FALSE(manager->IsCurrentProjectDirty());
    EXPECT_FALSE(std::filesystem::exists(source_path));
  };

  ASSERT_OK(manager->OpenLyraTerrainFromPath(""));
  expect_refused("Save a Yaze project");

  WriteRomFile(rom_path);
  ASSERT_OK(manager->OpenRomOrProject(rom_path.string()));
  ASSERT_FALSE(manager->GetCurrentProject()->project_opened());
  expect_refused("Save a Yaze project");
  EXPECT_FALSE(manager->GetCurrentRom()->dirty());
  manager->CloseRom();

  WriteProjectFile(project_path, "Saved Project", rom_path);
  ASSERT_OK(manager->OpenRomOrProject(project_path.string()));
  ASSERT_TRUE(manager->GetCurrentProject()->project_opened());
  manager->GetCurrentRom()->Close();
  ASSERT_FALSE(manager->GetCurrentRom()->is_loaded());
  expect_refused("Load the project's ROM");
}

TEST(EditorManagerProjectActionsTest,
     CancelLyraTerrainOpenPreservesDirtyProjectReference) {
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);
  ScopedTempDir directory(MakeTempDir("yaze_lyra_open_cancel"));
  const auto rom_path = directory.path / "game.sfc";
  const auto project_path = directory.path / "game.yaze";
  WriteRomFile(rom_path);
  WriteProjectFile(project_path, "Cancel Project", rom_path);
  ASSERT_OK(manager->OpenRomOrProject(project_path.string()));
  const auto descriptor_before = ReadFile(project_path);
  const auto session_id = manager->GetCurrentSessionId();
  const auto reference = (directory.path / "pending.json").string();
  manager->GetCurrentProject()->lyra_terrain_file = reference;
  manager->MarkCurrentProjectDirty();

  ASSERT_OK(manager->OpenLyraTerrainFromPath(""));
  EXPECT_EQ(manager->GetCurrentSessionId(), session_id);
  EXPECT_EQ(manager->GetCurrentProject()->lyra_terrain_file, reference);
  EXPECT_TRUE(manager->IsCurrentProjectDirty());
  EXPECT_FALSE(manager->GetCurrentRom()->dirty());
  EXPECT_EQ(ReadFile(project_path), descriptor_before);
}

TEST(EditorManagerProjectActionsTest,
     FailedLyraTerrainOpenPreservesProjectReferenceAndDirtyState) {
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);
  ScopedTempDir directory(MakeTempDir("yaze_lyra_open_failure"));
  const auto rom_path = directory.path / "game.sfc";
  const auto project_path = directory.path / "game.yaze";
  WriteRomFile(rom_path);
  WriteProjectFile(project_path, "Failed Open Project", rom_path);
  ASSERT_OK(manager->OpenRomOrProject(project_path.string()));
  const auto descriptor_before = ReadFile(project_path);
  const auto reference = (directory.path / "original.json").string();
  manager->GetCurrentProject()->lyra_terrain_file = reference;
  // Invalid-extension validation needs no native assets. Mark the synthetic
  // session ready so this test reaches the manager's real failure propagation.
  auto* session = manager->session_coordinator()->GetActiveRomSession();
  ASSERT_NE(session, nullptr);
  session->game_data_loaded = true;
  session->editor_initialized[EditorTypeIndex(EditorType::kOverworld)] = true;
  session->editor_assets_loaded[EditorTypeIndex(EditorType::kOverworld)] = true;

  for (bool dirty : {false, true}) {
    SCOPED_TRACE(dirty);
    if (dirty)
      manager->MarkCurrentProjectDirty();
    const auto failed = manager->OpenLyraTerrainFromPath(
        (directory.path / "invalid.txt").string());
    EXPECT_TRUE(absl::IsInvalidArgument(failed)) << failed;
    EXPECT_EQ(manager->GetCurrentProject()->lyra_terrain_file, reference);
    EXPECT_EQ(manager->IsCurrentProjectDirty(), dirty);
    EXPECT_FALSE(manager->GetCurrentRom()->dirty());
    EXPECT_EQ(ReadFile(project_path), descriptor_before);
  }
}

TEST(EditorManagerProjectActionsTest,
     TransientSessionCannotCreateOrOpenAnotherOwnersLyraTerrain) {
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);
  ScopedTempDir directory(MakeTempDir("yaze_lyra_transient_owner"));
  const auto rom_a = directory.path / "a.sfc";
  const auto rom_b = directory.path / "b.sfc";
  const auto project_a = directory.path / "a.yaze";
  const auto project_b = directory.path / "b.yaze";
  const auto source = directory.path / "terrain.json";
  WriteRomFile(rom_a, "LYRA OWNER A");
  WriteRomFile(rom_b, "LYRA OWNER B");
  WriteProjectFile(project_a, "Owner A", rom_a);
  WriteProjectFile(project_b, "Owner B", rom_b);
  ASSERT_OK(manager->OpenRomOrProject(project_a.string()));
  ASSERT_OK(manager->OpenRomOrProject(project_b.string()));
  manager->SwitchToSession(0);
  auto* session_a =
      static_cast<RomSession*>(manager->session_coordinator()->GetSession(0));
  auto* session_b =
      static_cast<RomSession*>(manager->session_coordinator()->GetSession(1));
  ASSERT_NE(session_a, nullptr);
  ASSERT_NE(session_b, nullptr);
  ASSERT_TRUE(
      manager->IsCurrentProjectContextOwnedBySession(session_a->session_id()));
  const auto descriptor_a = ReadFile(project_a);
  const auto descriptor_b = ReadFile(project_b);
  absl::Status create = absl::UnknownError("callback did not run");
  absl::Status open = absl::UnknownError("callback did not run");
  LyraActionCallbackEditor callback([&]() {
    EXPECT_EQ(manager->GetCurrentSessionId(), session_b->session_id());
    EXPECT_FALSE(manager->IsCurrentProjectContextOwnedBySession(
        session_b->session_id()));
    create = manager->CreateLyraTerrain();
    open = manager->OpenLyraTerrainFromPath(source.string());
    return absl::OkStatus();
  });
  session_b->editors.active_editors_.push_back(&callback);
  absl::Cleanup remove_callback = [&]() {
    auto& editors = session_b->editors.active_editors_;
    editors.erase(std::remove(editors.begin(), editors.end(), &callback),
                  editors.end());
  };
  auto& io = ImGui::GetIO();
  io.DisplaySize = ImVec2(1280.0f, 720.0f);
  io.DeltaTime = 1.0f / 60.0f;
  ImGui::NewFrame();
  manager->session_coordinator()->UpdateSessions();
  ImGui::EndFrame();

  EXPECT_TRUE(absl::IsFailedPrecondition(create)) << create;
  EXPECT_TRUE(absl::IsFailedPrecondition(open)) << open;
  EXPECT_NE(create.message().find("project session"), absl::string_view::npos)
      << create;
  EXPECT_NE(open.message().find("project session"), absl::string_view::npos)
      << open;
  EXPECT_EQ(manager->GetCurrentSessionId(), session_a->session_id());
  EXPECT_TRUE(manager->GetCurrentProject()->lyra_terrain_file.empty());
  ASSERT_TRUE(session_b->project_context.has_value());
  EXPECT_TRUE(session_b->project_context->lyra_terrain_file.empty());
  EXPECT_FALSE(session_a->project_dirty);
  EXPECT_FALSE(session_b->project_dirty);
  EXPECT_FALSE(session_a->rom.dirty());
  EXPECT_FALSE(session_b->rom.dirty());
  EXPECT_EQ(ReadFile(project_a), descriptor_a);
  EXPECT_EQ(ReadFile(project_b), descriptor_b);
  EXPECT_FALSE(std::filesystem::exists(source));
}

TEST(EditorManagerProjectActionsTest,
     NormalSavePersistsProjectWorkAndRetainsExplicitRomWritePolicy) {
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);
  ScopedTempDir directory(MakeTempDir("yaze_normal_project_save"));
  const auto rom = directory.path / "private.sfc";
  const auto descriptor = directory.path / "private.yaze";
  WriteRomFile(rom);
  WriteProjectFile(descriptor, "Read-only ROM project", rom);
  project::YazeProject project;
  ASSERT_OK(project.Open(descriptor.string()));
  project.rom_metadata.write_policy = project::RomWritePolicy::kReadOnly;
  ASSERT_OK(project.Save());
  const auto rom_before = ReadFile(rom);
  ASSERT_OK(manager->OpenRomOrProject(descriptor.string()));
  const auto descriptor_before = ReadFile(descriptor);
  ASSERT_OK(manager->SaveCurrentSession());
  EXPECT_EQ(ReadFile(descriptor), descriptor_before);
  manager->GetCurrentProject()->metadata.author = "Project edit";
  manager->MarkCurrentProjectDirty();
  ASSERT_OK(manager->SaveCurrentSession());
  EXPECT_FALSE(manager->IsCurrentProjectDirty());
  ASSERT_OK(project.Open(descriptor.string()));
  EXPECT_EQ(project.metadata.author, "Project edit");
  EXPECT_EQ(manager->SaveRom().code(), absl::StatusCode::kPermissionDenied);
  EXPECT_EQ(ReadFile(rom), rom_before);
}

TEST(EditorManagerProjectActionsTest,
     NormalSaveRefusesUnpublishedMessageSourceWithoutWritingRom) {
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  const auto initial_flags = core::FeatureFlags::get();
  absl::Cleanup cleanup = [&]() {
    gfx::Arena::Get().ClearTextureQueue();
    manager.reset();
    gfx::PaletteManager::Get().ResetForTesting();
    gfx::Arena::Get().ClearTextureQueue();
    core::FeatureFlags::get() = initial_flags;
  };
  test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);
  ScopedTempDir directory(MakeTempDir("yaze_normal_message_source_save"));
  const auto rom = directory.path / "private.sfc";
  const auto descriptor = directory.path / "private.yaze";
  const auto canonical = directory.path / "messages.json";
  WriteRomFile(rom);
  WriteProjectFile(descriptor, "Message source project", rom);
  std::ofstream(canonical)
      << R"json({"format":"yaze-message-bundle","version":1,
    "counts":{"vanilla":0,"expanded":1},
    "messages":[{"id":0,"bank":"expanded","text":"Alpha"}]})json";
  std::ofstream(directory.path / "hack_manifest.json") << R"json({
    "manifest_version":3,"hack_name":"Oracle of Secrets",
    "messages":{"data_start":"0x2F8026","data_end":"0x2F80FF",
      "vanilla_count":1,
      "expanded_range":{"first":"0x18D","last":"0x18D","count":1},
      "source":{"format":"yaze-message-bundle","version":1,
        "canonical_bundle_path":"messages.json",
        "generated_asm_include_path":"expanded_messages.asm"}}})json";
  project::YazeProject project;
  ASSERT_OK(project.Open(descriptor.string()));
  project.rom_metadata.write_policy = project::RomWritePolicy::kBlock;
  ASSERT_OK(project.Save());
  ASSERT_OK(manager->OpenRomOrProject(descriptor.string()));
  auto* message = manager->GetCurrentEditorSet()->GetEditorAs<MessageEditor>(
      EditorType::kMessage);
  ASSERT_NE(message, nullptr);
  ASSERT_OK(message->LoadCanonicalExpandedSource());
  ASSERT_TRUE(message->OpenMessageById(0x18D));
  EXPECT_FALSE(message->HasUnpublishedMessageSourceChanges());
  ASSERT_OK(manager->SaveCurrentSession());

  const auto descriptor_before = ReadFile(descriptor);
  const auto source_before = ReadFile(canonical);
  const auto rom_before = ReadFile(rom);
  message->UpdateCurrentMessageFromText("Alphb");
  ASSERT_TRUE(message->HasUnpublishedMessageSourceChanges());
  ASSERT_FALSE(manager->GetCurrentRom()->dirty());
  manager->GetCurrentProject()->metadata.author = "Pending project edit";
  manager->MarkCurrentProjectDirty();
  const auto status = manager->SaveCurrentSession();

  EXPECT_EQ(status.code(), absl::StatusCode::kFailedPrecondition);
  EXPECT_NE(std::string(status.message()).find("Preview and Publish"),
            std::string::npos);
  auto* save_shortcut = manager->shortcut_manager()->FindShortcut("Save");
  ASSERT_NE(save_shortcut, nullptr);
  ASSERT_TRUE(save_shortcut->callback);
  save_shortcut->callback();
  const auto& notifications = manager->toast_manager()->GetHistory();
  ASSERT_FALSE(notifications.empty());
  EXPECT_EQ(notifications.front().type, ToastType::kError);
  EXPECT_NE(notifications.front().message.find("Preview and Publish"),
            std::string::npos);
  EXPECT_TRUE(message->HasUnpublishedMessageSourceChanges());
  EXPECT_TRUE(manager->IsCurrentProjectDirty());
  EXPECT_FALSE(manager->GetCurrentRom()->dirty());
  EXPECT_EQ(ReadFile(descriptor), descriptor_before);
  EXPECT_EQ(ReadFile(canonical), source_before);
  EXPECT_EQ(ReadFile(rom), rom_before);
  EXPECT_FALSE(
      std::filesystem::exists(directory.path / "expanded_messages.asm"));
}

TEST(EditorManagerProjectActionsTest,
     NativeOracleProjectSaveAsReopensWithoutLegacySidecar) {
  const auto immutable_rom =
      test::TestRomManager::GetRomPath(test::RomRole::kExpanded);
  if (immutable_rom.empty() || !std::filesystem::exists(immutable_rom)) {
    GTEST_SKIP() << test::TestRomManager::GetRomRoleHint(
        test::RomRole::kExpanded);
  }
  Rom input;
  ASSERT_OK(input.LoadFromFile(immutable_rom));
  const auto layout = input.InspectLyraLayout();
  if (!rom::IsNativeSpecialOverworldLayout(layout)) {
    GTEST_SKIP() << "Bind the expanded ROM role to a complete native ROM";
  }
  ASSERT_EQ(layout.capacity, 192);
  const auto immutable_bytes = ReadFile(immutable_rom);
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  ScopedTempDir directory(MakeTempDir("yaze_native_oracle_save_as"));
  const auto source = directory.path / "source.sfc";
  const auto original = directory.path / "original.yaze";
  const auto destination = directory.path / "relocated" / "saved-as.yaze";
  const auto collision =
      directory.path / "Data" / "dungeons" / "custom_collision.json";
  const auto manifest = directory.path / "hack_manifest.json";
  std::filesystem::create_directories(destination.parent_path());
  std::filesystem::create_directories(collision.parent_path());
  std::ofstream(collision) << R"json({"version":1,"rooms":[]})json";
  std::filesystem::copy_file(immutable_rom, source);
  WriteProjectFile(original, "Native Oracle Save As", source);
  std::ofstream(manifest)
      << R"json({"manifest_version":2,"hack_name":"Oracle of Secrets"})json";
  std::ofstream(directory.path / "labels.txt") << "; fixture labels\n";
  std::ofstream(directory.path / "symbols.txt") << "; fixture symbols\n";
  project::YazeProject project;
  ASSERT_OK(project.Open(original.string()));
  project.hack_manifest_file = manifest.string();
  project.custom_collision_json = "Data/dungeons/custom_collision.json";
  project.feature_flags.overworld.kLoadCustomOverworld = true;
  project.rom_metadata.write_policy = project::RomWritePolicy::kBlock;
  project.rom_metadata.expected_hash =
      util::ComputeFileSha1Hex(source.string());
  ASSERT_OK(SaveProjectFixture(project));
  const auto original_descriptor = ReadFile(original);
  const auto original_rom = ReadFile(source);
  const auto original_collision = ReadFile(collision);
  const auto flags = core::FeatureFlags::get();
  std::unique_ptr<EditorManager> manager;
  absl::Cleanup cleanup = [&] {
    gfx::Arena::Get().ClearTextureQueue();
    manager.reset();
    gfx::PaletteManager::Get().ResetForTesting();
    gfx::Arena::Get().ClearTextureQueue();
    core::FeatureFlags::get() = flags;
  };
  auto open = [&](const std::filesystem::path& descriptor) {
    gfx::Arena::Get().ClearTextureQueue();
    manager.reset();
    gfx::PaletteManager::Get().ResetForTesting();
    gfx::Arena::Get().ClearTextureQueue();
    manager = std::make_unique<EditorManager>();
    test::InitializeWithIsolatedSettings(*manager, renderer.get());
    manager->SetAssetLoadMode(AssetLoadMode::kLazy);
    ASSERT_OK(manager->OpenRomOrProject(descriptor.string()));
    ASSERT_OK(manager->EnsureEditorAssetsLoaded(EditorType::kOverworld));
  };
  ASSERT_NO_FATAL_FAILURE(open(original));
  ASSERT_TRUE(manager->GetCurrentProject()->IsOracleCompatible());
  ASSERT_TRUE(manager->GetCurrentProject()->lyra_terrain_file.empty());
  auto* overworld =
      manager->GetCurrentEditorSet()->GetEditorAs<OverworldEditor>(
          EditorType::kOverworld);
  ASSERT_NE(overworld, nullptr);
  ASSERT_FALSE(overworld->lyra_canvas_.loaded());
  ASSERT_OK(overworld->lyra_canvas_status_);
  ASSERT_TRUE(rom::IsNativeSpecialOverworldLayout(
      manager->GetCurrentRom()->InspectLyraLayout()));
  manager->ShowProjectFileEditor();
  manager->GetCurrentProject()->name = "Native Oracle Saved As";
  manager->MarkCurrentProjectDirty();
  ASSERT_OK(manager->SaveProjectAs(destination.string()));
  EXPECT_FALSE(manager->IsCurrentProjectDirty());
  EXPECT_EQ(manager->GetCurrentProject()->filepath, destination.string());
  EXPECT_EQ(manager->project_file_editor()->filepath(), destination.string());
  EXPECT_EQ(ReadFile(original), original_descriptor);
  EXPECT_EQ(ReadFile(source), original_rom);
  EXPECT_EQ(ReadFile(collision), original_collision);
  EXPECT_FALSE(std::filesystem::exists(destination.parent_path() /
                                       "saved-as.lyra-terrain.json"));
  const auto receipt = nlohmann::json::parse(
      ReadFile(destination.string() + ".native-save.json"));
  EXPECT_EQ(receipt.at("operation"), "save_as");
  EXPECT_TRUE(receipt.at("bindings_complete")) << receipt.dump(2);
  EXPECT_TRUE(receipt.at("binding_errors").empty()) << receipt.dump(2);
  project::YazeProject reopened;
  ASSERT_OK(reopened.Open(destination.string()));
  EXPECT_TRUE(reopened.IsOracleCompatible());
  EXPECT_TRUE(reopened.lyra_terrain_file.empty());
  EXPECT_EQ(reopened.rom_metadata.expected_hash,
            project.rom_metadata.expected_hash);
  EXPECT_EQ(reopened.rom_metadata.write_policy,
            project::RomWritePolicy::kBlock);
  EXPECT_TRUE(SessionCoordinator::PathsReferToSameBackingFile(
      reopened.GetAbsolutePath(reopened.rom_filename), source.string()));
  EXPECT_TRUE(SessionCoordinator::PathsReferToSameBackingFile(
      reopened.GetAbsolutePath(reopened.custom_collision_json),
      collision.string()));
  ASSERT_NO_FATAL_FAILURE(open(destination));
  EXPECT_EQ(manager->GetCurrentProject()->name, "Native Oracle Saved As");
  EXPECT_EQ(manager->GetCurrentProject()->filepath, destination.string());
  EXPECT_TRUE(manager->GetCurrentProject()->lyra_terrain_file.empty());
  EXPECT_EQ(manager->GetCurrentRom()->InspectLyraLayout().capacity, 192);
  EXPECT_EQ(ReadFile(original), original_descriptor);
  EXPECT_EQ(ReadFile(source), original_rom);
  EXPECT_EQ(ReadFile(collision), original_collision);
  EXPECT_EQ(ReadFile(immutable_rom), immutable_bytes);
}

TEST(EditorManagerProjectActionsTest,
     LyraTerrainAutomaticProjectSaveAsReopenAndAdvancedImport) {
  const auto immutable_rom =
      test::TestRomManager::GetRomPath(test::RomRole::kExpanded);
  if (immutable_rom.empty() || !std::filesystem::exists(immutable_rom)) {
    GTEST_SKIP() << test::TestRomManager::GetRomRoleHint(
        test::RomRole::kExpanded);
  }
  ASSERT_TRUE(std::filesystem::is_regular_file(immutable_rom));
  const auto immutable_hash =
      core::ComputeSourceArtifactSha256(ReadFile(immutable_rom));
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  ScopedTempDir directory(MakeTempDir("yaze_lyra_fresh_project"));
  const auto primary = directory.path / "primary";
  const auto relocated = directory.path / "relocated";
  const auto consumer = directory.path / "consumer";
  std::filesystem::create_directories(primary);
  std::filesystem::create_directories(relocated);
  std::filesystem::create_directories(consumer);
  const auto primary_rom = primary / "source.sfc";
  const auto consumer_rom = consumer / "source.sfc";
  const auto primary_project = primary / "fresh.yaze";
  const auto relocated_project = relocated / "saved-as.yaze";
  const auto consumer_project = consumer / "consumer.yaze";
  const auto terrain = primary / "fresh.lyra-terrain.json";
  const auto relocated_terrain = relocated / "saved-as.lyra-terrain.json";
  const auto replacement = consumer / "replacement.lyra-terrain.json";
  std::filesystem::copy_file(immutable_rom, primary_rom);
  std::filesystem::copy_file(immutable_rom, consumer_rom);
  auto write_project = [&](const std::filesystem::path& path,
                           const std::filesystem::path& rom) {
    WriteProjectFile(path, "Fresh Lyra Project", rom);
    project::YazeProject descriptor;
    ASSERT_OK(descriptor.Open(path.string()));
    descriptor.feature_flags.overworld.kLoadCustomOverworld = true;
    descriptor.rom_metadata.write_policy = project::RomWritePolicy::kBlock;
    ASSERT_OK(descriptor.Save());
  };
  ASSERT_NO_FATAL_FAILURE(write_project(primary_project, primary_rom));
  ASSERT_NO_FATAL_FAILURE(write_project(consumer_project, consumer_rom));
  const auto manifest = primary / "hack_manifest.json";
  std::ofstream(manifest)
      << R"json({"manifest_version":2,"hack_name":"Oracle of Secrets"})json";
  project::YazeProject oracle;
  ASSERT_OK(oracle.Open(primary_project.string()));
  ASSERT_TRUE(oracle.IsOracleCompatible());
  ASSERT_OK(oracle.Save());
  const auto initial_descriptor = ReadFile(primary_project);
  const auto initial_flags = core::FeatureFlags::get();
  std::unique_ptr<EditorManager> manager;
  absl::Cleanup cleanup = [&]() {
    gfx::Arena::Get().ClearTextureQueue();
    manager.reset();
    gfx::PaletteManager::Get().ResetForTesting();
    gfx::Arena::Get().ClearTextureQueue();
    core::FeatureFlags::get() = initial_flags;
  };
  auto open_fresh_manager = [&](const std::filesystem::path& path) {
    gfx::Arena::Get().ClearTextureQueue();
    manager.reset();
    gfx::PaletteManager::Get().ResetForTesting();
    gfx::Arena::Get().ClearTextureQueue();
    manager = std::make_unique<EditorManager>();
    test::InitializeWithIsolatedSettings(*manager, renderer.get());
    manager->SetAssetLoadMode(AssetLoadMode::kLazy);
    ASSERT_OK(manager->OpenRomOrProject(path.string()));
  };
  std::ofstream(terrain) << "malformed managed terrain";
  ASSERT_NO_FATAL_FAILURE(open_fresh_manager(primary_project));
  ASSERT_OK(manager->EnsureEditorAssetsLoaded(EditorType::kOverworld));
  auto* rejected = manager->GetCurrentEditorSet()->GetEditorAs<OverworldEditor>(
      EditorType::kOverworld);
  ASSERT_NE(rejected, nullptr);
  EXPECT_FALSE(rejected->lyra_canvas_status_.ok());
  EXPECT_FALSE(rejected->lyra_canvas_.loaded());
  EXPECT_TRUE(manager->GetCurrentProject()->lyra_terrain_file.empty());
  EXPECT_FALSE(manager->IsCurrentProjectDirty());
  EXPECT_EQ(ReadFile(terrain), "malformed managed terrain");
  EXPECT_EQ(ReadFile(primary_project), initial_descriptor);
  std::filesystem::remove(terrain);
  ASSERT_NO_FATAL_FAILURE(open_fresh_manager(primary_project));
  ASSERT_FALSE(manager->IsCurrentProjectDirty());
  ASSERT_OK(manager->EnsureEditorAssetsLoaded(EditorType::kOverworld));
  auto* editor = manager->GetCurrentEditorSet()->GetEditorAs<OverworldEditor>(
      EditorType::kOverworld);
  ASSERT_NE(editor, nullptr);
  ASSERT_TRUE(editor->lyra_canvas_.loaded());
  EXPECT_EQ(editor->current_map_id(), 0xA0);
  EXPECT_EQ(editor->current_world_id(), 2);
  EXPECT_EQ(manager->GetCurrentProject()->lyra_terrain_file, terrain.string());
  EXPECT_TRUE(manager->IsCurrentProjectDirty());
  EXPECT_TRUE(editor->HasPendingProjectDraftChanges());
  EXPECT_FALSE(manager->GetCurrentRom()->dirty());
  EXPECT_FALSE(std::filesystem::exists(terrain));
  EXPECT_EQ(ReadFile(primary_project), initial_descriptor);

  const auto initial_authoring = editor->lyra_canvas_.document()->authoring();
  EXPECT_TRUE(initial_authoring.gameplay_areas.empty());
  UndoManager area_history;
  auto& canvas = editor->lyra_canvas_;
  using AreaSize = core::LyraGameplayAreaSize;
  ASSERT_OK(canvas.SetGameplayArea(0xA0, AreaSize::kLarge, editor->overworld(),
                                   area_history));
  ASSERT_NE(canvas.document()->GameplayAreaForMap(0xA9), nullptr);
  EXPECT_EQ(canvas.document()->GameplayAreaForMap(0xA9)->parent_map_id, 0xA0);
  const auto assigned_area = canvas.document()->authoring();
  const auto area_history_size = area_history.UndoStackSize();
  // A child cannot silently steal ownership, and a root cannot wrap a row.
  EXPECT_FALSE(canvas
                   .SetGameplayArea(0xA1, AreaSize::kSmall, editor->overworld(),
                                    area_history)
                   .ok());
  EXPECT_FALSE(canvas
                   .SetGameplayArea(0xA7, AreaSize::kWide, editor->overworld(),
                                    area_history)
                   .ok());
  EXPECT_EQ(canvas.document()->authoring(), assigned_area);
  EXPECT_EQ(area_history.UndoStackSize(), area_history_size);
  ASSERT_OK(canvas.SetGameplayArea(0xA9, std::nullopt, editor->overworld(),
                                   area_history));
  EXPECT_TRUE(canvas.document()->authoring().gameplay_areas.empty());
  ASSERT_OK(area_history.Undo());
  EXPECT_EQ(canvas.document()->authoring(), assigned_area);
  ASSERT_OK(area_history.Redo());
  EXPECT_EQ(canvas.document()->authoring(), initial_authoring);
  auto selected_scene = initial_authoring;
  selected_scene.maps[1].properties.message_id = 0x42;
  selected_scene.gameplay_areas.push_back(
      {0xA0, AreaSize::kWide, {0xA0, 0xA1}});
  selected_scene.edge_connections.push_back(
      {1, 0x99, 0xA1, core::LyraEdgePassage{15, 16}});
  ASSERT_OK(editor->EditProjectMapAuthoring(selected_scene));
  // The editor binds changed map properties to native assets. Account only for
  // these derived fingerprints; every requested and unrelated field stays exact.
  const auto& bindings =
      editor->lyra_canvas_.document()->authoring().maps[1].asset_bindings;
  for (const auto& binding : bindings) {
    ASSERT_EQ(binding.size(), 64u);
    ASSERT_EQ(binding.find_first_not_of("0123456789abcdef"), std::string::npos);
  }
  selected_scene.maps[1].asset_bindings = bindings;
  ASSERT_EQ(editor->lyra_canvas_.document()->authoring(), selected_scene);
  ASSERT_OK(editor->Undo());
  EXPECT_EQ(editor->lyra_canvas_.document()->authoring(), initial_authoring);
  ASSERT_OK(editor->Redo());
  EXPECT_EQ(editor->lyra_canvas_.document()->authoring(), selected_scene);

  // The normal Save command persists project-only work despite ROM writes
  // being blocked, and never enlists an unnecessary ROM serializer.
  ASSERT_OK(manager->SaveCurrentSession());
  ASSERT_TRUE(std::filesystem::is_regular_file(terrain));
  EXPECT_FALSE(manager->IsCurrentProjectDirty());
  EXPECT_FALSE(editor->HasPendingProjectDraftChanges());
  const auto terrain_bytes = ReadFile(terrain);
  auto saved_descriptor = ReadFile(primary_project);
  project::YazeProject saved;
  ASSERT_OK(saved.Open(primary_project.string()));
  EXPECT_TRUE(SessionCoordinator::PathsReferToSameBackingFile(
      saved.GetAbsolutePath(saved.lyra_terrain_file), terrain.string()));

  // A project made before the terrain reference was recorded discovers its
  // managed file without requiring a separate Open Lyra Terrain operation.
  std::ofstream(primary_project) << initial_descriptor;
  ASSERT_NO_FATAL_FAILURE(open_fresh_manager(primary_project));
  ASSERT_OK(manager->EnsureEditorAssetsLoaded(EditorType::kOverworld));
  editor = manager->GetCurrentEditorSet()->GetEditorAs<OverworldEditor>(
      EditorType::kOverworld);
  ASSERT_TRUE(editor->lyra_canvas_.loaded());
  EXPECT_EQ(editor->lyra_canvas_.document()->Serialize(), terrain_bytes);
  EXPECT_TRUE(manager->IsCurrentProjectDirty());
  ASSERT_OK(manager->SaveCurrentSession());
  saved_descriptor = ReadFile(primary_project);

  auto save_as_scene = selected_scene;
  save_as_scene.maps[0].properties.message_id = 0x71;
  save_as_scene.gameplay_areas[0] = {
      0xA0, AreaSize::kLarge, {0xA0, 0xA1, 0xA8, 0xA9}};
  ASSERT_OK(editor->EditProjectMapAuthoring(save_as_scene));
  save_as_scene = editor->lyra_canvas_.document()->authoring();
  const auto save_as_bytes = editor->lyra_canvas_.document()->Serialize();
  const auto* saved_document = editor->lyra_canvas_.document();

  const auto refused_project = relocated / "occupied.yaze";
  const auto refused_terrain = relocated / "occupied.lyra-terrain.json";
  std::ofstream(refused_project) << "unrelated project";
  std::ofstream(refused_terrain) << "unrelated terrain";
  EXPECT_FALSE(manager->SaveProjectAs(refused_project.string()).ok());
  EXPECT_EQ(manager->GetCurrentProject()->filepath, primary_project.string());
  EXPECT_EQ(manager->GetCurrentProject()->lyra_terrain_file, terrain.string());
  EXPECT_EQ(editor->lyra_canvas_.document(), saved_document);
  EXPECT_EQ(editor->lyra_canvas_.document()->Serialize(), save_as_bytes);
  EXPECT_TRUE(manager->IsCurrentProjectDirty());
  EXPECT_EQ(ReadFile(refused_project), "unrelated project");
  EXPECT_EQ(ReadFile(refused_terrain), "unrelated terrain");
  EXPECT_EQ(ReadFile(primary_project), saved_descriptor);
  EXPECT_EQ(ReadFile(terrain), terrain_bytes);

  ASSERT_OK(manager->SaveProjectAs(relocated_project.string()));
  EXPECT_FALSE(manager->IsCurrentProjectDirty());
  EXPECT_EQ(ReadFile(primary_project), saved_descriptor);
  EXPECT_EQ(ReadFile(terrain), terrain_bytes);
  EXPECT_EQ(ReadFile(relocated_terrain), save_as_bytes);
  EXPECT_EQ(editor->lyra_canvas_.document(), saved_document);
  ASSERT_OK(editor->Undo());
  EXPECT_EQ(editor->lyra_canvas_.document()->authoring(), selected_scene);
  ASSERT_OK(editor->Redo());
  EXPECT_EQ(editor->lyra_canvas_.document()->authoring(), save_as_scene);
  ASSERT_OK(saved.Open(relocated_project.string()));
  EXPECT_TRUE(SessionCoordinator::PathsReferToSameBackingFile(
      saved.GetAbsolutePath(saved.lyra_terrain_file),
      relocated_terrain.string()));
  EXPECT_TRUE(SessionCoordinator::PathsReferToSameBackingFile(
      saved.GetAbsolutePath(saved.rom_filename), primary_rom.string()));
  // Save As publishes the new owner's receipt binding its own descriptor,
  // its terrain sidecar and the unchanged ROM.
  const auto relocated_receipt = nlohmann::json::parse(
      ReadFile(relocated_project.string() + ".native-save.json"));
  EXPECT_EQ(relocated_receipt.at("operation"), "save_as");
  // The fixture names label/symbol files it never creates; only those may be
  // reported unbound.
  for (const auto& error : relocated_receipt.at("binding_errors")) {
    EXPECT_EQ(error.get<std::string>().rfind("dependency.", 0), 0u)
        << relocated_receipt.dump(2);
  }
  for (const auto& [role, path] :
       std::vector<std::pair<std::string, std::filesystem::path>>{
           {"project", relocated_project},
           {"sidecar", relocated_terrain},
           {"rom", primary_rom}}) {
    const auto& artifacts = relocated_receipt.at("artifacts");
    const std::string& wanted_role = role;
    const auto found = std::find_if(
        artifacts.begin(), artifacts.end(),
        [&](const auto& item) { return item.at("role") == wanted_role; });
    ASSERT_NE(found, artifacts.end()) << role;
    EXPECT_EQ(found->at("path"), std::filesystem::canonical(path).string());
    EXPECT_EQ(found->at("sha256"),
              core::ComputeSourceArtifactSha256(ReadFile(path)));
  }

  ASSERT_NO_FATAL_FAILURE(open_fresh_manager(relocated_project));
  ASSERT_OK(manager->EnsureEditorAssetsLoaded(EditorType::kOverworld));
  editor = manager->GetCurrentEditorSet()->GetEditorAs<OverworldEditor>(
      EditorType::kOverworld);
  ASSERT_NE(editor, nullptr);
  ASSERT_TRUE(editor->lyra_canvas_.loaded());
  EXPECT_EQ(editor->lyra_canvas_.document()->Serialize(), save_as_bytes);
  EXPECT_EQ(editor->lyra_canvas_.document()->authoring(), save_as_scene);
  EXPECT_EQ(editor->current_map_id(), 0xA0);
  EXPECT_FALSE(manager->IsCurrentProjectDirty());
  ASSERT_OK(manager->OpenLyraTerrainFromPath(relocated_terrain.string()));
  EXPECT_FALSE(manager->IsCurrentProjectDirty());
  EXPECT_FALSE(editor->HasPendingProjectDraftChanges());

  ASSERT_OK(manager->OpenRomOrProject(consumer_project.string()));
  ASSERT_OK(manager->EnsureEditorAssetsLoaded(EditorType::kOverworld));
  ASSERT_TRUE(manager->GetCurrentProject()->lyra_terrain_file.empty());
  editor = manager->GetCurrentEditorSet()->GetEditorAs<OverworldEditor>(
      EditorType::kOverworld);
  ASSERT_NE(editor, nullptr);
  EXPECT_FALSE(editor->lyra_canvas_.loaded());
  EXPECT_FALSE(manager->IsCurrentProjectDirty());
  ASSERT_OK(manager->OpenLyraTerrainFromPath(terrain.string()));
  editor = manager->GetCurrentEditorSet()->GetEditorAs<OverworldEditor>(
      EditorType::kOverworld);
  ASSERT_NE(editor, nullptr);
  ASSERT_TRUE(editor->lyra_canvas_.loaded());
  EXPECT_EQ(editor->lyra_canvas_.document()->Serialize(), terrain_bytes);
  EXPECT_TRUE(manager->IsCurrentProjectDirty());
  EXPECT_TRUE(editor->HasPendingProjectDraftChanges());
  ASSERT_OK(manager->SaveProject());
  EXPECT_FALSE(manager->IsCurrentProjectDirty());
  ASSERT_OK(manager->OpenLyraTerrainFromPath(terrain.string()));
  EXPECT_FALSE(manager->IsCurrentProjectDirty());
  EXPECT_FALSE(editor->HasPendingProjectDraftChanges());

  auto changed = *editor->lyra_canvas_.document();
  auto authoring = changed.authoring();
  authoring.maps[1].properties.message_id = 0x123;
  ASSERT_OK(changed.SetAuthoring(changed.authoring(), authoring));
  std::ofstream(replacement) << changed.Serialize();
  ASSERT_OK(manager->OpenLyraTerrainFromPath(replacement.string()));
  EXPECT_EQ(manager->GetCurrentProject()->lyra_terrain_file,
            replacement.string());
  EXPECT_EQ(editor->lyra_canvas_.document()->authoring(), authoring);
  EXPECT_TRUE(manager->IsCurrentProjectDirty());
  EXPECT_TRUE(editor->HasPendingProjectDraftChanges());
  EXPECT_FALSE(manager->GetCurrentRom()->dirty());
  ASSERT_OK(manager->SaveProject());
  EXPECT_FALSE(manager->IsCurrentProjectDirty());
  EXPECT_FALSE(editor->HasPendingProjectDraftChanges());
  ASSERT_OK(saved.Open(consumer_project.string()));
  EXPECT_TRUE(SessionCoordinator::PathsReferToSameBackingFile(
      saved.GetAbsolutePath(saved.lyra_terrain_file), replacement.string()));
  EXPECT_EQ(ReadFile(terrain), terrain_bytes);
  EXPECT_EQ(core::ComputeSourceArtifactSha256(ReadFile(primary_rom)),
            immutable_hash);
  EXPECT_EQ(core::ComputeSourceArtifactSha256(ReadFile(consumer_rom)),
            immutable_hash);
  EXPECT_EQ(core::ComputeSourceArtifactSha256(ReadFile(immutable_rom)),
            immutable_hash);

  const char* retain = std::getenv("YAZE_LYRA_AUTHORING_RETAIN");
  if (retain != nullptr && std::string(retain) == "1" &&
      !::testing::Test::HasFailure() && !::testing::Test::IsSkipped()) {
    directory.retain_on_success = true;
  }
}

TEST(EditorManagerProjectActionsTest,
     ReopenActiveProjectAliasPreservesDirtyRomAndProjectDraft) {
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);
  ScopedTempDir directory(MakeTempDir("yaze_reopen_project"));
  const auto rom = directory.path / "game.sfc";
  const auto project = directory.path / "project.yaze";
  const auto alias = directory.path / "alias.yaze";
  WriteRomFile(rom);
  WriteProjectFile(project, "Original", rom);
  std::filesystem::create_symlink(project, alias);
  ASSERT_OK(manager->OpenRomOrProject(project.string()));
  auto* original_rom = manager->GetCurrentRom();
  const auto original_id = manager->GetCurrentSessionId();
  ASSERT_OK(original_rom->WriteByte(0x100, 0xA5));
  manager->GetCurrentProject()->name = "Unsaved Settings";
  manager->MarkCurrentProjectDirty();
  manager->ShowProjectFileEditor();
  const auto draft = MakeModifiedProjectDraft(
      manager->project_file_editor(), manager->GetCurrentProject(),
      ProjectFileContents("Unsaved Text", rom));

  ASSERT_OK(manager->OpenRomOrProject(alias.string()));
  EXPECT_EQ(manager->GetActiveSessionCount(), 1u);
  EXPECT_EQ(manager->GetCurrentSessionId(), original_id);
  EXPECT_EQ(manager->GetCurrentRom(), original_rom);
  EXPECT_EQ(original_rom->vector()[0x100], 0xA5);
  EXPECT_TRUE(original_rom->dirty());
  EXPECT_EQ(manager->GetCurrentProject()->name, "Unsaved Settings");
  EXPECT_TRUE(manager->IsCurrentProjectDirty());
  EXPECT_EQ(manager->project_file_editor()->CaptureState().text, draft.text);
  EXPECT_FALSE(manager->HasPendingUnsavedSessionAction());
  const auto status = nlohmann::json::parse(
      manager->ExecuteEditorControl(R"({"command":"status"})"));
  const auto& state = status["state"];
  EXPECT_EQ(state["session_count"], 1);
  ASSERT_EQ(state["sessions"].size(), 1u);
  EXPECT_EQ(state["sessions"][0]["session_id"], original_id);
  EXPECT_EQ(state["sessions"][0]["project_path"], project.string());
  EXPECT_EQ(state["sessions"][0]["rom_path"], rom.string());
  EXPECT_EQ(state["sessions"][0]["rom_dirty"], true);
  EXPECT_EQ(state["sessions"][0]["unsaved"], true);
  EXPECT_EQ(state["sessions"][0]["active"], true);
}

TEST(EditorManagerProjectActionsTest,
     DistinguishesProjectBundlesWithIdenticallyNamedCartridges) {
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);
  ScopedTempDir directory(MakeTempDir("yaze_session_labels"));
  auto* sessions = manager->session_coordinator();
  for (const auto& folder : {"original", "revision"}) {
    const auto bundle = directory.path / folder / "Rubble.yazeproj";
    std::filesystem::create_directories(bundle);
    WriteRomFile(bundle / "rom");
    WriteProjectFile(bundle / "project.yaze", "Mine", bundle / "rom");
    ASSERT_OK(manager->OpenRomOrProject((bundle / "project.yaze").string()));
    if (sessions->GetActiveSessionCount() == 1) {
      EXPECT_EQ(sessions->GetSessionDisplayName(0), "Session 0 (rom)");
    }
  }
  ASSERT_EQ(sessions->GetActiveSessionCount(), 2u);
  EXPECT_EQ(sessions->GetSessionDisplayName(0),
            "Session 0 (Rubble / original)");
  EXPECT_EQ(sessions->GetSessionDisplayName(1),
            "Session 1 (Rubble / revision)");
  sessions->RenameSession(0, "My saved draft");
  EXPECT_EQ(sessions->GetSessionDisplayName(0), "My saved draft");
  EXPECT_EQ(sessions->GetSessionDisplayName(1), "Session 1 (Rubble)");
}

TEST(EditorManagerProjectActionsTest,
     MultiProjectSessionTitlesAndBundleMatching) {
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);
  ScopedTempDir directory(MakeTempDir("yaze_multi_project_switching"));
  auto* sessions = manager->session_coordinator();

  EXPECT_EQ(SessionCoordinator::FormatProjectPathLabel(
                "/tmp/Oracle-of-Secrets.yazeproj/project.yaze"),
            "Oracle-of-Secrets");
  EXPECT_EQ(SessionCoordinator::FormatProjectPathLabel(
                "/tmp/Oracle-of-Secrets.yazeproj/"),
            "Oracle-of-Secrets");
  EXPECT_EQ(SessionCoordinator::FormatProjectPathLabel(
                "/tmp/RegionalHandoff.yaze"),
            "RegionalHandoff");

  const auto bundle1 = directory.path / "live" / "Oracle.yazeproj";
  const auto bundle2 = directory.path / "review" / "Oracle.yazeproj";
  std::filesystem::create_directories(bundle1);
  std::filesystem::create_directories(bundle2);
  WriteRomFile(bundle1 / "rom", "LIVE ROM");
  WriteRomFile(bundle1 / "regional.sfc", "HANDOFF ROM");
  WriteRomFile(bundle2 / "rom", "REVIEW ROM");

  auto write_project_with_description =
      [](const std::filesystem::path& descriptor, const std::string& name,
         const std::string& description, const std::filesystem::path& rom) {
        std::ofstream out(descriptor, std::ios::binary | std::ios::trunc);
        ASSERT_TRUE(out.is_open());
        out << "[project]\nname=" << name << "\ndescription=" << description
            << "\n\n[files]\nrom_filename=" << rom.string()
            << "\nrom_backup_folder=backups\ncode_folder=\nassets_folder=\n"
               "patches_folder=\nlabels_filename=labels.txt\n"
               "symbols_filename=symbols.txt\noutput_folder=build\n\n"
               "[workspace]\nautosave_enabled=false\n"
               "autosave_interval_secs=300\nbackup_on_save=false\n";
        ASSERT_TRUE(out.good());
      };

  const auto project1 = bundle1 / "project.yaze";
  const auto project2 = bundle2 / "project.yaze";
  const auto sidecar = bundle1 / "RegionalHandoff.yaze";
  write_project_with_description(
      project1, "Oracle-of-Secrets",
      "Very long prose description that must not replace project name",
      bundle1 / "rom");
  write_project_with_description(project2, "Oracle-of-Secrets",
                                 "Review copy prose description",
                                 bundle2 / "rom");
  write_project_with_description(sidecar, "Oracle Regional Corrections",
                                 "Editable regional handoff",
                                 bundle1 / "regional.sfc");

  EXPECT_TRUE(SessionCoordinator::ProjectPathsReferToSameProject(
      project1.string(), bundle1.string()));
  EXPECT_TRUE(SessionCoordinator::ProjectPathsReferToSameProject(
      bundle1.string() + "/", project1.string()));
  EXPECT_FALSE(SessionCoordinator::ProjectPathsReferToSameProject(
      bundle1.string(), sidecar.string()));

  ASSERT_OK(manager->OpenRomOrProject(project1.string()));
  ASSERT_EQ(sessions->GetActiveSessionCount(), 1u);
  EXPECT_TRUE(sessions->IsProjectSession(0));
  EXPECT_EQ(sessions->GetSessionTitle(0), "Oracle-of-Secrets");
  EXPECT_EQ(sessions->FindSessionByProjectPath(bundle1.string()), 0u);
  EXPECT_EQ(sessions->FindSessionByProjectPath(bundle1.string() + "/"), 0u);
  EXPECT_EQ(sessions->FindSessionByProjectPath(sidecar.string()), std::nullopt);

  ASSERT_OK(manager->OpenRomOrProject(bundle2.string()));
  ASSERT_EQ(sessions->GetActiveSessionCount(), 2u);
  EXPECT_EQ(sessions->GetActiveSessionIndex(), 1u);
  EXPECT_EQ(sessions->GetSessionTitle(0), "Oracle-of-Secrets / live");
  EXPECT_EQ(sessions->GetSessionTitle(1), "Oracle-of-Secrets / review");

  ASSERT_OK(manager->OpenRomOrProject(sidecar.string()));
  ASSERT_EQ(sessions->GetActiveSessionCount(), 3u);
  EXPECT_EQ(sessions->GetActiveSessionIndex(), 2u);
  EXPECT_EQ(sessions->GetSessionTitle(2), "Oracle Regional Corrections");
  EXPECT_EQ(sessions->FindSessionByProjectPath(sidecar.string()), 2u);
  EXPECT_EQ(sessions->FindSessionByProjectPath(bundle1.string()), 0u);

  // Opening a bundle directory (even with a trailing slash) activates the
  // session opened from `<bundle>/project.yaze` without creating a duplicate.
  ASSERT_OK(manager->OpenRomOrProject(bundle1.string() + "/"));
  EXPECT_EQ(sessions->GetActiveSessionCount(), 3u);
  EXPECT_EQ(sessions->GetActiveSessionIndex(), 0u);
  EXPECT_TRUE(SessionCoordinator::ProjectPathsReferToSameProject(
      manager->GetCurrentProject()->filepath, bundle1.string()));

  sessions->RenameSession(0, "Live Master");
  EXPECT_EQ(sessions->GetSessionTitle(0), "Live Master");
  EXPECT_EQ(sessions->GetSessionTitle(1), "Oracle-of-Secrets");
}

TEST(EditorManagerProjectActionsTest,
     ReopenInactiveProjectActivatesOwnerAndKeepsDistinctProjects) {
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);
  ScopedTempDir directory(MakeTempDir("yaze_reopen_inactive_project"));
  const auto rom_a = directory.path / "a.sfc";
  const auto rom_b = directory.path / "b.sfc";
  const auto project_a = directory.path / "a.yaze";
  const auto project_b = directory.path / "b.yaze";
  const auto project_c = directory.path / "different_project_same_rom.yaze";
  WriteRomFile(rom_a, "ROM A");
  WriteRomFile(rom_b, "ROM B");
  WriteProjectFile(project_a, "Project A", rom_a);
  WriteProjectFile(project_b, "Project B", rom_b);
  WriteProjectFile(project_c, "Project C", rom_a);
  ASSERT_OK(manager->OpenRomOrProject(project_a.string()));
  auto* original_a = manager->GetCurrentRom();
  const auto id_a = manager->GetCurrentSessionId();
  ASSERT_OK(manager->OpenRomOrProject(project_b.string()));
  const auto id_b = manager->GetCurrentSessionId();
  ASSERT_NE(id_a, id_b);
  ASSERT_OK(original_a->WriteByte(0x100, 0xA5));

  ASSERT_OK(manager->OpenRomOrProject(project_a.string()));
  EXPECT_EQ(manager->GetCurrentSessionId(), id_a);
  EXPECT_EQ(manager->GetCurrentRom(), original_a);
  EXPECT_EQ(original_a->vector()[0x100], 0xA5);
  EXPECT_TRUE(original_a->dirty());
  EXPECT_EQ(manager->GetCurrentProject()->name, "Project A");
  EXPECT_EQ(manager->GetActiveSessionCount(), 2u);
  EXPECT_FALSE(manager->HasPendingUnsavedSessionAction());

  ASSERT_OK(manager->OpenRomOrProject(project_b.string()));
  EXPECT_EQ(manager->GetCurrentSessionId(), id_a);
  ASSERT_TRUE(manager->HasPendingUnsavedSessionAction());
  manager->ConfirmPendingUnsavedSessionActionDiscardAndContinue();
  EXPECT_EQ(manager->GetCurrentSessionId(), id_b);
  EXPECT_TRUE(original_a->dirty());
  EXPECT_EQ(manager->GetCurrentProject()->name, "Project B");
  const auto conflict = manager->OpenRomOrProject(project_c.string());
  EXPECT_EQ(conflict.code(), absl::StatusCode::kAlreadyExists);
  EXPECT_EQ(manager->GetCurrentSessionId(), id_b);
  EXPECT_EQ(manager->GetCurrentProject()->name, "Project B");
  EXPECT_EQ(manager->GetActiveSessionCount(), 2u);
}

TEST(EditorManagerProjectActionsTest,
     ExplicitStartupProjectOpensOnlyOneSessionWithRestorePreference) {
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ScopedTempDir directory(MakeTempDir("yaze_explicit_startup_project"));
  const auto rom = directory.path / "explicit.sfc";
  const auto project = directory.path / "explicit.yaze";
  const auto previous_rom = directory.path / "previous.sfc";
  const auto previous_project = directory.path / "previous.yaze";
  WriteRomFile(rom);
  WriteRomFile(previous_rom);
  WriteProjectFile(project, "Explicit", rom);
  WriteProjectFile(previous_project, "Previous", previous_rom);
  manager->user_settings().SetSettingsFilePathForTesting(
      (directory.path / "settings.json").string());
  auto& preferences = manager->user_settings().prefs();
  preferences.restore_last_session = true;
  preferences.last_rom_path = previous_rom.string();
  preferences.last_project_path = previous_project.string();
  ASSERT_OK(manager->user_settings().Save());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);
  manager->Initialize(renderer.get(), project.string());
  EXPECT_EQ(manager->GetActiveSessionCount(), 1u);
  EXPECT_EQ(manager->GetCurrentProject()->filepath, project.string());
  ASSERT_NE(manager->GetCurrentRom(), nullptr);
  EXPECT_EQ(manager->GetCurrentRom()->filename(), rom.string());
  EXPECT_TRUE(manager->user_settings().prefs().restore_last_session);
}

TEST(EditorManagerProjectActionsTest,
     SaveProjectAsWarnsWhenPaletteCatalogLeavesNewProjectFolder) {
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  ScopedTempDir temp_dir(MakeTempDir("yaze_catalog_save_as"));
  const auto original_folder = temp_dir.path / "original";
  const auto sibling_folder = temp_dir.path / "sibling";
  const auto child_folder = original_folder / "child";
  std::filesystem::create_directories(sibling_folder);
  std::filesystem::create_directories(child_folder);
  const auto rom_path = original_folder / "source.sfc";
  const auto project_path = original_folder / "source.yaze";
  const auto catalog_path = original_folder / "catalog.json";
  WriteRomFile(rom_path);
  WriteProjectFile(project_path, "Catalog Save As", rom_path);
  const std::string catalog = R"({"schema_version":1,"game_id":"oracle",
"entries":[{"key":"sprites","name":"Sprites","group":"global_sprites",
"index":0,"world":"light_world","use":"mixed","description":"Sprites",
"provenance":"test","ownership":"rom","usages":[]}]})";
  std::ofstream(catalog_path) << catalog;
  {
    project::YazeProject project;
    ASSERT_OK(project.Open(project_path.string()));
    project.palette_catalog_file = catalog_path.string();
    ASSERT_OK(project.Save());
  }
  const auto original_descriptor = ReadFile(project_path);
  ASSERT_OK(manager->OpenRomOrProject(project_path.string()));
  ASSERT_TRUE(core::PaletteCatalog::LoadForProject(
                  project_path.string(),
                  manager->GetCurrentProject()->palette_catalog_file)
                  .ok());

  const std::vector<std::pair<std::filesystem::path, bool>> destinations = {
      {original_folder / "same-folder.yaze", false},
      {sibling_folder / "sibling.yaze", true},
      {child_folder / "child.yaze", true},
      {temp_dir.path / "ancestor.yaze", false}};
  for (const auto& [destination, expect_warning] : destinations) {
    SCOPED_TRACE(destination.string());
    const auto toast_begin = manager->toast_manager()->pending_count();
    ASSERT_OK(manager->SaveProjectAs(destination.string()));
    bool warned = false;
    for (size_t i = toast_begin; i < manager->toast_manager()->pending_count();
         ++i) {
      const auto* toast = manager->toast_manager()->GetPendingToast(i);
      ASSERT_NE(toast, nullptr);
      if (toast->type == ToastType::kWarning &&
          toast->message.find("palette catalog") != std::string::npos) {
        warned = true;
        EXPECT_NE(toast->message.find("Copy the catalog"), std::string::npos);
        EXPECT_NE(toast->message.find("palette_catalog_file"),
                  std::string::npos);
      }
    }
    EXPECT_EQ(warned, expect_warning);
    project::YazeProject reopened;
    ASSERT_OK(reopened.Open(destination.string()));
    EXPECT_EQ(core::PaletteCatalog::LoadForProject(
                  reopened.filepath, reopened.palette_catalog_file)
                  .ok(),
              !expect_warning);
    EXPECT_EQ(ReadFile(catalog_path), catalog);
    EXPECT_EQ(ReadFile(project_path), original_descriptor);
  }
}

TEST(EditorManagerProjectActionsTest,
     ReadOnlyProjectDisablesSyncAndQueuedBuilds) {
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);
  ScopedTempDir dir(MakeTempDir("yaze_readonly_build"));
  const auto project_path = dir.path / "project.yaze";
  WriteRomFile(dir.path / "source.sfc");
  auto* project = manager->GetCurrentProject();
  ASSERT_NE(project, nullptr);
  project->name = "ReadOnlyReference";
  project->filepath = project_path.string();
  project->rom_filename = (project_path.parent_path() / "source.sfc").string();
  project->rom_metadata.write_policy = project::RomWritePolicy::kReadOnly;
  project->build_script = "must-not-execute";
  ASSERT_OK(SaveProjectFixture(*project));
  ASSERT_OK(manager->OpenRomOrProject(project_path.string()));
  EXPECT_EQ(manager->BuildCurrentProject().code(),
            absl::StatusCode::kPermissionDenied);
  manager->QueueBuildCurrentProject();
  const auto status = ContentRegistry::Context::build_workflow_status();
  EXPECT_EQ(status.summary, "Build unavailable");
  EXPECT_NE(status.detail.find("read-only"), std::string::npos);
}

TEST(EditorManagerProjectActionsTest,
     BuildCurrentProjectUsesProjectBuildScript) {
#ifdef _WIN32
  GTEST_SKIP() << "Test uses #!/bin/sh shebang + chmod exec, POSIX-only";
#else
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  ScopedTempDir temp_dir(MakeTempDir("yaze_build_project_script"));
  const auto project_path = temp_dir.path / "project.yaze";
  const auto marker_path = temp_dir.path / "build.marker";
  const auto script_path = temp_dir.path / "build_ok.sh";
  WriteRomFile(temp_dir.path / "source.sfc");

  {
    std::ofstream script(script_path);
    ASSERT_TRUE(script.is_open());
    script << "#!/bin/sh\n";
    script << "printf 'project-build' > build.marker\n";
  }
  std::filesystem::permissions(script_path,
                               std::filesystem::perms::owner_exec |
                                   std::filesystem::perms::owner_read |
                                   std::filesystem::perms::owner_write,
                               std::filesystem::perm_options::add);

  auto* project = manager->GetCurrentProject();
  ASSERT_NE(project, nullptr);
  project->name = "BuildProjectScript";
  project->filepath = project_path.string();
  project->rom_filename = (project_path.parent_path() / "source.sfc").string();
  project->build_script = "./build_ok.sh";
  ASSERT_OK(SaveProjectFixture(*project));
  ASSERT_OK(manager->OpenRomOrProject(project_path.string()));

  ASSERT_OK(manager->BuildCurrentProject());
  ASSERT_TRUE(std::filesystem::exists(marker_path));
  EXPECT_EQ(ReadFile(marker_path), "project-build");
#endif  // _WIN32
}

#ifndef _WIN32
TEST(EditorManagerProjectActionsTest, FindsZ3edBesideExecutableOrAppBundle) {
  ScopedTempDir temp(MakeTempDir("yaze_companion_z3ed"));
  const auto macos = temp.path / "yaze.app" / "Contents" / "MacOS";
  std::filesystem::create_directories(macos);
  const auto executable = macos / "yaze";
  std::ofstream(executable) << "app";
  EXPECT_EQ(FindCompanionZ3edPath(executable), "");

  const auto beside_bundle = temp.path / "z3ed";
  std::ofstream(beside_bundle) << "z3ed";
  EXPECT_EQ(FindCompanionZ3edPath(executable), "")
      << "a z3ed without execute permission is not a tool";
  std::filesystem::permissions(beside_bundle,
                               std::filesystem::perms::owner_exec,
                               std::filesystem::perm_options::add);
  EXPECT_EQ(FindCompanionZ3edPath(executable),
            beside_bundle.lexically_normal().string());

  const auto beside_executable = macos / "z3ed";
  std::ofstream(beside_executable) << "z3ed";
  std::filesystem::permissions(beside_executable,
                               std::filesystem::perms::owner_exec,
                               std::filesystem::perm_options::add);
  EXPECT_EQ(FindCompanionZ3edPath(executable),
            beside_executable.lexically_normal().string());
}

TEST(EditorManagerProjectActionsTest,
     BuildEnvironmentPassesCompanionZ3edUnlessCallerSetOne) {
  ScopedTempDir temp(MakeTempDir("yaze_build_env_z3ed"));
  project::YazeProject model;
  model.filepath = (temp.path / "env.yaze").string();
  const char* previous = std::getenv("OOS_Z3ED_BIN");
  const std::optional<std::string> saved =
      previous == nullptr ? std::nullopt : std::optional<std::string>(previous);

  ASSERT_EQ(setenv("OOS_Z3ED_BIN", "/caller/z3ed", 1), 0);
  const auto caller_set = BuildProjectCommandEnvironment(model, "");
  ASSERT_EQ(unsetenv("OOS_Z3ED_BIN"), 0);
  const auto caller_unset = BuildProjectCommandEnvironment(model, "");
  if (saved.has_value()) {
    setenv("OOS_Z3ED_BIN", saved->c_str(), 1);
  }

  ASSERT_TRUE(caller_set.ok()) << caller_set.status();
  EXPECT_EQ(caller_set->count("OOS_Z3ED_BIN"), 0u)
      << "the child inherits the caller's z3ed unchanged";
  ASSERT_TRUE(caller_unset.ok()) << caller_unset.status();
  const auto executable = util::PlatformPaths::GetExecutablePath();
  ASSERT_TRUE(executable.ok()) << executable.status();
  const auto companion = FindCompanionZ3edPath(*executable);
  if (companion.empty()) {
    EXPECT_EQ(caller_unset->count("OOS_Z3ED_BIN"), 0u);
  } else {
    EXPECT_EQ(caller_unset->at("OOS_Z3ED_BIN"), companion);
  }
}

TEST(EditorManagerProjectActionsTest,
     StartupSeedsCheckoutRecentsOnlyWithoutAppDataOverride) {
  ScopedTempDir home(MakeTempDir("yaze_recents_seed_home"));
  const auto checkout = home.path / "src" / "hobby" / "oracle-of-secrets";
  std::filesystem::create_directories(checkout);
  const auto checkout_project = (checkout / "Oracle-of-Secrets.yaze").string();
  std::ofstream(checkout_project) << "[project]\n";

  const auto saved = [](const char* name) -> std::optional<std::string> {
    const char* value = std::getenv(name);
    return value == nullptr ? std::nullopt : std::optional<std::string>(value);
  };
  const auto saved_home = saved("HOME");
  const auto saved_app_data = saved("YAZE_APP_DATA_DIR");
  ASSERT_TRUE(saved_app_data.has_value())
      << "the test runner sets an isolated YAZE_APP_DATA_DIR";
  auto& recent = project::RecentFilesManager::GetInstance();
  const auto saved_recent = recent.GetRecentFiles();
  absl::Cleanup restore = [&] {
    if (saved_home.has_value()) {
      setenv("HOME", saved_home->c_str(), 1);
    } else {
      unsetenv("HOME");
    }
    setenv("YAZE_APP_DATA_DIR", saved_app_data->c_str(), 1);
    recent.Clear();
    for (auto it = saved_recent.rbegin(); it != saved_recent.rend(); ++it) {
      recent.AddFile(*it);
    }
  };
  ASSERT_EQ(setenv("HOME", home.path.c_str(), 1), 0);

  const auto startup_recents = [&] {
    ScopedImGuiContext imgui;
    auto renderer = std::make_unique<gfx::NullRenderer>();
    auto manager = std::make_unique<EditorManager>();
    recent.Clear();
    ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
    return recent.GetRecentFiles();
  };
  const auto contains_checkout = [&](const std::vector<std::string>& files) {
    return std::find(files.begin(), files.end(), checkout_project) !=
           files.end();
  };

  EXPECT_FALSE(contains_checkout(startup_recents()))
      << "an isolated app-data root keeps the checkout out of recents";

  ASSERT_EQ(unsetenv("YAZE_APP_DATA_DIR"), 0);
  EXPECT_TRUE(contains_checkout(startup_recents()))
      << "normal startup still offers the local Oracle checkout";
}
#endif  // _WIN32

TEST(EditorManagerProjectActionsTest,
     BuildEnvironmentUsesRelocatedProjectContextWithoutChangingRequest) {
  ScopedTempDir temp(MakeTempDir("yaze_project_build_context"));
  const auto original = temp.path / "original";
  const auto relocated = temp.path / "copy with 'quotes'";
  std::filesystem::create_directories(original / "code folder");
  std::filesystem::create_directories(relocated);
  const auto original_project = original / "original.yaze";
  const auto copied_project = relocated / "copy.yaze";
  const auto rom = original / "source.sfc";
  const auto terrain = original / "terrain.json";
  const auto request = original / "request.json";
  WriteRomFile(rom);
  std::ofstream(terrain) << "terrain context canary";
  std::ofstream(request) << "request context canary";
  project::YazeProject model;
  model.name = "Build context";
  model.filepath = original_project.string();
  model.rom_filename = rom.string();
  model.code_folder = (original / "code folder").string();
  model.lyra_terrain_file = terrain.string();
  model.lyra_build_request_file = request.string();
  model.build_script = "./build_context.sh";
  ASSERT_OK(model.Save());
  ASSERT_OK(model.Open(original_project.string()));
  const auto original_bytes = ReadFile(original_project);
  ASSERT_OK(model.SaveAs(copied_project.string()));
  ASSERT_EQ(model.lyra_build_request_file, request.string());

  // A context canary is deliberately not an admitted expanded build. Exercise
  // environment construction directly; process/receipt admission has separate
  // real saved-project controls and must not accept this fake request.
  const auto environment = BuildProjectCommandEnvironment(model, rom.string());
  ASSERT_TRUE(environment.ok()) << environment.status();
  EXPECT_EQ(environment->at("YAZE_PROJECT_FILE"), copied_project.string());
  EXPECT_EQ(environment->at("YAZE_PROJECT_CODE_FOLDER"),
            (original / "code folder").string());
  EXPECT_EQ(environment->at("YAZE_PROJECT_ROM"), rom.string());
  EXPECT_EQ(environment->at("YAZE_LYRA_TERRAIN_FILE"), terrain.string());
  EXPECT_EQ(environment->at("OOS_LYRA_PROJECT"), copied_project.string());
  EXPECT_EQ(environment->at("OOS_LYRA_REQUEST"), request.string());

  model.code_folder.clear();
  model.rom_filename.clear();
  model.lyra_terrain_file.clear();
  model.lyra_build_request_file.clear();
  const auto empty_bindings =
      BuildProjectCommandEnvironment(model, rom.string());
  ASSERT_TRUE(empty_bindings.ok()) << empty_bindings.status();
  for (const char* key :
       {"YAZE_PROJECT_CODE_FOLDER", "YAZE_PROJECT_ROM",
        "YAZE_LYRA_TERRAIN_FILE", "OOS_LYRA_PROJECT", "OOS_LYRA_REQUEST"}) {
    EXPECT_EQ(empty_bindings->at(key), "") << key;
  }
  EXPECT_EQ(ReadFile(original_project), original_bytes);
  EXPECT_EQ(ReadFile(request), "request context canary");
  EXPECT_EQ(ReadFile(terrain), "terrain context canary");
}

TEST(EditorManagerProjectActionsTest,
     BuildCurrentProjectFallsBackToManifestBuildScript) {
#ifdef _WIN32
  GTEST_SKIP() << "Test uses #!/bin/sh shebang + chmod exec, POSIX-only";
#else
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  ScopedTempDir temp_dir(MakeTempDir("yaze_build_manifest_script"));
  const auto project_path = temp_dir.path / "project.yaze";
  const auto marker_path = temp_dir.path / "manifest.marker";
  const auto script_path = temp_dir.path / "manifest_build.sh";
  const auto manifest_path = temp_dir.path / "hack_manifest.json";
  WriteRomFile(temp_dir.path / "source.sfc");

  {
    std::ofstream script(script_path);
    ASSERT_TRUE(script.is_open());
    script << "#!/bin/sh\n";
    script << "printf 'manifest-build' > manifest.marker\n";
  }
  std::filesystem::permissions(script_path,
                               std::filesystem::perms::owner_exec |
                                   std::filesystem::perms::owner_read |
                                   std::filesystem::perms::owner_write,
                               std::filesystem::perm_options::add);
  {
    std::ofstream manifest(manifest_path);
    ASSERT_TRUE(manifest.is_open());
    manifest << R"json(
{
  "manifest_version": 2,
  "hack_name": "Generic Hack",
  "build_pipeline": {
    "build_script": "./manifest_build.sh"
  }
}
)json";
  }

  auto* project = manager->GetCurrentProject();
  ASSERT_NE(project, nullptr);
  project->name = "BuildManifestScript";
  project->filepath = project_path.string();
  project->rom_filename = (project_path.parent_path() / "source.sfc").string();
  project->build_script.clear();
  project->hack_manifest_file = "hack_manifest.json";
  ASSERT_OK(SaveProjectFixture(*project));
  ASSERT_OK(manager->OpenRomOrProject(project_path.string()));

  ASSERT_OK(manager->BuildCurrentProject());
  ASSERT_TRUE(std::filesystem::exists(marker_path));
  EXPECT_EQ(ReadFile(marker_path), "manifest-build");
#endif  // _WIN32
}

TEST(EditorManagerProjectActionsTest,
     BuildRefusesUnsavedRomBeforeStartingConfiguredScript) {
#ifdef _WIN32
  GTEST_SKIP() << "Test uses #!/bin/sh shebang + chmod exec, POSIX-only";
#else
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  ScopedTempDir temp_dir(MakeTempDir("yaze_build_unsaved_rom"));
  const auto rom_path = temp_dir.path / "source.sfc";
  const auto marker_path = temp_dir.path / "build.marker";
  const auto script_path = temp_dir.path / "build_ok.sh";
  WriteRomFile(rom_path);
  {
    std::ofstream script(script_path);
    ASSERT_TRUE(script.is_open());
    script << "#!/bin/sh\nprintf 'built' > build.marker\n";
  }
  std::filesystem::permissions(
      script_path,
      std::filesystem::perms::owner_exec | std::filesystem::perms::owner_read,
      std::filesystem::perm_options::add);

  const auto project_path = temp_dir.path / "project.yaze";
  auto* project = manager->GetCurrentProject();
  ASSERT_NE(project, nullptr);
  project->name = "BuildUnsavedRom";
  project->filepath = project_path.string();
  project->rom_filename = (project_path.parent_path() / "source.sfc").string();
  project->build_script = "./build_ok.sh";
  ASSERT_OK(SaveProjectFixture(*project));
  ASSERT_OK(manager->OpenRomOrProject(project_path.string()));
  ASSERT_NE(manager->GetCurrentRom(), nullptr);
  ASSERT_OK(manager->GetCurrentRom()->WriteByte(0x1234, 0xA5));

  const auto status = manager->BuildCurrentProject();
  EXPECT_EQ(status.code(), absl::StatusCode::kFailedPrecondition);
  EXPECT_NE(std::string(status.message()).find("Save project and ROM changes"),
            std::string::npos);
  EXPECT_FALSE(std::filesystem::exists(marker_path));
#endif
}

TEST(EditorManagerProjectActionsTest,
     BuildRefusesSavedCopyWhenProjectStillNamesOriginalRom) {
#ifdef _WIN32
  GTEST_SKIP() << "Test uses #!/bin/sh shebang + chmod exec, POSIX-only";
#else
  const auto original_flags = core::FeatureFlags::get();
  const auto restore_flags =
      absl::MakeCleanup([&] { core::FeatureFlags::get() = original_flags; });
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  ScopedTempDir temp_dir(MakeTempDir("yaze_build_saved_copy"));
  const auto rom_path = temp_dir.path / "source.sfc";
  const auto copy_path = temp_dir.path / "saved-copy.sfc";
  const auto marker_path = temp_dir.path / "build.marker";
  const auto script_path = temp_dir.path / "build_ok.sh";
  WriteRomFile(rom_path);
  {
    std::ofstream script(script_path);
    ASSERT_TRUE(script.is_open());
    script << "#!/bin/sh\nprintf 'built' > build.marker\n";
  }
  std::filesystem::permissions(
      script_path,
      std::filesystem::perms::owner_exec | std::filesystem::perms::owner_read,
      std::filesystem::perm_options::add);

  const auto project_path = temp_dir.path / "project.yaze";
  auto* project = manager->GetCurrentProject();
  ASSERT_NE(project, nullptr);
  project->name = "BuildSavedCopy";
  project->filepath = project_path.string();
  project->rom_filename = (project_path.parent_path() / "source.sfc").string();
  project->build_script = "./build_ok.sh";
  ASSERT_OK(SaveProjectFixture(*project));
  ASSERT_OK(manager->OpenRomOrProject(project_path.string()));
  ASSERT_OK(manager->BuildCurrentProject());
  ASSERT_TRUE(std::filesystem::exists(marker_path));
  ASSERT_TRUE(std::filesystem::remove(marker_path));

  // This synthetic ROM tests Save As binding, not asset serialization. The
  // Oracle acceptance tests below exercise the actual build inputs separately.
  auto& flags = core::FeatureFlags::get();
  flags.kSaveDungeonMaps = flags.kSaveGraphicsSheet = flags.kSaveMessages =
      false;
  flags.kSaveAllPalettes = flags.kSaveGfxGroups = false;
  flags.dungeon = {.kSaveObjects = false,
                   .kSaveSprites = false,
                   .kSaveRoomHeaders = false,
                   .kSaveTorches = false,
                   .kSavePits = false,
                   .kSaveBlocks = false,
                   .kSaveCollision = false,
                   .kSaveWaterFillZones = false,
                   .kSaveChests = false,
                   .kSavePotItems = false,
                   .kSaveEntrances = false,
                   .kSavePalettes = false};
  flags.overworld.kSaveOverworldMaps = false;
  flags.overworld.kSaveOverworldEntrances = false;
  flags.overworld.kSaveOverworldExits = false;
  flags.overworld.kSaveOverworldItems = false;
  flags.overworld.kSaveOverworldProperties = false;
  flags.overworld.kSaveOverworldSprites = false;
  manager->user_settings().prefs().backup_before_save = false;
  ASSERT_OK(manager->SaveRomAs(copy_path.string()));
  ASSERT_TRUE(std::filesystem::exists(copy_path));
  const auto status = manager->BuildCurrentProject();
  EXPECT_EQ(status.code(), absl::StatusCode::kFailedPrecondition);
  EXPECT_NE(std::string(status.message()).find("Build source mismatch"),
            std::string::npos);
  EXPECT_FALSE(std::filesystem::exists(marker_path));
#endif
}

TEST(EditorManagerProjectActionsTest,
     BuildRefusesMissingManifestFallbackBeforeStartingProcess) {
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  ScopedTempDir temp_dir(MakeTempDir("yaze_build_missing_manifest_script"));
  const auto project_path = temp_dir.path / "project.yaze";
  const auto manifest_path = temp_dir.path / "hack_manifest.json";
  WriteRomFile(temp_dir.path / "source.sfc");
  {
    std::ofstream manifest(manifest_path);
    ASSERT_TRUE(manifest.is_open());
    manifest << R"json(
{
  "manifest_version": 2,
  "hack_name": "Editor-only fixture",
  "build_pipeline": {
    "build_script": "Scripts/Build/build_rom.sh"
  }
}
)json";
  }
  auto* project = manager->GetCurrentProject();
  ASSERT_NE(project, nullptr);
  project->name = "EditorOnlyProject";
  project->filepath = project_path.string();
  project->rom_filename = (project_path.parent_path() / "source.sfc").string();
  project->build_script.clear();
  project->hack_manifest_file = "hack_manifest.json";
  ASSERT_OK(SaveProjectFixture(*project));
  ASSERT_OK(manager->OpenRomOrProject(project_path.string()));

  manager->QueueBuildCurrentProject();
  const auto status = ContentRegistry::Context::build_workflow_status();
  EXPECT_EQ(status.summary, "Build unavailable");
  EXPECT_NE(status.detail.find("Manifest build script is unavailable"),
            std::string::npos);
}

TEST(EditorManagerProjectActionsTest,
     BuildRefusesManifestDevelopmentRomMismatchBeforeProcess) {
#ifdef _WIN32
  GTEST_SKIP() << "Test uses #!/bin/sh shebang + chmod exec, POSIX-only";
#else
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  ScopedTempDir temp_dir(MakeTempDir("yaze_build_manifest_source"));
  const auto project_path = temp_dir.path / "project.yaze";
  const auto manifest_path = temp_dir.path / "hack_manifest.json";
  const auto marker_path = temp_dir.path / "build.marker";
  const auto script_path = temp_dir.path / "build_ok.sh";
  WriteRomFile(temp_dir.path / "source.sfc");
  {
    std::ofstream manifest(manifest_path);
    ASSERT_TRUE(manifest.is_open());
    manifest << R"json(
{
  "manifest_version": 2,
  "hack_name": "Manifest source fixture",
  "build_pipeline": {
    "dev_rom": "other.sfc",
    "build_script": "./build_ok.sh"
  }
}
)json";
  }
  {
    std::ofstream script(script_path);
    ASSERT_TRUE(script.is_open());
    script << "#!/bin/sh\nprintf 'built' > build.marker\n";
  }
  std::filesystem::permissions(
      script_path,
      std::filesystem::perms::owner_exec | std::filesystem::perms::owner_read,
      std::filesystem::perm_options::add);

  auto* project = manager->GetCurrentProject();
  ASSERT_NE(project, nullptr);
  project->name = "ManifestSourceMismatch";
  project->filepath = project_path.string();
  project->rom_filename = (project_path.parent_path() / "source.sfc").string();
  project->build_script.clear();
  project->hack_manifest_file = "hack_manifest.json";
  ASSERT_OK(SaveProjectFixture(*project));
  ASSERT_OK(manager->OpenRomOrProject(project_path.string()));

  const auto status = manager->BuildCurrentProject();
  EXPECT_EQ(status.code(), absl::StatusCode::kFailedPrecondition);
  EXPECT_NE(std::string(status.message()).find("manifest development ROM"),
            std::string::npos);
  EXPECT_FALSE(std::filesystem::exists(marker_path));
#endif
}

TEST(EditorManagerProjectActionsTest,
     BuildRefusesLiveProjectPanelAndRawProjectFileDraft) {
#ifdef _WIN32
  GTEST_SKIP() << "Test uses #!/bin/sh shebang + chmod exec, POSIX-only";
#else
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  ScopedTempDir temp_dir(MakeTempDir("yaze_build_live_project_drafts"));
  const auto rom_path = temp_dir.path / "source.sfc";
  const auto project_path = temp_dir.path / "project.yaze";
  const auto marker_path = temp_dir.path / "build.marker";
  const auto script_path = temp_dir.path / "build_ok.sh";
  WriteRomFile(rom_path);
  {
    std::ofstream project(project_path);
    ASSERT_TRUE(project.is_open());
    project << ProjectFileContents("Build Draft", rom_path)
            << "[build]\nbuild_script=./build_ok.sh\n";
  }
  {
    std::ofstream script(script_path);
    ASSERT_TRUE(script.is_open());
    script << "#!/bin/sh\nprintf 'built' > build.marker\n";
  }
  std::filesystem::permissions(
      script_path,
      std::filesystem::perms::owner_exec | std::filesystem::perms::owner_read,
      std::filesystem::perm_options::add);

  ASSERT_OK(manager->OpenRomOrProject(project_path.string()));
  auto* session = manager->session_coordinator()->GetActiveRomSession();
  ASSERT_NE(session, nullptr);
  auto* panel = manager->project_management_panel();
  ASSERT_NE(panel, nullptr);
  EXPECT_FALSE(session->project_dirty);
  panel->SetProjectDirty(true);
  EXPECT_FALSE(session->project_dirty);

  const auto panel_status = manager->BuildCurrentProject();
  EXPECT_EQ(panel_status.code(), absl::StatusCode::kFailedPrecondition);
  EXPECT_NE(
      std::string(panel_status.message()).find("unsaved project settings"),
      std::string::npos);
  EXPECT_FALSE(std::filesystem::exists(marker_path));

  panel->SetProjectDirty(false);
  manager->ShowProjectFileEditor();
  auto* raw_editor = manager->project_file_editor();
  ASSERT_NE(raw_editor, nullptr);
  MakeModifiedProjectDraft(raw_editor, manager->GetCurrentProject(),
                           ProjectFileContents("Unsaved Raw Draft", rom_path));
  EXPECT_FALSE(session->project_file_editor_state.modified);

  manager->QueueBuildCurrentProject();
  const auto build_status = ContentRegistry::Context::build_workflow_status();
  EXPECT_EQ(build_status.summary, "Build unavailable");
  EXPECT_NE(build_status.detail.find("unsaved project-file draft"),
            std::string::npos);
  EXPECT_FALSE(std::filesystem::exists(marker_path));
#endif
}

TEST(EditorManagerProjectActionsTest,
     RunCurrentProjectPrefersManifestPatchedRomAndReloadsEmulator) {
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  ScopedTempDir temp_dir(MakeTempDir("yaze_run_project_output"));
  const auto project_path = temp_dir.path / "project.yaze";
  const auto source_rom = temp_dir.path / "editing_source.sfc";
  const auto valid_rom = temp_dir.path / "patched_valid.sfc";
  const auto manifest_path = temp_dir.path / "hack_manifest.json";
  const auto build_artifact = temp_dir.path / "run_target_artifact.sfc";
  const auto script_path = temp_dir.path / "build_run.sh";
  WriteRomFile(source_rom, "EDITING SOURCE ROM");
  WriteRomFile(build_artifact, "RUN TARGET ROM");
  WriteRomFile(valid_rom, "STALE RUN OUTPUT");
  {
    std::ofstream manifest(manifest_path);
    ASSERT_TRUE(manifest.is_open());
    manifest << R"json(
{
  "manifest_version": 2,
  "hack_name": "Generic Hack",
  "build_pipeline": {
    "patched_rom": "patched_valid.sfc"
  }
}
)json";
  }
  {
    std::ofstream script(script_path);
    ASSERT_TRUE(script.is_open());
    script << "#!/bin/sh\n";
    script << CopyCommand(build_artifact, valid_rom) << "\n";
  }
  std::filesystem::permissions(script_path,
                               std::filesystem::perms::owner_exec |
                                   std::filesystem::perms::owner_read |
                                   std::filesystem::perms::owner_write,
                               std::filesystem::perm_options::add);
  const auto source_sha256 = core::ComputeSourceArtifactFileSha256(source_rom);
  ASSERT_TRUE(source_sha256.ok()) << source_sha256.status();
  const auto target_sha256 =
      core::ComputeSourceArtifactFileSha256(build_artifact);
  ASSERT_TRUE(target_sha256.ok()) << target_sha256.status();
  ASSERT_NE(*source_sha256, *target_sha256);

  auto* project = manager->GetCurrentProject();
  ASSERT_NE(project, nullptr);
  project->name = "RunProjectOutput";
  project->filepath = project_path.string();
  project->rom_filename = source_rom.string();
  project->build_target = "missing_output.sfc";
  project->hack_manifest_file = "hack_manifest.json";
#ifdef _WIN32
  project->build_script = CopyCommand(build_artifact, valid_rom);
#else
  project->build_script = "./build_run.sh";
#endif
  ASSERT_OK(SaveProjectFixture(*project));
  ASSERT_OK(manager->OpenRomOrProject(project_path.string()));
  ASSERT_OK(manager->BuildCurrentProject());
  ASSERT_OK(manager->RunCurrentProject());
  EXPECT_TRUE(manager->emulator().is_snes_initialized());
  EXPECT_TRUE(manager->emulator().running());
  ASSERT_NE(manager->ui_coordinator(), nullptr);
  EXPECT_TRUE(manager->ui_coordinator()->IsEmulatorVisible());
  const auto status = ContentRegistry::Context::run_workflow_status();
  EXPECT_EQ(status.state, ProjectWorkflowState::kSuccess);
  EXPECT_EQ(std::filesystem::path(status.detail), valid_rom);
  const auto loaded_sha256 =
      LoadedLoRomSha256(*manager, std::filesystem::file_size(valid_rom));
  EXPECT_EQ(loaded_sha256, *target_sha256);
  EXPECT_NE(loaded_sha256, *source_sha256);
  EXPECT_EQ(std::filesystem::path(manager->GetCurrentRom()->filename()),
            source_rom);
  const auto source_after = core::ComputeSourceArtifactFileSha256(source_rom);
  ASSERT_TRUE(source_after.ok()) << source_after.status();
  EXPECT_EQ(*source_after, *source_sha256);

  const auto& history = manager->toast_manager()->GetHistory();
  ASSERT_FALSE(history.empty());
  EXPECT_NE(history.front().message.find("patched_valid.sfc"),
            std::string::npos);
}

// A copied project keeps the original folder's manifest, whose absolute
// development and patched ROM paths name the original checkout. Build and Run
// must resolve the copy's own build target, never the original output.
TEST(EditorManagerProjectActionsTest,
     RunCurrentProjectUsesBuildTargetWhenManifestDescribesOtherSource) {
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  ScopedTempDir temp_dir(MakeTempDir("yaze_run_copied_project_output"));
  const auto original = temp_dir.path / "original";
  const auto copy = temp_dir.path / "copy";
  std::filesystem::create_directories(original);
  std::filesystem::create_directories(copy);
  const auto original_rom = original / "rom.sfc";
  const auto original_output = original / "patched.sfc";
  const auto copy_rom = copy / "rom.sfc";
  const auto copy_output = copy / "patched.sfc";
  const auto build_artifact = copy / "artifact.sfc";
  const auto script_path = copy / "build_run.sh";
  WriteRomFile(original_rom, "ORIGINAL SOURCE ROM");
  WriteRomFile(original_output, "ORIGINAL OUTPUT ROM");
  WriteRomFile(copy_rom, "COPY SOURCE ROM");
  WriteRomFile(build_artifact, "COPY BUILT ROM");
  {
    nlohmann::json manifest = {{"manifest_version", 2},
                               {"hack_name", "Copied Hack"},
                               {"build_pipeline",
                                {{"dev_rom", original_rom.string()},
                                 {"patched_rom", original_output.string()}}}};
    std::ofstream out(copy / "hack_manifest.json");
    ASSERT_TRUE(out.is_open());
    out << manifest.dump(2);
  }
  {
    std::ofstream script(script_path);
    ASSERT_TRUE(script.is_open());
    script << "#!/bin/sh\n";
    script << CopyCommand(build_artifact, copy_output) << "\n";
  }
  std::filesystem::permissions(script_path,
                               std::filesystem::perms::owner_exec |
                                   std::filesystem::perms::owner_read |
                                   std::filesystem::perms::owner_write,
                               std::filesystem::perm_options::add);
  const auto original_output_sha =
      core::ComputeSourceArtifactFileSha256(original_output);
  ASSERT_TRUE(original_output_sha.ok()) << original_output_sha.status();
  const auto artifact_sha =
      core::ComputeSourceArtifactFileSha256(build_artifact);
  ASSERT_TRUE(artifact_sha.ok()) << artifact_sha.status();

  const auto project_path = copy / "project.yaze";
  auto* project = manager->GetCurrentProject();
  ASSERT_NE(project, nullptr);
  project->name = "CopiedProject";
  project->filepath = project_path.string();
  project->rom_filename = copy_rom.string();
  project->build_target = "patched.sfc";
  project->hack_manifest_file = "hack_manifest.json";
#ifdef _WIN32
  project->build_script = CopyCommand(build_artifact, copy_output);
#else
  project->build_script = "./build_run.sh";
#endif
  ASSERT_OK(SaveProjectFixture(*project));
  ASSERT_OK(manager->OpenRomOrProject(project_path.string()));
  ASSERT_TRUE(manager->GetCurrentProject()->hack_manifest.loaded());
  ASSERT_OK(manager->BuildCurrentProject());
  ASSERT_OK(manager->RunCurrentProject());
  const auto status = ContentRegistry::Context::run_workflow_status();
  EXPECT_EQ(status.state, ProjectWorkflowState::kSuccess);
  EXPECT_EQ(std::filesystem::path(status.detail), copy_output);
  EXPECT_EQ(
      LoadedLoRomSha256(*manager, std::filesystem::file_size(copy_output)),
      *artifact_sha);
  const auto original_after =
      core::ComputeSourceArtifactFileSha256(original_output);
  ASSERT_TRUE(original_after.ok()) << original_after.status();
  EXPECT_EQ(*original_after, *original_output_sha);
}

TEST(EditorManagerProjectActionsTest,
     BuildRefusesForeignManifestOutputWithoutBuildTarget) {
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  ScopedTempDir temp_dir(MakeTempDir("yaze_run_foreign_manifest_output"));
  const auto copy_rom = temp_dir.path / "rom.sfc";
  const auto marker_path = temp_dir.path / "build.marker";
  const auto script_path = temp_dir.path / "build_ok.sh";
  WriteRomFile(copy_rom, "COPY SOURCE ROM");
  // The original checkout still exists, as it does for a real copied project.
  std::filesystem::create_directories(temp_dir.path / "elsewhere");
  WriteRomFile(temp_dir.path / "elsewhere" / "rom.sfc", "ORIGINAL SOURCE ROM");
  {
    nlohmann::json manifest = {
        {"manifest_version", 2},
        {"hack_name", "Copied Hack"},
        {"build_pipeline",
         {{"dev_rom", (temp_dir.path / "elsewhere" / "rom.sfc").string()},
          {"patched_rom",
           (temp_dir.path / "elsewhere" / "patched.sfc").string()}}}};
    std::ofstream out(temp_dir.path / "hack_manifest.json");
    ASSERT_TRUE(out.is_open());
    out << manifest.dump(2);
  }
  {
    std::ofstream script(script_path);
    ASSERT_TRUE(script.is_open());
    script << "#!/bin/sh\nprintf 'built' > build.marker\n";
  }
  std::filesystem::permissions(
      script_path,
      std::filesystem::perms::owner_exec | std::filesystem::perms::owner_read,
      std::filesystem::perm_options::add);

  const auto project_path = temp_dir.path / "project.yaze";
  auto* project = manager->GetCurrentProject();
  ASSERT_NE(project, nullptr);
  project->name = "CopiedProjectNoTarget";
  project->filepath = project_path.string();
  project->rom_filename = copy_rom.string();
  project->hack_manifest_file = "hack_manifest.json";
  project->build_script = "./build_ok.sh";
  ASSERT_OK(SaveProjectFixture(*project));
  ASSERT_OK(manager->OpenRomOrProject(project_path.string()));
  ASSERT_TRUE(manager->GetCurrentProject()->hack_manifest.loaded());
  const auto status = manager->BuildCurrentProject();
  EXPECT_EQ(status.code(), absl::StatusCode::kFailedPrecondition);
  EXPECT_NE(std::string(status.message()).find("Run target mismatch"),
            std::string::npos)
      << status.message();
  EXPECT_FALSE(std::filesystem::exists(marker_path));
}

// These synthetic receipts exercise the existing Build/Run consumer contract.
// They do not establish an Oracle allocation grant or compiled gameplay proof.
struct ExpandedRunFixture {
  using Json = nlohmann::json;
  EditorManager& manager;
  std::filesystem::path root, project, source, stale, target, seed, request;
  std::filesystem::path producer, proof, prepare, verification, build_receipt;
  std::filesystem::path symbols, ledger, editor, verifier, source_binding;
  std::filesystem::path context, save_receipt, snapshot, staged;
  Json request_json, prepare_json, verification_json, build_json;
  static constexpr uint64_t kGeneration = 7;
  static constexpr char kOperation[] = "y12b-native-save";

  // Evidence records canonical paths; macOS temp_directory_path() is a
  // symlink (/var -> /private/var).
  ExpandedRunFixture(EditorManager& owner, const std::filesystem::path& folder)
      : manager(owner),
        root(std::filesystem::weakly_canonical(folder)),
        project(root / "project.yaze"),
        source(root / "editing.sfc"),
        stale(root / "stale.sfc"),
        target(root / "engine" / "Roms" / "generation-7" / "oos168x.sfc"),
        seed(root / "candidate.sfc"),
        request(root / "snapshot" / "request.json"),
        producer(root / "producer.json"),
        proof(root / "future" / "proof.json"),
        prepare(root / "engine" / "Data" / "Generated" / "lyra_project" /
                "prepare.json"),
        verification(target.parent_path() / "oos168x.lyra-verification.json"),
        build_receipt(target.parent_path() / "oos168x.build.json"),
        symbols(target.parent_path() / "oos168x.sym"),
        ledger(root / "engine" / "Config" / "allocation_ownership.json"),
        editor(root / "selected-editor.bin"),
        verifier(root / "selected-z3ed.bin"),
        source_binding(root / "engine" / "Oracle_main.asm"),
        save_receipt(root / "project.yaze.native-save.json"),
        snapshot(root / "snapshot"),
        staged(root / "staged") {}

  static std::string Text(const std::filesystem::path& path) {
    const auto utf8 = path.generic_u8string();
    return std::string(utf8.begin(), utf8.end());
  }
  static void Write(const std::filesystem::path& path,
                    const std::string& bytes) {
    std::filesystem::create_directories(path.parent_path());
    std::ofstream output(path, std::ios::binary);
    ASSERT_TRUE(output.is_open()) << path;
    output.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    ASSERT_TRUE(output.good()) << path;
  }
  static void WriteJson(const std::filesystem::path& path, const Json& value) {
    Write(path, value.dump(2) + "\n");
  }
  static Json Binding(const std::filesystem::path& path,
                      const std::filesystem::path& bytes_from = {}) {
    const auto& bytes_path = bytes_from.empty() ? path : bytes_from;
    const auto digest = core::ComputeSourceArtifactFileSha256(bytes_path);
    EXPECT_TRUE(digest.ok()) << digest.status();
    return {{"path", Text(path)}, {"sha256", digest.ok() ? *digest : ""}};
  }
  static Json Artifact(const std::filesystem::path& path,
                       const std::filesystem::path& bytes_from = {}) {
    auto row = Binding(path, bytes_from);
    row["size"] =
        std::filesystem::file_size(bytes_from.empty() ? path : bytes_from);
    return row;
  }
  static Json SaveArtifact(const std::string& role,
                           const std::filesystem::path& path) {
    auto row = Binding(path);
    row["role"] = role;
    row["bytes"] = std::filesystem::file_size(path);
    return row;
  }

  void Initialize() {
    WriteRomFile(source, "EDITING SOURCE");
    WriteRomFile(stale, "STALE MANIFEST");
    WriteRomFile(seed, "GENERATION SEVEN");
    std::filesystem::resize_file(seed, 0x400000);
    std::filesystem::create_directories(staged);
    std::filesystem::create_directories(target.parent_path());
    Write(editor, "selected editor fixture\n");
    Write(verifier, "selected verifier fixture\n");
    Write(source_binding, "; selected source fixture\n");
    Write(ledger, "{}\n");
    const auto terrain = root / "terrain.json";
    Write(terrain, "{}\n");
    WriteJson(root / "hack_manifest.json",
              {{"manifest_version", 2},
               {"hack_name", "Run target fixture"},
               {"build_pipeline", {{"patched_rom", "stale.sfc"}}}});
    auto* model = manager.GetCurrentProject();
    ASSERT_NE(model, nullptr);
    model->name = "Expanded Run generation";
    model->filepath = project.string();
    model->rom_filename = source.string();
    model->code_folder = (root / "engine").string();
    model->lyra_terrain_file = terrain.string();
    model->lyra_build_request_file = request.string();
    model->native_save_producer_file = producer.string();
    model->native_save_transfer_proof_file = proof.string();
    model->native_save_receipt_file = (root / "legacy-receipt.json").string();
    model->build_target = target.string();
    model->hack_manifest_file = (root / "hack_manifest.json").string();
#ifdef _WIN32
    model->build_script = "build-fixture.cmd";
#else
    model->build_script = "sh build-fixture.sh";
#endif
    // Opening a real project assigns its persistent identity before Save.
    // Normalize this in-memory fixture through the same parser before hashing.
    const auto descriptor = model->SerializeToString();
    ASSERT_TRUE(descriptor.ok()) << descriptor.status();
    ASSERT_OK(model->LoadFromString(*descriptor, project.string()));
    ASSERT_TRUE(SessionCoordinator::PathsReferToSameBackingFile(
        model->hack_manifest_file, (root / "hack_manifest.json").string()));
    ASSERT_OK(model->Save());
    const Json producer_identity{
        {"kind", "yaze.native_save_producer_identity.v1"},
        {"source_head", std::string(40, 'a')},
        {"editor", Binding(editor)},
        {"verifier", Binding(verifier)},
        {"source_bindings", Json::array({Binding(source_binding)})}};
    WriteJson(producer, producer_identity);
    const auto producer_artifact = SaveArtifact("producer", editor);
    WriteJson(save_receipt,
              {{"kind", "yaze.native_save.v1"},
               {"generation", kGeneration},
               {"operation_id", kOperation},
               {"operation", "save"},
               {"receipt_path", Text(save_receipt)},
               {"bindings_complete", true},
               {"binding_errors", Json::array()},
               {"artifacts", Json::array({SaveArtifact("project", project),
                                          SaveArtifact("rom", source),
                                          SaveArtifact("sidecar", terrain),
                                          producer_artifact})}});
    auto native_context =
        core::GetNativeSaveContext(source.string(), project.string());
    ASSERT_TRUE(native_context.ok()) << native_context.status();
    context = native_context->path;
    WriteJson(context,
              {{"kind", "yaze.native_save_context.v1"},
               {"editing_source_path", native_context->editing_source_path},
               {"project_path", native_context->project_path},
               {"rom_path", Text(source)},
               {"producer", producer_artifact},
               {"state", "committed"},
               {"native_commit",
                {{"receipt_path", Text(save_receipt)},
                 {"generation", kGeneration},
                 {"operation_id", kOperation}}}});
    Json live_inputs{{"project", Binding(project)},
                     {"rom", Binding(source)},
                     {"terrain", Binding(terrain)}};
    Json snapshot_inputs = Json::object();
    for (const auto& [role, row] : live_inputs.items()) {
      const auto copy = snapshot / (role + ".snapshot");
      std::filesystem::create_directories(copy.parent_path());
      std::filesystem::copy_file(
          std::filesystem::u8path(row.at("path").get<std::string>()), copy);
      snapshot_inputs[role] = Binding(copy);
    }
    for (const auto& [name, original] :
         std::vector<std::pair<std::string, std::filesystem::path>>{
             {"native-save.json", save_receipt},
             {"producer.json", producer},
             {"context.json", context}}) {
      std::filesystem::copy_file(original, snapshot / name);
    }
    Write(snapshot / "observation.json", "{}\n");
    const auto execution = snapshot / "native-verification.json";
    WriteJson(
        execution,
        {{"kind", "yaze.lyra_verify_project_execution.v1"},
         {"binary", Binding(verifier)},
         {"source_bindings", producer_identity["source_bindings"]},
         {"generation", kGeneration},
         {"operation_id", kOperation},
         {"save_receipt", Binding(save_receipt)},
         {"save_context", Binding(context)},
         {"source_rom_sha256", Binding(source)["sha256"]},
         {"exit_code", 0},
         {"command", Json::array({Text(verifier), "lyra-verify-project",
                                  "--project-context=" + Text(project),
                                  "--rom=" + Text(source), "--format=json"})},
         {"observation", Binding(snapshot / "observation.json")}});
    const Json target_row{{"path", Text(target)},
                          {"size", 0x400000},
                          {"role", "compiled_candidate"},
                          {"native_serializer_after_compile", "forbidden"}};
    request_json = {{"kind", "lyra.current_save_transfer_request.v1"},
                    {"live",
                     {{"project", Text(project)},
                      {"inputs", live_inputs},
                      {"producer", Binding(producer)},
                      {"producer_identity", producer_identity},
                      {"save_receipt", Binding(save_receipt)},
                      {"save_context", Binding(context)},
                      {"generation", kGeneration},
                      {"operation_id", kOperation},
                      {"enforcement_receipt", Text(proof)}}},
                    {"snapshot_root", Text(snapshot)},
                    {"inputs", snapshot_inputs},
                    {"observation", Binding(snapshot / "observation.json")},
                    {"save_snapshot", Binding(snapshot / "native-save.json")},
                    {"producer_snapshot", Binding(snapshot / "producer.json")},
                    {"context_snapshot", Binding(snapshot / "context.json")},
                    {"native_verification", Binding(execution)},
                    {"census", Json::object()},
                    {"allocation_policy_id", "current_runtime"},
                    {"target", target_row}};
    request_json["transfer_id"] =
        core::ComputeSourceArtifactSha256(request_json.dump());
    WriteJson(request, request_json);
    Json inputs = Json::array();
    for (const auto& path :
         {project, source, request, ledger, source_binding, execution}) {
      inputs.push_back(Binding(path));
    }
    for (const auto& row : snapshot_inputs)
      inputs.push_back(row);
    prepare_json = {
        {"kind", "lyra.current_build_prepare.v1"},
        {"selected", true},
        {"allocation_granted", true},
        {"producer_enforcement_verified", true},
        {"runtime_admission", true},
        {"ordinary_build_ready", true},
        {"project", Text(project)},
        {"base_rom", Text(source)},
        {"request", Text(request)},
        {"ledger", Text(ledger)},
        {"saved_rom_sha256", Binding(source)["sha256"]},
        {"current_ledger_sha256", Binding(ledger)["sha256"]},
        {"inputs", inputs},
        {"current_source_profile",
         {{"kind", "lyra.current_native_source_profile.v1"},
          {"selected_source",
           {{"root", Text(root / "engine")},
            {"head", std::string(40, 'a')},
            {"bindings", Json::array({Binding(source_binding)})}}}}},
        {"terrain_plan",
         {{"target", target_row},
          {"transfer_id", request_json["transfer_id"]},
          {"generation", kGeneration},
          {"operation_id", kOperation},
          {"save_context", Binding(context)},
          {"retirement", "next_native_save"},
          {"enforcement_owner", "oracle.current_builder"},
          {"enforcement_receipt", Binding(execution)}}}};
    WriteJson(prepare, prepare_json);
    verification_json = {
        {"kind", "lyra.current_build_verification.v1"},
        {"compiled_consumers_verified", true},
        {"compiled_rom_sha256", Binding(seed)["sha256"]},
        {"saved_rom_sha256", Binding(source)["sha256"]},
        {"symbols_sha256",
         core::ComputeSourceArtifactSha256("fixture symbols\n")},
        {"prepared_sha256", Binding(prepare)["sha256"]},
        {"current_ledger_sha256", Binding(ledger)["sha256"]},
        {"runtime_verified", false},
        {"native_gameplay_verified", false},
        {"save_reopen_verified", false},
        {"production_maps", Json::array()},
        {"production_edge_ids", Json::array()},
        {"compile_order",
         {{"owner", "oracle.current_builder"},
          {"required_order",
           Json::array({"native_save", "immutable_snapshot",
                        "compile_candidate", "no_native_serializer"})},
          {"native_verification", Binding(execution)},
          {"saved_generation_unchanged", true},
          {"immutable_snapshot_verified", true},
          {"derived_output_verified", true},
          {"oracle_compile_order_verified", true}}}};
    RefreshBuildEvidence();
#ifdef _WIN32
    std::string script = "@echo off\r\n";
    for (const auto& name :
         {"oos168x.sfc", "oos168x.sym", "oos168x.lyra-verification.json",
          "oos168x.build.json"}) {
      script += "copy /b /y \"staged\\" + std::string(name) +
                "\" \"engine\\Roms\\generation-7\\" + name +
                "\" >nul\r\nif errorlevel 1 exit /b 1\r\n";
    }
    script += "echo fixture-build-complete\r\n";
    Write(root / "build-fixture.cmd", script);
#else
    std::string script = "set -e\n";
    for (const auto& name :
         {"oos168x.sfc", "oos168x.sym", "oos168x.lyra-verification.json",
          "oos168x.build.json"}) {
      script += "cp 'staged/" + std::string(name) +
                "' 'engine/Roms/generation-7/" + name + "'\n";
    }
    script += "printf 'fixture-build-complete\\n'\n";
    Write(root / "build-fixture.sh", script);
#endif
    project::YazeProject checked;
    ASSERT_OK(checked.Open(project.string()));
    ASSERT_FALSE(checked.rom_filename.empty());
    ASSERT_TRUE(std::filesystem::is_regular_file(checked.rom_filename));
    ASSERT_OK(manager.OpenRomOrProject(project.string()));
    ASSERT_TRUE(manager.GetCurrentProject()->project_opened());
    ASSERT_TRUE(manager.GetCurrentProject()->hack_manifest.loaded());
  }

  void RefreshBuildEvidence() {
    std::filesystem::copy_file(
        seed, staged / "oos168x.sfc",
        std::filesystem::copy_options::overwrite_existing);
    Write(staged / "oos168x.sym", "fixture symbols\n");
    WriteJson(staged / "oos168x.lyra-verification.json", verification_json);
    build_json = {{"schema_version", 1},
                  {"state", "completed"},
                  {"root", Text(root / "engine")},
                  {"base_rom", Artifact(source)},
                  {"finish",
                   {{"exit_code", 0},
                    {"required_gaps", Json::array()},
                    {"optional_gaps", Json::array()}}},
                  {"checks", Json::array({{{"name", "lyra_verify"},
                                           {"status", "passed"},
                                           {"required", true},
                                           {"exit_code", 0}}})},
                  {"artifacts",
                   {{"output_rom", Artifact(target, staged / "oos168x.sfc")},
                    {"symbols", Artifact(symbols, staged / "oos168x.sym")},
                    {"lyra_prepare", Artifact(prepare)},
                    {"lyra_verification",
                     Artifact(verification,
                              staged / "oos168x.lyra-verification.json")}}}};
    WriteJson(staged / "oos168x.build.json", build_json);
  }
};

TEST(EditorManagerProjectActionsTest,
     ExpandedBuildThenRunLoadsSameGenerationPathAndHash) {
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);
  ScopedTempDir temp(MakeTempDir("yaze_build_then_run_generation"));
  ExpandedRunFixture fixture(*manager, temp.path);
  fixture.Initialize();
  ASSERT_FALSE(::testing::Test::HasFatalFailure());
  ASSERT_FALSE(std::filesystem::exists(fixture.target));
  ASSERT_OK(manager->BuildCurrentProject());
  EXPECT_EQ(ContentRegistry::Context::build_workflow_status().state,
            ProjectWorkflowState::kSuccess);
  const auto built_hash = core::ComputeSourceArtifactFileSha256(fixture.target);
  ASSERT_TRUE(built_hash.ok()) << built_hash.status();
  const auto source_hash =
      core::ComputeSourceArtifactFileSha256(fixture.source);
  ASSERT_TRUE(source_hash.ok()) << source_hash.status();
  ASSERT_OK(manager->RunCurrentProject());
  const auto status = ContentRegistry::Context::run_workflow_status();
  EXPECT_EQ(status.state, ProjectWorkflowState::kSuccess);
  EXPECT_EQ(std::filesystem::path(status.detail), fixture.target);
  EXPECT_EQ(
      *built_hash,
      fixture.verification_json["compiled_rom_sha256"].get<std::string>());
  EXPECT_EQ(LoadedLoRomSha256(*manager, 0x400000), *built_hash);
  EXPECT_NE(*built_hash, *source_hash);
  EXPECT_EQ(std::filesystem::path(manager->GetCurrentRom()->filename()),
            fixture.source);
  EXPECT_FALSE(std::filesystem::exists(fixture.proof.parent_path()));
}

void PublishProjectFixtureNativeSave(const project::YazeProject& project,
                                     const std::filesystem::path& rom,
                                     const std::filesystem::path& producer) {
  core::NativeSaveReceiptRequest request;
  request.receipt_path = project.filepath + ".native-save.json";
  request.operation = "save";
  request.operation_id = "generic-fixture-current-save";
  const auto context =
      core::GetNativeSaveContext(rom.string(), project.filepath);
  ASSERT_TRUE(context.ok()) << context.status();
  request.context = *context;
  for (const auto& [role, path] :
       std::vector<std::pair<std::string, std::filesystem::path>>{
           {"project", project.filepath},
           {"rom", rom},
           {"producer", producer}}) {
    const auto hash = core::ComputeSourceArtifactFileSha256(path);
    ASSERT_TRUE(hash.ok()) << hash.status();
    request.artifacts.push_back({role, path, *hash});
  }
  for (const auto& [role, reference] :
       std::vector<std::pair<std::string, std::string>>{
           {"sidecar", project.lyra_terrain_file},
           {"producer_identity", project.native_save_producer_file},
           {"transfer_proof", project.native_save_transfer_proof_file}}) {
    if (reference.empty()) {
      continue;
    }
    const auto path = project.GetAbsolutePath(reference);
    const auto hash = core::ComputeSourceArtifactFileSha256(path);
    ASSERT_TRUE(hash.ok()) << hash.status();
    request.artifacts.push_back({role, path, *hash});
  }
  const auto receipt = core::PublishNativeSaveReceipt(request);
  ASSERT_TRUE(receipt.ok()) << receipt.status();
}

TEST(EditorManagerProjectActionsTest,
     RunWithoutExpandedAdmissionRetainsManifestTarget) {
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);
  ScopedTempDir temp(MakeTempDir("yaze_run_unadmitted_manifest"));
  ExpandedRunFixture fixture(*manager, temp.path);
  fixture.Initialize();
  ASSERT_FALSE(::testing::Test::HasFatalFailure());
  // A Lyra document or legacy receipt reference alone is not expanded admission.
  auto* project = manager->GetCurrentProject();
  project->native_save_producer_file.clear();
  project->native_save_transfer_proof_file.clear();
  project->lyra_build_request_file.clear();
  ASSERT_FALSE(project->lyra_terrain_file.empty());
  ASSERT_FALSE(std::filesystem::exists(fixture.target));
  project->build_script = CopyCommand(fixture.seed, fixture.stale);
  ASSERT_OK(SaveProjectFixture(*project));
  PublishProjectFixtureNativeSave(*project, fixture.source, fixture.editor);
  ASSERT_FALSE(::testing::Test::HasFatalFailure());
  ASSERT_OK(manager->BuildCurrentProject());
  ASSERT_OK(manager->RunCurrentProject());
  EXPECT_EQ(std::filesystem::path(
                ContentRegistry::Context::run_workflow_status().detail),
            fixture.stale);
  const auto expected = core::ComputeSourceArtifactFileSha256(fixture.stale);
  ASSERT_TRUE(expected.ok()) << expected.status();
  EXPECT_EQ(
      LoadedLoRomSha256(*manager, std::filesystem::file_size(fixture.stale)),
      *expected);
}

TEST(EditorManagerProjectActionsTest,
     RunWithoutExpandedRequestPreservesDailyAndLabManifestTarget) {
  // Match the persisted daily/Lab configuration: native-save capability refs
  // are configured, but no expanded build request has been selected.
  for (const auto* name : {"Oracle-of-Secrets", "Oracle Prototype Lab"}) {
    SCOPED_TRACE(name);
    ScopedImGuiContext imgui;
    auto renderer = std::make_unique<gfx::NullRenderer>();
    auto manager = std::make_unique<EditorManager>();
    test::InitializeWithIsolatedSettings(*manager, renderer.get());
    manager->SetAssetLoadMode(AssetLoadMode::kLazy);
    ScopedTempDir temp(MakeTempDir("yaze_daily_manifest_run"));
    const auto bundle = temp.path / "Oracle.yazeproj";
    const auto descriptor = bundle / "project.yaze";
    const auto source = bundle / "rom";
    const auto target = bundle / "project" / "Roms" / "oos168x.sfc";
    const auto manifest = target.parent_path() / "hack_manifest.json";
    std::filesystem::create_directories(target.parent_path());
    const auto build_artifact = target.parent_path() / "daily_run_artifact.sfc";
    WriteRomFile(source, "DAILY EDITING SOURCE");
    WriteRomFile(build_artifact, "DAILY MANIFEST OUTPUT");
    WriteRomFile(target, "STALE DAILY OUTPUT");
    ExpandedRunFixture::Write(
        descriptor,
        "[project]\nname=" + std::string(name) +
            "\nproject_id=yaze_daily_manifest_fixture\n\n"
            "[files]\nrom_filename=rom\ncode_folder=project\n"
            "lyra_terrain_file=assets/project/lyra_terrain_file/"
            "unified.lyra-terrain.json\nlyra_build_request_file=\n"
            "hack_manifest_file=project/Roms/hack_manifest.json\n"
            "native_save_producer_file=transfer/producer-identity.json\n"
            "native_save_transfer_proof_file=transfer/transfer-proof.json\n\n"
            "[rom]\nrole=dev\nwrite_policy=block\n\n"
            "[build]\nbuild_script=python3 project/Scripts/Build/"
            "authoring_bundle_build.py --project project.yaze\n"
            "build_target=project/Roms/oos168x.sfc\n\n"
            "[workspace]\nautosave_enabled=false\nbackup_on_save=false\n");
    ExpandedRunFixture::WriteJson(
        manifest,
        {{"manifest_version", 2},
         {"hack_name", "Oracle of Secrets"},
         {"build_pipeline",
          {{"dev_rom", "rom"}, {"patched_rom", "project/Roms/oos168x.sfc"}}}});
    const auto manifest_before = ReadFile(manifest);
    const auto source_before = core::ComputeSourceArtifactFileSha256(source);
    const auto target_hash =
        core::ComputeSourceArtifactFileSha256(build_artifact);
    ASSERT_TRUE(source_before.ok()) << source_before.status();
    ASSERT_TRUE(target_hash.ok()) << target_hash.status();
    ASSERT_NE(*source_before, *target_hash);

    project::YazeProject saved_project;
    ASSERT_OK(saved_project.Open(descriptor.string()));
    saved_project.build_script = CopyCommand(build_artifact, target);
    ASSERT_OK(saved_project.Save());
    const auto producer = bundle / "selected-editor.bin";
    ExpandedRunFixture::Write(producer, "selected generic producer fixture");
    // These capability documents are bound inputs, not expanded admission.
    for (const auto& reference :
         {saved_project.lyra_terrain_file,
          saved_project.native_save_producer_file,
          saved_project.native_save_transfer_proof_file}) {
      ExpandedRunFixture::Write(saved_project.GetAbsolutePath(reference),
                                "{}\n");
    }
    PublishProjectFixtureNativeSave(saved_project, source, producer);
    ASSERT_FALSE(::testing::Test::HasFatalFailure());
    const auto descriptor_before = ReadFile(descriptor);
    const auto context =
        core::GetNativeSaveContext(source.string(), descriptor.string());
    ASSERT_TRUE(context.ok()) << context.status();
    std::vector<std::pair<std::filesystem::path, std::string>> native_before;
    for (const std::filesystem::path& path : std::vector<std::filesystem::path>{
             descriptor.string() + ".native-save.json", context->path,
             saved_project.GetAbsolutePath(saved_project.lyra_terrain_file),
             saved_project.GetAbsolutePath(
                 saved_project.native_save_producer_file),
             saved_project.GetAbsolutePath(
                 saved_project.native_save_transfer_proof_file)}) {
      native_before.emplace_back(path, ReadFile(path));
    }
    ASSERT_OK(manager->OpenRomOrProject(descriptor.string()));
    const auto* project = manager->GetCurrentProject();
    ASSERT_NE(project, nullptr);
    ASSERT_TRUE(project->project_opened());
    ASSERT_FALSE(project->native_save_producer_file.empty());
    ASSERT_FALSE(project->native_save_transfer_proof_file.empty());
    ASSERT_TRUE(project->lyra_build_request_file.empty());
    ASSERT_TRUE(project->hack_manifest.loaded());
    ASSERT_OK(manager->BuildCurrentProject());
    const auto result = manager->RunCurrentProject();
    EXPECT_TRUE(result.ok()) << result;
    if (!result.ok()) {
      continue;
    }
    EXPECT_EQ(std::filesystem::path(
                  ContentRegistry::Context::run_workflow_status().detail),
              target);
    EXPECT_EQ(LoadedLoRomSha256(*manager, std::filesystem::file_size(target)),
              *target_hash);
    EXPECT_EQ(std::filesystem::path(manager->GetCurrentRom()->filename()),
              source);
    const auto source_after = core::ComputeSourceArtifactFileSha256(source);
    ASSERT_TRUE(source_after.ok()) << source_after.status();
    EXPECT_EQ(*source_after, *source_before);
    EXPECT_EQ(ReadFile(descriptor), descriptor_before);
    EXPECT_EQ(ReadFile(manifest), manifest_before);
    for (const auto& [path, before] : native_before) {
      EXPECT_EQ(ReadFile(path), before) << path;
    }
  }
}

TEST(EditorManagerProjectActionsTest,
     ExpandedRunRejectsChangedOrUnadmittedGenerationWithoutManifestFallback) {
  using Fixture = ExpandedRunFixture;
  using Json = Fixture::Json;
  const std::vector<std::pair<std::string, std::function<void(Fixture&)>>>
      cases{{"missing build receipt",
             [](auto& f) { std::filesystem::remove(f.build_receipt); }},
            {"malformed build receipt",
             [](auto& f) { Fixture::Write(f.build_receipt, "{"); }},
            {"in-progress build",
             [](auto& f) {
               f.build_json["state"] = "in_progress";
               Fixture::WriteJson(f.build_receipt, f.build_json);
             }},
            {"failed build",
             [](auto& f) {
               f.build_json["finish"]["exit_code"] = 7;
               Fixture::WriteJson(f.build_receipt, f.build_json);
             }},
            {"required build gap",
             [](auto& f) {
               f.build_json["finish"]["required_gaps"] =
                   Json::array({"lyra_verify"});
               Fixture::WriteJson(f.build_receipt, f.build_json);
             }},
            {"changed compiled ROM",
             [](auto& f) {
               std::fstream rom(
                   f.target, std::ios::in | std::ios::out | std::ios::binary);
               rom.seekp(0x7FC0);
               rom.put('X');
             }},
            {"missing verification",
             [](auto& f) { std::filesystem::remove(f.verification); }},
            {"legacy verification",
             [](auto& f) {
               f.verification_json["kind"] =
                   "lyra.ordinary_build_verification.v1";
               Fixture::WriteJson(f.verification, f.verification_json);
               f.build_json["artifacts"]["lyra_verification"] =
                   Fixture::Artifact(f.verification);
               Fixture::WriteJson(f.build_receipt, f.build_json);
             }},
            {"preview-only admission",
             [](auto& f) {
               f.prepare_json["ordinary_build_ready"] = false;
               f.prepare_json["runtime_scope"] = "seeded_checkpoint_preview";
               Fixture::WriteJson(f.prepare, f.prepare_json);
               f.verification_json["prepared_sha256"] =
                   Fixture::Binding(f.prepare)["sha256"];
               Fixture::WriteJson(f.verification, f.verification_json);
               f.build_json["artifacts"]["lyra_prepare"] =
                   Fixture::Artifact(f.prepare);
               f.build_json["artifacts"]["lyra_verification"] =
                   Fixture::Artifact(f.verification);
               Fixture::WriteJson(f.build_receipt, f.build_json);
             }},
            {"next native Save",
             [](auto& f) {
               auto receipt = Json::parse(ReadFile(f.save_receipt));
               receipt["generation"] = Fixture::kGeneration + 1;
               receipt["operation_id"] = "next-native-save";
               Fixture::WriteJson(f.save_receipt, receipt);
             }},
            {"legacy receipt cannot replace canonical completion",
             [](auto& f) {
               std::filesystem::copy_file(f.save_receipt,
                                          f.root / "legacy-receipt.json");
               std::filesystem::remove(f.save_receipt);
             }},
            {"rebound native context",
             [](auto& f) {
               auto context = Json::parse(ReadFile(f.context));
               context["state"] = "rebound";
               context["native_commit"] = nullptr;
               Fixture::WriteJson(f.context, context);
             }},
            {"changed selected editor",
             [](auto& f) { Fixture::Write(f.editor, "new editor\n"); }},
            {"changed terrain",
             [](auto& f) {
               Fixture::Write(f.root / "terrain.json", "{\"changed\":true}\n");
             }},
            {"changed transfer target",
             [](auto& f) {
               f.request_json["target"]["path"] = Fixture::Text(f.stale);
               Fixture::WriteJson(f.request, f.request_json);
             }},
            {"changed active target",
             [](auto& f) {
               f.manager.GetCurrentProject()->build_target = f.stale.string();
             }},
            {"missing selected request file",
             [](auto& f) { std::filesystem::remove(f.request); }},
            {"malformed selected request file",
             [](auto& f) { Fixture::Write(f.request, "{"); }},
            {"selected request without producer",
             [](auto& f) {
               f.manager.GetCurrentProject()->native_save_producer_file.clear();
             }},
            {"selected request without proof",
             [](auto& f) {
               f.manager.GetCurrentProject()
                   ->native_save_transfer_proof_file.clear();
             }},
            {"selected request without native-save capabilities",
             [](auto& f) {
               auto* project = f.manager.GetCurrentProject();
               project->native_save_producer_file.clear();
               project->native_save_transfer_proof_file.clear();
             }},
            {"selected request without terrain", [](auto& f) {
               f.manager.GetCurrentProject()->lyra_terrain_file.clear();
             }}};
  for (const auto& [name, mutate] : cases) {
    SCOPED_TRACE(name);
    ScopedImGuiContext imgui;
    auto renderer = std::make_unique<gfx::NullRenderer>();
    auto manager = std::make_unique<EditorManager>();
    test::InitializeWithIsolatedSettings(*manager, renderer.get());
    manager->SetAssetLoadMode(AssetLoadMode::kLazy);
    ScopedTempDir temp(MakeTempDir("yaze_rejected_run_generation"));
    Fixture fixture(*manager, temp.path);
    fixture.Initialize();
    ASSERT_FALSE(::testing::Test::HasFatalFailure());
    ASSERT_OK(manager->BuildCurrentProject());
    ASSERT_OK(manager->RunCurrentProject());
    const auto runtime_before = LoadedLoRomSha256(*manager, 0x400000);
    const auto source_before =
        core::ComputeSourceArtifactFileSha256(fixture.source);
    ASSERT_TRUE(source_before.ok()) << source_before.status();
    mutate(fixture);
    const auto result = manager->RunCurrentProject();
    EXPECT_FALSE(result.ok()) << name;
    EXPECT_EQ(ContentRegistry::Context::run_workflow_status().state,
              ProjectWorkflowState::kFailure);
    EXPECT_EQ(LoadedLoRomSha256(*manager, 0x400000), runtime_before);
    const auto source_after =
        core::ComputeSourceArtifactFileSha256(fixture.source);
    ASSERT_TRUE(source_after.ok()) << source_after.status();
    EXPECT_EQ(*source_after, *source_before);
  }
}

TEST(EditorManagerProjectActionsTest,
     WorkflowCallbacksTriggerBuildRunAndOpenOutputPanel) {

  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  ScopedTempDir temp_dir(MakeTempDir("yaze_workflow_callbacks"));
  const auto project_path = temp_dir.path / "project.yaze";
  const auto marker_path = temp_dir.path / "build.marker";
  const auto marker_seed = temp_dir.path / "marker.seed";
  const auto manifest_path = temp_dir.path / "hack_manifest.json";
  const auto source_rom = temp_dir.path / "editing_source.sfc";
  const auto valid_rom = temp_dir.path / "patched_valid.sfc";
  const auto build_artifact = temp_dir.path / "callback_run_artifact.sfc";
  WriteRomFile(source_rom, "CALLBACK EDITING SOURCE");
  WriteRomFile(build_artifact, "CALLBACK RUN ROM");
  WriteRomFile(valid_rom, "STALE CALLBACK OUTPUT");
  {
    std::ofstream manifest(manifest_path);
    ASSERT_TRUE(manifest.is_open());
    manifest << R"json(
{
  "manifest_version": 2,
  "hack_name": "Generic Hack",
  "build_pipeline": {
    "patched_rom": "patched_valid.sfc"
  }
}
)json";
  }
  {
    std::ofstream seed(marker_seed);
    seed << "callback-build";
    ASSERT_TRUE(seed.good());
  }

  auto* project = manager->GetCurrentProject();
  ASSERT_NE(project, nullptr);
  project->name = "WorkflowCallbacks";
  project->filepath = project_path.string();
  project->rom_filename = source_rom.string();
  project->build_script = CopyCommand(marker_seed, marker_path) + " && " +
                          CopyCommand(build_artifact, valid_rom);
  project->hack_manifest_file = manifest_path.string();
  ASSERT_OK(SaveProjectFixture(*project));
  ASSERT_OK(manager->OpenRomOrProject(project_path.string()));

  auto show_output = ContentRegistry::Context::show_workflow_output_callback();
  ASSERT_TRUE(show_output);
  show_output();
  EXPECT_TRUE(manager->window_manager().IsWindowOpen(
      manager->GetCurrentSessionId(), "workflow.output"));

  auto start_build = ContentRegistry::Context::start_build_workflow_callback();
  ASSERT_TRUE(start_build);
  start_build();

  const auto build_status = ContentRegistry::Context::build_workflow_status();
  EXPECT_TRUE(build_status.visible);
  EXPECT_TRUE(build_status.can_cancel);
  EXPECT_EQ(build_status.state, ProjectWorkflowState::kRunning);

  const auto deadline =
      std::chrono::steady_clock::now() + std::chrono::seconds(10);
  while (ContentRegistry::Context::build_workflow_status().state ==
             ProjectWorkflowState::kRunning &&
         std::chrono::steady_clock::now() < deadline) {
    ImGui::GetIO().DisplaySize = ImVec2(1280, 720);
    ImGui::NewFrame();
    const auto status = manager->Update();
    ImGui::Render();
    ASSERT_OK(status);
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  const auto completed = ContentRegistry::Context::build_workflow_status();
  ASSERT_EQ(completed.state, ProjectWorkflowState::kSuccess)
      << completed.detail;
  ASSERT_TRUE(std::filesystem::exists(marker_path));
  EXPECT_EQ(ReadFile(marker_path), "callback-build");

  auto run_project = ContentRegistry::Context::run_project_workflow_callback();
  ASSERT_TRUE(run_project);
  run_project();
  const auto run_status = ContentRegistry::Context::run_workflow_status();
  ASSERT_EQ(run_status.state, ProjectWorkflowState::kSuccess)
      << run_status.detail;
  const auto output_hash = core::ComputeSourceArtifactFileSha256(valid_rom);
  ASSERT_TRUE(output_hash.ok()) << output_hash.status();
  EXPECT_EQ(LoadedLoRomSha256(*manager, std::filesystem::file_size(valid_rom)),
            *output_hash);

  EXPECT_TRUE(manager->emulator().is_snes_initialized());
  EXPECT_TRUE(manager->emulator().running());
  ASSERT_FALSE(ContentRegistry::Context::workflow_history().empty());
  EXPECT_EQ(ContentRegistry::Context::workflow_history().front().kind, "Run");
}

TEST(EditorManagerProjectActionsTest,
     ProjectPanelOnlyClearsDirtyStateAfterSuccessfulSave) {
  ProjectManagementPanel panel;
  project::YazeProject project;
  project.name = "Panel Save";
  project.filepath = "panel-save.yaze";
  panel.SetProject(&project, /*dirty=*/true);

  panel.SetSaveProjectCallback(
      []() { return absl::InternalError("expected save failure"); });
  EXPECT_FALSE(panel.SaveProjectEdits().ok());
  EXPECT_TRUE(panel.IsProjectDirty());

  panel.SetSaveProjectCallback([]() { return absl::OkStatus(); });
  EXPECT_TRUE(panel.SaveProjectEdits().ok());
  EXPECT_FALSE(panel.IsProjectDirty());
}

TEST(EditorManagerProjectActionsTest, RunScriptRoundTripsThroughProjectFile) {
  ScopedTempDir temp(MakeTempDir("yaze_run_script_roundtrip"));
  const auto project_path = temp.path / "project.yaze";
  project::YazeProject model;
  model.name = "Run script roundtrip";
  model.filepath = project_path.string();
  model.build_script = "./build.sh";
  model.run_script = "./run with spaces.sh";
  ASSERT_OK(model.Save());
  project::YazeProject reopened;
  ASSERT_OK(reopened.Open(project_path.string()));
  EXPECT_EQ(reopened.run_script, "./run with spaces.sh");

  ProjectManagementPanel panel;
  panel.SetProject(&reopened);
  EXPECT_EQ(ProjectManagementPanelBufferTestPeer::RunScriptBuffer(panel),
            "./run with spaces.sh");
  reopened.run_script = "./updated-run.sh";
  panel.SetProject(&reopened, /*dirty=*/true);
  EXPECT_EQ(ProjectManagementPanelBufferTestPeer::RunScriptBuffer(panel),
            "./updated-run.sh");
  EXPECT_TRUE(panel.IsProjectDirty());
  panel.SetSaveProjectCallback([&reopened]() { return reopened.Save(); });
  ASSERT_OK(panel.SaveProjectEdits());
  EXPECT_FALSE(panel.IsProjectDirty());
  ProjectManagementPanelBufferTestPeer::ReloadProjectBuffers(panel);
  EXPECT_EQ(ProjectManagementPanelBufferTestPeer::RunScriptBuffer(panel),
            "./updated-run.sh");
  project::YazeProject persisted;
  ASSERT_OK(persisted.Open(project_path.string()));
  EXPECT_EQ(persisted.run_script, "./updated-run.sh");
}

TEST(EditorManagerProjectActionsTest,
     RecreatingProjectClearsPreviousRunLauncher) {
  ScopedTempDir temp(MakeTempDir("yaze_run_script_recreate"));
  project::YazeProject reused;
  reused.run_script = "./previous-project-launcher.sh";
  ASSERT_OK(reused.Create("Fresh", temp.path.string()));
  EXPECT_TRUE(reused.run_script.empty());
}

TEST(EditorManagerProjectActionsTest,
     RunScriptClearsWhenOpeningProjectWithoutField) {
  ScopedTempDir temp(MakeTempDir("yaze_run_script_clear"));
  const auto project_a = temp.path / "with_run.yaze";
  const auto project_b = temp.path / "without_run.yaze";
  project::YazeProject first;
  first.name = "With run";
  first.filepath = project_a.string();
  first.run_script = "./keep-me.sh";
  ASSERT_OK(first.Save());
  {
    std::ofstream out(project_b);
    out << "[project]\nname=Without run\n\n[build]\nbuild_script=./build.sh\n";
  }
  project::YazeProject reused;
  ASSERT_OK(reused.Open(project_a.string()));
  EXPECT_EQ(reused.run_script, "./keep-me.sh");
  ASSERT_OK(reused.Open(project_b.string()));
  EXPECT_TRUE(reused.run_script.empty());
}

#ifdef YAZE_ENABLE_JSON_PROJECT_FORMAT
TEST(EditorManagerProjectActionsTest,
     RunScriptClearsWhenOpeningJsonProjectWithoutField) {
  ScopedTempDir temp(MakeTempDir("yaze_run_script_json_clear"));
  const auto json_a = temp.path / "with_run.yaze";
  const auto json_b = temp.path / "without_run.yaze";
  project::YazeProject first;
  first.name = "Json with run";
  first.filepath = json_a.string();
  first.run_script = "./json-run.sh";
  ASSERT_OK(first.SaveToJsonFormat());
  {
    std::ofstream out(json_b);
    out << R"({"yaze_project":{"name":"Json without run","build_script":"./b.sh"}})";
  }
  project::YazeProject reused;
  ASSERT_OK(reused.Open(json_a.string()));
  EXPECT_EQ(reused.run_script, "./json-run.sh");
  ASSERT_OK(reused.Open(json_b.string()));
  EXPECT_TRUE(reused.run_script.empty());
}
#endif

TEST(EditorManagerProjectActionsTest,
     ExternalRunLauncherReceivesExactProjectOutputPath) {
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  ScopedTempDir temp(MakeTempDir("yaze_external_run_launcher"));
  const auto spaced_root = temp.path / "project root with spaces";
  std::filesystem::create_directories(spaced_root);
  const auto project_path = spaced_root / "project.yaze";
  const auto source_rom = spaced_root / "source.sfc";
  const auto output_rom = spaced_root / "built output.sfc";
  const auto capture_path = spaced_root / "launcher-output.txt";
  WriteRomFile(source_rom, "SOURCE");
  WriteRomFile(output_rom, "STALE");
#ifdef _WIN32
  const std::string build_command = WinCopyRomCommand(source_rom, output_rom);
  const std::string run_command = WinCaptureProjectOutputCommand(capture_path);
#else
  const auto build_script = spaced_root / "build.sh";
  const auto run_script = spaced_root / "run_launcher.sh";
  {
    std::ofstream build(build_script);
    build << "#!/bin/sh\n";
    build << "cp \"" << source_rom.string() << "\" \"" << output_rom.string()
          << "\"\n";
  }
  {
    std::ofstream run(run_script);
    run << "#!/bin/sh\n";
    run << "printf '%s' \"$YAZE_PROJECT_OUTPUT\" > \"" << capture_path.string()
        << "\"\n";
  }
  for (const auto& script : {build_script, run_script}) {
    std::filesystem::permissions(script,
                                 std::filesystem::perms::owner_exec |
                                     std::filesystem::perms::owner_read |
                                     std::filesystem::perms::owner_write,
                                 std::filesystem::perm_options::add);
  }
  const std::string build_command = "./build.sh";
  const std::string run_command = "./run_launcher.sh";
#endif

  auto* project = manager->GetCurrentProject();
  ASSERT_NE(project, nullptr);
  project->name = "External run";
  project->filepath = project_path.string();
  project->rom_filename = source_rom.string();
  project->build_target = output_rom.filename().string();
  project->build_script = build_command;
  project->run_script = run_command;
  ASSERT_OK(SaveProjectFixture(*project));
  ASSERT_OK(manager->OpenRomOrProject(project_path.string()));
  ASSERT_OK(manager->BuildCurrentProject());
  ASSERT_OK(manager->RunCurrentProject());
  ASSERT_TRUE(std::filesystem::exists(capture_path));
  std::string captured = ReadFile(capture_path);
  while (!captured.empty() &&
         (captured.back() == '\r' || captured.back() == '\n' ||
          captured.back() == ' ')) {
    captured.pop_back();
  }
  EXPECT_EQ(captured, output_rom.string());
  const auto run_status = ContentRegistry::Context::run_workflow_status();
  EXPECT_EQ(run_status.state, ProjectWorkflowState::kSuccess);
  EXPECT_NE(run_status.summary.find("External launcher"), std::string::npos);
}

TEST(EditorManagerProjectActionsTest, ExternalRunRequiresSavedProjectSettings) {
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  ScopedTempDir temp(MakeTempDir("yaze_external_run_unsaved"));
  const auto project_path = temp.path / "project.yaze";
  const auto source_rom = temp.path / "source.sfc";
  const auto output_rom = temp.path / "output.sfc";
  WriteRomFile(source_rom);
  WriteRomFile(output_rom, "STALE");
#ifdef _WIN32
  const std::string build_command = WinCopyRomCommand(source_rom, output_rom);
  const std::string run_command = "cmd /c exit 0";
  const std::string alternate_run = "cmd /c exit 7";
#else
  const auto build_script = temp.path / "build.sh";
  const auto run_script = temp.path / "run.sh";
  {
    std::ofstream build(build_script);
    build << "#!/bin/sh\n";
    build << "cp \"" << source_rom.string() << "\" \"" << output_rom.string()
          << "\"\n";
  }
  {
    std::ofstream run(run_script);
    run << "#!/bin/sh\nexit 0\n";
  }
  for (const auto& script : {build_script, run_script}) {
    std::filesystem::permissions(script,
                                 std::filesystem::perms::owner_exec |
                                     std::filesystem::perms::owner_read |
                                     std::filesystem::perms::owner_write,
                                 std::filesystem::perm_options::add);
  }
  const std::string build_command = "./build.sh";
  const std::string run_command = "./run.sh";
  const std::string alternate_run = "./different-run.sh";
#endif

  auto* project = manager->GetCurrentProject();
  project->name = "External run unsaved settings";
  project->filepath = project_path.string();
  project->rom_filename = source_rom.string();
  project->build_target = output_rom.filename().string();
  project->build_script = build_command;
  project->run_script = run_command;
  ASSERT_OK(SaveProjectFixture(*project));
  ASSERT_OK(manager->OpenRomOrProject(project_path.string()));
  ASSERT_OK(manager->BuildCurrentProject());
  project->run_script = alternate_run;
  manager->MarkCurrentProjectDirty();
  const auto status = manager->RunCurrentProject();
  EXPECT_FALSE(status.ok());
  EXPECT_NE(status.message().find("Save project"), std::string::npos);
}

TEST(EditorManagerProjectActionsTest,
     ProjectFileDraftStateRoundTripsWithoutClearingModification) {
  ProjectFileEditor editor;
  project::YazeProject project;
  editor.SetProject(&project);
  ASSERT_OK(editor.NewFile());
  editor.set_active(true);

  const ProjectFileEditorState draft = editor.CaptureState();
  ASSERT_TRUE(draft.initialized);
  ASSERT_TRUE(draft.modified);
  ASSERT_TRUE(draft.active);
  ASSERT_FALSE(draft.text.empty());

  editor.ResetForProject(nullptr);
  EXPECT_FALSE(editor.IsInitialized());
  EXPECT_FALSE(editor.IsModified());

  editor.RestoreState(draft, &project);
  const ProjectFileEditorState restored = editor.CaptureState();
  EXPECT_EQ(restored.filepath, draft.filepath);
  EXPECT_EQ(restored.text, draft.text);
  EXPECT_TRUE(restored.initialized);
  EXPECT_TRUE(restored.modified);
  EXPECT_TRUE(restored.active);
}

TEST(EditorManagerProjectActionsTest, ProjectFileSaveIsByteStable) {
  ScopedTempDir temp_dir(MakeTempDir("yaze_project_file_roundtrip"));
  const auto project_path = temp_dir.path / "roundtrip.yaze";
  const std::string original = "[project]\nname=Round Trip\n\n";
  {
    std::ofstream out(project_path, std::ios::binary | std::ios::trunc);
    ASSERT_TRUE(out.is_open());
    out << original;
  }

  ProjectFileEditor editor;
  ASSERT_OK(editor.LoadFile(project_path.string()));
  ASSERT_OK(editor.SaveFile());
  EXPECT_EQ(ReadFile(project_path), original);
}

TEST(EditorManagerProjectActionsTest,
     ProjectFileValidationAcceptsSerializedProject) {
  ScopedTempDir temp_dir(MakeTempDir("yaze_project_validation"));
  const auto project_path = temp_dir.path / "serialized.yaze";
  project::YazeProject project;
  project.name = "Serialized Project";
  ASSERT_OK(project.SaveAs(project_path.string()));
  ASSERT_NE(ReadFile(project_path).find("[sprite_assets]"), std::string::npos);

  ProjectFileEditor editor;
  ASSERT_OK(editor.LoadFile(project_path.string()));
  EXPECT_TRUE(editor.CaptureState().validation_errors.empty())
      << ::testing::PrintToString(editor.CaptureState().validation_errors);
  EXPECT_FALSE(editor.IsModified());
}

TEST(EditorManagerProjectActionsTest,
     ProjectFileValidationAcceptsSerializedOptionalSections) {
  ScopedTempDir temp_dir(MakeTempDir("yaze_project_optional_validation"));
  const auto project_path = temp_dir.path / "optional.yaze";
  project::YazeProject project;
  project.name = "Optional Sections";
  project.graphics_sheets.reserved_sheets = {0x73};
  project.atlas.section_present = true;
  project.zscream_project_file = "original.zsproj";
  project.resource_labels["sprite"]["0x01"] = "Test Sprite";
  ASSERT_OK(project.SaveAs(project_path.string()));
  const std::string serialized = ReadFile(project_path);
  for (const auto* section : {"[graphics_sheets]", "[atlas]",
                              "[zscream_compatibility]", "[labels_sprite]"}) {
    ASSERT_NE(serialized.find(section), std::string::npos) << section;
  }

  ProjectFileEditor editor;
  ASSERT_OK(editor.LoadFile(project_path.string()));
  EXPECT_TRUE(editor.CaptureState().validation_errors.empty())
      << ::testing::PrintToString(editor.CaptureState().validation_errors);
  EXPECT_EQ(editor.CaptureState().text, serialized);
}

TEST(EditorManagerProjectActionsTest,
     ProjectFileValidationRetainsUnknownAndMalformedDiagnostics) {
  ScopedTempDir temp_dir(MakeTempDir("yaze_project_validation_errors"));
  const auto project_path = temp_dir.path / "invalid.yaze";
  const std::string original =
      "[workspace_settings]\nshow_grid=true\n[unknown_extension]\n"
      "enabled=true\nmissing_equals\n";
  {
    std::ofstream out(project_path, std::ios::binary | std::ios::trunc);
    ASSERT_TRUE(out.is_open());
    out << original;
    ASSERT_TRUE(out.good());
  }

  ProjectFileEditor editor;
  ASSERT_OK(editor.LoadFile(project_path.string()));
  const std::vector<std::string> expected = {
      "Line 3: Unknown section [unknown_extension]",
      "Line 5: Invalid format, expected key=value"};
  EXPECT_EQ(editor.CaptureState().validation_errors, expected);
  EXPECT_EQ(editor.CaptureState().text, original);
}

TEST(EditorManagerProjectActionsTest,
     ProjectFileSaveAsRejectsExistingUnrelatedDescriptor) {
  ScopedTempDir temp_dir(MakeTempDir("yaze_project_file_save_as_collision"));
  const auto project_path = temp_dir.path / "existing.yaze";
  const std::string original = "unrelated project descriptor\n";
  {
    std::ofstream out(project_path, std::ios::binary | std::ios::trunc);
    ASSERT_TRUE(out.is_open());
    out << original;
  }

  ProjectFileEditor editor;
  ASSERT_OK(editor.NewFile());
  const auto status = editor.SaveFileAs(project_path.string());

  EXPECT_EQ(status.code(), absl::StatusCode::kAlreadyExists);
  EXPECT_TRUE(editor.IsModified());
  EXPECT_TRUE(editor.filepath().empty());
  EXPECT_EQ(ReadFile(project_path), original);

  const std::string temp_prefix = project_path.filename().string() + ".tmp.";
  for (const auto& entry : std::filesystem::directory_iterator(temp_dir.path)) {
    EXPECT_NE(entry.path().filename().string().find(temp_prefix), 0u);
  }
}

TEST(EditorManagerProjectActionsTest,
     ProjectFileSaveGuardPreservesDraftOnFailure) {
  ScopedTempDir temp_dir(MakeTempDir("yaze_project_file_guard"));
  const auto project_path = temp_dir.path / "guarded.yaze";
  ProjectFileEditor editor;
  ASSERT_OK(editor.NewFile());
  editor.SetSaveGuardCallback([](const std::string&, const std::string&) {
    return absl::FailedPreconditionError("conflicting draft");
  });

  auto status = editor.SaveFileAs(project_path.string());
  EXPECT_FALSE(status.ok());
  EXPECT_TRUE(editor.IsModified());
  EXPECT_FALSE(std::filesystem::exists(project_path));
}

TEST(EditorManagerProjectActionsTest,
     ProjectDirtyStateIsSessionOwnedAndSavedBeforeSwitch) {
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  ScopedTempDir temp_dir(MakeTempDir("yaze_project_dirty_sessions"));
  const auto rom_a = temp_dir.path / "a.sfc";
  const auto rom_b = temp_dir.path / "b.sfc";
  const auto project_a = temp_dir.path / "a.yaze";
  WriteRomFile(rom_a, "PROJECT DIRTY A");
  WriteRomFile(rom_b, "PROJECT DIRTY B");

  ASSERT_OK(manager->OpenRomOrProject(rom_a.string()));
  ASSERT_OK(manager->OpenRomOrProject(rom_b.string()));
  manager->SwitchToSession(0);
  ASSERT_EQ(manager->GetCurrentSessionIndex(), 0u);

  auto* project = manager->GetCurrentProject();
  ASSERT_NE(project, nullptr);
  project->name = "Session A Project";
  project->filepath = project_a.string();
  manager->MarkCurrentProjectDirty();

  manager->SwitchToSession(1);
  ASSERT_TRUE(manager->HasPendingUnsavedSessionAction());
  EXPECT_NE(manager->GetPendingUnsavedSessionActionPrompt().find(
                "unsaved project settings"),
            std::string::npos);
  manager->ConfirmPendingUnsavedSessionActionDiscardAndContinue();
  ASSERT_EQ(manager->GetCurrentSessionIndex(), 1u);

  manager->SwitchToSession(0);
  ASSERT_EQ(manager->GetCurrentSessionIndex(), 0u);
  EXPECT_TRUE(manager->IsCurrentProjectDirty());

  manager->SwitchToSession(1);
  ASSERT_TRUE(manager->HasPendingUnsavedSessionAction());
  manager->ConfirmPendingUnsavedSessionActionSaveAndContinue();
  EXPECT_FALSE(manager->HasPendingUnsavedSessionAction());
  EXPECT_EQ(manager->GetCurrentSessionIndex(), 1u);
  EXPECT_TRUE(std::filesystem::exists(project_a));

  manager->SwitchToSession(0);
  EXPECT_FALSE(manager->IsCurrentProjectDirty());
}

TEST(EditorManagerProjectActionsTest,
     SaveAndContinueRefusesProjectDraftWithoutDestination) {
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  ScopedTempDir temp_dir(MakeTempDir("yaze_project_draft_guard"));
  const auto rom_a = temp_dir.path / "a.sfc";
  const auto rom_b = temp_dir.path / "b.sfc";
  WriteRomFile(rom_a, "PROJECT DRAFT A");
  WriteRomFile(rom_b, "PROJECT DRAFT B");

  ASSERT_OK(manager->OpenRomOrProject(rom_a.string()));
  ASSERT_OK(manager->OpenRomOrProject(rom_b.string()));
  manager->SwitchToSession(0);
  ASSERT_EQ(manager->GetCurrentSessionIndex(), 0u);

  auto* file_editor = manager->project_file_editor();
  ASSERT_NE(file_editor, nullptr);
  ASSERT_OK(file_editor->NewFile());
  file_editor->set_active(true);

  manager->SwitchToSession(1);
  ASSERT_TRUE(manager->HasPendingUnsavedSessionAction());
  EXPECT_NE(manager->GetPendingUnsavedSessionActionPrompt().find(
                "unsaved project-file draft"),
            std::string::npos);
  manager->ConfirmPendingUnsavedSessionActionSaveAndContinue();

  EXPECT_FALSE(manager->HasPendingUnsavedSessionAction());
  EXPECT_EQ(manager->GetCurrentSessionIndex(), 0u);
  EXPECT_TRUE(file_editor->IsModified());
  ASSERT_FALSE(manager->toast_manager()->GetHistory().empty());
  EXPECT_NE(manager->toast_manager()->GetHistory().front().message.find(
                "use Save As first"),
            std::string::npos);
}

TEST(EditorManagerProjectActionsTest,
     ProjectFileNewAndOpenRefuseToDiscardModifiedDraft) {
  ScopedTempDir temp_dir(MakeTempDir("yaze_project_draft_replace_guard"));
  const auto other_path = temp_dir.path / "other.yaze";
  WriteProjectFile(other_path, "Other Project", temp_dir.path / "other.sfc");

  ProjectFileEditor editor;
  ASSERT_OK(editor.NewFile());
  auto draft = editor.CaptureState();
  draft.text = "sentinel modified draft";
  draft.modified = true;
  editor.RestoreState(draft, nullptr);
  EXPECT_EQ(editor.NewFile().code(), absl::StatusCode::kFailedPrecondition);
  EXPECT_EQ(editor.LoadFile(other_path.string()).code(),
            absl::StatusCode::kFailedPrecondition);
  EXPECT_TRUE(editor.IsModified());
  EXPECT_TRUE(editor.filepath().empty());
  EXPECT_EQ(editor.CaptureState().text, "sentinel modified draft");
}

TEST(EditorManagerProjectActionsTest,
     RawProjectSaveRebindsSessionBeforeStructuredSave) {
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  ScopedTempDir temp_dir(MakeTempDir("yaze_raw_project_rebind"));
  const auto rom_path = temp_dir.path / "game.sfc";
  const auto project_path = temp_dir.path / "game.yaze";
  WriteRomFile(rom_path, "RAW REBIND ROM");
  WriteProjectFile(project_path, "Before Raw Save", rom_path);

  ASSERT_OK(manager->OpenRomOrProject(project_path.string()));
  manager->ShowProjectFileEditor();
  auto* editor = manager->project_file_editor();
  auto* session = manager->session_coordinator()->GetActiveRomSession();
  ASSERT_NE(editor, nullptr);
  ASSERT_NE(session, nullptr);
  auto* version_manager = session->version_manager.get();

  MakeModifiedProjectDraft(editor, manager->GetCurrentProject(),
                           ProjectFileContents("After Raw Save", rom_path));
  ASSERT_OK(editor->SaveFile());
  EXPECT_EQ(manager->GetCurrentProject()->name, "After Raw Save");
  ASSERT_TRUE(session->project_context.has_value());
  EXPECT_EQ(session->project_context->name, "After Raw Save");
  EXPECT_EQ(session->version_manager.get(), version_manager);

  ASSERT_OK(manager->SaveProject());
  project::YazeProject reopened;
  ASSERT_OK(reopened.Open(project_path.string()));
  EXPECT_EQ(reopened.name, "After Raw Save");
}

TEST(EditorManagerProjectActionsTest, RawProjectSaveRejectsBackingFileChanges) {
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  ScopedTempDir temp_dir(MakeTempDir("yaze_raw_project_backing_guard"));
  const auto rom_path = temp_dir.path / "game.sfc";
  const auto other_rom_path = temp_dir.path / "other.sfc";
  const auto project_path = temp_dir.path / "game.yaze";
  WriteRomFile(rom_path, "RAW BACKING ROM");
  WriteRomFile(other_rom_path, "OTHER BACKING ROM");
  WriteProjectFile(project_path, "Backing Guard", rom_path);
  const std::string descriptor_before = ReadFile(project_path);

  ASSERT_OK(manager->OpenRomOrProject(project_path.string()));
  manager->ShowProjectFileEditor();
  auto* editor = manager->project_file_editor();
  MakeModifiedProjectDraft(
      editor, manager->GetCurrentProject(),
      ProjectFileContents("Backing Guard", other_rom_path));

  EXPECT_EQ(editor->SaveFile().code(), absl::StatusCode::kFailedPrecondition);
  EXPECT_TRUE(editor->IsModified());
  EXPECT_EQ(ReadFile(project_path), descriptor_before);
  EXPECT_TRUE(SessionCoordinator::PathsReferToSameBackingFile(
      manager->GetCurrentProject()->rom_filename, rom_path.string()));
}

TEST(EditorManagerProjectActionsTest,
     RawSaveAsResolvesStructuredAndRawDraftConflict) {
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  ScopedTempDir temp_dir(MakeTempDir("yaze_project_draft_conflict"));
  const auto rom_path = temp_dir.path / "game.sfc";
  const auto project_path = temp_dir.path / "game.yaze";
  const auto raw_copy_path = temp_dir.path / "raw-copy.yaze";
  WriteRomFile(rom_path, "DRAFT CONFLICT ROM");
  WriteProjectFile(project_path, "Original Project", rom_path);

  ASSERT_OK(manager->OpenRomOrProject(project_path.string()));
  manager->ShowProjectFileEditor();
  auto* editor = manager->project_file_editor();
  MakeModifiedProjectDraft(editor, manager->GetCurrentProject(),
                           ProjectFileContents("Raw Draft", rom_path));
  manager->GetCurrentProject()->name = "Structured Draft";
  manager->MarkCurrentProjectDirty();

  EXPECT_EQ(editor->SaveFile().code(), absl::StatusCode::kFailedPrecondition);
  EXPECT_EQ(manager->SaveProject().code(),
            absl::StatusCode::kFailedPrecondition);
  ASSERT_OK(editor->SaveFileAs(raw_copy_path.string()));
  EXPECT_FALSE(editor->IsModified());
  ASSERT_OK(manager->SaveProject());

  project::YazeProject structured;
  project::YazeProject raw_copy;
  ASSERT_OK(structured.Open(project_path.string()));
  ASSERT_OK(raw_copy.Open(raw_copy_path.string()));
  EXPECT_EQ(structured.name, "Structured Draft");
  EXPECT_EQ(raw_copy.name, "Raw Draft");
}

TEST(EditorManagerProjectActionsTest, AutosavePersistsProjectOnlyWork) {
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  ScopedTempDir temp_dir(MakeTempDir("yaze_project_only_autosave"));
  const auto rom_path = temp_dir.path / "game.sfc";
  const auto project_path = temp_dir.path / "game.yaze";
  WriteRomFile(rom_path, "PROJECT AUTOSAVE ROM");
  WriteProjectFile(project_path, "Before Autosave", rom_path);
  ASSERT_OK(manager->OpenRomOrProject(project_path.string()));
  manager->ShowProjectFileEditor();

  manager->GetCurrentProject()->name = "After Autosave";
  manager->MarkCurrentProjectDirty();
  ASSERT_OK(manager->AutosaveActiveSession());
  EXPECT_FALSE(manager->IsCurrentProjectDirty());
  EXPECT_NE(manager->project_file_editor()->CaptureState().text.find(
                "name=After Autosave"),
            std::string::npos);

  project::YazeProject reopened;
  ASSERT_OK(reopened.Open(project_path.string()));
  EXPECT_EQ(reopened.name, "After Autosave");
}

TEST(EditorManagerProjectActionsTest,
     DungeonRoomRenameMarksAuthoritativeProjectAndSurvivesSave) {
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  ScopedTempDir temp_dir(MakeTempDir("yaze_project_room_rename"));
  const auto rom_path = temp_dir.path / "game.sfc";
  const auto project_path = temp_dir.path / "game.yaze";
  const auto other_rom = temp_dir.path / "other.sfc";
  WriteRomFile(rom_path, "ROOM RENAME ROM");
  WriteRomFile(other_rom, "ROOM RENAME OTHER");
  WriteProjectFile(project_path, "Room Rename", rom_path);
  ASSERT_OK(manager->OpenRomOrProject(project_path.string()));
  ASSERT_FALSE(manager->IsCurrentProjectDirty());

  auto* dungeon = manager->GetCurrentEditorSet()->GetDungeonEditor();
  ASSERT_NE(dungeon, nullptr);
  ASSERT_OK(dungeon->ApplyRoomLabelEdit(0x25, std::string("Flooded Hall")));
  EXPECT_TRUE(manager->IsCurrentProjectDirty());
  EXPECT_EQ(
      dungeon_project_labels::GetRoomLabel(manager->GetCurrentProject(), 0x25),
      "Flooded Hall");

  // Save Project serializes EditorManager's project, not the session copy.
  ASSERT_OK(manager->SaveProject());
  EXPECT_FALSE(manager->IsCurrentProjectDirty());
  {
    project::YazeProject reopened;
    ASSERT_OK(reopened.Open(project_path.string()));
    EXPECT_EQ(dungeon_project_labels::GetRoomLabel(&reopened, 0x25),
              "Flooded Hall");
  }

  ASSERT_OK(dungeon->ApplyRoomLabelEdit(0x25, std::nullopt));
  EXPECT_TRUE(manager->IsCurrentProjectDirty());
  ASSERT_OK(manager->SaveProject());
  {
    project::YazeProject reopened;
    ASSERT_OK(reopened.Open(project_path.string()));
    EXPECT_FALSE(dungeon_project_labels::HasCustomRoomLabel(&reopened, 0x25));
  }

  // A dungeon editor whose session is not active must not edit the project
  // that another session owns.
  ASSERT_OK(manager->OpenRomOrProject(other_rom.string()));
  const auto refused =
      dungeon->ApplyRoomLabelEdit(0x25, std::string("Wrong Session"));
  EXPECT_TRUE(absl::IsFailedPrecondition(refused)) << refused;
  EXPECT_FALSE(dungeon_project_labels::HasCustomRoomLabel(
      manager->GetCurrentProject(), 0x25));
}

TEST(EditorManagerProjectActionsTest,
     DungeonRoomRenameAndResetRefreshGlobalRoomLabel) {
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  ScopedTempDir temp_dir(MakeTempDir("yaze_project_room_label_refresh"));
  const auto rom_path = temp_dir.path / "game.sfc";
  const auto project_path = temp_dir.path / "game.yaze";
  const auto other_rom = temp_dir.path / "other.sfc";
  WriteRomFile(rom_path, "ROOM LABEL REFRESH ROM");
  WriteRomFile(other_rom, "ROOM LABEL REFRESH OTHER");
  WriteProjectFile(project_path, "Room Label Refresh", rom_path);
  ASSERT_OK(manager->OpenRomOrProject(project_path.string()));
  ASSERT_FALSE(manager->IsCurrentProjectDirty());
  const std::string default_label = zelda3::GetRoomLabel(0x25);
  ASSERT_NE(default_label, "Lyra Native Rename");

  auto* dungeon = manager->GetCurrentEditorSet()->GetDungeonEditor();
  ASSERT_NE(dungeon, nullptr);

  // Matrix captions, search, and navigation read the global provider, so a
  // rename must be visible there without reopening the project.
  ASSERT_OK(
      dungeon->ApplyRoomLabelEdit(0x25, std::string("Lyra Native Rename")));
  EXPECT_EQ(zelda3::GetRoomLabel(0x25), "Lyra Native Rename");
  EXPECT_TRUE(manager->IsCurrentProjectDirty());
  EXPECT_FALSE(manager->GetCurrentRom()->dirty());

  ASSERT_OK(dungeon->ApplyRoomLabelEdit(0x25, std::nullopt));
  EXPECT_EQ(zelda3::GetRoomLabel(0x25), default_label);
  EXPECT_TRUE(manager->IsCurrentProjectDirty());
  EXPECT_FALSE(manager->GetCurrentRom()->dirty());

  // Opening another ROM over unsaved project work only queues a prompt.
  ASSERT_OK(manager->SaveProject());
  ASSERT_FALSE(manager->IsCurrentProjectDirty());
  const size_t project_session_id = manager->GetCurrentSessionId();
  ASSERT_OK(manager->OpenRomOrProject(other_rom.string()));
  ASSERT_NE(manager->GetCurrentSessionId(), project_session_id);
  const std::string other_session_label = zelda3::GetRoomLabel(0x25);

  const auto refused =
      dungeon->ApplyRoomLabelEdit(0x25, std::string("Wrong Session"));
  EXPECT_TRUE(absl::IsFailedPrecondition(refused)) << refused;
  EXPECT_EQ(zelda3::GetRoomLabel(0x25), other_session_label);
}

TEST(EditorManagerProjectActionsTest,
     StructuredSaveRebasesRawDraftBeforeLaterRawSave) {
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  ScopedTempDir temp_dir(MakeTempDir("yaze_structured_save_raw_rebase"));
  const auto rom_path = temp_dir.path / "game.sfc";
  const auto project_path = temp_dir.path / "game.yaze";
  WriteRomFile(rom_path, "STRUCTURED REBASE ROM");
  WriteProjectFile(project_path, "Before Structured Save", rom_path);
  ASSERT_OK(manager->OpenRomOrProject(project_path.string()));
  manager->ShowProjectFileEditor();

  manager->GetCurrentProject()->name = "After Structured Save";
  manager->MarkCurrentProjectDirty();
  ASSERT_OK(manager->SaveProject());

  auto* editor = manager->project_file_editor();
  auto raw_state = editor->CaptureState();
  EXPECT_NE(raw_state.text.find("name=After Structured Save"),
            std::string::npos);
  const auto autosave_pos = raw_state.text.find("autosave_enabled=false");
  ASSERT_NE(autosave_pos, std::string::npos);
  raw_state.text.replace(autosave_pos,
                         std::string("autosave_enabled=false").size(),
                         "autosave_enabled=true");
  raw_state.modified = true;
  editor->RestoreState(raw_state, manager->GetCurrentProject());
  ASSERT_OK(editor->SaveFile());

  project::YazeProject reopened;
  ASSERT_OK(reopened.Open(project_path.string()));
  EXPECT_EQ(reopened.name, "After Structured Save");
  EXPECT_TRUE(reopened.workspace_settings.autosave_enabled);
}

TEST(EditorManagerProjectActionsTest,
     StructuredSaveAsRebasesCleanRawProjectEditor) {
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  ScopedTempDir temp_dir(MakeTempDir("yaze_structured_save_as_rebase"));
  const auto rom_path = temp_dir.path / "game.sfc";
  const auto old_project_path = temp_dir.path / "old.yaze";
  const auto new_project_path = temp_dir.path / "new.yaze";
  WriteRomFile(rom_path, "SAVE AS REBASE ROM");
  WriteProjectFile(old_project_path, "Save As Project", rom_path);

  ASSERT_OK(manager->OpenRomOrProject(old_project_path.string()));
  manager->ShowProjectFileEditor();
  ASSERT_FALSE(manager->project_file_editor()->IsModified());
  manager->GetCurrentProject()->name = "Updated Save As Project";
  manager->MarkCurrentProjectDirty();
  ASSERT_OK(manager->SaveProjectAs(new_project_path.string()));

  auto* session = manager->session_coordinator()->GetActiveRomSession();
  ASSERT_NE(session, nullptr);
  EXPECT_TRUE(SessionCoordinator::PathsReferToSameBackingFile(
      manager->project_file_editor()->filepath(), new_project_path.string()));
  EXPECT_TRUE(SessionCoordinator::PathsReferToSameBackingFile(
      session->project_file_editor_state.filepath, new_project_path.string()));
  EXPECT_NE(manager->project_file_editor()->CaptureState().text.find(
                "name=Updated Save As Project"),
            std::string::npos);
  EXPECT_FALSE(manager->project_file_editor()->IsModified());
}

TEST(EditorManagerProjectActionsTest,
     CreateNewProjectFromRomPersistsAndAdoptsSessionContext) {
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  ScopedTempDir temp_dir(MakeTempDir("yaze_project_creation_adoption"));
  const auto rom_path = temp_dir.path / "game.sfc";
  const auto project_path = temp_dir.path / "oracle-test.yaze";
  WriteRomFile(rom_path, "CREATE PROJECT ROM");

  ASSERT_OK(manager->CreateNewProjectFromRom("Vanilla ROM Hack",
                                             rom_path.string(), "Oracle Test",
                                             project_path.string()));
  ASSERT_TRUE(std::filesystem::exists(project_path));
  auto* session = manager->session_coordinator()->GetActiveRomSession();
  ASSERT_NE(session, nullptr);
  ASSERT_TRUE(session->project_context.has_value());
  EXPECT_EQ(manager->GetCurrentProject()->name, "Oracle Test");
  EXPECT_EQ(session->project_context->name, "Oracle Test");
  EXPECT_TRUE(SessionCoordinator::PathsReferToSameBackingFile(
      session->project_context->filepath, project_path.string()));
  EXPECT_TRUE(SessionCoordinator::PathsReferToSameBackingFile(
      session->project_context->rom_filename, rom_path.string()));
  EXPECT_EQ(manager->GetVersionManager(), session->version_manager.get());

  project::YazeProject reopened;
  ASSERT_OK(reopened.Open(project_path.string()));
  EXPECT_EQ(reopened.name, "Oracle Test");
  EXPECT_TRUE(SessionCoordinator::PathsReferToSameBackingFile(
      reopened.rom_filename, rom_path.string()));
}

// Opening a project must not run `git init`. The project file carries
// git_repository=. the way a copied Oracle of Secrets folder does, so that
// value alone must not count as opting in.
TEST(EditorManagerProjectActionsTest,
     OpenProjectWithoutGitDoesNotCreateRepository) {
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  manager->Initialize(renderer.get(), "");
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  ScopedTempDir temp_dir(MakeTempDir("yaze_open_project_no_git"));
  const auto rom_path = temp_dir.path / "game.sfc";
  const auto project_path = temp_dir.path / "game.yaze";
  WriteRomFile(rom_path, "NO GIT ROM");
  {
    std::ofstream out(project_path, std::ios::binary | std::ios::trunc);
    ASSERT_TRUE(out.is_open());
    out << ProjectFileContents("No Git", rom_path)
        << "\n[build]\ngit_repository=.\ntrack_changes=true\n";
    ASSERT_TRUE(out.good());
  }
  ASSERT_FALSE(std::filesystem::exists(temp_dir.path / ".git"));

  ASSERT_OK(manager->OpenRomOrProject(project_path.string()));

  EXPECT_FALSE(std::filesystem::exists(temp_dir.path / ".git"));
  ASSERT_NE(manager->GetVersionManager(), nullptr);
  EXPECT_FALSE(manager->GetVersionManager()->IsGitInitialized());
}

TEST(EditorManagerProjectActionsTest,
     CreateNewProjectDoesNotCreateGitRepository) {
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  manager->Initialize(renderer.get(), "");
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  ScopedTempDir temp_dir(MakeTempDir("yaze_create_project_no_git"));
  const auto rom_path = temp_dir.path / "game.sfc";
  const auto project_path = temp_dir.path / "created.yaze";
  WriteRomFile(rom_path, "CREATE NO GIT ROM");

  ASSERT_OK(manager->CreateNewProjectFromRom(
      "Vanilla ROM Hack", rom_path.string(), "Created", project_path.string()));

  ASSERT_TRUE(std::filesystem::exists(project_path));
  EXPECT_FALSE(std::filesystem::exists(temp_dir.path / ".git"));
  ASSERT_NE(manager->GetVersionManager(), nullptr);
  EXPECT_FALSE(manager->GetVersionManager()->IsGitInitialized());
}

// A project folder that is already a repository keeps working: open records
// it in git_repository, and the check resolves against the project directory
// rather than the test's working directory.
TEST(EditorManagerProjectActionsTest, OpenProjectAdoptsExistingGitRepository) {
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  manager->Initialize(renderer.get(), "");
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  ScopedTempDir temp_dir(MakeTempDir("yaze_open_project_existing_git"));
  const auto rom_path = temp_dir.path / "game.sfc";
  const auto project_path = temp_dir.path / "game.yaze";
  // A .git entry is all the adopt check reads; no git process runs.
  std::filesystem::create_directories(temp_dir.path / ".git");
  WriteRomFile(rom_path, "EXISTING GIT ROM");
  WriteProjectFile(project_path, "Existing Git", rom_path);

  ASSERT_OK(manager->OpenRomOrProject(project_path.string()));

  EXPECT_EQ(manager->GetCurrentProject()->git_repository, ".");
  auto* session = manager->session_coordinator()->GetActiveRomSession();
  ASSERT_NE(session, nullptr);
  ASSERT_TRUE(session->project_context.has_value());
  EXPECT_EQ(session->project_context->git_repository, ".");
  ASSERT_NE(manager->GetVersionManager(), nullptr);
  EXPECT_TRUE(manager->GetVersionManager()->IsGitInitialized());
}

TEST(EditorManagerProjectActionsTest,
     CreateNewProjectRoutesToGuidedDialogWithoutMutatingSession) {
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  ScopedTempDir temp_dir(MakeTempDir("yaze_guided_project_creation"));
  const auto rom_path = temp_dir.path / "game.sfc";
  WriteRomFile(rom_path, "GUIDED PROJECT ROM");
  ASSERT_OK(manager->OpenRomOrProject(rom_path.string()));

  Rom* const rom = manager->GetCurrentRom();
  const size_t session_id = manager->GetCurrentSessionId();
  const size_t session_count =
      manager->session_coordinator()->GetTotalSessionCount();
  const std::string project_name = manager->GetCurrentProject()->name;
  const std::string project_path = manager->GetCurrentProject()->filepath;
  ASSERT_NE(manager->ui_coordinator(), nullptr);
  ASSERT_FALSE(manager->ui_coordinator()->IsNewProjectDialogOpen());

  ASSERT_OK(manager->CreateNewProject("ZSCustomOverworld v3"));

  EXPECT_TRUE(manager->ui_coordinator()->IsNewProjectDialogOpen());
  EXPECT_EQ(manager->GetCurrentRom(), rom);
  EXPECT_EQ(manager->GetCurrentSessionId(), session_id);
  EXPECT_EQ(manager->session_coordinator()->GetTotalSessionCount(),
            session_count);
  EXPECT_EQ(manager->GetCurrentProject()->name, project_name);
  EXPECT_EQ(manager->GetCurrentProject()->filepath, project_path);
}

TEST(EditorManagerProjectActionsTest,
     CreateNewProjectReusesAlreadyLoadedRawRomSession) {
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  ScopedTempDir temp_dir(MakeTempDir("yaze_project_creation_raw_reuse"));
  const auto rom_path = temp_dir.path / "game.sfc";
  const auto project_path = temp_dir.path / "game.yaze";
  WriteRomFile(rom_path, "CREATE REUSE ROM");
  ASSERT_OK(manager->OpenRomOrProject(rom_path.string()));
  const size_t session_count =
      manager->session_coordinator()->GetTotalSessionCount();

  ASSERT_OK(manager->CreateNewProjectFromRom("ZSCustomOverworld v3",
                                             rom_path.string(), "Reuse Project",
                                             project_path.string()));
  EXPECT_EQ(manager->session_coordinator()->GetTotalSessionCount(),
            session_count);
  EXPECT_EQ(manager->GetCurrentProject()->name, "Reuse Project");
  EXPECT_TRUE(std::filesystem::exists(project_path));
  EXPECT_TRUE(manager->GetCurrentProject()
                  ->feature_flags.overworld.kLoadCustomOverworld);
  EXPECT_TRUE(manager->GetCurrentProject()->feature_flags.kSaveAllPalettes);
  EXPECT_TRUE(manager->GetCurrentProject()->feature_flags.kSaveGfxGroups);
}

TEST(EditorManagerProjectActionsTest,
     CreateNewProjectRollsBackAndCanRetryAfterDescriptorFinalizeFailure) {
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  ScopedTempDir temp_dir(MakeTempDir("yaze_project_creation_retry"));
  const auto rom_path = temp_dir.path / "game.sfc";
  const auto blocker = temp_dir.path / "not_a_directory";
  const auto failed_project_path = blocker / "cannot-create.yaze";
  const auto valid_project_path = temp_dir.path / "retry-succeeded.yaze";
  WriteRomFile(rom_path, "CREATE RETRY ROM");
  {
    std::ofstream out(blocker, std::ios::binary | std::ios::trunc);
    ASSERT_TRUE(out.is_open());
    out << "blocker";
  }

  const auto first_status = manager->CreateNewProjectFromRom(
      "Vanilla ROM Hack", rom_path.string(), "Retry Project",
      failed_project_path.string());
  EXPECT_FALSE(first_status.ok());
  EXPECT_FALSE(std::filesystem::exists(failed_project_path));
  EXPECT_EQ(manager->session_coordinator()->GetTotalSessionCount(), 0u);
  EXPECT_EQ(manager->GetCurrentRom(), nullptr);
  EXPECT_FALSE(manager->GetCurrentProject()->project_opened());

  ASSERT_OK(manager->OpenRomOrProject(rom_path.string()));
  Rom* const raw_rom = manager->GetCurrentRom();
  ASSERT_NE(raw_rom, nullptr);
  EXPECT_FALSE(manager
                   ->CreateNewProjectFromRom("ZSCustomOverworld v3",
                                             rom_path.string(), "Retry Project",
                                             failed_project_path.string())
                   .ok());
  EXPECT_EQ(manager->session_coordinator()->GetTotalSessionCount(), 1u);
  EXPECT_EQ(manager->GetCurrentRom(), raw_rom);
  EXPECT_FALSE(manager->GetCurrentProject()->project_opened());

  ASSERT_OK(manager->CreateNewProjectFromRom("ZSCustomOverworld v3",
                                             rom_path.string(), "Retry Project",
                                             valid_project_path.string()));
  EXPECT_EQ(manager->session_coordinator()->GetTotalSessionCount(), 1u);
  EXPECT_TRUE(std::filesystem::exists(valid_project_path));
  EXPECT_EQ(manager->GetCurrentProject()->name, "Retry Project");
  auto* session = manager->session_coordinator()->GetActiveRomSession();
  ASSERT_NE(session, nullptr);
  ASSERT_TRUE(session->project_context.has_value());
  EXPECT_TRUE(SessionCoordinator::PathsReferToSameBackingFile(
      session->project_context->filepath, valid_project_path.string()));
  EXPECT_TRUE(session->project_context->feature_flags.kSaveAllPalettes);
}

TEST(EditorManagerProjectActionsTest,
     RomLoadOptionsProjectCreationDoesNotReusePriorProjectState) {
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  ScopedTempDir temp_dir(MakeTempDir("yaze_sequential_project_creation"));
  const auto first_rom_path = temp_dir.path / "first.sfc";
  const auto second_rom_path = temp_dir.path / "second.sfc";
  const auto first_project_path = temp_dir.path / "first.yaze";
  const auto second_project_path = temp_dir.path / "second.yaze";
  WriteRomFile(first_rom_path, "FIRST PROJECT ROM");
  WriteRomFile(second_rom_path, "SECOND PROJECT ROM");

  ASSERT_OK(manager->CreateNewProjectFromRom(
      "Vanilla ROM Hack", first_rom_path.string(), "First Project",
      first_project_path.string()));
  EXPECT_EQ(manager->GetCurrentProject()->music_persistence.storage_key,
            "First_Project_music");

  // Loading another raw ROM is the state immediately before the load-options
  // dialog confirms its optional "Create associated project" action.
  ASSERT_OK(manager->OpenRomOrProject(second_rom_path.string()));
  ASSERT_OK(manager->FinalizeNewProject("Second Project",
                                        second_project_path.string()));

  project::YazeProject reopened;
  ASSERT_OK(reopened.Open(second_project_path.string()));
  EXPECT_EQ(reopened.music_persistence.storage_key, "Second_Project_music");
  EXPECT_NE(reopened.music_persistence.storage_key, "First_Project_music");
  EXPECT_TRUE(SessionCoordinator::PathsReferToSameBackingFile(
      reopened.rom_filename, second_rom_path.string()));
}

// Interactive opens (File > Open, Recent Files, drag and drop) ask for load
// options. Startup files and automation pass kNoPrompt and never wait on the
// dialog.
TEST(EditorManagerProjectActionsTest,
     RawRomOpenAsksForLoadOptionsOnlyWhenPrompted) {
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  // Reopening an open path only activates its session, so each open uses its
  // own file.
  ScopedTempDir temp_dir(MakeTempDir("yaze_load_options_prompt"));
  const auto quiet_rom_path = temp_dir.path / "quiet.sfc";
  const auto asked_rom_path = temp_dir.path / "asked.sfc";
  WriteRomFile(quiet_rom_path, "QUIET ROM");
  WriteRomFile(asked_rom_path, "ASKED ROM");

  ASSERT_OK(manager->OpenRomOrProject(
      quiet_rom_path.string(), EditorManager::LoadOptionsPrompt::kNoPrompt));
  ASSERT_NE(manager->GetCurrentRom(), nullptr);
  EXPECT_FALSE(manager->IsRomLoadOptionsOpen());

  ASSERT_OK(manager->OpenRomOrProject(asked_rom_path.string()));
  ASSERT_NE(manager->GetCurrentRom(), nullptr);
  EXPECT_TRUE(SessionCoordinator::PathsReferToSameBackingFile(
      manager->GetCurrentRom()->filename(), asked_rom_path.string()));
  EXPECT_TRUE(manager->IsRomLoadOptionsOpen());
}

// A choice remembered for a ROM file applies before assets load and replaces
// the dialog. It sets flags only; it never changes the ROM.
TEST(EditorManagerProjectActionsTest,
     RememberedRomLoadChoiceSkipsLoadOptionsAndLeavesRomUnchanged) {
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);
  const core::FeatureFlags::Flags saved_flags = core::FeatureFlags::get();
  absl::Cleanup restore_flags = [&saved_flags] {
    core::FeatureFlags::get() = saved_flags;
  };

  ScopedTempDir temp_dir(MakeTempDir("yaze_remembered_load_options"));
  const auto rom_path = temp_dir.path / "remembered.sfc";
  WriteRomFile(rom_path, "REMEMBERED ROM");

  Rom probe;
  ASSERT_OK(probe.LoadFromFile(rom_path.string()));
  const int zso_byte = zelda3::OverworldVersionHelper::GetAsmVersion(probe);
  RomLoadOptionsDialog::LoadOptions options;
  options.enable_custom_overworld = true;
  options.save_gfx_groups = true;
  options.selected_preset = "ZSCustomOverworld v3 (Recommended)";
  manager->user_settings()
      .prefs()
      .rom_load_choices[RomLoadOptionsDialog::RomChoiceKey(rom_path.string())] =
      RomLoadOptionsDialog::EncodeRememberedChoice(options, zso_byte);

  ASSERT_OK(manager->OpenRomOrProject(rom_path.string()));
  Rom* const rom = manager->GetCurrentRom();
  ASSERT_NE(rom, nullptr);
  EXPECT_FALSE(manager->IsRomLoadOptionsOpen());
  EXPECT_TRUE(core::FeatureFlags::get().overworld.kLoadCustomOverworld);
  EXPECT_TRUE(core::FeatureFlags::get().kSaveGfxGroups);
  EXPECT_FALSE(rom->dirty());
  EXPECT_EQ(zelda3::OverworldVersionHelper::GetAsmVersion(*rom), zso_byte);
}

// A new project owns its feature flags, so creating one from a ROM never asks
// for load options.
TEST(EditorManagerProjectActionsTest, ProjectCreationFromRomSkipsLoadOptions) {
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  ScopedTempDir temp_dir(MakeTempDir("yaze_project_creation_load_options"));
  const auto rom_path = temp_dir.path / "created.sfc";
  const auto project_path = temp_dir.path / "created.yaze";
  WriteRomFile(rom_path, "CREATED PROJECT ROM");

  ASSERT_OK(manager->CreateNewProjectFromRom(
      "Vanilla ROM Hack", rom_path.string(), "Created Project",
      project_path.string()));
  ASSERT_NE(manager->GetCurrentRom(), nullptr);
  EXPECT_FALSE(manager->IsRomLoadOptionsOpen());
}

// The unsaved-work guard replays an open after the user decides. The replay
// keeps the caller's prompt choice in both directions.
TEST(EditorManagerProjectActionsTest,
     GuardedRawRomOpenReplayKeepsPromptChoice) {
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  ScopedTempDir temp_dir(MakeTempDir("yaze_guarded_load_options"));
  const auto first_rom_path = temp_dir.path / "first.sfc";
  const auto quiet_rom_path = temp_dir.path / "quiet.sfc";
  const auto asked_rom_path = temp_dir.path / "asked.sfc";
  WriteRomFile(first_rom_path, "FIRST GUARDED ROM");
  WriteRomFile(quiet_rom_path, "QUIET GUARDED ROM");
  WriteRomFile(asked_rom_path, "ASKED GUARDED ROM");

  ASSERT_OK(manager->OpenRomOrProject(
      first_rom_path.string(), EditorManager::LoadOptionsPrompt::kNoPrompt));
  ASSERT_NE(manager->GetCurrentRom(), nullptr);
  manager->GetCurrentRom()->set_dirty(true);

  ASSERT_OK(manager->OpenRomOrProject(
      quiet_rom_path.string(), EditorManager::LoadOptionsPrompt::kNoPrompt));
  ASSERT_TRUE(manager->HasPendingUnsavedSessionAction());
  EXPECT_EQ(manager->session_coordinator()->GetTotalSessionCount(), 1u);
  manager->ConfirmPendingUnsavedSessionActionDiscardAndContinue();
  ASSERT_NE(manager->GetCurrentRom(), nullptr);
  EXPECT_TRUE(SessionCoordinator::PathsReferToSameBackingFile(
      manager->GetCurrentRom()->filename(), quiet_rom_path.string()));
  EXPECT_FALSE(manager->IsRomLoadOptionsOpen());

  manager->GetCurrentRom()->set_dirty(true);
  ASSERT_OK(manager->OpenRomOrProject(asked_rom_path.string()));
  ASSERT_TRUE(manager->HasPendingUnsavedSessionAction());
  EXPECT_FALSE(manager->IsRomLoadOptionsOpen());
  manager->ConfirmPendingUnsavedSessionActionDiscardAndContinue();
  ASSERT_NE(manager->GetCurrentRom(), nullptr);
  EXPECT_TRUE(SessionCoordinator::PathsReferToSameBackingFile(
      manager->GetCurrentRom()->filename(), asked_rom_path.string()));
  EXPECT_TRUE(manager->IsRomLoadOptionsOpen());
}

// Runs EditorManager through real ImGui frames and presses controls in the
// ROM load options dialog the way a click would.
class LoadOptionsDialogFrames {
 public:
  explicit LoadOptionsDialogFrames(EditorManager& manager)
      : manager_(manager),
        title_(absl::StrFormat("%s ROM Load Options", ICON_MD_SETTINGS)) {
    // Window state saved by other runs must not reach the dialog.
    ImGui::GetIO().IniFilename = nullptr;
  }

  // Runs one frame. Returns true when the dialog window drew in it.
  bool Run() {
    ImGuiIO& io = ImGui::GetIO();
    io.DisplaySize = ImVec2(1280.0f, 720.0f);
    io.DeltaTime = 1.0f / 60.0f;
    ImGui::NewFrame();
    EXPECT_OK(manager_.Update());
    ImGui::Render();
    const ImGuiWindow* window = ImGui::FindWindowByName(title_.c_str());
    return window != nullptr &&
           window->LastFrameActive == ImGui::GetFrameCount();
  }

  // Activates the dialog control with this label in the next frame. Returns
  // true when the dialog drew in that frame and the control took the press,
  // which leaves it the active item when the frame ends.
  // The options sit in the "##RomLoadOptionsBody" child and the footer
  // (Remember, Cancel, Continue/Apply) in the dialog itself, so the body is
  // tried first and the dialog second.
  bool Press(const std::string& label, const std::string& scope = {}) {
    ImGuiWindow* window = ImGui::FindWindowByName(title_.c_str());
    if (window == nullptr) {
      return false;
    }
    std::vector<ImGuiWindow*> hosts;
    for (ImGuiWindow* candidate : GImGui->Windows) {
      if (candidate->ParentWindow == window &&
          std::string_view(candidate->Name).find("##RomLoadOptionsBody") !=
              std::string_view::npos) {
        hosts.push_back(candidate);
      }
    }
    hosts.push_back(window);
    for (ImGuiWindow* host : hosts) {
      const ImGuiID id = scope.empty() ? host->GetID(label.c_str())
                                       : ImHashStr(label.c_str(), 0,
                                                   host->GetID(scope.c_str()));
      ImGui::ActivateItemByID(id);
      if (Run() && GImGui->ActiveId == id) {
        return true;
      }
    }
    return false;
  }

  // Unlike ActivateItemByID, mouse input must hit the visible dialog instead
  // of an overlapping startup window. Continue is the dialog's final item.
  bool ClickContinue();

 private:
  EditorManager& manager_;
  const std::string title_;
};

TEST(EditorManagerProjectActionsTest,
     FirstRomLoadOptionsStayReachableBeforeStartupPicker) {
  const core::FeatureFlags::Flags saved_flags = core::FeatureFlags::get();
  absl::Cleanup restore_flags = [&saved_flags] {
    core::FeatureFlags::get() = saved_flags;
  };
  for (const bool dashboard_was_open : {false, true}) {
    SCOPED_TRACE(dashboard_was_open);
    ScopedImGuiContext imgui;
    auto renderer = std::make_unique<gfx::NullRenderer>();
    auto manager = std::make_unique<EditorManager>();
    ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
    manager->SetAssetLoadMode(AssetLoadMode::kLazy);
    manager->user_settings().prefs().default_editor = 0;
    // This case begins without a user-selected editor. The manager's generic
    // test setup enables the Assembly category, whose existing-editor route
    // correctly wins over the picker unless we model the startup category.
    manager->window_manager().SetActiveCategory(
        WorkspaceWindowManager::kDashboardCategory, /*notify=*/false);
    manager->SetCurrentEditor(nullptr);
    ASSERT_FALSE(manager->HasOpenEditor());
    auto* ui = manager->ui_coordinator();
    ASSERT_NE(ui, nullptr);
    ui->SetStartupSurface(dashboard_was_open ? StartupSurface::kDashboard
                                             : StartupSurface::kWelcome);
    LoadOptionsDialogFrames frames(*manager);
    ScopedTempDir temp(MakeTempDir("yaze_load_options_startup_mouse"));
    const auto rom = temp.path / "game.sfc";
    WriteRomFile(rom);

    ASSERT_OK(manager->OpenRomOrProject(rom.string()));
    ASSERT_TRUE(manager->IsRomLoadOptionsOpen());
    ASSERT_TRUE(frames.Run());
    ASSERT_TRUE(frames.Run());
    EXPECT_FALSE(ui->ShouldShowWelcome());
    EXPECT_FALSE(ui->ShouldShowDashboard());
    EXPECT_FALSE(ui->IsEditorSelectionVisible());

    // "Create associated project file" starts cleared, so ClickContinue
    // takes the ROM-only path; the confirmation itself must accept mouse
    // input.
    ASSERT_TRUE(frames.ClickContinue());
    EXPECT_FALSE(manager->IsRomLoadOptionsOpen());
    EXPECT_TRUE(ui->IsEditorSelectionVisible());
    EXPECT_FALSE(manager->GetCurrentProject()->project_opened());
    EXPECT_FALSE(manager->GetCurrentRom()->dirty());
    EXPECT_TRUE(std::filesystem::exists(rom));
  }
}

// The load options dialog draws in real frames after an interactive open and
// never after a kNoPrompt open. "Remember for this ROM file" starts checked
// and "Create associated project file" starts cleared, even for a path new to
// Recent Files, so Continue closes the dialog, stores a choice for that file
// only, writes nothing beside the ROM, and leaves the ROM unchanged. The next interactive open of the file skips the
// dialog and shows the remembered-options toast.
TEST(EditorManagerProjectActionsTest,
     LoadOptionsDialogContinueRemembersChoiceAcrossFrames) {
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);
  const core::FeatureFlags::Flags saved_flags = core::FeatureFlags::get();
  absl::Cleanup restore_flags = [&saved_flags] {
    core::FeatureFlags::get() = saved_flags;
  };
  LoadOptionsDialogFrames frames(*manager);

  ScopedTempDir temp_dir(MakeTempDir("yaze_load_options_continue"));
  const auto quiet_rom_path = temp_dir.path / "quiet.sfc";
  const auto asked_rom_path = temp_dir.path / "asked.sfc";
  WriteRomFile(quiet_rom_path, "QUIET FRAME ROM");
  WriteRomFile(asked_rom_path, "ASKED FRAME ROM");
  Rom probe;
  ASSERT_OK(probe.LoadFromFile(asked_rom_path.string()));
  const int zso_byte = zelda3::OverworldVersionHelper::GetAsmVersion(probe);

  ASSERT_OK(manager->OpenRomOrProject(
      quiet_rom_path.string(), EditorManager::LoadOptionsPrompt::kNoPrompt));
  EXPECT_FALSE(frames.Run());

  ASSERT_OK(manager->OpenRomOrProject(asked_rom_path.string()));
  EXPECT_TRUE(frames.Run());
  ASSERT_TRUE(frames.Press(absl::StrFormat("%s Continue", ICON_MD_CHECK)));
  EXPECT_FALSE(manager->IsRomLoadOptionsOpen());
  EXPECT_FALSE(frames.Run());

  Rom* rom = manager->GetCurrentRom();
  ASSERT_NE(rom, nullptr);
  ASSERT_TRUE(SessionCoordinator::PathsReferToSameBackingFile(
      rom->filename(), asked_rom_path.string()));
  EXPECT_FALSE(rom->dirty());
  EXPECT_EQ(zelda3::OverworldVersionHelper::GetAsmVersion(*rom), zso_byte);
  EXPECT_FALSE(manager->GetCurrentProject()->project_opened());
  // No project file appeared beside the ROMs.
  std::vector<std::string> names;
  for (const auto& entry : std::filesystem::directory_iterator(temp_dir.path)) {
    names.push_back(entry.path().filename().string());
  }
  std::sort(names.begin(), names.end());
  EXPECT_EQ(names, (std::vector<std::string>{"asked.sfc", "quiet.sfc"}));
  const auto& choices = manager->user_settings().prefs().rom_load_choices;
  EXPECT_EQ(choices.size(), 1u);
  EXPECT_TRUE(
      choices.contains(RomLoadOptionsDialog::RomChoiceKey(rom->filename())));

  // Closing the session makes the next open load the file again instead of
  // switching to its session.
  manager->CloseRom();
  ASSERT_OK(manager->OpenRomOrProject(asked_rom_path.string()));
  EXPECT_FALSE(manager->IsRomLoadOptionsOpen());
  EXPECT_FALSE(frames.Run());
  rom = manager->GetCurrentRom();
  ASSERT_NE(rom, nullptr);
  EXPECT_FALSE(rom->dirty());
  EXPECT_EQ(zelda3::OverworldVersionHelper::GetAsmVersion(*rom), zso_byte);
  const auto& history = manager->toast_manager()->GetHistory();
  EXPECT_TRUE(
      std::any_of(history.begin(), history.end(), [](const auto& entry) {
        return entry.message ==
               "Opened with this ROM's remembered load options";
      }));
}

// Cancel closes the dialog and remembers nothing, though "Remember for this
// ROM file" starts checked, so the next interactive open of the file asks
// again.
TEST(EditorManagerProjectActionsTest,
     LoadOptionsDialogCancelRemembersNothingAcrossFrames) {
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);
  const core::FeatureFlags::Flags saved_flags = core::FeatureFlags::get();
  absl::Cleanup restore_flags = [&saved_flags] {
    core::FeatureFlags::get() = saved_flags;
  };
  LoadOptionsDialogFrames frames(*manager);

  ScopedTempDir temp_dir(MakeTempDir("yaze_load_options_cancel"));
  const auto rom_path = temp_dir.path / "cancel.sfc";
  WriteRomFile(rom_path, "CANCEL FRAME ROM");

  ASSERT_OK(manager->OpenRomOrProject(rom_path.string()));
  EXPECT_TRUE(frames.Run());
  ASSERT_TRUE(frames.Press(tr("Cancel")));
  EXPECT_FALSE(manager->IsRomLoadOptionsOpen());
  EXPECT_FALSE(frames.Run());
  EXPECT_FALSE(manager->GetCurrentProject()->project_opened());
  EXPECT_TRUE(manager->user_settings().prefs().rom_load_choices.empty());

  manager->CloseRom();
  ASSERT_OK(manager->OpenRomOrProject(rom_path.string()));
  EXPECT_TRUE(manager->IsRomLoadOptionsOpen());
  EXPECT_TRUE(frames.Run());
}

// Continue with "Remember for this ROM file" cleared closes the dialog but
// stores no choice, so the next interactive open of the file asks again.
TEST(EditorManagerProjectActionsTest,
     LoadOptionsDialogContinueWithoutRememberAsksAgainAcrossFrames) {
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);
  const core::FeatureFlags::Flags saved_flags = core::FeatureFlags::get();
  absl::Cleanup restore_flags = [&saved_flags] {
    core::FeatureFlags::get() = saved_flags;
  };
  LoadOptionsDialogFrames frames(*manager);

  ScopedTempDir temp_dir(MakeTempDir("yaze_load_options_forget"));
  const auto rom_path = temp_dir.path / "forget.sfc";
  WriteRomFile(rom_path, "FORGET FRAME ROM");

  ASSERT_OK(manager->OpenRomOrProject(rom_path.string()));
  EXPECT_TRUE(frames.Run());
  ASSERT_TRUE(frames.Press(tr("Remember for this ROM file")));
  ASSERT_TRUE(frames.Press(absl::StrFormat("%s Continue", ICON_MD_CHECK)));
  EXPECT_FALSE(manager->IsRomLoadOptionsOpen());
  EXPECT_FALSE(frames.Run());
  EXPECT_FALSE(manager->GetCurrentProject()->project_opened());
  EXPECT_TRUE(manager->user_settings().prefs().rom_load_choices.empty());

  manager->CloseRom();
  ASSERT_OK(manager->OpenRomOrProject(rom_path.string()));
  EXPECT_TRUE(manager->IsRomLoadOptionsOpen());
  EXPECT_TRUE(frames.Run());
}

bool HasToast(EditorManager& manager, const std::string& message) {
  const auto& history = manager.toast_manager()->GetHistory();
  return std::any_of(
      history.begin(), history.end(),
      [&message](const auto& entry) { return entry.message == message; });
}

TEST(EditorManagerProjectActionsTest,
     LoadOptionsReviewCannotApplyAcrossExplicitSessionSwitch) {
  for (bool project_target : {false, true}) {
    SCOPED_TRACE(project_target);
    ScopedImGuiContext imgui;
    auto renderer = std::make_unique<gfx::NullRenderer>();
    auto manager = std::make_unique<EditorManager>();
    ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
    manager->SetAssetLoadMode(AssetLoadMode::kLazy);
    LoadOptionsDialogFrames frames(*manager);
    ScopedTempDir temp(MakeTempDir("yaze_load_options_switch_owner"));
    const auto rom_a = temp.path / "a.sfc";
    const auto rom_b = temp.path / "b.sfc";
    const auto project_b = temp.path / "b.yaze";
    WriteRomFile(rom_a);
    WriteRomFile(rom_b);
    WriteProjectFile(project_b, "Owner B", rom_b);
    ASSERT_OK(manager->OpenRomOrProject(
        rom_a.string(), EditorManager::LoadOptionsPrompt::kNoPrompt));
    ASSERT_OK(
        manager->OpenRomOrProject((project_target ? project_b : rom_b).string(),
                                  EditorManager::LoadOptionsPrompt::kNoPrompt));
    auto* session_b = manager->session_coordinator()->GetActiveRomSession();
    ASSERT_NE(session_b, nullptr);
    const bool maps_b = session_b->feature_flags.overworld.kSaveOverworldMaps;
    manager->SwitchToSession(0);
    const bool maps_a = core::FeatureFlags::get().overworld.kSaveOverworldMaps;
    manager->ShowRomLoadOptions();
    ASSERT_TRUE(frames.Run());
    ASSERT_TRUE(frames.Press(tr("Save overworld maps"), "Overworld"));

    manager->SwitchToSession(1);

    EXPECT_FALSE(manager->IsRomLoadOptionsOpen());
    EXPECT_TRUE(HasToast(*manager,
                         "ROM load options closed without changes because "
                         "another session became active"));
    EXPECT_FALSE(frames.Press(absl::StrFormat("%s Apply", ICON_MD_CHECK)));
    EXPECT_EQ(core::FeatureFlags::get().overworld.kSaveOverworldMaps, maps_b);
    EXPECT_EQ(session_b->feature_flags.overworld.kSaveOverworldMaps, maps_b);
    ASSERT_TRUE(session_b->project_context.has_value());
    EXPECT_EQ(
        session_b->project_context->feature_flags.overworld.kSaveOverworldMaps,
        maps_b);
    EXPECT_TRUE(manager->user_settings().prefs().rom_load_choices.empty());
    manager->SwitchToSession(0);
    EXPECT_EQ(core::FeatureFlags::get().overworld.kSaveOverworldMaps, maps_a);
  }
}

TEST(EditorManagerProjectActionsTest,
     LoadOptionsReviewClosesWhenItsSessionCloses) {
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);
  LoadOptionsDialogFrames frames(*manager);
  ScopedTempDir temp(MakeTempDir("yaze_load_options_close_owner"));
  const auto rom_a = temp.path / "a.sfc";
  const auto rom_b = temp.path / "b.sfc";
  WriteRomFile(rom_a);
  WriteRomFile(rom_b);
  ASSERT_OK(manager->OpenRomOrProject(
      rom_a.string(), EditorManager::LoadOptionsPrompt::kNoPrompt));
  ASSERT_OK(manager->OpenRomOrProject(
      rom_b.string(), EditorManager::LoadOptionsPrompt::kNoPrompt));
  const bool maps_b = core::FeatureFlags::get().overworld.kSaveOverworldMaps;
  manager->SwitchToSession(0);
  manager->ShowRomLoadOptions();
  ASSERT_TRUE(frames.Run());
  ASSERT_TRUE(frames.Press(tr("Save overworld maps"), "Overworld"));

  manager->CloseRom();

  ASSERT_FALSE(manager->HasPendingUnsavedSessionAction());
  ASSERT_NE(manager->GetCurrentRom(), nullptr);
  EXPECT_TRUE(SessionCoordinator::PathsReferToSameBackingFile(
      manager->GetCurrentRom()->filename(), rom_b.string()));
  EXPECT_FALSE(manager->IsRomLoadOptionsOpen());
  EXPECT_FALSE(frames.Press(absl::StrFormat("%s Apply", ICON_MD_CHECK)));
  EXPECT_EQ(core::FeatureFlags::get().overworld.kSaveOverworldMaps, maps_b);
  EXPECT_TRUE(manager->user_settings().prefs().rom_load_choices.empty());
}

TEST(EditorManagerProjectActionsTest,
     LoadOptionsReviewRejectsChangedBackingPathBeforeDrawing) {
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);
  LoadOptionsDialogFrames frames(*manager);
  ScopedTempDir temp(MakeTempDir("yaze_load_options_rebound_owner"));
  const auto rom_a = temp.path / "a.sfc";
  const auto rom_b = temp.path / "b.sfc";
  WriteRomFile(rom_a);
  WriteRomFile(rom_b);
  ASSERT_OK(manager->OpenRomOrProject(
      rom_a.string(), EditorManager::LoadOptionsPrompt::kNoPrompt));
  const bool maps = core::FeatureFlags::get().overworld.kSaveOverworldMaps;
  manager->ShowRomLoadOptions();
  ASSERT_TRUE(frames.Run());
  ASSERT_TRUE(frames.Press(tr("Save overworld maps"), "Overworld"));

  manager->GetCurrentRom()->set_filename(rom_b.string());

  EXPECT_FALSE(frames.Press(absl::StrFormat("%s Apply", ICON_MD_CHECK)));
  EXPECT_FALSE(manager->IsRomLoadOptionsOpen());
  EXPECT_TRUE(HasToast(*manager,
                       "ROM load options closed without changes because its "
                       "session or ROM file is no longer active"));
  EXPECT_EQ(core::FeatureFlags::get().overworld.kSaveOverworldMaps, maps);
  EXPECT_TRUE(manager->user_settings().prefs().rom_load_choices.empty());
}

TEST(EditorManagerProjectActionsTest,
     LoadOptionsReviewSurvivesTransientVisitsAndAppliesOnlyToOwner) {
  ScopedImGuiContext imgui;
  const core::FeatureFlags::Flags saved_flags = core::FeatureFlags::get();
  absl::Cleanup restore_flags = [&]() {
    core::FeatureFlags::get() = saved_flags;
  };
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);
  LoadOptionsDialogFrames frames(*manager);
  ScopedTempDir temp(MakeTempDir("yaze_load_options_transient_owner"));
  const auto rom_a = temp.path / "a.sfc";
  const auto rom_b = temp.path / "b.sfc";
  WriteRomFile(rom_a);
  WriteRomFile(rom_b);
  ASSERT_OK(manager->OpenRomOrProject(
      rom_a.string(), EditorManager::LoadOptionsPrompt::kNoPrompt));
  ASSERT_OK(manager->OpenRomOrProject(
      rom_b.string(), EditorManager::LoadOptionsPrompt::kNoPrompt));
  auto* session_b = manager->session_coordinator()->GetActiveRomSession();
  ASSERT_NE(session_b, nullptr);
  const bool maps_b = session_b->feature_flags.overworld.kSaveOverworldMaps;
  manager->SwitchToSession(0);
  const auto owner_id = manager->GetCurrentSessionId();
  const bool maps_a = core::FeatureFlags::get().overworld.kSaveOverworldMaps;
  manager->ShowRomLoadOptions();
  bool visited_b = false;
  LyraActionCallbackEditor callback([&]() {
    visited_b = true;
    EXPECT_NE(manager->GetCurrentSessionId(), owner_id);
    EXPECT_TRUE(manager->IsRomLoadOptionsOpen());
    return absl::OkStatus();
  });
  session_b->editors.active_editors_.push_back(&callback);
  absl::Cleanup remove_callback = [&]() {
    auto& editors = session_b->editors.active_editors_;
    editors.erase(std::remove(editors.begin(), editors.end(), &callback),
                  editors.end());
  };
  ASSERT_TRUE(frames.Run());
  ASSERT_TRUE(visited_b);
  EXPECT_EQ(manager->GetCurrentSessionId(), owner_id);
  ASSERT_TRUE(frames.Press(tr("Save overworld maps"), "Overworld"));
  // A review starts with Remember ticked only when the file already has a
  // stored choice, and this one has none.
  ASSERT_TRUE(frames.Press(tr("Remember for this ROM file")));
  ASSERT_TRUE(frames.Press(absl::StrFormat("%s Apply", ICON_MD_CHECK)));

  EXPECT_FALSE(manager->IsRomLoadOptionsOpen());
  EXPECT_EQ(core::FeatureFlags::get().overworld.kSaveOverworldMaps, !maps_a);
  const auto& choices = manager->user_settings().prefs().rom_load_choices;
  ASSERT_EQ(choices.size(), 1u);
  const auto key_a = RomLoadOptionsDialog::RomChoiceKey(rom_a.string());
  ASSERT_TRUE(choices.contains(key_a));
  const auto remembered =
      RomLoadOptionsDialog::DecodeRememberedChoice(choices.at(key_a));
  ASSERT_TRUE(remembered.has_value());
  EXPECT_EQ(remembered->options.save_overworld_maps, !maps_a);
  EXPECT_FALSE(
      choices.contains(RomLoadOptionsDialog::RomChoiceKey(rom_b.string())));
  EXPECT_EQ(session_b->feature_flags.overworld.kSaveOverworldMaps, maps_b);
  EXPECT_FALSE(manager->GetCurrentRom()->dirty());
}

TEST(EditorManagerProjectActionsTest,
     LoadOptionsReviewSurvivesAnotherSessionsIndexCompaction) {
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);
  LoadOptionsDialogFrames frames(*manager);
  ScopedTempDir temp(MakeTempDir("yaze_load_options_compact_owner"));
  const auto rom_a = temp.path / "a.sfc";
  const auto rom_b = temp.path / "b.sfc";
  WriteRomFile(rom_a);
  WriteRomFile(rom_b);
  ASSERT_OK(manager->OpenRomOrProject(
      rom_b.string(), EditorManager::LoadOptionsPrompt::kNoPrompt));
  ASSERT_OK(manager->OpenRomOrProject(
      rom_a.string(), EditorManager::LoadOptionsPrompt::kNoPrompt));
  const auto owner_id = manager->GetCurrentSessionId();
  manager->ShowRomLoadOptions();
  ASSERT_TRUE(frames.Run());

  manager->session_coordinator()->CloseSession(0);

  EXPECT_EQ(manager->GetCurrentSessionId(), owner_id);
  EXPECT_EQ(manager->GetCurrentSessionIndex(), 0u);
  EXPECT_TRUE(manager->IsRomLoadOptionsOpen());
  EXPECT_TRUE(frames.Run());
  ASSERT_TRUE(frames.Press(tr("Cancel")));
  EXPECT_TRUE(manager->user_settings().prefs().rom_load_choices.empty());
}

TEST(EditorManagerProjectActionsTest,
     LoadOptionsFirstOpenInterruptionKeepsFlagsAndRemembersNothing) {
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);
  LoadOptionsDialogFrames frames(*manager);
  ScopedTempDir temp(MakeTempDir("yaze_load_options_first_open_interrupt"));
  const auto rom_a = temp.path / "a.sfc";
  const auto rom_b = temp.path / "b.sfc";
  WriteRomFile(rom_a);
  WriteRomFile(rom_b);
  ASSERT_OK(manager->OpenRomOrProject(rom_a.string()));
  const bool maps_a = core::FeatureFlags::get().overworld.kSaveOverworldMaps;
  ASSERT_TRUE(frames.Run());

  ASSERT_OK(manager->OpenRomOrProject(
      rom_b.string(), EditorManager::LoadOptionsPrompt::kNoPrompt));

  EXPECT_FALSE(manager->IsRomLoadOptionsOpen());
  EXPECT_FALSE(frames.Run());
  EXPECT_TRUE(manager->user_settings().prefs().rom_load_choices.empty());
  manager->SwitchToSession(0);
  EXPECT_EQ(core::FeatureFlags::get().overworld.kSaveOverworldMaps, maps_a);
}

TEST(EditorManagerProjectActionsTest,
     LoadOptionsFirstOpenStaleOwnerShowsPostLoadPicker) {
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);
  manager->user_settings().prefs().default_editor = 0;
  LoadOptionsDialogFrames frames(*manager);
  ScopedTempDir temp(MakeTempDir("yaze_load_options_first_open_stale"));
  const auto rom_a = temp.path / "a.sfc";
  WriteRomFile(rom_a);
  ASSERT_OK(manager->OpenRomOrProject(rom_a.string()));
  ASSERT_TRUE(frames.Run());
  manager->SetCurrentEditor(nullptr);
  manager->ui_coordinator()->SetDashboardBehavior(StartupVisibility::kShow);
  manager->ui_coordinator()->SetEditorSelectionVisible(false);

  manager->GetCurrentRom()->set_filename((temp.path / "saved-as.sfc").string());

  EXPECT_FALSE(frames.Run());
  EXPECT_FALSE(manager->IsRomLoadOptionsOpen());
  EXPECT_TRUE(manager->ui_coordinator()->IsEditorSelectionVisible());
  EXPECT_TRUE(manager->user_settings().prefs().rom_load_choices.empty());
}

TEST(EditorManagerProjectActionsTest,
     RememberedLoadOptionsToastCannotReviewAnotherRomOrReopenedSession) {
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);
  LoadOptionsDialogFrames frames(*manager);
  ScopedTempDir temp(MakeTempDir("yaze_load_options_toast_owner"));
  const auto rom_a = temp.path / "a.sfc";
  const auto rom_b = temp.path / "b.sfc";
  WriteRomFile(rom_a);
  WriteRomFile(rom_b);
  Rom probe;
  ASSERT_OK(probe.LoadFromFile(rom_a.string()));
  const auto key_a = RomLoadOptionsDialog::RomChoiceKey(rom_a.string());
  const auto encoded = RomLoadOptionsDialog::EncodeRememberedChoice(
      RomLoadOptionsDialog::LoadOptions{},
      zelda3::OverworldVersionHelper::GetAsmVersion(probe));
  manager->user_settings().prefs().rom_load_choices[key_a] = encoded;
  ASSERT_OK(manager->OpenRomOrProject(rom_a.string()));
  const auto owner_id = manager->GetCurrentSessionId();
  std::function<void()> change;
  for (size_t i = 0; i < manager->toast_manager()->pending_count(); ++i) {
    const auto* toast = manager->toast_manager()->GetPendingToast(i);
    if (toast->message == "Opened with this ROM's remembered load options") {
      change = toast->on_action;
    }
  }
  ASSERT_TRUE(static_cast<bool>(change));
  change();
  ASSERT_TRUE(frames.Run());
  ASSERT_TRUE(frames.Press(tr("Cancel")));

  ASSERT_OK(manager->OpenRomOrProject(
      rom_b.string(), EditorManager::LoadOptionsPrompt::kNoPrompt));
  const bool maps_b = core::FeatureFlags::get().overworld.kSaveOverworldMaps;
  change();
  EXPECT_FALSE(manager->IsRomLoadOptionsOpen());
  EXPECT_EQ(core::FeatureFlags::get().overworld.kSaveOverworldMaps, maps_b);
  EXPECT_EQ(manager->user_settings().prefs().rom_load_choices.size(), 1u);
  EXPECT_EQ(manager->user_settings().prefs().rom_load_choices.at(key_a),
            encoded);

  manager->SwitchToSession(0);
  change();
  ASSERT_TRUE(frames.Run());
  ASSERT_TRUE(frames.Press(tr("Cancel")));
  manager->CloseRom();
  ASSERT_OK(manager->OpenRomOrProject(rom_a.string()));
  ASSERT_NE(manager->GetCurrentSessionId(), owner_id);
  change();
  EXPECT_FALSE(manager->IsRomLoadOptionsOpen());
}

// The dialog an interactive open shows belongs to the new session. Switching
// to an older session closes it without changing either session. The tail
// expansion checkbox is used because it draws at the dialog's root even when
// the advanced sections are collapsed.
TEST(EditorManagerProjectActionsTest,
     LoadOptionsAfterOpenClosesWhenAnOlderSessionBecomesActive) {
  ScopedImGuiContext imgui;
  const core::FeatureFlags::Flags saved_flags = core::FeatureFlags::get();
  absl::Cleanup restore_flags = [&]() {
    core::FeatureFlags::get() = saved_flags;
  };
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);
  LoadOptionsDialogFrames frames(*manager);
  ScopedTempDir temp(MakeTempDir("yaze_load_options_open_switch"));
  const auto rom_a = temp.path / "a.sfc";
  const auto rom_b = temp.path / "b.sfc";
  WriteRomFile(rom_a, "OPEN SWITCH A");
  WriteRomFile(rom_b, "OPEN SWITCH B");
  ASSERT_OK(manager->OpenRomOrProject(
      rom_a.string(), EditorManager::LoadOptionsPrompt::kNoPrompt));
  EXPECT_FALSE(frames.Run());
  auto tail = [&manager](size_t index) {
    return static_cast<RomSession*>(
               manager->session_coordinator()->GetSession(index))
        ->feature_flags.overworld.kEnableSpecialWorldExpansion;
  };
  const bool tail_a = tail(0);

  ASSERT_OK(manager->OpenRomOrProject(rom_b.string()));
  ASSERT_TRUE(manager->IsRomLoadOptionsOpen());
  ASSERT_TRUE(frames.Run());
  const bool tail_b = tail(1);
  ASSERT_TRUE(frames.Press(tr("Enable special world tail (0xA0-0xBF)")));

  manager->SwitchToSession(0);
  EXPECT_FALSE(manager->IsRomLoadOptionsOpen());
  EXPECT_FALSE(frames.Run());
  EXPECT_EQ(tail(0), tail_a);
  EXPECT_EQ(tail(1), tail_b);
  EXPECT_TRUE(manager->user_settings().prefs().rom_load_choices.empty());
  EXPECT_TRUE(HasToast(*manager,
                       "ROM load options closed without changes because "
                       "another session became active"));

  manager->SwitchToSession(1);
  EXPECT_FALSE(manager->IsRomLoadOptionsOpen());
  EXPECT_FALSE(frames.Run());
  EXPECT_EQ(tail(1), tail_b);
}

TEST(RomLoadOptionsDialogTest, ApplyGuardRejectsBeforeAnyFlagMutation) {
  ScopedImGuiContext imgui;
  ImGui::GetIO().IniFilename = nullptr;
  const core::FeatureFlags::Flags saved_flags = core::FeatureFlags::get();
  absl::Cleanup restore_flags = [&]() {
    core::FeatureFlags::get() = saved_flags;
  };
  core::FeatureFlags::get().overworld.kSaveOverworldMaps = false;
  RomLoadOptionsDialog dialog;
  dialog.Open(nullptr, "test.sfc", false);
  // The selected preset enables map writes; a stale owner must not apply it.
  ASSERT_TRUE(dialog.GetOptions().save_overworld_maps);
  bool confirmed = false;
  int guard_calls = 0;
  dialog.SetConfirmCallback([&](const auto&) { confirmed = true; });
  dialog.SetApplyGuard([&]() {
    ++guard_calls;
    return false;
  });
  bool open = true;
  const auto frame = [&]() {
    auto& io = ImGui::GetIO();
    io.DisplaySize = ImVec2(1280.0f, 720.0f);
    io.DeltaTime = 1.0f / 60.0f;
    ImGui::NewFrame();
    dialog.Draw(&open);
    ImGui::Render();
  };
  frame();
  const auto title = absl::StrFormat("%s ROM Load Options", ICON_MD_SETTINGS);
  auto* window = ImGui::FindWindowByName(title.c_str());
  ASSERT_NE(window, nullptr);
  ImGui::ActivateItemByID(
      window->GetID(absl::StrFormat("%s Continue", ICON_MD_CHECK).c_str()));
  frame();

  EXPECT_EQ(guard_calls, 1);
  EXPECT_FALSE(confirmed);
  EXPECT_FALSE(dialog.WasConfirmed());
  EXPECT_FALSE(open);
  EXPECT_FALSE(core::FeatureFlags::get().overworld.kSaveOverworldMaps);
}

TEST(EditorManagerProjectActionsTest,
     FailedProjectAssetLoadRestoresInitiatingSession) {
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  ScopedTempDir temp_dir(MakeTempDir("yaze_project_creation_asset_rollback"));
  const auto rom_a = temp_dir.path / "a.sfc";
  const auto rom_b = temp_dir.path / "b.sfc";
  const auto invalid_rom = temp_dir.path / "invalid-assets.sfc";
  const auto project_path = temp_dir.path / "must-not-exist.yaze";
  WriteRomFile(rom_a, "ROLLBACK SESSION A");
  WriteRomFile(rom_b, "ROLLBACK SESSION B");
  WriteRomFile(invalid_rom, "ROLLBACK INVALID");

  ASSERT_OK(manager->OpenRomOrProject(rom_a.string()));
  ASSERT_OK(manager->OpenRomOrProject(rom_b.string()));
  manager->SwitchToSession(0);
  const size_t initiating_session_id = manager->GetCurrentSessionId();
  const size_t previous_session_count =
      manager->session_coordinator()->GetTotalSessionCount();

  manager->SetAssetLoadMode(AssetLoadMode::kFull);
  const auto status =
      manager->CreateNewProjectFromRom("Vanilla ROM Hack", invalid_rom.string(),
                                       "Must Roll Back", project_path.string());

  EXPECT_FALSE(status.ok());
  EXPECT_EQ(manager->session_coordinator()->GetTotalSessionCount(),
            previous_session_count);
  EXPECT_EQ(manager->GetCurrentSessionId(), initiating_session_id);
  EXPECT_EQ(manager->GetCurrentSessionIndex(), 0u);
  EXPECT_FALSE(std::filesystem::exists(project_path));
}

TEST(EditorManagerProjectActionsTest,
     FailedFirstAssetLoadCanReturnToZeroAndReopen) {
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());

  ScopedTempDir temp_dir(MakeTempDir("yaze_first_asset_rollback"));
  const auto invalid_rom = temp_dir.path / "invalid-assets.sfc";
  const auto later_rom = temp_dir.path / "later.sfc";
  WriteRomFile(invalid_rom, "FIRST INVALID");
  WriteRomFile(later_rom, "LATER VALID");

  manager->SetAssetLoadMode(AssetLoadMode::kFull);
  EXPECT_FALSE(manager->OpenRomOrProject(invalid_rom.string()).ok());
  EXPECT_EQ(manager->session_coordinator()->GetTotalSessionCount(), 0u);

  manager->SetAssetLoadMode(AssetLoadMode::kLazy);
  ASSERT_OK(manager->OpenRomOrProject(later_rom.string()));
  EXPECT_EQ(manager->session_coordinator()->GetTotalSessionCount(), 1u);
  ASSERT_NE(manager->GetCurrentRom(), nullptr);
  EXPECT_NE(manager->GetCurrentRom()->title().find("LATER VALID"),
            std::string::npos);
}

TEST(EditorManagerProjectActionsTest,
     ProjectRomReloadReplacesActiveSessionInPlace) {
  ScopedImGuiContext imgui;
  gfx::PaletteManager::Get().ResetForTesting();
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  ScopedTempDir temp_dir(MakeTempDir("yaze_project_rom_reload"));
  const auto rom_path = temp_dir.path / "game.sfc";
  const auto project_path = temp_dir.path / "game.yaze";
  WriteRomFile(rom_path, "BEFORE RELOAD");
  WriteProjectFile(project_path, "Reload Project", rom_path);
  ASSERT_OK(manager->OpenRomOrProject(project_path.string()));

  Rom* const rom_address = manager->GetCurrentRom();
  auto* const game_data_address = manager->GetCurrentGameData();
  ASSERT_TRUE(gfx::PaletteManager::Get().IsSessionActive(game_data_address));
  const size_t session_count =
      manager->session_coordinator()->GetTotalSessionCount();
  // Project-setting edits block reload (see ReloadRetainsUnsavedProjectSettings),
  // so an in-place reload is exercised on a clean session.
  ASSERT_FALSE(manager->IsCurrentProjectDirty());
  WriteRomFile(rom_path, "AFTER RELOAD");
  ASSERT_OK(manager->ReloadProjectRom());
  EXPECT_EQ(manager->GetCurrentRom(), rom_address);
  EXPECT_EQ(manager->GetCurrentGameData(), game_data_address);
  EXPECT_TRUE(gfx::PaletteManager::Get().IsSessionActive(game_data_address));
  EXPECT_EQ(manager->session_coordinator()->GetTotalSessionCount(),
            session_count);
  EXPECT_NE(manager->GetCurrentRom()->title().find("AFTER RELOAD"),
            std::string::npos);
  EXPECT_FALSE(manager->IsCurrentProjectDirty());
  EXPECT_FALSE(manager->project_management_panel()->IsProjectDirty());

  manager.reset();
  gfx::PaletteManager::Get().ResetForTesting();
}

TEST(EditorManagerProjectActionsTest,
     ProjectRomSwapRejectsAnotherSessionsBackingFile) {
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  ScopedTempDir temp_dir(MakeTempDir("yaze_project_rom_swap_owner"));
  const auto rom_a = temp_dir.path / "a.sfc";
  const auto rom_b = temp_dir.path / "b.sfc";
  const auto project_path = temp_dir.path / "a.yaze";
  WriteRomFile(rom_a, "SWAP OWNER A");
  WriteRomFile(rom_b, "SWAP OWNER B");
  WriteProjectFile(project_path, "Swap Owner Project", rom_a);
  ASSERT_OK(manager->OpenRomOrProject(project_path.string()));
  ASSERT_OK(manager->OpenRomOrProject(rom_b.string()));
  manager->SwitchToSession(0);

  const std::string descriptor_before = ReadFile(project_path);
  EXPECT_EQ(manager->SwapProjectRom(rom_b.string()).code(),
            absl::StatusCode::kAlreadyExists);
  EXPECT_EQ(ReadFile(project_path), descriptor_before);
  EXPECT_TRUE(SessionCoordinator::PathsReferToSameBackingFile(
      manager->GetCurrentProject()->rom_filename, rom_a.string()));
}

TEST(EditorManagerProjectActionsTest,
     ReopeningProjectManagementPreservesPanelDirtyState) {
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  ScopedTempDir temp_dir(MakeTempDir("yaze_project_panel_dirty_reopen"));
  const auto rom_path = temp_dir.path / "game.sfc";
  WriteRomFile(rom_path, "PANEL DIRTY ROM");
  ASSERT_OK(manager->OpenRomOrProject(rom_path.string()));
  auto* panel = manager->project_management_panel();
  ASSERT_NE(panel, nullptr);
  panel->SetProjectDirty(true);

  manager->ShowProjectManagement();
  EXPECT_TRUE(manager->IsCurrentProjectDirty());
  EXPECT_TRUE(panel->IsProjectDirty());
}

// Opt-in because this invokes the configured external build, not a fake script.
// The full authoring folder is copied; the supplied project is never written.
TEST(OracleProjectBuildAcceptance, SavedProjectBuildsFromProductCallback) {
  const char* input = std::getenv("YAZE_TEST_PROJECT_BUILD_FILE");
  if (!input || !*input) {
    GTEST_SKIP()
        << "Set YAZE_TEST_PROJECT_BUILD_FILE to a configured disposable "
           "Oracle authoring project";
  }
  ScopedImGuiContext imgui;
  ScopedTempDir temp(MakeTempDir("yaze_project_build_acceptance"));
  const std::filesystem::path source_project(input);
  const auto copy = temp.path / "authoring";
  std::filesystem::copy(source_project.parent_path(), copy,
                        std::filesystem::copy_options::recursive);
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);
  ASSERT_OK(
      manager->OpenRomOrProject((copy / source_project.filename()).string()));
  const auto* project = manager->GetCurrentProject();
  const auto rom_path = project->GetAbsolutePath(project->rom_filename);
  const auto output_path = project->GetAbsolutePath(project->build_target);
  ASSERT_NE(rom_path, output_path);
  ASSERT_FALSE(std::filesystem::exists(output_path));
  const auto source_bytes = ReadFile(rom_path);
  auto start = ContentRegistry::Context::start_build_workflow_callback();
  ASSERT_TRUE(start);
  start();
  ASSERT_EQ(ContentRegistry::Context::build_workflow_status().state,
            ProjectWorkflowState::kRunning)
      << ContentRegistry::Context::build_workflow_status().detail;
  const auto deadline =
      std::chrono::steady_clock::now() + std::chrono::minutes(3);
  while (std::chrono::steady_clock::now() < deadline &&
         ContentRegistry::Context::build_workflow_status().state ==
             ProjectWorkflowState::kRunning) {
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    ImGui::GetIO().DisplaySize = ImVec2(1280, 720);
    ImGui::NewFrame();
    const auto update = manager->Update();
    ImGui::Render();
    ASSERT_OK(update);
  }
  const auto status = ContentRegistry::Context::build_workflow_status();
  std::cout << ContentRegistry::Context::build_workflow_log() << std::endl;
  ASSERT_EQ(status.state, ProjectWorkflowState::kSuccess)
      << status.detail << "\n"
      << status.output_tail;
  ASSERT_TRUE(std::filesystem::exists(output_path));
  EXPECT_EQ(ReadFile(rom_path), source_bytes);
  EXPECT_GT(std::filesystem::file_size(output_path), 512u * 1024u);
  Rom compiled;
  ASSERT_OK(compiled.LoadFromFile(output_path));
  EXPECT_NE(compiled.vector(), manager->GetCurrentRom()->vector());
}

TEST(EditorManagerProjectActionsTest,
     EditorControlReportsActualIdentityAndRejectsBadProject) {
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);
  ScopedTempDir temp_dir(MakeTempDir("yaze_editor_control_identity"));
  const auto rom = temp_dir.path / "game.sfc";
  const auto project = temp_dir.path / "game.yaze";
  WriteRomFile(rom);
  WriteProjectFile(project, "Control Project", rom);
  auto opened = nlohmann::json::parse(manager->ExecuteEditorControl(
      nlohmann::json({{"command", "project.open"}, {"path", project.string()}})
          .dump()));
  ASSERT_EQ(opened["status"], "ok") << opened.dump();
  EXPECT_EQ(opened["project_path"], project.string());
  EXPECT_EQ(opened["state"]["rom_path"], rom.string());
  EXPECT_EQ(opened["state"]["project_path"], project.string());
  auto* original_rom = manager->GetCurrentRom();
  const auto original_session = manager->GetCurrentSessionId();
  const auto bad_project = temp_dir.path / "missing-rom.yaze";
  WriteProjectFile(bad_project, "Bad Project", temp_dir.path / "missing.sfc");
  auto rejected = nlohmann::json::parse(manager->ExecuteEditorControl(
      nlohmann::json(
          {{"command", "project.open"}, {"path", bad_project.string()}})
          .dump()));
  EXPECT_EQ(rejected["status"], "error");
  EXPECT_EQ(rejected["state"]["project_path"], project.string());
  EXPECT_EQ(rejected["state"]["rom_path"], rom.string());
  EXPECT_EQ(manager->GetCurrentRom(), original_rom);
  EXPECT_EQ(manager->GetCurrentSessionId(), original_session);
  EXPECT_FALSE(manager->HasPendingUnsavedSessionAction());
}

TEST(EditorManagerProjectActionsTest,
     EditorControlRejectsDirtyRomWithoutDiscardOrDialog) {
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);
  ScopedTempDir temp_dir(MakeTempDir("yaze_editor_control_dirty"));
  const auto rom = temp_dir.path / "game.sfc";
  WriteRomFile(rom);
  ASSERT_OK(manager->OpenRomOrProject(rom.string()));
  ASSERT_OK(manager->GetCurrentRom()->WriteByte(0x1234, 0xA5));
  const auto before = manager->GetCurrentRom()->vector();
  auto rejected = nlohmann::json::parse(manager->ExecuteEditorControl(
      nlohmann::json({{"command", "project.open"},
                      {"path", (temp_dir.path / "next.yaze").string()}})
          .dump()));
  EXPECT_EQ(rejected["http_status"], 409);
  EXPECT_EQ(rejected["state"]["unsaved"], true);
  EXPECT_EQ(manager->GetCurrentRom()->vector(), before);
  EXPECT_FALSE(manager->HasPendingUnsavedSessionAction());
}

TEST(EditorManagerProjectActionsTest,
     EditorControlCapturesLiveProjectDraftBeforeGuard) {
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);
  ScopedTempDir temp_dir(MakeTempDir("yaze_editor_control_draft"));
  const auto rom = temp_dir.path / "game.sfc";
  const auto project = temp_dir.path / "game.yaze";
  WriteRomFile(rom);
  WriteProjectFile(project, "Original", rom);
  ASSERT_OK(manager->OpenRomOrProject(project.string()));
  manager->ShowProjectFileEditor();
  const auto draft = MakeModifiedProjectDraft(
      manager->project_file_editor(), manager->GetCurrentProject(),
      ProjectFileContents("Unsaved Draft", rom));
  auto rejected = nlohmann::json::parse(manager->ExecuteEditorControl(
      nlohmann::json({{"command", "project.open"},
                      {"path", (temp_dir.path / "next.yaze").string()}})
          .dump()));
  EXPECT_EQ(rejected["http_status"], 409);
  EXPECT_EQ(rejected["state"]["unsaved"], true);
  EXPECT_EQ(manager->project_file_editor()->CaptureState().text, draft.text);
  EXPECT_TRUE(manager->project_file_editor()->CaptureState().modified);
  EXPECT_FALSE(manager->HasPendingUnsavedSessionAction());
}

TEST(EditorManagerProjectActionsTest,
     EditorControlRejectsMalformedAndOutOfRangeCommands) {
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  for (const auto* request :
       {"{", R"({"command":"shell"})",
        // With no ROM loaded the cap is kMaxExpandedDungeonRooms (336), so
        // 336 is the first out-of-range room ID.
        R"({"command":"dungeon.select","room":336})",
        R"({"command":"dungeon.select","room":-1})",
        R"({"command":"dungeon.select","room":1.5})",
        R"({"command":"project.open","path":"relative.yaze"})",
        R"({"command":"atlas.focus","map_id":999})",
        R"({"command":"atlas.focus","room_id":336})",
        R"({"command":"atlas.focus","map_id":1,"room_id":2})"}) {
    const auto response =
        nlohmann::json::parse(manager->ExecuteEditorControl(request));
    EXPECT_EQ(response["http_status"], 400) << request;
    EXPECT_FALSE(manager->HasPendingUnsavedSessionAction());
  }
}

class EditorControlRomSwapTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ::yaze::test::InitializeWithIsolatedSettings(*manager_, renderer_.get());
    manager_->SetAssetLoadMode(AssetLoadMode::kLazy);
    WriteRomFile(rom_path_, "CURRENT ROM");
    WriteRomFile(candidate_path_, "CANDIDATE ROM");
    WriteProjectFile(project_path_, "Private Project", rom_path_);
    std::ofstream(project_path_, std::ios::app)
        << "\n[private_extension]\n# retain this comment\nunknown_key=value\n";
    ASSERT_OK(manager_->OpenRomOrProject(project_path_.string()));
    descriptor_before_ = ReadFile(project_path_);
    rom_before_ = manager_->GetCurrentRom()->vector();
  }

  nlohmann::json State() {
    return nlohmann::json::parse(
        manager_->ExecuteEditorControl(R"({"command":"status"})"))["state"];
  }
  nlohmann::json Request() {
    return {{"command", "project.rom.swap"},
            {"path", candidate_path_.string()},
            {"candidate_sha256",
             core::ComputeSourceArtifactSha256(ReadFile(candidate_path_))},
            {"expected", State()}};
  }
  nlohmann::json Execute(const nlohmann::json& request) {
    return nlohmann::json::parse(
        manager_->ExecuteEditorControl(request.dump()));
  }
  void ExpectUnchanged() {
    EXPECT_EQ(manager_->GetCurrentRom()->vector(), rom_before_);
    EXPECT_EQ(manager_->GetCurrentRom()->filename(), rom_path_.string());
    EXPECT_EQ(ReadFile(project_path_), descriptor_before_);
  }

  ScopedImGuiContext imgui_;
  ScopedTempDir temp_dir_{MakeTempDir("yaze_editor_control_swap")};
  const std::filesystem::path rom_path_ = temp_dir_.path / "current.sfc";
  const std::filesystem::path candidate_path_ =
      temp_dir_.path / "candidate.sfc";
  const std::filesystem::path project_path_ = temp_dir_.path / "private.yaze";
  std::unique_ptr<gfx::NullRenderer> renderer_ =
      std::make_unique<gfx::NullRenderer>();
  std::unique_ptr<EditorManager> manager_ = std::make_unique<EditorManager>();
  std::string descriptor_before_;
  std::vector<uint8_t> rom_before_;
};

TEST_F(EditorControlRomSwapTest,
       PrivateRomComparisonRequiresPendingDungeonRoomSave) {
  const auto offer = core::OfferPrivateRomToQueue(temp_dir_.path / "proposals",
                                                  rom_path_, candidate_path_);
  ASSERT_TRUE(offer.ok()) << offer.status();
  auto* dungeon = manager_->GetCurrentEditorSet()->GetEditorAs<DungeonEditorV2>(
      EditorType::kDungeon);
  ASSERT_NE(dungeon, nullptr);
  dungeon->rooms()[0].SetPalette(0x2A);
  ASSERT_TRUE(dungeon->HasPendingDungeonChanges());
  ASSERT_EQ(manager_->GetCurrentRom()->vector(), rom_before_);
  const auto status = manager_->OpenPrivateRomDiffForReview(*offer);
  EXPECT_EQ(status.code(), absl::StatusCode::kFailedPrecondition);
  EXPECT_NE(status.message().find("Save"), std::string_view::npos);
  EXPECT_EQ(manager_->GetCurrentRom()->vector(), rom_before_);
  manager_->Quit();
  EXPECT_TRUE(manager_->HasPendingUnsavedSessionAction());
  manager_->CancelPendingUnsavedSessionAction();
}

TEST_F(EditorControlRomSwapTest,
       PrivateRomExportChecksNewPaletteEditsAndKeepsBufferedRomChanges) {
  const auto offer = core::OfferPrivateRomToQueue(temp_dir_.path / "proposals",
                                                  rom_path_, candidate_path_);
  ASSERT_TRUE(offer.ok()) << offer.status();
  // Edits already represented in the ROM image are part of the copy.
  constexpr size_t changed_pc = 0x30;
  const auto* before = manager_->GetCurrentRom();
  const uint8_t changed = before->vector()[changed_pc] ^ 0x7F;
  ASSERT_OK(manager_->GetCurrentRom()->WriteByte(changed_pc, changed));
  const auto buffered = manager_->GetCurrentRom()->vector();
  ASSERT_OK(manager_->OpenPrivateRomDiffForReview(*offer));
  auto& io = ImGui::GetIO();
  io.DisplaySize = ImVec2(1280, 900);
  io.DeltaTime = 1.0f / 60.0f;
  const auto draw = [&]() {
    ImGui::NewFrame();
    manager_->DrawPrivateRomDiffForReview();
    ImGui::Render();
  };
  draw();
  auto* view =
      ImGui::FindWindowByName("Private ROM comparison###PrivateRomComparison");
  ASSERT_NE(view, nullptr);
  ImGui::ActivateItemByID(view->GetID("Select applicable"));
  draw();
  const auto save_copy = [&](const std::filesystem::path& path) {
    util::ScopedSaveFileDialogResultForTesting dialog(path.string());
    ImGui::ActivateItemByID(view->GetID("Save merged copy…"));
    draw();
    return dialog.consumed();
  };
  const auto first = temp_dir_.path / "buffered.sfc";
  EXPECT_TRUE(save_copy(first));
  ASSERT_TRUE(std::filesystem::exists(first));
  ASSERT_EQ(static_cast<uint8_t>(ReadFile(first).at(changed_pc)), changed);

  auto* data = manager_->GetCurrentGameData();
  ASSERT_NE(data, nullptr);
  auto* group = data->palette_groups.get_group("dungeon_main");
  ASSERT_NE(group, nullptr);
  group->clear();
  gfx::SnesPalette palette;
  palette.AddColor(gfx::SnesColor(0x0100));
  group->AddPalette(palette);
  auto& palettes = gfx::PaletteManager::Get();
  palettes.Initialize(data);
  absl::Cleanup reset = [&palettes]() {
    palettes.ResetForTesting();
  };
  ASSERT_OK(palettes.SetColor("dungeon_main", 0, 0, gfx::SnesColor(0x1111)));
  ASSERT_TRUE(palettes.HasUnsavedChanges(data));
  ASSERT_EQ(manager_->GetCurrentRom()->vector(), buffered);

  const auto stale_copy = temp_dir_.path / "stale.sfc";
  EXPECT_FALSE(save_copy(stale_copy));
  EXPECT_FALSE(std::filesystem::exists(stale_copy));
  EXPECT_TRUE(palettes.HasUnsavedChanges(data));
  EXPECT_EQ(manager_->GetCurrentRom()->vector(), buffered);
}

// The test inputs have four separate ranges in file order: conflict, two
// applicable bytes, then an already-applied byte. Select just the first usable
// row through the same ImGui checkbox the editor draws.
void VerifySelectiveRomCopy(EditorManager& manager,
                            const core::ProposalQueueEntry& offer,
                            const std::filesystem::path& output,
                            size_t selected_pc, uint8_t selected_value) {
  const auto before = manager.GetCurrentRom()->vector();
  ASSERT_LT(selected_pc, before.size());
  ASSERT_NE(before[selected_pc], selected_value);
  const auto current_path = manager.GetCurrentRom()->filename();
  ASSERT_NE(manager.GetCurrentProject(), nullptr);
  const auto project_path = manager.GetCurrentProject()->filepath;
  const auto source_session = manager.GetCurrentSessionId();
  const auto initial_sessions =
      manager.session_coordinator()->GetTotalSessionCount();
  ASSERT_FALSE(std::filesystem::exists(output));
  ASSERT_OK(manager.OpenPrivateRomDiffForReview(offer));

  auto& io = ImGui::GetIO();
  io.DisplaySize = ImVec2(1280, 900);
  io.DeltaTime = 1.0f / 60.0f;
  const auto draw = [&]() {
    ImGui::NewFrame();
    ImGui::SetNextWindowSize(ImVec2(780, 740));
    manager.DrawPrivateRomDiffForReview();
    ImGui::Render();
  };
  draw();
  auto* view =
      ImGui::FindWindowByName("Private ROM comparison###PrivateRomComparison");
  ASSERT_NE(view, nullptr);
  const auto activate = [&](ImGuiID id) {
    ImGui::ActivateItemByID(id);
    draw();
  };
  const ImGuiID range_table = view->GetID("##rom_ranges");
  const ImGuiID second_row = ImGui::GetIDWithSeed(1, range_table);
  activate(ImGui::GetIDWithSeed("##include", nullptr, second_row));
  {
    util::ScopedSaveFileDialogResultForTesting dialog(output.string());
    activate(view->GetID("Save merged copy…"));
    ASSERT_TRUE(dialog.consumed());
  }
  auto expected = before;
  expected[selected_pc] = selected_value;
  const auto exported = util::ReadBinaryFile(output.string());
  ASSERT_TRUE(exported.ok()) << exported.status();
  ASSERT_EQ(*exported, expected);
  ASSERT_EQ(manager.GetCurrentSessionId(), source_session);
  ASSERT_EQ(manager.GetCurrentRom()->vector(), before);

  // The playtest consumes the exported bytes without switching editor sessions.
  ASSERT_FALSE(manager.emulator().IsEmulatorReady());
  auto tampered = expected;
  tampered[selected_pc] ^= 1;
  ASSERT_OK(util::WriteBinaryFile(output.string(), tampered));
  activate(view->GetID("Playtest merged copy"));
  EXPECT_FALSE(manager.emulator().IsEmulatorReady());
  ASSERT_OK(util::WriteBinaryFile(output.string(), expected));
  activate(view->GetID("Playtest merged copy"));
  ASSERT_TRUE(manager.emulator().IsEmulatorReady());
  EXPECT_EQ(manager.emulator().snes().memory().cart_read(
                static_cast<uint8_t>(selected_pc / 0x8000),
                static_cast<uint16_t>(0x8000 | (selected_pc & 0x7fff))),
            selected_value);
  EXPECT_EQ(manager.GetCurrentSessionId(), source_session);
  EXPECT_EQ(manager.GetCurrentRom()->vector(), before);
  activate(view->GetID("Playtest private ROM"));
  draw();
  auto* confirmation = ImGui::FindWindowByName("Replace current playtest?");
  ASSERT_NE(confirmation, nullptr);
  ASSERT_TRUE(confirmation->Active);
  activate(confirmation->GetID("Cancel"));
  EXPECT_EQ(LoadedLoRomSha256(manager, expected.size()),
            core::ComputeSourceArtifactSha256(
                std::string(expected.begin(), expected.end())));
  activate(view->GetID("Playtest private ROM"));
  draw();
  activate(confirmation->GetID("Restart playtest"));
  EXPECT_EQ(LoadedLoRomSha256(manager, expected.size()),
            offer.candidate_sha256);
  EXPECT_EQ(manager.GetCurrentSessionId(), source_session);

  activate(view->GetID("Open merged copy"));
  EXPECT_EQ(manager.session_coordinator()->GetTotalSessionCount(),
            initial_sessions + 1);
  EXPECT_NE(manager.GetCurrentSessionId(), source_session);
  EXPECT_EQ(manager.GetCurrentRom()->filename(), output.string());
  EXPECT_EQ(manager.GetCurrentRom()->vector(), expected);
  const auto state = nlohmann::json::parse(
      manager.ExecuteEditorControl(R"({"command":"status"})"))["state"];
  const auto& sessions = state["sessions"];
  EXPECT_TRUE(
      std::any_of(sessions.begin(), sessions.end(), [&](const auto& item) {
        return item["session_id"] == source_session &&
               item["rom_path"] == current_path &&
               item["project_path"] == project_path && item["active"] == false;
      }));
  ::testing::Test::RecordProperty("source_session",
                                  static_cast<int>(source_session));
  ::testing::Test::RecordProperty(
      "merged_session", static_cast<int>(manager.GetCurrentSessionId()));
}

TEST_F(EditorControlRomSwapTest,
       PrivateRomSelectedRangeReopensInSeparateSession) {
  const auto baseline = temp_dir_.path / "baseline.sfc";
  auto base = rom_before_;
  base[0x10] = 1;  // Current-only edit.
  base[0x20] = 2;  // Conflict.
  base[0x50] = 5;  // Already in current.
  auto candidate = base;
  candidate[0x20] = 9;
  candidate[0x30] = 3;
  candidate[0x40] = 4;
  candidate[0x50] = rom_before_[0x50];
  ASSERT_OK(util::WriteBinaryFile(baseline.string(), base));
  ASSERT_OK(util::WriteBinaryFile(candidate_path_.string(), candidate));
  const auto offer = core::OfferPrivateRomToQueue(temp_dir_.path / "proposals",
                                                  baseline, candidate_path_);
  ASSERT_TRUE(offer.ok()) << offer.status();
  VerifySelectiveRomCopy(*manager_, *offer, temp_dir_.path / "one-byte.sfc",
                         0x30, candidate[0x30]);
  const auto expect_source = [](const std::filesystem::path& path,
                                const std::vector<uint8_t>& expected) {
    const auto bytes = util::ReadBinaryFile(path.string());
    ASSERT_TRUE(bytes.ok()) << bytes.status();
    EXPECT_EQ(*bytes, expected) << path;
  };
  expect_source(rom_path_, rom_before_);
  expect_source(baseline, base);
  expect_source(candidate_path_, candidate);
  EXPECT_EQ(ReadFile(project_path_), descriptor_before_);
}

TEST_F(EditorControlRomSwapTest, RejectsEachStaleIdentityAndMalformedArgument) {
  const auto request = Request();
  const std::vector<std::pair<std::string, nlohmann::json>> stale_fields = {
      {"pid", request["expected"]["pid"].get<int>() + 1},
      {"session_id", request["expected"]["session_id"].get<size_t>() + 1},
      {"project_path", (temp_dir_.path / "other.yaze").string()},
      {"rom_path", candidate_path_.string()},
      {"rom_sha256", std::string(64, '0')}};
  for (const auto& [field, value] : stale_fields) {
    SCOPED_TRACE(field);
    auto changed = request;
    changed["expected"][field] = value;
    const auto rejected = Execute(changed);
    EXPECT_EQ(rejected["http_status"], 409) << rejected.dump();
    EXPECT_EQ(rejected["state"], request["expected"]);
    ExpectUnchanged();
  }
  const std::vector<std::pair<std::string, nlohmann::json>> invalid_fields = {
      {"pid", true},
      {"session_id", 1.5},
      {"pid", -1},
      {"pid", 0},
      {"project_path", "relative.yaze"},
      {"rom_path", nullptr},
      {"rom_sha256", std::string(64, 'A')}};
  for (const auto& [field, value] : invalid_fields) {
    SCOPED_TRACE(field);
    auto changed = request;
    changed["expected"][field] = value;
    EXPECT_EQ(Execute(changed)["http_status"], 400);
    ExpectUnchanged();
  }
  for (const auto* field :
       {"pid", "session_id", "project_path", "rom_path", "rom_sha256"}) {
    auto changed = request;
    changed["expected"].erase(field);
    EXPECT_EQ(Execute(changed)["http_status"], 400) << field;
  }
  for (const auto* field : {"expected", "candidate_sha256", "path"}) {
    auto changed = request;
    changed.erase(field);
    EXPECT_EQ(Execute(changed)["http_status"], 400) << field;
  }
  auto changed = request;
  changed["candidate_sha256"] = "bad digest";
  EXPECT_EQ(Execute(changed)["http_status"], 400);
  changed = request;
  changed["path"] = "relative.sfc";
  EXPECT_EQ(Execute(changed)["http_status"], 400);
  ExpectUnchanged();
  EXPECT_FALSE(manager_->HasPendingUnsavedSessionAction());
}

TEST_F(EditorControlRomSwapTest, StencilRefusesBeforeTouchingTheEditor) {
  const auto stencil_path = temp_dir_.path / "stencil.json";
  const auto write_stencil = [&](const std::string& schema) {
    std::ofstream(stencil_path, std::ios::binary | std::ios::trunc)
        << nlohmann::json(
               {{"schema", schema},
                {"map_id", 0x98},
                {"cells",
                 {{{"x", 0}, {"y", 0}, {"expected", 1}, {"proposed", 2}}}}})
               .dump();
    return core::ComputeSourceArtifactSha256(ReadFile(stencil_path));
  };
  const nlohmann::json request = {
      {"command", "overworld.stencil.apply"},
      {"path", stencil_path.string()},
      {"stencil_sha256", write_stencil("yaze.overworld_tile16_stencil.v1")},
      {"expected", State()}};

  auto changed = request;
  changed["stencil_sha256"] = std::string(64, '0');
  EXPECT_EQ(Execute(changed)["http_status"], 409);
  changed = request;
  changed["expected"]["pid"] = request["expected"]["pid"].get<int>() + 1;
  EXPECT_EQ(Execute(changed)["http_status"], 409);
  changed = request;
  changed["path"] = "relative.json";
  EXPECT_EQ(Execute(changed)["http_status"], 400);
  changed = request;
  changed["path"] = (temp_dir_.path / "missing.json").string();
  EXPECT_EQ(Execute(changed)["http_status"], 422);
  {
    const auto bad_cell = temp_dir_.path / "stencil-cell.json";
    std::ofstream(bad_cell, std::ios::binary | std::ios::trunc)
        << nlohmann::json(
               {{"schema", "yaze.overworld_tile16_stencil.v1"},
                {"map_id", 0x98},
                {"cells",
                 {{{"x", 32}, {"y", 0}, {"expected", 1}, {"proposed", 2}}}}})
               .dump();
    changed = request;
    changed["path"] = bad_cell.string();
    changed["stencil_sha256"] =
        core::ComputeSourceArtifactSha256(ReadFile(bad_cell));
    const auto refused = Execute(changed);
    EXPECT_EQ(refused["http_status"], 400) << refused.dump();
  }
  changed = request;
  changed["stencil_sha256"] = write_stencil("other.schema");
  EXPECT_EQ(Execute(changed)["http_status"], 400);
  write_stencil("yaze.overworld_tile16_stencil.v1");

  manager_->ShowProjectFileEditor();
  const auto draft = MakeModifiedProjectDraft(
      manager_->project_file_editor(), manager_->GetCurrentProject(),
      ProjectFileContents("Unsaved Draft", rom_path_));
  EXPECT_EQ(Execute(request)["http_status"], 409);
  EXPECT_EQ(manager_->project_file_editor()->CaptureState().text, draft.text);
  ExpectUnchanged();
  EXPECT_FALSE(manager_->HasPendingUnsavedSessionAction());
}

TEST_F(EditorControlRomSwapTest, StencilApplyConfirmsProposedTiles) {
  const char* fixture = std::getenv("YAZE_TEST_ROM_OOS");
  if (!fixture || !*fixture) {
    GTEST_SKIP() << "Set YAZE_TEST_ROM_OOS to an Oracle ROM copy";
  }
  std::filesystem::copy_file(fixture, rom_path_,
                             std::filesystem::copy_options::overwrite_existing);
  ASSERT_OK(manager_->ReloadProjectRom());
  ASSERT_OK(manager_->EnsureEditorAssetsLoaded(EditorType::kOverworld));
  auto* editor = manager_->GetCurrentEditorSet()->GetEditorAs<OverworldEditor>(
      EditorType::kOverworld);
  ASSERT_NE(editor, nullptr);
  const uint16_t tile = editor->overworld().GetMapTiles(0)[2][8];
  const uint16_t proposed = tile == 1 ? 2 : 1;
  const auto stencil_path = temp_dir_.path / "landed-stencil.json";
  std::ofstream(stencil_path, std::ios::binary | std::ios::trunc)
      << nlohmann::json({{"schema", "yaze.overworld_tile16_stencil.v1"},
                         {"map_id", 0},
                         {"cells",
                          {{{"x", 2},
                            {"y", 8},
                            {"expected", tile},
                            {"proposed", proposed}}}}})
             .dump();
  const auto applied =
      Execute({{"command", "overworld.stencil.apply"},
               {"path", stencil_path.string()},
               {"stencil_sha256",
                core::ComputeSourceArtifactSha256(ReadFile(stencil_path))},
               {"expected", State()}});
  ASSERT_EQ(applied["http_status"], 200) << applied.dump();
  EXPECT_EQ(applied["map_id"], 0);
  EXPECT_EQ(applied["cells"], 1);
  EXPECT_EQ(applied["cells_changed"], 1);
  EXPECT_EQ(editor->current_map_id(), 0);
  const auto landed = editor->ReadLiveMapCell(0, 2, 8);
  ASSERT_TRUE(landed.ok()) << landed.status();
  EXPECT_EQ(*landed, proposed);
}

TEST_F(EditorControlRomSwapTest, ProposalOfferRefusesBadRequestsWithoutWrites) {
  const auto packet_path = temp_dir_.path / "proposal.json";
  std::ofstream(packet_path, std::ios::binary | std::ios::trunc)
      << nlohmann::json(
             {{"schema", "yaze.overworld_live_proposal.v1"},
              {"id", "trail-a"},
              {"title", "Trail A"},
              {"map_id", 0x28},
              {"cells",
               {{{"x", 0}, {"y", 0}, {"expected", 1}, {"proposed", 2}}}}})
             .dump();
  const nlohmann::json request = {
      {"command", "proposal.offer"},
      {"path", packet_path.string()},
      {"proposal_sha256",
       core::ComputeSourceArtifactSha256(ReadFile(packet_path))},
      {"expected", State()}};

  auto changed = request;
  changed["proposal_sha256"] = std::string(64, '0');
  EXPECT_EQ(Execute(changed)["http_status"], 409);
  changed = request;
  changed["expected"]["pid"] = request["expected"]["pid"].get<int>() + 1;
  EXPECT_EQ(Execute(changed)["http_status"], 409);
  changed = request;
  changed["path"] = "relative.json";
  EXPECT_EQ(Execute(changed)["http_status"], 400);
  changed = request;
  changed["path"] = (temp_dir_.path / "missing.json").string();
  EXPECT_EQ(Execute(changed)["http_status"], 422);
  for (const auto* field : {"expected", "proposal_sha256", "path"}) {
    changed = request;
    changed.erase(field);
    EXPECT_EQ(Execute(changed)["http_status"], 400) << field;
  }
  ExpectUnchanged();
  EXPECT_FALSE(
      std::filesystem::exists(temp_dir_.path / "feedback-trail-a.json"));
  EXPECT_FALSE(manager_->HasPendingUnsavedSessionAction());
  const auto status = Execute({{"command", "status"}});
  const auto& commands = status["capabilities"]["commands"];
  EXPECT_NE(std::find(commands.begin(), commands.end(), "proposal.offer"),
            commands.end());
}

TEST_F(EditorControlRomSwapTest, ProposalOfferLoadsImageAttachments) {
  const char* fixture = std::getenv("YAZE_TEST_ROM_OOS");
  if (!fixture || !*fixture)
    GTEST_SKIP() << "Set YAZE_TEST_ROM_OOS to an Oracle ROM copy";
  std::filesystem::copy_file(fixture, rom_path_,
                             std::filesystem::copy_options::overwrite_existing);
  ASSERT_OK(manager_->ReloadProjectRom());
  ASSERT_OK(manager_->EnsureEditorAssetsLoaded(EditorType::kOverworld));
  auto* editor = manager_->GetCurrentEditorSet()->GetEditorAs<OverworldEditor>(
      EditorType::kOverworld);
  ASSERT_NE(editor, nullptr);
  const uint16_t tile = editor->overworld().GetMapTiles(0)[2][8];
  const auto dir = temp_dir_.path / "images";
  std::filesystem::create_directories(dir / "attachments");
  auto png = util::EncodeIndexedPng(2, 2, {0, 1, 1, 0},
                                    {{0, 0, 0, 255}, {255, 255, 255, 255}});
  ASSERT_TRUE(png.ok()) << png.status();
  ASSERT_OK(util::WriteBinaryFile((dir / "attachments/a.png").string(), *png));
  const std::string png_sha =
      core::ComputeSourceArtifactSha256(std::string_view(
          reinterpret_cast<const char*>(png->data()), png->size()));
  auto offer = [&](const std::string& id, const std::string& sha) {
    const auto packet_path = dir / (id + ".json");
    std::ofstream(packet_path, std::ios::binary | std::ios::trunc)
        << nlohmann::json({{"schema", "yaze.overworld_live_proposal.v1"},
                           {"id", id},
                           {"title", "Images"},
                           {"map_id", 0},
                           {"cells",
                            {{{"x", 2},
                              {"y", 8},
                              {"expected", tile},
                              {"proposed", tile == 1 ? 2 : 1}}}},
                           {"attachments",
                            {{{"path", "attachments/a.png"},
                              {"sha256", sha},
                              {"caption", "Before/after"}}}}})
               .dump();
    return Execute({{"command", "proposal.offer"},
                    {"path", packet_path.string()},
                    {"proposal_sha256",
                     core::ComputeSourceArtifactSha256(ReadFile(packet_path))},
                    {"expected", State()}});
  };
  const auto changed = offer("image-changed", std::string(64, '0'));
  EXPECT_EQ(changed["http_status"], 422) << changed.dump();
  EXPECT_EQ(editor->live_proposals().Find("image-changed"), nullptr);

  const auto offered = offer("image-ok", png_sha);
  ASSERT_EQ(offered["http_status"], 200) << offered.dump();
  EXPECT_EQ(offered["id"], "image-ok");
  EXPECT_EQ(offered["attachments"], 1);
  ASSERT_NE(editor->live_proposals().Selected(), nullptr);
  EXPECT_EQ(editor->live_proposals().Selected()->id, "image-ok");
  const auto* proposal = editor->live_proposals().Find("image-ok");
  ASSERT_NE(proposal, nullptr);
  ASSERT_EQ(proposal->attachments.size(), 1u);
  EXPECT_EQ(proposal->attachments[0].width, 2);
  EXPECT_EQ(proposal->attachments[0].caption, "Before/after");
  ASSERT_NE(proposal->attachments[0].rgba, nullptr);
  EXPECT_EQ(proposal->attachments[0].rgba->size(), 16u);
  EXPECT_EQ(editor->overworld().GetMapTiles(0)[2][8], tile);

  const auto outside = temp_dir_.path / "images" / "cell-outside.json";
  std::ofstream(outside, std::ios::binary | std::ios::trunc)
      << nlohmann::json({{"schema", "yaze.overworld_live_proposal.v1"},
                         {"id", "cell-outside"},
                         {"title", "Outside"},
                         {"map_id", 0},
                         {"cells",
                          {{{"x", 32},
                            {"y", 0},
                            {"expected", tile},
                            {"proposed", tile == 1 ? 2 : 1}}}}})
             .dump();
  const auto refused =
      Execute({{"command", "proposal.offer"},
               {"path", outside.string()},
               {"proposal_sha256",
                core::ComputeSourceArtifactSha256(ReadFile(outside))},
               {"expected", State()}});
  EXPECT_EQ(refused["http_status"], 400) << refused.dump();
  EXPECT_EQ(editor->live_proposals().Find("cell-outside"), nullptr);
  EXPECT_EQ(editor->live_proposals().Selected()->id, "image-ok");
}

TEST_F(EditorControlRomSwapTest, RejectsCandidateChangedAfterReceipt) {
  const auto request = Request();
  WriteRomFile(candidate_path_, "CHANGED AFTER RECEIPT");
  const auto rejected = Execute(request);
  EXPECT_EQ(rejected["http_status"], 409) << rejected.dump();
  EXPECT_EQ(rejected["state"], request["expected"]);
  ExpectUnchanged();
  // Status describes the loaded bytes even if their backing file has changed.
  WriteRomFile(rom_path_, "CHANGED ON DISK");
  EXPECT_EQ(State()["rom_sha256"], request["expected"]["rom_sha256"]);
}

TEST_F(EditorControlRomSwapTest, SwapsExactBytesAndReopensPreservedProject) {
  auto request = Request();
  const auto original_bytes = ReadFile(rom_path_);
  const auto candidate_bytes = ReadFile(candidate_path_);
  const auto session_id = manager_->GetCurrentSessionId();
  // Equivalent canonical identities are allowed; textual differences alone
  // must not turn a retained identity into a different editor.
  request["expected"]["project_path"] =
      (temp_dir_.path / "." / "private.yaze").string();
  request["expected"]["rom_path"] =
      (temp_dir_.path / "." / "current.sfc").string();
  const auto response = Execute(request);
  ASSERT_EQ(response["status"], "ok") << response.dump();
  EXPECT_EQ(response["rom_path"], candidate_path_.string());
  EXPECT_EQ(response["rom_sha256"], request["candidate_sha256"]);
  EXPECT_EQ(response["state"]["rom_path"], candidate_path_.string());
  EXPECT_EQ(response["state"]["rom_sha256"], request["candidate_sha256"]);
  EXPECT_EQ(response["state"]["session_id"], session_id);
  EXPECT_EQ(response["state"]["project_path"], project_path_.string());
  EXPECT_EQ(response["state"]["unsaved"], false);
  const auto& commands = response["capabilities"]["commands"];
  EXPECT_NE(std::find(commands.begin(), commands.end(), "project.rom.swap"),
            commands.end());
  EXPECT_NE(ReadFile(project_path_).find("unknown_key=value"),
            std::string::npos);
  EXPECT_NE(ReadFile(project_path_).find("# retain this comment"),
            std::string::npos);
  EXPECT_EQ(ReadFile(rom_path_), original_bytes);
  EXPECT_EQ(ReadFile(candidate_path_), candidate_bytes);
  manager_.reset();
  manager_ = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager_, renderer_.get());
  manager_->SetAssetLoadMode(AssetLoadMode::kLazy);
  ASSERT_OK(manager_->OpenRomOrProject(project_path_.string()));
  EXPECT_EQ(State()["rom_sha256"], request["candidate_sha256"]);
  EXPECT_EQ(State()["rom_path"], candidate_path_.string());
}

TEST_F(EditorControlRomSwapTest, RejectsLiveRawDraftAndPendingAction) {
  const auto request = Request();
  manager_->ShowProjectFileEditor();
  const auto draft = MakeModifiedProjectDraft(
      manager_->project_file_editor(), manager_->GetCurrentProject(),
      ProjectFileContents("Unsaved Draft", rom_path_));
  EXPECT_EQ(Execute(request)["http_status"], 409);
  EXPECT_EQ(manager_->project_file_editor()->CaptureState().text, draft.text);
  ExpectUnchanged();
  ASSERT_OK(manager_->OpenRomOrProject(candidate_path_.string()));
  ASSERT_TRUE(manager_->HasPendingUnsavedSessionAction());
  auto clean = draft;
  clean.modified = false;
  manager_->project_file_editor()->RestoreState(clean,
                                                manager_->GetCurrentProject());
  const auto rejected = Execute(request);
  EXPECT_EQ(rejected["http_status"], 409);
  EXPECT_EQ(rejected["state"]["pending_action"], true);
  EXPECT_TRUE(manager_->HasPendingUnsavedSessionAction());
  ExpectUnchanged();
}

TEST_F(EditorControlRomSwapTest, RejectsDraftInInactiveSession) {
  const auto other = temp_dir_.path / "other.sfc";
  WriteRomFile(other, "OTHER SESSION");
  ASSERT_OK(manager_->OpenRomOrProject(other.string()));
  const auto inactive_index = manager_->GetCurrentSessionIndex();
  manager_->SwitchToSession(0);
  ASSERT_EQ(manager_->GetCurrentProject()->filepath, project_path_.string());
  auto* inactive = static_cast<RomSession*>(
      manager_->session_coordinator()->GetSession(inactive_index));
  ASSERT_NE(inactive, nullptr);
  inactive->project_file_editor_state.initialized = true;
  inactive->project_file_editor_state.modified = true;
  inactive->project_file_editor_state.text = "retained inactive draft";
  const auto rejected = Execute(Request());
  EXPECT_EQ(rejected["http_status"], 409) << rejected.dump();
  EXPECT_EQ(inactive->project_file_editor_state.text,
            "retained inactive draft");
  EXPECT_TRUE(inactive->project_file_editor_state.modified);
  ExpectUnchanged();
}

TEST_F(EditorControlRomSwapTest, RejectsLyraDraftThroughRemoteAndGuiPaths) {
  const char* fixture = std::getenv("YAZE_TEST_ROM_OOS");
  if (!fixture || !*fixture)
    GTEST_SKIP() << "Set YAZE_TEST_ROM_OOS to the main-project canvas ROM";
  std::filesystem::copy_file(fixture, rom_path_,
                             std::filesystem::copy_options::overwrite_existing);
  ASSERT_OK(manager_->ReloadProjectRom());
  ASSERT_OK(manager_->EnsureEditorAssetsLoaded(EditorType::kOverworld));
  auto* editor = manager_->GetCurrentEditorSet()->GetEditorAs<OverworldEditor>(
      EditorType::kOverworld);
  ASSERT_NE(editor, nullptr);
  const auto before = manager_->GetCurrentRom()->vector();
  const auto request = Request();
  ASSERT_OK(editor->lyra_canvas_.Create(manager_->GetCurrentProject(),
                                        editor->overworld()));
  ASSERT_TRUE(editor->HasPendingProjectDraftChanges());
  ASSERT_FALSE(manager_->GetCurrentRom()->dirty());
  const auto* document = editor->lyra_canvas_.document();
  EXPECT_EQ(Execute(request)["http_status"], 409);
  EXPECT_EQ(manager_->SwapProjectRom(candidate_path_.string()).code(),
            absl::StatusCode::kFailedPrecondition);
  EXPECT_EQ(manager_->ReloadProjectRom().code(),
            absl::StatusCode::kFailedPrecondition);
  EXPECT_EQ(editor->lyra_canvas_.document(), document);
  EXPECT_TRUE(editor->HasPendingProjectDraftChanges());
  EXPECT_EQ(manager_->GetCurrentRom()->vector(), before);
  EXPECT_EQ(ReadFile(project_path_), descriptor_before_);
  EXPECT_FALSE(std::filesystem::exists(
      manager_->GetCurrentProject()->lyra_terrain_file));
}

TEST_F(EditorControlRomSwapTest, ProposalAcceptWritesOneUndoStepAndFeedback) {
  const char* fixture = std::getenv("YAZE_TEST_ROM_OOS");
  if (!fixture || !*fixture)
    GTEST_SKIP() << "Set YAZE_TEST_ROM_OOS to an Oracle ROM copy";
  std::filesystem::copy_file(fixture, rom_path_,
                             std::filesystem::copy_options::overwrite_existing);
  ASSERT_OK(manager_->ReloadProjectRom());
  ASSERT_OK(manager_->EnsureEditorAssetsLoaded(EditorType::kOverworld));
  auto* editor = manager_->GetCurrentEditorSet()->GetEditorAs<OverworldEditor>(
      EditorType::kOverworld);
  ASSERT_NE(editor, nullptr);
  ASSERT_FALSE(editor->is_lyra_preview());
  auto cell = [&](int x, int y) -> uint16_t& {
    return editor->overworld().GetMapTiles(0)[x][y];
  };
  const auto other = [](uint16_t tile) -> int {
    return tile == 1 ? 2 : 1;
  };
  // (2,8),(3,8): ready. (4,8): already applied. (5,8): conflict.
  const uint16_t ready_a = cell(2, 8), ready_b = cell(3, 8);
  const uint16_t applied = cell(4, 8), conflict = cell(5, 8);
  const int conflict_expected = conflict == 3 ? 4 : 3;
  const auto packet_path = temp_dir_.path / "accept" / "proposal.json";
  std::filesystem::create_directories(packet_path.parent_path());
  std::ofstream(packet_path, std::ios::binary | std::ios::trunc)
      << nlohmann::json({{"schema", "yaze.overworld_live_proposal.v1"},
                         {"id", "accept-proof"},
                         {"title", "Accept proof"},
                         {"map_id", 0},
                         {"cells",
                          {{{"x", 2},
                            {"y", 8},
                            {"expected", ready_a},
                            {"proposed", other(ready_a)}},
                           {{"x", 3},
                            {"y", 8},
                            {"expected", ready_b},
                            {"proposed", other(ready_b)}},
                           {{"x", 4},
                            {"y", 8},
                            {"expected", other(applied)},
                            {"proposed", applied}},
                           {{"x", 5},
                            {"y", 8},
                            {"expected", conflict_expected},
                            {"proposed", other(conflict_expected)}}}}})
             .dump();
  const auto before = manager_->GetCurrentRom()->vector();
  const std::string rom_file_before = ReadFile(rom_path_);
  const auto offered =
      Execute({{"command", "proposal.offer"},
               {"path", packet_path.string()},
               {"proposal_sha256",
                core::ComputeSourceArtifactSha256(ReadFile(packet_path))},
               {"expected", State()}});
  ASSERT_EQ(offered["http_status"], 200) << offered.dump();
  EXPECT_EQ(offered["ready"], 2);
  EXPECT_EQ(offered["already_applied"], 1);
  EXPECT_EQ(offered["conflicts"], 1);
  // An offer changes nothing: no tiles, no ROM bytes, no feedback.
  EXPECT_EQ(cell(2, 8), ready_a);
  EXPECT_EQ(manager_->GetCurrentRom()->vector(), before);
  const auto feedback_path =
      packet_path.parent_path() / "feedback-accept-proof.json";
  EXPECT_FALSE(std::filesystem::exists(feedback_path));

  const auto accepted = editor->AcceptLiveProposal("accept-proof");
  ASSERT_TRUE(accepted.ok()) << accepted.status();
  EXPECT_EQ(*accepted, 2);
  EXPECT_EQ(cell(2, 8), other(ready_a));
  EXPECT_EQ(cell(3, 8), other(ready_b));
  EXPECT_EQ(cell(4, 8), applied);
  EXPECT_EQ(cell(5, 8), conflict);
  // Accept edits the session only; the ROM file on disk is untouched.
  EXPECT_EQ(ReadFile(rom_path_), rom_file_before);
  EXPECT_EQ(editor->AcceptLiveProposal("accept-proof").status().code(),
            absl::StatusCode::kFailedPrecondition);

  const auto feedback = nlohmann::json::parse(ReadFile(feedback_path));
  EXPECT_EQ(feedback["schema"], "yaze.overworld_live_proposal_feedback.v1");
  EXPECT_EQ(feedback["status"], "accepted");
  ASSERT_EQ(feedback["history"].size(), 1u);
  const auto& entry = feedback["history"][0];
  EXPECT_EQ(entry["decision"], "accepted");
  EXPECT_EQ(entry["cells_applied"], 2);
  EXPECT_EQ(entry["already_applied"], 1);
  ASSERT_EQ(entry["conflicts"].size(), 1u);
  EXPECT_EQ(entry["conflicts"][0]["x"], 5);
  EXPECT_EQ(entry["conflicts"][0]["found"], conflict);
  EXPECT_EQ(entry["packet_sha256"],
            core::ComputeSourceArtifactSha256(ReadFile(packet_path)));

  // Both written cells revert together: Accept is one undo step. The undo
  // appends an "undone" entry and returns the proposal to pending.
  ASSERT_OK(editor->Undo());
  EXPECT_EQ(cell(2, 8), ready_a);
  EXPECT_EQ(cell(3, 8), ready_b);
  const auto undone = nlohmann::json::parse(ReadFile(feedback_path));
  EXPECT_EQ(undone["status"], "pending");
  ASSERT_EQ(undone["history"].size(), 2u);
  EXPECT_EQ(undone["history"][1]["decision"], "undone");
  EXPECT_EQ(undone["history"][1]["cells_applied"], 0);
  EXPECT_EQ(editor->live_proposals().Find("accept-proof")->decision,
            LiveProposalDecision::kPending);

  // Redo writes the cells again and records "redone".
  ASSERT_OK(editor->Redo());
  EXPECT_EQ(cell(2, 8), other(ready_a));
  EXPECT_EQ(cell(3, 8), other(ready_b));
  const auto redone = nlohmann::json::parse(ReadFile(feedback_path));
  EXPECT_EQ(redone["status"], "accepted");
  ASSERT_EQ(redone["history"].size(), 3u);
  EXPECT_EQ(redone["history"][2]["decision"], "redone");
  EXPECT_EQ(redone["history"][2]["cells_applied"], 2);

  // Undo, then Accept again: a fresh accepted step, and the ROM file on disk
  // still never changed.
  ASSERT_OK(editor->Undo());
  const auto reapplied = editor->AcceptLiveProposal("accept-proof");
  ASSERT_TRUE(reapplied.ok()) << reapplied.status();
  EXPECT_EQ(*reapplied, 2);
  const auto again = nlohmann::json::parse(ReadFile(feedback_path));
  ASSERT_EQ(again["history"].size(), 5u);
  EXPECT_EQ(again["history"][3]["decision"], "undone");
  EXPECT_EQ(again["history"][4]["decision"], "accepted");
  EXPECT_EQ(again["status"], "accepted");
  EXPECT_EQ(ReadFile(rom_path_), rom_file_before);
}

TEST_F(EditorControlRomSwapTest, CellsReadReportsLiveTilesWithoutWrites) {
  const char* fixture = std::getenv("YAZE_TEST_ROM_OOS");
  if (!fixture || !*fixture)
    GTEST_SKIP() << "Set YAZE_TEST_ROM_OOS to an Oracle ROM copy";
  std::filesystem::copy_file(fixture, rom_path_,
                             std::filesystem::copy_options::overwrite_existing);
  ASSERT_OK(manager_->ReloadProjectRom());
  ASSERT_OK(manager_->EnsureEditorAssetsLoaded(EditorType::kOverworld));
  auto* editor = manager_->GetCurrentEditorSet()->GetEditorAs<OverworldEditor>(
      EditorType::kOverworld);
  ASSERT_NE(editor, nullptr);
  // An unsaved edit in memory is what a reader must see.
  uint16_t& edited = editor->overworld().GetMapTiles(0)[2][8];
  edited = edited == 1 ? 2 : 1;
  const uint16_t live = edited;
  const auto rom_bytes_before = manager_->GetCurrentRom()->vector();
  const std::string rom_file_before = ReadFile(rom_path_);

  const auto some = Execute({{"command", "overworld.cells.read"},
                             {"map_id", 0},
                             {"cells", {{{"x", 2}, {"y", 8}}}}});
  ASSERT_EQ(some["http_status"], 200) << some.dump();
  ASSERT_EQ(some["cells"].size(), 1u);
  EXPECT_EQ(some["cells"][0]["tile16"], live);
  EXPECT_EQ(some["state"]["rom_sha256"], State()["rom_sha256"]);

  const auto all =
      Execute({{"command", "overworld.cells.read"}, {"map_id", 0}});
  ASSERT_EQ(all["http_status"], 200) << all.dump();
  ASSERT_EQ(all["cells"].size(), 1024u);
  EXPECT_EQ(all["cells"][8 * 32 + 2]["tile16"], live);  // row-major

  for (const auto& bad :
       {nlohmann::json{{"command", "overworld.cells.read"}, {"map_id", 0x1000}},
        nlohmann::json{{"command", "overworld.cells.read"},
                       {"map_id", 0},
                       {"cells", {{{"x", 32}, {"y", 0}}}}},
        nlohmann::json{{"command", "overworld.cells.read"}, {"map_id", "0"}}}) {
    const auto refused = Execute(bad);
    EXPECT_EQ(refused["http_status"], 400)
        << bad.dump() << " -> " << refused.dump();
    EXPECT_FALSE(refused.contains("cells")) << refused.dump();
  }
  EXPECT_EQ(manager_->GetCurrentRom()->vector(), rom_bytes_before);
  EXPECT_EQ(ReadFile(rom_path_), rom_file_before);
}

TEST_F(EditorControlRomSwapTest,
       CapabilitiesAndNavigationValidationRejectBadInputs) {
  const auto status = Execute({{"command", "status"}});
  ASSERT_EQ(status["http_status"], 200);
  const auto& commands = status["capabilities"]["commands"];
  for (const char* expected_cmd :
       {"editor.switch", "panel.open", "overworld.select", "graphics.select",
        "sprite.select", "wall_kit.preview", "review.publish", "review.list",
        "review.dismiss"}) {
    EXPECT_NE(std::find(commands.begin(), commands.end(), expected_cmd),
              commands.end())
        << expected_cmd;
  }

  // editor.switch supports Planning, Oracle, Dungeon, etc., and rejects unknown.
  const auto sw_plan =
      Execute({{"command", "editor.switch"}, {"editor", "Planning"}});
  EXPECT_EQ(sw_plan["http_status"], 200) << sw_plan.dump();
  EXPECT_EQ(sw_plan["category"], "Planning");
  EXPECT_TRUE(sw_plan["switched"].is_boolean());

  const auto sw_oracle =
      Execute({{"command", "editor.switch"}, {"editor", "Oracle"}});
  EXPECT_EQ(sw_oracle["http_status"], 200) << sw_oracle.dump();
  EXPECT_EQ(sw_oracle["editor"], "Oracle");
  EXPECT_TRUE(sw_oracle["switched"].is_boolean());
  EXPECT_TRUE(sw_oracle["opened_panels"].is_array());

  EXPECT_EQ(Execute({{"command", "editor.switch"},
                     {"editor", "Bogus"}})["http_status"],
            400);

  // panel.open opens a registered panel ID and rejects unknown / non-bool focus.
  const auto opened = Execute({{"command", "panel.open"},
                               {"panel", "agent.review_boards"},
                               {"focus", true}});
  EXPECT_EQ(opened["http_status"], 200) << opened.dump();
  EXPECT_TRUE(opened["panel_visible"].get<bool>());
  EXPECT_EQ(Execute({{"command", "panel.open"},
                     {"panel", "no.such.panel"}})["http_status"],
            404);
  EXPECT_EQ(Execute({{"command", "panel.open"},
                     {"panel", "agent.review_boards"},
                     {"focus", "yes"}})["http_status"],
            400);

  // Strict validation on overworld.select, graphics.select, sprite.select,
  // and wall_kit.preview.
  for (const auto& bad : std::vector<nlohmann::json>{
           {{"command", "overworld.select"}, {"map_id", 0xC0}},
           {{"command", "overworld.tail.status"}},
           {{"command", "overworld.tail.status"}, {"map_id", 0x10}},
           {{"command", "overworld.tail.status"}, {"map_id", true}},
           {{"command", "dungeon.minecart.read"}},
           {{"command", "dungeon.minecart.read"}, {"room_id", -1}},
           {{"command", "dungeon.water.read"}, {"room_id", true}},
           {{"command", "dungeon.water.read"}, {"room_id", 256}},
           {{"command", "message.read"}},
           {{"command", "message.read"}, {"message_id", -1}},
           {{"command", "message.read"}, {"message_id", 70000}},
           {{"command", "message.read"}, {"message_id", true}},
           {{"command", "dungeon.custom_object.read"}},
           {{"command", "dungeon.custom_object.read"}, {"object_id", -1}},
           {{"command", "dungeon.custom_object.read"}, {"object_id", 256}},
           {{"command", "dungeon.custom_object.admit"}},
           {{"command", "dungeon.custom_object.admit"}, {"object_id", -1}},
           {{"command", "dungeon.custom_object.admit"},
            {"object_id", 0x6E},
            {"filenames", "prison_table.bin"}},
           {{"command", "overworld.select"}, {"map_id", true}},
           {{"command", "overworld.select"}, {"map_id", 0}, {"tile_x", 5}},
           {{"command", "graphics.select"}},
           {{"command", "graphics.select"}, {"sheet_id", 1}, {"asset_id", "a"}},
           {{"command", "graphics.select"}, {"sheet_id", 1}, {"page", 0}},
           {{"command", "graphics.select"}, {"sheet_id", 255}},
           {{"command", "graphics.select"}, {"sheet_id", -1}},
           {{"command", "graphics.select"}, {"asset_id", "a"}, {"page", -1}},
           {{"command", "graphics.form.select"}},
           {{"command", "graphics.form.select"}, {"form_index", true}},
           {{"command", "graphics.form.select"}, {"form_index", -1}},
           {{"command", "sprite.select"}},
           {{"command", "sprite.select"}, {"sprite_id", 1}, {"actor_id", 2}},
           {{"command", "sprite.select"}, {"sprite_id", 256}},
           {{"command", "wall_kit.preview"}, {"room_id", 0}},
           {{"command", "wall_kit.preview"}, {"room_id", -1}, {"clear", true}},
           {{"command", "wall_kit.preview"},
            {"room_id", 0},
            {"profile_id", 256}},
       }) {
    const auto resp = Execute(bad);
    EXPECT_EQ(resp["http_status"], 400) << bad.dump() << " -> " << resp.dump();
  }
  ExpectUnchanged();
}

TEST_F(EditorControlRomSwapTest, CustomObjectReadDoesNotAdmitSlots) {
  const auto rom_before = manager_->GetCurrentRom()->vector();
  const auto read =
      Execute({{"command", "dungeon.custom_object.read"}, {"object_id", 0x6E}});
  ASSERT_EQ(read["http_status"], 200) << read.dump();
  EXPECT_EQ(read["object_id"], 0x6E);
  EXPECT_EQ(read["runtime_count"], 0);
  EXPECT_EQ(read["file_count"], 0);
  EXPECT_FALSE(read["admitted"].get<bool>());
  EXPECT_TRUE(read["filenames"].empty());
  EXPECT_FALSE(read["source_read"].get<bool>());
  EXPECT_FALSE(read.contains("source_file_count"));
  EXPECT_EQ(manager_->GetCurrentRom()->vector(), rom_before);
  EXPECT_EQ(zelda3::CustomObjectManager::RuntimeSubtypeCountForObject(0x6E), 0);
}

TEST_F(EditorControlRomSwapTest, CustomObjectAdmitSaysWhenNoSlotsWereRecorded) {
  const auto within_defaults =
      Execute({{"command", "dungeon.custom_object.admit"},
               {"object_id", 0x31},
               {"filenames", {"track_LR.bin"}}});
  ASSERT_EQ(within_defaults["http_status"], 200) << within_defaults.dump();
  EXPECT_FALSE(within_defaults["admitted"].get<bool>());
  EXPECT_EQ(within_defaults["declared_count"], 1);
  EXPECT_EQ(within_defaults["recorded_count"], 0);
  EXPECT_EQ(within_defaults["runtime_count"], 16);

  const auto pair_without_files =
      Execute({{"command", "dungeon.custom_object.admit"},
               {"object_id", 0x6E},
               {"filenames", {"prison_table.bin", "minish_wall_hole.bin"}}});
  EXPECT_EQ(pair_without_files["http_status"], 409)
      << pair_without_files.dump();
  const auto read =
      Execute({{"command", "dungeon.custom_object.read"}, {"object_id", 0x6E}});
  ASSERT_EQ(read["http_status"], 200) << read.dump();
  EXPECT_FALSE(read["admitted"].get<bool>());
  EXPECT_EQ(read["runtime_count"], 0);
}

TEST_F(EditorControlRomSwapTest, ProjectCapabilitiesReportsTheOpenProject) {
  const auto rom_before = manager_->GetCurrentRom()->vector();
  const auto report = Execute({{"command", "project.capabilities"}});
  ASSERT_EQ(report["http_status"], 200) << report.dump();
  EXPECT_FALSE(report["opted_in_tier"].get<std::string>().empty());
  EXPECT_FALSE(report["effective_tier"].get<std::string>().empty());
  EXPECT_TRUE(report.contains("object32_compiled_in_rom"));
  EXPECT_TRUE(report.contains("object32_compiled_in_output_rom"));
  const char* keys[] = {"custom_overworld",         "special_world_expansion",
                        "expanded_graphics_sheets", "expanded_entrances",
                        "expanded_transports",      "compiled_wall_kits",
                        "custom_objects",           "dungeon_collision",
                        "water_fill_zones"};
  for (const char* key : keys) {
    const auto& item = report["capabilities"].at(key);
    EXPECT_TRUE(item.contains("detected_in_output_rom")) << key;
    const auto state = item["state"].get<std::string>();
    EXPECT_TRUE(state == "not_detected" || state == "detected" ||
                state == "active" || state == "opted_in_only")
        << key << " " << item.dump();
  }
  const auto& commands = report["capabilities"]["commands"];
  ASSERT_TRUE(commands.is_array());
  EXPECT_NE(std::find(commands.begin(), commands.end(), "project.capabilities"),
            commands.end());
  EXPECT_EQ(manager_->GetCurrentRom()->vector(), rom_before);
}

TEST_F(EditorControlRomSwapTest, GraphicsFormSelectKeepsRomOnBadIndex) {
  // The swap fixture is 512 KiB, which ends before the bank $1B palette
  // records, and LoadGameData expands ROMs under 2 MiB to 2 MiB on first
  // asset load. Pad the 1 MiB sheet fixture to 2 MiB so form 0 selects (200)
  // and form 99 rejects (400) without changing ROM size or bytes.
  auto fixture = test::BuildGfxSheetTestRom();
  fixture.bytes[0x7FD9] = 0x01;
  fixture.bytes.resize(0x200000, 0x00);
  {
    std::ofstream out(rom_path_, std::ios::binary | std::ios::trunc);
    ASSERT_TRUE(out.is_open());
    out.write(reinterpret_cast<const char*>(fixture.bytes.data()),
              static_cast<std::streamsize>(fixture.bytes.size()));
    ASSERT_TRUE(out.good());
  }
  ASSERT_OK(manager_->ReloadProjectRom());
  const auto rom_before = manager_->GetCurrentRom()->vector();
  ASSERT_EQ(rom_before, fixture.bytes);

  const auto selected =
      Execute({{"command", "graphics.form.select"}, {"form_index", 0}});
  ASSERT_EQ(selected["http_status"], 200) << selected.dump();
  EXPECT_EQ(selected["selected_form_index"], 0);

  const auto refused =
      Execute({{"command", "graphics.form.select"}, {"form_index", 99}});
  ASSERT_EQ(refused["http_status"], 400) << refused.dump();
  EXPECT_EQ(manager_->GetCurrentRom()->vector(), rom_before);
}

TEST_F(EditorControlRomSwapTest,
       ReviewPublishListDismissAndShowcaseActionCallback) {
  const auto pub = Execute({{"command", "review.publish"},
                            {"title", "Room 0x12 Wall Kit"},
                            {"agent", "codex"},
                            {"summary", "Preview stone kit"},
                            {"room_id", 0x12},
                            {"kit_id", "stone_alt"},
                            {"editor", "Planning"}});
  ASSERT_EQ(pub["http_status"], 200) << pub.dump();
  const std::string card_id = pub["card"]["id"].get<std::string>();
  EXPECT_EQ(card_id, "room-0x12-wall-kit");
  EXPECT_TRUE(pub["showcase_requested"].get<bool>());
  EXPECT_TRUE(pub["showcase_opened"].is_boolean());
  EXPECT_TRUE(
      std::filesystem::exists(pub["card"]["file_path"].get<std::string>()));

  const auto listed = Execute({{"command", "review.list"}});
  ASSERT_EQ(listed["http_status"], 200);
  ASSERT_EQ(listed["cards"].size(), 1u);
  EXPECT_EQ(listed["cards"][0]["id"], card_id);

  // Showcase chip action callback routes cleanly back through EditorManager.
  AgentReviewActionChip chip;
  chip.label = "Open Editor";
  chip.command = "editor.switch";
  chip.editor = "Planning";
  EXPECT_TRUE(manager_->ExecuteAgentShowcaseAction(chip).ok());

  // Invalid publish / dismiss inputs fail cleanly without mutating disk.
  EXPECT_EQ(Execute({{"command", "review.publish"},
                     {"summary", "no title"}})["http_status"],
            400);
  EXPECT_EQ(Execute({{"command", "review.dismiss"},
                     {"id", "../escape"}})["http_status"],
            400);

  const auto dismissed =
      Execute({{"command", "review.dismiss"}, {"id", card_id}});
  ASSERT_EQ(dismissed["http_status"], 200) << dismissed.dump();
  EXPECT_TRUE(dismissed["dismissed"].get<bool>());
  EXPECT_FALSE(
      std::filesystem::exists(pub["card"]["file_path"].get<std::string>()));
  EXPECT_EQ(
      Execute({{"command", "review.dismiss"}, {"id", card_id}})["http_status"],
      404);
  EXPECT_TRUE(Execute({{"command", "review.list"}})["cards"].empty());
  ExpectUnchanged();
}

TEST_F(EditorControlRomSwapTest,
       ShowcaseRejectsUnknownPacketWithoutNavigation) {
  ASSERT_EQ(Execute({{"command", "editor.switch"},
                     {"editor", "Planning"}})["http_status"],
            200);
  const auto* previous = manager_->GetCurrentEditor();
  AgentReviewActionChip chip;
  chip.command = "proposal.load";
  chip.proposal_path = "unknown.json";
  for (const auto* bytes : {"[]", R"({"schema":false})",
                            R"({"schema":"yaze.overworld_proposal.v1"})"}) {
    std::ofstream(temp_dir_.path / chip.proposal_path) << bytes;
    const auto status = manager_->ExecuteAgentShowcaseAction(chip);
    EXPECT_TRUE(absl::IsInvalidArgument(status)) << status;
    EXPECT_EQ(manager_->GetCurrentEditor(), previous);
    ExpectUnchanged();
  }
}

TEST_F(EditorControlRomSwapTest, ShowcaseOffersBothOverworldPacketVersions) {
  const char* fixture = std::getenv("YAZE_TEST_ROM_OOS");
  if (!fixture || !*fixture)
    GTEST_SKIP() << "Set YAZE_TEST_ROM_OOS to an Oracle ROM copy";
  std::filesystem::copy_file(fixture, rom_path_,
                             std::filesystem::copy_options::overwrite_existing);
  ASSERT_OK(manager_->ReloadProjectRom());
  // Model a visible second viewport without a display or an OS window.
  auto& io = ImGui::GetIO();
  io.DisplaySize = ImVec2(800, 600);
  ImGui::NewFrame();
  const auto flags = io.ConfigFlags;
  io.ConfigFlags |= ImGuiConfigFlags_ViewportsEnable;
  absl::Cleanup frame = [&] {
    io.ConfigFlags = flags;
    ImGui::EndFrame();
  };
  const auto opened = Execute({{"command", "workspace.view.open"},
                               {"kind", "room"},
                               {"id", 18},
                               {"placement", "detached"},
                               {"expected", State()}});
  ASSERT_EQ(opened["http_status"], 200) << opened.dump();
  const auto name = manager_->GetWindowManager()->GetWorkspaceWindowName(
      manager_->GetCurrentSessionId(), "dungeon.workbench");
  ImGui::Begin(name.c_str());
  auto* room_window = ImGui::GetCurrentWindow();
  ImGui::End();
  ImGuiViewportP detached_viewport;
  detached_viewport.PlatformHandle = &detached_viewport;
  const auto original_viewport = room_window->Viewport;
  room_window->Viewport = &detached_viewport;
  room_window->Hidden = false;
  absl::Cleanup restore_viewport = [&] {
    room_window->Viewport = original_viewport;
  };
  const auto views = State()["workspace_views"];
  ASSERT_EQ(views.size(), 1u);
  ASSERT_EQ(views[0]["placement"], "detached");
  ASSERT_TRUE(views[0]["visible"].get<bool>());
  auto* dungeon = manager_->GetCurrentEditorSet()->GetDungeonEditor();
  ASSERT_NE(dungeon, nullptr);
  ASSERT_OK(manager_->EnsureEditorAssetsLoaded(EditorType::kOverworld));
  auto* overworld = manager_->GetCurrentEditorSet()->GetOverworldEditor();
  ASSERT_NE(overworld, nullptr);
  const int tile = overworld->overworld().GetMapTiles(0)[2][8];
  const auto before = manager_->GetCurrentRom()->vector();
  for (int version : {1, 2}) {
    SCOPED_TRACE(version);
    const std::string id = "showcase-" + std::to_string(version);
    nlohmann::json packet = {
        {"schema", "yaze.overworld_live_proposal.v" + std::to_string(version)},
        {"id", id},
        {"title", "Showcase packet"},
        {"map_id", 0},
        {"cells",
         {{{"x", 2},
           {"y", 8},
           {"expected", tile},
           {"proposed", tile == 1 ? 2 : 1}}}}};
    if (version == 2) {
      packet["groups"] = {{{"id", "shore"}, {"label", "Shore"}}};
      packet["cells"][0]["group"] = "shore";
    }
    AgentReviewCard card;
    card.proposal_path = id + ".json";
    const auto path = temp_dir_.path / card.proposal_path;
    std::ofstream(path) << packet.dump();
    const auto chips = BuildEffectiveReviewActions(card);
    ASSERT_EQ(chips.size(), 1u);
    ASSERT_OK(manager_->ExecuteAgentShowcaseAction(chips.front()));
    const auto* proposal = overworld->live_proposals().Selected();
    ASSERT_NE(proposal, nullptr);
    EXPECT_EQ(proposal->id, id);
    EXPECT_EQ(proposal->schema_version, version);
    EXPECT_EQ(proposal->packet_sha256,
              core::ComputeSourceArtifactSha256(ReadFile(path)));
    EXPECT_EQ(manager_->GetCurrentEditor(), overworld);
    EXPECT_EQ(dungeon->current_room_id(), 18);
    EXPECT_EQ(overworld->overworld().GetMapTiles(0)[2][8], tile);
    EXPECT_EQ(manager_->GetCurrentRom()->vector(), before);
  }
  // A dungeon overlay opens in the existing room window without taking the
  // main editor away from the selected overworld proposal.
  AgentReviewActionChip overlay;
  overlay.command = "proposal.load";
  overlay.proposal_path = "overlay.json";
  std::ofstream(temp_dir_.path / overlay.proposal_path)
      << R"({"format":"yaze-dungeon-proposal-overlay","version":1,"rooms":[18],"layers":[]})";
  ASSERT_OK(manager_->ExecuteAgentShowcaseAction(overlay));
  EXPECT_EQ(manager_->GetCurrentEditor(), overworld);
  EXPECT_EQ(dungeon->current_room_id(), 18);
}

TEST_F(EditorControlRomSwapTest,
       ProposalDocumentSelectsExactRevisionWithoutApplying) {
  const auto dir = core::ProposalQueueDirectory(*manager_->GetCurrentProject());
  const auto packet = temp_dir_.path / "packet.json";
  std::ofstream(packet)
      << R"({"schema":"yaze.overworld_live_proposal.v1","id":"shore","title":"Shore","map_id":0,"cells":[{"x":2,"y":8,"expected":1,"proposed":2}]})";
  auto row = core::OfferProposalToQueue(dir, packet);
  ASSERT_TRUE(row.ok()) << row.status();
  auto other = nlohmann::json::parse(ReadFile(packet));
  other["id"] = "another";
  const auto other_file = temp_dir_.path / "another.json";
  std::ofstream(other_file) << other.dump();
  ASSERT_TRUE(core::OfferProposalToQueue(dir, other_file).ok());
  const auto link = temp_dir_.path / "Review.yazeproposal";
  const nlohmann::json document = {{"schema", "yaze.proposal-link.v1"},
                                   {"project", project_path_.string()},
                                   {"id", row->id},
                                   {"kind", row->kind},
                                   {"revision", row->revision},
                                   {"sha256", row->revision_sha256}};
  std::ofstream(link) << document.dump();
  auto* panel = dynamic_cast<ProposalInboxPanel*>(
      manager_->GetWindowManager()->GetWindowContent(
          manager_->GetCurrentSessionId(), "proposal.inbox"));
  ASSERT_NE(panel, nullptr);
  ASSERT_OK(manager_->OpenRomOrProject(link.string()));
  EXPECT_TRUE(ProposalInboxPanelTestPeer::Selected(*panel, *row));
  EXPECT_TRUE(manager_->GetWindowManager()->IsProjectViewWindow(
      manager_->GetCurrentSessionId(), "proposal.inbox"));
  ExpectUnchanged();
  EXPECT_EQ(core::LoadProposalQueue(dir)->front().state,
            core::ProposalQueueState::kQueued);
  ASSERT_TRUE(core::SetProposalQueueState(dir, row->kind, row->id,
                                          core::ProposalQueueState::kDismissed,
                                          row->revision_sha256)
                  .ok());
  ASSERT_OK(manager_->OpenRomOrProject(link.string()));
  EXPECT_TRUE(ProposalInboxPanelTestPeer::InHistory(*panel));
  ASSERT_OK(manager_->OpenRomOrProject(other_file.string()));
  EXPECT_FALSE(ProposalInboxPanelTestPeer::InHistory(*panel));
  EXPECT_FALSE(ProposalInboxPanelTestPeer::Selected(*panel, *row));
  manager_->GetCurrentRom()->WriteByte(12, 0x74).IgnoreError();
  ASSERT_OK(manager_->OpenRomOrProject(packet.string()));
  EXPECT_TRUE(ProposalInboxPanelTestPeer::Selected(*panel, *row));
  EXPECT_FALSE(manager_->HasPendingUnsavedSessionAction());
  auto stale = document;
  stale["revision"] = 2;
  std::ofstream(link) << stale.dump();
  EXPECT_FALSE(manager_->OpenRomOrProject(link.string()).ok());
  std::ofstream(packet, std::ios::app) << " ";
  std::ofstream(link) << document.dump();
  EXPECT_FALSE(manager_->OpenRomOrProject(link.string()).ok());
  EXPECT_EQ(manager_->GetCurrentRom()->vector()[12], 0x74);
  const auto unknown = temp_dir_.path / "random.json";
  std::ofstream(unknown) << "{}";
  EXPECT_FALSE(manager_->OpenRomOrProject(unknown.string()).ok());
  EXPECT_EQ(manager_->GetCurrentRom()->filename(), rom_path_.string());
}

TEST_F(EditorControlRomSwapTest,
       ProposalDocumentOpensOtherProjectAndReusesInactiveSession) {
  const auto owner = temp_dir_.path / "other";
  std::filesystem::create_directory(owner);
  const auto descriptor = owner / "project.yaze";
  WriteProjectFile(descriptor, "Second project", candidate_path_);
  project::YazeProject target;
  target.filepath = descriptor.string();
  const auto packet = owner / "row.json";
  std::ofstream(packet)
      << R"({"schema":"yaze.overworld_live_proposal.v1","id":"second","title":"Second project shore","map_id":0,"cells":[{"x":2,"y":8,"expected":1,"proposed":2}]})";
  auto row =
      core::OfferProposalToQueue(core::ProposalQueueDirectory(target), packet);
  ASSERT_TRUE(row.ok()) << row.status();
  nlohmann::json doc = {{"schema", "yaze.proposal-link.v1"},
                        {"project", descriptor.string()},
                        {"id", row->id},
                        {"kind", row->kind},
                        {"revision", row->revision},
                        {"sha256", row->revision_sha256}};
  const auto link = temp_dir_.path / "other.yazeproposal";
  doc["sha256"] = std::string(64, 'a');
  std::ofstream(link) << doc.dump();
  EXPECT_FALSE(manager_->OpenRomOrProject(link.string()).ok());
  EXPECT_EQ(manager_->GetCurrentProject()->filepath, project_path_.string());
  doc["sha256"] = row->revision_sha256;
  std::ofstream(link) << doc.dump();
  manager_.reset();
  manager_ = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager_, renderer_.get());
  manager_->SetAssetLoadMode(AssetLoadMode::kLazy);
  ASSERT_OK(manager_->OpenRomOrProject(link.string()));
  ASSERT_EQ(manager_->GetCurrentProject()->filepath, descriptor.string());
  const auto owner_sid = manager_->GetCurrentSessionId();
  ASSERT_OK(manager_->OpenRomOrProject(project_path_.string()));
  ASSERT_NE(manager_->GetCurrentSessionId(), owner_sid);
  ASSERT_OK(manager_->OpenRomOrProject(link.string()));
  EXPECT_EQ(manager_->GetCurrentSessionId(), owner_sid);
  auto* panel = dynamic_cast<ProposalInboxPanel*>(
      manager_->GetWindowManager()->GetWindowContent(owner_sid,
                                                     "proposal.inbox"));
  ASSERT_NE(panel, nullptr);
  EXPECT_TRUE(ProposalInboxPanelTestPeer::Selected(*panel, *row));
  ASSERT_OK(manager_->OpenRomOrProject(project_path_.string()));
  manager_->GetCurrentRom()->WriteByte(12, 0x73).IgnoreError();
  EXPECT_FALSE(manager_->OpenRomOrProject(link.string()).ok());
  EXPECT_EQ(manager_->GetCurrentProject()->filepath, project_path_.string());
  EXPECT_EQ(manager_->GetCurrentRom()->vector()[12], 0x73);
  EXPECT_FALSE(manager_->HasPendingUnsavedSessionAction());
}

struct BoardState {
  std::mutex mutex;
  std::string list;
  std::vector<std::string> posts;  // "<url> <body>"
  bool offline = false;
};

core::ReviewHttpTransport MockBoard(const std::shared_ptr<BoardState>& state) {
  return [state](std::string_view method, const std::string& url,
                 const std::string& body) -> absl::StatusOr<std::string> {
    std::lock_guard<std::mutex> lock(state->mutex);
    if (state->offline)
      return absl::UnavailableError("connection refused");
    if (method == "POST") {
      state->posts.push_back(url + " " + body);
      return std::string(R"({"ok": true})");
    }
    return state->list;
  };
}

// Pumps the panel until the async board fetch settles.
template <typename Done>
bool PollUntil(ProposalInboxPanel& panel, const project::YazeProject& project,
               Done done) {
  for (int i = 0; i < 300; ++i) {
    ProposalInboxPanelTestPeer::ExpirePoll(panel);
    panel.Poll(&project);
    if (done())
      return true;
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  return false;
}

TEST_F(EditorControlRomSwapTest,
       ProposalInboxCountsATwinOnceAndApprovesThroughTheBoard) {
  const auto& project = *manager_->GetCurrentProject();
  const auto directory = core::ProposalQueueDirectory(project);
  const auto path = temp_dir_.path / "packet.json";
  nlohmann::json bytes = {
      {"schema", "yaze.overworld_live_proposal.v1"},
      {"id", "shore"},
      {"title", "Shore"},
      {"map_id", 0},
      {"cells", {{{"x", 2}, {"y", 8}, {"expected", 1}, {"proposed", 2}}}}};
  std::ofstream(path) << bytes.dump();
  auto offered = core::OfferProposalToQueue(directory, path);
  ASSERT_TRUE(offered.ok()) << offered.status();

  auto board = std::make_shared<BoardState>();
  board->list = R"json({
    "schema": "yaze.review_item_list.v2", "waiting": 2,
    "items": [
      {"id": "shore-board", "board_id": "shore-board", "title": "Shore",
       "state": "waiting", "waiting": true, "proposal_ids": ["shore"],
       "primary_proposal_id": "shore", "changes": ["map $00 shore"]},
      {"id": "board-only", "board_id": "board-only", "title": "Board only",
       "state": "waiting", "waiting": true, "proposal_ids": []}]})json";
  SetPlanningBoardUrl("http://127.0.0.1:55260");
  const absl::Cleanup board_off = [] {
    SetPlanningBoardUrl("off");
  };
  ProposalInboxPanel::Actions actions;
  actions.board_http = MockBoard(board);
  ProposalInboxPanel panel(std::move(actions));
  panel.Poll(&project, true);
  ASSERT_TRUE(
      PollUntil(panel, project, [&] { return panel.board_connected(); }));
  // The queue row and its board twin are one waiting item; the board-only
  // item is the second.
  EXPECT_EQ(panel.pending_count(), 2);

  // Approve routes to the board's verdict API, not the local ledger.
  using Action = ProposalInboxPanelTestPeer::Action;
  ASSERT_OK(ProposalInboxPanelTestPeer::Act(panel, *offered, Action::kApprove));
  {
    std::lock_guard<std::mutex> lock(board->mutex);
    ASSERT_EQ(board->posts.size(), 1u);
    EXPECT_EQ(board->posts[0],
              "http://127.0.0.1:55260/api/review-items/shore-board/decide "
              R"({"decision":"approve","require_explicit_answers":true})");
  }
  EXPECT_FALSE(core::LoadProposalMergeDecisions(directory)->count(
      std::make_tuple(offered->kind, offered->id, offered->revision,
                      offered->revision_sha256)));

  // An unreachable board falls back to the local queue without an error.
  {
    std::lock_guard<std::mutex> lock(board->mutex);
    board->offline = true;
  }
  panel.Poll(&project, true);
  ASSERT_TRUE(
      PollUntil(panel, project, [&] { return !panel.board_connected(); }));
  EXPECT_EQ(panel.pending_count(), 1);
}

// Board list with one waiting item (`shore-board`) linked to queue row
// `shore`.
std::string LinkedBoardList(const std::string& extra_fields,
                            const char* state = "waiting",
                            bool waiting = true) {
  return std::string(R"json({
    "schema": "yaze.review_item_list.v2", "waiting": )json") +
         (waiting ? "1" : "0") +
         R"json(,
    "items": [
      {"id": "shore-board", "board_id": "shore-board", "title": "Shore",
       "state": ")json" +
         state + R"json(", "waiting": )json" + (waiting ? "true" : "false") +
         R"json(, "proposal_ids": ["shore"], "primary_proposal_id": "shore",
       "updated_at": "2026-11-27T01:00:00Z",
       "rom_diff": {"candidate_sha256": "cafe0000cafe0000"},
       "tech_notes": {"board_sha256": "abcdef0123456789",
                      "board_revision": 3, "proposal_revision": 1},
       "changes": ["map $00 shore"])json" +
         extra_fields + "}]}";
}

TEST_F(EditorControlRomSwapTest,
       ProposalInboxBoardAcceptGuardsChoicesAndStaleItems) {
  const auto& project = *manager_->GetCurrentProject();
  const auto directory = core::ProposalQueueDirectory(project);
  const auto path = temp_dir_.path / "packet.json";
  nlohmann::json bytes = {
      {"schema", "yaze.overworld_live_proposal.v1"},
      {"id", "shore"},
      {"title", "Shore"},
      {"map_id", 0},
      {"cells", {{{"x", 2}, {"y", 8}, {"expected", 1}, {"proposed", 2}}}}};
  std::ofstream(path) << bytes.dump();
  auto offered = core::OfferProposalToQueue(directory, path);
  ASSERT_TRUE(offered.ok()) << offered.status();

  auto board = std::make_shared<BoardState>();
  auto conflict = std::make_shared<std::atomic<bool>>(false);
  auto opened = std::make_shared<std::vector<std::string>>();
  board->list = LinkedBoardList(R"json(, "questions": [{"id": "q1"}])json");
  SetPlanningBoardUrl("http://127.0.0.1:55260");
  const absl::Cleanup board_off = [] {
    SetPlanningBoardUrl("off");
  };
  ProposalInboxPanel::Actions actions;
  const auto mock = MockBoard(board);
  actions.board_http =
      [mock, conflict](std::string_view method, const std::string& url,
                       const std::string& body) -> absl::StatusOr<std::string> {
    if (method == "POST" && conflict->load()) {
      return absl::FailedPreconditionError(
          "This review changed since you opened it.");
    }
    return mock(method, url, body);
  };
  actions.open_url = [opened](const std::string& url) {
    opened->push_back(url);
    return true;
  };
  ProposalInboxPanel panel(std::move(actions));
  panel.Poll(&project, true);
  ASSERT_TRUE(
      PollUntil(panel, project, [&] { return panel.board_connected(); }));
  ASSERT_OK(panel.SelectRevision(*offered));

  auto& io = ImGui::GetIO();
  io.DisplaySize = ImVec2(1024, 768);
  io.DeltaTime = 1.0f / 60.0f;
  const auto draw = [&] {
    ImGui::NewFrame();
    ImGui::SetNextWindowSize(ImVec2(450, 680), ImGuiCond_Always);
    ImGui::Begin("Queue test");
    panel.Draw(nullptr);
    ImGui::End();
    ImGui::Render();
  };
  const auto detail_window = [&] {
    ImGuiWindow* detail = nullptr;
    constexpr std::string_view kPrefix = "Queue test/##proposal-detail";
    for (auto* window : ImGui::GetCurrentContext()->Windows) {
      const std::string_view name(window->Name);
      if (name.find(kPrefix) == 0 &&
          name.find('/', std::string_view("Queue test/").size()) ==
              std::string_view::npos)
        detail = window;
    }
    return detail;
  };
  const auto posts = [&] {
    std::lock_guard<std::mutex> lock(board->mutex);
    return board->posts;
  };
  draw();
  const auto* detail = detail_window();
  ASSERT_NE(detail, nullptr);
  const auto seed = ImHashStr(offered->id.c_str(), 0,
                              ImHashStr(offered->kind.c_str(), 0, detail->ID));

  // 1. A multi-choice item never accepts in one click: Accept is replaced by
  // "Choose on board…", which opens the decision form and posts nothing.
  EXPECT_EQ(ProposalInboxPanelTestPeer::FirstBoardQuestionCount(panel), 1);
  ImGui::ActivateItemByID(ImHashStr("Choose on board…", 0, seed));
  draw();
  ASSERT_EQ(opened->size(), 1u);
  EXPECT_EQ(opened->front(), "http://127.0.0.1:55260/reviews#item=shore-board");
  EXPECT_TRUE(posts().empty());

  // 2. Without choices Accept carries what the reviewer saw. A 409 shows the
  // board's message and asks for a refresh.
  {
    std::lock_guard<std::mutex> lock(board->mutex);
    board->list = LinkedBoardList("");
  }
  panel.Poll(&project, true);
  ASSERT_TRUE(PollUntil(panel, project, [&] {
    return ProposalInboxPanelTestPeer::FirstBoardQuestionCount(panel) == 0;
  }));
  draw();
  conflict->store(true);
  ImGui::ActivateItemByID(ImHashStr("Accept", 0, seed));
  draw();
  EXPECT_NE(ProposalInboxPanelTestPeer::ActionError(panel).find("changed"),
            std::string::npos);
  EXPECT_TRUE(ProposalInboxPanelTestPeer::BoardRefreshRequested(panel));
  EXPECT_TRUE(posts().empty());  // The refused POST never reached the mock.
  conflict->store(false);
  ImGui::ActivateItemByID(ImHashStr("Accept", 0, seed));
  draw();
  const auto sent = posts();
  ASSERT_EQ(sent.size(), 1u);
  const std::string url_prefix =
      "http://127.0.0.1:55260/api/review-items/shore-board/decide ";
  ASSERT_EQ(sent[0].rfind(url_prefix, 0), 0u);
  EXPECT_EQ(nlohmann::json::parse(sent[0].substr(url_prefix.size())),
            nlohmann::json::parse(R"json({
              "decision": "approve",
              "expected_updated_at": "2026-11-27T01:00:00Z",
              "expected_board_sha256": "abcdef0123456789",
              "expected_candidate_sha256": "cafe0000cafe0000",
              "require_explicit_answers": true})json"));
}

TEST_F(EditorControlRomSwapTest,
       ProposalInboxLinkedKeepForLaterRoutesThroughTheBoard) {
  const auto& project = *manager_->GetCurrentProject();
  const auto directory = core::ProposalQueueDirectory(project);
  const auto path = temp_dir_.path / "packet.json";
  nlohmann::json bytes = {
      {"schema", "yaze.overworld_live_proposal.v1"},
      {"id", "shore"},
      {"title", "Shore"},
      {"map_id", 0},
      {"cells", {{{"x", 2}, {"y", 8}, {"expected", 1}, {"proposed", 2}}}}};
  std::ofstream(path) << bytes.dump();
  auto offered = core::OfferProposalToQueue(directory, path);
  ASSERT_TRUE(offered.ok()) << offered.status();

  auto board = std::make_shared<BoardState>();
  board->list = LinkedBoardList("");
  SetPlanningBoardUrl("http://127.0.0.1:55260");
  const absl::Cleanup board_off = [] {
    SetPlanningBoardUrl("off");
  };
  ProposalInboxPanel::Actions actions;
  actions.board_http = MockBoard(board);
  ProposalInboxPanel panel(std::move(actions));
  panel.Poll(&project, true);
  ASSERT_TRUE(
      PollUntil(panel, project, [&] { return panel.board_connected(); }));
  EXPECT_EQ(panel.pending_count(), 1);
  ASSERT_OK(panel.SelectRevision(*offered));

  auto& io = ImGui::GetIO();
  io.DisplaySize = ImVec2(1024, 768);
  io.DeltaTime = 1.0f / 60.0f;
  const auto draw = [&] {
    ImGui::NewFrame();
    ImGui::SetNextWindowSize(ImVec2(450, 680), ImGuiCond_Always);
    ImGui::Begin("Queue test");
    panel.Draw(nullptr);
    ImGui::End();
    ImGui::Render();
  };
  draw();
  ImGuiWindow* detail = nullptr;
  constexpr std::string_view kPrefix = "Queue test/##proposal-detail";
  for (auto* window : ImGui::GetCurrentContext()->Windows) {
    const std::string_view name(window->Name);
    if (name.find(kPrefix) == 0 &&
        name.find('/', std::string_view("Queue test/").size()) ==
            std::string_view::npos)
      detail = window;
  }
  ASSERT_NE(detail, nullptr);
  const auto seed = ImHashStr(offered->id.c_str(), 0,
                              ImHashStr(offered->kind.c_str(), 0, detail->ID));
  ImGui::ActivateItemByID(ImHashStr(ICON_MD_MORE_HORIZ "##actions", 0, seed));
  draw();
  draw();
  ImGuiWindow* popup = nullptr;
  for (auto* window : ImGui::GetCurrentContext()->Windows)
    if (window->Active && std::string_view(window->Name).find("##Popup_") == 0)
      popup = window;
  ASSERT_NE(popup, nullptr);
  ImGui::ActivateItemByID(ImHashStr("Keep for later", 0, popup->ID));
  draw();

  // The linked row goes through the board's authoritative decision, not the
  // local ledger alone.
  {
    std::lock_guard<std::mutex> lock(board->mutex);
    ASSERT_EQ(board->posts.size(), 1u);
    EXPECT_EQ(board->posts[0],
              "http://127.0.0.1:55260/api/review-items/shore-board/decide "
              R"({"decision":"later"})");
  }
  const auto local = core::LoadProposalQueue(directory);
  ASSERT_TRUE(local.ok());
  for (const auto& entry : *local) {
    if (entry.id == offered->id)
      EXPECT_EQ(entry.state, core::ProposalQueueState::kQueued);
  }
  // The board now reports the item as Later; the refresh drops Waiting.
  {
    std::lock_guard<std::mutex> lock(board->mutex);
    board->list = LinkedBoardList("", "later", /*waiting=*/false);
  }
  ASSERT_TRUE(
      PollUntil(panel, project, [&] { return panel.pending_count() == 0; }));
}

TEST_F(EditorControlRomSwapTest, ProposalsDrawerOpensTheProposalInbox) {
  auto* drawers = manager_->right_drawer_manager();
  ASSERT_NE(drawers, nullptr);
  drawers->OpenDrawer(RightDrawerManager::DrawerType::kProposals);
  EXPECT_EQ(drawers->GetActiveDrawer(),
            RightDrawerManager::DrawerType::kProposals);
  EXPECT_FALSE(manager_->GetWindowManager()->IsWindowOpen(
      manager_->GetCurrentSessionId(), "proposal.inbox"));
  manager_->OpenProposalInbox();
  EXPECT_TRUE(manager_->GetWindowManager()->IsWindowOpen(
      manager_->GetCurrentSessionId(), "proposal.inbox"));
}

TEST_F(EditorControlRomSwapTest,
       ProposalInboxTracksQuietOffersAndHistoryWithoutNavigation) {
  using Action = ProposalInboxPanelTestPeer::Action;
  const auto& project = *manager_->GetCurrentProject();
  const auto directory = core::ProposalQueueDirectory(project);
  auto* panel = dynamic_cast<ProposalInboxPanel*>(
      manager_->GetWindowManager()->GetWindowContent(
          manager_->GetCurrentSessionId(), "proposal.inbox"));
  ASSERT_NE(panel, nullptr);
  panel->Poll(&project, true);
  ASSERT_EQ(panel->pending_count(), 0);
  const auto* previous = manager_->GetCurrentEditor();
  const auto path = temp_dir_.path / "packet.json";
  nlohmann::json bytes = {
      {"schema", "yaze.overworld_live_proposal.v1"},
      {"id", "shore"},
      {"title", "Shore"},
      {"map_id", 0},
      {"cells", {{{"x", 2}, {"y", 8}, {"expected", 1}, {"proposed", 2}}}}};
  std::ofstream(path) << bytes.dump();
  auto offered = core::OfferProposalToQueue(directory, path);
  ASSERT_TRUE(offered.ok()) << offered.status();
  panel->Poll(&project);
  EXPECT_EQ(panel->pending_count(), 0);  // A steady frame does no directory IO.
  ProposalInboxPanelTestPeer::ExpirePoll(*panel);
  panel->Poll(&project);
  EXPECT_EQ(panel->pending_count(), 1);
  EXPECT_EQ(manager_->GetCurrentEditor(), previous);
  auto act = [&](Action action, core::ProposalQueueState expected) {
    auto before = core::LoadProposalQueue(directory);
    ASSERT_TRUE(before.ok());
    ASSERT_EQ(before->size(), 1u);
    ASSERT_OK(ProposalInboxPanelTestPeer::Act(*panel, before->front(), action));
    panel->Poll(&project);
    auto after = core::LoadProposalQueue(directory);
    ASSERT_TRUE(after.ok());
    EXPECT_EQ(after->front().state, expected);
  };
  act(Action::kLater, core::ProposalQueueState::kLater);
  EXPECT_EQ(panel->pending_count(), 1);
  act(Action::kDismiss, core::ProposalQueueState::kDismissed);
  EXPECT_EQ(panel->pending_count(), 0);
  act(Action::kRestore, core::ProposalQueueState::kQueued);
  bytes["cells"][0]["proposed"] = 3;
  std::ofstream(path) << bytes.dump();
  EXPECT_FALSE(
      ProposalInboxPanelTestPeer::Act(*panel, *offered, Action::kOpen).ok());
  auto new_revision = core::OfferProposalToQueue(directory, path);
  ASSERT_TRUE(new_revision.ok());
  EXPECT_FALSE(
      ProposalInboxPanelTestPeer::Act(*panel, *offered, Action::kDismiss).ok());
  EXPECT_EQ(core::LoadProposalQueue(directory)->front().state,
            core::ProposalQueueState::kQueued);
  EXPECT_EQ(manager_->GetCurrentEditor(), previous);
  ExpectUnchanged();
}

TEST_F(EditorControlRomSwapTest,
       ProposalInboxComparesMatchingWholeRomWithoutApplyingDraft) {
  const auto& project = *manager_->GetCurrentProject();
  const auto dir = core::ProposalQueueDirectory(project);
  const auto packet = temp_dir_.path / "packet";
  const auto draft = packet / "Draft.yazeproj";
  std::filesystem::create_directories(draft);
  std::ofstream(draft / "project.yaze") << "[files]\nrom_filename=room.sfc\n";
  std::filesystem::copy_file(candidate_path_, draft / "room.sfc");
  std::filesystem::copy_file(candidate_path_, packet / "baseline.rom");
  std::ofstream(packet / "baseline.json") << "{}";
  std::ofstream(packet / "baseline-files.json") << "{}";
  const auto inventory = core::ComputeSourceArtifactSha256("{}");
  const nlohmann::json manifest = {
      {"schema", "yaze.proposal-workbench.v1"},
      {"proposal_id", "treasury"},
      {"domain", "dungeon"},
      {"target", 54},
      {"graphics_entrance_slot", 0x31},
      {"draft_project", "Draft.yazeproj"},
      {"rom", "room.sfc"},
      {"references", nlohmann::json::array()},
      {"baseline_rom_sha256",
       core::ComputeSourceArtifactSha256(ReadFile(candidate_path_))},
      {"baseline_inventory_sha256", inventory},
      {"baseline_files_inventory_sha256", inventory}};
  std::ofstream(packet / "proposal.json") << manifest.dump();
  const auto room = core::OfferProposalToQueue(dir, packet);
  ASSERT_TRUE(room.ok()) << room.status();
  const auto whole =
      core::OfferPrivateRomToQueue(dir, rom_path_, candidate_path_);
  ASSERT_TRUE(whole.ok()) << whole.status();
  auto* panel = dynamic_cast<ProposalInboxPanel*>(
      manager_->GetWindowManager()->GetWindowContent(
          manager_->GetCurrentSessionId(), "proposal.inbox"));
  ASSERT_NE(panel, nullptr);
  panel->Poll(&project, true);
  ASSERT_OK(panel->SelectRevision(*room));

  auto& io = ImGui::GetIO();
  io.DisplaySize = ImVec2(1024, 768);
  io.DeltaTime = 1.0f / 60.0f;
  const auto draw = [&] {
    ImGui::NewFrame();
    ImGui::SetNextWindowSize(ImVec2(450, 680), ImGuiCond_Always);
    ImGui::Begin("Queue test");
    panel->Draw(nullptr);
    ImGui::End();
    manager_->DrawPrivateRomDiffForReview();
    ImGui::Render();
  };
  draw();
  ImGuiWindow* detail = nullptr;
  constexpr std::string_view kDetailPrefix = "Queue test/##proposal-detail";
  for (auto* window : ImGui::GetCurrentContext()->Windows) {
    const std::string_view name(window->Name);
    // The detail pane itself, not a child window opened inside it (a
    // multiline note field is named "<detail>/##note-to-agent_...").
    if (name.find(kDetailPrefix) == 0 &&
        name.find('/', std::string_view("Queue test/").size()) ==
            std::string_view::npos)
      detail = window;
  }
  ASSERT_NE(detail, nullptr);
  const auto row_seed = ImHashStr(room->id.c_str(), 0,
                                  ImHashStr(room->kind.c_str(), 0, detail->ID));
  const auto click_compare = [&] {
    ImGui::ActivateItemByID(ImHashStr("Compare whole ROM", 0, row_seed));
    draw();
  };
  constexpr char view_name[] = "Private ROM comparison###PrivateRomComparison";

  // A saved file edit after the offer invalidates the shortcut.
  std::ofstream(draft / "notes.txt") << "new room notes";
  click_compare();
  EXPECT_EQ(ImGui::FindWindowByName(view_name), nullptr);
  std::filesystem::remove(draft / "notes.txt");

  // A new matching offer after drawing makes the cached relationship ambiguous.
  core::ProposalQueueMetadata other_meta;
  other_meta.id = "second-baseline";
  const auto other =
      core::OfferPrivateRomToQueue(dir, rom_path_, candidate_path_, other_meta);
  ASSERT_TRUE(other.ok()) << other.status();
  click_compare();
  EXPECT_EQ(ImGui::FindWindowByName(view_name), nullptr);
  ASSERT_TRUE(core::SetProposalQueueState(dir, other->kind, other->id,
                                          core::ProposalQueueState::kDismissed,
                                          other->revision_sha256)
                  .ok());
  panel->Poll(&project, true);
  click_compare();
  EXPECT_NE(ImGui::FindWindowByName(view_name), nullptr);
  const auto entries = core::LoadProposalQueue(dir);
  ASSERT_TRUE(entries.ok());
  for (const auto& entry : *entries) {
    if (entry.kind == room->kind && entry.id == room->id)
      EXPECT_EQ(entry.state, core::ProposalQueueState::kQueued);
    if (entry.kind == whole->kind && entry.id == whole->id)
      EXPECT_EQ(entry.state, core::ProposalQueueState::kInReview);
  }
  panel->Poll(&project, true);
  ASSERT_OK(panel->SelectRevision(*whole));
  draw();
  const auto whole_seed = ImHashStr(
      whole->id.c_str(), 0, ImHashStr(whole->kind.c_str(), 0, detail->ID));
  const auto decision_file = core::ProposalMergeDecisionFile(dir);
  EXPECT_FALSE(std::filesystem::exists(decision_file));
  ImGui::ActivateItemByID(ImHashStr("Accept", 0, whole_seed));
  draw();
  auto decisions = core::LoadProposalMergeDecisions(dir);
  ASSERT_TRUE(decisions.ok());
  const auto* granted = core::FindProposalMergeDecision(*decisions, *whole);
  ASSERT_NE(granted, nullptr);
  EXPECT_TRUE(granted->approved);
  EXPECT_EQ(core::FindProposalMergeDecision(*decisions, *room), nullptr);
  panel->OnClose();
  panel->Poll(&project, true);
  draw();
  ImGui::ActivateItemByID(ImHashStr("Withdraw approval", 0, whole_seed));
  draw();
  decisions = core::LoadProposalMergeDecisions(dir);
  ASSERT_TRUE(decisions.ok());
  const auto* withdrawn = core::FindProposalMergeDecision(*decisions, *whole);
  ASSERT_NE(withdrawn, nullptr);
  EXPECT_FALSE(withdrawn->approved);
  ExpectUnchanged();
}

TEST_F(EditorControlRomSwapTest,
       ProposalInboxAppliesOnlyTheReviewedOverworldRevision) {
  using Action = ProposalInboxPanelTestPeer::Action;
  const char* fixture = std::getenv("YAZE_TEST_ROM_OOS");
  if (!fixture || !*fixture)
    GTEST_SKIP() << "Set YAZE_TEST_ROM_OOS to an Oracle ROM copy";
  std::filesystem::copy_file(fixture, rom_path_,
                             std::filesystem::copy_options::overwrite_existing);
  ASSERT_OK(manager_->ReloadProjectRom());
  ASSERT_OK(manager_->EnsureEditorAssetsLoaded(EditorType::kOverworld));
  auto* world = manager_->GetCurrentEditorSet()->GetEditorAs<OverworldEditor>(
      EditorType::kOverworld);
  auto& tile = world->overworld().GetMapTiles(0)[2][8];
  const int old = tile;
  const int next = old == 1 ? 2 : 1;
  const auto path = temp_dir_.path / "shore.json";
  std::ofstream(path)
      << nlohmann::json(
             {{"schema", "yaze.overworld_live_proposal.v1"},
              {"id", "shore"},
              {"title", "Shore path"},
              {"map_id", 0},
              {"cells",
               {{{"x", 2}, {"y", 8}, {"expected", old}, {"proposed", next}}}}})
             .dump();
  const auto& project = *manager_->GetCurrentProject();
  const auto directory = core::ProposalQueueDirectory(project);
  auto row = core::OfferProposalToQueue(directory, path);
  ASSERT_TRUE(row.ok()) << row.status();
  manager_->OpenProposalInbox();
  EXPECT_TRUE(manager_->GetWindowManager()->IsProjectViewWindow(
      manager_->GetCurrentSessionId(), "proposal.inbox"));
  EXPECT_FALSE(manager_->GetWindowManager()->IsWindowPinned(
      manager_->GetCurrentSessionId(), "proposal.inbox"));
  auto* panel = dynamic_cast<ProposalInboxPanel*>(
      manager_->GetWindowManager()->GetWindowContent(
          manager_->GetCurrentSessionId(), "proposal.inbox"));
  ASSERT_NE(panel, nullptr);
  EXPECT_FALSE(
      ProposalInboxPanelTestPeer::Act(*panel, *row, Action::kApply).ok());
  ASSERT_OK(ProposalInboxPanelTestPeer::Act(*panel, *row, Action::kOpen));
  ASSERT_EQ(tile, old);
  auto reviewed = core::LoadProposalQueue(directory);
  ASSERT_TRUE(reviewed.ok());
  ASSERT_EQ(reviewed->front().state, core::ProposalQueueState::kInReview);
  tile = old != 7 && next != 7 ? 7 : 8;
  EXPECT_FALSE(
      ProposalInboxPanelTestPeer::Act(*panel, reviewed->front(), Action::kApply)
          .ok());
  EXPECT_EQ(core::LoadProposalQueue(directory)->front().state,
            core::ProposalQueueState::kInReview);
  tile = old;
  ASSERT_OK(ProposalInboxPanelTestPeer::Act(*panel, reviewed->front(),
                                            Action::kApply));
  EXPECT_EQ(tile, next);
  EXPECT_EQ(core::LoadProposalQueue(directory)->front().state,
            core::ProposalQueueState::kApplied);
  EXPECT_EQ(ReadFile(rom_path_), ReadFile(fixture));
}

TEST_F(EditorControlRomSwapTest, WorkflowActionRefreshCacheSkipsSteadyFrames) {
  manager_->RefreshWorkflowActionsIfChanged();
  const int baseline = manager_->workflow_refresh_count_for_test();
  EXPECT_GT(baseline, 0);
  for (int i = 0; i < 10; ++i) {
    manager_->RefreshWorkflowActionsIfChanged();
  }
  EXPECT_EQ(manager_->workflow_refresh_count_for_test(), baseline);
}

TEST_F(EditorControlRomSwapTest,
       LiveNavigationAndWallKitPreviewAreReadOnlyOnRom) {
  const char* fixture = std::getenv("YAZE_TEST_ROM_OOS");
  if (!fixture || !*fixture) {
    GTEST_SKIP() << "Set YAZE_TEST_ROM_OOS to an Oracle ROM copy";
  }
  std::filesystem::copy_file(fixture, rom_path_,
                             std::filesystem::copy_options::overwrite_existing);
  ASSERT_OK(manager_->ReloadProjectRom());
  const auto rom_bytes_before = manager_->GetCurrentRom()->vector();
  const std::string rom_file_before = ReadFile(rom_path_);

  const auto ow_resp = Execute({{"command", "overworld.select"},
                                {"map_id", 2},
                                {"tile_x", 10},
                                {"tile_y", 12}});
  ASSERT_EQ(ow_resp["http_status"], 200) << ow_resp.dump();
  EXPECT_EQ(ow_resp["current_map_id"], 2);

  const auto gfx_resp =
      Execute({{"command", "graphics.select"}, {"sheet_id", 10}});
  ASSERT_EQ(gfx_resp["http_status"], 200) << gfx_resp.dump();
  EXPECT_EQ(gfx_resp["current_sheet_id"], 10);

  const auto spr_resp =
      Execute({{"command", "sprite.select"}, {"sprite_id", 5}});
  ASSERT_EQ(spr_resp["http_status"], 200) << spr_resp.dump();
  EXPECT_EQ(spr_resp["selected_sprite_id"], 5);

  const auto wk_prev = Execute(
      {{"command", "wall_kit.preview"}, {"room_id", 0x12}, {"profile_id", 1}});
  ASSERT_EQ(wk_prev["http_status"], 200) << wk_prev.dump();
  EXPECT_TRUE(wk_prev["read_only"].get<bool>());
  EXPECT_FALSE(wk_prev["room_dirty"].get<bool>());
  EXPECT_EQ(wk_prev["preview_mode"], "forced");
  EXPECT_EQ(wk_prev["profile_id"], 1);

  auto* dungeon = manager_->GetCurrentEditorSet()->GetDungeonEditor();
  ASSERT_NE(dungeon, nullptr);
  EXPECT_EQ(dungeon->rooms()[0x12].wall_kit_preview_mode(),
            zelda3::Room::WallKitPreviewMode::kForcedProfile);

  const auto wk_clear = Execute(
      {{"command", "wall_kit.preview"}, {"room_id", 0x12}, {"clear", true}});
  ASSERT_EQ(wk_clear["http_status"], 200) << wk_clear.dump();
  EXPECT_TRUE(wk_clear["cleared"].get<bool>());
  EXPECT_EQ(dungeon->rooms()[0x12].wall_kit_preview_mode(),
            zelda3::Room::WallKitPreviewMode::kAuto);
  EXPECT_EQ(wk_clear["preview_mode"], "auto");
  EXPECT_FALSE(wk_clear.contains("profile_id"));
  EXPECT_FALSE(wk_clear["room_dirty"].get<bool>());

  EXPECT_EQ(manager_->GetCurrentRom()->vector(), rom_bytes_before);
  EXPECT_EQ(ReadFile(rom_path_), rom_file_before);
}

TEST_F(EditorControlRomSwapTest, FocusedViewAndDockedPlacementContracts) {
  EXPECT_EQ(EditorManager::ProjectViewKey(
                "room", 18, EditorManager::ProjectViewMode::kFocused),
            "dungeon.room.18");
  EXPECT_EQ(EditorManager::ProjectViewKey(
                "map", 2, EditorManager::ProjectViewMode::kFocused),
            "overworld.map.2");
  EXPECT_EQ(EditorManager::ProjectViewKey(
                "sheet", 10, EditorManager::ProjectViewMode::kFocused),
            "graphics.sheet.10");
  EXPECT_EQ(EditorManager::ProjectViewKey(
                "room", 18, EditorManager::ProjectViewMode::kWorkbench),
            "room");

  for (const auto& bad : std::vector<nlohmann::json>{
           {{"command", "workspace.view.open"},
            {"kind", "room"},
            {"id", 18},
            {"mode", "bogus"},
            {"expected", State()}},
           {{"command", "dungeon.select"}, {"room", 18}, {"mode", "bogus"}},
           {{"command", "dungeon.select"},
            {"room", 18},
            {"placement", "floating"}},
           {{"command", "overworld.select"}, {"map_id", 2}, {"mode", "bogus"}},
           {{"command", "overworld.select"},
            {"map_id", 2},
            {"placement", "floating"}},
       }) {
    const auto resp = Execute(bad);
    EXPECT_EQ(resp["http_status"], 400) << bad.dump() << " -> " << resp.dump();
  }

  ASSERT_EQ(ImGui::GetIO().ConfigFlags & ImGuiConfigFlags_ViewportsEnable, 0);
  const auto detached_blocked = Execute({{"command", "workspace.view.open"},
                                         {"kind", "room"},
                                         {"id", 18},
                                         {"placement", "detached"},
                                         {"expected", State()}});
  EXPECT_EQ(detached_blocked["http_status"], 409);

  const auto docked_attempt = Execute({{"command", "workspace.view.open"},
                                       {"kind", "room"},
                                       {"id", 18},
                                       {"placement", "docked"},
                                       {"mode", "focused"},
                                       {"expected", State()}});
  EXPECT_NE(docked_attempt["error"], "Native editor windows are disabled");

  const char* fixture = std::getenv("YAZE_TEST_ROM_OOS");
  if (!fixture || !*fixture) {
    return;
  }

  std::filesystem::copy_file(fixture, rom_path_,
                             std::filesystem::copy_options::overwrite_existing);
  ASSERT_OK(manager_->ReloadProjectRom());

  const auto room18_workbench =
      Execute({{"command", "dungeon.select"}, {"room", 18}});
  ASSERT_EQ(room18_workbench["http_status"], 200) << room18_workbench.dump();
  EXPECT_EQ(room18_workbench["room"].get<int>(), 18);
  EXPECT_EQ(room18_workbench["mode"].get<std::string>(), "workbench");

  // The wall-kit preview above opens the workbench. Close it so this check
  // proves the focused room view does not open that panel.
  manager_->GetWindowManager()->CloseWindow(manager_->GetCurrentSessionId(),
                                            "dungeon.workbench");
  const auto room18 = Execute({{"command", "dungeon.select"},
                               {"room", 18},
                               {"mode", "focused"},
                               {"placement", "docked"}});
  ASSERT_EQ(room18["http_status"], 200) << room18.dump();
  EXPECT_EQ(room18["room"].get<int>(), 18);
  EXPECT_EQ(room18["panel"], "dungeon.room.18");
  EXPECT_FALSE(manager_->GetWindowManager()->IsWindowOpen(
      manager_->GetCurrentSessionId(), "dungeon.workbench"));
  EXPECT_TRUE(manager_->GetWindowManager()->IsWindowOpen(
      manager_->GetCurrentSessionId(), "dungeon.room.18"));

  const auto room20 = Execute({{"command", "dungeon.select"},
                               {"room", 20},
                               {"mode", "focused"},
                               {"placement", "docked"}});
  ASSERT_EQ(room20["http_status"], 200) << room20.dump();
  EXPECT_EQ(room20["panel"], "dungeon.room.20");
  EXPECT_TRUE(manager_->GetWindowManager()->IsWindowOpen(
      manager_->GetCurrentSessionId(), "dungeon.room.18"));
  EXPECT_TRUE(manager_->GetWindowManager()->IsWindowOpen(
      manager_->GetCurrentSessionId(), "dungeon.room.20"));

  // The workbench map select above opens the canvas. Close it so this check
  // proves the focused map view does not open that panel.
  manager_->GetWindowManager()->CloseWindow(manager_->GetCurrentSessionId(),
                                            "overworld.canvas");
  const auto map2 = Execute({{"command", "overworld.select"},
                             {"map_id", 2},
                             {"mode", "focused"},
                             {"placement", "docked"}});
  ASSERT_EQ(map2["http_status"], 200) << map2.dump();
  EXPECT_EQ(map2["current_map_id"].get<int>(), 2);
  EXPECT_EQ(map2["panel"], "overworld.map.2");
  EXPECT_FALSE(manager_->GetWindowManager()->IsWindowOpen(
      manager_->GetCurrentSessionId(), "overworld.canvas"));
  EXPECT_TRUE(manager_->GetWindowManager()->IsWindowOpen(
      manager_->GetCurrentSessionId(), "overworld.map.2"));

  const auto sheet10 = Execute({{"command", "workspace.view.open"},
                                {"kind", "sheet"},
                                {"id", 10},
                                {"mode", "focused"},
                                {"placement", "docked"},
                                {"expected", State()}});
  ASSERT_EQ(sheet10["http_status"], 200) << sheet10.dump();

  const auto views = State()["workspace_views"];
  EXPECT_GE(views.size(), 4u);
}

TEST_F(EditorControlRomSwapTest,
       DungeonSelectMultiRoomOpensModularWorkspacesWithoutAutoSelector) {
  for (const auto& bad : std::vector<nlohmann::json>{
           {{"command", "dungeon.select"}, {"rooms", nlohmann::json::array()}},
           {{"command", "dungeon.select"}, {"rooms", {1, 2, 3, 4, 5}}},
           {{"command", "dungeon.select"}, {"room", 1}, {"rooms", {1, 2}}},
       }) {
    const auto resp = Execute(bad);
    EXPECT_EQ(resp["http_status"], 400) << bad.dump() << " -> " << resp.dump();
  }

  const char* fixture = std::getenv("YAZE_TEST_ROM_OOS");
  if (!fixture || !*fixture) {
    return;
  }

  std::filesystem::copy_file(fixture, rom_path_,
                             std::filesystem::copy_options::overwrite_existing);
  ASSERT_OK(manager_->ReloadProjectRom());

  const auto resp = Execute({{"command", "dungeon.select"},
                             {"rooms", {2, 5, 7}},
                             {"mode", "focused"}});
  ASSERT_EQ(resp["http_status"], 200) << resp.dump();
  EXPECT_EQ(resp["room"].get<int>(), 2);
  EXPECT_EQ(resp["rooms"], nlohmann::json::array({2, 5, 7}));
  EXPECT_EQ(resp["mode"], "focused");
  EXPECT_FALSE(resp["open_selector"].get<bool>());

  const size_t sid = manager_->GetCurrentSessionId();
  EXPECT_FALSE(
      manager_->GetWindowManager()->IsWindowOpen(sid, "dungeon.workbench"));
  EXPECT_FALSE(manager_->GetWindowManager()->IsWindowOpen(
      sid, "dungeon.object_selector"));
  EXPECT_TRUE(
      manager_->GetWindowManager()->IsWindowOpen(sid, "dungeon.room_2"));
  EXPECT_TRUE(
      manager_->GetWindowManager()->IsWindowOpen(sid, "dungeon.room_5"));
  EXPECT_TRUE(
      manager_->GetWindowManager()->IsWindowOpen(sid, "dungeon.room_7"));
}

TEST_F(EditorControlRomSwapTest,
       ProposalOpenDraftSwitchesLightweightAndBlocksDirtySessionWith409) {
  const char* fixture = std::getenv("YAZE_TEST_ROM_OOS");
  const bool has_fixture = fixture && *fixture;
  const std::filesystem::path source_rom =
      has_fixture ? std::filesystem::path(fixture) : rom_path_;

  const std::filesystem::path prop_root = temp_dir_.path / "draft_prop";
  const std::filesystem::path draft = prop_root / "Draft.yazeproj";
  std::filesystem::create_directories(draft);
  std::filesystem::create_directories(prop_root / "baseline-files");
  std::filesystem::copy_file(source_rom, draft / "rom");
  std::filesystem::copy_file(source_rom, prop_root / "baseline.rom");

  project::YazeProject draft_proj;
  draft_proj.filepath = (draft / "project.yaze").string();
  draft_proj.name = "Draft Control Test";
  draft_proj.metadata.project_id = "draft-control-test";
  draft_proj.rom_filename = (draft / "rom").string();
  draft_proj.rom_metadata.role = project::RomRole::kDev;
  draft_proj.rom_metadata.write_policy = project::RomWritePolicy::kAllow;
  draft_proj.rom_metadata.expected_hash =
      util::ComputeFileSha1Hex(draft_proj.rom_filename);
  draft_proj.workspace_settings.backup_on_save = false;
  draft_proj.workspace_settings.autosave_enabled = false;
  ASSERT_TRUE(draft_proj.Save().ok());

  auto hash_file = [](const std::filesystem::path& p) {
    auto r = core::ComputeSourceArtifactFileSha256(p);
    EXPECT_TRUE(r.ok()) << r.status();
    return r.ok() ? *r : "";
  };

  nlohmann::json baseline = nlohmann::json::object();
  nlohmann::json sources = nlohmann::json::object();
  for (const auto& entry :
       std::filesystem::recursive_directory_iterator(draft)) {
    if (!entry.is_regular_file()) {
      continue;
    }
    const auto relative = std::filesystem::relative(entry.path(), draft);
    const auto h = hash_file(entry.path());
    baseline[relative.generic_string()] = h;
    if (relative == "rom") {
      continue;
    }
    const auto target = prop_root / "baseline-files" / relative;
    std::filesystem::create_directories(target.parent_path());
    std::filesystem::copy_file(entry.path(), target);
    sources[relative.generic_string()] = h;
  }
  {
    std::ofstream out(prop_root / "baseline.json", std::ios::binary);
    out << baseline.dump();
  }
  {
    std::ofstream out(prop_root / "baseline-files.json", std::ios::binary);
    out << sources.dump();
  }
  nlohmann::json packet = {
      {"schema", "yaze.proposal-workbench.v1"},
      {"proposal_id", "control-draft"},
      {"domain", has_fixture ? "dungeon" : "overworld"},
      {"target", has_fixture ? 0x25 : 0xA0},
      {"draft_project", "Draft.yazeproj"},
      {"rom", "rom"},
      {"references", nlohmann::json::array()},
      {"baseline_rom_sha256", hash_file(prop_root / "baseline.rom")},
      {"baseline_inventory_sha256", hash_file(prop_root / "baseline.json")},
      {"baseline_files_inventory_sha256",
       hash_file(prop_root / "baseline-files.json")},
  };
  if (has_fixture) {
    packet["graphics_entrance_slot"] = 0x25;
  }
  {
    std::ofstream out(prop_root / "proposal.json", std::ios::binary);
    out << packet.dump();
  }

  ASSERT_TRUE(core::LoadProposalWorkspace(prop_root).ok());

  const auto resp = Execute(
      {{"command", "proposal.open_draft"}, {"path", prop_root.string()}});
  ASSERT_EQ(resp["http_status"], 200) << resp.dump();
  EXPECT_EQ(std::filesystem::weakly_canonical(
                resp["proposal_root"].get<std::string>()),
            std::filesystem::weakly_canonical(prop_root));
  EXPECT_TRUE(manager_->auto_reload_clean_on_external_change());

  const size_t sid = manager_->GetCurrentSessionId();
  if (has_fixture) {
    EXPECT_EQ(resp["room"].get<int>(), 0x25);
    EXPECT_FALSE(
        manager_->GetWindowManager()->IsWindowOpen(sid, "dungeon.workbench"));
    EXPECT_FALSE(manager_->GetWindowManager()->IsWindowOpen(
        sid, "dungeon.object_selector"));
    EXPECT_TRUE(
        manager_->GetWindowManager()->IsWindowOpen(sid, "dungeon.room_37"));
  } else {
    EXPECT_EQ(resp["map_id"].get<int>(), 0xA0);
  }

  // Unsaved dungeon or ROM edits block live proposal switching with 409.
  ASSERT_NE(manager_->GetCurrentRom(), nullptr);
  const std::string active_project = manager_->GetCurrentProject()->filepath;
  DungeonEditorV2* dungeon = nullptr;
  if (has_fixture) {
    dungeon = manager_->GetCurrentEditorSet()->GetEditorAs<DungeonEditorV2>(
        EditorType::kDungeon);
    ASSERT_NE(dungeon, nullptr);
    dungeon->rooms()[0x25].SetPalette(0x2A);
    ASSERT_TRUE(dungeon->HasPendingDungeonChanges());
  } else {
    ASSERT_OK(manager_->GetCurrentRom()->WriteByte(
        0x30, manager_->GetCurrentRom()->vector()[0x30] ^ 0x55));
  }
  const auto blocked =
      Execute({{"command", "proposal.open_draft"},
               {"path", (temp_dir_.path / "other_prop").string()}});
  EXPECT_EQ(blocked["http_status"], 409) << blocked.dump();
  EXPECT_NE(blocked["error"].get<std::string>().find("Proposal switch blocked"),
            std::string::npos);
  EXPECT_EQ(manager_->GetCurrentProject()->filepath, active_project);
  if (has_fixture) {
    EXPECT_TRUE(dungeon->HasPendingDungeonChanges());
  } else {
    EXPECT_TRUE(manager_->GetCurrentRom()->dirty());
  }
}

}  // namespace

class EditorManagerOpenPathTestPeer {
 public:
  // File > Open ROM after its picker returns `path`.
  static absl::Status OpenRomFromPicker(EditorManager& manager,
                                        const std::string& path) {
    return manager.LoadRomFromPath(path);
  }
  static const RomLoadOptionsDialog::LoadOptions& LoadOptions(
      const EditorManager& manager) {
    return manager.rom_load_options_dialog_.GetOptions();
  }
  static std::optional<ImVec2> ContinueCenter(EditorManager& manager) {
    return manager.rom_load_options_dialog_.ContinueButtonCenter();
  }
  static ImGuiID ContinueId(EditorManager& manager) {
    return manager.rom_load_options_dialog_.ContinueButtonId();
  }
};

namespace {

bool LoadOptionsDialogFrames::ClickContinue() {
  auto center = EditorManagerOpenPathTestPeer::ContinueCenter(manager_);
  ImGuiWindow* window = ImGui::FindWindowByName(title_.c_str());
  if (!center.has_value() || window == nullptr) {
    ADD_FAILURE() << "Continue center missing=" << !center.has_value()
                  << " window missing=" << (window == nullptr);
    return false;
  }
  ImGuiIO& io = ImGui::GetIO();
  io.AddMousePosEvent(center->x, center->y);
  Run();
  window = ImGui::FindWindowByName(title_.c_str());
  const ImGuiID continue_id =
      EditorManagerOpenPathTestPeer::ContinueId(manager_);
  if (window == nullptr || GImGui->HoveredWindow != window ||
      GImGui->HoveredId != continue_id) {
    const char* hovered = GImGui->HoveredWindow != nullptr
                              ? GImGui->HoveredWindow->Name
                              : "(none)";
    ADD_FAILURE() << "hovered '" << hovered << "' item " << GImGui->HoveredId
                  << " continue " << continue_id << " at " << center->x << ","
                  << center->y;
    return false;
  }
  io.AddMouseButtonEvent(0, true);
  Run();
  io.AddMouseButtonEvent(0, false);
  Run();
  if (manager_.IsRomLoadOptionsOpen()) {
    ADD_FAILURE() << "ROM load options stayed open after the Continue click";
    return false;
  }
  return true;
}

}  // namespace

namespace {

// RecentFilesManager is a process-wide singleton; keep each case's list from
// leaking into the next one.
struct ScopedRecentFiles {
  std::vector<std::string> saved;
  ScopedRecentFiles() {
    auto& recents = project::RecentFilesManager::GetInstance();
    saved = recents.GetRecentFiles();
    recents.Clear();
  }
  ~ScopedRecentFiles() {
    auto& recents = project::RecentFilesManager::GetInstance();
    recents.Clear();
    for (auto it = saved.rbegin(); it != saved.rend(); ++it) {
      recents.AddFile(*it);
    }
  }
};

bool InRecentFiles(const std::filesystem::path& path) {
  const auto& recents =
      project::RecentFilesManager::GetInstance().GetRecentFiles();
  return std::find(recents.begin(), recents.end(), path.string()) !=
         recents.end();
}

TEST(EditorManagerOpenPathTest, OpenRomRefusesProjectBuildOutputBeforeSwap) {
  ScopedImGuiContext imgui;
  ScopedRecentFiles recents;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  ScopedTempDir directory(::yaze::test::UniqueTempPath("yaze_open_policy"));
  const auto source_rom = directory.path / "source.sfc";
  const auto output_rom = directory.path / "output.sfc";
  const auto project_path = directory.path / "game.yaze";
  WriteRomFile(source_rom, "EDITING SOURCE");
  WriteRomFile(output_rom, "BUILD OUTPUT");
  WriteProjectFile(project_path, "Open Policy", source_rom);
  ASSERT_OK(manager->OpenRomOrProject(project_path.string()));
  ASSERT_TRUE(manager->GetCurrentProject()->project_opened());
  manager->GetCurrentProject()->build_target = output_rom.string();
  ASSERT_EQ(manager->GetCurrentProject()->rom_metadata.write_policy,
            project::RomWritePolicy::kWarn);
  Rom* const source_session_rom = manager->GetCurrentRom();
  ASSERT_NE(source_session_rom, nullptr);
  const size_t sessions_before = manager->GetActiveSessionCount();

  const auto status = EditorManagerOpenPathTestPeer::OpenRomFromPicker(
      *manager, output_rom.string());

  EXPECT_TRUE(absl::IsFailedPrecondition(status)) << status;
  EXPECT_NE(status.message().find("build output"), absl::string_view::npos)
      << status;
  EXPECT_EQ(manager->GetActiveSessionCount(), sessions_before);
  EXPECT_EQ(manager->GetCurrentRom(), source_session_rom);
  EXPECT_EQ(std::filesystem::path(manager->GetCurrentRom()->filename()),
            source_rom);
  EXPECT_EQ(manager->GetCurrentProject()->filepath, project_path.string());
  EXPECT_FALSE(InRecentFiles(output_rom));
}

TEST(EditorManagerOpenPathTest, RawRomOpenRecordsRecentFileOnlyOnSuccess) {
  ScopedImGuiContext imgui;
  ScopedRecentFiles recents;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  ScopedTempDir directory(::yaze::test::UniqueTempPath("yaze_open_recents"));
  const auto opened_rom = directory.path / "opened.sfc";
  const auto missing_rom = directory.path / "missing.sfc";
  const auto scripted_rom = directory.path / "scripted.sfc";
  const auto backup_rom = directory.path / "opened_backup.sfc";
  WriteRomFile(opened_rom, "RECENT OPENED");
  WriteRomFile(scripted_rom, "RECENT SCRIPTED");
  WriteRomFile(backup_rom, "RECENT BACKUP");

  // A failed open leaves the list alone.
  EXPECT_FALSE(manager->OpenRomOrProject(missing_rom.string()).ok());
  EXPECT_FALSE(InRecentFiles(missing_rom));

  // Menu Recent Files and the WASM drop use the default prompt.
  ASSERT_OK(manager->OpenRomOrProject(opened_rom.string()));
  const auto& list =
      project::RecentFilesManager::GetInstance().GetRecentFiles();
  ASSERT_FALSE(list.empty());
  EXPECT_EQ(list.front(), opened_rom.string());

  // Scripted and automation opens stay out of the list.
  ASSERT_OK(manager->OpenRomOrProject(
      scripted_rom.string(), EditorManager::LoadOptionsPrompt::kNoPrompt));
  EXPECT_FALSE(InRecentFiles(scripted_rom));
  EXPECT_EQ(list.front(), opened_rom.string());

  // ROM Backups > Open leaves the list.
  ASSERT_OK(manager->OpenRomOrProject(
      backup_rom.string(), EditorManager::LoadOptionsPrompt::kAskBackupCopy));
  EXPECT_FALSE(InRecentFiles(backup_rom));
  EXPECT_EQ(list.front(), opened_rom.string());
}

// A first open of a ROM path that is not in Recent Files asks for load
// options with "Create associated project file" cleared and "Remember for this
// ROM file" checked, through File > Open ROM and through OpenRomOrProject.
TEST(EditorManagerOpenPathTest, FirstOpenOfNewPathLeavesCreateProjectCleared) {
  for (const bool from_picker : {true, false}) {
    SCOPED_TRACE(from_picker ? "File > Open ROM" : "OpenRomOrProject");
    ScopedImGuiContext imgui;
    ScopedRecentFiles recents;
    auto renderer = std::make_unique<gfx::NullRenderer>();
    auto manager = std::make_unique<EditorManager>();
    ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
    manager->SetAssetLoadMode(AssetLoadMode::kLazy);

    ScopedTempDir directory(
        ::yaze::test::UniqueTempPath("yaze_open_first_time"));
    const auto rom_path = directory.path / "first.sfc";
    WriteRomFile(rom_path, "FIRST TIME PATH");
    ASSERT_FALSE(InRecentFiles(rom_path));

    if (from_picker) {
      ASSERT_OK(EditorManagerOpenPathTestPeer::OpenRomFromPicker(
          *manager, rom_path.string()));
    } else {
      ASSERT_OK(manager->OpenRomOrProject(rom_path.string()));
    }
    ASSERT_TRUE(manager->IsRomLoadOptionsOpen());
    const auto& options = EditorManagerOpenPathTestPeer::LoadOptions(*manager);
    EXPECT_FALSE(options.create_project);
    EXPECT_TRUE(options.remember_for_rom);
  }
}

// The path the load options dialog shows under "Create associated project
// file" is the file FinalizeNewProject writes for that ROM.
TEST(EditorManagerOpenPathTest, ShownProjectPathIsTheFileFinalizeWrites) {
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  ScopedTempDir directory(::yaze::test::UniqueTempPath("yaze_shown_path"));
  const auto rom_path = directory.path / "shown.sfc";
  WriteRomFile(rom_path, "SHOWN PATH ROM");
  ASSERT_OK(manager->OpenRomOrProject(
      rom_path.string(), EditorManager::LoadOptionsPrompt::kNoPrompt));
  ASSERT_NE(manager->GetCurrentRom(), nullptr);

  const std::string shown = ProjectManager::ProjectCreationPathFor(
      "Shown Project", "", manager->GetCurrentRom()->filename());
  const auto expected = directory.path / "Shown_Project.yaze";
  EXPECT_FALSE(std::filesystem::exists(shown));

  ASSERT_OK(manager->FinalizeNewProject("Shown Project", ""));
  EXPECT_TRUE(std::filesystem::exists(shown));
  EXPECT_TRUE(SessionCoordinator::PathsReferToSameBackingFile(
      shown, expected.string()));
}

}  // namespace
}  // namespace yaze::editor
