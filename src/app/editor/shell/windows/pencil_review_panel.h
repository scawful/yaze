#pragma once
#include <functional>

namespace yaze::editor {
class EditorManager;
namespace pencil {
std::function<bool()> MakeInbox(EditorManager& manager);
}
}  // namespace yaze::editor
