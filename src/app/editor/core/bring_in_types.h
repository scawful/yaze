#ifndef YAZE_APP_EDITOR_CORE_BRING_IN_TYPES_H
#define YAZE_APP_EDITOR_CORE_BRING_IN_TYPES_H

#include <array>
#include <cstddef>
#include <cstdint>

#include "absl/status/status.h"

namespace yaze::editor {

// Shared by the room and map halves of "Bring in changes".

// Who changed one part (sprites, doors, tiles, ...) since the common base.
enum class BringInPartState : uint8_t {
  kSame,       // Theirs did not change it, or everybody agrees.
  kTheirs,     // Only theirs changed it: safe to bring in.
  kMine,       // Only mine changed it: stays as it is.
  kBroughtIn,  // Mine already equals their change.
  kConflict,   // Both changed it differently: needs an explicit choice.
};

enum class BringInPartChoice : uint8_t { kDefault, kMine, kTheirs };

// One whole room or map.
enum class BringInState : uint8_t {
  kReady,        // Only theirs changed it, or every conflict has a choice.
  kConflict,     // Both changed the same part and nobody chose yet.
  kBroughtIn,    // The open copy already has everything it can take.
  kKeptMine,     // The user turned the rest down.
  kUnsupported,  // Nothing here can be brought in; `reason` says why.
};

struct BringInAllResult {
  int brought_in = 0;
  int conflicts = 0;    // Left alone: they need a choice.
  absl::Status status;  // First refusal, if any. Earlier ones stay in.
};

// Their change is not in the open copy yet.
inline bool IsPending(BringInPartState state) {
  return state == BringInPartState::kTheirs ||
         state == BringInPartState::kConflict;
}

// The state of a whole room or map from its parts. A blocked part can't be
// brought in whatever was chosen.
template <size_t N>
BringInState SummarizeBringIn(const std::array<BringInPartState, N>& parts,
                              const std::array<BringInPartChoice, N>& choices,
                              const std::array<bool, N>& blocked) {
  bool ready = false, kept = false, stuck = false, brought = false;
  for (size_t i = 0; i < N; ++i) {
    brought |= parts[i] == BringInPartState::kBroughtIn;
    if (!IsPending(parts[i]))
      continue;
    if (blocked[i]) {
      stuck = true;
    } else if (choices[i] == BringInPartChoice::kMine) {
      kept = true;
    } else if (parts[i] == BringInPartState::kConflict &&
               choices[i] == BringInPartChoice::kDefault) {
      return BringInState::kConflict;
    } else {
      ready = true;
    }
  }
  if (ready)
    return BringInState::kReady;
  if (kept)
    return BringInState::kKeptMine;
  return stuck && !brought ? BringInState::kUnsupported
                           : BringInState::kBroughtIn;
}

}  // namespace yaze::editor

#endif  // YAZE_APP_EDITOR_CORE_BRING_IN_TYPES_H
