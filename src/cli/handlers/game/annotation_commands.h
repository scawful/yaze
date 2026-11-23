#ifndef YAZE_SRC_CLI_HANDLERS_GAME_ANNOTATION_COMMANDS_H_
#define YAZE_SRC_CLI_HANDLERS_GAME_ANNOTATION_COMMANDS_H_

#include <filesystem>
#include <string>
#include <utility>
#include <vector>

#include "absl/status/statusor.h"
#include "cli/service/resources/command_handler.h"
#include "core/canvas_annotation.h"

namespace yaze {
namespace cli {
namespace handlers {

// The project's annotation file for a z3ed call.
//
// --annotations=<annotations.json> names the file directly. Otherwise
// --project-context=<project.yaze or bundle.yazeproj> names the project and
// the file is `annotations.json` next to the project file (inside the bundle
// for a .yazeproj). The project is not opened, so this never repoints labels
// or creates a project file.
absl::StatusOr<std::filesystem::path> ResolveAnnotationFileArg(
    const resources::ArgumentParser& parser);

// One line of an annotation drawn by `dungeon-render --overlays=annotations`,
// in unscaled room pixels.
using AnnotationRenderLine = std::vector<std::pair<float, float>>;

// The outlines of every annotation on `room_id` that is not closed.
// `drawn` receives the number of annotations (not lines).
std::vector<AnnotationRenderLine> RoomAnnotationRenderLines(
    const core::CanvasAnnotationDocument& document, int room_id, int* drawn);

// Lists the notes scawful drew on rooms, maps and sheets in yaze, with what
// lies under each mark.
//
// Usage:
//   annotation-list [--project-context=<project.yaze>|--annotations=<file>]
//           [--target=room:0x25] [--status=open|addressed|closed]
//           [--rom=<rom>] [--format=json|text]
//
// A map annotation lists the Tile16 cells it covers. A room annotation lists
// the room objects and sprites whose footprint it touches; that needs a ROM
// (--rom, or the global --rom flag). Without one the annotation is still
// listed, with `contents_available` false.
class AnnotationListCommandHandler : public resources::CommandHandler {
 public:
  std::string GetName() const override { return "annotation-list"; }
  std::string GetDescription() const {
    return "List canvas annotations with the objects, sprites or Tile16 cells "
           "under each mark";
  }
  std::string GetUsage() const override {
    return "annotation-list "
           "[--project-context=<project.yaze>|--annotations=<file>] "
           "[--target=room:0x25] [--status=open|addressed|closed] "
           "[--rom=<rom>] [--format=<json|text>]";
  }

  Descriptor Describe() const override {
    auto descriptor = resources::CommandHandler::Describe();
    descriptor.summary =
        "List the notes drawn on dungeon rooms, overworld maps and graphics "
        "sheets in yaze. Each room annotation reports the objects and sprites "
        "under its shapes; each map annotation reports its Tile16 cells.";
    descriptor.entries = {
        {"project-context",
         "Project file or .yazeproj bundle; annotations.json is read from "
         "beside it.",
         ""},
        {"annotations", "Read this annotations.json instead.", ""},
        {"target",
         "Only this canvas: room:<id>, map:<id> or sheet:<id> (decimal or "
         "0x hex).",
         ""},
        {"status", "Only annotations with this status.", ""},
        {"rom",
         "ROM used to find the objects and sprites under room annotations.",
         ""},
    };
    return descriptor;
  }

  bool RequiresRom() const override { return false; }

  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override;

  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;

 private:
  std::string GetDefaultFormat() const override { return "json"; }
  std::string GetOutputTitle() const override { return "Annotations"; }
};

// Adds an agent reply to an annotation.
//
// Usage:
//   annotation-reply --id=<id> --text=<text>
//           [--project-context=<project.yaze>|--annotations=<file>]
//           [--status=open|addressed] [--link=<proposal or commit>]
//           [--author=<name>]
//
// `closed` is refused: only the project owner closes an annotation, in yaze.
class AnnotationReplyCommandHandler : public resources::CommandHandler {
 public:
  std::string GetName() const override { return "annotation-reply"; }
  std::string GetDescription() const {
    return "Reply to a canvas annotation and optionally mark it addressed";
  }
  std::string GetUsage() const override {
    return "annotation-reply --id=<id> --text=<text> "
           "[--project-context=<project.yaze>|--annotations=<file>] "
           "[--status=open|addressed] [--link=<proposal or commit>] "
           "[--author=<name>]";
  }

  Descriptor Describe() const override {
    auto descriptor = resources::CommandHandler::Describe();
    descriptor.summary =
        "Append a reply to one canvas annotation. Writes annotations.json "
        "only. --status=addressed tells the project owner the note was "
        "handled; closing is done in yaze.";
    descriptor.entries = {
        {"id", "Annotation id from annotation-list.", ""},
        {"text", "Reply text.", ""},
        {"status", "New status: open or addressed. closed is refused.", ""},
        {"link", "Proposal file, commit or URL the reply refers to.", ""},
        {"author", "Reply author; default \"agent\".", ""},
        {"project-context",
         "Project file or .yazeproj bundle; annotations.json is beside it.",
         ""},
        {"annotations", "Write this annotations.json instead.", ""},
    };
    return descriptor;
  }

  bool RequiresRom() const override { return false; }

  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override;

  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;

 private:
  std::string GetDefaultFormat() const override { return "json"; }
  std::string GetOutputTitle() const override { return "Annotation Reply"; }
};

}  // namespace handlers
}  // namespace cli
}  // namespace yaze

#endif  // YAZE_SRC_CLI_HANDLERS_GAME_ANNOTATION_COMMANDS_H_
