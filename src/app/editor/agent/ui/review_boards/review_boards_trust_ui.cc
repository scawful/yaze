#include "app/editor/agent/ui/review_boards/review_boards_view.h"

#include <string>

#include "absl/status/status.h"
#include "absl/strings/str_format.h"
#include "app/editor/agent/review_board.h"
#include "app/gui/core/icons.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/ui_helpers.h"
#include "imgui/imgui.h"
#include "util/i18n/translator.h"

namespace yaze::editor {
namespace {

constexpr const char* kDismissShowcaseConfirmPopupId =
    "Dismiss review card##confirm";

}  // namespace

void ReviewBoardsView::DrawTrustCueRow(const TrustCalibrationCue& cue) {
  const char* icon = ICON_MD_HELP_OUTLINE;
  ImVec4 color = gui::GetDisabledColor();
  switch (cue.state) {
    case TrustVerificationState::kVerified:
      icon = ICON_MD_VERIFIED;
      color = gui::GetSuccessColor();
      break;
    case TrustVerificationState::kWarning:
      icon = ICON_MD_WARNING;
      color = gui::GetWarningColor();
      break;
    case TrustVerificationState::kUnverified:
      icon = ICON_MD_HELP_OUTLINE;
      color = gui::GetDisabledColor();
      break;
  }
  {
    gui::StyleColorGuard badge_guard(ImGuiCol_Text, color);
    ImGui::Text("%s [%s]", icon, cue.badge_label.c_str());
  }
  if (!cue.provenance_summary.empty()) {
    ImGui::SameLine();
    ImGui::TextDisabled("%s", cue.provenance_summary.c_str());
  }
  if (!cue.diff_summary.empty()) {
    ImGui::TextDisabled("%s %s", ICON_MD_COMPARE_ARROWS,
                        cue.diff_summary.c_str());
  }
}

void ReviewBoardsView::RequestDismissShowcaseCard(const std::string& card_id,
                                                  const std::string& title) {
  pending_dismiss_card_id_ = card_id;
  pending_dismiss_card_title_ = title.empty() ? card_id : title;
  open_dismiss_confirm_popup_ = true;
}

void ReviewBoardsView::CancelPendingShowcaseDismiss() {
  pending_dismiss_card_id_.clear();
  pending_dismiss_card_title_.clear();
  open_dismiss_confirm_popup_ = false;
}

void ReviewBoardsView::DrawShowcaseDismissConfirm() {
  if (open_dismiss_confirm_popup_) {
    open_dismiss_confirm_popup_ = false;
    ImGui::OpenPopup(kDismissShowcaseConfirmPopupId);
  }
  if (pending_dismiss_card_id_.empty()) {
    return;
  }
  const std::string message = absl::StrFormat(
      "Dismiss review card \"%s\"? This deletes its JSON card from the "
      "workspace reviews folder.",
      pending_dismiss_card_title_);
  const bool was_open = ImGui::IsPopupOpen(kDismissShowcaseConfirmPopupId);
  if (gui::ConfirmationDialog(kDismissShowcaseConfirmPopupId,
                              i18n::tr("Dismiss review card?"), message.c_str(),
                              i18n::tr("Dismiss"), i18n::tr("Cancel"))) {
    const std::string id = pending_dismiss_card_id_;
    CancelPendingShowcaseDismiss();
    DismissShowcaseCard(id);
  } else if (was_open && !ImGui::IsPopupOpen(kDismissShowcaseConfirmPopupId)) {
    CancelPendingShowcaseDismiss();
  }
}

void ReviewBoardsView::DismissShowcaseCard(const std::string& card_id) {
  ReleaseShowcaseCardTextures(card_id);
  expanded_showcase_cards_.erase(card_id);
  const absl::Status status = DismissAgentReviewCard(reviews_dir_, card_id);
  if (!status.ok()) {
    showcase_status_ = std::string(status.message());
    showcase_status_is_error_ = true;
    NotifyToast(showcase_status_, /*is_error=*/true);
    return;
  }
  showcase_status_ = absl::StrFormat("Dismissed card '%s'", card_id);
  showcase_status_is_error_ = false;
  RescanShowcase(/*reset_watcher=*/false);
}

void ReviewBoardsView::TriggerActionChip(const AgentReviewActionChip& chip) {
  if (!action_handler_) {
    showcase_status_ = "Editor action handler is not connected";
    showcase_status_is_error_ = true;
    NotifyToast(showcase_status_, /*is_error=*/true);
    return;
  }
  const absl::Status status = action_handler_(chip);
  if (status.ok()) {
    showcase_status_ = absl::StrFormat("Ran %s (%s)", chip.label, chip.command);
    showcase_status_is_error_ = false;
  } else {
    showcase_status_ = std::string(status.message());
    showcase_status_is_error_ = true;
    NotifyToast(showcase_status_, /*is_error=*/true);
  }
}

}  // namespace yaze::editor
