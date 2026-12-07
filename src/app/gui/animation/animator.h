#ifndef YAZE_APP_GUI_ANIMATION_ANIMATOR_H_
#define YAZE_APP_GUI_ANIMATION_ANIMATOR_H_

#include <string>
#include <unordered_map>
#include <unordered_set>

#include "imgui/imgui.h"

namespace yaze {
namespace gui {

// Transition types for panel animations
enum class TransitionType {
  kNone,
  kFade,        // Simple alpha fade
  kSlideLeft,   // Slide in from left
  kSlideRight,  // Slide in from right
  kSlideUp,     // Slide in from bottom
  kSlideDown,   // Slide in from top
  kScale,       // Scale from center
  kExpand       // Expand from point
};

// Shared editor/workspace motion profile.
enum class MotionProfile {
  kSnappy = 0,
  kStandard = 1,
  kRelaxed = 2,
};

// Configurable damped harmonic spring parameters.
struct SpringConfig {
  float stiffness = 300.0f;       // Spring constant k (> 0)
  float damping_ratio = 1.0f;     // 1.0 = critically damped, <1 underdamped
  float mass = 1.0f;              // Effective mass (> 0)
  float rest_threshold = 0.001f;  // Settling tolerance for value & velocity
};

class Animator {
 public:
  // Upper bound on per-frame delta time to prevent instability across hitches.
  static constexpr float kMaxDeltaTime = 0.05f;

  // Static easing functions
  static float Lerp(float a, float b, float t);
  static float EaseOutCubic(float t);
  static float EaseInOutCubic(float t);
  static float EaseOutElastic(float t);
  static float EaseOutBack(float t);
  static ImVec4 LerpColor(ImVec4 a, ImVec4 b, float t);

  // Basic animations
  float Animate(const std::string& panel_id, const std::string& anim_id,
                float target, float speed = 5.0f);
  ImVec4 AnimateColor(const std::string& panel_id, const std::string& anim_id,
                      ImVec4 target, float speed = 5.0f);

  // Critically-damped / configurable spring animation with per-channel velocity
  // continuity across mid-flight target changes.
  float AnimateSpring(const std::string& panel_id, const std::string& anim_id,
                      float target,
                      const SpringConfig& config = SpringConfig{});

  // Current per-channel velocity (units per second), or 0 if unset/at rest.
  float GetVelocity(const std::string& panel_id,
                    const std::string& anim_id) const;

  // Panel transition animations
  struct PanelTransition {
    float alpha = 1.0f;
    float offset_x = 0.0f;
    float offset_y = 0.0f;
    float scale = 1.0f;
    bool is_complete = true;
  };

  // Start or smoothly retarget an opening panel transition toward progress=1.
  void BeginPanelTransition(const std::string& panel_id, TransitionType type);

  // Interrupt/retarget a panel transition toward target_progress in [0, 1]
  // without snapping current progress or discarding velocity.
  void RetargetPanelTransition(const std::string& panel_id, TransitionType type,
                               float target_progress);

  // Update and get current transition state (call each frame)
  PanelTransition UpdatePanelTransition(const std::string& panel_id,
                                        float speed = 8.0f);

  // Check if panel is currently transitioning
  bool IsPanelTransitioning(const std::string& panel_id) const;

  // Apply transition to ImGui window (call before/after Begin)
  void ApplyPanelTransitionPre(const std::string& panel_id);
  void ApplyPanelTransitionPost(const std::string& panel_id);

  void ClearAnimationsForPanel(const std::string& panel_id);
  void ClearWorkspaceTransitionState();
  void ClearAllAnimations();

  bool IsEnabled() const;

  void SetMotionPreferences(bool reduced_motion, MotionProfile profile);
  bool reduced_motion() const { return reduced_motion_; }
  MotionProfile motion_profile() const { return motion_profile_; }

  static MotionProfile ClampMotionProfile(int raw_profile);

 private:
  struct AnimationState {
    float value = 0.0f;
    float velocity = 0.0f;
    ImVec4 color = ImVec4(0.0f, 0.0f, 0.0f, 0.0f);
    bool has_value = false;
    bool has_color = false;
  };

  struct PanelTransitionState {
    TransitionType type = TransitionType::kNone;
    float progress = 1.0f;         // 0 = hidden/start, 1 = visible/complete
    float target_progress = 1.0f;  // 1 = opening, 0 = closing
    float velocity = 0.0f;         // Spring velocity of progress
    bool active = false;
    float initial_offset_x = 0.0f;
    float initial_offset_y = 0.0f;
  };

  using AnimationMap = std::unordered_map<std::string, AnimationState>;

  AnimationState& GetState(const std::string& panel_id,
                           const std::string& anim_id);
  float GetClampedDeltaTime() const;
  float ComputeStep(float speed) const;
  float GetProfileSpeedMultiplier() const;
  static void SetTransitionOffsets(PanelTransitionState& state,
                                   TransitionType type);
  static PanelTransition BuildPanelTransition(const PanelTransitionState& state,
                                              bool is_complete);
  static void StepSpring(float& value, float& velocity, float target,
                         float omega, float damping_ratio, float dt,
                         float rest_threshold);

  std::unordered_map<std::string, AnimationMap> panels_;
  std::unordered_map<std::string, PanelTransitionState> panel_transitions_;
  std::unordered_set<std::string> pushed_transition_alpha_;

  bool reduced_motion_ = false;
  MotionProfile motion_profile_ = MotionProfile::kStandard;
};

Animator& GetAnimator();

}  // namespace gui
}  // namespace yaze

#endif  // YAZE_APP_GUI_ANIMATION_ANIMATOR_H_
