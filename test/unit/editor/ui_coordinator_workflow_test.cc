#include "app/editor/editor_manager.h"
#include "app/gfx/backend/null_renderer.h"
#include "editor_test_support.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <string>
#include <vector>

#include "imgui/imgui.h"

namespace yaze::editor {
namespace {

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

struct ScopedFileCleanup {
  std::filesystem::path path;
  ~ScopedFileCleanup() {
    std::error_code ec;
    std::filesystem::remove(path, ec);
  }
};

std::filesystem::path MakeTempFilePath(const std::string& basename) {
  const auto nonce = static_cast<uint64_t>(
      std::chrono::high_resolution_clock::now().time_since_epoch().count());
  return std::filesystem::temp_directory_path() /
         (basename + "_" + std::to_string(nonce));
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

TEST(UICoordinatorWorkflowTest, RegistersProjectBuildAndRunCommands) {
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  const std::filesystem::path rom_path =
      MakeTempFilePath("yaze_ui_workflow_test.sfc");
  ScopedFileCleanup cleanup{rom_path};
  WriteRomFile(rom_path);
  ASSERT_TRUE(manager->OpenRomOrProject(rom_path.string()).ok());

  auto* project = manager->GetCurrentProject();
  ASSERT_NE(project, nullptr);
  project->name = "WorkflowProject";
  project->filepath =
      (rom_path.parent_path() / "workflow_project.yaze").string();

  ASSERT_NE(manager->ui_coordinator(), nullptr);
  manager->ui_coordinator()->InitializeCommandPalette(
      manager->GetCurrentSessionId());

  const auto commands =
      manager->ui_coordinator()->command_palette()->GetAllCommands();
  const auto has_command = [&](const std::string& name) {
    return std::any_of(
        commands.begin(), commands.end(),
        [&](const CommandEntry& entry) { return entry.name == name; });
  };

  EXPECT_TRUE(has_command("Build & Run: Build Project"));
  EXPECT_TRUE(has_command("Build & Run: Run Project Output"));
  EXPECT_TRUE(has_command("Build & Run: Workflow Output"));
}

TEST(UICoordinatorWorkflowTest, WorkspaceCommandsUseLiveAvailability) {
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  auto* ui = manager->ui_coordinator();
  ASSERT_NE(ui, nullptr);

  bool main_available = false;
  int reveal_count = 0;
  ui->SetMainWorkspaceActions([&]() { return main_available; },
                              [&]() { ++reveal_count; });

  auto find_workspace_command = [ui, &manager](const std::string& name) {
    ui->InitializeCommandPalette(manager->GetCurrentSessionId());
    const auto commands = ui->command_palette()->GetVisibleCommands();
    const auto match = std::find_if(
        commands.begin(), commands.end(),
        [&name](const CommandEntry& command) { return command.name == name; });
    return match == commands.end() ? std::function<void()>{} : match->callback;
  };
  EXPECT_FALSE(find_workspace_command("Show Current Dungeon Room"));
  EXPECT_FALSE(find_workspace_command("Show Dungeon Proposal Preview"));
  EXPECT_FALSE(find_workspace_command("Show Main Workspace"));
  EXPECT_TRUE(find_workspace_command("Window Finder"));
  EXPECT_TRUE(find_workspace_command("Toggle Activity Bar"));
  EXPECT_TRUE(find_workspace_command("Toggle Side Panel"));

  main_available = true;
  auto reveal = find_workspace_command("Show Main Workspace");
  ASSERT_TRUE(reveal);
  reveal();
  EXPECT_EQ(reveal_count, 1);

  main_available = false;
  reveal();
  EXPECT_EQ(reveal_count, 1);
}

}  // namespace
}  // namespace yaze::editor
