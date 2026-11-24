#include "app/editor/music/sample_editor_view.h"
#include "util/i18n/tr.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <optional>

#include "absl/strings/str_format.h"
#include "app/gui/core/icons.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/theme_manager.h"
#include "app/gui/plots/implot_support.h"
#include "app/gui/widgets/centered_icon_button.h"
#include "imgui/imgui.h"
#include "implot.h"
#include "zelda3/music/spc_parser.h"

namespace yaze {
namespace editor {
namespace music {

using namespace yaze::zelda3::music;

static void HelpMarker(const char* desc, bool show_details) {
  ImGui::TextDisabled("(?)");
  if ((show_details || ImGui::GetIO().KeyAlt) && ImGui::IsItemHovered()) {
    ImGui::BeginTooltip();
    {
      gui::TextWrapScope wrap_scope(ImGui::GetFontSize() * 35.0f);
      ImGui::TextUnformatted(desc);
    }
    ImGui::EndTooltip();
  }
}

void SampleEditorView::Draw(MusicBank& bank) {
  // Layout: List (20%), Properties (25%), Waveform (Rest)
  float total_w = ImGui::GetContentRegionAvail().x;
  float list_w = std::max(150.0f, total_w * 0.2f);
  float props_w = std::max(220.0f, total_w * 0.25f);

  ImGui::BeginChild("SampleList", ImVec2(list_w, 0), ImGuiChildFlags_Borders);
  DrawSampleList(bank);
  ImGui::EndChild();

  ImGui::SameLine();

  ImGui::BeginChild("SampleProps", ImVec2(props_w, 0), ImGuiChildFlags_Borders);
  if (selected_sample_index_ >= 0 &&
      selected_sample_index_ < static_cast<int>(bank.GetSampleCount())) {
    DrawProperties(*bank.GetSample(selected_sample_index_));
  } else {
    ImGui::TextDisabled(tr("Select a sample"));
  }
  ImGui::EndChild();

  ImGui::SameLine();

  ImGui::BeginChild("SampleWaveform", ImVec2(0, 0), ImGuiChildFlags_Borders);
  if (selected_sample_index_ >= 0 &&
      selected_sample_index_ < static_cast<int>(bank.GetSampleCount())) {
    DrawWaveform(*bank.GetSample(selected_sample_index_));
  }
  ImGui::EndChild();
}

void SampleEditorView::DrawSampleList(MusicBank& bank) {
  if (ImGui::Button(tr("Import WAV/BRR"))) {
    // TODO: Implement file dialog for BRR import
    // For now, we simulate an import with a dummy sine wave
    auto result = bank.ImportSampleFromWav("dummy.wav", "New Sample");
    if (result.ok()) {
      selected_sample_index_ = result.value();
      if (on_edit_)
        on_edit_();
    }
  }

  ImGui::Separator();

  for (size_t i = 0; i < bank.GetSampleCount(); ++i) {
    const auto* sample = bank.GetSample(i);
    std::string label = absl::StrFormat("%02X: %s", i, sample->name.c_str());
    if (ImGui::Selectable(label.c_str(),
                          selected_sample_index_ == static_cast<int>(i))) {
      selected_sample_index_ = static_cast<int>(i);
    }
  }
}

void SampleEditorView::DrawProperties(MusicSample& sample) {
  bool changed = false;
  const bool show_hints = show_hover_details_ || ImGui::GetIO().KeyAlt;

  ImGui::Text(tr("Sample Properties"));
  ImGui::SameLine();
  {
    std::optional<gui::StyleColorGuard> hint_guard;
    if (show_hover_details_) {
      hint_guard.emplace(ImGuiCol_Button, gui::GetPrimaryVec4());
    }
    if (gui::CenteredIconButton(ICON_MD_INFO_OUTLINE "##SampleHoverHints",
                                ImGui::GetFrameHeight())) {
      show_hover_details_ = !show_hover_details_;
    }
  }
  if (ImGui::IsItemHovered()) {
    ImGui::SetTooltip(tr("Toggle hover help details (hold Alt to peek)"));
  }
  ImGui::Separator();

  // Name
  char name_buf[64] = {};
  std::strncpy(name_buf, sample.name.c_str(), sizeof(name_buf) - 1);
  name_buf[sizeof(name_buf) - 1] = '\0';
  if (ImGui::InputText(tr("Name"), name_buf, sizeof(name_buf))) {
    sample.name = name_buf;
    changed = true;
  }

  ImGui::Spacing();

  // Size Info
  ImGui::Text(tr("BRR Size: %zu bytes"), sample.brr_data.size());
  int blocks = static_cast<int>(sample.brr_data.size() / 9);
  ImGui::Text(tr("Blocks: %d"), blocks);
  ImGui::Text(tr("Duration: %.3f s"), (blocks * 16) / 32040.0f);

  ImGui::Spacing();
  ImGui::Separator();
  ImGui::Text(tr("Loop Settings"));
  ImGui::SameLine();
  HelpMarker(
      "SNES samples can loop. The loop point is defined in BRR blocks (groups "
      "of 16 samples).",
      show_hover_details_);

  // Loop Flag
  bool loops = sample.loops;
  if (ImGui::Checkbox(tr("Loop Enabled"), &loops)) {
    sample.loops = loops;
    changed = true;
  }

  // Loop Point
  // Stored as byte offset in brr_data (must be multiple of 9)
  int max_block = std::max(0, blocks - 1);
  int loop_block =
      std::clamp(static_cast<int>(sample.loop_point / 9), 0, max_block);

  {
    gui::DisabledScope disabled_loop(!loops);
    if (ImGui::SliderInt(tr("Loop Start (Block)"), &loop_block, 0, max_block) &&
        loops) {
      sample.loop_point = loop_block * 9;
      changed = true;
    }
  }
  if (loops) {
    ImGui::TextDisabled(tr("Offset: $%04X bytes"), sample.loop_point);
    ImGui::TextDisabled(tr("Sample: %d"), loop_block * 16);
  }

  ImGui::Spacing();
  ImGui::Separator();

  {
    gui::DisabledScope disabled_preview(!on_preview_);
    if (ImGui::Button(ICON_MD_PLAY_ARROW " Preview Sample") && on_preview_) {
      on_preview_(selected_sample_index_);
    }
  }
  if (on_preview_) {
    if (show_hints && ImGui::IsItemHovered()) {
      ImGui::SetTooltip(
          tr("Play this sample at default pitch (requires ROM loaded)"));
    }
  } else if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
    ImGui::SetTooltip(tr("Preview not available - load a ROM first"));
  }

  if (changed && on_edit_) {
    on_edit_();
  }
}

void SampleEditorView::DrawWaveform(const MusicSample& sample) {
  // Ensure ImPlot context exists before plotting
  yaze::gui::plotting::EnsureImPlotContext();

  std::vector<int16_t> decoded_pcm;
  const std::vector<int16_t>* pcm = &sample.pcm_data;
  if (pcm->empty() && !sample.brr_data.empty()) {
    decoded_pcm = BrrCodec::Decode(sample.brr_data);
    pcm = &decoded_pcm;
  }

  if (pcm->empty()) {
    ImGui::TextDisabled(tr("Empty sample (No PCM/BRR data)"));
    ImGui::TextWrapped(tr("Import a WAV file or BRR sample to view waveform."));
    return;
  }

  plot_x_.clear();
  plot_y_.clear();

  // Downsample for performance if needed
  int step = 1;
  if (pcm->size() > 4000)
    step = static_cast<int>(pcm->size()) / 4000;
  if (step < 1)
    step = 1;

  for (size_t i = 0; i < pcm->size(); i += step) {
    plot_x_.push_back(static_cast<float>(i));
    plot_y_.push_back(static_cast<float>((*pcm)[i]) / 32768.0f);
  }

  if (ImPlot::BeginPlot("Waveform", ImVec2(-1, -1))) {
    ImPlot::SetupAxes("Sample", "Amplitude");
    ImPlot::SetupAxesLimits(0, pcm->size(), -1.1, 1.1);

    ImPlot::PlotLine("PCM", plot_x_.data(), plot_y_.data(),
                     static_cast<int>(plot_x_.size()));

    // Draw Loop Point
    if (sample.loops) {
      const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
      double loop_sample = (sample.loop_point / 9.0) * 16.0;
      ImPlot::TagX(loop_sample, gui::ConvertColorToImVec4(theme.success),
                   "Loop Start");
      ImPlotSpec loop_spec;
      loop_spec.LineColor =
          gui::ConvertColorToImVec4(theme.success.WithAlpha(0.5f));
      double loop_x[] = {loop_sample, loop_sample};
      double loop_y[] = {-1.0, 1.0};
      ImPlot::PlotLine("Loop", loop_x, loop_y, 2, loop_spec);
    }

    ImPlot::EndPlot();
  }
}

}  // namespace music
}  // namespace editor
}  // namespace yaze