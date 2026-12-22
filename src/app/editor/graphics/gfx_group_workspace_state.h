#ifndef YAZE_APP_EDITOR_GRAPHICS_GFX_GROUP_WORKSPACE_STATE_H_
#define YAZE_APP_EDITOR_GRAPHICS_GFX_GROUP_WORKSPACE_STATE_H_

#include <bitset>
#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <vector>

#include "app/gfx/types/snes_palette.h"

namespace yaze::project {
struct YazeProject;
}

namespace yaze::editor {

/**
 * @brief Per-ROM-session UI state shared by all GfxGroupEditor surfaces.
 *
 * Selection indices and preview palette controls stay in sync between the
 * Graphics editor dock and Overworld embeds. Each GfxGroupEditor keeps its own
 * gui::Canvas instances for ImGui ID isolation.
 */
struct GfxGroupWorkspaceState {
  uint8_t selected_blockset = 0;
  uint8_t selected_roomset = 0;
  uint8_t selected_spriteset = 0;
  float view_scale = 2.0f;
  gfx::PaletteCategory selected_palette_category =
      gfx::PaletteCategory::kDungeons;
  uint8_t selected_palette_index = 0;
  // When true, the user-picked palette below is forced onto every visible
  // sheet. When false, each sheet renders against its slot's role-default
  // palette derived from sheet_role_palette_table.
  bool override_palette = false;
  struct PoseSnapshot {
    std::string name;
    std::vector<std::bitset<256>> page_one;
    int choice = 0;  // 0 catalog, 1 union of captured frames, 2+ one frame
  };
  std::map<uint8_t, PoseSnapshot> poses;
  std::vector<uint8_t> compare_actors;
  std::function<project::YazeProject*()> project_provider;
};

}  // namespace yaze::editor

#endif  // YAZE_APP_EDITOR_GRAPHICS_GFX_GROUP_WORKSPACE_STATE_H_
