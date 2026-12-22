#include <map>
#include <memory>
#include <set>
#include <vector>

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
    // The agent works in its own copy of the project and saves there.
    const auto agent = CopyProject("yaze_bring_in_maps_agent");
    ASSERT_NO_FATAL_FAILURE(OpenMaps(agent));
    before_ = ReadFile(agent.rom);
    before_maps_ = Read();
    // Maps with sprites to move and a cell that can take a neighbour's tile.
    for (const auto& [id, map] : before_maps_) {
      if (id < 0x40 && map.sprites.size() >= 2 && maps_.size() < 3 &&
          DifferentCell(map) > 0)
        maps_.push_back(id);
    }
    ASSERT_EQ(maps_.size(), 3u);
    for (const int id : {maps_[0], maps_[1]}) {
      auto target = before_maps_.at(id);
      Repaint(target, DifferentCell(target));
      target.sprites[0].x += target.sprites[0].x > 0 ? -1 : 1;
      ASSERT_NO_FATAL_FAILURE(Put(target));
    }
    ASSERT_OK(manager_->SaveRom());
    theirs_ = ReadFile(agent.rom);
    theirs_maps_ = Read();
    ASSERT_EQ(Changed(before_maps_, theirs_maps_),
              (std::vector<int>{maps_[0], maps_[1]}));
    manager_.reset();

    fixture_ = CopyProject("yaze_bring_in_maps");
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
  void Put(const OverworldMapDocument& target) {
    ASSERT_OK(
        editor_->BringInMap(target, {.exits = *editor_->overworld().exits(),
                                     .base = nullptr,
                                     .together = {}}));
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
