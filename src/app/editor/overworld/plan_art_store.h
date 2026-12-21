#ifndef YAZE_APP_EDITOR_OVERWORLD_PLAN_ART_STORE_H_
#define YAZE_APP_EDITOR_OVERWORLD_PLAN_ART_STORE_H_

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <limits>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "core/project.h"
#include "core/source_artifact_publisher.h"
#include "nlohmann/json.hpp"

namespace yaze::editor::plan_art {
struct Placement {
  std::string id, asset_id, asset_sha256;
  std::string catalog_path;
  int src_x = 0, src_y = 0, src_w = 0, src_h = 0, bpp = 3;
  int map_id = -1, x = 0, y = 0, width = 0, height = 0;
  std::vector<int> before, mask;
  int palette = -1;
  std::vector<int> sheets;
  std::string state = "pending", reason;
  bool operator==(const Placement&) const = default;
};

inline std::string BeforeSha256(const std::vector<int>& ids) {
  return core::ComputeSourceArtifactSha256(nlohmann::json(ids).dump());
}

namespace detail {
using Json = nlohmann::json;
namespace fs = std::filesystem;
constexpr size_t kLimit = 4 * 1024 * 1024;
constexpr size_t kMaxEntries = 4096;
constexpr uint64_t kMaxRevision = (uint64_t{1} << 53) - 1;

// A later Save rewrites the whole document. Reject ambiguous input before
// decoding either schema so that no field disappears during that rewrite.
inline Json ParsePlanDocument(const std::string& bytes) {
  if (bytes.find('\0') != std::string::npos)
    return nullptr;
  using Event = Json::parse_event_t;
  std::vector<std::set<std::string>> keys;
  bool duplicate = false;
  auto doc = Json::parse(
      bytes,
      [&](int, Event event, Json& value) {
        if (event == Event::object_start) {
          keys.emplace_back();
        } else if (event == Event::object_end) {
          keys.pop_back();
        } else if (event == Event::key &&
                   !keys.back().insert(value.get<std::string>()).second) {
          duplicate = true;
        }
        return true;
      },
      false);
  if (duplicate)
    return nullptr;
  return doc;
}

inline bool Text(const std::string& s, size_t max, bool optional = false) {
  return (optional || !s.empty()) && s.size() <= max &&
         s.find('\0') == std::string::npos &&
         Json(s).dump(-1, ' ', false, Json::error_handler_t::replace) ==
             Json(s).dump(-1, ' ', false, Json::error_handler_t::ignore);
}

inline bool Valid(const Placement& p) {
  if (!Text(p.id, 128) || !Text(p.asset_id, 512) ||
      !Text(p.catalog_path, 4096) || !Text(p.reason, 2048, true) ||
      p.asset_sha256.size() != 64 ||
      p.asset_sha256.find_first_not_of("0123456789abcdef") !=
          std::string::npos ||
      (p.state != "pending" && p.state != "blocked" && p.state != "resolved"))
    return false;
  if (p.map_id < 0 || p.map_id >= 192 || p.width < 1 || p.height < 1 ||
      p.width > 32 || p.height > 32 || p.x < 0 || p.y < 0 ||
      p.x > 32 - p.width || p.y > 32 - p.height || p.src_x < 0 || p.src_y < 0 ||
      p.src_x > 0xffff || p.src_y > 0xffff || p.src_w < 1 || p.src_h < 1 ||
      p.src_w > 512 || p.src_h > 512 || (p.src_w + 15) / 16 != p.width ||
      (p.src_h + 15) / 16 != p.height ||
      (p.bpp != 2 && p.bpp != 3 && p.bpp != 4 && p.bpp != 8 && p.bpp != 32))
    return false;
  const auto ids = [](const std::vector<int>& values, int max) {
    return std::all_of(values.begin(), values.end(),
                       [max](int n) { return n >= 0 && n <= max; });
  };
  return p.before.size() == static_cast<size_t>(p.width * p.height) &&
         ids(p.before, 4095) && p.mask.size() == p.before.size() &&
         ids(p.mask, 1) &&
         std::find(p.mask.begin(), p.mask.end(), 1) != p.mask.end() &&
         p.palette >= -1 && p.palette <= 255 && p.sheets.size() <= 16 &&
         ids(p.sheets, 0xffff);
}

inline Json Encode(const Placement& p) {
  return {{"id", p.id},
          {"asset_id", p.asset_id},
          {"asset_sha256", p.asset_sha256},
          {"catalog_path", p.catalog_path},
          {"src_x", p.src_x},
          {"src_y", p.src_y},
          {"src_w", p.src_w},
          {"src_h", p.src_h},
          {"bpp", p.bpp},
          {"map_id", p.map_id},
          {"x", p.x},
          {"y", p.y},
          {"width", p.width},
          {"height", p.height},
          {"before", p.before},
          {"mask", p.mask},
          {"before_sha256", BeforeSha256(p.before)},
          {"palette", p.palette},
          {"sheets", p.sheets},
          {"state", p.state},
          {"reason", p.reason}};
}

inline bool Decode(const Json& row, Placement& p) {
  if (!row.is_object() || row.size() != 21)
    return false;
  const auto number = [](const Json& n) {
    return n.is_number_unsigned()
               ? n.get<uint64_t>() <= 65535
               : n.is_number_integer() && n.get<int64_t>() >= -1 &&
                     n.get<int64_t>() <= 65535;
  };
  for (auto key : {"id", "asset_id", "asset_sha256", "catalog_path", "state",
                   "reason", "before_sha256"})
    if (!row.contains(key) || !row[key].is_string())
      return false;
  for (auto key : {"src_x", "src_y", "src_w", "src_h", "bpp", "map_id", "x",
                   "y", "width", "height", "palette"})
    if (!row.contains(key) || !number(row[key]))
      return false;
  for (auto key : {"before", "mask", "sheets"}) {
    if (!row.contains(key) || !row[key].is_array() || row[key].size() > 1024)
      return false;
    for (const auto& n : row[key])
      if (!number(n))
        return false;
  }
  row["id"].get_to(p.id);
  row["asset_id"].get_to(p.asset_id);
  row["asset_sha256"].get_to(p.asset_sha256);
  row["catalog_path"].get_to(p.catalog_path);
  row["src_x"].get_to(p.src_x);
  row["src_y"].get_to(p.src_y);
  row["src_w"].get_to(p.src_w);
  row["src_h"].get_to(p.src_h);
  row["bpp"].get_to(p.bpp);
  row["map_id"].get_to(p.map_id);
  row["x"].get_to(p.x);
  row["y"].get_to(p.y);
  row["width"].get_to(p.width);
  row["height"].get_to(p.height);
  row["before"].get_to(p.before);
  row["mask"].get_to(p.mask);
  row["palette"].get_to(p.palette);
  row["sheets"].get_to(p.sheets);
  row["state"].get_to(p.state);
  row["reason"].get_to(p.reason);
  return Valid(p) && row["before_sha256"] == BeforeSha256(p.before);
}

// Never follow a link through the proposal tree. Missing directories are
// created one component at a time only during an explicit Save.
inline absl::Status CheckPath(const fs::path& root, const fs::path& path,
                              bool create) {
  std::error_code ec;
  const auto rel = path.lexically_relative(root);
  if (root.empty() || rel.empty() || rel.is_absolute() ||
      *rel.begin() == ".." || !fs::is_directory(root, ec) ||
      fs::canonical(root, ec) != root || ec)
    return absl::FailedPreconditionError(
        "Plan Art needs a local project directory");
  auto at = root;
  for (const auto& part : rel) {
    at /= part;
    auto st = fs::symlink_status(at, ec);
    if (st.type() == fs::file_type::not_found) {
      if (!create || at == path)
        return absl::OkStatus();
      ec.clear();
      fs::create_directory(at, ec);
      if (ec)
        return absl::PermissionDeniedError("Cannot create Plan Art directory");
      st = fs::symlink_status(at, ec);
    }
    if (ec || fs::is_symlink(st) ||
        (at == path ? !fs::is_regular_file(st) : !fs::is_directory(st)))
      return absl::FailedPreconditionError("Unsafe Plan Art sidecar path");
  }
  return absl::OkStatus();
}

inline absl::StatusOr<std::optional<std::string>> Read(const fs::path& path) {
  std::error_code ec;
  const auto st = fs::symlink_status(path, ec);
  if (st.type() == fs::file_type::not_found)
    return std::optional<std::string>{};
  if (ec || !fs::is_regular_file(st))
    return absl::PermissionDeniedError("Cannot inspect Plan Art file");
  const auto size = fs::file_size(path, ec);
  if (ec || size > kLimit)
    return absl::DataLossError("Unreadable or oversized Plan Art file");
  std::ifstream in(path, std::ios::binary);
  std::string bytes(static_cast<size_t>(size), '\0');
  if (!in || !in.read(bytes.data(), bytes.size()) ||
      in.peek() != std::char_traits<char>::eof() || in.bad())
    return absl::DataLossError("Plan Art file changed while reading");
  return std::optional<std::string>(std::move(bytes));
}
}  // namespace detail

class Store {
 public:
  const std::vector<Placement>& placements() const { return entries_; }
  uint64_t revision() const { return revision_; }
  const std::filesystem::path& path() const { return path_; }

  // Compare two already-read snapshots. A revision alone cannot identify
  // a replacement file, and a second read could observe a newer writer.
  bool SameSavedDocument(const Store& other) const {
    return loaded_ && other.loaded_ && baseline_.has_value() &&
           root_ == other.root_ && path_ == other.path_ &&
           revision_ == other.revision_ && baseline_ == other.baseline_;
  }

  absl::Status Load(const std::filesystem::path& project_directory,
                    const std::filesystem::path& proposals = {}) {
    namespace fs = std::filesystem;
    loaded_ = false;
    std::error_code ec;
    if (project_directory.empty())
      return absl::InvalidArgumentError("Open a project first");
    const auto requested =
        fs::absolute(project_directory, ec).lexically_normal();
    if (ec)
      return absl::InvalidArgumentError("Invalid project directory");
    auto root = fs::canonical(requested, ec);
    if (ec)
      return absl::InvalidArgumentError("Missing project directory");
    auto relative =
        proposals.empty() ? fs::path(".workspace/proposals") : proposals;
    if (relative.is_absolute()) {
      relative = relative.lexically_normal().lexically_relative(requested);
      if (relative.empty() || *relative.begin() == "..")
        relative = proposals.lexically_normal().lexically_relative(root);
    }
    if (relative.empty() || relative == "." || relative.is_absolute())
      return absl::InvalidArgumentError("Invalid proposal directory");
    auto path =
        (root / relative / "plan-art" / "placements.json").lexically_normal();
    auto safe = detail::CheckPath(root, path, false);
    if (!safe.ok())
      return safe;
    auto bytes = detail::Read(path);
    if (!bytes.ok())
      return bytes.status();
    uint64_t revision = 0;
    std::vector<Placement> entries;
    if (*bytes) {
      const auto doc = detail::ParsePlanDocument(**bytes);
      if (!doc.is_object() || doc.size() != 3 || !doc.contains("schema") ||
          doc["schema"] != "yaze.plan_art.v1" || !doc.contains("revision") ||
          !doc["revision"].is_number_unsigned() ||
          !(revision = doc["revision"].get<uint64_t>()) ||
          revision > detail::kMaxRevision || !doc.contains("placements") ||
          !doc["placements"].is_array() ||
          doc["placements"].size() > detail::kMaxEntries)
        return absl::DataLossError("Unsupported or damaged Plan Art document");
      std::set<std::string> seen;
      for (const auto& row : doc["placements"]) {
        auto& p = entries.emplace_back();
        if (!detail::Decode(row, p) || !seen.insert(p.id).second)
          return absl::DataLossError("Invalid or repeated Plan Art placement");
      }
    }
    root_ = std::move(root);
    path_ = std::move(path);
    entries_ = std::move(entries);
    baseline_ = std::move(*bytes);
    revision_ = revision;
    loaded_ = true;
    return absl::OkStatus();
  }

  // File order is paint order. Undo of Remove restores the original
  // position, including when later stamps overlap this one.
  absl::StatusOr<std::string> Add(
      Placement p, std::optional<size_t> paint_index = std::nullopt) {
    if (!loaded_)
      return Unbound();
    const size_t index = paint_index.value_or(entries_.size());
    if (index > entries_.size())
      return absl::OutOfRangeError("Invalid Plan Art paint order");
    if (entries_.size() >= detail::kMaxEntries)
      return absl::ResourceExhaustedError("Plan Art is full");
    if (p.id.empty()) {
      const auto now =
          std::chrono::high_resolution_clock::now().time_since_epoch().count();
      p.id = "art-" +
             core::ComputeSourceArtifactSha256(std::to_string(now) + "-" +
                                               std::to_string(revision_) + "-" +
                                               std::to_string(entries_.size()))
                 .substr(0, 24);
    }
    if (Find(p.id) != entries_.end())
      return absl::AlreadyExistsError("Duplicate Plan Art ID");
    if (!Prepare(p))
      return absl::InvalidArgumentError(
          "Check Plan Art source, footprint and original cells");
    const auto placed = entries_.insert(entries_.begin() + index, std::move(p));
    return placed->id;
  }
  absl::Status Update(Placement p) {
    if (!loaded_)
      return Unbound();
    auto it = Find(p.id);
    if (it == entries_.end())
      return absl::NotFoundError("Unknown Plan Art ID");
    if (!Prepare(p))
      return absl::InvalidArgumentError("Invalid Plan Art edit");
    *it = std::move(p);
    return absl::OkStatus();
  }
  absl::Status Remove(const std::string& id) {
    if (!loaded_)
      return Unbound();
    auto it = Find(id);
    if (it == entries_.end())
      return absl::NotFoundError("Unknown Plan Art ID");
    entries_.erase(it);
    return absl::OkStatus();
  }
  // Compare and Place are separate user actions. Neither may publish a
  // selection from a superseded proposal, even with a reused revision.
  absl::Status CheckSaved(uint64_t expected_revision) const {
    if (!loaded_)
      return Unbound();
    if (!baseline_ || expected_revision != revision_)
      return Conflict();
    auto status = detail::CheckPath(root_, path_, false);
    if (!status.ok())
      return status;
    auto current = detail::Read(path_);
    if (!current.ok())
      return current.status();
    if (*current != baseline_)
      return Conflict();
    return absl::OkStatus();
  }

  // Bind a copied brief to the exact saved bytes. Another process can
  // replace the plan without advancing its revision after the copy.
  absl::StatusOr<std::string> SavedDigest(uint64_t expected_revision) const {
    auto status = CheckSaved(expected_revision);
    if (!status.ok())
      return status;
    return core::ComputeSourceArtifactSha256(*baseline_);
  }

  absl::Status Save() { return Save(revision_); }
  absl::Status Save(uint64_t expected_revision) {
    if (!loaded_)
      return Unbound();
    if (expected_revision != revision_)
      return Conflict();
    if (revision_ >= detail::kMaxRevision)
      return absl::ResourceExhaustedError("Plan revision limit");
    detail::Json doc = {{"schema", "yaze.plan_art.v1"},
                        {"revision", revision_ + 1},
                        {"placements", detail::Json::array()}};
    for (const auto& p : entries_)
      doc["placements"].push_back(detail::Encode(p));
    auto bytes = doc.dump(2) + "\n";
    if (bytes.size() > detail::kLimit)
      return absl::ResourceExhaustedError("Plan exceeds 4 MiB");
    auto status = detail::CheckPath(root_, path_, true);
    if (!status.ok())
      return status;
    auto lock = core::AcquireSourceArtifactPublicationLock({path_});
    if (!lock.ok())
      return lock.status();
    status = detail::CheckPath(root_, path_, false);
    if (!status.ok())
      return status;
    auto current = detail::Read(path_);
    if (!current.ok())
      return current.status();
    if (*current != baseline_)
      return Conflict();
    status = project::WriteProjectFileAtomically(path_.string(), bytes,
                                                 baseline_.has_value());
    if (!status.ok())
      return status;
    auto saved = detail::Read(path_);
    if (!saved.ok())
      return saved.status();
    if (!*saved || **saved != bytes)
      return Conflict();
    baseline_ = std::move(bytes);
    ++revision_;
    return absl::OkStatus();
  }

 private:
  static absl::Status Unbound() {
    return absl::FailedPreconditionError("Load Plan Art first");
  }
  static absl::Status Conflict() {
    return absl::AbortedError(
        "Plan Art changed on disk. Keep the draft and review conflicts.");
  }
  static bool Prepare(Placement& p) {
    if (p.mask.empty() && p.before.size() <= 1024)
      p.mask.assign(p.before.size(), 1);
    return detail::Valid(p);
  }
  std::vector<Placement>::iterator Find(const std::string& id) {
    return std::find_if(entries_.begin(), entries_.end(),
                        [&](const auto& p) { return p.id == id; });
  }
  bool loaded_ = false;
  uint64_t revision_ = 0;
  std::filesystem::path root_, path_;
  std::optional<std::string> baseline_;
  std::vector<Placement> entries_;
};
}  // namespace yaze::editor::plan_art
#endif
