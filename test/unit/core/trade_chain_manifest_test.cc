#include "core/trade_chain_manifest.h"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>

#include "core/project.h"
#include "gtest/gtest.h"

namespace yaze::core {
namespace {

namespace fs = std::filesystem;

void WriteTextFile(const fs::path& path, const std::string& content) {
  fs::create_directories(path.parent_path());
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  out.write(content.data(), static_cast<std::streamsize>(content.size()));
  ASSERT_TRUE(out.good());
}

std::string ReadTextFile(const fs::path& path) {
  std::ifstream in(path, std::ios::binary);
  return std::string(std::istreambuf_iterator<char>(in), {});
}

class TradeChainManifestTest : public testing::Test {
 protected:
  void SetUp() override {
    root_ = fs::temp_directory_path() /
            ("yaze-trade-chain-manifest-" +
             std::to_string(
                 std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(root_ / "Data/graphics");
  }

  void TearDown() override {
    std::error_code ec;
    fs::remove_all(root_, ec);
  }

  fs::path root_;
};

TEST_F(TradeChainManifestTest,
       ParsesSerializesAndRoundTripsCompleteGenericManifest) {
  const std::string json_doc = R"json({
    "schema_version": 1,
    "description": "Generic trade progression fixture",
    "chains": [
      {
        "id": "chain_alpha",
        "title": "Alpha Exchange",
        "save_address": "0x7EF43D",
        "max_steps": 10,
        "steps": [
          {
            "step_index": 1,
            "label": "Token Ribbon",
            "icon_asset_id": "icon_sheet_01",
            "icon_source": "Data/graphics/sample_icon.2bpp",
            "icon_tiles": [0, 1, 16, 17],
            "icon_palette": 3,
            "giver_sprite_id": "0xE8",
            "giver_subtype": 2,
            "giver_asset_id": "npc_trader_01",
            "location_kind": "overworld",
            "location_id": "0x10",
            "dialogue_id": "0x0123",
            "reward_item_id": 22,
            "notes": "Starter handoff in outdoor clearing"
          },
          {
            "step_index": 2,
            "label": "Final Emblem",
            "icon_asset_id": "icon_sheet_01",
            "icon_source": "Data/graphics/sample_icon.2bpp",
            "icon_tiles": ["0x145", "0x148", "0x149", "0x14A"],
            "icon_palette": 7,
            "giver_sprite_id": 115,
            "giver_subtype": 0,
            "giver_asset_id": "npc_elder_02",
            "location_kind": "room",
            "location_id": "0x11A",
            "dialogue_id": 456,
            "reward_item_id": "0x16",
            "notes": "Indoor shrine completion"
          }
        ]
      }
    ]
  })json";

  const fs::path manifest_path =
      root_ / TradeChainManifest::kDefaultRelativePath;
  auto parsed = TradeChainManifest::Parse(json_doc, manifest_path, root_);
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  EXPECT_EQ(parsed->schema_version, 1);
  EXPECT_EQ(parsed->description, "Generic trade progression fixture");
  ASSERT_EQ(parsed->chains.size(), 1u);

  const auto& chain = parsed->chains[0];
  EXPECT_EQ(chain.id, "chain_alpha");
  EXPECT_EQ(chain.title, "Alpha Exchange");
  EXPECT_EQ(chain.save_address, 0x7EF43Du);
  EXPECT_EQ(chain.max_steps, 10);
  ASSERT_EQ(chain.steps.size(), 2u);

  const auto& s1 = chain.steps[0];
  EXPECT_EQ(s1.step_index, 1);
  EXPECT_EQ(s1.label, "Token Ribbon");
  EXPECT_EQ(s1.icon_asset_id, "icon_sheet_01");
  EXPECT_EQ(s1.icon_source, "Data/graphics/sample_icon.2bpp");
  EXPECT_EQ(s1.icon_tiles, (std::vector<int>{0, 1, 16, 17}));
  EXPECT_EQ(s1.icon_palette, 3);
  EXPECT_EQ(s1.giver_sprite_id, 0xE8);
  EXPECT_EQ(s1.giver_subtype, 2);
  EXPECT_EQ(s1.giver_asset_id, "npc_trader_01");
  EXPECT_EQ(s1.location_kind, TradeLocationKind::kOverworld);
  EXPECT_EQ(s1.location_id, 0x10);
  EXPECT_EQ(s1.dialogue_id, 0x0123);
  EXPECT_EQ(s1.reward_item_id, 22);
  EXPECT_EQ(s1.notes, "Starter handoff in outdoor clearing");

  const auto& s2 = chain.steps[1];
  EXPECT_EQ(s2.step_index, 2);
  EXPECT_EQ(s2.icon_tiles, (std::vector<int>{0x145, 0x148, 0x149, 0x14A}));
  EXPECT_EQ(s2.icon_palette, 7);
  EXPECT_EQ(s2.location_kind, TradeLocationKind::kRoom);
  EXPECT_EQ(s2.location_id, 0x11A);
  EXPECT_EQ(s2.reward_item_id, 0x16);

  const std::string serialized = parsed->Serialize();
  auto reparsed = TradeChainManifest::Parse(serialized, manifest_path, root_);
  ASSERT_TRUE(reparsed.ok()) << reparsed.status();
  EXPECT_EQ(reparsed->chains, parsed->chains);
  EXPECT_EQ(reparsed->description, parsed->description);
}

TEST_F(TradeChainManifestTest, RejectsNonMonotonicAndDuplicateStepIndices) {
  const fs::path manifest_path = root_ / "Data/trade_chains.json";

  const std::string duplicate_idx = R"json({
    "schema_version": 1,
    "chains": [{
      "id": "chain_alpha",
      "title": "Alpha",
      "max_steps": 5,
      "steps": [
        {"step_index": 1, "label": "step_01"},
        {"step_index": 1, "label": "step_02"}
      ]
    }]
  })json";
  EXPECT_FALSE(
      TradeChainManifest::Parse(duplicate_idx, manifest_path, root_).ok());

  const std::string decreasing_idx = R"json({
    "schema_version": 1,
    "chains": [{
      "id": "chain_alpha",
      "title": "Alpha",
      "max_steps": 5,
      "steps": [
        {"step_index": 3, "label": "step_01"},
        {"step_index": 2, "label": "step_02"}
      ]
    }]
  })json";
  EXPECT_FALSE(
      TradeChainManifest::Parse(decreasing_idx, manifest_path, root_).ok());

  const std::string exceeds_max = R"json({
    "schema_version": 1,
    "chains": [{
      "id": "chain_alpha",
      "title": "Alpha",
      "max_steps": 2,
      "steps": [
        {"step_index": 1, "label": "step_01"},
        {"step_index": 3, "label": "step_02"}
      ]
    }]
  })json";
  EXPECT_FALSE(
      TradeChainManifest::Parse(exceeds_max, manifest_path, root_).ok());

  const std::string negative_idx = R"json({
    "schema_version": 1,
    "chains": [{
      "id": "chain_alpha",
      "title": "Alpha",
      "max_steps": 2,
      "steps": [
        {"step_index": -1, "label": "step_01"}
      ]
    }]
  })json";
  EXPECT_FALSE(
      TradeChainManifest::Parse(negative_idx, manifest_path, root_).ok());
}

TEST_F(TradeChainManifestTest, RejectsOutOfBoundsTilePaletteLocationAndBadIds) {
  const fs::path manifest_path = root_ / "Data/trade_chains.json";

  const std::string bad_tile_high = R"json({
    "chains": [{
      "id": "chain_alpha",
      "steps": [{"step_index": 1, "label": "step_01", "icon_tiles": [1024]}]
    }]
  })json";
  EXPECT_FALSE(
      TradeChainManifest::Parse(bad_tile_high, manifest_path, root_).ok());

  const std::string bad_tile_neg = R"json({
    "chains": [{
      "id": "chain_alpha",
      "steps": [{"step_index": 1, "label": "step_01", "icon_tiles": [-1]}]
    }]
  })json";
  EXPECT_FALSE(
      TradeChainManifest::Parse(bad_tile_neg, manifest_path, root_).ok());

  const std::string bad_palette = R"json({
    "chains": [{
      "id": "chain_alpha",
      "steps": [{"step_index": 1, "label": "step_01", "icon_palette": 8}]
    }]
  })json";
  EXPECT_FALSE(
      TradeChainManifest::Parse(bad_palette, manifest_path, root_).ok());

  const std::string bad_ow_location = R"json({
    "chains": [{
      "id": "chain_alpha",
      "steps": [{
        "step_index": 1,
        "label": "step_01",
        "location_kind": "overworld",
        "location_id": "0xC0"
      }]
    }]
  })json";
  EXPECT_FALSE(
      TradeChainManifest::Parse(bad_ow_location, manifest_path, root_).ok());

  const std::string bad_room_location = R"json({
    "chains": [{
      "id": "chain_alpha",
      "steps": [{
        "step_index": 1,
        "label": "step_01",
        "location_kind": "room",
        "location_id": "0x128"
      }]
    }]
  })json";
  EXPECT_FALSE(
      TradeChainManifest::Parse(bad_room_location, manifest_path, root_).ok());

  const std::string bad_kind = R"json({
    "chains": [{
      "id": "chain_alpha",
      "steps": [{
        "step_index": 1,
        "label": "step_01",
        "location_kind": "dungeon"
      }]
    }]
  })json";
  EXPECT_FALSE(TradeChainManifest::Parse(bad_kind, manifest_path, root_).ok());

  const std::string bad_id = R"json({
    "chains": [{
      "id": "bad;id",
      "steps": [{"step_index": 1, "label": "step_01"}]
    }]
  })json";
  EXPECT_FALSE(TradeChainManifest::Parse(bad_id, manifest_path, root_).ok());
}

TEST_F(TradeChainManifestTest, RejectsPathTraversalInIconSource) {
  const fs::path manifest_path = root_ / "Data/trade_chains.json";

  for (const std::string& bad_path : {
           std::string("../../outside.2bpp"),
           std::string("Data/../../outside.2bpp"),
           std::string("/tmp/abs_icon.2bpp"),
           std::string("C:\\icons\\sample_icon.2bpp"),
       }) {
    const std::string doc = R"json({
      "schema_version": 1,
      "chains": [{
        "id": "chain_alpha",
        "steps": [{
          "step_index": 1,
          "label": "step_01",
          "icon_source": ")json" +
                            bad_path + R"json("
        }]
      }]
    })json";
    EXPECT_FALSE(TradeChainManifest::Parse(doc, manifest_path, root_).ok())
        << bad_path;
  }

  auto resolved =
      ResolveTradeChainAssetPath(root_, "Data/graphics/sample_icon.2bpp");
  ASSERT_TRUE(resolved.ok()) << resolved.status();
  EXPECT_EQ(resolved->filename(), "sample_icon.2bpp");
}

TEST_F(TradeChainManifestTest,
       AtomicSaveToFilePreservesExistingOnValidationErrorAndSupportsCas) {
  const fs::path target = root_ / TradeChainManifest::kDefaultRelativePath;

  TradeChainManifest valid;
  valid.code_root = root_.string();
  TradeChainDefinition chain;
  chain.id = "chain_alpha";
  chain.title = "Chain Alpha";
  chain.save_address = 0x7EF43D;
  chain.max_steps = 8;
  chain.steps.push_back(TradeChainStep{
      .step_index = 1,
      .label = "step_01",
      .icon_asset_id = "sample_icon",
      .icon_source = "Data/graphics/sample_icon.2bpp",
      .icon_tiles = {0, 1, 16, 17},
      .icon_palette = 2,
      .giver_sprite_id = 0xE8,
      .giver_subtype = 0,
      .giver_asset_id = "npc_alpha",
      .location_kind = TradeLocationKind::kOverworld,
      .location_id = 0x10,
      .dialogue_id = 0x0042,
      .reward_item_id = 0x16,
      .notes = "Initial note",
  });
  valid.chains.push_back(chain);

  ASSERT_TRUE(valid.SaveToFile(target, std::nullopt).ok());
  const std::string baseline_bytes = ReadTextFile(target);
  ASSERT_FALSE(baseline_bytes.empty());

  // Invalid mutation must fail before writing, preserving exact baseline bytes.
  TradeChainManifest invalid = valid;
  invalid.chains[0].steps[0].icon_palette = 9;
  EXPECT_FALSE(invalid.SaveToFile(target).ok());
  EXPECT_EQ(ReadTextFile(target), baseline_bytes);

  // CAS save succeeds when expected_bytes matches disk, then rejects stale CAS.
  TradeChainManifest updated = valid;
  updated.chains[0].steps[0].label = "step_01_edited";
  ASSERT_TRUE(updated.SaveToFile(target, baseline_bytes).ok());

  TradeChainManifest stale = valid;
  stale.chains[0].steps[0].label = "stale_overwrite";
  EXPECT_FALSE(stale.SaveToFile(target, baseline_bytes).ok());

  auto reloaded = TradeChainManifest::LoadFromFile(target, root_);
  ASSERT_TRUE(reloaded.ok()) << reloaded.status();
  ASSERT_EQ(reloaded->chains.size(), 1u);
  EXPECT_EQ(reloaded->chains[0].steps[0].label, "step_01_edited");
}

TEST_F(TradeChainManifestTest,
       ProjectDiscoveryAndStepReorderingHelpersWorkCleanly) {
  project::YazeProject proj;
  proj.filepath = (root_ / "project.yaze").string();
  proj.code_folder = root_.string();
  proj.name = "Trade Test Project";
  ASSERT_TRUE(proj.Save().ok());

  auto default_path = TradeChainManifest::DefaultManifestPath(proj);
  ASSERT_TRUE(default_path.ok());
  EXPECT_EQ(default_path->filename(), "trade_chains.json");
  EXPECT_FALSE(TradeChainManifest::ResolveManifestPath(proj).ok());

  const std::string doc = R"json({
    "schema_version": 1,
    "chains": [{
      "id": "chain_alpha",
      "title": "Alpha Chain",
      "max_steps": 6,
      "steps": [
        {"step_index": 1, "label": "First Item Token"},
        {"step_index": 2, "label": "Second"}
      ]
    }]
  })json";
  WriteTextFile(*default_path, doc);

  auto loaded = TradeChainManifest::Load(proj);
  ASSERT_TRUE(loaded.ok()) << loaded.status();
  ASSERT_EQ(loaded->chains.size(), 1u);
  auto chain = loaded->chains[0];

  EXPECT_EQ(FormatTradeChainMenuBanner("First Item Token"), "First Item Tok");
  EXPECT_EQ(FormatTradeChainMenuBanner("Short"), "Short");

  EXPECT_TRUE(SwapTradeChainSteps(&chain, 0, 1));
  EXPECT_EQ(chain.steps[0].step_index, 1);
  EXPECT_EQ(chain.steps[0].label, "Second");
  EXPECT_EQ(chain.steps[1].step_index, 2);
  EXPECT_EQ(chain.steps[1].label, "First Item Token");
}

}  // namespace
}  // namespace yaze::core
