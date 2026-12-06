#include "util/build_identity.h"

#include "yaze_build_commit.h"

namespace yaze::util::detail {

std::string CompiledGitSha() {
#ifndef YAZE_USE_CONFIGURED_GIT_SHA
  constexpr std::string_view commit = YAZE_BUILD_COMMIT;
  if (commit != "unknown") {
    return std::string(commit.substr(0, 9));
  }
#endif
  return TrimBuildToken(YAZE_GIT_SHA);
}

}  // namespace yaze::util::detail
