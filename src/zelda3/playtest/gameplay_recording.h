#ifndef YAZE_ZELDA3_PLAYTEST_GAMEPLAY_RECORDING_H_
#define YAZE_ZELDA3_PLAYTEST_GAMEPLAY_RECORDING_H_

#include <cstdint>
#include <filesystem>
#include <map>
#include <string>
#include <vector>

#include "absl/status/statusor.h"
#include "nlohmann/json.hpp"

namespace yaze::zelda3::playtest::internal {

// The observer's sprite slot and hardware OAM index are separate identities.
struct Actor {
  int id;
  int x, y;
  int state = -1;
  int subtype = -1;
  bool operator==(const Actor& other) const;
};

struct Observation {
  int module, submodule, room, area;
  int x, y, camera_x, camera_y, hp;
  int tick = -1, facing = -1;  // Optional in earlier native recordings.
  int indoors = -1;  // Module 14 can cover either indoor or overworld play.
  std::map<int, Actor> actors;
  bool has_actors = false;
  bool has_states = false;
};

struct SlotSample {
  int room, sprite_room, module, submodule, indoors, world, killed;
  int x, y, camera_x, camera_y;
  int id, state, actor_x, actor_y, paused, placement, subtype;
};

struct ControllerSpan {
  int end;  // Inclusive, frames start at 1.
  unsigned buttons;
};

struct Recording {
  std::filesystem::path root;
  std::string sha256;
  std::string runtime;
  std::vector<ControllerSpan> inputs;
  std::map<int, Observation> frames;

  static absl::StatusOr<Recording> Open(const std::filesystem::path& directory,
                                        const std::string& sha256);
  absl::StatusOr<std::map<int, SlotSample>> ReadSlot(int slot, int from, int to,
                                                     int on_return) const;
  absl::StatusOr<nlohmann::json> ReadOam(int frame) const;
  absl::StatusOr<std::vector<uint8_t>> ReadPixels(int frame) const;
  std::string Image(int frame) const;
};

absl::StatusOr<nlohmann::json> ReadDocument(const std::filesystem::path& path,
                                            size_t max_bytes);
bool InRange(const nlohmann::json& value, int low, int high);
int FirstInputDifference(const Recording& a, const Recording& b, int through);

}  // namespace yaze::zelda3::playtest::internal

#endif  // YAZE_ZELDA3_PLAYTEST_GAMEPLAY_RECORDING_H_
