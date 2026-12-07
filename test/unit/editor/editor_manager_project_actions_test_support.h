#ifndef YAZE_TEST_UNIT_EDITOR_EDITOR_MANAGER_PROJECT_ACTIONS_TEST_SUPPORT_H_
#define YAZE_TEST_UNIT_EDITOR_EDITOR_MANAGER_PROJECT_ACTIONS_TEST_SUPPORT_H_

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

namespace project_actions_test_support {

// The Proposal Inbox reads the planning board when one answers on localhost.
// Keep these tests on the local queue; the board tests set their own URL.
inline void SetPlanningBoardUrl(const char* value) {
#ifdef _WIN32
  _putenv_s("YAZE_PLANNING_BOARD_URL", value);
#else
  setenv("YAZE_PLANNING_BOARD_URL", value, 1);
#endif
}
inline const bool kPlanningBoardOff = (SetPlanningBoardUrl("off"), true);

#ifdef _WIN32
inline std::string WinCopyRomCommand(const std::filesystem::path& source,
                                     const std::filesystem::path& output) {
  return "cmd /c copy /Y \"" + source.string() + "\" \"" + output.string() +
         "\" >nul";
}

inline std::string WinCaptureProjectOutputCommand(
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

inline std::filesystem::path MakeTempDir(const std::string& stem) {
  const auto nonce = static_cast<uint64_t>(
      std::chrono::high_resolution_clock::now().time_since_epoch().count());
  return std::filesystem::temp_directory_path() /
         (stem + "_" + std::to_string(nonce));
}

inline void WriteRomFile(const std::filesystem::path& path,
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

inline std::string CopyCommand(const std::filesystem::path& source,
                               const std::filesystem::path& output) {
#ifdef _WIN32
  return "cmd /c copy /Y \"" + source.string() + "\" \"" + output.string() +
         "\" >nul";
#else
  return "cp \"" + source.string() + "\" \"" + output.string() + "\"";
#endif
}

inline absl::Status SaveProjectFixture(project::YazeProject& project) {
  if (project.metadata.project_id.empty()) {
    project.metadata.project_id =
        "fixture_" + std::to_string(std::hash<std::string>{}(project.filepath));
  }
  return project.Save();
}

inline std::string ReadFile(const std::filesystem::path& path) {
  std::ifstream in(path);
  EXPECT_TRUE(in.is_open());
  return std::string((std::istreambuf_iterator<char>(in)),
                     std::istreambuf_iterator<char>());
}

inline std::string LoadedLoRomSha256(EditorManager& manager, size_t rom_size) {
  std::string bytes(rom_size, '\0');
  auto& memory = manager.emulator().snes().memory();
  for (size_t offset = 0; offset < bytes.size(); ++offset) {
    bytes[offset] = static_cast<char>(
        memory.cart_read(static_cast<uint8_t>(offset / 0x8000),
                         static_cast<uint16_t>(0x8000 | (offset & 0x7fff))));
  }
  return core::ComputeSourceArtifactSha256(bytes);
}

inline std::string ProjectFileContents(const std::string& name,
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

inline void WriteProjectFile(const std::filesystem::path& path,
                             const std::string& name,
                             const std::filesystem::path& rom_path) {
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  ASSERT_TRUE(out.is_open());
  out << ProjectFileContents(name, rom_path);
  ASSERT_TRUE(out.good());
}

inline ProjectFileEditorState MakeModifiedProjectDraft(
    ProjectFileEditor* editor, project::YazeProject* project,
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

inline bool LoadOptionsDialogFrames::ClickContinue() {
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

}  // namespace project_actions_test_support
}  // namespace yaze::editor

#endif  // YAZE_TEST_UNIT_EDITOR_EDITOR_MANAGER_PROJECT_ACTIONS_TEST_SUPPORT_H_
