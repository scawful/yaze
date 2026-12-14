#include "hacks/oracle/oracle_menu_registry.h"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <system_error>

#include <gtest/gtest.h>
#include "absl/status/status.h"

namespace yaze::core {
namespace {

std::filesystem::path MakeTempRoot() {
  const auto nonce =
      std::chrono::steady_clock::now().time_since_epoch().count();
  return std::filesystem::temp_directory_path() /
         ("yaze_oracle_menu_registry_test_" + std::to_string(nonce));
}

void WriteTextFile(const std::filesystem::path& path, const std::string& text) {
  std::error_code ec;
  std::filesystem::create_directories(path.parent_path(), ec);
  ASSERT_FALSE(ec);
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  ASSERT_TRUE(out.is_open());
  out << text;
  ASSERT_TRUE(out.good());
}

std::string ReadTextFile(const std::filesystem::path& path) {
  std::ifstream in(path, std::ios::binary);
  EXPECT_TRUE(in.is_open());
  std::stringstream buffer;
  buffer << in.rdbuf();
  return buffer.str();
}

}  // namespace

TEST(OracleMenuRegistryTest, BuildRegistryParsesMenuBinsDrawAndComponents) {
  const std::filesystem::path root = MakeTempRoot();
  const std::filesystem::path menu_asm = root / "Menu" / "menu.asm";
  const std::filesystem::path bin_file =
      root / "Menu" / "tilemaps" / "menu_frame.tilemap";

  WriteTextFile(menu_asm,
                "Menu_DrawBackground:\n"
                "  RTS\n"
                "menu_frame: incbin \"tilemaps/menu_frame.tilemap\"\n"
                "Menu_ItemCursorPositions:\n"
                "  dw menu_offset(6,2)  ; bow\n"
                "  dw menu_offset(6,5)  ; boom\n"
                "  JSR Menu_DrawBackground\n");

  WriteTextFile(bin_file, std::string(16, '\xAB'));

  auto registry_or = BuildOracleMenuRegistry(root);
  ASSERT_TRUE(registry_or.ok()) << registry_or.status();
  const auto& registry = registry_or.value();

  ASSERT_EQ(registry.asm_files.size(), 1u);
  ASSERT_EQ(registry.bins.size(), 1u);
  EXPECT_EQ(registry.bins[0].label, "menu_frame");
  EXPECT_TRUE(registry.bins[0].exists);
  EXPECT_EQ(registry.bins[0].size_bytes, 16u);

  ASSERT_EQ(registry.components.size(), 2u);
  EXPECT_EQ(registry.components[0].table_label, "Menu_ItemCursorPositions");
  EXPECT_EQ(registry.components[0].index, 0);
  EXPECT_EQ(registry.components[0].row, 6);
  EXPECT_EQ(registry.components[0].col, 2);
  EXPECT_EQ(registry.components[0].note, "bow");

  bool found_draw = false;
  for (const auto& routine : registry.draw_routines) {
    if (routine.label == "Menu_DrawBackground") {
      found_draw = true;
      EXPECT_GE(routine.references, 1);
    }
  }
  EXPECT_TRUE(found_draw);

  std::error_code ec;
  std::filesystem::remove_all(root, ec);
}

TEST(OracleMenuRegistryTest, SetOffsetDryRunAndWriteBehavior) {
  const std::filesystem::path root = MakeTempRoot();
  const std::filesystem::path menu_entry = root / "Menu" / "menu.asm";
  const std::filesystem::path menu_select =
      root / "Menu" / "menu_select_item.asm";

  WriteTextFile(menu_entry, "incsrc \"menu_select_item.asm\"\n");
  WriteTextFile(menu_select,
                "Menu_ItemCursorPositions:\n"
                "  dw menu_offset(6,2)  ; bow\n"
                "  dw menu_offset(6,5)  ; boom\n");

  auto preview_or =
      SetOracleMenuComponentOffset(root, "Menu/menu_select_item.asm",
                                   "Menu_ItemCursorPositions", 1, 9, 14, false);
  ASSERT_TRUE(preview_or.ok()) << preview_or.status();
  EXPECT_TRUE(preview_or->changed);
  EXPECT_FALSE(preview_or->write_applied);
  EXPECT_EQ(preview_or->old_row, 6);
  EXPECT_EQ(preview_or->old_col, 5);
  EXPECT_EQ(preview_or->new_row, 9);
  EXPECT_EQ(preview_or->new_col, 14);

  const std::string before_write = ReadTextFile(menu_select);
  EXPECT_NE(before_write.find("dw menu_offset(6,5)"), std::string::npos);

  auto apply_or =
      SetOracleMenuComponentOffset(root, "Menu/menu_select_item.asm",
                                   "Menu_ItemCursorPositions", 1, 9, 14, true);
  ASSERT_TRUE(apply_or.ok()) << apply_or.status();
  EXPECT_TRUE(apply_or->changed);
  EXPECT_TRUE(apply_or->write_applied);

  const std::string after_write = ReadTextFile(menu_select);
  EXPECT_NE(after_write.find("dw menu_offset(9,14)"), std::string::npos);

  std::error_code ec;
  std::filesystem::remove_all(root, ec);
}

TEST(OracleMenuRegistryTest, SetOffsetRejectsAsmPathOutsideProjectRoot) {
  const std::filesystem::path root = MakeTempRoot();
  const std::filesystem::path menu_entry = root / "Menu" / "menu.asm";
  const std::filesystem::path external_root = MakeTempRoot();
  const std::filesystem::path external_file = external_root / "outside.asm";

  WriteTextFile(menu_entry, "; oracle root marker\n");
  WriteTextFile(external_file,
                "Menu_ItemCursorPositions:\n"
                "  dw menu_offset(6,2)  ; bow\n");

  auto edit_or = SetOracleMenuComponentOffset(
      root, external_file.string(), "Menu_ItemCursorPositions", 0, 1, 1, true);
  EXPECT_FALSE(edit_or.ok());
  EXPECT_EQ(edit_or.status().code(), absl::StatusCode::kPermissionDenied);

  const std::string unchanged = ReadTextFile(external_file);
  EXPECT_NE(unchanged.find("dw menu_offset(6,2)"), std::string::npos);

  std::error_code ec;
  std::filesystem::remove_all(root, ec);
  std::filesystem::remove_all(external_root, ec);
}

TEST(OracleMenuRegistryTest, ValidateDetectsMissingBinsAndBounds) {
  const std::filesystem::path root = MakeTempRoot();
  const std::filesystem::path menu_asm = root / "Menu" / "menu.asm";

  WriteTextFile(menu_asm,
                "Menu_ItemCursorPositions:\n"
                "  dw menu_offset(6,2)\n"
                "  dw menu_offset(40,5)\n"
                "menu_frame: incbin \"tilemaps/missing.tilemap\"\n");

  auto registry_or = BuildOracleMenuRegistry(root);
  ASSERT_TRUE(registry_or.ok()) << registry_or.status();

  const auto report = ValidateOracleMenuRegistry(registry_or.value(), 31, 31);
  EXPECT_GE(report.errors, 2);

  bool saw_missing_bin = false;
  bool saw_bounds = false;
  for (const auto& issue : report.issues) {
    if (issue.code == "missing_bin") {
      saw_missing_bin = true;
    } else if (issue.code == "component_out_of_bounds") {
      saw_bounds = true;
    }
  }
  EXPECT_TRUE(saw_missing_bin);
  EXPECT_TRUE(saw_bounds);

  std::error_code ec;
  std::filesystem::remove_all(root, ec);
}

TEST(OracleMenuRegistryTest, ValidateDetectsIndexGapsAndDuplicateCoordinates) {
  OracleMenuRegistry registry;
  registry.asm_files = {"Menu/menu_select_item.asm"};
  registry.components = {
      {.table_label = "Menu_ItemCursorPositions",
       .index = 0,
       .row = 6,
       .col = 2,
       .asm_path = "Menu/menu_select_item.asm",
       .line = 10},
      {.table_label = "Menu_ItemCursorPositions",
       .index = 2,
       .row = 6,
       .col = 2,
       .asm_path = "Menu/menu_select_item.asm",
       .line = 11},
  };

  const auto report = ValidateOracleMenuRegistry(registry, 31, 31);
  EXPECT_GE(report.errors, 1);
  EXPECT_GE(report.warnings, 1);

  const bool has_gap = std::any_of(report.issues.begin(), report.issues.end(),
                                   [](const OracleMenuValidationIssue& issue) {
                                     return issue.code == "component_index_gap";
                                   });
  const bool has_duplicate_coordinate =
      std::any_of(report.issues.begin(), report.issues.end(),
                  [](const OracleMenuValidationIssue& issue) {
                    return issue.code == "duplicate_component_coordinate";
                  });

  EXPECT_TRUE(has_gap);
  EXPECT_TRUE(has_duplicate_coordinate);
}

TEST(OracleMenuRegistryTest,
     RawOffsetFormParsesToMacroEquivalentAndRoundTrips) {
  const std::filesystem::path root = MakeTempRoot();
  const std::filesystem::path menu_entry = root / "Menu" / "menu.asm";
  const std::filesystem::path menu_select =
      root / "Menu" / "menu_select_item.asm";

  WriteTextFile(menu_entry, "incsrc \"menu_select_item.asm\"\n");
  WriteTextFile(menu_select,
                "Menu_ItemCursorPositions:\n"
                "  dw menu_offset(15,16) ; macro control\n"
                "  dw (15*64)+(16*2)     ; $19 Portal Rod  (row 20, col 21)\n"
                "  DW ( 9 * 64 ) + ( 13 * 2 ) ; goldstar spaced\n");

  auto registry_or = BuildOracleMenuRegistry(root);
  ASSERT_TRUE(registry_or.ok()) << registry_or.status();
  const auto& components = registry_or->components;
  ASSERT_EQ(components.size(), 3u);

  // Control: macro form parses identically to before.
  EXPECT_EQ(components[0].index, 0);
  EXPECT_EQ(components[0].row, 15);
  EXPECT_EQ(components[0].col, 16);
  EXPECT_EQ(components[0].note, "macro control");

  // Example: raw (R*64)+(C*2) form parses to the exact macro-equivalent (R, C).
  EXPECT_EQ(components[1].index, 1);
  EXPECT_EQ(components[1].row, components[0].row);
  EXPECT_EQ(components[1].col, components[0].col);
  EXPECT_EQ(components[1].note, "$19 Portal Rod  (row 20, col 21)");

  // Whitespace + uppercase DW variant also parses to (row, col).
  EXPECT_EQ(components[2].index, 2);
  EXPECT_EQ(components[2].row, 9);
  EXPECT_EQ(components[2].col, 13);
  EXPECT_EQ(components[2].note, "goldstar spaced");

  // No-op round-trip on raw form reports unchanged.
  auto noop_or = SetOracleMenuComponentOffset(root, "Menu/menu_select_item.asm",
                                              "Menu_ItemCursorPositions", 1, 15,
                                              16, false);
  ASSERT_TRUE(noop_or.ok()) << noop_or.status();
  EXPECT_FALSE(noop_or->changed);
  EXPECT_EQ(noop_or->old_line, noop_or->new_line);

  // Dry-run and write on raw entry preserve raw form, padding, and comment.
  auto preview_raw_or = SetOracleMenuComponentOffset(
      root, "Menu/menu_select_item.asm", "Menu_ItemCursorPositions", 1, 12, 19,
      false);
  ASSERT_TRUE(preview_raw_or.ok()) << preview_raw_or.status();
  EXPECT_TRUE(preview_raw_or->changed);
  EXPECT_FALSE(preview_raw_or->write_applied);
  EXPECT_EQ(preview_raw_or->old_row, 15);
  EXPECT_EQ(preview_raw_or->old_col, 16);
  EXPECT_EQ(preview_raw_or->new_line,
            "  dw (12*64)+(19*2)     ; $19 Portal Rod  (row 20, col 21)");
  EXPECT_NE(ReadTextFile(menu_select).find("dw (15*64)+(16*2)"),
            std::string::npos);

  auto write_raw_or =
      SetOracleMenuComponentOffset(root, "Menu/menu_select_item.asm",
                                   "Menu_ItemCursorPositions", 1, 12, 19, true);
  ASSERT_TRUE(write_raw_or.ok()) << write_raw_or.status();
  EXPECT_TRUE(write_raw_or->changed);
  EXPECT_TRUE(write_raw_or->write_applied);
  EXPECT_EQ(write_raw_or->new_line,
            "  dw (12*64)+(19*2)     ; $19 Portal Rod  (row 20, col 21)");

  // Spaced uppercase raw entry preserves its exact spacing and DW casing.
  auto write_spaced_or =
      SetOracleMenuComponentOffset(root, "Menu/menu_select_item.asm",
                                   "Menu_ItemCursorPositions", 2, 6, 4, true);
  ASSERT_TRUE(write_spaced_or.ok()) << write_spaced_or.status();
  EXPECT_EQ(write_spaced_or->new_line,
            "  DW ( 6 * 64 ) + ( 4 * 2 ) ; goldstar spaced");

  // Control: macro entry still round-trips in menu_offset(...) form.
  auto write_macro_or =
      SetOracleMenuComponentOffset(root, "Menu/menu_select_item.asm",
                                   "Menu_ItemCursorPositions", 0, 6, 1, true);
  ASSERT_TRUE(write_macro_or.ok()) << write_macro_or.status();
  EXPECT_EQ(write_macro_or->new_line, "  dw menu_offset(6,1) ; macro control");

  // Re-parse after writes to confirm full round-trip fidelity.
  auto reread_or = BuildOracleMenuRegistry(root);
  ASSERT_TRUE(reread_or.ok()) << reread_or.status();
  ASSERT_EQ(reread_or->components.size(), 3u);
  EXPECT_EQ(reread_or->components[0].row, 6);
  EXPECT_EQ(reread_or->components[0].col, 1);
  EXPECT_EQ(reread_or->components[1].row, 12);
  EXPECT_EQ(reread_or->components[1].col, 19);
  EXPECT_EQ(reread_or->components[2].row, 6);
  EXPECT_EQ(reread_or->components[2].col, 4);

  std::error_code ec;
  std::filesystem::remove_all(root, ec);
}

TEST(OracleMenuRegistryTest, MenuItemCursorPositionsParsesAll34LogicalEntries) {
  const std::filesystem::path root = MakeTempRoot();
  const std::filesystem::path menu_entry = root / "Menu" / "menu.asm";
  const std::filesystem::path menu_select =
      root / "Menu" / "menu_select_item.asm";

  // Mirrors Oracle Menu/menu_select_item.asm:76-121 verbatim:
  // 24 macro entries ($01..$18) + 10 raw entries ($19..$22) = 34 entries
  // (no $00 entry; callers index Menu_ItemCursorPositions-2, Y).
  WriteTextFile(menu_entry, "incsrc \"menu_select_item.asm\"\n");
  WriteTextFile(
      menu_select,
      "Menu_ItemCursorPositions:\n"
      "  ; Logical IDs $01..$06\n"
      "  dw menu_offset(6,1)   ; $01 Bow         (row 11, col 6)\n"
      "  dw menu_offset(6,4)   ; $02 Boomerang   (row 11, col 9)\n"
      "  dw menu_offset(6,7)   ; $03 Hookshot    (row 11, col 12)\n"
      "  dw menu_offset(6,10)  ; $04 Bombs       (row 11, col 15)\n"
      "  dw menu_offset(9,4)   ; $05 Powder      (row 14, col 9)\n"
      "  dw menu_offset(6,19)  ; $06 Bottle 1    (row 11, col 24)\n"
      "  ; Logical IDs $07..$0C\n"
      "  dw menu_offset(9,1)   ; $07 Hammer      (row 14, col 6)\n"
      "  dw menu_offset(12,1)  ; $08 Lamp        (row 17, col 6)\n"
      "  dw menu_offset(9,7)   ; $09 Fire Rod    (row 14, col 12)\n"
      "  dw menu_offset(9,10)  ; $0A Ice Rod     (row 14, col 15)\n"
      "  dw menu_offset(15,10) ; $0B Mirror      (row 20, col 15)\n"
      "  dw menu_offset(9,19)  ; $0C Bottle 2    (row 14, col 24)\n"
      "  ; Logical IDs $0D..$12\n"
      "  dw menu_offset(15,1)  ; $0D Ocarina     (row 20, col 6)\n"
      "  dw menu_offset(12,4)  ; $0E Book        (row 17, col 9)\n"
      "  dw menu_offset(12,7)  ; $0F Somaria     (row 17, col 12)\n"
      "  dw menu_offset(15,7)  ; $10 Fishing Rod (row 20, col 12)\n"
      "  dw menu_offset(15,4)  ; $11 Feather     (row 20, col 9)\n"
      "  dw menu_offset(12,19) ; $12 Bottle 3    (row 17, col 24)\n"
      "  ; Logical IDs $13..$18\n"
      "  dw menu_offset(18,1)  ; $13 Deku Mask (Equipment)\n"
      "  dw menu_offset(18,4)  ; $14 Zora Mask (Equipment)\n"
      "  dw menu_offset(18,7)  ; $15 Wolf Mask (Equipment)\n"
      "  dw menu_offset(18,10) ; $16 Bunny Hood (Equipment)\n"
      "  dw menu_offset(18,13) ; $17 Stone Mask (Equipment)\n"
      "  dw menu_offset(15,19) ; $18 Bottle 4    (row 20, col 24)\n"
      "  ; Logical IDs $19..$22 (raw arithmetic form)\n"
      "  dw (15*64)+(16*2)     ; $19 Portal Rod  (row 20, col 21)\n"
      "  dw (9*64)+(13*2)      ; $1A Goldstar    (row 14, col 18)\n"
      "  dw (12*64)+(10*2)     ; $1B Byrna       (row 17, col 15)\n"
      "  dw (6*64)+(13*2)      ; $1C Bombchu     (row 11, col 18)\n"
      "  dw (12*64)+(13*2)     ; $1D Gust Jar    (row 17, col 18)\n"
      "  dw (15*64)+(19*2)     ; $1E Garo Mask   (Equipment)\n"
      "  dw (6*64)+(16*2)      ; $1F Clockwork Beetle (row 11, col 21)\n"
      "  dw (9*64)+(16*2)      ; $20 Switch Hook      (row 14, col 21)\n"
      "  dw (12*64)+(16*2)     ; $21 Lens of Truth    (row 17, col 21)\n"
      "  dw (15*64)+(13*2)     ; $22 Tempest Harp     (row 20, col 18)\n"
      "Menu_ItemCursorPositions_End:\n");

  auto registry_or = BuildOracleMenuRegistry(root);
  ASSERT_TRUE(registry_or.ok()) << registry_or.status();
  const auto& components = registry_or->components;
  ASSERT_EQ(components.size(), 34u);

  for (int i = 0; i < 34; ++i) {
    EXPECT_EQ(components[static_cast<size_t>(i)].table_label,
              "Menu_ItemCursorPositions");
    EXPECT_EQ(components[static_cast<size_t>(i)].index, i);
  }

  // Macro boundary entries ($01 and $18).
  EXPECT_EQ(components[0].row, 6);
  EXPECT_EQ(components[0].col, 1);
  EXPECT_EQ(components[23].row, 15);
  EXPECT_EQ(components[23].col, 19);

  // All 10 raw entries ($19..$22 -> indices 24..33).
  struct ExpectedEntry {
    int index;
    int row;
    int col;
  };
  constexpr ExpectedEntry kExpectedRawEntries[] = {
      {24, 15, 16}, {25, 9, 13}, {26, 12, 10}, {27, 6, 13},  {28, 12, 13},
      {29, 15, 19}, {30, 6, 16}, {31, 9, 16},  {32, 12, 16}, {33, 15, 13},
  };
  for (const auto& expected : kExpectedRawEntries) {
    const auto& entry = components[static_cast<size_t>(expected.index)];
    EXPECT_EQ(entry.row, expected.row) << "index=" << expected.index;
    EXPECT_EQ(entry.col, expected.col) << "index=" << expected.index;
  }

  // Validation: 0 errors, and $1E Garo Mask sharing (15,19) with $18 Bottle 4
  // is now visible as a duplicate_component_coordinate warning.
  const auto report = ValidateOracleMenuRegistry(registry_or.value(), 31, 31);
  EXPECT_EQ(report.errors, 0);
  const bool has_dup_15_19 = std::any_of(
      report.issues.begin(), report.issues.end(),
      [](const OracleMenuValidationIssue& issue) {
        return issue.code == "duplicate_component_coordinate" &&
               issue.message.find("menu_offset(15,19)") != std::string::npos;
      });
  EXPECT_TRUE(has_dup_15_19);

  // Editing the last raw entry ($22, index 33) rewrites in raw form cleanly.
  auto edit_last_or =
      SetOracleMenuComponentOffset(root, "Menu/menu_select_item.asm",
                                   "Menu_ItemCursorPositions", 33, 12, 7, true);
  ASSERT_TRUE(edit_last_or.ok()) << edit_last_or.status();
  EXPECT_EQ(edit_last_or->old_row, 15);
  EXPECT_EQ(edit_last_or->old_col, 13);
  EXPECT_EQ(edit_last_or->new_line,
            "  dw (12*64)+(7*2)     ; $22 Tempest Harp     (row 20, col 18)");

  std::error_code ec;
  std::filesystem::remove_all(root, ec);
}

TEST(OracleMenuRegistryTest, RawOffsetRejectsNonMenuOffsetArithmetic) {
  const std::filesystem::path root = MakeTempRoot();
  const std::filesystem::path menu_asm = root / "Menu" / "menu.asm";

  WriteTextFile(menu_asm,
                "Menu_ItemCursorPositions:\n"
                "  dw (15*64)+(16*2)+2  ; trailing arithmetic\n"
                "  dw (15*32)+(16*2)    ; wrong row multiplier\n"
                "  dw (15*64)+(16*4)    ; wrong col multiplier\n"
                "  dw (15*64)-(16*2)    ; subtraction\n"
                "  ; dw (15*64)+(16*2)  ; commented out\n"
                "  dw (99999999999999999999*64)+(1*2) ; overflow\n"
                "  dw (15*64)+(16*2)    ; valid\n");

  auto registry_or = BuildOracleMenuRegistry(root);
  ASSERT_TRUE(registry_or.ok()) << registry_or.status();
  ASSERT_EQ(registry_or->components.size(), 1u);
  EXPECT_EQ(registry_or->components[0].index, 0);
  EXPECT_EQ(registry_or->components[0].row, 15);
  EXPECT_EQ(registry_or->components[0].col, 16);
  EXPECT_EQ(registry_or->components[0].note, "valid");

  std::error_code ec;
  std::filesystem::remove_all(root, ec);
}

TEST(OracleMenuRegistryTest, BuildRegistryStripsCrlfAndMatchesLfEntries) {
  const std::filesystem::path base = MakeTempRoot();
  const std::filesystem::path lf_root = base / "lf";
  const std::filesystem::path crlf_root = base / "crlf";

  const std::string kMenuEntryLf = "incsrc \"menu_select_item.asm\"\n";
  const std::string kMenuEntryCrlf = "incsrc \"menu_select_item.asm\"\r\n";

  const std::string kMenuSelectLf =
      "Menu_ItemCursorPositions:\n"
      "  dw menu_offset(6,1)   ; $01 Bow\n"
      "  dw (15*64)+(16*2)     ; $19 Portal Rod\n"
      "  dw menu_offset(9,4)\n"
      "  dw (9*64)+(13*2)\n";
  const std::string kMenuSelectCrlf =
      "Menu_ItemCursorPositions:\r\n"
      "  dw menu_offset(6,1)   ; $01 Bow\r\n"
      "  dw (15*64)+(16*2)     ; $19 Portal Rod\r\n"
      "  dw menu_offset(9,4)\r\n"
      "  dw (9*64)+(13*2)\r\n";

  WriteTextFile(lf_root / "Menu" / "menu.asm", kMenuEntryLf);
  WriteTextFile(lf_root / "Menu" / "menu_select_item.asm", kMenuSelectLf);

  const std::filesystem::path crlf_select =
      crlf_root / "Menu" / "menu_select_item.asm";
  WriteTextFile(crlf_root / "Menu" / "menu.asm", kMenuEntryCrlf);
  WriteTextFile(crlf_select, kMenuSelectCrlf);

  // Control: LF fixture parses all 4 entries (macro + raw, commented + bare).
  auto lf_or = BuildOracleMenuRegistry(lf_root);
  ASSERT_TRUE(lf_or.ok()) << lf_or.status();
  const auto& lf_components = lf_or->components;
  ASSERT_EQ(lf_components.size(), 4u);
  EXPECT_EQ(lf_components[0].row, 6);
  EXPECT_EQ(lf_components[0].col, 1);
  EXPECT_EQ(lf_components[0].note, "$01 Bow");
  EXPECT_EQ(lf_components[1].row, 15);
  EXPECT_EQ(lf_components[1].col, 16);
  EXPECT_EQ(lf_components[1].note, "$19 Portal Rod");
  EXPECT_EQ(lf_components[2].row, 9);
  EXPECT_EQ(lf_components[2].col, 4);
  EXPECT_EQ(lf_components[2].note, "");
  EXPECT_EQ(lf_components[3].row, 9);
  EXPECT_EQ(lf_components[3].col, 13);
  EXPECT_EQ(lf_components[3].note, "");

  // Example: CRLF fixture strips trailing '\r' and matches LF entry-for-entry.
  auto crlf_or = BuildOracleMenuRegistry(crlf_root);
  ASSERT_TRUE(crlf_or.ok()) << crlf_or.status();
  const auto& crlf_components = crlf_or->components;
  ASSERT_EQ(crlf_components.size(), lf_components.size());
  for (size_t i = 0; i < lf_components.size(); ++i) {
    EXPECT_EQ(crlf_components[i].table_label, lf_components[i].table_label)
        << "i=" << i;
    EXPECT_EQ(crlf_components[i].index, lf_components[i].index) << "i=" << i;
    EXPECT_EQ(crlf_components[i].row, lf_components[i].row) << "i=" << i;
    EXPECT_EQ(crlf_components[i].col, lf_components[i].col) << "i=" << i;
    EXPECT_EQ(crlf_components[i].note, lf_components[i].note) << "i=" << i;
    EXPECT_EQ(crlf_components[i].asm_path, lf_components[i].asm_path)
        << "i=" << i;
    EXPECT_EQ(crlf_components[i].line, lf_components[i].line) << "i=" << i;
  }

  // Indexer and writer agree on CRLF files and preserve CRLF line endings.
  auto edit_or =
      SetOracleMenuComponentOffset(crlf_root, "Menu/menu_select_item.asm",
                                   "Menu_ItemCursorPositions", 1, 12, 19, true);
  ASSERT_TRUE(edit_or.ok()) << edit_or.status();
  EXPECT_TRUE(edit_or->changed);
  EXPECT_TRUE(edit_or->write_applied);
  EXPECT_EQ(edit_or->new_line, "  dw (12*64)+(19*2)     ; $19 Portal Rod");
  EXPECT_NE(ReadTextFile(crlf_select)
                .find("  dw (12*64)+(19*2)     ; $19 Portal Rod\r\n"),
            std::string::npos);

  auto reread_or = BuildOracleMenuRegistry(crlf_root);
  ASSERT_TRUE(reread_or.ok()) << reread_or.status();
  ASSERT_EQ(reread_or->components.size(), 4u);
  EXPECT_EQ(reread_or->components[1].row, 12);
  EXPECT_EQ(reread_or->components[1].col, 19);
  EXPECT_EQ(reread_or->components[1].note, "$19 Portal Rod");

  std::error_code ec;
  std::filesystem::remove_all(base, ec);
}

TEST(OracleMenuRegistryTest,
     ReadLinesAndRegistryStripTrailingCrAtEofWithoutNewline) {
  const std::filesystem::path base = MakeTempRoot();
  const std::filesystem::path lf_root = base / "lf";
  const std::filesystem::path cr_eof_root = base / "cr_eof";

  const std::string kMenuEntryLf = "incsrc \"menu_select_item.asm\"";
  const std::string kMenuEntryCrEof = "incsrc \"menu_select_item.asm\"\r";

  const std::string kMenuSelectLf =
      "Menu_ItemCursorPositions:\n"
      "  dw menu_offset(6,1)   ; $01 Bow\n"
      "  dw menu_offset(9,4)";
  const std::string kMenuSelectCrEof =
      "Menu_ItemCursorPositions:\r\n"
      "  dw menu_offset(6,1)   ; $01 Bow\r\n"
      "  dw menu_offset(9,4)\r";

  WriteTextFile(lf_root / "Menu" / "menu.asm", kMenuEntryLf);
  WriteTextFile(lf_root / "Menu" / "menu_select_item.asm", kMenuSelectLf);

  const std::filesystem::path cr_eof_select =
      cr_eof_root / "Menu" / "menu_select_item.asm";
  WriteTextFile(cr_eof_root / "Menu" / "menu.asm", kMenuEntryCrEof);
  WriteTextFile(cr_eof_select, kMenuSelectCrEof);

  // Control: LF file without trailing newline.
  auto lf_or = BuildOracleMenuRegistry(lf_root);
  ASSERT_TRUE(lf_or.ok()) << lf_or.status();
  ASSERT_EQ(lf_or->components.size(), 2u);
  EXPECT_EQ(lf_or->components[1].row, 9);
  EXPECT_EQ(lf_or->components[1].col, 4);

  // EOF line with trailing '\r' and no trailing '\n' exercises both
  // GetLineStrippingCr and ReadLines' end == npos StripTrailingCr path.
  auto cr_or = BuildOracleMenuRegistry(cr_eof_root);
  ASSERT_TRUE(cr_or.ok()) << cr_or.status();
  ASSERT_EQ(cr_or->components.size(), 2u);
  EXPECT_EQ(cr_or->components[0].row, 6);
  EXPECT_EQ(cr_or->components[0].col, 1);
  EXPECT_EQ(cr_or->components[0].note, "$01 Bow");
  EXPECT_EQ(cr_or->components[1].row, 9);
  EXPECT_EQ(cr_or->components[1].col, 4);

  auto edit_or =
      SetOracleMenuComponentOffset(cr_eof_root, "Menu/menu_select_item.asm",
                                   "Menu_ItemCursorPositions", 1, 10, 5, true);
  ASSERT_TRUE(edit_or.ok()) << edit_or.status();
  EXPECT_TRUE(edit_or->changed);
  EXPECT_TRUE(edit_or->write_applied);
  EXPECT_EQ(edit_or->new_line, "  dw menu_offset(10,5)");
  const std::string updated = ReadTextFile(cr_eof_select);
  EXPECT_EQ(updated,
            "Menu_ItemCursorPositions:\r\n"
            "  dw menu_offset(6,1)   ; $01 Bow\r\n"
            "  dw menu_offset(10,5)");

  std::error_code ec;
  std::filesystem::remove_all(base, ec);
}

}  // namespace yaze::core
