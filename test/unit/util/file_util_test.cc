#include "util/file_util.h"

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

#include "unique_temp_path.h"

namespace yaze::util {
namespace {

namespace fs = std::filesystem;

std::string ReadAll(const fs::path& path) {
  std::ifstream in(path, std::ios::binary);
  return std::string((std::istreambuf_iterator<char>(in)),
                     std::istreambuf_iterator<char>());
}

void WriteAll(const fs::path& path, const std::string& bytes) {
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  out << bytes;
}

TEST(ReplaceFileWithBackupTest, CreatesMissingFileWithoutBackup) {
  const fs::path dir = yaze::test::UniqueTempPath("replace_new");
  const fs::path target = dir / "nested" / "sheet.bin";

  ASSERT_TRUE(ReplaceFileWithBackup(target, "abc").ok());

  EXPECT_EQ(ReadAll(target), "abc");
  EXPECT_FALSE(fs::exists(fs::path(target.string() + ".bak")));
  EXPECT_FALSE(fs::exists(fs::path(target.string() + ".yaze-tmp")));
  fs::remove_all(dir);
}

TEST(ReplaceFileWithBackupTest, KeepsPreviousBytesInBackup) {
  const fs::path dir = yaze::test::UniqueTempPath("replace_old");
  fs::create_directories(dir);
  const fs::path target = dir / "sheet.bin";
  WriteAll(target, "old bytes");

  ASSERT_TRUE(ReplaceFileWithBackup(target, std::string("new\0x", 5)).ok());

  EXPECT_EQ(ReadAll(target), std::string("new\0x", 5));
  EXPECT_EQ(ReadAll(fs::path(target.string() + ".bak")), "old bytes");
  EXPECT_FALSE(fs::exists(fs::path(target.string() + ".yaze-tmp")));
  fs::remove_all(dir);
}

TEST(ReplaceFileWithBackupTest, EmptySuffixSkipsBackup) {
  const fs::path dir = yaze::test::UniqueTempPath("replace_nobak");
  fs::create_directories(dir);
  const fs::path target = dir / "sheet.bin";
  WriteAll(target, "old");

  ASSERT_TRUE(ReplaceFileWithBackup(target, "new", "").ok());

  EXPECT_EQ(ReadAll(target), "new");
  EXPECT_FALSE(fs::exists(fs::path(target.string() + ".bak")));
  fs::remove_all(dir);
}

}  // namespace
}  // namespace yaze::util
