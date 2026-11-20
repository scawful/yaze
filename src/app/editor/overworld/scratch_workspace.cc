#include "app/editor/overworld/scratch_workspace.h"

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

namespace yaze::editor {
namespace {

using Json = nlohmann::json;
using OrderedJson = nlohmann::ordered_json;

constexpr const char* kPatternBookSchema = "yaze.overworld_pattern_book.v1";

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
  if (!value.contains("x") || !IsInteger(value["x"], 0, 31) ||
      !value.contains("y") || !IsInteger(value["y"], 0, 31) ||
      !value.contains("width") || !IsInteger(value["width"], 1, 32) ||
      !value.contains("height") || !IsInteger(value["height"], 1, 32)) {
    return InvalidScratch();
  }
  pat.x = value["x"].get<int>();
  pat.y = value["y"].get<int>();
  pat.width = value["width"].get<int>();
  pat.height = value["height"].get<int>();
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
    if (!IsInteger(value["source_map"], -1, 0xFFFF)) {
      return InvalidScratch();
    }
    label.source_map = value["source_map"].get<int>();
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
  for (const auto* key : {"width", "height"}) {
    if (root.contains(key) && !IsInteger(root[key], 1, 32))
      return InvalidScratch();
  }
  page.width = root.value("width", 16);
  page.height = root.value("height", 16);
  if (root.contains("in_use") && !root["in_use"].is_boolean())
    return InvalidScratch();
  page.in_use = root.value("in_use", false);
  if (root.contains("source_map")) {
    if (!IsInteger(root["source_map"], -1, 0xFFFF))
      return InvalidScratch();
    page.source_map = root["source_map"].get<int>();
  }
  if (!root.contains("tiles") || !root["tiles"].is_array() ||
      root["tiles"].size() < static_cast<size_t>(page.height) ||
      root["tiles"].size() > 32)
    return InvalidScratch();
  for (size_t y = 0; y < root["tiles"].size(); ++y) {
    const auto& row = root["tiles"][y];
    if (!row.is_array() || row.size() < static_cast<size_t>(page.width) ||
        row.size() > 32)
      return InvalidScratch();
    for (size_t x = 0; x < row.size(); ++x) {
      if (!IsInteger(row[x], 0, 0xFFFF))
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
  if (error || size > 1024 * 1024)
    return absl::DataLossError("Scratch workspace exceeds the 1 MiB limit");
  std::ifstream input(path, std::ios::binary);
  if (!input)
    return absl::PermissionDeniedError("Cannot read scratch workspace");
  std::string contents((std::istreambuf_iterator<char>(input)), {});
  if (input.bad())
    return absl::InternalError("Failed to read scratch workspace");
  return std::optional<std::string>(std::move(contents));
}

std::optional<int> ParseTileIdKey(const std::string& text) {
  std::string s = std::string(absl::StripAsciiWhitespace(text));
  if (s.empty()) {
    return std::nullopt;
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
    if (used != s.size() || val < 0 || val > 0xFFFF) {
      return std::nullopt;
    }
    return static_cast<int>(val);
  } catch (...) {
    return std::nullopt;
  }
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
  return id == other.id && name == other.name && width == other.width &&
         height == other.height && in_use == other.in_use &&
         source_map == other.source_map && tile_data == other.tile_data &&
         tags == other.tags && notes == other.notes &&
         patterns == other.patterns && next_pattern_id == other.next_pattern_id;
}

TileBrush ScratchPage::AsBrush() const {
  TileBrush brush;
  brush.width = width;
  brush.height = height;
  brush.tile_ids.reserve(width * height);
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
  return *it;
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
    return absl::ResourceExhaustedError("Scratch workspace is full (32 pages)");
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
  page.name = absl::StrCat("Map ", source_map, " selection");
  return Stamp(brush, 0, 0);
}

void ScratchWorkspace::Clear() {
  auto& page = current();
  page.in_use = false;
  page.patterns.clear();
  for (auto& column : page.tile_data)
    column.fill(0);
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
  if (contents.size() > 1024 * 1024)
    return absl::DataLossError("Scratch workspace exceeds the 1 MiB limit");
  const auto root =
      Json::parse(contents.begin(), contents.end(), nullptr, false);
  if (!root.is_object() || !root.contains("version") ||
      !IsInteger(root["version"], 1, 2))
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
  const std::string serialized = Serialize();
#ifndef __EMSCRIPTEN__
  const auto status = project::WriteProjectFileAtomically(
      path.string(), serialized, contents->has_value());
#else
  // Emscripten's virtual filesystem has no native project-writer backend.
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
  return absl::OkStatus();
}

std::string ScratchWorkspace::ExportPatternBookJson() const {
  OrderedJson root;
  root["schema"] = kPatternBookSchema;

  // 1. Canonical labeled Tile16 dictionary.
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

  // 2. Named sub-region patterns across all pages, each with explicit 2D tile
  // grids (both hex and int) and a resolved tile_legend for agent consumption.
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
          unique_tids.insert(tid);
          row_hex.push_back(absl::StrFormat("0x%03X", tid));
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
  root["patterns"] = std::move(patterns_arr);

  // 3. Full active scratch layouts for macro-level map assembly.
  OrderedJson layouts_arr = OrderedJson::array();
  for (const auto& page : state_.pages) {
    if (!page.in_use && page.patterns.empty() && page.notes.empty() &&
        page.tags.empty()) {
      continue;
    }
    OrderedJson lo;
    lo["name"] = page.name;
    lo["width"] = page.width;
    lo["height"] = page.height;
    if (page.source_map >= 0) {
      lo["source_map"] = absl::StrFormat("0x%02X", page.source_map);
    }
    if (!page.tags.empty()) {
      lo["tags"] = page.tags;
    }
    if (!page.notes.empty()) {
      lo["notes"] = page.notes;
    }
    OrderedJson tiles_hex = OrderedJson::array();
    OrderedJson tiles_int = OrderedJson::array();
    for (int y = 0; y < page.height; ++y) {
      OrderedJson row_hex = OrderedJson::array();
      OrderedJson row_int = OrderedJson::array();
      for (int x = 0; x < page.width; ++x) {
        const int tid = page.tile_data[x][y];
        row_hex.push_back(absl::StrFormat("0x%03X", tid));
        row_int.push_back(tid);
      }
      tiles_hex.push_back(std::move(row_hex));
      tiles_int.push_back(std::move(row_int));
    }
    lo["tiles_hex"] = std::move(tiles_hex);
    lo["tiles"] = std::move(tiles_int);
    layouts_arr.push_back(std::move(lo));
  }
  root["layouts"] = std::move(layouts_arr);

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
  if (contents.size() > 1024 * 1024) {
    return absl::DataLossError("Pattern book exceeds 1 MiB limit");
  }
  const auto root =
      Json::parse(contents.begin(), contents.end(), nullptr, false);
  if (!root.is_object()) {
    return absl::InvalidArgumentError("Invalid pattern book JSON");
  }
  if (!root.contains("schema") || !root["schema"].is_string() ||
      root["schema"].get<std::string>() != kPatternBookSchema) {
    return absl::InvalidArgumentError(
        "Unsupported pattern book schema (expected "
        "yaze.overworld_pattern_book.v1)");
  }

  ScratchWorkspaceState merged = state_;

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
        if (IsInteger(item["source_map"], -1, 0xFFFF)) {
          label.source_map = item["source_map"].get<int>();
        } else if (item["source_map"].is_string()) {
          if (auto sm = ParseTileIdKey(item["source_map"].get<std::string>());
              sm.has_value()) {
            label.source_map = *sm;
          }
        }
      }
      if (merged.tile_labels.contains(tid) ||
          merged.tile_labels.size() < kMaxTileLabels) {
        merged.tile_labels[tid] = std::move(label);
      }
    }
  }

  // Merge layouts by name (updating existing matching page or appending new).
  auto find_or_create_page = [&](const std::string& page_name) -> ScratchPage* {
    for (auto& p : merged.pages) {
      if (p.name == page_name) {
        return &p;
      }
    }
    if (merged.pages.size() >= kMaxPages) {
      return nullptr;
    }
    ScratchPage np;
    np.id = merged.next_id++;
    np.name = page_name.empty() ? absl::StrCat("Imported ", np.id)
                                : page_name.substr(0, 128);
    merged.pages.push_back(std::move(np));
    return &merged.pages.back();
  };

  if (root.contains("layouts") && root["layouts"].is_array()) {
    for (const auto& lo : root["layouts"]) {
      if (!lo.is_object() || !lo.contains("name") || !lo["name"].is_string()) {
        continue;
      }
      ScratchPage* page = find_or_create_page(lo["name"].get<std::string>());
      if (page == nullptr) {
        break;
      }
      if (lo.contains("width") && IsInteger(lo["width"], 1, 32)) {
        page->width = lo["width"].get<int>();
      }
      if (lo.contains("height") && IsInteger(lo["height"], 1, 32)) {
        page->height = lo["height"].get<int>();
      }
      if (lo.contains("source_map")) {
        if (IsInteger(lo["source_map"], -1, 0xFFFF)) {
          page->source_map = lo["source_map"].get<int>();
        } else if (lo["source_map"].is_string()) {
          if (auto sm = ParseTileIdKey(lo["source_map"].get<std::string>());
              sm.has_value()) {
            page->source_map = *sm;
          }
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
      if (lo.contains("tiles") && lo["tiles"].is_array()) {
        for (size_t y = 0; y < lo["tiles"].size() && y < 32; ++y) {
          if (!lo["tiles"][y].is_array()) {
            continue;
          }
          for (size_t x = 0; x < lo["tiles"][y].size() && x < 32; ++x) {
            if (IsInteger(lo["tiles"][y][x], 0, 0xFFFF)) {
              page->tile_data[x][y] = lo["tiles"][y][x].get<int>();
              page->in_use = true;
            }
          }
        }
      }
    }
  }

  // Merge pattern annotations into their owning pages.
  if (root.contains("patterns") && root["patterns"].is_array()) {
    for (const auto& po : root["patterns"]) {
      if (!po.is_object() || !po.contains("name") || !po["name"].is_string()) {
        continue;
      }
      const std::string pname = po["name"].get<std::string>();
      if (pname.empty() || pname.size() > 128) {
        continue;
      }
      const std::string page_name =
          po.contains("page") && po["page"].is_string()
              ? po["page"].get<std::string>()
              : std::string("Imported Patterns");
      ScratchPage* page = find_or_create_page(page_name);
      if (page == nullptr) {
        continue;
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
      if (po.contains("rect") && po["rect"].is_object()) {
        const auto& r = po["rect"];
        pat.x =
            r.contains("x") && IsInteger(r["x"], 0, 31) ? r["x"].get<int>() : 0;
        pat.y =
            r.contains("y") && IsInteger(r["y"], 0, 31) ? r["y"].get<int>() : 0;
        pat.width = r.contains("width") && IsInteger(r["width"], 1, 32)
                        ? r["width"].get<int>()
                        : 1;
        pat.height = r.contains("height") && IsInteger(r["height"], 1, 32)
                         ? r["height"].get<int>()
                         : 1;
      }
      if (pat.x + pat.width > 32 || pat.y + pat.height > 32) {
        continue;
      }
      // If the page didn't come from layouts, stamp pattern tiles into page.
      if (!page->in_use && po.contains("tiles") && po["tiles"].is_array()) {
        page->width = std::max(page->width, pat.x + pat.width);
        page->height = std::max(page->height, pat.y + pat.height);
        for (size_t dy = 0;
             dy < po["tiles"].size() && pat.y + static_cast<int>(dy) < 32;
             ++dy) {
          if (!po["tiles"][dy].is_array()) {
            continue;
          }
          for (size_t dx = 0;
               dx < po["tiles"][dy].size() && pat.x + static_cast<int>(dx) < 32;
               ++dx) {
            if (IsInteger(po["tiles"][dy][dx], 0, 0xFFFF)) {
              page->tile_data[pat.x + dx][pat.y + dy] =
                  po["tiles"][dy][dx].get<int>();
              page->in_use = true;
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
      } else if (page->patterns.size() < kMaxPatternsPerPage) {
        pat.id = page->next_pattern_id++;
        page->patterns.push_back(std::move(pat));
      }
    }
  }

  state_ = std::move(merged);
  return absl::OkStatus();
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

}  // namespace yaze::editor
