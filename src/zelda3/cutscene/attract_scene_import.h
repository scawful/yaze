#ifndef YAZE_ZELDA3_CUTSCENE_ATTRACT_SCENE_IMPORT_H_
#define YAZE_ZELDA3_CUTSCENE_ATTRACT_SCENE_IMPORT_H_

#include <string>
#include <vector>

#include "absl/status/statusor.h"
#include "zelda3/cutscene/attract_scene.h"

namespace yaze::zelda3 {

// Text of the three Oracle of Secrets sources the attract cards live in today.
struct AttractImportSources {
  std::string cast_json;           // Dungeons/Data/attract_royal_cast.json
  std::string royal_scenes_asm;    // Dungeons/attract_royal_scenes.asm
  std::string attract_scenes_asm;  // Dungeons/attract_scenes.asm
};

enum class AttractImportNoteKind {
  // A value that was code (a table, an immediate or a compare-and-branch
  // special case) and is now a document field.
  kFromCode,
  // A value the card depends on that the document does not hold.
  kNotImported,
  // Two sources disagree; the note says which one the document uses.
  kMismatch,
};

const char* AttractImportNoteKindName(AttractImportNoteKind kind);

struct AttractImportNote {
  AttractImportNoteKind kind = AttractImportNoteKind::kFromCode;
  std::string text;
};

struct AttractImportResult {
  AttractSceneSet set;
  std::vector<AttractImportNote> notes;
};

// Builds a scene set from the current sources. Text only: no ROM and no
// assembler. Fails when a table or routine the cards need is missing, and
// names what was not found.
absl::StatusOr<AttractImportResult> ImportAttractScenes(
    const AttractImportSources& sources);

}  // namespace yaze::zelda3

#endif  // YAZE_ZELDA3_CUTSCENE_ATTRACT_SCENE_IMPORT_H_
