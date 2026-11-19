#include "app/editor/agent/play_catalog.h"

#ifndef PLAY_CATALOG_SELFTEST
#include "app/editor/agent/review_board.h"

#include "gtest/gtest.h"
#include "nlohmann/json.hpp"
#endif

#include <array>
#include <cstdio>
#include <cstring>
#include <string>

namespace yaze::editor {
namespace {

constexpr std::string_view kCheckpoints = R"({
  "schema": "oracle-debug-checkpoints/1",
  "checkpoints": [
    {
      "id": "intro-bed",
      "label": "Bed",
      "location": {"entrance": "0x01"},
      "writes": [{"addr": "0x7EF3C5", "value": "0x00", "name": "GameState"}]
    },
    {
      "id": "fortress-open",
      "label": "Fortress",
      "after": "intro-bed",
      "location": {"entrance": "0x37"},
      "writes": [{"addr": "0x7EF3D4", "set_bits": "0x02", "name": "MakuTreeQuest"}]
    }
  ],
  "todo": [{"id": "abyss-owl", "reason": "not placed"}]
})";

constexpr std::string_view kWarps = R"({
  "schema": "oracle-debug-warps/1",
  "entrances": [
    {"id": "0x01", "label": "Link's House", "room": "0x0104", "area": "0x33"},
    {"id": "0x37", "label": "Fortress", "room": "0x000C", "area": "0x4B"},
    {"id": "0x10", "label": "Village Shop", "room": "0x0110", "area": "0x18"}
  ],
  "areas": [
    {"area": "0x40", "name": "Temporal Gate", "via_room": "0x0020"},
    {"area": "0xB0", "name": "Special", "via_room": "0x0001"}
  ]
})";

const PlayWrite* FindPoke(const PlayJump& jump, uint32_t addr) {
  for (const PlayWrite& poke : jump.warp_pokes) {
    if (poke.addr == addr) {
      return &poke;
    }
  }
  return nullptr;
}

}  // namespace

std::string CatalogContractFailure() {
  if (ApplyPlayWrite(0x10, "set_bits", 0x02) != 0x12) {
    return "set_bits";
  }
  if (ApplyPlayWrite(0xFF, "clear_bits", 0x0F) != 0xF0) {
    return "clear_bits";
  }
  if (ApplyPlayWrite(0x11, "value", 0x03) != 0x03) {
    return "value";
  }
  std::array<uint8_t, 0x500> block{};
  if (StampSaveChecksum(block.data(), block.size()) != 0x5A5A) {
    return "checksum";
  }
  if (block[0x4FE] != 0x5A || block[0x4FF] != 0x5A) {
    return "checksum bytes";
  }

  const PlayCatalog catalog = ParsePlayCatalog(kCheckpoints, kWarps);
  if (!catalog.error.empty()) {
    return catalog.error;
  }
  const PlayJump* fortress =
      FindPlayJump(catalog, "checkpoint", "fortress-open");
  if (fortress == nullptr) {
    return "missing fortress";
  }
  if (fortress->chain.size() != 2 || fortress->chain[0] != "intro-bed" ||
      fortress->chain[1] != "fortress-open") {
    return "chain order";
  }
  if (fortress->story_writes.size() != 2 ||
      fortress->story_writes[0].op != "value" ||
      fortress->story_writes[1].op != "set_bits") {
    return "story writes";
  }
  if (fortress->method != "reload") {
    return "fortress method " + fortress->method;
  }
  const PlayWrite* entrance = FindPoke(*fortress, 0x7E010E);
  const PlayWrite* module = FindPoke(*fortress, 0x7E0010);
  const PlayWrite* world = FindPoke(*fortress, 0x7EF3CA);
  if (entrance == nullptr || entrance->operand != 0x37 || module == nullptr ||
      module->operand != 0x05 || world == nullptr || world->operand != 0x40) {
    return "fortress pokes";
  }
  const PlayJump* shop = FindPlayJump(catalog, "warp-entrance", "0x10");
  if (shop == nullptr || shop->method != "unsupported") {
    return "shop should be unsupported";
  }
  const PlayJump* gate = FindPlayJump(catalog, "warp-area", "0x40");
  const PlayWrite* area_module =
      gate == nullptr ? nullptr : FindPoke(*gate, 0x7E0010);
  if (gate == nullptr || gate->method != "area" || area_module == nullptr ||
      area_module->operand != 0x08) {
    return "area warp";
  }
  const PlayJump* special = FindPlayJump(catalog, "warp-area", "0xB0");
  if (special == nullptr || !special->unsupported()) {
    return "special area";
  }
  const PlayJump* todo = FindPlayJump(catalog, "checkpoint", "abyss-owl");
  if (todo == nullptr || !todo->todo) {
    return "todo row";
  }
  const PlayCatalog bad = ParsePlayCatalog("{\"schema\":\"other\"}", kWarps);
  if (bad.error.empty()) {
    return "bad schema accepted";
  }
  return {};
}

#ifndef PLAY_CATALOG_SELFTEST
TEST(PlayCatalogTest, SharedCheckpointWarpContract) {
  EXPECT_EQ(CatalogContractFailure(), "");
}

TEST(PlayCatalogTest, FeedbackRoundTripKeepsPlayAndOmitsEmptyPlay) {
  ReviewBoard board;
  board.id = "q296-play";
  board.board_sha256 = "abc";
  ReviewBoardFeedbackEntry entry;
  entry.decision = "needs_changes";
  entry.category = "general";
  entry.comment = "seam";
  entry.at_utc = "2026-11-18T00:00:00Z";
  entry.play.source = std::string(kPlaySourceYaze);
  entry.play.kind = "checkpoint";
  entry.play.id = "fortress-open";
  entry.play.label = "Fortress";
  entry.play.savestate = "state.mss";

  const auto text = BuildReviewBoardFeedback(board, entry, "");
  ASSERT_TRUE(text.ok()) << text.status();
  const auto json = nlohmann::json::parse(*text);
  const auto& saved = json.at("history").at(0);
  EXPECT_EQ(saved.at("play").at("source"), "yaze");
  EXPECT_EQ(saved.at("play").at("jump").at("id"), "fortress-open");
  EXPECT_EQ(saved.at("play").at("savestate"), "state.mss");

  ReviewBoardFeedbackEntry plain = entry;
  plain.play = {};
  plain.comment = "no jump";
  const auto plain_text = BuildReviewBoardFeedback(board, plain, *text);
  ASSERT_TRUE(plain_text.ok()) << plain_text.status();
  const auto again = nlohmann::json::parse(*plain_text);
  EXPECT_EQ(again.at("history").size(), 2);
  EXPECT_TRUE(again.at("history").at(0).contains("play"));
  EXPECT_FALSE(again.at("history").at(1).contains("play"));
}
#endif

}  // namespace yaze::editor

#ifdef PLAY_CATALOG_SELFTEST
int main() {
  const std::string failure = yaze::editor::CatalogContractFailure();
  if (!failure.empty()) {
    std::fprintf(stderr, "PlayCatalog self-check failed: %s\n",
                 failure.c_str());
    return 1;
  }
  std::printf("PlayCatalog self-check ok\n");
  return 0;
}
#endif
