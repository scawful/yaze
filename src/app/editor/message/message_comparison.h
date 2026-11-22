#ifndef YAZE_APP_EDITOR_MESSAGE_MESSAGE_COMPARISON_H_
#define YAZE_APP_EDITOR_MESSAGE_MESSAGE_COMPARISON_H_

#include <cstdint>
#include <filesystem>
#include <map>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "app/editor/message/message_charmap.h"
#include "app/editor/message/message_data.h"

namespace yaze::editor {

inline constexpr int kMaxDialogueLineWidthPx = 170;
// Conservative pixel budget for the [L] player-name token (up to 6 glyphs).
inline constexpr int kPlayerNameBudgetPx = 37;

struct TokenParityResult {
  bool ok = true;
  bool order_mismatch = false;
  std::vector<std::string> source_tokens;
  std::vector<std::string> target_tokens;
  std::vector<std::string> missing_tokens;
  std::vector<std::string> extra_tokens;
  std::string summary;
};

struct LinePixelMeasurement {
  int line_number = 1;
  int pixels = 0;
  bool overflow = false;
};

// One loaded dialogue version or locale overlay (e.g., an English draft
// comparison file or a target locale bundle under locales/<lang>/messages.json).
struct MessageVersionLayer {
  std::string id;
  std::string label;
  std::string locale;
  std::filesystem::path bundle_path;
  std::string charmap_ref;  // Stored relative path in bundle JSON.
  std::filesystem::path charmap_path;
  MessageCharmap charmap;
  std::map<int, std::string> messages;  // Keyed by absolute display_id.
  bool editable = false;
  bool dirty = false;

  const std::string* Find(int display_id) const {
    const auto it = messages.find(display_id);
    return it != messages.end() ? &it->second : nullptr;
  }
};

struct TranslationProgressSummary {
  int total = 0;
  int translated = 0;
  int changed_vs_compare = 0;
  int token_mismatches = 0;
  int pixel_overflows = 0;

  float CompletionPercent() const {
    return total > 0 ? (100.0f * static_cast<float>(translated) /
                        static_cast<float>(total))
                     : 0.0f;
  }
};

// Extracts ordered gameplay/formatting control tokens ([L], [1], [2], [3],
// [K], [V], [CH*], [W:XX], [S:XX], [P:XX], [SPD:XX], [C:XX], [WT:XX],
// [SFX:XX], [N:XX], [IMG], [BANK]).
std::vector<std::string> ExtractControlTokens(std::string_view text);

// Checks whether `target` preserves the exact ordered control tokens of
// `source`, reporting missing, extra, or reordered tokens.
TokenParityResult CheckMessageTokenParity(std::string_view source,
                                          std::string_view target);

// Returns a copyable token skeleton from `source` (with line breaks preserved)
// to speed up authoring a translation from scratch.
std::string ExtractControlTokenSkeleton(std::string_view source);

// Measures each dialogue line in pixels using `width_table` (up to 103 slots)
// and optional `charmap` width overrides / `dictionaries` expansion.
std::vector<LinePixelMeasurement> MeasureMessageLinePixels(
    std::string_view text, std::span<const uint8_t> width_table,
    const MessageCharmap* charmap = nullptr,
    const std::vector<DictionaryEntry>* dictionaries = nullptr,
    int max_width_px = kMaxDialogueLineWidthPx);

int MaxMessageLinePixels(
    std::string_view text, std::span<const uint8_t> width_table,
    const MessageCharmap* charmap = nullptr,
    const std::vector<DictionaryEntry>* dictionaries = nullptr);

bool HasMessagePixelOverflow(
    std::string_view text, std::span<const uint8_t> width_table,
    const MessageCharmap* charmap = nullptr,
    const std::vector<DictionaryEntry>* dictionaries = nullptr,
    int max_width_px = kMaxDialogueLineWidthPx);

// Loads a standard `yaze-message-bundle` JSON file (with optional "locale" and
// "charmap" metadata) into a MessageVersionLayer keyed by display_id.
absl::StatusOr<MessageVersionLayer> LoadMessageVersionLayer(
    const std::filesystem::path& path, int expanded_base_id,
    const std::filesystem::path& project_root = {});

// Writes a MessageVersionLayer back to `layer.bundle_path` atomically in
// `yaze-message-bundle` v1 format (preserving locale/charmap metadata).
absl::Status SaveMessageVersionLayer(const MessageVersionLayer& layer,
                                     int expanded_base_id);

// Scans `<dialogue_dir>/locales/*/messages.json` and returns sorted paths.
std::vector<std::filesystem::path> DiscoverLocaleBundles(
    const std::filesystem::path& dialogue_dir);

// Compares message text ignoring editor-only literal newlines (\r, \n).
std::string StripEditorNewlines(std::string_view text);

bool MessageDiffersFromVersion(std::string_view live_text,
                               const MessageVersionLayer* layer,
                               int display_id);

// True when `target_layer` has no non-empty entry for `display_id` (for
// non-empty source messages).
bool MessageIsUntranslated(std::string_view source_text,
                           const MessageVersionLayer* target_layer,
                           int display_id);

TranslationProgressSummary ComputeTranslationProgress(
    const std::vector<std::pair<int, std::string>>& source_messages,
    const MessageVersionLayer* target_layer,
    const MessageVersionLayer* compare_layer,
    std::span<const uint8_t> width_table,
    const std::vector<DictionaryEntry>* dictionaries = nullptr,
    int max_width_px = kMaxDialogueLineWidthPx);

}  // namespace yaze::editor

#endif  // YAZE_APP_EDITOR_MESSAGE_MESSAGE_COMPARISON_H_
