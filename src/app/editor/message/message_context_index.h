#ifndef YAZE_APP_EDITOR_MESSAGE_MESSAGE_CONTEXT_INDEX_H_
#define YAZE_APP_EDITOR_MESSAGE_MESSAGE_CONTEXT_INDEX_H_

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <map>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "zelda3/dungeon/dungeon_room_layout.h"

namespace yaze::editor {

// Where a message ID is used. ASM kinds come from the project's source tree;
// ROM kinds come from the vanilla lookup tables.
enum class MessageRefKind {
  kSprite,     // A/Y loaded, then a JSL to a sprite message routine.
  kCode,       // A direct write of the message ID to $1CF0.
  kTable,      // A "dw" entry under a label whose name says msg/message.
  kDefine,     // A !define whose name says msg/message.
  kSign,       // Overworld sign table, indexed by area.
  kTelepathy,  // Dungeon telepathic tile table, indexed by room.
  kItem,       // Item receipt text table, indexed by receipt item.
};
const char* MessageRefKindName(MessageRefKind kind);

struct MessageReference {
  int message_id = -1;
  MessageRefKind kind = MessageRefKind::kSprite;
  // Repo-relative ASM path, or the ROM table name.
  std::string file;
  // 1-based line for ASM refs; 0 for ROM tables.
  int line = 0;
  // PC offset of the ROM table; 0 for ASM refs.
  uint32_t rom_offset = 0;
  // Enclosing top-level label (plus local table label), or the define name.
  std::string routine;
  // Call target, macro name, or table description.
  std::string detail;
  std::string source_line;
  std::string comment;
  // From the file's "!SPRID = ..." line, when present.
  int sprite_id = -1;
  std::string sprite_expr;
  // Area ($8A) and room ($A0) checks seen before the ref in its routine.
  std::vector<int> overworld_areas;
  std::vector<int> rooms;
  // Table entry indices: area, room or receipt item for ROM tables, entry
  // position for ASM tables.
  std::vector<int> indices;
  // Plain-language SRAM checks seen before the ref in its routine.
  std::vector<std::string> gates;
  // The code loaded only the low byte; the high byte is assumed to be 0.
  bool high_byte_assumed = false;

  bool from_rom() const { return line == 0; }
  // "path:line" for ASM refs, "table @ PC 0x......" for ROM refs.
  std::string Location() const;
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

  std::vector<const MessageReference*> ReferencesFor(int message_id) const;
  const std::vector<MessageReference>& references() const { return refs_; }
  size_t file_count() const { return file_count_; }

 private:
  void Add(MessageReference ref);

  std::vector<MessageReference> refs_;
  std::multimap<int, size_t> by_id_;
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
