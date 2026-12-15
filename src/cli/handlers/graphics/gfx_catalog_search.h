#ifndef YAZE_CLI_HANDLERS_GRAPHICS_GFX_CATALOG_SEARCH_H_
#define YAZE_CLI_HANDLERS_GRAPHICS_GFX_CATALOG_SEARCH_H_

#include "cli/service/resources/command_handler.h"

namespace yaze::cli {

class GfxCatalogSearchCommandHandler : public resources::CommandHandler {
 public:
  std::string GetName() const override { return "gfx-catalog-search"; }
  std::string GetUsage() const override {
    return "gfx-catalog-search --catalog <file.json> --query <terms> "
           "[--limit 1..100] [--format json|text]";
  }
  std::string GetDefaultFormat() const override { return "json"; }
  std::string GetOutputTitle() const override { return "Art Catalog search"; }
  bool RequiresRom() const override { return false; }
  Descriptor Describe() const override {
    Descriptor desc;
    desc.display_name = GetName();
    desc.summary =
        "Find existing art by game, name, material or source in a "
        "Yaze or MCGFX catalog. Metadata only.";
    return desc;
  }
  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override;
  absl::Status Execute(Rom*, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
};

}  // namespace yaze::cli
#endif  // YAZE_CLI_HANDLERS_GRAPHICS_GFX_CATALOG_SEARCH_H_
