#include "app/editor/menu/ui_area_annotator.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/time/clock.h"
#include "absl/time/time.h"
#include "app/gui/core/color.h"
#include "app/gui/core/icons.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/theme_manager.h"
#include "app/gui/core/ui_config.h"
#include "app/gui/core/ui_helpers.h"
#include "app/gui/widgets/themed_widgets.h"
#include "imgui/imgui.h"
#include "imgui/imgui_internal.h"
#include "imgui/misc/cpp/imgui_stdlib.h"
#include "util/i18n/tr.h"
#include "util/json.h"
#include "util/platform_paths.h"

namespace yaze::editor {
namespace {

namespace fs = std::filesystem;

constexpr char kOverlayWindowName[] = "##UiAreaAnnotatorOverlay";
constexpr char kPopoverWindowName[] =
    "UI Area Feedback##UiAreaAnnotatorPopover";
constexpr char kViewerWindowName[] = "Saved UI Feedback##UiAreaAnnotatorList";
constexpr char kOutputEnvVar[] = "YAZE_UI_AREA_ANNOTATIONS_DIR";
constexpr int kMaxFileSuffix = 1000;

float LiveEmSize() {
  ImGuiContext* ctx = ImGui::GetCurrentContext();
  if (ctx == nullptr) {
    return 13.0f;
  }
  if (ctx->WithinFrameScope && ImGui::GetFontSize() > 0.0f) {
    return ImGui::GetFontSize();
  }
  const float base = (ImGui::GetStyle().FontSizeBase > 0.0f)
                         ? ImGui::GetStyle().FontSizeBase
                         : 13.0f;
  return base * gui::GetEffectiveUiScale();
}

float ComputeEffectiveUiScale() {
  ImGuiContext* ctx = ImGui::GetCurrentContext();
  if (ctx == nullptr) {
    return 1.0f;
  }
  const float effective = gui::GetEffectiveUiScale();
  if (std::abs(effective - 1.0f) > 0.001f) {
    return effective;
  }
  if (ctx->WithinFrameScope && ImGui::GetFontSize() > 0.0f) {
    const float base = (ImGui::GetStyle().FontSizeBase > 0.0f)
                           ? ImGui::GetStyle().FontSizeBase
                           : 13.0f;
    if (base > 0.0f && std::abs(ImGui::GetFontSize() - base) > 0.25f) {
      return ImGui::GetFontSize() / base;
    }
  }
  return effective;
}

std::string_view TrimAscii(std::string_view text) {
  while (!text.empty() &&
         std::isspace(static_cast<unsigned char>(text.front()))) {
    text.remove_prefix(1);
  }
  while (!text.empty() &&
         std::isspace(static_cast<unsigned char>(text.back()))) {
    text.remove_suffix(1);
  }
  return text;
}

bool IsAnnotatorWindowName(const char* name) {
  if (name == nullptr) {
    return false;
  }
  std::string_view view(name);
  return view.rfind("##UiAreaAnnotator", 0) == 0 ||
         view.find("##UiAreaAnnotator") != std::string_view::npos;
}

bool IsEligibleTargetWindow(const ImGuiWindow* window, bool within_frame) {
  if (window == nullptr || window->Hidden || window->IsFallbackWindow) {
    return false;
  }
  const bool active =
      within_frame ? (window->Active || window->WasActive) : window->Active;
  if (!active) {
    return false;
  }
  if (window->DockIsActive && !window->DockTabIsVisible) {
    return false;
  }
  if ((window->Flags & ImGuiWindowFlags_Tooltip) != 0 ||
      (window->Flags & ImGuiWindowFlags_DockNodeHost) != 0 ||
      window->DockNodeAsHost != nullptr) {
    return false;
  }
  if ((window->Flags & ImGuiWindowFlags_ChildWindow) != 0 &&
      !window->DockIsActive) {
    return false;
  }
  if (window->Size.x <= 0.0f || window->Size.y <= 0.0f) {
    return false;
  }
  if (window->Name != nullptr &&
      std::strncmp(window->Name, "##Tooltip", 9) == 0) {
    return false;
  }
  if (IsAnnotatorWindowName(window->Name)) {
    return false;
  }
  return true;
}

UiRectPx NormalizeRect(const UiRectPx& rect) {
  UiRectPx out = rect;
  if (out.w < 0.0f) {
    out.x += out.w;
    out.w = -out.w;
  }
  if (out.h < 0.0f) {
    out.y += out.h;
    out.h = -out.h;
  }
  return out;
}

bool RectIntersectsWindow(const UiRectPx& rect, const ImGuiWindow* window) {
  const float w_min_x = window->Pos.x;
  const float w_min_y = window->Pos.y;
  const float w_max_x = window->Pos.x + window->Size.x;
  const float w_max_y = window->Pos.y + window->Size.y;

  if (rect.w <= 0.0f && rect.h <= 0.0f) {
    return rect.x >= w_min_x && rect.x <= w_max_x && rect.y >= w_min_y &&
           rect.y <= w_max_y;
  }
  const float r_max_x = rect.x + std::max(rect.w, 1.0f);
  const float r_max_y = rect.y + std::max(rect.h, 1.0f);
  return rect.x < w_max_x && r_max_x > w_min_x && rect.y < w_max_y &&
         r_max_y > w_min_y;
}

void ExtractPanelParts(std::string_view window_name, std::string* out_panel_id,
                       std::string* out_visible_title) {
  out_panel_id->clear();
  out_visible_title->clear();

  const size_t triple_pos = window_name.find("###");
  if (triple_pos != std::string_view::npos) {
    *out_visible_title =
        std::string(TrimAscii(window_name.substr(0, triple_pos)));
    *out_panel_id = std::string(window_name.substr(triple_pos + 3));
    return;
  }

  const size_t double_pos = window_name.find("##");
  if (double_pos != std::string_view::npos) {
    *out_visible_title =
        std::string(TrimAscii(window_name.substr(0, double_pos)));
    *out_panel_id = std::string(window_name.substr(double_pos + 2));
    return;
  }

  *out_visible_title = std::string(TrimAscii(window_name));
}

void GetViewportBounds(ImVec2* out_pos, ImVec2* out_size) {
  *out_pos = ImVec2(0.0f, 0.0f);
  *out_size = ImVec2(0.0f, 0.0f);
  if (ImGui::GetCurrentContext() == nullptr) {
    return;
  }
  if (const ImGuiViewport* viewport = ImGui::GetMainViewport();
      viewport != nullptr && viewport->Size.x > 0.0f &&
      viewport->Size.y > 0.0f) {
    *out_pos = viewport->Pos;
    *out_size = viewport->Size;
    return;
  }
  const ImVec2 display = ImGui::GetIO().DisplaySize;
  if (display.x > 0.0f && display.y > 0.0f) {
    *out_size = display;
  }
}

UiRectPx ClampRectToBounds(const UiRectPx& rect, const ImVec2& bounds_pos,
                           const ImVec2& bounds_size) {
  UiRectPx out = NormalizeRect(rect);
  if (bounds_size.x <= 0.0f || bounds_size.y <= 0.0f) {
    return out;
  }
  const float min_x = bounds_pos.x;
  const float min_y = bounds_pos.y;
  const float max_x = bounds_pos.x + bounds_size.x;
  const float max_y = bounds_pos.y + bounds_size.y;

  const float x0 = std::clamp(out.x, min_x, max_x);
  const float y0 = std::clamp(out.y, min_y, max_y);
  const float x1 = std::clamp(out.x + out.w, min_x, max_x);
  const float y1 = std::clamp(out.y + out.h, min_y, max_y);
  return UiRectPx{x0, y0, std::max(0.0f, x1 - x0), std::max(0.0f, y1 - y0)};
}

std::string SanitizeFilenameStem(std::string_view raw) {
  std::string clean;
  clean.reserve(raw.size());
  for (char ch : raw) {
    const unsigned char uch = static_cast<unsigned char>(ch);
    if (std::isalnum(uch) || ch == '-' || ch == '_') {
      clean.push_back(ch);
    } else if (ch == '.' || ch == ' ') {
      clean.push_back('_');
    }
  }
  while (!clean.empty() && clean.front() == '_') {
    clean.erase(clean.begin());
  }
  while (!clean.empty() && clean.back() == '_') {
    clean.pop_back();
  }
  return clean;
}

double Round3(float value) {
  return std::round(static_cast<double>(value) * 1000.0) / 1000.0;
}

double Round4(float value) {
  return std::round(static_cast<double>(value) * 10000.0) / 10000.0;
}

std::string DescribeTargetLabel(const UiAnnotationTarget& target) {
  if (!target.panel_display_name.empty()) {
    return target.panel_display_name;
  }
  if (!target.panel_id.empty()) {
    return target.panel_id;
  }
  if (!target.window_name.empty()) {
    return target.window_name;
  }
  return "(Viewport)";
}

std::string DescribeContextLine(const std::string& active_editor,
                                const std::string& active_category,
                                const std::string& detail_context) {
  std::vector<std::string> parts;
  if (!active_editor.empty()) {
    parts.push_back(active_editor);
  }
  if (!active_category.empty() && active_category != active_editor) {
    parts.push_back(active_category);
  }
  if (!detail_context.empty()) {
    parts.push_back(detail_context);
  }
  std::string result;
  for (size_t i = 0; i < parts.size(); ++i) {
    if (i > 0) {
      result += " / ";
    }
    result += parts[i];
  }
  return result;
}

void AppendRecordMarkdown(std::string* out, const UiAnnotationRecord& record,
                          std::optional<size_t> item_number) {
  const std::string target_label = DescribeTargetLabel(record.target);
  if (item_number.has_value()) {
    absl::StrAppendFormat(out, "### %zu. %s\n", *item_number, target_label);
  } else {
    absl::StrAppendFormat(out, "### UI Area Annotation: %s\n", target_label);
  }

  absl::StrAppend(
      out,
      "- **Scope**: ", record.whole_panel ? "Whole panel" : "Selected region",
      "\n- **Intent**: ",
      record.preserve_only ? "Keep unchanged" : "Change only as requested",
      "\n");
  if (!record.preserve_only && !record.component_key.empty()) {
    absl::StrAppend(out, "- **Component**: `", record.component_key, "`\n");
  }
  if (!record.preserve.empty()) {
    absl::StrAppend(out, "- **Keep unchanged**: ", record.preserve, "\n");
  }
  if (!record.id.empty()) {
    absl::StrAppendFormat(out, "- **ID**: `%s`\n", record.id);
  }
  if (!record.created_utc.empty()) {
    absl::StrAppendFormat(out, "- **Created (UTC)**: `%s`\n",
                          record.created_utc);
  }
  if (!record.target.panel_id.empty()) {
    absl::StrAppendFormat(out, "- **Panel ID**: `%s`\n",
                          record.target.panel_id);
  }
  if (!record.target.window_name.empty()) {
    absl::StrAppendFormat(out, "- **ImGui Window**: `%s`\n",
                          record.target.window_name);
  }

  const std::string context_line = DescribeContextLine(
      record.active_editor, record.active_category, record.detail_context);
  if (!context_line.empty()) {
    absl::StrAppendFormat(out, "- **Context**: %s\n", context_line);
  }

  absl::StrAppendFormat(out,
                        "- **Viewport Rect (px)**: x=%.1f, y=%.1f, w=%.1f, "
                        "h=%.1f (ui_scale=%.2fx)\n",
                        record.target.viewport_rect.x,
                        record.target.viewport_rect.y,
                        record.target.viewport_rect.w,
                        record.target.viewport_rect.h, record.target.ui_scale);
  absl::StrAppendFormat(
      out, "- **Normalized Rect**: x=%.4f, y=%.4f, w=%.4f, h=%.4f\n",
      record.target.normalized_rect.x, record.target.normalized_rect.y,
      record.target.normalized_rect.w, record.target.normalized_rect.h);
  if (!record.target.window_name.empty()) {
    absl::StrAppendFormat(
        out,
        "- **Window-Relative Rect (px)**: x=%.1f, y=%.1f, w=%.1f, h=%.1f\n",
        record.target.window_relative_rect.x,
        record.target.window_relative_rect.y,
        record.target.window_relative_rect.w,
        record.target.window_relative_rect.h);
  }
  if (!record.project_path.empty()) {
    absl::StrAppendFormat(out, "- **Project**: `%s`\n",
                          fs::path(record.project_path).generic_string());
  }
  if (!record.rom_path.empty()) {
    absl::StrAppendFormat(out, "- **ROM**: `%s`\n",
                          fs::path(record.rom_path).generic_string());
  }
  if (!record.saved_json_path.empty()) {
    absl::StrAppendFormat(out, "- **Saved JSON**: `%s`\n",
                          record.saved_json_path.generic_string());
  }
  if (!record.saved_markdown_path.empty()) {
    absl::StrAppendFormat(out, "- **Saved Markdown**: `%s`\n",
                          record.saved_markdown_path.generic_string());
  }

  absl::StrAppend(out, "\n**Feedback**:\n");
  if (record.note.empty()) {
    absl::StrAppend(out, "(no note provided)\n");
  } else {
    absl::StrAppend(out, record.note, "\n");
  }
}

#if !defined(YAZE_WITH_JSON)
std::string EscapeJsonString(std::string_view input) {
  std::string out;
  out.reserve(input.size() + 8);
  for (unsigned char c : input) {
    switch (c) {
      case '"':
        out += "\\\"";
        break;
      case '\\':
        out += "\\\\";
        break;
      case '\b':
        out += "\\b";
        break;
      case '\f':
        out += "\\f";
        break;
      case '\n':
        out += "\\n";
        break;
      case '\r':
        out += "\\r";
        break;
      case '\t':
        out += "\\t";
        break;
      default:
        if (c < 0x20) {
          absl::StrAppendFormat(&out, "\\u%04x", static_cast<unsigned int>(c));
        } else {
          out.push_back(static_cast<char>(c));
        }
        break;
    }
  }
  return out;
}
#endif

std::string SerializeAnnotationJson(const UiAnnotationRecord& record) {
#if defined(YAZE_WITH_JSON)
  yaze::Json json;
  json["schema"] = 1;
  json["id"] = record.id;
  json["created_utc"] = record.created_utc;
  json["note"] = record.note;
  json["intent"] = record.preserve_only ? "keep" : "change";
  json["scope"] = record.whole_panel ? "panel" : "region";
  json["preserve"] = record.preserve;
  json["component_key"] = record.component_key;
  json["active_editor"] = record.active_editor;
  json["active_category"] = record.active_category;
  json["detail_context"] = record.detail_context;
  json["project_path"] = fs::path(record.project_path).generic_string();
  json["rom_path"] = fs::path(record.rom_path).generic_string();
  json["saved_json_path"] = record.saved_json_path.generic_string();
  json["saved_markdown_path"] = record.saved_markdown_path.generic_string();
  json["target"] = {
      {"panel_id", record.target.panel_id},
      {"panel_display_name", record.target.panel_display_name},
      {"window_name", record.target.window_name},
      {"ui_scale", Round3(record.target.ui_scale)},
      {"viewport_rect",
       {{"x", Round3(record.target.viewport_rect.x)},
        {"y", Round3(record.target.viewport_rect.y)},
        {"w", Round3(record.target.viewport_rect.w)},
        {"h", Round3(record.target.viewport_rect.h)}}},
      {"normalized_rect",
       {{"x", Round4(record.target.normalized_rect.x)},
        {"y", Round4(record.target.normalized_rect.y)},
        {"w", Round4(record.target.normalized_rect.w)},
        {"h", Round4(record.target.normalized_rect.h)}}},
      {"window_relative_rect",
       {{"x", Round3(record.target.window_relative_rect.x)},
        {"y", Round3(record.target.window_relative_rect.y)},
        {"w", Round3(record.target.window_relative_rect.w)},
        {"h", Round3(record.target.window_relative_rect.h)}}},
  };
  return json.dump(2, ' ', false, nlohmann::json::error_handler_t::replace) +
         "\n";
#else
  return absl::StrFormat(
      "{\n"
      "  \"schema\": 1,\n"
      "  \"id\": \"%s\",\n"
      "  \"created_utc\": \"%s\",\n"
      "  \"note\": \"%s\",\n"
      "  \"intent\": \"%s\",\n"
      "  \"scope\": \"%s\",\n"
      "  \"preserve\": \"%s\",\n"
      "  \"component_key\": \"%s\",\n"
      "  \"active_editor\": \"%s\",\n"
      "  \"active_category\": \"%s\",\n"
      "  \"detail_context\": \"%s\",\n"
      "  \"project_path\": \"%s\",\n"
      "  \"rom_path\": \"%s\",\n"
      "  \"saved_json_path\": \"%s\",\n"
      "  \"saved_markdown_path\": \"%s\",\n"
      "  \"target\": {\n"
      "    \"panel_id\": \"%s\",\n"
      "    \"panel_display_name\": \"%s\",\n"
      "    \"window_name\": \"%s\",\n"
      "    \"ui_scale\": %.3f,\n"
      "    \"viewport_rect\": {\"x\": %.3f, \"y\": %.3f, \"w\": %.3f, \"h\": "
      "%.3f},\n"
      "    \"normalized_rect\": {\"x\": %.4f, \"y\": %.4f, \"w\": %.4f, \"h\": "
      "%.4f},\n"
      "    \"window_relative_rect\": {\"x\": %.3f, \"y\": %.3f, \"w\": %.3f, "
      "\"h\": %.3f}\n"
      "  }\n"
      "}\n",
      EscapeJsonString(record.id), EscapeJsonString(record.created_utc),
      EscapeJsonString(record.note), record.preserve_only ? "keep" : "change",
      record.whole_panel ? "panel" : "region",
      EscapeJsonString(record.preserve), EscapeJsonString(record.component_key),
      EscapeJsonString(record.active_editor),
      EscapeJsonString(record.active_category),
      EscapeJsonString(record.detail_context),
      EscapeJsonString(fs::path(record.project_path).generic_string()),
      EscapeJsonString(fs::path(record.rom_path).generic_string()),
      EscapeJsonString(record.saved_json_path.generic_string()),
      EscapeJsonString(record.saved_markdown_path.generic_string()),
      EscapeJsonString(record.target.panel_id),
      EscapeJsonString(record.target.panel_display_name),
      EscapeJsonString(record.target.window_name),
      Round3(record.target.ui_scale), Round3(record.target.viewport_rect.x),
      Round3(record.target.viewport_rect.y),
      Round3(record.target.viewport_rect.w),
      Round3(record.target.viewport_rect.h),
      Round4(record.target.normalized_rect.x),
      Round4(record.target.normalized_rect.y),
      Round4(record.target.normalized_rect.w),
      Round4(record.target.normalized_rect.h),
      Round3(record.target.window_relative_rect.x),
      Round3(record.target.window_relative_rect.y),
      Round3(record.target.window_relative_rect.w),
      Round3(record.target.window_relative_rect.h));
#endif
}

absl::Status WriteFileAtomically(const fs::path& path,
                                 const std::string& contents) {
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  if (!out) {
    return absl::PermissionDeniedError(absl::StrFormat(
        "Could not open %s for writing.", path.generic_string()));
  }
  out.write(contents.data(), static_cast<std::streamsize>(contents.size()));
  out.flush();
  if (!out) {
    return absl::DataLossError(
        absl::StrFormat("Failed writing %s.", path.generic_string()));
  }
  return absl::OkStatus();
}

void DrawCrosshair(ImDrawList* draw_list, const ImVec2& pos, float em) {
  const float arm = std::max(8.0f, em * 0.75f);
  const float gap = std::max(2.5f, em * 0.22f);
  const float outline_w = std::max(2.5f, em * 0.20f);
  const float inner_w = std::max(1.25f, em * 0.10f);

  ImVec4 shadow = gui::GetShadowVec4();
  shadow.w = 0.88f;
  ImVec4 foreground = gui::TextColorForFill(shadow, gui::GetTextPrimaryVec4(),
                                            gui::GetSurfaceVec4());
  foreground.w = 0.96f;
  const ImU32 dark_col = ImGui::ColorConvertFloat4ToU32(shadow);
  const ImU32 light_col = ImGui::ColorConvertFloat4ToU32(foreground);

  const ImVec2 h_left0(pos.x - arm, pos.y);
  const ImVec2 h_left1(pos.x - gap, pos.y);
  const ImVec2 h_right0(pos.x + gap, pos.y);
  const ImVec2 h_right1(pos.x + arm, pos.y);
  const ImVec2 v_top0(pos.x, pos.y - arm);
  const ImVec2 v_top1(pos.x, pos.y - gap);
  const ImVec2 v_bot0(pos.x, pos.y + gap);
  const ImVec2 v_bot1(pos.x, pos.y + arm);

  draw_list->AddLine(h_left0, h_left1, dark_col, outline_w);
  draw_list->AddLine(h_right0, h_right1, dark_col, outline_w);
  draw_list->AddLine(v_top0, v_top1, dark_col, outline_w);
  draw_list->AddLine(v_bot0, v_bot1, dark_col, outline_w);

  draw_list->AddLine(h_left0, h_left1, light_col, inner_w);
  draw_list->AddLine(h_right0, h_right1, light_col, inner_w);
  draw_list->AddLine(v_top0, v_top1, light_col, inner_w);
  draw_list->AddLine(v_bot0, v_bot1, light_col, inner_w);
  draw_list->AddCircleFilled(pos, std::max(1.5f, em * 0.11f), light_col);
}

void DrawScrimAroundRect(ImDrawList* draw_list, const ImVec2& vp_pos,
                         const ImVec2& vp_size, const UiRectPx& hole,
                         ImU32 scrim_col) {
  const float x0 = vp_pos.x;
  const float y0 = vp_pos.y;
  const float x1 = vp_pos.x + vp_size.x;
  const float y1 = vp_pos.y + vp_size.y;

  const float hx0 = std::clamp(hole.x, x0, x1);
  const float hy0 = std::clamp(hole.y, y0, y1);
  const float hx1 = std::clamp(hole.x + hole.w, x0, x1);
  const float hy1 = std::clamp(hole.y + hole.h, y0, y1);

  if (hy0 > y0) {
    draw_list->AddRectFilled(ImVec2(x0, y0), ImVec2(x1, hy0), scrim_col);
  }
  if (hy1 < y1) {
    draw_list->AddRectFilled(ImVec2(x0, hy1), ImVec2(x1, y1), scrim_col);
  }
  if (hx0 > x0 && hy1 > hy0) {
    draw_list->AddRectFilled(ImVec2(x0, hy0), ImVec2(hx0, hy1), scrim_col);
  }
  if (hx1 < x1 && hy1 > hy0) {
    draw_list->AddRectFilled(ImVec2(hx1, hy0), ImVec2(x1, hy1), scrim_col);
  }
}

void SameLineIfFits(float next_width) {
  ImGuiWindow* window = ImGui::GetCurrentWindow();
  if (window == nullptr) {
    return;
  }
  const float remaining_x =
      window->WorkRect.Max.x - window->DC.CursorPosPrevLine.x;
  const float needed = next_width + ImGui::GetStyle().ItemSpacing.x;
  if (remaining_x >= needed) {
    ImGui::SameLine();
  }
}

float ButtonWidthForLabel(const char* label) {
  return ImGui::CalcTextSize(label).x + ImGui::GetStyle().FramePadding.x * 2.0f;
}

}  // namespace

void UiAreaAnnotator::ToggleCapture() {
  if (capturing_) {
    CancelCapture();
  } else {
    StartCapture();
  }
}

void UiAreaAnnotator::StartCapture() {
  capturing_ = true;
  bring_overlay_to_front_ = true;
  dragging_ = false;
  popover_open_ = false;
  open_popover_next_frame_ = false;
  focus_note_next_frame_ = false;
  popover_error_.clear();
}

void UiAreaAnnotator::CancelCapture() {
  capturing_ = false;
  bring_overlay_to_front_ = false;
  dragging_ = false;
}

bool UiAreaAnnotator::RemoveAnnotation(size_t index) {
  if (index >= annotations_.size()) {
    return false;
  }
  annotations_.erase(annotations_.begin() + static_cast<std::ptrdiff_t>(index));
  return true;
}

UiAnnotationTarget UiAreaAnnotator::ResolveTargetForRect(
    const UiRectPx& viewport_rect, const UiAnnotatorContext& ctx) {
  UiAnnotationTarget target;
  target.viewport_rect = NormalizeRect(viewport_rect);
  target.ui_scale = ComputeEffectiveUiScale();

  ImVec2 vp_pos(0.0f, 0.0f);
  ImVec2 vp_size(0.0f, 0.0f);
  GetViewportBounds(&vp_pos, &vp_size);
  if (vp_size.x > 0.0f && vp_size.y > 0.0f) {
    target.normalized_rect.x =
        std::clamp((target.viewport_rect.x - vp_pos.x) / vp_size.x, 0.0f, 1.0f);
    target.normalized_rect.y =
        std::clamp((target.viewport_rect.y - vp_pos.y) / vp_size.y, 0.0f, 1.0f);
    target.normalized_rect.w =
        std::clamp(target.viewport_rect.w / vp_size.x, 0.0f,
                   1.0f - target.normalized_rect.x);
    target.normalized_rect.h =
        std::clamp(target.viewport_rect.h / vp_size.y, 0.0f,
                   1.0f - target.normalized_rect.y);
  }

  ImGuiContext* imgui_ctx = ImGui::GetCurrentContext();
  if (imgui_ctx == nullptr) {
    return target;
  }

  const ImGuiWindow* matched = nullptr;
  for (int i = imgui_ctx->Windows.Size - 1; i >= 0; --i) {
    const ImGuiWindow* candidate = imgui_ctx->Windows[i];
    if (!IsEligibleTargetWindow(candidate, imgui_ctx->WithinFrameScope)) {
      continue;
    }
    if (RectIntersectsWindow(target.viewport_rect, candidate)) {
      matched = candidate;
      break;
    }
  }

  if (matched == nullptr) {
    return target;
  }

  target.window_name = matched->Name != nullptr ? matched->Name : "";
  std::string visible_title;
  ExtractPanelParts(target.window_name, &target.panel_id, &visible_title);

  if (ctx.resolve_panel_display_name) {
    if (!target.panel_id.empty()) {
      target.panel_display_name =
          ctx.resolve_panel_display_name(target.panel_id);
    }
    if (target.panel_display_name.empty() && !target.window_name.empty()) {
      target.panel_display_name =
          ctx.resolve_panel_display_name(target.window_name);
    }
  }
  if (target.panel_display_name.empty()) {
    if (!visible_title.empty()) {
      target.panel_display_name = visible_title;
    } else if (!target.panel_id.empty()) {
      target.panel_display_name = target.panel_id;
    } else {
      target.panel_display_name = target.window_name;
    }
  }

  target.window_relative_rect = UiRectPx{
      target.viewport_rect.x - matched->Pos.x,
      target.viewport_rect.y - matched->Pos.y,
      target.viewport_rect.w,
      target.viewport_rect.h,
  };
  return target;
}

static constexpr char kReviewInstructions[] =
    "Preserve everything outside the requested changes. Treat Keep notes as "
    "constraints. Flag conflicting instructions before editing. Use the named "
    "native component when given. Show the affected view before and after "
    "in Yaze for review and identify anything unverified.\n\n";

std::string UiAreaAnnotator::FormatAgentPrompt(
    const UiAnnotationRecord& record) {
  std::string out = kReviewInstructions;
  AppendRecordMarkdown(&out, record, std::nullopt);
  return out;
}

std::string UiAreaAnnotator::FormatBatchAgentPrompt(
    const std::vector<UiAnnotationRecord>& records) {
  if (records.empty()) {
    return "No saved UI annotations.\n";
  }
  std::string out;
  absl::StrAppendFormat(&out, "## UI Area Feedback Batch (%zu %s)\n\n",
                        records.size(), records.size() == 1 ? "item" : "items");
  absl::StrAppend(&out, kReviewInstructions);
  for (size_t i = 0; i < records.size(); ++i) {
    if (i > 0) {
      absl::StrAppend(&out, "\n---\n\n");
    }
    AppendRecordMarkdown(&out, records[i], i + 1);
  }
  return out;
}

absl::StatusOr<UiAnnotationRecord> UiAreaAnnotator::SaveAnnotationToDirectory(
    UiAnnotationRecord record, const fs::path& output_dir) {
  if (output_dir.empty()) {
    return absl::InvalidArgumentError(
        "Annotation output directory must not be empty.");
  }

  std::error_code ec;
  fs::create_directories(output_dir, ec);
  if (ec) {
    return absl::PermissionDeniedError(
        absl::StrFormat("Could not create annotation directory %s: %s",
                        output_dir.generic_string(), ec.message()));
  }

  const absl::Time now = absl::Now();
  if (record.created_utc.empty()) {
    record.created_utc =
        absl::FormatTime("%Y-%m-%dT%H:%M:%SZ", now, absl::UTCTimeZone());
  }

  std::string base_stem = SanitizeFilenameStem(record.id);
  if (base_stem.empty()) {
    base_stem = absl::StrCat(
        "ui_annotation_",
        absl::FormatTime("%Y%m%dT%H%M%SZ", now, absl::UTCTimeZone()));
  }

  fs::path json_path;
  fs::path md_path;
  std::string unique_stem;
  for (int suffix = 1; suffix <= kMaxFileSuffix; ++suffix) {
    const std::string candidate =
        suffix == 1 ? base_stem : absl::StrFormat("%s-%d", base_stem, suffix);
    const fs::path candidate_json = output_dir / (candidate + ".json");
    const fs::path candidate_md = output_dir / (candidate + ".md");
    std::error_code exists_ec;
    const bool json_exists = fs::exists(candidate_json, exists_ec);
    const bool md_exists = fs::exists(candidate_md, exists_ec);
    if (!json_exists && !md_exists) {
      unique_stem = candidate;
      json_path = candidate_json;
      md_path = candidate_md;
      break;
    }
  }

  if (unique_stem.empty()) {
    return absl::ResourceExhaustedError(
        absl::StrFormat("Too many annotations with stem %s in %s.", base_stem,
                        output_dir.generic_string()));
  }

  if (record.id.empty()) {
    record.id = unique_stem;
  }
  record.saved_json_path = json_path;
  record.saved_markdown_path = md_path;

  const std::string json_contents = SerializeAnnotationJson(record);
  const std::string md_contents = FormatAgentPrompt(record);

  if (absl::Status status = WriteFileAtomically(json_path, json_contents);
      !status.ok()) {
    return status;
  }
  if (absl::Status status = WriteFileAtomically(md_path, md_contents);
      !status.ok()) {
    std::error_code rm_ec;
    fs::remove(json_path, rm_ec);
    return status;
  }

  return record;
}

fs::path UiAreaAnnotator::ResolveDefaultOutputDirectory() {
  if (const char* override_dir = std::getenv(kOutputEnvVar);
      override_dir != nullptr && *override_dir != '\0') {
    return fs::path(override_dir);
  }
  auto app_data = util::PlatformPaths::GetAppDataDirectory();
  if (app_data.ok()) {
    return *app_data / "ui_annotations";
  }
  std::error_code ec;
  fs::path temp = fs::temp_directory_path(ec);
  if (temp.empty()) {
    temp = fs::path(".");
  }
  return temp / "yaze_ui_annotations";
}

UiAnnotationRecord UiAreaAnnotator::BuildDraftRecord(
    const UiAnnotatorContext& ctx) const {
  UiAnnotationRecord record;
  record.created_utc =
      absl::FormatTime("%Y-%m-%dT%H:%M:%SZ", absl::Now(), absl::UTCTimeZone());
  record.note = note_buffer_;
  record.preserve_only = preserve_only_;
  record.whole_panel = whole_panel_;
  if (!preserve_only_) {
    record.preserve = preserve_;
    record.component_key = component_key_;
  }
  record.session_id = ctx.session_id;
  record.active_editor = ctx.active_editor;
  record.active_category = ctx.active_category;
  record.detail_context = ctx.detail_context;
  record.project_path = ctx.project_path;
  record.rom_path = ctx.rom_path;
  record.target = pending_target_;
  return record;
}

void UiAreaAnnotator::FinalizeSelection(const UiRectPx& viewport_rect,
                                        const UiAnnotatorContext& ctx) {
  pending_target_ = ResolveTargetForRect(viewport_rect, ctx);
  dragging_ = false;
  capturing_ = false;
  bring_overlay_to_front_ = false;
  popover_open_ = true;
  open_popover_next_frame_ = true;
  focus_note_next_frame_ = true;
  note_buffer_.clear();
  preserve_only_ = whole_panel_ = false;
  preserve_.clear();
  component_key_.clear();
  popover_error_.clear();
}

void UiAreaAnnotator::DrawOverlay(const UiAnnotatorContext& ctx) {
  if (ImGui::GetCurrentContext() == nullptr) {
    return;
  }

  if (show_pins_ && !annotations_.empty()) {
    DrawSavedPins(ctx);
  }

  if (components_open_) {
    components_.DrawWindow(&components_open_);
  }
  if (viewer_open_) {
    DrawSavedViewerWindow(ctx);
  }

  if (capturing_) {
    DrawCaptureOverlay(ctx);
  }

  if (popover_open_ || open_popover_next_frame_) {
    DrawFeedbackPopover(ctx);
  }
}

void UiAreaAnnotator::DrawCaptureOverlay(const UiAnnotatorContext& ctx) {
  if (ImGui::IsKeyPressed(ImGuiKey_Escape, /*repeat=*/false)) {
    CancelCapture();
    return;
  }

  ImVec2 vp_pos(0.0f, 0.0f);
  ImVec2 vp_size(0.0f, 0.0f);
  GetViewportBounds(&vp_pos, &vp_size);
  if (vp_size.x <= 0.0f || vp_size.y <= 0.0f) {
    return;
  }

  const float em = LiveEmSize();
  const ImGuiViewport* viewport = ImGui::GetMainViewport();
  if (viewport != nullptr) {
    ImGui::SetNextWindowViewport(viewport->ID);
  }
  ImGui::SetNextWindowPos(vp_pos, ImGuiCond_Always);
  ImGui::SetNextWindowSize(vp_size, ImGuiCond_Always);
  ImGui::SetNextWindowBgAlpha(0.0f);
  if (bring_overlay_to_front_) {
    ImGui::SetNextWindowFocus();
    bring_overlay_to_front_ = false;
  }

  gui::StyleVarGuard overlay_vars(
      {{ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f)},
       {ImGuiStyleVar_WindowBorderSize, 0.0f},
       {ImGuiStyleVar_WindowMinSize, ImVec2(1.0f, 1.0f)}});

  constexpr ImGuiWindowFlags kOverlayFlags =
      ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
      ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoSavedSettings |
      ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoNav;

  bool overlay_hovered = false;
  const ImVec2 mouse_pos = ImGui::GetIO().MousePos;
  const bool mouse_valid = ImGui::IsMousePosValid(&mouse_pos);

  if (ImGui::Begin(kOverlayWindowName, nullptr, kOverlayFlags)) {
    ImGui::InvisibleButton("##UiAreaAnnotatorHitbox", vp_size,
                           ImGuiButtonFlags_MouseButtonLeft);
    overlay_hovered = ImGui::IsItemHovered();
    if (overlay_hovered && mouse_valid) {
      ImGui::SetMouseCursor(ImGuiMouseCursor_None);
    }

    if (ImGui::IsItemActivated()) {
      dragging_ = true;
      drag_start_x_ = mouse_pos.x;
      drag_start_y_ = mouse_pos.y;
      drag_current_x_ = mouse_pos.x;
      drag_current_y_ = mouse_pos.y;
    }

    if (dragging_) {
      if (mouse_valid) {
        drag_current_x_ = mouse_pos.x;
        drag_current_y_ = mouse_pos.y;
      }
      if (ImGui::IsMouseReleased(ImGuiMouseButton_Left) ||
          !ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
        const float min_x = std::min(drag_start_x_, drag_current_x_);
        const float min_y = std::min(drag_start_y_, drag_current_y_);
        const float max_x = std::max(drag_start_x_, drag_current_x_);
        const float max_y = std::max(drag_start_y_, drag_current_y_);
        const float raw_w = max_x - min_x;
        const float raw_h = max_y - min_y;
        const float click_threshold = em * 0.6f;

        UiRectPx selection;
        if (raw_w < click_threshold && raw_h < click_threshold) {
          const float cx = (drag_start_x_ + drag_current_x_) * 0.5f;
          const float cy = (drag_start_y_ + drag_current_y_) * 0.5f;
          const float box_w = em * 6.0f;
          const float box_h = em * 3.0f;
          selection = ClampRectToBounds(
              UiRectPx{cx - box_w * 0.5f, cy - box_h * 0.5f, box_w, box_h},
              vp_pos, vp_size);
        } else {
          selection =
              ClampRectToBounds(UiRectPx{min_x, min_y, std::max(raw_w, 1.0f),
                                         std::max(raw_h, 1.0f)},
                                vp_pos, vp_size);
        }

        FinalizeSelection(selection, ctx);
        ImGui::End();
        return;
      }
    }
  }
  ImGui::End();

  ImDrawList* draw_list =
      viewport != nullptr
          ? ImGui::GetForegroundDrawList(const_cast<ImGuiViewport*>(viewport))
          : ImGui::GetForegroundDrawList();
  if (draw_list == nullptr) {
    return;
  }

  ImVec4 scrim_vec = gui::ConvertColorToImVec4(
      gui::ThemeManager::Get().GetCurrentTheme().modal_window_dim_bg);
  scrim_vec.w = scrim_vec.w > 0.05f ? std::min(scrim_vec.w, 0.36f) : 0.34f;
  const ImU32 scrim_col = ImGui::ColorConvertFloat4ToU32(scrim_vec);
  auto with_alpha = [](ImVec4 c, float a) {
    c.w = a;
    return c;
  };
  const ImVec4 primary_vec = gui::GetPrimaryVec4();
  const ImU32 accent_col = ImGui::ColorConvertFloat4ToU32(primary_vec);
  const ImU32 accent_fill =
      ImGui::ColorConvertFloat4ToU32(with_alpha(primary_vec, 0.14f));

  if (dragging_) {
    const UiRectPx drag_rect =
        ClampRectToBounds(UiRectPx{std::min(drag_start_x_, drag_current_x_),
                                   std::min(drag_start_y_, drag_current_y_),
                                   std::abs(drag_current_x_ - drag_start_x_),
                                   std::abs(drag_current_y_ - drag_start_y_)},
                          vp_pos, vp_size);
    DrawScrimAroundRect(draw_list, vp_pos, vp_size, drag_rect, scrim_col);

    const ImVec2 r_min(drag_rect.x, drag_rect.y);
    const ImVec2 r_max(drag_rect.x + drag_rect.w, drag_rect.y + drag_rect.h);
    draw_list->AddRectFilled(r_min, r_max, accent_fill);
    draw_list->AddRect(r_min, r_max, accent_col, 0.0f,
                       std::max(1.5f, em * 0.14f));

    const std::string dim_label =
        absl::StrFormat("%.0f x %.0f px", drag_rect.w, drag_rect.h);
    const ImVec2 dim_size = ImGui::CalcTextSize(dim_label.c_str());
    const float pad_x = em * 0.45f;
    const float pad_y = em * 0.25f;
    const float pill_w = dim_size.x + pad_x * 2.0f;
    const float pill_h = dim_size.y + pad_y * 2.0f;
    const float pill_x = std::clamp(r_max.x - pill_w, vp_pos.x + em * 0.5f,
                                    vp_pos.x + vp_size.x - pill_w - em * 0.5f);
    const float pill_y = std::clamp(r_max.y + em * 0.35f, vp_pos.y + em * 0.5f,
                                    vp_pos.y + vp_size.y - pill_h - em * 0.5f);
    const ImVec4 surface = gui::GetSurfaceContainerVec4();
    const ImVec4 ink = gui::TextColorForFill(surface, gui::GetTextPrimaryVec4(),
                                             gui::GetSurfaceVec4());
    draw_list->AddRectFilled(
        ImVec2(pill_x, pill_y), ImVec2(pill_x + pill_w, pill_y + pill_h),
        ImGui::ColorConvertFloat4ToU32(with_alpha(surface, 0.94f)), em * 0.3f);
    draw_list->AddText(ImVec2(pill_x + pad_x, pill_y + pad_y),
                       ImGui::ColorConvertFloat4ToU32(ink), dim_label.c_str());
  } else {
    draw_list->AddRectFilled(
        vp_pos, ImVec2(vp_pos.x + vp_size.x, vp_pos.y + vp_size.y), scrim_col);
    if (mouse_valid) {
      const UiAnnotationTarget hover_target = ResolveTargetForRect(
          UiRectPx{mouse_pos.x, mouse_pos.y, 0.0f, 0.0f}, ctx);
      if (!hover_target.window_name.empty()) {
        if (const ImGuiWindow* win =
                ImGui::FindWindowByName(hover_target.window_name.c_str());
            win != nullptr) {
          const ImU32 hover_border =
              ImGui::ColorConvertFloat4ToU32(with_alpha(primary_vec, 0.55f));
          draw_list->AddRect(
              win->Pos,
              ImVec2(win->Pos.x + win->Size.x, win->Pos.y + win->Size.y),
              hover_border, 0.0f, std::max(1.0f, em * 0.10f));
        }
      }
    }
  }

  // Instruction banner centered near top edge of viewport.
  const char* banner_text =
      tr("Drag any UI area or click an element to annotate (Esc cancels)");
  const ImVec2 text_size = ImGui::CalcTextSize(banner_text);
  const float banner_pad_x = em * 1.0f;
  const float banner_pad_y = em * 0.5f;
  const float max_banner_w = std::max(em * 8.0f, vp_size.x - em * 2.0f);
  const float wrap_width =
      std::max(em * 6.0f, max_banner_w - banner_pad_x * 2.0f);
  const ImVec2 wrapped_size =
      text_size.x > wrap_width
          ? ImGui::CalcTextSize(banner_text, nullptr, false, wrap_width)
          : text_size;
  const float banner_w =
      std::min(max_banner_w, wrapped_size.x + banner_pad_x * 2.0f);
  const float banner_h = wrapped_size.y + banner_pad_y * 2.0f;
  const float banner_x = vp_pos.x + (vp_size.x - banner_w) * 0.5f;
  const float banner_y = vp_pos.y + em * 1.25f;

  const ImVec4 banner_bg = gui::GetSurfaceContainerVec4();
  const ImVec4 banner_text_col = gui::TextColorForFill(
      banner_bg, gui::GetTextPrimaryVec4(), gui::GetSurfaceVec4());
  draw_list->AddRectFilled(
      ImVec2(banner_x, banner_y),
      ImVec2(banner_x + banner_w, banner_y + banner_h),
      ImGui::ColorConvertFloat4ToU32(with_alpha(banner_bg, 0.94f)), em * 0.4f);
  draw_list->AddRect(ImVec2(banner_x, banner_y),
                     ImVec2(banner_x + banner_w, banner_y + banner_h),
                     accent_col, em * 0.4f, std::max(1.0f, em * 0.09f));
  draw_list->AddText(ImGui::GetFont(), em,
                     ImVec2(banner_x + banner_pad_x, banner_y + banner_pad_y),
                     ImGui::ColorConvertFloat4ToU32(banner_text_col),
                     banner_text, nullptr, wrap_width);

  if (overlay_hovered && mouse_valid) {
    DrawCrosshair(draw_list, mouse_pos, em);
  }
}

void UiAreaAnnotator::DrawFeedbackPopover(const UiAnnotatorContext& ctx) {
  if (open_popover_next_frame_) {
    ImGui::OpenPopup(kPopoverWindowName);
    open_popover_next_frame_ = false;
  }

  ImVec2 vp_pos(0.0f, 0.0f);
  ImVec2 vp_size(1280.0f, 720.0f);
  GetViewportBounds(&vp_pos, &vp_size);
  if (vp_size.x <= 0.0f || vp_size.y <= 0.0f) {
    vp_size = ImVec2(1280.0f, 720.0f);
  }

  const float em = LiveEmSize();
  const float target_w = std::min(em * 34.0f, vp_size.x * 0.92f);
  const float min_w = std::min(em * 26.0f, vp_size.x * 0.90f);
  const float max_w = std::max(min_w, std::min(em * 42.0f, vp_size.x * 0.94f));
  const float max_h = std::max(em * 12.0f, vp_size.y * 0.90f);

  ImGui::SetNextWindowPos(
      ImVec2(vp_pos.x + vp_size.x * 0.5f, vp_pos.y + vp_size.y * 0.5f),
      ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
  ImGui::SetNextWindowSize(ImVec2(target_w, 0.0f), ImGuiCond_Appearing);
  ImGui::SetNextWindowSizeConstraints(ImVec2(min_w, 0.0f),
                                      ImVec2(max_w, max_h));

  bool keep_open = popover_open_;
  if (!ImGui::BeginPopupModal(kPopoverWindowName, &keep_open,
                              ImGuiWindowFlags_AlwaysAutoResize |
                                  ImGuiWindowFlags_NoSavedSettings)) {
    if (popover_open_ && !ImGui::IsPopupOpen(kPopoverWindowName)) {
      popover_open_ = false;
    }
    return;
  }

  if (!keep_open) {
    popover_open_ = false;
    ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
    return;
  }

  // Draw subtle highlight over the captured viewport rect behind the modal.
  const ImGuiViewport* main_vp = ImGui::GetMainViewport();
  if (ImDrawList* bg_list = main_vp != nullptr
                                ? ImGui::GetBackgroundDrawList(
                                      const_cast<ImGuiViewport*>(main_vp))
                                : ImGui::GetBackgroundDrawList();
      bg_list != nullptr) {
    const ImVec4 primary = gui::GetPrimaryVec4();
    const ImVec2 p0(pending_target_.viewport_rect.x,
                    pending_target_.viewport_rect.y);
    const ImVec2 p1(p0.x + pending_target_.viewport_rect.w,
                    p0.y + pending_target_.viewport_rect.h);
    bg_list->AddRect(p0, p1, ImGui::ColorConvertFloat4ToU32(primary), 0.0f,
                     std::max(1.5f, em * 0.14f));
  }

  const std::string target_label = DescribeTargetLabel(pending_target_);
  {
    gui::StyleColorGuard header_col(ImGuiCol_Text, gui::GetPrimaryVec4());
    ImGui::TextWrapped("%s %s", ICON_MD_EDIT_NOTE, target_label.c_str());
  }

  const std::string context_line = DescribeContextLine(
      ctx.active_editor, ctx.active_category, ctx.detail_context);
  if (!context_line.empty()) {
    gui::StyleColorGuard secondary(ImGuiCol_Text, gui::GetTextSecondaryVec4());
    ImGui::TextWrapped("Context: %s", context_line.c_str());
  }

  ImGui::Spacing();
  ImGui::Separator();
  ImGui::Spacing();

  if (ImGui::RadioButton(tr("Change"), !preserve_only_))
    preserve_only_ = false;
  ImGui::SameLine();
  if (ImGui::RadioButton(tr("Keep"), preserve_only_))
    preserve_only_ = true;
  if (!pending_target_.panel_id.empty() ||
      !pending_target_.window_name.empty()) {
    SameLineIfFits(ImGui::CalcTextSize(tr("Whole panel")).x + 3 * em);
    ImGui::Checkbox(tr("Whole panel"), &whole_panel_);
  }
  ImGui::TextUnformatted(preserve_only_
                             ? tr("Keep unchanged (optional details)")
                             : tr("What should change?"));
  if (focus_note_next_frame_) {
    ImGui::SetKeyboardFocusHere();
    focus_note_next_frame_ = false;
  }
  ImGui::InputTextMultiline("##UiAreaFeedbackNote", &note_buffer_,
                            ImVec2(-FLT_MIN, em * 4.0f),
                            ImGuiInputTextFlags_WordWrap);

  const bool picker_was_open =
      ImGui::IsPopupOpen("Components##UiAreaAnnotatorPicker");
  if (!preserve_only_) {
    ImGui::SetNextItemWidth(-FLT_MIN);
    ImGui::InputTextWithHint("##preserve", tr("Keep unchanged (optional)"),
                             &preserve_);
    if (ImGui::Button(tr("Choose component"))) {
      ImGui::OpenPopup("Components##UiAreaAnnotatorPicker");
    }
    if (!component_key_.empty()) {
      SameLineIfFits(ImGui::CalcTextSize(component_key_.c_str()).x + 4 * em);
      ImGui::TextUnformatted(component_key_.c_str());
      ImGui::SameLine();
      if (ImGui::SmallButton(tr("Clear")))
        component_key_.clear();
    }
    components_.DrawPicker(&component_key_);
  }

  if (!popover_error_.empty()) {
    ImGui::Spacing();
    ImGui::TextColored(gui::GetErrorColor(), "%s %s", ICON_MD_ERROR,
                       popover_error_.c_str());
  }

  ImGui::Spacing();

  const std::string copy_label =
      absl::StrCat(ICON_MD_CONTENT_COPY " ", tr("Copy Agent Prompt"));
  const std::string save_label =
      absl::StrCat(ICON_MD_SAVE " ", tr("Save Feedback"));
  const std::string cancel_label =
      absl::StrCat(ICON_MD_CLOSE " ", tr("Cancel"));

  if (gui::ThemedButton(copy_label.c_str())) {
    const UiAnnotationRecord draft = BuildDraftRecord(ctx);
    const std::string prompt = FormatAgentPrompt(draft);
    ImGui::SetClipboardText(prompt.c_str());
    if (ctx.notify_toast) {
      ctx.notify_toast("Copied UI annotation prompt to clipboard");
    }
    popover_open_ = false;
    ImGui::CloseCurrentPopup();
  }

  SameLineIfFits(ButtonWidthForLabel(save_label.c_str()));
  if (gui::PrimaryButton(save_label.c_str())) {
    const fs::path target_dir = ctx.output_dir.empty()
                                    ? ResolveDefaultOutputDirectory()
                                    : ctx.output_dir;
    auto saved = SaveAnnotationToDirectory(BuildDraftRecord(ctx), target_dir);
    if (saved.ok()) {
      annotations_.push_back(*saved);
      const std::string prompt = FormatAgentPrompt(*saved);
      ImGui::SetClipboardText(prompt.c_str());
      if (ctx.notify_toast) {
        ctx.notify_toast(absl::StrFormat(
            "Saved UI feedback (%s) & copied prompt",
            saved->saved_markdown_path.filename().generic_string()));
      }
      popover_error_.clear();
      popover_open_ = false;
      ImGui::CloseCurrentPopup();
    } else {
      popover_error_ = std::string(saved.status().message());
      if (ctx.notify_toast) {
        ctx.notify_toast(
            absl::StrCat("Failed to save UI feedback: ", popover_error_));
      }
    }
  }

  SameLineIfFits(ButtonWidthForLabel(cancel_label.c_str()));
  bool do_cancel = ImGui::Button(cancel_label.c_str());
  if (!picker_was_open &&
      ImGui::IsKeyPressed(ImGuiKey_Escape, /*repeat=*/false)) {
    do_cancel = true;
  }
  if (do_cancel) {
    popover_error_.clear();
    popover_open_ = false;
    ImGui::CloseCurrentPopup();
  }

  ImGui::EndPopup();
}

void UiAreaAnnotator::DrawSavedPins(const UiAnnotatorContext& ctx) const {
  const ImGuiViewport* main_vp = ImGui::GetMainViewport();
  ImDrawList* draw_list =
      main_vp != nullptr
          ? ImGui::GetForegroundDrawList(const_cast<ImGuiViewport*>(main_vp))
          : ImGui::GetForegroundDrawList();
  if (draw_list == nullptr) {
    return;
  }
  const float em = LiveEmSize();
  const ImVec4 primary = gui::GetPrimaryVec4();
  const ImVec4 fill_vec(primary.x, primary.y, primary.z, 0.88f);
  const ImVec4 ink = gui::TextColorForFill(fill_vec, gui::GetTextPrimaryVec4(),
                                           gui::GetSurfaceVec4());
  const ImU32 fill_col = ImGui::ColorConvertFloat4ToU32(fill_vec);
  const ImU32 text_col = ImGui::ColorConvertFloat4ToU32(ink);
  ImVec4 border_vec = ink;
  border_vec.w = 0.82f;
  const ImU32 border_col = ImGui::ColorConvertFloat4ToU32(border_vec);
  ImVec4 box_vec = primary;
  box_vec.w = 0.45f;
  const ImU32 box_col = ImGui::ColorConvertFloat4ToU32(box_vec);

  const ImVec2 mouse_pos = ImGui::GetIO().MousePos;
  const bool mouse_valid = ImGui::IsMousePosValid(&mouse_pos);

  for (size_t i = 0; i < annotations_.size(); ++i) {
    const auto& record = annotations_[i];
    if (record.session_id != ctx.session_id ||
        record.project_path != ctx.project_path ||
        record.rom_path != ctx.rom_path ||
        record.active_editor != ctx.active_editor ||
        record.active_category != ctx.active_category ||
        record.detail_context != ctx.detail_context ||
        record.target.window_name.empty()) {
      continue;
    }
    const auto* window =
        ImGui::FindWindowByName(record.target.window_name.c_str());
    if (!IsEligibleTargetWindow(window, false) || window->Collapsed ||
        window->Viewport != main_vp) {
      continue;
    }
    // Panel coordinates follow a moved window. Never fall back to stale pixels.
    UiRectPx r = record.target.window_relative_rect;
    r.x += window->Pos.x;
    r.y += window->Pos.y;
    const auto& bounds = window->OuterRectClipped;
    if (r.w <= 0 || r.h <= 0 ||
        !bounds.Contains(ImRect(r.x, r.y, r.x + r.w, r.y + r.h))) {
      continue;
    }
    const ImVec2 center(r.x + r.w * 0.5f, r.y + r.h * 0.5f);
    const std::string badge = absl::StrFormat("[%zu]", i + 1);
    const ImVec2 text_sz = ImGui::CalcTextSize(badge.c_str());
    const float pad_x = em * 0.35f;
    const float pad_y = em * 0.18f;
    const float w = text_sz.x + pad_x * 2.0f;
    const float h = text_sz.y + pad_y * 2.0f;
    const ImVec2 p0(center.x - w * 0.5f, center.y - h * 0.5f);
    const ImVec2 p1(center.x + w * 0.5f, center.y + h * 0.5f);

    if (!bounds.Contains(ImRect(p0, p1))) {
      continue;
    }
    if (mouse_valid && mouse_pos.x >= p0.x && mouse_pos.x <= p1.x &&
        mouse_pos.y >= p0.y && mouse_pos.y <= p1.y) {
      draw_list->AddRect(ImVec2(r.x, r.y), ImVec2(r.x + r.w, r.y + r.h),
                         box_col, 0.0f, std::max(1.25f, em * 0.11f));
    }

    const float rounding = em * 0.32f;
    draw_list->AddRectFilled(p0, p1, fill_col, rounding);
    draw_list->AddRect(p0, p1, border_col, rounding,
                       std::max(1.0f, em * 0.08f));
    draw_list->AddText(ImVec2(p0.x + pad_x, p0.y + pad_y), text_col,
                       badge.c_str());
  }
}

void UiAreaAnnotator::DrawSavedViewerWindow(const UiAnnotatorContext& ctx) {
  ImVec2 vp_pos(0.0f, 0.0f);
  ImVec2 vp_size(1280.0f, 720.0f);
  GetViewportBounds(&vp_pos, &vp_size);
  if (vp_size.x <= 0.0f || vp_size.y <= 0.0f) {
    vp_size = ImVec2(1280.0f, 720.0f);
  }

  const float em = LiveEmSize();
  const ImVec2 min_sz(std::min(em * 22.0f, vp_size.x * 0.90f),
                      std::min(em * 12.0f, vp_size.y * 0.80f));
  const ImVec2 init_sz(std::min(em * 34.0f, vp_size.x * 0.88f),
                       std::min(em * 24.0f, vp_size.y * 0.78f));
  const ImVec2 max_sz(std::max(min_sz.x, vp_size.x * 0.95f),
                      std::max(min_sz.y, vp_size.y * 0.92f));

  ImGui::SetNextWindowPos(
      ImVec2(vp_pos.x + vp_size.x * 0.5f, vp_pos.y + vp_size.y * 0.5f),
      ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
  ImGui::SetNextWindowSize(init_sz, ImGuiCond_Appearing);
  ImGui::SetNextWindowSizeConstraints(min_sz, max_sz);

  if (ImGui::Begin(
          kViewerWindowName, &viewer_open_,
          ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoSavedSettings)) {
    const std::string new_label =
        absl::StrCat(ICON_MD_CROP_FREE " ", tr("Annotate"));
    const std::string copy_all_label =
        absl::StrCat(ICON_MD_CONTENT_COPY " ", tr("Copy All"));
    const std::string clear_label =
        absl::StrCat(ICON_MD_DELETE_SWEEP " ", tr("Clear All"));

    if (gui::PrimaryButton(new_label.c_str())) {
      StartCapture();
    }

    SameLineIfFits(ButtonWidthForLabel(copy_all_label.c_str()));
    {
      gui::DisabledScope disabled(annotations_.empty());
      if (gui::ThemedButton(copy_all_label.c_str())) {
        const std::string batch = FormatBatchAgentPrompt(annotations_);
        ImGui::SetClipboardText(batch.c_str());
        if (ctx.notify_toast) {
          ctx.notify_toast(absl::StrFormat(
              "Copied %zu UI annotation(s) to clipboard", annotations_.size()));
        }
      }
    }

    SameLineIfFits(ButtonWidthForLabel(clear_label.c_str()));
    {
      gui::DisabledScope disabled(annotations_.empty());
      if (gui::DangerButton(clear_label.c_str())) {
        annotations_.clear();
        if (ctx.notify_toast) {
          ctx.notify_toast("Cleared saved UI annotations");
        }
      }
    }

    const float checkbox_w = ImGui::CalcTextSize(tr("Show Pins")).x + em * 2.4f;
    SameLineIfFits(checkbox_w);
    ImGui::Checkbox(tr("Show Pins"), &show_pins_);

    ImGui::Separator();

    if (annotations_.empty()) {
      gui::StyleColorGuard secondary(ImGuiCol_Text,
                                     gui::GetTextSecondaryVec4());
      ImGui::TextWrapped(
          "%s",
          tr("No saved UI annotations yet. Click Annotate to drag or click "
             "any region."));
    } else {
      if (ImGui::BeginChild("##UiAreaAnnotatorListScroll", ImVec2(0.0f, 0.0f),
                            ImGuiChildFlags_None)) {
        std::optional<size_t> delete_index;
        for (size_t i = 0; i < annotations_.size(); ++i) {
          gui::IdScope row_id(static_cast<int>(i));
          const auto& rec = annotations_[i];
          const std::string header = absl::StrFormat(
              "[%zu] %s · %s · %s", i + 1, DescribeTargetLabel(rec.target),
              rec.preserve_only ? "Keep" : "Change",
              rec.whole_panel ? "Whole panel" : "Region");
          ImGui::TextWrapped("%s", header.c_str());

          {
            gui::StyleColorGuard secondary(ImGuiCol_Text,
                                           gui::GetTextSecondaryVec4());
            const std::string context_line = DescribeContextLine(
                rec.active_editor, rec.active_category, rec.detail_context);
            if (!context_line.empty()) {
              ImGui::TextWrapped(
                  "%s  |  (%.0f, %.0f, %.0fx%.0f)", context_line.c_str(),
                  rec.target.viewport_rect.x, rec.target.viewport_rect.y,
                  rec.target.viewport_rect.w, rec.target.viewport_rect.h);
            } else {
              ImGui::TextWrapped(
                  "(%.0f, %.0f, %.0fx%.0f)", rec.target.viewport_rect.x,
                  rec.target.viewport_rect.y, rec.target.viewport_rect.w,
                  rec.target.viewport_rect.h);
            }
          }

          if (!rec.note.empty()) {
            ImGui::TextWrapped("%s", rec.note.c_str());
          }
          if (!rec.preserve.empty())
            ImGui::TextWrapped("Keep: %s", rec.preserve.c_str());
          if (!rec.component_key.empty())
            ImGui::TextWrapped("%s", rec.component_key.c_str());

          const std::string copy_one =
              absl::StrCat(ICON_MD_CONTENT_COPY " ", tr("Copy"));
          const std::string del_one =
              absl::StrCat(ICON_MD_DELETE " ", tr("Delete"));
          if (ImGui::SmallButton(copy_one.c_str())) {
            const std::string prompt = FormatAgentPrompt(rec);
            ImGui::SetClipboardText(prompt.c_str());
            if (ctx.notify_toast) {
              ctx.notify_toast(absl::StrFormat(
                  "Copied annotation [%zu] to clipboard", i + 1));
            }
          }
          SameLineIfFits(ButtonWidthForLabel(del_one.c_str()));
          if (ImGui::SmallButton(del_one.c_str())) {
            delete_index = i;
          }

          if (i + 1 < annotations_.size()) {
            ImGui::Separator();
          }
        }
        if (delete_index.has_value()) {
          RemoveAnnotation(*delete_index);
        }
      }
      ImGui::EndChild();
    }
  }
  ImGui::End();
}

}  // namespace yaze::editor
