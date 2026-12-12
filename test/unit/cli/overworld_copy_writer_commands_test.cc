#include "cli/handlers/game/overworld_copy_writer_commands.h"
#include "cli/handlers/game/overworld_tile16_refs.h"
#include "cli/handlers/game/overworld_tile_catalog_commands.h"

#include <array>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include "absl/cleanup/cleanup.h"
#include "absl/strings/str_format.h"
#include "cli/service/resources/command_context.h"
#include "fixtures/expanded_overworld/native_directory_fixture.h"
#include "rom/expanded_overworld_layout_descriptor.h"
#include "rom/page_tile16_admission.h"
#include "rom/rom.h"
#include "unique_temp_path.h"
#include "zelda3/overworld/overworld.h"
#include "zelda3/overworld/overworld_item.h"

namespace yaze::cli {
namespace {

using test::native_overworld::NativeDirectoryFixture;

constexpr size_t kTable = zelda3::kMap16TilesExpanded;
constexpr size_t kDescriptorPc = 0x147000;

uint16_t Word(const std::vector<uint8_t>& bytes, size_t pc) {
  return static_cast<uint16_t>(bytes[pc] | (bytes[pc + 1] << 8));
}

uint32_t Long(const std::vector<uint8_t>& bytes, size_t pc) {
  return Word(bytes, pc) | (static_cast<uint32_t>(Word(bytes, pc + 2)) << 16);
}

void SetWord(std::vector<uint8_t>& bytes, size_t pc, uint16_t value) {
  bytes[pc] = static_cast<uint8_t>(value);
  bytes[pc + 1] = static_cast<uint8_t>(value >> 8);
}

handlers::Tile16CharRemapRule Rule(const std::string& text) {
  auto rule = handlers::ParseTile16CharRemapRule(text);
  EXPECT_TRUE(rule.ok()) << rule.status();
  return rule.ok() ? *rule : handlers::Tile16CharRemapRule{};
}

size_t EntryRow(const NativeDirectoryFixture& fixture, uint16_t id) {
  for (size_t i = 0; i < fixture.rows.entries.size(); ++i) {
    if (fixture.rows.entries[i].id == id)
      return i;
  }
  ADD_FAILURE() << "entry " << id << " missing";
  return 0;
}

// Every byte that differs between a and b lies in one of the 4-byte CRC
// fields listed (absolute PCs of the field start).
void ExpectOnlyCrcFieldsDiffer(const std::vector<uint8_t>& a,
                               const std::vector<uint8_t>& b,
                               const std::vector<size_t>& fields) {
  ASSERT_EQ(a.size(), b.size());
  for (size_t pc = 0; pc < a.size(); ++pc) {
    if (a[pc] == b[pc])
      continue;
    bool owned = false;
    for (size_t field : fields)
      owned = owned || (pc >= field && pc < field + 4);
    ASSERT_TRUE(owned) << "unexpected change at 0x" << std::hex << pc;
  }
}

// ---------------------------------------------------------------------------
// Pure remap on a synthetic in-memory image
// ---------------------------------------------------------------------------

TEST(Tile16CharRemapTest, KeepsFlipPriorityPaletteAndSkipsOtherPalettes) {
  std::vector<uint8_t> image(0x200000, 0);
  const size_t tile = kTable + 0x2C4 * 8;
  SetWord(image, tile + 0, 0xFDC0);  // v+h flip, priority, pal 7, char 1C0
  SetWord(image, tile + 2, 0x19C0);  // pal 6, char 1C0: other palette
  SetWord(image, tile + 4, 0x1DC4);  // pal 7, char 1C4: no rule
  SetWord(image, tile + 6, 0x5DD3);  // h flip, pal 7, char 1D3
  const auto before = image;

  const auto changes = handlers::RemapTile16Chars(
      image, kTable, 0, zelda3::NumberOfMap16Ex - 1,
      {Rule("7:1C0,1C1,1D0,1D1=1E4"), Rule("7:1C2,1C3,1D2,1D3=1B4")});
  ASSERT_TRUE(changes.ok()) << changes.status();
  ASSERT_EQ(changes->size(), 1u);
  const auto& change = (*changes)[0];
  EXPECT_EQ(change.tile16, 0x2C4);
  EXPECT_EQ(change.old_words,
            (std::array<uint16_t, 4>{0xFDC0, 0x19C0, 0x1DC4, 0x5DD3}));
  EXPECT_EQ(change.new_words,
            (std::array<uint16_t, 4>{0xFDE4, 0x19C0, 0x1DC4, 0x5DB4}));
  EXPECT_EQ(Word(image, tile + 0), 0xFDE4);
  EXPECT_EQ(Word(image, tile + 2), 0x19C0);
  EXPECT_EQ(Word(image, tile + 4), 0x1DC4);
  EXPECT_EQ(Word(image, tile + 6), 0x5DB4);
  for (size_t pc = 0; pc < image.size(); ++pc) {
    if (pc < tile || pc >= tile + 8)
      ASSERT_EQ(image[pc], before[pc]) << "pc 0x" << std::hex << pc;
  }
}

TEST(Tile16CharRemapTest, RangeOverlapAndBadRulesLeaveTheImageUnchanged) {
  std::vector<uint8_t> image(0x200000, 0);
  SetWord(image, kTable + 0x2C4 * 8, 0x1DC0);
  const auto before = image;

  auto outside = handlers::RemapTile16Chars(image, kTable, 0x000, 0x2C3,
                                            {Rule("7:1C0=1E4")});
  ASSERT_TRUE(outside.ok()) << outside.status();
  EXPECT_TRUE(outside->empty());
  EXPECT_EQ(image, before);

  EXPECT_FALSE(
      handlers::RemapTile16Chars(image, kTable, 0, 0xFFF,
                                 {Rule("7:1C0=1E4"), Rule("7:1C0=1B4")})
          .ok());
  EXPECT_EQ(image, before);
  EXPECT_FALSE(handlers::RemapTile16Chars(image, image.size() - 8, 0, 1,
                                          {Rule("7:1C0=1E4")})
                   .ok());
  EXPECT_EQ(image, before);

  // The same char named twice with the same target is not a conflict.
  EXPECT_TRUE(
      handlers::RemapTile16Chars(image, kTable, 0, 0xFFF,
                                 {Rule("7:1C0=1E4"), Rule("7:1C0,1C1=1E4")})
          .ok());

  for (const char* bad :
       {"8:1C0=1E4", "7:400=1E4", "7:1C0", "7:=1E4", "7:1C0=400", "x:1C0=1E4",
        "7:1C0=1E4=1", "1C0=1E4", "7:1C0,=1E4"}) {
    EXPECT_FALSE(handlers::ParseTile16CharRemapRule(bad).ok()) << bad;
  }
  const auto prefixed = handlers::ParseTile16CharRemapRule("7:$1C0,0x1C1=1E4");
  ASSERT_TRUE(prefixed.ok()) << prefixed.status();
  EXPECT_EQ(prefixed->chars, (std::vector<uint16_t>{0x1C0, 0x1C1}));
  EXPECT_EQ(prefixed->new_char, 0x1E4);

  const auto range = handlers::ParseTile16Range("0x10-0x20", 4096);
  ASSERT_TRUE(range.ok());
  EXPECT_EQ(*range, std::make_pair(0x10, 0x20));
  const auto single = handlers::ParseTile16Range("2C4", 4096);
  ASSERT_TRUE(single.ok());
  EXPECT_EQ(*single, std::make_pair(0x2C4, 0x2C4));
  EXPECT_FALSE(handlers::ParseTile16Range("20-10", 4096).ok());
  EXPECT_FALSE(handlers::ParseTile16Range("0-1000", 4096).ok());
  EXPECT_FALSE(handlers::ParseTile16Range("1-2-3", 4096).ok());
}

TEST(ArgumentParserRepeatTest, GetStringsReturnsEveryRepeatedValueInOrder) {
  resources::ArgumentParser parser(
      {"--map=7:1C0=1E4", "--tiles", "0-F", "--map", "7:1C2=1B4"});
  EXPECT_EQ(parser.GetStrings("map"),
            (std::vector<std::string>{"7:1C0=1E4", "7:1C2=1B4"}));
  EXPECT_EQ(parser.GetString("map").value_or(""), "7:1C0=1E4");
  EXPECT_TRUE(parser.GetStrings("out").empty());
}

// ---------------------------------------------------------------------------
// Lyra CRC check / refresh through the shared descriptor decoder
// ---------------------------------------------------------------------------

TEST(LyraCrcTest, CheckFlagsStaleEntryAndRefreshFixesItAndTheDescriptor) {
  NativeDirectoryFixture rev3;
  NativeDirectoryFixture rev5;
  rev5.UpgradeToRevision4();
  rev5.AddAuthoringMetadata();
  rev5.AddPageTile16();
  for (NativeDirectoryFixture* fixture : {&rev3, &rev5}) {
    auto bytes = fixture->bytes;
    const auto valid = rom::InspectLyraLayout(bytes.data(), bytes.size());
    ASSERT_EQ(valid.presence, rom::LyraLayoutPresence::kValid) << valid.error;
    SCOPED_TRACE(valid.revision);
    const auto clean = rom::CheckLyraLayoutCrcs(bytes.data(), bytes.size());
    ASSERT_TRUE(clean.ok()) << clean.status();
    EXPECT_FALSE(clean->stale());
    EXPECT_EQ(clean->entries.size(), valid.entries.size());

    // Change one tile16 word (entry 400) without resealing, as a remap does.
    const size_t table = fixture->Entry(400).pc_address;
    bytes[table + 3] ^= 0x01;
    // A stale data CRC loads (with a warning) and is recorded by entry id.
    const auto loaded = rom::InspectLyraLayout(bytes.data(), bytes.size());
    EXPECT_EQ(loaded.presence, rom::LyraLayoutPresence::kValid) << loaded.error;
    EXPECT_EQ(loaded.stale_crc_entry_ids, std::vector<uint16_t>{400});
    const auto stale = rom::CheckLyraLayoutCrcs(bytes.data(), bytes.size());
    ASSERT_TRUE(stale.ok()) << stale.status();
    EXPECT_TRUE(stale->stale());
    EXPECT_FALSE(stale->descriptor_stale());
    ASSERT_EQ(stale->stale_entry_count(), 1u);
    const size_t row = EntryRow(*fixture, 400);
    const auto& entry = stale->entries[row];
    EXPECT_TRUE(entry.stale());
    EXPECT_EQ(entry.id, 400);
    EXPECT_EQ(entry.pc_address, table);
    EXPECT_EQ(entry.length, 4096u * 8u);
    EXPECT_EQ(entry.computed,
              static_cast<uint32_t>(
                  mz_crc32(MZ_CRC32_INIT, bytes.data() + table, 4096 * 8)));

    rom::LyraCrcReport before;
    const auto refreshed = rom::RefreshLyraLayoutCrcs(bytes, &before);
    ASSERT_TRUE(refreshed.ok()) << refreshed.status();
    EXPECT_EQ(before.stale_entry_count(), 1u);
    const auto fixed =
        rom::InspectLyraLayout(refreshed->data(), refreshed->size());
    EXPECT_EQ(fixed.presence, rom::LyraLayoutPresence::kValid) << fixed.error;
    const auto after =
        rom::CheckLyraLayoutCrcs(refreshed->data(), refreshed->size());
    ASSERT_TRUE(after.ok()) << after.status();
    EXPECT_FALSE(after->stale());
    EXPECT_NE(Long(*refreshed, kDescriptorPc + 0x1C),
              Long(bytes, kDescriptorPc + 0x1C));
    EXPECT_EQ(Long(*refreshed, kDescriptorPc + 32 + row * 16 + 12),
              entry.computed);
    ExpectOnlyCrcFieldsDiffer(
        bytes, *refreshed,
        {kDescriptorPc + 0x1C, kDescriptorPc + 32 + row * 16 + 12});
  }
}

TEST(LyraCrcTest, DescriptorOnlyStalenessAndNonCrcDamage) {
  NativeDirectoryFixture fixture;
  auto bytes = fixture.bytes;
  bytes[kDescriptorPc + 0x1C] ^= 0xFF;
  const auto stale = rom::CheckLyraLayoutCrcs(bytes.data(), bytes.size());
  ASSERT_TRUE(stale.ok()) << stale.status();
  EXPECT_TRUE(stale->descriptor_stale());
  EXPECT_EQ(stale->stale_entry_count(), 0u);
  const auto refreshed = rom::RefreshLyraLayoutCrcs(bytes);
  ASSERT_TRUE(refreshed.ok()) << refreshed.status();
  EXPECT_EQ(*refreshed, fixture.bytes);

  // Structural damage is not a CRC problem: both modes refuse it.
  auto broken = fixture.bytes;
  broken[kDescriptorPc + 8] = 9;  // unknown revision
  EXPECT_TRUE(absl::IsFailedPrecondition(
      rom::CheckLyraLayoutCrcs(broken.data(), broken.size()).status()));
  EXPECT_FALSE(rom::RefreshLyraLayoutCrcs(broken).ok());

  const std::vector<uint8_t> plain(0x200000, 0);
  EXPECT_TRUE(absl::IsNotFound(
      rom::CheckLyraLayoutCrcs(plain.data(), plain.size()).status()));
  EXPECT_FALSE(rom::RefreshLyraLayoutCrcs(plain).ok());
}

TEST(LyraCrcTest, LegacyRevisionUsesTheSameDecoder) {
  auto bytes = test::native_overworld::ReadBytes("OFFLINE_ONLY.bin");
  ASSERT_FALSE(bytes.empty());
  const auto layout = rom::InspectLyraLayout(bytes.data(), bytes.size());
  ASSERT_EQ(layout.presence, rom::LyraLayoutPresence::kValid) << layout.error;
  // Entry 5 (id 6) has no structural rule, so only its CRC goes stale.
  bytes[layout.entries[5].pc_address] ^= 0x01;
  const auto stale = rom::CheckLyraLayoutCrcs(bytes.data(), bytes.size());
  ASSERT_TRUE(stale.ok()) << stale.status();
  ASSERT_EQ(stale->stale_entry_count(), 1u);
  EXPECT_TRUE(stale->entries[5].stale());
  const auto refreshed = rom::RefreshLyraLayoutCrcs(bytes);
  ASSERT_TRUE(refreshed.ok()) << refreshed.status();
  EXPECT_EQ(
      rom::InspectLyraLayout(refreshed->data(), refreshed->size()).presence,
      rom::LyraLayoutPresence::kValid);
  ExpectOnlyCrcFieldsDiffer(
      bytes, *refreshed,
      {kDescriptorPc + 0x1C, kDescriptorPc + 32 + 5 * 16 + 12});
}

// ---------------------------------------------------------------------------
// z3ed handlers on temporary files
// ---------------------------------------------------------------------------

class CopyWriterCommandTest : public ::testing::Test {
 protected:
  void SetUp() override {
    dir_ = test::UniqueTempPath("copy_writer");
    std::filesystem::create_directories(dir_);
  }
  void TearDown() override {
    std::error_code ec;
    std::filesystem::remove_all(dir_, ec);
  }

  std::filesystem::path Save(const std::string& name,
                             const std::vector<uint8_t>& bytes) {
    const auto path = dir_ / name;
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char*>(bytes.data()),
              static_cast<std::streamsize>(bytes.size()));
    return path;
  }

  static std::vector<uint8_t> ReadFile(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(in),
            std::istreambuf_iterator<char>()};
  }

  static nlohmann::json RunJson(resources::CommandHandler& handler, Rom& rom,
                                std::vector<std::string> args,
                                absl::Status* status) {
    std::string output;
    args.push_back("--format=json");
    *status = handler.Run(args, &rom, &output);
    auto json = nlohmann::json::parse(output, nullptr,
                                      /*allow_exceptions=*/false);
    return json.is_discarded() ? nlohmann::json::object() : json;
  }

  std::filesystem::path dir_;
};

TEST_F(CopyWriterCommandTest, RemapDryRunThenCopyNeverWritesTheInput) {
  std::vector<uint8_t> image(0x200000, 0);
  image[0x140145] = 3;  // ZSCustomOverworld v3: expanded tile16
  SetWord(image, kTable + 0x2C4 * 8, 0xFDC0);
  const auto input = Save("input.sfc", image);
  Rom rom;
  ASSERT_TRUE(rom.LoadFromFile(input.string()).ok());
  handlers::OverworldTile16RemapCommandHandler handler;
  absl::Status status;

  auto dry = RunJson(handler, rom, {"--map=7:1C0,1C1,1D0,1D1=1E4"}, &status);
  ASSERT_TRUE(status.ok()) << status << dry.dump();
  EXPECT_EQ(dry["mode"], "dry-run");
  EXPECT_EQ(dry["tile16_table_pc"], "0x1E8000");
  EXPECT_EQ(dry["lyra_layout"], "absent");
  EXPECT_EQ(dry["changed_tile16_count"], 1);
  ASSERT_EQ(dry["changes"].size(), 1u);
  EXPECT_EQ(dry["changes"][0]["tile16"], "0x2C4");
  EXPECT_EQ(dry["changes"][0]["old"][0], "0xFDC0");
  EXPECT_EQ(dry["changes"][0]["new"][0], "0xFDE4");
  EXPECT_EQ(ReadFile(input), image);

  const auto out = dir_ / "copy.sfc";
  auto copy = RunJson(handler, rom,
                      {"--map=7:1C0=1E4", "--out=" + out.string()}, &status);
  ASSERT_TRUE(status.ok()) << status << copy.dump();
  EXPECT_EQ(copy["mode"], "copy");
  EXPECT_EQ(copy["verified_reload"], true);
  auto expected = image;
  SetWord(expected, kTable + 0x2C4 * 8, 0xFDE4);
  EXPECT_EQ(ReadFile(out), expected);
  EXPECT_EQ(ReadFile(input), image);
  EXPECT_FALSE(std::filesystem::exists(dir_ / "copy.sfc.partial"));

  // --out naming the input is refused before anything is written.
  RunJson(handler, rom, {"--map=7:1C0=1E4", "--out=" + input.string()},
          &status);
  EXPECT_FALSE(status.ok());
  EXPECT_EQ(ReadFile(input), image);
  // So is a missing rule.
  RunJson(handler, rom, {}, &status);
  EXPECT_FALSE(status.ok());
}

TEST_F(CopyWriterCommandTest, RemapOnLyraImageUsesEntry400AndRefreshesCrcs) {
  NativeDirectoryFixture fixture;
  const size_t table = fixture.Entry(400).pc_address;  // not 0x1E8000
  ASSERT_NE(table, kTable);
  SetWord(fixture.bytes, table + 0x10 * 8 + 2, 0x1DC2);  // pal 7, char 1C2
  fixture.Seal();
  const auto valid =
      rom::InspectLyraLayout(fixture.bytes.data(), fixture.bytes.size());
  ASSERT_EQ(valid.presence, rom::LyraLayoutPresence::kValid) << valid.error;
  const auto input = Save("lyra.sfc", fixture.bytes);
  Rom rom;
  ASSERT_TRUE(rom.LoadFromFile(input.string()).ok());
  handlers::OverworldTile16RemapCommandHandler handler;
  absl::Status status;

  const auto out = dir_ / "lyra_copy.sfc";
  auto copy = RunJson(handler, rom,
                      {"--map=7:1C2,1C3,1D2,1D3=1B4", "--out=" + out.string()},
                      &status);
  ASSERT_TRUE(status.ok()) << status << copy.dump();
  EXPECT_EQ(copy["tile16_table_pc"],
            absl::StrFormat("0x%06X", static_cast<uint32_t>(table)));
  EXPECT_EQ(copy["tile16_table_source"], "lyra_directory_entry_400");
  EXPECT_EQ(copy["lyra_layout"], "valid");
  ASSERT_EQ(copy["lyra_crc_refreshed"].size(), 1u);
  EXPECT_EQ(copy["lyra_crc_refreshed"][0]["id"], 400);
  const auto written = ReadFile(out);
  EXPECT_EQ(Word(written, table + 0x10 * 8 + 2), 0x1DB4);
  const auto reopened = rom::InspectLyraLayout(written.data(), written.size());
  EXPECT_EQ(reopened.presence, rom::LyraLayoutPresence::kValid)
      << reopened.error;
  EXPECT_EQ(ReadFile(input), fixture.bytes);

  // A Lyra input with stale CRCs is refused and the message names the
  // CRC command; no copy appears.
  auto stale = fixture.bytes;
  stale[table] ^= 0x01;
  const auto stale_path = Save("stale.sfc", stale);
  Rom stale_rom;
  ASSERT_TRUE(stale_rom.LoadFromFile(stale_path.string()).ok());
  const auto refused = dir_ / "refused.sfc";
  RunJson(handler, stale_rom, {"--map=7:1C2=1B4", "--out=" + refused.string()},
          &status);
  EXPECT_TRUE(absl::IsFailedPrecondition(status)) << status;
  EXPECT_NE(std::string(status.message()).find("lyra-crc-check"),
            std::string::npos);
  EXPECT_FALSE(std::filesystem::exists(refused));
}

TEST_F(CopyWriterCommandTest, CrcCheckFailsWhenStaleAndRefreshWritesOnlyACopy) {
  NativeDirectoryFixture fixture;
  auto stale = fixture.bytes;
  stale[fixture.Entry(400).pc_address] ^= 0x01;
  const auto input = Save("stale.sfc", stale);
  Rom rom;
  ASSERT_TRUE(rom.LoadFromFile(input.string()).ok());
  absl::Status status;

  handlers::LyraCrcCheckCommandHandler check;
  auto report = RunJson(check, rom, {}, &status);
  EXPECT_TRUE(absl::IsFailedPrecondition(status)) << status;
  EXPECT_EQ(report["stale"], true);
  EXPECT_EQ(report["descriptor"]["stale"], false);
  ASSERT_EQ(report["stale_entries"].size(), 1u);
  EXPECT_EQ(report["stale_entries"][0]["id"], 400);

  handlers::LyraCrcRefreshCommandHandler refresh;
  const auto out = dir_ / "fresh.sfc";
  auto refreshed = RunJson(refresh, rom, {"--out=" + out.string()}, &status);
  ASSERT_TRUE(status.ok()) << status << refreshed.dump();
  EXPECT_EQ(refreshed["verified_reload"], true);
  EXPECT_EQ(refreshed["unchanged"], false);
  EXPECT_EQ(ReadFile(input), stale);
  const auto written = ReadFile(out);
  EXPECT_EQ(rom::InspectLyraLayout(written.data(), written.size()).presence,
            rom::LyraLayoutPresence::kValid);
  const size_t row = EntryRow(fixture, 400);
  ExpectOnlyCrcFieldsDiffer(
      stale, written,
      {kDescriptorPc + 0x1C, kDescriptorPc + 32 + row * 16 + 12});

  Rom fresh;
  ASSERT_TRUE(fresh.LoadFromFile(out.string()).ok());
  auto clean = RunJson(check, fresh, {}, &status);
  EXPECT_TRUE(status.ok()) << status << clean.dump();
  EXPECT_EQ(clean["stale"], false);

  // Refresh needs --out and never targets the input.
  RunJson(refresh, rom, {}, &status);
  EXPECT_FALSE(status.ok());
  RunJson(refresh, rom, {"--out=" + input.string()}, &status);
  EXPECT_FALSE(status.ok());
  EXPECT_EQ(ReadFile(input), stale);
}

TEST_F(CopyWriterCommandTest,
       ResealLyraDirectoryEntry400CoversRawWriteAndIsNoOpOnNonLyra) {
  NativeDirectoryFixture fixture;
  const size_t table = fixture.Entry(400).pc_address;
  SetWord(fixture.bytes, table + 0x12 * 8, 0x1DC2);  // raw Tile16 table write
  // Entry 400 is now stale before resealing.
  auto before =
      rom::CheckLyraLayoutCrcs(fixture.bytes.data(), fixture.bytes.size());
  ASSERT_TRUE(before.ok()) << before.status();
  EXPECT_TRUE(before->stale());

  auto resealed = rom::ResealLyraDirectoryEntryCrc(fixture.bytes, 400);
  ASSERT_TRUE(resealed.ok()) << resealed.status();
  EXPECT_TRUE(*resealed);

  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(fixture.bytes).ok());
  handlers::LyraCrcCheckCommandHandler check;
  absl::Status status;
  auto clean = RunJson(check, rom, {}, &status);
  EXPECT_TRUE(status.ok()) << status << clean.dump();
  EXPECT_EQ(clean["stale"], false);

  // If another entry is also stale, single-entry reseal refuses cleanly.
  fixture.bytes[fixture.Entry(401).pc_address] ^= 0x01;
  EXPECT_TRUE(absl::IsFailedPrecondition(
      rom::ResealLyraDirectoryEntryCrc(fixture.bytes, 400).status()));

  // Non-Lyra ROMs return false without changing any byte.
  std::vector<uint8_t> plain(0x200000, 0x5A);
  const auto plain_before = plain;
  auto plain_reseal = rom::ResealLyraDirectoryEntryCrc(plain, 400);
  ASSERT_TRUE(plain_reseal.ok()) << plain_reseal.status();
  EXPECT_FALSE(*plain_reseal);
  EXPECT_EQ(plain, plain_before);
}

TEST_F(CopyWriterCommandTest,
       RemapOnRevision5LyraRequiresAdmissionAndResealsEntry400) {
  const char* saved_env = std::getenv(rom::kExperimentalPageTile16EnvVar);
  const std::optional<std::string> previous_env =
      saved_env ? std::optional<std::string>(saved_env) : std::nullopt;
  auto set_env = [](const char* name, const char* value) {
#ifdef _WIN32
    _putenv_s(name, value != nullptr ? value : "");
#else
    if (value != nullptr) {
      setenv(name, value, 1);
    } else {
      unsetenv(name);
    }
#endif
  };
  auto restore_env = absl::MakeCleanup([&] {
    set_env(rom::kExperimentalPageTile16EnvVar,
            previous_env.has_value() ? previous_env->c_str() : nullptr);
  });
  set_env(rom::kExperimentalPageTile16EnvVar, nullptr);

  NativeDirectoryFixture fixture;
  const size_t table = fixture.Entry(400).pc_address;
  SetWord(fixture.bytes, table + 0x14 * 8 + 4, 0x5DC2);  // pal 7, char 1C2
  fixture.Seal();
  fixture.UpgradeToRevision4();
  fixture.AddPageTile16();

  const auto input = Save("rev5.sfc", fixture.bytes);
  Rom rom;
  ASSERT_TRUE(rom.LoadFromFile(input.string()).ok());
  handlers::OverworldTile16RemapCommandHandler remap;
  const auto out = dir_ / "rev5_copy.sfc";
  absl::Status status;

  // Without admission, rev-5 refuses with admission instructions.
  RunJson(remap, rom, {"--map=7:1C2=1B4", "--out=" + out.string()}, &status);
  EXPECT_TRUE(absl::IsFailedPrecondition(status)) << status;
  EXPECT_NE(std::string(status.message()).find("--allow-lyra-layout-writes"),
            std::string::npos);
  EXPECT_FALSE(std::filesystem::exists(out));

  // With --allow-lyra-layout-writes, entry 400 is remapped and resealed.
  auto copy = RunJson(remap, rom,
                      {"--map=7:1C2=1B4", "--out=" + out.string(),
                       "--allow-lyra-layout-writes"},
                      &status);
  ASSERT_TRUE(status.ok()) << status << copy.dump();
  EXPECT_EQ(copy["tile16_table_source"], "lyra_directory_entry_400");
  ASSERT_EQ(copy["lyra_crc_refreshed"].size(), 1u);
  EXPECT_EQ(copy["lyra_crc_refreshed"][0]["id"], 400);

  Rom written_rom;
  ASSERT_TRUE(written_rom.LoadFromFile(out.string()).ok());
  EXPECT_EQ(Word(written_rom.vector(), table + 0x14 * 8 + 4), 0x5DB4);
  handlers::LyraCrcCheckCommandHandler check;
  auto crc_report = RunJson(check, written_rom, {}, &status);
  EXPECT_TRUE(status.ok()) << status << crc_report.dump();
  EXPECT_EQ(crc_report["stale"], false);
}

TEST_F(CopyWriterCommandTest, DefineWritesQuadrantsToACopyOnly) {
  std::vector<uint8_t> image(0x200000, 0);
  image[0x140145] = 3;  // ZSCustomOverworld v3: expanded tile16
  for (int q = 0; q < 4; ++q)
    SetWord(image, kTable + 0xF2B * 8 + q * 2, 0x08AA);
  const auto input = Save("input.sfc", image);
  Rom rom;
  ASSERT_TRUE(rom.LoadFromFile(input.string()).ok());
  handlers::OverworldTile16DefineCommandHandler handler;
  absl::Status status;
  // TL and BR are quadrant objects; TR and BL are raw words.
  // BR: vflip=1, hflip=1, priority=0, palette 6, char 0x07C -> 0xD87C.
  const std::string defs =
      R"([{"id":"F2B","name":"seam","before":["08AA","08AA","08AA","08AA"],)"
      R"("quads":[{"char":"0A0","pal":6},"1883","1883",)"
      R"({"char":"07C","pal":6,"h":true,"v":1}]}])";

  auto dry = RunJson(handler, rom, {"--defs=" + defs}, &status);
  ASSERT_TRUE(status.ok()) << status << dry.dump();
  EXPECT_EQ(dry["mode"], "dry-run");
  EXPECT_EQ(dry["tile16_table_pc"], "0x1E8000");
  EXPECT_EQ(dry["problem_count"], 0);
  EXPECT_EQ(dry["changed_tile16_count"], 1);
  ASSERT_EQ(dry["tiles"].size(), 1u);
  EXPECT_EQ(dry["tiles"][0]["tile16"], "0xF2B");
  EXPECT_EQ(dry["tiles"][0]["name"], "seam");
  EXPECT_EQ(dry["tiles"][0]["allocated"], false);
  EXPECT_EQ(dry["tiles"][0]["new"][0], "0x18A0");
  EXPECT_EQ(dry["tiles"][0]["new"][3], "0xD87C");
  EXPECT_EQ(ReadFile(input), image);

  const auto out = dir_ / "copy.sfc";
  auto copy = RunJson(handler, rom, {"--defs=" + defs, "--out=" + out.string()},
                      &status);
  ASSERT_TRUE(status.ok()) << status << copy.dump();
  EXPECT_EQ(copy["mode"], "copy");
  EXPECT_EQ(copy["verified_reload"], true);
  auto expected = image;
  const uint16_t words[4] = {0x18A0, 0x1883, 0x1883, 0xD87C};
  for (int q = 0; q < 4; ++q)
    SetWord(expected, kTable + 0xF2B * 8 + q * 2, words[q]);
  EXPECT_EQ(ReadFile(out), expected);
  EXPECT_EQ(ReadFile(input), image);
  EXPECT_FALSE(std::filesystem::exists(dir_ / "copy.sfc.partial"));

  // --defs as a file with a {"tiles": [...]} wrapper reads the same.
  const auto defs_file = dir_ / "defs.json";
  std::ofstream(defs_file) << R"({"tiles":)" << defs << "}";
  const auto out2 = dir_ / "copy2.sfc";
  RunJson(handler, rom,
          {"--defs=" + defs_file.string(), "--out=" + out2.string()}, &status);
  ASSERT_TRUE(status.ok()) << status;
  EXPECT_EQ(ReadFile(out2), expected);
}

TEST_F(CopyWriterCommandTest, PaletteOnlyChangesThreeBitsPerQuadrant) {
  std::vector<uint8_t> image(0x200000, 0);
  image[0x140145] = 3;
  const std::array<uint16_t, 4> original{0xC155, 0x2456, 0x5878, 0x9FBC};
  const size_t offset = kTable + 0x101 * 8;
  for (size_t q = 0; q < original.size(); ++q)
    SetWord(image, offset + 2 * q, original[q]);
  const auto input = Save("input.sfc", image);
  Rom rom;
  ASSERT_TRUE(rom.LoadFromFile(input.string()).ok());
  handlers::OverworldTile16DefineCommandHandler handler;
  absl::Status status;
  const nlohmann::json def = {
      {"id", "101"}, {"before", original}, {"palette", 0}};
  const auto copy = dir_ / "recolored.sfc";
  auto invoke = [&](const nlohmann::json& entry,
                    const std::filesystem::path& out) {
    return RunJson(handler, rom,
                   {"--defs=" + nlohmann::json::array({entry}).dump(),
                    "--out=" + out.string()},
                   &status);
  };
  const auto result = invoke(def, copy);
  ASSERT_TRUE(status.ok()) << status << result.dump();
  EXPECT_EQ(result["verified_reload"], true);
  auto expected = image;
  const std::array<uint16_t, 4> changed{0xC155, 0x2056, 0x4078, 0x83BC};
  for (size_t q = 0; q < changed.size(); ++q)
    SetWord(expected, offset + 2 * q, changed[q]);
  EXPECT_EQ(ReadFile(copy), expected);
  const auto refused = dir_ / "refused.sfc";
  for (const auto& patch :
       std::vector<nlohmann::json>{{{"palette", -1}},
                                   {{"palette", 8}},
                                   {{"palette", true}},
                                   {{"palette", 0.5}},
                                   {{"palette", UINT64_MAX}},
                                   {{"id", "auto"}},
                                   {{"before", nullptr}},
                                   {{"before", {0, 0, 0, 0}}},
                                   {{"quads", original}},
                                   {{"words", original}}}) {
    auto invalid = def;
    invalid.merge_patch(patch);
    invoke(invalid, refused);
    EXPECT_FALSE(status.ok()) << invalid;
    EXPECT_FALSE(std::filesystem::exists(refused));
  }
  // Oversized JSON integers must not wrap onto a real tile or matching word.
  auto invalid = def;
  invalid["id"] = (uint64_t{1} << 32) + 0x101;
  invoke(invalid, refused);
  EXPECT_FALSE(status.ok());
  invalid = def;
  invalid["before"][0] = (uint64_t{1} << 32) + original[0];
  invoke(invalid, refused);
  EXPECT_FALSE(status.ok());
  EXPECT_FALSE(std::filesystem::exists(refused));
  EXPECT_EQ(ReadFile(input), image);
}

TEST_F(CopyWriterCommandTest, DefineRefusesTheWholeBatchOnAnyProblem) {
  std::vector<uint8_t> image(0x200000, 0);
  image[0x140145] = 3;
  SetWord(image, kTable + 0x100 * 8, 0x1234);
  const auto input = Save("input.sfc", image);
  Rom rom;
  ASSERT_TRUE(rom.LoadFromFile(input.string()).ok());
  handlers::OverworldTile16DefineCommandHandler handler;
  absl::Status status;
  // Entry 1 is fine; entry 2 has a stale before; entry 3 repeats entry 1.
  const std::string defs =
      R"([{"id":"101","quads":["0001","0002","0003","0004"]},)"
      R"({"id":"100","before":["0000","0000","0000","0000"],)"
      R"("quads":["0001","0002","0003","0004"]},)"
      R"({"id":"101","quads":["0005","0006","0007","0008"]}])";
  const auto out = dir_ / "refused.sfc";
  auto report = RunJson(handler, rom,
                        {"--defs=" + defs, "--out=" + out.string()}, &status);
  EXPECT_TRUE(absl::IsFailedPrecondition(status)) << status;
  EXPECT_EQ(report["problem_count"], 2) << report.dump();
  EXPECT_EQ(report["write_status"], "refused");
  EXPECT_FALSE(std::filesystem::exists(out));
  EXPECT_EQ(ReadFile(input), image);

  // A quadrant list that is not exactly four words is a problem too.
  RunJson(handler, rom, {R"(--defs=[{"id":"102","quads":["0001"]}])"}, &status);
  EXPECT_FALSE(status.ok());
}

TEST_F(CopyWriterCommandTest, DefineOnLyraImageUsesEntry400AndRefreshesCrcs) {
  NativeDirectoryFixture fixture;
  const size_t table = fixture.Entry(400).pc_address;
  ASSERT_NE(table, kTable);
  fixture.Seal();
  const auto input = Save("lyra.sfc", fixture.bytes);
  Rom rom;
  ASSERT_TRUE(rom.LoadFromFile(input.string()).ok());
  handlers::OverworldTile16DefineCommandHandler handler;
  absl::Status status;

  const auto out = dir_ / "lyra_define.sfc";
  auto copy =
      RunJson(handler, rom,
              {R"(--defs=[{"id":"10","quads":["1DC2","1DC3","1DD2","1DD3"]}])",
               "--out=" + out.string()},
              &status);
  ASSERT_TRUE(status.ok()) << status << copy.dump();
  EXPECT_EQ(copy["tile16_table_source"], "lyra_directory_entry_400");
  EXPECT_EQ(copy["lyra_layout"], "valid");
  ASSERT_EQ(copy["lyra_crc_refreshed"].size(), 1u);
  EXPECT_EQ(copy["lyra_crc_refreshed"][0]["id"], 400);
  const auto written = ReadFile(out);
  EXPECT_EQ(Word(written, table + 0x10 * 8), 0x1DC2);
  EXPECT_EQ(Word(written, table + 0x10 * 8 + 6), 0x1DD3);
  const auto reopened = rom::InspectLyraLayout(written.data(), written.size());
  EXPECT_EQ(reopened.presence, rom::LyraLayoutPresence::kValid)
      << reopened.error;
  EXPECT_EQ(ReadFile(input), fixture.bytes);
}

TEST_F(CopyWriterCommandTest,
       DefineAutoSkipsPinsAndOverlayRefsFromAsmRootAndProjectContext) {
  NativeDirectoryFixture fixture;
  fixture.bytes[zelda3::kMap16ExpandedFlagPos] = 0x3D;
  fixture.SeedNativeSpritePrefix();
  fixture.bytes[0x48000] = 0xFF;
  fixture.bytes[zelda3::overworldItemsAddressBank] = 0x1B;
  fixture.Word(0xD8000, 0xFFFF);
  for (int map = 0; map < 192; ++map) {
    fixture.Word(fixture.Entry(23).pc_address + map * 2, 0x8000);
  }
  // Stage an indexed event overlay stream on ov1B writing Tile16 0x12A.
  fixture.bytes[0x77676] = 0x6B;
  const uint32_t stream_pc = 0x078000;  // SNES $0F:8000
  const std::vector<uint8_t> ov_stream = {
      0xA9, 0x2A, 0x01,  // LDA #$012A
      0xA2, 0x04, 0x00,  // LDX #$0004
      0x9D, 0x00, 0x20,  // STA $2000,X
      0x6B,              // RTL
  };
  std::copy(ov_stream.begin(), ov_stream.end(),
            fixture.bytes.begin() + stream_pc);
  fixture.Long(0x77677 + 0x1B * 3, 0x0F8000);
  fixture.Seal();

  const auto input = Save("auto_input.sfc", fixture.bytes);
  Rom rom;
  ASSERT_TRUE(rom.LoadFromFile(input.string()).ok());

  const auto code_root = dir_ / "code";
  std::filesystem::create_directories(code_root / "Data");
  std::filesystem::create_directories(code_root / "Overworld");
  std::ofstream(code_root / "Data" / "tile16_pins.json") << R"({
    "tile16": {
      "126": {"def": "0000000000000000", "policy": "block", "users": ["door_open_l"]},
      "127": {"def": "0000000000000000", "policy": "warn", "users": ["legacy_warn"]}
    }
  })";
  std::ofstream(code_root / "Data" / "overlay_tile16_pins.json") << R"({
    "tile16": {
      "128": {"def": "0000000000000000", "users": ["ov_anim"]}
    }
  })";
  std::ofstream(code_root / "Overworld" / "doors.asm")
      << "!Boat_IslandOpenTile = $0129\n"
      << "OverworldDoorStyles:\n"
      << "  dw $012B\n"
      << "OverworldDoorStyles_end:\n";

  handlers::OverworldTile16DefineCommandHandler handler;
  absl::Status status;
  const std::string auto_defs =
      R"([{"id":"auto","quads":["0001","0002","0003","0004"]},)"
      R"({"id":"auto","quads":["0005","0006","0007","0008"]}])";

  // 1. With --asm-root, 0x126 (tile16_pins block), 0x128 (overlay_tile16_pins),
  //    0x129 (!define), 0x12A (ov1B stream), and 0x12B (DoorStyles dw) are
  //    excluded. Allocation through the ASM root also skips warning-class
  //    consumers (0x127), so 0x12C and 0x12D are the first free IDs.
  auto dry_asm = RunJson(handler, rom,
                         {"--defs=" + auto_defs, "--alloc-from=0x126",
                          "--asm-root=" + code_root.string()},
                         &status);
  ASSERT_TRUE(status.ok()) << status << "\n" << dry_asm.dump();
  EXPECT_EQ(dry_asm["pinned_excluded_count"], 3);
  ASSERT_EQ(dry_asm["tiles"].size(), 2u);
  EXPECT_EQ(dry_asm["tiles"][0]["tile16"], "0x12C");
  EXPECT_EQ(dry_asm["tiles"][1]["tile16"], "0x12D");

  // 2. With --project-context (no --asm-root or --pins), Data/tile16_pins.json
  //    and Data/overlay_tile16_pins.json + ov1B stream are still auto-loaded!
  const auto proj_file = dir_ / "test_project.yaze";
  std::ofstream(proj_file) << "[project]\nname=PinTest\n\n[files]\n"
                           << "rom_filename=" << input.string() << "\n"
                           << "code_folder=" << code_root.string() << "\n";
  auto dry_proj = RunJson(handler, rom,
                          {"--defs=" + auto_defs, "--alloc-from=0x126",
                           "--project-context=" + proj_file.string()},
                          &status);
  ASSERT_TRUE(status.ok()) << status << "\n" << dry_proj.dump();
  EXPECT_EQ(dry_proj["pinned_excluded_count"], 3);
  ASSERT_EQ(dry_proj["tiles"].size(), 2u);
  // 0x126 and 0x128 are skipped; 0x127 (warn) and 0x129 (no --asm-root) taken.
  EXPECT_EQ(dry_proj["tiles"][0]["tile16"], "0x127");
  EXPECT_EQ(dry_proj["tiles"][1]["tile16"], "0x129");
}

TEST_F(CopyWriterCommandTest,
       DefineExplicitIdRefusesPinnedAndEventOverlayWithoutAllowPinned) {
  std::vector<uint8_t> image(0x200000, 0);
  image[0x140145] = 3;  // ZSCustomOverworld v3: expanded tile16
  image[0x77676] = 0x6B;
  const std::vector<uint8_t> ov_stream = {
      0xA9, 0x76, 0x04,  // LDA #$0476
      0x8D, 0x04, 0x20,  // STA $2004
      0x6B,              // RTL
  };
  std::copy(ov_stream.begin(), ov_stream.end(), image.begin() + 0x078000);
  image[0x77677 + 0x1B * 3 + 0] = 0x00;
  image[0x77677 + 0x1B * 3 + 1] = 0x80;
  image[0x77677 + 0x1B * 3 + 2] = 0x0F;  // $0F:8000 -> PC 0x078000

  const auto pins_file = dir_ / "pins.json";
  std::ofstream(pins_file) << R"({
    "tile16": {
      "126": {"def": "0000000000000000", "policy": "block", "users": ["door_open_l"]},
      "DD3": {"def": "0000000000000000", "policy": "warn", "users": ["warn_only"]}
    }
  })";

  const auto input = Save("explicit_guard.sfc", image);
  Rom rom;
  ASSERT_TRUE(rom.LoadFromFile(input.string()).ok());
  handlers::OverworldTile16DefineCommandHandler handler;
  absl::Status status;

  // 1. Overwriting block-pinned 0x126 (even with matching "before") is refused.
  const std::string def_126 =
      R"([{"id":"126","before":["0000","0000","0000","0000"],)"
      R"("quads":["0001","0002","0003","0004"]}])";
  auto r_pin =
      RunJson(handler, rom,
              {"--defs=" + def_126, "--pins=" + pins_file.string()}, &status);
  EXPECT_TRUE(absl::IsFailedPrecondition(status)) << status;
  EXPECT_EQ(r_pin["problem_count"], 1) << r_pin.dump();
  EXPECT_EQ(r_pin["pinned_excluded_count"], 2);
  EXPECT_EQ(r_pin["write_status"], "refused");

  // 2. Overwriting event-overlay-used 0x476 is refused even without --pins.
  const std::string def_476 =
      R"([{"id":"476","quads":["0001","0002","0003","0004"]}])";
  auto r_ov = RunJson(handler, rom, {"--defs=" + def_476}, &status);
  EXPECT_TRUE(absl::IsFailedPrecondition(status)) << status;
  EXPECT_EQ(r_ov["problem_count"], 1) << r_ov.dump();
  EXPECT_EQ(r_ov["pinned_excluded_count"], 1);

  // 3. Warn-only pin 0xDD3 remains writable without --allow-pinned.
  const std::string def_dd3 =
      R"([{"id":"DD3","quads":["0001","0002","0003","0004"]}])";
  auto r_warn =
      RunJson(handler, rom,
              {"--defs=" + def_dd3, "--pins=" + pins_file.string()}, &status);
  EXPECT_TRUE(status.ok()) << status << r_warn.dump();

  // 4. --allow-pinned permits intentional override of both 0x126 and 0x476.
  const auto out = dir_ / "allowed.sfc";
  const std::string both =
      R"([{"id":"126","before":["0000","0000","0000","0000"],)"
      R"("quads":["0001","0002","0003","0004"]},)"
      R"({"id":"476","quads":["0005","0006","0007","0008"]}])";
  auto r_ok = RunJson(handler, rom,
                      {"--defs=" + both, "--pins=" + pins_file.string(),
                       "--allow-pinned", "--out=" + out.string()},
                      &status);
  ASSERT_TRUE(status.ok()) << status << r_ok.dump();
  EXPECT_EQ(Word(ReadFile(out), kTable + 0x126 * 8), 0x0001);
  EXPECT_EQ(Word(ReadFile(out), kTable + 0x476 * 8), 0x0005);
}

TEST_F(CopyWriterCommandTest,
       DefineAutoRespectsPinLedgersConsistentWithCatalogUnusedOnly) {
  NativeDirectoryFixture fixture;
  fixture.SeedNativeSpritePrefix();
  fixture.bytes[zelda3::overworldItemsAddressBank] = 0x1B;
  fixture.Word(0xD8000, 0xFFFF);
  for (int map = 0; map < 192; ++map) {
    fixture.Word(fixture.Entry(23).pc_address + map * 2, 0x8000);
  }
  fixture.UpgradeToRevision4();
  fixture.AddAuthoringMetadata();
  fixture.AddPageTile16(16);

  // Fill every map with Tile32 #0 = [0, 0, 0, 0] so IDs >= 1 are unplaced.
  const size_t stream_pc = 0x240100;
  fixture.bytes[stream_pc + 0] = 0xE4;
  fixture.bytes[stream_pc + 1] = 0xFF;
  fixture.bytes[stream_pc + 2] = 0x00;
  fixture.bytes[stream_pc + 3] = 0xFF;
  for (int m = 0; m < 192; ++m) {
    fixture.Long(fixture.Entry(20).pc_address + m * 3,
                 NativeDirectoryFixture::Snes(stream_pc));
    fixture.Long(fixture.Entry(21).pc_address + m * 3,
                 NativeDirectoryFixture::Snes(stream_pc));
  }
  // Valid empty RTL overlay streams for maps $00..$9F.
  const size_t rtl_pc = 0x078100;
  fixture.bytes[rtl_pc] = 0x6B;
  for (int map = 0; map < overworld::kOverlayStreamMapCount; ++map) {
    fixture.Long(overworld::kOverlayStreamPointerPc + map * 3,
                 NativeDirectoryFixture::Snes(rtl_pc));
  }
  fixture.Seal();

  // Create a repo tree with Data/tile16_pins.json (pinning 0x126, 0x1A9,
  // 0x1BB, 0x476, and warn-only 0x127) and a Roms/ copy inside it.
  const auto repo_dir = dir_ / "repo";
  std::filesystem::create_directories(repo_dir / "Data");
  std::filesystem::create_directories(repo_dir / "Roms");
  {
    std::ofstream pins(repo_dir / "Data" / "tile16_pins.json");
    pins << R"({"tile16": {
      "126": {"def": "0000000000000000", "policy": "block", "users": ["Overworld/entrances.asm:OverworldDoorStyles"]},
      "127": {"def": "0000000000000000", "policy": "warn",  "users": ["legacy"]},
      "1A9": {"def": "0000000000000000", "policy": "block", "users": ["Overworld/entrances.asm:OverworldDoorStyles"]},
      "1BB": {"def": "0000000000000000", "policy": "block", "users": ["Overworld/entrances.asm:OverworldDoorStyles"]},
      "476": {"def": "0000000000000000", "policy": "block", "users": ["Overworld/entrances.asm:OverworldDoorStyles"]}
    }})";
  }
  {
    std::ofstream asm_file(repo_dir / "entrances.asm");
    asm_file << "OverworldDoorStyles:\n  dw $0126, $01A9, $01BB, $0476\n";
  }

  const auto rom_path = repo_dir / "Roms" / "edit.sfc";
  {
    std::ofstream out(rom_path, std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char*>(fixture.bytes.data()),
              static_cast<std::streamsize>(fixture.bytes.size()));
  }
  Rom rom;
  ASSERT_TRUE(rom.LoadFromFile(rom_path.string()).ok());

  const std::string defs =
      R"([{"id":"auto","quads":["0001","0002","0003","0004"]}])";
  handlers::OverworldTile16DefineCommandHandler define;
  absl::Status status;

  // 1. Without --asm-root: discovers <repo>/Data/tile16_pins.json from ROM dir.
  // 0x126 is blocked -> allocates 0x127 (warn-only).
  auto without_asm = RunJson(
      define, rom,
      {"--defs=" + defs, "--alloc-from=126", "--allow-lyra-layout-writes"},
      &status);
  ASSERT_TRUE(status.ok()) << status << without_asm.dump();
  EXPECT_EQ(without_asm["pinned_excluded_count"], 4);
  EXPECT_EQ(without_asm["tiles"][0]["tile16"], "0x127");

  // 2. With --asm-root: respects both Data/tile16_pins.json and ASM constants;
  // allocation through the ASM root also skips the warn-only 0x127.
  auto with_asm =
      RunJson(define, rom,
              {"--defs=" + defs, "--alloc-from=126",
               "--allow-lyra-layout-writes", "--asm-root=" + repo_dir.string()},
              &status);
  ASSERT_TRUE(status.ok()) << status << with_asm.dump();
  EXPECT_EQ(with_asm["tiles"][0]["tile16"], "0x128");

  // 3. Even on an isolated ROM outside repo_dir, --asm-root blocks 0x126/1A9/1BB/476.
  const auto isolated_path = Save("isolated.sfc", fixture.bytes);
  Rom isolated_rom;
  ASSERT_TRUE(isolated_rom.LoadFromFile(isolated_path.string()).ok());
  auto isolated_auto =
      RunJson(define, isolated_rom,
              {"--defs=" + defs, "--alloc-from=126",
               "--allow-lyra-layout-writes", "--asm-root=" + repo_dir.string()},
              &status);
  ASSERT_TRUE(status.ok()) << status << isolated_auto.dump();
  EXPECT_EQ(isolated_auto["tiles"][0]["tile16"], "0x128");

  // 4. Consistent with overworld-tile-catalog --unused-only: 0x126/1A9/1BB/476
  // are classified overlay_or_asm_pinned and never returned as unused.
  handlers::OverworldTileCatalogCommandHandler catalog;
  auto unused_json = RunJson(
      catalog, isolated_rom,
      {"--unused-only", "--top=0", "--asm-root=" + repo_dir.string()}, &status);
  ASSERT_TRUE(status.ok()) << status << unused_json.dump();
  const auto& body = unused_json.contains("Overworld Tile Abstraction Catalog")
                         ? unused_json["Overworld Tile Abstraction Catalog"]
                         : unused_json;
  bool saw_126 = false;
  bool saw_127 = false;
  for (const auto& entry : body["tile16"]) {
    const std::string tid = entry["tile16"];
    if (tid == "0x126" || tid == "0x1A9" || tid == "0x1BB" || tid == "0x476") {
      saw_126 = true;
    }
    if (tid == "0x127") {
      saw_127 = true;
    }
  }
  EXPECT_FALSE(saw_126);
  EXPECT_TRUE(saw_127);
}

}  // namespace
}  // namespace yaze::cli
