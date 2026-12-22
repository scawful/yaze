#ifndef YAZE_APP_EDITOR_EDITOR_CONTROL_SCHEMA_H_
#define YAZE_APP_EDITOR_EDITOR_CONTROL_SCHEMA_H_

#include <string>
#include <string_view>

#include "nlohmann/json.hpp"

namespace yaze {
namespace editor {

// Live GUI commands for yaze-editor-control/v1. This list is not the z3ed CLI
// schema from --export-schemas.
inline constexpr std::string_view kEditorControlProtocol =
    "yaze-editor-control/v1";

inline constexpr std::string_view kEditorControlCommands[] = {
    "status",
    "project.open",
    "project.rom.swap",
    "project.save",
    "project.reload",
    "project.lock.yield",
    "project.lock.reacquire",
    "project.build",
    "project.build.cancel",
    "project.run",
    "project.capabilities",
    "dungeon.select",
    "dungeon.pattern",
    "dungeon.room.read",
    "dungeon.minecart.read",
    "dungeon.water.read",
    "dungeon.custom_object.read",
    "dungeon.custom_object.admit",
    "message.read",
    "proposal.load",
    "proposal.open_draft",
    "proposal.open_queued",
    "panel.hide",
    "panel.open",
    "editor.switch",
    "overworld.select",
    "graphics.select",
    "graphics.form.select",
    "sprite.select",
    "wall_kit.preview",
    "review.publish",
    "review.list",
    "review.dismiss",
    "overworld.stencil.apply",
    "proposal.offer",
    "overworld.cells.read",
    "overworld.tail.status",
    "atlas.focus",
    "progression.focus",
};

// Accepted only while ImGui viewports are enabled.
inline constexpr std::string_view kEditorControlViewportCommands[] = {
    "workspace.view.open",
};

inline std::string EditorControlSchemaJson() {
  nlohmann::json commands = nlohmann::json::array();
  for (const std::string_view name : kEditorControlCommands) {
    commands.push_back(name);
  }
  nlohmann::json viewport_commands = nlohmann::json::array();
  for (const std::string_view name : kEditorControlViewportCommands) {
    viewport_commands.push_back(name);
  }
  return nlohmann::json{{"protocol", kEditorControlProtocol},
                        {"commands", std::move(commands)},
                        {"viewport_commands", std::move(viewport_commands)}}
      .dump();
}

}  // namespace editor
}  // namespace yaze

#endif  // YAZE_APP_EDITOR_EDITOR_CONTROL_SCHEMA_H_
