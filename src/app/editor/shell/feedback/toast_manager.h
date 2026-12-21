#ifndef YAZE_APP_EDITOR_SYSTEM_TOAST_MANAGER_H
#define YAZE_APP_EDITOR_SYSTEM_TOAST_MANAGER_H

#include <algorithm>
#include <chrono>
#include <deque>
#include <functional>
#include <string>
#include <utility>

// Must define before including imgui.h
#ifndef IMGUI_DEFINE_MATH_OPERATORS
#define IMGUI_DEFINE_MATH_OPERATORS
#endif

#include "app/gui/core/style.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/theme_manager.h"
#include "imgui/imgui.h"
#include "util/i18n/tr.h"

namespace yaze {
namespace editor {

enum class ToastType { kInfo, kSuccess, kWarning, kError };
enum class ToastAnchor { kTopRight, kTopLeft };

struct Toast {
  std::string message;
  ToastType type = ToastType::kInfo;
  float ttl_seconds = 3.0f;
  /// Optional button label (empty = message-only toast).
  std::string action_label;
  std::function<void()> on_action;
  std::chrono::steady_clock::time_point last_tick;
  ToastAnchor anchor = ToastAnchor::kTopRight;
};

/**
 * @brief Entry in the notification history with timestamp
 */
struct NotificationEntry {
  std::string message;
  ToastType type;
  std::chrono::system_clock::time_point timestamp;
  bool read = false;
};

class ToastManager {
 public:
  using Clock = std::chrono::steady_clock;

  explicit ToastManager(std::function<Clock::time_point()> now = Clock::now)
      : now_(std::move(now)) {}

  static constexpr size_t kMaxHistorySize = 50;
  // Suppress duplicate (same message+type) toasts within this window.
  static constexpr float kDedupCooldownSeconds = 1.0f;

  void Show(const std::string& message, ToastType type = ToastType::kInfo,
            float ttl_seconds = 3.0f, std::string action_label = {},
            std::function<void()> on_action = nullptr,
            ToastAnchor anchor = ToastAnchor::kTopRight) {
    // Dedup: skip if same message+type was shown within the cooldown window.
    const auto now = now_();
    if (message == last_shown_message_ && type == last_shown_type_) {
      auto elapsed = std::chrono::duration<float>(now - last_shown_time_);
      if (elapsed.count() < kDedupCooldownSeconds) {
        ++dedup_suppressed_count_;
        return;
      }
    }
    last_shown_message_ = message;
    last_shown_type_ = type;
    last_shown_time_ = now;

    toasts_.push_back({message, type, ttl_seconds, std::move(action_label),
                       std::move(on_action), now, anchor});

    // Also add to notification history
    NotificationEntry entry;
    entry.message = message;
    entry.type = type;
    entry.timestamp = std::chrono::system_clock::now();
    entry.read = false;

    notification_history_.push_front(entry);

    // Trim history if too large
    while (notification_history_.size() > kMaxHistorySize) {
      notification_history_.pop_back();
    }
  }

  /// Number of toasts suppressed by dedup since last reset.
  size_t dedup_suppressed_count() const { return dedup_suppressed_count_; }
  void reset_dedup_stats() { dedup_suppressed_count_ = 0; }

  /// Active on-screen toasts (not notification history). For tests / UI.
  size_t pending_count() const { return toasts_.size(); }
  const Toast* GetPendingToast(size_t index) const {
    if (index >= toasts_.size()) {
      return nullptr;
    }
    return &toasts_[index];
  }

  // Collapse intermediate steps of a synchronous action into its final
  // confirmation. Keep history, actionable notices, and earlier messages.
  void DismissProgressSuccessesSince(size_t first) {
    if (first >= toasts_.size())
      return;
    toasts_.erase(std::remove_if(toasts_.begin() + first, toasts_.end(),
                                 [](const Toast& toast) {
                                   return toast.type == ToastType::kSuccess &&
                                          !toast.on_action;
                                 }),
                  toasts_.end());
  }

  void Draw() {
    if (toasts_.empty())
      return;
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
    const auto now = now_();

    // Position toasts from the top-right (default) or opt-in top-left, below
    // menu bar. Each anchor maintains its own vertical stack.
    ImVec2 right_pos(viewport->WorkPos.x + viewport->WorkSize.x - 16.0f,
                     viewport->WorkPos.y + 48.0f);
    // Inset the map-side hint past the editor rail and the map toolbar.
    ImVec2 left_pos(viewport->WorkPos.x + 80.0f, viewport->WorkPos.y + 96.0f);

    // Iterate copy so we can mutate ttl while drawing ordered from newest.
    for (auto it = toasts_.begin(); it != toasts_.end();) {
      Toast& t = *it;

      // Use theme colors for toast backgrounds
      ImVec4 bg;
      ImVec4 text_color;
      ImVec4 btn_bg;
      ImVec4 btn_hover;
      ImVec4 btn_active;
      ImVec4 btn_border;
      auto apply_semantic_toast = [&](const gui::Color& fill) {
        bg = gui::ConvertColorToImVec4(fill.WithAlpha(0.95f));
        const float luminance =
            0.2126f * bg.x + 0.7152f * bg.y + 0.0722f * bg.z;
        const bool light_bg = luminance > 0.55f;
        const gui::Color dark_ink{0.0f, 0.0f, 0.0f, 1.0f};
        const gui::Color light_ink{1.0f, 1.0f, 1.0f, 1.0f};
        const gui::Color& ink = light_bg ? dark_ink : light_ink;
        text_color = ink;
        btn_bg = dark_ink.WithAlpha(light_bg ? 0.12f : 0.25f);
        btn_hover = ink.WithAlpha(light_bg ? 0.22f : 0.20f);
        btn_active = dark_ink.WithAlpha(light_bg ? 0.32f : 0.40f);
        btn_border = ink.WithAlpha(light_bg ? 0.30f : 0.38f);
      };
      switch (t.type) {
        case ToastType::kInfo:
          bg = gui::GetSurfaceContainerHighVec4();
          bg.w = 0.95f;
          text_color = gui::ConvertColorToImVec4(theme.text_primary);
          btn_bg = gui::GetSurfaceContainerHighestVec4();
          btn_hover = gui::ConvertColorToImVec4(theme.header_hovered);
          btn_active = gui::ConvertColorToImVec4(theme.header_active);
          btn_border = theme.text_primary.WithAlpha(0.30f);
          break;
        case ToastType::kSuccess:
          apply_semantic_toast(theme.success);
          break;
        case ToastType::kWarning:
          apply_semantic_toast(theme.warning);
          break;
        case ToastType::kError:
          apply_semantic_toast(theme.error);
          break;
      }

      const bool left_anchor = (t.anchor == ToastAnchor::kTopLeft);
      ImVec2& anchor_pos = left_anchor ? left_pos : right_pos;
      const ImVec2 pivot = left_anchor ? ImVec2(0.f, 0.f) : ImVec2(1.f, 0.f);

      ImGui::SetNextWindowViewport(viewport->ID);
      ImGui::SetNextWindowBgAlpha(bg.w);
      ImGui::SetNextWindowPos(anchor_pos, ImGuiCond_Always, pivot);
      ImGuiWindowFlags flags =
          ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize |
          ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoSavedSettings |
          ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoFocusOnAppearing;

      gui::StyleColorGuard color_guard({{ImGuiCol_WindowBg, bg},
                                        {ImGuiCol_Text, text_color},
                                        {ImGuiCol_Button, btn_bg},
                                        {ImGuiCol_ButtonHovered, btn_hover},
                                        {ImGuiCol_ButtonActive, btn_active},
                                        {ImGuiCol_Border, btn_border}});
      gui::StyleVarGuard var_guard(
          {{ImGuiStyleVar_WindowRounding, 6.0f},
           {ImGuiStyleVar_WindowPadding, ImVec2(12.0f, 8.0f)},
           {ImGuiStyleVar_FrameRounding, 4.0f},
           {ImGuiStyleVar_FrameBorderSize, 1.0f}});

      // Use unique window name per toast to allow multiple
      char window_name[32];
      snprintf(window_name, sizeof(window_name), "##toast_%p", (void*)&t);

      bool action_clicked = false;
      bool hovered = false;
      float toast_height = 0.0f;
      if (ImGui::Begin(window_name, nullptr, flags)) {
        // Constrain width so long migrant tips wrap instead of spanning the
        // display.
        const float max_width = std::min(360.0f, viewport->WorkSize.x * 0.4f);
        {
          gui::TextWrapScope wrap_scope(ImGui::GetCursorPos().x + max_width);
          ImGui::TextUnformatted(t.message.c_str());
        }
        const bool show_copy =
            (t.type == ToastType::kError || t.type == ToastType::kWarning);
        if (!t.action_label.empty() || show_copy) {
          ImGui::Spacing();
          if (!t.action_label.empty()) {
            if (ImGui::SmallButton(t.action_label.c_str())) {
              action_clicked = true;
            }
          }
          if (show_copy) {
            if (!t.action_label.empty()) {
              ImGui::SameLine();
            }
            gui::IdScope copy_scope("toast_copy");
            if (ImGui::SmallButton(tr("Copy"))) {
              ImGui::SetClipboardText(t.message.c_str());
            }
          }
        }
        hovered = ImGui::IsWindowHovered(
            ImGuiHoveredFlags_AllowWhenBlockedByActiveItem);
        toast_height = ImGui::GetWindowSize().y;
      }
      ImGui::End();

      if (action_clicked) {
        if (t.on_action) {
          t.on_action();
        }
        it = toasts_.erase(it);
        continue;
      }

      // Frame DeltaTime can include a modal dialog before this toast existed.
      const auto elapsed = std::chrono::duration<float>(now - t.last_tick);
      t.last_tick = now;
      // Decrease TTL (pause while hovered so users can reach the action).
      if (!hovered) {
        t.ttl_seconds -= elapsed.count();
      }
      if (t.ttl_seconds <= 0.f) {
        it = toasts_.erase(it);
      } else {
        // ItemRect is only the last text/button. Stack by the full toast
        // window height so actionable toasts cannot overlap the next toast.
        anchor_pos.y += std::max(toast_height, ImGui::GetFrameHeight()) + 8.f;
        ++it;
      }
    }
  }

  // Notification history methods
  size_t GetUnreadCount() const {
    size_t count = 0;
    for (const auto& entry : notification_history_) {
      if (!entry.read)
        ++count;
    }
    return count;
  }

  const std::deque<NotificationEntry>& GetHistory() const {
    return notification_history_;
  }

  void MarkAllRead() {
    for (auto& entry : notification_history_) {
      entry.read = true;
    }
  }

  void ClearHistory() { notification_history_.clear(); }

 private:
  std::function<Clock::time_point()> now_;
  std::deque<Toast> toasts_;
  std::deque<NotificationEntry> notification_history_;

  // Dedup state: suppress rapid-fire identical toasts.
  std::string last_shown_message_;
  ToastType last_shown_type_ = ToastType::kInfo;
  std::chrono::steady_clock::time_point last_shown_time_{};
  size_t dedup_suppressed_count_ = 0;
};

}  // namespace editor
}  // namespace yaze

#endif  // YAZE_APP_EDITOR_SYSTEM_TOAST_MANAGER_H
