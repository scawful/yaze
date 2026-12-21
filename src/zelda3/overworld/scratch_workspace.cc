#include "zelda3/overworld/scratch_workspace.h"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <iterator>
#include <limits>
#include <set>
#include <system_error>

#include "absl/strings/ascii.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "core/project.h"
#include "core/source_artifact_publisher.h"
#include "nlohmann/json.hpp"

namespace yaze::zelda3 {
namespace {

using Json = nlohmann::json;
using OrderedJson = nlohmann::ordered_json;

constexpr size_t kMaxScratchFileBytes = 4 * 1024 * 1024;  // 4 MiB for 128 sets

absl::Status InvalidScratch() {
  return absl::DataLossError("Invalid scratch workspace data");
}

bool IsInteger(const Json& value, int low, int high) {
  if (!value.is_number_integer())
    return false;
  if (value.is_number_unsigned()) {
    const auto number = value.get<uint64_t>();
    return (low <= 0 || number >= static_cast<uint64_t>(low)) &&
           number <= static_cast<uint64_t>(high);
  }
  const auto number = value.get<int64_t>();
  return number >= low && number <= high;
}

bool IsId(const Json& value) {
  return value.is_number_unsigned() && value.get<uint64_t>() > 0 &&
         value.get<uint64_t>() < std::numeric_limits<uint64_t>::max();
}

std::vector<std::string> NormalizeTags(std::vector<std::string> raw) {
  std::vector<std::string> out;
  std::set<std::string> seen;
  for (auto& t : raw) {
    std::string trimmed = std::string(absl::StripAsciiWhitespace(t));
    if (trimmed.empty() || trimmed.size() > 64) {
      continue;
    }
    if (seen.insert(trimmed).second) {
      out.push_back(std::move(trimmed));
    }
  }
  return out;
}

absl::StatusOr<std::vector<std::string>> ParseTagsJson(const Json& value) {
  if (!value.is_array() || value.size() > 64) {
    return InvalidScratch();
  }
  std::vector<std::string> tags;
  for (const auto& item : value) {
    if (!item.is_string() || item.get_ref<const std::string&>().size() > 64) {
      return InvalidScratch();
    }
    tags.push_back(item.get<std::string>());
  }
  return NormalizeTags(std::move(tags));
}

std::optional<int> ParseHexOrIntString(const std::string& text, int min_val,
                                       int max_val) {
  std::string s = std::string(absl::StripAsciiWhitespace(text));
  if (s.empty()) {
    return std::nullopt;
  }
  if (s == "-1") {
    return (min_val <= -1 && max_val >= -1) ? std::optional<int>(-1)
                                            : std::nullopt;
  }
  int base = 10;
  if (s.size() >= 2 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
    base = 16;
    s = s.substr(2);
  } else if (s[0] == '$') {
    base = 16;
    s = s.substr(1);
  }
  if (s.empty()) {
    return std::nullopt;
  }
  try {
    size_t used = 0;
    const long long val = std::stoll(s, &used, base);
    if (used != s.size() || val < min_val || val > max_val) {
      return std::nullopt;
    }
    return static_cast<int>(val);
  } catch (...) {
    return std::nullopt;
  }
}

std::optional<int> ParseTileIdKey(const std::string& text) {
  return ParseHexOrIntString(text, 0, 0xFFFF);
}

std::optional<int> ParseFlexibleInt(const Json& value, int min_val,
                                    int max_val) {
  if (IsInteger(value, min_val, max_val)) {
    return value.get<int>();
  }
  if (value.is_string()) {
    return ParseHexOrIntString(value.get<std::string>(), min_val, max_val);
  }
  return std::nullopt;
}

std::optional<int> ParseFlexibleTileCell(const Json& value) {
  if (value.is_null()) {
    return TileBrush::kTransparentTile;
  }
  if (IsInteger(value, TileBrush::kTransparentTile, 0xFFFF)) {
    return value.get<int>();
  }
  if (value.is_string()) {
    const std::string trimmed =
        std::string(absl::StripAsciiWhitespace(value.get<std::string>()));
    if (trimmed.empty() || trimmed == "-1" || trimmed == "transparent" ||
        trimmed == "none") {
      return TileBrush::kTransparentTile;
    }
    return ParseHexOrIntString(trimmed, TileBrush::kTransparentTile, 0xFFFF);
  }
  return std::nullopt;
}

std::string FormatTileCellHex(int tid) {
  if (TileBrush::IsTransparent(tid)) {
    return "-1";
  }
  return absl::StrFormat("0x%03X", tid);
}

absl::StatusOr<std::map<int, int>> ParseGfxSlotOverrides(const Json& value) {
  std::map<int, int> out;
  if (value.is_null()) {
    return out;
  }
  if (!value.is_object()) {
    return InvalidScratch();
  }
  for (const auto& [k, v] : value.items()) {
    auto slot = ParseHexOrIntString(k, 0, 7);
    auto sheet = ParseFlexibleInt(v, 0, 0xFF);
    if (!slot.has_value() || !sheet.has_value()) {
      return InvalidScratch();
    }
    out[*slot] = *sheet;
  }
  return out;
}

absl::StatusOr<ScratchPatternAnnotation> ParsePatternJson(const Json& value) {
  if (!value.is_object()) {
    return InvalidScratch();
  }
  ScratchPatternAnnotation pat;
  if (!value.contains("id") || !IsId(value["id"])) {
    return InvalidScratch();
  }
  pat.id = value["id"].get<uint64_t>();
  if (!value.contains("name") || !value["name"].is_string()) {
    return InvalidScratch();
  }
  pat.name = value["name"].get<std::string>();
  if (pat.name.empty() || pat.name.size() > 128) {
    return InvalidScratch();
  }
  if (value.contains("role")) {
    if (!value["role"].is_string() ||
        value["role"].get_ref<const std::string&>().size() > 64) {
      return InvalidScratch();
    }
    pat.role = value["role"].get<std::string>();
  }
  const Json& rect_src = (value.contains("rect") && value["rect"].is_object())
                             ? value["rect"]
                             : value;
  if (!rect_src.contains("x") || !IsInteger(rect_src["x"], 0, 31) ||
      !rect_src.contains("y") || !IsInteger(rect_src["y"], 0, 31) ||
      !rect_src.contains("width") || !IsInteger(rect_src["width"], 1, 32) ||
      !rect_src.contains("height") || !IsInteger(rect_src["height"], 1, 32)) {
    return InvalidScratch();
  }
  pat.x = rect_src["x"].get<int>();
  pat.y = rect_src["y"].get<int>();
  pat.width = rect_src["width"].get<int>();
  pat.height = rect_src["height"].get<int>();
  if (pat.x + pat.width > 32 || pat.y + pat.height > 32) {
    return InvalidScratch();
  }
  if (value.contains("tags")) {
    auto tags = ParseTagsJson(value["tags"]);
    if (!tags.ok()) {
      return tags.status();
    }
    pat.tags = std::move(*tags);
  }
  if (value.contains("notes")) {
    if (!value["notes"].is_string() ||
        value["notes"].get_ref<const std::string&>().size() > 2048) {
      return InvalidScratch();
    }
    pat.notes = value["notes"].get<std::string>();
  }
  return pat;
}

absl::StatusOr<ScratchTileLabel> ParseTileLabelJson(const Json& value) {
  if (!value.is_object()) {
    return InvalidScratch();
  }
  ScratchTileLabel label;
  if (!value.contains("tile_id") || !IsInteger(value["tile_id"], 0, 0xFFFF)) {
    return InvalidScratch();
  }
  label.tile_id = value["tile_id"].get<int>();
  if (!value.contains("name") || !value["name"].is_string()) {
    return InvalidScratch();
  }
  label.name = value["name"].get<std::string>();
  if (label.name.empty() || label.name.size() > 128) {
    return InvalidScratch();
  }
  if (value.contains("category")) {
    if (!value["category"].is_string() ||
        value["category"].get_ref<const std::string&>().size() > 64) {
      return InvalidScratch();
    }
    label.category = value["category"].get<std::string>();
  }
  if (value.contains("tags")) {
    auto tags = ParseTagsJson(value["tags"]);
    if (!tags.ok()) {
      return tags.status();
    }
    label.tags = std::move(*tags);
  }
  if (value.contains("notes")) {
    if (!value["notes"].is_string() ||
        value["notes"].get_ref<const std::string&>().size() > 2048) {
      return InvalidScratch();
    }
    label.notes = value["notes"].get<std::string>();
  }
  if (value.contains("source_map")) {
    auto sm = ParseFlexibleInt(value["source_map"], -1, 0xFFFF);
    if (!sm.has_value()) {
      return InvalidScratch();
    }
    label.source_map = *sm;
  }
  return label;
}

absl::StatusOr<ScratchPage> ParsePage(const Json& root, bool legacy) {
  if (!root.is_object())
    return InvalidScratch();
  ScratchPage page;
  if (!legacy) {
    if (!root.contains("id") || !IsId(root["id"]))
      return InvalidScratch();
    page.id = root["id"].get<uint64_t>();
  }
  if (root.contains("name")) {
    if (!root["name"].is_string())
      return InvalidScratch();
    page.name = root["name"].get<std::string>();
    if (page.name.empty() || page.name.size() > 128)
      return InvalidScratch();
  }
  if (root.contains("category")) {
    if (!root["category"].is_string() ||
        root["category"].get_ref<const std::string&>().size() > 64) {
      return InvalidScratch();
    }
    page.category = root["category"].get<std::string>();
  }
  if (root.contains("biome_id")) {
    if (!root["biome_id"].is_string() ||
        root["biome_id"].get_ref<const std::string&>().size() > 64) {
      return InvalidScratch();
    }
    page.biome_id = root["biome_id"].get<std::string>();
  }
  for (const auto* key : {"width", "height"}) {
    if (root.contains(key) && !IsInteger(root[key], 1, 32))
      return InvalidScratch();
  }
  page.width = root.value("width", 16);
  page.height = root.value("height", 16);
  if (root.contains("in_use") && !root["in_use"].is_boolean())
    return InvalidScratch();
  page.in_use = root.value("in_use", false);
  if (root.contains("preview_map") && !root["preview_map"].is_null()) {
    auto pm = ParseFlexibleInt(root["preview_map"], -1, 0xFFFF);
    if (!pm.has_value()) {
      return InvalidScratch();
    }
    page.source_map = *pm;
  } else if (root.contains("source_map") && !root["source_map"].is_null()) {
    auto sm = ParseFlexibleInt(root["source_map"], -1, 0xFFFF);
    if (!sm.has_value()) {
      return InvalidScratch();
    }
    page.source_map = *sm;
  }
  if (root.contains("lock_preview_map")) {
    if (!root["lock_preview_map"].is_boolean()) {
      return InvalidScratch();
    }
    page.lock_preview_map = root["lock_preview_map"].get<bool>();
  }
  if (root.contains("palette_override") &&
      !root["palette_override"].is_null()) {
    auto po = ParseFlexibleInt(root["palette_override"], 0, 0xFF);
    if (!po.has_value()) {
      return InvalidScratch();
    }
    page.palette_override = *po;
  }
  if (root.contains("gfx_slot_overrides") &&
      !root["gfx_slot_overrides"].is_null()) {
    auto slots = ParseGfxSlotOverrides(root["gfx_slot_overrides"]);
    if (!slots.ok()) {
      return slots.status();
    }
    page.gfx_slot_overrides = std::move(*slots);
  }
  if (!root.contains("tiles") || !root["tiles"].is_array() ||
      root["tiles"].size() < static_cast<size_t>(page.height) ||
      root["tiles"].size() > 32)
    return InvalidScratch();
  // Legacy v1 strictly rejects negative tile values; v2+ accepts -1 transparent.
  const int min_tile = legacy ? 0 : TileBrush::kTransparentTile;
  for (size_t y = 0; y < root["tiles"].size(); ++y) {
    const auto& row = root["tiles"][y];
    if (!row.is_array() || row.size() < static_cast<size_t>(page.width) ||
        row.size() > 32)
      return InvalidScratch();
    for (size_t x = 0; x < row.size(); ++x) {
      if (!IsInteger(row[x], min_tile, 0xFFFF))
        return InvalidScratch();
      page.tile_data[x][y] = row[x].get<int>();
    }
  }
  if (root.contains("tags")) {
    auto tags = ParseTagsJson(root["tags"]);
    if (!tags.ok()) {
      return tags.status();
    }
    page.tags = std::move(*tags);
  }
  if (root.contains("notes")) {
    if (!root["notes"].is_string() ||
        root["notes"].get_ref<const std::string&>().size() > 2048) {
      return InvalidScratch();
    }
    page.notes = root["notes"].get<std::string>();
  }
  if (root.contains("patterns")) {
    if (!root["patterns"].is_array() ||
        root["patterns"].size() > ScratchWorkspace::kMaxPatternsPerPage) {
      return InvalidScratch();
    }
    std::set<uint64_t> pattern_ids;
    uint64_t max_pid = 0;
    for (const auto& entry : root["patterns"]) {
      auto pat = ParsePatternJson(entry);
      if (!pat.ok()) {
        return pat.status();
      }
      if (!pattern_ids.insert(pat->id).second) {
        return InvalidScratch();
      }
      max_pid = std::max(max_pid, pat->id);
      page.patterns.push_back(std::move(*pat));
    }
    page.next_pattern_id = max_pid + 1;
  }
  if (root.contains("next_pattern_id")) {
    if (!IsId(root["next_pattern_id"])) {
      return InvalidScratch();
    }
    page.next_pattern_id =
        std::max(page.next_pattern_id, root["next_pattern_id"].get<uint64_t>());
  }
  return page;
}

absl::StatusOr<std::optional<std::string>> ReadContents(
    const std::filesystem::path& path) {
  std::error_code error;
  const bool exists = std::filesystem::exists(path, error);
  if (error)
    return absl::InternalError(
        absl::StrCat("Cannot inspect scratch workspace: ", error.message()));
  if (!exists)
    return std::optional<std::string>{};
  if (!std::filesystem::is_regular_file(path, error) || error)
    return absl::FailedPreconditionError(
        "Scratch workspace is not a regular file");
  const auto size = std::filesystem::file_size(path, error);
  if (error || size > kMaxScratchFileBytes)
    return absl::DataLossError("Scratch workspace exceeds the 4 MiB limit");
  std::ifstream input(path, std::ios::binary);
  if (!input)
    return absl::PermissionDeniedError("Cannot read scratch workspace");
  std::string contents((std::istreambuf_iterator<char>(input)), {});
  if (input.bad())
    return absl::InternalError("Failed to read scratch workspace");
  return std::optional<std::string>(std::move(contents));
}

bool ApplyPatternBookIntoState(const Json& root, ScratchWorkspaceState& merged,
                               bool replace_mode) {
  if (!root.is_object() || !root.contains("schema") ||
      !root["schema"].is_string()) {
    return false;
  }
  const std::string schema = root["schema"].get<std::string>();
  if (schema != ScratchWorkspace::kPatternBookSchemaV1 &&
      schema != ScratchWorkspace::kPatternBookSchemaV2) {
    return false;
  }

  if (replace_mode) {
    merged = ScratchWorkspaceState{};
    merged.pages.clear();
    merged.selected_id = 0;
    merged.next_id = 1;
  }

  // Merge Tile16 labels.
  if (root.contains("tile16_labels") && root["tile16_labels"].is_object()) {
    for (const auto& [key, item] : root["tile16_labels"].items()) {
      if (!item.is_object()) {
        continue;
      }
      int tid = -1;
      if (item.contains("id") && IsInteger(item["id"], 0, 0xFFFF)) {
        tid = item["id"].get<int>();
      } else if (auto parsed = ParseTileIdKey(key); parsed.has_value()) {
        tid = *parsed;
      }
      if (tid < 0 || !item.contains("name") || !item["name"].is_string()) {
        continue;
      }
      ScratchTileLabel label;
      label.tile_id = tid;
      label.name = item["name"].get<std::string>();
      if (label.name.empty() || label.name.size() > 128) {
        continue;
      }
      if (item.contains("category") && item["category"].is_string()) {
        label.category = item["category"].get<std::string>().substr(0, 64);
      }
      if (item.contains("notes") && item["notes"].is_string()) {
        label.notes = item["notes"].get<std::string>().substr(0, 2048);
      }
      if (item.contains("tags") && item["tags"].is_array()) {
        if (auto parsed_tags = ParseTagsJson(item["tags"]); parsed_tags.ok()) {
          label.tags = std::move(*parsed_tags);
        }
      }
      if (item.contains("source_map")) {
        if (auto sm = ParseFlexibleInt(item["source_map"], -1, 0xFFFF);
            sm.has_value()) {
          label.source_map = *sm;
        }
      }
      if (merged.tile_labels.contains(tid) ||
          merged.tile_labels.size() < ScratchWorkspace::kMaxTileLabels) {
        merged.tile_labels[tid] = std::move(label);
      }
    }
  }

  // File open restores individual sets. Explicit import still merges by name.
  std::set<std::string> repeated_sets;
  bool page_limit_hit = false;
  auto find_or_create_page = [&](const std::string& page_name,
                                 bool init_transparent,
                                 bool append = false) -> ScratchPage* {
    for (auto& p : merged.pages) {
      if (p.name == page_name) {
        if (append) {
          repeated_sets.insert(page_name);
          break;
        }
        return &p;
      }
    }
    if (merged.pages.size() >= ScratchWorkspace::kMaxPages) {
      page_limit_hit = true;
      return nullptr;
    }
    ScratchPage np;
    np.id = merged.next_id++;
    np.name = page_name.empty() ? absl::StrCat("Imported ", np.id)
                                : page_name.substr(0, 128);
    if (init_transparent) {
      for (auto& col : np.tile_data) {
        col.fill(TileBrush::kTransparentTile);
      }
    }
    merged.pages.push_back(std::move(np));
    return &merged.pages.back();
  };

  auto apply_pattern_object = [&](ScratchPage* page, const Json& po,
                                  bool stamp_tiles) {
    if (page == nullptr || !po.is_object() || !po.contains("name") ||
        !po["name"].is_string()) {
      return;
    }
    const std::string pname = po["name"].get<std::string>();
    if (pname.empty() || pname.size() > 128) {
      return;
    }
    ScratchPatternAnnotation pat;
    pat.name = pname;
    if (po.contains("role") && po["role"].is_string()) {
      pat.role = po["role"].get<std::string>().substr(0, 64);
    }
    if (po.contains("tags") && po["tags"].is_array()) {
      if (auto pt = ParseTagsJson(po["tags"]); pt.ok()) {
        pat.tags = std::move(*pt);
      }
    }
    if (po.contains("notes") && po["notes"].is_string()) {
      pat.notes = po["notes"].get<std::string>().substr(0, 2048);
    }
    const Json& r =
        (po.contains("rect") && po["rect"].is_object()) ? po["rect"] : po;
    pat.x = r.contains("x") && IsInteger(r["x"], 0, 31) ? r["x"].get<int>() : 0;
    pat.y = r.contains("y") && IsInteger(r["y"], 0, 31) ? r["y"].get<int>() : 0;
    pat.width = r.contains("width") && IsInteger(r["width"], 1, 32)
                    ? r["width"].get<int>()
                    : 1;
    pat.height = r.contains("height") && IsInteger(r["height"], 1, 32)
                     ? r["height"].get<int>()
                     : 1;
    if (pat.x + pat.width > 32 || pat.y + pat.height > 32) {
      return;
    }
    if (stamp_tiles) {
      const Json* tile_grid = nullptr;
      if (po.contains("tiles_hex") && po["tiles_hex"].is_array()) {
        tile_grid = &po["tiles_hex"];
      } else if (po.contains("tiles") && po["tiles"].is_array()) {
        tile_grid = &po["tiles"];
      }
      if (tile_grid != nullptr) {
        page->width = std::max(page->width, pat.x + pat.width);
        page->height = std::max(page->height, pat.y + pat.height);
        for (size_t dy = 0;
             dy < tile_grid->size() && pat.y + static_cast<int>(dy) < 32;
             ++dy) {
          if (!(*tile_grid)[dy].is_array()) {
            continue;
          }
          for (size_t dx = 0; dx < (*tile_grid)[dy].size() &&
                              pat.x + static_cast<int>(dx) < 32;
               ++dx) {
            if (auto cell = ParseFlexibleTileCell((*tile_grid)[dy][dx]);
                cell.has_value()) {
              page->tile_data[pat.x + dx][pat.y + dy] = *cell;
              if (!TileBrush::IsTransparent(*cell)) {
                page->in_use = true;
              }
            }
          }
        }
      }
    }

    auto existing =
        std::find_if(page->patterns.begin(), page->patterns.end(),
                     [&](const auto& e) { return e.name == pat.name; });
    if (existing != page->patterns.end()) {
      pat.id = existing->id;
      *existing = std::move(pat);
    } else if (page->patterns.size() < ScratchWorkspace::kMaxPatternsPerPage) {
      pat.id = page->next_pattern_id++;
      page->patterns.push_back(std::move(pat));
    }
  };

  auto apply_set_or_layout = [&](const Json& lo, bool is_v2_set) {
    if (!lo.is_object() || !lo.contains("name") || !lo["name"].is_string()) {
      return;
    }
    ScratchPage* page = find_or_create_page(
        lo["name"].get<std::string>(), is_v2_set, replace_mode && is_v2_set);
    if (page == nullptr) {
      return;
    }
    if (lo.contains("category") && lo["category"].is_string()) {
      page->category = lo["category"].get<std::string>().substr(0, 64);
    }
    if (lo.contains("biome_id") && lo["biome_id"].is_string()) {
      page->biome_id = lo["biome_id"].get<std::string>().substr(0, 64);
    }
    if (lo.contains("width") && IsInteger(lo["width"], 1, 32)) {
      page->width = lo["width"].get<int>();
    }
    if (lo.contains("height") && IsInteger(lo["height"], 1, 32)) {
      page->height = lo["height"].get<int>();
    }
    const bool explicit_in_use =
        lo.contains("in_use") && lo["in_use"].is_boolean();
    if (explicit_in_use) {
      page->in_use = lo["in_use"].get<bool>();
    }
    if (lo.contains("preview_map") && !lo["preview_map"].is_null()) {
      if (auto pm = ParseFlexibleInt(lo["preview_map"], -1, 0xFFFF);
          pm.has_value()) {
        page->source_map = *pm;
        if (is_v2_set && !lo.contains("lock_preview_map") && *pm >= 0) {
          page->lock_preview_map = true;
        }
      }
    } else if (lo.contains("source_map") && !lo["source_map"].is_null()) {
      if (auto sm = ParseFlexibleInt(lo["source_map"], -1, 0xFFFF);
          sm.has_value()) {
        page->source_map = *sm;
      }
    }
    if (lo.contains("lock_preview_map") &&
        lo["lock_preview_map"].is_boolean()) {
      page->lock_preview_map = lo["lock_preview_map"].get<bool>();
    }
    if (lo.contains("palette_override")) {
      if (lo["palette_override"].is_null()) {
        page->palette_override.reset();
      } else if (auto po = ParseFlexibleInt(lo["palette_override"], 0, 0xFF);
                 po.has_value()) {
        page->palette_override = *po;
      }
    }
    if (lo.contains("gfx_slot_overrides") &&
        lo["gfx_slot_overrides"].is_object()) {
      if (auto slots = ParseGfxSlotOverrides(lo["gfx_slot_overrides"]);
          slots.ok()) {
        page->gfx_slot_overrides = std::move(*slots);
      }
    }
    if (lo.contains("tags") && lo["tags"].is_array()) {
      if (auto pt = ParseTagsJson(lo["tags"]); pt.ok()) {
        page->tags = std::move(*pt);
      }
    }
    if (lo.contains("notes") && lo["notes"].is_string()) {
      page->notes = lo["notes"].get<std::string>().substr(0, 2048);
    }

    const Json* tile_grid = nullptr;
    if (lo.contains("tiles_hex") && lo["tiles_hex"].is_array()) {
      tile_grid = &lo["tiles_hex"];
    } else if (lo.contains("tiles") && lo["tiles"].is_array()) {
      tile_grid = &lo["tiles"];
    }
    if (tile_grid != nullptr) {
      if (is_v2_set) {
        for (auto& col : page->tile_data) {
          col.fill(TileBrush::kTransparentTile);
        }
      }
      int max_h = static_cast<int>(std::min<size_t>(tile_grid->size(), 32));
      int max_w = 0;
      bool any_opaque = false;
      for (size_t y = 0; y < tile_grid->size() && y < 32; ++y) {
        if (!(*tile_grid)[y].is_array()) {
          continue;
        }
        max_w = std::max(max_w, static_cast<int>(std::min<size_t>(
                                    (*tile_grid)[y].size(), 32)));
        for (size_t x = 0; x < (*tile_grid)[y].size() && x < 32; ++x) {
          if (auto cell = ParseFlexibleTileCell((*tile_grid)[y][x]);
              cell.has_value()) {
            page->tile_data[x][y] = *cell;
            if (!TileBrush::IsTransparent(*cell)) {
              any_opaque = true;
            }
          }
        }
      }
      if (!lo.contains("width") && max_w > 0) {
        page->width = max_w;
      }
      if (!lo.contains("height") && max_h > 0) {
        page->height = max_h;
      }
      if (any_opaque && !explicit_in_use) {
        page->in_use = true;
      }
    }

    if (lo.contains("patterns") && lo["patterns"].is_array()) {
      // Allow pattern-level tiles_hex/tiles to populate the set when no
      // set-level tile grid was provided.
      const bool stamp_from_patterns = (tile_grid == nullptr);
      for (const auto& po : lo["patterns"]) {
        apply_pattern_object(page, po, stamp_from_patterns);
      }
    }
  };

  // V2 canonical "sets" array.
  if (root.contains("sets") && root["sets"].is_array()) {
    for (const auto& so : root["sets"]) {
      apply_set_or_layout(so, /*is_v2_set=*/true);
    }
  }

  // V1 legacy "layouts" array.
  if (root.contains("layouts") && root["layouts"].is_array()) {
    for (const auto& lo : root["layouts"]) {
      apply_set_or_layout(lo, /*is_v2_set=*/false);
    }
  }

  // Top-level "patterns" array (v1 canonical or v2 agent summary).
  if (root.contains("patterns") && root["patterns"].is_array()) {
    for (const auto& po : root["patterns"]) {
      if (!po.is_object() || !po.contains("name") || !po["name"].is_string()) {
        continue;
      }
      const std::string page_name =
          po.contains("page") && po["page"].is_string()
              ? po["page"].get<std::string>()
              : std::string("Imported Patterns");
      // The flat index repeats the nested annotations. With duplicate page
      // names, applying it to the first page leaks later annotations into it.
      if (repeated_sets.contains(page_name)) {
        const auto& name = po["name"].get_ref<const std::string&>();
        const bool nested = std::any_of(
            merged.pages.begin(), merged.pages.end(), [&](const auto& p) {
              return p.name == page_name &&
                     std::any_of(
                         p.patterns.begin(), p.patterns.end(),
                         [&](const auto& pat) { return pat.name == name; });
            });
        if (nested)
          continue;
      }
      ScratchPage* page = find_or_create_page(page_name, false);
      apply_pattern_object(page, po,
                           /*stamp_tiles=*/page != nullptr && !page->in_use);
    }
  }

  if (replace_mode && page_limit_hit)
    return false;
  if (merged.pages.empty()) {
    ScratchPage def;
    def.id = merged.next_id++;
    merged.pages.push_back(std::move(def));
  }
  if (replace_mode) {
    merged.selected_id = merged.pages.front().id;
    if (root.contains("selected_set") && root["selected_set"].is_string()) {
      const std::string wanted = root["selected_set"].get<std::string>();
      if (repeated_sets.contains(wanted) &&
          root.contains("selected_set_index") &&
          IsInteger(root["selected_set_index"], 0,
                    static_cast<int>(merged.pages.size()) - 1)) {
        const auto& page =
            merged.pages[root["selected_set_index"].get<size_t>()];
        if (page.name == wanted) {
          merged.selected_id = page.id;
          return true;
        }
      }
      for (const auto& p : merged.pages) {
        if (p.name == wanted) {
          merged.selected_id = p.id;
          break;
        }
      }
    }
  }
  return true;
}

// Import is additive. Validate both representations before publishing anything,
// including the flat index which old books use as their only tile source.
absl::StatusOr<std::vector<std::vector<int>>> ImportGrid(const Json& entry) {
  std::vector<std::vector<int>> result;
  for (const char* key : {"tiles_hex", "tiles"}) {
    if (!entry.contains(key))
      continue;
    const auto& rows = entry[key];
    if (!rows.is_array() || rows.empty() || rows.size() > 32)
      return absl::InvalidArgumentError("Expected 1 to 32 rows");
    std::vector<std::vector<int>> grid;
    for (const auto& row : rows) {
      if (!row.is_array() || row.empty() || row.size() > 32 ||
          row.size() != rows.front().size())
        return absl::InvalidArgumentError("Uneven or oversized tile grid");
      grid.emplace_back();
      for (const auto& item : row) {
        const auto tile = ParseFlexibleTileCell(item);
        if (!tile)
          return absl::InvalidArgumentError(absl::StrFormat(
              "Invalid tile at (%d,%d)", grid.back().size(), grid.size() - 1));
        grid.back().push_back(*tile);
      }
    }
    if (!result.empty() && grid != result)
      return absl::InvalidArgumentError("tiles and tiles_hex disagree");
    result = std::move(grid);
  }
  return result;
}

absl::Status ImportBook(const Json& root, ScratchWorkspaceState& out,
                        const ScratchWorkspaceState* existing = nullptr) {
  using W = ScratchWorkspace;
  if (!root.contains("schema") || (root["schema"] != W::kPatternBookSchemaV1 &&
                                   root["schema"] != W::kPatternBookSchemaV2))
    return absl::InvalidArgumentError("Expected a v1 or v2 pattern book");
  for (const char* key : {"sets", "layouts", "patterns"})
    if (root.contains(key) && !root[key].is_array())
      return absl::InvalidArgumentError(absl::StrCat("Invalid ", key));
  out.pages.clear();
  out.next_id = 1;
  if (root.contains("tile16_labels")) {
    const auto& labels = root["tile16_labels"];
    if (!labels.is_object())
      return absl::InvalidArgumentError("Expected Tile16 labels by ID");
    for (const auto& [key, value] : labels.items()) {
      auto id = ParseTileIdKey(key);
      if (!value.is_object() || !id ||
          (value.contains("id") &&
           (!IsInteger(value["id"], 0, 65535) || value["id"] != *id)))
        return absl::InvalidArgumentError(absl::StrCat("Invalid label ", key));
      Json label = value;
      label["tile_id"] = *id;
      auto parsed = ParseTileLabelJson(label);
      if (!parsed.ok() || !out.tile_labels.emplace(*id, *parsed).second)
        return absl::InvalidArgumentError(
            absl::StrCat("Invalid or repeated label ", key));
    }
  }
  std::map<std::string, size_t> index;
  std::map<std::string, std::set<int>> written;
  auto pattern = [&](ScratchPage& page, Json po) -> absl::Status {
    const auto bad = [&](const std::string& why) {
      return absl::InvalidArgumentError(absl::StrCat(
          page.name, " / ",
          po.is_object() && po.contains("name") && po["name"].is_string()
              ? po["name"].get<std::string>()
              : "(unnamed)",
          " - ", why));
    };
    if (!po.is_object() || (po.contains("rect") && !po["rect"].is_object()))
      return bad("Invalid stamp rectangle");
    auto grid = ImportGrid(po);
    if (!grid.ok())
      return bad(std::string(grid.status().message()));
    auto& rect = po.contains("rect") ? po["rect"] : po;
    if (!grid->empty()) {
      if (!rect.contains("x"))
        rect["x"] = 0;
      if (!rect.contains("y"))
        rect["y"] = 0;
      if (!rect.contains("width"))
        rect["width"] = grid->front().size();
      if (!rect.contains("height"))
        rect["height"] = grid->size();
    }
    po["id"] = uint64_t{1};
    auto p = ParsePatternJson(po);
    if (!p.ok())
      return bad("Check name, bounds and metadata");
    if (po.contains("source_map") && !po["source_map"].is_null()) {
      const auto source = ParseFlexibleInt(po["source_map"], -1, 0xffff);
      if (!source || (page.source_map >= 0 && page.source_map != *source))
        return bad("Source maps disagree");
      page.source_map = *source;
    }
    if (!grid->empty() &&
        (grid->size() != static_cast<size_t>(p->height) ||
         grid->front().size() != static_cast<size_t>(p->width)))
      return bad("Tile grid does not match the rectangle");
    auto& seen = written[page.name];
    for (int y = 0; y < p->height; ++y) {
      for (int x = 0; x < p->width; ++x) {
        const int cx = p->x + x, cy = p->y + y;
        int& cell = page.tile_data[cx][cy];
        if (grid->empty()) {
          if (!seen.count(32 * cy + cx))
            return bad("Missing stamp tiles");
          continue;
        }
        const int tile = (*grid)[y][x];
        if (!seen.insert(32 * cy + cx).second && cell != tile)
          return bad(absl::StrFormat("Conflicting tile at (%d,%d)", cx, cy));
        cell = tile;
        if (!TileBrush::IsTransparent(tile))
          page.in_use = true;
      }
    }
    for (const auto& old : page.patterns) {
      if (old.name != p->name)
        continue;
      p->id = old.id;
      if (*p != old)
        return bad("Conflicting stamp name");
      return absl::OkStatus();
    }
    if (page.patterns.size() >= W::kMaxPatternsPerPage)
      return bad("Too many stamps");
    p->id = page.next_pattern_id++;
    page.patterns.push_back(std::move(*p));
    return absl::OkStatus();
  };
  for (const char* key : {"sets", "layouts"}) {
    if (!root.contains(key))
      continue;
    for (const auto& entry : root[key]) {
      if (!entry.is_object() || !entry.contains("name") ||
          !entry["name"].is_string())
        return absl::InvalidArgumentError("Unnamed Scratch page");
      const auto name = entry["name"].get<std::string>();
      const auto bad = [&](const std::string& why) {
        return absl::InvalidArgumentError(absl::StrCat(name, " - ", why));
      };
      if (name.empty() || name.size() > 128 ||
          !index.emplace(name, out.pages.size()).second)
        return bad("Invalid or repeated page name");
      if (out.pages.size() >= W::kMaxPages)
        return bad("Too many pages");
      auto grid = ImportGrid(entry);
      if (!grid.ok())
        return bad(std::string(grid.status().message()));
      if (grid->empty() &&
          (!entry.contains("patterns") || entry["patterns"].empty()))
        return bad("No supported tile grid or stamps");
      Json page = entry;
      page["id"] = out.next_id++;
      page.erase("patterns");
      page.erase("next_pattern_id");
      if (!page.contains("width"))
        page["width"] = grid->empty() ? 32 : grid->front().size();
      if (!page.contains("height"))
        page["height"] = grid->empty() ? 32 : grid->size();
      if (!page.contains("in_use"))
        page["in_use"] = !grid->empty();
      if (page.contains("preview_map") && !page["preview_map"].is_null() &&
          !page.contains("lock_preview_map") && std::string(key) == "sets")
        page["lock_preview_map"] = true;
      std::vector<std::vector<int>> tiles(32, std::vector<int>(32, -1));
      for (size_t y = 0; y < grid->size(); ++y)
        for (size_t x = 0; x < (*grid)[y].size(); ++x) {
          tiles[y][x] = (*grid)[y][x];
          written[name].insert(static_cast<int>(32 * y + x));
        }
      page["tiles"] = std::move(tiles);
      auto parsed = ParsePage(page, false);
      if (!parsed.ok())
        return bad("Invalid page dimensions or settings");
      if (!parsed->in_use && !grid->empty()) {
        for (const auto& row : *grid)
          for (int cell : row)
            if (!TileBrush::IsTransparent(cell))
              return bad("Inactive page contains tiles. Mark it in use first.");
      }
      if (entry.contains("patterns")) {
        if (!entry["patterns"].is_array())
          return bad("Invalid stamps");
        for (const auto& po : entry["patterns"]) {
          const auto status = pattern(*parsed, po);
          if (!status.ok())
            return status;
        }
      }
      out.pages.push_back(std::move(*parsed));
    }
  }
  if (root.contains("patterns")) {
    for (const auto& po : root["patterns"]) {
      if (!po.is_object() || (po.contains("page") && !po["page"].is_string()))
        return absl::InvalidArgumentError("Invalid stamp or page");
      const auto name = po.value("page", std::string("Imported Patterns"));
      if (!index.count(name)) {
        if (name.empty() || name.size() > 128 ||
            out.pages.size() >= W::kMaxPages)
          return absl::InvalidArgumentError("Invalid stamp page or page limit");
        index[name] = out.pages.size();
        auto& page = out.pages.emplace_back();
        page.id = out.next_id++;
        page.name = name;
        page.width = page.height = 32;
        for (auto& column : page.tile_data)
          column.fill(-1);
        // A flat annotation can name a region on a page already in Scratch.
        // Never invent blank cells for a missing page or overwrite its tiles.
        if (existing) {
          for (const auto& original : existing->pages) {
            if (original.name != name)
              continue;
            page = original;
            page.patterns.clear();
            page.next_pattern_id = 1;
            for (int y = 0; y < original.height; ++y)
              for (int x = 0; x < original.width; ++x)
                written[name].insert(32 * y + x);
            break;
          }
        }
      }
      const auto status = pattern(out.pages[index.at(name)], po);
      if (!status.ok())
        return status;
    }
  }
  if (out.pages.empty() && out.tile_labels.empty())
    return absl::InvalidArgumentError("No supported pages, stamps or labels");
  return absl::OkStatus();
}

bool IsJsonExtension(const std::filesystem::path& path) {
  std::string ext = path.extension().string();
  std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) {
    return static_cast<char>(std::tolower(c));
  });
  return ext == ".json";
}

}  // namespace

std::vector<std::string> ScratchWorkspace::ParseTagsCsv(absl::string_view csv) {
  std::vector<std::string> raw;
  size_t pos = 0;
  while (pos <= csv.size()) {
    const size_t comma = csv.find(',', pos);
    const absl::string_view part = comma == absl::string_view::npos
                                       ? csv.substr(pos)
                                       : csv.substr(pos, comma - pos);
    raw.emplace_back(part);
    if (comma == absl::string_view::npos) {
      break;
    }
    pos = comma + 1;
  }
  return NormalizeTags(std::move(raw));
}

std::string ScratchWorkspace::JoinTagsCsv(
    const std::vector<std::string>& tags) {
  std::string out;
  for (size_t i = 0; i < tags.size(); ++i) {
    if (i > 0) {
      out += ", ";
    }
    out += tags[i];
  }
  return out;
}

bool ScratchPage::operator==(const ScratchPage& other) const {
  return id == other.id && name == other.name && category == other.category &&
         biome_id == other.biome_id && width == other.width &&
         height == other.height && in_use == other.in_use &&
         source_map == other.source_map &&
         lock_preview_map == other.lock_preview_map &&
         palette_override == other.palette_override &&
         gfx_slot_overrides == other.gfx_slot_overrides &&
         tile_data == other.tile_data && tags == other.tags &&
         notes == other.notes && patterns == other.patterns &&
         next_pattern_id == other.next_pattern_id;
}

TileBrush ScratchPage::AsBrush() const {
  TileBrush brush;
  brush.width = width;
  brush.height = height;
  brush.tile_ids.reserve(static_cast<size_t>(width) * height);
  for (int y = 0; y < height; ++y)
    for (int x = 0; x < width; ++x)
      brush.tile_ids.push_back(tile_data[x][y]);
  return brush;
}

TileBrush ScratchPage::PatternAsBrush(
    const ScratchPatternAnnotation& pattern) const {
  const int x0 = std::clamp(pattern.x, 0, 31);
  const int y0 = std::clamp(pattern.y, 0, 31);
  const int w = std::clamp(pattern.width, 1, 32 - x0);
  const int h = std::clamp(pattern.height, 1, 32 - y0);
  TileBrush brush;
  brush.width = w;
  brush.height = h;
  brush.tile_ids.reserve(static_cast<size_t>(w * h));
  for (int dy = 0; dy < h; ++dy) {
    for (int dx = 0; dx < w; ++dx) {
      brush.tile_ids.push_back(tile_data[x0 + dx][y0 + dy]);
    }
  }
  return brush;
}

bool ScratchWorkspaceState::operator==(
    const ScratchWorkspaceState& other) const {
  return pages == other.pages && selected_id == other.selected_id &&
         next_id == other.next_id && tile_labels == other.tile_labels;
}

void ScratchWorkspace::Restore(const ScratchWorkspaceState& state) {
  // Restoring an Undo snapshot must not recycle an ID already issued later.
  const uint64_t next_id = std::max(state_.next_id, state.next_id);
  state_ = state;
  state_.next_id = next_id;
}

ScratchPage& ScratchWorkspace::current() {
  return const_cast<ScratchPage&>(
      static_cast<const ScratchWorkspace*>(this)->current());
}

const ScratchPage& ScratchWorkspace::current() const {
  const auto it = std::find_if(
      state_.pages.begin(), state_.pages.end(),
      [&](const auto& page) { return page.id == state_.selected_id; });
  return it != state_.pages.end() ? *it : state_.pages.front();
}

ScratchPage* ScratchWorkspace::FindPageByName(absl::string_view name) {
  for (auto& page : state_.pages) {
    if (page.name == name) {
      return &page;
    }
  }
  return nullptr;
}

const ScratchPage* ScratchWorkspace::FindPageByName(
    absl::string_view name) const {
  for (const auto& page : state_.pages) {
    if (page.name == name) {
      return &page;
    }
  }
  return nullptr;
}

bool ScratchWorkspace::Select(uint64_t id) {
  for (const auto& page : state_.pages) {
    if (page.id == id) {
      state_.selected_id = id;
      return true;
    }
  }
  return false;
}

absl::Status ScratchWorkspace::AddPage(bool duplicate) {
  if (state_.pages.size() >= kMaxPages ||
      state_.next_id >= std::numeric_limits<uint64_t>::max() - 1)
    return absl::ResourceExhaustedError(
        absl::StrCat("Scratch workspace is full (", kMaxPages, " pages)"));
  ScratchPage page = duplicate ? current() : ScratchPage{};
  page.id = state_.next_id++;
  page.name = duplicate ? page.name.substr(0, 123) + " copy"
                        : absl::StrCat("Scratch ", page.id);
  state_.selected_id = page.id;
  state_.pages.push_back(std::move(page));
  return absl::OkStatus();
}

absl::Status ScratchWorkspace::DeletePage() {
  if (state_.pages.size() <= 1)
    return absl::FailedPreconditionError("Keep at least one scratch layout");
  const uint64_t selected = state_.selected_id;
  state_.pages.erase(std::remove_if(state_.pages.begin(), state_.pages.end(),
                                    [selected](const auto& page) {
                                      return page.id == selected;
                                    }),
                     state_.pages.end());
  state_.selected_id = state_.pages.front().id;
  return absl::OkStatus();
}

absl::Status ScratchWorkspace::Rename(absl::string_view name) {
  if (name.empty() || name.size() > 128)
    return absl::InvalidArgumentError(
        "Scratch name must contain 1 to 128 bytes");
  current().name = std::string(name);
  return absl::OkStatus();
}

absl::Status ScratchWorkspace::Resize(int width, int height) {
  if (width < 1 || width > 32 || height < 1 || height > 32)
    return absl::InvalidArgumentError(
        "Scratch dimensions must be 1 to 32 tiles");
  current().width = width;
  current().height = height;
  return absl::OkStatus();
}

absl::Status ScratchWorkspace::Stamp(const TileBrush& brush, int x, int y) {
  if (!brush.valid())
    return absl::InvalidArgumentError("Invalid scratch Tile16 brush");
  if (x < 0 || y < 0 || x >= current().width || y >= current().height)
    return absl::OutOfRangeError("Scratch stamp anchor is outside the page");
  auto& page = current();
  bool stamped = false;
  for (int sy = 0; sy < brush.height && y + sy < page.height; ++sy) {
    for (int sx = 0; sx < brush.width && x + sx < page.width; ++sx) {
      const int tile_id = brush.at(sx, sy);
      if (TileBrush::IsTransparent(tile_id))
        continue;
      page.tile_data[x + sx][y + sy] = tile_id;
      stamped = true;
    }
  }
  if (stamped)
    page.in_use = true;
  return absl::OkStatus();
}

absl::Status ScratchWorkspace::Capture(const TileBrush& brush, int source_map) {
  if (!brush.valid() || brush.width > 32 || brush.height > 32)
    return absl::InvalidArgumentError(
        "Capture a selection up to 32 by 32 tiles");
  if (source_map < -1 || source_map > 0xFFFF)
    return absl::InvalidArgumentError("Invalid scratch source map");
  const auto status = AddPage();
  if (!status.ok())
    return status;
  auto& page = current();
  page.width = brush.width;
  page.height = brush.height;
  page.source_map = source_map;
  page.lock_preview_map = (source_map >= 0);
  const auto base = absl::StrCat("Map ", source_map, " selection");
  std::string name = base;
  for (int suffix = 2; FindPageByName(name); ++suffix)
    name = absl::StrCat(base, " (", suffix, ")");
  page.name = std::move(name);
  return Stamp(brush, 0, 0);
}

absl::StatusOr<std::pair<int, int>> ScratchWorkspace::CaptureIntoCurrentPage(
    const TileBrush& brush, absl::string_view pattern_name,
    absl::string_view pattern_role) {
  if (!brush.valid() || brush.width > 32 || brush.height > 32) {
    return absl::InvalidArgumentError(
        "Capture a selection up to 32 by 32 tiles");
  }
  auto& page = current();
  int place_x = 0;
  int place_y = 0;
  if (!page.in_use) {
    // Fresh empty page: initialize to transparent so stamped shape is crisp.
    for (auto& col : page.tile_data) {
      col.fill(TileBrush::kTransparentTile);
    }
    page.width = std::max(page.width, brush.width);
    page.height = std::max(page.height, brush.height);
  } else {
    // Mark cells occupied by existing opaque tiles or existing pattern rects.
    std::array<std::array<bool, 32>, 32> occupied{};
    for (int y = 0; y < page.height; ++y) {
      for (int x = 0; x < page.width; ++x) {
        if (!TileBrush::IsTransparent(page.tile_data[x][y]) &&
            page.tile_data[x][y] != 0) {
          occupied[x][y] = true;
        }
      }
    }
    for (const auto& pat : page.patterns) {
      for (int y = pat.y; y < std::min(32, pat.y + pat.height); ++y) {
        for (int x = pat.x; x < std::min(32, pat.x + pat.width); ++x) {
          occupied[x][y] = true;
        }
      }
    }
    auto rect_free = [&](int rx, int ry, int rw, int rh) {
      if (rx + rw > 32 || ry + rh > 32) {
        return false;
      }
      for (int y = ry; y < ry + rh; ++y) {
        for (int x = rx; x < rx + rw; ++x) {
          if (occupied[x][y]) {
            return false;
          }
        }
      }
      return true;
    };
    bool found = false;
    // First try within current page bounds, then allow expanding up to 32x32.
    for (int pass = 0; pass < 2 && !found; ++pass) {
      const int limit_w = (pass == 0) ? page.width : 32;
      const int limit_h = (pass == 0) ? page.height : 32;
      for (int y = 0; y + brush.height <= limit_h && !found; ++y) {
        for (int x = 0; x + brush.width <= limit_w && !found; ++x) {
          if (rect_free(x, y, brush.width, brush.height)) {
            place_x = x;
            place_y = y;
            found = true;
          }
        }
      }
    }
    if (!found) {
      return absl::ResourceExhaustedError(
          "No open space left on the active scratch page (32x32 max)");
    }
    const int old_w = page.width;
    const int old_h = page.height;
    const int new_w = std::max(old_w, place_x + brush.width);
    const int new_h = std::max(old_h, place_y + brush.height);
    if (new_w > old_w || new_h > old_h) {
      for (int y = 0; y < new_h; ++y) {
        for (int x = 0; x < new_w; ++x) {
          if (x >= old_w || y >= old_h) {
            page.tile_data[x][y] = TileBrush::kTransparentTile;
          }
        }
      }
      page.width = new_w;
      page.height = new_h;
    }
  }

  for (int sy = 0; sy < brush.height; ++sy) {
    for (int sx = 0; sx < brush.width; ++sx) {
      const int tid = brush.at(sx, sy);
      if (!TileBrush::IsTransparent(tid)) {
        page.tile_data[place_x + sx][place_y + sy] = tid;
        page.in_use = true;
      }
    }
  }

  const std::string trimmed_name(absl::StripAsciiWhitespace(pattern_name));
  if (!trimmed_name.empty()) {
    ScratchPatternAnnotation pat;
    pat.name = trimmed_name;
    pat.role = std::string(pattern_role);
    pat.x = place_x;
    pat.y = place_y;
    pat.width = brush.width;
    pat.height = brush.height;
    auto pat_status = AddPattern(std::move(pat));
    if (!pat_status.ok()) {
      return pat_status.status();
    }
  }
  return std::make_pair(place_x, place_y);
}

void ScratchWorkspace::Clear(bool transparent) {
  auto& page = current();
  page.in_use = false;
  page.patterns.clear();
  const int fill_val = transparent ? TileBrush::kTransparentTile : 0;
  for (auto& column : page.tile_data)
    column.fill(fill_val);
}

absl::Status ScratchWorkspace::SetPageMetadata(std::vector<std::string> tags,
                                               absl::string_view notes) {
  if (notes.size() > 2048) {
    return absl::InvalidArgumentError(
        "Scratch page notes must be 2048 bytes or fewer");
  }
  auto& page = current();
  page.tags = NormalizeTags(std::move(tags));
  page.notes = std::string(notes);
  return absl::OkStatus();
}

absl::Status ScratchWorkspace::SetPageCategory(absl::string_view category) {
  std::string trimmed(absl::StripAsciiWhitespace(category));
  if (trimmed.size() > 64) {
    return absl::InvalidArgumentError(
        "Scratch category must be 64 bytes or fewer");
  }
  current().category = std::move(trimmed);
  return absl::OkStatus();
}

absl::Status ScratchWorkspace::SetPageBiomeId(absl::string_view biome_id) {
  std::string trimmed(absl::StripAsciiWhitespace(biome_id));
  if (trimmed.size() > 64) {
    return absl::InvalidArgumentError(
        "Scratch biome_id must be 64 bytes or fewer");
  }
  current().biome_id = std::move(trimmed);
  return absl::OkStatus();
}

absl::Status ScratchWorkspace::SetPagePreviewContext(
    int preview_map, bool lock_preview_map, std::optional<int> palette_override,
    std::map<int, int> gfx_slot_overrides) {
  if (preview_map < -1 || preview_map > 0xFFFF) {
    return absl::InvalidArgumentError("Invalid scratch preview_map");
  }
  if (palette_override.has_value() &&
      (*palette_override < 0 || *palette_override > 0xFF)) {
    return absl::InvalidArgumentError("palette_override must be in 0..255");
  }
  for (const auto& [slot, sheet] : gfx_slot_overrides) {
    if (slot < 0 || slot > 7 || sheet < 0 || sheet > 0xFF) {
      return absl::InvalidArgumentError(
          "gfx_slot_overrides requires slot 0..7 and sheet 0..255");
    }
  }
  auto& page = current();
  page.source_map = preview_map;
  page.lock_preview_map = lock_preview_map;
  page.palette_override = palette_override;
  page.gfx_slot_overrides = std::move(gfx_slot_overrides);
  return absl::OkStatus();
}

absl::StatusOr<uint64_t> ScratchWorkspace::AddPattern(
    ScratchPatternAnnotation pattern) {
  auto& page = current();
  if (page.patterns.size() >= kMaxPatternsPerPage) {
    return absl::ResourceExhaustedError(
        "Maximum labeled patterns reached for this scratch page (128)");
  }
  pattern.name = std::string(absl::StripAsciiWhitespace(pattern.name));
  if (pattern.name.empty() || pattern.name.size() > 128) {
    return absl::InvalidArgumentError(
        "Pattern name must contain 1 to 128 bytes");
  }
  if (pattern.role.size() > 64 || pattern.notes.size() > 2048) {
    return absl::InvalidArgumentError("Pattern role or notes exceed limit");
  }
  if (pattern.x < 0 || pattern.y < 0 || pattern.width < 1 ||
      pattern.height < 1 || pattern.x + pattern.width > 32 ||
      pattern.y + pattern.height > 32) {
    return absl::InvalidArgumentError("Pattern bounds must fit within 32x32");
  }
  pattern.tags = NormalizeTags(std::move(pattern.tags));
  pattern.id = page.next_pattern_id++;
  const uint64_t assigned_id = pattern.id;
  page.patterns.push_back(std::move(pattern));
  return assigned_id;
}

absl::Status ScratchWorkspace::UpdatePattern(
    const ScratchPatternAnnotation& pattern) {
  auto& page = current();
  auto it = std::find_if(page.patterns.begin(), page.patterns.end(),
                         [&](const auto& p) { return p.id == pattern.id; });
  if (it == page.patterns.end()) {
    return absl::NotFoundError("Pattern annotation not found");
  }
  ScratchPatternAnnotation normalized = pattern;
  normalized.name = std::string(absl::StripAsciiWhitespace(normalized.name));
  if (normalized.name.empty() || normalized.name.size() > 128) {
    return absl::InvalidArgumentError(
        "Pattern name must contain 1 to 128 bytes");
  }
  if (normalized.role.size() > 64 || normalized.notes.size() > 2048) {
    return absl::InvalidArgumentError("Pattern role or notes exceed limit");
  }
  if (normalized.x < 0 || normalized.y < 0 || normalized.width < 1 ||
      normalized.height < 1 || normalized.x + normalized.width > 32 ||
      normalized.y + normalized.height > 32) {
    return absl::InvalidArgumentError("Pattern bounds must fit within 32x32");
  }
  normalized.tags = NormalizeTags(std::move(normalized.tags));
  *it = std::move(normalized);
  return absl::OkStatus();
}

absl::Status ScratchWorkspace::RemovePattern(uint64_t pattern_id) {
  auto& page = current();
  const size_t before = page.patterns.size();
  page.patterns.erase(std::remove_if(page.patterns.begin(), page.patterns.end(),
                                     [pattern_id](const auto& p) {
                                       return p.id == pattern_id;
                                     }),
                      page.patterns.end());
  if (page.patterns.size() == before) {
    return absl::NotFoundError("Pattern annotation not found");
  }
  return absl::OkStatus();
}

const ScratchPatternAnnotation* ScratchWorkspace::FindPattern(
    uint64_t pattern_id) const {
  const auto& page = current();
  for (const auto& p : page.patterns) {
    if (p.id == pattern_id) {
      return &p;
    }
  }
  return nullptr;
}

const ScratchPatternAnnotation* ScratchWorkspace::FindPatternByName(
    absl::string_view name) const {
  const auto& page = current();
  for (const auto& p : page.patterns) {
    if (p.name == name) {
      return &p;
    }
  }
  return nullptr;
}

std::vector<const ScratchPatternAnnotation*> ScratchWorkspace::PatternsAtCell(
    int x, int y) const {
  std::vector<const ScratchPatternAnnotation*> hits;
  const auto& page = current();
  for (const auto& p : page.patterns) {
    if (x >= p.x && x < p.x + p.width && y >= p.y && y < p.y + p.height) {
      hits.push_back(&p);
    }
  }
  return hits;
}

absl::Status ScratchWorkspace::SetTileLabel(ScratchTileLabel label) {
  if (label.tile_id < 0 || label.tile_id > 0xFFFF) {
    return absl::InvalidArgumentError("Tile16 ID out of range");
  }
  label.name = std::string(absl::StripAsciiWhitespace(label.name));
  if (label.name.empty() || label.name.size() > 128) {
    return absl::InvalidArgumentError(
        "Tile16 label name must contain 1 to 128 bytes");
  }
  if (label.category.size() > 64 || label.notes.size() > 2048) {
    return absl::InvalidArgumentError(
        "Tile16 label category or notes exceed limit");
  }
  if (!state_.tile_labels.contains(label.tile_id) &&
      state_.tile_labels.size() >= kMaxTileLabels) {
    return absl::ResourceExhaustedError("Maximum Tile16 labels reached (1024)");
  }
  label.tags = NormalizeTags(std::move(label.tags));
  state_.tile_labels[label.tile_id] = std::move(label);
  return absl::OkStatus();
}

bool ScratchWorkspace::RemoveTileLabel(int tile_id) {
  return state_.tile_labels.erase(tile_id) > 0;
}

const ScratchTileLabel* ScratchWorkspace::FindTileLabel(int tile_id) const {
  auto it = state_.tile_labels.find(tile_id);
  if (it == state_.tile_labels.end()) {
    return nullptr;
  }
  return &it->second;
}

absl::Status ScratchWorkspace::Parse(absl::string_view contents) {
  if (contents.size() > kMaxScratchFileBytes)
    return absl::DataLossError("Scratch workspace exceeds the 4 MiB limit");
  const auto root =
      Json::parse(contents.begin(), contents.end(), nullptr, false);
  if (!root.is_object()) {
    return InvalidScratch();
  }

  // First-class Pattern Book v1/v2 support for project-tracked scratch_sets.json.
  if (root.contains("schema") && root["schema"].is_string()) {
    ScratchWorkspaceState parsed;
    if (root.contains("patterns") && !root.contains("sets") &&
        !root.contains("layouts")) {
      const auto status = ImportBook(root, parsed);
      if (!status.ok())
        return status;
      if (parsed.pages.empty())
        return InvalidScratch();
      parsed.selected_id = parsed.pages.front().id;
    } else if (!ApplyPatternBookIntoState(root, parsed,
                                          /*replace_mode=*/true)) {
      return InvalidScratch();
    }
    state_ = std::move(parsed);
    loaded_as_pattern_book_ = true;
    return absl::OkStatus();
  }

  if (!root.contains("version") || !IsInteger(root["version"], 1, 3))
    return InvalidScratch();
  ScratchWorkspaceState parsed;
  if (root["version"].get<int>() == 1) {
    const auto page = ParsePage(root, true);
    if (!page.ok())
      return page.status();
    parsed.pages = {*page};
  } else {
    if (!root.contains("pages") || !root["pages"].is_array() ||
        root["pages"].empty() || root["pages"].size() > kMaxPages ||
        !root.contains("selected_id") || !IsId(root["selected_id"]) ||
        !root.contains("next_id") || !IsId(root["next_id"]))
      return InvalidScratch();
    parsed.pages.clear();
    std::set<uint64_t> ids;
    for (const auto& entry : root["pages"]) {
      const auto page = ParsePage(entry, false);
      if (!page.ok())
        return page.status();
      if (!ids.insert(page->id).second)
        return InvalidScratch();
      parsed.pages.push_back(*page);
    }
    parsed.selected_id = root["selected_id"].get<uint64_t>();
    parsed.next_id = root["next_id"].get<uint64_t>();
    if (!ids.count(parsed.selected_id) || parsed.next_id <= *ids.rbegin())
      return InvalidScratch();

    if (root.contains("tile_labels")) {
      if (!root["tile_labels"].is_array() ||
          root["tile_labels"].size() > kMaxTileLabels) {
        return InvalidScratch();
      }
      for (const auto& item : root["tile_labels"]) {
        auto label = ParseTileLabelJson(item);
        if (!label.ok()) {
          return label.status();
        }
        parsed.tile_labels[label->tile_id] = std::move(*label);
      }
    }
  }
  state_ = std::move(parsed);
  loaded_as_pattern_book_ = false;
  return absl::OkStatus();
}

std::string ScratchWorkspace::Serialize() const {
  Json root = {{"version", 2},
               {"selected_id", state_.selected_id},
               {"next_id", state_.next_id},
               {"pages", Json::array()}};
  for (const auto& page : state_.pages) {
    Json entry = {{"id", page.id},         {"name", page.name},
                  {"width", page.width},   {"height", page.height},
                  {"in_use", page.in_use}, {"source_map", page.source_map},
                  {"tiles", Json::array()}};
    if (!page.category.empty()) {
      entry["category"] = page.category;
    }
    if (!page.biome_id.empty()) {
      entry["biome_id"] = page.biome_id;
    }
    if (page.lock_preview_map) {
      entry["lock_preview_map"] = true;
    }
    if (page.palette_override.has_value()) {
      entry["palette_override"] = *page.palette_override;
    }
    if (!page.gfx_slot_overrides.empty()) {
      Json slots = Json::object();
      for (const auto& [slot, sheet] : page.gfx_slot_overrides) {
        slots[std::to_string(slot)] = absl::StrFormat("0x%02X", sheet);
      }
      entry["gfx_slot_overrides"] = std::move(slots);
    }
    // Preserve hidden cells when a page is temporarily shrunk.
    for (int y = 0; y < 32; ++y) {
      Json row = Json::array();
      for (int x = 0; x < 32; ++x)
        row.push_back(page.tile_data[x][y]);
      entry["tiles"].push_back(std::move(row));
    }
    if (!page.tags.empty()) {
      entry["tags"] = page.tags;
    }
    if (!page.notes.empty()) {
      entry["notes"] = page.notes;
    }
    if (!page.patterns.empty()) {
      entry["next_pattern_id"] = page.next_pattern_id;
      Json pat_arr = Json::array();
      for (const auto& p : page.patterns) {
        Json po = {{"id", p.id}, {"name", p.name},   {"x", p.x},
                   {"y", p.y},   {"width", p.width}, {"height", p.height}};
        if (!p.role.empty()) {
          po["role"] = p.role;
        }
        if (!p.tags.empty()) {
          po["tags"] = p.tags;
        }
        if (!p.notes.empty()) {
          po["notes"] = p.notes;
        }
        pat_arr.push_back(std::move(po));
      }
      entry["patterns"] = std::move(pat_arr);
    }
    root["pages"].push_back(std::move(entry));
  }
  if (!state_.tile_labels.empty()) {
    Json labels = Json::array();
    for (const auto& [tid, label] : state_.tile_labels) {
      Json lo = {{"tile_id", tid}, {"name", label.name}};
      if (!label.category.empty()) {
        lo["category"] = label.category;
      }
      if (!label.tags.empty()) {
        lo["tags"] = label.tags;
      }
      if (!label.notes.empty()) {
        lo["notes"] = label.notes;
      }
      if (label.source_map >= 0) {
        lo["source_map"] = label.source_map;
      }
      labels.push_back(std::move(lo));
    }
    root["tile_labels"] = std::move(labels);
  }
  return root.dump(2) + '\n';
}

absl::Status ScratchWorkspace::Load(const std::filesystem::path& path) {
  file_loaded_ = false;
  loaded_as_pattern_book_ = IsJsonExtension(path);
  const auto contents = ReadContents(path);
  if (!contents.ok())
    return contents.status();
  if (*contents) {
    const auto status = Parse(**contents);
    if (!status.ok())
      return status;
  } else {
    state_ = ScratchWorkspaceState{};
  }
  saved_contents_ = *contents;
  file_loaded_ = true;
  return absl::OkStatus();
}

absl::Status ScratchWorkspace::Save(const std::filesystem::path& path) {
  if (!file_loaded_)
    return absl::FailedPreconditionError(
        "Scratch workspace was not loaded safely; preserve and repair its "
        "file");
  std::error_code dir_ec;
  if (!path.parent_path().empty()) {
    std::filesystem::create_directories(path.parent_path(), dir_ec);
    if (dir_ec) {
      return absl::InternalError(absl::StrCat(
          "Cannot create scratch workspace directory: ", dir_ec.message()));
    }
  }
#ifndef __EMSCRIPTEN__
  auto lock = core::AcquireSourceArtifactPublicationLock(
      {std::filesystem::absolute(path)});
  if (!lock.ok())
    return lock.status();
#endif
  const auto contents = ReadContents(path);
  if (!contents.ok())
    return contents.status();
  if (*contents != saved_contents_)
    return absl::AbortedError(
        "Scratch workspace changed in another session; unsaved pages retained");
  const bool save_as_book = loaded_as_pattern_book_ || IsJsonExtension(path);
  const std::string serialized =
      save_as_book ? ExportPatternBookJson() : Serialize();
  if (serialized.size() > kMaxScratchFileBytes)
    return absl::ResourceExhaustedError(
        "Scratch workspace exceeds the 4 MiB reopen limit");
#ifndef __EMSCRIPTEN__
  const auto status = project::WriteProjectFileAtomically(
      path.string(), serialized, contents->has_value());
#else
  std::ofstream output(path, std::ios::binary | std::ios::trunc);
  output << serialized;
  output.flush();
  const auto status =
      output.good() ? absl::OkStatus()
                    : absl::InternalError("Cannot save scratch workspace");
#endif
  if (!status.ok())
    return status;
  saved_contents_ = serialized;
  loaded_as_pattern_book_ = save_as_book;
  return absl::OkStatus();
}

std::string ScratchWorkspace::ExportPatternBookJson() const {
  OrderedJson root;
  root["schema"] = kPatternBookSchemaV2;
  if (!state_.pages.empty()) {
    const auto& selected = current();
    root["selected_set"] = selected.name;
    // Keep the existing v2 key for readers that only understand names.
    if (FindPageByName(selected.name) != &selected) {
      root["selected_set_index"] =
          static_cast<size_t>(&selected - state_.pages.data());
    }
  }

  // 1. Canonical v2 "sets" array with full preview context, transparent cells,
  // and nested pattern annotations.
  OrderedJson sets_arr = OrderedJson::array();
  for (const auto& page : state_.pages) {
    OrderedJson so;
    so["name"] = page.name;
    if (!page.category.empty()) {
      so["category"] = page.category;
    }
    if (!page.biome_id.empty()) {
      so["biome_id"] = page.biome_id;
    }
    if (page.source_map >= 0) {
      so["preview_map"] = absl::StrFormat("0x%02X", page.source_map);
    } else {
      so["preview_map"] = nullptr;
    }
    so["lock_preview_map"] = page.lock_preview_map;
    if (page.palette_override.has_value()) {
      so["palette_override"] =
          absl::StrFormat("0x%02X", *page.palette_override);
    } else {
      so["palette_override"] = nullptr;
    }
    OrderedJson slots_obj = OrderedJson::object();
    for (const auto& [slot, sheet] : page.gfx_slot_overrides) {
      slots_obj[std::to_string(slot)] = absl::StrFormat("0x%02X", sheet);
    }
    so["gfx_slot_overrides"] = std::move(slots_obj);
    so["width"] = page.width;
    so["height"] = page.height;
    so["in_use"] = page.in_use;
    if (!page.tags.empty()) {
      so["tags"] = page.tags;
    }
    if (!page.notes.empty()) {
      so["notes"] = page.notes;
    }

    // Width and height describe the visible brush. The v2 loader retains
    // additional cells up to 32x32 and honors both explicit dimensions.
    // Preserve hidden opaque tiles (including #0) across JSON Save/Load.
    int stored_width = page.width;
    int stored_height = page.height;
    if (page.in_use) {
      for (int x = 0; x < 32; ++x) {
        for (int y = 0; y < 32; ++y) {
          if (!TileBrush::IsTransparent(page.tile_data[x][y])) {
            stored_width = std::max(stored_width, x + 1);
            stored_height = std::max(stored_height, y + 1);
          }
        }
      }
    }
    OrderedJson tiles_hex = OrderedJson::array();
    for (int y = 0; y < stored_height; ++y) {
      OrderedJson row_hex = OrderedJson::array();
      for (int x = 0; x < stored_width; ++x) {
        const int cell =
            page.in_use ? page.tile_data[x][y] : TileBrush::kTransparentTile;
        row_hex.push_back(FormatTileCellHex(cell));
      }
      tiles_hex.push_back(std::move(row_hex));
    }
    so["tiles_hex"] = std::move(tiles_hex);

    OrderedJson set_patterns = OrderedJson::array();
    for (const auto& pat : page.patterns) {
      OrderedJson po;
      po["name"] = pat.name;
      if (!pat.role.empty()) {
        po["role"] = pat.role;
      }
      po["rect"] = OrderedJson{{"x", pat.x},
                               {"y", pat.y},
                               {"width", pat.width},
                               {"height", pat.height}};
      if (!pat.tags.empty()) {
        po["tags"] = pat.tags;
      }
      if (!pat.notes.empty()) {
        po["notes"] = pat.notes;
      }
      set_patterns.push_back(std::move(po));
    }
    so["patterns"] = std::move(set_patterns);
    sets_arr.push_back(std::move(so));
  }
  root["sets"] = std::move(sets_arr);

  // 2. Canonical labeled Tile16 dictionary.
  OrderedJson tile_labels_obj = OrderedJson::object();
  for (const auto& [tid, label] : state_.tile_labels) {
    const std::string hex = absl::StrFormat("0x%03X", tid);
    OrderedJson item;
    item["id"] = tid;
    item["hex"] = hex;
    item["name"] = label.name;
    if (!label.category.empty()) {
      item["category"] = label.category;
    }
    if (!label.tags.empty()) {
      item["tags"] = label.tags;
    }
    if (!label.notes.empty()) {
      item["notes"] = label.notes;
    }
    if (label.source_map >= 0) {
      item["source_map"] = absl::StrFormat("0x%02X", label.source_map);
    }
    tile_labels_obj[hex] = std::move(item);
  }
  root["tile16_labels"] = std::move(tile_labels_obj);

  // 3. Flattened agent-friendly pattern summaries with resolved tile legends.
  OrderedJson patterns_arr = OrderedJson::array();
  for (const auto& page : state_.pages) {
    for (const auto& pat : page.patterns) {
      const TileBrush brush = page.PatternAsBrush(pat);
      OrderedJson po;
      po["name"] = pat.name;
      if (!pat.role.empty()) {
        po["role"] = pat.role;
      }
      po["page"] = page.name;
      if (page.source_map >= 0) {
        po["source_map"] = absl::StrFormat("0x%02X", page.source_map);
      }
      po["rect"] = OrderedJson{{"x", pat.x},
                               {"y", pat.y},
                               {"width", pat.width},
                               {"height", pat.height}};
      if (!pat.tags.empty()) {
        po["tags"] = pat.tags;
      }
      if (!pat.notes.empty()) {
        po["notes"] = pat.notes;
      }
      OrderedJson tiles_hex = OrderedJson::array();
      OrderedJson tiles_int = OrderedJson::array();
      std::set<int> unique_tids;
      for (int y = 0; y < brush.height; ++y) {
        OrderedJson row_hex = OrderedJson::array();
        OrderedJson row_int = OrderedJson::array();
        for (int x = 0; x < brush.width; ++x) {
          const int tid = brush.at(x, y);
          if (!TileBrush::IsTransparent(tid)) {
            unique_tids.insert(tid);
          }
          row_hex.push_back(FormatTileCellHex(tid));
          row_int.push_back(tid);
        }
        tiles_hex.push_back(std::move(row_hex));
        tiles_int.push_back(std::move(row_int));
      }
      po["tiles_hex"] = std::move(tiles_hex);
      po["tiles"] = std::move(tiles_int);

      OrderedJson legend = OrderedJson::object();
      for (int tid : unique_tids) {
        const std::string hex = absl::StrFormat("0x%03X", tid);
        if (const auto* lbl = FindTileLabel(tid); lbl != nullptr) {
          legend[hex] = lbl->category.empty()
                            ? lbl->name
                            : absl::StrCat(lbl->name, " [", lbl->category, "]");
        } else {
          legend[hex] = "(unlabeled)";
        }
      }
      po["tile_legend"] = std::move(legend);
      patterns_arr.push_back(std::move(po));
    }
  }
  if (!patterns_arr.empty()) {
    root["patterns"] = std::move(patterns_arr);
  }

  return root.dump(2) + '\n';
}

absl::Status ScratchWorkspace::ExportPatternBook(
    const std::filesystem::path& path) const {
  if (path.empty()) {
    return absl::InvalidArgumentError("Pattern book export path is empty");
  }
  std::error_code ec;
  if (!path.parent_path().empty()) {
    std::filesystem::create_directories(path.parent_path(), ec);
    if (ec) {
      return absl::InternalError(
          absl::StrCat("Cannot create pattern book directory: ", ec.message()));
    }
  }
  const std::string payload = ExportPatternBookJson();
  if (payload.size() > kMaxScratchFileBytes)
    return absl::ResourceExhaustedError(
        "Pattern book exceeds the 4 MiB import limit");
#ifndef __EMSCRIPTEN__
  const bool existed = std::filesystem::exists(path, ec);
  return project::WriteProjectFileAtomically(path.string(), payload, existed);
#else
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  out << payload;
  out.flush();
  return out.good() ? absl::OkStatus()
                    : absl::InternalError("Cannot write pattern book");
#endif
}

absl::Status ScratchWorkspace::ImportPatternBookJson(
    absl::string_view contents) {
  if (contents.size() > kMaxScratchFileBytes) {
    return absl::DataLossError("Pattern book exceeds 4 MiB limit");
  }
  const auto root =
      Json::parse(contents.begin(), contents.end(), nullptr, false);
  if (!root.is_object()) {
    return absl::InvalidArgumentError("Invalid pattern book JSON");
  }
  ScratchWorkspaceState incoming;
  if (root.contains("schema")) {
    const auto status = ImportBook(root, incoming, &state_);
    if (!status.ok())
      return status;
  } else {
    ScratchWorkspace legacy;
    const auto status = legacy.Parse(contents);
    if (!status.ok())
      return absl::InvalidArgumentError(
          "Unsupported file. Choose ScratchPad.dat or a v1/v2 pattern book.");
    incoming = legacy.state();
    if (root["version"] == 1 && !root.contains("in_use"))
      incoming.pages.front().in_use = true;
  }
  ScratchWorkspaceState merged = state_;
  for (const auto& [id, label] : incoming.tile_labels) {
    const auto [it, added] = merged.tile_labels.emplace(id, label);
    if (!added && it->second != label)
      return absl::AlreadyExistsError(absl::StrFormat(
          "Tile $%03X already has the label '%s'. Nothing imported.", id,
          it->second.name));
  }
  if (merged.tile_labels.size() > kMaxTileLabels)
    return absl::ResourceExhaustedError("Too many Tile16 labels");
  std::set<std::string> names;
  for (auto& page : incoming.pages) {
    const auto conflict = [&] {
      return absl::AlreadyExistsError(
          absl::StrCat("Page '", page.name,
                       "' has different contents or a repeated name. Rename "
                       "one copy. Nothing imported."));
    };
    if (!names.insert(page.name).second)
      return conflict();
    ScratchPage* target = nullptr;
    for (auto& old : merged.pages) {
      if (old.name != page.name)
        continue;
      if (target)
        return conflict();
      target = &old;
    }
    if (!target) {
      if (merged.pages.size() >= kMaxPages ||
          merged.next_id >= std::numeric_limits<uint64_t>::max() - 1)
        return absl::ResourceExhaustedError("No room for another Scratch page");
      page.id = merged.next_id++;
      merged.pages.push_back(std::move(page));
      continue;
    }
    page.id = target->id;
    if (*target == ScratchPage{}) {
      *target = std::move(page);
      continue;
    }
    // An additive update may name existing shapes, never replace their tiles.
    auto annotations = std::move(page.patterns);
    page.patterns = target->patterns;
    page.next_pattern_id = target->next_pattern_id;
    if (page != *target)
      return conflict();
    for (auto& stamp : annotations) {
      const auto old = std::find_if(
          target->patterns.begin(), target->patterns.end(),
          [&](const auto& item) { return item.name == stamp.name; });
      if (old != target->patterns.end()) {
        stamp.id = old->id;
        if (*old != stamp)
          return absl::AlreadyExistsError(
              absl::StrCat(page.name, " / ", stamp.name,
                           " already exists. Nothing imported."));
        continue;
      }
      if (target->patterns.size() >= kMaxPatternsPerPage ||
          target->next_pattern_id >= std::numeric_limits<uint64_t>::max() - 1)
        return absl::ResourceExhaustedError("No room for another stamp");
      stamp.id = target->next_pattern_id++;
      target->patterns.push_back(std::move(stamp));
    }
  }
  ScratchWorkspace preview;
  preview.Restore(merged);
  if (preview.ExportPatternBookJson().size() > kMaxScratchFileBytes ||
      preview.Serialize().size() > kMaxScratchFileBytes)
    return absl::ResourceExhaustedError(
        "Import exceeds Scratch's 4 MiB reopen limit");
  state_ = std::move(merged);
  return absl::OkStatus();
}

std::vector<int> ScratchWorkspace::AllocationReferences() const {
  std::set<int> ids;
  // Resize changes the visible brush, but Serialize retains all 32x32 cells.
  for (const auto& page : state_.pages) {
    for (const auto& column : page.tile_data) {
      for (const int id : column) {
        if (id < 0 || (id == 0 && !page.in_use && page.patterns.empty()))
          continue;
        ids.insert(id);
      }
    }
  }
  for (const auto& entry : state_.tile_labels)
    ids.insert(entry.first);
  return std::vector<int>(ids.begin(), ids.end());
}

absl::StatusOr<std::vector<int>> ScratchWorkspace::ReadPatternBookReferences(
    const std::filesystem::path& path, bool allow_native_workspace) {
  const auto contents = ReadContents(path);
  if (!contents.ok())
    return contents.status();
  if (!*contents)
    return absl::NotFoundError("Missing Tile16 reference book");
  const Json root = Json::parse(**contents, nullptr, false);
  const auto invalid = absl::DataLossError(
      absl::StrCat("Cannot verify Tile16 references in ", path.string()));
  if (allow_native_workspace && root.is_object() && !root.contains("schema")) {
    ScratchWorkspace saved;
    const auto status = saved.Parse(**contents);
    if (!status.ok())
      return status;
    return saved.AllocationReferences();
  }
  if (!root.is_object() || !root.contains("schema") ||
      (root["schema"] != kPatternBookSchemaV1 &&
       root["schema"] != kPatternBookSchemaV2))
    return invalid;
  std::set<int> ids;
  // Import intentionally merges pages and skips unsupported cells. Preserve
  // all grids for allocation, including pattern-local and legacy layouts.
  const auto read_grids = [&](const auto& self, const Json& item,
                              int depth) -> bool {
    if (depth > 2 || !item.is_object())
      return false;
    for (const char* key : {"tiles_hex", "tiles"}) {
      if (!item.contains(key))
        continue;
      const auto& grid = item[key];
      if (!grid.is_array())
        return false;
      for (const auto& row : grid) {
        if (!row.is_array())
          return false;
        for (const auto& cell : row) {
          auto id = ParseFlexibleTileCell(cell);
          if (!id)
            return false;
          if (!TileBrush::IsTransparent(*id))
            ids.insert(*id);
        }
      }
    }
    for (const char* key : {"sets", "layouts", "patterns"}) {
      if (!item.contains(key))
        continue;
      if (!item[key].is_array())
        return false;
      for (const auto& entry : item[key])
        if (!self(self, entry, depth + 1))
          return false;
    }
    return true;
  };
  if (!read_grids(read_grids, root, 0))
    return invalid;
  if (root.contains("tile16_labels")) {
    if (!root["tile16_labels"].is_object())
      return invalid;
    for (const auto& [key, label] : root["tile16_labels"].items()) {
      if (!label.is_object())
        return invalid;
      auto id = ParseTileIdKey(key);
      if (label.contains("id")) {
        if (!IsInteger(label["id"], 0, 0xFFFF))
          return invalid;
        id = label["id"].get<int>();
      }
      if (!id)
        return invalid;
      ids.insert(*id);
    }
  }
  if (!root.contains("sets") && !root.contains("layouts") &&
      !root.contains("patterns") && !root.contains("tile16_labels"))
    return invalid;
  return std::vector<int>(ids.begin(), ids.end());
}

absl::Status ScratchWorkspace::ImportPatternBook(
    const std::filesystem::path& path) {
  const auto contents = ReadContents(path);
  if (!contents.ok()) {
    return contents.status();
  }
  if (!contents->has_value()) {
    return absl::NotFoundError(
        absl::StrCat("Pattern book not found: ", path.string()));
  }
  return ImportPatternBookJson(**contents);
}

}  // namespace yaze::zelda3
