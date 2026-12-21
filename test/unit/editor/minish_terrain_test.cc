#include "app/editor/overworld/minish_terrain.h"

#include <gtest/gtest.h>
#include "absl/cleanup/cleanup.h"
#include "app/editor/overworld/minish_canvas_controls.h"
#include "imgui/imgui_internal.h"
#include "rom/snes.h"
#include "unique_temp_path.h"

namespace yaze::editor {
namespace {

using Tier = project::ProjectCapabilityTier;

TEST(MinishTerrainTest, AutomaticNewProtectsSavedHiddenAndRestorableTiles) {
  MinishTerrain doc;
  MinishTerrain::Page p;
  p.tiles.fill(0x43);
  p.look.dark = true;
  doc.Create(p);
  doc.Select(1);
  p.tiles.fill(0x47);
  doc.Create(p);
  const auto encoded = doc.Serialize();
  std::unordered_set<int> saved{0xC0};
  EXPECT_FALSE(MinishTerrain::AddProjectTile16References("M1bad", saved).ok());
  EXPECT_EQ(saved, (std::unordered_set<int>{0xC0}));
  ASSERT_TRUE(MinishTerrain::AddProjectTile16References(encoded, saved).ok());
  EXPECT_EQ(saved, (std::unordered_set<int>{0x43, 0x47, 0xC0}));
  ASSERT_TRUE(doc.Load(encoded).ok());
  doc.Select(1);
  const auto ids = [&]() {
    std::unordered_set<int> found;
    doc.AddTile16References(found);
    return found;
  };
  doc.Paint(0, 0, {1, 1, {0x55}});
  doc.Finish();
  doc.Paint(0, 0, {1, 1, {0x56}});
  EXPECT_EQ(ids(), (std::unordered_set<int>{0x43, 0x47, 0x55, 0x56}));
  doc.Finish();
  ASSERT_TRUE(doc.Undo().ok());
  EXPECT_TRUE(ids().contains(0x56));
  ASSERT_TRUE(doc.Redo().ok());
  EXPECT_TRUE(ids().contains(0x55));
  ASSERT_TRUE(doc.Undo().ok());
  doc.Paint(0, 0, {1, 1, {0x57}});
  doc.Finish();
  EXPECT_FALSE(doc.CanRedo());
  EXPECT_EQ(ids(), (std::unordered_set<int>{0x43, 0x47, 0x55, 0x57}));
  ASSERT_TRUE(doc.Load(encoded).ok());
  EXPECT_EQ(ids(), (std::unordered_set<int>{0x43, 0x47}));
}

TEST(MinishTerrainTest, OverlayDraftSharesOnlyCompletePointerPairs) {
  std::vector<uint8_t> bytes(0x300000);
  constexpr int base = 0x2ee000;
  const uint8_t header[] = {
      'O', 'O', 'S', 'V',  1,    0, 16, 0,    0x90, 0, 8,   0,    3,    0,
      'Y', 'A', 32,  0xe0, 0x5d, 0, 80, 0xe0, 0x5d, 0, 128, 0xe0, 0x5d, 0};
  std::copy(std::begin(header), std::end(header), bytes.begin() + base);
  for (int i : {1, 7, 13, 14}) {
    for (int offset : {32, 80}) {
      auto pc = base + offset + 3 * i;
      bytes[pc] = offset == 80 && (i == 7 || i == 13) ? 4 : 0;
      bytes[pc + 1] = 0xe1;
      bytes[pc + 2] = 0x5d;
    }
    bytes[base + 128 + 8 * i + 7] = 1;
  }
  for (int offset : {256, 260}) {
    bytes[base + offset] = 0xe4;
    bytes[base + offset + 1] = bytes[base + offset + 3] = 0xff;
  }
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(bytes).ok());
  std::array<gfx::Tile32, 1> defs = {gfx::Tile32(1, 2, 3, 4)};
  MinishTerrain bg;
  ASSERT_TRUE(bg.LoadOverlays(rom, defs, "").ok());
  EXPECT_EQ(bg.Canonical(14), 1);
  EXPECT_EQ(bg.Canonical(13), 7);
  const minish::OverlayBoard board(bg);
  ASSERT_EQ(board.count, 2);
  EXPECT_EQ(board.slots[0], 1);
  EXPECT_EQ(board.slots[1], 7);
  EXPECT_EQ(minish::OverlayLabel(bg, 1), "$91 / $9E");
  EXPECT_EQ(minish::OverlayLabel(bg, 7), "$97 / $9D");
  const ImVec2 pan(-77, 21);
  for (const float zoom : {0.25f, 0.5f, 1.f, 2.f}) {
    const auto start = board.Origin(0, pan, zoom);
    const auto next = board.Origin(1, pan, zoom);
    EXPECT_EQ(board.At(start, pan, zoom), 1);
    EXPECT_EQ(board.At(ImVec2(start.x + 512 * zoom, start.y), pan, zoom), 7);
    EXPECT_EQ(board.At(next, pan, zoom), 7);
    EXPECT_EQ(board.At(ImVec2(next.x, next.y + 512 * zoom), pan, zoom), -1);
  }
  const auto fit = board.Size(board.Fit(ImVec2(330, 290)));
  EXPECT_LE(fit.x, 330.01f);
  EXPECT_LE(fit.y, 290.01f);
  EXPECT_FALSE(bg.ReadOverlayTile(-1, 0).ok());
  EXPECT_FALSE(bg.ReadOverlayTile(64, 0).ok());
  EXPECT_FALSE(bg.ReadOverlayTile(0, 32).ok());
  const zelda3::TileBrush stamp{2, 2, {45, 46, 47, 48}};
  ASSERT_TRUE(bg.PaintOverlay(stamp, 31, 10, 2, 2, false).ok());
  EXPECT_EQ(*bg.ReadOverlayTile(31, 10), 45);
  EXPECT_EQ(*bg.ReadOverlayTile(32, 10), 46);
  EXPECT_EQ(*bg.ReadOverlayTile(31, 11), 47);
  EXPECT_EQ(*bg.ReadOverlayTile(32, 11), 48);
  bg.CancelStroke();
  EXPECT_EQ(bg.Serialize(), "");
  EXPECT_FALSE(bg.CanUndo());
  ASSERT_TRUE(bg.PaintOverlay(stamp, 31, 10, 2, 2, false).ok());
  ASSERT_TRUE(bg.PaintOverlay(stamp, 63, 31, 2, 2, true).ok());
  const auto joined = bg.Serialize();
  EXPECT_EQ(*bg.ReadOverlayTile(63, 31), 45);
  ASSERT_TRUE(bg.Undo().ok());
  EXPECT_EQ(bg.Serialize(), "");
  ASSERT_TRUE(bg.Redo().ok());
  EXPECT_EQ(bg.Serialize(), joined);
  ASSERT_TRUE(bg.Undo().ok());
  bg.Select(bg.Canonical(13));
  bg.Paint(1, 1, {1, 1, {45}});
  bg.Finish();
  auto saved = bg.Serialize();
  ASSERT_TRUE(bg.Undo().ok());
  EXPECT_TRUE(bg.Serialize().empty());
  ASSERT_TRUE(bg.Redo().ok());
  MinishTerrain reopened;
  ASSERT_TRUE(reopened.LoadOverlays(rom, defs, saved).ok());
  EXPECT_EQ(reopened.page()->tiles[33], 4);
  reopened.Select(7);
  EXPECT_EQ(reopened.page()->tiles[33], 45);
  defs[0] = gfx::Tile32(3, 4, 5, 6);
  EXPECT_FALSE(reopened.LoadOverlays(rom, defs, saved).ok());
  EXPECT_EQ(reopened.Serialize(), saved);
  EXPECT_EQ(rom.vector(), bytes);
}

TEST(MinishTerrainTest, RequiresActiveExpandedProjectAndCompatibleSource) {
  project::YazeProject p;
  p.name = "Example";
  EXPECT_FALSE(MinishTerrain::Available(nullptr, true));
  project::ApplyCapabilityTier(Tier::kYazeExpanded, &p.feature_flags);
  EXPECT_FALSE(MinishTerrain::Available(&p, true));
  p.filepath = "example.yaze";
  EXPECT_TRUE(MinishTerrain::Available(&p, true));
  EXPECT_FALSE(MinishTerrain::Available(&p, false));
  p.feature_flags.kEnableExpandedGraphicsSheets = false;
  EXPECT_FALSE(MinishTerrain::Available(&p, true));
  for (auto tier : {Tier::kVanilla, Tier::kZScreamCompatible}) {
    project::ApplyCapabilityTier(tier, &p.feature_flags);
    EXPECT_FALSE(MinishTerrain::Available(&p, true));
  }
}

TEST(MinishTerrainTest, OracleCanDraftWithoutEnablingProductionRows) {
  project::YazeProject p;
  p.name = "Draft";
  p.filepath = "draft.yaze";
  ASSERT_TRUE(
      p.hack_manifest
          .LoadFromString(
              R"({"manifest_version":3,"hack_name":"Oracle of Secrets"})")
          .ok());
  project::ApplyCapabilityTier(Tier::kYazeExpanded, &p.feature_flags);
  EXPECT_TRUE(MinishTerrain::Available(&p, false));
  p.feature_flags.overworld.kEnableSpecialWorldExpansion = false;
  p.feature_flags.kEnableExpandedGraphicsSheets = false;
  EXPECT_TRUE(MinishTerrain::Available(&p, false));
  p.rom_metadata.role = project::RomRole::kPatched;
  EXPECT_FALSE(MinishTerrain::Available(&p, false));
  project::ApplyCapabilityTier(Tier::kYazeExpanded, &p.feature_flags);
  MinishTerrain d;
  d.Create({});
  ASSERT_NE(d.page(), nullptr);
  EXPECT_FALSE(d.page()->look.dark);
  d.Select(1);
  EXPECT_EQ(d.page(), nullptr);
}

TEST(MinishTerrainTest, SharedPointersAreReadOnlyAndRowsExpandInQuadrantOrder) {
  std::vector<uint8_t> bytes(0x100000, 0);
  // Long byte repeats, 256 bytes per stream.
  for (int pc : {0x8000, 0x8100, 0x8200}) {
    bytes[pc] = 0xe4;
    bytes[pc + 1] = 0xff;
    bytes[pc + 2] = (pc == 0x8200);
    bytes[pc + 3] = 0xff;
  }
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(bytes).ok());
  const std::array<gfx::Tile32, 2> defs = {gfx::Tile32(4, 5, 6, 7),
                                           gfx::Tile32(9, 10, 11, 12)};
  zelda3::MinishArea row{};
  row.map32_high_snes = 0x018000;
  row.map32_low_snes = 0x018100;
  auto first = MinishTerrain::ReadNative(rom, row, defs);
  ASSERT_TRUE(first.ok()) << first.status();
  EXPECT_EQ(first->tiles[0], 4);
  EXPECT_EQ(first->tiles[1], 5);
  EXPECT_EQ(first->tiles[32], 6);
  EXPECT_EQ(first->tiles.back(), 7);
  MinishTerrain d;
  d.Create(*first);
  d.Paint(0, 0, {1, 1, {77}});
  d.Select(15);
  auto shared = MinishTerrain::ReadNative(rom, row, defs);
  ASSERT_TRUE(shared.ok());
  EXPECT_EQ(shared->tiles[0], 4);
  std::array rows{row, row, row};
  rows.back().map32_low_snes = 0x018200;
  std::unordered_set<int> reserved{0x43};
  EXPECT_FALSE(MinishTerrain::AddNativeTile16References(
                   rom, rows, std::span(defs).first(1), reserved)
                   .ok());
  EXPECT_EQ(reserved, (std::unordered_set<int>{0x43}));
  ASSERT_TRUE(
      MinishTerrain::AddNativeTile16References(rom, rows, defs, reserved).ok());
  EXPECT_EQ(reserved,
            (std::unordered_set<int>{0x43, 4, 5, 6, 7, 9, 10, 11, 12}));
  row.map32_low_snes = 0x018200;
  auto end = MinishTerrain::ReadNative(rom, row, defs);
  ASSERT_TRUE(end.ok());
  d.Create(*end);
  EXPECT_EQ(d.page()->tiles[0], 9);
  EXPECT_EQ(d.page()->tiles.back(), 12);
  EXPECT_EQ(rom.vector(), bytes);
  EXPECT_FALSE(
      MinishTerrain::ReadNative(rom, row, std::span(defs).first(1)).ok());
}

TEST(MinishTerrainTest, ClipsStampAndUndoesOneGestureOnItsOwnPage) {
  MinishTerrain d;
  d.Create({});
  d.Paint(31, 31, {2, 2, {2, 3, 4, 5}});
  d.Paint(30, 31, {2, 1, {7, -1}});
  d.Paint(0, 0, {2, 1, {4, 4096}});
  EXPECT_EQ(d.page()->tiles.front(), 0);
  EXPECT_EQ(d.page()->tiles.back(), 2);
  EXPECT_EQ(d.page()->tiles[1022], 7);
  d.Select(1);
  ASSERT_TRUE(d.Undo().ok());
  EXPECT_EQ(d.index(), 0);
  EXPECT_EQ(d.page()->tiles.back(), 0);
  EXPECT_EQ(d.page()->tiles[1022], 0);
  ASSERT_TRUE(d.Redo().ok());
  EXPECT_EQ(d.page()->tiles.back(), 2);
  ASSERT_TRUE(d.Undo().ok());
  ASSERT_TRUE(d.Undo().ok());
  EXPECT_FALSE(d.dirty());
  EXPECT_FALSE(d.page());
}

TEST(MinishTerrainTest, FastDragFillsGapsAndBreaksOutsideCanvas) {
  MinishTerrain d;
  d.Create({});
  const zelda3::TileBrush brush{1, 1, {0x12}};
  d.Drag(0, 0, brush);
  d.Drag(31, 0, brush);
  d.Drag(-1, -1, brush);
  d.Drag(31, 31, brush);
  d.Finish();
  for (int x = 0; x < 32; ++x)
    EXPECT_EQ(d.page()->tiles[x], 0x12);
  EXPECT_EQ(d.page()->tiles[63], 0);
  EXPECT_EQ(d.page()->tiles.back(), 0x12);
  ASSERT_TRUE(d.Undo().ok());
  EXPECT_EQ(d.page()->tiles.front(), 0);
  EXPECT_EQ(d.page()->tiles.back(), 0);
}

TEST(MinishTerrainTest, CoordinatedCandidateIsNotCommittedOnFailure) {
  project::YazeProject owner;
  owner.name = "Expanded";
  owner.filepath = "Example.yaze";
  MinishTerrain d;
  d.Create({});
  auto candidate = owner;
  ASSERT_TRUE(d.Prepare(&candidate).ok());
  EXPECT_TRUE(owner.minish_terrain.empty());
  d.Committed(&owner);
  EXPECT_TRUE(d.dirty());
  d.Paint(1, 1, {1, 1, {0x111}});
  auto retry = owner;
  ASSERT_TRUE(d.Prepare(&retry).ok());
  EXPECT_NE(candidate.minish_terrain, retry.minish_terrain);
  owner = std::move(retry);
  d.Committed(&owner);
  EXPECT_FALSE(d.dirty());
  EXPECT_EQ(owner.minish_terrain, d.Serialize());
}

TEST(MinishTerrainTest, ProjectSaveReopenPreservesPagesAndDisabledDrafts) {
  const auto path = test::UniqueTempPath("minish", ".yaze");
  project::YazeProject p;
  p.name = "Minish project";
  p.filepath = path.string();
  project::ApplyCapabilityTier(Tier::kYazeExpanded, &p.feature_flags);
  MinishTerrain d;
  for (int i = 0; i < 16; ++i) {
    d.Select(i);
    d.Create({});
    auto look = d.page()->look;
    look.dark = i == 3;
    look.sheets[1] = 0xdf + i;
    look.palette_set = 1 + i;
    d.SetLook(look);
    d.Paint(i, 31, {1, 1, {0xf00 + i}});
  }
  ASSERT_TRUE(d.Prepare(&p).ok());
  ASSERT_TRUE(d.dirty());
  ASSERT_TRUE(p.Save().ok());
  d.Committed(&p);
  EXPECT_FALSE(d.dirty());
  project::YazeProject loaded;
  ASSERT_TRUE(loaded.Open(path.string()).ok());
  EXPECT_TRUE(MinishTerrain::Available(&loaded, true));
  ASSERT_EQ(loaded.minish_terrain, d.Serialize());
  project::ApplyCapabilityTier(Tier::kVanilla, &loaded.feature_flags);
  ASSERT_TRUE(loaded.Save().ok());
  project::YazeProject disabled;
  ASSERT_TRUE(disabled.Open(path.string()).ok());
  EXPECT_FALSE(MinishTerrain::Available(&disabled, true));
  project::ApplyCapabilityTier(Tier::kYazeExpanded, &disabled.feature_flags);
  EXPECT_TRUE(MinishTerrain::Available(&disabled, true));
  MinishTerrain reopened;
  ASSERT_TRUE(reopened.Load(disabled.minish_terrain).ok());
  for (int i = 0; i < 16; ++i) {
    reopened.Select(i);
    ASSERT_NE(reopened.page(), nullptr);
    EXPECT_EQ(reopened.page()->tiles[992 + i], 0xf00 + i);
    EXPECT_EQ(reopened.page()->look.sheets[1], 0xdf + i);
    EXPECT_EQ(reopened.page()->look.palette_set, 1 + i);
    EXPECT_EQ(reopened.page()->look.dark, i == 3);
  }
  std::filesystem::remove(path);
}

TEST(MinishTerrainTest, ImGuiPaintSwitchUndoAndReopenKeepsAreaZeroIntact) {
  // Match the Oracle native test fixture's area zero pointers. C1 borrows
  // these same two streams. C0 is a new page with no source row.
  std::vector<uint8_t> bytes(0x100000);
  const int table = SnesToPc(0x108000);
  bytes[table + 1] = bytes[table + 4] = 0x80;
  bytes[table + 2] = 0x11;
  bytes[table + 5] = 0x12;
  for (int pc : {SnesToPc(0x118000), SnesToPc(0x128000)}) {
    bytes[pc] = 0xe4;
    bytes[pc + 1] = bytes[pc + 3] = 0xff;
  }
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(bytes).ok());
  zelda3::MinishArea shared{};
  shared.map32_high_snes = rom.ReadLong(table).value();
  shared.map32_low_snes = rom.ReadLong(table + 3).value();
  const std::array<gfx::Tile32, 1> defs{gfx::Tile32(4, 5, 6, 7)};
  const auto original = MinishTerrain::ReadNative(rom, shared, defs);
  ASSERT_TRUE(original.ok());
  ASSERT_EQ(original->tiles[0], 4);

  auto* previous = ImGui::GetCurrentContext();
  auto* context = ImGui::CreateContext();
  ImGui::SetCurrentContext(context);
  absl::Cleanup restore = [=] {
    ImGui::DestroyContext(context);
    ImGui::SetCurrentContext(previous);
  };
  auto& io = ImGui::GetIO();
  io.IniFilename = nullptr;
  io.DisplaySize = ImVec2(900, 800);
  io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
  io.Fonts->AddFontDefault();
  MinishTerrain draft;
  int brush = 13, imports = 0;
  bool painting = false;
  std::string error;
  ImVec2 picker, undo, create, origin, first_uv;
  float row_height = 0;

  // Real ImGui controls and draw commands, no GPU, window or ROM file.
  auto frame = [&] {
    ImGui::NewFrame();
    ImGui::SetNextWindowPos(ImVec2(10, 10));
    ImGui::SetNextWindowSize(ImVec2(800, 750));
    ImGui::Begin("Minish", nullptr, ImGuiWindowFlags_NoSavedSettings);
    ImGui::PushID("MinishTerrain");
    picker = ImGui::GetCursorScreenPos();
    row_height = ImGui::GetTextLineHeightWithSpacing();
    minish::DrawPagePicker(draft, painting, error);
    undo = ImGui::GetCursorScreenPos();
    minish::DrawHistory(draft);
    if (!draft.page()) {
      minish::DrawEmptyPage(
          draft, rom, draft.index() == 1 ? &shared : nullptr,
          [&]() -> const auto& {
            ++imports;
            return defs;
          },
          error);
      create = ImGui::GetItemRectMin();
    } else {
      origin = ImGui::GetCursorScreenPos();
      ImGui::InvisibleButton(
          "##surface", ImVec2(512, 512),
          ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight);
      auto* list = ImGui::GetWindowDrawList();
      const int start = list->VtxBuffer.Size;
      const minish::TileView view{
          list, 17, 8192, 4096, origin, 1.f, ImGui::IsItemHovered(), false};
      if (auto id = minish::DrawTiles(draft, view, painting, brush, nullptr))
        brush = *id;
      EXPECT_GE(list->VtxBuffer.Size - start, 32 * 32 * 4);
      if (list->VtxBuffer.Size > start)
        first_uv = list->VtxBuffer[start].uv;
    }
    ImGui::PopID();
    ImGui::End();
    ImGui::Render();
  };
  auto click = [&](ImVec2 pos, int button = 0) {
    io.AddMousePosEvent(pos.x + 6, pos.y + 6);
    frame();
    io.AddMouseButtonEvent(button, true);
    frame();
    io.AddMouseButtonEvent(button, false);
    frame();
  };
  auto switch_to_second = [&] {
    click(picker);
    frame();  // Allow the combo to finish sizing and positioning.
    auto* popup = ImGui::FindWindowByName("##Combo_00");
    ASSERT_TRUE(popup && popup->Active);
    auto second = popup->DC.CursorStartPos;
    second.y += row_height;
    click(second);
    EXPECT_EQ(draft.index(), 1);
  };
  frame();
  click(create);
  ASSERT_NE(draft.page(), nullptr);
  EXPECT_EQ(
      draft.page()->look.sheets,
      (std::array<uint8_t, 8>{0x5e, 0x3b, 0xff, 0x37, 0x47, 0x48, 0x3e, 0x5b}));
  EXPECT_EQ(draft.page()->look.main_palette, 0x00);
  EXPECT_EQ(draft.page()->look.palette_set, 0x01);
  EXPECT_EQ(draft.page()->look.animated, 0x5b);
  EXPECT_FALSE(draft.page()->look.dark);
  frame();
  click(origin);
  ASSERT_EQ(draft.page()->tiles[0], 13);
  EXPECT_FLOAT_EQ(first_uv.x, 5.f / 8);
  EXPECT_FLOAT_EQ(first_uv.y, 16.f / 8192);
  brush = 21;
  // One fast stroke across four cells, a single undo after switching.
  io.AddMousePosEvent(origin.x + 22, origin.y + 6);
  frame();
  io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
  frame();
  io.AddMousePosEvent(origin.x + 70, origin.y + 6);
  frame();
  io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
  frame();
  for (int i = 1; i <= 4; ++i)
    ASSERT_EQ(draft.page()->tiles[i], 21);
  switch_to_second();
  ASSERT_EQ(draft.page(), nullptr);
  click(undo);
  ASSERT_EQ(draft.index(), 0);
  ASSERT_NE(draft.page(), nullptr);
  EXPECT_EQ(draft.page()->tiles[0], 13);
  for (int i = 1; i <= 4; ++i)
    EXPECT_EQ(draft.page()->tiles[i], 0xc82);
  click(origin, ImGuiMouseButton_Right);
  EXPECT_EQ(brush, 13);

  switch_to_second();
  ASSERT_EQ(imports, 0);
  click(create);  // Last button is Copy native page on C1.
  ASSERT_NE(draft.page(), nullptr) << error;
  EXPECT_EQ(imports, 1);
  EXPECT_EQ(*draft.page(), *original);
  frame();
  EXPECT_FLOAT_EQ(first_uv.x, 4.f / 8);
  click(origin);
  ASSERT_EQ(draft.page()->tiles[0], 13);

  const auto path = test::UniqueTempPath("minish-imgui", ".yaze");
  absl::Cleanup remove_project = [&] {
    std::filesystem::remove(path);
  };
  project::YazeProject project;
  project.name = "Minish controls";
  project.filepath = path.string();
  project::ApplyCapabilityTier(Tier::kYazeExpanded, &project.feature_flags);
  ASSERT_TRUE(draft.Prepare(&project).ok());
  ASSERT_TRUE(project.Save().ok());
  draft.Committed(&project);
  ASSERT_FALSE(draft.dirty());
  project::YazeProject reopened;
  ASSERT_TRUE(reopened.Open(path.string()).ok());
  ASSERT_TRUE(MinishTerrain::Available(&reopened, true));
  ASSERT_TRUE(draft.Load(reopened.minish_terrain).ok());
  frame();
  ASSERT_NE(draft.page(), nullptr);
  EXPECT_EQ(draft.page()->tiles[0], 13);
  EXPECT_EQ(draft.page()->tiles[1], 0xc82);
  EXPECT_EQ(
      draft.page()->look.sheets,
      (std::array<uint8_t, 8>{0x5e, 0x3b, 0xff, 0x37, 0x47, 0x48, 0x3e, 0x5b}));
  EXPECT_EQ(draft.page()->look.palette_set, 0x01);
  EXPECT_FALSE(draft.CanUndo());
  switch_to_second();
  ASSERT_NE(draft.page(), nullptr);
  EXPECT_EQ(draft.page()->tiles[0], 13);
  EXPECT_EQ(draft.page()->tiles[1], 5);
  EXPECT_EQ(rom.vector(), bytes);
  const auto reread = MinishTerrain::ReadNative(rom, shared, defs);
  ASSERT_TRUE(reread.ok());
  EXPECT_EQ(*reread, *original);
}

TEST(MinishTerrainTest, MalformedOrConflictingProjectCannotReplaceDraft) {
  MinishTerrain d;
  d.Create({});
  auto before = d.Serialize();
  EXPECT_FALSE(d.Load(before + "A").ok());
  EXPECT_FALSE(d.Load(before + before.substr(2)).ok());
  EXPECT_FALSE(d.Load("M2").ok());
  EXPECT_EQ(d.Serialize(), before);
  project::YazeProject p;
  p.name = "test";
  p.filepath = "test.yaze";
  p.minish_terrain = "newer";
  EXPECT_FALSE(d.Prepare(&p).ok());
  EXPECT_EQ(p.minish_terrain, "newer");
  p.minish_terrain.clear();
  ASSERT_TRUE(d.Prepare(&p).ok());
  ASSERT_TRUE(d.Undo().ok());
  EXPECT_TRUE(d.dirty());
  ASSERT_TRUE(d.Prepare(&p).ok());
  EXPECT_TRUE(p.minish_terrain.empty());
  d.Committed(&p);
  EXPECT_FALSE(d.dirty());
}

TEST(MinishTerrainTest, CreateBlankUsesShrineSandOnlyOnC0) {
  MinishTerrain d;
  d.CreateBlank();
  ASSERT_NE(d.page(), nullptr);
  EXPECT_EQ(d.page()->tiles.front(), 0xc82);
  EXPECT_EQ(d.page()->tiles.back(), 0xc82);
  EXPECT_EQ(
      d.page()->look.sheets,
      (std::array<uint8_t, 8>{0x5e, 0x3b, 0xff, 0x37, 0x47, 0x48, 0x3e, 0x5b}));
  EXPECT_EQ(d.page()->look.main_palette, 0x00);
  EXPECT_EQ(d.page()->look.palette_set, 0x01);
  EXPECT_EQ(d.page()->look.animated, 0x5b);
  EXPECT_FALSE(d.page()->look.dark);

  d.Select(1);
  d.CreateBlank();
  ASSERT_NE(d.page(), nullptr);
  EXPECT_EQ(d.page()->tiles.front(), 0);
  EXPECT_EQ(d.page()->look, MinishTerrain::Look{});
}
}  // namespace
}  // namespace yaze::editor
