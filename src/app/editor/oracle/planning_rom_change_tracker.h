#ifndef YAZE_APP_EDITOR_ORACLE_PLANNING_ROM_CHANGE_TRACKER_H_
#define YAZE_APP_EDITOR_ORACLE_PLANNING_ROM_CHANGE_TRACKER_H_

#include <chrono>
#include <optional>
#include <string_view>

#include "absl/hash/hash.h"
#include "rom/rom.h"

namespace yaze::editor {

// Some ROM writers still edit the byte vector directly. Sample the actual bytes
// while a planning view is open, without hashing a full cartridge every frame.
class PlanningRomChangeTracker {
 public:
  using Clock = std::chrono::steady_clock;

  bool Changed(const Rom* rom, Clock::time_point now = Clock::now()) {
    const bool loaded = rom && rom->is_loaded();
    const bool replaced = rom != rom_ || loaded != loaded_;
    if (!replaced && fingerprint_ && now < next_check_) {
      return false;
    }
    const auto bytes =
        loaded ? std::string_view(reinterpret_cast<const char*>(rom->data()),
                                  rom->size())
               : std::string_view{};
    const size_t current = absl::HashOf(bytes);
    const bool changed = replaced || current != fingerprint_;
    rom_ = rom;
    loaded_ = loaded;
    fingerprint_ = current;
    next_check_ = now + std::chrono::milliseconds(500);
    return changed;
  }

  void Invalidate() { fingerprint_.reset(); }

 private:
  const Rom* rom_ = nullptr;
  bool loaded_ = false;
  std::optional<size_t> fingerprint_;
  Clock::time_point next_check_{};
};

}  // namespace yaze::editor

#endif  // YAZE_APP_EDITOR_ORACLE_PLANNING_ROM_CHANGE_TRACKER_H_
