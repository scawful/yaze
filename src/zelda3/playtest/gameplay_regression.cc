#include "zelda3/playtest/gameplay_regression.h"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <map>
#include <set>
#include <utility>

#include "absl/status/status.h"
#include "absl/strings/str_format.h"
#include "util/macro.h"
#include "zelda3/playtest/gameplay_recording.h"

namespace yaze::zelda3::playtest {
namespace {
using absl::StrFormat;
using internal::InRange;
using internal::Observation;
using internal::Recording;
using Json = nlohmann::json;
namespace fs = std::filesystem;

bool Text(const Json& item, const char* key) {
  return item.contains(key) && item[key].is_string() &&
         !item[key].get_ref<const std::string&>().empty() &&
         item[key].get_ref<const std::string&>().find('\0') ==
             std::string::npos;
}

bool Number(const Json& item, const char* key, int low, int high) {
  return item.contains(key) && InRange(item[key], low, high);
}

absl::Status Validate(const Json& c) {
  auto bad = [](std::string reason) {
    return absl::InvalidArgumentError(reason);
  };
  if (!Text(c, "name") || !Text(c, "kind") || !Text(c, "run"))
    return bad("Each check needs a name, kind and run");
  const bool timeline = c["kind"] == "timeline";
  const bool arrival = c["kind"] == "arrival",
             control = c["kind"] == "control" || timeline;
  if (!arrival && !control && c["kind"] != "pose")
    return bad("Choose arrival, pose, control or timeline");
  std::set<std::string> fields = {"name", "kind", "run", "room", "area"};
  if (timeline && (c.contains("room") || c.contains("area")))
    return bad("A timeline crosses scenes, omit room and area");
  if (c.contains("module") || c.contains("submodule")) {
    if (c["kind"] != "control" || c.contains("room") || c.contains("area") ||
        !Number(c, "module", 0, 255) || !Number(c, "submodule", 0, 255))
      return bad(
          "A module control needs both module and submodule and no "
          "room or area");
    if (c["module"] == 7 || c["module"] == 9 || c["module"] == 14)
      return bad("Use a room or area for gameplay and message controls");
    fields.insert({"module", "submodule"});
  } else if (!timeline &&
             (c.contains("room") == c.contains("area") ||
              !(Number(c, "room", 0, 65535) || Number(c, "area", 0, 255)))) {
    return bad("Specify one numeric room or area");
  }
  if (arrival || control) {
    const int limit = timeline ? 65536 : 18000;
    fields.insert({"from", "to"});
    if (!Number(c, "from", 1, 10000000) || !Number(c, "to", 1, 10000000) ||
        c["to"] < c["from"] ||
        c["to"].get<int>() - c["from"].get<int>() >= limit)
      return bad(
          StrFormat("Specify an inclusive range of 1 to %d frames", limit));
  } else {
    fields.insert("frame");
    if (!Number(c, "frame", 1, 10000000))
      return bad("Missing pose frame");
  }
  if (control) {
    fields.insert("baseline");
    if (!Text(c, "baseline"))
      return bad("Control needs a separate baseline");
  } else {
    fields.insert({"actor", "slot", "pieces", "state", "subtype"});
    if (!Number(c, "slot", 0, 15) || !Number(c, "actor", 0, 255) ||
        (c.contains("state") && !Number(c, "state", 0, 255)) ||
        (c.contains("subtype") && !Number(c, "subtype", 0, 255)))
      return bad("Invalid sprite slot, actor, animation state or subtype");
    if (!c.contains("pieces") || !c["pieces"].is_array() || c["pieces"].empty())
      return bad("Require at least one visible OAM piece");
    std::set<int> indices;
    for (const auto& p : c["pieces"]) {
      if (p.size() != 4u + p.count("priority") + p.count("hflip") +
                          p.count("vflip") + p.count("dx") + p.count("dy") ||
          p.contains("dx") != p.contains("dy") ||
          (p.contains("dx") &&
           (!Number(p, "dx", -64, 64) || !Number(p, "dy", -64, 64))) ||
          (p.contains("priority") && !Number(p, "priority", 0, 3)) ||
          (p.contains("hflip") && !p["hflip"].is_boolean()) ||
          (p.contains("vflip") && !p["vflip"].is_boolean()) ||
          !Number(p, "index", 0, 127) || !Number(p, "tile", 0, 511) ||
          !Number(p, "palette", 0, 7) || !p.contains("large") ||
          !p["large"].is_boolean() ||
          !indices.insert(p["index"].get<int>()).second)
        return bad(
            "Each piece needs a distinct index, 9-bit tile, palette and large "
            "flag");
    }
    if (arrival) {
      fields.insert(
          {"placement", "load_subtype", "return_frame", "killed_mask"});
      if (c.contains("load_subtype") && !Number(c, "load_subtype", 0, 255))
        return bad("Invalid load subtype");
      if (!c.contains("room") || !Number(c, "placement", 0, 127) ||
          !Number(c, "subtype", 0, 255) || c["from"] == c["to"])
        return bad(
            "Arrival needs a dungeon placement, subtype and at least two "
            "frames");
      if (c.contains("return_frame") || c.contains("killed_mask")) {
        if (!Number(c, "return_frame", c["to"].get<int>() + 1, 10000000) ||
            !Number(c, "killed_mask", 1, 65535) ||
            c["placement"].get<int>() >= 16 ||
            c["killed_mask"].get<int>() != (1 << c["placement"].get<int>()))
          return bad(
              "A return needs a later frame and the defeated placement's bit "
              "mask");
      }
    }
  }
  for (const auto& [key, value] : c.items()) {
    if (!fields.count(key))
      return bad("Unexpected check field: " + key);
  }
  return absl::OkStatus();
}

// An incomplete trace is not a successful test and is not evidence of a
// broken sprite. Only observed contradictions become "fail".
absl::Status Missing(int f, const std::string& what) {
  return absl::FailedPreconditionError(StrFormat("f%d: %s", f, what));
}

void Fail(GameplayCheck& result, int frame, const std::string& detail) {
  result.status = "fail";
  result.first_frame = frame;
  result.summary = StrFormat("f%d: %s", frame, detail);
}

bool AtPlace(const Observation& frame, const Json& spec) {
  // The death menu retains the last map number. Qualify it by its own
  // module and exact step, without counting it as a visit to that map.
  if (spec.contains("module"))
    return frame.module == spec["module"] &&
           frame.submodule == spec["submodule"];
  // A message can retain either scene's old room/area number. Only the
  // explicit indoor flag identifies the scene behind it.
  if (frame.module == 14)
    return spec.contains("room")
               ? frame.indoors == 1 && frame.room == spec["room"]
               : frame.indoors == 0 && frame.area == spec["area"];
  if (spec.contains("room"))
    return frame.module == 7 && frame.room == spec["room"];
  return frame.module == 9 && frame.area == spec["area"];
}

int Tile(const Json& e) {
  return e["page"].get<int>() * 256 + e["tile"].get<int>();
}

absl::Status CheckPose(const Recording& run, const Json& spec, int f,
                       GameplayCheck& check) {
  const auto it = run.frames.find(f);
  if (it == run.frames.end() || !it->second.has_actors)
    return Missing(f, "Missing frame or actor list");
  const auto& frame = it->second;
  if (!AtPlace(frame, spec))
    return Missing(f, "Expected scene was not recorded");
  ASSIGN_OR_RETURN(auto oam, run.ReadOam(f));
  RETURN_IF_ERROR(run.ReadPixels(f).status());
  check.image = run.Image(f);
  const int slot = spec["slot"], id = spec["actor"];
  auto actor_it = frame.actors.find(slot);
  if (actor_it == frame.actors.end() || actor_it->second.id != id) {
    Fail(check, f, StrFormat("Actor $%02X missing from slot %d", id, slot));
    check.first_actor = f;
    return absl::OkStatus();
  }
  const auto& actor = actor_it->second;
  if ((spec.contains("state") ||
       (spec.contains("subtype") && check.kind == "pose")) &&
      !frame.has_states)
    return Missing(f, "No recorded actor state for this pose");
  if ((spec.contains("state") && actor.state != spec["state"]) ||
      (spec.contains("subtype") && frame.has_states &&
       actor.subtype != spec["subtype"]))
    return Missing(f, "Recorded actor is in a different state or subtype");
  check.details.push_back(StrFormat("f%d  Actor $%02X in slot %d at (%d, %d)",
                                    f, id, slot, actor.x, actor.y));
  if (frame.has_states)
    check.details.push_back(
        StrFormat("State %d, subtype %d", actor.state, actor.subtype));
  for (const auto& wanted : spec["pieces"]) {
    const int index = wanted["index"];
    auto e = std::find_if(oam.begin(), oam.end(), [index](const Json& row) {
      return row["index"] == index;
    });
    if (e == oam.end() || !(*e)["visible"].get<bool>()) {
      Fail(check, f, StrFormat("OAM %d is missing or hidden", index));
      check.first_oam = f;
      return absl::OkStatus();
    }
    const int x = (*e)["x"], y = (*e)["y"];
    // The room/camera evidence rule refers to the OBJ origin, not to a
    // sliver of a clipped piece or a tile in the HUD.
    // Pin hand-checked offsets when more than one actor is nearby or a
    // raised piece is further than a small sprite's ordinary footprint.
    const int dx = x - actor.x, dy = y - actor.y;
    const bool attached = wanted.contains("dx")
                              ? dx == wanted["dx"] && dy == wanted["dy"]
                              : std::abs(dx) <= 24 && std::abs(dy) <= 24;
    if (x < 0 || x > 255 || y < 24 || y > 216 || !attached) {
      Fail(check, f,
           StrFormat(
               "OAM %d is offscreen or detached from slot %d (offset %d, %d)",
               index, slot, dx, dy));
      check.first_oam = f;
      return absl::OkStatus();
    }
    auto describe = [](int tile, const Json& p) {
      return StrFormat("$%03X palette %d (%dx%d)", tile,
                       p["palette"].get<int>(), p["large"].get<bool>() ? 16 : 8,
                       p["large"].get<bool>() ? 16 : 8);
    };
    const std::string actual = describe(Tile(*e), *e);
    check.details.push_back(
        StrFormat("OAM %d at (%d, %d)  %s", index, x, y, actual));
    for (const char* field : {"priority", "hflip", "vflip"}) {
      if (wanted.contains(field) && wanted[field] != (*e)[field]) {
        Fail(check, f,
             StrFormat("OAM %d %s expected %s, found %s", index, field,
                       wanted[field].dump(), (*e)[field].dump()));
        check.first_oam = f;
        return absl::OkStatus();
      }
    }
    if (Tile(*e) != wanted["tile"] || (*e)["palette"] != wanted["palette"] ||
        (*e)["large"] != wanted["large"]) {
      Fail(check, f,
           StrFormat("OAM %d expected %s, found %s", index,
                     describe(wanted["tile"], wanted), actual));
      check.first_oam = f;
      return absl::OkStatus();
    }
  }
  check.status = "pass";
  const auto count = spec["pieces"].size();
  check.summary = StrFormat("f%d: actor $%02X and %d visible OAM %s matched", f,
                            id, count, count == 1 ? "piece" : "pieces");
  return absl::OkStatus();
}

absl::Status CheckArrival(const Recording& run, const Json& spec,
                          GameplayCheck& check) {
  const int from = spec["from"], to = spec["to"], slot = spec["slot"];
  const int on_return = spec.value("return_frame", -1);
  const int mask = spec.value("killed_mask", 0);
  if (std::max(to, on_return) > run.inputs.back().end)
    return Missing(to, "Recording ends before the requested visit");
  ASSIGN_OR_RETURN(auto samples, run.ReadSlot(slot, from, to, on_return));
  const int subtype = spec["subtype"].get<int>();
  const int load_subtype = spec.value("load_subtype", subtype);
  int paused = 0;
  for (int f = from; f <= to; ++f) {
    if (!samples.count(f))
      return Missing(f, "Gap in continuous sprite trace");
    const auto& s = samples.at(f);
    if (!s.indoors || (s.module != 7 && s.module != 14) ||
        s.room != spec["room"] || s.sprite_room != s.room ||
        s.world != samples.at(from).world)
      return Missing(f, "The room, world or loaded sprite list changed");
    ++check.frames_checked;
    if (f == from &&
        (s.id != spec["actor"] || s.placement != spec["placement"] ||
         s.subtype != load_subtype || !s.state ||
         (spec.contains("load_subtype") && s.state != 8) ||
         (s.actor_x > -16 && s.actor_x < 256 && s.actor_y > -16 &&
          s.actor_y < 224)))
      return Missing(f, "Start on the placed actor's offscreen load");
    if (s.state == 0 || s.id != spec["actor"] ||
        s.placement != spec["placement"] ||
        s.subtype != (f == from ? load_subtype : subtype) ||
        (s.killed & mask)) {
      check.first_actor = f;
      Fail(check, f,
           StrFormat("Slot %d lost placed actor $%02X before the visible pose",
                     slot, spec["actor"].get<int>()));
      check.details.push_back(StrFormat(
          "State %d, placement %d, subtype %d, position (%d, %d), defeated "
          "bits $%04X",
          s.state, s.placement, s.subtype, s.actor_x, s.actor_y, s.killed));
      if (run.ReadPixels(to).ok())
        check.image = run.Image(to);
      return absl::OkStatus();
    }
    if (f != from && s.paused) {
      ++paused;
      const auto& prev = samples.at(f - 1);
      if (s.camera_x + s.actor_x != prev.camera_x + prev.actor_x ||
          s.camera_y + s.actor_y != prev.camera_y + prev.actor_y) {
        check.first_actor = f;
        Fail(check, f, "Actor moved in world coordinates while paused");
        return absl::OkStatus();
      }
    }
  }
  check.details.push_back(StrFormat(
      "From f%d to f%d, %d paused samples held position", from, to, paused));
  RETURN_IF_ERROR(CheckPose(run, spec, to, check));
  if (check.status != "pass")
    return absl::OkStatus();
  const auto& end = samples.at(to);
  const auto& view = run.frames.at(to);
  const auto& actor = view.actors.at(slot);
  if (end.x != view.x || end.y != view.y || end.camera_x != view.camera_x ||
      end.camera_y != view.camera_y || end.actor_x != actor.x ||
      end.actor_y != actor.y)
    return Missing(to, "Slot trace and recorded frame do not agree");
  if (on_return > 0) {
    if (!samples.count(on_return) || !run.frames.count(on_return))
      return Missing(on_return, "Missing return sample");
    const auto& last = samples.at(on_return);
    const auto& back = run.frames.at(on_return);
    if (last.indoors != 1 || last.module != 7 || last.submodule != 0 ||
        back.submodule != 0 || last.room != end.room || last.x != back.x ||
        last.y != back.y || last.camera_x != back.camera_x ||
        last.camera_y != back.camera_y || last.sprite_room != end.room ||
        last.world != end.world || !AtPlace(back, spec) || !back.has_actors ||
        back.x != view.x || back.y != view.y ||
        back.camera_x != view.camera_x || back.camera_y != view.camera_y)
      return Missing(on_return,
                     "Return needs the same room, player and camera");
    // Coming back to the same coordinates after combat does not exercise a
    // reload. During a scroll the player room can change before its actor list.
    // Require at least one settled visit in a different loaded room.
    auto away = samples.upper_bound(to);
    for (; away != samples.end() && away->first < on_return; ++away) {
      const auto& visit = away->second;
      if (visit.module != 7 || visit.submodule != 0 || visit.room == end.room ||
          visit.room < 0 || visit.room >= 0x140 ||
          visit.sprite_room != visit.room || visit.world != end.world)
        continue;
      auto observed = run.frames.find(away->first);
      if (observed != run.frames.end()) {
        const auto& frame = observed->second;
        if (frame.room != visit.room || frame.module != visit.module ||
            frame.submodule != visit.submodule || frame.x != visit.x ||
            frame.y != visit.y || frame.camera_x != visit.camera_x ||
            frame.camera_y != visit.camera_y)
          return Missing(away->first,
                         "Intervening room and slot trace disagree");
      }
      break;
    }
    if (away == samples.end() || away->first >= on_return)
      return Missing(on_return,
                     "Return needs a settled slot sample in another room "
                     "between visits. Record --trace-slots through re-entry.");
    check.details.push_back(
        StrFormat("f%d  Entered room $%03X before returning", away->first,
                  away->second.room));
    ++check.frames_checked;
    RETURN_IF_ERROR(run.ReadPixels(on_return).status());
    check.baseline_image = run.Image(to);
    check.baseline_sha256 = run.sha256;
    check.image = run.Image(on_return);
    ++check.frames_checked;
    if ((last.killed & mask) != mask ||
        (last.id == spec["actor"] && last.state) ||
        (back.actors.count(slot) && back.actors.at(slot).id == spec["actor"])) {
      check.first_actor = on_return;
      Fail(check, on_return, "The defeated placement was not clear on return");
      return absl::OkStatus();
    }
    check.details.push_back(StrFormat(
        "f%d: defeated mask $%04X set and slot clear", on_return, mask));
  }
  check.summary =
      StrFormat("Slot %d survived the scroll and matched at f%d%s", slot, to,
                on_return > 0 ? ", cleared on return" : "");
  return absl::OkStatus();
}

std::string FirstOamDelta(const Json& before, const Json& after) {
  auto describe = [](const Json& row) {
    return StrFormat("OAM %d $%03X palette %d at (%d, %d)",
                     row["index"].get<int>(), Tile(row),
                     row["palette"].get<int>(), row["x"].get<int>(),
                     row["y"].get<int>());
  };
  const auto mismatch =
      std::mismatch(before.begin(), before.end(), after.begin(), after.end());
  if (mismatch.first == before.end())
    return "Added " + describe(*mismatch.second);
  if (mismatch.second == after.end())
    return "Removed " + describe(*mismatch.first);
  return describe(*mismatch.first) + " -> " + describe(*mismatch.second);
}

absl::Status CheckControl(const Recording& run, const Recording& baseline,
                          const Json& spec, GameplayCheck& check) {
  const int from = spec["from"], to = spec["to"];
  std::error_code ec;
  if (run.runtime == baseline.runtime ||
      fs::equivalent(run.root, baseline.root, ec) || ec)
    return absl::InvalidArgumentError("Use two independent recording sessions");
  if (std::min(run.inputs.back().end, baseline.inputs.back().end) < to)
    return Missing(to, "Control tape ended early");
  int mismatch = internal::FirstInputDifference(run, baseline, to);
  if (mismatch > 0)
    return Missing(mismatch,
                   "Different controller input before comparison ended");
  check.details.push_back(
      StrFormat("Controller inputs match from frame 1 through %d", to));
  const bool timeline = check.kind == "timeline";
  if (timeline)
    check.details.push_back(
        "State trace across rooms. Use a control for a frame-by-frame screen "
        "and OAM comparison.");
  int has_timing = -1;
  for (int f = from; f <= to; ++f) {
    auto left = baseline.frames.find(f), right = run.frames.find(f);
    if (left == baseline.frames.end() || right == run.frames.end() ||
        !left->second.has_actors || !right->second.has_actors)
      return Missing(f, "Control needs both complete captures without gaps");
    const auto& a = left->second;
    const auto& b = right->second;
    if (timeline &&
        (!a.has_states || !b.has_states || a.tick < 0 || b.tick < 0))
      return Missing(f,
                     "A timeline needs the game counter, facing and actor "
                     "states on both runs");
    if (!timeline && !AtPlace(a, spec))
      return Missing(f, "Baseline outside the requested scene");
    if (!timeline && b.module == 14 && b.indoors < 0)
      return Missing(f, "Need the indoor flag while a message is open");
    if (a.has_states != b.has_states)
      return Missing(f, "Only one trace has animation states");
    if (has_timing == -1)
      has_timing = a.tick >= 0;
    if ((a.tick >= 0) != has_timing || (b.tick >= 0) != has_timing)
      return Missing(f, "Timing and facing coverage differs or has gaps");

    auto note = [&](int& first, const char* category,
                    const std::string& reason) {
      if (first >= 0)
        return;
      first = f;
      if (check.first_frame < 0) {
        check.first_frame = f;
        check.summary = StrFormat("f%d  %s", f, reason);
      }
      check.details.push_back(StrFormat("f%d  %s", f, reason));
      const bool pair =
          !timeline || (baseline.ReadPixels(f).ok() && run.ReadPixels(f).ok());
      check.previews.push_back({category, pair ? run.Image(f) : "",
                                pair ? baseline.Image(f) : "", f,
                                check.details.back()});
    };
    if (a.indoors >= 0 && b.indoors >= 0 && a.indoors != b.indoors)
      note(check.first_scene, "Scene",
           StrFormat("Indoor flag %d -> %d", a.indoors, b.indoors));
    if (a.module != b.module || a.submodule != b.submodule ||
        a.room != b.room || a.area != b.area)
      note(check.first_scene, "Scene",
           StrFormat("Module %d.%d room $%03X area $%02X -> %d.%d room $%03X "
                     "area $%02X",
                     a.module, a.submodule, a.room, a.area, b.module,
                     b.submodule, b.room, b.area));
    if (a.tick != b.tick)
      note(check.first_tick, "Tick",
           StrFormat("Game counter %d -> %d", a.tick, b.tick));
    if (a.actors != b.actors) {
      for (int s = 0; s < 16 && check.first_actor == -1; ++s) {
        const auto x = a.actors.find(s), y = b.actors.find(s);
        if (x == a.actors.end() && y == b.actors.end())
          continue;
        if (x == a.actors.end() || y == b.actors.end()) {
          note(check.first_actor, "Actor",
               StrFormat("Slot %d %s", s,
                         x == a.actors.end() ? "appeared" : "disappeared"));
        } else if (x->second != y->second) {
          auto label = [](const internal::Actor& t) {
            std::string text = StrFormat("$%02X (%d, %d)", t.id, t.x, t.y);
            if (t.state >= 0)
              text += StrFormat(" state %d subtype %d", t.state, t.subtype);
            return text;
          };
          note(check.first_actor, "Actor",
               StrFormat("Actor slot %d  %s -> %s", s, label(x->second),
                         label(y->second)));
        }
      }
    }
    if (a.x != b.x || a.y != b.y)
      note(check.first_player, "Player",
           StrFormat("Player (%d, %d) -> (%d, %d)", a.x, a.y, b.x, b.y));
    if (a.facing != b.facing)
      note(check.first_player, "Player",
           StrFormat("Facing %d -> %d", a.facing, b.facing));
    if (a.camera_x != b.camera_x || a.camera_y != b.camera_y)
      note(check.first_camera, "Camera",
           StrFormat("Camera (%d, %d) -> (%d, %d)", a.camera_x, a.camera_y,
                     b.camera_x, b.camera_y));
    if (a.hp != b.hp)
      note(check.first_hp, "HP", StrFormat("HP %d -> %d", a.hp, b.hp));
    if (timeline) {
      ++check.frames_checked;
      continue;
    }
    ASSIGN_OR_RETURN(auto left_oam, baseline.ReadOam(f));
    ASSIGN_OR_RETURN(auto right_oam, run.ReadOam(f));
    ASSIGN_OR_RETURN(auto left_rgba, baseline.ReadPixels(f));
    ASSIGN_OR_RETURN(auto right_rgba, run.ReadPixels(f));
    ++check.frames_checked;
    if (check.first_oam < 0 && left_oam != right_oam)
      note(check.first_oam, "OAM", FirstOamDelta(left_oam, right_oam));
    if (check.first_pixels < 0 && left_rgba != right_rgba)
      note(check.first_pixels, "Pixels", "First visible pixel change");
  }
  const int preview = check.first_pixels > 0  ? check.first_pixels
                      : check.first_frame > 0 ? check.first_frame
                                              : to;
  check.details.push_back(
      run.frames.at(from).tick < 0
          ? "Earlier recording format without game counter or facing."
          : "Compared game counter and facing on each frame.");
  if (timeline) {
    check.status = check.first_frame < 0 ? "pass" : "fail";
    if (check.first_frame < 0)
      check.summary = StrFormat(
          "%d matching state observations across scenes. Images and OAM were "
          "not compared.",
          check.frames_checked);
    if (baseline.ReadPixels(preview).ok() && run.ReadPixels(preview).ok()) {
      check.baseline_image = baseline.Image(preview);
      check.image = run.Image(preview);
    }
    return absl::OkStatus();
  }
  check.baseline_image = baseline.Image(preview);
  check.image = run.Image(preview);
  check.details.push_back(
      StrFormat("Default preview at f%d, reference on the left", preview));
  if (check.first_frame < 0) {
    check.status = "pass";
    check.summary = StrFormat(
        "%d matching captures including actors, player, camera, HP, OAM and "
        "pixels",
        check.frames_checked);
  } else {
    check.status = "fail";
  }
  return absl::OkStatus();
}

class Suite {
 public:
  Suite(fs::path base, const Json& recordings)
      : base_(std::move(base)), recordings_(recordings) {}

  absl::Status Check(const Json& spec, GameplayCheck& out) {
    ASSIGN_OR_RETURN(auto run, Open(spec["run"]));
    out.run_sha256 = run->sha256;
    if (out.kind == "control" || out.kind == "timeline") {
      ASSIGN_OR_RETURN(auto baseline, Open(spec["baseline"]));
      out.baseline_sha256 = baseline->sha256;
      return CheckControl(*run, *baseline, spec, out);
    }
    if (out.kind == "arrival")
      return CheckArrival(*run, spec, out);
    RETURN_IF_ERROR(CheckPose(*run, spec, spec["frame"], out));
    out.frames_checked = 1;
    return absl::OkStatus();
  }

 private:
  absl::StatusOr<const Recording*> Open(const std::string& name) {
    if (auto cached = cache_.find(name); cached != cache_.end())
      return &cached->second;
    if (!recordings_.contains(name))
      return absl::InvalidArgumentError("Unknown recording " + name);
    const auto& input = recordings_[name];
    if (!Text(input, "path") || !Text(input, "sha256") || input.size() != 2)
      return absl::InvalidArgumentError("Each recording needs path and sha256");
    ASSIGN_OR_RETURN(auto run,
                     Recording::Open(base_ / input["path"].get<std::string>(),
                                     input["sha256"]));
    return &cache_.emplace(name, std::move(run)).first->second;
  }
  fs::path base_;
  const Json& recordings_;
  std::map<std::string, Recording> cache_;
};

}  // namespace

bool GameplayReport::passed() const {
  return !checks.empty() &&
         std::all_of(checks.begin(), checks.end(),
                     [](const GameplayCheck& c) { return c.status == "pass"; });
}

std::string ProjectGameplaySuite(const std::string& project_file) {
  if (project_file.empty())
    return {};
  std::error_code ec;
  fs::path folder(project_file);
  if (!fs::is_directory(folder, ec))
    folder = folder.parent_path();
  const auto path = folder / ".workspace" / "yaze" / "gameplay-checks.json";
  return fs::is_regular_file(path, ec) ? path.string() : "";
}

absl::StatusOr<GameplayReport> CheckGameplaySuite(const std::string& path) {
  std::error_code ec;
  fs::path absolute = fs::absolute(path, ec);
  if (ec)
    return absl::InvalidArgumentError("Cannot resolve suite path");
  if (fs::is_directory(absolute, ec) || absolute.extension() == ".yaze") {
    const auto suite_path = ProjectGameplaySuite(absolute.string());
    if (suite_path.empty())
      return absl::NotFoundError(
          "No .workspace/yaze/gameplay-checks.json in this project");
    absolute = suite_path;
  }
  ASSIGN_OR_RETURN(auto suite, internal::ReadDocument(absolute, 1024 * 1024));
  if (!suite.is_object() || suite.size() != 3 || !suite.contains("schema") ||
      suite["schema"] != "yaze.gameplay-checks.v1" ||
      !suite.contains("recordings") || !suite["recordings"].is_object() ||
      suite["recordings"].empty() || suite["recordings"].size() > 64 ||
      !suite.contains("checks") || !suite["checks"].is_array() ||
      suite["checks"].empty() || suite["checks"].size() > 128)
    return absl::InvalidArgumentError(
        "Expected yaze.gameplay-checks.v1 with 1-64 recordings and 1-128 "
        "checks");
  Suite reader(absolute.parent_path(), suite["recordings"]);
  GameplayReport report;
  std::set<std::string> names;
  for (const auto& spec : suite["checks"]) {
    RETURN_IF_ERROR(Validate(spec));
    GameplayCheck out;
    out.kind = spec["kind"];
    out.name = spec["name"];
    if (!names.insert(out.name).second)
      return absl::InvalidArgumentError("Duplicate gameplay check name: " +
                                        out.name);
    auto status = reader.Check(spec, out);
    if (!status.ok()) {
      out.status = "incomplete";
      out.summary = std::string(status.message());
    }
    report.checks.push_back(std::move(out));
  }
  return report;
}

}  // namespace yaze::zelda3::playtest
