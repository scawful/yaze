#ifndef YAZE_APP_EDITOR_SPRITE_SPRITE_DIRECTORY_VIEW_H_
#define YAZE_APP_EDITOR_SPRITE_SPRITE_DIRECTORY_VIEW_H_

#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "app/editor/message/message_context_index.h"
#include "app/editor/sprite/sprite_talk_npc_wizard.h"
#include "zelda3/sprite/sprite_capabilities.h"
#include "zelda3/sprite/sprite_directory.h"
#include "zelda3/sprite/sprite_oam_reslicer.h"
#include "zelda3/sprite/sprite_rom_properties.h"
#include "zelda3/sprite/sprite_state_graph.h"

namespace yaze {
class Rom;
namespace project {
struct YazeProject;
}
namespace zelda3 {
struct GameData;
}

namespace editor {

class ToastManager;

// What the directory reads each frame. All pointers may be null.
struct SpriteDirectoryContext {
  Rom* rom = nullptr;
  zelda3::GameData* game_data = nullptr;
  project::YazeProject* project = nullptr;
  size_t session_id = 0;
  ToastManager* toasts = nullptr;
  std::function<std::string_view(int)> dialogue_text;
};

// One placement of a sprite ID in the ROM.
struct SpritePlacement {
  enum class Kind { kRoom, kOverworld };
  Kind kind = Kind::kRoom;
  int location = 0;  // Room ID or overworld map ID.
  int state = -1;    // Overworld game state 0-2; -1 for rooms.
  int subtype = 0;
  int count = 1;
};

// One ASM reference to a message from a sprite's source file.
struct SpriteMessageLink {
  int message_id = -1;
  std::string location;  // "path:line"
  std::string routine;
};

// Every sprite ID $00-$FF in one list: vanilla, overridden and new, with
// project variants, where each ID is placed, which messages its code shows,
// and shared notes and dialogue ideas (sprite_notes.json), plus inspector,
// schedule scrubber, ROM properties, OAM re-slicer, Talk-NPC wizard, and
// read-only ASM state graph tabs.
class SpriteDirectoryView {
 public:
  SpriteDirectoryView();

  void Draw(const SpriteDirectoryContext& context);
  void Refresh(const SpriteDirectoryContext& context);
  void Select(int sprite_id) {
    selected_ = sprite_id;
    scroll_to_selection_ = true;
  }
  int selected() const { return selected_; }
  std::string SelectedDisplayName() const;
  // "project" when the directory has a project label, "directory" for the
  // loaded vanilla label, and "vanilla" before the directory is loaded.
  const char* SelectedNameSource() const;
  bool show_hover_details() const { return show_hover_details_; }
  void set_show_hover_details(bool show) { show_hover_details_ = show; }
  void ScanPlacements(const SpriteDirectoryContext& context);
  bool placements_scanned() const { return placements_scanned_; }
  const std::map<int, std::vector<SpritePlacement>>& placements() const {
    return placements_;
  }
  const zelda3::NpcRoster& npc_roster() const { return npc_roster_; }
  const std::string& roster_problem() const { return roster_problem_; }
  std::vector<const QuestSummary*> LinkedQuestsFor(int sprite_id) const {
    return quest_context_.QuestsForSprite(sprite_id);
  }
  bool MatchesEntryForTest(const zelda3::SpriteDirectoryEntry& entry,
                           std::string_view filter) {
    filter_ = std::string(filter);
    return Matches(entry);
  }
  bool HasActiveFilters() const {
    return !filter_.empty() || status_filter_ != 0 || only_with_notes_;
  }
  void ClearFilters() {
    filter_.clear();
    status_filter_ = 0;
    only_with_notes_ = false;
  }
  void RequestSearchFocus() { focus_search_ = true; }
  size_t MatchingEntryCount() const;

  // Notes and ideas shared with Draft dialogue callbacks, which may run
  // after this view moves on to another project.
  struct NotesState {
    std::filesystem::path path;
    zelda3::SpriteNotesMap notes;
    std::string problem;           // Why the file could not be read, if so.
    bool keep_unreadable = false;  // Copy the bad file aside before saving.
  };

 private:
  void ScanMessageLinks();
  void SaveNotes(const SpriteDirectoryContext& context);
  void EnsureCapabilitiesCached(const zelda3::SpriteDirectoryEntry& entry);
  void EnsureStateGraphCached(const zelda3::SpriteDirectoryEntry& entry);
  void EnsureRomPropsLoaded(int sprite_id,
                            const SpriteDirectoryContext& context);

  void DrawToolbar(const SpriteDirectoryContext& context);
  void DrawTable();
  void DrawDetail(const SpriteDirectoryContext& context);
  void DrawCapabilitiesAndSubtypes(const zelda3::SpriteDirectoryEntry& entry);
  void DrawNpcRosterSection(int sprite_id,
                            const SpriteDirectoryContext& context);
  void DrawLinkedQuestsSection(int sprite_id,
                               const SpriteDirectoryContext& context);
  void DrawPlacements(int sprite_id, const SpriteDirectoryContext& context);
  void DrawIdeas(int sprite_id, const SpriteDirectoryContext& context);
  void DraftDialogue(int sprite_id, size_t idea_index,
                     const SpriteDirectoryContext& context);
  void DrawScheduleScrubberTab(int sprite_id,
                               const SpriteDirectoryContext& context);
  void DrawRomPropertiesTab(int sprite_id,
                            const SpriteDirectoryContext& context);
  void DrawOamReslicerTab(const zelda3::SpriteDirectoryEntry& entry);
  void DrawStateGraphTab(const zelda3::SpriteDirectoryEntry& entry,
                         const SpriteDirectoryContext& context);

  bool Matches(const zelda3::SpriteDirectoryEntry& entry) const;
  bool ShouldShowHoverDetails() const;

  std::vector<zelda3::SpriteDirectoryEntry> entries_;
  std::string directory_problem_;
  zelda3::NpcRoster npc_roster_;
  std::string roster_problem_;
  MessageContextIndex quest_context_;
  std::string code_root_;
  std::string asm_source_root_;
  std::string source_key_;

  std::shared_ptr<NotesState> notes_;

  bool placements_scanned_ = false;
  std::map<int, std::vector<SpritePlacement>> placements_;
  std::string placement_problem_;
  bool messages_scanned_ = false;
  std::map<int, std::vector<SpriteMessageLink>> message_links_;

  int selected_ = -1;
  bool scroll_to_selection_ = false;
  std::string filter_;
  bool focus_search_ = false;
  std::string subtype_filter_;
  int status_filter_ = 0;  // 0 all, then SpriteIdStatus + 1.
  bool only_with_notes_ = false;
  bool show_hover_details_ = false;
  std::string last_author_;

  // Tier 1 caches and 24-hour schedule scrubber state.
  int cached_cap_sprite_id_ = -1;
  std::string cached_cap_key_;
  zelda3::SpriteCapabilityReport cached_capabilities_;
  int schedule_hour_ = 12;
  bool schedule_filter_selected_ = false;

  // Tier 2: Vanilla ROM properties editor state.
  int rom_props_sprite_id_ = -1;
  std::string rom_props_key_;
  bool rom_props_loaded_ok_ = false;
  std::string rom_props_error_;
  zelda3::SpriteRomProperties rom_props_loaded_;
  zelda3::SpriteRomProperties rom_props_edit_;
  std::string rom_props_status_msg_;
  bool rom_props_status_error_ = false;

  // Tier 2: OAM Re-Slicer + Talk NPC Wizard state.
  zelda3::OamSliceSpec oam_spec_;
  zelda3::OamFootprintPlan oam_plan_;
  int selected_oam_entry_ = -1;
  bool oam_plan_initialized_ = false;
  SpriteTalkNpcWizard talk_npc_wizard_;

  // Tier 3A: Read-Only ASM State Graph state.
  int cached_graph_sprite_id_ = -1;
  std::string cached_graph_key_;
  zelda3::SpriteStateGraph cached_state_graph_;
  int selected_graph_state_ = -1;
  float state_graph_scroll_x_ = 0.0f;
  float state_graph_scroll_y_ = 0.0f;
  float state_graph_zoom_ = 1.0f;
};

}  // namespace editor
}  // namespace yaze

#endif  // YAZE_APP_EDITOR_SPRITE_SPRITE_DIRECTORY_VIEW_H_
