#ifndef YAZE_APP_EDITOR_MENU_PUBLISHED_BETA_PANEL_H_
#define YAZE_APP_EDITOR_MENU_PUBLISHED_BETA_PANEL_H_

#include <functional>
#include <memory>
#include <string>

namespace yaze::editor {
class EditorManager;

class PublishedBetaPanel {
 public:
  PublishedBetaPanel();
  ~PublishedBetaPanel();
  bool Update(EditorManager& editor, const std::function<bool()>& has_draft);
  const std::string& summary() const;
  void Open();
  void Draw(EditorManager& editor);

 private:
  struct State;
  std::unique_ptr<State> state_;
};
}  // namespace yaze::editor
#endif
