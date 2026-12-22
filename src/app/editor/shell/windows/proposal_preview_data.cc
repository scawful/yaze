#include "app/editor/shell/windows/proposal_preview_data.h"

#include <algorithm>
#include <fstream>
#include <optional>

#include "absl/strings/str_format.h"
#include "app/editor/dungeon/dungeon_proposal_overlay.h"
#include "app/editor/overworld/live_proposal.h"
#include "core/actor_proposal.h"
#include "core/source_artifact_publisher.h"
#include "nlohmann/json.hpp"

namespace yaze::editor {
namespace {
namespace fs = std::filesystem;
using nlohmann::json;
using Page = ProposalPreviewPage;
using Mark = Page::Mark;
constexpr size_t kJsonLimit = 2 << 20;
constexpr size_t kImageLimit = 12 << 20;
constexpr size_t kRomLimit = 16 << 20;
constexpr size_t kPageLimit = 32;

std::optional<std::string> Read(const fs::path& file, size_t limit) {
  std::error_code ec;
  if (!fs::is_regular_file(file, ec))
    return std::nullopt;
  const auto size = fs::file_size(file, ec);
  if (ec || size > limit)
    return std::nullopt;
  std::ifstream in(file, std::ios::binary);
  std::string bytes(size, '\0');
  if (!in.read(bytes.data(), bytes.size()) || in.peek() != EOF)
    return std::nullopt;
  return bytes;
}

bool IsDigest(const std::string& value) {
  return value.size() == 64 &&
         value.find_first_not_of("0123456789abcdef") == std::string::npos;
}

fs::path LocalFile(const fs::path& directory, const fs::path& path) {
  if (path.empty() || path.has_root_path())
    return {};
  std::error_code ec;
  const auto root = fs::canonical(directory, ec);
  if (ec)
    return {};
  const auto file = fs::canonical(root / path, ec);
  if (ec)
    return {};
  const auto rel = file.lexically_relative(root);
  if (rel.empty() || rel.is_absolute() || *rel.begin() == "..")
    return {};
  return file;
}

std::string Field(const json& j, const char* name) {
  auto it = j.find(name);
  return it != j.end() && it->is_string() ? it->get<std::string>() : "";
}

void ReadImages(const json& items, const fs::path& root, const char* path_key,
                const char* label_key, std::string_view default_label,
                std::vector<Page>& pages) {
  if (!items.is_array())
    return;
  for (const auto& item : items) {
    if (!item.is_object() || pages.size() >= kPageLimit)
      continue;
    auto path = LocalFile(root, Field(item, path_key));
    auto hash = Field(item, "sha256");
    if ((path.extension() != ".png" && path.extension() != ".PNG") ||
        !IsDigest(hash))
      continue;
    auto label = Field(item, label_key);
    if (label.empty())
      label = default_label;
    pages.push_back({label, path, hash});
  }
}

std::array<float, 2> Tile(float x, float y, float side) {
  return {(x + .5f) / side, (y + .5f) / side};
}

void AddDungeonPages(const DungeonProposalOverlay& overlay,
                     std::vector<Page>& pages) {
  for (const auto& room : overlay.rooms) {
    if (pages.size() >= kPageLimit)
      break;
    Page page{absl::StrFormat("Proposed overlay · Room $%03X", room.room_id)};
    for (const auto& layer : overlay.layers) {
      if (!layer.visible)
        continue;
      for (const auto& shape : layer.shapes) {
        if (shape.room_id != room.room_id || shape.tiles.empty())
          continue;
        const bool rect = shape.type == ProposalShapeType::kRect;
        Mark mark{rect                                     ? Mark::kRect
                  : shape.type == ProposalShapeType::kPath ? Mark::kPath
                                                           : Mark::kPoint,
                  layer.color_rgba};
        for (const auto& t : shape.tiles)
          mark.points.push_back(Tile(t.x, t.y, 64));
        if (rect && mark.points.size() == 2) {
          for (int i = 0; i < 2; ++i) {
            mark.points[0][i] -= .5f / 64;
            mark.points[1][i] += .5f / 64;
          }
        }
        page.marks.push_back(std::move(mark));
      }
    }
    if (!page.marks.empty())
      pages.push_back(std::move(page));
  }
}

void AddRomPage(const core::ProposalQueueEntry& entry,
                std::vector<Page>& pages) {
  if (entry.baseline_sha256 == entry.candidate_sha256 &&
      entry.kind == "workbench" && !pages.empty())
    return;
  auto base = Read(entry.baseline_rom_path, kRomLimit);
  auto draft = Read(entry.candidate_rom_path, kRomLimit);
  if (!base || !draft ||
      core::ComputeSourceArtifactSha256(*base) != entry.baseline_sha256 ||
      core::ComputeSourceArtifactSha256(*draft) != entry.candidate_sha256)
    return;
  Page page;
  page.byte_map = true;
  const size_t size = std::max(base->size(), draft->size());
  size_t changed = 0;
  for (size_t i = 0; i < size; ++i) {
    if (i < base->size() && i < draft->size() && (*base)[i] == (*draft)[i])
      continue;
    ++changed;
    ++page.changed_bytes[(static_cast<uint64_t>(i) *
                          page.changed_bytes.size()) /
                         size];
  }
  page.label = absl::StrFormat("Private ROM · %d changed byte%s", changed,
                               changed == 1 ? "" : "s");
  pages.push_back(std::move(page));
}
}  // namespace

std::vector<ProposalPreviewPage> LoadIndexedProposalPreviewPages(
    const fs::path& directory, const std::string& revision) {
  std::vector<Page> pages;
  if (directory.empty() || !IsDigest(revision))
    return pages;
  const auto index =
      LocalFile(directory, fs::path("previews") / (revision + ".json"));
  const auto text = Read(index, kJsonLimit);
  if (!text)
    return pages;
  const auto doc = json::parse(*text, nullptr, false);
  if (!doc.is_object() || Field(doc, "schema") != "yaze.proposal-preview.v1" ||
      Field(doc, "revision_sha256") != revision || !doc.contains("images"))
    return pages;
  ReadImages(doc["images"], index.parent_path(), "file", "label",
             "Proposal artwork", pages);
  return pages;
}

std::vector<ProposalPreviewPage> LoadProposalPreviewPages(
    const core::ProposalQueueEntry& entry,
    const std::filesystem::path& directory) {
  auto pages =
      LoadIndexedProposalPreviewPages(directory, entry.revision_sha256);
  if (!pages.empty())
    return pages;
  if (entry.kind == "private_rom") {
    AddRomPage(entry, pages);
    return pages;
  }
  if (!core::VerifyProposalQueueEntry(entry).ok())
    return pages;
  const fs::path path(entry.packet_path);
  const auto text = Read(
      entry.kind == "workbench" ? path / "proposal.json" : path, kJsonLimit);
  if (!text)
    return pages;
  if (entry.kind == "workbench" || entry.kind == "overworld") {
    const auto doc = json::parse(*text, nullptr, false);
    const bool draft = entry.kind == "workbench";
    const char* key = draft ? "references" : "attachments";
    if (doc.is_object() && doc.contains(key))
      ReadImages(doc[key], draft ? path : path.parent_path(), "path",
                 draft ? "" : "caption", "Reference image", pages);
    if (draft) {
      AddRomPage(entry, pages);
    } else if (auto p = ParseLiveProposal(*text, 0xc0, 0x10000); p.ok()) {
      for (int map : LiveProposalMaps(*p)) {
        if (pages.size() >= kPageLimit)
          break;
        Page page{absl::StrFormat("Proposed tiles · Map $%02X", map)};
        for (const auto& cell : p->cells) {
          if (cell.map_id == map)
            page.marks.push_back(
                {Mark::kRect,
                 p->groups[cell.group].color_rgba,
                 {{cell.x / 32.f, cell.y / 32.f},
                  {(cell.x + 1) / 32.f, (cell.y + 1) / 32.f}}});
        }
        if (!page.marks.empty())
          pages.push_back(std::move(page));
      }
    }
  } else if (entry.kind == "actor") {
    if (auto p = core::ParseActorProposal(*text); p.ok()) {
      Page page{"Actor placement · " + entry.target};
      for (const auto& from : p->expected)
        page.marks.push_back(
            {Mark::kPoint, 0xa3aabaff, {Tile(from.x, from.y, 32)}});
      if (p->destination)
        page.marks.push_back(
            {Mark::kPoint,
             0x38e8caff,
             {Tile((*p->destination)[0], (*p->destination)[1], 32)}});
      if (!page.marks.empty())
        pages.push_back(std::move(page));
    }
  } else if (entry.kind == "dungeon") {
    if (auto p = ParseDungeonProposalOverlay(*text, 0xffff); p.ok())
      AddDungeonPages(*p, pages);
  }
  return pages;
}

absl::StatusOr<util::PngImage> ReadProposalPreviewImage(
    const ProposalPreviewPage& page) {
  std::vector<uint8_t> bytes = page.image_png;
  if (bytes.empty()) {
    auto raw = Read(page.image, kImageLimit);
    if (!raw || core::ComputeSourceArtifactSha256(*raw) != page.sha256)
      return absl::FailedPreconditionError(
          "Preview artwork changed or is missing");
    bytes.assign(raw->begin(), raw->end());
  }
  int w, h;
  if (!util::ReadPngHeaderSize(bytes, w, h) || w <= 0 || h <= 0 || w > 4096 ||
      h > 4096 || static_cast<int64_t>(w) * h > (12 << 20))
    return absl::InvalidArgumentError("Unsupported preview dimensions");
  auto image = util::DecodePng(bytes);
  if (image.ok() && image->indexed &&
      std::any_of(
          image->indices.begin(), image->indices.end(),
          [&](uint8_t index) { return index >= image->palette.size(); }))
    return absl::InvalidArgumentError("Preview has a missing palette entry");
  return image;
}
}  // namespace yaze::editor
