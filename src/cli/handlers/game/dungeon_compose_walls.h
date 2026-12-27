#ifndef YAZE_CLI_HANDLERS_GAME_DUNGEON_COMPOSE_WALLS_H_
#define YAZE_CLI_HANDLERS_GAME_DUNGEON_COMPOSE_WALLS_H_

#include "cli/service/resources/command_handler.h"

namespace yaze::cli::handlers {
class DungeonComposeWalls : public resources::CommandHandler {
 public:
  std::string GetName() const override { return "dungeon-compose-walls"; }
  std::string GetUsage() const override {
    return "dungeon-compose-walls --room=<hex> [--outline='x,y;x,y;...'] "
           "[--strip-door-surrounds] [--open] [--family=upper|lower] "
           "[--bg=bg1|bg2 | --list=0|1|2] "
           "[--stairs='north,x,y;south,x,y'] [--protect='x,y,w,h;...'] "
           "[--replace=i,j,...] [--oracle-rails [--rail-margin=n]] "
           "[--surface=material|--floor-fill] [--interior-only] [--use-layout] "
           "[--dress=bedroom|rug|furnishings --donor=hex --sample=x,y,w,h "
           "[--at=x,y] [--access-entrance=hex|--access-door=index|--scenery]] "
           "--format=json";
  }
  Descriptor Describe() const override;
  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override;
  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;

 private:
  std::string GetOutputTitle() const override { return ""; }
  std::string GetDefaultFormat() const override { return "json"; }
};
}  // namespace yaze::cli::handlers
#endif
