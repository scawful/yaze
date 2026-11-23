#include "cli/handlers/game/annotation_commands.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "absl/status/status.h"
#include "cli/handlers/game/dungeon_render_commands.h"
#include "core/canvas_annotation.h"
#include "nlohmann/json.hpp"
#include "rom/rom.h"

namespace yaze::cli {
namespace {

using core::AnnotationShape;
using core::AnnotationShapeType;
using core::AnnotationStatus;
using core::AnnotationTargetKind;
using core::CanvasAnnotation;
using core::CanvasAnnotationDocument;

CanvasAnnotation MakeAnnotation(
    std::string id, AnnotationTargetKind kind, int target_id,
    AnnotationShape shape, std::string note,
    AnnotationStatus status = AnnotationStatus::kOpen) {
  CanvasAnnotation annotation;
  annotation.id = std::move(id);
  annotation.target = {kind, target_id};
  annotation.shapes.push_back(std::move(shape));
  annotation.note = std::move(note);
  annotation.status = status;
  annotation.created_at = "2026-11-22T12:00:00Z";
  annotation.rom_sha1 = std::string(40, 'a');
  return annotation;
}

class AnnotationCommandsTest : public ::testing::Test {
 protected:
  void SetUp() override {
    const auto nonce =
        std::chrono::steady_clock::now().time_since_epoch().count();
    directory_ = std::filesystem::temp_directory_path() /
                 ("yaze_annotation_commands_" + std::to_string(nonce));
    ASSERT_TRUE(std::filesystem::create_directories(directory_));
    file_ = directory_ / "annotations.json";

    CanvasAnnotationDocument document;
    document.annotations.push_back(
        MakeAnnotation("room-open", AnnotationTargetKind::kRoom, 0x25,
                       {AnnotationShapeType::kEllipse, {{10, 10}, {20, 20}}},
                       "this area should change to water"));
    document.annotations.push_back(
        MakeAnnotation("room-closed", AnnotationTargetKind::kRoom, 0x25,
                       {AnnotationShapeType::kRect, {{30, 30}, {40, 40}}},
                       "done", AnnotationStatus::kClosed));
    document.annotations.push_back(MakeAnnotation(
        "room-other", AnnotationTargetKind::kRoom, 0x26,
        {AnnotationShapeType::kRect, {{1, 1}, {4, 4}}}, "other room"));
    document.annotations.push_back(MakeAnnotation(
        "map-open", AnnotationTargetKind::kMap, 0x1E,
        {AnnotationShapeType::kRect, {{16, 32}, {40, 40}}}, "move the tree"));
    document.annotations.back().link = "proposal:ow-v2-0031#group-2";
    document.annotations.push_back(
        MakeAnnotation("sheet-addressed", AnnotationTargetKind::kSheet, 0x73,
                       {AnnotationShapeType::kMarker, {{12, 20}}},
                       "fix this pixel", AnnotationStatus::kAddressed));
    ASSERT_TRUE(core::SaveCanvasAnnotationFile(file_, document).ok());
  }

  void TearDown() override {
    std::error_code error;
    std::filesystem::remove_all(directory_, error);
  }

  std::string FileArg() const { return "--annotations=" + file_.string(); }

  static std::string ReadText(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(in),
            std::istreambuf_iterator<char>()};
  }

  // Runs annotation-list and parses its JSON output.
  nlohmann::json List(std::vector<std::string> args) {
    args.push_back(FileArg());
    handlers::AnnotationListCommandHandler handler;
    std::string output;
    const auto status = handler.Run(args, nullptr, &output);
    EXPECT_TRUE(status.ok()) << status;
    auto parsed = nlohmann::json::parse(output, nullptr, false);
    EXPECT_FALSE(parsed.is_discarded()) << output;
    return parsed;
  }

  static const nlohmann::json* FindRow(const nlohmann::json& listing,
                                       const std::string& id) {
    if (!listing.contains("annotations"))
      return nullptr;
    for (const auto& row : listing["annotations"]) {
      if (row.value("id", "") == id)
        return &row;
    }
    return nullptr;
  }

  std::filesystem::path directory_;
  std::filesystem::path file_;
};

TEST_F(AnnotationCommandsTest, ListPrintsEveryAnnotationByDefault) {
  const auto listing = List({});
  EXPECT_EQ(listing.value("total", -1), 5);
  EXPECT_EQ(listing.value("count", -1), 5);
  EXPECT_TRUE(listing.value("file_exists", false));
  const auto* row = FindRow(listing, "room-open");
  ASSERT_NE(row, nullptr);
  EXPECT_EQ(row->value("target", ""), "room:0x25");
  EXPECT_EQ(row->value("target_kind", ""), "room");
  EXPECT_EQ(row->value("target_id", -1), 0x25);
  EXPECT_EQ(row->value("status", ""), "open");
  EXPECT_EQ(row->value("note", ""), "this area should change to water");
  EXPECT_EQ(row->value("units", ""), "8px_tiles");
  ASSERT_TRUE(row->contains("shapes"));
  ASSERT_EQ((*row)["shapes"].size(), 1u);
  EXPECT_EQ((*row)["shapes"][0].value("type", ""), "ellipse");
  EXPECT_EQ((*row)["shapes"][0]["points"][1][0].get<double>(), 20.0);
  ASSERT_TRUE(row->contains("bounds"));
  EXPECT_EQ((*row)["bounds"].value("x0", -1.0), 10.0);
  EXPECT_EQ((*row)["bounds"].value("y1", -1.0), 20.0);
}

TEST_F(AnnotationCommandsTest, ListFiltersByTargetAndStatus) {
  const auto room = List({"--target=room:0x25"});
  EXPECT_EQ(room.value("total", -1), 5);
  EXPECT_EQ(room.value("count", -1), 2);
  EXPECT_NE(FindRow(room, "room-open"), nullptr);
  EXPECT_NE(FindRow(room, "room-closed"), nullptr);

  // The target also parses as decimal.
  const auto decimal = List({"--target=room:37", "--status=open"});
  EXPECT_EQ(decimal.value("count", -1), 1);
  EXPECT_NE(FindRow(decimal, "room-open"), nullptr);

  const auto addressed = List({"--status=addressed"});
  EXPECT_EQ(addressed.value("count", -1), 1);
  EXPECT_NE(FindRow(addressed, "sheet-addressed"), nullptr);
}

TEST_F(AnnotationCommandsTest, ListRejectsUnknownTargetAndStatus) {
  handlers::AnnotationListCommandHandler handler;
  std::string output;
  EXPECT_FALSE(
      handler.Run({"--target=cave:1", FileArg()}, nullptr, &output).ok());
  EXPECT_FALSE(
      handler.Run({"--status=done", FileArg()}, nullptr, &output).ok());
}

TEST_F(AnnotationCommandsTest, ListNeedsAProjectOrAFile) {
  handlers::AnnotationListCommandHandler handler;
  std::string output;
  const auto status = handler.Run({}, nullptr, &output);
  EXPECT_TRUE(absl::IsInvalidArgument(status)) << status;
}

TEST_F(AnnotationCommandsTest, MapAnnotationReportsItsTile16Cells) {
  const auto listing = List({"--target=map:0x1e"});
  const auto* row = FindRow(listing, "map-open");
  ASSERT_NE(row, nullptr);
  EXPECT_EQ(row->value("units", ""), "map_pixels");
  // The annotation's own link (what the mark belongs to) is listed as stored.
  EXPECT_EQ(row->value("link", ""), "proposal:ow-v2-0031#group-2");
  ASSERT_TRUE(row->contains("tile16_cells"));
  const auto& cells = (*row)["tile16_cells"];
  EXPECT_EQ(row->value("tile16_cell_count", -1),
            static_cast<int>(cells.size()));
  // The rectangle spans map pixels 16-40 by 32-40: Tile16 columns 1 and 2 on
  // row 2 are fully inside it.
  bool has_first = false;
  bool has_second = false;
  for (const auto& cell : cells) {
    EXPECT_EQ(cell.value("map", -1), 0x1E);
    if (cell.value("x", -1) == 1 && cell.value("y", -1) == 2)
      has_first = true;
    if (cell.value("x", -1) == 2 && cell.value("y", -1) == 2)
      has_second = true;
    EXPECT_GE(cell.value("x", -1), 1);
    EXPECT_LE(cell.value("x", 99), 2);
    EXPECT_EQ(cell.value("y", -1), 2);
  }
  EXPECT_TRUE(has_first);
  EXPECT_TRUE(has_second);
  // A map annotation never needs a ROM.
  EXPECT_FALSE(row->contains("contents_available"));
}

TEST_F(AnnotationCommandsTest, RoomAnnotationWithoutARomIsStillListed) {
  const auto listing = List({"--target=room:0x25", "--status=open"});
  const auto* row = FindRow(listing, "room-open");
  ASSERT_NE(row, nullptr);
  ASSERT_TRUE(row->contains("contents_available"));
  EXPECT_FALSE((*row)["contents_available"].get<bool>());
  EXPECT_FALSE(row->value("contents_unavailable_reason", "").empty());
  EXPECT_FALSE(row->contains("objects_under"));
}

TEST_F(AnnotationCommandsTest, ANamedRomThatDoesNotLoadIsAnError) {
  handlers::AnnotationListCommandHandler handler;
  std::string output;
  const auto status =
      handler.Run({"--target=room:0x25",
                   "--rom=" + (directory_ / "missing.sfc").string(), FileArg()},
                  nullptr, &output);
  EXPECT_FALSE(status.ok());
}

TEST_F(AnnotationCommandsTest, AMissingFileListsNothing) {
  handlers::AnnotationListCommandHandler handler;
  std::string output;
  const auto status =
      handler.Run({"--annotations=" + (directory_ / "none.json").string()},
                  nullptr, &output);
  ASSERT_TRUE(status.ok()) << status;
  const auto listing = nlohmann::json::parse(output, nullptr, false);
  ASSERT_FALSE(listing.is_discarded()) << output;
  EXPECT_FALSE(listing.value("file_exists", true));
  EXPECT_EQ(listing.value("count", -1), 0);
  EXPECT_FALSE(std::filesystem::exists(directory_ / "none.json"));
}

TEST_F(AnnotationCommandsTest, ReplyAppendsAndMarksAddressed) {
  handlers::AnnotationReplyCommandHandler handler;
  std::string output;
  const auto status = handler.Run(
      {"--id=room-open", "--text=Proposal ready", "--status=addressed",
       "--link=proposals/room25.json", "--author=Claude", FileArg()},
      nullptr, &output);
  ASSERT_TRUE(status.ok()) << status;
  const auto result = nlohmann::json::parse(output, nullptr, false);
  ASSERT_FALSE(result.is_discarded()) << output;
  EXPECT_EQ(result.value("status", ""), "addressed");
  EXPECT_EQ(result.value("reply_count", -1), 1);

  auto document = core::LoadCanvasAnnotationFile(file_);
  ASSERT_TRUE(document.ok()) << document.status();
  ASSERT_EQ(document->annotations.size(), 5u);
  const auto& annotation = document->annotations[0];
  EXPECT_EQ(annotation.id, "room-open");
  EXPECT_EQ(annotation.status, AnnotationStatus::kAddressed);
  ASSERT_EQ(annotation.replies.size(), 1u);
  EXPECT_EQ(annotation.replies[0].author, "Claude");
  EXPECT_EQ(annotation.replies[0].text, "Proposal ready");
  EXPECT_EQ(annotation.replies[0].link, "proposals/room25.json");
  EXPECT_FALSE(annotation.replies[0].created_at.empty());
  // The mark itself is untouched.
  EXPECT_EQ(annotation.note, "this area should change to water");
  ASSERT_EQ(annotation.shapes.size(), 1u);
  EXPECT_EQ(annotation.shapes[0].type, AnnotationShapeType::kEllipse);

  // The reply shows up in the listing.
  const auto listing = List({"--status=addressed", "--target=room:0x25"});
  const auto* row = FindRow(listing, "room-open");
  ASSERT_NE(row, nullptr);
  ASSERT_EQ((*row)["replies"].size(), 1u);
  EXPECT_EQ((*row)["replies"][0].value("link", ""), "proposals/room25.json");
}

TEST_F(AnnotationCommandsTest, ReplyWithoutStatusKeepsTheStatus) {
  handlers::AnnotationReplyCommandHandler handler;
  std::string output;
  ASSERT_TRUE(handler
                  .Run({"--id=map-open", "--text=Looking at it", FileArg()},
                       nullptr, &output)
                  .ok());
  auto document = core::LoadCanvasAnnotationFile(file_);
  ASSERT_TRUE(document.ok());
  const auto& annotation = document->annotations[3];
  EXPECT_EQ(annotation.id, "map-open");
  EXPECT_EQ(annotation.status, AnnotationStatus::kOpen);
  ASSERT_EQ(annotation.replies.size(), 1u);
  EXPECT_EQ(annotation.replies[0].author, "agent");
}

TEST_F(AnnotationCommandsTest, ReplyCannotCloseAnAnnotation) {
  const std::string before = ReadText(file_);
  handlers::AnnotationReplyCommandHandler handler;
  std::string output;
  const auto status = handler.Run(
      {"--id=room-open", "--text=Closing", "--status=closed", FileArg()},
      nullptr, &output);
  EXPECT_TRUE(absl::IsPermissionDenied(status)) << status;
  EXPECT_EQ(ReadText(file_), before);
}

TEST_F(AnnotationCommandsTest, ReplyCannotReopenAClosedAnnotation) {
  const std::string before = ReadText(file_);
  handlers::AnnotationReplyCommandHandler handler;
  std::string output;
  const auto status = handler.Run(
      {"--id=room-closed", "--text=Reopening", "--status=open", FileArg()},
      nullptr, &output);
  EXPECT_FALSE(status.ok());
  EXPECT_EQ(ReadText(file_), before);
}

TEST_F(AnnotationCommandsTest, ReplyNeedsAnExistingAnnotationAndText) {
  const std::string before = ReadText(file_);
  handlers::AnnotationReplyCommandHandler handler;
  std::string output;
  EXPECT_TRUE(absl::IsNotFound(
      handler.Run({"--id=nope", "--text=Hello", FileArg()}, nullptr, &output)));
  EXPECT_FALSE(
      handler.Run({"--id=room-open", FileArg()}, nullptr, &output).ok());
  EXPECT_FALSE(handler.Run({"--text=Hello", FileArg()}, nullptr, &output).ok());
  EXPECT_TRUE(absl::IsNotFound(
      handler.Run({"--id=room-open", "--text=Hello",
                   "--annotations=" + (directory_ / "none.json").string()},
                  nullptr, &output)));
  EXPECT_EQ(ReadText(file_), before);
  EXPECT_FALSE(std::filesystem::exists(directory_ / "none.json"));
}

TEST_F(AnnotationCommandsTest, ResolvesTheFileBesideTheProject) {
  // A plain project file: annotations.json is its sibling.
  const auto project_dir = directory_ / "plain";
  ASSERT_TRUE(std::filesystem::create_directories(project_dir));
  {
    resources::ArgumentParser parser(
        {"--project-context=" + (project_dir / "hack.yaze").string()});
    auto file = handlers::ResolveAnnotationFileArg(parser);
    ASSERT_TRUE(file.ok()) << file.status();
    EXPECT_EQ(file->lexically_normal(),
              (project_dir / "annotations.json").lexically_normal());
  }
  // A bundle: annotations.json is inside the .yazeproj directory, whether the
  // bundle or its project file is named.
  const auto bundle = directory_ / "Hack.yazeproj";
  ASSERT_TRUE(std::filesystem::create_directories(bundle));
  for (const auto& named : {bundle, bundle / "project.yaze"}) {
    resources::ArgumentParser parser({"--project-context=" + named.string()});
    auto file = handlers::ResolveAnnotationFileArg(parser);
    ASSERT_TRUE(file.ok()) << file.status();
    EXPECT_TRUE(std::filesystem::equivalent(file->parent_path(), bundle))
        << file->string();
    EXPECT_EQ(file->filename(), "annotations.json");
  }
  // --annotations wins over --project-context.
  {
    resources::ArgumentParser parser(
        {"--project-context=" + bundle.string(), FileArg()});
    auto file = handlers::ResolveAnnotationFileArg(parser);
    ASSERT_TRUE(file.ok());
    EXPECT_EQ(*file, file_);
  }
  // Resolving a path never creates anything.
  EXPECT_FALSE(std::filesystem::exists(bundle / "project.yaze"));
  EXPECT_FALSE(std::filesystem::exists(bundle / "annotations.json"));
}

TEST_F(AnnotationCommandsTest, RenderLinesCoverOpenMarksOnThatRoomOnly) {
  auto document = core::LoadCanvasAnnotationFile(file_);
  ASSERT_TRUE(document.ok());

  int drawn = -1;
  const auto lines =
      handlers::RoomAnnotationRenderLines(*document, 0x25, &drawn);
  // room-open is drawn; room-closed and the other room's mark are not.
  EXPECT_EQ(drawn, 1);
  ASSERT_FALSE(lines.empty());
  float min_x = 1e9f, min_y = 1e9f, max_x = -1e9f, max_y = -1e9f;
  for (const auto& line : lines) {
    EXPECT_GE(line.size(), 2u);
    for (const auto& [x, y] : line) {
      min_x = std::min(min_x, x);
      min_y = std::min(min_y, y);
      max_x = std::max(max_x, x);
      max_y = std::max(max_y, y);
    }
  }
  // The ellipse spans tiles 10-20, which is room pixels 80-160.
  EXPECT_NEAR(min_x, 80.0f, 0.5f);
  EXPECT_NEAR(min_y, 80.0f, 0.5f);
  EXPECT_NEAR(max_x, 160.0f, 0.5f);
  EXPECT_NEAR(max_y, 160.0f, 0.5f);

  drawn = -1;
  EXPECT_TRUE(
      handlers::RoomAnnotationRenderLines(*document, 0x40, &drawn).empty());
  EXPECT_EQ(drawn, 0);
}

TEST_F(AnnotationCommandsTest, RenderRefusesTheLayerWithoutAFile) {
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(0x200000, 0)).ok());
  rom.set_filename((directory_ / "source.sfc").string());
  const auto output_path = directory_ / "room.png";

  handlers::DungeonRenderCommandHandler handler;
  std::string output;
  const auto status = handler.Run(
      {"--room=0", "--output", output_path.string(), "--overlays=annotations"},
      &rom, &output);
  EXPECT_TRUE(absl::IsInvalidArgument(status)) << status;
  EXPECT_NE(status.message().find("--overlays=annotations"),
            absl::string_view::npos)
      << status;
  EXPECT_FALSE(std::filesystem::exists(output_path));
}

}  // namespace
}  // namespace yaze::cli
