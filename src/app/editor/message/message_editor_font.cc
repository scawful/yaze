#include "message_editor.h"

#include <algorithm>
#include <array>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "app/editor/shell/feedback/toast_manager.h"
#include "app/gfx/resource/arena.h"
#include "app/gfx/types/snes_tile.h"
#include "app/gui/canvas/canvas.h"
#include "app/gui/core/color.h"
#include "app/gui/core/icons.h"
#include "app/gui/core/theme_manager.h"
#include "app/gui/core/ui_config.h"
#include "app/gui/core/ui_helpers.h"
#include "imgui.h"
#include "imgui/misc/cpp/imgui_stdlib.h"
#include "util/file_util.h"
#include "util/i18n/tr.h"
#include "util/log.h"
#include "zelda3/game_data.h"

namespace yaze::editor {

namespace {

constexpr std::array<const char*, 6> kAccentNames = {
    "acute", "tilde", "diaeresis", "invert", "grave", "circumflex"};

std::string DescribeSlotMapping(uint8_t slot, const MessageCharmap& charmap) {
  if (auto mapped = charmap.DecodeByte(slot)) {
    return absl::StrFormat("Charmap: %s", *mapped);
  }
  if (auto special = FindMatchingSpecial(slot)) {
    return absl::StrFormat("Special: %s", special->GenericToken);
  }
  if (CharEncoder.contains(slot)) {
    const char c = static_cast<char>(CharEncoder.at(slot));
    if (c == ' ') {
      return "ASCII: (space)";
    }
    return absl::StrFormat("ASCII: '%c'", c);
  }
  return "Unmapped";
}

}  // namespace

void MessageEditor::ResolveFontPalette() {
  if (game_data() && !game_data()->palette_groups.hud.empty()) {
    font_preview_colors_ = game_data()->palette_groups.hud.palette(0);
  }

  if (font_preview_colors_.size() < (kDialogueFontPalette + 1) * 4) {
    font_preview_colors_ = BuildFallbackFontPalette();
  }
}

gfx::SnesPalette MessageEditor::BuildFallbackFontPalette() const {
  std::vector<gfx::SnesColor> colors;
  colors.reserve(32);
  for (int i = 0; i < 32; ++i) {
    const float value = static_cast<float>(i % 16) / 15.0f;
    colors.emplace_back(
        gui::ConvertColorToImVec4(gui::Color{value, value, value, 1.0f}));
  }

  colors[25] = gfx::SnesColor(
      gui::ConvertColorToImVec4(gui::Color{0.0f, 0.0f, 0.44f, 1.0f}));
  colors[26] = gfx::SnesColor(
      gui::ConvertColorToImVec4(gui::Color{0.97f, 0.97f, 0.97f, 1.0f}));
  colors[27] = gfx::SnesColor(
      gui::ConvertColorToImVec4(gui::Color{0.75f, 0.0f, 0.0f, 1.0f}));

  if (!colors.empty()) {
    colors[0].set_transparent(true);
  }

  return gfx::SnesPalette(colors);
}

void MessageEditor::LoadFontGraphics() {
  ResolveFontPalette();
  if (!rom() || !rom()->is_loaded()) {
    LOG_WARN("MessageEditor", "ROM not loaded - skipping font graphics load");
    return;
  }

  std::fill(raw_font_gfx_data_.begin(), raw_font_gfx_data_.end(), 0);

  const size_t rom_size = rom()->size();
  if (rom_size > static_cast<size_t>(kGfxFont)) {
    const size_t available = std::min(raw_font_gfx_data_.size(),
                                      rom_size - static_cast<size_t>(kGfxFont));
    std::copy_n(rom()->data() + kGfxFont, available,
                raw_font_gfx_data_.begin());
    if (available < raw_font_gfx_data_.size()) {
      LOG_WARN("MessageEditor",
               "Font graphics truncated (ROM size %zu, read %zu bytes)",
               rom_size, available);
    }
  } else {
    LOG_WARN("MessageEditor",
             "ROM size %zu too small for font graphics offset 0x%X", rom_size,
             kGfxFont);
  }

  message_preview_.font_gfx16_data_ =
      gfx::SnesTo8bppSheet(raw_font_gfx_data_, /*bpp=*/2, /*num_sheets=*/2);

  auto load_font = zelda3::LoadFontGraphics(*rom());
  if (load_font.ok()) {
    message_preview_.font_gfx16_data_2_ = load_font.value().vector();
  } else {
    const std::string error_message(load_font.status().message());
    LOG_WARN("MessageEditor", "LoadFontGraphics failed: %s",
             error_message.c_str());
  }

  const auto& font_data = !message_preview_.font_gfx16_data_.empty()
                              ? message_preview_.font_gfx16_data_
                              : message_preview_.font_gfx16_data_2_;
  RefreshFontAtlasBitmap(font_data);
  font_graphics_loaded_ = true;
}

void MessageEditor::RefreshFontSurfaceFromRaw() {
  message_preview_.font_gfx16_data_ =
      gfx::SnesTo8bppSheet(raw_font_gfx_data_, /*bpp=*/2, /*num_sheets=*/2);
  RefreshFontAtlasBitmap(message_preview_.font_gfx16_data_);
  compare_source_preview_key_.clear();
  compare_target_preview_key_.clear();
  if (!current_message_.Data.empty()) {
    DrawMessagePreview();
  }
}

void MessageEditor::MarkFontGlyphDirty(uint8_t slot) {
  if (!IsValidDialogueGlyphSlot(slot)) {
    return;
  }
  dirty_font_glyph_slots_.insert(slot);
  MarkDomainDirty(SaveDomain::kFontGraphics);
}

void MessageEditor::SetActiveCharmap(MessageCharmap charmap) {
  active_charmap_ = std::move(charmap);
  message_preview_.active_charmap =
      active_charmap_.empty() ? nullptr : &active_charmap_;
  for (const auto& entry : active_charmap_.entries()) {
    if (entry.width > 0 && IsValidDialogueGlyphSlot(entry.byte)) {
      message_preview_.width_array[entry.byte] =
          static_cast<uint8_t>(std::clamp(entry.width, 1, 8));
    }
  }
  font_char_input_slot_ = -1;
  compare_target_preview_key_.clear();
  if (!current_message_.Data.empty()) {
    DrawMessagePreview();
  }
}

void MessageEditor::ApplySpanishPresetAndSynthesize() {
  if (!font_graphics_loaded_ && rom() && rom()->is_loaded()) {
    LoadFontGraphics();
  }
  MessageCharmap preset = MessageCharmap::BuildSpanishCharmapPreset();
  std::set<uint8_t> synthesized;
  const int count = ApplyCharmapGlyphSynthesis(
      raw_font_gfx_data_, message_preview_.width_array, preset, &synthesized);
  SetActiveCharmap(std::move(preset));
  for (uint8_t slot : synthesized) {
    MarkFontGlyphDirty(slot);
  }
  MarkDomainDirty(SaveDomain::kFontWidths);
  RefreshFontSurfaceFromRaw();
  font_studio_status_ = absl::StrFormat(
      "Applied Spanish (es) preset and synthesized %d glyphs (slots 0x52-0x66)",
      count);
  font_studio_status_error_ = false;
  if (dependencies_.toast_manager) {
    dependencies_.toast_manager->Show(font_studio_status_, ToastType::kSuccess);
  }
}

void MessageEditor::RefreshFontAtlasBitmap(
    const std::vector<uint8_t>& font_data) {
  if (font_data.empty()) {
    LOG_WARN("MessageEditor", "Font graphics data missing - atlas stays empty");
    return;
  }

  const int atlas_width = kFontGfxMessageSize;
  const size_t row_count = (font_data.size() + atlas_width - 1) / atlas_width;
  const int atlas_height = static_cast<int>(std::max<size_t>(1, row_count));

  const size_t expected_size = static_cast<size_t>(atlas_width) * atlas_height;
  std::vector<uint8_t> padded(font_data.begin(), font_data.end());
  if (padded.size() < expected_size) {
    padded.resize(expected_size, 0);
  } else if (padded.size() > expected_size) {
    padded.resize(expected_size);
  }

  const bool had_texture = font_gfx_bitmap_.texture() != nullptr;
  font_gfx_bitmap_.Create(atlas_width, atlas_height, kFontGfxMessageDepth,
                          padded);
  if (!font_preview_colors_.empty()) {
    font_gfx_bitmap_.SetPalette(font_preview_colors_);
  }
  gfx::Arena::Get().QueueTextureCommand(
      had_texture ? gfx::Arena::TextureCommandType::UPDATE
                  : gfx::Arena::TextureCommandType::CREATE,
      &font_gfx_bitmap_);
}

void MessageEditor::ApplyFontPalette() {
  ResolveFontPalette();

  if (font_preview_colors_.empty()) {
    return;
  }

  auto queue_refresh = [](gfx::Bitmap& bitmap) {
    if (!bitmap.is_active()) {
      return;
    }
    const auto command = bitmap.texture()
                             ? gfx::Arena::TextureCommandType::UPDATE
                             : gfx::Arena::TextureCommandType::CREATE;
    gfx::Arena::Get().QueueTextureCommand(command, &bitmap);
  };

  font_gfx_bitmap_.SetPalette(font_preview_colors_);
  queue_refresh(font_gfx_bitmap_);

  if (current_font_gfx16_bitmap_.is_active()) {
    current_font_gfx16_bitmap_.SetPalette(font_preview_colors_);
    queue_refresh(current_font_gfx16_bitmap_);
  }
}

void MessageEditor::EnsureFontTexturesReady() {
  if (!font_graphics_loaded_) {
    LoadFontGraphics();
  }
  if (font_gfx_bitmap_.is_active() && !font_gfx_bitmap_.texture()) {
    gfx::Arena::Get().QueueTextureCommand(
        gfx::Arena::TextureCommandType::CREATE, &font_gfx_bitmap_);
  }
  if (!current_font_gfx16_bitmap_.is_active() &&
      !current_message_.Data.empty()) {
    DrawMessagePreview();
  }
  if (current_font_gfx16_bitmap_.is_active() &&
      !current_font_gfx16_bitmap_.texture()) {
    gfx::Arena::Get().QueueTextureCommand(
        gfx::Arena::TextureCommandType::CREATE, &current_font_gfx16_bitmap_);
  }
}

void MessageEditor::DrawFontAtlas() {
  gui::SectionHeader(ICON_MD_FONT_DOWNLOAD, tr("Font & Charmap Studio"),
                     gui::GetInfoColor());
  EnsureFontTexturesReady();

  // Top preset and I/O toolbar.
  if (ImGui::Button(ICON_MD_TRANSLATE
                    " Apply Spanish (es) Preset & Synthesize Glyphs")) {
    ApplySpanishPresetAndSynthesize();
  }
  if (ImGui::IsItemHovered()) {
    ImGui::SetTooltip(
        "%s", tr("Maps 16 Spanish accented/inverted characters into unused "
                 "dialogue slots (0x52-0x66) and synthesizes 8x16 2bpp glyphs "
                 "from the ROM's base font."));
  }
  ImGui::SameLine();
  if (ImGui::Button(ICON_MD_UPLOAD " Import charmap.json")) {
    const std::string path = util::FileDialogWrapper::ShowOpenFileDialog();
    if (!path.empty()) {
      auto loaded = MessageCharmap::LoadFromFile(std::filesystem::path(path));
      if (loaded.ok()) {
        SetActiveCharmap(*std::move(loaded));
        font_studio_status_ =
            absl::StrFormat("Loaded charmap '%s' (%zu entries)",
                            active_charmap_.name, active_charmap_.size());
        font_studio_status_error_ = false;
      } else {
        font_studio_status_ = std::string(loaded.status().message());
        font_studio_status_error_ = true;
      }
    }
  }
  ImGui::SameLine();
  if (ImGui::Button(ICON_MD_DOWNLOAD " Export charmap.json")) {
    const std::string path = util::FileDialogWrapper::ShowSaveFileDialog();
    if (!path.empty()) {
      const auto status =
          active_charmap_.SaveToFile(std::filesystem::path(path));
      font_studio_status_error_ = !status.ok();
      font_studio_status_ = status.ok()
                                ? absl::StrFormat("Saved charmap to %s", path)
                                : std::string(status.message());
    }
  }
  if (!active_charmap_.empty()) {
    ImGui::SameLine();
    if (ImGui::SmallButton(tr("Clear charmap"))) {
      SetActiveCharmap({});
      font_studio_status_ = "Cleared active charmap (vanilla ASCII mode)";
      font_studio_status_error_ = false;
    }
  }

  // Binary font & width import/export row.
  if (ImGui::SmallButton(ICON_MD_UPLOAD " Import font_2bpp.bin")) {
    const std::string path = util::FileDialogWrapper::ShowOpenFileDialog();
    if (!path.empty()) {
      std::ifstream in(std::filesystem::path(path), std::ios::binary);
      if (in.is_open()) {
        std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(in)),
                                   std::istreambuf_iterator<char>());
        if (bytes.size() >= 0x0D70) {
          // Copy ONLY dialogue glyph slots 0x00..0x66 (never HUD or Bank $0E
          // code >= 0x71000).
          for (int slot = 0; slot < kDialogueGlyphSlotCount; ++slot) {
            const auto [top_off, bot_off] =
                DialogueGlyphTileOffsets(static_cast<uint8_t>(slot));
            std::copy_n(bytes.begin() + top_off, 16,
                        raw_font_gfx_data_.begin() + top_off);
            std::copy_n(bytes.begin() + bot_off, 16,
                        raw_font_gfx_data_.begin() + bot_off);
            MarkFontGlyphDirty(static_cast<uint8_t>(slot));
          }
          RefreshFontSurfaceFromRaw();
          font_studio_status_ =
              "Imported dialogue glyphs (0x00..0x66) from font_2bpp.bin";
          font_studio_status_error_ = false;
        } else {
          font_studio_status_ = "font_2bpp.bin is too small (< 0x0D70 bytes)";
          font_studio_status_error_ = true;
        }
      }
    }
  }
  ImGui::SameLine();
  if (ImGui::SmallButton(ICON_MD_DOWNLOAD " Export font_2bpp.bin")) {
    const std::string path = util::FileDialogWrapper::ShowSaveFileDialog();
    if (!path.empty()) {
      std::ofstream out(std::filesystem::path(path),
                        std::ios::binary | std::ios::trunc);
      if (out.is_open()) {
        out.write(reinterpret_cast<const char*>(raw_font_gfx_data_.data()),
                  static_cast<std::streamsize>(raw_font_gfx_data_.size()));
        font_studio_status_ = absl::StrFormat("Exported %zu bytes to %s",
                                              raw_font_gfx_data_.size(), path);
        font_studio_status_error_ = !out.good();
      }
    }
  }
  ImGui::SameLine();
  if (ImGui::SmallButton(ICON_MD_UPLOAD " Import font_widths.bin")) {
    const std::string path = util::FileDialogWrapper::ShowOpenFileDialog();
    if (!path.empty()) {
      std::ifstream in(std::filesystem::path(path), std::ios::binary);
      if (in.is_open()) {
        std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(in)),
                                   std::istreambuf_iterator<char>());
        const size_t count =
            std::min(bytes.size(), message_preview_.width_array.size());
        for (size_t i = 0; i < count; ++i) {
          message_preview_.width_array[i] = bytes[i];
        }
        MarkDomainDirty(SaveDomain::kFontWidths);
        DrawMessagePreview();
        font_studio_status_ = absl::StrFormat(
            "Imported %zu glyph widths (ROM saves clamp to %d bytes)", count,
            kStockRomWidthTableSize);
        font_studio_status_error_ = false;
      }
    }
  }
  ImGui::SameLine();
  if (ImGui::SmallButton(ICON_MD_DOWNLOAD " Export font_widths.bin")) {
    const std::string path = util::FileDialogWrapper::ShowSaveFileDialog();
    if (!path.empty()) {
      std::ofstream out(std::filesystem::path(path),
                        std::ios::binary | std::ios::trunc);
      if (out.is_open()) {
        out.write(
            reinterpret_cast<const char*>(message_preview_.width_array.data()),
            static_cast<std::streamsize>(message_preview_.width_array.size()));
        font_studio_status_ =
            absl::StrFormat("Exported %zu widths (0x00..0x66) to %s",
                            message_preview_.width_array.size(), path);
        font_studio_status_error_ = !out.good();
      }
    }
  }

  if (!font_studio_status_.empty()) {
    ImGui::TextColored(font_studio_status_error_ ? gui::GetErrorColor()
                                                 : gui::GetSuccessColor(),
                       "%s", font_studio_status_.c_str());
  }
  ImGui::Separator();

  // Split layout: Atlas selector on the left, 8x16 pixel editor on the right.
  selected_font_glyph_ =
      std::clamp(selected_font_glyph_, 0, kDialogueGlyphSlotCount - 1);
  const uint8_t slot = static_cast<uint8_t>(selected_font_glyph_);

  if (ImGui::BeginTable(
          "##FontStudioSplit", 2,
          ImGuiTableFlags_Resizable | ImGuiTableFlags_BordersInnerV)) {
    ImGui::TableSetupColumn("Atlas", ImGuiTableColumnFlags_WidthFixed,
                            gui::ScaledPx(276.0f));
    ImGui::TableSetupColumn("GlyphEditor", ImGuiTableColumnFlags_WidthStretch);
    ImGui::TableNextRow();
    ImGui::TableNextColumn();

    font_gfx_canvas_.GetConfig().role = gui::CanvasRole::kSelectionSource;
    gui::BeginCanvas(font_gfx_canvas_, ImVec2(256, 256));
    font_gfx_canvas_.DrawBitmap(font_gfx_bitmap_, 0, 0, 2.0f);
    const ImVec2 canvas_origin = font_gfx_canvas_.zero_point();
    if (ImGui::IsItemHovered() &&
        ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
      const ImVec2 rel(ImGui::GetIO().MousePos.x - canvas_origin.x,
                       ImGui::GetIO().MousePos.y - canvas_origin.y);
      const int col = static_cast<int>(rel.x / 16.0f);
      const int row = static_cast<int>(rel.y / 32.0f);
      if (col >= 0 && col < 16 && row >= 0 && row < 7) {
        const int clicked_slot = row * 16 + col;
        if (IsValidDialogueGlyphSlot(clicked_slot)) {
          selected_font_glyph_ = clicked_slot;
        }
      }
    }
    // Highlight selected 8x16 glyph cell on the 2x atlas.
    const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
    {
      const int sel_col = selected_font_glyph_ & 0x0F;
      const int sel_row = selected_font_glyph_ >> 4;
      const ImVec2 p0(canvas_origin.x + sel_col * 16.0f,
                      canvas_origin.y + sel_row * 32.0f);
      const ImVec2 p1(p0.x + 16.0f, p0.y + 32.0f);
      ImGui::GetWindowDrawList()->AddRect(
          p0, p1,
          ImGui::ColorConvertFloat4ToU32(
              gui::ConvertColorToImVec4(theme.warning)),
          0.0f, 2.0f);
    }
    gui::EndCanvas(font_gfx_canvas_);

    ImGui::SetNextItemWidth(gui::ScaledPx(120.0f));
    ImGui::SliderInt(tr("Slot"), &selected_font_glyph_, 0,
                     kDialogueGlyphSlotCount - 1, "0x%02X");
    ImGui::TextDisabled("%s",
                        tr("Dialogue glyphs 0x00..0x66 at PC $070000.\n"
                           "Bank $0E code >= $071000 is write-protected."));

    ImGui::TableNextColumn();

    const auto [top_off, bot_off] = DialogueGlyphTileOffsets(slot);
    ImGui::Text("Slot $%02X  |  %s", slot,
                DescribeSlotMapping(slot, active_charmap_).c_str());
    ImGui::TextDisabled(
        "2bpp PC top=$%06X  bot=$%06X%s", kFontGraphicsRomPc + top_off,
        kFontGraphicsRomPc + bot_off,
        dirty_font_glyph_slots_.count(slot) ? "  [Edited]" : "");

    // Color picker (2bpp colors 0..3).
    const ImVec4 bg_cell =
        gui::ConvertColorToImVec4(theme.child_bg.WithAlpha(1.0f));
    const char* color_labels[4] = {"0 Bg", "1 Outline", "2 Ink", "3 Accent"};
    for (int c = 0; c < 4; ++c) {
      if (c > 0) {
        ImGui::SameLine();
      }
      const size_t pal_idx = static_cast<size_t>(kDialogueFontPalette * 4 + c);
      const float gray = static_cast<float>(c) / 3.0f;
      ImVec4 swatch =
          (pal_idx < font_preview_colors_.size())
              ? font_preview_colors_[pal_idx].rgb()
              : gui::ConvertColorToImVec4(gui::Color{gray, gray, gray, 1.0f});
      swatch.w = 1.0f;
      if (c == 0) {
        swatch = bg_cell;
      }
      ImGui::ColorButton(absl::StrFormat("##pal_%d", c).c_str(), swatch,
                         ImGuiColorEditFlags_NoTooltip, ImVec2(14, 14));
      ImGui::SameLine(0.0f, 3.0f);
      ImGui::RadioButton(color_labels[c], &font_paint_color_, c);
    }

    // Interactive 8x16 pixel grid canvas.
    constexpr float kCellPx = 16.0f;
    const ImVec2 grid_size(8.0f * kCellPx, 16.0f * kCellPx);
    const ImVec2 grid_pos = ImGui::GetCursorScreenPos();
    ImGui::InvisibleButton(
        "##glyph_pixel_grid", grid_size,
        ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight);
    const bool grid_hovered = ImGui::IsItemHovered();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    bool glyph_mutated = false;

    const ImU32 grid_line = ImGui::ColorConvertFloat4ToU32(
        gui::ConvertColorToImVec4(theme.editor_grid.WithAlpha(0.55f)));
    for (int y = 0; y < 16; ++y) {
      for (int x = 0; x < 8; ++x) {
        const uint8_t px = GetGlyphPixel(raw_font_gfx_data_, slot, x, y);
        const size_t pal_idx =
            static_cast<size_t>(kDialogueFontPalette * 4 + px);
        const float gray = static_cast<float>(px) / 3.0f;
        ImVec4 col = (px == 0) ? bg_cell
                               : ((pal_idx < font_preview_colors_.size())
                                      ? font_preview_colors_[pal_idx].rgb()
                                      : gui::ConvertColorToImVec4(gui::Color{
                                            gray, gray, gray, 1.0f}));
        col.w = 1.0f;
        const ImVec2 p0(grid_pos.x + x * kCellPx, grid_pos.y + y * kCellPx);
        const ImVec2 p1(p0.x + kCellPx, p0.y + kCellPx);
        dl->AddRectFilled(p0, p1, ImGui::GetColorU32(col));
        dl->AddRect(p0, p1, grid_line);
      }
    }
    // Horizontal divider between top and bottom 8x8 tiles + width guide line.
    dl->AddLine(ImVec2(grid_pos.x, grid_pos.y + 8.0f * kCellPx),
                ImVec2(grid_pos.x + grid_size.x, grid_pos.y + 8.0f * kCellPx),
                ImGui::ColorConvertFloat4ToU32(
                    gui::ConvertColorToImVec4(theme.info.WithAlpha(0.75f))),
                1.5f);
    const int width_px =
        std::clamp<int>(message_preview_.width_array[slot], 1, 8);
    const float guide_x = grid_pos.x + static_cast<float>(width_px) * kCellPx;
    dl->AddLine(ImVec2(guide_x, grid_pos.y),
                ImVec2(guide_x, grid_pos.y + grid_size.y),
                ImGui::ColorConvertFloat4ToU32(
                    gui::ConvertColorToImVec4(theme.warning.WithAlpha(0.86f))),
                2.0f);

    if (grid_hovered && (ImGui::IsMouseDown(ImGuiMouseButton_Left) ||
                         ImGui::IsMouseDown(ImGuiMouseButton_Right))) {
      const ImVec2 mouse = ImGui::GetIO().MousePos;
      const int gx = static_cast<int>((mouse.x - grid_pos.x) / kCellPx);
      const int gy = static_cast<int>((mouse.y - grid_pos.y) / kCellPx);
      if (gx >= 0 && gx < 8 && gy >= 0 && gy < 16) {
        const uint8_t target_color =
            ImGui::IsMouseDown(ImGuiMouseButton_Right)
                ? 0u
                : static_cast<uint8_t>(font_paint_color_ & 3);
        if (GetGlyphPixel(raw_font_gfx_data_, slot, gx, gy) != target_color) {
          SetGlyphPixel(raw_font_gfx_data_, slot, gx, gy, target_color);
          glyph_mutated = true;
        }
      }
    }

    // Shift, copy, clear, and accent synthesis tools beside the grid.
    ImGui::SameLine();
    ImGui::BeginGroup();
    ImGui::TextDisabled("%s", tr("Shift glyph"));
    if (ImGui::SmallButton(ICON_MD_ARROW_BACK "##shift_l")) {
      ShiftGlyph2bpp(raw_font_gfx_data_, slot, -1, 0);
      glyph_mutated = true;
    }
    ImGui::SetItemTooltip("%s", tr("Shift glyph left 1 pixel"));
    ImGui::SameLine();
    if (ImGui::SmallButton(ICON_MD_ARROW_UPWARD "##shift_u")) {
      ShiftGlyph2bpp(raw_font_gfx_data_, slot, 0, -1);
      glyph_mutated = true;
    }
    ImGui::SetItemTooltip("%s", tr("Shift glyph up 1 pixel"));
    ImGui::SameLine();
    if (ImGui::SmallButton(ICON_MD_ARROW_DOWNWARD "##shift_d")) {
      ShiftGlyph2bpp(raw_font_gfx_data_, slot, 0, 1);
      glyph_mutated = true;
    }
    ImGui::SetItemTooltip("%s", tr("Shift glyph down 1 pixel"));
    ImGui::SameLine();
    if (ImGui::SmallButton(ICON_MD_ARROW_FORWARD "##shift_r")) {
      ShiftGlyph2bpp(raw_font_gfx_data_, slot, 1, 0);
      glyph_mutated = true;
    }
    ImGui::SetItemTooltip("%s", tr("Shift glyph right 1 pixel"));
    if (ImGui::SmallButton(ICON_MD_CLEAR " Clear glyph")) {
      ClearGlyph2bpp(raw_font_gfx_data_, slot);
      glyph_mutated = true;
    }

    ImGui::Spacing();
    ImGui::TextDisabled("%s", tr("Copy from slot"));
    ImGui::SetNextItemWidth(gui::ScaledPx(90.0f));
    ImGui::SliderInt("##copy_src_slot", &font_copy_source_slot_, 0,
                     kDialogueGlyphSlotCount - 1, "0x%02X");
    ImGui::SameLine();
    if (ImGui::SmallButton(tr("Copy"))) {
      CopyGlyph2bpp(raw_font_gfx_data_, slot,
                    static_cast<uint8_t>(font_copy_source_slot_));
      glyph_mutated = true;
    }

    ImGui::Spacing();
    ImGui::TextDisabled("%s", tr("Synthesize accent"));
    ImGui::SetNextItemWidth(gui::ScaledPx(72.0f));
    ImGui::SliderInt("##synth_base", &font_synth_base_slot_, 0,
                     kDialogueGlyphSlotCount - 1, "0x%02X");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(gui::ScaledPx(96.0f));
    ImGui::Combo("##synth_accent", &font_synth_accent_idx_, kAccentNames.data(),
                 static_cast<int>(kAccentNames.size()));
    if (ImGui::SmallButton(ICON_MD_AUTO_FIX_HIGH " Synthesize")) {
      SynthesizeAccentedGlyph2bpp(raw_font_gfx_data_, slot,
                                  static_cast<uint8_t>(font_synth_base_slot_),
                                  kAccentNames[font_synth_accent_idx_]);
      glyph_mutated = true;
    }

    ImGui::Spacing();
    int editable_width =
        std::clamp<int>(message_preview_.width_array[slot], 1, 8);
    ImGui::SetNextItemWidth(gui::ScaledPx(140.0f));
    if (ImGui::SliderInt(tr("Width (px)"), &editable_width, 1, 8)) {
      message_preview_.width_array[slot] = static_cast<uint8_t>(editable_width);
      if (const auto* existing = active_charmap_.EntryForByte(slot)) {
        CharmapEntry updated = *existing;
        updated.width = editable_width;
        active_charmap_.SetEntry(updated);
      }
      if (slot < kWidthArraySize) {
        MarkDomainDirty(SaveDomain::kFontWidths);
      }
      compare_source_preview_key_.clear();
      compare_target_preview_key_.clear();
      DrawMessagePreview();
    }
    if (slot >= kStockRomWidthTableSize) {
      ImGui::TextDisabled(
          "%s", tr("Slots 0x63-0x66 save to font_widths.bin / charmap.json "
                   "(stock ROM stops at 0x62 to protect $74B42)."));
    }

    ImGui::Spacing();
    if (font_char_input_slot_ != selected_font_glyph_) {
      if (auto mapped = active_charmap_.DecodeByte(slot)) {
        font_char_input_ = std::string(*mapped);
      } else {
        font_char_input_.clear();
      }
      font_char_input_slot_ = selected_font_glyph_;
    }
    ImGui::SetNextItemWidth(gui::ScaledPx(100.0f));
    ImGui::InputTextWithHint(tr("Mapped UTF-8"), "e.g. \xC3\xA1",
                             &font_char_input_);
    ImGui::SameLine();
    if (ImGui::SmallButton(tr("Map"))) {
      if (font_char_input_.empty()) {
        active_charmap_.RemoveByte(slot);
      } else {
        CharmapEntry entry;
        if (const auto* existing = active_charmap_.EntryForByte(slot)) {
          entry = *existing;
        }
        entry.byte = slot;
        entry.character = font_char_input_;
        entry.width = editable_width;
        active_charmap_.SetEntry(entry);
      }
      message_preview_.active_charmap =
          active_charmap_.empty() ? nullptr : &active_charmap_;
      compare_target_preview_key_.clear();
    }
    ImGui::EndGroup();

    if (glyph_mutated) {
      MarkFontGlyphDirty(slot);
      RefreshFontSurfaceFromRaw();
    }

    ImGui::EndTable();
  }
}

}  // namespace yaze::editor
