#include "zelda3/dungeon/room_state_manifest.h"

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "absl/strings/match.h"
#include "gtest/gtest.h"
#include "rom/rom.h"
#include "zelda3/dungeon/room.h"

namespace yaze::zelda3 {
namespace {

namespace fs = std::filesystem;

constexpr char kValidManifest[] = R"json({
  "version": 1,
  "description": "test",
  "source": "Dungeons/d4_water_control.asm",
  "rooms": [
    {
      "room_id": "0x25",
      "label": "Water chamber",
      "states": [
        {
          "name": "low",
          "label": "Water low",
          "when": [
            {"address": "0x7EF411", "mask": "0x04", "set": false,
             "symbol": "WaterGateStates"}
          ],
          "objects": "native",
          "collision": "native"
        },
        {
          "name": "high",
          "when": [{"address": 8320017, "mask": 4, "set": true}],
          "objects": {"file": "states/25-high.bin"},
          "collision": {"file": "states/25-high-collision.bin"},
          "note": "flooded"
        }
      ]
    }
  ]
})json";

// Header, one list-0 object (id 0x61 at 4,5), empty lists 1 and 2, no doors.
const std::vector<uint8_t> kOneObjectStream = {0x21, 0x04, 0x10, 0x14, 0x61,
                                               0xFF, 0xFF, 0xFF, 0xFF, 0xF0,
                                               0xFF, 0xFF, 0xFF};

class TempDir {
 public:
  TempDir() {
    const auto stamp =
        std::chrono::steady_clock::now().time_since_epoch().count();
    path_ = fs::temp_directory_path() /
            ("yaze_room_state_" + std::to_string(stamp));
    fs::create_directories(path_ / "states");
  }
  ~TempDir() {
    std::error_code ec;
    fs::remove_all(path_, ec);
  }
  const fs::path& path() const { return path_; }

  void Write(const std::string& relative, const std::vector<uint8_t>& bytes) {
    std::ofstream file(path_ / relative, std::ios::binary);
    file.write(reinterpret_cast<const char*>(bytes.data()),
               static_cast<std::streamsize>(bytes.size()));
  }

 private:
  fs::path path_;
};

#if defined(YAZE_WITH_JSON)

TEST(RoomStateManifestTest, ParsesRoomsStatesConditionsAndSources) {
  auto manifest = ParseRoomStateManifest(kValidManifest);
  ASSERT_TRUE(manifest.ok()) << manifest.status();
  EXPECT_EQ(manifest->version, 1);
  EXPECT_EQ(manifest->source, "Dungeons/d4_water_control.asm");
  ASSERT_EQ(manifest->rooms.size(), 1u);

  const RoomStateSet* room = manifest->FindRoom(0x25);
  ASSERT_NE(room, nullptr);
  EXPECT_EQ(room->label, "Water chamber");
  EXPECT_EQ(manifest->FindRoom(0x26), nullptr);
  ASSERT_EQ(room->states.size(), 2u);

  const RoomStateDefinition* low = room->FindState("low");
  ASSERT_NE(low, nullptr);
  EXPECT_EQ(low->label, "Water low");
  EXPECT_TRUE(low->objects.native);
  EXPECT_TRUE(low->collision.native);
  ASSERT_EQ(low->when.size(), 1u);
  EXPECT_EQ(low->when[0].address, 0x7EF411u);
  EXPECT_EQ(low->when[0].mask, 0x04);
  EXPECT_FALSE(low->when[0].set);
  EXPECT_EQ(low->when[0].symbol, "WaterGateStates");

  const RoomStateDefinition* high = room->FindState("high");
  ASSERT_NE(high, nullptr);
  EXPECT_FALSE(high->objects.native);
  EXPECT_EQ(high->objects.file, "states/25-high.bin");
  EXPECT_EQ(high->collision.file, "states/25-high-collision.bin");
  EXPECT_EQ(high->note, "flooded");
  // The integer form of the address parses to the same value as the hex form.
  ASSERT_EQ(high->when.size(), 1u);
  EXPECT_EQ(high->when[0].address, 0x7EF411u);
  EXPECT_TRUE(high->when[0].set);
  EXPECT_EQ(room->FindState("missing"), nullptr);
}

TEST(RoomStateManifestTest, RejectsMalformedManifests) {
  struct Case {
    const char* name;
    const char* json;
    const char* expected;
  };
  const Case cases[] = {
      {"not json", "{", "not valid JSON"},
      {"wrong version", R"({"version": 2, "rooms": []})", "version"},
      {"missing rooms", R"({"version": 1})", "missing 'rooms'"},
      {"unknown top key", R"({"version": 1, "rooms": [], "extra": 1})",
       "unknown key 'extra'"},
      {"room id out of range",
       R"({"version": 1, "rooms": [{"room_id": "0x200", "states": []}]})",
       "room_id"},
      {"no states",
       R"({"version": 1, "rooms": [{"room_id": 1, "states": []}]})",
       "non-empty"},
      {"bad state name",
       R"({"version": 1, "rooms": [{"room_id": 1, "states": [
            {"name": "High Water", "when": [], "objects": "native",
             "collision": "native"}]}]})",
       "[a-z0-9_-]+"},
      {"unknown state key",
       R"({"version": 1, "rooms": [{"room_id": 1, "states": [
            {"name": "a", "when": [], "objects": "native",
             "collision": "native", "sprites": "native"}]}]})",
       "unknown key 'sprites'"},
      {"duplicate state",
       R"({"version": 1, "rooms": [{"room_id": 1, "states": [
            {"name": "a", "when": [], "objects": "native",
             "collision": "native"},
            {"name": "a", "when": [], "objects": "native",
             "collision": "native"}]}]})",
       "listed twice"},
      {"duplicate room",
       R"({"version": 1, "rooms": [
            {"room_id": 1, "states": [{"name": "a", "when": [],
              "objects": "native", "collision": "native"}]},
            {"room_id": "0x01", "states": [{"name": "a", "when": [],
              "objects": "native", "collision": "native"}]}]})",
       "listed twice"},
      {"zero mask",
       R"({"version": 1, "rooms": [{"room_id": 1, "states": [
            {"name": "a", "when": [{"address": "0x7EF411", "mask": 0,
              "set": true}], "objects": "native",
             "collision": "native"}]}]})",
       "non-zero byte"},
      {"wide mask",
       R"({"version": 1, "rooms": [{"room_id": 1, "states": [
            {"name": "a", "when": [{"address": "0x7EF411", "mask": "0x104",
              "set": true}], "objects": "native",
             "collision": "native"}]}]})",
       "non-zero byte"},
      {"set is not a bool",
       R"({"version": 1, "rooms": [{"room_id": 1, "states": [
            {"name": "a", "when": [{"address": "0x7EF411", "mask": 4,
              "set": 1}], "objects": "native", "collision": "native"}]}]})",
       "true or false"},
      {"source is another word",
       R"({"version": 1, "rooms": [{"room_id": 1, "states": [
            {"name": "a", "when": [], "objects": "saved",
             "collision": "native"}]}]})",
       "native"},
      {"parent path",
       R"({"version": 1, "rooms": [{"room_id": 1, "states": [
            {"name": "a", "when": [], "objects": {"file": "../x.bin"},
             "collision": "native"}]}]})",
       "relative path"},
      {"absolute path",
       R"({"version": 1, "rooms": [{"room_id": 1, "states": [
            {"name": "a", "when": [], "objects": "native",
             "collision": {"file": "/tmp/x.bin"}}]}]})",
       "relative path"},
  };
  for (const auto& test_case : cases) {
    SCOPED_TRACE(test_case.name);
    auto manifest = ParseRoomStateManifest(test_case.json);
    ASSERT_FALSE(manifest.ok());
    EXPECT_TRUE(
        absl::StrContains(manifest.status().message(), test_case.expected))
        << manifest.status();
  }
}

TEST(RoomStateManifestTest, ErrorsNameTheRoomAndState) {
  auto manifest = ParseRoomStateManifest(
      R"({"version": 1, "rooms": [{"room_id": "0x37", "states": [
            {"name": "inlet-closed", "when": [], "objects": {"file": 5},
             "collision": "native"}]}]})");
  ASSERT_FALSE(manifest.ok());
  EXPECT_TRUE(absl::StrContains(manifest.status().message(),
                                "room 0x37 state 'inlet-closed'"))
      << manifest.status();
}

TEST(RoomStateResolveTest, ReadsAndValidatesStateFiles) {
  TempDir dir;
  dir.Write("states/25-high.bin", kOneObjectStream);
  // One wall cell on COLMAPA, two deep-water cells on COLMAPB.
  dir.Write("states/25-high-collision.bin",
            {0x05, 0x00, 0x01, 0x01, 0x00, 0x10, 0x02, 0x08, 0xFF, 0xFF});
  auto manifest = ParseRoomStateManifest(kValidManifest);
  ASSERT_TRUE(manifest.ok()) << manifest.status();

  auto low = ResolveRoomState(*manifest, 0x25, "low", dir.path());
  ASSERT_TRUE(low.ok()) << low.status();
  EXPECT_FALSE(low->has_object_stream());
  EXPECT_TRUE(low->object_stream.empty());
  EXPECT_TRUE(low->collision_runs.empty());

  auto high = ResolveRoomState(*manifest, 0x25, "high", dir.path());
  ASSERT_TRUE(high.ok()) << high.status();
  EXPECT_TRUE(high->has_object_stream());
  EXPECT_EQ(high->object_stream, kOneObjectStream);
  ASSERT_EQ(high->collision_runs.size(), 2u);
  EXPECT_EQ(high->collision_runs[1], (RoomStateCollisionRun{0x1000, 2, 0x08}));
  EXPECT_EQ(RoomStateCollisionCellCount(high->collision_runs), 3);
}

TEST(RoomStateResolveTest, FailuresNameTheRoomAndState) {
  auto manifest = ParseRoomStateManifest(kValidManifest);
  ASSERT_TRUE(manifest.ok()) << manifest.status();

  {
    TempDir dir;
    auto missing_room = ResolveRoomState(*manifest, 0x26, "low", dir.path());
    ASSERT_FALSE(missing_room.ok());
    EXPECT_TRUE(absl::StrContains(missing_room.status().message(),
                                  "room 0x26 state 'low'"));

    auto missing_state = ResolveRoomState(*manifest, 0x25, "mid", dir.path());
    ASSERT_FALSE(missing_state.ok());
    EXPECT_TRUE(absl::StrContains(missing_state.status().message(),
                                  "room 0x25 state 'mid'"));
    EXPECT_TRUE(
        absl::StrContains(missing_state.status().message(), "low, high"));

    auto missing_file = ResolveRoomState(*manifest, 0x25, "high", dir.path());
    ASSERT_FALSE(missing_file.ok());
    EXPECT_TRUE(absl::StrContains(missing_file.status().message(),
                                  "room 0x25 state 'high'"));
    EXPECT_TRUE(
        absl::StrContains(missing_file.status().message(), "25-high.bin"));
  }
  {
    // An object stream cut before its terminators cannot be decoded.
    TempDir dir;
    dir.Write("states/25-high.bin", {0x21, 0x04, 0x10, 0x14, 0x61, 0xFF});
    dir.Write("states/25-high-collision.bin", {0xFF, 0xFF});
    auto truncated = ResolveRoomState(*manifest, 0x25, "high", dir.path());
    ASSERT_FALSE(truncated.ok());
    EXPECT_TRUE(absl::StrContains(truncated.status().message(),
                                  "room 0x25 state 'high'"));
    EXPECT_TRUE(
        absl::StrContains(truncated.status().message(), "cannot be decoded"));
  }
  {
    // A collision list without its terminator cannot be decoded.
    TempDir dir;
    dir.Write("states/25-high.bin", kOneObjectStream);
    dir.Write("states/25-high-collision.bin", {0x05, 0x00, 0x01, 0x01});
    auto bad_runs = ResolveRoomState(*manifest, 0x25, "high", dir.path());
    ASSERT_FALSE(bad_runs.ok());
    EXPECT_TRUE(absl::StrContains(bad_runs.status().message(),
                                  "room 0x25 state 'high'"));
    EXPECT_TRUE(
        absl::StrContains(bad_runs.status().message(), "no terminator"));
  }
}

#endif  // YAZE_WITH_JSON

TEST(RoomStateCollisionRunsTest, DecodesRunsAndTerminatorOnlyLists) {
  auto empty = DecodeRoomStateCollisionRuns(std::vector<uint8_t>{0xFF, 0xFF});
  ASSERT_TRUE(empty.ok()) << empty.status();
  EXPECT_TRUE(empty->empty());

  // Last cell of COLMAPB is in range: offset 8191, count 1.
  auto runs = DecodeRoomStateCollisionRuns(std::vector<uint8_t>{
      0x00, 0x00, 0x04, 0x09, 0xFF, 0x1F, 0x01, 0x01, 0xFF, 0xFF});
  ASSERT_TRUE(runs.ok()) << runs.status();
  ASSERT_EQ(runs->size(), 2u);
  EXPECT_EQ((*runs)[0], (RoomStateCollisionRun{0, 4, 0x09}));
  EXPECT_EQ((*runs)[1], (RoomStateCollisionRun{8191, 1, 0x01}));
}

TEST(RoomStateCollisionRunsTest, RejectsMalformedLists) {
  struct Case {
    const char* name;
    std::vector<uint8_t> bytes;
    const char* expected;
  };
  const Case cases[] = {
      {"empty", {}, "no terminator"},
      {"odd byte", {0xFF}, "no terminator"},
      {"no terminator", {0x00, 0x00, 0x01, 0x01}, "no terminator"},
      {"trailing bytes", {0xFF, 0xFF, 0x00}, "trailing"},
      {"truncated run", {0x00, 0x00, 0x01}, "truncated"},
      {"zero count", {0x00, 0x00, 0x00, 0x01, 0xFF, 0xFF}, "outside"},
      {"past both maps", {0xFF, 0x1F, 0x02, 0x01, 0xFF, 0xFF}, "outside"},
      {"cell written twice",
       {0x00, 0x00, 0x02, 0x01, 0x01, 0x00, 0x01, 0x08, 0xFF, 0xFF},
       "twice"},
  };
  for (const auto& test_case : cases) {
    SCOPED_TRACE(test_case.name);
    auto runs = DecodeRoomStateCollisionRuns(test_case.bytes);
    ASSERT_FALSE(runs.ok());
    EXPECT_TRUE(absl::StrContains(runs.status().message(), test_case.expected))
        << runs.status();
  }
}

TEST(WaterCellClassTest, ClassifiesFromBothMaps) {
  // Deep water on the lower map under a passable upper map is dive-capable.
  EXPECT_EQ(ClassifyWaterCell(0x00, 0x08, false), WaterCellClass::kDive);
  // Anything on the upper map over deep water blocks the dive: swim only.
  EXPECT_EQ(ClassifyWaterCell(0x01, 0x08, false), WaterCellClass::kDeep);
  EXPECT_EQ(ClassifyWaterCell(0x08, 0x00, false), WaterCellClass::kDeep);
  EXPECT_EQ(ClassifyWaterCell(0x08, 0x08, false), WaterCellClass::kDeep);
  EXPECT_EQ(ClassifyWaterCell(0x09, 0x00, false), WaterCellClass::kShallow);
  EXPECT_EQ(ClassifyWaterCell(0x00, 0x09, false), WaterCellClass::kShallow);
  // Deep wins over shallow when the two maps disagree.
  EXPECT_EQ(ClassifyWaterCell(0x09, 0x08, false), WaterCellClass::kDeep);
  // Context-dependent and marker values are reported, not guessed.
  EXPECT_EQ(ClassifyWaterCell(0x0A, 0x00, false),
            WaterCellClass::kUnknownWater);
  EXPECT_EQ(ClassifyWaterCell(0x00, 0xF5, false),
            WaterCellClass::kUnknownWater);
  // A water stair or hop cell with a value this table does not know.
  EXPECT_EQ(ClassifyWaterCell(0x1D, 0x00, true), WaterCellClass::kUnknownWater);
  EXPECT_EQ(ClassifyWaterCell(0x00, 0x00, true), WaterCellClass::kDry);
  EXPECT_EQ(ClassifyWaterCell(0x00, 0x00, false), WaterCellClass::kDry);
  EXPECT_EQ(ClassifyWaterCell(0x01, 0x01, false), WaterCellClass::kDry);
  EXPECT_EQ(ClassifyWaterCell(0x20, 0x00, false), WaterCellClass::kDry);
}

TEST(WaterCellClassTest, CountsEveryCellOnce) {
  RoomCollisionMaps maps;
  maps.attributes[5] = 0x09;                       // shallow, upper
  maps.attributes[kCollisionMapTiles + 6] = 0x08;  // dive
  maps.attributes[7] = 0x01;                       // wall over deep
  maps.attributes[kCollisionMapTiles + 7] = 0x08;  // -> deep
  maps.attributes[8] = 0x1D;                       // water stair value
  maps.sources[8] = CollisionSource::kWater;       // -> unknown

  const RoomWaterClassMap water = ClassifyRoomWater(maps);
  EXPECT_EQ(water.at(5, 0), WaterCellClass::kShallow);
  EXPECT_EQ(water.at(6, 0), WaterCellClass::kDive);
  EXPECT_EQ(water.at(7, 0), WaterCellClass::kDeep);
  EXPECT_EQ(water.at(8, 0), WaterCellClass::kUnknownWater);
  EXPECT_EQ(water.count(WaterCellClass::kShallow), 1);
  EXPECT_EQ(water.count(WaterCellClass::kDive), 1);
  EXPECT_EQ(water.count(WaterCellClass::kDeep), 1);
  EXPECT_EQ(water.count(WaterCellClass::kUnknownWater), 1);
  EXPECT_EQ(water.count(WaterCellClass::kDry),
            static_cast<int>(kCollisionMapTiles) - 4);
}

// Loading a state builds a separate Room from bytes in memory. It must leave
// the ROM untouched and report nothing to save.
TEST(RoomStateLoadTest, LoadingAStateStreamDoesNotDirtyRomOrRoom) {
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(0x200000, 0)).ok());
  const std::vector<uint8_t> before = rom.vector();
  const bool rom_dirty_before = rom.dirty();

  ResolvedRoomState state;
  state.room_id = 0x25;
  state.definition.name = "high";
  state.definition.objects.native = false;
  state.definition.objects.file = "states/25-high.bin";
  state.object_stream = kOneObjectStream;

  Room room = LoadRoomForState(&rom, state);
  EXPECT_EQ(room.id(), 0x25);
  EXPECT_TRUE(room.IsLoaded());
  ASSERT_EQ(room.GetTileObjects().size(), 1u);
  EXPECT_EQ(room.GetTileObjects()[0].id_, 0x61);
  EXPECT_EQ(room.GetTileObjects()[0].x(), 4);
  EXPECT_EQ(room.GetTileObjects()[0].y(), 5);
  // Header byte 0x21: floor 1 = 1, floor 2 = 2. Byte 0x04: layout 1.
  EXPECT_EQ(room.floor1(), 1);
  EXPECT_EQ(room.floor2(), 2);

  EXPECT_FALSE(room.HasUnsavedChanges());
  EXPECT_EQ(rom.dirty(), rom_dirty_before);
  EXPECT_EQ(rom.vector(), before);
}

}  // namespace
}  // namespace yaze::zelda3
