#ifndef YAZE_APP_EDITOR_SESSION_TYPES_H_
#define YAZE_APP_EDITOR_SESSION_TYPES_H_

#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include "app/editor/code/project_file_editor.h"
#include "app/editor/editor.h"
#include "app/editor/graphics/gfx_group_workspace_state.h"
#include "app/editor/system/session/rom_file_manager.h"
#include "app/startup_flags.h"
#include "core/asar_wrapper.h"  // For AsarSymbol (backend-agnostic symbol shape)
#include "core/features.h"
#include "core/project.h"
#include "rom/rom.h"
#include "util/rom_hash.h"
#include "zelda3/game_data.h"

namespace yaze::core {
class AsarWrapper;
class VersionManager;
}  // namespace yaze::core

namespace yaze::zelda3 {
class Overworld;
}

namespace yaze::editor {

class EditorDependencies;
class EditorRegistry;
class UserSettings;

// Forward declarations for legacy accessors
class AssemblyEditor;
class MemoryEditor;
class DungeonEditorV2;
class GraphicsEditor;
class ScreenEditor;
class MessageEditor;
class MusicEditor;
class OverworldEditor;
class PaletteEditor;
class SpriteEditor;
class SettingsPanel;

/**
 * @class EditorSet
 * @brief Contains a complete set of editors for a single ROM instance
 */
class EditorSet {
 public:
  explicit EditorSet(Rom* rom = nullptr, zelda3::GameData* game_data = nullptr,
                     UserSettings* user_settings = nullptr,
                     size_t session_id = 0,
                     EditorRegistry* editor_registry = nullptr);
  ~EditorSet();

  void set_user_settings(UserSettings* settings);
  void SetGameData(zelda3::GameData* game_data);

  void ApplyDependencies(const EditorDependencies& dependencies);

  // Give materialized editors one terminal detach pass while their external
  // WorkspaceWindowManager panels are still alive.
  void PrepareForSessionTeardown();

  size_t session_id() const { return session_id_; }

  // Generic accessors
  Editor* GetEditor(EditorType type) const;
  // Returns an already-created editor without materializing a lazy editor.
  Editor* GetExistingEditor(EditorType type) const { return FindEditor(type); }

  template <typename T>
  T* GetEditorAs(EditorType type) const {
    return static_cast<T*>(GetEditor(type));
  }

  // Convenience helpers that avoid requiring concrete editor headers.
  // Prefer these from higher-level systems (EditorManager, UI) to keep compile
  // dependencies minimal.
  void OpenAssemblyFolder(const std::string& folder_path) const;
  void ChangeActiveAssemblyFile(std::string_view path) const;
  core::AsarWrapper* GetAsarWrapper() const;

  // Backend-agnostic accessor for assembly symbols (works for both Asar
  // and z3dk backends). Returns the assembly editor's last-known symbol
  // table. Empty if no editor / no assemble has happened yet.
  const std::map<std::string, core::AsarSymbol>& GetAssemblySymbols() const;
  int LoadedDungeonRoomCount() const;
  int TotalDungeonRoomCount() const;
  std::vector<std::pair<uint32_t, uint32_t>> CollectDungeonWriteRanges() const;
  bool HasPendingGraphicsChanges() const;
  bool HasPendingSpriteChanges() const;
  bool HasPendingScreenChanges() const;
  bool HasPendingScreenFileChanges() const;
  // Reset cached Screen Editor models only when that lazy editor already
  // exists. ROM replacement must not materialize an otherwise-unused editor.
  void InvalidateScreenRomBackedState();
  bool HasPendingProjectDraftChanges() const;
  // Project drafts other than Planning, whose plan is a live reference rather
  // than a build input.
  bool HasPendingBuildProjectDraftChanges() const;
  bool HasPendingPlanningProjectDraftChanges() const;
  // Refuses session save when graphics-source mode is active but ROM/sprite
  // drafts would be published alongside a graphics-source save.
  absl::Status CheckGfxSourceBlocksOtherDrafts(
      const project::YazeProject& project,
      bool session_has_pending_rom_work) const;
  absl::Status SaveGraphicsScratchAssets();
  absl::Status SavePendingSpriteWork(bool allow_dialogs);
  absl::Status ValidateSaveWithoutDialogs() const;
  absl::Status SavePlanningProjectDraft();
  absl::Status PrepareProjectSave(bool publish_lyra = true);
  absl::Status ValidateBuildRunEditorReadiness() const;
  void ProjectSaveCommitted();
  void DiscardPlanningProjectDraft();
  zelda3::Overworld* GetOverworldData() const;

  // Deprecated named accessors (legacy compatibility)
  [[deprecated("Use GetEditorAs<AssemblyEditor>(EditorType::kAssembly)")]]
  AssemblyEditor* GetAssemblyEditor() const;
  [[deprecated("Use GetEditorAs<DungeonEditorV2>(EditorType::kDungeon)")]]
  DungeonEditorV2* GetDungeonEditor() const;
  [[deprecated("Use GetEditorAs<GraphicsEditor>(EditorType::kGraphics)")]]
  GraphicsEditor* GetGraphicsEditor() const;
  [[deprecated("Use GetEditorAs<MusicEditor>(EditorType::kMusic)")]]
  MusicEditor* GetMusicEditor() const;
  [[deprecated("Use GetEditorAs<OverworldEditor>(EditorType::kOverworld)")]]
  OverworldEditor* GetOverworldEditor() const;
  [[deprecated("Use GetEditorAs<PaletteEditor>(EditorType::kPalette)")]]
  PaletteEditor* GetPaletteEditor() const;
  [[deprecated("Use GetEditorAs<ScreenEditor>(EditorType::kScreen)")]]
  ScreenEditor* GetScreenEditor() const;
  [[deprecated("Use GetEditorAs<SpriteEditor>(EditorType::kSprite)")]]
  SpriteEditor* GetSpriteEditor() const;
  [[deprecated("Use GetEditorAs<SettingsPanel>(EditorType::kSettings)")]]
  SettingsPanel* GetSettingsPanel() const;
  [[deprecated("Use GetEditorAs<MessageEditor>(EditorType::kMessage)")]]
  MessageEditor* GetMessageEditor() const;
  [[deprecated("Use GetEditorAs<MemoryEditor>(EditorType::kHex)")]]
  MemoryEditor* GetMemoryEditor() const;

  /** Shared Gfx Groups UI state for this ROM session (Graphics + Overworld). */
  GfxGroupWorkspaceState* gfx_group_workspace() {
    return gfx_group_workspace_.get();
  }
  const GfxGroupWorkspaceState* gfx_group_workspace() const {
    return gfx_group_workspace_.get();
  }

  std::vector<Editor*> active_editors_;

 private:
  using EditorFactory = std::function<std::unique_ptr<Editor>()>;

  Editor* FindEditor(EditorType type) const;
  Editor* EnsureEditorCreated(EditorType type) const;
  bool ShouldTrackAsActiveEditor(EditorType type) const;
  void TrackActiveEditor(Editor* editor);

  size_t session_id_ = 0;
  Rom* rom_ = nullptr;
  zelda3::GameData* game_data_ = nullptr;
  UserSettings* user_settings_ = nullptr;
  EditorRegistry* editor_registry_ = nullptr;

  std::optional<EditorDependencies> dependencies_;
  mutable std::unordered_map<EditorType, std::unique_ptr<Editor>> editors_;
  std::unordered_map<EditorType, EditorFactory> editor_factories_;
  bool session_teardown_prepared_ = false;

  std::unique_ptr<GfxGroupWorkspaceState> gfx_group_workspace_;
};

struct RomBaselineIdentity {
  util::RomIdentityHashes hashes;
  std::string normalized_path;
  // Retained across our own saves, reset when loading/replacing ROM bytes.
  std::string editing_source_path;
  // SHA-256 of the backing file bytes (copier header included) as loaded or
  // last written by this session; empty when the ROM was already dirty.
  std::string backing_sha256;
};

// SHA-256 of the bytes SaveToFile writes for this ROM, copier header included.
std::string ComputeRomFileBytesSha256(const Rom& rom);

struct EditorAssetState {
  bool initialized = false;
  bool loaded = false;
  bool operator==(const EditorAssetState&) const = default;
};

/**
 * @struct RomSession
 * @brief Represents a single session, containing a ROM and its associated
 * editors.
 */
struct RomSession {
  Rom rom;
  // Identity of loaded/committed bytes, independent of pending raw/model edits.
  // Empty sessions have no baseline. Session activation must never capture it.
  std::optional<RomBaselineIdentity> rom_baseline;
  void CaptureRomIdentity(bool preserve_editing_source = false);

  // Stage the ROM and its protected project inputs for coordinated publication.
  // No files, dirty flags, identity baselines, backups or receipts are changed.
  // An overwrite approval applies only when a serialized ROM will be published;
  // it must match the bytes actually staged and never permits a missing
  // baseline or replacing a foreign ROM.
  absl::StatusOr<RomFileManager::PreparedSaveArtifacts>
  PrepareProjectSaveArtifacts(
      const project::YazeProject& project, Rom* serialized_rom = nullptr,
      const std::filesystem::path& collision_source = {},
      std::string_view approved_backing_sha256 = {}) const;

  struct CoordinatedProjectSaveRequest {
    project::YazeProject candidate;
    std::vector<core::SourceArtifactUpdate> source_updates;
    std::string expected_descriptor;
    Rom* serialized_rom = nullptr;
    std::filesystem::path collision_source;
    std::string approved_backing_sha256;
    std::function<absl::Status()> validate_published_project;
    std::function<absl::Status()> create_backup;
    std::function<absl::Status()> retire_native_transfer;
    std::function<absl::Status(const std::function<absl::Status()>&)>
        run_publication_transaction;
    std::function<void()> commit_prepared_rom;
  };

  struct CoordinatedProjectSaveResult {
    project::YazeProject project;
    std::string saved_descriptor;
    std::vector<std::string> warnings;
  };

  // Stage, validate publication targets, execute backup/retirement hooks in
  // order, publish coordinated source/ROM artifacts atomically, and commit
  // session-owned ROM dirty/baseline/backup state only on success.
  absl::StatusOr<CoordinatedProjectSaveResult> PublishCoordinatedProjectSave(
      CoordinatedProjectSaveRequest request);

  zelda3::GameData game_data;
  // Display copies have stable addresses across user and per-frame activation.
  // Authored pixels remain in game_data.sheet_store; loaded palette colors stay
  // in game_data.gfx_bitmaps. Allocate only after graphics are loaded.
  void ReloadGraphicsDisplay();
  void ActivateGraphicsDisplay();
  void ResetGraphicsDisplay();

  EditorSet editors;
  std::string custom_name;  // User-defined session name
  std::string filepath;     // ROM filepath for duplicate detection
  core::FeatureFlags::Flags feature_flags;  // Per-session feature flags
  // Full project/save policy snapshot for this ROM. An empty optional means
  // the session has not yet been bound to a project context and must not save.
  std::optional<project::YazeProject> project_context;
  bool project_dirty = false;
  // A build-owned project Save persisted, but its native-save receipt is not
  // yet published. The next Save retries completion without new edits.
  bool native_save_completion_pending = false;
  bool native_save_completion_save_as = false;

  // True when the gfx group tables (blocksets, spritesets, palettesets) in
  // game_data differ from the ROM buffer. Derived from the data, so every
  // edit path counts without extra dirty flags.
  bool HasPendingGfxGroupChanges() const;
  absl::StatusOr<gfx::palette_group_internal::OverworldPaletteLayout>
  ResolveOverworldPaletteLayout() const;
  absl::Status CheckPaletteBoundAssetReload(
      const gfx::palette_group_internal::OverworldPaletteLayout& next) const;
  // A restored backup is staged for inspection and must never be committed by
  // the periodic autosave path. Explicit Save ROM / Save As clears this flag.
  bool backup_restore_pending = false;
  ProjectFileEditorState project_file_editor_state;
  // VersionManager keeps a raw project pointer internally, so its lifetime
  // must be tied to the stable, session-owned project_context above. Editors
  // cache this pointer for their entire lifetime.
  std::unique_ptr<core::VersionManager> version_manager;
  // Advances on-demand initialization/loading using this session's state.
  // Returns true only when a successful call initialized or loaded an editor;
  // callers may then restore its UI layout. Failed loads remain retryable.
  // ensure_game_data is synchronous and is never retained. It must load this
  // session's shared data and return an error if that cannot be done.
  absl::StatusOr<bool> EnsureEditorAssetsLoaded(
      EditorType type, const std::function<absl::Status()>& ensure_game_data);

  // Reload shared assets and reset editor progress. Explicit layouts are
  // validated/staged before retiring display resources or resetting flags.
  // Full mode preloads only the requested editors in the established order;
  // lazy mode stages bound graphics only and defers editor activation.
  // kAuto retains the full-mode default. Progress callbacks are synchronous.
  absl::Status ReloadEditorAssets(
      AssetLoadMode mode, const std::vector<EditorType>& preload_types = {},
      const std::function<void(const char*)>& on_progress = {});
  void ResetAssetState();

  // The optional diagnostic distinguishes project layout refusal so the shell
  // can add ROM identity guidance without changing unrelated decode errors.
  absl::Status EnsureGameDataLoaded(bool* graphics_layout_failed = nullptr);
  bool IsGameDataLoaded() const { return game_data_loaded_; }
  EditorAssetState GetEditorAssetState(EditorType type) const {
    const auto index = EditorTypeIndex(type);
    return index < editor_asset_states_.size() ? editor_asset_states_[index]
                                               : EditorAssetState{};
  }
  // After successful ROM-backed model refresh, retain prior progress without
  // undoing any work performed by full reload. Never materializes an editor.
  void RestoreRefreshedEditorAssetState(EditorType type,
                                        EditorAssetState previous);

  RomSession();
  RomSession(UserSettings* user_settings, size_t session_id,
             EditorRegistry* editor_registry = nullptr);
  explicit RomSession(Rom&& r, UserSettings* user_settings = nullptr,
                      size_t session_id = 0,
                      EditorRegistry* editor_registry = nullptr);
  ~RomSession();

 private:
  friend class RomSessionTestPeer;
  void PublishLoadedGameData();
  bool game_data_loaded_ = false;
  std::array<EditorAssetState, kEditorTypeCount> editor_asset_states_{};
  std::unique_ptr<std::array<gfx::Bitmap, zelda3::kNumGfxSheets>>
      graphics_display_;

 public:
  size_t session_id() const { return editors.session_id(); }

  // Get display name (custom name or ROM title)
  std::string GetDisplayName() const;
};

}  // namespace yaze::editor

#endif  // YAZE_APP_EDITOR_SESSION_TYPES_H_
