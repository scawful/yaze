// Unit tests for oracle_validation_view_model.h
//
// Covers: JSON parsing (smoke + preflight), command argument construction,
// CLI command reconstruction, and optional-boolean handling for the
// "ran" / "skipped" readiness-check fields.
//
// No ImGui or ROM fixture required.

#include "app/editor/oracle/panels/oracle_validation_view_model.h"

#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>
#include <vector>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "app/editor/oracle/oracle_progression_sync.h"
#include "app/editor/oracle/oracle_workflow_navigation.h"
#include "app/editor/oracle/panels/annotation_overlay_panel.h"
#include "app/editor/oracle/panels/menu_inspector_panel.h"
#include "app/editor/oracle/panels/oracle_validation_panel.h"
#include "app/editor/oracle/panels/progression_dashboard_panel.h"
#include "app/editor/oracle/panels/story_event_graph_panel.h"
#include "core/hack_manifest.h"
#include "unique_temp_path.h"

namespace yaze::editor::oracle_validation {
namespace {

// ---------------------------------------------------------------------------
// BuildSmokeArgs
// ---------------------------------------------------------------------------

TEST(OracleValidationViewModelTest, BuildSmokeArgsDefaultMode) {
  SmokeOptions opts;
  opts.rom_path = "roms/oos168.sfc";
  opts.min_d6_track_rooms = 4;

  auto args = BuildSmokeArgs(opts);
  EXPECT_THAT(args, ::testing::Contains("--rom=roms/oos168.sfc"));
  EXPECT_THAT(args, ::testing::Contains("--min-d6-track-rooms=4"));
  EXPECT_THAT(args, ::testing::Contains("--format=json"));
  EXPECT_THAT(args, ::testing::Not(::testing::Contains("--strict-readiness")));
}

TEST(OracleValidationViewModelTest, BuildSmokeArgsStrictReadiness) {
  SmokeOptions opts;
  opts.rom_path = "roms/oos168.sfc";
  opts.min_d6_track_rooms = 4;
  opts.strict_readiness = true;

  auto args = BuildSmokeArgs(opts);
  EXPECT_THAT(args, ::testing::Contains("--strict-readiness"));
}

TEST(OracleValidationViewModelTest, BuildSmokeArgsWithReportPath) {
  SmokeOptions opts;
  opts.rom_path = "rom.sfc";
  opts.report_path = "/tmp/smoke.json";

  auto args = BuildSmokeArgs(opts);
  EXPECT_THAT(args, ::testing::Contains("--report=/tmp/smoke.json"));
}

TEST(OracleValidationViewModelTest, BuildSmokeArgsMinZeroOmitted) {
  // min_d6_track_rooms=0 should NOT add the flag (0 means disabled).
  SmokeOptions opts;
  opts.rom_path = "rom.sfc";
  opts.min_d6_track_rooms = 0;

  auto args = BuildSmokeArgs(opts);
  for (const auto& arg : args) {
    EXPECT_FALSE(arg.find("min-d6-track-rooms") != std::string::npos)
        << "unexpected --min-d6-track-rooms when value is 0: " << arg;
  }
}

// ---------------------------------------------------------------------------
// BuildPreflightArgs
// ---------------------------------------------------------------------------

TEST(OracleValidationViewModelTest, BuildPreflightArgsRequiredRooms) {
  PreflightOptions opts;
  opts.rom_path = "rom.sfc";
  opts.required_collision_rooms = "0x25,0x27";

  auto args = BuildPreflightArgs(opts);
  EXPECT_THAT(args,
              ::testing::Contains("--required-collision-rooms=0x25,0x27"));
  EXPECT_THAT(args, ::testing::Contains("--format=json"));
}

TEST(OracleValidationViewModelTest, BuildPreflightArgsSkipCollisionMaps) {
  PreflightOptions opts;
  opts.rom_path = "rom.sfc";
  opts.skip_collision_maps = true;

  auto args = BuildPreflightArgs(opts);
  EXPECT_THAT(args, ::testing::Contains("--skip-collision-maps"));
}

// ---------------------------------------------------------------------------
// BuildCliCommand
// ---------------------------------------------------------------------------

TEST(OracleValidationViewModelTest, BuildCliCommandReconstructsCorrectly) {
  const std::string cmd = BuildCliCommand(
      "oracle-smoke-check",
      {"--rom=rom.sfc", "--min-d6-track-rooms=4", "--format=json"});
  EXPECT_EQ(cmd,
            "z3ed oracle-smoke-check --rom=rom.sfc "
            "--min-d6-track-rooms=4 --format=json");
}

// ---------------------------------------------------------------------------
// ParseSmokeCheckOutput — pass case (expanded ROM, real-like output)
// ---------------------------------------------------------------------------

static const char* kSmokePassJson = R"json({
  "Oracle Smoke Check": {
    "ok": true,
    "status": "pass",
    "strict_readiness": false,
    "checks": {
      "d4_zora_temple": {
        "structural_ok": true,
        "required_rooms_check": "ran",
        "required_rooms_ok": false
      },
      "d6_goron_mines": {
        "ok": true,
        "track_rooms_found": 4,
        "min_track_rooms": 4,
        "meets_min_track_rooms": true
      },
      "d3_kalyxo_castle": {
        "readiness_check": "ran",
        "ok": false
      }
    }
  }
})json";

TEST(OracleValidationViewModelTest, ParseSmokePassCasePopulatesFields) {
  auto result = ParseSmokeCheckOutput(kSmokePassJson);
  ASSERT_TRUE(result.ok()) << result.status().message();

  EXPECT_TRUE(result->ok);
  EXPECT_EQ(result->status, "pass");
  EXPECT_FALSE(result->strict_readiness);

  // D4
  EXPECT_TRUE(result->d4.structural_ok);
  EXPECT_EQ(result->d4.required_rooms_check, "ran");
  ASSERT_TRUE(result->d4.required_rooms_ok.has_value());
  EXPECT_FALSE(*result->d4.required_rooms_ok);  // rooms not yet authored

  // D6
  EXPECT_TRUE(result->d6.ok);
  EXPECT_EQ(result->d6.track_rooms_found, 4);
  EXPECT_EQ(result->d6.min_track_rooms, 4);
  EXPECT_TRUE(result->d6.meets_min_track_rooms);

  // D3
  EXPECT_EQ(result->d3.readiness_check, "ran");
  ASSERT_TRUE(result->d3.ok.has_value());
  EXPECT_FALSE(*result->d3.ok);
}

// ---------------------------------------------------------------------------
// ParseSmokeCheckOutput — "skipped" fields on non-expanded ROM
// ---------------------------------------------------------------------------

static const char* kSmokeSkippedJson = R"json({
  "Oracle Smoke Check": {
    "ok": false,
    "status": "fail",
    "strict_readiness": false,
    "checks": {
      "d4_zora_temple": {
        "structural_ok": false,
        "required_rooms_check": "skipped"
      },
      "d6_goron_mines": {
        "ok": true,
        "track_rooms_found": 0,
        "min_track_rooms": 0,
        "meets_min_track_rooms": true
      },
      "d3_kalyxo_castle": {
        "readiness_check": "skipped"
      }
    }
  }
})json";

TEST(OracleValidationViewModelTest, ParseSmokeSkippedFieldsAreAbsent) {
  auto result = ParseSmokeCheckOutput(kSmokeSkippedJson);
  ASSERT_TRUE(result.ok()) << result.status().message();

  EXPECT_FALSE(result->ok);
  EXPECT_FALSE(result->d4.structural_ok);
  EXPECT_EQ(result->d4.required_rooms_check, "skipped");
  // required_rooms_ok must NOT be present when check was skipped.
  EXPECT_FALSE(result->d4.required_rooms_ok.has_value())
      << "required_rooms_ok must be absent when check is skipped";

  EXPECT_EQ(result->d3.readiness_check, "skipped");
  // d3.ok must NOT be present when check was skipped.
  EXPECT_FALSE(result->d3.ok.has_value())
      << "d3.ok must be absent when check is skipped";
}

// ---------------------------------------------------------------------------
// ParseSmokeCheckOutput — error cases
// ---------------------------------------------------------------------------

TEST(OracleValidationViewModelTest, ParseSmokeInvalidJsonReturnsError) {
  auto result = ParseSmokeCheckOutput("{not valid json}}}");
  EXPECT_FALSE(result.ok());
  EXPECT_EQ(result.status().code(), absl::StatusCode::kInvalidArgument);
}

TEST(OracleValidationViewModelTest, ParseSmokeMissingRootKeyReturnsError) {
  auto result = ParseSmokeCheckOutput(R"json({"wrong_key": {}})json");
  EXPECT_FALSE(result.ok());
}

// ---------------------------------------------------------------------------
// ParsePreflightOutput — pass case
// ---------------------------------------------------------------------------

static const char* kPreflightPassJson = R"json({
  "Dungeon Oracle Preflight": {
    "ok": true,
    "error_count": 0,
    "water_fill_region_ok": true,
    "water_fill_table_ok": true,
    "custom_collision_maps_ok": true,
    "required_rooms_check": "ran",
    "required_rooms_ok": false,
    "errors": [],
    "status": "pass"
  }
})json";

TEST(OracleValidationViewModelTest, ParsePreflightPassCasePopulatesFields) {
  auto result = ParsePreflightOutput(kPreflightPassJson);
  ASSERT_TRUE(result.ok()) << result.status().message();

  EXPECT_TRUE(result->ok);
  EXPECT_EQ(result->error_count, 0);
  EXPECT_TRUE(result->water_fill_region_ok);
  EXPECT_TRUE(result->water_fill_table_ok);
  EXPECT_TRUE(result->custom_collision_maps_ok);
  EXPECT_EQ(result->required_rooms_check, "ran");
  ASSERT_TRUE(result->required_rooms_ok.has_value());
  EXPECT_FALSE(*result->required_rooms_ok);
  EXPECT_TRUE(result->errors.empty());
  EXPECT_EQ(result->status, "pass");
}

// ---------------------------------------------------------------------------
// ParsePreflightOutput — fail case with errors
// ---------------------------------------------------------------------------

static const char* kPreflightFailJson = R"json({
  "Dungeon Oracle Preflight": {
    "ok": false,
    "error_count": 2,
    "water_fill_region_ok": false,
    "water_fill_table_ok": false,
    "custom_collision_maps_ok": true,
    "required_rooms_check": "skipped",
    "errors": [
      {
        "code": "ORACLE_WATER_FILL_REGION_MISSING",
        "message": "WaterFill reserved region not present in this ROM",
        "status": "FAILED_PRECONDITION"
      },
      {
        "code": "ORACLE_REQUIRED_ROOM_MISSING_COLLISION",
        "message": "Room 0x32 has no custom collision data",
        "status": "FAILED_PRECONDITION",
        "room_id": "0x32"
      }
    ],
    "status": "fail"
  }
})json";

TEST(OracleValidationViewModelTest, ParsePreflightFailCaseHasErrors) {
  auto result = ParsePreflightOutput(kPreflightFailJson);
  ASSERT_TRUE(result.ok()) << result.status().message();

  EXPECT_FALSE(result->ok);
  EXPECT_EQ(result->error_count, 2);
  EXPECT_FALSE(result->water_fill_region_ok);
  EXPECT_EQ(result->required_rooms_check, "skipped");
  EXPECT_FALSE(result->required_rooms_ok.has_value());

  ASSERT_EQ(result->errors.size(), 2u);
  EXPECT_EQ(result->errors[0].code, "ORACLE_WATER_FILL_REGION_MISSING");
  EXPECT_FALSE(result->errors[0].room_id.has_value());

  EXPECT_EQ(result->errors[1].code, "ORACLE_REQUIRED_ROOM_MISSING_COLLISION");
  ASSERT_TRUE(result->errors[1].room_id.has_value());
  EXPECT_EQ(*result->errors[1].room_id, "0x32");
}

TEST(OracleValidationViewModelTest, ParsePreflightMissingRootKeyReturnsError) {
  auto result = ParsePreflightOutput(R"json({"other_key": {}})json");
  EXPECT_FALSE(result.ok());
}

// ---------------------------------------------------------------------------
// Additional targeted tests (Step 1 hardening)
// ---------------------------------------------------------------------------

// BuildSmokeArgs: strict_readiness=true AND min_d6=0 — no --min-d6-track-rooms
// emitted, but --strict-readiness IS emitted.
TEST(OracleValidationViewModelTest, BuildSmokeArgsStrictReadinessWithMinZero) {
  SmokeOptions opts;
  opts.rom_path = "rom.sfc";
  opts.strict_readiness = true;
  opts.min_d6_track_rooms = 0;

  auto args = BuildSmokeArgs(opts);
  EXPECT_THAT(args, ::testing::Contains("--strict-readiness"));
  for (const auto& arg : args) {
    EXPECT_FALSE(arg.find("min-d6-track-rooms") != std::string::npos)
        << "unexpected --min-d6-track-rooms when value is 0: " << arg;
  }
  // --format=json must still be present
  EXPECT_THAT(args, ::testing::Contains("--format=json"));
}

// BuildCliCommand: empty args list → output is just "z3ed <command>" with no
// trailing space.
TEST(OracleValidationViewModelTest, BuildCliCommandEmptyArgsList) {
  const std::string cmd = BuildCliCommand("oracle-smoke-check", {});
  EXPECT_EQ(cmd, "z3ed oracle-smoke-check");
}

// ParseSmokeCheckOutput: D6 ok=false / meets_min_track_rooms=false (the case
// where fewer track rooms were found than the minimum required).
static const char* kSmokeD6FailJson = R"json({
  "Oracle Smoke Check": {
    "ok": false,
    "status": "fail",
    "strict_readiness": false,
    "checks": {
      "d4_zora_temple": {
        "structural_ok": true,
        "required_rooms_check": "skipped"
      },
      "d6_goron_mines": {
        "ok": false,
        "track_rooms_found": 2,
        "min_track_rooms": 4,
        "meets_min_track_rooms": false
      },
      "d3_kalyxo_castle": {
        "readiness_check": "skipped"
      }
    }
  }
})json";

TEST(OracleValidationViewModelTest, ParseSmokeD6FailMeetsMinIsFalse) {
  auto result = ParseSmokeCheckOutput(kSmokeD6FailJson);
  ASSERT_TRUE(result.ok()) << result.status().message();

  EXPECT_FALSE(result->ok);
  EXPECT_EQ(result->status, "fail");

  EXPECT_FALSE(result->d6.ok);
  EXPECT_EQ(result->d6.track_rooms_found, 2);
  EXPECT_EQ(result->d6.min_track_rooms, 4);
  EXPECT_FALSE(result->d6.meets_min_track_rooms);
}

// ParsePreflightOutput: required_rooms_ok is present AND true — the happy path
// where required rooms have been authored and the check passed.
static const char* kPreflightRoomsOkTrueJson = R"json({
  "Dungeon Oracle Preflight": {
    "ok": true,
    "error_count": 0,
    "water_fill_region_ok": true,
    "water_fill_table_ok": true,
    "custom_collision_maps_ok": true,
    "required_rooms_check": "ran",
    "required_rooms_ok": true,
    "errors": [],
    "status": "pass"
  }
})json";

TEST(OracleValidationViewModelTest, ParsePreflightRequiredRoomsOkTrue) {
  auto result = ParsePreflightOutput(kPreflightRoomsOkTrueJson);
  ASSERT_TRUE(result.ok()) << result.status().message();

  EXPECT_TRUE(result->ok);
  EXPECT_EQ(result->required_rooms_check, "ran");
  ASSERT_TRUE(result->required_rooms_ok.has_value());
  EXPECT_TRUE(*result->required_rooms_ok);
  EXPECT_EQ(result->status, "pass");
}

// ParseSmokeCheckOutput: strict_readiness=true in the JSON payload — verify
// the field is propagated correctly into SmokeResult.
static const char* kSmokeStrictReadinessTrueJson = R"json({
  "Oracle Smoke Check": {
    "ok": true,
    "status": "pass",
    "strict_readiness": true,
    "checks": {
      "d4_zora_temple": {
        "structural_ok": true,
        "required_rooms_check": "ran",
        "required_rooms_ok": true
      },
      "d6_goron_mines": {
        "ok": true,
        "track_rooms_found": 4,
        "min_track_rooms": 4,
        "meets_min_track_rooms": true
      },
      "d3_kalyxo_castle": {
        "readiness_check": "ran",
        "ok": true
      }
    }
  }
})json";

TEST(OracleValidationViewModelTest, ParseSmokeStrictReadinessTrueIsPopulated) {
  auto result = ParseSmokeCheckOutput(kSmokeStrictReadinessTrueJson);
  ASSERT_TRUE(result.ok()) << result.status().message();

  EXPECT_TRUE(result->strict_readiness);
  EXPECT_TRUE(result->ok);
  EXPECT_EQ(result->status, "pass");

  // D4 required_rooms_ok is present and true in strict mode
  ASSERT_TRUE(result->d4.required_rooms_ok.has_value());
  EXPECT_TRUE(*result->d4.required_rooms_ok);

  // D3 ok is present and true in strict mode
  ASSERT_TRUE(result->d3.ok.has_value());
  EXPECT_TRUE(*result->d3.ok);
}

TEST(OracleValidationViewModelTest, ParseDoctorOutputReadsObjectsAndSuites) {
  const char* json = R"({
    "profile": "fast",
    "mode": "base",
    "ok": false,
    "rom_sha256": "abc",
    "new_error_count": 1,
    "total_findings": 2,
    "suites": [
      {"name": "message-doctor", "status": "pass", "findings": 1, "errors": 0, "warnings": 1}
    ],
    "findings": [
      {"id": "box_line_too_wide", "severity": "warning", "message": "wide",
       "finding_key": "message_doctor.box_line_too_wide.4.L1",
       "jump_target": {"kind": "message", "id": 4, "x": -1, "y": -1}},
      {"id": "coordinate_out_of_bounds", "severity": "error", "message": "oob",
       "finding_key": "overworld.coordinate_out_of_bounds.exit.78",
       "jump_target": {"kind": "overworld", "id": 136, "x": 8, "y": -15}}
    ],
    "new_findings": [
      {"id": "coordinate_out_of_bounds", "severity": "error", "message": "oob",
       "finding_key": "overworld.coordinate_out_of_bounds.exit.78",
       "jump_target": {"kind": "overworld", "id": 136, "x": 8, "y": -15}}
    ],
    "baselined_findings": [],
    "resolved_findings": [{"finding_key": "message_doctor.old"}]
  })";

  auto parsed = ParseDoctorOutput(json);
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  EXPECT_EQ(parsed->profile, "fast");
  EXPECT_EQ(parsed->mode, "base");
  EXPECT_FALSE(parsed->ok);
  EXPECT_EQ(parsed->new_error_count, 1);
  ASSERT_EQ(parsed->suites.size(), 1u);
  EXPECT_EQ(parsed->suites[0].name, "message-doctor");
  ASSERT_EQ(parsed->findings.size(), 2u);
  EXPECT_TRUE(parsed->findings[1].is_new);
  ASSERT_TRUE(parsed->findings[1].jump_target.has_value());
  EXPECT_EQ(parsed->findings[1].jump_target->kind, "overworld");
  EXPECT_EQ(parsed->findings[1].jump_target->id, 136);
  EXPECT_EQ(parsed->findings[1].jump_target->x, 8);
  ASSERT_EQ(parsed->resolved_keys.size(), 1u);
  EXPECT_EQ(parsed->resolved_keys[0], "message_doctor.old");
}

TEST(OracleValidationViewModelTest, BuildDoctorArgsIncludesProfileAndBaseline) {
  DoctorOptions opts;
  opts.project_path = "Oracle.yazeproj";
  opts.profile = "fast";
  opts.mode = "base";
  opts.baseline_path = "baseline.json";
  auto args = BuildDoctorArgs(opts);
  EXPECT_THAT(args, ::testing::Contains("--project=Oracle.yazeproj"));
  EXPECT_THAT(args, ::testing::Contains("--profile=fast"));
  EXPECT_THAT(args, ::testing::Contains("--mode=base"));
  EXPECT_THAT(args, ::testing::Contains("--baseline=baseline.json"));
  EXPECT_EQ(BuildCliCommand("oracle-doctor", args).find("z3ed oracle-doctor"),
            0u);
}

TEST(OracleValidationViewModelTest, FiltersDoctorFindingsBySeverityAndSearch) {
  DoctorResult doctor;
  DoctorFinding f1;
  f1.id = "box_line_too_wide";
  f1.severity = "warning";
  f1.finding_key = "msg.wide.4";
  f1.message = "Line too wide in Zora message";
  f1.suite = "message-doctor";

  DoctorFinding f2;
  f2.id = "oob_exit";
  f2.severity = "error";
  f2.finding_key = "ow.oob.78";
  f2.message = "Exit points out of bounds";
  f2.location = "Overworld/exits.asm:42";
  f2.suite = "overworld";
  f2.is_new = true;

  doctor.findings = {f1, f2};
  doctor.new_findings = {f2};

  EXPECT_EQ(FilterDoctorFindings(doctor, {false, 0, ""}).size(), 2u);
  EXPECT_EQ(FilterDoctorFindings(doctor, {true, 0, ""}).size(), 1u);

  const auto errors_only = FilterDoctorFindings(doctor, {false, 1, ""});
  ASSERT_EQ(errors_only.size(), 1u);
  EXPECT_EQ(errors_only[0]->id, "oob_exit");

  const auto warnings_only = FilterDoctorFindings(doctor, {false, 2, ""});
  ASSERT_EQ(warnings_only.size(), 1u);
  EXPECT_EQ(warnings_only[0]->id, "box_line_too_wide");

  const auto search_zora = FilterDoctorFindings(doctor, {false, 0, "ZORA"});
  ASSERT_EQ(search_zora.size(), 1u);
  EXPECT_EQ(search_zora[0]->finding_key, "msg.wide.4");
}

TEST(OracleValidationViewModelTest, ParsesPreflightRoomIdHexAndDecimal) {
  EXPECT_EQ(ParsePreflightRoomId("0x25"), 0x25);
  EXPECT_EQ(ParsePreflightRoomId(" $27 "), 0x27);
  EXPECT_EQ(ParsePreflightRoomId("50"), 50);
  EXPECT_FALSE(ParsePreflightRoomId("-1").has_value());
  EXPECT_FALSE(ParsePreflightRoomId("invalid").has_value());
}

TEST(OracleValidationViewModelTest, ParsesExtendedDoctorJumpTargetFields) {
  const char* json = R"({
    "ok": false,
    "findings": [
      {"id": "sheet_warn", "severity": "warning", "message": "check gfx",
       "finding_key": "gfx.sheet.1", "suite": "assets",
       "jump_target": {"kind": "custom_gfx", "target": "minish_walls", "x": -1, "y": -1}}
    ]
  })";
  auto parsed = ParseDoctorOutput(json);
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  ASSERT_EQ(parsed->findings.size(), 1u);
  EXPECT_EQ(parsed->findings[0].suite, "assets");
  ASSERT_TRUE(parsed->findings[0].jump_target.has_value());
  EXPECT_EQ(parsed->findings[0].jump_target->kind, "custom_gfx");
  EXPECT_EQ(parsed->findings[0].jump_target->target, "minish_walls");
}

TEST(OracleWorkflowHelpersTest, ResolvesDungeonEntranceRoomFromManifest) {
  const std::filesystem::path code_root =
      test::UniqueTempPath("oracle_dungeon_entrance");
  const std::filesystem::path planning_dir =
      code_root / "Docs" / "Dev" / "Planning";
  std::error_code ec;
  std::filesystem::create_directories(planning_dir, ec);
  ASSERT_FALSE(ec);
  {
    std::ofstream out(planning_dir / "dungeons.json");
    ASSERT_TRUE(out.is_open());
    out << R"({"dungeons":[{"id":"D4","name":"Zora Temple","rooms":[{"id":"0x28","name":"Mid","type":"normal"},{"id":"0x27","name":"Lobby","type":"entrance"}]}]})";
  }

  core::HackManifest manifest;
  ASSERT_TRUE(manifest.LoadFromString(R"({"manifest_version": 2})").ok());
  ASSERT_TRUE(manifest.LoadProjectRegistry(code_root.string()).ok());
  EXPECT_EQ(ResolveDungeonEntranceRoom(4, &manifest, "D4 Zora Temple"), 0x27);
  EXPECT_FALSE(ResolveDungeonEntranceRoom(9, &manifest, "Unknown").has_value());

  std::filesystem::remove_all(code_root, ec);
}

TEST(OracleWorkflowHelpersTest, SyncControllerClearAndErrorHandling) {
  OracleProgressionSyncController sync;
  EXPECT_FALSE(sync.ImportSrmFile("").has_value());
  EXPECT_FALSE(
      sync.ImportSrmFile("/nonexistent/oracle_missing.srm").has_value());
  EXPECT_FALSE(sync.last_srm_error.empty());

  sync.ClearState();
  EXPECT_TRUE(sync.loaded_srm_path.empty());
  EXPECT_TRUE(sync.last_srm_error.empty());
  EXPECT_TRUE(sync.live_sync_error.empty());
}

TEST(OracleWorkflowHelpersTest, PanelsDefaultHoverDetailsToOff) {
  OracleValidationPanel validation;
  OracleMenuInspectorPanel menu;
  AnnotationOverlayPanel annotations;
  ProgressionDashboardPanel progression;
  StoryEventGraphPanel story;

  EXPECT_FALSE(validation.show_hover_details());
  EXPECT_FALSE(menu.show_hover_details());
  EXPECT_FALSE(annotations.show_hover_details());
  EXPECT_FALSE(progression.show_hover_details());
  EXPECT_FALSE(story.show_hover_details());
}

}  // namespace
}  // namespace yaze::editor::oracle_validation
