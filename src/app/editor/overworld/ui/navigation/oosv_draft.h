#ifndef YAZE_APP_EDITOR_OVERWORLD_UI_NAVIGATION_OOSV_DRAFT_H_
#define YAZE_APP_EDITOR_OVERWORLD_UI_NAVIGATION_OOSV_DRAFT_H_

#include <algorithm>
#include <array>
#include <cstdint>
#include <list>
#include <map>
#include <optional>
#include <utility>
#include <vector>

#include "zelda3/overworld/oosv_overlay_table.h"

namespace yaze::editor {

// A source is a relocated overlay, never a playable screen. Keep the two
// compressed streams separate even if two entries share a complete pair.
struct OosvSource {
  using Grid = std::array<uint16_t, 256>;
  uint16_t id = 0;
  uint32_t high = 0, low = 0;
  std::array<int, 8> profile{};
  std::vector<uint16_t> high_users, low_users;
  Grid cells{};
  bool operator==(const OosvSource&) const = default;

  static std::optional<OosvSource> From(const zelda3::OosvOverlayHeader& h,
                                        uint16_t id, const Grid& grid) {
    auto* e = h.FindEntry(id);
    if (!e || e->overlay_id != id || !h.profiles_active() ||
        !e->profile.is_populated() || !e->high_pc || !e->low_pc)
      return std::nullopt;
    OosvSource s;
    s.id = id;
    s.high = e->high_pc;
    s.low = e->low_pc;
    const auto& p = e->profile;
    s.profile = {p.cgadsub,  p.cgwsel,      p.scroll_mode,    p.drift_vx,
                 p.drift_vy, p.hdma_preset, p.coldata_preset, p.flags};
    for (const auto& other : h.entries) {
      if (!other.populated || other.overlay_id == id)
        continue;
      if (s.high == other.high_pc || s.high == other.low_pc)
        s.high_users.push_back(other.overlay_id);
      if (s.low == other.high_pc || s.low == other.low_pc)
        s.low_users.push_back(other.overlay_id);
    }
    s.cells = grid;
    return s;
  }
};

// One revision per completed stroke. The picker can only reuse blocks already
// present in this source. Neither shared definitions nor streams are writable.
class OosvDraft {
 public:
  explicit OosvDraft(const OosvSource& s) : source(s), cells(s.cells) {}
  const OosvSource source;
  OosvSource::Grid cells;
  bool dirty() const { return cells != source.cells; }
  bool painting() const { return before_.has_value(); }
  bool Begin(int host, const OosvSource& now, uint16_t block) {
    if (host < 0 || painting() || now != source ||
        std::find(source.cells.begin(), source.cells.end(), block) ==
            source.cells.end())
      return false;
    before_ = cells;
    owner_ = host;
    brush_ = block;
    return true;
  }
  void Paint(int host, int x, int y) {
    if (painting() && host == owner_ && x >= 0 && x < 16 && y >= 0 && y < 16)
      cells[y * 16 + x] = brush_;
  }
  bool Finish(int host, const OosvSource& now) {
    if (!painting())
      return false;
    if (host != owner_ || now != source) {
      Cancel();
      return false;
    }
    if (*before_ != cells) {
      if (undo_.size() == 128)
        undo_.erase(undo_.begin());
      undo_.push_back(*before_);
      redo_.clear();
    }
    before_.reset();
    return true;
  }
  void Cancel() {
    if (before_)
      cells = *before_;
    before_.reset();
  }
  bool Undo() { return Step(undo_, redo_); }
  bool Redo() { return Step(redo_, undo_); }

 private:
  using History = std::vector<OosvSource::Grid>;
  bool Step(History& from, History& to) {
    if (painting() || from.empty())
      return false;
    to.push_back(cells);
    cells = from.back();
    from.pop_back();
    return true;
  }
  int owner_ = -1;
  uint16_t brush_ = 0;
  std::optional<OosvSource::Grid> before_;
  History undo_, redo_;
};
// Move the whole document including its Undo and Redo stacks. A draft for
// a different stream pair or baseline is never replayed over current art.
inline void SwitchOosvVersion(std::map<uint16_t, OosvDraft>& active,
                              std::list<OosvDraft>& retained,
                              const OosvSource& source) {
  const auto id = source.id;
  if (auto current = active.find(id); current != active.end()) {
    if (current->second.source == source)
      return;
    current->second.Cancel();
    retained.push_back(std::move(current->second));
    active.erase(current);
  }
  for (auto it = retained.begin(); it != retained.end(); ++it) {
    if (it->source != source)
      continue;
    active.try_emplace(id, std::move(*it));
    retained.erase(it);
    return;
  }
  active.try_emplace(id, source);
}

}  // namespace yaze::editor
#endif
