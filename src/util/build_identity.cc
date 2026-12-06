#include "util/build_identity.h"

#if defined(__has_include)
#if __has_include("yaze_build_identity_config.h")
#include "yaze_build_identity_config.h"
#endif
#if __has_include("yaze_build_commit.h")
#include "yaze_build_commit.h"
#endif
#endif

#ifndef YAZE_GIT_SHA
#define YAZE_GIT_SHA "unknown"
#endif

#ifndef YAZE_BUILD_CHANNEL
#define YAZE_BUILD_CHANNEL "dev"
#endif

#ifndef YAZE_BUILD_TIMESTAMP
#define YAZE_BUILD_TIMESTAMP "unknown"
#endif

#ifndef YAZE_BUILD_COMMIT
#define YAZE_BUILD_COMMIT "unknown"
#endif

namespace yaze::util {

std::string_view GetBuildCommit() {
  return YAZE_BUILD_COMMIT;
}

namespace detail {

std::string CompiledGitSha() {
#ifndef YAZE_USE_CONFIGURED_GIT_SHA
  constexpr std::string_view commit = YAZE_BUILD_COMMIT;
  if (commit != "unknown") {
    return std::string(commit.substr(0, 9));
  }
#endif
  return TrimBuildToken(YAZE_GIT_SHA);
}

std::string CompiledBuildChannel() {
  return TrimBuildToken(YAZE_BUILD_CHANNEL);
}

std::string CompiledBuildTimestamp() {
  return TrimBuildToken(YAZE_BUILD_TIMESTAMP);
}

}  // namespace detail
}  // namespace yaze::util
