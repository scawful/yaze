#include "app/editor/shell/windows/pencil_review.h"

#include <chrono>
#include <fstream>
#include <memory>

#include "absl/strings/escaping.h"
#include "app/editor/shell/windows/proposal_preview_data.h"
#include "core/source_artifact_publisher.h"
#include "gtest/gtest.h"
#include "nlohmann/json.hpp"
#include "util/indexed_png.h"
#include "util/rom_hash.h"

namespace yaze::editor::pencil {
namespace {
namespace fs = std::filesystem;
using Json = nlohmann::json;
using core::ComputeSourceArtifactSha256;

class PencilReviewTest : public testing::Test {
 protected:
  static void Write(const fs::path& path, const std::string& bytes) {
    fs::create_directories(path.parent_path());
    std::ofstream file(path, std::ios::binary);
    ASSERT_TRUE(file.write(bytes.data(), bytes.size()));
  }
  void SetUp() override {
    root = fs::canonical(fs::temp_directory_path()) /
           ("pencil-review-" +
            std::to_string(
                std::chrono::steady_clock::now().time_since_epoch().count()));
    ASSERT_TRUE(fs::create_directory(root));
    home = root / "WorldSync";
    source = {home, root / "project.yaze", root / "rom", "project-test"};
    Write(home / "world-link.json",
          Json{{"path", root.string()}, {"project", source.project_id}}.dump());
    const std::string bytes = "private-fixture";
    const auto config =
        "role=dev\nproject_id=project-test\nrom_filename=rom\nexpected_hash=" +
        util::ComputeSha1Hex(reinterpret_cast<const uint8_t*>(bytes.data()),
                             bytes.size()) +
        "\n";
    Write(source.project, config);
    Write(source.rom, bytes);
    version = ComputeSourceArtifactSha256(config + bytes);
    auto image = util::EncodeRgbaPng(2, 2, std::vector<uint8_t>(16, 0xff));
    ASSERT_TRUE(image.ok()) << image.status();
    png.assign(image->begin(), image->end());
  }
  void TearDown() override {
    if (!root.empty() && root.filename().string().starts_with("pencil-review-"))
      fs::remove_all(root);
  }
  fs::path Publish(const std::string& filename) {
    auto data = packet.dump();
    auto dir =
        home / "sync" / "editor-review" / ComputeSourceArtifactSha256(data);
    Write(home / "sync" / "library" / filename, library.dump());
    Write(dir / "preview.png", png);
    Write(dir / "review.json", data);
    return dir / "review.json";
  }
  void Room() {
    Json key = {
        {"kind", "room"}, {"id", 5}, {"variant", -1}, {"version", version}};
    library = key;
    library["roomBinding"] = 2;
    library["objects"] = Json::parse(
        R"([{"index":0,"id":1,"x":8,"y":4},{"index":1,"id":256,"x":16,"y":6}])");
    library["construction"]["rows"] = Json::parse(R"([
      {"index":0,"kind":1,"x":8,"y":4,"size":2,"layer":0,"valid":true,"options":0,"interaction":null,"both":false},
      {"index":1,"kind":256,"x":16,"y":6,"size":0,"layer":1,"valid":true,"options":0,"interaction":null,"both":false}
    ])");
    packet = {
        {"schema", "yaze.ipad.editor_review.v1"},
        {"key", key},
        {"original", {{0, 0, 1, 8, 4, 2}, {1, 1, 256, 16, 6, -1}}},
        {"rows",
         {{0, 0, 1, 10, 4, 3}, {1, 1, 256, 16, 6, -1}, {2, 0, 1, 20, 20, 2}}}};
  }
  void Sheet() {
    std::string before(4096, 0);
    auto after = before;
    after[131] = 5;
    auto fingerprint = ComputeSourceArtifactSha256(before);
    auto original = absl::Base64Escape(before);
    Json key = {
        {"kind", "sheet"}, {"id", 225}, {"variant", 4}, {"version", version}};
    packet = {{"schema", "yaze.ipad.editor_review.v1"},
              {"key", key},
              {"window", "Minish"},
              {"fingerprint", fingerprint},
              {"original", original},
              {"pixels", absl::Base64Escape(after)}};
    library = key;
    library["sheetChecked"] = true;
    library["sheetDigest"] = fingerprint;
    library["art"]["pages"] =
        Json::array({{{"window", "Minish"},
                      {"sheet", 225},
                      {"backing", 0},
                      {"reserved", false},
                      {"owner", "Shared sheet"},
                      {"clearance", version + "/Minish/225/" + fingerprint}}});
    library["art"]["sheets"] = Json::array(
        {{{"limit", 7}, {"indices", original}, {"fingerprint", fingerprint}}});
  }
  fs::path root, home;
  Source source;
  Json library, packet;
  std::string version, png;
};

TEST_F(PencilReviewTest, SavedBindingRequiresProjectPathIdAndExactRom) {
  auto actual = SavedVersion(source);
  ASSERT_TRUE(actual.ok()) << actual.status();
  EXPECT_EQ(*actual, version);
  auto wrong = source;
  wrong.project_id = "other";
  EXPECT_FALSE(SavedVersion(wrong).ok());
  wrong = source;
  wrong.rom = root / "rom-copy";
  fs::copy_file(source.rom, wrong.rom);
  EXPECT_FALSE(SavedVersion(wrong).ok());
  Write(source.rom, "changed");
  EXPECT_FALSE(SavedVersion(source).ok());
}

TEST_F(PencilReviewTest, TerrainUsesHelperReceiptAndChangedSavedArtIsRefused) {
  auto folder = home / "sync" / "134";
  auto path = folder / "review" / "terrain.json";
  auto identity =
      "[\"" + version +
      "\", 134, [{\"x\": 2, \"y\": 1, \"expected\": 9, \"proposed\": 11}]]";
  auto key = "ipad-" + ComputeSourceArtifactSha256(identity).substr(0, 24);
  Json terrain = {
      {"schema", "yaze.overworld_live_proposal.v1"},
      {"id", key},
      {"title", "iPad overworld edits"},
      {"author", "Yaze iOS"},
      {"why", "Review offline edits"},
      {"map_id", 134},
      {"cells",
       Json::array({{{"x", 2}, {"y", 1}, {"expected", 9}, {"proposed", 11}}})}};
  Write(path, terrain.dump());
  Write(folder / "sheet.png", png);
  Write(folder / "page.json", Json{{"version", version},
                                   {"art", ComputeSourceArtifactSha256(png)},
                                   {"tiles", std::vector<int>(1024, 9)}}
                                  .dump());
  ASSERT_EQ(List(home), std::vector<fs::path>{path});
  auto result = Read(source, version, path);
  ASSERT_TRUE(result.ok()) << result.status();
  ASSERT_TRUE(result->terrain);
  EXPECT_EQ(result->terrain->id, key);
  EXPECT_FALSE(Read(source, std::string(64, 'a'), path).ok());
  terrain["cells"][0]["proposed"] = 12;
  Write(path, terrain.dump());
  EXPECT_FALSE(Read(source, version, path).ok());
  terrain["cells"][0]["proposed"] = 11;
  Write(path, terrain.dump());
  Write(folder / "sheet.png", "changed");
  EXPECT_FALSE(Read(source, version, path).ok());
}

TEST_F(PencilReviewTest,
       RoomTransferPreservesLayerOrderMetadataAndSpecialEntries) {
  Room();
  auto path = Publish("room-5--1.json");
  auto r = Read(source, version, path);
  ASSERT_TRUE(r.ok()) << r.status();
  DungeonRoomDocument doc;
  doc.source_room_id = 5;
  doc.metadata.palette = 19;
  auto& objects = doc.contents.objects;
  objects.emplace_back(1, 8, 4, 2, 0);
  objects.emplace_back(0x150, 10, 12, 0, 1);
  objects.back().set_options(zelda3::ObjectOption::Torch);
  objects.back().lit_ = true;
  objects.emplace_back(256, 16, 6, 0, 1);
  auto result = Place(*r, doc);
  ASSERT_TRUE(result.ok()) << result.status();
  EXPECT_EQ(objects.front().x(), 8);
  ASSERT_EQ(result->contents.objects.size(), 4u);
  EXPECT_EQ(result->contents.objects[0].x(), 10);
  EXPECT_EQ(result->contents.objects[0].size(), 3);
  EXPECT_EQ(result->contents.objects[1].x(), 20);
  EXPECT_EQ(result->contents.objects[1].GetLayerValue(), 0);
  EXPECT_TRUE(result->contents.objects[2].lit_);
  EXPECT_EQ(result->contents.objects[3].id_, 256);
  EXPECT_EQ(result->metadata.palette, 19);
  auto encoded = SerializeDungeonRoomDocument(*result);
  ASSERT_TRUE(encoded.ok()) << encoded.status();
  auto reopened = ParseDungeonRoomDocument(*encoded);
  ASSERT_TRUE(reopened.ok()) << reopened.status();
  EXPECT_TRUE(SameDungeonRoomDocument(*result, *reopened));
  objects.front().set_size(4);
  EXPECT_FALSE(Place(*r, doc).ok());
  objects.front().set_size(2);
  objects.back().set_y(7);
  EXPECT_FALSE(Place(*r, doc).ok());
}

TEST_F(PencilReviewTest,
       RoomRefusesDuplicateRowsMismatchedLibraryAndProtectedEdits) {
  Room();
  auto publish = [&] {
    return Read(source, version, Publish("room-5--1.json")).ok();
  };
  packet["rows"][1][0] = 0;
  EXPECT_FALSE(publish());
  Room();
  library["construction"]["rows"][0]["interaction"] = "protected";
  EXPECT_FALSE(publish());
  Room();
  library["objects"][0]["id"] = 6;
  EXPECT_FALSE(publish());
  Room();
  packet["rows"][0][1] = 42;
  EXPECT_FALSE(publish());
}

TEST_F(PencilReviewTest, OnlyClearedSheetsForTheExactWindowMayBeApplied) {
  Sheet();
  auto path = Publish("sheet-225-4.json");
  EXPECT_EQ(List(home), std::vector<fs::path>{path});
  auto r = Read(source, version, path);
  ASSERT_TRUE(r.ok()) << r.status();
  EXPECT_EQ(r->kind, Kind::kSheet);
  EXPECT_EQ(r->edits, (std::vector<core::ActorPixel>{{3, 1, 0, 5}}));
  EXPECT_EQ(r->variant, 4);
  library["art"]["pages"][0]["reserved"] = true;
  EXPECT_FALSE(Read(source, version, Publish("sheet-225-4.json")).ok());
  packet["schema"] = "yaze.ipad.study_review.v1";
  packet["study"] = "Scratch";
  auto study = Read(source, version, Publish("sheet-225-4.json"));
  ASSERT_TRUE(study.ok()) << study.status();
  EXPECT_EQ(study->kind, Kind::kStudy);
  Sheet();
  packet["window"] = "Dark World";
  EXPECT_FALSE(Read(source, version, Publish("sheet-225-4.json")).ok());
  Sheet();
  packet["pixels"] = absl::Base64Escape(std::string(4096, 8));
  EXPECT_FALSE(Read(source, version, Publish("sheet-225-4.json")).ok());
}

TEST_F(PencilReviewTest,
       ReceiptBoundFilesExcludeSymlinksHistoryAndReplacements) {
  Sheet();
  auto path = Publish("sheet-225-4.json");
  auto unrelated = home / "sync" / "3" / "history" / "terrain.json";
  Write(unrelated, packet.dump());
  EXPECT_FALSE(Read(source, version, unrelated).ok());
  fs::remove(path);
  fs::create_symlink(unrelated, path);
  EXPECT_TRUE(List(home).empty());
  EXPECT_FALSE(Read(source, version, path).ok());
  fs::remove(path);
  Write(path, "{}");
  EXPECT_FALSE(Read(source, version, path).ok());
}
}  // namespace
}  // namespace yaze::editor::pencil
