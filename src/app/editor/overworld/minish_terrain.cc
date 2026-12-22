#include "app/editor/overworld/minish_terrain.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <map>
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
         ((owner->IsOracleCompatible() &&
           owner->rom_metadata.role == project::RomRole::kDev) ||
          (native_rows && project::InferCapabilityTier(owner->feature_flags) ==
                              project::ProjectCapabilityTier::kYazeExpanded));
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
    if (overlay_) {
      if (pages_[i] == originals_[i])
        continue;
      if (out.empty())
        out = "B1";
      emit(aliases_[i], 4);
      for (auto tile : originals_[i]->tiles)
        emit(tile, 3);
      for (auto tile : pages_[i]->tiles)
        emit(tile, 3);
      continue;
    }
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

// A layout is shared only when BOTH pointers match. Keep its original pixels
// and membership with each edit so another revision cannot silently rebase it.
absl::Status MinishTerrain::LoadOverlays(const Rom& rom,
                                         std::span<const gfx::Tile32> defs,
                                         const std::string& draft) {
  auto header = zelda3::InspectOosvHeader(rom);
  if (!header.ok())
    return header.status();
  if (!*header || (**header).base_overlay_id != 0x90 ||
      (**header).entries.size() != kCount)
    return absl::FailedPreconditionError("Expected OOSV $90–$9F");
  std::array<Slot, kCount> original{};
  std::array<uint16_t, kCount> masks{};
  std::map<std::pair<uint32_t, uint32_t>, int> seen;
  for (int i = 0; i < kCount; ++i) {
    auto& e = (**header).entries[i];
    if (!e.populated || !e.profile.is_populated())
      continue;
    auto [it, fresh] = seen.emplace(std::make_pair(e.high_pc, e.low_pc), i);
    masks[it->second] |= 1u << i;
    if (!fresh)
      continue;
    zelda3::MinishArea area{};
    area.map32_high_snes = e.high_snes;
    area.map32_low_snes = e.low_snes;
    auto page = ReadNative(rom, area, defs);
    if (!page.ok())
      return page.status();
    original[i] = *page;
  }
  if (seen.empty())
    return absl::NotFoundError("No populated overlays");
  auto parsed = original;
  constexpr size_t record = 4 + 2 * 3 * kSide * kSide;
  std::string_view in(draft);
  if (!in.empty()) {
    if (!in.starts_with("B1") || in.size() <= 2 || (in.size() - 2) % record ||
        in.size() > 2 + kCount * record ||
        in.find_first_not_of("0123456789ABCDEF") != in.npos)
      return absl::DataLossError("Invalid BG draft");
    in.remove_prefix(2);
  }
  auto read = [&](int n) {
    unsigned value = 0;
    std::from_chars(in.data(), in.data() + n, value, 16);
    in.remove_prefix(n);
    return value;
  };
  unsigned used = 0;
  while (!in.empty()) {
    auto mask = read(4);
    auto pos = std::find(masks.begin(), masks.end(), mask);
    if (!mask || (used & mask) || pos == masks.end())
      return absl::DataLossError("BG aliases changed");
    used |= mask;
    auto& page = *parsed[pos - masks.begin()];
    for (auto tile : page.tiles)
      if (read(3) != tile)
        return absl::DataLossError("BG source changed");
    for (auto& tile : page.tiles)
      tile = read(3);
  }
  auto status = Load("");
  if (!status.ok())
    return status;
  overlay_ = true;
  aliases_ = masks;
  for (int i = 0; i < kCount; ++i)
    if (original[i])
      grid_.slots[grid_.count++] = i;
  while (grid_.columns * grid_.columns < grid_.count)
    ++grid_.columns;
  grid_.rows = (grid_.count + grid_.columns - 1) / grid_.columns;
  originals_ = original;
  pages_ = saved_ = parsed;
  baseline_ = draft;
  while (!has(index_))
    ++index_;
  return absl::OkStatus();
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
  stroke_.clear();
  grid_ = {};
  aliases_ = {};
  prepared_.reset();
  overlay_ = false;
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
      ((overlay_ ? owner->overlay_terrain : owner->minish_terrain) !=
           baseline_ &&
       (!prepared_ || (overlay_ ? owner->overlay_terrain
                                : owner->minish_terrain) != *prepared_)))
    return absl::FailedPreconditionError(
        "Terrain source changed. Draft preserved.");
  prepared_ = Serialize();
  (overlay_ ? owner->overlay_terrain : owner->minish_terrain) = *prepared_;
  return absl::OkStatus();
}

void MinishTerrain::Committed(const project::YazeProject* owner) {
  if (owner && prepared_ &&
      *prepared_ ==
          (overlay_ ? owner->overlay_terrain : owner->minish_terrain) &&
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
  for (const auto& [index, slot] : stroke_)
    collect(slot);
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
  Change(MinishTerrain& d, Snapshots before, std::string label)
      : doc(d),
        index(d.index_),
        other(std::move(before)),
        name(std::move(label)) {
    for (const auto& [i, slot] : other)
      doc.history_slots_.insert(&slot);
  }
  ~Change() override {
    for (const auto& [i, slot] : other)
      doc.history_slots_.erase(&slot);
  }
  Change(const Change&) = delete;
  Change& operator=(const Change&) = delete;
  absl::Status Undo() override {
    doc.index_ = index;
    for (auto& [i, slot] : other)
      doc.pages_[i].swap(slot);
    return absl::OkStatus();
  }
  absl::Status Redo() override { return Undo(); }
  std::string Description() const override { return name; }
  size_t MemoryUsage() const override {
    return sizeof(*this) + other.size() * sizeof(Snapshots::value_type);
  }

 private:
  MinishTerrain& doc;
  int index;
  Snapshots other;
  std::string name;
};

void MinishTerrain::Record(Slot before, std::string label) {
  if (before != pages_[index_])
    history_.Push(std::make_unique<Change>(
        *this, Snapshots{{index_, std::move(before)}}, std::move(label)));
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
      stroke_.try_emplace(index_, p);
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
  std::erase_if(stroke_, [this](const auto& prior) {
    return pages_[prior.first] == prior.second;
  });
  if (!stroke_.empty())
    history_.Push(std::make_unique<Change>(
        *this, std::exchange(stroke_, {}),
        overlay_ ? "Paint BG layout" : "Paint Minish terrain"));
}

void MinishTerrain::CancelStroke() {
  for (auto& [i, prior] : stroke_)
    pages_[i].swap(prior);
  stroke_.clear();
  last_x_ = last_y_ = -1;
}

absl::StatusOr<uint16_t> MinishTerrain::ReadOverlayTile(int x, int y) const {
  auto* page = PageAt(grid_.AtTile(x, y));
  if (!page)
    return absl::OutOfRangeError("Outside the subscreen maps");
  return page->tiles[(y % kSide) * kSide + x % kSide];
}

absl::Status MinishTerrain::PaintOverlay(const zelda3::TileBrush& brush, int x,
                                         int y, int width, int height,
                                         bool finalize) {
  if (!overlay_ || grid_.AtTile(x, y) < 0 || !brush.valid() || width < 1 ||
      height < 1 || width > 256 || height > 256 ||
      std::ranges::any_of(brush.tile_ids, [&](int id) {
        return !brush.IsTransparent(id) && (id < 0 || id > 0xfff);
      }))
    return absl::InvalidArgumentError("Invalid subscreen stamp");
  index_ = grid_.AtTile(x, y);
  for (int dy = 0; dy < height; ++dy)
    for (int dx = 0; dx < width; ++dx) {
      const int slot = grid_.AtTile(x + dx, y + dy);
      const int tile = brush.at(dx % brush.width, dy % brush.height);
      if (slot < 0 || brush.IsTransparent(tile))
        continue;
      auto& page = *pages_[slot];
      auto& cell = page.tiles[((y + dy) % kSide) * kSide + (x + dx) % kSide];
      if (cell == tile)
        continue;
      stroke_.try_emplace(slot, page);
      cell = tile;
    }
  if (finalize)
    Finish();
  return absl::OkStatus();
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
