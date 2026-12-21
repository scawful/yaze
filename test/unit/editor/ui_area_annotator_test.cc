#include "app/editor/menu/ui_area_annotator.h"

#include <gtest/gtest.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "absl/status/status.h"
#include "app/gui/core/theme_manager.h"
#include "imgui/imgui.h"
#include "imgui/imgui_internal.h"
#include "util/json.h"

namespace yaze::editor {
namespace {

namespace fs = std::filesystem;

class TempDir {
 public:
  TempDir() {
    path_ = fs::temp_directory_path() /
            ("yaze_ui_area_annotator_" +
             std::to_string(
                 std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(path_);
  }
  ~TempDir() {
    std::error_code ec;
    fs::remove_all(path_, ec);
  }
  const fs::path& path() const { return path_; }

 private:
  fs::path path_;
};

std::string ReadFile(const fs::path& path) {
  std::ifstream in(path, std::ios::binary);
  return std::string((std::istreambuf_iterator<char>(in)),
                     std::istreambuf_iterator<char>());
}

class UiAreaAnnotatorTest : public ::testing::Test {
 protected:
  void SetUp() override {
    previous_context_ = ImGui::GetCurrentContext();
    context_ = ImGui::CreateContext();
    ImGui::SetCurrentContext(context_);
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = ImVec2(1280.0f, 720.0f);
    io.DeltaTime = 1.0f / 60.0f;
    io.Fonts->AddFontDefault();
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    io.AddMousePosEvent(-1000.0f, -1000.0f);
  }

  void TearDown() override {
    if (context_ != nullptr) {
      ImGui::DestroyContext(context_);
      context_ = nullptr;
    }
    ImGui::SetCurrentContext(previous_context_);
  }

  ImGuiContext* previous_context_ = nullptr;
  ImGuiContext* context_ = nullptr;
};

TEST_F(UiAreaAnnotatorTest, PinsFollowOnlyTheMatchingVisiblePanel) {
  UiAreaAnnotator a;
  EXPECT_FALSE(a.show_pins());
  UiAnnotatorContext ctx;
  ctx.active_editor = "Dungeon";
  ctx.active_category = "Dungeon";
  ctx.detail_context = "Room $058";
  ctx.project_path = "one";
  ctx.rom_path = "game";
  ctx.session_id = 1;
  UiAnnotationRecord r;
  r.active_editor = ctx.active_editor;
  r.active_category = ctx.active_category;
  r.detail_context = ctx.detail_context;
  r.project_path = ctx.project_path;
  r.rom_path = ctx.rom_path;
  r.session_id = ctx.session_id;
  r.target.window_name = "Rooms###panel.rooms";
  r.target.window_relative_rect = {120, 80, 40, 40};
  a.AddAnnotation(r);
  auto draw = [&](const UiAnnotatorContext& current, float x, float width) {
    ImGui::NewFrame();
    if (width > 0) {
      ImGui::SetNextWindowPos(ImVec2(x, 80));
      ImGui::SetNextWindowSize(ImVec2(width, 300));
      ImGui::Begin(r.target.window_name.c_str());
      ImGui::End();
    }
    auto* list = ImGui::GetForegroundDrawList();
    int before = list->VtxBuffer.Size;
    a.DrawOverlay(current);
    float left = -1;
    if (list->VtxBuffer.Size > before) {
      left = list->VtxBuffer[before].pos.x;
    }
    ImGui::Render();
    return left;
  };
  EXPECT_EQ(draw(ctx, 100, 400), -1);
  a.set_show_pins(true);
  float first = draw(ctx, 100, 400);
  EXPECT_GT(first, 100);
  EXPECT_NEAR(draw(ctx, 300, 400) - first, 200, 1);
  EXPECT_EQ(draw(ctx, 100, 0), -1);
  EXPECT_EQ(draw(ctx, 100, 100), -1);
  for (auto field :
       {&UiAnnotatorContext::active_editor,
        &UiAnnotatorContext::active_category,
        &UiAnnotatorContext::detail_context, &UiAnnotatorContext::project_path,
        &UiAnnotatorContext::rom_path}) {
    auto other = ctx;
    other.*field = "different";
    EXPECT_EQ(draw(other, 100, 400), -1);
  }
  ++ctx.session_id;
  EXPECT_EQ(draw(ctx, 100, 400), -1);
  EXPECT_EQ(a.annotations().size(), 1u);
}

TEST_F(UiAreaAnnotatorTest,
       ResolveTargetForRectParsesPanelIdAndWindowRelativeCoords) {
  ImGui::NewFrame();
  ImGui::SetNextWindowPos(ImVec2(100.0f, 80.0f), ImGuiCond_Always);
  ImGui::SetNextWindowSize(ImVec2(400.0f, 300.0f), ImGuiCond_Always);
  ImGui::Begin("Rooms###dungeon.room_036");
  ImGui::TextUnformatted("Room canvas content");
  ImGui::End();
  ImGui::Render();

  UiAnnotatorContext ctx;
  ctx.resolve_panel_display_name =
      [](std::string_view panel_id) -> std::string {
    if (panel_id == "dungeon.room_036") {
      return "Room $036 Canvas";
    }
    return {};
  };

  const UiAnnotationTarget target = UiAreaAnnotator::ResolveTargetForRect(
      {150.0f, 120.0f, 80.0f, 40.0f}, ctx);
  EXPECT_EQ(target.window_name, "Rooms###dungeon.room_036");
  EXPECT_EQ(target.panel_id, "dungeon.room_036");
  EXPECT_EQ(target.panel_display_name, "Room $036 Canvas");
  EXPECT_FLOAT_EQ(target.viewport_rect.x, 150.0f);
  EXPECT_FLOAT_EQ(target.viewport_rect.y, 120.0f);
  EXPECT_FLOAT_EQ(target.viewport_rect.w, 80.0f);
  EXPECT_FLOAT_EQ(target.viewport_rect.h, 40.0f);
  EXPECT_FLOAT_EQ(target.window_relative_rect.x, 50.0f);
  EXPECT_FLOAT_EQ(target.window_relative_rect.y, 40.0f);
  EXPECT_FLOAT_EQ(target.window_relative_rect.w, 80.0f);
  EXPECT_FLOAT_EQ(target.window_relative_rect.h, 40.0f);
  EXPECT_NEAR(target.normalized_rect.x, 150.0f / 1280.0f, 1e-4f);
  EXPECT_NEAR(target.normalized_rect.y, 120.0f / 720.0f, 1e-4f);
  EXPECT_NEAR(target.normalized_rect.w, 80.0f / 1280.0f, 1e-4f);
  EXPECT_NEAR(target.normalized_rect.h, 40.0f / 720.0f, 1e-4f);
  EXPECT_FLOAT_EQ(target.ui_scale, 1.0f);
}

TEST_F(UiAreaAnnotatorTest,
       ResolveTargetForRectUsesReverseZOrderAndSkipsIgnoredWindows) {
  auto draw_scene = [&](bool focus_back, bool draw_hidden_after_first) {
    ImGui::NewFrame();

    ImGui::SetNextWindowPos(ImVec2(50.0f, 50.0f), ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(320.0f, 260.0f), ImGuiCond_Always);
    if (focus_back) {
      ImGui::SetNextWindowFocus();
    }
    ImGui::Begin("Back Panel###panel.back");
    ImGui::End();

    ImGui::SetNextWindowPos(ImVec2(120.0f, 100.0f), ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(260.0f, 220.0f), ImGuiCond_Always);
    ImGui::Begin("Front Panel###panel.front");
    ImGui::End();

    if (draw_hidden_after_first) {
      ImGui::SetNextWindowPos(ImVec2(120.0f, 100.0f), ImGuiCond_Always);
      ImGui::SetNextWindowSize(ImVec2(260.0f, 220.0f), ImGuiCond_Always);
      ImGui::Begin("Transient###panel.transient");
      ImGui::End();
    }

    // Annotator overlay and tooltip sit above everything and must be skipped.
    ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f), ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(1280.0f, 720.0f), ImGuiCond_Always);
    ImGui::Begin("##UiAreaAnnotatorOverlay", nullptr,
                 ImGuiWindowFlags_NoDecoration);
    ImGui::End();

    ImGui::SetNextWindowPos(ImVec2(130.0f, 110.0f), ImGuiCond_Always);
    ImGui::BeginTooltip();
    ImGui::TextUnformatted("Tooltip");
    ImGui::EndTooltip();

    ImGui::Render();
  };

  draw_scene(/*focus_back=*/false, /*draw_hidden_after_first=*/true);
  // Frame 2 omits Transient###panel.transient so it is inactive.
  draw_scene(/*focus_back=*/false, /*draw_hidden_after_first=*/false);

  const UiAnnotationTarget front_target =
      UiAreaAnnotator::ResolveTargetForRect({160.0f, 140.0f, 50.0f, 30.0f});
  EXPECT_EQ(front_target.panel_id, "panel.front");
  EXPECT_EQ(front_target.panel_display_name, "Front Panel");
  EXPECT_FLOAT_EQ(front_target.window_relative_rect.x, 40.0f);
  EXPECT_FLOAT_EQ(front_target.window_relative_rect.y, 40.0f);

  // Focusing the back panel brings it to front in Z-order.
  draw_scene(/*focus_back=*/true, /*draw_hidden_after_first=*/false);
  const UiAnnotationTarget back_target =
      UiAreaAnnotator::ResolveTargetForRect({160.0f, 140.0f, 50.0f, 30.0f});
  EXPECT_EQ(back_target.panel_id, "panel.back");
  EXPECT_EQ(back_target.panel_display_name, "Back Panel");
  EXPECT_FLOAT_EQ(back_target.window_relative_rect.x, 110.0f);
  EXPECT_FLOAT_EQ(back_target.window_relative_rect.y, 90.0f);

  // Outside any non-annotator window returns empty window/panel metadata.
  const UiAnnotationTarget miss_target =
      UiAreaAnnotator::ResolveTargetForRect({900.0f, 600.0f, 20.0f, 20.0f});
  EXPECT_TRUE(miss_target.window_name.empty());
  EXPECT_TRUE(miss_target.panel_id.empty());
}

TEST_F(UiAreaAnnotatorTest,
       FormatAgentPromptAndBatchPromptContainStructuredMarkdown) {
  UiAnnotationRecord first;
  first.id = "ui_20261126T193102Z";
  first.created_utc = "2026-11-26T19:31:02Z";
  first.note = "Toolbar labels clip at 1.5x scale.";
  first.active_editor = "Dungeon";
  first.active_category = "Dungeon";
  first.detail_context = "Room $036";
  first.project_path = "/tmp/oracle/project.yaze";
  first.rom_path = "/tmp/oracle/oos168.sfc";
  first.target.panel_id = "dungeon.object_selector";
  first.target.panel_display_name = "Object Selector";
  first.target.window_name = "Object Selector###dungeon.object_selector";
  first.target.viewport_rect = {320.0f, 96.0f, 180.0f, 44.0f};
  first.target.normalized_rect = {0.25f, 0.1333f, 0.1406f, 0.0611f};
  first.target.window_relative_rect = {20.0f, 16.0f, 180.0f, 44.0f};
  first.target.ui_scale = 1.5f;
  first.saved_json_path = fs::path("/tmp/out/ui_20261126T193102Z.json");
  first.saved_markdown_path = fs::path("/tmp/out/ui_20261126T193102Z.md");

  const std::string single = UiAreaAnnotator::FormatAgentPrompt(first);
  EXPECT_NE(single.find("Object Selector"), std::string::npos);
  EXPECT_NE(single.find("dungeon.object_selector"), std::string::npos);
  EXPECT_NE(single.find("Dungeon / Room $036"), std::string::npos);
  EXPECT_NE(single.find("1.50x"), std::string::npos);
  EXPECT_NE(single.find("Toolbar labels clip at 1.5x scale."),
            std::string::npos);
  EXPECT_NE(single.find("/tmp/out/ui_20261126T193102Z.json"),
            std::string::npos);

  UiAnnotationRecord second = first;
  second.id = "ui_20261126T193105Z";
  second.note = "Status chip needs extra spacing.";
  second.preserve_only = true;
  second.whole_panel = true;
  first.component_key = "yaze.input_hex_byte";
  first.preserve = "Keep the palette order";
  second.target.panel_id = "status_bar";
  second.target.panel_display_name = "Status Bar";

  EXPECT_EQ(UiAreaAnnotator::FormatBatchAgentPrompt({}),
            "No saved UI annotations.\n");

  const std::string batch =
      UiAreaAnnotator::FormatBatchAgentPrompt({first, second});
  EXPECT_NE(batch.find("2 items"), std::string::npos);
  EXPECT_NE(batch.find("Whole panel"), std::string::npos);
  EXPECT_NE(batch.find("Keep unchanged"), std::string::npos);
  EXPECT_NE(batch.find("Keep the palette order"), std::string::npos);
  EXPECT_NE(batch.find("yaze.input_hex_byte"), std::string::npos);
  EXPECT_NE(batch.find("### 1. Object Selector"), std::string::npos);
  EXPECT_NE(batch.find("### 2. Status Bar"), std::string::npos);
  EXPECT_NE(batch.find("Status chip needs extra spacing."), std::string::npos);
  EXPECT_NE(batch.find("---"), std::string::npos);
}

TEST_F(UiAreaAnnotatorTest,
       SaveAnnotationToDirectoryWritesValidJsonAndMarkdownFiles) {
  TempDir temp;

  EXPECT_EQ(UiAreaAnnotator::SaveAnnotationToDirectory(UiAnnotationRecord{}, {})
                .status()
                .code(),
            absl::StatusCode::kInvalidArgument);

  UiAnnotationRecord input;
  input.id = "ui_test_capture";
  input.created_utc = "2026-11-26T19:31:02Z";
  input.note = "Palette swatches overlap header.";
  input.preserve = "Leave the \"Tile16\" grid alone.";
  input.component_key = "yaze.input_hex_word";
  input.active_editor = "Overworld";
  input.active_category = "Overworld";
  input.detail_context = "Map 0x40";
  input.project_path = "C:/work/project.yaze";
  input.rom_path = "C:/work/oos168.sfc";
  input.target.panel_id = "overworld.tile16";
  input.target.panel_display_name = "Tile16 Editor";
  input.target.window_name = "Tile16 Editor###overworld.tile16";
  input.target.viewport_rect = {100.0f, 150.0f, 220.0f, 90.0f};
  input.target.normalized_rect = {0.1f, 0.2f, 0.2f, 0.1f};
  input.target.window_relative_rect = {10.0f, 20.0f, 220.0f, 90.0f};
  input.target.ui_scale = 1.25f;

  auto first = UiAreaAnnotator::SaveAnnotationToDirectory(input, temp.path());
  ASSERT_TRUE(first.ok()) << first.status();
  EXPECT_TRUE(fs::exists(first->saved_json_path));
  EXPECT_TRUE(fs::exists(first->saved_markdown_path));
  EXPECT_EQ(first->saved_json_path.filename(), "ui_test_capture.json");
  EXPECT_EQ(first->saved_markdown_path.filename(), "ui_test_capture.md");

  const std::string json_raw = ReadFile(first->saved_json_path);
#if defined(YAZE_WITH_JSON)
  const auto parsed = yaze::Json::parse(json_raw);
  EXPECT_EQ(parsed["schema"], 1);
  EXPECT_EQ(parsed["intent"], "change");
  EXPECT_EQ(parsed["scope"], "region");
  EXPECT_EQ(parsed["component_key"], input.component_key);
  EXPECT_EQ(parsed["preserve"], input.preserve);
  EXPECT_EQ(parsed["id"], "ui_test_capture");
  EXPECT_EQ(parsed["created_utc"], "2026-11-26T19:31:02Z");
  EXPECT_EQ(parsed["note"], "Palette swatches overlap header.");
  EXPECT_EQ(parsed["active_editor"], "Overworld");
  EXPECT_EQ(parsed["detail_context"], "Map 0x40");
  EXPECT_EQ(parsed["target"]["panel_id"], "overworld.tile16");
  EXPECT_EQ(parsed["target"]["panel_display_name"], "Tile16 Editor");
  EXPECT_EQ(parsed["target"]["window_name"],
            "Tile16 Editor###overworld.tile16");
  EXPECT_DOUBLE_EQ(parsed["target"]["ui_scale"].get<double>(), 1.25);
  EXPECT_DOUBLE_EQ(parsed["target"]["viewport_rect"]["x"].get<double>(), 100.0);
  EXPECT_DOUBLE_EQ(parsed["target"]["window_relative_rect"]["y"].get<double>(),
                   20.0);
  EXPECT_EQ(parsed["saved_json_path"], first->saved_json_path.generic_string());
#else
  EXPECT_NE(json_raw.find("\"ui_test_capture\""), std::string::npos);
  EXPECT_NE(json_raw.find("\"overworld.tile16\""), std::string::npos);
#endif

  const std::string md_raw = ReadFile(first->saved_markdown_path);
  EXPECT_NE(md_raw.find(input.component_key), std::string::npos);
  EXPECT_NE(md_raw.find(input.preserve), std::string::npos);
  EXPECT_NE(md_raw.find("Tile16 Editor"), std::string::npos);
  EXPECT_NE(md_raw.find("Palette swatches overlap header."), std::string::npos);
  EXPECT_NE(md_raw.find(first->saved_json_path.generic_string()),
            std::string::npos);

  // Second save with same ID creates a distinct suffixed file pair.
  auto second = UiAreaAnnotator::SaveAnnotationToDirectory(input, temp.path());
  ASSERT_TRUE(second.ok()) << second.status();
  EXPECT_EQ(second->saved_json_path.filename(), "ui_test_capture-2.json");
  EXPECT_EQ(second->saved_markdown_path.filename(), "ui_test_capture-2.md");
  EXPECT_TRUE(fs::exists(second->saved_json_path));
}

TEST_F(UiAreaAnnotatorTest, ComponentGroupsRenderAtNarrowAndWideSizes) {
  UiComponentBrowser browser;
  bool open = true;
  for (float width : {530.f, 960.f}) {
    for (int i = 0; i <= UiComponentBrowser::Overview; ++i) {
      browser.SelectGroup(static_cast<UiComponentBrowser::Group>(i));
      for (int frame = 0; frame < 3; ++frame) {
        ImGui::NewFrame();
        ImGui::SetNextWindowPos({0, 0});
        ImGui::SetNextWindowSizeConstraints({width, 720}, {width, 720});
        browser.DrawWindow(&open);
        ImGui::Render();
      }
      auto* window =
          ImGui::FindWindowByName("UI Components##UiAreaAnnotatorComponents");
      ASSERT_NE(window, nullptr);
      ASSERT_FALSE(window->DC.ChildWindows.empty());
      auto* grid = window->DC.ChildWindows.front();
      EXPECT_GE(grid->DC.ChildWindows.Size, 6) << i;
      EXPECT_EQ(grid->ScrollMax.x, 0) << i;
    }
  }
}

TEST_F(UiAreaAnnotatorTest, ComponentPickerUsesNativeHexExampleAndCancels) {
  UiComponentBrowser browser;
  std::string key;
  auto frame = [&](bool open = false) {
    ImGui::NewFrame();
    ImGui::Begin("Feedback host");
    if (open)
      ImGui::OpenPopup("Components##UiAreaAnnotatorPicker");
    browser.DrawPicker(&key);
    ImGui::End();
    ImGui::Render();
  };
  frame(true);
  frame();
  auto* popup = ImGui::FindWindowByName("Components##UiAreaAnnotatorPicker");
  ASSERT_NE(popup, nullptr);
  ASSERT_FALSE(popup->DC.ChildWindows.empty());
  auto* list = popup->DC.ChildWindows.front();
  auto& io = ImGui::GetIO();
  io.AddMousePosEvent(list->InnerRect.Min.x + 10, list->InnerRect.Min.y + 10);
  frame();
  io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
  frame();
  io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
  frame();
  EXPECT_EQ(key, "yaze.input_hex_byte");
  frame(true);
  frame();
  io.AddKeyEvent(ImGuiKey_Escape, true);
  frame();
  io.AddKeyEvent(ImGuiKey_Escape, false);
  frame();
  EXPECT_EQ(key, "yaze.input_hex_byte");
  EXPECT_TRUE(ImGui::GetCurrentContext()->OpenPopupStack.empty());
}

TEST_F(UiAreaAnnotatorTest,
       DrawOverlayCaptureClickDragAndViewerHoldAcrossScaleMatrix) {
  auto& mgr = gui::ThemeManager::Get();
  mgr.SetInterfaceScale(1.0f);
  mgr.ApplyTheme(gui::kCharcoalThemeName);

  UiAreaAnnotator annotator;
  UiAnnotatorContext ctx;
  ctx.active_editor = "Dungeon";
  ctx.detail_context = "Room $036";
  std::vector<std::string> toasts;
  ctx.notify_toast = [&](const std::string& msg) {
    toasts.push_back(msg);
  };

  constexpr float kScales[] = {0.9f, 1.0f, 1.25f, 1.5f};
  for (float scale : kScales) {
    ImGui::GetStyle().FontScaleMain = scale;
    mgr.UpdateTransition();

    annotator.StartCapture();
    EXPECT_TRUE(annotator.is_capturing());

    auto draw_sample_and_overlay = [&](bool* out_popover_open = nullptr) {
      ImGui::NewFrame();
      ImGui::SetNextWindowPos(ImVec2(100.0f, 100.0f), ImGuiCond_Always);
      ImGui::SetNextWindowSize(ImVec2(400.0f, 300.0f), ImGuiCond_Always);
      ImGui::Begin("Sample Panel###sample.panel");
      ImGui::End();
      annotator.DrawOverlay(ctx);
      if (out_popover_open != nullptr) {
        *out_popover_open =
            ImGui::IsPopupOpen("UI Area Feedback##UiAreaAnnotatorPopover");
      }
      ImGui::Render();
    };

    ImGui::GetIO().AddMousePosEvent(220.0f, 180.0f);
    draw_sample_and_overlay();

    const ImGuiWindow* overlay =
        ImGui::FindWindowByName("##UiAreaAnnotatorOverlay");
    ASSERT_NE(overlay, nullptr);

    // Click and drag across the sample panel, then release to open popover.
    ImGui::GetIO().AddMouseButtonEvent(ImGuiMouseButton_Left, true);
    draw_sample_and_overlay();

    ImGui::GetIO().AddMousePosEvent(340.0f, 250.0f);
    draw_sample_and_overlay();

    bool popup_open_in_frame = false;
    ImGui::GetIO().AddMouseButtonEvent(ImGuiMouseButton_Left, false);
    draw_sample_and_overlay(&popup_open_in_frame);

    EXPECT_FALSE(annotator.is_capturing());
    EXPECT_TRUE(annotator.is_popover_open());
    EXPECT_TRUE(popup_open_in_frame);
    EXPECT_EQ(annotator.pending_target().panel_id, "sample.panel");
    EXPECT_FLOAT_EQ(annotator.pending_target().viewport_rect.w, 120.0f);
    EXPECT_FLOAT_EQ(annotator.pending_target().viewport_rect.h, 70.0f);

    const ImGuiWindow* popover =
        ImGui::FindWindowByName("UI Area Feedback##UiAreaAnnotatorPopover");
    ASSERT_NE(popover, nullptr);
    EXPECT_LE(popover->DC.CursorMaxPos.x,
              popover->Pos.x + popover->Size.x + 2.0f);

    // Escape closes the popover cleanly without crashing.
    ImGui::GetIO().AddKeyEvent(ImGuiKey_Escape, true);
    draw_sample_and_overlay();
    ImGui::GetIO().AddKeyEvent(ImGuiKey_Escape, false);
    EXPECT_FALSE(annotator.is_popover_open());

    // Viewer window + numbered pins render cleanly across every scale.
    if (annotator.annotations().empty()) {
      UiAnnotationRecord seeded;
      seeded.id = "seeded_1";
      seeded.note = "Check scaling alignment";
      seeded.active_editor = "Dungeon";
      seeded.detail_context = "Room $036";
      seeded.target.panel_id = "sample.panel";
      seeded.target.panel_display_name = "Sample Panel";
      seeded.target.viewport_rect = {160.0f, 150.0f, 110.0f, 50.0f};
      annotator.AddAnnotation(seeded);
    }
    annotator.set_show_pins(true);
    annotator.SetViewerOpen(true);
    draw_sample_and_overlay();
    const ImGuiWindow* viewer =
        ImGui::FindWindowByName("Saved UI Feedback##UiAreaAnnotatorList");
    ASSERT_NE(viewer, nullptr);
    EXPECT_LE(viewer->DC.CursorMaxPos.x, viewer->Pos.x + viewer->Size.x + 2.0f);
    annotator.SetViewerOpen(false);
  }

  // Single-click selection expands to a non-zero em-scaled box around cursor.
  ImGui::GetStyle().FontScaleMain = 1.0f;
  mgr.UpdateTransition();
  annotator.StartCapture();
  ImGui::GetIO().AddMousePosEvent(240.0f, 200.0f);
  auto draw_single_click_frame = [&]() {
    ImGui::NewFrame();
    ImGui::SetNextWindowPos(ImVec2(100.0f, 100.0f), ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(400.0f, 300.0f), ImGuiCond_Always);
    ImGui::Begin("Sample Panel###sample.panel");
    ImGui::End();
    annotator.DrawOverlay(ctx);
    ImGui::Render();
  };
  draw_single_click_frame();
  ImGui::GetIO().AddMouseButtonEvent(ImGuiMouseButton_Left, true);
  draw_single_click_frame();
  ImGui::GetIO().AddMouseButtonEvent(ImGuiMouseButton_Left, false);
  draw_single_click_frame();
  EXPECT_TRUE(annotator.is_popover_open());
  EXPECT_EQ(annotator.pending_target().panel_id, "sample.panel");
  EXPECT_GT(annotator.pending_target().viewport_rect.w, 20.0f);
  EXPECT_GT(annotator.pending_target().viewport_rect.h, 10.0f);

  // Escape cancels capture cleanly.
  annotator.StartCapture();
  draw_single_click_frame();
  ImGui::GetIO().AddKeyEvent(ImGuiKey_Escape, true);
  draw_single_click_frame();
  ImGui::GetIO().AddKeyEvent(ImGuiKey_Escape, false);
  EXPECT_FALSE(annotator.is_capturing());

  mgr.SetInterfaceScale(1.0f);
  mgr.ApplyClassicYazeTheme(gui::DensityPreset::kNormal);
}

}  // namespace
}  // namespace yaze::editor
