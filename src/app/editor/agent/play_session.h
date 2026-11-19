#ifndef YAZE_APP_EDITOR_AGENT_PLAY_SESSION_H_
#define YAZE_APP_EDITOR_AGENT_PLAY_SESSION_H_

#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "app/editor/agent/play_catalog.h"

namespace yaze::editor {

// Feature savestates from Data/debug/save_state_library.json. Checkpoints and
// warps stay in PlayCatalog. See docs/internal/play_session_contract.md.
inline constexpr std::string_view kPlayFeedbackSchema = "oos.play_feedback.v1";
inline constexpr std::string_view kPlayFeedbackBoardId = "in-play";

struct FeatureSavestate {
  std::string id;
  std::string label;
  std::string status;
  std::string state_path;
  std::string location;
  std::vector<std::string> tags;
};

struct FeatureSavestateCatalog {
  std::filesystem::path oracle_root;
  std::string library_root;
  std::vector<FeatureSavestate> states;
  std::vector<std::string> errors;
};

std::filesystem::path FindOracleProjectRoot();

FeatureSavestateCatalog LoadFeatureSavestates(
    const std::filesystem::path& oracle_root);

std::filesystem::path ResolveFeatureSavestatePath(
    const std::filesystem::path& oracle_root, const FeatureSavestate& state);

std::filesystem::path PlayFeedbackFile(
    const std::filesystem::path& review_boards_dir);

// Appends one yaze.review_board_feedback.v2 history row for board id in-play.
// `play` is written with the same object Review Boards uses.
absl::Status AppendPlayFeedback(const std::filesystem::path& review_boards_dir,
                                std::string_view decision,
                                std::string_view category,
                                std::string_view comment,
                                const PlayContext& play,
                                std::string_view at_utc = {});

}  // namespace yaze::editor

#endif  // YAZE_APP_EDITOR_AGENT_PLAY_SESSION_H_
