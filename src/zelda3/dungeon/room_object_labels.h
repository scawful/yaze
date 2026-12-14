#ifndef YAZE_ZELDA3_DUNGEON_ROOM_OBJECT_LABELS_H_
#define YAZE_ZELDA3_DUNGEON_ROOM_OBJECT_LABELS_H_

#include <filesystem>
#include <map>
#include <string>
#include <string_view>

#include "absl/status/statusor.h"

namespace yaze::zelda3 {

// Project names for vanilla dungeon object ids that a hack repurposes, e.g.
// Oracle draws every underworld 0x11C ("Large brazier") as a Minish pot. The
// table is project data; yaze carries no hack names itself.
//
// File format (JSON):
//   {"schema_version": 1,
//    "objects": [{"id": "0x11C", "name": "Minish pot", "note": "..."}]}
// Ids use the decoded catalog numbering (Type 1 0x000-0x0FF, Type 2
// 0x100-0x1FF, Type 3 0xF80-0xFFF). Expanded ($F7) records are named by the
// expanded catalog instead and cannot appear here.
class RoomObjectLabelTable {
 public:
  // Conventional location next to the expanded object catalog.
  static constexpr char kDefaultRelativePath[] =
      "Data/dungeons/object_labels.json";

  static absl::StatusOr<RoomObjectLabelTable> LoadFromString(
      std::string_view json_text);
  static absl::StatusOr<RoomObjectLabelTable> LoadFromFile(
      const std::filesystem::path& path);

  // The project name for `object_id`, or nullptr.
  const std::string* Find(int object_id) const;
  bool empty() const { return names_.empty(); }
  size_t size() const { return names_.size(); }

  const std::string& source_path() const { return source_path_; }

 private:
  std::map<int, std::string> names_;
  std::string source_path_;
};

}  // namespace yaze::zelda3

#endif  // YAZE_ZELDA3_DUNGEON_ROOM_OBJECT_LABELS_H_
