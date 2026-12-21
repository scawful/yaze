#include "app/editor/overworld/live_proposal.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <limits>
#include <random>
#include <system_error>
#include <tuple>
#include <unordered_set>
#include <utility>

#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "absl/strings/string_view.h"
#include "core/source_artifact_publisher.h"
#include "nlohmann/json.hpp"
#include "util/indexed_png.h"

namespace yaze::editor {
namespace {

using nlohmann::json;

constexpr int kMapCells = 32;

bool ValidId(std::string_view id) {
  // All dots ("." / "..") is refused, as the editor-control client does.
  if (id.empty() || id.size() > 64 ||
      id.find_first_not_of('.') == std::string_view::npos)
    return false;
  for (const char c : id) {
    const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                    (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.';
    if (!ok)
      return false;
  }
  return true;
}

std::string OptionalString(const json& object, const char* field) {
  if (!object.contains(field) || object.at(field).is_null())
    return {};
  if (!object.at(field).is_string())
    throw std::invalid_argument(std::string(field) + " must be a string");
  return object.at(field).get<std::string>();
}

int RequiredInt(const json& object, const char* field) {
  if (!object.contains(field) || !object.at(field).is_number_integer())
    throw std::invalid_argument(std::string(field) + " must be an integer");
  // Range-check before narrowing: get<int>() would wrap 2^32 + 5 to 5.
  const auto& value = object.at(field);
  const bool in_range =
      value.is_number_unsigned()
          ? value.get<uint64_t>() <=
                static_cast<uint64_t>(std::numeric_limits<int>::max())
          : value.get<int64_t>() >= std::numeric_limits<int>::min() &&
                value.get<int64_t>() <= std::numeric_limits<int>::max();
  if (!in_range)
    throw std::invalid_argument(std::string(field) + " is out of range");
  return value.get<int>();
}

// A Tile16 ID written as an integer or a "0x"-prefixed hex string.
int Tile16IdValue(const json& value) {
  if (value.is_number_integer()) {
    const json wrapper = {{"id", value}};
    return RequiredInt(wrapper, "id");
  }
  if (value.is_string()) {
    const std::string text = value.get<std::string>();
    if (text.size() > 2 && text.size() <= 6 && text[0] == '0' &&
        (text[1] == 'x' || text[1] == 'X')) {
      int id = 0;
      for (size_t i = 2; i < text.size(); ++i) {
        const char c = text[i];
        const int digit = c >= '0' && c <= '9'   ? c - '0'
                          : c >= 'a' && c <= 'f' ? c - 'a' + 10
                          : c >= 'A' && c <= 'F' ? c - 'A' + 10
                                                 : -1;
        if (digit < 0)
          throw std::invalid_argument("Tile16 id \"" + text + "\" is not hex");
        id = id * 16 + digit;
      }
      return id;
    }
  }
  throw std::invalid_argument(
      "Tile16 ids must be integers or \"0x\"-prefixed hex strings");
}

// A packet-relative PNG path: no root, no "..", no backslash, ends in .png.
bool ValidAttachmentPath(std::string_view path) {
  if (path.empty() || path.size() > 255 ||
      path.find('\\') != std::string_view::npos ||
      path.find('\0') != std::string_view::npos ||
      !absl::EndsWithIgnoreCase(absl::string_view(path.data(), path.size()),
                                ".png"))
    return false;
  const std::filesystem::path parsed{std::string(path)};
  if (parsed.is_absolute() || parsed.has_root_name() ||
      parsed.has_root_directory())
    return false;
  for (const auto& part : parsed) {
    if (part == "..")
      return false;
  }
  return true;
}

bool ValidSha256(std::string_view hash) {
  if (hash.size() != 64)
    return false;
  for (const char c : hash) {
    if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f')))
      return false;
  }
  return true;
}

const char* DecisionName(LiveProposalDecision decision) {
  switch (decision) {
    case LiveProposalDecision::kAccepted:
      return "accepted";
    case LiveProposalDecision::kRejected:
      return "rejected";
    case LiveProposalDecision::kPending:
      break;
  }
  return "pending";
}

}  // namespace

std::string CountLabel(int count, std::string_view singular,
                       std::string_view plural) {
  return absl::StrFormat("%d %s", count, count == 1 ? singular : plural);
}

std::string ShortNoteLabel(std::string_view label, size_t max_chars) {
  if (label.size() <= max_chars)
    return std::string(label);
  const size_t keep = max_chars > 3 ? max_chars - 3 : 0;
  size_t cut = keep;
  // Prefer a word boundary in the last third; labels are ASCII sentences.
  const size_t space = label.rfind(' ', keep);
  if (space != std::string_view::npos && space >= keep * 2 / 3)
    cut = space;
  return std::string(label.substr(0, cut)) + "...";
}

namespace {

constexpr uint32_t kGroupPalette[] = {0x4FC3F7FF, 0xFFB74DFF, 0x81C784FF,
                                      0xF06292FF, 0xBA68C8FF, 0xFFF176FF,
                                      0x4DB6ACFF, 0xE57373FF};

// Same world split as OverworldCanvasLayout::ClampedWorldForMap.
int WorldOf(int map_id) {
  return std::clamp(map_id / 0x40, 0, 2);
}

int IntValue(const json& value, const std::string& what) {
  if (!value.is_number_integer())
    throw std::invalid_argument(what + " must be an integer");
  // Range-check before narrowing: get<int>() would wrap 2^32 + 5 to 5.
  const bool in_range =
      value.is_number_unsigned()
          ? value.get<uint64_t>() <=
                static_cast<uint64_t>(std::numeric_limits<int>::max())
          : value.get<int64_t>() >= std::numeric_limits<int>::min() &&
                value.get<int64_t>() <= std::numeric_limits<int>::max();
  if (!in_range)
    throw std::invalid_argument(what + " is out of range");
  return value.get<int>();
}

bool HasField(const json& object, const char* field) {
  return object.contains(field) && !object.at(field).is_null();
}

absl::StatusOr<ProposalShapeType> NoteType(const std::string& name) {
  if (name == "marker")
    return ProposalShapeType::kMarker;
  if (name == "path")
    return ProposalShapeType::kPath;
  if (name == "actor")
    return ProposalShapeType::kActor;
  if (name == "rect")
    return ProposalShapeType::kRect;
  return absl::InvalidArgumentError(absl::StrFormat(
      "Note type \"%s\" must be marker, path, actor or rect", name));
}

int64_t CellKey(int map_id, int x, int y) {
  return static_cast<int64_t>(map_id) * 1024 + y * kMapCells + x;
}

}  // namespace

absl::StatusOr<LiveProposal> ParseLiveProposal(std::string_view json_text,
                                               int map_count,
                                               int tile16_count) {
  try {
    const auto packet = json::parse(json_text);
    if (!packet.is_object())
      return absl::InvalidArgumentError("Proposal must be a JSON object");
    const std::string schema = OptionalString(packet, "schema");
    const int version = schema == kLiveProposalSchema     ? 1
                        : schema == kLiveProposalSchemaV2 ? 2
                                                          : 0;
    if (version == 0) {
      return absl::InvalidArgumentError(absl::StrFormat(
          "Proposal schema must be %s or %s", std::string(kLiveProposalSchema),
          std::string(kLiveProposalSchemaV2)));
    }
    LiveProposal proposal;
    proposal.schema_version = version;
    proposal.id = OptionalString(packet, "id");
    if (!ValidId(proposal.id)) {
      return absl::InvalidArgumentError(
          "Proposal id must be 1-64 characters of [A-Za-z0-9._-]");
    }
    proposal.title = OptionalString(packet, "title");
    if (proposal.title.empty())
      return absl::InvalidArgumentError("Proposal title is required");
    proposal.author = OptionalString(packet, "author");
    proposal.why = OptionalString(packet, "why");
    const auto check_map = [&](int map_id) -> absl::Status {
      if (map_id < 0 || map_id >= map_count) {
        return absl::OutOfRangeError(absl::StrFormat(
            "Proposal map 0x%02X is outside the ROM map model", map_id));
      }
      return absl::OkStatus();
    };
    int default_map = -1;
    if (version == 1 || HasField(packet, "map_id")) {
      default_map = RequiredInt(packet, "map_id");
      if (auto status = check_map(default_map); !status.ok())
        return status;
    }
    if (!packet.contains("cells") || !packet.at("cells").is_array() ||
        packet.at("cells").empty()) {
      return absl::InvalidArgumentError(
          "Proposal needs a non-empty cells array");
    }
    if (packet.at("cells").size() > kLiveProposalMaxCells) {
      return absl::InvalidArgumentError(absl::StrFormat(
          "Proposal has more than %d cells", kLiveProposalMaxCells));
    }

    // Groups (v2). Without declared groups every cell joins one implicit
    // group, so the rest of the editor always works per group.
    if (version == 1 &&
        (HasField(packet, "groups") || HasField(packet, "notes"))) {
      return absl::InvalidArgumentError(
          absl::StrFormat("groups and notes need schema %s",
                          std::string(kLiveProposalSchemaV2)));
    }
    if (HasField(packet, "groups")) {
      const auto& list = packet.at("groups");
      if (!list.is_array() || list.empty() ||
          list.size() > kLiveProposalMaxGroups) {
        return absl::InvalidArgumentError(absl::StrFormat(
            "groups must be an array of 1-%d objects", kLiveProposalMaxGroups));
      }
      for (const auto& item : list) {
        if (!item.is_object())
          return absl::InvalidArgumentError("Each group must be an object");
        LiveProposalGroup group;
        group.id = OptionalString(item, "id");
        if (!ValidId(group.id)) {
          return absl::InvalidArgumentError(
              "Group id must be 1-64 characters of [A-Za-z0-9._-]");
        }
        for (const auto& other : proposal.groups) {
          if (other.id == group.id) {
            return absl::InvalidArgumentError(
                absl::StrFormat("Proposal repeats group \"%s\"", group.id));
          }
        }
        group.label = OptionalString(item, "label");
        if (group.label.empty())
          group.label = group.id;
        if (group.label.size() > 80) {
          return absl::InvalidArgumentError(absl::StrFormat(
              "Group %s label is longer than 80 characters", group.id));
        }
        group.why = OptionalString(item, "why");
        const std::string color = OptionalString(item, "color");
        if (color.empty()) {
          group.color_rgba =
              kGroupPalette[proposal.groups.size() % std::size(kGroupPalette)];
        } else {
          auto parsed = ParseProposalColor(color);
          if (!parsed.ok()) {
            return absl::InvalidArgumentError(absl::StrFormat(
                "Group %s color: %s", group.id, parsed.status().message()));
          }
          group.color_rgba = *parsed;
        }
        proposal.groups.push_back(std::move(group));
      }
    }
    const bool declared = !proposal.groups.empty();
    if (!declared) {
      LiveProposalGroup group;
      group.id = std::string(kLiveProposalImplicitGroup);
      group.label = proposal.title;
      group.why = proposal.why;
      group.color_rgba = kGroupPalette[0];
      proposal.groups.push_back(std::move(group));
    }
    const auto find_group = [&](const std::string& id) {
      for (size_t i = 0; i < proposal.groups.size(); ++i) {
        if (proposal.groups[i].id == id)
          return static_cast<int>(i);
      }
      return -1;
    };

    std::unordered_set<int64_t> seen;
    std::vector<int> group_world(proposal.groups.size(), -1);
    for (const auto& cell : packet.at("cells")) {
      if (!cell.is_object())
        return absl::InvalidArgumentError("Each cell must be an object");
      const int x = RequiredInt(cell, "x");
      const int y = RequiredInt(cell, "y");
      const int expected = RequiredInt(cell, "expected");
      const int proposed = RequiredInt(cell, "proposed");
      int map_id = default_map;
      if (version == 2 && HasField(cell, "map_id")) {
        map_id = RequiredInt(cell, "map_id");
        if (auto status = check_map(map_id); !status.ok())
          return status;
      }
      if (map_id < 0) {
        return absl::InvalidArgumentError(absl::StrFormat(
            "Cell (%d,%d) needs a map_id (or set a top-level map_id)", x, y));
      }
      int group = 0;
      if (version == 2 && HasField(cell, "group")) {
        const std::string name = OptionalString(cell, "group");
        group = declared ? find_group(name) : -1;
        if (group < 0) {
          return absl::InvalidArgumentError(absl::StrFormat(
              "Cell (%d,%d) on map 0x%02X names unknown group \"%s\"", x, y,
              map_id, name));
        }
      } else if (declared) {
        return absl::InvalidArgumentError(absl::StrFormat(
            "Cell (%d,%d) on map 0x%02X needs a group", x, y, map_id));
      }
      if (x < 0 || x >= kMapCells || y < 0 || y >= kMapCells) {
        return absl::InvalidArgumentError(
            absl::StrFormat("Cell (%d,%d) is outside the 32x32 map", x, y));
      }
      if (expected < 0 || expected >= tile16_count || proposed < 0 ||
          proposed >= tile16_count) {
        return absl::InvalidArgumentError(
            absl::StrFormat("Cell (%d,%d) names a Tile16 outside 0..0x%X", x, y,
                            tile16_count - 1));
      }
      if (expected == proposed) {
        return absl::InvalidArgumentError(absl::StrFormat(
            "Cell (%d,%d) proposes the tile it expects; leave it out", x, y));
      }
      if (!seen.insert(CellKey(map_id, x, y)).second) {
        return absl::InvalidArgumentError(
            version == 1
                ? absl::StrFormat("Proposal repeats cell (%d,%d)", x, y)
                : absl::StrFormat("Proposal repeats cell (%d,%d) on map 0x%02X",
                                  x, y, map_id));
      }
      // One group is one undo step, and an undo step covers one world.
      if (group_world[group] < 0) {
        group_world[group] = WorldOf(map_id);
      } else if (group_world[group] != WorldOf(map_id)) {
        return absl::InvalidArgumentError(absl::StrFormat(
            "Group \"%s\" spans two worlds; split it so each group stays in "
            "one world",
            proposal.groups[group].id));
      }
      LiveProposalCell parsed;
      parsed.x = x;
      parsed.y = y;
      parsed.expected = static_cast<uint16_t>(expected);
      parsed.proposed = static_cast<uint16_t>(proposed);
      parsed.map_id = map_id;
      parsed.group = group;
      proposal.cells.push_back(parsed);
    }
    proposal.map_id =
        default_map >= 0 ? default_map : proposal.cells.front().map_id;

    if (HasField(packet, "notes")) {
      const auto& list = packet.at("notes");
      if (!list.is_array() || list.size() > kLiveProposalMaxNotes) {
        return absl::InvalidArgumentError(
            absl::StrFormat("notes must be an array of at most %d objects",
                            kLiveProposalMaxNotes));
      }
      for (const auto& item : list) {
        if (!item.is_object())
          return absl::InvalidArgumentError("Each note must be an object");
        LiveProposalNote note;
        auto type = NoteType(OptionalString(item, "type"));
        if (!type.ok())
          return type.status();
        note.type = *type;
        note.map_id = HasField(item, "map_id") ? RequiredInt(item, "map_id")
                                               : proposal.map_id;
        if (auto status = check_map(note.map_id); !status.ok())
          return status;
        if (HasField(item, "group")) {
          const std::string name = OptionalString(item, "group");
          note.group = find_group(name);
          if (note.group < 0) {
            return absl::InvalidArgumentError(
                absl::StrFormat("Note names unknown group \"%s\"", name));
          }
        }
        note.label = OptionalString(item, "label");
        if (note.label.size() >
            static_cast<size_t>(kLiveProposalMaxNoteLabel)) {
          return absl::InvalidArgumentError(
              absl::StrFormat("Note label is longer than %d characters",
                              kLiveProposalMaxNoteLabel));
        }
        if (!item.contains("points") || !item.at("points").is_array() ||
            item.at("points").size() > kLiveProposalMaxNotePoints) {
          return absl::InvalidArgumentError(absl::StrFormat(
              "Note points must be an array of at most %d [x, y] pairs",
              kLiveProposalMaxNotePoints));
        }
        for (const auto& point : item.at("points")) {
          if (!point.is_array() || point.size() != 2) {
            return absl::InvalidArgumentError(
                "Each note point must be an [x, y] pair in map pixels");
          }
          LiveProposalNotePoint parsed{IntValue(point[0], "Note point x"),
                                       IntValue(point[1], "Note point y")};
          // A note may spill into a neighbouring map, not across the world.
          if (parsed.x < -512 || parsed.x > 1023 || parsed.y < -512 ||
              parsed.y > 1023) {
            return absl::InvalidArgumentError(absl::StrFormat(
                "Note point (%d,%d) is outside -512..1023 map pixels", parsed.x,
                parsed.y));
          }
          note.points.push_back(parsed);
        }
        const size_t count = note.points.size();
        const bool count_ok =
            note.type == ProposalShapeType::kRect   ? count == 2
            : note.type == ProposalShapeType::kPath ? count >= 2
            // An actor is where a sprite stands, or a move: [from, to].
            : note.type == ProposalShapeType::kActor
                ? (count == 1 || count == 2)
                : count == 1;
        if (!count_ok) {
          return absl::InvalidArgumentError(absl::StrFormat(
              "A %s note needs %s", OptionalString(item, "type"),
              note.type == ProposalShapeType::kRect   ? "2 corner points"
              : note.type == ProposalShapeType::kPath ? "at least 2 points"
              : note.type == ProposalShapeType::kActor
                  ? "1 point, or 2 for a move (from, to)"
                  : "1 point"));
        }
        proposal.notes.push_back(std::move(note));
      }
    }
    if (packet.contains("attachments") && !packet.at("attachments").is_null()) {
      const auto& list = packet.at("attachments");
      if (!list.is_array())
        return absl::InvalidArgumentError("attachments must be an array");
      if (list.size() > kLiveProposalMaxAttachments) {
        return absl::InvalidArgumentError(
            absl::StrFormat("Proposal has more than %d attachments",
                            kLiveProposalMaxAttachments));
      }
      for (const auto& item : list) {
        if (!item.is_object())
          return absl::InvalidArgumentError(
              "Each attachment must be an object");
        LiveProposalAttachment attachment;
        attachment.path = OptionalString(item, "path");
        attachment.sha256 = OptionalString(item, "sha256");
        attachment.caption = OptionalString(item, "caption");
        if (!ValidAttachmentPath(attachment.path)) {
          return absl::InvalidArgumentError(absl::StrFormat(
              "Attachment path \"%s\" must be a .png path inside the packet "
              "folder (relative, no \"..\")",
              attachment.path));
        }
        if (!ValidSha256(attachment.sha256)) {
          return absl::InvalidArgumentError(absl::StrFormat(
              "Attachment %s needs a lowercase hex sha256", attachment.path));
        }
        if (attachment.caption.size() > 200) {
          return absl::InvalidArgumentError(absl::StrFormat(
              "Attachment %s caption is longer than 200 characters",
              attachment.path));
        }
        proposal.attachments.push_back(std::move(attachment));
      }
    }
    if (HasField(packet, "requires")) {
      if (version == 1) {
        return absl::InvalidArgumentError(absl::StrFormat(
            "requires needs schema %s", std::string(kLiveProposalSchemaV2)));
      }
      const auto& list = packet.at("requires");
      if (!list.is_array())
        return absl::InvalidArgumentError("requires must be an array");
      int total = 0;
      for (const auto& item : list) {
        if (!item.is_object())
          return absl::InvalidArgumentError(
              "Each requires entry must be an object");
        LiveProposalPrerequisite prerequisite;
        prerequisite.kind = OptionalString(item, "kind");
        if (prerequisite.kind != "tile16_define") {
          return absl::InvalidArgumentError(absl::StrFormat(
              "requires kind \"%s\" is unknown (known: tile16_define)",
              prerequisite.kind));
        }
        prerequisite.defs = OptionalString(item, "defs");
        if (!item.contains("ids") || !item.at("ids").is_array() ||
            item.at("ids").empty()) {
          return absl::InvalidArgumentError(
              "requires tile16_define needs a non-empty ids array");
        }
        for (const auto& value : item.at("ids")) {
          const int id = Tile16IdValue(value);
          if (id < 0 || id >= tile16_count) {
            return absl::InvalidArgumentError(
                absl::StrFormat("requires names Tile16 0x%X outside 0..0x%X",
                                id, tile16_count - 1));
          }
          if (++total > kLiveProposalMaxRequiredTile16) {
            return absl::InvalidArgumentError(
                absl::StrFormat("requires lists more than %d Tile16 ids",
                                kLiveProposalMaxRequiredTile16));
          }
          prerequisite.tile16_ids.push_back(id);
        }
        proposal.prerequisites.push_back(std::move(prerequisite));
      }
    }
    return proposal;
  } catch (const std::exception& error) {
    return absl::InvalidArgumentError(
        absl::StrFormat("Proposal JSON is invalid: %s", error.what()));
  }
}

absl::Status LoadLiveProposalAttachments(LiveProposal& proposal) {
  if (proposal.attachments.empty())
    return absl::OkStatus();
  namespace fs = std::filesystem;
  const fs::path packet(proposal.packet_path);
  if (!packet.is_absolute()) {
    return absl::FailedPreconditionError(
        "Proposal packet path must be absolute to load attachments");
  }
  // Symlinks are resolved first, so a link (on the file or on a folder above
  // it) that points outside the packet folder is refused.
  std::error_code error;
  const fs::path folder = fs::canonical(packet.parent_path(), error);
  if (error) {
    return absl::NotFoundError("Proposal folder could not be read");
  }
  for (auto& attachment : proposal.attachments) {
    const fs::path file = fs::canonical(folder / attachment.path, error);
    if (error) {
      return absl::NotFoundError(
          absl::StrFormat("Attachment %s could not be read", attachment.path));
    }
    const fs::path inside = file.lexically_relative(folder);
    if (inside.empty() || *inside.begin() == ".." || *inside.begin() == ".") {
      return absl::InvalidArgumentError(
          absl::StrFormat("Attachment %s resolves outside the proposal folder",
                          attachment.path));
    }
    // Regular files only: a FIFO or device would block the UI thread.
    if (!fs::is_regular_file(file, error) || error) {
      return absl::InvalidArgumentError(absl::StrFormat(
          "Attachment %s is not a regular file", attachment.path));
    }
    const auto size = fs::file_size(file, error);
    if (error) {
      return absl::NotFoundError(
          absl::StrFormat("Attachment %s could not be read", attachment.path));
    }
    if (size > kLiveProposalMaxAttachmentBytes) {
      return absl::InvalidArgumentError(absl::StrFormat(
          "Attachment %s is larger than %d MiB", attachment.path,
          kLiveProposalMaxAttachmentBytes >> 20));
    }
    auto bytes = util::ReadBinaryFile(file.string());
    if (!bytes.ok()) {
      return absl::NotFoundError(
          absl::StrFormat("Attachment %s could not be read", attachment.path));
    }
    // The file may have grown between file_size and the read.
    if (bytes->size() > kLiveProposalMaxAttachmentBytes) {
      return absl::InvalidArgumentError(absl::StrFormat(
          "Attachment %s is larger than %d MiB", attachment.path,
          kLiveProposalMaxAttachmentBytes >> 20));
    }
    const std::string_view view(reinterpret_cast<const char*>(bytes->data()),
                                bytes->size());
    if (core::ComputeSourceArtifactSha256(view) != attachment.sha256) {
      return absl::FailedPreconditionError(absl::StrFormat(
          "Attachment %s does not match its sha256", attachment.path));
    }
    // Check the IHDR size before decoding: DecodePng would otherwise allocate
    // buffers for up to 64M pixels before the side limit applies.
    int header_width = 0;
    int header_height = 0;
    if (!util::ReadPngHeaderSize(*bytes, header_width, header_height)) {
      return absl::InvalidArgumentError(
          absl::StrFormat("Attachment %s is not a readable PNG: no IHDR header",
                          attachment.path));
    }
    if (header_width <= 0 || header_height <= 0 ||
        header_width > kLiveProposalMaxAttachmentSide ||
        header_height > kLiveProposalMaxAttachmentSide) {
      return absl::InvalidArgumentError(absl::StrFormat(
          "Attachment %s is %dx%d; each side must be 1..%d px", attachment.path,
          header_width, header_height, kLiveProposalMaxAttachmentSide));
    }
    auto png = util::DecodePng(*bytes);
    if (!png.ok()) {
      return absl::InvalidArgumentError(
          absl::StrFormat("Attachment %s is not a readable PNG: %s",
                          attachment.path, png.status().message()));
    }
    if (png->width != header_width || png->height != header_height) {
      return absl::InvalidArgumentError(absl::StrFormat(
          "Attachment %s decoded to a different size than its header",
          attachment.path));
    }
    std::vector<uint8_t> rgba;
    if (png->indexed) {
      rgba.resize(png->indices.size() * 4);
      for (size_t i = 0; i < png->indices.size(); ++i) {
        const uint8_t index = png->indices[i];
        const auto color = index < png->palette.size()
                               ? png->palette[index]
                               : std::array<uint8_t, 4>{0, 0, 0, 0};
        for (int c = 0; c < 4; ++c)
          rgba[i * 4 + c] = color[c];
      }
    } else {
      rgba = std::move(png->rgba);
    }
    attachment.width = png->width;
    attachment.height = png->height;
    attachment.rgba =
        std::make_shared<const std::vector<uint8_t>>(std::move(rgba));
  }
  return absl::OkStatus();
}

std::vector<int> LiveProposalMaps(const LiveProposal& proposal) {
  std::vector<int> maps;
  for (const auto& cell : proposal.cells) {
    if (std::find(maps.begin(), maps.end(), cell.map_id) == maps.end())
      maps.push_back(cell.map_id);
  }
  return maps;
}

int LiveProposalGroupCellCount(const LiveProposal& proposal, int group) {
  int count = 0;
  for (const auto& cell : proposal.cells)
    count += cell.group == group ? 1 : 0;
  return count;
}

void RefreshLiveProposalDecision(LiveProposal& proposal) {
  // Groups with only notes never take a decision, so they do not count.
  bool any_pending = false;
  bool any_accepted = false;
  bool any_counted = false;
  for (size_t i = 0; i < proposal.groups.size(); ++i) {
    if (LiveProposalGroupCellCount(proposal, static_cast<int>(i)) == 0)
      continue;
    any_counted = true;
    any_pending |=
        proposal.groups[i].decision == LiveProposalDecision::kPending;
    any_accepted |=
        proposal.groups[i].decision == LiveProposalDecision::kAccepted;
  }
  proposal.decision = !any_counted || any_pending
                          ? LiveProposalDecision::kPending
                      : any_accepted ? LiveProposalDecision::kAccepted
                                     : LiveProposalDecision::kRejected;
}

std::optional<LiveProposalCellBounds> LiveProposalGroupBounds(
    const LiveProposal& proposal, int group, int map_id) {
  std::optional<LiveProposalCellBounds> bounds;
  for (const auto& cell : proposal.cells) {
    if (cell.group != group || cell.map_id != map_id)
      continue;
    if (!bounds) {
      bounds = LiveProposalCellBounds{cell.x, cell.y, cell.x, cell.y};
    } else {
      bounds->x0 = std::min(bounds->x0, cell.x);
      bounds->y0 = std::min(bounds->y0, cell.y);
      bounds->x1 = std::max(bounds->x1, cell.x);
      bounds->y1 = std::max(bounds->y1, cell.y);
    }
  }
  return bounds;
}

LiveProposalClassification ClassifyLiveProposal(
    const LiveProposal& proposal,
    const std::function<uint16_t(int map_id, int x, int y)>& current,
    int group) {
  LiveProposalClassification result;
  result.states.reserve(proposal.cells.size());
  for (const auto& cell : proposal.cells) {
    const uint16_t found = current(cell.map_id, cell.x, cell.y);
    const bool counted = group < 0 || cell.group == group;
    if (found == cell.expected) {
      result.states.push_back(LiveProposalCellState::kReady);
      if (counted) {
        result.ready_cells.push_back(cell);
        ++result.ready;
      }
    } else if (found == cell.proposed) {
      result.states.push_back(LiveProposalCellState::kAlreadyApplied);
      if (counted)
        ++result.already_applied;
    } else {
      result.states.push_back(LiveProposalCellState::kConflict);
      if (counted) {
        result.conflict_cells.push_back(
            {cell.x, cell.y, cell.expected, found, cell.map_id});
        ++result.conflicts;
      }
    }
  }
  return result;
}

std::string LiveProposalFeedbackPath(std::string_view packet_path,
                                     std::string_view id) {
  return (std::filesystem::path(packet_path).parent_path() /
          absl::StrFormat("feedback-%s.json", id))
      .string();
}

absl::StatusOr<std::string> BuildLiveProposalFeedback(
    const LiveProposal& proposal, const LiveProposalFeedbackEntry& entry,
    std::string_view existing_json) {
  json history = json::array();
  if (!existing_json.empty()) {
    const auto existing = json::parse(existing_json, nullptr, false);
    if (existing.is_discarded() || !existing.is_object() ||
        !existing.contains("history") || !existing.at("history").is_array()) {
      return absl::FailedPreconditionError(
          "Existing feedback file is not a feedback object; it was left "
          "untouched");
    }
    if (!existing.contains("id") || !existing.at("id").is_string() ||
        existing.at("id").get<std::string>() != proposal.id) {
      return absl::FailedPreconditionError(
          "Existing feedback file belongs to another proposal id; it was left "
          "untouched");
    }
    history = existing.at("history");
  }
  json conflicts = json::array();
  for (const auto& conflict : entry.conflicts) {
    json item = {{"x", conflict.x},
                 {"y", conflict.y},
                 {"expected", conflict.expected},
                 {"found", conflict.found}};
    if (proposal.schema_version >= 2)
      item["map_id"] = conflict.map_id;
    conflicts.push_back(std::move(item));
  }
  int group_index = -1;
  for (size_t i = 0; i < proposal.groups.size(); ++i) {
    if (!entry.group.empty() && proposal.groups[i].id == entry.group)
      group_index = static_cast<int>(i);
  }
  json item = {
      {"decision", entry.decision},
      {"comment", entry.comment},
      {"packet_sha256", proposal.packet_sha256},
      {"cells_total", group_index >= 0
                          ? LiveProposalGroupCellCount(proposal, group_index)
                          : static_cast<int>(proposal.cells.size())},
      {"cells_applied", entry.cells_applied},
      {"already_applied", entry.already_applied},
      {"conflicts", conflicts},
      {"rom_path", entry.rom_path},
      {"at", entry.at_utc}};
  if (!entry.group.empty())
    item["group"] = entry.group;
  if (entry.cell) {
    item["cell"] = {{"map_id", entry.cell->map_id},
                    {"x", entry.cell->x},
                    {"y", entry.cell->y}};
  }
  if (entry.annotation) {
    const auto& a = *entry.annotation;
    // Same shape as a canvas annotation, so the annotation store can import
    // it once it lands; never an applyable edit.
    item["annotation"] = {
        {"target", a.target},
        {"link", a.link},
        {"map_id", a.map_id},
        {"shapes",
         json::array({{{"type", "rect"},
                       {"points", json::array({json::array({a.x0, a.y0}),
                                               json::array({a.x1, a.y1})})}}})},
        {"note", a.note}};
  }
  if (!entry.adjusted_trigger.empty()) {
    json adjusted = json::array();
    for (const auto& cell : entry.adjusted) {
      json one = {{"map_id", cell.map_id}, {"x", cell.x},
                  {"y", cell.y},           {"before", cell.before},
                  {"after", cell.after},   {"in_proposal", cell.in_proposal}};
      if (cell.in_proposal)
        one["proposed"] = cell.proposed;
      adjusted.push_back(std::move(one));
    }
    item["adjusted"] = std::move(adjusted);
    item["trigger"] = entry.adjusted_trigger;
  }
  history.push_back(std::move(item));
  json feedback = {{"schema", kLiveProposalFeedbackSchema},
                   {"id", proposal.id},
                   {"map_id", proposal.map_id},
                   {"status", DecisionName(proposal.decision)},
                   {"history", history}};
  if (proposal.schema_version >= 2) {
    feedback["maps"] = LiveProposalMaps(proposal);
    json groups = json::object();
    for (const auto& group : proposal.groups)
      groups[group.id] = DecisionName(group.decision);
    feedback["groups"] = std::move(groups);
  }
  return feedback.dump(2) + "\n";
}

absl::Status WriteLiveProposalFeedback(const LiveProposal& proposal,
                                       const LiveProposalFeedbackEntry& entry) {
  if (proposal.packet_path.empty())
    return absl::FailedPreconditionError("Proposal has no packet path");
  const std::filesystem::path target =
      proposal.feedback_path.empty()
          ? LiveProposalFeedbackPath(proposal.packet_path, proposal.id)
          : proposal.feedback_path;
  std::string existing;
  std::error_code error;
  if (std::filesystem::exists(target, error)) {
    std::ifstream in(target, std::ios::binary);
    if (!in) {
      return absl::UnavailableError(
          absl::StrFormat("Could not read %s", target.string()));
    }
    existing.assign(std::istreambuf_iterator<char>(in),
                    std::istreambuf_iterator<char>());
    if (existing.empty()) {
      return absl::FailedPreconditionError(absl::StrFormat(
          "%s is empty; it was left untouched", target.string()));
    }
  }
  auto text = BuildLiveProposalFeedback(proposal, entry, existing);
  if (!text.ok()) {
    return absl::Status(
        text.status().code(),
        absl::StrFormat("%s: %s", target.string(), text.status().message()));
  }
  // Unique temp name: two writers never share or clobber a temp file.
  static std::atomic<uint64_t> counter{0};
  auto temp = target;
  temp += absl::StrFormat(".tmp-%08x-%d", std::random_device{}(),
                          counter.fetch_add(1));
  {
    std::ofstream out(temp, std::ios::binary | std::ios::trunc);
    out << *text;
    out.flush();
    if (!out) {
      out.close();
      std::filesystem::remove(temp, error);
      return absl::UnavailableError(
          absl::StrFormat("Could not write %s", temp.string()));
    }
  }
  std::filesystem::rename(temp, target, error);
  if (error) {
    std::filesystem::remove(temp, error);
    return absl::UnavailableError(
        absl::StrFormat("Could not publish %s", target.string()));
  }
  return absl::OkStatus();
}

namespace {

bool ValidGroup(const LiveProposal& proposal, int group) {
  return group >= 0 && group < static_cast<int>(proposal.groups.size());
}

// One group's result line. With several groups the panel and toast name the
// group, so a reader knows which part of the proposal changed.
void SetGroupResult(LiveProposal& proposal, int group, std::string text) {
  auto& target = proposal.groups[group];
  proposal.last_result = proposal.groups.size() > 1
                             ? absl::StrFormat("%s: %s", target.label, text)
                             : text;
  target.last_result = std::move(text);
}

LiveProposalFeedbackEntry BaseEntry(const LiveProposal& proposal, int group,
                                    const LiveProposalHooks& hooks) {
  LiveProposalFeedbackEntry entry;
  entry.rom_path = hooks.rom_path;
  entry.at_utc = hooks.at_utc;
  // A v1 packet has one implicit group; its entries stay v1-shaped.
  if (proposal.schema_version >= 2 && ValidGroup(proposal, group))
    entry.group = proposal.groups[group].id;
  return entry;
}

// The tiles around an accepted group (its bounds plus one cell) right after
// the write; Done adjusting and Save compare against this.
std::vector<LiveProposalTileSnapshot> CaptureAdjustBaseline(
    const LiveProposal& proposal, int group, const LiveProposalHooks& hooks) {
  std::vector<LiveProposalTileSnapshot> baseline;
  for (const int map_id : LiveProposalMaps(proposal)) {
    const auto bounds = LiveProposalGroupBounds(proposal, group, map_id);
    if (!bounds)
      continue;
    for (int y = std::max(0, bounds->y0 - 1);
         y <= std::min(kMapCells - 1, bounds->y1 + 1); ++y) {
      for (int x = std::max(0, bounds->x0 - 1);
           x <= std::min(kMapCells - 1, bounds->x1 + 1); ++x) {
        auto tile = hooks.read(map_id, x, y);
        if (!tile.ok())
          return {};  // no baseline: adjustment capture stays off
        baseline.push_back({map_id, x, y, *tile});
      }
    }
  }
  return baseline;
}

}  // namespace

LiveProposalAnnotationDraft MakeLiveProposalAnnotation(
    const LiveProposal& proposal, int group,
    const std::optional<LiveProposalCellRef>& cell, std::string_view note) {
  LiveProposalAnnotationDraft draft;
  draft.note = std::string(note);
  draft.link = ValidGroup(proposal, group)
                   ? absl::StrFormat("proposal:%s#%s", proposal.id,
                                     proposal.groups[group].id)
                   : absl::StrFormat("proposal:%s", proposal.id);
  constexpr int kTilePx = 16;
  constexpr int kMapPx = kMapCells * kTilePx;
  if (cell) {
    draft.map_id = cell->map_id;
    draft.x0 = cell->x * kTilePx;
    draft.y0 = cell->y * kTilePx;
    draft.x1 = draft.x0 + kTilePx;
    draft.y1 = draft.y0 + kTilePx;
  } else {
    int map_id = proposal.map_id;
    for (const auto& c : proposal.cells) {
      if (c.group == group) {
        map_id = c.map_id;
        break;
      }
    }
    draft.map_id = map_id;
    if (const auto bounds = LiveProposalGroupBounds(proposal, group, map_id)) {
      draft.x0 = bounds->x0 * kTilePx;
      draft.y0 = bounds->y0 * kTilePx;
      draft.x1 = (bounds->x1 + 1) * kTilePx;
      draft.y1 = (bounds->y1 + 1) * kTilePx;
    } else {
      // A notes-only group: frame its notes, else the whole map.
      bool any = false;
      for (const auto& n : proposal.notes) {
        if (n.group != group)
          continue;
        for (const auto& p : n.points) {
          if (!any) {
            draft.map_id = n.map_id;
            draft.x0 = draft.x1 = p.x;
            draft.y0 = draft.y1 = p.y;
            any = true;
          } else if (n.map_id == draft.map_id) {
            draft.x0 = std::min(draft.x0, p.x);
            draft.y0 = std::min(draft.y0, p.y);
            draft.x1 = std::max(draft.x1, p.x);
            draft.y1 = std::max(draft.y1, p.y);
          }
        }
      }
      if (!any) {
        draft.x0 = draft.y0 = 0;
        draft.x1 = draft.y1 = kMapPx;
      } else {
        draft.x1 = std::max(draft.x1, draft.x0 + kTilePx);
        draft.y1 = std::max(draft.y1, draft.y0 + kTilePx);
      }
    }
  }
  draft.target = absl::StrFormat("map:0x%02X", draft.map_id);
  return draft;
}

absl::StatusOr<LiveProposalClassification> ClassifyLiveProposalWith(
    const LiveProposal& proposal, const LiveProposalHooks& hooks, int group) {
  absl::Status read_error = absl::OkStatus();
  auto result = ClassifyLiveProposal(
      proposal,
      [&](int map_id, int x, int y) -> uint16_t {
        auto tile = hooks.read(map_id, x, y);
        if (!tile.ok()) {
          if (read_error.ok())
            read_error = tile.status();
          return 0xFFFF;  // never a valid Tile16: classifies as a conflict
        }
        return *tile;
      },
      group);
  if (!read_error.ok())
    return read_error;
  return result;
}

absl::Status CheckLiveProposalPrerequisites(const LiveProposal& proposal,
                                            const LiveProposalHooks& hooks) {
  if (proposal.prerequisites.empty())
    return absl::OkStatus();
  if (!hooks.tile16_defined) {
    return absl::FailedPreconditionError(
        "Missing prerequisite tile16 defs: this editor cannot check Tile16 "
        "definitions");
  }
  std::vector<std::string> missing;
  std::vector<std::string> sources;
  for (const auto& prerequisite : proposal.prerequisites) {
    bool any_missing = false;
    for (const int id : prerequisite.tile16_ids) {
      auto defined = hooks.tile16_defined(id);
      if (!defined.ok())
        return defined.status();
      if (*defined)
        continue;
      any_missing = true;
      const std::string name = absl::StrFormat("0x%X", id);
      if (std::find(missing.begin(), missing.end(), name) == missing.end())
        missing.push_back(name);
    }
    if (any_missing && !prerequisite.defs.empty() &&
        std::find(sources.begin(), sources.end(), prerequisite.defs) ==
            sources.end()) {
      sources.push_back(prerequisite.defs);
    }
  }
  if (missing.empty())
    return absl::OkStatus();
  return absl::FailedPreconditionError(absl::StrFormat(
      "Missing prerequisite tile16 defs: %s%s", absl::StrJoin(missing, ", "),
      sources.empty() ? ""
                      : absl::StrFormat(" (define them from %s first)",
                                        absl::StrJoin(sources, ", "))));
}

absl::StatusOr<int> AcceptLiveProposalWith(LiveProposal& proposal,
                                           const LiveProposalHooks& hooks,
                                           int group) {
  if (!ValidGroup(proposal, group))
    return absl::InvalidArgumentError("Proposal has no such group");
  if (proposal.groups[group].decision != LiveProposalDecision::kPending) {
    return absl::FailedPreconditionError(proposal.groups.size() > 1
                                             ? "Group is already decided"
                                             : "Proposal is already decided");
  }
  if (LiveProposalGroupCellCount(proposal, group) == 0) {
    return absl::FailedPreconditionError(
        "Group has only notes; nothing to accept");
  }
  // Prerequisites before anything else: a cell that points at a blank Tile16
  // slot would draw garbage. Nothing is written to the map.
  if (auto ready = CheckLiveProposalPrerequisites(proposal, hooks);
      !ready.ok()) {
    LiveProposalFeedbackEntry failed = BaseEntry(proposal, group, hooks);
    failed.decision = "accept_failed";
    failed.comment = std::string(ready.message());
    const auto noted = hooks.write_feedback(proposal, failed);
    SetGroupResult(
        proposal, group,
        absl::StrFormat("Not accepted: %s. No cell was written%s.",
                        ready.message(),
                        noted.ok() ? "" : "; feedback file NOT updated"));
    return ready;
  }
  auto classification = ClassifyLiveProposalWith(proposal, hooks, group);
  if (!classification.ok())
    return classification.status();
  // V2 groups are independently reversible decisions. A partial coastline
  // or doorway is not the group the author reviewed. Keep v1 skip semantics.
  if (proposal.schema_version == 2 && classification->conflicts > 0) {
    const auto& c = classification->conflict_cells.front();
    auto message = absl::StrFormat(
        "Map $%02X (%d,%d) changed. Review this group again. No cells written.",
        c.map_id, c.x, c.y);
    SetGroupResult(proposal, group, message);
    return absl::FailedPreconditionError(message);
  }
  if (classification->ready == 0 && classification->already_applied == 0) {
    return absl::FailedPreconditionError(
        "Every cell conflicts with the current map; nothing to accept");
  }
  // Feedback first: the agent's record must never miss a decision the map
  // already shows. A failed write leaves everything as it was.
  LiveProposal decided = proposal;
  decided.groups[group].decision = LiveProposalDecision::kAccepted;
  RefreshLiveProposalDecision(decided);
  LiveProposalFeedbackEntry entry = BaseEntry(proposal, group, hooks);
  entry.decision = "accepted";
  entry.cells_applied = classification->ready;
  entry.already_applied = classification->already_applied;
  entry.conflicts = classification->conflict_cells;
  if (const auto written = hooks.write_feedback(decided, entry);
      !written.ok()) {
    SetGroupResult(
        proposal, group,
        absl::StrFormat(
            "Not accepted: feedback file could not be written (%s). Nothing "
            "changed; Accept again to retry.",
            written.message()));
    return written;
  }
  const auto fail = [&](const absl::Status& status) {
    LiveProposalFeedbackEntry failed = BaseEntry(proposal, group, hooks);
    failed.decision = "accept_failed";
    failed.comment = std::string(status.message());
    const auto noted = hooks.write_feedback(proposal, failed);
    SetGroupResult(
        proposal, group,
        absl::StrFormat("Not accepted: %s. No cell was written%s.",
                        status.message(),
                        noted.ok() ? "" : "; feedback file NOT updated"));
    return status;
  };
  if (proposal.schema_version == 2) {
    // Feedback may take time. Guard the entire selected footprint, including
    // matching cells that will never enter the write or undo list.
    for (size_t i = 0; i < proposal.cells.size(); ++i) {
      const auto& cell = proposal.cells[i];
      if (cell.group != group)
        continue;
      auto current = hooks.read(cell.map_id, cell.x, cell.y);
      if (!current.ok())
        return fail(current.status());
      const auto prior =
          classification->states[i] == LiveProposalCellState::kAlreadyApplied
              ? cell.proposed
              : cell.expected;
      if (*current != prior) {
        return fail(absl::AbortedError(
            absl::StrFormat("Map $%02X (%d,%d) changed during review",
                            cell.map_id, cell.x, cell.y)));
      }
    }
  }
  int applied = 0;
  if (classification->ready > 0) {
    // The editor checks again at the single guarded write.
    auto result = hooks.apply(classification->ready_cells);
    if (!result.ok())
      return fail(result.status());
    applied = *result;
  }
  auto& target = proposal.groups[group];
  target.decision = LiveProposalDecision::kAccepted;
  target.applied_cells = applied > 0 ? classification->ready_cells
                                     : std::vector<LiveProposalCell>{};
  target.undone = false;
  target.adjust_baseline = CaptureAdjustBaseline(proposal, group, hooks);
  target.last_adjusted_signature.clear();
  RefreshLiveProposalDecision(proposal);
  if (applied == 0 && proposal.schema_version == 2) {
    SetGroupResult(proposal, group, "Accepted: all cells already match");
    return 0;
  }
  SetGroupResult(
      proposal, group,
      absl::StrFormat(
          "Accepted: %s written (one undo step), %s skipped",
          CountLabel(applied, "cell", "cells"),
          CountLabel(classification->conflicts, "conflict", "conflicts")));
  return applied;
}

absl::Status RejectLiveProposalWith(LiveProposal& proposal, std::string comment,
                                    const LiveProposalHooks& hooks, int group) {
  if (!ValidGroup(proposal, group))
    return absl::InvalidArgumentError("Proposal has no such group");
  if (proposal.groups[group].decision != LiveProposalDecision::kPending) {
    return absl::FailedPreconditionError(proposal.groups.size() > 1
                                             ? "Group is already decided"
                                             : "Proposal is already decided");
  }
  LiveProposal decided = proposal;
  decided.groups[group].decision = LiveProposalDecision::kRejected;
  RefreshLiveProposalDecision(decided);
  LiveProposalFeedbackEntry entry = BaseEntry(proposal, group, hooks);
  entry.decision = "rejected";
  entry.comment = std::move(comment);
  if (const auto written = hooks.write_feedback(decided, entry);
      !written.ok()) {
    SetGroupResult(
        proposal, group,
        absl::StrFormat("Not rejected: feedback file could not be written "
                        "(%s). Reject again to retry.",
                        written.message()));
    return written;
  }
  proposal.groups[group].decision = LiveProposalDecision::kRejected;
  RefreshLiveProposalDecision(proposal);
  SetGroupResult(proposal, group, "Rejected; feedback written");
  return absl::OkStatus();
}

absl::Status CommentLiveProposalWith(LiveProposal& proposal,
                                     std::string comment,
                                     const LiveProposalHooks& hooks, int group,
                                     std::optional<LiveProposalCellRef> cell) {
  if (comment.empty())
    return absl::InvalidArgumentError("Comment is empty");
  if (!ValidGroup(proposal, group))
    return absl::InvalidArgumentError("Proposal has no such group");
  if (cell) {
    const bool member = std::any_of(
        proposal.cells.begin(), proposal.cells.end(), [&](const auto& c) {
          return c.group == group && c.map_id == cell->map_id &&
                 c.x == cell->x && c.y == cell->y;
        });
    if (!member) {
      return absl::InvalidArgumentError(absl::StrFormat(
          "Cell (%d,%d) on map 0x%02X is not in group \"%s\"", cell->x, cell->y,
          cell->map_id, proposal.groups[group].id));
    }
  }
  // A comment is a pinned note, never an edit: it records where scawful
  // pointed and nothing in it is ever applied to the map.
  LiveProposalFeedbackEntry entry = BaseEntry(proposal, group, hooks);
  entry.decision = "commented";
  entry.cell = cell;
  entry.annotation = MakeLiveProposalAnnotation(proposal, group, cell, comment);
  entry.comment = std::move(comment);
  const auto written = hooks.write_feedback(proposal, entry);
  if (!written.ok()) {
    SetGroupResult(
        proposal, group,
        absl::StrFormat("Comment NOT written (%s)", written.message()));
    return written;
  }
  std::string pinned;
  if (hooks.pin_annotation) {
    if (const auto pin = hooks.pin_annotation(*entry.annotation); !pin.ok())
      pinned = absl::StrFormat("; canvas pin NOT made (%s)", pin.message());
  }
  SetGroupResult(
      proposal, group,
      absl::StrFormat("Comment sent; proposal stays pending%s", pinned));
  return absl::OkStatus();
}

bool SyncLiveProposalWith(LiveProposal& proposal,
                          const LiveProposalHooks& hooks) {
  bool changed = false;
  for (size_t g = 0; g < proposal.groups.size(); ++g) {
    auto& group = proposal.groups[g];
    if (group.applied_cells.empty())
      continue;
    const bool accepted = group.decision == LiveProposalDecision::kAccepted;
    const bool undone =
        group.undone && group.decision == LiveProposalDecision::kPending;
    if (!accepted && !undone)
      continue;
    bool all_expected = true;
    bool all_proposed = true;
    bool readable = true;
    for (const auto& cell : group.applied_cells) {
      auto tile = hooks.read(cell.map_id, cell.x, cell.y);
      if (!tile.ok()) {
        readable = false;
        break;
      }
      all_expected &= *tile == cell.expected;
      all_proposed &= *tile == cell.proposed;
    }
    if (!readable)
      continue;
    const int index = static_cast<int>(g);
    const int count = static_cast<int>(group.applied_cells.size());
    LiveProposalFeedbackEntry entry = BaseEntry(proposal, index, hooks);
    if (accepted && all_expected) {
      // Back to pending: the ghost returns and Accept works again.
      group.decision = LiveProposalDecision::kPending;
      group.undone = true;
      group.adjust_baseline.clear();
      entry.decision = "undone";
    } else if (undone && all_proposed) {
      // Undo tracks only writes. A matching tile on another map may have
      // changed since review, so infer v2 Redo from the entire group.
      if (proposal.schema_version == 2) {
        for (const auto& cell : proposal.cells) {
          if (cell.group != index)
            continue;
          auto tile = hooks.read(cell.map_id, cell.x, cell.y);
          if (!tile.ok() || *tile != cell.proposed) {
            all_proposed = false;
            break;
          }
        }
        if (!all_proposed)
          continue;
      }
      group.decision = LiveProposalDecision::kAccepted;
      group.undone = false;
      group.adjust_baseline = CaptureAdjustBaseline(proposal, index, hooks);
      group.last_adjusted_signature.clear();
      entry.decision = "redone";
      entry.cells_applied = count;
    } else {
      continue;
    }
    RefreshLiveProposalDecision(proposal);
    const auto written = hooks.write_feedback(proposal, entry);
    SetGroupResult(
        proposal, index,
        absl::StrFormat(
            "%s: %s %s%s", accepted ? "Undone" : "Redone",
            CountLabel(count, "cell", "cells"),
            accepted ? "restored" : "written again",
            written.ok() ? ""
                         : absl::StrFormat(" — feedback file NOT written (%s)",
                                           written.message())));
    changed = true;
  }
  return changed;
}

absl::StatusOr<std::vector<LiveProposalAdjustedCell>>
DiffLiveProposalAdjustments(const LiveProposal& proposal, int group,
                            const LiveProposalHooks& hooks) {
  if (!ValidGroup(proposal, group))
    return absl::InvalidArgumentError("Proposal has no such group");
  const auto& target = proposal.groups[group];
  if (target.decision != LiveProposalDecision::kAccepted ||
      target.adjust_baseline.empty()) {
    return absl::FailedPreconditionError(
        "Only an accepted group can record adjustments");
  }
  std::vector<LiveProposalAdjustedCell> adjusted;
  for (const auto& before : target.adjust_baseline) {
    auto now = hooks.read(before.map_id, before.x, before.y);
    if (!now.ok())
      return now.status();
    if (*now == before.tile)
      continue;
    LiveProposalAdjustedCell cell{before.map_id, before.x, before.y,
                                  before.tile, *now};
    for (const auto& c : proposal.cells) {
      if (c.group == group && c.map_id == before.map_id && c.x == before.x &&
          c.y == before.y) {
        cell.in_proposal = true;
        cell.proposed = c.proposed;
        break;
      }
    }
    adjusted.push_back(cell);
  }
  return adjusted;
}

absl::StatusOr<int> RecordLiveProposalAdjustmentsWith(
    LiveProposal& proposal, int group, const LiveProposalHooks& hooks,
    std::string_view trigger) {
  auto adjusted = DiffLiveProposalAdjustments(proposal, group, hooks);
  if (!adjusted.ok())
    return adjusted.status();
  std::string signature;
  for (const auto& cell : *adjusted) {
    signature += absl::StrFormat("%d:%d:%d:%d;", cell.map_id, cell.x, cell.y,
                                 cell.after);
  }
  auto& target = proposal.groups[group];
  // Save records only a new state; Done adjusting always records, so an
  // empty "adjusted" entry tells the agent the accepted cells were kept.
  if (trigger == "save" &&
      (adjusted->empty() || signature == target.last_adjusted_signature)) {
    return -1;
  }
  LiveProposalFeedbackEntry entry = BaseEntry(proposal, group, hooks);
  entry.decision = "adjusted";
  entry.adjusted_trigger = std::string(trigger);
  entry.adjusted = *adjusted;
  const int count = static_cast<int>(adjusted->size());
  if (const auto written = hooks.write_feedback(proposal, entry);
      !written.ok()) {
    SetGroupResult(
        proposal, group,
        absl::StrFormat("Adjustments NOT recorded (%s)", written.message()));
    return written;
  }
  target.last_adjusted_signature = std::move(signature);
  SetGroupResult(proposal, group,
                 count == 0
                     ? std::string("Adjustments recorded: none")
                     : absl::StrFormat("Adjustments recorded: %s",
                                       CountLabel(count, "cell", "cells")));
  return count;
}

LiveProposalCellPreview ResolveLiveProposalCellPreview(
    LiveProposalView view, LiveProposalDecision decision,
    LiveProposalCellState state) {
  if (decision != LiveProposalDecision::kPending ||
      view == LiveProposalView::kBefore) {
    return {};
  }
  return {.draw_candidate = state == LiveProposalCellState::kReady,
          .draw_status = true,
          .tint_status = view == LiveProposalView::kDiff};
}

namespace {

// Group indices are local to one packet. Compare the authored tiles by place
// and the drawn notes in drawing order, independently of those indices.
auto GroupTiles(const LiveProposal& proposal, int group) {
  std::vector<std::tuple<int, int, int, uint16_t, uint16_t>> tiles;
  for (const auto& cell : proposal.cells) {
    if (cell.group == group)
      tiles.emplace_back(cell.map_id, cell.x, cell.y, cell.expected,
                         cell.proposed);
  }
  std::sort(tiles.begin(), tiles.end());
  return tiles;
}

auto GroupNotes(const LiveProposal& proposal, int group) {
  std::vector<LiveProposalNote> notes;
  for (const auto& note : proposal.notes) {
    if (note.group != group && note.group != -1)
      continue;
    notes.push_back(note);
    notes.back().group = note.group == -1 ? -1 : 0;
  }
  return notes;
}

}  // namespace

absl::StatusOr<int> LiveProposalInbox::Offer(LiveProposal proposal) {
  LiveProposal* previous = Find(proposal.id);
  auto& originals = original_tiles_[proposal.id];
  for (const auto& cell : proposal.cells) {
    const auto it = originals.find({cell.map_id, cell.x, cell.y});
    if (it != originals.end() && it->second != cell.expected) {
      return absl::FailedPreconditionError(absl::StrFormat(
          "Revision changes the original tile at map 0x%02X (%d,%d); "
          "keep expected 0x%04X",
          cell.map_id, cell.x, cell.y, it->second));
    }
  }

  for (const auto& cell : proposal.cells)
    originals.emplace(std::tuple{cell.map_id, cell.x, cell.y}, cell.expected);

  selected_cell_.reset();
  selected_group_ = 0;
  proposal.offer_serial = next_offer_serial_++;
  proposal.decision = LiveProposalDecision::kPending;
  for (auto& group : proposal.groups) {
    group = LiveProposalGroup{.id = std::move(group.id),
                              .label = std::move(group.label),
                              .why = std::move(group.why),
                              .color_rgba = group.color_rgba};
  }
  if (!previous) {
    proposal.feedback_path =
        LiveProposalFeedbackPath(proposal.packet_path, proposal.id);
    proposals_.push_back(std::move(proposal));
    selected_ = static_cast<int>(proposals_.size()) - 1;
    return selected_;
  }

  proposal.feedback_path = previous->feedback_path;
  std::vector<std::string> revised;
  for (int g = 0; g < static_cast<int>(proposal.groups.size()); ++g) {
    auto& group = proposal.groups[g];
    auto prior =
        std::find_if(previous->groups.begin(), previous->groups.end(),
                     [&](const auto& old) { return old.id == group.id; });
    if (prior != previous->groups.end()) {
      const int old = static_cast<int>(prior - previous->groups.begin());
      if (prior->label == group.label && prior->why == group.why &&
          previous->prerequisites == proposal.prerequisites &&
          GroupTiles(*previous, old) == GroupTiles(proposal, g) &&
          GroupNotes(*previous, old) == GroupNotes(proposal, g)) {
        const auto color = group.color_rgba;
        group = *prior;
        group.color_rgba = color;
        for (auto& cell : group.applied_cells)
          cell.group = g;
        continue;
      }
    }
    if (revised.empty())
      selected_group_ = g;
    revised.push_back(group.label);
  }

  if (!revised.empty()) {
    proposal.last_result +=
        absl::StrFormat("  Review: %s.", absl::StrJoin(revised, ", "));
  }
  RefreshLiveProposalDecision(proposal);
  selected_ = static_cast<int>(previous - proposals_.data());
  *previous = std::move(proposal);
  return selected_;
}

void LiveProposalInbox::Clear() {
  original_tiles_.clear();
  proposals_.clear();
  selected_ = -1;
  selected_cell_.reset();
  selected_group_ = 0;
}

LiveProposal* LiveProposalInbox::Find(std::string_view id) {
  for (auto& proposal : proposals_) {
    if (proposal.id == id)
      return &proposal;
  }
  return nullptr;
}

LiveProposal* LiveProposalInbox::Selected() {
  if (selected_ < 0 || selected_ >= static_cast<int>(proposals_.size()))
    return nullptr;
  return &proposals_[selected_];
}

int LiveProposalInbox::PendingCount() const {
  int count = 0;
  for (const auto& proposal : proposals_) {
    if (proposal.decision == LiveProposalDecision::kPending)
      ++count;
  }
  return count;
}

void LiveProposalInbox::Select(int index) {
  if (index >= 0 && index < static_cast<int>(proposals_.size()) &&
      index != selected_) {
    selected_ = index;
    selected_cell_.reset();
    selected_group_ = 0;
  }
}

void LiveProposalInbox::SelectGroup(int group) {
  const auto* proposal = Selected();
  if (proposal == nullptr || group < 0 ||
      group >= static_cast<int>(proposal->groups.size()) ||
      group == selected_group_) {
    return;
  }
  selected_group_ = group;
  selected_cell_.reset();
}

bool LiveProposalInbox::SelectCell(size_t index) {
  const auto* proposal = Selected();
  if (proposal == nullptr || index >= proposal->cells.size()) {
    return false;
  }
  selected_cell_ = index;
  return true;
}

}  // namespace yaze::editor
