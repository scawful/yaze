#include "app/editor/oracle/story_event_graph_navigation.h"
#include "app/editor/oracle/panels/story_event_graph_panel.h"
#include "app/editor/registry/event_bus.h"

#include <optional>

#include <gtest/gtest.h>

namespace yaze::editor {
namespace {

TEST(StoryEventGraphNavigationTest, PrefersValidOverworldTarget) {
  EXPECT_EQ(ResolveStoryLocationMapJumpTarget(std::optional<int>(0x33),
                                              std::optional<int>(0x80)),
            std::optional<int>(0x33));
}

TEST(StoryEventGraphNavigationTest, FallsBackToValidSpecialWorldTarget) {
  EXPECT_EQ(ResolveStoryLocationMapJumpTarget(std::optional<int>(0x103),
                                              std::optional<int>(0x80)),
            std::optional<int>(0x80));
}

TEST(StoryEventGraphNavigationTest, RejectsUnsupportedTargets) {
  EXPECT_EQ(ResolveStoryLocationMapJumpTarget(std::optional<int>(-1),
                                              std::optional<int>(0x103)),
            std::nullopt);
}

TEST(StoryEventGraphNavigationTest, BuildDraftMessageRequestPreFillsMetadata) {
  core::StoryEventNode node;
  node.id = "EV-011";
  node.name = "Hall of Secrets Meeting";
  node.flags.push_back({"GameState", "2", "OOSPROG", 1, ""});
  node.locations.push_back({"Hall of Secrets", "2", "0x0E", "", "0x0104"});
  node.scripts.push_back("HallOfSecrets_Intro");
  node.notes = "Requires Moon Pearl";

  const auto req = BuildDraftMessageRequestForStoryNode(node, /*session_id=*/3);
  EXPECT_EQ(req.purpose, "Story Event");
  EXPECT_EQ(req.quest_or_event, "EV-011 Hall of Secrets Meeting");
  EXPECT_EQ(req.overworld_map_id, 0x0E);
  EXPECT_EQ(req.dungeon_room_id, 0x0104);
  EXPECT_EQ(req.where, "Hall of Secrets");
  EXPECT_EQ(req.session_id, 3u);
  EXPECT_NE(req.note.find("GameState=2"), std::string::npos);
  EXPECT_NE(req.note.find("HallOfSecrets_Intro"), std::string::npos);
  EXPECT_NE(req.note.find("Requires Moon Pearl"), std::string::npos);
}

TEST(StoryEventGraphNavigationTest, PanelSubscribesAndCentersOnJumpEvent) {
  core::StoryEventGraph graph;
  ASSERT_TRUE(graph
                  .LoadFromString(R"json({
    "events": [
      {"id": "EV-001", "name": "Arrival", "unlocks": ["EV-011"]},
      {"id": "EV-011", "name": "Sanctuary", "dependencies": ["EV-001"]}
    ],
    "edges": [
      {"from": "EV-001", "to": "EV-011", "type": "dependency"}
    ]
  })json")
                  .ok());
  graph.AutoLayout();
  const auto* target = graph.GetNode("EV-011");
  ASSERT_NE(target, nullptr);

  EventBus bus;
  StoryEventGraphPanel panel;
  panel.SubscribeToEventBus(&bus);
  panel.set_zoom(1.5f);
  panel.SetHideNonMatchingForTest(true, "unrelated");

  bus.Publish(JumpToStoryEventRequestEvent::Create("ev-011"));
  EXPECT_TRUE(panel.ApplyPendingEventFocus(graph));
  EXPECT_EQ(panel.selected_node(), "EV-011");
  EXPECT_FLOAT_EQ(panel.scroll_x(), -target->pos_x * 1.5f);
  EXPECT_FLOAT_EQ(panel.scroll_y(), -target->pos_y * 1.5f);
}

}  // namespace
}  // namespace yaze::editor
