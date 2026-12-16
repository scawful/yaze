#include "zelda3/dungeon/door_stamp_audit.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_split.h"
#include "nlohmann/json.hpp"
#include "rom/rom.h"
#include "util/macro.h"
#include "zelda3/dungeon/door_frame_word.h"
#include "zelda3/dungeon/door_types.h"
#include "zelda3/dungeon/dungeon_rom_addresses.h"
#include "zelda3/dungeon/dungeon_room_layout.h"
#include "zelda3/dungeon/dungeon_tile_patterns.h"
#include "zelda3/dungeon/dungeon_wall_kit_metadata.h"
#include "zelda3/dungeon/project_wall_kit_resolver.h"
#include "zelda3/dungeon/room.h"

namespace yaze::zelda3 {

namespace {
namespace fs = std::filesystem;
using Json = nlohmann::json;

constexpr uint16_t kFloorSampleWord = kDoorFrameSampleFloor;
constexpr uint16_t kTileHFlipBit = 0x4000;
constexpr uint16_t kTileVFlipBit = 0x8000;
constexpr uint16_t kTilePriorityBit = 0x2000;
constexpr uint16_t kTileIdMask = 0x03FF;

struct StampGrid {
  std::string name;
  int cols = 0;
  int rows = 0;
  std::vector<uint16_t> words;  // row-major: rows * cols

  uint16_t At(int r, int c) const { return words[r * cols + c]; }
};

struct CompanionAsmData {
  fs::path path;
  std::string lookup_label;
  std::map<std::string, std::vector<uint16_t>> stamps;
  std::map<uint16_t, std::string> lookup_entries;
  std::vector<std::pair<std::string, std::string>> parse_issues;
};

struct DoorFramesDocumentData {
  std::string kit;
  fs::path json_path;
  std::string expected_lookup_symbol;
  int format_version = 0;
  std::string floor_word;
  std::optional<std::string> south_fancy_exit_stamp;
  std::optional<std::pair<int, int>> south_fancy_exit_size;
  std::vector<std::string> special_n_stamps;
  std::map<uint16_t, std::string> native_patterns;
  std::map<std::string, StampGrid> stamps;
};

absl::StatusOr<std::string> ReadFileText(const fs::path& path) {
  std::ifstream input(path, std::ios::binary);
  if (!input) {
    return absl::NotFoundError("Cannot open file " + path.string());
  }
  std::string text{std::istreambuf_iterator<char>(input), {}};
  if (input.bad()) {
    return absl::DataLossError("Failed reading file " + path.string());
  }
  return text;
}

absl::StatusOr<uint16_t> ParseHexWord(std::string_view text,
                                      std::string_view context) {
  std::string_view token = absl::StripAsciiWhitespace(text);
  if (token.starts_with("$")) {
    token.remove_prefix(1);
  } else if (token.starts_with("0x") || token.starts_with("0X")) {
    token.remove_prefix(2);
  }
  if (token.empty() || token.size() > 4) {
    return absl::DataLossError(
        absl::StrFormat("Invalid hex word '%s' in %s", text, context));
  }
  uint16_t value = 0;
  const auto [end, ec] =
      std::from_chars(token.data(), token.data() + token.size(), value, 16);
  if (ec != std::errc() || end != token.data() + token.size()) {
    return absl::DataLossError(
        absl::StrFormat("Invalid hex word '%s' in %s", text, context));
  }
  return value;
}

absl::StatusOr<uint16_t> ParseHexWordJson(const Json& val,
                                          std::string_view context) {
  if (val.is_number_integer() || val.is_number_unsigned()) {
    const int64_t num = val.get<int64_t>();
    if (num >= 0 && num <= 0xFFFF) {
      return static_cast<uint16_t>(num);
    }
    return absl::DataLossError(absl::StrFormat(
        "Out-of-range word %lld in %s", static_cast<long long>(num), context));
  }
  if (val.is_string()) {
    return ParseHexWord(val.get_ref<const std::string&>(), context);
  }
  return absl::DataLossError(
      absl::StrFormat("Expected hex word in %s", context));
}

absl::StatusOr<fs::path> ResolveSafeSubpath(const fs::path& root,
                                            std::string_view rel_text) {
  const fs::path rel(rel_text);
  if (rel.empty() || rel.is_absolute()) {
    return absl::InvalidArgumentError(
        absl::StrFormat("Path must be relative: '%s'", rel_text));
  }
  for (const auto& part : rel) {
    if (part == "..") {
      return absl::InvalidArgumentError(
          absl::StrFormat("Path cannot escape root: '%s'", rel_text));
    }
  }
  return root / rel;
}

bool HasNonNull(const Json& obj, const char* key) {
  return obj.is_object() && obj.contains(key) && !obj.at(key).is_null();
}

void RecordFinding(DoorStampKitAuditReport* report,
                   DoorStampAuditSeverity severity, std::string check,
                   std::string stamp, std::string message,
                   std::optional<int> room_id = std::nullopt,
                   std::optional<uint16_t> native_offset = std::nullopt,
                   std::optional<int> row = std::nullopt,
                   std::optional<int> col = std::nullopt,
                   std::optional<uint16_t> expected_word = std::nullopt,
                   std::optional<uint16_t> actual_word = std::nullopt) {
  switch (severity) {
    case DoorStampAuditSeverity::kError:
      ++report->error_count;
      break;
    case DoorStampAuditSeverity::kWarning:
      ++report->warning_count;
      break;
    case DoorStampAuditSeverity::kInfo:
      ++report->info_count;
      break;
  }
  report->findings.push_back({
      .severity = severity,
      .check = std::move(check),
      .kit = report->kit,
      .stamp = std::move(stamp),
      .message = std::move(message),
      .room_id = room_id,
      .native_offset = native_offset,
      .row = row,
      .col = col,
      .expected_word = expected_word,
      .actual_word = actual_word,
  });
}

enum class StampFace { kNorth, kSouth, kWest, kEast, kGrandExitS, kUnknown };

StampFace DetectStampFace(std::string_view name,
                          const std::optional<std::string>& grand_exit_name) {
  if (grand_exit_name.has_value() && name == *grand_exit_name) {
    return StampFace::kGrandExitS;
  }
  if (absl::EndsWith(name, "_Grandexit_S") ||
      absl::EndsWith(name, "_GrandExit_S") ||
      absl::StrContains(name, "Grandexit")) {
    return StampFace::kGrandExitS;
  }
  if (absl::EndsWith(name, "_N"))
    return StampFace::kNorth;
  if (absl::EndsWith(name, "_S"))
    return StampFace::kSouth;
  if (absl::EndsWith(name, "_W"))
    return StampFace::kWest;
  if (absl::EndsWith(name, "_E"))
    return StampFace::kEast;
  return StampFace::kUnknown;
}

std::pair<int, int> ExpectedDimensions(const StampFace face,
                                       const DoorFramesDocumentData& doc,
                                       std::string_view name) {
  switch (face) {
    case StampFace::kNorth:
    case StampFace::kSouth:
      return {6, 4};
    case StampFace::kWest:
    case StampFace::kEast:
      return {4, 6};
    case StampFace::kGrandExitS:
      if (doc.south_fancy_exit_size.has_value() &&
          doc.south_fancy_exit_stamp.has_value() &&
          name == *doc.south_fancy_exit_stamp) {
        return *doc.south_fancy_exit_size;
      }
      return {10, 6};
    case StampFace::kUnknown:
      return {0, 0};
  }
  return {0, 0};
}

std::string StripOptionalNamespacePrefix(std::string_view symbol) {
  constexpr std::string_view kOraclePrefix = "Oracle_";
  if (absl::StartsWith(symbol, kOraclePrefix)) {
    return std::string(symbol.substr(kOraclePrefix.size()));
  }
  return std::string(symbol);
}

std::string ExtractKindStem(std::string_view stamp_name) {
  // e.g. "LwHouseArt_Passage_N" -> stem_with_ns "LwHouseArt_Passage", role "Passage"
  if (stamp_name.size() < 3)
    return "";
  std::string_view base = stamp_name.substr(0, stamp_name.size() - 2);
  const size_t pos = base.rfind('_');
  if (pos == std::string_view::npos)
    return std::string(base);
  return std::string(base.substr(pos + 1));
}

bool IsStatePlugStamp(std::string_view kind) {
  const std::string lower = absl::AsciiStrToLower(kind);
  return lower == "key" || lower == "shutter" || lower == "bigkey" ||
         lower == "steelshutter" || lower == "movingkey" ||
         lower == "movingshutter" || lower == "sealed" || lower == "blasted" ||
         lower == "cracked";
}

bool IsCrackedOrSealedStamp(std::string_view kind) {
  const std::string lower = absl::AsciiStrToLower(kind);
  return lower == "cracked" || lower == "sealed" || lower == "blasted";
}

bool IsTransitionWingState(std::string_view kind) {
  const std::string lower = absl::AsciiStrToLower(kind);
  return lower == "passage" || lower == "key" || lower == "shutter" ||
         lower == "bigkey" || lower == "steelshutter" || lower == "movingkey" ||
         lower == "movingshutter";
}

// Parse companion *_door_patterns.asm files in the same directory as the JSON.
std::optional<CompanionAsmData> LoadCompanionAsm(
    const fs::path& json_path, const std::string& expected_lookup_symbol) {
  const fs::path dir = json_path.parent_path();
  std::error_code ec;
  if (!fs::is_directory(dir, ec)) {
    return std::nullopt;
  }
  const std::string local_expected =
      StripOptionalNamespacePrefix(expected_lookup_symbol);

  std::vector<CompanionAsmData> candidates;
  std::vector<fs::path> asm_files;
  for (fs::directory_iterator it(dir, ec), end; !ec && it != end;
       it.increment(ec)) {
    if (it->is_regular_file(ec) && it->path().extension() == ".asm") {
      asm_files.push_back(it->path());
    }
  }
  std::sort(asm_files.begin(), asm_files.end());

  for (const auto& asm_path : asm_files) {
    auto text_or = ReadFileText(asm_path);
    if (!text_or.ok())
      continue;

    CompanionAsmData data;
    data.path = asm_path;
    std::string current_label;
    bool in_lookup = false;

    for (absl::string_view raw_line : absl::StrSplit(*text_or, '\n')) {
      auto line =
          absl::StripAsciiWhitespace(raw_line.substr(0, raw_line.find(';')));
      if (line.empty())
        continue;

      if (line.back() == ':') {
        current_label = std::string(line.substr(0, line.size() - 1));
        in_lookup =
            (!local_expected.empty() && current_label == local_expected) ||
            (local_expected.empty() &&
             absl::EndsWith(absl::AsciiStrToLower(current_label),
                            "patternlookup"));
        if (in_lookup) {
          data.lookup_label = current_label;
        }
        continue;
      }

      if (current_label.empty())
        continue;

      if (!absl::StartsWith(line, "dw ") && !absl::StartsWith(line, "dw\t")) {
        // Directive such as assert/pullpc ends active label data.
        current_label.clear();
        in_lookup = false;
        continue;
      }

      const absl::string_view rhs = absl::StripAsciiWhitespace(line.substr(2));
      if (in_lookup) {
        std::vector<absl::string_view> parts =
            absl::StrSplit(rhs, ',', absl::SkipWhitespace());
        if (parts.size() == 1 &&
            absl::AsciiStrToUpper(absl::StripAsciiWhitespace(parts[0])) ==
                "$FFFF") {
          in_lookup = false;
          current_label.clear();
          continue;
        }
        if (parts.size() == 2) {
          auto off_or =
              ParseHexWord(absl::StripAsciiWhitespace(parts[0]), current_label);
          std::string target(absl::StripAsciiWhitespace(parts[1]));
          if (!off_or.ok()) {
            data.parse_issues.emplace_back(
                current_label,
                absl::StrFormat("Malformed lookup offset '%s'", parts[0]));
          } else {
            data.lookup_entries[*off_or] = std::move(target);
          }
        } else {
          data.parse_issues.emplace_back(
              current_label,
              absl::StrFormat("Unexpected lookup row '%s'", line));
        }
        continue;
      }

      auto& vec = data.stamps[current_label];
      for (absl::string_view tok_raw : absl::StrSplit(rhs, ',')) {
        const auto tok = absl::StripAsciiWhitespace(tok_raw);
        if (tok.empty())
          continue;
        auto word_or = ParseHexWord(tok, current_label);
        if (!word_or.ok()) {
          data.parse_issues.emplace_back(
              current_label, absl::StrFormat("Non-literal word '%s' in %s", tok,
                                             current_label));
        } else {
          vec.push_back(*word_or);
        }
      }
    }

    // Check if this ASM file matched the expected lookup label cleanly.
    if (!local_expected.empty() && data.lookup_label == local_expected) {
      return data;
    }
    if (!data.stamps.empty() || !data.lookup_entries.empty()) {
      candidates.push_back(std::move(data));
    }
  }

  if (!candidates.empty()) {
    return std::move(candidates.front());
  }
  return std::nullopt;
}

absl::StatusOr<DoorFramesDocumentData> LoadKitDoorFrames(
    const fs::path& code_folder, const fs::path& kits_dir,
    const std::string& kit_name) {
  const fs::path kit_path = kits_dir / (kit_name + ".kit.json");
  ASSIGN_OR_RETURN(const auto kit_text, ReadFileText(kit_path));
  const auto kit_json = Json::parse(kit_text, nullptr, false);
  if (kit_json.is_discarded() || !kit_json.is_object()) {
    return absl::DataLossError("Malformed kit JSON: " + kit_path.string());
  }
  if (!HasNonNull(kit_json, "door_frames") ||
      !kit_json.at("door_frames").is_object()) {
    return absl::NotFoundError("Kit has no door_frames");
  }
  const auto& binding = kit_json.at("door_frames");

  DoorFramesDocumentData out;
  out.kit = kit_name;
  if (HasNonNull(binding, "pattern_lookup") &&
      binding.at("pattern_lookup").is_string()) {
    out.expected_lookup_symbol =
        binding.at("pattern_lookup").get<std::string>();
  }

  std::string rel_path;
  for (const char* key : {"json", "file", "patterns_json"}) {
    if (HasNonNull(binding, key) && binding.at(key).is_string()) {
      rel_path = binding.at(key).get<std::string>();
      break;
    }
  }

  const Json* df_doc = &binding;
  Json loaded_doc;
  if (!rel_path.empty()) {
    ASSIGN_OR_RETURN(auto p_kits, ResolveSafeSubpath(kits_dir, rel_path));
    std::error_code ec;
    fs::path resolved = p_kits;
    if (!fs::is_regular_file(resolved, ec)) {
      ASSIGN_OR_RETURN(resolved, ResolveSafeSubpath(code_folder, rel_path));
    }
    ASSIGN_OR_RETURN(const auto df_text, ReadFileText(resolved));
    loaded_doc = Json::parse(df_text, nullptr, false);
    if (loaded_doc.is_discarded() || !loaded_doc.is_object()) {
      return absl::DataLossError("Malformed door_frames JSON: " +
                                 resolved.string());
    }
    df_doc = &loaded_doc;
    out.json_path = resolved;
  } else {
    out.json_path = kit_path;
  }

  if (HasNonNull(*df_doc, "format_version") &&
      df_doc->at("format_version").is_number_integer()) {
    out.format_version = df_doc->at("format_version").get<int>();
  }
  if (HasNonNull(*df_doc, "floor_word") &&
      df_doc->at("floor_word").is_string()) {
    out.floor_word = df_doc->at("floor_word").get<std::string>();
  }

  if (HasNonNull(*df_doc, "south_fancy_exit") &&
      df_doc->at("south_fancy_exit").is_object()) {
    const auto& fancy = df_doc->at("south_fancy_exit");
    if (HasNonNull(fancy, "stamp") && fancy.at("stamp").is_string()) {
      out.south_fancy_exit_stamp = fancy.at("stamp").get<std::string>();
    }
    if (HasNonNull(fancy, "size") && fancy.at("size").is_array() &&
        fancy.at("size").size() == 2 &&
        fancy.at("size")[0].is_number_integer() &&
        fancy.at("size")[1].is_number_integer()) {
      out.south_fancy_exit_size = std::make_pair(
          fancy.at("size")[0].get<int>(), fancy.at("size")[1].get<int>());
    }
  }
  for (const char* field : {"stair_up_n", "stair_down_n"}) {
    if (HasNonNull(*df_doc, field) && df_doc->at(field).is_object() &&
        HasNonNull(df_doc->at(field), "stamp") &&
        df_doc->at(field).at("stamp").is_string()) {
      out.special_n_stamps.push_back(
          df_doc->at(field).at("stamp").get<std::string>());
    }
  }

  if (HasNonNull(*df_doc, "native_patterns") &&
      df_doc->at("native_patterns").is_object()) {
    for (const auto& [off_str, target_json] :
         df_doc->at("native_patterns").items()) {
      if (!target_json.is_string()) {
        return absl::DataLossError(
            "Invalid stamp reference in native_patterns");
      }
      ASSIGN_OR_RETURN(const uint16_t off,
                       ParseHexWord(off_str, "native_patterns"));
      out.native_patterns[off] = target_json.get<std::string>();
    }
  }

  if (HasNonNull(*df_doc, "stamps") && df_doc->at("stamps").is_object()) {
    for (const auto& [sname, sdata] : df_doc->at("stamps").items()) {
      StampGrid grid;
      grid.name = sname;
      if (sdata.is_object() && sdata.contains("width") &&
          sdata.contains("height") && sdata.contains("words") &&
          sdata.at("width").is_number_integer() &&
          sdata.at("height").is_number_integer() &&
          sdata.at("words").is_array()) {
        grid.cols = sdata.at("width").get<int>();
        grid.rows = sdata.at("height").get<int>();
        for (const auto& w : sdata.at("words")) {
          ASSIGN_OR_RETURN(const uint16_t val, ParseHexWordJson(w, sname));
          grid.words.push_back(val);
        }
      } else if (sdata.is_array()) {
        grid.rows = static_cast<int>(sdata.size());
        for (const auto& row_json : sdata) {
          if (!row_json.is_array()) {
            return absl::DataLossError("Non-array row in stamp " + sname);
          }
          if (grid.cols == 0) {
            grid.cols = static_cast<int>(row_json.size());
          }
          if (static_cast<int>(row_json.size()) != grid.cols) {
            // Leave grid.cols != actual so geometry audit flags jagged row cleanly.
            for (const auto& w : row_json) {
              ASSIGN_OR_RETURN(const uint16_t val, ParseHexWordJson(w, sname));
              grid.words.push_back(val);
            }
            continue;
          }
          for (const auto& w : row_json) {
            ASSIGN_OR_RETURN(const uint16_t val, ParseHexWordJson(w, sname));
            grid.words.push_back(val);
          }
        }
      }
      out.stamps[sname] = std::move(grid);
    }
  }

  return out;
}

void CheckGeometryAndAsmSync(const DoorFramesDocumentData& doc,
                             const std::optional<CompanionAsmData>& asm_data,
                             DoorStampKitAuditReport* report) {
  if (doc.format_version != 1) {
    RecordFinding(report, DoorStampAuditSeverity::kError, "stamp_geometry", "",
                  absl::StrFormat(
                      "Unsupported door_frames format_version %d (expected 1)",
                      doc.format_version));
  }
  if (!doc.floor_word.empty() &&
      absl::AsciiStrToUpper(doc.floor_word) != "FFFF") {
    RecordFinding(
        report, DoorStampAuditSeverity::kWarning, "stamp_geometry", "",
        absl::StrFormat("Unexpected floor_word '%s' (expected 'FFFF')",
                        doc.floor_word));
  }

  for (const auto& [name, grid] : doc.stamps) {
    ++report->stamps_checked;
    const StampFace face = DetectStampFace(name, doc.south_fancy_exit_stamp);
    const auto [exp_w, exp_h] = ExpectedDimensions(face, doc, name);
    if (grid.cols <= 0 || grid.rows <= 0 ||
        static_cast<int>(grid.words.size()) != grid.cols * grid.rows) {
      RecordFinding(
          report, DoorStampAuditSeverity::kError, "stamp_geometry", name,
          absl::StrFormat(
              "Stamp '%s' has inconsistent word count %zu for %dx%d grid", name,
              grid.words.size(), grid.cols, grid.rows));
      continue;
    }
    if (exp_w > 0 && (grid.cols != exp_w || grid.rows != exp_h)) {
      RecordFinding(
          report, DoorStampAuditSeverity::kError, "stamp_geometry", name,
          absl::StrFormat(
              "Stamp '%s' dimensions %dx%d do not match expected %dx%d", name,
              grid.cols, grid.rows, exp_w, exp_h));
    }

    if (asm_data.has_value()) {
      const auto it = asm_data->stamps.find(name);
      if (it == asm_data->stamps.end()) {
        // Some special non-lookup stamps may still exist or be omitted; check if in native_patterns.
        const std::string& stamp_name = name;
        const bool in_native = std::any_of(
            doc.native_patterns.begin(), doc.native_patterns.end(),
            [&stamp_name](const auto& kv) { return kv.second == stamp_name; });
        if (in_native) {
          RecordFinding(
              report, DoorStampAuditSeverity::kError, "asm_sync", name,
              absl::StrFormat(
                  "Stamp '%s' is mapped in native_patterns but missing in %s",
                  name, asm_data->path.filename().string()));
        }
      } else if (it->second != grid.words) {
        size_t first_diff = 0;
        const size_t limit = std::min(it->second.size(), grid.words.size());
        while (first_diff < limit &&
               it->second[first_diff] == grid.words[first_diff]) {
          ++first_diff;
        }
        std::optional<int> r_opt, c_opt;
        std::optional<uint16_t> exp_opt, act_opt;
        if (grid.cols > 0 && first_diff < limit) {
          r_opt = static_cast<int>(first_diff / grid.cols);
          c_opt = static_cast<int>(first_diff % grid.cols);
          exp_opt = grid.words[first_diff];
          act_opt = it->second[first_diff];
        }
        RecordFinding(report, DoorStampAuditSeverity::kError, "asm_sync", name,
                      absl::StrFormat("ASM stamp '%s' in %s differs from JSON "
                                      "(%zu words vs %zu words)",
                                      name, asm_data->path.filename().string(),
                                      it->second.size(), grid.words.size()),
                      std::nullopt, std::nullopt, r_opt, c_opt, exp_opt,
                      act_opt);
      }
    }
  }

  for (const auto& [off, target] : doc.native_patterns) {
    if (!doc.stamps.contains(target)) {
      RecordFinding(
          report, DoorStampAuditSeverity::kError, "stamp_geometry", target,
          absl::StrFormat(
              "native_patterns offset $%04X points to missing stamp '%s'", off,
              target),
          std::nullopt, off);
    }
  }

  if (asm_data.has_value()) {
    for (const auto& [lbl, msg] : asm_data->parse_issues) {
      RecordFinding(report, DoorStampAuditSeverity::kError, "asm_sync", lbl,
                    msg);
    }
    if (asm_data->lookup_entries.empty()) {
      RecordFinding(report, DoorStampAuditSeverity::kError, "asm_sync", "",
                    absl::StrFormat("No PatternLookup table found in %s",
                                    asm_data->path.filename().string()));
    } else {
      for (const auto& [off, target] : doc.native_patterns) {
        const auto it = asm_data->lookup_entries.find(off);
        if (it == asm_data->lookup_entries.end()) {
          RecordFinding(report, DoorStampAuditSeverity::kError, "asm_sync",
                        target,
                        absl::StrFormat("Offset $%04X -> '%s' in JSON "
                                        "native_patterns missing from %s "
                                        "in %s",
                                        off, target, asm_data->lookup_label,
                                        asm_data->path.filename().string()),
                        std::nullopt, off);
        } else if (it->second != target) {
          RecordFinding(
              report, DoorStampAuditSeverity::kError, "asm_sync", target,
              absl::StrFormat(
                  "Offset $%04X maps to '%s' in JSON vs '%s' in ASM lookup %s",
                  off, target, it->second, asm_data->lookup_label),
              std::nullopt, off);
        }
      }
      for (const auto& [off, target] : asm_data->lookup_entries) {
        if (!doc.native_patterns.contains(off)) {
          RecordFinding(
              report, DoorStampAuditSeverity::kError, "asm_sync", target,
              absl::StrFormat(
                  "Offset $%04X -> '%s' in ASM lookup %s missing from JSON "
                  "native_patterns",
                  off, target, asm_data->lookup_label),
              std::nullopt, off);
        }
      }
    }
  }
}

void CheckFlipPairNS(const StampGrid& north, const StampGrid& south,
                     DoorStampKitAuditReport* report) {
  if (north.cols != south.cols || north.rows != south.rows ||
      static_cast<int>(north.words.size()) != north.cols * north.rows ||
      static_cast<int>(south.words.size()) != south.cols * south.rows) {
    RecordFinding(
        report, DoorStampAuditSeverity::kError, "flip_symmetry", north.name,
        absl::StrFormat("N/S pair '%s' (%dx%d) and '%s' (%dx%d) differ in size",
                        north.name, north.cols, north.rows, south.name,
                        south.cols, south.rows));
    return;
  }

  const std::string kind = ExtractKindStem(north.name);
  const bool is_state_plug = IsStatePlugStamp(kind);
  const bool is_cracked_or_sealed = IsCrackedOrSealedStamp(kind);
  const int rows = north.rows;
  const int cols = north.cols;

  for (int r = 0; r < rows; ++r) {
    const int mr = rows - 1 - r;
    // Detect whole-row distinct tile IDs on Cracked/Sealed (directional cap/base art).
    bool row_uses_distinct_tile_ids = false;
    if (is_cracked_or_sealed) {
      int distinct = 0;
      int non_floor = 0;
      for (int c = 0; c < cols; ++c) {
        const uint16_t wn = north.At(r, c);
        const uint16_t ws = south.At(mr, c);
        if (!IsDoorFrameTerrainWord(wn) && !IsDoorFrameTerrainWord(ws)) {
          ++non_floor;
          if ((wn & kTileIdMask) != (ws & kTileIdMask))
            ++distinct;
        }
      }
      row_uses_distinct_tile_ids = (non_floor > 0 && distinct == non_floor);
    }

    for (int c = 0; c < cols; ++c) {
      const uint16_t wn = north.At(r, c);
      const uint16_t ws = south.At(mr, c);
      const uint16_t expected = IsDoorFrameTerrainWord(wn)
                                    ? wn
                                    : static_cast<uint16_t>(wn ^ kTileVFlipBit);
      if (ws == expected &&
          IsDoorFrameTerrainWord(wn) == IsDoorFrameTerrainWord(ws))
        continue;

      if (IsDoorFrameTerrainWord(wn) || IsDoorFrameTerrainWord(ws)) {
        RecordFinding(
            report, DoorStampAuditSeverity::kError, "flip_symmetry", south.name,
            absl::StrFormat("%s(%d,%d)=0x%04X mismatches terrain operation of "
                            "%s(%d,%d)=0x%04X",
                            south.name, mr, c, ws, north.name, r, c, wn),
            std::nullopt, std::nullopt, mr, c, expected, ws);
        continue;
      }

      const bool in_center_2x2 = (r == 2 || r == 3) && (c == 2 || c == 3);
      const bool in_plug_core =
          is_state_plug && (r >= 1 && r <= 2) && (c == 2 || c == 3);
      const bool in_blasted_trim =
          is_cracked_or_sealed &&
          (((r >= 1 && r <= 2) && (c >= 1 && c <= 4)) ||
           ((r == 0 || r == rows - 1) && (c == 2 || c == 3)));
      const bool in_center_top_lintel = (r == 0) && (c == 2 || c == 3);
      const bool distinct_tile_id = (wn & kTileIdMask) != (ws & kTileIdMask);
      // Intentional directional/upright lock, shutter bars, state-plug art,
      // custom threshold tiles, or cracked/blasted cutout trim:
      if (in_center_2x2 && (is_state_plug || distinct_tile_id ||
                            (ws == wn && (wn & kTileVFlipBit) == 0))) {
        RecordFinding(
            report, DoorStampAuditSeverity::kInfo, "flip_symmetry", south.name,
            absl::StrFormat(
                "%s(%d,%d)=0x%04X differs from vflip(%s(%d,%d)=0x%04X)=0x%04X "
                "(center door motif/threshold)",
                south.name, mr, c, ws, north.name, r, c, wn, expected),
            std::nullopt, std::nullopt, mr, c, expected, ws);
        continue;
      }

      if ((in_plug_core || in_blasted_trim) &&
          (distinct_tile_id || (ws == wn && (wn & kTileVFlipBit) == 0))) {
        RecordFinding(
            report, DoorStampAuditSeverity::kInfo, "flip_symmetry", south.name,
            absl::StrFormat(
                "%s(%d,%d)=0x%04X uses directional state-plug tile from "
                "%s(%d,%d)=0x%04X",
                south.name, mr, c, ws, north.name, r, c, wn),
            std::nullopt, std::nullopt, mr, c, expected, ws);
        continue;
      }

      if (in_center_top_lintel && ws == wn &&
          (wn & kTileIdMask) == (ws & kTileIdMask)) {
        RecordFinding(
            report, DoorStampAuditSeverity::kInfo, "flip_symmetry", south.name,
            absl::StrFormat(
                "%s(%d,%d)=0x%04X keeps un-vflipped center lintel tile from "
                "%s(%d,%d)",
                south.name, mr, c, ws, north.name, r, c),
            std::nullopt, std::nullopt, mr, c, expected, ws);
        continue;
      }

      if (row_uses_distinct_tile_ids) {
        RecordFinding(
            report, DoorStampAuditSeverity::kInfo, "flip_symmetry", south.name,
            absl::StrFormat(
                "%s(%d,%d)=0x%04X uses separate directional vertical tile from "
                "%s(%d,%d)=0x%04X",
                south.name, mr, c, ws, north.name, r, c, wn),
            std::nullopt, std::nullopt, mr, c, expected, ws);
        continue;
      }

      RecordFinding(
          report, DoorStampAuditSeverity::kError, "flip_symmetry", south.name,
          absl::StrFormat("%s(%d,%d)=0x%04X != vflip(%s(%d,%d)=0x%04X)=0x%04X",
                          south.name, mr, c, ws, north.name, r, c, wn,
                          expected),
          std::nullopt, std::nullopt, mr, c, expected, ws);
    }
  }
}

void CheckFlipPairWE(const StampGrid& west, const StampGrid& east,
                     DoorStampKitAuditReport* report) {
  if (west.cols != east.cols || west.rows != east.rows ||
      static_cast<int>(west.words.size()) != west.cols * west.rows ||
      static_cast<int>(east.words.size()) != east.cols * east.rows) {
    RecordFinding(
        report, DoorStampAuditSeverity::kError, "flip_symmetry", west.name,
        absl::StrFormat("W/E pair '%s' (%dx%d) and '%s' (%dx%d) differ in size",
                        west.name, west.cols, west.rows, east.name, east.cols,
                        east.rows));
    return;
  }

  const std::string kind = ExtractKindStem(west.name);
  const bool is_state_plug = IsStatePlugStamp(kind);
  const int rows = west.rows;
  const int cols = west.cols;

  for (int r = 0; r < rows; ++r) {
    for (int c = 0; c < cols; ++c) {
      const int mc = cols - 1 - c;
      const uint16_t ww = west.At(r, c);
      const uint16_t we = east.At(r, mc);
      const uint16_t expected = IsDoorFrameTerrainWord(ww)
                                    ? ww
                                    : static_cast<uint16_t>(ww ^ kTileHFlipBit);
      if (we == expected &&
          IsDoorFrameTerrainWord(ww) == IsDoorFrameTerrainWord(we))
        continue;

      if (IsDoorFrameTerrainWord(ww) || IsDoorFrameTerrainWord(we)) {
        RecordFinding(
            report, DoorStampAuditSeverity::kError, "flip_symmetry", east.name,
            absl::StrFormat("%s(%d,%d)=0x%04X mismatches terrain operation of "
                            "%s(%d,%d)=0x%04X",
                            east.name, r, mc, we, west.name, r, c, ww),
            std::nullopt, std::nullopt, r, mc, expected, we);
        continue;
      }

      const std::string kind_w = ExtractKindStem(west.name);
      const bool is_cracked_or_sealed_w = IsCrackedOrSealedStamp(kind_w);
      const bool in_center_2x2 = (r == 2 || r == 3) && (c == 2 || c == 3);
      const bool in_plug_core =
          is_state_plug && (r == 2 || r == 3) && (c == 1 || c == 2);
      const bool in_blasted_trim =
          is_cracked_or_sealed_w && (r >= 1 && r <= 4) && (c >= 1 && c <= 2);
      const bool in_outer_center_threshold =
          (r == 2 || r == 3) && (c == 0 || c == cols - 1);
      const bool distinct_tile_id = (ww & kTileIdMask) != (we & kTileIdMask);
      if (in_center_2x2 && (is_state_plug || distinct_tile_id ||
                            (we == ww && (ww & kTileHFlipBit) == 0))) {
        RecordFinding(
            report, DoorStampAuditSeverity::kInfo, "flip_symmetry", east.name,
            absl::StrFormat(
                "%s(%d,%d)=0x%04X differs from hflip(%s(%d,%d)=0x%04X)=0x%04X "
                "(center door motif/threshold)",
                east.name, r, mc, we, west.name, r, c, ww, expected),
            std::nullopt, std::nullopt, r, mc, expected, we);
        continue;
      }

      if (in_outer_center_threshold &&
          ((we == ww && (ww & kTileHFlipBit) == 0) ||
           (is_cracked_or_sealed_w && distinct_tile_id))) {
        RecordFinding(
            report, DoorStampAuditSeverity::kInfo, "flip_symmetry", east.name,
            absl::StrFormat(
                "%s(%d,%d)=0x%04X keeps outer center threshold tile from "
                "%s(%d,%d)=0x%04X",
                east.name, r, mc, we, west.name, r, c, ww),
            std::nullopt, std::nullopt, r, mc, expected, we);
        continue;
      }

      if ((in_plug_core || in_blasted_trim) &&
          (distinct_tile_id || (we == ww && (ww & kTileHFlipBit) == 0))) {
        RecordFinding(
            report, DoorStampAuditSeverity::kInfo, "flip_symmetry", east.name,
            absl::StrFormat(
                "%s(%d,%d)=0x%04X uses directional state-plug tile from "
                "%s(%d,%d)=0x%04X",
                east.name, r, mc, we, west.name, r, c, ww),
            std::nullopt, std::nullopt, r, mc, expected, we);
        continue;
      }

      RecordFinding(
          report, DoorStampAuditSeverity::kError, "flip_symmetry", east.name,
          absl::StrFormat("%s(%d,%d)=0x%04X != hflip(%s(%d,%d)=0x%04X)=0x%04X",
                          east.name, r, mc, we, west.name, r, c, ww, expected),
          std::nullopt, std::nullopt, r, mc, expected, we);
    }
  }
}

void CheckFlipSymmetry(const DoorFramesDocumentData& doc,
                       DoorStampKitAuditReport* report) {
  for (const auto& [name, grid] : doc.stamps) {
    if (absl::EndsWith(name, "_N")) {
      const std::string partner = name.substr(0, name.size() - 2) + "_S";
      const auto it = doc.stamps.find(partner);
      if (it != doc.stamps.end()) {
        CheckFlipPairNS(grid, it->second, report);
      }
    } else if (absl::EndsWith(name, "_W")) {
      const std::string partner = name.substr(0, name.size() - 2) + "_E";
      const auto it = doc.stamps.find(partner);
      if (it != doc.stamps.end()) {
        CheckFlipPairWE(grid, it->second, report);
      }
    }
  }
}

void CheckColumnRepeatsAndShifts(const DoorFramesDocumentData& doc,
                                 DoorStampKitAuditReport* report) {
  // Map face + kind -> stamp for wing consistency checks across transition states.
  std::map<StampFace, std::map<std::string, const StampGrid*>> by_face;

  for (const auto& [name, grid] : doc.stamps) {
    if (grid.cols <= 0 || grid.rows <= 0 ||
        static_cast<int>(grid.words.size()) != grid.cols * grid.rows) {
      continue;
    }
    const StampFace face = DetectStampFace(name, doc.south_fancy_exit_stamp);
    const std::string kind = ExtractKindStem(name);
    if (IsTransitionWingState(kind) &&
        (face == StampFace::kNorth || face == StampFace::kSouth ||
         face == StampFace::kWest || face == StampFace::kEast)) {
      by_face[face][kind] = &grid;
    }

    // 1. Check adjacent repeated columns on W/E stamps (f4f516db5 doubled-rail class).
    if ((face == StampFace::kWest || face == StampFace::kEast) &&
        !IsCrackedOrSealedStamp(kind) && grid.cols == 4 && grid.rows == 6) {
      for (int c = 0; c + 1 < grid.cols; ++c) {
        bool has_floor = false;
        bool identical_words = true;
        bool identical_tiles = true;
        for (int r = 0; r < grid.rows; ++r) {
          const uint16_t a = grid.At(r, c);
          const uint16_t b = grid.At(r, c + 1);
          if (IsDoorFrameTerrainWord(a) || IsDoorFrameTerrainWord(b)) {
            has_floor = true;
            identical_words = identical_tiles = false;
            break;
          }
          if (a != b)
            identical_words = false;
          if ((a & kTileIdMask) != (b & kTileIdMask))
            identical_tiles = false;
        }
        if (!has_floor && (identical_words || identical_tiles)) {
          RecordFinding(
              report, DoorStampAuditSeverity::kError, "column_repeat_or_shift",
              name,
              absl::StrFormat(
                  "Stamp '%s' repeats %s across adjacent columns %d and %d "
                  "(possible doubled rail / 1-column cut shift)",
                  name, identical_words ? "exact tile words" : "tile IDs", c,
                  c + 1),
              std::nullopt, std::nullopt, std::nullopt, c);
        }
      }
    }

    // 2. Check Passage 0xFFFF aperture placement (not shifted into wall/wrong edge).
    if (absl::AsciiStrToLower(kind) == "passage") {
      int aperture_floor_cells = 0;
      for (int r = 0; r < grid.rows; ++r) {
        for (int c = 0; c < grid.cols; ++c) {
          if (grid.At(r, c) != kFloorSampleWord)
            continue;
          const bool is_bevel_corner =
              (face == StampFace::kNorth && r == 0 &&
               (c == 0 || c == grid.cols - 1) &&
               grid.At(0, 0) == kFloorSampleWord &&
               grid.At(0, grid.cols - 1) == kFloorSampleWord) ||
              (face == StampFace::kSouth && r == grid.rows - 1 &&
               (c == 0 || c == grid.cols - 1) &&
               grid.At(grid.rows - 1, 0) == kFloorSampleWord &&
               grid.At(grid.rows - 1, grid.cols - 1) == kFloorSampleWord) ||
              (face == StampFace::kWest && c == 0 &&
               (r == 0 || r == grid.rows - 1) &&
               grid.At(0, 0) == kFloorSampleWord &&
               grid.At(grid.rows - 1, 0) == kFloorSampleWord) ||
              (face == StampFace::kEast && c == grid.cols - 1 &&
               (r == 0 || r == grid.rows - 1) &&
               grid.At(0, grid.cols - 1) == kFloorSampleWord &&
               grid.At(grid.rows - 1, grid.cols - 1) == kFloorSampleWord);
          if (is_bevel_corner)
            continue;

          ++aperture_floor_cells;
          bool valid_cell = true;
          if (face == StampFace::kNorth) {
            valid_cell = (c == 2 || c == 3) && (r == 2 || r == 3);
          } else if (face == StampFace::kSouth) {
            valid_cell = (c == 2 || c == 3) && (r == 0 || r == 1);
          } else if (face == StampFace::kWest) {
            valid_cell = (r == 2 || r == 3) && (c == 2 || c == 3);
          } else if (face == StampFace::kEast) {
            valid_cell = (r == 2 || r == 3) && (c == 0 || c == 1);
          }
          if (!valid_cell) {
            RecordFinding(
                report, DoorStampAuditSeverity::kError,
                "column_repeat_or_shift", name,
                absl::StrFormat(
                    "Passage '%s' has $FFFF floor sample outside aperture at "
                    "(%d,%d)",
                    name, r, c),
                std::nullopt, std::nullopt, r, c, std::nullopt,
                kFloorSampleWord);
          }
        }
      }
      // On W/E passage stamps, ensure the roomward edge itself isn't left walled.
      if (face == StampFace::kWest && aperture_floor_cells > 0 &&
          grid.At(2, 3) != kFloorSampleWord &&
          grid.At(3, 3) != kFloorSampleWord) {
        RecordFinding(
            report, DoorStampAuditSeverity::kError, "column_repeat_or_shift",
            name,
            absl::StrFormat(
                "Passage '%s' aperture does not reach roomward column 3", name),
            std::nullopt, std::nullopt, 2, 3);
      } else if (face == StampFace::kEast && aperture_floor_cells > 0 &&
                 grid.At(2, 0) != kFloorSampleWord &&
                 grid.At(3, 0) != kFloorSampleWord) {
        RecordFinding(
            report, DoorStampAuditSeverity::kError, "column_repeat_or_shift",
            name,
            absl::StrFormat(
                "Passage '%s' aperture does not reach roomward column 0", name),
            std::nullopt, std::nullopt, 2, 0);
      }
    }
  }

  // 3. Outer wing consistency across transition states (matches door_frame_patterns.py).
  for (const auto& [face, kinds] : by_face) {
    const auto pass_it = kinds.find("Passage");
    if (pass_it == kinds.end())
      continue;
    const StampGrid* ref = pass_it->second;
    const bool is_ns = (face == StampFace::kNorth || face == StampFace::kSouth);
    for (const auto& [kind, grid] : kinds) {
      if (kind == "Passage" || grid->cols != ref->cols ||
          grid->rows != ref->rows) {
        continue;
      }
      for (int r = 0; r < grid->rows; ++r) {
        for (int c = 0; c < grid->cols; ++c) {
          const bool in_wing = is_ns ? (c == 0 || c == grid->cols - 1)
                                     : (r == 0 || r == grid->rows - 1);
          if (!in_wing)
            continue;
          if (grid->At(r, c) != ref->At(r, c)) {
            RecordFinding(
                report, DoorStampAuditSeverity::kError,
                "column_repeat_or_shift", grid->name,
                absl::StrFormat(
                    "State '%s' outer wing at (%d,%d)=0x%04X diverges from "
                    "'%s'=0x%04X",
                    grid->name, r, c, grid->At(r, c), ref->name, ref->At(r, c)),
                std::nullopt, std::nullopt, r, c, ref->At(r, c),
                grid->At(r, c));
          }
        }
      }
    }
  }
}

void CheckPriorityParity(const DoorFramesDocumentData& doc, const Rom& rom,
                         DoorStampKitAuditReport* report) {
  const auto& rom_data = rom.vector();
  for (const auto& [off, sname] : doc.native_patterns) {
    const auto it = doc.stamps.find(sname);
    if (it == doc.stamps.end())
      continue;
    const StampGrid& grid = it->second;
    const StampFace face = DetectStampFace(sname, doc.south_fancy_exit_stamp);

    int vw = 0, vh = 0, ox = 0, oy = 0;
    switch (face) {
      case StampFace::kNorth:
        vw = 4;
        vh = 3;
        ox = 1;
        oy = 0;
        break;
      case StampFace::kSouth:
        vw = 4;
        vh = 3;
        ox = 1;
        oy = 1;
        break;
      case StampFace::kWest:
        vw = 3;
        vh = 4;
        ox = 0;
        oy = 1;
        break;
      case StampFace::kEast:
        vw = 3;
        vh = 4;
        ox = 1;
        oy = 1;
        break;
      default:
        continue;
    }

    if (ox + vw > grid.cols || oy + vh > grid.rows)
      continue;
    const size_t base_pc = static_cast<size_t>(kRoomObjectTileAddress) + off;
    if (base_pc + static_cast<size_t>(vw * vh * 2) > rom_data.size())
      continue;

    const std::string kind = ExtractKindStem(sname);
    const bool is_cracked = IsCrackedOrSealedStamp(kind);
    const bool is_passage = absl::AsciiStrToLower(kind) == "passage";

    for (int vc = 0; vc < vw; ++vc) {
      for (int vr = 0; vr < vh; ++vr) {
        const size_t pc = base_pc + static_cast<size_t>(vc * vh + vr) * 2;
        const uint16_t vanilla_word =
            static_cast<uint16_t>(rom_data[pc] | (rom_data[pc + 1] << 8));
        const int sr = oy + vr;
        const int sc = ox + vc;
        const uint16_t stamp_word = grid.At(sr, sc);
        if (IsDoorFrameTerrainWord(stamp_word))
          continue;

        const bool v_prio = (vanilla_word & kTilePriorityBit) != 0;
        const bool s_prio = (stamp_word & kTilePriorityBit) != 0;
        if (v_prio == s_prio)
          continue;

        const bool is_outer_overhang =
            (face == StampFace::kNorth && sr == 0) ||
            (face == StampFace::kSouth && sr == grid.rows - 1) ||
            (face == StampFace::kWest && sc == 0) ||
            (face == StampFace::kEast && sc == grid.cols - 1);

        // Flag high priority on walkable Passage body/threshold or Cracked/Sealed
        // wall interiors where vanilla expects low priority; reverse & overhang
        // styling diffs warn so MC architectural changes remain visible without blocking.
        DoorStampAuditSeverity sev = DoorStampAuditSeverity::kWarning;
        if (!is_outer_overhang && (is_cracked || is_passage) && s_prio &&
            !v_prio) {
          sev = DoorStampAuditSeverity::kError;
        }
        // On Key/Shutter upper overhang caps (sr == 0 etc.), Oracle intentionally
        // sets prio=1 to align the wall cap across transitions if v_prio == 0; keep info.
        if (is_outer_overhang && !is_passage && !is_cracked && s_prio &&
            !v_prio) {
          sev = DoorStampAuditSeverity::kInfo;
        }

        RecordFinding(
            report, sev, "priority_parity", sname,
            absl::StrFormat(
                "Priority bit mismatch at %s(%d,%d)=0x%04X (prio=%d) vs "
                "vanilla $%04X tile 0x%04X (prio=%d)",
                sname, sr, sc, stamp_word, s_prio ? 1 : 0, off, vanilla_word,
                v_prio ? 1 : 0),
            std::nullopt, off, sr, sc, vanilla_word, stamp_word);
      }
    }
  }
}

void CheckPatternLookupCoverage(const DoorFramesDocumentData& doc,
                                const std::optional<CompanionAsmData>& asm_data,
                                Rom* rom,
                                const ProjectWallKitResolver& resolver,
                                DoorStampKitAuditReport* report) {
  const int room_count = ResolveRoomCount(rom->vector());
  std::set<std::pair<uint16_t, std::string>> reported_missing;

  for (int room_id = 0; room_id < room_count; ++room_id) {
    if (resolver.KitNameForRoom(room_id) != doc.kit) {
      continue;
    }
    ++report->rooms_checked;
    Room room = LoadRoomFromRom(rom, room_id);
    room.LoadObjects();
    for (const auto& door : room.GetDoors()) {
      ++report->doors_checked;
      if (IsExpandedDoorType(door.type))
        continue;

      std::set<uint16_t> seen_offsets;
      for (const bool is_open : {false, true}) {
        std::optional<uint16_t> frame_offset;
        auto grid_or = ResolvePlacedDoorTilePattern(rom, door.direction,
                                                    door.type, nullptr, is_open,
                                                    false, &frame_offset);
        if (!grid_or.ok() || !frame_offset.has_value()) {
          continue;
        }
        if (!seen_offsets.insert(*frame_offset).second) {
          continue;
        }
        const bool in_json = doc.native_patterns.contains(*frame_offset);
        const bool in_asm = !asm_data.has_value() ||
                            asm_data->lookup_entries.contains(*frame_offset);
        if (!in_json || !in_asm) {
          const std::string key_kind =
              in_json ? "asm_lookup" : "native_patterns";
          if (reported_missing.insert({*frame_offset, key_kind}).second) {
            RecordFinding(
                report, DoorStampAuditSeverity::kError, "pattern_lookup_miss",
                "",
                absl::StrFormat(
                    "Room 0x%03X %s %s ($%02X, %s) resolves native offset "
                    "$%04X missing from %s",
                    room_id, GetDoorDirectionName(door.direction),
                    GetDoorTypeName(door.type), static_cast<uint8_t>(door.type),
                    is_open ? "open" : "closed", *frame_offset,
                    (!in_json || !asm_data.has_value())
                        ? "native_patterns"
                        : asm_data->lookup_label),
                room_id, *frame_offset);
          }
        }
      }
    }
  }
}

}  // namespace

const char* DoorStampAuditSeverityName(DoorStampAuditSeverity severity) {
  switch (severity) {
    case DoorStampAuditSeverity::kError:
      return "error";
    case DoorStampAuditSeverity::kWarning:
      return "warning";
    case DoorStampAuditSeverity::kInfo:
      return "info";
  }
  return "error";
}

absl::StatusOr<DoorStampAuditReport> AuditDoorStamps(
    const DoorStampAuditOptions& options) {
  if (options.code_folder.empty()) {
    return absl::InvalidArgumentError(
        "--code-folder (or loaded project) is required");
  }
  std::error_code ec;
  if (!fs::is_directory(options.code_folder, ec)) {
    return absl::NotFoundError("Code folder not found: " +
                               options.code_folder.string());
  }
  const fs::path kits_dir = options.code_folder / "Dungeons" / "Data" / "kits";
  if (!fs::is_directory(kits_dir, ec)) {
    return absl::NotFoundError("Kits directory not found: " +
                               kits_dir.string());
  }

  std::optional<ProjectWallKitResolver> resolver;
  const bool have_rom = options.rom != nullptr && options.rom->is_loaded();
  if (have_rom) {
    ASSIGN_OR_RETURN(resolver, ProjectWallKitResolver::LoadFromCodeFolder(
                                   options.code_folder));
  }

  std::vector<std::string> target_kits;
  if (options.kit.has_value() && !options.kit->empty()) {
    const fs::path kp = kits_dir / (*options.kit + ".kit.json");
    if (!fs::is_regular_file(kp, ec)) {
      return absl::NotFoundError("Kit file not found: " + kp.string());
    }
    target_kits.push_back(*options.kit);
  } else {
    constexpr std::string_view kSuffix = ".kit.json";
    for (fs::directory_iterator it(kits_dir, ec), end; !ec && it != end;
         it.increment(ec)) {
      if (!it->is_regular_file(ec))
        continue;
      const std::string fname = it->path().filename().string();
      if (fname.size() <= kSuffix.size() || !absl::EndsWith(fname, kSuffix)) {
        continue;
      }
      const std::string kit_id = fname.substr(0, fname.size() - kSuffix.size());
      auto text_or = ReadFileText(it->path());
      if (!text_or.ok())
        continue;
      const auto j = Json::parse(*text_or, nullptr, false);
      if (j.is_object() && HasNonNull(j, "door_frames") &&
          j.at("door_frames").is_object()) {
        target_kits.push_back(kit_id);
      }
    }
    std::sort(target_kits.begin(), target_kits.end());
    if (target_kits.empty()) {
      return absl::NotFoundError("No kits with door_frames found under " +
                                 kits_dir.string());
    }
  }

  DoorStampAuditReport out;
  out.code_folder = options.code_folder.string();
  out.rom_checked = have_rom;

  for (const auto& kit_name : target_kits) {
    ASSIGN_OR_RETURN(
        auto doc, LoadKitDoorFrames(options.code_folder, kits_dir, kit_name));
    auto asm_data = LoadCompanionAsm(doc.json_path, doc.expected_lookup_symbol);

    DoorStampKitAuditReport kit_report;
    kit_report.kit = kit_name;
    kit_report.door_frames_json = doc.json_path.string();
    kit_report.door_patterns_asm =
        asm_data.has_value() ? asm_data->path.string() : "";

    CheckGeometryAndAsmSync(doc, asm_data, &kit_report);
    CheckFlipSymmetry(doc, &kit_report);
    CheckColumnRepeatsAndShifts(doc, &kit_report);
    if (have_rom) {
      CheckPriorityParity(doc, *options.rom, &kit_report);
      if (resolver.has_value()) {
        CheckPatternLookupCoverage(doc, asm_data, options.rom, *resolver,
                                   &kit_report);
      }
    }

    out.total_stamps += kit_report.stamps_checked;
    out.total_rooms += kit_report.rooms_checked;
    out.total_doors += kit_report.doors_checked;
    out.error_count += kit_report.error_count;
    out.warning_count += kit_report.warning_count;
    out.info_count += kit_report.info_count;
    out.kits.push_back(std::move(kit_report));
  }

  out.total_kits = static_cast<int>(out.kits.size());
  out.passed = (out.error_count == 0);
  return out;
}

}  // namespace yaze::zelda3
