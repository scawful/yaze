#ifndef YAZE_HACKS_ORACLE_DUNGEON_OBJECT_LABEL_H_
#define YAZE_HACKS_ORACLE_DUNGEON_OBJECT_LABEL_H_

#include <filesystem>
#include <string>

#include "core/project.h"
#include "core/source_artifact_publisher.h"
#include "rom/rom.h"
#include "zelda3/dungeon/room_object.h"

namespace yaze::zelda3 {

struct DungeonObjectLabel {
  std::string name;
  const char* source = "vanilla_object_catalog";
  const char* interaction = nullptr;
};

namespace oracle {

// A compiled cartridge can be reviewed without any project. Check the actual
// $01:EB8C long jump and the two routines it depends on, not the four art words.
// $73:E1A9..E214 covers ShouldResumeCell and CellKeyBlockGate, including both
// vanilla exits. Unknown code revisions retain the catalog name.
inline bool HasCompiledKeyBlock(const Rom& rom) {
  const auto& data = rom.vector();
  if (data.size() < 0x39E215 || data[0xEB8C] != 0x5C)
    return false;
  const auto* bytes = reinterpret_cast<const char*>(data.data());
  std::string hook(bytes + 0xEB8C, 4);
  hook.append(bytes + 0x39E1A9, 0x39E215 - 0x39E1A9);
  return core::ComputeSourceArtifactSha256(hook) ==
         "c919410005e40076f0706c108adeb8f61ee9dfea03aab17052e0156c4bf5e54c";
}

inline bool IsEditableOracleRom(const project::YazeProject* project,
                                const Rom& rom) {
  if (!project || !project->IsOracleCompatible() ||
      project->rom_filename.empty() || rom.filename().empty())
    return false;
  const auto expected = project->GetAbsolutePath(project->rom_filename);
  if (expected == rom.filename())
    return true;
  std::error_code ec;
  return std::filesystem::equivalent(expected, rom.filename(), ec);
}

}  // namespace oracle

// The editable ROM still has vanilla code until Build. A project bound to
// another input cannot supply its gameplay labels to an unrelated ROM.
inline DungeonObjectLabel ResolveDungeonObjectLabel(
    int object_id, int room_id, const project::YazeProject* project,
    const Rom* rom) {
  if (object_id == 0xF98 && rom) {
    const bool compiled = oracle::HasCompiledKeyBlock(*rom);
    if (compiled || oracle::IsEditableOracleRom(project, *rom)) {
      return {"Small Key Block",
              compiled ? "oracle_compiled_keyblock" : "oracle_project_keyblock",
              room_id == 0x65
                  ? "Approach from above or below with a Small Key. During an "
                    "unfinished D3 capture, the cell stays locked and spends "
                    "no key."
                  : "Approach from above or below with a Small Key."};
    }
  }
  return {GetObjectName(object_id)};
}

}  // namespace yaze::zelda3

#endif  // YAZE_HACKS_ORACLE_DUNGEON_OBJECT_LABEL_H_
