#include "cli/handlers/game/oracle_doctor_commands.h"

#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include "cli/handlers/tools/overworld_connectivity.h"

namespace yaze::cli {
namespace {

namespace fs = std::filesystem;

fs::path TempDir(const char* name) {
  const auto dir = fs::temp_directory_path() / name;
  fs::remove_all(dir);
  fs::create_directories(dir);
  return dir;
}

TEST(OracleDoctorConnectivityTest,
     ObservedExitAndEntranceCoordinatesAreOutOfBounds) {
  EndpointSample exit;
  exit.kind = "exit";
  exit.index = 0x4E;
  exit.tile_x = 8;
  exit.tile_y = -15;
  AreaBounds small;
  small.width = 32;
  small.height = 32;
  EXPECT_TRUE(EndpointOutOfBounds(exit, small));

  EndpointSample entrance;
  entrance.kind = "entrance";
  entrance.index = 45;
  entrance.tile_x = 5;
  entrance.tile_y = 154;
  AreaBounds large;
  large.width = 64;
  large.height = 64;
  EXPECT_TRUE(EndpointOutOfBounds(entrance, large));
  EXPECT_TRUE(Tile8QuadrantLeaks({0x64, 0x00, 0x00, 0x00}));
  EXPECT_FALSE(Tile8QuadrantLeaks({0x64, 0x65, 0x64, 0x65}));
  EXPECT_TRUE(DoorwayApproachBlocked(0x40, 0x01));
  EXPECT_FALSE(DoorwayApproachBlocked(0x40, 0x00));
}

TEST(OracleDoctorBaselineTest, PartitionsNewBaselinedAndResolved) {
  DiagnosticFinding kept;
  kept.finding_key = "message_doctor.box_line_too_wide.1.L1";
  kept.severity = DiagnosticSeverity::kWarning;
  DiagnosticFinding added;
  added.finding_key = "overworld.coordinate_out_of_bounds.exit.78";
  added.severity = DiagnosticSeverity::kError;
  nlohmann::json old_kept = {{"finding_key", kept.finding_key}};
  nlohmann::json old_gone = {{"finding_key", "message_doctor.old"}};

  const auto partition =
      handlers::PartitionAgainstBaseline({kept, added}, {old_kept, old_gone});
  ASSERT_EQ(partition.new_findings.size(), 1u);
  EXPECT_EQ(partition.new_findings[0].finding_key, added.finding_key);
  ASSERT_EQ(partition.baselined_findings.size(), 1u);
  EXPECT_EQ(partition.baselined_findings[0].finding_key, kept.finding_key);
  ASSERT_EQ(partition.resolved_findings.size(), 1u);
  EXPECT_EQ(partition.resolved_findings[0].value("finding_key", ""),
            "message_doctor.old");
  EXPECT_EQ(handlers::CountBlockingFindings(partition.new_findings, false), 1);
  EXPECT_EQ(handlers::CountBlockingFindings(partition.new_findings, true), 1);
  EXPECT_EQ(handlers::CountBlockingFindings(partition.baselined_findings, true),
            1);
}

TEST(OracleDoctorBaselineTest, CommandJsonAndBaselineRatchet) {
  const auto dir = TempDir("yaze-oracle-doctor-test");
  const fs::path rom_path = dir / "tiny.sfc";
  const fs::path baseline = dir / "baseline.json";
  {
    std::ofstream rom(rom_path, std::ios::binary);
    std::vector<char> bytes(32768, 0);
    rom.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
  }

  handlers::OracleDoctorCommandHandler handler;
  std::string first;
  const auto wrote = handler.Run(
      {"--rom=" + rom_path.string(), "--profile=fast", "--mode=built",
       "--format=json", "--write-baseline=" + baseline.string()},
      nullptr, &first);
  ASSERT_TRUE(wrote.ok()) << wrote << "\n" << first;
  const auto first_json = nlohmann::json::parse(first);
  ASSERT_TRUE(first_json.contains("findings"));
  ASSERT_TRUE(first_json["findings"].is_array());
  ASSERT_FALSE(first_json["findings"].empty());
  EXPECT_TRUE(first_json["findings"][0].is_object());
  EXPECT_TRUE(first_json["findings"][0].contains("finding_key"));

  std::string second;
  const auto ratcheted = handler.Run(
      {"--rom=" + rom_path.string(), "--profile=fast", "--mode=built",
       "--format=json", "--baseline=" + baseline.string()},
      nullptr, &second);
  ASSERT_TRUE(ratcheted.ok()) << ratcheted << "\n" << second;
  const auto second_json = nlohmann::json::parse(second);
  EXPECT_EQ(second_json.value("new_error_count", -1), 0);
  EXPECT_TRUE(second_json["new_findings"].empty());
  EXPECT_FALSE(second_json["baselined_findings"].empty());

  auto edited = nlohmann::json::parse(std::ifstream(baseline));
  edited["findings"] = nlohmann::json::array();
  edited["findings"].push_back(
      {{"finding_key", "message_doctor.resolved_probe"}});
  {
    std::ofstream out(baseline);
    out << edited.dump(2);
  }
  std::string third;
  const auto drifted = handler.Run(
      {"--rom=" + rom_path.string(), "--profile=fast", "--mode=built",
       "--format=json", "--baseline=" + baseline.string()},
      nullptr, &third);
  EXPECT_FALSE(drifted.ok());
  const auto third_json = nlohmann::json::parse(third);
  EXPECT_GT(third_json.value("new_error_count", 0), 0);
  EXPECT_FALSE(third_json["new_findings"].empty());
  bool resolved = false;
  for (const auto& item : third_json["resolved_findings"]) {
    if (item.value("finding_key", "") == "message_doctor.resolved_probe") {
      resolved = true;
    }
  }
  EXPECT_TRUE(resolved);
  fs::remove_all(dir);
}

}  // namespace
}  // namespace yaze::cli
