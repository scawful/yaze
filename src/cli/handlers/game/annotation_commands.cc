#include "cli/handlers/game/annotation_commands.h"

#include <cmath>
#include <cstddef>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <system_error>
#include <tuple>
#include <utility>
#include <vector>

#include "absl/strings/str_format.h"
#include "cli/service/resources/command_context.h"
#include "core/project.h"
#include "rom/rom.h"
#include "util/macro.h"
#include "zelda3/dungeon/dimension_service.h"
#include "zelda3/dungeon/dungeon_editor_system.h"
#include "zelda3/dungeon/room.h"
#include "zelda3/dungeon/room_object.h"
#include "zelda3/resource_labels.h"
#include "zelda3/sprite/sprite.h"

namespace yaze {
namespace cli {
namespace handlers {

namespace {

namespace fs = std::filesystem;

// Pins and arrow heads on a rendered room, in 8px tiles.
constexpr double kRenderMarkTiles = 1.5;

std::string JsonNumber(double value) {
  if (!std::isfinite(value))
    return "0";
  if (value == std::floor(value) && std::fabs(value) < 1e9)
    return absl::StrFormat("%d", static_cast<long long>(value));
  return absl::StrFormat("%.3f", value);
}

std::string ShapesJson(const core::CanvasAnnotation& annotation) {
  std::string out = "[";
  for (size_t s = 0; s < annotation.shapes.size(); ++s) {
    const auto& shape = annotation.shapes[s];
    if (s > 0)
      out += ",";
    out += absl::StrFormat("{\"type\":\"%s\",\"points\":[",
                           core::AnnotationShapeTypeName(shape.type));
    for (size_t p = 0; p < shape.points.size(); ++p) {
      if (p > 0)
        out += ",";
      out += absl::StrFormat("[%s,%s]", JsonNumber(shape.points[p].x),
                             JsonNumber(shape.points[p].y));
    }
    out += "]}";
  }
  out += "]";
  return out;
}

std::string RectJson(const core::AnnotationRect& rect) {
  return absl::StrFormat("{\"x0\":%s,\"y0\":%s,\"x1\":%s,\"y1\":%s}",
                         JsonNumber(rect.x0), JsonNumber(rect.y0),
                         JsonNumber(rect.x1), JsonNumber(rect.y1));
}

std::string CellsJson(const std::vector<core::AnnotationCell>& cells) {
  std::string out = "[";
  for (size_t i = 0; i < cells.size(); ++i) {
    if (i > 0)
      out += ",";
    out += absl::StrFormat("{\"map\":%d,\"x\":%d,\"y\":%d}", cells[i].map_id,
                           cells[i].x, cells[i].y);
  }
  out += "]";
  return out;
}

const char* UnitsFor(core::AnnotationTargetKind kind) {
  switch (kind) {
    case core::AnnotationTargetKind::kRoom:
      return "8px_tiles";
    case core::AnnotationTargetKind::kMap:
      return "map_pixels";
    case core::AnnotationTargetKind::kSheet:
      return "sheet_pixels";
  }
  return "";
}

// Loads the footprints of a room's objects and sprites, in 8px tiles, with the
// same hit-test bounds the editor selects objects by.
std::vector<core::AnnotationFootprint> LoadRoomFootprints(Rom* rom,
                                                          int room_id) {
  std::vector<core::AnnotationFootprint> footprints;

  zelda3::DungeonEditorSystem dungeon_editor(rom);
  auto room_or = dungeon_editor.GetRoom(room_id);
  if (room_or.ok()) {
    auto& room = room_or.value();
    room.LoadObjects();
    auto& dims = zelda3::DimensionService::Get();
    const auto& objects = room.GetTileObjects();
    for (size_t index = 0; index < objects.size(); ++index) {
      const auto& object = objects[index];
      const auto hit = dims.GetHitTestBounds(object);
      const double x = std::get<0>(hit);
      const double y = std::get<1>(hit);
      core::AnnotationFootprint footprint;
      footprint.kind = "object";
      footprint.index = static_cast<int>(index);
      footprint.id = object.id_;
      footprint.name = zelda3::GetObjectName(object.id_);
      footprint.layer = static_cast<int>(object.layer_);
      footprint.rect = {x, y, x + std::get<2>(hit), y + std::get<3>(hit)};
      footprints.push_back(std::move(footprint));
    }
  }

  // A sprite position is in 16px units and a sprite covers one 16px cell.
  zelda3::Room sprite_room = zelda3::LoadRoomHeaderFromRom(rom, room_id);
  sprite_room.LoadSprites();
  const auto& sprites = sprite_room.GetSprites();
  for (size_t index = 0; index < sprites.size(); ++index) {
    const auto& sprite = sprites[index];
    const double x = static_cast<double>(sprite.x()) * 2.0;
    const double y = static_cast<double>(sprite.y()) * 2.0;
    core::AnnotationFootprint footprint;
    footprint.kind = "sprite";
    footprint.index = static_cast<int>(index);
    footprint.id = static_cast<int>(sprite.id());
    footprint.name = zelda3::ResolveSpriteLabel(footprint.id).name;
    footprint.layer = static_cast<int>(sprite.layer());
    footprint.rect = {x, y, x + 2.0, y + 2.0};
    footprints.push_back(std::move(footprint));
  }
  return footprints;
}

void AddFootprintArray(resources::OutputFormatter& formatter,
                       const std::string& key, const std::string& kind,
                       const std::vector<core::AnnotationFootprint>& footprints,
                       const std::vector<size_t>& hits) {
  formatter.BeginArray(key);
  for (size_t hit : hits) {
    const auto& footprint = footprints[hit];
    if (footprint.kind != kind)
      continue;
    formatter.BeginObject();
    formatter.AddField("index", footprint.index);
    formatter.AddField("id", footprint.id);
    formatter.AddField("id_hex", kind == "object"
                                     ? absl::StrFormat("0x%03X", footprint.id)
                                     : absl::StrFormat("0x%02X", footprint.id));
    formatter.AddField("name", footprint.name);
    formatter.AddField("layer", footprint.layer);
    formatter.AddField("x", static_cast<int>(footprint.rect.x0));
    formatter.AddField("y", static_cast<int>(footprint.rect.y0));
    formatter.AddField("w",
                       static_cast<int>(footprint.rect.x1 - footprint.rect.x0));
    formatter.AddField("h",
                       static_cast<int>(footprint.rect.y1 - footprint.rect.y0));
    formatter.EndObject();
  }
  formatter.EndArray();
}

// The ROM used to look under room annotations. Loaded on first use, so a call
// that lists only map or sheet annotations never needs one.
class RoomContentsSource {
 public:
  RoomContentsSource(Rom* rom, const resources::ArgumentParser& parser)
      : rom_(rom), parser_(parser) {}

  // Null when no ROM is available; `reason()` then says why.
  const std::vector<core::AnnotationFootprint>* ForRoom(int room_id) {
    if (!EnsureRom())
      return nullptr;
    auto it = rooms_.find(room_id);
    if (it == rooms_.end()) {
      it = rooms_.emplace(room_id, LoadRoomFootprints(rom_, room_id)).first;
    }
    return &it->second;
  }

  const std::string& reason() const { return reason_; }
  // Non-OK when the caller named a ROM and it did not load.
  const absl::Status& status() const { return status_; }

 private:
  bool EnsureRom() {
    if (rom_ != nullptr && rom_->is_loaded())
      return true;
    if (tried_)
      return false;
    tried_ = true;

    resources::CommandContext::Config config;
    config.rom_path = parser_.GetString("rom");
    config.project_context_path = parser_.GetString("project-context");
    config.use_mock_rom = parser_.HasFlag("mock-rom");
    context_ = std::make_unique<resources::CommandContext>(config);
    auto rom_or = context_->GetRom();
    if (!rom_or.ok()) {
      if (config.rom_path.has_value()) {
        status_ = rom_or.status();
      }
      reason_ =
          config.rom_path.has_value()
              ? std::string(rom_or.status().message())
              : "No ROM: pass --rom=<rom> to list the objects and sprites "
                "under room annotations.";
      context_.reset();
      rom_ = nullptr;
      return false;
    }
    rom_ = *rom_or;
    return rom_ != nullptr;
  }

  Rom* rom_ = nullptr;
  const resources::ArgumentParser& parser_;
  // Owns the ROM it loaded and the project runtime context around it.
  std::unique_ptr<resources::CommandContext> context_;
  std::map<int, std::vector<core::AnnotationFootprint>> rooms_;
  bool tried_ = false;
  std::string reason_;
  absl::Status status_;
};

}  // namespace

absl::StatusOr<fs::path> ResolveAnnotationFileArg(
    const resources::ArgumentParser& parser) {
  if (auto file = parser.GetString("annotations");
      file.has_value() && !file->empty()) {
    return fs::path(*file);
  }
  auto context = parser.GetString("project-context");
  if (!context.has_value() || context->empty()) {
    return absl::InvalidArgumentError(
        "Pass --project-context=<project.yaze or .yazeproj> or "
        "--annotations=<annotations.json>");
  }

  std::error_code ec;
  fs::path project_path = fs::absolute(fs::path(*context), ec);
  if (ec)
    project_path = fs::path(*context);
  project_path = project_path.lexically_normal();

  const std::string bundle_root =
      project::YazeProject::ResolveBundleRoot(project_path.string());
  if (!bundle_root.empty()) {
    return fs::path(bundle_root) / core::kCanvasAnnotationFileName;
  }
  if (fs::is_directory(project_path, ec)) {
    return project_path / core::kCanvasAnnotationFileName;
  }
  return project_path.parent_path() / core::kCanvasAnnotationFileName;
}

std::vector<AnnotationRenderLine> RoomAnnotationRenderLines(
    const core::CanvasAnnotationDocument& document, int room_id, int* drawn) {
  std::vector<AnnotationRenderLine> lines;
  int count = 0;
  for (const auto& annotation : document.annotations) {
    if (annotation.target.kind != core::AnnotationTargetKind::kRoom ||
        annotation.target.id != room_id ||
        annotation.status == core::AnnotationStatus::kClosed ||
        annotation.shapes.empty()) {
      continue;
    }
    ++count;
    for (const auto& shape : annotation.shapes) {
      for (const auto& outline :
           core::AnnotationShapeOutline(shape, kRenderMarkTiles)) {
        AnnotationRenderLine line;
        line.reserve(outline.size());
        for (const auto& point : outline) {
          line.emplace_back(
              static_cast<float>(point.x * core::kAnnotationRoomTilePixels),
              static_cast<float>(point.y * core::kAnnotationRoomTilePixels));
        }
        lines.push_back(std::move(line));
      }
    }
  }
  if (drawn != nullptr)
    *drawn = count;
  return lines;
}

// --- annotation-list --------------------------------------------------------

absl::Status AnnotationListCommandHandler::ValidateArgs(
    const resources::ArgumentParser& parser) {
  if (auto target = parser.GetString("target"); target.has_value()) {
    auto parsed = core::ParseAnnotationTarget(*target);
    if (!parsed.ok())
      return parsed.status();
  }
  if (auto status = parser.GetString("status"); status.has_value()) {
    auto parsed = core::ParseAnnotationStatus(*status);
    if (!parsed.ok())
      return parsed.status();
  }
  return absl::OkStatus();
}

absl::Status AnnotationListCommandHandler::Execute(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  ASSIGN_OR_RETURN(const fs::path file, ResolveAnnotationFileArg(parser));

  std::optional<core::AnnotationTarget> target_filter;
  if (auto target = parser.GetString("target"); target.has_value()) {
    ASSIGN_OR_RETURN(const auto parsed, core::ParseAnnotationTarget(*target));
    target_filter = parsed;
  }
  std::optional<core::AnnotationStatus> status_filter;
  if (auto status = parser.GetString("status"); status.has_value()) {
    ASSIGN_OR_RETURN(const auto parsed, core::ParseAnnotationStatus(*status));
    status_filter = parsed;
  }

  std::error_code ec;
  const bool file_exists = fs::exists(file, ec);
  ASSIGN_OR_RETURN(const auto document, core::LoadCanvasAnnotationFile(file));

  std::vector<const core::CanvasAnnotation*> rows;
  for (const auto& annotation : document.annotations) {
    if (target_filter.has_value() && !(annotation.target == *target_filter))
      continue;
    if (status_filter.has_value() && annotation.status != *status_filter)
      continue;
    rows.push_back(&annotation);
  }

  formatter.AddField("file", file.string());
  formatter.AddField("file_exists", file_exists);
  formatter.AddField("total", static_cast<int>(document.annotations.size()));
  formatter.AddField("count", static_cast<int>(rows.size()));

  RoomContentsSource contents(rom, parser);

  formatter.BeginArray("annotations");
  for (const core::CanvasAnnotation* row : rows) {
    const auto& annotation = *row;
    formatter.BeginObject();
    formatter.AddField("id", annotation.id);
    formatter.AddField("target",
                       core::AnnotationTargetToString(annotation.target));
    formatter.AddField(
        "target_kind",
        std::string(core::AnnotationTargetKindName(annotation.target.kind)));
    formatter.AddField("target_id", annotation.target.id);
    formatter.AddField(
        "status", std::string(core::AnnotationStatusName(annotation.status)));
    formatter.AddField(
        "priority",
        std::string(core::AnnotationPriorityName(annotation.priority)));
    formatter.AddField("note", annotation.note);
    formatter.AddField("created_at", annotation.created_at);
    formatter.AddField("rom_sha1", annotation.rom_sha1);
    if (!annotation.category.empty())
      formatter.AddField("category", annotation.category);
    if (!annotation.link.empty())
      formatter.AddField("link", annotation.link);
    formatter.AddField("units", UnitsFor(annotation.target.kind));
    formatter.AddField("shape_count",
                       static_cast<int>(annotation.shapes.size()));
    formatter.AddRawJsonField("shapes", ShapesJson(annotation));
    core::AnnotationRect bounds;
    if (core::AnnotationBounds(annotation, &bounds)) {
      formatter.AddRawJsonField("bounds", RectJson(bounds));
    }

    if (!annotation.shapes.empty()) {
      if (annotation.target.kind == core::AnnotationTargetKind::kMap) {
        const auto cells = core::CellsUnderAnnotation(annotation);
        formatter.AddField("tile16_cell_count", static_cast<int>(cells.size()));
        formatter.AddRawJsonField("tile16_cells", CellsJson(cells));
      } else if (annotation.target.kind == core::AnnotationTargetKind::kRoom) {
        const auto* footprints = contents.ForRoom(annotation.target.id);
        formatter.AddField("contents_available", footprints != nullptr);
        if (footprints != nullptr) {
          const auto hits =
              core::FootprintsUnderAnnotation(annotation, *footprints);
          AddFootprintArray(formatter, "objects_under", "object", *footprints,
                            hits);
          AddFootprintArray(formatter, "sprites_under", "sprite", *footprints,
                            hits);
        } else {
          formatter.AddField("contents_unavailable_reason", contents.reason());
        }
      }
    }

    formatter.BeginArray("replies");
    for (const auto& reply : annotation.replies) {
      formatter.BeginObject();
      formatter.AddField("author", reply.author);
      formatter.AddField("created_at", reply.created_at);
      formatter.AddField("text", reply.text);
      if (!reply.link.empty())
        formatter.AddField("link", reply.link);
      formatter.EndObject();
    }
    formatter.EndArray();
    formatter.EndObject();
  }
  formatter.EndArray();

  // A ROM the caller named and that did not load is an error, after the
  // annotations themselves were printed.
  return contents.status();
}

// --- annotation-reply -------------------------------------------------------

absl::Status AnnotationReplyCommandHandler::ValidateArgs(
    const resources::ArgumentParser& parser) {
  RETURN_IF_ERROR(parser.RequireArgs({"id", "text"}));
  if (auto status = parser.GetString("status"); status.has_value()) {
    auto parsed = core::ParseAnnotationStatus(*status);
    if (!parsed.ok())
      return parsed.status();
  }
  return absl::OkStatus();
}

absl::Status AnnotationReplyCommandHandler::Execute(
    Rom* /*rom*/, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  ASSIGN_OR_RETURN(const fs::path file, ResolveAnnotationFileArg(parser));
  const std::string id = parser.GetString("id").value_or("");
  formatter.AddField("file", file.string());
  formatter.AddField("id", id);

  std::error_code ec;
  if (!fs::exists(file, ec)) {
    return absl::NotFoundError(
        absl::StrFormat("No annotation file at %s", file.string()));
  }

  std::optional<core::AnnotationStatus> status;
  if (auto status_arg = parser.GetString("status"); status_arg.has_value()) {
    ASSIGN_OR_RETURN(const auto parsed,
                     core::ParseAnnotationStatus(*status_arg));
    status = parsed;
  }

  core::AnnotationReply reply;
  reply.author = parser.GetString("author").value_or("agent");
  reply.created_at = core::AnnotationTimestampNow();
  reply.text = parser.GetString("text").value_or("");
  reply.link = parser.GetString("link").value_or("");

  core::CanvasAnnotationStore store(file);
  RETURN_IF_ERROR(store.Load());
  RETURN_IF_ERROR(
      store.Reply(id, std::move(reply), status, core::AnnotationActor::kAgent));

  const core::CanvasAnnotation* updated = store.Find(id);
  if (updated == nullptr) {
    return absl::InternalError(
        absl::StrFormat("Annotation %s is missing after the reply", id));
  }
  formatter.AddField("target", core::AnnotationTargetToString(updated->target));
  formatter.AddField("status",
                     std::string(core::AnnotationStatusName(updated->status)));
  formatter.AddField("reply_count", static_cast<int>(updated->replies.size()));
  return absl::OkStatus();
}

}  // namespace handlers
}  // namespace cli
}  // namespace yaze
