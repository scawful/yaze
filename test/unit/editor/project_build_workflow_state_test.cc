#include <gtest/gtest.h>

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <memory>
#include <optional>
#include <thread>
#include <vector>

#ifndef _WIN32
#include <unistd.h>
#endif

#include "absl/cleanup/cleanup.h"
#include "app/editor/core/content_registry.h"
#include "app/editor/editor_manager.h"
#include "app/editor/sprite/sprite_editor.h"
#include "app/editor/system/session/project_build_workflow.h"
#include "app/editor/system/session/project_manager.h"
#include "app/editor/system/session/rom_lifecycle_manager.h"
#include "app/editor/system/session/session_coordinator.h"
#include "app/gfx/backend/null_renderer.h"
#include "core/features.h"
#include "core/native_save_receipt.h"
#include "core/project.h"
#include "core/source_artifact_publisher.h"
#include "editor_test_support.h"
#include "imgui/imgui.h"
#include "test_utils.h"
#include "testing.h"
#include "unique_temp_path.h"

#ifdef YAZE_WITH_JSON
#include "nlohmann/json.hpp"
#endif

namespace yaze::editor {
namespace {

void WriteRomFile(const std::filesystem::path& path,
                  const std::string& title = "YAZE TEST ROM") {
  std::vector<uint8_t> rom_data(512 * 1024, 0x00);
  for (size_t i = 0; i < title.size() && i < 21; ++i) {
    rom_data[0x7FC0 + i] = static_cast<uint8_t>(title[i]);
  }
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  ASSERT_TRUE(out.is_open());
  out.write(reinterpret_cast<const char*>(rom_data.data()),
            static_cast<std::streamsize>(rom_data.size()));
  ASSERT_TRUE(out.good());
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

std::string DelayCommand() {
#ifdef _WIN32
  return "ping -n 3 127.0.0.1 >nul";
#else
  return "sleep 2";
#endif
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

int SetAppData(const std::string& value) {
#ifdef _WIN32
  return _putenv_s("YAZE_APP_DATA_DIR", value.c_str());
#else
  return setenv("YAZE_APP_DATA_DIR", value.c_str(), 1);
#endif
}

struct ProjectFiles {
  std::filesystem::path descriptor;
  std::filesystem::path source;
  std::filesystem::path output;
};

class ProjectBuildWorkflowStateTest : public ::testing::Test {
 protected:
  void SetUp() override {
    const auto unique = test::UniqueTempPath("yaze_build_workflow", "");
    temp_ =
        unique.parent_path() /
        ("yaze_bwf_" +
         std::to_string(std::hash<std::string>{}(unique.filename().string())));
    std::filesystem::create_directories(temp_);
    const char* previous = std::getenv("YAZE_APP_DATA_DIR");
    if (previous != nullptr) {
      previous_app_data_ = previous;
    }
    ASSERT_EQ(SetAppData((temp_ / "app-data").string()), 0);
    imgui_ = ImGui::CreateContext();
    ImGui::SetCurrentContext(imgui_);
    ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    renderer_ = std::make_unique<gfx::NullRenderer>();
    manager_ = std::make_unique<EditorManager>();
    test::InitializeWithIsolatedSettings(*manager_, renderer_.get());
    manager_->SetAssetLoadMode(AssetLoadMode::kLazy);
  }

  void TearDown() override {
    // Join/cancel owned children before removing their inputs or app-data root.
    manager_.reset();
    renderer_.reset();
    if (imgui_ != nullptr) {
      ImGui::DestroyContext(imgui_);
    }
    if (previous_app_data_.has_value()) {
      EXPECT_EQ(SetAppData(*previous_app_data_), 0);
    } else {
#ifdef _WIN32
      EXPECT_EQ(_putenv_s("YAZE_APP_DATA_DIR", ""), 0);
#else
      EXPECT_EQ(unsetenv("YAZE_APP_DATA_DIR"), 0);
#endif
    }
    std::error_code ec;
    std::filesystem::remove_all(temp_, ec);
  }

  ProjectFiles CreateProject(const std::string& name, bool delayed = false,
                             bool output_configured = true) {
    const auto root = temp_ / name;
    std::filesystem::create_directories(root);
    ProjectFiles files{root / "project.yaze", root / "source.sfc",
                       root / "output.sfc"};
    WriteRomFile(files.source, name);
    WriteRomFile(files.output, "STALE OUTPUT");
    project::YazeProject project;
    project.name = name;
    project.metadata.project_id = "workflow_" + name;
    project.filepath = files.descriptor.string();
    project.rom_filename = files.source.string();
    project.build_target =
        output_configured ? files.output.filename().string() : "";
    project.build_script = output_configured
                               ? CopyCommand(files.source, files.output)
                               : DelayCommand();
    if (delayed && output_configured) {
      project.build_script = DelayCommand() + " && " + project.build_script;
    }
    EXPECT_OK(project.Save());
    project::YazeProject saved;
    EXPECT_OK(saved.Open(files.descriptor.string()));
    EXPECT_EQ(std::filesystem::path(saved.rom_filename), files.source);
    return files;
  }

  absl::Status OpenProject(const ProjectFiles& files) {
    project::YazeProject saved;
    const auto status = saved.Open(files.descriptor.string());
    if (!status.ok()) {
      return status;
    }
    if (saved.rom_filename.empty() ||
        !std::filesystem::is_regular_file(saved.rom_filename)) {
      return absl::FailedPreconditionError(
          "Test project must have an existing ROM; never open a file picker");
    }
    return manager_->OpenRomOrProject(files.descriptor.string());
  }

  bool PumpUntil(const std::function<bool()>& finished) {
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(10);
    do {
      ImGui::GetIO().DisplaySize = ImVec2(1280, 720);
      ImGui::NewFrame();
      const auto status = manager_->Update();
      ImGui::Render();
      if (!status.ok()) {
        ADD_FAILURE() << status;
        return false;
      }
      if (finished()) {
        return true;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(25));
    } while (std::chrono::steady_clock::now() < deadline);
    ADD_FAILURE() << "Timed out waiting for project workflow: "
                  << ContentRegistry::Context::build_workflow_status().summary
                  << ": "
                  << ContentRegistry::Context::build_workflow_status().detail;
    return false;
  }

  bool WaitFor(ProjectWorkflowState state) {
    return PumpUntil([state] {
      return ContentRegistry::Context::build_workflow_status().state == state;
    });
  }

  bool WaitForCopiedOutput(const ProjectFiles& files) {
    return PumpUntil([&files] {
      const auto source = core::ComputeSourceArtifactFileSha256(files.source);
      const auto output = core::ComputeSourceArtifactFileSha256(files.output);
      return source.ok() && output.ok() && *source == *output;
    });
  }

  void ReopenManager() {
    manager_.reset();
    manager_ = std::make_unique<EditorManager>();
    test::InitializeWithIsolatedSettings(*manager_, renderer_.get());
    manager_->SetAssetLoadMode(AssetLoadMode::kLazy);
  }

#ifndef _WIN32
  // Saved once before the first build; later attempts are steered by flag
  // files so the saved inputs, and therefore the fingerprint, never change.
  void UseFlaggedBuildScript(const ProjectFiles& files) {
    const auto root = files.descriptor.parent_path();
    manager_->GetCurrentProject()->build_script =
        "echo started >> \"" + (root / "started.txt").string() +
        "\"; test -e \"" + (root / "slow.flag").string() +
        "\" && sleep 2; test -e \"" + (root / "fail.flag").string() +
        "\" && exit 7; " + CopyCommand(files.source, files.output);
    manager_->MarkCurrentProjectDirty();
    ASSERT_OK(manager_->SaveProject());
  }
#endif

  std::string EditingSource() {
    const auto* session =
        manager_->session_coordinator()->GetActiveRomSession();
    return session != nullptr && session->rom_baseline.has_value()
               ? session->rom_baseline->editing_source_path
               : "";
  }

#ifdef YAZE_WITH_JSON
  nlohmann::json ControlStatus() {
    return nlohmann::json::parse(
        manager_->ExecuteEditorControl(R"({"command":"status"})"));
  }

  nlohmann::json ExpectedEditor() {
    const auto state = ControlStatus().at("state");
    nlohmann::json expected;
    for (const char* key :
         {"pid", "session_id", "project_path", "rom_path", "rom_sha256"}) {
      expected[key] = state.at(key);
    }
    return expected;
  }

  nlohmann::json Control(const std::string& command,
                         const nlohmann::json& expected) {
    return nlohmann::json::parse(manager_->ExecuteEditorControl(nlohmann::json{
        {"command", command},
        { "expected",
          expected }}.dump()));
  }
#endif

  std::filesystem::path temp_;
  std::optional<std::string> previous_app_data_;
  ImGuiContext* imgui_ = nullptr;
  std::unique_ptr<gfx::NullRenderer> renderer_;
  std::unique_ptr<EditorManager> manager_;
};

TEST_F(ProjectBuildWorkflowStateTest, RunRequiresSuccessfulBuildIdentity) {
  const auto files = CreateProject("BuildRunIdentity");
  ASSERT_OK(OpenProject(files));
  EXPECT_FALSE(manager_->RunCurrentProject().ok());
  ASSERT_OK(manager_->BuildCurrentProject());
  const auto hash = core::ComputeSourceArtifactFileSha256(files.output);
  ASSERT_TRUE(hash.ok());
  ASSERT_OK(manager_->RunCurrentProject());
  EXPECT_EQ(
      LoadedLoRomSha256(*manager_, std::filesystem::file_size(files.output)),
      *hash);
  WriteRomFile(files.output, "CHANGED OUTPUT");
  EXPECT_FALSE(manager_->RunCurrentProject().ok());
}

TEST_F(ProjectBuildWorkflowStateTest, GenericRepeatBuildAdmitsUnchangedOutput) {
  const auto files = CreateProject("UnchangedOutput");
  ASSERT_OK(OpenProject(files));
  ASSERT_OK(manager_->BuildCurrentProject());
  const auto first = core::ComputeSourceArtifactFileSha256(files.output);
  ASSERT_TRUE(first.ok());
  ASSERT_OK(manager_->BuildCurrentProject());
  const auto second = core::ComputeSourceArtifactFileSha256(files.output);
  ASSERT_TRUE(second.ok());
  EXPECT_EQ(*first, *second);
  ASSERT_OK(manager_->RunCurrentProject());
}

TEST_F(ProjectBuildWorkflowStateTest, ColdReopenAdmitsUnchangedGenericBuild) {
  const auto files = CreateProject("ColdReopenBuild");
  ASSERT_OK(OpenProject(files));
  ASSERT_OK(manager_->BuildCurrentProject());
  const auto first = core::ComputeSourceArtifactFileSha256(files.output);
  ASSERT_TRUE(first.ok());
  manager_.reset();
  manager_ = std::make_unique<EditorManager>();
  test::InitializeWithIsolatedSettings(*manager_, renderer_.get());
  manager_->SetAssetLoadMode(AssetLoadMode::kLazy);
  ASSERT_OK(OpenProject(files));
  ASSERT_OK(manager_->BuildCurrentProject());
  const auto second = core::ComputeSourceArtifactFileSha256(files.output);
  ASSERT_TRUE(second.ok());
  EXPECT_EQ(*first, *second);
  ASSERT_OK(manager_->RunCurrentProject());
}

TEST_F(ProjectBuildWorkflowStateTest, ColdReopenRunsUnchangedBuildOutput) {
  const auto files = CreateProject("ColdRunRecord");
  ASSERT_OK(OpenProject(files));
  ASSERT_OK(manager_->BuildCurrentProject());
  const auto hash = core::ComputeSourceArtifactFileSha256(files.output);
  ASSERT_TRUE(hash.ok());
  ReopenManager();
  ASSERT_OK(OpenProject(files));
  ASSERT_OK(manager_->RunCurrentProject());
  EXPECT_EQ(
      LoadedLoRomSha256(*manager_, std::filesystem::file_size(files.output)),
      *hash);
}

TEST_F(ProjectBuildWorkflowStateTest, ColdRunRefusesChangedSavedInputs) {
  const auto files = CreateProject("ColdRunInputs");
  ASSERT_OK(OpenProject(files));
  ASSERT_OK(manager_->BuildCurrentProject());
  ReopenManager();
  ASSERT_OK(OpenProject(files));
  manager_->GetCurrentProject()->name = "Changed after the build";
  manager_->MarkCurrentProjectDirty();
  ASSERT_OK(manager_->SaveProject());
  const auto refused = manager_->RunCurrentProject();
  EXPECT_NE(refused.message().find("Build the project before running"),
            std::string::npos)
      << refused;
}

TEST_F(ProjectBuildWorkflowStateTest, ColdRunRefusesChangedOutput) {
  const auto files = CreateProject("ColdRunOutput");
  ASSERT_OK(OpenProject(files));
  ASSERT_OK(manager_->BuildCurrentProject());
  WriteRomFile(files.output, "CHANGED OUTPUT");
  ReopenManager();
  ASSERT_OK(OpenProject(files));
  const auto refused = manager_->RunCurrentProject();
  EXPECT_NE(refused.message().find("changed since the last successful build"),
            std::string::npos)
      << refused;
}

TEST_F(ProjectBuildWorkflowStateTest, CopiedProjectDoesNotInheritBuildRecord) {
  const auto files = CreateProject("ColdRunOriginal");
  ASSERT_OK(OpenProject(files));
  ASSERT_OK(manager_->BuildCurrentProject());
  const auto record = ProjectBuildRecordPath(files.descriptor.string());
  ASSERT_TRUE(record.ok()) << record.status();
  ASSERT_TRUE(std::filesystem::is_regular_file(*record));
  ReopenManager();
  const auto copy_root = temp_ / "ColdRunCopy";
  std::filesystem::copy(files.descriptor.parent_path(), copy_root,
                        std::filesystem::copy_options::recursive);
  const ProjectFiles copy{copy_root / "project.yaze", copy_root / "source.sfc",
                          copy_root / "output.sfc"};
  ASSERT_OK(OpenProject(copy));
  const auto refused = manager_->RunCurrentProject();
  EXPECT_NE(refused.message().find("Build the project before running"),
            std::string::npos)
      << refused;
}

TEST_F(ProjectBuildWorkflowStateTest, MalformedBuildRecordReadsAsAbsent) {
  const auto files = CreateProject("ColdRunMalformed");
  ASSERT_OK(OpenProject(files));
  ASSERT_OK(manager_->BuildCurrentProject());
  const auto record = ProjectBuildRecordPath(files.descriptor.string());
  ASSERT_TRUE(record.ok()) << record.status();
  std::ofstream(*record, std::ios::binary | std::ios::trunc) << "not a record";
  ReopenManager();
  ASSERT_OK(OpenProject(files));
  const auto refused = manager_->RunCurrentProject();
  EXPECT_NE(refused.message().find("Build the project before running"),
            std::string::npos)
      << refused;
}

#ifndef _WIN32
TEST_F(ProjectBuildWorkflowStateTest, FailedRebuildRevokesRecordAcrossReopen) {
  const auto files = CreateProject("ColdRunFailedRebuild");
  ASSERT_OK(OpenProject(files));
  ASSERT_NO_FATAL_FAILURE(UseFlaggedBuildScript(files));
  ASSERT_OK(manager_->BuildCurrentProject());
  const auto output = core::ComputeSourceArtifactFileSha256(files.output);
  ASSERT_TRUE(output.ok());
  std::ofstream(files.descriptor.parent_path() / "fail.flag") << "1";
  EXPECT_FALSE(manager_->BuildCurrentProject().ok());
  const auto after = core::ComputeSourceArtifactFileSha256(files.output);
  ASSERT_TRUE(after.ok());
  ASSERT_EQ(*after, *output);
  ReopenManager();
  ASSERT_OK(OpenProject(files));
  const auto refused = manager_->RunCurrentProject();
  EXPECT_NE(refused.message().find("Build the project before running"),
            std::string::npos)
      << refused;
}

TEST_F(ProjectBuildWorkflowStateTest,
       CancelledRebuildRevokesRecordAcrossReopen) {
  const auto files = CreateProject("ColdRunCancelledRebuild");
  ASSERT_OK(OpenProject(files));
  ASSERT_NO_FATAL_FAILURE(UseFlaggedBuildScript(files));
  ASSERT_OK(manager_->BuildCurrentProject());
  std::ofstream(files.descriptor.parent_path() / "slow.flag") << "1";
  manager_->QueueBuildCurrentProject();
  ASSERT_EQ(ContentRegistry::Context::build_workflow_status().state,
            ProjectWorkflowState::kRunning);
  ASSERT_OK(manager_->CancelQueuedProjectBuild());
  ASSERT_TRUE(WaitFor(ProjectWorkflowState::kFailure));
  ReopenManager();
  ASSERT_OK(OpenProject(files));
  const auto refused = manager_->RunCurrentProject();
  EXPECT_NE(refused.message().find("Build the project before running"),
            std::string::npos)
      << refused;
}

TEST_F(ProjectBuildWorkflowStateTest,
       UnremovableBuildRecordRefusesBuildBeforeChildStarts) {
  if (geteuid() == 0) {
    GTEST_SKIP() << "Directory permissions do not bind root";
  }
  const auto files = CreateProject("ColdRunUnremovable");
  ASSERT_OK(OpenProject(files));
  ASSERT_NO_FATAL_FAILURE(UseFlaggedBuildScript(files));
  ASSERT_OK(manager_->BuildCurrentProject());
  const auto record = ProjectBuildRecordPath(files.descriptor.string());
  ASSERT_TRUE(record.ok()) << record.status();
  const auto record_bytes = [&record] {
    std::ifstream input(*record, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(input), {});
  };
  const auto before = record_bytes();
  const auto started = files.descriptor.parent_path() / "started.txt";
  ASSERT_TRUE(std::filesystem::remove(started));
  const auto directory = record->parent_path();
  std::filesystem::permissions(
      directory,
      std::filesystem::perms::owner_read | std::filesystem::perms::owner_exec,
      std::filesystem::perm_options::replace);
  const absl::Cleanup restore = [&directory] {
    std::filesystem::permissions(directory, std::filesystem::perms::owner_all,
                                 std::filesystem::perm_options::replace);
  };
  std::ofstream(files.descriptor.parent_path() / "fail.flag") << "1";
  const auto refused = manager_->BuildCurrentProject();
  EXPECT_NE(refused.message().find("Cannot remove the previous build record"),
            std::string::npos)
      << refused;
  EXPECT_FALSE(std::filesystem::exists(started));
  EXPECT_EQ(record_bytes(), before);
}
#endif

TEST_F(ProjectBuildWorkflowStateTest, DeterministicRepeatBuildRetainsProof) {
  const auto files = CreateProject("RepeatBuild");
  ASSERT_OK(OpenProject(files));
  ASSERT_OK(manager_->BuildCurrentProject());
  const auto first = core::ComputeSourceArtifactFileSha256(files.output);
  ASSERT_TRUE(first.ok());
  ASSERT_OK(manager_->BuildCurrentProject());
  const auto second = core::ComputeSourceArtifactFileSha256(files.output);
  ASSERT_TRUE(second.ok());
  EXPECT_EQ(*first, *second);
  ASSERT_OK(manager_->RunCurrentProject());
}

TEST_F(ProjectBuildWorkflowStateTest, OverlappingQueuedAndSyncBuildsRefused) {
  const auto files = CreateProject("BuildOverlap", false, false);
  ASSERT_OK(OpenProject(files));
  manager_->QueueBuildCurrentProject();
  EXPECT_EQ(manager_->BuildCurrentProject().code(),
            absl::StatusCode::kAlreadyExists);
  ASSERT_TRUE(WaitFor(ProjectWorkflowState::kSuccess));
}

TEST_F(ProjectBuildWorkflowStateTest, RunWhileBuildRunningIsRefused) {
  const auto files = CreateProject("RunDuringBuild", true);
  ASSERT_OK(OpenProject(files));
  manager_->QueueBuildCurrentProject();
  EXPECT_FALSE(manager_->RunCurrentProject().ok());
  ASSERT_TRUE(WaitFor(ProjectWorkflowState::kSuccess));
  ASSERT_OK(manager_->RunCurrentProject());
}

TEST_F(ProjectBuildWorkflowStateTest, FailedBuildRevokesPriorRunEligibility) {
  const auto files = CreateProject("FailedRevokesRun");
  ASSERT_OK(OpenProject(files));
  ASSERT_OK(manager_->BuildCurrentProject());
  const auto marker = temp_ / "failed-child-started.txt";
#ifdef _WIN32
  manager_->GetCurrentProject()->build_script =
      "cmd /c \"echo started>\"" + marker.string() + "\" & exit /b 7\"";
#else
  manager_->GetCurrentProject()->build_script =
      "echo started > \"" + marker.string() + "\"; exit 7";
#endif
  manager_->MarkCurrentProjectDirty();
  ASSERT_OK(manager_->SaveProject());
  EXPECT_FALSE(manager_->BuildCurrentProject().ok());
  EXPECT_TRUE(std::filesystem::exists(marker));
  EXPECT_TRUE(std::filesystem::exists(files.output));
  EXPECT_FALSE(manager_->RunCurrentProject().ok());
}

TEST_F(ProjectBuildWorkflowStateTest, RunRefusesDirtyRomWithoutSavedChanges) {
  const auto files = CreateProject("DirtyRun");
  ASSERT_OK(OpenProject(files));
  ASSERT_OK(manager_->BuildCurrentProject());
  ASSERT_OK(manager_->GetCurrentRom()->WriteByte(0, 0x01));
  EXPECT_FALSE(manager_->RunCurrentProject().ok());
}

TEST_F(ProjectBuildWorkflowStateTest, ForeignViewerCannotCancelOrAdoptBuild) {
  const auto a = CreateProject("ProjectA", true);
  const auto b = CreateProject("ProjectB");
  ASSERT_OK(OpenProject(a));
  const auto owner_id = manager_->GetCurrentSessionId();
  const auto owner_index = manager_->GetCurrentSessionIndex();
  manager_->QueueBuildCurrentProject();
  ASSERT_OK(OpenProject(b));
  ASSERT_NE(manager_->GetCurrentSessionId(), owner_id);
  EXPECT_EQ(manager_->CancelQueuedProjectBuild().code(),
            absl::StatusCode::kFailedPrecondition);
  EXPECT_FALSE(manager_->RunCurrentProject().ok());
  ASSERT_TRUE(WaitForCopiedOutput(a));
  EXPECT_NE(ContentRegistry::Context::build_workflow_status().state,
            ProjectWorkflowState::kSuccess);
  manager_->SwitchToSession(owner_index);
  ASSERT_TRUE(WaitFor(ProjectWorkflowState::kSuccess));
  ASSERT_OK(manager_->RunCurrentProject());
}

TEST_F(ProjectBuildWorkflowStateTest,
       OwnerCompletionSurvivesAnotherProjectBuild) {
  const auto a = CreateProject("HistoryOwnerA", true);
  const auto b = CreateProject("HistoryOwnerB", true);
  ASSERT_OK(OpenProject(a));
  const auto a_index = manager_->GetCurrentSessionIndex();
  manager_->QueueBuildCurrentProject();
  ASSERT_OK(OpenProject(b));
  const auto b_index = manager_->GetCurrentSessionIndex();
  ASSERT_TRUE(PumpUntil([] {
    return ContentRegistry::Context::build_workflow_status().state ==
           ProjectWorkflowState::kIdle;
  }));
  EXPECT_TRUE(ContentRegistry::Context::workflow_history().empty());
  manager_->QueueBuildCurrentProject();
  manager_->SwitchToSession(a_index);
  ASSERT_TRUE(PumpUntil(
      [] { return ContentRegistry::Context::workflow_history().size() == 1; }));
  EXPECT_EQ(ContentRegistry::Context::workflow_history()[0].status.state,
            ProjectWorkflowState::kSuccess);
  ASSERT_TRUE(WaitForCopiedOutput(b));
  manager_->SwitchToSession(b_index);
  ASSERT_TRUE(PumpUntil(
      [] { return ContentRegistry::Context::workflow_history().size() == 2; }));
  EXPECT_EQ(ContentRegistry::Context::workflow_history()[1].status.state,
            ProjectWorkflowState::kSuccess);
  // Another idle frame must not deliver either terminal event twice.
  ASSERT_TRUE(PumpUntil([] { return true; }));
  EXPECT_EQ(ContentRegistry::Context::workflow_history().size(), 2u);
}

TEST_F(ProjectBuildWorkflowStateTest,
       StartingNextBuildPreservesUnpolledTerminalResult) {
  const auto a = CreateProject("UnpolledA");
  const auto b = CreateProject("UnpolledB", true);
  ASSERT_OK(OpenProject(a));
  RomLifecycleManager lifecycle(
      {.session_coordinator = manager_->session_coordinator()});
  ProjectManager workflow(nullptr);
  workflow.SetBuildWorkflowServices(&lifecycle);
  const auto prepare = [&] {
    const auto* session =
        manager_->session_coordinator()->GetActiveRomSession();
    ProjectBuildPrepareInputs inputs;
    inputs.origin_session_id = manager_->GetCurrentSessionId();
    inputs.origin_session_active = true;
    inputs.project = manager_->GetCurrentProject();
    inputs.editing_source_path = session->rom_baseline->editing_source_path;
    inputs.rom_baseline = session->rom_baseline;
    return workflow.PrepareProjectBuildRequest(inputs);
  };
  const auto first = prepare();
  ASSERT_TRUE(first.ok()) << first.status();
  ASSERT_OK(workflow.StartPreparedProjectBuild(*first, false));
  const auto deadline =
      std::chrono::steady_clock::now() + std::chrono::seconds(10);
  while (workflow.HasActiveProjectBuildForOrigin(first->origin.session_id,
                                                 a.descriptor.string()) &&
         std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  ASSERT_FALSE(workflow.HasActiveProjectBuildForOrigin(first->origin.session_id,
                                                       a.descriptor.string()));
  ASSERT_OK(OpenProject(b));
  const auto second = prepare();
  ASSERT_TRUE(second.ok()) << second.status();
  ASSERT_OK(workflow.StartPreparedProjectBuild(*second, false));
  const auto delivered = workflow.PollProjectBuildForViewer(
      first->origin.session_id, a.descriptor.string());
  ASSERT_TRUE(delivered.newly_finished);
  EXPECT_EQ(delivered.finished.attempt_id, first->attempt_id);
  EXPECT_EQ(delivered.finished.terminal_state,
            ProjectBuildTerminalState::kSucceeded);
  EXPECT_TRUE(workflow.HasActiveProjectBuildForOrigin(second->origin.session_id,
                                                      b.descriptor.string()));
  EXPECT_FALSE(workflow
                   .PollProjectBuildForViewer(first->origin.session_id,
                                              a.descriptor.string())
                   .newly_finished);
  ASSERT_OK(workflow.CancelProjectBuildForOwner(second->origin.session_id,
                                                b.descriptor.string()));
}

TEST_F(ProjectBuildWorkflowStateTest, ClosedOwnerCannotTransferResultToReopen) {
  const auto a = CreateProject("ClosedOwner", true);
  const auto b = CreateProject("RemainingViewer");
  ASSERT_OK(OpenProject(a));
  const auto owner_id = manager_->GetCurrentSessionId();
  const auto owner_index = manager_->GetCurrentSessionIndex();
  manager_->QueueBuildCurrentProject();
  ASSERT_OK(OpenProject(b));
  manager_->session_coordinator()->CloseSession(owner_index);
  ASSERT_TRUE(WaitForCopiedOutput(a));
  ASSERT_OK(OpenProject(a));
  EXPECT_NE(manager_->GetCurrentSessionId(), owner_id);
  EXPECT_FALSE(manager_->RunCurrentProject().ok());
  EXPECT_TRUE(std::filesystem::exists(a.output));
}

TEST_F(ProjectBuildWorkflowStateTest, OwnerCancelRevokesRunAndRetainsOutput) {
  const auto files = CreateProject("OwnerCancel");
  ASSERT_OK(OpenProject(files));
  ASSERT_OK(manager_->BuildCurrentProject());
  manager_->GetCurrentProject()->build_script =
      DelayCommand() + " && " + CopyCommand(files.source, files.output);
  manager_->MarkCurrentProjectDirty();
  ASSERT_OK(manager_->SaveProject());
  manager_->QueueBuildCurrentProject();
  ASSERT_EQ(ContentRegistry::Context::build_workflow_status().state,
            ProjectWorkflowState::kRunning);
  ASSERT_OK(manager_->CancelQueuedProjectBuild());
  ASSERT_TRUE(WaitFor(ProjectWorkflowState::kFailure));
  EXPECT_TRUE(std::filesystem::exists(files.output));
  EXPECT_FALSE(manager_->RunCurrentProject().ok());
}

TEST_F(ProjectBuildWorkflowStateTest, ChangedSourceDuringBuildFailsCompletion) {
  const auto files = CreateProject("InputChanged", true);
  ASSERT_OK(OpenProject(files));
  manager_->QueueBuildCurrentProject();
  WriteRomFile(files.source, "CHANGED SOURCE");
  ASSERT_TRUE(WaitFor(ProjectWorkflowState::kFailure));
  EXPECT_FALSE(manager_->RunCurrentProject().ok());
}

TEST_F(ProjectBuildWorkflowStateTest, MissingConfiguredSourceRefusesBuild) {
  const auto files = CreateProject("MissingSource");
  ASSERT_OK(OpenProject(files));
  std::filesystem::rename(files.source, files.source.string() + ".retained");
  EXPECT_FALSE(manager_->BuildCurrentProject().ok());
  EXPECT_FALSE(manager_->RunCurrentProject().ok());
}

TEST_F(ProjectBuildWorkflowStateTest, NewNativeSaveGenerationFailsCompletion) {
  const auto files = CreateProject("NativeGeneration", true);
  ASSERT_OK(OpenProject(files));
  ASSERT_OK(manager_->SaveProject());
  const auto first = core::ReadVerifiedCommittedNativeSaveIdentity(
      EditingSource(), files.descriptor.string());
  ASSERT_TRUE(first.ok()) << first.status();
  manager_->QueueBuildCurrentProject();
  ASSERT_EQ(ContentRegistry::Context::build_workflow_status().state,
            ProjectWorkflowState::kRunning);
  ASSERT_OK(manager_->SaveProject());
  const auto second = core::ReadVerifiedCommittedNativeSaveIdentity(
      EditingSource(), files.descriptor.string());
  ASSERT_TRUE(second.ok()) << second.status();
  ASSERT_GT(second->generation, first->generation);
  ASSERT_TRUE(WaitFor(ProjectWorkflowState::kFailure));
  EXPECT_FALSE(manager_->RunCurrentProject().ok());
}

TEST_F(ProjectBuildWorkflowStateTest, ReboundNativeContextCannotBecomeGeneric) {
  const auto files = CreateProject("ReboundNative");
  ASSERT_OK(OpenProject(files));
  ASSERT_OK(manager_->SaveProject());
  const auto context =
      core::GetNativeSaveContext(EditingSource(), files.descriptor.string());
  ASSERT_TRUE(context.ok()) << context.status();
  ASSERT_OK(core::RetireNativeSaveContext(*context, "rebound"));
  EXPECT_FALSE(manager_->BuildCurrentProject().ok());
  EXPECT_FALSE(manager_->RunCurrentProject().ok());
}

TEST_F(ProjectBuildWorkflowStateTest,
       MalformedNativeContextCannotBecomeGeneric) {
  const auto files = CreateProject("MalformedNative");
  ASSERT_OK(OpenProject(files));
  ASSERT_OK(manager_->SaveProject());
  const auto context =
      core::GetNativeSaveContext(EditingSource(), files.descriptor.string());
  ASSERT_TRUE(context.ok()) << context.status();
  {
    std::ofstream out(context->path, std::ios::binary | std::ios::trunc);
    out << "{broken-context";
    ASSERT_TRUE(out.good());
  }
  EXPECT_FALSE(manager_->BuildCurrentProject().ok());
  EXPECT_FALSE(manager_->RunCurrentProject().ok());
}

#ifdef YAZE_WITH_JSON
TEST_F(ProjectBuildWorkflowStateTest,
       BackgroundCommandsUseGuardedNormalWorkflow) {
  const auto files = CreateProject("BackgroundWorkflow");
  ASSERT_OK(OpenProject(files));
  const auto expected = ExpectedEditor();
  auto wrong = expected;
  wrong["pid"] = expected.at("pid").get<int64_t>() + 1;
  const auto before = core::ComputeSourceArtifactFileSha256(files.output);
  ASSERT_TRUE(before.ok());
  const auto rejected = Control("project.build", wrong);
  EXPECT_EQ(rejected.at("http_status"), 409);
  const auto after = core::ComputeSourceArtifactFileSha256(files.output);
  ASSERT_TRUE(after.ok());
  EXPECT_EQ(*after, *before);

  manager_->MarkCurrentProjectDirty();
  const auto saved = Control("project.save", ExpectedEditor());
  ASSERT_EQ(saved.at("status"), "ok") << saved.dump();
  EXPECT_TRUE(saved.at("saved").get<bool>());
  EXPECT_TRUE(std::filesystem::is_regular_file(files.descriptor.string() +
                                               ".native-save.json"));
  const auto queued = Control("project.build", ExpectedEditor());
  ASSERT_EQ(queued.at("status"), "ok") << queued.dump();
  EXPECT_EQ(queued.at("build_state"), "running");
  EXPECT_EQ(queued.at("state").at("workflow").at("build").at("state"),
            "running");
  const auto attempt = queued.at("state").at("build_attempt");
  EXPECT_EQ(attempt.at("state"), "running");
  EXPECT_EQ(attempt.at("session_id"), expected.at("session_id"));
  ASSERT_TRUE(WaitFor(ProjectWorkflowState::kSuccess));
  const auto completed = ControlStatus().at("state").at("build_attempt");
  EXPECT_EQ(completed.at("attempt_id"), attempt.at("attempt_id"));
  EXPECT_EQ(completed.at("state"), "success");
  EXPECT_TRUE(completed.at("run_eligible").get<bool>());
  const auto ran = Control("project.run", ExpectedEditor());
  ASSERT_EQ(ran.at("status"), "ok") << ran.dump();
  EXPECT_EQ(ran.at("run_state"), "success");
  EXPECT_EQ(ran.at("state").at("workflow").at("run").at("state"), "success");
  const auto hash = core::ComputeSourceArtifactFileSha256(files.output);
  ASSERT_TRUE(hash.ok());
  EXPECT_EQ(
      LoadedLoRomSha256(*manager_, std::filesystem::file_size(files.output)),
      *hash);
}

TEST_F(ProjectBuildWorkflowStateTest, BackgroundBuildKeepsUnsavedRomGuard) {
  const auto files = CreateProject("BackgroundDirty");
  ASSERT_OK(OpenProject(files));
  ASSERT_OK(manager_->GetCurrentRom()->WriteByte(0, 0x01));
  const auto rejected = Control("project.build", ExpectedEditor());
  EXPECT_EQ(rejected.at("http_status"), 422) << rejected.dump();
  EXPECT_EQ(rejected.at("state").at("workflow").at("build").at("state"),
            "failure");
  EXPECT_FALSE(manager_->RunCurrentProject().ok());
}

TEST_F(ProjectBuildWorkflowStateTest, BackgroundSavePersistsRomEdits) {
  const auto previous_flags = core::FeatureFlags::get();
  const absl::Cleanup restore_flags = [previous_flags] {
    core::FeatureFlags::get() = previous_flags;
  };
  const auto files = CreateProject("BackgroundRomSave");
  // This blank ROM exercises raw-buffer persistence, not asset serialization.
  project::YazeProject project;
  ASSERT_OK(project.Open(files.descriptor.string()));
  project.feature_flags.kSaveMessages = false;
  project.feature_flags.dungeon = {.kSaveObjects = false,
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
  ASSERT_OK(project.Save());
  ASSERT_OK(OpenProject(files));
  ASSERT_OK(manager_->GetCurrentRom()->WriteByte(0, 0x01));
  const auto saved = Control("project.save", ExpectedEditor());
  ASSERT_EQ(saved.at("status"), "ok") << saved.dump();
  std::ifstream persisted(files.source, std::ios::binary);
  ASSERT_TRUE(persisted.is_open());
  EXPECT_EQ(persisted.get(), 0x01);
  EXPECT_FALSE(manager_->GetCurrentRom()->dirty());
}

TEST_F(ProjectBuildWorkflowStateTest, BackgroundSaveRetainsUntitledSprite) {
  const auto files = CreateProject("BackgroundUntitled");
  ASSERT_OK(OpenProject(files));
  auto* sprite = manager_->GetCurrentEditorSet()->GetEditorAs<SpriteEditor>(
      EditorType::kSprite);
  ASSERT_NE(sprite, nullptr);
  ASSERT_OK(sprite->CreateSpriteAssetFromVanilla(0));
  manager_->MarkCurrentProjectDirty();
  const auto before = core::ComputeSourceArtifactFileSha256(files.descriptor);
  ASSERT_TRUE(before.ok());
  const auto saved = Control("project.save", ExpectedEditor());
  EXPECT_EQ(saved.at("http_status"), 422) << saved.dump();
  EXPECT_TRUE(sprite->HasPendingSpriteChanges());
  const auto after = core::ComputeSourceArtifactFileSha256(files.descriptor);
  ASSERT_TRUE(after.ok());
  EXPECT_EQ(*after, *before);
  EXPECT_FALSE(
      std::filesystem::exists(files.descriptor.string() + ".native-save.json"));
}

TEST_F(ProjectBuildWorkflowStateTest, BackgroundCancelRefusesForeignOwner) {
  const auto a = CreateProject("BackgroundOwner", true);
  const auto b = CreateProject("BackgroundViewer");
  ASSERT_OK(OpenProject(a));
  const auto owner_index = manager_->GetCurrentSessionIndex();
  const auto owner_expected = ExpectedEditor();
  ASSERT_EQ(Control("project.build", owner_expected).at("status"), "ok");
  ASSERT_OK(OpenProject(b));
  EXPECT_TRUE(ControlStatus().at("state").at("build_attempt").is_null());
  EXPECT_TRUE(
      ControlStatus().at("state").at("workflow").at("presentation_only"));
  const auto stale = Control("project.build.cancel", owner_expected);
  EXPECT_EQ(stale.at("http_status"), 409);
  const auto foreign = Control("project.build.cancel", ExpectedEditor());
  EXPECT_EQ(foreign.at("http_status"), 409);
  manager_->SwitchToSession(owner_index);
  const auto cancelled = Control("project.build.cancel", ExpectedEditor());
  ASSERT_EQ(cancelled.at("status"), "ok") << cancelled.dump();
  EXPECT_EQ(cancelled.at("build_state"), "cancelling");
  ASSERT_TRUE(WaitFor(ProjectWorkflowState::kFailure));
  EXPECT_FALSE(manager_->RunCurrentProject().ok());
}
#endif

}  // namespace
}  // namespace yaze::editor
