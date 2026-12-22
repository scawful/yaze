#ifndef YAZE_APP_EDITOR_SYSTEM_SESSION_PENDING_ROM_MODEL_CHANGES_H_
#define YAZE_APP_EDITOR_SYSTEM_SESSION_PENDING_ROM_MODEL_CHANGES_H_

namespace yaze::editor {
struct RomSession;

// Editor changes that a normal session save still needs to serialize into ROM bytes.
bool HasPendingRomModelChanges(const RomSession& session);
// The same, leaving out the dungeon editor.
bool HasPendingRomModelChangesOutsideDungeon(const RomSession& session);

}  // namespace yaze::editor

#endif  // YAZE_APP_EDITOR_SYSTEM_SESSION_PENDING_ROM_MODEL_CHANGES_H_
