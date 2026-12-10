#include "core/gfx_sheet_source.h"

#include <array>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>
#include <vector>

#include "app/gfx/types/snes_tile.h"
#include "core/gfx_sheet_policy_adapter.h"
#include "core/project.h"
#include "core/source_artifact_publisher.h"
#include "gtest/gtest.h"
#include "nlohmann/json.hpp"
#include "util/indexed_png.h"

namespace yaze::core {
namespace {
namespace fs = std::filesystem;
using Json = nlohmann::json;
void Write(const fs::path& path, const std::string& text) {
  std::ofstream output(path, std::ios::binary);
  output << text;
  ASSERT_TRUE(output.good());
}
std::string Read(const fs::path& path) {
  std::ifstream input(path, std::ios::binary);
  return {std::istreambuf_iterator<char>(input), {}};
}
class GfxSheetSourceTest : public testing::Test {
 protected:
  void SetUp() override {
    root = fs::temp_directory_path() /
           ("yaze-source-sheets-" +
            std::to_string(
                std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(root / "Data/graphics");
    project.filepath = (root / "source.yaze").string();
    project.code_folder = root.string();
    project.name = "Explicit source fixture";
    project.graphics_sheets.source_spec =
        "Data/graphics/source_sprite_sheets.json";
    pixels.assign(4096, 0);
    pixels[0] = 2;
    pixels[136] = 5;
    spec = {{"schema_version", 2},
            {"start", "0x40D000"},
            {"capacity", "0x3000"},
            {"encoding", "lz2"},
            {"sheets", Json::array()}};
    for (int id : {0xDF, 0xFE}) {
      const auto name = std::to_string(id) + ".txt";
      Write(root / "Data/graphics" / name, GfxSheetSource::EncodeText(pixels));
      spec["sheets"].push_back(
          {{"global_sheet", id},
           {"source", name},
           {"decoded_sha256", GfxSheetSource::DecodedSha256(pixels)},
           {"why", "Existing declared source fixture"}});
    }
    for (int id : {0x64, 0x40, 0x43, 0x47}) {
      const auto name =
          "legacy-" + std::to_string(id) + (id == 0x64 ? ".png" : ".txt");
      if (id == 0x64) {
        auto png = util::EncodeIndexedPng(
            128, 32, pixels,
            std::vector<std::array<uint8_t, 4>>(8, {0, 0, 0, 255}));
        ASSERT_TRUE(png.ok());
        ASSERT_TRUE(util::WriteBinaryFile(
                        (root / "Data/graphics" / name).string(), *png)
                        .ok());
      } else
        Write(root / "Data/graphics" / name,
              GfxSheetSource::EncodeText(pixels));
      spec["sheets"].push_back({{"sprite_sheet", id},
                                {"source", name},
                                {"base_sha256", std::string(64, 'a')},
                                {"identity", false},
                                {"why", "Unchanged legacy source fixture"}});
    }
    Bind();
  }
  void Bind() {
    Write(Spec(), spec.dump(2) + "\n");
    project.graphics_sheets.source_spec_sha1 =
        GfxSheetSource::SpecSha1(Read(Spec()));
    ASSERT_TRUE(project.Save().ok());
  }
  void TearDown() override {
    std::error_code ec;
    fs::remove_all(root, ec);
  }
  fs::path Spec() const {
    return root / "Data/graphics/source_sprite_sheets.json";
  }
  fs::path Sheet(int id = 0xDF) const {
    return root / "Data/graphics" / (std::to_string(id) + ".txt");
  }
  fs::path root;
  project::YazeProject project;
  Json spec;
  std::vector<uint8_t> pixels;
};
TEST_F(GfxSheetSourceTest,
       PublishedSourcePinRequiresTheExactWriterReceiptAndCurrentSpec) {
  auto source = GfxSheetSource::Load(project);
  ASSERT_TRUE(source.ok()) << source.status();
  const auto before = project.graphics_sheets.source_spec_sha1;
  const auto path = root / project.graphics_sheets.source_spec;
  auto bytes = Read(path) + "\n";
  Write(path, bytes);
  const auto after = GfxSheetSource::SpecSha1(bytes);
  const auto prefix = std::string("OOSG source_spec_sha1 ");
  EXPECT_FALSE(
      source->AcceptPublishedSpec(project, prefix + after + " " + before).ok());
  EXPECT_FALSE(
      source->AcceptPublishedSpec(project, prefix + before + " " + before)
          .ok());
  EXPECT_EQ(project.graphics_sheets.source_spec_sha1, before);
  ASSERT_TRUE(
      source->AcceptPublishedSpec(project, prefix + before + " " + after).ok());
  EXPECT_EQ(project.graphics_sheets.source_spec_sha1, after);
  EXPECT_TRUE(source->CheckBinding(project).ok());
  EXPECT_TRUE(source->CheckDisk().ok());
}

TEST_F(GfxSheetSourceTest, TextRoundTripMatchesPlanarHashAndTileOrder) {
  const auto decoded =
      GfxSheetSource::DecodeText(GfxSheetSource::EncodeText(pixels));
  ASSERT_TRUE(decoded.ok());
  EXPECT_EQ(*decoded, pixels);
  const auto raw = gfx::IndexedToSnesSheet(*decoded, 3);
  ASSERT_EQ(raw.size(), 0x600u);
  EXPECT_EQ(raw[0], 0);
  EXPECT_EQ(raw[1], 0x80);
  EXPECT_EQ(gfx::SnesTo8bppSheet(raw, 3), pixels);
  EXPECT_FALSE(GfxSheetSource::DecodeText(std::string(32 * 128, '8')).ok());
}
TEST_F(GfxSheetSourceTest, CurrentSpecAndDecodedHashFailIndependently) {
  ASSERT_TRUE(GfxSheetSource::Load(project).ok());
  Write(Spec(), Read(Spec()) + " ");
  EXPECT_FALSE(GfxSheetSource::Load(project).ok());
  Bind();
  Write(Sheet(), GfxSheetSource::EncodeText(std::vector<uint8_t>(4096, 7)));
  EXPECT_FALSE(GfxSheetSource::Load(project).ok());
}
TEST_F(GfxSheetSourceTest,
       RejectsSentinelDuplicateTraversalAliasAndPngBeforeMutation) {
  const auto original = spec;
  const auto descriptor = Read(project.filepath);
  for (int variant = 0; variant < 6; ++variant) {
    spec = original;
    if (variant == 0)
      spec["sheets"][0]["global_sheet"] = 0xFF;
    if (variant == 1)
      spec["sheets"][1]["global_sheet"] = 0xDF;
    if (variant == 2)
      spec["sheets"][0]["source"] = "../223.txt";
    if (variant == 3)
      spec["sheets"][1]["source"] = "223.txt";
    if (variant == 4) {
      fs::create_hard_link(Sheet(), root / "Data/graphics/hard.txt");
      spec["sheets"][1]["source"] = "hard.txt";
    }
    if (variant == 5) {
      Write(root / "Data/graphics/source.png", Read(Sheet()));
      spec["sheets"][0]["source"] = "source.png";
    }
    Bind();
    const auto before = Read(Sheet());
    EXPECT_FALSE(GfxSheetSource::Load(project).ok()) << variant;
    EXPECT_EQ(Read(Sheet()), before);
  }
  EXPECT_FALSE(descriptor.empty());
}
TEST_F(GfxSheetSourceTest,
       SourceSymlinkEscapeAndPostLoadRedirectionAreRefused) {
  Write(root / "outside.txt", Read(Sheet()));
  fs::remove(Sheet());
  fs::create_symlink(root / "outside.txt", Sheet());
  EXPECT_FALSE(GfxSheetSource::Load(project).ok());
  fs::remove(Sheet());
  Write(Sheet(), GfxSheetSource::EncodeText(pixels));
  auto source = GfxSheetSource::Load(project);
  ASSERT_TRUE(source.ok());
  fs::remove(Sheet());
  fs::create_symlink(root / "outside.txt", Sheet());
  EXPECT_FALSE(source->Prepare(project, {{0xDF, pixels}}).ok());
}
TEST_F(GfxSheetSourceTest,
       DomainReadbackFailureRollsBackPayloadsSpecAndDescriptor) {
  auto source = GfxSheetSource::Load(project);
  ASSERT_TRUE(source.ok());
  auto edited = pixels;
  edited[0] = 6;
  auto plan = source->Prepare(project, {{0xDF, edited}, {0xFE, edited}});
  ASSERT_TRUE(plan.ok());
  const auto before_spec = Read(Spec()), before_df = Read(Sheet()),
             before_fe = Read(Sheet(0xFE));
  const auto before_descriptor = Read(project.filepath);
  auto candidate = project;
  candidate.graphics_sheets.source_spec_sha1 = plan->sha1;
  bool readback_reached = false;
  auto saved = candidate.SaveWithSourceArtifacts(
      plan->updates,
      [&]() {
        readback_reached = true;
        EXPECT_NE(Read(Spec()), before_spec);
        EXPECT_NE(Read(Sheet()), before_df);
        EXPECT_NE(Read(Sheet(0xFE)), before_fe);
        EXPECT_NE(Read(project.filepath), before_descriptor);
        return absl::DataLossError("domain readback failure injected");
      },
      plan->descriptor);
  EXPECT_FALSE(saved.ok());
  EXPECT_TRUE(readback_reached);
  EXPECT_EQ(Read(Spec()), before_spec);
  EXPECT_EQ(Read(Sheet()), before_df);
  EXPECT_EQ(Read(Sheet(0xFE)), before_fe);
  EXPECT_EQ(Read(project.filepath), before_descriptor);
  EXPECT_TRUE(source->CheckDisk().ok());
  EXPECT_EQ(project.graphics_sheets.source_spec_sha1, source->spec_sha1());
}
TEST_F(GfxSheetSourceTest,
       DescriptorAndExternalPayloadCasFailurePublishNothing) {
  auto source = GfxSheetSource::Load(project);
  ASSERT_TRUE(source.ok());
  auto edited = pixels;
  edited[0] = 3;
  auto plan = source->Prepare(project, {{0xDF, edited}});
  ASSERT_TRUE(plan.ok());
  const auto before = Read(Spec()), df = Read(Sheet());
  Write(project.filepath, Read(project.filepath) + "# external descriptor\n");
  auto candidate = project;
  candidate.graphics_sheets.source_spec_sha1 = plan->sha1;
  auto saved =
      candidate.SaveWithSourceArtifacts(plan->updates, {}, plan->descriptor);
  EXPECT_FALSE(saved.ok());
  EXPECT_EQ(Read(Spec()), before);
  EXPECT_EQ(Read(Sheet()), df);
  Write(Sheet(), "# same pixels, different exact bytes\n" + df);
  EXPECT_FALSE(source->Prepare(project, {{0xDF, edited}}).ok());
  EXPECT_EQ(Read(Spec()), before);
}
TEST_F(GfxSheetSourceTest, AtomicSourceSaveReopenAndUndoUseNewCurrentBaseline) {
  auto source = GfxSheetSource::Load(project);
  ASSERT_TRUE(source.ok());
  const auto legacy_png = Read(root / "Data/graphics/legacy-100.png");
  const auto original_entries = spec["sheets"];
  auto edited = pixels;
  edited[0] = 7;
  for (const auto& desired : {edited, pixels}) {
    auto plan = source->Prepare(project, {{0xDF, desired}});
    ASSERT_TRUE(plan.ok());
    auto candidate = project;
    candidate.graphics_sheets.source_spec_sha1 = plan->sha1;
    auto saved = candidate.SaveWithSourceArtifacts(
        plan->updates,
        [&]() { return GfxSheetSource::Load(candidate).status(); },
        plan->descriptor);
    ASSERT_TRUE(saved.ok()) << saved.status();
    project = std::move(candidate);
    source->Commit(std::move(*plan), *saved);
    project::YazeProject reopened;
    ASSERT_TRUE(reopened.Open(project.filepath).ok());
    EXPECT_EQ(reopened.graphics_sheets.source_spec,
              "Data/graphics/source_sprite_sheets.json");
    auto fresh = GfxSheetSource::Load(reopened);
    ASSERT_TRUE(fresh.ok()) << fresh.status();
    EXPECT_EQ(fresh->sheets().at(0xDF).pixels, desired);
    EXPECT_EQ(fresh->sheets().at(0xFE).pixels, pixels);
    EXPECT_EQ(Read(root / "Data/graphics/legacy-100.png"), legacy_png);
    const auto saved_spec = Json::parse(Read(Spec()));
    for (int index = 2; index < 6; ++index)
      EXPECT_EQ(saved_spec["sheets"][index], original_entries[index]);
  }
}
TEST_F(GfxSheetSourceTest, MixedUnboundSheetAndInvalidIndicesRefuseWholePlan) {
  auto source = GfxSheetSource::Load(project);
  ASSERT_TRUE(source.ok());
  const auto before = Read(Spec());
  auto invalid = pixels;
  invalid[0] = 8;
  EXPECT_FALSE(source->Prepare(project, {{0xDF, pixels}, {0x20, pixels}}).ok());
  EXPECT_FALSE(
      source->Prepare(project, {{0xDF, pixels}, {0xFE, invalid}}).ok());
  EXPECT_EQ(Read(Spec()), before);
}
TEST_F(GfxSheetSourceTest,
       CoreSaveAsCannotCreateSecondDescriptorSharingSources) {
  const auto before = Read(project.filepath), spec_before = Read(Spec());
  const auto destination = root / "second-owner.yaze";
  EXPECT_FALSE(project.SaveAs(destination.string()).ok());
  EXPECT_FALSE(fs::exists(destination));
  EXPECT_EQ(Read(project.filepath), before);
  EXPECT_EQ(Read(Spec()), spec_before);
}
TEST_F(GfxSheetSourceTest,
       SourceOwnershipKeepsProjectProtectionAndRomReservationsSeparate) {
  const auto manifest_status =
      project.hack_manifest.LoadFromString(R"json({"manifest_version":3,
    "graphics_sheet_regions":{"reserved_sheets":["0xDF","0xFE"]},
    "source_sprite_sheets":{"schema_version":1,"spec":"Data/graphics/source_sprite_sheets.json",
      "global_sheet_ids":["0xDF","0xFE"]}})json");
  ASSERT_TRUE(manifest_status.ok()) << manifest_status;
  EXPECT_FALSE(project.hack_manifest.graphics_sheet_layout().pointer_layout);
  auto source = GfxSheetSource::Load(project);
  ASSERT_TRUE(source.ok());
  auto edited = pixels;
  edited[0] = 6;
  EXPECT_TRUE(source->Prepare(project, {{0xDF, edited}}).ok());
  auto rom_policy = BuildGfxSheetWritePolicy(project);
  ASSERT_TRUE(rom_policy.ok());
  EXPECT_EQ(rom_policy->reserved_sheets.count(0xDF), 1u);
  EXPECT_EQ(rom_policy->reserved_sheets.count(0xFE), 1u);
  project.graphics_sheets.reserved_sheets = {0xDF};
  EXPECT_FALSE(source->Prepare(project, {{0xDF, edited}}).ok());
  project.graphics_sheets.reserved_sheets.clear();
  project.graphics_sheets.reserved_blocks[0xDF] = {0};
  EXPECT_FALSE(source->Prepare(project, {{0xDF, edited}}).ok());
  edited = pixels;
  edited[32] = 6;
  EXPECT_TRUE(source->Prepare(project, {{0xDF, edited}}).ok());
}

TEST_F(GfxSheetSourceTest, FlaggedGlobalsFollowTheProducerDefines) {
  fs::create_directories(root / "Util");
  fs::create_directories(root / "Config");
  auto variant = pixels;
  variant[1] = 4;
  auto sky = pixels;
  sky[2] = 3;
  Write(root / "Data/graphics/df-variant.txt",
        GfxSheetSource::EncodeText(variant));
  Write(root / "Data/graphics/eb.txt", GfxSheetSource::EncodeText(sky));
  const auto original = spec;
  spec["sheets"].push_back(
      {{"global_sheet", "0xDF"},
       {"source", "df-variant.txt"},
       {"decoded_sha256", GfxSheetSource::DecodedSha256(variant)},
       {"flag", "ENABLE_ROOM_SKY"},
       {"why", "Flagged variant of an unflagged global"}});
  spec["sheets"].push_back(
      {{"global_sheet", "0xEB"},
       {"source", "eb.txt"},
       {"decoded_sha256", GfxSheetSource::DecodedSha256(sky)},
       {"flag", "ENABLE_SKY_OVERWORLD"},
       {"why", "Flag-only global"}});
  const auto flagged = spec;
  Bind();
  Write(root / "Util/macros.asm",
        "!ENABLE_ROOM_SKY = 1 ; default on\n!ENABLE_SKY_OVERWORLD = $1\n");
  Write(root / "Config/feature_flags.asm", "!ENABLE_SKY_OVERWORLD = 0\n");

  // feature_flags.asm is read last: its 0 wins over the macros default.
  auto source = GfxSheetSource::Load(project);
  ASSERT_TRUE(source.ok()) << source.status();
  EXPECT_EQ(source->sheets().at(0xDF).pixels, variant);
  EXPECT_EQ(source->sheets().at(0xDF).flag, "ENABLE_ROOM_SKY");
  EXPECT_FALSE(source->sheets().contains(0xEB));
  EXPECT_EQ(source->sheets().at(0xFE).pixels, pixels);

  // A Save edits only the selected entry's hash.
  auto edited = variant;
  edited[3] = 6;
  auto plan = source->Prepare(project, {{0xDF, edited}});
  ASSERT_TRUE(plan.ok()) << plan.status();
  const auto planned = Json::parse(plan->spec);
  EXPECT_EQ(planned["sheets"][0]["decoded_sha256"],
            GfxSheetSource::DecodedSha256(pixels));
  EXPECT_EQ(planned["sheets"][6]["decoded_sha256"],
            GfxSheetSource::DecodedSha256(edited));

  // The selecting define is bound like a source input.
  Write(root / "Config/feature_flags.asm", "!ENABLE_SKY_OVERWORLD = 1\n");
  EXPECT_FALSE(source->CheckDisk().ok());
  source = GfxSheetSource::Load(project);
  ASSERT_TRUE(source.ok()) << source.status();
  EXPECT_EQ(source->sheets().at(0xEB).pixels, sky);

  Write(root / "Util/macros.asm", "!ENABLE_ROOM_SKY = 0\n");
  source = GfxSheetSource::Load(project);
  ASSERT_TRUE(source.ok()) << source.status();
  EXPECT_EQ(source->sheets().at(0xDF).pixels, pixels);
  EXPECT_TRUE(source->sheets().at(0xDF).flag.empty());

  for (const char* macros :
       {"!ENABLE_SKY_OVERWORLD = 1\n", "!ENABLE_ROOM_SKY = !OTHER\n",
        "!ENABLE_ROOM_SKY ?= 1\n"}) {
    Write(root / "Util/macros.asm", macros);
    Write(root / "Config/feature_flags.asm", "");
    EXPECT_FALSE(GfxSheetSource::Load(project).ok()) << macros;
  }
  Write(root / "Util/macros.asm", "!ENABLE_ROOM_SKY = 1\n");
  Write(root / "Config/feature_flags.asm", "!ENABLE_SKY_OVERWORLD = 1\n");
  ASSERT_TRUE(GfxSheetSource::Load(project).ok());

  for (int variant_case = 0; variant_case < 4; ++variant_case) {
    spec = flagged;
    if (variant_case == 0)
      spec["sheets"][6]["flag"] = "ROOM_SKY";
    if (variant_case == 1)
      spec["sheets"][6]["flag"] = 1;
    if (variant_case == 2)
      spec["sheets"][7]["global_sheet"] = "0xDF";
    if (variant_case == 3)
      spec["sheets"][2]["flag"] = "ENABLE_ROOM_SKY";
    Bind();
    EXPECT_FALSE(GfxSheetSource::Load(project).ok()) << variant_case;
  }
  spec = original;
  Bind();
  EXPECT_TRUE(GfxSheetSource::Load(project).ok());
}

TEST_F(GfxSheetSourceTest, DefineFilePresenceIsBoundLikeItsBytes) {
  fs::create_directories(root / "Util");
  auto sky = pixels;
  sky[2] = 3;
  Write(root / "Data/graphics/eb.txt", GfxSheetSource::EncodeText(sky));
  spec["sheets"].push_back(
      {{"global_sheet", "0xEB"},
       {"source", "eb.txt"},
       {"decoded_sha256", GfxSheetSource::DecodedSha256(sky)},
       {"flag", "ENABLE_SKY_OVERWORLD"},
       {"why", "Flag-only global"}});
  Bind();
  Write(root / "Util/macros.asm", "!ENABLE_SKY_OVERWORLD = 0\n");
  const auto features = root / "Config/feature_flags.asm";
  ASSERT_FALSE(fs::exists(features));
  auto source = GfxSheetSource::Load(project);
  ASSERT_TRUE(source.ok()) << source.status();
  EXPECT_FALSE(source->sheets().contains(0xEB));
  ASSERT_TRUE(source->CheckDisk().ok());

  // A define file absent at load would change the selection once created.
  fs::create_directories(features.parent_path());
  Write(features, "!ENABLE_SKY_OVERWORLD = 1\n");
  EXPECT_FALSE(source->CheckDisk().ok());
  EXPECT_FALSE(source->Prepare(project, {{0xDF, pixels}}).ok());
  fs::remove(features);
  EXPECT_TRUE(source->CheckDisk().ok());

  fs::remove(root / "Util/macros.asm");
  EXPECT_FALSE(source->CheckDisk().ok());
  EXPECT_FALSE(source->Prepare(project, {{0xDF, pixels}}).ok());
}

TEST_F(GfxSheetSourceTest, D4SpecExtendsTheStandardSpecAndFollowsItsFlag) {
  constexpr char kD4[] = "Data/graphics/d4_zora_sprite_sheets.json";
  fs::create_directories(root / "Util");
  auto atlas = pixels;
  atlas[5] = 7;
  Write(root / "Data/graphics/e0.txt", GfxSheetSource::EncodeText(atlas));
  auto d4 = spec;
  d4["sheets"].push_back(
      {{"global_sheet", "0xE0"},
       {"source", "e0.txt"},
       {"decoded_sha256", GfxSheetSource::DecodedSha256(atlas)},
       {"why", "D4-only global"}});
  Write(root / kD4, d4.dump(2) + "\n");
  const auto standard_bytes = Read(Spec());
  const auto standard_sha1 = project.graphics_sheets.source_spec_sha1;
  const auto bind = [&](const std::string& name, const std::string& sha1) {
    project.graphics_sheets.source_spec = name;
    project.graphics_sheets.source_spec_sha1 = sha1;
    ASSERT_TRUE(project.Save().ok());
  };
  const auto d4_sha1 = GfxSheetSource::SpecSha1(Read(root / kD4));

  // Undefined (as the producer reads it) or 0 selects only the standard spec.
  for (const char* macros : {"", "!ENABLE_D4_ZORA_REDESIGN = 0\n"}) {
    Write(root / "Util/macros.asm", macros);
    bind(kD4, d4_sha1);
    EXPECT_FALSE(GfxSheetSource::Load(project).ok()) << macros;
    bind("Data/graphics/source_sprite_sheets.json", standard_sha1);
    EXPECT_TRUE(GfxSheetSource::Load(project).ok()) << macros;
  }
  Write(root / "Util/macros.asm", "!ENABLE_D4_ZORA_REDESIGN = 1\n");
  EXPECT_FALSE(GfxSheetSource::Load(project).ok());
  bind(kD4, standard_sha1);
  EXPECT_FALSE(GfxSheetSource::Load(project).ok());
  bind("Data/graphics/other_sprite_sheets.json", d4_sha1);
  EXPECT_FALSE(GfxSheetSource::Load(project).ok());
  bind(kD4, d4_sha1);
  auto source = GfxSheetSource::Load(project);
  ASSERT_TRUE(source.ok()) << source.status();
  EXPECT_EQ(source->sheets().at(0xE0).pixels, atlas);
  EXPECT_EQ(source->sheets().at(0xDF).pixels, pixels);

  // A D4-only edit leaves the standard spec as a guarded, unchanged input.
  auto edited = atlas;
  edited[6] = 1;
  auto plan = source->Prepare(project, {{0xE0, edited}});
  ASSERT_TRUE(plan.ok()) << plan.status();
  ASSERT_EQ(plan->updates.size(), 2u + source->inputs().size());
  EXPECT_TRUE(fs::equivalent(plan->updates[1].target, Spec()));
  EXPECT_EQ(plan->updates[1].after, standard_bytes);

  // A shared-sheet edit updates both specs, so the prefix stays equal.
  edited = pixels;
  edited[7] = 3;
  plan = source->Prepare(project, {{0xDF, edited}});
  ASSERT_TRUE(plan.ok()) << plan.status();
  const auto standard_after = Json::parse(plan->updates[1].after);
  const auto d4_after = Json::parse(plan->spec);
  EXPECT_EQ(standard_after["sheets"][0]["decoded_sha256"],
            GfxSheetSource::DecodedSha256(edited));
  for (size_t i = 0; i < standard_after["sheets"].size(); ++i)
    EXPECT_EQ(d4_after["sheets"][i], standard_after["sheets"][i]) << i;
  for (const auto& update : plan->updates)
    Write(update.target, update.after);
  bind(kD4, plan->sha1);
  source = GfxSheetSource::Load(project);
  ASSERT_TRUE(source.ok()) << source.status();
  EXPECT_EQ(source->sheets().at(0xDF).pixels, edited);

  // The standard spec is bound like the selected spec.
  const auto standard_now = Read(Spec());
  Write(Spec(), standard_now + " ");
  EXPECT_FALSE(source->CheckDisk().ok());
  EXPECT_FALSE(source->Prepare(project, {}).ok());
  auto diverged = Json::parse(standard_now);
  diverged["sheets"][0]["why"] = "Diverged standard entry";
  Write(Spec(), diverged.dump(2) + "\n");
  EXPECT_FALSE(GfxSheetSource::Load(project).ok());
  Write(Spec(), standard_now);
  EXPECT_TRUE(GfxSheetSource::Load(project).ok());

  Write(root / "Util/macros.asm", "!ENABLE_D4_ZORA_REDESIGN = !OTHER\n");
  EXPECT_FALSE(GfxSheetSource::Load(project).ok());
}

TEST_F(GfxSheetSourceTest, StandardSaveKeepsTheD4PrefixValidForReopen) {
  constexpr char kD4[] = "Data/graphics/d4_zora_sprite_sheets.json";
  fs::create_directories(root / "Util");
  Write(root / "Util/macros.asm", "!ENABLE_D4_ZORA_REDESIGN = 0\n");
  auto d4 = spec;
  Write(root / "Data/graphics/e0.txt", GfxSheetSource::EncodeText(pixels));
  d4["sheets"].push_back(
      {{"global_sheet", "0xE0"},
       {"source", "e0.txt"},
       {"decoded_sha256", GfxSheetSource::DecodedSha256(pixels)},
       {"why", "D4-only global"}});
  Write(root / kD4, d4.dump(2) + "\n");
  auto source = GfxSheetSource::Load(project);
  ASSERT_TRUE(source.ok()) << source.status();
  auto edited = pixels;
  edited[7] = 3;
  auto plan = source->Prepare(project, {{0xDF, edited}});
  ASSERT_TRUE(plan.ok()) << plan.status();
  ASSERT_EQ(plan->updates.size(), 2u + source->inputs().size());
  EXPECT_TRUE(fs::equivalent(plan->updates[1].target, root / kD4));
  const auto standard_after = Json::parse(plan->spec);
  const auto d4_after = Json::parse(plan->updates[1].after);
  EXPECT_EQ(d4_after["sheets"].back(), d4["sheets"].back());
  for (size_t i = 0; i < standard_after["sheets"].size(); ++i)
    EXPECT_EQ(d4_after["sheets"][i], standard_after["sheets"][i]) << i;
  for (const auto& update : plan->updates)
    Write(update.target, update.after);
  project.graphics_sheets.source_spec_sha1 = plan->sha1;
  ASSERT_TRUE(project.Save().ok());
  source->Commit(std::move(*plan), Read(project.filepath));
  EXPECT_TRUE(source->CheckDisk().ok());
  EXPECT_TRUE(source->CheckBinding(project).ok());

  // Select the real producer's other mode after the standard save.
  Write(root / "Util/macros.asm", "!ENABLE_D4_ZORA_REDESIGN = 1\n");
  project.graphics_sheets.source_spec = kD4;
  project.graphics_sheets.source_spec_sha1 =
      GfxSheetSource::SpecSha1(Read(root / kD4));
  ASSERT_TRUE(project.Save().ok());
  auto reopened = GfxSheetSource::Load(project);
  ASSERT_TRUE(reopened.ok()) << reopened.status();
  EXPECT_EQ(reopened->sheets().at(0xDF).pixels, edited);
  EXPECT_EQ(reopened->sheets().at(0xE0).pixels, pixels);
}

TEST_F(GfxSheetSourceTest, StandardDraftBindsOptionalD4SpecPresenceAndBytes) {
  const auto d4 = root / "Data/graphics/d4_zora_sprite_sheets.json";
  auto source = GfxSheetSource::Load(project);
  ASSERT_TRUE(source.ok()) << source.status();
  ASSERT_FALSE(fs::exists(d4));
  EXPECT_TRUE(source->CheckDisk().ok());
  Write(d4, spec.dump(2) + "\n");
  EXPECT_FALSE(source->CheckDisk().ok());
  EXPECT_FALSE(source->Prepare(project, {{0xDF, pixels}}).ok());
  source = GfxSheetSource::Load(project);
  ASSERT_TRUE(source.ok()) << source.status();
  const auto before = Read(d4);
  Write(d4, before + " ");
  EXPECT_FALSE(source->CheckDisk().ok());
  Write(d4, before);
  EXPECT_TRUE(source->CheckDisk().ok());
  fs::remove(d4);
  EXPECT_FALSE(source->CheckDisk().ok());
  EXPECT_FALSE(source->Prepare(project, {{0xDF, pixels}}).ok());
}

TEST_F(GfxSheetSourceTest, IntegerAndSchemaFieldsMatchPythonWithoutNarrowing) {
  const auto original = spec;
  for (const auto& value : std::vector<Json>{
           223, "223", "+223", "0xDF", "0o337", "0b1101_1111", "2_23", "0x_DF",
           "  +0xDF\t", "\xD9\xA2\xD9\xA2\xD9\xA3", "\xEF\xBC\x90xDF"}) {
    spec = original;
    spec["sheets"][0]["global_sheet"] = value;
    Bind();
    auto source = GfxSheetSource::Load(project);
    ASSERT_TRUE(source.ok()) << value << ": " << source.status();
    EXPECT_EQ(source->sheets().at(0xDF).pixels, pixels);
  }
  for (const auto& value : std::vector<Json>{
           true, 223.0, "0337", "0_337", "0x__DF", "22__3", "223_", "0x", "",
           Json(uint64_t{4294967519ULL}), Json(int64_t{-4294967073LL}),
           Json(uint64_t{18446744073709551615ULL})}) {
    spec = original;
    spec["sheets"][0]["global_sheet"] = value;
    Bind();
    const auto before_source = Read(Sheet()), before_spec = Read(Spec()),
               before_descriptor = Read(project.filepath);
    EXPECT_FALSE(GfxSheetSource::Load(project).ok()) << value;
    EXPECT_EQ(Read(Sheet()), before_source);
    EXPECT_EQ(Read(Spec()), before_spec);
    EXPECT_EQ(Read(project.filepath), before_descriptor);
  }
  for (const auto& version : std::vector<Json>{2.0, true, "2"}) {
    spec = original;
    spec["schema_version"] = version;
    Bind();
    EXPECT_FALSE(GfxSheetSource::Load(project).ok()) << version;
  }
  // This value formerly narrowed to legacy sprite $0C before adding $73.
  spec = original;
  spec["sheets"][2]["sprite_sheet"] = uint64_t{4294967308ULL};
  Bind();
  EXPECT_FALSE(GfxSheetSource::Load(project).ok());
}

TEST_F(GfxSheetSourceTest, TextRowsMatchPythonSplitlinesAndColumnZeroComments) {
  const std::string row(128, '.');
  for (const std::string separator :
       {"\n", "\r\n", "\r", "\v", "\f", "\x1C", "\x1D", "\x1E", "\xC2\x85",
        "\xE2\x80\xA8", "\xE2\x80\xA9"}) {
    std::string text = "# source credit" + separator + separator;
    for (int y = 0; y < 32; ++y)
      text += row + separator;
    auto decoded = GfxSheetSource::DecodeText(text);
    ASSERT_TRUE(decoded.ok()) << separator << ": " << decoded.status();
    EXPECT_EQ(*decoded, std::vector<uint8_t>(4096, 0));
  }
  const auto plain = GfxSheetSource::EncodeText(pixels);
  for (const auto& prefix :
       {" \t\n", " # indented comment\n", "\t# indented comment\n",
        "# invalid UTF8: \xFF\n"})
    EXPECT_FALSE(GfxSheetSource::DecodeText(std::string(prefix) + plain).ok());
  EXPECT_TRUE(
      GfxSheetSource::DecodeText("# column zero comment\n\n" + plain).ok());
}

TEST_F(GfxSheetSourceTest,
       SourceEditPreservesCommentsBlankLinesAndCrLfTemplate) {
  std::string before = "# source and credit notes\r\n\r\n";
  const auto canonical = GfxSheetSource::EncodeText(pixels);
  std::vector<size_t> positions;
  for (int row = 0; row < 32; ++row) {
    if (row == 7)
      before += "# keep this middle note\r\n\r\n";
    auto line = canonical.substr(row * 129, 128);
    if (row == 0)
      line[10] = '0';  // Preserve unchanged zero spelling too.
    for (int x = 0; x < 128; ++x)
      positions.push_back(before.size() + x);
    before += line + "\r\n";
  }
  Write(Sheet(), before);
  Bind();
  auto source = GfxSheetSource::Load(project);
  ASSERT_TRUE(source.ok());
  auto edited = pixels;
  edited[0] = 6;
  edited[136] = 0;
  auto plan = source->Prepare(project, {{0xDF, edited}});
  ASSERT_TRUE(plan.ok());
  auto expected = before;
  expected[positions[0]] = '6';
  expected[positions[136]] = '.';
  EXPECT_EQ(plan->sheets.at(0xDF).bytes, expected);
  auto candidate = project;
  candidate.graphics_sheets.source_spec_sha1 = plan->sha1;
  auto saved = candidate.SaveWithSourceArtifacts(
      plan->updates, [&]() { return GfxSheetSource::Load(candidate).status(); },
      plan->descriptor);
  ASSERT_TRUE(saved.ok()) << saved.status();
  EXPECT_EQ(Read(Sheet()), expected);
  auto decoded = GfxSheetSource::DecodeText(Read(Sheet()));
  ASSERT_TRUE(decoded.ok());
  EXPECT_EQ(*decoded, edited);
  EXPECT_EQ(Json::parse(Read(Spec()))["sheets"][0]["decoded_sha256"],
            GfxSheetSource::DecodedSha256(edited));
  EXPECT_EQ(Read(Sheet())[positions[10]], '0');
}

TEST_F(GfxSheetSourceTest, OptionalCollisionAttributesLoadAtomically) {
  std::vector<uint8_t> attrs(64, 0x01);
  attrs[0] = 0x00;
  attrs[1] = 0x22;
  std::string hex;
  hex.resize(128);
  static constexpr char kDigits[] = "0123456789abcdef";
  for (size_t i = 0; i < attrs.size(); ++i) {
    hex[i * 2] = kDigits[attrs[i] >> 4];
    hex[i * 2 + 1] = kDigits[attrs[i] & 0x0F];
  }
  const auto digest = ComputeSourceArtifactSha256(std::string_view(
      reinterpret_cast<const char*>(attrs.data()), attrs.size()));
  spec["sheets"][0]["collision_attributes_hex"] = hex;
  spec["sheets"][0]["collision_attributes_sha256"] = digest;
  Bind();
  auto source = GfxSheetSource::Load(project);
  ASSERT_TRUE(source.ok()) << source.status();
  ASSERT_TRUE(source->sheets().at(0xDF).collision_attributes.has_value());
  EXPECT_EQ(*source->sheets().at(0xDF).collision_attributes, attrs);
  EXPECT_FALSE(source->sheets().at(0xFE).collision_attributes.has_value());
}

TEST_F(GfxSheetSourceTest, CollisionAttributePairRejectsLoneOrBadPayload) {
  const auto original = spec;
  auto expect_reject = [&](auto mutate, const char* label) {
    spec = original;
    mutate();
    Bind();
    EXPECT_FALSE(GfxSheetSource::Load(project).ok()) << label;
  };
  expect_reject(
      [&] {
        spec["sheets"][0]["collision_attributes_hex"] = std::string(128, '0');
      },
      "lone hex");
  expect_reject(
      [&] {
        spec["sheets"][0]["collision_attributes_sha256"] = std::string(64, 'a');
      },
      "lone sha");
  expect_reject(
      [&] {
        spec["sheets"][0]["collision_attributes_hex"] = std::string(128, '0');
        spec["sheets"][0]["collision_attributes_sha256"] = std::string(64, 'a');
      },
      "hash mismatch");
  expect_reject(
      [&] {
        spec["sheets"][0]["collision_attributes_hex"] = std::string(128, 'A');
        spec["sheets"][0]["collision_attributes_sha256"] = std::string(64, 'a');
      },
      "uppercase hex");
  expect_reject(
      [&] {
        spec["sheets"][0]["collision_attributes_hex"] = std::string(64, '0');
        spec["sheets"][0]["collision_attributes_sha256"] = std::string(64, 'a');
      },
      "short hex");
}

TEST_F(GfxSheetSourceTest,
       LoadsAndSavesLegacySpriteSheetPngAndTxtPreservingBaseSha256) {
  const std::vector<std::array<uint8_t, 4>> custom_palette = {
      {0, 0, 0, 0},         {24, 32, 48, 255},    {64, 96, 160, 255},
      {112, 160, 224, 255}, {200, 160, 120, 255}, {240, 200, 160, 255},
      {184, 56, 56, 255},   {248, 248, 248, 255}};
  auto encoded_png = util::EncodeIndexedPng(128, 32, pixels, custom_palette);
  ASSERT_TRUE(encoded_png.ok()) << encoded_png.status();
  const auto png_path = root / "Data/graphics/legacy-100.png";
  ASSERT_TRUE(util::WriteBinaryFile(png_path.string(), *encoded_png).ok());

  const auto dummy_rom_path = root / "base.sfc";
  const std::string dummy_rom_bytes(4096, '\x5A');
  Write(dummy_rom_path, dummy_rom_bytes);
  const auto spec_before = Read(Spec());

  auto source = GfxSheetSource::Load(project);
  ASSERT_TRUE(source.ok()) << source.status();
  ASSERT_TRUE(source->sheets().contains(0xD7));  // sprite_sheet 0x64 + 0x73
  ASSERT_TRUE(source->sheets().contains(0xB3));  // sprite_sheet 0x40 + 0x73
  EXPECT_FALSE(source->sheets().at(0xD7).is_global);
  EXPECT_TRUE(source->sheets().at(0xD7).is_png);
  EXPECT_EQ(source->sheets().at(0xD7).png_palette, custom_palette);
  EXPECT_FALSE(source->sheets().at(0xB3).is_global);
  EXPECT_FALSE(source->sheets().at(0xB3).is_png);

  auto edited_png = pixels;
  edited_png[0] = 7;
  edited_png[129] = 4;
  auto edited_txt = pixels;
  edited_txt[1] = 6;
  auto plan =
      source->Prepare(project, {{0xD7, edited_png}, {0xB3, edited_txt}});
  ASSERT_TRUE(plan.ok()) << plan.status();
  // Legacy sheets with identity=false keep base_sha256 and spec SHA1 unchanged.
  EXPECT_EQ(plan->spec, spec_before);
  EXPECT_EQ(plan->sha1, project.graphics_sheets.source_spec_sha1);

  auto candidate = project;
  candidate.graphics_sheets.source_spec_sha1 = plan->sha1;
  auto saved = candidate.SaveWithSourceArtifacts(
      plan->updates, [&]() { return GfxSheetSource::Load(candidate).status(); },
      plan->descriptor);
  ASSERT_TRUE(saved.ok()) << saved.status();
  project = std::move(candidate);
  source->Commit(std::move(*plan), *saved);

  // Base ROM bytes and base_sha256 remain untouched.
  EXPECT_EQ(Read(dummy_rom_path), dummy_rom_bytes);
  const auto spec_after = Json::parse(Read(Spec()));
  EXPECT_EQ(spec_after["sheets"][2]["base_sha256"], std::string(64, 'a'));
  EXPECT_EQ(spec_after["sheets"][3]["base_sha256"], std::string(64, 'a'));

  auto reopened = GfxSheetSource::Load(project);
  ASSERT_TRUE(reopened.ok()) << reopened.status();
  EXPECT_EQ(reopened->sheets().at(0xD7).pixels, edited_png);
  EXPECT_EQ(reopened->sheets().at(0xD7).png_palette, custom_palette);
  EXPECT_EQ(reopened->sheets().at(0xB3).pixels, edited_txt);
}

TEST_F(GfxSheetSourceTest,
       LegacyIdentityTrueFlipsToFalseOnEditWithoutChangingBaseSha256) {
  spec["sheets"][3]["identity"] = true;  // sprite_sheet 0x40 -> global 0xB3
  Bind();
  auto source = GfxSheetSource::Load(project);
  ASSERT_TRUE(source.ok()) << source.status();
  auto edited = pixels;
  edited[10] = 5;
  auto plan = source->Prepare(project, {{0xB3, edited}});
  ASSERT_TRUE(plan.ok()) << plan.status();
  const auto updated_spec = Json::parse(plan->spec);
  EXPECT_EQ(updated_spec["sheets"][3]["identity"], false);
  EXPECT_EQ(updated_spec["sheets"][3]["base_sha256"], std::string(64, 'a'));
}

TEST_F(GfxSheetSourceTest, GlobalSheetPngRoundTripsWithDecodedSha256) {
  const std::vector<std::array<uint8_t, 4>> palette = {
      {0, 0, 0, 0},         {16, 16, 16, 255},    {48, 80, 120, 255},
      {80, 120, 180, 255},  {120, 160, 220, 255}, {160, 200, 240, 255},
      {220, 220, 140, 255}, {255, 255, 255, 255}};
  auto png = util::EncodeIndexedPng(128, 32, pixels, palette);
  ASSERT_TRUE(png.ok());
  const auto png_path = root / "Data/graphics/df-sheet.png";
  ASSERT_TRUE(util::WriteBinaryFile(png_path.string(), *png).ok());
  spec["sheets"][0]["source"] = "df-sheet.png";
  Bind();

  auto source = GfxSheetSource::Load(project);
  ASSERT_TRUE(source.ok()) << source.status();
  ASSERT_TRUE(source->sheets().at(0xDF).is_png);
  auto edited = pixels;
  edited[42] = 6;
  auto plan = source->Prepare(project, {{0xDF, edited}});
  ASSERT_TRUE(plan.ok()) << plan.status();
  const auto planned_spec = Json::parse(plan->spec);
  EXPECT_EQ(planned_spec["sheets"][0]["decoded_sha256"],
            GfxSheetSource::DecodedSha256(edited));
  auto candidate = project;
  candidate.graphics_sheets.source_spec_sha1 = plan->sha1;
  auto saved = candidate.SaveWithSourceArtifacts(
      plan->updates, [&]() { return GfxSheetSource::Load(candidate).status(); },
      plan->descriptor);
  ASSERT_TRUE(saved.ok()) << saved.status();
  auto reopened = GfxSheetSource::Load(candidate);
  ASSERT_TRUE(reopened.ok()) << reopened.status();
  EXPECT_EQ(reopened->sheets().at(0xDF).pixels, edited);
  EXPECT_EQ(reopened->sheets().at(0xDF).png_palette, palette);
}

TEST_F(GfxSheetSourceTest, RejectsOutOfRangeAndWrongSizedPngSheets) {
  // Index 8 exceeds 3bpp range 0..7.
  auto bad_pixels = pixels;
  bad_pixels[0] = 8;
  auto bad_idx_png = util::EncodeIndexedPng(
      128, 32, bad_pixels,
      std::vector<std::array<uint8_t, 4>>(16, {10, 20, 30, 255}));
  ASSERT_TRUE(bad_idx_png.ok());
  ASSERT_TRUE(
      util::WriteBinaryFile((root / "Data/graphics/legacy-100.png").string(),
                            *bad_idx_png)
          .ok());
  EXPECT_FALSE(GfxSheetSource::Load(project).ok());

  // Wrong dimensions (64x32 instead of 128x32).
  auto bad_size_png = util::EncodeIndexedPng(
      64, 32, std::vector<uint8_t>(64 * 32, 0),
      std::vector<std::array<uint8_t, 4>>(8, {0, 0, 0, 255}));
  ASSERT_TRUE(bad_size_png.ok());
  ASSERT_TRUE(
      util::WriteBinaryFile((root / "Data/graphics/legacy-100.png").string(),
                            *bad_size_png)
          .ok());
  EXPECT_FALSE(GfxSheetSource::Load(project).ok());
}

TEST_F(GfxSheetSourceTest,
       GlobalSheetEntriesAcceptPerWorldWindowScopesAndRejectInvalidWorlds) {
  auto lw_pixels = pixels;
  lw_pixels[0] = 3;
  auto dg_pixels = pixels;
  dg_pixels[0] = 5;
  Write(root / "Data/graphics/df-lw.txt",
        GfxSheetSource::EncodeText(lw_pixels));
  Write(root / "Data/graphics/df-dg.txt",
        GfxSheetSource::EncodeText(dg_pixels));
  spec["sheets"] = Json::array({
      {{"global_sheet", "0xDF"},
       {"worlds", {0}},
       {"source", "df-lw.txt"},
       {"decoded_sha256", GfxSheetSource::DecodedSha256(lw_pixels)},
       {"why", "LW world sheet"}},
      {{"global_sheet", "0xDF"},
       {"worlds", {3}},
       {"source", "df-dg.txt"},
       {"decoded_sha256", GfxSheetSource::DecodedSha256(dg_pixels)},
       {"why", "Dungeon world sheet"}},
  });
  Bind();

  auto loaded = GfxSheetSource::Load(project);
  ASSERT_TRUE(loaded.ok()) << loaded.status();
  const auto* lw_sheet = loaded->FindSheet(0xDF, 0);
  const auto* dg_sheet = loaded->FindSheet(0xDF, 3);
  ASSERT_NE(lw_sheet, nullptr);
  ASSERT_NE(dg_sheet, nullptr);
  EXPECT_EQ(lw_sheet->pixels, lw_pixels);
  EXPECT_EQ(dg_sheet->pixels, dg_pixels);

  // Overlapping world claims, empty/invalid worlds, and sprite_sheet worlds reject.
  const Json valid = spec;
  spec = valid;
  spec["sheets"][1]["worlds"] = {0, 3};
  Bind();
  EXPECT_FALSE(GfxSheetSource::Load(project).ok());

  spec = valid;
  spec["sheets"][0]["worlds"] = Json::array();
  Bind();
  EXPECT_FALSE(GfxSheetSource::Load(project).ok());

  // World 4 (minish) is valid; 5 is not.
  spec = valid;
  spec["sheets"][0]["worlds"] = {4};
  Bind();
  EXPECT_TRUE(GfxSheetSource::Load(project).ok());

  spec = valid;
  spec["sheets"][0]["worlds"] = {5};
  Bind();
  EXPECT_FALSE(GfxSheetSource::Load(project).ok());

  spec = valid;
  spec["sheets"].push_back({{"sprite_sheet", "0x40"},
                            {"worlds", {0}},
                            {"source", "legacy-100.png"},
                            {"base_sha256", std::string(64, 'a')},
                            {"identity", false},
                            {"why", "invalid on legacy sprite_sheet"}});
  Bind();
  EXPECT_FALSE(GfxSheetSource::Load(project).ok());
}

TEST_F(GfxSheetSourceTest, WorldSavePreservesSharedFileBindingMetadata) {
  spec["sheets"] =
      Json::array({{{"global_sheet", "0xDF"},
                    {"worlds", {0}},
                    {"source", "223.txt"},
                    {"decoded_sha256", GfxSheetSource::DecodedSha256(pixels)},
                    {"why", "LW"}},
                   {{"global_sheet", "0xDF"},
                    {"worlds", {3}},
                    {"source", "223.txt"},
                    {"decoded_sha256", GfxSheetSource::DecodedSha256(pixels)},
                    {"why", "Dungeon"}}});
  Bind();
  auto source = GfxSheetSource::Load(project);
  ASSERT_TRUE(source.ok()) << source.status();
  auto changed = pixels;
  changed[0] = 6;
  auto plan = source->Prepare(project, {}, {{{3, 0xDF}, changed}});
  ASSERT_TRUE(plan.ok()) << plan.status();
  EXPECT_EQ(plan->world_sheets.at({0, 0xDF}).worlds, std::vector<uint8_t>({0}));
  EXPECT_EQ(plan->world_sheets.at({3, 0xDF}).worlds, std::vector<uint8_t>({3}));
  EXPECT_EQ(plan->world_sheets.at({0, 0xDF}).pixels, changed);
  for (const auto& update : plan->updates)
    Write(update.target, update.after);
  project.graphics_sheets.source_spec_sha1 = plan->sha1;
  ASSERT_TRUE(project.Save().ok());
  auto reopened = GfxSheetSource::Load(project);
  ASSERT_TRUE(reopened.ok()) << reopened.status();
  EXPECT_EQ(reopened->FindSheet(0xDF, 0)->pixels, changed);
  EXPECT_EQ(reopened->FindSheet(0xDF, 3)->pixels, changed);
}

TEST_F(GfxSheetSourceTest, WindowWorldsAssignMapsAndRoomsUnderTheirFlags) {
  fs::create_directories(root / "Config");
  Write(root / "Config/feature_flags.asm",
        "!ENABLE_MINISH_WORLD_CONTENT = 1\n!ENABLE_OFF_THING = 0\n");
  spec["window_worlds"] = Json::array({
      {{"map", "0x93"},
       {"world", 4},
       {"flag", "ENABLE_MINISH_WORLD_CONTENT"},
       {"why", "Minish Village"}},
      {{"room", "0x14D"}, {"world", 4}},
      {{"map", "0x94"}, {"world", 4}, {"flag", "ENABLE_OFF_THING"}},
  });
  const Json valid = spec;
  Bind();
  auto loaded = GfxSheetSource::Load(project);
  ASSERT_TRUE(loaded.ok()) << loaded.status();
  EXPECT_EQ(loaded->window_map_worlds(), (std::map<int, uint8_t>{{0x93, 4}}));
  EXPECT_EQ(loaded->window_room_worlds(), (std::map<int, uint8_t>{{0x14D, 4}}));

  const auto expect_bad = [&](auto mutate) {
    spec = valid;
    mutate(spec["window_worlds"]);
    Bind();
    EXPECT_FALSE(GfxSheetSource::Load(project).ok()) << spec.dump();
  };
  expect_bad([](Json& w) { w[0]["world"] = 3; });  // maps never read dungeon
  expect_bad([](Json& w) { w[0]["world"] = 5; });
  expect_bad([](Json& w) { w[0]["map"] = "0xC0"; });
  expect_bad([](Json& w) { w[1]["map"] = "0x10"; });  // both map and room
  expect_bad([](Json& w) { w[1]["color"] = "red"; });
  expect_bad([](Json& w) { w.push_back({{"map", "0x93"}, {"world", 0}}); });
  expect_bad([](Json& w) { w[0]["flag"] = "ENABLE_UNDEFINED_X"; });
  expect_bad([](Json& w) { w = Json::object(); });
}

TEST_F(GfxSheetSourceTest, MultipleFlaggedVariantsExposeActiveFlaggedVariant) {
  fs::create_directories(root / "Util");
  fs::create_directories(root / "Config");
  auto sky_ow = pixels;
  sky_ow[1] = 3;
  auto sky_room = pixels;
  sky_room[2] = 6;
  Write(root / "Data/graphics/sky-ow-e8.txt",
        GfxSheetSource::EncodeText(sky_ow));
  Write(root / "Data/graphics/sky-room-e8.txt",
        GfxSheetSource::EncodeText(sky_room));

  spec["sheets"].push_back(
      {{"global_sheet", "0xE8"},
       {"worlds", {2}},
       {"source", "sky-ow-e8.txt"},
       {"decoded_sha256", GfxSheetSource::DecodedSha256(sky_ow)},
       {"flag", "ENABLE_SKY_OVERWORLD_GRAPHICS"},
       {"why", "World 2 sky overworld sheet"}});
  spec["sheets"].push_back(
      {{"global_sheet", "0xE8"},
       {"worlds", {3}},
       {"source", "sky-room-e8.txt"},
       {"decoded_sha256", GfxSheetSource::DecodedSha256(sky_room)},
       {"flag", "ENABLE_SKY_ROOM_SKY"},
       {"why", "World 3 sky room sheet"}});
  Bind();

  Write(root / "Config/feature_flags.asm",
        "!ENABLE_SKY_OVERWORLD_GRAPHICS = 0\n!ENABLE_SKY_ROOM_SKY = 1\n");
  auto source = GfxSheetSource::Load(project);
  ASSERT_TRUE(source.ok()) << source.status();
  ASSERT_TRUE(source->sheets().contains(0xE8));
  EXPECT_EQ(source->sheets().at(0xE8).pixels, sky_room);
  ASSERT_NE(source->FindSheet(0xE8, 3), nullptr);
  EXPECT_EQ(source->FindSheet(0xE8, 3)->pixels, sky_room);
}

}  // namespace
}  // namespace yaze::core
