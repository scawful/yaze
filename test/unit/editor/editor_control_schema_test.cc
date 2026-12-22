#include "app/editor/editor_control_schema.h"

#include <string>

#include "gtest/gtest.h"
#include "nlohmann/json.hpp"

namespace yaze::editor {
namespace {

TEST(EditorControlSchemaTest, ListsLiveCommandsApartFromCliNames) {
  const auto doc = nlohmann::json::parse(EditorControlSchemaJson());
  EXPECT_EQ(doc["protocol"].get<std::string>(),
            std::string(kEditorControlProtocol));
  ASSERT_TRUE(doc["commands"].is_array());
  bool has_status = false;
  bool has_dungeon_select = false;
  bool has_form_select = false;
  bool has_tail_status = false;
  bool has_message_read = false;
  bool has_capabilities = false;
  bool has_proposal_open_draft = false;
  bool has_proposal_open_queued = false;
  for (const auto& name : doc["commands"]) {
    const auto text = name.get<std::string>();
    has_status = has_status || text == "status";
    has_dungeon_select = has_dungeon_select || text == "dungeon.select";
    has_form_select = has_form_select || text == "graphics.form.select";
    has_tail_status = has_tail_status || text == "overworld.tail.status";
    has_message_read = has_message_read || text == "message.read";
    has_capabilities = has_capabilities || text == "project.capabilities";
    has_proposal_open_draft =
        has_proposal_open_draft || text == "proposal.open_draft";
    has_proposal_open_queued =
        has_proposal_open_queued || text == "proposal.open_queued";
    EXPECT_EQ(text.find("rom-"), std::string::npos);
  }
  EXPECT_TRUE(has_status);
  EXPECT_TRUE(has_dungeon_select);
  EXPECT_TRUE(has_form_select);
  EXPECT_TRUE(has_tail_status);
  EXPECT_TRUE(has_message_read);
  EXPECT_TRUE(has_capabilities);
  EXPECT_TRUE(has_proposal_open_draft);
  EXPECT_TRUE(has_proposal_open_queued);
  ASSERT_EQ(doc["viewport_commands"].size(), 1);
  EXPECT_EQ(doc["viewport_commands"][0].get<std::string>(),
            "workspace.view.open");
}

}  // namespace
}  // namespace yaze::editor
