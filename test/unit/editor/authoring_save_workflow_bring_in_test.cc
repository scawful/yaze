#include <functional>
#include <map>
#include <memory>
#include <vector>

#include "app/editor/dungeon/dungeon_bring_in.h"
#include "app/editor/editor_manager_bring_in.h"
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
};

namespace {

constexpr int kMine = 5;

class BringInWorkflowTest : public AuthoringSaveWorkflowTest {
 protected:
  void SetUp() override {
    ASSERT_NO_FATAL_FAILURE(AuthoringSaveWorkflowTest::SetUp());
    if (IsSkipped())
      return;
    fixture_ = CopyProject("yaze_bring_in_save");
    ASSERT_NO_FATAL_FAILURE(Open(fixture_));
    manager_->SetAutoReloadCleanOnExternalChange(false);
    ASSERT_OK(manager_->EnsureEditorAssetsLoaded(EditorType::kDungeon));
    editor_ = manager_->GetCurrentEditorSet()->GetEditorAs<DungeonEditorV2>(
        EditorType::kDungeon);
    ASSERT_NE(editor_, nullptr);
    before_ = ReadFile(fixture_.rom);
    // Two rooms with something to move, away from the one edited here.
    for (int id = kMine + 1; id < 0x100 && others_.size() < 2; ++id) {
      const auto document = editor_->CaptureRoomDocument(id);
      ASSERT_OK(document.status());
      if (document->contents.sprites.size() >= 2 &&
          document->contents.objects.size() >= 2)
        others_.push_back(id);
    }
    ASSERT_EQ(others_.size(), 2u);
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

  // Another writer finishes `rooms` from the version opened here, and the
  // project's file becomes theirs.
  void OthersSave(
      const std::vector<int>& rooms,
      const std::function<void(DungeonEditorV2&, zelda3::Room&)>& edit) {
    Rom rom;
    ASSERT_OK(rom.LoadFromData(before_));
    zelda3::GameData game_data;
    DungeonEditorV2 editor(&rom);
    editor.SetGameData(&game_data);
    editor.PrepareForReading(*editor_);
    for (const int id : rooms) {
      ASSERT_OK(editor.CaptureRoomDocument(id).status());
      ASSERT_NO_FATAL_FAILURE(edit(editor, editor.rooms()[id]));
      ASSERT_OK(editor.SaveRoom(id));
    }
    theirs_ = rom.vector();
    ASSERT_NE(theirs_, before_);
    std::ofstream out(fixture_.rom, std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char*>(theirs_.data()), theirs_.size());
    ASSERT_TRUE(out.good());
    out.close();
    manager_->PollExternalRomChangeForTest();
  }

  std::map<int, DungeonRoomDocument> ReadRooms(
      const std::vector<uint8_t>& bytes) {
    Rom rom;
    EXPECT_OK(rom.LoadFromData(bytes));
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
};

TEST_F(BringInWorkflowTest, SaveKeepsTheirRoomsAndMyUnsavedRoom) {
  MoveObject(editor_->rooms()[kMine]);
  const auto mine = Room(kMine);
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
  EXPECT_EQ(changes.Count(BringInRoomState::kReady), 2);
  for (const int id : others_)
    ASSERT_OK(changes.BringIn(*editor_, id));
  EXPECT_TRUE(Same(Room(others_[0]), *changes.Find(others_[0])->theirs));
  EXPECT_TRUE(Same(Room(kMine), mine));
  // One step takes back the second room only.
  ASSERT_OK(editor_->Undo());
  changes.Refresh(*editor_);
  EXPECT_EQ(changes.Find(others_[0])->state(), BringInRoomState::kBroughtIn);
  EXPECT_EQ(changes.Find(others_[1])->state(), BringInRoomState::kReady);
  ASSERT_OK(editor_->Redo());
  EXPECT_EQ(ReadFile(fixture_.rom), theirs_);

  ASSERT_OK(manager_->SaveRom());
  EXPECT_FALSE(editor_->HasPendingDungeonChanges());
  const auto saved = ReadFile(fixture_.rom);
  auto rooms = ReadRooms(saved);
  EXPECT_EQ(Changed(ReadRooms(theirs_), rooms), std::vector<int>{kMine});
  EXPECT_EQ(Changed(ReadRooms(before_), rooms),
            (std::vector<int>{kMine, others_[0], others_[1]}));
  EXPECT_TRUE(Same(rooms.at(kMine), mine));

  // Undo after the save steps back to their version of my room.
  ASSERT_TRUE(editor_->CanUndo());
  ASSERT_OK(editor_->Undo());
  EXPECT_TRUE(Same(Room(kMine), ReadRooms(theirs_).at(kMine)));

  manager_.reset();
  ASSERT_NO_FATAL_FAILURE(Open(fixture_));
  ASSERT_OK(manager_->EnsureEditorAssetsLoaded(EditorType::kDungeon));
  editor_ = manager_->GetCurrentEditorSet()->GetEditorAs<DungeonEditorV2>(
      EditorType::kDungeon);
  EXPECT_TRUE(Same(Room(kMine), mine));
  EXPECT_TRUE(Same(Room(others_[1]), rooms.at(others_[1])));
}

TEST_F(BringInWorkflowTest, SaveAsksWhenBothChangedTheRoom) {
  MoveObject(editor_->rooms()[kMine]);
  ASSERT_NO_FATAL_FAILURE(
      OthersSave({kMine}, [](DungeonEditorV2&, zelda3::Room& room) {
        MoveObject(room);
        MoveObject(room);
        MoveSprite(room);
      }));
  const auto mine = Room(kMine);
  ASSERT_OK(manager_->OpenSavedFileChanges());
  const auto page = EditorManagerBringInTestPeer::Page(*manager_);
  ASSERT_NE(page, nullptr);
  ASSERT_NE(page->rooms, nullptr) << page->unavailable;
  const auto* room = page->rooms->Find(kMine);
  ASSERT_NE(room, nullptr);
  EXPECT_EQ(room->state(), BringInRoomState::kConflict);
  EXPECT_FALSE(manager_->SaveRom().ok());
  EXPECT_EQ(ReadFile(fixture_.rom), theirs_);
  EXPECT_TRUE(Same(Room(kMine), mine));
  EXPECT_TRUE(editor_->HasPendingDungeonChanges());

  // My layout, their sprites.
  page->rooms->Choose(kMine, DungeonRoomPart::kObjects, RoomPartChoice::kMine);
  const auto theirs = ReadRooms(theirs_);
  ASSERT_OK(manager_->SaveRom());
  const auto rooms = ReadRooms(ReadFile(fixture_.rom));
  EXPECT_EQ(Changed(theirs, rooms), std::vector<int>{kMine});
  EXPECT_TRUE(
      SameDungeonRoomPart(DungeonRoomPart::kObjects, rooms.at(kMine), mine));
  EXPECT_TRUE(SameDungeonRoomPart(DungeonRoomPart::kSprites, rooms.at(kMine),
                                  theirs.at(kMine)));
}

TEST_F(BringInWorkflowTest, OtherUnsavedWorkStillStopsTheSave) {
  MoveObject(editor_->rooms()[kMine]);
  ASSERT_NO_FATAL_FAILURE(OthersSave(
      others_, [](DungeonEditorV2&, zelda3::Room& room) { MoveObject(room); }));
  ASSERT_OK(manager_->OpenSavedFileChanges());
  // A buffered byte edit belongs to no room.
  auto* rom = manager_->GetCurrentRom();
  constexpr int kTitlePc = 0x7FC0;
  ASSERT_OK(rom->WriteByte(kTitlePc, rom->vector()[kTitlePc] ^ 1));
  const auto mine = Room(kMine);
  const auto bytes = rom->vector();
  EXPECT_FALSE(manager_->SaveRom().ok());
  EXPECT_EQ(ReadFile(fixture_.rom), theirs_);
  EXPECT_EQ(manager_->GetCurrentRom()->vector(), bytes);
  EXPECT_TRUE(Same(Room(kMine), mine));
  EXPECT_TRUE(editor_->HasPendingDungeonChanges());
}

// Rooms $140 and up have fixed homes that nothing can repack yet.
TEST_F(BringInWorkflowTest, ExpandedRoomsBringInSettingsOnlyAndSayWhy) {
  constexpr int kExpanded = 0x140;
  if (zelda3::ResolveRoomCount(*manager_->GetCurrentRom()) <= kExpanded)
    GTEST_SKIP() << "This project has no rooms from $140.";
  Rom rom;
  ASSERT_OK(rom.LoadFromData(before_));
  zelda3::GameData game_data;
  DungeonEditorV2 editor(&rom);
  editor.SetGameData(&game_data);
  editor.PrepareForReading(*editor_);
  ASSERT_OK(editor.CaptureRoomDocument(kExpanded).status());
  auto& room = editor.rooms()[kExpanded];
  room.SetPalette((room.palette() + 1) % 8);
  ASSERT_OK(editor.SaveRoom(kExpanded));
  auto changes = DungeonBringIn::Load(&before_, rom.vector(), *editor_);
  ASSERT_OK(changes.status());
  const auto* found = (*changes)->Find(kExpanded);
  ASSERT_NE(found, nullptr);
  EXPECT_NE(found->reason.find("$140"), std::string::npos);
  EXPECT_TRUE(found->blocked[static_cast<size_t>(DungeonRoomPart::kObjects)]);
  EXPECT_FALSE(found->blocked[static_cast<size_t>(DungeonRoomPart::kSettings)]);
  ASSERT_OK((*changes)->BringIn(*editor_, kExpanded));
  EXPECT_TRUE(SameDungeonRoomPart(DungeonRoomPart::kSettings, Room(kExpanded),
                                  *found->theirs));
}

}  // namespace
}  // namespace yaze::editor
