#include "app/gui/widgets/property_inspector.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string>
#include <unordered_map>
#include <variant>

#include "app/gui/core/color.h"
#include "app/gui/core/font_roles.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/ui_helpers.h"
#include "imgui/imgui.h"
#include "imgui/imgui_internal.h"

namespace yaze {
namespace gui {
namespace property_inspector_internal {

bool IsInPropertyTable() {
  ImGuiContext* ctx = ImGui::GetCurrentContext();
  return ctx != nullptr && ctx->CurrentTable != nullptr;
}

void BeginRow(const char* label, const char* tooltip, const char* icon) {
  if (!IsInPropertyTable()) {
    return;
  }
  ImGui::TableNextColumn();
  AlignIconLabelBaseline(icon, label, SemanticColor::OnSurface,
                         /*align_to_frame_padding=*/true);
  DisabledTooltip(tooltip);
  ImGui::TableNextColumn();
  ImGui::SetNextItemWidth(-FLT_MIN);
}

const char* ResolveTooltip(const PropertyOptions& opts) {
  if (opts.read_only && opts.disabled_reason != nullptr &&
      opts.disabled_reason[0] != '\0') {
    return opts.disabled_reason;
  }
  if (opts.tooltip != nullptr && opts.tooltip[0] != '\0') {
    return opts.tooltip;
  }
  return opts.read_only ? "Read-only" : nullptr;
}

std::string ResolveWidgetId(const char* label) {
  std::string result;
  if (IsInPropertyTable()) {
    result.reserve(std::strlen(label) + 2);
    result.append("##").append(label);
  } else {
    result.assign(label);
  }
  return result;
}

void ShowWidgetTooltip(const char* tooltip) {
  DisabledTooltip(tooltip);
}

}  // namespace property_inspector_internal

namespace {

namespace pi = property_inspector_internal;

template <typename T>
void ClampIfBounded(T* value, const PropertyOptions& opts) {
  if (opts.max > opts.min) {
    const T lo = static_cast<T>(opts.min);
    const T hi = static_cast<T>(opts.max);
    if (*value < lo)
      *value = lo;
    if (*value > hi)
      *value = hi;
  }
}

const char* IntFormat(const PropertyOptions& opts) {
  return opts.format ? opts.format : "%d";
}

const char* FloatFormat(const PropertyOptions& opts, const char* fallback) {
  return opts.format ? opts.format : fallback;
}

}  // namespace

float ComputePropertyLabelColumnWidth(float avail_width, float min_chars,
                                      float max_ratio) {
  const float font_size = ImGui::GetCurrentContext()
                              ? std::max(10.0f, ImGui::GetFontSize())
                              : 16.0f;
  const float preferred =
      std::max(1.0f, min_chars) * font_size * 0.62f + font_size * 1.5f;
  if (avail_width <= 0.0f) {
    return preferred;
  }
  const float clamped_ratio = std::clamp(max_ratio, 0.2f, 0.7f);
  const float max_width =
      std::max(font_size * 5.0f, avail_width * clamped_ratio);
  return std::clamp(preferred, font_size * 5.0f, max_width);
}

bool DrawProperty(const char* label, bool* value, const PropertyOptions& opts) {
  const char* tip = pi::ResolveTooltip(opts);
  pi::BeginRow(label, tip, opts.icon);
  const std::string id = pi::ResolveWidgetId(label);
  bool changed = false;
  {
    DisabledScope disabled(opts.read_only);
    changed = ImGui::Checkbox(id.c_str(), value);
  }
  pi::ShowWidgetTooltip(tip);
  return changed && !opts.read_only;
}

bool DrawProperty(const char* label, int* value, const PropertyOptions& opts) {
  const char* tip = pi::ResolveTooltip(opts);
  pi::BeginRow(label, tip, opts.icon);
  const std::string id = pi::ResolveWidgetId(label);
  const int step = static_cast<int>(opts.step);
  const int step_fast = static_cast<int>(opts.step_fast);
  bool changed = false;
  {
    DisabledScope disabled(opts.read_only);
    ScopedTabularFont tabular;
    changed =
        ImGui::InputInt(id.c_str(), value, step, step_fast, opts.text_flags);
  }
  pi::ShowWidgetTooltip(tip);
  if (changed && !opts.read_only)
    ClampIfBounded(value, opts);
  return changed && !opts.read_only;
}

bool DrawProperty(const char* label, std::uint8_t* value,
                  const PropertyOptions& opts) {
  const char* tip = pi::ResolveTooltip(opts);
  pi::BeginRow(label, tip, opts.icon);
  const std::string id = pi::ResolveWidgetId(label);
  const std::uint8_t step = static_cast<std::uint8_t>(opts.step);
  const std::uint8_t step_fast = static_cast<std::uint8_t>(opts.step_fast);
  bool changed = false;
  {
    DisabledScope disabled(opts.read_only);
    ScopedTabularFont tabular;
    changed = ImGui::InputScalar(
        id.c_str(), ImGuiDataType_U8, value, step ? &step : nullptr,
        step_fast ? &step_fast : nullptr, IntFormat(opts), opts.text_flags);
  }
  pi::ShowWidgetTooltip(tip);
  if (changed && !opts.read_only)
    ClampIfBounded(value, opts);
  return changed && !opts.read_only;
}

bool DrawProperty(const char* label, std::uint16_t* value,
                  const PropertyOptions& opts) {
  const char* tip = pi::ResolveTooltip(opts);
  pi::BeginRow(label, tip, opts.icon);
  const std::string id = pi::ResolveWidgetId(label);
  const std::uint16_t step = static_cast<std::uint16_t>(opts.step);
  const std::uint16_t step_fast = static_cast<std::uint16_t>(opts.step_fast);
  bool changed = false;
  {
    DisabledScope disabled(opts.read_only);
    ScopedTabularFont tabular;
    changed = ImGui::InputScalar(
        id.c_str(), ImGuiDataType_U16, value, step ? &step : nullptr,
        step_fast ? &step_fast : nullptr, IntFormat(opts), opts.text_flags);
  }
  pi::ShowWidgetTooltip(tip);
  if (changed && !opts.read_only)
    ClampIfBounded(value, opts);
  return changed && !opts.read_only;
}

bool DrawProperty(const char* label, std::uint32_t* value,
                  const PropertyOptions& opts) {
  const char* tip = pi::ResolveTooltip(opts);
  pi::BeginRow(label, tip, opts.icon);
  const std::string id = pi::ResolveWidgetId(label);
  const std::uint32_t step = static_cast<std::uint32_t>(opts.step);
  const std::uint32_t step_fast = static_cast<std::uint32_t>(opts.step_fast);
  bool changed = false;
  {
    DisabledScope disabled(opts.read_only);
    ScopedTabularFont tabular;
    changed = ImGui::InputScalar(
        id.c_str(), ImGuiDataType_U32, value, step ? &step : nullptr,
        step_fast ? &step_fast : nullptr, IntFormat(opts), opts.text_flags);
  }
  pi::ShowWidgetTooltip(tip);
  if (changed && !opts.read_only)
    ClampIfBounded(value, opts);
  return changed && !opts.read_only;
}

bool DrawProperty(const char* label, float* value,
                  const PropertyOptions& opts) {
  const char* tip = pi::ResolveTooltip(opts);
  pi::BeginRow(label, tip, opts.icon);
  const std::string id = pi::ResolveWidgetId(label);
  const float step = static_cast<float>(opts.step > 0 ? opts.step : 0.0);
  const float step_fast =
      static_cast<float>(opts.step_fast > 0 ? opts.step_fast : 0.0);
  bool changed = false;
  {
    DisabledScope disabled(opts.read_only);
    ScopedTabularFont tabular;
    changed = ImGui::InputFloat(id.c_str(), value, step, step_fast,
                                FloatFormat(opts, "%.3f"), opts.text_flags);
  }
  pi::ShowWidgetTooltip(tip);
  if (changed && !opts.read_only)
    ClampIfBounded(value, opts);
  return changed && !opts.read_only;
}

bool DrawProperty(const char* label, double* value,
                  const PropertyOptions& opts) {
  const char* tip = pi::ResolveTooltip(opts);
  pi::BeginRow(label, tip, opts.icon);
  const std::string id = pi::ResolveWidgetId(label);
  const double step = opts.step > 0 ? opts.step : 0.0;
  const double step_fast = opts.step_fast > 0 ? opts.step_fast : 0.0;
  bool changed = false;
  {
    DisabledScope disabled(opts.read_only);
    ScopedTabularFont tabular;
    changed = ImGui::InputDouble(id.c_str(), value, step, step_fast,
                                 FloatFormat(opts, "%.6f"), opts.text_flags);
  }
  pi::ShowWidgetTooltip(tip);
  if (changed && !opts.read_only)
    ClampIfBounded(value, opts);
  return changed && !opts.read_only;
}

namespace {

int StringInputCallback(ImGuiInputTextCallbackData* data) {
  if (data->EventFlag == ImGuiInputTextFlags_CallbackResize) {
    auto* str = static_cast<std::string*>(data->UserData);
    str->resize(static_cast<std::size_t>(data->BufTextLen));
    data->Buf = str->data();
  }
  return 0;
}

}  // namespace

bool DrawProperty(const char* label, std::string* value,
                  const PropertyOptions& opts) {
  const char* tip = pi::ResolveTooltip(opts);
  pi::BeginRow(label, tip, opts.icon);
  const std::string id = pi::ResolveWidgetId(label);
  bool changed = false;
  {
    DisabledScope disabled(opts.read_only);
    // Ensure capacity for in-place edits; callback grows the string as needed.
    if (value->capacity() < value->size() + 1) {
      value->reserve(value->size() + 32);
    }
    changed =
        ImGui::InputText(id.c_str(), value->data(), value->capacity() + 1,
                         opts.text_flags | ImGuiInputTextFlags_CallbackResize,
                         &StringInputCallback, value);
  }
  pi::ShowWidgetTooltip(tip);
  return changed && !opts.read_only;
}

bool DrawProperty(const char* label, ImVec4* value,
                  const PropertyOptions& opts) {
  const char* tip = pi::ResolveTooltip(opts);
  pi::BeginRow(label, tip, opts.icon);
  const std::string id = pi::ResolveWidgetId(label);
  bool changed = false;
  {
    DisabledScope disabled(opts.read_only);
    ScopedTabularFont tabular;
    changed = ImGui::ColorEdit4(id.c_str(), &value->x);
  }
  pi::ShowWidgetTooltip(tip);
  return changed && !opts.read_only;
}

bool DrawProperty(const char* label, Color* value,
                  const PropertyOptions& opts) {
  const char* tip = pi::ResolveTooltip(opts);
  pi::BeginRow(label, tip, opts.icon);
  const std::string id = pi::ResolveWidgetId(label);
  float rgba[4] = {value->red, value->green, value->blue, value->alpha};
  bool changed = false;
  {
    DisabledScope disabled(opts.read_only);
    ScopedTabularFont tabular;
    changed = ImGui::ColorEdit4(id.c_str(), rgba);
  }
  pi::ShowWidgetTooltip(tip);
  if (changed && !opts.read_only) {
    value->red = rgba[0];
    value->green = rgba[1];
    value->blue = rgba[2];
    value->alpha = rgba[3];
  }
  return changed && !opts.read_only;
}

namespace {

template <typename T>
bool DrawHexScalar(const char* label, T* value, ImGuiDataType type,
                   const char* default_fmt, const PropertyOptions& opts) {
  const char* tip = pi::ResolveTooltip(opts);
  pi::BeginRow(label, tip, opts.icon);
  const std::string id = pi::ResolveWidgetId(label);
  const char* fmt = opts.format ? opts.format : default_fmt;
  const T step = static_cast<T>(opts.step);
  const T step_fast = static_cast<T>(opts.step_fast);
  bool changed = false;
  {
    DisabledScope disabled(opts.read_only);
    ScopedTabularFont tabular;
    changed = ImGui::InputScalar(
        id.c_str(), type, value, step ? &step : nullptr,
        step_fast ? &step_fast : nullptr, fmt,
        opts.text_flags | ImGuiInputTextFlags_CharsHexadecimal |
            ImGuiInputTextFlags_CharsUppercase);
  }
  pi::ShowWidgetTooltip(tip);
  if (changed && !opts.read_only)
    ClampIfBounded(value, opts);
  return changed && !opts.read_only;
}

}  // namespace

bool DrawPropertyHex(const char* label, std::uint8_t* value,
                     const PropertyOptions& opts) {
  return DrawHexScalar(label, value, ImGuiDataType_U8, "%02X", opts);
}

bool DrawPropertyHex(const char* label, std::uint16_t* value,
                     const PropertyOptions& opts) {
  return DrawHexScalar(label, value, ImGuiDataType_U16, "%04X", opts);
}

bool DrawPropertyHex(const char* label, std::uint32_t* value,
                     const PropertyOptions& opts) {
  return DrawHexScalar(label, value, ImGuiDataType_U32, "%08X", opts);
}

namespace {

using TransactionValue =
    std::variant<int, std::uint8_t, std::uint16_t, std::uint32_t, float, double,
                 std::string>;

struct ActiveTransaction {
  TransactionValue initial_value;
  int last_seen_frame = -1;
};

struct TransactionStorage {
  ImGuiContext* context = nullptr;
  ImFontAtlas* fonts = nullptr;
  int last_frame = -1;
  std::unordered_map<ImGuiID, ActiveTransaction> active;
};

thread_local TransactionStorage g_transaction_storage;

void PrepareTransactionStorage(ImGuiContext* ctx, int frame) {
  auto& storage = g_transaction_storage;
  ImFontAtlas* fonts = ctx->IO.Fonts;
  if (storage.context != ctx || storage.fonts != fonts ||
      frame < storage.last_frame) {
    storage.context = ctx;
    storage.fonts = fonts;
    storage.active.clear();
  }

  if (frame != storage.last_frame) {
    for (auto it = storage.active.begin(); it != storage.active.end();) {
      if (frame - it->second.last_seen_frame > 1) {
        it = storage.active.erase(it);
      } else {
        ++it;
      }
    }
    storage.last_frame = frame;
  }
}

template <typename T>
PropertyEditTransactionResult<T> DrawTransactionImpl(
    const char* label, T* value, const PropertyOptions& opts) {
  PropertyEditTransactionResult<T> result;
  if (!value) {
    return result;
  }

  ImGuiContext* ctx = ImGui::GetCurrentContext();
  if (!ctx) {
    return result;
  }
  PrepareTransactionStorage(ctx, ctx->FrameCount);

  const T pre_draw_value = *value;
  result.before_value = pre_draw_value;
  result.after_value = pre_draw_value;

  const bool widget_changed = DrawProperty(label, value, opts);
  if (opts.read_only) {
    return result;
  }

  const ImGuiID item_id = ImGui::GetItemID();
  const int frame = ctx->FrameCount;
  auto& active = g_transaction_storage.active;

  if (item_id != 0 && ImGui::IsItemActivated()) {
    active[item_id] =
        ActiveTransaction{TransactionValue(pre_draw_value), frame};
  }

  auto it = item_id != 0 ? active.find(item_id) : active.end();
  const T* snapshot_ptr = (it != active.end())
                              ? std::get_if<T>(&it->second.initial_value)
                              : nullptr;
  if (it != active.end() && snapshot_ptr == nullptr) {
    active.erase(it);
    it = active.end();
  }

  const bool is_active = ImGui::IsItemActive();
  const bool is_deactivated = ImGui::IsItemDeactivated();
  const bool is_deactivated_after_edit = ImGui::IsItemDeactivatedAfterEdit();

  if (snapshot_ptr != nullptr && (is_active || is_deactivated) &&
      ImGui::IsKeyPressed(ImGuiKey_Escape)) {
    const T snapshot = *snapshot_ptr;
    *value = snapshot;
    result.cancelled = true;
    result.committed = false;
    result.before_value = snapshot;
    result.after_value = snapshot;
    result.changed = (*value != pre_draw_value);
    active.erase(it);
    if (is_active) {
      ImGui::ClearActiveID();
    }
    return result;
  }

  if (is_deactivated_after_edit) {
    const T snapshot = snapshot_ptr ? *snapshot_ptr : pre_draw_value;
    result.before_value = snapshot;
    result.after_value = *value;
    result.committed = (*value != snapshot);
    result.changed =
        result.committed || (*value != pre_draw_value) || widget_changed;
    if (it != active.end()) {
      active.erase(it);
    }
    return result;
  }

  if (is_active && it != active.end()) {
    it->second.last_seen_frame = frame;
  } else if (is_deactivated && it != active.end()) {
    active.erase(it);
  }

  result.after_value = *value;
  result.changed = (*value != pre_draw_value) || widget_changed;
  return result;
}

}  // namespace

PropertyEditTransactionResult<bool> DrawPropertyTransaction(
    const char* label, bool* value, const PropertyOptions& opts) {
  PropertyEditTransactionResult<bool> result;
  if (!value) {
    return result;
  }
  const bool before = *value;
  result.before_value = before;
  const bool toggled = DrawProperty(label, value, opts);
  result.after_value = *value;
  if (toggled && !opts.read_only) {
    result.changed = true;
    result.committed = (*value != before);
  }
  return result;
}

PropertyEditTransactionResult<int> DrawPropertyTransaction(
    const char* label, int* value, const PropertyOptions& opts) {
  return DrawTransactionImpl(label, value, opts);
}

PropertyEditTransactionResult<std::uint8_t> DrawPropertyTransaction(
    const char* label, std::uint8_t* value, const PropertyOptions& opts) {
  return DrawTransactionImpl(label, value, opts);
}

PropertyEditTransactionResult<std::uint16_t> DrawPropertyTransaction(
    const char* label, std::uint16_t* value, const PropertyOptions& opts) {
  return DrawTransactionImpl(label, value, opts);
}

PropertyEditTransactionResult<std::uint32_t> DrawPropertyTransaction(
    const char* label, std::uint32_t* value, const PropertyOptions& opts) {
  return DrawTransactionImpl(label, value, opts);
}

PropertyEditTransactionResult<float> DrawPropertyTransaction(
    const char* label, float* value, const PropertyOptions& opts) {
  return DrawTransactionImpl(label, value, opts);
}

PropertyEditTransactionResult<double> DrawPropertyTransaction(
    const char* label, double* value, const PropertyOptions& opts) {
  return DrawTransactionImpl(label, value, opts);
}

PropertyEditTransactionResult<std::string> DrawPropertyTransaction(
    const char* label, std::string* value, const PropertyOptions& opts) {
  return DrawTransactionImpl(label, value, opts);
}

}  // namespace gui
}  // namespace yaze
