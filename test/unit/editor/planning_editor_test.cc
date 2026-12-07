#include "app/editor/planning/planning_editor.h"

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include "app/editor/editor_manager.h"
#include "app/editor/events/core_events.h"
#include "app/editor/graphics/catalog_tile_browser.h"
#include "app/editor/oracle/oracle_workflow_navigation.h"
#include "app/editor/registry/content_registry.h"
#include "app/editor/session_types.h"
#include "app/editor/system/session/project_workflow_status.h"
#include "app/gfx/backend/null_renderer.h"
#include "app/testing/failed_run_quit.h"
#include "core/custom_gfx_manifest.h"
#include "core/hack_manifest.h"
#include "core/project.h"
#include "core/project_plan_agent.h"
#include "core/source_artifact_publisher.h"
#include "editor_test_support.h"
#include "gtest/gtest.h"
#include "imgui/imgui.h"
#include "imgui/imgui_internal.h"
#include "nlohmann/json.hpp"
#include "unique_temp_path.h"

namespace yaze::editor {

class PlanningEditorTestPeer {
 public:
  static void EditGoal(PlanningEditor* editor, const std::string& title) {
    editor->plan_->goal.title = title;
    editor->MarkDirty();
  }
  static void EditStepNote(PlanningEditor* editor, const std::string& note,
                           int index = 0) {
    editor->plan_->route_steps[index].note = note;
    editor->MarkDirty();
  }
  static absl::Status Reload(PlanningEditor* editor, bool discard = false) {
    return editor->Reload(discard);
  }
  static void AddStep(PlanningEditor* editor, const std::string& id) {
    core::PlanRouteStep step;
    step.id = id;
    step.title = "Step " + id;
    step.kind = "story";
    editor->plan_->route_steps.push_back(std::move(step));
  }
  static void AddItem(PlanningEditor* editor, const std::string& id) {
    core::PlanRouteItem item;
    item.id = id;
    item.name = "Item " + id;
    item.status = "proposed";
    editor->plan_->route_items.push_back(std::move(item));
  }
  static void TypeStepId(PlanningEditor* editor, const std::string& step_id,
                         const std::string& typed) {
    editor->step_id_edit_ = typed;
    editor->CommitStepIdEdit(step_id);
  }
  static const std::string& StepIdBuffer(PlanningEditor* editor) {
    return editor->step_id_edit_;
  }
  static const std::string& StepIdError(PlanningEditor* editor) {
    return editor->step_id_error_;
  }
  static void RequestRemoveStep(PlanningEditor* editor, const std::string& id) {
    editor->RequestRemoval(PlanningEditor::RemovalKind::kStep, id, "step");
  }
  static void RequestRemoveItem(PlanningEditor* editor, const std::string& id) {
    editor->RequestRemoval(PlanningEditor::RemovalKind::kItem, id, "item");
  }
  static bool ConfirmRemoval(PlanningEditor* editor) {
    return editor->ConfirmPendingRemoval();
  }
  static void CancelRemoval(PlanningEditor* editor) {
    editor->CancelPendingRemoval();
  }
  static bool IsLiveRomActive(const PlanningEditor* editor) {
    return editor->IsLiveRomActive();
  }
  static bool HasPendingRemoval(const PlanningEditor* editor) {
    return editor->pending_removal_ != PlanningEditor::RemovalKind::kNone;
  }
  static void SetStepIdDraftWithoutCommit(PlanningEditor* editor,
                                          const std::string& step_id,
                                          const std::string& draft) {
    editor->step_id_edit_for_ = step_id;
    editor->step_id_edit_ = draft;
  }
  static void CommitStepId(PlanningEditor* editor, const std::string& step_id) {
    editor->CommitStepIdEdit(step_id);
  }
  static void DrawRemovalConfirm(PlanningEditor* editor) {
    editor->DrawRemovalConfirm();
  }
};

namespace {
namespace fs = std::filesystem;

std::string Read(const fs::path& path) {
  std::ifstream file(path, std::ios::binary);
  return std::string(std::istreambuf_iterator<char>(file), {});
}

void Write(const fs::path& path, const std::string& content) {
  std::ofstream(path, std::ios::binary | std::ios::trunc) << content;
}

class PlanningEditorTest : public ::testing::Test {
 protected:
  void SetUp() override {
    directory_ = test::UniqueTempPath("planning_editor");
    fs::create_directories(directory_);
    project_path_ = directory_ / "hack.yaze";
    plan_path_ = directory_ / "hack.plan.json";
    Write(project_path_,
          "[project]\nname=Hack\n[planning]\nfile=hack.plan.json\n");
    ASSERT_TRUE(core::ProjectPlan::CreateEmpty("Plan")
                    .SaveToFile(plan_path_.string())
                    .ok());
    ASSERT_TRUE(project_.Open(project_path_.string()).ok());
    editors_ =
        std::make_unique<EditorSet>(nullptr, nullptr, nullptr, 1, nullptr);
    EditorDependencies dependencies;
    dependencies.project = &project_;
    editors_->ApplyDependencies(dependencies);
    editor_ = static_cast<PlanningEditor*>(
        editors_->GetEditor(EditorType::kPlanning));
    ASSERT_NE(editor_, nullptr);
    ASSERT_TRUE(editor_->Update().ok());
  }

  void TearDown() override {
    editors_.reset();
    std::error_code error;
    fs::remove_all(directory_, error);
  }

  fs::path directory_;
  fs::path project_path_;
  fs::path plan_path_;
  project::YazeProject project_;
  std::unique_ptr<EditorSet> editors_;
  PlanningEditor* editor_ = nullptr;
};

TEST_F(PlanningEditorTest, DraftQueryAndProjectSaveIncludePlanning) {
  EXPECT_FALSE(editors_->HasPendingProjectDraftChanges());
  PlanningEditorTestPeer::EditGoal(editor_, "Edited");
  ASSERT_TRUE(editors_->HasPendingProjectDraftChanges());
  ASSERT_TRUE(editors_->PrepareProjectSave().ok());
  EXPECT_FALSE(editor_->dirty());
  EXPECT_FALSE(editors_->HasPendingProjectDraftChanges());
  auto saved = core::ProjectPlan::LoadFromFile(plan_path_.string());
  ASSERT_TRUE(saved.ok());
  EXPECT_EQ(saved->goal.title, "Edited");
}

TEST_F(PlanningEditorTest, StepIdEditValidationRejectsEmptyAndDuplicate) {
  PlanningEditorTestPeer::AddStep(editor_, "S1");
  PlanningEditorTestPeer::AddStep(editor_, "S2");
  const auto& plan = *editor_->plan();
  EXPECT_TRUE(ValidateStepIdEdit(plan, "S1", "S1").ok());
  EXPECT_TRUE(ValidateStepIdEdit(plan, "S1", "intro").ok());
  EXPECT_EQ(ValidateStepIdEdit(plan, "S1", "").code(),
            absl::StatusCode::kInvalidArgument);
  EXPECT_EQ(ValidateStepIdEdit(plan, "S1", "  ").code(),
            absl::StatusCode::kInvalidArgument);
  const auto duplicate = ValidateStepIdEdit(plan, "S1", "S2");
  EXPECT_EQ(duplicate.code(), absl::StatusCode::kAlreadyExists);
  EXPECT_NE(std::string(duplicate.message()).find("S2"), std::string::npos);
}

TEST_F(PlanningEditorTest, StepIdCommitRenamesOnlyWhenValid) {
  PlanningEditorTestPeer::AddStep(editor_, "S1");
  PlanningEditorTestPeer::AddStep(editor_, "S2");
  PlanningEditorTestPeer::TypeStepId(editor_, "S1", "S2");
  EXPECT_EQ(editor_->plan()->route_steps[0].id, "S1");
  EXPECT_EQ(PlanningEditorTestPeer::StepIdBuffer(editor_), "S1");
  EXPECT_FALSE(PlanningEditorTestPeer::StepIdError(editor_).empty());
  EXPECT_FALSE(editor_->dirty());
  PlanningEditorTestPeer::TypeStepId(editor_, "S1", "");
  EXPECT_EQ(editor_->plan()->route_steps[0].id, "S1");
  EXPECT_FALSE(PlanningEditorTestPeer::StepIdError(editor_).empty());
  EXPECT_FALSE(editor_->dirty());
  PlanningEditorTestPeer::TypeStepId(editor_, "S1", " intro ");
  EXPECT_EQ(editor_->plan()->route_steps[0].id, "intro");
  EXPECT_EQ(PlanningEditorTestPeer::StepIdBuffer(editor_), "intro");
  EXPECT_TRUE(PlanningEditorTestPeer::StepIdError(editor_).empty());
  EXPECT_TRUE(editor_->dirty());
}

TEST_F(PlanningEditorTest, RemovalChangesNothingUntilConfirmed) {
  PlanningEditorTestPeer::AddStep(editor_, "S1");
  PlanningEditorTestPeer::AddStep(editor_, "S2");
  PlanningEditorTestPeer::AddItem(editor_, "bow");
  PlanningEditorTestPeer::RequestRemoveStep(editor_, "S1");
  PlanningEditorTestPeer::RequestRemoveItem(editor_, "bow");
  EXPECT_EQ(editor_->plan()->route_steps.size(), 2u);
  EXPECT_EQ(editor_->plan()->route_items.size(), 1u);
  EXPECT_FALSE(editor_->dirty());
  PlanningEditorTestPeer::CancelRemoval(editor_);
  EXPECT_FALSE(PlanningEditorTestPeer::ConfirmRemoval(editor_));
  EXPECT_EQ(editor_->plan()->route_items.size(), 1u);
  EXPECT_FALSE(editor_->dirty());
}

TEST_F(PlanningEditorTest, ConfirmedRemovalRemovesNamedEntryAndMarksDirty) {
  PlanningEditorTestPeer::AddStep(editor_, "S1");
  PlanningEditorTestPeer::AddStep(editor_, "S2");
  PlanningEditorTestPeer::AddItem(editor_, "bow");
  PlanningEditorTestPeer::RequestRemoveStep(editor_, "S1");
  ASSERT_TRUE(PlanningEditorTestPeer::ConfirmRemoval(editor_));
  ASSERT_EQ(editor_->plan()->route_steps.size(), 1u);
  EXPECT_EQ(editor_->plan()->route_steps[0].id, "S2");
  EXPECT_TRUE(editor_->dirty());
  // One confirmation removes one entry; the request is consumed.
  EXPECT_FALSE(PlanningEditorTestPeer::ConfirmRemoval(editor_));
  PlanningEditorTestPeer::RequestRemoveItem(editor_, "bow");
  ASSERT_TRUE(PlanningEditorTestPeer::ConfirmRemoval(editor_));
  EXPECT_TRUE(editor_->plan()->route_items.empty());
}

TEST_F(PlanningEditorTest, BufferedStepIdEditDoesNotRenameBeforeCommit) {
  PlanningEditorTestPeer::AddStep(editor_, "S1");
  PlanningEditorTestPeer::AddStep(editor_, "S2");
  PlanningEditorTestPeer::SetStepIdDraftWithoutCommit(editor_, "S1", "S1_wip");
  // Typing into the buffered Id field must not mutate the plan before commit.
  EXPECT_EQ(editor_->plan()->route_steps[0].id, "S1");
  EXPECT_FALSE(editor_->dirty());
  EXPECT_EQ(PlanningEditorTestPeer::StepIdBuffer(editor_), "S1_wip");

  PlanningEditorTestPeer::CommitStepId(editor_, "S1");
  EXPECT_EQ(editor_->plan()->route_steps[0].id, "S1_wip");
  EXPECT_TRUE(editor_->dirty());
}

TEST_F(PlanningEditorTest, PendingRemovalClearsOnReloadAndDiscard) {
  PlanningEditorTestPeer::AddStep(editor_, "S1");
  PlanningEditorTestPeer::RequestRemoveStep(editor_, "S1");
  ASSERT_TRUE(PlanningEditorTestPeer::HasPendingRemoval(editor_));

  ASSERT_TRUE(PlanningEditorTestPeer::Reload(editor_, true).ok());
  EXPECT_FALSE(PlanningEditorTestPeer::HasPendingRemoval(editor_));
  EXPECT_FALSE(PlanningEditorTestPeer::ConfirmRemoval(editor_));

  PlanningEditorTestPeer::AddStep(editor_, "S1");
  PlanningEditorTestPeer::RequestRemoveStep(editor_, "S1");
  ASSERT_TRUE(PlanningEditorTestPeer::HasPendingRemoval(editor_));
  editors_->DiscardPlanningProjectDraft();
  EXPECT_FALSE(PlanningEditorTestPeer::HasPendingRemoval(editor_));
}

TEST_F(PlanningEditorTest, RemovalConfirmModalCancelClearsPendingRemoval) {
  ImGuiContext* prev = ImGui::GetCurrentContext();
  ImGuiContext* ctx = ImGui::CreateContext();
  ImGui::SetCurrentContext(ctx);
  auto& io = ImGui::GetIO();
  io.IniFilename = nullptr;
  io.DisplaySize = ImVec2(800.0f, 600.0f);
  io.DeltaTime = 1.0f / 60.0f;
  io.Fonts->AddFontDefault();
  io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;

  PlanningEditorTestPeer::AddStep(editor_, "S1");
  PlanningEditorTestPeer::RequestRemoveStep(editor_, "S1");
  ASSERT_TRUE(PlanningEditorTestPeer::HasPendingRemoval(editor_));

  auto draw_modal_frame = [&](bool open_popup) {
    ImGui::NewFrame();
    ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f), ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(800.0f, 600.0f), ImGuiCond_Always);
    ImGui::Begin("RemovalHost", nullptr, ImGuiWindowFlags_NoSavedSettings);
    if (open_popup) {
      ImGui::OpenPopup("Remove entry##confirm");
    }
    PlanningEditorTestPeer::DrawRemovalConfirm(editor_);
    ImGui::End();
    ImGui::Render();
  };

  draw_modal_frame(/*open_popup=*/true);
  draw_modal_frame(/*open_popup=*/false);
  draw_modal_frame(/*open_popup=*/false);
  EXPECT_TRUE(PlanningEditorTestPeer::HasPendingRemoval(editor_));

  ImGuiWindow* popup = ImGui::FindWindowByName("Remove entry##confirm");
  ASSERT_NE(popup, nullptr);
  ASSERT_GT(popup->DC.PrevLineSize.y, 0.0f);
  // ConfirmationDialog renders "Cancel" (width 120) as the final item in the
  // popup, so CursorPosPrevLine records its exact right edge and top edge.
  const float cancel_x = popup->DC.CursorPosPrevLine.x - 60.0f;
  const float cancel_y =
      popup->DC.CursorPosPrevLine.y + popup->DC.PrevLineSize.y * 0.5f;
  ASSERT_TRUE(popup->Rect().Contains(ImVec2(cancel_x, cancel_y)));

  io.AddMousePosEvent(cancel_x, cancel_y);
  draw_modal_frame(/*open_popup=*/false);
  io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
  draw_modal_frame(/*open_popup=*/false);
  io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
  draw_modal_frame(/*open_popup=*/false);

  EXPECT_FALSE(PlanningEditorTestPeer::HasPendingRemoval(editor_));
  ASSERT_EQ(editor_->plan()->route_steps.size(), 1u);
  EXPECT_EQ(editor_->plan()->route_steps[0].id, "S1");
  EXPECT_FALSE(editor_->dirty());

  ImGui::SetCurrentContext(prev);
  ImGui::DestroyContext(ctx);
}

TEST_F(PlanningEditorTest, FailedSaveAndReloadKeepDraftAndRecoveryBytes) {
  PlanningEditorTestPeer::EditGoal(editor_, "Edited");
  Write(plan_path_, "external recovery content");
  EXPECT_FALSE(editors_->PrepareProjectSave().ok());
  EXPECT_TRUE(editor_->dirty());
  EXPECT_EQ(Read(plan_path_), "external recovery content");
  EXPECT_FALSE(PlanningEditorTestPeer::Reload(editor_).ok());
  EXPECT_EQ(editor_->plan()->goal.title, "Edited");
  EXPECT_FALSE(PlanningEditorTestPeer::Reload(editor_, true).ok());
  EXPECT_TRUE(editor_->dirty());
  EXPECT_EQ(editor_->plan()->goal.title, "Edited");
}

TEST_F(PlanningEditorTest, DirtyReloadRequiresExplicitDiscard) {
  PlanningEditorTestPeer::EditGoal(editor_, "Edited");
  EXPECT_FALSE(PlanningEditorTestPeer::Reload(editor_).ok());
  EXPECT_TRUE(editor_->dirty());
  ASSERT_TRUE(PlanningEditorTestPeer::Reload(editor_, true).ok());
  EXPECT_FALSE(editor_->dirty());
  EXPECT_TRUE(editor_->plan()->goal.title.empty());
}

TEST_F(PlanningEditorTest, BindingChangeCannotSilentlyDiscardOrSaveOldDraft) {
  PlanningEditorTestPeer::EditGoal(editor_, "Edited");
  const auto other = directory_ / "other.plan.json";
  ASSERT_TRUE(
      core::ProjectPlan::CreateEmpty("Other").SaveToFile(other.string()).ok());
  project_.planning.file = other.filename().string();
  EXPECT_FALSE(editor_->Update().ok());
  EXPECT_FALSE(editor_->Save().ok());
  EXPECT_TRUE(editor_->dirty());
  EXPECT_EQ(editor_->plan()->goal.title, "Edited");
  editors_->DiscardPlanningProjectDraft();
  EXPECT_FALSE(editor_->dirty());
  EXPECT_EQ(editor_->plan()->title, "Other");
}

constexpr char kRoutePlan[] = R"({
 "schema": "yaze.plan/1",
 "title": "Plan",
 "route": {"steps": [{"id": "D4", "title": "Zora Temple", "note": "Old"}]},
 "decisions": [{"id": "d4-rescue", "status": "open", "answer": "Approved"}],
 "overworld": {"markers": [{"id": "m1"}]}
})";

absl::Status ApplyAgent(const fs::path& plan, const std::string& state,
                        const std::string& utc) {
  auto update = core::PlanAgentUpdate::Parse(
      R"({"schema": "yaze.plan.agent_update/1", "agent": "agent",
          "observed_utc": ")" +
      utc + R"(", "observations": {"step:D4": {"state": ")" + state +
      R"("}}})");
  if (!update.ok()) {
    return update.status();
  }
  update->base_sha256 = core::ComputeSourceArtifactSha256(Read(plan));
  return core::ApplyPlanAgentUpdateToFile(plan.string(), *update, false)
      .status();
}

TEST_F(PlanningEditorTest, SaveAdoptsConcurrentAgentUpdateAndFreshReopen) {
  Write(plan_path_, core::ProjectPlan::Parse(kRoutePlan)->Serialize());
  ASSERT_TRUE(PlanningEditorTestPeer::Reload(editor_, true).ok());
  PlanningEditorTestPeer::EditStepNote(editor_, "Annotated in yaze");
  ASSERT_TRUE(ApplyAgent(plan_path_, "DRAFT", "2026-10-27T21:00:00Z").ok());

  ASSERT_TRUE(editor_->Save().ok());
  EXPECT_FALSE(editor_->dirty());

  project::YazeProject reopened_project;
  ASSERT_TRUE(reopened_project.Open(project_path_.string()).ok());
  EditorSet reopened(nullptr, nullptr, nullptr, 2, nullptr);
  EditorDependencies dependencies;
  dependencies.project = &reopened_project;
  reopened.ApplyDependencies(dependencies);
  auto* fresh =
      static_cast<PlanningEditor*>(reopened.GetEditor(EditorType::kPlanning));
  ASSERT_TRUE(fresh->Update().ok());
  ASSERT_TRUE(fresh->plan().has_value());
  EXPECT_EQ(fresh->plan()->route_steps[0].note, "Annotated in yaze");
  EXPECT_EQ(fresh->plan()->decisions[0].answer, "Approved");
  const auto* obs = core::FindPlanAgentObservation(*fresh->plan(), "step:D4");
  ASSERT_NE(obs, nullptr);
  EXPECT_EQ(obs->at("state"), "DRAFT");

  ASSERT_TRUE(ApplyAgent(plan_path_, "MERGED", "2026-10-28T09:00:00Z").ok());
  auto saved = core::ProjectPlan::LoadFromFile(plan_path_.string());
  ASSERT_TRUE(saved.ok());
  EXPECT_EQ(saved->route_steps[0].note, "Annotated in yaze");
  EXPECT_EQ(saved->extra.at("overworld").at("markers")[0].at("id"), "m1");
  EXPECT_EQ(core::FindPlanAgentObservation(*saved, "step:D4")->at("state"),
            "MERGED");
}

TEST_F(PlanningEditorTest, SaveRefusesConcurrentHumanEditAndKeepsBoth) {
  Write(plan_path_, core::ProjectPlan::Parse(kRoutePlan)->Serialize());
  ASSERT_TRUE(PlanningEditorTestPeer::Reload(editor_, true).ok());
  PlanningEditorTestPeer::EditStepNote(editor_, "Mine");
  auto other = core::ProjectPlan::Parse(kRoutePlan);
  other->route_steps[0].note = "Theirs";
  Write(plan_path_, other->Serialize());
  const std::string disk = Read(plan_path_);

  const auto status = editor_->Save();
  EXPECT_EQ(status.code(), absl::StatusCode::kAborted) << status;
  EXPECT_TRUE(editor_->dirty());
  EXPECT_EQ(editor_->plan()->route_steps[0].note, "Mine");
  EXPECT_EQ(Read(plan_path_), disk);
}

// Copied-project probe: one process annotates a step through the normal
// project-save path, a later process reopens and checks it. Skipped unless
// YAZE_PLANNING_ROUNDTRIP_PROJECT, _STEP and _NOTE name a disposable copy.
struct CopiedProject {
  project::YazeProject project;
  std::unique_ptr<EditorSet> editors;
  PlanningEditor* editor = nullptr;
};

void OpenCopiedProject(CopiedProject* copied, const std::string& path) {
  ASSERT_TRUE(copied->project.Open(path).ok());
  copied->editors =
      std::make_unique<EditorSet>(nullptr, nullptr, nullptr, 1, nullptr);
  EditorDependencies dependencies;
  dependencies.project = &copied->project;
  copied->editors->ApplyDependencies(dependencies);
  copied->editor = static_cast<PlanningEditor*>(
      copied->editors->GetEditor(EditorType::kPlanning));
  ASSERT_TRUE(copied->editor->Update().ok());
  ASSERT_TRUE(copied->editor->plan().has_value());
}

TEST(PlanningCopiedProjectProbe, AnnotateStepThroughProjectSave) {
  const char* path = std::getenv("YAZE_PLANNING_ROUNDTRIP_PROJECT");
  const char* step = std::getenv("YAZE_PLANNING_ROUNDTRIP_STEP");
  const char* note = std::getenv("YAZE_PLANNING_ROUNDTRIP_NOTE");
  if (!path || !step || !note) {
    GTEST_SKIP() << "Set YAZE_PLANNING_ROUNDTRIP_{PROJECT,STEP,NOTE}";
  }
  CopiedProject copied;
  OpenCopiedProject(&copied, path);
  const int index = copied.editor->plan()->FindStep(step);
  ASSERT_GE(index, 0);
  PlanningEditorTestPeer::EditStepNote(copied.editor, note, index);
  ASSERT_TRUE(copied.editors->PrepareProjectSave().ok());
  EXPECT_FALSE(copied.editors->HasPendingProjectDraftChanges());
}

TEST(PlanningCopiedProjectProbe, FreshReopenShowsAnnotationAndAgentStatus) {
  const char* path = std::getenv("YAZE_PLANNING_ROUNDTRIP_PROJECT");
  const char* step = std::getenv("YAZE_PLANNING_ROUNDTRIP_STEP");
  const char* note = std::getenv("YAZE_PLANNING_ROUNDTRIP_NOTE");
  if (!path || !step || !note) {
    GTEST_SKIP() << "Set YAZE_PLANNING_ROUNDTRIP_{PROJECT,STEP,NOTE}";
  }
  CopiedProject copied;
  OpenCopiedProject(&copied, path);
  const auto& plan = *copied.editor->plan();
  const int index = plan.FindStep(step);
  ASSERT_GE(index, 0);
  EXPECT_EQ(plan.route_steps[index].note, note);
  EXPECT_NE(core::FindPlanAgentObservation(plan, std::string("step:") + step),
            nullptr);
}

TEST_F(PlanningEditorTest, ExplicitDiscardReloadsOriginalBinding) {
  PlanningEditorTestPeer::EditGoal(editor_, "Edited");
  editors_->DiscardPlanningProjectDraft();
  EXPECT_FALSE(editor_->dirty());
  EXPECT_TRUE(editor_->plan()->goal.title.empty());
}

class PlanningProjectActionsTest : public ::testing::Test {
 protected:
  void SetUp() override {
    imgui_ = ImGui::CreateContext();
    ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    renderer_ = std::make_unique<gfx::NullRenderer>();
    manager_ = std::make_unique<EditorManager>();
    test::InitializeWithIsolatedSettings(*manager_, renderer_.get());
    manager_->SetAssetLoadMode(AssetLoadMode::kLazy);
    // UniqueTempPath includes the case name. Leave Windows path budget for
    // the native receipt's temporary and backup publication suffixes.
    directory_ = test::UniqueTempPath("plan");
    fs::create_directories(directory_);
    const auto rom = directory_ / "fixture.sfc";
    std::vector<char> bytes(512 * 1024, 0);
    const std::string title = "PLANNING TEST";
    std::copy(title.begin(), title.end(), bytes.begin() + 0x7FC0);
    Write(rom, std::string(bytes.begin(), bytes.end()));
    plan_path_ = directory_ / "plan.json";
    ASSERT_TRUE(core::ProjectPlan::CreateEmpty("Original")
                    .SaveToFile(plan_path_.string())
                    .ok());
    const auto descriptor = directory_ / "hack.yaze";
    Write(descriptor,
          "[project]\nname=Plan\n[files]\nrom_filename=" + rom.string() +
              "\n[planning]\nfile=plan.json\n[workspace]\nautosave_enabled="
              "false\nbackup_on_save=false\n");
    ASSERT_TRUE(manager_->OpenRomOrProject(descriptor.string()).ok());
    editor_ = static_cast<PlanningEditor*>(
        manager_->GetCurrentEditorSet()->GetEditor(EditorType::kPlanning));
    ASSERT_TRUE(editor_->Update().ok());
    PlanningEditorTestPeer::EditGoal(editor_, "Edited");
  }
  void TearDown() override {
    manager_.reset();
    renderer_.reset();
    ImGui::DestroyContext(imgui_);
    std::error_code error;
    fs::remove_all(directory_, error);
  }
  ImGuiContext* imgui_ = nullptr;
  std::unique_ptr<gfx::NullRenderer> renderer_;
  std::unique_ptr<EditorManager> manager_;
  fs::path directory_;
  fs::path plan_path_;
  PlanningEditor* editor_ = nullptr;
};

TEST_F(PlanningProjectActionsTest,
       DirtyPlanGuardsQuitCloseAndProjectReplacement) {
  manager_->Quit();
  ASSERT_TRUE(manager_->HasPendingUnsavedSessionAction());
  EXPECT_FALSE(manager_->quit());
  manager_->CancelPendingUnsavedSessionAction();
  manager_->RemoveSession(manager_->GetCurrentSessionIndex());
  EXPECT_TRUE(manager_->HasPendingUnsavedSessionAction());
  manager_->CancelPendingUnsavedSessionAction();
  EXPECT_TRUE(
      manager_->OpenRomOrProject((directory_ / "missing.yaze").string()).ok());
  ASSERT_TRUE(manager_->HasPendingUnsavedSessionAction());
  manager_->ConfirmPendingUnsavedSessionActionDiscardAndContinue();
  EXPECT_TRUE(editor_->dirty());
  EXPECT_EQ(editor_->plan()->goal.title, "Edited");
}

TEST_F(PlanningProjectActionsTest, FailedPlanSavePreventsQuit) {
  Write(plan_path_, "external recovery content");
  manager_->Quit();
  ASSERT_TRUE(manager_->HasPendingUnsavedSessionAction());
  manager_->ConfirmPendingUnsavedSessionActionSaveAndContinue();
  EXPECT_FALSE(manager_->quit());
  EXPECT_TRUE(editor_->dirty());
  EXPECT_EQ(editor_->plan()->goal.title, "Edited");
  EXPECT_EQ(Read(plan_path_), "external recovery content");
}

TEST_F(PlanningProjectActionsTest, SaveAsRefusalPreservesOriginalPlanDraft) {
  const std::string original = Read(plan_path_);
  const auto destination = directory_ / "copy.yaze";
  const auto failed_destination = directory_ / "directory.yaze";
  fs::create_directory(failed_destination);
  for (const auto& path : {destination, failed_destination}) {
    const auto status = manager_->SaveProjectAs(path.string());
    EXPECT_EQ(status.code(), absl::StatusCode::kFailedPrecondition) << status;
    EXPECT_TRUE(editor_->dirty());
    EXPECT_EQ(editor_->plan()->goal.title, "Edited");
    EXPECT_EQ(Read(plan_path_), original);
  }
  EXPECT_FALSE(fs::exists(destination));
  EXPECT_TRUE(fs::is_empty(failed_destination));
  EXPECT_FALSE(manager_->SaveProjectAs("").ok());
  EXPECT_TRUE(editor_->dirty());
  EXPECT_EQ(Read(plan_path_), original);
}

// The plan is a live reference, not a build input: a Save with only plan edits
// writes only the plan. A Save that also changes project settings rewrites the
// descriptor and publishes a native receipt as usual.
TEST_F(PlanningProjectActionsTest,
       PlanOnlySaveLeavesDescriptorAndNativeReceiptUntouched) {
  const auto descriptor = directory_ / "hack.yaze";
  const auto receipt = fs::path(descriptor.string() + ".native-save.json");
  manager_->MarkCurrentProjectDirty();
  const auto initial_save = manager_->SaveCurrentSession();
  ASSERT_TRUE(initial_save.ok()) << initial_save;
  EXPECT_FALSE(editor_->dirty());
  EXPECT_EQ(core::ProjectPlan::LoadFromFile(plan_path_.string())->goal.title,
            "Edited");
  ASSERT_TRUE(fs::is_regular_file(receipt));
  const auto descriptor_bytes = Read(descriptor);
  const auto descriptor_time = fs::last_write_time(descriptor);
  const auto receipt_bytes = Read(receipt);

  PlanningEditorTestPeer::EditGoal(editor_, "Plan only");
  const auto plan_save = manager_->SaveCurrentSession();
  ASSERT_TRUE(plan_save.ok()) << plan_save;
  EXPECT_FALSE(editor_->dirty());
  EXPECT_EQ(core::ProjectPlan::LoadFromFile(plan_path_.string())->goal.title,
            "Plan only");
  EXPECT_EQ(Read(descriptor), descriptor_bytes);
  EXPECT_EQ(fs::last_write_time(descriptor), descriptor_time);
  EXPECT_EQ(Read(receipt), receipt_bytes);

  // A concurrent human edit still refuses the plan CAS; nothing else moves.
  PlanningEditorTestPeer::EditGoal(editor_, "Mine");
  const std::string theirs =
      core::ProjectPlan::CreateEmpty("Theirs").Serialize();
  Write(plan_path_, theirs);
  const auto refused = manager_->SaveCurrentSession();
  EXPECT_EQ(refused.code(), absl::StatusCode::kAborted) << refused;
  EXPECT_TRUE(editor_->dirty());
  EXPECT_EQ(Read(plan_path_), theirs);
  EXPECT_EQ(Read(descriptor), descriptor_bytes);
  EXPECT_EQ(Read(receipt), receipt_bytes);
  manager_->GetCurrentEditorSet()->DiscardPlanningProjectDraft();

  // Project settings plus a plan edit: both persist and the receipt advances.
  PlanningEditorTestPeer::EditGoal(editor_, "Dual");
  manager_->GetCurrentProject()->name = "Renamed with plan";
  manager_->MarkCurrentProjectDirty();
  const auto combined_save = manager_->SaveCurrentSession();
  ASSERT_TRUE(combined_save.ok()) << combined_save;
  EXPECT_FALSE(editor_->dirty());
  EXPECT_EQ(core::ProjectPlan::LoadFromFile(plan_path_.string())->goal.title,
            "Dual");
  EXPECT_NE(Read(descriptor), descriptor_bytes);
  const auto advanced = nlohmann::json::parse(Read(receipt));
  EXPECT_EQ(
      advanced.at("generation"),
      nlohmann::json::parse(receipt_bytes).at("generation").get<int>() + 1);
  EXPECT_TRUE(advanced.at("bindings_complete")) << advanced.dump(2);
}

TEST_F(PlanningProjectActionsTest, SaveAndContinuePersistsPlanBeforeQuit) {
  manager_->Quit();
  ASSERT_TRUE(manager_->HasPendingUnsavedSessionAction());
  manager_->ConfirmPendingUnsavedSessionActionSaveAndContinue();
  EXPECT_TRUE(manager_->quit());
  EXPECT_FALSE(editor_->dirty());
  auto saved = core::ProjectPlan::LoadFromFile(plan_path_.string());
  ASSERT_TRUE(saved.ok());
  EXPECT_EQ(saved->goal.title, "Edited");
}

class FailedRunQuitTest : public PlanningProjectActionsTest {
 protected:
  void TearDown() override {
    SetWorkflows(ProjectWorkflowState::kIdle);
    PlanningProjectActionsTest::TearDown();
  }
  static void SetWorkflows(ProjectWorkflowState state) {
    ProjectWorkflowStatus status;
    status.state = state;
    ContentRegistry::Context::SetBuildWorkflowStatus(status);
    ContentRegistry::Context::SetRunWorkflowStatus(status);
  }
  test::FixtureOwner Owner() const {
    return {manager_->GetCurrentSessionId(), directory_ / "hack.yaze"};
  }
  void DiscardDraft() {
    manager_->GetCurrentEditorSet()->DiscardPlanningProjectDraft();
    ASSERT_FALSE(editor_->dirty());
  }
};

TEST_F(FailedRunQuitTest, KeepsTheUnsavedDraftAndLeavesNoGuard) {
  const std::string plan = Read(plan_path_);
  EXPECT_EQ(test::RequestFailedRunQuit(*manager_, Owner()),
            test::FailedRunQuit::kLeftToOwner);
  EXPECT_FALSE(manager_->quit());
  EXPECT_FALSE(manager_->HasPendingUnsavedSessionAction());
  EXPECT_TRUE(editor_->dirty());
  EXPECT_EQ(editor_->plan()->goal.title, "Edited");
  EXPECT_EQ(Read(plan_path_), plan);
}

TEST_F(FailedRunQuitTest, WaitsWhileABuildOrRunIsActive) {
  DiscardDraft();
  ProjectWorkflowStatus running;
  running.state = ProjectWorkflowState::kRunning;
  ContentRegistry::Context::SetBuildWorkflowStatus(running);
  EXPECT_EQ(test::RequestFailedRunQuit(*manager_, Owner()),
            test::FailedRunQuit::kWaitingForWorkflow);
  SetWorkflows(ProjectWorkflowState::kFailure);
  ContentRegistry::Context::SetRunWorkflowStatus(running);
  EXPECT_EQ(test::RequestFailedRunQuit(*manager_, Owner()),
            test::FailedRunQuit::kWaitingForWorkflow);
  EXPECT_FALSE(manager_->quit());
  EXPECT_FALSE(manager_->HasPendingUnsavedSessionAction());

  SetWorkflows(ProjectWorkflowState::kFailure);
  EXPECT_EQ(test::RequestFailedRunQuit(*manager_, Owner()),
            test::FailedRunQuit::kRequested);
  EXPECT_TRUE(manager_->quit());
}

TEST_F(FailedRunQuitTest, NeedsTheVerifiedFixtureOwner) {
  DiscardDraft();
  EXPECT_EQ(test::RequestFailedRunQuit(*manager_, std::nullopt),
            test::FailedRunQuit::kLeftToOwner);
  auto other = Owner();
  other.project = directory_ / "other.yaze";
  EXPECT_EQ(test::RequestFailedRunQuit(*manager_, other),
            test::FailedRunQuit::kLeftToOwner);
  other = Owner();
  other.session_id += 1;
  EXPECT_EQ(test::RequestFailedRunQuit(*manager_, other),
            test::FailedRunQuit::kLeftToOwner);
  EXPECT_FALSE(manager_->quit());
  EXPECT_FALSE(manager_->HasPendingUnsavedSessionAction());

  EXPECT_EQ(test::RequestFailedRunQuit(*manager_, Owner()),
            test::FailedRunQuit::kRequested);
  EXPECT_TRUE(manager_->quit());
}

TEST_F(PlanningEditorTest, DefaultsHoverDetailsOff) {
  EXPECT_FALSE(editor_->show_hover_details());
}

TEST(PlanningWorkflowNavigationTest, ResolvesAllSupportedTargetPrefixes) {
  const auto room = ResolveWorkflowTarget("room:0x25");
  EXPECT_EQ(room.kind, WorkflowTargetKind::kDungeonRoom);
  EXPECT_EQ(room.numeric_id, 0x25);

  const auto map = ResolveWorkflowTarget("map:$1E");
  EXPECT_EQ(map.kind, WorkflowTargetKind::kOverworldMap);
  EXPECT_EQ(map.numeric_id, 0x1E);

  const auto msg = ResolveWorkflowTarget("msg:0x10B");
  EXPECT_EQ(msg.kind, WorkflowTargetKind::kMessage);
  EXPECT_EQ(msg.numeric_id, 0x10B);

  const auto sprite = ResolveWorkflowTarget("sprite:0x42");
  EXPECT_EQ(sprite.kind, WorkflowTargetKind::kSprite);
  EXPECT_EQ(sprite.numeric_id, 0x42);

  const auto story = ResolveWorkflowTarget("story:kydrog_1");
  EXPECT_EQ(story.kind, WorkflowTargetKind::kStoryEvent);
  EXPECT_EQ(story.normalized_id, "kydrog_1");

  const auto asm_ref = ResolveWorkflowTarget("asm:Core/menu.asm:120");
  EXPECT_EQ(asm_ref.kind, WorkflowTargetKind::kAssemblySymbol);
  EXPECT_EQ(asm_ref.normalized_id, "Core/menu.asm:120");

  const auto custom_gfx = ResolveWorkflowTarget("custom_gfx:minish_walls@2");
  EXPECT_EQ(custom_gfx.kind, WorkflowTargetKind::kCustomGfxSheet);
  EXPECT_EQ(custom_gfx.normalized_id, "minish_walls");
  ASSERT_TRUE(custom_gfx.page.has_value());
  EXPECT_EQ(*custom_gfx.page, 2u);

  const auto catalog = ResolveWorkflowTarget("catalog:torch");
  EXPECT_EQ(catalog.kind, WorkflowTargetKind::kGraphicsCatalog);
  EXPECT_EQ(catalog.normalized_id, "torch");

  const auto sheet = ResolveWorkflowTarget("sheet:0xE6#1");
  EXPECT_EQ(sheet.kind, WorkflowTargetKind::kGraphicsSheet);
  EXPECT_EQ(sheet.numeric_id, 0xE6);
  ASSERT_TRUE(sheet.page.has_value());
  EXPECT_EQ(*sheet.page, 1u);

  const auto area = ResolveWorkflowTarget("area:D6");
  EXPECT_EQ(area.kind, WorkflowTargetKind::kDungeonArea);
  EXPECT_EQ(area.numeric_id, 6);

  EXPECT_EQ(ResolveWorkflowTarget("unrecognized").kind,
            WorkflowTargetKind::kUnknown);
}

TEST(PlanningWorkflowNavigationTest, DispatchesEventBusAndCatalogFallbacks) {
  ClearCatalogTileBrowserFocusRequest();
  EventBus bus;
  int room_jumped = -1;
  int map_jumped = -1;
  int msg_jumped = -1;
  int sprite_jumped = -1;
  std::string story_jumped;
  std::string asm_jumped;
  std::string custom_sheet_id;
  std::optional<size_t> custom_page;

  bus.Subscribe<JumpToRoomRequestEvent>(
      [&](const JumpToRoomRequestEvent& e) { room_jumped = e.room_id; });
  bus.Subscribe<JumpToMapRequestEvent>(
      [&](const JumpToMapRequestEvent& e) { map_jumped = e.map_id; });
  bus.Subscribe<JumpToMessageRequestEvent>(
      [&](const JumpToMessageRequestEvent& e) { msg_jumped = e.message_id; });
  bus.Subscribe<JumpToSpriteDirectoryRequestEvent>(
      [&](const JumpToSpriteDirectoryRequestEvent& e) {
        sprite_jumped = e.sprite_id;
      });
  bus.Subscribe<JumpToStoryEventRequestEvent>(
      [&](const JumpToStoryEventRequestEvent& e) {
        story_jumped = e.event_id;
      });
  bus.Subscribe<JumpToAssemblySymbolRequestEvent>(
      [&](const JumpToAssemblySymbolRequestEvent& e) {
        asm_jumped = e.symbol;
      });
  bus.Subscribe<JumpToCustomSheetRequestEvent>(
      [&](const JumpToCustomSheetRequestEvent& e) {
        custom_sheet_id = e.asset_id;
        custom_page = e.page_index;
      });

  EXPECT_TRUE(DispatchWorkflowTargetJump("room:0x27", &bus).dispatched);
  EXPECT_EQ(room_jumped, 0x27);

  EXPECT_TRUE(DispatchWorkflowTargetJump("map:0x05", &bus).dispatched);
  EXPECT_EQ(map_jumped, 0x05);

  EXPECT_TRUE(DispatchWorkflowTargetJump("msg:0x44", &bus).dispatched);
  EXPECT_EQ(msg_jumped, 0x44);

  EXPECT_TRUE(DispatchWorkflowTargetJump("sprite:0x18", &bus).dispatched);
  EXPECT_EQ(sprite_jumped, 0x18);

  EXPECT_TRUE(
      DispatchWorkflowTargetJump("story:farore_intro", &bus).dispatched);
  EXPECT_EQ(story_jumped, "farore_intro");

  EXPECT_TRUE(DispatchWorkflowTargetJump("asm:Sprite_Main", &bus).dispatched);
  EXPECT_EQ(asm_jumped, "Sprite_Main");

  auto parsed_gfx = core::CustomGfxManifest::Parse(
      R"({"schema_version":1,"assets":[{"id":"hero_mask","label":"Hero Mask","yaze_4bpp_bin":"hero.bin","compiled_4bpp":"hero.4bpp","tile_layout":{"pages":[{"offset":0,"hex":"0xE6","label":"Base"},{"offset":2048,"hex":"0xE7","label":"Walk"}]}}]})",
      "manifest.json", ".");
  ASSERT_TRUE(parsed_gfx.ok()) << parsed_gfx.status();
  const core::CustomGfxManifest& custom_gfx = *parsed_gfx;

  EXPECT_TRUE(DispatchWorkflowTargetJump("custom_gfx:hero_mask@1", &bus, 0,
                                         nullptr, &custom_gfx)
                  .dispatched);
  EXPECT_EQ(custom_sheet_id, "hero_mask");
  ASSERT_TRUE(custom_page.has_value());
  EXPECT_EQ(*custom_page, 1u);

  custom_sheet_id.clear();
  const auto missing = DispatchWorkflowTargetJump(
      "custom_gfx:missing_art", &bus, 0, nullptr, &custom_gfx);
  EXPECT_TRUE(missing.dispatched);
  EXPECT_FALSE(missing.warning.empty());
  EXPECT_TRUE(custom_sheet_id.empty());
  const auto focus = ConsumeCatalogTileBrowserFocusRequest();
  ASSERT_TRUE(focus.has_value());
  EXPECT_EQ(focus->search, "missing_art");
  EXPECT_EQ(focus->asset_id_or_name, "missing_art");
}

TEST(CatalogTileBrowserFocusTest, FocusQueueAndSourceMatching) {
  CatalogTileBrowserState state;
  EXPECT_FALSE(state.show_hover_details_);

  ClearCatalogTileBrowserFocusRequest();
  RequestCatalogTileBrowserFocus(
      {"torch", "minish_torch", CatalogResourceKind::kDungeonTile, false, ""});
  const auto first = ConsumeCatalogTileBrowserFocusRequest();
  ASSERT_TRUE(first.has_value());
  EXPECT_EQ(first->search, "torch");
  EXPECT_EQ(first->asset_id_or_name, "minish_torch");
  EXPECT_EQ(first->kind, CatalogResourceKind::kDungeonTile);
  EXPECT_FALSE(ConsumeCatalogTileBrowserFocusRequest().has_value());

  EXPECT_GT(CatalogKindFilterIndexFor(CatalogResourceKind::kDungeonTile, false),
            0);
  EXPECT_GT(CatalogKindFilterIndexFor(std::nullopt, true), 0);
  EXPECT_EQ(CatalogKindFilterIndexFor(std::nullopt, false), 0);

  CatalogSheetSource p1;
  p1.id = "minish_torch_p1";
  p1.asset_id = "minish_torch";
  p1.name = "Minish Torch Page 2";
  p1.page = 1;

  CatalogSheetSource p0;
  p0.id = "minish_torch_p0";
  p0.asset_id = "minish_torch";
  p0.name = "Minish Torch";
  p0.page = 0;

  std::vector<CatalogSheetSource> sources = {p1, p0};
  EXPECT_EQ(FindCatalogSourceMatchIndex(sources, "minish_torch"), 1);
  EXPECT_EQ(FindCatalogSourceMatchIndex(sources, "torch"), 1);
  EXPECT_EQ(FindCatalogSourceMatchIndex(sources, "nonexistent"), -1);
}

TEST_F(PlanningEditorTest, RevertDiscardsDraftEditsAndChecksLiveRomBadge) {
  EXPECT_FALSE(PlanningEditorTestPeer::IsLiveRomActive(editor_));
  ASSERT_TRUE(editor_->plan().has_value());
  const std::string original_title = editor_->plan()->goal.title;

  PlanningEditorTestPeer::EditGoal(editor_, "Temporary Unsaved Edit");
  PlanningEditorTestPeer::AddStep(editor_, "TEMP_STEP");
  EXPECT_TRUE(editor_->dirty());

  ASSERT_TRUE(PlanningEditorTestPeer::Reload(editor_, /*discard=*/true).ok());
  EXPECT_FALSE(editor_->dirty());
  ASSERT_TRUE(editor_->plan().has_value());
  EXPECT_EQ(editor_->plan()->goal.title, original_title);
  EXPECT_LT(editor_->plan()->FindStep("TEMP_STEP"), 0);
}

TEST(PlanningEditorTargetTest, ApothecaryTargetPrefixesResolveCleanly) {
  const auto apoth = ResolveWorkflowTarget("sprite:$2d");
  EXPECT_EQ(apoth.kind, WorkflowTargetKind::kSprite);
  EXPECT_EQ(apoth.numeric_id, 0x2D);

  const auto asset_t = ResolveWorkflowTarget("asset:deku_flower");
  EXPECT_EQ(asset_t.kind, WorkflowTargetKind::kCustomGfxSheet);
  EXPECT_EQ(asset_t.normalized_id, "deku_flower");
}

}  // namespace
}  // namespace yaze::editor
