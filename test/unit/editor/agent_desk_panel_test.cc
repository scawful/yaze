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
