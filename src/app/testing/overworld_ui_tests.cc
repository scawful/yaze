#include "app/testing/overworld_ui_tests.h"

#if defined(YAZE_ENABLE_IMGUI_TEST_ENGINE) && YAZE_ENABLE_IMGUI_TEST_ENGINE

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "absl/status/status.h"
#include "app/application.h"
#include "app/editor/dungeon/dungeon_editor_v2.h"
#include "app/editor/dungeon/dungeon_project_labels.h"
#include "app/editor/dungeon/dungeon_room_edit.h"
#include "app/editor/editor_manager.h"
#include "app/editor/overworld/overworld_editor.h"
#include "app/editor/overworld/ui/ui_constants.h"
#include "app/editor/registry/content_registry.h"
#include "app/editor/system/session/project_workflow_status.h"
#include "app/gui/automation/widget_id_registry.h"
#include "app/service/screenshot_utils.h"
#include "core/build_run_acceptance_admission.h"
#include "core/gfx_sheet_policy_adapter.h"
#include "core/gfx_sheet_source.h"
#include "core/proposal_workspace.h"
#include "core/source_artifact_publisher.h"
#include "imgui.h"
#include "imgui_internal.h"
#include "nlohmann/json.hpp"
#include "rom/page_tile16_admission.h"
#include "rom/rom.h"
#include "zelda3/game_data.h"
#include "zelda3/overworld/overworld.h"
#include "zelda3/overworld/tile16_usage_index.h"
#include "zelda3/resource_labels.h"
#if __has_include("imgui_test_engine/imgui_te_context.h")
#include "imgui_test_engine/imgui_te_context.h"
#elif __has_include("imgui_te_context.h")
#include "imgui_te_context.h"
#else
#error "ImGui Test Engine context header not found"
#endif

#if __has_include("imgui_test_engine/imgui_te_engine.h")
#include "imgui_test_engine/imgui_te_engine.h"
#elif __has_include("imgui_te_engine.h")
#include "imgui_te_engine.h"
#else
#error "ImGui Test Engine engine header not found"
#endif

namespace yaze::test {

namespace {

void EnsureTile16PanelOpenAndFocused(ImGuiTestContext* ctx) {
  ctx->SetRef("Tile16 Editor");
  if (ctx->GetWindowByRef("") == nullptr) {
    ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_T);
    ctx->Yield(4);
  }

  ctx->SetRef("Tile16 Editor");
  IM_CHECK(ctx->GetWindowByRef("") != nullptr);
  ctx->WindowFocus("");
  ctx->Yield(2);
}

void ExpectActiveQuadrant(ImGuiTestContext* ctx, const char* label) {
  const std::string pattern = std::string("**/Active ") + label + ":*";
  IM_CHECK(ctx->ItemExists(pattern.c_str()));
}

void ExpectBrushPalette(ImGuiTestContext* ctx, int palette) {
  const std::string pattern =
      std::string("**/*Brush Palette: ") + std::to_string(palette) + "*";
  IM_CHECK(ctx->ItemExists(pattern.c_str()));
}

}  // namespace

// ============================================================================
// Test: Keyboard shortcut mode switching
//
// The overworld editor uses number keys (1, 2) and letter keys (B, F)
// to switch between Mouse, Draw Tile, and Fill Tile modes. These shortcuts
// are handled in OverworldEditor::HandleKeyboardShortcuts() and delegate
// to TilePaintingManager for B/F.
//
// These tests verify that pressing each shortcut key doesn't crash the
// application. Actual mode state verification would require accessing
// the OverworldEditor's internal state, which we defer to unit tests.
// ============================================================================

static void RegisterKeyboardShortcutTests(ImGuiTestEngine* engine) {
  // Test: Key '1' (Mouse mode) doesn't crash
  {
    ImGuiTest* test =
        IM_REGISTER_TEST(engine, "overworld_keys", "mouse_mode_key_1");
    test->TestFunc = [](ImGuiTestContext* ctx) {
      ctx->KeyPress(ImGuiKey_1);
      ctx->Yield(3);
    };
  }

  // Test: Key '2' (Draw Tile mode) doesn't crash
  {
    ImGuiTest* test =
        IM_REGISTER_TEST(engine, "overworld_keys", "draw_mode_key_2");
    test->TestFunc = [](ImGuiTestContext* ctx) {
      ctx->KeyPress(ImGuiKey_2);
      ctx->Yield(3);
      // Restore mouse mode
      ctx->KeyPress(ImGuiKey_1);
      ctx->Yield(1);
    };
  }

  // Test: Key 'B' (Brush toggle) doesn't crash
  {
    ImGuiTest* test =
        IM_REGISTER_TEST(engine, "overworld_keys", "brush_toggle_key_b");
    test->TestFunc = [](ImGuiTestContext* ctx) {
      ctx->KeyPress(ImGuiKey_B);
      ctx->Yield(3);
      // Toggle back
      ctx->KeyPress(ImGuiKey_B);
      ctx->Yield(1);
    };
  }

  // Test: Key 'F' (Fill tool) doesn't crash
  {
    ImGuiTest* test =
        IM_REGISTER_TEST(engine, "overworld_keys", "fill_tool_key_f");
    test->TestFunc = [](ImGuiTestContext* ctx) {
      ctx->KeyPress(ImGuiKey_F);
      ctx->Yield(3);
      // Toggle back
      ctx->KeyPress(ImGuiKey_F);
      ctx->Yield(1);
    };
  }

  // Test: Key 'I' (Eyedropper / pick tile16) doesn't crash
  {
    ImGuiTest* test =
        IM_REGISTER_TEST(engine, "overworld_keys", "eyedropper_key_i");
    test->TestFunc = [](ImGuiTestContext* ctx) {
      ctx->KeyPress(ImGuiKey_I);
      ctx->Yield(3);
    };
  }

  // Test: Ctrl+L (Lock map toggle) doesn't crash
  {
    ImGuiTest* test =
        IM_REGISTER_TEST(engine, "overworld_keys", "lock_toggle_ctrl_l");
    test->TestFunc = [](ImGuiTestContext* ctx) {
      ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_L);
      ctx->Yield(3);
      // Toggle back
      ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_L);
      ctx->Yield(1);
    };
  }

  // Test: F11 (Fullscreen toggle) doesn't crash
  {
    ImGuiTest* test =
        IM_REGISTER_TEST(engine, "overworld_keys", "fullscreen_toggle_f11");
    test->TestFunc = [](ImGuiTestContext* ctx) {
      ctx->KeyPress(ImGuiKey_F11);
      ctx->Yield(3);
      // Toggle back
      ctx->KeyPress(ImGuiKey_F11);
      ctx->Yield(1);
    };
  }

  // Test: Ctrl+Z (Undo) doesn't crash when no undo history
  {
    ImGuiTest* test =
        IM_REGISTER_TEST(engine, "overworld_keys", "undo_no_crash");
    test->TestFunc = [](ImGuiTestContext* ctx) {
      ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_Z);
      ctx->Yield(3);
    };
  }

  // Test: Ctrl+Y (Redo) doesn't crash when no redo history
  {
    ImGuiTest* test =
        IM_REGISTER_TEST(engine, "overworld_keys", "redo_no_crash");
    test->TestFunc = [](ImGuiTestContext* ctx) {
      ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_Y);
      ctx->Yield(3);
    };
  }

  // Test: Ctrl+T (Toggle Tile16 Editor panel) doesn't crash
  {
    ImGuiTest* test =
        IM_REGISTER_TEST(engine, "overworld_keys", "tile16_editor_ctrl_t");
    test->TestFunc = [](ImGuiTestContext* ctx) {
      ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_T);
      ctx->Yield(3);
      // Toggle back
      ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_T);
      ctx->Yield(1);
    };
  }

  // Test: Keys 1..4 update tile16 quadrant focus in panel state text.
  {
    ImGuiTest* test = IM_REGISTER_TEST(engine, "overworld_keys",
                                       "tile16_quadrant_hotkeys_apply_focus");
    test->TestFunc = [](ImGuiTestContext* ctx) {
      EnsureTile16PanelOpenAndFocused(ctx);

      struct QuadrantStep {
        ImGuiKey key;
        const char* label;
      };
      const QuadrantStep steps[] = {
          {ImGuiKey_1, "TL"},
          {ImGuiKey_2, "TR"},
          {ImGuiKey_3, "BL"},
          {ImGuiKey_4, "BR"},
      };

      for (const auto& step : steps) {
        ctx->KeyPress(step.key);
        ctx->Yield(2);
        ExpectActiveQuadrant(ctx, step.label);
      }

      ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_T);
      ctx->Yield(2);
    };
  }

  // Test: Ctrl+1..8 update brush palette while preserving active quadrant.
  {
    ImGuiTest* test = IM_REGISTER_TEST(
        engine, "overworld_keys", "tile16_ctrl_numeric_hotkeys_palette_rows");
    test->TestFunc = [](ImGuiTestContext* ctx) {
      EnsureTile16PanelOpenAndFocused(ctx);

      ctx->KeyPress(ImGuiKey_4);
      ctx->Yield(2);
      ExpectActiveQuadrant(ctx, "BR");

      for (int palette = 0; palette < 8; ++palette) {
        const ImGuiKey number_key = static_cast<ImGuiKey>(ImGuiKey_1 + palette);
        ctx->KeyPress(ImGuiMod_Ctrl | number_key);
        ctx->Yield(2);
        ExpectBrushPalette(ctx, palette);
        ExpectActiveQuadrant(ctx, "BR");
      }

      ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_T);
      ctx->Yield(2);
    };
  }
}

// ============================================================================
// Test: Entity editing mode shortcuts (3-8 keys)
//
// Keys 3-8 activate different entity editing modes:
//   3 = Entrances, 4 = Exits, 5 = Items,
//   6 = Sprites, 7 = Transports, 8 = Music
// ============================================================================

static void RegisterEntityModeTests(ImGuiTestEngine* engine) {
  // Test: Entity mode keys (3-8) don't crash
  {
    ImGuiTest* test =
        IM_REGISTER_TEST(engine, "overworld_entity", "mode_keys_3_to_8");
    test->TestFunc = [](ImGuiTestContext* ctx) {
      // Cycle through all entity modes
      ctx->KeyPress(ImGuiKey_3);  // Entrances
      ctx->Yield(2);
      ctx->KeyPress(ImGuiKey_4);  // Exits
      ctx->Yield(2);
      ctx->KeyPress(ImGuiKey_5);  // Items
      ctx->Yield(2);
      ctx->KeyPress(ImGuiKey_6);  // Sprites
      ctx->Yield(2);
      ctx->KeyPress(ImGuiKey_7);  // Transports
      ctx->Yield(2);
      ctx->KeyPress(ImGuiKey_8);  // Music
      ctx->Yield(2);
      // Return to mouse mode
      ctx->KeyPress(ImGuiKey_1);
      ctx->Yield(1);
    };
  }
}

// ============================================================================
// Test: Mode switching round-trips
//
// Verifies that cycling through all editing modes and returning to Mouse
// mode doesn't leave the editor in a broken state.
// ============================================================================

static void RegisterModeRoundTripTests(ImGuiTestEngine* engine) {
  // Test: Full mode cycle (Mouse -> Draw -> Fill -> Mouse) is stable
  {
    ImGuiTest* test =
        IM_REGISTER_TEST(engine, "overworld_modes", "full_mode_cycle");
    test->TestFunc = [](ImGuiTestContext* ctx) {
      // Start in mouse mode
      ctx->KeyPress(ImGuiKey_1);
      ctx->Yield(2);

      // Switch to draw tile
      ctx->KeyPress(ImGuiKey_2);
      ctx->Yield(2);

      // Switch to fill via F
      ctx->KeyPress(ImGuiKey_F);
      ctx->Yield(2);

      // Toggle brush via B (should go to draw tile)
      ctx->KeyPress(ImGuiKey_B);
      ctx->Yield(2);

      // Toggle brush again (should go back to mouse)
      ctx->KeyPress(ImGuiKey_B);
      ctx->Yield(2);

      // Back to mouse mode explicitly
      ctx->KeyPress(ImGuiKey_1);
      ctx->Yield(3);
    };
  }

  // Test: Rapid mode switching doesn't crash
  {
    ImGuiTest* test =
        IM_REGISTER_TEST(engine, "overworld_modes", "rapid_mode_switch");
    test->TestFunc = [](ImGuiTestContext* ctx) {
      for (int i = 0; i < 10; ++i) {
        ctx->KeyPress(ImGuiKey_B);
        ctx->Yield(1);
      }
      // Settle back to mouse
      ctx->KeyPress(ImGuiKey_1);
      ctx->Yield(3);
    };
  }
}

// ============================================================================
// Test: Canvas navigation smoke tests
//
// These exercise CanvasNavigationManager methods indirectly through the
// keyboard shortcuts and UI interactions. The actual methods tested:
//   - HandleOverworldPan (via middle-click drag simulation)
//   - HandleOverworldZoom (via the zoom step mechanism)
//   - ResetOverworldView (not directly bound to a key, but used internally)
//
// Note: Mouse-based pan/zoom requires pixel-precise ImGui interaction that
// the test engine handles through its coroutine system.
// ============================================================================

static void RegisterCanvasNavigationTests(ImGuiTestEngine* engine) {
  // Test: Multiple frames of rendering without interaction is stable
  {
    ImGuiTest* test =
        IM_REGISTER_TEST(engine, "overworld_canvas", "idle_frames_stable");
    test->TestFunc = [](ImGuiTestContext* ctx) {
      // Just yield several frames to verify the overworld editor
      // renders stably without any interaction
      ctx->Yield(10);
    };
  }
}

// ============================================================================
// Test: World combo selector smoke tests
//
// The toolbar has a world selector combo (Light World, Dark World, Special).
// These tests verify the combo exists but don't change world since that
// triggers heavy map reloading that depends on ROM state.
// ============================================================================

static void RegisterWorldSelectorTests(ImGuiTestEngine* engine) {
  // Test: Overworld editor remains stable after multiple frame yields
  {
    ImGuiTest* test =
        IM_REGISTER_TEST(engine, "overworld_toolbar", "toolbar_renders_stable");
    test->TestFunc = [](ImGuiTestContext* ctx) {
      // Render several frames to verify toolbar doesn't crash
      ctx->Yield(5);
      // The toolbar "CanvasToolbar" table renders every frame when
      // ROM is loaded and overworld is initialized
    };
  }
}

// This test writes only an explicitly named disposable project and its terrain
// sidecar. It is absent from ordinary UI runs unless the exact project path is
// supplied at process startup, and still refuses an unmarked/wrong project.
static void RegisterLyraTerrainAcceptanceTest(ImGuiTestEngine* engine) {
  const char* requested = std::getenv("YAZE_LYRA_TERRAIN_ACCEPTANCE_PROJECT");
  if (!requested || !*requested ||
      std::getenv("YAZE_LYRA_TERRAIN_REOPEN_PROJECT"))
    return;
  ImGuiTestEngine_GetIO(engine).ConfigLogToTTY = true;
  ImGuiTest* test = IM_REGISTER_TEST(engine, "lyra_terrain",
                                     "cross_map_stroke_undo_redo_project_save");
  test->TestFunc = [](ImGuiTestContext* ctx) {
    namespace fs = std::filesystem;
    const char* requested = std::getenv("YAZE_LYRA_TERRAIN_ACCEPTANCE_PROJECT");
    IM_CHECK(requested && *requested);
    IM_CHECK(fs::path(requested).is_absolute());
    std::error_code ec;
    const auto expected_project = fs::canonical(requested, ec);
    IM_CHECK(!ec);

    editor::EditorManager* manager = nullptr;
    project::YazeProject* current_project = nullptr;
    for (int frame = 0; frame < 200; ++frame) {
      auto* controller = Application::Instance().GetController();
      manager = controller ? controller->editor_manager() : nullptr;
      current_project = manager ? manager->GetCurrentProject() : nullptr;
      if (current_project && current_project->project_opened() &&
          fs::weakly_canonical(current_project->filepath, ec) ==
              expected_project &&
          !ec)
        break;
      ctx->Yield(1);
    }
    IM_CHECK(manager && current_project && current_project->project_opened());
    IM_CHECK(fs::canonical(current_project->filepath, ec) == expected_project &&
             !ec);
    IM_CHECK(current_project->name.find("[Lyra canvas acceptance]") !=
             std::string::npos);
    const auto project_directory = expected_project.parent_path();
    const auto rom_path = fs::canonical(
        current_project->GetAbsolutePath(current_project->rom_filename), ec);
    IM_CHECK(!ec && rom_path.parent_path() == project_directory);
    IM_CHECK(rom_path.filename() == "main-with-d3.sfc");
    auto* rom = manager->GetCurrentRom();
    IM_CHECK(rom && rom->is_loaded() && !rom->dirty());
    IM_CHECK(fs::canonical(rom->filename(), ec) == rom_path && !ec);
    const auto rom_before = rom->vector();
    const auto read_file =
        [](const fs::path& path) -> std::optional<std::string> {
      std::ifstream file(path, std::ios::binary);
      if (!file)
        return std::nullopt;
      std::string bytes{std::istreambuf_iterator<char>(file), {}};
      return file.bad() ? std::nullopt
                        : std::optional<std::string>(std::move(bytes));
    };
    const auto rom_disk_before = read_file(rom_path);
    IM_CHECK(rom_disk_before.has_value());
    if (!current_project->lyra_terrain_file.empty()) {
      const auto source = fs::canonical(
          current_project->GetAbsolutePath(current_project->lyra_terrain_file),
          ec);
      IM_CHECK(!ec && source.parent_path() == project_directory);
    }

    manager->OpenEditorAndPanelsFromFlags(
        "Overworld", "overworld.canvas,overworld.tile16_selector");
    auto& widgets = gui::WidgetIdRegistry::Instance();
    editor::OverworldEditor* overworld = nullptr;
    for (int frame = 0; frame < 200; ++frame) {
      auto* editors = manager->GetCurrentEditorSet();
      overworld = editors ? editors->GetEditorAs<editor::OverworldEditor>(
                                editor::EditorType::kOverworld)
                          : nullptr;
      if (overworld && overworld->overworld().is_loaded() &&
          overworld->lyra_canvas_.loaded() &&
          widgets.GetWidgetId("OverworldToolbar/world:2") != 0 &&
          widgets.GetWidgetId("OwBlocksetSelector/button:Lookup") != 0 &&
          ctx->ItemExists("**/OwMap"))
        break;
      ctx->Yield(1);
    }
    IM_CHECK(overworld && overworld->overworld().is_loaded());
    if (!overworld->lyra_canvas_status_.ok()) {
      IM_ERRORF("Native Loom binding failed: %s",
                overworld->lyra_canvas_status_.ToString().c_str());
      return;
    }
    IM_CHECK(overworld->lyra_canvas_.loaded());
    // Project autoload must land on Lyra inside the normal Special World.
    // Check before the test changes the world, selection, or viewport.
    IM_CHECK_EQ(overworld->current_world_id(), 2);
    IM_CHECK_EQ(overworld->current_map_id(), 0xA0);
    IM_CHECK_EQ(overworld->DisplayedMapCount(), 192);
    IM_CHECK(!overworld->IsProjectTerrainMap(0x80));
    IM_CHECK(overworld->IsProjectTerrainMap(0xA0));
    IM_CHECK(overworld->IsProjectTerrainMap(0xBF));
    const auto* document = overworld->lyra_canvas_.document();
    IM_CHECK(document != nullptr && !document->dirty());
    const auto source_path = fs::weakly_canonical(
        current_project->GetAbsolutePath(current_project->lyra_terrain_file),
        ec);
    IM_CHECK(!ec && source_path.parent_path() == project_directory);
    IM_CHECK(source_path.extension() == ".json");

    const auto world =
        ctx->ItemInfo(widgets.GetWidgetId("OverworldToolbar/world:2"));
    IM_CHECK(world.ID != 0 && world.Window != nullptr);
    ctx->SetRef(world.Window);
    ctx->WindowFocus("");
    ctx->ItemClick(world.ID);
    ctx->Yield(2);
    IM_CHECK_EQ(overworld->current_world_id(), 2);

    // Only the viewport setup is programmatic. Brush selection, the stroke,
    // and undo/redo use the ordinary editor controls. Lyra's first document
    // row is world Tile16 row 128 (map A0), below the existing SW maps.
    constexpr int kX = 4;
    constexpr int kStartY = 30;
    constexpr int kLyraWorldY = 128;
    auto& canvas = overworld->ow_map_canvas();
    canvas.set_global_scale(0.25f);
    overworld->LocateOverworldTile(0xA0, kX, kLyraWorldY + 48);
    ctx->Yield(3);
    auto terrain = ctx->ItemInfo("**/OwMap");
    IM_CHECK(terrain.ID != 0 && terrain.Window != nullptr);
    const auto cell_position = [&](int y) {
      const auto origin = canvas.zero_point();
      const auto scrolling = canvas.scrolling();
      const float cell_pixels = 16.0f * canvas.global_scale();
      return ImVec2(
          origin.x + scrolling.x + (kX + 0.5f) * cell_pixels,
          origin.y + scrolling.y + (kLyraWorldY + y + 0.5f) * cell_pixels);
    };
    const bool reaches_b0 = terrain.RectClipped.Contains(cell_position(65));
    const int end_y = reaches_b0 ? 65 : 33;
    IM_CHECK(terrain.RectClipped.Contains(cell_position(kStartY)));
    IM_CHECK(terrain.RectClipped.Contains(cell_position(end_y)));

    // The normal Tile16 selector's lookup popup chooses the brush through
    // RequestTile16Selection; it must use the Loom atlas for map A0.
    std::array<bool, 8> used{};
    for (const int y : {31, 32, end_y}) {
      const auto tile = document->tile(kX, y);
      IM_CHECK(tile.ok());
      if (*tile < used.size())
        used[*tile] = true;
    }
    const int old_brush = overworld->current_tile16_id();
    if (old_brush >= 0 && old_brush < static_cast<int>(used.size()))
      used[old_brush] = true;
    int brush = 0;
    while (brush < static_cast<int>(used.size()) && used[brush])
      ++brush;
    IM_CHECK(brush < 8 &&
             brush < static_cast<int>(document->profile().tile_count));
    // Startup toasts overlap the selector's top-right lookup control. Their
    // TTL uses steady_clock and pauses on hover, so simulated SleepNoSkip
    // time cannot expire them. Let the real UI age them without dismissing
    // notifications or bypassing the ordinary selector interaction.
    auto* toasts = manager->toast_manager();
    IM_CHECK(toasts != nullptr);
    if (toasts->pending_count() != 0) {
      // The dockspace fills the viewport, so there may be no window-free
      // point. This validated canvas cell is away from the toast stack.
      ctx->MouseSetViewport(terrain.Window);
      ctx->MouseMoveToPos(cell_position(kStartY));
      const auto deadline =
          std::chrono::steady_clock::now() + std::chrono::seconds(15);
      while (toasts->pending_count() != 0 &&
             std::chrono::steady_clock::now() < deadline && !ctx->IsError())
        ctx->Yield(1);
      IM_CHECK_EQ(toasts->pending_count(), 0);
      ctx->Yield(2);
    }

    // Registry entries outlive their widgets by 600 frames; only an item
    // ImGui submitted recently counts as present.
    const auto visible_widget = [&](const std::string& suffix) -> ImGuiID {
      const std::string tail = "/" + suffix;
      for (const auto& path : widgets.FindWidgets("*" + suffix)) {
        const bool match =
            path == suffix ||
            (path.size() > tail.size() &&
             path.compare(path.size() - tail.size(), tail.size(), tail) == 0);
        const ImGuiID id = match ? widgets.GetWidgetId(path) : 0;
        if (id != 0 && ctx->ItemExists(id))
          return id;
      }
      return 0;
    };

    // A legacy Current area + Hide unused filter must not hide project
    // terrain tiles, and must return unchanged on the next legacy map. Only
    // native grid clicks prove which tile a visible cell holds.
    constexpr int kLegacyMap = 0x3A;
    const bool selector_was_pinned = overworld->map_pinned();
    if (!selector_was_pinned)
      overworld->ToggleMapLock();
    manager->OpenEditorAndPanelsFromFlags("Overworld",
                                          "overworld.tile16_selector");
    ctx->Yield(3);
    const auto selector_window =
        manager->window_manager().GetWorkspaceWindowName(
            manager->GetCurrentSessionId(), "overworld.tile16_selector");
    ctx->SetRef(selector_window.c_str());
    ImGuiWindow* selector = ctx->GetWindowByRef("");
    IM_CHECK(selector != nullptr);
    ctx->WindowFocus("");
    ctx->Yield(2);
    // The grid child has no padding: cell i is drawn after the selector's
    // x offset, at column i % 8 and row i / 8 of square cells.
    const std::string grid_prefix = std::string(selector->Name) + "/";
    const auto tile16_grid = [&]() -> ImGuiWindow* {
      for (ImGuiWindow* window : ctx->UiContext->Windows) {
        const std::string name = window->Name;
        if (window->WasActive && name.rfind(grid_prefix, 0) == 0 &&
            name.find("/##Tile16Grid") != std::string::npos)
          return window;
      }
      return nullptr;
    };
    constexpr int kColumns = editor::kTile16SelectorColumns;
    float cell = 0.0f;
    // Returns the native selection after clicking a visible cell, else -1.
    const auto click_cell = [&](ImGuiWindow* grid, int index) -> int {
      const ImVec2 pos(
          grid->Pos.x - grid->Scroll.x + editor::kTile16SelectorDrawOffsetX +
              (index % kColumns + 0.5f) * cell,
          grid->Pos.y - grid->Scroll.y + (index / kColumns + 0.5f) * cell);
      if (!grid->InnerClipRect.Contains(pos))
        return -1;
      const auto name = [](const ImGuiWindow* window) {
        return window != nullptr ? window->Name : "(null)";
      };
      ctx->SetRef(selector);
      const auto canvas_item =
          ctx->ItemInfo(grid->GetID("OwBlockset"), ImGuiTestOpFlags_NoError);
      const ImRect& full = canvas_item.RectFull;
      const ImRect& clipped = canvas_item.RectClipped;
      ctx->LogInfo(
          "Tile16 click map=0x%02X selected=0x%03X requested=0x%03X "
          "cell=%.2f grid=%s pos=(%.1f,%.1f) scroll=(%.1f,%.1f) "
          "target=(%.1f,%.1f) canvas_id=0x%08X canvas_window=%s "
          "full=(%.1f,%.1f)-(%.1f,%.1f) clipped=(%.1f,%.1f)-(%.1f,%.1f) "
          "in_canvas=%d hovered=%s",
          overworld->current_map_id(), overworld->current_tile16_id(), index,
          cell, name(grid), grid->Pos.x, grid->Pos.y, grid->Scroll.x,
          grid->Scroll.y, pos.x, pos.y, canvas_item.ID,
          name(canvas_item.Window), full.Min.x, full.Min.y, full.Max.x,
          full.Max.y, clipped.Min.x, clipped.Min.y, clipped.Max.x,
          clipped.Max.y, canvas_item.ID != 0 && clipped.Contains(pos),
          name(ctx->UiContext->HoveredWindow));
      ctx->MouseSetViewport(grid);
      ctx->MouseMoveToPos(pos);
      ctx->LogInfo("Tile16 click moved hovered=%s",
                   name(ctx->UiContext->HoveredWindow));
      ctx->MouseClick(ImGuiMouseButton_Left);
      // Successive probes can share a screen point; never double-click.
      ctx->SleepNoSkip(0.5f, 1.0f / 60.0f);
      ctx->LogInfo("Tile16 click requested=0x%03X selected=0x%03X hovered=%s",
                   index, overworld->current_tile16_id(),
                   name(ctx->UiContext->HoveredWindow));
      return overworld->current_tile16_id();
    };
    const auto lookup_tile = [&](int tile) -> bool {
      const ImGuiID button =
          widgets.GetWidgetId("OwBlocksetSelector/button:Lookup");
      if (button == 0)
        return false;
      ctx->ItemClick(button);
      ctx->Yield(2);
      const ImGuiID input =
          widgets.GetWidgetId("OwBlocksetSelector/input:TileID");
      if (input == 0)
        return false;
      char hex[8];
      std::snprintf(hex, sizeof(hex), "%X", tile);
      ctx->ItemInputValue(input, hex);
      ctx->Yield(3);
      return overworld->current_tile16_id() == tile;
    };
    // Project terrain grids use full ID order. Lookup centres its tile, so
    // two lookups 16 rows apart measure the cell size from the scroll delta.
    const auto check_lyra_grid = [&](int map_id) -> bool {
      overworld->JumpToMap(map_id);
      ctx->Yield(3);
      ImGuiWindow* grid = tile16_grid();
      if (overworld->current_map_id() != map_id || grid == nullptr)
        return false;
      if (cell <= 0.0f) {
        if (!lookup_tile(0x800))
          return false;
        const float top = grid->Scroll.y;
        if (!lookup_tile(0x880))
          return false;
        cell = std::round((grid->Scroll.y - top) / 16.0f);
        if (cell < 1.0f)
          return false;
      }
      // Lookup alone can select a hidden tile. Click a different ID first,
      // then the final palette cell, to prove both native hit targets exist.
      return lookup_tile(0xFFF) && click_cell(grid, 0xFF8) == 0xFF8 &&
             click_cell(grid, 0xFFF) == 0xFFF;
    };
    overworld->JumpToMap(kLegacyMap);
    ImGuiID scope_button = 0;
    for (int frame = 0; frame < 120 && scope_button == 0 && !ctx->IsError();
         ++frame) {
      ctx->Yield(1);
      if (overworld->current_map_id() == kLegacyMap)
        scope_button = visible_widget("button:tile16_usage_scope");
    }
    IM_CHECK_EQ(overworld->current_map_id(), kLegacyMap);
    IM_CHECK(scope_button != 0);
    ctx->ItemClick(scope_button);
    ctx->Yield(2);
    ImGuiWindow* scope_popup = ctx->GetWindowByRef("//$FOCUSED");
    IM_CHECK(scope_popup != nullptr &&
             (scope_popup->Flags & ImGuiWindowFlags_Popup) != 0);
    ctx->SetRef(scope_popup);
    ctx->ItemClick("Current area");
    ctx->ItemCheck("Hide unused tiles");
    IM_CHECK(ctx->ItemIsChecked("Hide unused tiles"));
    ctx->PopupCloseAll();
    ctx->Yield(3);
    const std::string legacy_scope = ctx->ItemInfo(scope_button).DebugLabel;
    IM_CHECK(legacy_scope.find('*') != std::string::npos);

    for (const int map_id : {0xA0, 0xA1})
      IM_CHECK(check_lyra_grid(map_id));

    overworld->JumpToMap(kLegacyMap);
    scope_button = 0;
    for (int frame = 0; frame < 120 && scope_button == 0 && !ctx->IsError();
         ++frame) {
      ctx->Yield(1);
      if (overworld->current_map_id() == kLegacyMap)
        scope_button = visible_widget("button:tile16_usage_scope");
    }
    IM_CHECK_EQ(overworld->current_map_id(), kLegacyMap);
    IM_CHECK(scope_button != 0);
    ctx->Yield(2);
    IM_CHECK(ctx->ItemInfo(scope_button).DebugLabel == legacy_scope);
    ctx->ItemClick(scope_button);
    ctx->Yield(2);
    scope_popup = ctx->GetWindowByRef("//$FOCUSED");
    IM_CHECK(scope_popup != nullptr &&
             (scope_popup->Flags & ImGuiWindowFlags_Popup) != 0);
    ctx->SetRef(scope_popup);
    IM_CHECK(ctx->ItemIsChecked("Current area"));
    IM_CHECK(ctx->ItemIsChecked("Hide unused tiles"));
    ctx->PopupCloseAll();
    ctx->Yield(2);

    canvas.set_global_scale(0.25f);
    overworld->LocateOverworldTile(0xA0, kX, kLyraWorldY + 48);
    ctx->Yield(3);
    if (!selector_was_pinned)
      overworld->ToggleMapLock();
    IM_CHECK_EQ(overworld->current_world_id(), 2);
    IM_CHECK_EQ(overworld->current_map_id(), 0xA0);

    const auto lookup =
        ctx->ItemInfo(widgets.GetWidgetId("OwBlocksetSelector/button:Lookup"));
    IM_CHECK(lookup.ID != 0 && lookup.Window != nullptr);
    ctx->SetRef(lookup.Window);
    ctx->WindowFocus("");
    ctx->ItemClick(lookup.ID);
    ctx->Yield(2);
    const ImGuiID tile_input =
        widgets.GetWidgetId("OwBlocksetSelector/input:TileID");
    IM_CHECK(tile_input != 0);
    // The first eight tile IDs have the same decimal and hexadecimal text.
    ctx->ItemInputValue(tile_input, std::to_string(brush).c_str());
    ctx->Yield(2);
    IM_CHECK_EQ(overworld->current_tile16_id(), brush);
    ctx->SetRef(world.Window);
    ctx->WindowFocus("");
    ImGuiID paint = widgets.GetWidgetId("OverworldToolbar/button:Paint");
    const bool tools_overflow = paint == 0 || !ctx->ItemExists(paint);
    if (tools_overflow) {
      const ImGuiID tools =
          widgets.GetWidgetId("OverworldToolbar/button:Tools");
      IM_CHECK(tools != 0);
      ctx->ItemClick(tools);
      ctx->Yield(2);
      paint = widgets.GetWidgetId("OverworldToolbar/button:Paint");
    }
    IM_CHECK(paint != 0);
    ctx->ItemClick(paint);
    if (tools_overflow)
      ctx->KeyPress(ImGuiKey_Escape);
    ctx->Yield(2);
    const auto before =
        std::make_unique<core::LyraTerrainDocument::Maps>(document->maps());
    const size_t undo_before = overworld->undo_manager().UndoStackSize();
    IM_CHECK(undo_before < overworld->undo_manager().GetMaxStackSize());

    terrain = ctx->ItemInfo("**/OwMap");
    IM_CHECK(terrain.RectClipped.Contains(cell_position(kStartY)));
    IM_CHECK(terrain.RectClipped.Contains(cell_position(end_y)));
    ctx->MouseSetViewport(terrain.Window);
    ctx->MouseMoveToPos(cell_position(kStartY));
    ctx->MouseDown(ImGuiMouseButton_Left);
    ctx->Yield(2);
    ctx->MouseMoveToPos(cell_position(32));
    ctx->Yield(2);
    ctx->MouseMoveToPos(cell_position(end_y));
    ctx->Yield(2);
    ctx->MouseUp(ImGuiMouseButton_Left);
    ctx->Yield(3);

    IM_CHECK_EQ(overworld->undo_manager().UndoStackSize(), undo_before + 1);
    IM_CHECK(document->dirty());
    for (int y = kStartY; y <= end_y; ++y)
      IM_CHECK(document->tile(kX, y).value() == brush);
    const auto painted =
        std::make_unique<core::LyraTerrainDocument::Maps>(document->maps());
    IM_CHECK(manager->GetCurrentEditor() == overworld);
    ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_Z);
    ctx->Yield(2);
    IM_CHECK(overworld->lyra_canvas_status_.ok());
    IM_CHECK(document->maps() == *before);
    IM_CHECK(!document->dirty());
    IM_CHECK_EQ(overworld->undo_manager().UndoStackSize(), undo_before);
    ctx->KeyPress(ImGuiMod_Ctrl | ImGuiMod_Shift | ImGuiKey_Z);
    ctx->Yield(2);
    IM_CHECK(overworld->lyra_canvas_status_.ok());
    IM_CHECK(document->maps() == *painted);
    IM_CHECK_EQ(overworld->undo_manager().UndoStackSize(), undo_before + 1);

    // Capture a real rectangle across A0/A8, copy it through the editor's
    // clipboard shortcut, and paste it across the next available map seam.
    // Four columns at 0.25x exceed ImGui's drag threshold without changing
    // the viewport; the original painted column makes the pattern nonuniform.
    const auto xy_position = [&](int x, int y) {
      const auto origin = canvas.zero_point();
      const auto scrolling = canvas.scrolling();
      const float size = 16.0f * canvas.global_scale();
      return ImVec2(origin.x + scrolling.x + (x + 0.5f) * size,
                    origin.y + scrolling.y + (kLyraWorldY + y + 0.5f) * size);
    };
    editor::TileBrush rectangle{4, 3, {}};
    for (int y = 31; y <= 33; ++y)
      for (int x = kX; x < kX + rectangle.width; ++x)
        rectangle.tile_ids.push_back(document->tile(x, y).value());
    ctx->MouseMoveToPos(xy_position(kX, 31));
    ctx->MouseDown(ImGuiMouseButton_Right);
    ctx->Yield(2);
    ctx->MouseMoveToPos(xy_position(kX + 3, 33));
    ctx->Yield(2);
    ctx->MouseUp(ImGuiMouseButton_Right);
    ctx->Yield(3);
    IM_CHECK(overworld->tile_painting()->selection_brush() != nullptr);
    IM_CHECK_EQ(overworld->tile_painting()->selection_brush()->width, 4);
    IM_CHECK_EQ(overworld->tile_painting()->selection_brush()->height, 3);
    IM_CHECK(overworld->tile_painting()->selection_brush()->tile_ids ==
             rectangle.tile_ids);
    ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_C);
    ctx->Yield(2);
    const int paste_y = reaches_b0 ? 63 : 31;
    IM_CHECK(terrain.RectClipped.Contains(xy_position(11, paste_y + 2)));
    ctx->MouseMoveToPos(xy_position(8, paste_y));
    ctx->Yield(2);
    ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_V);
    ctx->Yield(3);
    IM_CHECK_EQ(overworld->undo_manager().UndoStackSize(), undo_before + 2);
    for (int y = 0; y < rectangle.height; ++y)
      for (int x = 0; x < rectangle.width; ++x)
        IM_CHECK(document->tile(8 + x, paste_y + y).value() ==
                 rectangle.at(x, y));
    const auto pasted =
        std::make_unique<core::LyraTerrainDocument::Maps>(document->maps());
    ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_Z);
    ctx->Yield(2);
    IM_CHECK(document->maps() == *painted);
    ctx->KeyPress(ImGuiMod_Ctrl | ImGuiMod_Shift | ImGuiKey_Z);
    ctx->Yield(2);
    IM_CHECK(document->maps() == *pasted);

    // The same captured rectangle is a brush and a fill pattern. Draw a
    // stamp, undo it exactly, then fill A9 through the normal toolbar.
    ctx->MouseMoveToPos(xy_position(16, paste_y));
    ctx->MouseClick(ImGuiMouseButton_Left);
    ctx->Yield(3);
    IM_CHECK_EQ(overworld->undo_manager().UndoStackSize(), undo_before + 3);
    for (int y = 0; y < rectangle.height; ++y)
      for (int x = 0; x < rectangle.width; ++x)
        IM_CHECK(document->tile(16 + x, paste_y + y).value() ==
                 rectangle.at(x, y));
    ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_Z);
    ctx->Yield(2);
    IM_CHECK(document->maps() == *pasted);
    ImGuiID fill = widgets.GetWidgetId("OverworldToolbar/button:Fill");
    const bool fill_overflow = fill == 0 || !ctx->ItemExists(fill);
    if (fill_overflow) {
      const auto tools = widgets.GetWidgetId("OverworldToolbar/button:Tools");
      IM_CHECK(tools != 0);
      ctx->ItemClick(tools);
      ctx->Yield(2);
      fill = widgets.GetWidgetId("OverworldToolbar/button:Fill");
    }
    IM_CHECK(fill != 0);
    ctx->ItemClick(fill);
    if (fill_overflow)
      ctx->KeyPress(ImGuiKey_Escape);
    overworld->LocateOverworldTile(0xA9, 48, kLyraWorldY + 48);
    ctx->Yield(3);
    terrain = ctx->ItemInfo("**/OwMap");
    IM_CHECK(terrain.RectClipped.Contains(xy_position(48, 48)));
    ctx->MouseSetViewport(terrain.Window);
    ctx->MouseMoveToPos(xy_position(48, 48));
    ctx->MouseClick(ImGuiMouseButton_Left);
    ctx->Yield(3);
    IM_CHECK_EQ(overworld->undo_manager().UndoStackSize(), undo_before + 3);
    for (int y = 0; y < 32; ++y)
      for (int x = 0; x < 32; ++x)
        IM_CHECK(document->tile(32 + x, 32 + y).value() ==
                 rectangle.at(x % rectangle.width, y % rectangle.height));
    const auto filled =
        std::make_unique<core::LyraTerrainDocument::Maps>(document->maps());
    ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_Z);
    ctx->Yield(2);
    IM_CHECK(document->maps() == *pasted);
    ctx->KeyPress(ImGuiMod_Ctrl | ImGuiMod_Shift | ImGuiKey_Z);
    ctx->Yield(2);
    IM_CHECK(document->maps() == *filled);
    editor::UndoManager rejected_history;
    const auto rejected = overworld->lyra_canvas_.PaintPattern(
        {2, 1, {brush, static_cast<int>(document->profile().tile_count)}}, 0, 0,
        2, 1, true, rejected_history);
    IM_CHECK(!rejected.ok());
    IM_CHECK_EQ(rejected_history.UndoStackSize(), 0);
    IM_CHECK(document->maps() == *filled);
    IM_CHECK_EQ(overworld->undo_manager().UndoStackSize(), undo_before + 3);

    // Native property controls use the same project history as terrain.
    // The fill click left the cursor over A9; pin A0 so hover-follow cannot
    // retarget the properties panel before the native input reaches it.
    const bool was_pinned = overworld->map_pinned();
    if (!was_pinned)
      overworld->ToggleMapLock();
    overworld->set_current_map(0xA0);
    manager->OpenEditorAndPanelsFromFlags("Overworld", "overworld.properties");
    ctx->Yield(5);
    const auto properties_window =
        manager->window_manager().GetWorkspaceWindowName(
            manager->GetCurrentSessionId(), "overworld.properties");
    ctx->SetRef(properties_window.c_str());
    IM_CHECK(ctx->GetWindowByRef("") != nullptr);
    ctx->WindowFocus("");
    ctx->Yield(2);
    const auto property_input =
        widgets.GetWidgetId("LyraMapProperties/input:MainPalette");
    IM_CHECK(property_input != 0);
    const auto property_item = ctx->ItemInfo(property_input);
    IM_CHECK(property_item.Window != nullptr);
    ctx->SetRef(property_item.Window);
    ctx->WindowFocus("");
    IM_CHECK_EQ(overworld->current_map_id(), 0xA0);
    const auto authoring_before =
        std::make_unique<core::LyraAuthoringState>(document->authoring());
    const int next_palette =
        document->authoring().maps[0].properties.main_palette == 0 ? 1 : 0;
    ctx->ItemInputValue(property_input, std::to_string(next_palette).c_str());
    ctx->ItemClick(widgets.GetWidgetId("LyraMapProperties/button:Apply"));
    ctx->Yield(3);
    IM_CHECK_EQ(document->authoring().maps[0].properties.main_palette,
                next_palette);
    IM_CHECK(overworld->Undo().ok());
    IM_CHECK(document->authoring() == *authoring_before);
    IM_CHECK(overworld->Redo().ok());
    IM_CHECK_EQ(document->authoring().maps[0].properties.main_palette,
                next_palette);
    ctx->Yield(3);
    const auto sprite_count = document->authoring().maps[0].sprites.size();
    ctx->ItemClick(widgets.GetWidgetId("LyraMapProperties/button:AddSprite"));
    ctx->Yield(2);
    IM_CHECK_EQ(document->authoring().maps[0].sprites.size(), sprite_count + 1);
    IM_CHECK_EQ(overworld->current_map_id(), 0xA0);
    if (!was_pinned)
      overworld->ToggleMapLock();
    auto authored =
        std::make_unique<core::LyraAuthoringState>(document->authoring());
    authored->maps[1].properties.graphics_sheets[0] = 0;
    authored->maps[1].properties.graphics_sheets[1] = 0xFF;
    authored->maps[0].doors = {{900001, 9, 10, std::nullopt}};
    authored->maps[0].exits = {{900002, 0x105, 11, 12, std::nullopt}};
    authored->flight_points = {
        {900003, 0xA0, 13, 14, "Lyra test", std::nullopt},
        {900004, 0x20, 15, 16, "Legacy test", std::nullopt}};
    const auto edit = overworld->EditProjectMapAuthoring(*authored);
    IM_CHECK(edit.ok());
    const auto expected_authoring =
        std::make_unique<core::LyraAuthoringState>(document->authoring());
    IM_CHECK(overworld->Undo().ok());
    IM_CHECK(overworld->Redo().ok());
    IM_CHECK(document->authoring() == *expected_authoring);
    for (int state = 0; state < 3; ++state)
      IM_CHECK(overworld->lyra_canvas_
                   .PrepareMapAssets(overworld->overworld(), state)
                   .ok());
    IM_CHECK(overworld->lyra_canvas_.PrepareMapAssets(overworld->overworld(), 0)
                 .ok());
    const auto* source_map = overworld->overworld().overworld_map(0x3A);
    auto normal = *source_map;
    normal.ClearInheritedAreaProperties();
    normal.set_main_palette(next_palette);
    IM_CHECK(normal.LoadPalette().ok());
    IM_CHECK_EQ(overworld->lyra_canvas_.MapAtlas(0xA0).palette()[33].snes(),
                normal.current_palette()[33].snes());
    IM_CHECK_EQ(overworld->lyra_canvas_.MapGraphics(0xA1)->vector()[0],
                static_cast<uint8_t>(
                    source_map->game_data()->graphics_buffer[0] + 0x88));
    auto invalid_authoring =
        std::make_unique<core::LyraAuthoringState>(document->authoring());
    invalid_authoring->maps[0].properties.main_palette = 0xFE;
    IM_CHECK(!overworld->EditProjectMapAuthoring(*invalid_authoring).ok());
    IM_CHECK(document->authoring() == *expected_authoring);
    IM_CHECK(document->maps() == *filled);

    // The workbench rename popup edits the same project this save writes.
    // The registry must be present so the reopen below re-injects defaults.
    namespace room_labels = editor::dungeon_project_labels;
    constexpr int kRenamedRoom = 0x25;
    constexpr int kHoverRoom = 0x12;
    const std::string room_rename = "Lyra Native Rename";
    const std::string room_key = std::to_string(kRenamedRoom);
    const auto default_room_label = [&](const project::YazeProject& project) {
      const auto type = project.resource_labels.find("room");
      if (type == project.resource_labels.end())
        return std::string();
      const auto label = type->second.find(room_key);
      return label == type->second.end() ? std::string() : label->second;
    };
    IM_CHECK(current_project->hack_manifest.HasProjectRegistry());
    const std::string room_default = default_room_label(*current_project);
    IM_CHECK(!room_default.empty());
    manager->OpenEditorAndPanelsFromFlags("Dungeon", "dungeon.workbench");
    const auto workbench_window =
        manager->window_manager().GetWorkspaceWindowName(
            manager->GetCurrentSessionId(), "dungeon.workbench");
    ctx->SetRef(workbench_window.c_str());
    for (int frame = 0;
         frame < 120 && ctx->GetWindowByRef("") == nullptr && !ctx->IsError();
         ++frame)
      ctx->Yield(1);
    IM_CHECK(ctx->GetWindowByRef("") != nullptr);
    ctx->WindowFocus("");
    ctx->Yield(2);
    editor::DungeonEditorV2* dungeon = nullptr;
    ImGuiID hover_cell = 0;
    for (int frame = 0; frame < 600 && !ctx->IsError(); ++frame) {
      auto* editors = manager->GetCurrentEditorSet();
      dungeon = editors ? editors->GetEditorAs<editor::DungeonEditorV2>(
                              editor::EditorType::kDungeon)
                        : nullptr;
      if (dungeon && dungeon->IsWorkbenchWorkflowEnabled() &&
          (hover_cell = visible_widget("button:Room 0x012")) != 0)
        break;
      ctx->Yield(1);
    }
    IM_CHECK(dungeon != nullptr && hover_cell != 0);
    dungeon->add_room(kRenamedRoom);
    ImGuiID rename_button = 0;
    for (int frame = 0; frame < 200 && rename_button == 0 && !ctx->IsError();
         ++frame) {
      ctx->Yield(1);
      if (dungeon->current_room_id() == kRenamedRoom)
        rename_button = visible_widget("button:rename_room_button");
    }
    IM_CHECK_EQ(dungeon->current_room_id(), kRenamedRoom);
    IM_CHECK(rename_button != 0);
    ctx->Yield(3);
    // Toasts stack over the inspector's top edge; park on the open room's
    // matrix cell so they can expire.
    if (toasts->pending_count() != 0) {
      const ImGuiID park = visible_widget("button:Room 0x025");
      IM_CHECK(park != 0);
      ctx->MouseMove(park, ImGuiTestOpFlags_NoCheckHoveredId);
      const auto deadline =
          std::chrono::steady_clock::now() + std::chrono::seconds(15);
      while (toasts->pending_count() != 0 &&
             std::chrono::steady_clock::now() < deadline && !ctx->IsError())
        ctx->Yield(1);
      IM_CHECK_EQ(toasts->pending_count(), 0);
      ctx->Yield(2);
    }
    const auto visible_popup_widget = [&](const char* suffix) {
      ImGuiID id = 0;
      for (int frame = 0; frame < 60 && id == 0 && !ctx->IsError(); ++frame) {
        ctx->Yield(1);
        id = visible_widget(suffix);
      }
      return id;
    };
    // Enter submits through EnterReturnsTrue and closes the popup, so Save is
    // never clicked afterwards.
    const auto submit_room_name = [&](const std::string& name) {
      ctx->ItemClick(rename_button);
      const ImGuiID input =
          visible_popup_widget("input_text:rename_room_input");
      if (input == 0)
        return false;
      ctx->ItemInputValue(input, name.c_str());
      ctx->Yield(2);
      return !ctx->IsError();
    };
    IM_CHECK(submit_room_name(room_rename));
    IM_CHECK(room_labels::FindRoomOverride(current_project, kRenamedRoom) ==
             room_rename);
    IM_CHECK(room_labels::GetRoomLabel(current_project, kRenamedRoom) ==
             room_rename);
    IM_CHECK(zelda3::GetRoomLabel(kRenamedRoom) == room_rename);
    IM_CHECK(manager->IsCurrentProjectDirty());
    IM_CHECK(default_room_label(*current_project) == room_default);
    ctx->ItemClick(rename_button);
    const ImGuiID rename_reset =
        visible_popup_widget("button:rename_room_reset");
    IM_CHECK(rename_reset != 0);
    ctx->ItemClick(rename_reset);
    ctx->Yield(2);
    IM_CHECK(!room_labels::HasCustomRoomLabel(current_project, kRenamedRoom));
    IM_CHECK(room_labels::GetRoomLabel(current_project, kRenamedRoom) ==
             room_default);
    IM_CHECK(zelda3::GetRoomLabel(kRenamedRoom) == room_default);
    IM_CHECK(default_room_label(*current_project) == room_default);
    IM_CHECK(submit_room_name(room_rename));
    IM_CHECK(room_labels::HasCustomRoomLabel(current_project, kRenamedRoom));
    IM_CHECK(room_labels::FindRoomOverride(current_project, kRenamedRoom) ==
             room_rename);
    IM_CHECK(room_labels::GetRoomLabel(current_project, kRenamedRoom) ==
             room_rename);
    IM_CHECK(zelda3::GetRoomLabel(kRenamedRoom) == room_rename);
    IM_CHECK(manager->IsCurrentProjectDirty());
    IM_CHECK(default_room_label(*current_project) == room_default);

    // Hovering an unopened room may materialize an empty Room for the render
    // context, but must not load it or give it pending changes.
    IM_CHECK(dungeon->rooms().GetIfLoaded(kHoverRoom) == nullptr);
    hover_cell = visible_widget("button:Room 0x012");
    IM_CHECK(hover_cell != 0);
    ctx->MouseMove(hover_cell);
    ctx->Yield(4);
    IM_CHECK(dungeon->rooms().GetIfLoaded(kHoverRoom) == nullptr);
    if (const auto* hovered = dungeon->rooms().GetIfMaterialized(kHoverRoom))
      IM_CHECK(!hovered->custom_collision_dirty() &&
               !hovered->HasUnsavedChanges());
    const auto* renamed_room = dungeon->rooms().GetIfLoaded(kRenamedRoom);
    IM_CHECK(renamed_room != nullptr && !renamed_room->HasUnsavedChanges());

    const auto save_status = manager->SaveProject();
    ctx->Yield(3);
    if (!save_status.ok()) {
      IM_ERRORF("SaveProject failed: %s", save_status.ToString().c_str());
      return;
    }
    IM_CHECK(!overworld->HasPendingProjectDraftChanges());
    const auto saved = read_file(source_path);
    IM_CHECK(saved.has_value() && *saved == document->Serialize());
    // Parsing is verified by the separate fresh-process autoload test below.
    // Keep full-map snapshots on the heap: the test-engine coroutine has a
    // smaller stack than the main UI thread that normally loads terrain.
    auto reopened_project = std::make_unique<project::YazeProject>();
    IM_CHECK(reopened_project->Open(expected_project.string()).ok());
    IM_CHECK(fs::canonical(reopened_project->lyra_terrain_file, ec) ==
                 source_path &&
             !ec);
    IM_CHECK(reopened_project->hack_manifest.HasProjectRegistry());
    IM_CHECK(
        room_labels::HasCustomRoomLabel(reopened_project.get(), kRenamedRoom));
    IM_CHECK(room_labels::GetRoomLabel(reopened_project.get(), kRenamedRoom) ==
             room_rename);
    IM_CHECK(default_room_label(*reopened_project) == room_default);
    IM_CHECK(rom->vector() == rom_before && !rom->dirty());
    IM_CHECK(read_file(rom_path) == rom_disk_before);

    // Directly queued static tests do not receive an RPC execution ID. Emit a
    // unique receipt only after every native interaction/persistence check.
    const auto stamp = std::chrono::duration_cast<std::chrono::milliseconds>(
                           std::chrono::system_clock::now().time_since_epoch())
                           .count();
    const auto receipt_path =
        project_directory /
        ("lyra-canvas-native-pass-" + std::to_string(stamp) + ".json");

    // Inactive session controls are hidden. Exercise their public edit guard
    // with a retained editor, then restore the saved project for the driver.
    IM_CHECK(!manager->IsCurrentProjectDirty());
    const size_t project_session_id = manager->GetCurrentSessionId();
    const size_t project_session_index = manager->GetCurrentSessionIndex();
    const auto project_labels = current_project->resource_labels;
    const auto project_saved_bytes = read_file(expected_project);
    IM_CHECK(project_saved_bytes.has_value());
    auto second_rom_path = receipt_path;
    second_rom_path.replace_extension(".session-b.sfc");
    // The startup guard confines rom_path and the receipt to the explicitly
    // named disposable directory. copy_file refuses any existing destination.
    IM_CHECK(
        fs::copy_file(rom_path, second_rom_path, fs::copy_options::none, ec));
    IM_CHECK(!ec && read_file(second_rom_path) == rom_disk_before);
    IM_CHECK(manager
                 ->OpenRomOrProject(
                     second_rom_path.string(),
                     editor::EditorManager::LoadOptionsPrompt::kNoPrompt)
                 .ok());
    ctx->Yield(3);
    IM_CHECK(manager->GetCurrentSessionId() != project_session_id);
    auto* second_project = manager->GetCurrentProject();
    auto* second_rom = manager->GetCurrentRom();
    IM_CHECK(second_project && second_rom && !second_rom->dirty());
    IM_CHECK(!manager->IsCurrentProjectDirty());
    const auto second_labels = second_project->resource_labels;
    const auto second_global_label = zelda3::GetRoomLabel(kRenamedRoom);
    const auto refused =
        dungeon->ApplyRoomLabelEdit(kRenamedRoom, "Wrong Session");
    IM_CHECK(absl::IsFailedPrecondition(refused));
    IM_CHECK(refused.message() ==
             "Activate this dungeon project before renaming rooms");
    IM_CHECK(second_project->resource_labels == second_labels);
    IM_CHECK(zelda3::GetRoomLabel(kRenamedRoom) == second_global_label);
    IM_CHECK(!manager->IsCurrentProjectDirty() && !second_rom->dirty());
    manager->SwitchToSession(project_session_index);
    ctx->Yield(3);
    IM_CHECK_EQ(manager->GetCurrentSessionId(), project_session_id);
    current_project = manager->GetCurrentProject();
    IM_CHECK(current_project &&
             current_project->resource_labels == project_labels);
    IM_CHECK(!manager->IsCurrentProjectDirty());
    IM_CHECK(zelda3::GetRoomLabel(kRenamedRoom) == room_rename);
    IM_CHECK(manager->GetCurrentRom() == rom && !rom->dirty());
    IM_CHECK(rom->vector() == rom_before);
    IM_CHECK(read_file(expected_project) == project_saved_bytes);
    IM_CHECK(read_file(source_path) == saved);
    IM_CHECK(read_file(rom_path) == rom_disk_before);
    IM_CHECK(read_file(second_rom_path) == rom_disk_before);

    const nlohmann::json receipt = {
        {"test", "lyra_terrain/cross_map_stroke_undo_redo_project_save"},
        {"result", "PASS"},
        {"project", expected_project.string()},
        {"terrain", source_path.string()},
        {"rom", rom_path.string()},
        {"paint_x", kX},
        {"paint_y_start", kStartY},
        {"paint_y_end", end_y},
        {"tile16", brush},
        {"undo_actions_added", 3},
        {"rectangle_selection_copy_paste", true},
        {"rectangle_stamp", true},
        {"pattern_fill", true},
        {"invalid_brush_refused_atomically", true},
        {"map_authoring_native", true},
        {"main_palette", next_palette},
        {"pattern_width", rectangle.width},
        {"pattern_height", rectangle.height},
        {"pattern_tile_ids", rectangle.tile_ids},
        {"pattern_paste_x", 8},
        {"pattern_paste_y", paste_y},
        {"surface", "normal_special_overworld"},
        {"normal_tile16_selector", true},
        {"displayed_map_count", overworld->DisplayedMapCount()},
        {"a0_a8_crossed", true},
        {"a8_b0_crossed", reaches_b0},
        {"tile16_selector_filter_preserved", true},
        {"tile16_legacy_map", kLegacyMap},
        {"tile16_project_terrain_deep_tile", 0xFFF},
        {"room_rename_native", true},
        {"room_label_room", kRenamedRoom},
        {"room_override_label", room_rename},
        {"room_default_label", room_default},
        {"matrix_hover_room", kHoverRoom},
        {"wrong_session_rename_refused", true},
        {"terrain_sha256", core::ComputeSourceArtifactSha256(*saved)},
        {"rom_sha256", core::ComputeSourceArtifactSha256(*rom_disk_before)}};
    std::ofstream output(receipt_path, std::ios::binary);
    IM_CHECK(output.is_open());
    output << receipt.dump(2) << '\n';
    output.close();
    IM_CHECK(!output.fail());
    ctx->LogInfo("Lyra native canvas PASS; receipt: %s",
                 receipt_path.string().c_str());
  };
  ImGuiTestEngine_QueueTest(engine, test, ImGuiTestRunFlags_RunFromCommandLine);
}

// A separate process opts into this read-only test using the successful native
// paint receipt. It must observe automatic loading before any canvas UI action.
static void RegisterLyraTerrainReopenTest(ImGuiTestEngine* engine) {
  const char* requested = std::getenv("YAZE_LYRA_TERRAIN_REOPEN_PROJECT");
  if (!requested || !*requested ||
      std::getenv("YAZE_LYRA_TERRAIN_ACCEPTANCE_PROJECT"))
    return;
  ImGuiTestEngine_GetIO(engine).ConfigLogToTTY = true;
  ImGuiTest* test = IM_REGISTER_TEST(engine, "lyra_terrain",
                                     "fresh_process_autoload_saved_terrain");
  test->TestFunc = [](ImGuiTestContext* ctx) {
    namespace fs = std::filesystem;
    const char* requested = std::getenv("YAZE_LYRA_TERRAIN_REOPEN_PROJECT");
    const char* prior_receipt = std::getenv("YAZE_LYRA_TERRAIN_REOPEN_RECEIPT");
    IM_CHECK(requested && *requested && prior_receipt && *prior_receipt);
    IM_CHECK(fs::path(requested).is_absolute());
    IM_CHECK(fs::path(prior_receipt).is_absolute());
    std::error_code ec;
    const auto expected_project = fs::canonical(requested, ec);
    IM_CHECK(!ec);
    const auto project_directory = expected_project.parent_path();
    const auto receipt_path = fs::canonical(prior_receipt, ec);
    IM_CHECK(!ec && receipt_path.parent_path() == project_directory);
    const auto read_file =
        [](const fs::path& path) -> std::optional<std::string> {
      std::ifstream file(path, std::ios::binary);
      if (!file)
        return std::nullopt;
      std::string bytes{std::istreambuf_iterator<char>(file), {}};
      return file.bad() ? std::nullopt
                        : std::optional<std::string>(std::move(bytes));
    };
    const auto prior_bytes = read_file(receipt_path);
    IM_CHECK(prior_bytes.has_value());
    const auto prior = nlohmann::json::parse(*prior_bytes, nullptr, false);
    IM_CHECK(prior.is_object());
    IM_CHECK(prior.value("result", "") == "PASS");
    IM_CHECK(prior.value("test", "") ==
             "lyra_terrain/cross_map_stroke_undo_redo_project_save");
    IM_CHECK(prior.value("project", "") == expected_project.string());
    const auto project_before = read_file(expected_project);
    IM_CHECK(project_before.has_value());

    editor::EditorManager* manager = nullptr;
    project::YazeProject* current_project = nullptr;
    for (int frame = 0; frame < 200; ++frame) {
      auto* controller = Application::Instance().GetController();
      manager = controller ? controller->editor_manager() : nullptr;
      current_project = manager ? manager->GetCurrentProject() : nullptr;
      if (current_project && current_project->project_opened() &&
          fs::weakly_canonical(current_project->filepath, ec) ==
              expected_project &&
          !ec)
        break;
      ctx->Yield(1);
    }
    IM_CHECK(manager && current_project && current_project->project_opened());
    IM_CHECK(fs::canonical(current_project->filepath, ec) == expected_project &&
             !ec);
    IM_CHECK(current_project->name.find("[Lyra canvas acceptance]") !=
             std::string::npos);
    IM_CHECK(!current_project->lyra_terrain_file.empty());
    const auto source_path = fs::canonical(
        current_project->GetAbsolutePath(current_project->lyra_terrain_file),
        ec);
    IM_CHECK(!ec && source_path.parent_path() == project_directory);
    IM_CHECK(source_path.string() == prior.value("terrain", ""));
    const auto source_before = read_file(source_path);
    IM_CHECK(source_before.has_value());
    IM_CHECK(core::ComputeSourceArtifactSha256(*source_before) ==
             prior.value("terrain_sha256", ""));
    const auto rom_path = fs::canonical(
        current_project->GetAbsolutePath(current_project->rom_filename), ec);
    IM_CHECK(!ec && rom_path.parent_path() == project_directory);
    IM_CHECK(rom_path.filename() == "main-with-d3.sfc");
    IM_CHECK(rom_path.string() == prior.value("rom", ""));
    auto* rom = manager->GetCurrentRom();
    IM_CHECK(rom && rom->is_loaded() && !rom->dirty());
    IM_CHECK(fs::canonical(rom->filename(), ec) == rom_path && !ec);
    const auto rom_disk = read_file(rom_path);
    IM_CHECK(rom_disk.has_value());
    IM_CHECK(core::ComputeSourceArtifactSha256(*rom_disk) ==
             prior.value("rom_sha256", ""));
    const auto rom_bytes = [&]() {
      return std::string_view(reinterpret_cast<const char*>(rom->data()),
                              rom->size());
    };
    IM_CHECK(core::ComputeSourceArtifactSha256(rom_bytes()) ==
             prior.value("rom_sha256", ""));

    manager->OpenEditorAndPanelsFromFlags("Overworld", "overworld.canvas");
    editor::OverworldEditor* overworld = nullptr;
    for (int frame = 0; frame < 200; ++frame) {
      auto* editors = manager->GetCurrentEditorSet();
      overworld = editors ? editors->GetEditorAs<editor::OverworldEditor>(
                                editor::EditorType::kOverworld)
                          : nullptr;
      if (overworld && overworld->overworld().is_loaded() &&
          overworld->lyra_canvas_.loaded() && ctx->ItemExists("**/OwMap"))
        break;
      ctx->Yield(1);
    }
    IM_CHECK(overworld && overworld->overworld().is_loaded());
    if (!overworld->lyra_canvas_status_.ok()) {
      IM_ERRORF("Native Lyra autoload failed: %s",
                overworld->lyra_canvas_status_.ToString().c_str());
      return;
    }
    IM_CHECK(overworld->lyra_canvas_.loaded());
    IM_CHECK_EQ(overworld->current_world_id(), 2);
    IM_CHECK_EQ(overworld->current_map_id(), 0xA0);
    IM_CHECK_EQ(overworld->DisplayedMapCount(), 192);
    IM_CHECK(!overworld->IsProjectTerrainMap(0x80));
    IM_CHECK(overworld->IsProjectTerrainMap(0xA0));
    IM_CHECK(overworld->IsProjectTerrainMap(0xBF));
    IM_CHECK(prior.value("surface", "") == "normal_special_overworld");
    IM_CHECK(prior.value("normal_tile16_selector", false));
    const auto* document = overworld->lyra_canvas_.document();
    IM_CHECK(document && !document->dirty());
    IM_CHECK(!overworld->HasPendingProjectDraftChanges());
    IM_CHECK(document->Serialize() == *source_before);
    IM_CHECK(core::ComputeSourceArtifactSha256(document->Serialize()) ==
             prior.value("terrain_sha256", ""));
    const int x = prior.value("paint_x", -1);
    const int first_y = prior.value("paint_y_start", -1);
    const int last_y = prior.value("paint_y_end", -1);
    const int tile = prior.value("tile16", -1);
    IM_CHECK(x >= 0 && x < core::LyraTerrainDocument::kWidth);
    IM_CHECK(first_y >= 0 && first_y <= 31 && last_y >= 32 &&
             last_y < core::LyraTerrainDocument::kHeight);
    IM_CHECK(tile >= 0 && tile < document->profile().tile_count);
    for (int y = first_y; y <= last_y; ++y)
      IM_CHECK(document->tile(x, y).value() == tile);
    if (prior.value("rectangle_selection_copy_paste", false)) {
      const editor::TileBrush rectangle{
          prior.at("pattern_width").get<int>(),
          prior.at("pattern_height").get<int>(),
          prior.at("pattern_tile_ids").get<std::vector<int>>()};
      IM_CHECK(rectangle.valid());
      const int px = prior.at("pattern_paste_x").get<int>();
      const int py = prior.at("pattern_paste_y").get<int>();
      for (int y = 0; y < rectangle.height; ++y)
        for (int x = 0; x < rectangle.width; ++x)
          IM_CHECK(document->tile(px + x, py + y).value() ==
                   rectangle.at(x, y));
      for (int y = 0; y < 32; ++y)
        for (int x = 0; x < 32; ++x)
          IM_CHECK(document->tile(32 + x, 32 + y).value() ==
                   rectangle.at(x % rectangle.width, y % rectangle.height));
    }
    if (prior.value("map_authoring_native", false)) {
      IM_CHECK_EQ(document->authoring().maps[0].properties.main_palette,
                  prior.at("main_palette").get<int>());
      IM_CHECK_EQ(document->authoring().maps[1].properties.graphics_sheets[0],
                  0);
      IM_CHECK_EQ(document->authoring().maps[1].properties.graphics_sheets[1],
                  255);
      IM_CHECK(!document->authoring().maps[0].sprites.empty());
      IM_CHECK_EQ(document->authoring().maps[0].doors.at(0).id, 900001);
      IM_CHECK(
          !document->authoring().maps[0].doors.at(0).entrance_id.has_value());
      IM_CHECK_EQ(document->authoring().maps[0].exits.at(0).room_id, 0x105);
      IM_CHECK_EQ(document->authoring().flight_points.size(), 2);
      IM_CHECK_EQ(document->authoring().flight_points.at(0).map_id, 0xA0);
      IM_CHECK_EQ(document->authoring().flight_points.at(1).map_id, 0x20);
    }
    const bool room_rename_native = prior.value("room_rename_native", false);
    if (room_rename_native) {
      namespace room_labels = editor::dungeon_project_labels;
      const int room = prior.at("room_label_room").get<int>();
      const auto override_label =
          prior.at("room_override_label").get<std::string>();
      const auto default_label =
          prior.at("room_default_label").get<std::string>();
      IM_CHECK_EQ(room, 0x25);
      IM_CHECK_EQ(prior.value("matrix_hover_room", -1), 0x12);
      IM_CHECK(!override_label.empty() && !default_label.empty());
      IM_CHECK(current_project->hack_manifest.HasProjectRegistry());
      IM_CHECK(room_labels::HasCustomRoomLabel(current_project, room));
      IM_CHECK(room_labels::GetRoomLabel(current_project, room) ==
               override_label);
      IM_CHECK(zelda3::GetRoomLabel(room) == override_label);
      const auto labels = current_project->resource_labels.find("room");
      IM_CHECK(labels != current_project->resource_labels.end());
      const auto default_it = labels->second.find(std::to_string(room));
      IM_CHECK(default_it != labels->second.end() &&
               default_it->second == default_label);
    }
    IM_CHECK_EQ(overworld->undo_manager().UndoStackSize(), 0);

    // Fit the one normal SW canvas for the driver's screenshot. Both the
    // existing map 80 and the project terrain at A0 must be in the same view.
    const auto terrain = ctx->ItemInfo("**/OwMap");
    IM_CHECK(terrain.ID != 0 && terrain.Window != nullptr);
    ctx->SetRef(terrain.Window);
    ctx->WindowFocus("");
    overworld->ZoomToFit();
    ctx->Yield(3);
    const auto fitted = ctx->ItemInfo("**/OwMap");
    const auto& canvas = overworld->ow_map_canvas();
    const auto origin = canvas.zero_point();
    const auto scroll = canvas.scrolling();
    const float cell_pixels = 16.0f * canvas.global_scale();
    const auto map_center = [&](int map_row) {
      return ImVec2(
          origin.x + scroll.x + 16.0f * cell_pixels,
          origin.y + scroll.y + (map_row * 32.0f + 16.0f) * cell_pixels);
    };
    IM_CHECK(fitted.RectClipped.Contains(map_center(0)));
    IM_CHECK(fitted.RectClipped.Contains(map_center(4)));
    IM_CHECK(!overworld->HasPendingProjectDraftChanges());
    IM_CHECK(read_file(expected_project) == project_before);
    IM_CHECK(read_file(source_path) == source_before);
    IM_CHECK(read_file(rom_path) == rom_disk && !rom->dirty());
    IM_CHECK(core::ComputeSourceArtifactSha256(rom_bytes()) ==
             prior.value("rom_sha256", ""));

    const auto stamp = std::chrono::duration_cast<std::chrono::milliseconds>(
                           std::chrono::system_clock::now().time_since_epoch())
                           .count();
    const auto output_path =
        project_directory /
        ("lyra-canvas-reopen-pass-" + std::to_string(stamp) + ".json");
    const nlohmann::json receipt = {
        {"test", "lyra_terrain/fresh_process_autoload_saved_terrain"},
        {"result", "PASS"},
        {"project", expected_project.string()},
        {"terrain", source_path.string()},
        {"rom", rom_path.string()},
        {"prior_receipt", receipt_path.string()},
        {"autoloaded", true},
        {"surface", "normal_special_overworld"},
        {"map_80_and_a0_same_canvas", true},
        {"displayed_map_count", overworld->DisplayedMapCount()},
        {"document_clean", true},
        {"saved_cells_exact", true},
        {"project_unchanged", true},
        {"room_override_persisted", room_rename_native},
        {"terrain_sha256", prior.at("terrain_sha256")},
        {"rom_sha256", prior.at("rom_sha256")}};
    std::ofstream output(output_path, std::ios::binary);
    IM_CHECK(output.is_open());
    output << receipt.dump(2) << '\n';
    output.close();
    IM_CHECK(!output.fail());
    ctx->LogInfo("Lyra native reopen PASS; receipt: %s",
                 output_path.string().c_str());
  };
  ImGuiTestEngine_QueueTest(engine, test, ImGuiTestRunFlags_RunFromCommandLine);
}

// Optional native P0: ROM terrain paint, save, build/run via project drawer.
// Root drives startup via YAZE_BUILD_RUN_ACCEPTANCE_PROJECT and
// build-run-native.json (phase edit|reopen); receipts live in the project dir.
static void RegisterBuildRunAcceptanceTest(ImGuiTestEngine* engine) {
  const char* requested = std::getenv("YAZE_BUILD_RUN_ACCEPTANCE_PROJECT");
  if (!requested || !*requested)
    return;
  ImGuiTestEngine_GetIO(engine).ConfigLogToTTY = true;
  ImGuiTest* test = IM_REGISTER_TEST(engine, "build_run_acceptance",
                                     "normal_overworld_paint_build_run");
  test->TestFunc = [](ImGuiTestContext* ctx) {
    namespace fs = std::filesystem;
    namespace Context = editor::ContentRegistry::Context;
    using editor::ProjectWorkflowState;
    // Save, Build and Run on a dense map exceed the engine's 60 s default.
    // The owning harness enforces its own progress and total deadlines.
    ctx->EngineIO->ConfigWatchdogKillTest = 1200.0f;
    // Keep ImGui::FocusWindow / WindowFocus for Ctrl+Z/Y NavWindow routing.
    // FocusWindow itself does not raise the OS window; Platform_SetWindowFocus
    // (SDL_RaiseWindow) is the OS path. Null it for this fixture so simulated
    // input cannot request platform focus (Root 010259).
    struct SuppressPlatformWindowFocus {
      ImGuiPlatformIO& io;
      void (*previous)(ImGuiViewport*);
      SuppressPlatformWindowFocus()
          : io(ImGui::GetPlatformIO()), previous(io.Platform_SetWindowFocus) {
        io.Platform_SetWindowFocus = nullptr;
      }
      ~SuppressPlatformWindowFocus() { io.Platform_SetWindowFocus = previous; }
    } suppress_platform_window_focus;
    const char* requested = std::getenv("YAZE_BUILD_RUN_ACCEPTANCE_PROJECT");
    IM_CHECK(requested && *requested);
    IM_CHECK(fs::path(requested).is_absolute());
    std::error_code ec;
    const auto expected_project = fs::canonical(requested, ec);
    IM_CHECK(!ec);
    const auto project_directory = expected_project.parent_path();
    const auto fixture_path = project_directory / "build-run-native.json";
    const auto read_file =
        [](const fs::path& path) -> std::optional<std::string> {
      std::ifstream file(path, std::ios::binary);
      if (!file)
        return std::nullopt;
      std::string bytes{std::istreambuf_iterator<char>(file), {}};
      return file.bad() ? std::nullopt
                        : std::optional<std::string>(std::move(bytes));
    };
    const auto fixture_bytes = read_file(fixture_path);
    IM_CHECK(fixture_bytes.has_value());
    const auto fixture = nlohmann::json::parse(*fixture_bytes, nullptr, false);
    IM_CHECK(fixture.is_object());
    const auto config_or = core::ParseBuildRunAcceptanceConfig(fixture);
    IM_CHECK(config_or.ok());
    const core::BuildRunAcceptanceConfig config = *config_or;
    const std::string phase = config.phase;
    const bool proposal_edit =
        config.workflow == core::BuildRunWorkflow::kProposalEdit;
    if (config.wait_for_window_observation) {
      const auto observed = project_directory / ("ui-window-observed-" + phase);
      const auto deadline =
          std::chrono::steady_clock::now() + std::chrono::seconds(60);
      while (!fs::exists(observed, ec) && !ec &&
             std::chrono::steady_clock::now() < deadline)
        ctx->Yield(1);
      IM_CHECK(!ec && fs::exists(observed));
    }
    const int map_id = config.map_id;
    const int local_x = config.x;
    const int local_y = config.y;
    const int brush_id = config.brush_id;
    const int original_tile = config.original_tile;
    const int world_x = (map_id % 8) * 32 + local_x;
    const int world_y = ((map_id % 0x40) / 8) * 32 + local_y;
    std::optional<core::ProposalWorkspace> proposal_workspace;
    if (proposal_edit) {
      auto workspace = core::LoadProposalWorkspace(config.proposal_root);
      IM_CHECK(workspace.ok());
      proposal_workspace = *workspace;
    }

    editor::EditorManager* manager = nullptr;
    project::YazeProject* current_project = nullptr;
    for (int frame = 0; frame < 200; ++frame) {
      auto* controller = Application::Instance().GetController();
      manager = controller ? controller->editor_manager() : nullptr;
      current_project = manager ? manager->GetCurrentProject() : nullptr;
      if (current_project && current_project->project_opened() &&
          fs::weakly_canonical(current_project->filepath, ec) ==
              expected_project &&
          !ec)
        break;
      ctx->Yield(1);
    }
    IM_CHECK(manager && current_project && current_project->project_opened());
    IM_CHECK(fs::canonical(current_project->filepath, ec) == expected_project &&
             !ec);
    const auto rom_path = fs::canonical(
        current_project->GetAbsolutePath(current_project->rom_filename), ec);
    IM_CHECK(!ec);
    auto* rom = manager->GetCurrentRom();
    IM_CHECK(rom && rom->is_loaded());
    IM_CHECK(fs::canonical(rom->filename(), ec) == rom_path && !ec);
    const auto rom_disk = read_file(rom_path);
    IM_CHECK(rom_disk.has_value());
    const auto rom_sha256 = core::ComputeSourceArtifactSha256(*rom_disk);
    const auto rom_view = [&]() -> std::string_view {
      return {reinterpret_cast<const char*>(rom->data()), rom->size()};
    };
    const auto loaded_sha256 = core::ComputeSourceArtifactSha256(rom_view());
    if (proposal_edit) {
      IM_CHECK(proposal_workspace.has_value());
      IM_CHECK(core::ValidateProposalEditAdmission(config, *proposal_workspace,
                                                   current_project->filepath,
                                                   rom_path, loaded_sha256)
                   .ok());
    } else {
      IM_CHECK(core::ValidateLegacyBuildRunProject(current_project->name,
                                                   rom_path, project_directory)
                   .ok());
    }

    struct ExtraCell {
      int world_x, world_y, brush, original;
    };
    // Test-only: optional further cells painted in the same session and
    // published by the one Save, so one launch can reach a dense map.
    std::vector<ExtraCell> extra_cells;
    if (!proposal_edit && fixture.contains("extra_cells")) {
      IM_CHECK(fixture["extra_cells"].is_array());
      for (const auto& cell : fixture["extra_cells"]) {
        const int x = cell.value("x", -1);
        const int y = cell.value("y", -1);
        const int brush = cell.value("brush_id", -1);
        const int original = cell.value("original_tile", -1);
        IM_CHECK(x >= 0 && x < 32 && y >= 0 && y < 32);
        IM_CHECK(brush >= 0 && brush <= 0xFFF);
        IM_CHECK(original >= 0 && original <= 0xFFF);
        extra_cells.push_back({(map_id % 8) * 32 + x,
                               ((map_id % 0x40) / 8) * 32 + y, brush,
                               original});
      }
    }

    const auto tile_from_loaded_at = [&](editor::OverworldEditor* ow, int x,
                                         int y) -> uint16_t {
      auto& model = ow->overworld();
      model.set_current_world(std::clamp(map_id / 0x40, 0, 2));
      model.set_current_map(map_id);
      return model.GetTile(x, y);
    };
    const auto tile_from_loaded = [&](editor::OverworldEditor* ow) -> uint16_t {
      return tile_from_loaded_at(ow, world_x, world_y);
    };
    const auto tiles_from_disk_bytes =
        [&](const std::string& bytes,
            const std::vector<std::pair<int, int>>& cells)
        -> std::optional<std::vector<uint16_t>> {
      const std::vector<uint8_t> data(bytes.begin(), bytes.end());
      auto disk_rom = std::make_unique<Rom>();
      IM_CHECK_RETV(disk_rom->LoadFromData(data).ok(), std::nullopt);
      // Same project ROM path the editor admitted; required for path+hash
      // page16 admission and for post-Save re-reads of that file.
      disk_rom->set_filename(rom_path.string());
      if (!rom::AdmitProjectExperimentalPageTile16(*current_project,
                                                   disk_rom.get())) {
        // Session already passed project admission for this path; after Save
        // disk bytes can diverge from expected_hash while remaining the same
        // project-backed ROM under the same opt-in.
        if (rom->experimental_page_tile16() &&
            current_project->experimental_page_tile16) {
          disk_rom->EnableExperimentalPageTile16();
        }
      }
      zelda3::LoadOptions load_options;
      load_options.expand_rom = false;
      if (current_project->hack_manifest.graphics_sheet_layout()
              .pointer_layout ||
          core::GfxSheetSource::Selected(*current_project)) {
        auto sheet_layout =
            core::ResolveGfxSheetLayout(*disk_rom, *current_project);
        IM_CHECK_RETV(sheet_layout.ok(), std::nullopt);
        if (sheet_layout->explicit_layout)
          load_options.gfx_sheet_layout = std::move(*sheet_layout);
        if (core::GfxSheetSource::Selected(*current_project)) {
          auto source = core::GfxSheetSource::Load(*current_project);
          IM_CHECK_RETV(source.ok(), std::nullopt);
          load_options.gfx_sheet_source = std::move(*source);
        }
      }
      auto game_data = std::make_unique<zelda3::GameData>();
      IM_CHECK_RETV(
          zelda3::LoadGameData(*disk_rom, *game_data, load_options).ok(),
          std::nullopt);
      auto model =
          std::make_unique<zelda3::Overworld>(disk_rom.get(), game_data.get());
      IM_CHECK_RETV(model->Load(disk_rom.get()).ok(), std::nullopt);
      model->set_current_world(std::clamp(map_id / 0x40, 0, 2));
      model->set_current_map(map_id);
      std::vector<uint16_t> tiles;
      tiles.reserve(cells.size());
      for (const auto& [x, y] : cells)
        tiles.push_back(model->GetTile(x, y));
      return tiles;
    };
    const auto tile_from_disk_bytes =
        [&](const std::string& bytes) -> std::optional<uint16_t> {
      const auto tiles = tiles_from_disk_bytes(bytes, {{world_x, world_y}});
      return tiles ? std::optional<uint16_t>(tiles->front()) : std::nullopt;
    };
    const auto extra_cells_on_disk = [&](const std::string& bytes) -> bool {
      std::vector<std::pair<int, int>> cells;
      for (const auto& cell : extra_cells)
        cells.emplace_back(cell.world_x, cell.world_y);
      const auto tiles = tiles_from_disk_bytes(bytes, cells);
      if (!tiles)
        return false;
      for (size_t i = 0; i < cells.size(); ++i)
        if ((*tiles)[i] != static_cast<uint16_t>(extra_cells[i].brush))
          return false;
      return true;
    };

    nlohmann::json prior;
    if (phase == "edit") {
      IM_CHECK(rom_sha256 == config.input_rom_sha256);
      IM_CHECK(loaded_sha256 == config.input_rom_sha256);
      IM_CHECK(!rom->dirty() && !manager->IsCurrentProjectDirty());
    } else if (proposal_edit) {
      IM_CHECK(rom_sha256 == config.expected_rom_sha256);
      IM_CHECK(loaded_sha256 == config.expected_rom_sha256);
      IM_CHECK(!rom->dirty() && !manager->IsCurrentProjectDirty());
      IM_CHECK(tile_from_disk_bytes(*rom_disk) ==
               static_cast<uint16_t>(brush_id));
    } else {
      const auto prior_path = project_directory / "native-edit-result.json";
      const auto prior_bytes = read_file(prior_path);
      IM_CHECK(prior_bytes.has_value());
      prior = nlohmann::json::parse(*prior_bytes, nullptr, false);
      IM_CHECK(prior.is_object() && prior.value("result", "") == "PASS");
      IM_CHECK(prior.value("project", "") == expected_project.string());
      IM_CHECK(prior.value("map_id", -1) == map_id);
      IM_CHECK(prior.value("local_x", -1) == local_x);
      IM_CHECK(prior.value("local_y", -1) == local_y);
      IM_CHECK(prior.value("brush_id", -1) == brush_id);
      IM_CHECK(rom_sha256 == prior.value("rom_sha256", ""));
      IM_CHECK(loaded_sha256 == prior.value("rom_sha256", ""));
      IM_CHECK(!rom->dirty());
      IM_CHECK(tile_from_disk_bytes(*rom_disk) ==
               prior.value("saved_tile", static_cast<uint16_t>(0)));
      IM_CHECK(extra_cells_on_disk(*rom_disk));
    }

    manager->OpenEditorAndPanelsFromFlags(
        "Overworld", "overworld.canvas,overworld.tile16_selector");
    auto& widgets = gui::WidgetIdRegistry::Instance();
    editor::OverworldEditor* overworld = nullptr;
    for (int frame = 0; frame < 200; ++frame) {
      auto* editors = manager->GetCurrentEditorSet();
      overworld = editors ? editors->GetEditorAs<editor::OverworldEditor>(
                                editor::EditorType::kOverworld)
                          : nullptr;
      if (overworld && overworld->overworld().is_loaded() &&
          ctx->ItemExists("**/OwMap"))
        break;
      ctx->Yield(1);
    }
    IM_CHECK(overworld && overworld->overworld().is_loaded());
    IM_CHECK(!overworld->lyra_canvas_.loaded());
    IM_CHECK(map_id < overworld->overworld().materialized_map_count());

    const auto selector_window =
        manager->window_manager().GetWorkspaceWindowName(
            manager->GetCurrentSessionId(), "overworld.tile16_selector");
    ctx->SetRef(selector_window.c_str());
    IM_CHECK(ctx->GetWindowByRef("") != nullptr);
    ctx->WindowFocus("");
    ctx->Yield(3);
    IM_CHECK(!ctx->GetWindowByRef("")->Hidden);

    auto& canvas = overworld->ow_map_canvas();
    canvas.set_global_scale(1.0f);
    overworld->LocateOverworldTile(map_id, world_x, world_y);
    ctx->Yield(3);
    const auto cell_center = [&]() {
      const auto origin = canvas.zero_point();
      const auto scrolling = canvas.scrolling();
      const float cell = 16.0f * canvas.global_scale();
      return ImVec2(origin.x + scrolling.x + (world_x + 0.5f) * cell,
                    origin.y + scrolling.y + (world_y + 0.5f) * cell);
    };
    const auto canvas_window = manager->window_manager().GetWorkspaceWindowName(
        manager->GetCurrentSessionId(), "overworld.canvas");
    ctx->SetRef(canvas_window.c_str());
    auto terrain = ctx->ItemInfo("**/OwMap");
    IM_CHECK(terrain.ID != 0 && terrain.Window != nullptr);
    IM_CHECK(terrain.RectClipped.Contains(cell_center()));

    auto* toasts = manager->toast_manager();
    IM_CHECK(toasts != nullptr);
    if (toasts->pending_count() != 0) {
      ctx->MouseSetViewport(terrain.Window);
      ctx->MouseMoveToPos(cell_center());
      const auto deadline =
          std::chrono::steady_clock::now() + std::chrono::seconds(15);
      while (toasts->pending_count() != 0 &&
             std::chrono::steady_clock::now() < deadline && !ctx->IsError())
        ctx->Yield(1);
      IM_CHECK_EQ(toasts->pending_count(), 0);
      ctx->Yield(2);
    }

    const auto visible_widget = [&](const std::string& suffix) -> ImGuiID {
      const std::string tail = "/" + suffix;
      for (const auto& path : widgets.FindWidgets("*" + suffix)) {
        const bool match =
            path == suffix ||
            (path.size() > tail.size() &&
             path.compare(path.size() - tail.size(), tail.size(), tail) == 0);
        const ImGuiID id = match ? widgets.GetWidgetId(path) : 0;
        if (id != 0) {
          const auto info = widgets.GetWidgetInfo(path);
          if (info && !info->window_name.empty())
            ctx->SetRef(info->window_name.c_str());
          if (ctx->ItemExists(id))
            return id;
        }
      }
      return 0;
    };

#ifdef YAZE_WITH_GRPC
    const auto queue_capture = [&](const fs::path& path) -> bool {
      auto result =
          std::make_shared<std::optional<absl::StatusOr<ScreenshotArtifact>>>();
      auto* controller = Application::Instance().GetController();
      if (!controller)
        return false;
      controller->RequestScreenshot(
          {.preferred_path = path.string(),
           .format = ScreenshotFormat::kPng,
           .reveal_to_user = false,
           .callback = [result](absl::StatusOr<ScreenshotArtifact> image) {
             *result = std::move(image);
           }});
      for (int frame = 0; frame < 200 && !result->has_value(); ++frame)
        ctx->Yield(1);
      return result->has_value() && result->value().ok() &&
             fs::is_regular_file(path);
    };
#else
    const auto queue_capture = [&](const fs::path&) -> bool {
      return false;
    };
#endif

    bool undo_ok = false;
    bool redo_ok = false;
    bool save_ok = false;
    uint16_t saved_tile = static_cast<uint16_t>(original_tile);
    std::string saved_rom_sha256 = rom_sha256;

    if (phase == "edit") {
      IM_CHECK_EQ(tile_from_loaded(overworld),
                  static_cast<uint16_t>(original_tile));
      const auto before_png = project_directory / "build-run-canvas-before.png";
      const bool shot_before = queue_capture(before_png);

      const ImGuiID lookup = visible_widget("OwBlocksetSelector/button:Lookup");
      IM_CHECK(lookup != 0);
      ctx->ItemClick(lookup);
      ctx->Yield(2);
      const ImGuiID tile_input =
          visible_widget("OwBlocksetSelector/input:TileID");
      IM_CHECK(tile_input != 0);
      char hex[8];
      std::snprintf(hex, sizeof(hex), "%X", brush_id);
      ctx->ItemInputValue(tile_input, hex);
      ctx->Yield(2);
      IM_CHECK_EQ(overworld->current_tile16_id(), brush_id);

      ImGuiID paint = visible_widget("OverworldToolbar/button:Paint");
      const bool tools_overflow = paint == 0;
      if (tools_overflow) {
        const ImGuiID tools = visible_widget("OverworldToolbar/button:Tools");
        IM_CHECK(tools != 0);
        ctx->ItemClick(tools);
        ctx->Yield(2);
        paint = visible_widget("OverworldToolbar/button:Paint");
      }
      IM_CHECK(paint != 0);
      ctx->ItemClick(paint);
      if (tools_overflow)
        ctx->KeyPress(ImGuiKey_Escape);
      ctx->Yield(2);

      const size_t undo_before = overworld->undo_manager().UndoStackSize();
      ctx->SetRef(terrain.Window);
      ctx->WindowFocus("");
      ctx->Yield(2);
      terrain = ctx->ItemInfo("**/OwMap");
      IM_CHECK(terrain.RectClipped.Contains(cell_center()));
      ctx->MouseSetViewport(terrain.Window);
      ctx->MouseMoveToPos(cell_center());
      ctx->MouseClick(ImGuiMouseButton_Left);
      ctx->Yield(3);
      IM_CHECK_EQ(overworld->undo_manager().UndoStackSize(), undo_before + 1);
      IM_CHECK_EQ(tile_from_loaded(overworld), static_cast<uint16_t>(brush_id));
      IM_CHECK(rom->dirty() || manager->IsCurrentProjectDirty());

      const auto after_png = project_directory / "build-run-canvas-after.png";
      const bool shot_after = queue_capture(after_png);
      (void)shot_before;
      (void)shot_after;

      ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_Z);
      ctx->Yield(2);
      undo_ok =
          tile_from_loaded(overworld) == static_cast<uint16_t>(original_tile);
      IM_CHECK(undo_ok);
      ctx->KeyPress(ImGuiMod_Ctrl | ImGuiMod_Shift | ImGuiKey_Z);
      ctx->Yield(2);
      redo_ok = tile_from_loaded(overworld) == static_cast<uint16_t>(brush_id);
      IM_CHECK(redo_ok);

      if (proposal_edit) {
        IM_CHECK(rom->dirty() || manager->IsCurrentProjectDirty() ||
                 overworld->HasPendingProjectDraftChanges());
        const auto disk_after_edit = read_file(rom_path);
        IM_CHECK(disk_after_edit.has_value());
        IM_CHECK(core::ComputeSourceArtifactSha256(*disk_after_edit) ==
                 config.input_rom_sha256);
        IM_CHECK(tile_from_disk_bytes(*disk_after_edit) ==
                 static_cast<uint16_t>(original_tile));
        const nlohmann::json ready = {
            {"test", "build_run_acceptance/proposal_edit"},
            {"result", "PASS"},
            {"proof", "native editor controls before Save"},
            {"phase", "edit"},
            {"workflow", "proposal_edit"},
            {"proposal_root", config.proposal_root.string()},
            {"proposal_id", proposal_workspace->proposal_id},
            {"project", expected_project.string()},
            {"rom", rom_path.string()},
            {"input_rom_sha256", config.input_rom_sha256},
            {"disk_rom_sha256",
             core::ComputeSourceArtifactSha256(*disk_after_edit)},
            {"loaded_rom_sha256",
             core::ComputeSourceArtifactSha256(rom_view())},
            {"map_id", map_id},
            {"local_x", local_x},
            {"local_y", local_y},
            {"world_x", world_x},
            {"world_y", world_y},
            {"original_tile", original_tile},
            {"brush_id", brush_id},
            {"model_tile", tile_from_loaded(overworld)},
            {"dirty", true},
            {"undo_verified", undo_ok},
            {"redo_verified", redo_ok},
            {"baseline_rom_sha256", proposal_workspace->baseline_rom_sha256}};
        const auto ready_path = project_directory / "proposal-edit-ready.json";
        std::ofstream output(ready_path, std::ios::binary);
        IM_CHECK(output.is_open());
        output << ready.dump(2) << '\n';
        output.close();
        IM_CHECK(!output.fail());
        ctx->LogInfo("Proposal edit ready before Save; receipt: %s",
                     ready_path.string().c_str());
        return;
      }

      for (const auto& cell : extra_cells) {
        IM_CHECK_EQ(tile_from_loaded_at(overworld, cell.world_x, cell.world_y),
                    static_cast<uint16_t>(cell.original));
        // The tile input exists only while the Lookup popup is open, and each
        // successful jump closes the popup.
        const ImGuiID cell_lookup =
            visible_widget("OwBlocksetSelector/button:Lookup");
        IM_CHECK(cell_lookup != 0);
        ctx->ItemClick(cell_lookup);
        ctx->Yield(2);
        const ImGuiID cell_tile_input =
            visible_widget("OwBlocksetSelector/input:TileID");
        IM_CHECK(cell_tile_input != 0);
        char cell_hex[8];
        std::snprintf(cell_hex, sizeof(cell_hex), "%X", cell.brush);
        ctx->ItemInputValue(cell_tile_input, cell_hex);
        ctx->Yield(2);
        IM_CHECK_EQ(overworld->current_tile16_id(), cell.brush);
        overworld->LocateOverworldTile(map_id, cell.world_x, cell.world_y);
        ctx->Yield(3);
        const float size = 16.0f * canvas.global_scale();
        const ImVec2 target(canvas.zero_point().x + canvas.scrolling().x +
                                (cell.world_x + 0.5f) * size,
                            canvas.zero_point().y + canvas.scrolling().y +
                                (cell.world_y + 0.5f) * size);
        ctx->SetRef(terrain.Window);
        ctx->WindowFocus("");
        ctx->Yield(2);
        terrain = ctx->ItemInfo("**/OwMap");
        IM_CHECK(terrain.RectClipped.Contains(target));
        ctx->MouseSetViewport(terrain.Window);
        ctx->MouseMoveToPos(target);
        ctx->MouseClick(ImGuiMouseButton_Left);
        ctx->Yield(3);
        IM_CHECK_EQ(tile_from_loaded_at(overworld, cell.world_x, cell.world_y),
                    static_cast<uint16_t>(cell.brush));
      }

      ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_S);
      const auto save_deadline =
          std::chrono::steady_clock::now() + std::chrono::seconds(30);
      while ((!save_ok) && std::chrono::steady_clock::now() < save_deadline &&
             !ctx->IsError()) {
        ctx->Yield(1);
        save_ok = !rom->dirty() && !manager->IsCurrentProjectDirty() &&
                  !overworld->HasPendingProjectDraftChanges();
      }
      IM_CHECK(save_ok);
      const auto rom_disk_after = read_file(rom_path);
      IM_CHECK(rom_disk_after.has_value());
      const auto disk_tile = tile_from_disk_bytes(*rom_disk_after);
      IM_CHECK(disk_tile.has_value());
      saved_tile = *disk_tile;
      IM_CHECK_EQ(saved_tile, static_cast<uint16_t>(brush_id));
      IM_CHECK(extra_cells_on_disk(*rom_disk_after));
      saved_rom_sha256 = core::ComputeSourceArtifactSha256(*rom_disk_after);
      IM_CHECK(saved_rom_sha256 ==
               core::ComputeSourceArtifactSha256(rom_view()));
    } else if (proposal_edit) {
      IM_CHECK_EQ(tile_from_loaded(overworld), static_cast<uint16_t>(brush_id));
      const auto reopen_png = project_directory / "proposal-reopen-canvas.png";
      (void)queue_capture(reopen_png);
      saved_tile = static_cast<uint16_t>(brush_id);
      saved_rom_sha256 = config.expected_rom_sha256;
      undo_ok = true;
      redo_ok = true;
      save_ok = true;
      const nlohmann::json ready = {
          {"test", "build_run_acceptance/proposal_edit"},
          {"result", "PASS"},
          {"proof", "cold reopen after committed Save"},
          {"phase", "reopen"},
          {"workflow", "proposal_edit"},
          {"proposal_root", config.proposal_root.string()},
          {"proposal_id", proposal_workspace->proposal_id},
          {"project", expected_project.string()},
          {"rom", rom_path.string()},
          {"expected_rom_sha256", config.expected_rom_sha256},
          {"disk_rom_sha256", rom_sha256},
          {"loaded_rom_sha256", loaded_sha256},
          {"map_id", map_id},
          {"local_x", local_x},
          {"local_y", local_y},
          {"world_x", world_x},
          {"world_y", world_y},
          {"brush_id", brush_id},
          {"model_tile", tile_from_loaded(overworld)},
          {"dirty", false},
          {"baseline_rom_sha256", proposal_workspace->baseline_rom_sha256}};
      const auto ready_path = project_directory / "proposal-reopen-ready.json";
      std::ofstream output(ready_path, std::ios::binary);
      IM_CHECK(output.is_open());
      output << ready.dump(2) << '\n';
      output.close();
      IM_CHECK(!output.fail());
      ctx->LogInfo("Proposal reopen ready before Build/Run; receipt: %s",
                   ready_path.string().c_str());
      return;
    } else {
      IM_CHECK_EQ(tile_from_loaded(overworld), prior.value("saved_tile", 0));
      const auto reopen_png = project_directory / "build-run-canvas-reopen.png";
      (void)queue_capture(reopen_png);
      saved_tile = static_cast<uint16_t>(prior.value("saved_tile", 0));
      saved_rom_sha256 = prior.value("rom_sha256", "");
      undo_ok = prior.value("undo_verified", false);
      redo_ok = prior.value("redo_verified", false);
      save_ok = prior.value("save_verified", false);
    }

    terrain = ctx->ItemInfo("**/OwMap");
    ctx->SetRef(terrain.Window);
    ctx->WindowFocus("");
    ctx->Yield(2);

    const auto wait_workflow_success = [&](auto getter) -> bool {
      const auto deadline =
          std::chrono::steady_clock::now() + std::chrono::seconds(120);
      while (std::chrono::steady_clock::now() < deadline && !ctx->IsError()) {
        const auto status = getter();
        if (status.state == ProjectWorkflowState::kFailure)
          return false;
        if (status.state == ProjectWorkflowState::kSuccess)
          return true;
        ctx->Yield(1);
      }
      return false;
    };

    manager->ShowProjectManagement();
    ctx->Yield(3);
    const ImGuiID build_btn = visible_widget("button:Build Project");
    IM_CHECK(build_btn != 0);
    ctx->ItemClick(build_btn);
    IM_CHECK(
        wait_workflow_success([] { return Context::build_workflow_status(); }));
    const auto build_status = Context::build_workflow_status();
    const ImGuiID run_btn = visible_widget("button:Run Project Output");
    IM_CHECK(run_btn != 0);
    ctx->ItemClick(run_btn);
    IM_CHECK(
        wait_workflow_success([] { return Context::run_workflow_status(); }));
    const auto run_status = Context::run_workflow_status();
    const std::string build_output_path =
        current_project->GetAbsolutePath(current_project->build_target);

    const nlohmann::json receipt = {
        {"test", "build_run_acceptance/normal_overworld_paint_build_run"},
        {"result", "PASS"},
        {"proof", "native editor controls"},
        {"phase", phase},
        {"project", expected_project.string()},
        {"rom", rom_path.string()},
        {"rom_sha256", saved_rom_sha256},
        {"loaded_rom_sha256", core::ComputeSourceArtifactSha256(rom_view())},
        {"map_id", map_id},
        {"map_capacity", overworld->overworld().materialized_map_count()},
        {"selector_window", selector_window},
        {"local_x", local_x},
        {"local_y", local_y},
        {"world_x", world_x},
        {"world_y", world_y},
        {"original_tile", original_tile},
        {"brush_id", brush_id},
        {"extra_cells_verified", extra_cells.size()},
        {"saved_tile", saved_tile},
        {"undo_verified", undo_ok},
        {"redo_verified", redo_ok},
        {"save_verified", save_ok},
        {"build_state", editor::ProjectWorkflowStateName(build_status.state)},
        {"build_summary", build_status.summary},
        {"run_state", editor::ProjectWorkflowStateName(run_status.state)},
        {"run_summary", run_status.summary},
        {"build_output_path", build_output_path}};
    const fs::path receipt_path =
        project_directory / (phase == "edit" ? "native-edit-result.json"
                                             : "native-reopen-result.json");
    std::ofstream output(receipt_path, std::ios::binary);
    IM_CHECK(output.is_open());
    output << receipt.dump(2) << '\n';
    output.close();
    IM_CHECK(!output.fail());
    ctx->LogInfo("Build/run native %s PASS; receipt: %s", phase.c_str(),
                 receipt_path.string().c_str());
  };
  ImGuiTestEngine_QueueTest(engine, test, ImGuiTestRunFlags_RunFromCommandLine);
}

// ============================================================================
// Public registration entry point
// ============================================================================

// Read-only GUI coverage for an explicitly selected disposable boat fixture.
// Only input widgets and Preview are exercised; Import/Publish/Save are absent.
static void RegisterProjectGraphicsImportPreviewTest(ImGuiTestEngine* engine) {
#ifdef YAZE_WITH_GRPC
  const char* requested = std::getenv("YAZE_GUI_BOAT_PROJECT");
  const char* pack = std::getenv("YAZE_GUI_BOAT_PACK");
  if (!requested || !*requested || !pack || !*pack)
    return;
  auto& io = ImGuiTestEngine_GetIO(engine);
  io.ConfigLogToTTY = true;
  ImGuiTest* test =
      IM_REGISTER_TEST(engine, "project_graphics", "boat_pack_preview_fields");
  test->TestFunc = [](ImGuiTestContext* ctx) {
    namespace fs = std::filesystem;
    const char* requested = std::getenv("YAZE_GUI_BOAT_PROJECT");
    const char* pack = std::getenv("YAZE_GUI_BOAT_PACK");
    const char* capture = std::getenv("YAZE_GUI_BOAT_CAPTURE");
    IM_CHECK(requested && *requested && pack && *pack && capture && *capture);
    IM_CHECK(fs::path(requested).is_absolute() && fs::path(pack).is_absolute());
    IM_CHECK(fs::path(capture).is_absolute());
    std::error_code ec;
    const auto project_path = fs::canonical(requested, ec);
    IM_CHECK(!ec && project_path.filename() == "boat-import-reopen.yaze");
    const auto pack_path = fs::canonical(pack, ec);
    IM_CHECK(!ec);
    const fs::path capture_path(capture);
    const auto fields_path = capture_path.parent_path() /
                             (capture_path.stem().string() + "-fields.png");
    IM_CHECK(fs::is_directory(capture_path.parent_path()));
    IM_CHECK(!fs::exists(capture_path) && !fs::exists(fields_path));
    const auto read = [](const fs::path& path) -> std::optional<std::string> {
      std::ifstream file(path, std::ios::binary);
      if (!file)
        return std::nullopt;
      std::string bytes{std::istreambuf_iterator<char>(file), {}};
      return file.bad() ? std::nullopt : std::optional<std::string>(bytes);
    };

    editor::EditorManager* manager = nullptr;
    for (int frame = 0; frame < 200 && !manager; ++frame) {
      auto* controller = Application::Instance().GetController();
      manager = controller ? controller->editor_manager() : nullptr;
      if (!manager)
        ctx->Yield(1);
    }
    IM_CHECK(manager != nullptr);
    // Project and Lyra palette loading belong on the normal main frame, not
    // the test coroutine's smaller platform thread stack.
    auto opened = std::make_shared<std::optional<absl::Status>>();
    manager->QueueDeferredAction([manager, project_path, opened] {
      const auto status = manager->OpenRomOrProject(project_path.string());
      if (status.ok()) {
        manager->OpenEditorAndPanelsFromFlags(
            "Overworld", "overworld.canvas,overworld.area_graphics");
      }
      *opened = status;
    });
    for (int frame = 0; frame < 200 && !opened->has_value(); ++frame)
      ctx->Yield(1);
    IM_CHECK(opened->has_value() && opened->value().ok());
    editor::OverworldEditor* overworld = nullptr;
    for (int frame = 0; frame < 200; ++frame) {
      auto* editors = manager->GetCurrentEditorSet();
      overworld = editors ? editors->GetEditorAs<editor::OverworldEditor>(
                                editor::EditorType::kOverworld)
                          : nullptr;
      if (overworld && overworld->overworld().is_loaded())
        break;
      ctx->Yield(1);
    }
    IM_CHECK(overworld && overworld->overworld().is_loaded());
    auto* project = manager->GetCurrentProject();
    IM_CHECK(project && fs::canonical(project->filepath, ec) == project_path &&
             !ec);
    IM_CHECK(project->name.find("disposable") != std::string::npos);
    auto* rom = manager->GetCurrentRom();
    IM_CHECK(rom && rom->is_loaded() && !rom->dirty());
    const auto rom_path = fs::canonical(rom->filename(), ec);
    IM_CHECK(!ec && rom_path.parent_path() == project_path.parent_path());
    IM_CHECK(rom_path.filename() == "boat-import-save-as.sfc");
    const auto rom_before = rom->vector();
    const auto rom_disk_before = read(rom_path);
    const auto project_before = read(project_path);
    IM_CHECK(rom_disk_before && project_before);
    // The area button contains '/', so use its public action to open the
    // modal, then exercise the actual ImGui inputs and Preview button below.
    auto source_opened = std::make_shared<std::optional<absl::Status>>();
    manager->QueueDeferredAction([overworld, source_opened] {
      overworld->SetCurrentMap(0x31);
      auto status = overworld->overworld().EnsureMapBuilt(0x31);
      if (status.ok())
        status = overworld->OpenProjectGraphicsSource();
      *source_opened = status;
    });
    for (int frame = 0; frame < 200 && !source_opened->has_value(); ++frame)
      ctx->Yield(1);
    IM_CHECK(source_opened->has_value() && source_opened->value().ok());
    ctx->Yield(3);
    ctx->SetRef("Edit Project Graphics");
    IM_CHECK(ctx->GetWindowByRef("") != nullptr);
    const auto input = ctx->ItemInfo("**/Logical pack JSON");
    IM_CHECK(input.ID != 0 && input.Window != nullptr);
    ctx->SetRef(input.Window);
    ctx->ItemInputValue(input.ID, pack_path.string().c_str());
    ctx->ItemClick("Load pack");
    ctx->Yield(3);
    struct PaletteInputs {
      const char* id;
      int row;
      const char* first;
      int count;
    };
    const PaletteInputs palettes[] = {
        {"P0", 3, "100", 64}, {"P1", 4, "180", 32}, {"P2", 2, "140", 64}};
    for (const auto& palette : palettes) {
      const std::string scope = std::string(palette.id) + "/";
      IM_CHECK(ctx->ItemExists((scope + "BG palette row").c_str()));
      ctx->ItemInputValue((scope + "BG palette row").c_str(), palette.row);
      ctx->ItemInputValue((scope + "First BG character (hex)").c_str(),
                          palette.first);
      ctx->ItemInputValue((scope + "Owned character count").c_str(),
                          palette.count);
    }
    ctx->ItemInputValue("First Tile16 (hex)", "EEC");
    ctx->ItemInputValue("Owned Tile16 count", 96);
    ctx->ItemInputValue("Area anchor X (Tile16)", 33);
    ctx->ItemInputValue("Area anchor Y (Tile16)", 17);
    ctx->ItemClick("Preview import");
    ctx->Yield(3);
    IM_CHECK(ctx->ItemExists(
        "I reviewed the destination ranges and shared palette records"));

    // The application's test engine has no ScreenCaptureFunc binding. Reuse
    // its existing renderer queue rather than an OS capture or a second backend.
    const auto capture_renderer = [&](const fs::path& path) -> absl::Status {
      auto result =
          std::make_shared<std::optional<absl::StatusOr<ScreenshotArtifact>>>();
      auto* controller = Application::Instance().GetController();
      if (!controller)
        return absl::FailedPreconditionError("No GUI controller");
      controller->RequestScreenshot(
          {.preferred_path = path.string(),
           .format = ScreenshotFormat::kPng,
           .reveal_to_user = false,
           .callback = [result](absl::StatusOr<ScreenshotArtifact> image) {
             *result = std::move(image);
           }});
      for (int frame = 0; frame < 200 && !result->has_value(); ++frame)
        ctx->Yield(1);
      if (!result->has_value())
        return absl::DeadlineExceededError("GUI capture timed out");
      if (!result->value().ok())
        return result->value().status();
      if (result->value()->file_path != path.string() ||
          result->value()->width <= 0 || result->value()->height <= 0)
        return absl::DataLossError(
            "GUI capture did not return the requested image");
      return absl::OkStatus();
    };
    ctx->ScrollToTop(input.Window->ID);
    ctx->Yield(2);
    IM_CHECK(capture_renderer(fields_path).ok());
    ctx->ScrollToItemY(
        "I reviewed the destination ranges and shared palette records");
    ctx->Yield(2);
    IM_CHECK(capture_renderer(capture_path).ok());
    IM_CHECK(fs::is_regular_file(capture_path) &&
             fs::is_regular_file(fields_path));
    ctx->SetRef("Edit Project Graphics");
    ctx->ItemClick("Close (keep draft)");
    ctx->Yield(3);
    const auto* closed_modal = ctx->GetWindowByRef("");
    IM_CHECK(!closed_modal || !closed_modal->Active);
    IM_CHECK(!overworld->HasPendingProjectDraftChanges());
    IM_CHECK(!rom->dirty() && rom->vector() == rom_before);
    IM_CHECK(read(rom_path) == rom_disk_before &&
             read(project_path) == project_before);
    ctx->LogInfo(
        "Boat GUI preview PASS: P0/P1/P2, map31, no import/publish/save; "
        "captures %s and %s",
        capture_path.string().c_str(), fields_path.string().c_str());
  };
  ImGuiTestEngine_QueueTest(engine, test, ImGuiTestRunFlags_RunFromCommandLine);
#else
  (void)engine;  // The maintained renderer screenshot queue requires gRPC.
#endif
}

// Normal-UI proof for binding one planned overworld connection to a live row:
// select through the canvas, bind, Undo/Redo, Save, cold reopen. The fixture
// names a private project; no pending plan is created by this test.
static void RegisterEndpointBindAcceptanceTest(ImGuiTestEngine* engine) {
  const char* requested = std::getenv("YAZE_ENDPOINT_BIND_ACCEPTANCE_PROJECT");
  if (!requested || !*requested)
    return;
  ImGuiTestEngine_GetIO(engine).ConfigLogToTTY = true;
  ImGuiTest* test = IM_REGISTER_TEST(engine, "endpoint_bind_acceptance",
                                     "normal_bind_undo_redo_save_reopen");
  test->TestFunc = [](ImGuiTestContext* ctx) {
    namespace fs = std::filesystem;
    ctx->EngineIO->ConfigWatchdogKillTest = 600.0f;
    const char* requested =
        std::getenv("YAZE_ENDPOINT_BIND_ACCEPTANCE_PROJECT");
    IM_CHECK(requested && *requested);
    IM_CHECK(fs::path(requested).is_absolute());
    std::error_code ec;
    const auto expected_project = fs::canonical(requested, ec);
    IM_CHECK(!ec);
    const auto project_directory = expected_project.parent_path();
    const auto read_file =
        [](const fs::path& path) -> std::optional<std::string> {
      std::ifstream file(path, std::ios::binary);
      if (!file)
        return std::nullopt;
      std::string bytes{std::istreambuf_iterator<char>(file), {}};
      return file.bad() ? std::nullopt
                        : std::optional<std::string>(std::move(bytes));
    };
    const auto fixture_bytes =
        read_file(project_directory / "endpoint-bind-native.json");
    IM_CHECK(fixture_bytes.has_value());
    const auto fixture = nlohmann::json::parse(*fixture_bytes, nullptr, false);
    IM_CHECK(fixture.is_object());
    const std::string phase = fixture.value("phase", "");
    IM_CHECK(phase == "edit" || phase == "reopen");
    if (fixture.value("wait_for_window_observation", false)) {
      const auto observed = project_directory / ("ui-window-observed-" + phase);
      const auto deadline =
          std::chrono::steady_clock::now() + std::chrono::seconds(60);
      while (!fs::exists(observed, ec) && !ec &&
             std::chrono::steady_clock::now() < deadline)
        ctx->Yield(1);
      IM_CHECK(!ec && fs::exists(observed));
    }
    const uint32_t placement_id = fixture.value("placement_id", 0u);
    const int owner_map = fixture.value("owner_map", -1);
    const int locate_map = fixture.value("locate_map", -1);
    const int bind_entrance = fixture.value("bind_entrance", -1);
    const int wrong_entrance = fixture.value("wrong_entrance", -1);
    const int bind_x = fixture.value("bind_x", -1);
    const int bind_y = fixture.value("bind_y", -1);
    IM_CHECK(placement_id != 0 && owner_map >= 0 && locate_map >= 0);
    IM_CHECK(bind_entrance >= 0 && wrong_entrance >= 0);

    editor::EditorManager* manager = nullptr;
    project::YazeProject* current_project = nullptr;
    for (int frame = 0; frame < 200; ++frame) {
      auto* controller = Application::Instance().GetController();
      manager = controller ? controller->editor_manager() : nullptr;
      current_project = manager ? manager->GetCurrentProject() : nullptr;
      if (current_project && current_project->project_opened() &&
          fs::weakly_canonical(current_project->filepath, ec) ==
              expected_project &&
          !ec)
        break;
      ctx->Yield(1);
    }
    IM_CHECK(manager && current_project && current_project->project_opened());
    IM_CHECK(fs::canonical(current_project->filepath, ec) == expected_project &&
             !ec);
    IM_CHECK(current_project->name.find("[Build Run acceptance]") !=
             std::string::npos);
    const auto rom_path = fs::canonical(
        current_project->GetAbsolutePath(current_project->rom_filename), ec);
    IM_CHECK(!ec && rom_path.parent_path() == project_directory);
    IM_CHECK(rom_path.filename() == "editing.sfc");
    auto* rom = manager->GetCurrentRom();
    IM_CHECK(rom && rom->is_loaded());
    IM_CHECK(fs::canonical(rom->filename(), ec) == rom_path && !ec);
    const auto rom_disk = read_file(rom_path);
    IM_CHECK(rom_disk.has_value());
    const auto rom_sha256 = core::ComputeSourceArtifactSha256(*rom_disk);
    const std::string_view rom_view(reinterpret_cast<const char*>(rom->data()),
                                    rom->size());
    const std::string expected_sha256 = fixture.value(
        phase == "edit" ? "input_rom_sha256" : "expected_rom_sha256", "");
    IM_CHECK(!expected_sha256.empty());
    IM_CHECK(rom_sha256 == expected_sha256);
    IM_CHECK(core::ComputeSourceArtifactSha256(rom_view) == expected_sha256);
    IM_CHECK(!rom->dirty() && !manager->IsCurrentProjectDirty());

    const auto find_row = [owner_map](const auto& rows, int entrance_id) {
      int found = -1;
      for (int index = 0; index < static_cast<int>(rows.size()); ++index) {
        const auto& row = rows[index];
        if (row.deleted || row.is_hole_ || row.map_id_ != owner_map ||
            row.entrance_id_ != entrance_id)
          continue;
        if (found != -1)
          return -2;
        found = index;
      }
      return found;
    };
    const auto placement_state =
        [placement_id](
            const auto& metadata) -> std::optional<rom::NativePlacementState> {
      if (!metadata)
        return std::nullopt;
      for (const auto& placement : metadata->placements)
        if (placement.id == placement_id)
          return placement.state;
      return std::nullopt;
    };

    manager->OpenEditorAndPanelsFromFlags("Overworld", "overworld.canvas");
    editor::OverworldEditor* overworld = nullptr;
    for (int frame = 0; frame < 200; ++frame) {
      auto* editors = manager->GetCurrentEditorSet();
      overworld = editors ? editors->GetEditorAs<editor::OverworldEditor>(
                                editor::EditorType::kOverworld)
                          : nullptr;
      if (overworld && overworld->overworld().is_loaded() &&
          ctx->ItemExists("**/OwMap"))
        break;
      ctx->Yield(1);
    }
    IM_CHECK(overworld && overworld->overworld().is_loaded());

    const auto& rows = overworld->overworld().entrances();
    const int bind_row = find_row(rows, bind_entrance);
    const int wrong_row = find_row(rows, wrong_entrance);
    IM_CHECK(bind_row >= 0 && wrong_row >= 0 && bind_row != wrong_row);
    IM_CHECK_EQ(rows[bind_row].x_, bind_x);
    IM_CHECK_EQ(rows[bind_row].y_, bind_y);
    const auto session = manager->GetCurrentSessionId();
    auto& window_manager = manager->window_manager();
    const auto canvas_window =
        window_manager.GetWorkspaceWindowName(session, "overworld.canvas");
    const auto workbench_window = window_manager.GetWorkspaceWindowName(
        session, "overworld.entity_workbench");
    auto& canvas = overworld->ow_map_canvas();
    canvas.set_global_scale(1.0f);
    overworld->LocateOverworldTile(locate_map, rows[bind_row].x_ / 16,
                                   rows[bind_row].y_ / 16);
    ctx->Yield(3);

    ctx->SetRef(canvas_window.c_str());
    auto terrain = ctx->ItemInfo("**/OwMap");
    IM_CHECK(terrain.ID != 0 && terrain.Window != nullptr);
    auto* toasts = manager->toast_manager();
    IM_CHECK(toasts != nullptr);
    if (toasts->pending_count() != 0) {
      ctx->MouseSetViewport(terrain.Window);
      ctx->MouseMoveToPos(terrain.RectClipped.GetCenter());
      const auto deadline =
          std::chrono::steady_clock::now() + std::chrono::seconds(15);
      while (toasts->pending_count() != 0 &&
             std::chrono::steady_clock::now() < deadline && !ctx->IsError())
        ctx->Yield(1);
      IM_CHECK_EQ(toasts->pending_count(), 0);
      ctx->Yield(2);
    }

    auto& widgets = gui::WidgetIdRegistry::Instance();
    const auto visible_widget = [&](const std::string& suffix) -> ImGuiID {
      const std::string tail = "/" + suffix;
      for (const auto& path : widgets.FindWidgets("*" + suffix)) {
        const bool match =
            path == suffix ||
            (path.size() > tail.size() &&
             path.compare(path.size() - tail.size(), tail.size(), tail) == 0);
        const ImGuiID id = match ? widgets.GetWidgetId(path) : 0;
        if (id != 0) {
          const auto info = widgets.GetWidgetInfo(path);
          if (info && !info->window_name.empty())
            ctx->SetRef(info->window_name.c_str());
          if (ctx->ItemExists(id))
            return id;
        }
      }
      return 0;
    };
    ImGuiID select_mode = visible_widget("OverworldToolbar/button:Select");
    const bool tools_overflow = select_mode == 0;
    if (tools_overflow) {
      const ImGuiID tools = visible_widget("OverworldToolbar/button:Tools");
      IM_CHECK(tools != 0);
      ctx->ItemClick(tools);
      ctx->Yield(2);
      select_mode = visible_widget("OverworldToolbar/button:Select");
    }
    IM_CHECK(select_mode != 0);
    ctx->ItemClick(select_mode);
    if (tools_overflow)
      ctx->KeyPress(ImGuiKey_Escape);
    ctx->Yield(2);

    // The workbench stays closed while the canvas is clicked, so a floating
    // panel cannot cover the marker. Right-click selects without opening it.
    const auto right_click_row = [&](int row) {
      const int world_x = rows[row].x_ / 16;
      const int world_y = rows[row].y_ / 16;
      overworld->LocateOverworldTile(locate_map, world_x, world_y);
      ctx->Yield(3);
      ctx->SetRef(canvas_window.c_str());
      terrain = ctx->ItemInfo("**/OwMap");
      ctx->SetRef(terrain.Window);
      ctx->WindowFocus("");
      ctx->Yield(2);
      ctx->SetRef(canvas_window.c_str());
      terrain = ctx->ItemInfo("**/OwMap");
      const float cell = 16.0f * canvas.global_scale();
      const ImVec2 center(canvas.zero_point().x + canvas.scrolling().x +
                              (world_x + 0.5f) * cell,
                          canvas.zero_point().y + canvas.scrolling().y +
                              (world_y + 0.5f) * cell);
      IM_CHECK(terrain.RectClipped.Contains(center));
      ctx->MouseSetViewport(terrain.Window);
      ctx->MouseMoveToPos(center);
      ctx->Yield(3);
      IM_CHECK(ctx->UiContext->HoveredWindow != nullptr);
      IM_CHECK(ctx->UiContext->HoveredWindow->RootWindow ==
               terrain.Window->RootWindow);
      ctx->MouseClick(ImGuiMouseButton_Right);
      ctx->Yield(3);
      ctx->PopupCloseAll();
      ctx->Yield(2);
      IM_CHECK(
          static_cast<const zelda3::GameEntity*>(overworld->current_entity()) ==
          static_cast<const zelda3::GameEntity*>(&rows[row]));
    };
    char bind_button[80];
    std::snprintf(bind_button, sizeof(bind_button),
                  "**/placement_%08X/Bind selected row", placement_id);
    const auto open_workbench = [&]() {
      IM_CHECK(
          window_manager.OpenWindow(session, "overworld.entity_workbench"));
      ctx->Yield(3);
      ctx->SetRef(workbench_window.c_str());
      IM_CHECK(ctx->GetWindowByRef("") != nullptr);
    };
    const auto close_workbench = [&]() {
      IM_CHECK(
          window_manager.CloseWindow(session, "overworld.entity_workbench"));
      ctx->Yield(3);
    };

    nlohmann::json receipt = {
        {"project", expected_project.string()},
        {"phase", phase},
        {"placement_id", placement_id},
        {"bind_row", bind_row},
        {"wrong_row", wrong_row},
    };

    if (phase == "reopen") {
      // A control copy that was never saved stops here.
      IM_CHECK(rows[bind_row].authoring_placement_id ==
               std::optional<uint32_t>(placement_id));
      IM_CHECK(
          placement_state(overworld->overworld().native_authoring_metadata()) ==
          rom::NativePlacementState::kBound);
      IM_CHECK_EQ(rows[bind_row].x_, bind_x);
      IM_CHECK_EQ(rows[bind_row].y_, bind_y);
      IM_CHECK(!overworld->HasPendingNativeEndpointChanges());
      right_click_row(bind_row);
      if (ctx->IsError())
        return;
      open_workbench();
      if (ctx->IsError())
        return;
      IM_CHECK(!ctx->ItemExists(bind_button));
      IM_CHECK(!rom->dirty() && !manager->IsCurrentProjectDirty());
      receipt["rom_sha256"] = rom_sha256;
      receipt["reopen_bound_verified"] = true;
    } else {
      IM_CHECK(!rows[bind_row].authoring_placement_id.has_value());
      IM_CHECK(
          placement_state(overworld->overworld().native_authoring_metadata()) ==
          rom::NativePlacementState::kPending);
      const uint16_t before_map_pos = rows[bind_row].map_pos_;
      right_click_row(wrong_row);
      if (ctx->IsError())
        return;
      open_workbench();
      if (ctx->IsError())
        return;
      IM_CHECK(!ctx->ItemExists(bind_button));
      close_workbench();
      if (ctx->IsError())
        return;
      receipt["wrong_row_refused"] = true;

      right_click_row(bind_row);
      if (ctx->IsError())
        return;
      open_workbench();
      if (ctx->IsError())
        return;
      IM_CHECK(ctx->ItemExists(bind_button));
      const size_t undo_before = overworld->undo_manager().UndoStackSize();
      ctx->ItemClick(bind_button);
      ctx->Yield(3);
      IM_CHECK_EQ(overworld->undo_manager().UndoStackSize(), undo_before + 1);
      const auto is_bound = [&]() {
        return rows[bind_row].authoring_placement_id ==
                   std::optional<uint32_t>(placement_id) &&
               placement_state(
                   overworld->overworld().native_authoring_metadata()) ==
                   rom::NativePlacementState::kBound;
      };
      const auto is_pending = [&]() {
        return !rows[bind_row].authoring_placement_id.has_value() &&
               placement_state(
                   overworld->overworld().native_authoring_metadata()) ==
                   rom::NativePlacementState::kPending;
      };
      IM_CHECK(is_bound());
      IM_CHECK_EQ(rows[bind_row].x_, bind_x);
      IM_CHECK_EQ(rows[bind_row].y_, bind_y);
      IM_CHECK_EQ(rows[bind_row].map_pos_, before_map_pos);
      IM_CHECK(overworld->HasPendingNativeEndpointChanges());
      IM_CHECK(rom->dirty() || manager->IsCurrentProjectDirty());
      close_workbench();
      if (ctx->IsError())
        return;

      ctx->SetRef(canvas_window.c_str());
      terrain = ctx->ItemInfo("**/OwMap");
      ctx->SetRef(terrain.Window);
      ctx->WindowFocus("");
      ctx->Yield(2);
      ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_Z);
      ctx->Yield(2);
      IM_CHECK(is_pending());
      IM_CHECK(!overworld->HasPendingNativeEndpointChanges());
      ctx->KeyPress(ImGuiMod_Ctrl | ImGuiMod_Shift | ImGuiKey_Z);
      ctx->Yield(2);
      IM_CHECK(is_bound());
      receipt["undo_verified"] = true;
      receipt["redo_verified"] = true;

      ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_S);
      bool save_ok = false;
      const auto save_deadline =
          std::chrono::steady_clock::now() + std::chrono::seconds(60);
      while (!save_ok && std::chrono::steady_clock::now() < save_deadline &&
             !ctx->IsError()) {
        ctx->Yield(1);
        save_ok = !rom->dirty() && !manager->IsCurrentProjectDirty() &&
                  !overworld->HasPendingProjectDraftChanges() &&
                  !overworld->HasPendingNativeEndpointChanges();
      }
      IM_CHECK(save_ok);
      const auto rom_after = read_file(rom_path);
      IM_CHECK(rom_after.has_value());
      const std::vector<uint8_t> data(rom_after->begin(), rom_after->end());
      auto disk_rom = std::make_unique<Rom>();
      IM_CHECK(disk_rom->LoadFromData(data).ok());
      auto game_data = std::make_unique<zelda3::GameData>();
      IM_CHECK(zelda3::LoadGameData(*disk_rom, *game_data).ok());
      auto model =
          std::make_unique<zelda3::Overworld>(disk_rom.get(), game_data.get());
      IM_CHECK(model->Load(disk_rom.get()).ok());
      const auto& disk_rows = model->entrances();
      IM_CHECK(bind_row < static_cast<int>(disk_rows.size()));
      IM_CHECK(disk_rows[bind_row].authoring_placement_id ==
               std::optional<uint32_t>(placement_id));
      IM_CHECK_EQ(disk_rows[bind_row].x_, bind_x);
      IM_CHECK_EQ(disk_rows[bind_row].y_, bind_y);
      IM_CHECK(placement_state(model->native_authoring_metadata()) ==
               rom::NativePlacementState::kBound);
      receipt["rom_sha256"] = core::ComputeSourceArtifactSha256(*rom_after);
      IM_CHECK(receipt["rom_sha256"].get<std::string>() != expected_sha256);
      receipt["input_rom_sha256"] = expected_sha256;
      receipt["save_verified"] = true;
    }
    receipt["result"] = "PASS";
    const auto receipt_path =
        project_directory / (phase == "edit" ? "endpoint-edit-result.json"
                                             : "endpoint-reopen-result.json");
    const auto temporary = fs::path(receipt_path.string() + ".part");
    {
      std::ofstream out(temporary, std::ios::binary);
      out << receipt.dump(2) << '\n';
      IM_CHECK(out.good());
    }
    fs::rename(temporary, receipt_path, ec);
    IM_CHECK(!ec);
    ctx->LogInfo("Endpoint bind %s PASS; receipt: %s", phase.c_str(),
                 receipt_path.string().c_str());
  };
  ImGuiTestEngine_QueueTest(engine, test, ImGuiTestRunFlags_RunFromCommandLine);
}

// Private-copy acceptance for item 4: move a door and its return row in one
// Undo step, bind both through the normal workbench, Save and reopen.
static void RegisterEndpointPairMoveAcceptanceTest(ImGuiTestEngine* engine) {
  const char* requested = std::getenv("YAZE_ENDPOINT_PAIR_ACCEPTANCE_PROJECT");
  if (!requested || !*requested)
    return;
  ImGuiTestEngine_GetIO(engine).ConfigLogToTTY = true;
  ImGuiTest* test = IM_REGISTER_TEST(engine, "endpoint_pair_acceptance",
                                     "pair_move_bind_return_save_reopen");
  test->TestFunc = [](ImGuiTestContext* ctx) {
    namespace fs = std::filesystem;
    ctx->EngineIO->ConfigWatchdogKillTest = 600.0f;
    const char* requested =
        std::getenv("YAZE_ENDPOINT_PAIR_ACCEPTANCE_PROJECT");
    IM_CHECK(requested && *requested);
    IM_CHECK(fs::path(requested).is_absolute());
    std::error_code ec;
    const auto expected_project = fs::canonical(requested, ec);
    IM_CHECK(!ec);
    const auto project_directory = expected_project.parent_path();
    const auto read_file =
        [](const fs::path& path) -> std::optional<std::string> {
      std::ifstream file(path, std::ios::binary);
      if (!file)
        return std::nullopt;
      std::string bytes{std::istreambuf_iterator<char>(file), {}};
      return file.bad() ? std::nullopt
                        : std::optional<std::string>(std::move(bytes));
    };
    const auto fixture_bytes =
        read_file(project_directory / "endpoint-pair-native.json");
    IM_CHECK(fixture_bytes.has_value());
    const auto fixture = nlohmann::json::parse(*fixture_bytes, nullptr, false);
    IM_CHECK(fixture.is_object());
    const std::string phase = fixture.value("phase", "");
    IM_CHECK(phase == "edit" || phase == "reopen");
    if (fixture.value("wait_for_window_observation", false)) {
      const auto observed = project_directory / ("ui-window-observed-" + phase);
      const auto deadline =
          std::chrono::steady_clock::now() + std::chrono::seconds(60);
      while (!fs::exists(observed, ec) && !ec &&
             std::chrono::steady_clock::now() < deadline)
        ctx->Yield(1);
      IM_CHECK(!ec && fs::exists(observed));
    }
    const uint32_t door_id = fixture.value("door_placement_id", 0u);
    const uint32_t return_id = fixture.value("return_placement_id", 0u);
    const int door_row = fixture.value("door_row", -1);
    const int return_row = fixture.value("return_row", -1);
    const int door_entrance = fixture.value("door_entrance", -1);
    const int return_room = fixture.value("return_room", -1);
    const int old_locate_map = fixture.value("old_locate_map", -1);
    const int old_owner_map = fixture.value("old_owner_map", -1);
    const int new_page = fixture.value("new_page", -1);
    const int new_owner_map = fixture.value("new_owner_map", -1);
    const int door_x = fixture.value("door_x", -1);
    const int door_y = fixture.value("door_y", -1);
    const int return_x = fixture.value("return_x", -1);
    const int return_y = fixture.value("return_y", -1);
    IM_CHECK(door_id != 0 && return_id != 0 && door_row >= 0 &&
             return_row >= 0);
    IM_CHECK(door_entrance >= 0 && return_room >= 0 && old_locate_map >= 0);
    IM_CHECK(old_owner_map >= 0 && new_page >= 0 && new_owner_map >= 0);
    IM_CHECK(door_x >= 0 && door_y >= 0 && return_x >= 0 && return_y >= 0);

    editor::EditorManager* manager = nullptr;
    project::YazeProject* current_project = nullptr;
    for (int frame = 0; frame < 200; ++frame) {
      auto* controller = Application::Instance().GetController();
      manager = controller ? controller->editor_manager() : nullptr;
      current_project = manager ? manager->GetCurrentProject() : nullptr;
      if (current_project && current_project->project_opened() &&
          fs::weakly_canonical(current_project->filepath, ec) ==
              expected_project &&
          !ec)
        break;
      ctx->Yield(1);
    }
    IM_CHECK(manager && current_project && current_project->project_opened());
    IM_CHECK(fs::canonical(current_project->filepath, ec) == expected_project &&
             !ec);
    IM_CHECK(current_project->name.find("[Build Run acceptance]") !=
             std::string::npos);
    const auto rom_path = fs::canonical(
        current_project->GetAbsolutePath(current_project->rom_filename), ec);
    IM_CHECK(!ec && rom_path.parent_path() == project_directory);
    IM_CHECK(rom_path.filename() == "editing.sfc");
    auto* rom = manager->GetCurrentRom();
    IM_CHECK(rom && rom->is_loaded());
    IM_CHECK(fs::canonical(rom->filename(), ec) == rom_path && !ec);
    const auto rom_disk = read_file(rom_path);
    IM_CHECK(rom_disk.has_value());
    const auto rom_sha256 = core::ComputeSourceArtifactSha256(*rom_disk);
    const std::string expected_sha256 = fixture.value(
        phase == "edit" ? "input_rom_sha256" : "expected_rom_sha256", "");
    IM_CHECK(!expected_sha256.empty());
    IM_CHECK(rom_sha256 == expected_sha256);
    IM_CHECK(!rom->dirty() && !manager->IsCurrentProjectDirty());

    const auto state_of =
        [](const auto& metadata,
           uint32_t id) -> std::optional<rom::NativePlacementState> {
      if (!metadata)
        return std::nullopt;
      for (const auto& placement : metadata->placements)
        if (placement.id == id)
          return placement.state;
      return std::nullopt;
    };

    manager->OpenEditorAndPanelsFromFlags("Overworld", "overworld.canvas");
    editor::OverworldEditor* overworld = nullptr;
    for (int frame = 0; frame < 200; ++frame) {
      auto* editors = manager->GetCurrentEditorSet();
      overworld = editors ? editors->GetEditorAs<editor::OverworldEditor>(
                                editor::EditorType::kOverworld)
                          : nullptr;
      if (overworld && overworld->overworld().is_loaded() &&
          ctx->ItemExists("**/OwMap"))
        break;
      ctx->Yield(1);
    }
    IM_CHECK(overworld && overworld->overworld().is_loaded());

    const auto& rows = overworld->overworld().entrances();
    const auto& exits = *overworld->overworld().exits();
    IM_CHECK(door_row < static_cast<int>(rows.size()));
    IM_CHECK(return_row < static_cast<int>(exits.size()));
    IM_CHECK_EQ(static_cast<int>(rows[door_row].entrance_id_), door_entrance);
    IM_CHECK_EQ(static_cast<int>(exits[return_row].room_id_), return_room);

    const auto session = manager->GetCurrentSessionId();
    auto& window_manager = manager->window_manager();
    const auto canvas_window =
        window_manager.GetWorkspaceWindowName(session, "overworld.canvas");
    const auto workbench_window = window_manager.GetWorkspaceWindowName(
        session, "overworld.entity_workbench");
    auto& canvas = overworld->ow_map_canvas();
    canvas.set_global_scale(1.0f);
    overworld->LocateOverworldTile(phase == "edit" ? old_locate_map : new_page,
                                   rows[door_row].x_ / 16,
                                   rows[door_row].y_ / 16);
    ctx->Yield(3);

    ctx->SetRef(canvas_window.c_str());
    auto terrain = ctx->ItemInfo("**/OwMap");
    IM_CHECK(terrain.ID != 0 && terrain.Window != nullptr);
    auto* toasts = manager->toast_manager();
    IM_CHECK(toasts != nullptr);
    if (toasts->pending_count() != 0) {
      ctx->MouseSetViewport(terrain.Window);
      ctx->MouseMoveToPos(terrain.RectClipped.GetCenter());
      const auto deadline =
          std::chrono::steady_clock::now() + std::chrono::seconds(15);
      while (toasts->pending_count() != 0 &&
             std::chrono::steady_clock::now() < deadline && !ctx->IsError())
        ctx->Yield(1);
      IM_CHECK_EQ(toasts->pending_count(), 0);
      ctx->Yield(2);
    }

    auto& widgets = gui::WidgetIdRegistry::Instance();
    const auto visible_widget = [&](const std::string& suffix) -> ImGuiID {
      const std::string tail = "/" + suffix;
      for (const auto& path : widgets.FindWidgets("*" + suffix)) {
        const bool match =
            path == suffix ||
            (path.size() > tail.size() &&
             path.compare(path.size() - tail.size(), tail.size(), tail) == 0);
        const ImGuiID id = match ? widgets.GetWidgetId(path) : 0;
        if (id != 0) {
          const auto info = widgets.GetWidgetInfo(path);
          if (info && !info->window_name.empty())
            ctx->SetRef(info->window_name.c_str());
          if (ctx->ItemExists(id))
            return id;
        }
      }
      return 0;
    };
    ImGuiID select_mode = visible_widget("OverworldToolbar/button:Select");
    const bool tools_overflow = select_mode == 0;
    if (tools_overflow) {
      const ImGuiID tools = visible_widget("OverworldToolbar/button:Tools");
      IM_CHECK(tools != 0);
      ctx->ItemClick(tools);
      ctx->Yield(2);
      select_mode = visible_widget("OverworldToolbar/button:Select");
    }
    IM_CHECK(select_mode != 0);
    ctx->ItemClick(select_mode);
    if (tools_overflow)
      ctx->KeyPress(ImGuiKey_Escape);
    ctx->Yield(2);

    const auto right_click_entity = [&](int locate_map, int x, int y,
                                        const zelda3::GameEntity* entity) {
      const int world_x = x / 16;
      const int world_y = y / 16;
      overworld->LocateOverworldTile(locate_map, world_x, world_y);
      ctx->Yield(3);
      ctx->SetRef(canvas_window.c_str());
      terrain = ctx->ItemInfo("**/OwMap");
      ctx->SetRef(terrain.Window);
      ctx->WindowFocus("");
      ctx->Yield(2);
      ctx->SetRef(canvas_window.c_str());
      terrain = ctx->ItemInfo("**/OwMap");
      const float cell = 16.0f * canvas.global_scale();
      const ImVec2 center(canvas.zero_point().x + canvas.scrolling().x +
                              (world_x + 0.5f) * cell,
                          canvas.zero_point().y + canvas.scrolling().y +
                              (world_y + 0.5f) * cell);
      IM_CHECK(terrain.RectClipped.Contains(center));
      ctx->MouseSetViewport(terrain.Window);
      ctx->MouseMoveToPos(center);
      ctx->Yield(3);
      IM_CHECK(ctx->UiContext->HoveredWindow != nullptr);
      IM_CHECK(ctx->UiContext->HoveredWindow->RootWindow ==
               terrain.Window->RootWindow);
      ctx->MouseClick(ImGuiMouseButton_Right);
      ctx->Yield(3);
      ctx->PopupCloseAll();
      ctx->Yield(2);
      IM_CHECK(static_cast<const zelda3::GameEntity*>(
                   overworld->current_entity()) == entity);
    };
    char door_bind[80];
    std::snprintf(door_bind, sizeof(door_bind),
                  "**/placement_%08X/Bind selected row", door_id);
    char return_bind[80];
    std::snprintf(return_bind, sizeof(return_bind),
                  "**/placement_%08X/Bind selected row", return_id);
    char move_button[96];
    std::snprintf(move_button, sizeof(move_button),
                  "**/move_%08X_%08X/Move with return row", door_id, return_id);
    const auto open_workbench = [&]() {
      IM_CHECK(
          window_manager.OpenWindow(session, "overworld.entity_workbench"));
      ctx->Yield(3);
      ctx->SetRef(workbench_window.c_str());
      IM_CHECK(ctx->GetWindowByRef("") != nullptr);
    };
    const auto close_workbench = [&]() {
      IM_CHECK(
          window_manager.CloseWindow(session, "overworld.entity_workbench"));
      ctx->Yield(3);
    };
    const auto focus_canvas = [&]() {
      ctx->SetRef(canvas_window.c_str());
      terrain = ctx->ItemInfo("**/OwMap");
      ctx->SetRef(terrain.Window);
      ctx->WindowFocus("");
      ctx->Yield(2);
    };
    const auto rows_moved = [&]() {
      const auto& door = rows[door_row];
      const auto& back = exits[return_row];
      return door.map_id_ == new_owner_map && door.x_ == door_x &&
             door.y_ == door_y && back.map_id_ == new_owner_map &&
             back.x_ == return_x && back.y_ == return_y &&
             back.x_player_ == return_x && back.y_player_ == return_y;
    };

    nlohmann::json receipt = {
        {"project", expected_project.string()},
        {"phase", phase},
        {"door_row", door_row},
        {"return_row", return_row},
        {"new_page", new_page},
    };

    if (phase == "reopen") {
      // A control copy that was never saved stops here.
      IM_CHECK(rows[door_row].authoring_placement_id ==
               std::optional<uint32_t>(door_id));
      IM_CHECK(exits[return_row].authoring_placement_id ==
               std::optional<uint32_t>(return_id));
      IM_CHECK(rows_moved());
      const auto& metadata = overworld->overworld().native_authoring_metadata();
      IM_CHECK(state_of(metadata, door_id) ==
               rom::NativePlacementState::kBound);
      IM_CHECK(state_of(metadata, return_id) ==
               rom::NativePlacementState::kBound);
      IM_CHECK(!overworld->HasPendingNativeEndpointChanges());
      right_click_entity(new_page, door_x, door_y, &rows[door_row]);
      if (ctx->IsError())
        return;
      open_workbench();
      if (ctx->IsError())
        return;
      IM_CHECK(!ctx->ItemExists(door_bind));
      IM_CHECK(!ctx->ItemExists(move_button));
      close_workbench();
      if (ctx->IsError())
        return;
      right_click_entity(new_page, return_x, return_y, &exits[return_row]);
      if (ctx->IsError())
        return;
      open_workbench();
      if (ctx->IsError())
        return;
      IM_CHECK(!ctx->ItemExists(return_bind));
      IM_CHECK(!rom->dirty() && !manager->IsCurrentProjectDirty());
      receipt["rom_sha256"] = rom_sha256;
      receipt["reopen_bound_verified"] = true;
    } else {
      const auto door_start = rows[door_row];
      const auto back_start = exits[return_row];
      IM_CHECK_EQ(door_start.map_id_, old_owner_map);
      IM_CHECK(!door_start.authoring_placement_id.has_value());
      IM_CHECK(!back_start.authoring_placement_id.has_value());
      const auto rows_original = [&]() {
        const auto& door = rows[door_row];
        const auto& back = exits[return_row];
        return door.map_id_ == door_start.map_id_ && door.x_ == door_start.x_ &&
               door.y_ == door_start.y_ &&
               door.map_pos_ == door_start.map_pos_ &&
               back.map_id_ == back_start.map_id_ && back.x_ == back_start.x_ &&
               back.y_ == back_start.y_ &&
               back.x_scroll_ == back_start.x_scroll_ &&
               back.y_scroll_ == back_start.y_scroll_;
      };

      right_click_entity(old_locate_map, door_start.x_, door_start.y_,
                         &rows[door_row]);
      if (ctx->IsError())
        return;
      open_workbench();
      if (ctx->IsError())
        return;
      IM_CHECK(ctx->ItemExists(move_button));
      const size_t undo_before = overworld->undo_manager().UndoStackSize();
      ctx->ItemClick(move_button);
      ctx->Yield(3);
      IM_CHECK_EQ(overworld->undo_manager().UndoStackSize(), undo_before + 1);
      IM_CHECK(rows_moved());
      close_workbench();
      if (ctx->IsError())
        return;

      focus_canvas();
      ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_Z);
      ctx->Yield(2);
      IM_CHECK(rows_original());
      ctx->KeyPress(ImGuiMod_Ctrl | ImGuiMod_Shift | ImGuiKey_Z);
      ctx->Yield(2);
      IM_CHECK(rows_moved());
      receipt["move_undo_redo_verified"] = true;

      right_click_entity(new_page, door_x, door_y, &rows[door_row]);
      if (ctx->IsError())
        return;
      open_workbench();
      if (ctx->IsError())
        return;
      IM_CHECK(ctx->ItemExists(door_bind));
      ctx->ItemClick(door_bind);
      ctx->Yield(3);
      IM_CHECK(rows[door_row].authoring_placement_id ==
               std::optional<uint32_t>(door_id));
      close_workbench();
      if (ctx->IsError())
        return;

      right_click_entity(new_page, return_x, return_y, &exits[return_row]);
      if (ctx->IsError())
        return;
      open_workbench();
      if (ctx->IsError())
        return;
      IM_CHECK(ctx->ItemExists(return_bind));
      const size_t bind_undo = overworld->undo_manager().UndoStackSize();
      ctx->ItemClick(return_bind);
      ctx->Yield(3);
      IM_CHECK_EQ(overworld->undo_manager().UndoStackSize(), bind_undo + 1);
      IM_CHECK(exits[return_row].authoring_placement_id ==
               std::optional<uint32_t>(return_id));
      close_workbench();
      if (ctx->IsError())
        return;
      receipt["return_bound_through_ui"] = true;

      focus_canvas();
      ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_Z);
      ctx->Yield(2);
      IM_CHECK(!exits[return_row].authoring_placement_id.has_value());
      IM_CHECK(state_of(overworld->overworld().native_authoring_metadata(),
                        return_id) == rom::NativePlacementState::kPending);
      ctx->KeyPress(ImGuiMod_Ctrl | ImGuiMod_Shift | ImGuiKey_Z);
      ctx->Yield(2);
      IM_CHECK(exits[return_row].authoring_placement_id ==
               std::optional<uint32_t>(return_id));
      receipt["return_undo_redo_verified"] = true;

      ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_S);
      bool save_ok = false;
      const auto save_deadline =
          std::chrono::steady_clock::now() + std::chrono::seconds(60);
      while (!save_ok && std::chrono::steady_clock::now() < save_deadline &&
             !ctx->IsError()) {
        ctx->Yield(1);
        save_ok = !rom->dirty() && !manager->IsCurrentProjectDirty() &&
                  !overworld->HasPendingProjectDraftChanges() &&
                  !overworld->HasPendingNativeEndpointChanges();
      }
      IM_CHECK(save_ok);
      const auto rom_after = read_file(rom_path);
      IM_CHECK(rom_after.has_value());
      const std::vector<uint8_t> data(rom_after->begin(), rom_after->end());
      auto disk_rom = std::make_unique<Rom>();
      IM_CHECK(disk_rom->LoadFromData(data).ok());
      auto game_data = std::make_unique<zelda3::GameData>();
      IM_CHECK(zelda3::LoadGameData(*disk_rom, *game_data).ok());
      auto model =
          std::make_unique<zelda3::Overworld>(disk_rom.get(), game_data.get());
      IM_CHECK(model->Load(disk_rom.get()).ok());
      const auto& disk_door = model->entrances()[door_row];
      const auto& disk_back = (*model->exits())[return_row];
      IM_CHECK(disk_door.authoring_placement_id ==
               std::optional<uint32_t>(door_id));
      IM_CHECK(disk_back.authoring_placement_id ==
               std::optional<uint32_t>(return_id));
      IM_CHECK_EQ(disk_door.map_id_, new_owner_map);
      IM_CHECK_EQ(disk_door.x_, door_x);
      IM_CHECK_EQ(disk_door.y_, door_y);
      IM_CHECK_EQ(disk_back.map_id_, new_owner_map);
      IM_CHECK_EQ(disk_back.x_, return_x);
      IM_CHECK_EQ(disk_back.y_, return_y);
      receipt["rom_sha256"] = core::ComputeSourceArtifactSha256(*rom_after);
      IM_CHECK(receipt["rom_sha256"].get<std::string>() != expected_sha256);
      receipt["input_rom_sha256"] = expected_sha256;
      receipt["save_verified"] = true;
    }
    receipt["result"] = "PASS";
    const auto receipt_path =
        project_directory / (phase == "edit" ? "endpoint-edit-result.json"
                                             : "endpoint-reopen-result.json");
    const auto temporary = fs::path(receipt_path.string() + ".part");
    {
      std::ofstream out(temporary, std::ios::binary);
      out << receipt.dump(2) << '\n';
      IM_CHECK(out.good());
    }
    fs::rename(temporary, receipt_path, ec);
    IM_CHECK(!ec);
    ctx->LogInfo("Endpoint pair %s PASS; receipt: %s", phase.c_str(),
                 receipt_path.string().c_str());
  };
  ImGuiTestEngine_QueueTest(engine, test, ImGuiTestRunFlags_RunFromCommandLine);
}

static void RegisterUnifiedCanvasPhase1AcceptanceTest(ImGuiTestEngine* engine) {
  const char* out_dir_env = std::getenv("YAZE_UNIFIED_CANVAS_P1_ACCEPTANCE");
  if (!out_dir_env || !*out_dir_env)
    return;
  ImGuiTestEngine_GetIO(engine).ConfigLogToTTY = true;
  ImGuiTest* test = IM_REGISTER_TEST(engine, "unified_canvas_p1_acceptance",
                                     "single_unified_hover_b0_readonly");
  test->TestFunc = [](ImGuiTestContext* ctx) {
    namespace fs = std::filesystem;
    ctx->EngineIO->ConfigWatchdogKillTest = 600.0f;
    const char* out_dir_env = std::getenv("YAZE_UNIFIED_CANVAS_P1_ACCEPTANCE");
    IM_CHECK(out_dir_env && *out_dir_env);
    std::error_code ec;
    const fs::path out_dir(out_dir_env);
    fs::create_directories(out_dir, ec);
    IM_CHECK(!ec);

    const auto read_file =
        [](const fs::path& path) -> std::optional<std::string> {
      std::ifstream file(path, std::ios::binary);
      if (!file)
        return std::nullopt;
      std::string bytes{std::istreambuf_iterator<char>(file), {}};
      return file.bad() ? std::nullopt
                        : std::optional<std::string>(std::move(bytes));
    };

    Controller* controller = nullptr;
    editor::EditorManager* manager = nullptr;
    project::YazeProject* current_project = nullptr;
    editor::OverworldEditor* overworld = nullptr;
    for (int frame = 0; frame < 300; ++frame) {
      controller = Application::Instance().GetController();
      manager = controller ? controller->editor_manager() : nullptr;
      current_project = manager ? manager->GetCurrentProject() : nullptr;
      auto* editors = manager ? manager->GetCurrentEditorSet() : nullptr;
      overworld = editors ? editors->GetEditorAs<editor::OverworldEditor>(
                                editor::EditorType::kOverworld)
                          : nullptr;
      if (current_project && current_project->project_opened() && overworld &&
          overworld->overworld().is_loaded() && ctx->ItemExists("**/OwMap")) {
        break;
      }
      ctx->Yield(1);
    }
    IM_CHECK(controller && manager && current_project &&
             current_project->project_opened());
    IM_CHECK(overworld && overworld->overworld().is_loaded());
    IM_CHECK(current_project->filepath.find("oracle-of-secrets-scratch") !=
             std::string::npos);

    auto* rom = manager->GetCurrentRom();
    IM_CHECK(rom && rom->is_loaded());
    const auto rom_path = fs::canonical(
        current_project->GetAbsolutePath(current_project->rom_filename), ec);
    IM_CHECK(!ec);
    const auto rom_bytes_before = read_file(rom_path);
    IM_CHECK(rom_bytes_before.has_value());
    const std::string rom_sha256_before =
        core::ComputeSourceArtifactSha256(*rom_bytes_before);
    IM_CHECK(!rom->dirty() && !manager->IsCurrentProjectDirty());
    IM_CHECK_EQ(overworld->DisplayedMapCount(), 192);
    IM_CHECK(!overworld->IsUnifiedCanvas());

    const auto session = manager->GetCurrentSessionId();
    auto& window_manager = manager->window_manager();
    const auto canvas_window =
        window_manager.GetWorkspaceWindowName(session, "overworld.canvas");
    auto* toasts = manager->toast_manager();
    IM_CHECK(toasts != nullptr);

    auto wait_toasts_clear = [&]() {
      const auto deadline =
          std::chrono::steady_clock::now() + std::chrono::seconds(10);
      while (toasts->pending_count() != 0 &&
             std::chrono::steady_clock::now() < deadline && !ctx->IsError()) {
        ctx->Yield(2);
      }
    };

    auto& widgets = gui::WidgetIdRegistry::Instance();
    const auto visible_widget = [&](const std::string& suffix) -> ImGuiID {
      const std::string tail = "/" + suffix;
      for (const auto& path : widgets.FindWidgets("*" + suffix)) {
        const bool match =
            path == suffix ||
            (path.size() > tail.size() &&
             path.compare(path.size() - tail.size(), tail.size(), tail) == 0);
        const ImGuiID id = match ? widgets.GetWidgetId(path) : 0;
        if (id != 0) {
          const auto info = widgets.GetWidgetInfo(path);
          if (info && !info->window_name.empty())
            ctx->SetRef(info->window_name.c_str());
          if (ctx->ItemExists(id))
            return id;
        }
      }
      return 0;
    };

    struct ShotState {
      bool done = false;
      absl::StatusOr<test::ScreenshotArtifact> result =
          absl::InternalError("uninitialized");
    };
    const auto take_shot = [&](const std::string& filename) -> fs::path {
      const fs::path dest = out_dir / filename;
      auto state = std::make_shared<ShotState>();
      Controller::ScreenshotRequest req;
      req.preferred_path = dest.string();
      req.window_title = "";
      req.format = test::ScreenshotFormat::kPng;
      req.reveal_to_user = false;
      req.callback = [state](absl::StatusOr<test::ScreenshotArtifact> res) {
        state->result = std::move(res);
        state->done = true;
      };
      controller->RequestScreenshot(req);
      for (int i = 0; i < 60 && !state->done && !ctx->IsError(); ++i) {
        ctx->Yield(1);
      }
      if (!state->done) {
        IM_ERRORF("Screenshot %s timed out", filename.c_str());
        return fs::path{};
      }
      if (!state->result.ok()) {
        IM_ERRORF("Screenshot %s failed: %s", filename.c_str(),
                  std::string(state->result.status().message()).c_str());
        return fs::path{};
      }
      return fs::path(state->result->file_path);
    };

    ctx->SetRef(canvas_window.c_str());
    auto terrain = ctx->ItemInfo("**/OwMap");
    IM_CHECK(terrain.ID != 0 && terrain.Window != nullptr);
    ctx->SetRef(terrain.Window);
    ctx->WindowFocus("");
    ctx->Yield(3);

    auto park_cursor_off_canvas = [&]() {
      ctx->SetRef(canvas_window.c_str());
      terrain = ctx->ItemInfo("**/OwMap");
      IM_CHECK(terrain.Window != nullptr);
      ctx->MouseSetViewport(terrain.Window);
      ctx->MouseMoveToPos(
          ImVec2(terrain.Window->Pos.x + 8.0f, terrain.Window->Pos.y + 8.0f));
      ctx->Yield(3);
    };

    // 1. Single mode baseline capture (default layout, map 0x00, 100% scale).
    overworld->ResetOverworldView();
    overworld->JumpToMap(0x00);
    park_cursor_off_canvas();
    wait_toasts_clear();
    ctx->Yield(30);
    const fs::path single_shot = take_shot("single_candidate.png");

    // 2. Switch to Unified layout (moved off the main toolbar into Tools ->
    // Canvas Layout) & capture full overview.
    overworld->SetCanvasLayoutMode(editor::OverworldCanvasLayoutMode::kUnified);
    ctx->Yield(4);
    IM_CHECK(overworld->IsUnifiedCanvas());
    park_cursor_off_canvas();
    ctx->Yield(
        85);  // Allow all 192 maps (4 builds/frame = 48 frames) + GPU upload.
    const float fit_scale = overworld->ow_map_canvas().global_scale();
    IM_CHECK(fit_scale > 0.0f && fit_scale < 0.5f);
    const fs::path overview_shot = take_shot("unified_overview.png");

    // 3. Hover tail page $B0 in Unified mode (starting adjacent on $A9).
    auto& canvas = overworld->ow_map_canvas();
    canvas.set_global_scale(0.5f);
    overworld->JumpToMap(0xA9);
    ctx->Yield(15);
    IM_CHECK_EQ(overworld->current_map_id(), 0xA9);
    ctx->SetRef(canvas_window.c_str());
    terrain = ctx->ItemInfo("**/OwMap");
    IM_CHECK(terrain.ID != 0 && terrain.Window != nullptr);
    const ImVec2 b0_origin = overworld->GetCanvasLayout().MapOrigin(0xB0);
    const ImVec2 b0_screen(canvas.zero_point().x + canvas.scrolling().x +
                               (b0_origin.x + 256.0f) * canvas.global_scale(),
                           canvas.zero_point().y + canvas.scrolling().y +
                               (b0_origin.y + 256.0f) * canvas.global_scale());
    IM_CHECK(terrain.RectClipped.Contains(b0_screen));
    ctx->MouseSetViewport(terrain.Window);
    ctx->MouseMoveToPos(b0_screen);
    ctx->Yield(8);
    IM_CHECK_EQ(overworld->hovered_map_id(), 0xB0);
    IM_CHECK_EQ(overworld->current_map_id(), 0xB0);
    IM_CHECK_EQ(overworld->current_world_id(), 2);
    const int hovered_b0_map = overworld->hovered_map_id();
    const fs::path hover_b0_shot = take_shot("unified_hover_b0.png");

    // 4. Scroll to Dark World block via toolbar DW button in Unified mode.
    park_cursor_off_canvas();
    const ImGuiID dw_btn = visible_widget("OverworldToolbar/world:1");
    IM_CHECK(dw_btn != 0);
    ctx->ItemClick(dw_btn);
    ctx->Yield(25);
    IM_CHECK_EQ(overworld->current_world_id(), 1);
    const fs::path dw_shot = take_shot("unified_dw_block.png");

    const auto rom_bytes_after = read_file(rom_path);
    IM_CHECK(rom_bytes_after.has_value());
    const std::string rom_sha256_after =
        core::ComputeSourceArtifactSha256(*rom_bytes_after);
    IM_CHECK(rom_sha256_after == rom_sha256_before);

    nlohmann::json receipt = {
        {"result", "PASS"},
        {"project_path", current_project->filepath},
        {"rom_path", rom_path.string()},
        {"rom_sha256_before", rom_sha256_before},
        {"rom_sha256_after", rom_sha256_after},
        {"displayed_map_count", overworld->DisplayedMapCount()},
        {"unified_fit_scale", fit_scale},
        {"hover_b0_map", hovered_b0_map},
        {"screenshots",
         {
             {"single_candidate", single_shot.string()},
             {"unified_overview", overview_shot.string()},
             {"unified_hover_b0", hover_b0_shot.string()},
             {"unified_dw_block", dw_shot.string()},
         }},
    };
    const fs::path receipt_path = out_dir / "acceptance_receipt.json";
    const fs::path tmp_receipt = out_dir / "acceptance_receipt.json.part";
    {
      std::ofstream out(tmp_receipt, std::ios::binary);
      out << receipt.dump(2) << '\n';
      IM_CHECK(out.good());
    }
    fs::rename(tmp_receipt, receipt_path, ec);
    IM_CHECK(!ec);
    ctx->LogInfo("Unified Canvas overview acceptance PASS; receipt: %s",
                 receipt_path.string().c_str());
    manager->Quit();
  };
  ImGuiTestEngine_QueueTest(engine, test, ImGuiTestRunFlags_RunFromCommandLine);
}

static void RegisterUnifiedCanvasPhase2SaveTest(ImGuiTestEngine* engine) {
  const char* out_dir_env = std::getenv("YAZE_UNIFIED_CANVAS_P2_SAVE");
  if (!out_dir_env || !*out_dir_env)
    return;
  ImGuiTestEngine_GetIO(engine).ConfigLogToTTY = true;
  ImGuiTest* test = IM_REGISTER_TEST(engine, "unified_canvas_p2_save",
                                     "unified_writes_undo_and_save");
  test->TestFunc = [](ImGuiTestContext* ctx) {
    namespace fs = std::filesystem;
    ctx->EngineIO->ConfigWatchdogKillTest = 600.0f;
    const char* out_dir_env = std::getenv("YAZE_UNIFIED_CANVAS_P2_SAVE");
    IM_CHECK(out_dir_env && *out_dir_env);
    std::error_code ec;
    const fs::path out_dir(out_dir_env);
    fs::create_directories(out_dir, ec);
    IM_CHECK(!ec);

    const auto read_file =
        [](const fs::path& path) -> std::optional<std::string> {
      std::ifstream file(path, std::ios::binary);
      if (!file)
        return std::nullopt;
      std::string bytes{std::istreambuf_iterator<char>(file), {}};
      return file.bad() ? std::nullopt
                        : std::optional<std::string>(std::move(bytes));
    };

    Controller* controller = nullptr;
    editor::EditorManager* manager = nullptr;
    project::YazeProject* current_project = nullptr;
    editor::OverworldEditor* overworld = nullptr;
    for (int frame = 0; frame < 300; ++frame) {
      controller = Application::Instance().GetController();
      manager = controller ? controller->editor_manager() : nullptr;
      current_project = manager ? manager->GetCurrentProject() : nullptr;
      auto* editors = manager ? manager->GetCurrentEditorSet() : nullptr;
      overworld = editors ? editors->GetEditorAs<editor::OverworldEditor>(
                                editor::EditorType::kOverworld)
                          : nullptr;
      if (current_project && current_project->project_opened() && overworld &&
          overworld->overworld().is_loaded() && ctx->ItemExists("**/OwMap")) {
        break;
      }
      ctx->Yield(1);
    }
    IM_CHECK(controller && manager && current_project &&
             current_project->project_opened());
    IM_CHECK(overworld && overworld->overworld().is_loaded());
    IM_CHECK(current_project->filepath.find("oracle-of-secrets-scratch") !=
             std::string::npos);

    auto* rom = manager->GetCurrentRom();
    IM_CHECK(rom && rom->is_loaded());
    const auto rom_path = fs::canonical(
        current_project->GetAbsolutePath(current_project->rom_filename), ec);
    IM_CHECK(!ec);
    const auto rom_bytes_before = read_file(rom_path);
    IM_CHECK(rom_bytes_before.has_value());
    const std::string rom_sha256_before =
        core::ComputeSourceArtifactSha256(*rom_bytes_before);
    IM_CHECK(!rom->dirty() && !manager->IsCurrentProjectDirty());
    IM_CHECK(!overworld->IsUnifiedCanvas());

    const auto session = manager->GetCurrentSessionId();
    auto& window_manager = manager->window_manager();
    const auto canvas_window =
        window_manager.GetWorkspaceWindowName(session, "overworld.canvas");
    auto* toasts = manager->toast_manager();
    IM_CHECK(toasts != nullptr);
    auto wait_toasts_clear = [&]() {
      const auto deadline =
          std::chrono::steady_clock::now() + std::chrono::seconds(10);
      while (toasts->pending_count() != 0 &&
             std::chrono::steady_clock::now() < deadline && !ctx->IsError()) {
        ctx->Yield(2);
      }
    };

    auto& widgets = gui::WidgetIdRegistry::Instance();
    const auto visible_widget = [&](const std::string& suffix) -> ImGuiID {
      const std::string tail = "/" + suffix;
      for (const auto& path : widgets.FindWidgets("*" + suffix)) {
        const bool match =
            path == suffix ||
            (path.size() > tail.size() &&
             path.compare(path.size() - tail.size(), tail.size(), tail) == 0);
        const ImGuiID id = match ? widgets.GetWidgetId(path) : 0;
        if (id != 0) {
          const auto info = widgets.GetWidgetInfo(path);
          if (info && !info->window_name.empty())
            ctx->SetRef(info->window_name.c_str());
          if (ctx->ItemExists(id))
            return id;
        }
      }
      return 0;
    };

    struct ShotState {
      bool done = false;
      absl::StatusOr<test::ScreenshotArtifact> result =
          absl::InternalError("uninitialized");
    };
    const auto take_shot = [&](const std::string& filename) -> fs::path {
      const fs::path dest = out_dir / filename;
      auto state = std::make_shared<ShotState>();
      Controller::ScreenshotRequest req;
      req.preferred_path = dest.string();
      req.window_title = "";
      req.format = test::ScreenshotFormat::kPng;
      req.reveal_to_user = false;
      req.callback = [state](absl::StatusOr<test::ScreenshotArtifact> res) {
        state->result = std::move(res);
        state->done = true;
      };
      controller->RequestScreenshot(req);
      for (int i = 0; i < 60 && !state->done && !ctx->IsError(); ++i) {
        ctx->Yield(1);
      }
      if (!state->done || !state->result.ok()) {
        IM_ERRORF("Screenshot %s failed", filename.c_str());
        return fs::path{};
      }
      return fs::path(state->result->file_path);
    };

    ctx->SetRef(canvas_window.c_str());
    auto terrain = ctx->ItemInfo("**/OwMap");
    IM_CHECK(terrain.ID != 0 && terrain.Window != nullptr);
    ctx->SetRef(terrain.Window);
    ctx->WindowFocus("");
    ctx->Yield(3);

    auto park_cursor_off_canvas = [&]() {
      ctx->SetRef(canvas_window.c_str());
      terrain = ctx->ItemInfo("**/OwMap");
      IM_CHECK(terrain.Window != nullptr);
      ctx->MouseSetViewport(terrain.Window);
      ctx->MouseMoveToPos(
          ImVec2(terrain.Window->Pos.x + 8.0f, terrain.Window->Pos.y + 8.0f));
      ctx->Yield(3);
    };

    // 1. Capture Single-mode tip screenshot on map $00 (100% scale).
    overworld->ResetOverworldView();
    overworld->JumpToMap(0x00);
    park_cursor_off_canvas();
    wait_toasts_clear();
    ctx->Yield(30);
    const fs::path single_tip_shot = take_shot("single_tip.png");

    // 2. Switch to Unified layout (moved off the main toolbar into Tools ->
    // Canvas Layout).
    overworld->SetCanvasLayoutMode(editor::OverworldCanvasLayoutMode::kUnified);
    ctx->Yield(6);
    IM_CHECK(overworld->IsUnifiedCanvas());

    auto& canvas = overworld->ow_map_canvas();
    const auto is_fortress_map = [](int map_id) {
      return map_id == 0x4B || map_id == 0x4C || map_id == 0x53 ||
             map_id == 0x54 || map_id == 0x9C;
    };

    // Helper: click a map-local cell (tx, ty) in Unified mode with DRAW_TILE.
    const auto paint_unified_cell = [&](int map_id, int tx, int ty,
                                        uint16_t* out_before,
                                        uint16_t* out_after) {
      IM_CHECK(!is_fortress_map(map_id));
      canvas.set_global_scale(1.0f);
      overworld->JumpToMap(map_id);
      ctx->Yield(12);
      const auto cell_before = overworld->ReadLiveMapCell(map_id, tx, ty);
      IM_CHECK(cell_before.ok());
      *out_before = *cell_before;
      const uint16_t target_tile = (*cell_before == 0x0001) ? 0x0002 : 0x0001;
      overworld->RequestTile16Selection(target_tile);
      overworld->SetEditingMode(editor::EditingMode::DRAW_TILE);
      ctx->Yield(3);

      ctx->SetRef(canvas_window.c_str());
      terrain = ctx->ItemInfo("**/OwMap");
      ctx->SetRef(terrain.Window);
      ctx->WindowFocus("");
      ctx->Yield(2);
      const ImVec2 map_origin = overworld->GetCanvasLayout().MapOrigin(map_id);
      const ImVec2 cell_screen(
          canvas.zero_point().x + canvas.scrolling().x +
              (map_origin.x + (tx + 0.5f) * 16.0f) * canvas.global_scale(),
          canvas.zero_point().y + canvas.scrolling().y +
              (map_origin.y + (ty + 0.5f) * 16.0f) * canvas.global_scale());
      IM_CHECK(terrain.RectClipped.Contains(cell_screen));
      ctx->MouseSetViewport(terrain.Window);
      ctx->MouseMoveToPos(cell_screen);
      ctx->Yield(2);
      ctx->MouseClick(ImGuiMouseButton_Left);
      ctx->Yield(4);

      const auto cell_after = overworld->ReadLiveMapCell(map_id, tx, ty);
      IM_CHECK(cell_after.ok());
      IM_CHECK_EQ(*cell_after, target_tile);
      *out_after = *cell_after;
    };

    // 3. Paint one tile on LW ($00), one on DW ($40), one on Special ($80).
    uint16_t lw_before = 0, lw_after = 0;
    uint16_t dw_before = 0, dw_after = 0;
    uint16_t sw_before = 0, sw_after = 0;
    paint_unified_cell(0x00, 6, 6, &lw_before, &lw_after);
    paint_unified_cell(0x40, 6, 6, &dw_before, &dw_after);
    paint_unified_cell(0x80, 6, 6, &sw_before, &sw_after);

    // 4. Paint one extra edit on LW ($00) cell (10, 10) and Undo it before save.
    uint16_t undo_before = 0, undo_painted = 0;
    paint_unified_cell(0x00, 10, 10, &undo_before, &undo_painted);
    IM_CHECK_NE(undo_before, undo_painted);
    const auto undo_status = overworld->Undo();
    IM_CHECK(undo_status.ok());
    ctx->Yield(4);
    const auto undo_reverted = overworld->ReadLiveMapCell(0x00, 10, 10);
    IM_CHECK(undo_reverted.ok());
    IM_CHECK_EQ(*undo_reverted, undo_before);

    // 5. Drag one sprite in Unified mode on a safe non-Fortress map.
    overworld->SetEditingMode(editor::EditingMode::MOUSE);
    overworld->SetEntityEditMode(editor::EntityEditMode::SPRITES);
    ctx->Yield(3);

    const int phase = overworld->game_state();
    auto& sprites = *overworld->overworld().mutable_sprites(phase);
    size_t chosen_row = sprites.size();
    int target_dx = 0, target_dy = 0;
    const int kCandidateDeltas[4][2] = {{16, 0}, {-16, 0}, {0, 16}, {0, -16}};
    for (size_t i = 0; i < sprites.size(); ++i) {
      auto& sp = sprites[i];
      if (sp.deleted() || is_fortress_map(sp.map_id()) || sp.map_id() >= 0xA0)
        continue;
      const int local_x = sp.x() % 512;
      const int local_y = sp.y() % 512;
      if (local_x < 48 || local_x > 448 || local_y < 48 || local_y > 448)
        continue;
      bool shadowed = false;
      for (size_t j = 0; j < sprites.size(); ++j) {
        if (j != i && !sprites[j].deleted() &&
            sprites[j].map_id() == sp.map_id() &&
            std::abs(sprites[j].x() - sp.x()) <= 32 &&
            std::abs(sprites[j].y() - sp.y()) <= 32) {
          shadowed = true;
          break;
        }
      }
      if (shadowed)
        continue;
      for (const auto& delta : kCandidateDeltas) {
        auto draft = sp;
        draft.set_x(sp.x() + delta[0]);
        draft.set_y(sp.y() + delta[1]);
        if (overworld->ValidateSpriteEdit(&sp, draft).ok()) {
          chosen_row = i;
          target_dx = delta[0];
          target_dy = delta[1];
          break;
        }
      }
      if (chosen_row < sprites.size())
        break;
    }
    IM_CHECK(chosen_row < sprites.size());
    auto& moved_sprite = sprites[chosen_row];
    const int sprite_map = moved_sprite.map_id();
    const int sprite_id = moved_sprite.id();
    const int sprite_x_before = moved_sprite.x();
    const int sprite_y_before = moved_sprite.y();
    const int sprite_world =
        editor::OverworldCanvasLayout::WorldForMap(sprite_map);
    const int screen_map = editor::OverworldCanvasLayout::MapIdFromLocal(
        sprite_world, sprite_x_before / 512, sprite_y_before / 512);
    IM_CHECK(!is_fortress_map(screen_map));

    canvas.set_global_scale(1.0f);
    overworld->JumpToMap(screen_map);
    ctx->Yield(12);
    ctx->SetRef(canvas_window.c_str());
    terrain = ctx->ItemInfo("**/OwMap");
    ctx->SetRef(terrain.Window);
    ctx->WindowFocus("");
    ctx->Yield(2);

    const ImVec2 block_origin =
        overworld->GetCanvasLayout().BlockOrigin(sprite_world);
    const ImVec2 sp_start(
        canvas.zero_point().x + canvas.scrolling().x +
            (block_origin.x + sprite_x_before + 8.0f) * canvas.global_scale(),
        canvas.zero_point().y + canvas.scrolling().y +
            (block_origin.y + sprite_y_before + 8.0f) * canvas.global_scale());
    const ImVec2 sp_end(sp_start.x + target_dx * canvas.global_scale(),
                        sp_start.y + target_dy * canvas.global_scale());
    IM_CHECK(terrain.RectClipped.Contains(sp_start));
    IM_CHECK(terrain.RectClipped.Contains(sp_end));

    ctx->MouseSetViewport(terrain.Window);
    ctx->MouseMoveToPos(sp_start);
    ctx->Yield(3);
    ctx->MouseDown(ImGuiMouseButton_Left);
    ctx->Yield(2);
    ctx->MouseMoveToPos(sp_end);
    ctx->Yield(3);
    ctx->MouseUp(ImGuiMouseButton_Left);
    ctx->Yield(4);

    IM_CHECK_EQ(moved_sprite.x(), sprite_x_before + target_dx);
    IM_CHECK_EQ(moved_sprite.y(), sprite_y_before + target_dy);
    const int sprite_x_after = moved_sprite.x();
    const int sprite_y_after = moved_sprite.y();
    const fs::path unified_edited_shot = take_shot("unified_p2_edited.png");

    // 6. Save through the real EditorManager session save path.
    manager->ConfirmRomWrite();
    const auto save_status =
        manager->SaveCurrentSession(/*allow_dialogs=*/false);
    ctx->Yield(4);
    if (!save_status.ok()) {
      IM_ERRORF("SaveCurrentSession failed: %s",
                save_status.ToString().c_str());
      return;
    }
    IM_CHECK(!rom->dirty());

    const auto rom_bytes_after = read_file(rom_path);
    IM_CHECK(rom_bytes_after.has_value());
    const std::string rom_sha256_after =
        core::ComputeSourceArtifactSha256(*rom_bytes_after);
    IM_CHECK_NE(rom_sha256_after, rom_sha256_before);

    nlohmann::json receipt = {
        {"result", "PASS"},
        {"project_path", current_project->filepath},
        {"rom_path", rom_path.string()},
        {"rom_sha256_before", rom_sha256_before},
        {"rom_sha256_after", rom_sha256_after},
        {"lw_edit",
         {{"map_id", 0x00},
          {"x", 6},
          {"y", 6},
          {"before", lw_before},
          {"after", lw_after}}},
        {"dw_edit",
         {{"map_id", 0x40},
          {"x", 6},
          {"y", 6},
          {"before", dw_before},
          {"after", dw_after}}},
        {"sw_edit",
         {{"map_id", 0x80},
          {"x", 6},
          {"y", 6},
          {"before", sw_before},
          {"after", sw_after}}},
        {"undone_edit",
         {{"map_id", 0x00},
          {"x", 10},
          {"y", 10},
          {"before", undo_before},
          {"painted_then_undone", undo_painted}}},
        {"sprite_move",
         {{"phase", phase},
          {"row", chosen_row},
          {"map_id", sprite_map},
          {"screen_map", screen_map},
          {"sprite_id", sprite_id},
          {"x_before", sprite_x_before},
          {"y_before", sprite_y_before},
          {"x_after", sprite_x_after},
          {"y_after", sprite_y_after}}},
        {"screenshots",
         {{"single_tip", single_tip_shot.string()},
          {"unified_edited", unified_edited_shot.string()}}},
    };
    const fs::path receipt_path = out_dir / "p2_save_receipt.json";
    const fs::path tmp_receipt = out_dir / "p2_save_receipt.json.part";
    {
      std::ofstream out(tmp_receipt, std::ios::binary);
      out << receipt.dump(2) << '\n';
      IM_CHECK(out.good());
    }
    fs::rename(tmp_receipt, receipt_path, ec);
    IM_CHECK(!ec);
    ctx->LogInfo("Unified Canvas Phase 2 save PASS; receipt: %s",
                 receipt_path.string().c_str());
    manager->Quit();
  };
  ImGuiTestEngine_QueueTest(engine, test, ImGuiTestRunFlags_RunFromCommandLine);
}

static void RegisterUnifiedCanvasPhase2ReopenTest(ImGuiTestEngine* engine) {
  const char* out_dir_env = std::getenv("YAZE_UNIFIED_CANVAS_P2_REOPEN");
  if (!out_dir_env || !*out_dir_env)
    return;
  ImGuiTestEngine_GetIO(engine).ConfigLogToTTY = true;
  ImGuiTest* test = IM_REGISTER_TEST(engine, "unified_canvas_p2_reopen",
                                     "single_reopen_readback");
  test->TestFunc = [](ImGuiTestContext* ctx) {
    namespace fs = std::filesystem;
    ctx->EngineIO->ConfigWatchdogKillTest = 600.0f;
    const char* out_dir_env = std::getenv("YAZE_UNIFIED_CANVAS_P2_REOPEN");
    IM_CHECK(out_dir_env && *out_dir_env);
    std::error_code ec;
    const fs::path out_dir(out_dir_env);

    const auto read_file =
        [](const fs::path& path) -> std::optional<std::string> {
      std::ifstream file(path, std::ios::binary);
      if (!file)
        return std::nullopt;
      std::string bytes{std::istreambuf_iterator<char>(file), {}};
      return file.bad() ? std::nullopt
                        : std::optional<std::string>(std::move(bytes));
    };

    const auto save_receipt_bytes = read_file(out_dir / "p2_save_receipt.json");
    IM_CHECK(save_receipt_bytes.has_value());
    const auto expected = nlohmann::json::parse(*save_receipt_bytes);

    Controller* controller = nullptr;
    editor::EditorManager* manager = nullptr;
    project::YazeProject* current_project = nullptr;
    editor::OverworldEditor* overworld = nullptr;
    for (int frame = 0; frame < 300; ++frame) {
      controller = Application::Instance().GetController();
      manager = controller ? controller->editor_manager() : nullptr;
      current_project = manager ? manager->GetCurrentProject() : nullptr;
      auto* editors = manager ? manager->GetCurrentEditorSet() : nullptr;
      overworld = editors ? editors->GetEditorAs<editor::OverworldEditor>(
                                editor::EditorType::kOverworld)
                          : nullptr;
      if (current_project && current_project->project_opened() && overworld &&
          overworld->overworld().is_loaded() && ctx->ItemExists("**/OwMap")) {
        break;
      }
      ctx->Yield(1);
    }
    IM_CHECK(controller && manager && current_project &&
             current_project->project_opened());
    IM_CHECK(overworld && overworld->overworld().is_loaded());
    IM_CHECK(current_project->filepath.find("oracle-of-secrets-scratch") !=
             std::string::npos);
    // Default reopen mode must be Single world.
    IM_CHECK(!overworld->IsUnifiedCanvas());

    const auto rom_path = fs::canonical(
        current_project->GetAbsolutePath(current_project->rom_filename), ec);
    IM_CHECK(!ec);
    const auto rom_bytes = read_file(rom_path);
    IM_CHECK(rom_bytes.has_value());
    const std::string rom_sha256_reopened =
        core::ComputeSourceArtifactSha256(*rom_bytes);
    IM_CHECK_EQ(rom_sha256_reopened,
                expected.at("rom_sha256_after").get<std::string>());

    const auto lw_cell = overworld->ReadLiveMapCell(0x00, 6, 6);
    const auto dw_cell = overworld->ReadLiveMapCell(0x40, 6, 6);
    const auto sw_cell = overworld->ReadLiveMapCell(0x80, 6, 6);
    const auto undone_cell = overworld->ReadLiveMapCell(0x00, 10, 10);
    IM_CHECK(lw_cell.ok() && dw_cell.ok() && sw_cell.ok() && undone_cell.ok());
    IM_CHECK_EQ(*lw_cell, expected["lw_edit"]["after"].get<uint16_t>());
    IM_CHECK_EQ(*dw_cell, expected["dw_edit"]["after"].get<uint16_t>());
    IM_CHECK_EQ(*sw_cell, expected["sw_edit"]["after"].get<uint16_t>());
    IM_CHECK_EQ(*undone_cell,
                expected["undone_edit"]["before"].get<uint16_t>());
    IM_CHECK_NE(*undone_cell,
                expected["undone_edit"]["painted_then_undone"].get<uint16_t>());

    const int phase = expected["sprite_move"]["phase"].get<int>();
    const int sp_map = expected["sprite_move"]["map_id"].get<int>();
    const int sp_id = expected["sprite_move"]["sprite_id"].get<int>();
    const int sp_x = expected["sprite_move"]["x_after"].get<int>();
    const int sp_y = expected["sprite_move"]["y_after"].get<int>();
    bool found_moved_sprite = false;
    for (const auto& sp : overworld->overworld().sprites(phase)) {
      if (!sp.deleted() && sp.map_id() == sp_map && sp.id() == sp_id &&
          sp.x() == sp_x && sp.y() == sp_y) {
        found_moved_sprite = true;
        break;
      }
    }
    IM_CHECK(found_moved_sprite);

    struct ShotState {
      bool done = false;
      absl::StatusOr<test::ScreenshotArtifact> result =
          absl::InternalError("uninitialized");
    };
    const auto take_shot = [&](const std::string& filename) -> fs::path {
      const fs::path dest = out_dir / filename;
      auto state = std::make_shared<ShotState>();
      Controller::ScreenshotRequest req;
      req.preferred_path = dest.string();
      req.window_title = "";
      req.format = test::ScreenshotFormat::kPng;
      req.reveal_to_user = false;
      req.callback = [state](absl::StatusOr<test::ScreenshotArtifact> res) {
        state->result = std::move(res);
        state->done = true;
      };
      controller->RequestScreenshot(req);
      for (int i = 0; i < 60 && !state->done && !ctx->IsError(); ++i) {
        ctx->Yield(1);
      }
      if (!state->done || !state->result.ok()) {
        IM_ERRORF("Screenshot %s failed", filename.c_str());
        return fs::path{};
      }
      return fs::path(state->result->file_path);
    };

    overworld->ResetOverworldView();
    overworld->JumpToMap(0x00);
    ctx->Yield(25);
    const fs::path shot_lw = take_shot("reopen_single_lw_00.png");

    overworld->JumpToMap(0x40);
    ctx->Yield(25);
    const fs::path shot_dw = take_shot("reopen_single_dw_40.png");

    overworld->JumpToMap(0x80);
    ctx->Yield(25);
    const fs::path shot_sw = take_shot("reopen_single_sw_80.png");

    overworld->JumpToMap(expected["sprite_move"]["screen_map"].get<int>());
    ctx->Yield(25);
    const fs::path shot_sp = take_shot("reopen_single_sprite.png");

    nlohmann::json receipt = {
        {"result", "PASS"},
        {"single_mode_on_reopen", !overworld->IsUnifiedCanvas()},
        {"rom_sha256_reopened", rom_sha256_reopened},
        {"lw_00_6_6", *lw_cell},
        {"dw_40_6_6", *dw_cell},
        {"sw_80_6_6", *sw_cell},
        {"undone_00_10_10", *undone_cell},
        {"found_moved_sprite", found_moved_sprite},
        {"screenshots",
         {{"lw_00", shot_lw.string()},
          {"dw_40", shot_dw.string()},
          {"sw_80", shot_sw.string()},
          {"sprite_map", shot_sp.string()}}},
    };
    const fs::path receipt_path = out_dir / "p2_reopen_receipt.json";
    const fs::path tmp_receipt = out_dir / "p2_reopen_receipt.json.part";
    {
      std::ofstream out(tmp_receipt, std::ios::binary);
      out << receipt.dump(2) << '\n';
      IM_CHECK(out.good());
    }
    fs::rename(tmp_receipt, receipt_path, ec);
    IM_CHECK(!ec);
    ctx->LogInfo("Unified Canvas Phase 2 reopen PASS; receipt: %s",
                 receipt_path.string().c_str());
    manager->Quit();
  };
  ImGuiTestEngine_QueueTest(engine, test, ImGuiTestRunFlags_RunFromCommandLine);
}

static void RegisterLyraNativePropsSaveTest(ImGuiTestEngine* engine) {
  const char* out_dir_env = std::getenv("YAZE_LYRA_NATIVE_PROPS_SAVE");
  if (!out_dir_env || !*out_dir_env)
    return;
  ImGuiTestEngine_GetIO(engine).ConfigLogToTTY = true;
  ImGuiTest* test = IM_REGISTER_TEST(engine, "lyra_native_props_save",
                                     "copy_2f_apply_b7_save");
  test->TestFunc = [](ImGuiTestContext* ctx) {
    namespace fs = std::filesystem;
    ctx->EngineIO->ConfigWatchdogKillTest = 600.0f;
    const char* out_dir_env = std::getenv("YAZE_LYRA_NATIVE_PROPS_SAVE");
    IM_CHECK(out_dir_env && *out_dir_env);
    std::error_code ec;
    const fs::path out_dir(out_dir_env);
    fs::create_directories(out_dir, ec);
    IM_CHECK(!ec);

    const auto read_file =
        [](const fs::path& path) -> std::optional<std::string> {
      std::ifstream file(path, std::ios::binary);
      if (!file)
        return std::nullopt;
      std::string bytes{std::istreambuf_iterator<char>(file), {}};
      return file.bad() ? std::nullopt
                        : std::optional<std::string>(std::move(bytes));
    };

    Controller* controller = nullptr;
    editor::EditorManager* manager = nullptr;
    project::YazeProject* current_project = nullptr;
    editor::OverworldEditor* overworld = nullptr;
    for (int frame = 0; frame < 300; ++frame) {
      controller = Application::Instance().GetController();
      manager = controller ? controller->editor_manager() : nullptr;
      current_project = manager ? manager->GetCurrentProject() : nullptr;
      auto* editors = manager ? manager->GetCurrentEditorSet() : nullptr;
      overworld = editors ? editors->GetEditorAs<editor::OverworldEditor>(
                                editor::EditorType::kOverworld)
                          : nullptr;
      if (current_project && current_project->project_opened() && overworld &&
          overworld->overworld().is_loaded() && ctx->ItemExists("**/OwMap")) {
        break;
      }
      ctx->Yield(1);
    }
    IM_CHECK(controller && manager && current_project &&
             current_project->project_opened());
    IM_CHECK(overworld && overworld->overworld().is_loaded());
    IM_CHECK(current_project->filepath.find("oracle-of-secrets-scratch") !=
             std::string::npos);

    auto* rom = manager->GetCurrentRom();
    IM_CHECK(rom && rom->is_loaded());
    const auto rom_path = fs::canonical(
        current_project->GetAbsolutePath(current_project->rom_filename), ec);
    IM_CHECK(!ec);
    const auto rom_bytes_before = read_file(rom_path);
    IM_CHECK(rom_bytes_before.has_value());
    const std::string rom_sha256_before =
        core::ComputeSourceArtifactSha256(*rom_bytes_before);

    struct ShotState {
      bool done = false;
      absl::StatusOr<test::ScreenshotArtifact> result =
          absl::InternalError("uninitialized");
    };
    const auto take_shot = [&](const std::string& filename) -> fs::path {
      const fs::path dest = out_dir / filename;
      auto state = std::make_shared<ShotState>();
      Controller::ScreenshotRequest req;
      req.preferred_path = dest.string();
      req.window_title = "";
      req.format = test::ScreenshotFormat::kPng;
      req.reveal_to_user = false;
      req.callback = [state](absl::StatusOr<test::ScreenshotArtifact> res) {
        state->result = std::move(res);
        state->done = true;
      };
      controller->RequestScreenshot(req);
      for (int i = 0; i < 60 && !state->done && !ctx->IsError(); ++i) {
        ctx->Yield(1);
      }
      if (!state->done || !state->result.ok()) {
        IM_ERRORF("Screenshot %s failed", filename.c_str());
        return fs::path{};
      }
      return fs::path(state->result->file_path);
    };

    manager->OpenEditorAndPanelsFromFlags(
        "Overworld",
        "overworld.canvas,overworld.properties,overworld.tile16_selector");
    ctx->Yield(10);
    if (!overworld->map_pinned()) {
      overworld->ToggleMapLock();
    }

    auto& widgets = gui::WidgetIdRegistry::Instance();

    // 1. Control check on $2F (native prefix $00-$9F): sidebar AreaGfx is
    // enabled; toolbar Graphics is hidden when custom-sheet-per-map mode is
    // active, while Palette stays visible and enabled.
    overworld->JumpToMap(0x2F);
    ctx->Yield(20);
    const auto prefix_sidebar_gfx =
        widgets.GetWidgetInfo("OverworldSidebar/field:AreaGfx");
    const auto prefix_toolbar_gfx =
        widgets.GetWidgetInfo("OverworldToolbar/field:Graphics");
    const auto prefix_toolbar_pal =
        widgets.GetWidgetInfo("OverworldToolbar/field:Palette");
    const auto* prefix_map = overworld->overworld().overworld_map(0x2F);
    const bool prefix_uses_custom_sheets =
        prefix_map != nullptr &&
        prefix_map->roomset_source() ==
            zelda3::OverworldRoomsetSource::kCustomTileGroups;
    IM_CHECK(prefix_sidebar_gfx.has_value() && prefix_sidebar_gfx->enabled);
    if (prefix_uses_custom_sheets) {
      IM_CHECK(!prefix_toolbar_gfx.has_value());
    } else {
      IM_CHECK(prefix_toolbar_gfx.has_value() && prefix_toolbar_gfx->enabled);
    }
    IM_CHECK(prefix_toolbar_pal.has_value() && prefix_toolbar_pal->enabled);
    const fs::path shot_prefix_2f = take_shot("prefix_2F_control.png");

    // 2. Select free Small Special World map $B7 (34 unique island/shore tiles; not in {$A0, $A1, $A8, $A9}).
    constexpr int kTargetMap = 0xB7;
    overworld->JumpToMap(kTargetMap);
    ctx->Yield(20);

    const auto tail_sidebar_gfx =
        widgets.GetWidgetInfo("OverworldSidebar/field:AreaGfx");
    const auto tail_toolbar_gfx =
        widgets.GetWidgetInfo("OverworldToolbar/field:Graphics");
    const auto tail_toolbar_pal =
        widgets.GetWidgetInfo("OverworldToolbar/field:Palette");
    IM_CHECK(tail_sidebar_gfx.has_value() && !tail_sidebar_gfx->enabled);
    IM_CHECK(!tail_toolbar_gfx.has_value());
    IM_CHECK(tail_toolbar_pal.has_value() && tail_toolbar_pal->enabled);

    const auto* target_map = overworld->overworld().overworld_map(kTargetMap);
    const auto* a8_map = overworld->overworld().overworld_map(0xA8);
    IM_CHECK(target_map != nullptr && a8_map != nullptr);
    std::array<int, 8> target_sheets_before{};
    std::array<int, 8> a8_sheets{};
    for (int i = 0; i < 8; ++i) {
      target_sheets_before[i] = target_map->custom_tileset(i);
      a8_sheets[i] = a8_map->custom_tileset(i);
    }
    const int target_palette_before = target_map->area_palette();
    const int a8_palette = a8_map->area_palette();
    const fs::path shot_target_before = take_shot("tail_B7_before.png");

    // 3. Native source map 2F -> Copy graphics settings -> Apply Properties.
    const auto properties_window =
        manager->window_manager().GetWorkspaceWindowName(
            manager->GetCurrentSessionId(), "overworld.properties");
    ctx->SetRef(properties_window.c_str());
    IM_CHECK(ctx->GetWindowByRef("") != nullptr);
    ctx->WindowFocus("");
    ctx->Yield(4);

    const ImGuiID src_input_id =
        widgets.GetWidgetId("LyraMapProperties/input:NativeSourceMap");
    const ImGuiID copy_btn_id =
        widgets.GetWidgetId("LyraMapProperties/button:CopyGraphics");
    const ImGuiID apply_btn_id =
        widgets.GetWidgetId("LyraMapProperties/button:Apply");
    IM_CHECK(src_input_id != 0 && copy_btn_id != 0 && apply_btn_id != 0);

    const auto src_item = ctx->ItemInfo(src_input_id);
    IM_CHECK(src_item.Window != nullptr);
    ctx->SetRef(src_item.Window);
    ctx->WindowFocus("");
    ctx->Yield(2);

    ctx->ItemInputValue(src_input_id, "2F");
    ctx->Yield(4);
    ctx->ItemClick(copy_btn_id);
    ctx->Yield(4);
    ctx->ItemClick(apply_btn_id);
    ctx->Yield(12);

    const std::string toast_msg = overworld->lyra_canvas_.last_toast_message();
    IM_CHECK(toast_msg.find("$B7") != std::string::npos);
    IM_CHECK(toast_msg.find("entries 6") != std::string::npos);
    IM_CHECK(toast_msg.find("31") != std::string::npos);

    std::array<int, 8> target_sheets_after{};
    for (int i = 0; i < 8; ++i) {
      target_sheets_after[i] = target_map->custom_tileset(i);
    }
    const int target_palette_after = target_map->area_palette();
    const std::array<int, 8> kExpected2F = {0x3A, 0x3B, 0x3C, 0x3D,
                                            0x2B, 0x2C, 0x3E, 0x5B};
    IM_CHECK(target_sheets_after == kExpected2F);
    IM_CHECK_EQ(target_palette_after, 0x1A);
    IM_CHECK(target_sheets_after == a8_sheets);
    IM_CHECK_EQ(target_palette_after, a8_palette);
    IM_CHECK(rom->dirty());

    const fs::path shot_target_after = take_shot("tail_B7_after_apply.png");

    // Verify Undo/Redo round-trip in live GUI session before saving.
    IM_CHECK(overworld->Undo().ok());
    ctx->Yield(4);
    IM_CHECK_EQ(target_map->custom_tileset(4), target_sheets_before[4]);
    IM_CHECK_EQ(target_map->area_palette(), target_palette_before);
    IM_CHECK(!rom->dirty());

    IM_CHECK(overworld->Redo().ok());
    ctx->Yield(6);
    IM_CHECK_EQ(target_map->custom_tileset(4), 0x2B);
    IM_CHECK_EQ(target_map->custom_tileset(5), 0x2C);
    IM_CHECK_EQ(target_map->area_palette(), 0x1A);
    IM_CHECK(rom->dirty());

    // 4. Save through real EditorManager session save path.
    manager->ConfirmRomWrite();
    const auto save_status =
        manager->SaveCurrentSession(/*allow_dialogs=*/false);
    ctx->Yield(4);
    if (!save_status.ok()) {
      IM_ERRORF("SaveCurrentSession failed: %s",
                save_status.ToString().c_str());
      return;
    }
    IM_CHECK(!rom->dirty());

    const auto rom_bytes_after = read_file(rom_path);
    IM_CHECK(rom_bytes_after.has_value());
    const std::string rom_sha256_after =
        core::ComputeSourceArtifactSha256(*rom_bytes_after);
    IM_CHECK_NE(rom_sha256_after, rom_sha256_before);

    nlohmann::json receipt = {
        {"result", "PASS"},
        {"project_path", current_project->filepath},
        {"rom_path", rom_path.string()},
        {"rom_sha256_before", rom_sha256_before},
        {"rom_sha256_after", rom_sha256_after},
        {"target_map", kTargetMap},
        {"source_map", 0x2F},
        {"area_gfx_enabled_on_2F",
         prefix_sidebar_gfx->enabled && prefix_toolbar_gfx->enabled},
        {"area_gfx_disabled_on_B7",
         !tail_sidebar_gfx->enabled && !tail_toolbar_gfx->enabled},
        {"b7_before",
         {{"sheets", target_sheets_before},
          {"palette_set", target_palette_before}}},
        {"b7_after",
         {{"sheets", target_sheets_after},
          {"palette_set", target_palette_after}}},
        {"a8_reference", {{"sheets", a8_sheets}, {"palette_set", a8_palette}}},
        {"matches_a8_hand_write", target_sheets_after == a8_sheets &&
                                      target_palette_after == a8_palette},
        {"toast_message", toast_msg},
        {"screenshots",
         {{"prefix_2f", shot_prefix_2f.string()},
          {"b7_before", shot_target_before.string()},
          {"b7_after", shot_target_after.string()}}},
    };
    const fs::path receipt_path = out_dir / "q226_save_receipt.json";
    const fs::path tmp_receipt = out_dir / "q226_save_receipt.json.part";
    {
      std::ofstream out(tmp_receipt, std::ios::binary);
      out << receipt.dump(2) << '\n';
      IM_CHECK(out.good());
    }
    fs::rename(tmp_receipt, receipt_path, ec);
    IM_CHECK(!ec);
    ctx->LogInfo("QUEUE226 save PASS; receipt: %s",
                 receipt_path.string().c_str());
    manager->Quit();
  };
  ImGuiTestEngine_QueueTest(engine, test, ImGuiTestRunFlags_RunFromCommandLine);
}

static void RegisterLyraNativePropsReopenTest(ImGuiTestEngine* engine) {
  const char* out_dir_env = std::getenv("YAZE_LYRA_NATIVE_PROPS_REOPEN");
  if (!out_dir_env || !*out_dir_env)
    return;
  ImGuiTestEngine_GetIO(engine).ConfigLogToTTY = true;
  ImGuiTest* test = IM_REGISTER_TEST(engine, "lyra_native_props_reopen",
                                     "cold_reopen_readback_b7_vs_a8");
  test->TestFunc = [](ImGuiTestContext* ctx) {
    namespace fs = std::filesystem;
    ctx->EngineIO->ConfigWatchdogKillTest = 600.0f;
    const char* out_dir_env = std::getenv("YAZE_LYRA_NATIVE_PROPS_REOPEN");
    IM_CHECK(out_dir_env && *out_dir_env);
    std::error_code ec;
    const fs::path out_dir(out_dir_env);

    const auto read_file =
        [](const fs::path& path) -> std::optional<std::string> {
      std::ifstream file(path, std::ios::binary);
      if (!file)
        return std::nullopt;
      std::string bytes{std::istreambuf_iterator<char>(file), {}};
      return file.bad() ? std::nullopt
                        : std::optional<std::string>(std::move(bytes));
    };

    const auto save_receipt_bytes =
        read_file(out_dir / "q226_save_receipt.json");
    IM_CHECK(save_receipt_bytes.has_value());
    const auto expected = nlohmann::json::parse(*save_receipt_bytes);

    Controller* controller = nullptr;
    editor::EditorManager* manager = nullptr;
    project::YazeProject* current_project = nullptr;
    editor::OverworldEditor* overworld = nullptr;
    for (int frame = 0; frame < 300; ++frame) {
      controller = Application::Instance().GetController();
      manager = controller ? controller->editor_manager() : nullptr;
      current_project = manager ? manager->GetCurrentProject() : nullptr;
      auto* editors = manager ? manager->GetCurrentEditorSet() : nullptr;
      overworld = editors ? editors->GetEditorAs<editor::OverworldEditor>(
                                editor::EditorType::kOverworld)
                          : nullptr;
      if (current_project && current_project->project_opened() && overworld &&
          overworld->overworld().is_loaded() && ctx->ItemExists("**/OwMap")) {
        break;
      }
      ctx->Yield(1);
    }
    IM_CHECK(controller && manager && current_project &&
             current_project->project_opened());
    IM_CHECK(overworld && overworld->overworld().is_loaded());
    IM_CHECK(current_project->filepath.find("oracle-of-secrets-scratch") !=
             std::string::npos);

    auto* rom = manager->GetCurrentRom();
    IM_CHECK(rom && rom->is_loaded());
    IM_CHECK_EQ(rom->InspectLyraLayout().presence,
                rom::LyraLayoutPresence::kValid);

    const auto rom_path = fs::canonical(
        current_project->GetAbsolutePath(current_project->rom_filename), ec);
    IM_CHECK(!ec);
    const auto rom_bytes = read_file(rom_path);
    IM_CHECK(rom_bytes.has_value());
    const std::string rom_sha256_reopened =
        core::ComputeSourceArtifactSha256(*rom_bytes);
    IM_CHECK_EQ(rom_sha256_reopened,
                expected.at("rom_sha256_after").get<std::string>());

    const auto* target_map = overworld->overworld().overworld_map(0xB7);
    const auto* a8_map = overworld->overworld().overworld_map(0xA8);
    IM_CHECK(target_map != nullptr && a8_map != nullptr);
    std::array<int, 8> target_sheets{};
    std::array<int, 8> a8_sheets{};
    for (int i = 0; i < 8; ++i) {
      target_sheets[i] = target_map->custom_tileset(i);
      a8_sheets[i] = a8_map->custom_tileset(i);
    }
    const int target_palette = target_map->area_palette();
    const int a8_palette = a8_map->area_palette();
    const std::array<int, 8> kExpected2F = {0x3A, 0x3B, 0x3C, 0x3D,
                                            0x2B, 0x2C, 0x3E, 0x5B};
    IM_CHECK(target_sheets == kExpected2F);
    IM_CHECK_EQ(target_palette, 0x1A);
    IM_CHECK(target_sheets == a8_sheets);
    IM_CHECK_EQ(target_palette, a8_palette);

    struct ShotState {
      bool done = false;
      absl::StatusOr<test::ScreenshotArtifact> result =
          absl::InternalError("uninitialized");
    };
    const auto take_shot = [&](const std::string& filename) -> fs::path {
      const fs::path dest = out_dir / filename;
      auto state = std::make_shared<ShotState>();
      Controller::ScreenshotRequest req;
      req.preferred_path = dest.string();
      req.window_title = "";
      req.format = test::ScreenshotFormat::kPng;
      req.reveal_to_user = false;
      req.callback = [state](absl::StatusOr<test::ScreenshotArtifact> res) {
        state->result = std::move(res);
        state->done = true;
      };
      controller->RequestScreenshot(req);
      for (int i = 0; i < 60 && !state->done && !ctx->IsError(); ++i) {
        ctx->Yield(1);
      }
      if (!state->done || !state->result.ok()) {
        IM_ERRORF("Screenshot %s failed", filename.c_str());
        return fs::path{};
      }
      return fs::path(state->result->file_path);
    };

    manager->OpenEditorAndPanelsFromFlags(
        "Overworld",
        "overworld.canvas,overworld.properties,overworld.tile16_selector");
    ctx->Yield(10);
    if (!overworld->map_pinned()) {
      overworld->ToggleMapLock();
    }

    overworld->JumpToMap(0xB7);
    ctx->Yield(25);
    const fs::path shot_target = take_shot("reopen_tail_B7.png");

    overworld->JumpToMap(0xA8);
    ctx->Yield(25);
    const fs::path shot_a8 = take_shot("reopen_tail_A8_ref.png");

    nlohmann::json receipt = {
        {"result", "PASS"},
        {"rom_sha256_reopened", rom_sha256_reopened},
        {"b7_reopened",
         {{"sheets", target_sheets}, {"palette_set", target_palette}}},
        {"a8_reopened", {{"sheets", a8_sheets}, {"palette_set", a8_palette}}},
        {"matches_a8_hand_write",
         target_sheets == a8_sheets && target_palette == a8_palette},
        {"screenshots",
         {{"b7_reopened", shot_target.string()},
          {"a8_reference", shot_a8.string()}}},
    };
    const fs::path receipt_path = out_dir / "q226_reopen_receipt.json";
    const fs::path tmp_receipt = out_dir / "q226_reopen_receipt.json.part";
    {
      std::ofstream out(tmp_receipt, std::ios::binary);
      out << receipt.dump(2) << '\n';
      IM_CHECK(out.good());
    }
    fs::rename(tmp_receipt, receipt_path, ec);
    IM_CHECK(!ec);
    ctx->LogInfo("QUEUE226 reopen PASS; receipt: %s",
                 receipt_path.string().c_str());
    manager->Quit();
  };
  ImGuiTestEngine_QueueTest(engine, test, ImGuiTestRunFlags_RunFromCommandLine);
}

static void RegisterTile16PlacementHighlightTest(ImGuiTestEngine* engine) {
#ifdef YAZE_WITH_GRPC
  const char* requested = std::getenv("YAZE_GUI_TILE16_HIGHLIGHT_ROM");
  const char* capture_dir = std::getenv("YAZE_GUI_TILE16_HIGHLIGHT_CAPTURES");
  if (!requested || !*requested || !capture_dir || !*capture_dir)
    return;
  ImGuiTestEngine_GetIO(engine).ConfigLogToTTY = true;
  ImGuiTest* test =
      IM_REGISTER_TEST(engine, "overworld_tile16", "map_placement_highlight");
  test->TestFunc = [](ImGuiTestContext* ctx) {
    namespace fs = std::filesystem;
    const fs::path rom_request(std::getenv("YAZE_GUI_TILE16_HIGHLIGHT_ROM"));
    const fs::path captures(std::getenv("YAZE_GUI_TILE16_HIGHLIGHT_CAPTURES"));
    IM_CHECK(rom_request.is_absolute() && fs::is_directory(captures));

    editor::EditorManager* manager = nullptr;
    for (int frame = 0; frame < 200 && !manager; ++frame) {
      auto* controller = Application::Instance().GetController();
      manager = controller ? controller->editor_manager() : nullptr;
      if (!manager)
        ctx->Yield(1);
    }
    IM_CHECK(manager != nullptr);
    auto opened = std::make_shared<std::optional<absl::Status>>();
    manager->QueueDeferredAction([manager, rom_request, opened] {
      const auto status = manager->OpenRomOrProject(rom_request.string());
      if (status.ok()) {
        manager->OpenEditorAndPanelsFromFlags(
            "Overworld", "overworld.canvas,overworld.tile16_selector");
      }
      *opened = status;
    });
    for (int frame = 0; frame < 200 && !opened->has_value(); ++frame)
      ctx->Yield(1);
    IM_CHECK(opened->has_value() && opened->value().ok());
    editor::OverworldEditor* overworld = nullptr;
    for (int frame = 0; frame < 300; ++frame) {
      auto* editors = manager->GetCurrentEditorSet();
      overworld = editors ? editors->GetEditorAs<editor::OverworldEditor>(
                                editor::EditorType::kOverworld)
                          : nullptr;
      if (overworld && overworld->overworld().is_loaded() &&
          ctx->ItemExists("**/OwMap"))
        break;
      ctx->Yield(1);
    }
    IM_CHECK(overworld && overworld->overworld().is_loaded());
    auto* rom = manager->GetCurrentRom();
    IM_CHECK(rom && rom->is_loaded() && !rom->dirty());
    const auto rom_before = rom->vector();

    // A fresh profile opens ROM Load Options over the map. Its close button
    // keeps the session's current options, like Cancel.
    for (ImGuiWindow* window : ctx->UiContext->Windows) {
      if (window->WasActive &&
          std::string(window->Name).find("ROM Load Options") !=
              std::string::npos) {
        ctx->SetRef(window);
        ctx->WindowClose("");
        ctx->Yield(2);
        break;
      }
    }

    // Light World map 0x2C has no subscreen overlay to tint the highlight.
    // Placement runs are local to the map; the canvas uses world Tile16s.
    constexpr int kMap = 0x2C;
    constexpr int kMapX = (kMap % 8) * 32;
    constexpr int kMapY = (kMap / 8) * 32;
    auto& world_tiles = overworld->overworld().GetMapTiles(0);
    const auto first_run = [&](int tile) {
      const auto runs =
          zelda3::FindTile16MapPlacements(world_tiles, kMap, tile);
      return runs.empty() ? std::optional<zelda3::Tile16PlacementRun>()
                          : std::optional(runs.front());
    };
    const int first_tile = world_tiles[kMapX][kMapY];
    int second_tile = first_tile;
    for (int i = 0; i < 32 * 32 && second_tile == first_tile; ++i)
      second_tile = world_tiles[kMapX + i % 32][kMapY + i / 32];
    const auto first_target = first_run(first_tile);
    const auto second_target = first_run(second_tile);
    IM_CHECK(second_tile != first_tile);
    IM_CHECK(first_target.has_value() && second_target.has_value());

    auto& canvas = overworld->ow_map_canvas();
    const auto view = [&](float scale,
                          const zelda3::Tile16PlacementRun& target) {
      canvas.set_global_scale(scale);
      overworld->LocateOverworldTile(kMap, kMapX + target.x, kMapY + target.y);
      ctx->Yield(3);
    };
    const auto request_tile = [&](int tile) {
      overworld->RequestTile16Selection(tile);
      ctx->Yield(3);
      return overworld->current_tile16_id() == tile;
    };
    // The vertex nearest the expected placement corner proves where the
    // highlight fill was drawn.
    const ImU32 fill = editor::TileUsageHighlightFill();
    struct FillScan {
      int vertices = 0;
      float corner_error = 1e9f;
    };
    const auto scan_fill = [&](const zelda3::Tile16PlacementRun& target) {
      FillScan scan;
      ctx->SetRef("");
      const auto map_item = ctx->ItemInfo("**/OwMap");
      if (map_item.Window == nullptr)
        return scan;
      const float cell = 16.0f * canvas.global_scale();
      const ImVec2 corner(canvas.zero_point().x + canvas.scrolling().x +
                              (kMapX + target.x) * cell,
                          canvas.zero_point().y + canvas.scrolling().y +
                              (kMapY + target.y) * cell);
      for (const ImDrawVert& vert : map_item.Window->DrawList->VtxBuffer) {
        if (vert.col != fill)
          continue;
        ++scan.vertices;
        scan.corner_error =
            std::min(scan.corner_error, std::abs(vert.pos.x - corner.x) +
                                            std::abs(vert.pos.y - corner.y));
      }
      return scan;
    };
    const auto capture_renderer = [&](const char* name) -> absl::Status {
      const fs::path path = captures / name;
      auto result =
          std::make_shared<std::optional<absl::StatusOr<ScreenshotArtifact>>>();
      auto* controller = Application::Instance().GetController();
      if (!controller)
        return absl::FailedPreconditionError("No GUI controller");
      controller->RequestScreenshot(
          {.preferred_path = path.string(),
           .format = ScreenshotFormat::kPng,
           .reveal_to_user = false,
           .callback = [result](absl::StatusOr<ScreenshotArtifact> image) {
             *result = std::move(image);
           }});
      for (int frame = 0; frame < 200 && !result->has_value(); ++frame)
        ctx->Yield(1);
      if (!result->has_value())
        return absl::DeadlineExceededError("GUI capture timed out");
      return result->value().status();
    };

    IM_CHECK(request_tile(first_tile));
    view(1.0f, *first_target);
    IM_CHECK_EQ(overworld->current_map_id(), kMap);
    const int baseline = scan_fill(*first_target).vertices;
    IM_CHECK(capture_renderer("01-highlight-off.png").ok());

    // Startup toasts can cover the selector controls. Their TTL pauses on
    // hover, so park the mouse on the map while real time ages them out.
    auto* toasts = manager->toast_manager();
    IM_CHECK(toasts != nullptr);
    if (toasts->pending_count() != 0) {
      const auto map_item = ctx->ItemInfo("**/OwMap");
      ctx->MouseSetViewport(map_item.Window);
      ctx->MouseMoveToPos(map_item.RectClipped.GetCenter());
      const auto deadline =
          std::chrono::steady_clock::now() + std::chrono::seconds(15);
      while (toasts->pending_count() != 0 &&
             std::chrono::steady_clock::now() < deadline && !ctx->IsError())
        ctx->Yield(1);
      IM_CHECK_EQ(toasts->pending_count(), 0);
    }

    // Registry entries outlive their widgets; only a recently submitted item
    // counts as the visible toggle.
    auto& widgets = gui::WidgetIdRegistry::Instance();
    const auto selector_window =
        manager->window_manager().GetWorkspaceWindowName(
            manager->GetCurrentSessionId(), "overworld.tile16_selector");
    const auto click_toggle = [&]() -> bool {
      ctx->SetRef(selector_window.c_str());
      ctx->WindowFocus("");
      for (int frame = 0; frame < 120 && !ctx->IsError(); ++frame) {
        ctx->Yield(1);
        for (const auto& path :
             widgets.FindWidgets("*button:tile16_highlight_uses")) {
          const ImGuiID id = widgets.GetWidgetId(path);
          if (id != 0 && ctx->ItemExists(id)) {
            ctx->ItemClick(id);
            ctx->Yield(3);
            return true;
          }
        }
      }
      return false;
    };

    IM_CHECK(click_toggle());
    view(1.0f, *first_target);
    const auto at_full = scan_fill(*first_target);
    ctx->LogInfo(
        "Tile16 0x%03X at 1.0x: %d fill vertices (baseline %d), "
        "corner error %.2f px",
        first_tile, at_full.vertices, baseline, at_full.corner_error);
    IM_CHECK_GT(at_full.vertices, baseline);
    IM_CHECK_LT(at_full.corner_error, 0.5f);
    IM_CHECK(capture_renderer("02-highlight-first-tile-1x.png").ok());

    view(0.5f, *first_target);
    const auto at_half = scan_fill(*first_target);
    ctx->LogInfo(
        "Tile16 0x%03X at 0.5x: %d fill vertices, corner error "
        "%.2f px",
        first_tile, at_half.vertices, at_half.corner_error);
    IM_CHECK_GT(at_half.vertices, baseline);
    IM_CHECK_LT(at_half.corner_error, 0.5f);
    IM_CHECK(capture_renderer("03-highlight-first-tile-half.png").ok());

    IM_CHECK(request_tile(second_tile));
    view(1.0f, *second_target);
    const auto switched = scan_fill(*second_target);
    ctx->LogInfo(
        "Tile16 0x%03X at 1.0x: %d fill vertices, corner error "
        "%.2f px",
        second_tile, switched.vertices, switched.corner_error);
    IM_CHECK_GT(switched.vertices, baseline);
    IM_CHECK_LT(switched.corner_error, 0.5f);
    IM_CHECK(capture_renderer("04-highlight-switched-tile.png").ok());

    IM_CHECK(click_toggle());
    view(1.0f, *second_target);
    IM_CHECK_EQ(scan_fill(*second_target).vertices, baseline);
    IM_CHECK(capture_renderer("05-highlight-off-again.png").ok());

    IM_CHECK(!rom->dirty() && rom->vector() == rom_before);
    ctx->LogInfo("Tile16 map highlight PASS; captures in %s",
                 captures.string().c_str());
  };
  ImGuiTestEngine_QueueTest(engine, test, ImGuiTestRunFlags_RunFromCommandLine);
#else
  (void)engine;  // The maintained renderer screenshot queue requires gRPC.
#endif
}

static void RegisterNativeMapViewportTest(ImGuiTestEngine* engine) {
#ifdef YAZE_USE_SDL3_GPU
  const char* request = std::getenv("YAZE_GUI_NATIVE_MAP_VIEWPORT");
  if (!request || !*request) {
    return;
  }
  ImGuiTestEngine_GetIO(engine).ConfigLogToTTY = true;
  ImGuiTest* test = IM_REGISTER_TEST(engine, "overworld_canvas",
                                     "native_viewport_round_trip");
  test->TestFunc = [](ImGuiTestContext* ctx) {
    namespace fs = std::filesystem;
    using nlohmann::json;
    const fs::path output(std::getenv("YAZE_GUI_NATIVE_MAP_VIEWPORT"));
    IM_CHECK(output.is_absolute() && fs::is_directory(output));
    const auto wait_for = [&](auto ready, int seconds) {
      const auto deadline =
          std::chrono::steady_clock::now() + std::chrono::seconds(seconds);
      do {
        if (ready()) {
          return true;
        }
        ctx->Yield();
      } while (!ctx->IsError() && std::chrono::steady_clock::now() < deadline);
      return false;
    };
    const auto record = [&](const char* phase, const json& values) {
      const fs::path path = output / (std::string(phase) + ".json");
      const fs::path pending = path.string() + ".tmp";
      {
        std::ofstream stream(pending);
        stream << values.dump(2) << '\n';
        if (!stream.good()) {
          return false;
        }
      }
      std::error_code error;
      fs::rename(pending, path, error);
      return !error;
    };
    IM_CHECK(wait_for([&] { return fs::exists(output / "admit"); }, 60));

    auto* controller = Application::Instance().GetController();
    IM_CHECK(controller != nullptr);
    auto* manager = controller->editor_manager();
    IM_CHECK(manager != nullptr);
    auto* project = manager->GetCurrentProject();
    IM_CHECK(project && project->project_opened());
    const fs::path expected_bundle = output.parent_path().parent_path() /
                                     "Oracle-Map-Viewport-Verify.yazeproj";
    IM_CHECK(fs::path(project->filepath).parent_path() == expected_bundle);
    auto* rom = manager->GetCurrentRom();
    IM_CHECK(rom && rom->is_loaded() && !rom->dirty());
    const auto rom_before = rom->vector();
    const size_t session = manager->GetCurrentSessionId();
    auto* editors = manager->GetCurrentEditorSet();
    IM_CHECK(editors != nullptr);
    auto* overworld = editors->GetEditorAs<editor::OverworldEditor>(
        editor::EditorType::kOverworld);
    IM_CHECK(overworld && overworld->overworld().is_loaded());

    constexpr char kPanel[] = "overworld.canvas";
    constexpr int kMap = 0x17;
    auto& windows = manager->window_manager();
    IM_CHECK(windows.OpenWindow(session, kPanel));
    const std::string name = windows.GetWorkspaceWindowName(session, kPanel);
    IM_CHECK(!name.empty());
    const auto panel = [&] {
      return ImGui::FindWindowByName(name.c_str());
    };
    IM_CHECK(wait_for([&] { return panel() && panel()->WasActive; }, 15));
    if (!overworld->map_pinned()) {
      overworld->ToggleMapLock();
    }
    overworld->JumpToMap(kMap);
    ctx->Yield(8);
    ImGuiViewport* main = ImGui::GetMainViewport();
    const ImGuiID dock_id = panel()->DockId;
    const auto native_id = [](const ImGuiViewport* viewport) {
      return static_cast<SDL_WindowID>(
          reinterpret_cast<intptr_t>(viewport->PlatformHandle));
    };
    const SDL_WindowID main_id = native_id(main);
    IM_CHECK(dock_id != 0 && main_id != 0 && panel()->Viewport == main);
    IM_CHECK(ImGui::GetIO().ConfigFlags & ImGuiConfigFlags_ViewportsEnable);
    IM_CHECK_EQ(overworld->current_map_id(), kMap);
    const std::string main_title =
        SDL_GetWindowTitle(SDL_GetWindowFromID(main_id));
    IM_CHECK(record("docked-before", {{"session", session},
                                      {"map", kMap},
                                      {"dock_id", dock_id},
                                      {"sdl_id", main_id},
                                      {"title", main_title}}));

    ImGuiIO& io = ImGui::GetIO();
    const bool no_auto_merge = io.ConfigViewportsNoAutoMerge;
    io.ConfigViewportsNoAutoMerge = true;
    ImGui::DockBuilderDockWindow(name.c_str(), 0);
    ImGui::SetWindowPos(panel(), main->WorkPos + ImVec2(72, 72));
    ImGui::SetWindowSize(panel(), ImVec2(720, 560));
    IM_CHECK(wait_for(
        [&] {
          return panel()->Viewport != main && native_id(panel()->Viewport) != 0;
        },
        15));
    const SDL_WindowID detached_id = native_id(panel()->Viewport);
    IM_CHECK(detached_id != main_id && SDL_GetWindowFromID(detached_id));
    const std::string native_title =
        SDL_GetWindowTitle(SDL_GetWindowFromID(detached_id));
    IM_CHECK(record("detached", {{"session", session},
                                 {"map", kMap},
                                 {"sdl_id", detached_id},
                                 {"title", native_title}}));
    IM_CHECK(wait_for([&] { return fs::exists(output / "admit-input"); }, 45));

    ctx->SetRef(panel());
    const auto map_item = ctx->ItemInfo("**/OwMap");
    IM_CHECK(map_item.Window && map_item.Window->Viewport != main);
    const ImRect visible = map_item.RectFull;
    const ImRect clip = map_item.Window->InnerClipRect;
    ImRect target = visible;
    target.ClipWith(clip);
    IM_CHECK(target.GetWidth() > 24 && target.GetHeight() > 24);
    const float zoom_before = overworld->ow_map_canvas().global_scale();
    ctx->MouseSetViewport(map_item.Window);
    ctx->MouseMoveToPos(target.GetCenter());
    ctx->Yield(3);
    ctx->KeyDown(ImGuiMod_Ctrl);
    ctx->MouseWheelY(2.0f);
    ctx->KeyUp(ImGuiMod_Ctrl);
    IM_CHECK(wait_for(
        [&] { return overworld->ow_map_canvas().global_scale() > zoom_before; },
        5));
    IM_CHECK(record(
        "input", {{"session", session},
                  {"map", kMap},
                  {"zoom_before", zoom_before},
                  {"zoom_after", overworld->ow_map_canvas().global_scale()}}));

    // The supervisor requests close on the detached OS window only.
    IM_CHECK(wait_for(
        [&] {
          return !windows.IsWindowOpen(session, kPanel) &&
                 !SDL_GetWindowFromID(detached_id);
        },
        45));
    IM_CHECK(SDL_GetWindowFromID(main_id) != nullptr);
    IM_CHECK_EQ(manager->GetCurrentSessionId(), session);
    IM_CHECK(manager->GetCurrentRom() == rom);
    IM_CHECK(record("closed", {{"session", session}, {"sdl_id", main_id}}));
    IM_CHECK(wait_for([&] { return fs::exists(output / "admit-reopen"); }, 45));

    io.ConfigViewportsNoAutoMerge = no_auto_merge;
    IM_CHECK(ImGui::DockBuilderGetNode(dock_id));
    ImGui::DockBuilderDockWindow(name.c_str(), dock_id);
    IM_CHECK(windows.OpenWindow(session, kPanel));
    IM_CHECK(wait_for(
        [&] {
          return panel() && panel()->WasActive && panel()->DockId == dock_id &&
                 panel()->Viewport == main;
        },
        15));
    IM_CHECK_EQ(manager->GetCurrentSessionId(), session);
    IM_CHECK_EQ(overworld->current_map_id(), kMap);
    IM_CHECK(manager->GetCurrentRom() == rom && rom->vector() == rom_before);
    IM_CHECK(!rom->dirty());
    IM_CHECK(record("reopened", {{"session", session},
                                 {"map", kMap},
                                 {"dock_id", dock_id},
                                 {"sdl_id", main_id},
                                 {"title", main_title}}));
    IM_CHECK(wait_for([&] { return fs::exists(output / "finish"); }, 45));
    ctx->LogInfo("Oracle native map viewport round trip passed");
    manager->Quit();
  };
  ImGuiTestEngine_QueueTest(engine, test, ImGuiTestRunFlags_RunFromCommandLine);
#else
  (void)engine;
#endif
}

static void RegisterNativeWorkspaceProposalTest(ImGuiTestEngine* engine) {
#ifdef YAZE_USE_SDL3_GPU
  const char* request = std::getenv("YAZE_GUI_NATIVE_WORKSPACE_PROPOSAL");
  if (!request || !*request)
    return;
  ImGuiTestEngine_GetIO(engine).ConfigLogToTTY = true;
  ImGuiTest* test =
      IM_REGISTER_TEST(engine, "overworld_canvas", "native_workspace_proposal");
  test->TestFunc = [](ImGuiTestContext* ctx) {
    namespace fs = std::filesystem;
    const fs::path output(std::getenv("YAZE_GUI_NATIVE_WORKSPACE_PROPOSAL"));
    IM_CHECK(output.is_absolute() && fs::is_directory(output));
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(150);
    while (!fs::exists(output / "review-proposal.trigger") &&
           std::chrono::steady_clock::now() < deadline) {
      ctx->Yield();
    }
    IM_CHECK(fs::exists(output / "review-proposal.trigger"));

    auto* controller = Application::Instance().GetController();
    IM_CHECK(controller != nullptr);
    auto* manager = controller->editor_manager();
    IM_CHECK(manager != nullptr);
    const auto* project = manager->GetCurrentProject();
    IM_CHECK(project && project->project_opened());
    IM_CHECK(fs::path(project->filepath).parent_path() ==
             output.parent_path().parent_path() /
                 "Oracle-Map-Viewport-Verify.yazeproj");
    auto* rom = manager->GetCurrentRom();
    IM_CHECK(rom && rom->is_loaded() && !rom->dirty());

    using namespace editor;
    auto* overworld =
        manager->GetCurrentEditorSet()->GetEditorAs<OverworldEditor>(
            EditorType::kOverworld);
    IM_CHECK(overworld != nullptr);
    auto& inbox = overworld->live_proposals();
    const auto* proposal = inbox.Selected();
    IM_CHECK(proposal && proposal->id == "private-workspace-map17-preview");
    const auto* windows = manager->GetWindowManager();
    const auto name = windows->GetWorkspaceWindowName(
        manager->GetCurrentSessionId(), OverworldPanelIds::kLiveProposals);
    ctx->SetRef(name.c_str());
    IM_CHECK(ctx->GetWindowByRef("") != nullptr);
    ctx->ItemNavActivate("Diff");
    IM_CHECK(inbox.view == LiveProposalView::kDiff);
    ctx->ItemNavActivate(ICON_MD_CLOSE " Reject");
    IM_CHECK(inbox.Selected() &&
             inbox.Selected()->decision == LiveProposalDecision::kRejected);
    IM_CHECK(!rom->dirty());
    const auto pending = output / "review-proposal.json.tmp";
    {
      std::ofstream stream(pending);
      stream << nlohmann::json{{"id", inbox.Selected()->id},
                               {"view", "diff"},
                               {"decision", "rejected"},
                               {"rom_dirty", rom->dirty()}}
                    .dump(2);
      IM_CHECK(stream.good());
    }
    std::error_code error;
    fs::rename(pending, output / "review-proposal.json", error);
    IM_CHECK(!error);
  };
  ImGuiTestEngine_QueueTest(engine, test, ImGuiTestRunFlags_RunFromCommandLine);
#else
  (void)engine;
#endif
}

static void RegisterNativeWorkspaceRoomTest(ImGuiTestEngine* engine) {
#ifdef YAZE_USE_SDL3_GPU
  const char* request = std::getenv("YAZE_GUI_NATIVE_WORKSPACE_ROOM");
  if (!request || !*request)
    return;
  ImGuiTestEngine_GetIO(engine).ConfigLogToTTY = true;
  ImGuiTest* test =
      IM_REGISTER_TEST(engine, "dungeon", "native_workspace_room_proposal");
  test->TestFunc = [](ImGuiTestContext* ctx) {
    namespace fs = std::filesystem;
    using nlohmann::json;
    const fs::path output(std::getenv("YAZE_GUI_NATIVE_WORKSPACE_ROOM"));
    IM_CHECK(output.is_absolute() && fs::is_directory(output));
    const bool layout_pass = fs::is_regular_file(output / "layout-pass");
    auto wait_for = [&](const char* trigger) {
      const auto limit =
          std::chrono::steady_clock::now() + std::chrono::seconds(150);
      do {
        if (fs::is_regular_file(output / trigger))
          return true;
        ctx->Yield();
      } while (std::chrono::steady_clock::now() < limit);
      return false;
    };
    auto record = [&](const char* file, const json& values) {
      const auto pending = (output / file).string() + ".tmp";
      {
        std::ofstream stream(pending);
        stream << values.dump(2);
        if (!stream.good())
          return false;
      }
      std::error_code error;
      fs::rename(pending, output / file, error);
      return !error;
    };
    IM_CHECK(wait_for("edit-room.trigger"));

    auto* controller = Application::Instance().GetController();
    IM_CHECK(controller != nullptr);
    auto* manager = controller->editor_manager();
    IM_CHECK(manager != nullptr);
    const auto* project = manager->GetCurrentProject();
    IM_CHECK(project && fs::path(project->filepath).parent_path() ==
                            output / "Goron-Workspace-Verify.yazeproj");
    auto* rom = manager->GetCurrentRom();
    IM_CHECK(rom && rom->is_loaded() && !rom->dirty());
    const auto rom_before = rom->vector();
    using namespace editor;
    auto* dungeon =
        manager->GetCurrentEditorSet()->GetEditorAs<DungeonEditorV2>(
            EditorType::kDungeon);
    constexpr int kRoom = 0x88;
    IM_CHECK(dungeon && dungeon->current_room_id() == kRoom &&
             dungeon->rooms()[kRoom].IsLoaded());
    const auto name = manager->GetWindowManager()->GetWorkspaceWindowName(
        manager->GetCurrentSessionId(), "dungeon.workbench");
    const auto* window = ImGui::FindWindowByName(name.c_str());
    IM_CHECK(window && window->Viewport &&
             ((window->Viewport == ImGui::GetMainViewport()) == layout_pass));

    auto& room = dungeon->rooms()[kRoom];
    const int previous = room.floor1();
    const int edited = previous == 0 ? 1 : 0;
    IM_CHECK(dungeon
                 ->EditRoomMetadata(kRoom, {.field = RoomMetadataField::kFloor1,
                                            .value = edited})
                 .ok());
    IM_CHECK(room.floor1() == edited &&
             dungeon->CurrentRoomHasPendingChanges());
    IM_CHECK(rom->vector() == rom_before);
    IM_CHECK(record("edit-room.json", {{"room", kRoom},
                                       {"original_floor", previous},
                                       {"edited_floor", edited},
                                       {"pending_room_edit", true}}));
    if (layout_pass) {
      auto* manager_windows = manager->GetWindowManager();
      auto* drawer = manager->right_drawer_manager();
      IM_CHECK(drawer && manager_windows);
      IM_CHECK(manager->GetCurrentEditor()->type() == EditorType::kOverworld);
      ctx->SetRef(name.c_str());
      ctx->WindowFocus("");
      ctx->Yield(2);
      IM_CHECK(ImGui::GetCurrentContext()->NavWindow &&
               ImGui::GetCurrentContext()->NavWindow->RootWindow == window);
      ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_Z);
      ctx->Yield(2);
      IM_CHECK(room.floor1() == previous);
      ctx->KeyPress(ImGuiMod_Ctrl | ImGuiMod_Shift | ImGuiKey_Z);
      ctx->Yield(2);
      IM_CHECK(room.floor1() == edited);
      {
        std::ofstream trigger(output / "native-menu-undo.trigger");
        IM_CHECK(trigger.good());
      }
      IM_CHECK(wait_for("native-menu-undo.result"));
      ctx->Yield(3);
      IM_CHECK(room.floor1() == previous && rom->vector() == rom_before);
      IM_CHECK(manager->GetCurrentEditor()->type() == EditorType::kOverworld);
      IM_CHECK(record("focused-edit.json", {{"keyboard_undo", true},
                                            {"keyboard_redo", true},
                                            {"native_menu_undo", true},
                                            {"room", kRoom},
                                            {"dock", window->DockId},
                                            {"main_editor", "Overworld"}}));

      IM_CHECK(wait_for("narrow.trigger"));
      manager_windows->SetSidebarVisible(true);
      manager_windows->SetSidebarExpanded(true);
      drawer->OpenDrawer(RightDrawerManager::DrawerType::kProject);
      ctx->Yield(30);
      const auto* canvas = ImGui::FindWindowByName("DockSpaceWindow");
      const auto* rail = ImGui::FindWindowByName("##ActivityBar");
      const auto* left = ImGui::FindWindowByName("##SidePanel");
      const auto* right = ImGui::FindWindowByName("##RightPanel");
      const float main_width = ImGui::GetMainViewport()->WorkSize.x;
      IM_CHECK(main_width < 900.0f && canvas && rail && rail->WasActive &&
               right && right->WasActive &&
               right->Viewport == ImGui::GetMainViewport());
      IM_CHECK(!left || !left->WasActive);
      IM_CHECK(manager_windows->IsSidebarExpanded() &&
               canvas->Size.x >= main_width - 60.0f);
      IM_CHECK(
          record("narrow-overlay.json", {{"main_width", main_width},
                                         {"canvas_width", canvas->Size.x},
                                         {"drawer_width", right->Size.x},
                                         {"activity_rail_visible", true},
                                         {"left_overlay_visible", false}}));

      IM_CHECK(wait_for("close-drawer.trigger"));
      drawer->CloseDrawer();
      ctx->Yield(40);
      left = ImGui::FindWindowByName("##SidePanel");
      IM_CHECK(left && left->WasActive && manager_windows->IsSidebarExpanded());

      manager_windows->SetActiveCategory(
          WorkspaceWindowManager::kDashboardCategory);
      ctx->Yield(3);
      IM_CHECK(manager_windows->IsSidebarExpanded());
      manager->SwitchToEditor(EditorType::kOverworld, /*force_visible=*/true);
      ctx->Yield(3);
      IM_CHECK(left->WasActive && manager_windows->IsSidebarExpanded());
      IM_CHECK(record("sidebar-restore.json",
                      {{"left_panel_returns", true},
                       {"dashboard_preserved_expanded", true}}));
      IM_CHECK(wait_for("quit-layout.trigger"));
      manager->Quit();
      if (manager->HasPendingUnsavedSessionAction()) {
        manager->ConfirmPendingUnsavedSessionActionDiscardAndContinue();
      }
      return;
    }

    IM_CHECK(wait_for("undo-room.trigger"));

    const auto path = dungeon->proposal_review_path();
    const auto* preview = ImGui::FindWindowByName(
        ICON_MD_PREVIEW " Proposal Preview##DungeonProposalPreview");
    IM_CHECK(!path.empty() && fs::path(path).parent_path() == output);
    IM_CHECK(preview && preview->WasActive);
    IM_CHECK(room.floor1() == edited &&
             dungeon->CurrentRoomHasPendingChanges());
    ctx->SetRef(preview->Name);
    ctx->ItemNavActivate(ICON_MD_REFRESH " Reload");
    IM_CHECK(dungeon->proposal_review_path() == path);
    IM_CHECK(room.floor1() == edited &&
             dungeon->CurrentRoomHasPendingChanges());
    IM_CHECK(rom->vector() == rom_before);
    IM_CHECK(dungeon->Undo().ok());
    IM_CHECK(room.floor1() == previous);
    IM_CHECK(dungeon->proposal_review_path() == path &&
             rom->vector() == rom_before);
    const bool pending = dungeon->CurrentRoomHasPendingChanges();
    IM_CHECK(record("undo-room.json", {{"room", kRoom},
                                       {"floor", previous},
                                       {"pending_room_edit", pending},
                                       {"proposal_path", path},
                                       {"proposal_reload_preserved_edit", true},
                                       {"proposal_preview_visible", true}}));
    if (pending) {
      IM_CHECK(wait_for("discard-room.trigger"));
      IM_CHECK(room.floor1() == previous && rom->vector() == rom_before);
      manager->Quit();
      IM_CHECK(manager->HasPendingUnsavedSessionAction());
      IM_CHECK(record("discard-room.json",
                      {{"room", kRoom},
                       {"save_guard_reached", true},
                       {"discarding_private_undo_marker", true}}));
      manager->ConfirmPendingUnsavedSessionActionDiscardAndContinue();
    }
  };
  ImGuiTestEngine_QueueTest(engine, test, ImGuiTestRunFlags_RunFromCommandLine);
#else
  (void)engine;
#endif
}

void RegisterOverworldUITests(ImGuiTestEngine* engine) {
  if (engine == nullptr)
    return;
  RegisterKeyboardShortcutTests(engine);
  RegisterEntityModeTests(engine);
  RegisterModeRoundTripTests(engine);
  RegisterCanvasNavigationTests(engine);
  RegisterWorldSelectorTests(engine);
  RegisterLyraTerrainAcceptanceTest(engine);
  RegisterLyraTerrainReopenTest(engine);
  RegisterBuildRunAcceptanceTest(engine);
  RegisterEndpointBindAcceptanceTest(engine);
  RegisterEndpointPairMoveAcceptanceTest(engine);
  RegisterProjectGraphicsImportPreviewTest(engine);
  RegisterUnifiedCanvasPhase1AcceptanceTest(engine);
  RegisterUnifiedCanvasPhase2SaveTest(engine);
  RegisterUnifiedCanvasPhase2ReopenTest(engine);
  RegisterLyraNativePropsSaveTest(engine);
  RegisterLyraNativePropsReopenTest(engine);
  RegisterTile16PlacementHighlightTest(engine);
  RegisterNativeMapViewportTest(engine);
  RegisterNativeWorkspaceProposalTest(engine);
  RegisterNativeWorkspaceRoomTest(engine);
}

}  // namespace yaze::test

#else  // !YAZE_ENABLE_IMGUI_TEST_ENGINE

namespace yaze::test {
void RegisterOverworldUITests(ImGuiTestEngine* /*engine*/) {}
}  // namespace yaze::test

#endif  // YAZE_ENABLE_IMGUI_TEST_ENGINE
