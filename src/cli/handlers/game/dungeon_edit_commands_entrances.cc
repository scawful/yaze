#include "cli/handlers/game/dungeon_edit_commands_internal.h"

#include <array>
#include <vector>

#include "absl/strings/str_split.h"
#include "zelda3/dungeon/entrance_layout.h"
#include "zelda3/dungeon/room_entrance.h"

namespace yaze {
namespace cli {
namespace handlers {

namespace {

using namespace dungeon_edit_internal;

struct EntranceFieldEdit {
  std::string name;
  std::optional<zelda3::EntranceField> field;  // nullopt for extra_table
  uint32_t width = 1;
  uint16_t before = 0;
  uint16_t after = 0;
  uint32_t primary_pc = 0;
  std::optional<uint32_t> legacy_pc;
};

absl::StatusOr<std::optional<int>> ParseOptionalHexInRange(
    const resources::ArgumentParser& parser, const char* name, int min_value,
    int max_value) {
  const auto raw = parser.GetString(name);
  if (!raw.has_value()) {
    if (parser.HasFlag(name)) {
      return absl::InvalidArgumentError(
          absl::StrFormat("--%s requires a hex/integer value", name));
    }
    return std::nullopt;
  }
  int parsed = 0;
  if (!ParseHexString(*raw, &parsed)) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "Invalid --%s value '%s' (expected hex/integer)", name, *raw));
  }
  if (parsed < min_value || parsed > max_value) {
    return absl::InvalidArgumentError(
        absl::StrFormat("--%s value 0x%X is outside [0x%X, 0x%X]", name, parsed,
                        min_value, max_value));
  }
  return parsed;
}

absl::StatusOr<std::optional<bool>> ParseOptionalBoolFlag(
    const resources::ArgumentParser& parser, const char* name) {
  const auto raw = parser.GetString(name);
  if (!raw.has_value()) {
    if (parser.HasFlag(name)) {
      return absl::InvalidArgumentError(absl::StrFormat(
          "--%s requires a boolean value (0|1|true|false)", name));
    }
    return std::nullopt;
  }
  bool parsed = false;
  if (!absl::SimpleAtob(*raw, &parsed)) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "Invalid --%s value '%s' (expected 0|1|true|false)", name, *raw));
  }
  return parsed;
}

// One camera-boundary byte: its JSON name and the record member it edits.
// Order matches the eight bytes stored per entrance in kScrollEdge.
struct CameraBoundaryField {
  const char* name;
  uint8_t zelda3::RoomEntrance::* member;
};

constexpr std::array<CameraBoundaryField, 8> kCameraBoundaryFields = {{
    {"camera_boundary_qn", &zelda3::RoomEntrance::camera_boundary_qn_},
    {"camera_boundary_fn", &zelda3::RoomEntrance::camera_boundary_fn_},
    {"camera_boundary_qs", &zelda3::RoomEntrance::camera_boundary_qs_},
    {"camera_boundary_fs", &zelda3::RoomEntrance::camera_boundary_fs_},
    {"camera_boundary_qw", &zelda3::RoomEntrance::camera_boundary_qw_},
    {"camera_boundary_fw", &zelda3::RoomEntrance::camera_boundary_fw_},
    {"camera_boundary_qe", &zelda3::RoomEntrance::camera_boundary_qe_},
    {"camera_boundary_fe", &zelda3::RoomEntrance::camera_boundary_fe_},
}};

absl::StatusOr<std::optional<std::array<uint8_t, 8>>> ParseCameraBoundaries(
    const resources::ArgumentParser& parser) {
  const auto raw = parser.GetString("camera-boundaries");
  if (!raw.has_value()) {
    if (parser.HasFlag("camera-boundaries")) {
      return absl::InvalidArgumentError(
          "--camera-boundaries requires eight hex bytes");
    }
    return std::nullopt;
  }
  const std::vector<std::string> parts = absl::StrSplit(*raw, ',');
  std::array<uint8_t, 8> values{};
  if (parts.size() != values.size()) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "--camera-boundaries requires eight comma-separated hex bytes "
        "(qn,fn,qs,fs,qw,fw,qe,fe), got %d",
        static_cast<int>(parts.size())));
  }
  for (size_t i = 0; i < values.size(); ++i) {
    int parsed = 0;
    if (!ParseHexString(parts[i], &parsed) || parsed < 0 || parsed > 0xFF) {
      return absl::InvalidArgumentError(
          absl::StrFormat("Invalid --camera-boundaries byte %d '%s'",
                          static_cast<int>(i), parts[i]));
    }
    values[i] = static_cast<uint8_t>(parsed);
  }
  return values;
}

std::string FormatFieldValue(uint16_t value, uint32_t width) {
  if (width == 2) {
    return absl::StrFormat("0x%04X", value);
  }
  return absl::StrFormat("0x%02X", value & 0xFFu);
}

absl::StatusOr<uint16_t> ReadFieldValue(const std::vector<uint8_t>& image,
                                        uint32_t pc, uint32_t width) {
  if (static_cast<size_t>(pc) + width > image.size()) {
    return absl::OutOfRangeError(absl::StrFormat(
        "Entrance field address 0x%06X (%u bytes) exceeds ROM size 0x%X", pc,
        width, static_cast<uint32_t>(image.size())));
  }
  if (width == 2) {
    return static_cast<uint16_t>(image[pc] | (image[pc + 1] << 8));
  }
  return static_cast<uint16_t>(image[pc]);
}

bool RoomEntranceFieldsEqual(const zelda3::RoomEntrance& a,
                             const zelda3::RoomEntrance& b) {
  return a.room_ == b.room_ && a.y_position_ == b.y_position_ &&
         a.x_position_ == b.x_position_ && a.camera_x_ == b.camera_x_ &&
         a.camera_y_ == b.camera_y_ &&
         a.camera_trigger_x_ == b.camera_trigger_x_ &&
         a.camera_trigger_y_ == b.camera_trigger_y_ &&
         a.blockset_ == b.blockset_ && a.floor_ == b.floor_ &&
         a.dungeon_id_ == b.dungeon_id_ && a.door_ == b.door_ &&
         a.ladder_bg_ == b.ladder_bg_ && a.scrolling_ == b.scrolling_ &&
         a.scroll_quadrant_ == b.scroll_quadrant_ &&
         static_cast<uint16_t>(a.exit_) == static_cast<uint16_t>(b.exit_) &&
         a.music_ == b.music_ && a.extra_ == b.extra_ &&
         a.camera_boundary_qn_ == b.camera_boundary_qn_ &&
         a.camera_boundary_fn_ == b.camera_boundary_fn_ &&
         a.camera_boundary_qs_ == b.camera_boundary_qs_ &&
         a.camera_boundary_fs_ == b.camera_boundary_fs_ &&
         a.camera_boundary_qw_ == b.camera_boundary_qw_ &&
         a.camera_boundary_fw_ == b.camera_boundary_fw_ &&
         a.camera_boundary_qe_ == b.camera_boundary_qe_ &&
         a.camera_boundary_fe_ == b.camera_boundary_fe_;
}

void StageLegacyMirrorEdits(std::vector<uint8_t>& image,
                            const std::vector<EntranceFieldEdit>& edits) {
  for (const auto& edit : edits) {
    if (!edit.legacy_pc.has_value()) {
      continue;
    }
    const uint32_t pc = *edit.legacy_pc;
    if (edit.width == 2) {
      image[pc] = static_cast<uint8_t>(edit.after & 0xFFu);
      image[pc + 1] = static_cast<uint8_t>((edit.after >> 8) & 0xFFu);
    } else {
      image[pc] = static_cast<uint8_t>(edit.after & 0xFFu);
    }
  }
}

absl::Status WriteLegacyMirrorEdits(
    Rom* rom, const std::vector<EntranceFieldEdit>& edits) {
  for (const auto& edit : edits) {
    if (!edit.legacy_pc.has_value()) {
      continue;
    }
    if (edit.width == 2) {
      RETURN_IF_ERROR(
          rom->WriteShort(static_cast<int>(*edit.legacy_pc), edit.after));
    } else {
      RETURN_IF_ERROR(rom->WriteByte(static_cast<int>(*edit.legacy_pc),
                                     static_cast<uint8_t>(edit.after & 0xFFu)));
    }
  }
  return absl::OkStatus();
}

}  // namespace

absl::Status DungeonSetEntranceCommandHandler::ValidateArgs(
    const resources::ArgumentParser& parser) {
  RETURN_IF_ERROR(parser.RequireArgs({"entrance"}));
  if (parser.HasFlag("spawn")) {
    return absl::InvalidArgumentError(
        "Dungeon spawn points cannot be edited with dungeon-set-entrance; "
        "use the dedicated DungeonSpawnPoint schema");
  }
  if (parser.HasFlag("dry-run") && parser.HasFlag("write")) {
    return absl::InvalidArgumentError("Cannot combine --dry-run with --write");
  }
  const auto manifest = parser.GetString("manifest");
  if ((manifest.has_value() && manifest->empty()) ||
      (parser.HasFlag("manifest") && !manifest.has_value())) {
    return absl::InvalidArgumentError("--manifest requires a file path");
  }
  return absl::OkStatus();
}

absl::Status DungeonSetEntranceCommandHandler::Execute(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  RETURN_IF_ERROR(ValidateArgs(parser));
  if (rom == nullptr || !rom->is_loaded()) {
    return absl::FailedPreconditionError("ROM not loaded");
  }
  RETURN_IF_ERROR(RefuseInvalidDungeonLayout(*rom));

  const bool do_write = parser.HasFlag("write");
  if (do_write) {
    RETURN_IF_ERROR(ValidateDungeonWriteBaseline(*rom, /*strip_header=*/true));
  }

  ASSIGN_OR_RETURN(const int entrance_id, GetRequiredHex(parser, "entrance"));
  ASSIGN_OR_RETURN(const auto layout,
                   zelda3::ResolveEntranceLayout(rom->vector()));
  const int entrance_count = zelda3::ActiveRegularEntranceCount(layout);
  if (entrance_id < 0 || entrance_id >= entrance_count) {
    return absl::OutOfRangeError(absl::StrFormat(
        "Regular dungeon entrance ID 0x%02X is outside [0x00, 0x%02X]",
        entrance_id, entrance_count - 1));
  }

  ASSIGN_OR_RETURN(const auto room_layout,
                   zelda3::ResolveDungeonRoomLayout(rom->vector()));
  zelda3::RoomEntrance before(rom, static_cast<uint8_t>(entrance_id), false);
  RETURN_IF_ERROR(before.load_status());

  ASSIGN_OR_RETURN(const auto opt_dungeon_id,
                   ParseOptionalHexInRange(parser, "dungeon-id", 0x00, 0xFF));
  ASSIGN_OR_RETURN(const auto opt_exit,
                   ParseOptionalHexInRange(parser, "exit", 0x0000, 0xFFFF));
  ASSIGN_OR_RETURN(const auto opt_room,
                   ParseOptionalHexInRange(parser, "room", 0x0000,
                                           room_layout.room_count - 1));
  ASSIGN_OR_RETURN(const auto opt_blockset,
                   ParseOptionalHexInRange(parser, "blockset", 0x00, 0xFF));
  ASSIGN_OR_RETURN(const auto opt_floor,
                   ParseOptionalHexInRange(parser, "floor", 0x00, 0xFF));
  ASSIGN_OR_RETURN(const auto opt_door,
                   ParseOptionalHexInRange(parser, "door", 0x00, 0xFF));
  ASSIGN_OR_RETURN(const auto opt_ladder_bg,
                   ParseOptionalHexInRange(parser, "ladder-bg", 0x00, 0xFF));
  ASSIGN_OR_RETURN(const auto opt_scrolling,
                   ParseOptionalHexInRange(parser, "scrolling", 0x00, 0xFF));
  ASSIGN_OR_RETURN(
      const auto opt_scroll_quadrant,
      ParseOptionalHexInRange(parser, "scroll-quadrant", 0x00, 0xFF));
  ASSIGN_OR_RETURN(const auto opt_music,
                   ParseOptionalHexInRange(parser, "music", 0x00, 0xFF));
  ASSIGN_OR_RETURN(const auto opt_x,
                   ParseOptionalHexInRange(parser, "x", 0x0000, 0xFFFF));
  ASSIGN_OR_RETURN(const auto opt_y,
                   ParseOptionalHexInRange(parser, "y", 0x0000, 0xFFFF));
  ASSIGN_OR_RETURN(const auto opt_camera_x,
                   ParseOptionalHexInRange(parser, "camera-x", 0x0000, 0xFFFF));
  ASSIGN_OR_RETURN(const auto opt_camera_y,
                   ParseOptionalHexInRange(parser, "camera-y", 0x0000, 0xFFFF));
  ASSIGN_OR_RETURN(
      const auto opt_camera_trigger_x,
      ParseOptionalHexInRange(parser, "camera-trigger-x", 0x0000, 0xFFFF));
  ASSIGN_OR_RETURN(
      const auto opt_camera_trigger_y,
      ParseOptionalHexInRange(parser, "camera-trigger-y", 0x0000, 0xFFFF));
  ASSIGN_OR_RETURN(const auto opt_camera_boundaries,
                   ParseCameraBoundaries(parser));
  ASSIGN_OR_RETURN(const auto opt_faces_down,
                   ParseOptionalBoolFlag(parser, "faces-down"));

  ASSIGN_OR_RETURN(
      const auto expect_dungeon_id,
      ParseOptionalHexInRange(parser, "expect-dungeon-id", 0x00, 0xFF));
  ASSIGN_OR_RETURN(
      const auto expect_exit,
      ParseOptionalHexInRange(parser, "expect-exit", 0x0000, 0xFFFF));
  ASSIGN_OR_RETURN(
      const auto expect_room,
      ParseOptionalHexInRange(parser, "expect-room", 0x0000, 0xFFFF));

  if (opt_faces_down.has_value() && layout.extra_table == 0) {
    return absl::FailedPreconditionError(
        "--faces-down requires an expanded entrance layout with an extra "
        "table");
  }

  if (expect_dungeon_id.has_value() &&
      before.dungeon_id_ != static_cast<uint8_t>(*expect_dungeon_id)) {
    return absl::FailedPreconditionError(
        absl::StrFormat("Entrance 0x%02X dungeon_id guard mismatch: expected "
                        "0x%02X, got 0x%02X",
                        entrance_id, *expect_dungeon_id, before.dungeon_id_));
  }
  if (expect_exit.has_value() && static_cast<uint16_t>(before.exit_) !=
                                     static_cast<uint16_t>(*expect_exit)) {
    return absl::FailedPreconditionError(absl::StrFormat(
        "Entrance 0x%02X exit guard mismatch: expected 0x%04X, got 0x%04X",
        entrance_id, *expect_exit, static_cast<uint16_t>(before.exit_)));
  }
  if (expect_room.has_value() && static_cast<uint16_t>(before.room_) !=
                                     static_cast<uint16_t>(*expect_room)) {
    return absl::FailedPreconditionError(absl::StrFormat(
        "Entrance 0x%02X room guard mismatch: expected 0x%04X, got 0x%04X",
        entrance_id, *expect_room, static_cast<uint16_t>(before.room_)));
  }

  const bool is_expanded =
      layout.kind == zelda3::EntranceLayoutKind::kZscreamExpanded;
  const bool has_legacy_slot =
      entrance_id < zelda3::kNumRegularDungeonEntrances;
  const bool sync_legacy =
      is_expanded && has_legacy_slot && !parser.HasFlag("no-sync-legacy");

  zelda3::RoomEntrance edited = before;
  std::vector<EntranceFieldEdit> edits;

  auto record_field = [&](const char* name, zelda3::EntranceField field,
                          uint32_t width, uint16_t old_val, uint16_t new_val) {
    EntranceFieldEdit edit;
    edit.name = name;
    edit.field = field;
    edit.width = width;
    edit.before = old_val;
    edit.after = new_val;
    edit.primary_pc = layout.address(field, entrance_id);
    if (sync_legacy) {
      edit.legacy_pc =
          zelda3::kLegacyEntranceLayout.address(field, entrance_id);
    }
    edits.push_back(std::move(edit));
  };

  if (opt_dungeon_id.has_value()) {
    const auto val = static_cast<uint8_t>(*opt_dungeon_id);
    record_field("dungeon_id", zelda3::EntranceField::kDungeon, 1,
                 before.dungeon_id_, val);
    edited.dungeon_id_ = val;
  }
  if (opt_exit.has_value()) {
    const auto val = static_cast<uint16_t>(*opt_exit);
    record_field("exit_id", zelda3::EntranceField::kExit, 2,
                 static_cast<uint16_t>(before.exit_), val);
    edited.exit_ = static_cast<int16_t>(val);
  }
  if (opt_room.has_value()) {
    const auto val = static_cast<uint16_t>(*opt_room);
    record_field("room_id", zelda3::EntranceField::kRoom, 2,
                 static_cast<uint16_t>(before.room_), val);
    edited.room_ = static_cast<int16_t>(val);
  }
  if (opt_blockset.has_value()) {
    const auto val = static_cast<uint8_t>(*opt_blockset);
    record_field("blockset", zelda3::EntranceField::kBlockset, 1,
                 before.blockset_, val);
    edited.blockset_ = val;
  }
  if (opt_floor.has_value()) {
    const auto val = static_cast<uint8_t>(*opt_floor);
    record_field("floor", zelda3::EntranceField::kFloor, 1, before.floor_, val);
    edited.floor_ = val;
  }
  if (opt_door.has_value()) {
    const auto val = static_cast<uint8_t>(*opt_door);
    record_field("door", zelda3::EntranceField::kDoor, 1, before.door_, val);
    edited.door_ = val;
  }
  if (opt_ladder_bg.has_value()) {
    const auto val = static_cast<uint8_t>(*opt_ladder_bg);
    record_field("ladder_bg", zelda3::EntranceField::kLadderBG, 1,
                 before.ladder_bg_, val);
    edited.ladder_bg_ = val;
  }
  if (opt_scrolling.has_value()) {
    const auto val = static_cast<uint8_t>(*opt_scrolling);
    record_field("scrolling", zelda3::EntranceField::kScrolling, 1,
                 before.scrolling_, val);
    edited.scrolling_ = val;
  }
  if (opt_scroll_quadrant.has_value()) {
    const auto val = static_cast<uint8_t>(*opt_scroll_quadrant);
    record_field("scroll_quadrant", zelda3::EntranceField::kScrollQuadrant, 1,
                 before.scroll_quadrant_, val);
    edited.scroll_quadrant_ = val;
  }
  if (opt_music.has_value()) {
    const auto val = static_cast<uint8_t>(*opt_music);
    record_field("music", zelda3::EntranceField::kMusic, 1, before.music_, val);
    edited.music_ = val;
  }
  if (opt_x.has_value()) {
    const auto val = static_cast<uint16_t>(*opt_x);
    record_field("x_position", zelda3::EntranceField::kXPosition, 2,
                 before.x_position_, val);
    edited.x_position_ = val;
  }
  if (opt_y.has_value()) {
    const auto val = static_cast<uint16_t>(*opt_y);
    record_field("y_position", zelda3::EntranceField::kYPosition, 2,
                 before.y_position_, val);
    edited.y_position_ = val;
  }
  if (opt_camera_x.has_value()) {
    const auto val = static_cast<uint16_t>(*opt_camera_x);
    record_field("camera_x", zelda3::EntranceField::kXScroll, 2,
                 before.camera_x_, val);
    edited.camera_x_ = val;
  }
  if (opt_camera_y.has_value()) {
    const auto val = static_cast<uint16_t>(*opt_camera_y);
    record_field("camera_y", zelda3::EntranceField::kYScroll, 2,
                 before.camera_y_, val);
    edited.camera_y_ = val;
  }
  if (opt_camera_trigger_x.has_value()) {
    const auto val = static_cast<uint16_t>(*opt_camera_trigger_x);
    record_field("camera_trigger_x", zelda3::EntranceField::kCameraXTrigger, 2,
                 before.camera_trigger_x_, val);
    edited.camera_trigger_x_ = val;
  }
  if (opt_camera_trigger_y.has_value()) {
    const auto val = static_cast<uint16_t>(*opt_camera_trigger_y);
    record_field("camera_trigger_y", zelda3::EntranceField::kCameraYTrigger, 2,
                 before.camera_trigger_y_, val);
    edited.camera_trigger_y_ = val;
  }
  if (opt_camera_boundaries.has_value()) {
    for (size_t i = 0; i < kCameraBoundaryFields.size(); ++i) {
      const auto& boundary = kCameraBoundaryFields[i];
      const uint8_t val = (*opt_camera_boundaries)[i];
      record_field(boundary.name, zelda3::EntranceField::kScrollEdge, 1,
                   before.*boundary.member, val);
      edits.back().primary_pc += static_cast<uint32_t>(i);
      if (edits.back().legacy_pc.has_value()) {
        *edits.back().legacy_pc += static_cast<uint32_t>(i);
      }
      edited.*boundary.member = val;
    }
  }
  if (opt_faces_down.has_value()) {
    edited.set_faces_down(*opt_faces_down);
    EntranceFieldEdit edit;
    edit.name = "extra";
    edit.width = 1;
    edit.before = before.extra_;
    edit.after = edited.extra_;
    edit.primary_pc = layout.extra_table + static_cast<uint32_t>(entrance_id);
    edits.push_back(std::move(edit));
  }

  if (edits.empty()) {
    return absl::InvalidArgumentError(
        "At least one entrance field to modify is required (e.g., "
        "--dungeon-id or --exit)");
  }

  edited.MarkDirty();
  RETURN_IF_ERROR(
      zelda3::ValidateRegularDungeonEntranceForSave(*rom, edited, entrance_id));

  std::vector<std::pair<uint32_t, uint32_t>> ranges;
  ranges.reserve(edits.size() * 2);
  for (const auto& edit : edits) {
    if (static_cast<size_t>(edit.primary_pc) + edit.width > rom->size()) {
      return absl::FailedPreconditionError(absl::StrFormat(
          "Primary entrance write range 0x%06X-0x%06X exceeds ROM size 0x%X",
          edit.primary_pc, edit.primary_pc + edit.width,
          static_cast<uint32_t>(rom->size())));
    }
    ranges.emplace_back(edit.primary_pc, edit.primary_pc + edit.width);
    if (edit.legacy_pc.has_value()) {
      if (static_cast<size_t>(*edit.legacy_pc) + edit.width > rom->size()) {
        return absl::FailedPreconditionError(absl::StrFormat(
            "Legacy entrance mirror range 0x%06X-0x%06X exceeds ROM size 0x%X",
            *edit.legacy_pc, *edit.legacy_pc + edit.width,
            static_cast<uint32_t>(rom->size())));
      }
      ranges.emplace_back(*edit.legacy_pc, *edit.legacy_pc + edit.width);
    }
  }

  std::optional<core::HackManifest> loaded_manifest;
  if (const auto manifest_path = parser.GetString("manifest");
      manifest_path.has_value()) {
    core::HackManifest manifest;
    RETURN_IF_ERROR(manifest.LoadFromFile(*manifest_path));
    loaded_manifest = std::move(manifest);
  }
  const core::HackManifest* manifest =
      loaded_manifest.has_value()
          ? &*loaded_manifest
          : (project_ != nullptr ? &project_->hack_manifest : nullptr);
  if (manifest != nullptr && !manifest->AnalyzePcWriteRanges(ranges).empty()) {
    return absl::PermissionDeniedError("Write conflict with Hack Manifest");
  }

  const auto baseline = rom->vector();
  std::vector<uint8_t> candidate = baseline;
  RETURN_IF_ERROR(edited.StageSave(*rom, entrance_id, candidate).status());
  if (sync_legacy) {
    StageLegacyMirrorEdits(candidate, edits);
  }

  int changed_bytes = 0;
  for (size_t pc = 0; pc < candidate.size(); ++pc) {
    if (candidate[pc] == baseline[pc]) {
      continue;
    }
    ++changed_bytes;
    const bool allowed =
        std::any_of(ranges.begin(), ranges.end(), [pc](const auto& range) {
          return pc >= range.first && pc < range.second;
        });
    if (!allowed) {
      return absl::FailedPreconditionError(absl::StrFormat(
          "Entrance save would modify unplanned byte 0x%06X", pc));
    }
  }

  const auto verify_image =
      [&](const std::vector<uint8_t>& image) -> absl::Status {
    ASSIGN_OR_RETURN(auto reopened, LoadScratchRom(image, rom));
    ASSIGN_OR_RETURN(
        const auto reopened_layout,
        zelda3::ResolveEntranceLayout(reopened->vector(),
                                      zelda3::EntranceLayoutAccess::kInspect));
    if (reopened_layout.kind != layout.kind) {
      return absl::DataLossError(
          "Entrance layout kind changed after save/reopen");
    }
    zelda3::RoomEntrance actual(reopened.get(),
                                static_cast<uint8_t>(entrance_id), false);
    RETURN_IF_ERROR(actual.load_status());
    if (!RoomEntranceFieldsEqual(actual, edited)) {
      return absl::DataLossError(absl::StrFormat(
          "Entrance 0x%02X fields do not survive save/reopen", entrance_id));
    }
    for (const auto& edit : edits) {
      ASSIGN_OR_RETURN(const uint16_t primary_actual,
                       ReadFieldValue(image, edit.primary_pc, edit.width));
      if (primary_actual != edit.after) {
        return absl::DataLossError(absl::StrFormat(
            "Entrance 0x%02X primary field %s readback mismatch at 0x%06X: "
            "expected %s, got %s",
            entrance_id, edit.name, edit.primary_pc,
            FormatFieldValue(edit.after, edit.width),
            FormatFieldValue(primary_actual, edit.width)));
      }
      if (edit.legacy_pc.has_value()) {
        ASSIGN_OR_RETURN(const uint16_t legacy_actual,
                         ReadFieldValue(image, *edit.legacy_pc, edit.width));
        if (legacy_actual != edit.after) {
          return absl::DataLossError(absl::StrFormat(
              "Entrance 0x%02X legacy mirror %s readback mismatch at 0x%06X: "
              "expected %s, got %s",
              entrance_id, edit.name, *edit.legacy_pc,
              FormatFieldValue(edit.after, edit.width),
              FormatFieldValue(legacy_actual, edit.width)));
        }
      }
    }
    return absl::OkStatus();
  };

  formatter.BeginObject("Dungeon Entrance Set");
  formatter.AddField("entrance_id", absl::StrFormat("0x%02X", entrance_id));
  formatter.AddField("entrance_layout", is_expanded ? "expanded" : "legacy");
  formatter.AddField("legacy_synced", sync_legacy);
  formatter.AddField("mode", do_write ? "write" : "dry-run");
  if (const auto manifest_path = parser.GetString("manifest");
      manifest_path.has_value()) {
    formatter.AddField("manifest", *manifest_path);
  }

  const uint32_t legacy_dungeon_pc = zelda3::kLegacyEntranceLayout.address(
      zelda3::EntranceField::kDungeon, entrance_id);
  const uint32_t legacy_exit_pc = zelda3::kLegacyEntranceLayout.address(
      zelda3::EntranceField::kExit, entrance_id);

  formatter.BeginObject("before");
  formatter.AddField(
      "room_id",
      absl::StrFormat("0x%04X", static_cast<uint16_t>(before.room_)));
  formatter.AddField("dungeon_id",
                     absl::StrFormat("0x%02X", before.dungeon_id_));
  formatter.AddField(
      "exit_id",
      absl::StrFormat("0x%04X", static_cast<uint16_t>(before.exit_)));
  if (is_expanded && has_legacy_slot) {
    ASSIGN_OR_RETURN(const uint16_t legacy_dungeon_before,
                     ReadFieldValue(baseline, legacy_dungeon_pc, 1));
    ASSIGN_OR_RETURN(const uint16_t legacy_exit_before,
                     ReadFieldValue(baseline, legacy_exit_pc, 2));
    formatter.AddField("legacy_dungeon_id",
                       absl::StrFormat("0x%02X", legacy_dungeon_before));
    formatter.AddField("legacy_exit_id",
                       absl::StrFormat("0x%04X", legacy_exit_before));
  }
  formatter.EndObject();

  formatter.BeginObject("after");
  formatter.AddField(
      "room_id",
      absl::StrFormat("0x%04X", static_cast<uint16_t>(edited.room_)));
  formatter.AddField("dungeon_id",
                     absl::StrFormat("0x%02X", edited.dungeon_id_));
  formatter.AddField(
      "exit_id",
      absl::StrFormat("0x%04X", static_cast<uint16_t>(edited.exit_)));
  if (is_expanded && has_legacy_slot) {
    ASSIGN_OR_RETURN(const uint16_t legacy_dungeon_after,
                     ReadFieldValue(candidate, legacy_dungeon_pc, 1));
    ASSIGN_OR_RETURN(const uint16_t legacy_exit_after,
                     ReadFieldValue(candidate, legacy_exit_pc, 2));
    formatter.AddField("legacy_dungeon_id",
                       absl::StrFormat("0x%02X", legacy_dungeon_after));
    formatter.AddField("legacy_exit_id",
                       absl::StrFormat("0x%04X", legacy_exit_after));
  }
  formatter.EndObject();

  formatter.BeginArray("changes");
  for (const auto& edit : edits) {
    formatter.BeginObject();
    formatter.AddField("field", edit.name);
    formatter.AddField("before", FormatFieldValue(edit.before, edit.width));
    formatter.AddField("after", FormatFieldValue(edit.after, edit.width));
    formatter.AddHexField("primary_pc", edit.primary_pc, 6);
    formatter.AddHexField("primary_snes", PcToSnes(edit.primary_pc), 6);
    if (edit.legacy_pc.has_value()) {
      formatter.AddHexField("legacy_pc", *edit.legacy_pc, 6);
      formatter.AddHexField("legacy_snes", PcToSnes(*edit.legacy_pc), 6);
    }
    formatter.EndObject();
  }
  formatter.EndArray();

  if (IsNativeDungeonLayout(*rom)) {
    formatter.AddField("storage_layout", "native");
    const absl::Status native_status = CommitNativeDungeonCandidate(
        rom, baseline, std::move(candidate), ranges, manifest, do_write,
        formatter, verify_image);
    if (!native_status.ok()) {
      formatter.AddField("status", "error");
      formatter.EndObject();
      return native_status;
    }
    formatter.AddField("written", do_write);
    formatter.AddField("readback_verified", true);
    if (!do_write) {
      formatter.AddField("save_status", "dry-run-skipped");
    }
    formatter.AddField("status", "success");
    formatter.EndObject();
    return absl::OkStatus();
  }

  formatter.AddField("storage_layout", "standard");
  if (const absl::Status preflight_readback = verify_image(candidate);
      !preflight_readback.ok()) {
    formatter.AddField("preflight_status", "failed");
    formatter.AddField("preflight_error",
                       std::string(preflight_readback.message()));
    formatter.AddField("status", "error");
    formatter.EndObject();
    return preflight_readback;
  }

  formatter.AddField("preflight_status", "passed");
  EmitWriteRanges(formatter, ranges);
  formatter.AddField("changed_bytes", changed_bytes);

  if (!do_write) {
    formatter.AddField("written", false);
    formatter.AddField("readback_verified", true);
    formatter.AddField("save_status", "dry-run-skipped");
    formatter.AddField("status", "success");
    formatter.EndObject();
    return absl::OkStatus();
  }

  const absl::Status commit_status =
      MutateAndSaveRomWithBackup(rom, formatter, [&]() -> absl::Status {
        RETURN_IF_ERROR(edited.Save(rom, entrance_id, false));
        if (sync_legacy) {
          RETURN_IF_ERROR(WriteLegacyMirrorEdits(rom, edits));
        }
        if (rom->vector() != candidate) {
          return absl::InternalError(
              "Committed ROM image diverged from verified entrance candidate");
        }
        return absl::OkStatus();
      });
  if (!commit_status.ok()) {
    formatter.AddField("status", "error");
    formatter.EndObject();
    return commit_status;
  }

  Rom disk_rom;
  Rom::LoadOptions reload_options;
  reload_options.strip_header = true;
  reload_options.load_resource_labels = false;
  if (const absl::Status reload_status =
          disk_rom.LoadFromFile(rom->filename(), reload_options);
      !reload_status.ok()) {
    formatter.AddField("status", "error");
    formatter.EndObject();
    return reload_status;
  }
  if (disk_rom.vector() != rom->vector()) {
    const absl::Status mismatch = absl::DataLossError(
        "Saved ROM on disk differs from committed entrance image");
    formatter.AddField("status", "error");
    formatter.EndObject();
    return mismatch;
  }
  if (const absl::Status disk_readback = verify_image(disk_rom.vector());
      !disk_readback.ok()) {
    formatter.AddField("status", "error");
    formatter.EndObject();
    return disk_readback;
  }

  formatter.AddField("written", true);
  formatter.AddField("readback_verified", true);
  formatter.AddField("verified_reload", true);
  formatter.AddField("status", "success");
  formatter.EndObject();
  return absl::OkStatus();
}

}  // namespace handlers
}  // namespace cli
}  // namespace yaze
