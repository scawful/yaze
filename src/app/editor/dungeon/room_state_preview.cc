#include "app/editor/dungeon/room_state_preview.h"

#include <system_error>
#include <utility>
#include <vector>

#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "app/gfx/resource/arena.h"
#include "core/project.h"
#include "rom/rom.h"
#include "zelda3/dungeon/room.h"

namespace yaze {
namespace editor {

namespace {

namespace fs = std::filesystem;

constexpr std::chrono::milliseconds kManifestCheckInterval{1000};

// FNV-1a over the room's custom collision, so an edit to it refreshes the
// water view without the room's render revision changing.
uint64_t HashCustomCollision(const zelda3::Room& room) {
  const auto& custom = room.custom_collision();
  if (!custom.has_data) {
    return 0;
  }
  uint64_t hash = 1469598103934665603ULL;
  for (const uint8_t tile : custom.tiles) {
    hash = (hash ^ tile) * 1099511628211ULL;
  }
  return (hash ^ custom.overrides.count()) * 1099511628211ULL;
}

}  // namespace

std::string DescribeRoomStateConditions(
    const zelda3::RoomStateDefinition& state) {
  if (state.when.empty()) {
    return "always";
  }
  std::vector<std::string> parts;
  parts.reserve(state.when.size());
  for (const auto& condition : state.when) {
    const std::string name = condition.symbol.empty()
                                 ? absl::StrFormat("$%06X", condition.address)
                                 : condition.symbol;
    parts.push_back(absl::StrFormat("%s & $%02X %s", name, condition.mask,
                                    condition.set ? "set" : "clear"));
  }
  return absl::StrJoin(parts, " and ");
}

std::string DescribeRoomStateSource(const zelda3::RoomStateSource& source) {
  return source.native ? "native" : source.file;
}

RoomStatePreview::RoomStatePreview() = default;

RoomStatePreview::~RoomStatePreview() {
  DropPreviewRoom();
}

void RoomStatePreview::Reset() {
  ClearSelection();
  rom_ = nullptr;
  game_data_ = nullptr;
  project_ = nullptr;
  project_code_folder_.clear();
  bound_directly_ = false;
  root_.clear();
  manifest_path_.clear();
  manifest_.reset();
  manifest_error_.clear();
  manifest_write_time_.reset();
  next_manifest_check_ = {};
}

void RoomStatePreview::InvalidateRender() {
  DropPreviewRoom();
}

void RoomStatePreview::Sync(Rom* rom, zelda3::GameData* game_data,
                            const project::YazeProject* project) {
  if (bound_directly_) {
    return;
  }
  const std::string code_folder =
      project != nullptr ? project->code_folder : std::string();
  const auto now = std::chrono::steady_clock::now();
  if (rom != rom_ || game_data != game_data_ || project != project_ ||
      code_folder != project_code_folder_) {
    Reset();
    rom_ = rom;
    game_data_ = game_data;
    project_ = project;
    project_code_folder_ = code_folder;
    if (project != nullptr && !code_folder.empty()) {
      root_ = fs::path(project->GetAbsolutePath(code_folder));
      manifest_path_ = root_ / kManifestRelativePath;
    }
    LoadManifestFile();
    next_manifest_check_ = now + kManifestCheckInterval;
    return;
  }
  if (manifest_path_.empty() || now < next_manifest_check_) {
    return;
  }
  next_manifest_check_ = now + kManifestCheckInterval;

  std::error_code ec;
  std::optional<fs::file_time_type> write_time;
  if (fs::is_regular_file(manifest_path_, ec)) {
    const auto time = fs::last_write_time(manifest_path_, ec);
    if (!ec) {
      write_time = time;
    }
  }
  if (write_time == manifest_write_time_) {
    return;
  }
  // The file changed, appeared or went away. Reload it and keep showing the
  // same state when the new manifest still has it.
  const int room_id = selected_room_id_;
  const std::string state =
      resolved_.has_value() ? resolved_->definition.name : std::string();
  LoadManifestFile();
  if (!state.empty()) {
    Select(room_id, state).IgnoreError();
  }
}

void RoomStatePreview::SetManifest(Rom* rom, zelda3::GameData* game_data,
                                   zelda3::RoomStateManifest manifest,
                                   fs::path root) {
  Reset();
  rom_ = rom;
  game_data_ = game_data;
  bound_directly_ = true;
  root_ = std::move(root);
  manifest_ = std::move(manifest);
}

const zelda3::RoomStateSet* RoomStatePreview::StatesFor(int room_id) const {
  if (!manifest_.has_value()) {
    return nullptr;
  }
  const zelda3::RoomStateSet* room = manifest_->FindRoom(room_id);
  return (room != nullptr && !room->states.empty()) ? room : nullptr;
}

absl::Status RoomStatePreview::Select(int room_id,
                                      std::string_view state_name) {
  ClearSelection();
  if (state_name.empty()) {
    return absl::OkStatus();
  }
  const auto fail = [&](absl::Status status) {
    error_room_id_ = room_id;
    select_error_ = std::string(status.message());
    return status;
  };
  if (!manifest_.has_value()) {
    return fail(absl::FailedPreconditionError(absl::StrFormat(
        "room 0x%02X state '%s': no room-state manifest is loaded", room_id,
        state_name)));
  }
  if (rom_ == nullptr || !rom_->is_loaded()) {
    return fail(absl::FailedPreconditionError(absl::StrFormat(
        "room 0x%02X state '%s': no ROM is loaded", room_id, state_name)));
  }
  auto resolved =
      zelda3::ResolveRoomState(*manifest_, room_id, state_name, root_);
  if (!resolved.ok()) {
    return fail(resolved.status());
  }
  auto matches = zelda3::RoomStateObjectsMatchSaved(*rom_, *resolved);
  if (!matches.ok()) {
    return fail(absl::Status(
        matches.status().code(),
        absl::StrFormat(
            "room 0x%02X state '%s': saved object stream cannot be read: %s",
            room_id, state_name, matches.status().message())));
  }
  resolved_ = std::move(*resolved);
  selected_room_id_ = room_id;
  objects_match_saved_ = *matches;
  return absl::OkStatus();
}

std::string_view RoomStatePreview::selected_state(int room_id) const {
  return previewing(room_id) ? std::string_view(resolved_->definition.name)
                             : std::string_view();
}

std::string_view RoomStatePreview::select_error(int room_id) const {
  return error_room_id_ == room_id ? std::string_view(select_error_)
                                   : std::string_view();
}

zelda3::Room* RoomStatePreview::PreviewRoom(int room_id,
                                            uint8_t entrance_blockset) {
  if (!previewing(room_id) || rom_ == nullptr) {
    return nullptr;
  }
  if (preview_room_ != nullptr &&
      preview_entrance_blockset_ == entrance_blockset) {
    return preview_room_.get();
  }
  DropPreviewRoom();
  preview_room_ = std::make_unique<zelda3::Room>(
      zelda3::LoadRoomForState(rom_, *resolved_));
  preview_room_->SetGameData(game_data_);
  preview_room_->SetRenderEntranceBlockset(entrance_blockset);
  preview_room_->LoadSprites();
  preview_entrance_blockset_ = entrance_blockset;
  ++preview_generation_;
  return preview_room_.get();
}

const RoomWaterView* RoomStatePreview::WaterView(const zelda3::Room& room,
                                                 bool state_preview) {
  if (rom_ == nullptr) {
    return nullptr;
  }
  if (state_preview &&
      (!resolved_.has_value() || &room != preview_room_.get())) {
    return nullptr;
  }
  const uint64_t revision = room.composite_source_revision();
  const uint64_t collision_hash = HashCustomCollision(room);
  if (water_view_ != nullptr && water_room_ == &room &&
      water_room_revision_ == revision &&
      water_collision_hash_ == collision_hash &&
      water_generation_ == preview_generation_ &&
      water_state_preview_ == state_preview) {
    return water_view_.get();
  }
  static const std::vector<zelda3::RoomStateCollisionRun> kNoRuns;
  const auto& runs = state_preview ? resolved_->collision_runs : kNoRuns;
  auto view = std::make_unique<RoomWaterView>();
  view->collision = zelda3::ComputeRoomStateCollision(*rom_, room, runs);
  view->classes = zelda3::ClassifyRoomWater(view->collision.maps);
  water_view_ = std::move(view);
  water_room_ = &room;
  water_room_revision_ = revision;
  water_collision_hash_ = collision_hash;
  water_generation_ = preview_generation_;
  water_state_preview_ = state_preview;
  return water_view_.get();
}

void RoomStatePreview::LoadManifestFile() {
  ClearSelection();
  manifest_.reset();
  manifest_error_.clear();
  manifest_write_time_.reset();
  if (manifest_path_.empty()) {
    return;
  }
  std::error_code ec;
  if (!fs::is_regular_file(manifest_path_, ec)) {
    return;  // A project without the file has no room states.
  }
  const auto write_time = fs::last_write_time(manifest_path_, ec);
  if (!ec) {
    manifest_write_time_ = write_time;
  }
  auto manifest = zelda3::LoadRoomStateManifestFile(manifest_path_);
  if (!manifest.ok()) {
    manifest_error_ = std::string(manifest.status().message());
    return;
  }
  manifest_ = std::move(*manifest);
}

void RoomStatePreview::DropPreviewRoom() {
  if (preview_room_ != nullptr) {
    // Bitmap surfaces come from the Arena pool and are not returned by the
    // Bitmap destructor; hand them back before the room goes away.
    auto& arena = gfx::Arena::Get();
    arena.RetireBitmap(preview_room_->bg1_buffer().bitmap());
    arena.RetireBitmap(preview_room_->bg2_buffer().bitmap());
    arena.RetireBitmap(preview_room_->object_bg1_buffer().bitmap());
    arena.RetireBitmap(preview_room_->object_bg2_buffer().bitmap());
    preview_room_.reset();
    ++preview_generation_;
  }
  water_view_.reset();
  water_room_ = nullptr;
}

void RoomStatePreview::ClearSelection() {
  DropPreviewRoom();
  selected_room_id_ = -1;
  resolved_.reset();
  objects_match_saved_ = false;
  error_room_id_ = -1;
  select_error_.clear();
}

}  // namespace editor
}  // namespace yaze
