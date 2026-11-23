#ifndef YAZE_APP_EDITOR_OVERWORLD_LIVE_PROPOSAL_H_
#define YAZE_APP_EDITOR_OVERWORLD_LIVE_PROPOSAL_H_

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "app/editor/dungeon/dungeon_proposal_overlay.h"
#include "app/editor/overworld/painting/tile_painting_manager.h"

namespace yaze::editor {

// A live overworld proposal: Tile16 cells an agent offers to a running editor.
// The editor previews it as a ghost over the real canvas; only the person at
// the editor accepts it, and acceptance is one ordinary undo step per group.
// Cells use the guarded-stencil shape (map-local 0..31, expected + proposed
// Tile16).
//
// v1 packets name one map_id and have no groups: they load as one implicit
// group. v2 packets may span maps (each cell names its map_id), split cells
// into labeled groups that are accepted or rejected separately, and carry
// notes (markers, paths, actors, rects) that are drawn and never applied.
inline constexpr std::string_view kLiveProposalSchema =
    "yaze.overworld_live_proposal.v1";
inline constexpr std::string_view kLiveProposalSchemaV2 =
    "yaze.overworld_live_proposal.v2";
inline constexpr std::string_view kLiveProposalFeedbackSchema =
    "yaze.overworld_live_proposal_feedback.v1";
// Cells per packet (all maps together). One map holds 1024 cells.
inline constexpr int kLiveProposalMaxCells = 4096;
inline constexpr int kLiveProposalMapCells = 1024;
inline constexpr int kLiveProposalMaxGroups = 64;
inline constexpr int kLiveProposalMaxNotes = 256;
inline constexpr int kLiveProposalMaxNotePoints = 64;
// Note labels are review text (packets use sentences of 100-170 chars). The
// panel shows the whole label; the canvas draws a short form.
inline constexpr int kLiveProposalMaxNoteLabel = 400;
inline constexpr int kLiveProposalCanvasNoteLabel = 48;
inline constexpr std::string_view kLiveProposalImplicitGroup = "all";
// Images an agent attaches to a proposal (mockups, before/after renders,
// design sheets). They are shown in the Proposals panel and never written.
inline constexpr int kLiveProposalMaxAttachments = 4;
inline constexpr int kLiveProposalMaxAttachmentSide = 1024;
inline constexpr size_t kLiveProposalMaxAttachmentBytes = 8u << 20;
// Tile16 IDs a packet may require to be defined before Accept.
inline constexpr int kLiveProposalMaxRequiredTile16 = 256;
// An unused Tile16 slot: all four Tile8 words are 0x08AA.
inline constexpr uint16_t kLiveProposalBlankTile16Word = 0x08AA;

enum class LiveProposalCellState { kReady, kConflict, kAlreadyApplied };
enum class LiveProposalView { kAfter, kBefore, kDiff };
enum class LiveProposalDecision { kPending, kAccepted, kRejected };

struct LiveProposalCellPreview {
  bool draw_candidate = false;
  bool draw_status = false;
  bool tint_status = false;
};

LiveProposalCellPreview ResolveLiveProposalCellPreview(
    LiveProposalView view, LiveProposalDecision decision,
    LiveProposalCellState state);

// One PNG attached to a proposal. `path` is relative to the packet folder;
// `sha256` names the file's exact bytes. LoadLiveProposalAttachments fills the
// decoded pixels once at offer time, so a later change to the file cannot
// change what the panel shows. Copies share the pixels.
struct LiveProposalAttachment {
  std::string path;
  std::string sha256;
  std::string caption;
  int width = 0;
  int height = 0;
  std::shared_ptr<const std::vector<uint8_t>> rgba;  // width * height * 4
};

// One proposed cell. `map_id` is resolved at parse time (never -1 in a
// parsed proposal); `group` indexes LiveProposal::groups.
struct LiveProposalCell : GuardedTileCell {
  int map_id = -1;
  int group = 0;
};

// One Tile16 read at a known place; the adjustment baseline.
struct LiveProposalTileSnapshot {
  int map_id = 0;
  int x = 0;
  int y = 0;
  uint16_t tile = 0;
};

// A labeled set of cells decided together. Accept writes the group's ready
// cells as one undo step.
struct LiveProposalGroup {
  std::string id;
  std::string label;
  std::string why;
  uint32_t color_rgba = 0x4FC3F7FF;  // 0xRRGGBBAA
  LiveProposalDecision decision = LiveProposalDecision::kPending;
  // Cells Accept wrote (expected -> proposed). Empty until an Accept writes
  // at least one cell. Undo/Redo compare the live map against these to tell
  // the agent when the accepted step was undone or redone.
  std::vector<LiveProposalCell> applied_cells;
  bool undone = false;  // the accepted step is currently undone
  std::string last_result;
  // Tiles inside the group's bounds (+1 cell margin) read right after
  // Accept. "Done adjusting" and Save report cells that differ from these.
  std::vector<LiveProposalTileSnapshot> adjust_baseline;
  std::string last_adjusted_signature;  // skips a repeated Save entry
};

// A drawn-only note. Points are map pixels (0..511 inside the map; a little
// outside spills into the neighbour). Notes are never applied to the ROM:
// no hook, Accept path or feedback entry turns one into a tile edit.
struct LiveProposalNotePoint {
  bool operator==(const LiveProposalNotePoint&) const = default;
  int x = 0;
  int y = 0;
};
struct LiveProposalNote {
  bool operator==(const LiveProposalNote&) const = default;
  int group = -1;  // -1: proposal-wide
  int map_id = 0;
  ProposalShapeType type =
      ProposalShapeType::kMarker;  // marker|path|actor|rect
  std::vector<LiveProposalNotePoint> points;
  std::string label;
};

// A packet's `requires` entry. Only kind "tile16_define" exists: the listed
// Tile16 IDs must already be defined (not blank) in the loaded ROM, or Accept
// refuses. `defs` names the file that defines them; it is reported, never
// applied.
struct LiveProposalPrerequisite {
  bool operator==(const LiveProposalPrerequisite&) const = default;
  std::string kind;  // tile16_define
  std::vector<int> tile16_ids;
  std::string defs;
};

struct LiveProposal {
  std::string id;
  std::string author;
  std::string title;
  std::string why;
  int schema_version = 1;
  // v1: the packet's map. v2: the top-level map_id, else the first cell's
  // map. Used to focus the canvas and in the offer response.
  int map_id = -1;
  std::vector<LiveProposalCell> cells;
  std::vector<LiveProposalGroup> groups;  // never empty once parsed
  std::vector<LiveProposalNote> notes;
  std::vector<LiveProposalAttachment> attachments;
  std::vector<LiveProposalPrerequisite> prerequisites;  // packet "requires"
  // Absolute path of the offered packet; feedback-<id>.json is written beside
  // it, so packets that share a folder never share a feedback file.
  std::string packet_path;
  std::string packet_sha256;
  // Keep writing to the original review thread across same-ID offers.
  std::string feedback_path;
  // Aggregate of the groups (RefreshLiveProposalDecision): pending while any
  // group is pending, else accepted if any group was accepted, else rejected.
  LiveProposalDecision decision = LiveProposalDecision::kPending;
  std::string last_result;  // shown in the inbox panel
  // Set by LiveProposalInbox::Offer; a re-offer of the same id gets a new
  // value, so the panel can drop an error shown for the previous offer.
  int offer_serial = 0;
};

// Maps the proposal touches, in first-seen order.
std::vector<int> LiveProposalMaps(const LiveProposal& proposal);
// Number of cells in `group`.
int LiveProposalGroupCellCount(const LiveProposal& proposal, int group);
// Recomputes `proposal.decision` from its groups.
void RefreshLiveProposalDecision(LiveProposal& proposal);
// Map-local Tile16 bounds of `group` on `map_id` (inclusive), or nullopt
// when the group has no cell there.
struct LiveProposalCellBounds {
  int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
};
std::optional<LiveProposalCellBounds> LiveProposalGroupBounds(
    const LiveProposal& proposal, int group, int map_id);

// "1 cell", "2 cells": count text for the inbox panel and result lines.
std::string CountLabel(int count, std::string_view singular,
                       std::string_view plural);

// The canvas form of a note label: at most `max_chars` bytes, cut at the last
// space when one is near the end, with "..." appended when shortened.
std::string ShortNoteLabel(std::string_view label,
                           size_t max_chars = kLiveProposalCanvasNoteLabel);

struct LiveProposalConflict {
  int x = 0;
  int y = 0;
  uint16_t expected = 0;
  uint16_t found = 0;
  int map_id = 0;  // last, so v1 aggregate initializers keep their meaning
};

// `states` is parallel to every proposal cell. Counts and cell lists cover
// only the classified group (all groups when the group is -1).
struct LiveProposalClassification {
  std::vector<LiveProposalCellState> states;  // parallel to proposal cells
  int ready = 0;
  int conflicts = 0;
  int already_applied = 0;
  std::vector<LiveProposalCell> ready_cells;
  std::vector<LiveProposalConflict> conflict_cells;
};

// Parses and validates a v1 or v2 packet. Cells must be unique per map, inside
// the 32x32 map, name Tile16 IDs below `tile16_count`, and change the cell
// (expected != proposed); maps must be below `map_count`. A group's cells
// must share one world. Integers outside int range are refused before
// narrowing.
absl::StatusOr<LiveProposal> ParseLiveProposal(std::string_view json_text,
                                               int map_count, int tile16_count);

// Reads every attachment beside `proposal.packet_path`, checks its sha256,
// size and dimensions, and decodes it to RGBA. Any failure refuses the whole
// proposal, so the agent learns at offer time that an image is wrong.
absl::Status LoadLiveProposalAttachments(LiveProposal& proposal);

// `current(map_id, x, y)` returns the live Tile16 at a map-local cell,
// including unsaved edits. A cell is ready when it still holds `expected`,
// already applied when it holds `proposed`, and a conflict otherwise.
LiveProposalClassification ClassifyLiveProposal(
    const LiveProposal& proposal,
    const std::function<uint16_t(int map_id, int x, int y)>& current,
    int group = -1);

// `<packet folder>/feedback-<id>.json`.
std::string LiveProposalFeedbackPath(std::string_view packet_path,
                                     std::string_view id);

// Where a comment is pinned: the group's bounds on one map, or one cell.
// Written into the feedback entry as the draft of a canvas annotation
// (target "map:0xNN", link "proposal:<id>#<group>").
struct LiveProposalAnnotationDraft {
  std::string target;  // map:0x58
  std::string link;    // proposal:<id>#<group>
  int map_id = 0;
  // Map-pixel rect, half-open.
  int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
  std::string note;
};

struct LiveProposalCellRef {
  int map_id = 0;
  int x = 0;
  int y = 0;
};

// One cell the person changed after accepting a group.
struct LiveProposalAdjustedCell {
  int map_id = 0;
  int x = 0;
  int y = 0;
  uint16_t before = 0;  // live tile right after Accept
  uint16_t after = 0;   // live tile now
  bool in_proposal = false;
  uint16_t proposed = 0;  // set when in_proposal
};

struct LiveProposalFeedbackEntry {
  // accepted | accept_failed | rejected | commented | undone | redone |
  // adjusted
  std::string decision;
  std::string comment;
  int cells_applied = 0;
  int already_applied = 0;
  std::vector<LiveProposalConflict> conflicts;
  std::string rom_path;
  std::string at_utc;  // 2026-11-16T14:12:00Z
  // v2 fields stay after the v1 ones so v1 aggregate initializers still work.
  std::string group;  // group id; empty for a whole-proposal entry
  std::optional<LiveProposalCellRef> cell;  // commented on one cell
  std::optional<LiveProposalAnnotationDraft> annotation;
  std::vector<LiveProposalAdjustedCell> adjusted;
  std::string adjusted_trigger;  // done_adjusting | save
};

// Builds feedback JSON with `entry` appended to the history in
// `existing_json` (the current file text; empty when there is none). Refuses
// rather than drops history: an existing file that does not parse, is not a
// feedback object, or belongs to another proposal id is an error.
absl::StatusOr<std::string> BuildLiveProposalFeedback(
    const LiveProposal& proposal, const LiveProposalFeedbackEntry& entry,
    std::string_view existing_json);

// Appends `entry` to the proposal's feedback file (unique temp + rename).
absl::Status WriteLiveProposalFeedback(const LiveProposal& proposal,
                                       const LiveProposalFeedbackEntry& entry);

// What the decision functions below need from the editor. `read` returns the
// live Tile16 at a map-local cell (unsaved edits included). `apply` writes
// guarded cells (each naming its map) as one undo step, all or none, and
// returns the count changed. `pin_annotation`, when set, pins a comment on
// the canvas; unset, comments go to the feedback file only.
struct LiveProposalHooks {
  std::function<absl::StatusOr<uint16_t>(int map_id, int x, int y)> read;
  std::function<absl::StatusOr<int>(const std::vector<LiveProposalCell>& cells)>
      apply;
  std::function<absl::Status(const LiveProposal&,
                             const LiveProposalFeedbackEntry&)>
      write_feedback = WriteLiveProposalFeedback;
  // TODO(canvas-annotations): bind to the canvas annotation store once it
  // lands on master (target map:<id>, link proposal:<id>#<group>).
  std::function<absl::Status(const LiveProposalAnnotationDraft&)>
      pin_annotation;
  // True when Tile16 `id` is defined in the loaded ROM (not blank). Needed
  // only by proposals with prerequisites; unset, such a proposal cannot be
  // accepted.
  std::function<absl::StatusOr<bool>(int tile16_id)> tile16_defined;
  std::string rom_path;
  std::string at_utc;
};

// OK when every prerequisite holds. Otherwise FailedPrecondition naming the
// missing Tile16 IDs ("Missing prerequisite tile16 defs: 0xF2B, 0xF5C (from
// defs.json)").
absl::Status CheckLiveProposalPrerequisites(const LiveProposal& proposal,
                                            const LiveProposalHooks& hooks);

// The annotation a comment on `group` (or on one of its cells) pins.
LiveProposalAnnotationDraft MakeLiveProposalAnnotation(
    const LiveProposal& proposal, int group,
    const std::optional<LiveProposalCellRef>& cell, std::string_view note);

// Classifies against `hooks.read`; the first read error is returned.
absl::StatusOr<LiveProposalClassification> ClassifyLiveProposalWith(
    const LiveProposal& proposal, const LiveProposalHooks& hooks,
    int group = -1);

// Each decision below acts on one group (index into proposal.groups; a v1
// packet has only group 0) and refreshes the proposal's aggregate decision.
//
// Accept writes the "accepted" feedback entry first. If that write fails,
// nothing changes (the group stays pending and Accept can be retried). If
// the cell write then fails, the group stays pending and an "accept_failed"
// entry follows. On success the adjustment baseline is read. Returns the
// number of cells written.
absl::StatusOr<int> AcceptLiveProposalWith(LiveProposal& proposal,
                                           const LiveProposalHooks& hooks,
                                           int group = 0);
// Reject and Comment also write feedback before changing the proposal.
absl::Status RejectLiveProposalWith(LiveProposal& proposal, std::string comment,
                                    const LiveProposalHooks& hooks,
                                    int group = 0);
// A comment on a group, or on one of its cells when `cell` is set. The entry
// carries the annotation draft; `hooks.pin_annotation` pins it when set.
absl::Status CommentLiveProposalWith(
    LiveProposal& proposal, std::string comment, const LiveProposalHooks& hooks,
    int group = 0, std::optional<LiveProposalCellRef> cell = std::nullopt);
// After Undo/Redo, for every group: an accepted group whose written cells
// all read `expected` again returns to pending (ghost shown again, "undone"
// entry); an undone one whose cells all read `proposed` again is accepted
// ("redone"). The map is the truth here, so a failed feedback write is
// reported in last_result but does not block the state change. Returns true
// on a change.
bool SyncLiveProposalWith(LiveProposal& proposal,
                          const LiveProposalHooks& hooks);

// Cells inside an accepted group's bounds (+1 margin) that differ from the
// tiles read right after Accept.
absl::StatusOr<std::vector<LiveProposalAdjustedCell>>
DiffLiveProposalAdjustments(const LiveProposal& proposal, int group,
                            const LiveProposalHooks& hooks);
// Writes an "adjusted" entry for an accepted group. `trigger` is
// "done_adjusting" (always writes, even with no changed cell) or "save"
// (writes only when the changed cells differ from the last entry). Returns
// the number of changed cells, or -1 when nothing was written.
absl::StatusOr<int> RecordLiveProposalAdjustmentsWith(
    LiveProposal& proposal, int group, const LiveProposalHooks& hooks,
    std::string_view trigger);

// Pending and decided proposals for one editor session. Not persisted: the
// packets and feedback files in the proposal folder are the durable record.
class LiveProposalInbox {
 public:
  // A same-ID revision keeps originals and carries forward unchanged groups.
  // Returns the selected index, or leaves the inbox intact on failure.
  absl::StatusOr<int> Offer(LiveProposal proposal);
  LiveProposal* Find(std::string_view id);
  LiveProposal* Selected();
  const std::vector<LiveProposal>& proposals() const { return proposals_; }
  int PendingCount() const;
  int selected_index() const { return selected_; }
  void Select(int index);
  bool SelectCell(size_t index);
  std::optional<size_t> selected_cell() const { return selected_cell_; }
  // Group of the selected proposal shown in the panel's detail view.
  int selected_group() const { return selected_group_; }
  void SelectGroup(int group);
  // Drops every proposal (the ROM they were offered against is gone).
  void Clear();

  LiveProposalView view = LiveProposalView::kAfter;
  // ImGui frame on which the inbox panel last drew; the canvas ghost shows
  // only while the panel is open.
  int panel_frame = -100;
  // Cell list shows conflicts only.
  bool conflicts_only = false;

 private:
  // First guard at each location across all revisions of an ID, including
  // withdrawn cells. Session state, independent of any particular packet.
  using OriginalTiles = std::map<std::tuple<int, int, int>, uint16_t>;
  std::map<std::string, OriginalTiles> original_tiles_;
  std::vector<LiveProposal> proposals_;
  int selected_ = -1;
  std::optional<size_t> selected_cell_;
  int selected_group_ = 0;
  int next_offer_serial_ = 1;
};

}  // namespace yaze::editor

#endif  // YAZE_APP_EDITOR_OVERWORLD_LIVE_PROPOSAL_H_
