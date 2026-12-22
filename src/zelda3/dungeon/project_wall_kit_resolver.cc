#include "zelda3/dungeon/project_wall_kit_resolver.h"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <iterator>
#include <span>
#include <sstream>
#include <system_error>
#include <utility>

#include "absl/status/status.h"
#include "absl/strings/str_format.h"
#include "app/gfx/types/snes_tile.h"
#include "app/gfx/util/compression.h"
#include "hacks/oracle/room_preview_rules.h"
#include "nlohmann/json.hpp"
#include "rom/rom.h"
#include "util/macro.h"
#include "zelda3/dungeon/door_frame_document.h"
#include "zelda3/dungeon/dungeon_room_diagnostics.h"
#include "zelda3/dungeon/room_collision.h"
#include "zelda3/game_data.h"
#include "zelda3/palette_constants.h"

namespace yaze::zelda3 {
namespace {

absl::StatusOr<uint32_t> ParseHexUint(std::string_view text) {
  std::string trimmed(text);
  while (!trimmed.empty() &&
         std::isspace(static_cast<unsigned char>(trimmed.front()))) {
    trimmed.erase(trimmed.begin());
  }
  while (!trimmed.empty() &&
         std::isspace(static_cast<unsigned char>(trimmed.back()))) {
    trimmed.pop_back();
  }
  if (trimmed.empty()) {
    return absl::InvalidArgumentError("Empty hex value");
  }
  if (trimmed[0] == '$') {
    trimmed.erase(trimmed.begin());
  } else if (trimmed.size() >= 2 && trimmed[0] == '0' &&
             (trimmed[1] == 'x' || trimmed[1] == 'X')) {
    trimmed.erase(0, 2);
  }
  if (trimmed.empty() || trimmed.size() > 8) {
    return absl::InvalidArgumentError(
        absl::StrFormat("Invalid hex value '%s'", text));
  }
  uint32_t value = 0;
  for (unsigned char c : trimmed) {
    if (!std::isxdigit(c)) {
      return absl::InvalidArgumentError(
          absl::StrFormat("Invalid hex value '%s'", text));
    }
    value <<= 4;
    if (c >= '0' && c <= '9') {
      value |= static_cast<uint32_t>(c - '0');
    } else if (c >= 'a' && c <= 'f') {
      value |= static_cast<uint32_t>(c - 'a' + 10);
    } else {
      value |= static_cast<uint32_t>(c - 'A' + 10);
    }
  }
  return value;
}

absl::StatusOr<uint8_t> ParseHexByteJson(const nlohmann::json& value,
                                         std::string_view field) {
  if (value.is_number_unsigned() || value.is_number_integer()) {
    const int64_t n = value.get<int64_t>();
    if (n < 0 || n > 0xFF) {
      return absl::InvalidArgumentError(
          absl::StrFormat("Byte field '%s' out of range", field));
    }
    return static_cast<uint8_t>(n);
  }
  if (value.is_string()) {
    auto parsed = ParseHexUint(value.get<std::string>());
    if (!parsed.ok()) {
      return parsed.status();
    }
    if (*parsed > 0xFFu) {
      return absl::InvalidArgumentError(
          absl::StrFormat("Byte field '%s' out of range", field));
    }
    return static_cast<uint8_t>(*parsed);
  }
  return absl::InvalidArgumentError(
      absl::StrFormat("Expected hex byte for field '%s'", field));
}

absl::StatusOr<uint16_t> ParseHexWordJson(const nlohmann::json& value,
                                          std::string_view field) {
  if (value.is_number_unsigned() || value.is_number_integer()) {
    const int64_t n = value.get<int64_t>();
    if (n < 0 || n > 0xFFFF) {
      return absl::InvalidArgumentError(
          absl::StrFormat("Word field '%s' out of range", field));
    }
    return static_cast<uint16_t>(n);
  }
  if (value.is_string()) {
    auto parsed = ParseHexUint(value.get<std::string>());
    if (!parsed.ok()) {
      return parsed.status();
    }
    if (*parsed > 0xFFFFu) {
      return absl::InvalidArgumentError(
          absl::StrFormat("Word field '%s' out of range", field));
    }
    return static_cast<uint16_t>(*parsed);
  }
  return absl::InvalidArgumentError(
      absl::StrFormat("Expected hex word for field '%s'", field));
}

absl::StatusOr<std::string> ReadTextFile(const std::filesystem::path& path) {
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    return absl::NotFoundError(
        absl::StrFormat("Cannot open file: %s", path.string()));
  }
  std::ostringstream ss;
  ss << in.rdbuf();
  if (!in && !in.eof()) {
    return absl::DataLossError(
        absl::StrFormat("Failed reading file: %s", path.string()));
  }
  return ss.str();
}

absl::StatusOr<std::vector<uint8_t>> DecodeTextSheetGrid(
    const std::filesystem::path& path) {
  auto text_or = ReadTextFile(path);
  if (!text_or.ok()) {
    return text_or.status();
  }
  std::vector<uint8_t> pixels;
  pixels.reserve(DungeonWallKitMetadata::kSheet8bppBytes);
  std::istringstream stream(*text_or);
  std::string line;
  size_t row_count = 0;
  while (std::getline(stream, line)) {
    if (!line.empty() && line.back() == '\r') {
      line.pop_back();
    }
    if (line.empty() || line.front() == '#') {
      continue;
    }
    if (line.size() != 128) {
      return absl::DataLossError(
          absl::StrFormat("%s row %zu has width %zu (expected 128)",
                          path.string(), row_count, line.size()));
    }
    for (char c : line) {
      if (c == '.' || c == '0') {
        pixels.push_back(0);
      } else if (c >= '1' && c <= '7') {
        pixels.push_back(static_cast<uint8_t>(c - '0'));
      } else {
        return absl::DataLossError(absl::StrFormat(
            "%s contains invalid pixel char '%c'", path.string(), c));
      }
    }
    ++row_count;
  }
  if (row_count != 32 ||
      pixels.size() != DungeonWallKitMetadata::kSheet8bppBytes) {
    return absl::DataLossError(absl::StrFormat("%s has %zu rows (expected 32)",
                                               path.string(), row_count));
  }
  return pixels;
}

absl::StatusOr<std::vector<uint8_t>> DecodeLz2SheetFile(
    const std::filesystem::path& path) {
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    return absl::NotFoundError(
        absl::StrFormat("Cannot open compressed sheet: %s", path.string()));
  }
  const std::vector<uint8_t> packed((std::istreambuf_iterator<char>(in)),
                                    std::istreambuf_iterator<char>());
  auto decoded = gfx::lc_lz2::DecompressExact(
      packed.data(), packed.size(), 0, DungeonWallKitMetadata::kSheet8bppBytes,
      /*big_endian_copy=*/false);
  if (!decoded.ok() ||
      decoded->data.size() < DungeonWallKitMetadata::kSheet3bppBytes) {
    return absl::DataLossError(
        absl::StrFormat("Failed decompressing sheet: %s", path.string()));
  }
  auto pixels = gfx::SnesTo8bppSheet(
      std::span<const uint8_t>(decoded->data.data(),
                               DungeonWallKitMetadata::kSheet3bppBytes),
      3);
  pixels.resize(DungeonWallKitMetadata::kSheet8bppBytes, 0);
  return pixels;
}

absl::StatusOr<std::vector<uint8_t>> DecodeRaw3bppSheetFile(
    const std::filesystem::path& path) {
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    return absl::NotFoundError(
        absl::StrFormat("Cannot open 3bpp sheet: %s", path.string()));
  }
  const std::vector<uint8_t> raw((std::istreambuf_iterator<char>(in)),
                                 std::istreambuf_iterator<char>());
  if (raw.size() < DungeonWallKitMetadata::kSheet3bppBytes) {
    return absl::DataLossError(absl::StrFormat(
        "3bpp sheet '%s' is truncated (%zu bytes)", path.string(), raw.size()));
  }
  auto pixels = gfx::SnesTo8bppSheet(
      std::span<const uint8_t>(raw.data(),
                               DungeonWallKitMetadata::kSheet3bppBytes),
      3);
  pixels.resize(DungeonWallKitMetadata::kSheet8bppBytes, 0);
  return pixels;
}

absl::StatusOr<std::vector<uint8_t>> DecodeProjectSheetFile(
    const std::filesystem::path& path) {
  if (path.extension() == ".lz2") {
    return DecodeLz2SheetFile(path);
  }
  if (path.extension() == ".3bpp") {
    return DecodeRaw3bppSheetFile(path);
  }
  return DecodeTextSheetGrid(path);
}

absl::StatusOr<std::filesystem::path> ResolveSafeSubpath(
    const std::filesystem::path& root, std::string_view relative_text) {
  const std::filesystem::path rel(relative_text);
  if (rel.empty() || rel.is_absolute()) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "Project kit path must be relative: '%s'", relative_text));
  }
  for (const auto& part : rel) {
    if (part == "..") {
      return absl::InvalidArgumentError(absl::StrFormat(
          "Project kit path cannot escape root: '%s'", relative_text));
    }
  }
  return root / rel;
}

bool HasNonNullField(const nlohmann::json& obj, const char* key) {
  return obj.is_object() && obj.contains(key) && !obj[key].is_null();
}

std::filesystem::path DungeonBaseSheetPath(int sheet) {
  return absl::StrFormat("Core/Generated/dungeon_bg_sheets/sheets/bg%02X.bin",
                         sheet);
}

struct KitSource {
  std::string name;
  std::filesystem::path path;
  nlohmann::json definition;
};

absl::StatusOr<KitSource> ReadKit(const std::filesystem::path& directory,
                                  const std::string& name) {
  if (name.empty() || std::filesystem::path(name).filename() != name ||
      name == "." || name == "..")
    return absl::InvalidArgumentError("Invalid wall kit name");
  KitSource source{name, directory / (name + ".kit.json"), {}};
  ASSIGN_OR_RETURN(auto text, ReadTextFile(source.path));
  source.definition = nlohmann::json::parse(text, nullptr, false);
  if (!source.definition.is_object())
    return absl::DataLossError("Malformed kit file: " + source.path.string());
  return source;
}

// The generator names each kit-owned remap stream from its kit and slot.
// Resolve the donor's editable source so fresh drafts and compiled streams
// use the same pixels even when a different room kit imports that symbol.
absl::StatusOr<nlohmann::json> ResolveNamedKitSheet(
    const std::filesystem::path& directory, const std::string& symbol) {
  constexpr std::string_view prefix = "WallSel_KitRemap_";
  const auto split = symbol.rfind("_slot");
  if (!symbol.starts_with(prefix) || split == std::string::npos ||
      split <= prefix.size() || split + 6 != symbol.size() ||
      symbol.back() < '0' || symbol.back() > '7')
    return absl::NotFoundError("No graphics source bound for stream " + symbol);
  ASSIGN_OR_RETURN(
      auto donor,
      ReadKit(directory, symbol.substr(prefix.size(), split - prefix.size())));
  if (donor.definition.contains("sheets")) {
    for (const auto& sheet : donor.definition.at("sheets")) {
      if (sheet.is_object() && sheet.contains("slot") &&
          sheet["slot"].is_number_integer() &&
          sheet["slot"] == symbol.back() - '0' &&
          HasNonNullField(sheet, "source") && sheet.at("source").is_string())
        return sheet;
    }
  }
  return absl::NotFoundError("Missing editable sheet for stream " + symbol);
}

absl::StatusOr<KitSource> ResolveKitGraphicsSource(
    const std::filesystem::path& directory, const std::string& name) {
  ASSIGN_OR_RETURN(auto kit, ReadKit(directory, name));
  const auto alias = kit.definition.find("graphics_source_kit");
  if (alias == kit.definition.end())
    return kit;
  if (!alias->is_string() || !HasNonNullField(kit.definition, "sync_style"))
    return absl::DataLossError(
        "Graphics source alias needs a kit name and sync_style");
  ASSIGN_OR_RETURN(auto owner, ReadKit(directory, alias->get<std::string>()));
  if (owner.definition.contains("graphics_source_kit") ||
      !HasNonNullField(owner.definition, "sync_style"))
    return absl::DataLossError(
        "Graphics source must be a physical kit with a sync_style");
  ASSIGN_OR_RETURN(auto style, ParseHexByteJson(kit.definition.at("sync_style"),
                                                "sync_style"));
  ASSIGN_OR_RETURN(
      auto owner_style,
      ParseHexByteJson(owner.definition.at("sync_style"), "sync_style"));
  if (!style || style != owner_style)
    return absl::FailedPreconditionError(
        "Graphics source must have the same nonzero sync_style");
  return owner;
}

// Match gen_wall_profiles.py's one-hop references. Only materialize the
// borrowed fields in this preview. The local kit still owns its style,
// profile, sync streams and door frames.
absl::StatusOr<KitSource> ResolvePreviewKit(
    const std::filesystem::path& directory, const std::string& name) {
  ASSIGN_OR_RETURN(auto kit, ResolveKitGraphicsSource(directory, name));
  auto& def = kit.definition;
  for (const char* field : {"share_palette_kit", "share_row_kit"}) {
    if (!HasNonNullField(def, field))
      continue;
    const auto& ref = def.at(field);
    if (!ref.is_string() || ref == kit.name)
      return absl::InvalidArgumentError(
          absl::StrFormat("%s: %s requires a distinct kit", kit.name, field));
    ASSIGN_OR_RETURN(auto owner, ReadKit(directory, ref.get<std::string>()));
    const auto& src = owner.definition;
    if (HasNonNullField(src, field) ||
        HasNonNullField(src, "graphics_source_kit") ||
        (src.contains("kit") && src.at("kit") != owner.name))
      return absl::FailedPreconditionError(
          absl::StrFormat("%s: %s needs a physical owner", kit.name, field));
    if (std::string_view(field) == "share_palette_kit") {
      if (HasNonNullField(def, "palette") ||
          HasNonNullField(def, "expanded_palette") ||
          !src.contains("palette") || !src.at("palette").is_object() ||
          src.at("palette").empty())
        return absl::FailedPreconditionError(
            "share_palette_kit needs a distinct physical palette owner");
      def["palette"] = src.at("palette");
      continue;
    }
    if (HasNonNullField(def, "private_row") ||
        !HasNonNullField(src, "private_row"))
      return absl::FailedPreconditionError(
          "share_row_kit requires a distinct private_row owner");
    RETURN_IF_ERROR(
        ParseHexByteJson(src.at("private_row"), "private_row").status());
    for (const char* key :
         {"sheets", "char_map", "tile_types", "floor_in_place"}) {
      if (HasNonNullField(def, key) && !def.at(key).empty())
        return absl::FailedPreconditionError(
            absl::StrFormat("share_row_kit conflicts with local %s", key));
    }
    for (const char* key : {"sheets", "char_map", "tile_types"}) {
      if (HasNonNullField(src, key))
        def[key] = src.at(key);
    }
    if (HasNonNullField(src, "base_blockset"))
      def["base_blockset"] = src.at("base_blockset");
  }
  return kit;
}

}  // namespace

bool room_preview_rules::MatchesProjectSelector(
    std::string_view name, std::string_view kit,
    const std::filesystem::path& kit_path,
    const std::filesystem::path& code_folder) {
  if (name != "d4_zora_dark" || kit != "zora_dark_v10")
    return false;
  const auto dungeons = code_folder / "Dungeons";
  const auto definition = ReadTextFile(kit_path);
  const auto selector = ReadTextFile(dungeons / "wall_profile_selector.asm");
  const auto wrapper = ReadTextFile(dungeons / "abyss_gbc_interiors.asm");
  if (!definition.ok() || !selector.ok() || !wrapper.ok())
    return false;
  if (MatchesProjectSelectorHashes(
          name, kit, core::ComputeSourceArtifactSha256(*definition),
          core::ComputeSourceArtifactSha256(*selector),
          core::ComputeSourceArtifactSha256(*wrapper)))
    return true;

  // Unrelated kit artwork and late selector tables change often. Check
  // the room binding, then only the routines that drive this override.
  const auto spec = nlohmann::json::parse(*definition, nullptr, false);
  const nlohmann::json required = {{"profile", "d4_zora_dark"},
                                   {"kit", "zora_dark_v10"},
                                   {"sync_style", "0x85"}};
  const nlohmann::json binding = {
      {"room", "037"},
      {"slot", 5},
      {"remap_from", "0x22"},
      {"copy_of", "0x22"},
      {"source", std::string(kRoomSheet)},
      {"stream_bank", "0x44"},
      {"decoded_sha256",
       "17d586e9909b1284b861c3359500e6c8b8287c678d7ced4463e3a82736a33f84"}};
  auto includes = [](const auto& obj, const auto& fields) {
    for (auto it = fields.begin(); it != fields.end(); ++it)
      if (!obj.contains(it.key()) || obj.at(it.key()) != it.value())
        return false;
    return true;
  };
  if (!includes(spec, required) || !spec.contains("rooms") ||
      !spec["rooms"].is_array() ||
      std::count(spec["rooms"].begin(), spec["rooms"].end(), "037") != 1 ||
      !spec.contains("room_sheets") || !spec["room_sheets"].is_array())
    return false;
  bool bound = false;
  for (const auto& row : spec["room_sheets"]) {
    if (!row.is_object() || !row.contains("room"))
      return false;
    if (row["room"] != "037")
      continue;
    if (bound || !includes(row, binding))
      return false;
    bound = true;
  }
  if (!bound)
    return false;

  auto hooked = [](std::string_view source, std::string_view hook) {
    std::string normalized;
    for (auto raw : absl::StrSplit(
             absl::string_view(source.data(), source.size()), '\n')) {
      std::string line(raw.substr(0, raw.find(';')));
      absl::RemoveExtraAsciiWhitespace(&line);
      if (!line.empty())
        absl::StrAppend(&normalized, "\n", line);
    }
    normalized.push_back('\n');
    return normalized.find(hook) != std::string::npos;
  };
  if (!hooked(*selector, "\norg $018979\nJSL WallSel_Sub1\n") ||
      !hooked(*wrapper, "\norg $1BEE74\nJML AbyssGbc_PalWrap\nNOP\n"))
    return false;

  // Same active instructions as Oracle 997398fc7. Exclude comments and
  // post-routine declarations. Keep the branch destinations in each slice.
  std::string code;
  auto take = [&](const auto& source, std::string_view label,
                  std::string_view end = "\n}\n") {
    const auto body = detail::AsmRoutine(source, label);
    const auto pos = body.find(end);
    if (pos == std::string::npos)
      return false;
    code.append(body, 0, pos + end.size());
    return true;
  };
  return take(*selector, "WallSel_Sub1", "\n.not_spillway\n") &&
         take(*selector, "WallSel_D4SpillwayCarpet") &&
         take(*selector, "WallSel_D4SpillwayStyle") &&
         take(*selector, "WallSel_LoadExpandedPalD4") &&
         take(*wrapper, "AbyssGbc_PalWrap", "\n.abyss_pal\n") &&
         take(*wrapper, "AbyssGbc_GetStyle") &&
         core::ComputeSourceArtifactSha256(code) ==
             "1bf435a07a42cb93211adacead3845c9f9767698e76035d0867634be0206492e";
}

absl::StatusOr<std::optional<ProjectWallKitResolver>>
ProjectWallKitResolver::LoadFromCodeFolder(
    const std::filesystem::path& code_folder, bool abyss_world) {
  if (code_folder.empty()) {
    return std::nullopt;
  }
  const std::filesystem::path wall_profiles_dir =
      code_folder / "Dungeons" / "Data" / "wall_profiles";
  const std::filesystem::path manifest_path =
      wall_profiles_dir / "wall_profiles.json";
  const std::filesystem::path kits_dir =
      code_folder / "Dungeons" / "Data" / "kits";

  std::set<std::string> discovered_kits;
  std::error_code ec;
  if (std::filesystem::is_directory(kits_dir, ec)) {
    constexpr std::string_view kKitSuffix = ".kit.json";
    for (std::filesystem::directory_iterator it(kits_dir, ec), end;
         !ec && it != end; it.increment(ec)) {
      if (!it->is_regular_file(ec)) {
        continue;
      }
      const std::string fname = it->path().filename().string();
      if (fname.size() > kKitSuffix.size() &&
          fname.compare(fname.size() - kKitSuffix.size(), kKitSuffix.size(),
                        kKitSuffix) == 0) {
        discovered_kits.insert(
            fname.substr(0, fname.size() - kKitSuffix.size()));
      }
    }
  }

  const bool has_manifest = std::filesystem::exists(manifest_path, ec);
  if (!has_manifest && discovered_kits.empty()) {
    return std::nullopt;
  }

  ProjectWallKitResolver resolver;
  resolver.code_folder_ = code_folder;
  resolver.wall_profiles_dir_ = wall_profiles_dir;
  resolver.kits_dir_ = kits_dir;
  resolver.kit_ids_ = std::move(discovered_kits);

  const auto bg_spec = code_folder / "Data/graphics/dungeon_bg_sheets.json";
  if (std::filesystem::is_regular_file(bg_spec, ec)) {
    ASSIGN_OR_RETURN(auto contents, ReadTextFile(bg_spec));
    const auto spec = nlohmann::json::parse(contents, nullptr, false);
    if (!spec.contains("sheets") || !spec["sheets"].is_array())
      return absl::DataLossError("Invalid dungeon BG sheet list: " +
                                 bg_spec.string());
    for (const auto& sheet : spec["sheets"]) {
      if (!HasNonNullField(sheet, "global_sheet"))
        return absl::DataLossError("Missing global_sheet in " +
                                   bg_spec.string());
      ASSIGN_OR_RETURN(auto id,
                       ParseHexByteJson(sheet["global_sheet"], "global_sheet"));
      ASSIGN_OR_RETURN(
          resolver.dungeon_base_sheets_[id],
          DecodeLz2SheetFile(code_folder / DungeonBaseSheetPath(id)));
    }
  }

  if (has_manifest) {
    auto text_or = ReadTextFile(manifest_path);
    if (!text_or.ok()) {
      return text_or.status();
    }
    const auto doc =
        nlohmann::json::parse(*text_or, nullptr, /*allow_exceptions=*/false);
    if (doc.is_discarded() || !doc.is_object() || !doc.contains("profiles") ||
        !doc["profiles"].is_array() || !doc.contains("groups") ||
        !doc["groups"].is_array()) {
      return absl::DataLossError(absl::StrFormat(
          "Malformed wall_profiles manifest: %s", manifest_path.string()));
    }

    for (const auto& entry : doc["profiles"]) {
      if (!entry.is_object() || !entry.contains("id") ||
          !entry["id"].is_number_integer() || !entry.contains("name") ||
          !entry["name"].is_string() || !entry.contains("words") ||
          !entry["words"].is_string()) {
        return absl::DataLossError(absl::StrFormat(
            "Malformed profile entry in %s", manifest_path.string()));
      }
      const int64_t id_val = entry["id"].get<int64_t>();
      if (id_val <= 0 || id_val > DungeonWallKitMetadata::kMaxProfileCount) {
        return absl::DataLossError(absl::StrFormat(
            "Profile id %lld out of range in %s",
            static_cast<long long>(id_val), manifest_path.string()));
      }
      ProfileSpec spec;
      spec.id = static_cast<uint8_t>(id_val);
      spec.name = entry["name"].get<std::string>();
      spec.words = entry["words"].get<std::string>();
      if (HasNonNullField(entry, "kit") && entry["kit"].is_string()) {
        spec.kit = entry["kit"].get<std::string>();
        if (!spec.kit.empty()) {
          resolver.kit_ids_.insert(spec.kit);
        }
      }
      if (HasNonNullField(entry, "column_caps")) {
        if (entry.at("column_caps") != "blank") {
          return absl::DataLossError(absl::StrFormat(
              "Profile '%s' requires column_caps to be blank or unset",
              spec.name));
        }
        spec.blank_column_caps = true;
      }
      if (abyss_world && spec.kit.empty() && entry.contains("diag_both") &&
          entry["diag_both"] == "face") {
        const auto pal = entry.find("diag_both_pal");
        auto& colors = spec.diagonal_face_palettes.emplace();
        if (pal == entry.end() ||
            (pal->is_array() && pal->size() != colors.size())) {
          return absl::DataLossError("Expected one or five diag_both palettes");
        }
        for (size_t i = 0; i < colors.size(); ++i) {
          const auto& color = pal->is_array() ? (*pal)[i] : *pal;
          if (!color.is_number_integer() || color < 0 || color > 7)
            return absl::DataLossError("Invalid diag_both palette");
          colors[i] = color.get<uint8_t>();
        }
      }
      resolver.profiles_[spec.name] = std::move(spec);
    }

    std::map<int, std::string> alternate;
    for (const auto& group : doc["groups"]) {
      if (!group.is_object() || !group.contains("profile") ||
          !group["profile"].is_string() || !group.contains("rooms") ||
          !group["rooms"].is_array()) {
        return absl::DataLossError(absl::StrFormat(
            "Malformed group entry in %s", manifest_path.string()));
      }
      const bool abyss_only =
          HasNonNullField(group, "world") && group["world"] == "abyss";
      if (abyss_only && !abyss_world) {
        continue;
      }
      const std::string profile_name = group["profile"].get<std::string>();
      if (resolver.profiles_.count(profile_name) == 0) {
        return absl::DataLossError(
            absl::StrFormat("Group references unknown wall profile '%s' in %s",
                            profile_name, manifest_path.string()));
      }
      for (const auto& room_entry : group["rooms"]) {
        if (!room_entry.is_string()) {
          return absl::DataLossError(absl::StrFormat(
              "Non-string room entry in %s", manifest_path.string()));
        }
        auto room_id_or = ParseHexUint(room_entry.get<std::string>());
        if (!room_id_or.ok() ||
            *room_id_or >= DungeonWallKitMetadata::kMaxRoomCount) {
          return absl::DataLossError(absl::StrFormat(
              "Invalid room ID '%s' in %s", room_entry.get<std::string>(),
              manifest_path.string()));
        }
        if (abyss_only) {
          // WallSel scans the alternate table before the ordinary binding.
          alternate.try_emplace(static_cast<int>(*room_id_or), profile_name);
        } else {
          resolver.room_to_profile_[static_cast<int>(*room_id_or)] =
              profile_name;
        }
      }
    }
    for (const auto& [room, profile] : alternate)
      resolver.room_to_profile_[room] = profile;

    // The selector handles these branches outside the manifest groups.
    if (abyss_world) {
      if (room_preview_rules::MatchesProjectWallSelector(code_folder)) {
        for (const int room : {0x00, 0x10, 0xAC})
          resolver.room_to_profile_.erase(room);
        for (const auto& [name, spec] : resolver.profiles_) {
          if (spec.id == 4 && spec.kit.empty())
            resolver.room_to_profile_[0xAC] = name;
        }
      }
    }
  }

  return resolver;
}

bool ProjectWallKitResolver::HasRoom(int room_id) const {
  return room_to_profile_.count(room_id) != 0;
}

bool ProjectWallKitResolver::HasProfile(std::string_view profile_name) const {
  return profiles_.count(std::string(profile_name)) != 0;
}

bool ProjectWallKitResolver::HasKit(std::string_view kit_id) const {
  return kit_ids_.count(std::string(kit_id)) != 0;
}

std::string ProjectWallKitResolver::ProfileNameForRoom(int room_id) const {
  auto it = room_to_profile_.find(room_id);
  return it != room_to_profile_.end() ? it->second : std::string();
}

std::string ProjectWallKitResolver::KitNameForRoom(int room_id) const {
  const auto room_it = room_to_profile_.find(room_id);
  if (room_it == room_to_profile_.end()) {
    return std::string();
  }
  return KitNameForProfile(room_it->second);
}

absl::StatusOr<ProjectWallKitResolver::RoomTileTypes>
ProjectWallKitResolver::TileTypesForRoom(int room_id) const {
  RoomTileTypes result;
  const auto kit = KitNameForRoom(room_id);
  if (kit.empty())
    return result;
  ASSIGN_OR_RETURN(auto owner, ResolvePreviewKit(kits_dir_, kit));
  const auto& def = owner.definition;
  if ((HasNonNullField(def, "private_row") ||
       HasNonNullField(def, "share_row_kit")) &&
      HasNonNullField(def, "base_blockset")) {
    ASSIGN_OR_RETURN(
        result.base_blockset,
        ParseHexByteJson(def.at("base_blockset"), "base_blockset"));
  }
  if (!HasNonNullField(def, "tile_types"))
    return result;
  const auto& types = def.at("tile_types");
  if (!types.is_object())
    return absl::InvalidArgumentError(kit + ": expected tile_types object");
  for (const auto& [key, value] : types.items()) {
    ASSIGN_OR_RETURN(const auto tile, ParseHexUint(key));
    if (tile >= kTileAttributeTableSize)
      return absl::OutOfRangeError(kit + ": tile_types index " + key);
    ASSIGN_OR_RETURN(const auto attr, ParseHexByteJson(value, "tile_types"));
    if (!result.overrides.emplace(static_cast<uint16_t>(tile), attr).second)
      return absl::InvalidArgumentError(kit + ": duplicate tile_types index " +
                                        key);
  }
  return result;
}

std::string ProjectWallKitResolver::KitNameForProfile(
    std::string_view profile_name) const {
  const auto prof_it = profiles_.find(std::string(profile_name));
  if (prof_it == profiles_.end()) {
    return std::string();
  }
  return prof_it->second.kit;
}

absl::StatusOr<std::vector<ProjectWallKitResolver::GraphicsRoute>>
ProjectWallKitResolver::GraphicsRoutes(std::string_view kit) const {
  ASSIGN_OR_RETURN(auto owner, ResolvePreviewKit(kits_dir_, std::string(kit)));
  std::vector<GraphicsRoute> routes;
  for (const char* field : {"sheets", "oosg_remaps", "sync_streams"}) {
    auto rows = owner.definition.find(field);
    if (rows == owner.definition.end() || rows->is_null())
      continue;
    if (!rows->is_array())
      return absl::DataLossError("Malformed graphics routes");
    for (const auto& row : *rows) {
      if (!row.is_object())
        return absl::DataLossError("Malformed graphics route");
      GraphicsRoute route;
      for (auto [key, dest] :
           std::initializer_list<std::pair<const char*, int*>>{
               {"slot", &route.slot},
               {"remap_from", &route.expected_sheet},
               {"copy_of", &route.source_sheet},
               {"world", &route.world},
               {"oosg_sheet", &route.target_sheet}}) {
        if (HasNonNullField(row, key)) {
          ASSIGN_OR_RETURN(auto value, ParseHexByteJson(row.at(key), key));
          *dest = value;
        }
      }
      if (HasNonNullField(row, "sheet")) {
        ASSIGN_OR_RETURN(auto sheet,
                         ParseHexByteJson(row.at("sheet"), "sheet"));
        route.expected_sheet = sheet;
      }
      if (route.source_sheet < 0)
        route.source_sheet = route.expected_sheet;
      const auto asset = row.find("source"), symbol = row.find("symbol");
      if (asset != row.end() && asset->is_string())
        route.asset = asset->get<std::string>();
      else if (HasNonNullField(row, "stream_file"))
        route.asset = row.at("stream_file").get<std::string>();
      else if (symbol != row.end() && symbol->is_string()) {
        ASSIGN_OR_RETURN(
            auto donor,
            ResolveNamedKitSheet(kits_dir_, symbol->get<std::string>()));
        route.asset = donor["source"].get<std::string>();
        if (HasNonNullField(donor, "copy_of")) {
          ASSIGN_OR_RETURN(auto source,
                           ParseHexByteJson(donor.at("copy_of"), "copy_of"));
          route.source_sheet = source;
        }
      }
      routes.push_back(std::move(route));
    }
  }
  for (const auto& sheet : dungeon_base_sheets_) {
    const auto id = sheet.first;
    if (std::none_of(routes.begin(), routes.end(), [id](const auto& route) {
          return route.expected_sheet == id;
        })) {
      GraphicsRoute global;
      global.global_bg_sheet = true;
      global.expected_sheet = global.source_sheet = id;
      global.asset = DungeonBaseSheetPath(id).generic_string();
      routes.push_back(std::move(global));
    }
  }
  return routes;
}

absl::StatusOr<std::string> ProjectWallKitResolver::GraphicsSourceKitName(
    std::string_view kit_id) const {
  ASSIGN_OR_RETURN(auto owner,
                   ResolveKitGraphicsSource(kits_dir_, std::string(kit_id)));
  return std::move(owner.name);
}

std::string ProjectWallKitResolver::ProfileNameForKit(
    std::string_view kit_id) const {
  if (kit_id.empty()) {
    return std::string();
  }
  std::vector<std::string> matches;
  for (const auto& [name, spec] : profiles_) {
    if (spec.kit == kit_id || (spec.kit.empty() && spec.name == kit_id)) {
      matches.push_back(name);
    }
  }
  if (matches.empty()) {
    const std::string suffix = "_" + std::string(kit_id);
    for (const auto& [name, spec] : profiles_) {
      if (!spec.kit.empty() &&
          (kit_id.size() > spec.kit.size() &&
           kit_id.compare(kit_id.size() - spec.kit.size(), spec.kit.size(),
                          spec.kit) == 0 &&
           kit_id[kit_id.size() - spec.kit.size() - 1] == '_')) {
        matches.push_back(name);
      }
    }
  }
  if (matches.empty()) {
    return std::string();
  }
  std::sort(matches.begin(), matches.end());
  return matches.front();
}

std::string ProjectWallKitResolver::WordsFileForProfile(
    std::string_view profile_name) const {
  const auto prof_it = profiles_.find(std::string(profile_name));
  if (prof_it == profiles_.end() || prof_it->second.words.empty()) {
    return std::string();
  }
  return (wall_profiles_dir_ / prof_it->second.words).string();
}

std::vector<int> ProjectWallKitResolver::RoomsForProfile(
    std::string_view profile_name) const {
  std::vector<int> rooms;
  for (const auto& [room_id, mapped_profile] : room_to_profile_) {
    if (mapped_profile == profile_name) {
      rooms.push_back(room_id);
    }
  }
  std::sort(rooms.begin(), rooms.end());
  return rooms;
}

std::vector<std::string> ProjectWallKitResolver::ListProfiles() const {
  std::vector<std::string> out;
  out.reserve(profiles_.size());
  for (const auto& [name, _] : profiles_) {
    out.push_back(name);
  }
  std::sort(out.begin(), out.end());
  return out;
}

std::vector<std::string> ProjectWallKitResolver::ListKits() const {
  return std::vector<std::string>(kit_ids_.begin(), kit_ids_.end());
}

std::filesystem::path ProjectWallKitResolver::KitJsonPath(
    std::string_view kit_id) const {
  if (kit_id.empty() || kits_dir_.empty()) {
    return {};
  }
  auto path_or =
      ResolveSafeSubpath(kits_dir_, std::string(kit_id) + ".kit.json");
  if (!path_or.ok()) {
    return {};
  }
  return *path_or;
}

absl::Status ProjectWallKitResolver::LoadProfileWords(
    const ProfileSpec& spec, CachedProfileAssets& assets) const {
  ASSIGN_OR_RETURN(auto path,
                   ResolveSafeSubpath(wall_profiles_dir_, spec.words));
  ASSIGN_OR_RETURN(auto words, DungeonWallWordsFile::LoadFromFile(path));
  assets.profile_id = spec.id;
  assets.class_words = words.classes();

  // Match gen_wall_profiles.py before applying the kit's character map.
  // Door-flank columns retain their native inner words and flips. Only the
  // two cells extending into the ceiling get the ceiling tile.
  if (spec.blank_column_caps) {
    constexpr uint16_t kCeiling = 0x3C15;
    assets.class_words[0x005] = {kCeiling, 0x0960, 0x0940, 0x0970,
                                 kCeiling, 0x4960, 0x4940, 0x4970};
    assets.class_words[0x006] = {0x8970, 0x8940, 0x8960, kCeiling,
                                 0xC970, 0xC940, 0xC960, kCeiling};
    assets.class_words[0x065] = {kCeiling, 0x0961, 0x0941, 0x0971,
                                 kCeiling, 0x8961, 0x8941, 0x8971};
    assets.class_words[0x066] = {0x4971, 0x4941, 0x4961, kCeiling,
                                 0xC971, 0xC941, 0xC961, kCeiling};
  }
  return absl::OkStatus();
}

absl::Status ProjectWallKitResolver::ApplyKitFileToAssets(
    const std::string& kit_id, CachedProfileAssets* assets) const {
  ASSIGN_OR_RETURN(auto owner, ResolvePreviewKit(kits_dir_, kit_id));
  const auto& kit_json = owner.definition;
  const auto& kit_path = owner.path;
  const bool local_words = kit_id != owner.name;

  if (!local_words && assets->class_words.empty() &&
      HasNonNullField(kit_json, "profile") && kit_json["profile"].is_string()) {
    const auto prof_it = profiles_.find(kit_json["profile"].get<std::string>());
    if (prof_it != profiles_.end()) {
      RETURN_IF_ERROR(LoadProfileWords(prof_it->second, *assets));
    }
  }

  if (HasNonNullField(kit_json, "sync_style")) {
    auto sync_or = ParseHexByteJson(kit_json["sync_style"], "sync_style");
    if (!sync_or.ok()) {
      return sync_or.status();
    }
    assets->sync_style = *sync_or;
  }

  if (!local_words && HasNonNullField(kit_json, "char_map") &&
      kit_json["char_map"].is_object()) {
    std::unordered_map<uint16_t, uint16_t> char_map;
    for (const auto& [src_str, dst_json] : kit_json["char_map"].items()) {
      auto src_or = ParseHexWordJson(src_str, "char_map key");
      if (!src_or.ok()) {
        return src_or.status();
      }
      auto dst_or = ParseHexWordJson(dst_json, "char_map value");
      if (!dst_or.ok()) {
        return dst_or.status();
      }
      char_map[*src_or & 0x03FFu] = (*dst_or & 0x03FFu);
    }
    if (!char_map.empty() && !assets->class_words.empty()) {
      for (auto& [cls, words] : assets->class_words) {
        (void)cls;
        for (uint16_t& w : words) {
          const auto cm_it = char_map.find(w & 0x03FFu);
          if (cm_it != char_map.end()) {
            w = static_cast<uint16_t>((w & ~0x03FFu) | cm_it->second);
          }
        }
      }
    }
  }

  if (HasNonNullField(kit_json, "sheets") && kit_json["sheets"].is_array()) {
    for (const auto& sheet_entry : kit_json["sheets"]) {
      if (!sheet_entry.is_object()) {
        continue;
      }
      if (HasNonNullField(sheet_entry, "high_palette_chars") &&
          sheet_entry["high_palette_chars"].is_array()) {
        for (const auto& char_json : sheet_entry["high_palette_chars"]) {
          auto ch_or = ParseHexWordJson(char_json, "high_palette_chars");
          if (!ch_or.ok()) {
            return ch_or.status();
          }
          if (*ch_or >= 0x180u &&
              *ch_or < 0x180u + DungeonWallKitMetadata::kStaticSlot6TileLimit) {
            assets->slot6_high_palette |= uint64_t{1} << (*ch_or - 0x180u);
          }
        }
      }
      if (!HasNonNullField(sheet_entry, "source") ||
          !sheet_entry["source"].is_string()) {
        continue;
      }
      auto src_path_or = ResolveSafeSubpath(
          kits_dir_, sheet_entry["source"].get<std::string>());
      if (!src_path_or.ok()) {
        return src_path_or.status();
      }
      auto pixels_or = DecodeProjectSheetFile(*src_path_or);
      if (!pixels_or.ok()) {
        return pixels_or.status();
      }
      if (HasNonNullField(sheet_entry, "remap_from")) {
        auto rf_or = ParseHexByteJson(sheet_entry["remap_from"], "remap_from");
        if (!rf_or.ok()) {
          return rf_or.status();
        }
        assets->sheet_overrides[*rf_or] = std::move(*pixels_or);
      } else {
        if (HasNonNullField(sheet_entry, "sheet")) {
          auto sid_or = ParseHexByteJson(sheet_entry["sheet"], "sheet");
          if (!sid_or.ok()) {
            return sid_or.status();
          }
          if (HasNonNullField(sheet_entry, "copy_of")) {
            auto cp_or = ParseHexByteJson(sheet_entry["copy_of"], "copy_of");
            if (!cp_or.ok()) {
              return cp_or.status();
            }
            assets->sheet_overrides[*cp_or] = *pixels_or;
          }
          assets->sheet_overrides[*sid_or] = std::move(*pixels_or);
        } else if (HasNonNullField(sheet_entry, "copy_of")) {
          auto cp_or = ParseHexByteJson(sheet_entry["copy_of"], "copy_of");
          if (!cp_or.ok()) {
            return cp_or.status();
          }
          assets->sheet_overrides[*cp_or] = std::move(*pixels_or);
        }
      }
    }
  }

  if (HasNonNullField(kit_json, "oosg_remaps") &&
      kit_json["oosg_remaps"].is_array()) {
    for (const auto& remap_entry : kit_json["oosg_remaps"]) {
      if (!remap_entry.is_object() ||
          !HasNonNullField(remap_entry, "remap_from")) {
        continue;
      }
      auto rf_or = ParseHexByteJson(remap_entry["remap_from"], "remap_from");
      if (!rf_or.ok()) {
        return rf_or.status();
      }
      if (HasNonNullField(remap_entry, "source") &&
          remap_entry["source"].is_string()) {
        auto src_path_or = ResolveSafeSubpath(
            code_folder_, remap_entry["source"].get<std::string>());
        if (!src_path_or.ok()) {
          return src_path_or.status();
        }
        auto pixels_or = DecodeProjectSheetFile(*src_path_or);
        if (!pixels_or.ok()) {
          return pixels_or.status();
        }
        assets->sheet_overrides[*rf_or] = std::move(*pixels_or);
      } else if (HasNonNullField(remap_entry, "oosg_sheet")) {
        auto target_or =
            ParseHexByteJson(remap_entry["oosg_sheet"], "window_sheet");
        if (!target_or.ok()) {
          return target_or.status();
        }
        uint8_t world = 3;
        if (HasNonNullField(remap_entry, "world")) {
          auto w_or = ParseHexByteJson(remap_entry["world"], "world");
          if (!w_or.ok() ||
              *w_or >= DungeonWallKitMetadata::kMaxWindowWorldCount) {
            return absl::DataLossError(absl::StrFormat(
                "Invalid window world in %s", kit_path.string()));
          }
          world = *w_or;
        }
        assets->sheet_window_remaps[*rf_or] = {*target_or, world};
      }
    }
  }

  if (HasNonNullField(kit_json, "sync_streams") &&
      kit_json["sync_streams"].is_array()) {
    for (const auto& stream_entry : kit_json["sync_streams"]) {
      if (!stream_entry.is_object() ||
          !HasNonNullField(stream_entry, "remap_from")) {
        continue;
      }
      auto rf_or = ParseHexByteJson(stream_entry["remap_from"], "remap_from");
      if (!rf_or.ok()) {
        return rf_or.status();
      }
      std::string rel_path;
      for (const char* key : {"stream_file", "source", "file"}) {
        if (HasNonNullField(stream_entry, key) &&
            stream_entry[key].is_string()) {
          rel_path = stream_entry[key].get<std::string>();
          break;
        }
      }
      if (rel_path.empty()) {
        ASSIGN_OR_RETURN(
            auto sheet,
            ResolveNamedKitSheet(kits_dir_,
                                 stream_entry.value("symbol", std::string{})));
        ASSIGN_OR_RETURN(
            auto file,
            ResolveSafeSubpath(kits_dir_, sheet["source"].get<std::string>()));
        ASSIGN_OR_RETURN(assets->sheet_overrides[*rf_or],
                         DecodeProjectSheetFile(file));
        continue;
      }
      auto code_path_or = ResolveSafeSubpath(code_folder_, rel_path);
      if (!code_path_or.ok()) {
        return code_path_or.status();
      }
      std::filesystem::path target_path = *code_path_or;
      std::error_code ec;
      if (!std::filesystem::is_regular_file(target_path, ec)) {
        auto kit_rel_or = ResolveSafeSubpath(kits_dir_, rel_path);
        if (kit_rel_or.ok() &&
            std::filesystem::is_regular_file(*kit_rel_or, ec)) {
          target_path = *kit_rel_or;
        }
      }
      auto pixels_or = DecodeProjectSheetFile(target_path);
      if (!pixels_or.ok()) {
        return pixels_or.status();
      }
      assets->sheet_overrides[*rf_or] = std::move(*pixels_or);
    }
  }

  if (HasNonNullField(kit_json, "door_frames") &&
      kit_json["door_frames"].is_object()) {
    const auto& frame_config = kit_json["door_frames"];
    if (frame_config.contains("native_grand_exit_rooms")) {
      const auto& rooms = frame_config["native_grand_exit_rooms"];
      if (!rooms.is_array()) {
        return absl::InvalidArgumentError(
            "native_grand_exit_rooms must be an array of room IDs");
      }
      for (const auto& room : rooms) {
        ASSIGN_OR_RETURN(auto room_id,
                         ParseHexWordJson(room, "native_grand_exit_rooms"));
        const auto owner = room_to_profile_.find(room_id);
        if (owner == room_to_profile_.end() ||
            profiles_.at(owner->second).kit != kit_id ||
            !assets->native_grand_exit_rooms.insert(room_id).second) {
          return absl::InvalidArgumentError(
              "native_grand_exit_rooms must name unique rooms owned by the "
              "kit");
        }
      }
    }
    const nlohmann::json* df_json = &kit_json["door_frames"];
    nlohmann::json loaded_df;
    std::filesystem::path frame_source;
    for (const char* key : {"file", "json", "patterns_json"}) {
      if (HasNonNullField(*df_json, key) && (*df_json)[key].is_string()) {
        const std::string rel_path = (*df_json)[key].get<std::string>();
        auto df_path_or = ResolveSafeSubpath(kits_dir_, rel_path);
        if (!df_path_or.ok()) {
          return df_path_or.status();
        }
        std::filesystem::path resolved = *df_path_or;
        std::error_code ec;
        if (!std::filesystem::is_regular_file(resolved, ec)) {
          auto code_rel_or = ResolveSafeSubpath(code_folder_, rel_path);
          if (code_rel_or.ok()) {
            resolved = *code_rel_or;
          }
        }
        auto df_text_or = ReadTextFile(resolved);
        if (!df_text_or.ok()) {
          return df_text_or.status();
        }
        loaded_df = nlohmann::json::parse(*df_text_or, nullptr,
                                          /*allow_exceptions=*/false);
        if (loaded_df.is_discarded() || !loaded_df.is_object()) {
          return absl::DataLossError(absl::StrFormat(
              "Malformed door frames JSON: %s", resolved.string()));
        }
        df_json = &loaded_df;
        frame_source = resolved;
        break;
      }
    }

    ASSIGN_OR_RETURN(auto patterns,
                     ReadProjectDoorFrameSet(kit_json["door_frames"], *df_json,
                                             frame_source));
    if (!patterns.empty()) {
      assets->door_frames = std::move(patterns);
    }
  }

  const nlohmann::json* pal_json = nullptr;
  if (HasNonNullField(kit_json, "expanded_palette") &&
      kit_json["expanded_palette"].is_object()) {
    pal_json = &kit_json["expanded_palette"];
  } else if (HasNonNullField(kit_json, "palette") &&
             kit_json["palette"].is_object()) {
    pal_json = &kit_json["palette"];
  }
  if (pal_json != nullptr) {
    PaletteSpec pal_spec;
    if (HasNonNullField(*pal_json, "copy_of")) {
      auto cp_or = ParseHexByteJson((*pal_json)["copy_of"], "copy_of");
      if (!cp_or.ok()) {
        return cp_or.status();
      }
      pal_spec.copy_of = *cp_or;
    }
    if (HasNonNullField(*pal_json, "copy_offset")) {
      auto off_or = ParseHexWordJson((*pal_json)["copy_offset"], "copy_offset");
      if (!off_or.ok()) {
        return off_or.status();
      }
      pal_spec.copy_offset = *off_or;
    }
    if (HasNonNullField(*pal_json, "splices") &&
        (*pal_json)["splices"].is_array()) {
      for (const auto& sp : (*pal_json)["splices"]) {
        if (!sp.is_object() || !sp.contains("first") ||
            !sp["first"].is_number_integer() || !sp.contains("words") ||
            !sp["words"].is_array()) {
          return absl::DataLossError(absl::StrFormat(
              "Malformed palette splice in %s", kit_path.string()));
        }
        const int64_t first_val = sp["first"].get<int64_t>();
        if (first_val < 0 ||
            first_val >= DungeonWallKitMetadata::kExpandedPaletteWordCount) {
          return absl::DataLossError(absl::StrFormat(
              "Palette splice start %lld out of range in %s",
              static_cast<long long>(first_val), kit_path.string()));
        }
        PaletteSplice splice;
        splice.first = static_cast<size_t>(first_val);
        for (const auto& w_json : sp["words"]) {
          auto w_or = ParseHexWordJson(w_json, "splice word");
          if (!w_or.ok()) {
            return w_or.status();
          }
          splice.words.push_back(*w_or);
        }
        if (splice.first + splice.words.size() >
            DungeonWallKitMetadata::kExpandedPaletteWordCount) {
          return absl::DataLossError(absl::StrFormat(
              "Palette splice exceeds 90 words in %s", kit_path.string()));
        }
        pal_spec.splices.push_back(std::move(splice));
      }
    }
    assets->palette_spec = std::move(pal_spec);
  }
  return absl::OkStatus();
}

absl::StatusOr<const ProjectWallKitResolver::CachedProfileAssets*>
ProjectWallKitResolver::LoadProfileAssets(
    const std::string& profile_name) const {
  if (auto cached = cache_.find(profile_name); cached != cache_.end()) {
    return &cached->second;
  }

  const auto prof_it = profiles_.find(profile_name);
  if (prof_it == profiles_.end()) {
    return absl::NotFoundError(
        absl::StrFormat("Unknown wall profile '%s'", profile_name));
  }
  const ProfileSpec& spec = prof_it->second;

  CachedProfileAssets assets;
  RETURN_IF_ERROR(LoadProfileWords(spec, assets));

  // The wall compiler expands diag_both=face after reading the authored
  // classes. Colors follow characters from void to floor, even when flipped.
  if (spec.diagonal_face_palettes) {
    constexpr std::array<uint16_t, 5> chars = {0x49, 0x4A, 0x4B, 0x9C, 0xAB};
    for (int object = 0x15; object <= 0x20; ++object) {
      auto& words = assets.class_words[object];
      words.clear();
      const int direction = (object - 0x15) % 4;
      const bool flip_y = (direction & 1) != 0;
      const uint16_t flips =
          (flip_y ? 0x8000 : 0) | ((direction & 2) ? 0x4000 : 0);
      for (size_t i = 0; i < chars.size(); ++i) {
        const size_t index = flip_y ? chars.size() - i - 1 : i;
        const uint16_t palette = (*spec.diagonal_face_palettes)[index];
        words.push_back(flips | (palette << 10) | chars[index]);
      }
    }
  }
  if (!spec.kit.empty()) {
    absl::Status status = ApplyKitFileToAssets(spec.kit, &assets);
    if (!status.ok()) {
      return status;
    }
  }

  auto [inserted, _] = cache_.emplace(profile_name, std::move(assets));
  return &inserted->second;
}

absl::StatusOr<const ProjectWallKitResolver::CachedProfileAssets*>
ProjectWallKitResolver::LoadKitAssets(const std::string& kit_id) const {
  if (auto cached = kit_cache_.find(kit_id); cached != kit_cache_.end()) {
    return &cached->second;
  }

  CachedProfileAssets assets;
  const std::string matched_profile = ProfileNameForKit(kit_id);
  if (!matched_profile.empty()) {
    const auto prof_it = profiles_.find(matched_profile);
    if (prof_it != profiles_.end()) {
      if (prof_it->second.words.empty()) {
        assets.profile_id = prof_it->second.id;
      } else {
        RETURN_IF_ERROR(LoadProfileWords(prof_it->second, assets));
      }
    }
  }

  absl::Status status = ApplyKitFileToAssets(kit_id, &assets);
  if (!status.ok()) {
    return status;
  }

  auto [inserted, _] = kit_cache_.emplace(kit_id, std::move(assets));
  return &inserted->second;
}

absl::StatusOr<WallKitRoomProfile>
ProjectWallKitResolver::BuildWallKitRoomProfile(
    const CachedProfileAssets& assets, const Rom& rom) const {
  WallKitRoomProfile out;
  out.profile_id = assets.profile_id;
  out.blockset = DungeonWallKitMetadata::kNoOverride;
  out.palette = DungeonWallKitMetadata::kNoOverride;
  out.sync_style = assets.sync_style;
  out.slot6_high_palette = assets.slot6_high_palette;
  out.class_words = assets.class_words;
  out.sheet_overrides = assets.sheet_overrides;
  out.sheet_window_remaps = assets.sheet_window_remaps;
  // The build installs shared BG sheets before applying room-specific remaps.
  for (const auto& [id, pixels] : dungeon_base_sheets_)
    if (!out.sheet_window_remaps.contains(id) &&
        out.sheet_overrides.try_emplace(id, pixels).second)
      out.shared_base_sheets.insert(id);
  out.door_frames = assets.door_frames;

  if (assets.palette_spec.has_value()) {
    const PaletteSpec& pal_spec = *assets.palette_spec;
    uint16_t copy_offset = 0;
    if (pal_spec.copy_offset.has_value()) {
      copy_offset = *pal_spec.copy_offset;
    } else if (pal_spec.copy_of.has_value()) {
      auto word_or =
          rom.ReadWord(kDungeonPalettePointerTable + *pal_spec.copy_of);
      if (!word_or.ok()) {
        return word_or.status();
      }
      copy_offset = *word_or;
    } else {
      return absl::FailedPreconditionError(
          "Kit palette specification lacks copy_of and copy_offset");
    }

    const size_t pal_pc =
        static_cast<size_t>(PaletteAddress::kDungeonMain) + copy_offset;
    const auto& bytes = rom.vector();
    if (pal_pc > bytes.size() ||
        DungeonWallKitMetadata::kExpandedPaletteBytes > bytes.size() - pal_pc) {
      return absl::OutOfRangeError(absl::StrFormat(
          "Kit base palette offset 0x%04X out of ROM bounds", copy_offset));
    }
    out.expanded_palette_words.reserve(
        DungeonWallKitMetadata::kExpandedPaletteWordCount);
    for (size_t i = 0; i < DungeonWallKitMetadata::kExpandedPaletteWordCount;
         ++i) {
      const uint16_t w =
          static_cast<uint16_t>(bytes[pal_pc + i * 2]) |
          (static_cast<uint16_t>(bytes[pal_pc + i * 2 + 1]) << 8);
      out.expanded_palette_words.push_back(w);
    }
    for (const auto& splice : pal_spec.splices) {
      for (size_t i = 0; i < splice.words.size(); ++i) {
        out.expanded_palette_words[splice.first + i] = splice.words[i];
      }
    }
  }

  return out;
}

absl::StatusOr<std::optional<WallKitRoomProfile>>
ProjectWallKitResolver::ResolveForRoom(int room_id, const Rom& rom) const {
  const auto room_it = room_to_profile_.find(room_id);
  if (room_it == room_to_profile_.end()) {
    return std::nullopt;
  }
  ASSIGN_OR_RETURN(auto assets, LoadProfileAssets(room_it->second));
  ASSIGN_OR_RETURN(auto profile, BuildWallKitRoomProfile(*assets, rom));
  if (room_preview_rules::MatchesProfile(room_id, profile)) {
    const auto kit = KitNameForRoom(room_id);
    if (room_preview_rules::MatchesProjectSelector(
            room_it->second, kit, KitJsonPath(kit), code_folder_)) {
      ASSIGN_OR_RETURN(
          const auto sheet,
          ResolveSafeSubpath(kits_dir_, room_preview_rules::kRoomSheet));
      ASSIGN_OR_RETURN(auto pixels, DecodeTextSheetGrid(sheet));
      room_preview_rules::AttachVerifiedSheet(std::move(pixels), profile);
    }
  }
  if (assets->native_grand_exit_rooms.contains(room_id) &&
      profile.door_frames) {
    profile.door_frames->grand_exit_s.clear();
  }
  return std::optional<WallKitRoomProfile>(std::move(profile));
}

absl::StatusOr<std::optional<WallKitRoomProfile>>
ProjectWallKitResolver::ResolveForProfile(std::string_view profile_name,
                                          const Rom& rom) const {
  const std::string key(profile_name);
  if (profiles_.count(key) == 0) {
    return std::nullopt;
  }
  auto assets_or = LoadProfileAssets(key);
  if (!assets_or.ok()) {
    return assets_or.status();
  }
  auto profile_or = BuildWallKitRoomProfile(**assets_or, rom);
  if (!profile_or.ok()) {
    return profile_or.status();
  }
  return std::optional<WallKitRoomProfile>(std::move(*profile_or));
}

absl::StatusOr<std::optional<WallKitRoomProfile>>
ProjectWallKitResolver::ResolveForKit(std::string_view kit_id,
                                      const Rom& rom) const {
  const std::string key(kit_id);
  if (!HasKit(kit_id)) {
    return std::nullopt;
  }
  auto assets_or = LoadKitAssets(key);
  if (!assets_or.ok()) {
    return assets_or.status();
  }
  auto resolved = BuildWallKitRoomProfile(**assets_or, rom);
  if (!resolved.ok()) {
    return resolved.status();
  }
  return std::optional<WallKitRoomProfile>(std::move(*resolved));
}

namespace {

absl::Status ReadRomDungeonPaletteWords(
    const Rom& rom, std::optional<uint8_t> copy_of,
    std::optional<uint16_t> copy_offset, uint8_t* out_copy_of,
    uint16_t* out_copy_offset,
    std::array<uint16_t, DungeonWallKitMetadata::kExpandedPaletteWordCount>*
        out_words) {
  uint8_t resolved_copy_of = copy_of.value_or(0);
  uint16_t resolved_offset = 0;
  if (copy_offset.has_value()) {
    resolved_offset = *copy_offset;
  } else {
    auto word_or = rom.ReadWord(kDungeonPalettePointerTable + resolved_copy_of);
    if (!word_or.ok()) {
      return word_or.status();
    }
    resolved_offset = *word_or;
  }

  const size_t pal_pc =
      static_cast<size_t>(PaletteAddress::kDungeonMain) + resolved_offset;
  const auto& bytes = rom.vector();
  if (pal_pc > bytes.size() ||
      DungeonWallKitMetadata::kExpandedPaletteBytes > bytes.size() - pal_pc) {
    return absl::OutOfRangeError(absl::StrFormat(
        "Kit base palette offset 0x%04X out of ROM bounds", resolved_offset));
  }
  for (size_t i = 0; i < DungeonWallKitMetadata::kExpandedPaletteWordCount;
       ++i) {
    (*out_words)[i] = static_cast<uint16_t>(bytes[pal_pc + i * 2]) |
                      (static_cast<uint16_t>(bytes[pal_pc + i * 2 + 1]) << 8);
  }
  if (out_copy_of != nullptr) {
    *out_copy_of = resolved_copy_of;
  }
  if (out_copy_offset != nullptr) {
    *out_copy_offset = resolved_offset;
  }
  return absl::OkStatus();
}

}  // namespace

absl::StatusOr<KitPaletteDocument> LoadKitPaletteDocument(
    const std::filesystem::path& kit_json_path, const Rom& rom) {
  if (!rom.is_loaded()) {
    return absl::FailedPreconditionError("Load a ROM to resolve kit palettes");
  }
  auto text_or = ReadTextFile(kit_json_path);
  if (!text_or.ok()) {
    return text_or.status();
  }
  const auto kit_json = nlohmann::json::parse(*text_or, nullptr,
                                              /*allow_exceptions=*/false);
  if (kit_json.is_discarded() || !kit_json.is_object()) {
    return absl::DataLossError(
        absl::StrFormat("Malformed kit file: %s", kit_json_path.string()));
  }

  KitPaletteDocument doc;
  doc.kit_json_path = kit_json_path;
  if (HasNonNullField(kit_json, "kit") && kit_json["kit"].is_string()) {
    doc.kit_id = kit_json["kit"].get<std::string>();
  } else {
    doc.kit_id = kit_json_path.stem().stem().string();
  }

  const nlohmann::json* pal_json = nullptr;
  if (HasNonNullField(kit_json, "expanded_palette") &&
      kit_json["expanded_palette"].is_object()) {
    doc.target_field = "expanded_palette";
    pal_json = &kit_json["expanded_palette"];
  } else if (HasNonNullField(kit_json, "palette") &&
             kit_json["palette"].is_object()) {
    doc.target_field = "palette";
    pal_json = &kit_json["palette"];
  } else {
    doc.target_field = "expanded_palette";
  }

  std::optional<uint8_t> copy_of;
  std::optional<uint16_t> copy_offset;
  if (pal_json != nullptr) {
    if (HasNonNullField(*pal_json, "id")) {
      auto id_or = ParseHexByteJson((*pal_json)["id"], "id");
      if (!id_or.ok()) {
        return id_or.status();
      }
      doc.palette_id = *id_or;
    }
    if (HasNonNullField(*pal_json, "copy_of")) {
      auto cp_or = ParseHexByteJson((*pal_json)["copy_of"], "copy_of");
      if (!cp_or.ok()) {
        return cp_or.status();
      }
      copy_of = *cp_or;
    }
    if (HasNonNullField(*pal_json, "copy_offset")) {
      auto off_or = ParseHexWordJson((*pal_json)["copy_offset"], "copy_offset");
      if (!off_or.ok()) {
        return off_or.status();
      }
      copy_offset = *off_or;
    }
  } else if (HasNonNullField(kit_json, "base_palette")) {
    auto bp_or = ParseHexByteJson(kit_json["base_palette"], "base_palette");
    if (!bp_or.ok()) {
      return bp_or.status();
    }
    copy_of = *bp_or;
  }

  auto base_status =
      ReadRomDungeonPaletteWords(rom, copy_of, copy_offset, &doc.copy_of,
                                 &doc.copy_offset, &doc.base_words);
  if (!base_status.ok()) {
    return base_status;
  }
  doc.words = doc.base_words;

  if (pal_json != nullptr && pal_json->contains("splices") &&
      (*pal_json)["splices"].is_array()) {
    for (const auto& sp : (*pal_json)["splices"]) {
      if (!sp.is_object() || !sp.contains("first") ||
          !sp["first"].is_number_integer() || !sp.contains("words") ||
          !sp["words"].is_array()) {
        return absl::DataLossError(absl::StrFormat(
            "Malformed palette splice in %s", kit_json_path.string()));
      }
      const int64_t first_val = sp["first"].get<int64_t>();
      if (first_val < 0 ||
          first_val >= DungeonWallKitMetadata::kExpandedPaletteWordCount) {
        return absl::DataLossError(absl::StrFormat(
            "Palette splice start %lld out of range in %s",
            static_cast<long long>(first_val), kit_json_path.string()));
      }
      const size_t first = static_cast<size_t>(first_val);
      const auto& sp_words = sp["words"];
      if (first + sp_words.size() >
          DungeonWallKitMetadata::kExpandedPaletteWordCount) {
        return absl::DataLossError(absl::StrFormat(
            "Palette splice exceeds 90 words in %s", kit_json_path.string()));
      }
      for (size_t i = 0; i < sp_words.size(); ++i) {
        auto w_or = ParseHexWordJson(sp_words[i], "splice word");
        if (!w_or.ok()) {
          return w_or.status();
        }
        doc.words[first + i] = *w_or;
      }
    }
  }

  return doc;
}

std::vector<KitPaletteSplice> BuildMinimalPaletteSplices(
    const std::array<uint16_t,
                     DungeonWallKitMetadata::kExpandedPaletteWordCount>&
        base_words,
    const std::array<
        uint16_t, DungeonWallKitMetadata::kExpandedPaletteWordCount>& words) {
  std::vector<KitPaletteSplice> splices;
  size_t i = 0;
  while (i < DungeonWallKitMetadata::kExpandedPaletteWordCount) {
    if (words[i] == base_words[i]) {
      ++i;
      continue;
    }
    KitPaletteSplice splice;
    splice.first = i;
    while (i < DungeonWallKitMetadata::kExpandedPaletteWordCount &&
           words[i] != base_words[i]) {
      splice.words.push_back(words[i]);
      ++i;
    }
    splices.push_back(std::move(splice));
  }
  return splices;
}

absl::Status SaveKitPaletteDocument(const KitPaletteDocument& doc) {
  if (doc.kit_json_path.empty()) {
    return absl::InvalidArgumentError("Kit JSON path is empty");
  }
  auto text_or = ReadTextFile(doc.kit_json_path);
  if (!text_or.ok()) {
    return text_or.status();
  }
  auto kit_json = nlohmann::json::parse(*text_or, nullptr,
                                        /*allow_exceptions=*/false);
  if (kit_json.is_discarded() || !kit_json.is_object()) {
    return absl::DataLossError(
        absl::StrFormat("Malformed kit file: %s", doc.kit_json_path.string()));
  }

  const std::string field =
      doc.target_field.empty() ? "expanded_palette" : doc.target_field;
  nlohmann::json& pal_obj = kit_json[field];
  if (!pal_obj.is_object()) {
    pal_obj = nlohmann::json::object();
  }
  if (doc.palette_id.has_value() && !pal_obj.contains("id")) {
    pal_obj["id"] = absl::StrFormat("0x%02X", *doc.palette_id);
  }
  if (!pal_obj.contains("copy_of") || pal_obj["copy_of"].is_null()) {
    pal_obj["copy_of"] = absl::StrFormat("0x%02X", doc.copy_of);
  }
  if (!pal_obj.contains("copy_offset") || pal_obj["copy_offset"].is_null()) {
    pal_obj["copy_offset"] = absl::StrFormat("0x%04X", doc.copy_offset);
  }

  nlohmann::json splices_json = nlohmann::json::array();
  for (const auto& sp : BuildMinimalPaletteSplices(doc.base_words, doc.words)) {
    nlohmann::json entry = nlohmann::json::object();
    entry["first"] = sp.first;
    nlohmann::json words_arr = nlohmann::json::array();
    for (uint16_t w : sp.words) {
      words_arr.push_back(absl::StrFormat("$%04X", w));
    }
    entry["words"] = std::move(words_arr);
    splices_json.push_back(std::move(entry));
  }
  pal_obj["splices"] = std::move(splices_json);

  const std::filesystem::path tmp_path(doc.kit_json_path.string() + ".tmp");
  {
    std::ofstream out(tmp_path, std::ios::binary | std::ios::trunc);
    if (!out) {
      return absl::InternalError(absl::StrFormat(
          "Cannot open temporary kit file for write: %s", tmp_path.string()));
    }
    out << kit_json.dump(1) << '\n';
    out.flush();
    if (!out.good()) {
      std::error_code rm_ec;
      std::filesystem::remove(tmp_path, rm_ec);
      return absl::InternalError(
          absl::StrFormat("Failed writing kit file: %s", tmp_path.string()));
    }
  }
  std::error_code ec;
  std::filesystem::rename(tmp_path, doc.kit_json_path, ec);
  if (ec) {
    std::error_code rm_ec;
    std::filesystem::remove(tmp_path, rm_ec);
    return absl::InternalError(
        absl::StrFormat("Failed replacing kit file %s: %s",
                        doc.kit_json_path.string(), ec.message()));
  }
  return absl::OkStatus();
}

}  // namespace yaze::zelda3
