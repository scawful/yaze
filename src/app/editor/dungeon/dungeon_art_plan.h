#pragma once

#include "app/editor/graphics/catalog_tile_transfer.h"
#include "app/editor/overworld/plan_art_store.h"
#include "zelda3/dungeon/dungeon_room_layout.h"

// Room plans are visual suggestions. They have no room, object or ROM writer.
namespace yaze::editor::dungeon_art {
namespace fs = std::filesystem;
namespace io = plan_art::detail;
using Json = nlohmann::json;

struct Stamp {
  std::string asset, digest;
  int sx = 0, sy = 0, w = 16, h = 16, x = 0, y = 0;
  bool operator==(const Stamp&) const = default;
  bool Valid() const {
    return io::Text(asset, 1024) && digest.size() == 64 &&
           digest.find_first_not_of("0123456789abcdef") == std::string::npos &&
           sx >= 0 && sy >= 0 && sx <= 8192 && sy <= 8192 && w > 0 && h > 0 &&
           w <= 128 && h <= 128 && x >= 0 && y >= 0 && x <= 512 - w &&
           y <= 512 - h && x % 8 == 0 && y % 8 == 0;
  }
};
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(Stamp, asset, digest, sx, sy, w, h, x, y)

inline std::string Fingerprint(const CatalogAssetPreview& image) {
  std::string bytes =
      Json::array({image.width, image.height, image.bpp, image.palette}).dump();
  bytes.append(image.indexed_pixels.begin(), image.indexed_pixels.end());
  return core::ComputeSourceArtifactSha256(bytes);
}

using Layout = std::vector<Stamp>;
class Plan {
 public:
  const Layout& items() const { return items_; }
  bool dirty() const { return items_ != saved_; }
  bool can_undo() const { return !past_.empty(); }
  bool can_redo() const { return !future_.empty(); }
  bool Edit(Layout next) {
    if (next.size() > 64 || next == items_ ||
        !std::all_of(next.begin(), next.end(),
                     [](const auto& s) { return s.Valid(); }))
      return false;
    if (past_.size() == 64)
      past_.erase(past_.begin());
    past_.push_back(std::move(items_));
    items_ = std::move(next);
    future_.clear();
    return true;
  }
  void Undo() { Step(past_, future_); }
  void Redo() { Step(future_, past_); }

  absl::Status Open(fs::path root, fs::path queue, int room,
                    std::string before) {
    std::error_code ec;
    if (root.empty() || room < 0 || room >= zelda3::kMaxExpandedDungeonRooms ||
        before.empty())
      return absl::InvalidArgumentError("Missing project or room");
    auto base = fs::canonical(root, ec);
    if (ec)
      return absl::InvalidArgumentError("Invalid project root");
    if (queue.empty())
      queue = ".workspace/proposals";
    if (queue.is_absolute())
      queue = queue.lexically_relative(root);
    auto file = (base / queue / "dungeon-plan-art" /
                 ("room-" + std::to_string(room) + ".json"))
                    .lexically_normal();
    auto st = io::CheckPath(base, file, false);
    if (!st.ok())
      return st;
    auto bytes = io::Read(file);
    if (!bytes.ok())
      return bytes.status();
    Plan next;
    next.root_ = base;
    next.file_ = file;
    next.room_ = room;
    next.before_ = before;
    next.baseline_ = *bytes;
    if (*bytes) {
      auto doc = io::ParsePlanDocument(**bytes);
      if (!doc.is_object() || doc.size() != 5 ||
          doc["schema"] != "yaze.dungeon_plan_art.v1" ||
          !doc["room"].is_number_unsigned() || doc["room"] != room ||
          !doc["revision"].is_number_unsigned() ||
          doc["revision"] > io::kMaxRevision || !doc["placements"].is_array() ||
          doc["placements"].size() > 64)
        return absl::DataLossError("Invalid room plan. Original retained.");
      if (doc["room_sha256"] != before)
        return absl::FailedPreconditionError(
            "Room graphics have changed. Saved plan retained for review.");
      next.revision_ = doc["revision"].get<uint64_t>();
      for (const auto& row : doc["placements"]) {
        if (!row.is_object() || row.size() != 8 || !row.contains("asset") ||
            !row.at("asset").is_string() || !row.contains("digest") ||
            !row.at("digest").is_string())
          return absl::DataLossError("Invalid planned asset");
        for (auto key : {"sx", "sy", "w", "h", "x", "y"})
          if (!row.contains(key) || !row.at(key).is_number_unsigned() ||
              row.at(key) > 8192)
            return absl::DataLossError("Invalid plan coordinates");
        auto s = row.get<Stamp>();
        if (!s.Valid())
          return absl::DataLossError("Invalid plan crop");
        next.items_.push_back(std::move(s));
      }
      next.saved_ = next.items_;
    }
    *this = std::move(next);
    return absl::OkStatus();
  }
  absl::Status Save(const std::string& before) {
    if (file_.empty() || before != before_ || revision_ >= io::kMaxRevision)
      return absl::FailedPreconditionError("Room changed. Draft retained.");
    auto st = io::CheckPath(root_, file_, true);
    if (!st.ok())
      return st;
    auto lock = core::AcquireSourceArtifactPublicationLock({file_});
    if (!lock.ok())
      return lock.status();
    st = io::CheckPath(root_, file_, false);
    if (!st.ok())
      return st;
    auto current = io::Read(file_);
    if (!current.ok())
      return current.status();
    if (*current != baseline_)
      return absl::AbortedError(
          "Another editor changed this plan. Draft retained.");
    Json doc = {{"schema", "yaze.dungeon_plan_art.v1"},
                {"room", room_},
                {"room_sha256", before_},
                {"revision", revision_ + 1},
                {"placements", items_}};
    auto bytes = doc.dump(2) + "\n";
    st = project::WriteProjectFileAtomically(file_.string(), bytes,
                                             baseline_.has_value());
    if (!st.ok())
      return st;
    auto readback = io::Read(file_);
    if (!readback.ok() || *readback != bytes)
      return absl::DataLossError("Could not verify plan. Draft retained.");
    baseline_ = bytes;
    saved_ = items_;
    ++revision_;
    return absl::OkStatus();
  }

 private:
  void Step(std::vector<Layout>& from, std::vector<Layout>& to) {
    if (from.empty())
      return;
    to.push_back(std::move(items_));
    items_ = std::move(from.back());
    from.pop_back();
  }
  fs::path root_, file_;
  int room_ = -1;
  uint64_t revision_ = 0;
  std::string before_;
  std::optional<std::string> baseline_;
  Layout items_, saved_;
  std::vector<Layout> past_, future_;
};
}  // namespace yaze::editor::dungeon_art
