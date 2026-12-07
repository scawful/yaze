#include "app/editor/oracle/panels/item_progression_panel.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <unordered_set>

#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "app/editor/core/panel_registration.h"
#include "app/editor/hack/workflow/hack_workflow_backend.h"
#include "app/editor/oracle/oracle_atlas_bridge.h"
#include "app/editor/oracle/oracle_workflow_navigation.h"
#include "app/editor/oracle/oracle_workflow_ui.h"
#include "app/editor/oracle/panels/apothecary_panel.h"
#include "app/editor/registry/content_registry.h"
#include "app/gfx/resource/arena.h"
#include "app/gui/core/color.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/theme_manager.h"
#include "app/gui/core/ui_helpers.h"
#include "app/gui/widgets/centered_icon_button.h"
#include "app/gui/widgets/empty_state.h"
#include "core/project.h"
#include "hacks/oracle/oracle_apothecary_index.h"
#include "imgui/misc/cpp/imgui_stdlib.h"
#include "rom/rom.h"
#include "zelda3/game_data.h"
#include "zelda3/overworld/overworld.h"

namespace yaze::editor {
namespace {

ImU32 ToU32(const ImVec4& c) {
  return ImGui::ColorConvertFloat4ToU32(c);
}

ImVec4 WithAlpha(ImVec4 c, float alpha) {
  c.w = std::clamp(alpha, 0.0f, 1.0f);
  return c;
}

std::string KindDisplayLabel(const std::string& kind) {
  if (kind == "required")
    return "Required";
  if (kind == "song")
    return "Song";
  if (kind == "optional_mini")
    return "Mini-Dungeon";
  if (kind == "optional")
    return "Side Quest";
  if (kind == "ring")
    return "Ring";
  if (kind == "magic")
    return "Magic";
  if (kind == "bottle")
    return "Bottle";
  if (kind == "maple")
    return "Maple Event";
  return kind;
}

bool ContainsFold(std::string_view hay, std::string_view needle) {
  if (needle.empty())
    return true;
  return absl::StrContains(absl::AsciiStrToLower(hay),
                           absl::AsciiStrToLower(needle));
}

float EmSize() {
  return std::max(ImGui::GetFontSize(), 1.0f);
}

float ButtonWidth(const char* label) {
  const float em = EmSize();
  return ImGui::CalcTextSize(label, nullptr, true).x + em * 1.15f;
}

bool CanFitSameLine(float next_width, float spacing = -1.0f) {
  const float sp = spacing >= 0.0f ? spacing : ImGui::GetStyle().ItemSpacing.x;
  const float right =
      ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
  return ImGui::GetItemRectMax().x + sp + next_width <= right;
}

void SameLineIfFits(float next_width, float spacing = -1.0f) {
  if (!CanFitSameLine(next_width, spacing)) {
    return;
  }
  if (spacing >= 0.0f) {
    ImGui::SameLine(0.0f, spacing);
  } else {
    ImGui::SameLine();
  }
}

bool CompactButton(const char* label) {
  const float em = EmSize();
  gui::StyleVarGuard vars({
      {ImGuiStyleVar_FramePadding, ImVec2(em * 0.55f, em * 0.25f)},
      {ImGuiStyleVar_FrameRounding, em * 0.34f},
  });
  return ImGui::Button(label);
}

bool ChipButton(const char* label, bool active, const ImVec4& tint) {
  const float em = EmSize();
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  const ImVec4 text_primary = gui::ConvertColorToImVec4(theme.text_primary);
  const ImVec4 bg = gui::ConvertColorToImVec4(theme.background);
  const ImVec4 surface = gui::ConvertColorToImVec4(theme.surface);
  const ImVec4 fill = active ? tint : ImVec4(tint.x, tint.y, tint.z, 0.16f);
  const ImVec4 composite = active ? fill : gui::CompositeColor(fill, surface);
  gui::StyleColorGuard colors({
      {ImGuiCol_Button, active ? fill : surface},
      {ImGuiCol_ButtonHovered,
       ImVec4(tint.x, tint.y, tint.z, active ? 0.92f : 0.32f)},
      {ImGuiCol_ButtonActive, tint},
      {ImGuiCol_Border, ImVec4(tint.x, tint.y, tint.z, 0.65f)},
      {ImGuiCol_Text, gui::TextColorForFill(composite, text_primary, bg)},
  });
  gui::StyleVarGuard vars({
      {ImGuiStyleVar_FramePadding, ImVec2(em * 0.58f, em * 0.25f)},
      {ImGuiStyleVar_FrameRounding, em * 0.38f},
      {ImGuiStyleVar_FrameBorderSize, 1.0f},
  });
  return ImGui::Button(label);
}

void DrawPillBadge(const char* text, const ImVec4& accent, bool solid = false) {
  const float em = EmSize();
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  const ImVec4 text_primary = gui::ConvertColorToImVec4(theme.text_primary);
  const ImVec4 bg = gui::ConvertColorToImVec4(theme.background);
  const ImVec4 fill = solid ? ImVec4(accent.x, accent.y, accent.z, 0.92f)
                            : ImVec4(accent.x, accent.y, accent.z, 0.20f);
  const ImVec4 composite = gui::CompositeColor(fill, bg);
  const ImVec4 fg = gui::TextColorForFill(composite, text_primary, bg);

  const ImVec2 ts = ImGui::CalcTextSize(text, nullptr, true);
  const float pad_x = em * 0.50f;
  const float pad_y = em * 0.18f;
  const ImVec2 size(ts.x + pad_x * 2.0f, ts.y + pad_y * 2.0f);
  const ImVec2 p0 = ImGui::GetCursorScreenPos();
  ImGui::Dummy(size);
  if (ImGui::IsRectVisible(p0, ImVec2(p0.x + size.x, p0.y + size.y))) {
    ImDrawList* draw = ImGui::GetWindowDrawList();
    const float rounding = em * 0.45f;
    draw->AddRectFilled(p0, ImVec2(p0.x + size.x, p0.y + size.y),
                        ImGui::ColorConvertFloat4ToU32(fill), rounding);
    draw->AddRect(p0, ImVec2(p0.x + size.x, p0.y + size.y),
                  ImGui::ColorConvertFloat4ToU32(
                      ImVec4(accent.x, accent.y, accent.z, 0.65f)),
                  rounding, 1.0f);
    draw->AddText(ImVec2(p0.x + pad_x, p0.y + pad_y),
                  ImGui::ColorConvertFloat4ToU32(fg), text);
  }
}

ImVec4 PillColorForButtonType(gui::ButtonType type) {
  switch (type) {
    case gui::ButtonType::Success:
      return gui::GetSuccessColor();
    case gui::ButtonType::Warning:
      return gui::GetWarningColor();
    case gui::ButtonType::Error:
      return gui::GetErrorColor();
    case gui::ButtonType::Info:
      return gui::GetInfoColor();
    default:
      return gui::ConvertColorToImVec4(
          gui::ThemeManager::Get().GetCurrentTheme().text_secondary);
  }
}

ImVec2 MeasureTextAt(float font_px, const char* text) {
  return ImGui::GetFont()->CalcTextSizeA(font_px, FLT_MAX, 0.0f, text);
}

void DrawClippedText(ImDrawList* draw, float font_px, ImVec2 pos, ImU32 col,
                     const char* text, const ImVec4& clip_rect) {
  if (text == nullptr || text[0] == '\0') {
    return;
  }
  draw->AddText(nullptr, font_px, pos, col, text, nullptr, 0.0f, &clip_rect);
}

void DrawBezierArrow(ImDrawList* draw, ImVec2 p1, ImVec2 p2, ImU32 color,
                     float thickness, float zoom, bool dashed = false) {
  const float dx = std::max(18.0f * zoom, std::abs(p2.x - p1.x) * 0.42f);
  const ImVec2 cp1(p1.x + dx, p1.y);
  const ImVec2 cp2(p2.x - dx, p2.y);

  if (dashed) {
    constexpr int kSteps = 16;
    for (int i = 0; i < kSteps; i += 2) {
      const float t0 = static_cast<float>(i) / kSteps;
      const float t1 = static_cast<float>(i + 1) / kSteps;
      auto eval = [&](float t) {
        const float u = 1.0f - t;
        return ImVec2(u * u * u * p1.x + 3 * u * u * t * cp1.x +
                          3 * u * t * t * cp2.x + t * t * t * p2.x,
                      u * u * u * p1.y + 3 * u * u * t * cp1.y +
                          3 * u * t * t * cp2.y + t * t * t * p2.y);
      };
      draw->AddLine(eval(t0), eval(t1), color, thickness);
    }
  } else {
    draw->AddBezierCubic(p1, cp1, cp2, p2, color, thickness);
  }

  ImVec2 dir(p2.x - cp2.x, p2.y - cp2.y);
  const float len = std::hypot(dir.x, dir.y);
  if (len > 1e-3f) {
    dir.x /= len;
    dir.y /= len;
    const float sz = std::clamp(7.0f * zoom, 4.0f, 11.0f);
    const ImVec2 a1(p2.x - dir.x * sz + dir.y * sz * 0.45f,
                    p2.y - dir.y * sz - dir.x * sz * 0.45f);
    const ImVec2 a2(p2.x - dir.x * sz - dir.y * sz * 0.45f,
                    p2.y - dir.y * sz + dir.x * sz * 0.45f);
    draw->AddTriangleFilled(p2, a1, a2, color);
  }
}

}  // namespace

ItemProgressionPanel::~ItemProgressionPanel() {
  ReleaseIconTextures();
}

void ItemProgressionPanel::OnClose() {
  ReleaseIconTextures();
}

void ItemProgressionPanel::ReleaseIconTextures() {
  for (auto& [key, bmp] : icon_bitmaps_) {
    if (bmp) {
      gfx::Arena::Get().RetireBitmap(*bmp);
    }
  }
  icon_bitmaps_.clear();
}

ItemProgressionPanel::BoardTypography
ItemProgressionPanel::ComputeBoardTypography(float base_font_size, float zoom) {
  const float em = std::max(base_font_size, 10.0f);
  const float clamped_zoom = std::clamp(zoom, 0.72f, 1.45f);
  BoardTypography out;
  out.title_px = std::max(12.0f, em * 1.02f * clamped_zoom);
  out.body_px = std::max(11.0f, em * 0.92f * clamped_zoom);
  out.caption_px = std::max(10.0f, em * 0.80f * clamped_zoom);
  return out;
}

void ItemProgressionPanel::LoadFromDirectory(const std::filesystem::path& dir) {
  ReleaseIconTextures();
  board_dir_ = dir;
  initialized_ = true;
  rom_changes_.Invalidate();
  (void)LoadPlanningBoardSnapshot(board_dir_, &snapshot_);
  RebuildIconTextures();
  phase_zoom_ = 0.95f;
  phase_pan_ = ImVec2(16.0f, 16.0f);
  phase_fit_pending_ = false;
  ladder_zoom_ = 0.95f;
  ladder_pan_ = ImVec2(16.0f, 16.0f);
  ladder_fit_pending_ = false;
  story_zoom_ = 0.95f;
  story_pan_ = ImVec2(16.0f, 16.0f);
  story_fit_pending_ = false;
}

void ItemProgressionPanel::EnsureInitialized() {
  auto* project = ContentRegistry::Context::current_project();
  if (manifest_ == nullptr && project != nullptr) {
    if (auto* backend = ContentRegistry::Context::hack_workflow_backend()) {
      manifest_ = backend->ResolveManifest(project);
    } else if (project->hack_manifest.loaded()) {
      manifest_ = &project->hack_manifest;
    }
  }
  if (!initialized_) {
    initialized_ = true;
    board_dir_ = ResolvePlanningBoardDir(project);
    (void)LoadPlanningBoardSnapshot(board_dir_, &snapshot_);
    SyncWithLiveRom();
    RebuildIconTextures();
  } else {
    SyncWithLiveRom();
  }
}

bool ItemProgressionPanel::IsLiveRomActive() const {
  auto* rom = ContentRegistry::Context::rom();
  return rom != nullptr && rom->is_loaded() && snapshot_.rom_reconciled;
}

void ItemProgressionPanel::SyncWithLiveRom() {
  auto* rom = ContentRegistry::Context::rom();
  auto* game_data = ContentRegistry::Context::game_data();
  const bool rom_loaded = (rom != nullptr && rom->is_loaded());
  if (!rom_changes_.Changed(rom) && game_data == live_game_data_ptr_)
    return;

  live_game_data_ptr_ = game_data;

  if (!rom_loaded) {
    if (snapshot_.rom_reconciled || !snapshot_.rom_scan_error.empty()) {
      ReleaseIconTextures();
      (void)LoadPlanningBoardSnapshot(board_dir_, &snapshot_);
      RebuildIconTextures();
    }
    return;
  }

  std::unique_ptr<zelda3::Overworld> ow;
  if (game_data != nullptr) {
    ow = std::make_unique<zelda3::Overworld>(rom, game_data);
    if (!ow->Load(rom).ok()) {
      ow.reset();
    }
  }
  // Start from the board so rooms, markers and synthetic entries removed from
  // the ROM cannot survive a rescan.
  (void)LoadPlanningBoardSnapshot(board_dir_, &snapshot_);
  auto scan = ReconcilePlanningBoardWithRom(&snapshot_, rom, ow.get(),
                                            game_data, manifest_);
  if (!scan.ok()) {
    snapshot_.rom_scan_error = std::string(scan.status().message());
    return;
  }

  // Synthesize beat & chest progression rows cleanly if board_dir_ is absent
  if (snapshot_.beats.empty()) {
    const auto& canonical = core::CanonicalApothecaryBeats();
    for (size_t i = 0; i < canonical.size(); ++i) {
      TrackerBeat tb;
      tb.id = canonical[i].id;
      tb.act = (i < 3) ? 1 : ((i < 9) ? 2 : 3);
      tb.label = canonical[i].summary;
      tb.short_label = canonical[i].label;
      tb.index = static_cast<int>(i);
      snapshot_.beat_index_by_id[tb.id] = tb.index;
      snapshot_.beats.push_back(std::move(tb));
    }
  }
  if (snapshot_.entries.empty()) {
    for (const auto& room : snapshot_.rooms) {
      for (size_t ci = 0; ci < room.chests.size(); ++ci) {
        const auto& ch = room.chests[ci];
        TrackerEntry te;
        te.id = absl::StrFormat("rom_chest_%s_%zu", room.id, ci);
        te.name = ch.vanilla_name;
        te.short_name = ch.vanilla_name;
        te.act = 1;
        te.beat = "B01_INTRO";
        te.kind = "required";
        te.location = absl::StrFormat("Room $%s", room.id);
        te.receipt = ch.item;
        te.is_landed = true;
        te.rom_reconciled = true;
        te.rom_chest_room = room.id_int;
        snapshot_.entry_index_by_id[te.id] = snapshot_.entries.size();
        snapshot_.entries.push_back(std::move(te));
      }
    }
  }
}

void ItemProgressionPanel::RefreshFromBoard() {
  auto* project = ContentRegistry::Context::current_project();
  if (board_dir_.empty()) {
    board_dir_ = ResolvePlanningBoardDir(project);
  }
  ReleaseIconTextures();
  (void)LoadPlanningBoardSnapshot(board_dir_, &snapshot_);
  rom_changes_.Invalidate();
  SyncWithLiveRom();
  RebuildIconTextures();
  status_banner_ =
      snapshot_.rom_reconciled
          ? absl::StrFormat(
                "Live ROM reconciled %zu entries (%d chests matched)",
                snapshot_.entries.size(),
                snapshot_.rom_summary.tracker_items_reconciled)
          : (snapshot_.atlas_loaded
                 ? absl::StrFormat("Refreshed %zu entries across %zu beats",
                                   snapshot_.entries.size(),
                                   snapshot_.beats.size())
                 : "Board refreshed (atlas.json missing)");
}

void ItemProgressionPanel::RebuildIconTextures() {
  for (const auto& [key, uri] : snapshot_.icon_data_uris) {
    auto img_or = DecodeBase64PngDataUri(uri);
    if (!img_or.ok() || img_or->width <= 0 || img_or->height <= 0 ||
        img_or->rgba.empty()) {
      continue;
    }
    auto bmp = std::make_unique<gfx::Bitmap>();
    bmp->Create(img_or->width, img_or->height, 32, img_or->rgba);
    gfx::Arena::Get().QueueTextureCommand(
        gfx::Arena::TextureCommandType::CREATE, bmp.get());
    icon_bitmaps_[key] = std::move(bmp);
  }
}

void ItemProgressionPanel::SelectBeat(const std::string& beat_id) {
  selection_kind_ = SelectionKind::kBeat;
  selected_id_ = beat_id;
}

void ItemProgressionPanel::SelectItem(const std::string& item_id) {
  selection_kind_ = SelectionKind::kItem;
  selected_id_ = item_id;
}

void ItemProgressionPanel::ConsumeBridgeRequests() {
  auto req = OracleAtlasBridge::Get().ConsumeProgressionFocus(&bridge_serial_);
  if (!req.has_value()) {
    return;
  }
  if (!req->item_id.empty()) {
    SelectItem(req->item_id);
    active_view_ = ViewTab::kPhaseBeats;
  } else if (!req->beat_id.empty()) {
    SelectBeat(req->beat_id);
    active_view_ = ViewTab::kPhaseBeats;
  }
}

ImVec4 ItemProgressionPanel::ColorForKind(const std::string& kind) const {
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  if (kind == "required")
    return gui::ConvertColorToImVec4(theme.success);
  if (kind == "song")
    return gui::ConvertColorToImVec4(theme.info);
  if (kind == "optional_mini")
    return gui::ConvertColorToImVec4(theme.accent);
  if (kind == "optional")
    return gui::ConvertColorToImVec4(theme.warning);
  if (kind == "ring")
    return gui::ConvertColorToImVec4(theme.accent.ShiftHue(65.0f));
  if (kind == "magic")
    return gui::ConvertColorToImVec4(theme.info.ShiftHue(-35.0f));
  if (kind == "bottle")
    return gui::ConvertColorToImVec4(theme.error.ShiftHue(-15.0f));
  if (kind == "maple")
    return gui::ConvertColorToImVec4(theme.warning.ShiftHue(-18.0f));
  return gui::ConvertColorToImVec4(theme.text_secondary);
}

ImVec4 ItemProgressionPanel::ColorForAct(int act) const {
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  if (act == 1)
    return gui::ConvertColorToImVec4(theme.success);
  if (act == 2)
    return gui::ConvertColorToImVec4(theme.info);
  return gui::ConvertColorToImVec4(theme.warning);
}

bool ItemProgressionPanel::MatchesFilter(const TrackerEntry& e) const {
  switch (kind_filter_) {
    case KindFilter::kAll:
      break;
    case KindFilter::kRequired:
      if (e.kind != "required")
        return false;
      break;
    case KindFilter::kSong:
      if (e.kind != "song")
        return false;
      break;
    case KindFilter::kOptionalMini:
      if (e.kind != "optional_mini")
        return false;
      break;
    case KindFilter::kOptional:
      if (e.kind != "optional")
        return false;
      break;
    case KindFilter::kRing:
      if (e.kind != "ring")
        return false;
      break;
    case KindFilter::kMagic:
      if (e.kind != "magic")
        return false;
      break;
    case KindFilter::kBottle:
      if (e.kind != "bottle")
        return false;
      break;
    case KindFilter::kMaple:
      if (e.kind != "maple")
        return false;
      break;
    case KindFilter::kOpenOnly:
      if (!e.is_open)
        return false;
      break;
    case KindFilter::kLandedOnly:
      if (!e.is_landed)
        return false;
      break;
  }
  if (search_query_.empty()) {
    return true;
  }
  return ContainsFold(e.name, search_query_) ||
         ContainsFold(e.id, search_query_) ||
         ContainsFold(e.location, search_query_) ||
         ContainsFold(e.receipt, search_query_) ||
         ContainsFold(e.sram, search_query_) ||
         ContainsFold(e.note, search_query_) ||
         ContainsFold(e.beat, search_query_);
}

void ItemProgressionPanel::DrawIconOrGlyph(ImDrawList* draw,
                                           const std::string& icon_key,
                                           ImVec2 min, ImVec2 max,
                                           ImU32 fallback_color) const {
  auto it = icon_bitmaps_.find(icon_key);
  if (it != icon_bitmaps_.end() && it->second &&
      it->second->texture() != nullptr) {
    draw->AddImage((ImTextureID)(intptr_t)it->second->texture(), min, max);
    return;
  }
  const char* glyph = "?";
  if (icon_key == "MAGIC_HALF")
    glyph = "1/2";
  else if (icon_key == "MAGIC_QUARTER")
    glyph = "1/4";
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  const float box_h = std::max(1.0f, max.y - min.y);
  const float glyph_fs = std::clamp(box_h * 0.62f, 9.0f, EmSize());
  draw->AddRectFilled(min, max, fallback_color, std::max(2.0f, box_h * 0.15f));
  const ImVec2 ts = MeasureTextAt(glyph_fs, glyph);
  const ImVec2 pos(min.x + (max.x - min.x - ts.x) * 0.5f,
                   min.y + (box_h - ts.y) * 0.5f);
  DrawClippedText(draw, glyph_fs, pos,
                  ToU32(gui::ConvertColorToImVec4(theme.text_primary)), glyph,
                  ImVec4(min.x, min.y, max.x, max.y));
}

void ItemProgressionPanel::DrawInlineIcon(const std::string& icon_key,
                                          float size_px) const {
  auto it = icon_bitmaps_.find(icon_key);
  if (it != icon_bitmaps_.end() && it->second &&
      it->second->texture() != nullptr) {
    ImGui::Image((ImTextureID)(intptr_t)it->second->texture(),
                 ImVec2(size_px, size_px));
    return;
  }
  if (icon_key == "MAGIC_HALF") {
    ImGui::TextUnformatted("[1/2]");
  } else if (icon_key == "MAGIC_QUARTER") {
    ImGui::TextUnformatted("[1/4]");
  } else {
    ImGui::TextDisabled("[*]");
  }
}

void ItemProgressionPanel::Draw(bool* /*p_open*/) {
  EnsureInitialized();
  ConsumeBridgeRequests();

  if (!snapshot_.board_dir_exists && !snapshot_.rom_reconciled) {
    DrawToolbar();
    ImGui::Separator();
    gui::DrawEmptyState(
        {ICON_MD_TIMELINE, "Planning Board Not Found",
         "Open a Zelda ROM for live progression inspection or set "
         "ORACLE_PLANNING_BOARD_DIR to load atlas.json and world_life.json.",
         "Retry Lookup", [this]() {
           initialized_ = false;
           EnsureInitialized();
         }});
    return;
  }

  DrawToolbar();
  ImGui::Separator();

  if (show_open_calls_) {
    DrawOpenCallsDrawer();
    ImGui::Separator();
  }

  const float em = EmSize();
  const bool has_inspector = selection_kind_ != SelectionKind::kNone;
  const float avail_h = ImGui::GetContentRegionAvail().y;
  const float inspector_h =
      has_inspector ? std::clamp(avail_h * 0.30f, em * 11.0f, em * 18.0f)
                    : 0.0f;
  const float main_h = std::max(
      em * 10.0f, avail_h - inspector_h -
                      (has_inspector ? ImGui::GetStyle().ItemSpacing.y : 0.0f));

  if (ImGui::BeginChild(
          "##prog_main_area", ImVec2(0.0f, main_h), false,
          ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse)) {
    switch (active_view_) {
      case ViewTab::kPhaseBeats:
        DrawPhaseBeatsView();
        break;
      case ViewTab::kLanes:
        DrawLanesView();
        break;
      case ViewTab::kLadders:
        DrawLaddersView();
        break;
      case ViewTab::kStoryGraph:
        DrawStoryGraphView();
        break;
      case ViewTab::kTable:
        DrawTableView();
        break;
      case ViewTab::kQuestsAndTrading:
        DrawQuestsAndTradingView();
        break;
      case ViewTab::kUses:
        DrawUsesView();
        break;
      case ViewTab::kFocus:
        DrawFocusView();
        break;
      case ViewTab::kUpdates:
        DrawUpdatesView();
        break;
    }
  }
  ImGui::EndChild();

  if (has_inspector) {
    ImGui::Separator();
    const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
    gui::StyleColorGuard insp_col(
        {{ImGuiCol_ChildBg, gui::ConvertColorToImVec4(theme.surface)},
         {ImGuiCol_Border, gui::ConvertColorToImVec4(theme.border)}});
    gui::StyleVarGuard insp_var(
        {{ImGuiStyleVar_ChildRounding, em * 0.40f},
         {ImGuiStyleVar_WindowPadding, ImVec2(em * 0.70f, em * 0.55f)}});
    if (ImGui::BeginChild("##prog_inspector", ImVec2(0.0f, inspector_h),
                          ImGuiChildFlags_Borders)) {
      DrawDetailInspector();
    }
    ImGui::EndChild();
  }
}

void ItemProgressionPanel::DrawWorkflowMenuPopup() {
  if (!ImGui::BeginPopup("##prog_panels_popup")) {
    return;
  }
  struct NavEntry {
    const char* icon;
    const char* label;
    const char* id;
  };
  static constexpr NavEntry kEntries[] = {
      {ICON_MD_ASSIGNMENT, "Plan Overview", "planning.overview"},
      {ICON_MD_ROUTE, "Route", "planning.route"},
      {ICON_MD_PUBLIC, "World Atlas", "oracle.world_atlas"},
      {ICON_MD_SCIENCE, "Apothecary", "oracle.apothecary"},
      {ICON_MD_ACCOUNT_TREE, "Story Event Graph", "oracle.story_event_graph"},
      {ICON_MD_DASHBOARD, "Progression State", "oracle.progression_dashboard"},
      {ICON_MD_VERIFIED, "Hack Validation", "oracle.validation"},
      {ICON_MD_VIEW_MODULE, "Menu Inspector", "oracle.menu_inspector"},
      {ICON_MD_STICKY_NOTE_2, "Annotations", "oracle.annotations"},
      {ICON_MD_COLLECTIONS_BOOKMARK, "Sheet Browser",
       "graphics.sheet_browser_v2"},
      {ICON_MD_COLLECTIONS, "Project Assets", "graphics.project_assets"},
  };
  for (const auto& e : kEntries) {
    if (ImGui::MenuItem(absl::StrFormat("%s %s", e.icon, e.label).c_str())) {
      if (std::string_view(e.id) == "oracle.world_atlas" &&
          selection_kind_ == SelectionKind::kBeat && !selected_id_.empty()) {
        OracleAtlasBridge::Get().FocusBeat(selected_id_);
      } else if (std::string_view(e.id) == "graphics.sheet_browser_v2") {
        RequestCatalogTileBrowserFocus({});
      }
      OpenWorkflowPanel(e.id);
    }
  }
  ImGui::EndPopup();
}

void ItemProgressionPanel::DrawOptionsPopup() {
  if (!ImGui::BeginPopup("##prog_options_popup")) {
    return;
  }
  ImGui::Checkbox("Hover details (Alt)##ItemProgHover", &show_hover_details_);
  ImGui::Checkbox("Early ghost indicators", &show_early_ghosts_);
  ImGui::Checkbox("Show kind filter bar", &show_kind_chips_);
  ImGui::EndPopup();
}

void ItemProgressionPanel::DrawKindChipsRow() {
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  const ImVec4 accent_col = gui::ConvertColorToImVec4(theme.accent);
  struct FilterChipDef {
    KindFilter filter;
    const char* label;
    const char* kind_key;
  };
  static constexpr FilterChipDef kChips[] = {
      {KindFilter::kAll, "All", ""},
      {KindFilter::kRequired, "Required", "required"},
      {KindFilter::kSong, "Songs", "song"},
      {KindFilter::kOptionalMini, "Mini", "optional_mini"},
      {KindFilter::kOptional, "Quests", "optional"},
      {KindFilter::kRing, "Rings", "ring"},
      {KindFilter::kMagic, "Magic", "magic"},
      {KindFilter::kBottle, "Bottles", "bottle"},
      {KindFilter::kMaple, "Maple", "maple"},
      {KindFilter::kOpenOnly, "OPEN", ""},
      {KindFilter::kLandedOnly, "Landed", ""},
  };
  for (size_t i = 0; i < std::size(kChips); ++i) {
    if (i > 0) {
      SameLineIfFits(ButtonWidth(kChips[i].label));
    }
    const bool selected = kind_filter_ == kChips[i].filter;
    const ImVec4 col =
        kChips[i].kind_key[0] != '\0'
            ? ColorForKind(kChips[i].kind_key)
            : (kChips[i].filter == KindFilter::kOpenOnly
                   ? gui::ConvertColorToImVec4(theme.warning)
                   : (kChips[i].filter == KindFilter::kLandedOnly
                          ? gui::ConvertColorToImVec4(theme.success)
                          : accent_col));
    if (ChipButton(kChips[i].label, selected, col)) {
      kind_filter_ = kChips[i].filter;
    }
  }
}

void ItemProgressionPanel::DrawToolbar() {
  const float em = EmSize();
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  const ImVec4 accent_col = gui::ConvertColorToImVec4(theme.accent);
  const ImVec4 surface_col = gui::ConvertColorToImVec4(theme.surface);

  if (!snapshot_.rom_scan_error.empty()) {
    gui::StatusBadge("ROM scan failed", gui::ButtonType::Warning);
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip("%s", snapshot_.rom_scan_error.c_str());
  } else if (IsLiveRomActive()) {
    gui::StatusBadge("Live ROM", gui::ButtonType::Success);
  } else {
    gui::StatusBadge("Board Cache", snapshot_.board_dir_exists
                                        ? gui::ButtonType::Info
                                        : gui::ButtonType::Warning);
  }
  ImGui::SameLine();

  // Row 1: View tabs + utility actions (wrapping cleanly)
  struct TabDef {
    ViewTab tab;
    const char* label;
  };
  static constexpr TabDef kTabs[] = {
      {ViewTab::kPhaseBeats, "Phase Beats"},
      {ViewTab::kLanes, "Lanes"},
      {ViewTab::kLadders, "Ladders"},
      {ViewTab::kStoryGraph, "Story Graph"},
      {ViewTab::kTable, "Table"},
      {ViewTab::kQuestsAndTrading, "Quests"},
      {ViewTab::kUses, "Uses"},
      {ViewTab::kFocus, "Focus"},
      {ViewTab::kUpdates, "Updates"},
  };
  for (size_t i = 0; i < std::size(kTabs); ++i) {
    std::string label = kTabs[i].label;
    if (kTabs[i].tab == ViewTab::kUpdates && !snapshot_.updates.empty()) {
      label = absl::StrFormat("Updates (%zu)", snapshot_.updates.size());
    }
    if (i > 0) {
      SameLineIfFits(ButtonWidth(label.c_str()));
    }
    const bool active = active_view_ == kTabs[i].tab;
    if (ChipButton(label.c_str(), active, active ? accent_col : surface_col)) {
      active_view_ = kTabs[i].tab;
    }
  }

  const std::string open_calls_lbl =
      absl::StrFormat("Calls (%zu)", snapshot_.open_calls.size());
  SameLineIfFits(ButtonWidth(open_calls_lbl.c_str()));
  if (ChipButton(open_calls_lbl.c_str(), show_open_calls_,
                 show_open_calls_ ? gui::GetWarningColor() : surface_col)) {
    show_open_calls_ = !show_open_calls_;
  }

  SameLineIfFits(ImGui::GetFrameHeight());
  if (gui::CenteredIconButton(ICON_MD_REFRESH "##ProgRefresh",
                              ImGui::GetFrameHeight())) {
    RefreshFromBoard();
  }
  if (ImGui::IsItemHovered()) {
    ImGui::SetTooltip("Refresh from Planning Board");
  }

  SameLineIfFits(ButtonWidth(ICON_MD_APPS " Panels"));
  if (CompactButton(ICON_MD_APPS " Panels##ProgPanels")) {
    ImGui::OpenPopup("##prog_panels_popup");
  }
  DrawWorkflowMenuPopup();

  SameLineIfFits(ButtonWidth(ICON_MD_TUNE " Options"));
  if (CompactButton(ICON_MD_TUNE " Options##ProgOptions")) {
    ImGui::OpenPopup("##prog_options_popup");
  }
  DrawOptionsPopup();

  // Row 2: Search + compact kind filter + camera zoom
  const float search_w =
      std::min(std::max(em * 9.0f, ImGui::GetContentRegionAvail().x * 0.34f),
               em * 15.0f);
  ImGui::SetNextItemWidth(search_w);
  ImGui::InputTextWithHint("##prog_q", "Search items, rooms, updates...",
                           &search_query_);
  if (!search_query_.empty()) {
    SameLineIfFits(ImGui::GetFrameHeight());
    if (gui::CenteredIconButton(ICON_MD_CLEAR "##clear_prog_q",
                                ImGui::GetFrameHeight())) {
      search_query_.clear();
    }
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip("Clear progression search filter");
    }
  }

  if (active_view_ != ViewTab::kUpdates &&
      active_view_ != ViewTab::kQuestsAndTrading) {
    struct KindOpt {
      KindFilter filter;
      const char* label;
    };
    static constexpr KindOpt kKindOpts[] = {
        {KindFilter::kAll, "Kind: All"},
        {KindFilter::kRequired, "Kind: Required"},
        {KindFilter::kSong, "Kind: Songs"},
        {KindFilter::kOptionalMini, "Kind: Mini-Dungeon"},
        {KindFilter::kOptional, "Kind: Side Quest"},
        {KindFilter::kRing, "Kind: Rings"},
        {KindFilter::kMagic, "Kind: Magic"},
        {KindFilter::kBottle, "Kind: Bottles"},
        {KindFilter::kMaple, "Kind: Maple Event"},
        {KindFilter::kOpenOnly, "Status: OPEN"},
        {KindFilter::kLandedOnly, "Status: Landed"},
    };
    const char* cur_kind_lbl = "Kind: All";
    for (const auto& opt : kKindOpts) {
      if (opt.filter == kind_filter_) {
        cur_kind_lbl = opt.label;
        break;
      }
    }
    const float combo_w =
        std::min(ImGui::GetContentRegionAvail().x, em * 11.5f);
    SameLineIfFits(combo_w);
    ImGui::SetNextItemWidth(combo_w);
    if (ImGui::BeginCombo("##prog_kind_combo", cur_kind_lbl)) {
      for (const auto& opt : kKindOpts) {
        if (ImGui::Selectable(opt.label, kind_filter_ == opt.filter)) {
          kind_filter_ = opt.filter;
        }
      }
      ImGui::EndCombo();
    }

    SameLineIfFits(ButtonWidth("OPEN"));
    if (ChipButton("OPEN##QuickOpen", kind_filter_ == KindFilter::kOpenOnly,
                   gui::GetWarningColor())) {
      kind_filter_ = (kind_filter_ == KindFilter::kOpenOnly)
                         ? KindFilter::kAll
                         : KindFilter::kOpenOnly;
    }
    SameLineIfFits(ButtonWidth("Landed"));
    if (ChipButton("Landed##QuickLanded",
                   kind_filter_ == KindFilter::kLandedOnly,
                   gui::GetSuccessColor())) {
      kind_filter_ = (kind_filter_ == KindFilter::kLandedOnly)
                         ? KindFilter::kAll
                         : KindFilter::kLandedOnly;
    }
  }

  if (active_view_ == ViewTab::kPhaseBeats ||
      active_view_ == ViewTab::kLadders ||
      active_view_ == ViewTab::kStoryGraph) {
    float* zoom_ptr = &phase_zoom_;
    ImVec2* pan_ptr = &phase_pan_;
    bool* fit_ptr = &phase_fit_pending_;
    if (active_view_ == ViewTab::kLadders) {
      zoom_ptr = &ladder_zoom_;
      pan_ptr = &ladder_pan_;
      fit_ptr = &ladder_fit_pending_;
    } else if (active_view_ == ViewTab::kStoryGraph) {
      zoom_ptr = &story_zoom_;
      pan_ptr = &story_pan_;
      fit_ptr = &story_fit_pending_;
    }
    SameLineIfFits(ButtonWidth("-") + ButtonWidth("100%") + ButtonWidth("+") +
                   ButtonWidth("Fit All") + em * 2.0f);
    if (CompactButton("-##prog_zout")) {
      *zoom_ptr = std::clamp(*zoom_ptr * 0.85f, 0.25f, 2.5f);
    }
    ImGui::SameLine(0.0f, em * 0.25f);
    const std::string pct_lbl =
        absl::StrFormat("%.0f%%##prog_z100", *zoom_ptr * 100.0f);
    if (CompactButton(pct_lbl.c_str())) {
      *zoom_ptr = 1.0f;
      *pan_ptr = ImVec2(em, em);
    }
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip("Reset to 100%% readable view");
    }
    ImGui::SameLine(0.0f, em * 0.25f);
    if (CompactButton("+##prog_zin")) {
      *zoom_ptr = std::clamp(*zoom_ptr * 1.15f, 0.25f, 2.5f);
    }
    ImGui::SameLine(0.0f, em * 0.35f);
    if (CompactButton("Fit All##prog_zfit")) {
      *fit_ptr = true;
    }
  }

  if (!status_banner_.empty()) {
    SameLineIfFits(ImGui::CalcTextSize(status_banner_.c_str()).x);
    ImGui::TextDisabled("%s", status_banner_.c_str());
  }

  if (show_kind_chips_ && active_view_ != ViewTab::kUpdates &&
      active_view_ != ViewTab::kQuestsAndTrading) {
    DrawKindChipsRow();
  }
}

void ItemProgressionPanel::HandleCanvasPanZoom(const char* canvas_id,
                                               ImVec2 canvas_pos,
                                               ImVec2 canvas_size,
                                               float content_w, float content_h,
                                               float& zoom, ImVec2& pan,
                                               bool* fit_requested) {
  if (fit_requested != nullptr && *fit_requested && canvas_size.x > 20.0f &&
      canvas_size.y > 20.0f && content_w > 1.0f && content_h > 1.0f) {
    ComputeFitZoomAndPan(ImVec2(0.0f, 0.0f), ImVec2(content_w, content_h),
                         canvas_size, &zoom, &pan, 0.96f, 0.22f, 1.8f);
    *fit_requested = false;
  }

  ImGui::SetCursorScreenPos(canvas_pos);
  ImGui::InvisibleButton(canvas_id, canvas_size,
                         ImGuiButtonFlags_MouseButtonLeft |
                             ImGuiButtonFlags_MouseButtonMiddle |
                             ImGuiButtonFlags_MouseButtonRight);

  const bool hovered = ImGui::IsItemHovered();
  const bool active = ImGui::IsItemActive();

  if (hovered) {
    const float wheel = ImGui::GetIO().MouseWheel;
    if (wheel != 0.0f) {
      const float next_zoom =
          std::clamp(zoom * std::pow(1.12f, wheel), 0.22f, 2.5f);
      const ImVec2 mouse_rel(ImGui::GetIO().MousePos.x - canvas_pos.x,
                             ImGui::GetIO().MousePos.y - canvas_pos.y);
      pan = ComputeZoomToCursorPan(zoom, pan, mouse_rel, next_zoom);
      zoom = next_zoom;
    }
  }
  if (active && (ImGui::IsMouseDragging(ImGuiMouseButton_Middle, 2.0f) ||
                 ImGui::IsMouseDragging(ImGuiMouseButton_Right, 2.0f) ||
                 ImGui::IsMouseDragging(ImGuiMouseButton_Left, 6.0f))) {
    const ImVec2 delta = ImGui::GetIO().MouseDelta;
    pan.x += delta.x;
    pan.y += delta.y;
  }
}

void ItemProgressionPanel::DrawPhaseBeatsView() {
  if (snapshot_.beats.empty()) {
    ImGui::TextDisabled("No beats loaded from atlas.json.");
    return;
  }

  const float em = EmSize();
  const BeatPhaseGraphLayout layout = ComputeBeatPhaseGraphLayout(
      snapshot_, em * 17.5f, em * 1.4f, em * 3.8f, em * 0.50f, em * 5.4f);

  const ImVec2 canvas_pos = ImGui::GetCursorScreenPos();
  const ImVec2 canvas_size = ImGui::GetContentRegionAvail();
  if (canvas_size.x < em * 3.0f || canvas_size.y < em * 3.0f)
    return;

  HandleCanvasPanZoom("##phase_beats_canvas", canvas_pos, canvas_size,
                      layout.total_width, layout.total_height, phase_zoom_,
                      phase_pan_, &phase_fit_pending_);

  const bool canvas_hovered = ImGui::IsItemHovered();
  const bool left_click_release =
      canvas_hovered && ImGui::IsMouseReleased(ImGuiMouseButton_Left) &&
      !ImGui::IsMouseDragging(ImGuiMouseButton_Left, 4.0f);
  const ImVec2 mouse = ImGui::GetIO().MousePos;

  auto to_screen = [&](float wx, float wy) -> ImVec2 {
    return ImVec2(canvas_pos.x + phase_pan_.x + wx * phase_zoom_,
                  canvas_pos.y + phase_pan_.y + wy * phase_zoom_);
  };

  ImDrawList* draw = ImGui::GetWindowDrawList();
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  const ImVec4 text_primary = gui::ConvertColorToImVec4(theme.text_primary);
  const ImVec4 text_secondary = gui::ConvertColorToImVec4(theme.text_secondary);
  const ImVec4 surface_col = gui::ConvertColorToImVec4(theme.surface);
  const ImVec4 border_col = gui::ConvertColorToImVec4(theme.border);
  const BoardTypography typo = ComputeBoardTypography(em, phase_zoom_);

  draw->PushClipRect(
      canvas_pos,
      ImVec2(canvas_pos.x + canvas_size.x, canvas_pos.y + canvas_size.y), true);

  draw->AddRectFilled(
      canvas_pos,
      ImVec2(canvas_pos.x + canvas_size.x, canvas_pos.y + canvas_size.y),
      ToU32(gui::ConvertColorToImVec4(theme.background)));

  const TrackerEntry* sel_entry = (selection_kind_ == SelectionKind::kItem)
                                      ? snapshot_.FindEntry(selected_id_)
                                      : nullptr;
  const int sel_beat_idx =
      (selection_kind_ == SelectionKind::kBeat)
          ? (snapshot_.beat_index_by_id.contains(selected_id_)
                 ? snapshot_.beat_index_by_id.at(selected_id_)
                 : -1)
          : -1;

  // Act banners
  for (const auto& act : layout.acts) {
    const ImVec2 p0 = to_screen(act.rect.x, act.rect.y);
    const ImVec2 p1 =
        to_screen(act.rect.x + act.rect.w, act.rect.y + act.rect.h);
    const ImVec4 ac = ColorForAct(act.act);
    draw->AddRectFilled(p0, p1, ToU32(WithAlpha(ac, 0.16f)), em * 0.45f);
    draw->AddRect(p0, p1, ToU32(WithAlpha(ac, 0.7f)), em * 0.45f, 1.5f);
    const std::string title = absl::StrCat(act.name, " — ", act.subtitle);
    const float pad_x = em * 0.6f;
    const float text_y =
        p0.y + std::max(2.0f, (p1.y - p0.y - typo.title_px) * 0.5f);
    DrawClippedText(draw, typo.title_px, ImVec2(p0.x + pad_x, text_y),
                    ToU32(text_primary), title.c_str(),
                    ImVec4(p0.x, p0.y, p1.x - pad_x, p1.y));
  }

  // Beat columns and headers
  for (const auto& col : layout.beats) {
    const auto& beat = snapshot_.beats[static_cast<size_t>(col.beat_index)];
    const ImVec2 c0 = to_screen(col.column_rect.x, col.column_rect.y);
    const ImVec2 c1 = to_screen(col.column_rect.x + col.column_rect.w,
                                col.column_rect.y + col.column_rect.h);
    const bool is_beat_hl = (col.beat_index == sel_beat_idx);
    const bool in_item_window =
        (sel_entry != nullptr &&
         sel_entry->earliest_index < sel_entry->beat_index &&
         col.beat_index >= sel_entry->earliest_index &&
         col.beat_index <= sel_entry->beat_index);
    const ImVec4 act_col = ColorForAct(col.act);
    const ImVec4 bg =
        is_beat_hl
            ? WithAlpha(act_col, 0.18f)
            : (in_item_window ? WithAlpha(ColorForKind(sel_entry->kind), 0.14f)
                              : WithAlpha(surface_col, 0.55f));
    draw->AddRectFilled(c0, c1, ToU32(bg), em * 0.45f);
    draw->AddRect(c0, c1,
                  ToU32(is_beat_hl || in_item_window ? WithAlpha(act_col, 0.9f)
                                                     : border_col),
                  em * 0.45f, is_beat_hl ? 2.2f : 1.0f);

    // Header
    const ImVec2 h0 = to_screen(col.header_rect.x, col.header_rect.y);
    const ImVec2 h1 = to_screen(col.header_rect.x + col.header_rect.w,
                                col.header_rect.y + col.header_rect.h);
    draw->AddRectFilled(h0, h1, ToU32(WithAlpha(act_col, 0.22f)), em * 0.45f);
    draw->AddLine(ImVec2(h0.x, h1.y), ImVec2(h1.x, h1.y),
                  ToU32(WithAlpha(act_col, 0.65f)), 1.5f);

    const float pad_x = em * 0.50f;
    const float pad_y = em * 0.35f;
    const ImVec4 hdr_clip(h0.x, h0.y, h1.x - pad_x, h1.y - 2.0f);
    float cur_y = h0.y + pad_y;
    DrawClippedText(draw, typo.title_px, ImVec2(h0.x + pad_x, cur_y),
                    ToU32(act_col), beat.short_label.c_str(), hdr_clip);
    cur_y +=
        MeasureTextAt(typo.title_px, beat.short_label.c_str()).y + em * 0.15f;
    if (cur_y + typo.body_px * 0.7f <= h1.y) {
      DrawClippedText(draw, typo.body_px, ImVec2(h0.x + pad_x, cur_y),
                      ToU32(text_primary), beat.label.c_str(), hdr_clip);
      cur_y += MeasureTextAt(typo.body_px, beat.label.c_str()).y + em * 0.12f;
    }
    if (!beat.needs.empty() && cur_y + typo.caption_px * 0.7f <= h1.y) {
      const std::string needs = "needs: " + beat.needs;
      DrawClippedText(draw, typo.caption_px, ImVec2(h0.x + pad_x, cur_y),
                      ToU32(text_secondary), needs.c_str(), hdr_clip);
    }

    if (left_click_release && mouse.x >= h0.x && mouse.x <= h1.x &&
        mouse.y >= h0.y && mouse.y <= h1.y) {
      SelectBeat(beat.id);
    }
  }

  // Beat prerequisite edges (NEEDS)
  for (const auto& edge : layout.edges) {
    const ImVec2 p1 = to_screen(edge.from_pos.x, edge.from_pos.y);
    const ImVec2 p2 = to_screen(edge.to_pos.x, edge.to_pos.y);
    const bool lit = (edge.from_beat_index == sel_beat_idx ||
                      edge.to_beat_index == sel_beat_idx);
    const ImU32 ecol = ToU32(WithAlpha(
        gui::ConvertColorToImVec4(lit ? theme.accent : theme.text_secondary),
        lit ? 0.92f : 0.45f));
    DrawBezierArrow(draw, p1, p2, ecol, lit ? 2.2f : 1.3f, phase_zoom_, false);
  }

  // Maple Story Events band
  if (layout.event_band_h > 0.0f) {
    const ImVec2 e0 =
        to_screen(layout.beats.front().column_rect.x, layout.event_band_y);
    const ImVec2 e1 = to_screen(
        layout.beats.back().column_rect.x + layout.beats.back().column_rect.w,
        layout.event_band_y + layout.event_band_h);
    draw->AddRectFilled(e0, e1, ToU32(WithAlpha(surface_col, 0.45f)),
                        em * 0.45f);
    draw->AddRect(e0, e1, ToU32(border_col), em * 0.45f);
    DrawClippedText(draw, typo.body_px,
                    ImVec2(e0.x + em * 0.6f, e0.y + em * 0.35f),
                    ToU32(ColorForKind("maple")),
                    "MAPLE STORY EVENTS (ambushes, not inventory)",
                    ImVec4(e0.x, e0.y, e1.x - em * 0.5f, e1.y));
  }

  // Collect card centers for ladder Bezier arcs when an item is selected
  std::unordered_map<std::string, RectF> screen_card_rects;
  std::unordered_set<std::string> ladder_peers;
  if (sel_entry != nullptr) {
    for (const auto& g : snapshot_.upgrade_groups) {
      if (g.chains.empty())
        continue;
      if (std::find(g.ids.begin(), g.ids.end(), sel_entry->id) != g.ids.end()) {
        for (const auto& id : g.ids)
          ladder_peers.insert(id);
      }
    }
  }

  // Draw item & event cards
  const TrackerEntry* hovered_entry = nullptr;
  auto draw_card = [&](const BeatCardLayout& card) {
    const TrackerEntry* e = snapshot_.FindEntry(card.entry_id);
    if (e == nullptr)
      return;
    const ImVec2 p0 = to_screen(card.rect.x, card.rect.y);
    const ImVec2 p1 =
        to_screen(card.rect.x + card.rect.w, card.rect.y + card.rect.h);
    screen_card_rects[e->id] = RectF{p0.x, p0.y, p1.x - p0.x, p1.y - p0.y};

    const bool matches = MatchesFilter(*e);
    const bool is_sel =
        (selection_kind_ == SelectionKind::kItem && selected_id_ == e->id);
    const bool is_peer = ladder_peers.contains(e->id);
    const bool beat_reachable =
        (sel_beat_idx >= 0 && e->earliest_index <= sel_beat_idx &&
         e->beat_index >= sel_beat_idx);
    const bool dim = !matches || (sel_beat_idx >= 0 && !beat_reachable) ||
                     (sel_entry != nullptr && !is_sel && !is_peer);

    const ImVec4 kc = ColorForKind(e->kind);
    const float alpha = dim ? 0.25f : (is_sel ? 0.42f : 0.20f);
    draw->AddRectFilled(p0, p1, ToU32(WithAlpha(kc, alpha)), em * 0.35f);
    draw->AddRectFilled(
        p0, ImVec2(p0.x + std::max(3.0f, em * 0.30f * phase_zoom_), p1.y),
        ToU32(WithAlpha(kc, dim ? 0.35f : 0.95f)), 2.0f);
    draw->AddRect(
        p0, p1,
        ToU32(is_sel ? gui::ConvertColorToImVec4(theme.selection_primary)
                     : WithAlpha(kc, dim ? 0.30f : 0.75f)),
        em * 0.35f, is_sel ? 2.2f : 1.0f);

    const float card_h_px = p1.y - p0.y;
    const float pad_x = em * 0.45f;
    const float icon_sz =
        std::clamp(em * 1.55f * phase_zoom_, em * 0.85f,
                   std::max(em * 0.85f, card_h_px - em * 0.4f));
    const ImVec2 ic0(p0.x + pad_x + 2.0f, p0.y + (card_h_px - icon_sz) * 0.5f);
    DrawIconOrGlyph(draw, e->icon, ic0,
                    ImVec2(ic0.x + icon_sz, ic0.y + icon_sz),
                    ToU32(WithAlpha(kc, 0.85f)));

    const float tx = ic0.x + icon_sz + em * 0.42f;
    const ImVec4 card_clip(tx, p0.y + 1.0f, p1.x - pad_x * 0.7f, p1.y - 1.0f);
    const float title_h = MeasureTextAt(typo.body_px, e->short_name.c_str()).y;
    if (card_clip.z > card_clip.x + em && card_h_px >= title_h * 0.85f) {
      std::string sub;
      if (show_early_ghosts_ && e->earliest_index < e->beat_index &&
          static_cast<size_t>(e->earliest_index) < snapshot_.beats.size()) {
        sub = absl::StrCat(
            "<- ",
            snapshot_.beats[static_cast<size_t>(e->earliest_index)].short_label,
            "  ");
      }
      if (e->is_open)
        absl::StrAppend(&sub, "OPEN");
      else if (e->is_landed)
        absl::StrAppend(&sub, "LANDED");

      const float sub_h =
          !sub.empty() ? MeasureTextAt(typo.caption_px, sub.c_str()).y : 0.0f;
      const bool show_sub =
          !sub.empty() && card_h_px >= title_h + sub_h + em * 0.35f;
      const float block_h = show_sub ? (title_h + em * 0.12f + sub_h) : title_h;
      const float title_y = p0.y + std::max(2.0f, (card_h_px - block_h) * 0.5f);

      DrawClippedText(draw, typo.body_px, ImVec2(tx, title_y),
                      ToU32(WithAlpha(text_primary, dim ? 0.45f : 1.0f)),
                      e->short_name.c_str(), card_clip);
      if (show_sub) {
        const ImVec4 sub_col =
            e->is_open
                ? gui::ConvertColorToImVec4(theme.warning)
                : (e->is_landed ? gui::ConvertColorToImVec4(theme.success)
                                : text_secondary);
        DrawClippedText(draw, typo.caption_px,
                        ImVec2(tx, title_y + title_h + em * 0.12f),
                        ToU32(WithAlpha(sub_col, dim ? 0.45f : 0.95f)),
                        sub.c_str(), card_clip);
      }
    }

    if (canvas_hovered && mouse.x >= p0.x && mouse.x <= p1.x &&
        mouse.y >= p0.y && mouse.y <= p1.y) {
      hovered_entry = e;
      if (left_click_release) {
        if (is_sel) {
          selection_kind_ = SelectionKind::kNone;
          selected_id_.clear();
        } else {
          SelectItem(e->id);
        }
      }
    }
  };

  for (const auto& col : layout.beats) {
    for (const auto& card : col.items)
      draw_card(card);
    for (const auto& card : col.events)
      draw_card(card);
  }

  // Upgrade ladder Bezier arcs for selected item
  if (sel_entry != nullptr) {
    for (const auto& g : snapshot_.upgrade_groups) {
      if (g.chains.empty())
        continue;
      if (std::find(g.ids.begin(), g.ids.end(), sel_entry->id) == g.ids.end()) {
        continue;
      }
      const ImU32 arc_col = ToU32(WithAlpha(ColorForKind(g.kind), 0.92f));
      for (const auto& chain : g.chains) {
        for (size_t i = 0; i + 1 < chain.size(); ++i) {
          auto it_a = screen_card_rects.find(chain[i]);
          auto it_b = screen_card_rects.find(chain[i + 1]);
          if (it_a == screen_card_rects.end() ||
              it_b == screen_card_rects.end()) {
            continue;
          }
          const RectF& ra = it_a->second;
          const RectF& rb = it_b->second;
          DrawBezierArrow(draw, ImVec2(ra.x + ra.w, ra.y + ra.h * 0.5f),
                          ImVec2(rb.x, rb.y + rb.h * 0.5f), arc_col, 2.2f,
                          phase_zoom_, g.dashed);
        }
      }
    }
  }

  draw->PopClipRect();

  if (hovered_entry != nullptr && ShouldShowHoverDetails(show_hover_details_)) {
    ImGui::BeginTooltip();
    ImGui::Text("%s (%s)", hovered_entry->name.c_str(),
                KindDisplayLabel(hovered_entry->kind).c_str());
    ImGui::TextDisabled("Location: %s", hovered_entry->location.c_str());
    if (!hovered_entry->sram.empty()) {
      ImGui::TextDisabled("SRAM: %s  |  Receipt: %s",
                          hovered_entry->sram.c_str(),
                          hovered_entry->receipt.c_str());
    }
    ImGui::EndTooltip();
  }
}

void ItemProgressionPanel::DrawLanesView() {
  if (snapshot_.beats.empty()) {
    ImGui::TextDisabled("No beats loaded.");
    return;
  }

  const float em = EmSize();
  const auto& lanes = GetTrackerLanesMetadata();
  const int cols = static_cast<int>(snapshot_.beats.size()) + 1;
  if (ImGui::BeginTable("##lanes_tbl", cols,
                        ImGuiTableFlags_Borders | ImGuiTableFlags_ScrollX |
                            ImGuiTableFlags_ScrollY | ImGuiTableFlags_RowBg |
                            ImGuiTableFlags_Resizable)) {
    ImGui::TableSetupScrollFreeze(1, 1);
    ImGui::TableSetupColumn("Lane", ImGuiTableColumnFlags_WidthFixed,
                            em * 11.5f);
    for (const auto& b : snapshot_.beats) {
      ImGui::TableSetupColumn(b.short_label.c_str(),
                              ImGuiTableColumnFlags_WidthFixed, em * 12.0f);
    }
    ImGui::TableHeadersRow();

    for (const auto& lane : lanes) {
      ImGui::TableNextRow();
      ImGui::TableNextColumn();
      const ImVec4 lc = ColorForKind(lane.kinds.front());
      gui::ColoredText(lane.label.c_str(), lc);

      for (size_t bi = 0; bi < snapshot_.beats.size(); ++bi) {
        ImGui::TableNextColumn();
        gui::IdScope cell_scope(static_cast<int>(bi));
        for (const auto& e : snapshot_.entries) {
          if (e.beat_index != static_cast<int>(bi))
            continue;
          if (std::find(lane.kinds.begin(), lane.kinds.end(), e.kind) ==
              lane.kinds.end()) {
            continue;
          }
          if (!MatchesFilter(e))
            continue;
          const bool sel =
              (selection_kind_ == SelectionKind::kItem && selected_id_ == e.id);
          gui::IdScope item_scope(e.id.c_str());
          DrawInlineIcon(e.icon, em * 1.15f);
          ImGui::SameLine();
          if (ImGui::Selectable(e.short_name.c_str(), sel)) {
            SelectItem(e.id);
          }
        }
      }
    }
    ImGui::EndTable();
  }
}

void ItemProgressionPanel::DrawLaddersView() {
  const float em = EmSize();
  const UpgradeLadderLayout layout = ComputeUpgradeLadderLayout(
      snapshot_, em * 11.5f, em * 13.0f, em * 3.6f, em * 2.5f, em * 1.0f);

  const ImVec2 canvas_pos = ImGui::GetCursorScreenPos();
  const ImVec2 canvas_size = ImGui::GetContentRegionAvail();
  if (canvas_size.x < em * 3.0f || canvas_size.y < em * 3.0f)
    return;

  HandleCanvasPanZoom("##ladders_canvas", canvas_pos, canvas_size,
                      layout.total_width, layout.total_height, ladder_zoom_,
                      ladder_pan_, &ladder_fit_pending_);

  const bool hovered = ImGui::IsItemHovered();
  const bool left_click = hovered &&
                          ImGui::IsMouseReleased(ImGuiMouseButton_Left) &&
                          !ImGui::IsMouseDragging(ImGuiMouseButton_Left, 4.0f);
  const ImVec2 mouse = ImGui::GetIO().MousePos;

  auto to_screen = [&](float wx, float wy) -> ImVec2 {
    return ImVec2(canvas_pos.x + ladder_pan_.x + wx * ladder_zoom_,
                  canvas_pos.y + ladder_pan_.y + wy * ladder_zoom_);
  };

  ImDrawList* draw = ImGui::GetWindowDrawList();
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  const ImVec4 text_primary = gui::ConvertColorToImVec4(theme.text_primary);
  const ImVec4 text_secondary = gui::ConvertColorToImVec4(theme.text_secondary);
  const ImVec4 surface_col = gui::ConvertColorToImVec4(theme.surface);
  const BoardTypography typo = ComputeBoardTypography(em, ladder_zoom_);

  draw->PushClipRect(
      canvas_pos,
      ImVec2(canvas_pos.x + canvas_size.x, canvas_pos.y + canvas_size.y), true);
  draw->AddRectFilled(
      canvas_pos,
      ImVec2(canvas_pos.x + canvas_size.x, canvas_pos.y + canvas_size.y),
      ToU32(gui::ConvertColorToImVec4(theme.background)));

  const TrackerEntry* hovered_entry = nullptr;
  for (const auto& track : layout.tracks) {
    const ImVec2 t0 = to_screen(track.rect.x, track.rect.y);
    const ImVec2 t1 =
        to_screen(track.rect.x + track.rect.w, track.rect.y + track.rect.h);
    const ImVec4 kc = ColorForKind(track.kind);

    draw->AddRectFilled(t0, t1, ToU32(WithAlpha(surface_col, 0.50f)),
                        em * 0.45f);
    draw->AddRect(t0, t1, ToU32(WithAlpha(kc, 0.45f)), em * 0.45f);

    const float pad_x = em * 0.65f;
    const float pad_y = em * 0.55f;
    const ImVec4 track_clip(t0.x, t0.y, t1.x - pad_x, t1.y - pad_y * 0.5f);
    DrawClippedText(draw, typo.title_px, ImVec2(t0.x + pad_x, t0.y + pad_y),
                    ToU32(kc), track.label.c_str(), track_clip);
    if (track.dashed) {
      const float title_h = MeasureTextAt(typo.title_px, track.label.c_str()).y;
      DrawClippedText(draw, typo.caption_px,
                      ImVec2(t0.x + pad_x, t0.y + pad_y + title_h + em * 0.15f),
                      ToU32(text_secondary), "separate slots", track_clip);
    }

    for (const auto& link : track.links) {
      DrawBezierArrow(draw, to_screen(link.from_pos.x, link.from_pos.y),
                      to_screen(link.to_pos.x, link.to_pos.y),
                      ToU32(WithAlpha(kc, 0.85f)), 2.0f, ladder_zoom_,
                      link.dashed);
    }

    for (const auto& node : track.nodes) {
      const auto* e = snapshot_.FindEntry(node.entry_id);
      if (e == nullptr)
        continue;
      const ImVec2 p0 = to_screen(node.rect.x, node.rect.y);
      const ImVec2 p1 =
          to_screen(node.rect.x + node.rect.w, node.rect.y + node.rect.h);
      const bool sel =
          (selection_kind_ == SelectionKind::kItem && selected_id_ == e->id);
      const bool dim = !MatchesFilter(*e);

      draw->AddRectFilled(
          p0, p1, ToU32(WithAlpha(kc, dim ? 0.12f : (sel ? 0.40f : 0.22f))),
          em * 0.35f);
      draw->AddRect(
          p0, p1,
          ToU32(sel ? gui::ConvertColorToImVec4(theme.selection_primary)
                    : WithAlpha(kc, dim ? 0.3f : 0.85f)),
          em * 0.35f, sel ? 2.2f : 1.2f);

      const float node_h_px = p1.y - p0.y;
      const float node_pad = em * 0.42f;
      const float icon_sz =
          std::clamp(em * 1.45f * ladder_zoom_, em * 0.85f,
                     std::max(em * 0.85f, node_h_px - em * 0.35f));
      const ImVec2 ic0(p0.x + node_pad, p0.y + (node_h_px - icon_sz) * 0.5f);
      DrawIconOrGlyph(draw, e->icon, ic0,
                      ImVec2(ic0.x + icon_sz, ic0.y + icon_sz),
                      ToU32(WithAlpha(kc, 0.85f)));

      const float tx = ic0.x + icon_sz + em * 0.4f;
      const ImVec4 node_clip(tx, p0.y + 1.0f, p1.x - node_pad * 0.6f,
                             p1.y - 1.0f);
      const float name_h = MeasureTextAt(typo.body_px, e->short_name.c_str()).y;
      const float beat_h =
          MeasureTextAt(typo.caption_px, node.beat_short.c_str()).y;
      if (node_clip.z > node_clip.x + em && node_h_px >= name_h * 0.85f) {
        const bool show_beat = !node.beat_short.empty() &&
                               node_h_px >= name_h + beat_h + em * 0.3f;
        const float block_h =
            show_beat ? (name_h + em * 0.10f + beat_h) : name_h;
        const float name_y =
            p0.y + std::max(2.0f, (node_h_px - block_h) * 0.5f);
        DrawClippedText(draw, typo.body_px, ImVec2(tx, name_y),
                        ToU32(WithAlpha(text_primary, dim ? 0.45f : 1.0f)),
                        e->short_name.c_str(), node_clip);
        if (show_beat) {
          DrawClippedText(draw, typo.caption_px,
                          ImVec2(tx, name_y + name_h + em * 0.10f),
                          ToU32(WithAlpha(text_secondary, dim ? 0.45f : 0.95f)),
                          node.beat_short.c_str(), node_clip);
        }
      }

      if (hovered && mouse.x >= p0.x && mouse.x <= p1.x && mouse.y >= p0.y &&
          mouse.y <= p1.y) {
        hovered_entry = e;
        if (left_click) {
          SelectItem(e->id);
        }
      }
    }
  }

  draw->PopClipRect();
  if (hovered_entry != nullptr && ShouldShowHoverDetails(show_hover_details_)) {
    ImGui::BeginTooltip();
    ImGui::Text("%s — %s", hovered_entry->name.c_str(),
                hovered_entry->location.c_str());
    ImGui::EndTooltip();
  }
}

void ItemProgressionPanel::DrawStoryGraphView() {
  if (snapshot_.beats.empty()) {
    ImGui::TextDisabled("No story beats loaded.");
    return;
  }

  const float em = EmSize();
  const ImVec2 canvas_pos = ImGui::GetCursorScreenPos();
  const ImVec2 canvas_size = ImGui::GetContentRegionAvail();
  if (canvas_size.x < em * 3.0f || canvas_size.y < em * 3.0f)
    return;

  const float node_w = em * 16.0f;
  const float node_h = em * 6.8f;
  const float gap_x = em * 3.2f;
  const float row_gap_y = em * 7.8f;
  const float pad_x = em * 2.5f;
  const float pad_y = em * 3.4f;

  // Position beats in 3 Act tiers (Act I row 0, Act II row 1, Act III row 2)
  std::vector<RectF> beat_rects(snapshot_.beats.size());
  std::array<int, 3> col_per_act = {0, 0, 0};
  int max_cols = 1;
  for (size_t i = 0; i < snapshot_.beats.size(); ++i) {
    const int act_idx = std::clamp(snapshot_.beats[i].act - 1, 0, 2);
    const int col_idx = col_per_act[static_cast<size_t>(act_idx)]++;
    max_cols = std::max(max_cols, col_per_act[static_cast<size_t>(act_idx)]);
    beat_rects[i] = {
        pad_x + static_cast<float>(col_idx) * (node_w + gap_x),
        pad_y + static_cast<float>(act_idx) * (node_h + row_gap_y),
        node_w,
        node_h,
    };
  }
  const float total_w = pad_x * 2.0f + static_cast<float>(max_cols) * node_w +
                        static_cast<float>(std::max(0, max_cols - 1)) * gap_x;
  const float total_h = pad_y * 2.0f + 3.0f * node_h + 2.0f * row_gap_y;

  HandleCanvasPanZoom("##story_dag_canvas", canvas_pos, canvas_size, total_w,
                      total_h, story_zoom_, story_pan_, &story_fit_pending_);

  const bool hovered = ImGui::IsItemHovered();
  const bool left_click = hovered &&
                          ImGui::IsMouseReleased(ImGuiMouseButton_Left) &&
                          !ImGui::IsMouseDragging(ImGuiMouseButton_Left, 4.0f);
  const ImVec2 mouse = ImGui::GetIO().MousePos;

  auto to_screen = [&](float wx, float wy) -> ImVec2 {
    return ImVec2(canvas_pos.x + story_pan_.x + wx * story_zoom_,
                  canvas_pos.y + story_pan_.y + wy * story_zoom_);
  };

  ImDrawList* draw = ImGui::GetWindowDrawList();
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  const ImVec4 text_primary = gui::ConvertColorToImVec4(theme.text_primary);
  const ImVec4 text_secondary = gui::ConvertColorToImVec4(theme.text_secondary);
  const BoardTypography typo = ComputeBoardTypography(em, story_zoom_);

  draw->PushClipRect(
      canvas_pos,
      ImVec2(canvas_pos.x + canvas_size.x, canvas_pos.y + canvas_size.y), true);
  draw->AddRectFilled(
      canvas_pos,
      ImVec2(canvas_pos.x + canvas_size.x, canvas_pos.y + canvas_size.y),
      ToU32(gui::ConvertColorToImVec4(theme.background)));

  // Act lane labels
  for (const auto& act : GetTrackerActsMetadata()) {
    const float wy = pad_y - em * 1.9f +
                     static_cast<float>(act.act - 1) * (node_h + row_gap_y);
    const ImVec2 lp = to_screen(pad_x, wy);
    const std::string act_lbl = absl::StrCat(act.name, " — ", act.subtitle);
    DrawClippedText(
        draw, typo.title_px, lp, ToU32(ColorForAct(act.act)), act_lbl.c_str(),
        ImVec4(canvas_pos.x, canvas_pos.y, canvas_pos.x + canvas_size.x,
               canvas_pos.y + canvas_size.y));
  }

  // Draw beat-to-beat DAG edges
  for (size_t i = 0; i + 1 < beat_rects.size(); ++i) {
    const RectF& a = beat_rects[i];
    const RectF& b = beat_rects[i + 1];
    ImVec2 p1, p2;
    if (snapshot_.beats[i].act == snapshot_.beats[i + 1].act) {
      p1 = to_screen(a.x + a.w, a.y + a.h * 0.5f);
      p2 = to_screen(b.x, b.y + b.h * 0.5f);
    } else {
      p1 = to_screen(a.x + a.w * 0.5f, a.y + a.h);
      p2 = to_screen(b.x + b.w * 0.5f, b.y);
    }
    DrawBezierArrow(draw, p1, p2, ToU32(WithAlpha(text_secondary, 0.7f)), 1.8f,
                    story_zoom_);
  }

  // Draw beat cards + linked story_events count from HackManifest
  const TrackerBeat* hovered_beat = nullptr;
  for (size_t i = 0; i < snapshot_.beats.size(); ++i) {
    const auto& b = snapshot_.beats[i];
    const RectF& r = beat_rects[i];
    const ImVec2 p0 = to_screen(r.x, r.y);
    const ImVec2 p1 = to_screen(r.x + r.w, r.y + r.h);
    const bool sel =
        (selection_kind_ == SelectionKind::kBeat && selected_id_ == b.id);
    const ImVec4 ac = ColorForAct(b.act);

    int item_count = 0;
    for (const auto& e : snapshot_.entries) {
      if (e.beat == b.id)
        ++item_count;
    }

    int manifest_events = 0;
    if (manifest_ != nullptr && manifest_->HasProjectRegistry()) {
      for (const auto& node :
           manifest_->project_registry().story_events.nodes()) {
        if (absl::StrContains(absl::AsciiStrToLower(b.id),
                              absl::AsciiStrToLower(node.id)) ||
            absl::StrContains(absl::AsciiStrToLower(b.label),
                              absl::AsciiStrToLower(node.name))) {
          ++manifest_events;
        }
      }
    }

    draw->AddRectFilled(p0, p1, ToU32(WithAlpha(ac, sel ? 0.34f : 0.16f)),
                        em * 0.5f);
    draw->AddRect(p0, p1,
                  ToU32(sel ? gui::ConvertColorToImVec4(theme.selection_primary)
                            : WithAlpha(ac, 0.85f)),
                  em * 0.5f, sel ? 2.5f : 1.4f);

    const float cpad_x = em * 0.55f;
    const float cpad_y = em * 0.42f;
    const ImVec4 card_clip(p0.x + cpad_x * 0.4f, p0.y + 2.0f,
                           p1.x - cpad_x * 0.6f, p1.y - 2.0f);
    float cy = p0.y + cpad_y;
    DrawClippedText(draw, typo.title_px, ImVec2(p0.x + cpad_x, cy), ToU32(ac),
                    b.short_label.c_str(), card_clip);
    cy += MeasureTextAt(typo.title_px, b.short_label.c_str()).y + em * 0.15f;
    if (cy + typo.body_px * 0.7f <= p1.y) {
      DrawClippedText(draw, typo.body_px, ImVec2(p0.x + cpad_x, cy),
                      ToU32(text_primary), b.label.c_str(), card_clip);
      cy += MeasureTextAt(typo.body_px, b.label.c_str()).y + em * 0.15f;
    }
    if (cy + typo.caption_px * 0.7f <= p1.y) {
      std::string meta =
          absl::StrFormat("%d items | needs: %s", item_count, b.needs);
      if (manifest_events > 0) {
        absl::StrAppend(&meta,
                        absl::StrFormat(" | %d events", manifest_events));
      }
      DrawClippedText(draw, typo.caption_px, ImVec2(p0.x + cpad_x, cy),
                      ToU32(text_secondary), meta.c_str(), card_clip);
    }

    if (hovered && mouse.x >= p0.x && mouse.x <= p1.x && mouse.y >= p0.y &&
        mouse.y <= p1.y) {
      hovered_beat = &b;
      if (left_click) {
        SelectBeat(b.id);
      }
    }
  }

  draw->PopClipRect();
  if (hovered_beat != nullptr && ShouldShowHoverDetails(show_hover_details_)) {
    ImGui::BeginTooltip();
    ImGui::Text("%s (%s)", hovered_beat->label.c_str(),
                hovered_beat->id.c_str());
    ImGui::TextDisabled("%s", hovered_beat->subtitle.c_str());
    ImGui::Text("Click to inspect & jump to beat maps/dungeons");
    ImGui::EndTooltip();
  }
}

void ItemProgressionPanel::DrawTableView() {
  std::vector<const TrackerEntry*> rows;
  rows.reserve(snapshot_.entries.size());
  for (const auto& e : snapshot_.entries) {
    if (MatchesFilter(e)) {
      rows.push_back(&e);
    }
  }

  constexpr ImGuiTableFlags kFlags =
      ImGuiTableFlags_Sortable | ImGuiTableFlags_RowBg |
      ImGuiTableFlags_Borders | ImGuiTableFlags_Resizable |
      ImGuiTableFlags_ScrollY;

  if (ImGui::BeginTable("##prog_items_table", 8, kFlags)) {
    ImGui::TableSetupScrollFreeze(0, 1);
    ImGui::TableSetupColumn("Item", ImGuiTableColumnFlags_DefaultSort, 0.0f, 0);
    ImGui::TableSetupColumn("Kind", ImGuiTableColumnFlags_None, 0.0f, 1);
    ImGui::TableSetupColumn("Act", ImGuiTableColumnFlags_None, 0.0f, 2);
    ImGui::TableSetupColumn("Beat", ImGuiTableColumnFlags_None, 0.0f, 3);
    ImGui::TableSetupColumn("Earliest", ImGuiTableColumnFlags_None, 0.0f, 4);
    ImGui::TableSetupColumn("Location", ImGuiTableColumnFlags_None, 0.0f, 5);
    ImGui::TableSetupColumn("Receipt / SRAM", ImGuiTableColumnFlags_None, 0.0f,
                            6);
    ImGui::TableSetupColumn("Status", ImGuiTableColumnFlags_None, 0.0f, 7);
    ImGui::TableHeadersRow();

    if (ImGuiTableSortSpecs* sort_specs = ImGui::TableGetSortSpecs();
        sort_specs != nullptr && sort_specs->SpecsCount > 0) {
      const ImGuiTableColumnSortSpecs& spec = sort_specs->Specs[0];
      const bool asc = (spec.SortDirection == ImGuiSortDirection_Ascending);
      std::sort(rows.begin(), rows.end(),
                [&](const TrackerEntry* a, const TrackerEntry* b) {
                  int cmp = 0;
                  switch (spec.ColumnUserID) {
                    case 0:
                      cmp = a->short_name.compare(b->short_name);
                      break;
                    case 1:
                      cmp = a->kind.compare(b->kind);
                      break;
                    case 2:
                      cmp = a->act - b->act;
                      break;
                    case 3:
                      cmp = a->beat_index - b->beat_index;
                      break;
                    case 4:
                      cmp = a->earliest_index - b->earliest_index;
                      break;
                    case 5:
                      cmp = a->location.compare(b->location);
                      break;
                    case 6:
                      cmp = a->sram.compare(b->sram);
                      break;
                    case 7:
                      cmp = (a->is_open ? 0 : (a->is_landed ? 2 : 1)) -
                            (b->is_open ? 0 : (b->is_landed ? 2 : 1));
                      break;
                    default:
                      break;
                  }
                  if (cmp == 0)
                    cmp = a->beat_index - b->beat_index;
                  return asc ? (cmp < 0) : (cmp > 0);
                });
    }

    for (const auto* e : rows) {
      ImGui::TableNextRow();
      gui::IdScope row_scope(e->id.c_str());

      ImGui::TableNextColumn();
      DrawInlineIcon(e->icon, EmSize() * 1.15f);
      ImGui::SameLine();
      const bool sel =
          (selection_kind_ == SelectionKind::kItem && selected_id_ == e->id);
      if (ImGui::Selectable(e->short_name.c_str(), sel,
                            ImGuiSelectableFlags_SpanAllColumns)) {
        SelectItem(e->id);
      }

      ImGui::TableNextColumn();
      gui::ColoredText(KindDisplayLabel(e->kind).c_str(),
                       ColorForKind(e->kind));

      ImGui::TableNextColumn();
      ImGui::Text("Act %d", e->act);

      ImGui::TableNextColumn();
      const auto* pb = snapshot_.FindBeat(e->beat);
      ImGui::TextUnformatted(pb ? pb->short_label.c_str() : e->beat.c_str());

      ImGui::TableNextColumn();
      if (e->earliest_index < e->beat_index) {
        const auto* eb = snapshot_.FindBeat(e->earliest);
        ImGui::TextUnformatted(eb ? eb->short_label.c_str()
                                  : e->earliest.c_str());
      } else {
        ImGui::TextDisabled("-");
      }

      ImGui::TableNextColumn();
      ImGui::TextUnformatted(e->location.c_str());

      ImGui::TableNextColumn();
      ImGui::Text("%s  %s", e->receipt.c_str(), e->sram.c_str());

      ImGui::TableNextColumn();
      if (e->is_open) {
        DrawPillBadge("OPEN", PillColorForButtonType(gui::ButtonType::Warning));
      } else if (e->is_landed) {
        DrawPillBadge("LANDED",
                      PillColorForButtonType(gui::ButtonType::Success));
      } else {
        ImGui::TextDisabled("Planned");
      }
    }
    ImGui::EndTable();
  }
}

void ItemProgressionPanel::DrawQuestsAndTradingView() {
  if (!snapshot_.world_life_loaded) {
    ImGui::TextDisabled("world_life.json was not found in planning_board.");
    return;
  }

  if (ImGui::BeginTabBar("##quests_subtabs")) {
    if (ImGui::BeginTabItem(
            absl::StrFormat("Quests (%zu)", snapshot_.quests.size()).c_str())) {
      quest_sub_tab_ = QuestSubTab::kQuests;
      DrawQuestsSubTab();
      ImGui::EndTabItem();
    }
    if (ImGui::BeginTabItem(absl::StrFormat("Trading Chain (%zu)",
                                            snapshot_.trading_chain.size())
                                .c_str())) {
      quest_sub_tab_ = QuestSubTab::kTradingChain;
      DrawTradingChainSubTab();
      ImGui::EndTabItem();
    }
    if (ImGui::BeginTabItem(
            absl::StrFormat("Schedules & Day/Night (%zu / %zu)",
                            snapshot_.scheduled_npc_ids.size(),
                            snapshot_.areas_with_day_night_diff.size())
                .c_str())) {
      quest_sub_tab_ = QuestSubTab::kSchedulesAndDayNight;
      DrawSchedulesSubTab();
      ImGui::EndTabItem();
    }
    ImGui::EndTabBar();
  }
}

void ItemProgressionPanel::DrawQuestsSubTab() {
  const float em = EmSize();
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  const ImVec4 accent_col = gui::ConvertColorToImVec4(theme.accent);
  const ImVec4 surface_col = gui::ConvertColorToImVec4(theme.surface);
  static constexpr const char* kCats[] = {"all",     "main",    "side",
                                          "trading", "upgrade", "minigame"};
  for (size_t i = 0; i < std::size(kCats); ++i) {
    if (i > 0) {
      SameLineIfFits(ButtonWidth(kCats[i]));
    }
    const bool active = quest_category_filter_ == kCats[i];
    if (ChipButton(kCats[i], active, active ? accent_col : surface_col)) {
      quest_category_filter_ = kCats[i];
    }
  }
  const float chk_w = ImGui::GetFrameHeight() +
                      ImGui::GetStyle().ItemInnerSpacing.x +
                      ImGui::CalcTextSize("Scheduled NPCs only").x;
  SameLineIfFits(chk_w);
  ImGui::Checkbox("Scheduled NPCs only", &quest_scheduled_only_);

  if (ImGui::BeginTable("##quests_tbl", 6,
                        ImGuiTableFlags_RowBg | ImGuiTableFlags_Borders |
                            ImGuiTableFlags_ScrollY |
                            ImGuiTableFlags_Resizable)) {
    ImGui::TableSetupScrollFreeze(0, 1);
    ImGui::TableSetupColumn("Quest");
    ImGui::TableSetupColumn("Category", ImGuiTableColumnFlags_WidthFixed,
                            em * 6.5f);
    ImGui::TableSetupColumn("Status", ImGuiTableColumnFlags_WidthFixed,
                            em * 6.5f);
    ImGui::TableSetupColumn("SRAM Claim");
    ImGui::TableSetupColumn("NPCs / Stages");
    ImGui::TableSetupColumn("Maps");
    ImGui::TableHeadersRow();

    for (const auto& q : snapshot_.quests) {
      if (quest_category_filter_ != "all" &&
          q.category != quest_category_filter_) {
        continue;
      }
      if (quest_scheduled_only_ && !q.has_schedule) {
        continue;
      }
      if (!search_query_.empty() && !ContainsFold(q.label, search_query_) &&
          !ContainsFold(q.quest_id, search_query_) &&
          !ContainsFold(q.sram_symbol, search_query_) &&
          !ContainsFold(q.notes, search_query_)) {
        continue;
      }

      ImGui::TableNextRow();
      gui::IdScope qs(q.quest_id.c_str());

      ImGui::TableNextColumn();
      const bool sel = (selection_kind_ == SelectionKind::kQuest &&
                        selected_id_ == q.quest_id);
      if (ImGui::Selectable(q.label.c_str(), sel)) {
        selection_kind_ = SelectionKind::kQuest;
        selected_id_ = q.quest_id;
      }

      ImGui::TableNextColumn();
      ImGui::TextUnformatted(q.category.c_str());

      ImGui::TableNextColumn();
      const auto btype =
          (q.status == "shipped")
              ? gui::ButtonType::Success
              : (q.status == "staged" ? gui::ButtonType::Info
                                      : gui::ButtonType::Default);
      DrawPillBadge(q.status.c_str(), PillColorForButtonType(btype));

      ImGui::TableNextColumn();
      if (!q.sram_symbol.empty()) {
        ImGui::Text("%s %s (%s)", q.sram_address.c_str(), q.bitmask.c_str(),
                    q.sram_symbol.c_str());
      } else {
        ImGui::TextDisabled("-");
      }

      ImGui::TableNextColumn();
      ImGui::Text("%zu NPCs · %zu stages%s", q.npcs.size(), q.stages.size(),
                  q.has_schedule ? " (timed)" : "");

      ImGui::TableNextColumn();
      for (size_t mi = 0; mi < std::min<size_t>(q.map_keys.size(), 3); ++mi) {
        const std::string& mk = q.map_keys[mi];
        if (mi > 0) {
          SameLineIfFits(ButtonWidth(mk.c_str()));
        }
        if (CompactButton(mk.c_str())) {
          const auto targets = ExtractNavigationTargets(mk, manifest_);
          if (!targets.empty()) {
            (void)DispatchProjectWorkflowTargetJump(targets.front().target);
          }
        }
      }
    }
    ImGui::EndTable();
  }
}

void ItemProgressionPanel::DrawTradingChainSubTab() {
  const float em = EmSize();
  ImGui::TextWrapped(
      "Yoshi Doll -> Church Bottle #4 trading sequence (%zu steps). Click a "
      "step to inspect dialogue, schedule, and jump to its map.",
      snapshot_.trading_chain.size());
  ImGui::Separator();

  if (ImGui::BeginChild("##trading_chain_scroll", ImVec2(0, 0), false)) {
    const float card_w = em * 18.0f;
    const float avail_w = ImGui::GetContentRegionAvail().x;
    const int cols =
        std::max(1, static_cast<int>(avail_w / (card_w + em * 2.0f)));
    int idx = 0;
    for (const auto& step : snapshot_.trading_chain) {
      if (!search_query_.empty() &&
          !ContainsFold(step.item_label, search_query_) &&
          !ContainsFold(step.npc_label, search_query_) &&
          !ContainsFold(step.map_key, search_query_)) {
        continue;
      }
      if (idx > 0 && (idx % cols) != 0) {
        ImGui::SameLine();
      }
      gui::IdScope step_scope(step.step);
      const bool sel = (selection_kind_ == SelectionKind::kTradingStep &&
                        selected_step_num_ == step.step);
      const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
      gui::StyleColorGuard border_guard(
          {{ImGuiCol_Border,
            sel ? gui::ConvertColorToImVec4(theme.selection_primary)
                : gui::ConvertColorToImVec4(theme.border)},
           {ImGuiCol_ChildBg, gui::ConvertColorToImVec4(theme.surface)}});
      if (ImGui::BeginChild("##tcard", ImVec2(card_w, em * 9.5f),
                            ImGuiChildFlags_Borders)) {
        ImGui::Text("Step %d  (%s)", step.step, step.hex.c_str());
        ImGui::SameLine();
        DrawPillBadge(step.status.c_str(),
                      PillColorForButtonType(step.status == "shipped"
                                                 ? gui::ButtonType::Success
                                                 : gui::ButtonType::Info));
        gui::ColoredText(step.item_label.c_str(),
                         gui::ConvertColorToImVec4(theme.accent));
        ImGui::TextWrapped("%s", step.npc_label.c_str());
        if (!step.schedule.empty()) {
          ImGui::TextDisabled("Timed: %02d:00-%02d:00",
                              step.schedule.front().start_hour,
                              step.schedule.front().end_hour);
        }
        if (CompactButton("Inspect")) {
          selection_kind_ = SelectionKind::kTradingStep;
          selected_step_num_ = step.step;
          selected_id_ = step.item_label;
        }
        if (!step.map_key.empty()) {
          SameLineIfFits(ButtonWidth(step.map_key.c_str()));
          if (CompactButton(step.map_key.c_str())) {
            const auto targets =
                ExtractNavigationTargetsForTradingStep(step, manifest_);
            if (!targets.empty()) {
              (void)DispatchProjectWorkflowTargetJump(targets.front().target);
            }
          }
        }
      }
      ImGui::EndChild();
      ++idx;
    }
  }
  ImGui::EndChild();
}

void ItemProgressionPanel::DrawSchedulesSubTab() {
  const float em = EmSize();
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  const ImVec4 day_col = gui::ConvertColorToImVec4(theme.warning);
  const ImVec4 night_col = gui::ConvertColorToImVec4(theme.info);

  ImGui::Text("Bombers' Notebook 24-Hour Timelines (%zu NPCs)",
              snapshot_.scheduled_npc_ids.size());
  SameLineIfFits(
      ImGui::CalcTextSize("06:00-17:59 Day  |  18:00-05:59 Night").x);
  ImGui::TextDisabled("06:00-17:59 Day  |  18:00-05:59 Night");

  const float tl_h = std::clamp(ImGui::GetContentRegionAvail().y * 0.42f,
                                em * 9.0f, em * 18.0f);
  if (ImGui::BeginChild("##sched_timelines", ImVec2(0.0f, tl_h),
                        ImGuiChildFlags_Borders)) {
    for (const auto& nid : snapshot_.scheduled_npc_ids) {
      const WorldNpc* npc = snapshot_.FindNpc(nid);
      if (npc == nullptr || npc->schedule.empty())
        continue;
      if (!search_query_.empty() && !ContainsFold(npc->label, search_query_) &&
          !ContainsFold(npc->npc_id, search_query_)) {
        continue;
      }

      gui::IdScope npc_scope(npc->npc_id.c_str());
      ImGui::Text("%s (%zu slots)", npc->label.c_str(), npc->schedule.size());
      const ImVec2 bar_pos = ImGui::GetCursorScreenPos();
      const float bar_w =
          std::max(em * 16.0f, ImGui::GetContentRegionAvail().x - em * 0.5f);
      const float bar_h = em * 1.95f;
      ImDrawList* draw = ImGui::GetWindowDrawList();

      draw->AddRectFilled(
          bar_pos, ImVec2(bar_pos.x + bar_w, bar_pos.y + bar_h),
          ToU32(WithAlpha(gui::ConvertColorToImVec4(theme.surface), 0.7f)),
          em * 0.30f);
      // Day zone 06..18
      draw->AddRectFilled(
          ImVec2(bar_pos.x + bar_w * (6.0f / 24.0f), bar_pos.y),
          ImVec2(bar_pos.x + bar_w * (18.0f / 24.0f), bar_pos.y + bar_h),
          ToU32(WithAlpha(day_col, 0.10f)));
      // Hour ticks
      for (int h = 0; h <= 24; h += 6) {
        const float hx = bar_pos.x + bar_w * (static_cast<float>(h) / 24.0f);
        draw->AddLine(
            ImVec2(hx, bar_pos.y), ImVec2(hx, bar_pos.y + bar_h),
            ToU32(WithAlpha(gui::ConvertColorToImVec4(theme.border), 0.6f)));
      }

      for (const auto& slot : npc->schedule) {
        const int s = std::clamp(slot.start_hour, 0, 23);
        const int e = std::clamp(slot.end_hour, 0, 23);
        const bool is_night = (s < 6 || s >= 18);
        const ImVec4 seg_col = is_night ? night_col : day_col;
        auto draw_seg = [&](int seg_s, int seg_len) {
          const float x0 =
              bar_pos.x + bar_w * (static_cast<float>(seg_s) / 24.0f);
          const float x1 =
              bar_pos.x + bar_w * (static_cast<float>(seg_s + seg_len) / 24.0f);
          draw->AddRectFilled(ImVec2(x0 + 1.0f, bar_pos.y + 2.0f),
                              ImVec2(x1 - 1.0f, bar_pos.y + bar_h - 2.0f),
                              ToU32(WithAlpha(seg_col, 0.45f)), em * 0.22f);
          draw->AddRect(ImVec2(x0 + 1.0f, bar_pos.y + 2.0f),
                        ImVec2(x1 - 1.0f, bar_pos.y + bar_h - 2.0f),
                        ToU32(seg_col), em * 0.22f);
          const ImVec2 ts = ImGui::CalcTextSize(slot.area.c_str());
          if ((x1 - x0) >= ts.x + em * 0.5f) {
            const float text_y = bar_pos.y + (bar_h - ts.y) * 0.5f;
            draw->AddText(ImVec2(x0 + em * 0.28f, text_y),
                          ToU32(gui::ConvertColorToImVec4(theme.text_primary)),
                          slot.area.c_str());
          }
        };
        if (s <= e) {
          draw_seg(s, (e - s) + 1);
        } else {
          draw_seg(s, 24 - s);
          draw_seg(0, e + 1);
        }
      }
      ImGui::Dummy(ImVec2(bar_w, bar_h + em * 0.15f));
      if (ImGui::IsItemHovered() &&
          ShouldShowHoverDetails(show_hover_details_)) {
        ImGui::BeginTooltip();
        for (const auto& slot : npc->schedule) {
          ImGui::Text("%02d:00-%02d:00 @ %s (%s)", slot.start_hour,
                      slot.end_hour, slot.map_label.c_str(),
                      slot.flags_req.c_str());
        }
        ImGui::EndTooltip();
      }
    }
  }
  ImGui::EndChild();

  ImGui::Separator();
  ImGui::Text("Overworld Day vs. Night Sprite Swaps (%zu diff areas)",
              snapshot_.areas_with_day_night_diff.size());
  SameLineIfFits(ImGui::GetFrameHeight() +
                 ImGui::GetStyle().ItemInnerSpacing.x +
                 ImGui::CalcTextSize("Only Day/Night diffs").x);
  ImGui::Checkbox("Only Day/Night diffs", &day_night_diffs_only_);

  if (ImGui::BeginTable("##day_night_tbl", 4,
                        ImGuiTableFlags_RowBg | ImGuiTableFlags_Borders |
                            ImGuiTableFlags_ScrollY |
                            ImGuiTableFlags_Resizable)) {
    ImGui::TableSetupScrollFreeze(0, 1);
    ImGui::TableSetupColumn("Area", ImGuiTableColumnFlags_WidthFixed,
                            em * 13.0f);
    ImGui::TableSetupColumn("Counts", ImGuiTableColumnFlags_WidthFixed,
                            em * 11.0f);
    ImGui::TableSetupColumn("Night Changes (+Added / -Removed)");
    ImGui::TableSetupColumn("Jump", ImGuiTableColumnFlags_WidthFixed,
                            em * 8.5f);
    ImGui::TableHeadersRow();

    for (const auto& m : snapshot_.world_life_maps) {
      if (m.kind != "ow")
        continue;
      if (day_night_diffs_only_ && !m.has_diff)
        continue;
      if (!search_query_.empty() && !ContainsFold(m.label, search_query_) &&
          !ContainsFold(m.map_key, search_query_)) {
        continue;
      }

      ImGui::TableNextRow();
      gui::IdScope row_scope(m.map_key.c_str());
      ImGui::TableNextColumn();
      ImGui::Text("%s (%s)", m.id.c_str(), m.world.c_str());

      ImGui::TableNextColumn();
      ImGui::Text("%d day / %d night", m.day_count, m.night_count);

      ImGui::TableNextColumn();
      std::string diff_text;
      for (const auto& a : m.added) {
        absl::StrAppend(&diff_text,
                        absl::StrFormat("+%d %s  ", a.delta, a.name));
      }
      for (const auto& r : m.removed) {
        absl::StrAppend(&diff_text,
                        absl::StrFormat("-%d %s  ", r.delta, r.name));
      }
      if (diff_text.empty()) {
        ImGui::TextDisabled("Identical (%d)", m.day_count);
      } else {
        ImGui::TextWrapped("%s", diff_text.c_str());
      }

      ImGui::TableNextColumn();
      const auto targets = ExtractNavigationTargets(m.map_key, manifest_);
      if (!targets.empty()) {
        if (CompactButton("OW")) {
          (void)DispatchProjectWorkflowTargetJump(targets.front().target);
        }
        SameLineIfFits(ButtonWidth("Atlas"));
        if (CompactButton("Atlas")) {
          OracleAtlasBridge::Get().FocusOverworldMap(targets.front().numeric_id,
                                                     m.label);
          OpenWorkflowPanel("oracle.world_atlas");
        }
      }
    }
    ImGui::EndTable();
  }
}

void ItemProgressionPanel::DrawOpenCallsDrawer() {
  const float em = EmSize();
  if (ImGui::BeginChild("##open_calls_drawer", ImVec2(0.0f, em * 9.0f),
                        ImGuiChildFlags_Borders)) {
    ImGui::Text("Open Design Calls (%zu)", snapshot_.open_calls.size());
    for (const auto& call : snapshot_.open_calls) {
      gui::IdScope cs(call.key.c_str());
      const bool sel = (selection_kind_ == SelectionKind::kOpenCall &&
                        selected_id_ == call.key);
      if (ImGui::Selectable(call.text.c_str(), sel)) {
        selection_kind_ = SelectionKind::kOpenCall;
        selected_id_ = call.key;
      }
    }
  }
  ImGui::EndChild();
}

void ItemProgressionPanel::DrawNavigationButtons(
    const std::vector<NavigationTarget>& targets, const std::string& beat_hint,
    const std::string& context_label) {
  int first_ow = -1;
  int first_room = -1;
  std::string first_dungeon_target;
  std::string first_story_target;

  for (const auto& t : targets) {
    if (t.kind == NavigationTarget::Kind::kOverworldMap && first_ow < 0) {
      first_ow = t.numeric_id;
    } else if (t.kind == NavigationTarget::Kind::kDungeonRoom &&
               first_room < 0) {
      first_room = t.numeric_id;
    } else if (t.kind == NavigationTarget::Kind::kDungeonArea &&
               first_dungeon_target.empty()) {
      first_dungeon_target = t.target;
    } else if (t.kind == NavigationTarget::Kind::kStoryEvent &&
               first_story_target.empty()) {
      first_story_target = t.target;
    }
  }

  bool any_btn = false;
  if (first_ow >= 0) {
    const std::string label =
        absl::StrFormat(ICON_MD_MAP " Edit Overworld ($%02X)", first_ow);
    if (CompactButton(label.c_str())) {
      (void)DispatchProjectWorkflowTargetJump(
          absl::StrFormat("ow:0x%02X", first_ow));
    }
    any_btn = true;
  }
  if (first_room >= 0 || !first_dungeon_target.empty()) {
    const std::string label =
        first_room >= 0
            ? absl::StrFormat(ICON_MD_VIEW_MODULE " Open Room ($%03X)",
                              first_room)
            : absl::StrCat(ICON_MD_VIEW_MODULE " Open Dungeon (",
                           first_dungeon_target, ")");
    if (any_btn) {
      SameLineIfFits(ButtonWidth(label.c_str()));
    }
    if (CompactButton(label.c_str())) {
      const std::string target =
          first_room >= 0 ? absl::StrFormat("room:0x%03X", first_room)
                          : first_dungeon_target;
      (void)DispatchProjectWorkflowTargetJump(target);
    }
    any_btn = true;
  }
  if (first_ow >= 0 || first_room >= 0 || !beat_hint.empty()) {
    if (any_btn) {
      SameLineIfFits(ButtonWidth(ICON_MD_PUBLIC " Locate on World Atlas"));
    }
    if (CompactButton(ICON_MD_PUBLIC " Locate on World Atlas")) {
      if (first_room >= 0) {
        OracleAtlasBridge::Get().FocusDungeonRoom(first_room, context_label,
                                                  beat_hint);
      } else if (first_ow >= 0) {
        OracleAtlasBridge::Get().FocusOverworldMap(first_ow, context_label,
                                                   beat_hint);
      } else {
        OracleAtlasBridge::Get().FocusBeat(beat_hint);
      }
      OpenWorkflowPanel("oracle.world_atlas");
    }
    any_btn = true;
  }
  if (!first_story_target.empty() || !beat_hint.empty()) {
    if (any_btn) {
      SameLineIfFits(
          ButtonWidth(ICON_MD_ACCOUNT_TREE " Open in Story Event Graph"));
    }
    if (CompactButton(ICON_MD_ACCOUNT_TREE " Open in Story Event Graph")) {
      const std::string st_target = !first_story_target.empty()
                                        ? first_story_target
                                        : ("story:" + beat_hint);
      (void)DispatchProjectWorkflowTargetJump(st_target);
    }
  }
}

void ItemProgressionPanel::DrawDetailInspector() {
  const float em = EmSize();
  // Top-right dismiss button for the inspector drawer
  const float close_sz = ImGui::GetFrameHeight();
  const float right_x =
      ImGui::GetCursorPosX() +
      std::max(0.0f, ImGui::GetContentRegionAvail().x - close_sz);
  const float saved_x = ImGui::GetCursorPosX();
  const float saved_y = ImGui::GetCursorPosY();
  ImGui::SetCursorPosX(right_x);
  if (gui::CenteredIconButton(ICON_MD_CLOSE "##CloseProgInspector", close_sz)) {
    selection_kind_ = SelectionKind::kNone;
    selected_id_.clear();
    return;
  }
  if (ImGui::IsItemHovered()) {
    ImGui::SetTooltip("Close inspector");
  }
  ImGui::SetCursorPos(ImVec2(saved_x, saved_y));

  if (selection_kind_ == SelectionKind::kItem) {
    const auto* e = snapshot_.FindEntry(selected_id_);
    if (e == nullptr) {
      ImGui::TextDisabled("Selected item not found.");
      return;
    }
    DrawInlineIcon(e->icon, em * 1.75f);
    ImGui::SameLine();
    ImGui::Text("%s", e->name.c_str());
    SameLineIfFits(ImGui::CalcTextSize(KindDisplayLabel(e->kind).c_str()).x +
                   em * 1.1f);
    DrawPillBadge(KindDisplayLabel(e->kind).c_str(),
                  PillColorForButtonType(gui::ButtonType::Info));
    if (e->is_open) {
      SameLineIfFits(ImGui::CalcTextSize("OPEN").x + em * 1.1f);
      DrawPillBadge("OPEN", PillColorForButtonType(gui::ButtonType::Warning));
    } else if (e->is_landed) {
      SameLineIfFits(ImGui::CalcTextSize("LANDED").x + em * 1.1f);
      DrawPillBadge("LANDED", PillColorForButtonType(gui::ButtonType::Success));
    }

    const auto* pb = snapshot_.FindBeat(e->beat);
    const auto* eb = snapshot_.FindBeat(e->earliest);
    ImGui::TextDisabled(
        "Planned: %s (%s)  |  Earliest: %s  |  Receipt: %s  |  SRAM: %s",
        pb ? pb->short_label.c_str() : e->beat.c_str(),
        pb ? pb->label.c_str() : "",
        eb ? eb->short_label.c_str() : e->earliest.c_str(), e->receipt.c_str(),
        e->sram.c_str());
    ImGui::TextWrapped("Location: %s", e->location.c_str());
    if (!e->note.empty()) {
      ImGui::TextWrapped("Notes: %s", e->note.c_str());
    }

    if (e->rom_reconciled && e->rom_chest_room >= 0) {
      gui::StatusBadge(
          absl::StrFormat("ROM Chest: Room $%03X", e->rom_chest_room).c_str(),
          gui::ButtonType::Success);
      ImGui::SameLine();
      if (CompactButton(ICON_MD_VIEW_MODULE " Jump Chest Room")) {
        (void)DispatchProjectWorkflowTargetJump(
            absl::StrFormat("room:0x%03X", e->rom_chest_room));
      }
      ImGui::SameLine();
    }
    if (CompactButton(ICON_MD_SCIENCE " Apothecary")) {
      ApothecaryPanel::RequestFocusEntry("item-" + e->id);
      OpenWorkflowPanel("oracle.apothecary");
    }

    const auto targets = ExtractNavigationTargetsForEntry(*e, manifest_);
    DrawNavigationButtons(targets, e->beat, e->name);
  } else if (selection_kind_ == SelectionKind::kBeat) {
    const auto* b = snapshot_.FindBeat(selected_id_);
    if (b == nullptr) {
      ImGui::TextDisabled("Selected beat not found.");
      return;
    }
    ImGui::Text("Act %d · %s (%s)", b->act, b->label.c_str(), b->id.c_str());
    ImGui::TextDisabled("%s | Needs: %s", b->subtitle.c_str(),
                        b->needs.c_str());
    const auto targets =
        ExtractNavigationTargetsForBeat(*b, snapshot_.entries, manifest_);
    DrawNavigationButtons(targets, b->id, b->label);

    ImGui::Spacing();
    ImGui::TextDisabled("Items in this beat:");
    int shown = 0;
    for (const auto& e : snapshot_.entries) {
      if (e.beat != b->id)
        continue;
      if (shown > 0) {
        SameLineIfFits(ButtonWidth(e.short_name.c_str()));
      }
      gui::IdScope is(e.id.c_str());
      if (CompactButton(e.short_name.c_str())) {
        SelectItem(e.id);
      }
      if (++shown >= 8)
        break;
    }
  } else if (selection_kind_ == SelectionKind::kQuest) {
    const WorldQuest* quest = nullptr;
    for (const auto& q : snapshot_.quests) {
      if (q.quest_id == selected_id_) {
        quest = &q;
        break;
      }
    }
    if (quest == nullptr)
      return;
    ImGui::Text("%s (%s · %s)", quest->label.c_str(), quest->category.c_str(),
                quest->status.c_str());
    if (!quest->sram_symbol.empty()) {
      ImGui::TextDisabled("SRAM: %s (%s) · %s", quest->sram_address.c_str(),
                          quest->bitmask.c_str(), quest->sram_symbol.c_str());
    }
    if (!quest->notes.empty()) {
      ImGui::TextWrapped("%s", quest->notes.c_str());
    }
    const auto targets = ExtractNavigationTargetsForQuest(*quest, manifest_);
    DrawNavigationButtons(targets, "", quest->label);
  } else if (selection_kind_ == SelectionKind::kTradingStep) {
    const TradingStep* found = nullptr;
    for (const auto& st : snapshot_.trading_chain) {
      if (st.step == selected_step_num_) {
        found = &st;
        break;
      }
    }
    if (found == nullptr)
      return;
    ImGui::Text("Step %d: %s — %s (%s)", found->step, found->item_label.c_str(),
                found->npc_label.c_str(), found->hex.c_str());
    ImGui::TextWrapped("%s", found->stage_label.c_str());
    if (!found->messages.empty() && !found->messages.front().text.empty()) {
      ImGui::TextWrapped("Dialogue (%s): %s",
                         found->messages.front().id.c_str(),
                         found->messages.front().text.c_str());
    }
    const auto targets =
        ExtractNavigationTargetsForTradingStep(*found, manifest_);
    DrawNavigationButtons(targets, "", found->item_label);
  } else if (selection_kind_ == SelectionKind::kOpenCall) {
    for (const auto& call : snapshot_.open_calls) {
      if (call.key == selected_id_) {
        ImGui::TextWrapped("Open Call (%s): %s", call.key.c_str(),
                           call.text.c_str());
        for (size_t i = 0; i < call.ids.size(); ++i) {
          if (const auto* e = snapshot_.FindEntry(call.ids[i])) {
            if (i > 0) {
              SameLineIfFits(ButtonWidth(e->short_name.c_str()));
            }
            if (CompactButton(e->short_name.c_str())) {
              SelectItem(e->id);
            }
          }
        }
        break;
      }
    }
  }
}

ItemProgressionPanel::ItemUsageSummary
ItemProgressionPanel::BuildItemUsageSummary(
    const std::string& item_id, const core::ProjectPlan* plan) const {
  ItemUsageSummary summary;
  summary.entry = snapshot_.FindEntry(item_id);
  if (summary.entry == nullptr) {
    return summary;
  }
  const TrackerEntry& e = *summary.entry;
  summary.pickup_beat = snapshot_.FindBeat(e.beat);

  std::unordered_set<std::string> seen_targets;
  auto push_targets = [&](const std::vector<NavigationTarget>& list) {
    for (const auto& t : list) {
      if (seen_targets.insert(t.target).second) {
        summary.targets.push_back(t);
      }
    }
  };

  push_targets(ExtractNavigationTargetsForEntry(e, manifest_));

  auto matches_entry = [&](std::string_view text) {
    if (text.empty()) {
      return false;
    }
    return ContainsFold(text, e.id) || ContainsFold(text, e.name) ||
           (!e.short_name.empty() && e.short_name.size() >= 3 &&
            ContainsFold(text, e.short_name));
  };

  for (const auto& b : snapshot_.beats) {
    if (b.id != e.beat &&
        (matches_entry(b.needs) || matches_entry(b.subtitle) ||
         matches_entry(b.label))) {
      summary.dependent_beats.push_back(&b);
    }
  }

  std::unordered_set<std::string> seen_peers;
  for (const auto& grp : snapshot_.upgrade_groups) {
    if (std::find(grp.ids.begin(), grp.ids.end(), e.id) == grp.ids.end()) {
      continue;
    }
    for (const auto& peer_id : grp.ids) {
      if (peer_id == e.id || !seen_peers.insert(peer_id).second) {
        continue;
      }
      if (const TrackerEntry* peer = snapshot_.FindEntry(peer_id)) {
        summary.upgrade_peers.push_back(peer);
      }
    }
  }

  for (const auto& q : snapshot_.quests) {
    bool hit = matches_entry(q.label) || matches_entry(q.notes) ||
               matches_entry(q.quest_id);
    for (const auto& st : q.stages) {
      if (hit) {
        break;
      }
      if (matches_entry(st.label) || matches_entry(st.map_label)) {
        hit = true;
      }
    }
    if (hit) {
      summary.quests.push_back(&q);
      push_targets(ExtractNavigationTargetsForQuest(q, manifest_));
    }
  }

  for (const auto& call : snapshot_.open_calls) {
    if (std::find(call.ids.begin(), call.ids.end(), e.id) != call.ids.end() ||
        matches_entry(call.text)) {
      summary.open_calls.push_back(&call);
      push_targets(ExtractNavigationTargets(call.text, manifest_));
    }
  }

  if (plan != nullptr) {
    for (const auto& pi : plan->route_items) {
      const bool direct_match =
          absl::EqualsIgnoreCase(pi.id, e.id) || matches_entry(pi.name);
      const bool needs_match = std::any_of(
          pi.needs.begin(), pi.needs.end(), [&](const core::PlanNeed& need) {
            return matches_entry(need.what) || matches_entry(need.step);
          });
      if (direct_match) {
        for (const auto& need : pi.needs) {
          summary.plan_needs.push_back(
              absl::StrCat(pi.name, " requires ", need.what,
                           need.step.empty() ? "" : " (" + need.step + ")"));
        }
        push_targets(ExtractNavigationTargets(
            absl::StrCat(pi.where, " ", pi.note), manifest_, pi.step));
      } else if (needs_match) {
        summary.plan_needs.push_back("Used by plan item: " + pi.name);
        push_targets(ExtractNavigationTargets(
            absl::StrCat(pi.where, " ", pi.note), manifest_, pi.step));
      }
    }
    for (const auto& rs : plan->route_steps) {
      if (matches_entry(rs.title) || matches_entry(rs.note)) {
        summary.plan_needs.push_back("Route step " + rs.id + ": " + rs.title);
        for (const auto& t : rs.targets) {
          push_targets(ExtractNavigationTargets(t, manifest_, rs.id));
        }
      }
    }
  }

  return summary;
}

bool ItemProgressionPanel::MatchesUpdateFilter(
    const PlanningBoardUpdate& update) const {
  switch (update_status_filter_) {
    case UpdateStatusFilter::kAll:
      break;
    case UpdateStatusFilter::kNeedsYou:
      if (update.status != "needs-you") {
        return false;
      }
      break;
    case UpdateStatusFilter::kBlocked:
      if (update.status != "blocked") {
        return false;
      }
      break;
    case UpdateStatusFilter::kWorking:
      if (update.status != "working") {
        return false;
      }
      break;
    case UpdateStatusFilter::kDone:
      if (update.status != "done") {
        return false;
      }
      break;
    case UpdateStatusFilter::kNote:
      if (update.status != "note") {
        return false;
      }
      break;
  }
  if (!search_query_.empty()) {
    bool hit = ContainsFold(update.agent, search_query_) ||
               ContainsFold(update.status, search_query_) ||
               ContainsFold(update.text, search_query_) ||
               ContainsFold(update.ref, search_query_) ||
               ContainsFold(update.board, search_query_) ||
               ContainsFold(update.folder, search_query_);
    for (const auto& id : update.ids) {
      if (hit) {
        break;
      }
      if (ContainsFold(id, search_query_)) {
        hit = true;
      } else if (const auto* entry = snapshot_.FindEntry(id)) {
        hit = ContainsFold(entry->name, search_query_);
      }
    }
    if (!hit) {
      return false;
    }
  }
  return true;
}

std::vector<const PlanningBoardUpdate*> ItemProgressionPanel::FilteredUpdates()
    const {
  std::vector<const PlanningBoardUpdate*> result;
  for (const auto& u : snapshot_.updates) {
    if (MatchesUpdateFilter(u)) {
      result.push_back(&u);
    }
  }
  return result;
}

void ItemProgressionPanel::DrawUsesView() {
  if (snapshot_.entries.empty()) {
    ImGui::TextDisabled("No progression entries loaded.");
    return;
  }

  // Resolve cached project plan if available for dependency enrichment.
  const core::ProjectPlan* active_plan = nullptr;
  if (auto* project = ContentRegistry::Context::current_project()) {
    const std::string ppath = project->PlanningFilePath();
    if (!ppath.empty()) {
      if (!cached_plan_attempted_ || cached_plan_path_ != ppath) {
        cached_plan_path_ = ppath;
        cached_plan_attempted_ = true;
        cached_project_plan_.reset();
        auto loaded = core::ProjectPlan::LoadFromFile(ppath);
        if (loaded.ok()) {
          cached_project_plan_ = std::move(*loaded);
        }
      }
      if (cached_project_plan_.has_value()) {
        active_plan = &(*cached_project_plan_);
      }
    }
  }

  if (selection_kind_ == SelectionKind::kItem && !selected_id_.empty()) {
    uses_item_id_ = selected_id_;
  }
  if (uses_item_id_.empty() || snapshot_.FindEntry(uses_item_id_) == nullptr) {
    uses_item_id_ = snapshot_.entries.front().id;
  }

  const float em = EmSize();
  const float list_w =
      std::min(ImGui::GetContentRegionAvail().x * 0.30f, em * 18.0f);
  if (ImGui::BeginChild("##uses_item_list",
                        ImVec2(std::max(em * 11.0f, list_w), 0.0f),
                        ImGuiChildFlags_Borders)) {
    ImGui::TextDisabled("Items");
    ImGui::Separator();
    for (const auto& e : snapshot_.entries) {
      if (!MatchesFilter(e)) {
        continue;
      }
      const bool is_cur = e.id == uses_item_id_;
      gui::IdScope row_id(e.id.c_str());
      DrawInlineIcon(e.icon, em * 1.15f);
      ImGui::SameLine();
      if (ImGui::Selectable(e.name.c_str(), is_cur)) {
        uses_item_id_ = e.id;
        SelectItem(e.id);
      }
    }
  }
  ImGui::EndChild();

  ImGui::SameLine();
  if (ImGui::BeginChild("##uses_detail", ImVec2(0.0f, 0.0f),
                        ImGuiChildFlags_Borders)) {
    const ItemUsageSummary summary =
        BuildItemUsageSummary(uses_item_id_, active_plan);
    if (summary.entry == nullptr) {
      ImGui::TextDisabled(
          "Select an item to inspect its dependencies and uses.");
    } else {
      const TrackerEntry& e = *summary.entry;
      DrawInlineIcon(e.icon, em * 1.85f);
      ImGui::SameLine();
      ImGui::Text("%s", e.name.c_str());
      SameLineIfFits(ImGui::CalcTextSize(KindDisplayLabel(e.kind).c_str()).x +
                     em * 1.1f);
      DrawPillBadge(KindDisplayLabel(e.kind).c_str(),
                    PillColorForButtonType(gui::ButtonType::Info));
      if (e.is_open) {
        SameLineIfFits(ImGui::CalcTextSize("OPEN").x + em * 1.1f);
        DrawPillBadge("OPEN", PillColorForButtonType(gui::ButtonType::Warning));
      } else if (e.is_landed) {
        SameLineIfFits(ImGui::CalcTextSize("LANDED").x + em * 1.1f);
        DrawPillBadge("LANDED",
                      PillColorForButtonType(gui::ButtonType::Success));
      }

      ImGui::TextDisabled("Pickup Beat: %s  |  Receipt: %s  |  SRAM: %s",
                          summary.pickup_beat
                              ? (summary.pickup_beat->short_label + " · " +
                                 summary.pickup_beat->label)
                                    .c_str()
                              : e.beat.c_str(),
                          e.receipt.empty() ? "-" : e.receipt.c_str(),
                          e.sram.empty() ? "-" : e.sram.c_str());
      ImGui::TextWrapped("Location: %s", e.location.c_str());
      if (!e.note.empty()) {
        ImGui::TextWrapped("Notes: %s", e.note.c_str());
      }

      ImGui::SeparatorText("Maps & Rooms (1-Click Jump)");
      if (summary.targets.empty()) {
        ImGui::TextDisabled("No explicit room/map targets extracted.");
      } else {
        for (size_t i = 0; i < summary.targets.size(); ++i) {
          const auto& t = summary.targets[i];
          gui::IdScope tid(static_cast<int>(i));
          const char* icon =
              t.kind == NavigationTarget::Kind::kDungeonRoom
                  ? ICON_MD_VIEW_MODULE
                  : (t.kind == NavigationTarget::Kind::kOverworldMap
                         ? ICON_MD_MAP
                         : ICON_MD_PUBLIC);
          const std::string btn = absl::StrFormat("%s %s", icon, t.label);
          if (i > 0) {
            SameLineIfFits(ButtonWidth(btn.c_str()));
          }
          if (CompactButton(btn.c_str())) {
            (void)DispatchProjectWorkflowTargetJump(t.target);
          }
        }
        SameLineIfFits(ButtonWidth(ICON_MD_PUBLIC " World Atlas"));
        if (CompactButton(ICON_MD_PUBLIC " World Atlas##uses_atlas")) {
          const auto& first = summary.targets.front();
          if (first.kind == NavigationTarget::Kind::kDungeonRoom &&
              first.numeric_id >= 0) {
            OracleAtlasBridge::Get().FocusDungeonRoom(first.numeric_id, e.name,
                                                      e.beat);
          } else if (first.kind == NavigationTarget::Kind::kOverworldMap &&
                     first.numeric_id >= 0) {
            OracleAtlasBridge::Get().FocusOverworldMap(first.numeric_id, e.name,
                                                       e.beat);
          } else {
            OracleAtlasBridge::Get().FocusBeat(e.beat);
          }
          OpenWorkflowPanel("oracle.world_atlas");
        }
      }

      ImGui::SeparatorText("Beat Dependencies & Route Needs");
      if (summary.dependent_beats.empty() && summary.plan_needs.empty()) {
        ImGui::TextDisabled(
            "No downstream beat gates or plan dependencies recorded.");
      } else {
        for (const auto* b : summary.dependent_beats) {
          gui::IdScope bid(b->id.c_str());
          if (CompactButton(b->short_label.c_str())) {
            focus_beat_id_ = b->id;
            active_view_ = ViewTab::kFocus;
            SelectBeat(b->id);
          }
          ImGui::SameLine();
          ImGui::TextWrapped("%s — Needs: %s", b->label.c_str(),
                             b->needs.c_str());
        }
        for (const auto& need_line : summary.plan_needs) {
          ImGui::BulletText("%s", need_line.c_str());
        }
      }

      if (!summary.upgrade_peers.empty()) {
        ImGui::SeparatorText("Upgrade Chain");
        for (size_t i = 0; i < summary.upgrade_peers.size(); ++i) {
          const auto* peer = summary.upgrade_peers[i];
          if (i > 0) {
            SameLineIfFits(ButtonWidth(peer->name.c_str()));
          }
          gui::IdScope pid(peer->id.c_str());
          if (CompactButton(peer->name.c_str())) {
            uses_item_id_ = peer->id;
            SelectItem(peer->id);
          }
        }
      }

      if (!summary.quests.empty()) {
        ImGui::SeparatorText("Quests");
        for (const auto* q : summary.quests) {
          gui::IdScope qid(q->quest_id.c_str());
          if (CompactButton(q->label.c_str())) {
            selection_kind_ = SelectionKind::kQuest;
            selected_id_ = q->quest_id;
          }
          if (!q->notes.empty()) {
            ImGui::SameLine();
            ImGui::TextDisabled("%s", q->notes.c_str());
          }
        }
      }

      if (!summary.open_calls.empty()) {
        ImGui::SeparatorText("Open Calls");
        for (const auto* c : summary.open_calls) {
          ImGui::BulletText("[%s] %s", c->key.c_str(), c->text.c_str());
        }
      }
    }
  }
  ImGui::EndChild();
}

void ItemProgressionPanel::DrawFocusView() {
  if (snapshot_.beats.empty()) {
    ImGui::TextDisabled("No story beats loaded.");
    return;
  }

  if (selection_kind_ == SelectionKind::kBeat && !selected_id_.empty()) {
    focus_beat_id_ = selected_id_;
  }
  int beat_idx = 0;
  if (!focus_beat_id_.empty()) {
    if (auto it = snapshot_.beat_index_by_id.find(focus_beat_id_);
        it != snapshot_.beat_index_by_id.end()) {
      beat_idx = it->second;
    }
  }
  beat_idx =
      std::clamp(beat_idx, 0, static_cast<int>(snapshot_.beats.size()) - 1);
  focus_beat_id_ = snapshot_.beats[static_cast<size_t>(beat_idx)].id;
  const TrackerBeat& beat = snapshot_.beats[static_cast<size_t>(beat_idx)];

  const float em = EmSize();
  // Top Beat Navigation Bar
  {
    gui::DisabledScope prev_dis(beat_idx <= 0);
    if (CompactButton(ICON_MD_CHEVRON_LEFT " Prev Beat")) {
      focus_beat_id_ = snapshot_.beats[static_cast<size_t>(beat_idx - 1)].id;
      SelectBeat(focus_beat_id_);
    }
  }
  const float combo_w =
      std::min(ImGui::GetContentRegionAvail().x * 0.45f, em * 18.0f);
  SameLineIfFits(combo_w);
  ImGui::SetNextItemWidth(combo_w);
  const std::string preview = absl::StrFormat("Act %d · %s (%s)", beat.act,
                                              beat.short_label, beat.label);
  if (ImGui::BeginCombo("##focus_beat_combo", preview.c_str())) {
    for (const auto& b : snapshot_.beats) {
      const bool sel = b.id == beat.id;
      const std::string opt =
          absl::StrFormat("Act %d · %s — %s", b.act, b.short_label, b.label);
      if (ImGui::Selectable(opt.c_str(), sel)) {
        focus_beat_id_ = b.id;
        SelectBeat(b.id);
      }
    }
    ImGui::EndCombo();
  }
  SameLineIfFits(ButtonWidth("Next Beat " ICON_MD_CHEVRON_RIGHT));
  {
    gui::DisabledScope next_dis(beat_idx + 1 >=
                                static_cast<int>(snapshot_.beats.size()));
    if (CompactButton("Next Beat " ICON_MD_CHEVRON_RIGHT)) {
      focus_beat_id_ = snapshot_.beats[static_cast<size_t>(beat_idx + 1)].id;
      SelectBeat(focus_beat_id_);
    }
  }
  SameLineIfFits(ButtonWidth(ICON_MD_PUBLIC " Highlight Beat in Atlas"));
  if (CompactButton(ICON_MD_PUBLIC " Highlight Beat in Atlas")) {
    OracleAtlasBridge::Get().FocusBeat(beat.id);
    OpenWorkflowPanel("oracle.world_atlas");
  }

  // Beat Header + Needs Prerequisite Banner
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  const ImVec4 banner_bg = gui::ConvertColorToImVec4(theme.surface);
  {
    gui::StyleColorGuard bg_guard(
        {{ImGuiCol_ChildBg, banner_bg},
         {ImGuiCol_Border, gui::ConvertColorToImVec4(theme.border)}});
    gui::StyleVarGuard card_vars(
        {{ImGuiStyleVar_ChildRounding, em * 0.42f},
         {ImGuiStyleVar_WindowPadding, ImVec2(em * 0.70f, em * 0.55f)}});
    if (ImGui::BeginChild(
            "##focus_needs_banner", ImVec2(0.0f, 0.0f),
            ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY)) {
      DrawPillBadge(
          absl::StrFormat("ACT %d · %s", beat.act, beat.short_label).c_str(),
          PillColorForButtonType(gui::ButtonType::Info));
      ImGui::SameLine();
      ImGui::Text("%s", beat.label.c_str());
      if (!beat.subtitle.empty()) {
        SameLineIfFits(ImGui::CalcTextSize(beat.subtitle.c_str()).x + em);
        ImGui::TextDisabled("(%s)", beat.subtitle.c_str());
      }
      DrawPillBadge("NEEDS", PillColorForButtonType(gui::ButtonType::Warning));
      ImGui::SameLine();
      ImGui::TextWrapped("%s", beat.needs.empty() ? "No prerequisites recorded"
                                                  : beat.needs.c_str());
      const auto beat_targets =
          ExtractNavigationTargetsForBeat(beat, snapshot_.entries, manifest_);
      DrawNavigationButtons(beat_targets, beat.id, beat.label);
    }
    ImGui::EndChild();
  }

  ImGui::Spacing();
  if (ImGui::BeginChild("##focus_items_scroll", ImVec2(0.0f, 0.0f), false)) {
    std::vector<const TrackerEntry*> planned_here;
    std::vector<const TrackerEntry*> early_here;
    std::vector<const TrackerEntry*> open_here;
    for (const auto& e : snapshot_.entries) {
      if (!MatchesFilter(e)) {
        continue;
      }
      if (e.beat == beat.id) {
        planned_here.push_back(&e);
        if (e.is_open) {
          open_here.push_back(&e);
        }
      } else if (e.earliest_index <= beat.index && beat.index < e.beat_index) {
        early_here.push_back(&e);
      }
    }

    auto draw_entry_card = [&](const TrackerEntry* ep, const char* tag) {
      const TrackerEntry& e = *ep;
      gui::IdScope card_id(absl::StrCat(tag, "_", e.id).c_str());
      gui::StyleColorGuard card_col(
          {{ImGuiCol_ChildBg, gui::ConvertColorToImVec4(theme.surface)},
           {ImGuiCol_Border, gui::ConvertColorToImVec4(theme.border)}});
      gui::StyleVarGuard card_var(
          {{ImGuiStyleVar_ChildRounding, em * 0.40f},
           {ImGuiStyleVar_WindowPadding, ImVec2(em * 0.65f, em * 0.50f)}});
      if (ImGui::BeginChild(
              "##card", ImVec2(0.0f, 0.0f),
              ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY)) {
        DrawInlineIcon(e.icon, em * 1.4f);
        ImGui::SameLine();
        if (CompactButton(e.name.c_str())) {
          SelectItem(e.id);
        }
        SameLineIfFits(ImGui::CalcTextSize(KindDisplayLabel(e.kind).c_str()).x +
                       em * 1.1f);
        DrawPillBadge(KindDisplayLabel(e.kind).c_str(),
                      PillColorForButtonType(gui::ButtonType::Info));
        if (e.is_open) {
          SameLineIfFits(ImGui::CalcTextSize("OPEN").x + em * 1.1f);
          DrawPillBadge("OPEN",
                        PillColorForButtonType(gui::ButtonType::Warning));
        } else if (e.is_landed) {
          SameLineIfFits(ImGui::CalcTextSize("LANDED").x + em * 1.1f);
          DrawPillBadge("LANDED",
                        PillColorForButtonType(gui::ButtonType::Success));
        }
        SameLineIfFits(ButtonWidth("Uses"));
        if (CompactButton("Uses")) {
          uses_item_id_ = e.id;
          active_view_ = ViewTab::kUses;
          SelectItem(e.id);
        }
        if (!e.location.empty()) {
          ImGui::TextWrapped("%s", e.location.c_str());
        }
        const auto targets = ExtractNavigationTargetsForEntry(e, manifest_);
        for (size_t i = 0; i < targets.size(); ++i) {
          gui::IdScope tid(static_cast<int>(i));
          const std::string jump_label = absl::StrFormat(
              "%s Open %s",
              targets[i].kind == NavigationTarget::Kind::kDungeonRoom
                  ? ICON_MD_VIEW_MODULE
                  : ICON_MD_MAP,
              targets[i].label);
          if (i > 0) {
            SameLineIfFits(ButtonWidth(jump_label.c_str()));
          }
          if (CompactButton(jump_label.c_str())) {
            (void)DispatchProjectWorkflowTargetJump(targets[i].target);
          }
        }
      }
      ImGui::EndChild();
    };

    ImGui::SeparatorText(absl::StrFormat("Planned at %s (%zu)",
                                         beat.short_label, planned_here.size())
                             .c_str());
    if (planned_here.empty()) {
      ImGui::TextDisabled("No items matching filter at this beat.");
    } else {
      for (const auto* ep : planned_here) {
        draw_entry_card(ep, "planned");
      }
    }

    if (!early_here.empty()) {
      ImGui::SeparatorText(
          absl::StrFormat("Reachable Early Here (%zu)", early_here.size())
              .c_str());
      for (const auto* ep : early_here) {
        draw_entry_card(ep, "early");
      }
    }

    if (!open_here.empty()) {
      ImGui::SeparatorText(
          absl::StrFormat("Open / Needs Design Here (%zu)", open_here.size())
              .c_str());
      for (const auto* ep : open_here) {
        draw_entry_card(ep, "open");
      }
    }
  }
  ImGui::EndChild();
}

void ItemProgressionPanel::DrawUpdatesView() {
  struct StatusPillDef {
    UpdateStatusFilter filter;
    const char* status_key;
    const char* label;
    gui::ButtonType badge_type;
  };
  static constexpr StatusPillDef kPills[] = {
      {UpdateStatusFilter::kAll, "", "All", gui::ButtonType::Default},
      {UpdateStatusFilter::kNeedsYou, "needs-you", "Needs You",
       gui::ButtonType::Error},
      {UpdateStatusFilter::kBlocked, "blocked", "Blocked",
       gui::ButtonType::Error},
      {UpdateStatusFilter::kWorking, "working", "Working",
       gui::ButtonType::Info},
      {UpdateStatusFilter::kDone, "done", "Done", gui::ButtonType::Success},
      {UpdateStatusFilter::kNote, "note", "Note", gui::ButtonType::Default},
  };

  auto count_status = [&](const char* key) {
    if (key[0] == '\0') {
      return static_cast<int>(snapshot_.updates.size());
    }
    int n = 0;
    for (const auto& u : snapshot_.updates) {
      if (u.status == key) {
        ++n;
      }
    }
    return n;
  };

  const float em = EmSize();
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  const ImVec4 accent_col = gui::ConvertColorToImVec4(theme.accent);
  const ImVec4 surface_col = gui::ConvertColorToImVec4(theme.surface);

  for (size_t i = 0; i < std::size(kPills); ++i) {
    const std::string pill_lbl = absl::StrFormat(
        "%s (%d)", kPills[i].label, count_status(kPills[i].status_key));
    if (i > 0) {
      SameLineIfFits(ButtonWidth(pill_lbl.c_str()));
    }
    const bool active = update_status_filter_ == kPills[i].filter;
    if (ChipButton(pill_lbl.c_str(), active,
                   active ? accent_col : surface_col)) {
      update_status_filter_ = kPills[i].filter;
    }
  }

  ImGui::Separator();
  const auto visible = FilteredUpdates();
  if (visible.empty()) {
    ImGui::TextDisabled(snapshot_.updates_loaded
                            ? "No updates match the active filter."
                            : "No updates.jsonl found in planning_board.");
    return;
  }

  if (ImGui::BeginChild("##updates_feed_scroll", ImVec2(0.0f, 0.0f), false)) {
    for (size_t idx = 0; idx < visible.size(); ++idx) {
      const auto& u = *visible[idx];
      gui::IdScope uid(static_cast<int>(idx));
      gui::StyleColorGuard card_col(
          {{ImGuiCol_ChildBg, surface_col},
           {ImGuiCol_Border, gui::ConvertColorToImVec4(theme.border)}});
      gui::StyleVarGuard card_var(
          {{ImGuiStyleVar_ChildRounding, em * 0.40f},
           {ImGuiStyleVar_WindowPadding, ImVec2(em * 0.65f, em * 0.50f)}});
      if (ImGui::BeginChild(
              "##upd_card", ImVec2(0.0f, 0.0f),
              ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY)) {
        gui::ButtonType btype = gui::ButtonType::Default;
        if (u.status == "needs-you") {
          btype = gui::ButtonType::Warning;
        } else if (u.status == "blocked") {
          btype = gui::ButtonType::Error;
        } else if (u.status == "working") {
          btype = gui::ButtonType::Info;
        } else if (u.status == "done") {
          btype = gui::ButtonType::Success;
        }
        DrawPillBadge(u.status.empty() ? "note" : u.status.c_str(),
                      PillColorForButtonType(btype));
        ImGui::SameLine();
        ImGui::Text("%s", u.agent.empty() ? "agent" : u.agent.c_str());
        if (!u.ts.empty()) {
          SameLineIfFits(ImGui::CalcTextSize(u.ts.c_str()).x + em);
          ImGui::TextDisabled("· %s", u.ts.c_str());
        }
        if (!u.board.empty()) {
          const std::string brd = "board:" + u.board;
          SameLineIfFits(ImGui::CalcTextSize(brd.c_str()).x + em * 1.1f);
          DrawPillBadge(brd.c_str(),
                        PillColorForButtonType(gui::ButtonType::Info));
        }
        ImGui::TextWrapped("%s", u.text.c_str());

        if (!u.ids.empty()) {
          for (size_t j = 0; j < u.ids.size(); ++j) {
            const std::string& item_id = u.ids[j];
            gui::IdScope iid(item_id.c_str());
            if (const auto* entry = snapshot_.FindEntry(item_id)) {
              if (j > 0) {
                SameLineIfFits(ButtonWidth(entry->short_name.c_str()));
              }
              if (CompactButton(entry->short_name.c_str())) {
                SelectItem(entry->id);
                uses_item_id_ = entry->id;
              }
            } else if (const auto* beat = snapshot_.FindBeat(item_id)) {
              if (j > 0) {
                SameLineIfFits(ButtonWidth(beat->short_label.c_str()));
              }
              if (CompactButton(beat->short_label.c_str())) {
                SelectBeat(beat->id);
                focus_beat_id_ = beat->id;
              }
            } else {
              if (j > 0) {
                SameLineIfFits(ButtonWidth(item_id.c_str()));
              }
              if (CompactButton(item_id.c_str())) {
                SelectItem(item_id);
              }
            }
          }
        }

        const auto targets = ExtractNavigationTargets(u.text, manifest_);
        for (size_t j = 0; j < targets.size(); ++j) {
          const std::string lbl =
              absl::StrCat(ICON_MD_OPEN_IN_NEW " ", targets[j].label);
          if (j > 0) {
            SameLineIfFits(ButtonWidth(lbl.c_str()));
          }
          gui::IdScope tid(static_cast<int>(j));
          if (CompactButton(lbl.c_str())) {
            (void)DispatchProjectWorkflowTargetJump(targets[j].target);
          }
        }

        if (!u.ref.empty()) {
          ImGui::TextDisabled("Ref: %s", u.ref.c_str());
          SameLineIfFits(ImGui::GetFrameHeight());
          if (gui::CenteredIconButton(ICON_MD_CONTENT_COPY "##copy_upd_ref",
                                      ImGui::GetFrameHeight())) {
            ImGui::SetClipboardText(u.ref.c_str());
          }
        }
      }
      ImGui::EndChild();
    }
  }
  ImGui::EndChild();
}

REGISTER_PANEL(ItemProgressionPanel);

}  // namespace yaze::editor
