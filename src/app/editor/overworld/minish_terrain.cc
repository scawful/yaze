#include "app/editor/overworld/minish_terrain.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <memory>
#include <string_view>
#include <utility>

#include "rom/snes.h"
#include "zelda3/overworld/oosv_overlay_table.h"

namespace yaze::editor {

bool MinishTerrain::Available(const project::YazeProject* owner,
                              bool native_rows) {
  return owner && owner->project_opened() &&
         owner->format == project::ProjectFormat::kYazeNative &&
         project::InferCapabilityTier(owner->feature_flags) ==
             project::ProjectCapabilityTier::kYazeExpanded &&
         (native_rows || owner->IsOracleCompatible());
}

absl::StatusOr<MinishTerrain::Page> MinishTerrain::ReadNative(
    const Rom& rom, const zelda3::MinishArea& area,
    std::span<const gfx::Tile32> definitions) {
  zelda3::OosvOverlayEntry streams;
  streams.populated = true;
  streams.high_pc = SnesToPc(area.map32_high_snes);
  streams.low_pc = SnesToPc(area.map32_low_snes);
  auto ids = zelda3::DecodeOosvOverlayTile32(rom, streams);
  if (!ids.ok())
    return ids.status();
  Page page;
  page.look = {area.sheets, area.main_palette, area.palette_set, area.animated,
               area.dark};
  for (size_t i = 0; i < ids->size(); ++i) {
    if ((*ids)[i] >= definitions.size())
      return absl::DataLossError("Missing Minish Map32 definition");
    const auto& t = definitions[(*ids)[i]];
    const size_t at = (i / 16) * 64 + (i % 16) * 2;
    page.tiles[at] = t.tile0_;
    page.tiles[at + 1] = t.tile1_;
    page.tiles[at + 32] = t.tile2_;
    page.tiles[at + 33] = t.tile3_;
  }
  if (std::ranges::any_of(page.tiles, [](auto id) { return id > 0xfff; }))
    return absl::DataLossError("Invalid Minish Tile16 definition");
  return page;
}

// A shared native page can still be copied after a project draft is created.
// Publish the set only after all rows have decoded successfully.
absl::Status MinishTerrain::AddNativeTile16References(
    const Rom& rom, std::span<const zelda3::MinishArea> areas,
    std::span<const gfx::Tile32> definitions, std::unordered_set<int>& ids) {
  std::unordered_set<int> native;
  for (const auto& area : areas) {
    const auto page = ReadNative(rom, area, definitions);
    if (!page.ok())
      return page.status();
    native.insert(page->tiles.begin(), page->tiles.end());
  }
  ids.insert(native.begin(), native.end());
  return absl::OkStatus();
}

// Fixed-width hexadecimal survives both native INI and JSON. Only authored
// pages are present. Each record is a slot, a world bit, 11 look bytes and
// 32x32 12-bit Tile16 IDs. A malformed record never replaces an open draft.
std::string MinishTerrain::Serialize() const {
  std::string out;
  auto emit = [&](int value, int width) {
    while (width--)
      out += "0123456789ABCDEF"[(value >> (width * 4)) & 15];
  };
  for (int i = 0; i < kCount; ++i) {
    if (!has(i))
      continue;
    if (out.empty())
      out = "M1";
    const auto& p = *pages_[i];
    emit(i, 1);
    emit(p.look.dark, 1);
    for (auto sheet : p.look.sheets)
      emit(sheet, 2);
    emit(p.look.main_palette, 2);
    emit(p.look.palette_set, 2);
    emit(p.look.animated, 2);
    for (auto tile : p.tiles)
      emit(tile, 3);
  }
  return out;
}

absl::Status MinishTerrain::Load(const std::string& bytes) {
  std::array<Slot, kCount> parsed{};
  std::string_view in(bytes);
  constexpr size_t record = 24 + 3 * kSide * kSide;
  if (!in.empty()) {
    if (!in.starts_with("M1") || in.size() <= 2 || (in.size() - 2) % record ||
        (in.size() - 2) / record > kCount ||
        in.substr(2).find_first_not_of("0123456789ABCDEF") != in.npos)
      return absl::DataLossError(
          "Invalid Minish terrain. Saved data kept intact.");
    in.remove_prefix(2);
  }
  auto read = [&](size_t width) {
    unsigned int value = 0;
    std::from_chars(in.data(), in.data() + width, value, 16);
    in.remove_prefix(width);
    return value;
  };
  while (!in.empty()) {
    const int i = read(1);
    const int dark = read(1);
    if (parsed[i] || dark > 1)
      return absl::DataLossError("Duplicate Minish page or invalid world");
    auto& p = parsed[i].emplace();
    p.look.dark = dark;
    for (auto& sheet : p.look.sheets)
      sheet = read(2);
    p.look.main_palette = read(2);
    p.look.palette_set = read(2);
    p.look.animated = read(2);
    for (auto& tile : p.tiles)
      tile = read(3);
  }
  history_.Clear();
  last_x_ = last_y_ = -1;
  stroke_.reset();
  prepared_.reset();
  pages_ = saved_ = parsed;
  baseline_ = bytes;
  index_ = 0;
  for (int i = 0; i < kCount; ++i)
    if (has(i)) {
      index_ = i;
      break;
    }
  return absl::OkStatus();
}

absl::Status MinishTerrain::Prepare(project::YazeProject* owner) {
  Finish();
  if (!dirty() && !prepared_)
    return absl::OkStatus();
  if (!owner || !owner->project_opened() ||
      (owner->minish_terrain != baseline_ &&
       (!prepared_ || owner->minish_terrain != *prepared_)))
    return absl::FailedPreconditionError(
        "Minish source changed. Draft preserved.");
  prepared_ = Serialize();
  owner->minish_terrain = *prepared_;
  return absl::OkStatus();
}

void MinishTerrain::Committed(const project::YazeProject* owner) {
  if (owner && prepared_ && *prepared_ == owner->minish_terrain &&
      *prepared_ == Serialize()) {
    saved_ = pages_;
    baseline_ = *prepared_;
    prepared_.reset();
  }
}

void MinishTerrain::AddTile16References(std::unordered_set<int>& ids) const {
  const auto collect = [&](const Slot& slot) {
    if (slot)
      ids.insert(slot->tiles.begin(), slot->tiles.end());
  };
  for (const auto& page : pages_)
    collect(page);
  for (const auto& page : saved_)
    collect(page);
  collect(stroke_);
  for (const auto* slot : history_slots_)
    collect(*slot);
}

absl::Status MinishTerrain::AddProjectTile16References(
    const std::string& bytes, std::unordered_set<int>& ids) {
  if (bytes.empty())
    return absl::OkStatus();
  auto document = std::make_unique<MinishTerrain>();
  const auto status = document->Load(bytes);
  if (!status.ok())
    return status;
  document->AddTile16References(ids);
  return absl::OkStatus();
}

class MinishTerrain::Change : public UndoAction {
 public:
  Change(MinishTerrain& d, Slot before, std::string label)
      : doc(d),
        index(d.index_),
        other(std::move(before)),
        name(std::move(label)) {
    doc.history_slots_.insert(&other);
  }
  ~Change() override { doc.history_slots_.erase(&other); }
  Change(const Change&) = delete;
  Change& operator=(const Change&) = delete;
  absl::Status Undo() override {
    doc.index_ = index;
    doc.pages_[index].swap(other);
    return absl::OkStatus();
  }
  absl::Status Redo() override { return Undo(); }
  std::string Description() const override { return name; }
  size_t MemoryUsage() const override { return sizeof(*this); }

 private:
  MinishTerrain& doc;
  int index;
  Slot other;
  std::string name;
};

void MinishTerrain::Record(Slot before, std::string label) {
  if (before != pages_[index_])
    history_.Push(
        std::make_unique<Change>(*this, std::move(before), std::move(label)));
}
void MinishTerrain::Select(int i) {
  Finish();
  if (i >= 0 && i < kCount)
    index_ = i;
}
void MinishTerrain::Create(Page page) {
  if (has(index_) ||
      std::ranges::any_of(page.tiles, [](auto t) { return t > 0xfff; }))
    return;
  pages_[index_] = std::move(page);
  Record({}, "Create Minish page");
}
void MinishTerrain::SetLook(const Look& look) {
  Finish();
  if (!page())
    return;
  auto before = pages_[index_];
  pages_[index_]->look = look;
  Record(std::move(before), "Change Minish appearance");
}
void MinishTerrain::Paint(int x, int y, const zelda3::TileBrush& brush) {
  if (!page() || x < 0 || y < 0 || x >= kSide || y >= kSide || !brush.valid() ||
      std::ranges::any_of(brush.tile_ids, [](int id) { return id > 0xfff; }))
    return;
  auto& p = *pages_[index_];
  for (int dy = 0; dy < brush.height && y + dy < kSide; ++dy)
    for (int dx = 0; dx < brush.width && x + dx < kSide; ++dx) {
      int id = brush.at(dx, dy);
      auto& cell = p.tiles[(y + dy) * kSide + x + dx];
      if (brush.IsTransparent(id) || cell == id)
        continue;
      if (!stroke_)
        stroke_ = p;
      cell = id;
    }
}
// Fill the cells between mouse samples, even when zoomed out. Leaving the
// page breaks the line so returning never paints a chord across the page.
void MinishTerrain::Drag(int x, int y, const zelda3::TileBrush& brush) {
  if (x < 0 || y < 0 || x >= kSide || y >= kSide) {
    last_x_ = last_y_ = -1;
    return;
  }
  if (last_x_ < 0) {
    Paint(x, y, brush);
  } else {
    const int dx = x - last_x_, dy = y - last_y_;
    const int n = std::max(std::abs(dx), std::abs(dy));
    for (int k = 1; k <= n; ++k)
      Paint(last_x_ + std::lround(double(k * dx) / n),
            last_y_ + std::lround(double(k * dy) / n), brush);
  }
  last_x_ = x;
  last_y_ = y;
}
void MinishTerrain::Finish() {
  last_x_ = last_y_ = -1;
  if (stroke_)
    Record(std::exchange(stroke_, {}), "Paint Minish terrain");
}
absl::Status MinishTerrain::Undo() {
  Finish();
  return history_.Undo();
}
absl::Status MinishTerrain::Redo() {
  Finish();
  return history_.Redo();
}

}  // namespace yaze::editor
