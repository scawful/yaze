#include "app/editor/session_types.h"

#include <unordered_set>

#include "app/editor/system/workspace/editor_registry.h"
#include "app/gfx/util/palette_manager.h"
#include "core/gfx_sheet_policy_adapter.h"
#include "core/gfx_sheet_source.h"
#include "util/macro.h"

namespace yaze::editor {
namespace {

absl::StatusOr<zelda3::LoadOptions> PrepareAssetReload(
    const RomSession& session, AssetLoadMode mode) {
  zelda3::LoadOptions options;
  ASSIGN_OR_RETURN(options.overworld_palette_layout,
                   session.ResolveOverworldPaletteLayout());
  RETURN_IF_ERROR(
      session.CheckPaletteBoundAssetReload(*options.overworld_palette_layout));
  const bool project_graphics =
      session.project_context &&
      (session.project_context->hack_manifest.graphics_sheet_layout()
           .pointer_layout ||
       core::GfxSheetSource::Selected(*session.project_context));
  // Preserve lazy mode's additional project-pointer validation for palette-only
  // extensions. Full mode historically resolves graphics only when declared.
  const bool resolve_graphics =
      project_graphics ||
      (mode == AssetLoadMode::kLazy &&
       options.overworld_palette_layout->has_any_extension());
  if (resolve_graphics) {
    if (session.editors.HasPendingGraphicsChanges() ||
        session.HasPendingGfxGroupChanges() ||
        gfx::PaletteManager::Get().HasUnsavedChanges(&session.game_data)) {
      return absl::FailedPreconditionError(
          "Explicit graphics layout reload refused while model edits are "
          "pending");
    }
    // Palette extensions are resolved from project_context, so they also have
    // a bound project here. Keep that requirement explicit at this boundary.
    if (!session.project_context) {
      return absl::FailedPreconditionError(
          "Explicit graphics layout reload requires its bound project "
          "declaration");
    }
    ASSIGN_OR_RETURN(
        options.gfx_sheet_layout,
        core::ResolveGfxSheetLayout(session.rom, *session.project_context));
    if (core::GfxSheetSource::Selected(*session.project_context)) {
      ASSIGN_OR_RETURN(options.gfx_sheet_source,
                       core::GfxSheetSource::Load(*session.project_context));
    }
    if (!options.gfx_sheet_layout->explicit_layout) {
      options.gfx_sheet_layout
          .reset();  // Retain legacy ROM decoding semantics.
    }
    options.expand_rom = false;
  } else if (session.game_data.gfx_sheet_source ||
             (session.game_data.gfx_sheet_layout &&
              session.game_data.gfx_sheet_layout->explicit_layout)) {
    return absl::FailedPreconditionError(
        "Explicit graphics layout reload requires its bound project "
        "declaration");
  }
  return options;
}

void PublishLoadedGameData(RomSession& session) {
  session.game_data_loaded = true;
  session.ReloadGraphicsDisplay();
  session.editors.SetGameData(&session.game_data);
  gfx::PaletteManager::Get().Initialize(&session.game_data);
}

}  // namespace

void RomSession::ResetAssetState() {
  ResetGraphicsDisplay();
  game_data_loaded = false;
  editor_initialized.fill(false);
  editor_assets_loaded.fill(false);
}

absl::Status RomSession::ReloadEditorAssets(
    AssetLoadMode mode, const std::vector<EditorType>& preload_types,
    const std::function<void(const char*)>& on_progress) {
  ASSIGN_OR_RETURN(const auto options, PrepareAssetReload(*this, mode));
  const bool staged_graphics =
      options.overworld_palette_layout->has_any_extension() ||
      options.gfx_sheet_source.has_value() ||
      (options.gfx_sheet_layout && options.gfx_sheet_layout->explicit_layout);
  if (staged_graphics) {
    // Failed explicit decoding must precede display retirement, palette release,
    // editor initialization and reset. LoadGameData stages these bound layouts.
    RETURN_IF_ERROR(zelda3::LoadGameData(rom, game_data, options));
  }
  ResetAssetState();

  if (mode == AssetLoadMode::kLazy) {
    if (staged_graphics) {
      gfx::PaletteManager::Get().ReleaseSession(&game_data);
      PublishLoadedGameData(*this);
    }
    return absl::OkStatus();
  }

  const std::unordered_set<EditorType> selected(preload_types.begin(),
                                                preload_types.end());
  // Preserve full startup's two passes: all selected editors initialize before
  // ordinary shared-data loading, then load in dependency order. Assembly's
  // Initialize is its complete startup operation; do not call Load here.
  constexpr EditorType kInitOrder[] = {
      EditorType::kOverworld, EditorType::kMessage, EditorType::kGraphics,
      EditorType::kScreen,    EditorType::kSprite,  EditorType::kPalette,
      EditorType::kAssembly,  EditorType::kMusic,   EditorType::kDungeon};
  for (const auto type : kInitOrder) {
    if (!selected.contains(type)) {
      continue;
    }
    if (auto* editor = editors.GetEditor(type)) {
      editor->Initialize();
      editor_initialized[EditorTypeIndex(type)] = true;
      if (type == EditorType::kAssembly) {
        editor_assets_loaded[EditorTypeIndex(type)] = true;
      }
    }
  }

  if (on_progress) {
    on_progress("Loading graphics sheets...");
  }
  gfx::PaletteManager::Get().ReleaseSession(&game_data);
  if (!staged_graphics) {
    RETURN_IF_ERROR(zelda3::LoadGameData(rom, game_data, options));
  }
  PublishLoadedGameData(*this);

  struct LoadStep {
    EditorType type;
    const char* progress_message;
  };
  constexpr LoadStep kLoadOrder[] = {
      {EditorType::kOverworld, "Loading overworld..."},
      {EditorType::kDungeon, "Loading dungeons..."},
      {EditorType::kScreen, "Loading screen editor..."},
      {EditorType::kGraphics, "Loading graphics editor..."},
      {EditorType::kSprite, "Loading sprites..."},
      {EditorType::kMessage, "Loading messages..."},
      {EditorType::kMusic, "Loading music..."},
      {EditorType::kPalette, "Loading palettes..."},
  };
  for (const auto& step : kLoadOrder) {
    if (!selected.contains(step.type)) {
      continue;
    }
    if (on_progress) {
      on_progress(step.progress_message);
    }
    if (auto* editor = editors.GetEditor(step.type)) {
      RETURN_IF_ERROR(editor->Load());
      editor_assets_loaded[EditorTypeIndex(step.type)] = true;
    }
  }
  return absl::OkStatus();
}

absl::StatusOr<bool> RomSession::EnsureEditorAssetsLoaded(
    EditorType type, const std::function<absl::Status()>& ensure_game_data) {
  if (type == EditorType::kUnknown) {
    return false;
  }
  const bool rom_loaded = rom.is_loaded();
  if (!rom_loaded && !EditorRegistry::UpdateAllowedWithoutLoadedRom(type)) {
    return false;
  }

  const size_t index = EditorTypeIndex(type);
  if (index >= editor_initialized.size()) {
    return absl::InvalidArgumentError("Invalid editor type");
  }
  if (!rom_loaded && EditorRegistry::InitializationRequiresGameData(type)) {
    return false;
  }

  // Message initialization consumes shared data. Other editors register their
  // UI first and only need shared data before Load(). Keep that order intact.
  if (EditorRegistry::InitializationRequiresGameData(type)) {
    const auto status = ensure_game_data();
    if (!status.ok()) {
      return status;
    }
  }

  bool advanced = false;
  if (!editor_initialized[index]) {
    if (auto* editor = editors.GetEditor(type)) {
      editor->Initialize();
    }
    editor_initialized[index] = true;
    advanced = true;
  }
  if (!rom_loaded) {
    return advanced;
  }

  if (EditorRegistry::RequiresGameData(type)) {
    const auto status = ensure_game_data();
    if (!status.ok()) {
      return status;
    }
  }
  if (!editor_assets_loaded[index]) {
    if (auto* editor = editors.GetEditor(type)) {
      const auto status = editor->Load();
      if (!status.ok()) {
        return status;
      }
    }
    editor_assets_loaded[index] = true;
    advanced = true;
  }
  return advanced;
}

}  // namespace yaze::editor
