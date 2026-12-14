#include "core/compiled_build_receipt.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <vector>

#include "core/project.h"
#include "core/source_artifact_publisher.h"
#include "nlohmann/json.hpp"
#include "unique_temp_path.h"
#include "util/rom_hash.h"

namespace yaze::core {
namespace {

namespace fs = std::filesystem;
using Json = nlohmann::json;

std::string Text(const fs::path& path) {
  const auto text = path.generic_u8string();
  return std::string(text.begin(), text.end());
}

std::string Sha256(const std::vector<uint8_t>& bytes) {
  return ComputeSourceArtifactSha256(std::string_view(
      reinterpret_cast<const char*>(bytes.data()), bytes.size()));
}

void WriteFile(const fs::path& path, std::string_view bytes) {
  fs::create_directories(path.parent_path());
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
  ASSERT_TRUE(out.good());
}

void WriteFile(const fs::path& path, const std::vector<uint8_t>& bytes) {
  WriteFile(path, std::string_view(reinterpret_cast<const char*>(bytes.data()),
                                   bytes.size()));
}

// One authoring project, its saved ROM and a completed build of it.
class CompiledBuildReceiptTest : public ::testing::Test {
 protected:
  void SetUp() override {
    const auto unique = test::UniqueTempPath("compiled_receipt");
    fs::create_directories(unique);
    dir_ = fs::canonical(unique);
    base_bytes_.assign(0x8000, 0x11);
    output_bytes_.assign(0x8000, 0x22);
    base_ = dir_ / "rom";
    output_ = dir_ / "source" / "Roms" / "oos168x.sfc";
    manifest_ = dir_ / "source" / "Roms" / "oos168x.manifest.json";
    receipt_ = dir_ / "source" / "Roms" / "oos168x.build.json";
    WriteFile(base_, base_bytes_);
    WriteFile(output_, output_bytes_);
    WriteFile(manifest_, std::string_view("{\"manifest_version\":3}"));

    project_.name = "authoring";
    project_.filepath = Text(dir_ / "project.yaze");
    project_.rom_filename = "rom";
    project_.code_folder = "source";
    project_.build_target = Text(output_);
    project_.rom_metadata.expected_hash =
        util::ComputeSha1Hex(base_bytes_.data(), base_bytes_.size());
    receipt_json_ = {
        {"schema_version", 1},
        {"state", "completed_with_gaps"},
        {"root", Text(dir_ / "source")},
        {"base_rom", Row(base_, base_bytes_)},
        {"artifacts",
         {{"output_rom", Row(output_, output_bytes_)},
          {"manifest",
           {{"path", Text(manifest_)},
            {"sha256", ComputeSourceArtifactSha256("{\"manifest_version\":3}")},
            {"size", 22}}}}},
        {"finish",
         {{"exit_code", 0},
          {"required_gaps", Json::array()},
          {"optional_gaps", Json::array({"smoke"})}}}};
  }

  void TearDown() override {
    std::error_code error;
    fs::remove_all(dir_, error);
  }

  static Json Row(const fs::path& path, const std::vector<uint8_t>& bytes) {
    return {{"path", Text(path)},
            {"sha256", Sha256(bytes)},
            {"size", bytes.size()}};
  }

  absl::StatusOr<CompiledBuildIdentity> Verify() {
    WriteFile(receipt_, receipt_json_.dump());
    return VerifyProjectBuildReceipt(project_, receipt_);
  }

  void ExpectRefused(std::string_view reason) {
    const auto result = Verify();
    ASSERT_EQ(result.status().code(), absl::StatusCode::kFailedPrecondition)
        << result.status();
    EXPECT_NE(result.status().message().find(reason), std::string_view::npos)
        << result.status();
  }

  fs::path dir_, base_, output_, manifest_, receipt_;
  std::vector<uint8_t> base_bytes_, output_bytes_;
  project::YazeProject project_;
  Json receipt_json_;
};

TEST_F(CompiledBuildReceiptTest, AcceptsCurrentBuildAndBindsOutputBytes) {
  const auto build = Verify();
  ASSERT_TRUE(build.ok()) << build.status();
  EXPECT_EQ(build->state, "completed_with_gaps");
  EXPECT_EQ(build->base_rom_sha256, Sha256(base_bytes_));
  EXPECT_EQ(build->output_rom_sha256, Sha256(output_bytes_));
  EXPECT_EQ(build->output_rom_size, output_bytes_.size());
  EXPECT_EQ(fs::u8path(build->output_rom_path), output_);
  EXPECT_EQ(fs::u8path(build->manifest_path), manifest_);
  EXPECT_EQ(build->receipt_sha256,
            ComputeSourceArtifactSha256(receipt_json_.dump()));
  EXPECT_TRUE(CheckCompiledBuildBytes(*build, output_bytes_.data(),
                                      output_bytes_.size())
                  .ok());
  const auto base =
      CheckCompiledBuildBytes(*build, base_bytes_.data(), base_bytes_.size());
  EXPECT_EQ(base.code(), absl::StatusCode::kFailedPrecondition);
  EXPECT_NE(base.message().find("receipt's output"), std::string_view::npos);
}

TEST_F(CompiledBuildReceiptTest, DetachedCatalogRequiresExactBaseAndManifest) {
  WriteFile(receipt_, receipt_json_.dump());
  auto verify = [&](const auto& bytes, const auto& manifest) {
    return VerifyCatalogBuildReceipt(receipt_, bytes.data(), bytes.size(),
                                     manifest);
  };
  ASSERT_TRUE(verify(base_bytes_, manifest_).ok());
  EXPECT_FALSE(verify(output_bytes_, manifest_).ok());
  EXPECT_FALSE(verify(base_bytes_, dir_ / "stale.json").ok());
  WriteFile(output_, base_bytes_);
  EXPECT_FALSE(verify(base_bytes_, manifest_).ok());
}

TEST_F(CompiledBuildReceiptTest, ManifestIsOptionalProvenance) {
  receipt_json_["artifacts"].erase("manifest");
  const auto build = Verify();
  ASSERT_TRUE(build.ok()) << build.status();
  EXPECT_TRUE(build->manifest_path.empty());
  EXPECT_TRUE(build->manifest_sha256.empty());
}

TEST_F(CompiledBuildReceiptTest, RefusesIncompleteOrFailedBuilds) {
  const Json original = receipt_json_;
  for (const auto& [key, value] : std::vector<std::pair<std::string, Json>>{
           {"state", "failed"}, {"state", "running"}, {"schema_version", 2}}) {
    SCOPED_TRACE(key);
    receipt_json_ = original;
    receipt_json_[key] = value;
    ExpectRefused("incomplete or failed");
  }
  receipt_json_ = original;
  receipt_json_["finish"]["exit_code"] = 1;
  ExpectRefused("incomplete or failed");
  receipt_json_ = original;
  receipt_json_["finish"]["required_gaps"] = Json::array({"assemble"});
  ExpectRefused("incomplete or failed");
}

TEST_F(CompiledBuildReceiptTest, RefusesReceiptFromAnotherProject) {
  const Json original = receipt_json_;
  receipt_json_["root"] = Text(dir_ / "other");
  ExpectRefused("another code folder");

  // A base ROM whose bytes are not the project ROM's, wherever it lives.
  receipt_json_ = original;
  auto other_bytes = base_bytes_;
  other_bytes[0x200] ^= 1;
  const auto other_rom = dir_ / "other.sfc";
  WriteFile(other_rom, other_bytes);
  receipt_json_["base_rom"] = Row(other_rom, other_bytes);
  ExpectRefused("not the project ROM");
}

// A normal Build stages a copy of the project ROM, compiles into its own
// folder and publishes the cartridge to the build target (or an agent copies
// it out). The receipt keeps the staging paths; the bytes are what matter.
class MovedCartridgeReceiptTest : public CompiledBuildReceiptTest {
 protected:
  void SetUp() override {
    CompiledBuildReceiptTest::SetUp();
    staged_base_ = dir_ / "stage" / "rom";
    staged_output_ = dir_ / "stage" / "out" / "oos168x.sfc";
    WriteFile(staged_base_, base_bytes_);
    WriteFile(staged_output_, output_bytes_);
    receipt_json_["base_rom"] = Row(staged_base_, base_bytes_);
    receipt_json_["artifacts"]["output_rom"] =
        Row(staged_output_, output_bytes_);
    fs::remove(output_);  // Nothing at the project build target yet.
  }

  void PruneStage() {
    fs::remove(staged_base_);
    fs::remove(staged_output_);
  }

  fs::path staged_base_, staged_output_;
};

TEST_F(MovedCartridgeReceiptTest, AcceptsCartridgeCopiedOutOfTheBuildFolder) {
  // Row 593 shape: the receipt's output stays where the build wrote it and the
  // project's build target names another file.
  const auto cart = dir_ / "review" / "cart.sfc";
  WriteFile(cart, output_bytes_);
  const auto build = Verify();
  ASSERT_TRUE(build.ok()) << build.status();
  EXPECT_EQ(fs::u8path(build->base_rom_path), base_);
  EXPECT_EQ(fs::u8path(build->output_rom_path), staged_output_);
  EXPECT_EQ(build->output_rom_sha256, Sha256(output_bytes_));
  EXPECT_TRUE(CheckCompiledBuildBytes(*build, output_bytes_.data(),
                                      output_bytes_.size())
                  .ok());
}

TEST_F(MovedCartridgeReceiptTest, AcceptsCartridgePublishedToTheBuildTarget) {
  // The build folder was pruned; the build target holds the same bytes.
  WriteFile(output_, output_bytes_);
  PruneStage();
  const auto build = Verify();
  ASSERT_TRUE(build.ok()) << build.status();
  EXPECT_EQ(fs::u8path(build->base_rom_path), base_);
  EXPECT_EQ(fs::u8path(build->output_rom_path), output_);
}

TEST_F(MovedCartridgeReceiptTest, RefusesMovedCartridgeWithDifferentBytes) {
  auto later = output_bytes_;
  later[0x100] ^= 1;
  WriteFile(output_, later);  // A later Build replaced the target.
  PruneStage();
  ExpectRefused("superseded by a later Build");
}

TEST_F(MovedCartridgeReceiptTest, RefusesSupersededCartEvenWithAMatchingCopy) {
  // Build A's cart survives in its staging folder and as a saved copy, but
  // Build B has since replaced the project build target.
  auto later = output_bytes_;
  later[0x100] ^= 1;
  WriteFile(output_, later);
  ExpectRefused("superseded by a later Build");
  const auto loaded = VerifyProjectBuildReceipt(
      project_, receipt_, output_bytes_.data(), output_bytes_.size());
  ASSERT_EQ(loaded.status().code(), absl::StatusCode::kFailedPrecondition);
  EXPECT_NE(loaded.status().message().find("superseded by a later Build"),
            std::string_view::npos)
      << loaded.status();
}

TEST_F(MovedCartridgeReceiptTest, RefusesAnImplausibleRecordedByteCount) {
  receipt_json_["artifacts"]["output_rom"]["size"] = 1ULL << 40;
  ExpectRefused("byte count is too large");
}

TEST_F(MovedCartridgeReceiptTest, RefusesStagedBaseThatIsNotTheProjectRom) {
  // The project ROM was saved after the Build: the staged copy no longer
  // matches it, so the receipt describes another base.
  auto saved = base_bytes_;
  saved[0x300] ^= 1;
  WriteFile(base_, saved);
  project_.rom_metadata.expected_hash.clear();
  ExpectRefused("not the project ROM");
}

TEST_F(MovedCartridgeReceiptTest, LoadedCartridgeIsTheOnlyCopy) {
  // The cartridge was moved somewhere else and only the loaded bytes remain.
  PruneStage();
  ExpectRefused("output ROM changed since the build");
  WriteFile(receipt_, receipt_json_.dump());
  const auto build = VerifyProjectBuildReceipt(
      project_, receipt_, output_bytes_.data(), output_bytes_.size());
  ASSERT_TRUE(build.ok()) << build.status();
  EXPECT_TRUE(build->output_rom_path.empty());
  EXPECT_TRUE(CheckCompiledBuildBytes(*build, output_bytes_.data(),
                                      output_bytes_.size())
                  .ok());

  auto other = output_bytes_;
  other[0x100] ^= 1;
  const auto refused =
      VerifyProjectBuildReceipt(project_, receipt_, other.data(), other.size());
  ASSERT_EQ(refused.status().code(), absl::StatusCode::kFailedPrecondition);
  EXPECT_NE(refused.status().message().find("loaded ROM is not the receipt's"),
            std::string_view::npos)
      << refused.status();
  const auto base = VerifyProjectBuildReceipt(
      project_, receipt_, base_bytes_.data(), base_bytes_.size());
  EXPECT_EQ(base.status().code(), absl::StatusCode::kFailedPrecondition);
}

TEST_F(CompiledBuildReceiptTest, RefusesArtifactsChangedSinceTheBuild) {
  auto changed = output_bytes_;
  changed[0x100] ^= 1;
  WriteFile(output_, changed);
  ExpectRefused("output ROM changed since the build");

  WriteFile(output_, output_bytes_);
  WriteFile(base_, output_bytes_);
  ExpectRefused("base ROM changed since the build");

  WriteFile(base_, base_bytes_);
  WriteFile(manifest_, std::string_view("{\"manifest_version\":4}"));
  ExpectRefused("output manifest changed since the build");

  WriteFile(manifest_, std::string_view("{\"manifest_version\":3}"));
  receipt_json_["artifacts"]["output_rom"]["size"] = 0x4000;
  // No file holds the recorded byte count, wherever it lives.
  ExpectRefused("output ROM changed since the build");
}

TEST_F(CompiledBuildReceiptTest, KeepsTheAuthoringIdentityGuard) {
  project_.rom_metadata.expected_hash = std::string(40, '0');
  ExpectRefused("expected ROM identity");
}

TEST_F(CompiledBuildReceiptTest, RefusesAnOutputThatAliasesTheBaseRom) {
  receipt_json_["artifacts"]["output_rom"] = Row(base_, base_bytes_);
  project_.build_target = Text(base_);
  ExpectRefused("aliases the base ROM");
}

TEST_F(CompiledBuildReceiptTest, RefusesMalformedReceiptsAndProjects) {
  receipt_json_.erase("finish");
  ExpectRefused("malformed receipt");

  receipt_json_ = Json::array();
  ExpectRefused("JSON object");

  WriteFile(receipt_, std::string_view("{not json"));
  const auto parse = VerifyProjectBuildReceipt(project_, receipt_);
  EXPECT_EQ(parse.status().code(), absl::StatusCode::kFailedPrecondition);

  const auto missing = VerifyProjectBuildReceipt(project_, dir_ / "none.json");
  EXPECT_EQ(missing.status().code(), absl::StatusCode::kFailedPrecondition);

  project_.build_target.clear();
  ExpectRefused("build target");
}

}  // namespace
}  // namespace yaze::core
