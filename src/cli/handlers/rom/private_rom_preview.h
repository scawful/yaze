#ifndef YAZE_SRC_CLI_HANDLERS_ROM_PRIVATE_ROM_PREVIEW_H_
#define YAZE_SRC_CLI_HANDLERS_ROM_PRIVATE_ROM_PREVIEW_H_

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "cli/handlers/game/overworld_map_diff_commands.h"
#include "core/proposal_queue.h"

namespace yaze::project {
struct YazeProject;
}

namespace yaze::cli::handlers {

// One screen that differs between the baseline and the private ROM.
struct PrivateRomChangedMap {
  MapDiffResult diff;
  int redrawn_cells = 0;  // same Tile16 IDs, different Tile16 artwork

  std::vector<std::string> Categories() const;
  // One line per changed cell or entity. A redrawn screen has hundreds.
  std::vector<std::string> Sentences() const;
  // The same changes as counts on one line: "402 Tile16 cells, 1 sprite change".
  std::string Summary() const;
};

// A picture covers a whole area, so the changed screens of a 2x2 area share
// one before/after pair.
struct PrivateRomChangedArea {
  int parent = 0;
  std::vector<PrivateRomChangedMap> maps;

  std::string Label() const;  // "Map A6" or "Maps A6, A7"
};

// A side is empty when that ROM does not contain the screen. The note says so.
struct PrivateRomAreaPicture {
  std::vector<uint8_t> before_png, after_png;
  std::string before_note, after_note;
  std::vector<std::string> warnings;
};

// Before/after overworld pictures of a private ROM pair. It uses the
// comparison of overworld-map-diff and the renderer of overworld-render, and
// never writes a file. Both ROMs are headerless copies owned by this object.
class PrivateRomPreview {
 public:
  // `project` may be null. It supplies the ROM layout and graphics settings,
  // and is only read during this call. Its expected ROM hash is not applied,
  // so check the bytes against the queue entry first.
  static absl::StatusOr<std::unique_ptr<PrivateRomPreview>> Create(
      const std::vector<uint8_t>& baseline,
      const std::vector<uint8_t>& candidate,
      const project::YazeProject* project);
  ~PrivateRomPreview();

  const std::vector<PrivateRomChangedArea>& areas() const;
  bool bytes_differ() const;
  int compared_maps() const;
  // What the pictures do not cover: screens whose Tile16 cells could not be
  // read, with the reason, and graphics that come from the project.
  const std::vector<std::string>& not_compared() const;
  // Why there is nothing to draw. Empty when areas() is not.
  std::string EmptyReason() const;

  absl::StatusOr<PrivateRomAreaPicture> Render(
      const PrivateRomChangedArea& area);

 private:
  struct State;
  explicit PrivateRomPreview(std::unique_ptr<State> state);
  std::unique_ptr<State> state_;
};

// Labelled PNG with the baseline on the left and the private ROM on the right.
absl::StatusOr<std::vector<uint8_t>> ComposeBeforeAfterPng(
    const PrivateRomChangedArea& area, const PrivateRomAreaPicture& picture);

// Checks both ROM files of a queued private_rom entry against its recorded
// SHA-256 values. The error names each file that is missing or has changed.
absl::Status CheckPrivateRomFiles(const core::ProposalQueueEntry& entry);

}  // namespace yaze::cli::handlers

#endif  // YAZE_SRC_CLI_HANDLERS_ROM_PRIVATE_ROM_PREVIEW_H_
