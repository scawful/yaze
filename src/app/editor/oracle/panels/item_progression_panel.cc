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
#include "app/editor/registry/content_registry.h"
#include "app/gfx/resource/arena.h"
#include "app/gui/core/color.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/theme_manager.h"
#include "app/gui/core/ui_helpers.h"
#include "app/gui/widgets/centered_icon_button.h"
#include "app/gui/widgets/empty_state.h"
#include "core/project.h"
#include "imgui/misc/cpp/imgui_stdlib.h"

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

void ItemProgressionPanel::LoadFromDirectory(const std::filesystem::path& dir) {
  ReleaseIconTextures();
  board_dir_ = dir;
  initialized_ = true;
  (void)LoadPlanningBoardSnapshot(board_dir_, &snapshot_);
  RebuildIconTextures();
  phase_fit_pending_ = true;
  ladder_fit_pending_ = true;
  story_fit_pending_ = true;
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
    RebuildIconTextures();
  }
}

void ItemProgressionPanel::RefreshFromBoard() {
  auto* project = ContentRegistry::Context::current_project();
  if (board_dir_.empty()) {
    board_dir_ = ResolvePlanningBoardDir(project);
  }
  ReleaseIconTextures();
  (void)LoadPlanningBoardSnapshot(board_dir_, &snapshot_);
  RebuildIconTextures();
  status_banner_ =
      snapshot_.atlas_loaded
          ? absl::StrFormat("Refreshed %zu entries across %zu beats",
                            snapshot_.entries.size(), snapshot_.beats.size())
          : "Board refreshed (atlas.json missing)";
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
  draw->AddRectFilled(min, max, fallback_color, 3.0f);
  const ImVec2 ts = ImGui::CalcTextSize(glyph);
  const ImVec2 pos(min.x + (max.x - min.x - ts.x) * 0.5f,
                   min.y + (max.y - min.y - ts.y) * 0.5f);
  draw->AddText(pos, ToU32(gui::ConvertColorToImVec4(theme.text_primary)),
                glyph);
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

  DrawWorkflowPanelStrip("oracle.item_progression");
  DrawHoverDetailsToggle(&show_hover_details_, "##ItemProgHover");
  ImGui::Separator();

  if (!snapshot_.board_dir_exists) {
    gui::DrawEmptyState(
        {ICON_MD_TIMELINE, "Planning Board Not Found",
         "Set ORACLE_PLANNING_BOARD_DIR or open an Oracle project to load "
         "atlas.json and world_life.json.",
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

  const bool has_inspector = selection_kind_ != SelectionKind::kNone;
  const float avail_h = ImGui::GetContentRegionAvail().y;
  const float inspector_h =
      has_inspector ? std::clamp(avail_h * 0.30f, 155.0f, 240.0f) : 0.0f;
  const float main_h =
      std::max(140.0f, avail_h - inspector_h - (has_inspector ? 6.0f : 0.0f));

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
    if (ImGui::BeginChild("##prog_inspector", ImVec2(0.0f, inspector_h),
                          ImGuiChildFlags_Borders)) {
      DrawDetailInspector();
    }
    ImGui::EndChild();
  }
}

void ItemProgressionPanel::DrawToolbar() {
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  const ImVec4 accent_col = gui::ConvertColorToImVec4(theme.accent);

  // Row 1: View style tabs + actions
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
      {ViewTab::kQuestsAndTrading, "Quests & Trading"},
      {ViewTab::kUses, "Uses"},
      {ViewTab::kFocus, "Focus"},
      {ViewTab::kUpdates, "Updates"},
  };
  for (size_t i = 0; i < std::size(kTabs); ++i) {
    if (i > 0)
      ImGui::SameLine();
    const bool active = active_view_ == kTabs[i].tab;
    gui::StyleColorGuard g(
        {{ImGuiCol_Button,
          active ? accent_col : gui::ConvertColorToImVec4(theme.surface)},
         {ImGuiCol_Text,
          active
              ? gui::TextColorForFill(
                    accent_col, gui::ConvertColorToImVec4(theme.text_primary),
                    gui::ConvertColorToImVec4(theme.background))
              : gui::ConvertColorToImVec4(theme.text_primary)}});
    std::string label = kTabs[i].label;
    if (kTabs[i].tab == ViewTab::kUpdates && !snapshot_.updates.empty()) {
      label = absl::StrFormat("Updates (%zu)", snapshot_.updates.size());
    }
    if (ImGui::SmallButton(label.c_str())) {
      active_view_ = kTabs[i].tab;
    }
  }

  ImGui::SameLine();
  ImGui::SetNextItemWidth(
      std::min(ImGui::GetContentRegionAvail().x, ImGui::GetFontSize() * 14.0f));
  ImGui::InputTextWithHint("##prog_q", "Search items, rooms, updates...",
                           &search_query_);
  if (!search_query_.empty()) {
    ImGui::SameLine();
    if (gui::CenteredIconButton(ICON_MD_CLEAR "##clear_prog_q",
                                ImGui::GetFrameHeight())) {
      search_query_.clear();
    }
  }

  if (active_view_ == ViewTab::kPhaseBeats ||
      active_view_ == ViewTab::kLadders ||
      active_view_ == ViewTab::kStoryGraph) {
    float* zoom_ptr = &phase_zoom_;
    bool* fit_ptr = &phase_fit_pending_;
    if (active_view_ == ViewTab::kLadders) {
      zoom_ptr = &ladder_zoom_;
      fit_ptr = &ladder_fit_pending_;
    } else if (active_view_ == ViewTab::kStoryGraph) {
      zoom_ptr = &story_zoom_;
      fit_ptr = &story_fit_pending_;
    }
    ImGui::SameLine();
    if (ImGui::SmallButton("-##prog_zout")) {
      *zoom_ptr = std::clamp(*zoom_ptr * 0.85f, 0.25f, 2.5f);
    }
    ImGui::SameLine();
    if (ImGui::SmallButton("Fit##prog_zfit")) {
      *fit_ptr = true;
    }
    ImGui::SameLine();
    if (ImGui::SmallButton("+##prog_zin")) {
      *zoom_ptr = std::clamp(*zoom_ptr * 1.15f, 0.25f, 2.5f);
    }
    ImGui::SameLine();
    ImGui::TextDisabled("%.0f%%", *zoom_ptr * 100.0f);
  }

  ImGui::SameLine();
  if (ImGui::SmallButton(ICON_MD_REFRESH " Refresh from Board")) {
    RefreshFromBoard();
  }
  ImGui::SameLine();
  if (ImGui::SmallButton(
          absl::StrFormat("Open Calls (%zu)", snapshot_.open_calls.size())
              .c_str())) {
    show_open_calls_ = !show_open_calls_;
  }
  ImGui::SameLine();
  if (ImGui::SmallButton(ICON_MD_PUBLIC " World Atlas")) {
    if (selection_kind_ == SelectionKind::kBeat && !selected_id_.empty()) {
      OracleAtlasBridge::Get().FocusBeat(selected_id_);
    }
    OpenWorkflowPanel("oracle.world_atlas");
  }

  // Row 2: Kind filter chips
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
    if (i > 0)
      ImGui::SameLine();
    const bool selected = kind_filter_ == kChips[i].filter;
    ImVec4 col = kChips[i].kind_key[0] != '\0'
                     ? ColorForKind(kChips[i].kind_key)
                     : (kChips[i].filter == KindFilter::kOpenOnly
                            ? gui::ConvertColorToImVec4(theme.warning)
                            : (kChips[i].filter == KindFilter::kLandedOnly
                                   ? gui::ConvertColorToImVec4(theme.success)
                                   : accent_col));
    gui::StyleColorGuard guard(
        {{ImGuiCol_Button,
          selected ? WithAlpha(col, 0.85f) : WithAlpha(col, 0.16f)},
         {ImGuiCol_Border, WithAlpha(col, 0.7f)},
         {ImGuiCol_Text,
          selected ? gui::TextColorForFill(
                         col, gui::ConvertColorToImVec4(theme.text_primary),
                         gui::ConvertColorToImVec4(theme.background))
                   : gui::ConvertColorToImVec4(theme.text_primary)}});
    if (ImGui::SmallButton(kChips[i].label)) {
      kind_filter_ = kChips[i].filter;
    }
  }
  if (active_view_ == ViewTab::kPhaseBeats) {
    ImGui::SameLine();
    ImGui::Checkbox("Early ghost indicators", &show_early_ghosts_);
  }
  if (!status_banner_.empty()) {
    ImGui::SameLine();
    ImGui::TextDisabled("%s", status_banner_.c_str());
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

  const float font_scale = std::max(0.85f, ImGui::GetFontSize() / 14.0f);
  const BeatPhaseGraphLayout layout = ComputeBeatPhaseGraphLayout(
      snapshot_, 214.0f * font_scale, 18.0f * font_scale, 44.0f * font_scale,
      6.0f * font_scale, 68.0f * font_scale);

  const ImVec2 canvas_pos = ImGui::GetCursorScreenPos();
  const ImVec2 canvas_size = ImGui::GetContentRegionAvail();
  if (canvas_size.x < 40.0f || canvas_size.y < 40.0f)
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
    draw->AddRectFilled(p0, p1, ToU32(WithAlpha(ac, 0.16f)), 6.0f);
    draw->AddRect(p0, p1, ToU32(WithAlpha(ac, 0.7f)), 6.0f, 1.5f);
    const float fs = std::clamp(13.0f * phase_zoom_, 8.0f, 18.0f);
    if (fs >= 8.5f) {
      const std::string title = absl::StrCat(act.name, " — ", act.subtitle);
      draw->AddText(nullptr, fs, ImVec2(p0.x + 8.0f, p0.y + 8.0f),
                    ToU32(gui::ConvertColorToImVec4(theme.text_primary)),
                    title.c_str());
    }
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
        is_beat_hl ? WithAlpha(act_col, 0.18f)
                   : (in_item_window
                          ? WithAlpha(ColorForKind(sel_entry->kind), 0.14f)
                          : WithAlpha(gui::ConvertColorToImVec4(theme.surface),
                                      0.55f));
    draw->AddRectFilled(c0, c1, ToU32(bg), 6.0f);
    draw->AddRect(c0, c1,
                  ToU32(is_beat_hl || in_item_window
                            ? WithAlpha(act_col, 0.9f)
                            : gui::ConvertColorToImVec4(theme.border)),
                  6.0f, is_beat_hl ? 2.0f : 1.0f);

    // Header
    const ImVec2 h0 = to_screen(col.header_rect.x, col.header_rect.y);
    const ImVec2 h1 = to_screen(col.header_rect.x + col.header_rect.w,
                                col.header_rect.y + col.header_rect.h);
    draw->AddRectFilled(h0, h1, ToU32(WithAlpha(act_col, 0.22f)), 6.0f);
    draw->AddLine(ImVec2(h0.x, h1.y), ImVec2(h1.x, h1.y),
                  ToU32(WithAlpha(act_col, 0.65f)), 1.5f);

    const float h_fs = std::clamp(13.0f * phase_zoom_, 7.0f, 18.0f);
    const float sub_fs = std::clamp(10.0f * phase_zoom_, 6.0f, 14.0f);
    if (h_fs >= 7.5f) {
      draw->AddText(nullptr, h_fs, ImVec2(h0.x + 7.0f, h0.y + 5.0f),
                    ToU32(act_col), beat.short_label.c_str());
    }
    if (sub_fs >= 7.0f) {
      draw->AddText(nullptr, sub_fs,
                    ImVec2(h0.x + 7.0f, h0.y + 22.0f * phase_zoom_),
                    ToU32(gui::ConvertColorToImVec4(theme.text_primary)),
                    beat.label.c_str());
      const std::string needs = "needs: " + beat.needs;
      draw->AddText(nullptr, sub_fs * 0.92f,
                    ImVec2(h0.x + 7.0f, h0.y + 39.0f * phase_zoom_),
                    ToU32(gui::ConvertColorToImVec4(theme.text_secondary)),
                    needs.c_str());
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
    draw->AddRectFilled(
        e0, e1,
        ToU32(WithAlpha(gui::ConvertColorToImVec4(theme.surface), 0.45f)),
        6.0f);
    draw->AddRect(e0, e1, ToU32(gui::ConvertColorToImVec4(theme.border)), 6.0f);
    draw->AddText(ImVec2(e0.x + 8.0f, e0.y + 5.0f),
                  ToU32(ColorForKind("maple")),
                  "MAPLE STORY EVENTS (ambushes, not inventory)");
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
    draw->AddRectFilled(p0, p1, ToU32(WithAlpha(kc, alpha)), 5.0f);
    // Left kind stripe
    draw->AddRectFilled(p0,
                        ImVec2(p0.x + std::max(3.0f, 4.0f * phase_zoom_), p1.y),
                        ToU32(WithAlpha(kc, dim ? 0.35f : 0.95f)), 2.0f);
    draw->AddRect(
        p0, p1,
        ToU32(is_sel ? gui::ConvertColorToImVec4(theme.selection_primary)
                     : WithAlpha(kc, dim ? 0.30f : 0.75f)),
        5.0f, is_sel ? 2.2f : 1.0f);

    const float pad = 6.0f * phase_zoom_;
    const float icon_sz = std::clamp(22.0f * phase_zoom_, 10.0f, 28.0f);
    const ImVec2 ic0(p0.x + pad + 2.0f, p0.y + (p1.y - p0.y - icon_sz) * 0.5f);
    DrawIconOrGlyph(draw, e->icon, ic0,
                    ImVec2(ic0.x + icon_sz, ic0.y + icon_sz),
                    ToU32(WithAlpha(kc, 0.85f)));

    const float fs = std::clamp(12.0f * phase_zoom_, 6.5f, 16.0f);
    if (fs >= 7.0f) {
      const float tx = ic0.x + icon_sz + 6.0f;
      draw->AddText(
          nullptr, fs, ImVec2(tx, p0.y + 4.0f * phase_zoom_),
          ToU32(WithAlpha(gui::ConvertColorToImVec4(theme.text_primary),
                          dim ? 0.45f : 1.0f)),
          e->short_name.c_str());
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
      if (!sub.empty()) {
        const ImVec4 sub_col =
            e->is_open
                ? gui::ConvertColorToImVec4(theme.warning)
                : (e->is_landed
                       ? gui::ConvertColorToImVec4(theme.success)
                       : gui::ConvertColorToImVec4(theme.text_secondary));
        draw->AddText(
            nullptr, fs * 0.85f, ImVec2(tx, p0.y + 21.0f * phase_zoom_),
            ToU32(WithAlpha(sub_col, dim ? 0.45f : 0.95f)), sub.c_str());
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

  const auto& lanes = GetTrackerLanesMetadata();
  const int cols = static_cast<int>(snapshot_.beats.size()) + 1;
  if (ImGui::BeginTable("##lanes_tbl", cols,
                        ImGuiTableFlags_Borders | ImGuiTableFlags_ScrollX |
                            ImGuiTableFlags_ScrollY | ImGuiTableFlags_RowBg)) {
    ImGui::TableSetupScrollFreeze(1, 1);
    ImGui::TableSetupColumn("Lane", ImGuiTableColumnFlags_WidthFixed, 145.0f);
    for (const auto& b : snapshot_.beats) {
      ImGui::TableSetupColumn(b.short_label.c_str(),
                              ImGuiTableColumnFlags_WidthFixed, 150.0f);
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
          DrawInlineIcon(e.icon, 16.0f);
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
  const float font_scale = std::max(0.85f, ImGui::GetFontSize() / 14.0f);
  const UpgradeLadderLayout layout = ComputeUpgradeLadderLayout(
      snapshot_, 156.0f * font_scale, 168.0f * font_scale, 44.0f * font_scale,
      36.0f * font_scale, 14.0f * font_scale);

  const ImVec2 canvas_pos = ImGui::GetCursorScreenPos();
  const ImVec2 canvas_size = ImGui::GetContentRegionAvail();
  if (canvas_size.x < 40.0f || canvas_size.y < 40.0f)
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

    draw->AddRectFilled(
        t0, t1,
        ToU32(WithAlpha(gui::ConvertColorToImVec4(theme.surface), 0.50f)),
        6.0f);
    draw->AddRect(t0, t1, ToU32(WithAlpha(kc, 0.45f)), 6.0f);

    const float lbl_fs = std::clamp(13.0f * ladder_zoom_, 7.5f, 18.0f);
    if (lbl_fs >= 7.5f) {
      draw->AddText(nullptr, lbl_fs, ImVec2(t0.x + 10.0f, t0.y + 10.0f),
                    ToU32(kc), track.label.c_str());
      if (track.dashed) {
        draw->AddText(nullptr, lbl_fs * 0.8f,
                      ImVec2(t0.x + 10.0f, t0.y + 26.0f * ladder_zoom_),
                      ToU32(gui::ConvertColorToImVec4(theme.text_secondary)),
                      "separate slots");
      }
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
          5.0f);
      draw->AddRect(
          p0, p1,
          ToU32(sel ? gui::ConvertColorToImVec4(theme.selection_primary)
                    : WithAlpha(kc, dim ? 0.3f : 0.85f)),
          5.0f, sel ? 2.2f : 1.2f);

      const float icon_sz = std::clamp(20.0f * ladder_zoom_, 10.0f, 26.0f);
      const ImVec2 ic0(p0.x + 6.0f * ladder_zoom_,
                       p0.y + (p1.y - p0.y - icon_sz) * 0.5f);
      DrawIconOrGlyph(draw, e->icon, ic0,
                      ImVec2(ic0.x + icon_sz, ic0.y + icon_sz),
                      ToU32(WithAlpha(kc, 0.85f)));
      const float fs = std::clamp(11.5f * ladder_zoom_, 7.0f, 15.0f);
      if (fs >= 7.0f) {
        const float tx = ic0.x + icon_sz + 5.0f;
        draw->AddText(nullptr, fs, ImVec2(tx, p0.y + 5.0f * ladder_zoom_),
                      ToU32(gui::ConvertColorToImVec4(theme.text_primary)),
                      e->short_name.c_str());
        draw->AddText(nullptr, fs * 0.85f,
                      ImVec2(tx, p0.y + 21.0f * ladder_zoom_),
                      ToU32(gui::ConvertColorToImVec4(theme.text_secondary)),
                      node.beat_short.c_str());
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

  // Interactive Act I -> II -> III DAG connecting beats & HackManifest story_events
  const ImVec2 canvas_pos = ImGui::GetCursorScreenPos();
  const ImVec2 canvas_size = ImGui::GetContentRegionAvail();
  if (canvas_size.x < 40.0f || canvas_size.y < 40.0f)
    return;

  constexpr float kNodeW = 210.0f;
  constexpr float kNodeH = 92.0f;
  constexpr float kGapX = 48.0f;
  constexpr float kRowGapY = 128.0f;
  const float total_w = 1320.0f;
  const float total_h = 540.0f;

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

  // Position beats in 3 Act tiers (Act I row 0, Act II row 1, Act III row 2)
  std::vector<RectF> beat_rects(snapshot_.beats.size());
  std::array<int, 3> col_per_act = {0, 0, 0};
  for (size_t i = 0; i < snapshot_.beats.size(); ++i) {
    const int act_idx = std::clamp(snapshot_.beats[i].act - 1, 0, 2);
    const int col_idx = col_per_act[static_cast<size_t>(act_idx)]++;
    beat_rects[i] = {
        36.0f + static_cast<float>(col_idx) * (kNodeW + kGapX),
        48.0f + static_cast<float>(act_idx) * (kNodeH + kRowGapY),
        kNodeW,
        kNodeH,
    };
  }

  ImDrawList* draw = ImGui::GetWindowDrawList();
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  draw->PushClipRect(
      canvas_pos,
      ImVec2(canvas_pos.x + canvas_size.x, canvas_pos.y + canvas_size.y), true);
  draw->AddRectFilled(
      canvas_pos,
      ImVec2(canvas_pos.x + canvas_size.x, canvas_pos.y + canvas_size.y),
      ToU32(gui::ConvertColorToImVec4(theme.background)));

  // Act lane labels
  for (const auto& act : GetTrackerActsMetadata()) {
    const float wy =
        20.0f + static_cast<float>(act.act - 1) * (kNodeH + kRowGapY);
    const ImVec2 lp = to_screen(36.0f, wy);
    draw->AddText(lp, ToU32(ColorForAct(act.act)),
                  absl::StrCat(act.name, " — ", act.subtitle).c_str());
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
    DrawBezierArrow(
        draw, p1, p2,
        ToU32(WithAlpha(gui::ConvertColorToImVec4(theme.text_secondary), 0.7f)),
        1.8f, story_zoom_);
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
                        7.0f);
    draw->AddRect(p0, p1,
                  ToU32(sel ? gui::ConvertColorToImVec4(theme.selection_primary)
                            : WithAlpha(ac, 0.85f)),
                  7.0f, sel ? 2.5f : 1.4f);

    const float fs = std::clamp(13.0f * story_zoom_, 7.0f, 18.0f);
    if (fs >= 7.5f) {
      draw->AddText(nullptr, fs, ImVec2(p0.x + 8.0f, p0.y + 6.0f), ToU32(ac),
                    b.short_label.c_str());
      draw->AddText(nullptr, fs * 0.88f,
                    ImVec2(p0.x + 8.0f, p0.y + 24.0f * story_zoom_),
                    ToU32(gui::ConvertColorToImVec4(theme.text_primary)),
                    b.label.c_str());
      std::string meta =
          absl::StrFormat("%d items | needs: %s", item_count, b.needs);
      if (manifest_events > 0) {
        absl::StrAppend(&meta,
                        absl::StrFormat(" | %d events", manifest_events));
      }
      draw->AddText(
          nullptr, fs * 0.78f, ImVec2(p0.x + 8.0f, p0.y + 48.0f * story_zoom_),
          ToU32(gui::ConvertColorToImVec4(theme.text_secondary)), meta.c_str());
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
      DrawInlineIcon(e->icon, 16.0f);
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
        gui::StatusBadge("OPEN", gui::ButtonType::Warning);
      } else if (e->is_landed) {
        gui::StatusBadge("LANDED", gui::ButtonType::Success);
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
  static constexpr const char* kCats[] = {"all",     "main",    "side",
                                          "trading", "upgrade", "minigame"};
  for (size_t i = 0; i < std::size(kCats); ++i) {
    if (i > 0)
      ImGui::SameLine();
    const bool active = quest_category_filter_ == kCats[i];
    if (gui::ToggleButton(kCats[i], active)) {
      quest_category_filter_ = kCats[i];
    }
  }
  ImGui::SameLine();
  ImGui::Checkbox("Scheduled NPCs only", &quest_scheduled_only_);

  if (ImGui::BeginTable("##quests_tbl", 6,
                        ImGuiTableFlags_RowBg | ImGuiTableFlags_Borders |
                            ImGuiTableFlags_ScrollY |
                            ImGuiTableFlags_Resizable)) {
    ImGui::TableSetupScrollFreeze(0, 1);
    ImGui::TableSetupColumn("Quest");
    ImGui::TableSetupColumn("Category", ImGuiTableColumnFlags_WidthFixed,
                            76.0f);
    ImGui::TableSetupColumn("Status", ImGuiTableColumnFlags_WidthFixed, 74.0f);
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
      gui::StatusBadge(q.status.c_str(), btype);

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
        if (mi > 0)
          ImGui::SameLine();
        const std::string& mk = q.map_keys[mi];
        if (ImGui::SmallButton(mk.c_str())) {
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
  ImGui::TextWrapped(
      "Yoshi Doll -> Church Bottle #4 trading sequence (%zu steps). Click a "
      "step to inspect dialogue, schedule, and jump to its map.",
      snapshot_.trading_chain.size());
  ImGui::Separator();

  if (ImGui::BeginChild("##trading_chain_scroll", ImVec2(0, 0), false)) {
    const float card_w = 240.0f;
    const float avail_w = ImGui::GetContentRegionAvail().x;
    const int cols = std::max(1, static_cast<int>(avail_w / (card_w + 34.0f)));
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
          ImGuiCol_Border,
          sel ? gui::ConvertColorToImVec4(theme.selection_primary)
              : gui::ConvertColorToImVec4(theme.border));
      if (ImGui::BeginChild("##tcard", ImVec2(card_w, 128.0f),
                            ImGuiChildFlags_Borders)) {
        ImGui::Text("Step %d  (%s)", step.step, step.hex.c_str());
        ImGui::SameLine();
        gui::StatusBadge(step.status.c_str(), step.status == "shipped"
                                                  ? gui::ButtonType::Success
                                                  : gui::ButtonType::Info);
        gui::ColoredText(step.item_label.c_str(),
                         gui::ConvertColorToImVec4(theme.accent));
        ImGui::TextWrapped("%s", step.npc_label.c_str());
        if (!step.schedule.empty()) {
          ImGui::TextDisabled("Timed: %02d:00-%02d:00",
                              step.schedule.front().start_hour,
                              step.schedule.front().end_hour);
        }
        if (ImGui::SmallButton("Inspect")) {
          selection_kind_ = SelectionKind::kTradingStep;
          selected_step_num_ = step.step;
          selected_id_ = step.item_label;
        }
        if (!step.map_key.empty()) {
          ImGui::SameLine();
          if (ImGui::SmallButton(step.map_key.c_str())) {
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
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  const ImVec4 day_col = gui::ConvertColorToImVec4(theme.warning);
  const ImVec4 night_col = gui::ConvertColorToImVec4(theme.info);

  ImGui::Text("Bombers' Notebook 24-Hour Timelines (%zu NPCs)",
              snapshot_.scheduled_npc_ids.size());
  ImGui::SameLine();
  ImGui::TextDisabled("06:00-17:59 Day  |  18:00-05:59 Night");

  const float tl_h = std::min(240.0f, ImGui::GetContentRegionAvail().y * 0.45f);
  if (ImGui::BeginChild("##sched_timelines", ImVec2(0, tl_h),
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
          std::max(240.0f, ImGui::GetContentRegionAvail().x - 8.0f);
      const float bar_h = 24.0f;
      ImDrawList* draw = ImGui::GetWindowDrawList();

      draw->AddRectFilled(
          bar_pos, ImVec2(bar_pos.x + bar_w, bar_pos.y + bar_h),
          ToU32(WithAlpha(gui::ConvertColorToImVec4(theme.surface), 0.7f)),
          4.0f);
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
          draw->AddRectFilled(ImVec2(x0 + 1.0f, bar_pos.y + 3.0f),
                              ImVec2(x1 - 1.0f, bar_pos.y + bar_h - 3.0f),
                              ToU32(WithAlpha(seg_col, 0.45f)), 3.0f);
          draw->AddRect(ImVec2(x0 + 1.0f, bar_pos.y + 3.0f),
                        ImVec2(x1 - 1.0f, bar_pos.y + bar_h - 3.0f),
                        ToU32(seg_col), 3.0f);
          if ((x1 - x0) > 28.0f) {
            draw->AddText(ImVec2(x0 + 4.0f, bar_pos.y + 4.0f),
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
      ImGui::Dummy(ImVec2(bar_w, bar_h + 2.0f));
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
  ImGui::SameLine();
  ImGui::Checkbox("Only Day/Night diffs", &day_night_diffs_only_);

  if (ImGui::BeginTable("##day_night_tbl", 4,
                        ImGuiTableFlags_RowBg | ImGuiTableFlags_Borders |
                            ImGuiTableFlags_ScrollY |
                            ImGuiTableFlags_Resizable)) {
    ImGui::TableSetupScrollFreeze(0, 1);
    ImGui::TableSetupColumn("Area", ImGuiTableColumnFlags_WidthFixed, 175.0f);
    ImGui::TableSetupColumn("Counts", ImGuiTableColumnFlags_WidthFixed, 145.0f);
    ImGui::TableSetupColumn("Night Changes (+Added / -Removed)");
    ImGui::TableSetupColumn("Jump", ImGuiTableColumnFlags_WidthFixed, 110.0f);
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
        if (ImGui::SmallButton("OW")) {
          (void)DispatchProjectWorkflowTargetJump(targets.front().target);
        }
        ImGui::SameLine();
        if (ImGui::SmallButton("Atlas")) {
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
  if (ImGui::BeginChild("##open_calls_drawer", ImVec2(0.0f, 125.0f),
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
    if (ImGui::SmallButton(label.c_str())) {
      (void)DispatchProjectWorkflowTargetJump(
          absl::StrFormat("ow:0x%02X", first_ow));
    }
    any_btn = true;
  }
  if (first_room >= 0 || !first_dungeon_target.empty()) {
    if (any_btn)
      ImGui::SameLine();
    const std::string label =
        first_room >= 0
            ? absl::StrFormat(ICON_MD_VIEW_MODULE " Open Room ($%03X)",
                              first_room)
            : absl::StrCat(ICON_MD_VIEW_MODULE " Open Dungeon (",
                           first_dungeon_target, ")");
    if (ImGui::SmallButton(label.c_str())) {
      const std::string target =
          first_room >= 0 ? absl::StrFormat("room:0x%03X", first_room)
                          : first_dungeon_target;
      (void)DispatchProjectWorkflowTargetJump(target);
    }
    any_btn = true;
  }
  if (first_ow >= 0 || first_room >= 0 || !beat_hint.empty()) {
    if (any_btn)
      ImGui::SameLine();
    if (ImGui::SmallButton(ICON_MD_PUBLIC " Locate on World Atlas")) {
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
    if (any_btn)
      ImGui::SameLine();
    if (ImGui::SmallButton(ICON_MD_ACCOUNT_TREE " Open in Story Event Graph")) {
      const std::string st_target = !first_story_target.empty()
                                        ? first_story_target
                                        : ("story:" + beat_hint);
      (void)DispatchProjectWorkflowTargetJump(st_target);
    }
  }
}

void ItemProgressionPanel::DrawDetailInspector() {
  if (selection_kind_ == SelectionKind::kItem) {
    const auto* e = snapshot_.FindEntry(selected_id_);
    if (e == nullptr) {
      ImGui::TextDisabled("Selected item not found.");
      return;
    }
    DrawInlineIcon(e->icon, 24.0f);
    ImGui::SameLine();
    ImGui::Text("%s", e->name.c_str());
    ImGui::SameLine();
    gui::StatusBadge(KindDisplayLabel(e->kind).c_str(), gui::ButtonType::Info);
    if (e->is_open) {
      ImGui::SameLine();
      gui::StatusBadge("OPEN", gui::ButtonType::Warning);
    } else if (e->is_landed) {
      ImGui::SameLine();
      gui::StatusBadge("LANDED", gui::ButtonType::Success);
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
      if (shown > 0)
        ImGui::SameLine();
      gui::IdScope is(e.id.c_str());
      if (ImGui::SmallButton(e.short_name.c_str())) {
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
          if (i > 0)
            ImGui::SameLine();
          if (const auto* e = snapshot_.FindEntry(call.ids[i])) {
            if (ImGui::SmallButton(e->short_name.c_str())) {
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

  const float list_w = std::min(ImGui::GetContentRegionAvail().x * 0.30f,
                                ImGui::GetFontSize() * 18.0f);
  if (ImGui::BeginChild("##uses_item_list",
                        ImVec2(std::max(150.0f, list_w), 0.0f),
                        ImGuiChildFlags_Borders)) {
    ImGui::TextDisabled("Items");
    ImGui::Separator();
    for (const auto& e : snapshot_.entries) {
      if (!MatchesFilter(e)) {
        continue;
      }
      const bool is_cur = e.id == uses_item_id_;
      gui::IdScope row_id(e.id.c_str());
      DrawInlineIcon(e.icon, 16.0f);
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
      DrawInlineIcon(e.icon, 26.0f);
      ImGui::SameLine();
      ImGui::Text("%s", e.name.c_str());
      ImGui::SameLine();
      gui::StatusBadge(KindDisplayLabel(e.kind).c_str(), gui::ButtonType::Info);
      if (e.is_open) {
        ImGui::SameLine();
        gui::StatusBadge("OPEN", gui::ButtonType::Warning);
      } else if (e.is_landed) {
        ImGui::SameLine();
        gui::StatusBadge("LANDED", gui::ButtonType::Success);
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
          if (i > 0) {
            ImGui::SameLine();
          }
          const auto& t = summary.targets[i];
          gui::IdScope tid(static_cast<int>(i));
          const char* icon =
              t.kind == NavigationTarget::Kind::kDungeonRoom
                  ? ICON_MD_VIEW_MODULE
                  : (t.kind == NavigationTarget::Kind::kOverworldMap
                         ? ICON_MD_MAP
                         : ICON_MD_PUBLIC);
          const std::string btn = absl::StrFormat("%s %s", icon, t.label);
          if (ImGui::SmallButton(btn.c_str())) {
            (void)DispatchProjectWorkflowTargetJump(t.target);
          }
        }
        ImGui::SameLine();
        if (ImGui::SmallButton(ICON_MD_PUBLIC " World Atlas##uses_atlas")) {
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
          if (ImGui::SmallButton(b->short_label.c_str())) {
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
          if (i > 0) {
            ImGui::SameLine();
          }
          const auto* peer = summary.upgrade_peers[i];
          gui::IdScope pid(peer->id.c_str());
          if (ImGui::SmallButton(peer->name.c_str())) {
            uses_item_id_ = peer->id;
            SelectItem(peer->id);
          }
        }
      }

      if (!summary.quests.empty()) {
        ImGui::SeparatorText("Quests");
        for (const auto* q : summary.quests) {
          gui::IdScope qid(q->quest_id.c_str());
          if (ImGui::SmallButton(q->label.c_str())) {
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

  // Top Beat Navigation Bar
  {
    gui::DisabledScope prev_dis(beat_idx <= 0);
    if (ImGui::SmallButton(ICON_MD_CHEVRON_LEFT " Prev Beat")) {
      focus_beat_id_ = snapshot_.beats[static_cast<size_t>(beat_idx - 1)].id;
      SelectBeat(focus_beat_id_);
    }
  }
  ImGui::SameLine();
  ImGui::SetNextItemWidth(std::min(ImGui::GetContentRegionAvail().x * 0.45f,
                                   ImGui::GetFontSize() * 18.0f));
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
  ImGui::SameLine();
  {
    gui::DisabledScope next_dis(beat_idx + 1 >=
                                static_cast<int>(snapshot_.beats.size()));
    if (ImGui::SmallButton("Next Beat " ICON_MD_CHEVRON_RIGHT)) {
      focus_beat_id_ = snapshot_.beats[static_cast<size_t>(beat_idx + 1)].id;
      SelectBeat(focus_beat_id_);
    }
  }
  ImGui::SameLine();
  if (ImGui::SmallButton(ICON_MD_PUBLIC " Highlight Beat in Atlas")) {
    OracleAtlasBridge::Get().FocusBeat(beat.id);
    OpenWorkflowPanel("oracle.world_atlas");
  }

  // Beat Header + Needs Prerequisite Banner
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  const ImVec4 banner_bg = gui::ConvertColorToImVec4(theme.surface);
  {
    gui::StyleColorGuard bg_guard({{ImGuiCol_ChildBg, banner_bg}});
    if (ImGui::BeginChild(
            "##focus_needs_banner", ImVec2(0.0f, 0.0f),
            ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY)) {
      gui::StatusBadge(
          absl::StrFormat("ACT %d · %s", beat.act, beat.short_label).c_str(),
          gui::ButtonType::Info);
      ImGui::SameLine();
      ImGui::Text("%s", beat.label.c_str());
      if (!beat.subtitle.empty()) {
        ImGui::SameLine();
        ImGui::TextDisabled("(%s)", beat.subtitle.c_str());
      }
      gui::StatusBadge("NEEDS", gui::ButtonType::Warning);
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
      if (ImGui::BeginChild(
              "##card", ImVec2(0.0f, 0.0f),
              ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY)) {
        DrawInlineIcon(e.icon, 20.0f);
        ImGui::SameLine();
        if (ImGui::SmallButton(e.name.c_str())) {
          SelectItem(e.id);
        }
        ImGui::SameLine();
        gui::StatusBadge(KindDisplayLabel(e.kind).c_str(),
                         gui::ButtonType::Info);
        if (e.is_open) {
          ImGui::SameLine();
          gui::StatusBadge("OPEN", gui::ButtonType::Warning);
        } else if (e.is_landed) {
          ImGui::SameLine();
          gui::StatusBadge("LANDED", gui::ButtonType::Success);
        }
        ImGui::SameLine();
        if (ImGui::SmallButton("Uses")) {
          uses_item_id_ = e.id;
          active_view_ = ViewTab::kUses;
          SelectItem(e.id);
        }
        if (!e.location.empty()) {
          ImGui::TextWrapped("%s", e.location.c_str());
        }
        const auto targets = ExtractNavigationTargetsForEntry(e, manifest_);
        for (size_t i = 0; i < targets.size(); ++i) {
          if (i > 0) {
            ImGui::SameLine();
          }
          gui::IdScope tid(static_cast<int>(i));
          const std::string jump_label = absl::StrFormat(
              "%s Open %s",
              targets[i].kind == NavigationTarget::Kind::kDungeonRoom
                  ? ICON_MD_VIEW_MODULE
                  : ICON_MD_MAP,
              targets[i].label);
          if (ImGui::SmallButton(jump_label.c_str())) {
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

  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  const ImVec4 accent_col = gui::ConvertColorToImVec4(theme.accent);
  const ImVec4 surface_col = gui::ConvertColorToImVec4(theme.surface);
  const ImVec4 text_col = gui::ConvertColorToImVec4(theme.text_primary);
  const ImVec4 bg_col = gui::ConvertColorToImVec4(theme.background);

  for (size_t i = 0; i < std::size(kPills); ++i) {
    if (i > 0) {
      ImGui::SameLine();
    }
    const bool active = update_status_filter_ == kPills[i].filter;
    gui::StyleColorGuard g(
        {{ImGuiCol_Button, active ? accent_col : surface_col},
         {ImGuiCol_Text,
          active ? gui::TextColorForFill(accent_col, text_col, bg_col)
                 : text_col}});
    const std::string pill_lbl = absl::StrFormat(
        "%s (%d)", kPills[i].label, count_status(kPills[i].status_key));
    if (ImGui::SmallButton(pill_lbl.c_str())) {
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
        gui::StatusBadge(u.status.empty() ? "note" : u.status.c_str(), btype);
        ImGui::SameLine();
        ImGui::Text("%s", u.agent.empty() ? "agent" : u.agent.c_str());
        if (!u.ts.empty()) {
          ImGui::SameLine();
          ImGui::TextDisabled("· %s", u.ts.c_str());
        }
        if (!u.board.empty()) {
          ImGui::SameLine();
          gui::StatusBadge(("board:" + u.board).c_str(), gui::ButtonType::Info);
        }
        ImGui::TextWrapped("%s", u.text.c_str());

        if (!u.ids.empty()) {
          for (size_t j = 0; j < u.ids.size(); ++j) {
            if (j > 0) {
              ImGui::SameLine();
            }
            const std::string& item_id = u.ids[j];
            gui::IdScope iid(item_id.c_str());
            if (const auto* entry = snapshot_.FindEntry(item_id)) {
              if (ImGui::SmallButton(entry->short_name.c_str())) {
                SelectItem(entry->id);
                uses_item_id_ = entry->id;
              }
            } else if (const auto* beat = snapshot_.FindBeat(item_id)) {
              if (ImGui::SmallButton(beat->short_label.c_str())) {
                SelectBeat(beat->id);
                focus_beat_id_ = beat->id;
              }
            } else {
              if (ImGui::SmallButton(item_id.c_str())) {
                SelectItem(item_id);
              }
            }
          }
        }

        const auto targets = ExtractNavigationTargets(u.text, manifest_);
        for (size_t j = 0; j < targets.size(); ++j) {
          if (j > 0) {
            ImGui::SameLine();
          }
          gui::IdScope tid(static_cast<int>(j));
          if (ImGui::SmallButton(
                  absl::StrCat(ICON_MD_OPEN_IN_NEW " ", targets[j].label)
                      .c_str())) {
            (void)DispatchProjectWorkflowTargetJump(targets[j].target);
          }
        }

        if (!u.ref.empty()) {
          ImGui::TextDisabled("Ref: %s", u.ref.c_str());
          ImGui::SameLine();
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
