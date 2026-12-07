#include "app/gui/canvas/canvas_touch_handler.h"

#include <algorithm>
#include <cmath>

namespace yaze {
namespace gui {

namespace {

constexpr float kReferenceFps = 60.0f;
constexpr float kMaxDeltaTime = 0.05f;

float ClampDeltaTime(float dt) {
  if (!std::isfinite(dt) || dt <= 0.0f) {
    return 0.0f;
  }
  return std::min(dt, kMaxDeltaTime);
}

float ResolveFrameDeltaTime() {
  if (ImGui::GetCurrentContext() != nullptr) {
    return ClampDeltaTime(ImGui::GetIO().DeltaTime);
  }
  return 1.0f / kReferenceFps;
}

void StepDampedSpring(float& pos, float& vel_sec, float target, float omega,
                      float damping_ratio, float dt) {
  if (dt <= 0.0f || omega <= 1e-5f) {
    return;
  }

  const float x0 = pos - target;
  const float v0 = vel_sec;

  if (std::abs(damping_ratio - 1.0f) < 1e-4f) {
    const float exp_term = std::exp(-omega * dt);
    const float c2 = v0 + omega * x0;
    pos = target + exp_term * (x0 + c2 * dt);
    vel_sec = exp_term * (v0 - omega * c2 * dt);
  } else if (damping_ratio < 1.0f) {
    const float omega_d =
        omega * std::sqrt(1.0f - damping_ratio * damping_ratio);
    const float exp_term = std::exp(-damping_ratio * omega * dt);
    const float cos_term = std::cos(omega_d * dt);
    const float sin_term = std::sin(omega_d * dt);
    const float a = x0;
    const float b = (v0 + damping_ratio * omega * x0) / omega_d;
    pos = target + exp_term * (a * cos_term + b * sin_term);
    vel_sec = exp_term * ((b * omega_d - a * damping_ratio * omega) * cos_term -
                          (a * omega_d + b * damping_ratio * omega) * sin_term);
  } else {
    const float alpha = omega * std::sqrt(damping_ratio * damping_ratio - 1.0f);
    const float r1 = -damping_ratio * omega + alpha;
    const float r2 = -damping_ratio * omega - alpha;
    const float c1 = (v0 - r2 * x0) / (2.0f * alpha);
    const float c2 = x0 - c1;
    const float e1 = std::exp(r1 * dt);
    const float e2 = std::exp(r2 * dt);
    pos = target + c1 * e1 + c2 * e2;
    vel_sec = c1 * r1 * e1 + c2 * r2 * e2;
  }
}

void ApplyAxisPanWithRubberBand(float& pos, float delta, float min_bound,
                                float max_bound, bool enable_rubber_band,
                                float resistance, float max_overscroll) {
  const float lo = std::min(min_bound, max_bound);
  const float hi = std::max(min_bound, max_bound);
  if (!enable_rubber_band) {
    pos = std::clamp(pos + delta, lo, hi);
    return;
  }

  const float clamped_resistance = std::clamp(resistance, 0.05f, 1.0f);
  const float safe_max_over = std::max(max_overscroll, 1.0f);

  const auto apply_overscroll_delta = [&](float bound, float excess_delta) {
    const float overscroll = std::abs(pos - bound);
    const float scale =
        clamped_resistance / (1.0f + overscroll / safe_max_over);
    pos += excess_delta * scale;
  };

  if (pos < lo) {
    if (delta < 0.0f) {
      apply_overscroll_delta(lo, delta);
    } else {
      pos += delta;
    }
    return;
  }

  if (pos > hi) {
    if (delta > 0.0f) {
      apply_overscroll_delta(hi, delta);
    } else {
      pos += delta;
    }
    return;
  }

  const float next = pos + delta;
  if (next < lo) {
    const float excess = next - lo;
    pos = lo;
    apply_overscroll_delta(lo, excess);
  } else if (next > hi) {
    const float excess = next - hi;
    pos = hi;
    apply_overscroll_delta(hi, excess);
  } else {
    pos = next;
  }
}

}  // namespace

void CanvasTouchHandler::Initialize(const std::string& canvas_id) {
  canvas_id_ = canvas_id;
  Reset();

  // Initialize the global touch input system if not already done
  TouchInput::Initialize();
}

void CanvasTouchHandler::Update() {
  Update(ResolveFrameDeltaTime());
}

void CanvasTouchHandler::Update(float dt) {
  const float clamped_dt = ClampDeltaTime(dt);

  // Clear per-frame gesture flags
  was_tapped_ = false;
  was_double_tapped_ = false;
  was_long_pressed_ = false;

  // Get current gesture state from TouchInput
  auto gesture = TouchInput::GetCurrentGesture();

  // Always handle pointer cancellation even if pointer left canvas bounds
  if (gesture.phase == TouchPhase::kCancelled) {
    CancelActiveGesture();
  } else if (gesture.gesture != TouchGesture::kNone && canvas_hovered_) {
    ProcessGesture(gesture);
  } else {
    prev_pan_offset_ = TouchInput::GetPanOffset();
    prev_scale_ = TouchInput::GetZoomLevel();
  }

  // Process dt-normalized inertia & rubber-band spring-back when released
  if (!TouchInput::IsTouchActive()) {
    ProcessInertiaAndBounds(clamped_dt);
  } else if (!config_.enable_rubber_band &&
             (HasPanBoundsX() || HasPanBoundsY())) {
    ClampPanToBounds();
  }

  // dt-normalized smooth zoom animation (matching 60Hz feel)
  if (config_.enable_smooth_zoom &&
      std::abs(target_scale_ - current_scale_) > 0.001f) {
    if (clamped_dt > 0.0f) {
      const float smoothing = std::clamp(config_.zoom_smoothing, 0.0f, 0.999f);
      const float alpha =
          1.0f - std::pow(1.0f - smoothing, clamped_dt * kReferenceFps);
      current_scale_ += (target_scale_ - current_scale_) * alpha;
    }
  } else {
    current_scale_ = target_scale_;
  }
}

bool CanvasTouchHandler::IsTouchActive() const {
  return TouchInput::IsTouchActive();
}

bool CanvasTouchHandler::IsTouchMode() const {
  return TouchInput::IsTouchMode();
}

bool CanvasTouchHandler::IsRubberBanding() const {
  if (!config_.enable_rubber_band) {
    return false;
  }
  if (HasPanBoundsX()) {
    const float lo = std::min(config_.min_pan_x, config_.max_pan_x);
    const float hi = std::max(config_.min_pan_x, config_.max_pan_x);
    if (scroll_offset_.x < lo || scroll_offset_.x > hi) {
      return true;
    }
  }
  if (HasPanBoundsY()) {
    const float lo = std::min(config_.min_pan_y, config_.max_pan_y);
    const float hi = std::max(config_.min_pan_y, config_.max_pan_y);
    if (scroll_offset_.y < lo || scroll_offset_.y > hi) {
      return true;
    }
  }
  return false;
}

void CanvasTouchHandler::SetInertiaVelocity(ImVec2 velocity) {
  inertia_velocity_ = velocity;
  const float mag =
      std::sqrt(velocity.x * velocity.x + velocity.y * velocity.y);
  inertia_active_ =
      config_.enable_inertia && mag >= config_.inertia_min_velocity;
  if (!inertia_active_) {
    inertia_velocity_ = ImVec2(0, 0);
  }
}

void CanvasTouchHandler::CancelActiveGesture() {
  inertia_active_ = false;
  inertia_velocity_ = ImVec2(0, 0);
  target_scale_ = current_scale_;
  was_tapped_ = false;
  was_double_tapped_ = false;
  was_long_pressed_ = false;
  prev_pan_offset_ = TouchInput::GetPanOffset();
  prev_scale_ = TouchInput::GetZoomLevel();
}

void CanvasTouchHandler::SetScrollOffset(ImVec2 offset) {
  scroll_offset_ = offset;
}

void CanvasTouchHandler::SetScale(float scale) {
  current_scale_ = std::clamp(scale, config_.min_scale, config_.max_scale);
  target_scale_ = current_scale_;
}

void CanvasTouchHandler::ApplyScrollDelta(ImVec2 delta) {
  ApplyPanDelta(delta);
}

void CanvasTouchHandler::ApplyZoomDelta(float delta, ImVec2 center) {
  float new_scale = target_scale_ * (1.0f + delta);
  new_scale = std::clamp(new_scale, config_.min_scale, config_.max_scale);

  // Zoom towards center point
  if (std::abs(new_scale - target_scale_) > 0.001f) {
    float scale_ratio = new_scale / target_scale_;

    // Adjust pan to zoom towards the center point
    scroll_offset_.x = center.x - (center.x - scroll_offset_.x) * scale_ratio;
    scroll_offset_.y = center.y - (center.y - scroll_offset_.y) * scale_ratio;

    target_scale_ = new_scale;
    zoom_center_ = center;
  }
}

void CanvasTouchHandler::Reset() {
  scroll_offset_ = ImVec2(0, 0);
  current_scale_ = 1.0f;
  target_scale_ = 1.0f;
  zoom_center_ = ImVec2(0, 0);
  inertia_velocity_ = ImVec2(0, 0);
  inertia_active_ = false;
  was_tapped_ = false;
  was_double_tapped_ = false;
  was_long_pressed_ = false;
  prev_pan_offset_ = ImVec2(0, 0);
  prev_scale_ = 1.0f;

  // Also reset the global touch state
  TouchInput::ResetCanvasState();
}

void CanvasTouchHandler::ProcessForCanvas(ImVec2 canvas_p0, ImVec2 canvas_sz,
                                          bool is_hovered) {
  canvas_p0_ = canvas_p0;
  canvas_sz_ = canvas_sz;
  canvas_hovered_ = is_hovered;
}

void CanvasTouchHandler::ProcessGesture(const GestureState& gesture) {
  gesture_position_ = gesture.position;

  if (gesture.phase == TouchPhase::kCancelled) {
    CancelActiveGesture();
    return;
  }

  switch (gesture.gesture) {
    case TouchGesture::kTap:
      if (gesture.phase == TouchPhase::kEnded) {
        was_tapped_ = true;
      }
      break;

    case TouchGesture::kDoubleTap:
      if (gesture.phase == TouchPhase::kEnded) {
        was_double_tapped_ = true;
      }
      break;

    case TouchGesture::kLongPress:
      if (gesture.phase == TouchPhase::kBegan) {
        was_long_pressed_ = true;
      }
      break;

    case TouchGesture::kPan:
      if (config_.enable_pan) {
        if (gesture.phase == TouchPhase::kBegan) {
          inertia_active_ = false;
          inertia_velocity_ = ImVec2(0, 0);
        }

        // Get pan offset delta from TouchInput
        ImVec2 global_pan = TouchInput::GetPanOffset();
        ImVec2 pan_delta = ImVec2(global_pan.x - prev_pan_offset_.x,
                                  global_pan.y - prev_pan_offset_.y);

        // Apply pan delta with rubber-band resistance if outside bounds
        ApplyPanDelta(pan_delta);

        // Track dt-normalized velocity for inertia
        if (gesture.phase == TouchPhase::kBegan ||
            gesture.phase == TouchPhase::kChanged) {
          inertia_velocity_ = gesture.velocity;
        }

        // Start inertia when pan ends cleanly
        if (gesture.phase == TouchPhase::kEnded && config_.enable_inertia) {
          float velocity_mag =
              std::sqrt(inertia_velocity_.x * inertia_velocity_.x +
                        inertia_velocity_.y * inertia_velocity_.y);
          if (velocity_mag >= config_.inertia_min_velocity) {
            inertia_active_ = true;
          } else {
            inertia_active_ = false;
            inertia_velocity_ = ImVec2(0, 0);
          }
        }
      }
      break;

    case TouchGesture::kPinchZoom:
      if (config_.enable_zoom) {
        // Get zoom level from TouchInput
        float global_zoom = TouchInput::GetZoomLevel();
        zoom_center_ = TouchInput::GetZoomCenter();

        // Calculate zoom delta
        float zoom_delta = global_zoom - prev_scale_;

        if (std::abs(zoom_delta) > 0.001f) {
          // Apply zoom with pivot at gesture center
          float new_scale = current_scale_ + zoom_delta;
          new_scale =
              std::clamp(new_scale, config_.min_scale, config_.max_scale);

          // Calculate offset adjustment to zoom towards the pinch center
          ImVec2 center_in_canvas =
              ImVec2(zoom_center_.x - canvas_p0_.x - scroll_offset_.x,
                     zoom_center_.y - canvas_p0_.y - scroll_offset_.y);

          float scale_ratio = new_scale / current_scale_;

          // Adjust scroll to keep the pinch center stationary
          scroll_offset_.x =
              zoom_center_.x - canvas_p0_.x - center_in_canvas.x * scale_ratio;
          scroll_offset_.y =
              zoom_center_.y - canvas_p0_.y - center_in_canvas.y * scale_ratio;

          target_scale_ = new_scale;
          current_scale_ = new_scale;  // Immediate update during pinch
        }
      }
      break;

    case TouchGesture::kRotate:
      // Rotation is optional and handled separately by canvas if needed
      break;

    case TouchGesture::kNone:
    default:
      break;
  }

  // Update previous values from TouchInput
  prev_pan_offset_ = TouchInput::GetPanOffset();
  prev_scale_ = TouchInput::GetZoomLevel();
}

void CanvasTouchHandler::ApplyPanDelta(ImVec2 delta) {
  if (HasPanBoundsX()) {
    ApplyAxisPanWithRubberBand(scroll_offset_.x, delta.x, config_.min_pan_x,
                               config_.max_pan_x, config_.enable_rubber_band,
                               config_.rubber_band_resistance,
                               config_.rubber_band_max_overscroll);
  } else {
    scroll_offset_.x += delta.x;
  }

  if (HasPanBoundsY()) {
    ApplyAxisPanWithRubberBand(scroll_offset_.y, delta.y, config_.min_pan_y,
                               config_.max_pan_y, config_.enable_rubber_band,
                               config_.rubber_band_resistance,
                               config_.rubber_band_max_overscroll);
  } else {
    scroll_offset_.y += delta.y;
  }
}

void CanvasTouchHandler::ProcessInertiaAndBounds(float dt) {
  const bool has_bounds_x = HasPanBoundsX();
  const bool has_bounds_y = HasPanBoundsY();

  if (dt <= 0.0f) {
    if (!config_.enable_rubber_band && (has_bounds_x || has_bounds_y)) {
      ClampPanToBounds();
    }
    return;
  }

  const float decel = std::clamp(config_.inertia_deceleration, 1e-4f, 0.9999f);
  const float ln_decel = std::log(decel);
  const float frames = dt * kReferenceFps;
  const float decay = std::pow(decel, frames);
  const float displacement_scale = (decay - 1.0f) / ln_decel;

  const float spring_omega =
      std::sqrt(std::max(config_.rubber_band_stiffness, 1.0f));
  const float spring_damping = std::max(config_.rubber_band_damping, 0.5f);

  bool any_spring_active = false;

  auto step_axis = [&](float& pos, float& vel_60, bool has_bounds,
                       float min_bound, float max_bound) {
    if (!has_bounds) {
      if (inertia_active_) {
        pos += vel_60 * displacement_scale;
        vel_60 *= decay;
      }
      return;
    }

    const float lo = std::min(min_bound, max_bound);
    const float hi = std::max(min_bound, max_bound);

    if (!config_.enable_rubber_band) {
      if (inertia_active_) {
        pos += vel_60 * displacement_scale;
        vel_60 *= decay;
      }
      if (pos < lo || pos > hi) {
        pos = std::clamp(pos, lo, hi);
        vel_60 = 0.0f;
      }
      return;
    }

    const auto step_rubber_band_spring = [&](float target_bound,
                                             float spring_dt) {
      float vel_sec = vel_60 * kReferenceFps;
      StepDampedSpring(pos, vel_sec, target_bound, spring_omega, spring_damping,
                       spring_dt);
      constexpr float kPosRest = 0.05f;
      constexpr float kVelRest = 1.0f;
      if (std::abs(pos - target_bound) <= kPosRest &&
          std::abs(vel_sec) <= kVelRest) {
        pos = target_bound;
        vel_60 = 0.0f;
      } else {
        vel_60 = vel_sec / kReferenceFps;
        any_spring_active = true;
      }
    };

    if (pos < lo) {
      step_rubber_band_spring(lo, dt);
      return;
    }
    if (pos > hi) {
      step_rubber_band_spring(hi, dt);
      return;
    }

    // Inside bounds: run dt-normalized inertia; if momentum crosses a bound,
    // hand off seamlessly into the rubber-band spring with continuous velocity.
    if (!inertia_active_ || std::abs(vel_60) <= 1e-6f) {
      return;
    }

    const float dp = vel_60 * displacement_scale;
    const float next_pos = pos + dp;
    if (next_pos >= lo && next_pos <= hi) {
      pos = next_pos;
      vel_60 *= decay;
      return;
    }

    const float bound = (next_pos > hi) ? hi : lo;
    const float dist_to_bound = bound - pos;
    const float ratio =
        std::clamp(1.0f + (dist_to_bound * ln_decel) / vel_60, decay, 1.0f);
    const float dt_hit =
        std::clamp(std::log(ratio) / (kReferenceFps * ln_decel), 0.0f, dt);
    const float dt_rem = std::max(0.0f, dt - dt_hit);

    pos = bound;
    vel_60 *= ratio;
    step_rubber_band_spring(bound, dt_rem);
  };

  step_axis(scroll_offset_.x, inertia_velocity_.x, has_bounds_x,
            config_.min_pan_x, config_.max_pan_x);
  step_axis(scroll_offset_.y, inertia_velocity_.y, has_bounds_y,
            config_.min_pan_y, config_.max_pan_y);

  if (inertia_active_ && !any_spring_active) {
    const float vel_mag = std::sqrt(inertia_velocity_.x * inertia_velocity_.x +
                                    inertia_velocity_.y * inertia_velocity_.y);
    if (vel_mag < config_.inertia_min_velocity) {
      inertia_active_ = false;
      inertia_velocity_ = ImVec2(0, 0);
    }
  } else if (!any_spring_active && !inertia_active_) {
    inertia_velocity_ = ImVec2(0, 0);
  }
}

void CanvasTouchHandler::ClampPanToBounds() {
  if (HasPanBoundsX()) {
    const float lo = std::min(config_.min_pan_x, config_.max_pan_x);
    const float hi = std::max(config_.min_pan_x, config_.max_pan_x);
    scroll_offset_.x = std::clamp(scroll_offset_.x, lo, hi);
  }

  if (HasPanBoundsY()) {
    const float lo = std::min(config_.min_pan_y, config_.max_pan_y);
    const float hi = std::max(config_.min_pan_y, config_.max_pan_y);
    scroll_offset_.y = std::clamp(scroll_offset_.y, lo, hi);
  }
}

bool CanvasTouchHandler::HasPanBoundsX() const {
  return config_.min_pan_x != 0.0f || config_.max_pan_x != 0.0f;
}

bool CanvasTouchHandler::HasPanBoundsY() const {
  return config_.min_pan_y != 0.0f || config_.max_pan_y != 0.0f;
}

}  // namespace gui
}  // namespace yaze
