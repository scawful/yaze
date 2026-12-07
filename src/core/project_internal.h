#ifndef YAZE_CORE_PROJECT_INTERNAL_H_
#define YAZE_CORE_PROJECT_INTERNAL_H_

#include "core/project.h"
#include "core/project_sections.h"
#include "core/project_workspace.h"
#include "core/sprite_asset_json.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iterator>
#include <sstream>
#include <stdexcept>

#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "app/gui/core/icons.h"
#include "core/compiled_build_receipt.h"
#include "core/expanded_overworld_terrain_document.h"
#include "core/native_save_receipt.h"
#include "core/source_artifact_publisher.h"
#include "rom/expanded_tables_descriptor.h"
#include "rom/rom.h"
#include "rom/snes.h"
#include "util/file_util.h"
#include "util/json.h"
#include "util/log.h"
#include "util/macro.h"
#include "util/platform_paths.h"
#include "yaze_config.h"
#include "zelda3/dungeon/custom_object.h"
#include "zelda3/dungeon/custom_object_authoring.h"
#include "zelda3/dungeon/dungeon_rom_addresses.h"
#include "zelda3/dungeon/dungeon_wall_kit_metadata.h"
#include "zelda3/gfx_sheet_storage.h"
#include "zelda3/overworld/overworld_layout.h"
#include "zelda3/overworld/overworld_version_helper.h"
#include "zelda3/resource_labels.h"

#if defined(YAZE_WITH_Z3DK) && __has_include("z3dk_core/config.h")
#include "z3dk_core/config.h"
#endif

#ifdef __EMSCRIPTEN__
#include "app/platform/wasm/wasm_storage.h"
#elif defined(_WIN32)
#include <windows.h>
#ifdef ERROR
#undef ERROR
#endif
#else
#include <unistd.h>
#endif

// #ifdef YAZE_ENABLE_JSON_PROJECT_FORMAT
// #include "nlohmann/json.hpp"
// using json = nlohmann::json;
// #endif

namespace yaze {
namespace project {
namespace project_internal {

std::pair<std::string, std::string> ParseKeyValue(const std::string& line);
std::string NormalizeDescriptorPath(const std::string& path);
std::optional<uint32_t> ParseHexUint32(const std::string& value);
void MigrateGfxGroupLabelKeys(
    std::unordered_map<std::string,
                       std::unordered_map<std::string, std::string>>& labels);

}  // namespace project_internal
}  // namespace project
}  // namespace yaze

#endif  // YAZE_CORE_PROJECT_INTERNAL_H_
