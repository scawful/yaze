#include "app/editor/dungeon/door_color_proposal.h"
#include "app/editor/dungeon/dungeon_editor_v2.h"
#include "app/editor/dungeon/ui/window/dungeon_wall_kit_studio_panel.h"
#include "app/editor/editor_manager_internal.h"
#include "app/editor/session_types.h"

namespace yaze::editor {

using namespace editor_manager_internal;

absl::Status EditorManager::LoadAssetsForMode(uint64_t loading_handle) {
  switch (asset_load_mode_) {
    case AssetLoadMode::kLazy:
      return LoadAssetsLazy(loading_handle);
    case AssetLoadMode::kFull:
    case AssetLoadMode::kAuto:
    default:
      return LoadAssets(loading_handle);
  }
}

void EditorManager::ResetAssetState(RomSession* session) {
  if (!session) {
    return;
  }
  session->ResetGraphicsDisplay();
  session->game_data_loaded = false;
  session->editor_initialized.fill(false);
  session->editor_assets_loaded.fill(false);
}

void EditorManager::MarkEditorInitialized(RomSession* session,
                                          EditorType type) {
  if (!session) {
    return;
  }
  const size_t index = EditorTypeIndex(type);
  if (index < session->editor_initialized.size()) {
    session->editor_initialized[index] = true;
  }
}

void EditorManager::MarkEditorLoaded(RomSession* session, EditorType type) {
  if (!session) {
    return;
  }
  const size_t index = EditorTypeIndex(type);
  if (index < session->editor_assets_loaded.size()) {
    session->editor_assets_loaded[index] = true;
  }
}

void EditorManager::RestoreEditorLayoutAfterAssets(RomSession* session,
                                                   EditorType type) {
  if (!session || !layout_manager_) {
    return;
  }

  const size_t index = EditorTypeIndex(type);
  if (!EditorRegistry::IsPanelBasedEditor(type) ||
      index >= session->editor_initialized.size() ||
      !session->editor_initialized[index] ||
      window_manager_.GetActiveSessionId() != session->session_id()) {
    return;
  }

  const std::string category = EditorRegistry::GetEditorCategory(type);
  const bool keep_proposal_modular_layout =
      type == EditorType::kDungeon &&
      window_manager_.IsWindowOpen(session->session_id(),
                                   "proposal.workbench") &&
      !window_manager_.IsWindowOpen(session->session_id(), "dungeon.workbench");
  // Session switching can happen before a lazily loaded editor registers its
  // panels. Repeat the persisted visibility pass once those descriptors exist.
  const auto visibility_it =
      user_settings_.prefs().panel_visibility_state.find(category);
  if (visibility_it != user_settings_.prefs().panel_visibility_state.end()) {
    window_manager_.RestoreVisibilityState(session->session_id(),
                                           visibility_it->second);
    if (keep_proposal_modular_layout) {
      window_manager_.CloseWindow(session->session_id(), "dungeon.workbench");
    }
  }

  // Only the active category owns the shared dock tree. A cross-category
  // activation will refresh its layout immediately after the category switch.
  if (window_manager_.GetActiveCategory() == category &&
      layout_manager_->IsLayoutInitialized(type)) {
    editor_activator_.InitializeEditorLayout(type);
  }
}

void EditorManager::RestoreActiveEditorLayoutAfterAssets(RomSession* session) {
  const EditorType type = EditorRegistry::GetEditorTypeFromCategory(
      window_manager_.GetActiveCategory());
  RestoreEditorLayoutAfterAssets(session, type);
}

bool EditorManager::EditorRequiresGameData(EditorType type) const {
  switch (type) {
    case EditorType::kOverworld:
    case EditorType::kDungeon:
    case EditorType::kGraphics:
    case EditorType::kPalette:
    case EditorType::kScreen:
    case EditorType::kSprite:
    case EditorType::kMessage:
      return true;
    default:
      return false;
  }
}

bool EditorManager::EditorInitRequiresGameData(EditorType type) const {
  return type == EditorType::kMessage;
}

std::vector<EditorType> EditorManager::CollectEditorsToPreload(
    EditorSet* editor_set) const {
  std::unordered_set<EditorType> types;

  auto add_type = [&types](EditorType type) {
    switch (type) {
      case EditorType::kUnknown:
      case EditorType::kEmulator:
      case EditorType::kSettings:
      case EditorType::kAgent:
        return;
      default:
        types.insert(type);
        return;
    }
  };

  auto add_category = [&](const std::string& category) {
    if (category.empty() ||
        category == WorkspaceWindowManager::kDashboardCategory) {
      return;
    }
    add_type(EditorRegistry::GetEditorTypeFromCategory(category));
  };

  const size_t session_id = GetCurrentSessionId();
  bool used_startup_hints = false;

  if (!startup_editor_hint_.empty()) {
    if (auto startup_type = ParseEditorTypeFromString(startup_editor_hint_)) {
      add_type(*startup_type);
      used_startup_hints = true;
    }
  }

  for (const auto& panel_name : startup_panel_hints_) {
    if (panel_name.empty()) {
      continue;
    }

    if (const auto* descriptor =
            window_manager_.GetWindowDescriptor(session_id, panel_name)) {
      add_category(descriptor->category);
      used_startup_hints = true;
      continue;
    }

    const std::string lower_name = absl::AsciiStrToLower(panel_name);
    for (const auto& [prefixed_id, descriptor] :
         window_manager_.GetAllWindowDescriptors()) {
      const std::string base_id = StripSessionPrefix(prefixed_id);
      const std::string card_lower = absl::AsciiStrToLower(base_id);
      const std::string display_lower =
          absl::AsciiStrToLower(descriptor.display_name);
      if (card_lower == lower_name || display_lower == lower_name) {
        add_category(descriptor.category);
        used_startup_hints = true;
        break;
      }
    }
  }

  if (used_startup_hints) {
    return std::vector<EditorType>(types.begin(), types.end());
  }

  if (dashboard_mode_override_ == StartupVisibility::kShow) {
    return {};
  }

  if (editor_set) {
    for (auto* editor : editor_set->active_editors_) {
      if (editor != nullptr && *editor->active()) {
        add_type(editor->type());
      }
    }
  }

  if (current_editor_ != nullptr) {
    add_type(current_editor_->type());
  }

  add_category(window_manager_.GetActiveCategory());

  for (const auto& window_id :
       window_manager_.GetVisibleWindowIds(session_id)) {
    if (const auto* descriptor =
            window_manager_.GetWindowDescriptor(session_id, window_id)) {
      add_category(descriptor->category);
    }
  }

  return std::vector<EditorType>(types.begin(), types.end());
}

Editor* EditorManager::GetEditorByType(EditorType type,
                                       EditorSet* editor_set) const {
  return editor_set ? editor_set->GetEditor(type) : nullptr;
}

Editor* EditorManager::ResolveEditorForCategory(const std::string& category) {
  if (category.empty() ||
      category == WorkspaceWindowManager::kDashboardCategory) {
    return nullptr;
  }

  auto* editor_set = GetCurrentEditorSet();
  if (!editor_set) {
    return nullptr;
  }

  EditorType type = EditorRegistry::GetEditorTypeFromCategory(category);
  switch (type) {
    case EditorType::kAgent:
      return nullptr;
    case EditorType::kEmulator:
    case EditorType::kSettings:
    case EditorType::kUnknown:
      return nullptr;
    default:
      return GetEditorByType(type, editor_set);
  }
}

EditorContextSnapshot EditorManager::GetEditorContextSnapshot(
    const std::string& category) {
  EditorContextSnapshot snapshot;
  snapshot.category = category;
  Editor* editor = ResolveEditorForCategory(category);
  if (editor == nullptr) {
    return snapshot;
  }

  snapshot = editor->BuildContextSnapshot();
  if (snapshot.category.empty()) {
    snapshot.category = category;
  }
  if (snapshot.semantic_owner.empty()) {
    snapshot.semantic_owner = snapshot.category;
  }

  const EditorExperimentPolicy policy =
      EditorRegistry::GetExperimentPolicy(editor->type());
  snapshot.experiment.experimental = policy.experimental;
  snapshot.experiment.acknowledged =
      !policy.experimental || user_settings_.prefs().show_experimental_editors;
  switch (policy.disabled_save_posture) {
    case ExperimentalSavePosture::kDefensiveBackup:
      snapshot.experiment.save_posture = "Defensive backup";
      break;
    case ExperimentalSavePosture::kReadOnly:
      snapshot.experiment.save_posture = "Guarded / read-only";
      break;
    case ExperimentalSavePosture::kNormal:
    default:
      snapshot.experiment.save_posture = "Normal";
      break;
  }
  if (EditorRegistry::ShouldWarnAboutExperimentalEditor(
          editor->type(), user_settings_.prefs().show_experimental_editors)) {
    snapshot.diagnostics.push_back({
        .id = "experimental_editor",
        .severity = EditorContextDiagnosticSeverity::kWarning,
        .message = absl::StrFormat("%s is experimental; save posture: %s",
                                   snapshot.category,
                                   snapshot.experiment.save_posture),
    });
  }
  return snapshot;
}

void EditorManager::SyncEditorContextForCategory(const std::string& category) {
  if (Editor* resolved = ResolveEditorForCategory(category)) {
    SetCurrentEditor(resolved);
  } else if (!category.empty() &&
             category != WorkspaceWindowManager::kDashboardCategory) {
    LOG_DEBUG("EditorManager", "No editor context available for category '%s'",
              category.c_str());
  }
}

absl::Status EditorManager::InitializeEditorForType(EditorType type,
                                                    EditorSet* editor_set,
                                                    Rom* rom) {
  if (!editor_set) {
    return absl::FailedPreconditionError("No editor set available");
  }

  auto* editor = GetEditorByType(type, editor_set);
  if (!editor) {
    return absl::OkStatus();
  }
  editor->Initialize();
  return absl::OkStatus();
}

absl::Status EditorManager::EnsureGameDataLoaded() {
  auto* session = session_coordinator_
                      ? session_coordinator_->GetActiveRomSession()
                      : nullptr;
  if (!session) {
    return absl::FailedPreconditionError("No active session");
  }
  if (session->game_data_loaded) {
    return absl::OkStatus();
  }
  if (!session->rom.is_loaded()) {
    return absl::FailedPreconditionError("ROM not loaded");
  }

  zelda3::LoadOptions graphics_options;
  graphics_options.project_direct_c9_row = session->ProjectUsesDirectC9Row();
  graphics_options.expand_rom =
      false;  // Opening an editor must preserve ROM size.
  ASSIGN_OR_RETURN(graphics_options.overworld_palette_layout,
                   session->ResolveOverworldPaletteLayout());
  if (session->project_context &&
      (session->project_context->hack_manifest.graphics_sheet_layout()
           .pointer_layout ||
       core::GfxSheetSource::Selected(*session->project_context))) {
    auto gfx_sheet_layout =
        core::ResolveGfxSheetLayout(session->rom, *session->project_context);
    if (!gfx_sheet_layout.ok()) {
      if (IsRomIdentityMismatch()) {
        // Default stays refuse; name where the user can adopt the new hash.
        return absl::Status(
            gfx_sheet_layout.status().code(),
            absl::StrFormat(
                "%s. To accept this ROM, use Adopt Current ROM Hash in ROM "
                "Information, or Use Current ROM Hash in Settings > Project "
                "> ROM Identity.",
                gfx_sheet_layout.status().message()));
      }
      return gfx_sheet_layout.status();
    }
    graphics_options.gfx_sheet_layout = *std::move(gfx_sheet_layout);
    if (core::GfxSheetSource::Selected(*session->project_context)) {
      ASSIGN_OR_RETURN(graphics_options.gfx_sheet_source,
                       core::GfxSheetSource::Load(*session->project_context));
    }
    if (!graphics_options.gfx_sheet_layout->explicit_layout)
      graphics_options.gfx_sheet_layout
          .reset();  // Keep legacy ROM decoding semantics.
  }
  RETURN_IF_ERROR(
      zelda3::LoadGameData(session->rom, session->game_data, graphics_options));
  session->ReloadGraphicsDisplay();

  auto* game_data = &session->game_data;
  auto* editor_set = &session->editors;
  editor_set->SetGameData(game_data);
  gfx::PaletteManager::Get().Initialize(game_data);

  ContentRegistry::Context::SetGameData(game_data);
  session->game_data_loaded = true;

  return absl::OkStatus();
}

absl::Status EditorManager::EnsureEditorAssetsLoaded(EditorType type) {
  if (type == EditorType::kUnknown) {
    return absl::OkStatus();
  }

  auto* session = session_coordinator_
                      ? session_coordinator_->GetActiveRomSession()
                      : nullptr;
  if (!session) {
    return absl::OkStatus();
  }

  if (!session->rom.is_loaded()) {
    if (!EditorRegistry::UpdateAllowedWithoutLoadedRom(type)) {
      return absl::OkStatus();
    }
    const size_t index = EditorTypeIndex(type);
    if (index >= session->editor_initialized.size()) {
      return absl::InvalidArgumentError("Invalid editor type");
    }
    if (EditorInitRequiresGameData(type)) {
      return absl::OkStatus();
    }
    bool initialized_now = false;
    if (!session->editor_initialized[index]) {
      RETURN_IF_ERROR(
          InitializeEditorForType(type, &session->editors, &session->rom));
      MarkEditorInitialized(session, type);
      initialized_now = true;
    }
    if (initialized_now) {
      RestoreEditorLayoutAfterAssets(session, type);
    }
    return absl::OkStatus();
  }

  const size_t index = EditorTypeIndex(type);
  if (index >= session->editor_initialized.size()) {
    return absl::InvalidArgumentError("Invalid editor type");
  }

  if (EditorInitRequiresGameData(type)) {
    RETURN_IF_ERROR(EnsureGameDataLoaded());
  }

  bool initialized_now = false;
  if (!session->editor_initialized[index]) {
    RETURN_IF_ERROR(
        InitializeEditorForType(type, &session->editors, &session->rom));
    MarkEditorInitialized(session, type);
    initialized_now = true;
  }

  if (EditorRequiresGameData(type)) {
    RETURN_IF_ERROR(EnsureGameDataLoaded());
  }

  bool loaded_now = false;
  if (!session->editor_assets_loaded[index]) {
    auto* editor = GetEditorByType(type, &session->editors);
    if (editor) {
      RETURN_IF_ERROR(editor->Load());
    }
    MarkEditorLoaded(session, type);
    loaded_now = true;
  }

  if (loaded_now) {
    ApplyPendingSessionRestoreViewport(session, type);
  }

  if (initialized_now || loaded_now) {
    RestoreEditorLayoutAfterAssets(session, type);
  }

  return absl::OkStatus();
}

void EditorManager::RefreshHackWorkflowBackend() {
  hack_workflow_backend_ =
      workflow::CreateHackWorkflowBackendForProject(&current_project_);
  ContentRegistry::Context::SetHackWorkflowBackend(
      hack_workflow_backend_.get());
}

/**
 * @brief Load a ROM file into a new or existing session
 *
 * DELEGATION:
 * - File dialog: util::FileDialogWrapper
 * - ROM loading: RomFileManager::LoadRom()
 * - Session management: EditorManager (searches for empty session or creates
 * new)
 * - Dependency injection: ConfigureEditorDependencies()
 * - Asset loading: LoadAssetsForMode() (calls Initialize/Load based on mode)
 * - UI updates: UICoordinator (hides welcome, shows editor selection)
 *
 * FLOW:
 * 1. Show file dialog and get filename
 * 2. Check for duplicate sessions (prevent opening same ROM twice)
 * 3. Load ROM via RomFileManager into temp_rom
 * 4. Find empty session or create new session
 * 5. Move ROM into session and set current pointers
 * 6. Configure editor dependencies for the session
 * 7. Load editor assets (full or lazy mode)
 * 8. Update UI state and recent files
 */
absl::Status EditorManager::LoadRom() {
  if (!MaybeGuardPendingSessionAction(
          {PendingUnsavedSessionAction::Type::kOpenRomDialog,
           GetCurrentSessionId()})) {
    return absl::OkStatus();
  }

  return LoadRomInternal();
}

absl::Status EditorManager::LoadAssets(uint64_t passed_handle) {
  auto* current_rom = GetCurrentRom();
  auto* current_editor_set = GetCurrentEditorSet();
  if (!current_rom || !current_editor_set) {
    return absl::FailedPreconditionError("No ROM or editor set loaded");
  }

  auto* current_session = session_coordinator_->GetActiveRomSession();
  if (!current_session) {
    return absl::FailedPreconditionError("No active ROM session");
  }
  zelda3::LoadOptions graphics_options;
  graphics_options.project_direct_c9_row =
      current_session->ProjectUsesDirectC9Row();
  graphics_options.expand_rom =
      false;  // Opening an editor must preserve ROM size.
  ASSIGN_OR_RETURN(graphics_options.overworld_palette_layout,
                   current_session->ResolveOverworldPaletteLayout());
  RETURN_IF_ERROR(current_session->CheckPaletteBoundAssetReload(
      *graphics_options.overworld_palette_layout));
  if (current_session->project_context &&
      (current_session->project_context->hack_manifest.graphics_sheet_layout()
           .pointer_layout ||
       core::GfxSheetSource::Selected(*current_session->project_context))) {
    if (current_session->editors.HasPendingGraphicsChanges() ||
        current_session->HasPendingGfxGroupChanges() ||
        gfx::PaletteManager::Get().HasUnsavedChanges(
            &current_session->game_data)) {
      return absl::FailedPreconditionError(
          "Explicit graphics layout reload refused while model edits are "
          "pending");
    }
    ASSIGN_OR_RETURN(
        graphics_options.gfx_sheet_layout,
        core::ResolveGfxSheetLayout(current_session->rom,
                                    *current_session->project_context));
    if (core::GfxSheetSource::Selected(*current_session->project_context)) {
      ASSIGN_OR_RETURN(
          graphics_options.gfx_sheet_source,
          core::GfxSheetSource::Load(*current_session->project_context));
    }
    if (!graphics_options.gfx_sheet_layout->explicit_layout)
      graphics_options.gfx_sheet_layout
          .reset();  // Keep legacy ROM decoding semantics.
  } else if ((current_session->game_data.gfx_sheet_source ||
              (current_session->game_data.gfx_sheet_layout &&
               current_session->game_data.gfx_sheet_layout->explicit_layout))) {
    return absl::FailedPreconditionError(
        "Explicit graphics layout reload requires its bound project "
        "declaration");
  }
  const bool explicit_graphics_load =
      graphics_options.overworld_palette_layout->has_any_extension() ||
      graphics_options.gfx_sheet_source.has_value() ||
      (graphics_options.gfx_sheet_layout &&
       graphics_options.gfx_sheet_layout->explicit_layout);
  if (explicit_graphics_load) {
    // LoadGameData stages explicit layouts. A stream failure must precede
    // display retirement, palette release and editor initialization/reset.
    RETURN_IF_ERROR(zelda3::LoadGameData(
        *current_rom, current_session->game_data, graphics_options));
  }
  ResetAssetState(current_session);

  auto start_time = std::chrono::steady_clock::now();

#ifdef __EMSCRIPTEN__
  // Use passed handle if provided, otherwise create new one
  auto loading_handle =
      passed_handle != 0
          ? static_cast<app::platform::WasmLoadingManager::LoadingHandle>(
                passed_handle)
          : app::platform::WasmLoadingManager::BeginLoading(
                "Loading Editor Assets");

  // Progress starts at 10% (ROM already loaded), goes to 100%
  constexpr float kStartProgress = 0.10f;
  constexpr float kEndProgress = 1.0f;
  constexpr int kTotalSteps = 11;  // Graphics + 8 editors + profiler + finish
  int current_step = 0;
  auto update_progress = [&](const std::string& message) {
    current_step++;
    float progress =
        kStartProgress + (kEndProgress - kStartProgress) *
                             (static_cast<float>(current_step) / kTotalSteps);
    app::platform::WasmLoadingManager::UpdateProgress(loading_handle, progress);
    app::platform::WasmLoadingManager::UpdateMessage(loading_handle, message);
  };
  // RAII guard to ensure loading indicator is closed even on early return
  auto cleanup_loading = [&]() {
    app::platform::WasmLoadingManager::EndLoading(loading_handle);
  };
  struct LoadingGuard {
    std::function<void()> cleanup;
    bool dismissed = false;
    ~LoadingGuard() {
      if (!dismissed)
        cleanup();
    }
    void dismiss() { dismissed = true; }
  } loading_guard{cleanup_loading};
#else
  (void)passed_handle;  // Unused on non-WASM
#endif

  // Set renderer for emulator (lazy initialization happens in Run())
  if (renderer_) {
    emulator_.set_renderer(renderer_);
  }

  const auto preload_editor_list = CollectEditorsToPreload(current_editor_set);
  const std::unordered_set<EditorType> preload_types(
      preload_editor_list.begin(), preload_editor_list.end());

  // Initialize only the editors needed for the current startup surface. This
  // registers their windows and sets up editor-specific resources before Load().
  struct InitStep {
    EditorType type;
    bool mark_loaded;
  };
  const InitStep init_steps[] = {
      {EditorType::kOverworld, false}, {EditorType::kMessage, false},
      {EditorType::kGraphics, false},  {EditorType::kScreen, false},
      {EditorType::kSprite, false},    {EditorType::kPalette, false},
      {EditorType::kAssembly, true},   {EditorType::kMusic, false},
      {EditorType::kDungeon, false},
  };
  for (const auto& step : init_steps) {
    if (!preload_types.contains(step.type)) {
      continue;
    }
    if (auto* editor = current_editor_set->GetEditor(step.type)) {
      editor->Initialize();
      MarkEditorInitialized(current_session, step.type);
      if (step.mark_loaded) {
        MarkEditorLoaded(current_session, step.type);
      }
    }
  }

#ifdef __EMSCRIPTEN__
  update_progress("Loading graphics sheets...");
#endif
  // Load all Zelda3-specific data (metadata, palettes, gfx groups, graphics)
  gfx::PaletteManager::Get().ReleaseSession(&current_session->game_data);
  if (!explicit_graphics_load) {
    RETURN_IF_ERROR(zelda3::LoadGameData(
        *current_rom, current_session->game_data, graphics_options));
  }
  current_session->game_data_loaded = true;

  current_session->ReloadGraphicsDisplay();

  // Propagate GameData to editors that already exist; future editors inherit it
  // on first construction via EditorSet.
  auto* game_data = &current_session->game_data;
  current_editor_set->SetGameData(game_data);
  gfx::PaletteManager::Get().Initialize(game_data);

  struct LoadStep {
    EditorType type;
    const char* progress_message;
  };
  const LoadStep load_steps[] = {
      {EditorType::kOverworld, "Loading overworld..."},
      {EditorType::kDungeon, "Loading dungeons..."},
      {EditorType::kScreen, "Loading screen editor..."},
      {EditorType::kGraphics, "Loading graphics editor..."},
      {EditorType::kSprite, "Loading sprites..."},
      {EditorType::kMessage, "Loading messages..."},
      {EditorType::kMusic, "Loading music..."},
      {EditorType::kPalette, "Loading palettes..."},
  };
  for (const auto& step : load_steps) {
    if (!preload_types.contains(step.type)) {
      continue;
    }
#ifdef __EMSCRIPTEN__
    update_progress(step.progress_message);
#endif
    if (auto* editor = current_editor_set->GetEditor(step.type)) {
      RETURN_IF_ERROR(editor->Load());
      MarkEditorLoaded(current_session, step.type);
    }
  }

#ifdef __EMSCRIPTEN__
  update_progress("Finishing up...");
#endif

  // Set up RightDrawerManager with session's settings editor
  if (right_drawer_manager_) {
    auto* settings = current_editor_set->GetSettingsPanel();
    right_drawer_manager_->SetSettingsPanel(settings);
  }

  // Apply user preferences to status bar
  status_bar_.SetEnabled(user_settings_.prefs().show_status_bar);

  RestoreActiveEditorLayoutAfterAssets(current_session);

  gfx::PerformanceProfiler::Get().PrintSummary();

#ifdef __EMSCRIPTEN__
  // Dismiss the guard and manually close - we completed successfully
  loading_guard.dismiss();
  app::platform::WasmLoadingManager::EndLoading(loading_handle);
#endif

  auto end_time = std::chrono::steady_clock::now();
  auto duration = std::chrono::duration_cast<std::chrono::milliseconds>(
      end_time - start_time);
  LOG_DEBUG("EditorManager", "ROM assets loaded in %lld ms", duration.count());

  return absl::OkStatus();
}

absl::Status EditorManager::LoadAssetsLazy(uint64_t passed_handle) {
  auto* current_rom = GetCurrentRom();
  auto* current_editor_set = GetCurrentEditorSet();
  if (!current_rom || !current_editor_set) {
    return absl::FailedPreconditionError("No ROM or editor set loaded");
  }

  auto* current_session = session_coordinator_->GetActiveRomSession();
  if (!current_session) {
    return absl::FailedPreconditionError("No active ROM session");
  }
  zelda3::LoadOptions graphics_options;
  graphics_options.project_direct_c9_row =
      current_session->ProjectUsesDirectC9Row();
  graphics_options.expand_rom =
      false;  // Opening an editor must preserve ROM size.
  ASSIGN_OR_RETURN(graphics_options.overworld_palette_layout,
                   current_session->ResolveOverworldPaletteLayout());
  RETURN_IF_ERROR(current_session->CheckPaletteBoundAssetReload(
      *graphics_options.overworld_palette_layout));
  bool explicit_graphics_loaded = false;
  if (graphics_options.overworld_palette_layout->has_any_extension() ||
      (current_session->project_context &&
       (current_session->project_context->hack_manifest.graphics_sheet_layout()
            .pointer_layout ||
        core::GfxSheetSource::Selected(*current_session->project_context)))) {
    if (current_session->editors.HasPendingGraphicsChanges() ||
        current_session->HasPendingGfxGroupChanges() ||
        gfx::PaletteManager::Get().HasUnsavedChanges(
            &current_session->game_data)) {
      return absl::FailedPreconditionError(
          "Explicit graphics layout reload refused while model edits are "
          "pending");
    }
    ASSIGN_OR_RETURN(
        graphics_options.gfx_sheet_layout,
        core::ResolveGfxSheetLayout(current_session->rom,
                                    *current_session->project_context));
    if (core::GfxSheetSource::Selected(*current_session->project_context)) {
      ASSIGN_OR_RETURN(
          graphics_options.gfx_sheet_source,
          core::GfxSheetSource::Load(*current_session->project_context));
    }
    if (!graphics_options.gfx_sheet_layout->explicit_layout)
      graphics_options.gfx_sheet_layout
          .reset();  // Keep legacy ROM decoding semantics.
    RETURN_IF_ERROR(zelda3::LoadGameData(
        *current_rom, current_session->game_data, graphics_options));
    explicit_graphics_loaded = true;
  } else if ((current_session->game_data.gfx_sheet_source ||
              (current_session->game_data.gfx_sheet_layout &&
               current_session->game_data.gfx_sheet_layout->explicit_layout))) {
    return absl::FailedPreconditionError(
        "Explicit graphics layout reload requires its bound project "
        "declaration");
  }
  ResetAssetState(current_session);
  if (explicit_graphics_loaded) {
    gfx::PaletteManager::Get().ReleaseSession(&current_session->game_data);
    current_session->game_data_loaded = true;
    current_session->ReloadGraphicsDisplay();
    current_editor_set->SetGameData(&current_session->game_data);
    gfx::PaletteManager::Get().Initialize(&current_session->game_data);
    ContentRegistry::Context::SetGameData(&current_session->game_data);
  }

#ifdef __EMSCRIPTEN__
  // Use passed handle if provided, otherwise create new one
  auto loading_handle =
      passed_handle != 0
          ? static_cast<app::platform::WasmLoadingManager::LoadingHandle>(
                passed_handle)
          : app::platform::WasmLoadingManager::BeginLoading(
                "Loading ROM (lazy assets)");
  auto cleanup_loading = [&]() {
    app::platform::WasmLoadingManager::EndLoading(loading_handle);
  };
  struct LoadingGuard {
    std::function<void()> cleanup;
    bool dismissed = false;
    ~LoadingGuard() {
      if (!dismissed) {
        cleanup();
      }
    }
    void dismiss() { dismissed = true; }
  } loading_guard{cleanup_loading};
#else
  (void)passed_handle;  // Unused on non-WASM
#endif

  // Set renderer for emulator (lazy initialization happens in Run())
  if (renderer_) {
    emulator_.set_renderer(renderer_);
  }

  // Wire settings panel to right panel manager for the current session.
  if (right_drawer_manager_) {
    auto* settings = current_editor_set->GetSettingsPanel();
    right_drawer_manager_->SetSettingsPanel(settings);
  }

  // Apply user preferences to status bar
  status_bar_.SetEnabled(user_settings_.prefs().show_status_bar);

#ifdef __EMSCRIPTEN__
  loading_guard.dismiss();
  app::platform::WasmLoadingManager::EndLoading(loading_handle);
#endif

  LOG_INFO("EditorManager", "Lazy asset mode: editor assets deferred");
  return absl::OkStatus();
}

/**
 * @brief Save the current ROM file
 *
 * DELEGATION:
 * - Editor data saving: Each editor's Save() method (overworld, dungeon, etc.)
 * - ROM file writing: RomFileManager::SaveRom()
 *
 * RESPONSIBILITIES STILL IN EDITORMANAGER:
 * - Coordinating editor saves (dungeon maps, overworld maps, graphics sheets)
 * - Checking feature flags to determine what to save
 * - Accessing current session's editors
 *
 * This stays in EditorManager because it requires knowledge of all editors
 * and the order in which they must be saved to maintain ROM integrity.
 */
absl::Status EditorManager::CheckRomWritePolicy(
    const std::optional<std::string>& target_filename) {
  return rom_lifecycle_.CheckRomWritePolicy(GetCurrentRom(), target_filename);
}

absl::Status EditorManager::CheckOracleRomSafetyPreSave(Rom* rom) {
  return rom_lifecycle_.CheckOracleRomSafetyPreSave(rom);
}

bool EditorManager::HasPendingRomSaveConfirmation() const {
  return rom_lifecycle_.HasPendingRomSaveConfirmation();
}

bool EditorManager::PendingRomSaveMatchesActiveSession() const {
  if (!session_coordinator_) {
    return false;
  }
  return rom_lifecycle_.PendingRomSaveMatchesSession(GetCurrentSessionIndex(),
                                                     GetCurrentRom());
}

void EditorManager::CancelPendingRomSave(bool hide_popups) {
  rom_lifecycle_.CancelPendingRomSaveRequest();

  if (!hide_popups || !popup_manager_) {
    return;
  }
  for (const char* popup :
       {PopupID::kRomWriteConfirm, PopupID::kDungeonPotItemSaveConfirm,
        PopupID::kWriteConflictWarning, PopupID::kSaveAs}) {
    if (popup_manager_->IsVisible(popup)) {
      popup_manager_->Hide(popup);
    }
  }
}

absl::Status EditorManager::StartPendingRomSave(
    const std::optional<std::string>& save_as_filename) {
  auto* rom = GetCurrentRom();
  if (!session_coordinator_ || !session_coordinator_->GetActiveRomSession() ||
      !rom) {
    return absl::FailedPreconditionError("No active ROM session");
  }

  rom_lifecycle_.StartPendingRomSave(save_as_filename, GetCurrentSessionIndex(),
                                     rom);
  return absl::OkStatus();
}

void EditorManager::FinishPendingRomSaveAttempt(const absl::Status& status) {
  // Toasts fade; keep each save outcome in yaze.log for later diagnosis.
  if (status.ok()) {
    LOG_INFO("EditorManager", "ROM save completed");
    if (external_rom_save_depth_ <= 1) {
      ConsumeExternalRomOverwriteApproval();
    }
  } else if (!absl::IsCancelled(status)) {
    LOG_ERROR("EditorManager", "ROM save failed: %s",
              std::string(status.message()).c_str());
  }
  rom_lifecycle_.FinishPendingRomSaveAttempt(status);
}

absl::Status EditorManager::SaveCurrentSession(bool allow_dialogs) {
  const std::filesystem::path descriptor(current_project_.filepath);
  if (!descriptor.empty() && descriptor.filename() == "project.yaze" &&
      SessionHasPendingUnsavedWork(GetCurrentSessionIndex())) {
    std::error_code error;
    const auto packet =
        descriptor.parent_path().parent_path() / "proposal.json";
    if (std::filesystem::exists(packet, error))
      return SaveProposalDraftImpl(/*export_feedback=*/true);
    if (error)
      return absl::FailedPreconditionError(error.message());
  }
  return SaveCurrentSessionImpl(allow_dialogs);
}

absl::Status EditorManager::SaveCurrentSessionImpl(bool allow_dialogs) {
  // An established ROM save owns its confirmation and one-shot exemptions.
  if (rom_lifecycle_.HasPendingRomSave()) {
    if (!allow_dialogs)
      return absl::FailedPreconditionError("A ROM save is already pending");
    return SaveRom();
  }
  ++external_rom_save_depth_;
  absl::Status status = SaveCurrentSessionBody(allow_dialogs);
  --external_rom_save_depth_;
  status = SettleSavedFile(status);
  if (status.ok() && external_rom_save_depth_ == 0) {
    ConsumeExternalRomOverwriteApproval();
  }
  return status;
}

absl::Status EditorManager::SaveCurrentSessionBody(bool allow_dialogs) {
  auto* session = session_coordinator_
                      ? session_coordinator_->GetActiveRomSession()
                      : nullptr;
  if (!session) {
    return absl::FailedPreconditionError("No active ROM session");
  }
  if (auto* message = static_cast<MessageEditor*>(
          GetCurrentEditorSet()->GetExistingEditor(EditorType::kMessage));
      message && message->HasUnpublishedMessageSourceChanges()) {
    return absl::FailedPreconditionError(
        "Expanded message source has unpublished edits; use Preview and "
        "Publish in the Message editor before saving");
  }
  CaptureActiveProjectEditingState();
  const bool saves_rom_or_build =
      !IsPlanningOnlyProjectSave(*session) ||
      SessionHasPendingRomWork(GetCurrentSessionIndex());
  if (saves_rom_or_build && !allow_dialogs) {
    // A non-interactive save must refuse, never raise a Save Anyway toast.
    RETURN_IF_ERROR(CheckOrPromptProjectSaveLease(/*allow_dialogs=*/false,
                                                  /*retry_action=*/{}));
  }
  if (allow_dialogs)
    RETURN_IF_ERROR(MoveOntoSavedFile(
        [this]() { return SaveCurrentSession(/*allow_dialogs=*/true); }));
  if (core::GfxSheetSource::Selected(current_project_)) {
    if (!SessionHasPendingUnsavedWork(GetCurrentSessionIndex())) {
      if (session->native_save_completion_pending)
        return CompletePendingProjectNativeSave();
      ASSIGN_OR_RETURN(const bool needs_initial_save,
                       rom_lifecycle_.NeedsInitialNativeProjectSave(
                           current_project_, NativeSaveEditingSourcePath()));
      if (!needs_initial_save)
        return absl::OkStatus();
    }
    RETURN_IF_ERROR(SaveProject(allow_dialogs, [this]() {
      return SaveCurrentSession(/*allow_dialogs=*/true);
    }));
    if (!allow_dialogs &&
        SessionHasPendingUnsavedWork(GetCurrentSessionIndex()))
      return absl::FailedPreconditionError(
          "Save left unsaved project or ROM work");
    return absl::OkStatus();
  }
  const size_t session_id = GetCurrentSessionId();
  const size_t session_index = GetCurrentSessionIndex();
  CaptureActiveProjectContext();
  ASSIGN_OR_RETURN(const auto binding,
                   rom_lifecycle_.CaptureProjectEditingSaveBinding(
                       session_id, SessionHasPendingRomWork(session_index),
                       current_project_));
  RETURN_IF_ERROR(rom_lifecycle_.SaveProjectWorkBeforeRomSave(
      binding, allow_dialogs, MakeActiveProjectEditingSaveCallbacks()));
  if (GetCurrentSessionId() != session_id) {
    return absl::FailedPreconditionError(
        "The active session changed while saving project work");
  }
  if (SessionHasPendingRomWork(GetCurrentSessionIndex())) {
    RETURN_IF_ERROR(
        SaveRomImpl(allow_dialogs, ExternalRomOverwriteSaveTarget::kSession));
  } else {
    RETURN_IF_ERROR(CompletePendingProjectNativeSave());
  }
  if (!allow_dialogs && SessionHasPendingUnsavedWork(session_index))
    return absl::FailedPreconditionError(
        "Save left unsaved project or ROM work");
  return absl::OkStatus();
}

absl::Status EditorManager::CompletePendingProjectNativeSave() {
  auto* session = session_coordinator_
                      ? session_coordinator_->GetActiveRomSession()
                      : nullptr;
  const auto* rom = GetCurrentRom();
  if (session == nullptr || !session->native_save_completion_pending ||
      rom_lifecycle_.HasPendingRomSave() ||
      !current_project_.project_opened() || rom == nullptr ||
      !rom->is_loaded() || rom->filename().empty()) {
    return absl::OkStatus();
  }
  return RecordCompletedNativeSave(current_project_, rom->filename(),
                                   session->native_save_completion_save_as,
                                   /*rom_written=*/false);
}

absl::Status EditorManager::SaveRom() {
  return SaveRomImpl(/*allow_dialogs=*/true,
                     ExternalRomOverwriteSaveTarget::kRom);
}

absl::Status EditorManager::SaveRomImpl(
    bool allow_dialogs, ExternalRomOverwriteSaveTarget overwrite_target) {
  // Do not let an autosave or an unrelated Ctrl+S replace a Save As request
  // while one of its confirmation dialogs is still open.
  if (rom_lifecycle_.HasPendingRomSave()) {
    if (rom_lifecycle_.HasBlockingSaveConfirmation()) {
      return absl::CancelledError("Save pending confirmation");
    }
    // Preserve the established request after programmatic confirmation too.
    // Older callers use ConfirmRomWrite(); SaveRom() rather than the popup's
    // ResumePendingRomSave() helper.
    return ResumePendingRomSave();
  }
  if (allow_dialogs)
    RETURN_IF_ERROR(MoveOntoSavedFile([this]() { return SaveRom(); }));
  // Starting a request clears one-shot bypasses. Carry a user-confirmed
  // lease "Save Anyway" (armed by the project save that dispatched here) into
  // this request; its terminal outcome still clears it.
  const bool lease_bypass_armed = rom_lifecycle_.ShouldBypassLockLease();
  ++external_rom_save_depth_;
  absl::Status status = StartPendingRomSave(std::nullopt);
  if (status.ok()) {
    if (lease_bypass_armed) {
      rom_lifecycle_.ConfirmLockLeaseBypass();
    }
    status = SaveRomInternal(std::nullopt, allow_dialogs, overwrite_target);
    FinishPendingRomSaveAttempt(status);
  }
  --external_rom_save_depth_;
  status = SettleSavedFile(status);
  if (status.ok() && external_rom_save_depth_ == 0) {
    ConsumeExternalRomOverwriteApproval();
  }
  return status;
}

absl::Status EditorManager::SaveRomAs(const std::string& filename) {
  if (filename.empty()) {
    return absl::InvalidArgumentError("No filename provided for save as");
  }
  if (rom_lifecycle_.HasPendingRomSave() &&
      rom_lifecycle_.HasPendingRomSaveConfirmation()) {
    return absl::CancelledError("Save pending confirmation");
  }
  // A revision-5 Save As to the backing ROM must use the same lease,
  // descriptor and identity checks as an in-place save.
  if (const auto* rom = GetCurrentRom();
      rom && rom->experimental_page_tile16() &&
      SessionCoordinator::PathsReferToSameBackingFile(filename,
                                                      rom->filename())) {
    auto status = SaveRom();
    if (status.ok() && popup_manager_) {
      popup_manager_->Hide(PopupID::kSaveAs);
    }
    return status;
  }
  RETURN_IF_ERROR(StartPendingRomSave(filename));
  auto status = SaveRomInternal(filename);
  FinishPendingRomSaveAttempt(status);
  return status;
}

absl::Status EditorManager::ResumePendingRomSave() {
  if (!rom_lifecycle_.HasPendingRomSave()) {
    rom_lifecycle_.ResetPendingSaveState();
    return absl::FailedPreconditionError("No pending ROM save to resume");
  }
  if (!PendingRomSaveMatchesActiveSession()) {
    CancelPendingRomSave(/*hide_popups=*/true);
    return absl::FailedPreconditionError(
        "Pending ROM save belongs to a different session");
  }

  const auto save_as_filename = rom_lifecycle_.pending_rom_save_as_filename();
  auto status = SaveRomInternal(save_as_filename);
  FinishPendingRomSaveAttempt(status);
  return SettleSavedFile(status);
}

void EditorManager::RefreshWorkflowActionsIfChanged() {
  if (!ui_coordinator_) {
    return;
  }
  Rom* current_rom = GetCurrentRom();
  const bool rom_loaded = current_rom != nullptr && current_rom->is_loaded();
  const bool proj_opened = current_project_.project_opened();
  const size_t sid = GetCurrentSessionId();
  if (workflow_refresh_cached_ && workflow_project_opened_ == proj_opened &&
      workflow_project_filepath_ == current_project_.filepath &&
      workflow_rom_ptr_ == current_rom && workflow_rom_loaded_ == rom_loaded &&
      workflow_session_id_ == sid) {
    return;
  }
  workflow_refresh_cached_ = true;
  workflow_project_opened_ = proj_opened;
  workflow_project_filepath_ = current_project_.filepath;
  workflow_rom_ptr_ = current_rom;
  workflow_rom_loaded_ = rom_loaded;
  workflow_session_id_ = sid;
  ++workflow_refresh_count_for_test_;
  ui_coordinator_->RefreshWorkflowActions();
}

absl::Status EditorManager::ExecuteAgentShowcaseAction(
    const AgentReviewActionChip& chip) {
  nlohmann::json req = {{"command", chip.command}};
  if (chip.command == "proposal.load") {
    if (chip.proposal_path.empty()) {
      return absl::InvalidArgumentError(
          "Proposal action missing proposal_path");
    }
    std::error_code ec;
    const auto path = std::filesystem::absolute(
        current_project_.project_opened()
            ? current_project_.GetAbsolutePath(chip.proposal_path)
            : chip.proposal_path,
        ec);
    if (ec) {
      return absl::InvalidArgumentError("Cannot resolve proposal path");
    }
    std::ifstream in(path, std::ios::binary);
    if (!in) {
      return absl::NotFoundError("Could not read proposal: " + path.string());
    }
    const std::string bytes((std::istreambuf_iterator<char>(in)),
                            std::istreambuf_iterator<char>());
    const auto packet = nlohmann::json::parse(bytes, nullptr, false);
    if (!packet.is_object()) {
      return absl::InvalidArgumentError("Proposal must be a JSON object");
    }
    const auto tag = [&](const char* key) -> std::string_view {
      const auto it = packet.find(key);
      return it != packet.end() && it->is_string()
                 ? std::string_view(it->get_ref<const std::string&>())
                 : std::string_view{};
    };
    const auto schema = tag("schema");
    if (schema == kDoorColorSchema) {
      auto* editors = GetCurrentEditorSet();
      auto* active =
          editors ? editors->GetExistingEditor(EditorType::kDungeon) : nullptr;
      if (!active || active != GetCurrentEditor() || !packet.contains("source"))
        return absl::FailedPreconditionError(
            "Open the reported dungeon room first");
      auto* dungeon = static_cast<DungeonEditorV2*>(active);
      auto* studio = dungeon->placed_pattern_studio();
      if (!studio || studio->HasFrameChanges())
        return absl::FailedPreconditionError(
            "Finish the active pattern draft first");
      const int room = dungeon->current_room_id();
      const auto options = studio->DoorColorOptions(room);
      for (const auto& source : options) {
        if (source != packet.at("source"))
          continue;
        dungeon->OpenPlacedPattern(room, true, source.at("door").get<size_t>());
        return studio->StageDoorColor(packet);
      }
      return absl::FailedPreconditionError(
          "Open the original room and project. Report again if the door "
          "changed.");
    }
    if (schema == core::kActorProposalSchema) {
      return ReviewCharacterPacket(bytes);
    }
    req["path"] = path.string();
    if (schema == kLiveProposalSchema || schema == kLiveProposalSchemaV2) {
      if (!current_project_.project_opened() || !GetCurrentRom() ||
          !GetCurrentRom()->is_loaded()) {
        return absl::FailedPreconditionError("Open the proposal's ROM project");
      }
      // Bind this click to the packet bytes and the same active project used
      // to resolve its path. The offer loads attachments and selects the packet.
      req["command"] = "proposal.offer";
      req["proposal_sha256"] = core::ComputeSourceArtifactSha256(bytes);
      req["expected"] =
          nlohmann::json::parse(ExecuteEditorControl(R"({"command":"status"})"))
              .at("state");
    } else if (tag("format") != kProposalOverlayFormat) {
      return absl::InvalidArgumentError("Unsupported proposal format");
    }
  } else if (chip.command == "dungeon.select") {
    if (!chip.room_id.has_value()) {
      return absl::InvalidArgumentError("dungeon.select requires room_id");
    }
    req["room"] = *chip.room_id;
  } else if (chip.command == "wall_kit.preview") {
    if (!chip.room_id.has_value()) {
      return absl::InvalidArgumentError("wall_kit.preview requires room_id");
    }
    req["room_id"] = *chip.room_id;
    if (!chip.kit_id.empty())
      req["kit_id"] = chip.kit_id;
    if (chip.profile_id.has_value())
      req["profile_id"] = *chip.profile_id;
    if (chip.clear)
      req["clear"] = true;
  } else if (chip.command == "overworld.select") {
    if (!chip.map_id.has_value()) {
      return absl::InvalidArgumentError("overworld.select requires map_id");
    }
    req["map_id"] = *chip.map_id;
    if (chip.tile_x.has_value() && chip.tile_y.has_value()) {
      req["tile_x"] = *chip.tile_x;
      req["tile_y"] = *chip.tile_y;
    }
  } else if (chip.command == "graphics.select") {
    if (chip.sheet_id.has_value()) {
      req["sheet_id"] = *chip.sheet_id;
    } else if (!chip.asset_id.empty()) {
      req["asset_id"] = chip.asset_id;
    } else {
      return absl::InvalidArgumentError(
          "graphics.select requires sheet_id or asset_id");
    }
    if (chip.page.has_value()) {
      req["page"] = *chip.page;
    }
  } else if (chip.command == "sprite.select") {
    if (!chip.sprite_id.has_value()) {
      return absl::InvalidArgumentError("sprite.select requires sprite_id");
    }
    req["sprite_id"] = *chip.sprite_id;
  } else if (chip.command == "panel.open") {
    req["panel"] = chip.panel;
    req["focus"] = true;
  } else if (chip.command == "editor.switch") {
    req["editor"] = chip.editor;
  } else {
    return absl::InvalidArgumentError("Unsupported review action command: " +
                                      chip.command);
  }

  const std::string raw = ExecuteEditorControl(req.dump());
  const auto resp = nlohmann::json::parse(raw, nullptr, false);
  if (!resp.is_object()) {
    return absl::InternalError("Invalid response from ExecuteEditorControl");
  }
  if (resp.value("status", std::string()) == "ok") {
    return absl::OkStatus();
  }
  return AbslStatusForHttp(resp.value("http_status", 500),
                           resp.value("error", "Editor control failed"));
}

// ExecuteEditorControl lives in editor_manager_control.cc so editor-control
// changes do not force a full rebuild of the rest of EditorManager.

}  // namespace yaze::editor
