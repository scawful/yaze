#include "app/editor/dungeon/workspace/room_matrix_content.h"

#include <algorithm>
#include <array>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "absl/cleanup/cleanup.h"
#include "app/editor/dungeon/dungeon_editor_v2.h"
#include "app/editor/dungeon/dungeon_room_composite.h"
#include "app/editor/dungeon/dungeon_room_transfer.h"
#include "app/gfx/resource/arena.h"
#include "app/gui/automation/widget_id_registry.h"
#include "core/features.h"
#include "gtest/gtest.h"
#include "imgui/imgui_internal.h"
#include "rom/snes.h"
#include "test_utils/expanded_entrance_fixture.h"
#include "unit/editor/room_matrix_content_test_peer.h"
#include "zelda3/dungeon/dungeon_rom_addresses.h"
#include "zelda3/dungeon/dungeon_room_layout.h"
#include "zelda3/game_data.h"

namespace yaze::editor {

namespace {

TEST(RoomMatrixSwatchTest, PreservesPaletteDifferencesAndDarkInkContrast) {
  const auto purple =
      RoomMatrixContentTestPeer::Swatch({0.3f, 0.2f, 0.5f, 1.0f});
  const auto amber =
      RoomMatrixContentTestPeer::Swatch({0.7f, 0.5f, 0.2f, 1.0f});
  const auto gray = RoomMatrixContentTestPeer::Swatch({0.5f, 0.5f, 0.5f, 1.0f});
  EXPECT_GT(purple.z - purple.y, 0.35f);
  EXPECT_GT(amber.x - amber.z, 0.45f);
  EXPECT_EQ(gray.x, gray.y);
  EXPECT_EQ(gray.y, gray.z);
  for (const auto& c : {purple, amber, gray}) {
    const float brightness = 0.2126f * c.x + 0.7152f * c.y + 0.0722f * c.z;
    EXPECT_GT(brightness, 0.55f);
    EXPECT_LT(brightness, 0.80f);
  }
}

class RoomMatrixFixedPreviewTest : public ::testing::Test {
 protected:
  void SetUp() override {
    previous_ = ImGui::GetCurrentContext();
    context_ = ImGui::CreateContext();
    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = ImVec2(1000, 900);
    io.DeltaTime = 1.0f / 60.0f;
    io.ConfigInputTrickleEventQueue = false;
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    matrix_ = std::make_unique<RoomMatrixContent>(
        &current_, &active_, [this](int room_id) { clicked_ = room_id; });
  }

  void TearDown() override {
    matrix_.reset();
    gui::WidgetIdRegistry::Instance().Clear();
    gfx::Arena::Get().ClearTextureQueue();
    ImGui::DestroyContext(context_);
    ImGui::SetCurrentContext(previous_);
  }

  void Frame(ImVec2 size = ImVec2(320, 480)) {
    gui::WidgetIdRegistry::Instance().Clear();
    ImGui::NewFrame();
    ImGui::SetNextWindowPos(ImVec2(20, 20), ImGuiCond_Always);
    ImGui::SetNextWindowSize(size, ImGuiCond_Always);
    ImGui::Begin("FixedMatrixHost", nullptr, ImGuiWindowFlags_NoSavedSettings);
    matrix_->DrawInWorkbench();
    ImGui::End();
    ImGui::Render();
  }

  std::optional<gui::WidgetIdRegistry::WidgetInfo> Widget(const char* label) {
    for (const auto& [path, info] :
         gui::WidgetIdRegistry::Instance().GetAllWidgets()) {
      if (info.label == label)
        return info;
    }
    return std::nullopt;
  }

  std::optional<gui::WidgetIdRegistry::WidgetInfo> Cell(int room_id) {
    const std::string label = absl::StrFormat("Room 0x%03X", room_id);
    return Widget(label.c_str());
  }

  void Click(const char* label, int button = ImGuiMouseButton_Left) {
    const auto item = Widget(label);
    ASSERT_TRUE(item.has_value()) << label;
    ASSERT_TRUE(item->visible) << label;
    auto& io = ImGui::GetIO();
    io.AddMousePosEvent((item->bounds.min_x + item->bounds.max_x) * 0.5f,
                        (item->bounds.min_y + item->bounds.max_y) * 0.5f);
    Frame();
    io.AddMouseButtonEvent(button, true);
    Frame();
    io.AddMouseButtonEvent(button, false);
    Frame();
  }

  ImGuiWindow* Child(const char* id) {
    const std::string name = std::string("/") + id + "_";
    for (auto* window : context_->Windows) {
      if (window->Active &&
          std::string(window->Name).find(name) != std::string::npos)
        return window;
    }
    return nullptr;
  }

  int current_ = 0x20;
  int clicked_ = -1;
  ImVector<int> active_;
  ImGuiContext* previous_ = nullptr;
  ImGuiContext* context_ = nullptr;
  std::unique_ptr<RoomMatrixContent> matrix_;
};

TEST_F(RoomMatrixFixedPreviewTest, PlainHoverPreviewsTheRoomBesideTheCursor) {
  const auto tooltip_open = [this]() {
    for (auto* window : context_->Windows) {
      if (window->Active && (window->Flags & ImGuiWindowFlags_Tooltip))
        return true;
    }
    return false;
  };
  Frame();
  Frame();
  EXPECT_FALSE(tooltip_open());
  const auto cell = Cell(0x50);
  ASSERT_TRUE(cell.has_value());
  auto& io = ImGui::GetIO();
  ASSERT_FALSE(io.KeyAlt);
  io.AddMousePosEvent((cell->bounds.min_x + cell->bounds.max_x) * 0.5f,
                      (cell->bounds.min_y + cell->bounds.max_y) * 0.5f);
  Frame();
  Frame();
  EXPECT_TRUE(tooltip_open());
  EXPECT_EQ(clicked_, -1);
  EXPECT_EQ(current_, 0x20);
  io.AddMousePosEvent(-1000, -1000);
  Frame();
  Frame();
  EXPECT_FALSE(tooltip_open());
}

TEST_F(RoomMatrixFixedPreviewTest,
       HoverRetainsStablePreviewAndClickAloneNavigates) {
  Frame();
  Frame();
  EXPECT_EQ(matrix_->preview_room_id(), current_);
  EXPECT_EQ(Child("##RoomMatrixFixedPreview"), nullptr);
  ASSERT_NE(Child("##RoomMatrixGrid"), nullptr);
  const float full_height = Child("##RoomMatrixGrid")->Size.y;
  Click("Room matrix options");
  Frame();
  Click("Room preview");
  Frame();
  Frame();
  ASSERT_NE(Child("##RoomMatrixGrid"), nullptr);
  EXPECT_LT(Child("##RoomMatrixGrid")->Size.y, full_height);
  const auto cell = Cell(0x50);
  ASSERT_TRUE(cell.has_value());
  auto* preview = Child("##RoomMatrixFixedPreview");
  ASSERT_NE(preview, nullptr);
  const ImVec2 preview_position = preview->Pos;
  const ImVec2 preview_size = preview->Size;
  auto& io = ImGui::GetIO();
  io.AddMousePosEvent((cell->bounds.min_x + cell->bounds.max_x) * 0.5f,
                      (cell->bounds.min_y + cell->bounds.max_y) * 0.5f);
  Frame();
  Frame();
  EXPECT_EQ(matrix_->preview_room_id(), 0x50);
  EXPECT_EQ(current_, 0x20);
  EXPECT_EQ(clicked_, -1);
  preview = Child("##RoomMatrixFixedPreview");
  ASSERT_NE(preview, nullptr);
  EXPECT_FLOAT_EQ(preview->Pos.x, preview_position.x);
  EXPECT_FLOAT_EQ(preview->Pos.y, preview_position.y);
  EXPECT_FLOAT_EQ(preview->Size.x, preview_size.x);
  EXPECT_FLOAT_EQ(preview->Size.y, preview_size.y);
  for (auto* window : context_->Windows)
    EXPECT_FALSE(window->Active && (window->Flags & ImGuiWindowFlags_Tooltip));
  io.AddMouseButtonEvent(0, true);
  Frame();
  io.AddMouseButtonEvent(0, false);
  Frame();
  EXPECT_EQ(clicked_, 0x50);
  io.AddMousePosEvent(-1000, -1000);
  Frame();
  EXPECT_EQ(matrix_->preview_room_id(), 0x50);
  current_ = 0x21;
  Frame();
  EXPECT_EQ(matrix_->preview_room_id(), current_);
  matrix_->InvalidatePreviewCache();
  EXPECT_EQ(matrix_->preview_room_id(), -1);
  Frame();
  EXPECT_EQ(matrix_->preview_room_id(), current_);
}

TEST_F(RoomMatrixFixedPreviewTest,
       ShortRegionScrollsUsableCellsAndReachesLastRoom) {
  const ImVec2 size(280, 240);
  Frame(size);
  Frame(size);
  auto* grid = Child("##RoomMatrixGrid");
  ASSERT_NE(grid, nullptr);
  EXPECT_GT(grid->ScrollMax.y, 0.0f);
  int count = 0;
  for (const auto& [path, cell] :
       gui::WidgetIdRegistry::Instance().GetAllWidgets()) {
    if (cell.label.find("Room 0x") == 0) {
      ++count;
      EXPECT_GE(cell.bounds.max_x - cell.bounds.min_x, 8.0f);
      EXPECT_GE(cell.bounds.max_y - cell.bounds.min_y, 8.0f);
    }
  }
  EXPECT_EQ(count, 296);
  auto* host = ImGui::FindWindowByName("FixedMatrixHost");
  ASSERT_NE(host, nullptr);
  EXPECT_EQ(host->ScrollMax.y, 0.0f);
  ImGui::SetScrollY(grid, grid->ScrollMax.y);
  Frame(size);
  Frame(size);
  const auto last = Cell(0x127);
  ASSERT_TRUE(last.has_value());
  EXPECT_TRUE(last->visible);
  EXPECT_GE(last->bounds.min_y, grid->InnerClipRect.Min.y);
  EXPECT_LE(last->bounds.max_y, grid->InnerClipRect.Max.y);
  auto& io = ImGui::GetIO();
  io.AddMousePosEvent((last->bounds.min_x + last->bounds.max_x) * 0.5f,
                      (last->bounds.min_y + last->bounds.max_y) * 0.5f);
  Frame(size);
  io.AddMouseButtonEvent(0, true);
  Frame(size);
  io.AddMouseButtonEvent(0, false);
  Frame(size);
  EXPECT_EQ(clicked_, 0x127);
  EXPECT_EQ(host->ScrollMax.y, 0.0f);
}

TEST(RoomMatrixPreviewIsolationTest,
     PrivateRenderingUsesResolvedEntranceAndPreservesLoadedAndPendingRooms) {
  gfx::Arena::Get().ClearTextureQueue();
  gfx::Arena::Get().Initialize(nullptr);
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(0x200000, 0)).ok());
  const auto pointer = [&rom](int address, int target) {
    const uint32_t snes = PcToSnes(target);
    for (int i = 0; i < 3; ++i)
      rom.mutable_data()[address + i] = (snes >> (8 * i)) & 0xFF;
  };
  pointer(zelda3::kRoomObjectPointer, 0x0F8000);
  for (int id = 0; id < zelda3::kNumberOfRooms; ++id)
    pointer(0x0F8000 + id * 3, 0x100000);
  ASSERT_TRUE(rom.WriteVector(0x100000, {0, 0, 0xFF, 0xFF, 0xFF, 0xFF, 0xF0,
                                         0xFF, 0xFF, 0xFF})
                  .ok());
  ASSERT_TRUE(
      rom.WriteWord(SnesToPc(zelda3::kRoomLayoutPointers.front()), 0xFFFF)
          .ok());
  zelda3::GameData data;
  data.graphics_buffer.assign(zelda3::kNumGfxSheets * 4096, 0);
  data.main_blockset_ids[1][0] = 9;
  data.main_blockset_ids[2][0] = 10;
  data.palette_groups.dungeon_main.AddPalette(gfx::SnesPalette(
      std::vector<gfx::SnesColor>(90, gfx::SnesColor(64, 96, 128))));
  data.palette_groups.hud.AddPalette(gfx::SnesPalette(
      std::vector<gfx::SnesColor>(32, gfx::SnesColor(0, 0, 0))));
  DungeonRoomStore rooms(&rom, &data);
  auto& loaded = rooms[0];
  loaded.SetLoaded(true);
  loaded.SetTileObjects({});
  loaded.SetRenderEntranceBlockset(1);
  loaded.PrepareForRender();
  const auto authored = CaptureDungeonRoomDocument(loaded);
  const auto revision = loaded.composite_source_revision();
  const auto dirty = loaded.CaptureSaveDirtySnapshot();
  auto& pending = rooms[1];
  pending.custom_collision().SetOverride(42, 0);
  pending.MarkCustomCollisionDirty();
  const auto pending_map = pending.custom_collision();
  const auto bytes = rom.vector();
  int current = 0;
  ImVector<int> active;
  RoomMatrixContent matrix(&current, &active, [](int) {}, nullptr, &rooms);
  matrix.SetPreviewEntranceBlocksetResolver([](int) { return uint8_t{2}; });
  auto* preview = RoomMatrixContentTestPeer::Preview(matrix, 0);
  ASSERT_NE(preview, nullptr);
  EXPECT_NE(preview, &loaded);
  EXPECT_EQ(preview->render_entrance_blockset(), 2);
  EXPECT_EQ(preview->blocks()[0], 10);
  EXPECT_EQ(loaded.render_entrance_blockset(), 1);
  EXPECT_EQ(loaded.blocks()[0], 9);
  EXPECT_TRUE(
      SameDungeonRoomDocument(CaptureDungeonRoomDocument(loaded), authored));
  EXPECT_EQ(loaded.composite_source_revision(), revision);
  EXPECT_EQ(loaded.CaptureSaveDirtySnapshot().header, dirty.header);
  EXPECT_EQ(loaded.CaptureSaveDirtySnapshot().object_stream,
            dirty.object_stream);
  loaded.SetTileObjects({zelda3::RoomObject(0x01, 5, 5, 3, 0)});
  const auto edited = CaptureDungeonRoomDocument(loaded);
  const auto edited_revision = loaded.composite_source_revision();
  preview = RoomMatrixContentTestPeer::Preview(matrix, 0);
  ASSERT_NE(preview, nullptr);
  ASSERT_EQ(preview->GetTileObjects().size(), 1);
  EXPECT_EQ(preview->GetTileObjects()[0].x_, 5);
  EXPECT_TRUE(
      SameDungeonRoomDocument(CaptureDungeonRoomDocument(loaded), edited));
  EXPECT_EQ(loaded.composite_source_revision(), edited_revision);
  EXPECT_TRUE(loaded.CaptureSaveDirtySnapshot().object_stream);
  // Rebinding GameData does not change the room ID or authored document, so a
  // cached private room must explicitly pick up the new source and pixels.
  auto replacement = std::make_unique<zelda3::GameData>();
  replacement->graphics_buffer.assign(zelda3::kNumGfxSheets * 4096, 3);
  replacement->main_blockset_ids[2][0] = 11;
  replacement->palette_groups.dungeon_main.AddPalette(gfx::SnesPalette(
      std::vector<gfx::SnesColor>(90, gfx::SnesColor(64, 96, 128))));
  replacement->palette_groups.hud.AddPalette(gfx::SnesPalette(
      std::vector<gfx::SnesColor>(32, gfx::SnesColor(0, 0, 0))));
  rooms.SetGameData(replacement.get());
  preview = RoomMatrixContentTestPeer::Preview(matrix, 0);
  ASSERT_NE(preview, nullptr);
  EXPECT_EQ(preview->game_data(), replacement.get());
  EXPECT_EQ(preview->blocks()[0], 11);
  EXPECT_EQ(preview->get_gfx_buffer()[0],
            3 + preview->BackgroundPaletteOffset(0));
  EXPECT_EQ(loaded.get_gfx_buffer()[0], 0);

  // Preview-only sheet edits are runtime state, deliberately absent from the
  // portable room document. Copy and later clear them without rendering source.
  loaded.SetGraphicsSheetOverrides({{11, std::vector<uint8_t>(4096, 7)}});
  const auto override_revision = loaded.composite_source_revision();
  preview = RoomMatrixContentTestPeer::Preview(matrix, 0);
  ASSERT_NE(preview, nullptr);
  EXPECT_EQ(preview->graphics_sheet_overrides(),
            loaded.graphics_sheet_overrides());
  EXPECT_EQ(preview->get_gfx_buffer()[0],
            7 + preview->BackgroundPaletteOffset(0));
  EXPECT_EQ(loaded.get_gfx_buffer()[0], 0);
  EXPECT_EQ(loaded.composite_source_revision(), override_revision);
  loaded.SetGraphicsSheetOverrides({});
  preview = RoomMatrixContentTestPeer::Preview(matrix, 0);
  ASSERT_NE(preview, nullptr);
  EXPECT_TRUE(preview->graphics_sheet_overrides().empty());
  EXPECT_EQ(preview->get_gfx_buffer()[0],
            3 + preview->BackgroundPaletteOffset(0));
  rooms.SetGameData(&data);
  preview = RoomMatrixContentTestPeer::Preview(matrix, 1);
  ASSERT_NE(preview, nullptr);
  EXPECT_EQ(preview->custom_collision(), pending_map);
  EXPECT_EQ(pending.custom_collision(), pending_map);
  EXPECT_TRUE(pending.custom_collision_dirty());
  EXPECT_FALSE(pending.IsLoaded());
  EXPECT_EQ(rooms.LoadedCount(), 1);
  EXPECT_EQ(rooms.GetIfMaterialized(2), nullptr);
  ASSERT_NE(RoomMatrixContentTestPeer::Preview(matrix, 2), nullptr);
  EXPECT_EQ(rooms.GetIfMaterialized(2), nullptr);
  EXPECT_EQ(current, 0);
  EXPECT_EQ(active.Size, 0);
  EXPECT_EQ(rom.vector(), bytes);
  gfx::Arena::Get().ClearTextureQueue();
}

TEST(RoomMatrixPreviewIsolationTest,
     UnopenedRoomReadsItsSpritesAndTakesProjectSettings) {
  gfx::Arena::Get().ClearTextureQueue();
  gfx::Arena::Get().Initialize(nullptr);
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(0x200000, 0)).ok());
  const auto pointer = [&rom](int address, int target) {
    const uint32_t snes = PcToSnes(target);
    for (int i = 0; i < 3; ++i)
      rom.mutable_data()[address + i] = (snes >> (8 * i)) & 0xFF;
  };
  pointer(zelda3::kRoomObjectPointer, 0x0F8000);
  for (int id = 0; id < zelda3::kNumberOfRooms; ++id)
    pointer(0x0F8000 + id * 3, 0x100000);
  ASSERT_TRUE(rom.WriteVector(0x100000, {0, 0, 0xFF, 0xFF, 0xFF, 0xFF, 0xF0,
                                         0xFF, 0xFF, 0xFF})
                  .ok());
  ASSERT_TRUE(
      rom.WriteWord(SnesToPc(zelda3::kRoomLayoutPointers.front()), 0xFFFF)
          .ok());
  // Every room holds two sprites: ids 0x10 and 0x11.
  ASSERT_TRUE(rom.WriteWord(zelda3::kRoomsSpritePointer, 0xD62E).ok());
  for (int id = 0; id < zelda3::kNumberOfRooms; ++id)
    ASSERT_TRUE(rom.WriteWord(0x4D62E + id * 2, 0xCE00).ok());
  ASSERT_TRUE(rom.WriteVector(0x4CE00, {0, 5, 7, 0x10, 6, 8, 0x11, 0xFF}).ok());
  zelda3::GameData data;
  data.graphics_buffer.assign(zelda3::kNumGfxSheets * 4096, 0);
  data.palette_groups.dungeon_main.AddPalette(gfx::SnesPalette(
      std::vector<gfx::SnesColor>(90, gfx::SnesColor(64, 96, 128))));
  data.palette_groups.hud.AddPalette(gfx::SnesPalette(
      std::vector<gfx::SnesColor>(32, gfx::SnesColor(0, 0, 0))));
  DungeonRoomStore rooms(&rom, &data);
  int current = 0;
  ImVector<int> active;
  RoomMatrixContent matrix(&current, &active, [](int) {}, nullptr, &rooms);
  zelda3::Room* prepared = nullptr;
  int calls = 0;
  matrix.SetPreviewRoomPreparer([&](zelda3::Room& room) {
    prepared = &room;
    ++calls;
  });
  auto* preview = RoomMatrixContentTestPeer::Preview(matrix, 2);
  ASSERT_NE(preview, nullptr);
  EXPECT_EQ(prepared, preview);
  ASSERT_EQ(preview->GetSprites().size(), 2);
  EXPECT_EQ(preview->GetSprites()[0].id(), 0x10);
  EXPECT_EQ(rooms.GetIfMaterialized(2), nullptr);
  // Project settings can change while the same room stays under the pointer.
  RoomMatrixContentTestPeer::Preview(matrix, 2);
  EXPECT_EQ(calls, 2);

  // Once a room's sprites are open, its unsaved list is the one that counts.
  auto& open = rooms[3];
  open.SetTileObjects({});
  open.SetLoaded(true);
  preview = RoomMatrixContentTestPeer::Preview(matrix, 3);
  ASSERT_NE(preview, nullptr);
  EXPECT_EQ(preview->GetSprites().size(), 2);
  EXPECT_FALSE(open.AreSpritesLoaded());
  open.LoadSprites();
  open.GetSprites().pop_back();
  preview = RoomMatrixContentTestPeer::Preview(matrix, 3);
  ASSERT_NE(preview, nullptr);
  EXPECT_EQ(preview->GetSprites().size(), 1);

  matrix.DetachRuntimeContext();
  matrix.SetRooms(&rooms);
  const int before = calls;
  RoomMatrixContentTestPeer::Preview(matrix, 2);
  EXPECT_EQ(calls, before);
  gfx::Arena::Get().ClearTextureQueue();
}

TEST(RoomMatrixPreviewIsolationTest,
     ResetSamePointerDocumentAndChangedRomRebuildPrivatePixels) {
  gfx::Arena::Get().ClearTextureQueue();
  gfx::Arena::Get().Initialize(nullptr);
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(0x200000, 0)).ok());
  const auto pointer = [&rom](int address, int target) {
    const uint32_t snes = PcToSnes(target);
    for (int i = 0; i < 3; ++i)
      rom.mutable_data()[address + i] = (snes >> (8 * i)) & 0xFF;
  };
  pointer(zelda3::kRoomObjectPointer, 0x0F8000);
  for (int id = 0; id < zelda3::kNumberOfRooms; ++id)
    pointer(0x0F8000 + id * 3, 0x100000);
  ASSERT_TRUE(rom.WriteVector(0x100000, {0, 0, 0xFF, 0xFF, 0xFF, 0xFF, 0xF0,
                                         0xFF, 0xFF, 0xFF})
                  .ok());
  ASSERT_TRUE(
      rom.WriteWord(SnesToPc(zelda3::kRoomLayoutPointers.front()), 0xFFFF)
          .ok());
  zelda3::GameData data;
  data.graphics_buffer.assign(zelda3::kNumGfxSheets * 4096, 1);
  std::fill_n(data.graphics_buffer.begin() + 11 * 4096, 4096, 3);
  std::fill_n(data.graphics_buffer.begin() + 12 * 4096, 4096, 5);
  data.room_blockset_ids[0][0] = 11;
  data.room_blockset_ids[1][0] = 12;
  data.palette_groups.dungeon_main.AddPalette(gfx::SnesPalette(
      std::vector<gfx::SnesColor>(90, gfx::SnesColor(64, 96, 128))));
  data.palette_groups.hud.AddPalette(gfx::SnesPalette(
      std::vector<gfx::SnesColor>(32, gfx::SnesColor(0, 0, 0))));
  DungeonRoomStore rooms(&rom, &data);
  auto& loaded = rooms[0];
  loaded.SetLoaded(true);
  loaded.SetTileObjects({});
  const auto document = CaptureDungeonRoomDocument(loaded);
  int current = 0;
  ImVector<int> active;
  RoomMatrixContent matrix(&current, &active, [](int) {}, nullptr, &rooms);
  matrix.SetPreviewEntranceBlocksetResolver([](int) { return uint8_t{0}; });
  auto* preview = RoomMatrixContentTestPeer::Preview(matrix, 0);
  ASSERT_NE(preview, nullptr);
  EXPECT_EQ(preview->get_gfx_buffer()[0],
            1 + preview->BackgroundPaletteOffset(0));
  ASSERT_TRUE(RoomMatrixContentTestPeer::HasCachedDocument(matrix));
  ASSERT_TRUE(RoomMatrixContentTestPeer::HasComposite(matrix));

  // Model a completed in-place reload: same ROM/store/GameData/Room addresses
  // and authored fields, with newly decoded graphics bytes.
  auto* original_room = &loaded;
  rooms[0] = zelda3::Room(0, &rom, &data);
  rooms[0].SetLoaded(true);
  rooms[0].SetTileObjects({});
  ASSERT_EQ(&rooms[0], original_room);
  ASSERT_TRUE(
      SameDungeonRoomDocument(CaptureDungeonRoomDocument(rooms[0]), document));
  std::fill_n(data.graphics_buffer.begin(), 4096, 6);
  matrix.InvalidatePreviewCache();
  EXPECT_FALSE(RoomMatrixContentTestPeer::HasCachedRoom(matrix));
  EXPECT_FALSE(RoomMatrixContentTestPeer::HasCachedDocument(matrix));
  EXPECT_FALSE(RoomMatrixContentTestPeer::HasComposite(matrix));
  EXPECT_EQ(matrix.preview_room_id(), -1);
  preview = RoomMatrixContentTestPeer::Preview(matrix, 0);
  ASSERT_NE(preview, nullptr);
  EXPECT_EQ(preview->get_gfx_buffer()[0],
            6 + preview->BackgroundPaletteOffset(0));

  // An unopened room has no shared document to change. A replacement ROM
  // still must invalidate its cached header and resulting room graphics.
  ASSERT_EQ(rooms.GetIfMaterialized(2), nullptr);
  preview = RoomMatrixContentTestPeer::Preview(matrix, 2);
  ASSERT_NE(preview, nullptr);
  EXPECT_EQ(preview->blockset(), 0);
  EXPECT_EQ(preview->get_gfx_buffer()[3 * 4096],
            3 + preview->BackgroundPaletteOffset(3));
  Rom replacement;
  ASSERT_TRUE(replacement.LoadFromData(rom.vector()).ok());
  // With this fixture's zero header table/bank, room 2's header is at PC 0.
  ASSERT_TRUE(replacement.WriteByte(2, 1).ok());
  rooms.SetRom(&replacement);
  preview = RoomMatrixContentTestPeer::Preview(matrix, 2);
  ASSERT_NE(preview, nullptr);
  EXPECT_EQ(preview->rom(), &replacement);
  EXPECT_EQ(preview->blockset(), 1);
  EXPECT_EQ(preview->get_gfx_buffer()[3 * 4096],
            5 + preview->BackgroundPaletteOffset(3));
  EXPECT_EQ(rooms.GetIfMaterialized(2), nullptr);
  matrix.SetRooms(nullptr);
  EXPECT_FALSE(RoomMatrixContentTestPeer::HasCachedRoom(matrix));
  EXPECT_FALSE(RoomMatrixContentTestPeer::HasCachedDocument(matrix));
  EXPECT_FALSE(RoomMatrixContentTestPeer::HasComposite(matrix));
  rooms.SetRom(&rom);
  gfx::Arena::Get().ClearTextureQueue();
}

TEST_F(RoomMatrixFixedPreviewTest,
       ContinuousGridOpensV1RoomsAndLegacyRomRestoresOriginalRange) {
  std::vector<uint8_t> legacy_bytes(0x200000, 0);
  Rom legacy_rom;
  ASSERT_TRUE(legacy_rom.LoadFromData(legacy_bytes).ok());

  DungeonRoomStore store(&legacy_rom, nullptr);
  EXPECT_EQ(store.size(), 296u);
  EXPECT_NE(store.TryEnsureRoom(0x127), nullptr);
  EXPECT_EQ(store.TryEnsureRoom(0x128), nullptr);

  std::vector<uint8_t> expanded_bytes(0x200000, 0);
  yaze::test::InstallExpandedEntranceLoader(expanded_bytes);
  yaze::test::InstallExpandedRoomMetadata(expanded_bytes, 320, 0x0009EABC,
                                          0x000FFEA0, 255);
  Rom expanded_rom;
  ASSERT_TRUE(expanded_rom.LoadFromData(expanded_bytes).ok());

  store.SetRom(&expanded_rom);
  EXPECT_EQ(store.size(), 320u);
  EXPECT_NE(store.TryEnsureRoom(0x128), nullptr);
  EXPECT_NE(store.TryEnsureRoom(0x13F), nullptr);
  EXPECT_EQ(store.TryEnsureRoom(0x140), nullptr);

  matrix_->SetRooms(&store);
  Frame();
  Frame();
  ASSERT_TRUE(Cell(0x127));
  EXPECT_EQ(context_->TabBars.GetAliveCount(), 0);
  EXPECT_EQ(Cell(0x127)->bounds.min_y, Cell(0x128)->bounds.min_y);
  ASSERT_TRUE(Cell(0x128));
  auto last = Cell(0x13F);
  ASSERT_TRUE(last);
  auto& io = ImGui::GetIO();
  io.AddMousePosEvent((last->bounds.max_x + last->bounds.min_x) / 2,
                      (last->bounds.max_y + last->bounds.min_y) / 2);
  io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
  Frame();
  io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
  Frame();
  EXPECT_EQ(clicked_, 0x13F);
  matrix_->SetRooms(nullptr);
  store.SetRom(&legacy_rom);
  EXPECT_EQ(store.size(), 296u);
  EXPECT_EQ(store.TryEnsureRoom(0x128), nullptr);
}

void InstallSplitRoomFixture(std::vector<uint8_t>& bytes) {
  constexpr size_t meta = zelda3::kExpandedRoomMetadataPc;
  const uint8_t descriptor[] = {'O',  'O',  'S',  'R', 2,    0,    0x50, 1,
                                0xBC, 0xEA, 9,    0,   0xA0, 0xFE, 15,   0,
                                0xFF, 0,    0x40, 1,   0,    0xFE, 0x22, 0,
                                0,    0xEC, 9,    0,   0xF0, 0xFE, 15,   0};
  std::copy(std::begin(descriptor), std::end(descriptor), bytes.begin() + meta);
}

TEST_F(RoomMatrixFixedPreviewTest,
       SplitMatrixListsAll40SlotsWithoutOpeningGenericRooms) {
  std::vector<uint8_t> bytes(0x200000, 0);
  InstallSplitRoomFixture(bytes);
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(bytes).ok());
  DungeonRoomStore store(&rom);
  matrix_->SetRooms(&store);
  Frame();
  Frame();
  ASSERT_TRUE(Cell(0x000));
  ASSERT_TRUE(Cell(0x127));
  ASSERT_NO_FATAL_FAILURE(Click("Room 0x056"));
  EXPECT_EQ(clicked_, 0x056);
  EXPECT_EQ(context_->TabBars.GetAliveCount(), 0);
  std::vector<int> ids;
  for (const auto& [_, widget] :
       gui::WidgetIdRegistry::Instance().GetAllWidgets()) {
    unsigned id = 0;
    if (sscanf(widget.label.c_str(), "Inspect room 0x%X", &id) == 1)
      ids.push_back(id);
  }
  std::sort(ids.begin(), ids.end());
  ASSERT_EQ(ids.size(), 40u);
  for (int i = 0; i < 40; ++i)
    EXPECT_EQ(ids[i], 0x128 + i);
  store.ForEachMaterialized([](int id, const auto&) { ADD_FAILURE() << id; });
  matrix_->SetRooms(nullptr);
}

TEST(Oosr2MatrixInspectionTest, ChecksDescriptorAndBothPointerBlocks) {
  using View = zelda3::Oosr2RoomInspection;
  std::vector<uint8_t> bytes(0x200000, 0);
  constexpr size_t meta = zelda3::kExpandedRoomMetadataPc;
  InstallSplitRoomFixture(bytes);
  auto view = View::Open(bytes);
  ASSERT_TRUE(view.ok());
  EXPECT_FALSE(view->Read(0x127).ok());
  EXPECT_FALSE(view->Read(0x150).ok());
  auto blank = view->Read(0x129);
  ASSERT_TRUE(blank.ok());
  EXPECT_FALSE(blank->staged);
  auto write = [&](size_t slot, uint32_t value, int width) {
    for (int index = 0; index < width; ++index)
      bytes[slot + index] = static_cast<uint8_t>(value >> (index * 8));
  };
  for (const int id : {0x128, 0x13F, 0x140, 0x14F}) {
    const bool high = id >= 0x140;
    const int i = high ? id - 0x140 : id;
    const int j = high ? i : id - 0x128;
    write((high ? 0x117E00 : 0x110000) + i * 2, 0xB650, 2);
    write((high ? 0x117E20 : 0x0F8000) + i * 3, 0xA7F000, 3);
    write((high ? 0x117E50 : 0x0F83C0) + i * 3, 0xA7F006, 3);
    write((high ? 0x04EC00 : 0x04EABC) + j * 2, 0xEAEC, 2);
    write((high ? 0x07FEF0 : 0x07FEA0) + j * 2, id, 2);
    std::fill_n(bytes.begin() + 0x13F002, 6, 0xFF);
    auto room = view->Read(id);
    ASSERT_TRUE(room.ok()) << room.status();
    EXPECT_TRUE(room->staged);
    EXPECT_TRUE(room->empty_objects);
    EXPECT_EQ(room->message, id);
    EXPECT_EQ(room->doors, 0xA7F006u);
    EXPECT_EQ(room->sprites, 0x09EAECu);
  }
  bytes[0x117E20 + 2] = 0x7E;
  EXPECT_FALSE(view->Read(0x140).ok());
  EXPECT_FALSE(View::Open(std::span(bytes).first(0x117E7F)).ok());
  bytes[meta + 0x1C] ^= 1;
  EXPECT_FALSE(View::Open(bytes).ok());
}

constexpr int kSplitEditRoom = 0x140;
constexpr uint32_t kSharedObjectPc = 0x13F100;
constexpr uint32_t kSharedObjectAddress = 0xA7F100;
constexpr std::array<int, 11> kSharedObjectAliases = {
    0x000, 0x004, 0x012, 0x127, 0x128, 0x12B,
    0x131, 0x13F, 0x141, 0x147, 0x14F};
// One object on each layer and one door. The runtime door pointer skips $FFF0.
constexpr std::array<uint8_t, 21> kSharedObjectStream = {
    0x21, 0x04,                    // Header
    0x04, 0x08, 0x07, 0xFF, 0xFF,  // Primary objects
    0x0C, 0x10, 0x09, 0xFF, 0xFF,  // BG2 overlay
    0x14, 0x18, 0x0A, 0xF0, 0xFF,  // BG1 overlay and door marker
    0x10, 0x00, 0xFF, 0xFF,        // Doors
};
constexpr uint32_t kSharedDoorOffset = 17;

void WriteSplitFixturePointer(std::vector<uint8_t>& bytes, uint32_t slot,
                              uint32_t value, int width) {
  for (int index = 0; index < width; ++index)
    bytes[slot + index] = static_cast<uint8_t>(value >> (index * 8));
}

std::vector<uint8_t> SplitRoomAuthoringFixture() {
  using View = zelda3::Oosr2RoomInspection;
  std::vector<uint8_t> bytes(0x200000, 0);
  InstallSplitRoomFixture(bytes);
  constexpr uint8_t header_load[] = {0xBF, 0x00, 0x80, 0x22};
  constexpr uint8_t object_load[] = {0xBF, 0x00, 0x80, 0x1F};
  constexpr uint8_t door_load[] = {0xBF, 0xC0, 0x83, 0x1F};
  std::copy(std::begin(header_load), std::end(header_load),
            bytes.begin() + 0xB5DC);
  bytes[0xB5E7] = 0x22;
  std::copy(std::begin(object_load), std::end(object_load),
            bytes.begin() + 0x874B);
  std::copy(std::begin(door_load), std::end(door_load), bytes.begin() + 0xB6CB);
  std::copy(kSharedObjectStream.begin(), kSharedObjectStream.end(),
            bytes.begin() + kSharedObjectPc);
  const auto stage = [&](int room) {
    WriteSplitFixturePointer(bytes, View::ObjectSlot(room),
                             kSharedObjectAddress, 3);
    WriteSplitFixturePointer(bytes, View::DoorSlot(room),
                             kSharedObjectAddress + kSharedDoorOffset, 3);
    if (room < 0x128)
      return;
    WriteSplitFixturePointer(bytes, View::HeaderSlot(room), 0xB650, 2);
    const bool high = room >= 0x140;
    WriteSplitFixturePointer(
        bytes,
        (high ? 0x04EC00 : 0x04EABC) + 2 * (room - (high ? 0x140 : 0x128)),
        0xEAEC, 2);
  };
  for (const int room : kSharedObjectAliases)
    stage(room);
  stage(kSplitEditRoom);
  return bytes;
}

TEST_F(RoomMatrixFixedPreviewTest,
       SplitMatrixPlacesPrivateObjectAndUndoRedoRestoresExactBytes) {
  using View = zelda3::Oosr2RoomInspection;
  auto& save_objects = core::FeatureFlags::get().dungeon.kSaveObjects;
  const bool previous_save_objects = save_objects;
  absl::Cleanup restore_flag = [&] {
    save_objects = previous_save_objects;
  };
  save_objects = true;
  const auto original = SplitRoomAuthoringFixture();
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(original).ok());
  DungeonEditorV2 editor(&rom);
  DungeonRoomStore store(&rom);
  matrix_->SetRooms(&store);
  absl::Cleanup detach_store = [&] {
    matrix_->SetRooms(nullptr);
  };
  auto edit = absl::UnknownError("Room Matrix callback was not called");
  matrix_->SetExpandedObjectCallback(
      [&](int room, zelda3::SplitRoomObjectPlacement placement) {
        EXPECT_EQ(room, kSplitEditRoom);
        edit = editor.PlaceExpandedRoomObject(room, placement);
        return edit;
      });

  Frame();
  Frame();
  EXPECT_EQ(context_->TabBars.GetAliveCount(), 0);
  ASSERT_NO_FATAL_FAILURE(Click("Room 0x140", ImGuiMouseButton_Right));
  EXPECT_EQ(clicked_, -1);
  EXPECT_EQ(rom.vector(), original);
  Frame();
  Frame();
  ASSERT_NO_FATAL_FAILURE(Click("Add expanded room object"));
  ASSERT_TRUE(edit.ok()) << edit;

  const uint32_t new_pc = kSharedObjectPc + kSharedObjectStream.size();
  const uint32_t new_address =
      kSharedObjectAddress + kSharedObjectStream.size();
  auto expected = original;
  auto dest = expected.begin() + new_pc;
  dest = std::copy_n(kSharedObjectStream.begin(), 5, dest);
  // The matrix defaults to object $C8 at (16, 16), size zero.
  constexpr uint8_t object_bytes[] = {0x40, 0x40, 0xC8};
  dest = std::copy(std::begin(object_bytes), std::end(object_bytes), dest);
  std::copy(kSharedObjectStream.begin() + 5, kSharedObjectStream.end(), dest);
  WriteSplitFixturePointer(expected, View::ObjectSlot(kSplitEditRoom),
                           new_address, 3);
  WriteSplitFixturePointer(expected, View::DoorSlot(kSplitEditRoom),
                           new_address + kSharedDoorOffset + 3, 3);
  EXPECT_EQ(rom.vector(), expected);

  auto view = View::Open(rom.vector());
  ASSERT_TRUE(view.ok()) << view.status();
  auto room = view->Read(kSplitEditRoom);
  ASSERT_TRUE(room.ok()) << room.status();
  EXPECT_EQ(room->objects, new_address);
  EXPECT_EQ(room->doors, new_address + kSharedDoorOffset + 3);
  const auto object = zelda3::RoomObject::DecodeObjectFromBytes(
      rom.vector()[new_pc + 5], rom.vector()[new_pc + 6],
      rom.vector()[new_pc + 7], 0);
  EXPECT_EQ(object.id_, 0xC8);
  EXPECT_EQ(object.x_, 16);
  EXPECT_EQ(object.y_, 16);
  EXPECT_EQ(object.size_, 0);
  store.ForEachMaterialized([](int id, const auto&) { ADD_FAILURE() << id; });

  ASSERT_TRUE(editor.Undo().ok());
  EXPECT_EQ(rom.vector(), original);
  ASSERT_TRUE(editor.Redo().ok());
  EXPECT_EQ(rom.vector(), expected);
}

TEST(Oosr2MatrixInspectionTest, CompiledSplitTableRomOpensMatrixOnly) {
  // Asar replaces the staged `LDA $228000,X` header load with a JSL
  // dispatcher. The room canvas cannot address that output.
  auto data = SplitRoomAuthoringFixture();
  constexpr uint8_t header_jsl[] = {0x22, 0x79, 0xA8, 0x6C};
  std::copy(std::begin(header_jsl), std::end(header_jsl),
            data.begin() + 0xB5DC);
  ASSERT_TRUE(zelda3::IsCompiledSplitTableRom(data));
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(data).ok());
  DungeonEditorV2 editor(&rom);
  ASSERT_TRUE(editor.Load().ok());
  ASSERT_TRUE(editor.RefreshRomBackedState().ok());
  EXPECT_EQ(rom.vector(), data);
  rom.mutable_vector()[zelda3::kExpandedRoomMetadataPc + 0x14] ^= 1;
  EXPECT_FALSE(editor.Load().ok());
  EXPECT_FALSE(editor.RefreshRomBackedState().ok());
}

TEST(Oosr2MatrixInspectionTest, StagedAuthoringRomClearsSplitUndoOnReload) {
  auto data = SplitRoomAuthoringFixture();
  ASSERT_FALSE(zelda3::IsCompiledSplitTableRom(data));
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(data).ok());
  DungeonEditorV2 editor(&rom);
  ASSERT_TRUE(
      editor.PlaceExpandedRoomObject(kSplitEditRoom, {0xC8, 16, 16, 0}).ok());
  ASSERT_TRUE(editor.CanUndo());
  ASSERT_TRUE(rom.LoadFromData(data).ok());
  // The split-table history is cleared before the room models reload. This
  // synthetic image has no entrance tables, so the later reload may fail.
  (void)editor.RefreshRomBackedState();
  EXPECT_FALSE(editor.CanUndo());
  EXPECT_EQ(rom.vector(), data);
  rom.mutable_vector()[zelda3::kExpandedRoomMetadataPc + 0x14] ^= 1;
  EXPECT_FALSE(editor.Load().ok());
  EXPECT_FALSE(editor.RefreshRomBackedState().ok());
}

TEST(Oosr2MatrixInspectionTest, RefusesUnsafePlacementWithoutWriting) {
  using View = zelda3::Oosr2RoomInspection;
  constexpr zelda3::SplitRoomObjectPlacement placement{0xC8, 16, 16, 0};
  const auto original = SplitRoomAuthoringFixture();
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(original).ok());
  EXPECT_FALSE(
      zelda3::PlanSplitRoomObjectPlacement(rom, 0x127, placement).ok());
  EXPECT_FALSE(
      zelda3::PlanSplitRoomObjectPlacement(rom, 0x142, placement).ok());
  EXPECT_FALSE(zelda3::PlanSplitRoomObjectPlacement(rom, kSplitEditRoom,
                                                    {0xC8, 63, 16, 0})
                   .ok());
  EXPECT_EQ(rom.vector(), original);
  auto patch =
      zelda3::PlanSplitRoomObjectPlacement(rom, kSplitEditRoom, placement);
  ASSERT_TRUE(patch.ok()) << patch.status();

  auto bytes = original;
  bytes[0x100000] = 0x42;
  ASSERT_TRUE(rom.LoadFromData(bytes).ok());
  EXPECT_FALSE(patch->Apply(rom).ok());
  EXPECT_EQ(rom.vector(), bytes);

  bytes = original;
  bytes[0x874B] = 0x22;  // Assembled object-loader JSL.
  ASSERT_TRUE(rom.LoadFromData(bytes).ok());
  EXPECT_FALSE(
      zelda3::PlanSplitRoomObjectPlacement(rom, kSplitEditRoom, placement)
          .ok());
  EXPECT_EQ(rom.vector(), bytes);

  bytes = original;
  WriteSplitFixturePointer(bytes, View::DoorSlot(kSplitEditRoom),
                           kSharedObjectAddress + kSharedDoorOffset + 2, 3);
  ASSERT_TRUE(rom.LoadFromData(bytes).ok());
  EXPECT_FALSE(
      zelda3::PlanSplitRoomObjectPlacement(rom, kSplitEditRoom, placement)
          .ok());
  EXPECT_EQ(rom.vector(), bytes);

  bytes = original;
  bytes[kSharedObjectPc + kSharedObjectStream.size()] = 0x42;
  ASSERT_TRUE(rom.LoadFromData(bytes).ok());
  EXPECT_FALSE(
      zelda3::PlanSplitRoomObjectPlacement(rom, kSplitEditRoom, placement)
          .ok());
  EXPECT_EQ(rom.vector(), bytes);
}

constexpr int kSplitCreateRoom = 0x13F;
constexpr uint32_t kSplitCreateHeaderPc = 0x113680;
constexpr uint32_t kPlaceholderObjectAddress = 0x1F8780;
constexpr uint32_t kPlaceholderSpriteAddress = 0x09EAEC;
constexpr uint32_t kPlaceholderChestAddress = 0x01E96E;
constexpr uint32_t kSplitCreatePotSlot = 0x00DDE7;
constexpr uint32_t kSplitCreateMessageSlot = 0x07FECE;
constexpr std::array<uint8_t, 10> kPlaceholderObjectStream = {
    0, 0, 0xFF, 0xFF, 0xFF, 0xFF, 0xF0, 0xFF, 0xFF, 0xFF};

std::vector<uint8_t> SplitRoomCreationFixture() {
  using View = zelda3::Oosr2RoomInspection;
  auto bytes = SplitRoomAuthoringFixture();
  WriteSplitFixturePointer(bytes, View::HeaderSlot(kSplitCreateRoom), 0, 2);
  WriteSplitFixturePointer(bytes, View::ObjectSlot(kSplitCreateRoom),
                           kPlaceholderObjectAddress, 3);
  WriteSplitFixturePointer(bytes, View::DoorSlot(kSplitCreateRoom),
                           kPlaceholderObjectAddress + 8, 3);
  std::copy(kPlaceholderObjectStream.begin(), kPlaceholderObjectStream.end(),
            bytes.begin() + SnesToPc(kPlaceholderObjectAddress));
  bytes[SnesToPc(kPlaceholderSpriteAddress) + 1] = 0xFF;
  WriteSplitFixturePointer(bytes, kSplitCreatePotSlot, 0xFFFE, 2);
  WriteSplitFixturePointer(bytes, zelda3::kChestsDataPointer1,
                           kPlaceholderChestAddress, 3);
  WriteSplitFixturePointer(bytes, zelda3::kChestsLengthPointer, 3, 2);
  WriteSplitFixturePointer(bytes, SnesToPc(kPlaceholderChestAddress), 0x003F,
                           2);
  return bytes;
}

TEST_F(RoomMatrixFixedPreviewTest,
       SplitMatrixCreatesRoomAndUndoRestoresPlaceholder) {
  using View = zelda3::Oosr2RoomInspection;
  auto& flags = core::FeatureFlags::get().dungeon;
  const auto previous_flags = flags;
  absl::Cleanup restore_flags = [&] {
    flags = previous_flags;
  };
  flags.kSaveRoomHeaders = flags.kSaveObjects = true;
  const auto original = SplitRoomCreationFixture();
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(original).ok());
  DungeonEditorV2 editor(&rom);
  DungeonRoomStore store(&rom);
  matrix_->SetRooms(&store);
  absl::Cleanup detach_store = [&] {
    matrix_->SetRooms(nullptr);
  };
  auto creation =
      absl::UnknownError("Room Matrix creation callback was not called");
  matrix_->SetExpandedCreationCallback([&](int room) {
    EXPECT_EQ(room, kSplitCreateRoom);
    creation = editor.CreateExpandedRoom(room);
    return creation;
  });
  matrix_->SetExpandedObjectCallback([&](int room, auto placement) {
    return editor.PlaceExpandedRoomObject(room, placement);
  });
  auto before = View::Open(rom.vector());
  ASSERT_TRUE(before.ok()) << before.status();
  auto blank = before->Read(kSplitCreateRoom);
  ASSERT_TRUE(blank.ok()) << blank.status();
  EXPECT_FALSE(blank->staged);

  Frame();
  Frame();
  EXPECT_EQ(context_->TabBars.GetAliveCount(), 0);
  ASSERT_NO_FATAL_FAILURE(Click("Inspect room 0x13F"));
  EXPECT_EQ(clicked_, -1);
  EXPECT_EQ(rom.vector(), original);
  Frame();
  Frame();
  ASSERT_NO_FATAL_FAILURE(Click("Create expanded room"));
  ASSERT_TRUE(creation.ok()) << creation;

  auto after = View::Open(rom.vector());
  ASSERT_TRUE(after.ok()) << after.status();
  auto room = after->Read(kSplitCreateRoom);
  ASSERT_TRUE(room.ok()) << room.status();
  EXPECT_TRUE(room->staged);
  EXPECT_EQ(room->sprites, kPlaceholderSpriteAddress);
  EXPECT_EQ(room->message, 0);
  const uint32_t new_pc = kSharedObjectPc + kSharedObjectStream.size();
  const uint32_t new_address =
      kSharedObjectAddress + kSharedObjectStream.size();
  EXPECT_EQ(room->objects, new_address);
  EXPECT_EQ(room->doors, new_address + 6);
  EXPECT_EQ(room->palette, 9);
  EXPECT_EQ(room->blockset, 1);
  EXPECT_EQ(room->spriteset, 0x11);
  EXPECT_TRUE(room->empty_objects);

  auto expected = original;
  constexpr uint8_t header[14] = {0, 9, 1, 0x11};
  constexpr uint8_t objects[] = {0, 0x1C, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
  std::copy(std::begin(header), std::end(header),
            expected.begin() + kSplitCreateHeaderPc);
  std::copy(std::begin(objects), std::end(objects), expected.begin() + new_pc);
  WriteSplitFixturePointer(expected, View::HeaderSlot(kSplitCreateRoom), 0xB680,
                           2);
  WriteSplitFixturePointer(expected, View::ObjectSlot(kSplitCreateRoom),
                           new_address, 3);
  WriteSplitFixturePointer(expected, View::DoorSlot(kSplitCreateRoom),
                           new_address + 6, 3);
  EXPECT_EQ(rom.vector(), expected);
  Frame();
  EXPECT_FALSE(Widget("Create expanded room").has_value());
  EXPECT_TRUE(Widget("Add expanded room object").has_value());
  store.ForEachMaterialized([](int id, const auto&) { ADD_FAILURE() << id; });

  EXPECT_FALSE(editor.CreateExpandedRoom(kSplitCreateRoom).ok());
  EXPECT_EQ(rom.vector(), expected);
  ASSERT_TRUE(editor.Undo().ok());
  EXPECT_EQ(rom.vector(), original);
  Frame();
  EXPECT_TRUE(Widget("Create expanded room").has_value());
  ASSERT_TRUE(editor.Redo().ok());
  EXPECT_EQ(rom.vector(), expected);
}

TEST(Oosr2MatrixInspectionTest, RefusesCreationOverHiddenRoomData) {
  using View = zelda3::Oosr2RoomInspection;
  auto& flags = core::FeatureFlags::get().dungeon;
  const auto previous_flags = flags;
  absl::Cleanup restore_flags = [&] {
    flags = previous_flags;
  };
  flags.kSaveRoomHeaders = flags.kSaveObjects = true;
  const auto original = SplitRoomCreationFixture();
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(original).ok());
  DungeonEditorV2 editor(&rom);
  EXPECT_FALSE(editor.CreateExpandedRoom(0x142).ok());
  EXPECT_FALSE(editor.CanUndo());
  EXPECT_EQ(rom.vector(), original);

  // Each mutation independently disqualifies the same otherwise vacant slot.
  const std::pair<uint32_t, uint8_t> cases[] = {
      {0x874B, 0x22},  // Assembled loader
      {View::HeaderSlot(kSplitCreateRoom) + 1, 0xB6},
      {View::ObjectSlot(kSplitCreateRoom), 0x81},
      {static_cast<uint32_t>(SnesToPc(kPlaceholderObjectAddress)), 1},
      {View::DoorSlot(kSplitCreateRoom), 0x89},
      {static_cast<uint32_t>(SnesToPc(kPlaceholderSpriteAddress)), 1},
      {kSplitCreateMessageSlot, 1},
      {kSplitCreatePotSlot, 0xFD},
      {zelda3::kChestsLengthPointer, 2},
      {static_cast<uint32_t>(SnesToPc(kPlaceholderChestAddress) + 1), 1},
  };
  for (const auto& [pc, value] : cases) {
    SCOPED_TRACE(pc);
    auto bytes = original;
    bytes[pc] = value;
    ASSERT_TRUE(rom.LoadFromData(bytes).ok());
    EXPECT_FALSE(editor.CreateExpandedRoom(kSplitCreateRoom).ok());
    EXPECT_FALSE(editor.CanUndo());
    EXPECT_EQ(rom.vector(), bytes);
  }
}

}  // namespace
}  // namespace yaze::editor
