#pragma once
#include <chrono>
#include <optional>
#include "imgui/imgui.h"

namespace yaze::editor {
class OverworldEditor;
class CanvasNavigationManager;
// One local, user-armed canvas. Accessed only on the editor UI thread.
// Pointers are compared against the current session, never dereferenced.
struct PencilLink {
  using Clock = std::chrono::steady_clock;
  OverworldEditor* editor = nullptr;
  CanvasNavigationManager* nav = nullptr;
  Clock::time_point expires{};
  int frame = -1;
  ImVec2 scroll{};
  std::optional<ImVec2> pending;
  uint64_t sequence = 0;
  bool blocked = true;
  bool active() const { return editor && Clock::now() < expires; }
  void revoke(OverworldEditor* owner) {
    if (editor == owner)
      *this = {};
  }
};
inline PencilLink& GetPencilLink() {
  static PencilLink state;
  return state;
}
}  // namespace yaze::editor
