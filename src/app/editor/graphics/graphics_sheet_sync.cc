#include "app/editor/graphics/graphics_sheet_sync.h"

#include <algorithm>

#include "absl/strings/str_format.h"
#include "app/editor/graphics/graphics_editor_state.h"
#include "app/editor/graphics/graphics_plane_check.h"
#include "app/gfx/resource/arena.h"
#include "util/macro.h"
#include "zelda3/game_data.h"
#include "zelda3/graphics_sheet_store.h"

namespace yaze::editor {

namespace {

constexpr size_t kSheetBytes = zelda3::GraphicsSheetStore::kSheetBytes;

}  // namespace

SheetPixelDiff MakeSheetPixelDiff(uint16_t sheet,
                                  absl::Span<const uint8_t> before,
                                  absl::Span<const uint8_t> after) {
  SheetPixelDiff diff;
  diff.sheet = sheet;
  const size_t size = std::min(before.size(), after.size());
  for (size_t i = 0; i < size; ++i) {
    if (before[i] != after[i]) {
      diff.offsets.push_back(static_cast<uint16_t>(i));
      diff.before.push_back(before[i]);
      diff.after.push_back(after[i]);
    }
  }
  return diff;
}

void AttachSheetStore(GraphicsEditorState& state, zelda3::GameData* game_data) {
  if (state.game_data != game_data) {
    state.ClearSourceContext();
    state.ClearPreviewPalettes();
  }
  state.game_data = game_data;
  state.arena_revisions.fill(0);
  if (game_data == nullptr) {
    return;
  }
  for (uint16_t sheet = 0; sheet < state.arena_revisions.size(); ++sheet) {
    state.arena_revisions[sheet] = game_data->sheet_store.Revision(sheet);
  }
}

zelda3::GraphicsSheetStore* ActiveSheetStore(const GraphicsEditorState& state) {
  if (state.game_data == nullptr ||
      gfx::Arena::Get().gfx_sheets_owner() != state.game_data) {
    return nullptr;
  }
  return &state.game_data->sheet_store;
}

void RefreshArenaSheet(GraphicsEditorState& state, uint16_t sheet) {
  auto* store = ActiveSheetStore(state);
  if (store == nullptr || !store->HasSheet(sheet)) {
    return;
  }
  auto& bitmap = gfx::Arena::Get().mutable_gfx_sheets()->at(sheet);
  if (!bitmap.is_active() || bitmap.vector().size() != kSheetBytes) {
    return;  // not on screen; nothing to refresh
  }
  const auto pixels = store->Sheet(sheet);
  if (!std::equal(pixels.begin(), pixels.end(), bitmap.vector().begin())) {
    bitmap.set_data(std::vector<uint8_t>(pixels.begin(), pixels.end()));
    gfx::Arena::Get().NotifySheetModified(sheet);
  }
  state.arena_revisions[sheet] = store->Revision(sheet);
}

absl::Status CommitSheetPixels(GraphicsEditorState& state, uint16_t sheet,
                               absl::Span<const uint8_t> pixels) {
  auto* store = ActiveSheetStore(state);
  if (store == nullptr) {
    return absl::FailedPreconditionError(
        "Graphics for this ROM are not loaded, or another open ROM's sheets "
        "are on screen");
  }
  const uint64_t revision = store->Revision(sheet);
  if (absl::Status written = store->WriteSheet(sheet, pixels); !written.ok()) {
    return written;
  }
  RefreshArenaSheet(state, sheet);
  if (store->Revision(sheet) != revision) {
    state.MarkSheetModified(sheet);
  }
  return absl::OkStatus();
}

absl::Status ApplySheetPixelDiff(GraphicsEditorState& state,
                                 const SheetPixelDiff& diff, bool redo) {
  auto* store = ActiveSheetStore(state);
  if (store == nullptr || !store->HasSheet(diff.sheet)) {
    return absl::FailedPreconditionError(absl::StrFormat(
        "Sheet 0x%02X is not in this ROM's loaded graphics", diff.sheet));
  }
  if (diff.world) {
    // Never reconstruct a missing world from the currently visible sheet.
    RETURN_IF_ERROR(CheckGraphicsPlane(state, diff.sheet, diff.world,
                                       /*require_visible=*/false));
  }
  if (diff.offsets.size() != diff.before.size() ||
      diff.offsets.size() != diff.after.size()) {
    return absl::InvalidArgumentError("Incomplete graphics history.");
  }
  const auto current =
      diff.world.has_value()
          ? state.game_data->GraphicsSheetPixels(diff.sheet, diff.world)
          : store->Sheet(diff.sheet);
  std::vector<uint8_t> pixels(current.begin(), current.end());
  const auto& values = redo ? diff.after : diff.before;
  for (size_t i = 0; i < diff.offsets.size(); ++i) {
    const auto offset = diff.offsets[i];
    if (offset >= pixels.size()) {
      return absl::InvalidArgumentError("Invalid graphics history offset.");
    }
    if (diff.world && current[offset] != (redo ? diff.before : diff.after)[i]) {
      return absl::FailedPreconditionError(
          "World pixels changed since this edit.");
    }
    pixels[offset] = values[i];
  }
  if (diff.world.has_value()) {
    auto& data = *state.game_data;
    if (data.gfx_sheet_window &&
        data.gfx_sheet_window->ContainsSheet(diff.sheet)) {
      data.SetWindowSheetPixels(*diff.world, diff.sheet, pixels);
    } else {
      data.source_world_sheet_pixels[static_cast<size_t>(*diff.world)]
                                    [diff.sheet] = pixels;
    }
    if (state.oosg_edit_world == *diff.world) {
      RETURN_IF_ERROR(store->WriteSheet(diff.sheet, pixels));
      RefreshArenaSheet(state, diff.sheet);
    }
    state.modified_sheets.insert(diff.sheet);
    state.oosg_modified_worlds[diff.sheet].insert(*diff.world);
    return absl::OkStatus();
  }
  RETURN_IF_ERROR(CommitSheetPixels(state, diff.sheet, pixels));
  // Undo and redo leave the sheet different from the ROM either way.
  state.MarkSheetModified(diff.sheet);
  return absl::OkStatus();
}

int SyncArenaFromStore(GraphicsEditorState& state) {
  auto* store = ActiveSheetStore(state);
  if (store == nullptr) {
    return 0;
  }
  int refreshed = 0;
  for (uint16_t sheet = 0; sheet < state.arena_revisions.size(); ++sheet) {
    if (store->Revision(sheet) != state.arena_revisions[sheet]) {
      RefreshArenaSheet(state, sheet);
      ++refreshed;
    }
  }
  return refreshed;
}

bool CanEditOosgWorldSheet(const GraphicsEditorState& state, uint16_t sheet) {
  if (state.game_data == nullptr) {
    return false;
  }
  if (state.game_data->gfx_sheet_window.has_value() &&
      state.game_data->gfx_sheet_window->ContainsSheet(sheet)) {
    return true;
  }
  // Source-only projects may still have per-world rows without a ROM header.
  for (size_t w = 0; w < zelda3::kGfxSheetWindowMaxWorlds; ++w) {
    if (state.game_data->HasSourceWorldSheetForWorld(
            sheet, static_cast<zelda3::GfxSheetWindowWorld>(w))) {
      return true;
    }
  }
  return false;
}

int OosgEditableWorldCount(const GraphicsEditorState& state) {
  if (state.game_data == nullptr) {
    return 0;
  }
  if (state.game_data->gfx_sheet_window.has_value()) {
    return static_cast<int>(state.game_data->gfx_sheet_window->world_count);
  }
  // Source-only: expose every world that has at least one sheet claim, up to 5.
  int max_world = 0;
  for (size_t w = 0; w < zelda3::kGfxSheetWindowMaxWorlds; ++w) {
    if (!state.game_data->source_world_sheet_pixels[w].empty()) {
      max_world = static_cast<int>(w) + 1;
    }
  }
  return max_world;
}

const char* OosgWorldDisplayName(zelda3::GfxSheetWindowWorld world) {
  switch (world) {
    case zelda3::GfxSheetWindowWorld::kLightWorld:
      return "LW";
    case zelda3::GfxSheetWindowWorld::kDarkWorld:
      return "DW";
    case zelda3::GfxSheetWindowWorld::kSpecialWorld:
      return "Special";
    case zelda3::GfxSheetWindowWorld::kDungeon:
      return "Dungeon";
    case zelda3::GfxSheetWindowWorld::kMinish:
      return "Minish";
  }
  return "?";
}

absl::Status LoadOosgWorldIntoEditor(GraphicsEditorState& state, uint16_t sheet,
                                     zelda3::GfxSheetWindowWorld world) {
  auto* store = ActiveSheetStore(state);
  if (store == nullptr || !store->HasSheet(sheet)) {
    return absl::FailedPreconditionError(
        "Graphics for this ROM are not loaded");
  }
  if (state.game_data == nullptr) {
    return absl::FailedPreconditionError("No game data");
  }
  const auto pixels = state.game_data->GraphicsSheetPixels(sheet, world);
  if (pixels.size() != kSheetBytes) {
    return absl::NotFoundError(absl::StrFormat(
        "No %s plane for sheet $%02X", OosgWorldDisplayName(world), sheet));
  }
  const auto current = store->Sheet(sheet);
  if (current.size() == pixels.size() &&
      std::equal(pixels.begin(), pixels.end(), current.begin())) {
    RefreshArenaSheet(state, sheet);
    return absl::OkStatus();
  }
  RETURN_IF_ERROR(store->WriteSheet(sheet, pixels));
  RefreshArenaSheet(state, sheet);
  return absl::OkStatus();
}

void SyncEditorSheetToOosgWindow(GraphicsEditorState& state, uint16_t sheet,
                                 zelda3::GfxSheetWindowWorld world) {
  auto* store = ActiveSheetStore(state);
  if (store == nullptr || !store->HasSheet(sheet) ||
      state.game_data == nullptr) {
    return;
  }
  const auto pixels = store->Sheet(sheet);
  if (pixels.size() != kSheetBytes) {
    return;
  }
  auto& data = *state.game_data;
  if (data.gfx_sheet_window && data.gfx_sheet_window->ContainsSheet(sheet)) {
    data.SetWindowSheetPixels(world, sheet, pixels);
  } else if (data.HasSourceWorldSheetForWorld(sheet, world)) {
    data.source_world_sheet_pixels[static_cast<size_t>(world)][sheet] =
        std::vector<uint8_t>(pixels.begin(), pixels.end());
  }
}

}  // namespace yaze::editor
