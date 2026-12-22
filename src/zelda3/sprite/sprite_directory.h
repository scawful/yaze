#ifndef YAZE_ZELDA3_SPRITE_SPRITE_DIRECTORY_H_
#define YAZE_ZELDA3_SPRITE_SPRITE_DIRECTORY_H_

#include <array>
#include <filesystem>
#include <map>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"

namespace yaze::zelda3 {

// One list of every sprite ID $00-$FF. A project's sprite catalog
// (format "oracle_sprite_catalog_v1") marks which IDs it replaces and adds
// the subtype variants it uses. Metadata only: no ROM reads or writes.

enum class SpriteIdStatus {
  kVanilla,     // No project code for this ID.
  kOverridden,  // Project code replaces a sprite the base game uses.
  kNew,         // Project code on an ID the base game leaves empty or unused.
};

const char* SpriteIdStatusName(SpriteIdStatus status);

struct SpriteDirectoryVariant {
  int subtype = 0;
  std::string label;          // display_label
  std::string subtype_const;  // e.g. "!Sub_Portal_Auto"
  std::string world_scope;
  std::string room_scope;
  std::string notes;
  std::string placement_notes;
  bool concrete_subtype = true;
};

struct SpriteDirectoryEntry {
  // Optional project-authored roles for overworld records. Coordinates are
  // local Tile16 units. A map-wide role has no position constraint.
  struct OverworldRole {
    int map, x, y, subtype;
  };
  int id = 0;
  std::string vanilla_name;  // Base-game name without the "XX " prefix.
  std::string project_name;  // Project label; empty for kVanilla.
  SpriteIdStatus status = SpriteIdStatus::kVanilla;
  std::string group;
  std::vector<std::string> source_paths;
  std::vector<std::string> asm_names;
  std::vector<SpriteDirectoryVariant> variants;
  std::vector<OverworldRole> overworld_roles;

  // Never guess a variant from a default-initialized subtype byte.
  const SpriteDirectoryVariant* OverworldVariant(int map, int x, int y) const;
  std::string VariantSummary(bool dungeon) const;

  // Project name when there is one, else the vanilla name, else "Unused".
  std::string DisplayName() const;
};

// Parses an oracle_sprite_catalog_v1 document into project entries keyed by
// sprite ID. Status is left as kOverridden; BuildSpriteDirectory decides.
absl::StatusOr<std::map<int, SpriteDirectoryEntry>> ParseProjectSpriteCatalog(
    std::string_view json_text);

// A missing file reads as an empty project catalog.
absl::StatusOr<std::map<int, SpriteDirectoryEntry>> LoadProjectSpriteCatalog(
    const std::filesystem::path& path);

// Strips the "XX " prefix from a kSpriteDefaultNames entry and closes the
// unbalanced parentheses those names carry ("Pull Switch (good").
std::string CleanVanillaSpriteName(std::string_view raw_name);

// True when the base game ships no sprite on this ID: a bare name or one
// marked unused.
bool IsUnusedVanillaSpriteName(std::string_view clean_name);

// 256 entries in ID order. `vanilla_names` are raw kSpriteDefaultNames rows.
std::vector<SpriteDirectoryEntry> BuildSpriteDirectory(
    const std::array<std::string, 256>& vanilla_names,
    const std::map<int, SpriteDirectoryEntry>& project_entries);

// Same, using zelda3::kSpriteDefaultNames.
std::vector<SpriteDirectoryEntry> BuildSpriteDirectory(
    const std::map<int, SpriteDirectoryEntry>& project_entries);

// Where a project keeps its sprite catalog, relative to its code folder.
inline constexpr char kProjectSpriteCatalogPath[] = "Data/sprite_catalog.json";
inline constexpr char kProjectNpcRosterPath[] = "Data/npcs/npc_roster.json";

struct NpcTradeStepSpec {
  int step = 0;
  std::string hex;
  std::string key;
  std::string const_name;
  std::string label;
};

struct NpcScheduleEntry {
  std::string area;
  int start_hour = 0;
  int end_hour = 0;
  std::string flags_req;
  int facing = 0;
  std::string x;
  std::string y;
};

struct NpcRosterEntry {
  std::string npc_id;
  std::string label;
  int sprite_id = -1;
  int subtype = -1;
  std::string subtype_hex;
  std::string subtype_const;
  bool active = false;
  int pack_id = -1;
  std::string asset_id;
  std::string editable_png;
  std::string compiled_4bpp;
  std::string bank;
  std::string donor_source;
  int width_px = 0;
  int height_px = 0;
  int oam_slots = 0;
  std::string npc_role;
  int trade_step = -1;
  int trade_give_step = -1;
  std::vector<int> message_ids;
  std::vector<NpcScheduleEntry> schedule;
  std::string notes;
};

struct NpcRoster {
  int schema_version = 0;
  std::string default_palette;
  std::string default_palette_rom_pc;
  int default_sprite_id = -1;
  std::vector<NpcTradeStepSpec> trade_steps;
  std::vector<NpcRosterEntry> npcs;

  bool empty() const { return npcs.empty() && trade_steps.empty(); }
  // Looks up a step's human label from `trade_steps`; empty when undeclared.
  std::string TradeStepLabel(int step) const;
  std::vector<const NpcRosterEntry*> NpcsForSprite(int sprite_id) const;
};

absl::StatusOr<NpcRoster> ParseProjectNpcRoster(std::string_view json_text);
absl::StatusOr<NpcRoster> LoadProjectNpcRoster(
    const std::filesystem::path& path);
NpcRoster LoadNpcRosterForCodeRoot(const std::filesystem::path& code_root,
                                   std::string* problem = nullptr);

// The full directory for a project code folder. An empty `code_root`, a
// missing catalog or a bad one gives the vanilla list; `problem` (optional)
// then says why the catalog was not used.
std::vector<SpriteDirectoryEntry> LoadSpriteDirectoryForCodeRoot(
    const std::filesystem::path& code_root, std::string* problem = nullptr);

// ---------------------------------------------------------------------------
// Sprite notes and ideas, kept beside the project's message source as
// sprite_notes.json so dialogue reviewers can share them:
// {"format":"yaze-sprite-notes","version":1,
//  "sprites":{"0x73":{"note":"...","ideas":[{"kind":"hint","title":"...",
//   "text":"...","message_id":"0x0234","author":"..."}]}}}

inline constexpr char kSpriteNotesFileName[] = "sprite_notes.json";

enum class SpriteIdeaKind { kHintNpc, kQuestNpc, kOther };

const char* SpriteIdeaKindName(SpriteIdeaKind kind);   // "hint"/"quest"/"other"
const char* SpriteIdeaKindLabel(SpriteIdeaKind kind);  // "Hint NPC" ...

struct SpriteIdea {
  SpriteIdeaKind kind = SpriteIdeaKind::kOther;
  std::string title;
  std::string text;
  std::string author;
  int message_id = -1;  // Message drafted for this idea; -1 = none yet.
};

struct SpriteNotes {
  std::string note;
  std::vector<SpriteIdea> ideas;

  bool empty() const { return note.empty() && ideas.empty(); }
};

using SpriteNotesMap = std::map<int, SpriteNotes>;

absl::StatusOr<SpriteNotesMap> ParseSpriteNotes(std::string_view json_text);
std::string SerializeSpriteNotes(const SpriteNotesMap& notes);

// A missing file reads as no notes. Writes go through a temp file and rename.
absl::StatusOr<SpriteNotesMap> LoadSpriteNotesFile(
    const std::filesystem::path& path);
absl::Status SaveSpriteNotesFile(const std::filesystem::path& path,
                                 const SpriteNotesMap& notes);

}  // namespace yaze::zelda3

#endif  // YAZE_ZELDA3_SPRITE_SPRITE_DIRECTORY_H_
