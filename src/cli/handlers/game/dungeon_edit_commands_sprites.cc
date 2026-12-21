#include "cli/handlers/game/dungeon_edit_commands_internal.h"

namespace yaze {
namespace cli {
namespace handlers {

using namespace dungeon_edit_internal;

namespace {

absl::Status ValidateSpriteCoord(int value, char axis) {
  if (value < 0 || value > 31) {
    return absl::InvalidArgumentError(
        absl::StrFormat("%c must be 0-31 (5-bit tile coord)", axis));
  }
  return absl::OkStatus();
}

struct SpriteSavePreview {
  uint32_t source_data_pc = 0;
  uint32_t planned_data_pc = 0;
  std::vector<std::pair<uint32_t, uint32_t>> write_ranges;
};

absl::Status ValidateSpriteEncoding(int id, int /*x*/, int y, int subtype,
                                    int layer) {
  // The low subtype bits select the engine's overlord record format. Only
  // IDs 01-1A represent overlords; a cart with track/subtype 7 is not a cart.
  if ((subtype & 0x07) == 0x07 && (id == 0 || id > 0x1A)) {
    return absl::InvalidArgumentError(
        "Subtype low bits 7 encode an overlord; only IDs 0x01-0x1A are valid");
  }
  const int first_byte = y | ((subtype & 0x18) << 2) | (layer << 7);
  if (first_byte == 0xFF) {
    return absl::InvalidArgumentError(
        "Sprite encoding is the end of the sprite list (0xFF)");
  }
  // $09:C327 checks E4 before the X byte, including its low subtype bits.
  if (id == 0xE4 && (first_byte == 0xFD || first_byte == 0xFE)) {
    return absl::InvalidArgumentError(
        "This E4 position/subtype/layer encodes a hidden key marker; use "
        "the owning sprite's Key drop property");
  }
  return absl::OkStatus();
}

bool SameSprites(const std::vector<zelda3::Sprite>& actual,
                 const std::vector<zelda3::Sprite>& expected) {
  return std::equal(actual.begin(), actual.end(), expected.begin(),
                    expected.end(), [](const auto& a, const auto& b) {
                      return a.id() == b.id() && a.x() == b.x() &&
                             a.y() == b.y() && a.subtype() == b.subtype() &&
                             a.layer() == b.layer() &&
                             a.key_drop() == b.key_drop();
                    });
}

absl::StatusOr<SpriteSavePreview> PreflightSpriteSave(
    const Rom& source_rom, int room_id, const zelda3::Room& pending_room,
    const StreamSaveManifestContext* manifest_context) {
  const auto* layout = manifest_context != nullptr
                           ? &manifest_context->allocator_layout
                           : nullptr;
  SpriteSavePreview preview;
  ASSIGN_OR_RETURN(const auto source,
                   zelda3::ReadDungeonSpriteStream(source_rom, room_id));
  preview.source_data_pc = source.data_pc;
  ASSIGN_OR_RETURN(preview.write_ranges,
                   pending_room.GetSpriteSaveWriteRanges(layout));
  // Check exactly the selected plan's payload and pointer writes, rather than
  // assuming that any apparently empty bytes belong to the allocator.
  if (manifest_context != nullptr &&
      !manifest_context->manifest.AnalyzePcWriteRanges(preview.write_ranges)
           .empty()) {
    return absl::PermissionDeniedError("Write conflict with Hack Manifest");
  }

  Rom scratch_rom;
  Rom::LoadOptions options;
  options.strip_header = false;
  options.load_resource_labels = false;
  RETURN_IF_ERROR(scratch_rom.LoadFromData(source_rom.vector(), options));
  zelda3::Room scratch_room =
      zelda3::LoadRoomHeaderFromRom(&scratch_rom, room_id);
  scratch_room.GetSprites() = pending_room.GetSprites();
  scratch_room.MarkSpritesDirty();
  RETURN_IF_ERROR(scratch_room.SaveSprites(layout));
  ASSIGN_OR_RETURN(const auto saved,
                   zelda3::ReadDungeonSpriteStream(scratch_rom, room_id));
  preview.planned_data_pc = saved.data_pc;

  // A syntactically valid stream can still fold a marker into another sprite.
  // Reload through the editor's decoder before declaring placement saveable.
  scratch_room.LoadSprites();
  if (!SameSprites(scratch_room.GetSprites(), pending_room.GetSprites())) {
    return absl::FailedPreconditionError(
        "Sprite placement does not survive save/reopen");
  }
  return preview;
}

absl::StatusOr<std::vector<zelda3::Sprite>> ReopenRoomSprites(
    const std::vector<uint8_t>& image, int room_id) {
  ASSIGN_OR_RETURN(auto scratch_rom, LoadScratchRom(image));
  zelda3::Room room = zelda3::LoadRoomHeaderFromRom(scratch_rom.get(), room_id);
  room.LoadSprites();
  return room.GetSprites();
}

// Persist a room's edited sprite list using the manifest-backed COW allocator
// when provided, in-place saves when they fit, or bank-$09 vanilla-tail
// relocation when no manifest was supplied and the ROM inhabits that region.
absl::Status SaveRoomSprites(Rom* rom, int room_id, zelda3::Room& room,
                             const StreamSaveManifestContext* manifest_context,
                             bool do_write,
                             resources::OutputFormatter& formatter) {
  RETURN_IF_ERROR(RefuseInvalidDungeonLayout(*rom));
  const bool native = IsNativeDungeonLayout(*rom);
  const auto* layout = manifest_context != nullptr
                           ? &manifest_context->allocator_layout
                           : nullptr;
  const auto fail = [&formatter](const absl::Status& status) {
    formatter.AddField("preflight_status", "failed");
    formatter.AddField("preflight_error", std::string(status.message()));
    return status;
  };
  const auto reopen_check = [&](const std::vector<uint8_t>& image) {
    ASSIGN_OR_RETURN(const auto sprites, ReopenRoomSprites(image, room_id));
    if (!SameSprites(sprites, room.GetSprites())) {
      return absl::FailedPreconditionError(
          "Sprite placement does not survive save/reopen");
    }
    return absl::OkStatus();
  };

  absl::Status primary_status;
  if (native) {
    const auto source = zelda3::ReadDungeonSpriteStream(*rom, room_id);
    if (!source.ok()) {
      formatter.AddField("allocator_capability",
                         layout != nullptr ? "copy_on_write" : "none");
      formatter.AddField("layout", "native");
      return fail(source.status());
    }
    const auto baseline = rom->vector();
    auto candidate = baseline;
    const auto ranges = room.StageSpriteSave(layout, candidate);
    if (ranges.ok()) {
      auto scratch_rom = LoadScratchRom(candidate);
      if (!scratch_rom.ok()) {
        formatter.AddField("allocator_capability",
                           layout != nullptr ? "copy_on_write" : "none");
        formatter.AddField("layout", "native");
        return fail(scratch_rom.status());
      }
      const auto planned =
          zelda3::ReadDungeonSpriteStream(**scratch_rom, room_id);
      if (!planned.ok()) {
        formatter.AddField("allocator_capability",
                           layout != nullptr ? "copy_on_write" : "none");
        formatter.AddField("layout", "native");
        return fail(planned.status());
      }
      formatter.AddField("allocator_capability",
                         layout != nullptr ? "copy_on_write" : "none");
      formatter.AddField("layout", "native");
      formatter.AddHexField("source_data_pc", source->data_pc, 6);
      formatter.AddHexField("planned_data_pc", planned->data_pc, 6);
      formatter.AddHexField("source_snes_address", PcToSnes(source->data_pc),
                            6);
      formatter.AddHexField("planned_snes_address", PcToSnes(planned->data_pc),
                            6);
      formatter.AddField("planned_stream_bytes",
                         static_cast<int>(planned->encoded_stream.size()));
      formatter.AddField("bytes_written", TotalWriteRangeBytes(*ranges));
      formatter.AddField("storage_strategy", planned->data_pc == source->data_pc
                                                 ? "native_in_place"
                                                 : "native_copy_on_write");
      return CommitNativeDungeonCandidate(
          rom, baseline, std::move(candidate), *ranges,
          manifest_context != nullptr ? &manifest_context->manifest : nullptr,
          do_write, formatter, reopen_check);
    }
    primary_status = ranges.status();
  } else {
    const auto preview =
        PreflightSpriteSave(*rom, room_id, room, manifest_context);
    if (preview.ok()) {
      const int stream_bytes =
          1 + static_cast<int>(room.EncodeSprites().size());
      formatter.AddField("allocator_capability",
                         layout != nullptr ? "copy_on_write" : "none");
      formatter.AddField("preflight_status", "passed");
      formatter.AddField("storage_strategy",
                         preview->source_data_pc == preview->planned_data_pc
                             ? "in_place"
                             : "relocate");
      formatter.AddHexField("source_data_pc", preview->source_data_pc, 6);
      formatter.AddHexField("planned_data_pc", preview->planned_data_pc, 6);
      formatter.AddHexField("source_snes_address",
                            PcToSnes(preview->source_data_pc), 6);
      formatter.AddHexField("planned_snes_address",
                            PcToSnes(preview->planned_data_pc), 6);
      formatter.AddField("planned_stream_bytes", stream_bytes);
      formatter.AddField("bytes_written",
                         TotalWriteRangeBytes(preview->write_ranges));
      EmitWriteRanges(formatter, preview->write_ranges);
      if (do_write) {
        return MutateAndSaveRomWithBackup(rom, formatter, [&room, layout]() {
          return room.SaveSprites(layout);
        });
      }
      return absl::OkStatus();
    }
    primary_status = preview.status();
  }

  const bool eligible_for_tail_relocation =
      layout == nullptr && (absl::IsResourceExhausted(primary_status) ||
                            absl::IsFailedPrecondition(primary_status));
  if (!eligible_for_tail_relocation) {
    formatter.AddField("allocator_capability",
                       layout != nullptr ? "copy_on_write" : "none");
    if (native) {
      formatter.AddField("layout", "native");
    }
    return fail(primary_status);
  }

  const auto encoded_sprites = room.EncodeSprites();
  const auto reloc = zelda3::PlanBank09SpriteRelocation(
      rom->vector(), room_id, encoded_sprites,
      /*require_inhabited_vanilla_region=*/true);
  if (!reloc.ok()) {
    formatter.AddField("allocator_capability", "none");
    if (native) {
      formatter.AddField("layout", "native");
    }
    return fail(reloc.status());
  }

  const auto baseline = rom->vector();
  auto candidate = baseline;
  std::copy(reloc->relocated_stream.begin(), reloc->relocated_stream.end(),
            candidate.begin() + reloc->target_data_pc);
  std::copy(reloc->pointer_bytes.begin(), reloc->pointer_bytes.end(),
            candidate.begin() + reloc->pointer_slot_pc);
  if (const auto status = reopen_check(candidate); !status.ok()) {
    formatter.AddField("allocator_capability", "bank09_tail");
    if (native) {
      formatter.AddField("layout", "native");
    }
    return fail(status);
  }

  formatter.AddField("allocator_capability", "bank09_tail");
  if (native) {
    formatter.AddField("layout", "native");
  }
  formatter.AddField("storage_strategy",
                     native ? "native_relocate" : "relocate");
  formatter.AddHexField("source_data_pc", reloc->source_data_pc, 6);
  formatter.AddHexField("planned_data_pc", reloc->target_data_pc, 6);
  formatter.AddHexField("source_snes_address", reloc->source_snes_address, 6);
  formatter.AddHexField("planned_snes_address", reloc->target_snes_address, 6);
  formatter.AddField("planned_stream_bytes",
                     static_cast<int>(reloc->relocated_stream.size()));
  formatter.AddField("bytes_written",
                     TotalWriteRangeBytes(reloc->write_ranges));

  if (native) {
    return CommitNativeDungeonCandidate(rom, baseline, std::move(candidate),
                                        reloc->write_ranges, nullptr, do_write,
                                        formatter, reopen_check);
  }

  // Enforce WriteFence / read-only policy on dry-run as well as --write.
  {
    ScopedRomTransaction dry_tx(*rom);
    const auto write_check =
        zelda3::RelocateSpriteData(rom, room_id, encoded_sprites);
    if (!write_check.ok()) {
      return fail(write_check);
    }
  }
  formatter.AddField("preflight_status", "passed");
  EmitWriteRanges(formatter, reloc->write_ranges);
  if (!do_write) {
    return absl::OkStatus();
  }

  RETURN_IF_ERROR(MutateAndSaveRomWithBackup(rom, formatter, [&]() {
    return zelda3::RelocateSpriteData(rom, room_id, encoded_sprites);
  }));
  Rom disk;
  RETURN_IF_ERROR(disk.LoadFromFile(rom->filename()));
  if (disk.vector() != rom->vector()) {
    return absl::DataLossError("Saved ROM differs from the committed image");
  }
  if (const absl::Status saved = reopen_check(disk.vector()); !saved.ok()) {
    return absl::DataLossError(absl::StrCat(
        "Saved ROM does not reopen to the edited room: ", saved.message()));
  }
  formatter.AddField("verified_reload", true);
  return absl::OkStatus();
}

}  // namespace

absl::Status DungeonPlaceSpriteCommandHandler::Execute(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  auto room_id_str_or = GetRequiredString(parser, "room");
  if (!room_id_str_or.ok()) {
    return room_id_str_or.status();
  }
  auto sprite_id_str_or = GetRequiredString(parser, "id");
  if (!sprite_id_str_or.ok()) {
    return sprite_id_str_or.status();
  }
  const std::string room_id_str = room_id_str_or.value();
  const std::string sprite_id_str = sprite_id_str_or.value();

  int room_id, sprite_id;
  if (!ParseHexString(room_id_str, &room_id)) {
    return absl::InvalidArgumentError("Invalid room ID. Must be hex.");
  }
  if (!ParseHexString(sprite_id_str, &sprite_id)) {
    return absl::InvalidArgumentError("Invalid sprite ID. Must be hex.");
  }
  auto room_status = ValidateRoomId(room_id, rom);
  if (!room_status.ok()) {
    return room_status;
  }

  auto x_or = GetRequiredInt(parser, "x");
  if (!x_or.ok()) {
    return x_or.status();
  }
  auto y_or = GetRequiredInt(parser, "y");
  if (!y_or.ok()) {
    return y_or.status();
  }
  auto subtype_or = GetOptionalInt(parser, "subtype", 0);
  if (!subtype_or.ok()) {
    return subtype_or.status();
  }
  auto layer_or = GetOptionalInt(parser, "layer", 0);
  if (!layer_or.ok()) {
    return layer_or.status();
  }

  int x = x_or.value();
  int y = y_or.value();
  int subtype = subtype_or.value();
  int layer = layer_or.value();
  bool do_write = parser.HasFlag("write");

  // Validate ranges
  RETURN_IF_ERROR(ValidateSpriteCoord(x, 'X'));
  RETURN_IF_ERROR(ValidateSpriteCoord(y, 'Y'));
  if (sprite_id < 0 || sprite_id > 0xFF) {
    return absl::InvalidArgumentError("Sprite ID must be 0x00-0xFF");
  }
  if (subtype < 0 || subtype > 0x1F) {
    return absl::InvalidArgumentError("Subtype must be 0-31 (5-bit flags)");
  }
  if (layer < 0 || layer > 1) {
    return absl::InvalidArgumentError("Layer must be 0 or 1");
  }

  RETURN_IF_ERROR(ValidateSpriteEncoding(sprite_id, x, y, subtype, layer));
  std::optional<StreamSaveManifestContext> manifest_context;
  ASSIGN_OR_RETURN(
      manifest_context,
      LoadStreamSaveManifestContext(parser, core::DungeonStreamType::kSprites));

  // Load room and its sprites
  zelda3::Room room = zelda3::LoadRoomHeaderFromRom(rom, room_id);
  room.LoadSprites();

  int count_before = static_cast<int>(room.GetSprites().size());

  // Add the new sprite
  room.GetSprites().emplace_back(
      static_cast<uint8_t>(sprite_id), static_cast<uint8_t>(x),
      static_cast<uint8_t>(y), static_cast<uint8_t>(subtype),
      static_cast<uint8_t>(layer));
  room.MarkSpritesDirty();

  formatter.BeginObject("Place Sprite");
  formatter.AddHexField("room_id", room_id, 2);
  formatter.AddHexField("sprite_id", sprite_id, 2);
  formatter.AddField("sprite_name", zelda3::ResolveSpriteName(sprite_id));
  formatter.AddField("x", x);
  formatter.AddField("y", y);
  formatter.AddField("subtype", subtype);
  formatter.AddField("layer", layer);
  formatter.AddField("sprites_before", count_before);
  formatter.AddField("sprites_after",
                     static_cast<int>(room.GetSprites().size()));
  formatter.AddField("mode", do_write ? "write" : "dry-run");

  if (const auto manifest_path = parser.GetString("manifest");
      manifest_path.has_value()) {
    formatter.AddField("manifest", *manifest_path);
    formatter.AddField("manifest_write_policy", "block");
  }
  const absl::Status status = SaveRoomSprites(
      rom, room_id, room,
      manifest_context.has_value() ? &*manifest_context : nullptr, do_write,
      formatter);
  formatter.EndObject();
  return status;
}

// ---------------------------------------------------------------------------
// dungeon-remove-sprite
// ---------------------------------------------------------------------------

absl::Status DungeonRemoveSpriteCommandHandler::Execute(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  auto room_id_str_or = GetRequiredString(parser, "room");
  if (!room_id_str_or.ok()) {
    return room_id_str_or.status();
  }
  const std::string room_id_str = room_id_str_or.value();

  int room_id;
  if (!ParseHexString(room_id_str, &room_id)) {
    return absl::InvalidArgumentError("Invalid room ID. Must be hex.");
  }
  auto room_status = ValidateRoomId(room_id, rom);
  if (!room_status.ok()) {
    return room_status;
  }

  bool do_write = parser.HasFlag("write");

  // Load room and its sprites
  zelda3::Room room = zelda3::LoadRoomHeaderFromRom(rom, room_id);
  room.LoadSprites();

  auto& sprites = room.GetSprites();
  int count_before = static_cast<int>(sprites.size());

  // Find sprite to remove: by --index or by --x/--y position.
  const bool has_index = parser.GetString("index").has_value();
  const bool has_x = parser.GetString("x").has_value();
  const bool has_y = parser.GetString("y").has_value();
  if (has_index && (has_x || has_y)) {
    return absl::InvalidArgumentError(
        "Use either --index or --x/--y, not both");
  }
  if (!has_index && has_x != has_y) {
    return absl::InvalidArgumentError(
        "Both --x and --y are required when removing by position");
  }
  if (!has_index && !has_x) {
    return absl::InvalidArgumentError(
        "Either --index or both --x and --y are required");
  }

  int remove_index = -1;
  if (has_index) {
    auto index_or = GetRequiredInt(parser, "index");
    if (!index_or.ok()) {
      return index_or.status();
    }
    remove_index = index_or.value();
  } else {
    auto x_or = GetRequiredInt(parser, "x");
    if (!x_or.ok()) {
      return x_or.status();
    }
    auto y_or = GetRequiredInt(parser, "y");
    if (!y_or.ok()) {
      return y_or.status();
    }

    const int x = x_or.value();
    const int y = y_or.value();
    RETURN_IF_ERROR(ValidateSpriteCoord(x, 'X'));
    RETURN_IF_ERROR(ValidateSpriteCoord(y, 'Y'));

    for (int i = 0; i < static_cast<int>(sprites.size()); ++i) {
      if (sprites[i].x() == x && sprites[i].y() == y) {
        remove_index = i;
        break;
      }
    }
    if (remove_index < 0) {
      return absl::NotFoundError(absl::StrFormat(
          "No sprite at (%d, %d) in room 0x%02X", x, y, room_id));
    }
  }

  if (remove_index < 0 || remove_index >= static_cast<int>(sprites.size())) {
    return absl::OutOfRangeError(
        absl::StrFormat("Sprite index %d out of range (room has %d sprites)",
                        remove_index, count_before));
  }

  std::optional<StreamSaveManifestContext> manifest_context;
  ASSIGN_OR_RETURN(
      manifest_context,
      LoadStreamSaveManifestContext(parser, core::DungeonStreamType::kSprites));

  // Report which sprite we're removing
  const auto& target = sprites[remove_index];
  formatter.BeginObject("Remove Sprite");
  formatter.AddHexField("room_id", room_id, 2);
  formatter.AddField("removed_index", remove_index);
  formatter.AddHexField("sprite_id", target.id(), 2);
  formatter.AddField("sprite_name", zelda3::ResolveSpriteName(target.id()));
  formatter.AddField("x", target.x());
  formatter.AddField("y", target.y());
  formatter.AddField("sprites_before", count_before);

  // Remove
  sprites.erase(sprites.begin() + remove_index);
  room.MarkSpritesDirty();
  formatter.AddField("sprites_after", static_cast<int>(sprites.size()));
  formatter.AddField("mode", do_write ? "write" : "dry-run");
  if (const auto manifest_path = parser.GetString("manifest");
      manifest_path.has_value()) {
    formatter.AddField("manifest", *manifest_path);
    formatter.AddField("manifest_write_policy", "block");
  }
  const absl::Status status = SaveRoomSprites(
      rom, room_id, room,
      manifest_context.has_value() ? &*manifest_context : nullptr, do_write,
      formatter);
  formatter.EndObject();
  return status;
}

// ---------------------------------------------------------------------------
// dungeon-move-sprite
// ---------------------------------------------------------------------------

absl::Status DungeonMoveSpriteCommandHandler::Execute(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  ASSIGN_OR_RETURN(const std::string room_id_str,
                   GetRequiredString(parser, "room"));
  int room_id;
  if (!ParseHexString(room_id_str, &room_id)) {
    return absl::InvalidArgumentError("Invalid room ID. Must be hex.");
  }
  RETURN_IF_ERROR(ValidateRoomId(room_id, rom));
  ASSIGN_OR_RETURN(const int index, GetRequiredInt(parser, "index"));
  ASSIGN_OR_RETURN(const int x, GetRequiredInt(parser, "x"));
  ASSIGN_OR_RETURN(const int y, GetRequiredInt(parser, "y"));
  RETURN_IF_ERROR(ValidateSpriteCoord(x, 'X'));
  RETURN_IF_ERROR(ValidateSpriteCoord(y, 'Y'));
  const bool do_write = parser.HasFlag("write");

  std::optional<StreamSaveManifestContext> manifest_context;
  ASSIGN_OR_RETURN(
      manifest_context,
      LoadStreamSaveManifestContext(parser, core::DungeonStreamType::kSprites));

  zelda3::Room room = zelda3::LoadRoomHeaderFromRom(rom, room_id);
  room.LoadSprites();
  auto& sprites = room.GetSprites();
  if (index < 0 || index >= static_cast<int>(sprites.size())) {
    return absl::OutOfRangeError(
        absl::StrFormat("Sprite index %d out of range (room has %d sprites)",
                        index, static_cast<int>(sprites.size())));
  }
  auto& sprite = sprites[index];
  ASSIGN_OR_RETURN(const int subtype,
                   GetOptionalInt(parser, "subtype", sprite.subtype()));
  if (subtype < 0 || subtype > 0x1F) {
    return absl::InvalidArgumentError("Subtype must be 0-31");
  }
  RETURN_IF_ERROR(
      ValidateSpriteEncoding(sprite.id(), x, y, subtype, sprite.layer()));

  if ((subtype & 7) == 7 && sprite.key_drop() != 0) {
    return absl::InvalidArgumentError(
        "An overlord cannot carry a key. Keep the key on a regular sprite.");
  }
  formatter.BeginObject("Move Sprite");
  formatter.AddHexField("room_id", room_id, 2);
  formatter.AddField("index", index);
  formatter.AddHexField("sprite_id", sprite.id(), 2);
  formatter.AddField("sprite_name", zelda3::ResolveSpriteName(sprite.id()));
  formatter.AddField("from_x", sprite.x());
  formatter.AddField("from_y", sprite.y());
  formatter.AddField("to_x", x);
  formatter.AddField("to_y", y);
  formatter.AddField("from_subtype", sprite.subtype());
  formatter.AddField("to_subtype", subtype);
  formatter.AddField("mode", do_write ? "write" : "dry-run");
  sprite.set_x(x);
  sprite.set_y(y);
  sprite.set_subtype(subtype);
  room.MarkSpritesDirty();
  if (const auto manifest_path = parser.GetString("manifest");
      manifest_path.has_value()) {
    formatter.AddField("manifest", *manifest_path);
    formatter.AddField("manifest_write_policy", "block");
  }
  const absl::Status status = SaveRoomSprites(
      rom, room_id, room,
      manifest_context.has_value() ? &*manifest_context : nullptr, do_write,
      formatter);
  formatter.EndObject();
  return status;
}

// ---------------------------------------------------------------------------
// dungeon-place-object
// ---------------------------------------------------------------------------

}  // namespace handlers
}  // namespace cli
}  // namespace yaze
