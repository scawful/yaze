#include <functional>
#include <map>
#include <memory>
#include <set>
#include <vector>

#include "absl/cleanup/cleanup.h"
#include "absl/strings/str_format.h"
#include "app/editor/editor_manager_bring_in.h"
#include "app/editor/overworld/overworld_bring_in.h"
#include "app/editor/overworld/overworld_editor.h"
#include "app/editor/overworld/overworld_map_merge.h"
#include "core/proposal_queue.h"
#include "unit/editor/authoring_save_workflow_test_support.h"

// Overworld maps from another copy, on disposable copies of the real project.

namespace yaze::editor {

using namespace authoring_save_workflow_test_support;

namespace {

using Maps = std::map<int, OverworldMapDocument>;

class BringInMapsTest : public AuthoringSaveWorkflowTest {
 protected:
  void SetUp() override {
    ASSERT_NO_FATAL_FAILURE(AuthoringSaveWorkflowTest::SetUp());
    if (IsSkipped())
      return;
    fixture_ = CopyProject("yaze_bring_in_maps");
    ASSERT_NO_FATAL_FAILURE(AdmitPageTile16(fixture_));
    ASSERT_NO_FATAL_FAILURE(OpenMaps(fixture_));
    before_ = ReadFile(fixture_.rom);
    before_maps_ = Read();
    // Maps with sprites to move and a cell that can take a neighbour's tile.
    for (const auto& [id, map] : before_maps_) {
      if (id < 0x40 && map.sprites.size() >= 2 && maps_.size() < 3 &&
          DifferentCell(map) > 0)
        maps_.push_back(id);
    }
    ASSERT_EQ(maps_.size(), 3u);
    ASSERT_NO_FATAL_FAILURE(AgentSaves([this] {
      for (const int id : {maps_[0], maps_[1]}) {
        auto target = before_maps_.at(id);
        Repaint(target, DifferentCell(target));
        MoveSprite(target);
        ASSERT_NO_FATAL_FAILURE(Put(target));
      }
    }));
    ASSERT_EQ(Changed(before_maps_, theirs_maps_),
              (std::vector<int>{maps_[0], maps_[1]}));
  }

  // An agent works in its own copy of the project and saves there.
  void AgentSaves(const std::function<void()>& edit) {
    manager_.reset();
    const auto agent = CopyProject("yaze_bring_in_maps_agent");
    absl::Cleanup remove = [this, agent] {
      manager_.reset();
      std::error_code ignored;
      std::filesystem::remove_all(agent.root, ignored);
      root_ = fixture_.root;
    };
    ASSERT_NO_FATAL_FAILURE(AdmitPageTile16(agent));
    ASSERT_NO_FATAL_FAILURE(OpenMaps(agent));
    ASSERT_NO_FATAL_FAILURE(edit());
    absl::Status saved = manager_->SaveRom();
    if (!saved.ok() && !manager_->pending_write_conflicts().empty()) {
      // The save asks first when the hack's own code also writes there.
      manager_->BypassWriteConflictOnce();
      saved = manager_->SaveRom();
    }
    ASSERT_OK(saved);
    theirs_ = ReadFile(agent.rom);
    theirs_maps_ = Read();
    std::move(remove).Invoke();
    ASSERT_NO_FATAL_FAILURE(OpenMaps(fixture_));
    ASSERT_EQ(ReadFile(fixture_.rom), before_);
  }

  void OpenMaps(const DisposableOracleProject& project) {
    ASSERT_NO_FATAL_FAILURE(Open(project));
    manager_->SetAutoReloadCleanOnExternalChange(false);
    ASSERT_OK(manager_->EnsureEditorAssetsLoaded(EditorType::kOverworld));
    editor_ = static_cast<OverworldEditor*>(
        manager_->GetCurrentEditorSet()->GetExistingEditor(
            EditorType::kOverworld));
    ASSERT_NE(editor_, nullptr);
  }
  Maps Read() {
    Maps maps;
    OverworldMapReader reader(editor_->overworld());
    for (const int id : reader.Areas()) {
      if (auto map = reader.Read(id); map.ok())
        maps.emplace(id, *std::move(map));
    }
    return maps;
  }
  OverworldMapDocument ReadOne(int id) {
    auto map = OverworldMapReader(editor_->overworld()).Read(id);
    EXPECT_OK(map.status());
    return map.ok() ? *std::move(map) : OverworldMapDocument{};
  }
  // First cell whose left neighbour is another tile, or -1.
  static int DifferentCell(const OverworldMapDocument& map) {
    for (int i = 1; i < 32; ++i) {
      if (!(map.cells[i] == map.cells[i - 1]))
        return i;
    }
    return -1;
  }
  static void Repaint(OverworldMapDocument& map, int cell) {
    map.cells[cell] = map.cells[cell - 1];
  }
  static void MoveSprite(OverworldMapDocument& map) {
    map.sprites[0].x += map.sprites[0].x > 0 ? -1 : 1;
  }
  // Draws `tile` differently wherever the map shows it.
  static void Redraw(OverworldMapDocument& map, uint16_t tile) {
    for (auto& cell : map.cells) {
      if (cell.tile == tile)
        cell.words[0] ^= 1;
    }
  }
  // Light World tiles by the maps that show them.
  std::map<uint16_t, std::set<int>> TileUsers() const {
    std::map<uint16_t, std::set<int>> users;
    for (const auto& [id, map] : before_maps_) {
      for (const auto& cell : map.cells) {
        if (id < 0x40)
          users[cell.tile].insert(id);
      }
    }
    return users;
  }
  void Put(const OverworldMapDocument& target) {
    ASSERT_OK(
        editor_->BringInMap(target, {.exits = *editor_->overworld().exits(),
                                     .base = nullptr,
                                     .together = nullptr}));
  }
  static bool Same(const OverworldMapDocument& a,
                   const OverworldMapDocument& b) {
    for (size_t i = 0; i < kOverworldMapPartCount; ++i) {
      if (!SameOverworldMapPart(static_cast<OverworldMapPart>(i), a, b))
        return false;
    }
    return a.SameArea(b);
  }
  static std::vector<int> Changed(const Maps& before, const Maps& after) {
    std::vector<int> changed;
    EXPECT_EQ(before.size(), after.size());
    for (const auto& [id, map] : before) {
      const auto found = after.find(id);
      if (found == after.end() || !Same(map, found->second))
        changed.push_back(id);
    }
    return changed;
  }

  DisposableOracleProject fixture_;
  OverworldEditor* editor_ = nullptr;
  std::vector<uint8_t> before_, theirs_;
  Maps before_maps_, theirs_maps_;
  std::vector<int> maps_;
};

TEST_F(BringInMapsTest, MapsComeInOneStepEachAndSaveNothingElse) {
  // My unsaved work: one map they never touched and another corner of one they
  // did.
  auto mine = before_maps_.at(maps_[2]);
  Repaint(mine, DifferentCell(mine));
  ASSERT_NO_FATAL_FAILURE(Put(mine));

  auto loaded = OverworldBringIn::Load(&before_, theirs_, *editor_);
  ASSERT_OK(loaded.status());
  auto& changes = **loaded;
  ASSERT_EQ(changes.maps().size(), 2u);
  EXPECT_EQ(changes.Count(BringInState::kReady), 2);
  const size_t steps = editor_->undo_manager().UndoStackSize();
  const auto all = changes.BringInAll(*editor_);
  ASSERT_OK(all.status);
  EXPECT_EQ(all.brought_in, 2);
  EXPECT_EQ(editor_->undo_manager().UndoStackSize(), steps + 2);
  EXPECT_TRUE(Same(ReadOne(maps_[0]), theirs_maps_.at(maps_[0])));
  EXPECT_TRUE(Same(ReadOne(maps_[1]), theirs_maps_.at(maps_[1])));
  EXPECT_TRUE(Same(ReadOne(maps_[2]), mine));

  ASSERT_OK(editor_->Undo());
  EXPECT_TRUE(Same(ReadOne(maps_[1]), before_maps_.at(maps_[1])));
  ASSERT_OK(manager_->SaveRom());
  manager_.reset();
  ASSERT_NO_FATAL_FAILURE(OpenMaps(fixture_));
  const auto saved = Read();
  EXPECT_EQ(Changed(before_maps_, saved),
            (std::vector<int>{maps_[0], maps_[2]}));
  EXPECT_TRUE(Same(saved.at(maps_[0]), theirs_maps_.at(maps_[0])));
  EXPECT_TRUE(Same(saved.at(maps_[2]), mine));
}

TEST_F(BringInMapsTest, TheSamePartAsksBeforeAnythingChanges) {
  const int id = maps_[0];
  auto mine = before_maps_.at(id);
  mine.sprites[0].y += mine.sprites[0].y > 0 ? -1 : 1;
  ASSERT_NO_FATAL_FAILURE(Put(mine));
  auto loaded = OverworldBringIn::Load(&before_, theirs_, *editor_);
  ASSERT_OK(loaded.status());
  auto& changes = **loaded;
  ASSERT_NE(changes.Find(id), nullptr);
  EXPECT_EQ(changes.Find(id)->state(), BringInState::kConflict);
  EXPECT_FALSE(changes.BringIn(*editor_, id).ok());
  EXPECT_TRUE(Same(ReadOne(id), mine));

  changes.Choose(id, OverworldMapPart::kSprites, BringInPartChoice::kMine);
  ASSERT_OK(changes.BringIn(*editor_, id));
  const auto now = ReadOne(id);
  EXPECT_TRUE(SameOverworldMapPart(OverworldMapPart::kSprites, now, mine));
  EXPECT_TRUE(
      SameOverworldMapPart(OverworldMapPart::kTiles, now, theirs_maps_.at(id)));
}

TEST_F(BringInMapsTest, TheComparisonWindowOpensOnMapsWhenNoRoomChanged) {
  const auto root = fixture_.rom.parent_path();
  {
    std::ofstream out(root / "agent.sfc", std::ios::binary);
    out.write(reinterpret_cast<const char*>(theirs_.data()), theirs_.size());
    ASSERT_TRUE(out.good());
  }
  const auto offer = core::OfferPrivateRomToQueue(
      root / "proposals", fixture_.rom, root / "agent.sfc");
  ASSERT_OK(offer.status());
  ASSERT_OK(manager_->OpenPrivateRomDiffForReview(*offer));
  const auto draw = [this](ImGuiID press) {
    auto& io = ImGui::GetIO();
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    io.DisplaySize = ImVec2(1280, 900);
    io.DeltaTime = 1.0f;
    if (press)
      ImGui::ActivateItemByID(press);
    for (int frame = 0; frame < 2; ++frame) {
      ImGui::NewFrame();
      manager_->DrawPrivateRomDiffForReview();
      ImGui::Render();
    }
  };
  draw(0);
  auto* window = ImGui::FindWindowByName("###PrivateRomComparison");
  ASSERT_NE(window, nullptr);
  draw(window->GetID("###BringInReady"));
  EXPECT_TRUE(Same(ReadOne(maps_[0]), theirs_maps_.at(maps_[0])));
  EXPECT_TRUE(Same(ReadOne(maps_[1]), theirs_maps_.at(maps_[1])));
  EXPECT_EQ(ReadFile(fixture_.rom), before_);
}

// They redrew a tile. I had painted it, as it looked, on a map they changed
// too, so that map must keep the old drawing.
TEST_F(BringInMapsTest, ARedrawnTileNeverChangesAMapThatPaintedTheOldOne) {
  const int painted = maps_[2];
  int redrawn = -1;
  OverworldMapCell cell;
  for (const auto& [tile, users] : TileUsers()) {
    if (users.size() != 1 || *users.begin() == painted)
      continue;
    redrawn = *users.begin();
    for (const auto& shown : before_maps_.at(redrawn).cells) {
      if (shown.tile == tile)
        cell = shown;
    }
    break;
  }
  ASSERT_GE(redrawn, 0);
  ASSERT_NO_FATAL_FAILURE(AgentSaves([&] {
    auto target = before_maps_.at(redrawn);
    Redraw(target, cell.tile);
    ASSERT_NO_FATAL_FAILURE(Put(target));
    target = before_maps_.at(painted);
    MoveSprite(target);
    ASSERT_NO_FATAL_FAILURE(Put(target));
  }));
  auto mine = before_maps_.at(painted);
  mine.cells[0] = cell;
  ASSERT_NO_FATAL_FAILURE(Put(mine));

  auto loaded = OverworldBringIn::Load(&before_, theirs_, *editor_);
  ASSERT_OK(loaded.status());
  auto& changes = **loaded;
  EXPECT_EQ(changes.Count(BringInState::kReady), 2);
  const auto all = changes.BringInAll(*editor_);
  EXPECT_EQ(all.brought_in, 1);
  ASSERT_FALSE(all.status.ok());
  EXPECT_NE(all.status.message().find(absl::StrFormat("map $%02X", painted)),
            std::string::npos)
      << all.status;
  EXPECT_TRUE(Same(ReadOne(redrawn), before_maps_.at(redrawn)));
  const auto now = ReadOne(painted);
  EXPECT_TRUE(SameOverworldMapPart(OverworldMapPart::kTiles, now, mine));
  EXPECT_TRUE(SameOverworldMapPart(OverworldMapPart::kSprites, now,
                                   theirs_maps_.at(painted)));
}

// Two maps share a redrawn tile and one of them is refused for its exit. The
// tile must not stay redrawn under it.
TEST_F(BringInMapsTest, ARefusedMapKeepsItsOldTiles) {
  int first = -1, second = -1;
  uint16_t tile = 0;
  for (const auto& [id, users] : TileUsers()) {
    if (users.size() != 2)
      continue;
    tile = id;
    first = *users.begin();
    second = *users.rbegin();
    break;
  }
  ASSERT_GE(first, 0);
  // An exit they move to the second map from one whose exits I also changed.
  std::map<uint16_t, int> rows;
  for (const auto& [id, map] : before_maps_) {
    for (const auto& exit : map.exits)
      ++rows[exit.record.room_id_];
  }
  int from = -1;
  OverworldMapExit moved;
  for (const auto& [id, map] : before_maps_) {
    for (const auto& exit : map.exits) {
      if (from < 0 && id < 0x40 && id != first && id != second &&
          rows[exit.record.room_id_] == 1) {
        from = id;
        moved = exit;
      }
    }
  }
  ASSERT_GE(from, 0);
  const auto is_moved = [&](const OverworldMapExit& exit) {
    return exit.record.room_id_ == moved.record.room_id_;
  };
  ASSERT_NO_FATAL_FAILURE(AgentSaves([&] {
    auto source = before_maps_.at(from);
    std::erase_if(source.exits, is_moved);
    ASSERT_NO_FATAL_FAILURE(Put(source));
    // Both maps show the tile, so both take it in one go.
    std::map<int, OverworldMapDocument> together;
    for (const int id : {first, second}) {
      together[id] = before_maps_.at(id);
      Redraw(together[id], tile);
    }
    auto exit = moved;
    // Its position is in world pixels, so it moves with the map.
    exit.record.x_ = (second % 8) * 512 + 256;
    exit.record.y_ = (second % 64) / 8 * 512 + 256;
    exit.record.UpdateMapProperties(static_cast<uint16_t>(second), nullptr);
    together[second].exits = {exit};
    for (const auto& [id, target] : together) {
      ASSERT_OK(
          editor_->BringInMap(target, {.exits = *editor_->overworld().exits(),
                                       .base = nullptr,
                                       .together = &together}));
    }
  }));
  auto mine = before_maps_.at(from);
  for (auto& exit : mine.exits) {
    if (is_moved(exit))
      exit.record.x_player_ += 8;
  }
  ASSERT_NO_FATAL_FAILURE(Put(mine));

  auto loaded = OverworldBringIn::Load(&before_, theirs_, *editor_);
  ASSERT_OK(loaded.status());
  auto& changes = **loaded;
  ASSERT_EQ(changes.Count(BringInState::kReady), 2);
  EXPECT_EQ(changes.Count(BringInState::kConflict), 1);
  const size_t steps = editor_->undo_manager().UndoStackSize();
  const auto all = changes.BringInAll(*editor_);
  EXPECT_FALSE(all.status.ok());
  EXPECT_EQ(all.brought_in, 0);
  EXPECT_EQ(editor_->undo_manager().UndoStackSize(), steps);
  EXPECT_TRUE(Same(ReadOne(first), before_maps_.at(first)));
  EXPECT_TRUE(Same(ReadOne(second), before_maps_.at(second)));
  EXPECT_TRUE(Same(ReadOne(from), mine));

  // Once the exit's old map comes in, both follow.
  changes.Choose(from, OverworldMapPart::kExits, BringInPartChoice::kTheirs);
  ASSERT_OK(changes.BringIn(*editor_, from));
  const auto rest = changes.BringInAll(*editor_);
  ASSERT_OK(rest.status);
  EXPECT_EQ(rest.brought_in, 2);
  EXPECT_TRUE(Same(ReadOne(first), theirs_maps_.at(first)));
  EXPECT_TRUE(Same(ReadOne(second), theirs_maps_.at(second)));
}

TEST_F(BringInMapsTest, TableOrderIsNotAChange) {
  const int id = maps_[0];
  bool swapped = false;
  for (int state = 0; state < 3; ++state) {
    auto* sprites = editor_->overworld().mutable_sprites(state);
    std::vector<size_t> here;
    for (size_t i = 0; i < sprites->size(); ++i) {
      if ((*sprites)[i].map_id() == id)
        here.push_back(i);
    }
    if (here.size() >= 2) {
      std::swap((*sprites)[here[0]], (*sprites)[here[1]]);
      swapped = true;
    }
  }
  ASSERT_TRUE(swapped);
  EXPECT_TRUE(Same(ReadOne(id), before_maps_.at(id)));
}

TEST_F(BringInMapsTest, AnOlderMapComesBackAsOneStep) {
  const int id = maps_[0];
  auto loaded = OverworldBringIn::LoadVersion(theirs_, id, *editor_);
  ASSERT_OK(loaded.status());
  auto& version = **loaded;
  ASSERT_EQ(version.maps().size(), 1u);
  EXPECT_EQ(version.Find(id)->state(), BringInState::kReady);
  const auto same = OverworldBringIn::LoadVersion(theirs_, id, *editor_);
  const auto other = OverworldBringIn::LoadVersion(before_, id, *editor_);
  ASSERT_OK(same.status());
  ASSERT_OK(other.status());
  EXPECT_TRUE(OverworldBringIn::SameVersion(version, **same));
  EXPECT_FALSE(OverworldBringIn::SameVersion(version, **other));
  EXPECT_EQ((*other)->Find(id)->state(), BringInState::kBroughtIn);

  const size_t steps = editor_->undo_manager().UndoStackSize();
  ASSERT_OK(version.BringIn(*editor_, id));
  EXPECT_EQ(editor_->undo_manager().UndoStackSize(), steps + 1);
  EXPECT_TRUE(Same(ReadOne(id), theirs_maps_.at(id)));
  ASSERT_OK(editor_->Undo());
  EXPECT_TRUE(Same(ReadOne(id), before_maps_.at(id)));
}

}  // namespace
}  // namespace yaze::editor
