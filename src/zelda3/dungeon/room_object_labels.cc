#include "zelda3/dungeon/room_object_labels.h"

#include <fstream>
#include <sstream>

#include "absl/status/status.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "util/hex.h"
#include "util/json.h"

namespace yaze::zelda3 {

namespace {

bool IsDecodedObjectId(int id) {
  return (id >= 0 && id < 0x200) || (id >= 0xF80 && id <= 0xFFF);
}

}  // namespace

absl::StatusOr<RoomObjectLabelTable> RoomObjectLabelTable::LoadFromString(
    std::string_view json_text) {
#if !defined(YAZE_WITH_JSON)
  (void)json_text;
  return absl::UnimplementedError(
      "JSON support not enabled. Build with -DYAZE_WITH_JSON=ON");
#else
  Json root;
  try {
    root = Json::parse(json_text);
  } catch (const std::exception& exc) {
    return absl::InvalidArgumentError(
        absl::StrCat("Failed to parse object labels JSON: ", exc.what()));
  }
  if (!root.is_object() || !root.contains("objects") ||
      !root["objects"].is_array()) {
    return absl::InvalidArgumentError(
        "Object labels JSON must be an object with an \"objects\" array");
  }
  if (root.contains("schema_version") &&
      (!root["schema_version"].is_number_integer() ||
       root["schema_version"].get<int>() != 1)) {
    return absl::InvalidArgumentError(
        "Object labels JSON schema_version must be 1");
  }
  RoomObjectLabelTable table;
  for (const auto& entry : root["objects"]) {
    if (!entry.is_object() || !entry.contains("id") ||
        !entry.contains("name") || !entry["name"].is_string()) {
      return absl::InvalidArgumentError(
          "Each object label needs \"id\" and a string \"name\"");
    }
    int id = -1;
    if (entry["id"].is_number_integer()) {
      id = entry["id"].get<int>();
    } else if (!entry["id"].is_string() ||
               !util::ParseHexString(entry["id"].get<std::string>(), &id)) {
      return absl::InvalidArgumentError(
          "Object label id must be an integer or hex string");
    }
    if (!IsDecodedObjectId(id)) {
      return absl::InvalidArgumentError(absl::StrFormat(
          "Object label id 0x%X is outside 0x000-0x1FF and 0xF80-0xFFF", id));
    }
    const std::string name = entry["name"].get<std::string>();
    if (name.empty()) {
      return absl::InvalidArgumentError(
          absl::StrFormat("Object label 0x%03X has an empty name", id));
    }
    if (!table.names_.emplace(id, name).second) {
      return absl::InvalidArgumentError(
          absl::StrFormat("Object label 0x%03X is listed twice", id));
    }
  }
  return table;
#endif
}

absl::StatusOr<RoomObjectLabelTable> RoomObjectLabelTable::LoadFromFile(
    const std::filesystem::path& path) {
  std::ifstream input(path);
  if (!input.is_open()) {
    return absl::NotFoundError(
        absl::StrFormat("Could not open object labels: %s", path.string()));
  }
  std::stringstream buffer;
  buffer << input.rdbuf();
  auto table = LoadFromString(buffer.str());
  if (!table.ok()) {
    return absl::Status(
        table.status().code(),
        absl::StrCat(path.string(), ": ", table.status().message()));
  }
  table->source_path_ = path.string();
  return table;
}

const std::string* RoomObjectLabelTable::Find(int object_id) const {
  const auto it = names_.find(object_id);
  return it == names_.end() ? nullptr : &it->second;
}

}  // namespace yaze::zelda3
