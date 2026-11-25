#include <gtest/gtest.h>

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <vector>

#include "absl/cleanup/cleanup.h"

#include "app/editor/editor_manager.h"
#include "app/editor/layout/layout_coordinator.h"
#include "app/editor/layout/layout_manager.h"
#include "app/editor/layout/layout_presets.h"
#include "app/editor/system/session/project_build_workflow.h"
#include "app/editor/system/workspace/workspace_window_manager.h"
#include "core/project.h"
#include "imgui/imgui.h"
#include "imgui/imgui_internal.h"
#include "testing.h"
#include "unique_temp_path.h"
#include "util/platform_paths.h"

namespace yaze::editor {
namespace {

std::string ToLowerAscii(std::string value) {
  std::transform(
      value.begin(), value.end(), value.begin(),
      [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return value;
}

void SetOrUnsetEnvVar(const char* name,
                      const std::optional<std::string>& value) {
#ifdef _WIN32
  _putenv_s(name, value.has_value() ? value->c_str() : "");
#else
  if (value.has_value()) {
    setenv(name, value->c_str(), 1);
  } else {
    unsetenv(name);
  }
#endif
}

TEST(ProjectBuildWorkflowTest, EnvironmentExportsGenericProjectVariables) {
  const auto root = test::UniqueTempPath("yaze_project_env_vars_test", "");
  std::filesystem::create_directories(root / "src");
  const auto descriptor = root / "game.yaze";
  const auto source_rom = root / "base.sfc";
  const auto output_rom = root / "out.sfc";
  {
    std::ofstream rom_out(source_rom, std::ios::binary);
    rom_out << "test";
  }

  std::optional<std::string> prev_yaze_z3ed;
  if (const char* v = std::getenv("YAZE_Z3ED_BIN")) {
    prev_yaze_z3ed = v;
  }
  std::optional<std::string> prev_oos_z3ed;
  if (const char* v = std::getenv("OOS_Z3ED_BIN")) {
    prev_oos_z3ed = v;
  }
  const absl::Cleanup restore_env = [&] {
    SetOrUnsetEnvVar("YAZE_Z3ED_BIN", prev_yaze_z3ed);
    SetOrUnsetEnvVar("OOS_Z3ED_BIN", prev_oos_z3ed);
  };

  const std::string fake_z3ed = (root / "z3ed").string();
  SetOrUnsetEnvVar("YAZE_Z3ED_BIN", fake_z3ed);
  SetOrUnsetEnvVar("OOS_Z3ED_BIN", std::nullopt);

  project::YazeProject project;
  project.name = "Sample Project";
  project.filepath = descriptor.string();
  project.rom_filename = source_rom.string();
  project.build_target = output_rom.string();
  project.code_folder = (root / "src").string();
  ASSERT_OK(project.Save());

  const auto env = BuildProjectCommandEnvironment(project, source_rom.string(),
                                                  output_rom.string());
  ASSERT_TRUE(env.ok()) << env.status();

  const auto expected_root = std::filesystem::absolute(root).lexically_normal();
  EXPECT_EQ(env->at("YAZE_PROJECT_DIR"), expected_root.string());
  EXPECT_EQ(env->at("YAZE_PROJECT_FILE"),
            (expected_root / "game.yaze").string());
  EXPECT_EQ(env->at("YAZE_PROJECT_ROM"), (expected_root / "base.sfc").string());
  EXPECT_EQ(env->at("YAZE_PROJECT_OUTPUT"),
            std::filesystem::absolute(output_rom).lexically_normal().string());
  EXPECT_EQ(env->at("YAZE_PROJECT_CODE_FOLDER"),
            (expected_root / "src").string());
  ASSERT_FALSE(env->contains("YAZE_Z3ED_BIN"))
      << "child process inherits caller's YAZE_Z3ED_BIN unchanged";
  ASSERT_TRUE(env->contains("OOS_Z3ED_BIN"));
  EXPECT_EQ(env->at("OOS_Z3ED_BIN"), fake_z3ed);

  SetOrUnsetEnvVar("YAZE_Z3ED_BIN", std::nullopt);
  SetOrUnsetEnvVar("OOS_Z3ED_BIN", fake_z3ed);
  const auto compat_env = BuildProjectCommandEnvironment(
      project, source_rom.string(), output_rom.string());
  ASSERT_TRUE(compat_env.ok()) << compat_env.status();
  ASSERT_TRUE(compat_env->contains("YAZE_Z3ED_BIN"));
  EXPECT_EQ(compat_env->at("YAZE_Z3ED_BIN"), fake_z3ed);
  EXPECT_FALSE(compat_env->contains("OOS_Z3ED_BIN"));

  SetOrUnsetEnvVar("YAZE_Z3ED_BIN", std::nullopt);
  SetOrUnsetEnvVar("OOS_Z3ED_BIN", std::nullopt);
  const auto fallback_env = BuildProjectCommandEnvironment(
      project, source_rom.string(), output_rom.string());
  ASSERT_TRUE(fallback_env.ok()) << fallback_env.status();
  const auto executable = util::PlatformPaths::GetExecutablePath();
  ASSERT_TRUE(executable.ok()) << executable.status();
  const std::string companion = FindCompanionZ3edPath(*executable);
  if (companion.empty()) {
    EXPECT_FALSE(fallback_env->contains("YAZE_Z3ED_BIN"));
    EXPECT_FALSE(fallback_env->contains("OOS_Z3ED_BIN"));
  } else {
    ASSERT_TRUE(fallback_env->contains("YAZE_Z3ED_BIN"));
    ASSERT_TRUE(fallback_env->contains("OOS_Z3ED_BIN"));
    EXPECT_EQ(fallback_env->at("YAZE_Z3ED_BIN"), companion);
    EXPECT_EQ(fallback_env->at("OOS_Z3ED_BIN"), companion);
  }

  std::error_code ec;
  std::filesystem::remove_all(root, ec);
}

TEST(ProjectBuildWorkflowTest, EmulatorLauncherPresetsAreGenericAndPortable) {
  const auto& presets = GetEmulatorLauncherPresets();
  ASSERT_GE(presets.size(), 6u);

  const std::vector<std::string> forbidden_tokens = {
      "oracle",  "lyra",    "loomi",       "kalyxo", "eon_abyss",
      "scawful", "/users/", "c:\\users\\", "/home/"};

  bool saw_builtin = false;
  bool saw_mesen = false;
  bool saw_bsnes = false;
  bool saw_snes9x = false;
  bool saw_retroarch = false;
  bool saw_custom = false;

  for (const auto& preset : presets) {
    const std::string combined =
        ToLowerAscii(preset.id + " " + preset.label + " " +
                     preset.command_template + " " + preset.description);
    for (const auto& token : forbidden_tokens) {
      EXPECT_EQ(combined.find(token), std::string::npos)
          << "Unexpected token '" << token << "' in preset '" << preset.id
          << "'";
    }

    switch (preset.kind) {
      case EmulatorLauncherPresetKind::kBuiltIn:
        saw_builtin = true;
        EXPECT_TRUE(preset.command_template.empty());
        EXPECT_EQ(MatchEmulatorLauncherPreset(""),
                  EmulatorLauncherPresetKind::kBuiltIn);
        EXPECT_EQ(ApplyEmulatorLauncherPreset(preset.kind, "snes9x foo.sfc"),
                  "");
        break;
      case EmulatorLauncherPresetKind::kMesenCli:
        saw_mesen = true;
        EXPECT_EQ(preset.command_template, "mesen \"$YAZE_PROJECT_OUTPUT\"");
        EXPECT_EQ(MatchEmulatorLauncherPreset(preset.command_template),
                  EmulatorLauncherPresetKind::kMesenCli);
        break;
      case EmulatorLauncherPresetKind::kBsnesCli:
        saw_bsnes = true;
        EXPECT_EQ(preset.command_template, "bsnes \"$YAZE_PROJECT_OUTPUT\"");
        EXPECT_EQ(MatchEmulatorLauncherPreset(preset.command_template),
                  EmulatorLauncherPresetKind::kBsnesCli);
        break;
      case EmulatorLauncherPresetKind::kSnes9xCli:
        saw_snes9x = true;
        EXPECT_EQ(preset.command_template, "snes9x \"$YAZE_PROJECT_OUTPUT\"");
        EXPECT_EQ(MatchEmulatorLauncherPreset(preset.command_template),
                  EmulatorLauncherPresetKind::kSnes9xCli);
        break;
      case EmulatorLauncherPresetKind::kRetroArchLibretro:
        saw_retroarch = true;
        EXPECT_NE(preset.command_template.find("retroarch"), std::string::npos);
        EXPECT_NE(preset.command_template.find("$YAZE_PROJECT_OUTPUT"),
                  std::string::npos);
        EXPECT_EQ(MatchEmulatorLauncherPreset(preset.command_template),
                  EmulatorLauncherPresetKind::kRetroArchLibretro);
        break;
      case EmulatorLauncherPresetKind::kCustom:
        saw_custom = true;
        EXPECT_EQ(ApplyEmulatorLauncherPreset(preset.kind,
                                              "custom \"$YAZE_PROJECT_ROM\""),
                  "custom \"$YAZE_PROJECT_ROM\"");
        break;
    }
  }

  EXPECT_TRUE(saw_builtin);
  EXPECT_TRUE(saw_mesen);
  EXPECT_TRUE(saw_bsnes);
  EXPECT_TRUE(saw_snes9x);
  EXPECT_TRUE(saw_retroarch);
  EXPECT_TRUE(saw_custom);
  EXPECT_EQ(MatchEmulatorLauncherPreset("ares \"$YAZE_PROJECT_OUTPUT\""),
            EmulatorLauncherPresetKind::kCustom);
}

TEST(LayoutPresetsTest,
     CrossEditorPresetFiltersDockedPanelsByCategoryAndRestoresCustomLayouts) {
  ImGuiContext* ctx = ImGui::CreateContext();
  ASSERT_NE(ctx, nullptr);
  ImGui::SetCurrentContext(ctx);
  ImGuiIO& io = ImGui::GetIO();
  io.DisplaySize = ImVec2(1920.0f, 1080.0f);
  io.DeltaTime = 1.0f / 60.0f;
  io.ConfigFlags |= ImGuiConfigFlags_DockingEnable;
  io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
  ImGui::NewFrame();

  WorkspaceWindowManager window_manager;
  window_manager.RegisterSession(0);
  window_manager.SetActiveSession(0);

  bool gfx_browser = false;
  bool gfx_pixel = false;
  bool gfx_palette = false;
  bool gfx_usage = false;
  bool gfx_workbench = false;
  bool ow_canvas = true;

  auto reg = [&](const char* id, const char* name, const char* category,
                 bool* flag) {
    WindowDescriptor d;
    d.card_id = id;
    d.display_name = name;
    d.category = category;
    d.visibility_flag = flag;
    window_manager.RegisterWindow(0, d);
  };
  reg(LayoutPresets::Panels::kGraphicsSheetBrowser, "Sheet Browser", "Graphics",
      &gfx_browser);
  reg(LayoutPresets::Panels::kGraphicsSheetEditor, "Pixel Editor", "Graphics",
      &gfx_pixel);
  reg(LayoutPresets::Panels::kGraphicsPaletteControls, "Palette Controls",
      "Graphics", &gfx_palette);
  reg(LayoutPresets::Panels::kGraphicsUsagePreview, "Usage Preview", "Graphics",
      &gfx_usage);
  reg(LayoutPresets::Panels::kGraphicsWorkbench, "Graphics Workbench",
      "Graphics", &gfx_workbench);
  reg(LayoutPresets::Panels::kOverworldCanvas, "Overworld Canvas", "Overworld",
      &ow_canvas);

  LayoutManager layout_manager;
  layout_manager.SetWindowManager(&window_manager);
  const std::string project_key =
      test::UniqueTempPath("layout-preset-custom-roundtrip", "")
          .filename()
          .string();
  layout_manager.SetProjectLayoutKey(project_key);

  const ImGuiID dock_id = 0x51515151u;
  ImGui::DockBuilderAddNode(dock_id, ImGuiDockNodeFlags_DockSpace);
  ImGui::DockBuilderSetNodeSize(dock_id, ImVec2(1600.0f, 900.0f));
  ImGui::DockBuilderFinish(dock_id);

  LayoutCoordinator coordinator;
  coordinator.Initialize(
      {.layout_manager = &layout_manager, .window_manager = &window_manager});

  window_manager.SetActiveCategory("Graphics");
  coordinator.ApplyLayoutPreset("Desktop Studio", 0);
  EXPECT_TRUE(gfx_browser);
  EXPECT_TRUE(gfx_pixel);
  EXPECT_TRUE(gfx_palette);
  EXPECT_TRUE(gfx_usage);
  EXPECT_FALSE(gfx_workbench);
  EXPECT_FALSE(ow_canvas);

  layout_manager.RebuildLayout(EditorType::kGraphics, dock_id);
  EXPECT_TRUE(gfx_browser);
  EXPECT_TRUE(gfx_pixel);
  EXPECT_TRUE(gfx_palette);
  EXPECT_TRUE(gfx_usage);
  EXPECT_FALSE(gfx_workbench);

  layout_manager.SaveCurrentLayout("My Studio Layout");
  EXPECT_TRUE(layout_manager.HasLayout("My Studio Layout"));

  coordinator.ApplyLayoutPreset("Art & Pixel Focus", 0);
  layout_manager.RebuildLayout(EditorType::kGraphics, dock_id);
  EXPECT_TRUE(gfx_workbench);
  EXPECT_FALSE(gfx_browser);
  EXPECT_FALSE(gfx_pixel);

  LayoutManager reloaded;
  reloaded.SetWindowManager(&window_manager);
  reloaded.SetProjectLayoutKey(project_key);
  EXPECT_TRUE(reloaded.HasLayout("My Studio Layout"));
  reloaded.LoadLayout("My Studio Layout");
  EXPECT_TRUE(gfx_browser);
  EXPECT_TRUE(gfx_pixel);
  EXPECT_FALSE(gfx_workbench);
  EXPECT_TRUE(reloaded.DeleteLayout("My Studio Layout"));
  EXPECT_FALSE(reloaded.HasLayout("My Studio Layout"));

  ImGui::DockBuilderRemoveNode(dock_id);
  ImGui::EndFrame();
  ImGui::DestroyContext(ctx);
}

}  // namespace
}  // namespace yaze::editor
