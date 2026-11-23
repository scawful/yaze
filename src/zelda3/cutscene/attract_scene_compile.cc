#include "zelda3/cutscene/attract_scene_compile.h"

#include <algorithm>
#include <cstdlib>
#include <numeric>
#include <string>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/strings/str_format.h"

namespace yaze::zelda3 {

namespace {

constexpr char kPageZeroSheet[] = "0A";
constexpr uint8_t kNoPose = 0xFF;
constexpr uint8_t kLinearShift = 0xFF;

absl::Status CompileError(const AttractScene& scene, const std::string& text) {
  return absl::InvalidArgumentError(
      absl::StrFormat("attract compile: scene %s: %s", scene.id, text));
}

std::string HexBytes(const std::vector<uint8_t>& values) {
  std::string out;
  for (size_t i = 0; i < values.size(); ++i) {
    if (i != 0) {
      out += ",";
    }
    out += absl::StrFormat("$%02X", values[i]);
  }
  return out;
}

std::string HexWords(const std::vector<int>& values) {
  std::string out;
  for (size_t i = 0; i < values.size(); ++i) {
    if (i != 0) {
      out += ",";
    }
    out += absl::StrFormat("$%04X", values[i] & 0xFFFF);
  }
  return out;
}

int SignedByte(uint8_t value) {
  return value >= 0x80 ? static_cast<int>(value) - 0x100 : value;
}

// One axis of a shift-profile move: the offset is the step, limited to the
// distance, in the direction of the distance.
int ShiftAxisOffset(int distance, int step) {
  if (distance == 0) {
    return 0;
  }
  const int magnitude = std::abs(distance);
  const int offset = magnitude < step ? magnitude : step;
  return distance < 0 ? -offset : offset;
}

// One axis of a linear move: |distance| * elapsed / duration, low byte.
int LinearAxisOffset(int distance, int elapsed, int duration) {
  if (distance == 0 || duration == 0) {
    return 0;
  }
  const int magnitude = std::abs(distance);
  const int offset = ((magnitude * elapsed) / duration) & 0xFF;
  return distance < 0 ? -offset : offset;
}

}  // namespace

AttractPoseBytes CompileAttractPose(const AttractPose& pose) {
  std::vector<const AttractPosePiece*> pieces;
  pieces.reserve(pose.pieces.size());
  for (const auto& piece : pose.pieces) {
    pieces.push_back(&piece);
  }
  std::stable_sort(pieces.begin(), pieces.end(),
                   [](const AttractPosePiece* a, const AttractPosePiece* b) {
                     return a->oam > b->oam;
                   });
  AttractPoseBytes bytes;
  for (const AttractPosePiece* piece : pieces) {
    bytes.x.push_back(
        static_cast<uint8_t>((pose.origin_x + piece->x - 24) & 0xFF));
    bytes.y.push_back(
        static_cast<uint8_t>((pose.origin_y + piece->y - 32) & 0xFF));
    bytes.tile.push_back(static_cast<uint8_t>(piece->tile & 0xFF));
    const int page = piece->sheet != kPageZeroSheet ? 1 : 0;
    bytes.prop.push_back(static_cast<uint8_t>(
        (0x30 | (piece->palette << 1) | page | piece->flip) & 0xFF));
    bytes.size.push_back(piece->size == 16 ? 2 : 0);
  }
  return bytes;
}

int ChooseAttractTrackShift(int timer_start, int timer_end, int dx, int dy) {
  const int duration = timer_start - timer_end;
  const int magnitude = std::max(std::abs(dx), std::abs(dy));
  if (duration == 0 || magnitude == 0) {
    return 0;
  }
  const bool axis_aligned = (std::abs(dx) == 0 || std::abs(dx) == magnitude) &&
                            (std::abs(dy) == 0 || std::abs(dy) == magnitude);
  for (int shift = 0; shift < 8; ++shift) {
    if ((magnitude << shift) == duration && axis_aligned) {
      return shift;
    }
  }
  return kLinearShift;
}

absl::StatusOr<AttractCompiledScene> CompileAttractScene(
    const AttractSceneSet& set, const AttractScene& scene) {
  AttractCompiledScene compiled;
  const int actor_count = static_cast<int>(scene.actors.size());

  // The engine draws records in table order and the first record gets the
  // lowest OAM slots, so actors lower on the screen go first.
  std::vector<int> order(actor_count);
  std::iota(order.begin(), order.end(), 0);
  std::stable_sort(order.begin(), order.end(), [&scene](int a, int b) {
    return scene.actors[a].y > scene.actors[b].y;
  });

  compiled.actor_record.assign(actor_count, -1);
  compiled.actor_shadow_record.assign(actor_count, -1);

  const auto add_record = [&](int actor_index, const std::string& pose_name,
                              bool is_shadow) -> absl::Status {
    const AttractActor& actor = scene.actors[actor_index];
    const int pose = FindAttractPose(set, pose_name);
    if (pose < 0) {
      return CompileError(
          scene, absl::StrFormat("actor %s uses missing pose \"%s\"", actor.id,
                                 pose_name));
    }
    const int x = actor.x - scene.camera_x;
    const int y = actor.y - scene.camera_y;
    if (x < 0 || x >= kAttractViewportWidth || y < 0 ||
        y >= kAttractViewportHeight) {
      return CompileError(
          scene, absl::StrFormat("actor %s at (%d, %d) is outside the %dx%d "
                                 "camera window at (%d, %d)",
                                 actor.id, actor.x, actor.y,
                                 kAttractViewportWidth, kAttractViewportHeight,
                                 scene.camera_x, scene.camera_y));
    }
    compiled.records.push_back({.pose = pose,
                                .x = x,
                                .y = y,
                                .actor = actor_index,
                                .is_shadow = is_shadow});
    return absl::OkStatus();
  };

  for (int actor_index : order) {
    compiled.actor_record[actor_index] =
        static_cast<int>(compiled.records.size());
    if (auto status =
            add_record(actor_index, scene.actors[actor_index].pose, false);
        !status.ok()) {
      return status;
    }
  }
  for (int actor_index : order) {
    if (!scene.actors[actor_index].shadow) {
      continue;
    }
    if (set.shadow_pose.empty()) {
      return CompileError(
          scene, absl::StrFormat("actor %s has a shadow but the set has no "
                                 "shadow_pose",
                                 scene.actors[actor_index].id));
    }
    compiled.actor_shadow_record[actor_index] =
        static_cast<int>(compiled.records.size());
    if (auto status = add_record(actor_index, set.shadow_pose, true);
        !status.ok()) {
      return status;
    }
  }
  if (compiled.records.size() > 0xFF) {
    return CompileError(scene, "more than 255 cast records");
  }

  size_t piece_total = 0;
  for (const auto& record : compiled.records) {
    piece_total += set.poses[record.pose].pieces.size();
  }
  if (piece_total > kAttractOamSlots) {
    return CompileError(
        scene, absl::StrFormat("the cast needs %d OAM pieces; the limit is %d",
                               piece_total, kAttractOamSlots));
  }

  for (int track_index = 0; track_index < static_cast<int>(scene.tracks.size());
       ++track_index) {
    const AttractTrack& track = scene.tracks[track_index];
    const std::string where =
        absl::StrFormat("track %d (%s)", track_index, track.actor);
    const int actor_index = FindAttractActor(scene, track.actor);
    if (actor_index < 0) {
      return CompileError(scene, where + " names a missing actor");
    }

    int timer_start = kAttractTimerAlways;
    int timer_end = kAttractTimerAlways;
    if (!track.always) {
      timer_start = scene.frames - track.start;
      timer_end = scene.frames - track.end;
      if (timer_end > timer_start) {
        return CompileError(scene, where + " ends before it starts");
      }
      if (timer_end < 0 || timer_start >= kAttractTimerAlways) {
        return CompileError(
            scene, absl::StrFormat(
                       "%s runs from frame %d to %d; the card timer "
                       "covers frames %d to %d",
                       where, track.start, track.end,
                       scene.frames - (kAttractTimerAlways - 1), scene.frames));
      }
    }

    int pose_byte = kNoPose;
    if (!track.pose.empty()) {
      pose_byte = FindAttractPose(set, track.pose);
      if (pose_byte < 0) {
        return CompileError(
            scene,
            absl::StrFormat("%s uses missing pose \"%s\"", where, track.pose));
      }
    }

    const int shift = track.shift.has_value()
                          ? *track.shift
                          : ChooseAttractTrackShift(timer_start, timer_end,
                                                    track.dx, track.dy);

    const int shadow_record = compiled.actor_shadow_record[actor_index];
    bool include_shadow = shadow_record >= 0;
    if (track.shadow.has_value()) {
      if (*track.shadow && shadow_record < 0) {
        return CompileError(scene,
                            where + " drives a shadow but its actor has none");
      }
      include_shadow = *track.shadow;
    }

    struct Target {
      int record;
      int pose;
      uint8_t flags;
    };
    std::vector<Target> targets = {
        {compiled.actor_record[actor_index], pose_byte, track.flags}};
    if (include_shadow && shadow_record >= 0) {
      targets.push_back(
          {shadow_record, kNoPose,
           static_cast<uint8_t>(track.flags & ~kAttractTrackFlipH)});
    }
    for (const Target& target : targets) {
      // A row that moves nothing, sets no pose and has no visibility flag
      // does nothing in the engine, so it is not written.
      if (track.dx == 0 && track.dy == 0 && target.pose == kNoPose &&
          (target.flags & ~kAttractTrackPoseOnStart) == 0) {
        continue;
      }
      AttractTrackRow row;
      row.track = track_index;
      row.bytes = {static_cast<uint8_t>(target.record),
                   static_cast<uint8_t>(timer_start & 0xFF),
                   static_cast<uint8_t>((timer_start >> 8) & 0xFF),
                   static_cast<uint8_t>(timer_end & 0xFF),
                   static_cast<uint8_t>((timer_end >> 8) & 0xFF),
                   static_cast<uint8_t>(track.dx & 0xFF),
                   static_cast<uint8_t>(track.dy & 0xFF),
                   static_cast<uint8_t>(target.pose),
                   target.flags,
                   static_cast<uint8_t>(shift)};
      compiled.rows.push_back(row);
    }
  }
  return compiled;
}

absl::StatusOr<std::string> GenerateAttractPoseTables(
    const AttractSceneSet& set, const AttractGenerateOptions& options) {
  const std::string prefix = set.name + "_";
  std::vector<std::string> lines = {
      absl::StrFormat("; Generated by %s.", options.generator_label),
      "; Bank $58; AttractRoyal_DrawPoseLong consumes arrays with Y "
      "descending.",
  };

  static constexpr const char* kArrayNames[] = {"x", "y", "char", "prop",
                                                "size"};
  for (const auto& pose : set.poses) {
    const AttractPoseBytes bytes = CompileAttractPose(pose);
    const std::vector<uint8_t>* arrays[] = {&bytes.x, &bytes.y, &bytes.tile,
                                            &bytes.prop, &bytes.size};
    lines.emplace_back();
    for (int i = 0; i < 5; ++i) {
      lines.push_back(absl::StrFormat("%s%s_%s: db %s", prefix, pose.name,
                                      kArrayNames[i], HexBytes(*arrays[i])));
    }
  }
  for (const char* array_name : kArrayNames) {
    std::string pointers;
    for (size_t i = 0; i < set.poses.size(); ++i) {
      if (i != 0) {
        pointers += ",";
      }
      pointers +=
          absl::StrFormat("%s%s_%s", prefix, set.poses[i].name, array_name);
    }
    lines.emplace_back();
    lines.push_back(absl::StrFormat("%sPose_%s:", prefix, array_name));
    lines.push_back("  dl " + pointers);
  }
  {
    std::vector<uint8_t> counts;
    for (const auto& pose : set.poses) {
      counts.push_back(static_cast<uint8_t>(pose.pieces.size()));
    }
    lines.emplace_back();
    lines.push_back(prefix + "PoseCounts:");
    lines.push_back("  db " + HexBytes(counts));
  }

  std::string cast_pointers;
  std::string track_pointers;
  for (const auto& scene : set.scenes) {
    auto compiled = CompileAttractScene(set, scene);
    if (!compiled.ok()) {
      return compiled.status();
    }
    std::vector<uint8_t> cast = {
        static_cast<uint8_t>(compiled->records.size())};
    for (const auto& record : compiled->records) {
      cast.push_back(static_cast<uint8_t>(record.pose));
      cast.push_back(static_cast<uint8_t>(record.x));
      cast.push_back(static_cast<uint8_t>(record.y));
    }
    lines.emplace_back();
    lines.push_back(absl::StrFormat("%sCast_%s:", prefix, scene.id));
    lines.push_back("  db " + HexBytes(cast));

    lines.emplace_back();
    lines.push_back(absl::StrFormat("%sTracks_%s:", prefix, scene.id));
    for (const auto& row : compiled->rows) {
      lines.push_back("  db " + HexBytes(std::vector<uint8_t>(
                                    row.bytes.begin(), row.bytes.end())));
    }
    lines.push_back("  db $FF");

    if (!cast_pointers.empty()) {
      cast_pointers += ",";
      track_pointers += ",";
    }
    cast_pointers += absl::StrFormat("%sCast_%s", prefix, scene.id);
    track_pointers += absl::StrFormat("%sTracks_%s", prefix, scene.id);
  }
  lines.emplace_back();
  lines.push_back(prefix + "CastPointers:");
  lines.push_back("  dw " + cast_pointers);
  lines.emplace_back();
  lines.push_back(prefix + "TrackPointers:");
  lines.push_back("  dw " + track_pointers);

  std::string text;
  for (const auto& line : lines) {
    text += line;
    text += "\n";
  }
  return text;
}

absl::StatusOr<std::string> GenerateAttractCardTable(
    const AttractSceneSet& set) {
  if (set.scenes.empty()) {
    return absl::InvalidArgumentError("attract compile: the set has no scenes");
  }
  const int first_scene = set.scenes.front().scene_index;
  for (size_t i = 0; i < set.scenes.size(); ++i) {
    const int expected = first_scene + static_cast<int>(i);
    if (set.scenes[i].scene_index != expected) {
      return absl::InvalidArgumentError(absl::StrFormat(
          "attract compile: scene %s has scene_index %d; the card table needs "
          "consecutive scene numbers, so it must be %d",
          set.scenes[i].id, set.scenes[i].scene_index, expected));
    }
  }

  const std::string prefix = set.name + "_";
  std::vector<uint8_t> entrance, main_group, sub_group, spriteset;
  std::vector<uint8_t> common_sheet, palette0, palette1, palette2, gfx_pages;
  std::vector<int> camera_x, camera_y, frames, message;
  for (const auto& scene : set.scenes) {
    const AttractSceneGraphics& gfx = scene.graphics;
    entrance.push_back(static_cast<uint8_t>(scene.entrance));
    main_group.push_back(static_cast<uint8_t>(gfx.main_group.value_or(0xFF)));
    sub_group.push_back(static_cast<uint8_t>(gfx.sub_group.value_or(0xFF)));
    spriteset.push_back(static_cast<uint8_t>(gfx.spriteset));
    common_sheet.push_back(static_cast<uint8_t>(gfx.common_sprite_sheet));
    palette0.push_back(static_cast<uint8_t>(gfx.sprite_palettes[0]));
    palette1.push_back(static_cast<uint8_t>(gfx.sprite_palettes[1]));
    palette2.push_back(static_cast<uint8_t>(gfx.sprite_palettes[2]));
    gfx_pages.push_back(static_cast<uint8_t>(gfx.actor_window_bytes >> 8));
    camera_x.push_back(scene.camera_x);
    camera_y.push_back(scene.camera_y);
    frames.push_back(scene.frames);
    message.push_back(scene.message);
  }

  std::vector<std::string> lines = {
      absl::StrFormat("; Generated by yaze from attract scene set \"%s\". Do "
                      "not edit by hand.",
                      set.name),
      absl::StrFormat("; Column N is the card shown when $23 = "
                      "!%sCardFirstScene + N.",
                      prefix),
      "; Bank $58; the card loader reads these with long addressing.",
      "",
      absl::StrFormat("!%sCardFirstScene = $%02X", prefix, first_scene),
      absl::StrFormat("!%sCardCount = $%02X", prefix,
                      static_cast<int>(set.scenes.size())),
  };
  const auto add_bytes = [&](const char* name, const char* comment,
                             const std::vector<uint8_t>& values) {
    lines.emplace_back();
    lines.push_back(absl::StrFormat("%sCard%s: ; %s", prefix, name, comment));
    lines.push_back("  db " + HexBytes(values));
  };
  const auto add_words = [&](const char* name, const char* comment,
                             const std::vector<int>& values) {
    lines.emplace_back();
    lines.push_back(absl::StrFormat("%sCard%s: ; %s", prefix, name, comment));
    lines.push_back("  dw " + HexWords(values));
  };
  add_bytes("Entrance", "dungeon entrance ID", entrance);
  add_bytes("MainGroup", "$0AA1 after the room loads; $FF keeps it",
            main_group);
  add_bytes("SubGroup", "$0AA2 after the room loads; $FF keeps it", sub_group);
  add_bytes("Spriteset", "$0AA3", spriteset);
  add_bytes("CommonSheet", "$0AA4", common_sheet);
  add_bytes("SpritePalette0", "$0AAC", palette0);
  add_bytes("SpritePalette1", "$0AAD", palette1);
  add_bytes("SpritePalette2", "$0AAE", palette2);
  add_bytes("GfxPages", "actor window upload length, high byte", gfx_pages);
  add_words("CameraX", "$E0", camera_x);
  add_words("CameraY", "$E6", camera_y);
  add_words("Frames", "$64", frames);
  add_words("Message", "$1CF0", message);

  std::string edit_pointers;
  for (const auto& scene : set.scenes) {
    if (!edit_pointers.empty()) {
      edit_pointers += ",";
    }
    edit_pointers += absl::StrFormat("%sPaletteEdits_%s", prefix, scene.id);
  }
  lines.emplace_back();
  lines.push_back(absl::StrFormat(
      "%sCardPaletteEdits: ; lists of CGRAM index * 2, color; $FFFF ends",
      prefix));
  lines.push_back("  dw " + edit_pointers);
  for (const auto& scene : set.scenes) {
    std::vector<int> words;
    for (const auto& edit : scene.graphics.palette_edits) {
      words.push_back(edit.cgram * 2);
      words.push_back(edit.color);
    }
    words.push_back(0xFFFF);
    lines.emplace_back();
    lines.push_back(absl::StrFormat("%sPaletteEdits_%s:", prefix, scene.id));
    lines.push_back("  dw " + HexWords(words));
  }

  std::string text;
  for (const auto& line : lines) {
    text += line;
    text += "\n";
  }
  return text;
}

int AttractTimerForFrame(const AttractScene& scene, int frame) {
  return scene.frames - std::clamp(frame, 0, scene.frames);
}

std::vector<AttractRecordState> EvaluateAttractScene(
    const AttractCompiledScene& compiled, int timer) {
  timer &= 0xFFFF;
  std::vector<AttractRecordState> states;
  states.reserve(compiled.records.size());
  for (size_t record_index = 0; record_index < compiled.records.size();
       ++record_index) {
    const AttractCastRecord& record = compiled.records[record_index];
    AttractRecordState state{
        .pose = record.pose, .x = record.x & 0xFF, .y = record.y & 0xFF};
    for (const AttractTrackRow& row : compiled.rows) {
      const auto& b = row.bytes;
      if (b[0] != record_index) {
        continue;
      }
      const int timer_start = b[1] | (b[2] << 8);
      const int timer_end = b[3] | (b[4] << 8);
      const int dx = SignedByte(b[5]);
      const int dy = SignedByte(b[6]);
      const uint8_t pose = b[7];
      const uint8_t flags = b[8];
      const uint8_t shift = b[9];

      if (timer_start < timer) {  // not started
        if (flags & kAttractTrackBlinkIn) {
          state.hidden = true;
        }
        continue;
      }
      if (timer_end >= timer) {  // finished
        if (flags & (kAttractTrackBlinkOut | kAttractTrackHide)) {
          state.hidden = true;
          continue;
        }
        if (flags & kAttractTrackFlipH) {
          state.flip ^= 0x40;
        }
        if (pose != kNoPose) {
          state.pose = pose;
        }
        state.x = (state.x + dx) & 0xFF;
        state.y = (state.y + dy) & 0xFF;
        continue;
      }

      // In progress.
      const int elapsed = (timer_start - timer) & 0xFFFF;
      if (flags & kAttractTrackHide) {
        state.hidden = true;
        continue;
      }
      if (flags & kAttractTrackBlinkOut) {
        if ((timer & 0x02) == 0) {
          state.hidden = true;
          continue;
        }
      } else if (flags & kAttractTrackBlinkIn) {
        if ((timer & 0x02) != 0) {
          state.hidden = true;
          continue;
        }
      }
      if (flags & kAttractTrackPoseOnStart) {
        if (pose != kNoPose) {
          state.pose = pose;
        }
        if (flags & kAttractTrackFlipH) {
          state.flip ^= 0x40;
        }
      }
      if (dx == 0 && dy == 0) {
        continue;
      }
      if (shift != kLinearShift) {
        int step = elapsed >> shift;
        if (step >= 0x80) {
          step = 0x7F;
        }
        state.x = (state.x + ShiftAxisOffset(dx, step)) & 0xFF;
        state.y = (state.y + ShiftAxisOffset(dy, step)) & 0xFF;
      } else {
        const int duration = (timer_start - timer_end) & 0xFFFF;
        state.x = (state.x + LinearAxisOffset(dx, elapsed, duration)) & 0xFF;
        state.y = (state.y + LinearAxisOffset(dy, elapsed, duration)) & 0xFF;
      }
    }
    states.push_back(state);
  }
  return states;
}

std::vector<AttractOamEntry> BuildAttractOam(
    const AttractSceneSet& set, const AttractCompiledScene& compiled,
    const std::vector<AttractRecordState>& states) {
  std::vector<AttractOamEntry> oam;
  const size_t count = std::min(compiled.records.size(), states.size());
  for (size_t record_index = 0; record_index < count; ++record_index) {
    const AttractRecordState& state = states[record_index];
    if (state.hidden || state.pose < 0 ||
        state.pose >= static_cast<int>(set.poses.size())) {
      continue;
    }
    const AttractPoseBytes bytes = CompileAttractPose(set.poses[state.pose]);
    for (int i = static_cast<int>(bytes.x.size()) - 1; i >= 0; --i) {
      if (oam.size() >= kAttractOamSlots) {
        return oam;
      }
      oam.push_back({.x = (bytes.x[i] + state.x) & 0xFF,
                     .y = (bytes.y[i] + state.y) & 0xFF,
                     .tile = bytes.tile[i],
                     .prop = static_cast<uint8_t>(bytes.prop[i] ^ state.flip),
                     .large = bytes.size[i] != 0,
                     .record = static_cast<int>(record_index)});
    }
  }
  return oam;
}

}  // namespace yaze::zelda3
