#include <algorithm>
#include <functional>
#include <map>
#include <memory>
#include <vector>

#include "app/editor/dungeon/dungeon_bring_in.h"
#include "app/editor/dungeon/dungeon_room_transfer.h"
#include "app/editor/editor_manager_bring_in.h"
#include "app/editor/editor_manager_history.h"
#include "core/proposal_queue.h"
#include "unit/editor/authoring_save_workflow_test_support.h"

// File > Save after another writer changed the project's ROM, on a disposable
// copy of the real project.

namespace yaze::editor {

using namespace authoring_save_workflow_test_support;

class EditorManagerBringInTestPeer {
 public:
  static std::shared_ptr<BringInPage> Page(const EditorManager& manager) {
    return manager.SavedFileChangesPage();
  }

  static absl::Status ReloadReviewedRooms(EditorManager& manager) {
    return manager.ReloadExternalRomNowImpl(
        EditorManager::RomReloadMode::kUnsavedRoomsHeld);
  }

  // Editors read their session's copy of the project.
  static void AllowProtectedWrites(EditorManager& manager) {
    manager.current_project_.rom_metadata.write_policy =
        project::RomWritePolicy::kAllow;
    auto* session = manager.session_coordinator_->GetActiveRomSession();
    ASSERT_NE(session, nullptr);
    if (session->project_context)
      session->project_context->rom_metadata.write_policy =
          project::RomWritePolicy::kAllow;
  }

  // Every older version of one room, without waiting for frames.
  static std::shared_ptr<ItemHistory> ReadHistory(EditorManager& manager) {
    auto history = manager.OpenedItemHistory();
    while (history && !history->Resting())
      manager.ReadItemHistory(*history);
    return history;
  }
};

namespace {

class BringInWorkflowTest : public AuthoringSaveWorkflowTest {
 protected:
  void SetUp() override {
    ASSERT_NO_FATAL_FAILURE(AuthoringSaveWorkflowTest::SetUp());
    if (IsSkipped())
      return;
    fixture_ = CopyProject("yaze_bring_in_save");
    ASSERT_NO_FATAL_FAILURE(AdmitPageTile16(fixture_));
    ASSERT_NO_FATAL_FAILURE(Open(fixture_));
    manager_->SetAutoReloadCleanOnExternalChange(false);
    ASSERT_OK(manager_->EnsureEditorAssetsLoaded(EditorType::kDungeon));
    editor_ = manager_->GetCurrentEditorSet()->GetEditorAs<DungeonEditorV2>(
        EditorType::kDungeon);
    ASSERT_NE(editor_, nullptr);
    before_ = ReadFile(fixture_.rom);
    // Four rooms with something to move: one edited here, two finished
    // elsewhere and one for both.
    std::vector<int> rooms;
    for (int id = 0; id < 0x100 && rooms.size() < 4; ++id) {
      const auto document = editor_->CaptureRoomDocument(id);
      if (document.ok() && document->contents.sprites.size() >= 2 &&
          document->contents.objects.size() >= 2)
        rooms.push_back(id);
    }
    ASSERT_EQ(rooms.size(), 4u);
    mine_ = rooms[0];
    others_ = {rooms[1], rooms[2]};
    conflict_ = rooms[3];
  }

  static void MoveObject(zelda3::Room& room) {
    auto objects = room.GetTileObjects();
    ASSERT_FALSE(objects.empty());
    objects.front().x_ += objects.front().x_ >= 60 ? -1 : 1;
    room.SetTileObjects(objects);
  }
  static void MoveSprite(zelda3::Room& room) {
    ASSERT_FALSE(room.GetSprites().empty());
    auto& sprite = room.GetSprites().front();
    zelda3::Sprite moved(sprite.id(),
                         sprite.x() >= 28 ? sprite.x() - 1 : sprite.x() + 1,
                         sprite.y(), sprite.subtype(), sprite.layer());
    moved.set_key_drop(sprite.key_drop());
    sprite = moved;
    room.MarkSpritesDirty();
  }

  // Another copy of the ROM is read the way the open one was.
  void Admit(Rom& rom) {
    if (manager_->GetCurrentRom()->experimental_page_tile16())
      rom.EnableExperimentalPageTile16();
  }

  using EditRoom = std::function<void(DungeonEditorV2&, zelda3::Room&)>;
  // The version opened here with `rooms` finished by another writer.
  void Edit(const std::vector<int>& rooms, const EditRoom& edit,
            std::vector<uint8_t>* result) {
    Rom rom;
    ASSERT_OK(rom.LoadFromData(before_));
    Admit(rom);
    zelda3::GameData game_data;
    DungeonEditorV2 editor(&rom);
    editor.SetGameData(&game_data);
    editor.PrepareForReading(*editor_);
    for (const int id : rooms) {
      ASSERT_OK(editor.CaptureRoomDocument(id).status());
      ASSERT_NO_FATAL_FAILURE(edit(editor, editor.rooms()[id]));
      ASSERT_OK(editor.SaveRoom(id));
    }
    *result = rom.vector();
    ASSERT_NE(*result, before_);
  }
  static void WriteFile(const std::filesystem::path& path,
                        const std::vector<uint8_t>& bytes) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    ASSERT_TRUE(out.good());
  }

  // The project's own file becomes theirs.
  void OthersSave(const std::vector<int>& rooms, const EditRoom& edit) {
    ASSERT_NO_FATAL_FAILURE(Edit(rooms, edit, &theirs_));
    ASSERT_NO_FATAL_FAILURE(WriteFile(fixture_.rom, theirs_));
    manager_->PollExternalRomChangeForTest();
  }

  // Draws only the comparison window, optionally pressing one of its controls.
  void Draw(ImGuiID press = 0) {
    auto& io = ImGui::GetIO();
    io.DisplaySize = ImVec2(1280, 900);
    io.DeltaTime = 1.0f;  // Past the view's refresh interval.
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    if (press)
      ImGui::ActivateItemByID(press);
    for (int frame = 0; frame < 2; ++frame) {
      ImGui::NewFrame();
      manager_->DrawPrivateRomDiffForReview();
      ImGui::Render();
    }
  }

  std::map<int, DungeonRoomDocument> ReadRooms(
      const std::vector<uint8_t>& bytes) {
    Rom rom;
    EXPECT_OK(rom.LoadFromData(bytes));
    Admit(rom);
    zelda3::GameData game_data;
    DungeonEditorV2 editor(&rom);
    editor.SetGameData(&game_data);
    editor.PrepareForReading(*editor_);
    std::map<int, DungeonRoomDocument> rooms;
    for (int id = 0; id < zelda3::kNumberOfRooms; ++id) {
      auto document = editor.CaptureRoomDocument(id);
      if (document.ok())
        rooms.emplace(id, *std::move(document));
    }
    return rooms;
  }
  static std::vector<int> Changed(
      const std::map<int, DungeonRoomDocument>& before,
      const std::map<int, DungeonRoomDocument>& after) {
    std::vector<int> changed;
    EXPECT_EQ(before.size(), after.size());
    for (const auto& [id, document] : before) {
      const auto found = after.find(id);
      if (found == after.end() || !Same(document, found->second))
        changed.push_back(id);
    }
    return changed;
  }
  static bool Same(const DungeonRoomDocument& a, const DungeonRoomDocument& b) {
    for (size_t i = 0; i < kDungeonRoomPartCount; ++i) {
      if (!SameDungeonRoomPart(static_cast<DungeonRoomPart>(i), a, b))
        return false;
    }
    return true;
  }
  DungeonRoomDocument Room(int id) {
    auto document = editor_->CaptureRoomDocument(id);
    EXPECT_OK(document.status());
    return document.ok() ? *document : DungeonRoomDocument{};
  }

  DisposableOracleProject fixture_;
  DungeonEditorV2* editor_ = nullptr;
  std::vector<uint8_t> before_, theirs_;
  std::vector<int> others_;
  int mine_ = -1;
  int conflict_ = -1;
};

TEST_F(BringInWorkflowTest, ChangedBetweenMergePlanAndReloadKeepsMyRoom) {
  MoveObject(editor_->rooms()[mine_]);
  const auto mine = Room(mine_);
  ASSERT_NO_FATAL_FAILURE(OthersSave(
      {others_[0]},
      [](DungeonEditorV2&, zelda3::Room& room) { MoveObject(room); }));
  ASSERT_OK(manager_->OpenSavedFileChanges());
  const auto page = EditorManagerBringInTestPeer::Page(*manager_);
  ASSERT_NE(page, nullptr);
  ASSERT_NE(page->rooms, nullptr) << page->unavailable;
  ASSERT_OK(page->rooms->PlanMoveOnto(theirs_, *editor_).status());
  const auto open = manager_->GetCurrentRom()->vector();
  const auto identity = manager_->GetCurrentRomHash();
  // Simulate a second writer between the two file reads, without an event
  // loop tick or a filesystem watcher updating the review.
  std::vector<uint8_t> newer;
  ASSERT_NO_FATAL_FAILURE(Edit(
      {others_[0], mine_},
      [](DungeonEditorV2&, zelda3::Room& room) { MoveObject(room); }, &newer));
  ASSERT_NE(newer, theirs_);
  ASSERT_NO_FATAL_FAILURE(WriteFile(fixture_.rom, newer));
  const auto refused =
      EditorManagerBringInTestPeer::ReloadReviewedRooms(*manager_);
  EXPECT_TRUE(absl::IsAborted(refused)) << refused;
  EXPECT_EQ(manager_->GetCurrentRom()->vector(), open);
  EXPECT_EQ(manager_->GetCurrentRomHash(), identity);
  EXPECT_TRUE(Same(Room(mine_), mine));
  EXPECT_TRUE(editor_->HasPendingDungeonChanges());
  EXPECT_EQ(ReadFile(fixture_.rom), newer);
}

TEST_F(BringInWorkflowTest, SaveKeepsTheirRoomsAndMyUnsavedRoom) {
  MoveObject(editor_->rooms()[mine_]);
  const auto mine = Room(mine_);
  ASSERT_NO_FATAL_FAILURE(
      OthersSave(others_, [](DungeonEditorV2&, zelda3::Room& room) {
        MoveObject(room);
        MoveSprite(room);
      }));
  // Without looking at the changes first, a save still refuses.
  EXPECT_FALSE(manager_->SaveRom().ok());
  manager_->CancelOverwriteExternalRomSave();
  EXPECT_EQ(ReadFile(fixture_.rom), theirs_);

  ASSERT_OK(manager_->OpenSavedFileChanges());
  const auto page = EditorManagerBringInTestPeer::Page(*manager_);
  ASSERT_NE(page, nullptr);
  ASSERT_NE(page->rooms, nullptr) << page->unavailable;
  auto& changes = *page->rooms;
  EXPECT_EQ(changes.Count(BringInState::kReady), 2);
  for (const int id : others_)
    ASSERT_OK(changes.BringIn(*editor_, id));
  EXPECT_TRUE(Same(Room(others_[0]), *changes.Find(others_[0])->theirs));
  EXPECT_TRUE(Same(Room(mine_), mine));
  // One step takes back the second room only.
  ASSERT_OK(editor_->Undo());
  changes.Refresh(*editor_);
  EXPECT_EQ(changes.Find(others_[0])->state(), BringInState::kBroughtIn);
  EXPECT_EQ(changes.Find(others_[1])->state(), BringInState::kReady);
  ASSERT_OK(editor_->Redo());
  EXPECT_EQ(ReadFile(fixture_.rom), theirs_);

  ASSERT_OK(manager_->SaveRom());
  EXPECT_FALSE(editor_->HasPendingDungeonChanges());
  const auto saved = ReadFile(fixture_.rom);
  auto rooms = ReadRooms(saved);
  EXPECT_EQ(Changed(ReadRooms(theirs_), rooms), std::vector<int>{mine_});
  EXPECT_EQ(Changed(ReadRooms(before_), rooms),
            (std::vector<int>{mine_, others_[0], others_[1]}));
  EXPECT_TRUE(Same(rooms.at(mine_), mine));

  // Undo after the save steps back to their version of my room.
  ASSERT_TRUE(editor_->CanUndo());
  ASSERT_OK(editor_->Undo());
  EXPECT_TRUE(Same(Room(mine_), ReadRooms(theirs_).at(mine_)));

  manager_.reset();
  ASSERT_NO_FATAL_FAILURE(Open(fixture_));
  ASSERT_OK(manager_->EnsureEditorAssetsLoaded(EditorType::kDungeon));
  editor_ = manager_->GetCurrentEditorSet()->GetEditorAs<DungeonEditorV2>(
      EditorType::kDungeon);
  EXPECT_TRUE(Same(Room(mine_), mine));
  EXPECT_TRUE(Same(Room(others_[1]), rooms.at(others_[1])));
}

// The whole trip through the comparison window: an agent's finished copy, one
// unsaved room here, and one room the agent and I both changed.
TEST_F(BringInWorkflowTest, RoomsComeInFromAnAgentsCopyInTheWindow) {
  const int conflict = conflict_;
  ASSERT_NO_FATAL_FAILURE(Edit(
      {others_[0], others_[1], conflict},
      [](DungeonEditorV2&, zelda3::Room& room) { MoveObject(room); },
      &theirs_));
  const auto root = fixture_.rom.parent_path();
  ASSERT_NO_FATAL_FAILURE(WriteFile(root / "agent.sfc", theirs_));
  const auto offer = core::OfferPrivateRomToQueue(
      root / "proposals", fixture_.rom, root / "agent.sfc");
  ASSERT_OK(offer.status());

  MoveObject(editor_->rooms()[mine_]);
  auto& shared = editor_->rooms()[conflict];
  MoveObject(shared);
  MoveObject(shared);
  const auto mine = Room(mine_);
  const auto mine_shared = Room(conflict);

  ASSERT_OK(manager_->OpenPrivateRomDiffForReview(*offer));
  Draw();
  auto* window = ImGui::FindWindowByName("###PrivateRomComparison");
  ASSERT_NE(window, nullptr);
  const size_t undo_before = editor_->undo_manager().UndoStackSize();
  // Two rooms are ready. The disputed one waits for a choice.
  Draw(window->GetID("###BringInReady"));
  EXPECT_EQ(editor_->undo_manager().UndoStackSize(), undo_before + 2);
  EXPECT_TRUE(Same(Room(mine_), mine));
  EXPECT_TRUE(Same(Room(conflict), mine_shared));
  const auto theirs = ReadRooms(theirs_);
  EXPECT_TRUE(Same(Room(others_[0]), theirs.at(others_[0])));
  EXPECT_TRUE(Same(Room(others_[1]), theirs.at(others_[1])));
  EXPECT_EQ(ReadFile(fixture_.rom), before_);
  const auto points = manager_->GetRestorePoints();
  ASSERT_EQ(points.size(), 1u);
  EXPECT_EQ(points[0].name, "Before bringing in " + offer->title);
  EXPECT_EQ(ReadFile(points[0].path), before_);

  ASSERT_OK(editor_->Undo());
  Draw();
  ASSERT_OK(manager_->SaveRom());
  const auto rooms = ReadRooms(ReadFile(fixture_.rom));
  EXPECT_EQ(Changed(ReadRooms(before_), rooms),
            (std::vector<int>{mine_, others_[0], conflict}));
  EXPECT_TRUE(Same(rooms.at(mine_), mine));
  EXPECT_TRUE(Same(rooms.at(conflict), mine_shared));
  EXPECT_TRUE(Same(rooms.at(others_[0]), theirs.at(others_[0])));
}

TEST_F(BringInWorkflowTest, SaveAsksWhenBothChangedTheRoom) {
  MoveObject(editor_->rooms()[mine_]);
  ASSERT_NO_FATAL_FAILURE(
      OthersSave({mine_}, [](DungeonEditorV2&, zelda3::Room& room) {
        MoveObject(room);
        MoveObject(room);
        MoveSprite(room);
      }));
  const auto mine = Room(mine_);
  ASSERT_OK(manager_->OpenSavedFileChanges());
  const auto page = EditorManagerBringInTestPeer::Page(*manager_);
  ASSERT_NE(page, nullptr);
  ASSERT_NE(page->rooms, nullptr) << page->unavailable;
  const auto* room = page->rooms->Find(mine_);
  ASSERT_NE(room, nullptr);
  EXPECT_EQ(room->state(), BringInState::kConflict);
  EXPECT_FALSE(manager_->SaveRom().ok());
  EXPECT_EQ(ReadFile(fixture_.rom), theirs_);
  EXPECT_TRUE(Same(Room(mine_), mine));
  EXPECT_TRUE(editor_->HasPendingDungeonChanges());

  // My layout, their sprites.
  page->rooms->Choose(mine_, DungeonRoomPart::kObjects,
                      BringInPartChoice::kMine);
  const auto theirs = ReadRooms(theirs_);
  ASSERT_OK(manager_->SaveRom());
  const auto rooms = ReadRooms(ReadFile(fixture_.rom));
  EXPECT_EQ(Changed(theirs, rooms), std::vector<int>{mine_});
  EXPECT_TRUE(
      SameDungeonRoomPart(DungeonRoomPart::kObjects, rooms.at(mine_), mine));
  EXPECT_TRUE(SameDungeonRoomPart(DungeonRoomPart::kSprites, rooms.at(mine_),
                                  theirs.at(mine_)));
}

TEST_F(BringInWorkflowTest, OtherUnsavedWorkStillStopsTheSave) {
  MoveObject(editor_->rooms()[mine_]);
  ASSERT_NO_FATAL_FAILURE(OthersSave(
      others_, [](DungeonEditorV2&, zelda3::Room& room) { MoveObject(room); }));
  ASSERT_OK(manager_->OpenSavedFileChanges());
  // Buffered work that belongs to no room.
  auto* rom = manager_->GetCurrentRom();
  rom->set_dirty(true);
  const auto mine = Room(mine_);
  const auto bytes = rom->vector();
  EXPECT_FALSE(manager_->SaveRom().ok());
  EXPECT_EQ(ReadFile(fixture_.rom), theirs_);
  EXPECT_EQ(manager_->GetCurrentRom()->vector(), bytes);
  EXPECT_TRUE(Same(Room(mine_), mine));
  EXPECT_TRUE(editor_->HasPendingDungeonChanges());
}

// The file is checked again at the moment it is read into the session.
TEST_F(BringInWorkflowTest, AFileThatChangesAgainIsNeverJoined) {
  MoveObject(editor_->rooms()[mine_]);
  const auto mine = Room(mine_);
  ASSERT_NO_FATAL_FAILURE(OthersSave(
      others_, [](DungeonEditorV2&, zelda3::Room& room) { MoveObject(room); }));
  ASSERT_OK(manager_->OpenSavedFileChanges());
  const auto listed = theirs_;
  ASSERT_NO_FATAL_FAILURE(OthersSave(
      {conflict_},
      [](DungeonEditorV2&, zelda3::Room& room) { MoveSprite(room); }));
  ASSERT_NE(theirs_, listed);
  EXPECT_FALSE(manager_->SaveRom().ok());
  EXPECT_EQ(ReadFile(fixture_.rom), theirs_);
  EXPECT_EQ(manager_->GetCurrentRom()->vector(), before_);
  EXPECT_TRUE(Same(Room(mine_), mine));
  EXPECT_TRUE(editor_->HasPendingDungeonChanges());
}

// A save that fails after joining their file leaves the project as it was,
// with its Undo steps, and the next save goes through.
TEST_F(BringInWorkflowTest, AFailedSaveGivesBackTheProjectAndItsUndo) {
  const auto original = Room(mine_);
  // Brought in as edits, so each one is an Undo step.
  std::vector<uint8_t> edited;
  ASSERT_NO_FATAL_FAILURE(Edit(
      {mine_}, [](DungeonEditorV2&, zelda3::Room& room) { MoveObject(room); },
      &edited));
  auto edits = DungeonBringIn::Load(&before_, edited, *editor_);
  ASSERT_OK(edits.status());
  ASSERT_OK((*edits)->BringIn(*editor_, mine_));
  const auto mine = Room(mine_);
  const size_t steps = editor_->undo_manager().UndoStackSize();
  ASSERT_GT(steps, 0u);
  ASSERT_NO_FATAL_FAILURE(OthersSave(
      others_, [](DungeonEditorV2&, zelda3::Room& room) { MoveObject(room); }));
  ASSERT_OK(manager_->OpenSavedFileChanges());
  {
    // Collision that differs from its source file saves by another route, which
    // the simulated full disk does not reach. Save the ROM alone.
    auto& collision = manager_->GetCurrentProject()->custom_collision_json;
    const std::string source = std::exchange(collision, "");
    test::ScopedRomStagingFailure disk_full;
    EXPECT_FALSE(manager_->SaveRom().ok());
    collision = source;
  }
  EXPECT_EQ(ReadFile(fixture_.rom), theirs_);
  EXPECT_EQ(manager_->GetCurrentRom()->vector(), before_);
  EXPECT_TRUE(Same(Room(mine_), mine));
  EXPECT_TRUE(editor_->HasPendingDungeonChanges());
  EXPECT_EQ(editor_->undo_manager().UndoStackSize(), steps);
  ASSERT_OK(editor_->Undo());
  EXPECT_TRUE(Same(Room(mine_), original));
  ASSERT_OK(editor_->Redo());
  EXPECT_TRUE(Same(Room(mine_), mine));

  manager_->PollExternalRomChangeForTest();
  ASSERT_OK(manager_->OpenSavedFileChanges());
  ASSERT_OK(manager_->SaveRom());
  const auto rooms = ReadRooms(ReadFile(fixture_.rom));
  EXPECT_EQ(Changed(ReadRooms(theirs_), rooms), std::vector<int>{mine_});
  EXPECT_TRUE(Same(rooms.at(mine_), mine));
}

// Rooms $140 and up have fixed homes that nothing can repack yet.
TEST_F(BringInWorkflowTest, ExpandedRoomsBringInSettingsOnlyAndSayWhy) {
  // The hack's own code owns some of these settings, and this project blocks
  // writing there. That guard is not what this test is about.
  EditorManagerBringInTestPeer::AllowProtectedWrites(*manager_);
  Rom rom;
  ASSERT_OK(rom.LoadFromData(before_));
  Admit(rom);
  zelda3::GameData game_data;
  DungeonEditorV2 editor(&rom);
  editor.SetGameData(&game_data);
  editor.PrepareForReading(*editor_);
  // Some of these rooms are empty slots with no room behind them.
  const int room_count = zelda3::ResolveRoomCount(rom);
  int expanded = 0x140;
  while (expanded < room_count && !editor.CaptureRoomDocument(expanded).ok())
    ++expanded;
  if (expanded >= room_count)
    GTEST_SKIP() << "This project has no rooms from $140.";
  auto& room = editor.rooms()[expanded];
  room.SetPalette((room.palette() + 1) % 8);
  ASSERT_OK(editor.SaveRoom(expanded));
  auto changes = DungeonBringIn::Load(&before_, rom.vector(), *editor_);
  ASSERT_OK(changes.status());
  const auto* found = (*changes)->Find(expanded);
  ASSERT_NE(found, nullptr);
  EXPECT_NE(found->reason.find("$140"), std::string::npos);
  EXPECT_TRUE(found->blocked[static_cast<size_t>(DungeonRoomPart::kObjects)]);
  EXPECT_FALSE(found->blocked[static_cast<size_t>(DungeonRoomPart::kSettings)]);
  ASSERT_OK((*changes)->BringIn(*editor_, expanded));
  EXPECT_TRUE(SameDungeonRoomPart(DungeonRoomPart::kSettings, Room(expanded),
                                  *found->theirs));
}

// An older room comes back from the project's own saved copies as one step.
TEST_F(BringInWorkflowTest, HistoryRestoresOneRoomAndNothingElse) {
  const int id = others_[0];
  const auto first = Room(id);
  MoveObject(editor_->rooms()[id]);
  ASSERT_OK(manager_->SaveRom());
  const auto second = Room(id);
  // A copy an agent left in the folder has the same first version.
  std::filesystem::create_directories(fixture_.root / "Backups" / "agent");
  ASSERT_NO_FATAL_FAILURE(
      WriteFile(fixture_.root / "Backups" / "agent" / "old.sfc", before_));
  MoveObject(editor_->rooms()[mine_]);
  const auto mine = Room(mine_);

  ASSERT_OK(manager_->OpenItemHistory(EditorType::kDungeon, id));
  const auto history = EditorManagerBringInTestPeer::ReadHistory(*manager_);
  ASSERT_NE(history, nullptr);
  EXPECT_EQ(history->unreadable, 0);
  ASSERT_EQ(history->versions.size(), 2u);
  EXPECT_TRUE(Same(*history->versions[0].room->Find(id)->theirs, second));
  EXPECT_TRUE(Same(*history->versions[1].room->Find(id)->theirs, first));
  EXPECT_EQ(history->versions[0].room->Find(id)->state(),
            BringInState::kBroughtIn);
  Draw();

  const size_t steps = editor_->undo_manager().UndoStackSize();
  ASSERT_OK(history->versions[1].room->BringIn(*editor_, id));
  EXPECT_EQ(editor_->undo_manager().UndoStackSize(), steps + 1);
  EXPECT_TRUE(Same(Room(id), first));
  EXPECT_TRUE(Same(Room(mine_), mine));
  ASSERT_OK(editor_->Undo());
  EXPECT_TRUE(Same(Room(id), second));
  ASSERT_OK(editor_->Redo());
  ASSERT_OK(manager_->SaveRom());
  EXPECT_EQ(Changed(ReadRooms(before_), ReadRooms(ReadFile(fixture_.rom))),
            std::vector<int>{mine_});
}

// A restore point is compared like an agent's copy, so rooms come back singly.
TEST_F(BringInWorkflowTest, ARestorePointGivesBackItsRooms) {
  ASSERT_OK(manager_->SaveRestorePoint("Before the big change"));
  for (const int id : others_)
    MoveObject(editor_->rooms()[id]);
  ASSERT_OK(manager_->SaveRom());
  MoveObject(editor_->rooms()[mine_]);
  const auto mine = Room(mine_);

  const auto points = manager_->GetRestorePoints();
  const auto point = std::find_if(
      points.begin(), points.end(),
      [](const auto& entry) { return entry.name == "Before the big change"; });
  ASSERT_NE(point, points.end());
  EXPECT_TRUE(point->keep);
  ASSERT_OK(manager_->CompareWithRestorePoint(*point));
  Draw();
  auto* window = ImGui::FindWindowByName("###PrivateRomComparison");
  ASSERT_NE(window, nullptr);
  Draw(window->GetID("###BringInReady"));
  const auto before = ReadRooms(before_);
  EXPECT_TRUE(Same(Room(others_[0]), before.at(others_[0])));
  EXPECT_TRUE(Same(Room(others_[1]), before.at(others_[1])));
  EXPECT_TRUE(Same(Room(mine_), mine));
}

// Rooms that no longer fit together stop the whole save, and say by how much.
TEST_F(BringInWorkflowTest, SaveThatDoesNotFitWritesNothing) {
  ASSERT_NO_FATAL_FAILURE(Edit(
      {others_[0]},
      [](DungeonEditorV2&, zelda3::Room& room) { MoveObject(room); },
      &theirs_));
  const auto root = fixture_.rom.parent_path();
  ASSERT_NO_FATAL_FAILURE(WriteFile(root / "agent.sfc", theirs_));
  const auto offer = core::OfferPrivateRomToQueue(
      root / "proposals", fixture_.rom, root / "agent.sfc");
  ASSERT_OK(offer.status());

  ASSERT_OK(manager_->OpenPrivateRomDiffForReview(*offer));
  Draw();
  auto* window = ImGui::FindWindowByName("###PrivateRomComparison");
  ASSERT_NE(window, nullptr);
  Draw(window->GetID("###BringInReady"));
  const auto brought = Room(others_[0]);
  EXPECT_TRUE(Same(brought, ReadRooms(theirs_).at(others_[0])));

  // Fill more rooms than the object area has room for.
  std::map<int, std::vector<zelda3::RoomObject>> small;
  for (int id = others_[1] + 1; id < 0x100 && small.size() < 14; ++id) {
    ASSERT_OK(editor_->CaptureRoomDocument(id).status());
    auto& room = editor_->rooms()[id];
    auto objects = room.GetTileObjects();
    if (objects.empty())
      continue;
    small[id] = objects;
    objects.resize(380, objects.front());
    room.SetTileObjects(objects);
  }

  const auto status = manager_->SaveRom();
  ASSERT_FALSE(status.ok());
  EXPECT_NE(status.message().find("bytes short"), std::string::npos) << status;
  EXPECT_EQ(ReadFile(fixture_.rom), before_);
  // Bringing in a room rehearses that save, so it is refused as clearly.
  const auto refused = editor_->BringInRoom(
      others_[0], ReadRooms(before_).at(others_[0]), kTransferAll);
  EXPECT_NE(refused.message().find("bytes short"), std::string::npos)
      << refused;
  // Nothing in the session was lost. Making room lets the same save through.
  EXPECT_TRUE(Same(Room(others_[0]), brought));
  for (const auto& [id, objects] : small) {
    EXPECT_EQ(editor_->rooms()[id].GetTileObjects().size(), 380u);
    editor_->rooms()[id].SetTileObjects(objects);
  }
  ASSERT_OK(manager_->SaveRom());
  EXPECT_EQ(Changed(ReadRooms(before_), ReadRooms(ReadFile(fixture_.rom))),
            std::vector<int>{others_[0]});
}

}  // namespace
}  // namespace yaze::editor
