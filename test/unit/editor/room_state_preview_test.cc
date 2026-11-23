#include "app/editor/dungeon/room_state_preview.h"

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>
#include <vector>

#include <gtest/gtest.h>

#include "absl/strings/match.h"
#include "rom/rom.h"
#include "rom/snes.h"
#include "zelda3/dungeon/dungeon_rom_addresses.h"
#include "zelda3/dungeon/room.h"
#include "zelda3/dungeon/room_state_manifest.h"

namespace yaze::editor {
namespace {

namespace fs = std::filesystem;

constexpr int kRoomId = 0x25;
constexpr int kObjectPointerTablePc = 0x070000;
constexpr int kSavedStreamPc = 0x060000;

// Header 0x00 0x00, one object (id 0x31 at tile 10,10), empty lists 1 and 2,
// door marker, end.
const std::vector<uint8_t> kSavedStream = {0x00, 0x00, 0x28, 0x28, 0x31,
                                           0xFF, 0xFF, 0xFF, 0xFF, 0xF0,
                                           0xFF, 0xFF, 0xFF};
// Header 0x21 0x04, one object (id 0x61 at tile 4,5).
const std::vector<uint8_t> kHighStream = {0x21, 0x04, 0x10, 0x14, 0x61,
                                          0xFF, 0xFF, 0xFF, 0xFF, 0xF0,
                                          0xFF, 0xFF, 0xFF};

class TempDir {
 public:
  TempDir() {
    const auto stamp =
        std::chrono::steady_clock::now().time_since_epoch().count();
    path_ = fs::temp_directory_path() /
            ("yaze_room_state_preview_" + std::to_string(stamp));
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

void WriteLong(Rom* rom, int address, uint32_t value) {
  rom->mutable_data()[address] = value & 0xFF;
  rom->mutable_data()[address + 1] = (value >> 8) & 0xFF;
  rom->mutable_data()[address + 2] = (value >> 16) & 0xFF;
}

// A blank ROM with an object pointer table and one saved stream for kRoomId,
// which is what reading the saved room's objects needs.
void InitializeRom(Rom* rom) {
  ASSERT_TRUE(rom->LoadFromData(std::vector<uint8_t>(0x200000, 0x00)).ok());
  WriteLong(rom, zelda3::kRoomObjectPointer, PcToSnes(kObjectPointerTablePc));
  WriteLong(rom, kObjectPointerTablePc + (kRoomId * 3),
            PcToSnes(kSavedStreamPc));
  ASSERT_TRUE(rom->WriteVector(kSavedStreamPc, kSavedStream).ok());
  rom->set_dirty(false);
}

// Room 0x25 with a "low" state that is the saved room and a "high" state that
// comes from a file, plus a state whose file does not exist.
zelda3::RoomStateManifest MakeManifest() {
  zelda3::RoomStateDefinition low;
  low.name = "low";

  zelda3::RoomStateDefinition high;
  high.name = "high";
  high.objects.native = false;
  high.objects.file = "states/25-high.bin";

  zelda3::RoomStateDefinition missing;
  missing.name = "missing";
  missing.objects.native = false;
  missing.objects.file = "states/does-not-exist.bin";

  zelda3::RoomStateSet room;
  room.room_id = kRoomId;
  room.states = {low, high, missing};

  zelda3::RoomStateManifest manifest;
  manifest.rooms = {room};
  return manifest;
}

class RoomStatePreviewTest : public ::testing::Test {
 protected:
  void SetUp() override {
    InitializeRom(&rom_);
    temp_.Write("states/25-high.bin", kHighStream);
    preview_.SetManifest(&rom_, nullptr, MakeManifest(), temp_.path());
  }

  Rom rom_;
  TempDir temp_;
  RoomStatePreview preview_;
};

TEST_F(RoomStatePreviewTest, ListsStatesOnlyForRoomsInTheManifest) {
  const zelda3::RoomStateSet* states = preview_.StatesFor(kRoomId);
  ASSERT_NE(states, nullptr);
  EXPECT_EQ(states->states.size(), 3u);
  EXPECT_EQ(preview_.StatesFor(0x26), nullptr);
  EXPECT_FALSE(preview_.previewing(kRoomId));
}

// The headline rule: looking at another state never touches the room the
// editor saves from, and never touches the ROM.
TEST_F(RoomStatePreviewTest, PreviewingAStateDoesNotDirtyTheRoomOrTheRom) {
  zelda3::Room saved = zelda3::LoadRoomFromRom(&rom_, kRoomId);
  ASSERT_EQ(saved.GetTileObjects().size(), 1u);
  ASSERT_EQ(saved.GetTileObjects()[0].id_, 0x31);
  ASSERT_FALSE(saved.HasUnsavedChanges());
  const std::vector<uint8_t> rom_before = rom_.vector();
  ASSERT_FALSE(rom_.dirty());

  ASSERT_TRUE(preview_.Select(kRoomId, "high").ok());
  EXPECT_TRUE(preview_.previewing(kRoomId));
  EXPECT_EQ(preview_.selected_state(kRoomId), "high");
  EXPECT_FALSE(preview_.objects_match_saved());

  zelda3::Room* preview = preview_.PreviewRoom(kRoomId, 0);
  ASSERT_NE(preview, nullptr);
  EXPECT_NE(preview, &saved);
  ASSERT_EQ(preview->GetTileObjects().size(), 1u);
  EXPECT_EQ(preview->GetTileObjects()[0].id_, 0x61);
  EXPECT_FALSE(preview->HasUnsavedChanges());

  // The saved room still holds its own object and has nothing to save.
  ASSERT_EQ(saved.GetTileObjects().size(), 1u);
  EXPECT_EQ(saved.GetTileObjects()[0].id_, 0x31);
  EXPECT_FALSE(saved.HasUnsavedChanges());
  EXPECT_FALSE(rom_.dirty());
  EXPECT_EQ(rom_.vector(), rom_before);

  // Going back to the saved room drops the preview and still writes nothing.
  ASSERT_TRUE(preview_.Select(kRoomId, "").ok());
  EXPECT_FALSE(preview_.previewing(kRoomId));
  EXPECT_EQ(preview_.PreviewRoom(kRoomId, 0), nullptr);
  EXPECT_FALSE(saved.HasUnsavedChanges());
  EXPECT_FALSE(rom_.dirty());
  EXPECT_EQ(rom_.vector(), rom_before);
}

TEST_F(RoomStatePreviewTest, NativeStateMatchesTheSavedRoom) {
  ASSERT_TRUE(preview_.Select(kRoomId, "low").ok());
  EXPECT_TRUE(preview_.previewing(kRoomId));
  EXPECT_TRUE(preview_.objects_match_saved());

  zelda3::Room* preview = preview_.PreviewRoom(kRoomId, 0);
  ASSERT_NE(preview, nullptr);
  ASSERT_EQ(preview->GetTileObjects().size(), 1u);
  EXPECT_EQ(preview->GetTileObjects()[0].id_, 0x31);
  EXPECT_FALSE(rom_.dirty());
}

TEST_F(RoomStatePreviewTest, PreviewRoomIsReusedUntilItIsRebuilt) {
  ASSERT_TRUE(preview_.Select(kRoomId, "high").ok());
  zelda3::Room* first = preview_.PreviewRoom(kRoomId, 0);
  ASSERT_NE(first, nullptr);
  const uint64_t generation = preview_.preview_generation();
  EXPECT_EQ(preview_.PreviewRoom(kRoomId, 0), first);
  EXPECT_EQ(preview_.preview_generation(), generation);

  // Another room is not previewing.
  EXPECT_EQ(preview_.PreviewRoom(0x26, 0), nullptr);

  preview_.InvalidateRender();
  EXPECT_NE(preview_.preview_generation(), generation);
  EXPECT_TRUE(preview_.previewing(kRoomId));
  EXPECT_NE(preview_.PreviewRoom(kRoomId, 0), nullptr);
}

TEST_F(RoomStatePreviewTest, AStateThatCannotBeReadKeepsTheSavedRoomShowing) {
  ASSERT_TRUE(preview_.Select(kRoomId, "high").ok());

  const absl::Status status = preview_.Select(kRoomId, "missing");
  EXPECT_FALSE(status.ok());
  EXPECT_TRUE(absl::StrContains(status.message(), "0x25")) << status;
  EXPECT_TRUE(absl::StrContains(status.message(), "missing")) << status;
  EXPECT_FALSE(preview_.previewing(kRoomId));
  EXPECT_EQ(preview_.PreviewRoom(kRoomId, 0), nullptr);
  EXPECT_FALSE(preview_.select_error(kRoomId).empty());
  EXPECT_TRUE(preview_.select_error(0x26).empty());

  const absl::Status unknown = preview_.Select(kRoomId, "no-such-state");
  EXPECT_FALSE(unknown.ok());
  EXPECT_TRUE(absl::StrContains(unknown.message(), "no-such-state")) << unknown;
  EXPECT_FALSE(rom_.dirty());
}

TEST(RoomStatePreviewDescribeTest, DescribesConditionsAndSources) {
  zelda3::RoomStateDefinition state;
  EXPECT_EQ(DescribeRoomStateConditions(state), "always");

  zelda3::RoomStateCondition high;
  high.address = 0x7EF411;
  high.mask = 0x04;
  high.set = true;
  high.symbol = "WaterGateStates";
  zelda3::RoomStateCondition latch;
  latch.address = 0x7EF411;
  latch.mask = 0x08;
  latch.set = false;
  state.when = {high, latch};
  EXPECT_EQ(DescribeRoomStateConditions(state),
            "WaterGateStates & $04 set and $7EF411 & $08 clear");

  EXPECT_EQ(DescribeRoomStateSource(state.objects), "native");
  state.objects.native = false;
  state.objects.file = "states/25-high.bin";
  EXPECT_EQ(DescribeRoomStateSource(state.objects), "states/25-high.bin");
}

}  // namespace
}  // namespace yaze::editor
