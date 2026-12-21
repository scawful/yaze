#include "app/editor/graphics/catalog_tile_browser.h"
#include "app/editor/graphics/catalog_drag_crop.h"

#include "app/editor/overworld/catalog_drop_state.h"

#include <gtest/gtest.h>
#include "absl/strings/match.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include "app/editor/graphics/painter_catalogs.h"
#include "app/editor/graphics/painter_sheet_study.h"

#include "app/editor/events/core_events.h"
#include "app/editor/graphics/graphics_editor_state.h"
#include "app/editor/graphics/graphics_sheet_sync.h"
#include "app/editor/registry/content_registry.h"
#include "app/editor/registry/undo_manager.h"
#include "app/gfx/resource/arena.h"
#include "app/gui/automation/widget_id_registry.h"
#include "app/gui/core/ui_helpers.h"
#include "app/platform/sdl_compat.h"
#include "framework/mock_renderer.h"
#include "imgui/imgui.h"
#include "imgui/imgui_internal.h"
#include "nlohmann/json.hpp"
#include "util/indexed_png.h"
#include "zelda3/game_data.h"
#include "zelda3/graphics_sheet_store.h"

namespace yaze::editor {
namespace {
TEST(CatalogDragCropTest, ExactSheetRectanglesAndSparseRefusal) {
  CatalogSheetSource source;
  source.indexed_pixels.resize(4096);
  for (int top = 0; top < 4; ++top) {
    for (int left = 0; left < 16; ++left) {
      for (int bottom = top; bottom < 4; ++bottom) {
        for (int right = left; right < 16; ++right) {
          std::set<int> tiles;
          for (int y = top; y <= bottom; ++y)
            for (int x = left; x <= right; ++x)
              tiles.insert(y * 16 + x);
          const auto result = CatalogPageDragCrop(source, tiles);
          ASSERT_TRUE(result.ok());
          EXPECT_EQ(*result,
                    (CatalogArtRect{left * 8, top * 8, (right - left + 1) * 8,
                                    (bottom - top + 1) * 8}));
          if (bottom > top && right > left) {
            tiles.erase(top * 16 + left);
            EXPECT_FALSE(CatalogPageDragCrop(source, tiles).ok());
          }
        }
      }
    }
  }
  EXPECT_FALSE(CatalogPageDragCrop(source, {0, 2}).ok());
  EXPECT_FALSE(CatalogPageDragCrop(source, {15, 16}).ok());
  EXPECT_FALSE(CatalogPageDragCrop(source, {-1}).ok());
  EXPECT_FALSE(CatalogPageDragCrop(source, {64}).ok());
}

TEST(CatalogDragCropTest, UsesOneCompleteUnflippedLogicalOccurrence) {
  CatalogSheetSource source;
  source.indexed_pixels.resize(4096);
  source.page_count = 2;
  source.page = 1;
  source.pixel_width = 48;
  source.pixel_height = 80;
  source.assembly = {{0, 0, 1, 62}, {4, 9, 1, 62}, {5, 9, 1, 63}};
  auto crop = CatalogPageDragCrop(source, {62, 63});
  ASSERT_TRUE(crop.ok());
  EXPECT_EQ(*crop, (CatalogArtRect{32, 72, 16, 8}));
  source.assembly[2].h = true;
  EXPECT_FALSE(CatalogPageDragCrop(source, {62, 63}).ok());
  source.assembly[2] = {5, 9, 0, 63};
  EXPECT_FALSE(CatalogPageDragCrop(source, {62, 63}).ok());
  source.assembly[2] = {5, 8, 1, 63};
  EXPECT_FALSE(CatalogPageDragCrop(source, {62, 63}).ok());
}

TEST(CatalogDragCropTest, RequiresReconstructibleIdentityAndTransform) {
  EXPECT_TRUE(
      CatalogDragIdentityFits(std::string(255, 'a'), std::string(127, 'b')));
  EXPECT_FALSE(CatalogDragIdentityFits(std::string(256, 'a'), "b"));
  EXPECT_FALSE(CatalogDragIdentityFits("catalog", std::string(128, 'b')));
  EXPECT_FALSE(CatalogDragIdentityFits("catalog", std::string("a\0b", 3)));
  CatalogSheetSource source;
  EXPECT_FALSE(MatchesCatalogDragSource(source, {}, true, false));
  source.is_mcgfx_entry = true;
  source.source_bbox = {8, 16, 24, 32};
  source.symmetry_mode = "mirror_h_half";
  EXPECT_TRUE(
      MatchesCatalogDragSource(source, source.source_bbox, true, false));
  EXPECT_FALSE(
      MatchesCatalogDragSource(source, source.source_bbox, true, true));
  EXPECT_FALSE(MatchesCatalogDragSource(source, {0, 16, 24, 32}, true, false));
}

TEST(PainterCatalogTest, DiscoversNamedShelvesAndRejectsUnsupportedFiles) {
  namespace fs = std::filesystem;
  const auto root =
      fs::temp_directory_path() /
      ("yaze-shelves-" +
       std::to_string(
           std::chrono::steady_clock::now().time_since_epoch().count()));
  ASSERT_TRUE(fs::create_directory(root));
  struct Cleanup {
    fs::path path;
    ~Cleanup() {
      std::error_code ec;
      fs::remove_all(path, ec);
    }
  } cleanup{root};
  const char* shelf =
      R"({"schema_version":1,"title":"Coast","references":[{"id":"sand"}]})";
  std::ofstream(root / "coast.catalog.json") << shelf;
  std::ofstream(root / "10.catalog.json") << shelf;
  std::ofstream(root / ".draft.catalog.json") << shelf;
  std::ofstream(root / "other.json") << shelf;
  std::ofstream(root / "broken.catalog.json") << "{";
  std::ofstream(root / "future.catalog.json")
      << R"({"schema_version":2,"title":"New","references":[{}]})";
  ASSERT_TRUE(fs::create_directory(root / "nested"));
  std::ofstream(root / "nested" / "hidden.catalog.json") << shelf;
  std::error_code ec;
  fs::create_symlink(root / "coast.catalog.json", root / "alias.catalog.json",
                     ec);
  auto found = PainterCatalogsInDirectory(root);
  ASSERT_EQ(found.size(), 2u);
  EXPECT_EQ(found[0].path.filename(), "10.catalog.json");
  EXPECT_EQ(found[1].path.filename(), "coast.catalog.json");
  EXPECT_EQ(found[1].title, "Coast");
  EXPECT_TRUE(PainterCatalogsInDirectory(root / "missing").empty());
}

TEST(PainterSheetStudyTest, ExteriorDoorIsAFullReferenceWindow) {
  const char* shelves = std::getenv("YAZE_TEST_ART_SHELVES");
  if (!shelves)
    GTEST_SKIP() << "No private reference directory";
  const auto path = std::filesystem::path(shelves) / "Garden-study.json";
  auto study = LoadSheetStudy(path);
  ASSERT_TRUE(study.ok()) << study.status();
  ASSERT_EQ(study->windows.size(), 6u);
  const auto& door = study->windows.front();
  EXPECT_EQ(door.name, "Exterior door and fan steps");
  EXPECT_EQ(door.x, 440);
  EXPECT_EQ(door.y, 0);
  EXPECT_EQ(door.width, 128);
  EXPECT_EQ(door.height, 80);
  EXPECT_EQ(study->image.width, 1009);
  EXPECT_EQ(study->image.height, 545);
  const auto id = StudyWindowId(*study, door);
  EXPECT_TRUE(MatchesStudyWindow(*study, id, 440, 0, 128, 80));
  EXPECT_FALSE(MatchesStudyWindow(*study, id, 440, 0, 128, 32));
  const auto crop = StudyCropId(id, 456, 16, 48, 32);
  EXPECT_TRUE(MatchesStudyWindow(*study, crop, 456, 16, 48, 32));
  EXPECT_FALSE(MatchesStudyWindow(*study, crop, 472, 16, 48, 32));
  EXPECT_FALSE(MatchesStudyWindow(*study, StudyCropId(id, 552, 16, 32, 32),
                                  552, 16, 32, 32));
  EXPECT_FALSE(MatchesStudyWindow(*study, id, 441, 0, 128, 80));
  auto changed = *study;
  changed.source_sha256[0] = changed.source_sha256[0] == '0' ? '1' : '0';
  EXPECT_FALSE(MatchesStudyWindow(changed, id, 440, 0, 128, 80));
  changed = *study;
  changed.windows.push_back(door);
  EXPECT_FALSE(MatchesStudyWindow(changed, id, 440, 0, 128, 80));
  EXPECT_FALSE(LoadSheetStudy(path.parent_path() / "01.catalog.json").ok());

  // Exercise the normal shelf chooser with no configured project catalog.
  // HOME stays isolated. Use the same discovered rows as the local picker.
  const auto discovered = PainterCatalogsInDirectory(shelves);
  const auto configured = std::getenv("YAZE_TEST_PLAN_ART_CATALOG");
  if (!configured)
    return;  // Standalone study runs need only the PNG.
  const auto wanted =
      std::find_if(discovered.begin(), discovered.end(),
                   [&](const auto& shelf) { return shelf.path == configured; });
  ASSERT_NE(wanted, discovered.end());
  struct Context {
    ImGuiContext* previous = ImGui::GetCurrentContext();
    ImGuiContext* current = ImGui::CreateContext();
    ~Context() {
      gui::WidgetIdRegistry::Instance().Clear();
      ImGui::DestroyContext(current);
      ImGui::SetCurrentContext(previous);
    }
  } context;
  ImGui::SetCurrentContext(context.current);
  auto& io = ImGui::GetIO();
  io.IniFilename = nullptr;
  io.DisplaySize = {1024, 768};
  io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
  io.ConfigInputTrickleEventQueue = false;
  ImGui::GetStyle().FontScaleMain = 1.15f;
  auto& widgets = gui::WidgetIdRegistry::Instance();
  for (float width : {320.f, 900.f}) {
    SCOPED_TRACE(width);
    CatalogTileBrowserState picker;
    picker.search = "previous search";
    auto rows = discovered;
    const auto draw = [&](ImVec2 mouse, bool down) {
      widgets.Clear();
      io.AddMousePosEvent(mouse.x, mouse.y);
      io.AddMouseButtonEvent(0, down);
      ImGui::NewFrame();
      ImGui::SetNextWindowPos({10, 10});
      ImGui::SetNextWindowSize({width, 600});
      ImGui::Begin("Shelf picker");
      DrawCatalogShelfPicker(picker, rows);
      ImGui::End();
      ImGui::Render();
    };
    const auto click = [&](const std::string& label) {
      draw({0, 0}, false);
      draw({0, 0}, false);
      for (const auto& entry : widgets.GetAllWidgets()) {
        const auto& item = entry.second;
        if (item.label != label || !item.visible || !item.enabled ||
            !item.bounds.valid)
          continue;
        const auto& b = item.bounds;
        const ImVec2 center{(b.min_x + b.max_x) / 2, (b.min_y + b.max_y) / 2};
        const auto* window = ImGui::FindWindowByName(item.window_name.c_str());
        if (!window && !ImGui::GetCurrentContext()->OpenPopupStack.empty())
          window = ImGui::GetCurrentContext()->OpenPopupStack.back().Window;
        ASSERT_NE(window, nullptr);
        ASSERT_TRUE(window->InnerClipRect.Contains(center));
        draw(center, false);
        draw(center, true);
        draw(center, false);
        return;
      }
      FAIL() << "No visible shelf control for " << label;
    };
    ASSERT_NO_FATAL_FAILURE(click("Art shelf"));
    ASSERT_NO_FATAL_FAILURE(click(wanted->title));
    ASSERT_EQ(picker.loaded_path, configured);
    ASSERT_FALSE(picker.sources.empty());
    EXPECT_TRUE(picker.show_thumbnails);
    EXPECT_TRUE(picker.search.empty());
    EXPECT_TRUE(picker.project_art_catalog_path.empty());
    const auto count = picker.sources.size();
    const auto first = picker.sources.front().id;
    picker.search = "keep";
    // Simulate a second, identically titled file removed after discovery.
    rows.insert(
        rows.begin(),
        PainterCatalog{path / "missing-control.catalog.json", wanted->title});
    ASSERT_NO_FATAL_FAILURE(click("Art shelf"));
    ASSERT_NO_FATAL_FAILURE(
        click("missing-control.catalog.json · " + wanted->title));
    EXPECT_EQ(picker.loaded_path, configured);
    ASSERT_EQ(picker.sources.size(), count);
    EXPECT_EQ(picker.sources.front().id, first);
    EXPECT_EQ(picker.search, "keep");
    EXPECT_NE(picker.status.find("previous library retained"),
              std::string::npos);
  }
}

TEST(CatalogThumbnailTest, PreservesShapeAndTransparentIndex) {
  CatalogAssetPreview asset;
  asset.width = 64;
  asset.height = 80;
  asset.palette = {0x7fff, 0x001f};
  asset.indexed_pixels.assign(64 * 80, 1);
  asset.indexed_pixels[65] = 0;
  const auto thumb = MakeCatalogThumbnail(asset);
  EXPECT_EQ(thumb.width, 25);
  EXPECT_EQ(thumb.height, 32);
  EXPECT_EQ(thumb.pixels[0], 0u);
  EXPECT_NE(thumb.pixels[1] & IM_COL32_A_MASK, 0u);
  asset.indexed_pixels.pop_back();
  EXPECT_EQ(MakeCatalogThumbnail(asset).width, 0);
}

TEST(CatalogThumbnailTest, HandlesRgbaAndMalformedPalette) {
  CatalogAssetPreview asset;
  asset.width = 1;
  asset.height = 1;
  asset.indexed_pixels = {3};
  asset.palette = {0, 1};
  EXPECT_EQ(MakeCatalogThumbnail(asset).width, 0);
  asset.is_rgba = true;
  asset.rgba_pixels = {8, 16, 24, 192};
  EXPECT_EQ(MakeCatalogThumbnail(asset).pixels[0], IM_COL32(8, 16, 24, 192));
}

TEST(CatalogThumbnailTest, TabPeekDoesNotConsumeRequest) {
  ClearCatalogTileBrowserFocusRequest();
  RequestCatalogTileBrowserFocus({});
  EXPECT_TRUE(HasCatalogTileBrowserFocusRequest());
  EXPECT_TRUE(ConsumeCatalogTileBrowserFocusRequest().has_value());
  EXPECT_FALSE(HasCatalogTileBrowserFocusRequest());
}

class CatalogTileBrowserTest : public testing::Test {
 protected:
  void SetUp() override {
    context_ = ImGui::CreateContext();
    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = ImVec2(1000, 1800);
    io.DeltaTime = 1.f / 60.f;
    io.Fonts->AddFontDefault();
    // Match Metal and SDL3 when several full sheets share a draw list.
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures |
                       ImGuiBackendFlags_RendererHasVtxOffset;
    data_ = std::make_unique<zelda3::GameData>();
    data_->graphics_buffer.assign(223 * 4096, 1);
    data_->sheet_store.MarkAllSheetsChanged();
    auto& arena = gfx::Arena::Get();
    previous_owner_ = arena.gfx_sheets_owner();
    previous_bitmap_ = std::move(arena.mutable_gfx_sheets()->at(0x20));
    arena.mutable_gfx_sheets()->at(0x20).Create(128, 32, 8,
                                                std::vector<uint8_t>(4096, 1));
    arena.set_gfx_sheets_owner(data_.get());
    AttachSheetStore(state_, data_.get());
    state_.game_data = data_.get();
    state_.current_sheet_id = 0x20;
    auto& bitmap = data_->gfx_bitmaps[0x20];
    bitmap.Create(128, 32, 8, std::vector<uint8_t>(4096, 1));
    std::vector<SDL_Color> colors(8, SDL_Color{0, 0, 0, 255});
    colors[1] = {248, 0, 0, 255};
    bitmap.SetPalette(colors);
    browser_.sources.push_back({"source", "Source sheet", "read-only.sfc",
                                std::vector<uint8_t>(4096, 1)});
    browser_.source = 0;
    browser_.palette = -2;
  }
  void TearDown() override {
    CancelCatalogArtPreview(browser_);
    gfx::Arena::Get().ClearTextureQueue();
    gfx::Arena::Get().mutable_gfx_sheets()->at(0x20) =
        std::move(previous_bitmap_);
    gfx::Arena::Get().set_gfx_sheets_owner(previous_owner_);
    gui::WidgetIdRegistry::Instance().Clear();
    data_.reset();
    ImGui::DestroyContext(context_);
  }
  float copy_clip_right_ = 0;
  float host_width_ = 950;
  float host_height_ = 1750;
  int DrawAndCountColor(ImU32 color,
                        CatalogTileBrowserState* sketch = nullptr) {
    gui::WidgetIdRegistry::Instance().Clear();
    ImGui::NewFrame();
    ImGui::SetNextWindowPos(ImVec2(20, 20), ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(host_width_, host_height_),
                             ImGuiCond_Always);
    ImGui::Begin("Catalog browser host");
    auto* window = ImGui::GetCurrentWindow();
    const int depth = context_->CurrentWindowStack.Size;
    if (copy_clip_right_ > 0)
      ImGui::PushClipRect(ImVec2(0, 0), ImVec2(copy_clip_right_, host_height_),
                          true);
    if (sketch)
      DrawPlanningCatalog(*sketch);
    else
      DrawCatalogTileBrowser(browser_, state_, &undo_, "");
    if (copy_clip_right_ > 0)
      ImGui::PopClipRect();
    EXPECT_EQ(window, ImGui::GetCurrentWindow());
    EXPECT_EQ(depth, context_->CurrentWindowStack.Size);
    const auto& vertices = window->DrawList->VtxBuffer;
    int count = 0;
    for (const auto& vertex : vertices)
      if (vertex.col == color)
        ++count;
    ImGui::End();
    ImGui::Render();
    gfx::Arena::Get().ClearTextureQueue();
    return count;
  }
  int DrawAndCountChildColor(std::string_view child_suffix, ImU32 color) {
    gui::WidgetIdRegistry::Instance().Clear();
    ImGui::NewFrame();
    ImGui::SetNextWindowPos(ImVec2(20, 20), ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(950, 1750), ImGuiCond_Always);
    ImGui::Begin("Catalog browser host");
    auto* window = ImGui::GetCurrentWindow();
    DrawCatalogTileBrowser(browser_, state_, &undo_, "");
    int count = 0;
    for (auto* child : window->DC.ChildWindows) {
      if (child && child->Name &&
          std::string_view(child->Name).find(child_suffix) !=
              std::string_view::npos) {
        for (const auto& vertex : child->DrawList->VtxBuffer)
          if (vertex.col == color)
            ++count;
      }
    }
    ImGui::End();
    ImGui::Render();
    gfx::Arena::Get().ClearTextureQueue();
    return count;
  }
  std::vector<uint8_t> Pixels() const {
    const auto pixels = data_->sheet_store.Sheet(0x20);
    return {pixels.begin(), pixels.end()};
  }
  void BindTwoPageArch() {
    auto first = browser_.sources.front();
    first.id = "fixture.arch.page-0";
    first.asset_id = "fixture.arch";
    first.name = "Two-page fixture arch";
    first.group = "Dungeon";
    first.category = "arch";
    first.page_count = 2;
    first.pixel_width = 16;
    first.pixel_height = 8;
    first.indexed_pixels.assign(4096, 2);
    first.palette = {0, 0, 0x03e0, 0x7c00, 0, 0, 0, 0};
    first.assembly = {{0, 0, 0, 0}, {1, 0, 1, 0}};
    auto second = first;
    second.id = "fixture.arch.page-1";
    second.page = 1;
    second.indexed_pixels.assign(4096, 3);
    browser_.sources = {first, second};
    browser_.palette = -3;
  }
  void BindObjectArt() {
    auto& source = browser_.sources.front();
    source.asset_id = source.id;
    source.indexed_pixels.assign(4096, 3);
    source.pixel_width = source.pixel_height = 8;
    source.assembly = {{0, 0, 0, 0}};
    source.palette = {0, 0, 0x03e0, 0x7c00, 0, 0, 0, 0};
    browser_.palette = -3;
    browser_.asset_cache_id.clear();
    browser_.asset_preview.reset();
    live_source_ = std::make_unique<GraphicsEditContext>();
    live_source_->owner = data_.get();
    live_source_->label = "Fixture selected object";
    live_source_->pattern_width = live_source_->pattern_height = 8;
    live_source_->targets.resize(1);
    live_source_->targets[0].sheet_id = 0x20;
    live_source_->targets[0].tile_index = 5;
    live_source_->pattern_cells = {{0, 0, 0}};
    live_source_->resolve_live_source = [this](GraphicsEditContext& fresh) {
      ++resolve_count_;
      fresh = *live_source_;
      return absl::OkStatus();
    };
    live_source_->preview_revision = [this]() -> absl::StatusOr<uint64_t> {
      return preview_revision_;
    };
    live_source_->render_staged_preview =
        [this](const std::map<uint16_t, std::vector<uint8_t>>& overrides)
        -> absl::StatusOr<usage_preview::PreviewImage> {
      ++render_count_;
      last_overrides_ = overrides;
      usage_preview::PreviewImage image;
      image.width = image.height = 8;
      image.index0_transparent = true;
      image.colors[3] = {0, 0, 248, 255};
      for (int y = 0; y < 8; ++y)
        for (int x = 0; x < 8; ++x)
          image.pixels.push_back(overrides.at(0x20)[y * 128 + 40 + x]);
      return image;
    };
    state_.source_context = *live_source_;
    ++state_.source_context_revision;
  }
  bool HasWidget(const std::string& label) {
    const auto widgets = gui::WidgetIdRegistry::Instance().GetAllWidgets();
    return std::any_of(widgets.begin(), widgets.end(), [&](const auto& item) {
      return item.second.label == label;
    });
  }
  void ClickWidget(const std::string& label,
                   CatalogTileBrowserState* sketch = nullptr) {
    const auto widgets = gui::WidgetIdRegistry::Instance().GetAllWidgets();
    auto found =
        std::find_if(widgets.begin(), widgets.end(), [&](const auto& item) {
          return item.second.label == label && item.second.visible &&
                 item.second.enabled;
        });
    ASSERT_NE(found, widgets.end()) << label;
    const auto& bounds = found->second.bounds;
    const auto* host = ImGui::FindWindowByName("Catalog browser host");
    ASSERT_NE(host, nullptr);
    const ImVec2 center((bounds.min_x + bounds.max_x) / 2,
                        (bounds.min_y + bounds.max_y) / 2);
    ASSERT_TRUE(host->InnerClipRect.Contains(center))
        << label << " is outside the host viewport at " << center.x << ","
        << center.y;
    auto& io = ImGui::GetIO();
    io.AddMousePosEvent(center.x, center.y);
    DrawAndCountColor(0, sketch);
    io.AddMouseButtonEvent(0, true);
    DrawAndCountColor(0, sketch);
    io.AddMouseButtonEvent(0, false);
    DrawAndCountColor(0, sketch);
    DrawAndCountColor(0, sketch);
  }
  void EnterWidgetValue(const std::string& label, const char* value) {
    const auto widgets = gui::WidgetIdRegistry::Instance().GetAllWidgets();
    const auto found =
        std::find_if(widgets.begin(), widgets.end(), [&](const auto& item) {
          return item.second.label == label && item.second.visible &&
                 item.second.enabled;
        });
    ASSERT_NE(found, widgets.end()) << label;
    auto& io = ImGui::GetIO();
    // InputInt's registered bounds include its step buttons and label. Focus
    // the editable text at the left before sending actual keyboard events.
    io.AddMousePosEvent(
        found->second.bounds.min_x + 10,
        (found->second.bounds.min_y + found->second.bounds.max_y) / 2);
    DrawAndCountColor(0);
    io.AddMouseButtonEvent(0, true);
    DrawAndCountColor(0);
    io.AddMouseButtonEvent(0, false);
    DrawAndCountColor(0);
    const ImGuiKey command =
        io.ConfigMacOSXBehaviors ? ImGuiMod_Super : ImGuiMod_Ctrl;
    io.AddKeyEvent(command, true);
    io.AddKeyEvent(ImGuiKey_A, true);
    DrawAndCountColor(0);
    io.AddKeyEvent(ImGuiKey_A, false);
    io.AddKeyEvent(command, false);
    DrawAndCountColor(0);
    io.AddInputCharactersUTF8(value);
    DrawAndCountColor(0);
    io.AddKeyEvent(ImGuiKey_Enter, true);
    DrawAndCountColor(0);
    io.AddKeyEvent(ImGuiKey_Enter, false);
    DrawAndCountColor(0);
  }
  ImGuiContext* context_;
  std::unique_ptr<zelda3::GameData> data_;
  GraphicsEditorState state_;
  UndoManager undo_;
  CatalogTileBrowserState browser_;
  gfx::Bitmap previous_bitmap_;
  const void* previous_owner_ = nullptr;
  std::unique_ptr<GraphicsEditContext> live_source_;
  uint64_t preview_revision_ = 7;
  int render_count_ = 0;
  int resolve_count_ = 0;
  std::map<uint16_t, std::vector<uint8_t>> last_overrides_;
};

TEST_F(CatalogTileBrowserTest, LoadedDestinationColorsAreUsedWithoutOverride) {
  DrawAndCountColor(IM_COL32(248, 0, 0, 255));
  EXPECT_GT(DrawAndCountColor(IM_COL32(248, 0, 0, 255)), 100);
  EXPECT_FALSE(state_.PreviewPalette(0x20));
  EXPECT_TRUE(state_.modified_sheets.empty());
  EXPECT_FALSE(undo_.CanUndo());
  EXPECT_EQ(browser_.sources[0].indexed_pixels, std::vector<uint8_t>(4096, 1));
}

TEST_F(CatalogTileBrowserTest, CopyStaysWithReviewedWorldAcrossUndoAndRedo) {
  using World = zelda3::GfxSheetWindowWorld;
  constexpr uint16_t sheet = 0x20;
  const auto before = Pixels();
  auto& dungeon = data_->source_world_sheet_pixels[3][sheet];
  auto& minish = data_->source_world_sheet_pixels[4][sheet];
  dungeon = minish = before;
  state_.oosg_edit_world = World::kDungeon;
  auto plan = PreviewCatalogTileTransfer(sheet, before,
                                         std::vector<uint8_t>(4096, 6), {0}, 0);
  ASSERT_TRUE(plan.ok()) << plan.status();
  ASSERT_TRUE(BindCatalogDestination(*plan, state_).ok());
  ASSERT_EQ(plan->destination_world, World::kDungeon);
  // Same visible bytes and revision, different physical destination.
  state_.oosg_edit_world = World::kMinish;
  EXPECT_FALSE(ApplyCatalogTileTransfer(*plan, state_, &undo_).ok());
  EXPECT_FALSE(undo_.CanUndo());
  EXPECT_EQ(minish, before);
  state_.oosg_edit_world = World::kDungeon;
  ASSERT_TRUE(ApplyCatalogTileTransfer(*plan, state_, &undo_).ok());
  ASSERT_EQ(undo_.UndoStackSize(), 1u);
  EXPECT_EQ(dungeon, plan->after_pixels);
  EXPECT_EQ(Pixels(), dungeon);

  state_.oosg_edit_world = World::kMinish;
  minish.assign(4096, 2);
  const auto visible = minish;
  ASSERT_TRUE(LoadOosgWorldIntoEditor(state_, sheet, World::kMinish).ok());
  ASSERT_TRUE(undo_.Undo().ok());
  EXPECT_EQ(dungeon, before);
  EXPECT_EQ(minish, visible);
  EXPECT_EQ(Pixels(), visible);
  ASSERT_TRUE(undo_.Redo().ok());
  EXPECT_EQ(dungeon, plan->after_pixels);
  EXPECT_EQ(minish, visible);
  EXPECT_EQ(Pixels(), visible);
  EXPECT_TRUE(state_.oosg_modified_worlds.at(sheet).contains(World::kDungeon));
  EXPECT_FALSE(state_.oosg_modified_worlds.at(sheet).contains(World::kMinish));
}

TEST_F(CatalogTileBrowserTest, CopyReviewRejectsUnlistedAndStaleTiles) {
  const auto before = Pixels();
  auto plan = PreviewCatalogTileTransfer(
      0x20, before, std::vector<uint8_t>(4096, 6), {0, 17}, 46, true);
  ASSERT_TRUE(plan.ok());
  ASSERT_TRUE(BindCatalogDestination(*plan, state_).ok());
  const auto occupied = CatalogOccupiedChanges(*plan);
  ASSERT_TRUE(occupied.ok());
  EXPECT_EQ(*occupied, (std::vector<int>{46, 63}));
  auto partial = *plan;
  partial.changed_tiles.pop_back();
  EXPECT_FALSE(ApplyCatalogTileTransfer(partial, state_, &undo_).ok());
  partial = *plan;
  partial.after_pixels[0] = 4;
  EXPECT_FALSE(ApplyCatalogTileTransfer(partial, state_, &undo_).ok());
  partial = *plan;
  partial.changed_tiles.push_back(63);
  EXPECT_FALSE(CatalogOccupiedChanges(partial).ok());
  partial.changed_tiles.back() = -1;
  EXPECT_FALSE(CatalogOccupiedChanges(partial).ok());
  EXPECT_EQ(Pixels(), before);
  EXPECT_FALSE(undo_.CanUndo());
  EXPECT_TRUE(state_.modified_sheets.empty());
  auto empty = std::vector<uint8_t>(4096, 0);
  empty.back() = 7;
  auto mixed =
      PreviewCatalogTileTransfer(0x20, empty, before, {0, 17}, 46, true);
  ASSERT_TRUE(mixed.ok());
  const auto last = CatalogOccupiedChanges(*mixed);
  ASSERT_TRUE(last.ok());
  EXPECT_EQ(*last, (std::vector<int>{63}));
}

TEST_F(CatalogTileBrowserTest, HiddenHistoryRequiresTheOriginalPixels) {
  using World = zelda3::GfxSheetWindowWorld;
  constexpr uint16_t sheet = 0x20;
  const auto before = Pixels();
  auto after = before;
  after[0] = 6;
  after[1] = 5;
  auto diff = MakeSheetPixelDiff(sheet, before, after);
  diff.world = World::kDungeon;
  auto& rows = data_->source_world_sheet_pixels[3];
  data_->source_world_sheet_pixels[4][sheet] = after;
  state_.oosg_edit_world = World::kMinish;
  ASSERT_TRUE(LoadOosgWorldIntoEditor(state_, sheet, World::kMinish).ok());
  const auto revision = data_->sheet_store.Revision(sheet);
  EXPECT_FALSE(ApplySheetPixelDiff(state_, diff, false).ok());
  EXPECT_FALSE(rows.contains(sheet));
  rows[sheet].assign(4095, 6);
  EXPECT_FALSE(ApplySheetPixelDiff(state_, diff, true).ok());
  EXPECT_EQ(rows.at(sheet).size(), 4095u);
  auto stale = after;
  stale[1] = 3;
  rows[sheet] = stale;
  EXPECT_FALSE(ApplySheetPixelDiff(state_, diff, false).ok());
  EXPECT_EQ(rows.at(sheet), stale);
  EXPECT_TRUE(state_.modified_sheets.empty());
  EXPECT_TRUE(state_.oosg_modified_worlds.empty());
  rows[sheet] = after;
  rows[sheet][64] = 7;
  ASSERT_TRUE(ApplySheetPixelDiff(state_, diff, false).ok());
  auto expected = before;
  expected[64] = 7;
  EXPECT_EQ(rows.at(sheet), expected);
  ASSERT_TRUE(ApplySheetPixelDiff(state_, diff, true).ok());
  expected = after;
  expected[64] = 7;
  EXPECT_EQ(rows.at(sheet), expected);
  EXPECT_EQ(Pixels(), after);
  EXPECT_EQ(data_->sheet_store.Revision(sheet), revision);
}

TEST_F(CatalogTileBrowserTest, ScratchAndMissingWorldCannotTakeSheetCopy) {
  const auto before = Pixels();
  auto plan = PreviewCatalogTileTransfer(0x20, before,
                                         std::vector<uint8_t>(4096, 3), {0}, 5);
  ASSERT_TRUE(plan.ok());
  ASSERT_TRUE(BindCatalogDestination(*plan, state_).ok());
  state_.OpenScratchAssetInPixelEditor(14);
  EXPECT_FALSE(ApplyCatalogTileTransfer(*plan, state_, &undo_).ok());
  EXPECT_FALSE(BindCatalogDestination(*plan, state_).ok());
  state_.CloseScratchAssetInPixelEditor(14);
  data_->source_world_sheet_pixels[3][0x20] = before;
  state_.oosg_edit_world = zelda3::GfxSheetWindowWorld::kMinish;
  EXPECT_FALSE(BindCatalogDestination(*plan, state_).ok());
  data_->source_world_sheet_pixels[4][0x20].assign(4095, 1);
  EXPECT_FALSE(BindCatalogDestination(*plan, state_).ok());
  data_->source_world_sheet_pixels[4][0x20].assign(4096, 2);
  EXPECT_FALSE(BindCatalogDestination(*plan, state_).ok());
  EXPECT_EQ(Pixels(), before);
  EXPECT_FALSE(undo_.CanUndo());
  EXPECT_TRUE(state_.modified_sheets.empty());
}

TEST_F(CatalogTileBrowserTest,
       ObjectCopyRequiresFreshTryAfterScratchOrSheetChange) {
  BindObjectArt();
  const auto before = Pixels();
  ASSERT_TRUE(TryCatalogArtOnObject(browser_, state_).ok());
  state_.OpenScratchAssetInPixelEditor(14);
  EXPECT_FALSE(ApplyCatalogArtToObject(browser_, state_, undo_).ok());
  EXPECT_FALSE(browser_.object_pending);
  EXPECT_FALSE(TryCatalogArtOnObject(browser_, state_).ok());
  state_.CloseScratchAssetInPixelEditor(14);
  EXPECT_FALSE(ApplyCatalogArtToObject(browser_, state_, undo_).ok());
  ASSERT_TRUE(TryCatalogArtOnObject(browser_, state_).ok());
  state_.current_sheet_id = 0x21;
  EXPECT_FALSE(ApplyCatalogArtToObject(browser_, state_, undo_).ok());
  EXPECT_FALSE(browser_.object_pending);
  state_.current_sheet_id = 0x20;
  EXPECT_EQ(Pixels(), before);
  EXPECT_TRUE(state_.modified_sheets.empty());
  EXPECT_FALSE(undo_.CanUndo());
  ASSERT_TRUE(TryCatalogArtOnObject(browser_, state_).ok());
  ASSERT_TRUE(ApplyCatalogArtToObject(browser_, state_, undo_).ok());
  EXPECT_EQ(undo_.UndoStackSize(), 1u);
  ASSERT_TRUE(undo_.Undo().ok());
  EXPECT_EQ(Pixels(), before);
}

TEST_F(CatalogTileBrowserTest, LayerHistoryChecksAssignmentAfterOwnPixelEdit) {
  BindObjectArt();
  const auto before = Pixels();
  bool same_layer = true;
  auto& context = *state_.source_context;
  context.resolve_live_source = [&](GraphicsEditContext& fresh) -> absl::Status {
    if (Pixels() != before || !same_layer)
      return absl::FailedPreconditionError("Stale layer preview");
    fresh = *live_source_;
    return absl::OkStatus();
  };
  int history_calls = 0;
  context.resolve_history_source = [&](GraphicsEditContext& fresh) -> absl::Status {
    ++history_calls;
    if (!same_layer)
      return absl::FailedPreconditionError("Layer remapped");
    fresh = *live_source_;
    return absl::OkStatus();
  };
  ASSERT_TRUE(TryCatalogArtOnObject(browser_, state_).ok());
  same_layer = false;
  EXPECT_FALSE(ApplyCatalogArtToObject(browser_, state_, undo_).ok());
  EXPECT_FALSE(undo_.CanUndo());
  same_layer = true;
  ASSERT_TRUE(TryCatalogArtOnObject(browser_, state_).ok());
  ASSERT_TRUE(ApplyCatalogArtToObject(browser_, state_, undo_).ok());
  EXPECT_EQ(history_calls, 0);
  const auto after = Pixels();
  ASSERT_NE(before, after);
  EXPECT_EQ(undo_.UndoStackSize(), 1u);
  same_layer = false;
  EXPECT_FALSE(undo_.Undo().ok());
  EXPECT_EQ(Pixels(), after);
  same_layer = true;
  auto conflict = after;
  const auto change = std::mismatch(before.begin(), before.end(), after.begin());
  ASSERT_NE(change.first, before.end());
  const auto offset = change.first - before.begin();
  conflict[offset] = (after[offset] + 1) & 7;
  ASSERT_TRUE(data_->sheet_store.WriteSheet(0x20, conflict, 7).ok());
  EXPECT_FALSE(undo_.Undo().ok());
  EXPECT_EQ(Pixels(), conflict);
  EXPECT_EQ(undo_.UndoStackSize(), 1u);
  ASSERT_TRUE(data_->sheet_store.WriteSheet(0x20, after, 7).ok());
  ASSERT_TRUE(undo_.Undo().ok());
  EXPECT_EQ(Pixels(), before);
  same_layer = false;
  EXPECT_FALSE(undo_.Redo().ok());
  EXPECT_EQ(Pixels(), before);
  same_layer = true;
  ASSERT_TRUE(undo_.Redo().ok());
  EXPECT_EQ(Pixels(), after);
  EXPECT_EQ(history_calls, 5);
}

TEST_F(CatalogTileBrowserTest, ObjectRequiresReviewedDepthAndPalette) {
  BindObjectArt();
  const auto before = Pixels();
  auto& target = state_.source_context->targets.front();
  auto& live = live_source_->targets.front();
  target.is_4bpp_preview = live.is_4bpp_preview = true;
  const auto refused = TryCatalogArtOnObject(browser_, state_);
  EXPECT_FALSE(refused.ok());
  EXPECT_TRUE(absl::StrContains(refused.message(), "4bpp"));
  EXPECT_EQ(render_count_, 0);
  EXPECT_FALSE(browser_.object_pending);
  target.is_4bpp_preview = false;
  target.palette =
      gfx::SnesPalette(std::vector<uint16_t>{0, 1, 2, 3, 4, 5, 6, 7});
  auto& binding = target.writable_palette.emplace();
  binding.owner = data_.get();
  binding.row = 2;
  // No revision bump. Same sheet, tile ID, geometry and destination bytes.
  for (int change = 0; change < 5; ++change) {
    SCOPED_TRACE(change);
    live = target;
    ASSERT_TRUE(TryCatalogArtOnObject(browser_, state_).ok());
    if (change == 0)
      live.is_4bpp_preview = true;
    if (change == 1)
      live.writable_palette->row = 3;
    if (change == 2)
      live.writable_palette->half_offset = 8;
    if (change == 3)
      live.palette[3].set_transparent(!target.palette[3].is_transparent());
    if (change == 4)
      live.palette[3] = target.palette[4];
    EXPECT_FALSE(ApplyCatalogArtToObject(browser_, state_, undo_).ok());
    EXPECT_FALSE(browser_.object_pending);
    EXPECT_FALSE(undo_.CanUndo());
    EXPECT_EQ(Pixels(), before);
  }
  live = target;
  ASSERT_TRUE(TryCatalogArtOnObject(browser_, state_).ok());
  ASSERT_TRUE(ApplyCatalogArtToObject(browser_, state_, undo_).ok());
  EXPECT_EQ(undo_.UndoStackSize(), 1u);
  ASSERT_TRUE(undo_.Undo().ok());
  EXPECT_EQ(Pixels(), before);
}

TEST_F(CatalogTileBrowserTest, MapSourcePinsPlaneBeforeTryAndThroughHistory) {
  using World = zelda3::GfxSheetWindowWorld;
  BindObjectArt();
  const auto before = Pixels();
  auto& rows = data_->source_world_sheet_pixels;
  auto& dungeon = rows[static_cast<size_t>(World::kDungeon)][0x20];
  auto& minish = rows[static_cast<size_t>(World::kMinish)][0x20];
  dungeon = minish = before;
  auto& source = *state_.source_context;
  source.plane_pinned = true;
  state_.oosg_edit_world = World::kDungeon;
  // A formerly shared source cannot acquire a world silently.
  EXPECT_FALSE(TryCatalogArtOnObject(browser_, state_).ok());
  source.bound_world = World::kMinish;
  EXPECT_FALSE(TryCatalogArtOnObject(browser_, state_).ok());
  state_.oosg_edit_world = World::kMinish;
  state_.current_sheet_id = 0x21;
  EXPECT_FALSE(TryCatalogArtOnObject(browser_, state_).ok());
  EXPECT_EQ(render_count_, 0);
  EXPECT_FALSE(browser_.object_pending);
  EXPECT_FALSE(undo_.CanUndo());
  EXPECT_EQ(dungeon, before);
  EXPECT_EQ(minish, before);
  state_.current_sheet_id = 0x20;
  ASSERT_TRUE(TryCatalogArtOnObject(browser_, state_).ok());
  ASSERT_TRUE(ApplyCatalogArtToObject(browser_, state_, undo_).ok());
  const auto painted = minish;
  ASSERT_NE(painted, before);
  ASSERT_EQ(undo_.UndoStackSize(), 1u);
  state_.oosg_edit_world = World::kDungeon;
  ASSERT_TRUE(data_->sheet_store.WriteSheet(0x20, dungeon, 7).ok());
  ASSERT_TRUE(undo_.Undo().ok());
  EXPECT_EQ(minish, before);
  EXPECT_EQ(Pixels(), before);
  ASSERT_TRUE(undo_.Redo().ok());
  EXPECT_EQ(minish, painted);
  EXPECT_EQ(Pixels(), before);
  EXPECT_EQ(dungeon, before);
}

TEST_F(CatalogTileBrowserTest, ObjectTryRejectsAnIdenticalDifferentWorld) {
  using World = zelda3::GfxSheetWindowWorld;
  BindObjectArt();
  const auto before = Pixels();
  auto& dungeon = data_->source_world_sheet_pixels[3][0x20];
  auto& minish = data_->source_world_sheet_pixels[4][0x20];
  dungeon = minish = before;
  state_.oosg_edit_world = World::kDungeon;
  ASSERT_TRUE(TryCatalogArtOnObject(browser_, state_).ok());
  state_.oosg_edit_world = World::kMinish;
  EXPECT_FALSE(ApplyCatalogArtToObject(browser_, state_, undo_).ok());
  EXPECT_FALSE(undo_.CanUndo());
  EXPECT_EQ(Pixels(), before);
  EXPECT_EQ(minish, before);
  EXPECT_EQ(dungeon, before);
}

TEST_F(CatalogTileBrowserTest, TwoSheetFailureAndHiddenWorldHistory) {
  using World = zelda3::GfxSheetWindowWorld;
  const auto before = Pixels();
  auto& dungeon = data_->source_world_sheet_pixels[3][0x20];
  auto& minish = data_->source_world_sheet_pixels[4][0x20];
  dungeon = before;
  minish.assign(4096, 2);
  const auto visible = minish;
  auto a = before;
  auto b = before;
  a[0] = 5;
  b[0] = 7;
  state_.oosg_edit_world = World::kDungeon;
  auto plan = PlanPixelIndexReplacement(state_, {{0x20, 0}, {0x21, 0}},
                                        {{0x20, a}, {0x21, b}});
  ASSERT_TRUE(plan.ok()) << plan.status();
  const auto& store = data_->sheet_store;
  const auto initial = store.pixels();
  size_t seen = 0;
  auto fail_second = [&](size_t count) {
    seen = count;
    return count == 2 ? absl::InternalError("injected") : absl::OkStatus();
  };
  EXPECT_FALSE(ExecutePixelIndexPlan(state_, *plan, PixelIndexExecution::kApply,
                                     fail_second)
                   .ok());
  EXPECT_EQ(seen, 2u);
  EXPECT_EQ(store.pixels(), initial);
  EXPECT_EQ(dungeon, before);
  EXPECT_TRUE(state_.modified_sheets.empty());
  EXPECT_FALSE(undo_.CanUndo());
  ASSERT_TRUE(ApplyPixelIndexPlan(state_, undo_, *plan).ok());
  EXPECT_EQ(undo_.UndoStackSize(), 1u);
  ASSERT_EQ(dungeon, a);
  ASSERT_EQ(store.Sheet(0x21)[0], 7);
  state_.oosg_edit_world = World::kMinish;
  ASSERT_TRUE(LoadOosgWorldIntoEditor(state_, 0x20, World::kMinish).ok());
  seen = 0;
  EXPECT_FALSE(ExecutePixelIndexPlan(state_, *plan, PixelIndexExecution::kUndo,
                                     fail_second)
                   .ok());
  ASSERT_EQ(seen, 2u);
  EXPECT_EQ(dungeon, a);
  EXPECT_EQ(store.Sheet(0x21)[0], 7);
  EXPECT_EQ(Pixels(), visible);
  ASSERT_TRUE(undo_.Undo().ok());
  EXPECT_EQ(dungeon, before);
  EXPECT_EQ(store.Sheet(0x21)[0], 1);
  EXPECT_EQ(Pixels(), visible);
  ASSERT_TRUE(undo_.Redo().ok());
  EXPECT_EQ(dungeon, a);
  EXPECT_EQ(store.Sheet(0x21)[0], 7);
  EXPECT_EQ(minish, visible);
  EXPECT_EQ(Pixels(), visible);
}

TEST_F(CatalogTileBrowserTest, PaletteChangeDropsBothSheetReviews) {
  DrawAndCountColor(0);
  ASSERT_TRUE(browser_.copy_palette);
  const auto before = Pixels();
  browser_.placement.emplace();
  browser_.pending.emplace();
  std::vector<SDL_Color> colors(8, SDL_Color{0, 0, 0, 255});
  colors[1] = {0, 248, 0, 255};
  data_->gfx_bitmaps[0x20].SetPalette(colors);
  DrawAndCountColor(0);
  EXPECT_FALSE(browser_.placement);
  EXPECT_FALSE(browser_.pending);
  EXPECT_EQ(browser_.status,
            "Destination colors changed. Preview the copy again.");
  EXPECT_EQ(Pixels(), before);
  EXPECT_FALSE(undo_.CanUndo());
}

TEST_F(CatalogTileBrowserTest, SwitchingDestinationOwnerDiscardsPendingCopy) {
  auto plan =
      PreviewCatalogTileTransfer(0x20, std::vector<uint8_t>(4096, 0),
                                 browser_.sources[0].indexed_pixels, {0}, 0);
  ASSERT_TRUE(plan.ok());
  browser_.pending = *plan;
  // This preview belongs to a prior session, even if its pixels were identical.
  browser_.destination_owner = nullptr;
  DrawAndCountColor(IM_COL32(248, 0, 0, 255));
  EXPECT_FALSE(browser_.pending);
  EXPECT_TRUE(state_.modified_sheets.empty());
}

TEST_F(CatalogTileBrowserTest,
       FailedLoadRetainsLoadedLibrarySelectionAndCandidate) {
  browser_.loaded_path = "retained.catalog.json";
  browser_.selected = {2, 3};
  browser_.object_pending.emplace();
  const auto status =
      LoadCatalogTileBrowser(browser_, "missing-yaze-catalog.json");
  EXPECT_FALSE(status.ok());
  ASSERT_EQ(browser_.sources.size(), 1u);
  EXPECT_EQ(browser_.loaded_path, "retained.catalog.json");
  EXPECT_EQ(browser_.source, 0);
  EXPECT_EQ(browser_.selected, (std::set<int>{2, 3}));
  EXPECT_TRUE(browser_.object_pending);
  EXPECT_NE(browser_.status.find("previous library retained"),
            std::string::npos);
}

TEST_F(CatalogTileBrowserTest, ThumbnailSelectionSurvivesLayoutAndFiltering) {
  ImGui::GetStyle().FontScaleMain = 1.15f;
  auto& io = ImGui::GetIO();
  auto prototype = browser_.sources.front();
  prototype.palette = {0, 0x1f, 0, 0, 0, 0, 0, 0};
  browser_.sources.clear();
  for (int i = 0; i < 157; ++i) {
    auto item = prototype;
    item.id = "fixture-" + std::to_string(i);
    item.title = "Object " + std::to_string(i);
    item.group = i % 2 ? "Hill" : "Vale";
    browser_.sources.push_back(std::move(item));
  }
  browser_.show_thumbnails = true;
  const auto before = data_->graphics_buffer;
  auto press = [&](float width, int index) {
    host_width_ = width;
    DrawAndCountColor(0);
    DrawAndCountColor(0);
    const auto widgets = gui::WidgetIdRegistry::Instance().GetAllWidgets();
    const auto target =
        std::find_if(widgets.begin(), widgets.end(), [&](const auto& entry) {
          return entry.second.label == browser_.sources[index].title;
        });
    ASSERT_NE(target, widgets.end());
    const auto& b = target->second.bounds;
    ASSERT_TRUE(target->second.visible && b.valid);
    EXPECT_GE(b.min_x, 20.f);
    EXPECT_LE(b.max_x, 20.f + width);
    ASSERT_TRUE(browser_.thumbnails.contains(index));
    EXPECT_GT(browser_.thumbnails.at(index).width, 0);
    EXPECT_LT(browser_.thumbnails.size(), browser_.sources.size());
    io.AddMousePosEvent((b.min_x + b.max_x) / 2, (b.min_y + b.max_y) / 2);
    DrawAndCountColor(0);
    io.AddMouseButtonEvent(0, true);
    DrawAndCountColor(0);
    io.AddMouseButtonEvent(0, false);
    DrawAndCountColor(0);
    EXPECT_EQ(browser_.source, index);
    EXPECT_TRUE(browser_.selected.empty());
    EXPECT_EQ(browser_.palette, -3);
    EXPECT_EQ(data_->graphics_buffer, before);
    EXPECT_TRUE(state_.modified_sheets.empty());
  };
  browser_.selected = {1, 3};
  ASSERT_NO_FATAL_FAILURE(press(340, 1));
  browser_.group_filter = "Vale";
  ASSERT_NO_FATAL_FAILURE(press(900, 4));
  browser_.search = "no-such-object";
  DrawAndCountColor(0);
  EXPECT_EQ(browser_.source, 4);
  EXPECT_EQ(data_->graphics_buffer, before);
}

TEST_F(CatalogTileBrowserTest, FailedFocusDoesNotSelectFromRetainedShelf) {
  ImGui::GetStyle().FontScaleMain = 1.15f;
  browser_.loaded_path = "retained.catalog.json";
  browser_.path = "unfinished path";
  browser_.search = "sheet";
  DrawAndCountColor(0);
  browser_.selected = {2, 3};
  browser_.last_source_tile = 3;
  CatalogTileBrowserFocusRequest request;
  request.catalog_path = "missing-yaze-catalog.json";
  request.asset_id_or_name = browser_.sources.front().id;
  request.search = "source";
  RequestCatalogTileBrowserFocus(request);
  DrawAndCountColor(0);
  EXPECT_FALSE(HasCatalogTileBrowserFocusRequest());
  EXPECT_EQ(browser_.loaded_path, "retained.catalog.json");
  EXPECT_EQ(browser_.path, "unfinished path");
  EXPECT_EQ(browser_.search, "sheet");
  EXPECT_EQ(browser_.selected, (std::set<int>{2, 3}));
  EXPECT_EQ(browser_.last_source_tile, 3);
  EXPECT_NE(browser_.status.find("previous library retained"),
            std::string::npos);
  // The same target in the active library should still accept focus.
  request.catalog_path = browser_.loaded_path;
  RequestCatalogTileBrowserFocus(request);
  DrawAndCountColor(0);
  EXPECT_EQ(browser_.search, "source");
  EXPECT_TRUE(browser_.selected.empty());
  EXPECT_EQ(browser_.last_source_tile, -1);
  EXPECT_TRUE(state_.modified_sheets.empty());
}

TEST_F(CatalogTileBrowserTest, SheetDragIncludesReleaseAndRetainsSingleClicks) {
  ImGui::GetStyle().FontScaleMain = 1.15f;
  auto& io = ImGui::GetIO();
  io.DisplaySize.y = 4800;
  host_height_ = 4700;
  const auto before = Pixels();
  DrawAndCountColor(0);
  DrawAndCountColor(0);
  const auto widgets = gui::WidgetIdRegistry::Instance().GetAllWidgets();
  const auto source = std::find_if(
      widgets.begin(), widgets.end(),
      [](const auto& e) { return e.second.label == "CatalogSourcePixels"; });
  ASSERT_NE(source, widgets.end());
  ASSERT_TRUE(source->second.visible && source->second.bounds.valid);
  EXPECT_TRUE(HasWidget("CatalogDestinationPixels"));
  const auto bounds = source->second.bounds;
  const float size = (bounds.max_x - bounds.min_x) / 16.f;
  const auto gesture = [&](int from, int to, bool intermediate,
                           float jitter = 0.f) {
    const auto point = [&](int id, float dx = 0.f) {
      io.AddMousePosEvent(bounds.min_x + (id % 16 + .5f) * size + dx,
                          bounds.min_y + (id / 16 + .5f) * size);
    };
    point(from);
    DrawAndCountColor(0);
    io.AddMouseButtonEvent(0, true);
    DrawAndCountColor(0);
    if (intermediate) {
      point(1);
      DrawAndCountColor(0);
    }
    point(to, jitter);
    io.AddMouseButtonEvent(0, false);
    DrawAndCountColor(0);
    EXPECT_EQ(browser_.drag_start, -1);
  };
  const std::set<int> rectangle{0, 1, 16, 17};
  gesture(0, 17, false);
  EXPECT_EQ(browser_.selected, rectangle);
  gesture(17, 0, false);
  EXPECT_EQ(browser_.selected, rectangle);
  gesture(0, 17, true);
  EXPECT_EQ(browser_.selected, rectangle);
  gesture(0, 0, false);
  EXPECT_EQ(browser_.selected, (std::set<int>{1, 16, 17}));
  gesture(0, 64, false);
  EXPECT_EQ(browser_.selected, rectangle);
  // Clear must forget the previous range anchor. Shift-click first
  // selects one tile, then extends from that fresh anchor even with jitter.
  ASSERT_EQ(browser_.last_source_tile, 0);
  ClickWidget("Clear selection");
  ASSERT_TRUE(browser_.selected.empty());
  EXPECT_EQ(browser_.last_source_tile, -1);
  io.AddKeyEvent(ImGuiMod_Shift, true);
  DrawAndCountColor(0);
  ASSERT_TRUE(io.KeyShift);
  gesture(17, 17, false);
  EXPECT_EQ(browser_.selected, (std::set<int>{17}));
  ASSERT_GT(io.MouseDragThreshold, 2.f);
  gesture(20, 20, false, 2.f);
  EXPECT_EQ(browser_.selected, (std::set<int>{17, 18, 19, 20}));
  io.AddKeyEvent(ImGuiMod_Shift, false);
  DrawAndCountColor(0);
  EXPECT_EQ(Pixels(), before);
  EXPECT_FALSE(undo_.CanUndo());
}

TEST_F(CatalogTileBrowserTest, CropFitsBackingPixelsAndPicksLastTile) {
  ImGui::GetStyle().FontScaleMain = 1.15f;
  auto& io = ImGui::GetIO();
  io.DisplaySize.y = 4800;
  host_height_ = 4700;
  const auto before = Pixels();
  for (float backing : {1.f, 2.f}) {
    SCOPED_TRACE(backing);
    io.DisplayFramebufferScale = {backing, backing};
    for (float width : {320.f, 375.f, 480.f, 950.f}) {
      SCOPED_TRACE(width);
      host_width_ = width;
      DrawAndCountColor(0);
      DrawAndCountColor(0);
      DrawAndCountColor(0);
      const auto widgets = gui::WidgetIdRegistry::Instance().GetAllWidgets();
      const auto asset =
          std::find_if(widgets.begin(), widgets.end(), [](const auto& w) {
            return w.second.label == "Logical asset pixels";
          });
      ASSERT_NE(asset, widgets.end());
      const auto& box = asset->second.bounds;
      ASSERT_TRUE(browser_.asset_preview);
      const auto& image = *browser_.asset_preview;
      auto* child = ImGui::FindWindowByName(asset->second.window_name.c_str());
      ASSERT_NE(child, nullptr);
      ASSERT_NE(child->Viewport, nullptr);
      ASSERT_FLOAT_EQ(child->Viewport->FramebufferScale.x, backing);
      const float scale = (box.max_x - box.min_x) / image.width;
      EXPECT_GE(scale, 1.f);
      EXPECT_LE(scale, 4.f);
      if (width == 950.f)
        EXPECT_FLOAT_EQ(scale, 4.f);
      EXPECT_FLOAT_EQ(scale * backing, static_cast<int>(scale * backing));
      EXPECT_FLOAT_EQ(box.max_y - box.min_y, image.height * scale);
      EXPECT_FALSE(child->ScrollbarX);
      EXPECT_FALSE(child->ScrollbarY);
      const ImVec2 last(box.max_x - scale * 4, box.max_y - scale * 4);
      ASSERT_TRUE(child->InnerClipRect.Contains(last));
      io.AddMousePosEvent(last.x, last.y);
      DrawAndCountColor(0);
      io.AddMouseButtonEvent(0, true);
      DrawAndCountColor(0);
      io.AddMouseButtonEvent(0, false);
      DrawAndCountColor(0);
      EXPECT_EQ(browser_.art_selection,
                (CatalogArtRect{image.width - 8, image.height - 8, 8, 8}));
      EXPECT_EQ(Pixels(), before);
      EXPECT_FALSE(undo_.CanUndo());
    }
  }
}

TEST_F(CatalogTileBrowserTest, CropIncludesLastMouseSampleOnRelease) {
  ImGui::GetStyle().FontScaleMain = 1.15f;
  BindTwoPageArch();
  const auto before = Pixels();
  DrawAndCountColor(0);
  DrawAndCountColor(0);
  ASSERT_TRUE(browser_.asset_preview);
  ASSERT_EQ(browser_.asset_preview->width, 16);
  const auto widgets = gui::WidgetIdRegistry::Instance().GetAllWidgets();
  const auto canvas =
      std::find_if(widgets.begin(), widgets.end(), [](const auto& entry) {
        return entry.second.label == "Logical asset pixels";
      });
  ASSERT_NE(canvas, widgets.end());
  const auto bounds = canvas->second.bounds;
  const float quarter = (bounds.max_x - bounds.min_x) / 4;
  const float left = bounds.min_x + quarter;
  const float right = bounds.max_x - quarter;
  const float y = (bounds.min_y + bounds.max_y) / 2;
  auto& io = ImGui::GetIO();
  auto drag = [&](float start, float end, bool held) {
    io.AddMousePosEvent(start, y);
    DrawAndCountColor(0);
    io.AddMouseButtonEvent(0, true);
    DrawAndCountColor(0);
    ASSERT_EQ(browser_.art_selection.width, 8);
    EXPECT_EQ(browser_.art_selection.x, start == left ? 0 : 8);
    io.AddMousePosEvent(end, y);
    if (held)
      DrawAndCountColor(0);
    io.AddMouseButtonEvent(0, false);
    DrawAndCountColor(0);
    EXPECT_EQ(browser_.art_drag_x, -1);
    EXPECT_EQ(browser_.art_drag_y, -1);
  };
  const CatalogArtRect both{0, 0, 16, 8};
  drag(left, right, true);
  EXPECT_EQ(browser_.art_selection, both);
  drag(left, right, false);
  EXPECT_EQ(browser_.art_selection, both);
  drag(right, left, false);
  EXPECT_EQ(browser_.art_selection, both);
  drag(left, left, false);
  EXPECT_EQ(browser_.art_selection, (CatalogArtRect{0, 0, 8, 8}));
  drag(left, bounds.max_x + quarter, false);
  EXPECT_EQ(browser_.art_selection, (CatalogArtRect{0, 0, 8, 8}));
  EXPECT_EQ(Pixels(), before);
  EXPECT_FALSE(undo_.CanUndo());
}

TEST_F(CatalogTileBrowserTest,
       CompleteMultiPageAssetUsesOwnColorsAndRegistersControls) {
  BindTwoPageArch();
  DrawAndCountColor(IM_COL32(0, 255, 0, 255));
  EXPECT_GT(DrawAndCountColor(IM_COL32(0, 255, 0, 255)), 10);
  ASSERT_TRUE(browser_.asset_preview);
  EXPECT_EQ(browser_.asset_preview->width, 16);
  EXPECT_EQ(browser_.asset_preview->indexed_pixels[0], 2);
  EXPECT_EQ(browser_.asset_preview->indexed_pixels[8], 3);
  EXPECT_EQ(browser_.art_selection.width, 16);
  EXPECT_TRUE(HasWidget("Logical asset pixels"));
  EXPECT_TRUE(HasWidget("Select whole asset"));
  EXPECT_TRUE(HasWidget("Try on selected object"));
  EXPECT_TRUE(HasWidget("Group"));
  EXPECT_TRUE(HasWidget("Category"));
  EXPECT_FALSE(state_.HasUnsavedChanges());
  EXPECT_FALSE(undo_.CanUndo());
}

TEST_F(CatalogTileBrowserTest,
       TryRendersDetachedOnceAndCancelPreservesDestination) {
  BindObjectArt();
  const auto before = Pixels();
  const auto revision = data_->sheet_store.Revision(0x20);
  ASSERT_TRUE(TryCatalogArtOnObject(browser_, state_).ok());
  EXPECT_EQ(render_count_, 1);
  ASSERT_TRUE(browser_.object_pending);
  EXPECT_EQ(last_overrides_.at(0x20)[40], 3);
  EXPECT_EQ(Pixels(), before);
  EXPECT_EQ(data_->sheet_store.Revision(0x20), revision);
  EXPECT_FALSE(state_.HasUnsavedChanges());
  EXPECT_FALSE(undo_.CanUndo());
  const auto resolved_after_try = resolve_count_;
  DrawAndCountColor(IM_COL32(0, 0, 255, 255));
  DrawAndCountColor(IM_COL32(0, 0, 255, 255));
  EXPECT_EQ(render_count_, 1);
  EXPECT_EQ(resolve_count_, resolved_after_try);
  EXPECT_TRUE(HasWidget("Apply imported art"));
  EXPECT_TRUE(HasWidget("Cancel imported art"));
  CancelCatalogArtPreview(browser_);
  EXPECT_FALSE(browser_.object_pending);
  EXPECT_FALSE(browser_.staged_bitmap.is_active());
  EXPECT_EQ(Pixels(), before);
  EXPECT_FALSE(undo_.CanUndo());
}

TEST_F(CatalogTileBrowserTest, ApplyUsesOneUndoAndKeepsDestinationPalette) {
  BindObjectArt();
  const auto before = Pixels();
  const auto* palette =
      platform::GetSurfacePalette(data_->gfx_bitmaps[0x20].surface());
  ASSERT_NE(palette, nullptr);
  const auto red = palette->colors[1];
  ASSERT_TRUE(TryCatalogArtOnObject(browser_, state_).ok());
  ASSERT_TRUE(ApplyCatalogArtToObject(browser_, state_, undo_).ok());
  EXPECT_EQ(undo_.UndoStackSize(), 1u);
  EXPECT_EQ(Pixels()[40], 3);
  EXPECT_FALSE(browser_.object_pending);
  EXPECT_EQ(palette->colors[1].r, red.r);
  EXPECT_EQ(palette->colors[1].g, red.g);
  EXPECT_EQ(palette->colors[1].b, red.b);
  ASSERT_TRUE(undo_.Undo().ok());
  EXPECT_EQ(Pixels(), before);
  ASSERT_TRUE(undo_.Redo().ok());
  EXPECT_EQ(Pixels()[40], 3);
}

TEST_F(CatalogTileBrowserTest,
       StoreContextAndLiveSourceChangesInvalidateCandidate) {
  BindObjectArt();
  ASSERT_TRUE(TryCatalogArtOnObject(browser_, state_).ok());
  data_->sheet_store.MarkAllSheetsChanged();
  EXPECT_FALSE(ValidateCatalogArtPreview(browser_, state_).ok());
  EXPECT_FALSE(browser_.object_pending);
  ASSERT_TRUE(TryCatalogArtOnObject(browser_, state_).ok());
  ++state_.source_context_revision;
  EXPECT_FALSE(ValidateCatalogArtPreview(browser_, state_).ok());
  EXPECT_FALSE(browser_.object_pending);
  ASSERT_TRUE(TryCatalogArtOnObject(browser_, state_).ok());
  ++preview_revision_;
  EXPECT_FALSE(ValidateCatalogArtPreview(browser_, state_).ok());
  EXPECT_FALSE(browser_.object_pending);
  ASSERT_TRUE(TryCatalogArtOnObject(browser_, state_).ok());
  live_source_->pattern_cells[0].hflip = true;
  EXPECT_FALSE(ValidateCatalogArtPreview(browser_, state_).ok());
  EXPECT_FALSE(browser_.object_pending);
  EXPECT_FALSE(undo_.CanUndo());
}

TEST_F(CatalogTileBrowserTest,
       CropChangeOversizeAndUnavailableRendererRefuseSafely) {
  BindObjectArt();
  ASSERT_TRUE(TryCatalogArtOnObject(browser_, state_).ok());
  browser_.art_selection.x = 8;
  EXPECT_FALSE(ValidateCatalogArtPreview(browser_, state_).ok());
  browser_.art_selection = {0, 0, 16, 8};
  const auto refused = TryCatalogArtOnObject(browser_, state_);
  EXPECT_FALSE(refused.ok());
  EXPECT_FALSE(browser_.object_pending);
  browser_.art_selection = {0, 0, 8, 8};
  state_.source_context->render_staged_preview = {};
  EXPECT_FALSE(TryCatalogArtOnObject(browser_, state_).ok());
  EXPECT_EQ(render_count_, 1);
  EXPECT_FALSE(undo_.CanUndo());
  EXPECT_EQ(Pixels(), std::vector<uint8_t>(4096, 1));
}

TEST_F(CatalogTileBrowserTest,
       KeyboardCropCommitsAlignedBoundsAndDiscardsCandidate) {
  BindObjectArt();
  auto& source = browser_.sources.front();
  source.pixel_width = source.pixel_height = 16;
  source.assembly = {{0, 0, 0, 0}, {1, 0, 0, 1}, {0, 1, 0, 16}, {1, 1, 0, 17}};
  live_source_->pattern_width = live_source_->pattern_height = 16;
  live_source_->targets.resize(4);
  for (int i = 0; i < 4; ++i) {
    live_source_->targets[i].sheet_id = 0x20;
    live_source_->targets[i].tile_index = 5 + i;
  }
  live_source_->pattern_cells = {{0, 0, 0}, {1, 0, 1}, {0, 1, 2}, {1, 1, 3}};
  state_.source_context = *live_source_;
  DrawAndCountColor(0);
  DrawAndCountColor(0);
  ASSERT_TRUE(TryCatalogArtOnObject(browser_, state_).ok());
  ASSERT_TRUE(browser_.object_pending);
  EnterWidgetValue("Crop width (tiles)", "1");
  EXPECT_EQ(browser_.art_selection.width, 8);
  EXPECT_EQ(browser_.art_selection.height, 16);
  EXPECT_FALSE(browser_.object_pending);
  EXPECT_FALSE(browser_.staged_bitmap.is_active());
  EnterWidgetValue("Crop X (tiles)", "999");
  EnterWidgetValue("Crop height (tiles)", "0");
  EnterWidgetValue("Crop Y (tiles)", "999");
  EnterWidgetValue("Crop width (tiles)", "999");
  EXPECT_EQ(browser_.art_selection.x, 8);
  EXPECT_EQ(browser_.art_selection.y, 8);
  EXPECT_EQ(browser_.art_selection.width, 8);
  EXPECT_EQ(browser_.art_selection.height, 8);
  EnterWidgetValue("Crop X (tiles)", "-5");
  EXPECT_EQ(browser_.art_selection.x, 0);
  EXPECT_EQ(render_count_, 1);
  EXPECT_EQ(Pixels(), std::vector<uint8_t>(4096, 1));
  EXPECT_FALSE(state_.HasUnsavedChanges());
  EXPECT_FALSE(undo_.CanUndo());
}

TEST_F(CatalogTileBrowserTest,
       MissingSourceColorsAndFourBppEightColorModesUseExplicitFallback) {
  browser_.palette = -3;
  DrawAndCountColor(0);
  EXPECT_EQ(browser_.palette, -1);
  BindObjectArt();
  auto& source = browser_.sources.front();
  source.bpp = 4;
  source.palette.resize(16);
  browser_.palette = -2;
  DrawAndCountColor(0);
  EXPECT_EQ(browser_.palette, -3);
  browser_.palette = 0;
  browser_.palettes.emplace_back();
  DrawAndCountColor(0);
  EXPECT_EQ(browser_.palette, -3);
  EXPECT_FALSE(state_.HasUnsavedChanges());
  EXPECT_FALSE(undo_.CanUndo());
}

TEST_F(CatalogTileBrowserTest, ReviewsEveryChangedTileBeforeReplacement) {
  ImGui::GetIO().DisplaySize.y = 3600;
  host_height_ = 3500;
  browser_.sources[0].indexed_pixels.assign(4096, 3);
  browser_.selected = {0, 63};
  const auto before = Pixels();
  const auto enabled = [](const char* label) {
    const auto widgets = gui::WidgetIdRegistry::Instance().GetAllWidgets();
    return std::any_of(widgets.begin(), widgets.end(), [&](const auto& item) {
      return item.second.label == label && item.second.enabled;
    });
  };
  DrawAndCountColor(0);
  DrawAndCountColor(0);
  copy_clip_right_ = 410;
  ClickWidget("Preview tile copy");
  ASSERT_TRUE(browser_.pending);
  ASSERT_EQ(browser_.pending->changed_tiles, (std::vector<int>{0, 63}));
  EXPECT_TRUE(browser_.page_review.visible[0]);
  EXPECT_FALSE(browser_.page_review.visible[63]);
  EXPECT_FALSE(enabled("Replace tile art"));
  EXPECT_TRUE(enabled("Cancel copy"));
  EXPECT_EQ(Pixels(), before);
  EXPECT_FALSE(undo_.CanUndo());
  copy_clip_right_ = 0;
  DrawAndCountColor(0);
  EXPECT_TRUE(browser_.page_review.visible[63]);
  EXPECT_FALSE(enabled("Replace tile art"));
  DrawAndCountColor(0);
  EXPECT_TRUE(enabled("Replace tile art"));
  ClickWidget("Cancel copy");
  ASSERT_FALSE(browser_.pending);
  EXPECT_EQ(Pixels(), before);
  copy_clip_right_ = 410;
  ClickWidget("Preview tile copy");
  ASSERT_TRUE(browser_.pending);
  EXPECT_FALSE(enabled("Replace tile art"));
  copy_clip_right_ = 0;
  DrawAndCountColor(0);
  DrawAndCountColor(0);
  const auto after = browser_.pending->after_pixels;
  ClickWidget("Replace tile art");
  EXPECT_FALSE(browser_.pending);
  EXPECT_EQ(Pixels(), after);
  ASSERT_EQ(undo_.UndoStackSize(), 1u);
  ASSERT_TRUE(undo_.Undo().ok());
  EXPECT_EQ(Pixels(), before);
  ASSERT_TRUE(undo_.Redo().ok());
  EXPECT_EQ(Pixels(), after);
}

TEST_F(CatalogTileBrowserTest, GridFiltersStayReachableWhileTyping) {
  ImGui::GetStyle().FontScaleMain = 1.15f;
  auto& io = ImGui::GetIO();
  io.DisplaySize.y = 4800;
  host_height_ = 4700;
  browser_.show_thumbnails = true;
  const auto before = Pixels();
  const auto field_bounds = [](const char* label) {
    const auto widgets = gui::WidgetIdRegistry::Instance().GetAllWidgets();
    for (const auto& [id, widget] : widgets) {
      if (widget.label == label && widget.visible) {
        const auto& clip =
            ImGui::FindWindowByName("Catalog browser host")->InnerClipRect;
        EXPECT_GE(widget.bounds.min_x, clip.Min.x) << label;
        EXPECT_LE(widget.bounds.max_x, clip.Max.x) << label;
        return ImVec2(widget.bounds.max_x, widget.bounds.min_y);
      }
    }
    ADD_FAILURE() << "Missing visible control " << label;
    return ImVec2(-1, -1);
  };
  for (float width : {220.f, 320.f, 480.f, 950.f}) {
    SCOPED_TRACE(width);
    host_width_ = width;
    DrawAndCountColor(0);
    DrawAndCountColor(0);
    const auto empty = field_bounds("Filter sources");
    const auto grid = field_bounds("Source sheet");
    ClickWidget("Filter sources");
    io.AddInputCharactersUTF8("s");
    DrawAndCountColor(0);
    ASSERT_EQ(browser_.search, "s");
    field_bounds("Clear source search");
    field_bounds("Clear catalog filters");
    EXPECT_FLOAT_EQ(empty.x, field_bounds("Filter sources").x);
    EXPECT_FLOAT_EQ(grid.y, field_bounds("Source sheet").y);
    ClickWidget("Clear source search");
    EXPECT_TRUE(browser_.search.empty());
    browser_.search = "sheet";
    browser_.palette_search = "blue";
    DrawAndCountColor(0);
    for (const auto* label :
         {"Resource kind", "Group", "Category", "Filter palettes",
          "Clear palette search", "Preview colors"})
      field_bounds(label);
    ClickWidget("Clear catalog filters");
    EXPECT_FALSE(HasActiveCatalogFilters(browser_));
    EXPECT_EQ(browser_.palette_search, "blue");
    ClickWidget("Clear palette search");
    EXPECT_TRUE(browser_.palette_search.empty());
    EXPECT_EQ(Pixels(), before);
    EXPECT_FALSE(undo_.CanUndo());
  }
}

TEST_F(CatalogTileBrowserTest, SelectionAndCancelFitCatalogWidth) {
  ImGui::GetStyle().FontScaleMain = 1.15f;
  ImGui::GetIO().DisplaySize.y = 4800;
  host_height_ = 4700;
  BindObjectArt();
  const auto before = Pixels();
  const auto check_pair = [&](const char* first, const char* second) {
    const auto* host = ImGui::FindWindowByName("Catalog browser host");
    ASSERT_NE(host, nullptr);
    const auto widgets = gui::WidgetIdRegistry::Instance().GetAllWidgets();
    const auto find_label = [&](const char* label) {
      return std::find_if(
          widgets.begin(), widgets.end(),
          [&](const auto& entry) { return entry.second.label == label; });
    };
    const auto a = find_label(first);
    const auto b = find_label(second);
    ASSERT_NE(a, widgets.end()) << first;
    ASSERT_NE(b, widgets.end()) << second;
    const auto& left = a->second.bounds;
    const auto& right = b->second.bounds;
    EXPECT_GE(right.min_x, host->InnerClipRect.Min.x);
    EXPECT_LE(right.max_x, host->InnerClipRect.Max.x) << second;
    if (host_width_ < 300)
      EXPECT_GE(right.min_y, left.max_y);
    else
      EXPECT_FLOAT_EQ(right.min_y, left.min_y);
  };
  for (float width : {220.f, 950.f}) {
    SCOPED_TRACE(width);
    host_width_ = width;
    DrawAndCountColor(0);
    DrawAndCountColor(0);
    check_pair("Select whole sheet", "Clear selection");
    ClickWidget("Select whole sheet");
    ASSERT_EQ(browser_.selected.size(), 64u);
    ClickWidget("Clear selection");
    EXPECT_TRUE(browser_.selected.empty());
    ClickWidget("Try on selected object");
    ASSERT_TRUE(browser_.object_pending);
    check_pair("Apply imported art", "Cancel imported art");
    ClickWidget("Cancel imported art");
    EXPECT_FALSE(browser_.object_pending);
    EXPECT_EQ(Pixels(), before);
    EXPECT_FALSE(undo_.CanUndo());
  }
}

TEST_F(CatalogTileBrowserTest, RegisteredTryCancelAndApplyDriveTheActualUi) {
  BindObjectArt();
  const auto before = Pixels();
  DrawAndCountColor(0);
  DrawAndCountColor(0);
  ClickWidget("Try on selected object");
  ASSERT_TRUE(browser_.object_pending);
  EXPECT_EQ(render_count_, 1);
  EXPECT_EQ(Pixels(), before);
  const auto preview = std::find_if(
      context_->Windows.begin(), context_->Windows.end(),
      [](const auto* window) {
        return std::string(window->Name).find("/CatalogDetachedPreview_") !=
               std::string::npos;
      });
  ASSERT_NE(preview, context_->Windows.end());
  EXPECT_LE((*preview)->Size.y, 330.f);
  const float partial = (*preview)->WorkRect.Min.x + 9.f;
  ClickWidget("Cancel imported art");
  EXPECT_FALSE(browser_.object_pending);
  EXPECT_EQ(Pixels(), before);
  EXPECT_FALSE(undo_.CanUndo());
  ClickWidget("Try on selected object");
  ASSERT_TRUE(browser_.object_pending);
  const auto enabled = [] {
    const auto widgets = gui::WidgetIdRegistry::Instance().GetAllWidgets();
    return std::any_of(widgets.begin(), widgets.end(), [](const auto& item) {
      return item.second.label == "Apply imported art" && item.second.enabled;
    });
  };
  ASSERT_TRUE(HasWidget("Apply imported art"));
  EXPECT_FALSE(enabled());
  EXPECT_EQ(browser_.staged_visible_frame, -1);
  ::testing::NiceMock<yaze::test::MockRenderer> renderer;
  auto& arena = gfx::Arena::Get();
  auto& image = browser_.staged_bitmap;
  image.set_texture(renderer.CreateTexture(image.width(), image.height()));
  arena.QueueTextureCommand(gfx::Arena::TextureCommandType::UPDATE, &image);
  DrawAndCountColor(0);  // Fixture clears the upload queue after each frame.
  EXPECT_EQ(browser_.staged_visible_frame, -1);
  EXPECT_FALSE(enabled());
  copy_clip_right_ = partial;
  DrawAndCountColor(0);
  DrawAndCountColor(0);
  EXPECT_EQ(browser_.staged_visible_frame, -1);
  EXPECT_FALSE(enabled());
  EXPECT_EQ(Pixels(), before);
  EXPECT_FALSE(undo_.CanUndo());
  copy_clip_right_ = 0;
  DrawAndCountColor(0);
  EXPECT_GE(browser_.staged_visible_frame, 0);
  EXPECT_FALSE(enabled());
  DrawAndCountColor(0);
  EXPECT_TRUE(enabled());
  const auto original_texture = image.texture();
  const auto generation = image.generation();
  ::testing::NiceMock<yaze::test::MockRenderer> replacement;
  image.set_texture(replacement.CreateTexture(image.width(), image.height()));
  EXPECT_NE(image.texture(), original_texture);
  EXPECT_EQ(image.generation(), generation);
  DrawAndCountColor(0);
  EXPECT_FALSE(enabled());
  EXPECT_EQ(Pixels(), before);
  image.set_texture(original_texture);
  DrawAndCountColor(0);
  EXPECT_FALSE(enabled());
  DrawAndCountColor(0);
  EXPECT_TRUE(enabled());
  ClickWidget("Apply imported art");
  if (browser_.object_pending)
    image.set_texture(nullptr);
  arena.DrainRetiredBitmaps(&renderer);
  EXPECT_FALSE(browser_.object_pending);
  EXPECT_EQ(Pixels()[40], 3);
  EXPECT_EQ(undo_.UndoStackSize(), 1u);
  ASSERT_TRUE(undo_.Undo().ok());
  EXPECT_EQ(Pixels(), before);
}

TEST_F(CatalogTileBrowserTest, RendererFailureLeavesNoCandidateOrPixelChanges) {
  BindObjectArt();
  state_.source_context->render_staged_preview =
      [](const std::map<uint16_t, std::vector<uint8_t>>&)
      -> absl::StatusOr<usage_preview::PreviewImage> {
    return absl::FailedPreconditionError("Fixture renderer refused");
  };
  const auto status = TryCatalogArtOnObject(browser_, state_);
  EXPECT_EQ(status.code(), absl::StatusCode::kFailedPrecondition);
  EXPECT_EQ(status.message(), "Fixture renderer refused");
  EXPECT_FALSE(browser_.object_pending);
  EXPECT_FALSE(browser_.staged_bitmap.is_active());
  EXPECT_FALSE(state_.HasUnsavedChanges());
  EXPECT_FALSE(undo_.CanUndo());
  EXPECT_EQ(Pixels(), std::vector<uint8_t>(4096, 1));
}

TEST_F(CatalogTileBrowserTest,
       ConvertTo3bppButtonInvokesImageImportAt3bppAndRendersLinks) {
  BindObjectArt();
  auto& src = browser_.sources[0];
  src.bpp = 4;
  src.palette.resize(16);
  src.status = "approved";
  src.linked_maps.push_back({0x2A, "0x2A", "Coastal Village"});
  src.linked_rooms.push_back({0x10B, "0x10B", "Sanctuary"});
  src.linked_sprites.push_back({0x41, "0x41", "Guard"});
  src.linked_sheets.push_back({0x20, "0x20", "Wall Tiles"});
  src.planning_targets.push_back("overworld:0x2A");

  int imported_bpp = 0;
  std::string imported_label;
  browser_.open_png_in_image_import = [&](util::PngImage png,
                                          const std::string& label, int bpp) {
    imported_bpp = bpp;
    imported_label = label;
    EXPECT_GT(png.width, 0);
    EXPECT_GT(png.height, 0);
  };

  DrawAndCountColor(0);
  EXPECT_TRUE(HasWidget("Convert to 3bpp (Image Import)"));
  ClickWidget("Convert to 3bpp (Image Import)");
  EXPECT_EQ(imported_bpp, 3);
  EXPECT_NE(imported_label.find("(3bpp)"), std::string::npos);
}

TEST(CatalogSourceReviewTest, PlaceRequiresVisibleMatchingPreview) {
  CatalogDropReview drop;
  drop.preview_valid = true;
  drop.fingerprint.plan = 42;
  CatalogPreviewReceipt receipt;
  receipt.Observe(drop, false, 1);
  EXPECT_FALSE(receipt.Ready(drop, true, 2));
  receipt.Observe(drop, true, 2);
  EXPECT_FALSE(receipt.Ready(drop, true, 2));
  EXPECT_FALSE(receipt.Ready(drop, false, 3));
  receipt.Observe(drop, false, 3);  // Scrolled down to the Place button.
  EXPECT_TRUE(receipt.Ready(drop, true, 3));
  auto changed = drop;
  changed.fingerprint.plan = 43;
  EXPECT_FALSE(receipt.Ready(changed, true, 3));
  changed = drop;
  ++changed.fingerprint.destination;
  EXPECT_FALSE(receipt.Ready(changed, true, 3));
  changed = drop;
  ++changed.fingerprint.art;
  EXPECT_FALSE(receipt.Ready(changed, true, 3));
  changed = drop;
  ++changed.fingerprint.anchor_x;
  EXPECT_FALSE(receipt.Ready(changed, true, 3));
  drop.blocked = "No exact reuse";
  EXPECT_FALSE(receipt.Ready(drop, true, 3));
  drop.blocked.reset();
  drop.preview_valid = false;
  EXPECT_FALSE(receipt.Ready(drop, true, 3));
  receipt = {};
  drop.preview_valid = true;
  EXPECT_FALSE(receipt.Ready(drop, true, 4));
}

TEST(CatalogSourceReviewTest, FullImageMustMatchTheReviewedTexture) {
  CatalogDropReview drop;
  drop.preview_valid = true;
  drop.fingerprint.plan = 74;
  CatalogPreviewReceipt receipt;
  int first = 1, second = 2;
  const auto visible = [](ImVec2 lo, ImVec2 hi) {
    return CatalogPreviewReceipt::FullyShown({10, 20}, {90, 80}, lo, hi);
  };
  EXPECT_FALSE(visible({0, 0}, {90, 21}));
  EXPECT_FALSE(visible({11, 20}, {90, 80}));
  EXPECT_FALSE(visible({10, 21}, {90, 80}));
  EXPECT_FALSE(visible({10, 20}, {89, 80}));
  EXPECT_FALSE(visible({10, 20}, {90, 79}));
  EXPECT_TRUE(visible({10, 20}, {90, 80}));
  receipt.Observe(drop, true, 2, &first, 5);
  EXPECT_FALSE(receipt.Ready(drop, true, 2, &first, 5));
  EXPECT_TRUE(receipt.Ready(drop, true, 3, &first, 5));
  EXPECT_FALSE(receipt.Ready(drop, true, 3, &first, 6));
  EXPECT_FALSE(receipt.Ready(drop, true, 3, &second, 5));
  receipt.Observe(drop, false, 3, &second, 5);
  EXPECT_FALSE(receipt.Ready(drop, true, 4, &second, 5));
  receipt.Observe(drop, true, 4, &second, 5);
  EXPECT_FALSE(receipt.Ready(drop, false, 5, &second, 5));
  receipt.Observe(drop, false, 5, &second, 5);
  EXPECT_TRUE(receipt.Ready(drop, true, 5, &second, 5));
}

TEST(CatalogSourceReviewTest, ChecksSharedArtOnPhysicalPages) {
  ProjectGraphicsImportContext anchor;
  const gfx::TileInfo part(1, 2, false, false, false);
  anchor.definitions.emplace_back(part, part, part, part);
  anchor.character_sources = {"Unused", "Sheet $10 +01 3bpp"};
  anchor.characters.resize(2);
  auto page = anchor;
  page.character_sources[0] = "Edited";
  page.characters[0][4] = 1;
  page.palette[31] = 2;
  page.palette[48] = 3;
  EXPECT_TRUE(CatalogTileMatchesPage(anchor, page, 0));
  EXPECT_FALSE(CatalogTileMatchesPage(anchor, page, 1));
  for (int i = 32; i < 48; ++i) {
    page.palette[i] = 1;
    EXPECT_FALSE(CatalogTileMatchesPage(anchor, page, 0));
    page.palette[i] = 0;
  }
  page.characters[1][63] = 7;
  EXPECT_FALSE(CatalogTileMatchesPage(anchor, page, 0));
  page = anchor;
  page.character_sources[1] = "Sheet $11 +01 3bpp";
  EXPECT_FALSE(CatalogTileMatchesPage(anchor, page, 0));
  page.character_sources.clear();
  EXPECT_FALSE(CatalogTileMatchesPage(anchor, page, 0));
  for (int q = 0; q < 4; ++q) {
    page = anchor;
    zelda3::MutableTile16QuadrantInfo(page.definitions[0], q).palette_ = 3;
    EXPECT_FALSE(CatalogTileMatchesPage(anchor, page, 0));
  }
}

TEST(CatalogSourceReviewTest, PageCopyRequiresExactPhysicalPage) {
  const char* path = std::getenv("YAZE_TEST_PLAN_ART_CATALOG");
  if (!path)
    GTEST_SKIP() << "No private catalog";
  const auto pages = LoadCatalogSheetSources(path);
  ASSERT_TRUE(pages.ok()) << pages.status();
  ASSERT_FALSE(pages->empty());
  gui::CatalogArtDragPayload drag{};
  {
    CatalogTileBrowserState browser;
    ASSERT_TRUE(LoadCatalogTileBrowser(browser, path).ok());
    ASSERT_TRUE(browser.asset_preview);
    ASSERT_FALSE(browser.asset_cache_id.empty());
    ASSERT_LT(browser.loaded_path.size(), sizeof(drag.catalog_path));
    ASSERT_LT(browser.asset_cache_id.size(), sizeof(drag.source_id));
    std::copy(browser.loaded_path.begin(), browser.loaded_path.end(),
              drag.catalog_path);
    std::copy(browser.asset_cache_id.begin(), browser.asset_cache_id.end(),
              drag.source_id);
    EXPECT_FALSE(LoadedCatalogDragPreview(drag).ok());
    drag.browser_state = &browser;
    ASSERT_TRUE(LoadedCatalogDragPreview(drag).ok());
    drag.source_id[0] ^= 1;
    EXPECT_FALSE(LoadedCatalogDragPreview(drag).ok());
    drag.source_id[0] ^= 1;
  }
  EXPECT_FALSE(LoadedCatalogDragPreview(drag).ok());
  auto page = pages->front();
  ASSERT_EQ(page.indexed_pixels.size(), 4096u);
  auto check = [&] {
    return CheckCatalogCopySource(path, page, nullptr, {}, "", false, false);
  };
  ASSERT_TRUE(check().ok());
  page.indexed_pixels.back() ^= 1;
  EXPECT_FALSE(check().ok());
  page = pages->front();
  ++page.page;
  EXPECT_FALSE(check().ok());
  page = pages->front();
  page.palette.push_back(0);
  EXPECT_FALSE(check().ok());
}

TEST(CatalogSourceReviewTest, RechecksSheetWithUnchangedSizeAndTime) {
  const auto temp_dir =
      std::filesystem::temp_directory_path() /
      ("yaze_mcgfx_browser_" +
       std::to_string(
           std::chrono::steady_clock::now().time_since_epoch().count()));
  std::filesystem::create_directories(temp_dir);
  struct DirCleanup {
    std::filesystem::path dir;
    ~DirCleanup() {
      std::error_code ec;
      std::filesystem::remove_all(dir, ec);
    }
  } cleanup{temp_dir};

  // 32x16 sheet: columns [0..7] red, [8..15] green, [16..23] blue, [24..31] yellow.
  std::vector<uint8_t> rgba(32 * 16 * 4, 255);
  for (int y = 0; y < 16; ++y) {
    for (int x = 0; x < 32; ++x) {
      const size_t idx = (static_cast<size_t>(y) * 32 + x) * 4;
      if (x < 8) {
        rgba[idx + 0] = 240;
        rgba[idx + 1] = 20;
        rgba[idx + 2] = 20;
      } else if (x < 16) {
        rgba[idx + 0] = 20;
        rgba[idx + 1] = 220;
        rgba[idx + 2] = 20;
      } else if (x < 24) {
        rgba[idx + 0] = 20;
        rgba[idx + 1] = 40;
        rgba[idx + 2] = 240;
      } else {
        rgba[idx + 0] = 240;
        rgba[idx + 1] = 220;
        rgba[idx + 2] = 20;
      }
    }
  }
  const auto png = util::EncodeRgbaPng(32, 16, rgba);
  ASSERT_TRUE(png.ok()) << png.status();
  {
    std::ofstream png_out(temp_dir / "sheet.png", std::ios::binary);
    png_out.write(reinterpret_cast<const char*>(png->data()),
                  static_cast<std::streamsize>(png->size()));
  }

  const auto cat_path = (temp_dir / "dungeons_catalog.json").string();
  nlohmann::ordered_json doc = {
      {"schema_version", 1},
      {"catalog_type", "dungeons"},
      {"sheet_inventory", {{"sheet.png", {{"path", "sheet.png"}}}}},
      {"objects",
       {{{"id", "nudge_door"},
         {"source_sheet", "sheet.png"},
         {"category", "doors"},
         {"name", "Nudgeable Door"},
         {"bbox", {0, 0, 16, 16}},
         {"tile_dims", {2, 2}},
         {"symmetry_mode", "full"},
         {"alignment_note", "Aligned 8px tile block"}}}}};
  {
    std::ofstream cat_out(cat_path, std::ios::binary);
    cat_out << doc.dump(2) << "\n";
  }

  const auto sheet = temp_dir / "sheet.png";
  const auto time = std::filesystem::last_write_time(sheet);
  const auto size = std::filesystem::file_size(sheet);
  const auto sources = LoadCatalogSheetSources(cat_path);
  ASSERT_TRUE(sources.ok()) << sources.status();
  const auto hover = AssembleCatalogAsset(*sources, "nudge_door");
  ASSERT_TRUE(hover.ok()) << hover.status();
  const auto review = ReadCatalogAssetForReview(cat_path, "nudge_door");
  ASSERT_TRUE(review.ok()) << review.status();
  ASSERT_TRUE(review->rgba_source_loaded);
  EXPECT_EQ(review->rgba_pixels, hover->rgba_pixels);

  const auto check = [&] {
    return CheckCatalogCopySource(cat_path, sources->front(), &*review,
                                  {0, 0, 16, 16}, "full", false, false);
  };
  ASSERT_TRUE(check().ok());
  auto adjusted =
      BuildMcgfxAssetPreview(sources->front(), {8, 0, 16, 16}, "full");
  ASSERT_TRUE(adjusted.ok());
  EXPECT_TRUE(CheckCatalogCopySource(cat_path, sources->front(), &*adjusted,
                                     {8, 0, 16, 16}, "full", false, false)
                  .ok());
  EXPECT_FALSE(CheckCatalogCopySource(cat_path, sources->front(), &*review,
                                      {8, 0, 16, 16}, "full", false, false)
                   .ok());
  auto changed = doc;
  changed["objects"][0]["bbox"] = {16, 0, 16, 16};
  const auto catalog_time = std::filesystem::last_write_time(cat_path);
  std::ofstream(cat_path) << changed.dump(2);
  std::filesystem::last_write_time(cat_path, catalog_time);
  const auto moved = ReadCatalogAssetForReview(cat_path, "nudge_door");
  ASSERT_TRUE(moved.ok()) << moved.status();
  EXPECT_NE(moved->rgba_pixels, review->rgba_pixels);
  EXPECT_FALSE(check().ok());
  std::ofstream(cat_path) << doc.dump(2) << "\n";
  std::filesystem::last_write_time(cat_path, catalog_time);

  // An invalid same-length replacement must never authorize old pixels.
  {
    std::ofstream broken(sheet, std::ios::binary);
    broken << std::string(size, 'x');
  }
  std::filesystem::last_write_time(sheet, time);
  ASSERT_EQ(std::filesystem::file_size(sheet), size);
  EXPECT_FALSE(ReadCatalogAssetForReview(cat_path, "nudge_door").ok());
  EXPECT_FALSE(check().ok());
  {
    std::ofstream restored(sheet, std::ios::binary);
    restored.write(reinterpret_cast<const char*>(png->data()), png->size());
  }
  std::filesystem::last_write_time(sheet, time);
  const auto again = ReadCatalogAssetForReview(cat_path, "nudge_door");
  ASSERT_TRUE(again.ok()) << again.status();
  EXPECT_EQ(again->rgba_pixels, review->rgba_pixels);
  EXPECT_TRUE(check().ok());
}

TEST_F(CatalogTileBrowserTest,
       McgfxBrowserSupportsGridMirrorTogglesInteractiveNudgeAndSave) {
  const auto temp_dir =
      std::filesystem::temp_directory_path() /
      ("yaze_mcgfx_browser_" +
       std::to_string(
           std::chrono::steady_clock::now().time_since_epoch().count()));
  std::filesystem::create_directories(temp_dir);
  struct DirCleanup {
    std::filesystem::path dir;
    ~DirCleanup() {
      std::error_code ec;
      std::filesystem::remove_all(dir, ec);
    }
  } cleanup{temp_dir};

  // 32x16 sheet: columns [0..7] red, [8..15] green, [16..23] blue, [24..31] yellow.
  std::vector<uint8_t> rgba(32 * 16 * 4, 255);
  for (int y = 0; y < 16; ++y) {
    for (int x = 0; x < 32; ++x) {
      const size_t idx = (static_cast<size_t>(y) * 32 + x) * 4;
      if (x < 8) {
        rgba[idx + 0] = 240;
        rgba[idx + 1] = 20;
        rgba[idx + 2] = 20;
      } else if (x < 16) {
        rgba[idx + 0] = 20;
        rgba[idx + 1] = 220;
        rgba[idx + 2] = 20;
      } else if (x < 24) {
        rgba[idx + 0] = 20;
        rgba[idx + 1] = 40;
        rgba[idx + 2] = 240;
      } else {
        rgba[idx + 0] = 240;
        rgba[idx + 1] = 220;
        rgba[idx + 2] = 20;
      }
    }
  }
  const auto png = util::EncodeRgbaPng(32, 16, rgba);
  ASSERT_TRUE(png.ok()) << png.status();
  {
    std::ofstream png_out(temp_dir / "sheet.png", std::ios::binary);
    png_out.write(reinterpret_cast<const char*>(png->data()),
                  static_cast<std::streamsize>(png->size()));
  }

  const auto cat_path = (temp_dir / "dungeons_catalog.json").string();
  nlohmann::ordered_json doc = {
      {"schema_version", 1},
      {"catalog_type", "dungeons"},
      {"sheet_inventory", {{"sheet.png", {{"path", "sheet.png"}}}}},
      {"objects",
       {{{"id", "nudge_door"},
         {"source_sheet", "sheet.png"},
         {"category", "doors"},
         {"name", "Nudgeable Door"},
         {"bbox", {0, 0, 16, 16}},
         {"tile_dims", {2, 2}},
         {"symmetry_mode", "full"},
         {"alignment_note", "Aligned 8px tile block"}}}}};

  // Both surfaces start before the configured file exists. Recover in
  // place when it appears, without editing a sheet or switching libraries.
  const auto previous_scale = ImGui::GetStyle().FontScaleMain;
  ImGui::GetStyle().FontScaleMain = 1.15f;
  browser_.sources.clear();
  browser_.source = -1;
  browser_.project_art_catalog_path = cat_path;
  host_width_ = 900;
  DrawAndCountColor(0);
  ASSERT_TRUE(browser_.sources.empty());
  EXPECT_TRUE(browser_.loaded_path.empty());
  EXPECT_EQ(browser_.path, cat_path);
  EXPECT_NE(browser_.status.find("No catalog loaded"), std::string::npos);
  EXPECT_TRUE(HasWidget("Project catalog"));
  CatalogTileBrowserState missing;
  missing.project_art_catalog_path = cat_path;
  host_width_ = 320;
  DrawAndCountColor(0, &missing);
  ASSERT_TRUE(missing.sources.empty());
  EXPECT_EQ(missing.status.find("previous library retained"),
            std::string::npos);
  ASSERT_TRUE(HasWidget("Retry project catalog"));
  EXPECT_FALSE(HasWidget("Reload shelf"));
  {
    std::ofstream cat_out(cat_path, std::ios::binary);
    cat_out << doc.dump(2) << "\n";
  }

  DrawAndCountColor(0, &missing);
  EXPECT_TRUE(missing.sources.empty());
  ASSERT_NO_FATAL_FAILURE(ClickWidget("Retry project catalog", &missing));
  ASSERT_EQ(missing.loaded_path, cat_path);
  ASSERT_TRUE(missing.asset_preview);
  EXPECT_FALSE(HasWidget("Retry project catalog"));
  EXPECT_FALSE(HasWidget("Reload shelf"));
  EXPECT_FALSE(HasWidget("Save Bbox to Catalog"));
  host_width_ = 900;
  DrawAndCountColor(0);
  EXPECT_TRUE(browser_.sources.empty());
  ASSERT_NO_FATAL_FAILURE(ClickWidget("Project catalog"));
  ASSERT_EQ(browser_.loaded_path, cat_path);
  EXPECT_TRUE(state_.modified_sheets.empty());
  EXPECT_FALSE(undo_.CanUndo());
  ImGui::GetStyle().FontScaleMain = previous_scale;
  browser_.project_art_catalog_path.clear();
  host_width_ = 950;
  DrawAndCountColor(0);

  ASSERT_TRUE(browser_.asset_preview.has_value());
  EXPECT_TRUE(browser_.asset_preview->is_rgba);
  EXPECT_EQ(browser_.nudge_bbox, (CatalogArtRect{0, 0, 16, 16}));
  EXPECT_EQ(browser_.asset_preview->rgba_pixels[0], 240);  // red at x=0
  EXPECT_EQ(browser_.asset_preview->rgba_pixels[15 * 4 + 1],
            220);  // green at x=15

  EXPECT_TRUE(HasWidget("8x8 Grid"));
  EXPECT_TRUE(HasWidget("16x16 Grid"));
  EXPECT_TRUE(HasWidget("H-Mirror"));
  EXPECT_TRUE(HasWidget("V-Mirror"));
  EXPECT_TRUE(HasWidget("X"));
  EXPECT_TRUE(HasWidget("Y"));
  EXPECT_TRUE(HasWidget("W"));
  EXPECT_TRUE(HasWidget("H"));
  EXPECT_TRUE(HasWidget("X+8"));
  EXPECT_TRUE(HasWidget("W+4"));
  EXPECT_TRUE(HasWidget("Save Bbox to Catalog"));

  // The same writable source must offer only a crop in the sketch sidebar.
  {
    CatalogTileBrowserState sketch;
    sketch.project_art_catalog_path = cat_path;
    gui::WidgetIdRegistry::Instance().Clear();
    ImGui::NewFrame();
    ImGui::SetNextWindowSize(ImVec2(345, 1400));
    ImGui::SetNextWindowPos(ImVec2(20, 20));
    ImGui::Begin("Plan-only source");
    DrawPlanningCatalog(sketch);
    ImGui::End();
    ImGui::Render();
    ASSERT_TRUE(sketch.asset_preview);
    EXPECT_TRUE(HasWidget("Logical asset pixels"));
    EXPECT_FALSE(HasWidget("Browse catalog"));
    EXPECT_FALSE(HasWidget("Reload shelf"));
    CatalogTileBrowserState graphics;
    ASSERT_TRUE(OpenPlanningSelection(sketch, graphics)) << graphics.status;
    EXPECT_EQ(graphics.loaded_path, cat_path);
    EXPECT_EQ(graphics.art_selection.width, sketch.art_selection.width);
    EXPECT_EQ(graphics.art_selection.height, sketch.art_selection.height);
    EXPECT_FALSE(graphics.pending.has_value());
    graphics.selected = {2, 3};
    graphics.search = "held";
    graphics.path = "unfinished path";
    graphics.art_selection = {0, 0, 8, 8};
    const auto original = sketch.art_selection;
    sketch.art_selection.x = -1;
    EXPECT_FALSE(OpenPlanningSelection(sketch, graphics));
    EXPECT_EQ(graphics.path, "unfinished path");
    EXPECT_EQ(graphics.selected, (std::set<int>{2, 3}));
    EXPECT_EQ(graphics.search, "held");
    EXPECT_EQ(graphics.art_selection, (CatalogArtRect{0, 0, 8, 8}));
    sketch.art_selection = original;
    ASSERT_FALSE(sketch.asset_preview->rgba_pixels.empty());
    sketch.asset_preview->rgba_pixels.front() ^= 1;
    EXPECT_FALSE(OpenPlanningSelection(sketch, graphics));
    EXPECT_EQ(graphics.selected, (std::set<int>{2, 3}));
    EXPECT_EQ(graphics.path, "unfinished path");
    sketch.asset_preview->rgba_pixels.front() ^= 1;
    ASSERT_TRUE(OpenPlanningSelection(sketch, graphics));
    EXPECT_TRUE(graphics.selected.empty());
    EXPECT_EQ(graphics.art_selection, original);
    graphics.pending.emplace();
    EXPECT_FALSE(OpenPlanningSelection(sketch, graphics));
    EXPECT_TRUE(graphics.pending.has_value());
    EXPECT_FALSE(HasWidget("Save Bbox to Catalog"));
    EXPECT_FALSE(HasWidget("X+8"));
    EXPECT_FALSE(HasWidget("H-Mirror"));
    EXPECT_EQ(sketch.loaded_path, cat_path);
    EXPECT_TRUE(state_.modified_sheets.empty());

    // First visit to Graphics: a valid default shelf must not hide a
    // rejected planning crop. The next explicit retry should still work.
    CatalogTileBrowserState fresh;
    fresh.project_art_catalog_path = cat_path;
    sketch.art_selection.x = -1;
    ASSERT_FALSE(OpenPlanningSelection(sketch, fresh));
    const auto reason = fresh.status;
    ASSERT_NE(reason.find("crop changed"), std::string::npos);
    for (int pass = 0; pass < 2; ++pass) {
      gui::WidgetIdRegistry::Instance().Clear();
      ImGui::NewFrame();
      ImGui::SetNextWindowSize({345, 720});
      ImGui::SetNextWindowPos({20, 20});
      ImGui::Begin("First Graphics visit");
      DrawCatalogTileBrowser(fresh, state_, &undo_, "");
      ImGui::End();
      ImGui::Render();
      EXPECT_EQ(fresh.status, reason);
      EXPECT_TRUE(fresh.loaded_path.empty());
      EXPECT_TRUE(fresh.sources.empty());
      EXPECT_FALSE(fresh.asset_preview);
      EXPECT_TRUE(HasWidget("Project catalog"));
      EXPECT_FALSE(HasWidget("Save Bbox to Catalog"));
    }
    sketch.art_selection = original;
    ASSERT_TRUE(OpenPlanningSelection(sketch, fresh)) << fresh.status;
    EXPECT_EQ(fresh.loaded_path, cat_path);
    EXPECT_EQ(fresh.art_selection, original);
    EXPECT_TRUE(state_.modified_sheets.empty());
    EXPECT_FALSE(undo_.CanUndo());
  }
  DrawAndCountColor(0);
  EXPECT_TRUE(HasWidget("Save Bbox to Catalog"));

  // Enable grids and confirm grid overlay vertices render.
  ClickWidget("8x8 Grid");
  ClickWidget("16x16 Grid");
  EXPECT_TRUE(browser_.show_grid_8x8);
  EXPECT_TRUE(browser_.show_grid_16x16);
  ImVec4 expected_grid8 = ImGui::GetStyleColorVec4(ImGuiCol_Text);
  expected_grid8.w = 0.28f;
  ImVec4 expected_grid16 = gui::GetSelectedColor();
  expected_grid16.w = 0.65f;
  EXPECT_GT(DrawAndCountChildColor("CatalogLogicalAsset",
                                   ImGui::GetColorU32(expected_grid8)),
            0);
  EXPECT_GT(DrawAndCountChildColor("CatalogLogicalAsset",
                                   ImGui::GetColorU32(expected_grid16)),
            0);

  // Nudge X by +8px: crop shifts to [8, 0, 16, 16] (green left, blue right).
  ClickWidget("X+8");
  EXPECT_EQ(browser_.nudge_bbox, (CatalogArtRect{8, 0, 16, 16}));
  EXPECT_EQ(browser_.art_selection, (CatalogArtRect{0, 0, 16, 16}));
  EXPECT_EQ(browser_.asset_preview->rgba_pixels[0 * 4 + 1], 220);   // green
  EXPECT_EQ(browser_.asset_preview->rgba_pixels[15 * 4 + 2], 240);  // blue

  // Nudge W by +4px then +4px -> 24px wide (up to sheet edge x=8+24=32).
  ClickWidget("W+4");
  EXPECT_EQ(browser_.nudge_bbox, (CatalogArtRect{8, 0, 20, 16}));
  EXPECT_EQ(browser_.art_selection.width, 20);
  ClickWidget("W+4");
  EXPECT_EQ(browser_.nudge_bbox, (CatalogArtRect{8, 0, 24, 16}));
  EXPECT_EQ(browser_.art_selection.width, 24);

  // Toggle H-Mirror on: right edge x=23 becomes green (mirrored from x=0).
  ClickWidget("H-Mirror");
  EXPECT_TRUE(browser_.mirror_h_preview);
  EXPECT_EQ(browser_.asset_preview->rgba_pixels[23 * 4 + 1], 220);
  EXPECT_EQ(browser_.asset_preview->rgba_pixels[23 * 4 + 2], 20);

  // Save updated bbox and symmetry_mode to catalog JSON and reload.
  ClickWidget("Save Bbox to Catalog");
  EXPECT_NE(browser_.status.find("Saved bbox [8, 0, 24, 16]"),
            std::string::npos)
      << browser_.status;

  CatalogTileBrowserState reloaded;
  ASSERT_TRUE(LoadCatalogTileBrowser(reloaded, cat_path).ok());
  ASSERT_EQ(reloaded.sources.size(), 1u);
  EXPECT_EQ(reloaded.sources[0].source_bbox, (CatalogArtRect{8, 0, 24, 16}));
  EXPECT_EQ(reloaded.sources[0].symmetry_mode, "mirror_h_half");
}

TEST_F(CatalogTileBrowserTest,
       FilterStateHelpersEmptyStateAndEscapeResetWorkCleanly) {
  EXPECT_FALSE(HasActiveCatalogFilters(browser_));
  browser_.search = "no-such-sheet-xyz";
  browser_.kind_filter = 1;
  browser_.group_filter = "Dungeon";
  browser_.category_filter = "doors";
  EXPECT_TRUE(HasActiveCatalogFilters(browser_));

  // Zero-match empty state renders cleanly without crashing.
  DrawAndCountColor(0);
  EXPECT_FALSE(HasWidget("Source sheet"));

  ClearCatalogFilters(browser_);
  EXPECT_FALSE(HasActiveCatalogFilters(browser_));
  EXPECT_TRUE(browser_.search.empty());
  EXPECT_EQ(browser_.kind_filter, 0);
  EXPECT_TRUE(browser_.group_filter.empty());
  EXPECT_TRUE(browser_.category_filter.empty());

  DrawAndCountColor(0);
  EXPECT_TRUE(HasWidget("Source sheet"));

  // Focus the source filter input, seed a query, and press Esc to reset it.
  browser_.search = "wall";
  DrawAndCountColor(0);
  const auto widgets = gui::WidgetIdRegistry::Instance().GetAllWidgets();
  const auto filter_it =
      std::find_if(widgets.begin(), widgets.end(), [](const auto& item) {
        return item.second.label == "Filter sources" && item.second.visible;
      });
  ASSERT_NE(filter_it, widgets.end());
  auto& io = ImGui::GetIO();
  io.AddMousePosEvent(
      filter_it->second.bounds.min_x + 12.0f,
      (filter_it->second.bounds.min_y + filter_it->second.bounds.max_y) * 0.5f);
  DrawAndCountColor(0);
  io.AddMouseButtonEvent(0, true);
  DrawAndCountColor(0);
  io.AddMouseButtonEvent(0, false);
  DrawAndCountColor(0);
  io.AddKeyEvent(ImGuiKey_Escape, true);
  DrawAndCountColor(0);
  io.AddKeyEvent(ImGuiKey_Escape, false);
  DrawAndCountColor(0);
  EXPECT_TRUE(browser_.search.empty());
}

TEST_F(CatalogTileBrowserTest,
       UseOnMapDiscoversLinkedMapsAndNavigatesWithoutSheetWrites) {
  EventBus bus;
  auto* old_bus = ContentRegistry::Context::event_bus();
  ContentRegistry::Context::SetEventBus(&bus);
  struct BusGuard {
    EventBus* prev;
    ~BusGuard() { ContentRegistry::Context::SetEventBus(prev); }
  } guard{old_bus};

  std::vector<int> jumped_maps;
  bus.Subscribe<JumpToMapRequestEvent>(
      [&](const JumpToMapRequestEvent& e) { jumped_maps.push_back(e.map_id); });

  auto& src = browser_.sources[0];
  src.bpp = 3;
  src.linked_maps = {
      {-1, "", "Invalid"},
      {0x2A, "0x2A", "Coastal Village"},
      {0x2A, "0x2A", "Duplicate"},
      {0x18, "0x18", "Eastern Woods"},
  };
  src.linked_sheets = {{0x20, "0x20", "Overworld Aux"}};

  const auto before = Pixels();
  const CatalogMapUsePlan plan = BuildCatalogMapUsePlan(src, nullptr, state_);
  EXPECT_TRUE(plan.supported);
  EXPECT_EQ(plan.primary_map_id, 0x2A);
  ASSERT_EQ(plan.map_targets.size(), 2u);
  EXPECT_EQ(plan.map_targets[0].map_id, 0x2A);
  EXPECT_TRUE(plan.map_targets[0].from_catalog_link);
  EXPECT_EQ(plan.map_targets[1].map_id, 0x18);
  ASSERT_EQ(plan.linked_sheets.size(), 1u);
  EXPECT_EQ(plan.linked_sheets[0].id, 0x20);

  // Refuses unlinked map IDs.
  EXPECT_EQ(NavigateCatalogMapTarget(plan, 0x77, state_).code(),
            absl::StatusCode::kInvalidArgument);

  DrawAndCountColor(0);
  EXPECT_TRUE(HasWidget("Open linked map"));
  ClickWidget("Open linked map");
  ASSERT_EQ(jumped_maps.size(), 1u);
  EXPECT_EQ(jumped_maps[0], 0x2A);
  EXPECT_EQ(Pixels(), before);
  EXPECT_FALSE(state_.HasUnsavedChanges());
  EXPECT_FALSE(undo_.CanUndo());
}

TEST_F(CatalogTileBrowserTest,
       UseOnMapDiscoversActiveOverworldContextAndUsesNativeReturn) {
  auto& src = browser_.sources[0];
  src.bpp = 3;

  int return_calls = 0;
  GraphicsEditContext ow_ctx;
  ow_ctx.owner = data_.get();
  ow_ctx.label = "Overworld Map $2A";
  ow_ctx.nav_summary = "Map $2A / Tile16 $641 / TL";
  ow_ctx.resolved.surface = "overworld_map";
  ow_ctx.resolved.id = 0x2A;
  ow_ctx.return_to_source = [&]() {
    ++return_calls;
  };
  state_.source_context = ow_ctx;

  const auto before = Pixels();
  const CatalogMapUsePlan plan = BuildCatalogMapUsePlan(src, nullptr, state_);
  EXPECT_TRUE(plan.supported);
  EXPECT_TRUE(plan.has_active_overworld_context);
  EXPECT_TRUE(plan.can_return_to_active_map);
  EXPECT_EQ(plan.primary_map_id, 0x2A);
  ASSERT_EQ(plan.map_targets.size(), 1u);
  EXPECT_TRUE(plan.map_targets[0].from_active_context);
  EXPECT_FALSE(plan.map_targets[0].from_catalog_link);

  DrawAndCountColor(0);
  EXPECT_TRUE(HasWidget("Return to current map"));
  ClickWidget("Return to current map");
  EXPECT_EQ(return_calls, 1);
  EXPECT_EQ(Pixels(), before);
  EXPECT_FALSE(state_.HasUnsavedChanges());
  EXPECT_FALSE(undo_.CanUndo());

  // When a different linked_map is primary, Return to active map is exposed.
  src.linked_maps = {{0x18, "0x18", "Eastern Woods"}};
  DrawAndCountColor(0);
  EXPECT_TRUE(HasWidget("Open linked map"));
  EXPECT_TRUE(HasWidget("Return to active map"));
  ClickWidget("Return to active map");
  EXPECT_EQ(return_calls, 2);
}

TEST_F(CatalogTileBrowserTest,
       UseOnMapRefusesRawPngAndUnsupportedArtWithSpecificNextSteps) {
  // 1. Raw PNG / MCGFX entry: never guess Tile16 IDs.
  CatalogSheetSource mcgfx;
  mcgfx.id = "mcgfx.tree";
  mcgfx.bpp = 3;
  mcgfx.is_mcgfx_entry = true;
  mcgfx.source_kind = "mcgfx-rgba";
  mcgfx.linked_maps = {{0x2A, "0x2A", "Coastal Village"}};
  CatalogAssetPreview rgba_preview;
  rgba_preview.width = 16;
  rgba_preview.height = 16;
  rgba_preview.bpp = 3;
  rgba_preview.is_rgba = true;
  const auto mcgfx_plan = BuildCatalogMapUsePlan(mcgfx, &rgba_preview, state_);
  EXPECT_FALSE(mcgfx_plan.supported);
  EXPECT_NE(mcgfx_plan.reason.find("Tile16"), std::string::npos);
  EXPECT_NE(mcgfx_plan.next_step.find("Image Import"), std::string::npos);
  EXPECT_EQ(NavigateCatalogMapTarget(mcgfx_plan, 0x2A, state_).code(),
            absl::StatusCode::kFailedPrecondition);

  // 2. 4bpp entry: direct ROM map sheet write unsupported; convert to 3bpp.
  CatalogSheetSource four_bpp = browser_.sources[0];
  four_bpp.bpp = 4;
  four_bpp.linked_maps = {{0x2A, "0x2A", "Coastal Village"}};
  const auto four_bpp_plan = BuildCatalogMapUsePlan(four_bpp, nullptr, state_);
  EXPECT_FALSE(four_bpp_plan.supported);
  EXPECT_NE(four_bpp_plan.next_step.find("Convert to 3bpp"), std::string::npos);

  // 3. Valid 3bpp with linked_sheets but no linked_maps.
  CatalogSheetSource sheet_only = browser_.sources[0];
  sheet_only.linked_sheets = {{0x20, "0x20", "Overworld Aux"}};
  const auto sheet_only_plan =
      BuildCatalogMapUsePlan(sheet_only, nullptr, state_);
  EXPECT_FALSE(sheet_only_plan.supported);
  EXPECT_EQ(sheet_only_plan.linked_sheets.size(), 1u);
  EXPECT_NE(sheet_only_plan.next_step.find("linked sheet"), std::string::npos);

  // 4. Valid 3bpp dungeon room art.
  CatalogSheetSource dungeon_art = browser_.sources[0];
  dungeon_art.resource_kind = CatalogResourceKind::kDungeonTile;
  dungeon_art.linked_rooms = {{0x10B, "0x10B", "Sanctuary"}};
  const auto dungeon_plan =
      BuildCatalogMapUsePlan(dungeon_art, nullptr, state_);
  EXPECT_FALSE(dungeon_plan.supported);
  EXPECT_NE(dungeon_plan.next_step.find("Linked Rooms"), std::string::npos);

  // 5. Generic unmapped 3bpp entry: UI does not show a navigation action.
  const auto unmapped_plan =
      BuildCatalogMapUsePlan(browser_.sources[0], nullptr, state_);
  EXPECT_FALSE(unmapped_plan.supported);
  EXPECT_NE(unmapped_plan.next_step.find("linked_maps"), std::string::npos);
  DrawAndCountColor(0);
  EXPECT_FALSE(HasWidget("Open linked map"));
  EXPECT_FALSE(HasWidget("Return to current map"));
  EXPECT_FALSE(HasWidget("Return to active map"));
}
}  // namespace
}  // namespace yaze::editor
