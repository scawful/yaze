#include "app/editor/overworld/flight_path_overlay.h"
#include "app/editor/overworld/ui/window/overworld_flight_path_panel.h"

#include <gtest/gtest.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

#include "core/project.h"
#include "rom/rom.h"
#include "zelda3/overworld/overworld.h"
#include "zelda3/overworld/overworld_flight_path.h"

namespace yaze::editor {
namespace {

struct ScopedTempDir {
  std::filesystem::path dir;
  explicit ScopedTempDir(const std::string& tag) {
    const auto stamp =
        std::chrono::steady_clock::now().time_since_epoch().count();
    dir = std::filesystem::temp_directory_path() /
          ("yaze_flight_editor_test_" + tag + "_" + std::to_string(stamp));
    std::filesystem::create_directories(dir);
  }
  ~ScopedTempDir() {
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
  }
};

std::string ReadTextFile(const std::filesystem::path& path) {
  std::ifstream in(path, std::ios::binary);
  return std::string((std::istreambuf_iterator<char>(in)), {});
}

TEST(OverworldFlightPathEditorTest,
     ProjectConfigHonorsExplicitFilesKeyAndRoundTrips) {
  ScopedTempDir temp("proj_key");
  const auto project_file = temp.dir / "TestProject.yaze";

  project::YazeProject proj;
  proj.name = "FlightTest";
  proj.filepath = project_file.string();
  proj.rom_filename = "Roms/base.sfc";
  proj.overworld_flight_paths =
      "source-native/Data/overworld/magic_bean_spots.json";

  const std::string expected_abs = (temp.dir / "source-native" / "Data" /
                                    "overworld" / "magic_bean_spots.json")
                                       .lexically_normal()
                                       .make_preferred()
                                       .string();
  EXPECT_EQ(proj.OverworldFlightPathsPath(), expected_abs);

  ASSERT_TRUE(proj.Save().ok());
  const std::string saved_text = ReadTextFile(project_file);
  EXPECT_NE(saved_text.find("overworld_flight_paths=source-native/Data/"
                            "overworld/magic_bean_spots.json"),
            std::string::npos);

  project::YazeProject reopened;
  ASSERT_TRUE(reopened.Open(project_file.string()).ok());
  EXPECT_EQ(reopened.OverworldFlightPathsPath(), expected_abs);
}

TEST(OverworldFlightPathEditorTest,
     ProjectConfigAutoDiscoversUnderCodeFolderWhenUnset) {
  ScopedTempDir temp("proj_autodiscover");
  const auto project_file = temp.dir / "AutoProject.yaze";
  const auto code_dir = temp.dir / "source";

  project::YazeProject proj;
  proj.name = "AutoDiscover";
  proj.filepath = project_file.string();
  proj.rom_filename = "Roms/base.sfc";
  proj.code_folder = "source";

  // Before the file exists, path resolves to empty.
  EXPECT_TRUE(proj.OverworldFlightPathsPath().empty());

  // Create <code_folder>/Data/overworld/magic_bean_spots.json -> auto-discovered.
  const auto json_path =
      code_dir / "Data" / "overworld" / "magic_bean_spots.json";
  std::filesystem::create_directories(json_path.parent_path());
  {
    std::ofstream out(json_path, std::ios::binary);
    out << "{}";
  }

  EXPECT_EQ(proj.OverworldFlightPathsPath(),
            json_path.lexically_normal().make_preferred().string());
}

TEST(OverworldFlightPathEditorTest,
     OverlayHandleDragUpdatesHomeAndRefitsLegsToWaypoint) {
  Rom rom;
  zelda3::Overworld overworld(&rom);
  FlightPathOverlay overlay;
  const int idx = overlay.AddSpot(/*parent_map=*/0x00, 576, 208, "Ranch");
  ASSERT_EQ(idx, 0);

  // Dragging home marker updates home_x/home_y and parent_map.
  const FlightPathOverlay::HandleRef home_handle{
      FlightPathOverlay::HandleKind::kHome, 0, -1};
  EXPECT_TRUE(overlay.ApplyHandlePosition(home_handle, {1040, 528}, overworld));
  ASSERT_NE(overlay.SelectedSpot(), nullptr);
  EXPECT_EQ(overlay.SelectedSpot()->home_x, 1040);
  EXPECT_EQ(overlay.SelectedSpot()->home_y, 528);
  // (1040/512 = 2, 528/512 = 1) -> map 0x0A in Light World.
  EXPECT_EQ(overlay.SelectedSpot()->parent_map, 0x0A);

  // Dragging leg 2 (landing) handle refits legs so simulated landing hits target.
  const FlightPathOverlay::HandleRef land_handle{
      FlightPathOverlay::HandleKind::kWaypoint, 0, 2};
  EXPECT_TRUE(overlay.ApplyHandlePosition(land_handle, {1408, 720}, overworld));
  const auto traj = zelda3::SimulateFlightTrajectory(*overlay.SelectedSpot());
  EXPECT_EQ(traj.landing, (zelda3::FlightPoint{1408, 720}));
  EXPECT_TRUE(overlay.dirty());
}

TEST(OverworldFlightPathEditorTest, OverlayCrudAndAtomicSaveRoundTrip) {
  ScopedTempDir temp("overlay_crud");
  const auto out_path = temp.dir / "flight_paths.json";

  FlightPathOverlay overlay;
  const int a = overlay.AddSpot(0x00, 576, 208, "First");
  const int b = overlay.DuplicateSpot(a);
  ASSERT_EQ(a, 0);
  ASSERT_EQ(b, 1);
  EXPECT_NE(overlay.data().spots[0].sram_low, overlay.data().spots[1].sram_low);

  ASSERT_TRUE(overlay.SaveToPath(out_path).ok()) << overlay.status_message();
  EXPECT_FALSE(overlay.dirty());

  FlightPathOverlay reloaded;
  ASSERT_TRUE(reloaded.LoadFromFile(out_path).ok())
      << reloaded.status_message();
  EXPECT_EQ(reloaded.data(), overlay.data());

  EXPECT_TRUE(reloaded.RemoveSpot(0));
  ASSERT_EQ(reloaded.data().spots.size(), 1u);
  EXPECT_EQ(reloaded.data().spots[0].index, 0);
  EXPECT_EQ(reloaded.data().spots[0].name, "First Copy");
}

TEST(OverworldFlightPathEditorTest, PanelDeclaresOptionalPopOutPolicy) {
  OverworldFlightPathPanel panel;
  EXPECT_EQ(panel.GetId(), "overworld.flight_paths");
  EXPECT_EQ(panel.GetEditorCategory(), "Overworld");
  const auto policy = panel.GetPresentationPolicy();
  EXPECT_TRUE(policy.declared);
  EXPECT_EQ(policy.role, WindowPresentationRole::kOptionalPopOut);
  EXPECT_FALSE(panel.IsVisibleByDefault());
}

}  // namespace
}  // namespace yaze::editor
