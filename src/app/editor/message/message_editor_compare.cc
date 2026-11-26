// Side-by-side multi-version comparison and multi-locale translation workspace
// for the Message Editor. Pure diff/parity/width logic lives in
// message_comparison.{h,cc}.
#include "message_editor.h"

#include <algorithm>
#include <filesystem>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "app/editor/message/message_list_query.h"
#include "app/editor/shell/feedback/toast_manager.h"
#include "app/gfx/resource/arena.h"
#include "app/gui/core/icons.h"
#include "app/gui/core/ui_config.h"
#include "app/gui/core/ui_helpers.h"
#include "app/gui/widgets/empty_state.h"
#include "app/gui/widgets/themed_widgets.h"
#include "imgui.h"
#include "imgui/misc/cpp/imgui_stdlib.h"
#include "util/file_util.h"
#include "util/i18n/tr.h"

namespace yaze::editor {

namespace {

namespace fs = std::filesystem;

constexpr int kPreviewBitmapHeight = 16 * 12;

void DrawCompactPreviewBitmap(const gfx::Bitmap& bitmap, int line_count) {
  if (!bitmap.is_active() || !bitmap.texture()) {
    ImGui::TextDisabled("%s", tr("Preview unavailable (load ROM font)"));
    return;
  }
  const int visible_lines = std::clamp(line_count, 3, 10);
  const float src_h = static_cast<float>(visible_lines * 16);
  const float tex_h = static_cast<float>(std::max(1, bitmap.height()));
  const float v1 = std::min(1.0f, src_h / tex_h);
  const float avail_w = std::max(172.0f, ImGui::GetContentRegionAvail().x);
  const float scale = std::clamp(
      avail_w / static_cast<float>(kCurrentMessageWidth), 1.0f, 2.0f);
  const ImVec2 size(static_cast<float>(kCurrentMessageWidth) * scale,
                    src_h * scale);
  ImGui::Image(reinterpret_cast<ImTextureID>(bitmap.texture()), size,
               ImVec2(0.0f, 0.0f), ImVec2(1.0f, v1));
}

}  // namespace

std::optional<fs::path> MessageEditor::DialogueDirectory() const {
  if (HasMessageSourceLayout()) {
    if (const auto bundle = ResolveCanonicalBundlePath(); bundle.ok()) {
      return bundle->parent_path();
    }
  }
  if (const auto root = ContextSourceRoot()) {
    const fs::path candidate = *root / "Data" / "dialogue";
    std::error_code error;
    if (fs::is_directory(candidate, error)) {
      return candidate;
    }
  }
  return std::nullopt;
}

void MessageEditor::EnsureLocaleBundlesDiscovered() {
  const auto dialogue_dir = DialogueDirectory();
  const std::string key = dialogue_dir ? dialogue_dir->string() : std::string();
  if (locale_discovery_attempted_ && key == locale_discovery_key_) {
    return;
  }
  locale_discovery_attempted_ = true;
  locale_discovery_key_ = key;
  if (!dialogue_dir.has_value()) {
    return;
  }
  const auto project_root = ContextSourceRoot().value_or(fs::path());
  const auto discovered = DiscoverLocaleBundles(*dialogue_dir);
  for (const auto& bundle_path : discovered) {
    const bool already_loaded =
        std::any_of(version_layers_.begin(), version_layers_.end(),
                    [&](const MessageVersionLayer& layer) {
                      return layer.bundle_path == bundle_path;
                    });
    if (already_loaded) {
      continue;
    }
    auto loaded = LoadMessageVersionLayer(
        bundle_path, expanded_message_base_id_, project_root);
    if (loaded.ok()) {
      const int idx = static_cast<int>(version_layers_.size());
      version_layers_.push_back(*std::move(loaded));
      if (target_locale_index_ < 0 && !version_layers_[idx].locale.empty()) {
        target_locale_index_ = idx;
      }
    }
  }
}

absl::Status MessageEditor::LoadVersionLayerFromFile(const fs::path& path,
                                                     bool select_as_target) {
  const auto project_root = ContextSourceRoot().value_or(fs::path());
  auto loaded =
      LoadMessageVersionLayer(path, expanded_message_base_id_, project_root);
  if (!loaded.ok()) {
    return loaded.status();
  }
  int index = -1;
  for (size_t i = 0; i < version_layers_.size(); ++i) {
    if (version_layers_[i].bundle_path == path) {
      version_layers_[i] = *std::move(loaded);
      index = static_cast<int>(i);
      break;
    }
  }
  if (index < 0) {
    index = static_cast<int>(version_layers_.size());
    version_layers_.push_back(*std::move(loaded));
  }
  if (select_as_target) {
    target_locale_index_ = index;
    if (!version_layers_[index].charmap.empty()) {
      SetActiveCharmap(version_layers_[index].charmap);
    }
  } else {
    compare_layer_index_ = index;
  }
  compare_target_buffer_layer_ = -2;
  compare_source_preview_key_.clear();
  compare_target_preview_key_.clear();
  return absl::OkStatus();
}

const MessageVersionLayer* MessageEditor::ActiveCompareLayer() const {
  if (compare_layer_index_ < 0 ||
      compare_layer_index_ >= static_cast<int>(version_layers_.size())) {
    return nullptr;
  }
  return &version_layers_[compare_layer_index_];
}

const MessageVersionLayer* MessageEditor::ActiveTargetLocaleLayer() const {
  if (target_locale_index_ < 0 ||
      target_locale_index_ >= static_cast<int>(version_layers_.size())) {
    return nullptr;
  }
  return &version_layers_[target_locale_index_];
}

MessageVersionLayer* MessageEditor::ActiveTargetLocaleLayer() {
  if (target_locale_index_ < 0 ||
      target_locale_index_ >= static_cast<int>(version_layers_.size())) {
    return nullptr;
  }
  return &version_layers_[target_locale_index_];
}

void MessageEditor::RenderPreviewSurface(MessagePreview& preview,
                                         gfx::Bitmap& bitmap,
                                         std::string_view text,
                                         const MessageCharmap* charmap) {
  EnsureFontTexturesReady();
  preview.width_array = message_preview_.width_array;
  preview.font_gfx16_data_ = message_preview_.font_gfx16_data_;
  preview.font_gfx16_data_2_ = message_preview_.font_gfx16_data_2_;
  preview.all_dictionaries_ = message_preview_.all_dictionaries_;
  preview.active_charmap = charmap;

  auto parsed = ParseMessageToDataWithDiagnostics(text, charmap);
  MessageData scratch;
  scratch.Data = std::move(parsed.bytes);
  preview.DrawMessagePreview(scratch);

  const size_t slice_bytes =
      static_cast<size_t>(kCurrentMessageWidth) * kPreviewBitmapHeight;
  std::vector<uint8_t> pixels(slice_bytes, 0);
  const size_t copy_bytes =
      std::min(slice_bytes, preview.current_preview_data_.size());
  std::copy_n(preview.current_preview_data_.begin(), copy_bytes,
              pixels.begin());

  const bool had_texture = bitmap.texture() != nullptr;
  bitmap.Create(kCurrentMessageWidth, kPreviewBitmapHeight,
                kFontGfxMessageDepth, pixels);
  if (!font_preview_colors_.empty()) {
    bitmap.SetPalette(font_preview_colors_);
  }
  gfx::Arena::Get().QueueTextureCommand(
      had_texture ? gfx::Arena::TextureCommandType::UPDATE
                  : gfx::Arena::TextureCommandType::CREATE,
      &bitmap);
}

bool MessageEditor::JumpToNextMessageMatching(
    std::function<bool(int display_id, std::string_view source_text)> pred) {
  const auto rows = CollectMessageRows(false);
  if (rows.empty()) {
    return false;
  }
  const int current_id = CurrentDisplayId();
  int start = 0;
  for (int i = 0; i < static_cast<int>(rows.size()); ++i) {
    if (rows[i].display_id == current_id) {
      start = i;
      break;
    }
  }
  const int count = static_cast<int>(rows.size());
  for (int step = 1; step <= count; ++step) {
    const int idx = (start + step) % count;
    const int id = rows[idx].display_id;
    if (pred(id, ContentsForDisplayId(id))) {
      FinalizePendingUndo();
      return OpenMessageById(id);
    }
  }
  return false;
}

void MessageEditor::DrawComparisonPanel() {
  EnsureReviewContextLoaded();
  EnsureLocaleBundlesDiscovered();
  if (list_of_texts_.empty() && expanded_messages_.empty()) {
    gui::DrawEmptyState(gui::EmptyNoRom(/*compact=*/true));
    return;
  }

  // Version layer toolbar: Compare A + Target Locale + Load/Save actions.
  const std::string compare_preview = ActiveCompareLayer()
                                          ? ActiveCompareLayer()->label
                                          : std::string(tr("None"));
  ImGui::SetNextItemWidth(gui::ScaledPx(180.0f));
  if (ImGui::BeginCombo(tr("Compare A"), compare_preview.c_str())) {
    if (ImGui::Selectable(tr("None"), compare_layer_index_ < 0)) {
      compare_layer_index_ = -1;
    }
    for (int i = 0; i < static_cast<int>(version_layers_.size()); ++i) {
      if (ImGui::Selectable(version_layers_[i].label.c_str(),
                            compare_layer_index_ == i)) {
        compare_layer_index_ = i;
      }
    }
    ImGui::EndCombo();
  }
  ImGui::SameLine();
  if (ImGui::SmallButton(ICON_MD_UPLOAD " Load Compare...")) {
    const std::string path = util::FileDialogWrapper::ShowOpenFileDialog();
    if (!path.empty()) {
      const auto st =
          LoadVersionLayerFromFile(fs::path(path), /*select_as_target=*/false);
      compare_status_error_ = !st.ok();
      compare_status_ = st.ok() ? absl::StrFormat("Loaded compare: %s", path)
                                : std::string(st.message());
    }
  }

  ImGui::SameLine();
  const std::string target_preview =
      ActiveTargetLocaleLayer() ? ActiveTargetLocaleLayer()->label
                                : std::string(tr("Live Editor (English)"));
  ImGui::SetNextItemWidth(gui::ScaledPx(190.0f));
  if (ImGui::BeginCombo(tr("Target Locale"), target_preview.c_str())) {
    if (ImGui::Selectable(tr("Live Editor (English)"),
                          target_locale_index_ < 0)) {
      target_locale_index_ = -1;
      compare_target_buffer_layer_ = -2;
    }
    for (int i = 0; i < static_cast<int>(version_layers_.size()); ++i) {
      if (ImGui::Selectable(version_layers_[i].label.c_str(),
                            target_locale_index_ == i)) {
        target_locale_index_ = i;
        compare_target_buffer_layer_ = -2;
        if (!version_layers_[i].charmap.empty()) {
          SetActiveCharmap(version_layers_[i].charmap);
        }
      }
    }
    ImGui::EndCombo();
  }
  ImGui::SameLine();
  if (ImGui::SmallButton(ICON_MD_TRANSLATE " Load Locale...")) {
    const std::string path = util::FileDialogWrapper::ShowOpenFileDialog();
    if (!path.empty()) {
      const auto st =
          LoadVersionLayerFromFile(fs::path(path), /*select_as_target=*/true);
      compare_status_error_ = !st.ok();
      compare_status_ = st.ok() ? absl::StrFormat("Loaded locale: %s", path)
                                : std::string(st.message());
    }
  }

  MessageVersionLayer* target_layer = ActiveTargetLocaleLayer();
  const MessageVersionLayer* compare_layer = ActiveCompareLayer();
  if (target_layer != nullptr) {
    ImGui::SameLine();
    if (ImGui::SmallButton(ICON_MD_SAVE " Save locale bundle")) {
      const auto st =
          SaveMessageVersionLayer(*target_layer, expanded_message_base_id_);
      compare_status_error_ = !st.ok();
      if (st.ok()) {
        target_layer->dirty = false;
        compare_status_ = absl::StrFormat(
            "Saved %zu messages to %s", target_layer->messages.size(),
            target_layer->bundle_path.filename().string());
      } else {
        compare_status_ = std::string(st.message());
      }
      if (dependencies_.toast_manager) {
        dependencies_.toast_manager->Show(
            compare_status_, st.ok() ? ToastType::kSuccess : ToastType::kError);
      }
    }
  }

  // Translation progress summary & quick navigation buttons.
  const auto all_rows = CollectMessageRows(false);
  std::vector<std::pair<int, std::string>> source_pairs;
  source_pairs.reserve(all_rows.size());
  for (const auto& r : all_rows) {
    source_pairs.emplace_back(r.display_id,
                              std::string(ContentsForDisplayId(r.display_id)));
  }
  const auto progress = ComputeTranslationProgress(
      source_pairs, target_layer, compare_layer, message_preview_.width_array,
      &message_preview_.all_dictionaries_);

  if (target_layer != nullptr) {
    const std::string progress_text = absl::StrFormat(
        "Translated %d/%d (%.1f%%)  |  %d token mismatches  |  %d overflows%s",
        progress.translated, progress.total, progress.CompletionPercent(),
        progress.token_mismatches, progress.pixel_overflows,
        target_layer->dirty ? "  [Unsaved]" : "");
    ImGui::ProgressBar(progress.CompletionPercent() / 100.0f, ImVec2(-1.0f, 0),
                       progress_text.c_str());
  } else if (compare_layer != nullptr) {
    ImGui::TextDisabled("Compare A: %d messages differ from live",
                        progress.changed_vs_compare);
  }

  // Quick navigation buttons.
  {
    gui::DisabledScope disabled(compare_layer == nullptr);
    if (ImGui::SmallButton(tr("Next changed"))) {
      if (!JumpToNextMessageMatching([&](int id, std::string_view src) {
            return MessageDiffersFromVersion(src, compare_layer, id);
          })) {
        compare_status_ = "No messages differ from Compare A";
        compare_status_error_ = false;
      }
    }
  }
  ImGui::SameLine();
  {
    gui::DisabledScope disabled(target_layer == nullptr);
    if (ImGui::SmallButton(tr("Next untranslated"))) {
      if (!JumpToNextMessageMatching([&](int id, std::string_view src) {
            return MessageIsUntranslated(src, target_layer, id);
          })) {
        compare_status_ = "All messages have translations in this locale";
        compare_status_error_ = false;
      }
    }
  }
  ImGui::SameLine();
  if (ImGui::SmallButton(tr("Next token mismatch"))) {
    if (!JumpToNextMessageMatching([&](int id, std::string_view src) {
          if (target_layer != nullptr) {
            if (const auto* t = target_layer->Find(id)) {
              return !CheckMessageTokenParity(src, *t).ok;
            }
          } else if (compare_layer != nullptr) {
            if (const auto* c = compare_layer->Find(id)) {
              return !CheckMessageTokenParity(*c, src).ok;
            }
          }
          return false;
        })) {
      compare_status_ = "No control-token mismatches found";
      compare_status_error_ = false;
    }
  }
  ImGui::SameLine();
  if (ImGui::SmallButton(tr("Next overflow"))) {
    const MessageCharmap* target_charmap =
        (target_layer != nullptr && !target_layer->charmap.empty())
            ? &target_layer->charmap
            : (active_charmap_.empty() ? nullptr : &active_charmap_);
    if (!JumpToNextMessageMatching([&](int id, std::string_view src) {
          std::string_view measured = src;
          if (target_layer != nullptr) {
            if (const auto* t = target_layer->Find(id)) {
              measured = *t;
            }
          }
          return HasMessagePixelOverflow(measured, message_preview_.width_array,
                                         target_charmap,
                                         &message_preview_.all_dictionaries_);
        })) {
      compare_status_ = "No pixel-width overflows (> 170 px) found";
      compare_status_error_ = false;
    }
  }

  if (!compare_status_.empty()) {
    ImGui::TextColored(compare_status_error_ ? gui::GetErrorColor()
                                             : gui::GetTextSecondaryVec4(),
                       "%s", compare_status_.c_str());
  }
  ImGui::Separator();

  const int display_id = CurrentDisplayId();
  std::string source_text(ContentsForDisplayId(display_id));
  const MessageCharmap* target_charmap =
      (target_layer != nullptr && !target_layer->charmap.empty())
          ? &target_layer->charmap
          : (active_charmap_.empty() ? nullptr : &active_charmap_);

  if (target_layer != nullptr &&
      (compare_target_buffer_id_ != display_id ||
       compare_target_buffer_layer_ != target_locale_index_)) {
    if (const auto* existing = target_layer->Find(display_id)) {
      compare_target_buffer_ = *existing;
    } else {
      compare_target_buffer_.clear();
    }
    compare_target_buffer_id_ = display_id;
    compare_target_buffer_layer_ = target_locale_index_;
  }

  std::string& editable_target =
      target_layer != nullptr ? compare_target_buffer_ : message_text_box_.text;

  // Side-by-side split view.
  if (ImGui::BeginTable(
          "##MessageCompareSplit", 2,
          ImGuiTableFlags_Resizable | ImGuiTableFlags_BordersInnerV)) {
    ImGui::TableSetupColumn(
        absl::StrFormat("Reference ($%04X)", display_id & 0xFFFF).c_str(),
        ImGuiTableColumnFlags_WidthStretch, 0.5f);
    ImGui::TableSetupColumn(target_layer != nullptr
                                ? target_layer->label.c_str()
                                : tr("Target (Live Editor)"),
                            ImGuiTableColumnFlags_WidthStretch, 0.5f);
    ImGui::TableHeadersRow();
    ImGui::TableNextRow();

    // Left column: English (Live) + optional Compare A + source pixel preview.
    ImGui::TableNextColumn();
    ImGui::TextDisabled("%s", tr("English (Live)"));
    ImGui::InputTextMultiline("##compare_source_text", &source_text,
                              ImVec2(-1.0f, ImGui::GetTextLineHeight() * 6.0f),
                              ImGuiInputTextFlags_ReadOnly);

    if (compare_layer != nullptr) {
      std::string compare_text;
      if (const auto* found = compare_layer->Find(display_id)) {
        compare_text = *found;
      }
      const bool differs =
          MessageDiffersFromVersion(source_text, compare_layer, display_id);
      ImGui::TextColored(
          differs ? gui::GetWarningColor() : gui::GetTextSecondaryVec4(),
          "%s%s", compare_layer->label.c_str(),
          differs ? " [Changed]" : " [Identical]");
      ImGui::InputTextMultiline(
          "##compare_a_text", &compare_text,
          ImVec2(-1.0f, ImGui::GetTextLineHeight() * 4.0f),
          ImGuiInputTextFlags_ReadOnly);
    }

    const std::string src_key = absl::StrCat(display_id, "|", source_text);
    if (src_key != compare_source_preview_key_) {
      RenderPreviewSurface(compare_source_preview_, compare_source_bitmap_,
                           source_text, nullptr);
      compare_source_preview_key_ = src_key;
    }
    ImGui::TextDisabled("%s", tr("Reference preview"));
    DrawCompactPreviewBitmap(compare_source_bitmap_,
                             compare_source_preview_.text_line + 1);

    // Right column: Editable target + quick actions + parity/overflow + preview.
    ImGui::TableNextColumn();
    if (ImGui::SmallButton(ICON_MD_CONTENT_COPY " Copy source")) {
      editable_target = source_text;
      if (target_layer != nullptr) {
        target_layer->messages[display_id] = editable_target;
        target_layer->dirty = true;
      } else {
        UpdateCurrentMessageFromText(editable_target);
      }
      compare_target_preview_key_.clear();
    }
    ImGui::SameLine();
    if (ImGui::SmallButton(ICON_MD_CODE " Copy tokens")) {
      editable_target = ExtractControlTokenSkeleton(source_text);
      if (target_layer != nullptr) {
        target_layer->messages[display_id] = editable_target;
        target_layer->dirty = true;
      } else {
        UpdateCurrentMessageFromText(editable_target);
      }
      compare_target_preview_key_.clear();
    }
    ImGui::SameLine();
    const std::string normalized = NormalizeAlttpPunctuation(editable_target);
    {
      gui::DisabledScope disabled(normalized == editable_target);
      if (ImGui::SmallButton(ICON_MD_AUTO_FIX_HIGH " Normalize")) {
        editable_target = normalized;
        if (target_layer != nullptr) {
          target_layer->messages[display_id] = editable_target;
          target_layer->dirty = true;
        } else {
          UpdateCurrentMessageFromText(editable_target);
        }
        compare_target_preview_key_.clear();
      }
    }

    if (ImGui::InputTextMultiline(
            "##compare_target_text", &editable_target,
            ImVec2(-1.0f, ImGui::GetTextLineHeight() * 6.0f))) {
      if (target_layer != nullptr) {
        if (editable_target.empty()) {
          target_layer->messages.erase(display_id);
        } else {
          target_layer->messages[display_id] = editable_target;
        }
        target_layer->dirty = true;
      } else {
        UpdateCurrentMessageFromText(editable_target);
      }
      compare_target_preview_key_.clear();
    }

    // Control-token parity & pixel-width overflow live checks.
    const std::string_view parity_ref =
        (target_layer != nullptr)
            ? std::string_view(source_text)
            : (compare_layer != nullptr && compare_layer->Find(display_id)
                   ? std::string_view(*compare_layer->Find(display_id))
                   : std::string_view(source_text));
    const TokenParityResult parity =
        CheckMessageTokenParity(parity_ref, editable_target);
    if (parity.ok) {
      gui::StatusBadge(tr("Tokens OK"), gui::ButtonType::Success);
    } else {
      gui::StatusBadge(tr("Token Mismatch"), gui::ButtonType::Error);
      ImGui::SameLine();
      ImGui::TextColored(gui::GetErrorColor(), "%s", parity.summary.c_str());
    }

    const auto measurements = MeasureMessageLinePixels(
        editable_target, message_preview_.width_array, target_charmap,
        &message_preview_.all_dictionaries_);
    int max_px = 0;
    std::vector<std::string> overflow_lines;
    for (const auto& m : measurements) {
      max_px = std::max(max_px, m.pixels);
      if (m.overflow) {
        overflow_lines.push_back(
            absl::StrFormat("L%d:%dpx", m.line_number, m.pixels));
      }
    }
    ImGui::SameLine();
    if (overflow_lines.empty()) {
      const std::string px_badge =
          absl::StrFormat("Max %d/%d px", max_px, kMaxDialogueLineWidthPx);
      gui::StatusBadge(px_badge.c_str(), gui::ButtonType::Success);
    } else {
      const std::string px_badge =
          absl::StrFormat("Overflow (%s)", absl::StrJoin(overflow_lines, ", "));
      gui::StatusBadge(px_badge.c_str(), gui::ButtonType::Error);
    }

    const std::string dst_key = absl::StrCat(
        display_id, "|", target_locale_index_, "|",
        target_charmap ? target_charmap->size() : 0, "|", editable_target);
    if (dst_key != compare_target_preview_key_) {
      RenderPreviewSurface(compare_target_preview_, compare_target_bitmap_,
                           editable_target, target_charmap);
      compare_target_preview_key_ = dst_key;
    }
    ImGui::TextDisabled("%s", tr("Target preview"));
    DrawCompactPreviewBitmap(compare_target_bitmap_,
                             compare_target_preview_.text_line + 1);

    ImGui::EndTable();
  }
}

}  // namespace yaze::editor
