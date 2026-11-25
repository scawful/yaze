#include "zelda3/sprite/sprite_capabilities.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <system_error>

#include "absl/strings/ascii.h"
#include "absl/strings/match.h"

namespace yaze::zelda3 {
namespace {

constexpr size_t kMaxAsmFileBytes = 1024 * 1024;

bool IsSafeRelativePath(std::string_view value) {
  if (value.empty() || value.find('\0') != std::string_view::npos ||
      value.find('\\') != std::string_view::npos ||
      value.find(':') != std::string_view::npos) {
    return false;
  }
  const std::filesystem::path path(value);
  if (path.is_absolute() || path.has_root_name() || path.has_root_directory()) {
    return false;
  }
  for (const auto& part : path) {
    if (part == "..") {
      return false;
    }
  }
  return true;
}

std::string StripAsmComment(std::string_view line) {
  char quote = 0;
  for (size_t i = 0; i < line.size(); ++i) {
    const char c = line[i];
    if (quote != 0) {
      if (c == quote) {
        quote = 0;
      }
    } else if (c == '"' || c == '\'') {
      quote = c;
    } else if (c == ';') {
      return std::string(line.substr(0, i));
    }
  }
  return std::string(line);
}

std::string NormalizeAsmForScan(std::string_view text) {
  std::string out;
  out.reserve(text.size());
  size_t pos = 0;
  while (pos < text.size()) {
    size_t eol = text.find('\n', pos);
    if (eol == std::string_view::npos) {
      eol = text.size();
    }
    out.append(StripAsmComment(text.substr(pos, eol - pos)));
    out.push_back('\n');
    pos = eol + 1;
  }
  return out;
}

bool ContainsAnyCaseInsensitive(
    std::string_view haystack_lower,
    std::initializer_list<std::string_view> needles) {
  for (std::string_view needle : needles) {
    if (absl::StrContains(haystack_lower, needle)) {
      return true;
    }
  }
  return false;
}

bool HasJumpTableIndirectCall(std::string_view lower_code) {
  if (ContainsAnyCaseInsensitive(
          lower_code, {"jumptablelocal", "%spritejumptable", "%jumptable"})) {
    return true;
  }
  // Look for `jsr (..., x)` or `jmp (..., x)` style jump-table dispatch.
  size_t pos = 0;
  while (pos < lower_code.size()) {
    size_t eol = lower_code.find('\n', pos);
    if (eol == std::string_view::npos) {
      eol = lower_code.size();
    }
    const std::string_view line = lower_code.substr(pos, eol - pos);
    const bool has_jump =
        absl::StrContains(line, "jsr") || absl::StrContains(line, "jmp");
    if (has_jump) {
      const size_t open = line.find('(');
      const size_t close = open == std::string_view::npos
                               ? std::string_view::npos
                               : line.find(')', open + 1);
      if (close != std::string_view::npos) {
        const std::string_view inner = line.substr(open + 1, close - open - 1);
        if (absl::StrContains(inner, ",x") || absl::StrContains(inner, ", x")) {
          return true;
        }
      }
    }
    pos = eol + 1;
  }
  return false;
}

}  // namespace

absl::StatusOr<std::string> ReadContiguousSpriteAsmFile(
    const std::filesystem::path& source_root, std::string_view relative_path) {
  if (source_root.empty()) {
    return absl::FailedPreconditionError("Source root is not configured");
  }
  if (!IsSafeRelativePath(relative_path)) {
    return absl::InvalidArgumentError("Unsafe relative source path");
  }
  std::error_code ec;
  const auto root = std::filesystem::canonical(source_root, ec);
  if (ec) {
    return absl::NotFoundError("Source root does not exist");
  }
  const auto target = std::filesystem::canonical(
      root / std::filesystem::path(relative_path), ec);
  if (ec) {
    return absl::NotFoundError("Sprite ASM source file not found");
  }
  auto root_it = root.begin();
  auto target_it = target.begin();
  for (; root_it != root.end(); ++root_it, ++target_it) {
    if (target_it == target.end() || *root_it != *target_it) {
      return absl::PermissionDeniedError("Source path escapes source root");
    }
  }
  if (!std::filesystem::is_regular_file(target, ec) || ec) {
    return absl::NotFoundError("Sprite ASM source is not a regular file");
  }
  const auto file_size = std::filesystem::file_size(target, ec);
  if (!ec && file_size > kMaxAsmFileBytes) {
    return absl::ResourceExhaustedError("Sprite ASM source exceeds 1 MiB");
  }
  std::ifstream stream(target, std::ios::binary);
  if (!stream.is_open()) {
    return absl::PermissionDeniedError("Cannot open sprite ASM source");
  }
  std::string text(kMaxAsmFileBytes + 1, '\0');
  stream.read(text.data(), static_cast<std::streamsize>(text.size()));
  text.resize(static_cast<size_t>(stream.gcount()));
  if (stream.bad()) {
    return absl::DataLossError("Failed while reading sprite ASM source");
  }
  if (text.size() > kMaxAsmFileBytes) {
    return absl::ResourceExhaustedError("Sprite ASM source exceeds 1 MiB");
  }
  return text;
}

std::vector<std::string_view> SpriteCapabilityLabels(uint32_t flags) {
  struct Entry {
    SpriteCapabilityFlag bit;
    std::string_view label;
  };
  static constexpr Entry kEntries[] = {
      {SpriteCapabilityFlag::kTalkNpc, "Talk NPC"},
      {SpriteCapabilityFlag::kBlocksPlayer, "Blocks Player"},
      {SpriteCapabilityFlag::kMovable, "Movable"},
      {SpriteCapabilityFlag::kCombatDamage, "Combat/Damage"},
      {SpriteCapabilityFlag::kDrawMultipleOam, "DrawMultiple OAM"},
      {SpriteCapabilityFlag::kMultiSubtype, "Multi-Subtype"},
      {SpriteCapabilityFlag::kScheduled, "Scheduled"},
      {SpriteCapabilityFlag::kJumpTableFsm, "JumpTable FSM"},
  };
  std::vector<std::string_view> labels;
  for (const auto& entry : kEntries) {
    if ((flags & static_cast<uint32_t>(entry.bit)) != 0) {
      labels.push_back(entry.label);
    }
  }
  return labels;
}

std::vector<SpriteSubtypeRow> BuildSpriteSubtypeTable(
    const SpriteDirectoryEntry& entry) {
  std::vector<SpriteSubtypeRow> rows;
  rows.reserve(entry.variants.size());
  for (const auto& variant : entry.variants) {
    SpriteSubtypeRow row;
    row.sprite_id = entry.id;
    row.subtype = variant.subtype;
    row.label = variant.label;
    row.subtype_const = variant.subtype_const;
    row.world_scope = variant.world_scope;
    row.room_scope = variant.room_scope;
    row.notes = variant.notes;
    row.placement_notes = variant.placement_notes;
    rows.push_back(std::move(row));
  }
  std::stable_sort(rows.begin(), rows.end(),
                   [](const SpriteSubtypeRow& a, const SpriteSubtypeRow& b) {
                     return a.subtype < b.subtype;
                   });
  return rows;
}

SpriteCapabilityReport InspectSpriteCapabilitiesFromSources(
    const SpriteDirectoryEntry& entry,
    const std::vector<std::string>& asm_texts, const NpcRoster* roster) {
  SpriteCapabilityReport report;
  report.sprite_id = entry.id;
  report.subtypes = BuildSpriteSubtypeTable(entry);

  auto set_flag = [&](SpriteCapabilityFlag flag) {
    report.flags |= static_cast<uint32_t>(flag);
  };

  if (entry.variants.size() > 1) {
    set_flag(SpriteCapabilityFlag::kMultiSubtype);
  }

  if (roster != nullptr) {
    const auto npcs = roster->NpcsForSprite(entry.id);
    if (npcs.size() > 1) {
      set_flag(SpriteCapabilityFlag::kMultiSubtype);
    }
    for (const auto* npc : npcs) {
      if (npc != nullptr && !npc->message_ids.empty()) {
        set_flag(SpriteCapabilityFlag::kTalkNpc);
      }
      if (npc != nullptr && !npc->schedule.empty()) {
        set_flag(SpriteCapabilityFlag::kScheduled);
      }
    }
  }

  for (const auto& raw_text : asm_texts) {
    const std::string stripped = NormalizeAsmForScan(raw_text);
    const std::string lower = absl::AsciiStrToLower(stripped);

    if (ContainsAnyCaseInsensitive(
            lower, {"%showsolicitedmessage", "sprite_showsolicitedmessage",
                    "%showunconditionalmessage",
                    "sprite_showmessageunconditional", "%showmessageoncontact",
                    "sprite_showmessageoncontact", "$1cf0"})) {
      set_flag(SpriteCapabilityFlag::kTalkNpc);
    }

    if (ContainsAnyCaseInsensitive(lower, {"sprite_playerCantPassThrough",
                                           "sprite_playercantpassthrough",
                                           "%playercantpassthrough"})) {
      set_flag(SpriteCapabilityFlag::kBlocksPlayer);
    }

    if (ContainsAnyCaseInsensitive(
            lower,
            {"sprite_move", "sprite_applyspeedtowardsplayer",
             "sprite_projectspeedtowardsplayer", "%movetowardplayer",
             "sprite_bouncefromtilecollision", "sprxspeed", "spryspeed"})) {
      set_flag(SpriteCapabilityFlag::kMovable);
    }

    if (ContainsAnyCaseInsensitive(
            lower,
            {"sprite_checkdamagetoplayer", "sprite_checkdamagefromplayer",
             "sprite_attemptdamagetoplayer", "%dodamagetoplayer"})) {
      set_flag(SpriteCapabilityFlag::kCombatDamage);
    }

    if (ContainsAnyCaseInsensitive(
            lower, {"sprite_drawmultiple", "spritedraw_tabulated",
                    "sprite_prepoamcoord", "sprite_oam_allocate"})) {
      set_flag(SpriteCapabilityFlag::kDrawMultipleOam);
    }

    if (ContainsAnyCaseInsensitive(lower, {"sprsubtype", "$0e80"})) {
      set_flag(SpriteCapabilityFlag::kMultiSubtype);
    }

    if (ContainsAnyCaseInsensitive(
            lower, {"schedule", "time_hour", "start_hour", "end_hour"})) {
      set_flag(SpriteCapabilityFlag::kScheduled);
    }

    if (HasJumpTableIndirectCall(lower)) {
      set_flag(SpriteCapabilityFlag::kJumpTableFsm);
    }
  }

  return report;
}

SpriteCapabilityReport InspectSpriteCapabilities(
    const SpriteDirectoryEntry& entry, const std::filesystem::path& source_root,
    const NpcRoster* roster) {
  std::vector<std::string> texts;
  std::vector<std::string> scanned;
  std::vector<std::string> unreadable;

  if (!source_root.empty()) {
    for (const auto& rel : entry.source_paths) {
      auto content = ReadContiguousSpriteAsmFile(source_root, rel);
      if (content.ok()) {
        texts.push_back(std::move(*content));
        scanned.push_back(rel);
      } else {
        unreadable.push_back(rel);
      }
    }
  }

  SpriteCapabilityReport report =
      InspectSpriteCapabilitiesFromSources(entry, texts, roster);
  report.source_files_scanned = std::move(scanned);
  report.unreadable_sources = std::move(unreadable);
  return report;
}

bool IsScheduleSlotActiveAtHour(const NpcScheduleEntry& slot, int hour) {
  if (hour < 0 || hour > 23 || slot.start_hour < 0 || slot.start_hour > 23 ||
      slot.end_hour < 0 || slot.end_hour > 23) {
    return false;
  }
  if (slot.start_hour <= slot.end_hour) {
    return hour >= slot.start_hour && hour <= slot.end_hour;
  }
  // Overnight wrap window (e.g. 20..05).
  return hour >= slot.start_hour || hour <= slot.end_hour;
}

int ParseScheduleAreaId(std::string_view raw_area) {
  raw_area = absl::StripAsciiWhitespace(raw_area);
  if (raw_area.empty()) {
    return -1;
  }
  if (raw_area.size() >= 2 && raw_area[0] == '0' &&
      (raw_area[1] == 'x' || raw_area[1] == 'X')) {
    raw_area.remove_prefix(2);
  } else if (raw_area[0] == '$') {
    raw_area.remove_prefix(1);
  }
  if (raw_area.empty()) {
    return -1;
  }
  const std::string digits(raw_area);
  char* end = nullptr;
  const long value = std::strtol(digits.c_str(), &end, 16);
  if (end == nullptr || *end != '\0' || value < 0 || value > 0xBF) {
    return -1;
  }
  return static_cast<int>(value);
}

std::vector<ActiveNpcScheduleSlot> FilterActiveNpcSchedules(
    const NpcRoster& roster, int hour, int sprite_id_filter) {
  std::vector<ActiveNpcScheduleSlot> active;
  if (hour < 0 || hour > 23) {
    return active;
  }
  for (const auto& npc : roster.npcs) {
    if (sprite_id_filter >= 0 && npc.sprite_id != sprite_id_filter) {
      continue;
    }
    for (const auto& slot : npc.schedule) {
      if (IsScheduleSlotActiveAtHour(slot, hour)) {
        active.push_back({&npc, &slot, ParseScheduleAreaId(slot.area)});
      }
    }
  }
  return active;
}

}  // namespace yaze::zelda3
