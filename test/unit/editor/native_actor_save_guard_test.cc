#include "app/editor/native_actor_save_guard.h"
#include <cstdlib>
#include <fstream>
#include "gtest/gtest.h"
#include "nlohmann/json.hpp"
#include "rom/rom_diff.h"
namespace yaze::editor {
namespace {
TEST(NativeActorSaveGuardTest, NoNativeAuthority) {
  core::HackManifest m;
  ActorSaveRanges r{{0x260084, 0x260086}};
  auto copy = r;
  EXPECT_FALSE(FilterReplayedActorMove(m, {1}, {2}, r));
  EXPECT_EQ(r, copy);
}
void VerifyReplay(const char* a, const char* b, size_t expected) {
  auto file = std::getenv("YAZE_ACTOR_MANIFEST");
  if (!a || !b || !file)
    GTEST_SKIP() << "Provide the retained native actor fixture and manifest";
  auto read = [](const char* f) {
    std::ifstream input(f, std::ios::binary);
    return std::vector<uint8_t>(std::istreambuf_iterator<char>(input), {});
  };
  auto before = read(a), after = read(b);
  ASSERT_GT(after.size(), 0x26e86cu);
  ASSERT_EQ(before.size(), after.size());
  core::HackManifest m;
  ASSERT_TRUE(m.LoadFromFile(file).ok());
  auto orig = rom::ComputeDiffRanges(before, after).ranges;
  ASSERT_EQ(expected, m.AnalyzePcWriteRanges(orig).size());
  auto r = orig;
  ASSERT_TRUE(FilterReplayedActorMove(m, before, after, r));
  EXPECT_TRUE(m.AnalyzePcWriteRanges(r).empty());
  r = orig;
  r.emplace_back(0x260189, 0x260190);
  r.emplace_back(0x260810, 0x260812);
  ASSERT_TRUE(FilterReplayedActorMove(m, before, after, r));
  EXPECT_EQ(2u, m.AnalyzePcWriteRanges(r).size());
  for (size_t pc : {0x260084, 0x26018a, 0x26e86a, 0x14701f}) {
    auto changed = after;
    changed[pc] ^= 1;
    r = orig;
    EXPECT_FALSE(FilterReplayedActorMove(m, before, changed, r));
    EXPECT_EQ(orig, r);
    auto bad = before;
    bad[pc] ^= 1;
    EXPECT_FALSE(FilterReplayedActorMove(m, bad, after, r));
    EXPECT_EQ(orig, r);
  }
  // Current CRCs alone never authorize a different actor code, an unrelated
  // byte in the unused part of the pool, or an uncorroborated coordinate.
  for (auto offsets :
       {std::vector<size_t>{0x260086, 0x26e86c}, std::vector<size_t>{0x26018a},
        std::vector<size_t>{0x260084}}) {
    auto altered = after;
    for (auto pc : offsets)
      altered[pc] ^= 1;
    const auto sealed = rom::RefreshLyraLayoutCrcs(altered);
    ASSERT_TRUE(sealed.ok()) << sealed.status();
    auto real_ranges = rom::ComputeDiffRanges(before, *sealed).ranges;
    auto copy = real_ranges;
    EXPECT_FALSE(FilterReplayedActorMove(m, before, *sealed, copy));
    EXPECT_EQ(real_ranges, copy);
  }
  std::ifstream in(file);
  nlohmann::json doc;
  in >> doc;
  doc["protected_regions"]["regions"].push_back({{"start", "0x4C8084"},
                                                 {"end", "0x4C8086"},
                                                 {"module", "Hook"},
                                                 {"size", 2},
                                                 {"hook_count", 1}});
  core::HackManifest hook;
  ASSERT_TRUE(hook.LoadFromString(doc.dump()).ok());
  ASSERT_TRUE(hook.IsProtected(0x4c8084));
  r = orig;
  EXPECT_FALSE(FilterReplayedActorMove(hook, before, after, r));
  EXPECT_EQ(orig, r);
}
TEST(NativeActorSaveGuardTest, ScopedRepackAndNegativeControls) {
  VerifyReplay(std::getenv("YAZE_ACTOR_BEFORE"),
               std::getenv("YAZE_ACTOR_AFTER"), 11);
}
TEST(NativeActorSaveGuardTest, FourBoundMovesInOneList) {
  VerifyReplay(std::getenv("YAZE_ACTOR_BATCH_BEFORE"),
               std::getenv("YAZE_ACTOR_BATCH_AFTER"), 4);
}
}  // namespace
}  // namespace yaze::editor
