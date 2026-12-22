#ifndef YAZE_APP_EDITOR_OVERWORLD_OVERWORLD_BRING_IN_H_
#define YAZE_APP_EDITOR_OVERWORLD_OVERWORLD_BRING_IN_H_

#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "app/editor/core/bring_in_types.h"
#include "app/editor/overworld/overworld_map_merge.h"

namespace yaze::editor {

class OverworldEditor;

// One area another copy changed. `map_id` is its parent map.
struct BringInMap {
  int map_id = -1;
  std::optional<OverworldMapDocument> base;
  std::optional<OverworldMapDocument> theirs;
  std::optional<OverworldMapDocument> mine;
  OverworldMapPartStates parts{};
  OverworldMapPartChoices choices{};
  std::string reason;  // Set when it can't be compared or brought in.

  BringInState state() const;
};

// Maps another copy of the project changed since the common base, compared
// with the open editor by decoded content. The overworld counterpart of
// DungeonBringIn, with the same rules: the open editor is passed in for each
// call and only BringIn/BringInAll edit it.
class OverworldBringIn {
 public:
  ~OverworldBringIn();

  static absl::StatusOr<std::unique_ptr<OverworldBringIn>> Load(
      const std::vector<uint8_t>* base, const std::vector<uint8_t>& theirs,
      OverworldEditor& mine);
  // One map of an older copy, set to take all of it. It is listed even when
  // it matches the open map.
  static absl::StatusOr<std::unique_ptr<OverworldBringIn>> LoadVersion(
      const std::vector<uint8_t>& copy, int map_id, OverworldEditor& mine);
  // Whether two LoadVersion results hold the same map content.
  static bool SameVersion(const OverworldBringIn& a, const OverworldBringIn& b);

  const std::vector<BringInMap>& maps() const { return maps_; }
  const BringInMap* Find(int map_id) const;
  int Count(BringInState state) const;
  bool has_base() const { return base_ != nullptr; }

  // Re-reads the open maps, so an edit or Undo there shows up here.
  void Refresh(OverworldEditor& mine);
  void Choose(int map_id, OverworldMapPart part, BringInPartChoice choice);
  void ChooseAll(int map_id, BringInPartChoice choice);

  // One Undo step. Refused without changing anything on an undecided conflict
  // or when a change would reach maps that were not chosen.
  absl::Status BringIn(OverworldEditor& mine, int map_id);
  // Every ready map, one Undo step each. Conflicts are left alone. Maps that
  // share a redrawn tile only go in this way.
  BringInAllResult BringInAll(OverworldEditor& mine);

 private:
  class Copy;

  OverworldBringIn();
  static absl::StatusOr<std::unique_ptr<OverworldBringIn>> Load(
      const std::vector<uint8_t>* base, const std::vector<uint8_t>& theirs,
      OverworldEditor& mine, std::optional<int> only);
  void RefreshMap(OverworldMapReader& mine, BringInMap& map);
  absl::Status BringIn(OverworldEditor& mine, int map_id,
                       const std::map<int, OverworldMapDocument>* together);
  // What the open map would hold with the current choices.
  absl::StatusOr<OverworldMapDocument> Merged(const BringInMap& map) const;
  BringInMap* FindMutable(int map_id);

  std::unique_ptr<Copy> base_;
  std::vector<zelda3::OverworldExit> exits_;  // Every exit of their copy.
  std::vector<BringInMap> maps_;
};

}  // namespace yaze::editor

#endif  // YAZE_APP_EDITOR_OVERWORLD_OVERWORLD_BRING_IN_H_
