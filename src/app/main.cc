#if __APPLE__
#include "app/platform/app_delegate.h"
#endif

#ifdef __EMSCRIPTEN__
#include <emscripten.h>
#include "app/platform/wasm/wasm_bootstrap.h"
#include "app/platform/wasm/wasm_collaboration.h"
#endif

#define IMGUI_DEFINE_MATH_OPERATORS
#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <set>
#include <thread>
#include <utility>
#include <vector>

#if defined(__APPLE__)
#include <TargetConditionals.h>
#endif

#include "absl/debugging/symbolize.h"
#include "absl/strings/ascii.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "app/application.h"
#include "app/controller.h"
#include "app/editor/editor_manager.h"
#include "app/emu/debug/symbol_provider.h"
#include "app/emu/render/underworld_tile_type_replay.h"
#include "app/startup_flags.h"
#if !defined(__EMSCRIPTEN__) && defined(YAZE_HTTP_API_ENABLED)
#include "app/service/editor_http_server.h"
#endif
#include "core/features.h"
#include "core/project_workspace.h"
#include "core/proposal_workspace.h"
#include "util/build_identity.h"
#include "util/crash_handler.h"
#include "util/flag.h"
#include "util/log.h"
#include "util/platform_paths.h"
#include "yaze.h"
#include "zelda3/dungeon/dungeon_spawn_point.h"

// ============================================================================
// Global Accessors for WASM Integration
DEFINE_FLAG(std::string, log_file, "", "Output log file path for debugging.");
DEFINE_FLAG(std::string, rom_file, "", "ROM file to load on startup.");
DEFINE_FLAG(bool, debug, false, "Enable debug logging and verbose output.");
DEFINE_FLAG(std::string, log_level, "info",
            "Minimum log level: debug, info, warn, error, or fatal.");
DEFINE_FLAG(bool, log_to_console, false,
            "Mirror logs to stderr even when writing to a file.");
DEFINE_FLAG(
    std::string, log_categories, "",
    "Comma-separated list of log categories to enable or disable. "
    "Prefix with '-' to disable a category. "
    "Example: \"Room,DungeonEditor\" (allowlist) or \"-Input,-Graphics\" "
    "(blocklist).");

// Navigation flags
DEFINE_FLAG(
    std::string, editor, "",
    "The editor to open on startup (e.g., Dungeon, Overworld, Assembly).");

DEFINE_FLAG(std::string, open_panels, "",
            "Comma-separated list of panel IDs to open (e.g. "
            "'dungeon.room_list,emulator.cpu_debugger')");

// UI visibility flags
DEFINE_FLAG(std::string, startup_welcome, "auto",
            "Welcome screen behavior at startup: auto, show, or hide.");
DEFINE_FLAG(std::string, startup_dashboard, "auto",
            "Dashboard panel behavior at startup: auto, show, or hide.");
DEFINE_FLAG(std::string, startup_sidebar, "auto",
            "Panel sidebar visibility at startup: auto, show, or hide.");
DEFINE_FLAG(std::string, asset_mode, "auto",
            "Asset load mode: auto, full, or lazy.");

DEFINE_FLAG(int, room, -1, "Open Dungeon Editor at specific room ID (0-295).");
DEFINE_FLAG(std::string, rooms, "",
            "Comma-separated dungeon room IDs to open in lightweight modular "
            "viewports (up to 4).");
DEFINE_FLAG(int, graphics_entrance, -1,
            "Dungeon graphics entrance slot (0-262; 0-6: spawn points, "
            "7 + regular entrance ID; -1: automatic).");
DEFINE_FLAG(std::string, proposal, "",
            "Open a prepared editable proposal packet in its focused editor.");
DEFINE_FLAG(int, map, -1,
            "Open Overworld Editor at a map supported by the loaded project.");

// AI Agent API flags
DEFINE_FLAG(bool, enable_api, false, "Enable the AI Agent API server.");
DEFINE_FLAG(bool, editor_control, false,
            "Enable guarded editor commands on the loopback HTTP API.");
DEFINE_FLAG(bool, enable_remote_api, false,
            "Expose the Bearer-authenticated remote companion HTTP API.");
DEFINE_FLAG(
    std::string, auth_token_file, "",
    "Path to Bearer auth token file (default: ~/.yaze/remote-api.token).");
DEFINE_FLAG(std::string, board_proxy_url, "http://127.0.0.1:55260",
            "Loopback upstream URL for /api/v1/board/* reverse proxy.");
DEFINE_FLAG(int, api_port, 8080, "Port for the AI Agent API server.");
DEFINE_FLAG(bool, follow_agent_rom_updates, false,
            "Automatically reload the ROM from disk when modified externally "
            "and the session has no unsaved edits.");

DEFINE_FLAG(bool, headless, false,
            "Run in headless mode without a GUI window.");
DEFINE_FLAG(bool, service, false,
            "Run in service mode (GUI backend initialized but window hidden).");
DEFINE_FLAG(
    bool, server, false,
    "Run in server mode (implies --enable_api, --enable_test_harness). "
    "Defaults to --headless unless --service or --no-headless is specified.");

#ifdef YAZE_WITH_GRPC
// gRPC test harness flags
DEFINE_FLAG(bool, enable_test_harness, false,
            "Start gRPC test harness server for automated GUI testing.");

DEFINE_FLAG(int, test_harness_port, 50052,
            "Port for Unified gRPC server (default: 50052).");
DEFINE_FLAG(std::string, backend, "internal",
            "Emulator backend for gRPC service: 'internal' or 'mesen'.");
#endif

// Symbol Export Flags
DEFINE_FLAG(std::string, export_symbols, "",
            "Export symbols to file (requires --rom_file).");
DEFINE_FLAG(std::string, symbol_format, "mesen",
            "Format for symbol export: mesen, wla, asar, bsnes.");
DEFINE_FLAG(std::string, load_symbols, "",
            "Load symbol file (.mlb, .sym, .asm) on startup.");
DEFINE_FLAG(std::string, load_asar_symbols, "",
            "Load Asar symbols from directory on startup.");
DEFINE_FLAG(bool, export_symbols_fast, false,
            "Export symbols without initializing UI. Requires --load_symbols "
            "or --load_asar_symbols.");

// ============================================================================
// Global Accessors for WASM Integration
// These are used by yaze_debug_inspector.cc and wasm_terminal_bridge.cc
// ============================================================================
namespace yaze {
namespace emu {
class Emulator;
}
namespace editor {
class EditorManager;
}
}  // namespace yaze

namespace yaze::app {

yaze::emu::Emulator* GetGlobalEmulator() {
  auto* ctrl = yaze::Application::Instance().GetController();
  if (ctrl && ctrl->editor_manager()) {
    return &ctrl->editor_manager()->emulator();
  }
  return nullptr;
}

yaze::editor::EditorManager* GetGlobalEditorManager() {
  auto* ctrl = yaze::Application::Instance().GetController();
  if (ctrl) {
    return ctrl->editor_manager();
  }
  return nullptr;
}

}  // namespace yaze::app

namespace {

yaze::util::LogLevel ParseLogLevelFlag(const std::string& raw_level,
                                       bool debug_flag) {
  if (debug_flag) {
    return yaze::util::LogLevel::YAZE_DEBUG;
  }

  const std::string lower = absl::AsciiStrToLower(raw_level);
  if (lower == "debug") {
    return yaze::util::LogLevel::YAZE_DEBUG;
  }
  if (lower == "warn" || lower == "warning") {
    return yaze::util::LogLevel::WARNING;
  }
  if (lower == "error") {
    return yaze::util::LogLevel::ERROR;
  }
  if (lower == "fatal") {
    return yaze::util::LogLevel::FATAL;
  }
  return yaze::util::LogLevel::INFO;
}

std::set<std::string> ParseLogCategories(const std::string& raw) {
  std::set<std::string> categories;
  for (absl::string_view token :
       absl::StrSplit(raw, ',', absl::SkipWhitespace())) {
    if (!token.empty()) {
      categories.insert(std::string(absl::StripAsciiWhitespace(token)));
    }
  }
  return categories;
}

const char* LogLevelToString(yaze::util::LogLevel level) {
  switch (level) {
    case yaze::util::LogLevel::YAZE_DEBUG:
      return "debug";
    case yaze::util::LogLevel::INFO:
      return "info";
    case yaze::util::LogLevel::WARNING:
      return "warn";
    case yaze::util::LogLevel::ERROR:
      return "error";
    case yaze::util::LogLevel::FATAL:
      return "fatal";
  }
  return "info";
}

std::vector<std::string> ParseCommaList(const std::string& raw) {
  std::vector<std::string> tokens;
  for (absl::string_view token :
       absl::StrSplit(raw, ',', absl::SkipWhitespace())) {
    if (!token.empty()) {
      tokens.emplace_back(absl::StripAsciiWhitespace(token));
    }
  }
  return tokens;
}

std::vector<int> ParseRoomIdList(const std::string& raw) {
  std::vector<int> rooms;
  for (absl::string_view token :
       absl::StrSplit(raw, ',', absl::SkipWhitespace())) {
    token = absl::StripAsciiWhitespace(token);
    if (token.empty()) {
      continue;
    }
    int base = 10;
    if (token.size() >= 2 && token[0] == '0' &&
        (token[1] == 'x' || token[1] == 'X')) {
      token.remove_prefix(2);
      base = 16;
    } else if (token[0] == '$') {
      token.remove_prefix(1);
      base = 16;
    }
    if (token.empty()) {
      continue;
    }
    int value = 0;
    bool valid = true;
    for (char ch : token) {
      int digit = -1;
      if (ch >= '0' && ch <= '9') {
        digit = ch - '0';
      } else if (base == 16 && ch >= 'a' && ch <= 'f') {
        digit = 10 + (ch - 'a');
      } else if (base == 16 && ch >= 'A' && ch <= 'F') {
        digit = 10 + (ch - 'A');
      }
      if (digit < 0 || digit >= base) {
        valid = false;
        break;
      }
      value = value * base + digit;
      if (value >= 296) {
        valid = false;
        break;
      }
    }
    if (!valid || value < 0 || value >= 296) {
      continue;
    }
    if (std::find(rooms.begin(), rooms.end(), value) == rooms.end()) {
      rooms.push_back(value);
      if (rooms.size() >= 4) {
        break;
      }
    }
  }
  return rooms;
}

// Handles --help/-h and --version before normal flag parsing so they work
// regardless of any other arguments. Returns true if handled (caller exits).
bool HandleHelpOrVersion(int argc, char** argv) {
  for (int i = 1; i < argc; ++i) {
    const std::string arg = argv[i];
    if (arg == "--version") {
      const auto build = yaze::util::ResolveBuildIdentity();
      std::cout << "yaze " << build.FormatSummary() << "\n";
      return true;
    }
    if (arg == "--help" || arg == "-h") {
      const auto build = yaze::util::ResolveBuildIdentity();
      std::cout << argv[0] << " (yaze " << build.FormatSummary() << ")\n"
                << "Usage: " << argv[0] << " [flags]\n\nFlags:\n";
      auto flags = yaze::util::global_flag_registry()->AllFlags();
      std::sort(flags.begin(), flags.end(),
                [](const yaze::util::IFlag* a, const yaze::util::IFlag* b) {
                  return a->name() < b->name();
                });
      for (const auto* flag : flags) {
        std::cout << "  " << flag->name() << "\n      " << flag->help() << "\n";
      }
      return true;
    }
  }
  return false;
}

#if defined(__APPLE__) && !TARGET_OS_IPHONE
void AppendPathSegmentIfMissing(std::string* path_var,
                                const std::string& segment) {
  if (segment.empty()) {
    return;
  }
  for (absl::string_view part : absl::StrSplit(*path_var, ':')) {
    if (part == segment) {
      return;
    }
  }
  if (path_var->empty()) {
    *path_var = segment;
  } else {
    *path_var = segment + ":" + *path_var;
  }
}

void EnsureMacGuiPath() {
  const char* current_path = std::getenv("PATH");
  std::string updated = current_path ? current_path : "";
  AppendPathSegmentIfMissing(&updated, "/opt/homebrew/bin");
  if (const char* home = std::getenv("HOME");
      home != nullptr && *home != '\0') {
    AppendPathSegmentIfMissing(
        &updated, (std::filesystem::path(home) / ".local" / "bin").string());
  }
  setenv("PATH", updated.c_str(), /*overwrite=*/1);
}
#endif

}  // namespace

#if defined(__APPLE__) && !TARGET_OS_IPHONE
namespace yaze::platform {
std::string TakeCocoaStartupPath();
}  // namespace yaze::platform
#endif

void TickFrame() {
  yaze::Application::Instance().Tick();
}

// Helper Functions

void SetupCrashHandling() {
#ifndef __EMSCRIPTEN__
  yaze::util::CrashHandler::Initialize(YAZE_VERSION_STRING);
  yaze::util::CrashHandler::CleanupOldLogs(5);
#endif
}

yaze::util::LogLevel ResolveLogConfig(bool debug_flag,
                                      bool log_to_console_flag) {
  yaze::util::LogLevel log_level =
      ParseLogLevelFlag(FLAGS_log_level->Get(), debug_flag);
  std::set<std::string> log_categories =
      ParseLogCategories(FLAGS_log_categories->Get());

  std::string log_path = FLAGS_log_file->Get();
  if (log_path.empty()) {
    auto logs_dir = yaze::util::PlatformPaths::GetAppDataSubdirectory("logs");
    if (logs_dir.ok()) {
      log_path = (*logs_dir / "yaze.log").string();
    }
  }

  yaze::util::LogManager::instance().configure(log_level, log_path,
                                               log_categories);

  if (debug_flag || log_to_console_flag) {
    yaze::core::FeatureFlags::get().kLogToConsole = true;
  }
  if (debug_flag) {
    LOG_INFO("Main", "🚀 YAZE started in debug mode");
  }
  LOG_INFO("Main",
           "Logging configured (level=%s, file=%s, console=%s, categories=%zu)",
           LogLevelToString(log_level),
           log_path.empty() ? "<stderr>" : log_path.c_str(),
           (debug_flag || log_to_console_flag) ? "on" : "off",
           log_categories.size());
  return log_level;
}

yaze::AppConfig BuildAppConfig(yaze::util::LogLevel log_level,
                               std::string log_path) {
  yaze::AppConfig config;

  bool server_mode = FLAGS_server->Get();
  bool service_mode = FLAGS_service->Get();

  config.headless = FLAGS_headless->Get() || (server_mode && !service_mode);
  config.service_mode = service_mode;
  config.editor_control = FLAGS_editor_control->Get();
  config.enable_remote_api = FLAGS_enable_remote_api->Get();
  config.auth_token_file = FLAGS_auth_token_file->Get();
  config.board_proxy_url = FLAGS_board_proxy_url->Get();
  config.enable_api = FLAGS_enable_api->Get() || server_mode || service_mode ||
                      config.editor_control || config.enable_remote_api;

#ifdef YAZE_WITH_GRPC
  config.enable_test_harness =
      FLAGS_enable_test_harness->Get() || server_mode || service_mode;
  config.test_harness_port = FLAGS_test_harness_port->Get();
  config.backend = FLAGS_backend->Get();
#endif

  config.rom_file = FLAGS_rom_file->Get();
  config.log_file = log_path;
  config.debug = (log_level == yaze::util::LogLevel::YAZE_DEBUG);
  config.log_categories = FLAGS_log_categories->Get();
  config.startup_editor = FLAGS_editor->Get();
  config.jump_to_room = FLAGS_room->Get();
  config.jump_to_rooms = ParseRoomIdList(FLAGS_rooms->Get());
  config.follow_agent_rom_updates = FLAGS_follow_agent_rom_updates->Get() ||
                                    !FLAGS_proposal->Get().empty() ||
                                    !config.jump_to_rooms.empty();
  config.graphics_entrance = FLAGS_graphics_entrance->Get();
  config.jump_to_map = FLAGS_map->Get();
  config.api_port = FLAGS_api_port->Get();

  config.welcome_mode =
      yaze::StartupVisibilityFromString(FLAGS_startup_welcome->Get());
  config.dashboard_mode =
      yaze::StartupVisibilityFromString(FLAGS_startup_dashboard->Get());
  config.sidebar_mode =
      yaze::StartupVisibilityFromString(FLAGS_startup_sidebar->Get());
  config.asset_load_mode =
      yaze::AssetLoadModeFromString(FLAGS_asset_mode->Get());
  if (config.asset_load_mode == yaze::AssetLoadMode::kAuto) {
    config.asset_load_mode = (config.headless || server_mode || service_mode)
                                 ? yaze::AssetLoadMode::kLazy
                                 : yaze::AssetLoadMode::kFull;
  }

  if (!FLAGS_open_panels->Get().empty()) {
    config.open_panels = ParseCommaList(FLAGS_open_panels->Get());
  }
  return config;
}

bool RunSymbolExportFastPath() {
  if (!FLAGS_export_symbols->Get().empty() &&
      FLAGS_export_symbols_fast->Get()) {
    yaze::emu::debug::SymbolProvider symbols;
    bool loaded = false;

    if (!FLAGS_load_symbols->Get().empty()) {
      LOG_INFO("Main", "Loading symbols from %s...",
               FLAGS_load_symbols->Get().c_str());
      auto status = symbols.LoadSymbolFile(FLAGS_load_symbols->Get());
      if (!status.ok()) {
        LOG_ERROR("Main", "Failed to load symbols: %s",
                  status.ToString().c_str());
      } else {
        loaded = true;
      }
    }

    if (!FLAGS_load_asar_symbols->Get().empty()) {
      LOG_INFO("Main", "Loading Asar symbols from %s...",
               FLAGS_load_asar_symbols->Get().c_str());
      auto status =
          symbols.LoadAsarAsmDirectory(FLAGS_load_asar_symbols->Get());
      if (!status.ok()) {
        LOG_ERROR("Main", "Failed to load Asar symbols: %s",
                  status.ToString().c_str());
      } else {
        loaded = true;
      }
    }

    if (!loaded) {
      LOG_ERROR(
          "Main",
          "No symbols loaded. Use --load_symbols or --load_asar_symbols.");
      return false;
    }

    LOG_INFO("Main", "Exporting symbols to %s...",
             FLAGS_export_symbols->Get().c_str());
    yaze::emu::debug::SymbolFormat format =
        yaze::emu::debug::SymbolFormat::kMesen;
    std::string format_str = absl::AsciiStrToLower(FLAGS_symbol_format->Get());
    if (format_str == "asar")
      format = yaze::emu::debug::SymbolFormat::kAsar;
    else if (format_str == "wla")
      format = yaze::emu::debug::SymbolFormat::kWlaDx;
    else if (format_str == "bsnes")
      format = yaze::emu::debug::SymbolFormat::kBsnes;

    auto export_or = symbols.ExportSymbols(format);
    if (export_or.ok()) {
      std::ofstream out(FLAGS_export_symbols->Get());
      if (out.is_open()) {
        out << *export_or;
        LOG_INFO("Main", "Symbols exported successfully (fast path)");
        return true;
      }
      LOG_ERROR("Main", "Failed to open output file: %s",
                FLAGS_export_symbols->Get().c_str());
      return false;
    }
    LOG_ERROR("Main", "Failed to export symbols: %s",
              export_or.status().ToString().c_str());
    return false;
  }
  return false;
}

// Main Entry Point

#if defined(MACOS) && defined(YAZE_WITH_JSON) && defined(YAZE_HTTP_API_ENABLED)
int RenderInternalSavedPage(int argc, char** argv);
#endif
int main(int argc, char** argv) {
#if defined(MACOS) && defined(YAZE_WITH_JSON) && defined(YAZE_HTTP_API_ENABLED)
  if (argc > 1 && std::string_view(argv[1]) == "--internal-saved-page") {
    return RenderInternalSavedPage(argc - 1, argv + 1);
  }
#endif
  absl::InitializeSymbolizer(argv[0]);

  if (HandleHelpOrVersion(argc, argv)) {
    return EXIT_SUCCESS;
  }

  SetupCrashHandling();
  // Room collision runs a ROM's own tile-type hooks (Oracle wall kits).
  yaze::emu::RegisterUnderworldTileTypeReplayer();

  // A dock item or .command launcher can be newer than this build and pass a
  // flag it does not define. A GUI launch warns and opens anyway; headless,
  // service, server and symbol-export runs still exit on an unknown flag.
  yaze::util::FlagParserOptions parser_options;
  parser_options.ignore_unknown_flags = !yaze::IsScriptedLaunch(
      std::vector<std::string>(argv + std::min(argc, 1), argv + argc));
  yaze::util::FlagParser parser(yaze::util::global_flag_registry(),
                                parser_options);
  RETURN_IF_EXCEPTION(parser.Parse(argc, argv));

#if defined(__APPLE__) && !TARGET_OS_IPHONE
  EnsureMacGuiPath();
#endif

  if (FLAGS_proposal->Get().empty() && FLAGS_rom_file->Get().empty() &&
      !FLAGS_rom_file->specified() && !FLAGS_headless->Get() &&
      !FLAGS_server->Get() && !FLAGS_service->Get()) {
    std::string cli_open_target;
    for (int i = 1; i < argc; ++i) {
      if (!argv[i] || argv[i][0] == '\0' || argv[i][0] == '-') {
        continue;
      }
      const std::filesystem::path candidate(argv[i]);
      const std::string ext =
          absl::AsciiStrToLower(candidate.extension().string());
      if (ext == ".yazeproj" || ext == ".yaze" || ext == ".zsproj" ||
          ext == ".sfc" || ext == ".smc") {
        std::error_code ec;
        if (std::filesystem::exists(candidate, ec) && !ec) {
          cli_open_target = candidate.string();
          break;
        }
      }
    }
    if (!cli_open_target.empty()) {
      FLAGS_rom_file->SetValue(cli_open_target);
    } else {
#if defined(__APPLE__) && !TARGET_OS_IPHONE
      // Receive any Finder/Dock Apple Event path (e.g. double-clicked .yazeproj)
      // before falling back to last-session restore, applying [workspace] env
      // vars, or inspecting [rom] editor_control=true.
      yaze_initialize_cocoa();
      const std::string cocoa_open_target =
          yaze::platform::TakeCocoaStartupPath();
      if (!cocoa_open_target.empty()) {
        FLAGS_rom_file->SetValue(cocoa_open_target);
      } else
#endif
          if (std::getenv("YAZE_APP_DATA_DIR") == nullptr &&
              !(FLAGS_startup_welcome->specified() &&
                FLAGS_startup_welcome->Get() == "show")) {
        const std::string last_project =
            yaze::project::ReadGlobalLastProjectPath();
        if (!last_project.empty()) {
          std::error_code ec;
          const auto descriptor =
              yaze::project::ProjectFileForPath(last_project);
          if (std::filesystem::exists(descriptor, ec) && !ec) {
            FLAGS_rom_file->SetValue(last_project);
          }
        }
      }
    }
  }

  // A project opened from the command line may name its own app-data,
  // proposal and sandbox roots ([workspace] in project.yaze). Apply them
  // before anything resolves the app data directory (logs, recents).
  std::vector<std::pair<std::string, std::string>> project_workspace_env;
  if (FLAGS_proposal->Get().empty() && !FLAGS_rom_file->Get().empty()) {
    project_workspace_env =
        yaze::project::ApplyProjectWorkspaceEnvironment(FLAGS_rom_file->Get());
  }

  // Set up logging
  const bool debug_flag = FLAGS_debug->Get();
  const bool log_to_console_flag = FLAGS_log_to_console->Get();
  auto log_level = ResolveLogConfig(debug_flag, log_to_console_flag);
  std::string log_path = FLAGS_log_file->Get();
  if (log_path.empty()) {
    auto logs_dir = yaze::util::PlatformPaths::GetAppDataSubdirectory("logs");
    if (logs_dir.ok()) {
      log_path = (*logs_dir / "yaze.log").string();
    }
  }

  for (const auto& [name, value] : project_workspace_env) {
    LOG_INFO("Main", "Project workspace: %s=%s", name.c_str(), value.c_str());
  }
  // Repeat the stderr warning in yaze.log: a dock launch has no terminal.
  for (const auto& flag : parser.ignored_flags()) {
    LOG_WARN("Main",
             "Ignored unrecognized flag %s: this yaze build does not define "
             "it (launcher newer than the installed build?)",
             flag.c_str());
  }

  // Build AppConfig from flags
  auto config = BuildAppConfig(log_level, log_path);
  // A project opened from the command line may turn on editor control
  // ([rom] editor_control=true). An explicit --editor_control flag wins.
  if (FLAGS_proposal->Get().empty() && !FLAGS_rom_file->Get().empty()) {
    const bool project_editor_control = yaze::project::ReadProjectEditorControl(
        yaze::project::ProjectFileForPath(FLAGS_rom_file->Get()));
    config.editor_control = yaze::project::ResolveEditorControl(
        FLAGS_editor_control->specified(), FLAGS_editor_control->Get(),
        project_editor_control);
    if (config.editor_control) {
      config.enable_api = true;
    }
    if (project_editor_control && !FLAGS_editor_control->specified()) {
      LOG_INFO("Main", "Editor control on (project setting)");
    }
  }
  if (!FLAGS_proposal->Get().empty()) {
    const auto proposal =
        yaze::core::LoadProposalWorkspace(FLAGS_proposal->Get());
    if (!proposal.ok()) {
      std::cerr << "Proposal: " << proposal.status().message() << '\n';
      return EXIT_FAILURE;
    }
    config.rom_file = proposal->project_file.string();
    config.startup_editor =
        proposal->domain == "dungeon" ? "Dungeon" : "Overworld";
    config.jump_to_room = proposal->domain == "dungeon" ? proposal->target : -1;
    config.jump_to_map =
        proposal->domain == "overworld" ? proposal->target : -1;
    config.graphics_entrance = proposal->graphics_entrance_slot;
    config.welcome_mode = yaze::StartupVisibility::kHide;
    config.dashboard_mode = yaze::StartupVisibility::kHide;
    config.sidebar_mode = yaze::StartupVisibility::kHide;
    config.open_panels = {"proposal.workbench"};
  }
  if (config.graphics_entrance < -1 ||
      config.graphics_entrance >= yaze::zelda3::kNumDungeonEntranceSlots ||
      (config.graphics_entrance >= 0 && config.jump_to_room < 0 &&
       config.jump_to_rooms.empty())) {
    std::cerr << "--graphics_entrance requires --room (or --rooms) and a "
                 "slot from 0 to 139\n";
    return EXIT_FAILURE;
  }

  // Fast symbol export path (no UI initialization)
  if (RunSymbolExportFastPath()) {
    return EXIT_SUCCESS;
  }
#if !defined(__EMSCRIPTEN__)
  // If fast export failed but was requested, and we are not emscripten, we should probably exit or continue?
  // The helper returns false if not requested OR if failed.
  // If requested and failed, it logs errors.
  // To match original logic:
  if (!FLAGS_export_symbols->Get().empty() &&
      FLAGS_export_symbols_fast->Get()) {
    return EXIT_FAILURE;
  }
#endif

#ifdef __APPLE__
  if (!config.headless) {
    return yaze_run_cocoa_app_delegate(config);
  }
#endif

#if defined(_WIN32) && !defined(__EMSCRIPTEN__)
  SDL_SetMainReady();
#endif

#ifdef __EMSCRIPTEN__
  yaze::app::wasm::InitializeWasmPlatform();

  // Store config for deferred initialization
  static yaze::AppConfig s_wasm_config = config;
  static bool s_wasm_initialized = false;

  // Main loop that handles deferred initialization for filesystem readiness
  auto WasmMainLoop = []() {
    // Wait for filesystem to be ready before initializing application
    if (!s_wasm_initialized) {
      if (yaze::app::wasm::IsFileSystemReady()) {
        LOG_INFO("Main", "Filesystem ready, initializing application...");
        yaze::Application::Instance().Initialize(s_wasm_config);
        s_wasm_initialized = true;
      } else {
        // Still waiting for filesystem - do nothing this frame
        return;
      }
    }

    // Normal tick once initialized
    TickFrame();
  };

  // Use 0 for frame rate to enable requestAnimationFrame (better performance)
  // The third parameter (1) simulates infinite loop
  emscripten_set_main_loop(WasmMainLoop, 0, 1);
#else
  // Desktop Main Loop (Linux/Windows)

  // API Server
#if defined(YAZE_HTTP_API_ENABLED)
  std::unique_ptr<yaze::cli::api::HttpServer> api_server;
#endif
#if !defined(YAZE_HTTP_API_ENABLED)
  if (config.enable_api) {
    LOG_WARN("Main",
             "HTTP API requested but not enabled at build time "
             "(set -DYAZE_ENABLE_HTTP_API=ON and rebuild).");
  }
#endif

  yaze::Application::Instance().Initialize(config);

#if defined(YAZE_HTTP_API_ENABLED)
  api_server = yaze::app::SetupEditorHttpServer(config);
#endif

  // Handle symbol loading if requested
  auto* ctrl = yaze::Application::Instance().GetController();
#if defined(YAZE_HTTP_API_ENABLED)
  if (ctrl && ctrl->editor_manager()) {
    ctrl->editor_manager()->SetEnsureHttpServerCallback(
        [&api_server, &config](bool editor_control) {
          if (api_server || !editor_control) {
            return;
          }
          yaze::AppConfig dynamic_config = config;
          dynamic_config.enable_api = true;
          dynamic_config.editor_control = true;
          api_server = yaze::app::SetupEditorHttpServer(dynamic_config);
        });
  }
#endif
  if (ctrl && ctrl->editor_manager()) {
    auto& symbols = ctrl->editor_manager()->emulator().symbol_provider();

    if (!FLAGS_load_symbols->Get().empty()) {
      LOG_INFO("Main", "Loading symbols from %s...",
               FLAGS_load_symbols->Get().c_str());
      auto status = symbols.LoadSymbolFile(FLAGS_load_symbols->Get());
      if (!status.ok()) {
        LOG_ERROR("Main", "Failed to load symbols: %s",
                  status.ToString().c_str());
      }
    }

    if (!FLAGS_load_asar_symbols->Get().empty()) {
      LOG_INFO("Main", "Loading Asar symbols from %s...",
               FLAGS_load_asar_symbols->Get().c_str());
      auto status =
          symbols.LoadAsarAsmDirectory(FLAGS_load_asar_symbols->Get());
      if (!status.ok()) {
        LOG_ERROR("Main", "Failed to load Asar symbols: %s",
                  status.ToString().c_str());
      }
    }
  }

  // Handle symbol export if requested (GUI mode)
  if (!FLAGS_export_symbols->Get().empty()) {
    LOG_INFO("Main", "Exporting symbols to %s...",
             FLAGS_export_symbols->Get().c_str());

    auto* ctrl = yaze::Application::Instance().GetController();
    if (ctrl && ctrl->editor_manager()) {
      auto* manager = ctrl->editor_manager();

      // Attempt to find symbols from the current session
      // For now, we'll assume they are in the emulator's symbol provider
      auto& symbols = manager->emulator().symbol_provider();

      yaze::emu::debug::SymbolFormat format =
          yaze::emu::debug::SymbolFormat::kMesen;
      std::string format_str =
          absl::AsciiStrToLower(FLAGS_symbol_format->Get());
      if (format_str == "asar")
        format = yaze::emu::debug::SymbolFormat::kAsar;
      else if (format_str == "wla")
        format = yaze::emu::debug::SymbolFormat::kWlaDx;
      else if (format_str == "bsnes")
        format = yaze::emu::debug::SymbolFormat::kBsnes;

      auto export_or = symbols.ExportSymbols(format);
      if (export_or.ok()) {
        std::ofstream out(FLAGS_export_symbols->Get());
        if (out.is_open()) {
          out << *export_or;
          LOG_INFO("Main", "Symbols exported successfully");
        } else {
          LOG_ERROR("Main", "Failed to open output file: %s",
                    FLAGS_export_symbols->Get().c_str());
        }
      } else {
        LOG_ERROR("Main", "Failed to export symbols: %s",
                  export_or.status().ToString().c_str());
      }
    }

#if defined(YAZE_HTTP_API_ENABLED)
    if (api_server)
      api_server->Stop();
#endif
    yaze::Application::Instance().Shutdown();
    return EXIT_SUCCESS;
  }

  if (config.headless) {
    LOG_INFO("Main", "Running in HEADLESS mode (no GUI window)");
    // Optimized headless loop
    while (yaze::Application::Instance().GetController()->IsActive()) {
      yaze::Application::Instance().Tick();
      // Sleep to reduce CPU usage in headless mode
      // 60Hz = ~16ms, but we can sleep longer if just serving API/gRPC
      std::this_thread::sleep_for(std::chrono::milliseconds(16));
    }
  } else {
    // Normal GUI loop (also used for Service Mode with hidden window)
    if (config.service_mode) {
      LOG_INFO("Main", "Running in SERVICE mode (Hidden GUI window)");
    }
    while (yaze::Application::Instance().GetController()->IsActive()) {
      TickFrame();
    }
  }

#if defined(YAZE_HTTP_API_ENABLED)
  if (api_server) {
    api_server->Stop();
  }
#endif

  yaze::Application::Instance().Shutdown();

#endif  // __EMSCRIPTEN__

  return EXIT_SUCCESS;
}
