#ifndef YAZE_CLI_HANDLERS_GAME_DUNGEON_TILE8_REPORT_H_
#define YAZE_CLI_HANDLERS_GAME_DUNGEON_TILE8_REPORT_H_

#include <string>

#include "nlohmann/json_fwd.hpp"

namespace yaze::cli::handlers {
std::string FormatDungeonTile8Report(const nlohmann::json& report);
}

#endif  // YAZE_CLI_HANDLERS_GAME_DUNGEON_TILE8_REPORT_H_
