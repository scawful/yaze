#include "app/editor/shell/feedback/ui_friction_report.h"

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "absl/time/civil_time.h"
#include "absl/time/time.h"
#include "app/editor/shell/feedback/scene_proposal.h"
#include "app/editor/shell/feedback/toast_manager.h"
#include "app/editor/shell/feedback/ui_friction_reporter.h"
#include "imgui/imgui.h"
#include "nlohmann/json.hpp"
#include "test_utils/scoped_env.h"
#include "util/ui_thread_queue.h"

namespace yaze::editor {
namespace {

namespace fs = std::filesystem;

using test::ScopedEnvVar;

#if defined(_WIN32)
constexpr char kHomeVar[] = "USERPROFILE";
#else
constexpr char kHomeVar[] = "HOME";
#endif

class TempDir {
 public:
  TempDir() {
    path_ = fs::temp_directory_path() /
            ("yaze_ui_friction_" +
             std::to_string(
                 std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(path_);
  }
  ~TempDir() {
    std::error_code ec;
    fs::remove_all(path_, ec);
  }
  const fs::path& path() const { return path_; }

 private:
  fs::path path_;
};

absl::Time SampleTime() {
  return absl::FromCivil(absl::CivilSecond(2026, 11, 25, 3, 15, 22),
                         absl::UTCTimeZone());
}

std::string ReadFile(const fs::path& path) {
  std::ifstream in(path, std::ios::binary);
  return std::string((std::istreambuf_iterator<char>(in)),
                     std::istreambuf_iterator<char>());
}

void WriteFile(const fs::path& path, const std::string& content) {
  std::ofstream out(path, std::ios::binary);
  out << content;
}

UiFrictionReport FullReport() {
  UiFrictionReport report;
  report.captured_at = SampleTime();
  report.note = "Left sidebar corners are rounded";
  report.active_editor = "Overworld";
  report.editor_context_title = "Overworld";
  report.editor_context_subtitle = "Map 0x40";
  report.open_panels = {"overworld.canvas", "overworld.tile16_selector"};
  report.theme = "Pure Black";
  report.interface_scale = 1.25f;
  report.font_scale = 1.0f;
  report.yaze_version = "0.9.0";
  report.yaze_commit = "653d076f7b98101947c113ebe205ee41b7bbaa4a";
  report.mouse_x = 12.5f;
  report.mouse_y = 300.0f;
  report.hovered_window = "Sidebar/Child_1234";
  report.hovered_root_window = "Sidebar";
  report.hovered_imgui_id = 42;
  report.hovered_widget = UiFrictionReport::HoveredWidget{
      .id = "Sidebar/button:Dungeon",
      .type = "button",
      .label = "Dungeon",
      .window_name = "Sidebar",
      .imgui_id = 42,
  };
  report.display_width = 1440.0f;
  report.display_height = 900.0f;
  report.framebuffer_scale = 2.0f;
  report.screenshot_file = kUiFrictionScreenshotFile;
  return report;
}

TEST(UiFrictionReportTest, OnlySceneReportsCarrySceneIdentity) {
  UiFrictionReport report;
  EXPECT_FALSE(nlohmann::json::parse(BuildUiFrictionReportJson(report))
                   .contains("scene"));
  report.scene = UiFrictionReport::Scene{.target = "dungeon.room.129",
                                         .details = "Palette 08",
                                         .project = "test",
                                         .loaded_rom_hash = "abc",
                                         .unsaved = true};
  auto scene =
      nlohmann::json::parse(BuildUiFrictionReportJson(report)).at("scene");
  EXPECT_EQ(scene.at("target"), "dungeon.room.129");
  EXPECT_EQ(scene.at("loaded_rom_hash"), "abc");
  EXPECT_EQ(scene.at("details"), "Palette 08");
  EXPECT_EQ(scene.at("unsaved"), true);
}

TEST(SceneProposalTest, MarkerIsBoundToReportedExpandedRoom) {
  constexpr auto marker =
      R"({"target":297,"title":"Check door","x":16,"y":20,"path":"ignored"})";
  auto result = BuildSceneProposal("dungeon.room.129", "report", marker);
  auto overlay = ParseDungeonProposalOverlay(result, 335);
  ASSERT_TRUE(overlay.ok()) << overlay.status();
  ASSERT_EQ(overlay->layers.front().shapes.front().room_id, 297);
  EXPECT_EQ(result.find("ignored"), std::string::npos);
  EXPECT_TRUE(BuildSceneProposal("dungeon.room.128", "report", marker).empty());
  EXPECT_TRUE(
      BuildSceneProposal("dungeon.room.129", "report",
                         R"({"target":297,"title":"Check door","x":64,"y":0})")
          .empty());
}

TEST(SceneProposalTest, OverworldOffersOnlyGuardedChanges) {
  constexpr auto cells =
      R"({"target":40,"title":"Path","cells":[{"x":1,"y":3,"expected":23,"proposed":57}]})";
  auto packet = BuildSceneProposal("overworld.map.028", "report", cells);
  auto proposal = ParseLiveProposal(packet, 160, 4096);
  ASSERT_TRUE(proposal.ok()) << proposal.status();
  EXPECT_EQ(proposal->map_id, 40);
  EXPECT_EQ(proposal->cells.size(), 1);
  EXPECT_TRUE(BuildSceneProposal("overworld.map.029", "report", cells).empty());
  EXPECT_TRUE(
      BuildSceneProposal(
          "overworld.map.028", "report",
          R"({"target":40,"title":"Path","cells":[{"x":1,"y":3,"proposed":57}]})")
          .empty());
  EXPECT_TRUE(BuildSceneProposal("overworld.map.028", "report", "no suggestion")
                  .empty());
}

TEST(UiFrictionReportTest, FolderNameIsCompactUtcTimestamp) {
  EXPECT_EQ(FormatUiFrictionFolderName(SampleTime()), "20261125T031522Z");
  // The same instant built from a UTC-5 wall clock still names the UTC time.
  const absl::Time local =
      absl::FromCivil(absl::CivilSecond(2026, 11, 24, 22, 15, 22),
                      absl::FixedTimeZone(-5 * 3600));
  EXPECT_EQ(FormatUiFrictionFolderName(local), "20261125T031522Z");
}

TEST(UiFrictionReportTest, JsonHoldsEveryRequiredField) {
  const auto json =
      nlohmann::json::parse(BuildUiFrictionReportJson(FullReport()));

  EXPECT_EQ(json["schema"], kUiFrictionReportSchema);
  EXPECT_EQ(json["captured_at_utc"], "2026-11-25T03:15:22Z");
  EXPECT_EQ(json["note"], "Left sidebar corners are rounded");
  EXPECT_EQ(json["active_editor"], "Overworld");
  EXPECT_EQ(json["editor_context"]["subtitle"], "Map 0x40");
  EXPECT_EQ(json["open_panels"],
            (std::vector<std::string>{"overworld.canvas",
                                      "overworld.tile16_selector"}));
  EXPECT_EQ(json["theme"], "Pure Black");
  EXPECT_DOUBLE_EQ(json["interface_scale"].get<double>(), 1.25);
  EXPECT_EQ(json["yaze_commit"], "653d076f7b98101947c113ebe205ee41b7bbaa4a");
  EXPECT_EQ(json["yaze_version"], "0.9.0");
  EXPECT_EQ(json["hovered_window"], "Sidebar/Child_1234");
  EXPECT_EQ(json["hovered_root_window"], "Sidebar");
  EXPECT_EQ(json["hovered_imgui_id"], 42);
  EXPECT_EQ(json["hovered_widget"]["id"], "Sidebar/button:Dungeon");
  EXPECT_EQ(json["hovered_widget"]["window"], "Sidebar");
  EXPECT_DOUBLE_EQ(json["mouse"]["x"].get<double>(), 12.5);
  EXPECT_DOUBLE_EQ(json["display"]["framebuffer_scale"].get<double>(), 2.0);
  EXPECT_EQ(json["screenshot"], "screenshot.png");
  EXPECT_TRUE(json["screenshot_error"].is_null());
}

TEST(UiFrictionReportTest, JsonUsesNullForMissingTargets) {
  UiFrictionReport report;
  report.captured_at = SampleTime();
  report.active_editor = "None";
  report.screenshot_error = "Screenshot failed: no window";
  const auto json = nlohmann::json::parse(BuildUiFrictionReportJson(report));

  EXPECT_EQ(json["note"], "");
  EXPECT_TRUE(json["hovered_widget"].is_null());
  EXPECT_TRUE(json["hovered_window"].is_null());
  EXPECT_TRUE(json["screenshot"].is_null());
  EXPECT_EQ(json["screenshot_error"], "Screenshot failed: no window");
  EXPECT_TRUE(json["open_panels"].is_array());
  EXPECT_TRUE(json["open_panels"].empty());
}

TEST(UiFrictionReportTest, InvalidUtf8NoteIsReplacedNotThrown) {
  UiFrictionReport report;
  report.note = std::string("bad \xff byte");
  std::string text;
  ASSERT_NO_THROW(text = BuildUiFrictionReportJson(report));
  EXPECT_NO_THROW((void)nlohmann::json::parse(text));
}

TEST(UiFrictionReportTest, StagingFolderIsPendingAndUniquePerSecond) {
  TempDir root;
  auto first = CreateUiFrictionStagingFolder(root.path(), SampleTime());
  ASSERT_TRUE(first.ok()) << first.status();
  EXPECT_EQ(*first, root.path() / ".pending" / "20261125T031522Z");
  EXPECT_TRUE(fs::is_directory(*first));

  auto second = CreateUiFrictionStagingFolder(root.path(), SampleTime());
  ASSERT_TRUE(second.ok()) << second.status();
  EXPECT_EQ(second->filename(), "20261125T031522Z-2");

  // A finished report already owns "-3": staging skips that name.
  fs::create_directories(root.path() / "20261125T031522Z-3");
  auto third = CreateUiFrictionStagingFolder(root.path(), SampleTime());
  ASSERT_TRUE(third.ok()) << third.status();
  EXPECT_EQ(third->filename(), "20261125T031522Z-4");
}

TEST(UiFrictionReportTest, CommitMovesFolderWithScreenshotAndReport) {
  TempDir root;
  auto staging = CreateUiFrictionStagingFolder(root.path(), SampleTime());
  ASSERT_TRUE(staging.ok()) << staging.status();
  WriteFile(*staging / kUiFrictionScreenshotFile, "png-bytes");

  auto saved = CommitUiFrictionReport(*staging, root.path(), FullReport());
  ASSERT_TRUE(saved.ok()) << saved.status();
  EXPECT_EQ(*saved, root.path() / "20261125T031522Z");
  EXPECT_FALSE(fs::exists(*staging));
  EXPECT_EQ(ReadFile(*saved / kUiFrictionScreenshotFile), "png-bytes");

  const auto json = nlohmann::json::parse(ReadFile(*saved / "report.json"));
  EXPECT_EQ(json["note"], "Left sidebar corners are rounded");
  EXPECT_TRUE(fs::is_empty(root.path() / ".pending"));
}

TEST(UiFrictionReportTest, CommitSuffixesWhenNameTakenMeanwhile) {
  TempDir root;
  auto staging = CreateUiFrictionStagingFolder(root.path(), SampleTime());
  ASSERT_TRUE(staging.ok()) << staging.status();
  fs::create_directories(root.path() / "20261125T031522Z");

  auto saved = CommitUiFrictionReport(*staging, root.path(), FullReport());
  ASSERT_TRUE(saved.ok()) << saved.status();
  EXPECT_EQ(saved->filename(), "20261125T031522Z-2");
}

TEST(UiFrictionReportTest, CommitExplainsMissingCaptureFolder) {
  TempDir root;
  auto saved = CommitUiFrictionReport(root.path() / ".pending" / "gone",
                                      root.path(), FullReport());
  ASSERT_FALSE(saved.ok());
  EXPECT_NE(saved.status().message().find("press the shortcut again"),
            std::string::npos);
}

TEST(UiFrictionReportTest, DiscardOnlyRemovesPendingFolders) {
  TempDir root;
  auto staging = CreateUiFrictionStagingFolder(root.path(), SampleTime());
  ASSERT_TRUE(staging.ok()) << staging.status();
  EXPECT_TRUE(DiscardUiFrictionStaging(*staging, root.path()).ok());
  EXPECT_FALSE(fs::exists(*staging));

  const fs::path finished = root.path() / "20261125T031522Z";
  fs::create_directories(finished);
  EXPECT_FALSE(DiscardUiFrictionStaging(finished, root.path()).ok());
  EXPECT_TRUE(fs::exists(finished));
}

TEST(UiFrictionReportTest, RootPrefersOverrideThenScratchpadThenAppData) {
  TempDir home;
  ScopedEnvVar home_var(kHomeVar, home.path().string());
  ScopedEnvVar app_data("YAZE_APP_DATA_DIR", (home.path() / ".yaze").string());

  {
    ScopedEnvVar override_dir("YAZE_UI_FRICTION_DIR",
                              (home.path() / "custom").string());
    auto root = ResolveUiFrictionRoot();
    ASSERT_TRUE(root.ok()) << root.status();
    EXPECT_EQ(*root, home.path() / "custom");
  }

  ScopedEnvVar no_override("YAZE_UI_FRICTION_DIR", std::nullopt);
  auto fallback = ResolveUiFrictionRoot();
  ASSERT_TRUE(fallback.ok()) << fallback.status();
  EXPECT_EQ(*fallback, home.path() / ".yaze" / "ui_friction");

  const fs::path scratchpad = home.path() / ".context" / "projects" /
                              "oracle-of-secrets" / "scratchpad";
  fs::create_directories(scratchpad);
  auto afs = ResolveUiFrictionRoot();
  ASSERT_TRUE(afs.ok()) << afs.status();
  EXPECT_EQ(*afs, scratchpad / "ui_friction");
}

// Popup state machine, driven through real ImGui frames with a fake
// screenshot requester.
class UiFrictionReporterTest : public ::testing::Test {
 protected:
  void SetUp() override {
    context_ = ImGui::CreateContext();
    ImGui::SetCurrentContext(context_);
    ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    ImGui::GetIO().IniFilename = nullptr;
  }

  void TearDown() override {
    ImGui::DestroyContext(context_);
    auto& queue = util::UiThreadQueue::Get();
    if (!queue.IsShutdown()) {
      queue.Drain();  // Wake-up no-ops posted by the reporter.
    }
  }

  void Frame(const std::function<void(ImGuiIO&)>& inject,
             const std::function<void()>& body) {
    ImGuiIO& io = ImGui::GetIO();
    if (inject) {
      inject(io);
    }
    io.DisplaySize = ImVec2(1280, 720);
    io.DeltaTime = 1.0f / 60.0f;
    ImGui::NewFrame();
    body();
    ImGui::EndFrame();
    ImGui::Render();
  }

  // Writes the requested file and answers at once, like a successful capture.
  static UiFrictionReporter::ScreenshotRequester WritingRequester() {
    return [](const std::string& path,
              UiFrictionReporter::ScreenshotCallback done) {
      WriteFile(path, "png");
      done(path);
    };
  }

  ImGuiContext* context_ = nullptr;
};

TEST_F(UiFrictionReporterTest, OpenDialogSavesWithoutNoteAndKeepsDialog) {
  TempDir root;
  ScopedEnvVar dir("YAZE_UI_FRICTION_DIR", root.path().string());
  ToastManager toasts;
  UiFrictionReporter reporter(nullptr, toasts);
  reporter.SetScreenshotRequester(WritingRequester());

  auto draw_dialog = [&](bool begin_report) {
    if (!ImGui::IsPopupOpen("Some Dialog")) {
      ImGui::OpenPopup("Some Dialog");
    }
    if (ImGui::BeginPopupModal("Some Dialog")) {
      if (begin_report) {
        reporter.Begin();
      }
      ImGui::EndPopup();
    }
    reporter.Draw();
  };

  Frame(nullptr, [&]() { draw_dialog(false); });
  Frame(nullptr, [&]() { draw_dialog(true); });
  EXPECT_TRUE(reporter.IsBusy());
  Frame(nullptr, [&]() { draw_dialog(false); });

  EXPECT_FALSE(reporter.IsBusy());
  Frame(nullptr, [&]() { EXPECT_TRUE(ImGui::IsPopupOpen("Some Dialog")); });

  std::vector<fs::path> reports;
  for (const auto& entry : fs::directory_iterator(root.path())) {
    if (entry.is_directory() && entry.path().filename() != ".pending") {
      reports.push_back(entry.path());
    }
  }
  ASSERT_EQ(reports.size(), 1u);
  EXPECT_TRUE(fs::exists(reports[0] / kUiFrictionScreenshotFile));
  const auto json = nlohmann::json::parse(ReadFile(reports[0] / "report.json"));
  EXPECT_EQ(json["note"], "");
  EXPECT_EQ(json["screenshot"], "screenshot.png");
  EXPECT_EQ(json["active_editor"], "None");

  ASSERT_EQ(toasts.pending_count(), 1u);
  EXPECT_EQ(toasts.GetPendingToast(0)->type, ToastType::kSuccess);
  EXPECT_NE(toasts.GetPendingToast(0)->message.find("without a note"),
            std::string::npos);
}

TEST_F(UiFrictionReporterTest, EscapeCancelsAndRemovesCapture) {
  TempDir root;
  ScopedEnvVar dir("YAZE_UI_FRICTION_DIR", root.path().string());
  ToastManager toasts;
  UiFrictionReporter reporter(nullptr, toasts);
  reporter.SetScreenshotRequester(WritingRequester());

  Frame(nullptr, [&]() {
    reporter.Begin();
    reporter.Draw();
  });
  Frame(nullptr, [&]() { reporter.Draw(); });  // Capture + open popup
  ASSERT_TRUE(reporter.IsBusy());
  Frame(nullptr, [&]() {
    EXPECT_TRUE(ImGui::IsPopupOpen("Report UI Friction##ui_friction_report"));
    reporter.Draw();
  });
  Frame([](ImGuiIO& io) { io.AddKeyEvent(ImGuiKey_Escape, true); },
        [&]() { reporter.Draw(); });

  EXPECT_FALSE(reporter.IsBusy());
  EXPECT_TRUE(fs::is_empty(root.path() / ".pending"));
  for (const auto& entry : fs::directory_iterator(root.path())) {
    EXPECT_EQ(entry.path().filename(), ".pending");
  }
}

TEST_F(UiFrictionReporterTest, MissingScreenshotSupportStillSavesReport) {
  TempDir root;
  ScopedEnvVar dir("YAZE_UI_FRICTION_DIR", root.path().string());
  ToastManager toasts;
  UiFrictionReporter reporter(nullptr, toasts);  // No requester (no gRPC)

  auto body = [&](bool begin) {
    ImGui::OpenPopup("Dialog");
    if (ImGui::BeginPopupModal("Dialog")) {
      if (begin) {
        reporter.Begin();
      }
      ImGui::EndPopup();
    }
    reporter.Draw();
  };
  Frame(nullptr, [&]() { body(true); });
  Frame(nullptr, [&]() { body(false); });

  EXPECT_FALSE(reporter.IsBusy());
  ASSERT_EQ(toasts.pending_count(), 1u);
  EXPECT_EQ(toasts.GetPendingToast(0)->type, ToastType::kWarning);
  for (const auto& entry : fs::directory_iterator(root.path())) {
    if (entry.path().filename() == ".pending") {
      continue;
    }
    const auto json =
        nlohmann::json::parse(ReadFile(entry.path() / "report.json"));
    EXPECT_TRUE(json["screenshot"].is_null());
    EXPECT_NE(json["screenshot_error"].get<std::string>().find("gRPC"),
              std::string::npos);
  }
}

}  // namespace
}  // namespace yaze::editor
