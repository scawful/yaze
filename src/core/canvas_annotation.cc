#include "core/canvas_annotation.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <fstream>
#include <limits>
#include <sstream>
#include <system_error>
#include <unordered_map>
#include <unordered_set>
#include <utility>

#include "absl/strings/str_format.h"
#include "core/project.h"
#include "core/source_artifact_publisher.h"
#include "util/rom_hash.h"

#if defined(YAZE_WITH_JSON)
#include "nlohmann/json.hpp"
#endif

namespace yaze::core {
namespace fs = std::filesystem;

namespace {

constexpr double kCoordinateLimit = 8192.0;
constexpr double kEpsilon = 1e-9;

struct KindRule {
  AnnotationTargetKind kind;
  std::string_view name;
  int max_id;
};
constexpr KindRule kKindRules[] = {
    {AnnotationTargetKind::kRoom, "room", kAnnotationMaxRoomId},
    {AnnotationTargetKind::kMap, "map", kAnnotationMaxMapId},
    {AnnotationTargetKind::kSheet, "sheet", kAnnotationMaxSheetId},
};

const KindRule& RuleFor(AnnotationTargetKind kind) {
  for (const auto& rule : kKindRules) {
    if (rule.kind == kind)
      return rule;
  }
  return kKindRules[0];
}

struct ShapeRule {
  AnnotationShapeType type;
  std::string_view name;
  size_t min_points;
  size_t max_points;  // 0: no upper bound
};
constexpr ShapeRule kShapeRules[] = {
    {AnnotationShapeType::kRect, "rect", 2, 2},
    {AnnotationShapeType::kPath, "path", 2, 0},
    {AnnotationShapeType::kMarker, "marker", 1, 1},
    {AnnotationShapeType::kEllipse, "ellipse", 2, 2},
    {AnnotationShapeType::kArrow, "arrow", 2, 2},
};

const ShapeRule& RuleFor(AnnotationShapeType type) {
  for (const auto& rule : kShapeRules) {
    if (rule.type == type)
      return rule;
  }
  return kShapeRules[0];
}

absl::Status ValidateTarget(const AnnotationTarget& target) {
  const KindRule& rule = RuleFor(target.kind);
  if (target.id < 0 || target.id > rule.max_id) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "%s id 0x%X is outside 0x00-0x%X", rule.name, target.id, rule.max_id));
  }
  return absl::OkStatus();
}

absl::Status ValidateAnnotation(const CanvasAnnotation& annotation) {
  if (annotation.id.empty())
    return absl::InvalidArgumentError("annotation id is empty");
  if (auto status = ValidateTarget(annotation.target); !status.ok())
    return status;
  for (const auto& shape : annotation.shapes) {
    if (auto status = ValidateAnnotationShape(shape); !status.ok()) {
      return absl::InvalidArgumentError(absl::StrFormat(
          "annotation %s: %s", annotation.id, status.message()));
    }
  }
  return absl::OkStatus();
}

double DistanceToSegment(double px, double py, double ax, double ay, double bx,
                         double by) {
  const double dx = bx - ax;
  const double dy = by - ay;
  const double length_sq = dx * dx + dy * dy;
  double t = 0.0;
  if (length_sq > kEpsilon) {
    t = std::clamp(((px - ax) * dx + (py - ay) * dy) / length_sq, 0.0, 1.0);
  }
  return std::hypot(px - (ax + t * dx), py - (ay + t * dy));
}

// Liang-Barsky: true when any part of segment a-b lies in the closed rect.
bool SegmentTouchesRect(AnnotationPoint a, AnnotationPoint b,
                        const AnnotationRect& rect) {
  double t0 = 0.0;
  double t1 = 1.0;
  const double dx = b.x - a.x;
  const double dy = b.y - a.y;
  const double p[4] = {-dx, dx, -dy, dy};
  const double q[4] = {a.x - rect.x0, rect.x1 - a.x, a.y - rect.y0,
                       rect.y1 - a.y};
  for (int i = 0; i < 4; ++i) {
    if (std::abs(p[i]) < kEpsilon) {
      if (q[i] < 0)
        return false;
      continue;
    }
    const double r = q[i] / p[i];
    if (p[i] < 0) {
      if (r > t1)
        return false;
      t0 = std::max(t0, r);
    } else {
      if (r < t0)
        return false;
      t1 = std::min(t1, r);
    }
  }
  return t0 <= t1;
}

bool PointInPolygon(const std::vector<AnnotationPoint>& polygon, double x,
                    double y) {
  bool inside = false;
  for (size_t i = 0, j = polygon.size() - 1; i < polygon.size(); j = i++) {
    const auto& a = polygon[i];
    const auto& b = polygon[j];
    if ((a.y > y) != (b.y > y) &&
        x < (b.x - a.x) * (y - a.y) / (b.y - a.y) + a.x) {
      inside = !inside;
    }
  }
  return inside;
}

// Half-open, so a point on a shared edge belongs to exactly one cell.
bool PointInRect(AnnotationPoint point, const AnnotationRect& rect) {
  return point.x >= rect.x0 && point.x < rect.x1 && point.y >= rect.y0 &&
         point.y < rect.y1;
}

// Ramer-Douglas-Peucker: keeps the points that carry a stroke's shape.
void SimplifyStroke(const std::vector<AnnotationPoint>& points, size_t first,
                    size_t last, double tolerance, std::vector<bool>* keep) {
  if (last <= first + 1)
    return;
  double worst = 0.0;
  size_t worst_index = first;
  for (size_t i = first + 1; i < last; ++i) {
    const double distance =
        DistanceToSegment(points[i].x, points[i].y, points[first].x,
                          points[first].y, points[last].x, points[last].y);
    if (distance > worst) {
      worst = distance;
      worst_index = i;
    }
  }
  if (worst <= tolerance)
    return;
  (*keep)[worst_index] = true;
  SimplifyStroke(points, first, worst_index, tolerance, keep);
  SimplifyStroke(points, worst_index, last, tolerance, keep);
}

uint32_t Fnv1a(std::string_view text) {
  uint32_t hash = 2166136261u;
  for (unsigned char c : text) {
    hash ^= c;
    hash *= 16777619u;
  }
  return hash;
}

#if defined(YAZE_WITH_JSON)
using json = nlohmann::json;

json NumberToJson(double value) {
  if (value == std::floor(value) && std::abs(value) < 1e9)
    return static_cast<int64_t>(value);
  return value;
}

absl::StatusOr<std::string> RequiredString(const json& object,
                                           const char* key) {
  auto it = object.find(key);
  if (it == object.end() || !it->is_string()) {
    return absl::InvalidArgumentError(
        absl::StrFormat("\"%s\" must be a string", key));
  }
  return it->get<std::string>();
}

absl::StatusOr<std::string> OptionalString(const json& object,
                                           const char* key) {
  auto it = object.find(key);
  if (it == object.end() || it->is_null())
    return std::string();
  if (!it->is_string()) {
    return absl::InvalidArgumentError(
        absl::StrFormat("\"%s\" must be a string", key));
  }
  return it->get<std::string>();
}

json ExtractExtraFields(const json& object,
                        std::initializer_list<std::string_view> known_keys) {
  json extra = json::object();
  for (auto it = object.begin(); it != object.end(); ++it) {
    if (std::find(known_keys.begin(), known_keys.end(), it.key()) ==
        known_keys.end()) {
      extra[it.key()] = it.value();
    }
  }
  return extra;
}

void ApplyExtraFields(const json& extra, json* target) {
  if (!extra.is_object())
    return;
  for (auto it = extra.begin(); it != extra.end(); ++it) {
    (*target)[it.key()] = it.value();
  }
}

json MergeExtraFields(const json& base, const json& disk, const json& ours) {
  json merged = disk.is_object() ? disk : json::object();
  const json base_obj = base.is_object() ? base : json::object();
  const json ours_obj = ours.is_object() ? ours : json::object();
  for (auto it = base_obj.begin(); it != base_obj.end(); ++it) {
    if (!ours_obj.contains(it.key()))
      merged.erase(it.key());
  }
  for (auto it = ours_obj.begin(); it != ours_obj.end(); ++it) {
    auto base_it = base_obj.find(it.key());
    if (base_it == base_obj.end() || *base_it != it.value()) {
      merged[it.key()] = it.value();
    }
  }
  return merged;
}

absl::StatusOr<AnnotationShape> ParseShape(const json& item) {
  if (!item.is_object())
    return absl::InvalidArgumentError("shape must be an object");
  auto type_name = RequiredString(item, "type");
  if (!type_name.ok())
    return type_name.status();
  AnnotationShape shape;
  bool known = false;
  for (const auto& rule : kShapeRules) {
    if (rule.name == *type_name) {
      shape.type = rule.type;
      known = true;
    }
  }
  if (!known) {
    return absl::InvalidArgumentError(
        absl::StrFormat("unknown shape type \"%s\"", *type_name));
  }
  auto points = item.find("points");
  if (points == item.end() || !points->is_array())
    return absl::InvalidArgumentError("shape \"points\" must be an array");
  for (const auto& point : *points) {
    if (!point.is_array() || point.size() != 2 || !point[0].is_number() ||
        !point[1].is_number()) {
      return absl::InvalidArgumentError("shape point must be [x, y]");
    }
    shape.points.push_back({point[0].get<double>(), point[1].get<double>()});
  }
  if (auto status = ValidateAnnotationShape(shape); !status.ok())
    return status;
  return shape;
}

absl::StatusOr<AnnotationReply> ParseReply(const json& item) {
  if (!item.is_object())
    return absl::InvalidArgumentError("reply must be an object");
  AnnotationReply reply;
  auto author = OptionalString(item, "author");
  auto created = OptionalString(item, "created_at");
  auto text = OptionalString(item, "text");
  auto link = OptionalString(item, "link");
  for (const auto* field : {&author, &created, &text, &link}) {
    if (!field->ok())
      return field->status();
  }
  reply.author = *author;
  reply.created_at = *created;
  reply.text = *text;
  reply.link = *link;
  reply.extra =
      ExtractExtraFields(item, {"author", "created_at", "text", "link"});
  return reply;
}

absl::StatusOr<CanvasAnnotation> ParseAnnotation(const json& item) {
  if (!item.is_object())
    return absl::InvalidArgumentError("annotation must be an object");
  CanvasAnnotation annotation;
  auto id = RequiredString(item, "id");
  if (!id.ok())
    return id.status();
  annotation.id = *id;
  auto target_text = RequiredString(item, "target");
  if (!target_text.ok())
    return target_text.status();
  auto target = ParseAnnotationTarget(*target_text);
  if (!target.ok())
    return target.status();
  annotation.target = *target;

  if (auto shapes = item.find("shapes"); shapes != item.end()) {
    if (!shapes->is_array())
      return absl::InvalidArgumentError("\"shapes\" must be an array");
    for (const auto& shape_item : *shapes) {
      auto shape = ParseShape(shape_item);
      if (!shape.ok())
        return shape.status();
      annotation.shapes.push_back(std::move(*shape));
    }
  }
  auto note = OptionalString(item, "note");
  auto priority_text = OptionalString(item, "priority");
  auto status_text = OptionalString(item, "status");
  auto created = OptionalString(item, "created_at");
  auto rom_sha1 = OptionalString(item, "rom_sha1");
  auto category = OptionalString(item, "category");
  auto link = OptionalString(item, "link");
  for (const auto* field : {&note, &priority_text, &status_text, &created,
                            &rom_sha1, &category, &link}) {
    if (!field->ok())
      return field->status();
  }
  annotation.note = *note;
  annotation.created_at = *created;
  annotation.rom_sha1 = *rom_sha1;
  annotation.category = *category;
  annotation.link = *link;
  if (!priority_text->empty()) {
    auto priority = ParseAnnotationPriority(*priority_text);
    if (!priority.ok())
      return priority.status();
    annotation.priority = *priority;
  }
  if (!status_text->empty()) {
    auto status = ParseAnnotationStatus(*status_text);
    if (!status.ok())
      return status.status();
    annotation.status = *status;
  }
  if (auto replies = item.find("replies"); replies != item.end()) {
    if (!replies->is_array())
      return absl::InvalidArgumentError("\"replies\" must be an array");
    for (const auto& reply_item : *replies) {
      auto reply = ParseReply(reply_item);
      if (!reply.ok())
        return reply.status();
      annotation.replies.push_back(std::move(*reply));
    }
  }
  annotation.extra = ExtractExtraFields(
      item, {"id", "target", "status", "priority", "note", "created_at",
             "rom_sha1", "category", "link", "shapes", "replies"});
  if (auto status = ValidateAnnotation(annotation); !status.ok())
    return status;
  return annotation;
}

json ShapeToJson(const AnnotationShape& shape) {
  json points = json::array();
  for (const auto& point : shape.points)
    points.push_back(
        json::array({NumberToJson(point.x), NumberToJson(point.y)}));
  return json{{"type", std::string(AnnotationShapeTypeName(shape.type))},
              {"points", std::move(points)}};
}

json AnnotationToJson(const CanvasAnnotation& annotation) {
  json item = json::object();
  ApplyExtraFields(annotation.extra, &item);
  item["id"] = annotation.id;
  item["target"] = AnnotationTargetToString(annotation.target);
  item["status"] = std::string(AnnotationStatusName(annotation.status));
  item["priority"] = std::string(AnnotationPriorityName(annotation.priority));
  item["note"] = annotation.note;
  item["created_at"] = annotation.created_at;
  item["rom_sha1"] = annotation.rom_sha1;
  if (!annotation.category.empty())
    item["category"] = annotation.category;
  else
    item.erase("category");
  if (!annotation.link.empty())
    item["link"] = annotation.link;
  else
    item.erase("link");
  json shapes = json::array();
  for (const auto& shape : annotation.shapes)
    shapes.push_back(ShapeToJson(shape));
  item["shapes"] = std::move(shapes);
  json replies = json::array();
  for (const auto& reply : annotation.replies) {
    json entry = json::object();
    ApplyExtraFields(reply.extra, &entry);
    entry["author"] = reply.author;
    entry["created_at"] = reply.created_at;
    entry["text"] = reply.text;
    if (!reply.link.empty())
      entry["link"] = reply.link;
    else
      entry.erase("link");
    replies.push_back(std::move(entry));
  }
  item["replies"] = std::move(replies);
  return item;
}
#endif  // YAZE_WITH_JSON

std::vector<AnnotationReply> MergeReplies(
    const std::vector<AnnotationReply>& disk,
    const std::vector<AnnotationReply>& ours) {
  std::vector<AnnotationReply> merged = disk;
  auto same_identity = [](const AnnotationReply& a, const AnnotationReply& b) {
    return a.author == b.author && a.created_at == b.created_at &&
           a.text == b.text && a.link == b.link;
  };
  for (const auto& reply : ours) {
    if (std::none_of(merged.begin(), merged.end(),
                     [&](const AnnotationReply& existing) {
                       return same_identity(existing, reply);
                     })) {
      merged.push_back(reply);
    }
  }
  return merged;
}

CanvasAnnotation MergeSingleAnnotation(const CanvasAnnotation* base,
                                       const CanvasAnnotation& disk,
                                       const CanvasAnnotation& ours) {
  if (base == nullptr) {
    CanvasAnnotation merged = disk;
    merged.replies = MergeReplies(disk.replies, ours.replies);
    if (!ours.note.empty())
      merged.note = ours.note;
    if (!ours.shapes.empty())
      merged.shapes = ours.shapes;
    if (!ours.category.empty())
      merged.category = ours.category;
    if (!ours.link.empty())
      merged.link = ours.link;
    if (!ours.rom_sha1.empty())
      merged.rom_sha1 = ours.rom_sha1;
    if (ours.priority != AnnotationPriority::kNote)
      merged.priority = ours.priority;
    if (ours.status != AnnotationStatus::kOpen)
      merged.status = ours.status;
#if defined(YAZE_WITH_JSON)
    merged.extra = MergeExtraFields(json::object(), disk.extra, ours.extra);
#endif
    return merged;
  }
  if (ours == *base)
    return disk;
  if (disk == *base)
    return ours;

  CanvasAnnotation merged = disk;
  if (ours.target != base->target)
    merged.target = ours.target;
  if (ours.shapes != base->shapes)
    merged.shapes = ours.shapes;
  if (ours.note != base->note)
    merged.note = ours.note;
  if (ours.priority != base->priority)
    merged.priority = ours.priority;
  if (ours.status != base->status)
    merged.status = ours.status;
  if (ours.created_at != base->created_at)
    merged.created_at = ours.created_at;
  if (ours.rom_sha1 != base->rom_sha1)
    merged.rom_sha1 = ours.rom_sha1;
  if (ours.category != base->category)
    merged.category = ours.category;
  if (ours.link != base->link)
    merged.link = ours.link;
  merged.replies = MergeReplies(disk.replies, ours.replies);
#if defined(YAZE_WITH_JSON)
  merged.extra = MergeExtraFields(base->extra, disk.extra, ours.extra);
#endif
  return merged;
}

CanvasAnnotationDocument MergeCanvasAnnotationDocuments(
    const CanvasAnnotationDocument& baseline,
    const CanvasAnnotationDocument& disk,
    const CanvasAnnotationDocument& ours) {
  std::unordered_map<std::string, const CanvasAnnotation*> base_map;
  for (const auto& ann : baseline.annotations)
    base_map[ann.id] = &ann;
  std::unordered_map<std::string, const CanvasAnnotation*> disk_map;
  for (const auto& ann : disk.annotations)
    disk_map[ann.id] = &ann;
  std::unordered_map<std::string, const CanvasAnnotation*> ours_map;
  for (const auto& ann : ours.annotations)
    ours_map[ann.id] = &ann;

  CanvasAnnotationDocument merged;
  std::unordered_set<std::string> emitted;

  for (const auto& disk_ann : disk.annotations) {
    emitted.insert(disk_ann.id);
    const CanvasAnnotation* base =
        base_map.count(disk_ann.id) ? base_map[disk_ann.id] : nullptr;
    auto ours_it = ours_map.find(disk_ann.id);
    if (ours_it == ours_map.end()) {
      // Deleted locally: keep deletion unless concurrently edited on disk.
      if (base != nullptr && disk_ann == *base)
        continue;
      merged.annotations.push_back(disk_ann);
    } else {
      merged.annotations.push_back(
          MergeSingleAnnotation(base, disk_ann, *ours_it->second));
    }
  }

  for (const auto& ours_ann : ours.annotations) {
    if (emitted.count(ours_ann.id) != 0)
      continue;
    const CanvasAnnotation* base =
        base_map.count(ours_ann.id) ? base_map[ours_ann.id] : nullptr;
    // Deleted on disk: keep deletion unless concurrently edited locally.
    if (base != nullptr && ours_ann == *base)
      continue;
    merged.annotations.push_back(ours_ann);
  }

  std::unordered_set<std::string> seen_legacy;
  for (const auto& id : disk.imported_legacy_ids) {
    if (seen_legacy.insert(id).second)
      merged.imported_legacy_ids.push_back(id);
  }
  for (const auto& id : ours.imported_legacy_ids) {
    if (seen_legacy.insert(id).second)
      merged.imported_legacy_ids.push_back(id);
  }
#if defined(YAZE_WITH_JSON)
  merged.extra = MergeExtraFields(baseline.extra, disk.extra, ours.extra);
#endif
  return merged;
}

absl::StatusOr<std::pair<CanvasAnnotationDocument, std::string>>
LoadDocumentAndSha256(const fs::path& path) {
  std::error_code ec;
  if (!fs::exists(path, ec)) {
    if (ec) {
      return absl::UnavailableError(
          absl::StrFormat("Cannot check %s: %s", path.string(), ec.message()));
    }
    return std::make_pair(CanvasAnnotationDocument{}, std::string());
  }
  std::ifstream stream(path, std::ios::binary);
  if (!stream) {
    return absl::UnavailableError(
        absl::StrFormat("Cannot read %s", path.string()));
  }
  std::ostringstream buffer;
  buffer << stream.rdbuf();
  const std::string raw = buffer.str();
  auto document = ParseCanvasAnnotationDocument(raw);
  if (!document.ok()) {
    return absl::InvalidArgumentError(
        absl::StrFormat("%s: %s", path.string(), document.status().message()));
  }
  return std::make_pair(std::move(*document), ComputeSourceArtifactSha256(raw));
}

}  // namespace

// --- Names ------------------------------------------------------------------

std::string_view AnnotationTargetKindName(AnnotationTargetKind kind) {
  return RuleFor(kind).name;
}

std::string_view AnnotationShapeTypeName(AnnotationShapeType type) {
  return RuleFor(type).name;
}

std::string_view AnnotationPriorityName(AnnotationPriority priority) {
  switch (priority) {
    case AnnotationPriority::kBug:
      return "bug";
    case AnnotationPriority::kBlocker:
      return "blocker";
    case AnnotationPriority::kNote:
      break;
  }
  return "note";
}

std::string_view AnnotationStatusName(AnnotationStatus status) {
  switch (status) {
    case AnnotationStatus::kAddressed:
      return "addressed";
    case AnnotationStatus::kClosed:
      return "closed";
    case AnnotationStatus::kOpen:
      break;
  }
  return "open";
}

absl::StatusOr<AnnotationStatus> ParseAnnotationStatus(std::string_view text) {
  for (auto status : {AnnotationStatus::kOpen, AnnotationStatus::kAddressed,
                      AnnotationStatus::kClosed}) {
    if (AnnotationStatusName(status) == text)
      return status;
  }
  return absl::InvalidArgumentError(absl::StrFormat(
      "unknown status \"%s\" (use open, addressed or closed)", text));
}

absl::StatusOr<AnnotationPriority> ParseAnnotationPriority(
    std::string_view text) {
  for (auto priority : {AnnotationPriority::kNote, AnnotationPriority::kBug,
                        AnnotationPriority::kBlocker}) {
    if (AnnotationPriorityName(priority) == text)
      return priority;
  }
  return absl::InvalidArgumentError(absl::StrFormat(
      "unknown priority \"%s\" (use note, bug or blocker)", text));
}

std::string AnnotationTargetToString(const AnnotationTarget& target) {
  return absl::StrFormat("%s:0x%02X", RuleFor(target.kind).name, target.id);
}

absl::StatusOr<AnnotationTarget> ParseAnnotationTarget(std::string_view text) {
  const size_t colon = text.find(':');
  if (colon == std::string_view::npos || colon + 1 >= text.size()) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "target \"%s\" must look like room:0x25, map:0x1E or sheet:0x73",
        text));
  }
  const std::string_view kind_name = text.substr(0, colon);
  const std::string id_text(text.substr(colon + 1));
  AnnotationTarget target;
  bool known = false;
  for (const auto& rule : kKindRules) {
    if (rule.name == kind_name) {
      target.kind = rule.kind;
      known = true;
    }
  }
  if (!known) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "unknown target kind \"%s\" (use room, map or sheet)", kind_name));
  }
  const bool hex = id_text.size() > 2 && id_text[0] == '0' &&
                   (id_text[1] == 'x' || id_text[1] == 'X');
  const std::string digits = hex ? id_text.substr(2) : id_text;
  if (digits.empty() || digits.size() > 8 ||
      !std::all_of(digits.begin(), digits.end(), [hex](unsigned char c) {
        return hex ? std::isxdigit(c) != 0 : std::isdigit(c) != 0;
      })) {
    return absl::InvalidArgumentError(
        absl::StrFormat("target id \"%s\" is not a number", id_text));
  }
  target.id = static_cast<int>(std::stoul(digits, nullptr, hex ? 16 : 10));
  if (auto status = ValidateTarget(target); !status.ok())
    return status;
  return target;
}

// --- JSON -------------------------------------------------------------------

absl::StatusOr<CanvasAnnotationDocument> ParseCanvasAnnotationDocument(
    std::string_view json_text) {
#if defined(YAZE_WITH_JSON)
  const json root = json::parse(json_text, nullptr, /*allow_exceptions=*/false);
  if (root.is_discarded() || !root.is_object())
    return absl::InvalidArgumentError("annotations file is not a JSON object");
  auto format = RequiredString(root, "format");
  if (!format.ok())
    return format.status();
  if (*format != kCanvasAnnotationFormat) {
    return absl::InvalidArgumentError(
        absl::StrFormat("unknown annotations format \"%s\"", *format));
  }
  auto version = root.find("version");
  if (version == root.end() || !version->is_number_integer() ||
      version->get<int>() != kCanvasAnnotationVersion) {
    return absl::InvalidArgumentError(
        absl::StrFormat("unsupported annotations version (this build reads %d)",
                        kCanvasAnnotationVersion));
  }
  CanvasAnnotationDocument document;
  if (auto list = root.find("annotations"); list != root.end()) {
    if (!list->is_array())
      return absl::InvalidArgumentError("\"annotations\" must be an array");
    for (const auto& item : *list) {
      auto annotation = ParseAnnotation(item);
      if (!annotation.ok())
        return annotation.status();
      for (const auto& existing : document.annotations) {
        if (existing.id == annotation->id) {
          return absl::InvalidArgumentError(
              absl::StrFormat("duplicate annotation id \"%s\"", existing.id));
        }
      }
      document.annotations.push_back(std::move(*annotation));
    }
  }
  if (auto imported = root.find("imported_legacy_ids");
      imported != root.end()) {
    if (!imported->is_array())
      return absl::InvalidArgumentError(
          "\"imported_legacy_ids\" must be an array");
    for (const auto& item : *imported) {
      if (!item.is_string())
        return absl::InvalidArgumentError(
            "\"imported_legacy_ids\" entries must be strings");
      document.imported_legacy_ids.push_back(item.get<std::string>());
    }
  }
  document.extra = ExtractExtraFields(
      root,
      {"format", "version", "units", "annotations", "imported_legacy_ids"});
  return document;
#else
  (void)json_text;
  return absl::UnimplementedError("Canvas annotations need JSON support");
#endif
}

#if defined(YAZE_WITH_JSON)
absl::StatusOr<AnnotationShape> ParseAnnotationShapeJson(
    const nlohmann::json& item) {
  return ParseShape(item);
}

absl::StatusOr<AnnotationReply> ParseAnnotationReplyJson(
    const nlohmann::json& item) {
  return ParseReply(item);
}

absl::StatusOr<CanvasAnnotation> ParseCanvasAnnotationJson(
    const nlohmann::json& item) {
  return ParseAnnotation(item);
}

nlohmann::json CanvasAnnotationToJson(const CanvasAnnotation& annotation) {
  return AnnotationToJson(annotation);
}

nlohmann::json CanvasAnnotationDocumentToJson(
    const CanvasAnnotationDocument& document) {
  json root = json::object();
  ApplyExtraFields(document.extra, &root);
  root["format"] = std::string(kCanvasAnnotationFormat);
  root["version"] = kCanvasAnnotationVersion;
  root["units"] = {
      {"room", "8px tiles"}, {"map", "map pixels"}, {"sheet", "sheet pixels"}};
  json list = json::array();
  for (const auto& annotation : document.annotations)
    list.push_back(AnnotationToJson(annotation));
  root["annotations"] = std::move(list);
  if (!document.imported_legacy_ids.empty())
    root["imported_legacy_ids"] = document.imported_legacy_ids;
  else
    root.erase("imported_legacy_ids");
  return root;
}
#endif

std::string SerializeCanvasAnnotationDocument(
    const CanvasAnnotationDocument& document) {
#if defined(YAZE_WITH_JSON)
  return CanvasAnnotationDocumentToJson(document).dump(
             2, ' ', false, json::error_handler_t::replace) +
         "\n";
#else
  (void)document;
  return std::string();
#endif
}

absl::StatusOr<int> ImportLegacyRoomAnnotations(
    std::string_view legacy_json, CanvasAnnotationDocument* document) {
#if defined(YAZE_WITH_JSON)
  const json root =
      json::parse(legacy_json, nullptr, /*allow_exceptions=*/false);
  if (root.is_discarded() || !root.is_object())
    return absl::InvalidArgumentError("legacy room notes are not JSON");
  auto list = root.find("annotations");
  if (list == root.end())
    return 0;
  if (!list->is_array())
    return absl::InvalidArgumentError("legacy \"annotations\" is not a list");

  int added = 0;
  std::vector<std::string> seen_this_pass;
  for (const auto& item : *list) {
    if (!item.is_object())
      continue;
    const auto text_of = [&item](const char* key) {
      auto it = item.find(key);
      return it != item.end() && it->is_string() ? it->get<std::string>()
                                                 : std::string();
    };
    const auto int_of = [&item](const char* key, int fallback) {
      auto it = item.find(key);
      return it != item.end() && it->is_number_integer() ? it->get<int>()
                                                         : fallback;
    };
    CanvasAnnotation annotation;
    annotation.target.kind = AnnotationTargetKind::kRoom;
    annotation.target.id = int_of("room_id", -1);
    annotation.note = text_of("text");
    annotation.category = text_of("category");
    annotation.created_at = text_of("created_at");
    const int priority = int_of("priority", 0);
    annotation.priority = priority >= 2   ? AnnotationPriority::kBlocker
                          : priority == 1 ? AnnotationPriority::kBug
                                          : AnnotationPriority::kNote;
    if (!ValidateTarget(annotation.target).ok())
      continue;

    const std::string base = absl::StrFormat(
        "legacy-%08x",
        Fnv1a(absl::StrFormat("%d|%d|%s|%s|%s", annotation.target.id, priority,
                              annotation.note, annotation.category,
                              annotation.created_at)));
    // Identical legacy entries stay distinct: the second is "<base>-2".
    const auto repeats =
        std::count(seen_this_pass.begin(), seen_this_pass.end(), base);
    seen_this_pass.push_back(base);
    annotation.id =
        repeats == 0 ? base : absl::StrFormat("%s-%d", base, repeats + 1);

    auto& imported = document->imported_legacy_ids;
    if (std::find(imported.begin(), imported.end(), annotation.id) !=
        imported.end()) {
      continue;
    }
    imported.push_back(annotation.id);
    document->annotations.push_back(std::move(annotation));
    ++added;
  }
  return added;
#else
  (void)legacy_json;
  (void)document;
  return absl::UnimplementedError("Canvas annotations need JSON support");
#endif
}

// --- Files ------------------------------------------------------------------

fs::path ResolveCanvasAnnotationPath(const project::YazeProject& project) {
  if (project.filepath.empty())
    return {};
  return fs::path(project.filepath).parent_path() /
         std::string(kCanvasAnnotationFileName);
}

fs::path ResolveLegacyRoomAnnotationPath(const project::YazeProject& project) {
  if (project.code_folder.empty())
    return {};
  return fs::path(project.GetAbsolutePath(project.code_folder)) / "Docs" /
         "Dev" / "Planning" / "annotations.json";
}

std::string ComputeProjectRomSha1(const project::YazeProject& project) {
  if (project.rom_filename.empty())
    return {};
  return util::ComputeFileSha1Hex(
      project.GetAbsolutePath(project.rom_filename));
}

absl::StatusOr<CanvasAnnotationDocument> LoadCanvasAnnotationFile(
    const fs::path& path) {
  std::error_code ec;
  absl::StatusOr<CanvasAnnotationDocument> LoadCanvasAnnotationFile(
      const fs::path& path) {
    auto loaded = LoadDocumentAndSha256(path);
    if (!loaded.ok())
      return loaded.status();
    return std::move(loaded->first);
  }

  absl::Status SaveCanvasAnnotationFile(
      const fs::path& path, const CanvasAnnotationDocument& document) {
#if defined(YAZE_WITH_JSON)
    if (path.empty()) {
      return absl::InvalidArgumentError("Annotations path is empty");
    }
    const fs::path abs_path = fs::absolute(path);
    std::error_code ec;
    if (!abs_path.parent_path().empty()) {
      fs::create_directories(abs_path.parent_path(), ec);
      if (ec) {
        return absl::UnavailableError(
            absl::StrFormat("Cannot create %s: %s",
                            abs_path.parent_path().string(), ec.message()));
      }
    }
    auto lock = AcquireSourceArtifactPublicationLock(
        {abs_path}, {"canvas annotations", "annotations file"});
    if (!lock.ok()) {
      return lock.status();
    }
    return project::WriteProjectFileAtomically(
        abs_path.string(), SerializeCanvasAnnotationDocument(document),
        /*replace_existing=*/true);
#else
    (void)path;
    (void)document;
    return absl::UnimplementedError("Canvas annotations need JSON support");
#endif
  }

  std::string AnnotationTimestampNow() {
    const std::time_t now = std::time(nullptr);
    std::tm utc{};
#if defined(_WIN32)
    gmtime_s(&utc, &now);
#else
    gmtime_r(&now, &utc);
#endif
    char text[32];
    std::strftime(text, sizeof(text), "%Y-%m-%dT%H:%M:%SZ", &utc);
    return text;
  }

  std::string NewAnnotationId(const CanvasAnnotationDocument& document) {
    std::string stamp = AnnotationTimestampNow();  // 2026-11-22T21:04:05Z
    std::erase_if(stamp, [](char c) { return c == '-' || c == ':'; });
    for (int n = 1;; ++n) {
      std::string id = absl::StrFormat("ann-%s-%d", stamp, n);
      const bool taken =
          std::any_of(document.annotations.begin(), document.annotations.end(),
                      [&id](const CanvasAnnotation& a) { return a.id == id; });
      if (!taken)
        return id;
    }
  }

  // --- Geometry ---------------------------------------------------------------

  absl::Status ValidateAnnotationShape(const AnnotationShape& shape) {
    const ShapeRule& rule = RuleFor(shape.type);
    const size_t count = shape.points.size();
    if (count < rule.min_points ||
        (rule.max_points != 0 && count > rule.max_points)) {
      return absl::InvalidArgumentError(absl::StrFormat(
          "%s shape has %d points (needs %s%d)", rule.name, count,
          rule.max_points == 0 ? "at least " : "", rule.min_points));
    }
    for (const auto& point : shape.points) {
      if (!std::isfinite(point.x) || !std::isfinite(point.y) ||
          std::abs(point.x) > kCoordinateLimit ||
          std::abs(point.y) > kCoordinateLimit) {
        return absl::InvalidArgumentError(
            absl::StrFormat("%s shape has a point out of range", rule.name));
      }
    }
    return absl::OkStatus();
  }

  AnnotationRect AnnotationShapeBounds(const AnnotationShape& shape) {
    if (shape.points.empty())
      return {};
    AnnotationRect rect{shape.points[0].x, shape.points[0].y, shape.points[0].x,
                        shape.points[0].y};
    for (const auto& point : shape.points) {
      rect.x0 = std::min(rect.x0, point.x);
      rect.y0 = std::min(rect.y0, point.y);
      rect.x1 = std::max(rect.x1, point.x);
      rect.y1 = std::max(rect.y1, point.y);
    }
    return rect;
  }

  bool AnnotationBounds(const CanvasAnnotation& annotation,
                        AnnotationRect* out) {
    bool any = false;
    for (const auto& shape : annotation.shapes) {
      if (shape.points.empty())
        continue;
      const AnnotationRect rect = AnnotationShapeBounds(shape);
      if (!any) {
        *out = rect;
        any = true;
        continue;
      }
      out->x0 = std::min(out->x0, rect.x0);
      out->y0 = std::min(out->y0, rect.y0);
      out->x1 = std::max(out->x1, rect.x1);
      out->y1 = std::max(out->y1, rect.y1);
    }
    return any;
  }

  bool AnnotationPathIsClosed(const AnnotationShape& shape) {
    if (shape.type != AnnotationShapeType::kPath || shape.points.size() < 4)
      return false;
    const AnnotationRect bounds = AnnotationShapeBounds(shape);
    const double width = bounds.x1 - bounds.x0;
    const double height = bounds.y1 - bounds.y0;
    if (width <= kEpsilon || height <= kEpsilon)
      return false;
    const auto& first = shape.points.front();
    const auto& last = shape.points.back();
    const double gap = std::hypot(last.x - first.x, last.y - first.y);
    return gap <= 0.25 * std::max(width, height);
  }

  bool AnnotationShapeHitTest(const AnnotationShape& shape, double x, double y,
                              double tolerance, bool filled) {
    if (shape.points.empty())
      return false;
    const AnnotationRect b = AnnotationShapeBounds(shape);
    switch (shape.type) {
      case AnnotationShapeType::kMarker:
        return std::hypot(x - shape.points[0].x, y - shape.points[0].y) <=
               tolerance;
      case AnnotationShapeType::kRect: {
        if (filled && x >= b.x0 && x <= b.x1 && y >= b.y0 && y <= b.y1)
          return true;
        return DistanceToSegment(x, y, b.x0, b.y0, b.x1, b.y0) <= tolerance ||
               DistanceToSegment(x, y, b.x1, b.y0, b.x1, b.y1) <= tolerance ||
               DistanceToSegment(x, y, b.x1, b.y1, b.x0, b.y1) <= tolerance ||
               DistanceToSegment(x, y, b.x0, b.y1, b.x0, b.y0) <= tolerance;
      }
      case AnnotationShapeType::kEllipse: {
        const double rx = (b.x1 - b.x0) / 2.0;
        const double ry = (b.y1 - b.y0) / 2.0;
        const double cx = b.x0 + rx;
        const double cy = b.y0 + ry;
        if (rx <= kEpsilon || ry <= kEpsilon)
          return DistanceToSegment(x, y, b.x0, b.y0, b.x1, b.y1) <= tolerance;
        const double norm = std::hypot((x - cx) / rx, (y - cy) / ry);
        if (filled && norm <= 1.0)
          return true;
        if (norm <= kEpsilon)
          return std::min(rx, ry) <= tolerance;
        // Distance along the ray from the centre to the outline.
        const double radius = std::hypot(x - cx, y - cy);
        return std::abs(radius - radius / norm) <= tolerance;
      }
      case AnnotationShapeType::kPath:
      case AnnotationShapeType::kArrow:
        for (size_t i = 1; i < shape.points.size(); ++i) {
          if (DistanceToSegment(x, y, shape.points[i - 1].x,
                                shape.points[i - 1].y, shape.points[i].x,
                                shape.points[i].y) <= tolerance) {
            return true;
          }
        }
        return false;
    }
    return false;
  }

  bool AnnotationShapeIntersectsRect(const AnnotationShape& shape,
                                     const AnnotationRect& rect) {
    if (shape.points.empty())
      return false;
    const AnnotationRect b = AnnotationShapeBounds(shape);
    switch (shape.type) {
      case AnnotationShapeType::kMarker:
        return PointInRect(shape.points[0], rect);
      case AnnotationShapeType::kArrow:
        return PointInRect(shape.points.back(), rect);
      case AnnotationShapeType::kRect:
        // A zero-size drag still marks the cell it sits in.
        if (b.x1 - b.x0 <= kEpsilon || b.y1 - b.y0 <= kEpsilon)
          return SegmentTouchesRect({b.x0, b.y0}, {b.x1, b.y1}, rect);
        return b.x0 < rect.x1 && rect.x0 < b.x1 && b.y0 < rect.y1 &&
               rect.y0 < b.y1;
      case AnnotationShapeType::kEllipse: {
        const double rx = (b.x1 - b.x0) / 2.0;
        const double ry = (b.y1 - b.y0) / 2.0;
        if (rx <= kEpsilon || ry <= kEpsilon)
          return SegmentTouchesRect({b.x0, b.y0}, {b.x1, b.y1}, rect);
        const double cx = b.x0 + rx;
        const double cy = b.y0 + ry;
        // Closest point of the rectangle to the ellipse centre.
        const double nx = std::clamp(cx, rect.x0, rect.x1);
        const double ny = std::clamp(cy, rect.y0, rect.y1);
        return std::hypot((nx - cx) / rx, (ny - cy) / ry) < 1.0;
      }
      case AnnotationShapeType::kPath: {
        for (size_t i = 1; i < shape.points.size(); ++i) {
          if (SegmentTouchesRect(shape.points[i - 1], shape.points[i], rect))
            return true;
        }
        if (!AnnotationPathIsClosed(shape))
          return false;
        if (SegmentTouchesRect(shape.points.back(), shape.points.front(), rect))
          return true;
        // No edge crosses the rectangle, so it is wholly inside or outside.
        return PointInPolygon(shape.points, (rect.x0 + rect.x1) / 2.0,
                              (rect.y0 + rect.y1) / 2.0);
      }
    }
    return false;
  }

  void TranslateAnnotation(CanvasAnnotation * annotation, double dx,
                           double dy) {
    for (auto& shape : annotation->shapes) {
      for (auto& point : shape.points) {
        point.x += dx;
        point.y += dy;
      }
    }
  }

  void NormalizeAnnotationShape(AnnotationTargetKind kind,
                                AnnotationShape * shape) {
    // Rooms keep pixel precision inside 8px tiles; maps and sheets are pixels.
    const double steps = kind == AnnotationTargetKind::kRoom
                             ? static_cast<double>(kAnnotationRoomTilePixels)
                             : 1.0;
    for (auto& point : shape->points) {
      point.x = std::round(point.x * steps) / steps;
      point.y = std::round(point.y * steps) / steps;
    }
    if (shape->type != AnnotationShapeType::kPath)
      return;
    std::vector<AnnotationPoint> unique;
    for (const auto& point : shape->points) {
      if (unique.empty() || !(unique.back() == point))
        unique.push_back(point);
    }
    if (unique.size() > 2) {
      std::vector<bool> keep(unique.size(), false);
      keep.front() = keep.back() = true;
      SimplifyStroke(unique, 0, unique.size() - 1, 0.75 / steps, &keep);
      std::vector<AnnotationPoint> simplified;
      for (size_t i = 0; i < unique.size(); ++i) {
        if (keep[i])
          simplified.push_back(unique[i]);
      }
      unique = std::move(simplified);
    }
    // A click without a drag still needs two points to be a valid stroke.
    if (unique.size() == 1)
      unique.push_back(unique.front());
    shape->points = std::move(unique);
  }

  std::vector<std::vector<AnnotationPoint>> AnnotationShapeOutline(
      const AnnotationShape& shape, double mark_size) {
    std::vector<std::vector<AnnotationPoint>> lines;
    if (shape.points.empty())
      return lines;
    const AnnotationRect b = AnnotationShapeBounds(shape);
    switch (shape.type) {
      case AnnotationShapeType::kRect:
        lines.push_back({{b.x0, b.y0},
                         {b.x1, b.y0},
                         {b.x1, b.y1},
                         {b.x0, b.y1},
                         {b.x0, b.y0}});
        break;
      case AnnotationShapeType::kEllipse: {
        constexpr int kSegments = 48;
        const double rx = (b.x1 - b.x0) / 2.0;
        const double ry = (b.y1 - b.y0) / 2.0;
        std::vector<AnnotationPoint> ring;
        ring.reserve(kSegments + 1);
        for (int i = 0; i <= kSegments; ++i) {
          const double angle =
              2.0 * 3.14159265358979323846 * (i % kSegments) / kSegments;
          ring.push_back({b.x0 + rx + rx * std::cos(angle),
                          b.y0 + ry + ry * std::sin(angle)});
        }
        lines.push_back(std::move(ring));
        break;
      }
      case AnnotationShapeType::kPath:
        lines.push_back(shape.points);
        break;
      case AnnotationShapeType::kArrow: {
        const AnnotationPoint tail = shape.points.front();
        const AnnotationPoint head = shape.points.back();
        lines.push_back({tail, head});
        const double length = std::hypot(head.x - tail.x, head.y - tail.y);
        if (length > kEpsilon) {
          const double ux = (head.x - tail.x) / length;
          const double uy = (head.y - tail.y) / length;
          const double size = std::min(mark_size, length);
          // Two barbs, 30 degrees either side of the shaft.
          const double c = 0.8660254037844386, s = 0.5;
          lines.push_back({{head.x - size * (ux * c - uy * s),
                            head.y - size * (uy * c + ux * s)},
                           head,
                           {head.x - size * (ux * c + uy * s),
                            head.y - size * (uy * c - ux * s)}});
        }
        break;
      }
      case AnnotationShapeType::kMarker: {
        const AnnotationPoint p = shape.points.front();
        lines.push_back({{p.x, p.y - mark_size},
                         {p.x + mark_size, p.y},
                         {p.x, p.y + mark_size},
                         {p.x - mark_size, p.y},
                         {p.x, p.y - mark_size}});
        lines.push_back({{p.x - mark_size, p.y}, {p.x + mark_size, p.y}});
        lines.push_back({{p.x, p.y - mark_size}, {p.x, p.y + mark_size}});
        break;
      }
    }
    return lines;
  }

  // --- What lies under a shape ------------------------------------------------

  std::vector<size_t> FootprintsUnderAnnotation(
      const CanvasAnnotation& annotation,
      const std::vector<AnnotationFootprint>& footprints) {
    std::vector<size_t> hits;
    for (size_t i = 0; i < footprints.size(); ++i) {
      for (const auto& shape : annotation.shapes) {
        if (AnnotationShapeIntersectsRect(shape, footprints[i].rect)) {
          hits.push_back(i);
          break;
        }
      }
    }
    return hits;
  }

  std::vector<AnnotationCell> CellsUnderAnnotation(
      const CanvasAnnotation& annotation, int cell_size, size_t max_cells) {
    std::vector<AnnotationCell> cells;
    AnnotationRect bounds;
    if (cell_size <= 0 || !AnnotationBounds(annotation, &bounds))
      return cells;

    const bool is_map = annotation.target.kind == AnnotationTargetKind::kMap;
    const int cells_per_map = kAnnotationMapPixels / cell_size;
    const int world = annotation.target.id / 0x40;
    const int map_col = annotation.target.id % 8;
    const int map_row = (annotation.target.id % 0x40) / 8;

    const auto first_cell = [cell_size](double v) {
      return static_cast<int>(std::floor(v / cell_size));
    };
    // A shape ending exactly on a cell edge does not reach into the next cell.
    const auto last_cell = [cell_size, &first_cell](double lo, double hi) {
      const int last = static_cast<int>(std::ceil(hi / cell_size)) - 1;
      return std::max(last, first_cell(lo));
    };
    const int cx0 = first_cell(bounds.x0);
    const int cy0 = first_cell(bounds.y0);
    const int cx1 = last_cell(bounds.x0, bounds.x1);
    const int cy1 = last_cell(bounds.y0, bounds.y1);

    for (int cy = cy0; cy <= cy1; ++cy) {
      for (int cx = cx0; cx <= cx1; ++cx) {
        const AnnotationRect rect{static_cast<double>(cx) * cell_size,
                                  static_cast<double>(cy) * cell_size,
                                  static_cast<double>(cx + 1) * cell_size,
                                  static_cast<double>(cy + 1) * cell_size};
        const bool touched =
            std::any_of(annotation.shapes.begin(), annotation.shapes.end(),
                        [&rect](const AnnotationShape& shape) {
                          return AnnotationShapeIntersectsRect(shape, rect);
                        });
        if (!touched)
          continue;
        AnnotationCell cell;
        if (is_map) {
          // Position in the 8x8-map world, so a shape can cross map seams.
          const int gx = map_col * cells_per_map + cx;
          const int gy = map_row * cells_per_map + cy;
          if (gx < 0 || gy < 0 || gx >= 8 * cells_per_map ||
              gy >= 8 * cells_per_map) {
            continue;
          }
          cell.map_id =
              world * 0x40 + (gy / cells_per_map) * 8 + gx / cells_per_map;
          if (cell.map_id > kAnnotationMaxMapId)
            continue;
          cell.x = gx % cells_per_map;
          cell.y = gy % cells_per_map;
        } else {
          if (cx < 0 || cy < 0)
            continue;
          if (annotation.target.kind == AnnotationTargetKind::kRoom &&
              (cx >= kAnnotationRoomTiles / cell_size ||
               cy >= kAnnotationRoomTiles / cell_size)) {
            continue;
          }
          cell.x = cx;
          cell.y = cy;
        }
        cells.push_back(cell);
      }
    }
    std::sort(cells.begin(), cells.end(),
              [](const AnnotationCell& a, const AnnotationCell& b) {
                if (a.map_id != b.map_id)
                  return a.map_id < b.map_id;
                if (a.y != b.y)
                  return a.y < b.y;
                return a.x < b.x;
              });
    if (cells.size() > max_cells)
      cells.resize(max_cells);
    return cells;
  }

  // --- Replies and status -----------------------------------------------------

  absl::Status ApplyAnnotationReply(
      CanvasAnnotation * annotation, AnnotationReply reply,
      std::optional<AnnotationStatus> status, AnnotationActor actor) {
    if (actor == AnnotationActor::kAgent) {
      if (reply.text.empty())
        return absl::InvalidArgumentError("A reply needs text");
      if (reply.author.empty())
        return absl::InvalidArgumentError("A reply needs an author");
      if (status.has_value() && *status == AnnotationStatus::kClosed) {
        return absl::PermissionDeniedError(
            "Only the project owner can close an annotation, in yaze. Reply "
            "with status addressed instead.");
      }
      if (status.has_value() &&
          annotation->status == AnnotationStatus::kClosed) {
        return absl::PermissionDeniedError(absl::StrFormat(
            "Annotation %s is closed; only the project owner can reopen it, in "
            "yaze.",
            annotation->id));
      }
    }
    if (!reply.text.empty() || !reply.link.empty()) {
      if (reply.created_at.empty())
        reply.created_at = AnnotationTimestampNow();
      annotation->replies.push_back(std::move(reply));
    }
    if (status.has_value())
      annotation->status = *status;
    return absl::OkStatus();
  }

  // --- Store ------------------------------------------------------------------

  CanvasAnnotationStore::CanvasAnnotationStore(fs::path path)
      : path_(std::move(path)) {}

  void CanvasAnnotationStore::RememberFileState() {
    std::error_code ec;
    file_known_ = true;
    file_exists_ = fs::exists(path_, ec);
    file_size_ = 0;
    file_time_ = {};
    if (file_exists_) {
      file_size_ = fs::file_size(path_, ec);
      file_time_ = fs::last_write_time(path_, ec);
    }
  }

  absl::Status CanvasAnnotationStore::Load() {
    auto loaded = LoadDocumentAndSha256(path_);
    RememberFileState();
    ++revision_;
    if (!loaded.ok()) {
      load_status_ = loaded.status();
      document_ = {};
      baseline_document_ = {};
      disk_sha256_.clear();
      return load_status_;
    }
    load_status_ = absl::OkStatus();
    document_ = std::move(loaded->first);
    baseline_document_ = document_;
    disk_sha256_ = std::move(loaded->second);
    return absl::OkStatus();
  }

  absl::Status CanvasAnnotationStore::ReloadIfChanged() {
    if (!file_known_)
      return Load();
    std::error_code ec;
    const bool exists = fs::exists(path_, ec);
    if (exists != file_exists_)
      return Load();
    if (!exists)
      return load_status_;
    const auto size = fs::file_size(path_, ec);
    const auto time = fs::last_write_time(path_, ec);
    if (size != file_size_ || time != file_time_)
      return Load();
    return load_status_;
  }

  const CanvasAnnotation* CanvasAnnotationStore::Find(std::string_view id)
      const {
    for (const auto& annotation : document_.annotations) {
      if (annotation.id == id)
        return &annotation;
    }
    return nullptr;
  }

  CanvasAnnotation* CanvasAnnotationStore::FindMutable(std::string_view id) {
    return const_cast<CanvasAnnotation*>(std::as_const(*this).Find(id));
  }

  std::vector<const CanvasAnnotation*> CanvasAnnotationStore::ForTarget(
      const AnnotationTarget& target) const {
    std::vector<const CanvasAnnotation*> result;
    for (const auto& annotation : document_.annotations) {
      if (annotation.target == target)
        result.push_back(&annotation);
    }
    return result;
  }

  absl::Status CanvasAnnotationStore::PrepareEdit() {
    if (path_.empty()) {
      return absl::FailedPreconditionError(
          "Open a project to keep annotations; they are saved next to the "
          "project file.");
    }
    return ReloadIfChanged();
  }

  absl::Status CanvasAnnotationStore::Save() {
#if defined(YAZE_WITH_JSON)
    if (path_.empty()) {
      return absl::FailedPreconditionError("Annotations path is empty");
    }
    const fs::path abs_path = fs::absolute(path_);
    std::error_code ec;
    if (!abs_path.parent_path().empty()) {
      fs::create_directories(abs_path.parent_path(), ec);
      if (ec) {
        return absl::UnavailableError(
            absl::StrFormat("Cannot create %s: %s",
                            abs_path.parent_path().string(), ec.message()));
      }
    }
    auto lock = AcquireSourceArtifactPublicationLock(
        {abs_path}, {"canvas annotations", "annotations file"});
    if (!lock.ok()) {
      return lock.status();
    }
    auto on_disk = LoadDocumentAndSha256(abs_path);
    if (!on_disk.ok()) {
      return on_disk.status();
    }
    if (!on_disk->second.empty() && on_disk->second != disk_sha256_) {
      document_ = MergeCanvasAnnotationDocuments(baseline_document_,
                                                 on_disk->first, document_);
      ++revision_;
    }
    const std::string serialized = SerializeCanvasAnnotationDocument(document_);
    auto write_status = project::WriteProjectFileAtomically(
        abs_path.string(), serialized, /*replace_existing=*/true);
    if (!write_status.ok()) {
      return write_status;
    }
    baseline_document_ = document_;
    disk_sha256_ = ComputeSourceArtifactSha256(serialized);
    load_status_ = absl::OkStatus();
    RememberFileState();
    return absl::OkStatus();
#else
    return absl::UnimplementedError("Canvas annotations need JSON support");
#endif
  }

  absl::Status CanvasAnnotationStore::ApplyState(
      const std::string& id, const std::optional<CanvasAnnotation>& from,
      const std::optional<CanvasAnnotation>& to) {
    const CanvasAnnotationDocument previous = document_;
    auto& list = document_.annotations;
    auto it =
        std::find_if(list.begin(), list.end(),
                     [&id](const CanvasAnnotation& a) { return a.id == id; });
    if (!to.has_value()) {
      if (it != list.end())
        list.erase(it);
    } else if (it != list.end()) {
      *it = *to;
    } else {
      list.push_back(*to);
    }
    (void)from;
    ++revision_;
    if (auto status = Save(); !status.ok()) {
      document_ = previous;
      ++revision_;
      return status;
    }
    return absl::OkStatus();
  }

  absl::Status CanvasAnnotationStore::Commit(Edit edit) {
    if (auto status = ApplyState(edit.id, edit.before, edit.after);
        !status.ok())
      return status;
    undo_.push_back(std::move(edit));
    redo_.clear();
    return absl::OkStatus();
  }

  absl::StatusOr<std::string> CanvasAnnotationStore::Add(
      CanvasAnnotation annotation) {
    if (auto status = PrepareEdit(); !status.ok())
      return status;
    if (annotation.id.empty())
      annotation.id = NewAnnotationId(document_);
    if (annotation.created_at.empty())
      annotation.created_at = AnnotationTimestampNow();
    if (auto status = ValidateAnnotation(annotation); !status.ok())
      return status;
    if (Find(annotation.id) != nullptr) {
      return absl::AlreadyExistsError(
          absl::StrFormat("Annotation %s already exists", annotation.id));
    }
    std::string id = annotation.id;
    if (auto status = Commit({id, std::nullopt, std::move(annotation)});
        !status.ok()) {
      return status;
    }
    return id;
  }

  absl::Status CanvasAnnotationStore::Update(
      const CanvasAnnotation& annotation) {
    if (auto status = PrepareEdit(); !status.ok())
      return status;
    const CanvasAnnotation* current = Find(annotation.id);
    if (current == nullptr) {
      return absl::NotFoundError(
          absl::StrFormat("No annotation with id %s", annotation.id));
    }
    if (*current == annotation)
      return absl::OkStatus();
    if (auto status = ValidateAnnotation(annotation); !status.ok())
      return status;
    return Commit({annotation.id, *current, annotation});
  }

  absl::Status CanvasAnnotationStore::Remove(std::string_view id) {
    if (auto status = PrepareEdit(); !status.ok())
      return status;
    const CanvasAnnotation* current = Find(id);
    if (current == nullptr) {
      return absl::NotFoundError(
          absl::StrFormat("No annotation with id %s", id));
    }
    return Commit({std::string(id), *current, std::nullopt});
  }

  absl::Status CanvasAnnotationStore::Reply(
      std::string_view id, AnnotationReply reply,
      std::optional<AnnotationStatus> status, AnnotationActor actor) {
    if (auto prepared = PrepareEdit(); !prepared.ok())
      return prepared;
    const CanvasAnnotation* current = Find(id);
    if (current == nullptr) {
      return absl::NotFoundError(
          absl::StrFormat("No annotation with id %s", id));
    }
    CanvasAnnotation updated = *current;
    if (auto applied =
            ApplyAnnotationReply(&updated, std::move(reply), status, actor);
        !applied.ok()) {
      return applied;
    }
    if (updated == *current)
      return absl::OkStatus();
    return Commit({std::string(id), *current, std::move(updated)});
  }

  absl::StatusOr<int> CanvasAnnotationStore::ImportLegacy(
      const fs::path& legacy_path) {
    if (auto status = PrepareEdit(); !status.ok())
      return status;
    std::error_code ec;
    if (legacy_path.empty() || !fs::exists(legacy_path, ec))
      return 0;
    std::ifstream stream(legacy_path, std::ios::binary);
    if (!stream) {
      return absl::UnavailableError(
          absl::StrFormat("Cannot read %s", legacy_path.string()));
    }
    std::ostringstream buffer;
    buffer << stream.rdbuf();
    CanvasAnnotationDocument merged = document_;
    auto added = ImportLegacyRoomAnnotations(buffer.str(), &merged);
    if (!added.ok())
      return added.status();
    if (*added == 0)
      return 0;
    const CanvasAnnotationDocument previous = std::move(document_);
    document_ = std::move(merged);
    ++revision_;
    if (auto status = Save(); !status.ok()) {
      document_ = previous;
      ++revision_;
      return status;
    }
    return added;
  }

  absl::Status CanvasAnnotationStore::Undo() {
    if (undo_.empty())
      return absl::FailedPreconditionError("No annotation edit to undo");
    if (auto status = PrepareEdit(); !status.ok())
      return status;
    Edit edit = undo_.back();
    const CanvasAnnotation* current = Find(edit.id);
    std::optional<CanvasAnnotation> restored = edit.before;
    if (restored.has_value() && current != nullptr) {
      // Keep what an agent added while the edit was live.
      if (current->replies.size() > restored->replies.size())
        restored->replies = current->replies;
      if (edit.after.has_value() && edit.after->status == edit.before->status)
        restored->status = current->status;
    }
    // Redo brings back what is on screen now, replies included.
    edit.after = current != nullptr ? std::optional<CanvasAnnotation>(*current)
                                    : std::nullopt;
    if (auto status = ApplyState(edit.id, edit.after, restored); !status.ok())
      return status;
    undo_.pop_back();
    redo_.push_back(std::move(edit));
    return absl::OkStatus();
  }

  absl::Status CanvasAnnotationStore::Redo() {
    if (redo_.empty())
      return absl::FailedPreconditionError("No annotation edit to redo");
    if (auto status = PrepareEdit(); !status.ok())
      return status;
    Edit edit = redo_.back();
    const CanvasAnnotation* current = Find(edit.id);
    std::optional<CanvasAnnotation> restored = edit.after;
    if (restored.has_value() && current != nullptr) {
      if (current->replies.size() > restored->replies.size())
        restored->replies = current->replies;
      if (edit.before.has_value() && edit.before->status == edit.after->status)
        restored->status = current->status;
    }
    edit.before = current != nullptr ? std::optional<CanvasAnnotation>(*current)
                                     : std::nullopt;
    if (auto status = ApplyState(edit.id, edit.before, restored); !status.ok())
      return status;
    redo_.pop_back();
    undo_.push_back(std::move(edit));
    return absl::OkStatus();
  }

}  // namespace yaze::core
