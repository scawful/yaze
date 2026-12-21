// Optional real-Working-ROM product scenario. The caller supplies a disposable
// project/ROM/source clone; this test never prepares or selects a shared fixture.
#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "app/editor/editor_manager.h"
#include "app/editor/overworld/catalog_drop_allocation.h"
#include "app/editor/overworld/overworld_editor.h"
#include "app/gfx/backend/null_renderer.h"
#include "app/gfx/resource/arena.h"
#include "core/features.h"
#include "core/project.h"
#include "core/source_artifact_publisher.h"
#include "editor_test_support.h"
#include "imgui/imgui.h"
#include "zelda3/dungeon/custom_object.h"
#include "zelda3/dungeon/draw_routines/draw_routine_registry.h"
#include "zelda3/game_data.h"
#include "zelda3/overworld/tile16_metadata.h"
#include "zelda3/overworld/tile16_renderer.h"

namespace yaze::editor {

class ProjectGraphicsImportWorkflowTestPeer {
 public:
  static ProjectGraphicsSource* Source(OverworldEditor& editor) {
    return editor.graphics_source_.get();
  }
  static zelda3::GameData* Data(OverworldEditor& editor) {
    return editor.game_data_;
  }
  static absl::StatusOr<ProjectGraphicsImportContext> Context(
      OverworldEditor& editor) {
    return editor.GraphicsImportContext();
  }
  static absl::StatusOr<ProjectGraphicsImportContext> NativeContext(
      OverworldEditor& editor, int id) {
    auto& ow = editor.overworld();
    const auto status = ow.EnsureMapBuilt(id);
    if (!status.ok())
      return status;
    const auto* map = ow.overworld_map(id);
    const auto size = map->area_size();
    const int width = size == zelda3::AreaSizeEnum::LargeArea ||
                              size == zelda3::AreaSizeEnum::WideArea
                          ? 64
                          : 32;
    const int height = size == zelda3::AreaSizeEnum::LargeArea ||
                               size == zelda3::AreaSizeEnum::TallArea
                           ? 64
                           : 32;
    const int parent = map->parent();
    const int ox = (parent % 8) * 32, oy = ((parent % 64) / 8) * 32;
    const auto& tiles = ow.GetMapTiles(parent / 64);
    std::vector<uint16_t> grid;
    for (int y = 0; y < height; ++y)
      for (int x = 0; x < width; ++x)
        grid.push_back(tiles[ox + x][oy + y]);
    return CaptureProjectGraphicsImportContext(*map, ow.tiles16(), grid, width,
                                               height);
  }
};

namespace {
namespace fs = std::filesystem;
using Peer = ProjectGraphicsImportWorkflowTestPeer;
constexpr int kParent = 0x30;
constexpr int kOwnedDefinitions = 96;

std::string Read(const fs::path& path) {
  std::ifstream input(path, std::ios::binary);
  return {std::istreambuf_iterator<char>(input), {}};
}

std::vector<std::vector<uint16_t>> PaletteWords(const gfx::PaletteGroup& group,
                                                int except = -1) {
  std::vector<std::vector<uint16_t>> result;
  for (int p = 0; p < static_cast<int>(group.size()); ++p) {
    if (p == except)
      continue;
    std::vector<uint16_t> colors;
    const auto& palette = group.palette_ref(p);
    for (size_t c = 0; c < palette.size(); ++c)
      colors.push_back(palette[c].snes());
    result.push_back(std::move(colors));
  }
  return result;
}

std::vector<int> SpriteFields(const zelda3::Overworld& overworld) {
  std::vector<int> result;
  for (const auto& map : overworld.overworld_maps()) {
    for (int state = 0; state < 3; ++state) {
      result.push_back(map.sprite_graphics(state));
      result.push_back(map.sprite_palette(state));
    }
  }
  return result;
}

std::vector<uint16_t> StampPixels(const ProjectGraphicsImportContext& context,
                                  int x, int y, int width, int height) {
  std::vector<uint16_t> result;
  for (int yy = 0; yy < height; ++yy) {
    for (int xx = 0; xx < width; ++xx) {
      const auto id = context.grid[(y + yy) * context.grid_width + x + xx];
      const auto pixels = zelda3::RenderTile16PixelsFromMetadata(
          context.definitions[id], context.characters);
      for (auto pixel : pixels)
        result.push_back(context.palette[pixel]);
    }
  }
  return result;
}

int UnplacedRange(zelda3::Overworld& overworld) {
  std::set<int> placed;
  for (int world = 0; world < 3; ++world) {
    for (const auto& column : overworld.GetMapTiles(world)) {
      placed.insert(column.begin(), column.end());
    }
  }
  // Preserve the authored native dock kit and its reserved FDC hole. A found
  // range is a disclosed test fixture, never a production allocation grant.
  const int end = std::min<int>(0xFC0, overworld.tiles16().size());
  for (int first = 0x100; first + kOwnedDefinitions <= end; ++first) {
    bool free = true;
    for (int i = 0; i < kOwnedDefinitions; ++i) {
      if (placed.contains(first + i)) {
        free = false;
        break;
      }
    }
    if (free)
      return first;
  }
  return -1;
}

class ProjectGraphicsImportWorkflowTest : public testing::Test {
 protected:
  void SetUp() override {
    const char* project = std::getenv("YAZE_BOAT_IMPORT_PROJECT");
    const char* pack = std::getenv("YAZE_BOAT_IMPORT_PACK");
    if (!project && !pack)
      GTEST_SKIP() << "No selected boat-import fixture";
    ASSERT_NE(project, nullptr);
    ASSERT_NE(pack, nullptr);
    ASSERT_NE(*project, '\0');
    ASSERT_NE(*pack, '\0');
    if (const char* isolated =
            std::getenv("YAZE_BOAT_IMPORT_ISOLATED_PALETTE")) {
      ASSERT_EQ(std::string_view(isolated), "1");
      isolated_palette_ = true;
    }
    project_ = fs::absolute(project);
    pack_ = fs::absolute(pack);
    ASSERT_TRUE(fs::is_regular_file(project_));
    ASSERT_TRUE(fs::is_regular_file(pack_));
    original_flags_ = core::FeatureFlags::get();
    original_custom_ = zelda3::CustomObjectManager::Get().SnapshotState();
    original_custom_context_ =
        zelda3::CustomObjectManager::Get().active_runtime_context_id();
    context_ = ImGui::CreateContext();
    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = ImVec2(1280, 720);
    io.DeltaTime = 1.0f / 60.0f;
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    initialized_ = true;
    Open(project_, !isolated_palette_);
  }

  void TearDown() override {
    gfx::Arena::Get().ClearTextureQueue();
    manager_.reset();
    gfx::Arena::Get().ClearTextureQueue();
    if (initialized_) {
      core::FeatureFlags::get() = original_flags_;
      auto& custom = zelda3::CustomObjectManager::Get();
      if (original_custom_context_)
        custom.ActivateRuntimeContext(*original_custom_context_,
                                      original_custom_);
      else {
        custom.ActivateStandaloneContext();
        custom.RestoreState(original_custom_);
      }
      zelda3::DrawRoutineRegistry::Get().RefreshFeatureFlagMappings();
    }
    if (context_)
      ImGui::DestroyContext(context_);
    // Caller-owned fixtures and first failures are deliberately retained.
  }

  void Open(const fs::path& project, bool open_source = true) {
    editor_ = nullptr;
    gfx::Arena::Get().ClearTextureQueue();
    manager_ = std::make_unique<EditorManager>();
    test::InitializeWithIsolatedSettings(*manager_, &renderer_);
    manager_->SetAssetLoadMode(AssetLoadMode::kLazy);
    auto status = manager_->OpenRomOrProject(project.string());
    ASSERT_TRUE(status.ok()) << status;
    ASSERT_NE(manager_->GetCurrentProject(), nullptr);
    status = manager_->EnsureEditorAssetsLoaded(EditorType::kOverworld);
    ASSERT_TRUE(status.ok()) << status;
    editor_ = manager_->GetCurrentEditorSet()->GetEditorAs<OverworldEditor>(
        EditorType::kOverworld);
    ASSERT_NE(editor_, nullptr);
    editor_->SetCurrentMap(kParent);
    if (open_source) {
      status = editor_->OpenProjectGraphicsSource();
      ASSERT_TRUE(status.ok()) << status;
    }
  }

  fs::path project_, pack_;
  ImGuiContext* context_ = nullptr;
  gfx::NullRenderer renderer_;
  std::unique_ptr<EditorManager> manager_;
  OverworldEditor* editor_ = nullptr;
  bool initialized_ = false;
  bool isolated_palette_ = false;
  core::FeatureFlags::Flags original_flags_{};
  zelda3::CustomObjectManager::State original_custom_;
  std::optional<uint64_t> original_custom_context_;
};

TEST_F(ProjectGraphicsImportWorkflowTest,
       ImportPublishPlaceSaveAndFreshReopen) {
  ASSERT_NE(manager_, nullptr);
  const auto* rom = manager_->GetCurrentRom();
  ASSERT_NE(rom, nullptr);
  const std::string_view before(
      reinterpret_cast<const char*>(rom->vector().data()),
      rom->vector().size());
  ASSERT_EQ(rom->vector().size(), 0x400000u);
  ASSERT_EQ(core::ComputeSourceArtifactSha256(before),
            "44f46bb06f589a39275ff40d35e40a3a5652502a981205eaebb54f4c447a3ee2");
  const auto original_rom = fs::weakly_canonical(rom->filename());
  ASSERT_NE(original_rom,
            fs::path("/Users/scawful/Zelda/Projects/Oracle-of-Secrets/"
                     "Oracle-Working/oracle-working.sfc"));
  const auto destination = project_.parent_path() / "boat-import-save-as.sfc";
  const auto inspection = project_.parent_path() / "boat-import-reopen.yaze";
  ASSERT_FALSE(fs::exists(destination)) << "Refuse an existing SaveAs target";
  ASSERT_FALSE(fs::exists(inspection))
      << "Refuse an existing inspection project";
  auto* data = Peer::Data(*editor_);
  ASSERT_NE(data, nullptr);
  const auto original_main = PaletteWords(data->palette_groups.overworld_main);
  const auto original_aux =
      PaletteWords(data->palette_groups.overworld_aux, 14);
  const auto original_sets = data->paletteset_ids;
  const auto original_sprites = SpriteFields(editor_->overworld());
  if (isolated_palette_) {
    // Private reservation fixture: native OW set $1D aliases model row 70.
    // Clone the existing appearance through ordinary models and SaveROM before
    // reopening the palette loader, which currently reads set bytes from ROM.
    auto appearance = Peer::NativeContext(*editor_, kParent);
    ASSERT_TRUE(appearance.ok()) << appearance.status();
    ASSERT_GE(data->palette_groups.overworld_aux.size(), 17u);
    ASSERT_EQ(original_sets[69], (std::array<uint8_t, 4>{16, 13, 6, 255}));
    std::vector<gfx::PaletteColorChange> clone;
    const auto& aux = data->palette_groups.overworld_aux;
    ASSERT_EQ(aux.palette_ref(14).size(), 21u);
    ASSERT_EQ(aux.palette_ref(16).size(), 21u);
    for (int c = 0; c < 21; ++c)
      clone.push_back(
          {"ow_aux", 14, c, aux.palette_ref(14)[c], aux.palette_ref(16)[c], 0});
    auto status = gfx::PaletteManager::Get().ApplyExternalChanges(
        data, clone, [] { return absl::OkStatus(); });
    ASSERT_TRUE(status.ok()) << status;
    data->paletteset_ids[70] = data->paletteset_ids[69];
    data->paletteset_ids[70][0] = 14;
    editor_->overworld().mutable_overworld_map(kParent)->set_area_palette(0x1D);
    status = manager_->SaveRom();
    ASSERT_TRUE(status.ok()) << status;
    status = editor_->Load();
    ASSERT_TRUE(status.ok()) << status;
    editor_->SetCurrentMap(kParent);
    auto rebound = Peer::NativeContext(*editor_, kParent);
    ASSERT_TRUE(rebound.ok()) << rebound.status();
    ASSERT_EQ(rebound->palette, appearance->palette);
    ASSERT_EQ(rebound->grid, appearance->grid);
    ASSERT_EQ(rebound->definitions, appearance->definitions);
    ASSERT_EQ(SpriteFields(editor_->overworld()), original_sprites);
    status = editor_->OpenProjectGraphicsSource();
    ASSERT_TRUE(status.ok()) << status;
    RecordProperty("private_isolated_palette_fixture", "Aux14/OWset1D/model70");
  }
  const auto* source = Peer::Source(*editor_);
  ASSERT_NE(source, nullptr);
  ASSERT_NE(source->selected_resource(), nullptr);
  const auto fixture_root = fs::weakly_canonical(source->source_root());
  ASSERT_NE(fixture_root,
            fs::path("/Users/scawful/src/hobby/oracle-of-secrets"));
  RecordProperty("private_source_fixture", fixture_root.string());
  const auto asset = LoadProjectGraphicsImport(pack_);
  ASSERT_TRUE(asset.ok()) << asset.status();
  ASSERT_EQ(asset->palettes.size(), isolated_palette_ ? 3u : 2u);
  ProjectGraphicsImportBindings binding;
  binding.target_resource = source->selected_resource()->pending_bytes;
  binding.resource_first_character = 0xC0;
  if (isolated_palette_) {
    binding.palettes = {{asset->palettes[0].id, 3, 0x100, 64},
                        {asset->palettes[1].id, 4, 0x180, 32},
                        {asset->palettes[2].id, 2, 0x140, 64}};
  } else {
    binding.palettes = {{asset->palettes[0].id, 5, 0x100, 128},
                        {asset->palettes[1].id, 6, 0x180, 32}};
  }
  binding.first_tile16 = UnplacedRange(editor_->overworld());
  ASSERT_GE(binding.first_tile16, 0)
      << "No unplaced96-ID fixture range; no destination was granted";
  binding.owned_tile16_count = kOwnedDefinitions;
  binding.anchor_x = 33;
  binding.anchor_y = 17;
  RecordProperty("private_fixture_tile16_first", binding.first_tile16);
  RecordProperty("private_fixture_tile16_count", kOwnedDefinitions);
  auto plan = editor_->PreviewProjectGraphicsImport(pack_.string(), binding);
  ASSERT_TRUE(plan.ok()) << "Actual source/background preflight refusal: "
                         << plan.status();
  if (isolated_palette_) {
    for (const auto& change : plan->palette_changes) {
      ASSERT_EQ(change.group_name, "ow_aux");
      ASSERT_EQ(change.palette_index, 14);
      ASSERT_TRUE((change.color_index >= 0 && change.color_index <= 3) ||
                  (change.color_index >= 7 && change.color_index <= 13));
    }
  }
  auto status = editor_->ApplyProjectGraphicsImport(pack_.string(), binding);
  ASSERT_TRUE(status.ok()) << status;
  const int ox = (kParent % 8) * 32, oy = ((kParent % 64) / 8) * 32;
  for (int x : {33, 41}) {
    status = editor_->PlaceProjectGraphicsImport(ox + x, oy + 17);
    ASSERT_TRUE(status.ok())
        << "Actual placement(" << x << ",17) refusal: " << status;
  }
  auto snapshot = Peer::Context(*editor_);
  ASSERT_TRUE(snapshot.ok()) << snapshot.status();
  const auto first_pixels =
      StampPixels(*snapshot, 33, 17, asset->width, asset->height);
  const auto second_pixels =
      StampPixels(*snapshot, 41, 17, asset->width, asset->height);
  const auto expected_resource =
      Peer::Source(*editor_)->selected_resource()->pending_bytes;
  const auto expected_grid = snapshot->grid;
  const auto expected_definitions = snapshot->definitions;
  const auto expected_palette = snapshot->palette;
  const auto expected_aux14 =
      PaletteWords(Peer::Data(*editor_)->palette_groups.overworld_aux);
  status = editor_->PublishProjectGraphicsSource();
  ASSERT_TRUE(status.ok()) << status;
  ASSERT_FALSE(Peer::Source(*editor_)->any_dirty());
  status = manager_->SaveRom();
  ASSERT_TRUE(status.ok()) << status;
  status = manager_->SaveRomAs(destination.string());
  ASSERT_TRUE(status.ok()) << status;
  EXPECT_EQ(Read(original_rom), Read(destination));
  // SaveAs does not retarget the original project. A separate inspection
  // descriptor changes only its ROM reference; catalog/source bindings persist.
  auto copy = *manager_->GetCurrentProject();
  copy.rom_filename = destination.string();
  status = copy.SaveAs(inspection.string());
  ASSERT_TRUE(status.ok()) << status;
  gfx::Arena::Get().ClearTextureQueue();
  manager_.reset();
  Open(inspection);
  ASSERT_FALSE(HasFatalFailure());
  ASSERT_NE(editor_, nullptr);
  auto reopened = Peer::Context(*editor_);
  ASSERT_TRUE(reopened.ok()) << reopened.status();
  EXPECT_EQ(reopened->grid, expected_grid);
  EXPECT_EQ(reopened->definitions, expected_definitions);
  EXPECT_EQ(reopened->palette, expected_palette);
  EXPECT_EQ(Peer::Source(*editor_)->selected_resource()->pending_bytes,
            expected_resource);
  EXPECT_EQ(StampPixels(*reopened, 33, 17, asset->width, asset->height),
            first_pixels);
  EXPECT_EQ(StampPixels(*reopened, 41, 17, asset->width, asset->height),
            second_pixels);
  if (isolated_palette_) {
    data = Peer::Data(*editor_);
    ASSERT_NE(data, nullptr);
    EXPECT_EQ(PaletteWords(data->palette_groups.overworld_main), original_main);
    EXPECT_EQ(PaletteWords(data->palette_groups.overworld_aux, 14),
              original_aux);
    EXPECT_EQ(PaletteWords(data->palette_groups.overworld_aux), expected_aux14);
    for (size_t set = 0; set < original_sets.size(); ++set) {
      if (set != 70)
        EXPECT_EQ(data->paletteset_ids[set], original_sets[set]) << set;
    }
    EXPECT_EQ(data->paletteset_ids[70],
              (std::array<uint8_t, 4>{14, 13, 6, 255}));
    EXPECT_EQ(editor_->overworld().overworld_map(kParent)->area_palette(),
              0x1D);
    EXPECT_EQ(SpriteFields(editor_->overworld()), original_sprites);
  }
  RecordProperty("proof_scope",
                 "Private Working44f46 product "
                 "import/publish/SaveROM/SaveAs/fresh-reopen; not global "
                 "palette allocation or native gameplay");
}

gfx::Tile16 SolidBackgroundTile16(uint8_t palette_row = 7) {
  const gfx::TileInfo q(0, palette_row, false, false, false);
  return gfx::Tile16(q, q, q, q);
}

CatalogAssetPreview Make3bppTile16Preview(int width, int height,
                                          uint16_t color1,
                                          bool partial_alpha_quad0 = false) {
  CatalogAssetPreview art;
  art.width = width;
  art.height = height;
  art.bpp = 3;
  art.palette = {0x0000, color1, 0x03E0, 0x7C00,
                 0x03FF, 0x7C1F, 0x7FE0, 0x7FFF};
  art.indexed_pixels.assign(static_cast<size_t>(width) * height, 0);
  if (partial_alpha_quad0) {
    art.indexed_pixels[0] = 1;
  } else {
    for (int y = 0; y < 8; ++y) {
      for (int x = 0; x < 8; ++x) {
        art.indexed_pixels[static_cast<size_t>(y * width + x)] = 1;
      }
    }
  }
  return art;
}

class CatalogDropAllocationTest : public testing::Test {
 protected:
  void SetUp() override {
    gfx::SnesPalette main, aux;
    for (int i = 0; i < 35; ++i)
      main.AddColor(gfx::SnesColor(uint16_t{0}));
    for (int i = 0; i < 21; ++i)
      aux.AddColor(gfx::SnesColor(uint16_t{0}));
    owner_.palette_groups.overworld_main.AddPalette(main);
    owner_.palette_groups.overworld_aux.AddPalette(aux);

    context_.owner = &owner_;
    context_.characters.resize(64);
    context_.characters[0].fill(1);
    context_.palette[7 * 16 + 1] = 0x7C00;  // Blue background tile color.
    context_.definitions.assign(32, SolidBackgroundTile16(7));
    context_.grid_width = 4;
    context_.grid_height = 2;
    context_.grid = {0, 1, 0, 0, 0, 0, 0, 0};

    for (int p = 1; p < 8; ++p) {
      context_.palette_addresses[5 * 16 + p] = zelda3::PaletteColorAddress{
          zelda3::PaletteAddressGroup::kOverworldMain, 0, 20 + p};
      context_.palette_addresses[5 * 16 + 8 + p] = zelda3::PaletteColorAddress{
          zelda3::PaletteAddressGroup::kOverworldAux, 0, p - 1};
      context_.palette_addresses[6 * 16 + p] = zelda3::PaletteColorAddress{
          zelda3::PaletteAddressGroup::kOverworldMain, 0, 27 + p};
      context_.palette_addresses[6 * 16 + 8 + p] = zelda3::PaletteColorAddress{
          zelda3::PaletteAddressGroup::kOverworldAux, 0, 7 + (p - 1)};
    }

    reservations_.expected_owner = &owner_;
    reservations_.resource_first_character = 16;
    reservations_.target_resource.assign(24 * 32, 0);
    reservations_.palette_rows = {{5, kAllWritableBgRowColors},
                                  {6, kAllWritableBgRowColors}};
    reservations_.character_ranges = {{16, 8}, {24, 8}};
    reservations_.tile16_ranges = {{10, 4}, {16, 8}};
    reservations_.expected_context_sha256 =
        ComputeCatalogImportContextFingerprint(context_);
  }

  void SetResolvedColor(int bg_row, int index, uint16_t bgr555) {
    const int slot = bg_row * 16 + index;
    ASSERT_TRUE(context_.palette_addresses[slot].has_value());
    const auto& addr = *context_.palette_addresses[slot];
    if (addr.group == zelda3::PaletteAddressGroup::kOverworldMain) {
      (*owner_.palette_groups.overworld_main.mutable_palette(
          addr.palette_index))[addr.color_index] = gfx::SnesColor(bgr555);
    } else if (addr.group == zelda3::PaletteAddressGroup::kOverworldAux) {
      (*owner_.palette_groups.overworld_aux.mutable_palette(
          addr.palette_index))[addr.color_index] = gfx::SnesColor(bgr555);
    }
    context_.palette[slot] = bgr555;
    reservations_.expected_context_sha256 =
        ComputeCatalogImportContextFingerprint(context_);
  }

  zelda3::GameData owner_;
  ProjectGraphicsImportContext context_;
  CatalogDropAllocationReservations reservations_;
};

TEST_F(CatalogDropAllocationTest,
       Converts3bppPreviewAndAutoSelectsFromReservations) {
  const auto art = Make3bppTile16Preview(16, 16, 0x001F);
  const auto result =
      PlanCatalogDropAllocation(art, reservations_, context_, 0, 0);
  ASSERT_TRUE(result.ok()) << result.status();
  EXPECT_EQ(result->asset.width, 1);
  EXPECT_EQ(result->asset.height, 1);
  EXPECT_FALSE(result->asset.source_sha256.empty());
  EXPECT_EQ(result->selected_bg_row, 5);
  EXPECT_EQ(result->selected_first_character, 16);
  EXPECT_EQ(result->selected_first_tile16, 10);
  ASSERT_EQ(result->plan.definitions.size(), 1u);
  EXPECT_EQ(result->plan.definitions[0].tile_id, 10);
  EXPECT_EQ(result->plan.stamp.at(0, 0), 10);
  const auto& q0 =
      zelda3::Tile16QuadrantInfo(result->plan.definitions[0].tile_data, 0);
  EXPECT_EQ(q0.id_, 16);
  EXPECT_EQ(q0.palette_, 5);
  ASSERT_EQ(result->plan.palette_changes.size(), 1u);
  EXPECT_EQ(result->plan.palette_changes[0].new_color.snes(), 0x001F);
  // Pure preview must never mutate owner_ or context_.
  EXPECT_EQ(owner_.palette_groups.overworld_main[0][21].snes(), 0);
  EXPECT_EQ(context_.definitions[10], SolidBackgroundTile16(7));
}

TEST_F(CatalogDropAllocationTest,
       PrefersReadOnlyExactPaletteRowOverWritableRow) {
  SetResolvedColor(5, 3, 0x001F);
  reservations_.palette_rows = {{5, 0}, {6, kLowHalfBgRowColors}};
  const auto art = Make3bppTile16Preview(16, 16, 0x001F);
  const auto result =
      PlanCatalogDropAllocation(art, reservations_, context_, 0, 0);
  ASSERT_TRUE(result.ok()) << result.status();
  EXPECT_EQ(result->selected_bg_row, 5);
  EXPECT_TRUE(result->plan.palette_changes.empty());
  const auto& q0 =
      zelda3::Tile16QuadrantInfo(result->plan.definitions[0].tile_data, 0);
  EXPECT_EQ(q0.palette_, 5);
}

TEST_F(CatalogDropAllocationTest,
       SkipsBlockedPaletteRowAndUndersizedRangesToPickValidGrant) {
  // Row 5 is already consumed by placed Tile16 #1 outside the 2x1 stamp.
  context_.grid[3] = 1;
  context_.definitions[1] = SolidBackgroundTile16(5);
  reservations_.expected_context_sha256 =
      ComputeCatalogImportContextFingerprint(context_);

  // 2x1 Tile16 preview with 2 distinct opaque 8x8 characters.
  auto art = Make3bppTile16Preview(32, 16, 0x001F);
  for (int y = 0; y < 8; ++y) {
    for (int x = 16; x < 24; ++x) {
      art.indexed_pixels[static_cast<size_t>(y * art.width + x)] = 2;
    }
  }
  reservations_.character_ranges = {{16, 1}, {24, 4}};
  reservations_.tile16_ranges = {{10, 1}, {16, 4}};

  const auto result =
      PlanCatalogDropAllocation(art, reservations_, context_, 0, 0);
  ASSERT_TRUE(result.ok()) << result.status();
  EXPECT_EQ(result->selected_bg_row, 6);
  EXPECT_EQ(result->selected_first_character, 24);
  EXPECT_EQ(result->selected_owned_character_count, 4);
  EXPECT_EQ(result->selected_first_tile16, 16);
  EXPECT_EQ(result->selected_owned_tile16_count, 4);
  EXPECT_EQ(result->plan.definitions.size(), 2u);
}

TEST_F(CatalogDropAllocationTest,
       RefusesPaletteOverwriteOutsideWritableMaskIncludingPartialAlpha) {
  // Partial alpha over blue background (0x7C00) requires 2 color slots:
  // foreground 0x001F + composed background 0x7C00.
  const auto art =
      Make3bppTile16Preview(16, 16, 0x001F, /*partial_alpha_quad0=*/true);
  reservations_.palette_rows = {{5, uint16_t{1u << 1}}};
  const auto refused =
      PlanCatalogDropAllocation(art, reservations_, context_, 0, 0);
  EXPECT_EQ(refused.status().code(), absl::StatusCode::kFailedPrecondition);

  // Granting a second writable color slot allows exact background composition
  // without touching any index outside the granted mask.
  reservations_.palette_rows = {{5, uint16_t{(1u << 1) | (1u << 2)}}};
  const auto allowed =
      PlanCatalogDropAllocation(art, reservations_, context_, 0, 0);
  ASSERT_TRUE(allowed.ok()) << allowed.status();
  ASSERT_EQ(allowed->plan.palette_changes.size(), 2u);
  for (const auto& change : allowed->plan.palette_changes) {
    EXPECT_EQ(change.group_name, "ow_main");
    EXPECT_EQ(change.palette_index, 0);
    EXPECT_TRUE(change.color_index == 21 || change.color_index == 22);
  }
}

TEST_F(CatalogDropAllocationTest,
       RefusesUnownedSlotsWhenReservationsEmptyOrExhausted) {
  const auto art = Make3bppTile16Preview(16, 16, 0x001F);

  auto no_palettes = reservations_;
  no_palettes.palette_rows.clear();
  EXPECT_EQ(PlanCatalogDropAllocation(art, no_palettes, context_, 0, 0)
                .status()
                .code(),
            absl::StatusCode::kFailedPrecondition);

  auto no_chars = reservations_;
  no_chars.character_ranges.clear();
  EXPECT_EQ(
      PlanCatalogDropAllocation(art, no_chars, context_, 0, 0).status().code(),
      absl::StatusCode::kFailedPrecondition);

  auto no_tiles = reservations_;
  no_tiles.tile16_ranges.clear();
  EXPECT_EQ(
      PlanCatalogDropAllocation(art, no_tiles, context_, 0, 0).status().code(),
      absl::StatusCode::kFailedPrecondition);

  // Overlapping and out-of-range grants are rejected.
  auto overlapping_chars = reservations_;
  overlapping_chars.character_ranges = {{16, 6}, {20, 4}};
  EXPECT_EQ(PlanCatalogDropAllocation(art, overlapping_chars, context_, 0, 0)
                .status()
                .code(),
            absl::StatusCode::kInvalidArgument);

  auto forbidden_mask = reservations_;
  forbidden_mask.palette_rows = {{5, uint16_t{1u << 8}}};
  EXPECT_EQ(PlanCatalogDropAllocation(art, forbidden_mask, context_, 0, 0)
                .status()
                .code(),
            absl::StatusCode::kInvalidArgument);
}

TEST_F(CatalogDropAllocationTest,
       RefusesStaleContextOwnerFingerprintResourceAndPalette) {
  const auto art = Make3bppTile16Preview(16, 16, 0x001F);

  // 1. Owner mismatch.
  zelda3::GameData other_owner;
  auto stale_owner = reservations_;
  stale_owner.expected_owner = &other_owner;
  EXPECT_EQ(PlanCatalogDropAllocation(art, stale_owner, context_, 0, 0)
                .status()
                .code(),
            absl::StatusCode::kFailedPrecondition);

  // 2. Context snapshot fingerprint drift (grid changed after authorization).
  auto drifted_context = context_;
  drifted_context.grid[3] = 1;
  EXPECT_EQ(PlanCatalogDropAllocation(art, reservations_, drifted_context, 0, 0)
                .status()
                .code(),
            absl::StatusCode::kFailedPrecondition);

  // 3. Pending target resource differs from resolved context characters.
  auto stale_resource = reservations_;
  stale_resource.target_resource[0] = 0xFF;
  EXPECT_EQ(PlanCatalogDropAllocation(art, stale_resource, context_, 0, 0)
                .status()
                .code(),
            absl::StatusCode::kFailedPrecondition);

  // 4. Live GameData palette mutated after context snapshot capture.
  (*owner_.palette_groups.overworld_main.mutable_palette(0))[21] =
      gfx::SnesColor(uint16_t{0x03E0});
  EXPECT_EQ(PlanCatalogDropAllocation(art, reservations_, context_, 0, 0)
                .status()
                .code(),
            absl::StatusCode::kFailedPrecondition);
}

TEST_F(CatalogDropAllocationTest, RefusesUnsupportedPagesAndLossyConversions) {
  // Unsupported 2bpp page.
  CatalogAssetPreview bpp2;
  bpp2.width = 16;
  bpp2.height = 16;
  bpp2.bpp = 2;
  bpp2.palette = {0, 0x001F, 0x03E0, 0x7C00};
  bpp2.indexed_pixels.assign(16 * 16, 1);
  EXPECT_EQ(BuildCatalogImportAsset(bpp2).status().code(),
            absl::StatusCode::kFailedPrecondition);

  // Non-Tile16-aligned dimensions (24x16).
  auto unaligned = Make3bppTile16Preview(16, 16, 0x001F);
  unaligned.width = 24;
  unaligned.indexed_pixels.assign(24 * 16, 1);
  EXPECT_EQ(BuildCatalogImportAsset(unaligned).status().code(),
            absl::StatusCode::kInvalidArgument);

  // Unloaded metadata-only RGBA preview.
  CatalogAssetPreview unloaded_rgba;
  unloaded_rgba.width = 16;
  unloaded_rgba.height = 16;
  unloaded_rgba.is_rgba = true;
  unloaded_rgba.rgba_source_loaded = false;
  unloaded_rgba.rgba_pixels.assign(16 * 16 * 4, 0);
  EXPECT_EQ(BuildCatalogImportAsset(unloaded_rgba).status().code(),
            absl::StatusCode::kFailedPrecondition);

  // Partial alpha in RGBA preview.
  CatalogAssetPreview partial_rgba = unloaded_rgba;
  partial_rgba.rgba_source_loaded = true;
  partial_rgba.rgba_pixels[0] = 255;
  partial_rgba.rgba_pixels[3] = 128;
  EXPECT_EQ(BuildCatalogImportAsset(partial_rgba).status().code(),
            absl::StatusCode::kFailedPrecondition);

  // Non-exact BGR555 RGB888 color (channel 13 does not round-trip 5-bit SNES).
  CatalogAssetPreview non_bgr555 = unloaded_rgba;
  non_bgr555.rgba_source_loaded = true;
  non_bgr555.rgba_pixels[0] = 13;
  non_bgr555.rgba_pixels[3] = 255;
  EXPECT_EQ(BuildCatalogImportAsset(non_bgr555).status().code(),
            absl::StatusCode::kFailedPrecondition);

  // 4bpp indexed preview using 15 distinct opaque colors (including index 8).
  CatalogAssetPreview fifteen_colors;
  fifteen_colors.width = 16;
  fifteen_colors.height = 16;
  fifteen_colors.bpp = 4;
  fifteen_colors.palette.resize(16);
  for (int i = 0; i < 16; ++i)
    fifteen_colors.palette[i] = static_cast<uint16_t>(i * 0x0021);
  fifteen_colors.indexed_pixels.assign(16 * 16, 0);
  for (int i = 1; i < 16; ++i)
    fifteen_colors.indexed_pixels[static_cast<size_t>(i)] =
        static_cast<uint8_t>(i);
  EXPECT_EQ(BuildCatalogImportAsset(fifteen_colors).status().code(),
            absl::StatusCode::kFailedPrecondition);
}

TEST_F(CatalogDropAllocationTest,
       Converts4bppWithIndex8AndExactBgr555RgbaLosslessly) {
  // 4bpp preview using index 8 alongside index 1 remaps index 8 losslessly.
  CatalogAssetPreview art_4bpp;
  art_4bpp.width = 16;
  art_4bpp.height = 16;
  art_4bpp.bpp = 4;
  art_4bpp.palette.assign(16, 0);
  art_4bpp.palette[1] = 0x001F;
  art_4bpp.palette[8] = 0x03E0;
  art_4bpp.indexed_pixels.assign(16 * 16, 0);
  for (int y = 0; y < 8; ++y) {
    for (int x = 0; x < 8; ++x) {
      art_4bpp.indexed_pixels[static_cast<size_t>(y * 16 + x)] =
          (x < 4) ? 1 : 8;
    }
  }
  const auto plan_4bpp =
      PlanCatalogDropAllocation(art_4bpp, reservations_, context_, 0, 0);
  ASSERT_TRUE(plan_4bpp.ok()) << plan_4bpp.status();
  EXPECT_FALSE(plan_4bpp->asset.palettes[0].colors[8].has_value());
  EXPECT_EQ(plan_4bpp->plan.palette_changes.size(), 2u);

  // Exact BGR555 RGBA preview with binary alpha converts losslessly.
  CatalogAssetPreview art_rgba;
  art_rgba.width = 16;
  art_rgba.height = 16;
  art_rgba.is_rgba = true;
  art_rgba.rgba_source_loaded = true;
  art_rgba.rgba_pixels.assign(16 * 16 * 4, 0);
  for (int y = 0; y < 8; ++y) {
    for (int x = 0; x < 8; ++x) {
      const size_t offset = static_cast<size_t>(y * 16 + x) * 4;
      art_rgba.rgba_pixels[offset + 0] = gfx::ExpandSnesChannel(31);  // R=255
      art_rgba.rgba_pixels[offset + 1] = 0;
      art_rgba.rgba_pixels[offset + 2] = 0;
      art_rgba.rgba_pixels[offset + 3] = 255;
    }
  }
  const auto plan_rgba =
      PlanCatalogDropAllocation(art_rgba, reservations_, context_, 0, 0);
  ASSERT_TRUE(plan_rgba.ok()) << plan_rgba.status();
  ASSERT_EQ(plan_rgba->plan.palette_changes.size(), 1u);
  EXPECT_EQ(plan_rgba->plan.palette_changes[0].new_color.snes(), 0x001F);
}

}  // namespace
}  // namespace yaze::editor
