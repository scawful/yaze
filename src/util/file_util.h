#ifndef YAZE_UTIL_FILE_UTIL_H_
#define YAZE_UTIL_FILE_UTIL_H_

#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"

namespace yaze {
namespace util {

struct FileDialogFilter {
  std::string label;
  std::string spec;  // Comma-delimited extensions (e.g., "sfc,smc") or "*".
};

struct FileDialogOptions {
  std::vector<FileDialogFilter> filters;
};

// One-shot destination-picker result for owned GUI tests. Empty means Cancel.
// Process-scoped because the test coroutine and UI may run on different threads.
class ScopedSaveFileDialogResultForTesting {
 public:
  explicit ScopedSaveFileDialogResultForTesting(std::string result);
  ~ScopedSaveFileDialogResultForTesting();
  ScopedSaveFileDialogResultForTesting(
      const ScopedSaveFileDialogResultForTesting&) = delete;
  ScopedSaveFileDialogResultForTesting& operator=(
      const ScopedSaveFileDialogResultForTesting&) = delete;
  bool consumed() const;

 private:
  friend class FileDialogWrapper;
  std::optional<std::string> result_;
  bool consumed_ = false;
};

class FileDialogWrapper {
 public:
  static std::optional<std::string> ConsumeSaveFileDialogResultForTesting();
  /**
   * @brief ShowOpenFileDialog opens a file dialog and returns the selected
   * filepath. Uses global feature flag to choose implementation.
   */
  static std::string ShowOpenFileDialog();
  static std::string ShowOpenFileDialog(const FileDialogOptions& options);
  static void ShowOpenFileDialogAsync(
      const FileDialogOptions& options,
      std::function<void(const std::string&)> callback);

  /**
   * @brief ShowOpenFolderDialog opens a file dialog and returns the selected
   * folder path. Uses global feature flag to choose implementation.
   */
  static std::string ShowOpenFolderDialog();

  /**
   * @brief ShowSaveFileDialog opens a save file dialog and returns the selected
   * filepath. Uses global feature flag to choose implementation.
   */
  static std::string ShowSaveFileDialog(
      const std::string& default_name = "",
      const std::string& default_extension = "");

  // Specific implementations for testing
  static std::string ShowOpenFileDialogNFD();
  static std::string ShowOpenFileDialogBespoke();
  static std::string ShowSaveFileDialogNFD(
      const std::string& default_name = "",
      const std::string& default_extension = "");
  static std::string ShowSaveFileDialogBespoke(
      const std::string& default_name = "",
      const std::string& default_extension = "");
  static std::string ShowOpenFolderDialogNFD();
  static std::string ShowOpenFolderDialogBespoke();
  static std::vector<std::string> GetSubdirectoriesInFolder(
      const std::string& folder_path);
  static std::vector<std::string> GetFilesInFolder(
      const std::string& folder_path);
};

FileDialogOptions MakeRomFileDialogOptions(bool include_all_files = true);

/**
 * @brief GetBundleResourcePath returns the path to the bundle resource
 * directory. Specific to MacOS.
 */
std::string GetBundleResourcePath();

enum class Platform { kUnknown, kMacOS, kiOS, kWindows, kLinux };

/**
 * @brief Gets the file extension from a filename.
 *
 * Uses std::filesystem for cross-platform consistency.
 *
 * @param filename The name of the file.
 * @return The file extension, or an empty string if none is found.
 */
std::string GetFileExtension(const std::string& filename);

/**
 * @brief Gets the filename from a full path.
 *
 * Uses std::filesystem for cross-platform consistency.
 *
 * @param filename The full path to the file.
 * @return The filename, including the extension.
 */
std::string GetFileName(const std::string& filename);
std::string GetResourcePath(const std::string& resource_path);
void SaveFile(const std::string& filename, const std::string& data);

/**
 * @brief Loads the entire contents of a file into a string.
 *
 * Throws a std::runtime_error if the file cannot be opened.
 *
 * @param filename The full, absolute path to the file.
 * @return The contents of the file as a string.
 */
std::string LoadFile(const std::string& filename);

/**
 * @brief Loads a file from the user's config directory.
 *
 * @param filename The name of the file inside the config directory.
 * @return The contents of the file, or an empty string if not found.
 */
std::string LoadFileFromConfigDir(const std::string& filename);

/**
 * @brief Replaces a file through a sibling temp file and a rename.
 *
 * A failed write never leaves `path` truncated. When `path` already exists
 * and `backup_suffix` is not empty, its old bytes are first copied to
 * `path + backup_suffix`, replacing an older backup.
 */
absl::Status ReplaceFileWithBackup(const std::filesystem::path& path,
                                   std::string_view contents,
                                   std::string_view backup_suffix = ".bak");

/**
 * @brief Reveals a file or directory in the OS file manager (Finder on macOS,
 * Explorer on Windows, default file manager on Linux).
 */
absl::Status RevealInFileManager(const std::filesystem::path& path);

}  // namespace util
}  // namespace yaze

#endif  // YAZE_UTIL_FILE_UTIL_H_
