#include "app/editor/graphics/graphics_palette_preview.h"

#include <algorithm>
#include <vector>

#include "app/editor/graphics/palette_controls_panel_internal.h"
#include "app/gfx/resource/arena.h"
#include "app/gfx/util/palette_manager.h"
#include "app/platform/sdl_compat.h"
#include "core/custom_gfx_manifest.h"
#include "zelda3/game_data.h"

namespace yaze::editor {
namespace {

absl::StatusOr<GraphicsPalettePreview> BuildPreviewFromPalette(
    const gfx::SnesPalette& palette, const std::string& layout_group,
    int group_size, int row, int half_offset) {
  const auto layout =
      internal::GetPaletteRowLayout(layout_group, palette.size());
  const int rows =
      internal::GetPaletteRowCount(palette.size(), layout.colors_per_row);
  if (row < 0 || row >= rows) {
    return absl::InvalidArgumentError("Preview palette row is unavailable");
  }
  if (half_offset != 0 && half_offset != 8) {
    return absl::InvalidArgumentError(
        "Preview palette half must be LOW (0) or HIGH (8)");
  }

  // Packed ROM rows omit index zero. A resolved CGRAM snapshot includes
  // it. HIGH displays indices 9..15, which are offsets 8..14 when packed.
  const size_t stride = layout.colors_per_row;
  const size_t start = static_cast<size_t>(row) * stride;
  // A custom eight-color row includes its transparent index. The named
  // 3D group also has eight entries but stores its colors packed.
  const bool explicit_zero = layout.has_explicit_transparent ||
                             (layout_group.empty() && palette.size() == 8);
  const size_t first =
      (explicit_zero ? 1u : 0u) + (stride >= 15 ? half_offset : 0);
  std::vector<gfx::SnesColor> colors(8, gfx::SnesColor(uint16_t{0}));
  colors[0].set_transparent(true);
  for (size_t i = 0;
       i < 7 && first + i < stride && start + first + i < palette.size(); ++i) {
    colors[i + 1] = palette[start + first + i];
    colors[i + 1].set_transparent(false);
  }
  return GraphicsPalettePreview{gfx::SnesPalette(colors), group_size, rows};
}

struct ResolvedPaletteRef {
  const gfx::SnesPalette* palette = nullptr;
  gfx::SnesPalette owned_palette;
  const gfx::SnesPalette& colors() const {
    return palette ? *palette : owned_palette;
  }
  std::string layout_group;
  int group_size = 1;
};

absl::StatusOr<ResolvedPaletteRef> ResolvePaletteSource(
    zelda3::GameData& data, const GraphicsPaletteSelection& selection) {
  ResolvedPaletteRef ref;
  if (selection.group.empty()) {
    if (selection.custom_palette.has_value()) {
      ref.palette = &*selection.custom_palette;
      // Empty group selects size-based layout detection (including 256
      // explicit CGRAM entries from a scene).
      ref.group_size = 1;
      return ref;
    }
    if (!selection.pal_file.empty()) {
      auto pal_or = LoadBgr555SnesPaletteFile(selection.pal_file);
      if (!pal_or.ok()) {
        return pal_or.status();
      }
      ref.owned_palette = std::move(*pal_or);
      // Access owned data after the StatusOr move, never through a pointer
      // to the local object's former address.
      ref.group_size = 1;
      return ref;
    }
    return absl::InvalidArgumentError("Preview palette is unavailable");
  }

  auto* group = data.palette_groups.get_group(selection.group);
  if (!group || selection.palette < 0 ||
      selection.palette >= static_cast<int>(group->size())) {
    return absl::InvalidArgumentError("Preview palette is unavailable");
  }
  ref.palette = &group->palette_ref(selection.palette);
  ref.layout_group = selection.group;
  ref.group_size = static_cast<int>(group->size());
  return ref;
}

}  // namespace

absl::StatusOr<gfx::SnesPalette> LoadBgr555SnesPaletteFile(
    const std::filesystem::path& pal_path) {
  auto words_or = core::LoadBgr555PaletteFile(pal_path);
  if (!words_or.ok()) {
    return words_or.status();
  }
  gfx::SnesPalette pal;
  for (uint16_t word : *words_or) {
    pal.AddColor(gfx::SnesColor(word));
  }
  return pal;
}

absl::StatusOr<GraphicsPalettePreview> ResolveGraphicsPreviewPalette(
    zelda3::GameData& data, const GraphicsPaletteSelection& selection) {
  auto ref_or = ResolvePaletteSource(data, selection);
  if (!ref_or.ok()) {
    return ref_or.status();
  }
  return BuildPreviewFromPalette(ref_or->colors(), ref_or->layout_group,
                                 ref_or->group_size, selection.row,
                                 selection.half_offset);
}

absl::StatusOr<GraphicsPaletteLayoutInfo> InspectGraphicsPreviewPaletteLayout(
    zelda3::GameData& data, const GraphicsPaletteSelection& selection) {
  auto ref_or = ResolvePaletteSource(data, selection);
  if (!ref_or.ok()) {
    return ref_or.status();
  }
  const auto layout = internal::GetPaletteRowLayout(ref_or->layout_group,
                                                    ref_or->colors().size());
  const int rows = internal::GetPaletteRowCount(ref_or->colors().size(),
                                                layout.colors_per_row);
  return GraphicsPaletteLayoutInfo{
      .palette_count = ref_or->group_size,
      .row_count = rows,
      .supports_half_offset = layout.colors_per_row >= 15,
  };
}

absl::Status SetGraphicsPreviewPalette(
    GraphicsEditorState& state, uint16_t sheet,
    std::optional<GraphicsPaletteSelection> selection) {
  auto& arena = gfx::Arena::Get();
  if (!state.game_data || arena.gfx_sheets_owner() != state.game_data ||
      sheet >= arena.gfx_sheets().size()) {
    return absl::FailedPreconditionError("This ROM's graphics are not active");
  }
  auto& bitmap = arena.mutable_gfx_sheets()->at(sheet);
  const auto* current = platform::GetSurfacePalette(bitmap.surface());
  if (!bitmap.is_active() || !current) {
    return absl::FailedPreconditionError("This sheet has no display palette");
  }

  std::vector<SDL_Color> colors;
  if (selection) {
    const auto resolved =
        ResolveGraphicsPreviewPalette(*state.game_data, *selection);
    if (!resolved.ok()) {
      return resolved.status();
    }
    for (size_t i = 0; i < resolved->colors.size(); ++i) {
      const auto rgb = resolved->colors[i].rgb();
      colors.push_back({static_cast<Uint8>(rgb.x), static_cast<Uint8>(rgb.y),
                        static_cast<Uint8>(rgb.z),
                        static_cast<Uint8>(i == 0 ? 0 : 255)});
    }
  } else {
    const auto* loaded = platform::GetSurfacePalette(
        state.game_data->gfx_bitmaps[sheet].surface());
    if (!loaded) {
      return absl::FailedPreconditionError("Loaded colors are unavailable");
    }
    colors.assign(loaded->colors,
                  loaded->colors + std::min(8, loaded->ncolors));
  }
  bool changed = current->ncolors < static_cast<int>(colors.size());
  for (size_t i = 0; !changed && i < colors.size(); ++i) {
    const auto& a = colors[i];
    const auto& b = current->colors[i];
    changed = a.r != b.r || a.g != b.g || a.b != b.b || a.a != b.a;
  }
  if (changed) {
    bitmap.SetPalette(colors);
    arena.NotifySheetModified(sheet);
  }
  if (selection) {
    state.preview_palettes[sheet] = std::move(*selection);
  } else {
    state.preview_palettes.erase(sheet);
  }
  return absl::OkStatus();
}

absl::Status SetGraphicsPreviewPaletteForAllSheets(
    GraphicsEditorState& state,
    std::optional<GraphicsPaletteSelection> selection) {
  if (!state.game_data ||
      gfx::Arena::Get().gfx_sheets_owner() != state.game_data) {
    return absl::FailedPreconditionError("This ROM's graphics are not active");
  }
  if (selection) {
    const auto resolved =
        ResolveGraphicsPreviewPalette(*state.game_data, *selection);
    if (!resolved.ok()) {
      return resolved.status();
    }
  }
  // Inactive sheets have no display palette; they keep loaded colors.
  for (uint16_t sheet = 0; sheet < zelda3::kNumGfxSheets; ++sheet) {
    SetGraphicsPreviewPalette(state, sheet, selection).IgnoreError();
  }
  state.browser_palette = std::move(selection);
  return absl::OkStatus();
}

void RefreshGraphicsPreviewPalettes(GraphicsEditorState& state) {
  auto& manager = gfx::PaletteManager::Get();
  if (manager.IsManaging(state.game_data) && state.source_context &&
      state.source_context->owner == state.game_data) {
    auto& context = *state.source_context;
    const auto revision = manager.ColorRevision(state.game_data);
    if (context.refresh_palettes && context.palette_revision != revision) {
      const auto status = context.refresh_palettes(context);
      context.palette_error = status.ok() ? "" : std::string(status.message());
      context.palette_revision = revision;
    }
  }
  for (const auto& [sheet, selection] : state.preview_palettes) {
    SetGraphicsPreviewPalette(state, sheet, selection).IgnoreError();
  }
}

}  // namespace yaze::editor
