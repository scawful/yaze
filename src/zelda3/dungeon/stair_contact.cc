#include "zelda3/dungeon/stair_contact.h"

#include <algorithm>
#include <charconv>
#include <fstream>
#include <tuple>

#include "absl/strings/str_cat.h"
#include "core/source_artifact_publisher.h"
#include "nlohmann/json.hpp"

namespace yaze::zelda3 {
namespace {
using Json = nlohmann::json;

bool SameKind(const StairContactMember& m, const StairContactTrace& t) {
  return m.object_id == t.object_id && m.size == t.size && m.list == t.list;
}

std::string ContactDigest(const std::vector<const StairContactTrace*>& members,
                          const StairContactTrace& stair) {
  Json rows = Json::array();
  for (const auto* t : members) {
    std::vector<std::array<int, 5>> tiles;
    for (const auto& w : t->writes)
      tiles.push_back({w.layer, w.x_tile - stair.x, w.y_tile - stair.y,
                       w.tile_id, w.flags});
    std::sort(tiles.begin(), tiles.end());
    rows.push_back({t->object_id, t->size, t->list, t->x - stair.x,
                    t->y - stair.y, tiles});
  }
  return core::ComputeSourceArtifactSha256(rows.dump());
}
}  // namespace

absl::StatusOr<std::vector<StairContactFamily>> ReadStairContactLibrary(
    const std::filesystem::path& path) {
  std::ifstream in(path);
  if (!in)
    return absl::NotFoundError("Cannot open stair contact library " +
                               path.string());
  try {
    const Json data = Json::parse(in);
    if (data.at("schema_version") != 1 || data.at("unit") != "tile8" ||
        !data.at("families").is_array())
      return absl::InvalidArgumentError("Expected a v1 Tile8 contact library");
    std::vector<StairContactFamily> result;
    for (const auto& f : data.at("families")) {
      StairContactFamily family{f.at("name").get<std::string>(),
                                f.at("source").at("room_id").get<std::string>(),
                                f.at("contact_sha256").get<std::string>(),
                                {}};
      if (family.digest.size() != 64 ||
          family.digest.find_first_not_of("0123456789abcdef") !=
              std::string::npos)
        return absl::InvalidArgumentError("Invalid contact SHA-256");
      for (const auto& m : f.at("members")) {
        auto id = m.at("object_id").get<std::string>();
        int raw = 0;
        if (!id.starts_with("0x"))
          return absl::InvalidArgumentError("Expected a hex contact object ID");
        auto [end, err] =
            std::from_chars(id.data() + 2, id.data() + id.size(), raw, 16);
        if (err != std::errc() || end != id.data() + id.size() || raw < 0 ||
            raw > 0xfff)
          return absl::InvalidArgumentError("Invalid contact object ID");
        family.members.push_back({raw, m.at("size").get<int>(),
                                  m.at("list").get<int>(),
                                  m.at("dx").get<int>(), m.at("dy").get<int>(),
                                  m.at("role") == "stair"});
      }
      if (std::count_if(family.members.begin(), family.members.end(),
                        [](const auto& m) { return m.stair; }) != 1)
        return absl::InvalidArgumentError(
            "Contact must have one measured stair");
      for (const auto& m : family.members)
        if (m.size < 0 || m.size > 15 || m.list < 0 || m.list > 2 ||
            m.dx < -63 || m.dx > 63 || m.dy < -63 || m.dy > 63 ||
            (m.stair && (m.dx != 0 || m.dy != 0)))
          return absl::InvalidArgumentError("Invalid contact member geometry");
      result.push_back(std::move(family));
    }
    return result;
  } catch (const Json::exception& e) {
    return absl::InvalidArgumentError(
        absl::StrCat("Invalid stair contact library: ", e.what()));
  }
}

std::vector<StairContactFinding> InspectStairContactCell(
    const std::vector<StairContactFamily>& families,
    const std::vector<StairContactTrace>& instances, int x, int y,
    const std::array<StairContactFinalOwner, 2>& owners) {
  std::vector<StairContactFinding> findings;
  for (const auto& f : families) {
    const auto anchor = std::find_if(f.members.begin(), f.members.end(),
                                     [](const auto& m) { return m.stair; });
    if (anchor == f.members.end())
      continue;
    for (const auto& stair : instances) {
      if (!SameKind(*anchor, stair) ||
          !std::any_of(
              stair.writes.begin(), stair.writes.end(),
              [=](const auto& w) { return w.x_tile == x && w.y_tile == y; }))
        continue;
      StairContactFinding base{f.name, f.source_room, f.digest, "unknown",
                               "",     stair.index};
      std::vector<const StairContactTrace*> members;
      for (const auto& m : f.members) {
        const StairContactTrace* member = nullptr;
        for (const auto& t : instances) {
          if (!SameKind(m, t) || t.x != stair.x + m.dx || t.y != stair.y + m.dy)
            continue;
          if (member != nullptr) {
            base.reason = "ambiguous_member";
            break;
          }
          member = &t;
        }
        if (!base.reason.empty())
          break;
        if (!member) {
          base.reason = "unmeasured_assembly";
          break;
        }
        members.push_back(member);
      }
      if (base.reason.empty() && ContactDigest(members, stair) != f.digest)
        base.reason = "member_writes_differ_from_donor";
      if (!base.reason.empty()) {
        findings.push_back(base);
        continue;
      }
      const bool ordered = std::is_sorted(
          members.begin(), members.end(), [](const auto* a, const auto* b) {
            return std::tie(a->list, a->index) < std::tie(b->list, b->index);
          });
      for (int bg = 0; bg < 2; ++bg) {
        StairContactFinding finding = base;
        finding.background = bg;
        for (const auto* t : members)
          for (const auto& w : t->writes)
            if (w.layer == bg && w.x_tile == x && w.y_tile == y)
              finding.expected_index = t->index;
        if (finding.expected_index < 0)
          continue;
        finding.final_index = owners[bg].room_object_index;
        if (!ordered) {
          finding.verdict = "violated";
          finding.reason = "member_draw_order";
        } else if (!owners[bg].known) {
          finding.reason = "unresolved_final_writer";
        } else if (finding.final_index != finding.expected_index) {
          finding.verdict = "violated";
          finding.reason = "cell_overwritten";
        } else {
          finding.verdict = "satisfied";
          finding.reason = "measured_cell_owner";
        }
        findings.push_back(std::move(finding));
      }
    }
  }
  return findings;
}
}  // namespace yaze::zelda3
