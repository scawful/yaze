#include "app/editor/overworld/panels/live_proposals_panel.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iterator>
#include <map>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <system_error>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "absl/strings/match.h"
#include "absl/strings/str_format.h"
#include "app/editor/core/panel_registration.h"
#include "app/editor/overworld/live_proposal.h"
#include "app/editor/overworld/overworld_editor.h"
#include "app/editor/overworld/panels/overworld_panel_access.h"
#include "app/gfx/resource/arena.h"
#include "app/gfx/types/snes_palette_layout.h"
#include "app/gui/core/draw_sampling.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/theme_manager.h"
#include "app/gui/core/ui_helpers.h"
#include "core/features.h"
#include "core/overworld_graphics_preview.h"
#include "core/project.h"
#include "core/project_workspace.h"
#include "imgui/imgui.h"
#include "nlohmann/json.hpp"
#include "rom/native_overworld_storage.h"
#include "rom/rom.h"
#include "util/file_util.h"
#include "util/macro.h"
#include "util/rom_hash.h"
#include "zelda3/common.h"
#include "zelda3/game_data.h"
#include "zelda3/overworld/overworld.h"
#include "zelda3/overworld/overworld_map.h"
#include "zelda3/overworld/overworld_version_helper.h"
#include "zelda3/resource_labels.h"

namespace yaze::editor {
namespace {

namespace fs = std::filesystem;

constexpr uint32_t kBank45StartPc = 0x22F400;
constexpr uint32_t kBank45EndPc = 0x230000;
constexpr int kMaxMapDiffCount = 192;

const char* DecisionLabel(LiveProposalDecision decision) {
  switch (decision) {
    case LiveProposalDecision::kAccepted:
      return "accepted";
    case LiveProposalDecision::kRejected:
      return "rejected";
    case LiveProposalDecision::kPending:
      break;
  }
  return "pending";
}

std::string CanonicalKey(const fs::path& p) {
  if (p.empty()) {
    return {};
  }
  std::error_code ec;
  fs::path canon = fs::weakly_canonical(p, ec);
  if (ec) {
    return p.lexically_normal().string();
  }
  return canon.string();
}

bool HasExtensionInsensitive(const fs::path& p,
                             std::initializer_list<const char*> exts) {
  const std::string ext = p.extension().string();
  for (const char* candidate : exts) {
    if (absl::EqualsIgnoreCase(ext, candidate)) {
      return true;
    }
  }
  return false;
}

std::string FormatShortCandidateLabel(const fs::path& file_path) {
  const fs::path parent = file_path.parent_path();
  const fs::path grand = parent.parent_path();
  if (!grand.empty() &&
      absl::EndsWithIgnoreCase(parent.filename().string(), ".yazeproj")) {
    return absl::StrFormat("%s/%s", grand.filename().string(),
                           file_path.filename().string());
  }
  if (!parent.empty()) {
    return absl::StrFormat("%s/%s", parent.filename().string(),
                           file_path.filename().string());
  }
  return file_path.filename().string();
}

std::string FormatFileTimeHint(const fs::path& p) {
  std::error_code ec;
  const auto ftime = fs::last_write_time(p, ec);
  if (ec) {
    return {};
  }
  const auto sys_now = std::chrono::system_clock::now();
  const auto file_now = fs::file_time_type::clock::now();
  const auto sys_time =
      std::chrono::time_point_cast<std::chrono::system_clock::duration>(
          ftime - file_now + sys_now);
  const std::time_t tt = std::chrono::system_clock::to_time_t(sys_time);
  std::tm local_tm{};
#if defined(_WIN32)
  localtime_s(&local_tm, &tt);
#else
  localtime_r(&tt, &local_tm);
#endif
  char buf[32] = {};
  std::strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M", &local_tm);
  return std::string(buf);
}

absl::StatusOr<std::string> ReadTextFile(const fs::path& path) {
  std::ifstream in(path, std::ios::binary);
  if (!in.is_open()) {
    return absl::NotFoundError("Unable to open file: " + path.string());
  }
  std::ostringstream ss;
  ss << in.rdbuf();
  if (in.bad()) {
    return absl::InternalError("Failed reading file: " + path.string());
  }
  return ss.str();
}

absl::StatusOr<std::vector<uint8_t>> ReadBinaryFile(const fs::path& path) {
  std::ifstream in(path, std::ios::binary);
  if (!in.is_open()) {
    return absl::NotFoundError("Unable to open binary file: " + path.string());
  }
  std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(in)),
                             std::istreambuf_iterator<char>());
  if (in.bad()) {
    return absl::InternalError("Failed reading binary file: " + path.string());
  }
  return bytes;
}

absl::Status WriteBinaryFileAtomically(const fs::path& target,
                                       const std::vector<uint8_t>& bytes) {
  std::error_code ec;
  if (!target.parent_path().empty()) {
    fs::create_directories(target.parent_path(), ec);
    if (ec) {
      return absl::InternalError("Failed to create directory '" +
                                 target.parent_path().string() +
                                 "': " + ec.message());
    }
  }
  const auto stamp =
      std::chrono::steady_clock::now().time_since_epoch().count();
  const fs::path temp =
      target.parent_path() / absl::StrFormat(".%s.tmp.%lld",
                                             target.filename().string(),
                                             static_cast<long long>(stamp));
  {
    std::ofstream out(temp, std::ios::binary | std::ios::trunc);
    if (!out.is_open()) {
      return absl::PermissionDeniedError("Unable to stage file write: " +
                                         temp.string());
    }
    if (!bytes.empty()) {
      out.write(reinterpret_cast<const char*>(bytes.data()),
                static_cast<std::streamsize>(bytes.size()));
    }
    out.flush();
    if (!out.good()) {
      out.close();
      fs::remove(temp, ec);
      return absl::InternalError("Failed writing staged file: " +
                                 temp.string());
    }
  }
  fs::rename(temp, target, ec);
  if (ec) {
    fs::remove(temp, ec);
    return absl::InternalError("Failed moving staged file into '" +
                               target.string() + "': " + ec.message());
  }
  return absl::OkStatus();
}

bool IsSafeRelativeAssetPath(const std::string& rel_str) {
  if (rel_str.empty()) {
    return false;
  }
  const fs::path rel(rel_str);
  if (rel.is_absolute()) {
    return false;
  }
  const fs::path norm = rel.lexically_normal();
  if (norm.empty() || norm == ".") {
    return false;
  }
  for (const auto& part : norm) {
    if (part == "..") {
      return false;
    }
  }
  return true;
}

// RAII guard restoring global Overworld/GameData save feature flags after an
// off-UI staging save transaction.
struct ScopedImportSaveFlags {
  core::FeatureFlags::Flags saved;
  ScopedImportSaveFlags() : saved(core::FeatureFlags::get()) {
    auto& flags = core::FeatureFlags::get();
    flags.overworld.kSaveOverworldMaps = true;
    flags.overworld.kSaveOverworldEntrances = false;
    flags.overworld.kSaveOverworldExits = false;
    flags.overworld.kSaveOverworldItems = false;
    flags.overworld.kSaveOverworldProperties = false;
    flags.overworld.kSaveOverworldSprites = false;
    flags.kSaveGfxGroups = false;
    flags.kSaveAllPalettes = false;
    flags.dungeon.kSavePalettes = false;
  }
  ~ScopedImportSaveFlags() { core::FeatureFlags::get() = saved; }
};

zelda3::OverworldLayoutOptions MakeOverworldLayoutOptions(
    const core::RomAddressOverrides* overrides) {
  zelda3::OverworldLayoutOptions opts =
      zelda3::OverworldLayoutOptions::Defaults();
  if (overrides != nullptr) {
    opts.address_overrides = *overrides;
  }
  return opts;
}

std::string MapDisplayName(int map_id) {
  std::string label = zelda3::GetOverworldMapLabel(map_id);
  if (label.empty()) {
    return absl::StrFormat("Area 0x%02X", map_id);
  }
  return label;
}

absl::StatusOr<fs::path> ResolveProjectDescriptorPath(const fs::path& input) {
  std::error_code ec;
  if (!fs::exists(input, ec) || ec) {
    return absl::NotFoundError("Source path not found: " + input.string());
  }
  if (fs::is_directory(input, ec)) {
    std::vector<fs::path> yaze_files;
    for (const auto& entry : fs::directory_iterator(input, ec)) {
      if (ec || !entry.is_regular_file(ec)) {
        continue;
      }
      if (HasExtensionInsensitive(entry.path(), {".yaze"})) {
        yaze_files.push_back(entry.path());
      }
    }
    if (yaze_files.empty()) {
      return absl::NotFoundError("No .yaze project file inside bundle: " +
                                 input.string());
    }
    std::sort(yaze_files.begin(), yaze_files.end());
    const std::string bundle_stem = input.stem().string();
    for (const auto& cand : yaze_files) {
      if (cand.stem() == bundle_stem) {
        return cand;
      }
    }
    return yaze_files.front();
  }
  return input;
}

std::string ResolveLivePreviewPath(const project::YazeProject* live_project) {
  if (live_project == nullptr) {
    return {};
  }
  if (!live_project->overworld_graphics_preview.empty()) {
    return live_project->GetAbsolutePath(
        live_project->overworld_graphics_preview);
  }
  if (!live_project->filepath.empty()) {
    const fs::path candidate = fs::path(live_project->filepath).parent_path() /
                               "assets" / "graphics-preview" /
                               "preview-v1.json";
    std::error_code ec;
    if (fs::exists(candidate, ec) && !ec) {
      return candidate.string();
    }
  }
  return {};
}

// Lookup of per-map page_tile16 overrides for fast map diff comparison.
using PageTileMap =
    std::unordered_map<int, std::unordered_map<uint16_t, gfx::Tile16>>;

gfx::Tile16 Tile16FromWords(const std::array<uint16_t, 4>& words) {
  return gfx::Tile16(
      gfx::WordToTileInfo(words[0]), gfx::WordToTileInfo(words[1]),
      gfx::WordToTileInfo(words[2]), gfx::WordToTileInfo(words[3]));
}

PageTileMap BuildPageTileLookup(
    const std::vector<rom::NativePageTile16Definition>& rows) {
  PageTileMap map;
  for (const auto& row : rows) {
    map[row.map_id][row.tile_id] = Tile16FromWords(row.words);
  }
  return map;
}

std::vector<std::pair<uint16_t, gfx::Tile16>> SortedPageRowsForMap(
    const PageTileMap& lookup, int map_id) {
  std::vector<std::pair<uint16_t, gfx::Tile16>> out;
  auto it = lookup.find(map_id);
  if (it == lookup.end()) {
    return out;
  }
  out.assign(it->second.begin(), it->second.end());
  std::sort(out.begin(), out.end(),
            [](const auto& a, const auto& b) { return a.first < b.first; });
  return out;
}

gfx::Tile16 ResolveEffectiveTile16(const zelda3::Overworld& ow,
                                   const PageTileMap& lookup, int map_id,
                                   uint16_t tile_id) {
  if (auto map_it = lookup.find(map_id); map_it != lookup.end()) {
    if (auto tile_it = map_it->second.find(tile_id);
        tile_it != map_it->second.end()) {
      return tile_it->second;
    }
  }
  const auto& base = ow.tiles16_for_map_base(map_id);
  if (tile_id < base.size()) {
    return base[tile_id];
  }
  return gfx::Tile16{};
}

std::optional<uint8_t> ReadMapPaletteAssignment(
    const Rom& rom, const rom::LyraLayoutInspection& layout, int map_id) {
  if (map_id < 0) {
    return std::nullopt;
  }
  if (rom::IsNativeSpecialOverworldLayout(layout)) {
    const auto it = std::find_if(layout.entries.begin(), layout.entries.end(),
                                 [](const auto& e) { return e.id == 31; });
    if (it == layout.entries.end() || map_id >= static_cast<int>(it->count) ||
        it->stride != 1) {
      return std::nullopt;
    }
    const size_t pc = it->pc_address + static_cast<size_t>(map_id);
    if (pc >= rom.size()) {
      return std::nullopt;
    }
    return rom.vector()[pc];
  }
  if (map_id >= zelda3::kNumOverworldMaps) {
    return std::nullopt;
  }
  const auto version = zelda3::OverworldVersionHelper::GetVersion(rom);
  const size_t base =
      (version >= zelda3::OverworldVersion::kZSCustomV2)
          ? static_cast<size_t>(zelda3::kOverworldPalettesScreenToSetNew)
          : static_cast<size_t>(zelda3::kOverworldMapPaletteIds);
  const size_t pc = base + static_cast<size_t>(map_id);
  if (pc >= rom.size()) {
    return std::nullopt;
  }
  return rom.vector()[pc];
}

int PaletteAssignmentCapacity(const rom::LyraLayoutInspection& layout) {
  if (rom::IsNativeSpecialOverworldLayout(layout)) {
    const auto it = std::find_if(layout.entries.begin(), layout.entries.end(),
                                 [](const auto& e) { return e.id == 31; });
    if (it != layout.entries.end() && it->stride == 1) {
      return std::min<int>(it->count, kMaxMapDiffCount);
    }
    return 0;
  }
  return zelda3::kNumOverworldMaps;
}

std::string BytesToHexPreview(const std::vector<uint8_t>& bytes,
                              size_t max_bytes = 8) {
  std::string out;
  const size_t limit = std::min(bytes.size(), max_bytes);
  for (size_t i = 0; i < limit; ++i) {
    if (i > 0) {
      out += ' ';
    }
    absl::StrAppendFormat(&out, "%02X", bytes[i]);
  }
  if (bytes.size() > max_bytes) {
    out += " ...";
  }
  return out;
}

std::optional<gfx::palette_group_internal::OverworldPaletteLayout>
BuildPaletteLayoutSafe(const core::RomAddressOverrides* overrides,
                       size_t rom_size) {
  if (overrides != nullptr) {
    auto layout_or =
        gfx::palette_group_internal::OverworldPaletteLayout::FromOverrides(
            *overrides, rom_size);
    if (layout_or.ok()) {
      return *layout_or;
    }
  }
  return gfx::palette_group_internal::OverworldPaletteLayout::Legacy();
}

void AppendBank45PaletteDiffs(
    const Rom& live_rom, const Rom& handoff_rom,
    const core::RomAddressOverrides* live_overrides,
    const core::RomAddressOverrides* handoff_overrides,
    std::vector<region_diff::ChangedPaletteEntry>& out) {
  const size_t min_size = std::min(live_rom.size(), handoff_rom.size());
  if (min_size <= kBank45StartPc) {
    return;
  }
  const size_t scan_end = std::min<size_t>(min_size, kBank45EndPc);
  std::array<bool, kBank45EndPc - kBank45StartPc> covered{};

  const auto& live_bytes = live_rom.vector();
  const auto& src_bytes = handoff_rom.vector();

  auto check_layout_records =
      [&](const gfx::palette_group_internal::OverworldPaletteLayout& layout) {
        using Kind = gfx::palette_group_internal::OverworldPaletteKind;
        struct RecordGroupSpec {
          Kind kind;
          region_diff::PaletteChangeKind change_kind;
          int first_ext_selector;
          const char* name;
        };
        const std::array<RecordGroupSpec, 3> specs = {{
            {Kind::kMain, region_diff::PaletteChangeKind::kBank45Main,
             gfx::OverworldMainPalettesMax, "Bank $45 Main Pal"},
            {Kind::kAuxiliary, region_diff::PaletteChangeKind::kBank45Aux,
             gfx::OverworldAuxPalettesMax, "Bank $45 Aux Pal"},
            {Kind::kAnimated, region_diff::PaletteChangeKind::kBank45Anim,
             gfx::OverworldAnimatedPalettesMax, "Bank $45 Anim Pal"},
        }};
        for (const auto& spec : specs) {
          if (!layout.has_extension(spec.kind)) {
            continue;
          }
          const int count = layout.RecordCount(spec.kind);
          for (int sel = spec.first_ext_selector; sel < count; ++sel) {
            auto rec = layout.Resolve(spec.kind, sel, min_size);
            if (!rec.ok()) {
              continue;
            }
            const uint32_t pc = rec->pc_address();
            const size_t len = rec->byte_size();
            if (pc < kBank45StartPc || pc + len > scan_end) {
              continue;
            }
            bool any_uncovered = false;
            for (size_t off = 0; off < len; ++off) {
              if (!covered[pc - kBank45StartPc + off]) {
                any_uncovered = true;
                break;
              }
            }
            if (!any_uncovered) {
              continue;
            }
            for (size_t off = 0; off < len; ++off) {
              covered[pc - kBank45StartPc + off] = true;
            }
            if (!std::equal(live_bytes.begin() + pc,
                            live_bytes.begin() + pc + len,
                            src_bytes.begin() + pc)) {
              region_diff::ChangedPaletteEntry entry;
              entry.kind = spec.change_kind;
              entry.id = sel;
              entry.label = absl::StrFormat("%s 0x%02X", spec.name, sel);
              entry.live_pc_address = pc;
              entry.source_pc_address = pc;
              entry.live_bytes.assign(live_bytes.begin() + pc,
                                      live_bytes.begin() + pc + len);
              entry.handoff_bytes.assign(src_bytes.begin() + pc,
                                         src_bytes.begin() + pc + len);
              entry.detail =
                  absl::StrFormat("0x%06X (%zu B): %s -> %s", pc, len,
                                  BytesToHexPreview(entry.live_bytes, 6),
                                  BytesToHexPreview(entry.handoff_bytes, 6));
              out.push_back(std::move(entry));
            }
          }
        }
        if (layout.has_palette_set_extension()) {
          constexpr uint32_t kLegacyPalSetPc = 0x75504;
          const int total_sets = layout.PaletteSetCount();
          for (int sel = gfx::palette_group_internal::OverworldPaletteLayout::
                   kLegacyPaletteSetCount;
               sel < total_sets; ++sel) {
            auto pc_or =
                layout.ResolvePaletteSetAddress(sel, kLegacyPalSetPc, min_size);
            if (!pc_or.ok()) {
              continue;
            }
            const uint32_t pc = *pc_or;
            constexpr size_t len = 4;
            if (pc < kBank45StartPc || pc + len > scan_end) {
              continue;
            }
            bool any_uncovered = false;
            for (size_t off = 0; off < len; ++off) {
              if (!covered[pc - kBank45StartPc + off]) {
                any_uncovered = true;
                break;
              }
            }
            if (!any_uncovered) {
              continue;
            }
            for (size_t off = 0; off < len; ++off) {
              covered[pc - kBank45StartPc + off] = true;
            }
            if (!std::equal(live_bytes.begin() + pc,
                            live_bytes.begin() + pc + len,
                            src_bytes.begin() + pc)) {
              region_diff::ChangedPaletteEntry entry;
              entry.kind = region_diff::PaletteChangeKind::kBank45PalSet;
              entry.id = sel;
              entry.label = absl::StrFormat("Bank $45 PalSet 0x%02X", sel);
              entry.live_pc_address = pc;
              entry.source_pc_address = pc;
              entry.live_bytes.assign(live_bytes.begin() + pc,
                                      live_bytes.begin() + pc + len);
              entry.handoff_bytes.assign(src_bytes.begin() + pc,
                                         src_bytes.begin() + pc + len);
              entry.detail =
                  absl::StrFormat("0x%06X: %s -> %s", pc,
                                  BytesToHexPreview(entry.live_bytes, 4),
                                  BytesToHexPreview(entry.handoff_bytes, 4));
              out.push_back(std::move(entry));
            }
          }
        }
      };

  if (auto handoff_layout =
          BuildPaletteLayoutSafe(handoff_overrides, handoff_rom.size())) {
    if (handoff_layout->has_any_extension()) {
      check_layout_records(*handoff_layout);
    }
  }
  if (auto live_layout =
          BuildPaletteLayoutSafe(live_overrides, live_rom.size())) {
    if (live_layout->has_any_extension()) {
      check_layout_records(*live_layout);
    }
  }

  // Catch any remaining Bank $45 differences (for raw .sfc diffs or custom tables
  // outside declared [rom_addresses] overrides), grouped cleanly into spans.
  size_t pc = kBank45StartPc;
  while (pc < scan_end) {
    const size_t rel = pc - kBank45StartPc;
    if (covered[rel] || live_bytes[pc] == src_bytes[pc]) {
      ++pc;
      continue;
    }
    const size_t run_start = pc;
    constexpr size_t kMaxSpanBytes = 64;
    while (pc < scan_end && (pc - run_start) < kMaxSpanBytes &&
           !covered[pc - kBank45StartPc] && live_bytes[pc] != src_bytes[pc]) {
      ++pc;
    }
    const size_t len = pc - run_start;
    region_diff::ChangedPaletteEntry entry;
    entry.kind = region_diff::PaletteChangeKind::kBank45Raw;
    entry.id = static_cast<int>(run_start);
    entry.label = absl::StrFormat("Bank $45 Table @ 0x%06X", run_start);
    entry.live_pc_address = static_cast<uint32_t>(run_start);
    entry.source_pc_address = static_cast<uint32_t>(run_start);
    entry.live_bytes.assign(live_bytes.begin() + run_start,
                            live_bytes.begin() + run_start + len);
    entry.handoff_bytes.assign(src_bytes.begin() + run_start,
                               src_bytes.begin() + run_start + len);
    entry.detail = absl::StrFormat("%zu B: %s -> %s", len,
                                   BytesToHexPreview(entry.live_bytes, 6),
                                   BytesToHexPreview(entry.handoff_bytes, 6));
    out.push_back(std::move(entry));
  }
}

using PreviewAreaIndex = std::map<int, nlohmann::json>;

absl::StatusOr<std::pair<nlohmann::json, PreviewAreaIndex>> LoadPreviewAreaMap(
    const std::string& path) {
  ASSIGN_OR_RETURN(const std::string text, ReadTextFile(path));
  try {
    nlohmann::json doc = nlohmann::json::parse(text);
    if (!doc.is_object() || !doc.contains("areas") ||
        !doc["areas"].is_array()) {
      return absl::InvalidArgumentError(
          "preview-v1.json missing 'areas' array: " + path);
    }
    PreviewAreaIndex by_map;
    for (const auto& area : doc["areas"]) {
      if (!area.is_object() || !area.contains("parent_map") ||
          !area["parent_map"].is_number_integer()) {
        return absl::InvalidArgumentError(
            "preview-v1.json area missing integer 'parent_map': " + path);
      }
      const int parent_map = area["parent_map"].get<int>();
      by_map[parent_map] = area;
    }
    return std::make_pair(std::move(doc), std::move(by_map));
  } catch (const nlohmann::json::exception& e) {
    return absl::InvalidArgumentError(
        absl::StrFormat("Invalid preview JSON '%s': %s", path, e.what()));
  }
}

void CollectAreaAssetPaths(const nlohmann::json& area,
                           std::vector<std::string>& out_paths,
                           std::string& out_metadata) {
  if (area.contains("transfers") && area["transfers"].is_array()) {
    for (const auto& transfer : area["transfers"]) {
      if (transfer.is_object() && transfer.contains("path") &&
          transfer["path"].is_string()) {
        out_paths.push_back(transfer["path"].get<std::string>());
      }
    }
  }
  if (area.contains("metadata_path") && area["metadata_path"].is_string()) {
    out_metadata = area["metadata_path"].get<std::string>();
  }
}

bool PreviewAssetsDifferOnDisk(const fs::path& live_root,
                               const fs::path& src_root,
                               const nlohmann::json& area) {
  std::vector<std::string> rel_paths;
  std::string meta_path;
  CollectAreaAssetPaths(area, rel_paths, meta_path);
  if (!meta_path.empty()) {
    rel_paths.push_back(meta_path);
  }
  for (const auto& rel : rel_paths) {
    if (!IsSafeRelativeAssetPath(rel)) {
      return true;
    }
    const fs::path live_file = (live_root / rel).lexically_normal();
    const fs::path src_file = (src_root / rel).lexically_normal();
    const std::string live_sha = util::ComputeFileSha1Hex(live_file.string());
    const std::string src_sha = util::ComputeFileSha1Hex(src_file.string());
    if (src_sha.empty() || live_sha != src_sha) {
      return true;
    }
  }
  return false;
}

absl::StatusOr<std::vector<uint8_t>> RenderOverworldMapRgba(
    const std::vector<uint8_t>& rom_bytes,
    const core::RomAddressOverrides* overrides, bool experimental_page_tile16,
    const std::string& preview_path, int map_id) {
  Rom temp_rom;
  Rom::LoadOptions rom_opts;
  rom_opts.strip_header = false;
  rom_opts.load_resource_labels = false;
  RETURN_IF_ERROR(temp_rom.LoadFromData(rom_bytes, rom_opts));
  if (experimental_page_tile16) {
    temp_rom.EnableExperimentalPageTile16();
  }

  auto game_data = std::make_unique<zelda3::GameData>(&temp_rom);
  zelda3::LoadOptions gd_opts;
  gd_opts.expand_rom = false;
  gd_opts.populate_metadata = false;
  if (overrides != nullptr) {
    auto pal_layout =
        gfx::palette_group_internal::OverworldPaletteLayout::FromOverrides(
            *overrides, temp_rom.size());
    if (pal_layout.ok()) {
      gd_opts.overworld_palette_layout = *pal_layout;
    }
  }
  RETURN_IF_ERROR(zelda3::LoadGameData(temp_rom, *game_data, gd_opts));

  zelda3::Overworld ow(&temp_rom, game_data.get());
  if (!preview_path.empty()) {
    std::error_code ec;
    if (fs::exists(preview_path, ec) && !ec) {
      zelda3::OverworldGraphicsDisplayOverrides display_overrides;
      auto preview_or = core::LoadOverworldGraphicsPreview(
          preview_path, nullptr, &display_overrides);
      if (preview_or.ok()) {
        ow.SetGraphicsPreview(std::move(*preview_or));
        RETURN_IF_ERROR(
            ow.SetGraphicsDisplayOverrides(std::move(display_overrides)));
      }
    }
  }
  RETURN_IF_ERROR(ow.Load(&temp_rom, MakeOverworldLayoutOptions(overrides)));
  if (map_id < 0 || map_id >= ow.materialized_map_count()) {
    return absl::OutOfRangeError(absl::StrFormat(
        "Map 0x%02X is out of range for loaded overworld", map_id));
  }
  RETURN_IF_ERROR(ow.EnsureMapBuilt(map_id));
  const auto* map = ow.overworld_map(map_id);
  if (map == nullptr) {
    return absl::InternalError("Missing rendered OverworldMap");
  }
  const auto& indexed = map->bitmap_data();
  const auto& pal = map->current_palette();
  constexpr int kDim = 512;
  std::vector<uint8_t> rgba(static_cast<size_t>(kDim * kDim) * 4, 255);
  const size_t count = std::min<size_t>(indexed.size(), kDim * kDim);
  for (size_t i = 0; i < count; ++i) {
    const uint8_t idx = indexed[i];
    if (idx < pal.size()) {
      const ImVec4 c = pal[idx].rgb();
      rgba[i * 4 + 0] = static_cast<uint8_t>(std::clamp(c.x, 0.0f, 255.0f));
      rgba[i * 4 + 1] = static_cast<uint8_t>(std::clamp(c.y, 0.0f, 255.0f));
      rgba[i * 4 + 2] = static_cast<uint8_t>(std::clamp(c.z, 0.0f, 255.0f));
      rgba[i * 4 + 3] = 255;
    } else {
      rgba[i * 4 + 0] = 0;
      rgba[i * 4 + 1] = 0;
      rgba[i * 4 + 2] = 0;
      rgba[i * 4 + 3] = 255;
    }
  }
  return rgba;
}

absl::StatusOr<std::string> CreateTimestampedBackup(
    const Rom& live_rom, const project::YazeProject* live_project) {
  fs::path backup_dir;
  if (live_project != nullptr && !live_project->rom_backup_folder.empty()) {
    backup_dir = fs::path(
        live_project->GetAbsolutePath(live_project->rom_backup_folder));
  } else if (live_project != nullptr && !live_project->filepath.empty()) {
    backup_dir = fs::path(live_project->filepath).parent_path() / "backups";
  } else if (!live_rom.filename().empty()) {
    backup_dir = fs::path(live_rom.filename()).parent_path() / "backups";
  } else {
    return absl::FailedPreconditionError(
        "No backup folder or live ROM path configured for atomic backup");
  }

  std::string stem = "rom";
  if (!live_rom.filename().empty()) {
    stem = fs::path(live_rom.filename()).stem().string();
  } else if (live_project != nullptr && !live_project->name.empty()) {
    stem = live_project->name;
  }

  const auto now = std::chrono::system_clock::now();
  const std::time_t tt = std::chrono::system_clock::to_time_t(now);
  std::tm local_tm{};
#if defined(_WIN32)
  localtime_s(&local_tm, &tt);
#else
  localtime_r(&tt, &local_tm);
#endif
  char ts[32] = {};
  std::strftime(ts, sizeof(ts), "%Y%m%d_%H%M%S", &local_tm);

  std::error_code ec;
  fs::path backup_path;
  for (int attempt = 0; attempt < 100; ++attempt) {
    const std::string suffix =
        attempt == 0 ? std::string() : absl::StrFormat("_%d", attempt);
    const fs::path candidate =
        backup_dir / absl::StrFormat("%s_backup_%s%s.sfc", stem, ts, suffix);
    if (!fs::exists(candidate, ec)) {
      backup_path = candidate;
      break;
    }
  }
  if (backup_path.empty()) {
    return absl::InternalError("Exhausted unique backup filenames in " +
                               backup_dir.string());
  }

  std::vector<uint8_t> backup_bytes;
  if (!live_rom.filename().empty() && fs::exists(live_rom.filename(), ec) &&
      !ec) {
    ASSIGN_OR_RETURN(backup_bytes, ReadBinaryFile(live_rom.filename()));
  } else {
    if (live_rom.has_copier_header()) {
      const auto& hdr = live_rom.copier_header();
      backup_bytes.insert(backup_bytes.end(), hdr.begin(), hdr.end());
    }
    backup_bytes.insert(backup_bytes.end(), live_rom.vector().begin(),
                        live_rom.vector().end());
  }
  RETURN_IF_ERROR(WriteBinaryFileAtomically(backup_path, backup_bytes));
  return backup_path.string();
}

absl::Status CopySafeCompanionAsset(const fs::path& src_root,
                                    const fs::path& dst_root,
                                    const std::string& rel_str,
                                    std::set<std::string>& copied_rel_paths,
                                    int& copied_count) {
  if (!IsSafeRelativeAssetPath(rel_str)) {
    return absl::InvalidArgumentError(
        "Refusing unsafe relative preview asset path: " + rel_str);
  }
  const std::string norm_rel = fs::path(rel_str).lexically_normal().string();
  if (!copied_rel_paths.insert(norm_rel).second) {
    return absl::OkStatus();
  }
  const fs::path src_file = (src_root / norm_rel).lexically_normal();
  const fs::path dst_file = (dst_root / norm_rel).lexically_normal();
  ASSIGN_OR_RETURN(const auto bytes, ReadBinaryFile(src_file));
  RETURN_IF_ERROR(WriteBinaryFileAtomically(dst_file, bytes));
  ++copied_count;
  return absl::OkStatus();
}

absl::Status ApplySelectedMapsToWorkingRom(
    Rom& working_rom, const project::YazeProject* live_project,
    const region_diff::RegionDiffReport& report,
    const std::vector<const region_diff::ChangedMapDiff*>& checked_maps,
    std::vector<std::string>& warnings, int& maps_imported) {
  if (checked_maps.empty()) {
    return absl::OkStatus();
  }

  const auto layout = working_rom.InspectLyraLayout();
  const bool native_oosow = rom::IsNativeSpecialOverworldLayout(layout);
  if (native_oosow && layout.revision == 5 &&
      !working_rom.experimental_page_tile16()) {
    return absl::FailedPreconditionError(
        "Native page Tile16 (revision 5) requires experimental_page_tile16 "
        "enabled on the live project before modifying terrain");
  }

  const core::RomAddressOverrides* live_overrides =
      live_project ? &live_project->rom_address_overrides : nullptr;
  zelda3::Overworld working_ow(&working_rom);
  RETURN_IF_ERROR(working_ow.Load(&working_rom,
                                  MakeOverworldLayoutOptions(live_overrides)));

  std::unordered_set<int> checked_ids;
  for (const auto* cm : checked_maps) {
    checked_ids.insert(cm->map_id);
  }

  auto effective_bank = [&working_ow](int world) {
    return working_ow.HasDedicatedWorldTile16(world) ? world : 0;
  };

  std::array<std::unordered_set<uint16_t>, 3> used_by_unchecked;
  const int slot_count = working_ow.materialized_map_count();
  for (int m = 0; m < slot_count; ++m) {
    if (checked_ids.contains(m)) {
      continue;
    }
    const int world = m / zelda3::kNumMapsPerWorld;
    const int local = m % zelda3::kNumMapsPerWorld;
    const int sx = (local % 8) * 32;
    const int sy = (local / 8) * 32;
    const int bank = effective_bank(world);
    const auto& blockset = working_ow.GetMapTiles(world);
    for (int cy = 0; cy < 32; ++cy) {
      for (int cx = 0; cx < 32; ++cx) {
        used_by_unchecked[bank].insert(blockset[sx + cx][sy + cy]);
      }
    }
  }

  const PageTileMap handoff_pages =
      BuildPageTileLookup(report.handoff_page_tile16);
  std::set<std::pair<int, uint16_t>> warned_shared_tiles;
  std::vector<uint16_t> rev5_page_maps;
  std::vector<rom::NativePageTile16Definition> rev5_page_defs;

  for (const auto* cm : checked_maps) {
    if (cm->map_id < 0 || cm->map_id >= slot_count) {
      return absl::OutOfRangeError(absl::StrFormat(
          "Checked map 0x%02X exceeds live overworld slot capacity (%d)",
          cm->map_id, slot_count));
    }
    const int world = cm->map_id / zelda3::kNumMapsPerWorld;
    const int local = cm->map_id % zelda3::kNumMapsPerWorld;
    const int sx = (local % 8) * 32;
    const int sy = (local / 8) * 32;
    auto& world_tiles = working_ow.GetMapTiles(world);

    std::unordered_set<uint16_t> referenced_tids;
    for (int cy = 0; cy < 32; ++cy) {
      for (int cx = 0; cx < 32; ++cx) {
        const uint16_t tid = cm->handoff_tiles[cy * 32 + cx];
        world_tiles[sx + cx][sy + cy] = tid;
        referenced_tids.insert(tid);
      }
    }

    std::unordered_set<uint16_t> page_overridden_tids;
    if (cm->has_page_tile16_diff && native_oosow && layout.revision == 5 &&
        cm->map_id >= zelda3::kSpecialWorldMapIdStart) {
      rev5_page_maps.push_back(static_cast<uint16_t>(cm->map_id));
      if (auto p_it = handoff_pages.find(cm->map_id);
          p_it != handoff_pages.end()) {
        for (const auto& [tid, tile] : p_it->second) {
          const std::array<uint16_t, 4> words = {
              gfx::TileInfoToWord(tile.tile0_),
              gfx::TileInfoToWord(tile.tile1_),
              gfx::TileInfoToWord(tile.tile2_),
              gfx::TileInfoToWord(tile.tile3_)};
          rev5_page_defs.push_back(
              {static_cast<uint16_t>(cm->map_id), tid, words});
          page_overridden_tids.insert(tid);
        }
      }
    } else if (cm->has_page_tile16_diff &&
               (!native_oosow || layout.revision < 5)) {
      warnings.push_back(absl::StrFormat(
          "Map 0x%02X has rev-5 page_tile16 overrides skipped on non-rev5 live "
          "ROM",
          cm->map_id));
    }

    const int bank = effective_bank(world);
    const auto& src_defs = (bank == 1 && report.handoff_has_world1_bank)
                               ? report.handoff_tiles16_world1
                           : (bank == 2 && report.handoff_has_world2_bank)
                               ? report.handoff_tiles16_world2
                               : report.handoff_tiles16_world0;
    auto* target_defs = working_ow.mutable_tiles16_for_world(world);
    if (target_defs != nullptr) {
      for (const uint16_t tid : referenced_tids) {
        if (page_overridden_tids.contains(tid)) {
          continue;
        }
        if (tid >= src_defs.size() || tid >= target_defs->size()) {
          continue;
        }
        if ((*target_defs)[tid] == src_defs[tid]) {
          continue;
        }
        if (used_by_unchecked[bank].contains(tid)) {
          if (warned_shared_tiles.insert({bank, tid}).second) {
            warnings.push_back(absl::StrFormat(
                "Preserved shared Tile16 $%04X (bank %d) referenced by "
                "unchecked maps",
                tid, bank));
          }
          continue;
        }
        (*target_defs)[tid] = src_defs[tid];
      }
    }
    ++maps_imported;
  }

  if (!rev5_page_maps.empty()) {
    std::sort(rev5_page_maps.begin(), rev5_page_maps.end());
    std::sort(rev5_page_defs.begin(), rev5_page_defs.end(),
              [](const auto& a, const auto& b) {
                return std::pair{a.map_id, a.tile_id} <
                       std::pair{b.map_id, b.tile_id};
              });
    RETURN_IF_ERROR(
        working_ow.ImportPageTile16(rev5_page_maps, rev5_page_defs));
  }

  ScopedImportSaveFlags scoped_flags;
  if (native_oosow) {
    RETURN_IF_ERROR(working_ow.SaveNativeTerrain());
  } else {
    working_ow.ReResolveLayoutFromRom();
    RETURN_IF_ERROR(working_ow.resolved_layout().CheckOperation(
        zelda3::OverworldLayoutDomain::kTerrainPointers,
        zelda3::OverworldLayoutOperation::kSerialize, -1, 0));
    const auto profile =
        zelda3::ToOverworldRomProfile(working_ow.resolved_layout());
    RETURN_IF_ERROR(working_ow.CreateTile32Tilemap());
    if (profile.has_expanded_tile32) {
      RETURN_IF_ERROR(working_ow.SaveMap32Expanded());
    } else {
      RETURN_IF_ERROR(working_ow.SaveMap32Tiles());
    }
    if (profile.has_expanded_tile16) {
      RETURN_IF_ERROR(working_ow.SaveMap16Expanded());
    } else {
      RETURN_IF_ERROR(working_ow.SaveMap16Tiles());
    }
    RETURN_IF_ERROR(working_ow.SaveOverworldMaps());
  }
  return absl::OkStatus();
}

absl::Status ApplySelectedPalettesToWorkingRom(
    Rom& working_rom,
    const std::vector<const region_diff::ChangedPaletteEntry*>& checked_pals,
    std::vector<std::string>& warnings, int& palettes_imported) {
  if (checked_pals.empty()) {
    return absl::OkStatus();
  }
  const auto layout = working_rom.InspectLyraLayout();
  const bool native_oosow = rom::IsNativeSpecialOverworldLayout(layout);
  auto& bytes = working_rom.mutable_vector();

  for (const auto* pal : checked_pals) {
    if (pal->kind == region_diff::PaletteChangeKind::kMapPaletteAssignment) {
      if (pal->handoff_bytes.empty()) {
        continue;
      }
      const uint8_t value = pal->handoff_bytes[0];
      if (native_oosow) {
        const auto rec31 =
            std::find_if(layout.entries.begin(), layout.entries.end(),
                         [](const auto& e) { return e.id == 31; });
        if (rec31 == layout.entries.end() || pal->id < 0 ||
            pal->id >= static_cast<int>(rec31->count) || rec31->stride != 1) {
          return absl::OutOfRangeError(absl::StrFormat(
              "Map 0x%02X palette selector missing in OOSOW192 record 31",
              pal->id));
        }
        const size_t pc = rec31->pc_address + static_cast<size_t>(pal->id);
        if (pc >= bytes.size()) {
          return absl::OutOfRangeError(
              "OOSOW192 record 31 write out of bounds");
        }
        bytes[pc] = value;

        // Mirror maps < 160 to 0x4C635 when non-overlapping (matching
        // SealNativeOverworldTerrain property mirrors).
        if (pal->id < zelda3::kNumOverworldMaps) {
          const size_t mirror_pc =
              static_cast<size_t>(zelda3::kOverworldPalettesScreenToSetNew) +
              static_cast<size_t>(pal->id);
          bool overlaps = false;
          for (const auto& entry : layout.entries) {
            const size_t end = entry.pc_address + entry.count * entry.stride;
            if (mirror_pc >= entry.pc_address && mirror_pc < end &&
                (entry.id != 31 || mirror_pc != pc)) {
              overlaps = true;
              break;
            }
          }
          if (!overlaps && mirror_pc < bytes.size()) {
            bytes[mirror_pc] = value;
          }
        }
      } else {
        if (pal->id < 0 || pal->id >= zelda3::kNumOverworldMaps) {
          return absl::OutOfRangeError(absl::StrFormat(
              "Map 0x%02X out of non-native palette table range", pal->id));
        }
        const auto version =
            zelda3::OverworldVersionHelper::GetVersion(working_rom);
        const size_t base =
            (version >= zelda3::OverworldVersion::kZSCustomV2)
                ? static_cast<size_t>(zelda3::kOverworldPalettesScreenToSetNew)
                : static_cast<size_t>(zelda3::kOverworldMapPaletteIds);
        const size_t pc = base + static_cast<size_t>(pal->id);
        if (pc >= bytes.size()) {
          return absl::OutOfRangeError("Per-map palette write out of bounds");
        }
        bytes[pc] = value;
      }
      ++palettes_imported;
      continue;
    }

    const size_t pc = pal->live_pc_address;
    const size_t len = pal->handoff_bytes.size();
    if (len == 0 || pc + len > bytes.size()) {
      warnings.push_back(absl::StrFormat(
          "Skipped palette '%s' (target 0x%06X+%zu exceeds ROM size)",
          pal->label, pc, len));
      continue;
    }
    std::copy(pal->handoff_bytes.begin(), pal->handoff_bytes.end(),
              bytes.begin() + pc);
    ++palettes_imported;
  }
  return absl::OkStatus();
}

}  // namespace

namespace region_diff {

std::vector<HandoffCandidate> DiscoverHandoffSources(
    const project::YazeProject* live_project, const Rom* live_rom) {
  std::vector<HandoffCandidate> out;
  std::unordered_set<std::string> seen;

  if (live_project != nullptr && !live_project->filepath.empty()) {
    seen.insert(CanonicalKey(live_project->filepath));
  }
  if (live_rom != nullptr && !live_rom->filename().empty()) {
    seen.insert(CanonicalKey(live_rom->filename()));
  }

  auto try_add = [&](const fs::path& candidate_path, bool is_project) {
    std::error_code ec;
    if (!fs::exists(candidate_path, ec) ||
        !fs::is_regular_file(candidate_path, ec)) {
      return;
    }
    const std::string key = CanonicalKey(candidate_path);
    if (key.empty() || !seen.insert(key).second) {
      return;
    }
    HandoffCandidate cand;
    cand.path = candidate_path.lexically_normal().string();
    cand.label = FormatShortCandidateLabel(candidate_path);
    cand.is_project = is_project;
    cand.modified_hint = FormatFileTimeHint(candidate_path);
    out.push_back(std::move(cand));
  };

  auto scan_dir = [&](const fs::path& root, int max_depth) {
    std::error_code ec;
    if (root.empty() || !fs::exists(root, ec) || !fs::is_directory(root, ec)) {
      return;
    }
    fs::recursive_directory_iterator it(
        root, fs::directory_options::skip_permission_denied, ec);
    fs::recursive_directory_iterator end;
    for (; it != end; it.increment(ec)) {
      if (ec) {
        ec.clear();
        continue;
      }
      if (it.depth() > max_depth) {
        it.disable_recursion_pending();
        continue;
      }
      const fs::path p = it->path();
      if (it->is_directory(ec)) {
        const std::string name = p.filename().string();
        if (name == ".git" || name == "build" || name == "backups" ||
            name == "node_modules") {
          it.disable_recursion_pending();
        }
        continue;
      }
      if (HasExtensionInsensitive(p, {".yaze"})) {
        try_add(p, true);
      }
    }
  };

  if (live_project != nullptr) {
    for (const auto& recent : live_project->workspace_settings.recent_files) {
      const fs::path p = live_project->GetAbsolutePath(recent);
      if (HasExtensionInsensitive(p, {".yaze"})) {
        try_add(p, true);
      } else if (HasExtensionInsensitive(p, {".sfc", ".smc"})) {
        try_add(p, false);
      }
    }
    if (!live_project->filepath.empty()) {
      const fs::path proj_file(live_project->filepath);
      const fs::path bundle_dir = proj_file.parent_path();
      const fs::path parent_dir = bundle_dir.parent_path();
      scan_dir(bundle_dir / "scratch", 2);
      // Scan immediate sibling bundles under the project's containing directory
      // (and grandparent only if bundle_dir ends in .yazeproj).
      scan_dir(parent_dir, 2);
      if (absl::EndsWithIgnoreCase(bundle_dir.filename().string(),
                                   ".yazeproj") &&
          !parent_dir.parent_path().empty()) {
        scan_dir(parent_dir.parent_path() / "scratch", 2);
      }
    }
    if (!live_project->code_folder.empty()) {
      const fs::path code_dir(
          live_project->GetAbsolutePath(live_project->code_folder));
      scan_dir(code_dir / "scratch", 3);
      if (!code_dir.parent_path().empty()) {
        const fs::path sibling_scratch =
            code_dir.parent_path() /
            (code_dir.filename().string() + "-scratch");
        scan_dir(sibling_scratch, 3);
      }
    }
  } else if (live_rom != nullptr && !live_rom->filename().empty()) {
    const fs::path rom_dir = fs::path(live_rom->filename()).parent_path();
    scan_dir(rom_dir, 2);
    scan_dir(rom_dir.parent_path(), 2);
  }

  std::sort(out.begin(), out.end(),
            [](const HandoffCandidate& a, const HandoffCandidate& b) {
              if (a.is_project != b.is_project) {
                return a.is_project > b.is_project;
              }
              std::error_code ec_a, ec_b;
              const auto ta = fs::last_write_time(a.path, ec_a);
              const auto tb = fs::last_write_time(b.path, ec_b);
              if (!ec_a && !ec_b && ta != tb) {
                return ta > tb;
              }
              return a.label < b.label;
            });
  constexpr size_t kMaxCandidates = 24;
  if (out.size() > kMaxCandidates) {
    out.resize(kMaxCandidates);
  }
  return out;
}

absl::StatusOr<ResolvedSourceBundle> ResolveHandoffSource(
    const std::string& path) {
  if (path.empty()) {
    return absl::InvalidArgumentError("Handoff source path is empty");
  }
  ASSIGN_OR_RETURN(const fs::path resolved_input,
                   ResolveProjectDescriptorPath(fs::path(path)));

  ResolvedSourceBundle bundle;
  bundle.input_path = resolved_input.lexically_normal().string();

  if (HasExtensionInsensitive(resolved_input, {".yaze"})) {
    ASSIGN_OR_RETURN(const std::string content, ReadTextFile(resolved_input));
    project::YazeProject proj;
    RETURN_IF_ERROR(proj.LoadDescriptorFromString(content, bundle.input_path));

    bundle.is_project = true;
    bundle.project_path = bundle.input_path;
    bundle.label =
        !proj.name.empty()
            ? absl::StrFormat("%s (%s)", proj.name,
                              FormatShortCandidateLabel(resolved_input))
            : FormatShortCandidateLabel(resolved_input);
    bundle.experimental_page_tile16 = proj.experimental_page_tile16;
    bundle.address_overrides = proj.rom_address_overrides;

    if (!proj.rom_filename.empty()) {
      bundle.rom_path = proj.GetAbsolutePath(proj.rom_filename);
    } else {
      std::error_code ec;
      for (const auto& entry :
           fs::directory_iterator(resolved_input.parent_path(), ec)) {
        if (!ec && entry.is_regular_file(ec) &&
            HasExtensionInsensitive(entry.path(), {".sfc", ".smc"})) {
          bundle.rom_path = entry.path().string();
          break;
        }
      }
    }
    if (bundle.rom_path.empty()) {
      return absl::NotFoundError(
          "Handoff project has no rom_filename configured: " +
          bundle.project_path);
    }
    std::error_code ec;
    if (!fs::exists(bundle.rom_path, ec) || ec) {
      return absl::NotFoundError("Handoff ROM not found: " + bundle.rom_path);
    }

    if (!proj.overworld_graphics_preview.empty()) {
      bundle.preview_path =
          proj.GetAbsolutePath(proj.overworld_graphics_preview);
    } else {
      const fs::path fallback_preview = resolved_input.parent_path() /
                                        "assets" / "graphics-preview" /
                                        "preview-v1.json";
      if (fs::exists(fallback_preview, ec) && !ec) {
        bundle.preview_path = fallback_preview.string();
      }
    }
    return bundle;
  }

  std::error_code ec;
  if (!fs::is_regular_file(resolved_input, ec) || ec) {
    return absl::InvalidArgumentError("Unsupported handoff source: " +
                                      resolved_input.string());
  }
  bundle.is_project = false;
  bundle.rom_path = bundle.input_path;
  bundle.label = resolved_input.filename().string();
  return bundle;
}

absl::StatusOr<RegionDiffReport> ComputeRegionDiff(
    const Rom& live_rom, const project::YazeProject* live_project,
    const std::string& source_path) {
  if (!live_rom.is_loaded()) {
    return absl::FailedPreconditionError("Live ROM is not loaded");
  }
  ASSIGN_OR_RETURN(const ResolvedSourceBundle source,
                   ResolveHandoffSource(source_path));

  Rom handoff_rom;
  Rom::LoadOptions src_opts;
  src_opts.strip_header = true;
  src_opts.load_resource_labels = false;
  RETURN_IF_ERROR(handoff_rom.LoadFromFile(source.rom_path, src_opts));
  if (source.experimental_page_tile16) {
    handoff_rom.EnableExperimentalPageTile16();
  }

  Rom live_rom_copy;
  Rom::LoadOptions live_opts;
  live_opts.strip_header = false;
  live_opts.load_resource_labels = false;
  RETURN_IF_ERROR(live_rom_copy.LoadFromData(live_rom.vector(), live_opts));
  if (live_rom.experimental_page_tile16() ||
      (live_project != nullptr && live_project->experimental_page_tile16)) {
    live_rom_copy.EnableExperimentalPageTile16();
  }

  const core::RomAddressOverrides* live_overrides =
      live_project ? &live_project->rom_address_overrides : nullptr;
  const core::RomAddressOverrides* src_overrides =
      source.address_overrides ? &*source.address_overrides : nullptr;

  zelda3::Overworld live_ow(&live_rom_copy);
  RETURN_IF_ERROR(
      live_ow.Load(&live_rom_copy, MakeOverworldLayoutOptions(live_overrides)));

  zelda3::Overworld handoff_ow(&handoff_rom);
  RETURN_IF_ERROR(
      handoff_ow.Load(&handoff_rom, MakeOverworldLayoutOptions(src_overrides)));

  const auto live_lyra = live_rom_copy.InspectLyraLayout();
  const auto src_lyra = handoff_rom.InspectLyraLayout();

  RegionDiffReport report;
  report.live_label =
      (live_project != nullptr && !live_project->name.empty())
          ? live_project->name
          : (live_rom.filename().empty()
                 ? std::string("Live ROM")
                 : fs::path(live_rom.filename()).filename().string());
  report.handoff_label = source.label;
  report.source_input_path = source.input_path;
  report.source_project_path = source.project_path;
  report.source_rom_path = source.rom_path;
  report.source_preview_path = source.preview_path;
  report.live_project_path =
      live_project ? live_project->filepath : std::string();
  report.live_rom_path = live_rom.filename();
  report.live_preview_path = ResolveLivePreviewPath(live_project);
  report.live_is_native_oosow = rom::IsNativeSpecialOverworldLayout(live_lyra);
  report.handoff_is_native_oosow =
      rom::IsNativeSpecialOverworldLayout(src_lyra);
  report.handoff_experimental_page_tile16 = source.experimental_page_tile16;
  report.handoff_address_overrides = source.address_overrides;

  report.handoff_rom_bytes = handoff_rom.vector();
  report.handoff_tiles16_world0 = handoff_ow.tiles16();
  report.handoff_has_world1_bank = handoff_ow.HasDedicatedWorldTile16(1);
  if (report.handoff_has_world1_bank) {
    report.handoff_tiles16_world1 = handoff_ow.tiles16_for_world(1);
  }
  report.handoff_has_world2_bank = handoff_ow.HasDedicatedWorldTile16(2);
  if (report.handoff_has_world2_bank) {
    report.handoff_tiles16_world2 = handoff_ow.tiles16_for_world(2);
  }
  report.handoff_page_tile16 = handoff_ow.page_tile16();

  // 1. Changed Overworld Maps (0x00..0xBF).
  const PageTileMap live_page_lookup =
      BuildPageTileLookup(live_ow.page_tile16());
  const PageTileMap src_page_lookup =
      BuildPageTileLookup(handoff_ow.page_tile16());
  const int map_limit =
      std::min({live_ow.materialized_map_count(),
                handoff_ow.materialized_map_count(), kMaxMapDiffCount});
  for (int map_id = 0; map_id < map_limit; ++map_id) {
    const int world = map_id / zelda3::kNumMapsPerWorld;
    const int local = map_id % zelda3::kNumMapsPerWorld;
    const int sx = (local % 8) * 32;
    const int sy = (local / 8) * 32;
    const auto& live_blockset = live_ow.GetMapTiles(world);
    const auto& src_blockset = handoff_ow.GetMapTiles(world);

    ChangedMapDiff diff;
    diff.map_id = map_id;
    diff.name = MapDisplayName(map_id);
    diff.live_pal_set =
        ReadMapPaletteAssignment(live_rom_copy, live_lyra, map_id).value_or(0);
    diff.handoff_pal_set =
        ReadMapPaletteAssignment(handoff_rom, src_lyra, map_id).value_or(0);
    diff.has_page_tile16_diff =
        SortedPageRowsForMap(live_page_lookup, map_id) !=
        SortedPageRowsForMap(src_page_lookup, map_id);

    for (int cy = 0; cy < 32; ++cy) {
      for (int cx = 0; cx < 32; ++cx) {
        const uint16_t live_tid = live_blockset[sx + cx][sy + cy];
        const uint16_t src_tid = src_blockset[sx + cx][sy + cy];
        const size_t cell_idx = static_cast<size_t>(cy * 32 + cx);
        diff.live_tiles[cell_idx] = live_tid;
        diff.handoff_tiles[cell_idx] = src_tid;
        if (live_tid != src_tid) {
          ++diff.changed_tile16_cells;
          diff.diff_cell_mask[cell_idx] |= 0x01;
        } else {
          const gfx::Tile16 live_def = ResolveEffectiveTile16(
              live_ow, live_page_lookup, map_id, live_tid);
          const gfx::Tile16 src_def = ResolveEffectiveTile16(
              handoff_ow, src_page_lookup, map_id, src_tid);
          if (live_def != src_def) {
            ++diff.changed_definition_cells;
            diff.diff_cell_mask[cell_idx] |= 0x02;
          }
        }
      }
    }

    if (diff.changed_tile16_cells > 0 || diff.changed_definition_cells > 0 ||
        diff.has_page_tile16_diff) {
      report.changed_maps.push_back(std::move(diff));
    }
  }

  // 2a. Vanilla PalSets (0x00..0x1E).
  const uint32_t pal_set_base =
      zelda3::kVersionConstantsMap.at(zelda3_version::US)
          .kOverworldMapPaletteGroup;
  for (int set_id = 0;
       set_id < gfx::palette_group_internal::OverworldPaletteLayout::
                    kLegacyPaletteSetCount;
       ++set_id) {
    const uint32_t pc = pal_set_base + static_cast<uint32_t>(set_id * 4);
    if (pc + 4 > live_rom_copy.size() || pc + 4 > handoff_rom.size()) {
      break;
    }
    if (!std::equal(live_rom_copy.vector().begin() + pc,
                    live_rom_copy.vector().begin() + pc + 4,
                    handoff_rom.vector().begin() + pc)) {
      ChangedPaletteEntry entry;
      entry.kind = PaletteChangeKind::kVanillaPalSet;
      entry.id = set_id;
      entry.label = absl::StrFormat("Vanilla PalSet 0x%02X", set_id);
      entry.live_pc_address = pc;
      entry.source_pc_address = pc;
      entry.live_bytes.assign(live_rom_copy.vector().begin() + pc,
                              live_rom_copy.vector().begin() + pc + 4);
      entry.handoff_bytes.assign(handoff_rom.vector().begin() + pc,
                                 handoff_rom.vector().begin() + pc + 4);
      entry.detail = absl::StrFormat("aux1/aux2/anim/sub: %s -> %s",
                                     BytesToHexPreview(entry.live_bytes, 4),
                                     BytesToHexPreview(entry.handoff_bytes, 4));
      report.changed_palettes.push_back(std::move(entry));
    }
  }

  // 2b. Bank $45 extension tables (0x22F400..0x22FFFF if present).
  AppendBank45PaletteDiffs(live_rom_copy, handoff_rom, live_overrides,
                           src_overrides, report.changed_palettes);

  // 2c. Per-map palette assignments (OOSOW192 record 31 or ZSv3 0x4C635).
  const int pal_cap = std::min(PaletteAssignmentCapacity(live_lyra),
                               PaletteAssignmentCapacity(src_lyra));
  for (int map_id = 0; map_id < pal_cap; ++map_id) {
    const auto live_pal =
        ReadMapPaletteAssignment(live_rom_copy, live_lyra, map_id);
    const auto src_pal =
        ReadMapPaletteAssignment(handoff_rom, src_lyra, map_id);
    if (!live_pal.has_value() || !src_pal.has_value() ||
        *live_pal == *src_pal) {
      continue;
    }
    ChangedPaletteEntry entry;
    entry.kind = PaletteChangeKind::kMapPaletteAssignment;
    entry.id = map_id;
    entry.label = absl::StrFormat("Map 0x%02X Palette (%s)", map_id,
                                  MapDisplayName(map_id));
    entry.live_bytes = {*live_pal};
    entry.handoff_bytes = {*src_pal};
    entry.detail =
        absl::StrFormat("PalSet 0x%02X -> 0x%02X", *live_pal, *src_pal);
    report.changed_palettes.push_back(std::move(entry));
  }

  // 3. preview-v1.json parent_map diffs.
  std::error_code ec;
  PreviewAreaIndex live_areas;
  fs::path live_preview_root;
  if (!report.live_preview_path.empty() &&
      fs::exists(report.live_preview_path, ec) && !ec) {
    ASSIGN_OR_RETURN(auto parsed_live,
                     LoadPreviewAreaMap(report.live_preview_path));
    live_areas = std::move(parsed_live.second);
    live_preview_root = fs::path(report.live_preview_path).parent_path();
  }

  PreviewAreaIndex src_areas;
  fs::path src_preview_root;
  if (!report.source_preview_path.empty() &&
      fs::exists(report.source_preview_path, ec) && !ec) {
    ASSIGN_OR_RETURN(const std::string src_json_text,
                     ReadTextFile(report.source_preview_path));
    report.handoff_preview_json = src_json_text;
    ASSIGN_OR_RETURN(auto parsed_src,
                     LoadPreviewAreaMap(report.source_preview_path));
    src_areas = std::move(parsed_src.second);
    src_preview_root = fs::path(report.source_preview_path).parent_path();
  }

  std::set<int> all_preview_maps;
  for (const auto& [m, _] : live_areas) {
    all_preview_maps.insert(m);
  }
  for (const auto& [m, _] : src_areas) {
    all_preview_maps.insert(m);
  }
  for (const int parent_map : all_preview_maps) {
    const auto live_it = live_areas.find(parent_map);
    const auto src_it = src_areas.find(parent_map);
    ChangedPreviewEntry entry;
    entry.parent_map = parent_map;
    entry.label = MapDisplayName(parent_map);

    if (live_it == live_areas.end()) {
      entry.status = PreviewChangeStatus::kAdded;
      CollectAreaAssetPaths(src_it->second, entry.asset_paths,
                            entry.metadata_path);
      entry.has_metadata = !entry.metadata_path.empty();
      entry.transfer_count =
          src_it->second.contains("transfers") &&
                  src_it->second["transfers"].is_array()
              ? static_cast<int>(src_it->second["transfers"].size())
              : 0;
      report.changed_previews.push_back(std::move(entry));
    } else if (src_it == src_areas.end()) {
      entry.status = PreviewChangeStatus::kRemoved;
      CollectAreaAssetPaths(live_it->second, entry.asset_paths,
                            entry.metadata_path);
      entry.has_metadata = !entry.metadata_path.empty();
      entry.transfer_count =
          live_it->second.contains("transfers") &&
                  live_it->second["transfers"].is_array()
              ? static_cast<int>(live_it->second["transfers"].size())
              : 0;
      report.changed_previews.push_back(std::move(entry));
    } else {
      const bool json_diff = (live_it->second != src_it->second);
      const bool file_diff = PreviewAssetsDifferOnDisk(
          live_preview_root, src_preview_root, src_it->second);
      if (json_diff || file_diff) {
        entry.status = PreviewChangeStatus::kModified;
        CollectAreaAssetPaths(src_it->second, entry.asset_paths,
                              entry.metadata_path);
        entry.has_metadata = !entry.metadata_path.empty();
        entry.transfer_count =
            src_it->second.contains("transfers") &&
                    src_it->second["transfers"].is_array()
                ? static_cast<int>(src_it->second["transfers"].size())
                : 0;
        report.changed_previews.push_back(std::move(entry));
      }
    }
  }

  return report;
}

absl::StatusOr<MapComparisonBitmaps> BuildMapComparisonBitmaps(
    const Rom& live_rom, const project::YazeProject* live_project,
    const RegionDiffReport& report, int changed_map_index) {
  if (!live_rom.is_loaded()) {
    return absl::FailedPreconditionError("Live ROM is not loaded");
  }
  if (changed_map_index < 0 ||
      changed_map_index >= static_cast<int>(report.changed_maps.size())) {
    return absl::OutOfRangeError("Selected changed map index out of range");
  }
  if (report.handoff_rom_bytes.empty()) {
    return absl::FailedPreconditionError("Report holds no handoff ROM bytes");
  }

  const auto& cm = report.changed_maps[changed_map_index];
  const core::RomAddressOverrides* live_overrides =
      live_project ? &live_project->rom_address_overrides : nullptr;
  const bool live_page16 =
      live_rom.experimental_page_tile16() ||
      (live_project != nullptr && live_project->experimental_page_tile16);

  ASSIGN_OR_RETURN(
      auto live_rgba,
      RenderOverworldMapRgba(live_rom.vector(), live_overrides, live_page16,
                             report.live_preview_path, cm.map_id));

  const core::RomAddressOverrides* src_overrides =
      report.handoff_address_overrides ? &*report.handoff_address_overrides
                                       : nullptr;
  ASSIGN_OR_RETURN(
      auto handoff_rgba,
      RenderOverworldMapRgba(report.handoff_rom_bytes, src_overrides,
                             report.handoff_experimental_page_tile16,
                             report.source_preview_path, cm.map_id));

  MapComparisonBitmaps result;
  result.width = 512;
  result.height = 512;
  result.live_rgba = std::move(live_rgba);
  result.handoff_rgba = std::move(handoff_rgba);
  result.changed_tile16_cells = cm.changed_tile16_cells;
  result.changed_definition_cells = cm.changed_definition_cells;
  result.diff_overlay_rgba.assign(static_cast<size_t>(512 * 512) * 4, 0);

  for (int cy = 0; cy < 32; ++cy) {
    for (int cx = 0; cx < 32; ++cx) {
      const uint8_t mask = cm.diff_cell_mask[cy * 32 + cx];
      if (mask == 0) {
        continue;
      }
      const bool tile_changed = (mask & 0x01) != 0;
      const uint8_t fill_r = tile_changed ? 255 : 255;
      const uint8_t fill_g = tile_changed ? 84 : 196;
      const uint8_t fill_b = tile_changed ? 64 : 48;
      for (int py = 0; py < 16; ++py) {
        for (int px = 0; px < 16; ++px) {
          const bool border = (px == 0 || px == 15 || py == 0 || py == 15);
          const int x = cx * 16 + px;
          const int y = cy * 16 + py;
          const size_t off = static_cast<size_t>((y * 512 + x) * 4);
          result.diff_overlay_rgba[off + 0] = fill_r;
          result.diff_overlay_rgba[off + 1] = fill_g;
          result.diff_overlay_rgba[off + 2] = fill_b;
          result.diff_overlay_rgba[off + 3] = border ? 220 : 60;
        }
      }
    }
  }
  return result;
}

absl::StatusOr<CherryPickImportResult> ApplyCherryPickImport(
    Rom* live_rom, project::YazeProject* live_project,
    zelda3::GameData* live_game_data, OverworldEditor* editor_to_refresh,
    const RegionDiffReport& report, const CherryPickOptions& options) {
  if (live_rom == nullptr || !live_rom->is_loaded()) {
    return absl::FailedPreconditionError("Live ROM is not loaded");
  }
  RETURN_IF_ERROR(live_rom->CheckLayoutSaveable());

  std::vector<const ChangedMapDiff*> checked_maps;
  for (const auto& cm : report.changed_maps) {
    if (cm.selected) {
      checked_maps.push_back(&cm);
    }
  }
  std::vector<const ChangedPaletteEntry*> checked_pals;
  for (const auto& pal : report.changed_palettes) {
    if (pal.selected) {
      checked_pals.push_back(&pal);
    }
  }
  std::vector<const ChangedPreviewEntry*> checked_previews;
  for (const auto& pv : report.changed_previews) {
    if (pv.selected) {
      checked_previews.push_back(&pv);
    }
  }

  if (checked_maps.empty() && checked_pals.empty() &&
      checked_previews.empty()) {
    return absl::InvalidArgumentError(
        "Select at least one map, palette, or preview entry to import");
  }

  CherryPickImportResult result;
  const bool touches_rom = !checked_maps.empty() || !checked_pals.empty();

  if (touches_rom && options.create_backup) {
    ASSIGN_OR_RETURN(result.backup_path,
                     CreateTimestampedBackup(*live_rom, live_project));
  }

  if (touches_rom) {
    Rom working_rom;
    Rom::LoadOptions work_opts;
    work_opts.strip_header = false;
    work_opts.load_resource_labels = false;
    RETURN_IF_ERROR(working_rom.LoadFromData(live_rom->vector(), work_opts));
    if (live_rom->experimental_page_tile16() ||
        (live_project != nullptr && live_project->experimental_page_tile16)) {
      working_rom.EnableExperimentalPageTile16();
    }
    working_rom.SetResealStaleSpecialOverworldCrcsOnSave(
        live_rom->reseal_stale_special_overworld_crcs_on_save());

    RETURN_IF_ERROR(ApplySelectedMapsToWorkingRom(
        working_rom, live_project, report, checked_maps, result.warnings,
        result.maps_imported));
    RETURN_IF_ERROR(ApplySelectedPalettesToWorkingRom(
        working_rom, checked_pals, result.warnings, result.palettes_imported));

    if (rom::IsNativeSpecialOverworldLayout(working_rom.InspectLyraLayout())) {
      ASSIGN_OR_RETURN(auto resealed,
                       rom::RefreshLyraLayoutCrcs(working_rom.vector()));
      RETURN_IF_ERROR(working_rom.LoadFromData(resealed, work_opts));
      result.crc_resealed = true;
    }

    result.rom_modified = true;
    result.new_rom_sha1 = util::ComputeSha1Hex(working_rom.vector().data(),
                                               working_rom.vector().size());

    if (options.write_disk && !live_rom->filename().empty()) {
      std::vector<uint8_t> disk_bytes;
      if (live_rom->has_copier_header()) {
        const auto& hdr = live_rom->copier_header();
        disk_bytes.insert(disk_bytes.end(), hdr.begin(), hdr.end());
      }
      disk_bytes.insert(disk_bytes.end(), working_rom.vector().begin(),
                        working_rom.vector().end());
      RETURN_IF_ERROR(
          WriteBinaryFileAtomically(live_rom->filename(), disk_bytes));

      Rom::LoadOptions reload_opts;
      reload_opts.strip_header = true;
      reload_opts.load_resource_labels = false;
      RETURN_IF_ERROR(
          live_rom->LoadFromFile(live_rom->filename(), reload_opts));
    } else {
      RETURN_IF_ERROR(live_rom->LoadFromData(working_rom.vector(), work_opts));
    }

    if (live_project != nullptr) {
      if (live_project->experimental_page_tile16) {
        live_rom->EnableExperimentalPageTile16();
      }
      if (options.update_project_hash && !result.new_rom_sha1.empty()) {
        live_project->rom_metadata.expected_hash = result.new_rom_sha1;
        if (options.write_disk && !live_project->filepath.empty()) {
          std::error_code ec;
          if (fs::exists(live_project->filepath, ec) && !ec) {
            RETURN_IF_ERROR(live_project->UpdateDescriptorKeyOnDisk(
                "rom", "expected_hash", result.new_rom_sha1));
            const fs::path bundle_dir =
                fs::path(live_project->filepath).parent_path();
            const absl::Status manifest_status =
                project::UpdateBundleManifestRomChecksum(bundle_dir,
                                                         result.new_rom_sha1);
            if (!manifest_status.ok() && !absl::IsNotFound(manifest_status)) {
              return manifest_status;
            }
            result.project_hash_updated = true;
          }
        }
      }
    }
  }

  if (!checked_previews.empty()) {
    fs::path target_preview_path;
    if (!report.live_preview_path.empty()) {
      target_preview_path = report.live_preview_path;
    } else if (live_project != nullptr && !live_project->filepath.empty()) {
      target_preview_path = fs::path(live_project->filepath).parent_path() /
                            "assets" / "graphics-preview" / "preview-v1.json";
    } else {
      return absl::FailedPreconditionError(
          "No live preview-v1.json target path available for preview import");
    }

    nlohmann::json live_doc;
    PreviewAreaIndex live_areas;
    std::error_code ec;
    if (fs::exists(target_preview_path, ec) && !ec) {
      ASSIGN_OR_RETURN(auto parsed_live,
                       LoadPreviewAreaMap(target_preview_path.string()));
      live_doc = std::move(parsed_live.first);
      live_areas = std::move(parsed_live.second);
    } else {
      live_doc = nlohmann::json{{"schema_version", 1},
                                {"areas", nlohmann::json::array()}};
    }

    nlohmann::json src_doc;
    PreviewAreaIndex src_areas;
    bool have_src_preview = false;
    if (!report.handoff_preview_json.empty()) {
      try {
        src_doc = nlohmann::json::parse(report.handoff_preview_json);
        if (src_doc.is_object() && src_doc.contains("areas") &&
            src_doc["areas"].is_array()) {
          for (const auto& area : src_doc["areas"]) {
            if (area.is_object() && area.contains("parent_map") &&
                area["parent_map"].is_number_integer()) {
              src_areas[area["parent_map"].get<int>()] = area;
            }
          }
          have_src_preview = true;
        }
      } catch (const nlohmann::json::exception& e) {
        return absl::InvalidArgumentError(
            std::string("Invalid cached handoff preview JSON: ") + e.what());
      }
    } else if (!report.source_preview_path.empty() &&
               fs::exists(report.source_preview_path, ec) && !ec) {
      ASSIGN_OR_RETURN(auto parsed_src,
                       LoadPreviewAreaMap(report.source_preview_path));
      src_doc = std::move(parsed_src.first);
      src_areas = std::move(parsed_src.second);
      have_src_preview = true;
    }

    const fs::path src_root =
        fs::path(report.source_preview_path).parent_path();
    const fs::path dst_root = target_preview_path.parent_path();
    std::set<std::string> copied_rel_paths;
    std::unordered_set<int> replaced_maps;
    std::unordered_set<int> removed_maps;

    for (const auto* pv : checked_previews) {
      if (pv->status == PreviewChangeStatus::kRemoved) {
        live_areas.erase(pv->parent_map);
        removed_maps.insert(pv->parent_map);
        ++result.previews_imported;
        continue;
      }
      if (!have_src_preview) {
        return absl::NotFoundError(
            "Handoff preview-v1.json is missing for selected preview entry");
      }
      const auto src_it = src_areas.find(pv->parent_map);
      if (src_it == src_areas.end()) {
        return absl::NotFoundError(absl::StrFormat(
            "parent_map 0x%02X missing in handoff preview-v1.json",
            pv->parent_map));
      }

      std::vector<std::string> rel_assets;
      std::string meta_rel;
      CollectAreaAssetPaths(src_it->second, rel_assets, meta_rel);
      for (const auto& rel : rel_assets) {
        RETURN_IF_ERROR(CopySafeCompanionAsset(src_root, dst_root, rel,
                                               copied_rel_paths,
                                               result.copied_asset_count));
      }
      if (!meta_rel.empty()) {
        RETURN_IF_ERROR(CopySafeCompanionAsset(src_root, dst_root, meta_rel,
                                               copied_rel_paths,
                                               result.copied_asset_count));
        const fs::path meta_parent =
            fs::path(meta_rel).lexically_normal().parent_path();
        if (!meta_parent.empty() && meta_parent != ".") {
          const fs::path companion_dir =
              (src_root / meta_parent).lexically_normal();
          if (fs::exists(companion_dir, ec) &&
              fs::is_directory(companion_dir, ec)) {
            for (const auto& entry :
                 fs::directory_iterator(companion_dir, ec)) {
              if (ec || !entry.is_regular_file(ec)) {
                continue;
              }
              const std::string sibling_rel =
                  (meta_parent / entry.path().filename())
                      .lexically_normal()
                      .string();
              RETURN_IF_ERROR(CopySafeCompanionAsset(
                  src_root, dst_root, sibling_rel, copied_rel_paths,
                  result.copied_asset_count));
            }
          }
        }
      }

      live_areas[pv->parent_map] = src_it->second;
      replaced_maps.insert(pv->parent_map);
      ++result.previews_imported;
    }

    nlohmann::json new_areas = nlohmann::json::array();
    for (const auto& [map_id, area_json] : live_areas) {
      new_areas.push_back(area_json);
    }
    live_doc["areas"] = std::move(new_areas);

    if (src_doc.is_object() && src_doc.contains("source_components") &&
        src_doc["source_components"].is_array()) {
      nlohmann::json merged_components = nlohmann::json::array();
      if (live_doc.contains("source_components") &&
          live_doc["source_components"].is_array()) {
        for (const auto& comp : live_doc["source_components"]) {
          if (comp.is_object() && comp.contains("parent_map") &&
              comp["parent_map"].is_number_integer()) {
            const int m = comp["parent_map"].get<int>();
            if (replaced_maps.contains(m) || removed_maps.contains(m)) {
              continue;
            }
          }
          merged_components.push_back(comp);
        }
      }
      for (const auto& comp : src_doc["source_components"]) {
        if (comp.is_object() && comp.contains("parent_map") &&
            comp["parent_map"].is_number_integer() &&
            replaced_maps.contains(comp["parent_map"].get<int>())) {
          merged_components.push_back(comp);
        }
      }
      if (!merged_components.empty() ||
          live_doc.contains("source_components")) {
        live_doc["source_components"] = std::move(merged_components);
      }
    }

    RETURN_IF_ERROR(project::WriteProjectFileAtomically(
        target_preview_path.string(), live_doc.dump(2) + "\n", true));
    result.preview_modified = true;
    result.preview_path = target_preview_path.string();

    if (live_project != nullptr &&
        live_project->overworld_graphics_preview.empty() &&
        !live_project->filepath.empty()) {
      const fs::path proj_dir = fs::path(live_project->filepath).parent_path();
      const std::string rel_preview =
          target_preview_path.lexically_relative(proj_dir).generic_string();
      if (!rel_preview.empty() && !rel_preview.starts_with("..")) {
        live_project->overworld_graphics_preview = rel_preview;
        if (options.write_disk && fs::exists(live_project->filepath, ec)) {
          RETURN_IF_ERROR(live_project->UpdateDescriptorKeyOnDisk(
              "files", "overworld_graphics_preview", rel_preview));
        }
      }
    }
  }

  if (live_game_data != nullptr && touches_rom) {
    if (live_project != nullptr) {
      auto layout_or =
          gfx::palette_group_internal::OverworldPaletteLayout::FromOverrides(
              live_project->rom_address_overrides, live_rom->size());
      if (layout_or.ok()) {
        live_game_data->overworld_palette_layout = *layout_or;
      }
    }
    RETURN_IF_ERROR(zelda3::LoadPalettes(*live_rom, *live_game_data));
    RETURN_IF_ERROR(zelda3::LoadGfxGroups(*live_rom, *live_game_data));
  }

  if (editor_to_refresh != nullptr) {
    RETURN_IF_ERROR(editor_to_refresh->Load());
    editor_to_refresh->InvalidateGraphicsCache(-1);
  }

  return result;
}

}  // namespace region_diff

LiveProposalsPanel::~LiveProposalsPanel() {
  ReleaseImages();
  ReleaseRegionDiffBitmaps();
}

void LiveProposalsPanel::ReleaseImages() {
  for (auto& bitmap : images_) {
    if (bitmap)
      gfx::Arena::Get().RetireBitmap(*bitmap);
  }
  images_.clear();
  images_for_.clear();
  enlarged_ = -1;
}

void LiveProposalsPanel::ReleaseRegionDiffBitmaps() {
  if (preview_before_bmp_) {
    gfx::Arena::Get().RetireBitmap(*preview_before_bmp_);
    preview_before_bmp_.reset();
  }
  if (preview_after_bmp_) {
    gfx::Arena::Get().RetireBitmap(*preview_after_bmp_);
    preview_after_bmp_.reset();
  }
  if (preview_diff_bmp_) {
    gfx::Arena::Get().RetireBitmap(*preview_diff_bmp_);
    preview_diff_bmp_.reset();
  }
  preview_map_index_ = -1;
  preview_changed_cells_ = 0;
  preview_def_cells_ = 0;
}

void LiveProposalsPanel::RefreshRegionDiffPreview(OverworldEditor* editor) {
  if (!editor || !editor->rom() || !diff_report_ || selected_changed_map_ < 0 ||
      selected_changed_map_ >=
          static_cast<int>(diff_report_->changed_maps.size())) {
    ReleaseRegionDiffBitmaps();
    return;
  }
  if (preview_map_index_ == selected_changed_map_ && preview_before_bmp_ &&
      preview_after_bmp_) {
    return;
  }

  ReleaseRegionDiffBitmaps();
  auto bitmaps_or = region_diff::BuildMapComparisonBitmaps(
      *editor->rom(), editor->project(), *diff_report_, selected_changed_map_);
  if (!bitmaps_or.ok()) {
    diff_status_message_ = std::string(bitmaps_or.status().message());
    diff_status_is_error_ = true;
    return;
  }

  auto make_tex = [&](const std::vector<uint8_t>& rgba) {
    auto bmp = std::make_unique<gfx::Bitmap>();
    bmp->Create(bitmaps_or->width, bitmaps_or->height, 32, rgba);
    gfx::Arena::Get().QueueTextureCommand(
        gfx::Arena::TextureCommandType::CREATE, bmp.get());
    return bmp;
  };
  preview_before_bmp_ = make_tex(bitmaps_or->live_rgba);
  preview_after_bmp_ = make_tex(bitmaps_or->handoff_rgba);
  preview_diff_bmp_ = make_tex(bitmaps_or->diff_overlay_rgba);
  preview_map_index_ = selected_changed_map_;
  preview_changed_cells_ = bitmaps_or->changed_tile16_cells;
  preview_def_cells_ = bitmaps_or->changed_definition_cells;
}

void LiveProposalsPanel::DrawAttachments(const LiveProposal& proposal) {
  const std::string key = proposal.id + "@" + proposal.packet_sha256;
  if (key != images_for_) {
    ReleaseImages();
    images_for_ = key;
    for (const auto& attachment : proposal.attachments) {
      auto bitmap = std::make_unique<gfx::Bitmap>();
      if (attachment.rgba) {
        bitmap->Create(attachment.width, attachment.height, 32,
                       *attachment.rgba);
        gfx::Arena::Get().QueueTextureCommand(
            gfx::Arena::TextureCommandType::CREATE, bitmap.get());
      }
      images_.push_back(std::move(bitmap));
    }
  }
  if (proposal.attachments.empty())
    return;

  ImGui::SeparatorText(CountLabel(static_cast<int>(proposal.attachments.size()),
                                  "image", "images")
                           .c_str());
  // ImageButton adds frame padding on both sides of the image.
  const float avail = ImGui::GetContentRegionAvail().x -
                      ImGui::GetStyle().FramePadding.x * 2.0f;
  for (size_t i = 0; i < proposal.attachments.size(); ++i) {
    const auto& attachment = proposal.attachments[i];
    const gfx::Bitmap* bitmap = i < images_.size() ? images_[i].get() : nullptr;
    const bool drawable = bitmap && bitmap->texture() && attachment.width > 0 &&
                          attachment.height > 0;
    gui::IdScope attach_scope(static_cast<int>(i));
    // Fit the panel width; never upscale past 2x (pixel art stays crisp
    // enough, and a tiny icon does not fill the panel).
    const float scale =
        drawable ? std::min(avail / attachment.width, 2.0f) : 0.0f;
    if (drawable && scale > 0.0f) {
      const ImVec2 size(std::max(1.0f, attachment.width * scale),
                        std::max(1.0f, attachment.height * scale));
      if (ImGui::ImageButton("##image",
                             (ImTextureID)(intptr_t)bitmap->texture(), size)) {
        enlarged_ = static_cast<int>(i);
        ImGui::OpenPopup("##enlarged");
      }
      if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Click to enlarge (%dx%d)", attachment.width,
                          attachment.height);
    } else if (drawable) {
      ImGui::TextDisabled("Panel too narrow for %s", attachment.path.c_str());
    } else {
      ImGui::TextDisabled("Loading %s...", attachment.path.c_str());
    }
    if (!attachment.caption.empty())
      ImGui::TextWrapped("%s", attachment.caption.c_str());
    else
      ImGui::TextDisabled("%s", attachment.path.c_str());
    if (drawable && enlarged_ == static_cast<int>(i) &&
        ImGui::BeginPopup("##enlarged")) {
      // Integer zoom up to what fits in 80% of the viewport.
      const ImVec2 view = ImGui::GetMainViewport()->Size;
      const float fit = std::min(view.x * 0.8f / attachment.width,
                                 view.y * 0.8f / attachment.height);
      const float zoom = std::max(1.0f, std::floor(std::min(fit, 4.0f)));
      ImGui::Image((ImTextureID)(intptr_t)bitmap->texture(),
                   ImVec2(attachment.width * zoom, attachment.height * zoom));
      ImGui::TextDisabled("%s  %dx%d at %.0fx", attachment.path.c_str(),
                          attachment.width, attachment.height, zoom);
      ImGui::EndPopup();
    }
  }
}

void LiveProposalsPanel::Remember(const std::string& id, int offer_serial,
                                  const absl::Status& status) {
  error_id_ = id;
  error_offer_serial_ = offer_serial;
  error_ = status.ok() ? std::string() : std::string(status.message());
}

void LiveProposalsPanel::Draw(bool* /*p_open*/) {
  auto* editor = CurrentOverworldEditor();
  if (!editor)
    return;

  if (ImGui::BeginTabBar("##live_proposals_tabs")) {
    if (ImGui::BeginTabItem("Inbox")) {
      DrawInboxTab(editor);
      ImGui::EndTabItem();
    }
    if (ImGui::BeginTabItem("Region Diff & Import")) {
      DrawRegionDiffTab(editor);
      ImGui::EndTabItem();
    }
    ImGui::EndTabBar();
  }
}

void LiveProposalsPanel::DrawInboxTab(OverworldEditor* editor) {
  if (editor->is_lyra_preview()) {
    ImGui::TextDisabled("Read-only preview: proposals unavailable");
    return;
  }
  auto& inbox = editor->live_proposals();
  if (inbox.proposals().empty() && !images_for_.empty())
    ReleaseImages();
  // The canvas ghost draws only while the Inbox tab is active.
  inbox.panel_frame = ImGui::GetFrameCount();

  if (inbox.proposals().empty()) {
    ImGui::TextDisabled("No proposals yet.");
    ImGui::TextWrapped(
        "Agents offer proposals with the editor-control command "
        "proposal.offer. Each one previews here before anything changes.");
    return;
  }

  ImGui::Text("%d pending", inbox.PendingCount());
  if (ImGui::BeginListBox("##proposals",
                          ImVec2(-FLT_MIN, ImGui::GetTextLineHeight() * 5))) {
    for (int i = 0; i < static_cast<int>(inbox.proposals().size()); ++i) {
      const auto& proposal = inbox.proposals()[i];
      const std::string label = absl::StrFormat(
          "[%s] %s  (map 0x%02X)##%s", DecisionLabel(proposal.decision),
          proposal.title, proposal.map_id, proposal.id);
      if (ImGui::Selectable(label.c_str(), i == inbox.selected_index()))
        inbox.Select(i);
    }
    ImGui::EndListBox();
  }

  LiveProposal* selected = inbox.Selected();
  if (!selected)
    return;
  const std::string id = selected->id;
  const int serial = selected->offer_serial;
  ImGui::Separator();
  ImGui::TextWrapped("%s", selected->title.c_str());
  if (!selected->author.empty())
    ImGui::TextDisabled("From %s", selected->author.c_str());
  if (!selected->why.empty())
    ImGui::TextWrapped("%s", selected->why.c_str());

  auto classification = editor->ClassifyLiveProposalCells(*selected);
  if (!classification.ok()) {
    ImGui::TextColored(gui::GetErrorColor(), "%s",
                       std::string(classification.status().message()).c_str());
    return;
  }
  const std::vector<int> maps = LiveProposalMaps(*selected);
  std::string map_text;
  for (int map_id : maps)
    map_text +=
        absl::StrFormat("%s0x%02X", map_text.empty() ? "" : " ", map_id);
  if (map_text.empty())
    map_text = absl::StrFormat("0x%02X", selected->map_id);
  ImGui::Text(
      "%s %s: %s", maps.size() > 1 ? "Maps" : "Map", map_text.c_str(),
      CountLabel(static_cast<int>(selected->cells.size()), "cell", "cells")
          .c_str());
  ImGui::SameLine();
  if (ImGui::SmallButton(ICON_MD_CENTER_FOCUS_STRONG " Jump to map"))
    Remember(id, serial, editor->FocusLiveProposal(id));

  int view = static_cast<int>(inbox.view);
  ImGui::RadioButton("Current", &view,
                     static_cast<int>(LiveProposalView::kBefore));
  ImGui::SameLine();
  ImGui::RadioButton("Candidate", &view,
                     static_cast<int>(LiveProposalView::kAfter));
  ImGui::SetItemTooltip("Preview changes that still match the offered cells");
  ImGui::SameLine();
  ImGui::RadioButton("Changes", &view,
                     static_cast<int>(LiveProposalView::kDiff));
  inbox.view = static_cast<LiveProposalView>(view);

  // Per-group counts from the whole-proposal classification.
  struct GroupCounts {
    int cells = 0, ready = 0, conflicts = 0, applied = 0;
  };
  std::vector<GroupCounts> counts(selected->groups.size());
  for (size_t i = 0; i < selected->cells.size(); ++i) {
    auto& c = counts[selected->cells[i].group];
    ++c.cells;
    switch (classification->states[i]) {
      case LiveProposalCellState::kReady:
        ++c.ready;
        break;
      case LiveProposalCellState::kConflict:
        ++c.conflicts;
        break;
      case LiveProposalCellState::kAlreadyApplied:
        ++c.applied;
        break;
    }
  }

  // 1. Groups: one row each, colored like its canvas outline.
  ImGui::SeparatorText(
      CountLabel(static_cast<int>(selected->groups.size()), "group", "groups")
          .c_str());
  int group = inbox.selected_group();
  for (int g = 0; g < static_cast<int>(selected->groups.size()); ++g) {
    const auto& entry = selected->groups[g];
    const auto& c = counts[g];
    gui::IdScope group_scope(g);
    const uint32_t rgba = entry.color_rgba;
    ImGui::ColorButton(
        "##color",
        ImVec4(((rgba >> 24) & 0xFF) / 255.0f, ((rgba >> 16) & 0xFF) / 255.0f,
               ((rgba >> 8) & 0xFF) / 255.0f, 1.0f),
        ImGuiColorEditFlags_NoTooltip | ImGuiColorEditFlags_NoBorder,
        ImVec2(ImGui::GetTextLineHeight(), ImGui::GetTextLineHeight()));
    ImGui::SameLine();
    const std::string row =
        c.cells == 0
            ? absl::StrFormat("[%s] %s  (notes only)",
                              DecisionLabel(entry.decision), entry.label)
            : absl::StrFormat(
                  "[%s] %s  %d ready%s", DecisionLabel(entry.decision),
                  entry.label, c.ready,
                  c.conflicts > 0
                      ? absl::StrFormat(
                            ", %s",
                            CountLabel(c.conflicts, "conflict", "conflicts"))
                      : std::string());
    if (ImGui::Selectable(row.c_str(), g == group)) {
      inbox.SelectGroup(g);
      group = g;
    }
    if (!entry.why.empty())
      ImGui::SetItemTooltip("%s", entry.why.c_str());
  }
  if (group < 0 || group >= static_cast<int>(selected->groups.size()))
    return;

  // 2. The selected group's decision row.
  const auto& current = selected->groups[group];
  const auto& c = counts[group];
  ImGui::SeparatorText(current.label.c_str());
  if (!current.why.empty())
    ImGui::TextWrapped("%s", current.why.c_str());
  if (c.cells > 0) {
    ImGui::TextColored(gui::GetPrimaryVec4(), "%d ready", c.ready);
    ImGui::SameLine();
    ImGui::TextColored(
        gui::GetErrorColor(), "%s",
        CountLabel(c.conflicts, "conflict", "conflicts").c_str());
    ImGui::SameLine();
    ImGui::TextColored(gui::GetSuccessColor(), "%d already applied", c.applied);
    ImGui::SameLine();
  }
  if (ImGui::SmallButton(ICON_MD_CENTER_FOCUS_STRONG " Jump##group"))
    Remember(id, serial, editor->FocusLiveProposal(id, group));

  const bool pending = current.decision == LiveProposalDecision::kPending;
  // Keep each reviewed group intact even if other groups are ready.
  if (pending && c.conflicts) {
    ImGui::TextWrapped(
        "Your edits are preserved. Rebase this group before "
        "accepting it. Other groups can still be reviewed.");
    if (ImGui::SmallButton("Show conflicts in this group"))
      inbox.conflicts_only = true;
  }
  const bool acceptable = !c.conflicts && (c.ready > 0 || c.applied > 0);
  {
    gui::DisabledScope disabled_accept(!pending || !acceptable);
    const std::string accept =
        c.ready > 0 ? absl::StrFormat(ICON_MD_CHECK " Accept %s",
                                      CountLabel(c.ready, "cell", "cells"))
                    : std::string(ICON_MD_CHECK " Accept (already applied)");
    if (ImGui::Button(accept.c_str()))
      Remember(id, serial, editor->AcceptLiveProposal(id, group).status());
    ImGui::SetItemTooltip("Writes this group's ready cells as one undo step");
  }
  if (pending && !acceptable && !c.conflicts) {
    ImGui::SameLine();
    ImGui::TextDisabled(c.cells == 0 ? "Notes only" : "No cell still matches");
  }
  ImGui::SameLine();
  {
    gui::DisabledScope disabled_reject(!pending);
    if (ImGui::Button(ICON_MD_CLOSE " Reject")) {
      const auto status = editor->RejectLiveProposal(id, comment_, group);
      Remember(id, serial, status);
      if (status.ok())  // keep the comment for a retry
        comment_[0] = '\0';
    }
  }
  // After Accept the person may touch up the area; this reports what they
  // changed (Save reports it too).
  if (current.decision == LiveProposalDecision::kAccepted &&
      !current.adjust_baseline.empty()) {
    ImGui::SameLine();
    if (ImGui::Button(ICON_MD_DONE_ALL " Done adjusting")) {
      Remember(
          id, serial,
          editor->RecordLiveProposalAdjustments(id, group, "done_adjusting")
              .status());
    }
    ImGui::SetItemTooltip(
        "Tell the agent which cells you changed around this group");
  }

  // A comment on the selected cell when one of this group's cells is
  // selected, else on the whole group.
  std::optional<LiveProposalCellRef> comment_cell;
  if (const auto cell_index = inbox.selected_cell();
      cell_index && *cell_index < selected->cells.size() &&
      selected->cells[*cell_index].group == group) {
    const auto& cell = selected->cells[*cell_index];
    comment_cell = LiveProposalCellRef{cell.map_id, cell.x, cell.y};
  }
  ImGui::InputTextWithHint(
      "##comment",
      comment_cell ? "Comment on the selected cell" : "Comment on this group",
      comment_, sizeof(comment_));
  ImGui::SameLine();
  {
    gui::DisabledScope disabled_comment(comment_[0] == '\0');
    if (ImGui::Button(ICON_MD_SEND " Send")) {
      const auto status =
          editor->CommentLiveProposal(id, comment_, group, comment_cell);
      Remember(id, serial, status);
      if (status.ok())
        comment_[0] = '\0';
    }
  }

  // 3. The group's cells, for reviewing one at a time.
  std::vector<int> rows;
  for (int i = 0; i < static_cast<int>(selected->cells.size()); ++i) {
    if (selected->cells[i].group != group)
      continue;
    if (inbox.conflicts_only &&
        classification->states[i] != LiveProposalCellState::kConflict)
      continue;
    rows.push_back(i);
  }
  if (c.cells > 0 &&
      ImGui::TreeNodeEx(
          absl::StrFormat("Cells (%d)###cells", c.cells).c_str())) {
    ImGui::Checkbox("Conflicts only", &inbox.conflicts_only);
    const float shown = std::min<size_t>(std::max<size_t>(rows.size(), 1), 6);
    if (ImGui::BeginChild(
            "##review_cells",
            ImVec2(0, shown * ImGui::GetTextLineHeightWithSpacing() +
                          2 * ImGui::GetStyle().WindowPadding.y),
            ImGuiChildFlags_Borders)) {
      if (rows.empty())
        ImGui::TextDisabled("No conflicts in this group");
      ImGuiListClipper clipper;
      clipper.Begin(static_cast<int>(rows.size()));
      while (clipper.Step()) {
        for (int r = clipper.DisplayStart; r < clipper.DisplayEnd; ++r) {
          const int i = rows[r];
          const auto& cell = selected->cells[i];
          const auto state = classification->states[i];
          std::string label = absl::StrFormat(
              "%s(%02d, %02d)   $%03X → $%03X",
              maps.size() > 1 ? absl::StrFormat("0x%02X ", cell.map_id)
                              : std::string(),
              cell.x, cell.y, cell.expected, cell.proposed);
          if (state == LiveProposalCellState::kConflict)
            label += "   Conflict";
          label += absl::StrFormat("##cell%d", i);
          if (ImGui::Selectable(label.c_str(), inbox.selected_cell() == i))
            Remember(id, serial, editor->FocusSelectedLiveProposalCell(i));
          if (state == LiveProposalCellState::kConflict &&
              ImGui::IsItemHovered()) {
            const auto& conflicts = classification->conflict_cells;
            auto conflict = std::find_if(
                conflicts.begin(), conflicts.end(), [&](const auto& candidate) {
                  return candidate.map_id == cell.map_id &&
                         candidate.x == cell.x && candidate.y == cell.y;
                });
            if (conflict != conflicts.end())
              ImGui::SetTooltip("Map currently holds $%03X", conflict->found);
          }
        }
      }
    }
    ImGui::EndChild();
    ImGui::TreePop();
  }

  // 4. Notes: context drawn on the canvas, never applied.
  int note_count = 0;
  for (const auto& note : selected->notes) {
    if (note.group == group || note.group < 0)
      ++note_count;
  }
  if (note_count > 0 &&
      ImGui::TreeNodeEx(
          absl::StrFormat("Notes (%d)###notes", note_count).c_str(),
          ImGuiTreeNodeFlags_DefaultOpen)) {
    ImGui::TextDisabled("Drawn on the map only; Accept never writes them.");
    for (const auto& note : selected->notes) {
      if (note.group != group && note.group >= 0)
        continue;
      const char* type = note.type == ProposalShapeType::kPath    ? "path"
                         : note.type == ProposalShapeType::kActor ? "actor"
                         : note.type == ProposalShapeType::kRect  ? "rect"
                                                                  : "marker";
      // Labels are review sentences; wrap them instead of widening the panel.
      ImGui::Bullet();
      ImGui::TextWrapped("%s on 0x%02X%s%s", type, note.map_id,
                         note.label.empty() ? "" : ": ", note.label.c_str());
    }
    ImGui::TreePop();
  }

  // Re-fetch: a button above may have changed the result text.
  // An error belongs to one offer; a re-offer of the same id starts clean.
  const LiveProposal* now = inbox.Find(id);
  const bool failed = !error_.empty() && error_id_ == id && now &&
                      error_offer_serial_ == now->offer_serial;
  if (now && !now->last_result.empty() && !failed)
    ImGui::TextWrapped("%s", now->last_result.c_str());
  if (failed) {
    {
      gui::StyleColorGuard error_guard(ImGuiCol_Text, gui::GetErrorColor());
      ImGui::TextWrapped("%s", error_.c_str());
    }
    ImGui::TextDisabled("Nothing changed. Fix the cause, then try again.");
  }

  if (now)
    DrawAttachments(*now);
}

void LiveProposalsPanel::DrawRegionDiffTab(OverworldEditor* editor) {
  if (!editor->rom() || !editor->rom()->is_loaded()) {
    ImGui::TextDisabled("Load a ROM or project to compare handoff bundles.");
    return;
  }

  const std::string cur_key =
      (editor->project() && !editor->project()->filepath.empty())
          ? editor->project()->filepath
          : editor->rom()->filename();
  if (!discovery_initialized_ || discovery_project_key_ != cur_key) {
    discovered_sources_ =
        region_diff::DiscoverHandoffSources(editor->project(), editor->rom());
    discovery_project_key_ = cur_key;
    discovery_initialized_ = true;
  }

  auto run_compare = [&](const std::string& path) {
    ReleaseRegionDiffBitmaps();
    selected_changed_map_ = -1;
    diff_status_message_.clear();
    diff_status_is_error_ = false;
    auto rep_or =
        region_diff::ComputeRegionDiff(*editor->rom(), editor->project(), path);
    if (!rep_or.ok()) {
      diff_report_.reset();
      diff_status_message_ = std::string(rep_or.status().message());
      diff_status_is_error_ = true;
      return;
    }
    diff_report_ =
        std::make_unique<region_diff::RegionDiffReport>(std::move(*rep_or));
    if (!diff_report_->changed_maps.empty()) {
      selected_changed_map_ = 0;
    }
  };

  ImGui::SeparatorText("Handoff Source");
  ImGui::SetNextItemWidth(
      std::max(120.0f, ImGui::GetContentRegionAvail().x - 155.0f));
  const bool submitted = ImGui::InputTextWithHint(
      "##handoff_source", "Handoff .yaze, .yazeproj, or .sfc ROM", source_path_,
      sizeof(source_path_), ImGuiInputTextFlags_EnterReturnsTrue);
  ImGui::SameLine();
  if (ImGui::Button("Browse...")) {
    util::FileDialogOptions opts;
    opts.filters = {{"Yaze Project / SNES ROM", "yaze,sfc,smc"},
                    {"All Files", "*"}};
    const std::string picked =
        util::FileDialogWrapper::ShowOpenFileDialog(opts);
    if (!picked.empty()) {
      std::snprintf(source_path_, sizeof(source_path_), "%s", picked.c_str());
      run_compare(source_path_);
    }
  }
  ImGui::SameLine();
  {
    gui::DisabledScope no_src(source_path_[0] == '\0');
    gui::StyleColorGuard btn_guard(ImGuiCol_Button, gui::GetPrimaryVec4());
    if (ImGui::Button("Compare") || (submitted && source_path_[0] != '\0')) {
      run_compare(source_path_);
    }
  }

  if (!discovered_sources_.empty()) {
    if (ImGui::TreeNodeEx(
            absl::StrFormat("Quick-Pick Discovered (%zu)###quick_pick",
                            discovered_sources_.size())
                .c_str(),
            ImGuiTreeNodeFlags_DefaultOpen)) {
      if (ImGui::SmallButton(ICON_MD_REFRESH " Refresh")) {
        discovered_sources_ = region_diff::DiscoverHandoffSources(
            editor->project(), editor->rom());
      }
      const float max_x =
          ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
      for (size_t i = 0; i < discovered_sources_.size(); ++i) {
        const auto& cand = discovered_sources_[i];
        gui::IdScope cand_scope(static_cast<int>(i));
        if (ImGui::SmallButton(cand.label.c_str())) {
          std::snprintf(source_path_, sizeof(source_path_), "%s",
                        cand.path.c_str());
          run_compare(cand.path);
        }
        if (ImGui::IsItemHovered()) {
          ImGui::SetTooltip("%s%s%s", cand.path.c_str(),
                            cand.modified_hint.empty() ? "" : "\nModified: ",
                            cand.modified_hint.c_str());
        }
        if (i + 1 < discovered_sources_.size()) {
          const float next_x =
              ImGui::GetItemRectMax().x + ImGui::GetStyle().ItemSpacing.x +
              ImGui::CalcTextSize(discovered_sources_[i + 1].label.c_str()).x +
              ImGui::GetStyle().FramePadding.x * 2.0f;
          if (next_x < max_x) {
            ImGui::SameLine();
          }
        }
      }
      ImGui::TreePop();
    }
  } else {
    if (ImGui::SmallButton(ICON_MD_REFRESH " Scan for handoffs")) {
      discovered_sources_ =
          region_diff::DiscoverHandoffSources(editor->project(), editor->rom());
    }
    ImGui::SameLine();
    ImGui::TextDisabled("No sibling Work.yazeproj bundles discovered.");
  }

  if (!diff_status_message_.empty()) {
    gui::StyleColorGuard msg_guard(ImGuiCol_Text, diff_status_is_error_
                                                      ? gui::GetErrorColor()
                                                      : gui::GetSuccessColor());
    ImGui::TextWrapped("%s", diff_status_message_.c_str());
  }

  if (last_import_result_.has_value()) {
    gui::StyleColorGuard ok_guard(ImGuiCol_Text, gui::GetSuccessColor());
    ImGui::TextWrapped(
        "Imported %d map(s), %d palette(s), %d preview(s)%s.",
        last_import_result_->maps_imported,
        last_import_result_->palettes_imported,
        last_import_result_->previews_imported,
        last_import_result_->crc_resealed ? " (OOSOW192 CRCs resealed)" : "");
    if (!last_import_result_->backup_path.empty()) {
      ImGui::TextDisabled("Backup: %s",
                          last_import_result_->backup_path.c_str());
    }
    if (last_import_result_->project_hash_updated &&
        !last_import_result_->new_rom_sha1.empty()) {
      ImGui::TextDisabled(
          "Updated expected_hash: %s",
          last_import_result_->new_rom_sha1.substr(0, 12).c_str());
    }
    for (const auto& w : last_import_result_->warnings) {
      gui::StyleColorGuard warn_guard(ImGuiCol_Text, gui::GetWarningColor());
      ImGui::TextWrapped("Note: %s", w.c_str());
    }
  }

  if (!diff_report_) {
    return;
  }

  ImGui::Separator();
  ImGui::TextColored(gui::GetPrimaryVec4(), "%s  vs  %s",
                     diff_report_->live_label.c_str(),
                     diff_report_->handoff_label.c_str());
  ImGui::TextDisabled("%zu maps · %zu palettes/sets · %zu preview entries",
                      diff_report_->changed_maps.size(),
                      diff_report_->changed_palettes.size(),
                      diff_report_->changed_previews.size());

  if (diff_report_->changed_maps.empty() &&
      diff_report_->changed_palettes.empty() &&
      diff_report_->changed_previews.empty()) {
    ImGui::TextColored(gui::GetSuccessColor(),
                       "Live and handoff match across maps, palettes, and "
                       "preview-v1.json.");
    return;
  }

  // Visual Before / After Preview for the selected changed map.
  if (!diff_report_->changed_maps.empty()) {
    if (selected_changed_map_ < 0 ||
        selected_changed_map_ >=
            static_cast<int>(diff_report_->changed_maps.size())) {
      selected_changed_map_ = 0;
    }
    const auto& sel_map = diff_report_->changed_maps[selected_changed_map_];
    ImGui::SeparatorText(absl::StrFormat("Visual Comparison: 0x%02X %s",
                                         sel_map.map_id, sel_map.name)
                             .c_str());
    ImGui::TextColored(gui::GetPrimaryVec4(), "%d/1024 changed cells%s",
                       sel_map.changed_tile16_cells,
                       sel_map.changed_definition_cells > 0
                           ? absl::StrFormat(" (+%d def cells)",
                                             sel_map.changed_definition_cells)
                                 .c_str()
                           : "");
    ImGui::SameLine();
    ImGui::Checkbox("Diff overlay", &show_diff_overlay_);
    ImGui::SameLine();
    if (ImGui::SmallButton(ICON_MD_CENTER_FOCUS_STRONG " Jump")) {
      editor->JumpToMap(sel_map.map_id);
    }

    RefreshRegionDiffPreview(editor);
    const bool ready = preview_before_bmp_ && preview_after_bmp_ &&
                       preview_before_bmp_->texture() &&
                       preview_after_bmp_->texture();
    if (ready) {
      const float col_gap = ImGui::GetStyle().ItemSpacing.x;
      const float thumb_side = std::max(
          96.0f, std::min(256.0f,
                          (ImGui::GetContentRegionAvail().x - col_gap) * 0.5f));
      const ImVec2 thumb_size(thumb_side, thumb_side);
      const bool has_overlay = show_diff_overlay_ && preview_diff_bmp_ &&
                               preview_diff_bmp_->texture();

      auto draw_side = [&](const char* heading, const gfx::Bitmap* bmp) {
        ImGui::BeginGroup();
        ImGui::TextDisabled("%s", heading);
        ImDrawList* dl = ImGui::GetWindowDrawList();
        {
          gui::ScopedNearestSampling nearest(dl);
          ImGui::Image((ImTextureID)(intptr_t)bmp->texture(), thumb_size);
          if (has_overlay) {
            const ImVec2 p0 = ImGui::GetItemRectMin();
            const ImVec2 p1 = ImGui::GetItemRectMax();
            dl->AddImage((ImTextureID)(intptr_t)preview_diff_bmp_->texture(),
                         p0, p1);
          }
        }
        ImGui::EndGroup();
      };

      draw_side("Live (Before)", preview_before_bmp_.get());
      ImGui::SameLine();
      draw_side("Handoff (After)", preview_after_bmp_.get());
    } else {
      ImGui::TextDisabled("Rendering map preview textures...");
    }
  }

  // Helper for section All/None selection buttons.
  auto draw_select_controls = [&](const char* id_suffix, auto& items) {
    ImGui::SameLine();
    if (ImGui::SmallButton(absl::StrFormat("All##%s", id_suffix).c_str())) {
      for (auto& item : items)
        item.selected = true;
    }
    ImGui::SameLine();
    if (ImGui::SmallButton(absl::StrFormat("None##%s", id_suffix).c_str())) {
      for (auto& item : items)
        item.selected = false;
    }
  };

  // 1. Changed Overworld Maps (0x00..0xBF).
  if (!diff_report_->changed_maps.empty() &&
      ImGui::TreeNodeEx(
          absl::StrFormat("Changed Overworld Maps (%zu)###rd_maps",
                          diff_report_->changed_maps.size())
              .c_str(),
          ImGuiTreeNodeFlags_DefaultOpen)) {
    draw_select_controls("maps", diff_report_->changed_maps);
    const float child_h =
        std::min<float>(6.0f,
                        static_cast<float>(diff_report_->changed_maps.size())) *
            ImGui::GetTextLineHeightWithSpacing() +
        ImGui::GetStyle().WindowPadding.y * 2.0f;
    if (ImGui::BeginChild("##rd_maps_list", ImVec2(0, child_h),
                          ImGuiChildFlags_Borders)) {
      for (int i = 0; i < static_cast<int>(diff_report_->changed_maps.size());
           ++i) {
        auto& cm = diff_report_->changed_maps[i];
        gui::IdScope row_scope(i);
        ImGui::Checkbox("##chk", &cm.selected);
        ImGui::SameLine();
        std::string row_label =
            absl::StrFormat("0x%02X %s — %d/1024 cells%s", cm.map_id, cm.name,
                            cm.changed_tile16_cells,
                            cm.has_page_tile16_diff ? " [page16]" : "");
        if (ImGui::Selectable(row_label.c_str(), selected_changed_map_ == i)) {
          selected_changed_map_ = i;
        }
        if (ImGui::IsItemHovered() && (cm.live_pal_set != cm.handoff_pal_set ||
                                       cm.changed_definition_cells > 0)) {
          ImGui::SetTooltip(
              "Live PalSet 0x%02X -> Handoff PalSet 0x%02X\nDef diffs: %d "
              "cells",
              cm.live_pal_set, cm.handoff_pal_set, cm.changed_definition_cells);
        }
      }
    }
    ImGui::EndChild();
    ImGui::TreePop();
  }

  // 2. Changed Palettes / PalSets.
  if (!diff_report_->changed_palettes.empty() &&
      ImGui::TreeNodeEx(
          absl::StrFormat("Changed Palettes & PalSets (%zu)###rd_pals",
                          diff_report_->changed_palettes.size())
              .c_str(),
          ImGuiTreeNodeFlags_DefaultOpen)) {
    draw_select_controls("pals", diff_report_->changed_palettes);
    const float child_h =
        std::min<float>(
            6.0f, static_cast<float>(diff_report_->changed_palettes.size())) *
            ImGui::GetTextLineHeightWithSpacing() +
        ImGui::GetStyle().WindowPadding.y * 2.0f;
    if (ImGui::BeginChild("##rd_pals_list", ImVec2(0, child_h),
                          ImGuiChildFlags_Borders)) {
      for (int i = 0;
           i < static_cast<int>(diff_report_->changed_palettes.size()); ++i) {
        auto& pal = diff_report_->changed_palettes[i];
        gui::IdScope row_scope(i);
        ImGui::Checkbox(absl::StrFormat("%s##pal", pal.label).c_str(),
                        &pal.selected);
        if (ImGui::IsItemHovered() && !pal.detail.empty()) {
          ImGui::SetTooltip("%s", pal.detail.c_str());
        }
      }
    }
    ImGui::EndChild();
    ImGui::TreePop();
  }

  // 3. Changed preview-v1.json entries.
  if (!diff_report_->changed_previews.empty() &&
      ImGui::TreeNodeEx(
          absl::StrFormat("Changed preview-v1.json (%zu)###rd_prev",
                          diff_report_->changed_previews.size())
              .c_str(),
          ImGuiTreeNodeFlags_DefaultOpen)) {
    draw_select_controls("prev", diff_report_->changed_previews);
    const float child_h =
        std::min<float>(
            5.0f, static_cast<float>(diff_report_->changed_previews.size())) *
            ImGui::GetTextLineHeightWithSpacing() +
        ImGui::GetStyle().WindowPadding.y * 2.0f;
    if (ImGui::BeginChild("##rd_prev_list", ImVec2(0, child_h),
                          ImGuiChildFlags_Borders)) {
      for (int i = 0;
           i < static_cast<int>(diff_report_->changed_previews.size()); ++i) {
        auto& pv = diff_report_->changed_previews[i];
        gui::IdScope row_scope(i);
        const char* tag =
            pv.status == region_diff::PreviewChangeStatus::kAdded     ? "+"
            : pv.status == region_diff::PreviewChangeStatus::kRemoved ? "-"
                                                                      : "~";
        ImGui::Checkbox(
            absl::StrFormat("[%s] 0x%02X %s (%d DMA%s)##pv", tag, pv.parent_map,
                            pv.label, pv.transfer_count,
                            pv.has_metadata ? ", meta" : "")
                .c_str(),
            &pv.selected);
        if (ImGui::IsItemHovered()) {
          std::string tip;
          for (const auto& a : pv.asset_paths) {
            tip += a + "\n";
          }
          if (!pv.metadata_path.empty()) {
            tip += "metadata: " + pv.metadata_path;
          }
          if (!tip.empty()) {
            ImGui::SetTooltip("%s", tip.c_str());
          }
        }
      }
    }
    ImGui::EndChild();
    ImGui::TreePop();
  }

  // Cherry-pick import bar.
  int sel_maps = 0;
  for (const auto& cm : diff_report_->changed_maps)
    sel_maps += cm.selected ? 1 : 0;
  int sel_pals = 0;
  for (const auto& pal : diff_report_->changed_palettes)
    sel_pals += pal.selected ? 1 : 0;
  int sel_prevs = 0;
  for (const auto& pv : diff_report_->changed_previews)
    sel_prevs += pv.selected ? 1 : 0;
  const int total_sel = sel_maps + sel_pals + sel_prevs;

  ImGui::Separator();
  ImGui::TextDisabled("Selected: %d maps · %d palettes · %d previews", sel_maps,
                      sel_pals, sel_prevs);
  {
    gui::DisabledScope none_selected(total_sel == 0);
    gui::StyleColorGuard import_guard(ImGuiCol_Button, gui::GetPrimaryVec4());
    if (ImGui::Button(ICON_MD_DOWNLOAD " Import Selected into Live")) {
      const std::string src_to_recheck = diff_report_->source_input_path;
      auto res_or = region_diff::ApplyCherryPickImport(
          editor->rom(), editor->project(), editor->game_data(), editor,
          *diff_report_, {});
      if (!res_or.ok()) {
        diff_status_message_ = std::string(res_or.status().message());
        diff_status_is_error_ = true;
      } else {
        last_import_result_ = std::move(*res_or);
        diff_status_message_.clear();
        diff_status_is_error_ = false;
        run_compare(src_to_recheck);
      }
    }
  }
  if (total_sel > 0) {
    ImGui::SetItemTooltip(
        "Creates a timestamped backup in backups/ before writing checked "
        "items");
  }
}

REGISTER_PANEL(LiveProposalsPanel);

}  // namespace yaze::editor
