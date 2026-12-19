#ifndef YAZE_APP_EDITOR_MESSAGE_EDITOR_H
#define YAZE_APP_EDITOR_MESSAGE_EDITOR_H

#include <array>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "app/editor/editor.h"
#include "app/editor/message/message_charmap.h"
#include "app/editor/message/message_comparison.h"
#include "app/editor/message/message_context_index.h"
#include "app/editor/message/message_data.h"
#include "app/editor/message/message_preview.h"
#include "app/editor/message/message_review.h"
#include "app/editor/message/message_undo_actions.h"
#include "app/editor/message/panels/message_editor_panels.h"
#include "app/gfx/core/bitmap.h"
#include "app/gui/app/editor_layout.h"
#include "app/gui/canvas/canvas.h"
#include "app/gui/core/style.h"
#include "rom/rom.h"
#include "zelda3/sprite/sprite_directory.h"

namespace yaze {
namespace editor {

class AuthoringSaveWorkflowTestPeer;
class MessageEditorTestPeer;
class MessageEditorSaveTestPeer;
class MessageEditorFontSaveTestPeer;
class MessageEditorPublishGuardTestPeer;
class MessageEditorListPanelTestPeer;

constexpr int kGfxFont = 0x70000;  // 2bpp format
constexpr int kCharactersWidth = 0x74ADF;
constexpr int kNumMessages = 396;
constexpr int kFontGfxMessageSize = 128;
constexpr int kFontGfxMessageDepth =
    8;  // Fixed: Must be 8 for indexed palette mode
constexpr int kFontGfx16Size = 172 * 4096;

constexpr uint8_t kBlockTerminator = 0x80;
constexpr uint8_t kMessageBankChangeId = 0x80;

class MessageEditor : public Editor {
 public:
  explicit MessageEditor(Rom* rom = nullptr) : rom_(rom) {
    type_ = EditorType::kMessage;
  }

  explicit MessageEditor(Rom* rom, const EditorDependencies& deps)
      : MessageEditor(rom) {
    dependencies_ = deps;
  }

  void Initialize() override;
  absl::Status Load() override;
  absl::Status Update() override;
  void SetGameData(zelda3::GameData* game_data) override;

  void DrawMessageList();
  void DrawCurrentMessage();
  void DrawPreviewPanel();
  void DrawFontAtlas();
  void DrawTextCommands();
  void DrawSpecialCharacters();
  void DrawExpandedMessageSettings();
  void DrawDictionary();
  void DrawMessageTools();
  void DrawMessagePreview();
  void DrawReviewPanel();
  void DrawComparisonPanel();
  void UpdateCurrentMessageFromText(const std::string& text);
  void ContributeStatus(StatusBar* status_bar) override;

  const MessageCharmap& active_charmap() const { return active_charmap_; }
  void SetActiveCharmap(MessageCharmap charmap);
  void ApplySpanishPresetAndSynthesize();

  // New Message form. Every field is optional: Create with an empty form
  // appends an empty message, as the old New button did.
  struct NewMessageRequest {
    int sprite_id = -1;         // Speaker sprite; -1 = none.
    int subtype = -1;           // Speaker variant (catalog subtype); -1 = any.
    int overworld_map_id = -1;  // Optional overworld map ($00-$BF); -1 = none.
    int dungeon_room_id = -1;   // Optional dungeon room ($000-$13F); -1 = none.
    std::string quest_or_event;  // Optional quest or story event label/ID.
    std::string purpose;
    std::string where;
    std::string text;
    std::string note;
    std::string author;
    // Runs with the new display ID after Create (e.g. to link a sprite idea).
    std::function<void(int message_id)> on_created;
  };
  void OpenNewMessageForm();
  void OpenNewMessageForm(NewMessageRequest request);

  // Jump/navigation helper used by panels (e.g. Story Event Graph).
  // Accepts vanilla IDs (0..N) and expanded IDs (expanded_base_id..).
  bool OpenMessageById(int display_id);
  bool HasCurrentParseErrors() const { return !current_parse_errors_.empty(); }
  std::string CurrentParseError() const {
    return current_parse_errors_.empty() ? std::string()
                                         : current_parse_errors_.front();
  }
  // Read the loaded dialogue without changing the message selection.
  std::string_view ContentsForDisplayId(int display_id) const;

  absl::Status Save() override;
  absl::Status BeginSaveTransaction() override;
  void RollbackSaveTransaction() override;
  void CommitSaveTransaction() override;
  absl::Status SaveExpandedMessages();
  absl::Status LoadExpandedMessagesFromRom();
  absl::Status LoadCanonicalExpandedSource();
  bool HasUnpublishedMessageSourceChanges() const;
  bool HasPendingMessageChanges() const {
    return pending_undo_before_.has_value() || dirty_state_.vanilla_messages ||
           dirty_state_.expanded_messages || dirty_state_.font_widths ||
           dirty_state_.font_graphics;
  }
  int CalculateExpandedBankUsage() const;

  // Appends an empty expanded message after the last expanded ID, selects
  // it, and records one undo step. Returns the new display ID. Fails when no
  // expanded bank is loaded, the current draft has parse errors, or the
  // manifest data range has no free byte left.
  absl::StatusOr<int> AddNewExpandedMessage();

  // Cut is only available inside the text field (ImGui handles it there).
  // Copy copies the whole current message in editor format; Paste inserts
  // clipboard text at the text cursor as one undo step.
  absl::Status Cut() override;
  absl::Status Copy() override;
  absl::Status Paste() override;
  bool CanCut() const override { return false; }
  void DrawEditMenuItems() override;
  absl::Status Undo() override;
  absl::Status Redo() override;
  absl::Status Find() override;
  // A pending text edit is committed to history by Undo(), so it counts.
  bool CanUndo() const override {
    return pending_undo_before_.has_value() || undo_manager_.CanUndo();
  }
  std::string GetUndoDescription() const override {
    if (pending_undo_before_.has_value()) {
      return absl::StrFormat("Edit message #%X",
                             pending_undo_before_->message_index);
    }
    return undo_manager_.GetUndoDescription();
  }
  bool CanFind() const override { return true; }
  void Delete();
  void SelectAll();

  void set_rom(Rom* rom) { rom_ = rom; }
  Rom* rom() const { return rom_; }
  // Editor control reads these after OpenMessageById. They identify the
  // message the editor is showing, not a private draw helper.
  int CurrentDisplayId() const;
  bool CurrentMessageIsExpanded() const { return current_message_is_expanded_; }
  const std::string& CurrentMessageText() const {
    return message_text_box_.text;
  }

 private:
  friend class AuthoringSaveWorkflowTestPeer;
  friend class MessageEditorTestPeer;
  friend class MessageEditorSaveTestPeer;
  friend class MessageEditorFontSaveTestPeer;
  friend class MessageEditorPublishGuardTestPeer;
  friend class MessageEditorListPanelTestPeer;
  friend class MessageEditorClipboardTestPeer;

  enum class SaveDomain {
    kFontWidths,
    kFontGraphics,
    kVanillaMessages,
    kExpandedMessages,
  };

  struct PlannedWrite {
    SaveDomain domain;
    uint32_t start;
    std::vector<uint8_t> bytes;

    uint32_t end() const { return start + static_cast<uint32_t>(bytes.size()); }
  };

  struct SavePlan {
    std::vector<PlannedWrite> writes;
    std::vector<int> expanded_message_addresses;
    bool saves_font_widths = false;
    bool saves_font_graphics = false;
    bool saves_vanilla_messages = false;
    bool saves_expanded_messages = false;
  };

  struct DirtyState {
    bool font_widths = false;
    bool font_graphics = false;
    bool vanilla_messages = false;
    bool expanded_messages = false;
  };

  absl::StatusOr<SavePlan> BuildSavePlan(
      bool include_font_widths, bool include_vanilla_messages,
      bool include_expanded_messages, bool include_font_graphics = true) const;
  absl::Status ValidateSavePlan(const SavePlan& plan) const;
  absl::Status ApplySavePlan(const SavePlan& plan);
  absl::Status SaveDirtyDomains(bool include_font_widths,
                                bool include_vanilla_messages,
                                bool include_expanded_messages,
                                bool include_font_graphics = true);
  void MarkDomainDirty(SaveDomain domain);
  void RecordSavedDomains(const SavePlan& plan);
  void ClearSavedDomains(const DirtyState& saved);
  void SyncCurrentExpandedMessageAddress();

  bool case_sensitive_ = false;
  bool match_whole_word_ = false;
  std::string search_text_;
  std::string replace_text_;
  std::string replace_status_;
  bool replace_status_error_ = false;
  std::string list_filter_;
  std::string command_filter_;
  std::string symbol_filter_;
  std::string dictionary_filter_;
  std::vector<std::string> baseline_messages_;
  std::string reference_view_text_;
  bool show_reference_ = false;
  bool reference_visibility_explicit_ = false;
  bool project_source_load_attempted_ = false;
  bool source_sync_ready_ = false;
  bool source_sync_changed_ = false;
  std::string source_sync_sha_before_;
  std::string source_sync_draft_sha_;
  std::string source_loaded_canonical_sha_;
  std::string source_sync_summary_;
  std::string source_sync_status_;
  bool source_sync_status_error_ = false;
  int list_bank_filter_ = 0;
  int list_usage_filter_ = 0;
  bool find_panel_open_ = false;
  bool find_focus_search_ = false;
  bool find_has_match_ = false;
  size_t find_match_start_ = 0;
  bool scroll_list_to_selection_ = false;
  int editor_cursor_ = 0;
  int pending_selection_start_ = -1;
  int pending_selection_end_ = -1;
  float editor_pane_height_ = 180.0f;
  uint8_t command_parameter_ = 0;

  struct MessageRow {
    int display_id = 0;
    bool expanded = false;
    uint32_t address = 0;
  };

  std::vector<MessageRow> CollectMessageRows(bool apply_filter) const;
  void DrawFindBar();
  void DrawMessageHeader();
  void DrawMessageStructure();
  void DrawTokenInserter(const std::vector<TextElement>& elements,
                         std::string& filter, bool use_parameter);
  void InsertTokenAtCursor(const std::string& token);
  // Empty when nothing is pending; otherwise what is unsaved and which
  // action keeps it ("Save ROM" or "Preview and Publish").
  std::string UnsavedChangesSummary() const;
  void DrawSaveStateLine();
  // Empty when a new expanded message can be added; otherwise the reason.
  std::string NewMessageBlockedReason() const;
  void DrawNewMessageForm();
  // Appends the message the form describes, fills its text and saves the
  // speaker/purpose note. Returns the new display ID.
  absl::StatusOr<int> CreateMessageFromForm();
  // "Speaker: $73 Uncle | Hint NPC | Where: ... | By ..." plus the note.
  std::string NewMessageNoteText() const;
  const std::vector<zelda3::SpriteDirectoryEntry>& SpeakerDirectory();
  void AppendExpandedMessage(const MessageData& message);
  void RemoveExpandedMessage(int local_id);
  // Clipboard helpers. These do not touch the system clipboard, so tests can
  // drive them without an ImGui context.
  bool HasCurrentMessage() const;
  std::string CurrentMessageIdLabel() const;
  absl::Status PasteTextIntoCurrentMessage(std::string_view text);
  absl::Status CopyCurrentMessageId();
  void ReportClipboardResult(const absl::Status& status,
                             const std::string& success_message,
                             const char* failure_prefix);
  void SelectAdjacentMessage(int delta);
  void NoteLoadedMessages();
  void AcceptCurrentAsReference();
  std::string CurrentReferenceText() const;
  void DrawDialogueTextPane(float height);
  bool HasMessageSourceLayout() const;
  void DrawExpandedSourceBanner();
  void LoadCanonicalExpandedSourceFromUi();
  bool ExpandedEditsAreSourceOwned() const;
  std::pair<int, int> ExpandedInspectionRange() const;
  std::string MessageSourceIncomingPath() const;
  void InvalidateSourcePreview();
  absl::StatusOr<std::filesystem::path> ResolveCanonicalBundlePath() const;
  absl::StatusOr<std::string> HashFileSha256(
      const std::filesystem::path& path) const;
  bool IsCanonicalBundlePath(const std::string& path) const;
  struct ExpandedDraftSnapshot {
    std::vector<MessageData> messages;
    std::vector<MessageData> vanilla_messages;
    std::vector<std::string> parsed_messages;
    int base_id = 0;
    std::string path;
    bool expanded_dirty = false;
    bool vanilla_dirty = false;
    std::string loaded_canonical_sha;
    bool preview_ready = false;
    bool preview_changed = false;
    std::string preview_sha_before;
    std::string preview_draft_sha;
    std::string preview_summary;
    std::string preview_status;
    bool preview_status_error = false;
  };
  ExpandedDraftSnapshot CaptureExpandedDraft() const;
  void RestoreExpandedDraft(const ExpandedDraftSnapshot& snapshot);
  absl::Status LoadExpandedMessagesFromBin(const std::string& path);
  void PreviewMessageSource();
  void PublishMessageSource();
  struct MessageSourcePublishButtons {
    bool preview_disabled = false;
    bool publish_disabled = false;
  };
  MessageSourcePublishButtons DrawMessageSourcePublishButtons();
  void DrawMessageSourceSync();
  bool AdvanceFind(bool forward);
  bool ActivateFindMatch(const MessageRow& row, size_t offset, bool wrapped);
  void OptimizeCurrentMessage();
  void NormalizeCurrentMessagePunctuation();
  void HandleMessageShortcuts();

  // Replace helpers
  int ReplaceCurrentMatch();
  int ReplaceAllMatches();

  // Dialogue review (message_editor_review.cc)
  enum class ReviewListFilter {
    kAll = 0,
    kToReview,
    kNeedsChanges,
    kApproved,
    kChangedSinceReview,
    kEditedThisSession,
    kPlaceholders,
    kLongLines,
  };
  void EnsureReviewContextLoaded();
  void ReloadReviewContext();
  std::optional<std::filesystem::path> ProjectRootPath() const;
  absl::StatusOr<std::filesystem::path> ReviewDirectory() const;
  void OpenReviewFile(const std::filesystem::path& path);
  void CreateReviewFile(const std::string& reviewer);
  void SaveReview();
  void SetReviewStatus(int display_id, ReviewStatus status);
  void CommitReviewComment(int display_id);
  std::string SceneLabelFor(int display_id) const;
  std::string SharedNoteFor(int display_id) const;
  bool RowPassesUsageFilter(const MessageRow& row) const;
  bool RowPassesReviewFilter(const MessageRow& row) const;
  bool IsDisplayIdEdited(int display_id) const;
  bool IsReviewStale(int display_id) const;
  std::vector<int> EditedDisplayIds() const;
  void DrawReviewListFilter();
  void DrawReviewCell(int display_id);
  void DrawReviewerPicker();
  void DrawMessageContext(int display_id);
  // "Where it's used" and shared notes (message_editor_context.cc).
  std::optional<std::filesystem::path> ContextSourceRoot() const;
  std::string ContextIndexKey() const;
  void EnsureContextIndexBuilt();
  void RebuildContextIndex();
  void LoadMessageNotes();
  void CommitMessageNote(int display_id);
  void DrawMessageReferences(int display_id);
  void DrawMessageNotes(int display_id);
  void ExportForReview();
  absl::Status ExportReviewBundleToFile(const std::string& path) const;

  MessageCatalog catalog_;
  bool review_context_loaded_ = false;
  std::string review_context_project_path_;
  std::string catalog_status_;
  MessageReviewFile review_;
  std::filesystem::path review_path_;
  std::string review_status_;
  bool review_status_error_ = false;
  std::string review_comment_buffer_;
  int review_comment_id_ = -1;
  int list_review_filter_ = 0;
  std::string new_reviewer_name_;

  MessageContextIndex context_index_;
  bool context_index_built_ = false;
  std::string context_index_key_;
  std::string context_index_status_;
  std::map<int, std::string> message_notes_;
  std::filesystem::path message_notes_path_;
  std::string message_notes_problem_;
  std::string notes_buffer_;
  int notes_buffer_id_ = -1;

  struct NewMessageFormState {
    bool open = false;
    bool focus_text = false;
    NewMessageRequest request;
    std::string speaker_filter;
    std::string map_id_input;
    std::string room_id_input;
    std::string error;
    std::string last_author;  // Prefills Author on the next form.
  };
  NewMessageFormState new_message_form_;
  std::vector<zelda3::SpriteDirectoryEntry> speaker_directory_;
  std::string speaker_directory_key_;
  std::string speaker_directory_problem_;

  std::array<uint8_t, 0x4000> raw_font_gfx_data_;
  std::vector<std::string> parsed_messages_;
  std::vector<MessageData> list_of_texts_;
  std::vector<MessageData> expanded_messages_;

  MessageData current_message_;
  MessagePreview message_preview_;

  gfx::Bitmap font_gfx_bitmap_;
  gfx::Bitmap current_font_gfx16_bitmap_;
  gfx::SnesPalette font_preview_colors_;

  gui::Canvas font_gfx_canvas_{"##FontGfxCanvas", ImVec2(256, 256)};
  gui::Canvas current_font_gfx16_canvas_{"##CurrentMessageGfx",
                                         ImVec2(172 * 2, 4096)};
  gui::TextBox message_text_box_;
  Rom* rom_;
  Rom expanded_message_bin_;
  std::string expanded_message_path_;
  int expanded_message_base_id_ = 0;
  int current_message_index_ = 0;
  bool current_message_is_expanded_ = false;
  DirtyState dirty_state_;
  DirtyState transaction_dirty_snapshot_;
  DirtyState transaction_saved_domains_;
  std::vector<int> transaction_expanded_address_snapshot_;
  bool save_transaction_active_ = false;

  // Undo/Redo - delegates to UndoManager (inherited from Editor)
  std::optional<MessageSnapshot> pending_undo_before_;
  void PushUndoSnapshot();
  void FinalizePendingUndo();
  void ApplySnapshot(const MessageSnapshot& snapshot);

  // Panel visibility states
  bool show_message_list_ = false;
  bool show_message_editor_ = false;
  bool show_font_atlas_ = false;
  bool show_dictionary_ = false;

  void ResolveFontPalette();
  gfx::SnesPalette BuildFallbackFontPalette() const;
  void LoadFontGraphics();
  void RefreshFontAtlasBitmap(const std::vector<uint8_t>& font_data);
  void RefreshFontSurfaceFromRaw();
  void MarkFontGlyphDirty(uint8_t slot);
  void ApplyFontPalette();
  void EnsureFontTexturesReady();
  void ImportMessageBundleFromFile(const std::string& path);
  int ResolveExpandedMessageBaseId() const;

  // Font & Charmap Studio state (message_editor_font.cc).
  MessageCharmap active_charmap_;
  std::set<uint8_t> dirty_font_glyph_slots_;
  std::set<uint8_t> transaction_dirty_font_slots_snapshot_;
  int selected_font_glyph_ = 0;
  int font_paint_color_ = 2;
  int font_copy_source_slot_ = 0;
  int font_synth_base_slot_ = 0x1A;
  int font_synth_accent_idx_ = 0;
  std::string font_char_input_;
  int font_char_input_slot_ = -1;
  std::string font_studio_status_;
  bool font_studio_status_error_ = false;

  // Multi-version comparison & locale workspace (message_editor_compare.cc).
  std::optional<std::filesystem::path> DialogueDirectory() const;
  void EnsureLocaleBundlesDiscovered();
  absl::Status LoadVersionLayerFromFile(const std::filesystem::path& path,
                                        bool select_as_target);
  const MessageVersionLayer* ActiveCompareLayer() const;
  const MessageVersionLayer* ActiveTargetLocaleLayer() const;
  MessageVersionLayer* ActiveTargetLocaleLayer();
  void RenderPreviewSurface(MessagePreview& preview, gfx::Bitmap& bitmap,
                            std::string_view text,
                            const MessageCharmap* charmap);
  bool JumpToNextMessageMatching(
      std::function<bool(int display_id, std::string_view source_text)> pred);

  std::vector<MessageVersionLayer> version_layers_;
  int compare_layer_index_ = -1;
  int target_locale_index_ = -1;
  bool locale_discovery_attempted_ = false;
  std::string locale_discovery_key_;
  std::string compare_status_;
  bool compare_status_error_ = false;
  std::string compare_target_buffer_;
  int compare_target_buffer_id_ = -1;
  int compare_target_buffer_layer_ = -2;
  MessagePreview compare_source_preview_;
  MessagePreview compare_target_preview_;
  gfx::Bitmap compare_source_bitmap_;
  gfx::Bitmap compare_target_bitmap_;
  std::string compare_source_preview_key_;
  std::string compare_target_preview_key_;

  bool font_graphics_loaded_ = false;
  std::string message_bundle_status_;
  bool message_bundle_status_error_ = false;
  std::vector<std::string> current_parse_errors_;
  std::vector<std::string> current_parse_warnings_;
};

}  // namespace editor
}  // namespace yaze

#endif  // YAZE_APP_EDITOR_MESSAGE_EDITOR_H
