#ifndef YAZE_APP_EDITOR_AGENT_PLAY_CATALOG_H_
#define YAZE_APP_EDITOR_AGENT_PLAY_CATALOG_H_

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace yaze::editor {

// Shared with Desktop Mesen2-OOS (OraclePlayCatalog) and Android
// (CheckpointData + PlayFeedback). Source files are Oracle
// Data/debug/checkpoints.json and warps.json. Feedback that names a jump
// uses yaze.review_board_feedback.v2, which collect_feedback.py already
// returns inside each history entry.
inline constexpr std::string_view kPlayCheckpointsSchema =
    "oracle-debug-checkpoints/1";
inline constexpr std::string_view kPlayWarpsSchema = "oracle-debug-warps/1";
inline constexpr std::string_view kPlaySourceYaze = "yaze";
inline constexpr std::string_view kPlaySourceDesktop = "mesen-desktop";
inline constexpr std::string_view kPlaySourceAndroid = "mesen-android";

struct PlayWrite {
  uint32_t addr = 0;
  std::string op;  // value | set_bits | clear_bits
  int operand = 0;
  std::string name;
};

// One story checkpoint, entrance, or overworld area from the shared JSON.
// `method` is reload, area, or unsupported. WarpPokes are the absolute bytes
// a player jump writes after the story chain. House-cache entrances and
// special areas ($80+) stay unsupported: those paths need a live ROM check.
struct PlayJump {
  std::string kind;  // checkpoint | warp-entrance | warp-area
  std::string id;
  std::string label;
  std::vector<std::string> chain;  // oldest first, checkpoints only
  std::vector<PlayWrite> story_writes;
  std::vector<PlayWrite> warp_pokes;
  std::string method;
  std::string reason;
  bool todo = false;

  bool unsupported() const { return method == "unsupported" || todo; }
};

struct PlayContext {
  std::string source;
  std::string kind;
  std::string id;
  std::string label;
  std::string savestate;

  bool empty() const {
    return source.empty() && kind.empty() && id.empty() && label.empty() &&
           savestate.empty();
  }

  bool operator==(const PlayContext& rhs) const = default;
};

struct PlayCatalog {
  std::vector<PlayJump> checkpoints;
  std::vector<PlayJump> entrances;
  std::vector<PlayJump> areas;
  std::string error;
  std::vector<std::string> warnings;
};

PlayCatalog ParsePlayCatalog(std::string_view checkpoints_json,
                             std::string_view warps_json);

const PlayJump* FindPlayJump(const PlayCatalog& catalog, std::string_view kind,
                             std::string_view id);

// current is the byte already in WRAM. Returns the byte to store, or -1 when
// `op` is not value, set_bits, or clear_bits.
int ApplyPlayWrite(int current, std::string_view op, int operand);

// Inverse checksum used when a checkpoint copies $7EF000-$7EF4FF into the
// active SRAM slot. `block` is 0x500 bytes. Returns the 16-bit inverse and
// stores it at offset $4FE. Returns 0 when the buffer is shorter.
uint16_t StampSaveChecksum(uint8_t* block, size_t size);

}  // namespace yaze::editor

#endif  // YAZE_APP_EDITOR_AGENT_PLAY_CATALOG_H_
