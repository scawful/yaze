#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <iterator>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

#include "absl/flags/declare.h"
#include "absl/flags/flag.h"
#include "absl/flags/reflection.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_format.h"
#include "absl/strings/string_view.h"
#include "app/editor/editor_control_schema.h"
#include "app/emu/render/underworld_tile_type_replay.h"
#include "cli/cli.h"
#include "cli/global_flags.h"
#include "cli/service/command_registry.h"
#include "cli/util/ansi_style.h"
#include "cli/z3ed_ascii_logo.h"
#include "util/build_identity.h"
#include "util/platform_paths.h"
#include "yaze_config.h"

#ifdef YAZE_ENABLE_AGENT_CLI
#include "cli/handlers/agent_command_registration.h"
#endif

#ifdef YAZE_HTTP_API_ENABLED
#include <chrono>
#include <csignal>
#include <filesystem>
#include <memory>
#include <thread>

#include "absl/strings/match.h"
#include "absl/strings/str_replace.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "app/service/render_service.h"
#include "cli/service/api/http_server.h"
#include "core/project.h"
#include "rom/rom.h"
#include "util/macro.h"
#include "util/rom_hash.h"
#include "zelda3/game_data.h"
#endif

ABSL_DECLARE_FLAG(bool, quiet);
ABSL_DECLARE_FLAG(std::string, rom);

#ifdef YAZE_HTTP_API_ENABLED
ABSL_FLAG(int, http_port, 0, "HTTP API server port (0 = disabled)");
ABSL_FLAG(std::string, http_host, "localhost",
          "Address the HTTP API binds; localhost or 127.0.0.1 accepts "
          "connections from this machine only");
ABSL_FLAG(bool, http_allow_commands, false,
          "Serve POST /api/v1/command/execute, which runs any z3ed command, "
          "including commands that write files");
ABSL_FLAG(bool, http_allow_safe_commands, false,
          "Serve read-only allowlisted z3ed commands on POST "
          "/api/v1/command/execute even when --http_allow_commands is false");
ABSL_FLAG(std::string, http_command_allowlist,
          "rom-info,rom-validate,dungeon-describe-room,dungeon-doctor,"
          "overworld-describe-map,overworld-doctor,overworld-list-warps,"
          "sprite-list,palette-get-colors",
          "Comma-separated allowlist of read-only commands permitted by "
          "--http_allow_safe_commands");
ABSL_FLAG(std::string, project, "",
          "Project file (.yaze) or .yazeproj bundle for HTTP API proposals "
          "and canvas annotations");
ABSL_FLAG(bool, enable_remote_api, false,
          "Expose the Bearer-authenticated remote companion HTTP API");
ABSL_FLAG(std::string, auth_token_file, "",
          "Path to Bearer auth token file (default: ~/.yaze/remote-api.token)");
ABSL_FLAG(std::string, board_proxy_url, "http://127.0.0.1:55260",
          "Loopback upstream URL for /api/v1/board/* reverse proxy");
#endif

namespace {

using yaze::cli::Cli;
using yaze::cli::CommandRegistry;
using yaze::cli::GlobalOptions;
using yaze::cli::util::AnsiStyle;

int ReportFailure(const absl::Status& status, const AnsiStyle& style) {
  std::cerr << "\n"
            << style.Failure() << "Error:" << style.Reset() << " "
            << status.message() << "\n";
  std::cerr << "Use --help for usage information.\n";
  return EXIT_FAILURE;
}

int ExitCode(const absl::Status& status, const AnsiStyle& style) {
  return status.ok() ? EXIT_SUCCESS : ReportFailure(status, style);
}

void PrintVersion(const AnsiStyle& style) {
  const auto build = yaze::util::ResolveBuildIdentity();
  std::cout << yaze::cli::RenderLogo(style) << "\n";
  std::cout << "  Version " << build.FormatSummary() << "\n";
  std::cout << "  Commit:  " << build.git_sha << "\n";
  std::cout << "  Channel: " << build.channel << "\n";
  std::cout << "  Built:   " << build.built_at << "\n";
  std::cout << "  Yet Another Zelda3 Editor - Command Line Interface\n";
  std::cout << "  https://github.com/scawful/yaze\n\n";
}

Cli::Options MakeCliOptions(const AnsiStyle& style) {
  Cli::Options options;
  options.style = style;
#ifdef YAZE_ENABLE_AGENT_CLI
  options.agent_handler = &yaze::cli::handlers::HandleAgentCommand;
#endif
#ifdef YAZE_HTTP_API_ENABLED
  options.http_api_available = true;
#endif
  return options;
}

// The command line help was requested for, or an empty list for the general
// overview. std::nullopt when no help was requested.
std::optional<std::vector<std::string>> HelpRequest(
    const GlobalOptions& options) {
  if (options.help_target.has_value()) {
    return std::vector<std::string>{*options.help_target};
  }
  if (!options.show_help) {
    return std::nullopt;
  }
  if (options.positional.empty() || options.positional[0] == "help") {
    return std::vector<std::string>{};
  }
  return options.positional;
}

bool GlobalFlagParsingWorks() {
  const std::string saved_rom = absl::GetFlag(FLAGS_rom);
  const std::vector<std::string> args = {"--rom=self-test.sfc", "rom-info",
                                         "--format=json"};
  absl::StatusOr<GlobalOptions> options = yaze::cli::ParseGlobalFlags(args);
  const bool works = options.ok() &&
                     absl::GetFlag(FLAGS_rom) == "self-test.sfc" &&
                     options->positional ==
                         std::vector<std::string>{"rom-info", "--format=json"};
  absl::SetFlag(&FLAGS_rom, saved_rom);
  return works;
}

bool OverviewRenders(CommandRegistry& registry) {
  std::ostringstream out;
  Cli(registry, Cli::Options{}, out).PrintOverview();
  return !out.str().empty();
}

int RunSelfTest(const AnsiStyle& style) {
  CommandRegistry& registry = CommandRegistry::Instance();
  struct Check {
    const char* name;
    bool passed;
  };
  // Asset checks must pass from portable, bundle and FHS package layouts,
  // without depending on the source checkout.
  const Check checks[] = {
      {"Command registry populated", registry.Count() > 0},
      {"Global flag parsing", GlobalFlagParsingWorks()},
      {"Help overview renders", OverviewRenders(registry)},
      {"Agent catalogue asset available",
       yaze::util::PlatformPaths::FindAsset("agent/prompt_catalogue.yaml")
           .ok()},
      {"Overworld patch asset available",
       yaze::util::PlatformPaths::FindAsset(
           "patches/Overworld/TailMapExpansion.asm")
           .ok()},
  };

  std::cout << "\n"
            << style.Heading() << "=== z3ed Self-Test ===" << style.Reset()
            << "\n\n";
  int failed = 0;
  for (const Check& check : checks) {
    if (check.passed) {
      std::cout << "  " << style.Success() << "✓" << style.Reset();
    } else {
      std::cout << "  " << style.Failure() << "✗" << style.Reset();
      ++failed;
    }
    std::cout << " " << check.name << "\n";
  }
#ifdef YAZE_HTTP_API_ENABLED
  std::cout << "  HTTP API: compiled in\n";
#else
  std::cout << "  HTTP API: not compiled in\n";
#endif

  const int passed = static_cast<int>(std::size(checks)) - failed;
  std::cout << "\n"
            << style.Heading() << "=== Results ===" << style.Reset() << "\n";
  std::cout << "  Passed: " << style.Success() << passed << style.Reset()
            << "\n";
  std::cout << "  Failed: " << style.Failure() << failed << style.Reset()
            << "\n";

  if (failed == 0) {
    std::cout << "\n"
              << style.Success() << "All self-tests passed!" << style.Reset()
              << "\n\n";
    return EXIT_SUCCESS;
  }
  std::cout << "\n"
            << style.Failure() << "Some self-tests failed." << style.Reset()
            << "\n\n";
  return EXIT_FAILURE;
}

#ifdef YAZE_HTTP_API_ENABLED
volatile std::sig_atomic_t g_shutdown_requested = 0;

void RequestShutdown(int) {
  g_shutdown_requested = 1;
}

void WaitForShutdownSignal() {
  std::signal(SIGINT, RequestShutdown);
  std::signal(SIGTERM, RequestShutdown);
  while (g_shutdown_requested == 0) {
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
  }
}

bool IsLoopbackHost(absl::string_view host) {
  return host == "localhost" || host == "127.0.0.1";
}

bool HasNonzeroHttpPortArg(const std::vector<std::string>& args) {
  for (size_t i = 0; i < args.size(); ++i) {
    const std::string& tok = args[i];
    if (tok == "--")
      break;
    absl::string_view sv(tok);
    if (!absl::ConsumePrefix(&sv, "--"))
      continue;
    const size_t eq = sv.find('=');
    const std::string name =
        absl::StrReplaceAll(sv.substr(0, eq), {{"-", "_"}});
    if (name != "http_port")
      continue;
    std::string val;
    if (eq != absl::string_view::npos) {
      val = std::string(sv.substr(eq + 1));
    } else if (i + 1 < args.size()) {
      val = args[i + 1];
    }
    try {
      size_t pos = 0;
      const int p = std::stoi(val, &pos, 10);
      if (pos == val.size() && p > 0)
        return true;
    } catch (...) {}
  }
  return false;
}

bool IsBoolLiteral(absl::string_view token) {
  return token == "true" || token == "false" || token == "1" || token == "0";
}

absl::Status ExtractHttpGatewayFlags(std::vector<std::string>* args,
                                     bool* explicit_http_host) {
  *explicit_http_host = false;
  if (!HasNonzeroHttpPortArg(*args)) {
    return absl::OkStatus();
  }
  std::vector<std::string> remaining;
  remaining.reserve(args->size());
  for (size_t i = 0; i < args->size(); ++i) {
    const std::string& tok = (*args)[i];
    if (tok == "--") {
      remaining.insert(remaining.end(), args->begin() + i, args->end());
      break;
    }
    absl::string_view sv(tok);
    if (!absl::ConsumePrefix(&sv, "--")) {
      remaining.push_back(tok);
      continue;
    }
    const size_t eq = sv.find('=');
    const std::string name =
        absl::StrReplaceAll(sv.substr(0, eq), {{"-", "_"}});
    if (name == "http_host") {
      *explicit_http_host = true;
      remaining.push_back(tok);
      continue;
    }
    if (name == "board_proxy") {
      // Friendly alias for --board_proxy_url
    } else if (name != "project" && name != "enable_remote_api" &&
               name != "auth_token_file" && name != "board_proxy_url") {
      remaining.push_back(tok);
      continue;
    }

    const bool is_bool = (name == "enable_remote_api");
    std::string value;
    if (eq != absl::string_view::npos) {
      value = std::string(sv.substr(eq + 1));
    } else if (is_bool) {
      value = "true";
      if (i + 1 < args->size() && IsBoolLiteral((*args)[i + 1])) {
        value = (*args)[++i];
      }
    } else if (i + 1 < args->size()) {
      value = (*args)[++i];
    } else {
      return absl::InvalidArgumentError(
          absl::StrFormat("--%s flag requires a value", sv.substr(0, eq)));
    }

    const std::string target_flag =
        (name == "board_proxy") ? "board_proxy_url" : name;
    absl::CommandLineFlag* flag = absl::FindCommandLineFlag(target_flag);
    if (!flag)
      continue;
    std::string err;
    if (!flag->ParseFrom(value, &err)) {
      return absl::InvalidArgumentError(
          absl::StrFormat("Invalid value for --%s: %s", target_flag, err));
    }
  }
  *args = std::move(remaining);
  return absl::OkStatus();
}

std::vector<std::string> ParseCommandAllowlist(absl::string_view csv) {
  std::vector<std::string> out;
  for (absl::string_view part : absl::StrSplit(csv, ',', absl::SkipEmpty())) {
    const absl::string_view trimmed = absl::StripAsciiWhitespace(part);
    if (!trimmed.empty()) {
      out.emplace_back(trimmed);
    }
  }
  return out;
}

// Owns the HTTP API server and the ROM-backed services its endpoints read.
class HttpApiSession {
 public:
  absl::Status Start(int port, const std::string& host, bool allow_commands,
                     bool allow_safe_commands,
                     const std::vector<std::string>& command_allowlist,
                     bool remote_api, const std::string& auth_token_file,
                     const std::string& board_proxy_url) {
    if (port <= 0 || port > 65535) {
      return absl::InvalidArgumentError(
          absl::StrFormat("--http-port must be 1-65535, got %d", port));
    }
    if (host.empty()) {
      return absl::InvalidArgumentError("--http-host must not be empty");
    }
    server_ = std::make_unique<yaze::cli::api::HttpServer>();
    server_->SetServiceName("z3ed");
    server_->SetVersion(YAZE_VERSION_STRING);
    server_->SetRemoteApiEnabled(remote_api);
    server_->SetBoardProxyUrl(board_proxy_url);
    if (remote_api || !auth_token_file.empty()) {
      RETURN_IF_ERROR(server_->LoadOrGenerateAuthToken(auth_token_file));
    }
    if (!project_path_.empty()) {
      server_->SetProjectPathSource([path = project_path_] { return path; });
    }
    if (!rom_path_.empty()) {
      // Clear any one-shot startup copy once HttpServer manages live reloads.
      render_service_.reset();
      game_data_.reset();
      rom_.reset();
      server_->SetWatchedRomPath(rom_path_);
    } else {
      if (rom_) {
        server_->SetRomSource([rom = rom_.get()] { return rom; });
        server_->SetRomInfoSource([title = rom_title_, sha1 = rom_sha1_] {
          return yaze::cli::api::HttpServer::RomInfo{title, sha1};
        });
      }
      if (render_service_) {
        server_->SetRenderServiceSource(
            [service = render_service_.get()] { return service; });
      }
    }
    server_->SetCommandExecutionEnabled(allow_commands);
    server_->SetSafeCommandsEnabled(allow_safe_commands);
    server_->SetCommandAllowlist(command_allowlist);
    const bool loopback = IsLoopbackHost(host);
    if (!loopback) {
      server_->SetBindAddress(host);
    }
    absl::Status status = server_->Start(port, loopback);
    if (!status.ok()) {
      server_.reset();
    }
    return status;
  }

  absl::Status ConfigureProject(const std::string& project_arg,
                                std::string* rom_path_in_out) {
    namespace fs = std::filesystem;
    if (project_arg.empty())
      return absl::OkStatus();
    std::error_code ec;
    fs::path path(project_arg);
    if (fs::is_directory(path, ec) && !ec) {
      const fs::path candidate = path / "project.yaze";
      if (fs::is_regular_file(candidate, ec) && !ec) {
        path = candidate;
      }
    }
    project_path_ = fs::absolute(path).string();
    if (rom_path_in_out && rom_path_in_out->empty() &&
        fs::is_regular_file(path, ec) && !ec) {
      yaze::project::YazeProject proj;
      RETURN_IF_ERROR(proj.Open(path.string()));
      if (!proj.rom_filename.empty()) {
        *rom_path_in_out = proj.GetAbsolutePath(proj.rom_filename);
      }
    }
    return absl::OkStatus();
  }

  // Serves headless dungeon/overworld/sheet renders for `rom_path`. Call before Start().
  absl::Status LoadRenderService(const std::string& rom_path) {
    rom_path_ = rom_path;
    auto rom = std::make_unique<yaze::Rom>();
    RETURN_IF_ERROR(rom->LoadFromFile(rom_path));
    auto game_data = std::make_unique<yaze::zelda3::GameData>();
    RETURN_IF_ERROR(yaze::zelda3::LoadGameData(*rom, *game_data));
    rom_title_ = rom->title();
    rom_sha1_ = yaze::util::ComputeSha1Hex(rom->data(), rom->size());
    rom_ = std::move(rom);
    game_data_ = std::move(game_data);
    render_service_ = std::make_unique<yaze::app::service::RenderService>(
        rom_.get(), game_data_.get());
    return absl::OkStatus();
  }

  bool IsRunning() const { return server_ && server_->IsRunning(); }

 private:
  std::string project_path_;
  std::string rom_path_;
  std::string rom_title_;
  std::string rom_sha1_;
  std::unique_ptr<yaze::Rom> rom_;
  std::unique_ptr<yaze::zelda3::GameData> game_data_;
  std::unique_ptr<yaze::app::service::RenderService> render_service_;
  // Declared last so it is destroyed first: the server thread must stop
  // before the services it reads are freed.
  std::unique_ptr<yaze::cli::api::HttpServer> server_;
};
#endif

}  // namespace

int main(int argc, char* argv[]) {
  const AnsiStyle out_style = AnsiStyle::ForStream(stdout);
  const AnsiStyle err_style = AnsiStyle::ForStream(stderr);

  std::vector<std::string> args;
  if (argc > 1) {
    args.assign(argv + 1, argv + argc);
  }
#ifdef YAZE_HTTP_API_ENABLED
  bool explicit_http_host = false;
  if (absl::Status gateway_flag_status =
          ExtractHttpGatewayFlags(&args, &explicit_http_host);
      !gateway_flag_status.ok()) {
    return ReportFailure(gateway_flag_status, err_style);
  }
#endif
  absl::StatusOr<GlobalOptions> parsed = yaze::cli::ParseGlobalFlags(args);
  if (!parsed.ok()) {
    return ReportFailure(parsed.status(), err_style);
  }
  const GlobalOptions& options = *parsed;
  // Room collision runs a ROM's own tile-type hooks (Oracle wall kits).
  yaze::emu::RegisterUnderworldTileTypeReplayer();

  if (options.show_version) {
    PrintVersion(out_style);
    return EXIT_SUCCESS;
  }
  if (options.self_test) {
    return RunSelfTest(out_style);
  }

  // Every z3ed write that replaces a ROM leaves `<rom>_backup_<stamp>` next
  // to it. Keep the newest few per ROM; Z3ED_BACKUP_KEEP=0 keeps all.
  int backup_keep = 5;
  if (const char* env = std::getenv("Z3ED_BACKUP_KEEP"); env && *env) {
    char* end = nullptr;
    const long value = std::strtol(env, &end, 10);
    if (end && *end == '\0' && value >= 0) {
      backup_keep = static_cast<int>(std::min(value, 100000L));
    }
  }
  yaze::Rom::SetDefaultBackupKeep(backup_keep);

  if (options.export_editor_control_schema && options.export_schemas) {
    std::cerr << "z3ed: pass only one of --export-schemas or "
                 "--export-editor-control-schema\n";
    return EXIT_FAILURE;
  }
  if (options.export_editor_control_schema) {
    std::cout << yaze::editor::EditorControlSchemaJson() << '\n';
    return EXIT_SUCCESS;
  }

  CommandRegistry& registry = CommandRegistry::Instance();
#ifdef YAZE_ENABLE_AGENT_CLI
  yaze::cli::handlers::RegisterAgentCommandHandlers();
#endif

  if (options.export_schemas) {
    std::cout << registry.ExportFunctionSchemas() << "\n";
    return EXIT_SUCCESS;
  }

  const Cli cli(registry, MakeCliOptions(out_style), std::cout);

  if (std::optional<std::vector<std::string>> words = HelpRequest(options)) {
    return ExitCode(cli.PrintScopedHelp(*words), err_style);
  }
  if (options.list_commands) {
    cli.PrintCommandSummary();
    return EXIT_SUCCESS;
  }

#ifdef YAZE_HTTP_API_ENABLED
  HttpApiSession http_api;
  if (const int port = absl::GetFlag(FLAGS_http_port); port != 0) {
    const bool quiet = absl::GetFlag(FLAGS_quiet);
    std::string rom_path = absl::GetFlag(FLAGS_rom);
    const std::string project_arg = absl::GetFlag(FLAGS_project);
    const bool remote_api = absl::GetFlag(FLAGS_enable_remote_api);
    const std::string auth_token_file = absl::GetFlag(FLAGS_auth_token_file);
    const std::string board_proxy_url = absl::GetFlag(FLAGS_board_proxy_url);

    if (!project_arg.empty()) {
      absl::Status proj_status =
          http_api.ConfigureProject(project_arg, &rom_path);
      if (!proj_status.ok() && !quiet) {
        std::cerr << err_style.Highlight() << "Warning:" << err_style.Reset()
                  << " HTTP project context unavailable: "
                  << proj_status.message() << "\n";
      }
    }
    if (!rom_path.empty()) {
      absl::Status status = http_api.LoadRenderService(rom_path);
      if (!status.ok() && !quiet) {
        std::cerr << err_style.Highlight() << "Warning:" << err_style.Reset()
                  << " HTTP render endpoints disabled: " << status.message()
                  << "\n";
      }
    }

    std::string host = absl::GetFlag(FLAGS_http_host);
    if (remote_api && !explicit_http_host) {
      host = "0.0.0.0";
    }
    const bool allow_commands = absl::GetFlag(FLAGS_http_allow_commands);
    const bool allow_safe_commands =
        absl::GetFlag(FLAGS_http_allow_safe_commands);
    const std::vector<std::string> command_allowlist =
        ParseCommandAllowlist(absl::GetFlag(FLAGS_http_command_allowlist));
    absl::Status status = http_api.Start(
        port, host, allow_commands, allow_safe_commands, command_allowlist,
        remote_api, auth_token_file, board_proxy_url);
    if (!status.ok()) {
      std::cerr << "\n"
                << err_style.Failure() << "Warning:" << err_style.Reset()
                << " Failed to start HTTP API server: " << status.message()
                << "\nContinuing without HTTP API...\n\n";
    } else {
      if (!IsLoopbackHost(host)) {
        std::cerr << err_style.Highlight() << "Warning:" << err_style.Reset()
                  << " HTTP API bound to " << host
                  << "; other machines can reach it.\n";
      }
      if (!quiet) {
        std::cout << out_style.Success() << "✓" << out_style.Reset()
                  << " HTTP API server started on " << host << ":" << port
                  << "\n";
        std::cout << "  Health check: http://" << host << ":" << port
                  << "/api/v1/health\n";
        std::cout << "  Models list:  http://" << host << ":" << port
                  << "/api/v1/models\n";
        std::cout
            << "  Command execution: "
            << (allow_commands
                    ? "enabled"
                    : (allow_safe_commands
                           ? "safe allowlist enabled"
                           : "disabled (pass --http-allow-commands to enable)"))
            << "\n\n";
      }
    }

    if (options.positional.empty() && http_api.IsRunning()) {
      if (!quiet) {
        std::cout << "HTTP API server running. Press Ctrl+C to exit.\n";
      }
      WaitForShutdownSignal();
      return EXIT_SUCCESS;
    }
  }
#endif

  return ExitCode(cli.Run(options.positional), err_style);
}
