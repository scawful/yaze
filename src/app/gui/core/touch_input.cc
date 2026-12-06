#include "app/gui/core/touch_input.h"

#include <algorithm>
#include <chrono>
#include <cmath>

#include "imgui/imgui.h"
#include "util/log.h"

#ifdef __EMSCRIPTEN__
#include <emscripten.h>
#include <emscripten/html5.h>
#endif

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

namespace yaze {
namespace gui {

namespace {

constexpr float kReferenceFps = 60.0f;
constexpr float kMaxDeltaTime = 0.05f;

// Static state for touch input system
struct TouchInputState {
  bool initialized = false;
  bool touch_mode = false;  // true if last input was touch
  bool pan_zoom_enabled = true;

  // Touch points
  std::array<TouchPoint, TouchInput::kMaxTouchPoints> touch_points;
  int active_touch_count = 0;

  // Gesture recognition state
  GestureState current_gesture;
  GestureState previous_gesture;
  bool single_finger_drag_active = false;
  bool pending_cancel = false;

  // Tap detection state
  ImVec2 last_tap_position = ImVec2(0, 0);
  double last_tap_time = 0.0;
  bool potential_tap = false;
  bool potential_double_tap = false;

  // Long press detection
  bool long_press_detected = false;
  double touch_start_time = 0.0;

  // Canvas transform state
  ImVec2 pan_offset = ImVec2(0, 0);
  float zoom_level = 1.0f;
  float rotation = 0.0f;
  ImVec2 zoom_center = ImVec2(0, 0);

  // Inertia state (velocity in pixels per 60Hz reference frame)
  ImVec2 inertia_velocity = ImVec2(0, 0);
  bool inertia_active = false;
  double last_update_time = 0.0;

  // Two-finger gesture tracking
  float initial_pinch_distance = 0.0f;
  float initial_rotation_angle = 0.0f;
  ImVec2 initial_pan_center = ImVec2(0, 0);

  // Configuration
  TouchConfig config;

  // Callback
  std::function<void(const GestureState&)> gesture_callback;
};

TouchInputState g_touch_state;

// Helper functions
float ClampDeltaTime(float dt) {
  if (!std::isfinite(dt) || dt <= 0.0f) {
    return 0.0f;
  }
  return std::min(dt, kMaxDeltaTime);
}

float Distance(ImVec2 a, ImVec2 b) {
  float dx = b.x - a.x;
  float dy = b.y - a.y;
  return std::sqrt(dx * dx + dy * dy);
}

float Angle(ImVec2 a, ImVec2 b) {
  return std::atan2(b.y - a.y, b.x - a.x);
}

ImVec2 Midpoint(ImVec2 a, ImVec2 b) {
  return ImVec2((a.x + b.x) * 0.5f, (a.y + b.y) * 0.5f);
}

double GetTime() {
#ifdef __EMSCRIPTEN__
  return emscripten_get_now() / 1000.0;  // Convert ms to seconds
#else
  auto now = std::chrono::steady_clock::now();
  auto duration = now.time_since_epoch();
  return std::chrono::duration<double>(duration).count();
#endif
}

float ResolveFrameDeltaTime() {
  if (ImGui::GetCurrentContext() != nullptr) {
    return ClampDeltaTime(ImGui::GetIO().DeltaTime);
  }
  const double now = GetTime();
  if (g_touch_state.last_update_time <= 0.0) {
    g_touch_state.last_update_time = now;
    return 1.0f / kReferenceFps;
  }
  const float elapsed =
      static_cast<float>(now - g_touch_state.last_update_time);
  g_touch_state.last_update_time = now;
  return ClampDeltaTime(elapsed);
}

TouchPoint* FindTouchById(int id) {
  for (auto& touch : g_touch_state.touch_points) {
    if (touch.active && touch.id == id) {
      return &touch;
    }
  }
  return nullptr;
}

TouchPoint* FindInactiveSlot() {
  for (auto& touch : g_touch_state.touch_points) {
    if (!touch.active) {
      return &touch;
    }
  }
  return nullptr;
}

void CountActiveTouches() {
  g_touch_state.active_touch_count = 0;
  for (const auto& touch : g_touch_state.touch_points) {
    if (touch.active) {
      g_touch_state.active_touch_count++;
    }
  }
}

// Get the first N active touch points
std::array<TouchPoint*, 2> GetFirstTwoTouches() {
  std::array<TouchPoint*, 2> result = {nullptr, nullptr};
  int found = 0;
  for (auto& touch : g_touch_state.touch_points) {
    if (touch.active && found < 2) {
      result[found++] = &touch;
    }
  }
  return result;
}

}  // namespace

// === Public API Implementation ===

void TouchInput::Initialize() {
  if (g_touch_state.initialized) {
    return;
  }

  // Reset all state
  g_touch_state = TouchInputState();
  g_touch_state.initialized = true;

  // Initialize touch points
  for (auto& touch : g_touch_state.touch_points) {
    touch = TouchPoint();
  }

  // Platform-specific initialization
  InitializePlatform();

  LOG_INFO("TouchInput", "Touch input system initialized");
}

void TouchInput::Shutdown() {
  if (!g_touch_state.initialized) {
    return;
  }

  ShutdownPlatform();
  g_touch_state.initialized = false;

  LOG_INFO("TouchInput", "Touch input system shut down");
}

void TouchInput::Update() {
  Update(ResolveFrameDeltaTime());
}

void TouchInput::Update(float dt) {
  if (!g_touch_state.initialized) {
    return;
  }

  const float clamped_dt = ClampDeltaTime(dt);

  // Store previous gesture for phase detection
  g_touch_state.previous_gesture = g_touch_state.current_gesture;

  // Update gesture recognition
  UpdateGestureRecognition(clamped_dt);

  // Process inertia if active
  if (g_touch_state.inertia_active) {
    ProcessInertia(clamped_dt);
  }

  // Translate to ImGui events
  TranslateToImGuiEvents();

  // Invoke callback if gesture state changed
  if (g_touch_state.gesture_callback &&
      (g_touch_state.current_gesture.gesture != TouchGesture::kNone ||
       g_touch_state.previous_gesture.gesture != TouchGesture::kNone ||
       g_touch_state.current_gesture.phase == TouchPhase::kCancelled)) {
    g_touch_state.gesture_callback(g_touch_state.current_gesture);
  }
}

bool TouchInput::IsDragActive() {
  return g_touch_state.single_finger_drag_active;
}

void TouchInput::CancelActiveGestures() {
  auto& state = g_touch_state;
  for (auto& touch : state.touch_points) {
    touch.active = false;
  }
  state.active_touch_count = 0;
  state.potential_tap = false;
  state.potential_double_tap = false;
  state.long_press_detected = false;
  state.single_finger_drag_active = false;
  state.inertia_active = false;
  state.inertia_velocity = ImVec2(0, 0);
  state.pending_cancel = true;

  auto& gesture = state.current_gesture;
  gesture.phase = TouchPhase::kCancelled;
  gesture.velocity = ImVec2(0, 0);
  gesture.translation = ImVec2(0, 0);
  gesture.scale_delta = 0.0f;
  gesture.rotation_delta = 0.0f;
  gesture.touch_count = 0;
}

bool TouchInput::IsTouchActive() {
  return g_touch_state.active_touch_count > 0;
}

bool TouchInput::IsTouchMode() {
  return g_touch_state.touch_mode;
}

GestureState TouchInput::GetCurrentGesture() {
  return g_touch_state.current_gesture;
}

TouchPoint TouchInput::GetTouchPoint(int index) {
  if (index >= 0 && index < kMaxTouchPoints) {
    return g_touch_state.touch_points[index];
  }
  return TouchPoint();
}

int TouchInput::GetActiveTouchCount() {
  return g_touch_state.active_touch_count;
}

void TouchInput::SetPanZoomEnabled(bool enabled) {
  g_touch_state.pan_zoom_enabled = enabled;
}

bool TouchInput::IsPanZoomEnabled() {
  return g_touch_state.pan_zoom_enabled;
}

ImVec2 TouchInput::GetPanOffset() {
  return g_touch_state.pan_offset;
}

float TouchInput::GetZoomLevel() {
  return g_touch_state.zoom_level;
}

float TouchInput::GetRotation() {
  return g_touch_state.rotation;
}

ImVec2 TouchInput::GetZoomCenter() {
  return g_touch_state.zoom_center;
}

void TouchInput::ApplyPanOffset(ImVec2 offset) {
  g_touch_state.pan_offset.x += offset.x;
  g_touch_state.pan_offset.y += offset.y;
}

void TouchInput::SetZoomLevel(float zoom) {
  auto& config = g_touch_state.config;
  g_touch_state.zoom_level = std::clamp(zoom, config.min_zoom, config.max_zoom);
}

void TouchInput::SetPanOffset(ImVec2 offset) {
  g_touch_state.pan_offset = offset;
}

void TouchInput::ResetCanvasState() {
  g_touch_state.pan_offset = ImVec2(0, 0);
  g_touch_state.zoom_level = 1.0f;
  g_touch_state.rotation = 0.0f;
  g_touch_state.inertia_velocity = ImVec2(0, 0);
  g_touch_state.inertia_active = false;
}

TouchConfig& TouchInput::GetConfig() {
  return g_touch_state.config;
}

void TouchInput::SetGestureCallback(
    std::function<void(const GestureState&)> callback) {
  g_touch_state.gesture_callback = callback;
}

// === Internal Implementation ===

void TouchInput::UpdateGestureRecognition(float dt) {
  auto& state = g_touch_state;
  auto& gesture = state.current_gesture;
  auto& config = state.config;
  double current_time = GetTime();

  CountActiveTouches();

  // Update touch count in gesture state
  gesture.touch_count = state.active_touch_count;

  if (state.pending_cancel) {
    state.pending_cancel = false;
    gesture.phase = TouchPhase::kCancelled;
    gesture.velocity = ImVec2(0, 0);
    gesture.translation = ImVec2(0, 0);
    gesture.scale_delta = 0.0f;
    gesture.rotation_delta = 0.0f;
    state.inertia_active = false;
    state.inertia_velocity = ImVec2(0, 0);
    state.single_finger_drag_active = false;
    state.potential_tap = false;
    state.long_press_detected = false;
    return;
  }

  if (state.active_touch_count == 0) {
    // Clear terminal gesture state on the frame after it was reported.
    if (state.previous_gesture.phase == TouchPhase::kEnded ||
        state.previous_gesture.phase == TouchPhase::kCancelled) {
      gesture.gesture = TouchGesture::kNone;
      gesture.phase = TouchPhase::kBegan;
      gesture.velocity = ImVec2(0, 0);
      gesture.translation = ImVec2(0, 0);
      gesture.scale_delta = 0.0f;
      gesture.rotation_delta = 0.0f;
      state.potential_tap = false;
      state.long_press_detected = false;
      state.single_finger_drag_active = false;
      return;
    }

    // No touches - check for completed gestures

    // Check if we had a tap
    if (state.potential_tap && !state.long_press_detected &&
        !state.single_finger_drag_active) {
      double tap_duration = current_time - state.touch_start_time;
      if (tap_duration <= config.tap_max_duration) {
        // Check for double tap
        double time_since_last_tap = current_time - state.last_tap_time;
        if (state.potential_double_tap &&
            time_since_last_tap <= config.double_tap_max_delay) {
          gesture.gesture = TouchGesture::kDoubleTap;
          gesture.phase = TouchPhase::kEnded;
          state.potential_double_tap = false;
        } else {
          gesture.gesture = TouchGesture::kTap;
          gesture.phase = TouchPhase::kEnded;
          state.last_tap_time = current_time;
          state.last_tap_position = gesture.position;
          state.potential_double_tap = true;
        }
      }
    }

    // Clear gesture if it was in progress
    if (gesture.gesture != TouchGesture::kTap &&
        gesture.gesture != TouchGesture::kDoubleTap &&
        gesture.gesture != TouchGesture::kLongPress) {
      // Start inertia for pan gestures
      if (gesture.gesture == TouchGesture::kPan && config.enable_inertia) {
        const float vel_mag = Distance(ImVec2(0, 0), state.inertia_velocity);
        if (vel_mag >= config.inertia_min_velocity) {
          state.inertia_active = true;
        } else {
          state.inertia_active = false;
          state.inertia_velocity = ImVec2(0, 0);
        }
      }

      if (gesture.gesture != TouchGesture::kNone) {
        gesture.phase = TouchPhase::kEnded;
      }
    } else if (gesture.gesture == TouchGesture::kLongPress) {
      gesture.phase = TouchPhase::kEnded;
    }

    state.potential_tap = false;
    state.long_press_detected = false;
    state.single_finger_drag_active = false;

    if (gesture.phase != TouchPhase::kEnded) {
      gesture.gesture = TouchGesture::kNone;
    }

    return;
  }

  // Clear potential double tap if too much time has passed
  if (state.potential_double_tap) {
    double time_since_last_tap = current_time - state.last_tap_time;
    if (time_since_last_tap > config.double_tap_max_delay) {
      state.potential_double_tap = false;
    }
  }

  // === Single Touch Processing ===
  if (state.active_touch_count == 1) {
    auto touches = GetFirstTwoTouches();
    TouchPoint* touch = touches[0];
    if (!touch)
      return;

    gesture.position = touch->position;
    gesture.start_position = touch->start_position;

    float movement = Distance(touch->position, touch->start_position);
    float step_movement = Distance(touch->position, touch->previous_position);
    double duration = current_time - touch->timestamp;

    // Once single-finger drag has started past drag_start_threshold, remain in
    // drag mode using the smaller drag_continue_threshold hysteresis.
    if (state.single_finger_drag_active) {
      state.potential_tap = false;
      if (step_movement >= config.drag_continue_threshold) {
        gesture.translation =
            ImVec2(touch->position.x - touch->start_position.x,
                   touch->position.y - touch->start_position.y);
      }
      return;
    }

    // Check for long press
    if (!state.long_press_detected && duration >= config.long_press_duration &&
        movement <= config.tap_max_movement) {
      state.long_press_detected = true;
      gesture.gesture = TouchGesture::kLongPress;
      gesture.phase = TouchPhase::kBegan;
      gesture.duration = duration;
      return;
    }

    // If already detected long press, keep it
    if (state.long_press_detected) {
      gesture.gesture = TouchGesture::kLongPress;
      gesture.phase = TouchPhase::kChanged;
      gesture.duration = duration;
      return;
    }

    // Engage drag once movement crosses the drag-start threshold
    if (movement > config.drag_start_threshold) {
      state.single_finger_drag_active = true;
      state.potential_tap = false;
      gesture.translation = ImVec2(touch->position.x - touch->start_position.x,
                                   touch->position.y - touch->start_position.y);
      return;
    }

    // Check for potential tap (small movement, short duration still possible)
    if (movement <= config.tap_max_movement &&
        duration <= config.tap_max_duration) {
      state.potential_tap = true;
      // Don't set gesture yet - wait for release
      return;
    }

    // Exceeded tap timing/movement without passing drag-start threshold yet
    state.potential_tap = false;
  }

  // === Two Touch Processing ===
  if (state.active_touch_count >= 2 && state.pan_zoom_enabled) {
    auto touches = GetFirstTwoTouches();
    TouchPoint* touch1 = touches[0];
    TouchPoint* touch2 = touches[1];
    if (!touch1 || !touch2)
      return;

    // Cancel any single-finger detection
    state.potential_tap = false;
    state.long_press_detected = false;
    state.single_finger_drag_active = false;

    // Calculate two-finger geometry
    ImVec2 center = Midpoint(touch1->position, touch2->position);
    float distance = Distance(touch1->position, touch2->position);
    float angle = Angle(touch1->position, touch2->position);

    const bool had_two_finger =
        (state.previous_gesture.gesture == TouchGesture::kPan ||
         state.previous_gesture.gesture == TouchGesture::kPinchZoom ||
         state.previous_gesture.gesture == TouchGesture::kRotate) &&
        state.previous_gesture.phase != TouchPhase::kEnded &&
        state.previous_gesture.phase != TouchPhase::kCancelled;

    // Initialize reference values on gesture start
    if (!had_two_finger && state.initial_pinch_distance <= 0.0f &&
        state.initial_pan_center.x == 0.0f &&
        state.initial_pan_center.y == 0.0f) {
      state.initial_pinch_distance = distance;
      state.initial_rotation_angle = angle;
      state.initial_pan_center = center;
      gesture.scale = 1.0f;
      gesture.rotation = 0.0f;
    } else if (state.previous_gesture.touch_count < 2) {
      state.initial_pinch_distance = distance;
      state.initial_rotation_angle = angle;
      state.initial_pan_center = center;
      gesture.scale = 1.0f;
      gesture.rotation = 0.0f;
    }

    // Calculate deltas
    float scale_ratio = (state.initial_pinch_distance > 0.0f)
                            ? distance / state.initial_pinch_distance
                            : 1.0f;

    float rotation_delta = angle - state.initial_rotation_angle;
    // Normalize rotation delta to [-PI, PI]
    while (rotation_delta > M_PI)
      rotation_delta -= 2.0f * static_cast<float>(M_PI);
    while (rotation_delta < -M_PI)
      rotation_delta += 2.0f * static_cast<float>(M_PI);

    ImVec2 pan_delta = ImVec2(center.x - state.initial_pan_center.x,
                              center.y - state.initial_pan_center.y);

    // Determine dominant gesture with distinct start vs. continue hysteresis
    float scale_change = std::abs(scale_ratio - 1.0f);
    float pan_distance = Distance(center, state.initial_pan_center);
    float rotation_change = std::abs(rotation_delta);

    const bool pan_was_active =
        state.previous_gesture.gesture == TouchGesture::kPan && had_two_finger;
    const bool pinch_was_active =
        state.previous_gesture.gesture == TouchGesture::kPinchZoom &&
        had_two_finger;
    const bool rotate_was_active =
        state.previous_gesture.gesture == TouchGesture::kRotate &&
        had_two_finger;

    const float active_pan_threshold =
        pan_was_active ? config.pan_continue_threshold : config.pan_threshold;

    bool is_pinch = scale_change > config.pinch_threshold / 100.0f;
    bool is_pan = pan_distance > active_pan_threshold;
    bool is_rotate =
        config.enable_rotation && rotation_change > config.rotation_threshold;

    // Prioritize: pinch > rotate > pan
    if (is_pinch) {
      const float prev_scale = gesture.scale;
      gesture.gesture = TouchGesture::kPinchZoom;
      gesture.phase =
          pinch_was_active ? TouchPhase::kChanged : TouchPhase::kBegan;
      gesture.scale = scale_ratio;
      gesture.scale_delta = scale_ratio - prev_scale;

      // Apply zoom
      float new_zoom = state.zoom_level * scale_ratio;
      new_zoom = std::clamp(new_zoom, config.min_zoom, config.max_zoom);

      // Calculate zoom delta to apply
      float zoom_delta = new_zoom / state.zoom_level;
      if (std::abs(zoom_delta - 1.0f) > 0.001f) {
        state.zoom_level = new_zoom;
        state.zoom_center = center;

        // Reset reference for continuous zooming
        state.initial_pinch_distance = distance;
      }
    } else if (is_rotate) {
      gesture.gesture = TouchGesture::kRotate;
      gesture.phase =
          rotate_was_active ? TouchPhase::kChanged : TouchPhase::kBegan;
      gesture.rotation_delta = rotation_delta;
      gesture.rotation += rotation_delta;
      state.rotation = gesture.rotation;
      state.initial_rotation_angle = angle;
    } else if (is_pan) {
      gesture.gesture = TouchGesture::kPan;
      gesture.phase =
          pan_was_active ? TouchPhase::kChanged : TouchPhase::kBegan;
      gesture.translation = pan_delta;

      // Apply pan offset
      state.pan_offset.x += pan_delta.x;
      state.pan_offset.y += pan_delta.y;

      // Track dt-normalized velocity (pixels per 60Hz reference frame)
      const float safe_dt = std::max(dt, 1e-4f);
      const float inv_frames = 1.0f / (safe_dt * kReferenceFps);
      state.inertia_velocity.x = pan_delta.x * inv_frames;
      state.inertia_velocity.y = pan_delta.y * inv_frames;
      gesture.velocity = state.inertia_velocity;

      // Reset reference for continuous panning
      state.initial_pan_center = center;
    } else if (pan_was_active) {
      // Remain in pan state during brief sub-threshold pauses without carrying
      // stale fling velocity into release.
      gesture.gesture = TouchGesture::kPan;
      gesture.phase = TouchPhase::kChanged;
      gesture.translation = ImVec2(0, 0);
      gesture.velocity = ImVec2(0, 0);
      state.inertia_velocity = ImVec2(0, 0);
    }

    gesture.position = center;
    gesture.start_position = state.initial_pan_center;
  }
}

void TouchInput::ProcessInertia(float dt) {
  auto& state = g_touch_state;
  auto& config = state.config;

  if (!config.enable_inertia || !state.inertia_active || dt <= 0.0f) {
    return;
  }

  float velocity_magnitude = Distance(ImVec2(0, 0), state.inertia_velocity);
  if (velocity_magnitude < config.inertia_min_velocity) {
    state.inertia_active = false;
    state.inertia_velocity = ImVec2(0, 0);
    return;
  }

  // Exact dt-normalized exponential decay matching 60Hz feel at any frame rate.
  const float frames = dt * kReferenceFps;
  const float decel = std::clamp(config.inertia_deceleration, 1e-4f, 0.9999f);
  const float decay = std::pow(decel, frames);
  const float displacement_scale = (decay - 1.0f) / std::log(decel);

  state.pan_offset.x += state.inertia_velocity.x * displacement_scale;
  state.pan_offset.y += state.inertia_velocity.y * displacement_scale;

  state.inertia_velocity.x *= decay;
  state.inertia_velocity.y *= decay;

  if (Distance(ImVec2(0, 0), state.inertia_velocity) <
      config.inertia_min_velocity) {
    state.inertia_active = false;
    state.inertia_velocity = ImVec2(0, 0);
  }
}

void TouchInput::TranslateToImGuiEvents() {
  auto& state = g_touch_state;

  if (ImGui::GetCurrentContext() == nullptr) {
    return;
  }

  if (!state.touch_mode && state.active_touch_count == 0) {
    return;
  }

  ImGuiIO& io = ImGui::GetIO();

  // Always indicate touch source when in touch mode
  if (state.active_touch_count > 0) {
    io.AddMouseSourceEvent(ImGuiMouseSource_TouchScreen);
    state.touch_mode = true;
  }

  if (state.current_gesture.phase == TouchPhase::kCancelled) {
    // Release mouse button on cancellation without firing click/long-press.
    io.AddMouseButtonEvent(0, false);
    return;
  }

  // Handle single touch as mouse
  if (state.active_touch_count == 1) {
    auto touches = GetFirstTwoTouches();
    TouchPoint* touch = touches[0];
    if (touch) {
      io.AddMousePosEvent(touch->position.x, touch->position.y);
      io.AddMouseButtonEvent(0, true);  // Left button down
    }
  } else if (state.active_touch_count == 0 &&
             state.previous_gesture.touch_count > 0) {
    // Touch ended - release mouse button
    io.AddMouseButtonEvent(0, false);

    // Handle tap as click
    if (state.current_gesture.gesture == TouchGesture::kTap ||
        state.current_gesture.gesture == TouchGesture::kDoubleTap) {
      // Position should already be set from the touch
    }

    // Handle long press as right click
    if (state.previous_gesture.gesture == TouchGesture::kLongPress) {
      io.AddMouseButtonEvent(1, true);   // Right click down
      io.AddMouseButtonEvent(1, false);  // Right click up
    }
  }

  // For two-finger gestures, don't send mouse events
  // The pan/zoom is handled separately via GetPanOffset()/GetZoomLevel()
}

double TouchInput::GetCurrentTime() {
  return GetTime();
}

// === Touch & Gesture Injection Implementation ===

void TouchInput::OnTouchEvent(int type, int id, float x, float y,
                              float pressure, double timestamp) {
  auto& state = g_touch_state;

  switch (type) {
    case 0: {  // Touch start
      TouchPoint* touch = FindTouchById(id);
      if (!touch) {
        touch = FindInactiveSlot();
      }
      if (touch) {
        const double effective_timestamp =
            (timestamp > 0.0) ? timestamp : GetTime();
        if (state.active_touch_count == 0) {
          state.touch_start_time = effective_timestamp;
          state.inertia_active = false;
          state.inertia_velocity = ImVec2(0, 0);
          state.pending_cancel = false;
        }
        touch->id = id;
        touch->position = ImVec2(x, y);
        touch->start_position = ImVec2(x, y);
        touch->previous_position = ImVec2(x, y);
        touch->pressure = pressure;
        touch->timestamp = effective_timestamp;
        touch->active = true;
      }
      break;
    }
    case 1: {  // Touch move
      TouchPoint* touch = FindTouchById(id);
      if (touch) {
        touch->previous_position = touch->position;
        touch->position = ImVec2(x, y);
        touch->pressure = pressure;
      }
      break;
    }
    case 2: {  // Touch end
      TouchPoint* touch = FindTouchById(id);
      if (touch) {
        touch->active = false;
      }
      break;
    }
    case 3: {  // Touch cancel
      CancelActiveGestures();
      state.touch_mode = true;
      return;
    }
    default:
      break;
  }

  CountActiveTouches();
  state.touch_mode = true;
}

void TouchInput::OnGestureEvent(int type, int phase, float x, float y,
                                float scale, float rotation) {
  auto& state = g_touch_state;
  const auto gesture_type = static_cast<TouchGesture>(type);
  const auto gesture_phase = static_cast<TouchPhase>(phase);

  if (gesture_phase == TouchPhase::kCancelled) {
    state.current_gesture.gesture = gesture_type;
    CancelActiveGestures();
    return;
  }

  auto& gesture = state.current_gesture;
  gesture.gesture = gesture_type;
  gesture.phase = gesture_phase;
  gesture.position = ImVec2(x, y);
  gesture.scale = scale;
  gesture.rotation = rotation;

  // Apply gesture effects
  if (gesture.gesture == TouchGesture::kPinchZoom) {
    auto& config = state.config;
    float new_zoom = state.zoom_level * scale;
    state.zoom_level = std::clamp(new_zoom, config.min_zoom, config.max_zoom);
    state.zoom_center = ImVec2(x, y);
  } else if (gesture.gesture == TouchGesture::kRotate) {
    state.rotation = rotation;
  }
}

// === Platform-Specific Implementation ===

#ifdef __EMSCRIPTEN__

// clang-format off
EM_JS(void, yaze_setup_touch_handlers, (), {
  // Check if touch gestures script is loaded
  if (typeof window.YazeTouchGestures !== 'undefined') {
    window.YazeTouchGestures.initialize();
    console.log('Touch gesture handlers initialized via YazeTouchGestures');
  } else {
    console.log('YazeTouchGestures not loaded - using basic touch handling');

    // Basic fallback touch handling
    const canvas = document.getElementById('canvas');
    if (!canvas) {
      console.error('Canvas element not found for touch handling');
      return;
    }

    // Prevent default touch behaviors
    canvas.style.touchAction = 'none';

    function handleTouch(event, type) {
      event.preventDefault();

      const rect = canvas.getBoundingClientRect();
      const scaleX = canvas.width / rect.width;
      const scaleY = canvas.height / rect.height;

      for (let i = 0; i < event.changedTouches.length; i++) {
        const touch = event.changedTouches[i];
        const x = (touch.clientX - rect.left) * scaleX;
        const y = (touch.clientY - rect.top) * scaleY;
        const pressure = touch.force || 1.0;
        const timestamp = event.timeStamp / 1000.0;

        // Call C++ function
        if (typeof Module._OnTouchEvent === 'function') {
          Module._OnTouchEvent(type, touch.identifier, x, y, pressure, timestamp);
        } else if (typeof Module.ccall === 'function') {
          Module.ccall('OnTouchEvent', null,
            ['number', 'number', 'number', 'number', 'number', 'number'],
            [type, touch.identifier, x, y, pressure, timestamp]);
        }
      }
    }

    canvas.addEventListener('touchstart', (e) => handleTouch(e, 0), { passive: false });
    canvas.addEventListener('touchmove', (e) => handleTouch(e, 1), { passive: false });
    canvas.addEventListener('touchend', (e) => handleTouch(e, 2), { passive: false });
    canvas.addEventListener('touchcancel', (e) => handleTouch(e, 3), { passive: false });
  }
});

EM_JS(void, yaze_cleanup_touch_handlers, (), {
  if (typeof window.YazeTouchGestures !== 'undefined') {
    window.YazeTouchGestures.shutdown();
  }
});
// clang-format on

void TouchInput::InitializePlatform() {
  yaze_setup_touch_handlers();
}

void TouchInput::ShutdownPlatform() {
  yaze_cleanup_touch_handlers();
}

// Exported functions for JavaScript callbacks
extern "C" {

EMSCRIPTEN_KEEPALIVE
void OnTouchEvent(int type, int id, float x, float y, float pressure,
                  double timestamp) {
  TouchInput::OnTouchEvent(type, id, x, y, pressure, timestamp);
}

EMSCRIPTEN_KEEPALIVE
void OnGestureEvent(int type, int phase, float x, float y, float scale,
                    float rotation) {
  TouchInput::OnGestureEvent(type, phase, x, y, scale, rotation);
}

}  // extern "C"

#else  // Non-Emscripten (desktop) builds

void TouchInput::InitializePlatform() {
  // On desktop, touch events come through SDL which is already handled
  // by the ImGui SDL backend. We may need to register for SDL_FINGERDOWN etc.
  // events if we want more control.
  LOG_INFO("TouchInput", "Touch input: Desktop mode (SDL touch passthrough)");
}

void TouchInput::ShutdownPlatform() {
  // Nothing to clean up on desktop
}

#endif  // __EMSCRIPTEN__

}  // namespace gui
}  // namespace yaze
