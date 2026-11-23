#include "zelda3/cutscene/attract_scene.h"

#include <algorithm>
#include <string>

#include <gtest/gtest.h>

#include "unit/zelda3/attract_scene_test_data.h"
#include "zelda3/cutscene/attract_scene_compile.h"
#include "zelda3/cutscene/attract_scene_import.h"

namespace yaze::zelda3 {
namespace {

AttractImportSources FixtureSources() {
  AttractImportSources sources;
  sources.cast_json = attract_test::kAttractTestCastJson;
  sources.royal_scenes_asm = attract_test::kAttractTestRoyalAsm;
  sources.attract_scenes_asm = attract_test::kAttractTestScenesAsm;
  return sources;
}

AttractSceneSet ImportFixture() {
  auto result = ImportAttractScenes(FixtureSources());
  EXPECT_TRUE(result.ok()) << result.status();
  return result.ok() ? result->set : AttractSceneSet{};
}

std::string ReplaceFirst(std::string text, const std::string& from,
                         const std::string& to) {
  const size_t at = text.find(from);
  EXPECT_NE(at, std::string::npos) << from;
  if (at != std::string::npos) {
    text.replace(at, from.size(), to);
  }
  return text;
}

int CountNotes(const AttractImportResult& result, AttractImportNoteKind kind) {
  return static_cast<int>(std::count_if(
      result.notes.begin(), result.notes.end(),
      [kind](const AttractImportNote& note) { return note.kind == kind; }));
}

bool HasNoteContaining(const AttractImportResult& result,
                       AttractImportNoteKind kind, const std::string& text) {
  return std::any_of(result.notes.begin(), result.notes.end(),
                     [&](const AttractImportNote& note) {
                       return note.kind == kind &&
                              note.text.find(text) != std::string::npos;
                     });
}

// --- Document ---------------------------------------------------------------

TEST(AttractSceneDocumentTest, ImportedSetSurvivesSerializeAndParse) {
  const AttractSceneSet set = ImportFixture();
  auto text = SerializeAttractScenes(set);
  ASSERT_TRUE(text.ok()) << text.status();

  auto parsed = ParseAttractScenes(*text);
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  EXPECT_EQ(*parsed, set);

  auto again = SerializeAttractScenes(*parsed);
  ASSERT_TRUE(again.ok()) << again.status();
  EXPECT_EQ(*again, *text);
}

TEST(AttractSceneDocumentTest, RejectsUnknownVersionAndUnknownKeys) {
  const AttractSceneSet set = ImportFixture();
  auto text = SerializeAttractScenes(set);
  ASSERT_TRUE(text.ok()) << text.status();

  auto newer = ParseAttractScenes(
      ReplaceFirst(*text, "\"version\": 1", "\"version\": 2"));
  EXPECT_FALSE(newer.ok());

  auto extra = ParseAttractScenes(
      ReplaceFirst(*text, "\"version\": 1", "\"version\": 1, \"zoom\": 3"));
  EXPECT_FALSE(extra.ok());
  EXPECT_NE(std::string(extra.status().message()).find("zoom"),
            std::string::npos)
      << extra.status();
}

TEST(AttractSceneDocumentTest, RejectsTrackForUnknownActor) {
  AttractSceneSet set = ImportFixture();
  ASSERT_FALSE(set.scenes.empty());
  ASSERT_FALSE(set.scenes[0].tracks.empty());
  set.scenes[0].tracks[0].actor = "nobody";
  auto text = SerializeAttractScenes(set);
  EXPECT_FALSE(text.ok());
}

// --- Importer ---------------------------------------------------------------

TEST(AttractSceneImportTest, ReadsCardTablesAndSpecialCasesAsData) {
  auto result = ImportAttractScenes(FixtureSources());
  ASSERT_TRUE(result.ok()) << result.status();
  const AttractSceneSet& set = result->set;

  EXPECT_EQ(set.name, "AttractRoyal");
  EXPECT_EQ(set.host, "attract");
  EXPECT_EQ(set.shadow_pose, "ground_shadow");
  EXPECT_EQ(set.actor_window_vram, 0x5000);
  EXPECT_EQ(set.poses.size(), 7u);
  ASSERT_EQ(set.scenes.size(), 3u);

  const AttractScene& audience = set.scenes[0];
  EXPECT_EQ(audience.id, "audience");
  EXPECT_EQ(audience.scene_index, 2);
  EXPECT_EQ(audience.entrance, 0x74);
  EXPECT_EQ(audience.room, 0x51);
  EXPECT_EQ(audience.camera_x, 0x80);
  EXPECT_EQ(audience.camera_y, 0x40);
  EXPECT_EQ(audience.frames, 0x0260);
  EXPECT_EQ(audience.message, 0x01C1);
  EXPECT_FALSE(audience.graphics.main_group.has_value());
  EXPECT_EQ(audience.graphics.spriteset, 0x0C);
  EXPECT_EQ(audience.graphics.common_sprite_sheet, 0x0A);
  EXPECT_EQ(audience.graphics.sprite_palettes[0], 0x00);
  EXPECT_EQ(audience.graphics.sprite_palettes[1], 0x0E);
  EXPECT_EQ(audience.graphics.sprite_palettes[2], 0x03);
  EXPECT_EQ(audience.graphics.actor_window_bytes, 0x2000);
  EXPECT_TRUE(audience.graphics.palette_edits.empty());

  // CMP.b #$03 special case: forced main graphics group.
  const AttractScene& visit = set.scenes[1];
  EXPECT_EQ(visit.scene_index, 3);
  EXPECT_EQ(visit.entrance, 0x04);
  EXPECT_EQ(visit.room, 0x61);
  EXPECT_EQ(visit.camera_y, 0x50);
  EXPECT_EQ(visit.frames, 0x02AC);
  ASSERT_TRUE(visit.graphics.main_group.has_value());
  EXPECT_EQ(*visit.graphics.main_group, 0x02);

  // CMP.b #$04 special cases: palette edits and the short actor window.
  const AttractScene& empty = set.scenes[2];
  EXPECT_EQ(empty.scene_index, 4);
  EXPECT_EQ(empty.frames, 0x0478);
  EXPECT_EQ(empty.message, 0x01C3);
  EXPECT_EQ(empty.graphics.actor_window_bytes, 0x1800);
  ASSERT_EQ(empty.graphics.palette_edits.size(), 7u);
  int red_count = 0;
  for (const AttractPaletteEdit& edit : empty.graphics.palette_edits) {
    EXPECT_GE(edit.cgram, 0xE1);
    EXPECT_LE(edit.cgram, 0xE7);
    if (edit.cgram == 0xE2) {
      EXPECT_EQ(edit.color, 0x0016);
      ++red_count;
    } else {
      EXPECT_EQ(edit.color, 0x0000);
    }
  }
  EXPECT_EQ(red_count, 1);
}

TEST(AttractSceneImportTest, ConvertsTimerValuesToElapsedFrames) {
  const AttractSceneSet set = ImportFixture();
  ASSERT_EQ(set.scenes.size(), 3u);
  const AttractScene& audience = set.scenes[0];
  ASSERT_EQ(audience.actors.size(), 3u);
  EXPECT_EQ(audience.actors[0].id, "king");
  EXPECT_FALSE(audience.actors[0].shadow);
  EXPECT_TRUE(audience.actors[1].shadow);
  EXPECT_EQ(audience.actors[2].id, "soldier_left");
  EXPECT_EQ(audience.actors[2].pose, "guard_north_0");
  // Actor positions stay in room coordinates; the compiler subtracts the
  // camera.
  EXPECT_EQ(audience.actors[2].x, 240);
  EXPECT_EQ(audience.actors[2].y, 232);

  ASSERT_EQ(audience.tracks.size(), 4u);
  EXPECT_TRUE(audience.tracks[0].always);
  EXPECT_EQ(audience.tracks[0].dy, -24);

  // t_start $01A0, t_end $00C0 on a 608-frame card.
  const AttractTrack& walk = audience.tracks[1];
  EXPECT_FALSE(walk.always);
  EXPECT_EQ(walk.start, 0x0260 - 0x01A0);
  EXPECT_EQ(walk.end, 0x0260 - 0x00C0);
  EXPECT_EQ(walk.dy, 56);
  EXPECT_EQ(walk.pose, "guard_south_0");
  EXPECT_EQ(walk.flags, kAttractTrackPoseOnStart);
  ASSERT_TRUE(walk.shift.has_value());
  EXPECT_EQ(*walk.shift, 2);

  // A track that began before the card: t_start $0287 is above the length.
  EXPECT_EQ(audience.tracks[3].start, 0x0260 - 0x0287);
  EXPECT_LT(audience.tracks[3].start, 0);
}

TEST(AttractSceneImportTest, ReportsWhatBecameDataAndWhatDidNot) {
  auto result = ImportAttractScenes(FixtureSources());
  ASSERT_TRUE(result.ok()) << result.status();
  EXPECT_EQ(CountNotes(*result, AttractImportNoteKind::kMismatch), 0);
  EXPECT_TRUE(
      HasNoteContaining(*result, AttractImportNoteKind::kFromCode, "$0AA1"));
  EXPECT_TRUE(HasNoteContaining(*result, AttractImportNoteKind::kFromCode,
                                "actor_window_bytes"));
  EXPECT_TRUE(
      HasNoteContaining(*result, AttractImportNoteKind::kFromCode, "king"));
  EXPECT_TRUE(HasNoteContaining(*result, AttractImportNoteKind::kNotImported,
                                "AttractStorybookFrames"));
  EXPECT_TRUE(HasNoteContaining(*result, AttractImportNoteKind::kNotImported,
                                "Narration text"));
  EXPECT_STREQ(AttractImportNoteKindName(AttractImportNoteKind::kNotImported),
               "not_imported");
}

TEST(AttractSceneImportTest, NamesTheMissingTable) {
  AttractImportSources sources = FixtureSources();
  sources.royal_scenes_asm =
      ReplaceFirst(sources.royal_scenes_asm, "  .frames\n", "  .frame_list\n");
  auto result = ImportAttractScenes(sources);
  ASSERT_FALSE(result.ok());
  EXPECT_NE(std::string(result.status().message()).find("card length"),
            std::string::npos)
      << result.status();
}

TEST(AttractSceneImportTest, FailsWhenCardCountAndCastDisagree) {
  AttractImportSources sources = FixtureSources();
  sources.royal_scenes_asm =
      ReplaceFirst(sources.royal_scenes_asm, "db $74, $04, $74", "db $74, $04");
  auto result = ImportAttractScenes(sources);
  EXPECT_FALSE(result.ok());
}

// --- Generator and timing math ----------------------------------------------

TEST(AttractSceneCompileTest, PoseTablesMatchThePythonGenerator) {
  const AttractSceneSet set = ImportFixture();
  auto text = GenerateAttractPoseTables(set);
  ASSERT_TRUE(text.ok()) << text.status();
  EXPECT_EQ(*text, std::string(attract_test::kAttractTestExpectedPoses));
}

TEST(AttractSceneCompileTest, SerializedDocumentGeneratesTheSameTables) {
  const AttractSceneSet set = ImportFixture();
  auto json = SerializeAttractScenes(set);
  ASSERT_TRUE(json.ok()) << json.status();
  auto parsed = ParseAttractScenes(*json);
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  auto text = GenerateAttractPoseTables(*parsed);
  ASSERT_TRUE(text.ok()) << text.status();
  EXPECT_EQ(*text, std::string(attract_test::kAttractTestExpectedPoses));
}

TEST(AttractSceneCompileTest, ChoosesTheShiftThePythonGeneratorChooses) {
  // Distance times a power of two equals the duration: stepped motion.
  EXPECT_EQ(ChooseAttractTrackShift(0x0100, 0x00C0, -64, 0), 0);
  EXPECT_EQ(ChooseAttractTrackShift(0x01A0, 0x00C0, 0, 56), 2);
  EXPECT_EQ(ChooseAttractTrackShift(0x0287, 0x0247, 0, -8), 3);
  // No power of two fits, or the move is diagonal: linear.
  EXPECT_EQ(ChooseAttractTrackShift(0x0200, 0x01D0, 20, -7), 0xFF);
  EXPECT_EQ(ChooseAttractTrackShift(0x0200, 0x01D0, 20, 0), 0xFF);
  // Nothing to interpolate.
  EXPECT_EQ(ChooseAttractTrackShift(0x0080, 0x0080, 0, 0), 0);
  EXPECT_EQ(ChooseAttractTrackShift(0x0200, 0x01D0, 0, 0), 0);
}

TEST(AttractSceneCompileTest, CompilesRecordsFrontToBackThenShadows) {
  const AttractSceneSet set = ImportFixture();
  auto compiled = CompileAttractScene(set, set.scenes[0]);
  ASSERT_TRUE(compiled.ok()) << compiled.status();

  // Highest Y first, then one shadow per actor that has one (not the king).
  ASSERT_EQ(compiled->records.size(), 5u);
  EXPECT_EQ(compiled->records[0].actor, 2);  // soldier_left, y 168
  EXPECT_EQ(compiled->records[1].actor, 1);  // farore, y 100
  EXPECT_EQ(compiled->records[2].actor, 0);  // king, y 64
  EXPECT_TRUE(compiled->records[3].is_shadow);
  EXPECT_EQ(compiled->records[3].actor, 2);
  EXPECT_TRUE(compiled->records[4].is_shadow);
  EXPECT_EQ(compiled->actor_record[0], 2);
  EXPECT_EQ(compiled->actor_shadow_record[0], -1);
  EXPECT_EQ(compiled->actor_shadow_record[2], 3);

  // The walk row: record, timer start, timer end, dx, dy, pose, flags, shift.
  ASSERT_EQ(compiled->rows.size(), 8u);
  const std::array<uint8_t, 10> walk = {0x00, 0xA0, 0x01, 0xC0, 0x00,
                                        0x00, 0x38, 0x03, 0x01, 0x02};
  EXPECT_EQ(compiled->rows[2].bytes, walk);
  EXPECT_EQ(compiled->rows[2].track, 1);
  // Its shadow row moves the same way and never changes pose.
  EXPECT_EQ(compiled->rows[3].bytes[0], 0x03);
  EXPECT_EQ(compiled->rows[3].bytes[7], 0xFF);
}

TEST(AttractSceneCompileTest, RejectsWhatTheEngineCannotShow) {
  AttractSceneSet set = ImportFixture();

  AttractScene outside = set.scenes[0];
  outside.actors[1].x = outside.camera_x + kAttractViewportWidth;
  EXPECT_FALSE(CompileAttractScene(set, outside).ok());

  AttractScene backwards = set.scenes[0];
  backwards.tracks[1].end = backwards.tracks[1].start - 1;
  EXPECT_FALSE(CompileAttractScene(set, backwards).ok());

  AttractScene late = set.scenes[0];
  late.tracks[1].end = late.frames + 1;
  EXPECT_FALSE(CompileAttractScene(set, late).ok());

  AttractScene king_shadow = set.scenes[0];
  AttractTrack track;
  track.actor = "king";
  track.start = 10;
  track.end = 20;
  track.dx = 4;
  track.shadow = true;
  king_shadow.tracks.push_back(track);
  auto status = CompileAttractScene(set, king_shadow);
  ASSERT_FALSE(status.ok());
  EXPECT_NE(std::string(status.status().message()).find("king"),
            std::string::npos)
      << status.status();
}

TEST(AttractSceneCompileTest, CardTableHoldsTheFormerSpecialCases) {
  const AttractSceneSet set = ImportFixture();
  auto text = GenerateAttractCardTable(set);
  ASSERT_TRUE(text.ok()) << text.status();
  const auto has = [&](const std::string& needle) {
    return text->find(needle) != std::string::npos;
  };
  EXPECT_TRUE(has("!AttractRoyal_CardFirstScene = $02"));
  EXPECT_TRUE(has("!AttractRoyal_CardCount = $03"));
  EXPECT_TRUE(
      has("AttractRoyal_CardEntrance: ; dungeon entrance ID\n"
          "  db $74,$04,$74"));
  EXPECT_TRUE(has("  db $FF,$02,$FF"));
  EXPECT_TRUE(has("  db $20,$20,$18"));
  EXPECT_TRUE(has("  dw $0040,$0050,$0040"));
  EXPECT_TRUE(has("  dw $0260,$02AC,$0478"));
  EXPECT_TRUE(has("  dw $01C1,$01C2,$01C3"));
  EXPECT_TRUE(has("AttractRoyal_PaletteEdits_audience:\n  dw $FFFF"));
  EXPECT_TRUE(has("$01C4,$0016,$FFFF"));

  AttractSceneSet gap = set;
  gap.scenes[2].scene_index = 7;
  EXPECT_FALSE(GenerateAttractCardTable(gap).ok());
}

// --- Evaluator (what the preview shows) -------------------------------------

struct Evaluated {
  AttractCompiledScene compiled;
  std::vector<AttractRecordState> states;
};

Evaluated EvaluateAt(const AttractSceneSet& set, int scene, int frame) {
  Evaluated out;
  auto compiled = CompileAttractScene(set, set.scenes[scene]);
  EXPECT_TRUE(compiled.ok()) << compiled.status();
  if (!compiled.ok()) {
    return out;
  }
  out.compiled = *compiled;
  out.states = EvaluateAttractScene(
      out.compiled, AttractTimerForFrame(set.scenes[scene], frame));
  return out;
}

TEST(AttractSceneEvaluateTest, TimerCountsDownFromTheCardLength) {
  const AttractSceneSet set = ImportFixture();
  EXPECT_EQ(AttractTimerForFrame(set.scenes[0], 0), 0x0260);
  EXPECT_EQ(AttractTimerForFrame(set.scenes[0], 192), 0x01A0);
  EXPECT_EQ(AttractTimerForFrame(set.scenes[0], 0x0260), 0);
  EXPECT_EQ(AttractTimerForFrame(set.scenes[0], -5), 0x0260);
  EXPECT_EQ(AttractTimerForFrame(set.scenes[0], 9999), 0);
}

TEST(AttractSceneEvaluateTest, SteppedWalkMovesOnePixelEveryFourFrames) {
  const AttractSceneSet set = ImportFixture();
  const int guard_north = FindAttractPose(set, "guard_north_0");
  const int guard_south = FindAttractPose(set, "guard_south_0");
  ASSERT_GE(guard_north, 0);
  ASSERT_GE(guard_south, 0);

  // Before the walk: only the always row applies (168 - 24).
  Evaluated before = EvaluateAt(set, 0, 0);
  ASSERT_EQ(before.states.size(), 5u);
  EXPECT_EQ(before.states[0].x, 112);
  EXPECT_EQ(before.states[0].y, 144);
  EXPECT_EQ(before.states[0].pose, guard_north);
  EXPECT_FALSE(before.states[0].hidden);

  // 40 frames in at shift 2: 10 pixels, and the pose changed at the start.
  Evaluated during = EvaluateAt(set, 0, 192 + 40);
  EXPECT_EQ(during.states[0].y, 154);
  EXPECT_EQ(during.states[0].pose, guard_south);
  // The shadow follows but keeps its own pose.
  EXPECT_EQ(during.states[3].y, 154);
  EXPECT_EQ(during.states[3].pose, FindAttractPose(set, "ground_shadow"));

  // The step is clamped to the distance, then the end offset holds.
  Evaluated capped = EvaluateAt(set, 0, 192 + 230);
  EXPECT_EQ(capped.states[0].y, 200);
  Evaluated after = EvaluateAt(set, 0, 500);
  EXPECT_EQ(after.states[0].y, 200);
  EXPECT_EQ(after.states[0].pose, guard_south);
}

TEST(AttractSceneEvaluateTest,
     TrackThatBeganBeforeTheCardIsPartWayAtFrameZero) {
  const AttractSceneSet set = ImportFixture();
  // farore: 100 + 8 (always), then -8 at shift 3 starting 39 frames early.
  Evaluated start = EvaluateAt(set, 0, 0);
  EXPECT_EQ(start.states[1].y, 108 - (39 >> 3));
  Evaluated done = EvaluateAt(set, 0, 25);
  EXPECT_EQ(done.states[1].y, 100);
}

TEST(AttractSceneEvaluateTest, LinearMoveScalesBothAxes) {
  const AttractSceneSet set = ImportFixture();
  // visit farore: starts at (172, 120); dx 20, dy -7 over frames 172-220.
  Evaluated half = EvaluateAt(set, 1, 196);
  ASSERT_EQ(half.states.size(), 4u);
  EXPECT_EQ(half.states[1].x, 172 + 10);
  EXPECT_EQ(half.states[1].y, 120 - 3);
  EXPECT_EQ(half.states[1].flip, 0);

  // After every track: both moves applied, and the flip only on the actor.
  Evaluated end = EvaluateAt(set, 1, 600);
  EXPECT_EQ(end.states[1].x, 172 + 20 - 64);
  EXPECT_EQ(end.states[1].y, 120 - 7);
  EXPECT_EQ(end.states[1].flip, 0x40);
  EXPECT_EQ(end.states[3].x, 172 + 20 - 64);
  EXPECT_EQ(end.states[3].flip, 0);
}

TEST(AttractSceneEvaluateTest, BlinkInHidesUntilItStartsThenFlickers) {
  const AttractSceneSet set = ImportFixture();
  const int silhouette = FindAttractPose(set, "kydrog_silhouette");
  const int idle = FindAttractPose(set, "kydrog_idle");

  // empty: kydrog is record 1, its shadow record 3. 1144-frame card.
  Evaluated before = EvaluateAt(set, 2, 0);
  ASSERT_EQ(before.states.size(), 4u);
  EXPECT_TRUE(before.states[1].hidden);
  EXPECT_TRUE(before.states[3].hidden);

  // In progress: hidden while timer bit 1 is set.
  Evaluated shown = EvaluateAt(set, 2, 0x0478 - 424);
  EXPECT_FALSE(shown.states[1].hidden);
  Evaluated flicker = EvaluateAt(set, 2, 0x0478 - 426);
  EXPECT_TRUE(flicker.states[1].hidden);

  Evaluated after = EvaluateAt(set, 2, 0x0478 - 0x018F);
  EXPECT_FALSE(after.states[1].hidden);
  EXPECT_EQ(after.states[1].pose, silhouette);

  // Zero-length pose change at timer $0110.
  Evaluated swapped = EvaluateAt(set, 2, 0x0478 - 0x0110);
  EXPECT_EQ(swapped.states[1].pose, idle);
}

TEST(AttractSceneEvaluateTest, BlinkOutFlickersThenStaysHidden) {
  const AttractSceneSet set = ImportFixture();
  // empty: knight is record 0; blink_out from timer $0330 to $0300.
  Evaluated before = EvaluateAt(set, 2, 0x0478 - 0x0340);
  EXPECT_FALSE(before.states[0].hidden);
  Evaluated off = EvaluateAt(set, 2, 0x0478 - 800);
  EXPECT_TRUE(off.states[0].hidden);
  Evaluated on = EvaluateAt(set, 2, 0x0478 - 802);
  EXPECT_FALSE(on.states[0].hidden);
  Evaluated gone = EvaluateAt(set, 2, 0x0478 - 0x0300);
  EXPECT_TRUE(gone.states[0].hidden);
  EXPECT_TRUE(gone.states[2].hidden);
}

TEST(AttractSceneEvaluateTest, OamListsFrontRecordFirstAndSkipsHidden) {
  const AttractSceneSet set = ImportFixture();
  Evaluated start = EvaluateAt(set, 0, 0);
  const auto oam = BuildAttractOam(set, start.compiled, start.states);
  // guard 7 + farore 2 + king 4 + two shadows.
  ASSERT_EQ(oam.size(), 15u);
  EXPECT_EQ(oam.front().record, 0);
  EXPECT_EQ(oam.back().record, 4);
  // The shadow is the common sheet (name table 0), palette 4, 16x16.
  EXPECT_EQ(oam.back().tile, 0x6C);
  EXPECT_EQ(oam.back().prop, 0x38);
  EXPECT_TRUE(oam.back().large);

  Evaluated hidden = EvaluateAt(set, 2, 0);
  const auto fewer = BuildAttractOam(set, hidden.compiled, hidden.states);
  // kydrog and its shadow are hidden: knight 7 + one shadow.
  EXPECT_EQ(fewer.size(), 8u);
  for (const AttractOamEntry& entry : fewer) {
    EXPECT_NE(entry.record, 1);
    EXPECT_NE(entry.record, 3);
  }
}

}  // namespace
}  // namespace yaze::zelda3
