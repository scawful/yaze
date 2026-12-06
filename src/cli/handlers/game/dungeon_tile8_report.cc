#include "cli/handlers/game/dungeon_tile8_report.h"

#include <algorithm>
#include <sstream>
#include <tuple>
#include <vector>

#include "absl/strings/str_format.h"
#include "nlohmann/json.hpp"

namespace yaze::cli::handlers {
namespace {
using Json = nlohmann::json;

auto ReviewOrder(const Json* cell) {
  const auto& budget = cell->at("budget").get_ref<const std::string&>();
  // Put named decoration with the fewest affected rooms on the first page.
  int rank = 2;
  if (budget == "discretionary_retirement_review")
    rank = 0;
  if (budget == "protected")
    rank = 1;
  return std::tuple(rank, cell->at("room_counts").size(),
                    cell->at("storage").get_ref<const std::string&>(),
                    cell->at("tile").get<int>());
}
}  // namespace

std::string FormatDungeonTile8Report(const Json& report) {
  const auto& coverage = report.at("coverage");
  std::ostringstream out;
  out << "ROM " << report.at("rom_role").get_ref<const std::string&>() << "  "
      << report.at("rom_sha256").get_ref<const std::string&>() << "\n";
  out << "Decoded " << coverage.at("rooms_decoded") << " of "
      << coverage.at("requested_rooms") << " requested rooms ("
      << coverage.at("declared_rooms") << " declared). "
      << coverage.at("skipped_rooms").size() << " skipped, "
      << coverage.at("unresolved_sources").size() << " unresolved sources.\n";
  out << "Cells in this selection";
  for (const auto& [name, count] : report.at("budget_counts").items()) {
    out << "  " << name << " " << count;
  }
  out << "\n";
  for (const auto& plane : coverage.at("expanded_window")) {
    out << "Expanded sheets, ";
    if (plane.at("world").is_null())
      out << "global fallback";
    else
      out << "world " << plane.at("world");
    out << "  " << plane.at("claimed_count") << " claimed, "
        << plane.at("unclaimed_count") << " unclaimed, "
        << plane.at("unresolved").size() << " unresolved.\n";
  }

  std::vector<const Json*> cells;
  for (const auto& cell : report.at("tiles"))
    cells.push_back(&cell);
  const size_t shown = std::min<size_t>(24, cells.size());
  std::partial_sort(cells.begin(), cells.begin() + shown, cells.end(),
                    [](const Json* a, const Json* b) {
                      return ReviewOrder(a) < ReviewOrder(b);
                    });
  for (size_t i = 0; i < shown; ++i) {
    const auto& cell = *cells[i];
    const auto& identity = cell.at("identities").front();
    out << "\n"
        << absl::StrFormat("$%02X / $%02X", identity.at("sheet").get<int>(),
                           cell.at("tile").get<int>())
        << "  " << cell.at("storage").get_ref<const std::string&>() << "  "
        << cell.at("budget").get_ref<const std::string&>() << "\n  ";
    const auto& rooms = cell.at("room_counts");
    out << rooms.size() << (rooms.size() == 1 ? " room" : " rooms")
        << " with references";
    for (size_t r = 0; r < std::min<size_t>(8, rooms.size()); ++r) {
      out << absl::StrFormat(" $%03X", rooms[r].at("room").get<int>());
    }
    if (rooms.size() > 8)
      out << " ...";
    out << "  |  " << cell.at("resident_room_count") << " rooms load this sheet"
        << "  |  " << cell.at("matching_tile_count") << " exact art matches\n";
    const auto& owners = cell.at("references");
    for (size_t r = 0; r < std::min<size_t>(4, owners.size()); ++r) {
      const auto& owner = owners[r];
      out << "  " << owner.at("role").get_ref<const std::string&>() << "  "
          << owner.at("name").get_ref<const std::string&>();
      const int id = owner.at("id").get<int>();
      if (id >= 0)
        out << absl::StrFormat(" ($%03X)", id);
      out << "\n";
    }
    if (owners.size() > 4)
      out << "  and " << owners.size() - 4 << " other reference groups\n";
  }
  if (shown < cells.size())
    out << "\nShowing " << shown << " of " << cells.size() << " cells.\n";
  out << "\nUse --format=json for every owner, room, sheet alias and matching "
         "cell. "
         "Alternate entrances, overworld and sprite uses, and untraced "
         "routines require separate review.\n";
  return out.str();
}
}  // namespace yaze::cli::handlers
