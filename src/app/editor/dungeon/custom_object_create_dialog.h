#ifndef YAZE_APP_EDITOR_DUNGEON_CUSTOM_OBJECT_CREATE_DIALOG_H_
#define YAZE_APP_EDITOR_DUNGEON_CUSTOM_OBJECT_CREATE_DIALOG_H_

#include <functional>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "zelda3/dungeon/custom_object_authoring.h"

namespace yaze::editor {

// Absolute project locations the dialog reads and writes.
struct CustomObjectProjectPaths {
  std::string custom_objects_folder;  // Bundle .bin folder.
  std::string code_folder;            // Oracle source root; empty when unset.
};

// Project operations the dungeon editor supplies. The dialog never touches
// the project object directly.
struct CustomObjectAuthoringHost {
  std::function<absl::StatusOr<CustomObjectProjectPaths>()> project_paths;
  // Replaces the [custom_objects] list for one ID and marks the project dirty.
  std::function<absl::Status(int, std::vector<std::string>)> commit_mapping;
  // Re-reads object_handler.asm after an explicit source edit.
  std::function<void()> refresh_slots;
};

// "New custom object" popup: pick an ID, name and size (or copy), create the
// .bin, then show or apply the Oracle source lines that declare the subtype.
class CustomObjectCreateDialog {
 public:
  void SetHost(CustomObjectAuthoringHost host) { host_ = std::move(host); }
  bool has_host() const {
    return host_.project_paths && host_.commit_mapping && host_.refresh_slots;
  }

  // Opens on the next Draw with `object_id` preselected.
  void Open(int object_id);

  // Draws the popup when open. Returns (object_id, subtype) once, when the
  // user asks to edit a created object whose subtype the runtime admits.
  std::optional<std::pair<int, int>> Draw();

 private:
  enum class Stage { kConfigure, kSource };

  struct CopyChoice {
    int object_id = 0;
    int subtype = 0;
    std::string filename;
  };

  void Refresh();
  void PlanSource();
  void DrawConfigure();
  std::optional<std::pair<int, int>> DrawSource();
  void DrawOccupants();
  absl::StatusOr<std::vector<uint8_t>> BuildPayload() const;
  void Create();
  bool SubtypeAdmitted() const;

  CustomObjectAuthoringHost host_;
  bool open_requested_ = false;
  Stage stage_ = Stage::kConfigure;

  // Configure stage.
  int object_id_ = 0x54;
  char name_buffer_[64] = {0};
  int width_ = 2;
  int height_ = 2;
  bool copy_existing_ = false;
  int copy_index_ = 0;
  std::vector<CopyChoice> copy_choices_;

  // Context refreshed on open and on ID change.
  absl::StatusOr<CustomObjectProjectPaths> paths_ =
      absl::FailedPreconditionError("Open a project first");
  std::optional<zelda3::CustomObjectSourceTables> source_;
  std::string source_error_;
  zelda3::CustomObjectSlotReport report_;

  // Source stage: the object whose declaration is shown.
  int pending_subtype_ = -1;
  std::string pending_filename_;
  std::string pending_label_;
  std::string created_path_;
  std::optional<zelda3::CustomObjectSourcePatch> plan_;
  std::string plan_error_;
  std::string status_;
  std::string error_;
};

}  // namespace yaze::editor

#endif  // YAZE_APP_EDITOR_DUNGEON_CUSTOM_OBJECT_CREATE_DIALOG_H_
