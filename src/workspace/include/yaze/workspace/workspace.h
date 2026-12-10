#ifndef YAZE_WORKSPACE_WORKSPACE_H_
#define YAZE_WORKSPACE_WORKSPACE_H_

#include <cstdint>
#include <filesystem>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>

namespace yaze::workspace {

struct VariantId {
  std::string value;
  bool operator==(const VariantId&) const = default;
};

struct ProposalId {
  std::string value;
  bool operator==(const ProposalId&) const = default;
};

struct BaselineSha {
  std::string value;
  bool operator==(const BaselineSha&) const = default;
};

using Revision = std::int64_t;
using TileId = std::uint16_t;

struct Snapshot {
  VariantId variant;
  BaselineSha baseline;
  Revision revision = 0;
  bool operator==(const Snapshot&) const = default;
};

struct TileCell {
  std::uint16_t map;
  std::uint16_t x;
  std::uint16_t y;
  bool operator==(const TileCell&) const = default;
};

struct BaselineTile {
  TileCell cell;
  TileId tile;
};

struct TileChange {
  TileCell cell;
  TileId expected;
  TileId replacement;
};

enum class ErrorCode {
  kInvalidArgument,
  kNotFound,
  kAlreadyExists,
  kConflict,
  kBusy,
  kStorage,
};

class WorkspaceError : public std::runtime_error {
 public:
  WorkspaceError(ErrorCode code, const std::string& message);
  ErrorCode code() const noexcept { return code_; }

 private:
  ErrorCode code_;
};

// One SQLite connection. Use separate handles for concurrent actors. All
// rejected mutations throw WorkspaceError and leave the transaction unchanged.
class Workspace {
 public:
  static Workspace Open(const std::filesystem::path& database);

  Workspace(Workspace&&) noexcept;
  Workspace& operator=(Workspace&&) noexcept;
  ~Workspace();

  // The producer supplies the exact SHA-256 and already-decoded known cells.
  // The kernel stores only the sparse cell values, not a cartridge or assets.
  // An existing baseline cannot be replaced.
  void RegisterBaseline(const BaselineSha& sha, std::span<const BaselineTile> tiles);
  Snapshot CreateVariant(const VariantId& id, std::string_view name,
                         const BaselineSha& sha);

  Snapshot Head(const VariantId& id) const;
  // Read an existing historical snapshot, including revision zero. An unknown
  // cell is not editable and has no default value.
  TileId ReadTile(const Snapshot& snapshot, TileCell cell) const;

  // Drafts are immutable and do not advance the head. V1 requires an exact
  // current snapshot at offer and at acceptance, even for disjoint edits.
  void CreateProposal(const ProposalId& id, const Snapshot& snapshot,
                      std::span<const TileChange> changes);
  Snapshot Accept(const ProposalId& id, const Snapshot& approved);
  // Apply a guarded inverse of an accepted snapshot in this variant. A
  // later touch of any target cell (even an ABA)
  // blocks undo. The inverse advances the head and retains original history.
  Snapshot Undo(const Snapshot& head, const Snapshot& accepted);

 private:
  struct Impl;
  explicit Workspace(std::unique_ptr<Impl> impl);
  std::unique_ptr<Impl> impl_;
};

}  // namespace yaze::workspace

#endif  // YAZE_WORKSPACE_WORKSPACE_H_
