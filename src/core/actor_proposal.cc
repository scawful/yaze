#include "core/actor_proposal.h"

#include <algorithm>
#include <cstdint>
#include <set>
#include <stdexcept>
#include "core/custom_gfx_manifest.h"
#include "nlohmann/json.hpp"

namespace yaze::core {
namespace {
using Json = nlohmann::json;
int Integer(const Json& n, int low, int high) {
  if (!n.is_number_integer() || n < low || n > high)
    throw std::invalid_argument("Integer outside its supported range");
  return n.get<int>();
}
std::string Label(const Json& value) {
  auto label = value.get<std::string>();
  if (label.empty() || label.size() > 128 ||
      label.find_first_of("\r\n") != std::string::npos ||
      label.find('\0') != std::string::npos)
    throw std::invalid_argument(
        "Character and frame names need 1..128 characters");
  return label;
}
}  // namespace

bool ActorProposal::HasPlacementChange() const {
  if (instance < 0 || !destination)
    return true;
  const auto& row = expected[instance];
  return (*destination)[0] != row.x || (*destination)[1] != row.y;
}

absl::StatusOr<ActorProposal> ParseActorProposal(std::string_view text) {
  try {
    if (text.size() > 512 * 1024)
      throw std::invalid_argument("Character proposal exceeds 512 KiB");
    const auto root = Json::parse(text);
    ActorProposal p{};
    if (root.at("schema").get<std::string>() != kActorProposalSchema)
      throw std::invalid_argument("Unknown character proposal schema");
    p.id = root.at("id").get<std::string>();
    if (p.id.size() > 64 || !IsSafeCustomGfxAssetId(p.id))
      throw std::invalid_argument("Invalid character proposal id");
    p.name = Label(root.at("name"));
    p.domain = root.at("domain").get<std::string>();
    const bool ow = p.domain == "overworld";
    if (!ow && p.domain != "dungeon")
      throw std::invalid_argument("Choose overworld or dungeon");
    p.target = Integer(root.at("target"), 0, ow ? 255 : 65535);
    p.phase = ow ? Integer(root.at("phase"), 0, 2) : 0;
    p.sprite_id = Integer(root.at("sprite_id"), 0, 255);
    const int max = ow ? 63 : 31;
    const auto& rows = root.at("expected");
    if (!rows.is_array() || rows.size() > 1024)
      throw std::invalid_argument(
          "Expected an ordered list of matching placements");
    for (const auto& row : rows) {
      if (!row.is_array() || row.size() < 5 || row.size() > 6)
        throw std::invalid_argument("Invalid placement guard");
      ActorPlacement a{
          Integer(row[0], 0, max),           Integer(row[1], 0, max),
          Integer(row[2], 0, ow ? 192 : 31), Integer(row[3], 0, ow ? 192 : 1),
          Integer(row[4], 0, ow ? 0 : 2),    {}};
      if (ow && ((a.a | a.b) & 63))
        throw std::invalid_argument(
            "Overworld flags must use the high two bits");
      if (row.size() == 6) {
        if (!ow || !row[5].is_number_integer() || row[5] < 0 ||
            row[5] > UINT32_MAX)
          throw std::invalid_argument("Invalid placement id");
        a.placement_id = row[5].get<uint32_t>();
      }
      p.expected.push_back(a);
    }
    p.instance =
        Integer(root.at("instance"), -1, static_cast<int>(rows.size()) - 1);
    if (root.contains("properties")) {
      if (p.instance != -1)
        throw std::invalid_argument(
            "Properties apply only to new character placements");
      const auto& props = root.at("properties");
      if (!props.is_object())
        throw std::invalid_argument("Expected character properties");
      if (ow) {
        p.insertion_properties = {
            Integer(props.value("x_flags", Json(0)), 0, 192),
            Integer(props.value("y_flags", Json(0)), 0, 192), 0};
        if ((p.insertion_properties[0] | p.insertion_properties[1]) & 63)
          throw std::invalid_argument(
              "Overworld flags must use the high two bits");
      } else {
        p.insertion_properties = {
            Integer(props.value("subtype", Json(0)), 0, 31),
            Integer(props.value("layer", Json(0)), 0, 1),
            Integer(props.value("key_drop", Json(0)), 0, 2)};
      }
    }
    const auto& dst = root.at("destination");
    if (!dst.is_null()) {
      if (!dst.is_array() || dst.size() != 2)
        throw std::invalid_argument("Destination requires [x,y]");
      p.destination = {{Integer(dst[0], 0, max), Integer(dst[1], 0, max)}};
    } else if (p.instance < 0)
      throw std::invalid_argument("New character needs a destination");
    if (root.contains("frame")) {
      const auto& f = root.at("frame");
      ActorFrame frame{f.value("asset", std::string{}),
                       Label(f.at("label")),
                       Integer(f.value("page", Json(0)), 0, 65535),
                       Integer(f.at("width"), 1, 8),
                       Integer(f.value("anchor_x", Json(0)), -64, 64),
                       Integer(f.value("anchor_y", Json(0)), -64, 64),
                       {}};
      if (f.contains("native")) {
        const auto& n = f.at("native");
        if (!frame.asset.empty() || f.contains("page"))
          throw std::invalid_argument("Choose one frame source");
        frame.native = ActorFrame::Native{Integer(n.at("slot"), 0, 7),
                                          Integer(n.at("sheet"), 0, 254),
                                          Integer(n.at("palette"), 0, 7)};
      }
      const auto& tiles = f.at("tiles");
      if ((!frame.native && !IsSafeCustomGfxAssetId(frame.asset)) ||
          !tiles.is_array() || tiles.empty() ||
          tiles.size() > frame.width * 8u || tiles.size() % frame.width)
        throw std::invalid_argument("Invalid manifest frame or tile grid");
      for (const auto& t : tiles)
        frame.tiles.push_back(Integer(t, -1, 63));
      if (f.contains("underlay")) {
        const auto& back = f.at("underlay");
        if (!back.is_array() || back.size() != tiles.size())
          throw std::invalid_argument("Back layer must fit the frame");
        for (const auto& tile : back)
          frame.underlay.push_back(Integer(tile, -1, 63));
      }
      p.frame = std::move(frame);
    }
    if (root.contains("pixels")) {
      const auto& pixels = root.at("pixels");
      if (!pixels.is_array() || pixels.size() > 4096 || !p.frame)
        throw std::invalid_argument("Pixel changes require a bound frame");
      std::set<int> seen;
      for (const auto& v : pixels) {
        if (!v.is_array() || v.size() != 4)
          throw std::invalid_argument("Expected pixel [x,y,before,after]");
        ActorPixel px{Integer(v[0], 0, 127), Integer(v[1], 0, 31),
                      Integer(v[2], 0, 15), Integer(v[3], 0, 15)};
        const int tile = px.x / 8 + 16 * (px.y / 8);
        if (!seen.insert(px.y * 128 + px.x).second || px.before == px.after ||
            (p.frame->native && (px.before > 7 || px.after > 7)) ||
            (std::find(p.frame->tiles.begin(), p.frame->tiles.end(), tile) ==
                 p.frame->tiles.end() &&
             std::find(p.frame->underlay.begin(), p.frame->underlay.end(),
                       tile) == p.frame->underlay.end()))
          throw std::invalid_argument(
              "Repeated, unchanged or out-of-frame pixel");
        p.pixels.push_back(px);
      }
    }
    if (!p.HasPlacementChange() && p.pixels.empty())
      throw std::invalid_argument("Character proposal has no changes");
    return p;
  } catch (const std::exception& e) {
    return absl::InvalidArgumentError(e.what());
  }
}

absl::Status CheckActorPlacement(const ActorProposal& p,
                                 const std::vector<ActorPlacement>& live) {
  if (p.instance < -1 ||
      (p.instance >= 0 && static_cast<size_t>(p.instance) >= p.expected.size()))
    return absl::InvalidArgumentError(
        "Character instance is outside the original placement list");
  if (live.size() == p.expected.size()) {
    for (size_t i = 0; i < live.size(); ++i) {
      auto row = live[i];
      if (!p.expected[i].placement_id)
        row.placement_id.reset();
      if (row != p.expected[i])
        return absl::FailedPreconditionError(
            "A matching character changed since this offer");
    }
    return absl::OkStatus();
  }
  return absl::FailedPreconditionError(
      "The number of matching characters changed since this offer");
}

absl::Status CheckActorRevision(const ActorProposal& a,
                                const ActorProposal& b) {
  if (a.domain != b.domain || a.target != b.target || a.phase != b.phase ||
      a.sprite_id != b.sprite_id ||
      a.insertion_properties != b.insertion_properties ||
      a.instance != b.instance || a.expected != b.expected ||
      (a.frame && b.frame &&
       (a.frame->asset != b.frame->asset || a.frame->page != b.frame->page ||
        a.frame->native != b.frame->native)))
    return absl::FailedPreconditionError(
        "Revision changed the original character or artwork binding");
  for (const auto& p : a.pixels)
    for (const auto& q : b.pixels)
      if (p.x == q.x && p.y == q.y && p.before != q.before)
        return absl::FailedPreconditionError(
            "Revision changed an original pixel guard");
  return absl::OkStatus();
}
}  // namespace yaze::core
