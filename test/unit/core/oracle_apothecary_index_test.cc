#include "hacks/oracle/oracle_apothecary_index.h"

#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <future>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "core/custom_gfx_manifest.h"
#include "fixtures/expanded_overworld/native_directory_fixture.h"
#include "hacks/oracle/oracle_line_reader.h"
#include "hacks/oracle/oracle_progression.h"
#include "nlohmann/json.hpp"
#include "rom/rom.h"
#include "rom/snes.h"
#include "zelda3/dungeon/dungeon_rom_addresses.h"
#include "zelda3/dungeon/dungeon_room_layout.h"
#include "zelda3/game_data.h"
#include "zelda3/overworld/overworld_sprite_io.h"

namespace yaze::core {
namespace {

namespace fs = std::filesystem;
using json = nlohmann::json;

class ScopedTempDir {
 public:
  explicit ScopedTempDir(const std::string& name) {
    path_ = fs::temp_directory_path() /
            ("yaze_apothecary_test_" + name + "_" +
             std::to_string(reinterpret_cast<uintptr_t>(this)));
    fs::remove_all(path_);
    fs::create_directories(path_);
  }
  ~ScopedTempDir() {
    std::error_code ec;
    fs::remove_all(path_, ec);
  }
  const fs::path& path() const { return path_; }

 private:
  fs::path path_;
};

void WriteTextFile(const fs::path& path, std::string_view text) {
  fs::create_directories(path.parent_path());
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  ASSERT_TRUE(out.is_open()) << path;
  out.write(text.data(), static_cast<std::streamsize>(text.size()));
  out.flush();
  ASSERT_TRUE(out.good());
}

void WriteBinaryFile(const fs::path& path, const std::vector<uint8_t>& bytes) {
  fs::create_directories(path.parent_path());
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  ASSERT_TRUE(out.is_open()) << path;
  out.write(reinterpret_cast<const char*>(bytes.data()),
            static_cast<std::streamsize>(bytes.size()));
  out.flush();
  ASSERT_TRUE(out.good());
}

// Builds a minimal 2 MiB unexpanded ROM image containing valid OW sprite
// tables, room sprite pointers, and a 2-record chest table.
Rom BuildSyntheticTestRom() {
  std::vector<uint8_t> data(0x200000, 0x00);
  // Write standard LoROM checksum complement so header probes stay sane.
  data[0x7FDC] = 0xFF;
  data[0x7FDD] = 0xFF;
  data[0x7FDE] = 0x00;
  data[0x7FDF] = 0x00;

  // Shared empty OW sprite terminator at PC 0x4CB41 -> SNES $09:CB41.
  // Empty room sprite streams start with a SortSprites mode byte + 0xFF
  // terminator, so keep them separate at PC 0x4CB50 -> SNES $09:CB50.
  constexpr int kEmptyOwPc = 0x4CB41;
  data[kEmptyOwPc] = 0xFF;
  constexpr int kEmptyRoomPc = 0x4CB50;
  data[kEmptyRoomPc] = 0x00;
  data[kEmptyRoomPc + 1] = 0xFF;

  // Each vanilla light-world screen owns its sprite list. Dark-world screens
  // share this parent table and add their own world offset.
  std::fill_n(data.begin() + zelda3::kOverworldScreenSize, 128, 1);
  for (int map = 0; map < 64; ++map)
    data[zelda3::kOverworldMapParentId + map] = map;

  auto write_word = [&](int pc, uint16_t val) {
    data[pc] = static_cast<uint8_t>(val & 0xFF);
    data[pc + 1] = static_cast<uint8_t>((val >> 8) & 0xFF);
  };

  // Vanilla OW sprite tables (0x4C881:64, 0x4C901:144, 0x4CA21:144)
  for (int i = 0; i < 64; ++i)
    write_word(0x4C881 + i * 2, 0xCB41);
  for (int i = 0; i < 144; ++i)
    write_word(0x4C901 + i * 2, 0xCB41);
  for (int i = 0; i < 144; ++i)
    write_word(0x4CA21 + i * 2, 0xCB41);

  // OW area 0x05 phase 1 sprite $2D (Darknut) at (nx=6, ny=4) -> PC 0x4CC00.
  write_word(0x4C901 + 0x05 * 2, 0xCC00);
  data[0x4CC00] = 0x04;  // ny
  data[0x4CC01] = 0x06;  // nx
  data[0x4CC02] = 0x2D;  // sprite ID
  data[0x4CC03] = 0xFF;

  // Room sprite table pointer at kRoomsSpritePointer ($09:D62E -> PC 0x4D62E)
  write_word(zelda3::kRoomsSpritePointer, 0xD62E);
  for (int r = 0; r < zelda3::kNumberOfRooms; ++r) {
    write_word(0x4D62E + r * 2, 0xCB50);
  }
  // Room 0x001 sprite $2D at (7, 5) -> PC 0x4CE00 ($09:CE00)
  write_word(0x4D62E + 1 * 2, 0xCE00);
  data[0x4CE00] = 0x00;  // SortSprites mode
  data[0x4CE01] = 0x05;  // y
  data[0x4CE02] = 0x07;  // x
  data[0x4CE03] = 0x2D;  // sprite ID
  data[0x4CE04] = 0xFF;

  // Chest table: kChestsDataPointer1 -> $0A:8000 (PC 0x50000), 2 records (6 B)
  write_word(zelda3::kChestsLengthPointer, 6);
  data[zelda3::kChestsDataPointer1 + 0] = 0x00;
  data[zelda3::kChestsDataPointer1 + 1] = 0x80;
  data[zelda3::kChestsDataPointer1 + 2] = 0x0A;
  // Record 0: Room 0x001, small chest, item 0x07 (Rod/Slingshot)
  write_word(0x50000, 0x0001);
  data[0x50002] = 0x07;
  // Record 1: Room 0x002, big chest, item 0x34
  write_word(0x50003, 0x8002);
  data[0x50005] = 0x34;

  Rom rom;
  Rom::LoadOptions opts;
  opts.load_resource_labels = false;
  auto st = rom.LoadFromData(data, opts);
  EXPECT_TRUE(st.ok()) << st;
  return rom;
}

TEST(OracleApothecaryIndexTest, CanonicalBeatsAndProgressionEvaluation) {
  const auto& beats = CanonicalApothecaryBeats();
  ASSERT_EQ(beats.size(), 13u);
  EXPECT_EQ(beats.front().id, "B01_INTRO");
  EXPECT_EQ(beats.back().id, "B13_FORTRESS_FINALE");

  OracleProgressionState state;
  EXPECT_FALSE(IsApothecaryBeatSatisfied("B01_INTRO", state));
  EXPECT_FALSE(IsApothecaryBeatSatisfied("B02_D1", state));

  state.game_state = 1;
  state.crystal_bitfield =
      OracleProgressionState::kCrystalD1 | OracleProgressionState::kCrystalD4;
  state.pendants = 0x01;
  EXPECT_TRUE(IsApothecaryBeatSatisfied("B01_INTRO", state));
  EXPECT_TRUE(IsApothecaryBeatSatisfied("B02_D1", state));
  EXPECT_TRUE(IsApothecaryBeatSatisfied("B06_HARBOR_S1", state));
  EXPECT_TRUE(IsApothecaryBeatSatisfied("B07_D4", state));
  EXPECT_FALSE(IsApothecaryBeatSatisfied("B13_FORTRESS_FINALE", state));
}

TEST(OracleApothecaryIndexTest, DecodeCustomGfxLiveSheetFrom4BppBinAndPal) {
  ScopedTempDir tmp("live_4bpp");
  const fs::path code_root = tmp.path() / "code";
  const fs::path bin_rel = "Data/graphics/darknut.bin";
  const fs::path pal_rel = "Data/graphics/darknut.pal";

  // 1 page of 64 4bpp tiles = 64 * 32 = 2048 bytes. Set tile 0 pixel (0,0) to
  // color index 0x0F (all 4 bitplanes bit 7 set in row 0).
  std::vector<uint8_t> bin(2048, 0x00);
  bin[0] = 0x80;   // bp0 row 0
  bin[1] = 0x80;   // bp1 row 0
  bin[16] = 0x80;  // bp2 row 0
  bin[17] = 0x80;  // bp3 row 0
  WriteBinaryFile(code_root / bin_rel, bin);

  // 16 BGR555 colors: entry 0 = black (transparent), entry 15 = pure green
  // (0b0_00000_11111_00000 = 0x03E0).
  std::vector<uint8_t> pal(32, 0x00);
  pal[30] = 0xE0;
  pal[31] = 0x03;
  WriteBinaryFile(code_root / pal_rel, pal);

  const std::string manifest_json = R"({
    "schema_version": 1,
    "assets": [{
      "id": "darknut",
      "label": "Darknut 4BPP",
      "bpp": 4,
      "yaze_4bpp_bin": "Data/graphics/darknut.bin",
      "yaze_pal": "Data/graphics/darknut.pal",
      "tile_layout": {
        "pages": [{"offset": 0, "hex": "0xE0", "label": "Sheet 0"}]
      }
    }]
  })";
  const fs::path manifest_path =
      code_root / CustomGfxManifest::kDefaultRelativePath;
  WriteTextFile(manifest_path, manifest_json);

  auto manifest_or = CustomGfxManifest::LoadFromFile(manifest_path, code_root);
  ASSERT_TRUE(manifest_or.ok()) << manifest_or.status();
  ASSERT_EQ(manifest_or->assets.size(), 1u);

  auto sheet_or =
      DecodeCustomGfxLiveSheet(*manifest_or, manifest_or->assets[0], 0);
  ASSERT_TRUE(sheet_or.ok()) << sheet_or.status();
  EXPECT_EQ(sheet_or->width, 128);
  EXPECT_EQ(sheet_or->height, 32);
  EXPECT_EQ(sheet_or->bpp, 4);
  EXPECT_EQ(sheet_or->indexed_pixels[0], 15);
  EXPECT_EQ(sheet_or->indexed_pixels[1], 0);
  ASSERT_EQ(sheet_or->palette_rgba.size(), 16u);
  EXPECT_EQ(sheet_or->palette_rgba[0].a, 0);
  EXPECT_EQ(sheet_or->palette_rgba[15].r, 0);
  EXPECT_EQ(sheet_or->palette_rgba[15].g, 255);
  EXPECT_EQ(sheet_or->palette_rgba[15].b, 0);
  EXPECT_EQ(sheet_or->palette_rgba[15].a, 255);
}

TEST(OracleApothecaryIndexTest, ScansLiveRomOwUwPlacementsAndChests) {
  Rom rom = BuildSyntheticTestRom();
  ASSERT_TRUE(rom.is_loaded());

  auto scan_or = ScanRomPlacements(&rom);
  ASSERT_TRUE(scan_or.ok()) << scan_or.status();
  EXPECT_TRUE(scan_or->rom_loaded);
  EXPECT_GE(scan_or->ow_maps_scanned, 64);
  EXPECT_EQ(scan_or->uw_rooms_scanned, zelda3::kNumberOfRooms);
  EXPECT_EQ(scan_or->total_ow_placements, 1);
  EXPECT_EQ(scan_or->total_uw_placements, 1);

  ASSERT_TRUE(scan_or->placements_by_sprite.contains(0x2D));
  const auto& darknut_locs = scan_or->placements_by_sprite.at(0x2D);
  ASSERT_EQ(darknut_locs.size(), 2u);
  EXPECT_EQ(darknut_locs[0].kind, ApothecaryPlacement::Kind::kOverworld);
  EXPECT_EQ(darknut_locs[0].target, "ow:0x05");
  EXPECT_EQ(darknut_locs[1].kind, ApothecaryPlacement::Kind::kUnderworld);
  EXPECT_EQ(darknut_locs[1].target, "room:0x001");

  ASSERT_EQ(scan_or->all_chests.size(), 2u);
  EXPECT_EQ(scan_or->all_chests[0].room_id, 0x001);
  EXPECT_EQ(scan_or->all_chests[0].item_id, 0x07);
  EXPECT_FALSE(scan_or->all_chests[0].big_chest);
  EXPECT_EQ(scan_or->all_chests[1].room_id, 0x002);
  EXPECT_EQ(scan_or->all_chests[1].item_id, 0x34);
  EXPECT_TRUE(scan_or->all_chests[1].big_chest);
}

TEST(OracleApothecaryIndexTest, ScansNativeActorBankAndSplitLastRoom) {
  test::native_overworld::NativeDirectoryFixture f;
  f.SeedNativeSpritePrefix();
  const size_t actors = f.Entry(100).pc_address;
  f.bytes[actors + 1] = 25;
  f.bytes[actors + 2] = 18;
  f.bytes[actors + 3] = 0xAB;
  f.bytes[actors + 4] = 0xFF;
  f.Word(f.Entry(17).pc_address + 2 * 0xA4, 0x8001);

  // OOSR v2 has independent sprite tables for rooms $128 and $140 onward.
  const size_t d = zelda3::kExpandedRoomMetadataPc;
  std::copy(zelda3::kExpandedRoomMetadataMagic.begin(),
            zelda3::kExpandedRoomMetadataMagic.end(), f.bytes.begin() + d);
  f.Word(d + 4, 2);
  f.Word(d + 6, 0x150);
  f.Long(d + 8, zelda3::kOosrV1SpritePointersSnes);
  f.Long(d + 12, zelda3::kOosrV1MessageIdsSnes);
  f.Word(d + 16, 0xFF);
  f.Word(d + 18, 0x140);
  f.Long(d + 20, zelda3::kOosrV2HeaderPointersSnes);
  f.Long(d + 24, zelda3::kOosrV2SpritePointersSnes);
  f.Long(d + 28, zelda3::kOosrV2MessageIdsSnes);
  f.Word(zelda3::kRoomsSpritePointer, 0xD62E);
  const auto layout = zelda3::ResolveDungeonRoomLayout(f.bytes);
  ASSERT_TRUE(layout.ok()) << layout.status();
  for (int room = 0; room < layout->room_count; ++room) {
    const auto slot =
        zelda3::ResolveRoomSpritePointerSlot(f.bytes, 0x4D62E, room);
    ASSERT_TRUE(slot.ok()) << slot.status();
    f.Word(slot->slot_pc, room == 0x14F ? 0xD581 : 0xD57F);
  }
  f.bytes[0x4D580] = 0xFF;
  f.bytes[0x4D582] = 1;
  f.bytes[0x4D583] = 2;
  f.bytes[0x4D584] = 0x53;
  f.bytes[0x4D585] = 0xFF;
  f.Seal();
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(f.bytes).ok());
  const auto scan = ScanRomPlacements(&rom);
  ASSERT_TRUE(scan.ok()) << scan.status();
  EXPECT_EQ(scan->uw_rooms_scanned, 336);
  ASSERT_TRUE(scan->placements_by_sprite.contains(0xAB));
  EXPECT_EQ(scan->placements_by_sprite.at(0xAB).front().target, "ow:0xA4");
  ASSERT_TRUE(scan->placements_by_sprite.contains(0x53));
  EXPECT_EQ(scan->placements_by_sprite.at(0x53).front().target, "room:0x14F");

  // A stale directory CRC (another tool edited the actor bank) loads with a
  // warning. The edited row is read; it is never reported as an empty list.
  f.bytes[actors + 3] = 0xAC;
  ASSERT_TRUE(rom.LoadFromData(f.bytes).ok());
  const auto stale = ScanRomPlacements(&rom);
  ASSERT_TRUE(stale.ok()) << stale.status();
  EXPECT_FALSE(stale->placements_by_sprite.contains(0xAB));
  ASSERT_TRUE(stale->placements_by_sprite.contains(0xAC));
  EXPECT_EQ(stale->placements_by_sprite.at(0xAC).front().target, "ow:0xA4");
}

TEST(OracleApothecaryIndexTest, InspectsNightRosterOverriddenByBuild) {
  test::native_overworld::NativeDirectoryFixture f;
  f.SeedNativeSpritePrefix();
  f.UpgradeToRevision4();
  // The night roster on a compiled Oracle image can differ from the source
  // identity saved for that same slot. Only the runtime bytes can be counted.
  rom::NativeOverworldAuthoringMetadata metadata;
  metadata.next_placement_id = 2;
  metadata.placements = {
      {1, rom::NativePlacementState::kBound,
       rom::NativeAuthoringSpritePlacement{2, 0x1A, 0, {17, 6, 0x45}}}};
  f.Word(f.Entry(18).pc_address + 2 * 0x1A, 0xCF03);
  f.Word(0x1416B8 + 2 * 0x1A, 0xCF03);
  const std::array<uint8_t, 4> roster = {17, 6, 0xCD, 0xFF};
  std::copy(roster.begin(), roster.end(), f.bytes.begin() + 0x4CF03);
  f.AddAuthoringMetadata(metadata);

  Rom image;
  ASSERT_TRUE(image.LoadFromData(f.bytes).ok());
  auto model =
      zelda3::Overworld::InspectEntities(&image, /*sprites_only=*/true);
  ASSERT_TRUE(model.ok()) << model.status();
  const auto& night = (*model)->sprites(2);
  ASSERT_EQ(night.size(), 1u);
  EXPECT_EQ(night[0].map_id(), 0x1A);
  EXPECT_EQ(night[0].id(), 0xCD);
  EXPECT_FALSE(night[0].placement_id());
}

TEST(OracleApothecaryIndexTest, UnknownItemDoesNotDisplayGenericHudSheet) {
  zelda3::GameData game_data;
  game_data.raw_gfx_sheets[0x6E].assign(128 * 32, 3);
  EXPECT_FALSE(DecodeRomItemSheet(0x07, &game_data).ok());
}

TEST(OracleApothecaryIndexTest, LoadsCatalogManifestQueueAndReconcilesRom) {
  ScopedTempDir tmp("full_load");
  const fs::path code_root = tmp.path() / "code";
  const fs::path board_dir = tmp.path() / "board";
  const fs::path queue_md = tmp.path() / "QUEUE.md";

  WriteTextFile(code_root / "Data/sprite_catalog.json",
                R"({
        "schema": "oracle_sprite_catalog_v1",
        "sprites": {
          "$2D": {
            "id_hex": "$2D",
            "id_dec": 45,
            "primary_name": "Sprite_Darknut",
            "yaze_label": "Darknut",
            "group": "darknut",
            "paths": ["Sprites/Enemies/darknut.asm"],
            "variants": [{"name": "Darknut", "world_scope": "UW", "room_scope": "D3"}]
          }
        }
      })");

  WriteTextFile(code_root / CustomGfxManifest::kDefaultRelativePath,
                R"({
        "schema_version": 1,
        "assets": [{
          "id": "darknut",
          "label": "Darknut 4BPP",
          "bpp": 4,
          "yaze_4bpp_bin": "Data/graphics/darknut.bin",
          "compiled_4bpp": "Data/graphics/darknut.4bpp"
        }]
      })");

  WriteTextFile(board_dir / "atlas.json",
                R"({
        "tracker": {
          "items": [{
            "id": "fire_rod",
            "name": "Fire Rod",
            "beat": "B02_D1",
            "location": "D1 Room 0x001",
            "receipt": "0x07",
            "sram": "$7EF345"
          }]
        }
      })");

  WriteTextFile(queue_md, R"(
## Approved & Active Roadmap
| Item | Status | Notes |
|---|---|---|
| **Golden Deku Relic** | Approved | New 4BPP pickup icon |
)");

  Rom rom = BuildSyntheticTestRom();
  ApothecaryIndexLoadOptions opts;
  opts.code_root = code_root;
  opts.board_dir = board_dir;
  opts.queue_md_path = queue_md;
  opts.rom = &rom;

  auto idx_or = ApothecaryIndex::Load(opts);
  ASSERT_TRUE(idx_or.ok()) << idx_or.status();
  const auto& idx = *idx_or;
  EXPECT_TRUE(idx.rom_loaded);

  const auto* darknut = idx.FindEntry("sprite-$2d");
  ASSERT_NE(darknut, nullptr);
  EXPECT_EQ(darknut->format, ApothecaryFormat::k4Bpp);
  EXPECT_EQ(darknut->manifest_id, "darknut");
  EXPECT_TRUE(darknut->live_rom_scanned);
  EXPECT_EQ(darknut->placements.size(), 2u);
  EXPECT_EQ(darknut->primary_target, "ow:0x05");
  ASSERT_TRUE(darknut->candidate.has_value());
  EXPECT_EQ(darknut->candidate->id, "cand-darknut");

  const auto* rod = idx.FindEntry("item-fire_rod");
  ASSERT_NE(rod, nullptr);
  ASSERT_EQ(rod->tracker_items.size(), 1u);
  EXPECT_TRUE(rod->tracker_items[0].reconciled_with_rom);
  EXPECT_EQ(rod->tracker_items[0].room_id, 0x001);
  EXPECT_EQ(rod->primary_target, "room:0x001");

  const auto* golden = idx.FindEntry("cand-golden-deku-relic");
  ASSERT_NE(golden, nullptr);
  EXPECT_EQ(golden->format, ApothecaryFormat::kCandidate);
}

TEST(OracleApothecaryIndexTest,
     ConcurrentOfflineReviewsKeepEveryVerdictAndUpdate) {
  ScopedTempDir tmp("concurrent-feedback");
  std::promise<void> start;
  auto ready = start.get_future().share();
  std::vector<std::future<ApothecaryFeedbackSubmitResult>> writers;
  for (int i = 0; i < 12; ++i) {
    writers.push_back(std::async(std::launch::async, [&, i] {
      ready.wait();
      ApothecaryFeedbackRecord record;
      record.verdict = "audition";
      return SubmitApothecaryFeedback(tmp.path(), "sprite-" + std::to_string(i),
                                      record);
    }));
  }
  start.set_value();
  for (auto& writer : writers) {
    auto result = writer.get();
    ASSERT_TRUE(result.ok) << result.message;
  }
  auto records =
      LoadApothecaryFeedback(tmp.path() / "apothecary_feedback.json");
  ASSERT_TRUE(records.ok()) << records.status();
  std::ifstream updates(tmp.path() / "updates.jsonl");
  std::set<std::string> refs;
  for (std::string line; std::getline(updates, line);) {
    refs.insert(json::parse(line).at("ref").get<std::string>());
  }
  for (int i = 0; i < 12; ++i) {
    auto id = "sprite-" + std::to_string(i);
    EXPECT_TRUE(records->contains(id));
    EXPECT_TRUE(refs.contains("/apothecary?q=" + id));
  }
}

TEST(OracleApothecaryIndexTest, FeedbackSyncsOnlineAndFallsBackOffline) {
  ScopedTempDir tmp("feedback");
  const fs::path board_dir = tmp.path() / "board";

  // 1. Failing transport -> persists atomically to local apothecary_feedback.json
  //    and appends updates.jsonl.
  int calls = 0;
  std::string posted_url;
  ApothecaryHttpPostFn failing_http =
      [&](const std::string& url,
          const std::string&) -> absl::StatusOr<std::pair<int, std::string>> {
    ++calls;
    posted_url = url;
    return absl::UnavailableError("connection refused");
  };

  ApothecaryFeedbackRecord offline_rec;
  offline_rec.verdict = "approve_4bpp";
  offline_rec.beat_id = "B05_D3";
  offline_rec.target_world = "uw";
  offline_rec.note = "Looks crisp in D3 Garrison";
  auto res1 = SubmitApothecaryFeedback(board_dir, "sprite-$2d", offline_rec,
                                       failing_http);
  EXPECT_TRUE(res1.ok);
  EXPECT_FALSE(res1.synced_remote);
  EXPECT_TRUE(res1.saved_local);
  EXPECT_EQ(calls, 1);
  EXPECT_EQ(posted_url, "http://127.0.0.1:55260/api/apothecary/feedback");

  auto loaded_or =
      LoadApothecaryFeedback(board_dir / "apothecary_feedback.json");
  ASSERT_TRUE(loaded_or.ok()) << loaded_or.status();
  ASSERT_TRUE(loaded_or->contains("sprite-$2d"));
  EXPECT_EQ(loaded_or->at("sprite-$2d").verdict, "approve_4bpp");
  EXPECT_EQ(loaded_or->at("sprite-$2d").beat_id, "B05_D3");
  EXPECT_EQ(loaded_or->at("sprite-$2d").note, "Looks crisp in D3 Garrison");

  std::ifstream uin(board_dir / "updates.jsonl");
  ASSERT_TRUE(uin.is_open());
  std::string line;
  ASSERT_TRUE(std::getline(uin, line));
  auto parsed_update = json::parse(line);
  EXPECT_EQ(parsed_update.value("agent", ""), "scawful");
  EXPECT_EQ(parsed_update.value("ref", ""), "/apothecary?q=sprite-$2d");

  // 2. Online HTTP transport returning 200 -> reports synced_remote=true.
  ApothecaryHttpPostFn ok_http = [&](const std::string&,
                                     const std::string& body)
      -> absl::StatusOr<std::pair<int, std::string>> {
    json req = json::parse(body);
    return std::make_pair(200, json{{"ok", true},
                                    {"feedback",
                                     {{"verdict", req["verdict"]},
                                      {"beat_id", req["beat_id"]},
                                      {"target_world", req["target_world"]},
                                      {"note", req["note"]},
                                      {"updated_at", "2026-11-27T18:00:00Z"}}}}
                                   .dump());
  };
  ApothecaryFeedbackRecord online_rec;
  online_rec.verdict = "audition";
  online_rec.beat_id = "B09_S2_D6";
  online_rec.target_world = "uw";
  online_rec.note = "Test in room 0x090";
  auto res2 = SubmitApothecaryFeedback(board_dir, "cand-king-dodongo",
                                       online_rec, ok_http);
  EXPECT_TRUE(res2.ok);
  EXPECT_TRUE(res2.synced_remote);
  EXPECT_EQ(res2.record.updated_at, "2026-11-27T18:00:00Z");

  // 3. Invalid verdict is rejected cleanly without touching files.
  ApothecaryFeedbackRecord invalid_rec;
  invalid_rec.verdict = "bad_verdict";
  auto res3 =
      SubmitApothecaryFeedback(board_dir, "sprite-$2d", invalid_rec, nullptr);
  EXPECT_FALSE(res3.ok);
}

TEST(OracleApothecaryIndexTest, LineReaderHelperStripsOneTrailingCr) {
  yaze::hacks::oracle::StripTrailingCr(nullptr);

  std::string s = "abc\r";
  yaze::hacks::oracle::StripTrailingCr(&s);
  EXPECT_EQ(s, "abc");

  // LF control unchanged.
  yaze::hacks::oracle::StripTrailingCr(&s);
  EXPECT_EQ(s, "abc");

  // Strips at most one trailing CR.
  s = "abc\r\r";
  yaze::hacks::oracle::StripTrailingCr(&s);
  EXPECT_EQ(s, "abc\r");

  s = "\r";
  yaze::hacks::oracle::StripTrailingCr(&s);
  EXPECT_EQ(s, "");

  auto read_all = [](const std::string& input) {
    std::istringstream in(input);
    std::vector<std::string> lines;
    std::string line;
    while (yaze::hacks::oracle::GetLineStrippingCr(in, line)) {
      lines.push_back(line);
    }
    return lines;
  };

  const std::vector<std::string> lf_lines = read_all("alpha\n\nbeta\ngamma");
  const std::vector<std::string> crlf_lines =
      read_all("alpha\r\n\r\nbeta\r\ngamma\r");
  EXPECT_EQ(lf_lines, (std::vector<std::string>{"alpha", "", "beta", "gamma"}));
  EXPECT_EQ(crlf_lines, lf_lines);

  const std::vector<std::string> double_cr = read_all("two\r\r\n");
  EXPECT_EQ(double_cr, (std::vector<std::string>{"two\r"}));
}

TEST(OracleApothecaryIndexTest, CrlfRegistryCsvAndSpriteAsmMatchLf) {
  const std::string csv_lf =
      "\n"
      "id,name,display_label,group,paths,world_scope,room_scope,subtype,notes\n"
      "$2D,Sprite_Darknut,Darknut,darknut,Sprites/Enemies/darknut.asm,UW,D3,,"
      "Armored guard\n"
      "$2E,Sprite_Slime,Slime,slime,Sprites/Enemies/slime.asm,OW,Overworld,,"
      "Vanilla 3BPP\n";
  const std::string csv_crlf =
      "\r\n"
      "id,name,display_label,group,paths,world_scope,room_scope,subtype,"
      "notes\r\n"
      "$2D,Sprite_Darknut,Darknut,darknut,Sprites/Enemies/darknut.asm,UW,D3,,"
      "Armored guard\r\n"
      "$2E,Sprite_Slime,Slime,slime,Sprites/Enemies/slime.asm,OW,Overworld,,"
      "Vanilla 3BPP\r\n";

  const std::string darknut_asm_lf =
      "; Darknut 4BPP sheet\n"
      "incbin \"darknut.4bpp\"\n";
  const std::string darknut_asm_crlf =
      "; Darknut 4BPP sheet\r\n"
      "incbin \"darknut.4bpp\"\r\n";

  const std::string slime_asm_lf =
      "Sprite_Slime:\n"
      "  RTS\n";
  const std::string slime_asm_crlf =
      "Sprite_Slime:\r\n"
      "  RTS\r\n";

  auto load_from = [](const fs::path& root, std::string_view csv,
                      std::string_view darknut_asm,
                      std::string_view slime_asm) {
    WriteTextFile(root / "Sprites/registry.csv", csv);
    WriteTextFile(root / "Sprites/Enemies/darknut.asm", darknut_asm);
    WriteTextFile(root / "Sprites/Enemies/slime.asm", slime_asm);
    ApothecaryIndexLoadOptions opts;
    opts.code_root = root;
    return ApothecaryIndex::Load(opts);
  };

  ScopedTempDir tmp_lf("crlf_reg_lf");
  ScopedTempDir tmp_crlf("crlf_reg_crlf");
  auto lf_or = load_from(tmp_lf.path(), csv_lf, darknut_asm_lf, slime_asm_lf);
  ASSERT_TRUE(lf_or.ok()) << lf_or.status();
  auto crlf_or =
      load_from(tmp_crlf.path(), csv_crlf, darknut_asm_crlf, slime_asm_crlf);
  ASSERT_TRUE(crlf_or.ok()) << crlf_or.status();

  const auto* lf_darknut = lf_or->FindEntry("sprite-$2d");
  const auto* lf_slime = lf_or->FindEntry("sprite-$2e");
  ASSERT_NE(lf_darknut, nullptr);
  ASSERT_NE(lf_slime, nullptr);
  EXPECT_EQ(lf_darknut->title, "Darknut");
  EXPECT_EQ(lf_darknut->format, ApothecaryFormat::k4Bpp);
  EXPECT_EQ(lf_darknut->notes, "Armored guard");
  EXPECT_EQ(lf_slime->title, "Slime");
  EXPECT_EQ(lf_slime->format, ApothecaryFormat::k3Bpp);
  EXPECT_EQ(lf_slime->notes, "Vanilla 3BPP");

  ASSERT_EQ(crlf_or->entries.size(), lf_or->entries.size());
  for (const std::string& id :
       std::vector<std::string>{"sprite-$2d", "sprite-$2e"}) {
    const auto* lf_ent = lf_or->FindEntry(id);
    const auto* crlf_ent = crlf_or->FindEntry(id);
    ASSERT_NE(lf_ent, nullptr);
    ASSERT_NE(crlf_ent, nullptr);
    EXPECT_EQ(crlf_ent->title, lf_ent->title);
    EXPECT_EQ(crlf_ent->subtitle, lf_ent->subtitle);
    EXPECT_EQ(crlf_ent->format, lf_ent->format);
    EXPECT_EQ(crlf_ent->format_label, lf_ent->format_label);
    EXPECT_EQ(crlf_ent->paths, lf_ent->paths);
    EXPECT_EQ(crlf_ent->notes, lf_ent->notes);
    ASSERT_EQ(crlf_ent->variants.size(), lf_ent->variants.size());
    if (!lf_ent->variants.empty()) {
      EXPECT_EQ(crlf_ent->variants[0].notes, lf_ent->variants[0].notes);
    }
  }
}

TEST(OracleApothecaryIndexTest, CrlfIntakeQueueMarkdownMatchesLf) {
  const std::string queue_lf =
      "## Approved & Active Roadmap\n"
      "| Item | Status | Notes |\n"
      "|---|---|---|\n"
      "| **Golden Deku Relic** | Approved | New 4BPP pickup icon |\n"
      "\n"
      "## Clarification Needed\n"
      "| Item | Status | Notes |\n"
      "|---|---|---|\n"
      "| **Tidewater Lantern** | Pending | Needs harbor palette |\n"
      "\n"
      "## Already Imported\n"
      "| Item | Status | Notes |\n"
      "|---|---|---|\n"
      "| **Skipped Relic** | Done | Should be ignored |\n";
  const std::string queue_crlf =
      "## Approved & Active Roadmap\r\n"
      "| Item | Status | Notes |\r\n"
      "|---|---|---|\r\n"
      "| **Golden Deku Relic** | Approved | New 4BPP pickup icon |\r\n"
      "\r\n"
      "## Clarification Needed\r\n"
      "| Item | Status | Notes |\r\n"
      "|---|---|---|\r\n"
      "| **Tidewater Lantern** | Pending | Needs harbor palette |\r\n"
      "\r\n"
      "## Already Imported\r\n"
      "| Item | Status | Notes |\r\n"
      "|---|---|---|\r\n"
      "| **Skipped Relic** | Done | Should be ignored |\r\n";

  ScopedTempDir tmp("crlf_queue");
  const fs::path lf_path = tmp.path() / "QUEUE_lf.md";
  const fs::path crlf_path = tmp.path() / "QUEUE_crlf.md";
  WriteTextFile(lf_path, queue_lf);
  WriteTextFile(crlf_path, queue_crlf);

  auto lf_or = ParseIntakeQueueMarkdown(lf_path);
  ASSERT_TRUE(lf_or.ok()) << lf_or.status();
  auto crlf_or = ParseIntakeQueueMarkdown(crlf_path);
  ASSERT_TRUE(crlf_or.ok()) << crlf_or.status();

  auto find_cand = [](const std::vector<ApothecaryCandidate>& list,
                      std::string_view id) -> const ApothecaryCandidate* {
    for (const auto& c : list) {
      if (c.id == id)
        return &c;
    }
    return nullptr;
  };

  const auto* lf_golden = find_cand(*lf_or, "cand-golden-deku-relic");
  const auto* lf_lantern = find_cand(*lf_or, "cand-tidewater-lantern");
  ASSERT_NE(lf_golden, nullptr);
  ASSERT_NE(lf_lantern, nullptr);
  EXPECT_EQ(lf_golden->queue_status, "previewed");
  EXPECT_EQ(lf_golden->note, "New 4BPP pickup icon");
  EXPECT_EQ(lf_lantern->queue_status, "needs_clarification");
  EXPECT_EQ(lf_lantern->note, "Needs harbor palette");
  EXPECT_EQ(find_cand(*lf_or, "cand-skipped-relic"), nullptr);

  ASSERT_EQ(crlf_or->size(), lf_or->size());
  for (size_t i = 0; i < lf_or->size(); ++i) {
    EXPECT_EQ((*crlf_or)[i].id, (*lf_or)[i].id);
    EXPECT_EQ((*crlf_or)[i].title, (*lf_or)[i].title);
    EXPECT_EQ((*crlf_or)[i].queue_status, (*lf_or)[i].queue_status);
    EXPECT_EQ((*crlf_or)[i].category, (*lf_or)[i].category);
    EXPECT_EQ((*crlf_or)[i].note, (*lf_or)[i].note);
  }
}

}  // namespace
}  // namespace yaze::core
