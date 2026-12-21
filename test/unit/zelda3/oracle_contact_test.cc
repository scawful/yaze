#include "zelda3/overworld/oracle_contact.h"

#include "gtest/gtest.h"

namespace yaze::zelda3 {
TEST(OracleContact, SearchUsesLocalContactNotSharedTileNumber) {
  struct Cell {
    int tile16_id;
    bool resolved;
    std::array<uint8_t, 4> quad_tile_types;
  };
  const Cell first{0xec8, true, {0x65, 0x65, 0x65, 0x65}};
  const Cell other{0xec8, true, {0x22, 0x22, 0x22, 0x22}};
  OracleContactFocus focus;
  focus.Reset(true, true);
  focus.filter = 0x65;
  EXPECT_TRUE(focus.Contains(first));
  EXPECT_FALSE(focus.Contains(other));
  EXPECT_FALSE(focus.Contains(Cell{0xec8, false, first.quad_tile_types}));
}
TEST(OracleContact, SameCharacterDifferentParent) {
  for (auto id : {0x09a, 0x16a}) {
    EXPECT_TRUE(IsCrenelVine(0x36, id, true));
    EXPECT_FALSE(IsCrenelVine(0xb0, id, true));
    EXPECT_FALSE(IsCrenelVine(0x36, id, false));
  }
  for (int id = 0; id < 1024; ++id) {
    EXPECT_EQ(OracleContactIndex(id), id % 512);
    EXPECT_EQ(IsCrenelVine(0x36, id, true),
              id == 0x09a || id == 0x16a || id == 0x29a || id == 0x36a);
    EXPECT_FALSE(IsCrenelVine(0x37, id, true));
    EXPECT_FALSE(IsCrenelVine(0x36, id, false));
  }
  EXPECT_FALSE(IsCrenelVine(0x36, 0x01d, true));
}
TEST(OracleContact, CannotInferRuleFromOneLookup) {
  constexpr auto standard =
      "CrenelVineTileType:\nJML CrenelVineTileType|$800000\n"
      "TXA : EOR.w #$009A : BEQ .passage\nTXA : EOR.w #$016A : BNE .shared\n"
      ".passage\n  LDA.w #$0065";
  constexpr auto fast =
      "CMP.w #$0036 : BNE +\n    JSL Oracle_CrenelVineTileType|$800000";
  EXPECT_TRUE(HasCrenelVineRule(standard, fast));
  EXPECT_FALSE(HasCrenelVineRule(standard, ""));
  EXPECT_FALSE(HasCrenelVineRule("", fast));
  EXPECT_FALSE(HasCrenelVineRule(std::string(";") + standard, fast));
  EXPECT_FALSE(HasCrenelVineRule(standard, std::string(";") + fast));
  EXPECT_TRUE(HasCrenelVineRule(
      standard,
      "CMP.w #$0036 : BNE +\r\n    JSL Oracle_CrenelVineTileType|$800000"));
}
TEST(OracleContact, MixedPassageRequiresTwoOpenAndNoHazard) {
  EXPECT_TRUE(OraclePassageShape({0, 0, 0x65, 0x65}));
  EXPECT_TRUE(OraclePassageShape({0x65, 2, 0x48, 1}));
  EXPECT_FALSE(OraclePassageShape({0x65, 2, 2, 2}));
  EXPECT_FALSE(OraclePassageShape({0x65, 0x65, 8, 0}));
  EXPECT_FALSE(OraclePassageShape({0, 0, 0, 0}));
}
TEST(OracleContact, PinKeepsPageAndCellUntilProjectSwitch) {
  OracleContactFocus focus;
  focus.Reset(true, true);
  focus.Follow(0x36, 401);
  focus.filter = 0x64;
  focus.pinned = true;
  focus.Follow(0x37, 0);
  EXPECT_TRUE(focus.OnPage(0x36));
  EXPECT_FALSE(focus.OnPage(0x37));
  EXPECT_EQ(focus.cell, 401);
  EXPECT_TRUE(focus.Matches(0x64));
  focus.Reset(true, false);
  EXPECT_FALSE(focus.vine_rule);
  EXPECT_FALSE(focus.OnPage(0x36));
  EXPECT_FALSE(focus.Matches(0x64));
  EXPECT_FALSE(focus.pinned);
}
TEST(OracleContact, NonOracleAndMinishDocumentStaySeparate) {
  OracleContactFocus focus;
  focus.Reset(false, true);
  focus.Follow(0x36, 401);
  EXPECT_FALSE(focus.vine_rule);
  EXPECT_FALSE(focus.OnPage(0x36));
  focus.Reset(true, true);
  focus.Follow(0xc0, 0);
  EXPECT_FALSE(focus.OnPage(0xc0));
  EXPECT_STREQ(OracleContactName(0x64), "Minish portal");
  EXPECT_STREQ(OracleContactName(0x65), "Minish passage");
  EXPECT_EQ(OracleContactName(0xff), nullptr);
}
}  // namespace yaze::zelda3
