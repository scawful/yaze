#include "app/editor/message/message_comparison.h"

#include <array>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "app/editor/message/message_charmap.h"
#include "app/editor/message/message_list_query.h"

namespace yaze::editor {
namespace {

TEST(MessageComparisonTest, ControlTokenParityCatchesMissingExtraAndReordered) {
  const std::string src =
      "[W:02][S:03]Hello [L]![2]Line two[3]Line "
      "three[K][V]Choice?[CH2I][SFX:2D]";
  const std::string matching =
      "[W:02][S:03]Hola [L]![2]Linea dos[3]Linea "
      "tres[K][V]Opcion?[CH2I][SFX:2D]";
  EXPECT_TRUE(CheckMessageTokenParity(src, matching).ok);

  // Missing [L] and [SFX:2D].
  const std::string missing =
      "[W:02][S:03]Hola![2]Linea dos[3]Linea tres[K][V]Opcion?[CH2I]";
  const auto missing_res = CheckMessageTokenParity(src, missing);
  EXPECT_FALSE(missing_res.ok);
  EXPECT_EQ(missing_res.missing_tokens,
            (std::vector<std::string>{"[L]", "[SFX:2D]"}));
  EXPECT_TRUE(missing_res.extra_tokens.empty());

  // Extra [K].
  const std::string extra = matching + "[K]";
  const auto extra_res = CheckMessageTokenParity(src, extra);
  EXPECT_FALSE(extra_res.ok);
  EXPECT_EQ(extra_res.extra_tokens, (std::vector<std::string>{"[K]"}));

  // Reordered [S:03] and [W:02].
  const std::string reordered =
      "[S:03][W:02]Hola [L]![2]Linea dos[3]Linea "
      "tres[K][V]Opcion?[CH2I][SFX:2D]";
  const auto reorder_res = CheckMessageTokenParity(src, reordered);
  EXPECT_FALSE(reorder_res.ok);
  EXPECT_TRUE(reorder_res.order_mismatch);

  // Token skeleton preserves order with readable newlines before line breaks.
  const std::string skeleton = ExtractControlTokenSkeleton(src);
  EXPECT_EQ(ExtractControlTokens(skeleton), ExtractControlTokens(src));
}

TEST(MessageComparisonTest, PixelWidthMeasurementDetectsOverflowWithCharmap) {
  std::array<uint8_t, kDialogueGlyphSlotCount> widths{};
  widths.fill(6);
  widths[0x59] = 4;  // space
  const MessageCharmap es = MessageCharmap::BuildSpanishCharmapPreset();

  // Short Spanish line with [L] (37 px) stays comfortably under 170 px.
  const std::string ok_text =
      "[W:02]\xC2\xA1"
      "Hola, [L]![2]\xC2\xBF"
      "C\xC3\xB3"
      "mo est\xC3\xA1"
      "s?[K]";
  const auto ok_lines = MeasureMessageLinePixels(ok_text, widths, &es);
  ASSERT_EQ(ok_lines.size(), 2u);
  // Line 1: ¡(3)+H(6)+o(6)+l(6)+a(6)+,(6)+' '(4)+[L](37)+!(6) = 80 px
  EXPECT_EQ(ok_lines[0].pixels, 80);
  EXPECT_FALSE(ok_lines[0].overflow);
  EXPECT_FALSE(HasMessagePixelOverflow(ok_text, widths, &es));

  // 30 wide glyphs (30 * 6 = 180 px > 170 px) triggers overflow on line 2.
  const std::string overflow_text =
      "Short line[2]MMMMMMMMMMMMMMMMMMMMMMMMMMMMMM[K]";
  const auto over_lines = MeasureMessageLinePixels(overflow_text, widths, &es);
  ASSERT_EQ(over_lines.size(), 2u);
  EXPECT_FALSE(over_lines[0].overflow);
  EXPECT_EQ(over_lines[1].pixels, 180);
  EXPECT_TRUE(over_lines[1].overflow);
  EXPECT_TRUE(HasMessagePixelOverflow(overflow_text, widths, &es));
}

TEST(MessageComparisonTest, LocaleBundleDiscoveryLoadSaveAndProgressSummary) {
  namespace fs = std::filesystem;
  const fs::path root =
      fs::temp_directory_path() /
      ("yaze_msg_compare_" +
       std::to_string(
           std::chrono::steady_clock::now().time_since_epoch().count()));
  const fs::path dialogue_dir = root / "Data" / "dialogue";
  const fs::path es_dir = dialogue_dir / "locales" / "es";
  fs::create_directories(es_dir);

  // Save Option A charmap next to the Spanish bundle.
  const MessageCharmap es_charmap = MessageCharmap::BuildSpanishCharmapPreset();
  ASSERT_TRUE(es_charmap.SaveToFile(es_dir / "charmap.json").ok());

  {
    std::ofstream out(es_dir / "messages.json", std::ios::binary);
    out << R"json({
      "format": "yaze-message-bundle",
      "version": 1,
      "locale": "es",
      "charmap": "Data/dialogue/locales/es/charmap.json",
      "messages": [
        {
          "id": 32,
          "bank": "vanilla",
          "global_id": "0x0020",
          "text": "[W:02]\u00A1Hola, [L]![K]"
        },
        {
          "id": 49,
          "bank": "expanded",
          "global_id": "0x01BE",
          "text": "MMMMMMMMMMMMMMMMMMMMMMMMMMMMMM[2]Sin token final"
        }
      ]
    })json";
  }
  {
    std::ofstream out(dialogue_dir / "compare_draft.json", std::ios::binary);
    out << R"json({
      "format": "yaze-message-bundle",
      "version": 1,
      "messages": [
        {"id": 32, "bank": "vanilla", "text": "[W:02]Old greeting, [L]![K]"},
        {"id": 49, "bank": "expanded", "text": "Ranch text[2]Keep[K]"}
      ]
    })json";
  }

  const auto discovered = DiscoverLocaleBundles(dialogue_dir);
  ASSERT_EQ(discovered.size(), 1u);
  EXPECT_EQ(discovered[0], es_dir / "messages.json");

  auto es_layer_or =
      LoadMessageVersionLayer(discovered[0], /*expanded_base_id=*/0x18D, root);
  ASSERT_TRUE(es_layer_or.ok()) << es_layer_or.status();
  EXPECT_EQ(es_layer_or->locale, "es");
  EXPECT_EQ(es_layer_or->charmap.size(), 16u);
  ASSERT_NE(es_layer_or->Find(0x0020), nullptr);
  ASSERT_NE(es_layer_or->Find(0x01BE), nullptr);

  auto compare_or = LoadMessageVersionLayer(dialogue_dir / "compare_draft.json",
                                            /*expanded_base_id=*/0x18D, root);
  ASSERT_TRUE(compare_or.ok()) << compare_or.status();

  std::array<uint8_t, kDialogueGlyphSlotCount> widths{};
  widths.fill(6);
  const std::vector<std::pair<int, std::string>> sources = {
      {0x0020, "[W:02]Hello, [L]![K]"},
      {0x01BE, "Ranch text[2]Keep[K]"},
      {0x0234, "Waterfall hint[K]"},  // Untranslated in es bundle.
  };

  const auto progress =
      ComputeTranslationProgress(sources, &*es_layer_or, &*compare_or, widths);
  EXPECT_EQ(progress.total, 3);
  EXPECT_EQ(progress.translated, 2);
  EXPECT_EQ(progress.changed_vs_compare, 1);  // 0x0020 differs; 0x01BE matches.
  EXPECT_EQ(progress.token_mismatches, 1);    // 0x01BE dropped [K].
  EXPECT_EQ(progress.pixel_overflows, 1);     // 0x01BE has 30*6=180px line.
  EXPECT_NEAR(progress.CompletionPercent(), 66.666f, 0.1f);

  // Edit & save target locale atomically, then verify reload.
  es_layer_or->messages[0x0234] = "Pista de la cascada[K]";
  ASSERT_TRUE(SaveMessageVersionLayer(*es_layer_or, 0x18D).ok());
  EXPECT_FALSE(fs::exists(es_layer_or->bundle_path.string() + ".tmp"));
  auto reloaded =
      LoadMessageVersionLayer(es_layer_or->bundle_path, 0x18D, root);
  ASSERT_TRUE(reloaded.ok()) << reloaded.status();
  ASSERT_NE(reloaded->Find(0x0234), nullptr);
  EXPECT_EQ(*reloaded->Find(0x0234), "Pista de la cascada[K]");

  // Verify the 4 new translation/comparison usage filters.
  EXPECT_TRUE(MessageUsageFilterMatches(MessageUsageFilter::kChangedVsCompare,
                                        false, false, false, false, false, true,
                                        false, false, false));
  EXPECT_TRUE(MessageUsageFilterMatches(MessageUsageFilter::kUntranslated,
                                        false, false, false, false, false,
                                        false, true, false, false));
  EXPECT_TRUE(MessageUsageFilterMatches(MessageUsageFilter::kTokenMismatch,
                                        false, false, false, false, false,
                                        false, false, true, false));
  EXPECT_TRUE(MessageUsageFilterMatches(MessageUsageFilter::kPixelOverflow,
                                        false, false, false, false, false,
                                        false, false, false, true));

  fs::remove_all(root);
}

}  // namespace
}  // namespace yaze::editor
