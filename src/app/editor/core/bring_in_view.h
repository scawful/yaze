#ifndef YAZE_APP_EDITOR_CORE_BRING_IN_VIEW_H_
#define YAZE_APP_EDITOR_CORE_BRING_IN_VIEW_H_

#include <functional>
#include <string>
#include <vector>

#include "absl/status/status.h"
#include "app/editor/core/bring_in_types.h"

namespace yaze::editor {

// What the bring-in page needs from a comparison, for rooms or maps.
class BringInModel {
 public:
  struct Words {
    const char* column;      // "Room"
    const char* none;        // "No room changes"
    const char* none_help;   // "That copy changed no rooms."
    const char* select;      // "Select a room to compare it."
    const char* bring_in;    // "Bring in this room"
    const char* brought_in;  // "Rooms brought in"
    // The rows are older versions of one item. Each is taken on its own, so
    // there is no bring-in-everything button and nothing is in conflict.
    bool versions = false;
  };
  struct Part {
    int index = 0;
    const char* name = "";
    BringInPartState state = BringInPartState::kSame;
    BringInPartChoice choice = BringInPartChoice::kDefault;
    bool blocked = false;
  };

  virtual ~BringInModel() = default;

  virtual Words words() const = 0;
  virtual bool has_base() const = 0;
  // False while another session is in front: the list stays readable, but
  // nothing can be changed.
  virtual bool can_edit() const = 0;
  virtual int count() const = 0;
  virtual int count(BringInState state) const = 0;
  virtual int id(int row) const = 0;
  virtual bool contains(int id) const = 0;
  virtual std::string name(int id) const = 0;
  virtual BringInState state(int id) const = 0;
  virtual std::string reason(int id) const = 0;
  // Parts they changed. Empty when the two sides can't be compared.
  virtual std::vector<Part> parts(int id) const = 0;
  virtual std::string change(int id, int part) const = 0;

  virtual void Refresh() = 0;
  virtual void Choose(int id, int part, BringInPartChoice choice) = 0;
  virtual absl::Status BringIn(int id) = 0;
  virtual BringInAllResult BringInAll() = 0;
  // Puts it on the canvas beside their version.
  virtual void Show(int id) = 0;
};

// The list, per-part choices and bring-in buttons, drawn into the current
// window. The caller owns the window and the comparison.
class BringInView {
 public:
  void Draw(BringInModel& model);
  int selected() const { return selected_; }

 private:
  void DrawActions(BringInModel& model);
  void DrawList(BringInModel& model, float height);
  void DrawParts(BringInModel& model,
                 const std::vector<BringInModel::Part>& parts);

  int selected_ = -1;
  double next_refresh_ = 0.0;
  std::string message_;
  int message_count_ = 0;  // Entries already in when it was written.
  bool failed_ = false;
};

}  // namespace yaze::editor

#endif  // YAZE_APP_EDITOR_CORE_BRING_IN_VIEW_H_
