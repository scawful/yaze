#include "app/editor/dungeon/ui/window/dungeon_wall_kit_studio_panel.h"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <set>
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "app/editor/dungeon/door_color_proposal.h"
#include "app/editor/dungeon/dungeon_canvas_viewer.h"
#include "app/editor/events/core_events.h"
#include "app/editor/registry/content_registry.h"
#include "app/editor/registry/undo_action.h"
#include "app/editor/session_types.h"
#include "app/gfx/resource/arena.h"
#include "app/gfx/resource/bitmap_texture_queue.h"
#include "core/source_artifact_publisher.h"
#include "imgui/imgui.h"
#include "util/file_util.h"
#include "util/macro.h"
#include "zelda3/dungeon/custom_object.h"
#include "zelda3/dungeon/door_frame_word.h"
#include "zelda3/dungeon/dungeon_spawn_point.h"
#include "zelda3/dungeon/object_drawer.h"
#include "zelda3/dungeon/object_layer_semantics.h"
#include "zelda3/dungeon/overworld_entrance_context.h"
#include "zelda3/dungeon/room_collision.h"
#include "zelda3/dungeon/room_object.h"

namespace yaze::editor {
namespace {
std::string CharacterClients(Rom& rom, const zelda3::Room& room,
                             int character) {
  const auto* game = room.game_data();
  const int pal = room.ResolveDungeonPaletteId();
  if (!game || pal < 0 ||
      static_cast<size_t>(pal) >= game->palette_groups.dungeon_main.size())
    return "Room palette unavailable";
  auto colors = zelda3::BuildDungeonRenderPaletteGroupFromGameData(
      game->palette_groups.dungeon_main[pal], game);
  zelda3::ObjectDrawer drawer(&rom, room.id(), room.get_gfx_buffer().data());
  bool override = false;
  std::optional<zelda3::CompiledWallProfile> profile;
  const auto status =
      room.ResolveWallProfileOverrideForDraw(&override, &profile);
  if (!status.ok())
    return std::string(status.message());
  if (override)
    drawer.SetCompiledWallProfileOverride(profile);
  drawer.SetRoomFloorGraphics(room.floor1(), room.floor2());
  drawer.SetAbyssWorldPreview(room.abyss_world_preview());
  drawer.SetTilePatternWordOverrides(&room.tile_pattern_word_overrides());
  drawer.SetExpandedEntityCatalog(room.expanded_catalog());
  drawer.SetBG1RevealMaskSource(gfx::BG1RevealMaskSource::kBG2Objects);
  gfx::BackgroundBuffer bg1(512, 512), bg2(512, 512), layout1(512, 512),
      layout2(512, 512);
  for (auto* bg : {&bg1, &bg2}) {
    bg->EnsureBitmapInitialized();
    bg->bitmap().Fill(255);
    bg->ClearBuffer();
  }
  layout1.buffer() = room.bg1_buffer().buffer();
  layout2.buffer() = room.bg2_buffer().buffer();
  auto draws_character = [&](const auto& writes) {
    return std::any_of(writes.begin(), writes.end(), [&](const auto& write) {
      return write.tile_id == character;
    });
  };
  std::string report;
  int errors = 0;
  const auto& objects = room.GetTileObjects();
  for (int pass = 0; pass < 3; ++pass)
    for (size_t index = 0; index < objects.size(); ++index) {
      auto obj = objects[index];
      if (!zelda3::UsesRoomObjectStream(obj) ||
          std::min<int>(obj.GetLayerValue(), 2) != pass)
        continue;
      obj.layer_ = zelda3::MapRoomObjectListIndexToDrawLayer(pass);
      std::vector<zelda3::ObjectDrawer::TileTrace> writes;
      drawer.SetTraceCollector(&writes, false);
      auto draw = drawer.DrawObject(obj, bg1, bg2, colors,
                                    room.GetDungeonState(), &layout1, &layout2);
      drawer.ClearTraceCollector();
      if (!draw.ok())
        ++errors;
      if (draws_character(writes)) {
        const char* kind =
            obj.is_expanded_                                    ? "expanded"
            : zelda3::HasActiveCustomObjectOverride(obj)        ? "custom"
            : profile && profile->class_words.contains(obj.id_) ? "kit class"
                                                                : "native";
        report += absl::StrFormat("%s $%03X · #%d (%d,%d)\n", kind,
                                  obj.is_expanded_ ? obj.expanded_id_ : obj.id_,
                                  index, obj.x_, obj.y_);
      }
    }
  const auto& doors = room.GetDoors();
  for (size_t i = 0; i < doors.size(); ++i) {
    const auto& d = doors[i];
    if (draws_character(drawer.TraceDoorTiles({d.type, d.direction, d.position},
                                              i, room.GetDungeonState())))
      report += absl::StrFormat("door #%d · %s\n", i,
                                zelda3::GetDoorTypeName(d.type));
  }
  gfx::Arena::Get().RetireBitmap(bg1.bitmap());
  gfx::Arena::Get().RetireBitmap(bg2.bitmap());
  if (report.empty())
    report = "No matching placed-object or door writes in this view.\n";
  if (errors)
    report += absl::StrFormat("%d object draws could not be replayed.", errors);
  return report;
}

class PatternWordAction final : public UndoAction {
 public:
  PatternWordAction(std::function<absl::Status(uint16_t)> write,
                    uint16_t before, uint16_t after)
      : write_(std::move(write)), before_(before), after_(after) {}
  absl::Status Undo() override { return write_(before_); }
  absl::Status Redo() override { return write_(after_); }
  std::string Description() const override { return "Edit placed frame cell"; }

 private:
  std::function<absl::Status(uint16_t)> write_;
  uint16_t before_, after_;
};
}  // namespace

void DungeonWallKitStudioPanel::EndPlacedPreview() {
  if (placed_)
    placed_->review.reset();
  if (!placed_preview_active_)
    return;
  placed_preview_active_ = false;
  if (!rooms_ || !placed_)
    return;
  if (auto* room = rooms_->GetIfMaterialized(placed_->room_id)) {
    if (expanded_preview_) {
      room->SetExpandedEntityCatalog(previous_catalog_);
      room->MarkObjectsDirty();
    }
    expanded_preview_ = previous_catalog_ = nullptr;
    room->SetDrawItemIndicators(prior_item_indicators_);
    room->SetTilePatternWordOverrides(prior_tile_overrides_);
    if (previous_custom_profile_)
      room->SetCustomWallProfilePreview(*previous_custom_profile_);
    else
      room->SetWallKitPreviewMode(previous_mode_, previous_profile_id_);
    room->PrepareForRender();
    if (on_preview_changed_)
      on_preview_changed_(room->id());
  }
  previous_custom_profile_.reset();
}

void DungeonWallKitStudioPanel::OpenPlacedPattern(int room_id, bool door,
                                                  size_t index) {
  BindPlacedPattern(room_id, door, index, true);
}

void DungeonWallKitStudioPanel::BindPlacedPattern(int room_id, bool door,
                                                  size_t index, bool preview) {
  studio_page_ = StudioPage::Placement;
  affected_room_id_ = -1;
  affected_preview_.reset();
  if ((placed_ && placed_->review) || HasFrameChanges() ||
      words_file_.dirty() || !live_pattern_word_overrides_.empty()) {
    pattern_status_ =
        "Save or revert the open pattern before selecting a different "
        "placement.";
    pattern_status_is_error_ = true;
    return;
  }
  if (!rooms_ || !rom_ || room_id < 0 || room_id >= rooms_->size())
    return;
  auto* room = rooms_->TryEnsureRoom(room_id);
  if (!room || (door ? index >= room->GetDoors().size()
                     : index >= room->GetTileObjects().size()))
    return;
  EndPlacedPreview();
  SetCurrentRoomId(room_id);
  SyncProjectManifests();
  auto& p = *(placed_ = std::make_shared<PlacedPattern>());
  p.room_id = room_id;
  p.project_file = project_ ? project_->filepath : "";
  p.project_code_folder = bound_code_folder_;
  p.door = door;
  p.index = index;
  pattern_status_.clear();
  selected_pattern_cell_index_ = 0;
  namespace fs = std::filesystem;
  using namespace zelda3;
  const fs::path code(bound_code_folder_);
  auto resolver =
      project_wall_kit_resolver_ ? &*project_wall_kit_resolver_ : nullptr;
  std::string physical_kit;
  if (resolver) {
    p.kit_name = resolver->KitNameForRoom(room_id);
    p.profile_name = resolver->ProfileNameForRoom(room_id);
    auto owner = resolver->GraphicsSourceKitName(p.kit_name);
    if (owner.ok())
      physical_kit = *owner;
  }
  auto placements = zelda3::ReadEntrancePlacementMaps(*rom_);
  if (placements.ok()) {
    p.entrance_maps_loaded = true;
    p.entrance_maps = std::move(*placements);
  }
  p.graphics_owner = physical_kit;
  if (resolver && !physical_kit.empty()) {
    auto routes = resolver->GraphicsRoutes(physical_kit);
    if (routes.ok())
      p.graphics_routes = std::move(*routes);
    else
      p.graphics_error = std::string(routes.status().message());
  }
  requested_graphics_entrance_ = -1;
  if (room->abyss_style_preview()) {
    p.title = "Alternate-world placement";
    p.binding_error = "Alternate-world pattern source is unresolved.";
    return;
  }
  if (project_ && !project_->dungeon_tile_patterns.empty()) {
    const auto source =
        project_->GetAbsolutePath(project_->dungeon_tile_patterns);
    auto asm_source = LoadDungeonTilePatterns(source);
    if (!asm_source.ok()) {
      p.binding_error = std::string(asm_source.status().message());
      return;
    }
    p.native_source = std::move(*asm_source);
  }
  const auto* patterns = p.native_source ? &*p.native_source : nullptr;
  absl::StatusOr<ResolvedTilePatternGrid> native =
      absl::NotFoundError("No native tile span");
  if (door) {
    const auto& d = room->GetDoors()[index];
    std::tie(p.x, p.y) = d.GetTileCoords();
    p.title = absl::StrFormat("%s %s · position $%02X",
                              GetDoorDirectionName(d.direction),
                              GetDoorTypeName(d.type), d.position);
    if (d.direction == DoorDirection::South &&
        d.type == DoorType::FancyDungeonExit)
      p.role = "grand_exit_s";
    const auto* state = room->GetDungeonState();
    native = ResolvePlacedDoorTilePattern(
        rom_, d.direction, d.type, patterns,
        state && state->IsDoorOpen(room_id, index),
        state && state->IsDoorSwitchActive(room_id), &p.native_offset);
  } else {
    const auto& o = room->GetTileObjects()[index];
    p.x = o.x_;
    p.y = o.y_;
    p.object_id = o.id_;
    p.title = absl::StrFormat("$%03X %s · layer %d · size %d", o.id_,
                              GetObjectName(o.id_), static_cast<int>(o.layer_),
                              o.size_);
    if (o.is_expanded_) {
      p.title = absl::StrFormat("Expanded $%03X · variant %d · flags $%02X",
                                o.expanded_id_, o.size_, o.expanded_flags_);
      auto expanded = ExpandedPatternDocument::Open(*rom_, code, o.expanded_id_,
                                                    o.size_, o.expanded_flags_);
      if (!expanded.ok())
        p.binding_error = std::string(expanded.status().message());
      else {
        p.expanded = std::move(*expanded);
        RefreshPlacedPreview(*room);
      }
      return;
    }
    if (HasActiveCustomObjectOverride(o)) {
      p.custom_subtype = o.size_ & 0x1F;
      auto files = CustomObjectManager::Get().GetEffectiveFileList(o.id_);
      if (static_cast<size_t>(p.custom_subtype) < files.size())
        p.tiles.label = files[p.custom_subtype];
      p.binding_error = "This placement draws a project custom object.";
      return;
    }
    if (IsProjectDefinedObjectSlot(o.id_)) {
      p.binding_error = "No custom asset is loaded for this placement.";
      return;
    }
    if (o.id_ == 0x138)
      p.role = "stair_up_n";
    if (o.id_ == 0x139)
      p.role = "stair_down_n";
    if (o.id_ == 0xc4 || o.id_ == 0xdb)
      native = ResolveRoomFloorTilePattern(
          rom_, o.id_ == 0xc4 ? room->floor1() : room->floor2(), patterns);
    else
      native = ResolveObjectTilePattern(rom_, o.id_, patterns);
  }
  auto manifest = DungeonStyleManifest::LoadFromFile(
      code / "Dungeons/Data/wall_profiles/wall_profiles.json");
  if (!physical_kit.empty() && (!p.role.empty() || p.native_offset)) {
    auto frame =
        DoorFrameDocument::Open(code, physical_kit, p.role, p.native_offset);
    if (frame.ok())
      p.frame = std::move(*frame);
    else if (!absl::IsNotFound(frame.status())) {
      p.binding_error = std::string(frame.status().message());
      return;
    }
  }
  std::set<std::string> consumers;
  if (manifest.ok() && resolver) {
    std::string words_name;
    for (const auto& spec : manifest->profiles())
      if (spec.name == p.profile_name)
        words_name = spec.words_file;
    if (!door && !p.frame && !words_name.empty()) {
      auto path = fs::path(manifest->source_path()).parent_path() / words_name;
      auto words = DungeonWallWordsFile::LoadFromFile(path);
      if (!words.ok()) {
        p.binding_error = std::string(words.status().message());
        return;
      }
      if (auto* registered = words->FindClass(p.object_id)) {
        p.wall = true;
        p.original = *registered;
        const auto shape =
            DescribeWallClassGrid(p.object_id, p.original.size());
        p.tiles.label = words_name;
        p.tiles.cols = shape.cols;
        p.tiles.rows = shape.rows;
        p.tiles.column_major = shape.column_major;
        auto active = resolver->ResolveForRoom(room_id, *rom_);
        if (!active.ok() || !*active ||
            !(**active).class_words.contains(p.object_id) ||
            (**active).class_words.at(p.object_id).size() !=
                p.original.size()) {
          p.binding_error =
              "The assigned profile has different class geometry.";
          return;
        }
        p.original = (**active).class_words.at(p.object_id);
        for (int i = 0; i < static_cast<int>(p.original.size()); ++i) {
          p.tiles.cells.push_back(
              {shape.column_major ? i / shape.rows : i % shape.cols,
               shape.column_major ? i % shape.rows : i / shape.cols, 0,
               p.original[i], false});
        }
      }
    }
    for (const auto& spec : manifest->profiles()) {
      if (p.wall && spec.words_file == words_name)
        consumers.insert(spec.name);
      if (!p.frame || spec.kit.empty())
        continue;
      auto owner = resolver->GraphicsSourceKitName(spec.kit);
      if (!owner.ok())
        continue;
      if (*owner == physical_kit) {
        consumers.insert(spec.name);
        continue;
      }
      std::ifstream stream(code / "Dungeons/Data/kits" /
                           (*owner + ".kit.json"));
      auto desc = nlohmann::json::parse(stream, nullptr, false);
      // A malformed kit file must not throw inside the ImGui frame.
      if (!desc.is_object() || !desc.contains("door_frames") ||
          !desc["door_frames"].is_object() ||
          !desc["door_frames"].contains("json") ||
          !desc["door_frames"]["json"].is_string())
        continue;
      const auto ref = desc["door_frames"]["json"].get<std::string>();
      std::error_code ec;
      if (!ref.empty() && fs::equivalent(code / ref, p.frame->json_path, ec))
        consumers.insert(spec.name);
    }
    std::set<int> rooms;
    for (const auto& group : manifest->entries())
      if (consumers.contains(group.profile_name))
        rooms.insert(group.rooms.begin(), group.rooms.end());
    p.assigned_rooms = rooms;
    for (int id : rooms)
      p.affected_rooms += absl::StrFormat(" $%03X", id);
    if (p.wall && rooms.size() > 1 && !physical_kit.empty()) {
      auto k =
          nlohmann::json::parse(std::ifstream(code / "Dungeons/Data/kits" /
                                              (physical_kit + ".kit.json")),
                                nullptr, false);
      p.can_copy = k.contains("sync_style") && !k["sync_style"].is_null() &&
                   k["private_row"].is_null() && k["palette"].is_null() &&
                   k["char_map"].empty() && k["share_row_kit"].is_null();
    }
  }
  if (!p.wall && !p.frame) {
    if (!native.ok()) {
      p.binding_error = std::string(native.status().message());
      return;
    }
    p.tiles = std::move(*native);
    for (const auto& c : p.tiles.cells)
      p.original.push_back(c.word);
    if (p.native_source) {
      const fs::path editor_path(p.native_source->source_path);
      const auto build_path = code / "Dungeons" / editor_path.filename();
      std::error_code ec;
      if (!fs::equivalent(build_path, editor_path, ec)) {
        auto build_source = LoadDungeonTilePatterns(build_path.string());
        if (!build_source.ok() ||
            build_source->source_text != p.native_source->source_text) {
          p.binding_error = "The build and editor pattern sources differ.";
          return;
        }
        p.native_build_source = build_path;
      }
    } else
      p.binding_error = "The project has no native tile-pattern source.";
    if (p.tiles.read_only_non_bank00)
      p.binding_error =
          "This draw routine uses tile words outside the editable object "
          "table.";
  }
  if (preview)
    RefreshPlacedPreview(*room);
}

nlohmann::json DungeonWallKitStudioPanel::DoorColorSource() {
  if (!placed_ || !placed_->door || !placed_->binding_error.empty() ||
      placed_->baseline().empty() ||
      placed_->grid().cells.size() != placed_->baseline().size())
    return nullptr;
  auto& p = *placed_;
  std::set<int> rows;
  for (auto word : p.baseline())
    if (!zelda3::IsDoorFrameTerrainWord(word))
      rows.insert((word >> 10) & 7);
  if (rows.empty())
    return nullptr;
  nlohmann::json identity = {p.project_file, p.project_code_folder,
                             p.profile_name, p.kit_name,
                             p.grid().label, p.baseline()};
  for (const auto& cell : p.grid().cells)
    identity.push_back(cell.pc_address);
  return {{"room", p.room_id},
          {"door", p.index},
          {"name", p.title},
          {"x", p.x},
          {"y", p.y},
          {"rows", rows},
          {"source_id", core::ComputeSourceArtifactSha256(identity.dump())}};
}

nlohmann::json DungeonWallKitStudioPanel::DoorColorOptions(int room_id) {
  auto result = nlohmann::json::array();
  auto* room = rooms_ ? rooms_->GetIfMaterialized(room_id) : nullptr;
  if (!room || !project_ || !project_->project_opened() || !rom_)
    return result;
  // Bind in a separate inspector without changing the selection, undo stack,
  // canvas or draft in the active studio.
  auto probe = std::make_unique<DungeonWallKitStudioPanel>();
  probe->SetRom(rom_);
  probe->SetProject(project_);
  probe->SetRooms(rooms_);
  for (size_t i = 0; i < room->GetDoors().size(); ++i) {
    probe->BindPlacedPattern(room_id, true, i, false);
    auto source = probe->DoorColorSource();
    if (!source.is_null())
      result.push_back(std::move(source));
  }
  return result;
}

absl::Status DungeonWallKitStudioPanel::StageDoorColor(
    const nlohmann::json& packet) {
  auto source = DoorColorSource();
  if (source.is_null() || HasFrameChanges() || placed_->review ||
      current_room_id_ != placed_->room_id || !packet.is_object() ||
      !packet.contains("source") || packet.at("source") != source)
    return absl::FailedPreconditionError(
        "Door or source changed. Report the current door again.");
  const auto canonical = MakeDoorColorPacket(
      {{"target", current_room_id_},
       {"door", placed_->index},
       {"from",
        packet.contains("from") ? packet.at("from") : nlohmann::json(nullptr)},
       {"to",
        packet.contains("to") ? packet.at("to") : nlohmann::json(nullptr)}},
      nlohmann::json::array({source}), current_room_id_);
  if (canonical != packet)
    return absl::InvalidArgumentError("Invalid door color proposal");
  const int from = packet.at("from"), to = packet.at("to");
  if (RecolorDoorWords(placed_->baseline(), from, to).empty())
    return absl::InvalidArgumentError("No safe palette change for this door");
  placed_->review = PlacedPattern::ColorReview{from, to, true, source};
  RefreshPlacedPreview((*rooms_)[current_room_id_]);
  return absl::OkStatus();
}

void DungeonWallKitStudioPanel::CancelDoorColor() {
  if (!placed_ || !placed_->review)
    return;
  placed_->review.reset();
  EndPlacedPreview();
}

absl::Status DungeonWallKitStudioPanel::AcceptDoorColor() {
  if (!placed_ || !placed_->review || HasFrameChanges() ||
      current_room_id_ != placed_->room_id)
    return absl::FailedPreconditionError("Door selection changed");
  auto doc = placed_;
  const auto review = *doc->review;
  const auto options = DoorColorOptions(current_room_id_);
  if (std::find(options.begin(), options.end(), review.source) == options.end())
    return absl::AbortedError(
        "The door changed since the report. Reject and report it again.");
  auto before = doc->baseline();
  auto after = RecolorDoorWords(before, review.from, review.to);
  if (after.empty())
    return absl::InvalidArgumentError("Choose a different color row");
  // A row replacement is one undo step even when several tiles alias it.
  auto write = [this, doc, before, after](uint16_t use_after) -> absl::Status {
    if (!project_ || project_->filepath != doc->project_file ||
        project_->GetAbsolutePath(project_->code_folder) !=
            doc->project_code_folder ||
        (placed_ != doc && (HasFrameChanges() || (placed_ && placed_->review))))
      return absl::FailedPreconditionError("Finish the current pattern first");
    if (placed_ != doc)
      EndPlacedPreview();
    placed_ = doc;
    const auto& values = use_after ? after : before;
    for (size_t i = 0; i < values.size(); ++i)
      doc->grid().cells[i].word = values[i];
    if (current_room_id_ == doc->room_id && rooms_)
      if (auto* room = rooms_->GetIfMaterialized(doc->room_id))
        RefreshPlacedPreview(*room);
    return absl::OkStatus();
  };
  doc->review.reset();
  RETURN_IF_ERROR(write(1));
  const auto changes = FrameChanges();
  if (!changes.ok() || changes->empty()) {
    (void)write(0);
    doc->review = review;
    return changes.ok()
               ? absl::FailedPreconditionError("No writable pattern changes")
               : changes.status();
  }
  if (undo_manager_)
    undo_manager_->Push(
        std::make_unique<PatternWordAction>(std::move(write), 0, 1));
  return absl::OkStatus();
}

void DungeonWallKitStudioPanel::DrawDoorReview(zelda3::Room& room) {
  auto& review = *placed_->review;
  ImGui::TextWrapped(
      "Shared door pattern. Saving changes every room using this pattern.");
  ImGui::Text("Color row %d", review.from);
  ImGui::SameLine();
  ImGui::SetNextItemWidth(ImGui::GetFontSize() * 6);
  bool changed = ImGui::SliderInt("##DoorRow", &review.to, 0, 7, "to %d",
                                  ImGuiSliderFlags_AlwaysClamp);
  if (changed)
    review.after = true;
  if (ImGui::RadioButton("Before", !review.after)) {
    review.after = false;
    changed = true;
  }
  ImGui::SameLine();
  if (ImGui::RadioButton("After", review.after)) {
    review.after = true;
    changed = true;
  }
  if (changed)
    RefreshPlacedPreview(room);
  const auto& colors = room.rendered_palette();
  if (colors.size() >= 128) {
    const auto pos = ImGui::GetCursorScreenPos();
    const float width =
        std::min(15 * ImGui::GetFontSize(), ImGui::GetContentRegionAvail().x);
    const int row = review.after ? review.to : review.from;
    for (int i = 0; i < 15; ++i) {
      auto c = colors[row * 16 + i + 1];
      ImGui::GetWindowDrawList()->AddRectFilled(
          ImVec2(pos.x + width * i / 15, pos.y),
          ImVec2(pos.x + width * (i + 1) / 15, pos.y + ImGui::GetFontSize()),
          IM_COL32(c.r, c.g, c.b, 255));  // yaze-lint: allow-color
    }
    ImGui::Dummy(ImVec2(width, ImGui::GetFontSize()));
  }
  DrawPlacedRoomPreview(room);
  ImGui::BeginDisabled(
      !review.after ||
      RecolorDoorWords(placed_->baseline(), review.from, review.to).empty());
  const bool accept = ImGui::Button("Accept");
  ImGui::EndDisabled();
  ImGui::SameLine();
  if (ImGui::Button("Reject")) {
    CancelDoorColor();
    pattern_status_ = "Door proposal rejected.";
  } else if (accept) {
    const auto status = AcceptDoorColor();
    pattern_status_ = status.ok()
                          ? "Accepted. Save pattern to publish the change."
                          : std::string(status.message());
    pattern_status_is_error_ = !status.ok();
  }
}

void DungeonWallKitStudioPanel::RefreshPlacedPreview(zelda3::Room& room) {
  if (!placed_ || placed_->room_id != room.id() || !rom_)
    return;
  if (!placed_preview_active_) {
    prior_item_indicators_ = room.draw_item_indicators();
    previous_catalog_ = room.expanded_catalog();
    prior_tile_overrides_ = room.tile_pattern_word_overrides();
    previous_mode_ = room.wall_kit_preview_mode();
    previous_profile_id_ = room.forced_wall_kit_profile_id();
    previous_custom_profile_ = room.custom_wall_profile_override();
    placed_preview_active_ = true;
  }
  room.SetDrawItemIndicators(placed_item_indicators_);
  ApplyPlacedWords(room, true, prior_tile_overrides_);
  affected_preview_.reset();
  room.PrepareForRender();
  if (on_preview_changed_)
    on_preview_changed_(room.id());
}

void DungeonWallKitStudioPanel::ApplyPlacedWords(
    zelda3::Room& room, bool show_changes,
    const std::map<uint32_t, uint16_t>& native_overrides) {
  // Load fresh source after Save, and start every audition from the assigned
  // kit so adjacent walls, floor, resident sheets and colors stay together.
  absl::StatusOr<std::optional<zelda3::CompiledWallProfile>> resolved =
      std::optional<zelda3::CompiledWallProfile>{};
  if (project_wall_kit_resolver_)
    resolved = project_wall_kit_resolver_->ResolveForRoom(room.id(), *rom_);
  if (!resolved.ok())
    return;
  auto profile = resolved->value_or(zelda3::CompiledWallProfile{});
  auto& p = *placed_;
  // Keep the proposed colors out of the document and every Save path.
  std::vector<uint16_t> preview;
  if (show_changes && p.review && p.review->after && !HasFrameChanges())
    preview = RecolorDoorWords(p.baseline(), p.review->from, p.review->to);
  const auto word_at = [&](size_t i) {
    return preview.empty() ? p.grid().cells[i].word : preview[i];
  };
  if (show_changes && p.frame && profile.door_frames) {
    std::vector<uint16_t> words;
    for (size_t i = 0; i < p.frame->grid.cells.size(); ++i)
      words.push_back(word_at(i));
    auto& frames = *profile.door_frames;
    if (p.native_offset) {
      // All native lookup aliases of this stamp share one assembly label.
      for (uint16_t offset : p.frame->native_offsets)
        frames.door_patterns[offset] = words;
    } else if (p.role == "grand_exit_s")
      frames.grand_exit_s = words;
    else if (p.role == "stair_up_n")
      frames.stair_up_n = words;
    else if (p.role == "stair_down_n")
      frames.stair_down_n = words;
  }

  auto overrides = native_overrides;
  if (p.native_source)
    overrides.insert(p.native_source->words.begin(),
                     p.native_source->words.end());
  if (show_changes && p.wall) {
    auto& words = profile.class_words[p.object_id];
    words.clear();
    for (const auto& cell : p.tiles.cells)
      words.push_back(cell.word);
  } else if (show_changes && !p.frame && !p.wall) {
    if (p.expanded) {
      if (p.expanded->uses_project_catalog()) {
        auto catalog = p.expanded->PreviewCatalog();
        if (!catalog.ok())
          return;
        if (room.id() == p.room_id)
          expanded_preview_ = *catalog;
        room.SetExpandedEntityCatalog(*catalog);
        room.MarkObjectsDirty();
      }
      auto words = p.expanded->PreviewWordOverrides();
      if (!words.ok())
        return;
      for (auto [pc, word] : *words)
        overrides[pc] = word;
    } else
      for (size_t i = 0; i < p.tiles.cells.size(); ++i)
        overrides[p.tiles.cells[i].pc_address] = word_at(i);
  }
  room.SetTilePatternWordOverrides(std::move(overrides));
  if (*resolved)
    room.SetCustomWallProfilePreview(std::move(profile));
}

bool DungeonWallKitStudioPanel::HasFrameChanges() const {
  if (!placed_ || placed_->grid().cells.size() != placed_->baseline().size())
    return false;
  for (size_t i = 0; i < placed_->baseline().size(); ++i)
    if (placed_->baseline()[i] != placed_->grid().cells[i].word)
      return true;
  return false;
}

nlohmann::json DungeonWallKitStudioPanel::DescribePlacedPattern() const {
  if (!placed_)
    return nullptr;
  const auto& p = *placed_;
  const auto& grid = placed_->grid();
  std::vector<uint16_t> words;
  for (const auto& cell : grid.cells)
    words.push_back(cell.word);
  return {{"room", p.room_id},
          {"door", p.door},
          {"index", p.index},
          {"x", p.x},
          {"y", p.y},
          {"title", p.title},
          {"source", grid.label},
          {"binding_error", p.binding_error},
          {"profile", p.profile_name},
          {"kit", p.kit_name},
          {"graphics", rooms_ && rooms_->GetIfLoaded(p.room_id)
                           ? PlacedGraphics(*rooms_->GetIfLoaded(p.room_id))
                           : nlohmann::json(nullptr)},
          {"width", grid.cols},
          {"height", grid.rows},
          {"words", words},
          {"local_available", p.can_copy},
          {"affected_rooms", p.affected_rooms},
          {"dirty", HasFrameChanges()}};
}

absl::Status DungeonWallKitStudioPanel::ChangePlacedCell(
    int room, bool door, size_t placement, size_t cell, uint16_t expected,
    uint16_t word, bool local) {
  if (!placed_ || placed_->room_id != room || placed_->door != door ||
      placed_->index != placement || current_room_id_ != room)
    return absl::FailedPreconditionError("Placement selection changed");
  auto& p = *placed_;
  if (!p.binding_error.empty())
    return absl::FailedPreconditionError(p.binding_error);
  if (cell >= p.grid().cells.size())
    return absl::OutOfRangeError("Cell outside the pattern");
  if (local && !p.can_copy)
    return absl::FailedPreconditionError(
        "This source has no room-copy adapter");
  if (p.grid().cells[cell].word != expected)
    return absl::AbortedError("Pattern cell changed");
  RETURN_IF_ERROR(SetFrameWord(cell, word));
  p.room_copy = local;
  affected_preview_.reset();
  return absl::OkStatus();
}

absl::Status DungeonWallKitStudioPanel::SetFrameWord(size_t index,
                                                     uint16_t word) {
  if (placed_ && placed_->review)
    return absl::FailedPreconditionError("Finish the door review first");
  if (!placed_ || !placed_->binding_error.empty())
    return absl::FailedPreconditionError("No writable placement selected");
  auto& grid = placed_->grid();
  if (index >= grid.cells.size())
    return absl::OutOfRangeError("Cell outside the pattern");
  if (placed_->frame &&
      (zelda3::IsDoorFrameTerrainWord(placed_->baseline()[index]) ||
       zelda3::IsDoorFrameTerrainWord(word)))
    return absl::InvalidArgumentError("Reserved room terrain cell");
  const uint16_t old = grid.cells[index].word;
  if (old == word)
    return absl::OkStatus();
  if (placed_->expanded) {
    grid.cells[index].word = word;
    auto check = placed_->expanded->Changes();
    grid.cells[index].word = old;
    RETURN_IF_ERROR(check.status());
  }
  auto write = [this, doc = placed_, index](uint16_t value) -> absl::Status {
    if (!project_ || project_->filepath != doc->project_file ||
        project_->GetAbsolutePath(project_->code_folder) !=
            doc->project_code_folder)
      return absl::FailedPreconditionError(
          "Project changed since this pattern edit");
    if (placed_ != doc && HasFrameChanges())
      return absl::FailedPreconditionError("Save the active frame draft first");
    if (placed_ != doc)
      EndPlacedPreview();
    placed_ = doc;
    const auto pc = doc->grid().cells[index].pc_address;
    for (auto& cell : doc->grid().cells)
      if ((&cell == &doc->grid().cells[index]) || (pc && cell.pc_address == pc))
        cell.word = value;
    if (rooms_ && current_room_id_ == doc->room_id)
      if (auto* room = rooms_->GetIfMaterialized(doc->room_id))
        RefreshPlacedPreview(*room);
    return absl::OkStatus();
  };
  RETURN_IF_ERROR(write(word));
  if (undo_manager_)
    undo_manager_->Push(
        std::make_unique<PatternWordAction>(std::move(write), old, word));
  return absl::OkStatus();
}

absl::Status DungeonWallKitStudioPanel::SavePlacedFrame() {
  if (!HasFrameChanges())
    return absl::OkStatus();
  ASSIGN_OR_RETURN(auto changes, FrameChanges());
  RETURN_IF_ERROR(zelda3::PublishFrameChanges(changes));
  AcceptFrameChanges(changes);
  return absl::OkStatus();
}

absl::Status DungeonWallKitStudioPanel::PublishConfirmedFrameSave(
    const std::vector<core::SourceArtifactUpdate>& changes) {
  // Same order as the coordinated Save: the native receipt owner check and
  // transfer retirement run before any build-owned source bytes change.
  if (before_source_publish_)
    RETURN_IF_ERROR(before_source_publish_());
  RETURN_IF_ERROR(zelda3::PublishFrameChanges(changes));
  AcceptFrameChanges(changes);
  return absl::OkStatus();
}

std::string DungeonWallKitStudioPanel::DescribeFrameSave(
    const std::vector<core::SourceArtifactUpdate>& changes) const {
  std::string message;
  if (placed_ && placed_->assigned_rooms.size() > 1) {
    message = absl::StrFormat(
        "This pattern is shared. Saving changes %d rooms:%s\n\n",
        static_cast<int>(placed_->assigned_rooms.size()),
        placed_->affected_rooms);
  } else if (placed_) {
    message =
        absl::StrFormat("Saving changes room $%03X.\n\n", placed_->room_id);
  }
  const std::filesystem::path code =
      placed_ ? std::filesystem::path(placed_->project_code_folder)
              : std::filesystem::path();
  absl::StrAppend(&message, "Files written in the code checkout:");
  for (const auto& change : changes) {
    std::error_code ec;
    std::filesystem::path shown = change.target;
    if (!code.empty()) {
      const auto relative = std::filesystem::relative(change.target, code, ec);
      if (!ec && !relative.empty() && *relative.begin() != "..")
        shown = relative;
    }
    absl::StrAppend(&message, "\n  ", shown.generic_string(),
                    change.before.has_value() ? "" : " (new)");
  }
  absl::StrAppend(&message,
                  "\n\nUndo will not revert these files. Rebuild the ROM to "
                  "see the change in game.");
  return message;
}

void DungeonWallKitStudioPanel::AcceptFrameChanges(
    const std::vector<core::SourceArtifactUpdate>& changes) {
  if (!placed_ || changes.empty())
    return;
  auto& p = *placed_;
  if (p.expanded) {
    for (const auto& change : changes)
      if (change.target == p.expanded->asset_path)
        p.expanded->asset_before = change.after;
    for (size_t i = 0; i < p.expanded->original.size(); ++i)
      p.expanded->original[i] = p.expanded->grid.cells[i].word;
  } else if (p.frame) {
    auto& frame = *p.frame;
    for (const auto& change : changes) {
      if (change.target == frame.json_path)
        frame.json_before = change.after;
      if (change.target == frame.asm_path)
        frame.asm_before = change.after;
    }
    for (size_t i = 0; i < frame.original.size(); ++i)
      frame.original[i] = frame.grid.cells[i].word;
  } else {
    for (size_t i = 0; i < p.original.size(); ++i)
      p.original[i] = p.tiles.cells[i].word;
    if (p.wall && p.room_copy) {
      p.profile_name += absl::StrFormat("_room_%03x", p.room_id);
      p.affected_rooms = absl::StrFormat(" $%03X", p.room_id);
      p.assigned_rooms = {p.room_id};
      p.room_copy = p.can_copy = false;
      p.tiles.label = p.profile_name + ".words.json";
    }
    if (!p.wall && p.native_source) {
      auto fresh =
          zelda3::LoadDungeonTilePatterns(p.native_source->source_path);
      if (fresh.ok())
        p.native_source = std::move(*fresh);
      zelda3::CustomObjectManager::Get().SetTilePatternsSource(
          p.native_source->source_path);
    }
  }
  auto resolver =
      zelda3::ProjectWallKitResolver::LoadFromCodeFolder(bound_code_folder_);
  if (resolver.ok())
    project_wall_kit_resolver_ = std::move(*resolver);
  EndPlacedPreview();
  if (on_source_published_)
    on_source_published_();
  if (rooms_ && current_room_id_ == p.room_id)
    if (auto* room = rooms_->GetIfLoaded(p.room_id))
      RefreshPlacedPreview(*room);
}

bool DungeonWallKitStudioPanel::RoomReferencesPlacedPattern(
    const zelda3::Room& room) {
  auto& p = *placed_;
  // Cache by native table lookup or expanded (id, parameter). Hundreds of
  // rooms share the same object types and doorway faces.
  auto cached = [&](int key, auto lookup) {
    auto [it, inserted] = p.reference_cache.try_emplace(key, false);
    if (inserted)
      it->second = lookup();
    return it->second;
  };
  auto intersects = [&](const auto& result) {
    return result.ok() &&
           std::any_of(result->cells.begin(), result->cells.end(),
                       [&](const auto& cell) {
                         return p.source_addresses.contains(cell.pc_address);
                       });
  };
  if (p.expanded) {
    const auto* catalog = room.expanded_catalog();
    if (!catalog)
      return false;
    for (const auto& obj : room.GetTileObjects())
      if (obj.is_expanded_ && cached((obj.expanded_id_ << 8) | obj.size_, [&] {
            return p.expanded->UsesAsset(*catalog, obj.expanded_id_, obj.size_);
          }))
        return true;
    return false;
  }
  for (auto floor : {room.floor1(), room.floor2()})
    if (cached(0x10000 | floor, [&] {
          return intersects(zelda3::ResolveRoomFloorTilePattern(rom_, floor));
        }))
      return true;
  for (const auto& obj : room.GetTileObjects()) {
    if (!obj.is_expanded_ && obj.id_ != 0xc4 && obj.id_ != 0xdb &&
        cached(obj.id_, [&] {
          return intersects(
              zelda3::ResolveObjectTilePattern(rom_, obj.id_, nullptr));
        }))
      return true;
  }
  for (const auto& door : room.GetDoors()) {
    int key = 0x20000 | (static_cast<int>(door.direction) << 8) |
              static_cast<int>(door.type);
    if (cached(key, [&] {
          for (bool open : {false, true})
            for (bool shutter : {false, true}) {
              std::optional<uint16_t> offset;
              if (intersects(zelda3::ResolvePlacedDoorTilePattern(
                      rom_, door.direction, door.type, nullptr, open, shutter,
                      &offset)))
                return true;
            }
          return false;
        }))
      return true;
  }
  return false;
}

void DungeonWallKitStudioPanel::DrawAffectedRoom(zelda3::Room& room) {
  auto& p = *placed_;
  if (!ImGui::TreeNode("Preview another room"))
    return;
  if (!p.wall && !p.frame) {
    if (ImGui::SmallButton("Find rooms referencing this source")) {
      p.reference_rooms.clear();
      p.reference_cache.clear();
      p.source_addresses.clear();
      for (const auto& cell : p.grid().cells)
        p.source_addresses.insert(cell.pc_address);
      p.next_reference_room = 0;
    }
    if (p.next_reference_room >= 0) {
      const int end =
          std::min(static_cast<int>(rooms_->size()), p.next_reference_room + 4);
      while (p.next_reference_room < end) {
        const int id = p.next_reference_room++;
        const auto* loaded = rooms_->GetIfLoaded(id);
        bool found = loaded
                         ? RoomReferencesPlacedPattern(*loaded)
                         : RoomReferencesPlacedPattern(zelda3::LoadRoomFromRom(
                               rom_, id, previous_catalog_));
        if (found)
          p.reference_rooms.insert(id);
      }
      ImGui::Text("%zu rooms reference the pattern (%d/%zu checked)",
                  p.reference_rooms.size(), p.next_reference_room,
                  rooms_->size());
    }
    if (!p.expanded)
      ImGui::TextWrapped(
          "Native references include open and closed doors. A kit can replace "
          "the native draw.");
  }
  const auto& choices =
      p.assigned_rooms.empty() ? p.reference_rooms : p.assigned_rooms;
  if (!choices.empty()) {
    for (int id : choices) {
      if (id == room.id())
        continue;
      if (ImGui::SmallButton(absl::StrFormat("$%03X", id).c_str())) {
        affected_room_id_ = id;
        affected_preview_.reset();
      }
      ImGui::SameLine();
      if (ImGui::GetContentRegionAvail().x < 55)
        ImGui::NewLine();
    }
    ImGui::NewLine();
  }
  if (ImGui::InputInt("Preview room (hex)", &affected_room_id_, 1, 16,
                      ImGuiInputTextFlags_CharsHexadecimal))
    affected_preview_.reset();
  if (affected_room_id_ >= 0 && affected_room_id_ < rooms_->size()) {
    if (!affected_preview_) {
      auto preview = std::make_unique<zelda3::Room>(
          zelda3::LoadRoomFromRom(rom_, affected_room_id_, previous_catalog_));
      preview->SetGameData(room.game_data());
      preview->SetExpandedEntityCatalog(previous_catalog_);
      if (preview_entrance_)
        preview->SetRenderEntranceBlockset(
            preview_entrance_(affected_room_id_));
      const bool uses_source =
          p.assigned_rooms.empty() || p.assigned_rooms.contains(preview->id());
      const bool in_scope = !p.room_copy || preview->id() == p.room_id;
      ApplyPlacedWords(*preview, uses_source && in_scope, {});
      affected_composite_.Retire();
      affected_preview_ = std::move(preview);
    }
    auto& image =
        PrepareCanonicalRoomComposite(*affected_preview_, affected_composite_);
    gfx::EnsureCompositeBitmapTextureQueued(image);
    if (image.texture()) {
      ImGui::Text("Room $%03X", affected_room_id_);
      float size = std::min(384.f, ImGui::GetContentRegionAvail().x);
      ImGui::Image((ImTextureID)(intptr_t)image.texture(), ImVec2(size, size));
    }
  }
  ImGui::TreePop();
}

nlohmann::json DungeonWallKitStudioPanel::PlacedGraphics(
    const zelda3::Room& room) const {
  nlohmann::json slots = nlohmann::json::array();
  const auto blocks = room.blocks();
  for (int slot = 0; slot < 8; ++slot) {
    nlohmann::json bindings = nlohmann::json::array();
    for (const auto& route : placed_->graphics_routes) {
      if (route.slot != slot &&
          !(route.slot < 0 && route.expected_sheet == blocks[slot]))
        continue;
      bindings.push_back({{"source", route.source_sheet},
                          {"expected", route.expected_sheet},
                          {"target", route.target_sheet},
                          {"world", route.world},
                          {"asset", route.asset},
                          {"global_bg_sheet", route.global_bg_sheet},
                          {"bound", route.expected_sheet == blocks[slot]}});
    }
    slots.push_back({{"slot", slot},
                     {"installed", blocks[slot]},
                     {"bindings", std::move(bindings)}});
  }
  int entrance = current_graphics_entrance_ ? current_graphics_entrance_() : -1;
  int regular = entrance >= zelda3::kNumDungeonSpawnPoints
                    ? entrance - zelda3::kNumDungeonSpawnPoints
                    : -1;
  std::string origin = entrance < 0  ? "automatic"
                       : regular < 0 ? "spawn"
                                     : "explicit";
  if (entrance < 0 && room.game_data() && room.id() >= 0 &&
      static_cast<size_t>(room.id()) <
          room.game_data()->room_default_entrances.size()) {
    const auto& record = room.game_data()->room_default_entrances[room.id()];
    regular = record.entrance_id;
    origin = zelda3::RoomEntranceSourceName(record.source);
  }
  const auto match = placed_->entrance_maps.find(regular);
  std::set<int> maps;
  if (match != placed_->entrance_maps.end())
    maps = match->second;
  return {{"regular_entrance", regular},
          {"selection", origin},
          {"placement_maps", maps},
          {"table_checked", placed_->entrance_maps_loaded},
          {"native_observation", placed_->native_review},
          {"controller_proof", placed_->native_review.is_object()
                                   ? "see_native_observation_identity_and_view"
                                   : "unverified"},
          {"main_blockset", room.resolved_main_blockset()},
          {"header_blockset", room.blockset()},
          {"palette", room.ResolveDungeonPaletteId()},
          {"entrance_index", entrance},
          {"world_view", room.abyss_style_preview() ? "abyss" : "primary"},
          {"owner", placed_->graphics_owner},
          {"slots", std::move(slots)}};
}

absl::Status DungeonWallKitStudioPanel::LoadPlacedNativeReview(
    const std::string& path) {
  if (!placed_ || !rom_)
    return absl::FailedPreconditionError("Select a room placement first");
  try {
    std::ifstream input(path);
    auto review = nlohmann::json::parse(input);
    const auto& native = review.at("native");
    auto obs = native.at("observation");
    const int room = obs.at("room").get<int>(),
              main = obs.at("main_blockset").get<int>();
    const auto hash = obs.at("rom_sha256").get<std::string>();
    if (room != placed_->room_id || hash.size() != 64 ||
        review.at("after").at("rom_sha256") != hash ||
        obs.at("case").get<std::string>().empty() || main < 0 || main > 255 ||
        !obs.at("scroll").is_array() || obs.at("scroll").size() != 2 ||
        !obs.at("scroll").at(0).is_number_integer() ||
        !obs.at("scroll").at(1).is_number_integer())
      return absl::FailedPreconditionError(
          "Expected a settled native observation of the selected room");
    auto png = std::filesystem::path(native.at("png").get<std::string>());
    if (png.is_relative())
      png = std::filesystem::path(path).parent_path() / png;
    ASSIGN_OR_RETURN(auto pixels, core::ComputeSourceArtifactFileSha256(png));
    if (native.at("png_sha256") != pixels)
      return absl::FailedPreconditionError(
          "Native frame differs from the review manifest");
    auto entrance = review.at("after").value("entrance_id", std::string{});
    if (entrance.empty() && review.contains("graphics_entrance") &&
        review["graphics_entrance"].is_object())
      entrance = review["graphics_entrance"].value("id", std::string{});
    int id = -1;
    if (!entrance.empty() && !absl::SimpleHexAtoi(entrance, &id))
      return absl::InvalidArgumentError("Invalid review entrance");
    obs["render_entrance"] = id;
    obs["identity"] = "Reference cartridge only";
    if (ComputeRomFileBytesSha256(*rom_) == hash)
      obs["identity"] = "Matches current ROM";
    else if (project_ && !project_->build_target.empty()) {
      auto built = core::ComputeSourceArtifactFileSha256(
          project_->GetAbsolutePath(project_->build_target));
      if (built.ok() && *built == hash)
        obs["identity"] = "Matches saved Build output";
    }
    placed_->native_review = std::move(obs);
    return absl::OkStatus();
  } catch (const std::exception& ex) {
    return absl::InvalidArgumentError(ex.what());
  }
}

void DungeonWallKitStudioPanel::DrawPlacedGraphics(zelda3::Room& room) {
  const auto data = PlacedGraphics(room);
  const int id = data.at("entrance_index");
  std::string entrance = "Automatic";
  if (id >= zelda3::kNumDungeonSpawnPoints)
    entrance =
        absl::StrFormat("Entrance $%02X", id - zelda3::kNumDungeonSpawnPoints);
  else if (id >= 0)
    entrance = absl::StrFormat("Spawn $%02X", id);
  ImGui::TextWrapped("%s · main $%02X · room set $%02X · palette $%02X",
                     entrance.c_str(), room.resolved_main_blockset(),
                     room.blockset(), room.ResolveDungeonPaletteId());
  int regular = data.at("regular_entrance");
  if (regular >= 0) {
    if (data.at("placement_maps").empty()) {
      ImGui::TextWrapped(
          "Entrance record $%02X · %s", regular,
          placed_->entrance_maps_loaded
              ? "no overworld placement found; hypothetical or scripted route"
              : "placement table unavailable");
    } else {
      std::string where;
      for (const auto& map : data.at("placement_maps"))
        where += absl::StrFormat(" $%02X", map.get<int>());
      ImGui::TextWrapped("Entrance record $%02X · placed on map%s", regular,
                         where.c_str());
    }
  }
  if (!placed_->graphics_error.empty())
    ImGui::TextWrapped("%s", placed_->graphics_error.c_str());
  for (const auto& row : data.at("slots"))
    for (const auto& route : row.at("bindings")) {
      if (!route.at("bound").get<bool>())
        ImGui::TextWrapped("Unbound slot %d: loaded $%02X, kit expects $%02X",
                           row.at("slot").get<int>(),
                           row.at("installed").get<int>(),
                           route.at("expected").get<int>());
    }
  if (!ImGui::TreeNode("Entrance and graphics sheets"))
    return;
  ImGui::TextDisabled(
      "Controller traversal and scripted routes require a route receipt.");
  if (ImGui::SmallButton("Open native review manifest")) {
    util::FileDialogOptions options;
    options.filters.push_back({"Room review manifest", "json"});
    auto path = util::FileDialogWrapper::ShowOpenFileDialog(options);
    if (!path.empty()) {
      auto status = LoadPlacedNativeReview(path);
      if (!status.ok()) {
        placed_->native_review = nullptr;
        pattern_status_ = std::string(status.message());
        pattern_status_is_error_ = true;
      }
    }
  }
  if (placed_->native_review.is_object()) {
    const auto& obs = placed_->native_review;
    const bool same_view =
        room.resolved_main_blockset() == obs.at("main_blockset").get<int>() &&
        regular == obs.at("render_entrance").get<int>();
    ImGui::TextWrapped(
        "Mesen2 case %s · room $%03X · set $%02X · scroll (%d,%d)",
        obs.at("case").get_ref<const std::string&>().c_str(), room.id(),
        obs.at("main_blockset").get<int>(), obs.at("scroll").at(0).get<int>(),
        obs.at("scroll").at(1).get<int>());
    ImGui::TextWrapped(
        "%s · %s", obs.at("identity").get_ref<const std::string&>().c_str(),
        same_view ? "reviewed graphics view" : "different entrance view");
  }
  if (set_graphics_entrance_ && room.game_data() &&
      static_cast<size_t>(room.id()) <
          room.game_data()->room_default_entrances.size()) {
    const auto& defaults = room.game_data()->room_default_entrances[room.id()];
    for (const auto& alt : defaults.candidates) {
      const auto label = absl::StrFormat(
          "$%02X · set $%02X · %s", alt.entrance_id, alt.main_blockset,
          placed_->entrance_maps.contains(alt.entrance_id) ? "OW placement"
                                                           : "entrance record");
      if (ImGui::SmallButton(label.c_str()))
        set_graphics_entrance_(alt.entrance_id);
    }
  }
  if (set_graphics_entrance_) {
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 6.0f);
    ImGui::InputInt("Regular entrance (hex)", &requested_graphics_entrance_, 0,
                    0, ImGuiInputTextFlags_CharsHexadecimal);
    if (ImGui::Button("Use entrance") && requested_graphics_entrance_ >= 0 &&
        requested_graphics_entrance_ < zelda3::kMaxRegularDungeonEntrances)
      set_graphics_entrance_(requested_graphics_entrance_);
    ImGui::SameLine();
    if (ImGui::Button("Use room default"))
      set_graphics_entrance_(-1);
  }
  for (const auto& row : data.at("slots")) {
    ImGui::Text("Slot %d · loaded $%02X", row.at("slot").get<int>(),
                row.at("installed").get<int>());
    for (const auto& route : row.at("bindings")) {
      ImGui::TextWrapped(
          "  source $%02X · expects $%02X · %s", route.at("source").get<int>(),
          route.at("expected").get<int>(),
          route.at("asset").get_ref<const std::string&>().c_str());
      if (route.at("target").get<int>() >= 0)
        ImGui::Text("  remap $%02X · world %d", route.at("target").get<int>(),
                    route.at("world").get<int>());
    }
  }
  ImGui::TreePop();
}

void DungeonWallKitStudioPanel::DrawPlacedPattern(zelda3::Room& room) {
  auto& p = *placed_;
  ImGui::TextWrapped("%s   (%d, %d)", p.title.c_str(), p.x, p.y);
  if (p.room_id != room.id()) {
    if (ImGui::Button("Return to placement") && on_jump_to_room_)
      on_jump_to_room_(p.room_id);
    return;
  }
  if (!placed_preview_active_ && p.binding_error.empty())
    RefreshPlacedPreview(room);
  if (!pattern_status_.empty())
    ImGui::TextWrapped("%s", pattern_status_.c_str());

  if (p.review) {
    DrawDoorReview(room);
    return;
  }
  const bool wide =
      ImGui::GetContentRegionAvail().x >= 43.0f * ImGui::GetFontSize();
  if (wide && ImGui::BeginTable("##PlacedWorkspace", 2,
                                ImGuiTableFlags_Resizable |
                                    ImGuiTableFlags_BordersInnerV |
                                    ImGuiTableFlags_SizingStretchProp)) {
    ImGui::TableSetupColumn("Room preview", ImGuiTableColumnFlags_WidthStretch,
                            0.46f);
    ImGui::TableSetupColumn("Pattern", ImGuiTableColumnFlags_WidthStretch,
                            0.54f);
    ImGui::TableNextColumn();
    ImGui::SeparatorText("In the room");
    DrawPlacedRoomPreview(room);
    DrawPlacedGraphics(room);
    if (p.binding_error.empty())
      DrawAffectedRoom(room);
    ImGui::TableNextColumn();
    ImGui::SeparatorText("Tile pattern");
    DrawPlacedTiles(room);
    ImGui::EndTable();
  } else if (!wide) {
    DrawPlacedTiles(room);
    if (ImGui::CollapsingHeader("Room preview"))
      DrawPlacedRoomPreview(room);
    DrawPlacedGraphics(room);
    if (p.binding_error.empty())
      DrawAffectedRoom(room);
  }
}

void DungeonWallKitStudioPanel::DrawPlacedRoomPreview(zelda3::Room& room) {
  auto& p = *placed_;
  if (canvas_viewer_) {
    auto* bitmap = canvas_viewer_->PrepareRoomCompositeBitmap(room.id());
    if (bitmap && bitmap->texture()) {
      if (ImGui::SmallButton("-##placementZoom"))
        placed_zoom_ = std::max(1, placed_zoom_ - 1);
      ImGui::SameLine();
      ImGui::Text("%dx", placed_zoom_);
      ImGui::SameLine();
      if (ImGui::SmallButton("+##placementZoom"))
        placed_zoom_ = std::min(4, placed_zoom_ + 1);
      const float zoom = static_cast<float>(placed_zoom_);
      const float width =
          std::min(128.0f * zoom, ImGui::GetContentRegionAvail().x);
      if (width > 0.0f) {
        const float span_x = width / (zoom * 8.0f), span_y = span_x * 0.75f;
        const float x = std::clamp(std::floor(p.x + 2.0f - span_x * 0.5f), 0.0f,
                                   64.0f - span_x);
        const float y = std::clamp(std::floor(p.y + 1.0f - span_y * 0.5f), 0.0f,
                                   64.0f - span_y);
        ImGui::Image((ImTextureID)(intptr_t)bitmap->texture(),
                     ImVec2(width, width * 0.75f), ImVec2(x / 64.0f, y / 64.0f),
                     ImVec2((x + span_x) / 64.0f, (y + span_y) / 64.0f));
      }
    }
    if (bitmap && bitmap->texture() && p.object_id >= 0x100 &&
        p.object_id <= 0x10f &&
        ImGui::TreeNode("Inside and outside corners in this room")) {
      const int base = p.object_id < 0x108 ? 0x100 : 0x108;
      const auto& objects = room.GetTileObjects();
      if (ImGui::BeginTable("cornerTurns", 4,
                            ImGuiTableFlags_SizingStretchSame)) {
        for (int group = 0; group < 2; ++group) {
          for (int turn : {0, 2, 1, 3}) {
            ImGui::TableNextColumn();
            const int id = base + 4 * group + turn;
            ImGui::Text("%s %s", group ? "Inside" : "Outside",
                        turn == 0   ? "NW"
                        : turn == 1 ? "SW"
                        : turn == 2 ? "NE"
                                    : "SE");
            auto item = std::find_if(
                objects.begin(), objects.end(),
                [id](const auto& o) { return !o.is_expanded_ && o.id_ == id; });
            if (item == objects.end()) {
              ImGui::TextDisabled("Absent");
              continue;
            }
            const int x = std::clamp(int(item->x_) - 2, 0, 56),
                      y = std::clamp(int(item->y_) - 2, 0, 56);
            const float side =
                std::min(64.f * placed_zoom_, ImGui::GetContentRegionAvail().x);
            ImGui::Image((ImTextureID)(intptr_t)bitmap->texture(),
                         ImVec2(side, side), ImVec2(x / 64.f, y / 64.f),
                         ImVec2((x + 8) / 64.f, (y + 8) / 64.f));
          }
        }
        ImGui::EndTable();
      }
      ImGui::TreePop();
    }
    if (ImGui::TreeNode("Collision around placement (fresh room)")) {
      if (p.collision.empty() ||
          p.collision_revision != room.composite_source_revision()) {
        auto map = zelda3::ComputeRoomCollisionMaps(
            *rom_, zelda3::MakeRoomCollisionInput(room));
        p.collision.assign(map.attributes.begin(), map.attributes.end());
        p.collision_revision = room.composite_source_revision();
      }
      ImGui::TextDisabled("Upper / lower attribute; * marks a custom override");
      const int left = std::clamp(p.x - 2, 0, 57),
                top = std::clamp(p.y - 2, 0, 57);
      if (ImGui::BeginTable("attributes", 7, ImGuiTableFlags_SizingFixedFit)) {
        for (int y = top; y < top + 7; ++y)
          for (int x = left; x < left + 7; ++x) {
            ImGui::TableNextColumn();
            const int index = y * 64 + x;
            if (room.HasCollisionOverride(x, y))
              ImGui::Text("*%02X", room.GetCollisionTile(x, y));
            else
              ImGui::Text("%02X/%02X", p.collision[index],
                          p.collision[4096 + index]);
          }
        ImGui::EndTable();
      }
      ImGui::TreePop();
    }
    if (room.HasCollisionOverride(p.x, p.y))
      ImGui::Text("Collision at anchor: $%02X",
                  room.GetCollisionTile(p.x, p.y));
    if (placed_preview_active_ &&
        ImGui::Checkbox("Show hidden item markers", &placed_item_indicators_))
      RefreshPlacedPreview(room);
    ImGui::Checkbox("Show collision in room",
                    canvas_viewer_->mutable_show_custom_collision_overlay());
  }
}

void DungeonWallKitStudioPanel::DrawPlacedTiles(zelda3::Room& room) {
  auto& p = *placed_;
  if (!p.binding_error.empty()) {
    ImGui::TextWrapped("%s", p.binding_error.c_str());
    if (p.custom_subtype >= 0 && open_custom_asset_) {
      ImGui::TextWrapped("%s", p.tiles.label.c_str());
      if (ImGui::Button("Edit custom object tiles") &&
          p.index < room.GetTileObjects().size()) {
        const auto& object = room.GetTileObjects()[p.index];
        if (object.id_ == p.object_id &&
            (object.size_ & 0x1f) == p.custom_subtype) {
          auto status = open_custom_asset_(room.id(), object);
          pattern_status_ = std::string(status.message());
          pattern_status_is_error_ = !status.ok();
        }
      }
    }
    return;
  }
  if (p.can_copy) {
    if (ImGui::RadioButton("Shared profile", !p.room_copy)) {
      p.room_copy = false;
      affected_preview_.reset();
    }
    ImGui::SameLine();
    if (ImGui::RadioButton("Copy for this room", p.room_copy)) {
      p.room_copy = true;
      affected_preview_.reset();
    }
  } else if (p.wall && p.assigned_rooms.size() == 1) {
    ImGui::TextDisabled("Room $%03X wall profile", *p.assigned_rooms.begin());
  } else if (p.wall || p.frame) {
    ImGui::TextWrapped(
        "Shared %s · %s", p.wall ? "wall profile" : "frame",
        p.wall ? p.profile_name.c_str() : p.graphics_owner.c_str());
  } else if (p.expanded)
    ImGui::TextWrapped("Shared project asset: %s",
                       p.expanded->asset_path.filename().string().c_str());
  else if (!p.wall && !p.frame)
    ImGui::TextWrapped(
        "Shared native tile words · applies wherever the game uses this table");
  const auto& grid = p.grid();
  DrawPatternMatrixAndInspector(
      room, grid.cells, grid.cols, grid.rows, grid.column_major,
      [this](size_t index, uint16_t word) {
        auto status = SetFrameWord(index, word);
        pattern_status_ = std::string(status.message());
        pattern_status_is_error_ = !status.ok();
      },
      {}, p.frame.has_value());
  if (!ImGui::CollapsingHeader("Source artwork and usage"))
    return;
  ImGui::TextWrapped("%s", grid.label.c_str());
  if (!grid.note.empty())
    ImGui::TextWrapped("%s", grid.note.c_str());
  if (!p.affected_rooms.empty())
    ImGui::TextWrapped("Assigned rooms:%s", p.affected_rooms.c_str());
  if (custom_gfx_manifest_ && !grid.cells.empty()) {
    const int character = grid.cells[selected_pattern_cell_index_].word & 0x3ff;
    if (ImGui::SmallButton("Trace placed clients of this character")) {
      p.usage_revision = room.composite_source_revision();
      p.usage_character = character;
      p.usage_report = CharacterClients(*rom_, room, character);
    }
    if (p.usage_character == character &&
        p.usage_revision == room.composite_source_revision())
      ImGui::TextWrapped("%s", p.usage_report.c_str());
    for (size_t i = 0; i < gallery_items_.size(); ++i) {
      const auto& item = gallery_items_[i];
      if (!item.asset_index || item.kit_name != p.graphics_owner)
        continue;
      const auto& asset = custom_gfx_manifest_->assets[*item.asset_index];
      const auto& entry = GalleryEntry(i);
      if (entry.source) {
        for (size_t j = 0; j < entry.source->pages.size(); ++j) {
          const auto& page = entry.source->pages[j];
          if (page.slot != character / 64 || page.pixels.size() != 4096)
            continue;
          const auto blocks = room.blocks();
          const bool has_slot = std::any_of(
              p.graphics_routes.begin(), p.graphics_routes.end(),
              [&](const auto& route) { return route.slot == page.slot; });
          const bool bound = std::any_of(
              p.graphics_routes.begin(), p.graphics_routes.end(),
              [&](const auto& route) {
                return !route.global_bg_sheet &&
                       (route.slot < 0 || route.slot == page.slot) &&
                       route.expected_sheet == blocks[page.slot];
              });
          if (has_slot && !bound) {
            ImGui::TextDisabled("Kit page is unbound in this entrance view");
            continue;
          }
          ImGui::Text("Source page %s · tile $%02X",
                      asset.pages[j].label.c_str(), character % 64);
          if (ImGui::Button("Open tile source page"))
            if (auto* bus = ContentRegistry::Context::event_bus())
              bus->Publish(
                  JumpToCustomSheetRequestEvent::Create(asset.id, j, true));
          break;
        }
      }
      if (asset.editable_palette)
        DrawKitPaletteEditor(asset);
      break;
    }
  }
}
}  // namespace yaze::editor
