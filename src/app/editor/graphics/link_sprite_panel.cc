#include "app/editor/graphics/link_sprite_panel.h"

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <optional>
#include <string>
#include <vector>

#include "absl/strings/str_format.h"
#include "app/gfx/resource/arena.h"
#include "app/gui/automation/widget_auto_register.h"
#include "app/gui/core/icons.h"
#include "app/gui/core/layout_helpers.h"
#include "app/gui/core/style.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/theme_manager.h"
#include "app/gui/core/ui_helpers.h"
#include "app/gui/widgets/centered_icon_button.h"
#include "app/gui/widgets/tile_selector_widget.h"
#include "imgui/imgui.h"
#include "rom/rom.h"
#include "util/file_util.h"
#include "util/i18n/tr.h"
#include "util/log.h"
#include "zelda3/graphics/project_graphics_asset_catalog.h"
#include "zelda3/palette_constants.h"

namespace yaze {
namespace editor {
namespace {

constexpr size_t kArmorPaletteBytes = 30;  // 15 BGR555 words after index 0.
constexpr uint32_t kLinkGfxBaseUS = 0x80000;
constexpr uint32_t kLinkPaletteBase = 0x0DD308;
constexpr size_t kLinkPaletteTotalBytes =
    120;  // 4 palettes * 15 colors * 2 bytes.

gfx::SnesPalette ReadRomArmorPalette(const Rom* rom, int armor_index) {
  gfx::SnesPalette pal;
  pal.Resize(16);
  pal[0] = gfx::SnesColor(0, 0, 0);
  if (rom != nullptr && rom->is_loaded()) {
    const uint32_t base =
        zelda3::PaletteAddress::kArmor +
        static_cast<uint32_t>(std::max(0, armor_index)) * kArmorPaletteBytes;
    if (base + kArmorPaletteBytes <= rom->size()) {
      for (size_t i = 0; i < 15; ++i) {
        auto word = rom->ReadWord(base + static_cast<uint32_t>(i * 2));
        if (word.ok()) {
          pal[i + 1] = gfx::SnesColor(*word);
        }
      }
      return pal;
    }
  }
  pal[1] = gfx::SnesColor(248, 248, 248);
  pal[2] = gfx::SnesColor(240, 216, 64);
  pal[3] = gfx::SnesColor(168, 88, 32);
  pal[4] = gfx::SnesColor(248, 208, 152);
  pal[5] = gfx::SnesColor(40, 40, 40);
  pal[6] = gfx::SnesColor(64, 184, 72);
  pal[7] = gfx::SnesColor(24, 120, 40);
  return pal;
}

std::vector<SDL_Color> BuildSdlPaletteFromWords(
    const std::array<uint16_t, 16>& words) {
  std::vector<SDL_Color> colors(16);
  for (size_t i = 0; i < 16; ++i) {
    const uint16_t c = words[i];
    colors[i] = {static_cast<Uint8>((c & 31) * 255 / 31),
                 static_cast<Uint8>(((c >> 5) & 31) * 255 / 31),
                 static_cast<Uint8>(((c >> 10) & 31) * 255 / 31),
                 static_cast<Uint8>(i == 0 ? 0 : 255)};
  }
  return colors;
}

std::vector<SDL_Color> BuildSdlPaletteFromSnes(const gfx::SnesPalette& pal) {
  std::vector<SDL_Color> colors(16, SDL_Color{0, 0, 0, 255});
  colors[0] = {0, 0, 0, 0};
  for (size_t i = 1; i < 16 && i < pal.size(); ++i) {
    const auto rgb = pal[i].rgb();
    colors[i] = {static_cast<Uint8>(rgb.x), static_cast<Uint8>(rgb.y),
                 static_cast<Uint8>(rgb.z), 255};
  }
  return colors;
}

void DrawClippedFormLabel(ImDrawList* draw, ImVec2 pos, float max_width,
                          ImU32 color, const std::string& text) {
  const ImVec2 full = ImGui::CalcTextSize(text.c_str());
  if (full.x <= max_width) {
    draw->AddText(pos, color, text.c_str());
    return;
  }
  const float ell_w = ImGui::CalcTextSize("...").x;
  const float right = pos.x + std::max(0.0f, max_width - ell_w);
  draw->PushClipRect(pos, ImVec2(right, pos.y + full.y + 2.0f), true);
  draw->AddText(pos, color, text.c_str());
  draw->PopClipRect();
  if (max_width >= ell_w) {
    draw->AddText(ImVec2(right, pos.y), color, "...");
  }
}

bool IsPlayerOrMaskAsset(const core::CustomGfxAsset& asset) {
  return asset.category == "masks" || asset.category == "player" ||
         asset.pages.size() == LinkSpritePanel::kNumLinkSheets;
}

}  // namespace

LinkSpritePanel::LinkSpritePanel(GraphicsEditorState* state, Rom* rom)
    : state_(state), rom_(rom) {}

LinkSpritePanel::~LinkSpritePanel() {
  RetireLoadedSheets();
  if (owned_preview_cache_) {
    owned_preview_cache_->Clear();
  }
}

void LinkSpritePanel::RetireLoadedSheets() {
  for (auto& sheet : link_sheets_) {
    gfx::Arena::Get().RetireBitmap(sheet);
  }
  link_sheets_.clear();
}

CustomGfxPreviewCache& LinkSpritePanel::PreviewCache() {
  if (external_preview_cache_ != nullptr) {
    return *external_preview_cache_;
  }
  if (!owned_preview_cache_) {
    owned_preview_cache_ = std::make_unique<CustomGfxPreviewCache>();
  }
  return *owned_preview_cache_;
}

void LinkSpritePanel::Initialize() {
  preview_canvas_.SetCanvasSize(
      ImVec2(128 * preview_zoom_, 32 * preview_zoom_));
}

void LinkSpritePanel::SetRom(Rom* rom, uint64_t reload_generation,
                             bool force_reload) {
  const bool rom_changed = (rom_ != rom);
  const bool generation_changed =
      reload_generation != 0 && reload_generation != rom_reload_generation_;
  if (reload_generation != 0) {
    rom_reload_generation_ = reload_generation;
  }
  rom_ = rom;
  if (rom_changed || generation_changed || force_reload) {
    RetireLoadedSheets();
    sheets_loaded_ = false;
    load_status_ = absl::OkStatus();
    custom_manifest_loaded_ = false;
    custom_manifest_key_.clear();
    loaded_zspr_.reset();
    pre_import_backup_.reset();
    has_unsaved_changes_ = false;
    action_status_.clear();
    action_status_is_error_ = false;
    PreviewCache().Clear();
  }
}

void LinkSpritePanel::RefreshCustomForms() {
  const std::string prev_asset_id =
      ActiveCustomForm() != nullptr ? ActiveCustomForm()->id : std::string();

  custom_manifest_.reset();
  mask_asset_indices_.clear();
  custom_manifest_loaded_ = true;

  const project::YazeProject* project =
      project_getter_ ? project_getter_() : nullptr;
  if (project == nullptr) {
    custom_manifest_key_.clear();
    if (selected_form_index_ != 0) {
      selected_form_index_ = 0;
      sheets_loaded_ = false;
      load_status_ = absl::OkStatus();
    }
    return;
  }

  custom_manifest_key_ =
      project->code_folder + "|" + project->graphics_sheets.custom_gfx_manifest;
  auto loaded = core::CustomGfxManifest::Load(*project);
  if (!loaded.ok()) {
    if (selected_form_index_ != 0) {
      selected_form_index_ = 0;
      sheets_loaded_ = false;
      load_status_ = absl::OkStatus();
    }
    return;
  }

  custom_manifest_ = std::move(*loaded);
  for (size_t i = 0; i < custom_manifest_->assets.size(); ++i) {
    if (IsPlayerOrMaskAsset(custom_manifest_->assets[i])) {
      mask_asset_indices_.push_back(i);
    }
  }

  if (!prev_asset_id.empty()) {
    int found = 0;
    for (size_t i = 0; i < mask_asset_indices_.size(); ++i) {
      if (custom_manifest_->assets[mask_asset_indices_[i]].id ==
          prev_asset_id) {
        found = static_cast<int>(i) + 1;
        break;
      }
    }
    selected_form_index_ = found;
  } else if (selected_form_index_ >
             static_cast<int>(mask_asset_indices_.size())) {
    selected_form_index_ = 0;
  }
}

const core::CustomGfxAsset* LinkSpritePanel::ActiveCustomForm() const {
  if (!custom_manifest_.has_value() || selected_form_index_ <= 0) {
    return nullptr;
  }
  const size_t idx = static_cast<size_t>(selected_form_index_ - 1);
  if (idx >= mask_asset_indices_.size()) {
    return nullptr;
  }
  return &custom_manifest_->assets[mask_asset_indices_[idx]];
}

void LinkSpritePanel::NotifyCustomSheetSynced(const std::string& asset_id,
                                              size_t page_index) {
  PreviewCache().InvalidatePage(asset_id, page_index);
  const auto* active = ActiveCustomForm();
  if (active != nullptr && active->id == asset_id) {
    sheets_loaded_ = false;
    load_status_ = absl::OkStatus();
  }
}

void LinkSpritePanel::Draw(bool* p_open) {
  (void)p_open;
  (void)Update();
}

absl::Status LinkSpritePanel::Update() {
  const project::YazeProject* project =
      project_getter_ ? project_getter_() : nullptr;
  const std::string desired_key =
      project != nullptr ? (project->code_folder + "|" +
                            project->graphics_sheets.custom_gfx_manifest)
                         : std::string();
  if (!custom_manifest_loaded_ || desired_key != custom_manifest_key_) {
    RefreshCustomForms();
  }

  if (!sheets_loaded_ && load_status_.ok()) {
    if (selected_form_index_ > 0) {
      auto status =
          LoadCustomFormSheets(static_cast<size_t>(selected_form_index_ - 1));
      if (!status.ok()) {
        RetireLoadedSheets();
        load_status_ = status;
      }
    } else if (rom_ && rom_->is_loaded()) {
      auto status = LoadLinkSheets();
      if (!status.ok()) {
        RetireLoadedSheets();
        load_status_ = status;
      }
    }
  }

  DrawToolbar();
  if (custom_manifest_.has_value() && !mask_asset_indices_.empty()) {
    DrawVisualFormStrip();
  }
  ImGui::Separator();

  if (!load_status_.ok()) {
    ImGui::TextColored(gui::GetErrorColor(),
                       selected_form_index_ > 0
                           ? "Failed to load custom player/mask sheets: %s"
                           : tr("Failed to load Link sheets: %s"),
                       std::string(load_status_.message()).c_str());
    ImGui::SameLine();
    if (ImGui::SmallButton(ICON_MD_REFRESH " Retry")) {
      sheets_loaded_ = false;
      load_status_ = absl::OkStatus();
    }
    gui::AutoRegisterLastItem("button", "Retry form load");
    return load_status_;
  }

  // Split layout: left side grid, right side preview
  float panel_width = ImGui::GetContentRegionAvail().x;
  float grid_width = std::min(310.0f, panel_width * 0.42f);

  // Left column: Sheet grid
  ImGui::BeginChild("##LinkSheetGrid", ImVec2(grid_width, 0),
                    ImGuiChildFlags_Borders);
  DrawSheetGrid();
  ImGui::EndChild();

  ImGui::SameLine();

  // Right column: Preview and controls
  ImGui::BeginChild("##LinkPreviewArea", ImVec2(0, 0), ImGuiChildFlags_Borders);
  DrawPreviewCanvas();
  ImGui::Separator();
  DrawPaletteSelector();
  ImGui::Separator();
  DrawInfoPanel();
  if (!action_status_.empty()) {
    ImGui::Separator();
    ImGui::TextColored(
        action_status_is_error_ ? gui::GetErrorColor() : gui::GetSuccessColor(),
        "%s", action_status_.c_str());
  }
  ImGui::EndChild();

  return absl::OkStatus();
}

void LinkSpritePanel::DrawToolbar() {
  const auto* active_custom = ActiveCustomForm();
  const int total_forms = 1 + static_cast<int>(mask_asset_indices_.size());

  auto select_form = [this](int index) {
    if (selected_form_index_ != index) {
      selected_form_index_ = index;
      selected_sheet_ = 0;
      sheets_loaded_ = false;
      load_status_ = absl::OkStatus();
      action_status_.clear();
    }
  };

  if (total_forms > 1) {
    const float nav_size = ImGui::GetFrameHeight();
    {
      gui::DisabledScope prev_dis(selected_form_index_ <= 0);
      if (gui::CenteredIconButton(ICON_MD_CHEVRON_LEFT "##PrevForm",
                                  nav_size) &&
          selected_form_index_ > 0) {
        select_form(selected_form_index_ - 1);
      }
      gui::AutoRegisterLastItem("button", "Previous form");
      HOVER_HINT("Previous player/mask form");
    }
    ImGui::SameLine();
    {
      gui::DisabledScope next_dis(selected_form_index_ + 1 >= total_forms);
      if (gui::CenteredIconButton(ICON_MD_CHEVRON_RIGHT "##NextForm",
                                  nav_size) &&
          selected_form_index_ + 1 < total_forms) {
        select_form(selected_form_index_ + 1);
      }
      gui::AutoRegisterLastItem("button", "Next form");
      HOVER_HINT("Next player/mask form");
    }
    ImGui::SameLine();
  }

  if (active_custom != nullptr) {
    ImGui::TextColored(gui::GetInfoColor(), "%s (%zu pg)",
                       active_custom->label.c_str(),
                       active_custom->pages.size());
  } else {
    ImGui::TextUnformatted("ROM Link (Base ROM — 14 sheets)");
  }

  ImGui::SameLine();
  const char* reload_label = selected_form_index_ == 0
                                 ? ICON_MD_REFRESH " Reload from ROM"
                                 : ICON_MD_REFRESH " Reload";
  if (ImGui::SmallButton(reload_label)) {
    PreviewCache().Clear();
    RefreshCustomForms();
    sheets_loaded_ = false;
    load_status_ = absl::OkStatus();
    action_status_ = selected_form_index_ == 0
                         ? "Reloaded Link sheets from current ROM."
                         : "Reloaded forms from manifest.";
    action_status_is_error_ = false;
  }

  if (selected_form_index_ == 0) {
    ImGui::SameLine();
    if (ImGui::Button(ICON_MD_FILE_UPLOAD " Import ZSPR")) {
      ImportZspr();
    }
    HOVER_HINT("Import a .zspr Link sprite file into ROM");

    ImGui::SameLine();
    {
      gui::DisabledScope reset_dis(!pre_import_backup_.has_value());
      if (ImGui::Button(ICON_MD_RESTORE " Reset to Pre-Import") &&
          pre_import_backup_.has_value()) {
        ResetToVanilla();
      }
      HOVER_HINT(
          "Restore ROM Link graphics and palette bytes to pre-import state");
    }
  } else {
    ImGui::SameLine();
    if (ImGui::Button(ICON_MD_EDIT " Edit Page in Pixel Editor")) {
      OpenSheetInPixelEditor();
    }
    HOVER_HINT(
        "Opens the selected sheet page in the Pixel Editor with its palette, "
        "guardrails, and 1-click Save & Sync to Repo");
  }

  if (loaded_zspr_.has_value() && selected_form_index_ == 0) {
    ImGui::SameLine();
    ImGui::TextColored(gui::GetSuccessColor(),
                       ICON_MD_CHECK_CIRCLE " Loaded: %s",
                       loaded_zspr_->metadata.display_name.c_str());
  }

  if (has_unsaved_changes_ && selected_form_index_ == 0) {
    ImGui::SameLine();
    ImGui::TextColored(gui::GetWarningColor(), ICON_MD_EDIT " [Unsaved]");
  }

  ImGui::SameLine();
  if (gui::ToggleButton("Hover Details##LinkSpriteHoverDetails",
                        show_hover_details_)) {
    show_hover_details_ = !show_hover_details_;
  }
  HOVER_HINT(
      "Show magnified page preview & metadata tooltips on hover (or hold Alt "
      "to peek)");
}

void LinkSpritePanel::DrawVisualFormStrip() {
  if (!custom_manifest_.has_value() || mask_asset_indices_.empty()) {
    return;
  }
  auto& cache = PreviewCache();
  cache.BeginFrame(8);

  const float line_h = ImGui::GetTextLineHeight();
  const float card_w = 136.0f;
  const float thumb_w = card_w - 10.0f;
  const float thumb_h = thumb_w * 0.25f;
  const float card_h = line_h + thumb_h + 14.0f;
  const float strip_h = card_h + ImGui::GetStyle().ScrollbarSize + 10.0f;

  ImGui::BeginChild("##VisualFormStrip", ImVec2(0, strip_h),
                    ImGuiChildFlags_Borders,
                    ImGuiWindowFlags_HorizontalScrollbar);

  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  const ImU32 card_bg =
      ImGui::ColorConvertFloat4ToU32(gui::ConvertColorToImVec4(theme.surface));
  const ImU32 hover_bg = ImGui::GetColorU32(ImGuiCol_FrameBgHovered);
  const ImU32 normal_border =
      ImGui::ColorConvertFloat4ToU32(gui::ConvertColorToImVec4(theme.border));
  const ImU32 primary_col =
      ImGui::ColorConvertFloat4ToU32(gui::GetPrimaryVec4());
  const ImU32 text_col = ImGui::GetColorU32(ImGuiCol_Text);
  const ImU32 muted_col = ImGui::GetColorU32(ImGuiCol_TextDisabled);
  auto* draw = ImGui::GetWindowDrawList();

  auto draw_form_card = [&](int form_idx, const std::string& id_slug,
                            const std::string& title,
                            const CustomGfxPagePreview* preview,
                            const gfx::Bitmap* rom_bitmap) {
    if (form_idx > 0) {
      ImGui::SameLine(0.0f, 6.0f);
    }
    gui::IdScope card_scope(form_idx);
    const ImVec2 min_pt = ImGui::GetCursorScreenPos();
    const ImVec2 max_pt(min_pt.x + card_w, min_pt.y + card_h);
    const bool clicked =
        ImGui::InvisibleButton("##FormCard", ImVec2(card_w, card_h));
    gui::AutoRegisterLastItem("button", "Form card " + id_slug);
    const bool hovered = ImGui::IsItemHovered();
    const bool active = (selected_form_index_ == form_idx);

    draw->AddRectFilled(min_pt, max_pt, hovered ? hover_bg : card_bg, 4.0f);
    draw->AddRect(
        min_pt, max_pt,
        active ? primary_col : (hovered ? primary_col : normal_border), 4.0f,
        active ? 2.0f : 1.0f);

    DrawClippedFormLabel(draw, ImVec2(min_pt.x + 5.0f, min_pt.y + 4.0f),
                         card_w - 10.0f, active ? primary_col : text_col,
                         title);

    const ImVec2 tmin(min_pt.x + 5.0f, min_pt.y + line_h + 7.0f);
    const ImVec2 tmax(tmin.x + thumb_w, tmin.y + thumb_h);
    if (rom_bitmap != nullptr && rom_bitmap->is_active() &&
        rom_bitmap->texture() != nullptr) {
      DrawCheckerboardBackdrop(draw, tmin, tmax, 4.0f);
      draw->AddImage((ImTextureID)(intptr_t)rom_bitmap->texture(), tmin, tmax,
                     ImVec2(0, 0), ImVec2(1, 1), IM_COL32_WHITE);
    } else if (rom_bitmap != nullptr) {
      DrawCheckerboardBackdrop(draw, tmin, tmax, 4.0f);
      const char* lbl = "Base ROM";
      const ImVec2 sz = ImGui::CalcTextSize(lbl);
      draw->AddText(ImVec2(tmin.x + (thumb_w - sz.x) * 0.5f,
                           tmin.y + (thumb_h - sz.y) * 0.5f),
                    muted_col, lbl);
    } else {
      DrawCustomPageThumbnail(draw, preview, tmin, tmax);
    }
    draw->AddRect(tmin, tmax, IM_COL32(60, 64, 74, 200), 0.0f, 1.0f);

    if (hovered && ShouldShowHoverDetails()) {
      ImGui::BeginTooltip();
      ImGui::TextUnformatted(title.c_str());
      if (preview != nullptr && preview->loaded) {
        const ImVec2 tip_pos = ImGui::GetCursorScreenPos();
        const ImVec2 tip_sz(256.0f, 64.0f);
        ImGui::Dummy(tip_sz);
        auto* tip_draw = ImGui::GetWindowDrawList();
        DrawCustomPageThumbnail(
            tip_draw, preview, tip_pos,
            ImVec2(tip_pos.x + tip_sz.x, tip_pos.y + tip_sz.y));
        tip_draw->AddRect(tip_pos,
                          ImVec2(tip_pos.x + tip_sz.x, tip_pos.y + tip_sz.y),
                          normal_border, 0.0f, 1.0f);
      }
      ImGui::EndTooltip();
    }

    if (clicked && selected_form_index_ != form_idx) {
      selected_form_index_ = form_idx;
      selected_sheet_ = 0;
      sheets_loaded_ = false;
      load_status_ = absl::OkStatus();
      action_status_.clear();
    }
  };

  // Card 0: Base ROM Link.
  const gfx::Bitmap* rom_thumb =
      (selected_form_index_ == 0 && !link_sheets_.empty()) ? &link_sheets_[0]
                                                           : nullptr;
  gfx::Bitmap dummy_rom_marker;
  draw_form_card(0, "rom_link", "ROM Link", nullptr,
                 rom_thumb != nullptr ? rom_thumb : &dummy_rom_marker);

  // Cards 1..N: Custom project player/mask forms.
  for (size_t i = 0; i < mask_asset_indices_.size(); ++i) {
    const auto& asset = custom_manifest_->assets[mask_asset_indices_[i]];
    const CustomGfxPagePreview* preview = nullptr;
    if (!asset.pages.empty()) {
      preview = cache.GetOrLoad(*custom_manifest_, asset, 0);
    }
    draw_form_card(static_cast<int>(i) + 1, asset.id, asset.label, preview,
                   nullptr);
  }

  ImGui::EndChild();
}

void LinkSpritePanel::DrawSheetGrid() {
  const auto* active_custom = ActiveCustomForm();
  if (active_custom != nullptr) {
    ImGui::Text("%s (%zu pg)", active_custom->id.c_str(), link_sheets_.size());
  } else {
    ImGui::Text(tr("Link Sheets (%zu)"), link_sheets_.size());
  }
  ImGui::Separator();

  int col = 0;
  for (int i = 0; i < static_cast<int>(link_sheets_.size()); i++) {
    if (col > 0) {
      ImGui::SameLine();
    }

    {
      gui::IdScope sheet_scope(i);
      DrawSheetThumbnail(i);
    }

    col++;
    if (col >= 4) {
      col = 0;
    }
  }
}

void LinkSpritePanel::DrawSheetThumbnail(int sheet_index) {
  if (sheet_index < 0 || sheet_index >= static_cast<int>(link_sheets_.size())) {
    return;
  }
  bool is_selected = (selected_sheet_ == sheet_index);

  std::optional<gui::StyleColorGuard> sel_bg_guard;
  if (is_selected) {
    const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
    sel_bg_guard.emplace(
        ImGuiCol_ChildBg,
        gui::ConvertColorToImVec4(theme.selection_primary.WithAlpha(0.4f)));
  }

  ImGui::BeginChild(absl::StrFormat("##LinkSheet%d", sheet_index).c_str(),
                    ImVec2(kThumbnailSize + kThumbnailPadding,
                           kThumbnailSize / 4 + 26 + kThumbnailPadding),
                    ImGuiChildFlags_Borders, ImGuiWindowFlags_NoScrollbar);

  auto& sheet = link_sheets_[static_cast<size_t>(sheet_index)];
  if (sheet.is_active()) {
    if (!sheet.texture() && sheet.surface()) {
      gfx::Arena::Get().QueueTextureCommand(
          gfx::Arena::TextureCommandType::CREATE,
          const_cast<gfx::Bitmap*>(&sheet));
    }

    if (sheet.texture()) {
      ImVec2 cursor_pos = ImGui::GetCursorScreenPos();
      ImGui::GetWindowDrawList()->AddImage(
          (ImTextureID)(intptr_t)sheet.texture(), cursor_pos,
          ImVec2(cursor_pos.x + kThumbnailSize,
                 cursor_pos.y + kThumbnailSize / 4),
          ImVec2(0, 0), ImVec2(1, 1), IM_COL32_WHITE);  // 128x32 aspect
    }
  }

  if (ImGui::IsWindowHovered() &&
      ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
    selected_sheet_ = sheet_index;
  }

  if (ImGui::IsWindowHovered() &&
      ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
    selected_sheet_ = sheet_index;
    OpenSheetInPixelEditor();
  }

  ImGui::SetCursorPosY(ImGui::GetCursorPosY() + kThumbnailSize / 4 + 2);
  ImGui::Text("%d", sheet_index);

  ImGui::EndChild();
  sel_bg_guard.reset();

  if (ImGui::IsItemHovered() && ShouldShowHoverDetails()) {
    ImGui::BeginTooltip();
    const auto* active_custom = ActiveCustomForm();
    if (active_custom != nullptr &&
        static_cast<size_t>(sheet_index) < active_custom->pages.size()) {
      const auto& page = active_custom->pages[static_cast<size_t>(sheet_index)];
      ImGui::Text("%s (%s)", page.label.c_str(), page.hex.c_str());
      ImGui::TextUnformatted("Double-click to edit in Scratch Pad");
    } else {
      ImGui::Text(tr("Link Sheet %d"), sheet_index);
      ImGui::TextUnformatted(
          "Select a custom form in the visual form strip to edit & sync to "
          "repo");
    }
    ImGui::EndTooltip();
  }
}

void LinkSpritePanel::DrawPreviewCanvas() {
  if (link_sheets_.empty()) {
    ImGui::TextDisabled("No sheets loaded.");
    return;
  }
  selected_sheet_ =
      std::clamp(selected_sheet_, 0, static_cast<int>(link_sheets_.size()) - 1);

  const auto* active_custom = ActiveCustomForm();
  if (active_custom != nullptr &&
      static_cast<size_t>(selected_sheet_) < active_custom->pages.size()) {
    const auto& page =
        active_custom->pages[static_cast<size_t>(selected_sheet_)];
    ImGui::Text("Page %d Preview — %s (%s)", selected_sheet_,
                page.label.c_str(), page.hex.c_str());
  } else {
    ImGui::Text(tr("Sheet %d Preview"), selected_sheet_);
  }

  float canvas_width = std::max(128.0f, ImGui::GetContentRegionAvail().x - 16);
  float canvas_height = canvas_width / 4;  // 4:1 aspect ratio (128x32)

  preview_canvas_.SetCanvasSize(ImVec2(canvas_width, canvas_height));
  const float grid_step = 8.0f * (canvas_width / 128.0f);
  {
    gui::CanvasFrameOptions frame_opts;
    frame_opts.canvas_size = ImVec2(canvas_width, canvas_height);
    frame_opts.draw_context_menu = false;
    frame_opts.draw_grid = true;
    frame_opts.grid_step = grid_step;

    preview_canvas_.GetConfig().role = gui::CanvasRole::kPreviewOnly;
    auto rt = gui::BeginCanvas(preview_canvas_, frame_opts);

    auto& sheet = link_sheets_[static_cast<size_t>(selected_sheet_)];
    if (sheet.is_active() && sheet.texture()) {
      gui::BitmapDrawOpts draw_opts;
      draw_opts.dest_pos = ImVec2(0, 0);
      draw_opts.dest_size = ImVec2(canvas_width, canvas_height);
      draw_opts.ensure_texture = false;
      gui::DrawBitmap(rt, sheet, draw_opts);
    }

    gui::EndCanvas(preview_canvas_, rt, frame_opts);
  }

  ImGui::Spacing();

  const char* edit_btn_label = active_custom != nullptr
                                   ? ICON_MD_EDIT " Open Page in Pixel Editor"
                                   : ICON_MD_EDIT " Open in Pixel Editor";
  if (ImGui::Button(edit_btn_label)) {
    OpenSheetInPixelEditor();
  }
  HOVER_HINT(
      "Open the selected sheet page in the Graphics Scratch Pad for pixel "
      "editing and 1-click Save & Sync to Repo");

  ImGui::SameLine();
  ImGui::SetNextItemWidth(gui::LayoutHelpers::GetSliderWidth());
  ImGui::SliderFloat(tr("Zoom"), &preview_zoom_, 1.0f, 8.0f, "%.1fx");
}

void LinkSpritePanel::DrawPaletteSelector() {
  const auto* active_custom = ActiveCustomForm();
  if (active_custom != nullptr) {
    ImGui::Text("Form Palette: %s", active_custom->palette_label.empty()
                                        ? active_custom->yaze_pal.c_str()
                                        : active_custom->palette_label.c_str());
    return;
  }

  ImGui::Text(tr("Display Palette:"));
  ImGui::SameLine();

  const char* palette_names[] = {"Green Mail", "Blue Mail", "Red Mail",
                                 "Bunny"};
  int current = static_cast<int>(selected_palette_);

  ImGui::SetNextItemWidth(gui::LayoutHelpers::GetComboWidth());
  if (ImGui::Combo("##PaletteSelect", &current, palette_names, 4)) {
    selected_palette_ = static_cast<PaletteType>(current);
    ApplySelectedPalette();
  }
  HOVER_HINT("Change the display palette for ROM Link preview");
}

void LinkSpritePanel::DrawInfoPanel() {
  const auto* active_custom = ActiveCustomForm();
  if (active_custom != nullptr) {
    ImGui::TextUnformatted("Custom Form Info:");
    ImGui::BulletText("Asset ID: %s (%s)", active_custom->id.c_str(),
                      active_custom->category.c_str());
    ImGui::BulletText("Source BIN: %s", active_custom->yaze_4bpp_bin.c_str());
    ImGui::BulletText("%zu pages (%dx%d, %dBPP)", active_custom->pages.size(),
                      active_custom->sheet_width, active_custom->sheet_height,
                      active_custom->bpp);
    if (!active_custom->dma_budget.empty()) {
      ImGui::BulletText("Budget: %s", active_custom->dma_budget.c_str());
    }
    return;
  }

  ImGui::Text(tr("Info:"));
  ImGui::BulletText(tr("896 total tiles (8x8 each)"));
  ImGui::BulletText(tr("14 graphics sheets (4BPP)"));
  if (!mask_asset_indices_.empty()) {
    ImGui::BulletText(
        "Project forms available: %zu (select from the visual form strip "
        "above)",
        mask_asset_indices_.size());
  }

  if (loaded_zspr_.has_value()) {
    ImGui::Separator();
    ImGui::Text(tr("Loaded ZSPR:"));
    ImGui::BulletText(tr("Name: %s"),
                      loaded_zspr_->metadata.display_name.c_str());
    ImGui::BulletText(tr("Author: %s"), loaded_zspr_->metadata.author.c_str());
    ImGui::BulletText(tr("Tiles: %zu"), loaded_zspr_->tile_count());
  }
}

void LinkSpritePanel::ImportZspr() {
  auto file_path = util::FileDialogWrapper::ShowOpenFileDialog();
  if (file_path.empty()) {
    return;
  }

  LOG_INFO("LinkSpritePanel", "Importing ZSPR: %s", file_path.c_str());

  auto zspr_result = gfx::ZsprLoader::LoadFromFile(file_path);
  if (!zspr_result.ok()) {
    action_status_ =
        "Failed to load ZSPR: " + std::string(zspr_result.status().message());
    action_status_is_error_ = true;
    return;
  }

  loaded_zspr_ = std::move(zspr_result.value());
  if (!loaded_zspr_->is_link_sprite()) {
    action_status_ = "ZSPR is not a Link sprite";
    action_status_is_error_ = true;
    loaded_zspr_.reset();
    return;
  }

  ApplyLoadedZspr();
}

void LinkSpritePanel::ApplyLoadedZspr() {
  if (!loaded_zspr_.has_value()) {
    action_status_ = "No ZSPR data loaded.";
    action_status_is_error_ = true;
    return;
  }
  if (!loaded_zspr_->is_link_sprite()) {
    action_status_ = "ZSPR is not a Link sprite";
    action_status_is_error_ = true;
    loaded_zspr_.reset();
    return;
  }
  if (!rom_ || !rom_->is_loaded()) {
    action_status_ = "Load a ROM before importing a ZSPR file.";
    action_status_is_error_ = true;
    loaded_zspr_.reset();
    return;
  }

  // Capture pre-import ROM bytes once per dirty cycle so Reset to Pre-Import
  // can restore the original ROM bytes even after multiple ZSPR imports.
  std::optional<PreImportBackup> captured_backup;
  if (!pre_import_backup_.has_value()) {
    PreImportBackup backup;
    if (kLinkGfxBaseUS < rom_->size()) {
      const uint32_t gfx_len = static_cast<uint32_t>(
          std::min<size_t>(gfx::ZsprLoader::kExpectedSpriteDataSize,
                           rom_->size() - kLinkGfxBaseUS));
      auto gfx_bytes = rom_->ReadByteVector(kLinkGfxBaseUS, gfx_len);
      if (gfx_bytes.ok()) {
        backup.gfx_offset = kLinkGfxBaseUS;
        backup.gfx_bytes = std::move(*gfx_bytes);
      }
    }
    if (kLinkPaletteBase < rom_->size()) {
      const uint32_t pal_len = static_cast<uint32_t>(std::min<size_t>(
          kLinkPaletteTotalBytes, rom_->size() - kLinkPaletteBase));
      auto pal_bytes = rom_->ReadByteVector(kLinkPaletteBase, pal_len);
      if (pal_bytes.ok()) {
        backup.palette_offset = kLinkPaletteBase;
        backup.palette_bytes = std::move(*pal_bytes);
      }
    }
    captured_backup = std::move(backup);
  }

  auto status = gfx::ZsprLoader::ApplyToRom(*rom_, *loaded_zspr_);
  if (!status.ok()) {
    action_status_ =
        "Failed to apply ZSPR to ROM: " + std::string(status.message());
    action_status_is_error_ = true;
    return;
  }

  if (captured_backup.has_value()) {
    pre_import_backup_ = std::move(captured_backup);
  }

  const auto pal_status =
      gfx::ZsprLoader::ApplyPaletteToRom(*rom_, *loaded_zspr_);
  sheets_loaded_ = false;
  has_unsaved_changes_ = true;
  if (!pal_status.ok()) {
    action_status_ = absl::StrFormat(
        "Imported ZSPR '%s' graphics to ROM (palette skipped: %s)",
        loaded_zspr_->metadata.display_name, pal_status.message());
  } else {
    action_status_ = absl::StrFormat("Imported ZSPR '%s' to ROM",
                                     loaded_zspr_->metadata.display_name);
  }
  action_status_is_error_ = false;
}

void LinkSpritePanel::ResetToVanilla() {
  if (pre_import_backup_.has_value() && rom_ && rom_->is_loaded()) {
    if (!pre_import_backup_->gfx_bytes.empty()) {
      auto gfx_status =
          rom_->WriteVector(static_cast<int>(pre_import_backup_->gfx_offset),
                            pre_import_backup_->gfx_bytes);
      if (!gfx_status.ok()) {
        action_status_ = "Failed to restore Link graphics: " +
                         std::string(gfx_status.message());
        action_status_is_error_ = true;
        return;
      }
    }
    if (!pre_import_backup_->palette_bytes.empty()) {
      auto pal_status = rom_->WriteVector(
          static_cast<int>(pre_import_backup_->palette_offset),
          pre_import_backup_->palette_bytes);
      if (!pal_status.ok()) {
        action_status_ = "Failed to restore Link palettes: " +
                         std::string(pal_status.message());
        action_status_is_error_ = true;
        return;
      }
    }
    pre_import_backup_.reset();
    loaded_zspr_.reset();
    has_unsaved_changes_ = false;
    sheets_loaded_ = false;
    load_status_ = absl::OkStatus();
    action_status_ = "Restored Link sheets to pre-import ROM state.";
    action_status_is_error_ = false;
    return;
  }
  loaded_zspr_.reset();
  sheets_loaded_ = false;
  load_status_ = absl::OkStatus();
  action_status_ = "Reloaded Link sheets from current ROM.";
  action_status_is_error_ = false;
}

void LinkSpritePanel::OpenSheetInPixelEditor() {
  const auto* active_custom = ActiveCustomForm();
  if (active_custom != nullptr) {
    if (!custom_sheet_opener_ || !custom_manifest_.has_value()) {
      action_status_ = "Custom sheet scratch editor callback is unavailable.";
      action_status_is_error_ = true;
      return;
    }
    const size_t page_idx = static_cast<size_t>(std::clamp(
        selected_sheet_, 0,
        std::max(0, static_cast<int>(active_custom->pages.size()) - 1)));
    const auto status =
        custom_sheet_opener_(*custom_manifest_, *active_custom, page_idx);
    if (status.ok()) {
      action_status_ = absl::StrFormat(
          "Opened %s page %zu in Pixel Editor (4bpp) & Scratch — edit and "
          "click Save & Sync.",
          active_custom->id.c_str(), page_idx);
      action_status_is_error_ = false;
    } else {
      action_status_ = std::string(status.message());
      action_status_is_error_ = true;
    }
    return;
  }

  // If ROM Link is selected and the project has a source-backed human sheet
  // (e.g. mc_link_sheet), guide the user cleanly or open it directly.
  if (custom_manifest_.has_value()) {
    for (size_t i = 0; i < mask_asset_indices_.size(); ++i) {
      const auto& candidate = custom_manifest_->assets[mask_asset_indices_[i]];
      if (candidate.pages.size() == kNumLinkSheets &&
          candidate.category == "player") {
        if (custom_sheet_opener_) {
          const auto st = custom_sheet_opener_(
              *custom_manifest_, candidate,
              static_cast<size_t>(
                  std::clamp(selected_sheet_, 0, kNumLinkSheets - 1)));
          if (st.ok()) {
            action_status_ = absl::StrFormat(
                "Opened source player sheet '%s' page %d in Pixel Editor "
                "(4bpp) & Scratch.",
                candidate.id.c_str(), selected_sheet_);
            action_status_is_error_ = false;
            return;
          }
        }
      }
    }
  }
  action_status_ =
      "Select a custom Mask/Player form in the visual form strip to edit in "
      "the Pixel Editor, or use Import ZSPR for Base ROM Link.";
  action_status_is_error_ = false;
}

absl::Status LinkSpritePanel::LoadLinkSheets() {
  if (!rom_ || !rom_->is_loaded()) {
    return absl::FailedPreconditionError("ROM not loaded");
  }

  auto result = zelda3::LoadLinkGraphics(*rom_);
  if (!result.ok()) {
    return result.status();
  }

  RetireLoadedSheets();
  link_sheets_.reserve(kNumLinkSheets);
  for (auto& sheet : result.value()) {
    link_sheets_.push_back(std::move(sheet));
  }
  sheets_loaded_ = true;
  ApplySelectedPalette();
  return absl::OkStatus();
}

absl::Status LinkSpritePanel::LoadCustomFormSheets(size_t form_list_index) {
  if (!custom_manifest_.has_value() ||
      form_list_index >= mask_asset_indices_.size()) {
    return absl::InvalidArgumentError("Invalid custom mask form index");
  }
  const auto& manifest = *custom_manifest_;
  const auto& asset = manifest.assets[mask_asset_indices_[form_list_index]];
  auto bin_path = core::ResolveCustomGfxAssetPath(
      std::filesystem::path(manifest.code_root), asset.yaze_4bpp_bin);
  if (!bin_path.ok()) {
    return bin_path.status();
  }

  std::ifstream input(*bin_path, std::ios::binary);
  if (!input) {
    return absl::NotFoundError("Cannot open custom form BIN: " +
                               bin_path->string());
  }
  std::vector<uint8_t> raw((std::istreambuf_iterator<char>(input)), {});

  const size_t page_bytes = static_cast<size_t>(64 * 8 * asset.bpp);
  RetireLoadedSheets();
  link_sheets_.reserve(asset.pages.size());

  const std::vector<SDL_Color> fallback_sdl_pal =
      BuildSdlPaletteFromSnes(ReadRomArmorPalette(rom_, 0));

  for (const auto& page : asset.pages) {
    if (page.offset + page_bytes > raw.size()) {
      return absl::OutOfRangeError(absl::StrFormat(
          "Page %s offset out of range for %s", page.hex, asset.id));
    }
    std::vector<uint8_t> chunk(
        raw.begin() + static_cast<ptrdiff_t>(page.offset),
        raw.begin() + static_cast<ptrdiff_t>(page.offset + page_bytes));
    auto decoded = zelda3::DecodePlanarSnesGraphics(chunk, asset.bpp, 16);
    if (!decoded.ok()) {
      return decoded.status();
    }
    gfx::Bitmap bmp;
    bmp.Create(decoded->width, decoded->height, 8, decoded->pixels);
    bmp.metadata().purpose = gfx::Bitmap::BitmapPurpose::kPreview;

    std::vector<SDL_Color> sdl_pal = fallback_sdl_pal;
    auto pal_path = core::ResolveCustomGfxPalettePath(manifest, asset, page);
    if (pal_path.ok()) {
      auto words = core::LoadBgr555PaletteFile(*pal_path);
      if (words.ok()) {
        sdl_pal = BuildSdlPaletteFromWords(*words);
      }
    }
    bmp.SetPalette(sdl_pal);
    link_sheets_.push_back(std::move(bmp));
  }

  for (auto& sheet : link_sheets_) {
    if (sheet.is_active() && sheet.surface()) {
      gfx::Arena::Get().QueueTextureCommand(
          gfx::Arena::TextureCommandType::CREATE, &sheet);
    }
  }

  sheets_loaded_ = true;
  selected_sheet_ =
      std::clamp(selected_sheet_, 0,
                 std::max(0, static_cast<int>(link_sheets_.size()) - 1));
  return absl::OkStatus();
}

void LinkSpritePanel::ApplySelectedPalette() {
  if (selected_form_index_ != 0) {
    return;
  }
  const gfx::SnesPalette palette =
      ReadRomArmorPalette(rom_, static_cast<int>(selected_palette_));
  for (auto& sheet : link_sheets_) {
    if (sheet.is_active() && sheet.surface()) {
      sheet.SetPaletteWithTransparent(palette, 0);
      gfx::Arena::Get().QueueTextureCommand(
          gfx::Arena::TextureCommandType::UPDATE, &sheet);
    }
  }
}

const char* LinkSpritePanel::GetPaletteName(PaletteType type) {
  switch (type) {
    case PaletteType::kGreenMail:
      return "Green Mail";
    case PaletteType::kBlueMail:
      return "Blue Mail";
    case PaletteType::kRedMail:
      return "Red Mail";
    case PaletteType::kBunny:
      return "Bunny";
    default:
      return "Unknown";
  }
}

bool LinkSpritePanel::ShouldShowHoverDetails() const {
  return gui::TileSelectorWidget::ShouldShowHoverTooltip(show_hover_details_,
                                                         ImGui::GetIO().KeyAlt);
}

}  // namespace editor
}  // namespace yaze
