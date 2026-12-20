#ifndef YAZE_APP_EDITOR_SYSTEM_SESSION_ORACLE_RUN_H_
#define YAZE_APP_EDITOR_SYSTEM_SESSION_ORACLE_RUN_H_

#include <cstddef>
#include <cstdint>
#include <string>

namespace yaze::editor::oracle_run {

enum class Cell { kLocal, kIncoming, kConflict };
inline Cell ResolveCell(uint16_t base, uint16_t local, uint16_t incoming) {
  if (local == incoming || incoming == base)
    return Cell::kLocal;
  return local == base ? Cell::kIncoming : Cell::kConflict;
}

// Run is a one-shot continuation of a particular background operation.
// Losing the originating tab or cancelling never schedules another build.
struct Intent {
  const void* owner = nullptr;
  size_t session = 0;
  std::string descriptor;
  uint64_t attempt = 0;

  void Observe(const void* manager, size_t active, const std::string& project) {
    if (owner != manager || active != session || project != descriptor)
      *this = {};
  }
  bool Take(uint64_t completed, bool succeeded) {
    if (!attempt || attempt != completed)
      return false;
    *this = {};
    return succeeded;
  }
};

// GUI thread only. Remote project.run stays a strict launch check and cannot
// implicitly save documents. Completion also uses that strict path.
inline thread_local Intent pending;
inline thread_local bool strict = false;
struct StrictRun {
  bool prior = strict;
  StrictRun() { strict = true; }
  ~StrictRun() { strict = prior; }
};
}  // namespace yaze::editor::oracle_run
#endif
