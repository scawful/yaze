#include "cli/handlers/graphics/gfx_catalog_search.h"

#include <filesystem>
#include <fstream>
#include <string>

#include "gtest/gtest.h"
#include "nlohmann/json.hpp"
#include "unique_temp_path.h"

namespace yaze::cli {
namespace {

class GfxCatalogSearchTest : public testing::Test {
 protected:
  const std::filesystem::path file = test::UniqueTempPath("art-search.json");
  std::string output;

  void TearDown() override {
    std::error_code ec;
    std::filesystem::remove(file, ec);
  }

  absl::Status Run(std::string query, std::string limit = "20") {
    GfxCatalogSearchCommandHandler command;
    return command.Run({"--catalog", file.string(), "--query", query,
                        "--format=json", "--limit", limit},
                       nullptr, &output);
  }
};

TEST_F(GfxCatalogSearchTest, SearchesAcrossFieldsAndReportsTruncation) {
  std::ofstream(file) << R"({"schema_version":1,"references":[
    {"id":"a.01","name":"Ice pillar","game":"The Minish Cap","bpp":3},
    {"id":"x.00","name":"Pillar","game":"Oracle of Ages"},
    {"id":"b.02","title":"Blue pillar","game":"Minish Cap"}]})";
  ASSERT_TRUE(Run("  PILLAR   minish ", "1").ok()) << output;
  const auto doc = nlohmann::json::parse(output);
  EXPECT_EQ(doc.at("entries"), 3);
  EXPECT_EQ(doc.at("matches"), 2);
  EXPECT_TRUE(doc.at("truncated"));
  EXPECT_TRUE(doc.at("metadata_only"));
  ASSERT_EQ(doc.at("results").size(), 1u);
  EXPECT_EQ(doc.at("results")[0].at("id"), "a.01");
  EXPECT_EQ(doc.at("results")[0].at("bpp"), 3);
  ASSERT_TRUE(Run("ages ice").ok());
  EXPECT_EQ(nlohmann::json::parse(output).at("matches"), 0);
}

TEST_F(GfxCatalogSearchTest, FindsObjectByTargetClassAndSourceSheet) {
  std::ofstream(file) << R"({"schema_version":1,"objects":[
    {"id":"tree","source_sheet":"Shore.png","bbox":[0,8,16,24],
     "alttp_target_classes":["palm_short"]}]})";
  ASSERT_TRUE(Run("palm shore.png").ok()) << output;
  const auto doc = nlohmann::json::parse(output);
  ASSERT_EQ(doc.at("matches"), 1);
  EXPECT_EQ(doc.at("results")[0].at("bbox")[1], 8);
  EXPECT_FALSE(doc.at("results")[0].contains("bpp"));
}

TEST_F(GfxCatalogSearchTest, MatchesEditorLabelsWithoutInventingProvenance) {
  std::ofstream(file) << R"({"schema_version":1,"catalog_type":"dungeons",
    "objects":[{"id":"lh1_crystal_pillar_vert","source_sheet":"LakeHylia1.png",
    "name":"Lake Hylia Ice Cavern Crystal Wall Pillar","category":"walls",
    "alttp_target_classes":["0x090"]},{"id":"pillar2","system":"interiors"},
    {"id":"pillar3","group":"furniture"}]})";
  ASSERT_TRUE(Run("Minish Cap dungeons pillar 0x090").ok()) << output;
  const auto doc = nlohmann::json::parse(output);
  ASSERT_EQ(doc.at("matches"), 1);
  const auto& hit = doc.at("results").at(0);
  EXPECT_EQ(hit.at("id"), "lh1_crystal_pillar_vert");
  EXPECT_FALSE(hit.contains("game"));
  EXPECT_FALSE(hit.contains("group"));
  ASSERT_TRUE(Run("pillar dungeons").ok());
  EXPECT_EQ(nlohmann::json::parse(output).at("matches"), 1);
  std::ofstream(file)
      << R"({"schema_version":1,"references":[{"id":"pillar"}]})";
  ASSERT_TRUE(Run("minish pillar").ok());
  EXPECT_EQ(nlohmann::json::parse(output).at("matches"), 0);
}

TEST_F(GfxCatalogSearchTest, AcceptsEditorObjectContainersAndMetadataAliases) {
  for (const auto* key : {"entries", "objects", "items", "catalog"}) {
    nlohmann::json doc = {{"schema", "oos.mcgfx_object_catalog.v1"},
                          {"catalog_name", "interiors"}};
    doc[key] = nlohmann::json::array({{{"id", "chair"},
                                       {"class", "furniture"},
                                       {"alttp_target_classes", {57}}}});
    std::ofstream(file) << doc.dump();
    ASSERT_TRUE(Run("interiors furniture full 57").ok()) << key << output;
    EXPECT_EQ(nlohmann::json::parse(output).at("matches"), 1) << key;
  }
}

TEST_F(GfxCatalogSearchTest, RejectsDuplicateIdsEvenForUnreturnedRows) {
  for (const auto* key : {"references", "objects"}) {
    nlohmann::json doc = {{"schema_version", 1}};
    doc[key] = nlohmann::json::array(
        {{{"id", "ice"}}, {{"id", "tree"}}, {{"id", "tree"}}});
    std::ofstream(file) << doc.dump();
    EXPECT_FALSE(Run("ice", "1").ok()) << key;
  }
}

TEST_F(GfxCatalogSearchTest, RejectsInvalidInputsEvenPastLimit) {
  EXPECT_FALSE(Run("ice").ok());
  std::ofstream(file) << R"({"schema_version":1,"objects":[{"id":"ice"},{}]})";
  EXPECT_FALSE(Run("ice", "1").ok());
  std::ofstream(file) << R"({"schema_version":2,"references":[]})";
  EXPECT_FALSE(Run("ice").ok());
  std::ofstream(file) << R"({"schema_version":1.0,"objects":[]})";
  EXPECT_FALSE(Run("ice").ok());
  std::ofstream(file)
      << R"({"schema":"oos.mcgfx_object_catalog.v2","items":[]})";
  EXPECT_FALSE(Run("ice").ok());
  std::ofstream(file) << R"({"schema_version":1,"objects":[],"references":[]})";
  EXPECT_FALSE(Run("ice").ok());
  std::ofstream(file) << R"({"schema_version":1,"references":[]})";
  EXPECT_FALSE(Run("    ").ok());
  EXPECT_FALSE(Run("ice", "0").ok());
  EXPECT_FALSE(Run("ice", "101").ok());
  EXPECT_FALSE(Run("ice", "two").ok());
}
}  // namespace
}  // namespace yaze::cli
