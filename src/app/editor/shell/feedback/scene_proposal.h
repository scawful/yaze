#ifndef YAZE_APP_EDITOR_SHELL_FEEDBACK_SCENE_PROPOSAL_H_
#define YAZE_APP_EDITOR_SHELL_FEEDBACK_SCENE_PROPOSAL_H_

#include <string>
#include <string_view>

#include "absl/strings/numbers.h"
#include "absl/strings/strip.h"
#include "app/editor/dungeon/door_color_proposal.h"
#include "app/editor/overworld/live_proposal.h"
#include "nlohmann/json.hpp"

namespace yaze::editor {

// Only accept locations or guarded cell changes. Build the actual packet
// locally, so a reply cannot choose a path, attachments, or another target.
inline std::string BuildSceneProposal(std::string_view target,
                                      std::string_view id,
                                      std::string_view reply,
                                      const nlohmann::json& doors = nullptr) {
  using Json = nlohmann::json;
  const bool dungeon = absl::ConsumePrefix(&target, "dungeon.room.");
  if (!dungeon && !absl::ConsumePrefix(&target, "overworld.map."))
    return {};
  int index = -1;
  if (target.size() != 3 || !absl::SimpleHexAtoi(target, &index) || index < 0 ||
      reply.size() > 16384)
    return {};
  auto input = Json::parse(reply, nullptr, false);
  if (!input.is_object() || !input.contains("target") ||
      input["target"] != index || !input["title"].is_string())
    return {};
  const auto title = input["title"].get<std::string>();
  if (title.empty() || title.size() > 120)
    return {};
  if (dungeon && input.contains("door")) {
    auto packet = MakeDoorColorPacket(input, doors, index);
    return packet.is_null() ? "" : packet.dump();
  }
  if (dungeon) {
    if (!input["x"].is_number_integer() || !input["y"].is_number_integer())
      return {};
    Json shape = {{"room", index},
                  {"type", "marker"},
                  {"label", title},
                  {"tile", Json::array({input["x"], input["y"]})}};
    Json layer = {{"id", "report"}, {"shapes", Json::array({shape})}};
    Json packet = {{"format", kProposalOverlayFormat},
                   {"version", 1},
                   {"title", title},
                   {"rooms", Json::array({index})},
                   {"layers", Json::array({layer})}};
    auto text = packet.dump();
    return ParseDungeonProposalOverlay(text, index).ok() ? text : "";
  }
  const auto& cells = input["cells"];
  if (!cells.is_array() || cells.empty() || cells.size() > 64)
    return {};
  for (const auto& cell : cells) {
    if (!cell.is_object() || cell.size() != 4)
      return {};
    for (auto key : {"x", "y", "expected", "proposed"}) {
      if (!cell.contains(key) || !cell.at(key).is_number_integer())
        return {};
    }
  }
  Json packet = {{"schema", kLiveProposalSchema},
                 {"id", id},
                 {"title", title},
                 {"map_id", index},
                 {"cells", cells}};
  auto text = packet.dump();
  // The live offer checks the actual project's bounds and expected Tile16s.
  return ParseLiveProposal(text, index + 1, 65536).ok() ? text : "";
}

}  // namespace yaze::editor
#endif  // YAZE_APP_EDITOR_SHELL_FEEDBACK_SCENE_PROPOSAL_H_
