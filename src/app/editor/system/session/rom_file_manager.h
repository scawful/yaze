#ifndef YAZE_APP_EDITOR_SYSTEM_ROM_FILE_MANAGER_H_
#define YAZE_APP_EDITOR_SYSTEM_ROM_FILE_MANAGER_H_

#include <ctime>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#include "absl/status/status.h"
#include "core/source_artifact_publisher.h"
#include "rom/rom.h"
#include "util/rom_hash.h"

namespace yaze {
namespace editor {

class ToastManager;

/**
 * @class RomFileManager
 * @brief Handles all ROM file I/O operations
 *
 * Extracted from EditorManager to provide focused ROM file management:
 * - ROM loading and saving
 * - Asset loading
 * - ROM validation and backup
 * - File path management
 */
class RomFileManager {
 public:
  explicit RomFileManager(ToastManager* toast_manager);
  ~RomFileManager() = default;

  // ROM file operations
  absl::Status LoadRom(Rom* rom, const std::string& filename);
  // A non-empty `collision_source` also keeps that custom_collision.json in
  // step with the saved ROM (see SaveRomWithCollisionSource).
  absl::Status SaveRom(Rom* rom,
                       const std::filesystem::path& collision_source = {});
  absl::Status SaveRomAs(Rom* rom, const std::string& filename);
  struct PreparedSaveArtifacts {
    // ROM first, then its optional collision source. File bytes include a
    // retained copier header; project identity always hashes the ROM body.
    std::vector<core::SourceArtifactUpdate> updates;
    util::RomIdentityHashes rom_identity;
    // Messages for the user about a save that may proceed, e.g. a collision
    // source that was already out of step and is left as it is.
    std::vector<std::string> warnings;
  };
  // Read-only staging from a serialized in-memory candidate. The caller pins
  // old bytes under its publication lock and must CAS every returned update.
  // This does not change filenames, dirty state, backups, or Save receipts.
  static absl::StatusOr<PreparedSaveArtifacts> PrepareSaveArtifacts(
      Rom* candidate, const std::filesystem::path& target,
      const std::optional<std::string>& disk_rom,
      const std::filesystem::path& collision_source = {},
      const std::optional<std::string>& disk_collision = std::nullopt);
  absl::Status OpenRomOrProject(Rom* rom, const std::string& filename);
  // Copies the saved file, not unsaved edits. A named copy is a restore point;
  // `keep` protects it from pruning.
  absl::Status CreateBackup(Rom* rom, const std::string& name = {},
                            bool keep = false);
  // A named copy to return to before a change that brings in other work. Does
  // nothing when backups are off or the newest one already holds this file.
  absl::Status CreateRestorePoint(Rom* rom, const std::string& name);
  absl::Status CreateSaveBackup(Rom* rom) {
    return backup_before_save_ ? CreateBackup(rom) : absl::OkStatus();
  }
  absl::Status ValidateRom(Rom* rom);

  void SetBackupFolder(const std::string& folder) { backup_folder_ = folder; }
  void SetBackupBeforeSave(bool enabled) { backup_before_save_ = enabled; }
  void SetBackupRetentionCount(int count) { backup_retention_count_ = count; }
  void SetBackupKeepDaily(bool enabled) { backup_keep_daily_ = enabled; }
  void SetBackupKeepDailyDays(int days) { backup_keep_daily_days_ = days; }

  struct BackupEntry {
    std::string path;
    std::string filename;
    std::time_t timestamp = 0;
    uintmax_t size_bytes = 0;
    std::string name;     // Empty for the plain copy made before a save.
    bool keep = false;    // Named by hand, so never pruned.
    bool managed = true;  // False for a copy somebody else put in the folder.
  };

  std::vector<BackupEntry> ListBackups(const std::string& rom_filename) const;
  // ListBackups plus every other copy of this ROM in the project's backup
  // folder, newest first. Reads only.
  std::vector<BackupEntry> ListRestorePoints(
      const std::string& rom_filename) const;
  absl::Status PruneBackups(const std::string& rom_filename) const;

  // Utility helpers
  bool IsRomLoaded(Rom* rom) const;
  std::string GetRomFilename(Rom* rom) const;

 private:
  ToastManager* toast_manager_ = nullptr;

  absl::Status LoadRomFromFile(Rom* rom, const std::string& filename);
  std::string GenerateBackupFilename(
      const std::string& original_filename) const;
  std::filesystem::path GetBackupDirectory(
      const std::string& original_filename) const;
  bool IsValidRomFile(const std::string& filename) const;

  bool backup_before_save_ = true;
  std::string backup_folder_;
  int backup_retention_count_ = 20;
  bool backup_keep_daily_ = true;
  int backup_keep_daily_days_ = 14;
};

// "Dec 21 20:15", or "Unknown time".
std::string RestorePointTime(const RomFileManager::BackupEntry& point);
// The name it was given, or what an unnamed copy is.
std::string RestorePointName(const RomFileManager::BackupEntry& point);

}  // namespace editor
}  // namespace yaze

#endif  // YAZE_APP_EDITOR_SYSTEM_ROM_FILE_MANAGER_H_
