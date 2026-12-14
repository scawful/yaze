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

TEST(RoomStateLoadTest, RomlessLoadObjectsFromEncodedStreamRoundTrips) {
  Room room(0x25, nullptr);
  room.LoadObjectsFromEncodedStream(kOneObjectStream);
  ASSERT_EQ(room.GetTileObjects().size(), 1u);
  EXPECT_EQ(room.GetTileObjects()[0].id_, 0x61);
  EXPECT_EQ(room.GetTileObjects()[0].x(), 4);
  EXPECT_EQ(room.GetTileObjects()[0].y(), 5);
  EXPECT_EQ(room.floor1(), 1);
  EXPECT_EQ(room.floor2(), 2);
  std::vector<uint8_t> reencoded = {kOneObjectStream[0], kOneObjectStream[1]};
  const auto body = room.EncodeObjects();
  reencoded.insert(reencoded.end(), body.begin(), body.end());
  EXPECT_EQ(reencoded, kOneObjectStream);
}

TEST(RoomStateResolveTest, RefusesZeroByteObjectStreamBin) {
  TempDir dir;
  dir.Write("states/25-high.bin", {});
  dir.Write("states/25-high-collision.bin", {0xFF, 0xFF});

  RoomStateManifest manifest;
  RoomStateSet room_set;
  room_set.room_id = 0x25;
  RoomStateDefinition def;
  def.name = "high";
  def.objects.native = false;
  def.objects.file = "states/25-high.bin";
  def.collision.native = false;
  def.collision.file = "states/25-high-collision.bin";
  room_set.states.push_back(def);
  manifest.rooms.push_back(room_set);

  const auto full = ResolveRoomState(manifest, 0x25, "high", dir.path());
  EXPECT_EQ(full.status().code(), absl::StatusCode::kInvalidArgument);
  EXPECT_TRUE(absl::StrContains(full.status().message(), "0 bytes"))
      << full.status();

  const auto obj_only =
      ResolveRoomStateObjects(manifest, 0x25, "high", dir.path());
  EXPECT_EQ(obj_only.status().code(), absl::StatusCode::kInvalidArgument);
  EXPECT_TRUE(absl::StrContains(obj_only.status().message(), "0 bytes"))
      << obj_only.status();
}

TEST(RoomStateAsmDiscoveryTest,
     MarksBuildGeneratedWithoutTemplateSubstitutionAndRefusesCompositeLabels) {
  TempDir dir;
  fs::create_directories(dir.path() / "Dungeons");
  fs::create_directories(dir.path() / "Data" / "Rooms" / "d4_water");
  dir.Write("Data/Rooms/d4_water/25-low.bin", kOneObjectStream);
  dir.Write("Data/Rooms/d4_water/25-high.bin", kOneObjectStream);
  dir.Write("Data/Rooms/d4_water/25-low-collision.bin", {0xFF, 0xFF});
  dir.Write("Data/Rooms/d4_water/25-high-collision.bin", {0xFF, 0xFF});
  dir.Write("Data/Rooms/d4_water/26-low.bin", kOneObjectStream);
  dir.Write("Data/Rooms/d4_water/26-high.bin", kOneObjectStream);
  dir.Write("Data/Rooms/d4_water/26-low-collision.bin", {0xFF, 0xFF});
  dir.Write("Data/Rooms/d4_water/37-closed.bin", kOneObjectStream);
  dir.Write("Data/Rooms/d4_water/37-closed-collision.bin", {0xFF, 0xFF});

  constexpr char kAsm[] = R"asm(
!D4Water_High = $04
!D4Water_Inlet = $10
D4Water_SelectObjects:
{
  LDA.l $7E00A0 : CMP.w #$0025 : BEQ .dam
  CMP.w #$0026 : BEQ .reservoir
  CMP.w #$0037 : BEQ .spillway
  .original
  RTL
  .dam
  LDA.l WaterGateStates : AND.b #!D4Water_High : BEQ .dam_low
  LDA.w #D4Water25High : RTL
  .dam_low
  LDA.w #D4Water25Low : RTL
  .reservoir
  LDA.l WaterGateStates : AND.b #!D4Water_High : BEQ .reservoir_low
  LDA.w #D4Water26High : RTL
  .reservoir_low
  LDA.w #D4Water26Low : RTL
  .spillway
  LDA.l WaterGateStates : AND.b #!D4Water_Inlet : BNE .spill_open
  LDA.w #D4Water37Closed : RTL
  .spill_open
  JMP .original
}
D4Water_ApplyCollision:
{
  LDA.b $A0 : CMP.w #$0025 : BNE .check26
  LDA.l WaterGateStates : AND.b #!D4Water_High : BEQ .low25
  LDA.w #D4Water25HighCollision : BRA .done
  .low25
  LDA.w #D4Water25LowCollision : BRA .done
  .check26
  CMP.w #$0026 : BNE .room37
  LDA.l WaterGateStates : AND.b #!D4Water_High : BEQ .low26
  JMP .done
  .low26
  LDA.w #D4Water26LowCollision : BRA .done
  .room37
  LDA.l WaterGateStates : AND.b #!D4Water_Inlet : BEQ .closed37
  JMP .done
  .closed37
  LDA.w #D4Water37ClosedCollision
  .done
  RTS
}
macro D4Water26_Assert(bin)
  assert readfile2("<bin>", $0) == $0421
endmacro
D4Water25Low:  incbin "Dungeons/generated/d4_water/25-low.bin"
D4Water25High: incbin "Dungeons/generated/d4_water/25-high.bin"
D4Water25LowCollision:  incbin "Dungeons/generated/d4_water/25-low-collision.bin"
D4Water25HighCollision: incbin "Dungeons/generated/d4_water/25-high-collision.bin"
D4Water26LowCollision:  incbin "Data/Rooms/d4_water/26-low-collision.bin"
D4Water26Low:
  incbin "Data/Rooms/d4_water/26-low.bin":$0..$3
  db $76
  incbin "Data/Rooms/d4_water/26-low.bin":$4..$D
D4Water26High:
  incbin "Data/Rooms/d4_water/26-high.bin":$0..$D
D4Water37Closed: incbin "Data/Rooms/d4_water/37-closed.bin"
D4Water37ClosedCollision:
  incbin "Data/Rooms/d4_water/37-closed-collision.bin":0..$20
  dw $1CF7 : db $04, $08
  dw $FFFF
)asm";
  {
    std::ofstream out(dir.path() / "Dungeons" / "d4_water_control.asm");
    out << kAsm;
  }

  const auto manifest = DiscoverRoomStatesFromD4WaterAsm(dir.path());
  ASSERT_TRUE(manifest.ok()) << manifest.status();

  // Room 0x25: Dungeons/generated/ paths are NEVER substituted with tracked
  // templates under Data/Rooms/d4_water/. They are marked build_generated
  // (read-only) with their producer command.
  const RoomStateSet* r25 = manifest->FindRoom(0x25);
  ASSERT_NE(r25, nullptr);
  const RoomStateDefinition* r25_high_def = r25->FindState("high");
  ASSERT_NE(r25_high_def, nullptr);
  EXPECT_EQ(r25_high_def->objects.file,
            "Dungeons/generated/d4_water/25-high.bin");
  EXPECT_TRUE(r25_high_def->objects.build_generated);
  EXPECT_FALSE(r25_high_def->objects.composite_asm);
  EXPECT_TRUE(absl::StrContains(r25_high_def->objects.build_producer,
                                "z3ed dungeon-room-states-derive"));
  EXPECT_TRUE(absl::StrContains(r25_high_def->objects.build_producer,
                                "--output=<project root>/Dungeons/generated"));
  EXPECT_FALSE(absl::StrContains(r25_high_def->objects.build_producer,
                                 "d4_water_rooms.py"));
  EXPECT_EQ(r25_high_def->collision.file,
            "Dungeons/generated/d4_water/25-high-collision.bin");
  EXPECT_TRUE(r25_high_def->collision.build_generated);

  // When Dungeons/generated/ is absent on disk, ResolveRoomState fails with
  // NotFound naming build_generated and its producer (never falls back to the
  // tracked template even though Data/Rooms/d4_water/25-high.bin exists).
  const auto r25_absent = ResolveRoomState(*manifest, 0x25, "high", dir.path());
  EXPECT_EQ(r25_absent.status().code(), absl::StatusCode::kNotFound)
      << r25_absent.status();
  EXPECT_TRUE(
      absl::StrContains(r25_absent.status().message(), "build_generated"))
      << r25_absent.status();
  EXPECT_TRUE(absl::StrContains(r25_absent.status().message(),
                                "z3ed dungeon-room-states-derive"))
      << r25_absent.status();

  // When Dungeons/generated/ IS present on disk, read-only resolution reads the
  // generated file cleanly and preserves build_generated metadata.
  fs::create_directories(dir.path() / "Dungeons" / "generated" / "d4_water");
  dir.Write("Dungeons/generated/d4_water/25-high.bin", kOneObjectStream);
  dir.Write("Dungeons/generated/d4_water/25-high-collision.bin", {0xFF, 0xFF});
  const auto r25_present =
      ResolveRoomState(*manifest, 0x25, "high", dir.path());
  ASSERT_TRUE(r25_present.ok()) << r25_present.status();
  EXPECT_EQ(r25_present->definition.objects.file,
            "Dungeons/generated/d4_water/25-high.bin");
  EXPECT_TRUE(r25_present->definition.objects.build_generated);
  EXPECT_EQ(r25_present->object_stream, kOneObjectStream);

  // Room 0x26 low/high: incbin slices and inline db are flagged composite_asm
  // and refused, and FindCompositeAsmReferenceForBin locates them by bin path.
  const RoomStateSet* r26 = manifest->FindRoom(0x26);
  ASSERT_NE(r26, nullptr);
  const RoomStateDefinition* r26_low = r26->FindState("low");
  ASSERT_NE(r26_low, nullptr);
  EXPECT_TRUE(r26_low->objects.composite_asm);
  EXPECT_TRUE(r26_low->objects.file.empty());
  EXPECT_TRUE(
      absl::StrContains(r26_low->objects.unsupported_reason, "incbin slices"));
  EXPECT_TRUE(absl::StrContains(r26_low->objects.unsupported_reason,
                                "inline db/dw data"));
  EXPECT_EQ(ResolveRoomStateObjects(*manifest, 0x26, "low", dir.path())
                .status()
                .code(),
            absl::StatusCode::kFailedPrecondition);

  const auto composite_26_low = FindCompositeAsmReferenceForBin(
      dir.path(), dir.path() / "Data/Rooms/d4_water/26-low.bin");
  ASSERT_TRUE(composite_26_low.ok()) << composite_26_low.status();
  ASSERT_TRUE(composite_26_low->has_value());
  EXPECT_EQ((*composite_26_low)->asm_label, "D4Water26Low");
  EXPECT_TRUE(absl::StrContains((*composite_26_low)->reason, "incbin slices"));

  const RoomStateDefinition* r26_high = r26->FindState("high");
  ASSERT_NE(r26_high, nullptr);
  EXPECT_TRUE(r26_high->objects.composite_asm);
  EXPECT_TRUE(
      absl::StrContains(r26_high->objects.unsupported_reason, "incbin slices"));
  EXPECT_EQ(ResolveRoomStateObjects(*manifest, 0x26, "high", dir.path())
                .status()
                .code(),
            absl::StatusCode::kFailedPrecondition);

  // Room 0x37 closed: clean single-incbin objects succeed via
  // ResolveRoomStateObjects and are NOT flagged by
  // FindCompositeAsmReferenceForBin, while sliced+inline-dw collision fails
  // full ResolveRoomState with an explicit note.
  const auto clean_37 = FindCompositeAsmReferenceForBin(
      dir.path(), dir.path() / "Data/Rooms/d4_water/37-closed.bin");
  ASSERT_TRUE(clean_37.ok()) << clean_37.status();
  EXPECT_FALSE(clean_37->has_value());

  const auto r37_obj =
      ResolveRoomStateObjects(*manifest, 0x37, "closed", dir.path());
  ASSERT_TRUE(r37_obj.ok()) << r37_obj.status();
  EXPECT_EQ(r37_obj->definition.objects.file,
            "Data/Rooms/d4_water/37-closed.bin");
  EXPECT_FALSE(r37_obj->definition.objects.build_generated);

  const auto r37_full = ResolveRoomState(*manifest, 0x37, "closed", dir.path());
  EXPECT_EQ(r37_full.status().code(), absl::StatusCode::kFailedPrecondition);
  EXPECT_TRUE(absl::StrContains(r37_full.status().message(),
                                "D4Water37ClosedCollision"))
      << r37_full.status();
}

}  // namespace
}  // namespace yaze::zelda3
