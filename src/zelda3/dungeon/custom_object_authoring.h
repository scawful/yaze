#ifndef YAZE_ZELDA3_DUNGEON_CUSTOM_OBJECT_AUTHORING_H_
#define YAZE_ZELDA3_DUNGEON_CUSTOM_OBJECT_AUTHORING_H_

#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "zelda3/dungeon/custom_object.h"

namespace yaze::zelda3 {

// Authoring support for new Oracle custom-object subtypes.
//
// Contract (Oracle Dungeons/Objects/object_handler.asm):
//   * Object 0x31 -> CustomObjectHandler, 0x32 -> CustomObjectHandler2,
//     0x54 -> SpriteObjectsDraw.
//   * The subtype index is ((obj_b2 << 2) | obj_b4): four bits, so each ID
//     addresses at most 16 subtypes through its .ObjOffset word table.
//   * A subtype exists in a built ROM only when .ObjOffset declares a
//     `dw .Label-.ObjData` entry and .ObjData holds `.Label` + `incbin
//     Data/<file>.bin`. The handler does not bounds-check the index, so an
//     undeclared subtype reads past the table.
//   * The .bin compiled into the ROM is read from
//     <code_folder>/Dungeons/Objects/Data/, not from the editor's custom
//     objects folder.

inline constexpr int kCustomObjectSubtypeCapacity = 16;
inline constexpr int kNewCustomObjectMaxTiles = 32;

// Handler label in object_handler.asm for a runtime custom-object ID, or an
// empty string for other IDs.
std::string_view CustomObjectHandlerLabel(int object_id);

// Project-relative location of the handler and its incbin folder.
std::filesystem::path CustomObjectHandlerSourcePath(
    const std::filesystem::path& code_folder);
std::filesystem::path CustomObjectSourceDataFolder(
    const std::filesystem::path& code_folder);

struct CustomObjectSourceEntry {
  int subtype = 0;
  std::string label;        // Without the leading '.'.
  std::string incbin_path;  // As written, e.g. "Data/track_LR.bin".
  std::string filename;     // Relative to Data/, e.g. "track_LR.bin".
};

// One handler's declared subtype table plus the formatting needed to append
// one entry in the same style.
struct CustomObjectSourceTable {
  int object_id = 0;
  std::string handler;
  std::vector<CustomObjectSourceEntry> entries;
  size_t offset_insert_pos = 0;  // Byte offset after the last `dw` line.
  size_t data_insert_pos = 0;    // Byte offset after the last `incbin` line.
  std::string offset_indent;
  std::string label_indent;
  std::string incbin_indent;
  std::string incbin_prefix = "Data/";
  int comment_column = -1;  // Column of ';' in the last `dw` line, or -1.
  bool comment_decimal = false;
  std::string newline = "\n";
};

struct CustomObjectSourceTables {
  std::vector<CustomObjectSourceTable> tables;

  const CustomObjectSourceTable* Find(int object_id) const;
};

// Strict parser for the three custom-object handler tables. Any line inside a
// .ObjOffset or .ObjData section that is not an entry, label, incbin, blank or
// comment line is an error, so an unrecognized shape is never patched.
absl::StatusOr<CustomObjectSourceTables> ParseCustomObjectHandlerSource(
    std::string_view asm_text);

struct CustomObjectNames {
  std::string filename;  // snake_case + ".bin"
  std::string label;     // PascalCase
};

// Converts a user-entered name ("Crystal Pillar", "crystal_pillar.bin") into
// a filename and an assembler label. Rejects names that start with a digit,
// contain no letters, or exceed 48 characters.
absl::StatusOr<CustomObjectNames> MakeCustomObjectNames(
    std::string_view display_name);
std::string CustomObjectLabelFromFilename(std::string_view filename);

enum class CustomObjectSlotState {
  kSourceAndMapping,  // Declared in object_handler.asm and mapped in yaze.
  kSourceOnly,        // Declared in source; yaze mapping is shorter.
  kMappingOnly,       // Mapped in yaze; source not added yet (pending).
};

struct CustomObjectSlotOccupant {
  int subtype = 0;
  std::string filename;
  std::string label;  // Source label, or derived label when mapping-only.
  CustomObjectSlotState state = CustomObjectSlotState::kSourceAndMapping;
};

struct CustomObjectSlotReport {
  int object_id = 0;
  int capacity = kCustomObjectSubtypeCapacity;
  int source_count = 0;
  int mapping_count = 0;
  bool source_known = false;
  std::vector<CustomObjectSlotOccupant> occupants;
  std::optional<int> next_free;
  std::string full_reason;  // Set when next_free is empty.
};

// `source` may be null when the project has no readable code folder.
CustomObjectSlotReport BuildCustomObjectSlotReport(
    int object_id, const CustomObjectSourceTable* source,
    const std::vector<std::string>& effective_mapping);

// Explains what raising a full ID's capacity would require. Used by the
// dialog and the report when no subtype is free.
std::string CustomObjectExpansionNote(int object_id);

// A blank object of width x height zero words (transparent, no-op tiles in
// the Oracle runtime). Both dimensions must be 1..kNewCustomObjectMaxTiles.
absl::StatusOr<CustomObject> MakeBlankCustomObject(int width, int height);

// Writes a brand-new .bin. Never replaces an existing file: if the target
// exists (including a dangling symlink) the call fails with AlreadyExists and
// names the file. The write is no-clobber atomic (temporary file + hard link)
// and is decoded after readback. Returns the created path.
absl::StatusOr<std::filesystem::path> CreateCustomObjectFile(
    const std::string& custom_objects_folder, const std::string& filename,
    const std::vector<uint8_t>& bytes);

// Returns the yaze filename list after appending `filename` at `subtype`.
// When `source` is known the current mapping must agree with it on every
// shared index; a shorter mapping is first extended with source filenames.
absl::StatusOr<std::vector<std::string>> ExtendCustomObjectMapping(
    const std::vector<std::string>& effective_mapping,
    const CustomObjectSourceTable* source, int subtype,
    const std::string& filename);

// One "New custom object" request from the editor. `source` may be null when
// the project has no readable object_handler.asm.
struct NewCustomObjectRequest {
  std::string custom_objects_folder;
  int object_id = 0;
  std::string display_name;
  std::vector<uint8_t> bytes;  // Encoded .bin payload (blank or a copy).
  const CustomObjectSourceTable* source = nullptr;
  std::vector<std::string> effective_mapping;
};

struct NewCustomObjectResult {
  int subtype = 0;
  CustomObjectNames names;
  std::filesystem::path path;
  std::vector<std::string> mapping;  // The committed [custom_objects] list.
};

// Creates the .bin at the next free subtype, then hands the extended mapping
// to `commit_mapping` (the project write). Refuses before any write when the
// ID is full, the name collides with a source label or mapped file, or the
// file exists. If the commit fails, the just-created .bin is removed so a
// failed create leaves no file behind.
absl::StatusOr<NewCustomObjectResult> CreateNewCustomObject(
    const NewCustomObjectRequest& request,
    const std::function<absl::Status(const std::vector<std::string>&)>&
        commit_mapping);

struct CustomObjectSourcePatch {
  int object_id = 0;
  int subtype = 0;
  std::string label;
  std::string filename;
  std::string offset_line;  // Exact `dw` line, without newline.
  std::string data_lines;   // Exact label + incbin lines, newline-joined.
  std::string patched_text;
};

// Plans the object_handler.asm edit that declares `subtype`. The subtype must
// be the next undeclared index and below the 16-entry capacity.
absl::StatusOr<CustomObjectSourcePatch> PlanCustomObjectSourcePatch(
    std::string_view asm_text, int object_id, int subtype,
    std::string_view filename, std::string_view label);

struct CustomObjectSourceApplyRequest {
  std::filesystem::path code_folder;
  int object_id = 0;
  int subtype = 0;
  std::string filename;
  std::string label;
  std::vector<uint8_t> asset_bytes;  // Copied to Data/<filename>.
};

struct CustomObjectSourceApplyResult {
  std::filesystem::path handler_path;
  std::filesystem::path data_path;
  bool data_created = false;
  CustomObjectSourcePatch patch;
};

// Writes the planned handler edit and the Data/<filename> copy as one
// rollback-protected source publication. An existing Data file with different
// bytes is refused and named; identical bytes are kept as a guard.
absl::StatusOr<CustomObjectSourceApplyResult> ApplyCustomObjectSourcePatch(
    const CustomObjectSourceApplyRequest& request);

// Reads <code_folder>/Dungeons/Objects/object_handler.asm. When that file
// only names CustomObjectHandler3, also reads Dungeons/d3_prison_objects.asm.
absl::StatusOr<CustomObjectSourceTables> LoadCustomObjectHandlerSource(
    const std::filesystem::path& code_folder);

// Admit project-declared subtypes into the active custom-object context.
void SyncCustomObjectSourceSlots(CustomObjectManager& manager,
                                 const std::filesystem::path& code_folder);

// Filenames declared by source for one ID, in subtype order.
std::vector<std::string> CustomObjectSourceFilenames(
    const CustomObjectSourceTable& table);

void SyncSourceDeclaredSlots(CustomObjectManager& manager,
                             const std::filesystem::path& code_folder);

}  // namespace yaze::zelda3

#endif  // YAZE_ZELDA3_DUNGEON_CUSTOM_OBJECT_AUTHORING_H_
