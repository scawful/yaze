#include "app/editor/editor_control_schema.h"

#include <string>

#include "gtest/gtest.h"
#include "nlohmann/json.hpp"

namespace yaze::editor {
namespace {

TEST(EditorControlSchemaTest, ListsLiveCommandsApartFromCliNames) {
  const auto doc = nlohmann::json::parse(EditorControlSchemaJson());
  EXPECT_EQ(doc["protocol"], kEditorControlProtocol);
  ASSERT_TRUE(doc["commands"].is_array());
  bool has_status = false;
  bool has_dungeon_select = false;
  for (const auto& name : doc["commands"]) {
    const auto text = name.get<std::string>();
    has_status = has_status || text == "status";
    has_dungeon_select = has_dungeon_select || text == "dungeon.select";
    EXPECT_EQ(text.find("rom-"), std::string::npos);
  }
  EXPECT_TRUE(has_status);
  EXPECT_TRUE(has_dungeon_select);
  ASSERT_EQ(doc["viewport_commands"].size(), 1);
  EXPECT_EQ(doc["viewport_commands"][0], "workspace.view.open");
}

}  // namespace
}  // namespace yaze::editor
