#include "app/editor/menu/published_beta_panel.h"

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <future>
#include <optional>
#include <vector>

#include "app/editor/editor_manager.h"
#include "app/editor/shell/coordinator/ui_coordinator.h"
#include "app/editor/system/session/project_build_workflow.h"
#include "app/gui/automation/widget_auto_register.h"
#include "cli/service/ai/subprocess_runner.h"
#include "core/source_artifact_publisher.h"
#include "imgui/imgui.h"
#include "nlohmann/json.hpp"
#include "util/build_identity.h"

namespace yaze::editor {
namespace fs = std::filesystem;
namespace {
using Clock = std::chrono::steady_clock;
using Json = nlohmann::json;

struct Release {
  std::string label;
  std::string path;
  std::string hash;
};

std::string Env(const char* key) {
  const char* value = std::getenv(key);
  return value ? value : "";
}

Json ReadJson(const fs::path& path) {
  std::ifstream stream(path);
  return stream ? Json::parse(stream, nullptr, false) : Json(nullptr);
}

std::optional<Release> ReadRelease(const Json& data) {
  if (!data.is_object())
    return std::nullopt;
  for (auto key : {"label", "rom_path", "rom_hash"}) {
    if (!data.contains(key) || !data[key].is_string())
      return std::nullopt;
  }
  Release r{data["label"], data["rom_path"], data["rom_hash"]};
  if (r.label.empty() || !fs::path(r.path).is_absolute() ||
      r.hash.size() != 64 ||
      r.hash.find_first_not_of("0123456789abcdef") != std::string::npos)
    return std::nullopt;
  return r;
}

std::string HashBytes(const std::vector<uint8_t>& bytes) {
  if (bytes.empty())
    return {};
  return core::ComputeSourceArtifactSha256(std::string_view(
      reinterpret_cast<const char*>(bytes.data()), bytes.size()));
}

struct FileDigest {
  fs::path path;
  fs::file_time_type time{};
  uintmax_t size = 0;
  std::string hash;

  void Read(const fs::path& next, bool force) {
    std::error_code ec;
    const auto modified = fs::last_write_time(next, ec);
    if (!ec && fs::is_regular_file(next, ec)) {
      const auto length = fs::file_size(next, ec);
      if (!ec) {
        if (force || next != path || modified != time || length != size ||
            hash.empty()) {
          auto result = core::ComputeSourceArtifactFileSha256(next);
          hash = result.ok() ? *result : "";
          time = modified;
          size = length;
        }
        path = next;
        return;
      }
    }
    path = next;
    hash.clear();
  }
};

void Field(const char* name, const std::string& value) {
  ImGui::TextDisabled("%s", name);
  ImGui::TextWrapped("%s", value.empty() ? "Unavailable" : value.c_str());
}

absl::Status RefreshSelection(const std::string& launcher) {
  if (!fs::path(launcher).is_absolute())
    return absl::FailedPreconditionError(
        "Reopen with the Development launcher to refresh the publisher "
        "selection.");
  cli::SubprocessOptions request;
  request.executable = launcher;
  request.args = {"--refresh-beta-context"};
  request.timeout = std::chrono::seconds(30);
  auto result = cli::RunSubprocess(request);
  if (!result.ok())
    return result.status();
  if (result->exit_code)
    return absl::UnavailableError(
        "Publisher refresh failed. Check the private beta publication in "
        "Barista, then refresh.");
  return absl::OkStatus();
}
}  // namespace

struct PublishedBetaPanel::State {
  std::string context, manifest, error, refresh_error, message, summary;
  std::optional<Release> published, candidate;
  FileDigest publication, output, editable, candidate_file;
  std::string output_error, missing_input, source, assembly, sheet_spec,
      sheet_pin;
  std::string game;
  std::vector<uint8_t> previous_game;
  size_t session = 0;
  bool draft = false, open = false, refresh_again = false, building = false;
  Clock::time_point next_check{};
  std::future<absl::Status> refresh;
  fs::file_time_type failed_stamp{};

  void ReadPublication(bool force) {
    published.reset();
    candidate.reset();
    manifest.clear();
    error.clear();
    const auto descriptor = ReadJson(context);
    published = ReadRelease(descriptor);
    if (!published || !descriptor.contains("manifest") ||
        !descriptor["manifest"].is_string()) {
      error =
          "Publication unavailable. Refresh the publisher selection in "
          "Barista.";
      return;
    }
    candidate = ReadRelease(descriptor.value("candidate", Json(nullptr)));
    manifest = descriptor["manifest"];
    auto evidence = ReadJson(manifest);
    if (!fs::path(manifest).is_absolute() || !evidence.is_object() ||
        !evidence.contains("target_rom") ||
        !evidence["target_rom"].is_object() ||
        !evidence["target_rom"].contains("sha256") ||
        evidence["target_rom"]["sha256"] != published->hash) {
      error =
          "Published manifest missing or mismatched. Restore the selected "
          "release and refresh.";
      return;
    }
    publication.Read(published->path, force);
    if (publication.hash != published->hash)
      error = publication.hash.empty()
                  ? "Published ROM missing. Restore the selected release in "
                    "Barista."
                  : "Published ROM differs from its manifest. Restore the "
                    "verified cartridge.";
    if (candidate)
      candidate_file.Read(candidate->path, force);
  }

  void Poll(EditorManager& editor, bool force) {
    ReadPublication(force);
    if (!refresh_error.empty()) {
      std::error_code ec;
      auto stamp = fs::last_write_time(context, ec);
      if (!ec && stamp != failed_stamp)
        refresh_error.clear();
      else {
        published.reset();
        candidate.reset();
        error = refresh_error;
      }
    }
    const auto* project = editor.GetCurrentProject();
    auto* rom = editor.GetCurrentRom();
    const std::string edit_path = rom ? std::string(rom->filename()) : "";
    editable.Read(edit_path, force);
    output_error.clear();
    source.clear();
    assembly.clear();
    sheet_spec.clear();
    sheet_pin.clear();
    missing_input.clear();
    std::string output_path;
    if (project && project->project_opened()) {
      auto target = ResolveConfiguredProjectRunTargetPath(*project, edit_path);
      if (target.ok())
        output_path = *target;
      else
        output_error = std::string(target.status().message());
      if (!project->code_folder.empty())
        source = project->GetAbsolutePath(project->code_folder);
      if (!project->asm_entry_point.empty())
        assembly = project->GetAbsolutePath(project->asm_entry_point);
      if (!project->graphics_sheets.source_spec.empty()) {
        sheet_spec = (fs::path(source) / project->graphics_sheets.source_spec)
                         .lexically_normal()
                         .string();
        sheet_pin = project->graphics_sheets.source_spec_sha1;
      }
      for (const auto& path : {source, assembly, sheet_spec}) {
        std::error_code ec;
        if (!path.empty() && !fs::exists(path, ec)) {
          missing_input = path;
          break;
        }
      }
    }
    output.Read(output_path, force);
    const auto& bytes = editor.emulator().snes().memory().rom_;
    if (!editor.emulator().is_snes_initialized()) {
      game.clear();
      previous_game.clear();
    } else if (bytes != previous_game) {
      game = HashBytes(bytes);
      previous_game = bytes;
    }
    if (!error.empty())
      summary = published ? published->label + " | Publication unavailable"
                          : "Private beta unavailable";
    else {
      const bool playing = !game.empty();
      const auto& compared = playing ? game : output.hash;
      std::string what = playing ? "Game" : "Run output";
      summary = published->label + " | " + what +
                (compared.empty()              ? " missing"
                 : compared == published->hash ? " matches"
                                               : " differs");
    }
    if (draft)
      summary += " | Unsaved";
  }

  void Play(EditorManager& editor) {
    const auto selected = published;
    ReadPublication(true);
    if (!selected || !published || !error.empty() ||
        selected->hash != published->hash ||
        selected->path != published->path ||
        selected->label != published->label) {
      message =
          "Publication changed or became unavailable. Review the current "
          "selection.";
      return;
    }
    // Verify the same buffer handed to the emulator. The project and its
    // pending edits keep their own ROM and save destination.
    Rom verified;
    auto loaded = verified.LoadFromFile(published->path);
    if (!loaded.ok() || HashBytes(verified.vector()) != published->hash) {
      message =
          "Published cartridge could not be verified. Refresh the publication.";
      return;
    }
    auto status = editor.emulator().ReloadRuntimeRom(verified.vector());
    if (!status.ok()) {
      message = std::string(status.message());
      return;
    }
    if (auto* ui = editor.ui_coordinator())
      ui->SetEmulatorVisible(true);
    message.clear();
    next_check = {};
  }
};

PublishedBetaPanel::PublishedBetaPanel() : state_(std::make_unique<State>()) {}
PublishedBetaPanel::~PublishedBetaPanel() = default;
const std::string& PublishedBetaPanel::summary() const {
  return state_->summary;
}
void PublishedBetaPanel::Open() {
  state_->open = true;
}

PublishedBetaPanel* PublishedBetaPanel::ForLauncher() {
  const char* path = std::getenv("YAZE_ORACLE_BETA_CONTEXT");
  if (!path || !*path)
    return nullptr;
  static PublishedBetaPanel panel;
  return &panel;
}

void PublishedBetaPanel::Refresh() {
  auto& s = *state_;
  if (s.refresh.valid()) {
    s.refresh_again = true;
    return;
  }
  s.message.clear();
  s.refresh = std::async(std::launch::async, RefreshSelection,
                         Env("YAZE_ORACLE_BETA_REFRESH"));
  s.summary = "Checking published beta...";
}

void PublishedBetaPanel::Update(EditorManager& editor,
                                const std::function<bool()>& has_draft,
                                bool building) {
  auto& s = *state_;
  const auto context = Env("YAZE_ORACLE_BETA_CONTEXT");
  bool force =
      context != s.context || editor.GetCurrentSessionId() != s.session;
  s.session = editor.GetCurrentSessionId();
  s.context = context;
  force |= s.building != building;
  s.building = building;
  if (s.refresh.valid() && s.refresh.wait_for(std::chrono::seconds(0)) ==
                               std::future_status::ready) {
    auto result = s.refresh.get();
    s.refresh_error = result.ok() ? "" : std::string(result.message());
    std::error_code ec;
    s.failed_stamp = fs::last_write_time(context, ec);
    force = true;
    if (s.refresh_again) {
      s.refresh_again = false;
      Refresh();
    }
  }
  if (s.refresh.valid()) {
    s.summary = building ? "Building | Checking published beta..."
                         : "Checking published beta...";
    return;
  }
  if (force || Clock::now() >= s.next_check) {
    s.draft = has_draft();
    s.Poll(editor, force);
    if (building)
      s.summary = "Building | " + s.summary;
    s.next_check = Clock::now() + std::chrono::seconds(1);
  }
}

void PublishedBetaPanel::Draw(EditorManager& editor) {
  auto& s = *state_;
  if (ImGui::SmallButton((s.summary + "###PublishedBetaSummary").c_str()))
    Open();
  gui::AutoRegisterLastItem("button", "PublishedBetaStatus");
  if (s.open) {
    ImGui::OpenPopup("Private beta status");
    s.open = false;
  }
  ImGui::SetNextWindowSize(ImVec2(630, 0), ImGuiCond_Appearing);
  if (!ImGui::BeginPopup("Private beta status"))
    return;
  ImGui::TextUnformatted(s.summary.c_str());
  if (s.refresh.valid()) {
    ImGui::TextUnformatted(
        "Reading the current selection from the publisher...");
    ImGui::EndPopup();
    return;
  }
  if (!s.error.empty())
    ImGui::TextWrapped("%s", s.error.c_str());
  if (s.game.empty())
    ImGui::TextUnformatted("No game loaded in the built-in emulator.");
  else if (s.published)
    ImGui::TextWrapped("Loaded game %s published %s.",
                       s.game == s.published->hash ? "matches" : "differs from",
                       s.published->label.c_str());
  if (s.published)
    ImGui::TextWrapped("Project Run output %s.",
                       s.output.hash.empty() ? "is missing"
                       : s.output.hash == s.published->hash
                           ? "matches the published cartridge"
                           : "differs from the published cartridge");
  if (s.draft)
    ImGui::TextWrapped(
        "Unsaved project changes are in the editor. Save and Build Project to "
        "include them in Run.");
  if (!s.missing_input.empty())
    ImGui::TextWrapped(
        "Missing build input: %s. Restore it or update the project binding.",
        s.missing_input.c_str());
  if (s.output.hash.empty())
    ImGui::TextWrapped("Use File > Build Project to create a Run output. %s",
                       s.output_error.c_str());
  if (s.published && s.error.empty() && !s.refresh.valid()) {
    if (ImGui::Button(("Play published " + s.published->label).c_str()))
      s.Play(editor);
    gui::AutoRegisterLastItem("button", "PlayPublishedBeta");
    ImGui::SameLine();
  }
  if (ImGui::Button("Refresh publication"))
    Refresh();
  gui::AutoRegisterLastItem("button", "RefreshPublishedBeta");
  if (!s.message.empty())
    ImGui::TextWrapped("%s", s.message.c_str());
  ImGui::Separator();
  if (ImGui::BeginChild(
          "Beta inputs",
          ImVec2(0, ImGui::GetTextLineHeightWithSpacing() * 13))) {
    Field("Game in emulator (SHA-256)", s.game);
    Field("Configured Run output", s.output.path.string());
    Field("Output SHA-256", s.output.hash);
    if (s.published) {
      Field("Published cartridge", s.published->path);
      Field("Published SHA-256", s.published->hash);
    }
    if (s.published && !s.error.empty() &&
        s.publication.path == s.published->path)
      Field("Published file on disk (SHA-256)", s.publication.hash);
    Field("Publisher manifest", s.manifest);
    if (s.candidate) {
      Field("Unpublished candidate",
            s.candidate->label + "  " + s.candidate->path);
      Field("Candidate SHA-256", s.candidate->hash);
      if (s.candidate_file.hash != s.candidate->hash)
        ImGui::TextUnformatted("Candidate file missing or changed.");
    }
    Field("Editable project ROM", s.editable.path.string());
    Field("Saved source SHA-256", s.editable.hash);
    if (auto* p = editor.GetCurrentProject(); p && p->project_opened()) {
      Field("Project", p->filepath);
      Field("Project ROM pin", editor.GetProjectExpectedRomHash());
      if (editor.IsRomHashMismatch())
        ImGui::TextWrapped(
            "Project ROM differs from its pin. Review the project binding "
            "before saving.");
      Field("Compiler source folder", s.source);
      Field("Assembly entry point", s.assembly);
      if (!s.sheet_spec.empty()) {
        Field("Graphics source specification", s.sheet_spec);
        Field("Graphics specification pin (SHA-1)", s.sheet_pin);
      }
      Field("Configured build command", p->build_script);
    }
    static const auto build = util::ResolveBuildIdentity().FormatSummary();
    Field("Yaze build", build);
  }
  ImGui::EndChild();
  ImGui::EndPopup();
}
}  // namespace yaze::editor
