#include "zelda3/cutscene/attract_scene_edit.h"

#include <algorithm>
#include <string>

#include <gtest/gtest.h>

#include "unit/zelda3/attract_scene_test_data.h"
#include "zelda3/cutscene/attract_scene_compile.h"
#include "zelda3/cutscene/attract_scene_import.h"

namespace yaze::zelda3 {
namespace {

// Scene 0 of the fixture is "audience": room $51, camera (128, 64), 608
// frames, actors king, farore and soldier_left.
constexpr int kAudience = 0;

AttractSceneSet ImportFixture() {
  AttractImportSources sources;
  sources.cast_json = attract_test::kAttractTestCastJson;
  sources.royal_scenes_asm = attract_test::kAttractTestRoyalAsm;
  sources.attract_scenes_asm = attract_test::kAttractTestScenesAsm;
  auto result = ImportAttractScenes(sources);
  EXPECT_TRUE(result.ok()) << result.status();
  return result.ok() ? result->set : AttractSceneSet{};
}

int TracksNaming(const AttractScene& scene, const std::string& actor) {
  return static_cast<int>(std::count_if(
      scene.tracks.begin(), scene.tracks.end(),
      [&](const AttractTrack& track) { return track.actor == actor; }));
}

AttractActorPosition At(const AttractSceneDocument& doc,
                        const std::string& actor, int frame) {
  auto position = AttractActorPositionAt(doc.set(), doc.set().scenes[kAudience],
                                         actor, frame);
  EXPECT_TRUE(position.ok()) << position.status();
  return position.ok() ? *position : AttractActorPosition{};
}

// A new actor with no tracks, so each move test starts from a still actor.
std::string AddStillActor(AttractSceneDocument& doc) {
  auto id = doc.AddActor(kAudience, "guard_south_0", 200, 150);
  EXPECT_TRUE(id.ok()) << id.status();
  return id.ok() ? *id : std::string();
}

AttractMoveRequest Move(const std::string& actor, AttractMoveKind kind,
                        int start, int duration) {
  AttractMoveRequest request;
  request.actor = actor;
  request.kind = kind;
  request.start = start;
  request.duration = duration;
  return request;
}

// --- History ----------------------------------------------------------------

TEST(AttractSceneEditTest, EachEditIsOneUndoStep) {
  const AttractSceneSet original = ImportFixture();
  AttractSceneDocument doc(original);
  EXPECT_FALSE(doc.CanUndo());

  ASSERT_TRUE(doc.MoveActor(kAudience, "farore", 250, 170).ok());
  EXPECT_EQ(doc.undo_depth(), 1);
  EXPECT_EQ(doc.UndoLabel(), "Move farore");
  ASSERT_TRUE(doc.SetCamera(kAudience, 120, 60).ok());
  EXPECT_EQ(doc.undo_depth(), 2);
  const AttractSceneSet edited = doc.set();

  ASSERT_TRUE(doc.Undo());
  EXPECT_EQ(doc.set().scenes[kAudience].camera_x, original.scenes[0].camera_x);
  EXPECT_EQ(doc.set().scenes[kAudience].actors[1].x, 250);
  ASSERT_TRUE(doc.Undo());
  EXPECT_EQ(doc.set(), original);
  EXPECT_FALSE(doc.Undo());

  EXPECT_EQ(doc.RedoLabel(), "Move farore");
  ASSERT_TRUE(doc.Redo());
  ASSERT_TRUE(doc.Redo());
  EXPECT_EQ(doc.set(), edited);
  EXPECT_FALSE(doc.Redo());

  // A new edit after an undo drops the redo branch.
  ASSERT_TRUE(doc.Undo());
  ASSERT_TRUE(doc.SetLength(kAudience, 700).ok());
  EXPECT_FALSE(doc.CanRedo());
}

TEST(AttractSceneEditTest, AnEditThatChangesNothingRecordsNoStep) {
  AttractSceneDocument doc(ImportFixture());
  const AttractActor farore = doc.set().scenes[kAudience].actors[1];
  ASSERT_TRUE(doc.MoveActor(kAudience, "farore", farore.x, farore.y).ok());
  EXPECT_EQ(doc.undo_depth(), 0);
  EXPECT_FALSE(doc.dirty());
}

TEST(AttractSceneEditTest, AFailedEditChangesNothing) {
  const AttractSceneSet original = ImportFixture();
  AttractSceneDocument doc(original);

  EXPECT_FALSE(doc.MoveActor(kAudience, "nobody", 1, 1).ok());
  EXPECT_FALSE(doc.MoveActor(99, "farore", 1, 1).ok());
  EXPECT_FALSE(doc.SetCamera(kAudience, 300, 0).ok());
  EXPECT_FALSE(doc.SetCamera(kAudience, 0, 289).ok());
  EXPECT_FALSE(doc.SetLength(kAudience, 0).ok());
  EXPECT_FALSE(doc.SetRoom(kAudience, 0x100, 0x51).ok());
  EXPECT_FALSE(doc.AddActor(kAudience, "no_such_pose", 200, 150).ok());
  EXPECT_FALSE(doc.SetActorPose(kAudience, "farore", "no_such_pose").ok());
  EXPECT_FALSE(doc.RemoveActor(kAudience, "nobody").ok());
  EXPECT_FALSE(doc.RemoveTrack(kAudience, 99).ok());

  EXPECT_EQ(doc.set(), original);
  EXPECT_EQ(doc.undo_depth(), 0);
  EXPECT_FALSE(doc.dirty());
}

TEST(AttractSceneEditTest, DirtyFollowsTheSavedState) {
  AttractSceneDocument doc(ImportFixture());
  EXPECT_FALSE(doc.dirty());
  ASSERT_TRUE(doc.SetRoom(kAudience, 0x04, 0x61).ok());
  EXPECT_TRUE(doc.dirty());
  doc.MarkSaved();
  EXPECT_FALSE(doc.dirty());
  ASSERT_TRUE(doc.Undo());
  EXPECT_TRUE(doc.dirty());
  ASSERT_TRUE(doc.Redo());
  EXPECT_FALSE(doc.dirty());
}

// --- Actors -----------------------------------------------------------------

TEST(AttractSceneEditTest, AddActorNamesItAfterItsPose) {
  AttractSceneDocument doc(ImportFixture());
  auto first = doc.AddActor(kAudience, "guard_south_0", 200, 150);
  ASSERT_TRUE(first.ok()) << first.status();
  EXPECT_EQ(*first, "guard_south_0");
  auto second = doc.AddActor(kAudience, "farore", 210, 150);
  ASSERT_TRUE(second.ok()) << second.status();
  EXPECT_EQ(*second, "farore_2");
  auto third = doc.AddActor(kAudience, "farore", 220, 150);
  ASSERT_TRUE(third.ok()) << third.status();
  EXPECT_EQ(*third, "farore_3");
  EXPECT_EQ(doc.undo_depth(), 3);

  const AttractScene& scene = doc.set().scenes[kAudience];
  const int index = FindAttractActor(scene, "farore_3");
  ASSERT_GE(index, 0);
  EXPECT_EQ(scene.actors[index].pose, "farore");
  EXPECT_EQ(scene.actors[index].x, 220);
  EXPECT_TRUE(scene.actors[index].shadow);

  // The shadow pose is drawn with an actor, never placed on its own.
  ASSERT_FALSE(doc.set().shadow_pose.empty());
  EXPECT_FALSE(doc.AddActor(kAudience, doc.set().shadow_pose, 200, 150).ok());
}

TEST(AttractSceneEditTest, RemoveActorTakesItsTracksInOneStep) {
  AttractSceneDocument doc(ImportFixture());
  const AttractScene before = doc.set().scenes[kAudience];
  const int soldier_tracks = TracksNaming(before, "soldier_left");
  ASSERT_GT(soldier_tracks, 0);

  ASSERT_TRUE(doc.RemoveActor(kAudience, "soldier_left").ok());
  const AttractScene& after = doc.set().scenes[kAudience];
  EXPECT_EQ(FindAttractActor(after, "soldier_left"), -1);
  EXPECT_EQ(TracksNaming(after, "soldier_left"), 0);
  EXPECT_EQ(after.tracks.size(), before.tracks.size() - soldier_tracks);
  EXPECT_EQ(doc.undo_depth(), 1);

  ASSERT_TRUE(doc.Undo());
  EXPECT_EQ(doc.set().scenes[kAudience], before);
}

// --- Moves ------------------------------------------------------------------

TEST(AttractSceneEditTest, WalkEndsOnTheTarget) {
  AttractSceneDocument doc(ImportFixture());
  const std::string actor = AddStillActor(doc);

  AttractMoveRequest walk = Move(actor, AttractMoveKind::kWalk, 100, 64);
  walk.target_x = 232;
  walk.target_y = 150;
  auto index = doc.AddMove(kAudience, walk);
  ASSERT_TRUE(index.ok()) << index.status();
  const AttractTrack& track = doc.set().scenes[kAudience].tracks[*index];
  EXPECT_EQ(track.start, 100);
  EXPECT_EQ(track.end, 164);
  EXPECT_EQ(track.dx, 32);
  EXPECT_EQ(track.dy, 0);
  EXPECT_EQ(ClassifyAttractTrack(track), AttractMoveKind::kWalk);

  EXPECT_EQ(At(doc, actor, 100).x, 200);
  EXPECT_EQ(At(doc, actor, 132).x, 216);
  EXPECT_EQ(At(doc, actor, 164).x, 232);
  EXPECT_EQ(At(doc, actor, 600).x, 232);

  // A second walk is measured from where the first one left the actor.
  AttractMoveRequest down = Move(actor, AttractMoveKind::kWalk, 200, 32);
  down.target_x = 232;
  down.target_y = 182;
  auto second = doc.AddMove(kAudience, down);
  ASSERT_TRUE(second.ok()) << second.status();
  EXPECT_EQ(doc.set().scenes[kAudience].tracks[*second].dx, 0);
  EXPECT_EQ(doc.set().scenes[kAudience].tracks[*second].dy, 32);
  EXPECT_EQ(At(doc, actor, 232).x, 232);
  EXPECT_EQ(At(doc, actor, 232).y, 182);
}

TEST(AttractSceneEditTest, WalkRejectsWhatOneTrackCannotHold) {
  AttractSceneDocument doc(ImportFixture());
  const std::string actor = AddStillActor(doc);
  const AttractSceneSet before = doc.set();

  AttractMoveRequest far = Move(actor, AttractMoveKind::kWalk, 100, 64);
  far.target_x = 200 + 128;
  far.target_y = 150;
  auto too_long = doc.AddMove(kAudience, far);
  ASSERT_FALSE(too_long.ok());
  EXPECT_NE(std::string(too_long.status().message()).find("too long"),
            std::string::npos)
      << too_long.status();

  AttractMoveRequest nowhere = Move(actor, AttractMoveKind::kWalk, 100, 64);
  nowhere.target_x = 200;
  nowhere.target_y = 150;
  EXPECT_FALSE(doc.AddMove(kAudience, nowhere).ok());

  AttractMoveRequest instant = Move(actor, AttractMoveKind::kWalk, 100, 0);
  instant.target_x = 210;
  instant.target_y = 150;
  EXPECT_FALSE(doc.AddMove(kAudience, instant).ok());

  AttractMoveRequest late = Move(actor, AttractMoveKind::kWalk, 600, 64);
  late.target_x = 210;
  late.target_y = 150;
  EXPECT_FALSE(doc.AddMove(kAudience, late).ok());

  EXPECT_EQ(doc.set(), before);
}

TEST(AttractSceneEditTest, ShowHideAndFlipTakeEffectAtTheirStartFrame) {
  AttractSceneDocument doc(ImportFixture());
  const std::string actor = AddStillActor(doc);

  auto show =
      doc.AddMove(kAudience, Move(actor, AttractMoveKind::kShow, 100, 0));
  auto flip =
      doc.AddMove(kAudience, Move(actor, AttractMoveKind::kFlip, 200, 0));
  auto hide =
      doc.AddMove(kAudience, Move(actor, AttractMoveKind::kHide, 300, 0));
  ASSERT_TRUE(show.ok()) << show.status();
  ASSERT_TRUE(flip.ok()) << flip.status();
  ASSERT_TRUE(hide.ok()) << hide.status();

  const auto& tracks = doc.set().scenes[kAudience].tracks;
  EXPECT_EQ(ClassifyAttractTrack(tracks[*show]), AttractMoveKind::kShow);
  EXPECT_EQ(ClassifyAttractTrack(tracks[*flip]), AttractMoveKind::kFlip);
  EXPECT_EQ(ClassifyAttractTrack(tracks[*hide]), AttractMoveKind::kHide);

  EXPECT_TRUE(At(doc, actor, 50).hidden);
  EXPECT_FALSE(At(doc, actor, 100).hidden);
  EXPECT_FALSE(At(doc, actor, 150).flipped);
  EXPECT_TRUE(At(doc, actor, 200).flipped);
  EXPECT_FALSE(At(doc, actor, 299).hidden);
  EXPECT_TRUE(At(doc, actor, 300).hidden);
  EXPECT_TRUE(At(doc, actor, 500).hidden);
}

TEST(AttractSceneEditTest, BlinkFlickersForItsDuration) {
  AttractSceneDocument doc(ImportFixture());
  const std::string actor = AddStillActor(doc);

  auto blink =
      doc.AddMove(kAudience, Move(actor, AttractMoveKind::kBlink, 400, 40));
  ASSERT_TRUE(blink.ok()) << blink.status();
  EXPECT_EQ(ClassifyAttractTrack(doc.set().scenes[kAudience].tracks[*blink]),
            AttractMoveKind::kBlink);

  EXPECT_FALSE(At(doc, actor, 380).hidden);
  int hidden = 0;
  for (int frame = 401; frame < 440; ++frame) {
    hidden += At(doc, actor, frame).hidden ? 1 : 0;
  }
  EXPECT_GT(hidden, 0);
  EXPECT_LT(hidden, 39);
  EXPECT_TRUE(At(doc, actor, 440).hidden);
  EXPECT_TRUE(At(doc, actor, 500).hidden);

  // Blink in: hidden before, flickers, then stays.
  const std::string other = AddStillActor(doc);
  AttractMoveRequest in = Move(other, AttractMoveKind::kBlink, 100, 40);
  in.blink_in = true;
  ASSERT_TRUE(doc.AddMove(kAudience, in).ok());
  EXPECT_TRUE(At(doc, other, 50).hidden);
  EXPECT_FALSE(At(doc, other, 140).hidden);
  EXPECT_FALSE(At(doc, other, 300).hidden);
}

TEST(AttractSceneEditTest, WaitKeepsItsPlaceButWritesNoTableRow) {
  AttractSceneDocument doc(ImportFixture());
  auto before = GenerateAttractPoseTables(doc.set());
  ASSERT_TRUE(before.ok()) << before.status();

  auto wait =
      doc.AddMove(kAudience, Move("farore", AttractMoveKind::kWait, 10, 20));
  ASSERT_TRUE(wait.ok()) << wait.status();
  const AttractTrack& track = doc.set().scenes[kAudience].tracks[*wait];
  EXPECT_EQ(ClassifyAttractTrack(track), AttractMoveKind::kWait);
  EXPECT_EQ(track.end, 30);

  auto after = GenerateAttractPoseTables(doc.set());
  ASSERT_TRUE(after.ok()) << after.status();
  EXPECT_EQ(*after, *before);
}

TEST(AttractSceneEditTest, RetimeAndRemoveATrack) {
  AttractSceneDocument doc(ImportFixture());
  const std::string actor = AddStillActor(doc);
  auto hide =
      doc.AddMove(kAudience, Move(actor, AttractMoveKind::kHide, 300, 0));
  ASSERT_TRUE(hide.ok()) << hide.status();
  const int depth = doc.undo_depth();

  EXPECT_FALSE(doc.SetTrackTiming(kAudience, *hide, 200, 100).ok());
  EXPECT_FALSE(doc.SetTrackTiming(kAudience, *hide, 200, 9999).ok());
  EXPECT_EQ(doc.undo_depth(), depth);

  ASSERT_TRUE(doc.SetTrackTiming(kAudience, *hide, 200, 200).ok());
  EXPECT_EQ(doc.undo_depth(), depth + 1);
  EXPECT_FALSE(At(doc, actor, 199).hidden);
  EXPECT_TRUE(At(doc, actor, 200).hidden);

  ASSERT_TRUE(doc.RemoveTrack(kAudience, *hide).ok());
  EXPECT_FALSE(At(doc, actor, 500).hidden);
  ASSERT_TRUE(doc.Undo());
  EXPECT_TRUE(At(doc, actor, 500).hidden);
}

// Every edit leaves a document that still serializes, parses back equal and
// compiles to tables.
TEST(AttractSceneEditTest, EditedDocumentStillSavesAndGenerates) {
  AttractSceneDocument doc(ImportFixture());
  const std::string actor = AddStillActor(doc);
  AttractMoveRequest walk = Move(actor, AttractMoveKind::kWalk, 100, 64);
  walk.target_x = 232;
  walk.target_y = 166;
  ASSERT_TRUE(doc.AddMove(kAudience, walk).ok());
  ASSERT_TRUE(
      doc.AddMove(kAudience, Move(actor, AttractMoveKind::kFlip, 164, 0)).ok());

  auto text = SerializeAttractScenes(doc.set());
  ASSERT_TRUE(text.ok()) << text.status();
  auto parsed = ParseAttractScenes(*text);
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  EXPECT_EQ(*parsed, doc.set());
  EXPECT_TRUE(GenerateAttractPoseTables(*parsed).ok());
  EXPECT_TRUE(GenerateAttractCardTable(*parsed).ok());
}

}  // namespace
}  // namespace yaze::zelda3
