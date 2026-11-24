#include "rom/private_rom_diff.h"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "core/source_artifact_publisher.h"
#include "gtest/gtest.h"

namespace yaze::rom {
namespace {
namespace fs = std::filesystem;
using State = PrivateRomRangeState;
using Bytes = std::vector<uint8_t>;

class PrivateRomDiffTest : public ::testing::Test {
 protected:
  void SetUp() override {
    dir = fs::temp_directory_path() /
          ("yaze-private-rom-" +
           std::to_string(
               std::chrono::steady_clock::now().time_since_epoch().count()));
    ASSERT_TRUE(fs::create_directory(dir));
  }
  void TearDown() override {
    std::error_code ec;
    fs::remove_all(dir, ec);
  }
  std::string Write(std::string name, const Bytes& bytes) {
    std::string raw(bytes.begin(), bytes.end());
    std::ofstream(dir / name, std::ios::binary).write(raw.data(), raw.size());
    return core::ComputeSourceArtifactSha256(raw);
  }
  Bytes Read(std::string name) {
    std::ifstream in(dir / name, std::ios::binary);
    return Bytes(std::istreambuf_iterator<char>(in), {});
  }
  absl::StatusOr<PrivateRomDiff> Review(const Bytes& base, const Bytes& offer,
                                        const Bytes& live,
                                        const Bytes& header = {}) {
    const auto b = Write("base.sfc", base), c = Write("offer.sfc", offer);
    return LoadPrivateRomDiff(dir / "base.sfc", b, dir / "offer.sfc", c, live,
                              header, dir / "current.sfc");
  }
  fs::path dir;
};

TEST_F(PrivateRomDiffTest,
       AdjacentStatesSplitAndExportPreservesCurrentOnlyChanges) {
  Bytes base{1, 2, 3, 4, 5, 6}, offer{9, 8, 7, 4, 6, 6},
      current{1, 8, 4, 4, 5, 42};
  auto diff = Review(base, offer, current);
  ASSERT_TRUE(diff.ok()) << diff.status();
  ASSERT_EQ(diff->ranges.size(), 4u);
  EXPECT_EQ(diff->ranges[0].state, State::kApplicable);
  EXPECT_EQ(diff->ranges[1].state, State::kAlreadyApplied);
  EXPECT_EQ(diff->ranges[2].state, State::kConflict);
  EXPECT_EQ(diff->ranges[3].begin, 4u);
  auto path = dir / "merged.sfc";
  EXPECT_FALSE(ExportPrivateRomMerge(*diff, {2}, current, {}, path).ok());
  EXPECT_FALSE(ExportPrivateRomMerge(*diff, {1}, current, {}, path).ok());
  EXPECT_FALSE(ExportPrivateRomMerge(*diff, {99}, current, {}, path).ok());
  ASSERT_FALSE(fs::exists(path));
  auto status = ExportPrivateRomMerge(*diff, {0}, current, {}, path);
  ASSERT_TRUE(status.ok()) << status;
  EXPECT_EQ(Read("merged.sfc"), (Bytes{9, 8, 4, 4, 5, 42}));
  EXPECT_EQ(Read("base.sfc"), base);
  EXPECT_EQ(Read("offer.sfc"), offer);
  EXPECT_FALSE(ExportPrivateRomMerge(*diff, {3}, current, {}, path).ok());
  EXPECT_EQ(Read("merged.sfc"), (Bytes{9, 8, 4, 4, 5, 42}));
}

TEST_F(PrivateRomDiffTest,
       SourceGuardsRejectReplacedOfferBaseAndChangedCurrent) {
  Bytes base(8, 0), offer(8, 1);
  auto diff = Review(base, offer, base);
  ASSERT_TRUE(diff.ok());
  auto output = dir / "out.sfc";
  EXPECT_FALSE(ExportPrivateRomMerge(*diff, {0}, offer, {}, output).ok());
  EXPECT_FALSE(
      ExportPrivateRomMerge(*diff, {0}, base, {}, dir / "current.sfc").ok());
  Write("offer.sfc", Bytes(8, 2));
  EXPECT_FALSE(ExportPrivateRomMerge(*diff, {0}, base, {}, output).ok());
  Write("offer.sfc", offer);
  Write("base.sfc", Bytes(8, 3));
  EXPECT_FALSE(ExportPrivateRomMerge(*diff, {0}, base, {}, output).ok());
  EXPECT_FALSE(fs::exists(output));
}

TEST_F(PrivateRomDiffTest, SizeChangesAreAtomicAndProtectConcurrentTailEdits) {
  Bytes base{1, 2, 3, 4}, offer{1, 2}, edited{1, 2, 3, 8};
  auto conflict = Review(base, offer, edited);
  ASSERT_TRUE(conflict.ok());
  ASSERT_EQ(conflict->ranges.size(), 1u);
  EXPECT_EQ(conflict->ranges[0].state, State::kConflict);
  auto shrink = Review(base, offer, base);
  ASSERT_TRUE(shrink.ok());
  ASSERT_TRUE(shrink->ranges[0].resizes_rom);
  ASSERT_TRUE(
      ExportPrivateRomMerge(*shrink, {0}, base, {}, dir / "shrink.sfc").ok());
  EXPECT_EQ(Read("shrink.sfc"), offer);
  auto grow = Review(offer, base, offer);
  ASSERT_TRUE(grow.ok());
  ASSERT_TRUE(
      ExportPrivateRomMerge(*grow, {0}, offer, {}, dir / "grow.sfc").ok());
  EXPECT_EQ(Read("grow.sfc"), base);
  auto already = Review(offer, base, base);
  ASSERT_TRUE(already.ok());
  EXPECT_EQ(already->ranges[0].state, State::kAlreadyApplied);
}

TEST_F(PrivateRomDiffTest, HeaderedProposalUsesPcOffsetsAndKeepsCurrentHeader) {
  Bytes base(0x8000, 0), wrapper(0x200, 0xab);
  Bytes raw = wrapper;
  raw.insert(raw.end(), base.begin(), base.end());
  raw[0x202] = 0x7f;
  auto diff = Review(base, raw, base, wrapper);
  ASSERT_TRUE(diff.ok());
  ASSERT_EQ(diff->ranges.size(), 1u);
  EXPECT_EQ(diff->ranges.front().begin, 2u);
  ASSERT_TRUE(
      ExportPrivateRomMerge(*diff, {0}, base, wrapper, dir / "merged.smc")
          .ok());
  EXPECT_EQ(Read("merged.smc"), raw);
}
}  // namespace
}  // namespace yaze::rom
