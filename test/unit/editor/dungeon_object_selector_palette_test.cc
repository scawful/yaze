#include "app/editor/dungeon/dungeon_object_selector.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "absl/cleanup/cleanup.h"
#include "absl/strings/str_format.h"
#include "app/editor/dungeon/dungeon_canvas_viewer.h"
#include "app/editor/dungeon/dungeon_editor_v2.h"
#include "app/editor/dungeon/inspectors/door_editor_content.h"
#include "app/editor/dungeon/interaction/door_interaction_handler.h"
#include "app/editor/dungeon/ui/window/object_tile_editor_panel.h"
#include "app/gfx/resource/arena.h"
#include "app/gfx/types/snes_palette.h"
#include "app/gui/automation/widget_id_registry.h"
#include "app/gui/widgets/tile_selector_widget.h"
#include "core/features.h"
#include "core/project.h"
#include "core/source_artifact_publisher.h"
#include "framework/mock_renderer.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "imgui/imgui_internal.h"
#include "rom/rom.h"
#include "rom/snes.h"
#include "zelda3/dungeon/draw_routines/draw_routine_registry.h"
#include "zelda3/dungeon/draw_routines/draw_routine_symbology.h"
#include "zelda3/dungeon/dungeon_object_editor.h"
#include "zelda3/dungeon/expanded_entity_catalog.h"
#include "zelda3/dungeon/room_layer_manager.h"

namespace yaze {
namespace editor {

struct DungeonObjectSelectorTestAccess {
  static void DrawContextMenu(DungeonObjectSelector& selector, int id) {
    selector.DrawObjectContextMenu(id);
  }
  static void SetUsedHere(DungeonObjectSelector& selector, bool enabled) {
    selector.used_here_only_ = enabled;
  }
  static bool MatchesRoomUsage(const DungeonObjectSelector& selector, int id) {
    return selector.MatchesRoomUsage(id);
  }
  static zelda3::RoomObject MakePreviewObject(
      const DungeonObjectSelector& selector, int object_id) {
    return selector.MakePreviewObject(object_id);
  }

  static void ShowCustomAssets(DungeonObjectSelector& selector) {
    selector.browser_mode_ = DungeonObjectSelector::BrowserMode::kCustomAssets;
    selector.browser_state_.category = 9;  // Custom assets in the workbench.
  }

  static void ShowExpanded(DungeonObjectSelector& selector) {
    selector.browser_mode_ = DungeonObjectSelector::BrowserMode::kExpanded;
  }

  static void ShowSingleObject(DungeonObjectSelector& selector) {
    std::copy_n("0x000", 6, selector.object_search_buffer_);
    selector.enable_object_previews_ = false;
  }

  static absl::Status OpenExistingCustomObjectEditor(
      DungeonObjectSelector& selector, int16_t object_id, int subtype,
      int room_id) {
    return selector.OpenExistingCustomObjectEditor(object_id, subtype, room_id);
  }

  static void SynchronizePreviewCacheRoomContext(
      DungeonObjectSelector& selector, const zelda3::Room& room) {
    selector.SynchronizePreviewCacheRoomContext(room);
  }

  static uint32_t MakeLayoutCacheKey(int object_id, uint8_t preview_size,
                                     const zelda3::Room* room) {
    return DungeonObjectSelector::MakeLayoutCacheKey(object_id, preview_size,
                                                     room);
  }

  static void SeedPreviewCache(DungeonObjectSelector& selector,
                               uint64_t cache_key) {
    selector.preview_cache_[cache_key] =
        std::make_unique<gfx::BackgroundBuffer>(8, 8);
  }

  static size_t PreviewCacheSize(const DungeonObjectSelector& selector) {
    return selector.preview_cache_.size();
  }

  static gfx::Bitmap* SeedInitializedPreviewCache(
      DungeonObjectSelector& selector, uint64_t cache_key) {
    auto preview = std::make_unique<gfx::BackgroundBuffer>(8, 8);
    preview->EnsureBitmapInitialized();
    gfx::Bitmap* bitmap = &preview->bitmap();
    selector.preview_cache_[cache_key] = std::move(preview);
    return bitmap;
  }

  static void GetOrCreatePreview(DungeonObjectSelector& selector,
                                 const zelda3::RoomObject& object,
                                 gfx::BackgroundBuffer** preview) {
    selector.GetOrCreatePreview(object, preview);
  }

  static void SynchronizeCustomObjectGeneration(
      DungeonObjectSelector& selector) {
    selector.SynchronizeCustomObjectGeneration();
  }

  static absl::Status GetCustomObjectAssetStatus(
      DungeonObjectSelector& selector, int object_id, int subtype) {
    return selector.GetCustomObjectAssetStatus(object_id, subtype);
  }

  static size_t CustomAssetStatusCacheSize(
      const DungeonObjectSelector& selector) {
    return selector.custom_asset_status_cache_.size();
  }
};

namespace {

void StoreRomWord(std::vector<uint8_t>* data, uint32_t address, uint16_t word) {
  (*data)[address] = static_cast<uint8_t>(word & 0xFF);
  (*data)[address + 1] = static_cast<uint8_t>(word >> 8);
}

size_t ActiveArenaSurfaceCount() {
  const auto& arena = gfx::Arena::Get();
  return arena.GetSurfaceCount() - arena.GetPooledSurfaceCount();
}

class ScopedSelectorCustomObjectState {
 public:
  ScopedSelectorCustomObjectState()
      : previous_(zelda3::CustomObjectManager::Get().SnapshotState()),
        previous_enabled_(core::FeatureFlags::get().kEnableCustomObjects) {
    const auto nonce =
        std::chrono::steady_clock::now().time_since_epoch().count();
    path_ = std::filesystem::temp_directory_path() /
            ("yaze_selector_custom_object_" + std::to_string(nonce));
    std::filesystem::create_directories(path_);
    zelda3::CustomObjectManager::Get().Initialize(path_.string());
    zelda3::CustomObjectManager::Get().ClearObjectFileMap();
    core::FeatureFlags::get().kEnableCustomObjects = true;
    zelda3::DrawRoutineRegistry::Get().RefreshFeatureFlagMappings();
    const std::vector<uint8_t> bytes = {
        0x01, 0x00,  // count=1, jump=0
        0x10, 0x28,  // tile word
        0x00, 0x00,
    };
    std::ofstream output(path_ / "track_LR.bin", std::ios::binary);
    output.write(reinterpret_cast<const char*>(bytes.data()),
                 static_cast<std::streamsize>(bytes.size()));
  }

  ~ScopedSelectorCustomObjectState() {
    core::FeatureFlags::get().kEnableCustomObjects = previous_enabled_;
    zelda3::DrawRoutineRegistry::Get().RefreshFeatureFlagMappings();
    zelda3::CustomObjectManager::Get().RestoreState(previous_);
    std::error_code error;
    std::filesystem::remove_all(path_, error);
  }

  bool WriteRawAsset(const std::string& filename,
                     const std::vector<uint8_t>& bytes) const {
    std::ofstream output(path_ / filename, std::ios::binary);
    if (!output.is_open()) {
      return false;
    }
    output.write(reinterpret_cast<const char*>(bytes.data()),
                 static_cast<std::streamsize>(bytes.size()));
    return output.good();
  }

  const std::filesystem::path& path() const { return path_; }

 private:
  zelda3::CustomObjectManager::State previous_;
  bool previous_enabled_;
  std::filesystem::path path_;
};

// Pins the cache-invalidation contract for DungeonObjectSelector's preview
// cache.
//
// The cache entry key covers object/subtype and compact room-header fields;
// room ID, entrance graphics, and palette-group swaps invalidate the complete
// cache before lookup. None of those fields capture the *contents* of the
// active palette group, so
// switching dungeon palette banks (which the editor does via
// SetCurrentPaletteGroup, not by changing the slot value on the room) used
// to leave the cache holding entries whose colors were silently stale.
//
// The fix routes SetCurrentPaletteGroup through InvalidatePreviewCache.
// These tests pin that wiring without booting a renderer or ROM by
// observing the test-only invalidation counter.

TEST(DungeonObjectSelectorPaletteTest, SetCurrentPaletteGroupInvalidatesCache) {
  DungeonObjectSelector selector;
  EXPECT_EQ(selector.preview_cache_invalidations_for_testing(), 0u);

  selector.SetCurrentPaletteGroup(gfx::PaletteGroup("dungeon_main"));
  EXPECT_EQ(selector.preview_cache_invalidations_for_testing(), 1u)
      << "SetCurrentPaletteGroup must invalidate the preview cache so a "
         "subsequent palette-bank switch (e.g. green dungeon -> red dungeon "
         "with the same numeric slot) doesn't return stale colors";
}

TEST(DungeonObjectSelectorPaletteTest,
     RepeatedSetCurrentPaletteGroupInvalidatesEachTime) {
  // Each palette-group swap is conservatively treated as a distinct context,
  // even when the swap is to the same group. The cache rebuild cost is well
  // under one frame, and skipping invalidation here would require keeping a
  // fingerprint of the palette contents for equality comparison, which is
  // strictly worse than just rebuilding on demand.
  DungeonObjectSelector selector;
  selector.SetCurrentPaletteGroup(gfx::PaletteGroup("dungeon_main"));
  selector.SetCurrentPaletteGroup(gfx::PaletteGroup("ow_main"));
  selector.SetCurrentPaletteGroup(gfx::PaletteGroup("sprites_aux1"));
  EXPECT_EQ(selector.preview_cache_invalidations_for_testing(), 3u);
}

TEST(DungeonObjectSelectorPaletteTest,
     PreviewCardConstructionLeavesRomTilesLazy) {
  std::vector<uint8_t> rom_data(0x200000, 0);
  StoreRomWord(&rom_data, 0x842E, 0x0E9A);
  for (uint32_t address = 0x29EC; address < 0x29F4; address += 2) {
    StoreRomWord(&rom_data, address, 0x09EE);
  }
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::move(rom_data)).ok());
  DungeonObjectSelector selector(&rom);

  auto object =
      DungeonObjectSelectorTestAccess::MakePreviewObject(selector, 0x11F);
  EXPECT_EQ(object.id_, 0x11F);
  EXPECT_EQ(object.size_, zelda3::DefaultRoomObjectSizeForPlacement(0x11F));
  EXPECT_EQ(object.rom(), &rom);
  EXPECT_TRUE(object.mutable_tiles().empty())
      << "Constructing a card must not parse ROM tiles before a cache lookup";

  object.EnsureTilesLoaded();
  ASSERT_EQ(object.mutable_tiles().size(), 4u)
      << "The fixture must support a real load, not pass because ROM data is "
         "absent";
  for (const auto& tile : object.mutable_tiles()) {
    EXPECT_EQ(tile.id_, 0x1EE);
    EXPECT_EQ(tile.palette_, 2);
  }
  EXPECT_FALSE(rom.dirty());
}

TEST(DungeonObjectSelectorPaletteTest,
     LazyPreviewCardsReuseCorrectCachedBitmap) {
  std::vector<uint8_t> rom_data(0x200000, 0);
  StoreRomWord(&rom_data, 0x842E, 0x0E9A);
  for (uint32_t address = 0x29EC; address < 0x29F4; address += 2) {
    StoreRomWord(&rom_data, address, 0x09EE);
  }
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::move(rom_data)).ok());
  DungeonRoomStore rooms(&rom);
  auto& room = rooms[0];
  room.SetLoaded(true);
  auto& room_gfx =
      const_cast<std::array<uint8_t, 0x10000>&>(room.get_gfx_buffer());
  room_gfx.fill(9);
  DungeonObjectSelector selector(&rom);
  selector.set_rooms(&rooms);
  selector.set_current_room_id(0);

  auto first_card =
      DungeonObjectSelectorTestAccess::MakePreviewObject(selector, 0x11F);
  gfx::BackgroundBuffer* first_preview = nullptr;
  DungeonObjectSelectorTestAccess::GetOrCreatePreview(selector, first_card,
                                                      &first_preview);
  ASSERT_NE(first_preview, nullptr);
  const auto expected_pixels = first_preview->bitmap().mutable_data();
  EXPECT_NE(std::find(expected_pixels.begin(), expected_pixels.end(), 41),
            expected_pixels.end());
  EXPECT_TRUE(first_card.mutable_tiles().empty());
  const auto invalidations = selector.preview_cache_invalidations_for_testing();

  for (int frame = 0; frame < 3; ++frame) {
    auto card =
        DungeonObjectSelectorTestAccess::MakePreviewObject(selector, 0x11F);
    EXPECT_TRUE(card.mutable_tiles().empty());
    gfx::BackgroundBuffer* cached_preview = nullptr;
    DungeonObjectSelectorTestAccess::GetOrCreatePreview(selector, card,
                                                        &cached_preview);
    ASSERT_EQ(cached_preview, first_preview);
    EXPECT_EQ(cached_preview->bitmap().mutable_data(), expected_pixels);
    EXPECT_TRUE(card.mutable_tiles().empty());
    EXPECT_EQ(DungeonObjectSelectorTestAccess::PreviewCacheSize(selector), 1u);
    EXPECT_EQ(selector.preview_cache_invalidations_for_testing(),
              invalidations);
  }
  EXPECT_FALSE(rom.dirty());
}

TEST(DungeonObjectSelectorPaletteTest,
     UsedHereIsOptInAndFollowsLiveRoomObjects) {
  DungeonRoomStore rooms;
  rooms[1].SetLoaded(true);
  rooms[2].SetLoaded(true);
  rooms[1].GetTileObjects().emplace_back(0x31, 4, 4, 2, 0);
  rooms[2].GetTileObjects().emplace_back(0x22, 4, 4, 2, 0);
  DungeonObjectSelector selector;
  selector.set_rooms(&rooms);
  selector.set_current_room_id(1);
  EXPECT_TRUE(
      DungeonObjectSelectorTestAccess::MatchesRoomUsage(selector, 0x22));
  DungeonObjectSelectorTestAccess::SetUsedHere(selector, true);
  EXPECT_TRUE(
      DungeonObjectSelectorTestAccess::MatchesRoomUsage(selector, 0x31));
  EXPECT_FALSE(
      DungeonObjectSelectorTestAccess::MatchesRoomUsage(selector, 0x22));
  rooms[1].GetTileObjects().emplace_back(0x22, 8, 8, 2, 0);
  EXPECT_TRUE(
      DungeonObjectSelectorTestAccess::MatchesRoomUsage(selector, 0x22));
  rooms[1].GetTileObjects().pop_back();
  EXPECT_FALSE(
      DungeonObjectSelectorTestAccess::MatchesRoomUsage(selector, 0x22));
  selector.set_current_room_id(2);
  EXPECT_FALSE(
      DungeonObjectSelectorTestAccess::MatchesRoomUsage(selector, 0x31));
  EXPECT_TRUE(
      DungeonObjectSelectorTestAccess::MatchesRoomUsage(selector, 0x22));
  DungeonObjectSelectorTestAccess::SetUsedHere(selector, false);
  EXPECT_TRUE(
      DungeonObjectSelectorTestAccess::MatchesRoomUsage(selector, 0x31));
}

class DungeonObjectSelectorBrowsingTest : public ::testing::Test {
 protected:
  void SetUp() override {
    previous_context_ = ImGui::GetCurrentContext();
    context_ = ImGui::CreateContext();
    ImGui::SetCurrentContext(context_);
    auto& io = ImGui::GetIO();
    io.DisplaySize = ImVec2(1000, 900);
    io.DeltaTime = 1.0f / 60.0f;
    io.IniFilename = nullptr;
    io.LogFilename = nullptr;
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    custom_enabled_ = core::FeatureFlags::get().kEnableCustomObjects;
    core::FeatureFlags::get().kEnableCustomObjects = false;
    selector_ = std::make_unique<DungeonObjectSelector>();
    draw_ = [this] {
      selector_->DrawObjectAssetBrowser();
    };
  }

  void TearDown() override {
    selector_.reset();
    core::FeatureFlags::get().kEnableCustomObjects = custom_enabled_;
    zelda3::DrawRoutineRegistry::Get().RefreshFeatureFlagMappings();
    ImGui::DestroyContext(context_);
    ImGui::SetCurrentContext(previous_context_);
  }

  void Frame() {
    ImGui::NewFrame();
    ImGui::SetNextWindowPos(ImVec2(30, 30));
    ImGui::SetNextWindowSize(browser_size_);
    ImGui::Begin("QuietObjectBrowser", nullptr,
                 ImGuiWindowFlags_NoSavedSettings);
    draw_();
    ImGui::End();
    ImGui::Render();
  }

  bool HoverItem(ImGuiWindow* window, ImGuiID id) {
    const float x = window->WorkRect.Min.x + 24.0f;
    const float bottom =
        std::min(window->WorkRect.Max.y, window->Pos.y + window->Size.y);
    for (float y = window->WorkRect.Min.y + 4.0f; y < bottom; y += 8.0f) {
      ImGui::GetIO().AddMousePosEvent(x, y);
      Frame();
      if (context_->HoveredId == id) {
        return true;
      }
    }
    return false;
  }

  void ExpectNoTooltip() {
    for (const auto* window : context_->Windows) {
      EXPECT_FALSE(window->Active &&
                   (window->Flags & ImGuiWindowFlags_Tooltip));
    }
  }

  ImVec2 browser_size_{420, 760};
  std::unique_ptr<DungeonObjectSelector> selector_;
  std::function<void()> draw_;
  ImGuiContext* context_ = nullptr;
  ImGuiContext* previous_context_ = nullptr;
  bool custom_enabled_ = false;
};

TEST_F(DungeonObjectSelectorBrowsingTest, CardGapsDoNotPlaceAdjacentObjects) {
  auto& style = ImGui::GetStyle();
  style.FontScaleMain = 1.15f;
  style.FontScaleDpi = 1.f;
  style.ItemSpacing = {8, 4};
  int placements = 0;
  selector_->SetObjectSelectedCallback([&](const auto&) { ++placements; });
  for (float width : {621.f, 480.f, 320.f}) {
    SCOPED_TRACE(width);
    browser_size_ = {width, 692};
    Frame();
    Frame();
    ImGuiWindow* grid = nullptr;
    for (auto* window : context_->Windows) {
      if (window->Active &&
          std::string(window->Name).find("##ObjectGrid") != std::string::npos)
        grid = window;
    }
    ASSERT_NE(grid, nullptr);
    ASSERT_TRUE(HoverItem(grid, grid->GetID(0)));
    const auto layout =
        ResolveObjectPreviewGrid(grid->WorkRect.GetWidth(), 76.f * 1.15f, 4.f);
    ASSERT_GE(layout.columns, 2);
    const float start = grid->WorkRect.Min.x + layout.leading_inset;
    const float y = ImGui::GetMousePos().y + 12.f;
    const auto click = [&](float x) {
      ImGui::GetIO().AddMousePosEvent(x, y);
      Frame();
      ImGui::GetIO().AddMouseButtonEvent(0, true);
      Frame();
      ImGui::GetIO().AddMouseButtonEvent(0, false);
      Frame();
    };
    const int before = placements;
    click(start + layout.item_size + 1.f);
    ASSERT_EQ(placements, before);
    click(start + layout.item_size - 1.f);
    EXPECT_EQ(placements, before + 1);
    EXPECT_EQ(selector_->selected_object_id_for_testing(), 0);
    const int last = layout.columns - 1;
    click(start + last * (layout.item_size + 4.f) + layout.item_size - 1.f);
    EXPECT_EQ(placements, before + 2);
    EXPECT_EQ(selector_->selected_object_id_for_testing(), last);
  }
}

TEST_F(DungeonObjectSelectorBrowsingTest,
       OrdinaryHoverIsQuietAndKeepsGridFixed) {
  DungeonObjectSelectorTestAccess::ShowSingleObject(*selector_);
  int placements = 0;
  selector_->SetObjectSelectedCallback([&](const auto&) { ++placements; });
  Frame();
  Frame();
  ImGuiWindow* grid = nullptr;
  for (auto* window : context_->Windows) {
    if (std::string(window->Name).find("##ObjectGrid") != std::string::npos) {
      grid = window;
    }
  }
  ASSERT_NE(grid, nullptr);
  const ImVec2 initial_position = grid->Pos;
  const ImVec2 initial_size = grid->Size;
  ASSERT_TRUE(HoverItem(grid, grid->GetID(0)));
  for (int frame = 0; frame < 45; ++frame) {
    Frame();
    ExpectNoTooltip();
  }
  EXPECT_EQ(placements, 0);
  EXPECT_EQ(selector_->selected_object_id_for_testing(), -1);
  EXPECT_FLOAT_EQ(grid->Pos.y, initial_position.y);
  EXPECT_FLOAT_EQ(grid->Size.y, initial_size.y);

  ImGui::GetIO().AddMouseButtonEvent(ImGuiMouseButton_Left, true);
  Frame();
  ImGui::GetIO().AddMouseButtonEvent(ImGuiMouseButton_Left, false);
  Frame();
  EXPECT_EQ(placements, 1);
  EXPECT_EQ(selector_->selected_object_id_for_testing(), 0);
  ImGui::GetIO().AddMousePosEvent(900, 850);
  Frame();
  ExpectNoTooltip();
  EXPECT_EQ(selector_->selected_object_id_for_testing(), 0);
  EXPECT_FLOAT_EQ(grid->Pos.y, initial_position.y);
  EXPECT_FLOAT_EQ(grid->Size.y, initial_size.y);
}

TEST_F(DungeonObjectSelectorBrowsingTest, CustomCardHoverIsQuiet) {
  ScopedSelectorCustomObjectState custom;
  DungeonObjectSelectorTestAccess::ShowCustomAssets(*selector_);
  Frame();
  Frame();
  auto* browser = ImGui::FindWindowByName("QuietObjectBrowser");
  ASSERT_NE(browser, nullptr);
  ASSERT_TRUE(HoverItem(browser, browser->GetID(0x31 * 1000)));
  for (int frame = 0; frame < 45; ++frame) {
    Frame();
    ExpectNoTooltip();
  }
  EXPECT_EQ(selector_->selected_object_id_for_testing(), -1);
}

TEST_F(DungeonObjectSelectorBrowsingTest,
       RightClickNewOpensDialogWithoutPlacement) {
  core::FeatureFlags::get().kEnableCustomObjects = true;
  int opened = 0;
  selector_->SetCustomObjectAuthoringHost(
      {
          .project_paths = [&]() -> absl::StatusOr<CustomObjectProjectPaths> {
            ++opened;
            return absl::FailedPreconditionError("No project");
          },
          .commit_mapping =
              [](int, std::vector<std::string>) {
                ADD_FAILURE()
                    << "Opening the dialog must not write project mappings";
                return absl::OkStatus();
              },
          .refresh_slots = [] {},
      });
  DungeonObjectSelectorTestAccess::ShowSingleObject(*selector_);
  Frame();
  Frame();
  ImGuiWindow* grid = nullptr;
  for (auto* window : context_->Windows) {
    if (window->Active &&
        std::string(window->Name).find("##ObjectGrid") != std::string::npos) {
      grid = window;
      break;
    }
  }
  ASSERT_NE(grid, nullptr);
  ASSERT_TRUE(HoverItem(grid, grid->GetID(0)));
  ImGui::GetIO().AddMouseButtonEvent(ImGuiMouseButton_Right, true);
  Frame();
  ImGui::GetIO().AddMouseButtonEvent(ImGuiMouseButton_Right, false);
  Frame();
  Frame();
  ASSERT_EQ(context_->OpenPopupStack.size(), 1);
  auto* menu = context_->OpenPopupStack.back().Window;
  ASSERT_NE(menu, nullptr);
  ASSERT_TRUE(HoverItem(menu, menu->GetID("New custom object...")));
  ImGui::GetIO().AddMouseButtonEvent(ImGuiMouseButton_Left, true);
  Frame();
  ImGui::GetIO().AddMouseButtonEvent(ImGuiMouseButton_Left, false);
  Frame();
  Frame();
  ASSERT_EQ(context_->OpenPopupStack.size(), 1);
  ASSERT_NE(context_->OpenPopupStack.back().Window, nullptr);
  EXPECT_TRUE(context_->OpenPopupStack.back().Window->Flags &
              ImGuiWindowFlags_Modal);
  EXPECT_EQ(opened, 1);
  EXPECT_EQ(selector_->selected_object_id_for_testing(), -1);
}

TEST_F(DungeonObjectSelectorBrowsingTest,
       DetailsRequiresContextActionAndDoesNotPlace) {
  DungeonRoomStore rooms;
  rooms[5].SetLoaded(true);
  selector_->set_rooms(&rooms);
  selector_->set_current_room_id(5);
  int placements = 0;
  selector_->SetObjectSelectedCallback([&](const auto&) { ++placements; });
  ImVec2 card_center;
  draw_ = [&] {
    ImGui::Selectable("Wall corner", false, 0, ImVec2(80, 80));
    card_center =
        ImVec2(ImGui::GetItemRectMin().x + 40, ImGui::GetItemRectMin().y + 40);
    DungeonObjectSelectorTestAccess::DrawContextMenu(*selector_, 0x100);
  };
  Frame();
  Frame();
  ImGui::GetIO().AddMousePosEvent(card_center.x, card_center.y);
  ImGui::GetIO().AddMouseButtonEvent(ImGuiMouseButton_Right, true);
  Frame();
  ImGui::GetIO().AddMouseButtonEvent(ImGuiMouseButton_Right, false);
  Frame();
  Frame();
  ASSERT_EQ(context_->OpenPopupStack.size(), 1);
  auto* popup = context_->OpenPopupStack.back().Window;
  ASSERT_NE(popup, nullptr);
  ASSERT_TRUE(HoverItem(popup, popup->GetID("Details")));
  for (int frame = 0; frame < 30 && context_->OpenPopupStack.size() < 2;
       ++frame) {
    Frame();
  }
  ASSERT_EQ(context_->OpenPopupStack.size(), 2);
  EXPECT_EQ(placements, 0);
  EXPECT_EQ(selector_->selected_object_id_for_testing(), -1);
  EXPECT_TRUE(rooms[5].GetTileObjects().empty());
  ExpectNoTooltip();
}

TEST(DungeonObjectSelectorPaletteTest,
     RightClickEditTilesUsesRoomWithoutSelectingOrPlacing) {
  auto* previous = ImGui::GetCurrentContext();
  auto* context = ImGui::CreateContext();
  ImGui::SetCurrentContext(context);
  auto& io = ImGui::GetIO();
  io.DisplaySize = ImVec2(800, 600);
  io.DeltaTime = 1.0f / 60.0f;
  io.IniFilename = nullptr;
  io.LogFilename = nullptr;
  io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
  DungeonRoomStore rooms;
  rooms[5].SetLoaded(true);
  DungeonObjectSelector selector;
  selector.set_rooms(&rooms);
  selector.set_current_room_id(5);
  int calls = 0;
  selector.SetEditObjectTilesCallback(
      [&](int room_id, const zelda3::RoomObject& object) {
        ++calls;
        EXPECT_EQ(room_id, 5);
        EXPECT_EQ(object.id_, 0x100);
        return absl::OkStatus();
      });
  const int selection = selector.selected_object_id_for_testing();
  ImVec2 card_center;
  ImVec2 action_center;
  bool found_popup = false;
  const auto frame = [&] {
    ImGui::NewFrame();
    ImGui::SetNextWindowPos(ImVec2(30, 30));
    ImGui::SetNextWindowSize(ImVec2(400, 300));
    ImGui::Begin("ObjectCatalogContextTest", nullptr,
                 ImGuiWindowFlags_NoSavedSettings);
    ImGui::Selectable("Wall corner", false, 0, ImVec2(80, 80));
    card_center =
        ImVec2(ImGui::GetItemRectMin().x + 40, ImGui::GetItemRectMin().y + 40);
    DungeonObjectSelectorTestAccess::DrawContextMenu(selector, 0x100);
    if (!context->OpenPopupStack.empty()) {
      if (auto* popup = context->OpenPopupStack.back().Window) {
        action_center =
            ImVec2(popup->Pos.x + 50, popup->Pos.y + popup->WindowPadding.y +
                                          ImGui::GetTextLineHeight() * 0.5f);
        found_popup = true;
      }
    }
    ImGui::End();
    ImGui::Render();
  };
  frame();
  frame();
  io.AddMousePosEvent(card_center.x, card_center.y);
  io.AddMouseButtonEvent(1, true);
  frame();
  io.AddMouseButtonEvent(1, false);
  frame();
  frame();
  EXPECT_TRUE(found_popup);
  io.AddMousePosEvent(action_center.x, action_center.y);
  frame();
  io.AddMouseButtonEvent(0, true);
  frame();
  io.AddMouseButtonEvent(0, false);
  frame();
  EXPECT_EQ(calls, 1);
  EXPECT_EQ(selector.selected_object_id_for_testing(), selection);
  EXPECT_TRUE(rooms[5].GetTileObjects().empty());
  ImGui::DestroyContext(context);
  ImGui::SetCurrentContext(previous);
}

TEST(DungeonObjectSelectorPaletteTest,
     ReloadAssetsButtonWorksWithCustomObjectsDisabled) {
  ScopedSelectorCustomObjectState custom_state;
  core::FeatureFlags::get().kEnableCustomObjects = false;
  zelda3::DrawRoutineRegistry::Get().RefreshFeatureFlagMappings();
  struct ScopedContext {
    ImGuiContext* previous = ImGui::GetCurrentContext();
    ImGuiContext* context = ImGui::CreateContext();
    ScopedContext() { ImGui::SetCurrentContext(context); }
    ~ScopedContext() {
      ImGui::DestroyContext(context);
      ImGui::SetCurrentContext(previous);
    }
  } imgui_context;
  auto& io = ImGui::GetIO();
  io.DisplaySize = ImVec2(800, 600);
  io.DeltaTime = 1.0f / 60.0f;
  io.IniFilename = nullptr;
  io.LogFilename = nullptr;
  io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
  DungeonObjectSelector selector;
  DungeonObjectSelectorTestAccess::ShowCustomAssets(selector);
  auto& registry = gui::WidgetIdRegistry::Instance();
  auto& manager = zelda3::CustomObjectManager::Get();
  for (bool in_workbench : {false, true}) {
    SCOPED_TRACE(in_workbench);
    const auto frame = [&]() {
      registry.Clear();
      ImGui::NewFrame();
      ImGui::SetNextWindowPos(ImVec2(30, 30));
      ImGui::SetNextWindowSize(ImVec2(360, 400));
      ImGui::Begin(
          "SelectorAssetRefreshTest", nullptr,
          ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoTitleBar);
      if (in_workbench)
        selector.DrawWorkbenchBrowser();
      else
        selector.DrawObjectAssetBrowser();
      ImGui::End();
      ImGui::Render();
    };
    frame();
    frame();
    const auto reload = registry.GetWidgetInfo(
        in_workbench ? "Dungeon/ObjectBrowser/button:reload_assets"
                     : "button:reload_assets");
    ASSERT_TRUE(reload.has_value() && reload->visible && reload->enabled);
    const auto generation = manager.asset_generation();
    const auto invalidations =
        selector.preview_cache_invalidations_for_testing();
    const auto& bounds = reload->bounds;
    io.AddMousePosEvent((bounds.min_x + bounds.max_x) * 0.5f,
                        (bounds.min_y + bounds.max_y) * 0.5f);
    frame();
    io.AddMouseButtonEvent(0, true);
    frame();
    io.AddMouseButtonEvent(0, false);
    frame();
    EXPECT_NE(manager.asset_generation(), generation);
    EXPECT_GT(selector.preview_cache_invalidations_for_testing(),
              invalidations);
  }
  registry.Clear();
  EXPECT_FALSE(core::FeatureFlags::get().kEnableCustomObjects);
}

TEST(DungeonObjectSelectorPaletteTest,
     PreviewBitmapUsesCanonicalDungeonCgramRows) {
  std::vector<uint8_t> rom_data(0x200000, 0);
  StoreRomWord(&rom_data, /*object 0x11F descriptor=*/0x842E, 0x0E9A);
  for (uint32_t address = 0x29EC; address < 0x29F4; address += 2) {
    // Tile 0x1EE, palette row 2. The preview graphics below use source color
    // 9, so the rendered SDL index must be 2 * 16 + 9 = 41.
    StoreRomWord(&rom_data, address, 0x09EE);
  }

  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::move(rom_data)).ok());
  DungeonRoomStore rooms(&rom);
  auto& room = rooms[0];
  room.SetLoaded(true);
  auto& room_gfx =
      const_cast<std::array<uint8_t, 0x10000>&>(room.get_gfx_buffer());
  room_gfx.fill(9);

  gfx::SnesPalette hud_palette;
  for (int color = 0; color < 32; ++color) {
    hud_palette.AddColor(gfx::SnesColor(static_cast<uint16_t>(0x0100 + color)));
  }
  gfx::SnesPalette dungeon_palette;
  for (int color = 0; color < 90; ++color) {
    dungeon_palette.AddColor(
        gfx::SnesColor(static_cast<uint16_t>(0x0200 + color)));
  }

  zelda3::GameData game_data;
  game_data.palette_groups.hud.AddPalette(hud_palette);
  DungeonObjectSelector selector(&rom);
  selector.SetGameData(&game_data);
  selector.set_rooms(&rooms);
  selector.set_current_room_id(0);
  selector.SetCurrentPaletteGroup(
      zelda3::BuildDungeonRenderPaletteGroupFromGameData(dungeon_palette,
                                                         &game_data));

  zelda3::RoomObject object(/*object_id=*/0x11F, /*x=*/0, /*y=*/0,
                            /*size=*/0, /*layer=*/0);
  gfx::BackgroundBuffer* preview = nullptr;
  DungeonObjectSelectorTestAccess::GetOrCreatePreview(selector, object,
                                                      &preview);

  ASSERT_NE(preview, nullptr);
  auto& bitmap = preview->bitmap();
  ASSERT_EQ(bitmap.palette().size(), 128u);
  EXPECT_EQ(bitmap.palette()[1].snes(), hud_palette[1].snes());
  EXPECT_EQ(bitmap.palette()[41].snes(), dungeon_palette[8].snes());
  EXPECT_NE(
      std::find(bitmap.mutable_data().begin(), bitmap.mutable_data().end(), 41),
      bitmap.mutable_data().end());
}

TEST(DungeonObjectSelectorPaletteTest,
     DirectInvalidatePreviewCacheBumpsCounter) {
  // The counter is the surface tests rely on; pin that the public
  // InvalidatePreviewCache (invoked by the custom-objects-added flow as well
  // as by SetCurrentPaletteGroup) shares the same accounting.
  DungeonObjectSelector selector;
  selector.InvalidatePreviewCache();
  selector.InvalidatePreviewCache();
  EXPECT_EQ(selector.preview_cache_invalidations_for_testing(), 2u);
}

TEST(DungeonObjectSelectorPaletteTest,
     GraphicsReloadRefreshesPixelsWithoutChangingRoomHeader) {
  for (int refresh_mode : {0, 1, 2}) {
    SCOPED_TRACE(refresh_mode);
    std::vector<uint8_t> rom_data(0x200000, 0);
    StoreRomWord(&rom_data, 0x842E, 0x0E9A);
    for (uint32_t address = 0x29EC; address < 0x29F4; address += 2) {
      StoreRomWord(&rom_data, address, 0x09C0);
    }
    Rom rom;
    ASSERT_TRUE(rom.LoadFromData(std::move(rom_data)).ok());
    zelda3::GameData game_data;
    game_data.graphics_buffer.assign(223 * 4096, 1);
    DungeonRoomStore rooms(&rom);
    auto& room = rooms[0];
    room.SetLoaded(true);
    room.SetGameData(&game_data);
    room.LoadRoomGraphics();
    room.CopyRoomGraphicsToBuffer();
    const auto original_blocks = room.blocks();

    DungeonObjectSelector selector(&rom);
    selector.SetGameData(&game_data);
    selector.set_rooms(&rooms);
    selector.set_current_room_id(0);
    zelda3::RoomObject object(0x11F, 0, 0, 0, 0);
    gfx::BackgroundBuffer* preview = nullptr;
    DungeonObjectSelectorTestAccess::GetOrCreatePreview(selector, object,
                                                        &preview);
    ASSERT_NE(preview, nullptr);
    EXPECT_EQ(preview->bitmap().at(0), 33);
    const auto invalidations =
        selector.preview_cache_invalidations_for_testing();
    DungeonObjectSelectorTestAccess::GetOrCreatePreview(selector, object,
                                                        &preview);
    EXPECT_EQ(selector.preview_cache_invalidations_for_testing(),
              invalidations);

    // Editing an existing sheet preserves every header/cache-key value. Use
    // the real room-copy path, rather than mutating the private graphics buffer.
    std::fill(game_data.graphics_buffer.begin(),
              game_data.graphics_buffer.end(), 2);
    if (refresh_mode == 1) {
      // A moved-in room occupies the same address and has matching headers.
      // A per-instance reload count alone would collide with the cached room.
      room = zelda3::Room(0, &rom, &game_data);
      room.SetLoaded(true);
      room.LoadRoomGraphics();
      room.CopyRoomGraphicsToBuffer();
    } else if (refresh_mode == 2) {
      // This copies the common animated frame, then exits on the intentionally
      // invalid selected-sheet table. The changed frame still needs publishing.
      room.LoadAnimatedGraphics();
    } else {
      room.CopyRoomGraphicsToBuffer();
    }
    ASSERT_EQ(room.blocks(), original_blocks);
    DungeonObjectSelectorTestAccess::GetOrCreatePreview(selector, object,
                                                        &preview);
    ASSERT_NE(preview, nullptr);
    EXPECT_EQ(preview->bitmap().at(0), 34);
    EXPECT_EQ(selector.preview_cache_invalidations_for_testing(),
              invalidations + 1);
    EXPECT_FALSE(rom.dirty());
  }
}

TEST(DungeonObjectSelectorPaletteTest,
     InvalidationCancelsPendingCreateAndRetiresCachedTexture) {
  gfx::Arena& arena = gfx::Arena::Get();
  arena.ClearTextureQueue();
  const size_t active_surfaces_before = ActiveArenaSurfaceCount();
  DungeonObjectSelector selector;
  gfx::Bitmap* bitmap =
      DungeonObjectSelectorTestAccess::SeedInitializedPreviewCache(selector,
                                                                   0x1234);
  int texture_storage = 0;
  const gfx::TextureHandle texture = &texture_storage;
  bitmap->set_texture(texture);
  ASSERT_EQ(ActiveArenaSurfaceCount(), active_surfaces_before + 1);
  arena.QueueTextureCommand(gfx::Arena::TextureCommandType::CREATE, bitmap);
  ASSERT_EQ(arena.texture_command_queue_size(), 1u);

  selector.InvalidatePreviewCache();

  EXPECT_EQ(DungeonObjectSelectorTestAccess::PreviewCacheSize(selector), 0u);
  EXPECT_EQ(ActiveArenaSurfaceCount(), active_surfaces_before);
  EXPECT_EQ(arena.texture_command_queue_size(), 0u);
  EXPECT_EQ(arena.retired_texture_handle_count(), 1u);

  ::testing::NiceMock<test::MockRenderer> renderer;
  EXPECT_CALL(renderer, DestroyTexture(texture)).Times(1);
  EXPECT_EQ(arena.DrainRetiredBitmaps(&renderer), 1u);
}

TEST(DungeonObjectSelectorPaletteTest,
     DestructionCancelsPendingCreateBeforePreviewOwnerDisappears) {
  gfx::Arena& arena = gfx::Arena::Get();
  arena.ClearTextureQueue();
  {
    DungeonObjectSelector selector;
    gfx::Bitmap* bitmap =
        DungeonObjectSelectorTestAccess::SeedInitializedPreviewCache(selector,
                                                                     0x1234);
    arena.QueueTextureCommand(gfx::Arena::TextureCommandType::CREATE, bitmap);
    ASSERT_EQ(arena.texture_command_queue_size(), 1u);
  }

  EXPECT_EQ(arena.texture_command_queue_size(), 0u);
}

TEST(DungeonObjectSelectorPaletteTest,
     FloorHeaderChangesInvalidateRoomDependentPreviews) {
  DungeonObjectSelector selector;
  selector.set_current_room_id(7);
  zelda3::Room room;
  room.SetBlockset(2);
  room.SetPalette(3);
  room.set_floor1(4);
  room.set_floor2(5);

  DungeonObjectSelectorTestAccess::SynchronizePreviewCacheRoomContext(selector,
                                                                      room);
  EXPECT_EQ(selector.preview_cache_invalidations_for_testing(), 1u);

  DungeonObjectSelectorTestAccess::SynchronizePreviewCacheRoomContext(selector,
                                                                      room);
  EXPECT_EQ(selector.preview_cache_invalidations_for_testing(), 1u)
      << "An unchanged room context must keep its cached previews";

  room.set_floor1(6);
  DungeonObjectSelectorTestAccess::SynchronizePreviewCacheRoomContext(selector,
                                                                      room);
  EXPECT_EQ(selector.preview_cache_invalidations_for_testing(), 2u);

  room.set_floor2(7);
  DungeonObjectSelectorTestAccess::SynchronizePreviewCacheRoomContext(selector,
                                                                      room);
  EXPECT_EQ(selector.preview_cache_invalidations_for_testing(), 3u);
}

TEST(DungeonObjectSelectorPaletteTest,
     EntranceBlocksetChangeEvictsRoomGraphicsPreviews) {
  DungeonObjectSelector selector;
  selector.set_current_room_id(7);
  zelda3::Room room;
  room.SetBlockset(2);
  room.SetPalette(3);
  room.SetRenderEntranceBlockset(0x10);

  DungeonObjectSelectorTestAccess::SynchronizePreviewCacheRoomContext(selector,
                                                                      room);
  EXPECT_EQ(selector.preview_cache_invalidations_for_testing(), 1u);

  DungeonObjectSelectorTestAccess::SeedPreviewCache(selector, 0x1234);
  DungeonObjectSelectorTestAccess::SynchronizePreviewCacheRoomContext(selector,
                                                                      room);
  EXPECT_EQ(DungeonObjectSelectorTestAccess::PreviewCacheSize(selector), 1u)
      << "An unchanged entrance graphics context must retain its previews";

  room.SetRenderEntranceBlockset(0x11);
  DungeonObjectSelectorTestAccess::SynchronizePreviewCacheRoomContext(selector,
                                                                      room);
  EXPECT_EQ(selector.preview_cache_invalidations_for_testing(), 2u);
  EXPECT_EQ(DungeonObjectSelectorTestAccess::PreviewCacheSize(selector), 0u)
      << "A new entrance Main GFX group must evict thumbnails rendered from "
         "the prior room graphics buffer";
}

TEST(DungeonObjectSelectorPaletteTest,
     FloorObjectTooltipKeysIncludeTheirRoomHeaderSource) {
  zelda3::Room room;
  room.set_floor1(4);
  room.set_floor2(5);

  const uint32_t floor_one_key =
      DungeonObjectSelectorTestAccess::MakeLayoutCacheKey(
          0xC4, /*preview_size=*/2, &room);
  const uint32_t floor_two_key =
      DungeonObjectSelectorTestAccess::MakeLayoutCacheKey(
          0xDB, /*preview_size=*/2, &room);
  const uint32_t unrelated_key =
      DungeonObjectSelectorTestAccess::MakeLayoutCacheKey(
          0x34, /*preview_size=*/2, &room);

  room.set_floor1(6);
  EXPECT_NE(DungeonObjectSelectorTestAccess::MakeLayoutCacheKey(
                0xC4, /*preview_size=*/2, &room),
            floor_one_key);
  EXPECT_EQ(DungeonObjectSelectorTestAccess::MakeLayoutCacheKey(
                0xDB, /*preview_size=*/2, &room),
            floor_two_key);
  EXPECT_EQ(DungeonObjectSelectorTestAccess::MakeLayoutCacheKey(
                0x34, /*preview_size=*/2, &room),
            unrelated_key);

  room.set_floor2(7);
  EXPECT_NE(DungeonObjectSelectorTestAccess::MakeLayoutCacheKey(
                0xDB, /*preview_size=*/2, &room),
            floor_two_key);
}

TEST(DungeonObjectSelectorPaletteTest, ObjectPreviewsDefaultOn) {
  // ZScream/Hyrule Magic muscle memory expects the selector to show visual
  // object previews first. The renderer now culls off-screen grid entries, so
  // the safer default is to render thumbnails and fall back per item when room
  // graphics are unavailable.
  DungeonObjectSelector selector;
  EXPECT_TRUE(selector.object_previews_enabled_for_testing());
}

TEST(DungeonObjectSelectorLayoutTest, PreviewGridUsesWidthWithoutOverflow) {
  for (float width : {28.f, 375.f, 545.f, 547.f, 548.f, 621.f, 713.f}) {
    for (float size : {76.f, 96.f, 128.f}) {
      const auto grid = ResolveObjectPreviewGrid(width, size * 1.15f, 4.f);
      const float end = grid.leading_inset + grid.columns * grid.item_size +
                        (grid.columns - 1) * 4.f;
      EXPECT_GE(grid.item_size, std::min(width, size * 1.15f));
      EXPECT_GE(grid.leading_inset, 0.f);
      EXPECT_LE(end, width);
      EXPECT_LT(width - end, grid.columns);
    }
  }
}

TEST(DungeonObjectSelectorLayoutTest,
     GridBalancesRemainingWidthWithoutChangingDensity) {
  constexpr float kAvailableWidth = 400.0f;
  constexpr float kPreferredItemSize = 60.0f;
  constexpr float kItemSpacing = 4.0f;

  const auto layout = ResolveDungeonObjectSelectorGridLayout(
      kAvailableWidth, kPreferredItemSize, kItemSpacing);

  EXPECT_EQ(layout.columns, 6);
  EXPECT_FLOAT_EQ(layout.item_size, kPreferredItemSize);
  const float occupied_width =
      layout.columns * layout.item_size + (layout.columns - 1) * kItemSpacing;
  EXPECT_NEAR(layout.leading_inset * 2.0f + occupied_width, kAvailableWidth,
              0.001f);
}

TEST(DungeonObjectSelectorLayoutTest,
     GridShrinksToOneUsableItemWhenSelectorIsExtremelyNarrow) {
  const auto layout = ResolveDungeonObjectSelectorGridLayout(
      /*available_width=*/28.0f, /*preferred_item_size=*/72.0f,
      /*item_spacing=*/4.0f);

  EXPECT_EQ(layout.columns, 1);
  EXPECT_FLOAT_EQ(layout.item_size, 28.0f);
  EXPECT_FLOAT_EQ(layout.leading_inset, 0.0f);
}

TEST(DungeonObjectSelectorLayoutTest,
     GridHonorsMinimumItemSizeWhenThereIsRoom) {
  const auto layout = ResolveDungeonObjectSelectorGridLayout(
      /*available_width=*/100.0f, /*preferred_item_size=*/10.0f,
      /*item_spacing=*/4.0f, /*min_item_size=*/32.0f);

  EXPECT_EQ(layout.columns, 2);
  EXPECT_FLOAT_EQ(layout.item_size, 32.0f);
  EXPECT_FLOAT_EQ(layout.leading_inset, 16.0f);
}

TEST(DungeonObjectSelectorLayoutTest,
     GridPreservesDensityAcrossResizeBreakpoints) {
  constexpr float kPreferredItemSize = 54.0f;
  constexpr float kItemSpacing = 4.0f;

  for (const float available_width :
       std::array{28.0f, 80.0f, 170.0f, 285.0f, 286.0f, 400.0f}) {
    SCOPED_TRACE(available_width);
    const auto layout = ResolveDungeonObjectSelectorGridLayout(
        available_width, kPreferredItemSize, kItemSpacing);
    const float occupied_width =
        layout.columns * layout.item_size + (layout.columns - 1) * kItemSpacing;

    EXPECT_GE(layout.columns, 1);
    EXPECT_GT(layout.item_size, 0.0f);
    EXPECT_NEAR(layout.leading_inset * 2.0f + occupied_width, available_width,
                0.001f);
    if (available_width >= kPreferredItemSize) {
      EXPECT_FLOAT_EQ(layout.item_size, kPreferredItemSize);
    }
  }
}

TEST(DungeonObjectSelectorLayoutTest,
     DensityOptionsRemainDistinctAtTheSamePanelWidth) {
  constexpr float kAvailableWidth = 400.0f;
  constexpr float kItemSpacing = 4.0f;

  const auto compact = ResolveDungeonObjectSelectorGridLayout(
      kAvailableWidth, /*preferred_item_size=*/54.0f, kItemSpacing);
  const auto medium = ResolveDungeonObjectSelectorGridLayout(
      kAvailableWidth, /*preferred_item_size=*/60.0f, kItemSpacing);
  const auto large = ResolveDungeonObjectSelectorGridLayout(
      kAvailableWidth, /*preferred_item_size=*/76.0f, kItemSpacing);

  EXPECT_FLOAT_EQ(compact.item_size, 54.0f);
  EXPECT_FLOAT_EQ(medium.item_size, 60.0f);
  EXPECT_FLOAT_EQ(large.item_size, 76.0f);
  EXPECT_NE(compact.item_size, medium.item_size);
  EXPECT_NE(medium.item_size, large.item_size);
  EXPECT_EQ(large.columns, 5);
  EXPECT_FLOAT_EQ(large.leading_inset, 2.0f);
}

TEST(DungeonObjectSelectorStreamFilterTest, AllAndUnknownFiltersFailOpen) {
  for (int object_id : {-1, 0x000, 0x0F8, 0x140, 0xF80, 0x1000}) {
    EXPECT_TRUE(MatchesDungeonObjectStreamFilter(object_id, 0));
    EXPECT_TRUE(MatchesDungeonObjectStreamFilter(object_id, 99));
  }
}

TEST(DungeonObjectSelectorStreamFilterTest, TypeOneUsesCanonicalCodecRange) {
  EXPECT_FALSE(MatchesDungeonObjectStreamFilter(-1, 1));
  EXPECT_TRUE(MatchesDungeonObjectStreamFilter(0x000, 1));
  EXPECT_TRUE(MatchesDungeonObjectStreamFilter(0x0F7, 1));
  EXPECT_FALSE(MatchesDungeonObjectStreamFilter(0x0F8, 1));
  EXPECT_FALSE(MatchesDungeonObjectStreamFilter(0x100, 1));
}

TEST(DungeonObjectSelectorStreamFilterTest, TypeTwoUsesCanonicalCodecRange) {
  EXPECT_FALSE(MatchesDungeonObjectStreamFilter(0x0FF, 2));
  EXPECT_TRUE(MatchesDungeonObjectStreamFilter(0x100, 2));
  EXPECT_TRUE(MatchesDungeonObjectStreamFilter(0x13F, 2));
  EXPECT_FALSE(MatchesDungeonObjectStreamFilter(0x140, 2));
}

TEST(DungeonObjectSelectorStreamFilterTest, TypeThreeUsesCanonicalCodecRange) {
  EXPECT_FALSE(MatchesDungeonObjectStreamFilter(0xF7F, 3));
  EXPECT_TRUE(MatchesDungeonObjectStreamFilter(0xF80, 3));
  EXPECT_TRUE(MatchesDungeonObjectStreamFilter(0xFFF, 3));
  EXPECT_FALSE(MatchesDungeonObjectStreamFilter(0x1000, 3));
}

TEST(DungeonObjectSelectorPreviewFitTest,
     FitsWideSourceAndCentersItVertically) {
  const auto fit = ResolveDungeonObjectPreviewFit(
      /*source_width=*/32.0f, /*source_height=*/8.0f,
      /*box_width=*/40.0f, /*box_height=*/40.0f);

  EXPECT_TRUE(fit.valid);
  EXPECT_FLOAT_EQ(fit.x, 0.0f);
  EXPECT_FLOAT_EQ(fit.y, 15.0f);
  EXPECT_FLOAT_EQ(fit.width, 40.0f);
  EXPECT_FLOAT_EQ(fit.height, 10.0f);
}

TEST(DungeonObjectSelectorPreviewFitTest,
     FitsTallSourceAndCentersItHorizontally) {
  const auto fit = ResolveDungeonObjectPreviewFit(
      /*source_width=*/8.0f, /*source_height=*/32.0f,
      /*box_width=*/40.0f, /*box_height=*/40.0f);

  EXPECT_TRUE(fit.valid);
  EXPECT_FLOAT_EQ(fit.x, 15.0f);
  EXPECT_FLOAT_EQ(fit.y, 0.0f);
  EXPECT_FLOAT_EQ(fit.width, 10.0f);
  EXPECT_FLOAT_EQ(fit.height, 40.0f);
}

TEST(DungeonObjectSelectorPreviewFitTest, SquareSourceFillsSquareBox) {
  const auto fit = ResolveDungeonObjectPreviewFit(
      /*source_width=*/16.0f, /*source_height=*/16.0f,
      /*box_width=*/40.0f, /*box_height=*/40.0f);

  EXPECT_TRUE(fit.valid);
  EXPECT_FLOAT_EQ(fit.x, 0.0f);
  EXPECT_FLOAT_EQ(fit.y, 0.0f);
  EXPECT_FLOAT_EQ(fit.width, 40.0f);
  EXPECT_FLOAT_EQ(fit.height, 40.0f);
}

TEST(DungeonObjectSelectorPreviewFitTest,
     NonPositiveSourceOrBoxDimensionsAreInvalid) {
  EXPECT_FALSE(ResolveDungeonObjectPreviewFit(0.0f, 8.0f, 40.0f, 40.0f).valid);
  EXPECT_FALSE(ResolveDungeonObjectPreviewFit(8.0f, 0.0f, 40.0f, 40.0f).valid);
  EXPECT_FALSE(ResolveDungeonObjectPreviewFit(-8.0f, 8.0f, 40.0f, 40.0f).valid);
  EXPECT_FALSE(ResolveDungeonObjectPreviewFit(8.0f, -8.0f, 40.0f, 40.0f).valid);
  EXPECT_FALSE(ResolveDungeonObjectPreviewFit(8.0f, 8.0f, 0.0f, 40.0f).valid);
  EXPECT_FALSE(ResolveDungeonObjectPreviewFit(8.0f, 8.0f, 40.0f, 0.0f).valid);
  EXPECT_FALSE(ResolveDungeonObjectPreviewFit(8.0f, 8.0f, -40.0f, 40.0f).valid);
  EXPECT_FALSE(ResolveDungeonObjectPreviewFit(8.0f, 8.0f, 40.0f, -40.0f).valid);
}

TEST(DungeonObjectSelectorCustomEditorTest,
     ExistingCustomObjectSessionOpensWorkspaceWindow) {
  ScopedSelectorCustomObjectState custom_state;
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(0x200000, 0)).ok());
  DungeonRoomStore rooms(&rom);
  rooms[0].SetLoaded(true);
  ObjectTileEditorPanel panel(nullptr, &rom);
  DungeonObjectSelector selector(&rom);
  selector.set_rooms(&rooms);
  selector.SetTileEditorPanel(&panel);
  int open_window_count = 0;
  selector.SetOpenTileEditorWindowCallback([&open_window_count]() {
    ++open_window_count;
    return true;
  });

  const absl::Status status =
      DungeonObjectSelectorTestAccess::OpenExistingCustomObjectEditor(
          selector, /*object_id=*/0x31, /*subtype=*/0, /*room_id=*/0);

  ASSERT_TRUE(status.ok()) << status;
  EXPECT_EQ(open_window_count, 1);
  EXPECT_TRUE(panel.IsOpen());
}

TEST(DungeonObjectSelectorCustomEditorTest,
     ExistingCustomObjectSessionFailsClosedWhenWindowIsUnavailable) {
  ScopedSelectorCustomObjectState custom_state;
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(0x200000, 0)).ok());
  DungeonRoomStore rooms(&rom);
  rooms[0].SetLoaded(true);
  ObjectTileEditorPanel panel(nullptr, &rom);
  DungeonObjectSelector selector(&rom);
  selector.set_rooms(&rooms);
  selector.SetTileEditorPanel(&panel);
  selector.SetOpenTileEditorWindowCallback([]() { return false; });

  const absl::Status status =
      DungeonObjectSelectorTestAccess::OpenExistingCustomObjectEditor(
          selector, /*object_id=*/0x31, /*subtype=*/0, /*room_id=*/0);

  EXPECT_TRUE(absl::IsNotFound(status));
  EXPECT_FALSE(panel.IsOpen());
}

TEST(DungeonObjectSelectorCustomEditorTest,
     OutOfRangeRuntimeSlotDoesNotOpenWorkspaceWindow) {
  ScopedSelectorCustomObjectState custom_state;
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(0x200000, 0)).ok());
  DungeonRoomStore rooms(&rom);
  rooms[1].SetLoaded(true);
  ObjectTileEditorPanel panel(nullptr, &rom);
  DungeonObjectSelector selector(&rom);
  selector.set_rooms(&rooms);
  selector.SetTileEditorPanel(&panel);
  int open_window_count = 0;
  selector.SetOpenTileEditorWindowCallback([&open_window_count]() {
    ++open_window_count;
    return true;
  });

  const absl::Status status =
      DungeonObjectSelectorTestAccess::OpenExistingCustomObjectEditor(
          selector, /*object_id=*/0x32, /*subtype=*/11, /*room_id=*/1);

  EXPECT_TRUE(absl::IsOutOfRange(status));
  EXPECT_EQ(open_window_count, 0);
  EXPECT_FALSE(panel.IsOpen());
}

TEST(DungeonObjectSelectorCustomEditorTest,
     WorkbenchCustomAssetsExposesCreateEditAndPreview) {
  ScopedSelectorCustomObjectState custom_state;
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(0x200000, 0)).ok());
  DungeonRoomStore rooms(&rom);
  rooms[0].SetLoaded(true);

  ImGuiContext* previous = ImGui::GetCurrentContext();
  ImGuiContext* ctx = ImGui::CreateContext();
  ImGui::SetCurrentContext(ctx);
  absl::Cleanup cleanup = [&] {
    gui::WidgetIdRegistry::Instance().Clear();
    ImGui::DestroyContext(ctx);
    ImGui::SetCurrentContext(previous);
  };
  auto& io = ImGui::GetIO();
  io.IniFilename = nullptr;
  io.LogFilename = nullptr;
  io.DisplaySize = ImVec2(900.0f, 700.0f);
  io.DeltaTime = 1.0f / 60.0f;
  io.ConfigInputTrickleEventQueue = false;
  io.Fonts->AddFontDefault();
  io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;

  ObjectTileEditorPanel panel(nullptr, &rom);
  DungeonObjectSelector selector(&rom);
  selector.set_rooms(&rooms);
  selector.set_current_room_id(0);
  selector.SetTileEditorPanel(&panel);
  int open_window_count = 0;
  selector.SetOpenTileEditorWindowCallback([&open_window_count]() {
    ++open_window_count;
    return true;
  });
  int create_host_queries = 0;
  selector.SetCustomObjectAuthoringHost(
      {
          .project_paths = [&]() -> absl::StatusOr<CustomObjectProjectPaths> {
            ++create_host_queries;
            return absl::FailedPreconditionError("No project");
          },
          .commit_mapping =
              [](int, std::vector<std::string>) {
                ADD_FAILURE()
                    << "Opening create dialog must not write project mappings";
                return absl::OkStatus();
              },
          .refresh_slots = [] {},
      });
  std::optional<zelda3::RoomObject> placed_object;
  selector.SetObjectSelectedCallback(
      [&](const zelda3::RoomObject& obj) { placed_object = obj; });
  DungeonObjectSelectorTestAccess::ShowCustomAssets(selector);

  auto& registry = gui::WidgetIdRegistry::Instance();
  auto frame = [&]() {
    registry.Clear();
    ImGui::NewFrame();
    ImGui::SetNextWindowPos(ImVec2(20.0f, 20.0f), ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(360.0f, 520.0f), ImGuiCond_Always);
    ImGui::Begin(
        "WorkbenchCustomAssetsTest", nullptr,
        ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoTitleBar);
    selector.DrawWorkbenchBrowser();
    ImGui::End();
    ImGui::Render();
  };
  auto click = [&](const char* full_path) {
    frame();
    const auto widget = registry.GetWidgetInfo(full_path);
    ASSERT_TRUE(widget.has_value()) << full_path;
    ASSERT_TRUE(widget->visible) << full_path;
    ASSERT_TRUE(widget->enabled) << full_path;
    io.AddMousePosEvent((widget->bounds.min_x + widget->bounds.max_x) * 0.5f,
                        (widget->bounds.min_y + widget->bounds.max_y) * 0.5f);
    frame();
    io.AddMouseButtonEvent(0, true);
    frame();
    io.AddMouseButtonEvent(0, false);
    frame();
  };

  frame();
  frame();

  // 1. Live custom asset preview is visible in Workbench Custom assets.
  const auto preview = registry.GetWidgetInfo(
      "Dungeon/ObjectBrowser/custom:custom_asset_preview");
  ASSERT_TRUE(preview.has_value());
  EXPECT_TRUE(preview->visible);

  // 2. Existing custom object edit opens ObjectTileEditorPanel natively.
  click("Dungeon/ObjectBrowser/button:edit_custom_object_tiles");
  EXPECT_EQ(open_window_count, 1);
  EXPECT_TRUE(panel.IsOpen());
  EXPECT_TRUE(panel.IsEditingCustomObject());

  // 3. Place in Room uses the native object-selected placement path.
  click("Dungeon/ObjectBrowser/button:place_custom_object");
  ASSERT_TRUE(placed_object.has_value());
  EXPECT_EQ(placed_object->id_, 0x31);
  EXPECT_EQ(placed_object->size_ & 0x1F, 0);

  // 4. New custom object opens the native CustomObjectCreateDialog modal.
  click("Dungeon/ObjectBrowser/button:new_custom_object");
  frame();
  EXPECT_EQ(create_host_queries, 1);
  ASSERT_EQ(ctx->OpenPopupStack.size(), 1);
  ASSERT_NE(ctx->OpenPopupStack.back().Window, nullptr);
  EXPECT_TRUE(ctx->OpenPopupStack.back().Window->Flags &
              ImGuiWindowFlags_Modal);
}

TEST(DungeonObjectSelectorCustomRuntimeTest, FixedSlotsMatchOracleDispatch) {
  for (int subtype = 0; subtype < 16; ++subtype) {
    EXPECT_TRUE(IsDungeonCustomObjectRuntimeSlot(0x31, subtype));
  }
  EXPECT_FALSE(IsDungeonCustomObjectRuntimeSlot(0x31, 16));
  for (int subtype = 0; subtype < 11; ++subtype) {
    EXPECT_TRUE(IsDungeonCustomObjectRuntimeSlot(0x32, subtype));
  }
  EXPECT_FALSE(IsDungeonCustomObjectRuntimeSlot(0x32, 11));
  for (int subtype = 0; subtype < 2; ++subtype) {
    EXPECT_TRUE(IsDungeonCustomObjectRuntimeSlot(0x54, subtype));
  }
  EXPECT_FALSE(IsDungeonCustomObjectRuntimeSlot(0x54, 2));
  EXPECT_FALSE(IsDungeonCustomObjectRuntimeSlot(0x30, 0));

  EXPECT_EQ(GetDungeonCustomObjectSlotName(0x31, 0), "Pit track horizontal");
  EXPECT_EQ(GetDungeonCustomObjectSlotName(0x31, 13),
            "Sword House wall object");
  EXPECT_EQ(GetDungeonCustomObjectSlotName(0x32, 2), "Ice chair");
  EXPECT_EQ(GetDungeonCustomObjectSlotName(0x54, 0), "Kydreeok body");
  EXPECT_EQ(GetDungeonCustomObjectSlotName(0x54, 1), "Manhandla body");
  EXPECT_EQ(GetDungeonCustomObjectSlotName(0x32, 3), "Floor track T north");
  EXPECT_EQ(GetDungeonCustomObjectSlotName(0x32, 4), "Floor track T south");
  EXPECT_EQ(GetDungeonCustomObjectSlotName(0x32, 10), "Pit track T west");
  EXPECT_EQ(GetDungeonCustomObjectSlotName(0x32, 11),
            "Unknown custom runtime slot");
}

TEST(DungeonObjectSelectorCustomRuntimeTest,
     MinecartManagementIsSeparateFromGraphicsOnlySlots) {
  EXPECT_TRUE(IsMinecartGraphicsRuntimeSlot(0x31, 0));
  EXPECT_TRUE(IsMinecartGraphicsRuntimeSlot(0x31, 12));
  EXPECT_TRUE(IsMinecartGraphicsRuntimeSlot(0x31, 14));
  EXPECT_FALSE(IsMinecartGraphicsRuntimeSlot(0x31, 13));
  EXPECT_FALSE(IsMinecartGraphicsRuntimeSlot(0x31, 15));
  EXPECT_FALSE(IsMinecartGraphicsRuntimeSlot(0x32, 0));
}

TEST(DungeonObjectSelectorSizeTest,
     ProgrammaticSelectionUsesPersistedSizeSemantics) {
  DungeonObjectSelector selector;

  selector.SelectObject(0x01);
  EXPECT_EQ(selector.GetPreviewObject().size(), 2);

  selector.SelectObject(0x02, -2);
  EXPECT_EQ(selector.GetPreviewObject().id_, 0x02);
  EXPECT_EQ(selector.GetPreviewObject().size(), 2);

  selector.SelectObject(0x100);
  EXPECT_EQ(selector.GetPreviewObject().size(), 0);

  selector.SelectObject(0xF99);
  EXPECT_EQ(selector.GetPreviewObject().size(), 0x06);
}

TEST(DungeonObjectSelectorSizeTest, CanonicalHelpersRespectCodecBoundaries) {
  EXPECT_TRUE(zelda3::IsRoomObjectSizeEditable(0x000));
  EXPECT_TRUE(zelda3::IsRoomObjectSizeEditable(0x0F7));
  EXPECT_FALSE(zelda3::IsRoomObjectSizeEditable(0x0F8));
  EXPECT_FALSE(zelda3::IsRoomObjectSizeEditable(0x100));

  EXPECT_EQ(zelda3::CanonicalRoomObjectSize(0x0F7, 0xFF), 0x0F);
  EXPECT_EQ(zelda3::CanonicalRoomObjectSize(0x100, 0x0A), 0);
  EXPECT_EQ(zelda3::CanonicalRoomObjectSize(0x13F, 0x0A), 0);
  EXPECT_EQ(zelda3::CanonicalRoomObjectSize(0xF80, 0), 0);
  EXPECT_EQ(zelda3::CanonicalRoomObjectSize(0xF99, 0), 0x06);
  EXPECT_EQ(zelda3::CanonicalRoomObjectSize(0xFFF, 0), 0x0F);

  EXPECT_EQ(zelda3::DefaultRoomObjectSizeForPlacement(0x0F7), 2);
  EXPECT_EQ(zelda3::DefaultRoomObjectSizeForPlacement(0x100), 0);
  EXPECT_EQ(zelda3::DefaultRoomObjectSizeForPlacement(0xF99), 0x06);
}

TEST(DungeonObjectSelectorSizeTest,
     UnsupportedOracleRuntimeSubtypeLeavesSelectionAndPreviewUnchanged) {
  DungeonObjectSelector selector;
  int callback_count = 0;
  selector.SetObjectSelectedCallback(
      [&](const zelda3::RoomObject&) { ++callback_count; });

  selector.SelectObject(0x01);
  ASSERT_TRUE(selector.IsObjectLoaded());
  ASSERT_EQ(selector.selected_object_id_for_testing(), 0x01);
  ASSERT_EQ(selector.GetPreviewObject().id_, 0x01);
  EXPECT_EQ(selector.GetPreviewObject().size(), 2);
  EXPECT_EQ(callback_count, 1);

  selector.SelectObject(0x32, 0x03);

  EXPECT_EQ(selector.selected_object_id_for_testing(), 0x01);
  EXPECT_EQ(selector.GetPreviewObject().id_, 0x01);
  EXPECT_EQ(selector.GetPreviewObject().size(), 2);
  EXPECT_EQ(callback_count, 1);
}

TEST(DungeonObjectSelectorCustomRuntimeTest,
     EnabledCustomFamilyRequiresExplicitReadySubtype) {
  ScopedSelectorCustomObjectState custom_state;
  DungeonObjectSelector selector;
  int callback_count = 0;
  selector.SetObjectSelectedCallback(
      [&](const zelda3::RoomObject&) { ++callback_count; });
  selector.SelectObject(0x01);
  ASSERT_EQ(callback_count, 1);

  selector.SelectObject(0x31);
  EXPECT_EQ(selector.selected_object_id_for_testing(), 0x01);
  EXPECT_EQ(callback_count, 1);

  selector.SelectObject(0x31, 0);
  EXPECT_EQ(selector.selected_object_id_for_testing(), 0x31);
  EXPECT_EQ(selector.GetPreviewObject().size(), 0);
  EXPECT_EQ(callback_count, 2);
}

TEST(DungeonObjectSelectorCustomRuntimeTest,
     DisabledFeatureRejectsExplicitCustomSubtypeWithoutChangingSelection) {
  ScopedSelectorCustomObjectState custom_state;
  DungeonObjectSelector selector;
  int callback_count = 0;
  selector.SetObjectSelectedCallback(
      [&](const zelda3::RoomObject&) { ++callback_count; });
  selector.SelectObject(0x01);
  ASSERT_EQ(callback_count, 1);

  core::FeatureFlags::get().kEnableCustomObjects = false;
  zelda3::DrawRoutineRegistry::Get().RefreshFeatureFlagMappings();
  selector.SelectObject(0x31, 0);

  EXPECT_EQ(selector.selected_object_id_for_testing(), 0x01);
  EXPECT_EQ(selector.GetPreviewObject().id_, 0x01);
  EXPECT_EQ(callback_count, 1);
}

TEST(DungeonObjectSelectorCustomRuntimeTest,
     MissingAndMalformedAssetsLeaveSelectionAndCallbackUnchanged) {
  ScopedSelectorCustomObjectState custom_state;
  DungeonObjectSelector selector;
  int callback_count = 0;
  selector.SetObjectSelectedCallback(
      [&](const zelda3::RoomObject&) { ++callback_count; });
  selector.SelectObject(0x01);
  ASSERT_EQ(callback_count, 1);

  selector.SelectObject(0x31, 1);
  EXPECT_EQ(selector.selected_object_id_for_testing(), 0x01);
  EXPECT_EQ(callback_count, 1);

  ASSERT_TRUE(
      custom_state.WriteRawAsset("track_UD.bin", {0x01, 0x00, 0x34, 0x12}));
  zelda3::CustomObjectManager::Get().ReloadAll();
  DungeonObjectSelectorTestAccess::SynchronizeCustomObjectGeneration(selector);
  selector.SelectObject(0x31, 1);

  EXPECT_EQ(selector.selected_object_id_for_testing(), 0x01);
  EXPECT_EQ(selector.GetPreviewObject().id_, 0x01);
  EXPECT_EQ(callback_count, 1);
}

TEST(DungeonObjectSelectorCustomRuntimeTest,
     MappingGenerationChangeClearsCachesAndMarksRoomsDirty) {
  ScopedSelectorCustomObjectState custom_state;
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(0x200000, 0)).ok());
  DungeonRoomStore rooms(&rom);
  auto& room = rooms[0];
  room.SetLoaded(true);
  DungeonObjectSelector selector(&rom);
  selector.set_rooms(&rooms);

  DungeonObjectSelectorTestAccess::SynchronizeCustomObjectGeneration(selector);
  zelda3::RoomLayerManager layer_manager;
  (void)room.GetCompositeBitmap(layer_manager);
  ASSERT_FALSE(room.IsCompositeDirty());
  DungeonObjectSelectorTestAccess::SeedPreviewCache(selector, 0x1234);
  ASSERT_TRUE(DungeonObjectSelectorTestAccess::GetCustomObjectAssetStatus(
                  selector, 0x31, 0)
                  .ok());
  ASSERT_EQ(DungeonObjectSelectorTestAccess::PreviewCacheSize(selector), 1u);
  ASSERT_EQ(
      DungeonObjectSelectorTestAccess::CustomAssetStatusCacheSize(selector),
      1u);
  const size_t invalidations_before =
      selector.preview_cache_invalidations_for_testing();

  zelda3::CustomObjectManager::Get().SetObjectFileMap(
      {{0x31, {"track_LR.bin"}}});
  DungeonObjectSelectorTestAccess::SynchronizeCustomObjectGeneration(selector);

  EXPECT_EQ(selector.preview_cache_invalidations_for_testing(),
            invalidations_before + 1);
  EXPECT_EQ(DungeonObjectSelectorTestAccess::PreviewCacheSize(selector), 0u);
  EXPECT_EQ(
      DungeonObjectSelectorTestAccess::CustomAssetStatusCacheSize(selector),
      0u);
  EXPECT_TRUE(room.IsCompositeDirty());
}

TEST(DungeonObjectSelectorCustomRuntimeTest,
     QueuedCustomPlacementRefreshesAfterValidAssetReload) {
  ScopedSelectorCustomObjectState custom_state;
  DungeonObjectSelector selector;
  int selected_count = 0;
  int invalidated_count = 0;
  selector.SetObjectSelectedCallback(
      [&](const zelda3::RoomObject&) { ++selected_count; });
  selector.SetPlacementInvalidatedCallback([&]() { ++invalidated_count; });

  selector.SelectObject(0x31, 0);
  ASSERT_TRUE(selector.IsObjectLoaded());
  ASSERT_EQ(selected_count, 1);

  ASSERT_TRUE(custom_state.WriteRawAsset(
      "track_LR.bin", {0x02, 0x00, 0x10, 0x28, 0x11, 0x28, 0x00, 0x00}));
  zelda3::CustomObjectManager::Get().ReloadAll();
  DungeonObjectSelectorTestAccess::SynchronizeCustomObjectGeneration(selector);

  EXPECT_TRUE(selector.IsObjectLoaded());
  EXPECT_EQ(selector.selected_object_id_for_testing(), 0x31);
  EXPECT_EQ(selected_count, 2);
  EXPECT_EQ(invalidated_count, 0);
}

TEST(DungeonObjectSelectorCustomRuntimeTest,
     QueuedWallCornerDoesNotRefreshAfterTrackAssetReload) {
  ScopedSelectorCustomObjectState custom_state;
  ASSERT_TRUE(custom_state.WriteRawAsset("track_corner_TL.bin",
                                         {0x01, 0x00, 0x10, 0x28, 0x00, 0x00}));
  zelda3::CustomObjectManager::Get().SetObjectFileMap(
      {{0x31, {"track_LR.bin", "track_UD.bin", "track_corner_TL.bin"}}});

  DungeonObjectSelector selector;
  int selected_count = 0;
  int invalidated_count = 0;
  selector.SetObjectSelectedCallback(
      [&](const zelda3::RoomObject&) { ++selected_count; });
  selector.SetPlacementInvalidatedCallback([&]() { ++invalidated_count; });

  selector.SelectObject(0x100);
  ASSERT_TRUE(selector.IsObjectLoaded());
  ASSERT_EQ(selected_count, 1);

  ASSERT_TRUE(custom_state.WriteRawAsset(
      "track_corner_TL.bin", {0x02, 0x00, 0x10, 0x28, 0x11, 0x28, 0x00, 0x00}));
  zelda3::CustomObjectManager::Get().ReloadAll();
  DungeonObjectSelectorTestAccess::SynchronizeCustomObjectGeneration(selector);

  EXPECT_TRUE(selector.IsObjectLoaded());
  EXPECT_EQ(selector.selected_object_id_for_testing(), 0x100);
  EXPECT_EQ(selector.GetPreviewObject().id_, 0x100);
  EXPECT_EQ(selected_count, 1);
  EXPECT_EQ(invalidated_count, 0);
}

TEST(DungeonObjectSelectorCustomRuntimeTest,
     QueuedExplicitWallOverrideRefreshesAfterAssetReload) {
  ScopedSelectorCustomObjectState custom_state;
  ASSERT_TRUE(custom_state.WriteRawAsset("wall_corner.bin",
                                         {0x01, 0x00, 0x10, 0x28, 0x00, 0x00}));
  zelda3::CustomObjectManager::Get().SetObjectFileMap(
      {{0x100, {"wall_corner.bin"}}});

  DungeonObjectSelector selector;
  int selected_count = 0;
  int invalidated_count = 0;
  selector.SetObjectSelectedCallback(
      [&](const zelda3::RoomObject&) { ++selected_count; });
  selector.SetPlacementInvalidatedCallback([&]() { ++invalidated_count; });

  selector.SelectObject(0x100);
  ASSERT_TRUE(selector.IsObjectLoaded());
  ASSERT_EQ(selected_count, 1);

  ASSERT_TRUE(custom_state.WriteRawAsset(
      "wall_corner.bin", {0x02, 0x00, 0x10, 0x28, 0x11, 0x28, 0x00, 0x00}));
  zelda3::CustomObjectManager::Get().ReloadAll();
  DungeonObjectSelectorTestAccess::SynchronizeCustomObjectGeneration(selector);

  EXPECT_TRUE(selector.IsObjectLoaded());
  EXPECT_EQ(selector.selected_object_id_for_testing(), 0x100);
  EXPECT_EQ(selected_count, 2);
  EXPECT_EQ(invalidated_count, 0);
}

TEST(DungeonObjectSelectorCustomRuntimeTest,
     QueuedExplicitWallOverrideRefreshesToVanillaWhenFeatureIsDisabled) {
  ScopedSelectorCustomObjectState custom_state;
  ASSERT_TRUE(custom_state.WriteRawAsset("wall_corner.bin",
                                         {0x01, 0x00, 0x10, 0x28, 0x00, 0x00}));
  zelda3::CustomObjectManager::Get().SetObjectFileMap(
      {{0x100, {"wall_corner.bin"}}});

  DungeonObjectSelector selector;
  int selected_count = 0;
  int invalidated_count = 0;
  selector.SetObjectSelectedCallback(
      [&](const zelda3::RoomObject&) { ++selected_count; });
  selector.SetPlacementInvalidatedCallback([&]() { ++invalidated_count; });
  selector.SelectObject(0x100);
  ASSERT_TRUE(selector.IsObjectLoaded());

  core::FeatureFlags::get().kEnableCustomObjects = false;
  zelda3::DrawRoutineRegistry::Get().RefreshFeatureFlagMappings();
  DungeonObjectSelectorTestAccess::SynchronizeCustomObjectGeneration(selector);

  EXPECT_TRUE(selector.IsObjectLoaded());
  EXPECT_EQ(selector.selected_object_id_for_testing(), 0x100);
  EXPECT_EQ(selected_count, 2);
  EXPECT_EQ(invalidated_count, 0);
}

TEST(DungeonObjectSelectorCustomRuntimeTest,
     QueuedCustomPlacementCancelsAfterAssetRemoval) {
  ScopedSelectorCustomObjectState custom_state;
  DungeonObjectSelector selector;
  int selected_count = 0;
  int invalidated_count = 0;
  selector.SetObjectSelectedCallback(
      [&](const zelda3::RoomObject&) { ++selected_count; });
  selector.SetPlacementInvalidatedCallback([&]() { ++invalidated_count; });
  selector.SelectObject(0x31, 0);
  ASSERT_TRUE(selector.IsObjectLoaded());

  ASSERT_TRUE(std::filesystem::remove(custom_state.path() / "track_LR.bin"));
  zelda3::CustomObjectManager::Get().ReloadAll();
  DungeonObjectSelectorTestAccess::SynchronizeCustomObjectGeneration(selector);

  EXPECT_FALSE(selector.IsObjectLoaded());
  EXPECT_EQ(selector.selected_object_id_for_testing(), -1);
  EXPECT_EQ(selected_count, 1);
  EXPECT_EQ(invalidated_count, 1);
}

TEST(DungeonObjectSelectorCustomRuntimeTest,
     QueuedCustomPlacementCancelsAfterSlotRemap) {
  ScopedSelectorCustomObjectState custom_state;
  DungeonObjectSelector selector;
  int invalidated_count = 0;
  selector.SetPlacementInvalidatedCallback([&]() { ++invalidated_count; });
  selector.SelectObject(0x31, 0);
  ASSERT_TRUE(selector.IsObjectLoaded());

  zelda3::CustomObjectManager::Get().SetObjectFileMap(
      {{0x31, {"missing-remap.bin"}}});
  DungeonObjectSelectorTestAccess::SynchronizeCustomObjectGeneration(selector);

  EXPECT_FALSE(selector.IsObjectLoaded());
  EXPECT_EQ(selector.selected_object_id_for_testing(), -1);
  EXPECT_EQ(invalidated_count, 1);
}

TEST(DungeonObjectSelectorCustomRuntimeTest,
     QueuedCustomPlacementCancelsWhenFeatureIsDisabled) {
  ScopedSelectorCustomObjectState custom_state;
  DungeonObjectSelector selector;
  int invalidated_count = 0;
  selector.SetPlacementInvalidatedCallback([&]() { ++invalidated_count; });
  selector.SelectObject(0x31, 0);
  ASSERT_TRUE(selector.IsObjectLoaded());

  core::FeatureFlags::get().kEnableCustomObjects = false;
  zelda3::DrawRoutineRegistry::Get().RefreshFeatureFlagMappings();
  DungeonObjectSelectorTestAccess::SynchronizeCustomObjectGeneration(selector);

  EXPECT_FALSE(selector.IsObjectLoaded());
  EXPECT_EQ(selector.selected_object_id_for_testing(), -1);
  EXPECT_EQ(invalidated_count, 1);
}

TEST(DungeonObjectSelectorCustomRuntimeTest,
     QueuedVanillaFamilyPlacementCancelsWhenFeatureIsEnabled) {
  ScopedSelectorCustomObjectState custom_state;
  core::FeatureFlags::get().kEnableCustomObjects = false;
  zelda3::DrawRoutineRegistry::Get().RefreshFeatureFlagMappings();
  DungeonObjectSelector selector;
  int selected_count = 0;
  int invalidated_count = 0;
  selector.SetObjectSelectedCallback(
      [&](const zelda3::RoomObject&) { ++selected_count; });
  selector.SetPlacementInvalidatedCallback([&]() { ++invalidated_count; });
  selector.SelectObject(0x31);
  ASSERT_TRUE(selector.IsObjectLoaded());

  core::FeatureFlags::get().kEnableCustomObjects = true;
  zelda3::DrawRoutineRegistry::Get().RefreshFeatureFlagMappings();
  DungeonObjectSelectorTestAccess::SynchronizeCustomObjectGeneration(selector);

  EXPECT_FALSE(selector.IsObjectLoaded());
  EXPECT_EQ(selector.selected_object_id_for_testing(), -1);
  EXPECT_EQ(selected_count, 1);
  EXPECT_EQ(invalidated_count, 1);
}

TEST(DungeonObjectSelectorCustomRuntimeTest,
     QueuedVanillaFamilyPlacementSurvivesAssetReloadWhileFeatureStaysDisabled) {
  ScopedSelectorCustomObjectState custom_state;
  core::FeatureFlags::get().kEnableCustomObjects = false;
  zelda3::DrawRoutineRegistry::Get().RefreshFeatureFlagMappings();
  DungeonObjectSelector selector;
  DungeonObjectSelectorTestAccess::SynchronizeCustomObjectGeneration(selector);
  int selected_count = 0;
  int invalidated_count = 0;
  selector.SetObjectSelectedCallback(
      [&](const zelda3::RoomObject&) { ++selected_count; });
  selector.SetPlacementInvalidatedCallback([&]() { ++invalidated_count; });
  selector.SelectObject(0x31);
  ASSERT_TRUE(selector.IsObjectLoaded());

  zelda3::CustomObjectManager::Get().ReloadAll();
  DungeonObjectSelectorTestAccess::SynchronizeCustomObjectGeneration(selector);

  EXPECT_TRUE(selector.IsObjectLoaded());
  EXPECT_EQ(selector.selected_object_id_for_testing(), 0x31);
  EXPECT_EQ(selected_count, 1);
  EXPECT_EQ(invalidated_count, 0);
}

TEST(DungeonObjectSelectorSizeTest,
     ChestCategoryUsesRepresentableType3ObjectIds) {
  DungeonObjectSelector selector;

  for (int object_id : {0xF99, 0xF9A, 0xFB1, 0xFB2, 0xFF5}) {
    EXPECT_TRUE(DungeonObjectSelector::IsRepresentableChestObjectId(object_id));
    EXPECT_TRUE(selector.matches_object_filter_for_testing(object_id, 3));
    EXPECT_EQ(selector.object_type_symbol_for_testing(object_id), "C");
  }

  for (int object_id : {0xF9, 0xFA, 0xF98, 0xFB0}) {
    EXPECT_FALSE(
        DungeonObjectSelector::IsRepresentableChestObjectId(object_id));
    EXPECT_FALSE(selector.matches_object_filter_for_testing(object_id, 3));
    EXPECT_NE(selector.object_type_symbol_for_testing(object_id), "C");
  }
}

TEST(DungeonObjectCategoryTest, CategoriesMatchNamedObjectFamilies) {
  struct CategoryWitness {
    int object_id;
    const char* name_fragment;
    const char* category;
  };
  // Independent witnesses from the three canonical name arrays, not the
  // selector's former guessed ID ranges. Categories describe browsing only,
  // not collision, interaction, or compositing behavior.
  for (const auto& witness : {
           CategoryWitness{0x001, "Wall", "Walls"},
           CategoryWitness{0x020, "Diagonal wall", "Walls"},
           CategoryWitness{0x061, "Wall", "Walls"},
           CategoryWitness{0x100, "Corner", "Walls"},
           CategoryWitness{0x13C, "Sanctuary wall", "Walls"},
           CategoryWitness{0xFA2, "Deep corner", "Walls"},
           CategoryWitness{0x033, "Carpet", "Floors"},
           CategoryWitness{0x049, "Floor tiles", "Floors"},
           CategoryWitness{0x079, "Water edge", "Floors"},
           CategoryWitness{0x0C4, "Floor 1", "Floors"},
           CategoryWitness{0x0C8, "Water floor", "Floors"},
           CategoryWitness{0x0D1, "Icy floor", "Floors"},
           CategoryWitness{0x0D2, "Icy floor", "Floors"},
           CategoryWitness{0x0E3, "Conveyor", "Floors"},
           CategoryWitness{0x0E7, "Heavy current water", "Floors"},
           CategoryWitness{0xFC7, "Bombable floor", "Floors"},
           CategoryWitness{0xFE6, "Pit", "Floors"},
           CategoryWitness{0xFF8, "Triforce floor", "Floors"},
           CategoryWitness{0x035, "Hole in wall", "Doors"},
           CategoryWitness{0xFF4, "Boss entrance", "Doors"},
           CategoryWitness{0xFF6, "Ganon door", "Doors"},
           CategoryWitness{0x03A, "Wall decors", "Decorations"},
           CategoryWitness{0x120, "Small torch", "Decorations"},
           CategoryWitness{0x123, "Table", "Decorations"},
           CategoryWitness{0x129, "Fireplace", "Decorations"},
           CategoryWitness{0xFD6, "Bar corner", "Decorations"},
           CategoryWitness{0xF94, "Unused", "Special"},
           CategoryWitness{0x0D3, "logic", "Special"},
           CategoryWitness{0x0F7, "Nothing", "Special"},
       }) {
    SCOPED_TRACE(witness.object_id);
    EXPECT_NE(
        zelda3::GetObjectName(witness.object_id).find(witness.name_fragment),
        std::string::npos);
    const auto actual =
        zelda3::ObjectCategories::GetObjectCategory(witness.object_id);
    ASSERT_TRUE(actual.ok()) << actual.status();
    EXPECT_EQ(*actual, witness.category);
  }
}

TEST(DungeonObjectCategoryTest,
     StairsChestsAndDoorwaysUseExactStoredObjectIds) {
  const std::vector<int> stairs = {
      0x021, 0x12D, 0x12E, 0x12F, 0x130, 0x131, 0x132, 0x133, 0x135,
      0x136, 0x138, 0x139, 0x13A, 0x13B, 0xF9B, 0xF9C, 0xF9D, 0xF9E,
      0xF9F, 0xFA0, 0xFA1, 0xFA6, 0xFA7, 0xFA8, 0xFA9, 0xFB3};
  for (const int id : stairs) {
    const auto name = zelda3::GetObjectName(id);
    EXPECT_NE(name.find("stairs"), std::string::npos) << id << ": " << name;
    EXPECT_EQ(name.find("Ladder"), std::string::npos) << id << ": " << name;
  }
  for (const auto& [category, expected] :
       std::vector<std::pair<std::string, std::vector<int>>>{
           {"Stairs", stairs},
           {"Chests", {0xF99, 0xF9A, 0xFB1, 0xFB2, 0xFF5}},
           // These are room tile objects. Ordinary doors are separate Door
           // records and must not be confused with diagonal-wall IDs17..1E.
           {"Doors", {0x035, 0xFF4, 0xFF6}}}) {
    SCOPED_TRACE(category);
    auto actual = zelda3::ObjectCategories::GetObjectsInCategory(category);
    ASSERT_TRUE(actual.ok()) << actual.status();
    std::sort(actual->begin(), actual->end());
    EXPECT_EQ(*actual, expected);
  }
  for (int id = 0xFB4; id <= 0xFB9; ++id) {
    SCOPED_TRACE(id);
    const auto category = zelda3::ObjectCategories::GetObjectCategory(id);
    ASSERT_TRUE(category.ok()) << category.status();
    EXPECT_EQ(*category, "Special");
    EXPECT_NE(*category, "Stairs");
  }
  const auto f9e_category = zelda3::ObjectCategories::GetObjectCategory(0xF9E);
  ASSERT_TRUE(f9e_category.ok()) << f9e_category.status();
  EXPECT_EQ(*f9e_category, "Stairs");
  const auto fab_category = zelda3::ObjectCategories::GetObjectCategory(0xFAB);
  ASSERT_TRUE(fab_category.ok()) << fab_category.status();
  EXPECT_EQ(*fab_category, "Decorations");
  for (const auto& category : zelda3::ObjectCategories::GetObjectCategories()) {
    if (category.name == "Stairs") {
      EXPECT_EQ(category.description.find("ladders"), std::string::npos);
    }
  }
}

TEST(DungeonObjectCategoryTest, CoversAll440RepresentableIdsExactlyOnce) {
  std::array<int, 0x1000> counts{};
  size_t entry_count = 0;
  for (const auto& category : zelda3::ObjectCategories::GetObjectCategories()) {
    SCOPED_TRACE(category.name);
    for (const int id : category.object_ids) {
      SCOPED_TRACE(id);
      const bool representable = (id >= 0 && id <= 0xF7) ||
                                 (id >= 0x100 && id <= 0x13F) ||
                                 (id >= 0xF80 && id <= 0xFFF);
      EXPECT_TRUE(representable);
      if (id >= 0 && id < static_cast<int>(counts.size())) {
        ++counts[id];
      }
      ++entry_count;
    }
  }
  EXPECT_EQ(entry_count, 440u);
  for (int id = 0; id < static_cast<int>(counts.size()); ++id) {
    const bool representable =
        id <= 0xF7 || (id >= 0x100 && id <= 0x13F) || id >= 0xF80;
    EXPECT_EQ(counts[id], representable ? 1 : 0) << "object " << id;
  }
  for (const int invalid : {-1, 0xF8, 0xF9, 0xFA, 0x140, 0x200, 0x1000}) {
    EXPECT_FALSE(zelda3::ObjectCategories::GetObjectCategory(invalid).ok())
        << invalid;
  }
}

TEST(DungeonObjectCategoryTest, SelectorFiltersUseSharedCategories) {
  DungeonObjectSelector selector;
  constexpr std::array<const char*, 7> filters = {
      "All", "Walls", "Floors", "Chests", "Doors", "Decorations", "Stairs"};
  for (const auto& category : zelda3::ObjectCategories::GetObjectCategories()) {
    SCOPED_TRACE(category.name);
    for (const int id : category.object_ids) {
      SCOPED_TRACE(id);
      EXPECT_TRUE(selector.matches_object_filter_for_testing(id, 0));
      for (int filter = 1; filter < static_cast<int>(filters.size());
           ++filter) {
        EXPECT_EQ(selector.matches_object_filter_for_testing(id, filter),
                  category.name == filters[filter])
            << filters[filter];
      }
    }
  }
}

TEST(DungeonObjectCategoryTest, FallbackSymbolsDescribeActualObjectFamilies) {
  DungeonObjectSelector selector;
  for (const auto& [id, expected] : std::vector<std::pair<int, std::string>>{
           {0x001, "|"}, {0x020, "|"}, {0x100, "|"}, {0xFA2, "|"}, {0x0C4, "_"},
           {0x0D1, "_"}, {0x033, "_"}, {0x129, "~"}, {0x03A, "~"}, {0xFD6, "~"},
           {0x021, "^"}, {0x12D, "^"}, {0xF9B, "^"}, {0xF9E, "^"}, {0xFB4, "S"},
           {0xFB5, "S"}, {0x035, "D"}, {0xFF4, "D"}, {0xFF6, "D"}, {0xF99, "C"},
           {0xFB1, "C"}}) {
    EXPECT_EQ(selector.object_type_symbol_for_testing(id), expected)
        << "object " << id;
  }
}

// ---------------------------------------------------------------------------
// Routine symbology tests (post-PR #233 integration)
//
// These exercise GetSymbologyForObject() directly — a free function in the
// zelda3 namespace — so they do not require an ImGui context or a ROM file.
// They are placed here because they pin the badge and tooltip contract that
// the selector exposes through DrawObjectAssetBrowser.
// ---------------------------------------------------------------------------

TEST(DungeonObjectRoutineSymbologyTest, Extensible4x4BadgeIsRightwards) {
  // Object 0x33 (Carpet) maps to kRightwards4x4_1to16 (routine 16).
  // The routine is extensible (repeats rightwards) with a 4x4 base pattern.
  const auto sym = zelda3::GetSymbologyForObject(0x33);
  EXPECT_EQ(sym.badge, ">") << "Rightwards category glyph must be '>'";
  EXPECT_NE(sym.family.find("4x4"), std::string::npos)
      << "Family string must encode the 4x4 base dimensions";
  EXPECT_NE(sym.family.find("Rightwards"), std::string::npos)
      << "Family string must name the Rightwards family";
  EXPECT_EQ(sym.base_width, 4);
  EXPECT_EQ(sym.base_height, 4);
  EXPECT_FALSE(sym.dual_layer)
      << "Rightwards4x4_1to16 does not write to both BG layers";
}

TEST(DungeonObjectRoutineSymbologyTest, CornerBothBGBadgeIsL2) {
  // Objects 0x108-0x10F map to kCorner4x4_BothBG (routine 35):
  //   Corner category, base 4x4, draws_to_both_bgs=true.
  // Badge = 'L' (Corner glyph) + '2' (BothBG suffix) = "L2".
  for (int obj_id = 0x108; obj_id <= 0x10F; ++obj_id) {
    SCOPED_TRACE(obj_id);
    const auto sym =
        zelda3::GetSymbologyForObject(static_cast<int16_t>(obj_id));
    EXPECT_EQ(sym.badge, "L2") << "Corner-BothBG badge must be 'L2'";
    EXPECT_TRUE(sym.dual_layer) << "kCorner4x4_BothBG writes to both BG layers";
    EXPECT_NE(sym.family.find("Corner"), std::string::npos)
        << "Family must name the Corner family";
    EXPECT_NE(sym.family.find("BothBG"), std::string::npos)
        << "Family must include the BothBG qualifier";
    EXPECT_NE(sym.family.find("4x4"), std::string::npos)
        << "Family must encode the 4x4 base dimensions";
    EXPECT_EQ(sym.base_width, 4);
    EXPECT_EQ(sym.base_height, 4);
  }
}

TEST(DungeonObjectRoutineSymbologyTest, BothBGNonCornerBadgeHasTwoSuffix) {
  // Objects 0x63-0x64 map to kDownwards4x2_1to16_BothBG (routine 9):
  //   Downwards category, base 4x2, draws_to_both_bgs=true.
  // Badge = 'v' (Downwards glyph) + '2' (BothBG suffix) = "v2".
  for (int obj_id = 0x63; obj_id <= 0x64; ++obj_id) {
    SCOPED_TRACE(obj_id);
    const auto sym =
        zelda3::GetSymbologyForObject(static_cast<int16_t>(obj_id));
    EXPECT_EQ(sym.badge, "v2") << "Downwards-BothBG badge must be 'v2'";
    EXPECT_TRUE(sym.dual_layer);
    EXPECT_NE(sym.family.find("Downwards"), std::string::npos);
    EXPECT_NE(sym.family.find("BothBG"), std::string::npos);
    EXPECT_EQ(sym.base_width, 4);
    EXPECT_EQ(sym.base_height, 2);
  }
}

TEST(DungeonObjectRoutineSymbologyTest,
     NamedSpecialsBadgesAreDistinctAndStable) {
  // The four named specials earn their own single-character badge that is
  // deliberately decoupled from the direction glyph.
  //
  //  0xF99 -> kChest (routine 39)       => "C" / "Chest"
  //  0xF98 -> kBigKeyLock (routine 92)  => "K" / "Big key lock"
  //  0xFC7 -> kBombableFloor (93)       => "B" / "Bombable floor"
  //  0xF8D -> kPrisonCell (97)          => "P" / "Prison cell"
  struct NamedCase {
    int16_t object_id;
    const char* expected_badge;
    const char* expected_family;
  };
  for (const auto& tc : {
           NamedCase{0xF99, "C", "Chest"},
           NamedCase{0xF98, "K", "Big key lock"},
           NamedCase{0xFC7, "B", "Bombable floor"},
           NamedCase{0xF8D, "P", "Prison cell"},
       }) {
    SCOPED_TRACE(tc.object_id);
    const auto sym = zelda3::GetSymbologyForObject(tc.object_id);
    EXPECT_EQ(sym.badge, tc.expected_badge);
    EXPECT_EQ(sym.family, tc.expected_family);
    EXPECT_FALSE(sym.dual_layer)
        << "Named specials do not write to both BG layers";
  }
}

TEST(DungeonObjectRoutineSymbologyTest, ChestGroupingCategoryVsRoutine) {
  // The "Chests" category groups objects that are related to chests in the
  // game world — but the draw *routine* badge tracks how each object is
  // rendered, which is a separate dimension.
  //
  // Primary chest objects (0xF99, 0xF9A) use the Chest draw routine → "C".
  // Platform/decor variants (0xFB1, 0xFB2, 0xFF5) use fixed-size Special
  // routines — "S" with dimensions — because they are rendered as a fixed
  // 4x3 or 2x2 block rather than through the chest-slot dispatch.
  //
  // This test pins both truths so a future registry change can't silently
  // move a chest object to the wrong routine.
  const auto chest_ids_or =
      zelda3::ObjectCategories::GetObjectsInCategory("Chests");
  ASSERT_TRUE(chest_ids_or.ok()) << chest_ids_or.status();
  EXPECT_EQ(chest_ids_or->size(), 5u) << "Chests category must have 5 members";

  // Primary slot objects: use the Chest draw routine.
  for (const int obj_id : {0xF99, 0xF9A}) {
    SCOPED_TRACE(obj_id);
    const auto sym =
        zelda3::GetSymbologyForObject(static_cast<int16_t>(obj_id));
    EXPECT_EQ(sym.badge, "C")
        << "Primary chest objects must have the Chest routine badge";
    EXPECT_EQ(sym.family, "Chest");
  }

  // Platform/decor variants: use fixed-size Special routines, NOT kChest.
  for (const int obj_id : {0xFB1, 0xFB2, 0xFF5}) {
    SCOPED_TRACE(obj_id);
    const auto sym =
        zelda3::GetSymbologyForObject(static_cast<int16_t>(obj_id));
    EXPECT_NE(sym.badge, "C")
        << "Chest platform/decor variants use non-Chest render routines";
    EXPECT_NE(sym.family, "Chest")
        << "Chest platform/decor variants use non-Chest render routines";
    // They are Special-category routines with fixed dimensions.
    EXPECT_EQ(sym.badge, "S");
    EXPECT_NE(sym.family.find("Special"), std::string::npos);
  }
}

TEST(DungeonObjectRoutineSymbologyTest,
     RoutineBadgeAndCategorySymbolAreSeparateSystems) {
  // The fallback tile label (GetObjectTypeSymbol, category-based: "|","_",…)
  // and the routine-overlay badge (GetSymbologyForObject, routine-based:
  // ">","v","L",…) are intentionally distinct systems.  An object can share
  // the same letter in both (e.g. "C" for Chests in both systems) but the
  // symbols for non-chest directional families never coincide.
  //
  // This test pins that contract for the selector's two presentation paths:
  //   fallback path:   object_type_symbol_for_testing() (category symbol)
  //   badge path:      GetSymbologyForObject().badge    (routine symbol)
  DungeonObjectSelector selector;

  // Walls use "|" in the category system but ">" or "v" or "L" in routine.
  {
    const std::string category_sym =
        selector.object_type_symbol_for_testing(0x001);
    const auto routine_sym = zelda3::GetSymbologyForObject(0x001);
    EXPECT_EQ(category_sym, "|");
    EXPECT_NE(routine_sym.badge, "|")
        << "Routine badge must not duplicate the category symbol for walls";
  }
  // Floors use "_" in category; 0x033 (Carpet) is Rightwards in routine.
  {
    const std::string category_sym =
        selector.object_type_symbol_for_testing(0x033);
    const auto routine_sym = zelda3::GetSymbologyForObject(0x033);
    EXPECT_EQ(category_sym, "_");
    EXPECT_NE(routine_sym.badge, "_")
        << "Routine badge must not duplicate the category symbol for floors";
  }
  // Chests: both systems happen to return "C" — that is intentional.
  {
    const std::string category_sym =
        selector.object_type_symbol_for_testing(0xF99);
    const auto routine_sym = zelda3::GetSymbologyForObject(0xF99);
    EXPECT_EQ(category_sym, "C");
    EXPECT_EQ(routine_sym.badge, "C")
        << "Chest badge must be 'C' in both systems";
  }
}

TEST(DungeonObjectRoutineSymbologyTest, UnmappedObjectBadgeIsQuestionMark) {
  // Any object ID not in the registry's object→routine mapping returns
  // badge "?" so the card overlay code can suppress it for visual cleanliness.
  //
  // 0x0140 is just above the Type 2 codec range (0x100-0x13F) and has no
  // individual entry in the registry mapping, so it returns "Unmapped".
  // (0x0F8 is NOT a valid choice here: it maps to the Chest routine, 39.)
  const auto sym = zelda3::GetSymbologyForObject(0x0140);
  EXPECT_EQ(sym.badge, "?");
  EXPECT_EQ(sym.family, "Unmapped");
}

TEST(DungeonObjectSelectorCustomRuntimeTest,
     AdmittedSixteenSlotObject32FormatsConfiguredUpperSlotNames) {
  ScopedSelectorCustomObjectState custom_state;
  const std::vector<std::string> files = {
      "furnace.bin",
      "firewood.bin",
      "ice_chair.bin",
      "track_floor_T_N.bin",
      "track_floor_T_S.bin",
      "track_floor_T_E.bin",
      "track_floor_T_W.bin",
      "track_T_N.bin",
      "track_T_S.bin",
      "track_T_E.bin",
      "track_T_W.bin",
      "timber_kettle.bin",
      "sky_crack_hairline.bin",
      "sky_crack_vent.bin",
      "sky_crack_fissure.bin",
      "sky_crack_diag.bin",
  };
  std::vector<std::vector<uint8_t>> payloads;
  for (size_t i = 0; i < files.size(); ++i) {
    std::vector<uint8_t> bin = {0x01, 0x00, static_cast<uint8_t>(0x30 + i),
                                0x28, 0x00, 0x00};
    ASSERT_TRUE(custom_state.WriteRawAsset(files[i], bin));
    payloads.push_back(std::move(bin));
  }

  std::vector<uint8_t> rom_bytes(0x200000, 0);
  auto put16 = [&](size_t addr, uint16_t val) {
    rom_bytes[addr] = static_cast<uint8_t>(val & 0xFF);
    rom_bytes[addr + 1] = static_cast<uint8_t>((val >> 8) & 0xFF);
  };
  constexpr size_t kWrapper = 0xB541;
  put16(0x8264, static_cast<uint16_t>(kWrapper));
  rom_bytes[kWrapper + 0] = 0x22;
  rom_bytes[kWrapper + 1] = 0x00;
  rom_bytes[kWrapper + 2] = 0x81;
  rom_bytes[kWrapper + 3] = 0x2C;
  rom_bytes[kWrapper + 4] = 0x60;

  constexpr size_t kBankPc = 0x2C * 0x8000;
  constexpr size_t kHandlerPc = kBankPc + 0x0100;
  const std::vector<uint8_t> prologue = {
      0x8B, 0x4B, 0xAB, 0xDA, 0x64, 0x03, 0xA5, 0x00, 0x48, 0xA5, 0x02,
      0x48, 0xA5, 0xB2, 0x0A, 0x0A, 0x05, 0xB4, 0x0A, 0xAA, 0xBD};
  std::copy(prologue.begin(), prologue.end(), rom_bytes.begin() + kHandlerPc);
  constexpr uint16_t kTableSnes = 0x8200;
  const uint16_t objects_snes =
      static_cast<uint16_t>(kTableSnes + 2 * payloads.size());
  put16(kHandlerPc + 21, kTableSnes);
  rom_bytes[kHandlerPc + 23] = 0xAA;
  rom_bytes[kHandlerPc + 24] = 0xBD;
  put16(kHandlerPc + 25, objects_snes);
  const size_t table_pc = kBankPc + (kTableSnes & 0x7FFFu);
  const size_t objects_pc = kBankPc + (objects_snes & 0x7FFFu);
  size_t next_offset = 0;
  for (size_t i = 0; i < payloads.size(); ++i) {
    put16(table_pc + 2 * i, static_cast<uint16_t>(next_offset));
    std::copy(payloads[i].begin(), payloads[i].end(),
              rom_bytes.begin() + objects_pc + next_offset);
    next_offset += payloads[i].size();
  }

  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(rom_bytes).ok());
  auto& custom = zelda3::CustomObjectManager::Get();
  custom.SetObjectFileMap({{0x32, files}});
  ASSERT_TRUE(custom.AdmitCompiledObject32Slots(rom).ok());

  for (int subtype = 0; subtype < 16; ++subtype) {
    EXPECT_TRUE(IsDungeonCustomObjectRuntimeSlot(0x32, subtype));
  }
  EXPECT_FALSE(IsDungeonCustomObjectRuntimeSlot(0x32, 16));
  EXPECT_EQ(GetDungeonCustomObjectSlotName(0x32, 2), "Ice chair");
  EXPECT_EQ(GetDungeonCustomObjectSlotName(0x32, 0x0B), "Timber kettle");
  EXPECT_EQ(GetDungeonCustomObjectSlotName(0x32, 0x0C), "Sky crack hairline");
  EXPECT_EQ(GetDungeonCustomObjectSlotName(0x32, 0x0F), "Sky crack diag");
}

TEST(DungeonObjectSelectorPaletteTest,
     DefaultsToIconsViewAndHoverPreviewsOffWithAltPeek) {
  DungeonObjectSelector selector;
  EXPECT_EQ(selector.browser_view(), workbench::DungeonBrowserView::kIcons);
  EXPECT_FALSE(selector.show_hover_details());

  // Shared helper gates tooltips strictly on toggle || Alt.
  EXPECT_FALSE(gui::TileSelectorWidget::ShouldShowHoverTooltip(
      selector.show_hover_details(), /*alt_held=*/false));
  EXPECT_TRUE(gui::TileSelectorWidget::ShouldShowHoverTooltip(
      selector.show_hover_details(), /*alt_held=*/true));

  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(0x100000, 0)).ok());
  selector.SetRom(&rom);

  ImGuiContext* previous = ImGui::GetCurrentContext();
  ImGuiContext* ctx = ImGui::CreateContext();
  ImGui::SetCurrentContext(ctx);
  absl::Cleanup cleanup = [&] {
    gui::WidgetIdRegistry::Instance().Clear();
    ImGui::DestroyContext(ctx);
    ImGui::SetCurrentContext(previous);
  };
  auto& io = ImGui::GetIO();
  io.IniFilename = nullptr;
  io.DisplaySize = ImVec2(900.0f, 700.0f);
  io.DeltaTime = 1.0f / 60.0f;
  io.ConfigInputTrickleEventQueue = false;
  io.Fonts->AddFontDefault();
  io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;

  auto frame = [&] {
    gui::WidgetIdRegistry::Instance().Clear();
    ImGui::NewFrame();
    ImGui::SetNextWindowPos(ImVec2(20.0f, 20.0f), ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(320.0f, 480.0f), ImGuiCond_Always);
    ImGui::Begin("ObjectSelectorHost", nullptr,
                 ImGuiWindowFlags_NoSavedSettings);
    selector.DrawWorkbenchBrowser();
    ImGui::End();
    ImGui::Render();
  };

  auto find_widget =
      [](const char* id) -> std::optional<gui::WidgetIdRegistry::WidgetInfo> {
    for (const auto& [path, info] :
         gui::WidgetIdRegistry::Instance().GetAllWidgets()) {
      if (info.label == id) {
        return info;
      }
    }
    return std::nullopt;
  };

  auto click_widget = [&](const char* id) {
    frame();
    const auto target = find_widget(id);
    ASSERT_TRUE(target.has_value()) << id;
    ASSERT_TRUE(target->visible) << id;
    io.AddMousePosEvent((target->bounds.min_x + target->bounds.max_x) * 0.5f,
                        (target->bounds.min_y + target->bounds.max_y) * 0.5f);
    frame();
    io.AddMouseButtonEvent(0, true);
    frame();
    io.AddMouseButtonEvent(0, false);
    frame();
  };

  frame();
  EXPECT_EQ(selector.browser_view(), workbench::DungeonBrowserView::kIcons);
  const auto hover_toggle = find_widget("hover_details_toggle");
  ASSERT_TRUE(hover_toggle.has_value());
  EXPECT_TRUE(hover_toggle->visible);

  // Clicking the List selectable toggles back to List view and Icons restores.
  ASSERT_NO_FATAL_FAILURE(click_widget("view_list"));
  EXPECT_EQ(selector.browser_view(), workbench::DungeonBrowserView::kList);
  ASSERT_NO_FATAL_FAILURE(click_widget("view_icons"));
  EXPECT_EQ(selector.browser_view(), workbench::DungeonBrowserView::kIcons);

  // Clicking hover_details_toggle enables hover previews without Alt.
  ASSERT_NO_FATAL_FAILURE(click_widget("hover_details_toggle"));
  EXPECT_TRUE(selector.show_hover_details());
  EXPECT_TRUE(gui::TileSelectorWidget::ShouldShowHoverTooltip(
      selector.show_hover_details(), /*alt_held=*/false));
}

// ---------------------------------------------------------------------------
// Expanded ($F7) objects and ($80..$FE) doors.
// ---------------------------------------------------------------------------

constexpr char kExpandedUiObjectsJson[] = R"json({
  "objects": [
    {
      "id": "0x001",
      "slug": "minecart.cart_stop",
      "display_name": "Cart Stop",
      "category": "minecart",
      "tags": ["rail"],
      "param_schema": {
        "kind": "enum",
        "values": [
          {"value": 0, "name": "north"},
          {"value": 1, "name": "south", "label": "South (flipped)"}
        ]
      },
      "resident_fingerprints": {
        "format": "oos.uw-resident-art.v1",
        "material": "d6_goron_faceted",
        "logical_artwork": "CartStop",
        "sha256_by_character": {
          "0DF": "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"
        }
      }
    },
    {
      "id": "0x010",
      "slug": "minish.rock_portal",
      "display_name": "Minish Rock Portal",
      "category": "minish",
      "draw_kind": "bytecode_tilemap",
      "width_tiles": 4,
      "height_tiles": 4,
      "param_schema": {"kind": "length"}
    }
  ]
})json";

constexpr char kExpandedUiDoorsJson[] = R"json({
  "doors": [
    {
      "door_type": "0x80",
      "slug": "minecart.portal_open",
      "display_name": "Minecart Portal",
      "composition": {
        "origin": [-1, 0],
        "size_tiles": [6, 4],
        "supported_faces": ["N", "S"]
      }
    },
    {
      "door_type": "0x82",
      "slug": "estate.west_door",
      "base_behavior": "0x18",
      "composition": {
        "origin": [0, -1],
        "size_tiles": [4, 6],
        "supported_faces": ["W", "E"]
      }
    }
  ]
})json";

// Loads the shared UI fixture catalog; skips when JSON overlays are compiled
// out of this build.
#define LOAD_EXPANDED_UI_CATALOG(catalog)                                      \
  do {                                                                         \
    const absl::Status objects_status =                                        \
        (catalog).LoadObjectsJsonFromString(kExpandedUiObjectsJson);           \
    if (objects_status.code() == absl::StatusCode::kUnimplemented) {           \
      GTEST_SKIP() << "JSON support is disabled in this build";                \
    }                                                                          \
    ASSERT_TRUE(objects_status.ok()) << objects_status;                        \
    ASSERT_TRUE((catalog).LoadDoorsJsonFromString(kExpandedUiDoorsJson).ok()); \
  } while (false)

TEST(ExpandedObjectBrowserTest, FiltersBySlugNameCategoryTagAndHexId) {
  zelda3::ExpandedEntityCatalog catalog;
  LOAD_EXPANDED_UI_CATALOG(catalog);
  const auto ids = [&](const ExpandedObjectFilter& filter) {
    std::vector<int> result;
    for (const auto* def : FilterExpandedObjects(catalog, filter)) {
      result.push_back(def->id);
    }
    return result;
  };

  EXPECT_EQ(ids({}), (std::vector<int>{0x001, 0x010}));
  EXPECT_EQ(ids({.query = "cart"}), (std::vector<int>{0x001}));
  EXPECT_EQ(ids({.query = "Rock Portal"}), (std::vector<int>{0x010}));
  EXPECT_EQ(ids({.query = "minish.rock"}), (std::vector<int>{0x010}));
  EXPECT_EQ(ids({.query = "RAIL"}), (std::vector<int>{0x001}));
  EXPECT_EQ(ids({.query = "0x010"}), (std::vector<int>{0x010}));
  EXPECT_EQ(ids({.query = "$01"}), (std::vector<int>{0x010}));
  EXPECT_EQ(ids({.query = "0x00"}), (std::vector<int>{0x001}));
  EXPECT_TRUE(ids({.query = "nothing-matches"}).empty());
  EXPECT_EQ(ids({.category = "Minish"}), (std::vector<int>{0x010}));
  EXPECT_EQ(ids({.query = "portal", .category = "minecart"}),
            std::vector<int>{});
  EXPECT_EQ(ids({.sort_by_name = true}), (std::vector<int>{0x001, 0x010}));
  EXPECT_EQ(ExpandedObjectCategories(catalog),
            (std::vector<std::string>{"minecart", "minish"}));
}

TEST(ExpandedObjectBrowserTest, ParamChoicesSizeAndNormalization) {
  zelda3::ExpandedEntityCatalog catalog;
  LOAD_EXPANDED_UI_CATALOG(catalog);
  const auto* cart = catalog.FindObject(0x001);
  const auto* portal = catalog.FindObject(0x010);
  ASSERT_NE(cart, nullptr);
  ASSERT_NE(portal, nullptr);

  const auto choices = ResolveExpandedParamChoices(*cart);
  ASSERT_EQ(choices.size(), 2u);
  EXPECT_EQ(choices[0].label, "north");
  EXPECT_EQ(choices[1].label, "South (flipped)");
  EXPECT_FALSE(ExpandedObjectUsesLengthParam(*cart));
  EXPECT_EQ(NormalizeExpandedParam(*cart, 1), 1);
  EXPECT_EQ(NormalizeExpandedParam(*cart, 9), cart->default_param & 0x0F)
      << "A param outside the variant list falls back to the default "
         "variant";

  EXPECT_TRUE(ResolveExpandedParamChoices(*portal).empty());
  EXPECT_TRUE(ExpandedObjectUsesLengthParam(*portal));
  EXPECT_EQ(NormalizeExpandedParam(*portal, 40), 0x0F);
  EXPECT_EQ(NormalizeExpandedParam(*portal, -3), 0);
  EXPECT_EQ(FormatExpandedTile8Size(catalog, *portal, 0), "4x4 Tile8");
  EXPECT_EQ(ExpandedObjectDisplayName(*portal), "Minish Rock Portal");
}

TEST(ExpandedObjectBrowserTest, PlacementObjectIsMakeExpandedWithBounds) {
  zelda3::ExpandedEntityCatalog catalog;
  LOAD_EXPANDED_UI_CATALOG(catalog);

  const auto object = MakeExpandedPlacementObject(
      catalog, 0x001, 1,
      zelda3::kExpandedFlagBothBgs | zelda3::kExpandedFlagHFlip);
  ASSERT_TRUE(object.ok()) << object.status();
  EXPECT_TRUE(object->is_expanded_);
  EXPECT_EQ(object->expanded_id_, 0x001);
  EXPECT_EQ(object->id_, zelda3::kExpandedObjectOpcode);
  EXPECT_EQ(object->size_ & 0x0F, 1);
  EXPECT_TRUE(object->all_bgs_);
  // This entry does not declare AllowHvFlip, so the flip request is dropped.
  EXPECT_EQ(object->expanded_flags_, zelda3::kExpandedFlagBothBgs);
  const auto expected = zelda3::RoomObject::MakeExpanded(
      0x001, 0, 0, 1, zelda3::kExpandedFlagBothBgs);
  EXPECT_EQ(object->EncodeExpandedObjectToBytes().b4,
            expected.EncodeExpandedObjectToBytes().b4);

  EXPECT_EQ(MakeExpandedPlacementObject(catalog, 0x7FF, 0).status().code(),
            absl::StatusCode::kNotFound);
  EXPECT_EQ(MakeExpandedPlacementObject(catalog, 0x000, 0).status().code(),
            absl::StatusCode::kInvalidArgument);
  EXPECT_EQ(MakeExpandedPlacementObject(catalog, 0x1000, 0).status().code(),
            absl::StatusCode::kInvalidArgument);
  EXPECT_EQ(MakeExpandedPlacementObject(catalog, 0x001, 0x10).status().code(),
            absl::StatusCode::kInvalidArgument);
}

TEST(ExpandedObjectBrowserTest, ResidentArtMismatchBadgeNeedsRoomGraphics) {
  zelda3::ExpandedEntityCatalog catalog;
  LOAD_EXPANDED_UI_CATALOG(catalog);
  const auto* cart = catalog.FindObject(0x001);
  const auto* portal = catalog.FindObject(0x010);
  ASSERT_NE(cart, nullptr);
  ASSERT_NE(portal, nullptr);

  using State = ExpandedResidentArtStatus::State;
  EXPECT_EQ(CheckExpandedObjectResidentArt(catalog, *portal, nullptr).state,
            State::kNotRequired);
  EXPECT_EQ(CheckExpandedObjectResidentArt(catalog, *cart, nullptr).state,
            State::kUnknown);

  DungeonRoomStore rooms;
  rooms[5].SetLoaded(true);
  const auto mismatch =
      CheckExpandedObjectResidentArt(catalog, *cart, &rooms[5]);
  EXPECT_EQ(mismatch.state, State::kMismatch);
  EXPECT_NE(mismatch.message.find("0DF"), std::string::npos);
  EXPECT_EQ(CheckExpandedObjectResidentArt(catalog, *portal, &rooms[5]).state,
            State::kNotRequired);
}

TEST(ExpandedObjectBrowserTest, CatalogLookupPrefersInjectedThenActive) {
  zelda3::ExpandedEntityCatalog injected;
  zelda3::ExpandedEntityCatalog active;
  ExpandedCatalogLookup lookup;
  EXPECT_EQ(lookup.Resolve(nullptr), nullptr);
  EXPECT_FALSE(ExpandedCatalogHasObjects(nullptr));
  EXPECT_FALSE(ExpandedCatalogHasObjects(&injected));
  {
    zelda3::ExpandedEntityCatalog::ScopedActiveCatalog scoped(&active);
    EXPECT_EQ(lookup.Resolve(nullptr), &active);
    lookup.SetInjected(&injected);
    EXPECT_EQ(lookup.Resolve(nullptr), &injected);
    EXPECT_EQ(lookup.ResolveShared(nullptr).get(), &injected);
  }
  EXPECT_EQ(lookup.Resolve(nullptr), &injected);
  lookup.SetInjected(nullptr);
  EXPECT_EQ(lookup.Resolve(nullptr), nullptr);
}

TEST(ExpandedObjectBrowserTest,
     SelectorPlacesMakeExpandedObjectAndRejectsBadIds) {
  zelda3::ExpandedEntityCatalog catalog;
  LOAD_EXPANDED_UI_CATALOG(catalog);
  DungeonObjectSelector selector;
  std::vector<zelda3::RoomObject> placed;
  selector.SetObjectSelectedCallback(
      [&](const zelda3::RoomObject& object) { placed.push_back(object); });

  EXPECT_EQ(selector.SelectExpandedObject(0x001).code(),
            absl::StatusCode::kFailedPrecondition)
      << "Without any catalog the selector must report unavailable";
  EXPECT_TRUE(placed.empty());

  selector.SetExpandedEntityCatalog(&catalog);
  ASSERT_TRUE(selector.SelectExpandedObject(0x001, 1).ok());
  ASSERT_EQ(placed.size(), 1u);
  EXPECT_TRUE(placed[0].is_expanded_);
  EXPECT_EQ(placed[0].expanded_id_, 0x001);
  EXPECT_EQ(placed[0].size_ & 0x0F, 1);
  EXPECT_TRUE(selector.IsObjectLoaded());
  EXPECT_EQ(selector.selected_expanded_id_for_testing(), 0x001);
  EXPECT_EQ(selector.selected_object_id_for_testing(), -1)
      << "Expanded selection must not light up a vanilla object card";

  EXPECT_EQ(selector.SelectExpandedObject(0x777).code(),
            absl::StatusCode::kNotFound);
  EXPECT_EQ(placed.size(), 1u);
  EXPECT_EQ(selector.selected_expanded_id_for_testing(), 0x001);

  // The default variant is used when no param is given.
  ASSERT_TRUE(selector.SelectExpandedObject(0x010).ok());
  EXPECT_EQ(placed.back().expanded_id_, 0x010);
  EXPECT_EQ(placed.back().size_ & 0x0F, 0);

  selector.DetachRuntimeContext();
  EXPECT_EQ(selector.expanded_catalog(), nullptr);
  EXPECT_EQ(selector.selected_expanded_id_for_testing(), -1);
}

TEST_F(DungeonObjectSelectorBrowsingTest, ExpandedTabListsCatalogAndSelects) {
  zelda3::ExpandedEntityCatalog catalog;
  LOAD_EXPANDED_UI_CATALOG(catalog);
  selector_->SetExpandedEntityCatalog(&catalog);
  DungeonObjectSelectorTestAccess::ShowExpanded(*selector_);
  std::vector<zelda3::RoomObject> placed;
  selector_->SetObjectSelectedCallback(
      [&](const zelda3::RoomObject& object) { placed.push_back(object); });

  Frame();
  Frame();
  const auto find_window = [&](const char* name) -> ImGuiWindow* {
    for (auto* window : context_->Windows) {
      if (window->Active &&
          std::string(window->Name).find(name) != std::string::npos) {
        return window;
      }
    }
    return nullptr;
  };
  ImGuiWindow* list = find_window("##ExpandedObjectList");
  ASSERT_NE(list, nullptr);
  EXPECT_EQ(find_window("##ObjectGrid"), nullptr);
  EXPECT_TRUE(placed.empty()) << "Browsing must not queue a placement";

  ImGui::GetIO().AddMousePosEvent(list->WorkRect.Min.x + 24.0f,
                                  list->WorkRect.Min.y + 6.0f);
  Frame();
  ImGui::GetIO().AddMouseButtonEvent(ImGuiMouseButton_Left, true);
  Frame();
  ImGui::GetIO().AddMouseButtonEvent(ImGuiMouseButton_Left, false);
  Frame();
  ASSERT_EQ(placed.size(), 1u);
  EXPECT_TRUE(placed[0].is_expanded_);
  EXPECT_EQ(placed[0].expanded_id_, 0x001);
  Frame();  // The selection panel renders above the list, one frame later.
  EXPECT_NE(find_window("##ExpandedSelection"), nullptr);
}

TEST_F(DungeonObjectSelectorBrowsingTest, ExpandedTabWithoutCatalogShowsNote) {
  DungeonObjectSelectorTestAccess::ShowExpanded(*selector_);
  Frame();
  Frame();
  for (auto* window : context_->Windows) {
    EXPECT_EQ(std::string(window->Name).find("##ExpandedObjectList"),
              std::string::npos);
  }
  EXPECT_FALSE(selector_->IsObjectLoaded());
}

TEST_F(DungeonObjectSelectorBrowsingTest, ExpandedTabStaysInsideAtFontScales) {
  zelda3::ExpandedEntityCatalog catalog;
  LOAD_EXPANDED_UI_CATALOG(catalog);
  selector_->SetExpandedEntityCatalog(&catalog);
  DungeonObjectSelectorTestAccess::ShowExpanded(*selector_);
  ASSERT_TRUE(selector_->SelectExpandedObject(0x001).ok());

  for (const float scale : {0.9f, 1.0f, 1.5f}) {
    ImGui::GetStyle().FontScaleMain = scale;
    Frame();
    Frame();
    for (auto* window : context_->Windows) {
      const std::string name = window->Name;
      if (!window->Active ||
          (name.find("##ExpandedObjectList") == std::string::npos &&
           name.find("##ExpandedSelection") == std::string::npos)) {
        continue;
      }
      EXPECT_LE(window->ScrollMax.x, 0.5f)
          << name << " scrolls horizontally at font scale " << scale;
    }
  }
  ImGui::GetStyle().FontScaleMain = 1.0f;
}

TEST(DoorEditorExpandedTest, LabelsFacesAndEditableTypeBytes) {
  zelda3::ExpandedEntityCatalog catalog;
  LOAD_EXPANDED_UI_CATALOG(catalog);
  const auto* portal = catalog.FindDoor(0x80);
  const auto* west = catalog.FindDoor(0x82);
  ASSERT_NE(portal, nullptr);
  ASSERT_NE(west, nullptr);

  EXPECT_EQ(DoorTypeDisplayName(static_cast<zelda3::DoorType>(0x80), &catalog),
            "Minecart Portal");
  EXPECT_EQ(DoorTypeDisplayName(static_cast<zelda3::DoorType>(0x90), &catalog),
            "Expanded door 0x90");
  EXPECT_EQ(DoorTypeDisplayName(zelda3::DoorType::NormalDoor, &catalog),
            "Normal Door");
  EXPECT_EQ(DoorTypeDisplayName(zelda3::DoorType::NormalDoor, nullptr),
            "Normal Door");
  EXPECT_EQ(ExpandedDoorDisplayName(*west), "estate.west_door");

  EXPECT_EQ(FormatExpandedDoorComposition(*portal), "6x4 Tile8");
  EXPECT_EQ(FormatExpandedDoorFaces(*portal), "N S");
  EXPECT_EQ(FormatExpandedDoorFaces(*west), "W E");
  EXPECT_NE(ExpandedDoorBaseBehaviorLabel(*west).find("(0x18)"),
            std::string::npos);

  EXPECT_TRUE(IsEditableDoorTypeByte(0x00, nullptr));
  EXPECT_TRUE(IsEditableDoorTypeByte(0x66, nullptr));
  EXPECT_FALSE(IsEditableDoorTypeByte(0x03, nullptr));
  EXPECT_FALSE(IsEditableDoorTypeByte(0x68, &catalog));
  EXPECT_FALSE(IsEditableDoorTypeByte(0x80, nullptr));
  EXPECT_TRUE(IsEditableDoorTypeByte(0x80, &catalog));
  EXPECT_TRUE(IsEditableDoorTypeByte(0x82, &catalog));
  EXPECT_FALSE(IsEditableDoorTypeByte(0x99, &catalog));
}

TEST(DoorEditorExpandedTest, HandlerValidatesFacesWithoutAffectingVanilla) {
  zelda3::ExpandedEntityCatalog catalog;
  LOAD_EXPANDED_UI_CATALOG(catalog);
  DoorInteractionHandler handler;
  const auto portal = static_cast<zelda3::DoorType>(0x80);

  EXPECT_EQ(
      handler.ValidateDoorTypeForFace(portal, zelda3::DoorDirection::North)
          .code(),
      absl::StatusCode::kFailedPrecondition)
      << "Expanded doors need a catalog entry before they can be "
         "placed";
  for (const auto direction :
       {zelda3::DoorDirection::North, zelda3::DoorDirection::South,
        zelda3::DoorDirection::West, zelda3::DoorDirection::East}) {
    EXPECT_TRUE(
        handler.ValidateDoorTypeForFace(zelda3::DoorType::NormalDoor, direction)
            .ok());
  }

  handler.SetExpandedEntityCatalog(&catalog);
  EXPECT_TRUE(
      handler.ValidateDoorTypeForFace(portal, zelda3::DoorDirection::North)
          .ok());
  EXPECT_TRUE(
      handler.ValidateDoorTypeForFace(portal, zelda3::DoorDirection::South)
          .ok());
  EXPECT_EQ(handler.ValidateDoorTypeForFace(portal, zelda3::DoorDirection::West)
                .code(),
            absl::StatusCode::kInvalidArgument);
  EXPECT_EQ(handler
                .ValidateDoorTypeForFace(static_cast<zelda3::DoorType>(0xA0),
                                         zelda3::DoorDirection::North)
                .code(),
            absl::StatusCode::kFailedPrecondition);
  EXPECT_TRUE(handler
                  .ValidateDoorTypeForFace(zelda3::DoorType::SmallKeyDoor,
                                           zelda3::DoorDirection::West)
                  .ok());
  handler.SetDoorType(portal);
  EXPECT_EQ(handler.GetDoorType(), portal);
}

TEST(DoorEditorExpandedTest, PanelListsExpandedDoorsAndWrapsAtFontScales) {
  zelda3::ExpandedEntityCatalog catalog;
  LOAD_EXPANDED_UI_CATALOG(catalog);
  auto* previous_context = ImGui::GetCurrentContext();
  auto* context = ImGui::CreateContext();
  ImGui::SetCurrentContext(context);
  auto& io = ImGui::GetIO();
  io.DisplaySize = ImVec2(1000, 900);
  io.DeltaTime = 1.0f / 60.0f;
  io.IniFilename = nullptr;
  io.LogFilename = nullptr;
  io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;

  DoorEditorContent content;
  content.SetExpandedEntityCatalog(&catalog);
  for (const float scale : {0.9f, 1.5f}) {
    ImGui::GetStyle().FontScaleMain = scale;
    for (int frame = 0; frame < 2; ++frame) {
      ImGui::NewFrame();
      ImGui::SetNextWindowPos(ImVec2(20, 20));
      ImGui::SetNextWindowSize(ImVec2(360, 700));
      ImGui::Begin("DoorEditorExpanded", nullptr,
                   ImGuiWindowFlags_NoSavedSettings);
      content.Draw(nullptr);
      ImGui::End();
      ImGui::Render();
    }
    ImGuiWindow* grid = nullptr;
    for (auto* window : context->Windows) {
      if (window->Active &&
          std::string(window->Name).find("##ExpandedDoorGrid") !=
              std::string::npos) {
        grid = window;
      }
    }
    ASSERT_NE(grid, nullptr) << "Expanded door list missing at scale " << scale;
    EXPECT_LE(grid->ScrollMax.x, 0.5f)
        << "Expanded door rows overflow at font scale " << scale;
  }
  ImGui::DestroyContext(context);
  ImGui::SetCurrentContext(previous_context);
}

// Mixed-axis door: authored 6x4 for N, also supported on W (transposed).
constexpr char kExpandedGhostDoorsJson[] = R"json({
  "doors": [
    {
      "door_type": "0x84",
      "slug": "test.mixed_axis",
      "composition": {
        "origin": [-1, 0],
        "size_tiles": [6, 4],
        "supported_faces": ["N", "W"],
        "inset_redraw_rect": {"origin": [0, 0], "size": [2, 1]}
      }
    },
    {
      "door_type": "0x85",
      "slug": "test.no_composition"
    }
  ]
})json";

TEST(DoorGhostFootprintTest, CompositionSizesExpandedDoorGhostByFace) {
  zelda3::ExpandedEntityCatalog catalog;
  LOAD_EXPANDED_UI_CATALOG(catalog);
  constexpr int kTile = zelda3::DoorPositionManager::kTileSize;
  constexpr uint8_t kPos = 3;
  const auto portal = static_cast<zelda3::DoorType>(0x80);
  const auto west_door = static_cast<zelda3::DoorType>(0x82);

  const auto [nx, ny] = zelda3::DoorPositionManager::PositionToTileCoords(
      kPos, zelda3::DoorDirection::North);
  const auto north = ResolveDoorGhostFootprint(
      kPos, zelda3::DoorDirection::North, portal, &catalog);
  EXPECT_TRUE(north.from_composition);
  EXPECT_EQ(north.x, (nx - 1) * kTile);
  EXPECT_EQ(north.y, ny * kTile);
  EXPECT_EQ(north.width, 6 * kTile);
  EXPECT_EQ(north.height, 4 * kTile);
  EXPECT_FALSE(north.inset.has_value());

  const auto [sx, sy] = zelda3::DoorPositionManager::PositionToTileCoords(
      kPos, zelda3::DoorDirection::South);
  const auto south = ResolveDoorGhostFootprint(
      kPos, zelda3::DoorDirection::South, portal, &catalog);
  EXPECT_EQ(south.x, (sx - 1) * kTile);
  EXPECT_EQ(south.y, sy * kTile);
  EXPECT_EQ(south.width, 6 * kTile);
  EXPECT_EQ(south.height, 4 * kTile);

  const auto west = ResolveDoorGhostFootprint(kPos, zelda3::DoorDirection::West,
                                              west_door, &catalog);
  const auto [wx, wy] = zelda3::DoorPositionManager::PositionToTileCoords(
      kPos, zelda3::DoorDirection::West);
  EXPECT_TRUE(west.from_composition);
  EXPECT_EQ(west.x, wx * kTile);
  EXPECT_EQ(west.y, (wy - 1) * kTile);
  EXPECT_EQ(west.width, 4 * kTile);
  EXPECT_EQ(west.height, 6 * kTile);
}

TEST(DoorGhostFootprintTest, VanillaFootprintKeptWithoutUsableComposition) {
  zelda3::ExpandedEntityCatalog catalog;
  LOAD_EXPANDED_UI_CATALOG(catalog);
  ASSERT_TRUE(catalog.LoadDoorsJsonFromString(kExpandedGhostDoorsJson).ok());
  constexpr uint8_t kPos = 2;
  const auto expect_vanilla = [&](zelda3::DoorDirection dir,
                                  zelda3::DoorType type,
                                  const zelda3::ExpandedEntityCatalog* cat) {
    const auto [vx, vy, vw, vh] =
        zelda3::DoorPositionManager::GetDoorEditorBounds(kPos, dir, type);
    const auto footprint = ResolveDoorGhostFootprint(kPos, dir, type, cat);
    EXPECT_FALSE(footprint.from_composition);
    EXPECT_FALSE(footprint.inset.has_value());
    EXPECT_EQ(footprint.x, vx);
    EXPECT_EQ(footprint.y, vy);
    EXPECT_EQ(footprint.width, vw);
    EXPECT_EQ(footprint.height, vh);
  };

  // Vanilla door types ignore the catalog entirely.
  expect_vanilla(zelda3::DoorDirection::North, zelda3::DoorType::NormalDoor,
                 &catalog);
  expect_vanilla(zelda3::DoorDirection::East, zelda3::DoorType::SmallKeyDoor,
                 nullptr);
  // Expanded door without a catalog, without a composition, or on a face the
  // composition does not support.
  expect_vanilla(zelda3::DoorDirection::North,
                 static_cast<zelda3::DoorType>(0x80), nullptr);
  expect_vanilla(zelda3::DoorDirection::North,
                 static_cast<zelda3::DoorType>(0x85), &catalog);
  expect_vanilla(zelda3::DoorDirection::West,
                 static_cast<zelda3::DoorType>(0x80), &catalog);
  expect_vanilla(zelda3::DoorDirection::North,
                 static_cast<zelda3::DoorType>(0xA0), &catalog);
}

TEST(DoorGhostFootprintTest, MixedAxisCompositionTransposesAndScalesInset) {
  zelda3::ExpandedEntityCatalog catalog;
  const absl::Status status =
      catalog.LoadDoorsJsonFromString(kExpandedGhostDoorsJson);
  if (status.code() == absl::StatusCode::kUnimplemented) {
    GTEST_SKIP() << "JSON support is disabled in this build";
  }
  ASSERT_TRUE(status.ok()) << status;
  constexpr int kTile = zelda3::DoorPositionManager::kTileSize;
  constexpr uint8_t kPos = 1;
  const auto type = static_cast<zelda3::DoorType>(0x84);

  const auto [nx, ny] = zelda3::DoorPositionManager::PositionToTileCoords(
      kPos, zelda3::DoorDirection::North);
  const auto north = ResolveDoorGhostFootprint(
      kPos, zelda3::DoorDirection::North, type, &catalog);
  EXPECT_EQ(north.width, 6 * kTile);
  EXPECT_EQ(north.height, 4 * kTile);
  ASSERT_TRUE(north.inset.has_value());
  EXPECT_EQ(north.inset->x, nx * kTile);
  EXPECT_EQ(north.inset->y, ny * kTile);
  EXPECT_EQ(north.inset->width, 2 * kTile);
  EXPECT_EQ(north.inset->height, 1 * kTile);

  const auto [wx, wy] = zelda3::DoorPositionManager::PositionToTileCoords(
      kPos, zelda3::DoorDirection::West);
  const auto west = ResolveDoorGhostFootprint(kPos, zelda3::DoorDirection::West,
                                              type, &catalog);
  EXPECT_EQ(west.x, wx * kTile);
  EXPECT_EQ(west.y, (wy - 1) * kTile);
  EXPECT_EQ(west.width, 4 * kTile);
  EXPECT_EQ(west.height, 6 * kTile);
  ASSERT_TRUE(west.inset.has_value());
  EXPECT_EQ(west.inset->width, 1 * kTile);
  EXPECT_EQ(west.inset->height, 2 * kTile);
}

TEST(DoorGhostFootprintTest, HandlerCatalogInjectionAndReset) {
  zelda3::ExpandedEntityCatalog catalog;
  DoorInteractionHandler handler;
  ASSERT_EQ(zelda3::ExpandedEntityCatalog::ActiveCatalog(), nullptr);
  EXPECT_EQ(handler.expanded_catalog(), nullptr);

  handler.SetExpandedEntityCatalog(&catalog);
  EXPECT_EQ(handler.expanded_catalog(), &catalog);

  auto shared = std::make_shared<const zelda3::ExpandedEntityCatalog>();
  handler.SetExpandedEntityCatalogShared(shared);
  EXPECT_EQ(handler.expanded_catalog(), shared.get());
  // A raw injection replaces a shared one, and null detaches both.
  handler.SetExpandedEntityCatalog(&catalog);
  EXPECT_EQ(handler.expanded_catalog(), &catalog);
  handler.SetExpandedEntityCatalog(nullptr);
  EXPECT_EQ(handler.expanded_catalog(), nullptr);
}

TEST(DungeonEditorV2ExpandedCatalogTest, LifecycleInjectsAndDetachesCatalog) {
  ImGuiContext* previous_context = ImGui::GetCurrentContext();
  ImGuiContext* context = ImGui::CreateContext();
  ImGui::SetCurrentContext(context);
  ImGui::GetIO().IniFilename = nullptr;

  Rom rom;
  Rom other_rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(0x200000, 0)).ok());
  ASSERT_TRUE(other_rom.LoadFromData(std::vector<uint8_t>(0x200000, 0)).ok());
  {
    DungeonEditorV2 editor(&rom);
    EXPECT_EQ(editor.expanded_entity_catalog(), nullptr)
        << "Catalog must not be decoded before a viewer or Load() needs it";

    // Materialize room 5, then open its viewer: the editor decodes the ROM's
    // OOSO/OOSD tables once and binds room and door handler.
    zelda3::Room& room = editor.rooms()[5];
    DungeonCanvasViewer* viewer = editor.GetStandaloneViewerForRoom(5);
    ASSERT_NE(viewer, nullptr);
    const auto* catalog = editor.expanded_entity_catalog();
    ASSERT_NE(catalog, nullptr);
    EXPECT_EQ(room.expanded_catalog(), catalog);
    EXPECT_EQ(viewer->object_interaction()
                  .entity_coordinator()
                  .door_handler()
                  .expanded_catalog(),
              catalog);

    // Same ROM: viewer lookups keep the cached catalog.
    editor.SetRom(&rom);
    EXPECT_EQ(editor.expanded_entity_catalog(), catalog);

    // ROM change: every consumer drops the catalog before it is destroyed.
    editor.SetRom(&other_rom);
    EXPECT_EQ(editor.expanded_entity_catalog(), nullptr);
    EXPECT_EQ(zelda3::ExpandedEntityCatalog::ActiveCatalog(), nullptr);

    // Rebuilds lazily for the new ROM, then detaches on teardown.
    DungeonCanvasViewer* next_viewer = editor.GetStandaloneViewerForRoom(6);
    ASSERT_NE(next_viewer, nullptr);
    ASSERT_NE(editor.expanded_entity_catalog(), nullptr);
    EXPECT_EQ(next_viewer->object_interaction()
                  .entity_coordinator()
                  .door_handler()
                  .expanded_catalog(),
              editor.expanded_entity_catalog());
    editor.PrepareForSessionTeardown();
    EXPECT_EQ(editor.expanded_entity_catalog(), nullptr);
  }
  ImGui::DestroyContext(context);
  ImGui::SetCurrentContext(previous_context);
}

TEST(DungeonEditorV2ExpandedCatalogTest,
     SetDependenciesLoadsAndRebindsManifestOverlay) {
  zelda3::ExpandedEntityCatalog probe;
  if (probe.LoadObjectsJsonFromString(R"({"objects":[]})").code() ==
      absl::StatusCode::kUnimplemented) {
    GTEST_SKIP() << "JSON support is disabled in this build";
  }

  ImGuiContext* previous_context = ImGui::GetCurrentContext();
  ImGuiContext* context = ImGui::CreateContext();
  ImGui::SetCurrentContext(context);
  ImGui::GetIO().IniFilename = nullptr;

  const auto stamp =
      std::chrono::steady_clock::now().time_since_epoch().count();
  const std::filesystem::path root =
      std::filesystem::temp_directory_path() /
      ("yaze_expanded_catalog_manifest_" + std::to_string(stamp));
  std::filesystem::create_directories(root / "Data");
  absl::Cleanup cleanup_dir([&root]() {
    std::error_code ec;
    std::filesystem::remove_all(root, ec);
  });

  const std::filesystem::path objects_path = root / "Data" / "objects.json";
  const std::filesystem::path doors_a_path = root / "Data" / "doors_a.json";
  const std::filesystem::path doors_b_path = root / "Data" / "doors_b.json";
  {
    std::ofstream(objects_path) << kExpandedUiObjectsJson;
    std::ofstream(doors_a_path) << kExpandedUiDoorsJson;
    std::ofstream(doors_b_path) << R"json({
      "doors": [
        {
          "door_type": "0x80",
          "slug": "rebound.portal",
          "display_name": "Rebound Portal",
          "composition": {
            "origin": [-2, 0],
            "size_tiles": [8, 5],
            "supported_faces": ["N"]
          }
        }
      ]
    })json";
  }

  auto obj_sha = core::ComputeSourceArtifactFileSha256(objects_path);
  auto door_a_sha = core::ComputeSourceArtifactFileSha256(doors_a_path);
  auto door_b_sha = core::ComputeSourceArtifactFileSha256(doors_b_path);
  ASSERT_TRUE(obj_sha.ok()) << obj_sha.status();
  ASSERT_TRUE(door_a_sha.ok()) << door_a_sha.status();
  ASSERT_TRUE(door_b_sha.ok()) << door_b_sha.status();

  std::vector<uint8_t> rom_bytes(0x400000, 0);
  auto write_header = [&](uint32_t snes, const char* magic, uint16_t stride) {
    const uint32_t pc = SnesToPc(snes);
    rom_bytes[pc + 0] = static_cast<uint8_t>(magic[0]);
    rom_bytes[pc + 1] = static_cast<uint8_t>(magic[1]);
    rom_bytes[pc + 2] = static_cast<uint8_t>(magic[2]);
    rom_bytes[pc + 3] = static_cast<uint8_t>(magic[3]);
    rom_bytes[pc + 4] = 1;
    rom_bytes[pc + 8] = static_cast<uint8_t>(stride & 0xFF);
  };
  write_header(zelda3::kDefaultExpandedObjectsHeaderSnes, "OOSO", 16);
  write_header(zelda3::kDefaultExpandedDoorsHeaderSnes, "OOSD", 32);

  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(rom_bytes).ok());

  auto init_project = [&](project::YazeProject& proj,
                          const std::string& door_rel,
                          const std::string& door_sha) {
    proj.code_folder = root.string();
    proj.filepath = (root / "test.yaze").string();
    const std::string manifest_json = absl::StrFormat(
        R"json({
          "manifest_version": 2,
          "hack_name": "Catalog Wiring Test",
          "expanded_objects": {
            "schema_version": 1,
            "header_magic": "OOSO",
            "header_snes": "0x739000",
            "opcode": "0xF7",
            "catalog_path": "Data/objects.json",
            "catalog_sha256": "%s"
          },
          "expanded_doors": {
            "schema_version": 1,
            "header_magic": "OOSD",
            "header_snes": "0x73D000",
            "catalog_path": "%s",
            "catalog_sha256": "%s"
          }
        })json",
        *obj_sha, door_rel, door_sha);
    ASSERT_TRUE(proj.hack_manifest.LoadFromString(manifest_json).ok());
  };

  project::YazeProject project_a;
  project::YazeProject project_b;
  init_project(project_a, "Data/doors_a.json", *door_a_sha);
  init_project(project_b, "Data/doors_b.json", *door_b_sha);

  {
    DungeonEditorV2 editor(&rom);
    EditorDependencies deps;
    deps.rom = &rom;
    deps.project = &project_a;
    editor.SetDependencies(deps);

    zelda3::Room& room = editor.rooms()[5];
    DungeonCanvasViewer* viewer = editor.GetStandaloneViewerForRoom(5);
    ASSERT_NE(viewer, nullptr);

    const auto* cat_a = editor.expanded_entity_catalog();
    ASSERT_NE(cat_a, nullptr);
    ASSERT_NE(cat_a->FindObject(0x001), nullptr);
    const auto* door_a = cat_a->FindDoor(0x80);
    ASSERT_NE(door_a, nullptr);
    EXPECT_EQ(door_a->slug, "minecart.portal_open");
    ASSERT_TRUE(door_a->composition.has_value());
    EXPECT_EQ(door_a->composition->width_tiles, 6);
    EXPECT_EQ(room.expanded_catalog(), cat_a);

    // Add a placed 0x80 North door and verify hit-testing uses its 6x4
    // composition footprint (one tile left of the vanilla anchor).
    zelda3::Room::Door placed;
    placed.position = 1;
    placed.direction = zelda3::DoorDirection::North;
    placed.type = static_cast<zelda3::DoorType>(0x80);
    room.AddDoor(placed);
    const auto [nx, ny] = zelda3::DoorPositionManager::PositionToTileCoords(
        placed.position, placed.direction);
    constexpr int kTile = zelda3::DoorPositionManager::kTileSize;
    auto& door_handler =
        viewer->object_interaction().entity_coordinator().door_handler();
    EXPECT_EQ(
        door_handler.GetEntityAtPosition((nx - 1) * kTile + 1, ny * kTile + 1),
        std::optional<size_t>(0));
    EXPECT_EQ(
        door_handler.GetEntityAtPosition((nx - 2) * kTile + 1, ny * kTile + 1),
        std::nullopt);

    // Rebinding dependencies reloads the manifest overlay into all consumers.
    deps.project = &project_b;
    editor.SetDependencies(deps);
    const auto* cat_b = editor.expanded_entity_catalog();
    ASSERT_NE(cat_b, nullptr);
    const auto* door_b = cat_b->FindDoor(0x80);
    ASSERT_NE(door_b, nullptr);
    EXPECT_EQ(door_b->slug, "rebound.portal");
    ASSERT_TRUE(door_b->composition.has_value());
    EXPECT_EQ(door_b->composition->width_tiles, 8);
    EXPECT_EQ(room.expanded_catalog(), cat_b);
    EXPECT_EQ(door_handler.expanded_catalog(), cat_b);
    EXPECT_EQ(
        door_handler.GetEntityAtPosition((nx - 2) * kTile + 1, ny * kTile + 1),
        std::optional<size_t>(0));

    editor.PrepareForSessionTeardown();
    EXPECT_EQ(editor.expanded_entity_catalog(), nullptr);
  }
  ImGui::DestroyContext(context);
  ImGui::SetCurrentContext(previous_context);
}

#undef LOAD_EXPANDED_UI_CATALOG

}  // namespace
}  // namespace editor
}  // namespace yaze
