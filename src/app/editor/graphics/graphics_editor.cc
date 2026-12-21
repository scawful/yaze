// Related header
#include "graphics_editor.h"
#include "app/editor/graphics/graphics_palette_preview.h"
#include "app/editor/graphics/graphics_usage_palette.h"
#include "app/editor/graphics/palette_pixel_command.h"
#include "app/editor/graphics/pixel_index_command.h"
#include "util/i18n/tr.h"

// C++ standard library headers
#include <algorithm>
#include <cmath>
#include <filesystem>
#include <map>
#include <optional>
#include <set>

// Third-party library headers
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "imgui/imgui.h"
#include "imgui/misc/cpp/imgui_stdlib.h"

// Project headers
#include "app/editor/editor_manager.h"
#include "app/editor/events/core_events.h"
#include "app/editor/graphics/panels/graphics_editor_panels.h"
#include "app/editor/graphics/resolved_graphics_context_view.h"
#include "app/editor/menu/menu_shortcut_labels.h"
#include "app/editor/menu/status_bar.h"
#include "app/editor/registry/content_registry.h"
#include "app/editor/shell/feedback/toast_manager.h"
#include "app/editor/system/session/user_settings.h"
#include "app/editor/system/workspace/workspace_window_manager.h"
#include "app/gfx/core/bitmap.h"
#include "app/gfx/debug/performance/performance_profiler.h"
#include "app/gfx/resource/arena.h"
#include "app/gfx/types/sheet_role_palette_table.h"
#include "app/gfx/types/snes_palette.h"
#include "app/gfx/types/snes_tile.h"
#include "app/gfx/util/compression.h"
#include "app/gfx/util/scad_format.h"
#include "app/gui/canvas/canvas.h"
#include "app/gui/core/color.h"
#include "app/gui/core/icons.h"
#include "app/gui/core/input.h"
#include "app/gui/core/style.h"
#include "app/gui/core/ui_helpers.h"
#include "app/gui/imgui_memory_editor.h"
#include "app/gui/widgets/asset_browser.h"
#include "app/gui/widgets/centered_icon_button.h"
#include "app/platform/window.h"
#include "core/gfx_sheet_policy_adapter.h"
#include "core/graphics_sheet_labels.h"
#include "core/project.h"
#include "core/rom_settings.h"
#include "rom/rom.h"
#include "rom/rom_diff.h"
#include "rom/snes.h"
#include "util/file_util.h"
#include "util/log.h"
#include "util/macro.h"
#include "zelda3/dungeon/room.h"
#include "zelda3/gfx_sheet_storage.h"
#include "zelda3/overworld/overworld_map.h"

namespace yaze {
namespace editor {

using gfx::kPaletteGroupAddressesKeys;
using ImGui::Button;
using ImGui::InputInt;
using ImGui::InputText;
using ImGui::SameLine;

namespace {

zelda3::GfxSheetPointerTables ResolveVanillaGfxPointerTables(
    const zelda3::GameData* game_data) {
  const auto version_constants =
      zelda3::kVersionConstantsMap.at(game_data->version);
  zelda3::GfxSheetPointerTables tables;
  tables.bank = core::RomSettings::Get().GetAddressOr(
      core::RomAddressKey::kOverworldGfxPtr1,
      version_constants.kOverworldGfxPtr1);
  tables.high = core::RomSettings::Get().GetAddressOr(
      core::RomAddressKey::kOverworldGfxPtr2,
      version_constants.kOverworldGfxPtr2);
  tables.low = core::RomSettings::Get().GetAddressOr(
      core::RomAddressKey::kOverworldGfxPtr3,
      version_constants.kOverworldGfxPtr3);
  return tables;
}

bool IsOracleAsmOwnedGfxSheet(uint16_t sheet_id) {
  return sheet_id == 0xB3 || sheet_id == 0xB6 || sheet_id == 0xBA ||
         sheet_id == 0xD7 || (sheet_id >= 0xDF && sheet_id <= 0xF6) ||
         sheet_id == 0xFD || sheet_id == 0xFE;
}

std::optional<std::string_view> WorkbenchViewIdForPanelId(
    std::string_view window_id) {
  if (window_id == "graphics.sheet_browser_v2") {
    return "sheets";
  }
  if (window_id == "graphics.scratch") {
    return "scratch";
  }
  if (window_id == "graphics.palette_controls") {
    return "palette";
  }
  if (window_id == "graphics.image_import") {
    return "import";
  }
  if (window_id == "graphics.usage_preview") {
    return "usage";
  }
  return std::nullopt;
}

}  // namespace

std::vector<EditorViewSpec> BuildGraphicsWorkbenchSpecs(
    GraphicsWorkbenchViewCallbacks callbacks) {
  std::vector<EditorViewSpec> views;
  views.reserve(5);
  views.push_back({
      .id = "sheets",
      .title = "Sheets",
      .default_side = EditorFrameSide::kLeft,
      .open = true,
      .fill = true,
      .preferred_em = 18.0f,
      .min_em = 7.0f,
      .body_flags =
          ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse,
      .draw_body = std::move(callbacks.draw_sheets),
  });
  views.push_back({
      .id = "scratch",
      .title = "Scratch & Assets",
      .default_side = EditorFrameSide::kLeft,
      .open = false,
      .fill = false,
      .preferred_em = 12.0f,
      .min_em = 5.0f,
      .body_flags = ImGuiWindowFlags_None,
      .draw_body = std::move(callbacks.draw_scratch),
  });
  views.push_back({
      .id = "palette",
      .title = "Palette",
      .default_side = EditorFrameSide::kRight,
      .open = true,
      .fill = false,
      .preferred_em = 14.0f,
      .min_em = 6.0f,
      .body_flags = ImGuiWindowFlags_None,
      .draw_body = std::move(callbacks.draw_palette),
  });
  views.push_back({
      .id = "import",
      .title = "Image Import",
      .default_side = EditorFrameSide::kRight,
      .open = false,
      .fill = false,
      .preferred_em = 14.0f,
      .min_em = 6.0f,
      .body_flags = ImGuiWindowFlags_None,
      .draw_body = std::move(callbacks.draw_import),
  });
  views.push_back({
      .id = "usage",
      .title = "Usage Preview",
      .default_side = EditorFrameSide::kRight,
      .open = true,
      .fill = true,
      .preferred_em = 14.0f,
      .min_em = 6.0f,
      .body_flags = ImGuiWindowFlags_None,
      .draw_body = std::move(callbacks.draw_usage),
  });
  return views;
}

absl::Status GraphicsEditor::BeginSaveTransaction() {
  // A floating paste has visible pixels but no committed sheet diff. Do not
  // report it saved or choose its placement on the user's behalf.
  if (state_.selection.is_floating)
    return absl::FailedPreconditionError(
        "Commit or cancel the floating paste in Graphics before saving "
        "(Enter to commit, Esc to cancel)");
  if (pixel_editor_panel_) {
    pixel_editor_panel_->FinishReleasedGesture();
    if (pixel_editor_panel_->HasActiveStroke())
      return absl::FailedPreconditionError(
          "Finish the pixel stroke before saving");
  }
  save_transaction_modified_sheets_ = state_.modified_sheets;
  save_transaction_modified_worlds_ = state_.oosg_modified_worlds;
  if (auto* data = game_data()) {
    save_transaction_unclaimed_sheets_ = data->unclaimed_gfx_sheets;
  } else {
    save_transaction_unclaimed_sheets_.reset();
  }
  save_transaction_link_dirty_ =
      link_sprite_panel_ && link_sprite_panel_->HasUnsavedChanges();
  save_transaction_polyhedral_dirty_ =
      polyhedral_panel_ && polyhedral_panel_->dirty();
  save_transaction_asm_owned_warning_.clear();
  save_transaction_refusal_warning_.clear();
  return absl::OkStatus();
}

void GraphicsEditor::RollbackSaveTransaction() {
  if (save_transaction_modified_worlds_.has_value()) {
    state_.oosg_modified_worlds = std::move(*save_transaction_modified_worlds_);
    save_transaction_modified_worlds_.reset();
  }
  if (save_transaction_modified_sheets_.has_value()) {
    state_.modified_sheets = std::move(*save_transaction_modified_sheets_);
    save_transaction_modified_sheets_.reset();
  }
  if (save_transaction_unclaimed_sheets_.has_value()) {
    if (auto* data = game_data()) {
      data->unclaimed_gfx_sheets =
          std::move(*save_transaction_unclaimed_sheets_);
    }
    save_transaction_unclaimed_sheets_.reset();
  }
  if (save_transaction_link_dirty_ && link_sprite_panel_) {
    link_sprite_panel_->SetHasUnsavedChanges(true);
  }
  if (save_transaction_polyhedral_dirty_ && polyhedral_panel_) {
    polyhedral_panel_->SetDirty(true);
  }
  save_transaction_link_dirty_ = false;
  save_transaction_polyhedral_dirty_ = false;
  save_transaction_asm_owned_warning_.clear();
  save_transaction_refusal_warning_.clear();
}

void GraphicsEditor::CommitSaveTransaction() {
  save_transaction_modified_worlds_.reset();
  if (dependencies_.toast_manager != nullptr) {
    if (!save_transaction_asm_owned_warning_.empty()) {
      dependencies_.toast_manager->Show(save_transaction_asm_owned_warning_,
                                        ToastType::kWarning);
    }
    if (!save_transaction_refusal_warning_.empty()) {
      dependencies_.toast_manager->Show(save_transaction_refusal_warning_,
                                        ToastType::kWarning, 7.0f);
    }
  }
  save_transaction_modified_sheets_.reset();
  save_transaction_unclaimed_sheets_.reset();
  save_transaction_link_dirty_ = false;
  save_transaction_polyhedral_dirty_ = false;
  save_transaction_asm_owned_warning_.clear();
  save_transaction_refusal_warning_.clear();
}

void GraphicsEditor::ReportPartialSaveWarning(std::string warning) {
  if (warning.empty()) {
    return;
  }
  LOG_WARN("GraphicsEditor", "%s", warning.c_str());
  last_save_refusal_warning_ = warning;
  if (save_transaction_modified_sheets_.has_value()) {
    save_transaction_refusal_warning_ = std::move(warning);
  } else if (dependencies_.toast_manager != nullptr) {
    dependencies_.toast_manager->Show(warning, ToastType::kWarning, 7.0f);
  }
}

void GraphicsEditor::InvalidateRomBackedState() {
  ++rom_reload_generation_;
  if (custom_preview_cache_) {
    custom_preview_cache_->Clear();
  }
  last_custom_manifest_.reset();
  state_.open_sheets.clear();
  state_.selected_sheets.clear();
  state_.requested_sheet_tab.reset();
  state_.tile_highlight.Clear();
  state_.ClearSourceContext();
  state_.ClearPreviewPalettes();
  state_.arena_revisions.fill(0);
  if (usage_preview_view_) {
    usage_preview_view_->Reset();
    usage_preview_view_->SetRom(rom_);
  }
  if (trade_chain_panel_) {
    trade_chain_panel_->InvalidateRawIconPreviews();
  }
  if (sheet_browser_panel_) {
    sheet_browser_panel_->SetDataSources(
        rom_, game_data_,
        [this]() -> const project::YazeProject* { return project(); });
  }
  if (pixel_editor_panel_) {
    pixel_editor_panel_->SetRom(rom_);
  }
  if (link_sprite_panel_) {
    link_sprite_panel_->SetRom(rom_, rom_reload_generation_,
                               /*force_reload=*/true);
  }
  if (gfx_group_panel_) {
    gfx_group_panel_->SetRom(rom_);
  }
  if (paletteset_panel_) {
    paletteset_panel_->SetRom(rom_);
  }
  if (polyhedral_panel_) {
    polyhedral_panel_->SetRom(rom_);
  }
}

absl::Status GraphicsEditor::RefreshRomBackedState() {
  InvalidateRomBackedState();
  AttachSheetStore(state_, game_data_ != nullptr ? game_data_ : game_data());
  if (state_.game_data != nullptr &&
      !state_.game_data->sheet_store.HasSheet(state_.current_sheet_id)) {
    state_.current_sheet_id = 0;
  }
  if (sheet_browser_panel_) {
    sheet_browser_panel_->RefreshInventory();
  }
  RETURN_IF_ERROR(Load());
  SyncArenaFromStore(state_);
  RefreshGraphicsPreviewPalettes(state_);
  return absl::OkStatus();
}

void GraphicsEditor::EnsureScratchView() {
  if (!scratch_view_) {
    scratch_view_ =
        std::make_unique<GraphicsScratchView>(&state_, &undo_manager_);
    scratch_view_->SetOpenInPixelEditorCallback([this](uint64_t asset_id) {
      FinishPixelGesture();
      state_.OpenScratchAssetInPixelEditor(asset_id);
      if (dependencies_.window_manager && !IsWorkbenchWindowOpen()) {
        dependencies_.window_manager->OpenWindow("graphics.pixel_editor");
      }
    });
    scratch_view_->SetSourceSpecUpdateGuard(
        [this](uint16_t sheet) { return PrepareKitSourceUpdate(sheet); });
    scratch_view_->SetCustomSheetSavedCallback(
        [this](const std::string& asset_id, size_t page_index) {
          if (custom_preview_cache_) {
            custom_preview_cache_->InvalidatePage(asset_id, page_index);
          }
          if (sheet_browser_panel_) {
            sheet_browser_panel_->NotifyCustomSheetSynced(asset_id, page_index);
          }
          if (link_sprite_panel_) {
            link_sprite_panel_->NotifyCustomSheetSynced(asset_id, page_index);
          }
          if (trade_chain_panel_) {
            trade_chain_panel_->NotifyCustomSheetSynced(asset_id, page_index);
          }
        });
    scratch_view_->SetApplyValidator([this](uint16_t sheet) -> absl::Status {
      if (const auto* current = project()) {
        ASSIGN_OR_RETURN(auto policy, core::BuildGfxSheetWritePolicy(*current));
        if (policy.reserved_sheets.count(sheet))
          return absl::FailedPreconditionError(
              "The project reserves this graphics sheet");
      }
      return absl::OkStatus();
    });
    scratch_view_->SetExportValidator([this](const std::string& path) {
      auto* manager = static_cast<EditorManager*>(dependencies_.custom_data);
      if (manager && manager->session_coordinator())
        return manager->session_coordinator()->CheckBackingFileAvailable(path);
      if (rom_ && !rom_->filename().empty() &&
          SessionCoordinator::PathsReferToSameBackingFile(path,
                                                          rom_->filename()))
        return absl::FailedPreconditionError(
            "BIN export cannot replace an open ROM");
      return absl::OkStatus();
    });
    scratch_view_->SetAssetMutatedCallback(
        [this](uint64_t asset_id) { HandleScratchAssetMutated(asset_id); });
    if (pending_scratch_list_width_.has_value()) {
      scratch_view_->set_scratch_list_width(*pending_scratch_list_width_);
      pending_scratch_list_width_.reset();
    }
  }
  if (pixel_editor_panel_) {
    pixel_editor_panel_->SetScratchView(scratch_view_.get());
  }
  if (image_import_view_) {
    image_import_view_->SetScratchView(scratch_view_.get());
  }
  if (usage_preview_view_) {
    if (custom_preview_cache_) {
      usage_preview_view_->SetCustomPreviewCache(custom_preview_cache_.get());
    }
    usage_preview_view_->SetScratchAssetProvider(
        [this](uint64_t id) -> const GraphicsScratchAsset* {
          return scratch_view_ ? scratch_view_->AssetById(id) : nullptr;
        });
    usage_preview_view_->SetActiveCustomAssetProvider(
        [this]() -> std::optional<UsagePreviewView::ActiveCustomAssetInfo> {
          if (!state_.active_scratch_asset_id.has_value() || !scratch_view_) {
            return std::nullopt;
          }
          const auto* binding =
              scratch_view_->BindingFor(*state_.active_scratch_asset_id);
          if (!binding) {
            return std::nullopt;
          }
          const core::CustomGfxManifest* manifest_ptr = nullptr;
          if (sheet_browser_panel_ &&
              sheet_browser_panel_->custom_manifest().has_value()) {
            manifest_ptr = &(*sheet_browser_panel_->custom_manifest());
          } else if (last_custom_manifest_.has_value()) {
            manifest_ptr = &(*last_custom_manifest_);
          }
          if (!manifest_ptr) {
            return std::nullopt;
          }
          for (const auto& candidate : manifest_ptr->assets) {
            if (candidate.id == binding->asset_id) {
              UsagePreviewView::ActiveCustomAssetInfo info;
              info.manifest = *manifest_ptr;
              info.asset = candidate;
              info.page_index = binding->page_index;
              return info;
            }
          }
          return std::nullopt;
        });
  }
}

void GraphicsEditor::SyncPreviewTargetToScratch(size_t target_index) {
  if (!state_.source_context ||
      target_index >= state_.source_context->targets.size()) {
    return;
  }
  const auto& target = state_.source_context->targets[target_index];
  if (!target.is_4bpp_preview) {
    return;
  }
  EnsureScratchView();
  if (!scratch_view_) {
    return;
  }
  // Numeric identity only: display names, palette and quadrant never decide
  // which draft a source owns.
  const GraphicsScratchView::PreviewIdentity identity{
      state_.source_context->resolved.parent_id, rom_reload_generation_,
      target.preview_character_id};
  const std::string asset_name =
      absl::StrFormat("4bpp Preview $%03X (area %d)",
                      target.preview_character_id, identity.parent_id);
  GraphicsScratchView::PreviewOpenState open_state =
      GraphicsScratchView::PreviewOpenState::kSeeded;
  auto id_or = scratch_view_->OpenPreviewTargetAsset(
      identity, asset_name, target.tile_index, target.preview_pixels,
      target.palette, &open_state);
  if (!id_or.ok()) {
    status_ = id_or.status();
    return;
  }
  // Bind history to this specific preview. The active tab can change before
  // Undo, and a later tab may use the same character in another parent.
  const auto* owner = state_.source_context->owner;
  const uint16_t tile = target.tile_index % 64;
  scratch_view_->BindPreviewWriter(
      *id_or,
      [this, owner, identity, tile, id = *id_or,
       commit = target.commit_preview_pixels](
          const GraphicsScratchAsset& asset) -> absl::Status {
        if (!owner || state_.game_data != owner ||
            rom_reload_generation_ != identity.rom_generation)
          return absl::FailedPreconditionError("Preview session changed");
        if (asset.pixels.size() != 4096 || asset.bpp != 4)
          return absl::FailedPreconditionError("Invalid preview buffer");
        std::array<uint8_t, 64> pixels{};
        for (int y = 0; y < 8; ++y)
          for (int x = 0; x < 8; ++x)
            pixels[y * 8 + x] =
                asset.pixels[(tile / 16 * 8 + y) * 128 + tile % 16 * 8 + x] &
                15;
        if (commit) {
          RETURN_IF_ERROR(commit(pixels));
          scratch_view_->NoteSourcePreviewTile(id, tile, pixels);
        }
        auto& ctx = state_.source_context;
        if (ctx && ctx->owner == owner &&
            ctx->resolved.parent_id == identity.parent_id) {
          for (auto& peer : ctx->targets)
            if (peer.is_4bpp_preview &&
                peer.preview_character_id == identity.character_id)
              peer.preview_pixels = pixels;
        }
        return absl::OkStatus();
      });
  if (open_state == GraphicsScratchView::PreviewOpenState::kDraftKept) {
    // Draft is ahead of an unchanged source (e.g. Undo while another preview
    // was active). Rebind it to the current target; nothing is retained.
    HandleScratchAssetMutated(*id_or);
  } else if (open_state == GraphicsScratchView::PreviewOpenState::kConflict) {
    status_ = absl::FailedPreconditionError(
        "4bpp preview draft kept: the source tile changed after the draft "
        "diverged, so the draft was not sent");
  }
  state_.OpenScratchAssetInPixelEditor(*id_or);
  state_.HighlightTile(target.sheet_id, target.tile_index % 64, target.label,
                       8.0);
}

void GraphicsEditor::HandleScratchAssetMutated(uint64_t asset_id) {
  if (!scratch_view_ || !state_.source_context) {
    return;
  }
  const size_t idx = state_.source_context->selected_target;
  if (idx >= state_.source_context->targets.size()) {
    return;
  }
  auto& target = state_.source_context->targets[idx];
  if (!target.is_4bpp_preview) {
    return;
  }
  // Only the draft bound to the active source target may be sent. A draft for
  // another parent/ROM generation/character stays in the scratch library and
  // is re-bound the next time its own source opens.
  const auto bound = scratch_view_->PreviewIdentityFor(asset_id);
  if (!bound.has_value() ||
      !(*bound == GraphicsScratchView::PreviewIdentity{
                      state_.source_context->resolved.parent_id,
                      rom_reload_generation_, target.preview_character_id})) {
    return;
  }
  const auto* asset = scratch_view_->AssetById(asset_id);
  if (!asset || asset->pixels.size() != 128 * 32) {
    return;
  }
  const uint16_t clamped_tile = static_cast<uint16_t>(target.tile_index % 64);
  const int tile_x = (clamped_tile % 16) * 8;
  const int tile_y = (clamped_tile / 16) * 8;
  std::array<uint8_t, 64> updated{};
  for (int py = 0; py < 8; ++py) {
    for (int px = 0; px < 8; ++px) {
      updated[static_cast<size_t>(py) * 8 + px] = static_cast<uint8_t>(
          asset->pixels[static_cast<size_t>(tile_y + py) * 128 + tile_x + px] &
          0x0F);
    }
  }
  if (updated == target.preview_pixels) {
    scratch_view_->NoteSourcePreviewTile(asset_id, clamped_tile, updated);
    return;
  }
  if (!target.commit_preview_pixels) {
    target.preview_pixels = updated;
    return;
  }
  const auto status = target.commit_preview_pixels(updated);
  if (!status.ok()) {
    status_ = status;
    return;
  }
  target.preview_pixels = updated;
  scratch_view_->NoteSourcePreviewTile(asset_id, clamped_tile, updated);
}

void GraphicsEditor::Initialize() {
  EnsureWorkbenchFrameStateLoaded();
  if (!dependencies_.window_manager)
    return;
  auto* window_manager = dependencies_.window_manager;

  // Pixel edits go to this session's sheet store (graphics_sheet_sync.h).
  AttachSheetStore(state_, game_data_ != nullptr ? game_data_ : game_data());

  // Initialize panel components
  if (!custom_preview_cache_) {
    custom_preview_cache_ = std::make_unique<CustomGfxPreviewCache>();
  }
  sheet_browser_panel_ = std::make_unique<SheetBrowserPanel>(&state_);
  sheet_browser_panel_->SetDataSources(
      rom_, game_data_,
      [this]() -> const project::YazeProject* { return project(); });
  sheet_browser_panel_->SetUndoManager(&undo_manager_);
  sheet_browser_panel_->SetSavePlanner([this]() { return PlanGraphicsSave(); });
  sheet_browser_panel_->SetSharedSheetQuery(
      [this](uint16_t sheet_id) { return IsSharedRomSheet(sheet_id); });
  sheet_browser_panel_->SetEditInPixelEditorCallback([this](uint16_t sheet_id) {
    OpenSheetPreservingContext(static_cast<int>(sheet_id),
                               /*open_pixel_editor=*/true)
        .IgnoreError();
  });
  sheet_browser_panel_->SetSendToScratchCallback(
      [this](uint16_t sheet_id) -> absl::Status {
        if (sheet_id >= zelda3::kNumGfxSheets) {
          return absl::InvalidArgumentError("Sheet index out of range");
        }
        FinishPixelGesture();
        SelectSheet(sheet_id);
        EnsureScratchView();
        if (!scratch_view_) {
          return absl::FailedPreconditionError("Scratch view unavailable");
        }
        RETURN_IF_ERROR(scratch_view_->CaptureSheet());
        state_.OpenScratchAssetInPixelEditor(scratch_view_->selected_id());
        if (dependencies_.window_manager) {
          dependencies_.window_manager->OpenWindow("graphics.pixel_editor");
        }
        return absl::OkStatus();
      });
  sheet_browser_panel_->SetCustomPreviewCache(custom_preview_cache_.get());
  sheet_browser_panel_->SetActiveCustomSheetQuery(
      [this]() -> std::optional<std::pair<std::string, size_t>> {
        if (!state_.active_scratch_asset_id.has_value() || !scratch_view_) {
          return std::nullopt;
        }
        const auto* binding =
            scratch_view_->BindingFor(*state_.active_scratch_asset_id);
        if (!binding) {
          return std::nullopt;
        }
        return std::make_pair(binding->asset_id, binding->page_index);
      });
  sheet_browser_panel_->SetCustomSheetPageOpener(
      [this](const core::CustomGfxManifest& manifest,
             const core::CustomGfxAsset& asset, size_t page_index) {
        return OpenCustomSheetPage(manifest, asset, page_index);
      });
  sheet_browser_panel_->SetLabelCallbacks(
      [this](uint16_t sheet, const std::string& label) {
        return EditProject([&](project::YazeProject& target) {
          core::SetGraphicsSheetLabel(target, sheet, label);
        });
      },
      [this](const std::string& csv_text) -> absl::StatusOr<int> {
        int written = 0;
        bool counted = false;
        RETURN_IF_ERROR(EditProject([&](project::YazeProject& target) {
          const int count = core::ImportSpritesetSheetLabels(target, csv_text);
          if (!counted) {
            written = count;
            counted = true;
          }
        }));
        return written;
      });
  pixel_editor_panel_ =
      std::make_unique<PixelEditorPanel>(&state_, rom_, &undo_manager_);
  state_.on_before_sheet_selected = [this] {
    FinishPixelGesture();
  };
  state_.on_sheet_modified = [this](uint16_t sheet_id) {
    last_modified_sheet_ = sheet_id;
    ++sheet_edit_revision_;
    if (CanEditOosgWorldSheet(state_, sheet_id)) {
      SyncEditorSheetToOosgWindow(state_, sheet_id, state_.oosg_edit_world);
      state_.oosg_modified_worlds[sheet_id].insert(state_.oosg_edit_world);
    }
  };
  pixel_editor_panel_->SetSaveCallback([this]() { return Save(); });
  pixel_editor_panel_->SetPaletteCatalogProvider(
      [this]() -> const core::PaletteCatalog* {
        return sheet_browser_panel_ ? sheet_browser_panel_->palette_catalog()
                                    : nullptr;
      });
  pixel_editor_panel_->SetSheetAssociationsProvider(
      [this]() -> const core::SheetAssociations* {
        return sheet_browser_panel_ ? sheet_browser_panel_->sheet_associations()
                                    : nullptr;
      });
  pixel_editor_panel_->SetLivePreviewChangedCallback([this](bool enabled) {
    if (enabled) {
      last_modified_sheet_ = state_.current_sheet_id;
      ++sheet_edit_revision_;
    }
  });
  pixel_editor_panel_->SetHistoryCallbacks([this] { return Undo(); },
                                           [this] { return Redo(); });
  pixel_editor_panel_->SetProjectProvider(
      [this]() -> const project::YazeProject* { return project(); });
  pixel_editor_panel_->SetPaletteReorderCallback(
      [this](const std::vector<size_t>& targets,
             const PalettePermutation& permutation) {
        return ReorderSourcePalette(targets, permutation);
      });
  pixel_editor_panel_->SetSheetBrowserCallbacks(
      [this]() { return IsWorkbenchPanelOpen("graphics.sheet_browser_v2"); },
      [this](bool visible) {
        if (visible != IsWorkbenchPanelOpen("graphics.sheet_browser_v2")) {
          ToggleWorkbenchPanel("graphics.sheet_browser_v2");
        }
      });
  pixel_editor_panel_->SetWorkbenchPanelCallbacks(
      [this](const char* id) { return IsWorkbenchPanelOpen(id); },
      [this](const char* id) { ToggleWorkbenchPanel(id); });
  pixel_editor_panel_->SetInventoryGetter(
      [this]() -> const std::optional<zelda3::GfxSheetInventory>& {
        static const std::optional<zelda3::GfxSheetInventory> kEmpty;
        return sheet_browser_panel_ ? sheet_browser_panel_->inventory()
                                    : kEmpty;
      });
  pixel_editor_panel_->SetCustomPageNavigationCallbacks(
      [this](const std::string& asset_id, size_t page_index) {
        if (!sheet_browser_panel_) {
          return absl::FailedPreconditionError("Sheet browser unavailable");
        }
        return sheet_browser_panel_->OpenCustomAssetPage(asset_id, page_index);
      },
      [this](const std::string& asset_id, size_t current_page_index) {
        return sheet_browser_panel_ != nullptr &&
               sheet_browser_panel_->DrawCustomPageQuickPicker(
                   asset_id, current_page_index);
      });
  palette_controls_panel_ = std::make_unique<PaletteControlsPanel>(&state_);
  palette_controls_panel_->SetPaletteCatalogGetter(
      [this]() -> const core::PaletteCatalog* {
        return sheet_browser_panel_ ? sheet_browser_panel_->palette_catalog()
                                    : nullptr;
      });
  image_import_view_ =
      std::make_unique<ImageImportView>(&state_, &undo_manager_);
  image_import_view_->SetScratchView(scratch_view_.get());
  image_import_view_->SetProjectProvider(
      [this]() -> const project::YazeProject* { return project(); });
  sheet_browser_panel_->SetOpenInImageImportCallbacks(
      [this](const std::string& file_path, const std::string& label) {
        if (!image_import_view_) {
          return;
        }
        image_import_view_->LoadFromFile(file_path);
        (void)label;
        if (IsWorkbenchWindowOpen()) {
          RevealWorkbenchView("import");
        } else if (auto* workspace = dependencies_.window_manager) {
          workspace->SetWindowPinned(dependencies_.session_id,
                                     "graphics.image_import", true);
          workspace->OpenWindow(dependencies_.session_id,
                                "graphics.image_import");
        }
      },
      [this](util::PngImage png, const std::string& label, int bpp) {
        if (!image_import_view_) {
          return;
        }
        image_import_view_->LoadFromPngImage(std::move(png), label, bpp);
        if (IsWorkbenchWindowOpen()) {
          RevealWorkbenchView("import");
        } else if (auto* workspace = dependencies_.window_manager) {
          workspace->SetWindowPinned(dependencies_.session_id,
                                     "graphics.image_import", true);
          workspace->OpenWindow(dependencies_.session_id,
                                "graphics.image_import");
        }
      });
  pixel_editor_panel_->SetReviewPastedImage(
      [this](const std::vector<uint8_t>& png, int bpp) {
        image_import_view_->LoadPastedPng(png, bpp);
        if (IsWorkbenchWindowOpen()) {
          RevealWorkbenchView("import");
        } else if (auto* workspace = dependencies_.window_manager) {
          workspace->SetWindowPinned(dependencies_.session_id,
                                     "graphics.image_import", true);
          if (!workspace->IsWindowOpen(dependencies_.session_id,
                                       "graphics.image_import"))
            workspace->OpenWindowFloating(dependencies_.session_id,
                                          "graphics.image_import");
          workspace->OpenWindow(dependencies_.session_id,
                                "graphics.image_import");
        }
      });
  image_import_view_->SetUseAsDonorCallback(
      [this](const ImportedSheetImage& image) {
        pixel_editor_panel_->UseImportedDonor(image);
        if (!IsWorkbenchWindowOpen()) {
          if (auto* workspace = dependencies_.window_manager) {
            workspace->OpenWindow(dependencies_.session_id,
                                  "graphics.pixel_editor");
          }
        }
      });
  link_sprite_panel_ = std::make_unique<LinkSpritePanel>(&state_, rom_);
  link_sprite_panel_->SetToastManager(dependencies_.toast_manager);
  link_sprite_panel_->SetProjectGetter(
      [this]() -> const project::YazeProject* { return project(); });
  link_sprite_panel_->SetCustomPreviewCache(custom_preview_cache_.get());
  link_sprite_panel_->SetCustomSheetPageOpener(
      [this](const core::CustomGfxManifest& manifest,
             const core::CustomGfxAsset& asset, size_t page_index) {
        return OpenCustomSheetPage(manifest, asset, page_index);
      });
  gfx_group_panel_ = std::make_unique<GfxGroupEditor>();
  gfx_group_panel_->SetWorkspaceState(dependencies_.gfx_group_workspace);
  gfx_group_panel_->SetRom(rom_);
  gfx_group_panel_->SetGameData(game_data_);
  gfx_group_panel_->SetUndoManager(&undo_manager_);
  gfx_group_panel_->SetMainUsageCallback(main_graphics_usage_);
  gfx_group_panel_->SetRoomsetUsageCallback(roomset_graphics_usage_);
  gfx_group_panel_->SetHostSurfaceHint(
      "Gfx Groups: blockset/roomset/spriteset selection syncs with the "
      "Overworld "
      "editor for this ROM session (each surface has its own preview "
      "canvases).");
  paletteset_panel_ = std::make_unique<PalettesetEditorPanel>();
  paletteset_panel_->SetRom(rom_);
  paletteset_panel_->SetGameData(game_data_);
  paletteset_panel_->SetUndoManager(&undo_manager_);
  if (on_paletteset_changed_) {
    paletteset_panel_->SetOnPaletteChanged(on_paletteset_changed_);
  }

  polyhedral_panel_ = std::make_unique<PolyhedralEditorPanel>(rom_);
  polyhedral_panel_->SetRom(rom_);
  usage_preview_view_ = std::make_unique<UsagePreviewView>(&state_);
  usage_preview_view_->SetRom(rom_);
  usage_preview_view_->SetGameData(game_data_);
  usage_preview_view_->SetLiveRoomProvider(room_usage_provider_);
  usage_preview_view_->SetLiveOverworldProvider(overworld_usage_provider_);
  pixel_editor_panel_->SetSourcePreviewCallback(
      [this]() { usage_preview_view_->DrawSourcePreview(); });
  // The focused source-tile surface renders the same preview forced live, so
  // an unsaved pixel edit shows without any Live/Preview setup.
  pixel_editor_panel_->SetFocusedSourcePreviewCallback([this]() {
    usage_preview_view_->DrawSourcePreview(/*show_controls=*/false,
                                           /*force_live=*/true);
  });
  pixel_editor_panel_->SetFocusedSourceSurfaceCallback(
      [this]() -> focused_tile::ImageRect {
        return usage_preview_view_ ? usage_preview_view_->source_surface()
                                   : focused_tile::ImageRect{};
      });
  pixel_editor_panel_->SetPreviewAssembledCallback([this]() {
    if (usage_preview_view_) {
      usage_preview_view_->RequestAssembledTab();
    }
    if (IsWorkbenchWindowOpen()) {
      RevealWorkbenchView("usage");
    } else if (dependencies_.window_manager) {
      dependencies_.window_manager->OpenWindow("graphics.usage_preview");
      if (ImGui::GetCurrentContext() != nullptr) {
        const std::string window_name =
            dependencies_.window_manager->GetWorkspaceWindowName(
                dependencies_.window_manager->GetActiveSessionId(),
                "graphics.usage_preview");
        if (!window_name.empty()) {
          ImGui::SetWindowFocus(window_name.c_str());
        }
      }
    }
  });

  SetShowHoverDetails(show_hover_details_);

  sheet_browser_panel_->Initialize();
  pixel_editor_panel_->Initialize();
  link_sprite_panel_->Initialize();
  state_.on_preview_target_selected = [this](size_t index) {
    SyncPreviewTargetToScratch(index);
  };

  EnsureScratchView();
  window_manager->RegisterWindowContent(
      std::make_unique<GraphicsWorkbenchPanel>([this]() { DrawWorkbench(); }));

  window_manager->RegisterWindowContent(
      std::make_unique<GraphicsScratchWindow>([this] {
        bool open = true;
        scratch_view_->Draw(&open);
      }));

  // Register panels using WindowContent system with callbacks
  window_manager->RegisterWindowContent(
      std::make_unique<GraphicsSheetBrowserPanel>([this]() {
        if (sheet_browser_panel_) {
          status_ = sheet_browser_panel_->Update();
        }
      }));

  window_manager->RegisterWindowContent(
      std::make_unique<GraphicsPixelEditorPanel>([this]() {
        // Keep Arena textures and live palette previews refreshed even when
        // Pixel Editor is pinned alongside another active editor (e.g.
        // OverworldEditor) where GraphicsEditor::Update() is not running.
        SyncArenaFromStore(state_);
        RefreshGraphicsPreviewPalettes(state_);
        if (pixel_editor_panel_) {
          status_ = pixel_editor_panel_->Update();
        }
      }));

  window_manager->RegisterWindowContent(
      std::make_unique<GraphicsPaletteControlsPanel>([this]() {
        if (palette_controls_panel_) {
          status_ = palette_controls_panel_->Update();
        }
      }));

  window_manager->RegisterWindowContent(
      std::make_unique<GraphicsUsagePreviewPanel>([this]() {
        if (usage_preview_view_) {
          const auto* current_project = project();
          usage_preview_view_->SetHackName(
              current_project != nullptr
                  ? std::string(current_project->hack_manifest.hack_name())
                  : std::string());
          usage_preview_view_->Draw();
        }
      }));

  window_manager->RegisterWindowContent(
      std::make_unique<GraphicsLinkSpritePanel>([this]() {
        if (link_sprite_panel_) {
          status_ = link_sprite_panel_->Update();
        }
      }));

  window_manager->RegisterWindowContent(
      std::make_unique<GraphicsGfxGroupPanel>([this]() {
        if (gfx_group_panel_) {
          status_ = gfx_group_panel_->Update();
        }
      }));

  // Paletteset editor panel (separated from GfxGroupEditor for better UX)
  window_manager->RegisterWindowContent(
      std::make_unique<GraphicsPalettesetPanel>([this]() {
        if (paletteset_panel_) {
          status_ = paletteset_panel_->Update();
        }
      }));

  window_manager->RegisterWindowContent(
      std::make_unique<GraphicsPrototypeViewerPanel>(
          [this]() { DrawPrototypeViewer(); }));

  window_manager->RegisterWindowContent(
      std::make_unique<GraphicsPolyhedralPanel>([this]() {
        if (polyhedral_panel_) {
          bool open = true;
          polyhedral_panel_->Draw(&open);
        }
      }));

  window_manager->RegisterWindowContent(
      std::make_unique<GraphicsImageImportPanel>([this]() {
        if (image_import_view_) {
          status_ = image_import_view_->Update();
        }
      }));

  if (!trade_chain_panel_) {
    trade_chain_panel_ = std::make_unique<TradeChainPanel>();
  }
  trade_chain_panel_->SetProjectGetter(
      [this]() -> const project::YazeProject* { return project(); });
  trade_chain_panel_->SetCustomPreviewCache(custom_preview_cache_.get());
  trade_chain_panel_->SetOpenIconCallback([this](const std::string& asset_id,
                                                 const std::string& icon_source,
                                                 size_t page_index) {
    return OpenTradeIconInPixelEditor(asset_id, icon_source, page_index);
  });
  trade_chain_panel_->SetPreviewSpriteCallback(
      [this](int sprite_id, int subtype, const std::string& asset_id) {
        return PreviewTradeSprite(sprite_id, subtype, asset_id);
      });
  trade_chain_panel_->SetLocationJumpCallback(
      [this](core::TradeLocationKind kind, int location_id) -> absl::Status {
        auto* bus = ContentRegistry::Context::event_bus();
        if (bus == nullptr) {
          return absl::FailedPreconditionError(
              "Navigation event bus is unavailable");
        }
        if (kind == core::TradeLocationKind::kRoom) {
          bus->Publish(JumpToRoomRequestEvent::Create(
              location_id, dependencies_.session_id));
        } else {
          bus->Publish(JumpToMapRequestEvent::Create(location_id,
                                                     dependencies_.session_id));
        }
        return absl::OkStatus();
      });
  trade_chain_panel_->SetSyncCallbacks(
      [this](const std::string& asset_id) -> absl::Status {
        if (!scratch_view_) {
          return absl::FailedPreconditionError("Scratch view unavailable");
        }
        for (const auto& scratch_asset : scratch_view_->library().assets) {
          const auto* binding = scratch_view_->BindingFor(scratch_asset.id);
          if (binding != nullptr && binding->asset_id == asset_id) {
            return scratch_view_->SaveAndSyncAsset(scratch_asset.id);
          }
        }
        return absl::FailedPreconditionError(
            "Open the custom asset in Pixel Editor before syncing");
      },
      [this](const std::string& asset_id) -> bool {
        if (!scratch_view_ || asset_id.empty()) {
          return false;
        }
        for (const auto& scratch_asset : scratch_view_->library().assets) {
          const auto* binding = scratch_view_->BindingFor(scratch_asset.id);
          if (binding != nullptr && binding->asset_id == asset_id) {
            return true;
          }
        }
        return false;
      },
      [this]() -> std::optional<BackgroundCommandTask::Snapshot> {
        return scratch_view_ ? std::optional<BackgroundCommandTask::Snapshot>(
                                   scratch_view_->GetSyncSnapshot())
                             : std::nullopt;
      },
      [this]() -> std::string {
        return scratch_view_ ? scratch_view_->last_sync_error() : std::string();
      },
      [this]() {
        if (scratch_view_) {
          scratch_view_->CancelSync();
        }
      });

  window_manager->RegisterWindowContent(
      std::make_unique<GraphicsTradeChainPanel>(
          [this, revision = uint64_t{0}]() mutable {
            if (trade_chain_panel_) {
              if (revision != source_artwork_revision()) {
                revision = source_artwork_revision();
                trade_chain_panel_->InvalidateRawIconPreviews();
              }
              bool open = true;
              trade_chain_panel_->Draw(&open);
            }
          }));
}

absl::Status GraphicsEditor::Load() {
  gfx::ScopedTimer timer("GraphicsEditor::Load");
  if (usage_preview_view_)
    usage_preview_view_->Reset();
  state_.ClearSourceContext();
  state_.ClearPreviewPalettes();

  // Initialize all graphics sheets with appropriate palettes from ROM
  // This ensures textures are created for editing
  if (rom_ && rom_->is_loaded()) {
    auto& sheets = gfx::Arena::Get().gfx_sheets();

    // Apply default palettes to all sheets based on common SNES ROM structure
    // Sheets 0-112: Use overworld/dungeon palettes
    // Sheets 113-127: Use sprite palettes
    // Sheets 128-222: Use auxiliary/menu palettes

    LOG_INFO("GraphicsEditor", "Initializing textures for %d graphics sheets",
             zelda3::kNumGfxSheets);

    int sheets_queued = 0;
    for (int i = 0; i < zelda3::kNumGfxSheets; i++) {
      if (!sheets[i].is_active() || !sheets[i].surface()) {
        continue;  // Skip inactive or surface-less sheets
      }

      // Palettes are now applied during ROM loading in LoadAllGraphicsData()
      // Just queue texture creation for sheets that don't have textures yet
      if (!sheets[i].texture()) {
        // Fix: Ensure default palettes are applied if missing
        // This handles the case where sheets are loaded but have no palette assigned
        if (sheets[i].palette().empty()) {
          // Default palette assignment logic
          if (i <= 112) {
            // Overworld/Dungeon sheets - use Dungeon Main palette (Group 0, Index 0)
            if (game_data() &&
                game_data()->palette_groups.dungeon_main.size() > 0) {
              sheets[i].SetPaletteWithTransparent(
                  game_data()->palette_groups.dungeon_main.palette(0), 0);
            }
          } else if (i >= 113 && i <= 127) {
            // Sprite sheets - use Sprites Aux1 palette (Group 4, Index 0)
            if (game_data() &&
                game_data()->palette_groups.sprites_aux1.size() > 0) {
              sheets[i].SetPaletteWithTransparent(
                  game_data()->palette_groups.sprites_aux1.palette(0), 0);
            }
          } else {
            // Menu/Aux sheets - use HUD palette if available, or fallback
            if (game_data() && game_data()->palette_groups.hud.size() > 0) {
              sheets[i].SetPaletteWithTransparent(
                  game_data()->palette_groups.hud.palette(0), 0);
            }
          }
        }

        gfx::Arena::Get().QueueTextureCommand(
            gfx::Arena::TextureCommandType::CREATE, &sheets[i]);
        sheets_queued++;
      }
    }

    LOG_INFO("GraphicsEditor", "Queued texture creation for %d graphics sheets",
             sheets_queued);
  }

  return absl::OkStatus();
}

void GraphicsEditor::ContributeStatus(StatusBar* status_bar) {
  if (!status_bar)
    return;

  StatusBarSegmentOptions sheet_opts;
  sheet_opts.tooltip = absl::StrFormat(
      "Sheet %d (0x%02X) — use Command Palette to jump between sheets",
      state_.current_sheet_id, state_.current_sheet_id);
  status_bar->SetCustomSegment(
      "Sheet", absl::StrFormat("0x%02X", state_.current_sheet_id),
      std::move(sheet_opts));
  StatusBarSegmentOptions zoom_opts;
  zoom_opts.tooltip =
      "Pixel editor zoom. Click or press 0 to fit/reset; = / - / Cmd+Scroll "
      "to zoom.";
  zoom_opts.on_click = [this]() {
    ResetZoom();
  };
  status_bar->SetZoom(state_.zoom_level, std::move(zoom_opts));

  if (!state_.selected_sheets.empty()) {
    status_bar->SetSelection(static_cast<int>(state_.selected_sheets.size()));
  }
  if (state_.HasUnsavedChanges()) {
    StatusBarSegmentOptions modified_opts;
    modified_opts.tooltip = absl::StrFormat(
        "%zu modified sheet%s pending save", state_.modified_sheets.size(),
        state_.modified_sheets.size() == 1 ? "" : "s");
    status_bar->SetCustomSegment(
        "Modified", absl::StrFormat("%zu", state_.modified_sheets.size()),
        std::move(modified_opts));
  }
  if (scratch_view_) {
    const auto sync_snap = scratch_view_->GetSyncSnapshot();
    const std::string& sync_err = scratch_view_->last_sync_error();
    if (sync_snap.running) {
      StatusBarSegmentOptions sync_opts;
      sync_opts.tooltip = absl::StrFormat("Syncing custom sheet: %s",
                                          scratch_view_->sync_asset_label());
      status_bar->SetCustomSegment(
          "Sync",
          absl::StrFormat("Syncing %s", scratch_view_->sync_asset_label()),
          std::move(sync_opts));
    } else if (!sync_err.empty()) {
      std::string one_line = sync_err;
      for (char& ch : one_line) {
        if (ch == '\n' || ch == '\r') {
          ch = ' ';
        }
      }
      StatusBarSegmentOptions sync_opts;
      sync_opts.tooltip = sync_err;
      status_bar->SetCustomSegment("Sync", std::move(one_line),
                                   std::move(sync_opts));
    }
    if (scratch_view_->HasPendingChanges()) {
      StatusBarSegmentOptions scratch_opts;
      scratch_opts.tooltip =
          "Graphics scratch or custom sheet changes are not yet saved/synced";
      status_bar->SetCustomSegment("Scratch", "Unsaved",
                                   std::move(scratch_opts));
    }
  }
}

EditorContextSnapshot GraphicsEditor::BuildContextSnapshot() const {
  EditorContextSnapshot snapshot;
  snapshot.category = "Graphics";
  snapshot.semantic_owner =
      absl::StrFormat("graphics.sheet.%02X", state_.current_sheet_id);
  snapshot.title = absl::StrFormat("Sheet %02X", state_.current_sheet_id);
  snapshot.has_pending_changes = HasPendingGraphicsChanges();
  if (snapshot.has_pending_changes) {
    std::vector<std::string> pending_parts;
    if (state_.HasUnsavedChanges()) {
      pending_parts.push_back(
          absl::StrFormat("%zu sheet(s)", state_.modified_sheets.size()));
    }
    if (state_.selection.is_floating) {
      pending_parts.push_back("floating selection");
    }
    if (pixel_editor_panel_ && pixel_editor_panel_->HasActiveStroke()) {
      pending_parts.push_back("active stroke");
    }
    if (scratch_view_ && scratch_view_->HasPendingChanges()) {
      pending_parts.push_back("scratch/custom sheet");
    }
    if (trade_chain_panel_ && trade_chain_panel_->HasPendingChanges()) {
      pending_parts.push_back("trade chain");
    }
    if (link_sprite_panel_ && link_sprite_panel_->HasUnsavedChanges()) {
      pending_parts.push_back("Link ZSPR");
    }
    if (polyhedral_panel_ && polyhedral_panel_->dirty()) {
      pending_parts.push_back("polyhedral 3D");
    }
    snapshot.pending_label = absl::StrJoin(pending_parts, ", ");
  }
  if (state_.source_context) {
    snapshot.subtitle = state_.source_context->label;
    AppendResolvedGraphicsContext(snapshot, state_.source_context->resolved);
    snapshot.metadata.push_back(
        {"gfx.source_capture", "Source mapping",
         "Captured when opened; preview uses live pixels"});
  }
  if (const auto* target = state_.SourceTarget()) {
    snapshot.metadata.push_back(
        {"gfx.selected_tile", "Source tile", target->label});
    std::string colors;
    for (size_t i = 0; i < target->palette.size(); ++i) {
      if (i != 0)
        colors += " ";
      colors += absl::StrFormat("%04X", target->palette[i].snes());
    }
    snapshot.metadata.push_back(
        {"gfx.raw_palette", "Raw index colors (SNES)", colors});
  }
  if (state_.game_data != nullptr) {
    snapshot.metadata.push_back(
        {"gfx.current_sheet_revision", "Current sheet revision",
         std::to_string(
             state_.game_data->sheet_store.Revision(state_.current_sheet_id))});
  }
  snapshot.metadata.push_back(
      {"gfx.current_tool", "Current tool", state_.GetToolName()});
  snapshot.metadata.push_back({"gfx.current_color_index", "Current color index",
                               std::to_string(state_.current_color_index)});
  if (state_.selection.is_active || state_.selection.is_floating) {
    snapshot.metadata.push_back(
        {"gfx.selection", "Selection",
         absl::StrFormat("%d,%d %dx%d%s", state_.selection.x,
                         state_.selection.y, state_.selection.width,
                         state_.selection.height,
                         state_.selection.is_floating ? " (floating)" : "")});
  } else {
    snapshot.metadata.push_back({"gfx.selection", "Selection", "none"});
  }
  if (state_.active_scratch_asset_id.has_value()) {
    snapshot.metadata.push_back(
        {"gfx.active_scratch_asset_id", "Active scratch asset ID",
         std::to_string(*state_.active_scratch_asset_id)});
    if (scratch_view_) {
      if (const auto* asset =
              scratch_view_->AssetById(*state_.active_scratch_asset_id)) {
        snapshot.metadata.push_back({"gfx.active_scratch_bpp",
                                     "Active scratch BPP",
                                     std::to_string(asset->bpp)});
      }
      if (const auto* binding =
              scratch_view_->BindingFor(*state_.active_scratch_asset_id)) {
        snapshot.metadata.push_back({"gfx.custom_asset_id",
                                     "Custom manifest asset",
                                     binding->asset_id});
        snapshot.metadata.push_back({"gfx.custom_page_index",
                                     "Custom asset page",
                                     std::to_string(binding->page_index)});
      }
    }
  }
  return snapshot;
}

absl::Status GraphicsEditor::EditProject(
    const std::function<void(project::YazeProject&)>& edit) {
  auto* editor_manager = static_cast<EditorManager*>(dependencies_.custom_data);
  project::YazeProject* snapshot = project();
  if (editor_manager == nullptr || snapshot == nullptr ||
      !editor_manager->IsCurrentProjectContextOwnedBySession(
          dependencies_.session_id)) {
    return absl::FailedPreconditionError(
        "Sheet labels need the project that owns this ROM to be active");
  }
  project::YazeProject* active = editor_manager->GetCurrentProject();
  if (active == nullptr || !active->project_opened()) {
    return absl::FailedPreconditionError(
        "Open a .yaze project to store sheet labels");
  }
  edit(*active);
  if (snapshot != active) {
    edit(*snapshot);
  }
  editor_manager->MarkCurrentProjectDirty();
  return absl::OkStatus();
}

absl::StatusOr<GraphicsEditor::PreparedGraphicsSave>
GraphicsEditor::PrepareGraphicsSave() {
  SyncArenaFromStore(state_);
  if (!rom_ || !rom_->is_loaded()) {
    return absl::FailedPreconditionError("ROM not loaded");
  }
  if (game_data() == nullptr) {
    return absl::FailedPreconditionError("Game data not loaded");
  }
  // The edited sheets live in the shared Arena, which holds the last loaded
  // ROM's sheets. Never write another open ROM's pixels into this one.
  if (gfx::Arena::Get().gfx_sheets_owner() != game_data()) {
    return absl::FailedPreconditionError(
        "Graphics sheets in memory belong to another open ROM. Switch back to "
        "the ROM they were edited in, or reopen this ROM, before saving "
        "graphics");
  }
  // The sheets were read through Oracle's bank $23 table, but the writer
  // packs through the vanilla arrays the game no longer reads.
  if (game_data()->gfx_sheet_table.oracle_expanded) {
    return absl::FailedPreconditionError(
        "This ROM reads graphics through Oracle's expanded sheet table. Edit "
        "graphics in the base ROM, not a patched build");
  }

  if (game_data()->gfx_sheet_layout &&
      game_data()->gfx_sheet_layout->physical_table_rows !=
          zelda3::kGfxSheetCount) {
    return absl::FailedPreconditionError(
        "Expanded graphics layouts are read-only; graphics save is "
        "unavailable");
  }

  PreparedGraphicsSave prepared;
  if (const auto* project = this->project(); project != nullptr) {
    ASSIGN_OR_RETURN(prepared.policy, core::BuildGfxSheetWritePolicy(*project));
  }

  const auto& sheet_table = game_data()->gfx_sheet_table;
  const bool expanded_rom_table =
      sheet_table.expanded_from_rom_data && !game_data()->gfx_sheet_source;
  if (expanded_rom_table) {
    prepared.tables.bank = sheet_table.bank_pc;
    prepared.tables.high = sheet_table.high_pc;
    prepared.tables.low = sheet_table.low_pc;
    prepared.tables.usable_rows = zelda3::kNumGfxSheets;
    prepared.tables.physical_rows = zelda3::kMaxGfxSheets;
  } else {
    prepared.tables = ResolveVanillaGfxPointerTables(game_data());
  }

  const auto& store = game_data()->sheet_store;
  for (uint16_t sheet_id : state_.modified_sheets) {
    if (sheet_id >= zelda3::kNumGfxSheets) {
      prepared.refusals[sheet_id] = "out of range";
    } else if (sheet_id >= prepared.tables.usable_rows) {
      prepared.refusals[sheet_id] =
          "bank $23 table row; edit it in Core/gfx_sheet_table.asm or "
          "the Oracle sources";
    } else if (prepared.policy.reserved_sheets.count(sheet_id) != 0) {
      prepared.refusals[sheet_id] = "reserved by the project";
    } else if (zelda3::GetGfxSheetStorageKind(sheet_id) ==
               zelda3::GfxSheetStorageKind::kCompressed2bpp) {
      prepared.refusals[sheet_id] = "2bpp, read-only";
    } else if (!store.HasSheet(sheet_id)) {
      prepared.refusals[sheet_id] = "not loaded";
    } else {
      const auto pixels = store.Sheet(sheet_id);
      if (std::any_of(pixels.begin(), pixels.end(),
                      [](uint8_t index) { return index > 7; })) {
        // 3bpp sheets store colors 0-7; packing masks higher indices silently.
        prepared.refusals[sheet_id] = "uses colors above index 7";
      } else {
        prepared.sheet_ids.push_back(sheet_id);
      }
    }
  }

  return prepared;
}

absl::Status GraphicsEditor::VerifyEditedWorlds(const Rom& target,
                                                uint16_t sheet_id) {
  const auto found = state_.oosg_modified_worlds.find(sheet_id);
  if (found == state_.oosg_modified_worlds.end())
    return absl::OkStatus();
  for (const auto world : found->second) {
    const auto expected = game_data()->GraphicsSheetPixels(sheet_id, world);
    ASSIGN_OR_RETURN(const auto bytes,
                     zelda3::ReadGfxSheetDataForWorld(target, sheet_id, world));
    const auto actual = gfx::SnesTo8bppSheet(bytes, 3);
    if (actual.size() != expected.size() ||
        !std::equal(actual.begin(), actual.end(), expected.begin())) {
      return absl::DataLossError(
          absl::StrFormat("Sheet 0x%02X world %d reopens with different pixels",
                          sheet_id, static_cast<int>(world)));
    }
    ASSIGN_OR_RETURN(const auto pc,
                     zelda3::ReadGfxSheetPcForWorld(target, sheet_id, world));
    ASSIGN_OR_RETURN(auto loaded, gfx::lc_lz2::DecompressV2(
                                      target.data(), static_cast<int>(pc),
                                      0x800, 1, target.size()));
    if (loaded.size() < zelda3::kGfxSheet3bppBytes)
      return absl::DataLossError(
          "World sheet is truncated in the editor loader");
    loaded.resize(zelda3::kGfxSheet3bppBytes);
    if (gfx::SnesTo8bppSheet(loaded, 3) != actual)
      return absl::DataLossError("World sheet differs in the editor loader");
  }
  return absl::OkStatus();
}

absl::StatusOr<zelda3::GfxSheetWriteResult> GraphicsEditor::WriteEditedSheet(
    Rom& target, uint16_t sheet_id, const PreparedGraphicsSave& prepared) {
  const auto found = state_.oosg_modified_worlds.find(sheet_id);
  if (found == state_.oosg_modified_worlds.end()) {
    const auto pixels = game_data()->sheet_store.Sheet(sheet_id);
    return zelda3::WriteGfxSheet(
        target, sheet_id,
        gfx::IndexedToSnesSheet(
            std::vector<uint8_t>(pixels.begin(), pixels.end()), 3),
        prepared.policy, prepared.tables);
  }
  zelda3::GfxSheetWriteResult result;
  for (const auto world : found->second) {
    const auto pixels = game_data()->GraphicsSheetPixels(sheet_id, world);
    if (pixels.size() != zelda3::GraphicsSheetStore::kSheetBytes ||
        std::any_of(pixels.begin(), pixels.end(),
                    [](uint8_t index) { return index > 7; }))
      return absl::InvalidArgumentError("World sheet has invalid 3bpp pixels");
    ASSIGN_OR_RETURN(
        result, zelda3::WriteGfxSheetForWorld(
                    target, sheet_id, world,
                    gfx::IndexedToSnesSheet(
                        std::vector<uint8_t>(pixels.begin(), pixels.end()), 3),
                    prepared.policy));
  }
  RETURN_IF_ERROR(VerifyEditedWorlds(target, sheet_id));
  return result;
}

absl::Status GraphicsEditor::SaveScratchAssets(
    const std::function<absl::Status()>& save_project) {
  if (trade_chain_panel_ && trade_chain_panel_->HasPendingChanges()) {
    RETURN_IF_ERROR(trade_chain_panel_->SaveManifest());
  }
  if (!scratch_view_)
    return save_project ? save_project() : absl::OkStatus();
  scratch_view_->FinishGesture();
  return scratch_view_->SaveProjectPages(save_project);
}

absl::Status GraphicsEditor::OpenTradeIconInPixelEditor(
    const std::string& asset_id, const std::string& icon_source,
    size_t page_index) {
  if (!asset_id.empty() && sheet_browser_panel_) {
    const absl::Status status =
        sheet_browser_panel_->OpenCustomAssetPage(asset_id, page_index);
    if (status.ok()) {
      if (dependencies_.window_manager &&
          ImGui::GetCurrentContext() != nullptr) {
        const std::string window_name =
            dependencies_.window_manager->GetWorkspaceWindowName(
                dependencies_.session_id, "graphics.pixel_editor");
        if (!window_name.empty()) {
          ImGui::SetWindowFocus(window_name.c_str());
        }
      }
      return absl::OkStatus();
    }
    if (icon_source.empty()) {
      return status;
    }
  }

  if (icon_source.empty()) {
    return absl::FailedPreconditionError(
        "Configure an icon_asset_id or icon_source before opening in Pixel "
        "Editor");
  }

  std::filesystem::path code_root;
  if (trade_chain_panel_ && !trade_chain_panel_->code_root().empty()) {
    code_root = trade_chain_panel_->code_root();
  } else if (const auto* current_project = project();
             current_project != nullptr &&
             !current_project->code_folder.empty()) {
    code_root = current_project->GetAbsolutePath(current_project->code_folder);
  }
  ASSIGN_OR_RETURN(const std::filesystem::path resolved,
                   core::ResolveTradeChainAssetPath(code_root, icon_source));

  RETURN_IF_ERROR(OpenProjectSourceInPixelEditor(resolved, 2, page_index));
  if (usage_preview_view_)
    usage_preview_view_->RequestAssembledTab();
  if (dependencies_.window_manager)
    dependencies_.window_manager->OpenWindow("graphics.usage_preview");
  return absl::OkStatus();
}

absl::Status GraphicsEditor::OpenProjectSourceInPixelEditor(
    const std::filesystem::path& path, int bpp, size_t page,
    const gfx::SnesPalette& palette) {
  if (bpp < 2 || bpp > 4 || page > SIZE_MAX / (64 * 8 * bpp))
    return absl::InvalidArgumentError("Invalid planar asset page or bit depth");
  FinishPixelGesture();
  EnsureScratchView();
  RETURN_IF_ERROR(scratch_view_->OpenProjectSourcePage(
      path.string(), bpp, page * 64 * 8 * bpp, palette));
  state_.OpenScratchAssetInPixelEditor(scratch_view_->selected_id());
  if (dependencies_.window_manager != nullptr) {
    dependencies_.window_manager->OpenWindow("graphics.pixel_editor");
    if (ImGui::GetCurrentContext() != nullptr) {
      const std::string window_name =
          dependencies_.window_manager->GetWorkspaceWindowName(
              dependencies_.session_id, "graphics.pixel_editor");
      if (!window_name.empty()) {
        ImGui::SetWindowFocus(window_name.c_str());
      }
    }
  }
  return absl::OkStatus();
}

absl::StatusOr<std::pair<core::CustomGfxManifest, core::CustomGfxAsset>>
GraphicsEditor::ResolveCustomAssetById(const std::string& asset_id) const {
  if (asset_id.empty()) {
    return absl::InvalidArgumentError("Custom sheet asset ID is empty");
  }
  const core::CustomGfxManifest* manifest_ptr = nullptr;
  std::optional<core::CustomGfxManifest> loaded_manifest;
  if (sheet_browser_panel_ &&
      sheet_browser_panel_->custom_manifest().has_value()) {
    manifest_ptr = &(*sheet_browser_panel_->custom_manifest());
  } else if (const auto* current_project = project()) {
    auto loaded = core::CustomGfxManifest::Load(*current_project);
    if (loaded.ok()) {
      loaded_manifest = std::move(*loaded);
      manifest_ptr = &(*loaded_manifest);
    } else if (last_custom_manifest_.has_value()) {
      manifest_ptr = &(*last_custom_manifest_);
    } else {
      return loaded.status();
    }
  } else if (last_custom_manifest_.has_value()) {
    manifest_ptr = &(*last_custom_manifest_);
  } else {
    return absl::FailedPreconditionError(
        "No project or custom graphics manifest loaded");
  }
  for (const auto& candidate : manifest_ptr->assets) {
    if (candidate.id == asset_id) {
      return std::make_pair(*manifest_ptr, candidate);
    }
  }
  return absl::NotFoundError("Custom graphics asset not found: " + asset_id);
}

absl::Status GraphicsEditor::OpenCustomAssetById(
    const std::string& asset_id, std::optional<size_t> page_index,
    bool open_pixel_editor) {
  if (sheet_browser_panel_) {
    RETURN_IF_ERROR(sheet_browser_panel_->FocusCustomAsset(asset_id));
  } else {
    RETURN_IF_ERROR(ResolveCustomAssetById(asset_id).status());
  }
  if (dependencies_.window_manager != nullptr) {
    dependencies_.window_manager->OpenWindow("graphics.sheet_browser_v2");
  }
  if (open_pixel_editor || page_index.has_value()) {
    ASSIGN_OR_RETURN(auto resolved, ResolveCustomAssetById(asset_id));
    RETURN_IF_ERROR(OpenCustomSheetPage(resolved.first, resolved.second,
                                        page_index.value_or(0)));
  } else if (dependencies_.window_manager != nullptr &&
             ImGui::GetCurrentContext() != nullptr) {
    const std::string window_name =
        dependencies_.window_manager->GetWorkspaceWindowName(
            dependencies_.session_id, "graphics.sheet_browser_v2");
    if (!window_name.empty()) {
      ImGui::SetWindowFocus(window_name.c_str());
    }
  }
  return absl::OkStatus();
}

absl::Status GraphicsEditor::Find() {
  if (sheet_browser_panel_) {
    sheet_browser_panel_->RequestSearchFocus();
  }
  if (dependencies_.window_manager != nullptr) {
    dependencies_.window_manager->OpenWindow(dependencies_.session_id,
                                             "graphics.sheet_browser_v2");
    if (ImGui::GetCurrentContext() != nullptr) {
      const std::string window_name =
          dependencies_.window_manager->GetWorkspaceWindowName(
              dependencies_.session_id, "graphics.sheet_browser_v2");
      if (!window_name.empty()) {
        ImGui::SetWindowFocus(window_name.c_str());
      }
    }
  }
  return absl::OkStatus();
}

absl::Status GraphicsEditor::PreviewTradeSprite(int sprite_id, int /*subtype*/,
                                                const std::string& asset_id) {
  if (!asset_id.empty()) {
    auto resolved = ResolveCustomAssetById(asset_id);
    if (resolved.ok()) {
      RETURN_IF_ERROR(
          OpenCustomSheetPage(resolved->first, resolved->second, 0));
    }
  }

  if (usage_preview_view_) {
    if (sprite_id >= 0) {
      usage_preview_view_->SetVanillaSpritePreviewId(sprite_id);
    }
    usage_preview_view_->RequestAssembledTab();
  }
  if (dependencies_.window_manager != nullptr) {
    dependencies_.window_manager->OpenWindow("graphics.usage_preview");
    if (ImGui::GetCurrentContext() != nullptr) {
      const std::string window_name =
          dependencies_.window_manager->GetWorkspaceWindowName(
              dependencies_.session_id, "graphics.usage_preview");
      if (!window_name.empty()) {
        ImGui::SetWindowFocus(window_name.c_str());
      }
    }
  }
  return absl::OkStatus();
}

absl::Status GraphicsEditor::OpenCustomSheetPage(
    const core::CustomGfxManifest& manifest, const core::CustomGfxAsset& asset,
    size_t page_index) {
  FinishPixelGesture();
  EnsureScratchView();
  last_custom_manifest_ = manifest;
  RETURN_IF_ERROR(
      scratch_view_->OpenCustomSheetPage(manifest, asset, page_index));
  state_.OpenScratchAssetInPixelEditor(scratch_view_->selected_id());
  if (usage_preview_view_) {
    usage_preview_view_->RequestAssembledTab();
  }
  if (dependencies_.window_manager != nullptr) {
    dependencies_.window_manager->OpenWindow("graphics.pixel_editor");
    dependencies_.window_manager->OpenWindow("graphics.usage_preview");
    dependencies_.window_manager->OpenWindow("graphics.scratch");
  }
  return absl::OkStatus();
}

bool GraphicsEditor::HasPendingSourceChanges() const {
  return game_data() && game_data()->gfx_sheet_source &&
         HasPendingGraphicsChanges();
}

bool GraphicsEditor::HasPendingRomGraphicsChanges() const {
  if (!game_data() || !game_data()->gfx_sheet_source)
    return HasPendingGraphicsChanges();
  if (scratch_view_ && scratch_view_->HasPendingChanges())
    return true;
  if ((link_sprite_panel_ && link_sprite_panel_->HasUnsavedChanges()) ||
      (polyhedral_panel_ && polyhedral_panel_->dirty()))
    return true;
  for (uint16_t id : state_.modified_sheets)
    if (!game_data()->gfx_sheet_source->sheets().contains(id))
      return true;
  return false;
}

absl::Status GraphicsEditor::PrepareProjectSave() {
  if (!game_data() || !game_data()->gfx_sheet_source)
    return absl::OkStatus();
  RETURN_IF_ERROR(BeginSaveTransaction());
  // No source or dirty baseline is advanced by preflight.
  RollbackSaveTransaction();
  return absl::OkStatus();
}

absl::StatusOr<GraphicsScratchView::SpecPublishCallback>
GraphicsEditor::PrepareKitSourceUpdate(uint16_t sheet) {
  auto* owner = project();
  auto* data = game_data();
  if (!owner || !data || !data->gfx_sheet_source)
    return absl::FailedPreconditionError(
        "Open the project with its global graphics source bound");
  if (state_.modified_sheets.contains(sheet))
    return absl::FailedPreconditionError(
        "Save the pending native edit to this global sheet first");
  RETURN_IF_ERROR(data->gfx_sheet_source->CheckBinding(*owner));
  RETURN_IF_ERROR(data->gfx_sheet_source->CheckDisk());
  const auto path = owner->filepath;
  const auto pin = owner->graphics_sheets.source_spec_sha1;
  return [this, path, pin, sheet](const std::string& output) -> absl::Status {
    auto* owner = project();
    auto* data = game_data();
    if (!owner || owner->filepath != path ||
        owner->graphics_sheets.source_spec_sha1 != pin || !data ||
        !data->gfx_sheet_source || state_.modified_sheets.contains(sheet))
      return absl::FailedPreconditionError(
          "The active project's global sheet binding changed during "
          "publication");
    const auto* old = data->gfx_sheet_source->FindSheet(sheet);
    const auto old_pixels = old ? old->pixels : std::vector<uint8_t>{};
    RETURN_IF_ERROR(
        data->gfx_sheet_source->AcceptPublishedSpec(*owner, output));
    const auto& after = owner->graphics_sheets.source_spec_sha1;
    if (after == pin)
      return absl::OkStatus();
    auto* manager = static_cast<EditorManager*>(dependencies_.custom_data);
    if (manager && manager->GetCurrentProject()->filepath == path) {
      manager->GetCurrentProject()->graphics_sheets.source_spec_sha1 = after;
      if (auto* coordinator = manager->session_coordinator()) {
        if (auto* session = coordinator->GetActiveRomSession();
            session && session->project_context &&
            session->project_context->filepath == path)
          session->project_context->graphics_sheets.source_spec_sha1 = after;
      }
      manager->MarkCurrentProjectDirty();
    }
    const auto* updated = data->gfx_sheet_source->FindSheet(sheet);
    if (updated && old_pixels != updated->pixels &&
        data->sheet_store.HasSheet(sheet)) {
      RETURN_IF_ERROR(data->sheet_store.WriteSheet(sheet, updated->pixels, 7));
      RefreshArenaSheet(state_, sheet);
    }
    for (const auto& [key, row] : data->gfx_sheet_source->world_sheets()) {
      if (key.second != sheet)
        continue;
      const size_t w = key.first;
      if (w >= data->source_world_sheet_pixels.size())
        continue;
      data->source_world_sheet_pixels[w][sheet] = row.pixels;
      if (w == static_cast<size_t>(zelda3::GfxSheetWindowWorld::kSpecialWorld))
        data->special_world_sheet_pixels[sheet] = row.pixels;
      if (const auto& window = data->gfx_sheet_window;
          window && window->ContainsSheet(sheet)) {
        const size_t offset = (sheet - window->window_base) * 0x1000u;
        auto& buffer = data->window_graphics_buffers[w];
        if (offset + row.pixels.size() <= buffer.size())
          std::copy(row.pixels.begin(), row.pixels.end(),
                    buffer.begin() + offset);
      }
    }
    return absl::OkStatus();
  };
}

absl::StatusOr<core::GfxSheetSource::Plan>
GraphicsEditor::PrepareSourceProjectSave() {
  RETURN_IF_ERROR(PrepareProjectSave());
  if (!game_data() || !game_data()->gfx_sheet_source || !project())
    return absl::FailedPreconditionError(
        "Open the explicitly bound graphics source project");
  if (gfx::Arena::Get().gfx_sheets_owner() != game_data())
    return absl::FailedPreconditionError(
        "Graphics source belongs to another active session");
  std::map<uint16_t, std::vector<uint8_t>> edited;
  std::map<std::pair<uint8_t, uint16_t>, std::vector<uint8_t>> world_edited;
  for (uint16_t id : state_.modified_sheets) {
    // Unbound vanilla sheets save into the ROM (SaveRomOwnedSheetsInPlace).
    if (IsSharedRomSheet(id))
      continue;
    if (const auto found = state_.oosg_modified_worlds.find(id);
        found != state_.oosg_modified_worlds.end()) {
      for (const auto world : found->second) {
        const auto pixels = game_data()->GraphicsSheetPixels(id, world);
        world_edited[{static_cast<uint8_t>(world), id}] =
            std::vector<uint8_t>(pixels.begin(), pixels.end());
      }
      continue;
    }
    const auto pixels = game_data()->sheet_store.Sheet(id);
    edited[id] = std::vector<uint8_t>(pixels.begin(), pixels.end());
  }
  return game_data()->gfx_sheet_source->Prepare(*project(), edited,
                                                world_edited);
}

void GraphicsEditor::ProjectSourceSaveCommitted(core::GfxSheetSource::Plan plan,
                                                std::string descriptor) {
  std::set<uint16_t> saved;
  for (const auto& [id, sheet] : plan.sheets)
    saved.insert(id);
  for (const auto& [key, row] : plan.world_sheets) {
    const auto world = static_cast<zelda3::GfxSheetWindowWorld>(key.first);
    game_data()->source_world_sheet_pixels[key.first][key.second] = row.pixels;
    game_data()->SetWindowSheetPixels(world, key.second, row.pixels);
    if (world == state_.oosg_edit_world &&
        game_data()->sheet_store.HasSheet(key.second)) {
      game_data()
          ->sheet_store.WriteSheet(key.second, row.pixels, 7)
          .IgnoreError();
      RefreshArenaSheet(state_, key.second);
    }
  }
  game_data()->gfx_sheet_source->Commit(std::move(plan), std::move(descriptor));
  state_.ClearModifiedSheets(saved);
}

namespace {
// Source-authored global sheets start here; IDs below are vanilla sheets.
constexpr uint16_t kFirstSourceGlobalSheet = 0xDF;

absl::Status CopyPointerRow(
    Rom& rom, const std::pair<uint32_t, uint32_t> (&rows)[3], uint16_t sheet_id,
    const std::function<absl::Status(uint32_t, uint32_t)>& check_write = {}) {
  const auto& bytes = rom.vector();
  for (const auto& [mirror, source] : rows) {
    if (static_cast<size_t>(mirror) + sheet_id >= bytes.size() ||
        static_cast<size_t>(source) + sheet_id >= bytes.size()) {
      return absl::OutOfRangeError(
          "Sheet pointer mirror offset out of ROM bounds");
    }
    if (check_write) {
      RETURN_IF_ERROR(check_write(mirror + sheet_id, mirror + sheet_id + 1));
    }
  }
  if (rom::IsNativeSpecialOverworldLayout(rom.InspectLyraLayout())) {
    const std::vector<uint8_t> baseline = bytes;
    std::vector<uint8_t> candidate = baseline;
    std::vector<std::pair<uint32_t, uint32_t>> ranges;
    for (const auto& [mirror, source] : rows) {
      const uint32_t pc = mirror + sheet_id;
      candidate[pc] = baseline[source + sheet_id];
      ranges.emplace_back(pc, pc + 1);
    }
    return rom.CommitNativeNonOverworldImage(baseline, std::move(candidate),
                                             ranges);
  }
  for (const auto& [mirror, source] : rows) {
    const uint8_t value = bytes[source + sheet_id];
    RETURN_IF_ERROR(
        rom.WriteVector(static_cast<int>(mirror + sheet_id), {value}));
  }
  return absl::OkStatus();
}

// Keep the bank $23 copy of a relocated vanilla row equal to the vanilla row
// on unpatched project ROMs, or the next load no longer finds a valid table.
absl::Status MirrorBank23PointerRow(
    Rom& rom, const zelda3::GfxSheetPointerTable& table,
    const zelda3::GfxSheetPointerTables& vanilla_tables, uint16_t sheet_id) {
  if (!table.expanded_from_rom_data || sheet_id >= zelda3::kGfxSheetCount) {
    return absl::OkStatus();
  }
  const std::pair<uint32_t, uint32_t> rows[] = {
      {table.bank_pc, vanilla_tables.bank},
      {table.high_pc, vanilla_tables.high},
      {table.low_pc, vanilla_tables.low}};
  return CopyPointerRow(rom, rows, sheet_id);
}

absl::StatusOr<std::vector<uint8_t>> ReadBank23ExpandedRow(
    const Rom& rom, const zelda3::GfxSheetPointerTable& table,
    uint16_t sheet_id) {
  const auto& data = rom.vector();
  if (static_cast<size_t>(table.bank_pc) + sheet_id >= data.size() ||
      static_cast<size_t>(table.high_pc) + sheet_id >= data.size() ||
      static_cast<size_t>(table.low_pc) + sheet_id >= data.size()) {
    return absl::OutOfRangeError("Bank $23 sheet pointer table out of range");
  }
  const uint32_t snes =
      (static_cast<uint32_t>(data[table.bank_pc + sheet_id]) << 16) |
      (static_cast<uint32_t>(data[table.high_pc + sheet_id]) << 8) |
      data[table.low_pc + sheet_id];
  if (snes == 0x000000 || snes == 0xFFFFFF) {
    return absl::NotFoundError("Unclaimed bank $23 sheet row");
  }
  const uint8_t snes_bank = static_cast<uint8_t>(snes >> 16);
  if ((snes & 0xFFFF) < 0x8000 || snes_bank == 0x7E || snes_bank == 0x7F) {
    return absl::DataLossError("Invalid bank $23 sheet pointer");
  }
  const uint32_t pc = SnesToPc(snes);
  if (pc >= data.size()) {
    return absl::OutOfRangeError("Bank $23 sheet pointer past ROM end");
  }
  ASSIGN_OR_RETURN(auto decoded,
                   gfx::lc_lz2::DecompressExact(data.data(), data.size(), pc,
                                                /*max_output=*/0x8000,
                                                /*big_endian_copy=*/false));
  return std::move(decoded.data);
}
}  // namespace

bool GraphicsEditor::IsSharedRomSheet(uint16_t sheet_id) const {
  return game_data() && game_data()->gfx_sheet_source &&
         sheet_id < kFirstSourceGlobalSheet &&
         !game_data()->gfx_sheet_source->sheets().contains(sheet_id);
}

bool GraphicsEditor::HasPendingSharedRomSheets() const {
  if (!game_data() || !game_data()->gfx_sheet_source)
    return false;
  for (uint16_t id : state_.modified_sheets)
    if (!game_data()->gfx_sheet_source->sheets().contains(id))
      return true;
  return false;
}

absl::Status GraphicsEditor::SaveRomOwnedSheetsInPlace() {
  if (state_.selection.is_floating)
    return absl::FailedPreconditionError(
        "Commit or cancel the floating paste in Graphics before saving "
        "(Enter to commit, Esc to cancel)");
  if (pixel_editor_panel_ && pixel_editor_panel_->HasActiveStroke())
    return absl::FailedPreconditionError(
        "Finish the pixel stroke before saving");
  if (!rom_ || !rom_->is_loaded())
    return absl::FailedPreconditionError("ROM not loaded");
  if (!game_data() || !game_data()->gfx_sheet_source)
    return absl::FailedPreconditionError(
        "In-place sheet save needs a bound graphics source; use Save");

  last_save_refusal_warning_.clear();
  std::set<uint16_t> sheet_ids;
  std::vector<std::string> refused;
  for (uint16_t id : state_.modified_sheets) {
    if (game_data()->gfx_sheet_source->sheets().contains(id))
      continue;
    if (IsSharedRomSheet(id))
      sheet_ids.insert(id);
    else
      refused.push_back(absl::StrFormat(
          "0x%02X (source-range ID the graphics source does not bind)", id));
  }
  if (sheet_ids.empty() && refused.empty())
    return absl::OkStatus();

  ASSIGN_OR_RETURN(PreparedGraphicsSave prepared, PrepareGraphicsSave());
  for (const auto& [id, reason] : prepared.refusals) {
    if (sheet_ids.erase(id) > 0) {
      refused.push_back(absl::StrFormat("0x%02X (%s)", id, reason));
    }
  }
  if (sheet_ids.empty() && !refused.empty()) {
    return absl::FailedPreconditionError(absl::StrFormat(
        "Graphics save refused for sheet(s) %s. Discard those edits to save "
        "the rest.",
        absl::StrJoin(refused, ", ")));
  }

  // Capture every readable unaffected sheet before writing so we can prove
  // sequential relocations on scratch never corrupt another sheet.
  std::map<uint16_t, std::vector<uint8_t>> unaffected_legacy;
  for (uint16_t id = 0; id < zelda3::kGfxSheetCount; ++id) {
    if (sheet_ids.contains(id))
      continue;
    if (auto data = zelda3::ReadGfxSheetData(*rom_, id, prepared.tables);
        data.ok()) {
      unaffected_legacy.emplace(id, std::move(*data));
    }
  }
  const auto& sheet_table = game_data()->gfx_sheet_table;
  std::map<uint16_t, std::vector<uint8_t>> unaffected_expanded;
  if (sheet_table.expanded_from_rom_data) {
    for (uint16_t id = zelda3::kGfxSheetCount; id < zelda3::kNumGfxSheets;
         ++id) {
      if (auto data = ReadBank23ExpandedRow(*rom_, sheet_table, id);
          data.ok()) {
        unaffected_expanded.emplace(id, std::move(*data));
      }
    }
  }

  // Write every modified shared sheet sequentially onto a scratch ROM so
  // relocated sheets allocate non-overlapping regions, then verify and commit
  // the exact byte diff.
  const std::vector<uint8_t> baseline = rom_->vector();
  Rom scratch;
  RETURN_IF_ERROR(scratch.LoadFromData(baseline));
  scratch.AdoptExperimentalPageTile16(*rom_);
  std::map<uint16_t, std::vector<uint8_t>> pixels_by_id;
  for (uint16_t id : sheet_ids) {
    const auto stored = game_data()->sheet_store.Sheet(id);
    std::vector<uint8_t> pixels(stored.begin(), stored.end());
    auto result = WriteEditedSheet(scratch, id, prepared);
    if (!result.ok()) {
      return absl::Status(result.status().code(),
                          absl::StrFormat("Graphics sheet 0x%02X not saved: %s",
                                          id, result.status().message()));
    }
    if (result->placement == zelda3::GfxSheetPlacement::kRelocated) {
      RETURN_IF_ERROR(
          MirrorBank23PointerRow(scratch, sheet_table, prepared.tables, id));
    }
    LOG_INFO("GraphicsEditor", "Sheet %02X saved (%zu bytes, %s) at 0x%06X", id,
             result->new_stored_size,
             result->placement == zelda3::GfxSheetPlacement::kRelocated
                 ? "relocated"
                 : "in place",
             result->new_pc);
    pixels_by_id.emplace(id, std::move(pixels));
  }

  const auto diff = rom::ComputeDiffRanges(baseline, scratch.vector());
  if (diff.ranges.empty()) {
    state_.ClearModifiedSheets(sheet_ids);
    if (!refused.empty()) {
      ReportPartialSaveWarning(absl::StrFormat(
          "Saved %zu shared ROM sheet(s); skipped unsaved sheet(s): %s",
          sheet_ids.size(), absl::StrJoin(refused, ", ")));
    }
    return absl::OkStatus();
  }

  const zelda3::GfxSheetPointerTables bank23_tables{
      sheet_table.bank_pc, sheet_table.high_pc, sheet_table.low_pc};
  for (const auto& [id, pixels] : pixels_by_id) {
    const absl::Status verified =
        state_.oosg_modified_worlds.contains(id)
            ? VerifyEditedWorlds(scratch, id)
            : verify_written_sheet_(scratch, id, pixels, prepared.tables);
    if (!verified.ok()) {
      return absl::Status(
          verified.code(),
          absl::StrFormat("Graphics save stopped; nothing was written: %s",
                          verified.message()));
    }
    if (sheet_table.expanded_from_rom_data &&
        !state_.oosg_modified_worlds.contains(id)) {
      const absl::Status mirrored =
          verify_written_sheet_(scratch, id, pixels, bank23_tables);
      if (!mirrored.ok()) {
        return absl::Status(
            mirrored.code(),
            absl::StrFormat("Graphics save stopped; nothing was written: %s",
                            mirrored.message()));
      }
    }
  }
  for (const auto& [id, expected] : unaffected_legacy) {
    auto after = zelda3::ReadGfxSheetData(scratch, id, prepared.tables);
    if (!after.ok() || *after != expected) {
      return absl::DataLossError(absl::StrFormat(
          "Graphics save stopped; unaffected sheet 0x%02X changed or broke",
          id));
    }
  }
  for (const auto& [id, expected] : unaffected_expanded) {
    auto after = ReadBank23ExpandedRow(scratch, sheet_table, id);
    if (!after.ok() || *after != expected) {
      return absl::DataLossError(absl::StrFormat(
          "Graphics save stopped; unaffected expanded sheet 0x%02X changed or "
          "broke",
          id));
    }
  }

  // Native layouts refuse generic writes; their commit checks every changed
  // byte against these ranges and the native overworld storage.
  if (rom::IsNativeSpecialOverworldLayout(rom_->InspectLyraLayout())) {
    RETURN_IF_ERROR(rom_->CommitNativeNonOverworldImage(
        baseline, scratch.vector(), diff.ranges));
  } else {
    const bool rom_was_dirty = rom_->dirty();
    for (const auto& [begin, end] : diff.ranges) {
      const absl::Status written = rom_->WriteVector(
          static_cast<int>(begin),
          std::vector<uint8_t>(scratch.vector().begin() + begin,
                               scratch.vector().begin() + end));
      if (!written.ok()) {
        rom_->mutable_vector() = baseline;
        rom_->set_dirty(rom_was_dirty);
        return written;
      }
    }
  }
  state_.ClearModifiedSheets(sheet_ids);
  if (!refused.empty()) {
    ReportPartialSaveWarning(absl::StrFormat(
        "Saved %zu shared ROM sheet(s); skipped unsaved sheet(s): %s",
        sheet_ids.size(), absl::StrJoin(refused, ", ")));
  }
  return absl::OkStatus();
}

absl::Status GraphicsEditor::Save() {
  RETURN_IF_ERROR(SaveScratchAssets());
  return SaveRomData();
}

absl::Status GraphicsEditor::SaveRomData() {
  if (state_.selection.is_floating)
    return absl::FailedPreconditionError(
        "Commit or cancel the floating paste in Graphics before saving "
        "(Enter to commit, Esc to cancel)");
  if (pixel_editor_panel_ && pixel_editor_panel_->HasActiveStroke())
    return absl::FailedPreconditionError(
        "Finish the pixel stroke before saving");
  if (!rom_ || !rom_->is_loaded()) {
    return absl::FailedPreconditionError("ROM not loaded");
  }

  const bool has_sheet_changes = state_.HasUnsavedChanges();
  const bool has_link_changes =
      link_sprite_panel_ && link_sprite_panel_->HasUnsavedChanges();
  const bool has_poly_changes = polyhedral_panel_ && polyhedral_panel_->dirty();
  if (!has_sheet_changes && !has_link_changes && !has_poly_changes) {
    LOG_INFO("GraphicsEditor", "No modified sheets to save");
    return absl::OkStatus();
  }

  last_save_refusal_warning_.clear();
  std::set<uint16_t> saved_sheets;
  std::vector<std::string> refused;
  if (has_sheet_changes) {
    if (game_data() && game_data()->gfx_sheet_source)
      return absl::FailedPreconditionError(
          "Source graphics use normal Save Project; ROM bytes are unchanged");
    ASSIGN_OR_RETURN(PreparedGraphicsSave prepared, PrepareGraphicsSave());

    for (const auto& [sheet_id, reason] : prepared.refusals) {
      refused.push_back(absl::StrFormat("0x%02X (%s)", sheet_id, reason));
    }
    if (!refused.empty() && prepared.sheet_ids.empty() && !has_link_changes &&
        !has_poly_changes) {
      return absl::FailedPreconditionError(absl::StrFormat(
          "Graphics save refused for sheet(s) %s. Discard those edits to save "
          "the rest.",
          absl::StrJoin(refused, ", ")));
    }

    if (!prepared.sheet_ids.empty()) {
      LOG_INFO("GraphicsEditor", "Saving %zu modified graphics sheets",
               prepared.sheet_ids.size());
      SyncArenaFromStore(state_);
      for (uint16_t sheet_id : prepared.sheet_ids) {
        RefreshArenaSheet(state_, sheet_id);
      }

      // Each WriteGfxSheet call restores its own bytes on failure; this
      // snapshot also undoes sheets written earlier in the batch.
      const std::vector<uint8_t> rom_snapshot = rom_->vector();
      const bool rom_was_dirty = rom_->dirty();
      auto restore = [&]() {
        rom_->mutable_vector() = rom_snapshot;
        // mutable_vector() does not update Rom::size_; keep them aligned.
        rom_->Expand(static_cast<int>(rom_snapshot.size()));
        rom_->set_dirty(rom_was_dirty);
      };
      std::map<uint16_t, std::vector<uint8_t>> pixels_by_id;
      for (uint16_t sheet_id : prepared.sheet_ids) {
        const auto stored = game_data()->sheet_store.Sheet(sheet_id);
        std::vector<uint8_t> pixels(stored.begin(), stored.end());
        auto result = WriteEditedSheet(*rom_, sheet_id, prepared);
        if (!result.ok()) {
          restore();
          return absl::Status(
              result.status().code(),
              absl::StrFormat("Graphics sheet 0x%02X not saved: %s", sheet_id,
                              result.status().message()));
        }
        // Keep the bank $23 and vanilla copies of a relocated vanilla row
        // equal so DetectBank23TableInRomData continues to recognize the table.
        // Never touch vanilla arrays for expanded rows $DF-$FE.
        if (const auto& table = game_data()->gfx_sheet_table;
            table.expanded_from_rom_data &&
            result->placement == zelda3::GfxSheetPlacement::kRelocated &&
            sheet_id < zelda3::kGfxSheetCount) {
          const zelda3::GfxSheetPointerTables vanilla =
              ResolveVanillaGfxPointerTables(game_data());
          const bool write_to_bank23 = !game_data()->gfx_sheet_source;
          const auto& src = write_to_bank23 ? prepared.tables : vanilla;
          const auto& dst =
              write_to_bank23
                  ? vanilla
                  : zelda3::GfxSheetPointerTables{
                        table.bank_pc, table.high_pc, table.low_pc,
                        zelda3::kNumGfxSheets, zelda3::kMaxGfxSheets};
          const std::pair<uint32_t, uint32_t> rows[] = {
              {dst.bank, src.bank}, {dst.high, src.high}, {dst.low, src.low}};
          if (auto status = CopyPointerRow(*rom_, rows, sheet_id,
                                           prepared.policy.check_write);
              !status.ok()) {
            restore();
            return status;
          }
        }
        LOG_INFO("GraphicsEditor", "Saved sheet %02X (%zu bytes, %s) at 0x%06X",
                 sheet_id, result->new_stored_size,
                 result->placement == zelda3::GfxSheetPlacement::kRelocated
                     ? "relocated"
                     : "in place",
                 result->new_pc);
        pixels_by_id.emplace(sheet_id, std::move(pixels));
        saved_sheets.insert(sheet_id);
      }

      // Every written sheet must decode to the edited pixels, with the game's
      // decoder and with the editor's loader, before the ROM goes to disk (the
      // caller writes the file only when this returns OK).
      for (uint16_t sheet_id : prepared.sheet_ids) {
        const absl::Status verified =
            state_.oosg_modified_worlds.contains(sheet_id)
                ? VerifyEditedWorlds(*rom_, sheet_id)
                : verify_written_sheet_(*rom_, sheet_id,
                                        pixels_by_id.at(sheet_id),
                                        prepared.tables);
        if (!verified.ok()) {
          restore();
          return absl::Status(
              verified.code(),
              absl::StrFormat("Graphics save stopped; nothing was written: %s",
                              verified.message()));
        }
      }

      if (has_poly_changes) {
        if (auto poly_status = polyhedral_panel_->Save(); !poly_status.ok()) {
          restore();
          return poly_status;
        }
      }
    } else if (has_poly_changes) {
      RETURN_IF_ERROR(polyhedral_panel_->Save());
    }
  } else if (has_poly_changes) {
    RETURN_IF_ERROR(polyhedral_panel_->Save());
  }

  if (has_link_changes) {
    link_sprite_panel_->ClearUnsavedChanges();
  }

  // Clear modified tracking only for sheets that were actually written.
  state_.ClearModifiedSheets(saved_sheets);
  if (auto* data = game_data()) {
    for (uint16_t sheet_id : saved_sheets) {
      data->unclaimed_gfx_sheets.erase(sheet_id);
    }
    if (data->gfx_sheet_table.expanded_from_rom_data &&
        !data->gfx_sheet_source && dependencies_.toast_manager != nullptr) {
      std::vector<std::string> asm_owned_hex;
      for (uint16_t sheet_id : saved_sheets) {
        if (IsOracleAsmOwnedGfxSheet(sheet_id)) {
          asm_owned_hex.push_back(absl::StrFormat("0x%02X", sheet_id));
        }
      }
      if (!asm_owned_hex.empty()) {
        std::string warning = absl::StrFormat(
            "Saved ASM-owned graphics sheet(s) %s to ROM; Oracle ASM build "
            "overrides these rows unless updated in sheet_overrides.asm "
            "or Dungeons/Data/kits/kits.asm",
            absl::StrJoin(asm_owned_hex, ", "));
        if (save_transaction_modified_sheets_.has_value()) {
          save_transaction_asm_owned_warning_ = std::move(warning);
        } else {
          dependencies_.toast_manager->Show(warning, ToastType::kWarning);
        }
      }
    }
  }
  if (!refused.empty()) {
    ReportPartialSaveWarning(absl::StrFormat(
        "Saved %zu graphics sheet(s)%s; skipped unsaved sheet(s): %s",
        saved_sheets.size(),
        (has_link_changes || has_poly_changes) ? " & sprite/poly edits" : "",
        absl::StrJoin(refused, ", ")));
  }
  return absl::OkStatus();
}

absl::StatusOr<std::vector<GraphicsSavePlanEntry>>
GraphicsEditor::PlanGraphicsSave() {
  SyncArenaFromStore(state_);
  for (uint16_t id : state_.modified_sheets) {
    RefreshArenaSheet(state_, id);
  }
  if (game_data() && game_data()->gfx_sheet_source) {
    ASSIGN_OR_RETURN(auto plan, PrepareSourceProjectSave());
    std::optional<PreparedGraphicsSave> rom_prepared;
    std::optional<Rom> scratch;
    std::vector<GraphicsSavePlanEntry> entries;
    for (uint16_t id : state_.modified_sheets) {
      GraphicsSavePlanEntry entry;
      entry.sheet_id = id;
      if (auto it = plan.sheets.find(id); it != plan.sheets.end()) {
        entry.source_path = it->second.path;
      } else if (!IsSharedRomSheet(id)) {
        entry.refusal = "source-range ID the graphics source does not bind";
      } else {
        if (!rom_prepared) {
          ASSIGN_OR_RETURN(rom_prepared, PrepareGraphicsSave());
          scratch.emplace();
          RETURN_IF_ERROR(scratch->LoadFromData(rom_->vector()));
          scratch->AdoptExperimentalPageTile16(*rom_);
        }
        if (auto refusal = rom_prepared->refusals.find(id);
            refusal != rom_prepared->refusals.end()) {
          entry.refusal = refusal->second;
        } else {
          const auto stored = game_data()->sheet_store.Sheet(id);
          std::vector<uint8_t> pixels(stored.begin(), stored.end());
          auto result = zelda3::WriteGfxSheet(
              *scratch, id, gfx::IndexedToSnesSheet(pixels, /*bpp=*/3),
              rom_prepared->policy, rom_prepared->tables);
          if (!result.ok()) {
            entry.refusal = std::string(result.status().message());
          } else {
            if (result->placement == zelda3::GfxSheetPlacement::kRelocated) {
              RETURN_IF_ERROR(
                  MirrorBank23PointerRow(*scratch, game_data()->gfx_sheet_table,
                                         rom_prepared->tables, id));
            }
            entry.placement = result->placement;
            entry.old_pc = result->old_pc;
            entry.new_pc = result->new_pc;
            entry.old_stored_size = result->old_stored_size;
            entry.new_stored_size = result->new_stored_size;
            const absl::Status verified = verify_written_sheet_(
                *scratch, id, pixels, rom_prepared->tables);
            if (!verified.ok()) {
              entry.refusal = std::string(verified.message());
            }
          }
        }
      }
      entries.push_back(std::move(entry));
    }
    return entries;
  }
  ASSIGN_OR_RETURN(PreparedGraphicsSave prepared, PrepareGraphicsSave());
  std::vector<GraphicsSavePlanEntry> entries;
  for (const auto& [sheet_id, reason] : prepared.refusals) {
    GraphicsSavePlanEntry entry;
    entry.sheet_id = sheet_id;
    entry.refusal = reason;
    entries.push_back(std::move(entry));
  }
  // Run the real writer on a scratch copy; the ROM itself is untouched.
  Rom scratch;
  RETURN_IF_ERROR(scratch.LoadFromData(rom_->vector()));
  scratch.AdoptExperimentalPageTile16(*rom_);
  for (uint16_t sheet_id : prepared.sheet_ids) {
    GraphicsSavePlanEntry entry;
    entry.sheet_id = sheet_id;
    const auto stored = game_data()->sheet_store.Sheet(sheet_id);
    const std::vector<uint8_t> pixels(stored.begin(), stored.end());
    auto result = WriteEditedSheet(scratch, sheet_id, prepared);
    if (!result.ok()) {
      entry.refusal = std::string(result.status().message());
    } else {
      entry.placement = result->placement;
      entry.old_pc = result->old_pc;
      entry.new_pc = result->new_pc;
      entry.old_stored_size = result->old_stored_size;
      entry.new_stored_size = result->new_stored_size;
      const absl::Status verified =
          state_.oosg_modified_worlds.contains(sheet_id)
              ? VerifyEditedWorlds(scratch, sheet_id)
              : verify_written_sheet_(scratch, sheet_id, pixels,
                                      prepared.tables);
      if (!verified.ok()) {
        entry.refusal = std::string(verified.message());
      }
    }
    entries.push_back(std::move(entry));
  }
  std::sort(entries.begin(), entries.end(), [](const auto& a, const auto& b) {
    return a.sheet_id < b.sheet_id;
  });
  return entries;
}

absl::Status GraphicsEditor::ImportScratchBin(const std::string& path, int bpp,
                                              size_t offset,
                                              const gfx::SnesPalette& palette) {
  if (!scratch_view_ || !dependencies_.window_manager)
    return absl::FailedPreconditionError(
        "Initialize Graphics before importing scratch assets");
  FinishPixelGesture();
  dependencies_.window_manager->OpenWindow("graphics.scratch");
  return scratch_view_->ImportBin(path, bpp, offset, palette);
}

void GraphicsEditor::ShowCharacterDraft(uint64_t id) {
  if (!scratch_view_)
    return;
  scratch_view_->SelectAsset(id);
  state_.OpenScratchAssetInPixelEditor(id);
  if (dependencies_.window_manager) {
    dependencies_.window_manager->OpenWindow("graphics.pixel_editor");
    dependencies_.window_manager->OpenWindow("graphics.usage_preview");
  }
}
absl::Status GraphicsEditor::ApplyCharacterSheet(
    uint16_t sheet, const std::vector<core::ActorPixel>& edits) {
  FinishPixelGesture();
  if (edits.empty())
    return absl::OkStatus();
  if (!state_.game_data || !state_.game_data->sheet_store.HasSheet(sheet))
    return absl::FailedPreconditionError("Character sheet is unavailable");
  const auto pixels = state_.game_data->sheet_store.Sheet(sheet);
  std::vector<uint8_t> after(pixels.begin(), pixels.end());
  std::map<uint16_t, uint64_t> masks;
  for (const auto& p : edits) {
    if (p.x < 0 || p.x >= 128 || p.y < 0 || p.y >= 32 || p.after < 0 ||
        p.after > 7)
      return absl::InvalidArgumentError(
          "Pixel is outside this native character sheet");
    auto& cell = after[p.y * 128 + p.x];
    if (cell != p.before)
      return absl::FailedPreconditionError(
          "Character artwork changed at an offered pixel");
    cell = p.after;
    masks[p.y / 8 * 16 + p.x / 8] |= uint64_t{1} << (p.y % 8 * 8 + p.x % 8);
  }
  std::vector<PixelIndexTarget> targets;
  for (const auto& [tile, mask] : masks)
    targets.push_back({sheet, tile, mask});
  ASSIGN_OR_RETURN(auto plan, PlanPixelIndexReplacement(
                                  state_, targets, {{sheet, std::move(after)}},
                                  "Edit character artwork"));
  return ApplyPixelIndexPlan(state_, undo_manager_, plan);
}

void GraphicsEditor::SetScratchPreview(std::string label,
                                       ScratchPreviewCallback callback) {
  if (scratch_view_)
    scratch_view_->SetAssociatedPreview(std::move(label), std::move(callback));
}

absl::Status GraphicsEditor::Update() {
  // Panels are now drawn via WorkspaceWindowManager::DrawAllVisiblePanels()
  // This Update() only handles editor-level state and keyboard shortcuts

  // Show store changes (undo, redo, imports) in the Arena's display copies.
  if (scratch_view_) {
    scratch_view_->PollSync().IgnoreError();
    scratch_view_->FinishGesture();
  }
  SyncArenaFromStore(state_);
  RefreshGraphicsPreviewPalettes(state_);

  // Keyboard shortcuts (tools, zoom, grid, sheet navigation) are registered
  // in shortcut_configurator.cc, scoped to EditorType::kGraphics.

  CLEAR_AND_RETURN_STATUS(status_)
  return absl::OkStatus();
}

absl::Status GraphicsEditor::Undo() {
  // While the Annotate tool is on, Undo steps through annotation changes.
  // They have their own history and never touch sheet data.
  if (pixel_editor_panel_ && pixel_editor_panel_->annotation_tool().active())
    return pixel_editor_panel_->annotation_tool().Undo();
  if (pixel_editor_panel_)
    pixel_editor_panel_->FinishReleasedGesture();
  if (pixel_editor_panel_ && pixel_editor_panel_->HasActiveStroke())
    return absl::FailedPreconditionError("Finish the pixel stroke before Undo");
  if (scratch_view_)
    scratch_view_->FinishGesture();
  if (scratch_view_ && scratch_view_->HasActiveStroke())
    return absl::FailedPreconditionError(
        "Finish the scratch stroke before Undo");
  RETURN_IF_ERROR(undo_manager_.Undo());
  return scratch_view_ ? scratch_view_->Flush() : absl::OkStatus();
}

absl::Status GraphicsEditor::Redo() {
  if (pixel_editor_panel_ && pixel_editor_panel_->annotation_tool().active())
    return pixel_editor_panel_->annotation_tool().Redo();
  if (pixel_editor_panel_)
    pixel_editor_panel_->FinishReleasedGesture();
  if (pixel_editor_panel_ && pixel_editor_panel_->HasActiveStroke())
    return absl::FailedPreconditionError("Finish the pixel stroke before Redo");
  if (scratch_view_)
    scratch_view_->FinishGesture();
  if (scratch_view_ && scratch_view_->HasActiveStroke())
    return absl::FailedPreconditionError(
        "Finish the scratch stroke before Redo");
  RETURN_IF_ERROR(undo_manager_.Redo());
  return scratch_view_ ? scratch_view_->Flush() : absl::OkStatus();
}

void GraphicsEditor::DrawPrototypeViewer() {
  if (!rom_ || !rom_->is_loaded()) {
    ImGui::TextWrapped(tr(
        "No ROM loaded — CGX/SCR/COL/BIN and clipboard tools work without one. "
        "Load a ROM when you want vanilla palette presets or to save graphics "
        "back into a cartridge image."));
    ImGui::Spacing();
  }
  if (!prototype_import_feedback_.empty()) {
    ImGui::TextColored(gui::GetErrorColor(), ICON_MD_ERROR_OUTLINE " %s",
                       prototype_import_feedback_.c_str());
    if (ImGui::SmallButton(tr("Dismiss##prototype_import_feedback"))) {
      prototype_import_feedback_.clear();
    }
    ImGui::Separator();
  }

  if (open_memory_editor_) {
    ImGui::Begin("Memory Editor", &open_memory_editor_);
    status_ = DrawMemoryEditor();
    ImGui::End();
  }

  constexpr ImGuiTableFlags kGfxEditFlags = ImGuiTableFlags_Reorderable |
                                            ImGuiTableFlags_Resizable |
                                            ImGuiTableFlags_SizingStretchSame;

  BEGIN_TABLE("#gfxEditTable", 4, kGfxEditFlags)
  SETUP_COLUMN("File Import (BIN, CGX, ROM)")
  SETUP_COLUMN("Palette (COL)")
  ImGui::TableSetupColumn("Tilemaps and Objects (SCR, PNL, OBJ)",
                          ImGuiTableColumnFlags_WidthFixed);
  SETUP_COLUMN("Graphics Preview")
  TABLE_HEADERS()
  NEXT_COLUMN() {
    status_ = DrawCgxImport();
    status_ = DrawClipboardImport();
    status_ = DrawFileImport();
    status_ = DrawExperimentalFeatures();
  }

  NEXT_COLUMN() {
    status_ = DrawPaletteControls();
  }

  NEXT_COLUMN()
  scr_canvas_.GetConfig().role = gui::CanvasRole::kCompositeOutput;
  gui::BitmapCanvasPipeline(scr_canvas_, scr_bitmap_, 0x200, 0x200, 0x20,
                            scr_loaded_, false, 0);
  status_ = DrawScrImport();

  NEXT_COLUMN()
  if (super_donkey_) {
    // Super Donkey prototype graphics
    for (size_t i = 0; i < num_sheets_to_load_ && i < gfx_sheets_.size(); i++) {
      if (gfx_sheets_[i].is_active() && gfx_sheets_[i].texture()) {
        ImGui::Image((ImTextureID)(intptr_t)gfx_sheets_[i].texture(),
                     ImVec2(128, 32));
        if ((i + 1) % 4 != 0) {
          ImGui::SameLine();
        }
      }
    }
  } else if (cgx_loaded_ && col_file_) {
    // Load the CGX graphics
    import_canvas_.GetConfig().role = gui::CanvasRole::kCompositeOutput;
    gui::BitmapCanvasPipeline(import_canvas_, cgx_bitmap_, 0x100, 16384, 0x20,
                              cgx_loaded_, true, 5);
  } else {
    // Load the BIN/Clipboard Graphics
    import_canvas_.GetConfig().role = gui::CanvasRole::kCompositeOutput;
    gui::BitmapCanvasPipeline(import_canvas_, bin_bitmap_, 0x100, 16384, 0x20,
                              gfx_loaded_, true, 2);
  }
  END_TABLE()
}

// =============================================================================
// Prototype Viewer Import Methods
// =============================================================================

namespace {

std::optional<std::string> PickFileRow(const char* input_id,
                                       const char* btn_label,
                                       std::string* value,
                                       bool same_line = true) {
  ImGui::InputText(input_id, value);
  if (same_line)
    ImGui::SameLine();
  if (!ImGui::Button(btn_label))
    return std::nullopt;
  std::string chosen = util::FileDialogWrapper::ShowOpenFileDialog();
  return chosen.empty() ? std::nullopt : std::optional<std::string>(chosen);
}

void ReportImport(ToastManager* toasts, std::string& feedback, const char* tag,
                  const absl::Status& status, const std::string& ok_msg) {
  if (!status.ok()) {
    feedback = absl::StrCat("[", tag, "] ", status.message());
    if (toasts)
      toasts->Show(feedback, ToastType::kError);
    return;
  }
  feedback.clear();
  if (toasts && !ok_msg.empty())
    toasts->Show(ok_msg, ToastType::kSuccess);
}

bool DrawActionBtn(const char* label, bool disabled, const char* reason) {
  gui::DisabledScope scope(disabled);
  const bool clicked = ImGui::Button(label);
  if (disabled && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
    ImGui::SetTooltip("%s", reason);
  return clicked && !disabled;
}

void DrawCopyPathBtn(const char* label, const std::string& path,
                     const char* tag, ToastManager* toasts,
                     std::string& feedback) {
  if (DrawActionBtn(label, path.empty(), tr("Select a file first"))) {
    ImGui::SetClipboardText(path.c_str());
    ReportImport(toasts, feedback, tag, absl::OkStatus(), "Copied path");
  }
}

}  // namespace

absl::Status GraphicsEditor::DrawCgxImport() {
  auto* tm = dependencies_.toast_manager;
  auto& fb = prototype_import_feedback_;
  gui::TextWithSeparators("Cgx Import");
  InputInt(tr("BPP"), &current_bpp_);
  if (auto f = PickFileRow("##CGXFile", tr("Open CGX"), &cgx_file_name_)) {
    cgx_file_name_ = *f;
    cgx_file_path_ = std::filesystem::absolute(*f).string();
    is_open_ = cgx_loaded_ = true;
    ReportImport(tm, fb, "CGX", absl::OkStatus(), "Selected CGX: " + *f);
  }
  DrawCopyPathBtn(tr("Copy CGX Path"), cgx_file_path_, "CGX", tm, fb);
  if (DrawActionBtn(tr("Load CGX Data"), cgx_file_path_.empty(),
                    tr("Select a CGX file before loading"))) {
    status_ = gfx::LoadCgx(current_bpp_, cgx_file_path_, cgx_data_,
                           decoded_cgx_, extra_cgx_data_);
    ReportImport(tm, fb, "CGX", status_, "Loaded CGX graphics");
    if (!status_.ok())
      return absl::OkStatus();
    cgx_bitmap_.Create(0x80, 0x200, 8, decoded_cgx_);
    if (col_file_) {
      cgx_bitmap_.SetPalette(decoded_col_);
      gfx::Arena::Get().QueueTextureCommand(
          gfx::Arena::TextureCommandType::UPDATE, &cgx_bitmap_);
    }
  }
  return absl::OkStatus();
}

absl::Status GraphicsEditor::DrawScrImport() {
  auto* tm = dependencies_.toast_manager;
  auto& fb = prototype_import_feedback_;
  if (auto f =
          PickFileRow("##ScrFile", tr("Open SCR"), &scr_file_name_, false)) {
    scr_file_name_ = *f;
    scr_file_path_ = std::filesystem::absolute(*f).string();
    is_open_ = scr_loaded_ = true;
    ReportImport(tm, fb, "SCR", absl::OkStatus(), "Selected SCR: " + *f);
  }
  InputInt(tr("SCR Mod"), &scr_mod_value_);
  if (DrawActionBtn(tr("Load Scr Data"), scr_file_path_.empty(),
                    tr("Select an SCR file before loading"))) {
    status_ = gfx::LoadScr(scr_file_path_, scr_mod_value_, scr_data_);
    if (!status_.ok()) {
      ReportImport(tm, fb, "SCR", status_, "");
      return absl::OkStatus();
    }
    decoded_scr_data_.resize(0x100 * 0x100);
    status_ = gfx::DrawScrWithCgx(current_bpp_, scr_data_, decoded_scr_data_,
                                  decoded_cgx_);
    ReportImport(tm, fb, "SCR draw", status_, "Loaded SCR tilemap");
    if (!status_.ok())
      return absl::OkStatus();
    scr_bitmap_.Create(0x100, 0x100, 8, decoded_scr_data_);
    if (scr_loaded_) {
      scr_bitmap_.SetPalette(decoded_col_);
      gfx::Arena::Get().QueueTextureCommand(
          gfx::Arena::TextureCommandType::UPDATE, &scr_bitmap_);
    }
  }
  return absl::OkStatus();
}

absl::Status GraphicsEditor::DrawPaletteControls() {
  auto* tm = dependencies_.toast_manager;
  auto& fb = prototype_import_feedback_;
  gui::TextWithSeparators("COL Import");
  if (auto f = PickFileRow("##ColFile", tr("Open COL"), &col_file_name_)) {
    const std::string abs = std::filesystem::absolute(*f).string();
    status_ = temp_rom_.LoadFromFile(abs);
    if (status_.ok()) {
      col_file_name_ = *f;
      col_file_path_ = abs;
      auto col_data = gfx::GetColFileData(temp_rom_.mutable_data());
      col_file_palette_group_.clear();
      if (auto grp = gfx::CreatePaletteGroupFromColFile(col_data); grp.ok())
        col_file_palette_group_ = *grp;
      col_file_palette_ = gfx::SnesPalette(col_data);
      decoded_col_ = gfx::DecodeColFile(col_file_path_);
      col_file_ = is_open_ = true;
    }
    ReportImport(tm, fb, "COL", status_, "Loaded COL palette: " + *f);
  }
  HOVER_HINT(".COL, .BAK");
  DrawCopyPathBtn(tr("Copy Col Path"), col_file_path_, "COL", tm, fb);
  if (rom_ && rom_->is_loaded()) {
    gui::TextWithSeparators("ROM Palette");
    gui::InputHex("Palette Index", &current_palette_index_);
    current_palette_ = std::clamp(
        current_palette_, 0,
        static_cast<int>(IM_ARRAYSIZE(kPaletteGroupAddressesKeys)) - 1);
    ImGui::Combo(tr("Palette"), &current_palette_, kPaletteGroupAddressesKeys,
                 IM_ARRAYSIZE(kPaletteGroupAddressesKeys));
  }
  if (col_file_palette_.size() != 0)
    gui::SelectablePalettePipeline(current_palette_index_, refresh_graphics_,
                                   col_file_palette_);
  return absl::OkStatus();
}

absl::Status GraphicsEditor::DrawObjImport() {
  gui::TextWithSeparators("OBJ Import");
  if (auto f = PickFileRow("##ObjFile", tr("Open OBJ"), &obj_file_path_)) {
    const std::string abs = std::filesystem::absolute(*f).string();
    status_ = temp_rom_.LoadFromFile(abs);
    if (status_.ok()) {
      obj_file_path_ = abs;
      is_open_ = obj_loaded_ = true;
    }
    ReportImport(dependencies_.toast_manager, prototype_import_feedback_, "OBJ",
                 status_, "Loaded OBJ file");
  }
  HOVER_HINT(".OBJ, .BAK");
  return absl::OkStatus();
}

absl::Status GraphicsEditor::DrawTilemapImport() {
  gui::TextWithSeparators("Tilemap Import");
  if (auto f =
          PickFileRow("##TMapFile", tr("Open Tilemap"), &tilemap_file_path_)) {
    const std::string abs = std::filesystem::absolute(*f).string();
    status_ = tilemap_rom_.LoadFromFile(abs);
    if (status_.ok()) {
      status_ = gfx::lc_lz2::DecompressV2(tilemap_rom_.data(), 0, 0x800,
                                          gfx::lc_lz2::kNintendoMode1,
                                          tilemap_rom_.size())
                    .status();
      if (status_.ok()) {
        tilemap_file_path_ = abs;
        tilemap_loaded_ = is_open_ = true;
      }
    }
    ReportImport(dependencies_.toast_manager, prototype_import_feedback_,
                 "Tilemap", status_, "Loaded tilemap file");
  }
  HOVER_HINT(".DAT, .BIN, .HEX");
  return absl::OkStatus();
}

absl::Status GraphicsEditor::DrawFileImport() {
  auto* tm = dependencies_.toast_manager;
  auto& fb = prototype_import_feedback_;
  gui::TextWithSeparators("BIN Import");
  if (auto f = PickFileRow("##ROMFile", tr("Open BIN"), &file_path_)) {
    status_ = temp_rom_.LoadFromFile(*f);
    if (status_.ok()) {
      file_path_ = *f;
      is_open_ = true;
    }
    ReportImport(tm, fb, "BIN", status_, "Loaded BIN file: " + *f);
  }
  HOVER_HINT(".BIN, .HEX");
  DrawCopyPathBtn(tr("Copy File Path"), file_path_, "BIN", tm, fb);
  gui::InputHex("BIN Offset", &current_offset_);
  gui::InputHex("BIN Size", &bin_size_);
  if (DrawActionBtn(tr("Decompress BIN"), file_path_.empty(),
                    tr("Select a BIN file before decompressing"))) {
    status_ = DecompressImportData(bin_size_);
    ReportImport(tm, fb, "BIN", status_, "Decompressed BIN graphics");
    RETURN_IF_ERROR(status_);
  }
  return absl::OkStatus();
}

absl::Status GraphicsEditor::DrawClipboardImport() {
  gui::TextWithSeparators("Clipboard Import");
  if (Button(tr("Paste From Clipboard"))) {
    const char* text = ImGui::GetClipboardText();
    if (text) {
      const auto clipboard_data =
          std::vector<uint8_t>(text, text + strlen(text));
      status_ = temp_rom_.LoadFromData(clipboard_data);
      is_open_ = true;
      open_memory_editor_ = true;
    }
  }
  gui::InputHex("Offset", &clipboard_offset_);
  gui::InputHex("Size", &clipboard_size_);
  gui::InputHex("Num Sheets", &num_sheets_to_load_);

  if (Button(tr("Decompress Clipboard Data"))) {
    if (temp_rom_.is_loaded()) {
      status_ = DecompressImportData(0x40000);
    } else {
      status_ = absl::InvalidArgumentError(
          "Please paste data into the clipboard before "
          "decompressing.");
    }
  }

  return absl::OkStatus();
}

absl::Status GraphicsEditor::DrawExperimentalFeatures() {
  gui::TextWithSeparators("Experimental");
  if (Button(tr("Decompress Super Donkey Full"))) {
    if (file_path_.empty()) {
      return absl::InvalidArgumentError(
          "Please select `super_donkey_1.bin` before "
          "importing.");
    }
    RETURN_IF_ERROR(DecompressSuperDonkey())
  }
  ImGui::SetItemTooltip(
      tr("Requires `super_donkey_1.bin` to be imported under the "
         "BIN import section."));
  return absl::OkStatus();
}

absl::Status GraphicsEditor::DrawMemoryEditor() {
  // Caller already owns the "Memory Editor" ImGui window.
  if (!temp_rom_.is_loaded()) {
    ImGui::TextDisabled("%s", tr("No memory loaded"));
    return absl::OkStatus();
  }
  memory_editor_widget_.DrawContents(temp_rom_.mutable_data(),
                                     temp_rom_.size());
  return absl::OkStatus();
}

absl::Status GraphicsEditor::DecompressImportData(int size) {
  ASSIGN_OR_RETURN(import_data_,
                   gfx::lc_lz2::DecompressV2(temp_rom_.data(), current_offset_,
                                             size, 1, temp_rom_.size()));

  auto converted_sheet = gfx::SnesTo8bppSheet(import_data_, 3);
  bin_bitmap_.Create(gfx::kTilesheetWidth, 0x2000, gfx::kTilesheetDepth,
                     converted_sheet);

  if (col_file_) {
    bin_bitmap_.SetPalette(col_file_palette_);
  } else if (rom_ && rom_->is_loaded() && game_data()) {
    const auto& palette_group = game_data()->palette_groups.overworld_animated;
    if (!palette_group.empty()) {
      const int idx =
          (current_palette_ >= 0 &&
           static_cast<size_t>(current_palette_) < palette_group.size())
              ? current_palette_
              : 0;
      z3_rom_palette_ = palette_group[idx];
      bin_bitmap_.SetPalette(z3_rom_palette_);
    }
  }

  gfx::Arena::Get().QueueTextureCommand(gfx::Arena::TextureCommandType::UPDATE,
                                        &bin_bitmap_);
  gfx_loaded_ = true;

  return absl::OkStatus();
}

absl::Status GraphicsEditor::DecompressSuperDonkey() {
  std::optional<gfx::SnesPalette> resolved_palette;
  if (col_file_) {
    if (!col_file_palette_group_.empty()) {
      if (current_palette_index_ >= col_file_palette_group_.size()) {
        return absl::OutOfRangeError(absl::StrFormat(
            "COL palette index %llu out of range (size: %zu)",
            static_cast<unsigned long long>(current_palette_index_),
            col_file_palette_group_.size()));
      }
      resolved_palette =
          col_file_palette_group_[static_cast<int>(current_palette_index_)];
    }
  } else {
    if (!rom_ || !rom_->is_loaded() || !game_data()) {
      return absl::FailedPreconditionError(
          "ROM and GameData must be loaded to apply ROM palettes");
    }
    constexpr int kNumPaletteGroups =
        static_cast<int>(IM_ARRAYSIZE(kPaletteGroupAddressesKeys));
    if (current_palette_ < 0 || current_palette_ >= kNumPaletteGroups) {
      return absl::OutOfRangeError(
          absl::StrFormat("Palette group index %d out of range [0, %d)",
                          current_palette_, kNumPaletteGroups));
    }
    const auto* palette_group = game_data()->palette_groups.get_group(
        kPaletteGroupAddressesKeys[current_palette_]);
    if (palette_group == nullptr || palette_group->empty()) {
      return absl::FailedPreconditionError(
          "Selected palette group is unavailable");
    }
    if (current_palette_index_ >= palette_group->size()) {
      return absl::OutOfRangeError(absl::StrFormat(
          "Palette index %llu out of range for group %s (size: %zu)",
          static_cast<unsigned long long>(current_palette_index_),
          kPaletteGroupAddressesKeys[current_palette_], palette_group->size()));
    }
    z3_rom_palette_ =
        palette_group->palette(static_cast<int>(current_palette_index_));
    resolved_palette = z3_rom_palette_;
  }

  auto decompress_offsets = [&](const auto& offsets,
                                size_t& sheet_index) -> absl::Status {
    for (const auto& offset : offsets) {
      if (sheet_index >= gfx_sheets_.size()) {
        break;
      }
      const int offset_value = std::stoi(offset, nullptr, 16);
      ASSIGN_OR_RETURN(auto decompressed_data,
                       gfx::lc_lz2::DecompressV2(temp_rom_.data(), offset_value,
                                                 0x1000, 1, temp_rom_.size()));
      auto converted_sheet = gfx::SnesTo8bppSheet(decompressed_data, 3);
      gfx_sheets_[sheet_index] =
          gfx::Bitmap(gfx::kTilesheetWidth, gfx::kTilesheetHeight,
                      gfx::kTilesheetDepth, converted_sheet);
      if (resolved_palette.has_value()) {
        gfx_sheets_[sheet_index].SetPalette(*resolved_palette);
      }
      gfx::Arena::Get().QueueTextureCommand(
          gfx::Arena::TextureCommandType::UPDATE, &gfx_sheets_[sheet_index]);
      ++sheet_index;
    }
    return absl::OkStatus();
  };

  size_t i = 0;
  RETURN_IF_ERROR(decompress_offsets(kSuperDonkeyTiles, i));
  RETURN_IF_ERROR(decompress_offsets(kSuperDonkeySprites, i));
  super_donkey_ = true;
  num_sheets_to_load_ = i;

  return absl::OkStatus();
}

void GraphicsEditor::SetShowHoverDetails(bool show) {
  show_hover_details_ = show;
  state_.show_pixel_info_tooltip = show;
  if (sheet_browser_panel_) {
    sheet_browser_panel_->set_show_hover_details(show);
  }
  if (pixel_editor_panel_) {
    pixel_editor_panel_->set_show_hover_details(show);
  }
  if (link_sprite_panel_) {
    link_sprite_panel_->set_show_hover_details(show);
  }
  if (gfx_group_panel_) {
    gfx_group_panel_->set_show_hover_details(show);
  }
}

void GraphicsEditor::NextSheet() {
  if (state_.current_sheet_id + 1 < zelda3::kNumGfxSheets) {
    SelectSheet(state_.current_sheet_id + 1);
  }
}

void GraphicsEditor::OpenPalettesetEditor(bool overworld,
                                          uint8_t palette_set_id) {
  if (paletteset_panel_) {
    if (overworld) {
      paletteset_panel_->SelectOverworldPaletteSet(palette_set_id);
    } else {
      paletteset_panel_->SelectDungeonPaletteSet(palette_set_id);
    }
  }
  if (dependencies_.window_manager) {
    const size_t session_id =
        dependencies_.window_manager->GetActiveSessionId();
    dependencies_.window_manager->OpenWindow(session_id,
                                             "graphics.paletteset_editor");
    dependencies_.window_manager->MarkWindowRecentlyUsed(
        "graphics.paletteset_editor");
    if (ImGui::GetCurrentContext() != nullptr) {
      const std::string window_name =
          dependencies_.window_manager->GetWorkspaceWindowName(
              session_id, "graphics.paletteset_editor");
      if (!window_name.empty()) {
        ImGui::SetWindowFocus(window_name.c_str());
      }
    }
  }
}

void GraphicsEditor::PrevSheet() {
  if (state_.current_sheet_id > 0) {
    SelectSheet(state_.current_sheet_id - 1);
  }
}

void GraphicsEditor::SetPixelTool(PixelTool tool) {
  state_.SetTool(tool);
}

void GraphicsEditor::ZoomIn() {
  state_.ZoomIn();
}

void GraphicsEditor::ZoomOut() {
  state_.ZoomOut();
}

void GraphicsEditor::ResetZoom() {
  if (pixel_editor_panel_) {
    pixel_editor_panel_->RequestActiveFit();
  } else {
    state_.SetZoom(GraphicsEditorState::kInitialSheetZoom);
  }
}

bool GraphicsEditor::IsPixelEditorAtFitZoom() const {
  if (pixel_editor_panel_) {
    return pixel_editor_panel_->IsAtFitZoom();
  }
  return std::fabs(state_.zoom_level -
                   GraphicsEditorState::kInitialSheetZoom) <= 1e-3f;
}

void GraphicsEditor::ToggleGrid() {
  state_.show_grid = !state_.show_grid;
}

absl::Status GraphicsEditor::Cut() {
  if (!pixel_editor_panel_) {
    return absl::FailedPreconditionError("Pixel editor is not open");
  }
  pixel_editor_panel_->CutToSystemClipboard();
  return absl::OkStatus();
}

absl::Status GraphicsEditor::Copy() {
  if (!pixel_editor_panel_) {
    return absl::FailedPreconditionError("Pixel editor is not open");
  }
  pixel_editor_panel_->CopyToSystemClipboard();
  return absl::OkStatus();
}

absl::Status GraphicsEditor::Paste() {
  if (!pixel_editor_panel_) {
    return absl::FailedPreconditionError("Pixel editor is not open");
  }
  pixel_editor_panel_->PasteFromSystemClipboard();
  return absl::OkStatus();
}

void GraphicsEditor::FinishPixelGesture() {
  if (pixel_editor_panel_)
    pixel_editor_panel_->FinishGesture();
}

absl::Status GraphicsEditor::SelectLinkForm(int index) {
  if (!link_sprite_panel_) {
    return absl::FailedPreconditionError("Link sprite panel is unavailable");
  }
  link_sprite_panel_->RefreshCustomForms();
  return link_sprite_panel_->SelectForm(index);
}

void GraphicsEditor::SetOosgEditWorld(zelda3::GfxSheetWindowWorld world) {
  state_.oosg_edit_world = world;
}

zelda3::GfxSheetWindowWorld GraphicsEditor::oosg_edit_world() const {
  return state_.oosg_edit_world;
}

void GraphicsEditor::SelectSheet(uint16_t sheet_id) {
  if (sheet_id >= zelda3::kNumGfxSheets) {
    return;
  }
  state_.SelectSheet(sheet_id);
  state_.requested_sheet_tab = sheet_id;
  if (CanEditOosgWorldSheet(state_, sheet_id)) {
    LoadOosgWorldIntoEditor(state_, sheet_id, state_.oosg_edit_world)
        .IgnoreError();
  }
  if (sheet_browser_panel_) {
    ApplyUsageDefaultPaletteIfNeeded(state_, sheet_id,
                                     sheet_browser_panel_->inventory(),
                                     sheet_browser_panel_->sheet_associations(),
                                     sheet_browser_panel_->palette_catalog())
        .IgnoreError();
  }
}

absl::Status GraphicsEditor::OpenSheet(
    int sheet_id, std::optional<GraphicsPaletteSelection> pal,
    std::optional<GraphicsEditContext> source_context, bool open_pixel_editor) {
  if (sheet_id < 0 || sheet_id >= static_cast<int>(zelda3::kNumGfxSheets)) {
    return absl::InvalidArgumentError(
        absl::StrFormat("Invalid graphics sheet %d", sheet_id));
  }
  const uint16_t sid = static_cast<uint16_t>(sheet_id);
  if (state_.selection.is_floating) {
    return absl::FailedPreconditionError(
        "Commit or cancel the floating paste before opening another sheet");
  }

  SyncArenaFromStore(state_);

  if (source_context.has_value()) {
    size_t matched_target = source_context->selected_target;
    const bool current_matches =
        matched_target < source_context->targets.size() &&
        !source_context->targets[matched_target].is_4bpp_preview &&
        source_context->targets[matched_target].sheet_id == sid;
    for (size_t i = 0; !current_matches && i < source_context->targets.size();
         ++i) {
      const auto& target = source_context->targets[i];
      if (!target.is_4bpp_preview && target.sheet_id == sid) {
        matched_target = i;
        break;
      }
    }
    RETURN_IF_ERROR(OpenInContext(std::move(*source_context)));
    if (matched_target < state_.source_context->targets.size() &&
        matched_target != state_.source_context->selected_target) {
      state_.SelectSourceTarget(matched_target);
      const auto& active = state_.source_context->targets[matched_target];
      if (!active.is_4bpp_preview &&
          CanEditOosgWorldSheet(state_, active.sheet_id)) {
        LoadOosgWorldIntoEditor(state_, active.sheet_id, state_.oosg_edit_world)
            .IgnoreError();
      }
    }
    if (pal.has_value()) {
      if (!SetGraphicsPreviewPalette(state_, sid, pal).ok() &&
          state_.game_data != nullptr) {
        state_.preview_palettes[sid] = *pal;
      }
    }
    return absl::OkStatus();
  }

  FinishPixelGesture();
  if (sid != state_.current_sheet_id) {
    state_.selection.Clear();
  }
  state_.ClearSourceContext();
  SelectSheet(sid);
  if (pal.has_value()) {
    if (!SetGraphicsPreviewPalette(state_, sid, pal).ok()) {
      state_.preview_palettes[sid] = *pal;
    }
  }
  if (open_pixel_editor && dependencies_.window_manager) {
    dependencies_.window_manager->OpenWindow("graphics.pixel_editor");
  }
  return absl::OkStatus();
}

absl::Status GraphicsEditor::OpenSheetPreservingContext(
    int sheet_id, bool open_pixel_editor) {
  if (sheet_id < 0 || sheet_id >= static_cast<int>(zelda3::kNumGfxSheets)) {
    return absl::InvalidArgumentError(
        absl::StrFormat("Invalid graphics sheet %d", sheet_id));
  }
  const uint16_t sid = static_cast<uint16_t>(sheet_id);
  std::optional<GraphicsEditContext> preserved_ctx;
  if (state_.source_context &&
      state_.source_context->owner == state_.game_data) {
    // A Tile16 can use the same sheet for several quadrants.
    if (const auto* active = state_.SourceTarget();
        active && !active->is_4bpp_preview && active->sheet_id == sid) {
      preserved_ctx = *state_.source_context;
    }
    for (size_t i = 0;
         !preserved_ctx && i < state_.source_context->targets.size(); ++i) {
      if (!state_.source_context->targets[i].is_4bpp_preview &&
          state_.source_context->targets[i].sheet_id == sid) {
        preserved_ctx = *state_.source_context;
        preserved_ctx->selected_target = i;
        break;
      }
    }
  }
  std::optional<GraphicsPaletteSelection> preserved_pal;
  if (const auto* pal = state_.PreviewPalette(sid)) {
    preserved_pal = *pal;
  }
  return OpenSheet(sheet_id, std::move(preserved_pal), std::move(preserved_ctx),
                   open_pixel_editor);
}

float GraphicsEditor::PixelEditorZoom() const {
  return pixel_editor_panel_ ? pixel_editor_panel_->zoom_level()
                             : state_.zoom_level;
}

void GraphicsEditor::SetPixelEditorZoom(float zoom) {
  if (!std::isfinite(zoom)) {
    return;
  }
  if (pixel_editor_panel_) {
    pixel_editor_panel_->set_zoom_level(zoom);
  } else {
    state_.SetZoom(zoom);
  }
}

float GraphicsEditor::ScratchListWidth() const {
  if (scratch_view_) {
    return scratch_view_->scratch_list_width();
  }
  return pending_scratch_list_width_.value_or(
      GraphicsScratchView::kDefaultScratchListWidth);
}

void GraphicsEditor::SetScratchListWidth(float width) {
  if (!std::isfinite(width)) {
    return;
  }
  if (scratch_view_) {
    scratch_view_->set_scratch_list_width(width);
  } else {
    pending_scratch_list_width_ =
        std::clamp(width, GraphicsScratchView::kMinScratchListWidth,
                   GraphicsScratchView::kMaxScratchListWidth);
  }
}

bool GraphicsEditor::HasActivePixelStroke() const {
  return pixel_editor_panel_ != nullptr &&
         pixel_editor_panel_->HasActiveStroke();
}

bool GraphicsEditor::IsLivePreviewEnabled() const {
  return pixel_editor_panel_ == nullptr ||
         pixel_editor_panel_->live_preview_enabled();
}

std::optional<GraphicsPaletteSelection> MakeOverworldSlotPaletteSelection(
    const zelda3::OverworldMap& map, int slot,
    std::optional<int> palette_row_override) {
  if (slot < 0 || slot >= 8) {
    return std::nullopt;
  }
  const gfx::SheetRole role = gfx::RoleForBlocksetSlot(slot);
  const int row = palette_row_override.value_or(
      static_cast<int>(gfx::DefaultBindingFor(role).cgram_base_row));
  if (row < 0 || row >= 8) {
    return std::nullopt;
  }
  const int half_offset =
      zelda3::OverworldMap::SlotUsesHighPaletteHalf(slot) ? 8 : 0;
  const auto& colors = map.current_palette();
  if (colors.size() < static_cast<size_t>((row + 1) * 16)) {
    return std::nullopt;
  }
  gfx::SnesPalette full_cgram = colors;
  GraphicsPaletteSelection sel;
  sel.row = row;
  sel.half_offset = half_offset;
  sel.custom_palette = std::move(full_cgram);
  sel.label = absl::StrFormat("Map %02X Slot %d (row %d %s)", map.index(), slot,
                              row, half_offset == 8 ? "HI" : "LO");
  return sel;
}

std::optional<GraphicsPaletteSelection> MakeDungeonSlotPaletteSelection(
    const zelda3::Room& room, int slot, const zelda3::GameData* owner,
    std::optional<int> palette_row_override) {
  if (slot < 0 || slot >= 16) {
    return std::nullopt;
  }
  if (slot < 8) {
    const int row = palette_row_override.value_or(2);
    if (row < 0 || row >= 8) {
      return std::nullopt;
    }
    const int half_offset = room.BackgroundPaletteOffset(slot);
    std::vector<gfx::SnesColor> cgram_colors;
    const auto& rendered = room.rendered_palette();
    if (rendered.size() >= static_cast<size_t>((row + 1) * 16)) {
      cgram_colors.reserve(rendered.size());
      for (const auto& c : rendered) {
        cgram_colors.emplace_back(c.r, c.g, c.b);
      }
    } else {
      const gfx::SnesPalette active = room.ResolveActiveDungeonPalette();
      if (row < 2 || active.empty()) {
        return std::nullopt;
      }
      const auto built = zelda3::BuildDungeonRenderPalette(active);
      cgram_colors.reserve(built.size());
      for (const auto& c : built) {
        cgram_colors.emplace_back(c.r, c.g, c.b);
      }
    }
    if (cgram_colors.size() < static_cast<size_t>((row + 1) * 16)) {
      return std::nullopt;
    }
    GraphicsPaletteSelection sel;
    sel.row = row;
    sel.half_offset = half_offset;
    sel.custom_palette = gfx::SnesPalette(std::move(cgram_colors));
    sel.label = absl::StrFormat("Room %03X Slot %02d (row %d %s)", room.id(),
                                slot, row, half_offset == 8 ? "HI" : "LO");
    return sel;
  }

  if (owner == nullptr) {
    return std::nullopt;
  }
  const int default_row = slot < 12 ? 9 : slot == 12 ? 8 : slot == 13 ? 13 : 14;
  const int row = palette_row_override.value_or(default_row);
  if (row < 8 || row >= 16) {
    return std::nullopt;
  }
  const auto sprite_cgram =
      zelda3::BuildDungeonSpriteRenderPalette(room, owner);
  std::vector<gfx::SnesColor> cgram_colors;
  cgram_colors.reserve(sprite_cgram.size());
  for (const auto& c : sprite_cgram) {
    cgram_colors.emplace_back(c.r, c.g, c.b);
  }
  GraphicsPaletteSelection sel;
  sel.row = row;
  sel.half_offset = 0;
  sel.custom_palette = gfx::SnesPalette(std::move(cgram_colors));
  sel.label = absl::StrFormat("Room %03X Slot %02d (Sprite row %d)", room.id(),
                              slot, row - 8);
  return sel;
}

void GraphicsEditor::DrawEmbeddedPixelSurface() {
  if (pixel_editor_panel_)
    pixel_editor_panel_->DrawEmbeddedSurface();
}

void GraphicsEditor::DrawEmbeddedPaletteRail() {
  if (palette_controls_panel_)
    palette_controls_panel_->Update().IgnoreError();
}

void GraphicsEditor::DrawEmbeddedPreview() {
  if (!usage_preview_view_)
    return;
  const auto* current_project = project();
  usage_preview_view_->SetHackName(
      current_project != nullptr
          ? std::string(current_project->hack_manifest.hack_name())
          : std::string());
  usage_preview_view_->DrawCompact();
}

void GraphicsEditor::CaptureSelectionToScratch() {
  FinishPixelGesture();
  if (!scratch_view_)
    return;
  const auto status = scratch_view_->CaptureSheet();
  if (status.ok()) {
    state_.OpenScratchAssetInPixelEditor(scratch_view_->selected_id());
  }
  if (dependencies_.window_manager) {
    dependencies_.window_manager->OpenWindow("graphics.scratch");
    dependencies_.window_manager->OpenWindow("graphics.pixel_editor");
  }
}

void GraphicsEditor::EnsureWorkbenchFrameStateLoaded() {
  const auto specs = BuildGraphicsWorkbenchSpecs();
  if (workbench_frame_state_loaded_) {
    workbench_frame_state_.EnsureViewsInitialized(specs);
    return;
  }
  workbench_frame_state_.left_width_em = 19.0f;
  workbench_frame_state_.right_width_em = 22.0f;
  workbench_frame_state_.show_left = true;
  workbench_frame_state_.show_right = true;
  if (dependencies_.user_settings != nullptr) {
    (void)LoadEditorFrameStateFromSettings(*dependencies_.user_settings,
                                           "graphics", specs,
                                           &workbench_frame_state_);
  } else {
    workbench_frame_state_.EnsureViewsInitialized(specs);
  }
  workbench_frame_state_loaded_ = true;
}

void GraphicsEditor::PersistWorkbenchFrameState() {
  if (dependencies_.user_settings == nullptr) {
    return;
  }
  SaveEditorFrameStateToSettings(dependencies_.user_settings, "graphics",
                                 workbench_frame_state_);
  dependencies_.user_settings->Save().IgnoreError();
}

void GraphicsEditor::RevealWorkbenchView(std::string_view view_id) {
  EnsureWorkbenchFrameStateLoaded();
  auto it = workbench_frame_state_.views.find(std::string(view_id));
  if (it == workbench_frame_state_.views.end()) {
    return;
  }
  it->second.visible = true;
  it->second.open = true;
  if (it->second.side == EditorFrameSide::kLeft) {
    workbench_frame_state_.show_left = true;
  } else {
    workbench_frame_state_.show_right = true;
  }
  PersistWorkbenchFrameState();
}

bool GraphicsEditor::IsWorkbenchWindowOpen() const {
  return dependencies_.window_manager != nullptr &&
         dependencies_.window_manager->IsWindowOpen(dependencies_.session_id,
                                                    "graphics.workbench");
}

void GraphicsEditor::DrawWorkbench() {
  EnsureWorkbenchFrameStateLoaded();
  if (scratch_view_) {
    scratch_view_->PollSync().IgnoreError();
    scratch_view_->FinishGesture();
  }

  auto views = BuildGraphicsWorkbenchSpecs({
      .draw_sheets =
          [this](float) {
            if (sheet_browser_panel_) {
              status_ = sheet_browser_panel_->Update();
            }
          },
      .draw_scratch =
          [this](float) {
            if (scratch_view_) {
              bool open = true;
              scratch_view_->Draw(&open);
            }
          },
      .draw_palette =
          [this](float) {
            if (palette_controls_panel_) {
              status_ = palette_controls_panel_->Update();
            }
          },
      .draw_import =
          [this](float) {
            if (image_import_view_) {
              status_ = image_import_view_->Update();
            }
          },
      .draw_usage =
          [this](float) {
            if (usage_preview_view_) {
              const auto* current_project = project();
              usage_preview_view_->SetHackName(
                  current_project != nullptr
                      ? std::string(current_project->hack_manifest.hack_name())
                      : std::string());
              usage_preview_view_->Draw();
            }
          },
  });

  EditorFrameConfig frame_config;
  frame_config.editor_id = "graphics";
  frame_config.automation_prefix = "Graphics/Workbench";
  if (state_.active_scratch_asset_id.has_value() && scratch_view_) {
    if (const auto* asset =
            scratch_view_->AssetById(*state_.active_scratch_asset_id)) {
      frame_config.document_title = asset->name;
      frame_config.document_subtitle =
          absl::StrFormat("%dbpp Scratch", asset->bpp);
    }
  }
  if (frame_config.document_title.empty()) {
    frame_config.document_title =
        absl::StrFormat("Sheet $%02X", state_.current_sheet_id);
    if (state_.source_context) {
      frame_config.document_subtitle = state_.source_context->label;
    } else if (IsSharedRomSheet(state_.current_sheet_id)) {
      frame_config.document_subtitle = "Shared ROM (3bpp)";
    } else if (game_data() && game_data()->gfx_sheet_source) {
      frame_config.document_subtitle = "Source-backed";
    }
  }

  const bool has_pending = HasPendingGraphicsChanges();
  const bool gesture_blocking =
      state_.selection.is_floating ||
      (pixel_editor_panel_ && pixel_editor_panel_->HasActiveStroke());
  const bool can_save_target = (rom_ != nullptr && rom_->is_loaded()) ||
                               HasIndependentPendingScratchChanges();
  frame_config.has_unsaved_changes = has_pending;
  frame_config.can_save = can_save_target && !gesture_blocking;
  if (gesture_blocking) {
    frame_config.save_tooltip =
        "Finish the active stroke or commit/cancel the floating paste before "
        "saving";
  } else if (!can_save_target) {
    frame_config.save_tooltip =
        "Load a ROM or modify scratch assets before saving";
  } else {
    frame_config.save_tooltip = "Save graphics changes";
  }
  frame_config.on_save = [this]() {
    const absl::Status save_status = Save();
    status_ = save_status;
    if (dependencies_.toast_manager != nullptr) {
      if (!save_status.ok()) {
        dependencies_.toast_manager->Show(std::string(save_status.message()),
                                          ToastType::kError);
      } else if (last_save_refusal_warning_.empty()) {
        dependencies_.toast_manager->Show("Saved graphics changes",
                                          ToastType::kSuccess);
      }
    }
  };
  frame_config.draw_tools_menu = [this]() {
    auto* wm = dependencies_.window_manager;
    const size_t session_id =
        wm != nullptr ? wm->GetActiveSessionId() : dependencies_.session_id;
    auto toggle_tool = [&](const char* label, const char* panel_id) {
      const bool open = wm != nullptr && wm->IsWindowOpen(session_id, panel_id);
      if (ImGui::MenuItem(label, nullptr, open, wm != nullptr)) {
        if (open) {
          wm->CloseWindow(session_id, panel_id);
        } else if (!wm->OpenWindowFloating(session_id, panel_id)) {
          wm->OpenWindow(session_id, panel_id);
        }
      }
    };
    toggle_tool(ICON_MD_VIEW_MODULE " Gfx Groups", "graphics.gfx_group_editor");
    toggle_tool(ICON_MD_COLOR_LENS " Palettesets",
                "graphics.paletteset_editor");
    toggle_tool(ICON_MD_PERSON " Link Sprite", "graphics.link_sprite_editor");
    toggle_tool(ICON_MD_SWAP_HORIZ " Trade Chain", "graphics.trade_chains");
    toggle_tool(ICON_MD_CONSTRUCTION " Prototype Viewer",
                "graphics.prototype_viewer");
    toggle_tool(ICON_MD_VIEW_IN_AR " Polyhedral", "graphics.polyhedral");
  };
  frame_config.draw_view_menu = [this]() {
    const bool hover = show_hover_details_;
    if (ImGui::MenuItem(tr("Hover Details"), nullptr, hover)) {
      SetShowHoverDetails(!hover);
    }
    const bool grid = state_.show_grid;
    if (ImGui::MenuItem(tr("Pixel Grid"), nullptr, grid)) {
      ToggleGrid();
    }
  };
  frame_config.draw_center = [this]() {
    SyncArenaFromStore(state_);
    RefreshGraphicsPreviewPalettes(state_);
    if (pixel_editor_panel_) {
      status_ = pixel_editor_panel_->Update();
    }
  };
  frame_config.default_left_width_em = 19.0f;
  frame_config.default_right_width_em = 22.0f;
  frame_config.min_sidebar_width_em = 14.0f;
  frame_config.max_sidebar_width_em = 36.0f;

  const EditorFrameDrawResult frame_res =
      DrawEditorFrame(frame_config, views, workbench_frame_state_);
  if (frame_res.layout_dirty_on_release) {
    PersistWorkbenchFrameState();
  }
}

void GraphicsEditor::ToggleWorkbenchPanel(const char* window_id) {
  if (window_id == nullptr)
    return;
  if (IsWorkbenchWindowOpen()) {
    if (const auto view_id = WorkbenchViewIdForPanelId(window_id)) {
      EnsureWorkbenchFrameStateLoaded();
      auto it = workbench_frame_state_.views.find(std::string(*view_id));
      if (it != workbench_frame_state_.views.end()) {
        if (IsWorkbenchPanelOpen(window_id)) {
          it->second.visible = false;
        } else {
          it->second.visible = true;
          it->second.open = true;
          if (it->second.side == EditorFrameSide::kLeft) {
            workbench_frame_state_.show_left = true;
          } else {
            workbench_frame_state_.show_right = true;
          }
        }
        PersistWorkbenchFrameState();
        return;
      }
    }
  }
  if (!dependencies_.window_manager)
    return;
  if (dependencies_.window_manager->IsWindowOpen(window_id))
    dependencies_.window_manager->CloseWindow(window_id);
  else
    dependencies_.window_manager->OpenWindow(window_id);
}

bool GraphicsEditor::IsWorkbenchPanelOpen(const char* window_id) const {
  if (window_id == nullptr)
    return false;
  if (IsWorkbenchWindowOpen()) {
    if (const auto view_id = WorkbenchViewIdForPanelId(window_id)) {
      auto it = workbench_frame_state_.views.find(std::string(*view_id));
      if (it == workbench_frame_state_.views.end()) {
        return false;
      }
      const bool side_open = it->second.side == EditorFrameSide::kLeft
                                 ? workbench_frame_state_.show_left
                                 : workbench_frame_state_.show_right;
      return it->second.visible && side_open;
    }
  }
  return dependencies_.window_manager != nullptr &&
         dependencies_.window_manager->IsWindowOpen(window_id);
}

void GraphicsEditor::OpenNewGraphicModal() {
  if (pixel_editor_panel_)
    pixel_editor_panel_->OpenNewGraphicModal();
}

// Resolve a single physical target before switching planes. A failed lookup
// must leave the current sheet, pixel selection and source context intact.
absl::Status GraphicsEditor::OpenWorldContext(
    GraphicsEditContext context, zelda3::GfxSheetWindowWorld world) {
  if (!state_.game_data || context.owner != state_.game_data ||
      context.targets.size() != 1 || context.targets.front().is_4bpp_preview)
    return absl::InvalidArgumentError("Expected one physical source in this session");
  const auto& target = context.targets.front();
  const auto sheet = target.sheet_id;
  const auto& data = *state_.game_data;
  if (sheet >= zelda3::kNumGfxSheets || target.tile_index >= 64 ||
      target.palette.size() != 8 || !data.sheet_store.HasSheet(sheet) ||
      zelda3::GetGfxSheetStorageKind(sheet) ==
          zelda3::GfxSheetStorageKind::kCompressed2bpp)
    return absl::InvalidArgumentError("Expected a loaded 3bpp source");
  if (state_.selection.is_floating ||
      (pixel_editor_panel_ && pixel_editor_panel_->HasActiveStroke()))
    return absl::FailedPreconditionError("Finish the current stroke or paste first");
  context.plane_pinned = true;
  context.bound_world.reset();
  if (CanEditOosgWorldSheet(state_, sheet)) {
    const auto w = static_cast<size_t>(world);
    const auto& rows = data.source_world_sheet_pixels;
    const bool available = data.gfx_sheet_window
        ? data.gfx_sheet_window->ContainsSheet(sheet) &&
              w < data.gfx_sheet_window->world_count &&
              data.HasGraphicsSheetForWorld(sheet, world) &&
              !data.IsUnclaimedGraphicsSheetForWorld(sheet, world)
        : w < rows.size() && rows[w].contains(sheet) &&
              rows[w].at(sheet).size() == 0x1000u;
    if (!available)
      return absl::FailedPreconditionError("The selected world has no backing sheet");
    FinishPixelGesture();
    RETURN_IF_ERROR(LoadOosgWorldIntoEditor(state_, sheet, world));
    context.bound_world = world;
    state_.oosg_edit_world = world;
  }
  return OpenInContext(std::move(context));
}

absl::Status GraphicsEditor::OpenInContext(GraphicsEditContext context) {
  if (context.owner == nullptr || context.owner != state_.game_data) {
    return absl::FailedPreconditionError(
        "Graphics context belongs to a different ROM session");
  }
  if (context.targets.empty()) {
    return absl::InvalidArgumentError("Graphics context has no editable tiles");
  }
  for (const auto& target : context.targets) {
    if (target.is_4bpp_preview) {
      if (target.palette.size() != 16) {
        return absl::InvalidArgumentError(
            "4bpp preview graphics context needs sixteen indexed colors");
      }
      continue;
    }
    if (target.sheet_id >= zelda3::kNumGfxSheets || target.tile_index >= 64 ||
        target.palette.size() != 8 ||
        zelda3::GetGfxSheetStorageKind(target.sheet_id) ==
            zelda3::GfxSheetStorageKind::kCompressed2bpp ||
        !state_.game_data->sheet_store.HasSheet(target.sheet_id)) {
      return absl::InvalidArgumentError(
          "Graphics context needs loaded 3bpp sheets and eight indexed colors");
    }
  }
  if (state_.selection.is_floating) {
    return absl::FailedPreconditionError(
        "Commit or cancel the floating paste before opening another source");
  }
  FinishPixelGesture();
  state_.selection.Clear();
  state_.source_context = std::move(context);
  ++state_.source_context_revision;
  if (!state_.on_preview_target_selected) {
    state_.on_preview_target_selected = [this](size_t index) {
      SyncPreviewTargetToScratch(index);
    };
  }
  state_.SelectSourceTarget(0);
  if (state_.source_context.has_value() &&
      !state_.source_context->targets.empty()) {
    const auto& first = state_.source_context->targets[0];
    if (!first.is_4bpp_preview &&
        CanEditOosgWorldSheet(state_, first.sheet_id)) {
      LoadOosgWorldIntoEditor(state_, first.sheet_id, state_.oosg_edit_world)
          .IgnoreError();
    }
  }
  if (pixel_editor_panel_) {
    pixel_editor_panel_->ShowSourcePreview();
    // Zero-setup focused edit: pencil, a visible nonzero color and the large
    // source tile, whatever tool, zoom or layout the editor was left in.
    pixel_editor_panel_->EnterFocusedTileEdit();
  }
  if (dependencies_.window_manager) {
    dependencies_.window_manager->OpenWindow("graphics.pixel_editor");
    // Source preview is embedded. Outside a focused source edit, deliberately
    // opened comparison windows keep their visibility, pins and layout.
  }
  return absl::OkStatus();
}

absl::Status GraphicsEditor::ReorderSourcePalette(
    const std::vector<size_t>& targets,
    const std::array<uint8_t, 8>& permutation) {
  if (pixel_editor_panel_ && pixel_editor_panel_->HasActiveStroke())
    return absl::FailedPreconditionError("Finish the pixel stroke first");
  RETURN_IF_ERROR(ApplyPalettePixelPermutation(state_, undo_manager_, targets,
                                               permutation));
  RefreshGraphicsPreviewPalettes(state_);
  return absl::OkStatus();
}

void GraphicsEditor::HighlightTile(uint16_t sheet_id, uint16_t tile_index,
                                   const std::string& label,
                                   double duration_secs) {
  if (sheet_id >= zelda3::kNumGfxSheets) {
    return;
  }
  state_.HighlightTile(sheet_id, tile_index, label, duration_secs);
}

void GraphicsEditor::DrawEditorMenu() {
  auto* window_manager = dependencies_.window_manager;
  const size_t session_id =
      window_manager ? window_manager->GetActiveSessionId() : 0;
  auto toggle_panel = [&](const char* label, const char* panel_id) {
    const bool open =
        window_manager && window_manager->IsWindowOpen(session_id, panel_id);
    if (ImGui::MenuItem(label, nullptr, open, window_manager != nullptr)) {
      window_manager->ToggleWindow(session_id, panel_id);
    }
  };
  toggle_panel(ICON_MD_WORKSPACES " Graphics Workbench", "graphics.workbench");
  toggle_panel(ICON_MD_BRUSH " Pixel Editor", "graphics.pixel_editor");
  toggle_panel(ICON_MD_GRID_VIEW " Sheet Browser", "graphics.sheet_browser_v2");
  toggle_panel(ICON_MD_COLLECTIONS " Project Graphics Assets",
               "graphics.project_assets");
  toggle_panel(ICON_MD_PALETTE " Palette Controls",
               "graphics.palette_controls");
  toggle_panel(ICON_MD_COLOR_LENS " Palettesets (Dungeon & OW)",
               "graphics.paletteset_editor");
  toggle_panel(ICON_MD_VIEW_MODULE " GFX Groups", "graphics.gfx_group_editor");
  if (ImGui::BeginMenu(ICON_MD_BUILD " Specialized Tools")) {
    toggle_panel(ICON_MD_PERSON " Link & Mask Sprites",
                 "graphics.link_sprite_editor");
    toggle_panel(ICON_MD_IMAGE " Image Import", "graphics.image_import");
    toggle_panel(ICON_MD_PREVIEW " Usage Preview", "graphics.usage_preview");
    toggle_panel(ICON_MD_SWAP_HORIZ " Trade Chains", "graphics.trade_chains");
    toggle_panel(ICON_MD_VIEW_IN_AR " Polyhedral 3D Editor",
                 "graphics.polyhedral");
    toggle_panel(ICON_MD_SCIENCE " Prototype Viewer",
                 "graphics.prototype_viewer");
    ImGui::EndMenu();
  }
  // Key hints come from the live bindings so they cannot drift.
  const std::string prev_key = ShortcutLabelForAction(
      dependencies_.shortcut_manager, "graphics.prev_sheet");
  const std::string next_key = ShortcutLabelForAction(
      dependencies_.shortcut_manager, "graphics.next_sheet");
  const std::string grid_key = ShortcutLabelForAction(
      dependencies_.shortcut_manager, "graphics.toggle_grid");
  const auto key_or_null = [](const std::string& key) {
    return key.empty() ? nullptr : key.c_str();
  };
  ImGui::Separator();
  if (ImGui::MenuItem(ICON_MD_SKIP_PREVIOUS " Previous Sheet",
                      key_or_null(prev_key))) {
    PrevSheet();
  }
  if (ImGui::MenuItem(ICON_MD_SKIP_NEXT " Next Sheet", key_or_null(next_key))) {
    NextSheet();
  }
  ImGui::Separator();
  if (ImGui::MenuItem(ICON_MD_GRID_ON " Toggle Grid", key_or_null(grid_key))) {
    ToggleGrid();
  }
}

void GraphicsEditor::DrawFocusedSheetCanvas(
    uint16_t sheet_id, const std::function<void()>& open_full_graphics) {
  SyncArenaFromStore(state_);
  RefreshGraphicsPreviewPalettes(state_);
  auto& sheets = gfx::Arena::Get().gfx_sheets();
  if (sheet_id >= sheets.size() || !sheets[sheet_id].is_active()) {
    ImGui::TextDisabled(tr("Sheet $%02X unavailable."), sheet_id);
    return;
  }

  ImGui::AlignTextToFramePadding();
  ImGui::Text(ICON_MD_IMAGE " Sheet $%02X", sheet_id);
  ImGui::SameLine();
  if (ImGui::SmallButton(focused_sheet_grid_ ? ICON_MD_GRID_ON " Grid"
                                             : ICON_MD_GRID_OFF " Grid")) {
    focused_sheet_grid_ = !focused_sheet_grid_;
  }
  auto& canvas = focused_sheet_canvases_[sheet_id];
  if (!canvas) {
    canvas = std::make_unique<gui::Canvas>(
        absl::StrFormat("FocusedGfxSheet_%u", sheet_id), ImVec2(128.0f, 32.0f),
        gui::CanvasGridSize::k8x8);
    canvas->SetGlobalScale(2.0f);
  }
  static constexpr std::array<float, 8> kFocusedSheetZoomStops = {
      1.0f, 2.0f, 3.0f, 4.0f, 6.0f, 8.0f, 12.0f, 16.0f};
  auto step_sheet_zoom = [&](int dir) {
    const float cur = canvas->global_scale();
    if (dir > 0) {
      for (float stop : kFocusedSheetZoomStops) {
        if (stop > cur + 1e-3f) {
          canvas->SetGlobalScale(stop);
          return;
        }
      }
      canvas->SetGlobalScale(kFocusedSheetZoomStops.back());
    } else {
      for (auto it = kFocusedSheetZoomStops.rbegin();
           it != kFocusedSheetZoomStops.rend(); ++it) {
        if (*it < cur - 1e-3f) {
          canvas->SetGlobalScale(*it);
          return;
        }
      }
      canvas->SetGlobalScale(kFocusedSheetZoomStops.front());
    }
  };
  bool fit_requested = false;
  ImGui::SameLine();
  if (gui::SmallIconButton(ICON_MD_ZOOM_OUT "##FocusedSheetZoomOut")) {
    step_sheet_zoom(-1);
  }
  ImGui::SetItemTooltip("%s", tr("Zoom out (-)"));
  ImGui::SameLine();
  const int zoom_x =
      std::max(1, static_cast<int>(std::lround(canvas->global_scale())));
  const std::string zoom_label =
      absl::StrFormat("%dx##FocusedSheetZoomReset", zoom_x);
  if (ImGui::SmallButton(zoom_label.c_str())) {
    canvas->SetGlobalScale(2.0f);
  }
  ImGui::SetItemTooltip("%s", tr("Reset zoom to 2x (0)"));
  ImGui::SameLine();
  if (gui::SmallIconButton(ICON_MD_ZOOM_IN "##FocusedSheetZoomIn")) {
    step_sheet_zoom(+1);
  }
  ImGui::SetItemTooltip("%s", tr("Zoom in (=)"));
  ImGui::SameLine();
  if (gui::SmallIconButton(ICON_MD_FIT_SCREEN "##FocusedSheetZoomFit")) {
    fit_requested = true;
  }
  ImGui::SetItemTooltip("%s", tr("Fit sheet to view (Shift+0)"));
  ImGui::SameLine();
  if (ImGui::SmallButton(ICON_MD_OPEN_IN_NEW " Full Graphics")) {
    SelectSheet(sheet_id);
    if (open_full_graphics) {
      open_full_graphics();
    }
  }
  ImGui::Separator();

  if (ImGui::BeginChild("##FocusedSheetCanvas", ImVec2(0.0f, 0.0f),
                        ImGuiChildFlags_None)) {
    const ImVec2 avail = ImGui::GetContentRegionAvail();
    auto& bmp = const_cast<gfx::Bitmap&>(sheets[sheet_id]);
    auto apply_fit = [&]() {
      const float bw = std::max(1.0f, static_cast<float>(bmp.width()));
      const float bh = std::max(1.0f, static_cast<float>(bmp.height()));
      const float raw_fit = std::min(avail.x / bw, avail.y / bh);
      const float snapped = std::clamp(std::floor(raw_fit), 1.0f, 16.0f);
      canvas->SetGlobalScale(snapped);
    };
    if (fit_requested) {
      apply_fit();
    }
    auto& io = ImGui::GetIO();
    const bool child_hovered =
        ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows);
    const bool child_focused =
        ImGui::IsWindowFocused(ImGuiFocusedFlags_ChildWindows);
    const bool any_popup =
        ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId);
    static std::unordered_map<uint16_t, float> sheet_wheel_residual;
    if (child_hovered && (io.KeyCtrl || io.KeySuper) && !io.WantTextInput &&
        !any_popup && std::fabs(io.MouseWheel) > 0.01f) {
      float& res = sheet_wheel_residual[sheet_id];
      if ((io.MouseWheel > 0.0f) != (res > 0.0f) && res != 0.0f) {
        res = 0.0f;
      }
      res += io.MouseWheel;
      const int steps = static_cast<int>(std::trunc(res));
      if (steps != 0) {
        res -= static_cast<float>(steps);
        for (int i = 0; i < std::abs(steps); ++i) {
          step_sheet_zoom(steps > 0 ? +1 : -1);
        }
      }
      io.MouseWheel = 0.0f;
      io.MouseWheelH = 0.0f;
    }
    if (child_focused && !io.WantTextInput && !any_popup && !io.KeyAlt &&
        !io.KeyCtrl && !io.KeySuper) {
      if (ImGui::IsKeyPressed(ImGuiKey_Equal, false) ||
          ImGui::IsKeyPressed(ImGuiKey_KeypadAdd, false)) {
        step_sheet_zoom(+1);
      } else if (ImGui::IsKeyPressed(ImGuiKey_Minus, false) ||
                 ImGui::IsKeyPressed(ImGuiKey_KeypadSubtract, false)) {
        step_sheet_zoom(-1);
      } else if (ImGui::IsKeyPressed(ImGuiKey_0, false) ||
                 ImGui::IsKeyPressed(ImGuiKey_Keypad0, false)) {
        if (io.KeyShift) {
          apply_fit();
        } else {
          canvas->SetGlobalScale(2.0f);
        }
      }
    }
    canvas->SetGridEnabled(focused_sheet_grid_);
    canvas->Begin(avail);
    canvas->DrawBitmap(bmp, 0, 0, canvas->global_scale());
    canvas->End();
  }
  ImGui::EndChild();
}

}  // namespace editor
}  // namespace yaze
