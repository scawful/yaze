#include "rom_file_manager.h"

#include <algorithm>
#include <chrono>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <unordered_set>
#include <vector>

#include "absl/strings/str_format.h"
#include "app/editor/shell/feedback/toast_manager.h"
#include "app/editor/system/session/collision_source_pairing.h"
#include "rom/rom.h"
#include "util/file_util.h"
#include "util/i18n/tr.h"
#include "util/log.h"
#include "zelda3/game_data.h"

namespace yaze::editor {

namespace {

std::time_t ToTimeT(const std::filesystem::file_time_type& ftime) {
  using namespace std::chrono;
  auto sctp = time_point_cast<system_clock::duration>(
      ftime - std::filesystem::file_time_type::clock::now() +
      system_clock::now());
  return system_clock::to_time_t(sctp);
}

std::string DayKey(std::time_t timestamp) {
  std::tm local_tm{};
#ifdef _WIN32
  localtime_s(&local_tm, &timestamp);
#else
  localtime_r(&timestamp, &local_tm);
#endif
  char buffer[16];
  std::strftime(buffer, sizeof(buffer), "%Y-%m-%d", &local_tm);
  return std::string(buffer);
}

// A restore point's name sits beside its copy, so the copy stays a plain ROM.
// The first line is the name; a second line "keep" protects it from pruning.
constexpr char kNameSuffix[] = ".name";

std::filesystem::path NameFileOf(const std::string& backup_path) {
  return backup_path + kNameSuffix;
}

bool WriteBackupName(const std::string& backup_path, std::string name,
                     bool keep) {
  std::replace(name.begin(), name.end(), '\n', ' ');
  std::ofstream file(NameFileOf(backup_path), std::ios::trunc);
  file << name << "\n" << (keep ? "keep\n" : "");
  file.close();
  return file.good();
}

void ReadBackupName(RomFileManager::BackupEntry& backup) {
  std::ifstream file(NameFileOf(backup.path));
  std::string line;
  std::getline(file, backup.name);
  backup.keep = std::getline(file, line) && line == "keep";
}

bool SameFileBytes(const std::string& a, const std::string& b) {
  std::error_code ec;
  const auto size = std::filesystem::file_size(a, ec);
  if (ec || size != std::filesystem::file_size(b, ec) || ec)
    return false;
  std::ifstream left(a, std::ios::binary), right(b, std::ios::binary);
  std::vector<char> l(1 << 16), r(1 << 16);
  while (left && right) {
    left.read(l.data(), static_cast<std::streamsize>(l.size()));
    right.read(r.data(), static_cast<std::streamsize>(r.size()));
    if (left.gcount() != right.gcount() ||
        !std::equal(l.begin(), l.begin() + left.gcount(), r.begin()))
      return false;
  }
  return left.eof() && right.eof();
}

bool NewestFirst(const RomFileManager::BackupEntry& a,
                 const RomFileManager::BackupEntry& b) {
  if (a.timestamp != b.timestamp)
    return a.timestamp > b.timestamp;
  // File times are whole seconds here. The names carry the milliseconds.
  return a.filename > b.filename;
}

RomFileManager::BackupEntry DescribeBackup(
    const std::filesystem::directory_entry& entry) {
  RomFileManager::BackupEntry backup;
  std::error_code ec;
  backup.path = entry.path().string();
  backup.filename = entry.path().filename().string();
  backup.size_bytes = entry.file_size(ec);
  const auto ftime = entry.last_write_time(ec);
  if (!ec)
    backup.timestamp = ToTimeT(ftime);
  return backup;
}

}  // namespace

RomFileManager::RomFileManager(ToastManager* toast_manager)
    : toast_manager_(toast_manager) {}

absl::Status RomFileManager::LoadRom(Rom* rom, const std::string& filename) {
  if (!rom) {
    return absl::InvalidArgumentError("ROM pointer cannot be null");
  }
  if (filename.empty()) {
    return absl::InvalidArgumentError("No filename provided");
  }
  return LoadRomFromFile(rom, filename);
}

absl::Status RomFileManager::SaveRom(
    Rom* rom, const std::filesystem::path& collision_source) {
  if (!IsRomLoaded(rom)) {
    return absl::FailedPreconditionError("No ROM loaded to save");
  }
  RETURN_IF_ERROR(rom->CheckLayoutSaveable());

  if (backup_before_save_) {
    auto backup_status = CreateBackup(rom);
    if (!backup_status.ok()) {
      if (toast_manager_) {
        toast_manager_->Show(
            absl::StrFormat("Backup failed: %s", backup_status.message()),
            ToastType::kError);
      }
      return backup_status;
    }
  }

  Rom::SaveSettings settings;
  settings.backup = false;
  settings.save_new = false;

  std::string drift_warning;
  auto status =
      collision_source.empty()
          ? rom->SaveToFile(settings)
          : SaveRomWithCollisionSource(rom, collision_source, &drift_warning);
  if (!status.ok() && toast_manager_) {
    toast_manager_->Show(
        absl::StrFormat("Failed to save ROM: %s", status.message()),
        ToastType::kError);
  } else if (toast_manager_) {
    toast_manager_->Show("ROM saved successfully", ToastType::kSuccess);
    if (!drift_warning.empty())
      toast_manager_->Show(drift_warning, ToastType::kWarning, 10.0f);
  }
  return status;
}

absl::Status RomFileManager::SaveRomAs(Rom* rom, const std::string& filename) {
  if (!IsRomLoaded(rom)) {
    return absl::FailedPreconditionError("No ROM loaded to save");
  }
  if (filename.empty()) {
    return absl::InvalidArgumentError("No filename provided for save as");
  }
  RETURN_IF_ERROR(rom->CheckLayoutSaveable());

  // Save As must not overwrite or back up the source ROM. If the requested
  // target already exists, back up that target before replacing it.
  if (backup_before_save_ && std::filesystem::exists(filename)) {
    const std::string source_filename = rom->filename();
    rom->set_filename(filename);
    auto backup_status = CreateBackup(rom);
    rom->set_filename(source_filename);
    if (!backup_status.ok()) {
      if (toast_manager_) {
        toast_manager_->Show(
            absl::StrFormat("Backup failed: %s", backup_status.message()),
            ToastType::kError);
      }
      return backup_status;
    }
  }

  Rom::SaveSettings settings;
  settings.backup = false;
  settings.save_new = false;
  settings.filename = filename;
  // settings.z3_save = true; // Deprecated

  auto status = rom->SaveToFile(settings);
  if (!status.ok() && toast_manager_) {
    toast_manager_->Show(
        absl::StrFormat("Failed to save ROM as: %s", status.message()),
        ToastType::kError);
  } else if (toast_manager_) {
    toast_manager_->Show(absl::StrFormat("ROM saved as: %s", filename),
                         ToastType::kSuccess);
  }
  if (status.ok()) {
    rom->set_filename(filename);
  }
  return status;
}

absl::StatusOr<RomFileManager::PreparedSaveArtifacts>
RomFileManager::PrepareSaveArtifacts(
    Rom* candidate, const std::filesystem::path& target,
    const std::optional<std::string>& disk_rom,
    const std::filesystem::path& collision_source,
    const std::optional<std::string>& disk_collision) {
  if (candidate == nullptr || !candidate->is_loaded())
    return absl::FailedPreconditionError("No candidate ROM loaded");
  if (target.empty())
    return absl::InvalidArgumentError("No ROM publication target");
  RETURN_IF_ERROR(candidate->CheckLayoutSaveable());
  RETURN_IF_ERROR(candidate->ValidateLyraPrivateReservation());

  PreparedSaveArtifacts prepared;
  std::string file_bytes(candidate->copier_header().begin(),
                         candidate->copier_header().end());
  file_bytes.append(candidate->vector().begin(), candidate->vector().end());
  prepared.updates.push_back({target, disk_rom, std::move(file_bytes)});
  prepared.rom_identity =
      util::ComputeRomIdentityHashes(candidate->data(), candidate->size());
  if (!collision_source.empty()) {
    if (!disk_rom.has_value())
      return absl::FailedPreconditionError(
          "Collision-source preparation requires the previous ROM bytes");
    std::string drift_warning;
    ASSIGN_OR_RETURN(auto update, PrepareRomCollisionSourceUpdate(
                                      candidate, collision_source, *disk_rom,
                                      disk_collision, &drift_warning));
    prepared.updates.push_back(std::move(update));
    if (!drift_warning.empty())
      prepared.warnings.push_back(std::move(drift_warning));
  }
  return prepared;
}

absl::Status RomFileManager::OpenRomOrProject(Rom* rom,
                                              const std::string& filename) {
  if (!rom) {
    return absl::InvalidArgumentError("ROM pointer cannot be null");
  }
  if (filename.empty()) {
    return absl::InvalidArgumentError("No filename provided");
  }

  std::string extension = std::filesystem::path(filename).extension().string();

  if (extension == ".yaze" || extension == ".yazeproj" ||
      extension == ".zsproj") {
    return absl::UnimplementedError("Project file loading not yet implemented");
  }

  return LoadRom(rom, filename);
}

absl::Status RomFileManager::CreateRestorePoint(Rom* rom,
                                                const std::string& name) {
  if (!backup_before_save_)
    return absl::OkStatus();
  if (!IsRomLoaded(rom))
    return absl::FailedPreconditionError("No ROM loaded to backup");
  const auto backups = ListBackups(rom->filename());
  if (!backups.empty() &&
      SameFileBytes(backups.front().path, rom->filename())) {
    if (backups.front().name.empty() &&
        !WriteBackupName(backups.front().path, name, /*keep=*/false))
      return absl::InternalError("The restore point could not be named");
    return absl::OkStatus();
  }
  return CreateBackup(rom, name);
}

absl::Status RomFileManager::CreateBackup(Rom* rom, const std::string& name,
                                          bool keep) {
  if (!IsRomLoaded(rom)) {
    return absl::FailedPreconditionError("No ROM loaded to backup");
  }

  const std::string source_filename = rom->filename();
  if (source_filename.empty()) {
    return absl::InvalidArgumentError("ROM has no filename to backup");
  }

  // Safety: create backups from the on-disk ROM file, not the in-memory buffer.
  // This ensures the backup represents the last saved state before overwrite.
  std::string backup_filename = GenerateBackupFilename(source_filename);

  std::error_code ec;
  // ListBackups treats every matching regular file as restorable. Publish
  // only a complete copy. A crash can leave a private staging directory,
  // which neither the restore list nor retention will consider a backup.
  const std::filesystem::path staging = backup_filename + ".partial";
  if (std::filesystem::create_directory(staging, ec)) {
    const auto staged = staging / "image";
    if (std::filesystem::exists(backup_filename, ec)) {
      ec = std::make_error_code(std::errc::file_exists);
    } else if (!ec && std::filesystem::copy_file(source_filename, staged, ec)) {
      if (!name.empty() && !WriteBackupName(backup_filename, name, keep))
        ec = std::make_error_code(std::errc::io_error);
      else
        std::filesystem::rename(staged, backup_filename, ec);
      if (ec) {
        std::error_code ignored;
        std::filesystem::remove(NameFileOf(backup_filename), ignored);
      }
    }
    std::error_code ignored;
    std::filesystem::remove(staged, ignored);
    std::filesystem::remove(staging, ignored);
  } else if (!ec) {
    ec = std::make_error_code(std::errc::file_exists);
  }
  if (ec) {
    auto status = absl::InternalError(
        absl::StrFormat("Failed to create backup: %s", ec.message()));
    if (toast_manager_) {
      toast_manager_->Show(
          absl::StrFormat("Backup failed: %s", status.message()),
          ToastType::kError);
    }
    return status;
  }

  if (toast_manager_) {
    toast_manager_->Show(
        name.empty() ? absl::StrFormat("Backup created: %s", backup_filename)
                     : absl::StrFormat("Restore point saved: %s", name),
        ToastType::kSuccess);
  }

  auto prune_status = PruneBackups(source_filename);
  if (!prune_status.ok()) {
    LOG_WARN("RomFileManager", "Backup prune failed: %s",
             prune_status.message().data());
  }

  return absl::OkStatus();
}

absl::Status RomFileManager::ValidateRom(Rom* rom) {
  if (!IsRomLoaded(rom)) {
    return absl::FailedPreconditionError("No valid ROM to validate");
  }

  if (rom->size() < 512 * 1024 || rom->size() > 8 * 1024 * 1024) {
    return absl::InvalidArgumentError("ROM size is outside expected range");
  }
  if (rom->title().empty()) {
    return absl::InvalidArgumentError("ROM title is empty or invalid");
  }

  if (toast_manager_) {
    toast_manager_->Show("ROM validation passed", ToastType::kSuccess);
  }
  return absl::OkStatus();
}

bool RomFileManager::IsRomLoaded(Rom* rom) const {
  return rom && rom->is_loaded();
}

std::string RomFileManager::GetRomFilename(Rom* rom) const {
  if (!IsRomLoaded(rom)) {
    return "";
  }
  return rom->filename();
}

absl::Status RomFileManager::LoadRomFromFile(Rom* rom,
                                             const std::string& filename) {
  if (!rom) {
    return absl::InvalidArgumentError("ROM pointer cannot be null");
  }
  if (!IsValidRomFile(filename)) {
    return absl::InvalidArgumentError(
        absl::StrFormat("Invalid ROM file: %s", filename));
  }

  auto status = rom->LoadFromFile(filename);
  if (!status.ok()) {
    if (toast_manager_) {
      toast_manager_->Show(
          absl::StrFormat("Failed to load ROM: %s", status.message()),
          ToastType::kError);
    }
    return status;
  }

  // IMPORTANT: Game data loading is now decoupled and should be handled
  // by the caller (EditorManager) or a higher-level orchestration layer
  // that manages both the generic Rom and the Zelda3::GameData.
  // This class is strictly for generic ROM file operations.

  if (toast_manager_) {
    toast_manager_->Show(absl::StrFormat("ROM loaded: %s", rom->title()),
                         ToastType::kSuccess);
  }
  return absl::OkStatus();
}

std::string RomFileManager::GenerateBackupFilename(
    const std::string& original_filename) const {
  std::filesystem::path path(original_filename);
  std::string stem = path.stem().string();
  std::string extension = path.extension().string();

  auto now = std::chrono::system_clock::now();
  auto time_t = std::chrono::system_clock::to_time_t(now);
  const auto ms_since_epoch =
      std::chrono::duration_cast<std::chrono::milliseconds>(
          now.time_since_epoch())
          .count();
  const auto ms_part = ms_since_epoch % 1000;

  std::filesystem::path backup_dir = GetBackupDirectory(original_filename);

  std::string filename = absl::StrFormat(
      "%s_backup_%lld_%03lld%s", stem, static_cast<long long>(time_t),
      static_cast<long long>(ms_part), extension);
  return (backup_dir / filename).string();
}

std::filesystem::path RomFileManager::GetBackupDirectory(
    const std::string& original_filename) const {
  std::filesystem::path path(original_filename);
  std::filesystem::path backup_dir = path.parent_path();
  if (!backup_folder_.empty()) {
    backup_dir = std::filesystem::path(backup_folder_);
  }
  std::error_code ec;
  std::filesystem::create_directories(backup_dir, ec);
  return backup_dir;
}

std::vector<RomFileManager::BackupEntry> RomFileManager::ListBackups(
    const std::string& rom_filename) const {
  std::vector<BackupEntry> backups;
  if (rom_filename.empty()) {
    return backups;
  }

  std::filesystem::path rom_path(rom_filename);
  const std::string stem = rom_path.stem().string();
  const std::string extension = rom_path.extension().string();
  const std::string prefix = stem + "_backup_";
  std::filesystem::path backup_dir = GetBackupDirectory(rom_filename);

  std::error_code ec;
  for (const auto& entry :
       std::filesystem::directory_iterator(backup_dir, ec)) {
    if (ec || !entry.is_regular_file()) {
      continue;
    }
    const auto path = entry.path();
    if (path.extension() != extension) {
      continue;
    }
    const std::string filename = path.filename().string();
    if (filename.rfind(prefix, 0) != 0) {
      continue;
    }

    auto backup = DescribeBackup(entry);
    ReadBackupName(backup);
    backups.push_back(std::move(backup));
  }

  std::sort(backups.begin(), backups.end(), NewestFirst);
  return backups;
}

std::vector<RomFileManager::BackupEntry> RomFileManager::ListRestorePoints(
    const std::string& rom_filename) const {
  auto points = ListBackups(rom_filename);
  // Without a folder of its own, the backup folder is wherever the ROM sits,
  // and its neighbors there are not versions of it.
  if (rom_filename.empty() || backup_folder_.empty())
    return points;
  const size_t managed = points.size();
  std::error_code ec;
  const auto rom_size = std::filesystem::file_size(rom_filename, ec);
  if (ec)
    return points;
  const std::filesystem::path folder = GetBackupDirectory(rom_filename);
  const auto known = [&](const std::string& path) {
    return std::any_of(
        points.begin(), points.begin() + static_cast<ptrdiff_t>(managed),
        [&path](const BackupEntry& point) { return point.path == path; });
  };
  for (std::filesystem::recursive_directory_iterator
           it(folder,
              std::filesystem::directory_options::skip_permission_denied, ec),
       end;
       !ec && it != end; it.increment(ec)) {
    const auto& entry = *it;
    std::error_code skip;
    // A copy still being written sits in "<name>.partial" until it is whole.
    if (entry.is_directory(skip) && entry.path().extension() == ".partial") {
      it.disable_recursion_pending();
      continue;
    }
    if (!entry.is_regular_file(skip) || entry.file_size(skip) != rom_size ||
        std::filesystem::equivalent(entry.path(), rom_filename, skip) ||
        known(entry.path().string())) {
      continue;
    }
    auto point = DescribeBackup(entry);
    point.filename = entry.path().lexically_relative(folder).generic_string();
    point.managed = false;
    points.push_back(std::move(point));
  }
  std::sort(points.begin(), points.end(), NewestFirst);
  return points;
}

absl::Status RomFileManager::PruneBackups(
    const std::string& rom_filename) const {
  if (backup_retention_count_ <= 0) {
    return absl::OkStatus();
  }

  auto backups = ListBackups(rom_filename);
  std::erase_if(backups, [](const BackupEntry& backup) { return backup.keep; });
  if (backups.size() <= static_cast<size_t>(backup_retention_count_)) {
    return absl::OkStatus();
  }

  std::unordered_set<std::string> keep_paths;
  const auto now = std::chrono::system_clock::now();
  const auto keep_daily_days =
      std::chrono::hours(24 * std::max(1, backup_keep_daily_days_));

  if (backup_keep_daily_) {
    std::unordered_set<std::string> seen_days;
    for (const auto& backup : backups) {
      if (backup.timestamp == 0) {
        continue;
      }
      const auto backup_time =
          std::chrono::system_clock::from_time_t(backup.timestamp);
      if (now - backup_time > keep_daily_days) {
        continue;
      }
      std::string day = DayKey(backup.timestamp);
      if (seen_days.insert(day).second) {
        keep_paths.insert(backup.path);
      }
    }
  }

  for (size_t i = 0;
       i < backups.size() &&
       keep_paths.size() < static_cast<size_t>(backup_retention_count_);
       ++i) {
    keep_paths.insert(backups[i].path);
  }

  for (const auto& backup : backups) {
    if (keep_paths.count(backup.path) > 0) {
      continue;
    }
    std::error_code remove_ec;
    std::filesystem::remove(backup.path, remove_ec);
    if (remove_ec) {
      LOG_WARN("RomFileManager", "Failed to delete backup: %s",
               backup.path.c_str());
      continue;
    }
    std::filesystem::remove(NameFileOf(backup.path), remove_ec);
  }

  return absl::OkStatus();
}

bool RomFileManager::IsValidRomFile(const std::string& filename) const {
  if (filename.empty()) {
    return false;
  }

  std::error_code ec;
  if (!std::filesystem::exists(filename, ec) || ec) {
    return false;
  }

  auto file_size = std::filesystem::file_size(filename, ec);
  if (ec) {
    return false;
  }
  // Zelda 3 ROMs are 1MB (0x100000 = 1,048,576 bytes), possibly with 512-byte
  // SMC header. Allow ROMs from 512KB to 8MB to be safe.
  if (file_size < 512 * 1024 || file_size > 8 * 1024 * 1024) {
    return false;
  }

  return true;
}

std::string RestorePointTime(const RomFileManager::BackupEntry& point) {
  if (point.timestamp == 0)
    return tr("Unknown time");
  std::tm local_tm{};
#ifdef _WIN32
  localtime_s(&local_tm, &point.timestamp);
#else
  localtime_r(&point.timestamp, &local_tm);
#endif
  char buffer[32];
  std::strftime(buffer, sizeof(buffer), "%b %d %H:%M", &local_tm);
  return buffer;
}

std::string RestorePointName(const RomFileManager::BackupEntry& point) {
  if (!point.name.empty())
    return point.name;
  return point.managed ? tr("Before save") : point.filename;
}

}  // namespace yaze::editor
