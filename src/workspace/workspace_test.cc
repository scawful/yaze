#include "yaze/workspace/workspace.h"

#include <array>
#include <barrier>
#include <chrono>
#include <exception>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>

#include <sqlite3.h>

namespace yaze::workspace {
namespace {

void Check(bool condition, const char* message) {
  if (!condition) throw std::runtime_error(message);
}

template <typename Call>
void ExpectError(ErrorCode expected, Call call) {
  try {
    call();
  } catch (const WorkspaceError& error) {
    Check(error.code() == expected, error.what());
    return;
  }
  throw std::runtime_error("Expected a workspace error");
}

class ScratchDatabase {
 public:
  ScratchDatabase() {
    const auto now = std::chrono::steady_clock::now().time_since_epoch().count();
    for (int attempt = 0; attempt < 50; ++attempt) {
      directory_ = std::filesystem::temp_directory_path() /
                   ("yaze-workspace-" + std::to_string(now) + "-" +
                    std::to_string(attempt));
      if (std::filesystem::create_directory(directory_)) return;
    }
    throw std::runtime_error("Cannot create an isolated workspace fixture");
  }
  ~ScratchDatabase() {
    std::error_code ignored;
    std::filesystem::remove_all(directory_, ignored);
  }
  ScratchDatabase(const ScratchDatabase&) = delete;
  ScratchDatabase& operator=(const ScratchDatabase&) = delete;
  std::filesystem::path path() const { return directory_ / "workspace.sqlite"; }
  const std::filesystem::path& directory() const { return directory_; }

 private:
  std::filesystem::path directory_;
};

// A second native connection for checking actual disk rows and injecting a
// failure after the kernel has advanced the head, before its commit.
class Witness {
 public:
  explicit Witness(const std::filesystem::path& path) {
    const auto utf8 = path.u8string();
    const std::string filename(utf8.begin(), utf8.end());
    const int rc = sqlite3_open_v2(filename.c_str(), &db_,
                                   SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE,
                                   nullptr);
    if (rc != SQLITE_OK) {
      if (db_) sqlite3_close(db_);
      throw std::runtime_error("Cannot open witness database");
    }
  }
  ~Witness() { sqlite3_close(db_); }
  Witness(const Witness&) = delete;
  Witness& operator=(const Witness&) = delete;
  void Execute(const char* sql) const {
    Check(sqlite3_exec(db_, sql, nullptr, nullptr, nullptr) == SQLITE_OK,
          "Witness SQL failed");
  }
  int Count(const char* sql) const {
    sqlite3_stmt* statement = nullptr;
    Check(sqlite3_prepare_v2(db_, sql, -1, &statement, nullptr) == SQLITE_OK,
          "Cannot prepare witness query");
    const int rc = sqlite3_step(statement);
    const int result = rc == SQLITE_ROW ? sqlite3_column_int(statement, 0) : -1;
    sqlite3_finalize(statement);
    Check(result >= 0, "Invalid witness row count");
    return result;
  }

 private:
  sqlite3* db_ = nullptr;
};

const BaselineSha kBase{std::string(64, 'a')};
const BaselineSha kOther{std::string(64, 'b')};
constexpr TileCell kA{3, 7, 2};
constexpr TileCell kB{3, 8, 2};
constexpr TileCell kUnknown{8, 7, 2};
constexpr std::array kTiles{BaselineTile{kA, 10}, BaselineTile{kB, 20}};
constexpr std::array kFirst{TileChange{kA, 10, 11}, TileChange{kB, 20, 21}};
const VariantId kEast{"east"};
const VariantId kWest{"west"};

void ReopenIsolationAndUndo() {
  ScratchDatabase db;
  {
    auto workspace = Workspace::Open(db.path());
    workspace.RegisterBaseline(kBase, kTiles);
    const auto east = workspace.CreateVariant(kEast, "East", kBase);
    const auto west = workspace.CreateVariant(kWest, "West", kBase);
    Check(east.revision == 0 && west.revision == 0, "Fresh revision");
    Check(east.variant != west.variant, "Variants must have distinct identities");
    ExpectError(ErrorCode::kAlreadyExists, [&] {
      workspace.RegisterBaseline(kBase, std::array{BaselineTile{kA, 99}});
    });
    ExpectError(ErrorCode::kNotFound,
                [&] { workspace.ReadTile(east, kUnknown); });
    ExpectError(ErrorCode::kConflict, [&] {
      workspace.ReadTile({kEast, kOther, 0}, kA);
    });
    ExpectError(ErrorCode::kConflict, [&] {
      workspace.CreateProposal(
          {"rejected"}, east,
          std::array{TileChange{kA, 10, 11}, TileChange{kB, 9, 21}});
    });
    workspace.CreateProposal({"rejected"}, east, kFirst);
    workspace.CreateProposal({"overlap"}, east,
                             std::array{TileChange{kA, 10, 12}});
    Check(workspace.Head(kEast) == east && workspace.ReadTile(east, kA) == 10,
          "Drafts mutated approved state");
    ExpectError(ErrorCode::kConflict,
                [&] { workspace.Accept({"rejected"}, west); });
  }

  // Both the drafts and their pinned snapshots survive closing every handle.
  {
    auto workspace = Workspace::Open(db.path());
    const auto east0 = workspace.Head(kEast);
    const auto west0 = workspace.Head(kWest);
    const auto east1 = workspace.Accept({"rejected"}, east0);
    Check(east1.revision == 1, "Accept must advance one revision");
    Check(workspace.ReadTile(east1, kA) == 11 &&
              workspace.ReadTile(east1, kB) == 21,
          "Multi-cell approval was not atomic");
    ExpectError(ErrorCode::kConflict,
                [&] { workspace.Accept({"overlap"}, east0); });
    ExpectError(ErrorCode::kConflict,
                [&] { workspace.Accept({"overlap"}, east1); });
    Check(workspace.Head(kWest) == west0 &&
              workspace.ReadTile(west0, kA) == 10 &&
              workspace.ReadTile(west0, kB) == 20,
          "East approval changed West");
    const auto east2 = workspace.Undo(east1, east1);
    Check(east2.revision == 2 && workspace.ReadTile(east2, kA) == 10 &&
              workspace.ReadTile(east2, kB) == 20 &&
              workspace.ReadTile(east1, kA) == 11 &&
              workspace.ReadTile(east0, kA) == 10,
          "Undo must restore values without rewriting history");
    const auto east3 = workspace.Undo(east2, east2);
    Check(east3.revision == 3 && workspace.ReadTile(east3, kA) == 11,
          "Undo of inverse should be valid");
    ExpectError(ErrorCode::kConflict, [&] { workspace.Undo(east3, east1); });
    ExpectError(ErrorCode::kConflict, [&] { workspace.Undo(east1, east1); });
  }
  {
    const auto workspace = Workspace::Open(db.path());
    Check(workspace.Head(kEast).revision == 3 &&
              workspace.ReadTile(workspace.Head(kEast), kB) == 21 &&
              workspace.Head(kWest).revision == 0,
          "Reopen lost durable variant state");
    const Witness witness(db.path());
    Check(witness.Count("SELECT COUNT(*) FROM baseline_tiles") == 2,
          "Variants copied shared baseline cells");
    Check(witness.Count("SELECT COUNT(*) FROM changesets") == 4 &&
              witness.Count("SELECT COUNT(*) FROM tile_changes") == 7,
          "Draft/accept/inverse change rows are missing or duplicated");
    Check(witness.Count("SELECT COUNT(*) FROM variants "
                        "WHERE (id='east' AND name='East') "
                        "OR (id='west' AND name='West')") == 2,
          "Reopen lost variant names");
  }
  std::size_t files = 0;
  for (const auto& entry : std::filesystem::directory_iterator(db.directory())) {
    ++files;
    Check(entry.path() == db.path(), "Unexpected workspace payload or sidecar");
  }
  Check(files == 1, "Expected only the workspace ledger");
}

void TwoWritersAndDisjointUndo() {
  ScratchDatabase db;
  auto first = Workspace::Open(db.path());
  auto second = Workspace::Open(db.path());
  first.RegisterBaseline(kBase, kTiles);
  const auto east = first.CreateVariant(kEast, "East", kBase);
  first.CreateProposal({"first"}, east, std::array{TileChange{kA, 10, 11}});
  second.CreateProposal({"second"}, east, std::array{TileChange{kA, 10, 12}});
  first.CreateProposal({"stale_disjoint"}, east,
                       std::array{TileChange{kB, 20, 21}});
  std::barrier<> start(2);
  std::array<bool, 2> accepted{};
  std::array<std::exception_ptr, 2> errors{};
  const auto race = [&](int index, Workspace& client, ProposalId proposal) {
    start.arrive_and_wait();
    try {
      client.Accept(proposal, east);
      accepted[index] = true;
    } catch (...) {
      errors[index] = std::current_exception();
    }
  };
  std::thread one([&] { race(0, first, {"first"}); });
  std::thread two([&] { race(1, second, {"second"}); });
  one.join();
  two.join();
  Check(accepted[0] != accepted[1], "Exactly one concurrent accept must win");
  ExpectError(ErrorCode::kConflict, [&] {
    std::rethrow_exception(errors[accepted[0] ? 1 : 0]);
  });
  const auto current = second.Head(kEast);
  Check(current.revision == 1 &&
            second.ReadTile(current, kA) == (accepted[0] ? 11 : 12),
        "Concurrent winner identity mismatch");
  ExpectError(ErrorCode::kConflict,
              [&] { first.Accept({"stale_disjoint"}, east); });
  first.CreateProposal({"new_disjoint"}, current,
                       std::array{TileChange{kB, 20, 22}});
  const auto east2 = first.Accept({"new_disjoint"}, current);
  const auto east3 = second.Undo(east2, current);
  Check(east3.revision == 3 && first.ReadTile(east3, kA) == 10 &&
            first.ReadTile(east3, kB) == 22,
        "Independent later cell blocked or changed by undo");
}

void UndoRejectsAnotherVariantAtSameRevision() {
  ScratchDatabase db;
  auto workspace = Workspace::Open(db.path());
  workspace.RegisterBaseline(kBase, kTiles);
  const auto east0 = workspace.CreateVariant(kEast, "East", kBase);
  const auto west0 = workspace.CreateVariant(kWest, "West", kBase);
  workspace.CreateProposal({"east_change"}, east0,
                           std::array{TileChange{kA, 10, 33}});
  workspace.CreateProposal({"west_change"}, west0,
                           std::array{TileChange{kA, 10, 44}});
  const auto east1 = workspace.Accept({"east_change"}, east0);
  const auto west1 = workspace.Accept({"west_change"}, west0);
  Check(east1.revision == west1.revision, "Fixture must collide numerically");
  ExpectError(ErrorCode::kConflict, [&] { workspace.Undo(west1, east1); });
  auto wrong_base = west1;
  wrong_base.baseline = kOther;
  ExpectError(ErrorCode::kConflict, [&] { workspace.Undo(west1, wrong_base); });
  Check(workspace.Head(kWest) == west1 &&
            workspace.ReadTile(west1, kA) == 44 &&
            workspace.ReadTile(east1, kA) == 33,
        "Mismatched undo changed a variant");
  const auto west2 = workspace.Undo(west1, west1);
  Check(west2.revision == 2 && workspace.ReadTile(west2, kA) == 10 &&
            workspace.ReadTile(east1, kA) == 33,
        "Valid scoped undo changed the wrong variant");
}

void InjectedLateFailureRollsBack() {
  ScratchDatabase db;
  auto workspace = Workspace::Open(db.path());
  workspace.RegisterBaseline(kBase, kTiles);
  const auto east = workspace.CreateVariant(kEast, "East", kBase);
  workspace.CreateProposal({"fault"}, east, kFirst);
  {
    Witness witness(db.path());
    witness.Execute(
        "CREATE TRIGGER fail_transition BEFORE UPDATE OF revision ON changesets "
        "BEGIN SELECT RAISE(ABORT, 'synthetic late failure'); END;");
    ExpectError(ErrorCode::kStorage,
                [&] { workspace.Accept({"fault"}, east); });
    Check(workspace.Head(kEast) == east &&
              workspace.ReadTile(east, kA) == 10 &&
              workspace.ReadTile(east, kB) == 20 &&
              witness.Count("SELECT COUNT(*) FROM changesets "
                            "WHERE revision IS NOT NULL") == 0,
          "Late failure committed part of the changeset");
    witness.Execute("DROP TRIGGER fail_transition");
  }
  const auto committed = workspace.Accept({"fault"}, east);
  Check(committed.revision == 1 && workspace.ReadTile(committed, kB) == 21,
        "Rollback did not preserve the original draft for retry");
}

void RefuseHardLinkAlias() {
  ScratchDatabase db;
  {
    const auto workspace = Workspace::Open(db.path());
  }
  const auto alias = db.directory() / "alias.sqlite";
  std::error_code error;
  std::filesystem::create_hard_link(db.path(), alias, error);
  if (error) {
    std::cout << "Hard-link witness unavailable on this filesystem: "
              << error.message() << '\n';
    return;
  }
  ExpectError(ErrorCode::kInvalidArgument, [&] { Workspace::Open(alias); });
  ExpectError(ErrorCode::kInvalidArgument, [&] { Workspace::Open(db.path()); });
}

void RefuseOtherDatabase() {
  ScratchDatabase db;
  const Witness witness(db.path());
  witness.Execute("CREATE TABLE sqliteX_private (value INTEGER)");
  ExpectError(ErrorCode::kStorage, [&] { Workspace::Open(db.path()); });
  Check(witness.Count("SELECT COUNT(*) FROM sqlite_master "
                      "WHERE name='sqliteX_private'") == 1,
        "Opening a foreign database altered it");
}

}  // namespace
}  // namespace yaze::workspace

int main() {
  try {
    yaze::workspace::ReopenIsolationAndUndo();
    yaze::workspace::TwoWritersAndDisjointUndo();
    yaze::workspace::UndoRejectsAnotherVariantAtSameRevision();
    yaze::workspace::InjectedLateFailureRollsBack();
    yaze::workspace::RefuseHardLinkAlias();
    yaze::workspace::RefuseOtherDatabase();
    std::cout << "Verified workspace durability, atomicity and variant isolation\n";
    return 0;
  } catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
