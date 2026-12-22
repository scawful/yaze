#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "absl/strings/str_format.h"
#include "app/editor/oracle/oracle_workflow_navigation.h"
#include "app/editor/oracle/panels/item_progression_panel.h"
#include "app/editor/oracle/panels/world_atlas_panel.h"
#include "app/editor/oracle/planning_board_data.h"
#include "app/editor/overworld/scratch_graphics_return.h"
#include "app/editor/planning/planning_editor.h"
#include "app/editor/system/workspace/editor_panel.h"
#include "app/editor/system/workspace/workspace_window_manager.h"
#include "app/gui/animation/animator.h"
#include "app/gui/app/editor_layout.h"
#include "core/planning_ops_index.h"
#include "core/project.h"
#include "core/project_plan.h"
#include "imgui/imgui.h"
#include "imgui/imgui_internal.h"
#include "nlohmann/json.hpp"
#include "test_utils/scoped_env.h"

namespace yaze::editor {
namespace {

namespace fs = std::filesystem;
using nlohmann::json;

using test::ScopedEnvVar;

class ScopedTempDir {
 public:
  ScopedTempDir() {
    static std::atomic<uint64_t> seq{1};
    const auto now =
        std::chrono::steady_clock::now().time_since_epoch().count();
    path_ = fs::temp_directory_path() /
            ("yaze_popout_parity_" + std::to_string(now) + "_" +
             std::to_string(seq.fetch_add(1)));
    fs::create_directories(path_);
  }
  ~ScopedTempDir() {
    std::error_code ec;
    fs::remove_all(path_, ec);
  }
  const fs::path& path() const { return path_; }

 private:
  fs::path path_;
};

void WriteTextFile(const fs::path& p, const std::string& content) {
  std::error_code ec;
  fs::create_directories(p.parent_path(), ec);
  std::ofstream out(p, std::ios::binary | std::ios::trunc);
  out << content;
}

json ExampleLevelWork() {
  const json record = {
      {"id", "shrine"},
      {"title", "Shrine of Courage"},
      {"state", "Draft"},
      {"owner", "Island team"},
      {"change", "The crystal switch stays readable."},
      {"edit", "Move the switch in Sprites."},
      {"proof", "Checked the four tiles."},
      {"next", "Check the approach."},
      {"check", "Repeat the move after reopening."},
      {"cleanup", "Keep the readback before removing the scratch copy."},
      {"targets", json::array({"room:0x017", "map:0x03", "sprite:0xA9"})}};
  return {{"schema", "yaze.plan-work.v1"},
          {"as_of", "2026-12-22 01:36 UTC"},
          {"saved_sha1", std::string(40, 'a')},
          {"items", json::array({record})}};
}

TEST(PlanWorkListTest, LinksSearchAndBriefKeepTheReviewedRevision) {
  const auto work = PlanWorkSnapshot::Parse(ExampleLevelWork().dump());
  ASSERT_TRUE(work.ok()) << work.status();
  ASSERT_EQ(work->items.size(), 1u);
  const auto& first = work->items[0];
  EXPECT_TRUE(first.Matches("Courage team"));
  EXPECT_TRUE(first.Matches("$017 switch"));
  EXPECT_TRUE(first.Matches("sprite:0xA9"));
  EXPECT_FALSE(first.Matches("Courage castle"));
  EXPECT_TRUE(work->MatchesSave(std::string(40, 'A')));
  EXPECT_FALSE(work->MatchesSave(std::string(40, 'b')));
  EXPECT_FALSE(work->MatchesSave(""));
  const auto brief = work->Brief(first);
  for (const auto& part : {first.next, first.owner, first.cleanup, first.proof,
                           first.check, first.targets[0], work->saved_sha1})
    EXPECT_NE(brief.find(part), std::string::npos);
}

TEST(PlanWorkListTest, RejectsOutOfRangeAndUntrustedNavigation) {
  for (const auto* invalid :
       {"room:0x150", "map:0xC0", "map:0x00tail", "sprite:0x100",
        "file:///tmp/test", "room:0x-1", "shell:0x00"}) {
    auto doc = ExampleLevelWork();
    doc["items"][0]["targets"][1] = invalid;
    EXPECT_FALSE(PlanWorkSnapshot::Parse(doc.dump()).ok()) << invalid;
  }
  auto expanded = ExampleLevelWork();
  expanded["items"][0]["targets"][0] = "room:0x14F";
  EXPECT_TRUE(PlanWorkSnapshot::Parse(expanded.dump()).ok());
  auto bad = ExampleLevelWork();
  bad["items"].push_back(bad["items"][0]);
  EXPECT_FALSE(PlanWorkSnapshot::Parse(bad.dump()).ok());
  bad = ExampleLevelWork();
  bad["items"][0]["title"] = "Fake##work";
  EXPECT_FALSE(PlanWorkSnapshot::Parse(bad.dump()).ok());
  bad = ExampleLevelWork();
  bad["items"][0]["state"] = "Approved";
  EXPECT_FALSE(PlanWorkSnapshot::Parse(bad.dump()).ok());
  EXPECT_FALSE(PlanWorkSnapshot::Parse(std::string(524289, ' ')).ok());
}

TEST(PlanWorkListTest, SwitchingPlanOrPartialRefreshCannotReuseOldJumps) {
  ScopedTempDir tmp;
  auto plan = tmp.path() / "test.plan.json";
  auto work = tmp.path() / "test.plan.work.json";
  WriteTextFile(plan, "private draft remains");
  PlanWorkList list;
  list.Refresh(plan.string(), 0);
  EXPECT_TRUE(list.snapshot().items.empty());
  WriteTextFile(work, ExampleLevelWork().dump());
  list.Refresh(plan.string(), 4);
  ASSERT_EQ(list.snapshot().items.size(), 1u);
  list.Refresh((tmp.path() / "other.json").string(), 4.5);
  EXPECT_TRUE(list.snapshot().items.empty());
  list.Refresh(plan.string(), 4.7);
  ASSERT_EQ(list.snapshot().items.size(), 1u);
  WriteTextFile(work, "{");
  list.Refresh(plan.string(), 5, true);
  EXPECT_TRUE(list.snapshot().items.empty());
  EXPECT_FALSE(list.error().empty());
  WriteTextFile(work, ExampleLevelWork().dump());
  list.Refresh(plan.string(), 8.1);
  EXPECT_TRUE(list.error().empty());
  ASSERT_EQ(list.snapshot().items.size(), 1u);
  std::ifstream input(plan);
  std::string line;
  std::getline(input, line);
  EXPECT_EQ(line, "private draft remains");
}

TEST(PlanWorkListTest, ExpandedMapsReachTheSameOverworldNavigationBus) {
  EventBus bus;
  int map = -1;
  bus.Subscribe<JumpToMapRequestEvent>(
      [&](const JumpToMapRequestEvent& e) { map = e.map_id; });
  for (const int id : {0x00, 0x9F, 0xA0, 0xAA, 0xBF}) {
    const auto key = absl::StrFormat("map:0x%02X", id);
    auto entry = ExampleLevelWork();
    entry["items"][0]["targets"][0] = key;
    ASSERT_TRUE(PlanWorkSnapshot::Parse(entry.dump()).ok());
    EXPECT_TRUE(DispatchWorkflowTargetJump(key, &bus).dispatched);
    EXPECT_EQ(map, id);
  }
  EXPECT_FALSE(DispatchWorkflowTargetJump("map:0xC0", &bus).dispatched);
  EXPECT_FALSE(DispatchWorkflowTargetJump("map:-1", &bus).dispatched);
  EXPECT_EQ(map, 0xBF);
}

TEST(PlanWorkListTest, OpensProjectReportAndKeepsVersionWithEveryRequest) {
  const char* source = std::getenv("YAZE_PLAN_WORK_FIXTURE");
  if (!source || !*source)
    GTEST_SKIP()
        << "Set YAZE_PLAN_WORK_FIXTURE to a project plan with a report";
  PlanWorkList list;
  list.Refresh(source, 0, true);
  ASSERT_TRUE(list.error().empty()) << list.error();
  const auto& report = list.snapshot();
  ASSERT_FALSE(report.items.empty());
  EXPECT_TRUE(report.MatchesSave(report.saved_sha1));
  EventBus bus;
  for (const auto& item : report.items) {
    for (const auto& target : item.targets)
      EXPECT_TRUE(DispatchWorkflowTargetJump(target, &bus).dispatched)
          << target;
    const auto text = report.Brief(item);
    for (const auto& field :
         {item.next, item.check, item.cleanup, report.saved_sha1})
      EXPECT_NE(text.find(field), std::string::npos);
    for (const auto& target : item.targets)
      EXPECT_TRUE(item.Matches(target));
  }
}

class PopoutTestContent final : public WindowContent {
 public:
  PopoutTestContent(std::string id, std::string name, std::string category,
                    WindowPresentationPolicy policy)
      : id_(std::move(id)),
        name_(std::move(name)),
        category_(std::move(category)),
        policy_(std::move(policy)) {}

  std::string GetId() const override { return id_; }
  std::string GetDisplayName() const override { return name_; }
  std::string GetIcon() const override { return ""; }
  std::string GetEditorCategory() const override { return category_; }
  WindowPresentationPolicy GetPresentationPolicy() const override {
    return policy_;
  }
  float GetPreferredWidth() const override { return 520.0f; }
  float GetPreferredHeight() const override { return 380.0f; }

  void Draw(bool* /*p_open*/) override {
    dock_id = ImGui::GetWindowDockID();
    is_docked =
        (ImGui::GetCurrentWindow() != nullptr &&
         ImGui::GetCurrentWindow()->DockNode != nullptr && dock_id != 0);
    ++draws;
  }

  ImGuiID dock_id = 0;
  bool is_docked = false;
  int draws = 0;

 private:
  std::string id_;
  std::string name_;
  std::string category_;
  WindowPresentationPolicy policy_;
};

class WorkspaceWindowPopOutTest : public testing::Test {
 protected:
  void SetUp() override {
    context_ = ImGui::CreateContext();
    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = ImVec2(1600, 1000);
    io.DeltaTime = 1.0f / 60.0f;
    io.ConfigFlags |= ImGuiConfigFlags_DockingEnable;
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    was_reduced_ = gui::GetAnimator().reduced_motion();
    gui::GetAnimator().SetMotionPreferences(
        true, gui::GetAnimator().motion_profile());
    manager_ = std::make_unique<WorkspaceWindowManager>();
    manager_->RegisterSession(0);
    manager_->SetActiveSession(0);
    manager_->SetActiveCategory("Overworld", false);
  }

  void TearDown() override {
    manager_.reset();
    gui::GetAnimator().SetMotionPreferences(
        was_reduced_, gui::GetAnimator().motion_profile());
    ImGui::DestroyContext(context_);
  }

  PopoutTestContent* AddPanel(const std::string& id, const std::string& name,
                              const std::string& category,
                              WindowPresentationPolicy policy,
                              bool open = true) {
    auto panel =
        std::make_unique<PopoutTestContent>(id, name, category, policy);
    auto* ptr = panel.get();
    manager_->RegisterWindowContent(std::move(panel), policy);
    if (open) {
      EXPECT_TRUE(manager_->OpenWindow(0, id));
    }
    return ptr;
  }

  void RunFrame(ImGuiID dock_node = 0x5510,
                const std::vector<std::string>& initial_dock_names = {}) {
    ImGui::NewFrame();
    gui::PanelWindow::ResetFrameTracking();
    if (!dock_initialized_) {
      dock_initialized_ = true;
      ImGui::DockBuilderAddNode(dock_node, ImGuiDockNodeFlags_DockSpace);
      ImGui::DockBuilderSetNodeSize(dock_node, ImVec2(1000, 700));
      for (const auto& win_name : initial_dock_names) {
        ImGui::DockBuilderDockWindow(win_name.c_str(), dock_node);
      }
      ImGui::DockBuilderFinish(dock_node);
    }
    ImGui::SetNextWindowSize(ImVec2(1200, 800));
    ImGui::Begin("MainHost");
    ImGui::DockSpace(dock_node, ImVec2(0, 0), ImGuiDockNodeFlags_KeepAliveOnly);
    ImGui::End();
    manager_->DrawAllVisiblePanels();
    ImGui::EndFrame();
    ImGui::Render();
  }

  ImGuiContext* context_ = nullptr;
  std::unique_ptr<WorkspaceWindowManager> manager_;
  bool was_reduced_ = false;
  bool dock_initialized_ = false;
};

TEST_F(WorkspaceWindowPopOutTest, CatalogReturnReleasesOnlyNewGraphicsFloats) {
  const auto policy = WindowPresentationPolicy::OptionalPopOut();
  auto* pixel = AddPanel("graphics.pixel_editor", "Pixel", "Graphics", policy);
  auto* sheets =
      AddPanel("graphics.sheet_browser_v2", "Sheets", "Graphics", policy);
  ScratchGraphicsReturn visit(*manager_, 0, false);
  manager_->OnEditorSwitch("Overworld", "Graphics");
  visit.AfterLayout(*manager_);
  RunFrame();
  RunFrame();
  ASSERT_TRUE(manager_->IsWindowPoppedOut(0, "graphics.pixel_editor"));
  ASSERT_TRUE(manager_->IsWindowPoppedOut(0, "graphics.sheet_browser_v2"));
  const int before = pixel->draws + sheets->draws;
  manager_->OnEditorSwitch("Graphics", "Overworld");
  visit.Release(*manager_, false);
  RunFrame();
  EXPECT_EQ(pixel->draws + sheets->draws, before);
  EXPECT_TRUE(manager_->IsWindowOpen(0, "graphics.pixel_editor"));
  EXPECT_TRUE(manager_->IsWindowOpen(0, "graphics.sheet_browser_v2"));
  manager_->OnEditorSwitch("Overworld", "Graphics");
  RunFrame();
  EXPECT_GT(pixel->draws + sheets->draws, before);
}

TEST_F(WorkspaceWindowPopOutTest, CatalogReturnKeepsUserWindowsAndReopens) {
  const auto policy = WindowPresentationPolicy::OptionalPopOut();
  const char* pixel = "graphics.pixel_editor";
  const char* sheets = "graphics.sheet_browser_v2";
  AddPanel(pixel, "Pixel", "Graphics", policy);
  AddPanel(sheets, "Sheets", "Graphics", policy);
  ASSERT_TRUE(manager_->PopOutWindow(0, pixel));
  ScratchGraphicsReturn visit(*manager_, 0, false);
  manager_->OnEditorSwitch("Overworld", "Graphics");
  visit.AfterLayout(*manager_);
  RunFrame();
  ASSERT_TRUE(manager_->CloseWindow(0, sheets));
  ASSERT_TRUE(manager_->OpenWindow(0, sheets));
  RunFrame();
  manager_->OnEditorSwitch("Graphics", "Overworld");
  visit.Release(*manager_, false);
  EXPECT_TRUE(manager_->IsWindowPoppedOut(0, pixel));
  EXPECT_TRUE(manager_->IsWindowPoppedOut(0, sheets));
}

TEST_F(WorkspaceWindowPopOutTest, CatalogReturnRestoresScratchTab) {
  const auto policy = WindowPresentationPolicy::CoreWorkspace();
  AddPanel("overworld.scratch", "Scratch", "Overworld", policy);
  AddPanel("overworld.area_graphics", "Area Graphics", "Overworld", policy);
  constexpr ImGuiID dock = 0x5510;
  RunFrame(dock, {"Scratch##overworld.scratch",
                  "Area Graphics##overworld.area_graphics"});
  RunFrame(dock);
  auto* scratch = ImGui::FindWindowByName("Scratch##overworld.scratch");
  ASSERT_NE(scratch, nullptr);
  auto* area =
      ImGui::FindWindowByName("Area Graphics##overworld.area_graphics");
  ASSERT_NE(area, nullptr);
  ASSERT_NE(scratch->DockNode, nullptr);
  ASSERT_EQ(scratch->DockNode, area->DockNode);
  ScratchGraphicsReturn visit(*manager_, 0, false);
  manager_->OnEditorSwitch("Overworld", "Graphics");
  visit.AfterLayout(*manager_);
  manager_->OnEditorSwitch("Graphics", "Overworld");
  visit.Release(*manager_, false);
  ImGui::NewFrame();
  ImGui::FocusWindow(area);
  visit.FocusScratch(*manager_);
  EXPECT_EQ(GImGui->NavWindow, scratch);
  ImGui::EndFrame();
}

TEST_F(WorkspaceWindowPopOutTest, CatalogReturnRestoresPlanArtTab) {
  const auto core = WindowPresentationPolicy::CoreWorkspace();
  const auto optional = WindowPresentationPolicy::OptionalPopOut();
  AddPanel("overworld.scratch", "Scratch", "Overworld", core);
  AddPanel("overworld.plan_art", "Plan Art", "Overworld", optional);
  constexpr ImGuiID dock = 0x5510;
  RunFrame(dock,
           {"Scratch##overworld.scratch", "Plan Art##overworld.plan_art"});
  RunFrame(dock);
  auto* scratch = ImGui::FindWindowByName("Scratch##overworld.scratch");
  ASSERT_NE(scratch, nullptr);
  auto* plan_art = ImGui::FindWindowByName("Plan Art##overworld.plan_art");
  ASSERT_NE(plan_art, nullptr);
  ASSERT_NE(plan_art->DockNode, nullptr);
  ASSERT_EQ(plan_art->DockNode, scratch->DockNode);
  ScratchGraphicsReturn visit(*manager_, 0, false, "overworld.plan_art");
  manager_->OnEditorSwitch("Overworld", "Graphics");
  visit.AfterLayout(*manager_);
  manager_->OnEditorSwitch("Graphics", "Overworld");
  visit.Release(*manager_, false);
  ImGui::NewFrame();
  ImGui::FocusWindow(scratch);
  visit.FocusScratch(*manager_);
  EXPECT_EQ(GImGui->NavWindow, plan_art);
  ImGui::EndFrame();
}

TEST_F(WorkspaceWindowPopOutTest, CatalogReturnHonorsNewPin) {
  const auto policy = WindowPresentationPolicy::OptionalPopOut();
  AddPanel("graphics.pixel_editor", "Pixel", "Graphics", policy);
  ScratchGraphicsReturn visit(*manager_, 0, false);
  manager_->OnEditorSwitch("Overworld", "Graphics");
  visit.AfterLayout(*manager_);
  RunFrame();
  manager_->SetWindowPinned(0, "graphics.pixel_editor", true);
  manager_->OnEditorSwitch("Graphics", "Overworld");
  visit.Release(*manager_, false);
  EXPECT_TRUE(manager_->IsWindowPoppedOut(0, "graphics.pixel_editor"));
}

TEST_F(WorkspaceWindowPopOutTest, CatalogReturnHonorsPinAndPendingEdits) {
  const auto policy = WindowPresentationPolicy::OptionalPopOut();
  AddPanel("graphics.pixel_editor", "Pixel", "Graphics", policy);
  AddPanel("graphics.sheet_browser_v2", "Sheets", "Graphics", policy);
  ScratchGraphicsReturn visit(*manager_, 0, false);
  manager_->OnEditorSwitch("Overworld", "Graphics");
  visit.AfterLayout(*manager_);
  RunFrame();
  manager_->SetWindowPinned(0, "graphics.pixel_editor", true);
  manager_->OnEditorSwitch("Graphics", "Overworld");
  visit.Release(*manager_, true);
  EXPECT_TRUE(manager_->IsWindowPinned(0, "graphics.pixel_editor"));
  EXPECT_TRUE(manager_->IsWindowPoppedOut(0, "graphics.sheet_browser_v2"));
}

TEST_F(WorkspaceWindowPopOutTest,
       PopOutAndDockBackRestoresRememberedDockIdForCoreAndOptionalPanels) {
  auto core_policy = WindowPresentationPolicy::CoreWorkspace();
  core_policy.allow_popout =
      false;  // Verify explicit PopOutWindow works on any admitted panel.
  auto* ow_canvas =
      AddPanel("ow.canvas", "Overworld Canvas", "Overworld", core_policy, true);
  auto* ow_props = AddPanel("ow.props", "Map Properties", "Overworld",
                            WindowPresentationPolicy::OptionalPopOut(), true);

  const std::vector<std::string> initial_names = {
      "Overworld Canvas##ow.canvas",
      "Map Properties##ow.props",
  };
  constexpr ImGuiID kDockNode = 0x5510;
  RunFrame(kDockNode, initial_names);
  ASSERT_TRUE(ow_canvas->is_docked);
  ASSERT_TRUE(ow_props->is_docked);
  const ImGuiID remembered_canvas_dock = ow_canvas->dock_id;
  ASSERT_NE(remembered_canvas_dock, 0u);
  EXPECT_FALSE(manager_->IsWindowPoppedOut(0, "ow.canvas"));

  // Existing OpenWindowFloating still enforces WindowPresentationPolicy::allow_popout.
  EXPECT_FALSE(manager_->OpenWindowFloating(0, "ow.canvas"));

  // Explicit PopOutWindow works for ANY admitted workspace panel including CoreWorkspace.
  ASSERT_TRUE(manager_->PopOutWindow(0, "ow.canvas"));
  EXPECT_TRUE(manager_->IsWindowPoppedOut(0, "ow.canvas"));

  RunFrame(kDockNode);
  EXPECT_FALSE(ow_canvas->is_docked);
  EXPECT_EQ(ow_canvas->dock_id, 0u);
  EXPECT_TRUE(manager_->IsWindowPoppedOut(0, "ow.canvas"));
  EXPECT_TRUE(ow_props->is_docked);

  // Switch category: popped-out window stays alive & visible across categories!
  const int draws_before_switch = ow_canvas->draws;
  manager_->SetActiveCategory("Dungeon", false);
  RunFrame(kDockNode);
  EXPECT_GT(ow_canvas->draws, draws_before_switch);

  // DockWindowToMain returns the window back to its remembered DockId cleanly.
  ASSERT_TRUE(manager_->DockWindowToMain(0, "ow.canvas"));
  EXPECT_FALSE(manager_->IsWindowPoppedOut(0, "ow.canvas"));
  RunFrame(kDockNode);
  EXPECT_TRUE(ow_canvas->is_docked);
  EXPECT_EQ(ow_canvas->dock_id, remembered_canvas_dock);
}

TEST_F(WorkspaceWindowPopOutTest, CategoryAndGlobalDockAllControlsWorkCleanly) {
  auto* d_room = AddPanel("dungeon.room", "Room Matrix", "Dungeon",
                          WindowPresentationPolicy::CoreWorkspace(), true);
  auto* d_tiles = AddPanel("dungeon.tiles", "Tile Objects", "Dungeon",
                           WindowPresentationPolicy::OptionalPopOut(), true);
  auto* d_hidden = AddPanel("dungeon.hidden", "Hidden Panel", "Dungeon",
                            WindowPresentationPolicy::OptionalPopOut(), false);
  auto* g_sheet = AddPanel("gfx.sheets", "Sheet List", "Graphics",
                           WindowPresentationPolicy::CoreWorkspace(), true);

  RunFrame(0x6620, {"Room Matrix##dungeon.room", "Tile Objects##dungeon.tiles",
                    "Sheet List##gfx.sheets"});

  manager_->SetActiveCategory("Dungeon", false);
  EXPECT_EQ(manager_->PopOutEditorCategory(0, "Dungeon"), 2);
  EXPECT_TRUE(manager_->IsWindowPoppedOut(0, "dungeon.room"));
  EXPECT_TRUE(manager_->IsWindowPoppedOut(0, "dungeon.tiles"));
  EXPECT_FALSE(manager_->IsWindowPoppedOut(0, "dungeon.hidden"));
  EXPECT_FALSE(manager_->IsWindowOpen(0, "dungeon.hidden"));

  ASSERT_TRUE(manager_->PopOutWindow(0, "gfx.sheets"));
  RunFrame(0x6620);
  EXPECT_FALSE(d_room->is_docked);
  EXPECT_FALSE(d_tiles->is_docked);
  EXPECT_FALSE(g_sheet->is_docked);

  // Dock only Dungeon back; Graphics remains popped out.
  EXPECT_EQ(manager_->DockCategoryToMain(0, "Dungeon"), 2);
  RunFrame(0x6620);
  EXPECT_TRUE(d_room->is_docked);
  EXPECT_TRUE(d_tiles->is_docked);
  EXPECT_FALSE(g_sheet->is_docked);
  EXPECT_FALSE(manager_->IsWindowOpen(0, "dungeon.hidden"));

  // Dock all remaining popped windows back.
  EXPECT_EQ(manager_->DockAllPoppedToMain(0), 1);
  RunFrame(0x6620);
  EXPECT_TRUE(g_sheet->is_docked);
}

TEST_F(WorkspaceWindowPopOutTest,
       DockedPanelWindowDrawsNoInContentHeaderButtonStrip) {
  constexpr ImGuiID kDockNode = 0x7730;
  ImGui::NewFrame();
  gui::PanelWindow::ResetFrameTracking();
  ImGui::DockBuilderAddNode(kDockNode, ImGuiDockNodeFlags_DockSpace);
  ImGui::DockBuilderSetNodeSize(kDockNode, ImVec2(1000, 700));
  ImGui::DockBuilderDockWindow("BaselineCanvas##baseline", kDockNode);
  ImGui::DockBuilderDockWindow("Overworld Canvas##ow.canvas", kDockNode);
  ImGui::DockBuilderFinish(kDockNode);

  ImGui::SetNextWindowSize(ImVec2(1200, 800));
  ImGui::Begin("MainHost");
  ImGui::DockSpace(kDockNode, ImVec2(0, 0), ImGuiDockNodeFlags_KeepAliveOnly);
  ImGui::End();

  bool base_open = true;
  gui::PanelWindow baseline("BaselineCanvas", "", &base_open);
  baseline.SetStableId("baseline");
  float baseline_y = -1.0f;
  bool baseline_docked = false;
  if (baseline.Begin(&base_open)) {
    baseline_docked = (ImGui::GetCurrentWindow()->DockNode != nullptr);
    baseline_y = ImGui::GetCursorPosY();
  }
  baseline.End();

  bool ow_open = true;
  gui::PanelWindow ow_canvas("Overworld Canvas", "", &ow_open);
  ow_canvas.SetStableId("ow.canvas");
  ow_canvas.SetPinnable(true);
  ow_canvas.SetPopoutToggleable(true);
  float docked_y = -1.0f;
  bool ow_docked = false;
  if (ow_canvas.Begin(&ow_open)) {
    ow_docked = (ImGui::GetCurrentWindow()->DockNode != nullptr);
    docked_y = ImGui::GetCursorPosY();
  }
  ow_canvas.End();

  ImGui::EndFrame();
  ImGui::Render();

  EXPECT_TRUE(baseline_docked);
  EXPECT_TRUE(ow_docked);
  EXPECT_GE(baseline_y, 0.0f);
  EXPECT_FLOAT_EQ(docked_y, baseline_y);
}

TEST(PlanningPopOutParityTest,
     ParsesUpdatesJsonlNewestFirstAndResolvesGenericBoardDir) {
  ScopedTempDir tmp;
  const fs::path board = tmp.path() / "custom_project" / "planning_board";
  WriteTextFile(board / "pins.json", "[]\n");
  WriteTextFile(
      board / "updates.jsonl",
      R"({"id":"u1","ts":"2026-11-24T10:00:00Z","agent":"agent-a","status":"working","text":"Oldest update","ids":["hookshot"],"ref":"src/a.asm"})"
      "\n"
      "not-valid-json\n"
      R"({"id":"u2","ts":"2026-11-25T14:30:00Z","agent":"agent-b","status":"needs_you","text":"Newest update in Room $04B","ids":["rocs_cape"],"ref":"src/b.asm","review_board":{"id":"rb_42"}})"
      "\n"
      R"({"id":"u3","ts":"2026-11-25T11:00:00Z","agent":"agent-c","status":"done","text":"Middle update","ids":["book"],"folder":"evidence/mid"})"
      "\n");

  PlanningBoardSnapshot snap;
  ASSERT_TRUE(LoadPlanningBoardSnapshot(board, &snap).ok());
  EXPECT_TRUE(snap.updates_loaded);
  ASSERT_EQ(snap.updates.size(), 3u);
  EXPECT_EQ(snap.updates[0].id, "u2");
  EXPECT_EQ(snap.updates[0].status, "needs-you");
  EXPECT_EQ(snap.updates[0].board, "rb_42");
  EXPECT_EQ(snap.updates[1].id, "u3");
  EXPECT_EQ(snap.updates[1].status, "done");
  EXPECT_EQ(snap.updates[1].folder, "evidence/mid");
  EXPECT_EQ(snap.updates[2].id, "u1");
  EXPECT_EQ(snap.updates[2].status, "working");

  // Generic discovery via YAZE_PLANNING_BOARD_DIR and via [planning] file= parent.
  {
    ScopedEnvVar env1("YAZE_PLANNING_BOARD_DIR", board.string());
    ScopedEnvVar env2("ORACLE_PLANNING_BOARD_DIR", "");
    EXPECT_EQ(ResolvePlanningBoardDir(nullptr), fs::weakly_canonical(board));
  }
  {
    ScopedEnvVar env1("YAZE_PLANNING_BOARD_DIR", "");
    ScopedEnvVar env2("ORACLE_PLANNING_BOARD_DIR", "");
    project::YazeProject proj;
    proj.filepath = (tmp.path() / "custom_project" / "Game.yaze").string();
    proj.planning.file = "planning_board/plan.json";
    WriteTextFile(board / "plan.json", "{}");
    EXPECT_EQ(ResolvePlanningBoardDir(&proj), fs::weakly_canonical(board));
  }
}

TEST(PlanningPopOutParityTest,
     CollectsAndDeduplicatesPendingMapsAndRoomsAcrossSources) {
  PlanningBoardSnapshot board;
  board.screen_size = 512;
  board.worlds.push_back(AtlasWorld{"kalyxo", "Kalyxo", "00", 0x00});
  board.worlds.push_back(AtlasWorld{"abyss", "Abyss", "40", 0x40});
  board.worlds.push_back(AtlasWorld{"special", "Special", "80", 0x80});

  // Pin 1: Abyss row 1, col 2 -> 0x40 + 1*8 + 2 = 0x4A (Bug/TODO)
  AtlasPin p1;
  p1.id = "pin_abyss_bug";
  p1.world = "abyss";
  p1.x = 512.0f * 2 + 100.0f;
  p1.y = 512.0f * 1 + 100.0f;
  p1.kind = "bug";
  p1.text = "Fix seam transition";
  p1.done = false;
  board.pins.push_back(p1);

  // Pin 2: Completed pin must be ignored!
  AtlasPin p2;
  p2.id = "pin_done";
  p2.world = "kalyxo";
  p2.x = 100.0f;
  p2.y = 100.0f;
  p2.kind = "bug";
  p2.text = "Already fixed";
  p2.done = true;
  board.pins.push_back(p2);

  // Pin 3: Dungeon room col 11, row 4 -> 4*16 + 11 = 0x4B ($04B)
  AtlasPin p3;
  p3.id = "pin_room_4b";
  p3.world = "dungeons";
  p3.x = 512.0f * 11 + 64.0f;
  p3.y = 512.0f * 4 + 64.0f;
  p3.kind = "todo";
  p3.text = "Finish block puzzle in Room 0x04B";
  p3.done = false;
  board.pins.push_back(p3);

  // Open tracker entry referencing Room $04B (should deduplicate with pin_room_4b) + Map $92
  TrackerEntry e1;
  e1.id = "lantern";
  e1.name = "Lantern";
  e1.location = "Room 0x04B & OW 0x92";
  e1.is_open = true;
  board.entries.push_back(e1);

  // ProjectPlan step & decision
  core::ProjectPlan plan;
  core::PlanRouteStep done_step;
  done_step.id = "S0";
  done_step.title = "Already finished";
  done_step.extra["status"] = "done";
  done_step.targets = {"map:0x05"};
  plan.route_steps.push_back(done_step);

  core::PlanRouteStep open_step;
  open_step.id = "S1";
  open_step.title = "Build sea crossing";
  open_step.extra["status"] = "active";
  open_step.targets = {"map:0x23"};
  plan.route_steps.push_back(open_step);

  core::PlanDecision open_dec;
  open_dec.id = "D1";
  open_dec.title = "Door lock decision";
  open_dec.status = "open";
  open_dec.targets = {"room:0x07C"};
  plan.decisions.push_back(open_dec);

  // PlanningOpsSnapshot queue item
  core::PlanningOpsSnapshot ops;
  core::PlanningQueueItem q_open;
  q_open.id = "Q1";
  q_open.title = "Inspect cave exit";
  q_open.normalized_status = "open";
  q_open.targets = {"room:0x104"};
  ops.queue_items.push_back(q_open);

  const auto targets = CollectPendingMapsAndRooms(&board, &plan, &ops, nullptr);
  // Expect: 0x4A (pin), $04B (deduped pin+tracker), $92 (tracker), $23 (plan step), $07C (decision), $104 (ops).
  // $00 (done pin) and $05 (done step) must NOT appear.
  ASSERT_EQ(targets.size(), 6u);

  const auto bugs =
      FilterPendingMapsAndRooms(targets, PendingDesignFilter::kBugsOrTodo);
  ASSERT_EQ(bugs.size(), 2u);  // $4A and $04B

  const auto rooms_only =
      FilterPendingMapsAndRooms(targets, PendingDesignFilter::kRooms);
  ASSERT_EQ(rooms_only.size(), 3u);  // $04B, $07C, $104

  const auto maps_only =
      FilterPendingMapsAndRooms(targets, PendingDesignFilter::kMaps);
  ASSERT_EQ(maps_only.size(), 3u);  // $4A, $92, $23

  const auto searched =
      FilterPendingMapsAndRooms(targets, PendingDesignFilter::kAll, "0x07C");
  ASSERT_EQ(searched.size(), 1u);
  EXPECT_EQ(searched[0].hex_label, "$07C");
}

TEST(PlanningPopOutParityTest,
     ItemProgressionUsesFocusUpdatesAndAtlasPendingFilter) {
  ScopedTempDir tmp;
  const fs::path board = tmp.path() / "board";

  json atlas_json = {
      {"tracker",
       {{"updated", "2026-11-25"},
        {"beats",
         {{{"id", "B01_INTRO"},
           {"act", 1},
           {"label", "Intro"},
           {"subtitle", "Village"}},
          {{"id", "B02_D1"},
           {"act", 1},
           {"label", "D1"},
           {"subtitle", "Forest Dungeon"}}}},
        {"entries",
         {{{"id", "hookshot"},
           {"name", "Hookshot"},
           {"act", 1},
           {"beat", "B01_INTRO"},
           {"earliest", "B01_INTRO"},
           {"kind", "required"},
           {"location", "Cave Room 0x04B"},
           {"note", "Used in D1"}},
          {{"id", "super_hookshot"},
           {"name", "Super Hookshot"},
           {"act", 2},
           {"beat", "B02_D1"},
           {"earliest", "B02_D1"},
           {"kind", "required"},
           {"location", "D1 Chest"}}}}}},
      {"areas",
       {{{"id", "00"},
         {"world", "kalyxo"},
         {"col", 0},
         {"row", 0},
         {"w", 1},
         {"h", 1}},
        {{"id", "01"},
         {"world", "kalyxo"},
         {"col", 1},
         {"row", 0},
         {"w", 1},
         {"h", 1}}}},
      {"rooms",
       {{{"id", "04B"}, {"id_int", 0x4B}, {"label", "Hookshot Cave"}},
        {{"id", "04C"}, {"id_int", 0x4C}, {"label", "Clean Room"}}}},
  };
  WriteTextFile(board / "atlas.json", atlas_json.dump(2));
  WriteTextFile(board / "pins.json",
                json::array({
                                {{"id", "p_open"},
                                 {"world", "kalyxo"},
                                 {"x", 600.0},  // col 1 -> Map $01
                                 {"y", 100.0},
                                 {"kind", "todo"},
                                 {"text", "Pending map 01 task"},
                                 {"done", false}},
                                {{"id", "p_done"},
                                 {"world", "kalyxo"},
                                 {"x", 100.0},  // col 0 -> Map $00
                                 {"y", 100.0},
                                 {"kind", "note"},
                                 {"text", "Completed map 00 task"},
                                 {"done", true}},
                            })
                    .dump(2));
  WriteTextFile(
      board / "updates.jsonl",
      R"({"id":"u1","ts":"2026-11-25T12:00:00Z","agent":"builder","status":"blocked","text":"Waiting on Hookshot anchor","ids":["hookshot"],"ref":"src/hook.asm"})"
      "\n"
      R"({"id":"u2","ts":"2026-11-25T13:00:00Z","agent":"qa","status":"done","text":"Verified room 04C"})"
      "\n");

  ItemProgressionPanel prog;
  prog.LoadFromDirectory(board);
  prog.SetViewTab(ItemProgressionPanel::ViewTab::kUses);
  EXPECT_EQ(prog.active_view(), ItemProgressionPanel::ViewTab::kUses);

  core::ProjectPlan plan;
  core::PlanRouteItem plan_item;
  plan_item.id = "boss_key_d1";
  plan_item.name = "D1 Boss Key";
  plan_item.step = "B02_D1";
  plan_item.where = "Room 0x04D";
  plan_item.needs = {core::PlanNeed{"B02_D1", "Hookshot"}};
  plan.route_items.push_back(plan_item);

  const auto summary = prog.BuildItemUsageSummary("hookshot", &plan);
  ASSERT_NE(summary.entry, nullptr);
  EXPECT_EQ(summary.entry->id, "hookshot");
  ASSERT_NE(summary.pickup_beat, nullptr);
  EXPECT_EQ(summary.pickup_beat->id, "B01_INTRO");
  EXPECT_FALSE(summary.plan_needs.empty());
  EXPECT_FALSE(summary.targets.empty());

  prog.SetViewTab(ItemProgressionPanel::ViewTab::kUpdates);
  prog.SetUpdateStatusFilter(
      ItemProgressionPanel::UpdateStatusFilter::kBlocked);
  auto filtered = prog.FilteredUpdates();
  ASSERT_EQ(filtered.size(), 1u);
  EXPECT_EQ(filtered[0]->id, "u1");

  prog.SetUpdateStatusFilter(ItemProgressionPanel::UpdateStatusFilter::kAll);
  prog.SetSearchQuery("04C");
  filtered = prog.FilteredUpdates();
  ASSERT_EQ(filtered.size(), 1u);
  EXPECT_EQ(filtered[0]->id, "u2");

  WorldAtlasPanel atlas;
  atlas.LoadFromDirectory(board);
  atlas.SetPendingWorkOnly(true);
  EXPECT_TRUE(atlas.pending_work_only());
  EXPECT_EQ(atlas.pending_pin_count(), 1u);
  EXPECT_TRUE(atlas.IsOverworldMapPending(0x01));
  EXPECT_FALSE(atlas.IsOverworldMapPending(0x00));
}

TEST(PlanningPopOutParityTest, PlanningRouteAndMilestoneHelpersWorkCleanly) {
  auto plan = core::ProjectPlan::CreateEmpty("Oracle UX Test Plan");

  core::PlanMilestone m1;
  m1.id = "m1";
  m1.title = "Village Intro";
  m1.start = "2026-11-01";
  m1.end = "2026-11-10";
  m1.status = "done";

  core::PlanMilestone m2;
  m2.id = "m2";
  m2.title = "Midgame";
  m2.start = "2026-11-11";
  m2.end = "2026-11-30";
  m2.status = "planned";

  core::PlanMilestone m3;
  m3.id = "m3";
  m3.title = "Beta Freeze";
  m3.start = "2026-12-01";
  m3.end = "2026-12-10";
  m3.status = "active";

  plan.milestones = {m1, m2, m3};
  EXPECT_EQ(MilestoneIndexForDate(plan, "2026-11-05"), 0);
  EXPECT_EQ(MilestoneIndexForDate(plan, "2026-11-20"), 1);
  EXPECT_EQ(MilestoneIndexForDate(plan, "2026-12-05"), 2);
  EXPECT_EQ(MilestoneIndexForDate(plan, "2027-01-01"), -1);

  core::PlanRouteStep s1;
  s1.id = "S1";
  s1.code = "S1";
  s1.title = "Starter Village";
  s1.group = "Act 1";
  s1.kind = "story";

  core::PlanRouteStep s2;
  s2.id = "S2";
  s2.title = "Side Cave";
  s2.group = "";  // Falls back to "Ungrouped".
  s2.kind = "optional";

  core::PlanRouteStep s3;
  s3.id = "S3";
  s3.code = "D1";
  s3.title = "Mushroom Grotto";
  s3.note = "Boss key gate";
  s3.group = "Act 1";
  s3.kind = "dungeon";

  plan.route_steps = {s1, s2, s3};
  plan.route_items = {
      {.id = "sword",
       .name = "Hero Sword",
       .step = "S1",
       .category = "gear",
       .required = true,
       .status = "implemented"},
      {.id = "shield",
       .name = "Shield",
       .step = "S1",
       .category = "gear",
       .required = false,
       .status = "open"},
      {.id = "feather",
       .name = "Roc's Feather",
       .step = "S3",
       .category = "gear",
       .required = true,
       .status = "implemented"},
      {.id = "hook",
       .name = "Hookshot",
       .step = "UNKNOWN",
       .category = "gear",
       .required = true,
       .status = "open"},
  };

  const auto groups = SummarizeRouteGroups(plan);
  ASSERT_EQ(groups.size(), 2u);
  EXPECT_EQ(groups[0].group, "Act 1");
  EXPECT_EQ(groups[0].step_indices, (std::vector<int>{0, 2}));
  EXPECT_EQ(groups[0].items_total, 3);
  EXPECT_EQ(groups[0].items_implemented, 2);
  EXPECT_EQ(groups[1].group, "");
  EXPECT_EQ(groups[1].step_indices, (std::vector<int>{1}));
  EXPECT_EQ(groups[1].items_total, 0);

  EXPECT_TRUE(RouteStepMatches(s3, ""));
  EXPECT_TRUE(RouteStepMatches(s3, "grotto"));
  EXPECT_TRUE(RouteStepMatches(s3, "D1"));
  EXPECT_TRUE(RouteStepMatches(s3, "boss key"));
  EXPECT_TRUE(RouteStepMatches(s3, "act 1"));
  EXPECT_FALSE(RouteStepMatches(s3, "fortress"));
}

TEST(PlanningPopOutParityTest,
     PlanningBoardsPreserveReadableTypographyAndRenderAcrossScales) {
  // Typography helper invariants across 0.9x-1.5x text scale and extreme zooms.
  for (float zoom : {0.30f, 0.95f, 1.25f}) {
    const auto small_typo =
        ItemProgressionPanel::ComputeBoardTypography(13.0f * 0.9f, zoom);
    const auto large_typo =
        ItemProgressionPanel::ComputeBoardTypography(13.0f * 1.5f, zoom);
    EXPECT_GE(small_typo.title_px, 12.0f);
    EXPECT_GE(small_typo.body_px, 11.0f);
    EXPECT_GE(small_typo.caption_px, 10.0f);
    EXPECT_GT(large_typo.title_px, small_typo.title_px);
    EXPECT_GT(large_typo.body_px, small_typo.body_px);
    EXPECT_GT(large_typo.caption_px, small_typo.caption_px);

    const float small_hdr =
        WorldAtlasPanel::ComputeCanvasHeaderFontSize(13.0f * 0.9f, zoom);
    const float large_hdr =
        WorldAtlasPanel::ComputeCanvasHeaderFontSize(13.0f * 1.5f, zoom);
    EXPECT_GE(small_hdr, 10.0f);
    EXPECT_GT(large_hdr, small_hdr);
  }
  const ImVec2 small_badge =
      WorldAtlasPanel::ComputeBadgeSize(ImVec2(24.0f, 12.0f), 13.0f * 0.9f);
  const ImVec2 large_badge =
      WorldAtlasPanel::ComputeBadgeSize(ImVec2(36.0f, 18.0f), 13.0f * 1.5f);
  EXPECT_GT(small_badge.x, 24.0f);
  EXPECT_GT(small_badge.y, 12.0f);
  EXPECT_GT(large_badge.x - 36.0f, small_badge.x - 24.0f);
  EXPECT_GT(large_badge.y - 18.0f, small_badge.y - 12.0f);

  ScopedTempDir tmp;
  const fs::path board = tmp.path() / "board";
  json atlas_json = {
      {"tracker",
       {{"updated", "2026-11-25"},
        {"beats",
         {{{"id", "B01_INTRO"},
           {"act", 1},
           {"label", "Intro"},
           {"subtitle", "Village"}},
          {{"id", "B02_D1"},
           {"act", 1},
           {"label", "D1"},
           {"subtitle", "Grotto"}}}},
        {"items",
         {{{"id", "sword"},
           {"name", "Hero Sword"},
           {"kind", "required"},
           {"status", "landed"},
           {"beat", "B01_INTRO"},
           {"where", "Village"},
           {"map", "0x00"},
           {"uses", {"B02_D1"}},
           {"requires", json::array()}},
          {{"id", "rocs_cape"},
           {"name", "Roc's Cape"},
           {"kind", "required"},
           {"status", "open"},
           {"beat", "B02_D1"},
           {"where", "Room $12"},
           {"room", "0x12"},
           {"uses", json::array()},
           {"requires", {"sword"}}}}}}},
      {"areas",
       {{{"id", "0x00"},
         {"world", "light"},
         {"label", "Village"},
         {"x", 0},
         {"y", 0},
         {"w", 1},
         {"h", 1}},
        {{"id", "0x01"},
         {"world", "light"},
         {"label", "Coast"},
         {"x", 1},
         {"y", 0},
         {"w", 1},
         {"h", 1}}}},
      {"rooms",
       {{{"id", "0x12"},
         {"dungeon", "D1"},
         {"label", "Grotto Entrance"},
         {"col", 0},
         {"row", 0},
         {"chests", {{{"item", "Roc's Cape"}}}}}}},
  };
  WriteTextFile(board / "atlas.json", atlas_json.dump(2));
  WriteTextFile(
      board / "pins.json",
      R"([{"id":"pin_1","kind":"todo","world":"light","map":"0x01","wx":128,"wy":128,"text":"Check coast","author":"agent-a","ts":"2026-11-25T10:00:00Z","done":false}])");
  WriteTextFile(
      board / "updates.jsonl",
      R"({"id":"u1","ts":"2026-11-25T12:00:00Z","agent":"agent-a","status":"working","text":"Testing Grotto","ids":["sword"]})"
      "\n");

  ImGuiContext* prev_ctx = ImGui::GetCurrentContext();
  ImGuiContext* ctx = ImGui::CreateContext();
  ImGui::SetCurrentContext(ctx);
  auto& io = ImGui::GetIO();
  io.IniFilename = nullptr;
  io.DisplaySize = ImVec2(1400.0f, 900.0f);
  io.DeltaTime = 1.0f / 60.0f;
  io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
  const bool prev_reduced = gui::GetAnimator().reduced_motion();
  const auto prev_profile = gui::GetAnimator().motion_profile();
  gui::GetAnimator().SetMotionPreferences(true, prev_profile);

  ItemProgressionPanel progression;
  progression.LoadFromDirectory(board);
  WorldAtlasPanel atlas;
  atlas.LoadFromDirectory(board);

  const std::vector<ItemProgressionPanel::ViewTab> prog_tabs = {
      ItemProgressionPanel::ViewTab::kPhaseBeats,
      ItemProgressionPanel::ViewTab::kLanes,
      ItemProgressionPanel::ViewTab::kLadders,
      ItemProgressionPanel::ViewTab::kStoryGraph,
      ItemProgressionPanel::ViewTab::kTable,
      ItemProgressionPanel::ViewTab::kQuestsAndTrading,
      ItemProgressionPanel::ViewTab::kUses,
      ItemProgressionPanel::ViewTab::kFocus,
      ItemProgressionPanel::ViewTab::kUpdates,
  };
  const std::vector<WorldAtlasPanel::ViewMode> atlas_modes = {
      WorldAtlasPanel::ViewMode::kIsland,
      WorldAtlasPanel::ViewMode::kDungeons,
  };

  for (float scale : {0.9f, 1.0f, 1.25f, 1.5f}) {
    SCOPED_TRACE(::testing::Message() << "scale=" << scale);
    ImGui::GetStyle() = ImGuiStyle();
    ImGui::GetStyle().FontScaleMain = scale;
    for (const auto tab : prog_tabs) {
      progression.SetViewTab(tab);
      ImGui::NewFrame();
      gui::PanelWindow::ResetFrameTracking();
      EXPECT_GT(ImGui::GetFontSize(), 0.0f);
      ImGui::SetNextWindowSize(ImVec2(1100.0f, 750.0f));
      bool open = true;
      if (ImGui::Begin("ProgressionHost")) {
        const int vars_before = ctx->StyleVarStack.Size;
        const int cols_before = ctx->ColorStack.Size;
        progression.Draw(&open);
        EXPECT_EQ(ctx->StyleVarStack.Size, vars_before);
        EXPECT_EQ(ctx->ColorStack.Size, cols_before);
        EXPECT_GT(ImGui::GetWindowDrawList()->VtxBuffer.Size, 0);
      }
      ImGui::End();
      ImGui::EndFrame();
      ImGui::Render();
    }
    for (const auto mode : atlas_modes) {
      atlas.SetViewMode(mode, false);
      ImGui::NewFrame();
      gui::PanelWindow::ResetFrameTracking();
      ImGui::SetNextWindowSize(ImVec2(1100.0f, 750.0f));
      bool open = true;
      if (ImGui::Begin("AtlasHost")) {
        const int vars_before = ctx->StyleVarStack.Size;
        const int cols_before = ctx->ColorStack.Size;
        atlas.Draw(&open);
        EXPECT_EQ(ctx->StyleVarStack.Size, vars_before);
        EXPECT_EQ(ctx->ColorStack.Size, cols_before);
        EXPECT_GT(ImGui::GetWindowDrawList()->VtxBuffer.Size, 0);
      }
      ImGui::End();
      ImGui::EndFrame();
      ImGui::Render();
    }
  }

  ImGui::GetStyle().FontScaleMain = 1.0f;
  gui::GetAnimator().SetMotionPreferences(prev_reduced, prev_profile);
  ImGui::DestroyContext(ctx);
  ImGui::SetCurrentContext(prev_ctx);
}

}  // namespace
}  // namespace yaze::editor
