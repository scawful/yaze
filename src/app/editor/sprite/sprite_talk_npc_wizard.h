#ifndef YAZE_APP_EDITOR_SPRITE_SPRITE_TALK_NPC_WIZARD_H_
#define YAZE_APP_EDITOR_SPRITE_SPRITE_TALK_NPC_WIZARD_H_

#include <cstddef>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

#include "zelda3/sprite/sprite_directory.h"
#include "zelda3/sprite/sprite_oam_reslicer.h"

namespace yaze::editor {

struct TalkNpcDraftSpec {
  std::string npc_id = "town_npc";
  std::string label = "Town NPC";
  int sprite_id = 0x30;
  int subtype = 0;
  std::string subtype_const = "!Sub_TownNpc";
  std::string npc_role = "dialogue";
  int frame_count = 2;
  int frame_speed = 16;
  bool block_player = true;
  bool show_shadow = true;
  std::vector<int> message_ids = {0x0001};
  std::vector<zelda3::NpcScheduleEntry> schedule;
  std::string notes;
};

// Pure generators (no disk writes; strictly non-destructive candidates).
std::string GenerateNpcRosterEntryJson(
    const TalkNpcDraftSpec& spec, const zelda3::OamFootprintPlan& oam_plan);

std::string GenerateTalkNpcAsm(const TalkNpcDraftSpec& spec,
                               const zelda3::OamFootprintPlan& oam_plan);

// Guided, non-destructive Talk-NPC generator embedded in SpriteDirectoryView.
class SpriteTalkNpcWizard {
 public:
  void SyncFromDirectoryEntry(const zelda3::SpriteDirectoryEntry& entry);
  void Draw(const zelda3::SpriteDirectoryEntry* selected_entry,
            const zelda3::OamFootprintPlan& oam_plan, size_t session_id,
            const std::function<std::string_view(int)>& dialogue_text,
            bool show_hover_details);

  const TalkNpcDraftSpec& draft() const { return draft_; }
  TalkNpcDraftSpec& mutable_draft() { return draft_; }

 private:
  TalkNpcDraftSpec draft_;
  int new_message_id_ = 0x0001;
  int last_synced_sprite_id_ = -1;
};

}  // namespace yaze::editor

#endif  // YAZE_APP_EDITOR_SPRITE_SPRITE_TALK_NPC_WIZARD_H_
