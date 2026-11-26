#ifndef YAZE_APP_EDITOR_ORACLE_PANELS_ORACLE_VALIDATION_PANEL_H_
#define YAZE_APP_EDITOR_ORACLE_PANELS_ORACLE_VALIDATION_PANEL_H_

#include <future>
#include <optional>
#include <string>

#include "app/editor/oracle/panels/oracle_validation_view_model.h"
#include "app/editor/system/editor_panel.h"

namespace yaze {
class Rom;
}

namespace yaze::editor {

class OracleValidationPanel : public WindowContent {
 public:
  WindowPresentationPolicy GetPresentationPolicy() const override {
    return WindowPresentationPolicy::Diagnostic().WithHost(
        "Tools > Hack Workflows > Validation");
  }
  ~OracleValidationPanel() override;

  std::string GetId() const override;
  std::string GetDisplayName() const override;
  std::string GetIcon() const override;
  std::string GetEditorCategory() const override;
  std::string GetWorkflowGroup() const override;
  std::string GetWorkflowLabel() const override;
  std::string GetWorkflowDescription() const override;
  bool IsEnabled() const override;
  std::string GetDisabledTooltip() const override;
  WindowLifecycle GetWindowLifecycle() const override;
  float GetPreferredWidth() const override;

  void Draw(bool* p_open) override;
  bool show_hover_details() const { return show_hover_details_; }

 private:
  static std::string DefaultRomPath();
  void PollPendingResult();
  Rom* GetRom() const;
  void LaunchRun(oracle_validation::RunMode mode);

  void DrawHeaderBar();
  void DrawWorkflowMenuPopup();
  void DrawOptions();
  void DrawActionButtons();
  void DrawResults();
  void DrawSmokeCards(const oracle_validation::SmokeResult& smoke);
  void DrawPreflightCards(const oracle_validation::PreflightResult& preflight);
  void DrawDoctorResult(const oracle_validation::DoctorResult& doctor);
  void JumpToFinding(const oracle_validation::DoctorFinding& finding);
  void DrawZ3dkArtifactSummary();
  void DrawRawOutput(const oracle_validation::OracleRunResult& result);

  struct Z3dkArtifactCache {
    double last_poll_time = -10.0;
    std::string project_key;
    bool has_lint = false;
    int lint_errors = 0;
    int lint_warnings = 0;
    std::string first_lint_ref;
    bool has_annotations = false;
    int annotations_count = 0;
    bool has_hooks = false;
    int hooks_count = 0;
  };

  std::string rom_path_ = DefaultRomPath();
  int min_d6_track_rooms_ = 4;
  bool write_report_ = false;
  std::string report_path_;
  std::string required_collision_rooms_ = "0x25,0x27";
  std::string doctor_profile_ = "fast";
  std::string doctor_mode_ = "auto";
  std::string baseline_path_;
  int finding_filter_ = 0;
  int finding_severity_filter_ = 0;
  std::string finding_search_;
  bool show_hover_details_ = false;
  Z3dkArtifactCache z3dk_cache_;

  bool running_ = false;
  std::future<oracle_validation::OracleRunResult> pending_;
  std::optional<oracle_validation::OracleRunResult> last_result_;
  std::string status_message_;
};

}  // namespace yaze::editor

#endif  // YAZE_APP_EDITOR_ORACLE_PANELS_ORACLE_VALIDATION_PANEL_H_
