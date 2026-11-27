#include <chrono>
#include <filesystem>
#include <fstream>
#include <memory>

#include "app/application.h"
#include "app/editor/dungeon/dungeon_editor_v2.h"
#include "app/editor/dungeon/dungeon_room_edit.h"
#include "app/editor/dungeon/dungeon_room_loader.h"
#include "app/editor/editor_manager.h"
#include "app/editor/events/core_events.h"
#include "app/editor/layout/layout_manager.h"
#include "app/editor/registry/content_registry.h"
#include "app/editor/shell/windows/proposal_inbox_panel.h"
#include "app/gfx/backend/null_renderer.h"
#include "core/gfx_sheet_source.h"
#include "core/native_save_receipt.h"
#include "core/proposal_queue.h"
#include "core/proposal_workspace.h"
#include "core/source_artifact_publisher.h"
#include "editor_test_support.h"
#include "gtest/gtest.h"
#include "imgui/imgui.h"
#include "imgui/imgui_internal.h"
#include "nlohmann/json.hpp"
#include "oracle_rom_fixture.h"
#include "util/platform_paths.h"
#include "util/rom_hash.h"
#include "zelda3/dungeon/dungeon_spawn_point.h"
#include "zelda3/dungeon/oosr2_room_inspection.h"
#include "zelda3/dungeon/split_room_edit.h"

namespace yaze::editor {
struct ProposalInboxPanelTestPeer {
  using Action = ProposalInboxPanel::Action;
  static absl::Status Act(ProposalInboxPanel& panel,
                          core::ProposalQueueEntry entry, Action action) {
    panel.RunAction(entry, action);
    return panel.action_error_.empty()
               ? absl::OkStatus()
               : absl::FailedPreconditionError(panel.action_error_);
  }
};
namespace {
namespace fs = std::filesystem;
using nlohmann::json;

void PumpDockedEditorFrames(EditorManager& manager, const ImVec2& display_size,
                            int count, std::string* captured_log = nullptr) {
  ImGuiIO& io = ImGui::GetIO();
  io.IniFilename = nullptr;
  io.DisplaySize = display_size;
  io.DeltaTime = 1.0f / 60.0f;
  for (int i = 0; i < count; ++i) {
    ImGui::NewFrame();
    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::SetNextWindowSize(display_size);
    ImGui::Begin("TestDockSpaceWindow", nullptr,
                 ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoCollapse |
                     ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
                     ImGuiWindowFlags_NoBringToFrontOnFocus |
                     ImGuiWindowFlags_NoNavFocus | ImGuiWindowFlags_NoDocking |
                     ImGuiWindowFlags_NoBackground |
                     ImGuiWindowFlags_NoSavedSettings);
    ImGui::DockSpace(LayoutManager::OuterDockspaceId(), ImVec2(0.0f, 0.0f),
                     ImGuiDockNodeFlags_PassthruCentralNode |
                         ImGuiDockNodeFlags_NoDockingSplit);
    if (auto* bus = ContentRegistry::Context::event_bus()) {
      bus->Publish(FrameGuiBeginEvent::Create(io.DeltaTime));
    }
    ImGui::End();
    if (auto* lm = ContentRegistry::Context::layout_manager()) {
      lm->SetMainDockspaceId(LayoutManager::OuterDockspaceId());
      lm->DrawEditorHost();
    }
    const bool log_this_frame = (captured_log != nullptr && i + 1 == count);
    if (log_this_frame) {
      ImGui::LogToBuffer();
    }
    const absl::Status update_status = manager.Update();
    if (log_this_frame) {
      *captured_log = GImGui->LogBuffer.c_str();
      ImGui::LogFinish();
    }
    ASSERT_TRUE(update_status.ok()) << update_status;
    ImGui::Render();
  }
}

class ProposalWorkspaceSaveTest : public ::testing::Test {
 protected:
  void SetUp() override {
    const auto fixture = test::FindOracleRomFixture();
    if (fixture.empty())
      GTEST_SKIP() << "Oracle ROM fixture is unavailable";
    root_ = fs::temp_directory_path() /
            ("yaze_proposal_save_" +
             std::to_string(
                 std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(root_ / "Draft.yazeproj/source/Data/graphics");
    root_ = fs::canonical(root_);
    draft_ = root_ / "Draft.yazeproj";
    fs::copy_file(fixture, draft_ / "rom");
    fs::copy_file(fixture, root_ / "baseline.rom");
    const std::vector<uint8_t> pixels(4096, 0);
    Write("Draft.yazeproj/source/Data/graphics/pixels.txt",
          core::GfxSheetSource::EncodeText(pixels));
    const json spec = {
        {"schema_version", 2},
        {"start", "0x40D000"},
        {"capacity", "0x3000"},
        {"encoding", "lz2"},
        {"sheets", json::array({{{"global_sheet", 0xDF},
                                 {"source", "pixels.txt"},
                                 {"decoded_sha256",
                                  core::GfxSheetSource::DecodedSha256(pixels)},
                                 {"why", "Clean proposal save regression"}}})}};
    const auto spec_text = spec.dump(2) + "\n";
    Write("Draft.yazeproj/source/Data/graphics/source_sprite_sheets.json",
          spec_text);
    project::YazeProject project;
    project.filepath = (draft_ / "project.yaze").string();
    project.name = "Clean proposal";
    project.metadata.project_id = "clean-proposal-test";
    project.rom_filename = (draft_ / "rom").string();
    project.code_folder = (draft_ / "source").string();
    project.rom_metadata.role = project::RomRole::kDev;
    project.rom_metadata.write_policy = project::RomWritePolicy::kAllow;
    project.rom_metadata.expected_hash =
        util::ComputeFileSha1Hex(project.rom_filename);
    project.workspace_settings.backup_on_save = false;
    project.workspace_settings.autosave_enabled = false;
    project.experimental_page_tile16 = true;
    project.graphics_sheets.source_spec =
        "Data/graphics/source_sprite_sheets.json";
    project.graphics_sheets.source_spec_sha1 =
        core::GfxSheetSource::SpecSha1(spec_text);
    ASSERT_TRUE(project.Save().ok());
    json baseline = json::object();
    json sources = json::object();
    for (const auto& entry : fs::recursive_directory_iterator(draft_)) {
      if (!entry.is_regular_file())
        continue;
      const auto relative = fs::relative(entry.path(), draft_);
      const auto hash = Hash(entry.path());
      baseline[relative.generic_string()] = hash;
      if (relative == "rom")
        continue;
      const auto target = root_ / "baseline-files" / relative;
      fs::create_directories(target.parent_path());
      fs::copy_file(entry.path(), target);
      sources[relative.generic_string()] = hash;
    }
    Write("baseline.json", baseline.dump());
    Write("baseline-files.json", sources.dump());
    const json packet = {
        {"schema", "yaze.proposal-workbench.v1"},
        {"proposal_id", "clean-save"},
        {"domain", "overworld"},
        {"target", 0xA0},
        {"draft_project", "Draft.yazeproj"},
        {"rom", "rom"},
        {"references", json::array()},
        {"baseline_rom_sha256", Hash(root_ / "baseline.rom")},
        {"baseline_inventory_sha256", Hash(root_ / "baseline.json")},
        {"baseline_files_inventory_sha256",
         Hash(root_ / "baseline-files.json")}};
    Write("proposal.json", packet.dump());
    auto workspace = core::LoadProposalWorkspace(root_);
    ASSERT_TRUE(workspace.ok()) << workspace.status();
    context_ = ImGui::CreateContext();
    ImGui::SetCurrentContext(context_);
    ImGui::GetIO().ConfigFlags |= ImGuiConfigFlags_DockingEnable;
    ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    renderer_ = std::make_unique<gfx::NullRenderer>();
    manager_ = std::make_unique<EditorManager>();
    test::InitializeWithIsolatedSettings(*manager_, renderer_.get());
    manager_->SetAssetLoadMode(AssetLoadMode::kLazy);
    const auto opened =
        manager_->OpenRomOrProject((draft_ / "project.yaze").string());
    ASSERT_TRUE(opened.ok()) << opened;
  }
  void TearDown() override {
    manager_.reset();
    renderer_.reset();
    if (context_)
      ImGui::DestroyContext(context_);
    if (!root_.empty()) {
      std::error_code error;
      fs::remove_all(root_, error);
    }
  }
  void Write(const std::string& relative, const std::string& bytes) {
    std::ofstream(root_ / relative, std::ios::binary) << bytes;
  }
  std::string Hash(const fs::path& path) {
    auto result = core::ComputeSourceArtifactFileSha256(path);
    EXPECT_TRUE(result.ok());
    return result.ok() ? *result : "";
  }
  fs::path root_, draft_;
  ImGuiContext* context_ = nullptr;
  std::unique_ptr<gfx::NullRenderer> renderer_;
  std::unique_ptr<EditorManager> manager_;
};

TEST_F(ProposalWorkspaceSaveTest, CleanSourceDraftGetsItsOwnCommittedSave) {
  const auto receipt = draft_ / "project.yaze.native-save.json";
  ASSERT_FALSE(fs::exists(receipt));
  ASSERT_TRUE(core::GfxSheetSource::Selected(*manager_->GetCurrentProject()));
  ASSERT_FALSE(manager_->IsCurrentProjectDirty());
  ASSERT_FALSE(manager_->GetCurrentRom()->dirty());
  // This is the regression: ordinary clean session Save alone is a no-op.
  ASSERT_TRUE(manager_->SaveCurrentSession(false).ok());
  ASSERT_FALSE(fs::exists(receipt));
  const auto saved = manager_->SaveProposalDraft();
  ASSERT_TRUE(saved.ok()) << saved;
  const auto identity = core::ReadVerifiedCommittedNativeSaveIdentity(
      (draft_ / "rom").string(), (draft_ / "project.yaze").string(),
      (draft_ / "rom").string());
  ASSERT_TRUE(identity.ok()) << identity.status();
  EXPECT_GE(identity->generation, 1u);
  EXPECT_EQ(Hash(root_ / "baseline.rom"), Hash(draft_ / "rom"));
}

TEST_F(ProposalWorkspaceSaveTest, OrdinarySaveExportsChangedRoomHeader) {
  const auto executable = util::PlatformPaths::GetExecutablePath();
  ASSERT_TRUE(executable.ok());
  if (util::FindCompanionZ3edPath(*executable).empty())
    GTEST_SKIP() << "Build the companion z3ed for semantic feedback";
  constexpr int room_id = 0x88;
  auto packet = json::parse(std::ifstream(root_ / "proposal.json"));
  packet["domain"] = "dungeon";
  packet["target"] = room_id;
  packet["graphics_entrance_slot"] = 0x27;
  Write("proposal.json", packet.dump());

  auto* dungeon = manager_->GetCurrentEditorSet()->GetEditorAs<DungeonEditorV2>(
      EditorType::kDungeon);
  dungeon->Initialize();
  ASSERT_TRUE(dungeon->Load().ok());
  dungeon->SelectWorkspaceRoom(room_id);
  const auto original =
      zelda3::LoadRoomHeaderFromRom(manager_->GetCurrentRom(), room_id);
  const int palette = original.palette() == 7 ? 8 : 7;
  ASSERT_TRUE(
      dungeon->EditRoomMetadata(room_id, {RoomMetadataField::kPalette, palette})
          .ok());
  const auto saved = manager_->SaveCurrentSession(false);
  const auto& rom = *manager_->GetCurrentRom();
  if (zelda3::Oosr2RoomInspection::HasDescriptor(rom.vector()) &&
      !zelda3::HasStagedSplitRoomLoaders(rom)) {
    EXPECT_EQ(saved.code(), absl::StatusCode::kFailedPrecondition) << saved;
    EXPECT_NE(saved.message().find("staged split-table authoring ROM"),
              std::string_view::npos)
        << saved;
    EXPECT_TRUE(dungeon->rooms()[room_id].header_dirty());
    EXPECT_EQ(Hash(draft_ / "rom"), Hash(root_ / "baseline.rom"));
    EXPECT_FALSE(fs::exists(draft_ / "project.yaze.native-save.json"));
    return;
  }
  ASSERT_TRUE(saved.ok()) << saved;

  Rom reopened;
  ASSERT_TRUE(reopened.LoadFromFile((draft_ / "rom").string()).ok());
  EXPECT_EQ(zelda3::LoadRoomHeaderFromRom(&reopened, room_id).palette(),
            palette);
  std::vector<fs::path> feedback;
  for (const auto& entry : fs::directory_iterator(root_)) {
    if (entry.path().filename().string().starts_with("feedback-"))
      feedback.push_back(entry.path());
  }
  ASSERT_EQ(feedback.size(), 1u);
  const auto diff =
      json::parse(std::ifstream(feedback.front())).at("semantic_diff");
  ASSERT_EQ(diff.at("status"), "compared") << diff;
  const auto& changes = diff.at("report").at("rooms").at(0).at("header");
  ASSERT_EQ(changes.size(), 1u);
  EXPECT_EQ(changes.at(0).at("field"), "palette");
}

class ProposalStartupPanelTest
    : public ProposalWorkspaceSaveTest,
      public ::testing::WithParamInterface<std::string> {};

TEST_P(ProposalStartupPanelTest, DrawsAfterTargetEditorActivates) {
  const std::string& editor = GetParam();
  // Mirrors the --proposal startup configuration in main.cc.
  AppConfig config;
  config.startup_editor = editor;
  config.welcome_mode = StartupVisibility::kHide;
  config.dashboard_mode = StartupVisibility::kHide;
  config.sidebar_mode = StartupVisibility::kHide;
  config.open_panels = {"proposal.workbench"};
  if (editor == "Dungeon") {
    auto packet = json::parse(std::ifstream(root_ / "proposal.json"));
    packet["domain"] = "dungeon";
    packet["target"] = 0x25;
    packet["graphics_entrance_slot"] = 0x25;
    Write("proposal.json", packet.dump());
    config.jump_to_room = 0x25;
    config.graphics_entrance = 0x25;
  } else {
    config.jump_to_map = 0xA0;
  }
  manager_->ProcessStartupActions(config);

  auto& windows = manager_->window_manager();
  const size_t session = manager_->GetCurrentSessionId();
  ASSERT_TRUE(windows.IsWindowOpen(session, "proposal.workbench"));
  if (editor == "Dungeon") {
    EXPECT_FALSE(windows.IsWindowOpen(session, "dungeon.workbench"));
    EXPECT_FALSE(windows.IsWindowOpen(session, "dungeon.object_selector"));
    EXPECT_TRUE(windows.IsWindowOpen(session, "dungeon.room_37"));
    EXPECT_FALSE(windows.IsWindowOpen(session, "dungeon.room_matrix"));
    EXPECT_FALSE(windows.IsWindowOpen(session, "dungeon.entrance_properties"));
  }
  // Pump real controller frame loop (OuterDockspace + FrameGuiBeginEvent +
  // DrawEditorHost + Update) so deferred activation, dock tree layout, and
  // pin-node docking run just like the GUI app.
  PumpDockedEditorFrames(*manager_, ImVec2(1280, 800), 4);

  const auto* descriptor =
      windows.GetWindowDescriptor(session, "proposal.workbench");
  ASSERT_NE(descriptor, nullptr);
  const auto name = windows.GetWorkspaceWindowName(*descriptor);
  const auto* window = ImGui::FindWindowByName(name.c_str());
  ASSERT_NE(window, nullptr) << name;
  EXPECT_TRUE(window->Active) << name;
  EXPECT_FALSE(window->SkipItems) << name;
  EXPECT_TRUE(window->DockTabIsVisible) << name;
  EXPECT_NE(window->DockId, 0u);
  if (auto* lm = ContentRegistry::Context::layout_manager()) {
    EXPECT_EQ(window->DockId, lm->FindPinNode());
  }
  EXPECT_TRUE(windows.IsWindowPinned(session, "proposal.workbench"));
  EXPECT_FALSE(windows.IsWindowPoppedOut(session, "proposal.workbench"));
  if (editor == "Dungeon") {
    EXPECT_FALSE(windows.IsWindowOpen(session, "dungeon.workbench"));
    EXPECT_FALSE(windows.IsWindowOpen(session, "dungeon.object_selector"));
    auto* dungeon =
        manager_->GetCurrentEditorSet()->GetEditorAs<DungeonEditorV2>(
            EditorType::kDungeon);
    ASSERT_NE(dungeon, nullptr);
    EXPECT_EQ(dungeon->current_graphics_preview_entrance(), 0x25);
  }
}

TEST_F(ProposalWorkspaceSaveTest,
       GraphicsPreviewSeparatesRegularEntranceFromUnifiedSlot) {
  auto* dungeon = manager_->GetCurrentEditorSet()->GetEditorAs<DungeonEditorV2>(
      EditorType::kDungeon);
  ASSERT_NE(dungeon, nullptr);
  // Regular 0x2B is unified slot 50; unified slot 0x2B is regular 0x24.
  dungeon->SetGraphicsPreviewRegularEntrance(0x2B);
  EXPECT_EQ(dungeon->current_graphics_preview_entrance(),
            zelda3::kNumDungeonSpawnPoints + 0x2B);
  dungeon->SetGraphicsPreviewRegularEntrance(0x24);
  EXPECT_EQ(dungeon->current_graphics_preview_entrance(), 0x2B);
  dungeon->SetGraphicsPreviewEntrance(0x2B);
  EXPECT_EQ(dungeon->current_graphics_preview_entrance(), 0x2B);
  // Explicit spawn points keep their own 0..6 slots.
  for (int spawn = 0; spawn < zelda3::kNumDungeonSpawnPoints; ++spawn) {
    dungeon->SetGraphicsPreviewSpawnPoint(spawn);
    EXPECT_EQ(dungeon->current_graphics_preview_entrance(), spawn);
  }
  dungeon->SetGraphicsPreviewSpawnPoint(zelda3::kNumDungeonSpawnPoints);
  EXPECT_EQ(dungeon->current_graphics_preview_entrance(),
            zelda3::kNumDungeonSpawnPoints - 1);
  dungeon->SetGraphicsPreviewRegularEntrance(-1);
  EXPECT_EQ(dungeon->current_graphics_preview_entrance(), -1);
}

INSTANTIATE_TEST_SUITE_P(TargetEditors, ProposalStartupPanelTest,
                         ::testing::Values("Overworld", "Dungeon"),
                         [](const auto& info) { return info.param; });

TEST_F(ProposalWorkspaceSaveTest,
       LoadProposalWorkspaceAcceptsProposalJsonPathAndReadsOriginalProject) {
  auto packet = json::parse(std::ifstream(root_ / "proposal.json"));
  const fs::path owner_bundle = root_ / "Owner.yazeproj";
  packet["original_project"] = owner_bundle.string();
  Write("proposal.json", packet.dump());

  const auto loaded = core::LoadProposalWorkspace(root_ / "proposal.json");
  ASSERT_TRUE(loaded.ok()) << loaded.status();
  EXPECT_EQ(loaded->root, root_);
  EXPECT_EQ(loaded->original_project, owner_bundle);
}

TEST_F(ProposalWorkspaceSaveTest,
       OpenProposalDraftWithForeignSelfContradictoryManifestActivatesRoom) {
  const fs::path fixture = draft_ / "rom";
  const fs::path owner = root_ / "Owner.yazeproj";
  const fs::path source = root_ / "Source.yazeproj";
  const fs::path packet_root = root_ / "zora_packet";
  const fs::path zora_draft = packet_root / "Draft.yazeproj";
  fs::create_directories(owner);
  fs::create_directories(source);
  fs::create_directories(zora_draft / "code/Roms");

  fs::copy_file(fixture, owner / "rom");
  fs::copy_file(fixture, source / "rom");
  fs::copy_file(fixture, zora_draft / "rom");
  fs::copy_file(fixture, packet_root / "baseline.rom");

  project::YazeProject owner_project;
  owner_project.filepath = (owner / "project.yaze").string();
  owner_project.name = "Owner Project";
  owner_project.metadata.project_id = "owner-project-test";
  owner_project.rom_filename = "rom";
  owner_project.rom_metadata.role = project::RomRole::kDev;
  owner_project.rom_metadata.write_policy = project::RomWritePolicy::kAllow;
  owner_project.rom_metadata.expected_hash =
      util::ComputeFileSha1Hex((owner / "rom").string());
  owner_project.workspace_settings.backup_on_save = false;
  owner_project.workspace_settings.autosave_enabled = false;
  ASSERT_TRUE(owner_project.Save().ok());

  const json manifest = {{"manifest_version", 2},
                         {"hack_name", "Zora Contradictory Test"},
                         {"build_pipeline",
                          {{"dev_rom", (source / "rom").string()},
                           {"patched_rom", (source / "rom").string()}}}};
  {
    std::ofstream out(zora_draft / "code/Roms/hack_manifest.json",
                      std::ios::binary);
    out << manifest.dump(2) << "\n";
  }

  project::YazeProject zora_project;
  zora_project.filepath = (zora_draft / "project.yaze").string();
  zora_project.name = "Zora Draft";
  zora_project.metadata.project_id = "zora-draft-test";
  zora_project.rom_filename = "rom";
  zora_project.hack_manifest_file = "code/Roms/hack_manifest.json";
  zora_project.rom_metadata.role = project::RomRole::kDev;
  zora_project.rom_metadata.write_policy = project::RomWritePolicy::kBlock;
  zora_project.rom_metadata.expected_hash =
      util::ComputeFileSha1Hex((zora_draft / "rom").string());
  zora_project.workspace_settings.backup_on_save = false;
  zora_project.workspace_settings.autosave_enabled = false;
  ASSERT_TRUE(zora_project.Save().ok());

  json zora_baseline = json::object();
  json zora_sources = json::object();
  for (const auto& entry : fs::recursive_directory_iterator(zora_draft)) {
    if (!entry.is_regular_file())
      continue;
    const auto relative = fs::relative(entry.path(), zora_draft);
    const auto hash = Hash(entry.path());
    zora_baseline[relative.generic_string()] = hash;
    if (relative == "rom")
      continue;
    const auto target = packet_root / "baseline-files" / relative;
    fs::create_directories(target.parent_path());
    fs::copy_file(entry.path(), target);
    zora_sources[relative.generic_string()] = hash;
  }
  {
    std::ofstream(packet_root / "baseline.json", std::ios::binary)
        << zora_baseline.dump();
    std::ofstream(packet_root / "baseline-files.json", std::ios::binary)
        << zora_sources.dump();
  }
  const json packet = {
      {"schema", "yaze.proposal-workbench.v1"},
      {"proposal_id", "zora-036-test"},
      {"domain", "dungeon"},
      {"target", 0x36},
      {"graphics_entrance_slot", 0x25},
      {"original_project", owner.string()},
      {"draft_project", "Draft.yazeproj"},
      {"rom", "rom"},
      {"references", json::array()},
      {"baseline_rom_sha256", Hash(packet_root / "baseline.rom")},
      {"baseline_inventory_sha256", Hash(packet_root / "baseline.json")},
      {"baseline_files_inventory_sha256",
       Hash(packet_root / "baseline-files.json")}};
  {
    std::ofstream(packet_root / "proposal.json", std::ios::binary)
        << packet.dump();
  }

  const auto queue_dir = core::ProposalQueueDirectory(owner_project);
  const auto offered = core::OfferProposalToQueue(queue_dir, packet_root);
  ASSERT_TRUE(offered.ok()) << offered.status();

  ASSERT_TRUE(manager_->OpenRomOrProject(owner_project.filepath).ok());
  const size_t owner_sid = manager_->GetCurrentSessionId();
  manager_->OpenProposalInbox();
  ASSERT_TRUE(
      manager_->window_manager().IsWindowOpen(owner_sid, "proposal.inbox"));
  auto* inbox = dynamic_cast<ProposalInboxPanel*>(
      manager_->window_manager().GetWindowContent(owner_sid, "proposal.inbox"));
  ASSERT_NE(inbox, nullptr);

  ImGuiIO& io = ImGui::GetIO();
  io.IniFilename = nullptr;
  io.DisplaySize = ImVec2(1280, 800);
  io.DeltaTime = 1.0f / 60.0f;
  ImGui::NewFrame();
  const auto open_status = ProposalInboxPanelTestPeer::Act(
      *inbox, *offered, ProposalInboxPanelTestPeer::Action::kOpen);
  ImGui::Render();

  ASSERT_TRUE(open_status.ok()) << open_status;
  EXPECT_EQ(manager_->GetCurrentProject()->filepath,
            (zora_draft / "project.yaze").string());
  ASSERT_NE(manager_->GetCurrentEditor(), nullptr);
  EXPECT_EQ(manager_->GetCurrentEditor()->type(), EditorType::kDungeon);
  EXPECT_TRUE(*manager_->GetCurrentEditor()->active());
  EXPECT_EQ(manager_->window_manager().GetActiveCategory(), "Dungeon");
  auto* dungeon = manager_->GetCurrentEditorSet()->GetEditorAs<DungeonEditorV2>(
      EditorType::kDungeon);
  ASSERT_NE(dungeon, nullptr);
  EXPECT_EQ(dungeon->current_room_id(), 0x36);
  const size_t draft_sid = manager_->GetCurrentSessionId();
  EXPECT_FALSE(dungeon->IsWorkbenchWorkflowEnabled());
  EXPECT_FALSE(
      manager_->window_manager().IsWindowOpen(owner_sid, "proposal.inbox"));
  EXPECT_FALSE(
      manager_->window_manager().IsWindowOpen(draft_sid, "dungeon.workbench"));
  EXPECT_FALSE(manager_->window_manager().IsWindowOpen(draft_sid,
                                                       "dungeon.room_matrix"));
  EXPECT_FALSE(manager_->window_manager().IsWindowOpen(
      draft_sid, "dungeon.entrance_properties"));
  EXPECT_TRUE(
      manager_->window_manager().IsWindowOpen(draft_sid, "dungeon.room_54"));
  EXPECT_FALSE(manager_->window_manager().IsWindowOpen(
      draft_sid, "dungeon.object_selector"));
  EXPECT_TRUE(manager_->auto_reload_clean_on_external_change());
  EXPECT_TRUE(
      manager_->window_manager().IsWindowOpen(draft_sid, "proposal.workbench"));
  EXPECT_TRUE(manager_->window_manager().IsWindowPinned(draft_sid,
                                                        "proposal.workbench"));
  EXPECT_FALSE(manager_->window_manager().IsWindowPoppedOut(
      draft_sid, "proposal.workbench"));
}

TEST_F(ProposalWorkspaceSaveTest,
       DungeonProposalTogglesBetweenLightweightFrameAndFullWorkbench) {
  auto packet = json::parse(std::ifstream(root_ / "proposal.json"));
  packet["domain"] = "dungeon";
  packet["target"] = 0x36;
  packet["graphics_entrance_slot"] = 0x25;
  Write("proposal.json", packet.dump());

  auto& windows = manager_->window_manager();
  const size_t sid = manager_->GetCurrentSessionId();
  ImGuiIO& io = ImGui::GetIO();
  io.IniFilename = nullptr;
  io.DisplaySize = ImVec2(1280, 800);
  io.DeltaTime = 1.0f / 60.0f;

  ImGui::NewFrame();
  manager_->OpenProposalWorkbench();
  ImGui::Render();

  auto* dungeon = manager_->GetCurrentEditorSet()->GetEditorAs<DungeonEditorV2>(
      EditorType::kDungeon);
  ASSERT_NE(dungeon, nullptr);
  EXPECT_EQ(dungeon->current_room_id(), 0x36);
  EXPECT_FALSE(dungeon->IsWorkbenchWorkflowEnabled());
  EXPECT_FALSE(windows.IsWindowOpen(sid, "dungeon.workbench"));
  EXPECT_FALSE(windows.IsWindowOpen(sid, "dungeon.room_matrix"));
  EXPECT_FALSE(windows.IsWindowOpen(sid, "dungeon.entrance_properties"));
  EXPECT_TRUE(windows.IsWindowOpen(sid, "dungeon.room_54"));
  EXPECT_FALSE(windows.IsWindowOpen(sid, "dungeon.object_selector"));
  EXPECT_TRUE(windows.IsWindowOpen(sid, "proposal.workbench"));
  EXPECT_TRUE(windows.IsWindowPinned(sid, "proposal.workbench"));
  EXPECT_FALSE(windows.IsWindowPoppedOut(sid, "proposal.workbench"));

  const auto draw = [&]() {
    PumpDockedEditorFrames(*manager_, io.DisplaySize, 1);
  };

  PumpDockedEditorFrames(*manager_, io.DisplaySize, 2);
  for (const float scale : {0.9f, 1.0f, 1.25f, 1.5f}) {
    ImGui::GetStyle().FontScaleMain = scale;
    draw();
  }
  ImGui::GetStyle().FontScaleMain = 1.0f;
  draw();

  const auto* descriptor =
      windows.GetWindowDescriptor(sid, "proposal.workbench");
  ASSERT_NE(descriptor, nullptr);
  const auto window_name = windows.GetWorkspaceWindowName(*descriptor);
  ImGuiWindow* proposal_window = ImGui::FindWindowByName(window_name.c_str());
  ASSERT_NE(proposal_window, nullptr) << window_name;
  EXPECT_TRUE(proposal_window->Active) << window_name;
  EXPECT_FALSE(proposal_window->SkipItems);
  EXPECT_TRUE(proposal_window->DockTabIsVisible);
  EXPECT_NE(proposal_window->DockId, 0u);
  if (auto* lm = ContentRegistry::Context::layout_manager()) {
    EXPECT_EQ(proposal_window->DockId, lm->FindPinNode());
  }
  EXPECT_GT(proposal_window->Size.x, 100.0f);
  EXPECT_GT(proposal_window->Size.y, 100.0f);

  std::string rendered_log;
  PumpDockedEditorFrames(*manager_, io.DisplaySize, 1, &rendered_log);
  EXPECT_NE(rendered_log.find("Follow Agent Updates"), std::string::npos)
      << rendered_log;
  EXPECT_NE(rendered_log.find("Save and export feedback"), std::string::npos)
      << rendered_log;

  // Quick Objects toggle opens and hides dungeon.object_selector on demand.
  ImGui::ActivateItemByID(proposal_window->GetID("Objects"));
  draw();
  EXPECT_TRUE(windows.IsWindowOpen(sid, "dungeon.object_selector"));
  ImGui::ActivateItemByID(proposal_window->GetID("Objects"));
  draw();
  EXPECT_FALSE(windows.IsWindowOpen(sid, "dungeon.object_selector"));

  // Toggle to Full Workbench.
  ImGui::ActivateItemByID(proposal_window->GetID("Full Workbench"));
  draw();
  EXPECT_TRUE(dungeon->IsWorkbenchWorkflowEnabled());
  EXPECT_TRUE(windows.IsWindowOpen(sid, "dungeon.workbench"));
  EXPECT_FALSE(windows.IsWindowOpen(sid, "dungeon.object_selector"));
  EXPECT_FALSE(windows.IsWindowOpen(sid, "dungeon.room_54"));
  EXPECT_TRUE(windows.IsWindowOpen(sid, "proposal.workbench"));
  EXPECT_TRUE(windows.IsWindowPinned(sid, "proposal.workbench"));
  EXPECT_FALSE(windows.IsWindowPoppedOut(sid, "proposal.workbench"));

  // Toggle back to Lightweight Frame (viewport-only: Object Selector stays closed).
  // Re-registering retired room_54 defers to the next frame's FrameGuiBeginEvent.
  ImGui::ActivateItemByID(proposal_window->GetID("Lightweight Frame"));
  draw();
  draw();
  EXPECT_FALSE(dungeon->IsWorkbenchWorkflowEnabled());
  EXPECT_FALSE(windows.IsWindowOpen(sid, "dungeon.workbench"));
  EXPECT_FALSE(windows.IsWindowOpen(sid, "dungeon.room_matrix"));
  EXPECT_FALSE(windows.IsWindowOpen(sid, "dungeon.entrance_properties"));
  EXPECT_TRUE(windows.IsWindowOpen(sid, "dungeon.room_54"));
  EXPECT_FALSE(windows.IsWindowOpen(sid, "dungeon.object_selector"));
  EXPECT_TRUE(windows.IsWindowOpen(sid, "proposal.workbench"));
  EXPECT_TRUE(windows.IsWindowPinned(sid, "proposal.workbench"));
  EXPECT_FALSE(windows.IsWindowPoppedOut(sid, "proposal.workbench"));
  EXPECT_FALSE(proposal_window->SkipItems);
  EXPECT_TRUE(proposal_window->DockTabIsVisible);
  if (auto* lm = ContentRegistry::Context::layout_manager()) {
    EXPECT_EQ(proposal_window->DockId, lm->FindPinNode());
  }
}

TEST_F(ProposalWorkspaceSaveTest,
       StartupProposalKeepsDockedLayoutAndSingleRoomAfterFrameInit) {
  auto packet = json::parse(std::ifstream(root_ / "proposal.json"));
  packet["domain"] = "dungeon";
  packet["target"] = 0x59;
  packet["graphics_entrance_slot"] = 43;
  Write("proposal.json", packet.dump());

  AppConfig config;
  config.startup_editor = "Dungeon";
  config.welcome_mode = StartupVisibility::kHide;
  config.dashboard_mode = StartupVisibility::kHide;
  config.sidebar_mode = StartupVisibility::kHide;
  config.follow_agent_rom_updates = true;
  config.open_panels = {"proposal.workbench"};
  config.jump_to_room = 0x59;
  config.graphics_entrance = 43;
  manager_->ProcessStartupActions(config);

  auto& windows = manager_->window_manager();
  const size_t sid = manager_->GetCurrentSessionId();
  auto* dungeon = manager_->GetCurrentEditorSet()->GetEditorAs<DungeonEditorV2>(
      EditorType::kDungeon);
  ASSERT_NE(dungeon, nullptr);
  // Pre-open another room card to verify proposal startup keeps a single canvas.
  dungeon->OpenModularRoomWorkspace(0x25, /*lightweight=*/true,
                                    /*open_selector=*/false);
  manager_->ProcessStartupActions(config);

  PumpDockedEditorFrames(*manager_, ImVec2(1280, 800), 4);

  EXPECT_FALSE(dungeon->IsWorkbenchWorkflowEnabled());
  EXPECT_FALSE(windows.IsWindowOpen(sid, "dungeon.workbench"));
  EXPECT_FALSE(windows.IsWindowOpen(sid, "dungeon.room_37"));
  EXPECT_TRUE(windows.IsWindowOpen(sid, "dungeon.room_89"));
  EXPECT_FALSE(windows.IsWindowOpen(sid, "dungeon.object_selector"));
  EXPECT_TRUE(windows.IsWindowOpen(sid, "proposal.workbench"));
  EXPECT_TRUE(windows.IsWindowPinned(sid, "proposal.workbench"));
  EXPECT_FALSE(windows.IsWindowPoppedOut(sid, "proposal.workbench"));
  EXPECT_EQ(dungeon->current_graphics_preview_entrance(), 43);

  const auto* descriptor =
      windows.GetWindowDescriptor(sid, "proposal.workbench");
  ASSERT_NE(descriptor, nullptr);
  const auto window_name = windows.GetWorkspaceWindowName(*descriptor);
  ImGuiWindow* proposal_window = ImGui::FindWindowByName(window_name.c_str());
  ASSERT_NE(proposal_window, nullptr) << window_name;
  EXPECT_TRUE(proposal_window->Active);
  EXPECT_FALSE(proposal_window->SkipItems);
  EXPECT_TRUE(proposal_window->DockTabIsVisible);
  EXPECT_NE(proposal_window->DockId, 0u);
  if (auto* lm = ContentRegistry::Context::layout_manager()) {
    EXPECT_EQ(proposal_window->DockId, lm->FindPinNode());
  }
}

TEST_F(ProposalWorkspaceSaveTest,
       GraphicsPreviewEntranceQueuedBeforeLoadSurvivesModularJump) {
  const auto fresh_rom = root_ / "fresh.sfc";
  fs::copy_file(draft_ / "rom", fresh_rom);

  gfx::NullRenderer fresh_renderer;
  EditorManager fresh_manager;
  test::InitializeWithIsolatedSettings(fresh_manager, &fresh_renderer);
  fresh_manager.SetAssetLoadMode(AssetLoadMode::kLazy);
  ASSERT_TRUE(fresh_manager.OpenRomOrProject(fresh_rom.string()).ok());

  auto* dungeon =
      fresh_manager.GetCurrentEditorSet()->GetEditorAs<DungeonEditorV2>(
          EditorType::kDungeon);
  ASSERT_NE(dungeon, nullptr);
  // Queue --graphics_entrance before DungeonEditorV2::Load() populates entrances_.
  dungeon->SetGraphicsPreviewEntrance(43);

  ASSERT_TRUE(
      fresh_manager.EnsureEditorAssetsLoaded(EditorType::kDungeon).ok());
  EXPECT_EQ(dungeon->current_graphics_preview_entrance(), 43);

  std::array<zelda3::RoomEntrance, zelda3::kNumDungeonEntranceSlots> entrances;
  DungeonRoomLoader loader(fresh_manager.GetCurrentRom());
  const auto status = loader.LoadRoomEntrances(entrances);
  ASSERT_TRUE(status.ok()) << status;
  const uint8_t expected_blockset = entrances[43].blockset_;

  dungeon->add_room(0x59);
  EXPECT_EQ(dungeon->current_graphics_preview_entrance(), 43);
  EXPECT_EQ(dungeon->rooms()[0x59].render_entrance_blockset(),
            expected_blockset);

  dungeon->OpenModularRoomWorkspace(0x59, /*lightweight=*/true,
                                    /*open_selector=*/false);
  EXPECT_EQ(dungeon->current_graphics_preview_entrance(), 43);
  EXPECT_EQ(dungeon->rooms()[0x59].render_entrance_blockset(),
            expected_blockset);

  dungeon->OpenModularRoomWorkspaces({0x59, 0x25}, /*lightweight=*/true,
                                     /*open_selector=*/false);
  EXPECT_EQ(dungeon->current_graphics_preview_entrance(), 43);
  EXPECT_EQ(dungeon->rooms()[0x59].render_entrance_blockset(),
            expected_blockset);
}

TEST_F(ProposalWorkspaceSaveTest,
       ProposalControlsWrapAcrossScalesAndFeedbackExcludesRuntimeNoise) {
  auto packet = json::parse(std::ifstream(root_ / "proposal.json"));
  packet["domain"] = "dungeon";
  packet["target"] = 0x36;
  packet["graphics_entrance_slot"] = 0x25;
  Write("proposal.json", packet.dump());

  auto& windows = manager_->window_manager();
  const size_t sid = manager_->GetCurrentSessionId();
  ImGuiIO& io = ImGui::GetIO();
  io.IniFilename = nullptr;
  io.DisplaySize = ImVec2(1280, 800);
  io.DeltaTime = 1.0f / 60.0f;

  ImGui::NewFrame();
  manager_->OpenProposalWorkbench();
  ImGui::Render();

  // Ephemeral runtime/lock files created during an open session must stay out
  // of `changed_files` while being tracked separately.
  Write("Draft.yazeproj/.rom-editor.lock", "{\"pid\":99}");
  Write("Draft.yazeproj/.yaze-message-source-sync.lock", "busy");
  Write("Draft.yazeproj/manifest.json", "{\"modified\":true}");
  Write("Draft.yazeproj/project.yaze.native-save.json", "{\"seq\":7}");

  const auto workspace = core::LoadProposalWorkspace(root_);
  ASSERT_TRUE(workspace.ok()) << workspace.status();
  const auto exported =
      core::ExportProposalFeedback(*workspace, "Looked cleanly docked");
  ASSERT_TRUE(exported.ok()) << exported.status();
  const auto feedback = json::parse(std::ifstream(*exported));
  EXPECT_TRUE(feedback["changed_files"].empty());
  EXPECT_EQ(feedback["ephemeral_changed_files"].size(), 4u);

  // Trigger external ROM conflict banner while local ROM is dirty + Follow is on.
  manager_->SetAutoReloadCleanOnExternalChange(true);
  ASSERT_TRUE(manager_->GetCurrentRom() != nullptr);
  const auto original_bytes = manager_->GetCurrentRom()->vector();
  ASSERT_GT(original_bytes.size(), 0x1236u);
  manager_->GetCurrentRom()->set_dirty(true);
  auto disk_bytes = original_bytes;
  disk_bytes[0x1234] ^= 0x5A;
  {
    std::ofstream rom_out(draft_ / "rom", std::ios::binary | std::ios::trunc);
    rom_out.write(reinterpret_cast<const char*>(disk_bytes.data()),
                  static_cast<std::streamsize>(disk_bytes.size()));
  }
  std::error_code ec;
  fs::last_write_time(
      draft_ / "rom",
      fs::last_write_time(draft_ / "rom", ec) + std::chrono::seconds(5), ec);
  manager_->PollExternalRomChangeForTest();
  ASSERT_TRUE(manager_->external_rom_dirty_conflict_pending());

  const auto draw = [&]() {
    PumpDockedEditorFrames(*manager_, io.DisplaySize, 1);
  };

  PumpDockedEditorFrames(*manager_, io.DisplaySize, 2);
  for (const float scale : {1.0f, 1.25f, 1.5f}) {
    ImGui::GetStyle().FontScaleMain = scale;
    draw();
  }
  ImGui::GetStyle().FontScaleMain = 1.0f;
  draw();

  const auto* descriptor =
      windows.GetWindowDescriptor(sid, "proposal.workbench");
  ASSERT_NE(descriptor, nullptr);
  const auto window_name = windows.GetWorkspaceWindowName(*descriptor);
  ImGuiWindow* proposal_window = ImGui::FindWindowByName(window_name.c_str());
  ASSERT_NE(proposal_window, nullptr);
  EXPECT_TRUE(proposal_window->Active);
  EXPECT_NE(proposal_window->DockId, 0u);
  EXPECT_FALSE(windows.IsWindowPoppedOut(sid, "proposal.workbench"));
  EXPECT_FALSE(proposal_window->SkipItems);
  EXPECT_TRUE(proposal_window->DockTabIsVisible);
  if (auto* lm = ContentRegistry::Context::layout_manager()) {
    EXPECT_EQ(proposal_window->DockId, lm->FindPinNode());
  }

  std::string conflict_log;
  PumpDockedEditorFrames(*manager_, io.DisplaySize, 1, &conflict_log);
  EXPECT_NE(conflict_log.find("Follow Agent Updates"), std::string::npos)
      << conflict_log;
  EXPECT_NE(conflict_log.find("Keep My Edits"), std::string::npos)
      << conflict_log;
  EXPECT_NE(conflict_log.find("Save and export feedback"), std::string::npos)
      << conflict_log;

  // Conflict banner Keep My Edits button clears the pending conflict cleanly.
  ImGui::ActivateItemByID(
      proposal_window->GetID("Keep My Edits##ProposalKeepEdits"));
  draw();
  EXPECT_FALSE(manager_->external_rom_dirty_conflict_pending());
}

TEST_F(ProposalWorkspaceSaveTest, DifferentActiveRomRefusesBeforeWriting) {
  const auto before = Hash(draft_ / "project.yaze");
  fs::copy_file(draft_ / "rom", root_ / "other-rom");
  manager_->GetCurrentRom()->set_filename((root_ / "other-rom").string());
  EXPECT_FALSE(manager_->SaveProposalDraft().ok());
  EXPECT_EQ(Hash(draft_ / "project.yaze"), before);
  EXPECT_FALSE(fs::exists(draft_ / "project.yaze.native-save.json"));
}
}  // namespace
}  // namespace yaze::editor
