// proposal-preview and proposal-open --id: a queued private ROM shown as
// pictures, and the refusals that keep a stale or missing file from passing as
// a review. The ROMs are synthetic.

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <utility>
#include <vector>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "absl/cleanup/cleanup.h"
#include "app/service/project_render_data.h"
#include "cli/handlers/game/overworld_map_diff_commands.h"
#include "cli/handlers/rom/private_rom_preview.h"
#include "cli/handlers/rom/proposal_preview_commands.h"
#include "cli/handlers/rom/review_proposal_commands.h"
#include "cli/service/command_registry.h"
#include "core/features.h"
#include "core/gfx_sheet_source.h"
#include "core/project.h"
#include "core/proposal_queue.h"
#include "core/rom_settings.h"
#include "core/source_artifact_publisher.h"
#include "fixtures/expanded_overworld/native_directory_fixture.h"
#include "nlohmann/json.hpp"
#include "rom/rom.h"
#include "unique_temp_path.h"
#include "unit/zelda3/gfx_sheet_test_rom.h"
#include "unit/zelda3/overworld_allocation_test_rom.h"
#include "util/indexed_png.h"
#include "zelda3/game_data.h"
#include "zelda3/overworld/overworld.h"
#include "zelda3/overworld/overworld_item.h"

namespace yaze::cli {
namespace {

namespace fs = std::filesystem;
using nlohmann::json;
using ::testing::ElementsAre;
using ::testing::HasSubstr;

// Screen $83's only sprite list in the synthetic overworld: Y, X, id.
constexpr size_t kMap83FirstSpriteX = 0x4CB51;

// The synthetic overworld with real sheet streams and a valid pit table, so
// the renderer can load it. The sheets end well before the entity tables.
std::string DrawableRom() {
  auto bytes = test::BuildOverworldAllocationTestRom(/*zs_v3=*/true);
  const auto sheets = test::BuildGfxSheetTestRom().bytes;
  const auto copy = [&](size_t begin, size_t end) {
    std::copy(sheets.begin() + begin, sheets.begin() + end,
              bytes.begin() + begin);
  };
  copy(0x4F80, 0x521D);
  copy(zelda3::kPitCount - 1, zelda3::kPitPointer + 3);
  // The overworld entity tables start at 0xDB826, so the sheets must end first.
  constexpr size_t kSheetLimit = 0xD0000;
  EXPECT_TRUE(std::all_of(sheets.begin() + kSheetLimit,
                          sheets.begin() + test::GfxSheetTestRom::kFreeStart,
                          [](uint8_t byte) { return byte == 0; }));
  copy(test::GfxSheetTestRom::kSheetDataStart, kSheetLimit);
  // Every map gets the same empty item list. A zero pointer would read the
  // whole ROM as items, 160 times.
  constexpr uint32_t kEmptyItems = 0xDC440;
  test::TestWriteLong(bytes, zelda3::overworldItemsAddress,
                      test::TestPcToSnes(zelda3::kOverworldItemsPointers));
  bytes[zelda3::overworldItemsAddressBank] = 0x1B;
  test::TestWriteWord(bytes, kEmptyItems, 0xFFFF);
  for (int map = 0; map < 0xA0; ++map) {
    test::TestWriteWord(bytes, zelda3::kOverworldItemsPointers + 2 * map,
                        static_cast<uint16_t>(test::TestPcToSnes(kEmptyItems)));
  }
  return {bytes.begin(), bytes.end()};
}

void WriteFile(const fs::path& path, const std::string& content) {
  fs::create_directories(path.parent_path());
  std::ofstream(path, std::ios::binary | std::ios::trunc) << content;
}

std::string ReadFile(const fs::path& path) {
  std::ifstream in(path, std::ios::binary);
  return std::string(std::istreambuf_iterator<char>(in), {});
}

class ProposalPreviewCommandsTest : public ::testing::Test {
 protected:
  void SetUp() override {
    dir_ = test::UniqueTempPath("proposal_preview_cli");
    queue_dir_ = dir_ / "proposals";
    project_ = dir_ / "Sample.yaze";
    live_ = dir_ / "live.sfc";
    base_ = dir_ / "base.sfc";
    candidate_ = dir_ / "candidate.sfc";
    out_ = dir_ / "pictures";
    WriteFile(project_,
              "[project]\nname=Sample\n\n[files]\nrom_filename=live.sfc\n\n"
              "[planning]\nproposals_dir=proposals\n");
  }
  void TearDown() override {
    core::RomSettings::Get().SetAddressOverrides(addresses_);
    core::FeatureFlags::get() = flags_;
    std::error_code ec;
    fs::remove_all(dir_, ec);
  }

  void Offer(const std::string& base, const std::string& candidate) {
    WriteFile(live_, base);
    WriteFile(base_, base);
    WriteFile(candidate_, candidate);
    const auto entry = core::OfferPrivateRomToQueue(
        queue_dir_, base_, candidate_,
        {.id = "sprite-move", .title = "Move the sprite"});
    ASSERT_TRUE(entry.ok()) << entry.status();
  }
  // Same size as a small ROM. Enough for every refusal before drawing.
  void OfferSmall() {
    std::string bytes(0x10000, '\0');
    auto changed = bytes;
    changed[0x8080] = 0x15;
    Offer(bytes, changed);
  }

  absl::Status Preview(std::vector<std::string> extra = {}) {
    std::vector<std::string> args{"--project=" + project_.string(),
                                  "--id=sprite-move", "--out=" + out_.string(),
                                  "--format=json"};
    args.insert(args.end(), extra.begin(), extra.end());
    output_.clear();
    return handlers::ProposalPreviewCommandHandler().Run(args, nullptr,
                                                         &output_);
  }

  fs::path dir_, queue_dir_, project_, live_, base_, candidate_, out_;
  std::string output_;
  core::RomAddressOverrides addresses_ =
      core::RomSettings::Get().address_overrides();
  core::FeatureFlags::Flags flags_ = core::FeatureFlags::get();
};

TEST_F(ProposalPreviewCommandsTest, WritesOneBeforeAfterPicturePerChangedArea) {
  const auto before = DrawableRom();
  auto after = before;
  after[kMap83FirstSpriteX] = 0x18;
  Offer(before, after);
  const auto queue_before = ReadFile(queue_dir_ / "proposal-queue.json");
  ASSERT_FALSE(queue_before.empty());

  const auto status = Preview();
  ASSERT_TRUE(status.ok()) << status;

  const auto report = json::parse(ReadFile(out_ / "preview.json"));
  EXPECT_EQ(report["schema"], "yaze.private-rom-pictures.v1");
  EXPECT_EQ(report["id"], "sprite-move");
  EXPECT_EQ(report["title"], "Move the sprite");
  EXPECT_EQ(report["live_rom"]["status"], "same_as_baseline");
  EXPECT_EQ(report["changed_byte_ranges"], 1);
  EXPECT_FALSE(report.contains("note"));
  ASSERT_EQ(report["maps"].size(), 1u) << report.dump(2);
  EXPECT_EQ(report["maps"][0]["map"], "0x83");
  EXPECT_EQ(report["maps"][0]["categories"], json::array({"sprites"}));
  ASSERT_EQ(report["pictures"].size(), 1u);
  EXPECT_EQ(report["pictures"][0]["file"], "map-83.png");
  EXPECT_EQ(json::parse(output_)["pictures"], report["pictures"]);

  // The two halves show the same screen with the sprite in another place.
  const auto png = ReadFile(out_ / "map-83.png");
  const auto image = ::yaze::util::DecodePng({png.begin(), png.end()});
  ASSERT_TRUE(image.ok()) << image.status();
  ASSERT_EQ(image->width, 512 * 2 + 8);
  ASSERT_EQ(image->height, 512 + 24);
  size_t different = 0;
  for (int y = 24; y < image->height; ++y) {
    const auto* row = image->rgba.data() + size_t{4} * y * image->width;
    for (int x = 0; x < 512; ++x) {
      if (!std::equal(row + 4 * x, row + 4 * x + 4, row + 4 * (x + 520)))
        ++different;
    }
  }
  EXPECT_GT(different, 0u);
  EXPECT_LT(different, size_t{512} * 512 / 8);

  // Reviewing changes nothing it read.
  EXPECT_EQ(ReadFile(queue_dir_ / "proposal-queue.json"), queue_before);
  EXPECT_EQ(ReadFile(base_), before);
  EXPECT_EQ(ReadFile(candidate_), after);
  EXPECT_EQ(ReadFile(live_), before);

  // A second run never mixes its pictures with an earlier set.
  const auto again = Preview();
  EXPECT_EQ(again.code(), absl::StatusCode::kFailedPrecondition);
  EXPECT_THAT(std::string(again.message()), HasSubstr("new or empty folder"));
}

TEST_F(ProposalPreviewCommandsTest, SaysWhenNoMapChangedOrTheLiveRomMovedOn) {
  const auto before = DrawableRom();
  auto after = before;
  after[0x0F0010] = 0x55;  // Outside every map table.
  Offer(before, after);
  auto live = before;
  live[0x0F0020] = 0x66;
  WriteFile(live_, live);

  auto status = Preview();
  ASSERT_TRUE(status.ok()) << status;
  auto report = json::parse(ReadFile(out_ / "preview.json"));
  EXPECT_TRUE(report["maps"].empty());
  EXPECT_TRUE(report["pictures"].empty());
  EXPECT_THAT(report["note"].get<std::string>(),
              HasSubstr("no overworld map does"));
  EXPECT_EQ(report["live_rom"]["status"], "changed_since_baseline");
  EXPECT_EQ(report["live_rom"]["sha256"],
            core::ComputeSourceArtifactSha256(live));

  fs::remove(live_);
  out_ = dir_ / "second";
  status = Preview();
  ASSERT_TRUE(status.ok()) << status;
  report = json::parse(ReadFile(out_ / "preview.json"));
  EXPECT_EQ(report["live_rom"]["status"], "missing");
}

TEST_F(ProposalPreviewCommandsTest, MissingRomNamesTheFile) {
  OfferSmall();
  fs::remove(candidate_);
  const auto status = Preview();
  EXPECT_EQ(status.code(), absl::StatusCode::kNotFound) << status;
  EXPECT_THAT(std::string(status.message()),
              HasSubstr("Private ROM is missing: "));
  EXPECT_THAT(std::string(status.message()), HasSubstr("candidate.sfc"));
  EXPECT_FALSE(fs::exists(out_));

  fs::remove(base_);
  EXPECT_THAT(std::string(Preview().message()),
              HasSubstr("Baseline ROM is missing: "));
}

TEST_F(ProposalPreviewCommandsTest, HashMismatchShowsBothHashes) {
  OfferSmall();
  const auto recorded = core::ComputeSourceArtifactSha256(ReadFile(candidate_));
  auto edited = ReadFile(candidate_);
  edited[0x20] = 0x77;
  WriteFile(candidate_, edited);
  const auto status = Preview();
  EXPECT_EQ(status.code(), absl::StatusCode::kFailedPrecondition) << status;
  const std::string message(status.message());
  EXPECT_THAT(message, HasSubstr("Private ROM changed since it was offered"));
  EXPECT_THAT(message, HasSubstr(recorded));
  EXPECT_THAT(message, HasSubstr(core::ComputeSourceArtifactSha256(edited)));
  EXPECT_FALSE(fs::exists(out_));
}

TEST_F(ProposalPreviewCommandsTest, RefusesUnknownIdsAndUnsafeOutputFolders) {
  OfferSmall();
  EXPECT_EQ(Preview({"--kind=dungeon"}).code(), absl::StatusCode::kNotFound);
  out_ = queue_dir_ / "pictures";
  EXPECT_EQ(Preview().code(), absl::StatusCode::kInvalidArgument);
  EXPECT_FALSE(fs::exists(out_));
  out_ = dir_ / "used";
  WriteFile(out_ / "keep.txt", "mine");
  EXPECT_EQ(Preview().code(), absl::StatusCode::kFailedPrecondition);
  EXPECT_EQ(ReadFile(out_ / "keep.txt"), "mine");
}

TEST_F(ProposalPreviewCommandsTest, OtherKindsPointToProposalOpen) {
  const auto packet = dir_ / "overlay.json";
  WriteFile(packet, json{{"format", "yaze-dungeon-proposal-overlay"},
                         {"version", 1},
                         {"id", "room-overlay"},
                         {"title", "Room"},
                         {"rooms", {258}},
                         {"layers", json::array()}}
                        .dump());
  const auto offered = core::OfferProposalToQueue(queue_dir_, packet);
  ASSERT_TRUE(offered.ok()) << offered.status();
  std::string out;
  const auto status = handlers::ProposalPreviewCommandHandler().Run(
      {"--project=" + project_.string(), "--id=" + offered->id,
       "--out=" + out_.string()},
      nullptr, &out);
  EXPECT_EQ(status.code(), absl::StatusCode::kUnimplemented) << status;
  EXPECT_THAT(std::string(status.message()),
              HasSubstr("proposal-open --id " + offered->id));
}

TEST_F(ProposalPreviewCommandsTest, IsRegisteredAsReadOnlyWithoutARom) {
  const auto* metadata =
      CommandRegistry::Instance().GetMetadata("proposal-preview");
  ASSERT_NE(metadata, nullptr);
  EXPECT_FALSE(metadata->requires_rom);
}

TEST_F(ProposalPreviewCommandsTest, RedrawnTile16IsAChangeWithTheSameIds) {
  // The map comparison reads Tile16 IDs, so new artwork under an old ID needs
  // its own count.
  Rom before, after;
  const auto bytes = DrawableRom();
  ASSERT_TRUE(before.LoadFromData({bytes.begin(), bytes.end()}).ok());
  ASSERT_TRUE(after.LoadFromData({bytes.begin(), bytes.end()}).ok());
  auto same = handlers::CompareOverworlds(&before, &after);
  ASSERT_TRUE(same.ok()) << same.status();
  EXPECT_TRUE(same->redrawn_cells.empty());

  // Every synthetic cell uses Tile16 $000.
  after.mutable_data()[zelda3::kMap16Tiles] ^= 0x01;
  after.mutable_data()[zelda3::GetMap16TilesExpanded()] ^= 0x01;
  const auto comparison = handlers::CompareOverworlds(&before, &after);
  ASSERT_TRUE(comparison.ok()) << comparison.status();
  EXPECT_FALSE(comparison->maps[0x83].HasChanges());
  ASSERT_TRUE(comparison->redrawn_cells.contains(0x83));
  EXPECT_EQ(comparison->redrawn_cells.at(0x83), 32 * 32);
}

TEST_F(ProposalPreviewCommandsTest, SummaryCountsChangesOnOneLine) {
  handlers::PrivateRomChangedMap map;
  map.diff.map_id = 0x9E;
  map.diff.parent_before = map.diff.parent_after = 0x9E;
  for (int i = 0; i < 402; ++i)
    map.diff.tiles.push_back({i % 32, i / 32, 0x2C3, 0xF31});
  map.redrawn_cells = 1;
  map.diff.sprites[0].added.emplace_back();
  map.diff.sprites[2].moved.emplace_back();
  map.diff.items.removed.emplace_back();
  EXPECT_EQ(map.Summary(),
            "402 Tile16 cells, 1 cell with redrawn Tile16 artwork, "
            "2 sprite changes, 1 item change");
  EXPECT_EQ(map.Sentences().size(), 406u);

  map.diff.before_present = false;
  EXPECT_EQ(map.Summary(), "map exists only in the after ROM");
}

TEST_F(ProposalPreviewCommandsTest, ProjectOptInCoversPrivatePageTile16Roms) {
  // A private ROM never has the project's ROM path or expected hash, so only
  // the saved opt-in can let its page Tile16 format load.
  test::native_overworld::NativeDirectoryFixture fixture(192);
  fixture.SeedNativeSpritePrefix();
  fixture.bytes[zelda3::overworldItemsAddressBank] = 0x1B;
  fixture.Word(0xD8000, 0xFFFF);
  for (int map = 0; map < 192; ++map)
    fixture.Word(fixture.Entry(23).pc_address + map * 2, 0x8000);
  fixture.UpgradeToRevision4();
  fixture.AddPageTile16();
  const std::vector<uint8_t> rom(fixture.bytes.begin(), fixture.bytes.end());

  project::YazeProject project;
  project.feature_flags = flags_;
  const auto refused =
      handlers::PrivateRomPreview::Create(rom, rom, &project).status();
  EXPECT_EQ(refused.code(), absl::StatusCode::kFailedPrecondition) << refused;
  EXPECT_THAT(std::string(refused.message()), HasSubstr("Lyra descriptor"));

  project.experimental_page_tile16 = true;
  const auto preview = handlers::PrivateRomPreview::Create(rom, rom, &project);
  ASSERT_TRUE(preview.ok()) << preview.status();
  EXPECT_TRUE((*preview)->areas().empty());
  EXPECT_EQ((*preview)->compared_maps(), 192);
}

TEST_F(ProposalPreviewCommandsTest, DrawsPrivateRomsUnderAnExpectedHash) {
  // The project records its own ROM's hash and selects source graphics. No
  // private ROM can match that hash, and it must still be drawn.
  auto before = DrawableRom();
  before[0x7FD9] = 1;  // US graphics tables
  auto after = before;
  after[kMap83FirstSpriteX] = 0x18;
  const std::vector<uint8_t> baseline(before.begin(), before.end());
  const std::vector<uint8_t> candidate(after.begin(), after.end());

  const std::vector<uint8_t> pixels(4096, 3);
  WriteFile(dir_ / "Data/graphics/sheet.txt",
            core::GfxSheetSource::EncodeText(pixels));
  const json spec = {
      {"schema_version", 2},
      {"start", "0x40D000"},
      {"capacity", "0x3000"},
      {"encoding", "lz2"},
      {"sheets", json::array({{{"global_sheet", 0xF6},
                               {"source", "sheet.txt"},
                               {"decoded_sha256",
                                core::GfxSheetSource::DecodedSha256(pixels)},
                               {"why", "private ROM picture fixture"}}})}};
  WriteFile(dir_ / "Data/graphics/source_sprite_sheets.json", spec.dump());

  project::YazeProject project;
  project.filepath = (dir_ / "Bound.yaze").string();
  project.code_folder = dir_.string();
  project.name = "Bound";
  project.feature_flags = flags_;
  project.graphics_sheets.source_spec =
      "Data/graphics/source_sprite_sheets.json";
  project.graphics_sheets.source_spec_sha1 =
      core::GfxSheetSource::SpecSha1(spec.dump());
  project.rom_metadata.expected_hash = std::string(40, 'a');
  const auto saved = project.Save();
  ASSERT_TRUE(saved.ok()) << saved;

  // Every other render of this project still refuses a foreign ROM.
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(candidate).ok());
  zelda3::GameData data;
  const auto refused =
      app::service::LoadProjectRenderGameData(rom, &project, data);
  EXPECT_THAT(std::string(refused.message()),
              HasSubstr("expected ROM identity"));

  auto preview =
      handlers::PrivateRomPreview::Create(baseline, candidate, &project);
  ASSERT_TRUE(preview.ok()) << preview.status();
  ASSERT_EQ((*preview)->areas().size(), 1u);
  EXPECT_THAT((*preview)->not_compared(),
              ElementsAre(HasSubstr("project's source graphics")));
  const auto picture = (*preview)->Render((*preview)->areas().front());
  ASSERT_TRUE(picture.ok()) << picture.status();
  EXPECT_FALSE(picture->before_png.empty());
  EXPECT_NE(picture->before_png, picture->after_png);
  EXPECT_EQ(project.rom_metadata.expected_hash, std::string(40, 'a'));
}

class ProposalOpenByIdTest : public ProposalPreviewCommandsTest {
 protected:
  absl::Status Open(std::vector<std::string> args) {
    args.push_back("--format=json");
    output_.clear();
    handlers::ProposalOpenCommandHandler handler(
        [this](int port, const std::string&, const std::string& body,
               const std::vector<std::pair<std::string, std::string>>&)
            -> absl::StatusOr<std::string> {
          port_ = port;
          posted_.push_back(json::parse(body));
          return reply_;
        },
        [](const std::string&) { return false; },
        [this](const handlers::ProposalOpenLaunchSpec&) {
          ++launches_;
          return handlers::ProposalOpenLaunchResult{};
        });
    return handler.Run(args, nullptr, &output_);
  }
  std::vector<std::string> ById() {
    return {"--id=sprite-move", "--project=" + project_.string()};
  }

  absl::StatusOr<std::string> reply_ = std::string(R"({"status":"ok"})");
  std::vector<json> posted_;
  int port_ = 0;
  int launches_ = 0;
};

TEST_F(ProposalOpenByIdTest, SendsTheQueuedPrivateRomToTheOpenProject) {
  OfferSmall();
  auto args = ById();
  args.push_back("--port=18099");
  const auto status = Open(args);
  ASSERT_TRUE(status.ok()) << status;
  EXPECT_EQ(port_, 18099);
  ASSERT_EQ(posted_.size(), 1u);
  EXPECT_EQ(posted_[0]["command"], "proposal.open_queued");
  EXPECT_EQ(posted_[0]["id"], "sprite-move");
  EXPECT_EQ(posted_[0]["kind"], "private_rom");
  EXPECT_TRUE(
      fs::equivalent(posted_[0]["project"].get<std::string>(), project_));
  const auto report = json::parse(output_);
  EXPECT_TRUE(report.at("opened").get<bool>());
  EXPECT_EQ(report.at("title"), "Move the sprite");
  EXPECT_EQ(launches_, 0);
}

TEST_F(ProposalOpenByIdTest, NeverLaunchesAndNamesThePictureCommand) {
  OfferSmall();
  reply_ = absl::UnavailableError("Editor control unreachable");
  const auto status = Open(ById());
  EXPECT_EQ(status.code(), absl::StatusCode::kUnavailable) << status;
  EXPECT_THAT(std::string(status.message()), HasSubstr("proposal-preview"));
  EXPECT_EQ(launches_, 0);
}

TEST_F(ProposalOpenByIdTest, RefusesBeforeContactingTheEditor) {
  OfferSmall();
  auto both = ById();
  both.push_back("--packet=" + candidate_.string());
  EXPECT_EQ(Open(both).code(), absl::StatusCode::kInvalidArgument);
  EXPECT_EQ(Open({"--id=sprite-move"}).code(),
            absl::StatusCode::kInvalidArgument);
  EXPECT_EQ(Open({"--id=other", "--project=" + project_.string()}).code(),
            absl::StatusCode::kNotFound);
  fs::remove(candidate_);
  EXPECT_EQ(Open(ById()).code(), absl::StatusCode::kNotFound);
  EXPECT_TRUE(posted_.empty());
  EXPECT_EQ(launches_, 0);
}

}  // namespace
}  // namespace yaze::cli
