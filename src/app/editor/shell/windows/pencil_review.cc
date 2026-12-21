#include "app/editor/shell/windows/pencil_review.h"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <fstream>
#include <map>
#include <sstream>

#include "absl/strings/escaping.h"
#include "absl/strings/str_format.h"
#include "core/source_artifact_publisher.h"
#include "nlohmann/json.hpp"
#include "util/macro.h"
#include "util/rom_hash.h"
#include "zelda3/dungeon/object_layer_semantics.h"

namespace yaze::editor::pencil {
namespace {
namespace fs = std::filesystem;
using Json = nlohmann::json;
using core::ComputeSourceArtifactSha256;
constexpr size_t kMB = 1024 * 1024;

absl::Status Refuse(std::string message) {
  return absl::FailedPreconditionError(std::move(message));
}
bool Digest(const std::string& s) {
  return s.size() == 64 &&
         s.find_first_not_of("0123456789abcdef") == std::string::npos;
}
absl::StatusOr<std::string> ReadFile(const fs::path& p, size_t max) {
  std::error_code ec;
  if (!p.is_absolute() || fs::canonical(p, ec) != p || ec ||
      !fs::is_regular_file(p, ec))
    return Refuse("Missing or linked input: " + p.filename().string());
  auto n = fs::file_size(p, ec);
  if (ec || n == 0 || n > max)
    return Refuse("Unexpected size for " + p.filename().string());
  std::ifstream file(p, std::ios::binary);
  std::string bytes(n, '\0');
  if (!file.read(bytes.data(), n) || file.peek() != EOF)
    return Refuse("The review changed while reading. Refresh and try again.");
  return bytes;
}

bool Range(const Json& v, int lo, int hi) {
  return v.is_number_integer() && v >= lo && v <= hi;
}

absl::StatusOr<std::vector<Row>> Rows(const Json& cells, size_t count) {
  if (!cells.is_array() || cells.size() > kMaxDungeonRoomDocumentObjects)
    return Refuse("Invalid room list");
  int64_t last = -1;
  std::vector<Row> rows;
  for (const auto& r : cells) {
    if (!r.is_array() || r.size() != 6 || !r[0].is_number_integer() ||
        r[0] <= last || r[0] >= (int64_t{1} << 62) ||
        !Range(r[1], 0, int(count) - 1) || !Range(r[2], 0, 0xffff) ||
        !Range(r[3], 0, 63) || !Range(r[4], 0, 63) || !Range(r[5], -1, 15) ||
        (r[0] < count && r[0] != r[1]))
      return Refuse("Invalid iPad object identity, position or size");
    last = r[0].get<int64_t>();
    rows.push_back({last, r[1], r[2], r[3], r[4], r[5]});
  }
  return rows;
}

absl::Status LoadRoom(Review& review, const Json& packet, const Json& library) {
  const auto& objects = library.at("objects");
  if (library.at("roomBinding") != 2 || !objects.is_array() ||
      objects.empty() || objects.size() > kMaxDungeonRoomDocumentObjects ||
      review.variant == -2 || library.value("incomplete", false))
    return Refuse("This room has no complete native object binding");
  ASSIGN_OR_RETURN(review.original,
                   Rows(packet.at("original"), objects.size()));
  ASSIGN_OR_RETURN(review.rows, Rows(packet.at("rows"), objects.size()));
  if (review.original.size() != objects.size() ||
      review.rows == review.original)
    return Refuse("Empty edit or incomplete room baseline");
  const auto& bindings = library.at("construction").at("rows");
  if (!bindings.is_array() || bindings.size() != objects.size())
    return Refuse("Sync the room with the current Mac inspector first.");
  for (size_t i = 0; i < objects.size(); ++i) {
    const auto& entry = objects[i];
    const auto& row = review.original[i];
    if (row.identity != static_cast<int64_t>(i) || row.source != int(i) ||
        entry.at("id") != row.object || entry.at("x") != row.x ||
        entry.at("y") != row.y || entry.at("index") != i)
      return Refuse("Room layout no longer matches the iPad source");
    const auto& b = bindings.at(i);
    if (b.at("index") != i || b.at("kind") != row.object ||
        b.at("x") != row.x || b.at("y") != row.y ||
        !Range(b.at("layer"), 0, 2) || !Range(b.at("size"), 0, 255) ||
        !Range(b.at("options"), 0, 65535) ||
        (row.size != -1 && b.at("size") != row.size) ||
        (i && b.at("layer") < review.bindings.back().layer))
      return Refuse("Ambiguous layer, size or object identity");
    bool editable = b.at("valid") == true && b.at("options") == 0 &&
                    b.at("both") == false && b.at("interaction").is_null();
    review.bindings.push_back({b.at("layer"), b.at("size"), b.at("options"),
                               b.value("expanded", -1), b.value("flags", 0),
                               b.at("both"), editable});
  }
  int added = 0, changed = 0;
  std::vector<bool> retained(objects.size());
  for (const auto& row : review.rows) {
    const auto& original = review.original[row.source];
    if (row.object != original.object ||
        (row.size == -1) != (original.size == -1))
      return Refuse("Object type or sizing mode changed");
    if (row != original && !review.bindings[row.source].editable)
      return Refuse("This object must be edited in Dungeon.");
    if (row.identity >= int64_t(objects.size()))
      ++added;
    else {
      retained[row.source] = true;
      if (row != original)
        ++changed;
    }
  }
  for (size_t i = 0; i < objects.size(); ++i)
    if (!retained[i] && !review.bindings[i].editable)
      return Refuse("This object cannot be removed from an iPad review.");
  review.summary = absl::StrFormat(
      "%d moved or resized · %d added · %d removed", changed, added,
      int(objects.size()) + added - int(review.rows.size()));
  return absl::OkStatus();
}

absl::Status LoadPixels(Review& review, const Json& packet, const Json& library,
                        const std::string& version) {
  static constexpr std::array<const char*, 5> worlds = {
      "Light World", "Dark World", "Special", "Dungeon", "Minish"};
  const auto& art = library.at("art");
  if (!art.at("pages").is_array() || art.at("pages").size() != 1 ||
      !art.at("sheets").is_array() || art.at("sheets").size() != 1 ||
      library.at("sheetChecked") != true)
    return Refuse("No single indexed sheet was reviewed");
  const auto& page = art.at("pages")[0];
  const auto& backing = art.at("sheets")[0];
  review.window = review.id >= 0xdf ? worlds[review.variant] : "Global";
  const auto fingerprint = packet.at("fingerprint").get<std::string>();
  const auto clearance = version + "/" + review.window + "/" +
                         std::to_string(review.id) + "/" + fingerprint;
  int limit = backing.at("limit").get<int>();
  review.bpp = limit == 3 ? 2 : (limit == 7 ? 3 : 4);
  if (!Digest(fingerprint) || library.at("sheetDigest") != fingerprint ||
      backing.at("fingerprint") != fingerprint ||
      packet.at("window") != review.window ||
      page.at("window") != review.window || page.at("sheet") != review.id ||
      page.at("backing") != 0 ||
      backing.at("indices") != packet.at("original") ||
      !Range(backing.at("limit"), 3, 15) ||
      (limit != 3 && limit != 7 && limit != 15))
    return Refuse("The reviewed graphics window or pixels changed");
  if (review.kind == Kind::kSheet &&
      (limit != 7 || page.at("reserved") != false ||
       page.at("owner") != "Shared sheet" || page.at("clearance") != clearance))
    return Refuse("Shared sheet clearance no longer matches. Sync again.");
  std::string next;
  if (!absl::Base64Unescape(packet.at("original").get<std::string>(),
                            &review.pixels) ||
      !absl::Base64Unescape(packet.at("pixels").get<std::string>(), &next) ||
      review.pixels.size() != 4096 || next.size() != 4096 ||
      ComputeSourceArtifactSha256(review.pixels) != fingerprint)
    return Refuse("Invalid indexed graphics");
  for (int i = 0; i < 4096; ++i) {
    auto before = static_cast<uint8_t>(review.pixels[i]);
    auto after = static_cast<uint8_t>(next[i]);
    if (before > limit || after > limit)
      return Refuse("Invalid palette index");
    if (before != after)
      review.edits.push_back({i % 128, i / 128, before, after});
  }
  if (review.edits.empty())
    return Refuse("No changed pixels");
  review.summary =
      absl::StrFormat("%s · %d %s", review.window, review.edits.size(),
                      review.edits.size() == 1 ? "pixel" : "pixels");
  return absl::OkStatus();
}

absl::Status LoadTerrain(Review& review, const Source& source,
                         const std::string& version, const std::string& bytes) {
  ASSIGN_OR_RETURN(auto p, ParseLiveProposal(bytes, 192, 4096));
  auto folder = source.home / "sync" / std::to_string(p.map_id);
  if (review.path != folder / "review" / "terrain.json" ||
      p.schema_version != 1 || p.author != "Yaze iOS" ||
      p.why != "Review offline edits" || !p.attachments.empty() ||
      !p.prerequisites.empty() || p.cells.empty())
    return Refuse("This terrain packet does not belong to the paired area");
  ASSIGN_OR_RETURN(auto meta, ReadFile(folder / "page.json", 2 * kMB));
  auto page = Json::parse(meta);
  review.image_sha = page.at("art").get<std::string>();
  review.revision = ComputeSourceArtifactSha256(meta);
  const auto& grid = page.at("tiles");
  if (page.at("version") != version || !grid.is_array() || grid.size() != 1024)
    return Refuse("Terrain came from an older saved revision. Sync again.");
  // world_sync uses Python json.dumps on [version, area, edits]. Only
  // checked numbers and a canonical ASCII digest enter this representation.
  auto identity = absl::StrFormat("[\"%s\", %d, [", version, p.map_id);
  for (size_t i = 0; i < p.cells.size(); ++i) {
    const auto& c = p.cells[i];
    if (grid[c.y * 32 + c.x] != c.expected)
      return Refuse("The saved page changed");
    if (i)
      identity += ", ";
    identity += absl::StrFormat(
        "{\"x\": %d, \"y\": %d, \"expected\": %d, \"proposed\": %d}", c.x, c.y,
        c.expected, c.proposed);
  }
  identity += "]]";
  if (p.id != "ipad-" + ComputeSourceArtifactSha256(identity).substr(0, 24))
    return Refuse("Terrain does not match the paired save");
  p.packet_path = review.path.string();
  p.packet_sha256 = ComputeSourceArtifactSha256(bytes);
  p.feedback_path = LiveProposalFeedbackPath(p.packet_path, p.id);
  review.id = p.map_id;
  review.summary = absl::StrFormat("%d %s", p.cells.size(),
                                   p.cells.size() == 1 ? "cell" : "cells");
  review.terrain = std::move(p);
  return absl::OkStatus();
}
}  // namespace

fs::path Home() {
  if (const char* path = std::getenv("YAZE_PENCIL_HOME"); path && *path)
    return path;
  const char* home = std::getenv("HOME");
  if (!home || !*home)
    return {};
  auto root = fs::path(home) / "Library/Application Support/Yaze";
  std::error_code ec;
  if (fs::exists(root / "WorldSync" / "world-link.json", ec))
    return root / "WorldSync";
  return root / "Pencil";
}

absl::StatusOr<std::string> SavedVersion(const Source& source) {
  ASSIGN_OR_RETURN(auto link,
                   ReadFile(source.home / "world-link.json", 64 * 1024));
  try {
    const auto binding = Json::parse(link);
    const auto root = fs::path(binding.at("path").get<std::string>());
    std::error_code ec;
    if (source.project_id.empty() ||
        binding.at("project") != source.project_id || !root.is_absolute() ||
        fs::canonical(source.project, ec) != root / "project.yaze" || ec ||
        fs::canonical(source.rom, ec) != root / "rom" || ec)
      return Refuse("Open the project paired with this iPad.");
    ASSIGN_OR_RETURN(auto config, ReadFile(root / "project.yaze", 4 * kMB));
    std::map<std::string, std::string> fields;
    std::istringstream stream(config);
    for (std::string line; std::getline(stream, line);) {
      if (!line.empty() && line.back() == '\r')
        line.pop_back();
      auto pos = line.find('=');
      if (pos != std::string::npos)
        fields[line.substr(0, pos)] = line.substr(pos + 1);
    }
    if (fields["role"] != "dev" || fields["project_id"] != source.project_id ||
        fields["rom_filename"] != "rom")
      return Refuse("The iPad needs its original Dev project.");
    ASSIGN_OR_RETURN(auto rom, ReadFile(root / "rom", 16 * kMB));
    if (fields["expected_hash"] !=
        util::ComputeSha1Hex(reinterpret_cast<const uint8_t*>(rom.data()),
                             rom.size()))
      return Refuse("The saved ROM and project do not match. Sync again.");
    return ComputeSourceArtifactSha256(config + rom);
  } catch (const Json::exception&) {
    return Refuse("Invalid iPad project link");
  }
}

std::vector<fs::path> List(const fs::path& home) {
  using Entry = std::pair<fs::file_time_type, fs::path>;
  std::vector<Entry> entries;
  std::error_code ec;
  auto root = home / "sync";
  if (!home.is_absolute() || fs::canonical(root, ec) != root || ec)
    return {};
  auto add = [&](const fs::path& p) {
    if (fs::is_regular_file(p, ec) && fs::canonical(p, ec) == p && !ec) {
      auto modified = fs::last_write_time(p, ec);
      if (!ec)
        entries.emplace_back(modified, p);
    }
  };
  for (int i = 0; i < 192; ++i)
    add(root / std::to_string(i) / "review" / "terrain.json");
  auto folder = root / "editor-review";
  if (fs::canonical(folder, ec) == folder && !ec) {
    size_t count = 0;
    for (fs::directory_iterator it(folder, ec), end;
         !ec && it != end && count++ < 4096; it.increment(ec)) {
      if (Digest(it->path().filename().string()))
        add(it->path() / "review.json");
    }
  }
  std::sort(entries.rbegin(), entries.rend());
  std::vector<fs::path> paths;
  for (auto& item : entries)
    paths.emplace_back(std::move(item.second));
  return paths;
}

absl::StatusOr<Review> Read(const Source& source, const std::string& version,
                            const fs::path& path) {
  const auto root = source.home / "sync";
  const auto parent = path.parent_path();
  const bool terrain = path.filename() == "terrain.json" &&
                       parent.filename() == "review" &&
                       parent.parent_path().parent_path() == root;
  auto key = terrain ? parent.parent_path().filename().string()
                     : parent.filename().string();
  if (!Digest(version) ||
      (terrain
           ? (key.empty() || key.size() > 3 ||
              key.find_first_not_of("0123456789") != std::string::npos)
           : (path.filename() != "review.json" ||
              parent.parent_path() != root / "editor-review" || !Digest(key))))
    return Refuse("Unknown iPad review path");
  ASSIGN_OR_RETURN(auto bytes, ReadFile(path, 2 * kMB));
  auto receipt = ComputeSourceArtifactSha256(bytes);
  Review review{};
  review.path = path;
  try {
    if (terrain) {
      review.kind = Kind::kTerrain;
      RETURN_IF_ERROR(LoadTerrain(review, source, version, bytes));
      review.image = parent.parent_path() / "sheet.png";
    } else {
      if (key != receipt)
        return Refuse("The review changed since sync.");
      auto packet = Json::parse(bytes);
      const auto& target = packet.at("key");
      const auto kind = target.at("kind").get<std::string>();
      const bool room = kind == "room";
      bool study = packet.at("schema") == "yaze.ipad.study_review.v1";
      if ((!study && packet.at("schema") != "yaze.ipad.editor_review.v1") ||
          (study && room) || (!room && kind != "sheet") ||
          target.at("version") != version ||
          !Range(target.at("id"), 0, room ? 335 : 254) ||
          !Range(target.at("variant"), room ? -1 : 0, room ? 255 : 4))
        return Refuse("This review needs a fresh sync with the saved project.");
      review.id = target.at("id");
      review.variant = target.at("variant");
      auto filename =
          absl::StrFormat("%s-%d-%d.json", kind, review.id, review.variant);
      ASSIGN_OR_RETURN(auto data,
                       ReadFile(root / "library" / filename, 32 * kMB));
      auto library = Json::parse(data);
      for (auto field : {"kind", "id", "version", "variant"})
        if (library.at(field) != target.at(field))
          return Refuse("iPad source changed. Sync again.");
      receipt += ComputeSourceArtifactSha256(data);
      review.kind = room ? Kind::kRoom : (study ? Kind::kStudy : Kind::kSheet);
      if (room) {
        RETURN_IF_ERROR(LoadRoom(review, packet, library));
      } else {
        RETURN_IF_ERROR(LoadPixels(review, packet, library, version));
        if (study) {
          auto name = packet.at("study").get<std::string>();
          if (name != "Scratch" && name != "Variation A" &&
              name != "Variation B")
            return Refuse("Unknown detached study");
          review.study = name;
          review.summary = name + " · " + review.summary;
        }
      }
      review.image = parent / "preview.png";
    }
    ASSIGN_OR_RETURN(auto png, ReadFile(review.image, 8 * kMB));
    const auto image_sha = ComputeSourceArtifactSha256(png);
    if (terrain && review.image_sha != image_sha)
      return Refuse("The terrain preview changed. Sync again.");
    review.image_sha = image_sha;
    review.revision = ComputeSourceArtifactSha256(version + receipt +
                                                  review.revision + image_sha);
    return review;
  } catch (const Json::exception&) {
    return Refuse("Invalid iPad packet or saved library entry");
  }
}

absl::StatusOr<DungeonRoomDocument> Place(const Review& review,
                                          const DungeonRoomDocument& room) {
  const auto& objects = room.contents.objects;
  if (review.kind != Kind::kRoom || room.source_room_id != review.id ||
      review.bindings.size() != review.original.size() ||
      review.original.empty())
    return Refuse("Room binding is unavailable");
  std::vector<size_t> stream;
  for (size_t i = 0; i < objects.size(); ++i)
    if (zelda3::UsesRoomObjectStream(objects[i]))
      stream.push_back(i);
  if (stream.size() != review.original.size())
    return Refuse("The room object count changed. Sync again.");
  for (size_t i = 0; i < review.original.size(); ++i) {
    const auto& row = review.original[i];
    const auto& b = review.bindings[i];
    const auto& object = objects[stream[i]];
    if (object.id_ != row.object || object.x() != row.x ||
        object.y() != row.y || object.size() != b.size ||
        object.GetLayerValue() != b.layer ||
        static_cast<int>(object.options()) != b.options ||
        object.all_bgs_ != b.both ||
        object.is_expanded_ != (b.expanded != -1) ||
        (object.is_expanded_ && (object.expanded_id_ != b.expanded ||
                                 object.expanded_flags_ != b.flags)))
      return Refuse(
          "Room objects have changed. Keep the desktop draft and sync again.");
  }
  auto result = room;
  auto& updated = result.contents.objects;
  updated.clear();
  std::array<std::vector<Row>, 3> copies;
  for (const auto& row : review.rows) {
    if (row.source < 0 || static_cast<size_t>(row.source) >= stream.size())
      return Refuse("Invalid room object source");
    if (row.identity >= static_cast<int64_t>(stream.size()))
      copies[objects[stream[row.source]].GetLayerValue()].push_back(row);
  }
  size_t item = 0, next = 0;
  // Only visible objects are sent to the iPad. Walk the original native
  // stream so all other records retain their original positions and layers.
  auto append = [&](const Row& row) {
    auto obj = objects[stream[row.source]];
    obj.set_x(row.x);
    obj.set_y(row.y);
    if (row.size >= 0)
      obj.set_size(row.size);
    updated.push_back(std::move(obj));
  };
  for (size_t i = 0; i < objects.size(); ++i) {
    if (item >= stream.size() || i != stream[item]) {
      updated.push_back(objects[i]);
    } else {
      if (next < review.rows.size() &&
          review.rows[next].identity == static_cast<int64_t>(item))
        append(review.rows[next++]);
      const auto layer = objects[i].GetLayerValue();
      ++item;
      // The tablet creates copies in identity order, the native stream
      // appends each copy to the end of its own layer.
      if (item == stream.size() ||
          objects[stream[item]].GetLayerValue() != layer)
        for (const auto& copy : copies[layer])
          append(copy);
    }
  }
  RETURN_IF_ERROR(ValidateDungeonRoomDocumentForInterchange(result));
  return result;
}
}  // namespace yaze::editor::pencil
