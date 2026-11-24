#ifndef YAZE_UTIL_PROJECT_OPEN_ROM_IDENTITY_H_
#define YAZE_UTIL_PROJECT_OPEN_ROM_IDENTITY_H_

#include <vector>

#include "util/rom_hash.h"

namespace yaze::util {

// Shares a session's initial identity with synchronous graphics validation.
// Only that exact storage and byte content qualify. Each nested project open
// gets its own scope and the snapshot is freed when the open returns.
class ScopedProjectOpenRomIdentity {
 public:
  explicit ScopedProjectOpenRomIdentity(bool enable_reuse);
  ~ScopedProjectOpenRomIdentity();
  ScopedProjectOpenRomIdentity(const ScopedProjectOpenRomIdentity&) = delete;
  ScopedProjectOpenRomIdentity& operator=(const ScopedProjectOpenRomIdentity&) =
      delete;

  static RomIdentityHashes CaptureSessionBytes(const uint8_t* data,
                                               size_t size);
  static const RomIdentityHashes* FindExactBytes(const uint8_t* data,
                                                 size_t size);

 private:
  ScopedProjectOpenRomIdentity* previous_;
  const uint8_t* storage_ = nullptr;
  std::vector<uint8_t> bytes_;
  RomIdentityHashes hashes_;
};

}  // namespace yaze::util

#endif  // YAZE_UTIL_PROJECT_OPEN_ROM_IDENTITY_H_
