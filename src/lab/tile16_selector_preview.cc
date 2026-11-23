#include "lab/tile16_selector_preview.h"

#include <algorithm>

#include "app/editor/overworld/ui/tiles/tile16_selector_toolbar.h"
#include "app/gfx/resource/arena.h"

namespace yaze::lab {
namespace {
constexpr int kColumns = 8;
constexpr int kTiles = 64;
constexpr int kTileSize = 16;
constexpr int kAtlasWidth = kColumns * kTileSize;

int PixelOffset(int id, int y) {
  return (id / kColumns * kTileSize + y) * kAtlasWidth +
         id % kColumns * kTileSize;
}
}  // namespace

Tile16SelectorPreview::Tile16SelectorPreview(gfx::IRenderer& renderer)
    : renderer_(renderer),
      canvas_(&renderer, "LabTile16Canvas"),
      grid_("LabTile16", {.tile_size = kTileSize,
                          .display_scale = 1.5f,
                          .tiles_per_row = kColumns,
                          .total_tiles = kTiles}) {
  grid_.AttachCanvas(&canvas_);
  canvas_.SetShowBuiltinContextMenu(false);
  usage_.tile_count = kTiles;
  usage_.map_counts.resize(kTiles);
  usage_.asm_hit.resize(kTiles);
  usage_.current_map_counts.resize(kTiles);
  usage_.current_area_counts.resize(kTiles);
  usage_.current_world_counts.resize(kTiles);
  usage_.expanded_threshold = 48;
  std::vector<uint8_t> pixels(kAtlasWidth * kAtlasWidth);
  for (int id = 0; id < kTiles; ++id) {
    usage_.map_counts[id] = id % 4;
    usage_.current_map_counts[id] = id < 16 ? id % 4 : 0;
    usage_.current_area_counts[id] = id < 32 ? id % 4 : 0;
    usage_.current_world_counts[id] = id < 48 ? id % 4 : 0;
    for (int y = 0; y < kTileSize; ++y) {
      for (int x = 0; x < kTileSize; ++x) {
        // Indexed swatches make changes in tile identity and order visible.
        pixels[PixelOffset(id, y) + x] =
            1 + ((id / 8 + y / 4) ^ (id % 8 + x / 4)) % 6;
      }
    }
  }
  editor::FinalizeTile16UsageSnapshot(&usage_);
  atlas_.Create(kAtlasWidth, kAtlasWidth, 8, pixels);
  atlas_.SetPalette(std::vector<SDL_Color>{{0, 0, 0, 255},
                                           {45, 61, 75, 255},
                                           {68, 102, 110, 255},
                                           {90, 142, 129, 255},
                                           {135, 175, 130, 255},
                                           {202, 191, 149, 255},
                                           {222, 216, 181, 255}});
  atlas_.set_texture(renderer_.CreateTexture(kAtlasWidth, kAtlasWidth));
  renderer_.UpdateTexture(atlas_.texture(), atlas_);
}

Tile16SelectorPreview::~Tile16SelectorPreview() {
  gfx::Arena::Get().RetireBitmap(atlas_);
  gfx::Arena::Get().DrainRetiredBitmaps(&renderer_);
}

void Tile16SelectorPreview::CloneTile(int source, int dest) {
  auto& pixels = atlas_.mutable_data();
  for (int y = 0; y < kTileSize; ++y) {
    std::copy_n(pixels.begin() + PixelOffset(source, y), kTileSize,
                pixels.begin() + PixelOffset(dest, y));
  }
  atlas_.UpdateSurfacePixels();
  renderer_.UpdateTexture(atlas_.texture(), atlas_);
}

void Tile16SelectorPreview::Draw() {
  const int tile = grid_.GetSelectedTileID();
  const auto action = editor::DrawTile16SelectorToolbar(usage_, filter_, tile);
  if (action.filter) {
    filter_ = *action.filter;
    auto order = editor::FilterTile16DisplayOrder(usage_, filter_, {});
    if (order.replace_order)
      grid_.SetDisplayOrder(std::move(order.order));
    else
      grid_.ClearDisplayOrder();
  }
  if (action.select_tile)
    grid_.SetSelectedTile(*action.select_tile);
  if (action.clone_selected) {
    if (auto dest = editor::FindFirstUnusedTile16(usage_, tile)) {
      CloneTile(tile, *dest);
      grid_.SetSelectedTile(*dest);
    }
  }
  grid_.DrawFilterBar();
  ImGui::SameLine();
  ImGui::TextDisabled("0x%03X", grid_.GetSelectedTileID());
  if (ImGui::BeginChild("##LabTile16Grid")) {
    canvas_.SetCanvasSize(grid_.GetGridContentSize());
    grid_.Render(atlas_, atlas_.texture() != nullptr);
  }
  ImGui::EndChild();
}
}  // namespace yaze::lab
