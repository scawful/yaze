#include "app/editor/graphics/sheet_browser_source_presentation.h"

#include <algorithm>
#include <filesystem>
#include <set>
#include <span>
#include <utility>

#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "app/gfx/types/graphics_sheet_constants.h"
#include "app/gfx/types/snes_tile.h"
#include "core/sheet_associations.h"
#include "nlohmann/json.hpp"
#include "util/rom_hash.h"
#include "zelda3/game_data.h"

namespace yaze::editor {
namespace {

std::string NormalizeSlashes(std::string_view path) {
  std::string out(path);
  std::replace(out.begin(), out.end(), '\\', '/');
  return out;
}

bool PathMatchesRelativeSuffix(std::string_view full_path,
                               std::string_view rel_path) {
  if (full_path.empty() || rel_path.empty()) {
    return false;
  }
  const std::string norm_full = NormalizeSlashes(full_path);
  const std::string norm_rel = NormalizeSlashes(rel_path);
  if (norm_full == norm_rel) {
    return true;
  }
  if (norm_full.size() > norm_rel.size() &&
      norm_full.compare(norm_full.size() - norm_rel.size(), norm_rel.size(),
                        norm_rel) == 0 &&
      norm_full[norm_full.size() - norm_rel.size() - 1] == '/') {
    return true;
  }
  return false;
}

bool ContainsWorld(const std::vector<uint8_t>& worlds, uint8_t world) {
  return std::find(worlds.begin(), worlds.end(), world) != worlds.end();
}

std::optional<uint16_t> ParseSpecSheetId(const nlohmann::json& item,
                                         bool* is_global_out) {
  if (item.contains("global_sheet")) {
    const auto& val = item["global_sheet"];
    std::optional<int> parsed;
    if (val.is_string()) {
      if (auto id_or =
              core::ParseAssociationIdString(val.get_ref<const std::string&>(),
                                             gfx::kGraphicsSheetCapacity - 1);
          id_or.ok()) {
        parsed = *id_or;
      }
    } else if (val.is_number_integer() && !val.is_boolean()) {
      const int raw = val.get<int>();
      if (raw >= 0 && raw < static_cast<int>(gfx::kGraphicsSheetCapacity)) {
        parsed = raw;
      }
    }
    if (parsed.has_value()) {
      if (is_global_out) {
        *is_global_out = true;
      }
      return static_cast<uint16_t>(*parsed);
    }
  } else if (item.contains("sprite_sheet")) {
    const auto& val = item["sprite_sheet"];
    std::optional<int> parsed;
    if (val.is_string()) {
      if (auto id_or = core::ParseAssociationIdString(
              val.get_ref<const std::string&>(), 0x6A);
          id_or.ok()) {
        parsed = *id_or;
      }
    } else if (val.is_number_integer() && !val.is_boolean()) {
      const int raw = val.get<int>();
      if (raw >= 0 && raw <= 0x6A) {
        parsed = raw;
      }
    }
    if (parsed.has_value()) {
      if (is_global_out) {
        *is_global_out = false;
      }
      return static_cast<uint16_t>(*parsed + zelda3::kSpriteSheetBase);
    }
  }
  return std::nullopt;
}

std::string CompactBppLabel(const SheetClassification& classification,
                            bool is_4bpp_preview) {
  if (is_4bpp_preview) {
    return "4bpp";
  }
  if (classification.bpp_label.rfind("2bpp", 0) == 0) {
    return "2bpp";
  }
  if (classification.bpp_label.find("Raw") != std::string::npos) {
    return "3bppR";
  }
  return "3bpp";
}

}  // namespace

const char* SheetSourceFormatBadge(SheetSourceFormat format) {
  switch (format) {
    case SheetSourceFormat::kNone:
      return "";
    case SheetSourceFormat::kPng:
      return "PNG";
    case SheetSourceFormat::kTextGrid:
      return "TXT";
  }
  return "";
}

const char* SheetSourceFormatLabel(SheetSourceFormat format) {
  switch (format) {
    case SheetSourceFormat::kNone:
      return "ROM";
    case SheetSourceFormat::kPng:
      return "Indexed PNG";
    case SheetSourceFormat::kTextGrid:
      return "Text Grid";
  }
  return "ROM";
}

const char* SheetRomSyncLabel(SheetRomSyncState state) {
  switch (state) {
    case SheetRomSyncState::kNotApplicable:
      return "ROM";
    case SheetRomSyncState::kRomUnavailable:
      return "ROM inventory unavailable";
    case SheetRomSyncState::kMatchesRom:
      return "Matches ROM";
    case SheetRomSyncState::kDiffersFromRom:
      return "Differs from ROM";
    case SheetRomSyncState::kSourceOnly:
      return "Source-only (not in ROM table)";
  }
  return "ROM";
}

std::string FormatWorldListCompact(const std::vector<uint8_t>& worlds) {
  if (worlds.empty()) {
    return {};
  }
  return absl::StrJoin(worlds, ",", [](std::string* out, uint8_t w) {
    out->append(absl::StrFormat("W%u", static_cast<unsigned>(w)));
  });
}

SheetSourceSpecMetadataIndex SheetSourceSpecMetadataIndex::ParseSpecJson(
    std::string_view json_text) {
  SheetSourceSpecMetadataIndex index;
  if (json_text.empty()) {
    return index;
  }
  const auto doc = nlohmann::json::parse(json_text, nullptr, false);
  if (doc.is_discarded() || !doc.is_object() || !doc.contains("sheets") ||
      !doc["sheets"].is_array()) {
    return index;
  }
  for (const auto& item : doc["sheets"]) {
    if (!item.is_object()) {
      continue;
    }
    bool is_global = false;
    const auto sid = ParseSpecSheetId(item, &is_global);
    if (!sid.has_value()) {
      continue;
    }
    SheetSourceSpecEntryMetadata meta;
    meta.sheet_id = *sid;
    meta.is_global = is_global;
    if (item.contains("source") && item["source"].is_string()) {
      meta.source_rel = item["source"].get<std::string>();
    }
    if (item.contains("why") && item["why"].is_string()) {
      meta.why = item["why"].get<std::string>();
    }
    if (item.contains("flag") && item["flag"].is_string()) {
      meta.flag = item["flag"].get<std::string>();
    }
    if (!is_global && item.contains("identity") &&
        item["identity"].is_boolean()) {
      meta.identity = item["identity"].get<bool>();
    }
    if (!is_global && item.contains("base_sha256") &&
        item["base_sha256"].is_string()) {
      meta.base_sha256 = item["base_sha256"].get<std::string>();
    }
    if (item.contains("worlds") && item["worlds"].is_array()) {
      for (const auto& w : item["worlds"]) {
        if (w.is_number_integer() && !w.is_boolean()) {
          const int raw = w.get<int>();
          if (raw >= 0 && raw <= 4) {
            meta.worlds.push_back(static_cast<uint8_t>(raw));
          }
        }
      }
      std::sort(meta.worlds.begin(), meta.worlds.end());
      meta.worlds.erase(std::unique(meta.worlds.begin(), meta.worlds.end()),
                        meta.worlds.end());
    }
    index.entries_by_sheet_[*sid].push_back(std::move(meta));
  }
  return index;
}

const SheetSourceSpecEntryMetadata* SheetSourceSpecMetadataIndex::Find(
    uint16_t sheet_id, std::string_view source_path,
    std::optional<uint8_t> active_world) const {
  const auto it = entries_by_sheet_.find(sheet_id);
  if (it == entries_by_sheet_.end() || it->second.empty()) {
    return nullptr;
  }
  const auto& entries = it->second;

  // 1. Exact relative-path suffix + active world match.
  if (!source_path.empty()) {
    if (active_world.has_value()) {
      for (const auto& entry : entries) {
        if (PathMatchesRelativeSuffix(source_path, entry.source_rel) &&
            (entry.worlds.empty() ||
             ContainsWorld(entry.worlds, *active_world))) {
          return &entry;
        }
      }
    }
    // 2. Exact relative-path suffix regardless of world.
    for (const auto& entry : entries) {
      if (PathMatchesRelativeSuffix(source_path, entry.source_rel)) {
        return &entry;
      }
    }
    // 3. Filename fallback + active world match.
    const std::string target_name =
        std::filesystem::path(source_path).filename().string();
    if (!target_name.empty()) {
      for (const auto& entry : entries) {
        if (std::filesystem::path(entry.source_rel).filename().string() ==
                target_name &&
            (!active_world.has_value() || entry.worlds.empty() ||
             ContainsWorld(entry.worlds, *active_world))) {
          return &entry;
        }
      }
    }
  }

  // 4. Active world match when no source_path matched.
  if (active_world.has_value()) {
    for (const auto& entry : entries) {
      if (!entry.worlds.empty() && ContainsWorld(entry.worlds, *active_world)) {
        return &entry;
      }
    }
  }

  // 5. Fallback to first entry only when no source_path was specified.
  if (source_path.empty()) {
    return &entries.front();
  }
  return nullptr;
}

SheetSourceOrigin ResolveSheetSourceOrigin(
    uint16_t sheet_id, const zelda3::GameData* game_data,
    std::optional<uint8_t> active_world,
    const SheetSourceSpecMetadataIndex* spec_index) {
  SheetSourceOrigin origin;
  if (game_data == nullptr || !game_data->gfx_sheet_source.has_value()) {
    if (spec_index != nullptr) {
      if (const auto* meta = spec_index->Find(sheet_id, {}, active_world)) {
        origin.spec_why = meta->why;
      }
    }
    return origin;
  }

  const auto& source = *game_data->gfx_sheet_source;
  const bool check_world_scope =
      active_world.has_value() && sheet_id >= gfx::kGraphicsSheetWindowBase;

  if (check_world_scope) {
    if (const auto wit = source.world_sheets().find({*active_world, sheet_id});
        wit != source.world_sheets().end()) {
      origin.is_source_backed_in_plane = true;
      origin.active_sheet = &wit->second;
    } else if (const auto it = source.sheets().find(sheet_id);
               it != source.sheets().end()) {
      if (it->second.worlds.empty()) {
        // Unscoped global entry applies across all worlds.
        origin.is_source_backed_in_plane = true;
        origin.active_sheet = &it->second;
      } else {
        // World-scoped entry exists only for OTHER worlds; not active here.
        std::set<uint8_t> other_worlds(it->second.worlds.begin(),
                                       it->second.worlds.end());
        for (const auto& [key, row] : source.world_sheets()) {
          (void)row;
          if (key.second == sheet_id) {
            other_worlds.insert(key.first);
          }
        }
        other_worlds.erase(*active_world);
        origin.other_source_worlds.assign(other_worlds.begin(),
                                          other_worlds.end());
        origin.has_source_in_other_worlds = !origin.other_source_worlds.empty();
      }
    }
  } else {
    if (const auto it = source.sheets().find(sheet_id);
        it != source.sheets().end()) {
      origin.is_source_backed_in_plane = true;
      origin.active_sheet = &it->second;
    }
  }

  if (origin.active_sheet != nullptr) {
    const auto& sheet = *origin.active_sheet;
    origin.is_global = sheet.is_global;
    origin.format =
        sheet.is_png ? SheetSourceFormat::kPng : SheetSourceFormat::kTextGrid;
    origin.source_path = sheet.path;
    origin.source_filename =
        std::filesystem::path(sheet.path).filename().string();
    origin.flag = sheet.flag;
    origin.worlds = sheet.worlds;
    if (spec_index != nullptr) {
      if (const auto* meta =
              spec_index->Find(sheet_id, sheet.path, active_world)) {
        origin.spec_why = meta->why;
        if (!origin.is_global && meta->identity) {
          origin.is_identity_override = true;
        }
      }
    }
  }

  return origin;
}

std::string ComputeSheet3bppSha1Short(absl::Span<const uint8_t> pixels) {
  if (pixels.size() != 4096u) {
    return {};
  }
  const std::vector<uint8_t> raw = gfx::IndexedToSnesSheet(
      std::span<const uint8_t>(pixels.data(), pixels.size()), 3);
  if (raw.empty()) {
    return {};
  }
  return util::ComputeSha1Hex(raw.data(), raw.size()).substr(0, 12);
}

SheetRomSyncState EvaluateSheetRomSyncState(
    const SheetSourceOrigin& origin, std::string_view source_sha1_short,
    const zelda3::GfxSheetInventoryEntry* rom_entry) {
  if (!origin.is_source_backed_in_plane) {
    return SheetRomSyncState::kNotApplicable;
  }
  if (rom_entry == nullptr) {
    return SheetRomSyncState::kRomUnavailable;
  }
  if (!rom_entry->error.empty() || rom_entry->sha1.empty()) {
    return SheetRomSyncState::kSourceOnly;
  }
  if (source_sha1_short.empty()) {
    return SheetRomSyncState::kRomUnavailable;
  }
  return source_sha1_short == rom_entry->sha1
             ? SheetRomSyncState::kMatchesRom
             : SheetRomSyncState::kDiffersFromRom;
}

bool LoadedPixelsMatchSource(const SheetSourceOrigin& origin,
                             absl::Span<const uint8_t> displayed_pixels) {
  if (!origin.is_source_backed_in_plane || origin.active_sheet == nullptr) {
    return true;
  }
  const auto& src = origin.active_sheet->pixels;
  if (displayed_pixels.size() != src.size()) {
    return false;
  }
  return std::equal(displayed_pixels.begin(), displayed_pixels.end(),
                    src.begin());
}

SheetCardPresentation BuildSheetCardPresentation(
    const SheetCardPresentationInput& input) {
  SheetCardPresentation out;
  out.id_text = input.is_modified ? absl::StrFormat("$%02X*", input.sheet_id)
                                  : absl::StrFormat("$%02X", input.sheet_id);
  out.bpp_text = CompactBppLabel(input.classification, input.is_4bpp_preview);
  out.role_badge = input.classification.short_badge;

  const auto& origin = input.origin;
  if (origin.is_source_backed_in_plane) {
    const char* fmt = SheetSourceFormatBadge(origin.format);
    if (origin.is_identity_override) {
      out.source_badge = absl::StrFormat("%s=ID", fmt);
      out.source_tone = SheetCardBadgeTone::kInfo;
    } else {
      out.source_badge = fmt;
      out.source_tone = SheetCardBadgeTone::kAccent;
    }

    if (input.is_modified) {
      out.state_badge = "MOD";
      out.state_tone = SheetCardBadgeTone::kWarning;
    } else if (!input.loaded_pixels_match_source) {
      out.state_badge = "STALE";
      out.state_tone = SheetCardBadgeTone::kWarning;
    } else if (input.rom_sync == SheetRomSyncState::kDiffersFromRom) {
      out.state_badge = "!=ROM";
      out.state_tone = origin.is_identity_override
                           ? SheetCardBadgeTone::kError
                           : SheetCardBadgeTone::kWarning;
    } else if (input.rom_sync == SheetRomSyncState::kSourceOnly) {
      out.state_badge = "NO ROM";
      out.state_tone = SheetCardBadgeTone::kInfo;
    }

    if (!origin.worlds.empty()) {
      out.world_tag =
          input.active_world.has_value()
              ? absl::StrFormat("W%u",
                                static_cast<unsigned>(*input.active_world))
              : FormatWorldListCompact(origin.worlds);
    }

    const char* scope_label =
        origin.is_identity_override
            ? "Identity Source"
            : (origin.is_global ? "Expanded $DF-$FE" : "Sprite Override");
    const std::string worlds_desc = FormatWorldListCompact(origin.worlds);
    if (!worlds_desc.empty()) {
      out.provenance_summary =
          absl::StrFormat("%s (%s, %s)", scope_label,
                          SheetSourceFormatLabel(origin.format), worlds_desc);
    } else {
      out.provenance_summary = absl::StrFormat(
          "%s (%s)", scope_label, SheetSourceFormatLabel(origin.format));
    }
  } else {
    if (input.is_modified) {
      out.state_badge = "MOD";
      out.state_tone = SheetCardBadgeTone::kWarning;
    } else if (input.rom_reserved) {
      out.state_badge = "RES";
      out.state_tone = SheetCardBadgeTone::kError;
    } else if (input.rom_flagged) {
      out.state_badge = "ASK";
      out.state_tone = SheetCardBadgeTone::kWarning;
    }

    if (origin.has_source_in_other_worlds) {
      out.source_badge = "ROM";
      out.source_tone = SheetCardBadgeTone::kNeutral;
      if (input.active_world.has_value()) {
        out.world_tag =
            absl::StrFormat("W%u", static_cast<unsigned>(*input.active_world));
      }
      const std::string active_tag =
          input.active_world.has_value()
              ? absl::StrFormat("W%u",
                                static_cast<unsigned>(*input.active_world))
              : "active plane";
      out.provenance_summary =
          absl::StrFormat("ROM/Base in %s (source in %s)", active_tag,
                          FormatWorldListCompact(origin.other_source_worlds));
    } else {
      out.provenance_summary = input.classification.provenance;
    }
  }

  if (!input.sheet_label.empty()) {
    out.footer_label = input.sheet_label;
  } else if (origin.is_source_backed_in_plane &&
             !origin.source_filename.empty()) {
    out.footer_label = origin.source_filename;
  } else {
    out.footer_label = input.classification.label;
  }

  return out;
}

}  // namespace yaze::editor
