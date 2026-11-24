#include "app/editor/graphics/trade_chain_panel.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "app/editor/graphics/custom_gfx_preview_cache.h"
#include "app/editor/graphics/graphics_editor.h"
#include "app/editor/graphics/graphics_scratch_asset.h"
#include "app/editor/layout/layout_presets.h"
#include "app/editor/system/workspace/panel_admission.h"
#include "app/editor/system/workspace/workspace_window_manager.h"
#include "app/gui/automation/widget_id_registry.h"
#include "core/custom_gfx_manifest.h"
#include "core/project.h"
#include "core/trade_chain_manifest.h"
#include "imgui/imgui.h"
#include "imgui/imgui_internal.h"

namespace yaze::editor {
namespace {

namespace fs = std::filesystem;

class TradeChainPanelTest : public ::testing::Test {
 protected:
  void SetUp() override {
    root_ = fs::temp_directory_path() /
            ("yaze-trade-chain-panel-" +
             std::to_string(
                 std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(root_ / "Data/graphics");

    previous_ = ImGui::GetCurrentContext();
    context_ = ImGui::CreateContext();
    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = ImVec2(1440, 900);
    io.DeltaTime = 1.0f / 60.0f;
    io.ConfigInputTrickleEventQueue = false;
    io.BackendFlags |= ImGuiBackendFlags_RendererHasVtxOffset;
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
  }

  void TearDown() override {
    gui::WidgetIdRegistry::Instance().Clear();
    ImGui::DestroyContext(context_);
    ImGui::SetCurrentContext(previous_);
    std::error_code ec;
    fs::remove_all(root_, ec);
  }

  void Frame(const std::function<void()>& draw, float width = 820.0f) {
    gui::WidgetIdRegistry::Instance().Clear();
    ImGui::NewFrame();
    ImGui::SetNextWindowPos(ImVec2(10, 10), ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(width, 720), ImGuiCond_Always);
    ImGui::Begin("TradeChainHost", nullptr, ImGuiWindowFlags_NoSavedSettings);
    draw();
    ImGui::End();
    ImGui::Render();
  }

  std::optional<gui::WidgetIdRegistry::WidgetInfo> FindWidget(
      const char* name) {
    const std::string normalized = gui::WidgetIdRegistry::NormalizeLabel(name);
    for (const auto& [key, info] :
         gui::WidgetIdRegistry::Instance().GetAllWidgets()) {
      if (info.label == normalized || key.find(name) != std::string::npos) {
        return info;
      }
    }
    return std::nullopt;
  }

  void Click(const char* name, const std::function<void()>& frame) {
    const auto info = FindWidget(name);
    ASSERT_TRUE(info.has_value()) << "Missing widget: " << name;
    auto& io = ImGui::GetIO();
    io.AddMousePosEvent((info->bounds.min_x + info->bounds.max_x) * 0.5f,
                        (info->bounds.min_y + info->bounds.max_y) * 0.5f);
    frame();
    io.AddMouseButtonEvent(0, true);
    frame();
    io.AddMouseButtonEvent(0, false);
    frame();
    frame();
  }

  void WriteFile(const fs::path& path, const std::string& bytes) {
    fs::create_directories(path.parent_path());
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    ASSERT_TRUE(out.good());
  }

  std::string ReadFile(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), {});
  }

  fs::path root_;
  ImGuiContext* previous_ = nullptr;
  ImGuiContext* context_ = nullptr;
};

TEST_F(TradeChainPanelTest, WindowContentPolicyAndLayoutPresetMembership) {
  TradeChainPanel panel;
  EXPECT_EQ(panel.GetId(), "graphics.trade_chains");
  EXPECT_EQ(panel.GetDisplayName(), "Trade Chains");
  EXPECT_EQ(panel.GetEditorCategory(), "Graphics");
  EXPECT_FALSE(panel.IsVisibleByDefault());
  const auto policy = panel.GetPresentationPolicy();
  EXPECT_TRUE(policy.declared);
  EXPECT_EQ(policy.role, WindowPresentationRole::kOptionalPopOut);

  const auto preset = LayoutPresets::GetDefaultPreset(EditorType::kGraphics);
  EXPECT_EQ(preset.default_visible_panels.size(), 3u);
  EXPECT_EQ(std::find(preset.default_visible_panels.begin(),
                      preset.default_visible_panels.end(),
                      LayoutPresets::Panels::kGraphicsTradeChains),
            preset.default_visible_panels.end());
  EXPECT_NE(
      std::find(preset.optional_panels.begin(), preset.optional_panels.end(),
                LayoutPresets::Panels::kGraphicsTradeChains),
      preset.optional_panels.end());
  EXPECT_EQ(
      preset.panel_positions.at(LayoutPresets::Panels::kGraphicsTradeChains),
      DockPosition::Bottom);
}

TEST_F(TradeChainPanelTest,
       HorizontalChainStripThumbnailsReorderAndInspectorActions) {
  // Build a 1024-byte 2BPP custom graphics asset + 32-byte BGR555 palette.
  GraphicsScratchAsset custom_icon;
  custom_icon.name = "icon_sheet";
  custom_icon.bpp = 2;
  custom_icon.pixels[0] = 3;
  custom_icon.pixels[8] = 2;
  auto enc = EncodeScratchBin(custom_icon);
  ASSERT_TRUE(enc.ok());
  WriteFile(
      root_ / "Data/graphics/sample_icon.2bpp",
      std::string(reinterpret_cast<const char*>(enc->data()), enc->size()));

  std::string pal(32, '\0');
  pal[6] = 0x1F;
  pal[7] = 0x00;
  WriteFile(root_ / "Data/graphics/sample_icon.pal", pal);

  const std::string gfx_manifest_json = R"json({
    "schema_version": 2,
    "assets": [{
      "id": "icon_alpha",
      "label": "Icon Alpha",
      "bpp": 2,
      "yaze_4bpp_bin": "Data/graphics/sample_icon.2bpp",
      "yaze_pal": "Data/graphics/sample_icon.pal",
      "tile_layout": {"pages": [{"offset": 0, "hex": "0x0000", "label": "Page 0"}]}
    }]
  })json";
  auto gfx_manifest = core::CustomGfxManifest::Parse(
      gfx_manifest_json, root_ / "Data/graphics/yaze_editable_manifest.json",
      root_);
  ASSERT_TRUE(gfx_manifest.ok());

  const fs::path trade_path =
      root_ / core::TradeChainManifest::kDefaultRelativePath;
  const std::string trade_json = R"json({
    "schema_version": 1,
    "chains": [{
      "id": "chain_alpha",
      "title": "Alpha Chain",
      "save_address": "0x7EF43D",
      "max_steps": 6,
      "steps": [
        {
          "step_index": 1,
          "label": "step_01",
          "icon_asset_id": "icon_alpha",
          "icon_source": "Data/graphics/sample_icon.2bpp",
          "icon_tiles": [0, 1, 16, 17],
          "icon_palette": 2,
          "giver_sprite_id": "0xE8",
          "giver_subtype": 1,
          "giver_asset_id": "icon_alpha",
          "location_kind": "overworld",
          "location_id": "0x10",
          "dialogue_id": "0x0123",
          "reward_item_id": "0x16"
        },
        {
          "step_index": 2,
          "label": "step_02",
          "icon_source": "Data/graphics/sample_icon.2bpp",
          "icon_tiles": [0, 1],
          "icon_palette": 3,
          "giver_sprite_id": "0x55",
          "giver_subtype": 0,
          "location_kind": "room",
          "location_id": "0x11A",
          "dialogue_id": 200,
          "reward_item_id": "0x16"
        }
      ]
    }]
  })json";
  WriteFile(trade_path, trade_json);

  CustomGfxPreviewCache cache;
  TradeChainPanel panel;
  panel.SetCustomPreviewCache(&cache);
  panel.SetCustomGfxManifest(*gfx_manifest);
  ASSERT_TRUE(panel.LoadFromFile(trade_path, root_).ok());

  std::string opened_icon_asset;
  std::string opened_icon_src;
  int previewed_sprite_id = -1;
  std::string previewed_asset_id;
  std::vector<std::pair<core::TradeLocationKind, int>> jumped_locations;

  panel.SetOpenIconCallback(
      [&](const std::string& asset_id, const std::string& src, size_t) {
        opened_icon_asset = asset_id;
        opened_icon_src = src;
        return absl::OkStatus();
      });
  panel.SetPreviewSpriteCallback(
      [&](int sprite_id, int, const std::string& asset_id) {
        previewed_sprite_id = sprite_id;
        previewed_asset_id = asset_id;
        return absl::OkStatus();
      });
  panel.SetLocationJumpCallback([&](core::TradeLocationKind kind, int loc_id) {
    jumped_locations.emplace_back(kind, loc_id);
    return absl::OkStatus();
  });

  const auto frame = [&] {
    Frame([&] {
      bool open = true;
      panel.Draw(&open);
    });
  };
  frame();
  frame();

  // Verify thumbnail decoded via CustomGfxPreviewCache and widgets registered.
  EXPECT_NE(cache.Find("icon_alpha", 0), nullptr);
  EXPECT_TRUE(FindWidget("Trade step 0").has_value());
  EXPECT_TRUE(FindWidget("Trade step 1").has_value());
  EXPECT_TRUE(FindWidget("Add Trade Step").has_value());
  EXPECT_TRUE(FindWidget("Move Step Up").has_value());
  EXPECT_TRUE(FindWidget("Move Step Down").has_value());
  EXPECT_TRUE(FindWidget("Edit Icon in Pixel Editor").has_value());
  EXPECT_TRUE(FindWidget("Preview Sprite").has_value());
  EXPECT_TRUE(FindWidget("Jump to Location").has_value());

  // Click actions on step 0 ("step_01").
  Click("Edit Icon in Pixel Editor", frame);
  EXPECT_EQ(opened_icon_asset, "icon_alpha");
  EXPECT_EQ(opened_icon_src, "Data/graphics/sample_icon.2bpp");

  Click("Preview Sprite", frame);
  EXPECT_EQ(previewed_sprite_id, 0xE8);
  EXPECT_EQ(previewed_asset_id, "icon_alpha");

  Click("Jump to Location", frame);
  ASSERT_EQ(jumped_locations.size(), 1u);
  EXPECT_EQ(jumped_locations[0].first, core::TradeLocationKind::kOverworld);
  EXPECT_EQ(jumped_locations[0].second, 0x10);

  // Select step 1 ("step_02") -> jump to room 0x11A, then move up & add/remove.
  Click("Trade step 1", frame);
  EXPECT_EQ(panel.selected_step_index(), 1u);
  Click("Jump to Location", frame);
  ASSERT_EQ(jumped_locations.size(), 2u);
  EXPECT_EQ(jumped_locations[1].first, core::TradeLocationKind::kRoom);
  EXPECT_EQ(jumped_locations[1].second, 0x11A);

  Click("Move Step Up", frame);
  EXPECT_EQ(panel.selected_step_index(), 0u);
  ASSERT_NE(panel.SelectedChain(), nullptr);
  EXPECT_EQ(panel.SelectedChain()->steps[0].label, "step_02");
  EXPECT_EQ(panel.SelectedChain()->steps[0].step_index, 1);
  EXPECT_EQ(panel.SelectedChain()->steps[1].label, "step_01");
  EXPECT_EQ(panel.SelectedChain()->steps[1].step_index, 2);
  EXPECT_TRUE(panel.HasPendingChanges());

  Click("Move Step Down", frame);
  EXPECT_EQ(panel.selected_step_index(), 1u);
  EXPECT_EQ(panel.SelectedChain()->steps[0].label, "step_01");
  EXPECT_EQ(panel.SelectedChain()->steps[1].label, "step_02");

  Click("Add Trade Step", frame);
  EXPECT_EQ(panel.SelectedChain()->steps.size(), 3u);
  EXPECT_EQ(panel.selected_step_index(), 2u);

  Click("Remove Trade Step", frame);
  EXPECT_EQ(panel.SelectedChain()->steps.size(), 2u);
  EXPECT_EQ(panel.selected_step_index(), 1u);
}

TEST_F(TradeChainPanelTest,
       AtomicSaveAndSyncValidatesFirstAndPropagatesErrors) {
  const fs::path trade_path =
      root_ / core::TradeChainManifest::kDefaultRelativePath;
  TradeChainPanel panel;
  ASSERT_TRUE(panel.CreateNewManifest(trade_path, root_).ok());
  panel.SelectedChain()->steps[0].icon_asset_id = "icon_alpha";
  ASSERT_TRUE(panel.SaveManifest().ok());
  const std::string initial_bytes = ReadFile(trade_path);

  int sync_calls = 0;
  bool sync_should_fail = false;
  panel.SetSyncCallbacks(
      [&](const std::string& asset_id) -> absl::Status {
        ++sync_calls;
        EXPECT_EQ(asset_id, "icon_alpha");
        return sync_should_fail ? absl::InternalError("sync command failed")
                                : absl::OkStatus();
      },
      [](const std::string& asset_id) { return !asset_id.empty(); },
      []() { return std::nullopt; }, []() { return std::string(); }, []() {});

  // Validation error blocks SaveAndSync before touching disk or invoking sync.
  panel.SelectedChain()->steps[0].icon_palette = 9;
  panel.MarkDirty();
  EXPECT_FALSE(panel.SaveAndSync().ok());
  EXPECT_EQ(sync_calls, 0);
  EXPECT_TRUE(panel.HasPendingChanges());
  EXPECT_EQ(ReadFile(trade_path), initial_bytes);

  // Fix validation error and verify atomic manifest save precedes sync.
  panel.SelectedChain()->steps[0].icon_palette = 2;
  panel.SelectedChain()->steps[0].label = "step_01_synced";
  sync_should_fail = true;
  EXPECT_FALSE(panel.SaveAndSync().ok());
  EXPECT_EQ(sync_calls, 1);
  EXPECT_TRUE(panel.status_is_error());
  // Manifest itself was valid and persisted atomically before sync failed.
  EXPECT_FALSE(panel.HasPendingChanges());

  sync_should_fail = false;
  EXPECT_TRUE(panel.SaveAndSync().ok());
  EXPECT_EQ(sync_calls, 2);
  EXPECT_FALSE(panel.status_is_error());

  auto reloaded = core::TradeChainManifest::LoadFromFile(trade_path, root_);
  ASSERT_TRUE(reloaded.ok());
  EXPECT_EQ(reloaded->chains[0].steps[0].label, "step_01_synced");
  EXPECT_EQ(reloaded->chains[0].steps[0].icon_palette, 2);
}

TEST_F(TradeChainPanelTest,
       GraphicsEditorRegistersTradePanelAndOpensIconAndSpritePreview) {
  // Create a minimal 64-byte (4-tile) 2BPP sample icon under temp code_root.
  std::string tiny_2bpp(64, '\0');
  tiny_2bpp[0] = static_cast<char>(0xFF);
  WriteFile(root_ / "Data/graphics/sample_icon.2bpp", tiny_2bpp);

  project::YazeProject proj;
  proj.filepath = (root_ / "project.yaze").string();
  proj.code_folder = root_.string();
  proj.name = "Trade Integration Test";
  ASSERT_TRUE(proj.Save().ok());

  WorkspaceWindowManager wm;
  wm.RegisterSession(0);
  wm.SetActiveSession(0);

  GraphicsEditor editor;
  EditorDependencies deps;
  deps.window_manager = &wm;
  deps.project = &proj;
  deps.session_id = 0;
  editor.SetDependencies(deps);
  editor.Initialize();

  const auto* descriptor = wm.GetWindowDescriptor(0, "graphics.trade_chains");
  ASSERT_NE(descriptor, nullptr);
  EXPECT_TRUE(descriptor->presentation.declared);
  EXPECT_EQ(descriptor->presentation.role,
            WindowPresentationRole::kOptionalPopOut);
  EXPECT_TRUE(AuditPanelAdmission(wm, 0).empty());

  // Open short 2BPP icon directly in Pixel Editor and verify scratch + window.
  ASSERT_TRUE(
      editor.OpenTradeIconInPixelEditor("", "Data/graphics/sample_icon.2bpp", 0)
          .ok());
  EXPECT_TRUE(editor.state().active_scratch_asset_id.has_value());
  EXPECT_TRUE(wm.IsWindowOpen(0, "graphics.pixel_editor"));
  auto* art = editor.character_artwork();
  ASSERT_NE(art, nullptr);
  ASSERT_TRUE(art->PaintSelectedPixel(31, 7, 2).ok());
  ASSERT_TRUE(editor.SaveScratchAssets().ok());
  auto expected = tiny_2bpp;
  expected[63] = 1;
  EXPECT_EQ(ReadFile(root_ / "Data/graphics/sample_icon.2bpp"), expected);
  ASSERT_TRUE(editor
                  .OpenProjectSourceInPixelEditor(
                      root_ / "Data/graphics/sample_icon.2bpp", 2, 0)
                  .ok());
  EXPECT_EQ(art->AssetById(art->selected_id())->pixels[7 * 128 + 31], 2);

  // Trigger sprite preview and verify Usage Preview opens on Assembled tab.
  wm.CloseWindow(0, "graphics.usage_preview");
  ASSERT_TRUE(editor.PreviewTradeSprite(0x42, 0, "").ok());
  EXPECT_TRUE(wm.IsWindowOpen(0, "graphics.usage_preview"));
}

}  // namespace
}  // namespace yaze::editor
