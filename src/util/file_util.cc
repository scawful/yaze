#include "util/file_util.h"

#include <filesystem>
#include <fstream>
#include <mutex>
#include <sstream>
#include <stdexcept>
#include <utility>

#if defined(__APPLE__)
#include <TargetConditionals.h>
#endif

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
// clang-format off
#include <windows.h>
#include <shellapi.h>
// clang-format on
#elif (defined(__APPLE__) &&                                                   \
       (!defined(TARGET_OS_IPHONE) || TARGET_OS_IPHONE == 0) &&                \
       (!defined(TARGET_IPHONE_SIMULATOR) || TARGET_IPHONE_SIMULATOR == 0)) || \
    defined(__linux__)
#include <spawn.h>
extern char** environ;
#endif

#include "absl/strings/str_cat.h"

#include "core/features.h"
#include "util/platform_paths.h"

namespace yaze {
namespace util {

namespace fs = std::filesystem;

namespace {
std::mutex save_dialog_test_mutex;
ScopedSaveFileDialogResultForTesting* save_dialog_test_scope = nullptr;
}  // namespace

ScopedSaveFileDialogResultForTesting::ScopedSaveFileDialogResultForTesting(
    std::string result)
    : result_(std::move(result)) {
  std::lock_guard<std::mutex> lock(save_dialog_test_mutex);
  if (save_dialog_test_scope != nullptr) {
    throw std::logic_error("Save dialog test scope is already active");
  }
  save_dialog_test_scope = this;
}

ScopedSaveFileDialogResultForTesting::~ScopedSaveFileDialogResultForTesting() {
  std::lock_guard<std::mutex> lock(save_dialog_test_mutex);
  save_dialog_test_scope = nullptr;
}

bool ScopedSaveFileDialogResultForTesting::consumed() const {
  std::lock_guard<std::mutex> lock(save_dialog_test_mutex);
  return consumed_;
}

std::optional<std::string>
FileDialogWrapper::ConsumeSaveFileDialogResultForTesting() {
  std::lock_guard<std::mutex> lock(save_dialog_test_mutex);
  if (!save_dialog_test_scope || !save_dialog_test_scope->result_) {
    return std::nullopt;
  }
  auto result = std::move(save_dialog_test_scope->result_);
  save_dialog_test_scope->result_.reset();
  save_dialog_test_scope->consumed_ = true;
  return result;
}

std::string GetFileExtension(const std::string& filename) {
  return fs::path(filename).extension().string();
}

std::string GetFileName(const std::string& filename) {
  return fs::path(filename).filename().string();
}

std::string LoadFile(const std::string& filename) {
  std::string contents;
  std::ifstream file(filename);
  if (file.is_open()) {
    std::stringstream buffer;
    buffer << file.rdbuf();
    contents = buffer.str();
    file.close();
  } else {
    // Throw an exception
    throw std::runtime_error("Could not open file: " + filename);
  }
  return contents;
}

std::string LoadFileFromConfigDir(const std::string& filename) {
  auto config_dir = PlatformPaths::GetConfigDirectory();
  if (!config_dir.ok()) {
    return "";  // Or handle error appropriately
  }

  fs::path filepath = *config_dir / filename;
  std::string contents;
  std::ifstream file(filepath);
  if (file.is_open()) {
    std::stringstream buffer;
    buffer << file.rdbuf();
    contents = buffer.str();
    file.close();
  }
  return contents;
}

void SaveFile(const std::string& filename, const std::string& contents) {
  auto config_dir = PlatformPaths::GetConfigDirectory();
  if (!config_dir.ok()) {
    // Or handle error appropriately
    return;
  }
  fs::path filepath = *config_dir / filename;
  std::ofstream file(filepath);
  if (file.is_open()) {
    file << contents;
    file.close();
  }
}

std::string GetResourcePath(const std::string& resource_path) {
#ifdef __APPLE__
#if TARGET_OS_IOS == 1
  const std::string kBundlePath = GetBundleResourcePath();
  if (resource_path.rfind("assets/", 0) == 0) {
    return kBundlePath + resource_path;
  }
  return kBundlePath + "assets/" + resource_path;
#else
  return GetBundleResourcePath() + "Contents/Resources/" + resource_path;
#endif
#else
  return resource_path;  // On Linux/Windows, resources are relative to
                         // executable
#endif
}

FileDialogOptions MakeRomFileDialogOptions(bool include_all_files) {
  FileDialogOptions options;
  options.filters.push_back(
      {"ROM/Project Files", "sfc,smc,yaze,yazeproj,zsproj"});
  options.filters.push_back({"ROM Files", "sfc,smc"});
  options.filters.push_back({"Project Files", "yaze,yazeproj,zsproj"});
  if (include_all_files) {
    options.filters.push_back({"All Files", "*"});
  }
  return options;
}

// Note: FileDialogWrapper implementations are in
// src/app/platform/file_dialog.mm (platform-specific implementations to avoid
// duplicate symbols)

absl::Status ReplaceFileWithBackup(const fs::path& path,
                                   std::string_view contents,
                                   std::string_view backup_suffix) {
  if (path.empty()) {
    return absl::InvalidArgumentError("Replace target path is empty");
  }
  std::error_code ec;
  if (!path.parent_path().empty()) {
    fs::create_directories(path.parent_path(), ec);
    if (ec) {
      return absl::PermissionDeniedError(
          absl::StrCat("Cannot create directory ", path.parent_path().string(),
                       ": ", ec.message()));
    }
  }
  if (!backup_suffix.empty() && fs::is_regular_file(path, ec)) {
    fs::path backup = path;
    backup += std::string(backup_suffix);
    fs::copy_file(path, backup, fs::copy_options::overwrite_existing, ec);
    if (ec) {
      return absl::PermissionDeniedError(
          absl::StrCat("Cannot back up ", path.string(), " to ",
                       backup.string(), ": ", ec.message()));
    }
  }
  fs::path tmp = path;
  tmp += ".yaze-tmp";
  {
    std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
    if (!out.is_open()) {
      return absl::PermissionDeniedError(
          absl::StrCat("Cannot open temp file ", tmp.string()));
    }
    out.write(contents.data(), static_cast<std::streamsize>(contents.size()));
    out.flush();
    if (!out.good()) {
      out.close();
      fs::remove(tmp, ec);
      return absl::DataLossError(
          absl::StrCat("Failed writing temp file ", tmp.string()));
    }
  }
  fs::rename(tmp, path, ec);
  if (ec) {
    std::error_code remove_ec;
    fs::remove(tmp, remove_ec);
    return absl::DataLossError(
        absl::StrCat("Cannot replace ", path.string(), ": ", ec.message()));
  }
  return absl::OkStatus();
}

absl::Status RevealInFileManager(const std::filesystem::path& path) {
  if (path.empty()) {
    return absl::InvalidArgumentError("No file path to reveal");
  }
  std::error_code ec;
  const fs::path abs_path = fs::absolute(path, ec);
  const fs::path target = ec ? path : abs_path;
  if (!fs::exists(target, ec) || ec) {
    return absl::NotFoundError(
        absl::StrCat("File does not exist on disk: ", target.string()));
  }

#if defined(__APPLE__) &&                                    \
    (!defined(TARGET_OS_IPHONE) || TARGET_OS_IPHONE == 0) && \
    (!defined(TARGET_IPHONE_SIMULATOR) || TARGET_IPHONE_SIMULATOR == 0)
  std::string path_str = target.string();
  char prog[] = "/usr/bin/open";
  char flag[] = "-R";
  char* argv[] = {prog, flag, path_str.data(), nullptr};
  pid_t pid = 0;
  if (posix_spawn(&pid, prog, nullptr, nullptr, argv, environ) != 0) {
    return absl::InternalError(
        absl::StrCat("Failed to reveal in Finder: ", path_str));
  }
  return absl::OkStatus();
#elif defined(_WIN32)
  std::wstring arg = L"/select,\"" + target.wstring() + L"\"";
  HINSTANCE result = ShellExecuteW(nullptr, L"open", L"explorer.exe",
                                   arg.c_str(), nullptr, SW_SHOWNORMAL);
  if (reinterpret_cast<intptr_t>(result) <= 32) {
    return absl::InternalError(
        absl::StrCat("Failed to show in Explorer: ", target.string()));
  }
  return absl::OkStatus();
#elif defined(__linux__)
  const fs::path dir =
      fs::is_directory(target, ec) ? target : target.parent_path();
  std::string dir_str = dir.empty() ? std::string(".") : dir.string();
  char prog[] = "xdg-open";
  char* argv[] = {prog, dir_str.data(), nullptr};
  pid_t pid = 0;
  if (posix_spawnp(&pid, prog, nullptr, nullptr, argv, environ) != 0) {
    return absl::InternalError(
        absl::StrCat("Failed to open file manager: ", dir_str));
  }
  return absl::OkStatus();
#else
  return absl::UnimplementedError(
      "Reveal in file manager is not supported on this platform");
#endif
}

}  // namespace util
}  // namespace yaze
