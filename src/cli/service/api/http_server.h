#ifndef YAZE_SRC_CLI_SERVICE_API_HTTP_SERVER_H_
#define YAZE_SRC_CLI_SERVICE_API_HTTP_SERVER_H_

#include <atomic>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "cli/service/api/bonjour_publisher.h"

namespace httplib {
class Server;
}

namespace yaze {
namespace core {
class InstanceRegistry;
}  // namespace core

namespace emu {
namespace debug {
class SymbolProvider;
}
}  // namespace emu

namespace app {
namespace service {
class RenderService;
}
}  // namespace app

class Rom;
}  // namespace yaze

namespace yaze {
namespace cli {
namespace api {

class HttpServer {
 public:
  struct RomInfo {
    std::string title;
    std::string sha1;
    std::string mtime;
    bool stale = false;
  };

  using SymbolProviderSource = std::function<emu::debug::SymbolProvider*()>;
  using RenderServiceSource = std::function<app::service::RenderService*()>;
  using RomSource = std::function<Rom*()>;
  using RomInfoSource = std::function<RomInfo()>;
  using ProjectPathSource = std::function<std::string()>;
  using WindowAction = std::function<bool()>;
  using EditorControl =
      std::function<absl::StatusOr<std::string>(const std::string&)>;
  using UiDispatch = std::function<absl::Status(const std::function<void()>&)>;
  void SetEditorControl(EditorControl control) {
    editor_control_ = std::move(control);
  }

  HttpServer();
  ~HttpServer();

  // Start the server on the specified port in a background thread.
  // `loopback_only` binds 127.0.0.1 and overrides the bind address.
  absl::Status Start(int port, bool loopback_only = false);

  // Address to bind when not loopback-only. Call before Start().
  void SetBindAddress(std::string address) {
    bind_address_ = std::move(address);
  }

  // When disabled, POST /api/v1/command/execute responds 403 unless safe
  // read-only command execution is enabled via SetSafeCommandsEnabled().
  // Call before Start().
  void SetCommandExecutionEnabled(bool enabled) {
    command_execution_enabled_ = enabled;
  }
  void SetSafeCommandsEnabled(bool enabled) {
    safe_commands_enabled_ = enabled;
  }
  void SetCommandAllowlist(std::vector<std::string> allowlist) {
    command_allowlist_ = std::move(allowlist);
  }

  // Gateway identity and security configuration (call before Start()).
  void SetServiceName(std::string service_name) {
    service_name_ = std::move(service_name);
  }
  void SetVersion(std::string version) { version_ = std::move(version); }
  void SetRemoteApiEnabled(bool enabled) { remote_api_enabled_ = enabled; }
  void SetAuthToken(std::string token) { auth_token_ = std::move(token); }
  absl::Status LoadOrGenerateAuthToken(const std::string& token_file = "");
  bool HasAuthToken() const { return !auth_token_.empty(); }
  void SetBoardProxyUrl(std::string url) { board_proxy_url_ = std::move(url); }
  void SetRomInfoSource(RomInfoSource source) {
    rom_info_source_ = std::move(source);
  }
  void SetUiDispatch(UiDispatch dispatch) {
    ui_dispatch_ = std::move(dispatch);
  }

  // Stop the server.
  void Stop();

  // Check if server is running
  bool IsRunning() const;

  // Set the source for symbols
  void SetSymbolProviderSource(SymbolProviderSource source) {
    symbol_source_ = std::move(source);
  }

  // Set the source for the render service (headless dungeon rendering).
  void SetRenderServiceSource(RenderServiceSource source) {
    render_source_ = std::move(source);
  }

  // Set the source for ROM context (used by command execution).
  void SetRomSource(RomSource source) { rom_source_ = std::move(source); }

  // Set the source for project path (used by annotation endpoints).
  void SetProjectPathSource(ProjectPathSource source) {
    project_path_source_ = std::move(source);
  }

  // Watch a ROM file on disk and atomically reload Rom / GameData /
  // RenderService when its (mtime, size) changes before handling API requests.
  void SetWatchedRomPath(const std::string& rom_path);
  absl::Status RefreshWatchedRom();
  std::string watched_rom_path() const;

  static std::string FormatFileTimeIso(std::filesystem::file_time_type ftime);
  static std::string ReadFileMtimeIso(const std::string& path);

  // Get current port.
  int port() const { return port_; }

  // Register this running server in ~/.yaze/instances/<pid>.json on Start()
  // and remove it on Stop()/destruction. Disabled by default so isolated unit
  // tests do not write to the user's instance registry.
  void SetInstanceRegistryEnabled(bool enabled) {
    instance_registry_enabled_ = enabled;
  }
  void SetInstanceChannel(std::string channel) {
    instance_channel_ = std::move(channel);
  }
  void SetInstanceRegistryDir(std::filesystem::path dir) {
    instance_registry_dir_ = std::move(dir);
  }

  // Optional window control hooks (GUI builds only)
  void SetWindowActions(WindowAction show, WindowAction hide) {
    window_show_ = std::move(show);
    window_hide_ = std::move(hide);
  }

  // Get current symbol source
  SymbolProviderSource GetSymbolSource() const { return symbol_source_; }

  // Access the Bonjour publisher (e.g. to update ROM title).
  BonjourPublisher& GetBonjourPublisher() { return bonjour_; }

 private:
  struct WatchedRomSnapshot;

  void RunServer(int port);
  void RegisterRoutes();
  std::vector<std::string> CapabilitiesList() const;
  std::shared_ptr<WatchedRomSnapshot> AcquireWatchedSnapshot();
  RomInfo ReadRomInfoSafe();

  std::unique_ptr<httplib::Server> server_;
  std::unique_ptr<std::thread> server_thread_;
  std::atomic<bool> is_running_{false};
  int port_ = 0;
  bool editor_control_only_ = false;
  bool remote_api_enabled_ = false;
  std::string bind_address_ = "0.0.0.0";
  bool command_execution_enabled_ = true;
  bool safe_commands_enabled_ = false;
  std::vector<std::string> command_allowlist_;
  std::string version_ = "1.0";
  std::string service_name_ = "z3ed";
  std::string auth_token_;
  std::string board_proxy_url_;
  BonjourPublisher bonjour_;
  SymbolProviderSource symbol_source_;
  RenderServiceSource render_source_;
  RomSource rom_source_;
  RomInfoSource rom_info_source_;
  ProjectPathSource project_path_source_;
  WindowAction window_show_;
  WindowAction window_hide_;
  EditorControl editor_control_;
  UiDispatch ui_dispatch_;
  bool instance_registry_enabled_ = false;
  std::string instance_channel_;
  std::filesystem::path instance_registry_dir_;
  std::unique_ptr<core::InstanceRegistry> instance_registry_;

  mutable std::mutex watched_rom_mutex_;
  std::mutex command_rom_mutex_;
  std::string watched_rom_path_;
  std::shared_ptr<WatchedRomSnapshot> watched_snapshot_;
  bool watched_stale_ = false;
};

}  // namespace api
}  // namespace cli
}  // namespace yaze

#endif  // YAZE_SRC_CLI_SERVICE_API_HTTP_SERVER_H_
