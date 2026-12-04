#ifndef YAZE_TEST_TEST_UTILS_ROM_SESSION_TEST_PEER_H_
#define YAZE_TEST_TEST_UTILS_ROM_SESSION_TEST_PEER_H_

#include "app/editor/session_types.h"

namespace yaze::editor {

// Synthetic fixtures may bypass decoding; production callers must advance
// progress through the session lifecycle or restore a refreshed model.
class RomSessionTestPeer {
 public:
  static const auto& EditorStates(const RomSession& session) {
    return session.editor_asset_states_;
  }
  static void SetGameDataLoaded(RomSession& session, bool loaded) {
    session.game_data_loaded_ = loaded;
  }
  static void SetEditorState(RomSession& session, EditorType type,
                             EditorAssetState state) {
    session.editor_asset_states_.at(EditorTypeIndex(type)) = state;
  }
  static void SetAllEditorStates(RomSession& session, EditorAssetState state) {
    session.editor_asset_states_.fill(state);
  }
};

}  // namespace yaze::editor

#endif  // YAZE_TEST_TEST_UTILS_ROM_SESSION_TEST_PEER_H_
