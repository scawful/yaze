#ifndef YAZE_CORE_CANVAS_ANNOTATION_H_
#define YAZE_CORE_CANVAS_ANNOTATION_H_

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"

#if defined(YAZE_WITH_JSON)
#include "nlohmann/json.hpp"
#endif

namespace yaze::project {
struct YazeProject;
}

namespace yaze::core {

// Canvas annotations: marks the project owner draws over a dungeon room, an
// overworld map or a graphics sheet, each with a note agents can answer.
// They are review feedback, never game data: nothing here reads or writes a
// ROM, and the file lives next to the project file, outside the code folder.
//
// Shape coordinates are game units, not screen pixels:
//   room  - 8px room tiles, fractions allowed (0..64 on each axis)
//   map   - pixels of the 512px overworld map named by the target id; a shape
//           may run past 0..512 into the neighbouring maps of the same world
//   sheet - sheet pixels
// Format and workflow: docs/internal/agents/canvas-annotations.md

inline constexpr int kCanvasAnnotationVersion = 1;
inline constexpr std::string_view kCanvasAnnotationFormat =
    "yaze-canvas-annotations";
inline constexpr std::string_view kCanvasAnnotationFileName =
    "annotations.json";
inline constexpr int kAnnotationRoomTiles = 64;
inline constexpr int kAnnotationRoomTilePixels = 8;
inline constexpr int kAnnotationMapPixels = 512;
inline constexpr int kAnnotationTile16Pixels = 16;
inline constexpr int kAnnotationMaxRoomId = 0x1FF;
// 0x00-0x9F are the stock maps; 0xA0-0xBF is the expanded tail range.
inline constexpr int kAnnotationMaxMapId = 0xBF;
inline constexpr int kAnnotationMaxSheetId = 0xFFFF;

enum class AnnotationTargetKind { kRoom, kMap, kSheet };

struct AnnotationTarget {
  AnnotationTargetKind kind = AnnotationTargetKind::kRoom;
  int id = 0;
  bool operator==(const AnnotationTarget&) const = default;
};

// "room:0x25", "map:0x1e", "sheet:0x73".
std::string AnnotationTargetToString(const AnnotationTarget& target);
// Accepts decimal or 0x-prefixed hex ids: "room:37" == "room:0x25".
absl::StatusOr<AnnotationTarget> ParseAnnotationTarget(std::string_view text);

// rect/path/marker match the proposal overlay vocabulary
// (app/editor/dungeon/dungeon_proposal_overlay.h); ellipse and arrow are new.
enum class AnnotationShapeType {
  kRect,     // filled area: 2 opposite corners
  kPath,     // freehand stroke or polyline: >= 2 points
  kMarker,   // pin: 1 point
  kEllipse,  // filled ellipse inscribed in 2 opposite corners
  kArrow,    // tail, then head: points at the head
};

struct AnnotationPoint {
  double x = 0.0;
  double y = 0.0;
  bool operator==(const AnnotationPoint&) const = default;
};

struct AnnotationShape {
  AnnotationShapeType type = AnnotationShapeType::kMarker;
  std::vector<AnnotationPoint> points;
  bool operator==(const AnnotationShape&) const = default;
};

enum class AnnotationPriority { kNote, kBug, kBlocker };
enum class AnnotationStatus { kOpen, kAddressed, kClosed };

struct AnnotationReply {
  std::string author;
  std::string created_at;  // UTC, "2026-11-22T21:04:05Z"
  std::string text;
  std::string link;  // optional proposal path, commit or URL
#if defined(YAZE_WITH_JSON)
  nlohmann::json extra = nlohmann::json::object();
#endif
  bool operator==(const AnnotationReply&) const = default;
};

struct CanvasAnnotation {
  std::string id;
  AnnotationTarget target;
  std::vector<AnnotationShape> shapes;  // empty: a note on the whole target
  std::string note;
  AnnotationPriority priority = AnnotationPriority::kNote;
  AnnotationStatus status = AnnotationStatus::kOpen;
  std::string created_at;
  std::string rom_sha1;  // project ROM file when the mark was drawn
  std::string category;  // free text carried over from the legacy room notes
  // Optional reference to what the mark belongs to, for example a proposal
  // group: "proposal:<id>#<group>". Free text; yaze stores it unchanged.
  std::string link;
  std::vector<AnnotationReply> replies;
#if defined(YAZE_WITH_JSON)
  nlohmann::json extra = nlohmann::json::object();
#endif
  bool operator==(const CanvasAnnotation&) const = default;
};

struct CanvasAnnotationDocument {
  std::vector<CanvasAnnotation> annotations;
  // Ids of legacy room notes already imported, kept even after the imported
  // annotation is deleted so a deleted note is not imported again.
  std::vector<std::string> imported_legacy_ids;
#if defined(YAZE_WITH_JSON)
  nlohmann::json extra = nlohmann::json::object();
#endif
  bool operator==(const CanvasAnnotationDocument&) const = default;
};

std::string_view AnnotationShapeTypeName(AnnotationShapeType type);
std::string_view AnnotationPriorityName(AnnotationPriority priority);
std::string_view AnnotationStatusName(AnnotationStatus status);
std::string_view AnnotationTargetKindName(AnnotationTargetKind kind);
absl::StatusOr<AnnotationStatus> ParseAnnotationStatus(std::string_view text);
absl::StatusOr<AnnotationPriority> ParseAnnotationPriority(
    std::string_view text);

// --- JSON -------------------------------------------------------------------

// Strict: rejects unknown formats/versions, bad targets, shapes with the wrong
// point count or non-finite coordinates, and duplicate or empty ids.
absl::StatusOr<CanvasAnnotationDocument> ParseCanvasAnnotationDocument(
    std::string_view json_text);
std::string SerializeCanvasAnnotationDocument(
    const CanvasAnnotationDocument& document);
#if defined(YAZE_WITH_JSON)
absl::StatusOr<AnnotationShape> ParseAnnotationShapeJson(
    const nlohmann::json& item);
absl::StatusOr<AnnotationReply> ParseAnnotationReplyJson(
    const nlohmann::json& item);
absl::StatusOr<CanvasAnnotation> ParseCanvasAnnotationJson(
    const nlohmann::json& item);
nlohmann::json CanvasAnnotationToJson(const CanvasAnnotation& annotation);
nlohmann::json CanvasAnnotationDocumentToJson(
    const CanvasAnnotationDocument& document);
#endif

// Imports the old text-only room notes
// ({"annotations":[{"room_id","text","priority","category","created_at"}]})
// as shapeless room annotations. Each legacy entry gets a stable id derived
// from its content, so importing the same file twice adds nothing. Returns the
// number of annotations added.
absl::StatusOr<int> ImportLegacyRoomAnnotations(
    std::string_view legacy_json, CanvasAnnotationDocument* document);

// --- Files ------------------------------------------------------------------

// `<directory of the project file>/annotations.json`; for a .yazeproj bundle
// that is the bundle root. Empty when the project has no file path.
std::filesystem::path ResolveCanvasAnnotationPath(
    const project::YazeProject& project);
// `<code folder>/Docs/Dev/Planning/annotations.json`, or empty.
std::filesystem::path ResolveLegacyRoomAnnotationPath(
    const project::YazeProject& project);
// SHA-1 of the project's ROM file on disk; empty when it cannot be read.
std::string ComputeProjectRomSha1(const project::YazeProject& project);

// A missing file is an empty document. An unreadable or invalid file is an
// error and is never replaced by an empty one.
absl::StatusOr<CanvasAnnotationDocument> LoadCanvasAnnotationFile(
    const std::filesystem::path& path);
absl::Status SaveCanvasAnnotationFile(const std::filesystem::path& path,
                                      const CanvasAnnotationDocument& document);

std::string AnnotationTimestampNow();  // UTC "YYYY-MM-DDTHH:MM:SSZ"
// "ann-20261122T210405Z-1", unique within `document`.
std::string NewAnnotationId(const CanvasAnnotationDocument& document);

// --- Geometry (game units) --------------------------------------------------

struct AnnotationRect {
  double x0 = 0, y0 = 0, x1 = 0, y1 = 0;  // x0 <= x1, y0 <= y1
  bool operator==(const AnnotationRect&) const = default;
};

absl::Status ValidateAnnotationShape(const AnnotationShape& shape);
// Smallest rectangle holding every point of the shape.
AnnotationRect AnnotationShapeBounds(const AnnotationShape& shape);
// False when the annotation has no shapes.
bool AnnotationBounds(const CanvasAnnotation& annotation, AnnotationRect* out);
// A freehand stroke whose ends nearly meet is read as a circled area.
bool AnnotationPathIsClosed(const AnnotationShape& shape);
// True when (x, y) is on the shape's outline or pin, within `tolerance`.
// Rectangles and ellipses are also hit anywhere inside when `filled`.
bool AnnotationShapeHitTest(const AnnotationShape& shape, double x, double y,
                            double tolerance, bool filled = false);
// True when the shape's marked area touches `rect`. Rectangles, ellipses and
// closed strokes count as filled areas; an open stroke counts along its line;
// an arrow marks the cell under its head; a pin marks the cell under it.
bool AnnotationShapeIntersectsRect(const AnnotationShape& shape,
                                   const AnnotationRect& rect);
void TranslateAnnotation(CanvasAnnotation* annotation, double dx, double dy);
// Rounds room shapes to whole pixels (1/8 tile) and map/sheet shapes to whole
// pixels, and drops repeated stroke points.
void NormalizeAnnotationShape(AnnotationTargetKind kind,
                              AnnotationShape* shape);
// Polylines that draw the shape, in the shape's own units, so the editor
// canvas and the headless PNG renderer draw the same outline. `mark_size` is
// the pin radius and the arrow-head length in those units.
std::vector<std::vector<AnnotationPoint>> AnnotationShapeOutline(
    const AnnotationShape& shape, double mark_size);

// --- What lies under a shape ------------------------------------------------

// One thing on a canvas with a rectangular footprint, in the target's units.
struct AnnotationFootprint {
  std::string kind;  // "object", "sprite"
  int index = 0;     // position in its room list
  int id = 0;
  std::string name;
  int layer = 0;
  AnnotationRect rect;
};

// Indices into `footprints` of every footprint an annotation's shapes touch,
// in input order. A shapeless annotation touches nothing.
std::vector<size_t> FootprintsUnderAnnotation(
    const CanvasAnnotation& annotation,
    const std::vector<AnnotationFootprint>& footprints);

struct AnnotationCell {
  int map_id = 0;  // overworld map the cell belongs to; 0 for other targets
  int x = 0;       // cell column inside that map (0..31 for a map)
  int y = 0;
  bool operator==(const AnnotationCell&) const = default;
};

// Every `cell_size`-unit cell a shape touches. For map targets the cells are
// 16px Tile16 cells, shapes may cross into neighbouring maps of the same
// 8x8-map world, and cells outside that world are dropped. Sorted by map,
// then row, then column. Stops at `max_cells`.
std::vector<AnnotationCell> CellsUnderAnnotation(
    const CanvasAnnotation& annotation, int cell_size = kAnnotationTile16Pixels,
    size_t max_cells = 4096);

// --- Replies and status -----------------------------------------------------

// Who is changing an annotation. Only the project owner, acting in the yaze
// UI, may close one; agents and CLI callers may reply and mark `addressed`.
enum class AnnotationActor { kEditorUser, kAgent };

absl::Status ApplyAnnotationReply(CanvasAnnotation* annotation,
                                  AnnotationReply reply,
                                  std::optional<AnnotationStatus> status,
                                  AnnotationActor actor);

// --- Store ------------------------------------------------------------------

// One project's annotation file, kept in memory by the editor. Every edit is
// saved at once and has its own undo history, separate from the room, map and
// sheet edit histories. The file is re-read before each edit when it changed
// on disk, so replies written by z3ed while yaze is open are kept.
class CanvasAnnotationStore {
 public:
  explicit CanvasAnnotationStore(std::filesystem::path path);

  const std::filesystem::path& path() const { return path_; }
  const CanvasAnnotationDocument& document() const { return document_; }
  // Bumped on every change to the in-memory document.
  uint64_t revision() const { return revision_; }
  // Non-OK when the file exists but could not be read; edits are refused then.
  const absl::Status& load_status() const { return load_status_; }

  absl::Status Load();
  // Re-reads the file when its size or modification time changed.
  absl::Status ReloadIfChanged();

  const CanvasAnnotation* Find(std::string_view id) const;
  std::vector<const CanvasAnnotation*> ForTarget(
      const AnnotationTarget& target) const;

  // Fills in id and created_at when empty. Returns the stored id.
  absl::StatusOr<std::string> Add(CanvasAnnotation annotation);
  absl::Status Update(const CanvasAnnotation& annotation);
  absl::Status Remove(std::string_view id);
  absl::Status Reply(std::string_view id, AnnotationReply reply,
                     std::optional<AnnotationStatus> status,
                     AnnotationActor actor);
  absl::StatusOr<int> ImportLegacy(const std::filesystem::path& legacy_path);

  bool CanUndo() const { return !undo_.empty(); }
  bool CanRedo() const { return !redo_.empty(); }
  absl::Status Undo();
  absl::Status Redo();

 private:
  struct Edit {
    std::string id;
    std::optional<CanvasAnnotation> before;
    std::optional<CanvasAnnotation> after;
  };

  absl::Status PrepareEdit();
  absl::Status Commit(Edit edit);
  absl::Status ApplyState(const std::string& id,
                          const std::optional<CanvasAnnotation>& from,
                          const std::optional<CanvasAnnotation>& to);
  absl::Status Save();
  void RememberFileState();
  CanvasAnnotation* FindMutable(std::string_view id);

  std::filesystem::path path_;
  CanvasAnnotationDocument document_;
  CanvasAnnotationDocument baseline_document_;
  std::string disk_sha256_;
  absl::Status load_status_;
  uint64_t revision_ = 0;
  bool file_known_ = false;
  bool file_exists_ = false;
  uintmax_t file_size_ = 0;
  std::filesystem::file_time_type file_time_{};
  std::vector<Edit> undo_;
  std::vector<Edit> redo_;
};

}  // namespace yaze::core

#endif  // YAZE_CORE_CANVAS_ANNOTATION_H_
