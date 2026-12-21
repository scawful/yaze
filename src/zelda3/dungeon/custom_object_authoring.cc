#include "zelda3/dungeon/custom_object_authoring.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <fstream>
#include <iterator>
#include <system_error>
#include <utility>

#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "core/source_artifact_publisher.h"
#include "util/log.h"
#include "util/macro.h"

namespace yaze::zelda3 {
namespace {

namespace fs = std::filesystem;

struct Line {
  size_t begin = 0;       // Offset of the first character.
  size_t end = 0;         // Offset just past the newline (or end of text).
  std::string_view text;  // Without the newline.
};

std::vector<Line> SplitLines(std::string_view text) {
  std::vector<Line> lines;
  size_t pos = 0;
  while (pos < text.size()) {
    const size_t nl = text.find('\n', pos);
    const size_t content_end = nl == std::string_view::npos ? text.size() : nl;
    size_t visible_end = content_end;
    if (visible_end > pos && text[visible_end - 1] == '\r') {
      --visible_end;
    }
    lines.push_back({pos, nl == std::string_view::npos ? text.size() : nl + 1,
                     text.substr(pos, visible_end - pos)});
    pos = nl == std::string_view::npos ? text.size() : nl + 1;
  }
  return lines;
}

std::string_view StripComment(std::string_view line) {
  const size_t semi = line.find(';');
  return semi == std::string_view::npos ? line : line.substr(0, semi);
}

std::string_view Trim(std::string_view s) {
  while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) {
    s.remove_prefix(1);
  }
  while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) {
    s.remove_suffix(1);
  }
  return s;
}

std::string LeadingWhitespace(std::string_view line) {
  size_t n = 0;
  while (n < line.size() && (line[n] == ' ' || line[n] == '\t')) {
    ++n;
  }
  return std::string(line.substr(0, n));
}

bool IsIdentChar(char c) {
  return std::isalnum(static_cast<unsigned char>(c)) || c == '_';
}

bool IsIdentifier(std::string_view s) {
  if (s.empty() || std::isdigit(static_cast<unsigned char>(s.front()))) {
    return false;
  }
  return std::all_of(s.begin(), s.end(), IsIdentChar);
}

// "CustomObjectHandler:" at column 0 (optionally followed by a comment).
std::optional<std::string_view> TopLevelLabel(std::string_view line) {
  if (line.empty() ||
      !(std::isalpha(static_cast<unsigned char>(line[0])) || line[0] == '_')) {
    return std::nullopt;
  }
  const std::string_view code = Trim(StripComment(line));
  if (code.size() < 2 || code.back() != ':') {
    return std::nullopt;
  }
  const std::string_view name = code.substr(0, code.size() - 1);
  if (!IsIdentifier(name)) {
    return std::nullopt;
  }
  return name;
}

int ObjectIdForHandler(std::string_view label) {
  if (label == "CustomObjectHandler")
    return 0x31;
  if (label == "CustomObjectHandler2")
    return 0x32;
  if (label == "SpriteObjectsDraw")
    return 0x54;
  if (label == "CustomObjectHandler3")
    return 0x6E;
  return -1;
}

std::string FormatSubtypeComment(int subtype, bool decimal) {
  return decimal ? absl::StrFormat("%02d", subtype)
                 : absl::StrFormat("%02X", subtype);
}

bool EqualsIgnoreCase(std::string_view a, std::string_view b) {
  return absl::AsciiStrToLower(a) == absl::AsciiStrToLower(b);
}

struct ParsedDw {
  std::string label;
  std::optional<std::string> comment;  // Trimmed text after ';'.
  int comment_column = -1;
};

absl::StatusOr<ParsedDw> ParseDwLine(std::string_view line) {
  ParsedDw parsed;
  const size_t semi = line.find(';');
  if (semi != std::string_view::npos) {
    parsed.comment_column = static_cast<int>(semi);
    parsed.comment = std::string(Trim(line.substr(semi + 1)));
  }
  std::string_view code = Trim(StripComment(line));
  if (code.size() < 3 || code.substr(0, 2) != "dw" ||
      !std::isspace(static_cast<unsigned char>(code[2]))) {
    return absl::InvalidArgumentError("not a dw line");
  }
  code = Trim(code.substr(2));
  constexpr std::string_view kSuffix = "-.ObjData";
  if (code.size() <= kSuffix.size() + 1 || code.front() != '.' ||
      code.substr(code.size() - kSuffix.size()) != kSuffix) {
    return absl::InvalidArgumentError("dw entry is not .Label-.ObjData");
  }
  const std::string_view label =
      code.substr(1, code.size() - kSuffix.size() - 1);
  if (!IsIdentifier(label)) {
    return absl::InvalidArgumentError("dw entry label is not an identifier");
  }
  parsed.label = std::string(label);
  return parsed;
}

absl::StatusOr<std::string> ReadText(const fs::path& path) {
  std::ifstream input(path, std::ios::binary);
  if (!input) {
    return absl::NotFoundError(absl::StrCat("Cannot read ", path.string()));
  }
  return std::string(std::istreambuf_iterator<char>(input), {});
}

// Read just the supported Oracle include path and literal tile table. Never
// execute assembly or guess the outcome of a conditional around the patch.
std::optional<std::array<uint16_t, 4>> ReadGlovePotWords(
    const fs::path& root, const fs::path& objects) {
  if (root.empty() || objects.lexically_normal() !=
                          CustomObjectSourceDataFolder(root).lexically_normal())
    return std::nullopt;
  auto lines = [](const fs::path& path) {
    std::vector<std::string> result;
    auto text = ReadText(path);
    if (text.ok()) {
      for (const auto& line : SplitLines(*text)) {
        std::string code(Trim(StripComment(line.text)));
        absl::RemoveExtraAsciiWhitespace(&code);
        if (!code.empty())
          result.push_back(std::move(code));
      }
    }
    return result;
  };
  const auto flags = lines(root / "Config/module_flags.asm");
  const auto main = lines(root / "Oracle_main.asm");
  const auto modules = lines(root / "Dungeons/dungeons.asm");
  const auto handler = lines(CustomObjectHandlerSourcePath(root));
  // Only accept a unique occurrence at the expected conditional depth.
  auto locate = [](const auto& source, std::string_view target, int depth) {
    size_t hit = source.size();
    int level = 0;
    for (size_t i = 0; i < source.size(); ++i) {
      const auto& line = source[i];
      if (line == target || (target.starts_with("org ") &&
                             absl::EqualsIgnoreCase(line, target))) {
        if (level != depth || hit != source.size())
          return source.size();
        hit = i;
      }
      if (line.starts_with("if ") || line.starts_with("macro ") ||
          line.starts_with("while "))
        ++level;
      if (line == "endif" || line == "endmacro" || line == "endwhile")
        --level;
      if (level < 0 || (line.starts_with("!DISABLE_DUNGEON") && line != target))
        return source.size();
    }
    return level == 0 ? hit : source.size();
  };
  const auto include = locate(main, "incsrc \"Dungeons/dungeons.asm\"", 1);
  if (include == main.size())
    return std::nullopt;
  // Logging is optional and does not select the dungeon module.
  size_t guard = include;
  if (guard && main[guard - 1].starts_with("%log_section(") &&
      main[guard - 1].ends_with(")") &&
      main[guard - 1].find(':') == std::string::npos)
    --guard;
  if (!guard || main[guard - 1] != "if !DISABLE_DUNGEON == 0" ||
      locate(flags, "!DISABLE_DUNGEON = 0", 0) == flags.size() ||
      locate(main, "incsrc \"Config/module_flags.asm\"", 0) >= include ||
      locate(modules, "incsrc \"Dungeons/Objects/object_handler.asm\"", 0) ==
          modules.size())
    return std::nullopt;
  const auto org = locate(handler, "org $00A9AC", 0);
  if (org == handler.size())
    return std::nullopt;
  std::string block = handler[org];
  for (size_t i = org + 1;
       i < handler.size() && !handler[i].starts_with("org "); ++i)
    absl::StrAppend(&block, "\n", handler[i]);
  auto table = ParseDungeonTilePatterns(block);
  if (!table.ok() || table->words.size() != 4)
    return std::nullopt;
  std::array<uint16_t, 4> words;
  for (size_t i = 0; i < words.size(); ++i) {
    auto it = table->words.find(0x29AC + 2 * i);
    if (it == table->words.end())
      return std::nullopt;
    words[i] = it->second;
  }
  return words;
}

absl::StatusOr<std::optional<std::vector<uint8_t>>> ReadOptionalBytes(
    const fs::path& path) {
  std::error_code ec;
  const auto status = fs::symlink_status(path, ec);
  if (ec || status.type() == fs::file_type::not_found) {
    return std::optional<std::vector<uint8_t>>{};
  }
  if (status.type() != fs::file_type::regular) {
    return absl::FailedPreconditionError(
        absl::StrCat("Not a regular file: ", path.string()));
  }
  std::ifstream input(path, std::ios::binary);
  if (!input) {
    return absl::PermissionDeniedError(
        absl::StrCat("Cannot read ", path.string()));
  }
  return std::optional<std::vector<uint8_t>>(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(input), {}));
}

bool ValidNewFilename(std::string_view filename) {
  if (filename.size() < 5 || filename.substr(filename.size() - 4) != ".bin") {
    return false;
  }
  const std::string_view stem = filename.substr(0, filename.size() - 4);
  return !stem.empty() && std::all_of(stem.begin(), stem.end(), [](char c) {
    return std::islower(static_cast<unsigned char>(c)) ||
           std::isdigit(static_cast<unsigned char>(c)) || c == '_';
  });
}

}  // namespace

std::string_view CustomObjectHandlerLabel(int object_id) {
  switch (object_id) {
    case 0x31:
      return "CustomObjectHandler";
    case 0x32:
      return "CustomObjectHandler2";
    case 0x54:
      return "SpriteObjectsDraw";
    case 0x6E:
      return "CustomObjectHandler3";
    default:
      return {};
  }
}

fs::path CustomObjectHandlerSourcePath(const fs::path& code_folder) {
  return code_folder / "Dungeons" / "Objects" / "object_handler.asm";
}

fs::path CustomObjectSourceDataFolder(const fs::path& code_folder) {
  return code_folder / "Dungeons" / "Objects" / "Data";
}

const CustomObjectSourceTable* CustomObjectSourceTables::Find(
    int object_id) const {
  for (const auto& table : tables) {
    if (table.object_id == object_id) {
      return &table;
    }
  }
  return nullptr;
}

static absl::StatusOr<CustomObjectSourceTables> ParseHandlerTables(
    std::string_view asm_text, bool prison_companion) {
  const auto lines = SplitLines(asm_text);
  const std::string newline =
      asm_text.find("\r\n") != std::string_view::npos ? "\r\n" : "\n";

  CustomObjectSourceTables result;
  for (size_t i = 0; i < lines.size(); ++i) {
    const auto handler = TopLevelLabel(lines[i].text);
    if (!handler) {
      continue;
    }
    const int object_id = ObjectIdForHandler(*handler);
    if (object_id < 0) {
      continue;
    }
    if (result.Find(object_id) != nullptr) {
      return absl::InvalidArgumentError(
          absl::StrCat("object_handler.asm declares ", *handler, " twice"));
    }

    // The block ends at a column-0 '}' or the next top-level label.
    size_t block_end = i + 1;
    for (; block_end < lines.size(); ++block_end) {
      const std::string_view text = lines[block_end].text;
      if ((!text.empty() && text[0] == '}') || TopLevelLabel(text)) {
        break;
      }
    }

    CustomObjectSourceTable table;
    table.object_id = object_id;
    table.handler = std::string(*handler);
    table.newline = newline;

    enum class Section { kNone, kOffset, kData };
    Section section = Section::kNone;
    bool saw_offset = false;
    bool saw_data = false;
    std::vector<ParsedDw> dws;
    std::vector<std::pair<std::string, std::string>> data;  // label, incbin
    std::optional<std::string> pending_label;
    bool pending_inline_data = false;
    size_t last_dw_line = 0;
    size_t last_incbin_line = 0;

    for (size_t j = i + 1; j < block_end; ++j) {
      const std::string_view text = lines[j].text;
      const std::string_view code = Trim(StripComment(text));
      if (code == ".ObjOffset") {
        if (saw_offset) {
          return absl::InvalidArgumentError(
              absl::StrCat(*handler, " has more than one .ObjOffset table"));
        }
        section = Section::kOffset;
        saw_offset = true;
        continue;
      }
      if (code == ".ObjData") {
        if (saw_data) {
          return absl::InvalidArgumentError(
              absl::StrCat(*handler, " has more than one .ObjData block"));
        }
        section = Section::kData;
        saw_data = true;
        continue;
      }
      if (section == Section::kNone || code.empty()) {
        continue;
      }
      if (section == Section::kOffset) {
        auto dw = ParseDwLine(text);
        if (!dw.ok()) {
          return absl::InvalidArgumentError(absl::StrFormat(
              "%s .ObjOffset line %d is not `dw .Label-.ObjData`: %s", *handler,
              static_cast<int>(j + 1), std::string(text)));
        }
        // Indent and comment column follow the last entry, the one a new
        // line is appended after.
        table.offset_indent = LeadingWhitespace(text);
        table.comment_column = dw->comment_column;
        dws.push_back(std::move(*dw));
        last_dw_line = j;
        continue;
      }
      // Data section.
      if (code.front() == '.' && IsIdentifier(code.substr(1))) {
        if (pending_label) {
          if (pending_inline_data) {
            data.emplace_back(*pending_label, std::string{});
            pending_label.reset();
            pending_inline_data = false;
          } else {
            return absl::InvalidArgumentError(absl::StrFormat(
                "%s .ObjData label .%s has no incbin before line %d", *handler,
                *pending_label, static_cast<int>(j + 1)));
          }
        }
        if (prison_companion &&
            std::any_of(data.begin(), data.end(), [&](const auto& item) {
              return item.first == code.substr(1);
            })) {
          return absl::InvalidArgumentError("Duplicate prison object label");
        }
        pending_label = std::string(code.substr(1));
        pending_inline_data = false;
        table.label_indent = LeadingWhitespace(text);
        continue;
      }
      // The prison companion samples the tilemap at $7E2000.
      // Recognize its exact four rows and terminator only in the read path.
      // Never pass a made-up incbin path to the authoring or append logic.
      if (prison_companion && object_id == 0x6E &&
          pending_label == "MinishWallHole" && code.starts_with("dw ")) {
        if (dws.size() < 2 || dws[1].label != *pending_label ||
            std::count_if(dws.begin(), dws.end(), [&](const auto& dw) {
              return dw.label == *pending_label;
            }) != 1) {
          return absl::InvalidArgumentError("Unexpected inline crawl-hole slot");
        }
        constexpr std::string_view rows[] = {
            "dw $8003, $FFFF, $FFFF, $FFFF",
            "dw $8003, $FFFF, $FFFF, $FFFF",
            "dw $8003, $0000, $0983, $0984",
            "dw $8003, $0000, $0985, $0986",
            "dw $0000",
        };
        size_t cursor = j;
        for (const auto row : rows) {
          while (cursor < block_end &&
                 Trim(StripComment(lines[cursor].text)).empty()) {
            ++cursor;
          }
          if (cursor == block_end ||
              Trim(StripComment(lines[cursor].text)) != row) {
            return absl::InvalidArgumentError(
                "Unrecognized inline MinishWallHole data");
          }
          ++cursor;
        }
        data.emplace_back(*pending_label, std::string{});
        pending_label.reset();
        j = cursor - 1;
        last_incbin_line = j;
        continue;
      }
      if (code.size() > 7 && code.substr(0, 6) == "incbin" &&
          std::isspace(static_cast<unsigned char>(code[6]))) {
        if (!pending_label) {
          return absl::InvalidArgumentError(absl::StrFormat(
              "%s .ObjData line %d has an incbin without a label", *handler,
              static_cast<int>(j + 1)));
        }
        data.emplace_back(*pending_label, std::string(Trim(code.substr(6))));
        pending_label.reset();
        pending_inline_data = false;
        table.incbin_indent = LeadingWhitespace(text);
        last_incbin_line = j;
        continue;
      }
      const bool is_inline_directive =
          code.size() > 3 &&
          (code.substr(0, 2) == "dw" || code.substr(0, 2) == "db" ||
           code.substr(0, 2) == "dl" || code.substr(0, 2) == "dd") &&
          std::isspace(static_cast<unsigned char>(code[2]));
      if (is_inline_directive && pending_label) {
        pending_inline_data = true;
        last_incbin_line = j;
        continue;
      }
      return absl::InvalidArgumentError(absl::StrFormat(
          "%s .ObjData line %d is not a label or incbin: %s", *handler,
          static_cast<int>(j + 1), std::string(text)));
    }

    if (pending_label && pending_inline_data) {
      data.emplace_back(*pending_label, std::string{});
      pending_label.reset();
      pending_inline_data = false;
    }

    if (!saw_offset || !saw_data || dws.empty() || data.empty()) {
      return absl::InvalidArgumentError(absl::StrCat(
          *handler, " has no recognizable .ObjOffset/.ObjData tables"));
    }
    if (pending_label) {
      return absl::InvalidArgumentError(absl::StrFormat(
          "%s .ObjData label .%s has no incbin", *handler, *pending_label));
    }
    if (dws.size() > static_cast<size_t>(kCustomObjectSubtypeCapacity)) {
      return absl::InvalidArgumentError(absl::StrFormat(
          "%s declares %d subtypes; the 4-bit index allows %d", *handler,
          static_cast<int>(dws.size()), kCustomObjectSubtypeCapacity));
    }

    for (size_t s = 0; s < dws.size(); ++s) {
      const auto match = std::find_if(
          data.begin(), data.end(),
          [&](const auto& entry) { return entry.first == dws[s].label; });
      if (match == data.end()) {
        return absl::InvalidArgumentError(absl::StrFormat(
            "%s .ObjOffset entry %02X names .%s, which .ObjData lacks",
            *handler, static_cast<int>(s), dws[s].label));
      }
      CustomObjectSourceEntry entry;
      entry.subtype = static_cast<int>(s);
      entry.label = dws[s].label;
      entry.incbin_path = match->second;
      entry.filename = entry.incbin_path;
      const size_t slash = entry.incbin_path.rfind('/');
      if (slash != std::string::npos) {
        table.incbin_prefix = entry.incbin_path.substr(0, slash + 1);
        entry.filename = entry.incbin_path.substr(slash + 1);
      }
      table.entries.push_back(std::move(entry));

      // Decimal comments are recognizable from any index >= 10.
      if (s >= 10 && dws[s].comment.has_value()) {
        if (*dws[s].comment == absl::StrFormat("%02d", static_cast<int>(s))) {
          table.comment_decimal = true;
        }
      }
    }

    table.offset_insert_pos = lines[last_dw_line].end;
    table.data_insert_pos = lines[last_incbin_line].end;
    result.tables.push_back(std::move(table));
    i = block_end;
  }
  return result;
}

absl::StatusOr<CustomObjectSourceTables> ParseCustomObjectHandlerSource(
    std::string_view asm_text) {
  return ParseHandlerTables(asm_text, /*prison_companion=*/false);
}

absl::StatusOr<CustomObjectNames> MakeCustomObjectNames(
    std::string_view display_name) {
  std::string_view name = Trim(display_name);
  if (name.size() > 4 &&
      EqualsIgnoreCase(name.substr(name.size() - 4), ".bin")) {
    name.remove_suffix(4);
  }
  if (name.empty()) {
    return absl::InvalidArgumentError("Enter a name for the new object");
  }
  if (name.size() > 48) {
    return absl::InvalidArgumentError("Names are limited to 48 characters");
  }
  std::vector<std::string> words;
  std::string current;
  for (char c : name) {
    if (std::isalnum(static_cast<unsigned char>(c))) {
      current.push_back(c);
    } else if (!current.empty()) {
      words.push_back(std::move(current));
      current.clear();
    }
  }
  if (!current.empty()) {
    words.push_back(std::move(current));
  }
  if (words.empty()) {
    return absl::InvalidArgumentError("Names need at least one letter");
  }
  if (!std::isalpha(static_cast<unsigned char>(words.front().front()))) {
    return absl::InvalidArgumentError("Names must start with a letter");
  }
  CustomObjectNames names;
  std::vector<std::string> lower;
  for (const auto& word : words) {
    lower.push_back(absl::AsciiStrToLower(word));
    std::string part = word;
    part[0] =
        static_cast<char>(std::toupper(static_cast<unsigned char>(part[0])));
    names.label += part;
  }
  names.filename = absl::StrCat(absl::StrJoin(lower, "_"), ".bin");
  return names;
}

std::string CustomObjectLabelFromFilename(std::string_view filename) {
  auto names = MakeCustomObjectNames(filename);
  return names.ok() ? names->label : std::string();
}

CustomObjectSlotReport BuildCustomObjectSlotReport(
    int object_id, const CustomObjectSourceTable* source,
    const std::vector<std::string>& effective_mapping) {
  CustomObjectSlotReport report;
  report.object_id = object_id;
  report.source_known = source != nullptr;
  report.source_count = source ? static_cast<int>(source->entries.size()) : 0;
  report.mapping_count = static_cast<int>(effective_mapping.size());

  const int occupied = std::max(report.source_count, report.mapping_count);
  for (int s = 0; s < occupied; ++s) {
    CustomObjectSlotOccupant occupant;
    occupant.subtype = s;
    const bool in_source = s < report.source_count;
    const bool in_mapping = s < report.mapping_count;
    if (in_source) {
      occupant.filename = source->entries[s].filename;
      occupant.label = source->entries[s].label;
      occupant.state = in_mapping ? CustomObjectSlotState::kSourceAndMapping
                                  : CustomObjectSlotState::kSourceOnly;
    } else {
      occupant.filename = effective_mapping[s];
      occupant.label = CustomObjectLabelFromFilename(occupant.filename);
      occupant.state = CustomObjectSlotState::kMappingOnly;
    }
    report.occupants.push_back(std::move(occupant));
  }

  if (occupied < report.capacity) {
    report.next_free = occupied;
  } else {
    report.full_reason = absl::StrFormat(
        "Object 0x%02X uses all %d subtypes its 4-bit index can address.",
        object_id, report.capacity);
  }
  return report;
}

std::string CustomObjectExpansionNote(int object_id) {
  return absl::StrFormat(
      "A 17th subtype for 0x%02X cannot be added by table edits. The handler "
      "reads its index from ((obj_b2 << 2) | obj_b4), which is four bits. "
      "More objects need either a new object ID (a free entry in the bank $01 "
      "subtype-1 routine table pointing at a new handler in bank $2C) or a "
      "handler that reads a wider index from extra room data. Both are "
      "hand-written ASM.",
      object_id);
}

absl::StatusOr<CustomObject> MakeBlankCustomObject(int width, int height) {
  if (width < 1 || width > kNewCustomObjectMaxTiles || height < 1 ||
      height > kNewCustomObjectMaxTiles) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "Size must be 1-%d tiles in each direction", kNewCustomObjectMaxTiles));
  }
  CustomObject object;
  object.tiles.reserve(static_cast<size_t>(width * height));
  for (int y = 0; y < height; ++y) {
    for (int x = 0; x < width; ++x) {
      object.tiles.push_back({x, y, 0});
    }
  }
  return object;
}

absl::StatusOr<fs::path> CreateCustomObjectFile(
    const std::string& custom_objects_folder, const std::string& filename,
    const std::vector<uint8_t>& bytes) {
  if (!ValidNewFilename(filename)) {
    return absl::InvalidArgumentError(absl::StrCat(
        "New custom object files use lower-case snake_case .bin names: ",
        filename));
  }
  RETURN_IF_ERROR(DecodeCustomObjectBinary(bytes).status());
  ASSIGN_OR_RETURN(const fs::path target, ResolveCustomObjectAssetPath(
                                              custom_objects_folder, filename));
  std::error_code ec;
  if (fs::symlink_status(target, ec).type() != fs::file_type::not_found) {
    return absl::AlreadyExistsError(absl::StrCat(
        "Custom object file already exists; refusing to overwrite ",
        target.string()));
  }

  const auto stamp =
      std::chrono::steady_clock::now().time_since_epoch().count();
  const fs::path temp =
      target.parent_path() /
      absl::StrFormat(".%s.new-%d", filename, static_cast<long long>(stamp));
  {
    std::ofstream output(temp, std::ios::binary | std::ios::trunc);
    if (!output) {
      return absl::PermissionDeniedError(
          absl::StrCat("Cannot write ", temp.string()));
    }
    output.write(reinterpret_cast<const char*>(bytes.data()),
                 static_cast<std::streamsize>(bytes.size()));
    output.flush();
    if (!output) {
      output.close();
      fs::remove(temp, ec);
      return absl::DataLossError(
          absl::StrCat("Short write to ", temp.string()));
    }
  }
  // A hard link fails if the target appeared after the check above, so a
  // concurrent writer's file is never replaced.
  fs::create_hard_link(temp, target, ec);
  std::error_code remove_ec;
  fs::remove(temp, remove_ec);
  if (ec) {
    if (ec == std::errc::file_exists) {
      return absl::AlreadyExistsError(absl::StrCat(
          "Custom object file already exists; refusing to overwrite ",
          target.string()));
    }
    return absl::InternalError(
        absl::StrCat("Cannot create ", target.string(), ": ", ec.message()));
  }

  ASSIGN_OR_RETURN(auto readback, ReadOptionalBytes(target));
  if (!readback.has_value() || *readback != bytes) {
    return absl::DataLossError(
        absl::StrCat("Readback differs for ", target.string()));
  }
  return target;
}

absl::StatusOr<std::vector<std::string>> ExtendCustomObjectMapping(
    const std::vector<std::string>& effective_mapping,
    const CustomObjectSourceTable* source, int subtype,
    const std::string& filename) {
  std::vector<std::string> result = effective_mapping;
  if (source != nullptr) {
    const size_t shared = std::min(result.size(), source->entries.size());
    for (size_t s = 0; s < shared; ++s) {
      if (result[s] != source->entries[s].filename) {
        return absl::FailedPreconditionError(absl::StrFormat(
            "The yaze mapping differs from object_handler.asm at subtype "
            "%02X (mapping %s, source %s); fix the mapping first",
            static_cast<int>(s), result[s], source->entries[s].filename));
      }
    }
    for (size_t s = result.size(); s < source->entries.size(); ++s) {
      result.push_back(source->entries[s].filename);
    }
  }
  if (subtype != static_cast<int>(result.size())) {
    return absl::FailedPreconditionError(absl::StrFormat(
        "Subtype %02X is not the next free subtype (next is %02X)", subtype,
        static_cast<int>(result.size())));
  }
  if (subtype >= kCustomObjectSubtypeCapacity) {
    return absl::ResourceExhaustedError(absl::StrFormat(
        "All %d subtypes are in use", kCustomObjectSubtypeCapacity));
  }
  for (const auto& existing : result) {
    if (EqualsIgnoreCase(existing, filename)) {
      return absl::AlreadyExistsError(
          absl::StrCat("The mapping already uses ", existing));
    }
  }
  result.push_back(filename);
  return result;
}

absl::StatusOr<NewCustomObjectResult> CreateNewCustomObject(
    const NewCustomObjectRequest& request,
    const std::function<absl::Status(const std::vector<std::string>&)>&
        commit_mapping) {
  if (!commit_mapping) {
    return absl::FailedPreconditionError(
        "No project is open to record the object");
  }
  ASSIGN_OR_RETURN(auto names, MakeCustomObjectNames(request.display_name));
  const CustomObjectSlotReport report = BuildCustomObjectSlotReport(
      request.object_id, request.source, request.effective_mapping);
  if (!report.next_free.has_value()) {
    return absl::ResourceExhaustedError(report.full_reason);
  }
  for (const auto& occupant : report.occupants) {
    if (EqualsIgnoreCase(occupant.label, names.label) ||
        EqualsIgnoreCase(occupant.filename, names.filename)) {
      return absl::AlreadyExistsError(absl::StrFormat(
          "Subtype %02X already uses the name %s (%s); pick another name",
          occupant.subtype, occupant.label, occupant.filename));
    }
  }
  ASSIGN_OR_RETURN(auto mapping, ExtendCustomObjectMapping(
                                     request.effective_mapping, request.source,
                                     *report.next_free, names.filename));
  ASSIGN_OR_RETURN(fs::path created,
                   CreateCustomObjectFile(request.custom_objects_folder,
                                          names.filename, request.bytes));
  const absl::Status commit = commit_mapping(mapping);
  if (!commit.ok()) {
    std::error_code ec;
    fs::remove(created, ec);
    return commit;
  }
  NewCustomObjectResult result;
  result.subtype = *report.next_free;
  result.names = std::move(names);
  result.path = std::move(created);
  result.mapping = std::move(mapping);
  return result;
}

absl::StatusOr<CustomObjectSourcePatch> PlanCustomObjectSourcePatch(
    std::string_view asm_text, int object_id, int subtype,
    std::string_view filename, std::string_view label) {
  ASSIGN_OR_RETURN(auto tables, ParseCustomObjectHandlerSource(asm_text));
  const CustomObjectSourceTable* table = tables.Find(object_id);
  if (table == nullptr) {
    return absl::NotFoundError(
        absl::StrFormat("object_handler.asm has no %s table for object 0x%02X",
                        CustomObjectHandlerLabel(object_id), object_id));
  }
  const int declared = static_cast<int>(table->entries.size());
  if (declared >= kCustomObjectSubtypeCapacity) {
    return absl::ResourceExhaustedError(absl::StrFormat(
        "%s already declares %d of %d subtypes. %s", table->handler, declared,
        kCustomObjectSubtypeCapacity, CustomObjectExpansionNote(object_id)));
  }
  if (subtype != declared) {
    return absl::FailedPreconditionError(
        absl::StrFormat("%s declares %d subtypes; add subtype %02X before %02X",
                        table->handler, declared, declared, subtype));
  }
  if (!IsIdentifier(label) ||
      !std::isupper(static_cast<unsigned char>(label.front()))) {
    return absl::InvalidArgumentError(
        absl::StrCat("Not a valid assembler label: ", label));
  }
  if (!ValidNewFilename(filename)) {
    return absl::InvalidArgumentError(
        absl::StrCat("Not a valid new object filename: ", filename));
  }
  for (const auto& entry : table->entries) {
    if (EqualsIgnoreCase(entry.label, label)) {
      return absl::AlreadyExistsError(
          absl::StrFormat("%s already has label .%s (subtype %02X)",
                          table->handler, entry.label, entry.subtype));
    }
    if (EqualsIgnoreCase(entry.filename, filename)) {
      return absl::AlreadyExistsError(
          absl::StrFormat("%s already includes %s (subtype %02X)",
                          table->handler, entry.incbin_path, entry.subtype));
    }
  }

  CustomObjectSourcePatch patch;
  patch.object_id = object_id;
  patch.subtype = subtype;
  patch.label = std::string(label);
  patch.filename = std::string(filename);

  patch.offset_line =
      absl::StrCat(table->offset_indent, "dw .", label, "-.ObjData");
  if (table->comment_column >= 0) {
    const int pad = std::max(
        1, table->comment_column - static_cast<int>(patch.offset_line.size()));
    patch.offset_line += std::string(static_cast<size_t>(pad), ' ');
    patch.offset_line += absl::StrCat(
        "; ", FormatSubtypeComment(subtype, table->comment_decimal));
  }
  const std::string label_line = absl::StrCat(table->label_indent, ".", label);
  const std::string incbin_line = absl::StrCat(table->incbin_indent, "incbin ",
                                               table->incbin_prefix, filename);
  patch.data_lines = absl::StrCat(label_line, "\n", incbin_line);

  // Insert the data block first so the earlier offset stays valid.
  std::string text(asm_text);
  text.insert(
      table->data_insert_pos,
      absl::StrCat(label_line, table->newline, incbin_line, table->newline));
  text.insert(table->offset_insert_pos,
              absl::StrCat(patch.offset_line, table->newline));
  patch.patched_text = std::move(text);

  // The planned text must parse back with exactly one more entry.
  ASSIGN_OR_RETURN(auto reparsed,
                   ParseCustomObjectHandlerSource(patch.patched_text));
  const auto* after = reparsed.Find(object_id);
  if (after == nullptr || after->entries.size() != table->entries.size() + 1 ||
      after->entries.back().filename != patch.filename ||
      after->entries.back().label != patch.label) {
    return absl::InternalError("Planned object_handler.asm edit did not parse");
  }
  return patch;
}

absl::StatusOr<CustomObjectSourceTables> LoadCustomObjectHandlerSource(
    const fs::path& code_folder) {
  ASSIGN_OR_RETURN(auto text,
                   ReadText(CustomObjectHandlerSourcePath(code_folder)));
  ASSIGN_OR_RETURN(auto tables, ParseCustomObjectHandlerSource(text));
  // Oracle's object 0x6E body is not in object_handler.asm. That file only
  // JSLs to CustomObjectHandler3, whose table lives in d3_prison_objects.asm.
  if (tables.Find(0x6E) != nullptr ||
      text.find("CustomObjectHandler3") == std::string::npos) {
    return tables;
  }
  const fs::path companion = code_folder / "Dungeons" / "d3_prison_objects.asm";
  std::error_code ec;
  if (!fs::is_regular_file(companion, ec) || ec) {
    return tables;
  }
  ASSIGN_OR_RETURN(auto companion_text, ReadText(companion));
  auto extra = ParseHandlerTables(companion_text, /*prison_companion=*/true);
  if (!extra.ok()) {
    LOG_WARN("CustomObjectManager", "d3_prison_objects.asm not admitted: %s",
             std::string(extra.status().message()).c_str());
    return tables;
  }
  if (const auto* handler3 = extra->Find(0x6E)) {
    tables.tables.push_back(*handler3);
  }
  return tables;
}

void SyncCustomObjectSourceSlots(CustomObjectManager& manager,
                                 const std::filesystem::path& code_folder) {
  manager.SetGlovePotWords(
      ReadGlovePotWords(code_folder, manager.GetBasePath()));
  constexpr int kSourceAdmittedIds[] = {0x31, 0x54, 0x6E};
  for (int id : kSourceAdmittedIds) {
    manager.ClearSourceDeclaredSlots(id);
  }
  if (code_folder.empty()) {
    return;
  }
  const auto tables = LoadCustomObjectHandlerSource(code_folder);
  if (!tables.ok()) {
    LOG_WARN("CustomObjectManager", "object_handler.asm not admitted: %s",
             std::string(tables.status().message()).c_str());
    return;
  }
  for (int id : kSourceAdmittedIds) {
    const auto* table = tables->Find(id);
    if (table == nullptr) {
      continue;
    }
    auto filenames = CustomObjectSourceFilenames(*table);
    const bool inline_hole =
        id == 0x6E && filenames.size() >= 2 && filenames[1].empty() &&
        table->entries[1].label == "MinishWallHole" &&
        table->entries[1].incbin_path.empty();
    if (inline_hole) {
      // The project supplies a static preview for this dynamic slot. Keep
      // the actual source entry inline and validate the entire file list.
      filenames[1] = "minish_wall_hole.bin";
    }
    const auto admitted = manager.AdmitSourceDeclaredSlots(id, filenames);
    if (admitted.ok() && inline_hole) manager.SetInlineWallHole(true);
    if (!admitted.ok()) {
      LOG_WARN("CustomObjectManager",
               "Source-declared 0x%02X subtypes not admitted: %s", id,
               std::string(admitted.message()).c_str());
    }
  }
}

std::vector<std::string> CustomObjectSourceFilenames(
    const CustomObjectSourceTable& table) {
  std::vector<std::string> names;
  names.reserve(table.entries.size());
  for (const auto& entry : table.entries) {
    names.push_back(entry.filename);
  }
  return names;
}

absl::StatusOr<CustomObjectSourceApplyResult> ApplyCustomObjectSourcePatch(
    const CustomObjectSourceApplyRequest& request) {
  if (request.code_folder.empty()) {
    return absl::FailedPreconditionError(
        "The project has no code folder; source lines must be added by hand");
  }
  RETURN_IF_ERROR(DecodeCustomObjectBinary(request.asset_bytes).status());
  if (!ValidNewFilename(request.filename)) {
    return absl::InvalidArgumentError(
        absl::StrCat("Not a valid new object filename: ", request.filename));
  }

  CustomObjectSourceApplyResult result;
  result.handler_path = CustomObjectHandlerSourcePath(request.code_folder);
  result.data_path =
      CustomObjectSourceDataFolder(request.code_folder) / request.filename;

  ASSIGN_OR_RETURN(
      auto lock, core::AcquireSourceArtifactPublicationLock(
                     {result.handler_path, result.data_path},
                     {"custom object source", "Oracle custom object source"}));

  ASSIGN_OR_RETURN(auto handler_text, ReadText(result.handler_path));
  ASSIGN_OR_RETURN(result.patch,
                   PlanCustomObjectSourcePatch(
                       handler_text, request.object_id, request.subtype,
                       request.filename, request.label));

  const std::string asset(request.asset_bytes.begin(),
                          request.asset_bytes.end());
  ASSIGN_OR_RETURN(auto existing_data, ReadOptionalBytes(result.data_path));
  std::optional<std::string> data_before;
  if (existing_data.has_value()) {
    if (*existing_data != request.asset_bytes) {
      return absl::AlreadyExistsError(absl::StrCat(
          "Source data file already exists with different bytes; refusing "
          "to overwrite ",
          result.data_path.string()));
    }
    data_before = asset;
  } else {
    result.data_created = true;
  }

  const std::string expected_after = result.patch.patched_text;
  const int object_id = request.object_id;
  const size_t expected_count = static_cast<size_t>(request.subtype) + 1;
  const fs::path handler_path = result.handler_path;
  RETURN_IF_ERROR(core::PublishSourceArtifacts(
      *lock,
      {{result.handler_path, handler_text, result.patch.patched_text},
       {result.data_path, data_before, asset}},
      core::ComputeSourceArtifactSha256(handler_text), [&]() -> absl::Status {
        ASSIGN_OR_RETURN(auto text, ReadText(handler_path));
        ASSIGN_OR_RETURN(auto parsed, ParseCustomObjectHandlerSource(text));
        const auto* table = parsed.Find(object_id);
        if (table == nullptr || table->entries.size() != expected_count) {
          return absl::DataLossError(
              "object_handler.asm readback lost the new subtype");
        }
        return absl::OkStatus();
      }));
  return result;
}

// Admits 0x31/0x54 subtypes, and 0x6E subtypes after the prison pair, that
// the project source declares beyond the built-in lists. Object 0x6E is read
// from d3_prison_objects.asm when object_handler.asm only jumps to it.
// Without a readable code folder the defaults stay.
void SyncSourceDeclaredSlots(CustomObjectManager& manager,
                             const std::filesystem::path& code_folder) {
  SyncCustomObjectSourceSlots(manager, code_folder);
}

}  // namespace yaze::zelda3
