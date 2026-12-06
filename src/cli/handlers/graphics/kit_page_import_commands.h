#ifndef YAZE_SRC_CLI_HANDLERS_GRAPHICS_KIT_PAGE_IMPORT_COMMANDS_H_
#define YAZE_SRC_CLI_HANDLERS_GRAPHICS_KIT_PAGE_IMPORT_COMMANDS_H_

#include <filesystem>
#include <string>
#include <vector>

#include "absl/status/statusor.h"
#include "cli/service/resources/command_handler.h"

namespace yaze {
namespace cli {
namespace handlers {

// Code root that holds Data/graphics/yaze_editable_manifest.json: the path
// itself (an Oracle checkout), or the code_folder of a project bundle
// (<bundle>.yazeproj/project.yaze or a project.yaze file).
absl::StatusOr<std::filesystem::path> ResolveKitCodeRoot(
    const std::filesystem::path& project);

// Parses "9C,9E,A6-A7" (hex character indices, 0x optional) in order.
absl::StatusOr<std::vector<int>> ParseKitCharList(const std::string& text);

/**
 * @brief Write named 8x8 characters of a kit's yaze 4bpp page
 * (`yaze_4bpp_bin` in Data/graphics/yaze_editable_manifest.json) from an
 * indexed PNG. The PNG is either the whole page (128 px wide, cells at their
 * own positions) or exactly the named cells in order, left to right and top
 * to bottom. Only the named characters change. Any pixel index above 7, or
 * outside the asset's allowed indices, is refused. --dry-run reports the
 * change; --write replaces the page atomically, reads it back and reports
 * SHA-256 before and after. Run `kit_hand_edits.py yaze-sync <kit>` next to
 * pin the characters and rebuild the kit streams.
 */
class KitPageImportCommandHandler : public resources::CommandHandler {
 public:
  std::string GetName() const override { return "kit-page-import"; }
  std::string GetUsage() const override {
    return "kit-page-import --project <bundle|repo> --asset <kit id> "
           "--png <indexed PNG> --chars <hex,hex,...> (--dry-run | --write)";
  }
  std::string GetDefaultFormat() const override { return "json"; }
  std::string GetOutputTitle() const override { return "Kit Page Import"; }
  bool RequiresRom() const override { return false; }
  Descriptor Describe() const override;
  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override;
  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
};

}  // namespace handlers
}  // namespace cli
}  // namespace yaze

#endif  // YAZE_SRC_CLI_HANDLERS_GRAPHICS_KIT_PAGE_IMPORT_COMMANDS_H_
