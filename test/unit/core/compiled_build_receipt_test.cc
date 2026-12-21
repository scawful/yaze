#include "core/compiled_build_receipt.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <string>
#include <string_view>
#include <vector>

#include "core/compiled_overworld_graphics.h"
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

// Dev Build keeps the source snapshot and the native Save it compiled.
// The entry point still receives the ordinary project and published receipt.
class PublishedBuildReceiptTest : public CompiledBuildReceiptTest {
 protected:
  void SetUp() override {
    CompiledBuildReceiptTest::SetUp();
    bundle_ = dir_ / "Example.yazeproj";
    stage_ = bundle_ / ".workspace" / "dev-builds" / "compiler-example";
    const auto compiler = stage_ / "source-native";
    const auto published = bundle_ / "source-native" / "Roms";
    descriptor_ = bundle_ / "project.yaze";
    save_ = bundle_ / "project.yaze.native-save.json";
    compiled_ = compiler / "Roms" / output_.filename();
    base_ = bundle_ / "work.sfc";
    output_ = published / output_.filename();
    receipt_ = published / receipt_.filename();
    manifest_ = compiler / "Roms" / manifest_.filename();
    project_.filepath = Text(descriptor_);
    project_.code_folder = "compiler-source";
    project_.rom_filename = "work.sfc";
    project_.build_target = "source-native/Roms/oos168x.sfc";
    project_.hack_manifest_file = "source-native/Roms/hack_manifest.json";
    fs::create_directories(bundle_ / project_.code_folder);
    const std::vector<uint8_t> descriptor{'y', 'a', 'z', 'e'};
    WriteFile(descriptor_, descriptor);
    WriteFile(base_, base_bytes_);
    WriteFile(stage_ / "rom", base_bytes_);
    WriteFile(stage_ / ".published", std::string_view(""));
    WriteFile(output_, output_bytes_);
    WriteFile(compiled_, output_bytes_);
    WriteFile(manifest_, std::string_view("{\"manifest_version\":3}"));
    WriteFile(published / "hack_manifest.json",
              std::string_view("{\"manifest_version\":3}"));
    receipt_json_["root"] = Text(compiler);
    receipt_json_["base_rom"] = Row(stage_ / "rom", base_bytes_);
    receipt_json_["artifacts"]["output_rom"] = Row(compiled_, output_bytes_);
    receipt_json_["artifacts"]["manifest"]["path"] = Text(manifest_);
    WriteFile(receipt_, receipt_json_.dump());
    WriteFile(compiled_.parent_path() / receipt_.filename(),
              receipt_json_.dump());
    save_json_ = {
        {"kind", "yaze.native_save.v1"},
        {"bindings_complete", true},
        {"receipt_path", Text(save_)},
        {"artifacts", Json::array({{{"role", "project"},
                                    {"path", Text(descriptor_)},
                                    {"bytes", descriptor.size()},
                                    {"sha256", Sha256(descriptor)}},
                                   {{"role", "rom"},
                                    {"path", Text(base_)},
                                    {"bytes", base_bytes_.size()},
                                    {"sha256", Sha256(base_bytes_)}}})}};
    WriteSave();
  }

  void WriteSave() {
    WriteFile(save_, save_json_.dump());
    WriteFile(stage_ / save_.filename(), save_json_.dump());
  }

  auto ReadPublished() {
    return VerifyProjectBuildReceipt(
        project_, receipt_, output_bytes_.data(), output_bytes_.size(),
        BuildReceiptRoot::kProjectOrPublishedSnapshot);
  }

  fs::path bundle_, stage_, descriptor_, save_, compiled_;
  Json save_json_;
};

TEST_F(PublishedBuildReceiptTest, RequiresOptInAndBothReceipts) {
  EXPECT_FALSE(VerifyProjectBuildReceipt(project_, receipt_).ok());
  const auto result = ReadPublished();
  ASSERT_TRUE(result.ok()) << result.status();
  EXPECT_EQ(result->native_save_sha256,
            ComputeSourceArtifactSha256(save_json_.dump()));
  EXPECT_EQ(result->output_rom_path, Text(output_));
  EXPECT_EQ(result->base_rom_path, Text(base_));
  WriteFile(receipt_, receipt_json_.dump(2));
  EXPECT_FALSE(ReadPublished().ok());
  WriteFile(receipt_, receipt_json_.dump());
  WriteFile(stage_ / save_.filename(), save_json_.dump(2));
  EXPECT_FALSE(ReadPublished().ok());
  WriteSave();
  fs::remove(stage_ / ".published");
  EXPECT_FALSE(ReadPublished().ok());
}

TEST_F(PublishedBuildReceiptTest, RefusesStaleOrForeignNativeSave) {
  WriteFile(descriptor_, std::string_view("other"));
  EXPECT_FALSE(ReadPublished().ok());
  WriteFile(descriptor_, std::string_view("yaze"));
  const auto saved = save_json_;
  save_json_["artifacts"].push_back(saved.at("artifacts").at(0));
  WriteSave();
  EXPECT_FALSE(ReadPublished().ok());
  save_json_ = saved;
  save_json_["receipt_path"] = Text(dir_ / "another.native-save.json");
  WriteSave();
  EXPECT_FALSE(ReadPublished().ok());
  save_json_ = saved;
  save_json_["bindings_complete"] = false;
  WriteSave();
  EXPECT_FALSE(ReadPublished().ok());
  save_json_ = saved;
  save_json_["artifacts"].erase(0);
  WriteSave();
  EXPECT_FALSE(ReadPublished().ok());
}

TEST_F(PublishedBuildReceiptTest,
       RefusesChangedInputsEvenWithAValidLoadedCopy) {
  for (const auto& path : {output_, compiled_, base_, stage_ / "rom", manifest_,
                           output_.parent_path() / "hack_manifest.json"}) {
    SCOPED_TRACE(Text(path));
    ASSERT_TRUE(ReadPublished().ok());
    const auto backup = path.parent_path() / "original";
    fs::rename(path, backup);
    WriteFile(path, std::string_view("stale"));
    EXPECT_FALSE(ReadPublished().ok());
    fs::remove(path);
    fs::rename(backup, path);
  }
}

TEST_F(PublishedBuildReceiptTest,
       RefusesAnotherProjectsReceiptWithIdenticalBytes) {
  const auto other = dir_ / "Other.yazeproj";
  fs::copy(bundle_, other, fs::copy_options::recursive);
  project_.filepath = Text(other / "project.yaze");
  receipt_ = other / "source-native" / "Roms" / receipt_.filename();
  EXPECT_FALSE(ReadPublished().ok());
}

// The split Mac compiler rewrites two dialogue paths in the manifest it
// publishes. The receipt keeps naming the retained compiler manifest.
class RewrittenManifestReceiptTest : public PublishedBuildReceiptTest {
 protected:
  void SetUp() override {
    PublishedBuildReceiptTest::SetUp();
    published_manifest_ = output_.parent_path() / "hack_manifest.json";
    snapshot_dir_ = stage_ / "source-native" / "Core";
    project_dir_ = bundle_ / "compiler-source" / "Core";
    for (const auto& dir : {snapshot_dir_, project_dir_}) {
      WriteFile(dir / "messages.json", std::string_view("bundle bytes"));
      WriteFile(dir / "messages.asm", std::string_view("asm bytes"));
    }
    retained_ = Json::parse(R"({
      "manifest_version": 3,
      "graphics": {"pages": [1, 2, 3], "scale": 1},
      "messages": {"source": {
        "canonical_bundle_path": "source-native/Core/messages.json",
        "generated_asm_include_path": "source-native/Core/messages.asm",
        "count": 2}}})");
    published_ = retained_;
    published_["messages"]["source"]["canonical_bundle_path"] =
        "compiler-source/Core/messages.json";
    published_["messages"]["source"]["generated_asm_include_path"] =
        "compiler-source/Core/messages.asm";
    Commit(retained_.dump(2) + "\n", published_.dump(2) + "\n");
  }

  // Retained bytes are what the receipt records. Published bytes are free.
  void Commit(const std::string& retained, const std::string& published) {
    WriteFile(manifest_, retained);
    WriteFile(published_manifest_, published);
    receipt_json_["artifacts"]["manifest"]["sha256"] =
        ComputeSourceArtifactSha256(retained);
    receipt_json_["artifacts"]["manifest"]["size"] = retained.size();
    WriteFile(receipt_, receipt_json_.dump());
    WriteFile(stage_ / "source-native" / "Roms" / receipt_.filename(),
              receipt_json_.dump());
  }
  void CommitPublished() {
    Commit(retained_.dump(2) + "\n", published_.dump(2));
  }

  fs::path published_manifest_, snapshot_dir_, project_dir_;
  Json retained_, published_;
};

TEST_F(RewrittenManifestReceiptTest, AcceptsOnlyTheRecordedTwoPathRewrite) {
  EXPECT_NE(fs::file_size(manifest_), fs::file_size(published_manifest_));
  const auto result = ReadPublished();
  ASSERT_TRUE(result.ok()) << result.status();
  EXPECT_EQ(result->receipt_sha256,
            ComputeSourceArtifactSha256(receipt_json_.dump()));
  EXPECT_EQ(fs::u8path(result->manifest_path), manifest_);
  const auto& inputs = result->publication_inputs;
  for (const auto& dir : {snapshot_dir_, project_dir_}) {
    for (const auto* name : {"messages.json", "messages.asm"}) {
      EXPECT_NE(std::find(inputs.begin(), inputs.end(), Text(dir / name)),
                inputs.end())
          << Text(dir / name);
    }
  }
  EXPECT_NE(std::find(inputs.begin(), inputs.end(), Text(published_manifest_)),
            inputs.end());
}

TEST_F(RewrittenManifestReceiptTest, ExactPublicationStaysOnTheFastPath) {
  // No dialogue files are consulted when the bytes already match.
  fs::remove(snapshot_dir_ / "messages.json");
  fs::remove(project_dir_ / "messages.json");
  Commit(retained_.dump(2) + "\n", retained_.dump(2) + "\n");
  EXPECT_TRUE(ReadPublished().ok());
}

TEST_F(RewrittenManifestReceiptTest, RefusesAnyOtherManifestChange) {
  const auto refused = [&](const char* what) {
    SCOPED_TRACE(what);
    CommitPublished();
    const auto result = ReadPublished();
    EXPECT_FALSE(result.ok());
    if (!result.ok()) {
      EXPECT_NE(result.status().message().find("published manifest"),
                std::string_view::npos)
          << result.status();
    }
  };
  const Json good = published_;
  published_["graphics"]["pages"] = Json::array({1, 2, 4});
  refused("graphics edited after Build");
  published_ = good;
  published_["graphics"]["scale"] = 1.0;
  refused("number spelling changed");
  published_ = good;
  published_["extra"] = true;
  refused("added field");
  published_ = good;
  published_["messages"]["source"]["count"] = 3;
  refused("sibling dialogue field edited");
  published_ = good;
  published_.erase("graphics");
  refused("removed field");
  published_ = good;
  published_["messages"]["source"]["canonical_bundle_path"] =
      "other-folder/Core/messages.json";
  refused("rewritten to another folder");
  published_ = good;
  published_["messages"]["source"]["canonical_bundle_path"] =
      "source-native/Core/messages.json";
  refused("only one path rewritten");
  published_ = good;
  published_["messages"]["source"]["generated_asm_include_path"] =
      "compiler-source/Core/../Core/messages.asm";
  refused("unnormalized rewrite");
  published_ = good;
  CommitPublished();
  ASSERT_TRUE(ReadPublished().ok());
}

TEST_F(RewrittenManifestReceiptTest, RefusesDuplicateKeysAndMalformedBytes) {
  const std::string retained = retained_.dump(2) + "\n";
  std::string published = published_.dump(2);
  published.insert(published.find('{') + 1, "\"manifest_version\": 3,");
  Commit(retained, published);
  EXPECT_FALSE(ReadPublished().ok());
  Commit(retained, "{\"manifest_version\": 3");
  EXPECT_FALSE(ReadPublished().ok());
  Commit(retained, "");
  EXPECT_FALSE(ReadPublished().ok());
  // A duplicate in the retained manifest is refused too, even with the
  // receipt hashing those exact bytes.
  std::string doubled = retained_.dump(2);
  doubled.insert(doubled.find('{') + 1, "\"graphics\": {},");
  Commit(doubled, published_.dump(2));
  EXPECT_FALSE(ReadPublished().ok());
}

TEST_F(RewrittenManifestReceiptTest,
       VerifiesReboundCartTableWithOrWithoutDialogue) {
  const fs::path rel = "Sprites/Objects/data/minecart_tracks.asm";
  const auto old_file = snapshot_dir_.parent_path() / rel;
  const auto new_file = project_dir_.parent_path() / rel;
  for (const auto& file : {old_file, new_file}) {
    WriteFile(file, std::string_view("cart bytes"));
  }
  retained_["minecart_tracks"]["source"] =
      Json{{"format", "yaze-minecart-track-table"},
           {"version", 1},
           {"path", Text(fs::path("source-native") / rel)}};
  auto& tracks = published_["minecart_tracks"];
  tracks = retained_.at("minecart_tracks");
  CommitPublished();
  ASSERT_TRUE(ReadPublished().ok());  // Legacy dialogue-only publication.
  tracks["source"]["path"] = Text(fs::path("compiler-source") / rel);
  for (bool dialogue : {true, false}) {
    if (!dialogue) {
      retained_.erase("messages");
      published_.erase("messages");
    }
    CommitPublished();
    const auto result = ReadPublished();
    ASSERT_TRUE(result.ok()) << result.status();
    const auto& inputs = result->publication_inputs;
    for (const auto& file : {old_file, new_file}) {
      EXPECT_NE(std::find(inputs.begin(), inputs.end(), Text(file)),
                inputs.end());
      WriteFile(file, std::string_view("late edits"));
      EXPECT_FALSE(ReadPublished().ok());
      WriteFile(file, std::string_view("cart bytes"));
      ASSERT_TRUE(ReadPublished().ok());
    }
    const auto good = tracks;
    tracks["source"]["path"] = "compiler-source/Core/messages.asm";
    CommitPublished();
    EXPECT_FALSE(ReadPublished().ok());
    tracks = good;
    published_["graphics"]["scale"] = 1.0;
    CommitPublished();
    EXPECT_FALSE(ReadPublished().ok());
    published_["graphics"]["scale"] = 1;
  }
  for (const auto& version : {Json(1.0), Json(2)}) {
    tracks["source"]["version"] = version;
    retained_["minecart_tracks"]["source"]["version"] = version;
    CommitPublished();
    EXPECT_FALSE(ReadPublished().ok());
  }
}

TEST_F(RewrittenManifestReceiptTest, RecoversOnlyMissingSessionCartAfterBuild) {
  const fs::path rel = "Sprites/Objects/data/minecart_tracks.asm";
  const auto original = Text(fs::path("source-native") / rel);
  const auto updated = Text(fs::path("compiler-source") / rel);
  const auto old_file = snapshot_dir_.parent_path() / rel;
  const auto new_file = project_dir_.parent_path() / rel;
  for (const auto& file : {old_file, new_file})
    WriteFile(file, std::string_view("cart bytes"));
  retained_ = Json{{"manifest_version", 3}};
  retained_["minecart_tracks"]["source"] =
      Json{{"format", "yaze-minecart-track-table"},
           {"version", 1},
           {"path", original}};
  published_ = retained_;
  published_["minecart_tracks"]["source"]["path"] = updated;
  CommitPublished();
  auto initial = retained_;
  initial["hack_name"] = "active";
  ASSERT_TRUE(project_.hack_manifest.LoadFromString(initial.dump()).ok());
  auto session = project_;
  initial["hack_name"] = "session";
  ASSERT_TRUE(session.hack_manifest.LoadFromString(initial.dump()).ok());
  const auto sha = Sha256(output_bytes_);
  auto refresh = [&](bool draft, const std::string& completed) {
    return HackManifest::RefreshPublishedCartBinding(project_, session,
                                                     completed, draft);
  };
  auto expect = [&](const std::string& path) {
    for (const auto* p : {&project_, &session}) {
      const auto& src = p->hack_manifest.minecart_track_layout().source;
      ASSERT_TRUE(src);
      EXPECT_EQ(src->path, path);
    }
    EXPECT_EQ(project_.hack_manifest.hack_name(), "active");
    EXPECT_EQ(session.hack_manifest.hack_name(), "session");
  };
  EXPECT_FALSE(refresh(true, sha).ok());
  expect(original);
  EXPECT_FALSE(refresh(false, Sha256(base_bytes_)).ok());
  expect(original);
  session.filepath += ".other";
  EXPECT_FALSE(refresh(false, sha).ok());
  session.filepath = project_.filepath;
  expect(original);
  WriteFile(new_file, std::string_view("late edits"));
  EXPECT_FALSE(refresh(false, sha).ok());
  expect(original);
  WriteFile(new_file, std::string_view("cart bytes"));
  const auto ok = refresh(false, sha);
  ASSERT_TRUE(ok.ok()) << ok;
  expect(updated);
  EXPECT_TRUE(refresh(false, sha).ok());
  expect(updated);
  ASSERT_TRUE(project_.hack_manifest.LoadFromString(initial.dump()).ok());
  session = project_;
  WriteFile(bundle_ / original, std::string_view("independent source"));
  ASSERT_TRUE(refresh(false, sha).ok());
  EXPECT_EQ(project_.hack_manifest.minecart_track_layout().source->path,
            original);
  EXPECT_EQ(session.hack_manifest.minecart_track_layout().source->path,
            original);
}

TEST_F(RewrittenManifestReceiptTest, RequiresIdenticalDialogueInBothFolders) {
  ASSERT_TRUE(ReadPublished().ok());
  for (const auto& dir : {snapshot_dir_, project_dir_}) {
    SCOPED_TRACE(Text(dir));
    const auto file = dir / "messages.asm";
    WriteFile(file, std::string_view("late edit"));
    EXPECT_FALSE(ReadPublished().ok());
    WriteFile(file, std::string_view("asm bytes"));
    EXPECT_TRUE(ReadPublished().ok());
    fs::remove(file);
    EXPECT_FALSE(ReadPublished().ok());
    WriteFile(file, std::string_view("asm bytes"));
  }
  // A redirected copy is not the project's file.
  const auto link = project_dir_ / "messages.json";
  fs::remove(link);
  std::error_code error;
  fs::create_symlink(snapshot_dir_ / "messages.json", link, error);
  if (!error) {
    EXPECT_FALSE(ReadPublished().ok());
  }
}

TEST_F(RewrittenManifestReceiptTest, RefusesRecordedPathsThatEscape) {
  const auto escape = [&](const char* configured) {
    SCOPED_TRACE(configured);
    auto retained = retained_;
    retained["messages"]["source"]["canonical_bundle_path"] = configured;
    auto published = retained;
    published["messages"]["source"]["generated_asm_include_path"] =
        "compiler-source/Core/messages.asm";
    published["messages"]["source"]["canonical_bundle_path"] =
        std::string("compiler-source/") +
        std::string(configured).substr(std::string("source-native/").size());
    Commit(retained.dump(2) + "\n", published.dump(2) + "\n");
    EXPECT_FALSE(ReadPublished().ok());
  };
  WriteFile(bundle_ / "outside.json", std::string_view("bundle bytes"));
  WriteFile(stage_ / "outside.json", std::string_view("bundle bytes"));
  escape("source-native/../../outside.json");
  escape("source-native/./Core/messages.json");
  escape("source-native//Core/messages.json");
  for (const char* configured :
       {"/etc/hosts", "Core/messages.json", "source-native", ""}) {
    SCOPED_TRACE(configured);
    auto retained = retained_;
    retained["messages"]["source"]["canonical_bundle_path"] = configured;
    Commit(retained.dump(2) + "\n", published_.dump(2) + "\n");
    EXPECT_FALSE(ReadPublished().ok());
  }
}

TEST_F(RewrittenManifestReceiptTest, RefusesRetainedManifestEditedAfterBuild) {
  ASSERT_TRUE(ReadPublished().ok());
  WriteFile(manifest_, std::string_view("{\"manifest_version\":3}"));
  EXPECT_FALSE(ReadPublished().ok());
}

// Minimal bank-local v1 layout with two pages, one static character,
// one animated character and a host-specific background.
class CompiledOverworldGraphicsTest : public ::testing::Test {
 protected:
  void SetUp() override {
    data_.resize(0x8000);
    for (int i : {0, 8}) {
      const int page = 0x100 + i * 8;
      Put(page, {0x00, 0x96, 0x00, 0x00, static_cast<uint8_t>(0x97 + i / 8), 0,
                 7, 1});
      Put(0x400 + i * 11, {0x00, 0x94, 0, 0, 0x94, 0, 0, 0x94, 0, 32, 0});
      Put(0xD00 + i * 3, {0x00, 0x93, 0});
      Put(0xE00 + (0x80 + i) * 2, {0x00, 0x90});
    }
    Put(0x800, {0x00, 0x99, 0, 0, 0x9A, 0, 7, 1});
    Put(0x1000, {1, 0, 0x16, 0x90, 1, 3});
    Put(0x100D, {1, 0, 0x1D, 0x90});
    Put(0x1016, {0x00, 0x92, 0, 0x00, 0x20, 32, 0});
    data_[0x1200] = 0x80;
    data_[0x1302] = 0x1F;
    data_[0x1401] = 0x80;
    data_[0x1601] = 1;
    data_[0x1681] = 1;
    Put(0x1708, {0x00, 0x40});  // Character zero is valid, flipped.
    Put(0x1808, {0xC0, 0x01});  // First animated character.
    data_[0x1901] = 1;
    data_[0x1982] = 1;
    Put(0x1A08, {0x00, 0x20});
  }

  void Put(int at, std::initializer_list<uint8_t> values) {
    std::copy(values.begin(), values.end(), data_.begin() + at);
  }

  ResidentGraphicsTables tables_{0x8100, 0x8400, 0x8800, 0x8D00, 0x8E00, {}};
  std::vector<uint8_t> data_;
};

TEST_F(CompiledOverworldGraphicsTest, ResolvesEachPhysicalPageAndOverlay) {
  const auto before = data_;
  const auto loaded = DecodeCompiledOverworldGraphics(data_, tables_, 0x88);
  ASSERT_TRUE(loaded.ok()) << loaded.status();
  EXPECT_EQ(loaded->pages, (std::vector<int>{0x80, 0x88}));
  EXPECT_EQ(loaded->static_characters, 1);
  EXPECT_EQ(loaded->animation_characters, 1);
  EXPECT_EQ(loaded->overlay_pages, 1);
  EXPECT_TRUE(loaded->terrain_rows.contains(0x21));
  EXPECT_FALSE(loaded->terrain_rows.contains(0x22));
  const auto first = DecodeCompiledOverworldGraphics(data_, tables_, 0x80);
  ASSERT_TRUE(first.ok()) << first.status();
  EXPECT_TRUE(first->terrain_rows.contains(0x21));
  EXPECT_FALSE(first->terrain_rows.contains(0x22));  // Background only.
  EXPECT_EQ(loaded->characters.at(0x80).at(0)[0], 1);
  EXPECT_EQ(loaded->characters.at(0x88).at(448)[0], 2);
  const auto& top = loaded->display.at(0x80);
  const auto& bottom = loaded->display.at(0x88);
  EXPECT_EQ(top.bg_palette_words.value()[1], 31);
  EXPECT_EQ(top.display_words.at(0x21)[0], 0x4000);
  EXPECT_EQ(bottom.display_words.at(0x21)[0], 0x1C0);
  EXPECT_EQ(top.display_words.at(0x22)[0], 0x2000);
  EXPECT_FALSE(bottom.display_words.contains(0x22));
  EXPECT_EQ(data_, before);
}

TEST_F(CompiledOverworldGraphicsTest,
       AcceptsSplitSharedTransfersWithUniqueSlots) {
  // Identical source data may be shared across multiple destinations. Oracle's
  // deduplicator emits both nine- and eleven-run profiles in a single Build.
  for (const int count : {9, 11}) {
    const auto n = static_cast<uint8_t>(count);
    Put(0x1000, {n, 0});
    Put(0x100D, {n, 0, static_cast<uint8_t>(0x16 + count * 7), 0x90});
    for (int i = 0; i < count; ++i) {
      Put(0x1016 + i * 7,
          {0, 0x92, 0, static_cast<uint8_t>(i * 16), 0x20, 32, 0});
    }
    const auto before = data_;
    const auto loaded = DecodeCompiledOverworldGraphics(data_, tables_, 0x88);
    ASSERT_TRUE(loaded.ok()) << loaded.status();
    EXPECT_EQ(loaded->static_characters, count);
    EXPECT_EQ(loaded->characters.at(0x80).at(count - 1)[0], 1);
    EXPECT_EQ(loaded->characters.at(0x88).at(448)[0], 2);
    EXPECT_EQ(before, data_);
    // A late overlap must still reject the entire transfer profile.
    Put(0x1016 + (count - 1) * 7 + 3, {0, 0x20});
    EXPECT_FALSE(DecodeCompiledOverworldGraphics(data_, tables_, 0x88).ok());
  }
}

TEST_F(CompiledOverworldGraphicsTest, NoTransferOnOrdinaryPages) {
  for (int page : {0x4D, 0x8E, 0x8F}) {
    const auto loaded = DecodeCompiledOverworldGraphics(data_, tables_, page);
    ASSERT_TRUE(loaded.ok()) << loaded.status();
    EXPECT_TRUE(loaded->pages.empty());
    EXPECT_TRUE(loaded->characters.empty());
  }
}

TEST_F(CompiledOverworldGraphicsTest, RejectsUnboundOrConflictingResources) {
  const auto original = data_;
  const auto expect_invalid = [&](int offset,
                                  std::initializer_list<uint8_t> bytes) {
    data_ = original;
    Put(offset, bytes);
    EXPECT_FALSE(DecodeCompiledOverworldGraphics(data_, tables_, 0x80).ok())
        << offset;
  };
  expect_invalid(0x100, {0xFE, 0xFF, 0});   // Index crosses a bank.
  expect_invalid(0x1016, {0, 0x90, 0x7E});  // RAM is not cartridge data.
  expect_invalid(0x1019, {0, 0x3C});        // Static transfer into animation.
  expect_invalid(0x101B, {0, 0});           // Empty transfer.
  expect_invalid(0x100D, {2, 0});           // Different staging count.
  expect_invalid(0x1681, {2});              // Unknown Tile16 row.
  expect_invalid(0x1708, {0x1F});           // Missing character.
  expect_invalid(0x1303, {0x80});           // Palette word outside BGR555.
  expect_invalid(0x1981, {1});  // Same key as terrain, different drawing.
  expect_invalid(0x806, {9});   // Overlay belongs to a different area.
}

TEST_F(CompiledBuildReceiptTest, RequiresReceiptSymbolsForResidentDirectories) {
  const auto symbols = output_.parent_path() / "fixture.sym";
  const std::string text =
      "[labels]\nCC:9000 LyraResidentPageDirectory\n"
      "CC:9200 LyraResidentPageDirectory_End\n"
      "CC:9200 LyraResidentAnimationDirectory\n"
      "CC:94C0 LyraResidentAnimationDirectory_End\n"
      "CC:94C0 LyraResidentOverlayDirectory\n"
      "CC:98C0 LyraResidentOverlayDirectory_End\n"
      "D5:F460 SharedGraphicsParentProfiles\n"
      "FE:8000 SpecialOverworldPaletteDirectory\n"
      "FE:80C0 SpecialOverworldPaletteDirectory_End\n";
  WriteFile(symbols, text);
  const auto absent = Verify();
  ASSERT_TRUE(absent.ok()) << absent.status();
  const auto unbound = ReadResidentGraphicsTables(*absent);
  ASSERT_TRUE(unbound.ok()) << unbound.status();
  EXPECT_EQ(unbound->pages, 0u);

  receipt_json_["artifacts"]["symbols"] = {
      {"path", Text(symbols)},
      {"size", text.size()},
      {"sha256", ComputeSourceArtifactSha256(text)}};
  const auto verified = Verify();
  ASSERT_TRUE(verified.ok()) << verified.status();
  const auto tables = ReadResidentGraphicsTables(*verified);
  ASSERT_TRUE(tables.ok()) << tables.status();
  EXPECT_EQ(tables->pages, 0xCC9000u);
  EXPECT_EQ(tables->transfers, 0xD5F460u);
  EXPECT_EQ(tables->symbols_sha256, ComputeSourceArtifactSha256(text));
  auto changed = text;
  changed.replace(changed.find("9000"), 4, "9001");
  WriteFile(symbols, changed);
  EXPECT_FALSE(ReadResidentGraphicsTables(*verified).ok());
  receipt_json_["artifacts"]["symbols"]["sha256"] =
      ComputeSourceArtifactSha256(changed);
  const auto shifted = Verify();
  ASSERT_TRUE(shifted.ok()) << shifted.status();
  EXPECT_FALSE(ReadResidentGraphicsTables(*verified).ok());
  EXPECT_FALSE(ReadResidentGraphicsTables(*shifted).ok());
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
