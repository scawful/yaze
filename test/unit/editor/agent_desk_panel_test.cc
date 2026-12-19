#include <gtest/gtest.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "app/editor/agent/agent_ui_controller.h"
#include "app/editor/agent/review_board.h"
#include "app/editor/events/core_events.h"
#include "app/editor/layout/layout_presets.h"
#include "app/editor/menu/right_drawer_manager.h"
#include "app/editor/planning/planning_editor.h"
#include "app/editor/registry/content_registry.h"
#include "app/editor/session_types.h"
#include "app/editor/system/session/user_settings.h"
#include "app/editor/system/workspace/panel_admission.h"
#include "app/editor/system/workspace/workspace_window_manager.h"
#include "core/planning_ops_index.h"
#include "core/project.h"
#include "core/project_plan.h"
#include "core/project_plan_agent.h"
#include "core/source_artifact_publisher.h"
#include "imgui/imgui.h"
#include "unique_temp_path.h"

#ifdef YAZE_HAS_AGENT_DESK_UI
#include "app/editor/agent/ui/window/agent_desk_panel.h"
#include "app/editor/agent/ui/window/agent_runner_panel.h"
#include "cli/service/ai/provider_ids.h"
#endif

namespace yaze::editor {
namespace {

namespace fs = std::filesystem;

void WriteTextFile(const fs::path& path, const std::string& content) {
  fs::create_directories(path.parent_path());
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  ASSERT_TRUE(out.is_open()) << path;
  out << content;
  ASSERT_TRUE(out.good()) << path;
}

std::string ReadTextFile(const fs::path& path) {
  std::ifstream in(path, std::ios::binary);
  return std::string(std::istreambuf_iterator<char>(in), {});
}

// ============================================================================
// LayoutPresets & PanelAdmission Contracts (Agent + Planning)
// ============================================================================

TEST(LayoutPresetsAgentAndPlanningTest,
     AgentPresetHasModernIdsAndZeroStaleIds) {
  const auto preset = LayoutPresets::GetDefaultPreset(EditorType::kAgent);
  const std::vector<std::string> expected_defaults = {
      LayoutPresets::Panels::kAgentDesk,
      LayoutPresets::Panels::kAgentRunner,
  };
  EXPECT_EQ(preset.default_visible_panels, expected_defaults);
  EXPECT_EQ(preset.panel_positions.at(LayoutPresets::Panels::kAgentDesk),
            DockPosition::Center);
  EXPECT_EQ(preset.panel_positions.at(LayoutPresets::Panels::kAgentRunner),
            DockPosition::Right);
  ASSERT_EQ(preset.optional_panels.size(), 1u);
  EXPECT_EQ(preset.optional_panels[0],
            LayoutPresets::Panels::kAgentReviewBoards);

  const auto all_ids = LayoutPresets::GetAllPanelsForEditor(EditorType::kAgent);
  const std::set<std::string> all_set(all_ids.begin(), all_ids.end());
  for (const char* stale :
       {"agent.chat", "agent.configuration", "agent.status",
        "agent.prompt_editor", "agent.profiles", "agent.history",
        "agent.metrics", "agent.builder", "agent.knowledge"}) {
    EXPECT_EQ(all_set.count(stale), 0u) << "Stale panel ID returned: " << stale;
    EXPECT_EQ(preset.panel_positions.count(stale), 0u)
        << "Stale position entry: " << stale;
  }

  EXPECT_NE(FindFirstClassPanelEntry(LayoutPresets::Panels::kAgentDesk),
            nullptr);
  EXPECT_NE(FindFirstClassPanelEntry(LayoutPresets::Panels::kAgentRunner),
            nullptr);
}

TEST(LayoutPresetsAgentAndPlanningTest,
     PlanningOpensOverviewWithOptionalTools) {
  const auto preset = LayoutPresets::GetDefaultPreset(EditorType::kPlanning);
  EXPECT_EQ(
      preset.default_visible_panels,
      (std::vector<std::string>{LayoutPresets::Panels::kPlanningOverview}));
  EXPECT_EQ(preset.optional_panels,
            (std::vector<std::string>{LayoutPresets::Panels::kPlanningRoute,
                                      LayoutPresets::Panels::kPlanningOps}));
  EXPECT_EQ(preset.panel_positions.at(LayoutPresets::Panels::kPlanningOverview),
            DockPosition::Center);
  EXPECT_EQ(preset.panel_positions.at(LayoutPresets::Panels::kPlanningRoute),
            DockPosition::Right);
  EXPECT_EQ(preset.panel_positions.at(LayoutPresets::Panels::kPlanningOps),
            DockPosition::Bottom);
  for (const auto& id : {LayoutPresets::Panels::kPlanningOverview,
                         LayoutPresets::Panels::kPlanningRoute,
                         LayoutPresets::Panels::kPlanningOps}) {
    EXPECT_NE(FindFirstClassPanelEntry(id), nullptr) << id;
  }
}

// ============================================================================
// PlanningEditor Queue & Ops Panel Tests
// ============================================================================

TEST(PlanningEditorOpsTest, QueueFilteringByStatusAndSearchQuery) {
  std::vector<core::PlanningQueueItem> items = {
      {.id = "Q1",
       .title = "Audit overworld seam",
       .owner = "alex",
       .status = "Open",
       .normalized_status = "open",
       .targets = {"map:0x2B"}},
      {.id = "Q2",
       .title = "Wire dungeon shutter",
       .owner = "sam",
       .status = "In Progress",
       .normalized_status = "in_progress",
       .targets = {"room:0x04A"}},
      {.id = "Q3",
       .title = "Verify boss palette",
       .owner = "alex",
       .status = "Ready",
       .normalized_status = "ready"},
      {.id = "Q4",
       .title = "Wait for canon ruling",
       .owner = "pat",
       .status = "Held",
       .normalized_status = "held"},
      {.id = "Q5",
       .title = "Blocked on lock",
       .owner = "pat",
       .status = "Blocked",
       .normalized_status = "blocked"},
  };

  EXPECT_EQ(FilterPlanningQueueItems(items, PlanningQueueFilter::kOpen),
            (std::vector<int>{0}));
  EXPECT_EQ(FilterPlanningQueueItems(items, PlanningQueueFilter::kInProgress),
            (std::vector<int>{1}));
  EXPECT_EQ(FilterPlanningQueueItems(items, PlanningQueueFilter::kReady),
            (std::vector<int>{2}));
  EXPECT_EQ(FilterPlanningQueueItems(items, PlanningQueueFilter::kHeld),
            (std::vector<int>{3, 4}));
  EXPECT_EQ(FilterPlanningQueueItems(items, PlanningQueueFilter::kAll).size(),
            5u);

  // Search matches ID, owner, title, and targets case-insensitively.
  EXPECT_EQ(FilterPlanningQueueItems(items, PlanningQueueFilter::kAll, "0x04a"),
            (std::vector<int>{1}));
  EXPECT_EQ(FilterPlanningQueueItems(items, PlanningQueueFilter::kAll, "ALEX"),
            (std::vector<int>{0, 2}));
}

TEST(PlanningEditorOpsTest,
     RegistersOpsPanelSyncsSnapshotAndPublishesAskEvent) {
  const fs::path dir = test::UniqueTempPath("planning_ops_ui");
  fs::create_directories(dir);
  const fs::path project_path = dir / "sample.yaze";
  const fs::path plan_path = dir / "sample.plan.json";
  const fs::path queue_path = dir / "QUEUE_ACTIVE.md";
  const fs::path locks_path = dir / "ACTIVE_LOCKS.md";

  WriteTextFile(
      project_path,
      "[project]\nname=Sample Hack\n"
      "[planning]\nfile=sample.plan.json\nqueue_file=QUEUE_ACTIVE.md\n"
      "locks_file=ACTIVE_LOCKS.md\nreview_boards_dir=review_boards\n"
      "proposals_dir=proposals\n");
  ASSERT_TRUE(core::ProjectPlan::CreateEmpty("Sample Plan")
                  .SaveToFile(plan_path.string())
                  .ok());
  WriteTextFile(queue_path,
                "| # | Work | Source | Decision | Owner | Status |\n"
                "|---|---|---|---|---|---|\n"
                "| Q10 | Inspect map:0x12 seam | audit | open | dev | Open |\n"
                "| Q11 | Check room:0x0C door | audit | ok | qa | Ready |\n");
  WriteTextFile(locks_path,
                "## Active Locks\n"
                "- **dev**: editing map 0x12 seam (blocking)\n");

  project::YazeProject project;
  ASSERT_TRUE(project.Open(project_path.string()).ok());

  WorkspaceWindowManager wm;
  wm.RegisterSession(0);
  wm.SetActiveSession(0);

  EventBus bus;
  auto* prev_bus = ContentRegistry::Context::event_bus();
  ContentRegistry::Context::SetEventBus(&bus);
  AgentPromptSeedRequestEvent received_event;
  bool event_received = false;
  bus.Subscribe<AgentPromptSeedRequestEvent>(
      [&](const AgentPromptSeedRequestEvent& e) {
        received_event = e;
        event_received = true;
      });

  PlanningEditor editor;
  EditorDependencies deps;
  deps.project = &project;
  deps.window_manager = &wm;
  deps.session_id = 0;
  editor.SetDependencies(deps);
  editor.Initialize();

  ASSERT_NE(wm.GetWindowDescriptor(0, "planning.overview"), nullptr);
  ASSERT_NE(wm.GetWindowDescriptor(0, "planning.route"), nullptr);
  ASSERT_NE(wm.GetWindowDescriptor(0, "planning.ops"), nullptr);
  EXPECT_TRUE(AuditPanelAdmission(wm, 0).empty());

  ASSERT_TRUE(editor.Update().ok());
  ASSERT_TRUE(editor.RefreshOpsSnapshot().ok());
  ASSERT_TRUE(editor.ops_snapshot().has_value());
  EXPECT_EQ(editor.ops_snapshot()->queue_items.size(), 2u);
  EXPECT_EQ(editor.ops_snapshot()->locks.size(), 1u);
  EXPECT_TRUE(editor.ops_snapshot()->validation.ok());

  editor.AskAgentAboutQueueItem(editor.ops_snapshot()->queue_items[0]);
  EXPECT_TRUE(event_received);
  EXPECT_NE(received_event.title.find("Q10"), std::string::npos);
  EXPECT_NE(received_event.context.find("map:0x12"), std::string::npos);
  EXPECT_TRUE(received_event.open_drawer);

  ContentRegistry::Context::SetEventBus(prev_bus);
  std::error_code ec;
  fs::remove_all(dir, ec);
}

// ============================================================================
// AgentDeskPanel, AgentRunnerView & AgentUiController Tests
// ============================================================================

#ifdef YAZE_HAS_AGENT_DESK_UI

TEST(AgentDeskPanelTest, CountsAndFiltersAllUnifiedProposalKinds) {
  std::vector<core::UnifiedProposalEntry> entries = {
      {.kind = core::UnifiedProposalKind::kReviewBoard,
       .id = "rb-1",
       .title = "East Village Border",
       .author = "agent-a",
       .status = "current",
       .target = "map:0x2A",
       .waiting_on_user = true},
      {.kind = core::UnifiedProposalKind::kLiveOverworld,
       .id = "ow-1",
       .title = "Shoreline Tiles",
       .author = "agent-b",
       .status = "pending",
       .target = "map:0x05",
       .waiting_on_user = true},
      {.kind = core::UnifiedProposalKind::kLandingRequest,
       .id = "land-1",
       .title = "Land cave palette fix",
       .author = "agent-c",
       .status = "pending",
       .waiting_on_user = true},
      {.kind = core::UnifiedProposalKind::kPlanAgentUpdate,
       .id = "plan-1",
       .title = "Update D2 status",
       .author = "agent-d",
       .status = "applied",
       .waiting_on_user = false},
  };

  const AgentInboxCounts counts = CountAgentInboxEntries(entries);
  EXPECT_EQ(counts.waiting, 3);
  EXPECT_EQ(counts.review_boards, 1);
  EXPECT_EQ(counts.live_proposals, 1);
  EXPECT_EQ(counts.landing_requests, 1);
  EXPECT_EQ(counts.plan_updates, 1);
  EXPECT_EQ(counts.total, 4);

  EXPECT_EQ(FilterAgentInboxEntries(entries, AgentInboxFilter::kWaitingOnYou),
            (std::vector<int>{0, 1, 2}));
  EXPECT_EQ(FilterAgentInboxEntries(entries, AgentInboxFilter::kReviewBoards),
            (std::vector<int>{0}));
  EXPECT_EQ(FilterAgentInboxEntries(entries, AgentInboxFilter::kLiveProposals),
            (std::vector<int>{1}));
  EXPECT_EQ(
      FilterAgentInboxEntries(entries, AgentInboxFilter::kLandingRequests),
      (std::vector<int>{2}));
  EXPECT_EQ(FilterAgentInboxEntries(entries, AgentInboxFilter::kPlanUpdates),
            (std::vector<int>{3}));
  EXPECT_EQ(FilterAgentInboxEntries(entries, AgentInboxFilter::kAll, "0x05"),
            (std::vector<int>{1}));
}

TEST(AgentDeskPanelTest, LandingBaseHashComparisonCoversAllStates) {
  EXPECT_EQ(CompareLandingBaseHash("", "abc"),
            LandingHashCheck::kMissingBaseHash);
  EXPECT_EQ(CompareLandingBaseHash("ABCDEF", ""),
            LandingHashCheck::kNoRomLoaded);
  EXPECT_EQ(CompareLandingBaseHash("ABCDEF01", "abcdef01"),
            LandingHashCheck::kMatch);
  EXPECT_EQ(CompareLandingBaseHash("ABCDEF01", "deadbeef"),
            LandingHashCheck::kMismatch);
}

TEST(AgentDeskPanelTest,
     ApplyPlanAgentUpdatePacketIsCasSafeAndPreservesHumanNotes) {
  const fs::path dir = test::UniqueTempPath("agent_desk_plan_apply");
  fs::create_directories(dir);
  const fs::path plan_path = dir / "project.plan.json";
  const fs::path packet_path = dir / "update.json";

  constexpr char kPlanJson[] = R"({
    "schema": "yaze.plan/1",
    "title": "Demo Plan",
    "route": {
      "steps": [{"id": "S1", "title": "Intro", "note": "Keep this human note"}]
    },
    "decisions": [
      {"id": "dec-1", "title": "Door style", "status": "open", "answer": "Human answer"}
    ]
  })";
  auto parsed_plan = core::ProjectPlan::Parse(kPlanJson);
  ASSERT_TRUE(parsed_plan.ok()) << parsed_plan.status();
  ASSERT_TRUE(parsed_plan->SaveToFile(plan_path.string()).ok());
  const std::string base_sha =
      core::ComputeSourceArtifactSha256(ReadTextFile(plan_path));

  // First try with a stale base hash -> must fail without touching file.
  WriteTextFile(
      packet_path,
      R"({"schema":"yaze.plan.agent_update/1","base_sha256":"0000000000000000",)"
      R"("agent":"test-agent","observed_utc":"2026-11-18T12:00:00Z",)"
      R"("observations":{"step:S1":{"state":"READY","summary":"Checked"}}})");
  const std::string before_bytes = ReadTextFile(plan_path);
  auto stale_res =
      ApplyPlanAgentUpdatePacket(plan_path.string(), packet_path.string());
  EXPECT_FALSE(stale_res.ok());
  EXPECT_EQ(ReadTextFile(plan_path), before_bytes);

  // Now supply matching base_sha256 -> applies observations, preserves human fields.
  WriteTextFile(
      packet_path,
      std::string(R"({"schema":"yaze.plan.agent_update/1","base_sha256":")") +
          base_sha +
          R"(","agent":"test-agent","observed_utc":"2026-11-18T12:00:00Z",)"
          R"("observations":{"step:S1":{"state":"READY","summary":"Checked"}}})");
  auto applied =
      ApplyPlanAgentUpdatePacket(plan_path.string(), packet_path.string());
  ASSERT_TRUE(applied.ok()) << applied.status();
  EXPECT_TRUE(applied->written);

  auto reloaded = core::ProjectPlan::LoadFromFile(plan_path.string());
  ASSERT_TRUE(reloaded.ok()) << reloaded.status();
  EXPECT_EQ(reloaded->route_steps[0].note, "Keep this human note");
  EXPECT_EQ(reloaded->decisions[0].answer, "Human answer");
  const auto* obs = core::FindPlanAgentObservation(*reloaded, "step:S1");
  ASSERT_NE(obs, nullptr);
  EXPECT_EQ(obs->at("state"), "READY");

  std::error_code ec;
  fs::remove_all(dir, ec);
}

TEST(AgentDeskPanelTest, RunnerCoversAllBackendsAndRunsAsyncWithFakeTransport) {
  AgentRunnerView runner;
  std::set<std::string> ids;
  for (const auto& b : runner.backends()) {
    ids.insert(b.provider_id);
  }
  for (const char* expected :
       {cli::kProviderClaudeCode, cli::kProviderCodex,
        cli::kProviderCursorAgent, cli::kProviderAgy, cli::kProviderGeminiCli,
        cli::kProviderLmStudio, cli::kProviderOllama, cli::kProviderLlamaCpp,
        cli::kProviderOpenAiCompatible}) {
    EXPECT_EQ(ids.count(expected), 1u) << "Missing backend: " << expected;
  }

  auto fake_transport = [](const cli::OpenAiHttpRequest& req)
      -> absl::StatusOr<cli::OpenAiHttpResponse> {
    if (req.method == "GET") {
      if (req.url.find("1234") != std::string::npos) {
        return cli::OpenAiHttpResponse{200,
                                       R"({"data":[{"id":"qwen2.5-coder"}]})"};
      }
      return absl::UnavailableError("offline");
    }
    return cli::OpenAiHttpResponse{
        200,
        R"({"choices":[{"message":{"content":"Looks clean.\n```bash\nz3ed rom-info --rom=test.sfc\n```","reasoning_content":"Verified header."}}]})"};
  };

  cli::AgentBackendProbeOptions probe_opts;
  probe_opts.probe_cli = false;
  probe_opts.probe_local = true;
  probe_opts.local_transport = fake_transport;
  runner.ProbeSyncForTest(probe_opts);
  EXPECT_GE(runner.AvailableBackendCount(), 1);
  EXPECT_EQ(runner.selected_provider(), cli::kProviderLmStudio);

  runner.SeedPrompt("Queue Q1", "Target map:0x10", "Check map 0x10");
  EXPECT_EQ(runner.seeded_title(), "Queue Q1");
  EXPECT_EQ(runner.prompt_text(), "Check map 0x10");

  cli::SetAgentBackendTransportForTest(fake_transport);
  runner.StartRunAsync();
  const auto deadline =
      std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (runner.is_running() && std::chrono::steady_clock::now() < deadline) {
    runner.PollAsyncResults();
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  runner.PollAsyncResults();
  cli::SetAgentBackendTransportForTest({});

  EXPECT_FALSE(runner.is_running());
  ASSERT_TRUE(runner.last_response().has_value()) << runner.last_error();
  EXPECT_NE(runner.last_response()->text_response.find("Looks clean"),
            std::string::npos);
  EXPECT_EQ(runner.last_response()->reasoning, "Verified header.");
  ASSERT_FALSE(runner.last_response()->commands.empty());
  EXPECT_NE(runner.last_response()->commands[0].find("rom-info --rom=test.sfc"),
            std::string::npos);

  runner.ClearSeededContext();
  EXPECT_TRUE(runner.seeded_title().empty());
  runner.Shutdown();
}

TEST(AgentDeskPanelTest, ControllerLifecycleRegistersPanelsAndSeedsRunner) {
  WorkspaceWindowManager wm;
  wm.RegisterSession(0);
  wm.SetActiveSession(0);
  RightDrawerManager drawer;

  {
    AgentUiController controller;
    EXPECT_FALSE(controller.IsAvailable());
    controller.Initialize(nullptr, nullptr, &drawer, &wm, nullptr);
    EXPECT_TRUE(controller.IsAvailable());
    EXPECT_EQ(controller.GetAgentEditor(), nullptr);
    EXPECT_EQ(controller.GetContext(), nullptr);
    EXPECT_TRUE(controller.Update().ok());

    const auto* desk_desc = wm.GetWindowDescriptor(0, "agent.desk");
    const auto* runner_desc = wm.GetWindowDescriptor(0, "agent.runner");
    ASSERT_NE(desk_desc, nullptr);
    ASSERT_NE(runner_desc, nullptr);
    EXPECT_EQ(desk_desc->presentation.role,
              WindowPresentationRole::kCoreWorkspace);
    EXPECT_EQ(runner_desc->presentation.role,
              WindowPresentationRole::kCoreWorkspace);
    EXPECT_TRUE(AuditPanelAdmission(wm, 0).empty());

    controller.SeedRunnerPrompt("Task 42", "Context text", "Run check",
                                /*open_drawer=*/true);
    ASSERT_NE(controller.runner_view(), nullptr);
    EXPECT_EQ(controller.runner_view()->seeded_title(), "Task 42");
    EXPECT_EQ(controller.runner_view()->prompt_text(), "Run check");
    EXPECT_EQ(drawer.GetActiveDrawer(),
              RightDrawerManager::DrawerType::kAgentChat);
  }
  // Destroying controller before wm must leave no hanging threads or crash.
  EXPECT_TRUE(AuditPanelAdmission(wm, 0).empty());
}

TEST(AgentDeskPanelTest, RenderSmokeDeskRunnerDrawerAndPlanningOps) {
  ImGuiContext* ctx = ImGui::CreateContext();
  ImGui::SetCurrentContext(ctx);
  ImGuiIO& io = ImGui::GetIO();
  io.IniFilename = nullptr;
  io.DisplaySize = ImVec2(1280.0f, 720.0f);
  io.DeltaTime = 1.0f / 60.0f;
  io.Fonts->AddFontDefault();
  io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;

  WorkspaceWindowManager wm;
  wm.RegisterSession(0);
  wm.SetActiveSession(0);
  RightDrawerManager drawer;
  AgentUiController controller;
  controller.Initialize(nullptr, nullptr, &drawer, &wm, nullptr);

  core::PlanningOpsSnapshot snap;
  snap.proposals.push_back({.kind = core::UnifiedProposalKind::kReviewBoard,
                            .id = "rb-smoke",
                            .title = "Smoke Review Board",
                            .author = "agent",
                            .summary = "Check bridge seam",
                            .status = "current",
                            .waiting_on_user = true});
  controller.desk_view()->LoadSnapshotForTest(snap);

  cli::AgentBackendProbeOptions probe_opts;
  probe_opts.probe_cli = false;
  probe_opts.probe_local = false;
  controller.runner_view()->ProbeSyncForTest(probe_opts);
  controller.runner_view()->SeedPrompt("Smoke", "Context", "Hello");

  ImGui::NewFrame();
  ImGui::SetNextWindowSize(ImVec2(800, 600));
  if (ImGui::Begin("AgentDeskSmoke")) {
    controller.desk_view()->Draw();
  }
  ImGui::End();
  ImGui::SetNextWindowSize(ImVec2(480, 600));
  if (ImGui::Begin("AgentRunnerSmoke")) {
    controller.runner_view()->Draw();
  }
  ImGui::End();
  drawer.OpenDrawer(RightDrawerManager::DrawerType::kAgentChat);
  drawer.Draw();
  ImGui::Render();

  ImGui::NewFrame();
  drawer.OpenDrawer(RightDrawerManager::DrawerType::kProposals);
  drawer.Draw();
  ImGui::Render();

  controller.runner_view()->Shutdown();
  ImGui::DestroyContext(ctx);
}

TEST(AgentDeskPanelTest, OpenLiveProposalsForwardsPacketPathToReviewAction) {
  WorkspaceWindowManager wm;
  wm.RegisterSession(0);
  wm.SetActiveSession(0);
  RightDrawerManager drawer;
  AgentUiController controller;
  controller.Initialize(nullptr, nullptr, &drawer, &wm, nullptr);

  AgentReviewActionChip captured;
  int action_calls = 0;
  controller.SetReviewActionCallback(
      [&](const AgentReviewActionChip& chip) -> absl::Status {
        captured = chip;
        ++action_calls;
        return absl::OkStatus();
      });

  controller.OpenLiveProposals(0x12, "proposals/packet_0x12.json");
  EXPECT_EQ(action_calls, 1);
  EXPECT_EQ(captured.command, "proposal.load");
  EXPECT_EQ(captured.proposal_path, "proposals/packet_0x12.json");
  ASSERT_TRUE(captured.map_id.has_value());
  EXPECT_EQ(*captured.map_id, 0x12);
}

TEST(AgentDeskPanelTest, AutonomyModeHelpersAndControllerSync) {
  EXPECT_EQ(
      std::string(AgentAutonomyModeLabel(AgentAutonomyMode::kSuggestOnly)),
      "Suggest Only");
  EXPECT_EQ(
      std::string(AgentAutonomyModeLabel(AgentAutonomyMode::kStageProposal)),
      "Stage Proposal");
  EXPECT_EQ(std::string(AgentAutonomyModeLabel(AgentAutonomyMode::kAutoVerify)),
            "Auto-Verify");

  for (const AgentAutonomyMode mode :
       {AgentAutonomyMode::kSuggestOnly, AgentAutonomyMode::kStageProposal,
        AgentAutonomyMode::kAutoVerify}) {
    EXPECT_EQ(ParseAgentAutonomyMode(AgentAutonomyModeKey(mode)), mode);
    EXPECT_EQ(ParseAgentAutonomyMode(AgentAutonomyModeLabel(mode)), mode);
    EXPECT_NE(AgentAutonomyModeIcon(mode)[0], '\0');
    EXPECT_NE(AgentAutonomyModeDescription(mode)[0], '\0');
    EXPECT_NE(AgentAutonomyModePromptDirective(mode)[0], '\0');
  }
  EXPECT_EQ(ParseAgentAutonomyMode("  AUTO-VERIFY "),
            AgentAutonomyMode::kAutoVerify);
  EXPECT_FALSE(ParseAgentAutonomyMode("yolo_overwrite").has_value());

  WorkspaceWindowManager wm;
  wm.RegisterSession(0);
  wm.SetActiveSession(0);
  RightDrawerManager drawer;
  AgentUiController controller;
  controller.Initialize(nullptr, nullptr, &drawer, &wm, nullptr);

  EXPECT_EQ(controller.autonomy_mode(), AgentAutonomyMode::kSuggestOnly);
  EXPECT_EQ(controller.runner_view()->autonomy_mode(),
            AgentAutonomyMode::kSuggestOnly);
  EXPECT_EQ(controller.desk_view()->autonomy_mode(),
            AgentAutonomyMode::kSuggestOnly);
  EXPECT_NE(
      controller.runner_view()->BuildSystemInstruction().find("SUGGEST_ONLY"),
      std::string::npos);

  controller.SetAutonomyMode(AgentAutonomyMode::kStageProposal);
  EXPECT_EQ(controller.runner_view()->autonomy_mode(),
            AgentAutonomyMode::kStageProposal);
  EXPECT_EQ(controller.desk_view()->autonomy_mode(),
            AgentAutonomyMode::kStageProposal);
  EXPECT_NE(
      controller.runner_view()->BuildSystemInstruction().find("STAGE_PROPOSAL"),
      std::string::npos);

  // Runner UI change propagates back to controller and desk view.
  controller.runner_view()->SetAutonomyMode(AgentAutonomyMode::kAutoVerify);
  EXPECT_EQ(controller.autonomy_mode(), AgentAutonomyMode::kAutoVerify);
  EXPECT_EQ(controller.desk_view()->autonomy_mode(),
            AgentAutonomyMode::kAutoVerify);
  EXPECT_NE(
      controller.runner_view()->BuildSystemInstruction().find("AUTO_VERIFY"),
      std::string::npos);
}

TEST(AgentDeskPanelTest, ClearHistoryRequiresConfirmationBeforeDiscarding) {
  AgentRunnerView runner;
  EXPECT_FALSE(runner.HasClearableHistory());
  runner.RequestClearHistory();
  EXPECT_FALSE(runner.has_pending_clear_history());

  AgentRunnerTurn turn1;
  turn1.prompt = "Check dungeon door";
  turn1.autonomy_mode = AgentAutonomyMode::kSuggestOnly;
  cli::AgentResponse resp1;
  resp1.text_response = "Door alignment looks valid.";
  turn1.response = resp1;
  runner.AppendHistoryTurnForTest(std::move(turn1));

  AgentRunnerTurn turn2;
  turn2.prompt = "Verify palette";
  turn2.autonomy_mode = AgentAutonomyMode::kAutoVerify;
  turn2.error = "Backend offline";
  runner.AppendHistoryTurnForTest(std::move(turn2));

  ASSERT_EQ(runner.history().size(), 2u);
  EXPECT_TRUE(runner.HasClearableHistory());

  // Requesting clear must not discard history before confirmation.
  runner.RequestClearHistory();
  EXPECT_TRUE(runner.has_pending_clear_history());
  EXPECT_EQ(runner.history().size(), 2u);

  // Cancelling preserves all turns and prevents accidental confirm.
  runner.CancelClearHistory();
  EXPECT_FALSE(runner.has_pending_clear_history());
  EXPECT_FALSE(runner.ConfirmClearHistory());
  EXPECT_EQ(runner.history().size(), 2u);

  // Confirming clears history, last response, and last error.
  runner.RequestClearHistory();
  ASSERT_TRUE(runner.ConfirmClearHistory());
  EXPECT_FALSE(runner.has_pending_clear_history());
  EXPECT_TRUE(runner.history().empty());
  EXPECT_FALSE(runner.last_response().has_value());
  EXPECT_TRUE(runner.last_error().empty());
  EXPECT_FALSE(runner.HasClearableHistory());
}

TEST(AgentDeskPanelTest, ScrollAnchorPinsAtBottomAndNeverYanksWhenReadingUp) {
  ScrollAnchorState anchor;
  // Initial item while pinned at bottom auto-scrolls.
  EXPECT_TRUE(anchor.Update(/*scroll_y=*/0.0f, /*scroll_max_y=*/0.0f,
                            /*item_count=*/1));
  EXPECT_TRUE(anchor.pinned_to_bottom);
  EXPECT_FALSE(anchor.has_unread_below);

  // Same item count at bottom: stays pinned, no redundant scroll jump.
  EXPECT_FALSE(anchor.Update(/*scroll_y=*/100.0f, /*scroll_max_y=*/100.0f,
                             /*item_count=*/1));
  EXPECT_TRUE(anchor.pinned_to_bottom);

  // New turn arrives while pinned near bottom (within threshold): auto-scrolls.
  EXPECT_TRUE(anchor.Update(/*scroll_y=*/88.0f, /*scroll_max_y=*/100.0f,
                            /*item_count=*/2));
  EXPECT_TRUE(anchor.pinned_to_bottom);
  EXPECT_FALSE(anchor.has_unread_below);

  // User scrolls up to read earlier messages: unpins without jumping.
  EXPECT_FALSE(anchor.Update(/*scroll_y=*/20.0f, /*scroll_max_y=*/200.0f,
                             /*item_count=*/2));
  EXPECT_FALSE(anchor.pinned_to_bottom);
  EXPECT_FALSE(anchor.has_unread_below);

  // New output arrives while scrolled up: NEVER yanks scroll; flags unread.
  EXPECT_FALSE(anchor.Update(/*scroll_y=*/20.0f, /*scroll_max_y=*/280.0f,
                             /*item_count=*/3));
  EXPECT_FALSE(anchor.pinned_to_bottom);
  EXPECT_TRUE(anchor.has_unread_below);

  // Explicit "Jump to latest" re-pins and triggers scroll to bottom.
  anchor.RequestJumpToBottom();
  EXPECT_TRUE(anchor.Update(/*scroll_y=*/20.0f, /*scroll_max_y=*/280.0f,
                            /*item_count=*/3));
  EXPECT_TRUE(anchor.pinned_to_bottom);
  EXPECT_FALSE(anchor.has_unread_below);

  // Clearing history resets anchor cleanly.
  EXPECT_FALSE(anchor.Update(/*scroll_y=*/0.0f, /*scroll_max_y=*/0.0f,
                             /*item_count=*/0));
  EXPECT_TRUE(anchor.pinned_to_bottom);
  EXPECT_FALSE(anchor.has_unread_below);
}

TEST(AgentDeskPanelTest, EvaluateProposalTrustCalibratesAllProposalStates) {
  core::UnifiedProposalEntry landing;
  landing.kind = core::UnifiedProposalKind::kLandingRequest;
  landing.id = "land-1";
  landing.author = "agent-a";
  landing.target = "map:0x2B";
  landing.packet_path = "proposals/land-1.json";

  const auto verified_landing = EvaluateProposalTrust(
      landing, nullptr, LandingHashCheck::kMatch, std::nullopt, 3);
  EXPECT_EQ(verified_landing.state, TrustVerificationState::kVerified);
  EXPECT_EQ(verified_landing.badge_label, "Hash Verified");
  EXPECT_NE(verified_landing.provenance_summary.find("@agent-a"),
            std::string::npos);
  EXPECT_NE(verified_landing.diff_summary.find("3 changes"), std::string::npos);

  const auto mismatch_landing =
      EvaluateProposalTrust(landing, nullptr, LandingHashCheck::kMismatch);
  EXPECT_EQ(mismatch_landing.state, TrustVerificationState::kWarning);
  EXPECT_EQ(mismatch_landing.badge_label, "Hash Mismatch");

  const auto no_rom_landing =
      EvaluateProposalTrust(landing, nullptr, LandingHashCheck::kNoRomLoaded);
  EXPECT_EQ(no_rom_landing.state, TrustVerificationState::kUnverified);

  core::UnifiedProposalEntry plan_entry;
  plan_entry.kind = core::UnifiedProposalKind::kPlanAgentUpdate;
  plan_entry.id = "plan-1";
  plan_entry.author = "agent-b";
  EXPECT_EQ(
      EvaluateProposalTrust(plan_entry, nullptr, std::nullopt, true).state,
      TrustVerificationState::kVerified);
  EXPECT_EQ(
      EvaluateProposalTrust(plan_entry, nullptr, std::nullopt, false).state,
      TrustVerificationState::kWarning);
  EXPECT_EQ(EvaluateProposalTrust(plan_entry).state,
            TrustVerificationState::kUnverified);

  core::UnifiedProposalEntry board_entry;
  board_entry.kind = core::UnifiedProposalKind::kReviewBoard;
  board_entry.status = "superseded";
  EXPECT_EQ(EvaluateProposalTrust(board_entry).state,
            TrustVerificationState::kWarning);
}

TEST(AgentDeskPanelTest, BuildConversationHistorySkipsErrorsAndCapsWindow) {
  std::vector<AgentRunnerTurn> history;
  for (int i = 0; i < 4; ++i) {
    AgentRunnerTurn turn;
    turn.prompt = "Prompt " + std::to_string(i);
    if (i == 1) {
      turn.error = "timeout";
    } else {
      cli::AgentResponse resp;
      resp.text_response = "Reply " + std::to_string(i);
      turn.response = resp;
    }
    history.push_back(std::move(turn));
  }

  // Keep at most 2 prior successful turns (turns 2 and 3) + the new prompt.
  const auto messages =
      BuildAgentConversationHistory(history, "Follow-up question", 2);
  ASSERT_EQ(messages.size(), 5u);
  EXPECT_EQ(messages[0].sender, cli::agent::ChatMessage::Sender::kUser);
  EXPECT_EQ(messages[0].message, "Prompt 2");
  EXPECT_EQ(messages[1].sender, cli::agent::ChatMessage::Sender::kAgent);
  EXPECT_EQ(messages[1].message, "Reply 2");
  EXPECT_EQ(messages[2].sender, cli::agent::ChatMessage::Sender::kUser);
  EXPECT_EQ(messages[2].message, "Prompt 3");
  EXPECT_EQ(messages[3].sender, cli::agent::ChatMessage::Sender::kAgent);
  EXPECT_EQ(messages[3].message, "Reply 3");
  EXPECT_EQ(messages[4].sender, cli::agent::ChatMessage::Sender::kUser);
  EXPECT_EQ(messages[4].message, "Follow-up question");

  EXPECT_TRUE(BuildAgentConversationHistory(history, "   ", 4).empty());
}

TEST(AgentDeskPanelTest, ExtractNativeActionsParsesCommandsTagsAndHexRefs) {
  cli::AgentResponse resp;
  resp.commands = {
      "dungeon-describe-room --room=0x65",
      "overworld-inspect --map 40",
      "graphics-info --sheet=0x3A",
  };
  resp.text_response =
      "Checked room 0x65 and map $28 (duplicate of --map 40). "
      "Also inspect sprite 0xE8 and room 2 of the house (ignored decimal). "
      "Out-of-range room 0x999 is ignored. "
      "[[action:editor.switch:dungeon]] "
      "[[action:panel.open:overworld.proposals]] "
      "[[action:editor.switch:not_an_editor]]";

  const auto actions = ExtractNativeActionsFromAgentResponse(resp, 8);
  ASSERT_EQ(actions.size(), 6u);

  EXPECT_EQ(actions[0].command, "dungeon.select");
  ASSERT_TRUE(actions[0].room_id.has_value());
  EXPECT_EQ(*actions[0].room_id, 0x65);

  EXPECT_EQ(actions[1].command, "overworld.select");
  ASSERT_TRUE(actions[1].map_id.has_value());
  EXPECT_EQ(*actions[1].map_id, 40);

  EXPECT_EQ(actions[2].command, "graphics.select");
  ASSERT_TRUE(actions[2].sheet_id.has_value());
  EXPECT_EQ(*actions[2].sheet_id, 0x3A);

  EXPECT_EQ(actions[3].command, "editor.switch");
  EXPECT_EQ(actions[3].editor, "dungeon");

  EXPECT_EQ(actions[4].command, "panel.open");
  EXPECT_EQ(actions[4].panel, "overworld.proposals");

  EXPECT_EQ(actions[5].command, "sprite.select");
  ASSERT_TRUE(actions[5].sprite_id.has_value());
  EXPECT_EQ(*actions[5].sprite_id, 0xE8);
}

TEST(AgentDeskPanelTest, LiveEditorContextAndUserSettingsDefaultsSync) {
  WorkspaceWindowManager wm;
  wm.RegisterSession(0);
  wm.SetActiveSession(0);
  RightDrawerManager drawer;
  UserSettings settings;
  settings.prefs().ai_provider_name = cli::kProviderOllama;
  settings.prefs().ai_model = "qwen2.5-coder:14b";

  AgentUiController controller;
  controller.Initialize(nullptr, nullptr, &drawer, &wm, &settings);
  controller.SetLiveEditorContextProvider([]() -> AgentLiveEditorContext {
    return {.active_editor = "Dungeon",
            .active_map_id = 0x28,
            .active_room_id = 0x65,
            .active_sheet_id = 0x3A,
            .selection_summary = "Wall object #4"};
  });
  controller.ApplyUserSettingsDefaults();

  ASSERT_NE(controller.runner_view(), nullptr);
  EXPECT_EQ(controller.runner_view()->selected_provider(),
            cli::kProviderOllama);
  EXPECT_EQ(controller.runner_view()->selected_model(), "qwen2.5-coder:14b");

  const auto snap = controller.runner_view()->CaptureContextSnapshot();
  EXPECT_EQ(snap.active_editor, "Dungeon");
  EXPECT_EQ(snap.active_map_id, 0x28);
  EXPECT_EQ(snap.active_room_id, 0x65);
  EXPECT_NE(snap.extra_context.find("0x3A"), std::string::npos);
  EXPECT_NE(snap.extra_context.find("Wall object #4"), std::string::npos);

  // Disabling the editor context chip omits live editor fields.
  controller.runner_view()->SetIncludeEditorContext(false);
  const auto snap_disabled = controller.runner_view()->CaptureContextSnapshot();
  EXPECT_TRUE(snap_disabled.active_editor.empty());
  EXPECT_EQ(snap_disabled.active_room_id, -1);

  // Changing model in runner persists back into UserSettings.
  controller.runner_view()->SetSelectedModel("llama3.2:latest");
  EXPECT_EQ(settings.prefs().ai_model, "llama3.2:latest");
}

TEST(AgentDeskPanelTest,
     TranscriptPersistenceRoundTripsHistoryAndRestoresNativeActions) {
  std::vector<AgentRunnerTurn> turns;
  {
    AgentRunnerTurn t1;
    t1.prompt = "Check room 0x65 and review the proposal";
    t1.autonomy_mode = AgentAutonomyMode::kStageProposal;
    cli::AgentResponse r1;
    r1.text_response =
        "Inspect room 0x65 and "
        "[[action:proposal.load:proposals/patch_01.json]].";
    r1.provider = cli::kProviderOllama;
    r1.model = "qwen2.5-coder:14b";
    r1.latency_seconds = 1.25;
    r1.commands = {"dungeon-describe-room --room=0x65"};
    r1.warnings = {"Read-only preview"};
    t1.response = std::move(r1);
    turns.push_back(std::move(t1));
  }
  {
    AgentRunnerTurn t2;
    t2.prompt = "Second turn";
    t2.autonomy_mode = AgentAutonomyMode::kAutoVerify;
    t2.error = "timeout";
    turns.push_back(std::move(t2));
  }

  const std::string json = SerializeAgentTranscriptJson(turns);
  const auto restored = DeserializeAgentTranscriptJson(json);
  ASSERT_EQ(restored.size(), 2u);
  EXPECT_EQ(restored[0].prompt, "Check room 0x65 and review the proposal");
  EXPECT_EQ(restored[0].autonomy_mode, AgentAutonomyMode::kStageProposal);
  ASSERT_TRUE(restored[0].response.has_value());
  EXPECT_EQ(restored[0].response->model, "qwen2.5-coder:14b");
  EXPECT_EQ(restored[0].response->commands.size(), 1u);
  // Native actions should be re-extracted automatically (room + proposal.load).
  ASSERT_EQ(restored[0].native_actions.size(), 2u);
  EXPECT_EQ(restored[0].native_actions[0].command, "dungeon.select");
  EXPECT_EQ(restored[0].native_actions[1].command, "proposal.load");
  EXPECT_EQ(restored[0].native_actions[1].proposal_path,
            "proposals/patch_01.json");
  EXPECT_EQ(restored[1].error, "timeout");
  EXPECT_EQ(restored[1].autonomy_mode, AgentAutonomyMode::kAutoVerify);

  // Window cap keeps the most recent N turns; malformed JSON returns empty.
  EXPECT_EQ(DeserializeAgentTranscriptJson(json, /*max_turns=*/1).size(), 1u);
  EXPECT_TRUE(DeserializeAgentTranscriptJson("{not valid json").empty());

  // File round-trip via SetProjectContext auto-load + ConfirmClearHistory save.
  const auto temp_dir =
      std::filesystem::temp_directory_path() / "yaze_agent_transcript_test";
  std::error_code ec;
  std::filesystem::remove_all(temp_dir, ec);
  std::filesystem::create_directories(temp_dir, ec);

  project::YazeProject proj;
  proj.workspace_folders.app_data_folder = temp_dir.string();

  AgentRunnerView writer;
  writer.SetProjectContext(&proj);
  writer.AppendHistoryTurnForTest(turns[0]);
  ASSERT_TRUE(writer.SaveTranscriptToFile(writer.transcript_path()));

  AgentRunnerView reader;
  reader.SetProjectContext(&proj);
  ASSERT_EQ(reader.history().size(), 1u);
  EXPECT_EQ(reader.history()[0].prompt, turns[0].prompt);
  EXPECT_EQ(reader.history()[0].native_actions.size(), 2u);

  reader.RequestClearHistory();
  ASSERT_TRUE(reader.ConfirmClearHistory());
  AgentRunnerView after_clear;
  after_clear.SetProjectContext(&proj);
  EXPECT_TRUE(after_clear.history().empty());

  std::filesystem::remove_all(temp_dir, ec);
}

TEST(AgentDeskPanelTest,
     ReadOnlyZ3edCommandGuardBlocksMutationsAndShellSyntax) {
  EXPECT_TRUE(IsReadOnlyZ3edCommand("z3ed rom-info --format=json"));
  EXPECT_TRUE(IsReadOnlyZ3edCommand("dungeon-describe-room --room=0x65"));
  EXPECT_TRUE(
      IsReadOnlyZ3edCommand("overworld-find-tile --map 0x28 --tile 0x10"));

  const auto args =
      SplitZ3edCommandArgs("z3ed dungeon-describe-room --room \"0x65\"");
  ASSERT_EQ(args.size(), 3u);
  EXPECT_EQ(args[0], "dungeon-describe-room");
  EXPECT_EQ(args[1], "--room");
  EXPECT_EQ(args[2], "0x65");

  // Mutating flags/subcommands must be rejected.
  EXPECT_FALSE(IsReadOnlyZ3edCommand("z3ed dungeon-describe-room --write"));
  EXPECT_FALSE(IsReadOnlyZ3edCommand("z3ed dungeon-write-room --room=0x65"));
  EXPECT_FALSE(IsReadOnlyZ3edCommand("z3ed proposal-apply --id=1"));
  EXPECT_FALSE(IsReadOnlyZ3edCommand("z3ed rom-info --output=out.sfc"));
  EXPECT_FALSE(IsReadOnlyZ3edCommand("z3ed rom-info -o out.sfc"));

  // Shell metacharacters and unclosed quotes must be rejected.
  EXPECT_FALSE(IsReadOnlyZ3edCommand("z3ed rom-info; rm -rf /"));
  EXPECT_FALSE(IsReadOnlyZ3edCommand("z3ed rom-info | cat"));
  EXPECT_FALSE(IsReadOnlyZ3edCommand("z3ed rom-info && echo hi"));
  EXPECT_FALSE(IsReadOnlyZ3edCommand("z3ed rom-info $(whoami)"));
  EXPECT_FALSE(IsReadOnlyZ3edCommand("z3ed rom-info \"unclosed"));
  EXPECT_FALSE(IsReadOnlyZ3edCommand("   "));
}

TEST(AgentDeskPanelTest, SlashCommandsDispatchLocallyAndFormatMarkdown) {
  // Normal prompts are not slash commands.
  EXPECT_FALSE(ParseAgentSlashCommand("Inspect room 0x65").has_value());
  EXPECT_FALSE(ParseAgentSlashCommand("/unknown_cmd 123").has_value());
  EXPECT_FALSE(ParseAgentSlashCommand("/room 0x999").has_value());
  EXPECT_FALSE(ParseAgentSlashCommand("/proposal ../secret.json").has_value());

  const auto room_cmd = ParseAgentSlashCommand("/room 0x65");
  ASSERT_TRUE(room_cmd.has_value());
  EXPECT_EQ(room_cmd->kind, AgentSlashCommandKind::kNativeAction);
  EXPECT_EQ(room_cmd->native_action.command, "dungeon.select");
  ASSERT_TRUE(room_cmd->native_action.room_id.has_value());
  EXPECT_EQ(*room_cmd->native_action.room_id, 0x65);

  const auto mode_cmd = ParseAgentSlashCommand("/mode stage");
  ASSERT_TRUE(mode_cmd.has_value());
  EXPECT_EQ(mode_cmd->kind, AgentSlashCommandKind::kAutonomy);
  EXPECT_EQ(mode_cmd->autonomy_mode, AgentAutonomyMode::kStageProposal);

  const auto run_cmd = ParseAgentSlashCommand("/run rom-info --format=json");
  ASSERT_TRUE(run_cmd.has_value());
  EXPECT_EQ(run_cmd->kind, AgentSlashCommandKind::kRunZ3ed);
  EXPECT_EQ(run_cmd->argument, "rom-info --format=json");

  // End-to-end local dispatch through AgentRunnerView without starting an LLM.
  AgentRunnerView runner;
  AgentReviewActionChip dispatched;
  runner.SetNativeActionCallback(
      [&dispatched](const AgentReviewActionChip& chip) {
        dispatched = chip;
        return absl::OkStatus();
      });

  runner.SetPromptText("/map $28");
  runner.StartRunAsync();
  EXPECT_FALSE(runner.is_running());
  EXPECT_TRUE(runner.prompt_text().empty());
  EXPECT_EQ(dispatched.command, "overworld.select");
  ASSERT_TRUE(dispatched.map_id.has_value());
  EXPECT_EQ(*dispatched.map_id, 0x28);

  runner.SetPromptText("/mode auto");
  runner.StartRunAsync();
  EXPECT_EQ(runner.autonomy_mode(), AgentAutonomyMode::kAutoVerify);

  runner.SetPromptText("/help");
  runner.StartRunAsync();
  ASSERT_EQ(runner.history().size(), 1u);
  EXPECT_EQ(runner.history()[0].response->provider, "local");

  const std::string md = FormatAgentTranscriptMarkdown(runner.history());
  EXPECT_NE(md.find("# yaze AI Agent Transcript"), std::string::npos);
  EXPECT_NE(md.find("## Turn 1 [Auto-Verify]"), std::string::npos);
  EXPECT_NE(md.find("/room <hex|dec>"), std::string::npos);
}

TEST(AgentDeskPanelTest, ParseAgentResponseBlocksHandlesMarkdownAndCodeFences) {
  const std::string response =
      "## Room 0x65 Audit\n"
      "Summary line one.\n"
      "Summary line two.\n"
      "\n"
      "- North door is open\n"
      "* Sprite 0xE8 present\n"
      "```sh\n"
      "z3ed dungeon-describe-room --room=0x65\n"
      "```\n"
      "Trailing note.";

  const auto blocks = ParseAgentResponseBlocks(response);
  ASSERT_EQ(blocks.size(), 6u);
  EXPECT_EQ(blocks[0].kind, AgentResponseBlockKind::kHeading);
  EXPECT_EQ(blocks[0].text, "Room 0x65 Audit");
  EXPECT_EQ(blocks[1].kind, AgentResponseBlockKind::kParagraph);
  EXPECT_EQ(blocks[1].text, "Summary line one.\nSummary line two.");
  EXPECT_EQ(blocks[2].kind, AgentResponseBlockKind::kBullet);
  EXPECT_EQ(blocks[2].text, "North door is open");
  EXPECT_EQ(blocks[3].kind, AgentResponseBlockKind::kBullet);
  EXPECT_EQ(blocks[3].text, "Sprite 0xE8 present");
  EXPECT_EQ(blocks[4].kind, AgentResponseBlockKind::kCodeBlock);
  EXPECT_EQ(blocks[4].language, "sh");
  EXPECT_EQ(blocks[4].text, "z3ed dungeon-describe-room --room=0x65");
  EXPECT_EQ(blocks[5].kind, AgentResponseBlockKind::kParagraph);
  EXPECT_EQ(blocks[5].text, "Trailing note.");

  // Unclosed code fence (common mid-stream) still parses cleanly.
  const auto partial =
      ParseAgentResponseBlocks("```65816\nLDA #$01\nSTA $7E0010");
  ASSERT_EQ(partial.size(), 1u);
  EXPECT_EQ(partial[0].kind, AgentResponseBlockKind::kCodeBlock);
  EXPECT_EQ(partial[0].language, "65816");
  EXPECT_EQ(partial[0].text, "LDA #$01\nSTA $7E0010");
}

TEST(AgentDeskPanelTest, ToolOutputCanSeedAgentChatAndSwitchDrawer) {
  WorkspaceWindowManager wm;
  wm.RegisterSession(0);
  wm.SetActiveSession(0);
  RightDrawerManager drawer;
  AgentUiController controller;
  controller.Initialize(nullptr, nullptr, &drawer, &wm, nullptr);

  // Empty tool output returns false.
  EXPECT_FALSE(drawer.SendToolOutputToAgent());

  drawer.SetToolOutput("z3ed Inspection Output",
                       "z3ed dungeon-describe-room --room=0x65",
                       "Room 0x65: 14 objects, 3 sprites");
  drawer.OpenDrawer(RightDrawerManager::DrawerType::kToolOutput);
  EXPECT_EQ(drawer.GetActiveDrawer(),
            RightDrawerManager::DrawerType::kToolOutput);

  ASSERT_TRUE(drawer.SendToolOutputToAgent());
  EXPECT_EQ(drawer.GetActiveDrawer(),
            RightDrawerManager::DrawerType::kAgentChat);
  ASSERT_NE(controller.runner_view(), nullptr);
  EXPECT_EQ(controller.runner_view()->seeded_title(), "z3ed Inspection Output");
  EXPECT_NE(controller.runner_view()->seeded_context().find(
                "Room 0x65: 14 objects, 3 sprites"),
            std::string::npos);
  EXPECT_NE(controller.runner_view()->prompt_text().find(
                "z3ed dungeon-describe-room --room=0x65"),
            std::string::npos);
}

TEST(
    AgentDeskPanelTest,
    ReviewFixesGuardFlagsDistinctProposalsProjectSwitchBoundsAndSettingsDirty) {
  // 1. Leading global flags cannot bypass read-only subcommand/flag checks.
  EXPECT_FALSE(IsReadOnlyZ3edCommand(
      "z3ed --rom=foo.sfc dungeon-set-track-cell --room=0x65"));
  EXPECT_FALSE(IsReadOnlyZ3edCommand("z3ed --write rom-info"));
  EXPECT_FALSE(IsReadOnlyZ3edCommand("z3ed --rom=foo.sfc"));
  EXPECT_FALSE(IsReadOnlyZ3edCommand("z3ed dungeon-add-object --room=0x65"));
  EXPECT_FALSE(IsReadOnlyZ3edCommand("z3ed rom-info --out-dir=/tmp/out"));
  EXPECT_TRUE(IsReadOnlyZ3edCommand("z3ed --rom=write_test.sfc rom-info"));
  EXPECT_TRUE(IsReadOnlyZ3edCommand("z3ed --rom write_test.sfc rom-info"));

  // 2. Distinct proposal.load chips do not collide in deduplication.
  cli::AgentResponse multi_prop;
  multi_prop.text_response =
      "Compare [[action:proposal.load:proposals/a.json]] and "
      "[[action:proposal.load:proposals/b.json]] plus room 0x140, map 0xB5, "
      "and sheet 0xDF.";
  const auto actions = ExtractNativeActionsFromAgentResponse(multi_prop, 8);
  ASSERT_EQ(actions.size(), 5u);
  EXPECT_EQ(actions[0].command, "proposal.load");
  EXPECT_EQ(actions[0].proposal_path, "proposals/a.json");
  EXPECT_EQ(actions[1].command, "proposal.load");
  EXPECT_EQ(actions[1].proposal_path, "proposals/b.json");
  EXPECT_EQ(actions[2].command, "dungeon.select");
  EXPECT_EQ(actions[2].room_id.value_or(-1), 0x140);
  EXPECT_EQ(actions[3].command, "overworld.select");
  EXPECT_EQ(actions[3].map_id.value_or(-1), 0xB5);
  EXPECT_EQ(actions[4].command, "graphics.select");
  EXPECT_EQ(actions[4].sheet_id.value_or(-1), 0xDF);

  // 3. Slash commands accept Special World maps (0xA0..0xBF) & OOSR v2 rooms.
  const auto special_map = ParseAgentSlashCommand("/map 0xB5");
  ASSERT_TRUE(special_map.has_value());
  EXPECT_EQ(special_map->native_action.map_id.value_or(-1), 0xB5);
  const auto oosr_room = ParseAgentSlashCommand("/room 0x140");
  ASSERT_TRUE(oosr_room.has_value());
  EXPECT_EQ(oosr_room->native_action.room_id.value_or(-1), 0x140);

  // 4. Switching to a fresh project or closing clears prior project history.
  const auto root =
      std::filesystem::temp_directory_path() / "yaze_agent_proj_switch_test";
  std::error_code ec;
  std::filesystem::remove_all(root, ec);
  std::filesystem::create_directories(root / "proj_a", ec);
  std::filesystem::create_directories(root / "proj_b", ec);

  project::YazeProject proj_a;
  proj_a.workspace_folders.app_data_folder = (root / "proj_a").string();
  project::YazeProject proj_b;
  proj_b.workspace_folders.app_data_folder = (root / "proj_b").string();

  AgentRunnerView runner;
  runner.SetProjectContext(&proj_a);
  AgentRunnerTurn turn_a;
  turn_a.prompt = "Project A prompt";
  runner.AppendHistoryTurnForTest(std::move(turn_a));
  ASSERT_EQ(runner.history().size(), 1u);

  runner.SetProjectContext(&proj_b);
  EXPECT_TRUE(runner.history().empty());

  runner.SetProjectContext(nullptr);
  EXPECT_TRUE(runner.history().empty());
  std::filesystem::remove_all(root, ec);

  // 5. Settings dirty callback stays quiet on load and fires on user change.
  WorkspaceWindowManager wm;
  wm.RegisterSession(0);
  wm.SetActiveSession(0);
  RightDrawerManager drawer;
  UserSettings settings;
  settings.prefs().ai_provider_name = cli::kProviderOllama;
  settings.prefs().ai_model = "qwen2.5-coder:14b";

  int dirty_calls = 0;
  AgentUiController controller;
  controller.Initialize(nullptr, nullptr, &drawer, &wm, &settings);
  controller.SetSettingsDirtyCallback([&]() { ++dirty_calls; });
  controller.ApplyUserSettingsDefaults();
  EXPECT_EQ(dirty_calls, 0);

  controller.runner_view()->SetSelectedModel("llama3.2:latest");
  EXPECT_EQ(dirty_calls, 1);
  EXPECT_EQ(settings.prefs().ai_model, "llama3.2:latest");
}

#else

TEST(AgentDeskPanelTest, ControllerIsSafeNoOpWhenAgentUiDisabled) {
  AgentUiController controller;
  controller.Initialize(nullptr, nullptr, nullptr, nullptr, nullptr);
  EXPECT_FALSE(controller.IsAvailable());
  EXPECT_FALSE(controller.DrawEmbeddedRunner());
  EXPECT_FALSE(controller.DrawEmbeddedInbox());
  EXPECT_TRUE(controller.Update().ok());
}

#endif  // YAZE_HAS_AGENT_DESK_UI

}  // namespace
}  // namespace yaze::editor
