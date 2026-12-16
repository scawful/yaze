#include "cli/handlers/game/gameplay_regression.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include <gmock/gmock.h>
#include <gtest/gtest.h>
#include <nlohmann/json.hpp>
#include "unique_temp_path.h"
#include "util/indexed_png.h"
#include "zelda3/playtest/gameplay_regression.h"

namespace yaze::cli {
namespace {
namespace fs = std::filesystem;
using Json = nlohmann::json;
using ::testing::HasSubstr;
using zelda3::playtest::CheckGameplaySuite;

// Private recordings are never copied into the tree. These synthetic samples
// exercise the same session, position, OAM and button formats.
class GameplayRegressionTest : public ::testing::Test {
 protected:
  const fs::path root = test::UniqueTempPath("gameplay-checks");
  const fs::path suite = root / "cases.json";
  const std::string sha = std::string(64, 'a');
  const Json pose = Json::parse(R"({
    "kind":"pose","name":"Rescue","run":"trial","actor":26,"slot":12,
    "area":118,"frame":3,"state":2,"subtype":0,
    "pieces":[{"index":14,"tile":268,"palette":6,"large":true}]
  })");
  const Json arrival = Json::parse(R"({
    "kind":"arrival","name":"Door","run":"trial","room":42,"slot":2,
    "actor":5,"placement":2,"subtype":0,"from":1,"to":3,
    "pieces":[{"index":17,"tile":264,"palette":4,"large":true}]
  })");
  const Json control = Json::parse(R"({
    "kind":"control","name":"Contact","run":"trial","baseline":"old",
    "room":253,"from":2,"to":4
  })");

  void SetUp() override {
    for (const std::string path : {"old", "trial"}) {
      fs::create_directories(root / path);
      std::ofstream(root / path / "audit.txt")
          << path << " loaded ROM " << sha << '\n';
      std::ofstream(root / path / "native.inputs.jsonl")
          << Json{{"event", "rom"},
                  {"runtime", path},
                  {"sha256", sha},
                  {"frame", 0}}
                 .dump()
          << '\n'
          << R"({"event":"command_exit","code":0})" << '\n';
      std::ofstream(root / path / "played.json")
          << R"({"schema":"oos.controller-tape.v1","entries":[["START",1],["RIGHT+B",3]]})";
      std::ofstream(root / path / "output.log") << "blank SRAM 8192\n";
      for (int f = 2; f <= 4; ++f) {
        SaveImage(path, f, 20);
        Oam(path, f);
      }
    }
  }

  void TearDown() override {
    std::error_code ec;
    fs::remove_all(root, ec);
  }

  void SaveImage(const std::string& path, int f, uint8_t intensity) {
    auto png = util::EncodeRgbaPng(
        256, 224, std::vector<uint8_t>(256 * 224 * 4, intensity));
    ASSERT_TRUE(png.ok());
    ASSERT_TRUE(util::WriteBinaryFile(
                    (root / path / (std::to_string(f) + ".png")).string(), *png)
                    .ok());
  }

  void Oam(const std::string& path, int f, int tile = 12, int y = 74,
           int index = 14, int palette = 6) {
    auto entry = Json{{"x", 140},       {"y", y},        {"index", index},
                      {"page", 1},      {"tile", tile},  {"palette", palette},
                      {"priority", 2},  {"large", true}, {"visible", true},
                      {"hflip", false}, {"vflip", false}};
    std::ofstream(root / path / (std::to_string(f) + ".json"))
        << Json::array({entry});
  }

  void Observe(const std::string& path, int f, int room = 253, int hp = 24,
               int actor_y = 74, int tick = -1, int facing = 2) {
    std::ofstream log(root / path / "output.log", std::ios::app);
    log << f << " m " << (room < 0 ? 9 : 7) << " 0 0x" << std::hex
        << std::max(room, 0) << std::dec << " 0x76 200 120 cam 60 46 hp " << hp
        << (tick >= 0 ? " tick " + std::to_string(tick) + " face " +
                            std::to_string(facing)
                      : " sword 1")
        << "\n";
    if (room == 42)
      log << "detail " << f
          << " keys 0 actors [(2, '0x5', 140, 74, 9, 8, 0, 0)]\n";
    else
      log << "detail " << f << " keys 0 actors [(12, '0x1a', 140, " << actor_y
          << ")]\n";
  }

  void Slots(bool cull = false, int skip = -1, const std::string& bits = "",
             int cx = 60, int load_subtype = 0, int prepared_subtype = 0,
             const std::string& away = "0x3a 7 0 58") {
    std::ofstream trace(root / "trial" / "pad.csv");
    trace << "frame room module submodule spriteRoom px py camX camY killedHex "
             "slots(slot,id,state,x,y,ai,off,defl,placement,subtype) indoors "
             "world\n"
             "1 0x2a 7 2 42 200 120 60 392 0000 [(2, '0x5', 8, 140, -272, 0, "
             "0, 6, 2, "
          << load_subtype << ")] 1 00\n";
    if (skip != 2)
      trace << "2 0x2a 14 2 42 200 120 60 392 0000 [(2, '0x5', "
            << (cull ? 0 : 9) << ", 140, -272, 0, 1, 0, 2, " << prepared_subtype
            << ")] 1 00\n";
    trace << "3 0x2a 7 0 42 200 120 60 46 0000 [(2, '0x5', 9, 140, 74, 0, 0, "
             "0, 2, 0)] 1 00\n";
    if (!bits.empty()) {
      if (!away.empty())
        trace << "4 " << away
              << " 200 120 60 46 0000 [(2, '0x66', 0, 20, 33, 0, 0, 0, 255, "
                 "0)] 1 00\n";
      trace << "5 0x2a 7 0 42 200 120 " << cx << " 46 " << bits
            << " [(2, '0x66', 0, 20, 33, 0, 0, 0, 255, 0)] 1 00\n";
      return;
    }
    Observe("trial", 3, 42);
    Oam("trial", 3, 8, 74, 17, 4);
  }

  void Write(const Json& check) {
    Json tracks = {{"trial", {{"path", "trial"}, {"sha256", sha}}},
                   {"old", {{"path", "old"}, {"sha256", sha}}}};
    std::ofstream(suite) << Json{{"schema", "yaze.gameplay-checks.v1"},
                                 {"recordings", tracks},
                                 {"checks", Json::array({check})}};
  }

  void Compare(bool drift = false) {
    for (int f = 2; f <= 4; ++f) {
      Observe("old", f);
      Observe("trial", f, 253, drift && f == 4 ? 22 : 24,
              drift && f >= 2 ? 73 : 74);
    }
    if (drift) {
      Oam("trial", 3, 12, 73);
      SaveImage("trial", 3, 21);
    }
    Write(control);
  }

  void State(int state) {
    std::ofstream(root / "trial" / "output.log", std::ios::app)
        << "states 3 [(12, '0x1a', " << state << ", 0)]\n";
  }
};

TEST_F(GameplayRegressionTest, SurvivesPausedArrivalWithVisibleOam) {
  Slots();
  Write(arrival);
  auto report = CheckGameplaySuite(suite.string());
  ASSERT_TRUE(report.ok()) << report.status();
  ASSERT_TRUE(report->passed()) << report->checks.front().summary;
  EXPECT_EQ(report->checks.front().frames_checked, 3);
}

TEST_F(GameplayRegressionTest, AcceptsPlacementMarkerOnlyOnLoad) {
  Slots(false, -1, "", 60, 4);
  auto check = arrival;
  check["load_subtype"] = 4;
  Write(check);
  auto report = CheckGameplaySuite(suite.string());
  ASSERT_TRUE(report.ok()) << report.status();
  EXPECT_TRUE(report->passed()) << report->checks.front().summary;
}

TEST_F(GameplayRegressionTest, RejectsPlacementMarkerAfterPrep) {
  Slots(false, -1, "", 60, 4, 4);
  auto check = arrival;
  check["load_subtype"] = 4;
  Write(check);
  auto report = CheckGameplaySuite(suite.string());
  ASSERT_TRUE(report.ok()) << report.status();
  EXPECT_EQ(report->checks.front().first_actor, 2)
      << report->checks.front().summary;
}

TEST_F(GameplayRegressionTest, RequiresDeclaredPlacementMarkerOnLoad) {
  Slots();
  auto check = arrival;
  check["load_subtype"] = 4;
  Write(check);
  auto report = CheckGameplaySuite(suite.string());
  ASSERT_TRUE(report.ok()) << report.status();
  EXPECT_EQ(report->checks.front().status, "incomplete");
  check["load_subtype"] = 256;
  Write(check);
  EXPECT_FALSE(CheckGameplaySuite(suite.string()).ok());
}

TEST_F(GameplayRegressionTest, ReturnRequiresDefeatedPlacementAndSameView) {
  Slots();
  auto check = arrival;
  check["return_frame"] = 5;
  check["killed_mask"] = 4;
  Write(check);
  SaveImage("trial", 5, 20);
  std::ofstream(root / "trial" / "played.json")
      << R"({"schema":"oos.controller-tape.v1","entries":[["START",1],["RIGHT+B",4]]})";
  std::ofstream(root / "trial" / "output.log", std::ios::app)
      << "5 m 7 0 0x2a 0x76 200 120 cam 60 46 hp 20\n"
         "detail 5 actors []\n";
  auto sample = [&](std::string bits, int cx,
                    const std::string& away = "0x3a 7 0 58") {
    Slots(false, -1, bits, cx, 0, 0, away);
    return CheckGameplaySuite(suite.string());
  };
  auto report = sample("0400", 60);
  ASSERT_TRUE(report.ok()) << report.status();
  EXPECT_TRUE(report->passed()) << report->checks[0].summary;
  EXPECT_EQ(report->checks[0].frames_checked, 5);
  EXPECT_EQ(report->checks[0].image, (root / "trial" / "5.png").string());
  EXPECT_EQ(report->checks[0].baseline_image,
            (root / "trial" / "3.png").string());
  report = sample("0004", 60);
  ASSERT_TRUE(report.ok());
  EXPECT_EQ(report->checks[0].first_actor, 5);
  report = sample("0400", 61);
  ASSERT_TRUE(report.ok());
  EXPECT_EQ(report->checks[0].status, "incomplete");
  // An absent sample, a walk back to the same spot, an unfinished scroll
  // and a stale actor list are all insufficient evidence of a return.
  for (const char* away : {"", "0x2a 7 0 42", "0x3a 7 2 58", "0x3a 7 0 42"}) {
    report = sample("0400", 60, away);
    ASSERT_TRUE(report.ok());
    EXPECT_EQ(report->checks[0].status, "incomplete") << away;
    EXPECT_THAT(report->checks[0].summary, HasSubstr("another room"));
  }
  check["killed_mask"] = 1;
  Write(check);
  EXPECT_FALSE(CheckGameplaySuite(suite.string()).ok());
}

TEST_F(GameplayRegressionTest, ReportsCullEvenIfTheSlotIsReused) {
  Slots(true);
  Write(arrival);
  auto report = CheckGameplaySuite(suite.string());
  ASSERT_TRUE(report.ok());
  EXPECT_FALSE(report->passed());
  EXPECT_EQ(report->checks[0].first_actor, 2);
  EXPECT_EQ(report->checks[0].status, "fail");
}

TEST_F(GameplayRegressionTest, MissingOffscreenSampleCannotPass) {
  Slots(false, 2);
  Write(arrival);
  auto report = CheckGameplaySuite(suite.string());
  ASSERT_TRUE(report.ok());
  EXPECT_EQ(report->checks[0].status, "incomplete");
}

TEST_F(GameplayRegressionTest, RescueRequiresTheActualState) {
  Observe("trial", 3, -1);
  Write(pose);
  auto report = CheckGameplaySuite(suite.string());
  ASSERT_TRUE(report.ok());
  EXPECT_EQ(report->checks[0].status, "incomplete");
  State(3);
  report = CheckGameplaySuite(suite.string());
  ASSERT_TRUE(report.ok());
  EXPECT_EQ(report->checks[0].status, "incomplete");
  EXPECT_THAT(report->checks[0].summary, HasSubstr("different state"));
}

TEST_F(GameplayRegressionTest, PoseCanPinPriorityAndFlips) {
  Observe("trial", 3, -1);
  State(2);
  auto p = pose;
  auto& piece = p["pieces"][0];
  piece["priority"] = 2;
  piece["hflip"] = false;
  piece["vflip"] = false;
  Write(p);
  auto report = CheckGameplaySuite(suite.string());
  ASSERT_TRUE(report.ok());
  EXPECT_TRUE(report->passed()) << report->checks[0].summary;
  piece["dx"] = 0;
  Write(p);
  EXPECT_FALSE(CheckGameplaySuite(suite.string()).ok());
  piece["dy"] = 1;
  Write(p);
  report = CheckGameplaySuite(suite.string());
  ASSERT_TRUE(report.ok());
  EXPECT_EQ(report->checks[0].status, "fail");
  piece["dy"] = 0;
  piece["priority"] = 3;
  Write(p);
  report = CheckGameplaySuite(suite.string());
  ASSERT_TRUE(report.ok());
  EXPECT_THAT(report->checks[0].summary,
              HasSubstr("priority expected 3, found 2"));
  piece["priority"] = 2;
  piece["hflip"] = true;
  Write(p);
  report = CheckGameplaySuite(suite.string());
  ASSERT_TRUE(report.ok());
  EXPECT_EQ(report->checks[0].status, "fail");
  piece["vflip"] = "yes";
  Write(p);
  EXPECT_FALSE(CheckGameplaySuite(suite.string()).ok());
}

TEST_F(GameplayRegressionTest, SnapshotPromptPrecedesOneNumberedFrame) {
  // The palette observer returns to the debugger before printing the
  // next controller observation. Keep the source log verbatim.
  const auto path = root / "trial" / "output.log";
  std::ofstream(path, std::ios::app)
      << "(Pdb) ('snapshot', 2, 'palette')\n(Pdb) ";
  Observe("trial", 3, -1);
  State(2);
  Write(pose);
  auto report = CheckGameplaySuite(suite.string());
  ASSERT_TRUE(report.ok());
  EXPECT_TRUE(report->passed()) << report->checks.front().summary;

  // A second, prefixed observation of the same frame must still be rejected.
  std::ofstream(path, std::ios::app)
      << "(Pdb) 3 m 9 0 0x20 0x76 200 120 cam 60 46 hp 24\n";
  report = CheckGameplaySuite(suite.string());
  ASSERT_TRUE(report.ok());
  EXPECT_EQ(report->checks[0].status, "incomplete");
  EXPECT_THAT(report->checks[0].summary, HasSubstr("repeated frame"));
}

TEST_F(GameplayRegressionTest, SnapshotPromptCannotSubstituteForBlankSram) {
  std::ofstream(root / "trial" / "output.log") << "(Pdb) blank SRAM 8192\n";
  Observe("trial", 3, -1);
  State(2);
  Write(pose);
  auto report = CheckGameplaySuite(suite.string());
  ASSERT_TRUE(report.ok());
  EXPECT_EQ(report->checks[0].status, "incomplete");
}

TEST_F(GameplayRegressionTest, CorrectPoseWrongBirdAndDetachedOam) {
  Observe("trial", 3, -1);
  State(2);
  Write(pose);
  auto report = CheckGameplaySuite(suite.string());
  ASSERT_TRUE(report.ok());
  EXPECT_TRUE(report->passed()) << report->checks.front().summary;
  Oam("trial", 3, 200, 74, 14, 4);
  report = CheckGameplaySuite(suite.string());
  ASSERT_TRUE(report.ok());
  EXPECT_EQ(report->checks[0].status, "fail");
  EXPECT_THAT(report->checks[0].summary, HasSubstr("$1C8"));
  Oam("trial", 3, 12, 120);
  report = CheckGameplaySuite(suite.string());
  ASSERT_TRUE(report.ok());
  EXPECT_EQ(report->checks[0].status, "fail");
}

TEST_F(GameplayRegressionTest, MessageNeedsEvidenceOfTheUnderlyingRoom) {
  auto message = [&](const std::string& track, const std::string& flag) {
    std::ofstream(root / track / "output.log")
        << "blank SRAM 8192\n2 m 14 1 0xfd 0x76 200 120 cam 60 46 hp 24 "
        << "tick 2 face 4" << flag << "\ndetail 2 actors []\n";
  };
  auto spec = control;
  spec["to"] = 2;
  Write(spec);
  message("old", " indoors 1");
  message("trial", " indoors 1");
  auto report = CheckGameplaySuite(suite.string());
  ASSERT_TRUE(report.ok());
  EXPECT_TRUE(report->passed()) << report->checks.front().summary;
  message("trial", "");
  report = CheckGameplaySuite(suite.string());
  ASSERT_TRUE(report.ok());
  EXPECT_EQ(report->checks.front().status, "incomplete");
  message("trial", " indoors 0");
  report = CheckGameplaySuite(suite.string());
  ASSERT_TRUE(report.ok());
  EXPECT_EQ(report->checks.front().first_scene, 2);
}

TEST_F(GameplayRegressionTest, SaveMenuIsDistinctFromTheLastMap) {
  auto menu = [&](const std::string& track, int step) {
    std::ofstream(root / track / "output.log")
        << "blank SRAM 8192\n2 m 18 " << step
        << " 0x20 0x76 200 120 cam 60 46 hp 0 tick 2 face 4 indoors 0\n"
        << "detail 2 actors []\n";
  };
  menu("old", 9);
  menu("trial", 9);
  auto spec = control;
  spec["to"] = 2;
  spec.erase("room");
  spec["area"] = 0x76;
  Write(spec);
  auto report = CheckGameplaySuite(suite.string());
  ASSERT_TRUE(report.ok());
  EXPECT_EQ(report->checks.front().status, "incomplete");
  spec.erase("area");
  spec["module"] = 18;
  spec["submodule"] = 9;
  Write(spec);
  report = CheckGameplaySuite(suite.string());
  ASSERT_TRUE(report.ok());
  EXPECT_TRUE(report->passed()) << report->checks.front().summary;
  menu("trial", 8);
  report = CheckGameplaySuite(suite.string());
  ASSERT_TRUE(report.ok());
  EXPECT_EQ(report->checks.front().first_scene, 2);
  menu("old", 8);
  report = CheckGameplaySuite(suite.string());
  ASSERT_TRUE(report.ok());
  EXPECT_EQ(report->checks.front().status, "incomplete");
}

TEST_F(GameplayRegressionTest, ModuleChecksCannotBypassGameplayScenes) {
  auto spec = control;
  spec["module"] = 18;
  spec["submodule"] = 9;
  Write(spec);
  EXPECT_FALSE(CheckGameplaySuite(suite.string()).ok());
  spec.erase("room");
  for (int module : {7, 9, 14, -1, 256}) {
    spec["module"] = module;
    Write(spec);
    EXPECT_FALSE(CheckGameplaySuite(suite.string()).ok());
  }
  spec["module"] = 18;
  spec["kind"] = "timeline";
  Write(spec);
  EXPECT_FALSE(CheckGameplaySuite(suite.string()).ok());
  spec["kind"] = "control";
  spec.erase("submodule");
  Write(spec);
  EXPECT_FALSE(CheckGameplaySuite(suite.string()).ok());
}

TEST_F(GameplayRegressionTest, TracksActorBeforeOamAndHit) {
  Compare(true);
  auto report = CheckGameplaySuite(suite.string());
  ASSERT_TRUE(report.ok());
  const auto& r = report->checks.front();
  EXPECT_EQ(r.status, "fail") << r.summary;
  EXPECT_EQ(r.first_actor, 2);
  EXPECT_EQ(r.first_oam, 3);
  EXPECT_EQ(r.first_pixels, 3);
  EXPECT_EQ(r.first_hp, 4);
  EXPECT_EQ(r.first_player, -1);
  EXPECT_EQ(r.first_camera, -1);
  EXPECT_EQ(r.frames_checked, 3);
  EXPECT_EQ(r.image, (root / "trial" / "3.png").string());
}

TEST_F(GameplayRegressionTest,
       RepackedControllerSpansAndEquivalentButtonsMatch) {
  Compare();
  std::ofstream(root / "trial" / "played.json")
      << R"({"schema":"oos.controller-tape.v1","entries":[["START",1],["B+RIGHT",1],["RIGHT+B",2]]})";
  auto report = CheckGameplaySuite(suite.string());
  ASSERT_TRUE(report.ok());
  EXPECT_TRUE(report->passed()) << report->checks[0].summary;
}

TEST_F(GameplayRegressionTest, FlagsLostUpdateWithoutPixelOrPositionChange) {
  for (int f = 2; f <= 4; ++f) {
    Observe("old", f, 253, 24, 74, f);
    Observe("trial", f, 253, 24, 74, f == 3 ? 2 : f, f == 4 ? 4 : 2);
  }
  Write(control);
  auto report = CheckGameplaySuite(suite.string());
  ASSERT_TRUE(report.ok());
  const auto& check = report->checks[0];
  EXPECT_EQ(check.status, "fail") << check.summary;
  EXPECT_EQ(check.first_tick, 3);
  EXPECT_EQ(check.first_player, 4);
  EXPECT_EQ(check.first_pixels, -1);
  EXPECT_EQ(check.first_oam, -1);
  ASSERT_EQ(check.previews.size(), 2);
  EXPECT_EQ(check.previews[0].label, "Tick");
  EXPECT_THAT(check.previews[0].detail, HasSubstr("counter 3 -> 2"));
  EXPECT_THAT(check.previews[1].detail, HasSubstr("Facing 2 -> 4"));
}

TEST_F(GameplayRegressionTest, TimelineFindsTimingDriftEvenWithoutImages) {
  auto timeline = control;
  timeline["kind"] = "timeline";
  Write(timeline);
  EXPECT_FALSE(CheckGameplaySuite(suite.string()).ok());
  timeline.erase("room");
  Write(timeline);
  for (const std::string path : {"old", "trial"}) {
    for (int f = 2; f <= 4; ++f) {
      Observe(path, f, f == 2 ? 253 : -1, 24, 74,
              path == "trial" && f == 3 ? 2 : f);
      std::ofstream(root / path / "output.log", std::ios::app)
          << "states " << f << " [[12,26,2,0]]\n";
    }
    fs::remove(root / path / "3.png");
    fs::remove(root / path / "3.json");
  }
  auto report = CheckGameplaySuite(suite.string());
  ASSERT_TRUE(report.ok()) << report.status();
  const auto& check = report->checks[0];
  EXPECT_EQ(check.status, "fail") << check.summary;
  EXPECT_EQ(check.first_tick, 3);
  EXPECT_EQ(check.first_scene, -1);
  EXPECT_EQ(check.frames_checked, 3);
  EXPECT_TRUE(check.image.empty());
  ASSERT_EQ(check.previews.size(), 1);
  EXPECT_TRUE(check.previews[0].image.empty());
  EXPECT_TRUE(check.previews[0].baseline_image.empty());
  timeline["from"] = 4;
  Write(timeline);
  report = CheckGameplaySuite(suite.string());
  ASSERT_TRUE(report.ok());
  EXPECT_TRUE(report->passed()) << report->checks[0].summary;
  EXPECT_THAT(report->checks[0].summary, HasSubstr("not compared"));
}

TEST_F(GameplayRegressionTest, TimelineRejectsMissingActorStates) {
  auto timeline = control;
  timeline["kind"] = "timeline";
  timeline.erase("room");
  Write(timeline);
  Observe("old", 2, 253, 24, 74, 2);
  Observe("trial", 2, 253, 24, 74, 2);
  auto report = CheckGameplaySuite(suite.string());
  ASSERT_TRUE(report.ok());
  EXPECT_EQ(report->checks[0].status, "incomplete");
  EXPECT_THAT(report->checks[0].summary, HasSubstr("actor states"));
}

TEST_F(GameplayRegressionTest, TimingCoverageMustMatchForWholeWindow) {
  for (int f = 2; f <= 4; ++f) {
    Observe("old", f, 253, 24, 74, f);
    Observe("trial", f, 253, 24, 74, f == 3 ? -1 : f);
  }
  Write(control);
  auto report = CheckGameplaySuite(suite.string());
  ASSERT_TRUE(report.ok());
  EXPECT_EQ(report->checks[0].status, "incomplete");
}

TEST_F(GameplayRegressionTest, ProjectAndCliShareOneLocalSuite) {
  Compare();
  const auto path = root / ".workspace" / "yaze" / "gameplay-checks.json";
  EXPECT_FALSE(CheckGameplaySuite(root.string()).ok());
  fs::create_directories(path.parent_path());
  auto doc = Json::parse(std::ifstream(suite));
  doc["recordings"]["old"]["path"] = "../../old";
  doc["recordings"]["trial"]["path"] = "../../trial";
  std::ofstream(path) << doc;
  for (const auto& source : {root, root / "project.yaze", path}) {
    auto report = CheckGameplaySuite(source.string());
    ASSERT_TRUE(report.ok()) << report.status();
    EXPECT_TRUE(report->passed()) << report->checks[0].summary;
  }
}

TEST_F(GameplayRegressionTest, DifferentInputBeforeWindowIsIncomparable) {
  Compare();
  std::ofstream(root / "trial" / "played.json")
      << R"({"schema":"oos.controller-tape.v1","entries":[["A",1],["RIGHT+B",3]]})";
  auto report = CheckGameplaySuite(suite.string());
  ASSERT_TRUE(report.ok());
  EXPECT_EQ(report->checks[0].status, "incomplete");
  EXPECT_THAT(report->checks[0].summary, HasSubstr("f1:"));
}

TEST_F(GameplayRegressionTest, RequiresPairedImagesAndOamAtEveryFrame) {
  Compare();
  std::ofstream(root / "trial" / "3.json") << "[1]";
  auto report = CheckGameplaySuite(suite.string());
  ASSERT_TRUE(report.ok());
  EXPECT_EQ(report->checks[0].status, "incomplete");
  Oam("trial", 3);
  std::ofstream(root / "old" / "2.png") << "truncated";
  report = CheckGameplaySuite(suite.string());
  ASSERT_TRUE(report.ok());
  EXPECT_EQ(report->checks[0].status, "incomplete");
}

TEST_F(GameplayRegressionTest, NoSelfComparisonOrMismatchedAudit) {
  auto same = control;
  same["baseline"] = "trial";
  Compare();
  Write(same);
  auto report = CheckGameplaySuite(suite.string());
  ASSERT_TRUE(report.ok());
  EXPECT_EQ(report->checks[0].status, "incomplete");
  Write(control);
  fs::copy_file(root / "trial" / "native.inputs.jsonl",
                root / "old" / "native.inputs.jsonl",
                fs::copy_options::overwrite_existing);
  std::ofstream(root / "old" / "audit.txt") << "trial loaded ROM " << sha;
  report = CheckGameplaySuite(suite.string());
  ASSERT_TRUE(report.ok());
  EXPECT_EQ(report->checks[0].status, "incomplete");
  EXPECT_THAT(report->checks[0].summary, HasSubstr("independent"));
  std::ofstream(root / "old" / "audit.txt") << "unrelated loaded ROM " << sha;
  report = CheckGameplaySuite(suite.string());
  ASSERT_TRUE(report.ok());
  EXPECT_EQ(report->checks[0].status, "incomplete");
}

TEST_F(GameplayRegressionTest, WrongHashOrExtraRuntimeEventsCannotPass) {
  Compare();
  std::ofstream(root / "old" / "native.inputs.jsonl")
      << Json{{"event", "rom"},
              {"runtime", "old"},
              {"sha256", std::string(64, 'f')},
              {"frame", 0}}
      << '\n'
      << R"({"event":"command_exit","code":0})" << '\n';
  auto report = CheckGameplaySuite(suite.string());
  ASSERT_TRUE(report.ok());
  EXPECT_EQ(report->checks[0].status, "incomplete");
  std::ofstream(root / "old" / "native.inputs.jsonl")
      << Json{{"event", "rom"},
              {"runtime", "old"},
              {"sha256", sha},
              {"frame", 0}}
      << '\n'
      << R"({"event":"write_wram"})" << '\n'
      << R"({"event":"command_exit","code":0})" << '\n';
  report = CheckGameplaySuite(suite.string());
  ASSERT_TRUE(report.ok());
  EXPECT_EQ(report->checks[0].status, "incomplete");
}

TEST_F(GameplayRegressionTest,
       RejectsAmbiguousNumericFieldsAndMisspelledOptions) {
  auto check = pose;
  check["stat"] = 2;
  Write(check);
  EXPECT_FALSE(CheckGameplaySuite(suite.string()).ok());
  check = pose;
  check["frame"] = -1;
  Write(check);
  EXPECT_FALSE(CheckGameplaySuite(suite.string()).ok());
  check = pose;
  check["pieces"][0]["tile"] = 512;
  Write(check);
  EXPECT_FALSE(CheckGameplaySuite(suite.string()).ok());
  check = pose;
  check["pieces"][0]["index"] = "14";
  Write(check);
  EXPECT_FALSE(CheckGameplaySuite(suite.string()).ok());
}

TEST_F(GameplayRegressionTest,
       NoRomCliReturnsStructuredFailureAndOptionalReport) {
  Compare(true);
  handlers::GameplayRegressionCommandHandler handler;
  EXPECT_FALSE(handler.RequiresRom());
  const std::string spec = "--suite=" + suite.string();
  std::string output;
  EXPECT_FALSE(handler.Run({spec, "--format=json"}, nullptr, &output).ok());
  auto doc = Json::parse(output);
  if (!doc.contains("checks"))
    doc = Json(doc.at("Gameplay checks"));
  EXPECT_FALSE(doc.at("passed").get<bool>());
  EXPECT_EQ(doc.at("checks").at(0).at("first_hp"), 4);
  EXPECT_EQ(doc.at("checks").at(0).at("previews").at(0).at("frame"), 2);
  EXPECT_TRUE(
      handler.Run({spec, "--report-only", "--format=text"}, nullptr, &output)
          .ok());
  EXPECT_THAT(output, HasSubstr("HP 24 -> 22"));
}

}  // namespace
}  // namespace yaze::cli
