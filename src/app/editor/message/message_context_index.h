#ifndef YAZE_APP_EDITOR_MESSAGE_MESSAGE_CONTEXT_INDEX_H_
#define YAZE_APP_EDITOR_MESSAGE_MESSAGE_CONTEXT_INDEX_H_

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <map>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "zelda3/dungeon/dungeon_room_layout.h"

namespace yaze::editor {

// Where a message ID is used. ASM kinds come from the project's source tree;
// ROM kinds come from the vanilla lookup tables; JSON kinds come from optional
// project metadata files (NPC roster, quest tracker, story event graph).
enum class MessageRefKind {
  kSprite,      // A/Y loaded, then a JSL to a sprite message routine.
  kCode,        // A direct write of the message ID to $1CF0.
  kTable,       // A "dw" entry under a label whose name says msg/message.
  kDefine,      // A !define whose name says msg/message.
  kSign,        // Overworld sign table, indexed by area.
  kTelepathy,   // Dungeon telepathic tile table, indexed by room.
  kItem,        // Item receipt text table, indexed by receipt item.
  kNpcRoster,   // NPC roster metadata (Data/npcs/npc_roster.json).
  kQuest,       // Quest tracker metadata (Data/npcs/quest_tracker.json).
  kStoryEvent,  // Story event graph metadata (Data/planning/story_events.json).
};
const char* MessageRefKindName(MessageRefKind kind);

struct MessageReference {
  int message_id = -1;
  MessageRefKind kind = MessageRefKind::kSprite;
  // Repo-relative ASM/JSON path, or the ROM table name.
  std::string file;
  // 1-based line for ASM refs; 0 for ROM tables and JSON sources.
  int line = 0;
  // PC offset of the ROM table; 0 for ASM and JSON refs.
  uint32_t rom_offset = 0;
  // Enclosing top-level label (plus local table label), define name, or title.
  std::string routine;
  // Call target, macro name, table description, stage label, or event title.
  std::string detail;
  std::string source_line;
  std::string comment;
  // From the file's "!SPRID = ..." line or NPC roster metadata, when present.
  int sprite_id = -1;
  std::string sprite_expr;
  // Area ($8A) and room ($A0) checks or JSON location links.
  std::vector<int> overworld_areas;
  std::vector<int> rooms;
  // Table entry indices: area, room or receipt item for ROM tables, entry
  // position for ASM tables.
  std::vector<int> indices;
  // Plain-language SRAM checks or story flags.
  std::vector<std::string> gates;
  // The code loaded only the low byte; the high byte is assumed to be 0.
  bool high_byte_assumed = false;

  // Structured metadata for JSON-backed references.
  std::string npc_id;
  std::string npc_label;
  std::string npc_role;
  int subtype = -1;
  int trade_step = -1;
  std::string trade_step_label;

  std::string quest_id;
  std::string quest_label;
  std::string quest_category;
  std::string stage_label;
  std::vector<std::string> required_items;

  std::string event_id;
  std::string event_name;
  std::vector<std::string> scripts;

  bool from_rom() const {
    return kind == MessageRefKind::kSign ||
           kind == MessageRefKind::kTelepathy || kind == MessageRefKind::kItem;
  }
  bool from_json() const {
    return kind == MessageRefKind::kNpcRoster ||
           kind == MessageRefKind::kQuest ||
           kind == MessageRefKind::kStoryEvent;
  }
  // "path:line" for ASM refs, "table @ PC 0x......" for ROM refs, "path" for
  // JSON refs.
  std::string Location() const;
};

struct MessageRegistryEntry {
  int start = 0;
  int end = 0;
  std::string owner;
  std::string status;
  std::string purpose;
  std::string expected_content;

  bool IsPlaceholderStatus() const {
    return status == "reserved-placeholder" ||
           status == "reservation-disputed" || status == "unallocated" ||
           expected_content == "placeholder";
  }
};

struct QuestStageSummary {
  std::string stage_id;
  std::string label;
  std::string npc_id;
  int sprite_id = -1;
  std::string location_kind;  // "ow" or "room"
  int location_id = -1;
  std::string sram_symbol;
  std::string sram_address;
  std::string sram_bit_const;
  std::string sets_flag;  // Only the flag explicitly written by this stage.
  std::vector<std::string> required_flags;
  std::string grants_item;
  std::vector<std::string> required_items;
  std::vector<int> message_ids;
};

struct QuestSummary {
  std::string quest_id;
  std::string label;
  std::string category;
  std::string status;
  std::string sram_symbol;
  std::string sram_address;
  std::string bitmask;
  std::string notes;
  std::vector<QuestStageSummary> stages;
};

struct AsmSourceFile {
  std::string path;  // Repo-relative, forward slashes.
  std::string text;
};

struct MessageRomTableSpec {
  MessageRefKind kind = MessageRefKind::kSign;
  std::string name;
  uint32_t pc_offset = 0;
  int count = 0;
  int index_base = 0;
};

// The vanilla sign, telepathic tile and item receipt tables. With
// `expanded_overworld_signs`, signs come from the ZSCustomOverworld table.
std::vector<MessageRomTableSpec> DefaultMessageRomTables(
    bool expanded_overworld_signs);
std::vector<MessageRomTableSpec> DefaultMessageRomTables(
    bool expanded_overworld_signs,
    const zelda3::DungeonRoomLayout& room_layout);

class MessageContextIndex {
 public:
  void Clear();
  // IDs above `max_message_id` are ignored.
  void set_max_message_id(int max_id) { max_message_id_ = max_id; }
  void AddAsmSources(const std::vector<AsmSourceFile>& files);
  void AddRomTables(const uint8_t* data, size_t size,
                    const std::vector<MessageRomTableSpec>& tables);

  // Optional JSON metadata sources. Invalid or empty payloads are ignored
  // gracefully so non-hack / vanilla ROMs never fail.
  void AddNpcRosterJson(
      std::string_view json_text,
      std::string_view source_path = "Data/npcs/npc_roster.json");
  void AddQuestTrackerJson(
      std::string_view json_text,
      std::string_view source_path = "Data/npcs/quest_tracker.json");
  void AddStoryEventsJson(
      std::string_view json_text,
      std::string_view source_path = "Data/planning/story_events.json");
  void AddMessageRegistryJson(std::string_view json_text);

  void LoadNpcRosterFile(
      const std::filesystem::path& path,
      std::string_view source_path = "Data/npcs/npc_roster.json");
  void LoadQuestTrackerFile(
      const std::filesystem::path& path,
      std::string_view source_path = "Data/npcs/quest_tracker.json");
  void LoadStoryEventsFile(
      const std::filesystem::path& path,
      std::string_view source_path = "Data/planning/story_events.json");
  void LoadMessageRegistryFile(const std::filesystem::path& path);
  // Loads all optional Data/ JSON metadata files from `code_root` when present.
  void LoadProjectDataFiles(const std::filesystem::path& code_root);

  std::vector<const MessageReference*> ReferencesFor(int message_id) const;
  const std::vector<MessageReference>& references() const { return refs_; }
  size_t file_count() const { return file_count_; }

  const MessageRegistryEntry* RegistryEntryFor(int display_id) const;
  const std::map<int, MessageRegistryEntry>& registry_entries() const {
    return registry_by_id_;
  }

  // Fast reverse lookups across ASM, ROM tables, NPC roster, quests & story.
  std::vector<int> MessagesForArea(int area_id) const;
  std::vector<int> MessagesForRoom(int room_id) const;
  std::vector<int> MessagesForSprite(int sprite_id) const;
  std::vector<const QuestSummary*> QuestsForNpc(std::string_view npc_id) const;
  std::vector<const QuestSummary*> QuestsForSprite(int sprite_id) const;
  const std::vector<QuestSummary>& quests() const { return quests_; }

  // Combined speaker, NPC, quest, story event, area/room labels, and registry
  // owner/purpose string for context-aware message search.
  std::string SearchableSummaryFor(int message_id) const;

  bool HasSpriteOrNpcRef(int message_id) const;
  bool HasQuestOrStoryRef(int message_id) const;
  bool HasAnyRef(int message_id) const;
  bool IsRegistryPlaceholder(int message_id) const;

 private:
  void Add(MessageReference ref);
  void IndexReferenceReverseLookups(const MessageReference& ref);
  void BackfillQuestSpriteLinks();

  std::vector<MessageReference> refs_;
  std::multimap<int, size_t> by_id_;
  std::unordered_map<int, std::vector<int>> by_area_;
  std::unordered_map<int, std::vector<int>> by_room_;
  std::unordered_map<int, std::vector<int>> by_sprite_;
  std::map<int, MessageRegistryEntry> registry_by_id_;
  std::vector<MessageRegistryEntry> registry_ranges_;
  std::vector<QuestSummary> quests_;
  std::unordered_map<std::string, size_t> quest_index_by_id_;
  std::unordered_map<std::string, int> npc_to_sprite_;
  std::unordered_map<std::string, std::vector<std::string>> npc_quest_ids_;
  mutable std::unordered_map<int, std::string> searchable_summary_cache_;
  size_t file_count_ = 0;
  int max_message_id_ = 0x0FFF;
};

// Every *.asm file under `root`, skipping hidden and build directories.
std::vector<AsmSourceFile> CollectAsmSources(const std::filesystem::path& root);

// Per-message reviewer notes kept beside the canonical message source as
// message_notes.json: {"format":"yaze-message-notes","version":1,
// "notes":{"0x00AD":"..."}}.
inline constexpr char kMessageNotesFileName[] = "message_notes.json";
absl::StatusOr<std::map<int, std::string>> ParseMessageNotes(
    std::string_view json_text);
std::string SerializeMessageNotes(const std::map<int, std::string>& notes);
// A missing file reads as no notes. Writes go through a temp file and rename.
absl::StatusOr<std::map<int, std::string>> LoadMessageNotesFile(
    const std::filesystem::path& path);
absl::Status SaveMessageNotesFile(const std::filesystem::path& path,
                                  const std::map<int, std::string>& notes);

}  // namespace yaze::editor

#endif  // YAZE_APP_EDITOR_MESSAGE_MESSAGE_CONTEXT_INDEX_H_
