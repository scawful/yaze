#include "cli/handlers/tools/overworld_exit_camera_audit_commands.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <string>
#include <vector>

#include "cli/service/command_registry.h"
#include "nlohmann/json.hpp"
#include "rom/rom.h"
#include "zelda3/overworld/overworld_exit.h"

namespace yaze::cli {
namespace {

void PutWord(std::vector<uint8_t>& d, uint32_t pc, uint16_t value) {
  d[pc] = static_cast<uint8_t>(value & 0xFF);
  d[pc + 1] = static_cast<uint8_t>(value >> 8);
}

void PutExit(std::vector<uint8_t>& d, int i, uint16_t room, uint8_t ow,
             uint16_t vs, uint16_t hs, uint16_t cy, uint16_t cx,
             uint16_t py = 0x0100, uint16_t px = 0x0100) {
  PutWord(d, zelda3::OWExitRoomId + i * 2, room);
  d[zelda3::OWExitMapId + i] = ow;
  PutWord(d, zelda3::OWExitYScroll + i * 2, vs);
  PutWord(d, zelda3::OWExitXScroll + i * 2, hs);
  PutWord(d, zelda3::OWExitYPlayer + i * 2, py);
  PutWord(d, zelda3::OWExitXPlayer + i * 2, px);
  PutWord(d, zelda3::OWExitYCamera + i * 2, cy);
  PutWord(d, zelda3::OWExitXCamera + i * 2, cx);
}

// 79 consistent exits, then: #46 with the Oracle Ranch bytes that break the
// rule (cy=$02A8 cx=$01CF on scroll $0000/$0050), #39 eight pixels off in X
// (a vanilla-style hand-tuned offset), #75 into special area $80 (skipped)
// and #78 deleted.
std::vector<uint8_t> BuildExitRom() {
  std::vector<uint8_t> d(0x100000, 0x00);
  for (int i = 0; i < zelda3::kNumOverworldExits; ++i) {
    const uint16_t vs = static_cast<uint16_t>(0x0100 + i * 0x10);
    const uint16_t hs = static_cast<uint16_t>(0x0200 + i * 0x10);
    PutExit(d, i, static_cast<uint16_t>(i), static_cast<uint8_t>(i % 0x40), vs,
            hs, vs + 0x6F, hs + 0x7F);
  }
  PutExit(d, 46, 0x0071, 0x2B, 0x0000, 0x0050, 0x02A8, 0x01CF);
  PutExit(d, 39, 0x00C9, 0x23, 0x0400, 0x0500, 0x046F, 0x0577);
  PutExit(d, 75, 0x0180, 0x80, 0x0000, 0x0000, 0x007D, 0x0083);
  PutExit(d, 78, 0x0189, 0x05, 0x0000, 0x0000, 0x009D, 0x0083, 0xFFFF, 0xFFFF);
  return d;
}

TEST(OverworldExitCameraAuditTest, ClassifiesEntries) {
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(BuildExitRom()).ok());
  auto exits = zelda3::LoadExits(&rom);
  ASSERT_TRUE(exits.ok()) << exits.status();
  const ExitCameraAuditReport report = AuditExitCameraTriggers(*exits);
  ASSERT_EQ(report.findings.size(), 79u);
  EXPECT_EQ(report.violations, 1);
  EXPECT_EQ(report.warnings, 1);
  EXPECT_EQ(report.skipped, 2);
  EXPECT_EQ(report.ok, 75);

  const ExitCameraFinding& ranch = report.findings[46];
  EXPECT_EQ(ranch.status, ExitCameraStatus::kViolation);
  EXPECT_EQ(ranch.expected_y, 0x006F);
  EXPECT_EQ(ranch.expected_x, 0x00CF);
  EXPECT_EQ(ranch.delta_y, 0x02A8 - 0x006F);
  EXPECT_EQ(ranch.delta_x, 0x0100);
  EXPECT_EQ(report.findings[39].status, ExitCameraStatus::kWarning);
  EXPECT_EQ(report.findings[39].delta_x, -8);
  EXPECT_EQ(report.findings[75].status, ExitCameraStatus::kSkipped);
  EXPECT_EQ(report.findings[78].status, ExitCameraStatus::kSkipped);
}

TEST(OverworldExitCameraAuditTest, JsonReportFailsOnViolation) {
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(BuildExitRom()).ok());
  OverworldExitCameraAuditCommandHandler handler;
  std::string out;
  const absl::Status status = handler.Run({"--format=json"}, &rom, &out);
  EXPECT_FALSE(status.ok());
  EXPECT_EQ(status.code(), absl::StatusCode::kFailedPrecondition);
  const auto begin = out.find('{');
  ASSERT_NE(begin, std::string::npos) << out;
  const auto json = nlohmann::json::parse(out.substr(begin), nullptr, false);
  ASSERT_FALSE(json.is_discarded()) << out;
  EXPECT_EQ(json["summary"]["entries"], 79);
  EXPECT_EQ(json["summary"]["checked"], 77);
  EXPECT_EQ(json["summary"]["violations"], 1);
  ASSERT_EQ(json["violations"].size(), 1u);
  EXPECT_EQ(json["violations"][0]["index"], 46);
  EXPECT_EQ(json["violations"][0]["room_id"], "0x071");
  EXPECT_EQ(json["violations"][0]["overworld_id"], "0x2B");
  EXPECT_EQ(json["violations"][0]["camera_trigger_y"], "0x02A8");
  EXPECT_EQ(json["violations"][0]["expected_y"], "0x006F");
  EXPECT_EQ(json["violations"][0]["expected_x"], "0x00CF");
}

TEST(OverworldExitCameraAuditTest, ConsistentRomPasses) {
  std::vector<uint8_t> d = BuildExitRom();
  PutExit(d, 46, 0x0071, 0x2B, 0x0000, 0x0050, 0x006F, 0x00CF);
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(d).ok());
  OverworldExitCameraAuditCommandHandler handler;
  std::string out;
  const absl::Status status = handler.Run({"--format=text"}, &rom, &out);
  EXPECT_TRUE(status.ok()) << status << out;
  EXPECT_NE(out.find("0 violations"), std::string::npos) << out;
  EXPECT_NE(out.find("Warnings:"), std::string::npos) << out;
}

TEST(OverworldExitCameraAuditTest, RegisteredInTheOverworldCategory) {
  auto& registry = CommandRegistry::Instance();
  const auto commands = registry.GetCommandsInCategory("overworld");
  EXPECT_NE(std::find(commands.begin(), commands.end(),
                      "overworld-exit-camera-audit"),
            commands.end());
}

}  // namespace
}  // namespace yaze::cli
