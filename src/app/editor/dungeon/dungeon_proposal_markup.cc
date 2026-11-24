#include "app/editor/dungeon/dungeon_proposal_markup.h"

#include <algorithm>
#include <fstream>
#include <optional>
#include <string_view>
#include <utility>

#include "absl/status/statusor.h"
#include "absl/strings/str_format.h"
#include "core/source_artifact_publisher.h"
#include "nlohmann/json.hpp"

namespace yaze::editor {
namespace {

namespace fs = std::filesystem;
using nlohmann::json;

constexpr std::string_view kMarkupSchema = "yaze.dungeon_proposal_markup.v1";
constexpr size_t kMaxMarkupEntries = 2048;
constexpr size_t kMaxArtifactBytes = 4 * 1024 * 1024;

const char* KindName(ProposalMarkupKind kind) {
  switch (kind) {
    case ProposalMarkupKind::kStroke:
      return "stroke";
    case ProposalMarkupKind::kArrow:
      return "arrow";
    case ProposalMarkupKind::kComment:
      return "comment";
  }
  return "";
}

std::optional<ProposalMarkupKind> ParseKind(const json& raw) {
  for (auto kind : {ProposalMarkupKind::kStroke, ProposalMarkupKind::kArrow,
                    ProposalMarkupKind::kComment}) {
    if (raw == KindName(kind))
      return kind;
  }
  return std::nullopt;
}

bool HasText(std::string_view text) {
  return text.find_first_not_of(" \t\r\n") != std::string::npos;
}

bool ValidEntry(const ProposalMarkupEntry& entry) {
  if (entry.room_id < 0 || entry.room_id > 0xFFFF ||
      entry.points.size() > kProposalMarkupMaxPoints ||
      !std::all_of(entry.points.begin(), entry.points.end(), [](auto p) {
        return p.x >= 0 && p.x < kProposalMarkupRoomPixels && p.y >= 0 &&
               p.y < kProposalMarkupRoomPixels;
      })) {
    return false;
  }
  switch (entry.kind) {
    case ProposalMarkupKind::kComment:
      return entry.points.size() == 1 &&
             entry.text.size() <= kProposalMarkupMaxCommentBytes &&
             HasText(entry.text) && entry.text.find('\0') == std::string::npos;
    case ProposalMarkupKind::kArrow:
      return entry.points.size() == 2 &&
             entry.points.front() != entry.points.back() && entry.text.empty();
    case ProposalMarkupKind::kStroke:
      return entry.points.size() >= 2 && entry.text.empty();
  }
  return false;
}

std::string ProposalFilename(const fs::path& path) {
  const auto utf8 = path.filename().u8string();
  return std::string(utf8.begin(), utf8.end());
}

absl::StatusOr<std::optional<std::string>> ReadArtifact(const fs::path& path) {
  std::error_code error;
  const auto status = fs::symlink_status(path, error);
  if (status.type() == fs::file_type::not_found)
    return std::nullopt;
  if (error || !fs::is_regular_file(status)) {
    return absl::UnavailableError(
        absl::StrFormat("Cannot read regular file %s", path.string()));
  }
  const auto size = fs::file_size(path, error);
  if (error || size > kMaxArtifactBytes) {
    return absl::UnavailableError(
        absl::StrFormat("Cannot read bounded file %s", path.string()));
  }
  std::ifstream in(path, std::ios::binary);
  std::string bytes(static_cast<size_t>(size), '\0');
  if (!in || !in.read(bytes.data(), bytes.size()) ||
      in.peek() != std::char_traits<char>::eof() || in.bad()) {
    return absl::DataLossError(
        absl::StrFormat("Could not read %s completely", path.string()));
  }
  return bytes;
}

bool IsBoundedInt(const json& value, uint32_t limit) {
  if (value.is_number_unsigned())
    return value.get<uint64_t>() <= limit;
  if (!value.is_number_integer())
    return false;
  const auto number = value.get<int64_t>();
  return number >= 0 && static_cast<uint64_t>(number) <= limit;
}

absl::StatusOr<std::vector<ProposalMarkupEntry>> ParseSidecar(
    const std::optional<std::string>& bytes, const fs::path& proposal_path) {
  if (!bytes)
    return std::vector<ProposalMarkupEntry>{};
  const auto invalid = [] {
    return absl::FailedPreconditionError(
        "Invalid proposal feedback file. Existing feedback was left intact.");
  };
  const auto root = json::parse(*bytes, nullptr, false);
  if (!root.is_object() || !root.contains("schema") ||
      root["schema"] != std::string(kMarkupSchema) ||
      !root.contains("proposal_file") ||
      root["proposal_file"] != ProposalFilename(proposal_path) ||
      !root.contains("annotations") || !root["annotations"].is_array() ||
      root["annotations"].size() > kMaxMarkupEntries) {
    return invalid();
  }
  std::vector<ProposalMarkupEntry> entries;
  entries.reserve(root["annotations"].size());
  uint32_t last_id = 0;
  for (const auto& row : root["annotations"]) {
    if (!row.is_object() || !row.contains("id") ||
        !IsBoundedInt(row["id"], UINT32_MAX - 1) || !row.contains("room") ||
        !IsBoundedInt(row["room"], 0xFFFF) || !row.contains("kind") ||
        !row.contains("points") || !row["points"].is_array() ||
        row["points"].size() > kProposalMarkupMaxPoints ||
        !row.contains("text") || !row["text"].is_string() ||
        !row.contains("proposal_sha256") ||
        !row["proposal_sha256"].is_string()) {
      return invalid();
    }
    const auto kind = ParseKind(row["kind"]);
    const uint32_t id = row["id"].get<uint32_t>();
    if (!kind || id <= last_id)
      return invalid();
    ProposalMarkupEntry entry;
    entry.id = id;
    entry.room_id = row["room"].get<int>();
    entry.kind = *kind;
    entry.text = row["text"].get<std::string>();
    entry.proposal_sha256 = row["proposal_sha256"].get<std::string>();
    for (const auto& point : row["points"]) {
      if (!point.is_array() || point.size() != 2 ||
          !IsBoundedInt(point[0], kProposalMarkupRoomPixels - 1) ||
          !IsBoundedInt(point[1], kProposalMarkupRoomPixels - 1)) {
        return invalid();
      }
      entry.points.push_back({point[0].get<int>(), point[1].get<int>()});
    }
    if (!ValidEntry(entry) || entry.proposal_sha256.size() != 64 ||
        entry.proposal_sha256.find_first_not_of("0123456789abcdef") !=
            std::string::npos) {
      return invalid();
    }
    entries.push_back(std::move(entry));
    last_id = id;
  }
  return entries;
}

std::string SerializeSidecar(const std::vector<ProposalMarkupEntry>& entries,
                             const fs::path& proposal_path) {
  json rows = json::array();
  for (const auto& entry : entries) {
    json points = json::array();
    for (auto point : entry.points)
      points.push_back({point.x, point.y});
    rows.push_back({{"id", entry.id},
                    {"room", entry.room_id},
                    {"kind", KindName(entry.kind)},
                    {"points", std::move(points)},
                    {"text", entry.text},
                    {"proposal_sha256", entry.proposal_sha256}});
  }
  return json({{"schema", kMarkupSchema},
               {"proposal_file", ProposalFilename(proposal_path)},
               {"annotations", std::move(rows)}})
             .dump(2, ' ', false, json::error_handler_t::replace) +
         "\n";
}

}  // namespace

void DungeonProposalMarkup::RememberSidecarState() {
  sidecar_known_ = true;
  std::error_code ec;
  sidecar_exists_ = !sidecar_path_.empty() && fs::exists(sidecar_path_, ec);
  sidecar_size_ = 0;
  sidecar_time_ = {};
  if (sidecar_exists_ && !ec) {
    sidecar_size_ = fs::file_size(sidecar_path_, ec);
    if (ec)
      sidecar_size_ = 0;
    sidecar_time_ = fs::last_write_time(sidecar_path_, ec);
    if (ec)
      sidecar_time_ = {};
  }
}

void DungeonProposalMarkup::Open(const fs::path& proposal_path) {
  ++generation_;
  ready_ = false;
  sidecar_known_ = false;
  std::error_code error;
  const auto canonical_path = fs::canonical(proposal_path, error);
  if (error || canonical_path != proposal_path_)
    entries_.clear();
  if (error) {
    error_ = absl::StrFormat("Cannot resolve proposal path %s",
                             proposal_path.string());
    return;
  }
  proposal_path_ = canonical_path;
  sidecar_path_ = proposal_path_;
  sidecar_path_ += ".feedback.json";
  auto proposal_hash = core::ComputeSourceArtifactFileSha256(proposal_path_);
  if (!proposal_hash.ok()) {
    error_ = std::string(proposal_hash.status().message());
    return;
  }
  auto feedback = ReadArtifact(sidecar_path_);
  if (!feedback.ok()) {
    error_ = std::string(feedback.status().message());
    return;
  }
  auto entries = ParseSidecar(*feedback, proposal_path_);
  if (!entries.ok()) {
    error_ = std::string(entries.status().message());
    return;
  }
  proposal_sha256_ = std::move(*proposal_hash);
  entries_ = std::move(*entries);
  ready_ = true;
  error_.clear();
  RememberSidecarState();
}

bool DungeonProposalMarkup::ReloadIfChanged() {
  if (!ready_ || sidecar_path_.empty())
    return false;
  std::error_code ec;
  const bool exists = fs::exists(sidecar_path_, ec);
  if (ec)
    return false;
  uintmax_t size = 0;
  fs::file_time_type time{};
  if (exists) {
    size = fs::file_size(sidecar_path_, ec);
    if (ec)
      return false;
    time = fs::last_write_time(sidecar_path_, ec);
    if (ec)
      return false;
  }
  if (sidecar_known_ && exists == sidecar_exists_ &&
      (!exists || (size == sidecar_size_ && time == sidecar_time_))) {
    return false;
  }
  auto feedback = ReadArtifact(sidecar_path_);
  if (!feedback.ok()) {
    error_ = std::string(feedback.status().message());
    RememberSidecarState();
    return false;
  }
  auto entries = ParseSidecar(*feedback, proposal_path_);
  if (!entries.ok()) {
    error_ = std::string(entries.status().message());
    RememberSidecarState();
    return false;
  }
  const bool changed = (entries_ != *entries);
  entries_ = std::move(*entries);
  error_.clear();
  RememberSidecarState();
  return changed || sidecar_exists_;
}

bool DungeonProposalMarkup::Add(const ProposalMarkupEntry& draft) {
  if (!ready_)
    return false;
  const auto status = AddInternal(draft);
  error_ = std::string(status.message());
  return status.ok();
}

absl::Status DungeonProposalMarkup::AddInternal(
    const ProposalMarkupEntry& draft) {
  if (!ValidEntry(draft))
    return absl::InvalidArgumentError("Invalid proposal markup.");
  auto lock = core::AcquireSourceArtifactPublicationLock(
      {sidecar_path_}, {"proposal markup", "proposal feedback"},
      {proposal_path_});
  if (!lock.ok())
    return lock.status();
  auto proposal = ReadArtifact(proposal_path_);
  if (!proposal.ok())
    return proposal.status();
  if (!*proposal ||
      core::ComputeSourceArtifactSha256(**proposal) != proposal_sha256_) {
    return absl::FailedPreconditionError(
        "The proposal changed on disk. Reload it before adding markup.");
  }
  auto feedback = ReadArtifact(sidecar_path_);
  if (!feedback.ok())
    return feedback.status();
  auto updated = ParseSidecar(*feedback, proposal_path_);
  if (!updated.ok())
    return updated.status();
  if (updated->size() >= kMaxMarkupEntries ||
      (!updated->empty() && updated->back().id == UINT32_MAX - 1)) {
    return absl::ResourceExhaustedError("The proposal feedback file is full.");
  }
  updated->push_back(draft);
  auto& entry = updated->back();
  entry.id = updated->size() == 1 ? 1 : (*updated)[updated->size() - 2].id + 1;
  entry.proposal_sha256 = proposal_sha256_;
  auto bytes = SerializeSidecar(*updated, proposal_path_);
  if (bytes.size() > kMaxArtifactBytes) {
    return absl::ResourceExhaustedError("The proposal feedback file is full.");
  }
  auto status = core::PublishSourceArtifacts(
      **lock,
      {{proposal_path_, *proposal, **proposal},
       {sidecar_path_, *feedback, std::move(bytes)}},
      proposal_sha256_);
  if (status.ok()) {
    entries_ = std::move(*updated);
    RememberSidecarState();
  }
  return status;
}

}  // namespace yaze::editor
