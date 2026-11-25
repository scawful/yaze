#ifndef YAZE_ZELDA3_SPRITE_SPRITE_STATE_GRAPH_H_
#define YAZE_ZELDA3_SPRITE_SPRITE_STATE_GRAPH_H_

#include <filesystem>
#include <string>
#include <vector>

#include "zelda3/sprite/sprite_directory.h"

namespace yaze::zelda3 {

struct SpriteAsmSource {
  std::string path;
  std::string text;
};

struct SpriteAnimationMacroHint {
  int frame_start = 0;
  int frame_end = 0;
  int frame_speed = 0;
};

struct SpriteStateNode {
  int state_index = 0;
  std::string label;
  std::string table_name;
  std::string source_file;
  int start_line = 0;
  int end_line = 0;
  std::string asm_snippet;
  std::vector<int> message_ids;
  std::vector<SpriteAnimationMacroHint> animations;
  std::vector<std::string> helper_badges;
  float pos_x = 0.0f;
  float pos_y = 0.0f;
};

struct SpriteStateTransition {
  int from_state = 0;
  int to_state = 0;
  std::string trigger_label;
  int source_line = 0;
  bool is_self_loop = false;
  bool is_back_edge = false;
};

struct SpriteStateGraph {
  int sprite_id = 0;
  std::string dispatch_register = "SprAction";
  std::vector<std::string> scanned_files;
  std::vector<std::string> unreadable_files;
  std::vector<SpriteStateNode> nodes;
  std::vector<SpriteStateTransition> edges;
  std::vector<std::string> warnings;

  const SpriteStateNode* FindNode(int state_index) const;
  bool empty() const { return nodes.empty(); }
};

// Strictly read-only static parser over in-memory sprite ASM sources.
SpriteStateGraph ParseSpriteStateGraphFromSources(
    int sprite_id, const std::vector<SpriteAsmSource>& sources);

// Strictly read-only loader over `entry.source_paths` under `source_root`.
SpriteStateGraph LoadSpriteStateGraphForEntry(
    const SpriteDirectoryEntry& entry,
    const std::filesystem::path& source_root);

// Computes deterministic layered coordinates (pos_x, pos_y) and marks
// back-edges / self-loops for `graph`.
void ComputeStateGraphLayout(SpriteStateGraph& graph);

}  // namespace yaze::zelda3

#endif  // YAZE_ZELDA3_SPRITE_SPRITE_STATE_GRAPH_H_
