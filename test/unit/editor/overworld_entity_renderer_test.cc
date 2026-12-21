#include "app/editor/overworld/entity/overworld_entity_renderer.h"

#include <limits>
#include <vector>

#include "app/editor/overworld/canvas/overworld_canvas_layout.h"
#include "app/gui/canvas/canvas.h"
#include "app/gui/core/theme_manager.h"
#include "gtest/gtest.h"
#include "imgui/imgui.h"
#include "rom/rom.h"
#include "test_utils/overworld_model_test_peer.h"
#include "zelda3/overworld/overworld.h"
#include "zelda3/overworld/overworld_entrance.h"
#include "zelda3/overworld/overworld_exit.h"
#include "zelda3/overworld/overworld_item.h"
#include "zelda3/sprite/sprite.h"

namespace yaze::editor {
namespace {

TEST(OverworldEntityRendererTest, MissingMapArtNeverReusesThePreviousPose) {
  zelda3::OverworldMap map;
  map.set_game_state(0);
  map.mutable_current_graphics()->assign(0x10000, 1);
  map.mutable_current_palette()->set_size(256);
  const auto read = [&]() {
    return OverworldEntityRenderer::PreviewForMap(map, 0, 0x08).image;
  };
  ASSERT_EQ(read().status, zelda3::SpritePreviewStatus::kOk);
  map.mutable_current_graphics()->pop_back();
  EXPECT_TRUE(read().indices.empty());
  map.mutable_current_graphics()->assign(0x10000, 2);
  map.mutable_current_palette()->set_size(255);
  EXPECT_TRUE(read().indices.empty());
  map.mutable_current_palette()->set_size(256);
  const auto restored = read();
  ASSERT_FALSE(restored.indices.empty());
  EXPECT_EQ(restored.indices.front(), 0xE2);
}

TEST(OverworldEntityRendererTest, SameSpriteUsesOwningMapAndPhase) {
  zelda3::OverworldMap a, b;
  for (auto* map : {&a, &b}) {
    map->mutable_current_graphics()->assign(0x10000, 1);
    map->mutable_current_palette()->set_size(256);
  }
  // The registered $08 pose uses OBJ 6. Identical pixels should resolve
  // through different $E1 entries on the two maps.
  (*a.mutable_current_palette())[0xE1] = gfx::SnesColor(uint16_t{0x001F});
  (*b.mutable_current_palette())[0xE1] = gfx::SnesColor(uint16_t{0x7C00});
  const auto first = OverworldEntityRenderer::PreviewForMap(a, 0, 0x08);
  const auto second = OverworldEntityRenderer::PreviewForMap(b, 0, 0x08);
  ASSERT_EQ(first.image.status, zelda3::SpritePreviewStatus::kOk);
  ASSERT_EQ(second.image.status, zelda3::SpritePreviewStatus::kOk);
  ASSERT_FALSE(first.image.indices.empty());
  EXPECT_EQ(first.image.indices.front(), 0xE1);
  EXPECT_EQ(first.image.indices, second.image.indices);
  EXPECT_GT(first.colors[0xE1].r, second.colors[0xE1].r);
  EXPECT_LT(first.colors[0xE1].b, second.colors[0xE1].b);
  EXPECT_EQ(OverworldEntityRenderer::PreviewForMap(b, 1, 0x08).image.status,
            zelda3::SpritePreviewStatus::kEmpty);
  b.set_game_state(1);
  b.mutable_current_graphics()->assign(0x10000, 2);
  const auto changed = OverworldEntityRenderer::PreviewForMap(b, 1, 0x08);
  ASSERT_FALSE(changed.image.indices.empty());
  EXPECT_EQ(changed.image.indices.front(), 0xE2);
}

TEST(OverworldEntityRendererTest,
     ShouldRenderEntityLabelsRespectsZoomThreshold) {
  EXPECT_FLOAT_EQ(kOverworldEntityLabelMinScale, 0.5f);
  EXPECT_TRUE(ShouldRenderEntityLabels(kOverworldEntityLabelMinScale));
  EXPECT_TRUE(ShouldRenderEntityLabels(0.75f));
  EXPECT_TRUE(ShouldRenderEntityLabels(1.0f));
  EXPECT_TRUE(ShouldRenderEntityLabels(2.0f));

  EXPECT_FALSE(ShouldRenderEntityLabels(0.499f));
  EXPECT_FALSE(ShouldRenderEntityLabels(0.25f));
  EXPECT_FALSE(ShouldRenderEntityLabels(0.2f));
  EXPECT_FALSE(ShouldRenderEntityLabels(0.1f));
  EXPECT_FALSE(ShouldRenderEntityLabels(0.0f));
  EXPECT_FALSE(ShouldRenderEntityLabels(-1.0f));
  EXPECT_FALSE(
      ShouldRenderEntityLabels(std::numeric_limits<float>::quiet_NaN()));
  EXPECT_FALSE(
      ShouldRenderEntityLabels(std::numeric_limits<float>::infinity()));
  EXPECT_FALSE(
      ShouldRenderEntityLabels(-std::numeric_limits<float>::infinity()));
}

TEST(OverworldEntityRendererTest,
     FitZoomHidesEntityTextLabelsWhileKeepingBoxesAndHover) {
  ImGuiContext* context = ImGui::CreateContext();
  ImGui::SetCurrentContext(context);
  ImGuiIO& io = ImGui::GetIO();
  io.DisplaySize = ImVec2(1280, 960);
  io.DeltaTime = 1.0f / 60.0f;
  io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
  gui::ThemeManager::Get().ApplyClassicYazeTheme();

  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(0x200000, 0)).ok());
  zelda3::Overworld overworld(&rom);
  zelda3::OverworldModelTestPeer::SetLoaded(overworld, true);

  overworld.mutable_entrances()->emplace_back(64, 64, 0x05, 0x00, 0x0000,
                                              false);
  overworld.mutable_exits()->emplace_back(0x10, 0x40, 0, 0, 0, 128, 128, 0, 0,
                                          0, 0, 0, 0);
  // Keep the item on Light World $00 so it stays inside the viewport clip rect
  // at both fit zoom (0.2x) and the 0.5x label threshold.
  overworld.mutable_all_items()->emplace_back(3, 0x00, 320, 320, false);
  overworld.mutable_sprites(0)->emplace_back(std::vector<uint8_t>{}, 0x80, 0x09,
                                             0, 0, 96, 96);

  gui::Canvas canvas;
  OverworldEntityRenderer renderer(&overworld, &canvas);
  const OverworldCanvasLayout unified(OverworldCanvasLayoutMode::kUnified);

  auto render_entities = [&](float scale, ImVec2 mouse_pos) -> int {
    io.AddMousePosEvent(mouse_pos.x, mouse_pos.y);
    ImGui::NewFrame();
    ImGui::SetNextWindowPos(ImVec2(0, 0), ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(1280, 960), ImGuiCond_Always);
    ImGui::Begin("EntityRendererTestHost", nullptr,
                 ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoMove |
                     ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoCollapse);
    ImDrawList* draw_list = ImGui::GetWindowDrawList();
    const int vtx_before = draw_list->VtxBuffer.Size;
    gui::CanvasRuntime rt;
    rt.draw_list = draw_list;
    rt.canvas_p0 = ImVec2(0, 0);
    rt.scrolling = ImVec2(0, 0);
    rt.scale = scale;
    renderer.DrawAllEntities(rt, unified, /*current_world=*/0,
                             /*game_state=*/0);
    const int vtx_added = draw_list->VtxBuffer.Size - vtx_before;
    ImGui::End();
    ImGui::Render();
    return vtx_added;
  };

  // Below threshold (fit zoom): marker boxes draw and hover works, while labels
  // are suppressed (varying item label length adds zero vertices).
  const ImVec2 dw_block = unified.BlockOrigin(1);
  const ImVec2 dw_exit_hover((dw_block.x + 132.0f) * 0.2f,
                             (dw_block.y + 132.0f) * 0.2f);
  const int vtx_fit_short = render_entities(0.2f, dw_exit_hover);
  EXPECT_GT(vtx_fit_short, 0);
  ASSERT_NE(renderer.hovered_entity(), nullptr);
  EXPECT_EQ(renderer.hovered_entity()->entity_type_,
            zelda3::GameEntity::EntityType::kExit);
  EXPECT_EQ((*overworld.mutable_exits())[0].entity_id_, 0);

  (*overworld.mutable_all_items())[0].id_ = 15;  // "Green Soldier" (longer)
  const int vtx_fit_long = render_entities(0.2f, ImVec2(-10, -10));
  EXPECT_EQ(vtx_fit_long, vtx_fit_short);

  // At and above threshold: entity labels render in addition to marker boxes.
  (*overworld.mutable_all_items())[0].id_ = 3;  // "Bee"
  const int vtx_threshold_short = render_entities(0.5f, ImVec2(-10, -10));
  EXPECT_GT(vtx_threshold_short, vtx_fit_short);

  (*overworld.mutable_all_items())[0].id_ = 15;  // "Green Soldier"
  const int vtx_threshold_long = render_entities(0.5f, ImVec2(-10, -10));
  EXPECT_GT(vtx_threshold_long, vtx_threshold_short);

  ImGui::DestroyContext(context);
}

TEST(OverworldEntityRendererTest,
     PerTypeVisibilityFiltersExcludeHiddenTypesFromDrawHoverAndOverlap) {
  ImGuiContext* context = ImGui::CreateContext();
  ImGui::SetCurrentContext(context);
  ImGuiIO& io = ImGui::GetIO();
  io.DisplaySize = ImVec2(1280, 960);
  io.DeltaTime = 1.0f / 60.0f;
  io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
  gui::ThemeManager::Get().ApplyClassicYazeTheme();

  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(0x200000, 0)).ok());
  zelda3::Overworld overworld(&rom);
  zelda3::OverworldModelTestPeer::SetLoaded(overworld, true);

  // Stack all 5 editable entity kinds at the exact same position on LW $00 so
  // overlap hit lists exercise every type simultaneously.
  overworld.mutable_entrances()->emplace_back(64, 64, 0x05, 0x00, 0x0000,
                                              /*hole=*/false);
  overworld.mutable_holes()->emplace_back(64, 64, 0x06, 0x00, 0x0000,
                                          /*hole=*/true);
  overworld.mutable_exits()->emplace_back(0x10, 0x00, 0, 0, 0, 64, 64, 0, 0, 0,
                                          0, 0, 0);
  overworld.mutable_all_items()->emplace_back(3, 0x00, 64, 64, false);
  overworld.mutable_sprites(0)->emplace_back(std::vector<uint8_t>{}, 0x00, 0x09,
                                             0, 0, 64, 64);

  gui::Canvas canvas;
  OverworldEntityRenderer renderer(&overworld, &canvas);

  auto render_at = [&](const OverworldCanvasLayout& layout,
                       ImVec2 mouse_pos) -> int {
    io.AddMousePosEvent(mouse_pos.x, mouse_pos.y);
    ImGui::NewFrame();
    ImGui::SetNextWindowPos(ImVec2(0, 0), ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(1280, 960), ImGuiCond_Always);
    ImGui::Begin("EntityVisibilityTestHost", nullptr,
                 ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoMove |
                     ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoCollapse);
    ImDrawList* draw_list = ImGui::GetWindowDrawList();
    const int vtx_before = draw_list->VtxBuffer.Size;
    gui::CanvasRuntime rt;
    rt.draw_list = draw_list;
    rt.canvas_p0 = ImVec2(0, 0);
    rt.scrolling = ImVec2(0, 0);
    rt.scale = 1.0f;
    rt.hovered = true;
    renderer.DrawAllEntities(rt, layout, /*current_world=*/0,
                             /*game_state=*/0);
    const int vtx_added = draw_list->VtxBuffer.Size - vtx_before;
    ImGui::End();
    ImGui::Render();
    return vtx_added;
  };

  auto has_type = [&](zelda3::GameEntity::EntityType type,
                      bool require_hole = false, bool check_hole = false) {
    for (const auto* hit : renderer.hover_hits()) {
      if (hit->entity_type_ != type) {
        continue;
      }
      if (check_hole) {
        const auto* ent = static_cast<const zelda3::OverworldEntrance*>(hit);
        if (ent->is_hole_ != require_hole) {
          continue;
        }
      }
      return true;
    }
    return false;
  };

  const ImVec2 hit_pos(68.0f, 68.0f);
  for (const auto mode : {OverworldCanvasLayoutMode::kSingleWorld,
                          OverworldCanvasLayoutMode::kSplitView}) {
    const OverworldCanvasLayout layout(mode);

    renderer.set_entity_visibility(OverworldEntityVisibility::All());
    EXPECT_GT(render_at(layout, hit_pos), 0);
    EXPECT_EQ(renderer.hover_hits().size(), 5u);
    ASSERT_NE(renderer.hovered_entity(), nullptr);

    // Hiding sprites removes only sprites from hover and overlap hits.
    OverworldEntityVisibility vis = OverworldEntityVisibility::All();
    vis.sprites = false;
    renderer.set_entity_visibility(vis);
    EXPECT_EQ(renderer.hover_hits().size(), 4u);
    EXPECT_FALSE(has_type(zelda3::GameEntity::EntityType::kSprite));
    EXPECT_GT(render_at(layout, hit_pos), 0);
    EXPECT_EQ(renderer.hover_hits().size(), 4u);
    EXPECT_FALSE(has_type(zelda3::GameEntity::EntityType::kSprite));

    // Hiding holes keeps entrances visible and clickable; hiding entrances
    // keeps holes visible and clickable.
    vis = OverworldEntityVisibility::All();
    vis.holes = false;
    renderer.set_entity_visibility(vis);
    EXPECT_GT(render_at(layout, hit_pos), 0);
    EXPECT_TRUE(has_type(zelda3::GameEntity::EntityType::kEntrance,
                         /*require_hole=*/false, /*check_hole=*/true));
    EXPECT_FALSE(has_type(zelda3::GameEntity::EntityType::kEntrance,
                          /*require_hole=*/true, /*check_hole=*/true));

    vis = OverworldEntityVisibility::All();
    vis.entrances = false;
    renderer.set_entity_visibility(vis);
    EXPECT_GT(render_at(layout, hit_pos), 0);
    EXPECT_FALSE(has_type(zelda3::GameEntity::EntityType::kEntrance,
                          /*require_hole=*/false, /*check_hole=*/true));
    EXPECT_TRUE(has_type(zelda3::GameEntity::EntityType::kEntrance,
                         /*require_hole=*/true, /*check_hole=*/true));

    // Hiding items or exits excludes each independently.
    vis = OverworldEntityVisibility::All();
    vis.items = false;
    vis.exits = false;
    renderer.set_entity_visibility(vis);
    EXPECT_GT(render_at(layout, hit_pos), 0);
    EXPECT_FALSE(has_type(zelda3::GameEntity::EntityType::kItem));
    EXPECT_FALSE(has_type(zelda3::GameEntity::EntityType::kExit));
    EXPECT_EQ(renderer.hover_hits().size(), 3u);

    // Stale selected entity is cleared when its type is hidden.
    auto* item_ptr = &(*overworld.mutable_all_items())[0];
    renderer.set_entity_visibility(OverworldEntityVisibility::All());
    renderer.SetSelectedEntity(item_ptr);
    EXPECT_EQ(renderer.selected_entity(), item_ptr);
    vis = OverworldEntityVisibility::All();
    vis.items = false;
    renderer.set_entity_visibility(vis);
    EXPECT_EQ(renderer.selected_entity(), nullptr);

    // Hiding every type draws zero geometry and produces no hover/overlap hits.
    OverworldEntityVisibility none;
    none.sprites = false;
    none.items = false;
    none.entrances = false;
    none.holes = false;
    none.exits = false;
    none.warps = false;
    renderer.set_entity_visibility(none);
    EXPECT_EQ(render_at(layout, hit_pos), 0);
    EXPECT_TRUE(renderer.hover_hits().empty());
    EXPECT_EQ(renderer.hovered_entity(), nullptr);
  }

  // Warps toggle stays synced with show_fly_locations().
  OverworldEntityVisibility warp_off = OverworldEntityVisibility::All();
  warp_off.warps = false;
  renderer.set_entity_visibility(warp_off);
  EXPECT_FALSE(renderer.show_fly_locations());
  renderer.set_show_fly_locations(true);
  EXPECT_TRUE(renderer.entity_visibility().warps);

  ImGui::DestroyContext(context);
}

}  // namespace
}  // namespace yaze::editor
