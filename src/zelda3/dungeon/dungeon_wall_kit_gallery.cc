#include "zelda3/dungeon/dungeon_wall_kit_gallery.h"

#include <algorithm>
#include <cctype>

#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "rom/rom.h"
#include "zelda3/dungeon/object_parser.h"
#include "zelda3/dungeon/room.h"

namespace yaze::zelda3 {
namespace {

char Lower(char c) {
  return static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
}

bool IsDigit(char c) {
  return std::isdigit(static_cast<unsigned char>(c)) != 0;
}

bool EndsWith(std::string_view text, std::string_view suffix) {
  return text.size() >= suffix.size() &&
         text.substr(text.size() - suffix.size()) == suffix;
}

}  // namespace

std::optional<int> ParseWallKitPageSlot(std::string_view page_label) {
  size_t i = 0;
  while (i < page_label.size() &&
         std::isspace(static_cast<unsigned char>(page_label[i]))) {
    ++i;
  }
  constexpr std::string_view kSlot = "slot";
  if (page_label.size() < i + kSlot.size()) {
    return std::nullopt;
  }
  for (size_t k = 0; k < kSlot.size(); ++k) {
    if (Lower(page_label[i + k]) != kSlot[k]) {
      return std::nullopt;
    }
  }
  i += kSlot.size();
  while (i < page_label.size() && page_label[i] == ' ') {
    ++i;
  }
  if (i >= page_label.size() || !IsDigit(page_label[i])) {
    return std::nullopt;
  }
  if (i + 1 < page_label.size() && IsDigit(page_label[i + 1])) {
    return std::nullopt;
  }
  const int slot = page_label[i] - '0';
  return slot <= 7 ? std::optional<int>(slot) : std::nullopt;
}

std::optional<int> ParseWallKitPageRemapSheet(std::string_view page_label) {
  std::string lower(page_label);
  std::transform(lower.begin(), lower.end(), lower.begin(), Lower);
  const size_t remap = lower.find(" remap");
  if (remap == std::string::npos) {
    return std::nullopt;
  }
  const size_t dollar = lower.rfind('$', remap);
  if (dollar == std::string::npos || remap - dollar - 1 < 1 ||
      remap - dollar - 1 > 2) {
    return std::nullopt;
  }
  int value = 0;
  for (size_t i = dollar + 1; i < remap; ++i) {
    const char c = lower[i];
    if (IsDigit(c)) {
      value = value * 16 + (c - '0');
    } else if (c >= 'a' && c <= 'f') {
      value = value * 16 + (c - 'a' + 10);
    } else {
      return std::nullopt;
    }
  }
  return value;
}

std::optional<int> ParseWallKitPaletteRow(std::string_view file_name) {
  std::string lower(file_name);
  std::transform(lower.begin(), lower.end(), lower.begin(), Lower);
  size_t pos = 0;
  while ((pos = lower.find("row", pos)) != std::string::npos) {
    const size_t digit = pos + 3;
    if (digit < lower.size() && IsDigit(lower[digit]) &&
        (digit + 1 >= lower.size() || !IsDigit(lower[digit + 1]))) {
      const int row = lower[digit] - '0';
      if (row <= 7) {
        return row;
      }
    }
    pos = digit;
  }
  return std::nullopt;
}

std::vector<uint8_t> WallKitPixelsToRoomSheet(std::span<const uint8_t> pixels) {
  std::vector<uint8_t> sheet(kWallKitRoomSheetBytes, 0);
  const size_t n = std::min(pixels.size(), sheet.size());
  for (size_t i = 0; i < n; ++i) {
    sheet[i] = pixels[i] & 0x07;
  }
  return sheet;
}

std::map<uint8_t, uint16_t> WallKitPaletteRowPatchesToCgram(
    std::span<const WallKitPaletteRowPatch> patches) {
  std::map<uint8_t, uint16_t> out;
  for (const auto& patch : patches) {
    if (patch.row < 2 || patch.row > 7) {
      continue;
    }
    const int half = patch.half_offset >= 8 ? 8 : 0;
    for (int c = 1; c < 8; ++c) {
      out[static_cast<uint8_t>(patch.row * 16 + half + c)] =
          patch.colors[c] & 0x7FFF;
    }
  }
  return out;
}

WallKitRoomPreview BuildWallKitRoomPreview(
    std::span<const WallKitPageSheet> pages,
    std::span<const uint8_t> room_blocks,
    const std::function<int(int)>& palette_half_for_slot,
    const std::optional<std::array<uint16_t, 16>>& primary_variant,
    std::string_view variant_name) {
  WallKitRoomPreview preview;
  for (const auto& page : pages) {
    if (page.slot < 0 || page.slot > 7 ||
        static_cast<size_t>(page.slot) >= room_blocks.size()) {
      preview.notes.push_back(
          "page without a Slot 0-7 label skipped (no target block)");
      continue;
    }
    const uint16_t sheet_id = room_blocks[page.slot];
    preview.sheet_overrides[sheet_id] = WallKitPixelsToRoomSheet(page.pixels);
    if (page.remap_sheet.has_value() && *page.remap_sheet != sheet_id) {
      preview.notes.push_back(absl::StrFormat(
          "slot %d: kit page was drawn for sheet $%02X; this room has $%02X "
          "there, so floor or other non-wall tiles in that sheet show kit art",
          page.slot, *page.remap_sheet, sheet_id));
    }

    const bool use_variant =
        page.primary_palette && primary_variant.has_value();
    if (!page.palette_row.has_value() || (!page.has_palette && !use_variant)) {
      continue;
    }
    WallKitPaletteRowPatch patch;
    patch.row = *page.palette_row;
    patch.half_offset =
        palette_half_for_slot ? palette_half_for_slot(page.slot) : 0;
    const auto& words = use_variant ? *primary_variant : page.palette;
    std::copy_n(words.begin(), patch.colors.size(), patch.colors.begin());
    patch.source = use_variant ? std::string(variant_name) : page.palette_name;
    const bool duplicate = std::any_of(
        preview.patches.begin(), preview.patches.end(), [&](const auto& p) {
          return p.row == patch.row && p.half_offset == patch.half_offset &&
                 p.colors == patch.colors;
        });
    if (!duplicate) {
      preview.patches.push_back(std::move(patch));
    }
  }
  preview.palette_overrides = WallKitPaletteRowPatchesToCgram(preview.patches);
  return preview;
}

WallKitRoomPreviewResult ApplyWallKitPreviewToRoom(
    Room& room, const WallKitRoomPreviewRequest& request) {
  WallKitRoomPreviewResult result;
  std::map<uint16_t, std::vector<uint8_t>> merged_sheets =
      request.base_sheet_overrides;
  std::map<uint8_t, uint16_t> palette_overrides;

  if (!request.pages.empty()) {
    const auto blocks = room.blocks();
    WallKitRoomPreview preview = BuildWallKitRoomPreview(
        request.pages, std::span<const uint8_t>(blocks.data(), blocks.size()),
        [&room](int slot) { return room.BackgroundPaletteOffset(slot); },
        request.primary_palette_variant, request.variant_name);
    result.notes = std::move(preview.notes);
    palette_overrides = std::move(preview.palette_overrides);
    for (auto& [sheet_id, pixels] : preview.sheet_overrides) {
      merged_sheets[sheet_id] = std::move(pixels);
    }
  } else if (request.primary_palette_variant.has_value()) {
    // Allow .pal variant recoloring on profile/kit previews that supply words
    // and kit sheets via ProjectWallKitResolver without manifest pages.
    WallKitPaletteRowPatch patch;
    patch.row = ParseWallKitPaletteRow(request.variant_name).value_or(5);
    patch.half_offset = room.BackgroundPaletteOffset(3);
    std::copy_n(request.primary_palette_variant->begin(), patch.colors.size(),
                patch.colors.begin());
    palette_overrides = WallKitPaletteRowPatchesToCgram(
        std::span<const WallKitPaletteRowPatch>(&patch, 1));
  }

  room.SetGraphicsSheetOverrides(std::move(merged_sheets));
  room.SetBackgroundPaletteOverrides(std::move(palette_overrides));

  const bool has_profile =
      request.profile != nullptr && request.profile->has_value();
  if (has_profile || !request.class_words_override.empty()) {
    WallKitRoomProfile compiled;
    if (has_profile) {
      compiled = **request.profile;
    } else if (const auto& active = room.compiled_wall_profile();
               active.has_value()) {
      compiled = *active;
    }
    if (!request.class_words_override.empty()) {
      compiled.class_words = request.class_words_override;
    }
    result.applied_words = !compiled.class_words.empty();
    room.SetCustomWallProfilePreview(std::move(compiled));
  }

  room.LoadRoomGraphics();
  result.graphics_status = room.compiled_wall_profile_status();
  if (request.render && result.graphics_status.ok()) {
    room.RenderRoomGraphics();
  }
  return result;
}

void ClearWallKitPreviewFromRoom(
    Room& room, uint8_t prior_preview_mode, uint8_t prior_forced_profile_id,
    const std::optional<WallKitRoomProfile>& prior_custom_profile,
    bool render) {
  room.SetGraphicsSheetOverrides({});
  room.SetBackgroundPaletteOverrides({});
  const auto mode = static_cast<Room::WallKitPreviewMode>(prior_preview_mode);
  if (mode == Room::WallKitPreviewMode::kCustomProfile &&
      prior_custom_profile.has_value()) {
    room.SetCustomWallProfilePreview(*prior_custom_profile);
  } else {
    room.SetWallKitPreviewMode(mode == Room::WallKitPreviewMode::kCustomProfile
                                   ? Room::WallKitPreviewMode::kAuto
                                   : mode,
                               prior_forced_profile_id);
  }
  room.LoadRoomGraphics();
  if (render) {
    room.RenderRoomGraphics();
  }
}

bool WallKitIdMatchesProfile(std::string_view kit_id,
                             const DungeonStyleManifest::ProfileInfo& profile) {
  if (kit_id.empty()) {
    return false;
  }
  if (!profile.kit.empty() &&
      (kit_id == profile.kit ||
       EndsWith(kit_id, std::string("_") + profile.kit))) {
    return true;
  }
  return kit_id == profile.name;
}

namespace {

std::string WordsFileStem(std::string_view words_file) {
  const size_t slash = words_file.find_last_of("/\\");
  if (slash != std::string_view::npos) {
    words_file.remove_prefix(slash + 1);
  }
  if (words_file.size() > 11 &&
      words_file.substr(words_file.size() - 11) == ".words.json") {
    words_file.remove_suffix(11);
  } else if (const size_t dot = words_file.rfind('.');
             dot != std::string_view::npos) {
    words_file.remove_suffix(words_file.size() - dot);
  }
  return std::string(words_file);
}

}  // namespace

WallKitUsage FindWallKitUsage(std::string_view kit_id,
                              const DungeonStyleManifest& manifest,
                              std::string_view words_file_stem) {
  WallKitUsage usage;
  // Exact kit/name matches win over suffix and words-stem matches.
  for (const auto& profile : manifest.profiles()) {
    if (!kit_id.empty() && (kit_id == profile.kit || kit_id == profile.name)) {
      usage.profile = profile;
      break;
    }
  }
  if (!usage.profile.has_value()) {
    for (const auto& profile : manifest.profiles()) {
      if (WallKitIdMatchesProfile(kit_id, profile)) {
        usage.profile = profile;
        break;
      }
    }
  }
  if (!usage.profile.has_value() && !words_file_stem.empty()) {
    const std::string target_stem = WordsFileStem(words_file_stem);
    for (const auto& profile : manifest.profiles()) {
      if (!profile.words_file.empty() &&
          WordsFileStem(profile.words_file) == target_stem) {
        usage.profile = profile;
        break;
      }
    }
  }
  if (!usage.profile.has_value()) {
    return usage;
  }
  for (const auto& entry : manifest.entries()) {
    const bool same_profile =
        entry.profile_name == usage.profile->name ||
        (entry.profile_name.empty() && entry.profile_id != 0 &&
         entry.profile_id == usage.profile->id);
    if (!same_profile) {
      continue;
    }
    usage.groups.push_back(entry.name);
    usage.rooms.insert(usage.rooms.end(), entry.rooms.begin(),
                       entry.rooms.end());
  }
  std::sort(usage.rooms.begin(), usage.rooms.end());
  usage.rooms.erase(std::unique(usage.rooms.begin(), usage.rooms.end()),
                    usage.rooms.end());
  return usage;
}

std::string FormatWallKitUsage(const WallKitUsage& usage, size_t max_rooms) {
  if (!usage.used()) {
    return "not used by any room";
  }
  std::vector<std::string> rooms;
  for (size_t i = 0; i < usage.rooms.size() && i < max_rooms; ++i) {
    rooms.push_back(absl::StrFormat("$%03X", usage.rooms[i]));
  }
  std::string text = "rooms " + absl::StrJoin(rooms, " ");
  if (usage.rooms.size() > max_rooms) {
    absl::StrAppendFormat(&text, " (+%zu)", usage.rooms.size() - max_rooms);
  }
  if (!usage.groups.empty()) {
    text += " · groups " + absl::StrJoin(usage.groups, ", ");
  }
  return text;
}

std::vector<int> FindTilePatternChangedObjects(
    Rom* rom, const DungeonTilePatterns& patterns,
    std::span<const int> object_ids) {
  std::vector<int> changed;
  if (rom == nullptr || patterns.words.empty()) {
    return changed;
  }
  std::vector<int> ids(object_ids.begin(), object_ids.end());
  std::sort(ids.begin(), ids.end());
  ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
  ObjectParser plain(rom);
  ObjectParser overlaid(rom, &patterns);
  for (const int id : ids) {
    auto base = plain.ParseObject(static_cast<int16_t>(id));
    auto with = overlaid.ParseObject(static_cast<int16_t>(id));
    if (!base.ok() || !with.ok()) {
      continue;
    }
    if (*base != *with) {
      changed.push_back(id);
    }
  }
  return changed;
}

}  // namespace yaze::zelda3
