#include "core/canvas_annotation.h"

#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>

#include "gtest/gtest.h"

#if defined(YAZE_WITH_JSON)

namespace yaze::core {
namespace {
namespace fs = std::filesystem;

AnnotationShape Shape(AnnotationShapeType type,
                      std::vector<AnnotationPoint> points) {
  AnnotationShape shape;
  shape.type = type;
  shape.points = std::move(points);
  return shape;
}

CanvasAnnotation RoomAnnotation(int room_id, AnnotationShape shape,
                                std::string note = "change this") {
  CanvasAnnotation annotation;
  annotation.target = {AnnotationTargetKind::kRoom, room_id};
  annotation.shapes.push_back(std::move(shape));
  annotation.note = std::move(note);
  return annotation;
}

AnnotationFootprint Footprint(std::string kind, int index, double x, double y,
                              double w, double h) {
  AnnotationFootprint footprint;
  footprint.kind = std::move(kind);
  footprint.index = index;
  footprint.rect = {x, y, x + w, y + h};
  return footprint;
}

std::string ReadFile(const fs::path& path) {
  std::ifstream stream(path, std::ios::binary);
  std::ostringstream buffer;
  buffer << stream.rdbuf();
  return buffer.str();
}

class CanvasAnnotationFileTest : public ::testing::Test {
 protected:
  void SetUp() override {
    root_ = fs::temp_directory_path() /
            ("yaze_annotations_" +
             std::to_string(
                 std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(root_);
    path_ = root_ / "annotations.json";
  }
  void TearDown() override {
    std::error_code ec;
    fs::remove_all(root_, ec);
  }

  fs::path root_;
  fs::path path_;
};

// --- JSON round trip --------------------------------------------------------

TEST(CanvasAnnotationJsonTest, RoundTripKeepsEveryField) {
  CanvasAnnotationDocument document;
  CanvasAnnotation room = RoomAnnotation(
      0x25, Shape(AnnotationShapeType::kEllipse, {{10, 12}, {22.5, 30.125}}),
      "this pool should be \"deeper\"\nand wider");
  room.id = "ann-1";
  room.priority = AnnotationPriority::kBug;
  room.status = AnnotationStatus::kAddressed;
  room.created_at = "2026-11-22T21:04:05Z";
  room.rom_sha1 = "3981ea7b";
  room.category = "layout";
  room.link = "proposal:ow-v2-0031#group-2";
  room.shapes.push_back(Shape(AnnotationShapeType::kArrow, {{1, 2}, {3, 4}}));
  room.shapes.push_back(Shape(AnnotationShapeType::kMarker, {{63, 63}}));
  room.replies.push_back({"Claude", "2026-11-22T22:00:00Z", "Proposal ready",
                          "handoffs/pool/proposal.json"});
  room.replies.push_back({"scawful", "2026-11-22T22:05:00Z", "closer", ""});
  document.annotations.push_back(room);

  CanvasAnnotation map;
  map.id = "ann-2";
  map.target = {AnnotationTargetKind::kMap, 0xA3};
  map.shapes.push_back(
      Shape(AnnotationShapeType::kPath, {{-4, 8}, {100, 40}, {520, 12}}));
  map.shapes.push_back(Shape(AnnotationShapeType::kRect, {{0, 0}, {16, 16}}));
  map.status = AnnotationStatus::kClosed;
  map.priority = AnnotationPriority::kBlocker;
  document.annotations.push_back(map);

  CanvasAnnotation sheet;
  sheet.id = "ann-3";
  sheet.target = {AnnotationTargetKind::kSheet, 0x73};
  document.annotations.push_back(sheet);
  document.imported_legacy_ids = {"legacy-0000abcd"};

  const std::string text = SerializeCanvasAnnotationDocument(document);
  auto parsed = ParseCanvasAnnotationDocument(text);
  ASSERT_TRUE(parsed.ok()) << parsed.status().message();
  EXPECT_EQ(*parsed, document);
  // Stable output: a second pass writes the same bytes.
  EXPECT_EQ(SerializeCanvasAnnotationDocument(*parsed), text);

  EXPECT_NE(text.find("\"format\": \"yaze-canvas-annotations\""),
            std::string::npos);
  EXPECT_NE(text.find("\"version\": 1"), std::string::npos);
  EXPECT_NE(text.find("\"target\": \"room:0x25\""), std::string::npos);
  EXPECT_NE(text.find("\"target\": \"map:0xA3\""), std::string::npos);
  EXPECT_NE(text.find("\"type\": \"ellipse\""), std::string::npos);
}

TEST(CanvasAnnotationJsonTest, RejectsFilesItCannotTrust) {
  const auto parse = [](const std::string& body) {
    return ParseCanvasAnnotationDocument(body).status();
  };
  const std::string head =
      R"({"format":"yaze-canvas-annotations","version":1,"annotations":[)";
  EXPECT_FALSE(parse("not json").ok());
  EXPECT_FALSE(parse("[]").ok());
  EXPECT_FALSE(parse(R"({"format":"other","version":1})").ok());
  EXPECT_FALSE(
      parse(R"({"format":"yaze-canvas-annotations","version":2})").ok());
  EXPECT_FALSE(parse(head + R"({"id":"a","target":"room:0x200"}]})").ok());
  EXPECT_FALSE(parse(head + R"({"id":"a","target":"door:1"}]})").ok());
  EXPECT_FALSE(parse(head + R"({"id":"","target":"room:1"}]})").ok());
  EXPECT_FALSE(parse(head + R"({"id":"a","target":"room:1"},)" +
                     R"({"id":"a","target":"room:2"}]})")
                   .ok());
  EXPECT_FALSE(parse(head + R"({"id":"a","target":"room:1","shapes":[)" +
                     R"({"type":"rect","points":[[0,0],[1,1],[2,2]]}]}]})")
                   .ok());
  EXPECT_FALSE(parse(head + R"({"id":"a","target":"room:1","shapes":[)" +
                     R"({"type":"blob","points":[[0,0]]}]}]})")
                   .ok());
  EXPECT_FALSE(parse(head + R"({"id":"a","target":"room:1","shapes":[)" +
                     R"({"type":"marker","points":[[0,1e9]]}]}]})")
                   .ok());
  EXPECT_FALSE(
      parse(head + R"({"id":"a","target":"room:1","status":"done"}]})").ok());

  // Unknown keys are ignored so a later version can add fields.
  auto ok = ParseCanvasAnnotationDocument(
      head + R"({"id":"a","target":"room:1","future":true}],"extra":1})");
  ASSERT_TRUE(ok.ok()) << ok.status().message();
  EXPECT_EQ(ok->annotations.size(), 1u);
}

TEST(CanvasAnnotationJsonTest, TargetTextAcceptsDecimalAndHex) {
  auto hex = ParseAnnotationTarget("room:0x25");
  auto decimal = ParseAnnotationTarget("room:37");
  ASSERT_TRUE(hex.ok());
  ASSERT_TRUE(decimal.ok());
  EXPECT_EQ(*hex, *decimal);
  EXPECT_EQ(AnnotationTargetToString(*hex), "room:0x25");

  EXPECT_TRUE(ParseAnnotationTarget("map:0xBF").ok());
  EXPECT_FALSE(ParseAnnotationTarget("map:0xC0").ok());
  EXPECT_TRUE(ParseAnnotationTarget("sheet:0x73").ok());
  EXPECT_FALSE(ParseAnnotationTarget("room").ok());
  EXPECT_FALSE(ParseAnnotationTarget("room:").ok());
  EXPECT_FALSE(ParseAnnotationTarget("room:-1").ok());
  EXPECT_FALSE(ParseAnnotationTarget("room:0x").ok());
  EXPECT_FALSE(ParseAnnotationTarget("room:2z").ok());
}

// --- Legacy room notes ------------------------------------------------------

TEST(CanvasAnnotationLegacyTest, ImportsRoomNotesOnce) {
  const std::string legacy = R"({"annotations":[
    {"room_id":37,"text":"Pool too shallow","priority":2,"category":"Design",
     "created_at":"2026-02-01"},
    {"room_id":38,"text":"Check key door","priority":1},
    {"room_id":38,"text":"Check key door","priority":1},
    {"room_id":9999,"text":"no such room"},
    "not an object"
  ]})";
  CanvasAnnotationDocument document;
  auto first = ImportLegacyRoomAnnotations(legacy, &document);
  ASSERT_TRUE(first.ok()) << first.status().message();
  EXPECT_EQ(*first, 3);
  ASSERT_EQ(document.annotations.size(), 3u);

  const CanvasAnnotation& pool = document.annotations[0];
  EXPECT_EQ(pool.target, (AnnotationTarget{AnnotationTargetKind::kRoom, 37}));
  EXPECT_TRUE(pool.shapes.empty());
  EXPECT_EQ(pool.note, "Pool too shallow");
  EXPECT_EQ(pool.priority, AnnotationPriority::kBlocker);
  EXPECT_EQ(pool.status, AnnotationStatus::kOpen);
  EXPECT_EQ(pool.category, "Design");
  EXPECT_EQ(pool.created_at, "2026-02-01");
  EXPECT_EQ(document.annotations[1].priority, AnnotationPriority::kBug);
  // Two identical legacy entries stay two notes.
  EXPECT_NE(document.annotations[1].id, document.annotations[2].id);

  auto second = ImportLegacyRoomAnnotations(legacy, &document);
  ASSERT_TRUE(second.ok());
  EXPECT_EQ(*second, 0);
  EXPECT_EQ(document.annotations.size(), 3u);

  // A note deleted after import does not come back.
  document.annotations.erase(document.annotations.begin());
  auto third = ImportLegacyRoomAnnotations(legacy, &document);
  ASSERT_TRUE(third.ok());
  EXPECT_EQ(*third, 0);
  EXPECT_EQ(document.annotations.size(), 2u);

  EXPECT_FALSE(ImportLegacyRoomAnnotations("{", &document).ok());
}

// --- What lies under a shape ------------------------------------------------

TEST(CanvasAnnotationContentsTest, EllipseFindsFootprintsInsideItNotItsBox) {
  // Centre (15,15), radius 5 tiles.
  const CanvasAnnotation annotation = RoomAnnotation(
      0x25, Shape(AnnotationShapeType::kEllipse, {{10, 10}, {20, 20}}));
  const std::vector<AnnotationFootprint> footprints = {
      Footprint("object", 0, 14, 14, 2, 2),  // centre
      Footprint("object", 1, 10, 10, 1, 1),  // box corner, outside ellipse
      Footprint("object", 2, 19, 14, 4, 2),  // straddles the right edge
      Footprint("sprite", 0, 30, 30, 2, 2),  // elsewhere
      Footprint("object", 3, 0, 0, 64, 64),  // floor fill covering the room
      Footprint("sprite", 1, 20, 14, 2, 2),  // touches the edge from outside
  };
  EXPECT_EQ(FootprintsUnderAnnotation(annotation, footprints),
            (std::vector<size_t>{0, 2, 4}));

  CanvasAnnotation shapeless = annotation;
  shapeless.shapes.clear();
  EXPECT_TRUE(FootprintsUnderAnnotation(shapeless, footprints).empty());
}

TEST(CanvasAnnotationContentsTest, CircledStrokeCountsAsAnArea) {
  // A hand-drawn loop around (10..20, 10..20) whose ends nearly meet.
  const AnnotationShape loop = Shape(AnnotationShapeType::kPath, {{10, 10},
                                                                  {15, 9},
                                                                  {20, 10},
                                                                  {21, 15},
                                                                  {20, 20},
                                                                  {15, 21},
                                                                  {10, 20},
                                                                  {9, 15},
                                                                  {10, 11}});
  ASSERT_TRUE(AnnotationPathIsClosed(loop));
  const CanvasAnnotation circled = RoomAnnotation(0x25, loop);
  const std::vector<AnnotationFootprint> footprints = {
      Footprint("object", 0, 14, 14, 2, 2),  // inside, not on the line
      Footprint("object", 1, 30, 30, 2, 2),  // outside
      Footprint("object", 2, 19, 9, 3, 3),   // crossed by the line
  };
  EXPECT_EQ(FootprintsUnderAnnotation(circled, footprints),
            (std::vector<size_t>{0, 2}));

  // An open stroke only marks what it passes over.
  const AnnotationShape line =
      Shape(AnnotationShapeType::kPath, {{0, 15}, {12, 15}, {40, 15.5}});
  ASSERT_FALSE(AnnotationPathIsClosed(line));
  const std::vector<AnnotationFootprint> row = {
      Footprint("object", 0, 14, 14, 2, 2),
      Footprint("object", 1, 14, 18, 2, 2),
  };
  EXPECT_EQ(FootprintsUnderAnnotation(RoomAnnotation(0x25, line), row),
            (std::vector<size_t>{0}));
}

TEST(CanvasAnnotationContentsTest, ArrowAndPinMarkOneSpot) {
  const std::vector<AnnotationFootprint> footprints = {
      Footprint("object", 0, 2, 2, 2, 2),    // under the arrow tail
      Footprint("object", 1, 30, 30, 4, 4),  // under the arrow head
  };
  const CanvasAnnotation arrow = RoomAnnotation(
      0x25, Shape(AnnotationShapeType::kArrow, {{3, 3}, {31.5, 32}}));
  EXPECT_EQ(FootprintsUnderAnnotation(arrow, footprints),
            (std::vector<size_t>{1}));

  const CanvasAnnotation pin =
      RoomAnnotation(0x25, Shape(AnnotationShapeType::kMarker, {{3, 3}}));
  EXPECT_EQ(FootprintsUnderAnnotation(pin, footprints),
            (std::vector<size_t>{0}));
  EXPECT_EQ(CellsUnderAnnotation(pin, 1),
            (std::vector<AnnotationCell>{{0, 3, 3}}));
}

TEST(CanvasAnnotationContentsTest, MapShapesReportTile16Cells) {
  CanvasAnnotation annotation;
  annotation.target = {AnnotationTargetKind::kMap, 0x1E};  // column 6, row 3
  annotation.shapes.push_back(
      Shape(AnnotationShapeType::kRect, {{8, 8}, {40, 24}}));
  EXPECT_EQ(CellsUnderAnnotation(annotation),
            (std::vector<AnnotationCell>{{0x1E, 0, 0},
                                         {0x1E, 1, 0},
                                         {0x1E, 2, 0},
                                         {0x1E, 0, 1},
                                         {0x1E, 1, 1},
                                         {0x1E, 2, 1}}));

  // A rectangle ending exactly on a cell edge stays out of the next cell.
  annotation.shapes = {Shape(AnnotationShapeType::kRect, {{16, 16}, {32, 32}})};
  EXPECT_EQ(CellsUnderAnnotation(annotation),
            (std::vector<AnnotationCell>{{0x1E, 1, 1}}));

  // Across the seam into the map to the east.
  annotation.shapes = {
      Shape(AnnotationShapeType::kRect, {{500, 4}, {530, 10}})};
  EXPECT_EQ(
      CellsUnderAnnotation(annotation),
      (std::vector<AnnotationCell>{{0x1E, 31, 0}, {0x1F, 0, 0}, {0x1F, 1, 0}}));

  // Past the edge of the world: nothing to report there.
  annotation.target.id = 0x47;  // dark world, column 7, row 0
  annotation.shapes = {
      Shape(AnnotationShapeType::kRect, {{500, -20}, {530, 10}})};
  EXPECT_EQ(CellsUnderAnnotation(annotation),
            (std::vector<AnnotationCell>{{0x47, 31, 0}}));

  annotation.shapes = {Shape(AnnotationShapeType::kRect, {{0, 0}, {512, 512}})};
  EXPECT_EQ(CellsUnderAnnotation(annotation, 16, 10).size(), 10u);
}

TEST(CanvasAnnotationGeometryTest, HitTestFollowsTheOutline) {
  const AnnotationShape ellipse =
      Shape(AnnotationShapeType::kEllipse, {{10, 10}, {20, 20}});
  EXPECT_TRUE(AnnotationShapeHitTest(ellipse, 20.2, 15, 0.5));
  EXPECT_FALSE(AnnotationShapeHitTest(ellipse, 15, 15, 0.5));
  EXPECT_TRUE(AnnotationShapeHitTest(ellipse, 15, 15, 0.5, /*filled=*/true));
  EXPECT_FALSE(AnnotationShapeHitTest(ellipse, 25, 15, 0.5, /*filled=*/true));

  const AnnotationShape rect =
      Shape(AnnotationShapeType::kRect, {{20, 20}, {10, 10}});
  EXPECT_TRUE(AnnotationShapeHitTest(rect, 10.3, 14, 0.5));
  EXPECT_FALSE(AnnotationShapeHitTest(rect, 15, 15, 0.5));

  const AnnotationShape arrow =
      Shape(AnnotationShapeType::kArrow, {{0, 0}, {10, 10}});
  EXPECT_TRUE(AnnotationShapeHitTest(arrow, 5.2, 5, 0.5));
  EXPECT_FALSE(AnnotationShapeHitTest(arrow, 8, 2, 0.5));
}

TEST(CanvasAnnotationGeometryTest, NormalizeThinsAStrokeAndSnapsToPixels) {
  AnnotationShape stroke;
  stroke.type = AnnotationShapeType::kPath;
  for (int i = 0; i <= 40; ++i) {
    stroke.points.push_back({i * 0.5 + 0.01, 3.02});  // straight, noisy
    stroke.points.push_back({i * 0.5 + 0.01, 3.02});  // repeated sample
  }
  stroke.points.push_back({20.0, 12.0});  // then a corner
  NormalizeAnnotationShape(AnnotationTargetKind::kRoom, &stroke);
  ASSERT_EQ(stroke.points.size(), 3u);
  EXPECT_EQ(stroke.points[0], (AnnotationPoint{0.0, 3.0}));
  EXPECT_EQ(stroke.points[1], (AnnotationPoint{20.0, 3.0}));
  EXPECT_EQ(stroke.points[2], (AnnotationPoint{20.0, 12.0}));

  AnnotationShape pixel =
      Shape(AnnotationShapeType::kRect, {{3.4, 7.6}, {100.49, 9.5}});
  NormalizeAnnotationShape(AnnotationTargetKind::kMap, &pixel);
  EXPECT_EQ(pixel.points[0], (AnnotationPoint{3.0, 8.0}));
  EXPECT_EQ(pixel.points[1], (AnnotationPoint{100.0, 10.0}));

  AnnotationShape dot = Shape(AnnotationShapeType::kPath, {{5, 5}, {5, 5}});
  NormalizeAnnotationShape(AnnotationTargetKind::kSheet, &dot);
  EXPECT_TRUE(ValidateAnnotationShape(dot).ok());
}

// --- Replies and status -----------------------------------------------------

TEST(CanvasAnnotationGeometryTest, OutlineIsSharedByEveryRenderer) {
  const auto rect = AnnotationShapeOutline(
      Shape(AnnotationShapeType::kRect, {{2, 3}, {10, 9}}), 1.0);
  ASSERT_EQ(rect.size(), 1u);
  EXPECT_EQ(rect[0].size(), 5u);
  EXPECT_EQ(rect[0].front(), rect[0].back());

  const auto ellipse = AnnotationShapeOutline(
      Shape(AnnotationShapeType::kEllipse, {{0, 0}, {20, 10}}), 1.0);
  ASSERT_EQ(ellipse.size(), 1u);
  EXPECT_EQ(ellipse[0].front(), ellipse[0].back());
  for (const auto& point : ellipse[0]) {
    const double norm =
        std::hypot((point.x - 10.0) / 10.0, (point.y - 5.0) / 5.0);
    EXPECT_NEAR(norm, 1.0, 1e-9);
  }

  // An arrow is a shaft plus a head whose tip is the head point.
  const auto arrow = AnnotationShapeOutline(
      Shape(AnnotationShapeType::kArrow, {{0, 0}, {10, 0}}), 2.0);
  ASSERT_EQ(arrow.size(), 2u);
  ASSERT_EQ(arrow[1].size(), 3u);
  EXPECT_EQ(arrow[1][1], (AnnotationPoint{10, 0}));
  EXPECT_LT(arrow[1][0].x, 10.0);
  EXPECT_NEAR(arrow[1][0].y, -arrow[1][2].y, 1e-9);

  const auto pin = AnnotationShapeOutline(
      Shape(AnnotationShapeType::kMarker, {{5, 5}}), 1.5);
  ASSERT_EQ(pin.size(), 3u);
  EXPECT_EQ(pin[0].front(), (AnnotationPoint{5, 3.5}));
}

TEST(CanvasAnnotationReplyTest, OnlyTheEditorUserCloses) {
  CanvasAnnotation annotation =
      RoomAnnotation(0x25, Shape(AnnotationShapeType::kMarker, {{1, 1}}));
  annotation.id = "ann-1";

  auto denied =
      ApplyAnnotationReply(&annotation, {"Codex", "", "done", ""},
                           AnnotationStatus::kClosed, AnnotationActor::kAgent);
  EXPECT_EQ(denied.code(), absl::StatusCode::kPermissionDenied);
  EXPECT_TRUE(annotation.replies.empty());
  EXPECT_EQ(annotation.status, AnnotationStatus::kOpen);

  EXPECT_FALSE(ApplyAnnotationReply(&annotation, {"Codex", "", "", ""},
                                    AnnotationStatus::kAddressed,
                                    AnnotationActor::kAgent)
                   .ok());
  EXPECT_FALSE(ApplyAnnotationReply(&annotation, {"", "", "text", ""},
                                    std::nullopt, AnnotationActor::kAgent)
                   .ok());

  ASSERT_TRUE(ApplyAnnotationReply(
                  &annotation, {"Codex", "", "Proposal at X", "handoffs/x"},
                  AnnotationStatus::kAddressed, AnnotationActor::kAgent)
                  .ok());
  ASSERT_EQ(annotation.replies.size(), 1u);
  EXPECT_EQ(annotation.replies[0].link, "handoffs/x");
  EXPECT_FALSE(annotation.replies[0].created_at.empty());
  EXPECT_EQ(annotation.status, AnnotationStatus::kAddressed);

  // The owner closes without having to type anything.
  ASSERT_TRUE(ApplyAnnotationReply(&annotation, {"scawful", "", "", ""},
                                   AnnotationStatus::kClosed,
                                   AnnotationActor::kEditorUser)
                  .ok());
  EXPECT_EQ(annotation.status, AnnotationStatus::kClosed);
  EXPECT_EQ(annotation.replies.size(), 1u);

  // A closed annotation still takes a reply, but an agent cannot reopen it.
  EXPECT_EQ(ApplyAnnotationReply(&annotation, {"Codex", "", "again", ""},
                                 AnnotationStatus::kAddressed,
                                 AnnotationActor::kAgent)
                .code(),
            absl::StatusCode::kPermissionDenied);
  EXPECT_TRUE(ApplyAnnotationReply(&annotation, {"Codex", "", "fyi", ""},
                                   std::nullopt, AnnotationActor::kAgent)
                  .ok());
  EXPECT_EQ(annotation.status, AnnotationStatus::kClosed);
  EXPECT_EQ(annotation.replies.size(), 2u);
}

// --- Store ------------------------------------------------------------------

TEST_F(CanvasAnnotationFileTest, MissingFileIsEmptyAndNotCreatedByReading) {
  CanvasAnnotationStore store(path_);
  ASSERT_TRUE(store.Load().ok());
  EXPECT_TRUE(store.document().annotations.empty());
  EXPECT_FALSE(fs::exists(path_));
}

TEST_F(CanvasAnnotationFileTest, EveryEditIsSavedAndSurvivesAReopen) {
  CanvasAnnotationStore store(path_);
  ASSERT_TRUE(store.Load().ok());
  auto id = store.Add(RoomAnnotation(
      0x25, Shape(AnnotationShapeType::kEllipse, {{10, 10}, {20, 20}}),
      "make this pool deeper"));
  ASSERT_TRUE(id.ok()) << id.status().message();
  EXPECT_FALSE(id->empty());

  CanvasAnnotationStore reopened(path_);
  ASSERT_TRUE(reopened.Load().ok());
  ASSERT_EQ(reopened.document().annotations.size(), 1u);
  const CanvasAnnotation* saved = reopened.Find(*id);
  ASSERT_NE(saved, nullptr);
  EXPECT_EQ(saved->note, "make this pool deeper");
  EXPECT_FALSE(saved->created_at.empty());
  EXPECT_EQ(reopened.ForTarget({AnnotationTargetKind::kRoom, 0x25}).size(), 1u);
  EXPECT_TRUE(reopened.ForTarget({AnnotationTargetKind::kRoom, 0x26}).empty());
  // Undo history belongs to the session that made the edit.
  EXPECT_FALSE(reopened.CanUndo());
}

TEST_F(CanvasAnnotationFileTest, UndoAndRedoCoverAddMoveAndDelete) {
  CanvasAnnotationStore store(path_);
  ASSERT_TRUE(store.Load().ok());
  auto id = store.Add(
      RoomAnnotation(0x25, Shape(AnnotationShapeType::kMarker, {{4, 4}})));
  ASSERT_TRUE(id.ok());

  CanvasAnnotation moved = *store.Find(*id);
  TranslateAnnotation(&moved, 3, -1);
  ASSERT_TRUE(store.Update(moved).ok());
  EXPECT_EQ(store.Find(*id)->shapes[0].points[0], (AnnotationPoint{7, 3}));

  ASSERT_TRUE(store.Remove(*id).ok());
  EXPECT_EQ(store.Find(*id), nullptr);

  ASSERT_TRUE(store.Undo().ok());  // delete
  ASSERT_NE(store.Find(*id), nullptr);
  EXPECT_EQ(store.Find(*id)->shapes[0].points[0], (AnnotationPoint{7, 3}));
  ASSERT_TRUE(store.Undo().ok());  // move
  EXPECT_EQ(store.Find(*id)->shapes[0].points[0], (AnnotationPoint{4, 4}));
  ASSERT_TRUE(store.Undo().ok());  // add
  EXPECT_EQ(store.Find(*id), nullptr);
  EXPECT_FALSE(store.CanUndo());
  EXPECT_FALSE(store.Undo().ok());

  ASSERT_TRUE(store.Redo().ok());
  ASSERT_TRUE(store.Redo().ok());
  EXPECT_EQ(store.Find(*id)->shapes[0].points[0], (AnnotationPoint{7, 3}));
  ASSERT_TRUE(store.Redo().ok());
  EXPECT_EQ(store.Find(*id), nullptr);
  EXPECT_FALSE(store.CanRedo());

  // The file follows the in-memory state through all of it.
  CanvasAnnotationStore reopened(path_);
  ASSERT_TRUE(reopened.Load().ok());
  EXPECT_TRUE(reopened.document().annotations.empty());

  // An update that changes nothing is not an undo step.
  ASSERT_TRUE(store.Undo().ok());
  const size_t before = store.revision();
  ASSERT_TRUE(store.Update(*store.Find(*id)).ok());
  EXPECT_EQ(store.revision(), before);
  EXPECT_TRUE(store.CanRedo());
}

TEST_F(CanvasAnnotationFileTest, UndoKeepsAReplyWrittenByAnotherProcess) {
  CanvasAnnotationStore editor(path_);
  ASSERT_TRUE(editor.Load().ok());
  auto id = editor.Add(
      RoomAnnotation(0x25, Shape(AnnotationShapeType::kMarker, {{4, 4}})));
  ASSERT_TRUE(id.ok());
  CanvasAnnotation moved = *editor.Find(*id);
  TranslateAnnotation(&moved, 10, 0);
  ASSERT_TRUE(editor.Update(moved).ok());

  // z3ed replies while the editor is open.
  CanvasAnnotationStore cli(path_);
  ASSERT_TRUE(cli.Load().ok());
  ASSERT_TRUE(cli.Reply(*id, {"Codex", "", "Proposal ready", "handoffs/p"},
                        AnnotationStatus::kAddressed, AnnotationActor::kAgent)
                  .ok());
  EXPECT_EQ(cli.Reply(*id, {"Codex", "", "closing", ""},
                      AnnotationStatus::kClosed, AnnotationActor::kAgent)
                .code(),
            absl::StatusCode::kPermissionDenied);
  EXPECT_EQ(cli.Reply("missing", {"Codex", "", "x", ""}, std::nullopt,
                      AnnotationActor::kAgent)
                .code(),
            absl::StatusCode::kNotFound);

  // The editor sees the reply and keeps it when undoing its own move.
  ASSERT_TRUE(editor.ReloadIfChanged().ok());
  ASSERT_EQ(editor.Find(*id)->replies.size(), 1u);
  ASSERT_TRUE(editor.Undo().ok());
  const CanvasAnnotation* restored = editor.Find(*id);
  ASSERT_NE(restored, nullptr);
  EXPECT_EQ(restored->shapes[0].points[0], (AnnotationPoint{4, 4}));
  ASSERT_EQ(restored->replies.size(), 1u);
  EXPECT_EQ(restored->replies[0].text, "Proposal ready");
  EXPECT_EQ(restored->status, AnnotationStatus::kAddressed);

  // The owner closes in the editor; undoing that reopens it as addressed.
  ASSERT_TRUE(editor
                  .Reply(*id, {"scawful", "", "", ""},
                         AnnotationStatus::kClosed,
                         AnnotationActor::kEditorUser)
                  .ok());
  EXPECT_EQ(editor.Find(*id)->status, AnnotationStatus::kClosed);
  ASSERT_TRUE(editor.Undo().ok());
  EXPECT_EQ(editor.Find(*id)->status, AnnotationStatus::kAddressed);
}

TEST_F(CanvasAnnotationFileTest, AnInvalidFileIsNeverOverwritten) {
  const std::string damaged = "{\"format\": \"yaze-canvas-annotations\", ";
  {
    std::ofstream stream(path_, std::ios::binary);
    stream << damaged;
  }
  CanvasAnnotationStore store(path_);
  EXPECT_FALSE(store.Load().ok());
  EXPECT_FALSE(store.load_status().ok());
  auto added = store.Add(
      RoomAnnotation(0x25, Shape(AnnotationShapeType::kMarker, {{4, 4}})));
  EXPECT_FALSE(added.ok());
  EXPECT_EQ(ReadFile(path_), damaged);

  // Once the file is repaired the same store works again.
  ASSERT_TRUE(SaveCanvasAnnotationFile(path_, {}).ok());
  auto retried = store.Add(
      RoomAnnotation(0x25, Shape(AnnotationShapeType::kMarker, {{4, 4}})));
  ASSERT_TRUE(retried.ok()) << retried.status().message();
  EXPECT_TRUE(store.load_status().ok());
}

TEST_F(CanvasAnnotationFileTest, StoreRejectsShapesItCouldNotReload) {
  CanvasAnnotationStore store(path_);
  ASSERT_TRUE(store.Load().ok());
  EXPECT_FALSE(store
                   .Add(RoomAnnotation(
                       0x25, Shape(AnnotationShapeType::kRect, {{1, 1}})))
                   .ok());
  EXPECT_FALSE(store
                   .Add(RoomAnnotation(
                       0x200, Shape(AnnotationShapeType::kMarker, {{1, 1}})))
                   .ok());
  EXPECT_FALSE(fs::exists(path_));
  EXPECT_FALSE(CanvasAnnotationStore(fs::path()).Add({}).ok());
}

TEST_F(CanvasAnnotationFileTest, LegacyNotesImportIntoTheProjectFile) {
  const fs::path legacy = root_ / "legacy.json";
  {
    std::ofstream stream(legacy, std::ios::binary);
    stream << R"({"annotations":[{"room_id":37,"text":"old note"}]})";
  }
  CanvasAnnotationStore store(path_);
  ASSERT_TRUE(store.Load().ok());
  auto added = store.ImportLegacy(legacy);
  ASSERT_TRUE(added.ok()) << added.status().message();
  EXPECT_EQ(*added, 1);
  auto again = store.ImportLegacy(legacy);
  ASSERT_TRUE(again.ok());
  EXPECT_EQ(*again, 0);
  auto missing = store.ImportLegacy(root_ / "none.json");
  ASSERT_TRUE(missing.ok());
  EXPECT_EQ(*missing, 0);

  CanvasAnnotationStore reopened(path_);
  ASSERT_TRUE(reopened.Load().ok());
  ASSERT_EQ(reopened.document().annotations.size(), 1u);
  EXPECT_EQ(reopened.document().annotations[0].note, "old note");
  // The legacy file is read, never changed.
  EXPECT_EQ(ReadFile(legacy),
            R"({"annotations":[{"room_id":37,"text":"old note"}]})");
}

using CanvasAnnotationTest = CanvasAnnotationFileTest;

TEST_F(CanvasAnnotationTest, ExpandedRoomIdsAndExtraFieldsRoundTrip) {
  const std::string raw = R"({
    "format": "yaze-canvas-annotations",
    "version": 1,
    "board_sync_epoch": 7,
    "annotations": [
      {
        "id": "ann-ext-1",
        "target": "room:0x1FF",
        "status": "open",
        "priority": "bug",
        "note": "Check room 0x1FF",
        "created_at": "2026-11-23T12:00:00Z",
        "rom_sha1": "abc123",
        "board_pin": {"x": 10, "y": 20},
        "shapes": [{"type": "marker", "points": [[12, 24]]}],
        "replies": [
          {
            "author": "planner",
            "created_at": "2026-11-23T12:05:00Z",
            "text": "Investigating",
            "source_agent": "board"
          }
        ]
      },
      {
        "id": "ann-ext-2",
        "target": "room:0x128",
        "status": "open",
        "priority": "note",
        "note": "Check room 0x128",
        "created_at": "2026-11-23T12:01:00Z",
        "rom_sha1": "abc123",
        "shapes": [],
        "replies": []
      }
    ]
  })";

  auto doc = ParseCanvasAnnotationDocument(raw);
  ASSERT_TRUE(doc.ok()) << doc.status().message();
  ASSERT_EQ(doc->annotations.size(), 2u);
  EXPECT_EQ(doc->annotations[0].target.id, 0x1FF);
  EXPECT_EQ(doc->annotations[1].target.id, 0x128);
  EXPECT_EQ(doc->extra["board_sync_epoch"], 7);
  EXPECT_EQ(doc->annotations[0].extra["board_pin"]["x"], 10);
  EXPECT_EQ(doc->annotations[0].replies[0].extra["source_agent"], "board");

  ASSERT_TRUE(SaveCanvasAnnotationFile(path_, *doc).ok());
  CanvasAnnotationStore store(path_);
  ASSERT_TRUE(store.Load().ok());
  auto moved = store.document().annotations[0];
  TranslateAnnotation(&moved, 2.0, 2.0);
  ASSERT_TRUE(store.Update(moved).ok());

  auto reloaded = LoadCanvasAnnotationFile(path_);
  ASSERT_TRUE(reloaded.ok());
  EXPECT_EQ(reloaded->extra["board_sync_epoch"], 7);
  ASSERT_EQ(reloaded->annotations.size(), 2u);
  EXPECT_EQ(reloaded->annotations[0].extra["board_pin"]["x"], 10);
  EXPECT_EQ(reloaded->annotations[0].replies[0].extra["source_agent"], "board");
  EXPECT_EQ(reloaded->annotations[0].shapes[0].points[0],
            (AnnotationPoint{14, 26}));
}

TEST_F(CanvasAnnotationTest, ConcurrentStoresMergePerIdAndRepliesOnSave) {
  CanvasAnnotationStore seed(path_);
  ASSERT_TRUE(seed.Load().ok());
  auto base_id = seed.Add(RoomAnnotation(
      0x130, Shape(AnnotationShapeType::kMarker, {{8, 8}}), "initial note"));
  ASSERT_TRUE(base_id.ok());

  CanvasAnnotationStore store_local(path_);
  CanvasAnnotationStore store_remote(path_);
  ASSERT_TRUE(store_local.Load().ok());
  ASSERT_TRUE(store_remote.Load().ok());

  // External process updates disk first (adds an annotation and a reply).
  auto remote_id = store_remote.Add(RoomAnnotation(
      0x140, Shape(AnnotationShapeType::kMarker, {{4, 4}}), "from board"));
  ASSERT_TRUE(remote_id.ok());
  ASSERT_TRUE(store_remote
                  .Reply(*base_id,
                         AnnotationReply{"board", "2026-11-23T12:10:00Z",
                                         "board reply", ""},
                         AnnotationStatus::kAddressed, AnnotationActor::kAgent)
                  .ok());

  // Local store adds its own distinct annotation & reply (Save() reloads and
  // 3-way merges under lock without dropping remote changes).
  auto local_id = store_local.Add(RoomAnnotation(
      0x150, Shape(AnnotationShapeType::kMarker, {{2, 2}}), "from yaze"));
  ASSERT_TRUE(local_id.ok());
  ASSERT_TRUE(store_local
                  .Reply(*base_id,
                         AnnotationReply{"scawful", "2026-11-23T12:11:00Z",
                                         "yaze reply", ""},
                         std::nullopt, AnnotationActor::kEditorUser)
                  .ok());

  CanvasAnnotationStore verified(path_);
  ASSERT_TRUE(verified.Load().ok());
  EXPECT_NE(verified.Find(*base_id), nullptr);
  EXPECT_NE(verified.Find(*remote_id), nullptr);
  EXPECT_NE(verified.Find(*local_id), nullptr);
  ASSERT_EQ(verified.Find(*base_id)->replies.size(), 2u);
}

}  // namespace
}  // namespace yaze::core

#endif  // YAZE_WITH_JSON
