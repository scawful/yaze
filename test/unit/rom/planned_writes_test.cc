#include "rom/planned_writes.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "fixtures/expanded_overworld/native_directory_fixture.h"
#include "rom/expanded_overworld_layout_descriptor.h"
#include "rom/rom.h"
#include "rom/write_fence.h"

namespace yaze::rom {
namespace {

Rom MakeRom(size_t size, uint8_t fill = 0) {
  Rom rom;
  std::vector<uint8_t> data(size, fill);
  auto status = rom.LoadFromData(data);
  EXPECT_TRUE(status.ok()) << status.message();
  return rom;
}

PlannedWrite MakeRun(uint32_t start, std::vector<uint8_t> bytes) {
  return PlannedWrite{start, std::move(bytes), "TestRun"};
}

// First PC offset of a `length`-byte range in the native fixture that does
// not overlap native overworld storage.
uint32_t FreeNativeOffset(const Rom& rom, const std::vector<uint8_t>& bytes,
                          uint32_t length) {
  const auto owned = NativeOverworldOwnedRanges(rom.InspectLyraLayout(),
                                                bytes.data(), bytes.size());
  if (!owned.ok()) {
    ADD_FAILURE() << owned.status();
    return 0;
  }
  for (uint32_t start = 0x200000; start + length < bytes.size();
       start += 0x1000) {
    const bool overlaps =
        std::any_of(owned->begin(), owned->end(), [&](const auto& range) {
          return start < range.second && range.first < start + length;
        });
    if (!overlaps) {
      return start;
    }
  }
  ADD_FAILURE() << "No free range in the native fixture";
  return 0;
}

TEST(PlannedWritesTest, GenericLayoutWritesEveryRun) {
  Rom rom = MakeRom(0x100);
  const std::vector<PlannedWrite> writes = {MakeRun(0x10, {0xAA, 0xBB}),
                                            MakeRun(0x40, {0xCC})};

  ASSERT_TRUE(ApplyPlannedWrites(rom, writes).ok());

  EXPECT_EQ(rom.vector()[0x10], 0xAA);
  EXPECT_EQ(rom.vector()[0x11], 0xBB);
  EXPECT_EQ(rom.vector()[0x40], 0xCC);
  EXPECT_TRUE(rom.dirty());
}

TEST(PlannedWritesTest, EmptyPlanLeavesRomClean) {
  Rom rom = MakeRom(0x100);
  const std::vector<PlannedWrite> writes = {MakeRun(0x10, {})};

  ASSERT_TRUE(ApplyPlannedWrites(rom, writes).ok());

  EXPECT_FALSE(rom.dirty());
}

TEST(PlannedWritesTest, RejectsOverlappingRunsBeforeMutation) {
  Rom rom = MakeRom(0x100);
  const std::vector<PlannedWrite> writes = {MakeRun(0x10, {0xAA, 0xBB}),
                                            MakeRun(0x11, {0xCC})};

  EXPECT_FALSE(ApplyPlannedWrites(rom, writes).ok());

  EXPECT_EQ(rom.vector(), std::vector<uint8_t>(0x100, 0));
  EXPECT_FALSE(rom.dirty());
}

TEST(PlannedWritesTest, RejectsRunPastRomEndBeforeMutation) {
  Rom rom = MakeRom(0x100);
  const std::vector<PlannedWrite> writes = {MakeRun(0x10, {0xAA}),
                                            MakeRun(0xFF, {0xBB, 0xCC})};

  const absl::Status status = ApplyPlannedWrites(rom, writes);

  EXPECT_EQ(status.code(), absl::StatusCode::kOutOfRange) << status;
  EXPECT_EQ(rom.vector(), std::vector<uint8_t>(0x100, 0));
}

TEST(PlannedWritesTest, GenericLayoutRollsBackWhenOuterFenceRejectsLaterRun) {
  Rom rom = MakeRom(0x100);
  WriteFence outer;
  ASSERT_TRUE(outer.Allow(0x10, 0x12, "caller").ok());
  ScopedWriteFence scope(&rom, &outer);
  const std::vector<PlannedWrite> writes = {MakeRun(0x10, {0xAA, 0xBB}),
                                            MakeRun(0x40, {0xCC})};

  EXPECT_FALSE(ApplyPlannedWrites(rom, writes).ok());

  EXPECT_EQ(rom.vector(), std::vector<uint8_t>(0x100, 0));
  EXPECT_FALSE(rom.dirty());
}

// Oracle/Lyra ROMs refuse Rom::WriteVector; the same plan must still commit.
TEST(PlannedWritesTest, NativeLayoutCommitsAdjacentRunsAndKeepsStorage) {
  test::native_overworld::NativeDirectoryFixture fixture;
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(fixture.bytes).ok());
  ASSERT_TRUE(IsNativeSpecialOverworldLayout(rom.InspectLyraLayout()));
  const uint32_t at = FreeNativeOffset(rom, fixture.bytes, 4);
  // Two adjacent runs whose changed bytes form one contiguous span.
  const std::vector<PlannedWrite> writes = {MakeRun(at, {0x11, 0x22}),
                                            MakeRun(at + 2, {0x33, 0x44})};

  const absl::Status status = ApplyPlannedWrites(rom, writes);

  ASSERT_TRUE(status.ok()) << status;
  EXPECT_EQ(rom.vector()[at], 0x11);
  EXPECT_EQ(rom.vector()[at + 3], 0x44);
  EXPECT_TRUE(IsNativeSpecialOverworldLayout(rom.InspectLyraLayout()));
  const auto owned = NativeOverworldOwnedRanges(
      rom.InspectLyraLayout(), fixture.bytes.data(), fixture.bytes.size());
  ASSERT_TRUE(owned.ok()) << owned.status();
  for (const auto& [begin, end] : *owned) {
    EXPECT_TRUE(std::equal(fixture.bytes.begin() + begin,
                           fixture.bytes.begin() + end,
                           rom.vector().begin() + begin));
  }
}

TEST(PlannedWritesTest, NativeLayoutRefusesNativeOverworldStorage) {
  test::native_overworld::NativeDirectoryFixture fixture;
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(fixture.bytes).ok());
  const auto owned = NativeOverworldOwnedRanges(
      rom.InspectLyraLayout(), fixture.bytes.data(), fixture.bytes.size());
  ASSERT_TRUE(owned.ok()) << owned.status();
  ASSERT_FALSE(owned->empty());
  const uint32_t inside = owned->front().first;
  const std::vector<PlannedWrite> writes = {
      MakeRun(inside, {static_cast<uint8_t>(fixture.bytes[inside] ^ 0xFF)})};

  EXPECT_FALSE(ApplyPlannedWrites(rom, writes).ok());

  EXPECT_EQ(rom.vector(), fixture.bytes);
}

TEST(PlannedWritesTest, NativeLayoutKeepsOuterFence) {
  test::native_overworld::NativeDirectoryFixture fixture;
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(fixture.bytes).ok());
  const uint32_t at = FreeNativeOffset(rom, fixture.bytes, 2);
  WriteFence outer;
  ASSERT_TRUE(outer.Allow(0, 1, "unrelated single byte").ok());
  ScopedWriteFence scope(&rom, &outer);
  const std::vector<PlannedWrite> writes = {MakeRun(at, {0x11, 0x22})};

  EXPECT_FALSE(ApplyPlannedWrites(rom, writes).ok());

  EXPECT_EQ(rom.vector(), fixture.bytes);
}

}  // namespace
}  // namespace yaze::rom
