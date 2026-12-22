#include "app/editor/system/session/rom_file_manager.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#if !defined(_WIN32)
#include <sys/resource.h>
#include <unistd.h>
#include <csignal>
#endif

#include "gtest/gtest.h"
#include "rom/rom.h"

namespace yaze::editor {

namespace {

std::filesystem::path MakeUniqueTempDir(const std::string& prefix) {
  const auto now = std::chrono::steady_clock::now().time_since_epoch().count();
  return std::filesystem::temp_directory_path() /
         (prefix + "_" + std::to_string(now));
}

class ScopedTempDir {
 public:
  explicit ScopedTempDir(std::filesystem::path path) : path_(std::move(path)) {
    std::filesystem::create_directories(path_);
  }

  ~ScopedTempDir() {
    std::error_code ec;
    std::filesystem::remove_all(path_, ec);
  }

  const std::filesystem::path& path() const { return path_; }

 private:
  std::filesystem::path path_;
};

void WriteBinaryFile(const std::filesystem::path& path,
                     const std::vector<uint8_t>& data) {
  std::filesystem::create_directories(path.parent_path());
  std::ofstream file(path, std::ios::binary | std::ios::trunc);
  ASSERT_TRUE(file.is_open())
      << "Failed to open file for writing: " << path.string();
  file.write(reinterpret_cast<const char*>(data.data()),
             static_cast<std::streamsize>(data.size()));
  file.close();
}

std::vector<uint8_t> ReadBinaryFile(const std::filesystem::path& path) {
  std::ifstream file(path, std::ios::binary);
  EXPECT_TRUE(file.is_open())
      << "Failed to open file for reading: " << path.string();
  file.seekg(0, std::ios::end);
  const auto size = static_cast<size_t>(file.tellg());
  file.seekg(0, std::ios::beg);
  std::vector<uint8_t> data(size);
  file.read(reinterpret_cast<char*>(data.data()),
            static_cast<std::streamsize>(size));
  file.close();
  return data;
}

}  // namespace

TEST(RomFileManagerTest, BackupCopiesOnDiskRomNotInMemoryBuffer) {
  ScopedTempDir temp(MakeUniqueTempDir("yaze_rom_backup"));

  const auto rom_path = temp.path() / "test.sfc";
  const std::vector<uint8_t> original(512 * 1024, 0xAA);
  WriteBinaryFile(rom_path, original);

  Rom rom;
  ASSERT_TRUE(rom.LoadFromFile(rom_path.string()).ok());

  // Mutate the in-memory ROM. Backup should still copy the on-disk file.
  ASSERT_TRUE(rom.WriteByte(0, 0xBB).ok());

  RomFileManager manager(/*toast_manager=*/nullptr);
  manager.SetBackupFolder((temp.path() / "backups").string());

  ASSERT_TRUE(manager.CreateBackup(&rom).ok());

  const auto backups = manager.ListBackups(rom.filename());
  ASSERT_EQ(backups.size(), 1u);

  const auto backup_data = ReadBinaryFile(backups[0].path);
  ASSERT_EQ(backup_data.size(), original.size());
  EXPECT_EQ(backup_data[0], 0xAA);

  // Sanity: the source file is unchanged on disk.
  const auto source_data = ReadBinaryFile(rom_path);
  ASSERT_EQ(source_data.size(), original.size());
  EXPECT_EQ(source_data[0], 0xAA);
}

#if GTEST_HAS_DEATH_TEST && !defined(_WIN32)
TEST(RomFileManagerTest, InterruptedBackupNeverAppearsInRestoreList) {
  ScopedTempDir temp(MakeUniqueTempDir("yaze_backup_interrupted"));
  const auto path = temp.path() / "game.sfc";
  const std::vector<uint8_t> original(512 * 1024, 0xAA);
  WriteBinaryFile(path, original);
  Rom rom;
  ASSERT_TRUE(rom.LoadFromFile(path.string()).ok());
  RomFileManager manager(nullptr);
  manager.SetBackupFolder((temp.path() / "backups").string());

  // Limit only the child. An interrupted copy can leave bytes on disk.
  ASSERT_EXIT(
      {
        struct rlimit limit;
        if (getrlimit(RLIMIT_FSIZE, &limit) != 0)
          _exit(2);
        limit.rlim_cur = 64 * 1024;
        if (setrlimit(RLIMIT_FSIZE, &limit) != 0)
          _exit(3);
        std::signal(SIGXFSZ, SIG_DFL);
        _exit(manager.CreateBackup(&rom).ok() ? 4 : 1);
      },
      [](int status) {
        return ::testing::KilledBySignal(SIGXFSZ)(status) ||
               ::testing::ExitedWithCode(1)(status);
      },
      "");
  EXPECT_TRUE(manager.ListBackups(rom.filename()).empty());
  EXPECT_EQ(ReadBinaryFile(path), original);
  ASSERT_TRUE(manager.CreateBackup(&rom).ok());
  const auto backups = manager.ListBackups(rom.filename());
  ASSERT_EQ(backups.size(), 1u);
  EXPECT_EQ(ReadBinaryFile(backups.front().path), original);
}
#endif

TEST(RomFileManagerTest, NamedRestorePointsKeepTheirNameAndSurvivePruning) {
  ScopedTempDir temp(MakeUniqueTempDir("yaze_restore_points"));
  // A project bundle's ROM has no extension.
  const auto path = temp.path() / "rom";
  WriteBinaryFile(path, std::vector<uint8_t>(512 * 1024, 0xAA));
  Rom rom;
  ASSERT_TRUE(rom.LoadFromFile(path.string()).ok());
  RomFileManager manager(nullptr);
  manager.SetBackupBeforeSave(true);
  manager.SetBackupFolder((temp.path() / "backups").string());
  manager.SetBackupRetentionCount(1);
  manager.SetBackupKeepDaily(false);

  ASSERT_TRUE(manager.CreateBackup(&rom, "Before the harbor", true).ok());
  for (uint8_t fill : {0xBB, 0xCC}) {
    WriteBinaryFile(path, std::vector<uint8_t>(512 * 1024, fill));
    ASSERT_TRUE(manager.CreateRestorePoint(&rom, "Before bringing in").ok());
  }

  const auto points = manager.ListBackups(path.string());
  ASSERT_EQ(points.size(), 2u);
  const auto kept = std::find_if(points.begin(), points.end(),
                                 [](const auto& p) { return p.keep; });
  ASSERT_NE(kept, points.end());
  EXPECT_EQ(kept->name, "Before the harbor");
  EXPECT_EQ(ReadBinaryFile(kept->path)[0], 0xAA);
  const auto& other = points[kept == points.begin() ? 1 : 0];
  EXPECT_EQ(other.name, "Before bringing in");
  // The pruned copy took its name file with it.
  size_t files = 0;
  for ([[maybe_unused]] const auto& entry :
       std::filesystem::directory_iterator(temp.path() / "backups"))
    ++files;
  EXPECT_EQ(files, 4u);
}

TEST(RomFileManagerTest, AnUnchangedFileNeedsNoSecondRestorePoint) {
  ScopedTempDir temp(MakeUniqueTempDir("yaze_restore_points_same"));
  const auto path = temp.path() / "game.sfc";
  WriteBinaryFile(path, std::vector<uint8_t>(512 * 1024, 0xAA));
  Rom rom;
  ASSERT_TRUE(rom.LoadFromFile(path.string()).ok());
  RomFileManager manager(nullptr);
  manager.SetBackupFolder((temp.path() / "backups").string());

  manager.SetBackupBeforeSave(false);
  ASSERT_TRUE(manager.CreateRestorePoint(&rom, "Off").ok());
  EXPECT_TRUE(manager.ListBackups(path.string()).empty());

  manager.SetBackupBeforeSave(true);
  ASSERT_TRUE(manager.CreateRestorePoint(&rom, "First").ok());
  ASSERT_TRUE(manager.CreateRestorePoint(&rom, "Second").ok());
  const auto points = manager.ListBackups(path.string());
  ASSERT_EQ(points.size(), 1u);
  EXPECT_EQ(points[0].name, "First");

  // A plain save copy of the same bytes takes the name instead of a second copy.
  WriteBinaryFile(path, std::vector<uint8_t>(512 * 1024, 0xBB));
  ASSERT_TRUE(manager.CreateSaveBackup(&rom).ok());
  ASSERT_TRUE(manager.CreateRestorePoint(&rom, "Third").ok());
  const auto named = manager.ListBackups(path.string());
  ASSERT_EQ(named.size(), 2u);
  EXPECT_EQ(named[0].name, "Third");
}

TEST(RomFileManagerTest, RestorePointsIncludeCopiesOthersMadeButNeverPrune) {
  ScopedTempDir temp(MakeUniqueTempDir("yaze_restore_points_loose"));
  const auto path = temp.path() / "rom";
  const auto folder = temp.path() / "backups";
  const std::vector<uint8_t> bytes(512 * 1024, 0xAA);
  WriteBinaryFile(path, bytes);
  std::filesystem::create_directories(folder / "older");
  std::filesystem::create_directories(folder / "half.partial");
  WriteBinaryFile(folder / "rom.pre-harbor.sfc", bytes);
  WriteBinaryFile(folder / "older" / "rom.start", bytes);
  WriteBinaryFile(folder / "half.partial" / "image", bytes);
  WriteBinaryFile(folder / "receipt.json", {'{', '}'});
  Rom rom;
  ASSERT_TRUE(rom.LoadFromFile(path.string()).ok());
  RomFileManager manager(nullptr);
  manager.SetBackupFolder(folder.string());
  manager.SetBackupRetentionCount(1);
  manager.SetBackupKeepDaily(false);
  ASSERT_TRUE(manager.CreateBackup(&rom).ok());
  ASSERT_TRUE(manager.PruneBackups(path.string()).ok());

  EXPECT_EQ(manager.ListBackups(path.string()).size(), 1u);
  std::vector<std::string> loose;
  for (const auto& point : manager.ListRestorePoints(path.string()))
    if (!point.managed)
      loose.push_back(point.filename);
  std::sort(loose.begin(), loose.end());
  EXPECT_EQ(loose, (std::vector<std::string>{"older/rom.start",
                                             "rom.pre-harbor.sfc"}));

  // Beside the ROM, its neighbors are other files, not versions of it.
  manager.SetBackupFolder("");
  WriteBinaryFile(temp.path() / "other.sfc", bytes);
  EXPECT_TRUE(manager.ListRestorePoints(path.string()).empty());
}

TEST(RomFileManagerTest, SaveRomAsWritesExactPathWithoutTouchingSource) {
  ScopedTempDir temp(MakeUniqueTempDir("yaze_rom_save_as"));

  const auto source_path = temp.path() / "source.sfc";
  const auto target_path = temp.path() / "chosen-name.sfc";
  const std::vector<uint8_t> original(512 * 1024, 0xAA);
  WriteBinaryFile(source_path, original);

  Rom rom;
  ASSERT_TRUE(rom.LoadFromFile(source_path.string()).ok());
  ASSERT_TRUE(rom.WriteByte(0, 0xBB).ok());

  RomFileManager manager(/*toast_manager=*/nullptr);
  manager.SetBackupBeforeSave(false);
  ASSERT_TRUE(manager.SaveRomAs(&rom, target_path.string()).ok());

  EXPECT_EQ(rom.filename(), target_path.string());
  EXPECT_EQ(ReadBinaryFile(source_path), original);
  auto target = ReadBinaryFile(target_path);
  ASSERT_EQ(target.size(), original.size());
  EXPECT_EQ(target[0], 0xBB);

  // Save As must not manufacture a timestamped sibling path.
  size_t sfc_count = 0;
  for (const auto& entry : std::filesystem::directory_iterator(temp.path())) {
    if (entry.path().extension() == ".sfc") {
      ++sfc_count;
    }
  }
  EXPECT_EQ(sfc_count, 2u);
}

}  // namespace yaze::editor
