#include "app/gui/animation/animator.h"

#include <algorithm>
#include <cmath>

#include "app/gui/core/theme_manager.h"
#include "imgui/imgui.h"

namespace yaze {
namespace gui {

float Animator::Lerp(float a, float b, float t) {
  return a + (b - a) * t;
}

float Animator::EaseOutCubic(float t) {
  float inv = 1.0f - t;
  return 1.0f - (inv * inv * inv);
}

float Animator::EaseInOutCubic(float t) {
  return t < 0.5f ? 4.0f * t * t * t
                  : 1.0f - std::pow(-2.0f * t + 2.0f, 3.0f) / 2.0f;
}

float Animator::EaseOutElastic(float t) {
  const float c4 = (2.0f * 3.14159265f) / 3.0f;
  if (t <= 0.0f)
    return 0.0f;
  if (t >= 1.0f)
    return 1.0f;
  return std::pow(2.0f, -10.0f * t) * std::sin((t * 10.0f - 0.75f) * c4) + 1.0f;
}

float Animator::EaseOutBack(float t) {
  const float c1 = 1.70158f;
  const float c3 = c1 + 1.0f;
  float tm1 = t - 1.0f;
  return 1.0f + c3 * tm1 * tm1 * tm1 + c1 * tm1 * tm1;
}

ImVec4 Animator::LerpColor(ImVec4 a, ImVec4 b, float t) {
  return ImVec4(Lerp(a.x, b.x, t), Lerp(a.y, b.y, t), Lerp(a.z, b.z, t),
                Lerp(a.w, b.w, t));
}

float Animator::Animate(const std::string& panel_id, const std::string& anim_id,
                        float target, float speed) {
  auto& state = GetState(panel_id, anim_id);
  if (!state.has_value) {
    state.value = target;
    state.velocity = 0.0f;
    state.has_value = true;
    return target;
  }

  if (!IsEnabled()) {
    state.value = target;
    state.velocity = 0.0f;
    return target;
  }

  const float prev_value = state.value;
  const float dt = GetClampedDeltaTime();
  const float t = ComputeStep(speed);
  state.value = Lerp(prev_value, target, t);
  state.velocity = (dt > 0.0f) ? (state.value - prev_value) / dt : 0.0f;
  return state.value;
}

float Animator::AnimateSpring(const std::string& panel_id,
                              const std::string& anim_id, float target,
                              const SpringConfig& config) {
  auto& state = GetState(panel_id, anim_id);
  if (!state.has_value) {
    state.value = target;
    state.velocity = 0.0f;
    state.has_value = true;
    return target;
  }

  if (!IsEnabled()) {
    state.value = target;
    state.velocity = 0.0f;
    return target;
  }

  const float dt = GetClampedDeltaTime();
  if (dt <= 0.0f) {
    return state.value;
  }

  const auto& theme = ThemeManager::Get().GetCurrentTheme();
  const float speed_scale =
      std::max(0.0f, theme.animation_speed * GetProfileSpeedMultiplier());
  const float mass = std::max(config.mass, 1e-4f);
  const float stiffness = std::max(config.stiffness, 0.0f);
  const float omega = std::sqrt(stiffness / mass) * speed_scale;
  const float damping_ratio = std::max(config.damping_ratio, 0.0f);
  const float rest_threshold = std::max(config.rest_threshold, 1e-6f);

  StepSpring(state.value, state.velocity, target, omega, damping_ratio, dt,
             rest_threshold);
  return state.value;
}

float Animator::GetVelocity(const std::string& panel_id,
                            const std::string& anim_id) const {
  auto panel_it = panels_.find(panel_id);
  if (panel_it == panels_.end()) {
    return 0.0f;
  }
  auto anim_it = panel_it->second.find(anim_id);
  if (anim_it == panel_it->second.end() || !anim_it->second.has_value) {
    return 0.0f;
  }
  return anim_it->second.velocity;
}

ImVec4 Animator::AnimateColor(const std::string& panel_id,
                              const std::string& anim_id, ImVec4 target,
                              float speed) {
  auto& state = GetState(panel_id, anim_id);
  if (!state.has_color) {
    state.color = target;
    state.has_color = true;
    return target;
  }

  if (!IsEnabled()) {
    state.color = target;
    return target;
  }

  float t = ComputeStep(speed);
  state.color = LerpColor(state.color, target, t);
  return state.color;
}

void Animator::ClearAnimationsForPanel(const std::string& panel_id) {
  panels_.erase(panel_id);
  panel_transitions_.erase(panel_id);
  pushed_transition_alpha_.erase(panel_id);
}

void Animator::ClearWorkspaceTransitionState() {
  panel_transitions_.clear();
  pushed_transition_alpha_.clear();

  for (auto panel_it = panels_.begin(); panel_it != panels_.end();) {
    panel_it->second.erase("panel_alpha");
    panel_it->second.erase("category_transition");
    if (panel_it->second.empty()) {
      panel_it = panels_.erase(panel_it);
    } else {
      ++panel_it;
    }
  }
}

void Animator::ClearAllAnimations() {
  panels_.clear();
  panel_transitions_.clear();
  pushed_transition_alpha_.clear();
}

MotionProfile Animator::ClampMotionProfile(int raw_profile) {
  if (raw_profile <= static_cast<int>(MotionProfile::kSnappy)) {
    return MotionProfile::kSnappy;
  }
  if (raw_profile >= static_cast<int>(MotionProfile::kRelaxed)) {
    return MotionProfile::kRelaxed;
  }
  return MotionProfile::kStandard;
}

void Animator::SetMotionPreferences(bool reduced_motion,
                                    MotionProfile profile) {
  reduced_motion_ = reduced_motion;
  motion_profile_ = profile;
  if (reduced_motion_) {
    for (auto& [panel_id, state] : panel_transitions_) {
      (void)panel_id;
      state.progress = state.target_progress;
      state.velocity = 0.0f;
      state.active = false;
    }
    for (auto& [panel_id, anim_map] : panels_) {
      (void)panel_id;
      for (auto& [anim_id, anim_state] : anim_map) {
        (void)anim_id;
        anim_state.velocity = 0.0f;
      }
    }
  }
}

void Animator::BeginPanelTransition(const std::string& panel_id,
                                    TransitionType type) {
  if (!IsEnabled() || type == TransitionType::kNone) {
    auto iter = panel_transitions_.find(panel_id);
    if (iter != panel_transitions_.end()) {
      iter->second.type = type;
      iter->second.progress = 1.0f;
      iter->second.target_progress = 1.0f;
      iter->second.velocity = 0.0f;
      iter->second.active = false;
    }
    return;
  }

  auto iter = panel_transitions_.find(panel_id);
  if (iter != panel_transitions_.end() && iter->second.active) {
    // Interrupt/retarget an in-flight transition cleanly without snapping
    // progress back to 0 or discarding momentum.
    iter->second.type = type;
    iter->second.target_progress = 1.0f;
    SetTransitionOffsets(iter->second, type);
    return;
  }

  auto& state = panel_transitions_[panel_id];
  state.type = type;
  state.progress = 0.0f;
  state.target_progress = 1.0f;
  state.velocity = 0.0f;
  state.active = true;
  SetTransitionOffsets(state, type);
}

void Animator::RetargetPanelTransition(const std::string& panel_id,
                                       TransitionType type,
                                       float target_progress) {
  const float clamped_target = std::clamp(target_progress, 0.0f, 1.0f);
  if (!IsEnabled() || type == TransitionType::kNone) {
    auto& state = panel_transitions_[panel_id];
    state.type = type;
    state.progress = clamped_target;
    state.target_progress = clamped_target;
    state.velocity = 0.0f;
    state.active = false;
    SetTransitionOffsets(state, type);
    return;
  }

  auto iter = panel_transitions_.find(panel_id);
  if (iter == panel_transitions_.end()) {
    auto& state = panel_transitions_[panel_id];
    state.type = type;
    state.progress = (clamped_target >= 0.5f) ? 0.0f : 1.0f;
    state.target_progress = clamped_target;
    state.velocity = 0.0f;
    state.active = true;
    SetTransitionOffsets(state, type);
    return;
  }

  auto& state = iter->second;
  state.type = type;
  state.target_progress = clamped_target;
  SetTransitionOffsets(state, type);
  constexpr float kTransitionRestThreshold = 0.002f;
  if (std::abs(state.progress - clamped_target) <= kTransitionRestThreshold &&
      std::abs(state.velocity) <= kTransitionRestThreshold) {
    state.progress = clamped_target;
    state.velocity = 0.0f;
    state.active = false;
  } else {
    state.active = true;
  }
}

Animator::PanelTransition Animator::UpdatePanelTransition(
    const std::string& panel_id, float speed) {
  auto iter = panel_transitions_.find(panel_id);

  if (!IsEnabled()) {
    if (iter != panel_transitions_.end()) {
      auto& state = iter->second;
      state.progress = state.target_progress;
      state.velocity = 0.0f;
      state.active = false;
      return BuildPanelTransition(state, /*is_complete=*/true);
    }
    return PanelTransition{};  // Default: fully visible, no offset, complete
  }

  if (iter == panel_transitions_.end()) {
    return PanelTransition{};  // No registered transition
  }

  auto& state = iter->second;
  if (!state.active) {
    return BuildPanelTransition(state, /*is_complete=*/true);
  }

  const float dt = GetClampedDeltaTime();
  if (dt > 0.0f) {
    const auto& theme = ThemeManager::Get().GetCurrentTheme();
    const float omega = std::max(0.0f, speed * 2.5f * theme.animation_speed *
                                           GetProfileSpeedMultiplier());
    constexpr float kTransitionRestThreshold = 0.002f;
    StepSpring(state.progress, state.velocity, state.target_progress, omega,
               /*damping_ratio=*/1.0f, dt, kTransitionRestThreshold);

    const float velocity_threshold =
        kTransitionRestThreshold * std::max(1.0f, omega);
    if (std::abs(state.progress - state.target_progress) <=
            kTransitionRestThreshold &&
        std::abs(state.velocity) <= velocity_threshold) {
      state.progress = state.target_progress;
      state.velocity = 0.0f;
      state.active = false;
    }
  }

  return BuildPanelTransition(state, /*is_complete=*/!state.active);
}

bool Animator::IsPanelTransitioning(const std::string& panel_id) const {
  if (!IsEnabled()) {
    return false;
  }
  auto iter = panel_transitions_.find(panel_id);
  return iter != panel_transitions_.end() && iter->second.active;
}

void Animator::ApplyPanelTransitionPre(const std::string& panel_id) {
  if (!IsEnabled()) {
    return;
  }
  auto iter = panel_transitions_.find(panel_id);
  if (iter == panel_transitions_.end() || !iter->second.active) {
    return;
  }

  auto transition = UpdatePanelTransition(panel_id);
  if (transition.is_complete) {
    return;
  }

  // Set window position offset for slide transitions
  if (transition.offset_x != 0.0f || transition.offset_y != 0.0f) {
    ImVec2 window_pos = ImGui::GetCursorScreenPos();
    ImGui::SetNextWindowPos(ImVec2(window_pos.x + transition.offset_x,
                                   window_pos.y + transition.offset_y),
                            ImGuiCond_Always);
  }

  // Multiply with any alpha already applied this frame so workspace fade
  // transitions compose with panel-alpha fades instead of overwriting them.
  ImGui::PushStyleVar(ImGuiStyleVar_Alpha,
                      ImGui::GetStyle().Alpha * transition.alpha);
  pushed_transition_alpha_.insert(panel_id);
}

void Animator::ApplyPanelTransitionPost(const std::string& panel_id) {
  // Pop only when pre-pass pushed this frame.
  if (pushed_transition_alpha_.erase(panel_id) > 0) {
    ImGui::PopStyleVar();
  }
}

bool Animator::IsEnabled() const {
  if (ImGui::GetCurrentContext() == nullptr) {
    return false;
  }
  if (reduced_motion_) {
    return false;
  }
  const auto& theme = ThemeManager::Get().GetCurrentTheme();
  return theme.enable_animations;
}

Animator::AnimationState& Animator::GetState(const std::string& panel_id,
                                             const std::string& anim_id) {
  return panels_[panel_id][anim_id];
}

float Animator::GetClampedDeltaTime() const {
  if (ImGui::GetCurrentContext() == nullptr) {
    return 0.0f;
  }
  const float delta = ImGui::GetIO().DeltaTime;
  if (!std::isfinite(delta) || delta <= 0.0f) {
    return 0.0f;
  }
  return std::min(delta, kMaxDeltaTime);
}

float Animator::ComputeStep(float speed) const {
  if (ImGui::GetCurrentContext() == nullptr) {
    return 1.0f;
  }

  const auto& theme = ThemeManager::Get().GetCurrentTheme();
  const float scaled_speed = std::max(
      0.0f, speed * theme.animation_speed * GetProfileSpeedMultiplier());
  const float delta = GetClampedDeltaTime();
  const float t = 1.0f - std::exp(-scaled_speed * delta);
  return std::clamp(t, 0.0f, 1.0f);
}

float Animator::GetProfileSpeedMultiplier() const {
  switch (motion_profile_) {
    case MotionProfile::kSnappy:
      return 1.35f;
    case MotionProfile::kRelaxed:
      return 0.72f;
    case MotionProfile::kStandard:
    default:
      return 1.0f;
  }
}

void Animator::SetTransitionOffsets(PanelTransitionState& state,
                                    TransitionType type) {
  switch (type) {
    case TransitionType::kSlideLeft:
      state.initial_offset_x = -50.0f;
      state.initial_offset_y = 0.0f;
      break;
    case TransitionType::kSlideRight:
      state.initial_offset_x = 50.0f;
      state.initial_offset_y = 0.0f;
      break;
    case TransitionType::kSlideUp:
      state.initial_offset_x = 0.0f;
      state.initial_offset_y = 50.0f;
      break;
    case TransitionType::kSlideDown:
      state.initial_offset_x = 0.0f;
      state.initial_offset_y = -50.0f;
      break;
    default:
      state.initial_offset_x = 0.0f;
      state.initial_offset_y = 0.0f;
      break;
  }
}

Animator::PanelTransition Animator::BuildPanelTransition(
    const PanelTransitionState& state, bool is_complete) {
  PanelTransition result;
  result.is_complete = is_complete;
  const float p = std::clamp(state.progress, 0.0f, 1.0f);

  switch (state.type) {
    case TransitionType::kFade:
      result.alpha = p;
      break;

    case TransitionType::kSlideLeft:
    case TransitionType::kSlideRight:
    case TransitionType::kSlideUp:
    case TransitionType::kSlideDown:
      result.alpha = p;
      result.offset_x = state.initial_offset_x * (1.0f - p);
      result.offset_y = state.initial_offset_y * (1.0f - p);
      break;

    case TransitionType::kScale:
      result.alpha = p;
      result.scale = 0.8f + (0.2f * p);  // Scale from 0.8 to 1.0
      break;

    case TransitionType::kExpand:
      result.alpha = p;
      result.scale = p;  // Scale from 0 to 1
      break;

    case TransitionType::kNone:
    default:
      break;
  }

  return result;
}

void Animator::StepSpring(float& value, float& velocity, float target,
                          float omega, float damping_ratio, float dt,
                          float rest_threshold) {
  if (dt <= 0.0f || omega <= 1e-5f) {
    return;
  }

  const float x0 = value - target;
  const float v0 = velocity;

  if (std::abs(damping_ratio - 1.0f) < 1e-4f) {
    // Critically damped: x(t) = target + e^(-w*t) * (x0 + (v0 + w*x0) * t)
    const float exp_term = std::exp(-omega * dt);
    const float c2 = v0 + omega * x0;
    value = target + exp_term * (x0 + c2 * dt);
    velocity = exp_term * (v0 - omega * c2 * dt);
  } else if (damping_ratio < 1.0f) {
    // Underdamped: damped sinusoid
    const float omega_d =
        omega * std::sqrt(1.0f - damping_ratio * damping_ratio);
    const float exp_term = std::exp(-damping_ratio * omega * dt);
    const float cos_term = std::cos(omega_d * dt);
    const float sin_term = std::sin(omega_d * dt);
    const float a = x0;
    const float b = (v0 + damping_ratio * omega * x0) / omega_d;
    value = target + exp_term * (a * cos_term + b * sin_term);
    velocity =
        exp_term * ((b * omega_d - a * damping_ratio * omega) * cos_term -
                    (a * omega_d + b * damping_ratio * omega) * sin_term);
  } else {
    // Overdamped: sum of two real exponentials
    const float alpha = omega * std::sqrt(damping_ratio * damping_ratio - 1.0f);
    const float r1 = -damping_ratio * omega + alpha;
    const float r2 = -damping_ratio * omega - alpha;
    const float c1 = (v0 - r2 * x0) / (2.0f * alpha);
    const float c2 = x0 - c1;
    const float e1 = std::exp(r1 * dt);
    const float e2 = std::exp(r2 * dt);
    value = target + c1 * e1 + c2 * e2;
    velocity = c1 * r1 * e1 + c2 * r2 * e2;
  }

  const float velocity_threshold = rest_threshold * std::max(1.0f, omega);
  if (std::abs(value - target) <= rest_threshold &&
      std::abs(velocity) <= velocity_threshold) {
    value = target;
    velocity = 0.0f;
  }
}

Animator& GetAnimator() {
  static Animator animator;
  return animator;
}

}  // namespace gui
}  // namespace yaze
