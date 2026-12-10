#include "yaze/workspace/workspace.h"

#include <cstddef>
#include <limits>
#include <set>
#include <system_error>
#include <tuple>
#include <utility>
#include <vector>

#include <sqlite3.h>

namespace yaze::workspace {
namespace {

constexpr int kApplicationId = 0x59415A57;  // YAZW.
constexpr int kSchemaVersion = 1;
constexpr std::size_t kMaxBaselineTiles = 4096;
constexpr std::size_t kMaxProposalChanges = 256;

[[noreturn]] void Fail(ErrorCode code, const std::string& message) {
  throw WorkspaceError(code, message);
}

[[noreturn]] void SqlError(sqlite3* db, int rc, const char* operation) {
  const int primary = rc & 0xff;
  const auto code = (primary == SQLITE_BUSY || primary == SQLITE_LOCKED)
                        ? ErrorCode::kBusy
                        : ErrorCode::kStorage;
  Fail(code, std::string(operation) + ": " +
                 (db ? sqlite3_errmsg(db) : sqlite3_errstr(rc)));
}

void Execute(sqlite3* db, const char* sql) {
  const int rc = sqlite3_exec(db, sql, nullptr, nullptr, nullptr);
  if (rc != SQLITE_OK) {
    SqlError(db, rc, "Workspace database operation failed");
  }
}

class Statement {
 public:
  Statement(sqlite3* db, const char* sql) : db_(db) {
    const int rc = sqlite3_prepare_v2(db, sql, -1, &statement_, nullptr);
    if (rc != SQLITE_OK) {
      SqlError(db, rc, "Cannot prepare workspace statement");
    }
  }
  ~Statement() { sqlite3_finalize(statement_); }
  Statement(const Statement&) = delete;
  Statement& operator=(const Statement&) = delete;

  void Bind(int index, std::int64_t value) {
    Check(sqlite3_bind_int64(statement_, index, value));
  }
  void Bind(int index, std::string_view value) {
    Check(sqlite3_bind_text(statement_, index, value.data(),
                            static_cast<int>(value.size()), SQLITE_TRANSIENT));
  }
  void BindCell(int index, TileCell cell) {
    Bind(index, cell.map);
    Bind(index + 1, cell.x);
    Bind(index + 2, cell.y);
  }
  bool Next() {
    const int rc = sqlite3_step(statement_);
    if (rc == SQLITE_ROW) return true;
    if (rc == SQLITE_DONE) return false;
    SqlError(db_, rc, "Workspace statement failed");
  }
  void Done() {
    if (Next()) Fail(ErrorCode::kStorage, "Unexpected workspace result row");
  }
  void Reset() {
    Check(sqlite3_reset(statement_));
    Check(sqlite3_clear_bindings(statement_));
  }
  bool IsNull(int column) const {
    return sqlite3_column_type(statement_, column) == SQLITE_NULL;
  }
  std::int64_t Integer(int column) const {
    return sqlite3_column_int64(statement_, column);
  }
  std::string Text(int column) const {
    const auto* bytes = sqlite3_column_text(statement_, column);
    if (!bytes) Fail(ErrorCode::kStorage, "Missing workspace text column");
    return std::string(reinterpret_cast<const char*>(bytes),
                       static_cast<std::size_t>(
                           sqlite3_column_bytes(statement_, column)));
  }
  std::uint16_t Uint16(int column) const {
    const auto value = Integer(column);
    if (value < 0 || value > std::numeric_limits<std::uint16_t>::max()) {
      Fail(ErrorCode::kStorage, "Workspace value is outside its tile range");
    }
    return static_cast<std::uint16_t>(value);
  }

 private:
  void Check(int rc) {
    if (rc != SQLITE_OK) SqlError(db_, rc, "Workspace statement binding failed");
  }

  sqlite3* db_;
  sqlite3_stmt* statement_ = nullptr;
};

class WriteTransaction {
 public:
  explicit WriteTransaction(sqlite3* db) : db_(db) {
    Execute(db_, "BEGIN IMMEDIATE");
  }
  ~WriteTransaction() {
    if (!committed_) sqlite3_exec(db_, "ROLLBACK", nullptr, nullptr, nullptr);
  }
  WriteTransaction(const WriteTransaction&) = delete;
  WriteTransaction& operator=(const WriteTransaction&) = delete;
  void Commit() {
    Execute(db_, "COMMIT");
    committed_ = true;
  }

 private:
  sqlite3* db_;
  bool committed_ = false;
};

std::int64_t Scalar(sqlite3* db, const char* sql) {
  Statement statement(db, sql);
  if (!statement.Next()) {
    Fail(ErrorCode::kStorage, "Workspace database returned no scalar");
  }
  return statement.Integer(0);
}

void Initialize(sqlite3* db) {
  Execute(db, "PRAGMA foreign_keys=ON");
  Execute(db, "PRAGMA synchronous=FULL");
  const auto is_workspace = [&] {
    return Scalar(db, "PRAGMA application_id") == kApplicationId &&
           Scalar(db, "PRAGMA user_version") == kSchemaVersion;
  };

  if (is_workspace()) return;
  WriteTransaction transaction(db);
  if (!is_workspace()) {
    if (Scalar(db, "PRAGMA application_id") != 0 ||
        Scalar(db, "PRAGMA user_version") != 0 ||
        Scalar(db,
               "SELECT count(*) FROM sqlite_master "
               "WHERE name NOT GLOB 'sqlite_*'") != 0) {
      Fail(ErrorCode::kStorage, "Unknown or unsupported workspace database");
    }
    Execute(db, R"sql(
      CREATE TABLE baselines (
        sha TEXT PRIMARY KEY NOT NULL
      );
      CREATE TABLE baseline_tiles (
        sha TEXT NOT NULL REFERENCES baselines(sha),
        map INTEGER NOT NULL, x INTEGER NOT NULL, y INTEGER NOT NULL,
        tile INTEGER NOT NULL,
        PRIMARY KEY (sha, map, x, y)
      ) WITHOUT ROWID;
      CREATE TABLE variants (
        id TEXT PRIMARY KEY NOT NULL,
        name TEXT NOT NULL,
        baseline TEXT NOT NULL REFERENCES baselines(sha),
        head INTEGER NOT NULL DEFAULT 0 CHECK(head >= 0)
      );
      CREATE TABLE changesets (
        key INTEGER PRIMARY KEY,
        proposal_id TEXT UNIQUE,
        variant TEXT NOT NULL REFERENCES variants(id),
        base_revision INTEGER NOT NULL CHECK(base_revision >= 0),
        revision INTEGER,
        undo_of INTEGER,
        UNIQUE(variant, revision),
        CHECK(revision IS NULL OR revision = base_revision + 1),
        CHECK((proposal_id IS NOT NULL AND undo_of IS NULL) OR
              (proposal_id IS NULL AND revision IS NOT NULL AND undo_of IS NOT NULL)),
        FOREIGN KEY(variant, undo_of) REFERENCES changesets(variant, revision)
      );
      CREATE TABLE tile_changes (
        change_key INTEGER NOT NULL REFERENCES changesets(key),
        map INTEGER NOT NULL, x INTEGER NOT NULL, y INTEGER NOT NULL,
        expected INTEGER NOT NULL,
        replacement INTEGER NOT NULL,
        PRIMARY KEY (change_key, map, x, y)
      ) WITHOUT ROWID;
      CREATE INDEX tile_changes_by_cell ON tile_changes(map, x, y, change_key);
    )sql");
    Execute(db, ("PRAGMA application_id=" + std::to_string(kApplicationId)).c_str());
    Execute(db, ("PRAGMA user_version=" + std::to_string(kSchemaVersion)).c_str());
    if (!is_workspace()) {
      Fail(ErrorCode::kStorage, "Workspace schema identity was not initialized");
    }
  }
  transaction.Commit();
}

void ValidateId(std::string_view id) {
  if (id.empty() || id.size() > 80 ||
      id.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZ"
                           "abcdefghijklmnopqrstuvwxyz0123456789_-") !=
          std::string_view::npos) {
    Fail(ErrorCode::kInvalidArgument,
         "Workspace IDs must use 1-80 ASCII letters, digits, underscores, or hyphens");
  }
}

void ValidateSha(const BaselineSha& sha) {
  if (sha.value.size() != 64 ||
      sha.value.find_first_not_of("0123456789abcdef") != std::string::npos) {
    Fail(ErrorCode::kInvalidArgument, "Baseline must be a lowercase SHA-256");
  }
}

template <typename Edit>
void ValidateDistinctCells(std::span<const Edit> edits, std::size_t limit) {
  if (edits.empty() || edits.size() > limit) {
    Fail(ErrorCode::kInvalidArgument, "Workspace change count is out of bounds");
  }
  std::set<std::tuple<std::uint16_t, std::uint16_t, std::uint16_t>> seen;
  for (const auto& edit : edits) {
    if (!seen.emplace(edit.cell.map, edit.cell.x, edit.cell.y).second) {
      Fail(ErrorCode::kInvalidArgument, "Workspace cells must be unique");
    }
  }
}

bool Exists(sqlite3* db, const char* sql, std::string_view value) {
  Statement statement(db, sql);
  statement.Bind(1, value);
  return statement.Next();
}

Snapshot ReadHead(sqlite3* db, const VariantId& id) {
  ValidateId(id.value);
  Statement statement(db, "SELECT baseline, head FROM variants WHERE id=?");
  statement.Bind(1, id.value);
  if (!statement.Next()) Fail(ErrorCode::kNotFound, "Variant not found");
  return {id, BaselineSha{statement.Text(0)}, statement.Integer(1)};
}

void CheckSnapshot(sqlite3* db, const Snapshot& snapshot, bool current) {
  ValidateSha(snapshot.baseline);
  if (snapshot.revision < 0) {
    Fail(ErrorCode::kInvalidArgument, "Negative workspace revision");
  }
  const auto head = ReadHead(db, snapshot.variant);
  if (snapshot.baseline != head.baseline || snapshot.revision > head.revision ||
      (current && snapshot.revision != head.revision)) {
    Fail(ErrorCode::kConflict, "Workspace snapshot does not match the variant");
  }
}

struct TileState {
  TileId tile;
  Revision last_touch;
};

TileState ReadTileState(sqlite3* db, const Snapshot& snapshot, TileCell cell) {
  Statement approved(db, R"sql(
    SELECT t.replacement, c.revision
    FROM tile_changes AS t JOIN changesets AS c ON c.key=t.change_key
    WHERE t.map=? AND t.x=? AND t.y=? AND c.variant=? AND c.revision<=?
    ORDER BY c.revision DESC LIMIT 1
  )sql");
  approved.BindCell(1, cell);
  approved.Bind(4, snapshot.variant.value);
  approved.Bind(5, snapshot.revision);
  if (approved.Next()) return {approved.Uint16(0), approved.Integer(1)};

  Statement baseline(db, R"sql(
    SELECT tile FROM baseline_tiles WHERE sha=? AND map=? AND x=? AND y=?
  )sql");
  baseline.Bind(1, snapshot.baseline.value);
  baseline.BindCell(2, cell);
  if (!baseline.Next()) {
    Fail(ErrorCode::kNotFound, "Tile is not part of the known baseline");
  }
  return {baseline.Uint16(0), 0};
}

std::vector<TileChange> ReadChanges(sqlite3* db, std::int64_t key) {
  Statement statement(db, R"sql(
    SELECT map, x, y, expected, replacement FROM tile_changes
    WHERE change_key=? ORDER BY map, x, y
  )sql");
  statement.Bind(1, key);
  std::vector<TileChange> rows;
  while (statement.Next()) {
    if (rows.size() == kMaxProposalChanges) {
      Fail(ErrorCode::kStorage, "Workspace changeset exceeds its limit");
    }
    rows.push_back({{statement.Uint16(0), statement.Uint16(1),
                     statement.Uint16(2)},
                    statement.Uint16(3), statement.Uint16(4)});
  }
  if (rows.empty()) Fail(ErrorCode::kStorage, "Workspace changeset has no cells");
  return rows;
}

void InsertChanges(sqlite3* db, std::int64_t key,
                   std::span<const TileChange> changes) {
  Statement statement(db, R"sql(
    INSERT INTO tile_changes(change_key, map, x, y, expected, replacement)
    VALUES (?, ?, ?, ?, ?, ?)
  )sql");
  for (const auto& change : changes) {
    statement.Bind(1, key);
    statement.BindCell(2, change.cell);
    statement.Bind(5, change.expected);
    statement.Bind(6, change.replacement);
    statement.Done();
    statement.Reset();
  }
}

void CheckExpected(sqlite3* db, const Snapshot& snapshot,
                   std::span<const TileChange> changes) {
  for (const auto& change : changes) {
    if (ReadTileState(db, snapshot, change.cell).tile != change.expected) {
      Fail(ErrorCode::kConflict, "Tile does not match the expected value");
    }
  }
}

Revision AdvanceHead(sqlite3* db, const Snapshot& snapshot) {
  if (snapshot.revision == std::numeric_limits<Revision>::max()) {
    Fail(ErrorCode::kStorage, "Workspace revision limit reached");
  }
  const auto next = snapshot.revision + 1;
  Statement update(db,
                   "UPDATE variants SET head=? WHERE id=? AND baseline=? AND head=?");
  update.Bind(1, next);
  update.Bind(2, snapshot.variant.value);
  update.Bind(3, snapshot.baseline.value);
  update.Bind(4, snapshot.revision);
  update.Done();
  if (sqlite3_changes(db) != 1) {
    Fail(ErrorCode::kConflict, "Workspace head changed");
  }
  return next;
}

}  // namespace

WorkspaceError::WorkspaceError(ErrorCode code, const std::string& message)
    : std::runtime_error(message), code_(code) {}

struct Workspace::Impl {
  sqlite3* db = nullptr;
  ~Impl() {
    if (db) sqlite3_close(db);
  }
};

Workspace::Workspace(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
Workspace::Workspace(Workspace&&) noexcept = default;
Workspace& Workspace::operator=(Workspace&&) noexcept = default;
Workspace::~Workspace() = default;

Workspace Workspace::Open(const std::filesystem::path& database) {
  if (database.empty() ||
      database.native().find(std::filesystem::path::value_type{}) !=
          std::filesystem::path::string_type::npos) {
    Fail(ErrorCode::kInvalidArgument, "Workspace database path is empty or contains NUL");
  }
  std::error_code error;
  const auto absolute = std::filesystem::absolute(database, error);
  if (error) {
    Fail(ErrorCode::kInvalidArgument, "Cannot resolve workspace database path");
  }
  // Use the same canonical filename for the SQLite database and journal when
  // callers use a symlink. Multiple hard links cannot be made canonical by path.
  const auto canonical = std::filesystem::weakly_canonical(absolute, error);
  if (error) {
    Fail(ErrorCode::kInvalidArgument, "Cannot canonicalize workspace database path");
  }
  const auto status = std::filesystem::symlink_status(canonical, error);
  if (error && error != std::errc::no_such_file_or_directory) {
    Fail(ErrorCode::kStorage, "Cannot inspect workspace database path");
  }
  if (std::filesystem::exists(status)) {
    if (!std::filesystem::is_regular_file(status)) {
      Fail(ErrorCode::kInvalidArgument, "Workspace database is not a regular file");
    }
    const auto links = std::filesystem::hard_link_count(canonical, error);
    if (error) {
      Fail(ErrorCode::kStorage, "Cannot inspect workspace database link count");
    }
    if (links != 1) {
      Fail(ErrorCode::kInvalidArgument, "Workspace database has hard-link aliases");
    }
  }
  const auto utf8 = canonical.u8string();
  const std::string filename(utf8.begin(), utf8.end());
  auto impl = std::make_unique<Impl>();
  const int rc = sqlite3_open_v2(
      filename.c_str(), &impl->db,
      SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_FULLMUTEX,
      nullptr);
  if (rc != SQLITE_OK) SqlError(impl->db, rc, "Cannot open workspace");
  if (sqlite3_busy_timeout(impl->db, 2500) != SQLITE_OK) {
    Fail(ErrorCode::kStorage, "Cannot configure workspace busy timeout");
  }
  Initialize(impl->db);
  return Workspace(std::move(impl));
}

void Workspace::RegisterBaseline(const BaselineSha& sha,
                                 std::span<const BaselineTile> tiles) {
  ValidateSha(sha);
  ValidateDistinctCells(tiles, kMaxBaselineTiles);
  auto* db = impl_->db;
  WriteTransaction transaction(db);
  if (Exists(db, "SELECT 1 FROM baselines WHERE sha=?", sha.value)) {
    Fail(ErrorCode::kAlreadyExists, "Baseline is already registered");
  }
  Statement insert_baseline(db, "INSERT INTO baselines(sha) VALUES (?)");
  insert_baseline.Bind(1, sha.value);
  insert_baseline.Done();
  Statement insert_tile(db, R"sql(
    INSERT INTO baseline_tiles(sha, map, x, y, tile) VALUES (?, ?, ?, ?, ?)
  )sql");
  for (const auto& tile : tiles) {
    insert_tile.Bind(1, sha.value);
    insert_tile.BindCell(2, tile.cell);
    insert_tile.Bind(5, tile.tile);
    insert_tile.Done();
    insert_tile.Reset();
  }
  transaction.Commit();
}

Snapshot Workspace::CreateVariant(const VariantId& id, std::string_view name,
                                  const BaselineSha& sha) {
  ValidateId(id.value);
  ValidateSha(sha);
  if (name.empty() || name.size() > 256 ||
      name.find('\0') != std::string_view::npos) {
    Fail(ErrorCode::kInvalidArgument, "Variant name must have 1-256 bytes");
  }
  auto* db = impl_->db;
  WriteTransaction transaction(db);
  if (Exists(db, "SELECT 1 FROM variants WHERE id=?", id.value)) {
    Fail(ErrorCode::kAlreadyExists, "Variant ID already exists");
  }
  if (!Exists(db, "SELECT 1 FROM baselines WHERE sha=?", sha.value)) {
    Fail(ErrorCode::kNotFound, "Baseline not found");
  }
  Statement statement(db,
                      "INSERT INTO variants(id, name, baseline) VALUES (?, ?, ?)");
  statement.Bind(1, id.value);
  statement.Bind(2, name);
  statement.Bind(3, sha.value);
  statement.Done();
  Snapshot created{id, sha, 0};
  transaction.Commit();
  return created;
}

Snapshot Workspace::Head(const VariantId& id) const {
  return ReadHead(impl_->db, id);
}

TileId Workspace::ReadTile(const Snapshot& snapshot, TileCell cell) const {
  CheckSnapshot(impl_->db, snapshot, false);
  return ReadTileState(impl_->db, snapshot, cell).tile;
}

void Workspace::CreateProposal(const ProposalId& id, const Snapshot& snapshot,
                               std::span<const TileChange> changes) {
  ValidateId(id.value);
  ValidateDistinctCells(changes, kMaxProposalChanges);
  for (const auto& change : changes) {
    if (change.expected == change.replacement) {
      Fail(ErrorCode::kInvalidArgument, "A tile edit must change the value");
    }
  }
  auto* db = impl_->db;
  WriteTransaction transaction(db);
  if (Exists(db, "SELECT 1 FROM changesets WHERE proposal_id=?", id.value)) {
    Fail(ErrorCode::kAlreadyExists, "Proposal ID already exists");
  }
  CheckSnapshot(db, snapshot, true);
  CheckExpected(db, snapshot, changes);
  Statement insert(db, R"sql(
    INSERT INTO changesets(proposal_id, variant, base_revision)
    VALUES (?, ?, ?)
  )sql");
  insert.Bind(1, id.value);
  insert.Bind(2, snapshot.variant.value);
  insert.Bind(3, snapshot.revision);
  insert.Done();
  InsertChanges(db, sqlite3_last_insert_rowid(db), changes);
  transaction.Commit();
}

Snapshot Workspace::Accept(const ProposalId& id, const Snapshot& approved) {
  ValidateId(id.value);
  auto* db = impl_->db;
  WriteTransaction transaction(db);
  CheckSnapshot(db, approved, true);
  std::int64_t key;
  {
    Statement proposal(db, R"sql(
      SELECT key, variant, base_revision, revision
      FROM changesets WHERE proposal_id=?
    )sql");
    proposal.Bind(1, id.value);
    if (!proposal.Next()) Fail(ErrorCode::kNotFound, "Proposal not found");
    if (proposal.Text(1) != approved.variant.value ||
        proposal.Integer(2) != approved.revision || !proposal.IsNull(3)) {
      Fail(ErrorCode::kConflict, "Proposal does not match the approved snapshot");
    }
    key = proposal.Integer(0);
  }
  CheckExpected(db, approved, ReadChanges(db, key));
  const auto next = AdvanceHead(db, approved);
  Statement update(db,
                   "UPDATE changesets SET revision=? WHERE key=? AND revision IS NULL");
  update.Bind(1, next);
  update.Bind(2, key);
  update.Done();
  if (sqlite3_changes(db) != 1) {
    Fail(ErrorCode::kConflict, "Proposal is no longer pending");
  }
  Snapshot committed{approved.variant, approved.baseline, next};
  transaction.Commit();
  return committed;
}

Snapshot Workspace::Undo(const Snapshot& head, const Snapshot& accepted) {
  if (accepted.variant != head.variant || accepted.baseline != head.baseline) {
    Fail(ErrorCode::kConflict, "Undo target belongs to another variant or baseline");
  }
  const Revision accepted_revision = accepted.revision;
  if (accepted_revision <= 0 || accepted_revision > head.revision) {
    Fail(ErrorCode::kInvalidArgument, "Invalid undo revision for the variant");
  }
  auto* db = impl_->db;
  WriteTransaction transaction(db);
  CheckSnapshot(db, head, true);
  std::int64_t key;
  {
    Statement find_revision(
        db, "SELECT key FROM changesets WHERE variant=? AND revision=?");
    find_revision.Bind(1, head.variant.value);
    find_revision.Bind(2, accepted_revision);
    if (!find_revision.Next()) Fail(ErrorCode::kNotFound, "Revision not found");
    key = find_revision.Integer(0);
  }
  auto inverse = ReadChanges(db, key);
  for (auto& change : inverse) {
    const auto live = ReadTileState(db, head, change.cell);
    if (live.last_touch != accepted_revision || live.tile != change.replacement) {
      Fail(ErrorCode::kConflict, "Undo target tile was edited by a later revision");
    }
    std::swap(change.expected, change.replacement);
  }
  const auto next = AdvanceHead(db, head);
  Statement insert(db, R"sql(
    INSERT INTO changesets(variant, base_revision, revision, undo_of)
    VALUES (?, ?, ?, ?)
  )sql");
  insert.Bind(1, head.variant.value);
  insert.Bind(2, head.revision);
  insert.Bind(3, next);
  insert.Bind(4, accepted_revision);
  insert.Done();
  InsertChanges(db, sqlite3_last_insert_rowid(db), inverse);
  Snapshot committed{head.variant, head.baseline, next};
  transaction.Commit();
  return committed;
}

}  // namespace yaze::workspace
