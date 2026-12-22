#include "app/editor/dungeon/castle_guard_view.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>

#include "absl/strings/match.h"
#include "absl/strings/str_format.h"
#include "app/editor/dungeon/castle_guard_first_sight.h"
#include "app/editor/dungeon/castle_guard_sight_proposal.h"
#include "app/editor/dungeon/dungeon_canvas_transform.h"
#include "app/editor/dungeon/dungeon_canvas_viewer.h"
#include "app/editor/dungeon/dungeon_mechanic_source.h"
#include "app/gui/automation/widget_auto_register.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/theme_manager.h"
#include "app/gui/core/ui_helpers.h"
#include "core/project.h"
#include "core/source_artifact_publisher.h"
#include "zelda3/game_data.h"
#include "zelda3/sprite/sprite_requirements.h"

namespace yaze::editor {
namespace {
using namespace castle_guard;

constexpr char kArtPath[] = "Data/graphics/enemies/hylian_guard.4bpp";

// Sprites/Enemies/hylian_guard.asm, standing patrol pose. The helmet, body
// and both halberd pieces are separate OAM entries. When looking north the
// body must win the overlap with the weapon.
zelda3::SpriteOamLayout MakeLayout(uint8_t id, Facing facing) {
  constexpr uint16_t kHelmet[] = {0x142, 0x142, 0x140, 0x144};
  constexpr uint16_t kBody[][4] = {{0x164, 0x164, 0x162, 0x168},
                                   {0x14c, 0x14c, 0x14a, 0x160},
                                   {0x16c, 0x16c, 0x16a, 0x16e}};
  constexpr uint8_t kPalette[] = {2, 4, 5};
  constexpr int8_t kDx[] = {7, -7, -8, 6};
  constexpr int8_t kDy[] = {-8, -8, -9, -9};
  const int dir = static_cast<int>(facing), tier = id - 0x41;
  const bool east = facing == Facing::kEast, north = facing == Facing::kNorth;
  zelda3::SpriteOamLayout result{
      .sprite_id = id,
      .name = "Castle guard",
      .tiles = {{kDx[dir], kDy[dir], 0x146, 1, true, east || north, false},
                {static_cast<int8_t>(kDx[dir] + 4),
                 static_cast<int8_t>(kDy[dir] + 16), 0x148, 1, false,
                 east || north, false},
                {0, -14, kHelmet[dir], 1, true, east, false},
                {0, 0, kBody[tier][dir], kPalette[tier], true, east, false}},
      .required_sheets = {0, 0xbc, 0, 0},
      .graphics_resource = kArtPath};
  if (north)
    std::rotate(result.tiles.begin(), result.tiles.begin() + 2,
                result.tiles.end());
  return result;
}

const char* FacingName(Facing f) {
  constexpr const char* kNames[] = {"East", "West", "South", "North"};
  return kNames[static_cast<int>(f)];
}

// yaze-lint: allow-color: Canvas overlay legend.
constexpr ImU32 kSight = IM_COL32(97, 231, 225, 95);
// yaze-lint: allow-color: Canvas overlay legend.
constexpr ImU32 kContact = IM_COL32(255, 92, 77, 145);
// yaze-lint: allow-color: Canvas overlay legend.
constexpr ImU32 kDoor = IM_COL32(109, 155, 255, 65);
// yaze-lint: allow-color: Canvas overlay legend.
constexpr ImU32 kPatrol = IM_COL32(255, 213, 102, 255);
// yaze-lint: allow-color: Canvas overlay legend.
constexpr ImU32 kBlocked = IM_COL32(255, 114, 81, 240);
// yaze-lint: allow-color: Canvas overlay legend.
constexpr ImU32 kInk = IM_COL32(16, 22, 33, 245);

void Warning(const char* message) {
  gui::StyleColorGuard warning(
      ImGuiCol_Text, gui::ResolveSemanticColor(gui::SemanticColor::Warning));
  ImGui::TextWrapped("%s", message);
}
// The popup owns its draft. No edits to the hero, sprite or live preview.
template <class GetCover>
void DrawSightProposal(DungeonCanvasViewer& viewer, const Guard& guard,
                       size_t index, const zelda3::Sprite& sprite,
                       GetCover get_cover, SightRule rule) {
  const auto* project = viewer.project();
  if (!project)
    return;
  ImGui::PushID(project->filepath.c_str());
  ImGui::PushID(guard.room);
  ImGui::PushID(static_cast<int>(index));
  ImGui::PushID((sprite.id() << 16) | (sprite.subtype() << 11) |
                (sprite.layer() << 10) | (sprite.x() << 5) | sprite.y());
  auto* state = ImGui::GetStateStorage();
  const auto reach = ImGui::GetID("sightReach");
  const auto near_id = ImGui::GetID("sightNear");
  const auto far_id = ImGui::GetID("sightFar");
  const auto face = ImGui::GetID("sightDirection");
  const auto saved = ImGui::GetID("sightSaved");
  const auto current = CurrentSight(guard);
  SightProfile draft{
      state->GetInt(reach, current.reach),
      state->GetInt(near_id, current.near_half),
      state->GetInt(far_id, current.far_half),
      static_cast<Facing>(state->GetInt(face, static_cast<int>(guard.facing)))};
  if (ImGui::SmallButton("Propose sight"))
    ImGui::OpenPopup("Sight proposal");
  gui::AutoRegisterLastItem("button", "Propose sight");
  if (ImGui::BeginPopup("Sight proposal")) {
    const auto cover = get_cover();
    const float size = std::min(18.f * ImGui::GetFontSize(),
                                ImGui::GetMainViewport()->WorkSize.x * .8f);
    ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + size);
    ImGui::Text("%s  ·  $%03X  ·  #%d", RoleName(guard.role), guard.room,
                static_cast<int>(index));
    ImGui::Text(
        "Drag the tip for reach and the side dots for width. The room keeps "
        "its current sight.");
    const auto before = draft;
    const auto p = ImGui::GetCursorScreenPos();
    const float scale = size / 288.f;
    auto screen = [&](int x, int y) {
      return ImVec2(p.x + (144 + x) * scale, p.y + (144 + y) * scale);
    };
    auto handle = [&](int i) {
      auto o = SightOffset(draft.facing,
                           i == 0   ? draft.reach
                           : i == 1 ? 16
                                    : draft.reach,
                           i == 0   ? 0
                           : i == 1 ? -draft.near_half
                                    : draft.far_half);
      return screen(o.x, o.y);
    };
    ImGui::InvisibleButton("##sightDiagram", {size, size});
    gui::AutoRegisterLastItem("button", "Sight diagram");
    auto* popup = ImGui::GetStateStorage();
    auto grab = ImGui::GetID("grab");
    const auto offset_x = ImGui::GetID("dragOffsetX");
    const auto offset_y = ImGui::GetID("dragOffsetY");
    auto mouse = ImGui::GetMousePos();
    if (ImGui::IsItemActivated()) {
      float best = ImGui::GetFontSize() * 0.85f;
      popup->SetInt(grab, -1);
      for (int i = 0; i < 3; ++i) {
        auto h = handle(i);
        float distance = std::hypot(h.x - mouse.x, h.y - mouse.y);
        if (distance < best) {
          best = distance;
          popup->SetInt(grab, i);
          // Preserve where the user grabbed the dot, including fractional pixels.
          popup->SetFloat(offset_x, h.x - mouse.x);
          popup->SetFloat(offset_y, h.y - mouse.y);
        }
      }
    }
    if (ImGui::IsItemActive() && ImGui::IsMouseDragging(0) && scale > 0)
      DragSightHandle(
          draft, popup->GetInt(grab, -1),
          {int(std::round((mouse.x + popup->GetFloat(offset_x) - p.x) / scale -
                          144)),
           int(std::round((mouse.y + popup->GetFloat(offset_y) - p.y) / scale -
                          144))});
    auto* draw = ImGui::GetWindowDrawList();
    draw->AddRectFilled(p, screen(144, 144), kInk);
    for (int n = -128; n <= 128; n += 16) {
      draw->AddLine(screen(n, -144), screen(n, 144), kDoor);
      draw->AddLine(screen(-144, n), screen(144, n), kDoor);
    }
    // Sample every two pixels for the small diagram. Keep actual cover,
    // door exclusions and contact tests at the guard's runtime start.
    for (int y = -128; y <= 128; y += 2) {
      int x = -128;
      auto sample = [&](int dx) {
        if (cover.empty())
          return Detection::kUnknown;
        return DetectProfile(guard, guard.start,
                             {guard.start.x + dx, guard.start.y + y}, cover,
                             guard.layer, rule, draft);
      };
      while (x <= 128) {
        int start = x;
        auto result = sample(x);
        do {
          x += 2;
        } while (x <= 128 && sample(x) == result);
        if (result == Detection::kSight || result == Detection::kContact)
          draw->AddRectFilled(screen(start, y), screen(x, y + 2),
                              result == Detection::kSight ? kSight : kContact);
      }
    }
    draw->AddLine(screen(0, 0), handle(0), kPatrol, 2);
    for (int i = 0; i < 3; ++i)
      draw->AddCircleFilled(handle(i), 5 * scale, kPatrol);
    draw->AddCircleFilled(screen(0, 0), 4 * scale,
                          ImGui::GetColorU32(ImGuiCol_Text));
    ImGui::Text(cover.empty() ? "Cover unavailable. Handles only."
                              : "Start estimate on guard floor. Teal sight, "
                                "red contact. Grid = 16 px.");
    int facing = static_cast<int>(draft.facing);
    ImGui::SetNextItemWidth(size * .54f);
    if (ImGui::Combo("Start facing", &facing, "East\0West\0South\0North\0"))
      draft.facing = static_cast<Facing>(facing);
    ImGui::PushItemWidth(size * .54f);
    ImGui::SliderInt("Reach", &draft.reach, 32, 128, "%d px",
                     ImGuiSliderFlags_AlwaysClamp);
    ImGui::Text("Widths on each side. Near covers the first 24 px.");
    ImGui::SliderInt("Near side", &draft.near_half, 8, 64, "%d px",
                     ImGuiSliderFlags_AlwaysClamp);
    ImGui::SliderInt("Far side", &draft.far_half, 8, 64, "%d px",
                     ImGuiSliderFlags_AlwaysClamp);
    ImGui::PopItemWidth();
    if (ImGui::SmallButton("Reset"))
      draft = current;
    ImGui::SameLine();
    if (ImGui::SmallButton("Close"))
      ImGui::CloseCurrentPopup();
    if (draft != before)
      state->SetInt(saved, 0);
    state->SetInt(reach, draft.reach);
    state->SetInt(near_id, draft.near_half);
    state->SetInt(far_id, draft.far_half);
    state->SetInt(face, static_cast<int>(draft.facing));
    auto& controller = viewer.annotation_tool().controller();
    auto* store = controller.store();
    const bool ready =
        guard.spawn == Point{16 * sprite.x(), 16 * sprite.y()} && store &&
        store->path() == core::ResolveCanvasAnnotationPath(*project) &&
        controller.target() ==
            core::AnnotationTarget{core::AnnotationTargetKind::kRoom,
                                   guard.room};
    ImGui::Text("Save an open room note for agent review. No game changes.");
    ImGui::BeginDisabled(!ready || current == draft ||
                         (*viewer.rooms())[guard.room].sprites_dirty());
    if (ImGui::Button("Save sight proposal")) {
      auto result =
          SaveSightProposal(*store, guard, index, sprite.id(), sprite.subtype(),
                            draft, core::ComputeProjectRomSha1(*project));
      state->SetInt(saved, result.ok() ? 1 : -1);
      if (result.ok())
        viewer.annotation_tool().set_layer_visible(true);
    }
    gui::AutoRegisterLastItem("button", "Save sight proposal");
    ImGui::EndDisabled();
    if (!ready)
      Warning("Open this room in a saved project to add a note.");
    else if ((*viewer.rooms())[guard.room].sprites_dirty())
      Warning("Save sprite edits before attaching a proposal.");
    else if (state->GetInt(saved) == 1)
      ImGui::Text("Saved in room annotations.");
    else if (state->GetInt(saved) < 0)
      Warning("Could not save. Check the project ROM and annotations file.");
    ImGui::PopTextWrapPos();
    ImGui::EndPopup();
  }
  ImGui::PopID();
  ImGui::PopID();
  ImGui::PopID();
  ImGui::PopID();
}
}  // namespace

void CastleGuardView::Bind(const project::YazeProject* project) {
  active_ = project && project->hack_manifest.loaded() &&
            absl::EqualsIgnoreCase(project->hack_manifest.hack_name(),
                                   "Oracle of Secrets");
  page_.clear();
  link_layer_ = 0;
  tagged_ = three_samples_ = false;
  beta_jobs_ = shared_helmet_ = false;
  step_before_check_ = false;
  if (!active_ || project->code_folder.empty())
    return;
  const std::filesystem::path root(
      project->GetAbsolutePath(project->code_folder));
  const auto stealth = root / "Dungeons/d3_prison_stealth_ext.asm";
  // Before the explicit contract, only the known Dev three-sample source
  // is supported. Notice duration alone cannot identify an LOS algorithm.
  constexpr char kLegacySight[] =
      "d64a788dad952e8e4600fae213c270a84b657c6de3c4a8a935d57509a6cdf1c5";
  const auto stealth_hash =
      core::ComputeSourceArtifactFileSha256(stealth).value_or("");
  three_samples_ =
      HasMechanicDefinition(stealth, "!D3Prison_NoticeTicks", "$0A") &&
      (HasMechanicDefinition(stealth, "!D3Prison_SightContract", "$01") ||
       stealth_hash == kLegacySight);
  // Movement, sight and art are independent contracts. The newer runtime
  // preserves the exact same subtype encoding but changes notice and cover.
  tagged_ = HasMechanicDefinition(root / "Dungeons/d3_prison_patrol.asm",
                                  "!D3Prison_EditorContract", "$01");
  // The beta and the movement port agree on native starts and slot facing.
  // Neither uses the three-point sight algorithm.
  const auto patrol_hash = core::ComputeSourceArtifactFileSha256(
                               root / "Dungeons/d3_prison_patrol.asm")
                               .value_or("");
  beta_jobs_ =
      (patrol_hash ==
           "fb4e171c2dddaa787d4812717b8ea5023e318725b5e0c7ca98f54c2c2dbe8f06" &&
       stealth_hash ==
           "7de174e8b55abb34d9498bc4971eb8ccc4f48578937a96e686e16721bbadd43"
           "6") ||
      (patrol_hash ==
           "6bddab2d35a82b823308e6e91900901acf31446e62eae9f08c57df0f37bb8c61" &&
       stealth_hash ==
           "6f714b212061206526dd69f5bfc665c0f704b1432c280f9ec75e7cd3bb774a97");
  // Cellblock turns and the shared walkable-tile probes live separately.
  if (beta_jobs_) {
    const auto turns = core::ComputeSourceArtifactFileSha256(
        root / "Dungeons/d3_prison_r2_ext.asm");
    beta_jobs_ =
        turns.value_or("") ==
        "4d4cac0848f540148b6f1746420f957957355a252da448e6d2e409621a969840";
  }
  // GuardMain on the verified Dev source also steps before PatrolCanSee.
  // Its visibility test still uses three samples and unconditional contact.
  step_before_check_ =
      beta_jobs_ ||
      (three_samples_ && tagged_ &&
       patrol_hash ==
           "ad6672c5687a8d9dc36d4c53c9ed4ec88a6e96f91b6e2bdd3d2512ea9675deff" &&
       stealth_hash ==
           "17e021d0e5c6554689e37c9444cc942455f96f4567a147022174c22d8721380f" &&
       core::ComputeSourceArtifactFileSha256(root /
                                             "Dungeons/d3_prison_r2_ext.asm")
               .value_or("") ==
           "1020245b172dd62a6800c14b9fabdc24f660547d3462578e68e8a7e399c183a1");
  // The later guard transfer uses the same slot and byte count, but different
  // OAM and tile assignments. Never put a Dev pose on an unfamiliar sheet.
  constexpr char kDevDraw[] =
      "5a0c4c718c0f8a7d3ba3d993710598dd05598bbde523cad554de9694b8e77be8";
  constexpr char kDevArt[] =
      "4cd80fbc7f09c5e478e102edca7a0f5549908bc1647dcc1c486cfb17873f3475";
  const auto draw = root / "Sprites/Enemies/hylian_guard.asm";
  constexpr char kBetaDraw[] =
      "7572d977a6d98855c94a7ba00208429497109aad37c7fe11e94fd8aaae452308";
  constexpr char kBetaArt[] =
      "0f520cb058b254a14226418986a003671a22a69f6af818300b4b84a4843242d1";
  const auto draw_hash =
      core::ComputeSourceArtifactFileSha256(draw).value_or("");
  if (draw_hash != kDevDraw && draw_hash != kBetaDraw)
    return;
  // The actual transfer fills only slot 1 ($40..$7F) of OBJ page 1.
  std::ifstream art(root / kArtPath, std::ios::binary | std::ios::ate);
  if (!art || art.tellg() != std::streamoff(0x800))
    return;
  art.seekg(0);
  std::array<char, 0x800> data;
  auto* bytes = data.data();
  if (!art.read(bytes, 0x800))
    return;
  const auto sheet_hash =
      core::ComputeSourceArtifactSha256(std::string_view(bytes, 0x800));
  shared_helmet_ = draw_hash == kBetaDraw && sheet_hash == kBetaArt;
  if (!shared_helmet_ && !(draw_hash == kDevDraw && sheet_hash == kDevArt))
    return;
  // HylianGuard's NMI streamer stores each 16x16 block contiguously in
  // source. DMA splits it into two rows, 16 tiles apart on the OBJ page.
  page_.resize(0x2000);
  for (int block = 0; block < 16; ++block) {
    const int dest = 0x800 + (block / 8) * 0x400 + (block % 8) * 0x40;
    std::copy_n(bytes + block * 0x80, 0x40, page_.begin() + dest);
    std::copy_n(bytes + block * 0x80 + 0x40, 0x40,
                page_.begin() + dest + 0x200);
  }
}

castle_guard::Attributes CastleGuardView::Cover(DungeonCanvasViewer& viewer,
                                                const zelda3::Room& room) {
  // Both guard routines probe COLMAPA after checking same-floor contact.
  const auto* maps = viewer.mechanic_collision().ForRoom(room);
  return maps ? Attributes(maps->attributes) : Attributes{};
}

bool CastleGuardView::HasGuardSheet(const zelda3::Room& room) const {
  if (!active_ || !room.rom() || !room.rom()->is_loaded())
    return false;
  const auto slots = zelda3::ReadSpriteBlocksetRaw(
      *room.rom(), zelda3::DungeonEffectiveSprGfx(room.id(), room.spriteset()));
  return slots.ok() && (*slots)[1] == 0x49;
}

const zelda3::SpriteOamLayout& CastleGuardView::Layout(
    uint8_t id, castle_guard::Facing facing) {
  static const auto layouts = [] {
    std::array<zelda3::SpriteOamLayout, 12> result{};
    for (int i = 0; i < 12; ++i) {
      result[i] = MakeLayout(0x41 + i / 4, static_cast<Facing>(i % 4));
    }
    return result;
  }();
  return layouts.at((id - 0x41) * 4 + static_cast<int>(facing));
}

const zelda3::SpriteOamLayout& CastleGuardView::BoundLayout(
    uint8_t id, castle_guard::Facing facing) const {
  if (!shared_helmet_ || facing != Facing::kNorth)
    return Layout(id, facing);
  // North emits the helmet first. The beta uses the front dome for the
  // back as well, leaving tile $44 for the indigo guard's second stride.
  static const auto north = [] {
    std::array<zelda3::SpriteOamLayout, 3> result{};
    for (int i = 0; i < 3; ++i) {
      result[i] = Layout(0x41 + i, Facing::kNorth);
      result[i].tiles.front().tile_id = 0x140;
    }
    return result;
  }();
  return north.at(id - 0x41);
}

void CastleGuardView::Inspector(DungeonCanvasViewer& viewer, size_t index) {
  const int room_id = viewer.current_room_id();
  if (!active_ || !viewer.rooms())
    return;
  const auto& room = (*viewer.rooms())[room_id];
  const auto& sprites = room.GetSprites();
  if (index >= sprites.size())
    return;
  const auto& s = sprites[index];
  if (!Eligible(room_id, s.id()))
    return;
  auto& handler =
      viewer.object_interaction().entity_coordinator().sprite_handler();
  auto g = handler.PreviewGuard(room_id, index, s);
  const bool recognized = g.role != Role::kOrdinary;
  const bool unsupported = room_id == 0x64 && s.subtype() && !tagged_;
  const bool known_jobs = native_jobs() || (room_id == 0x64 && tagged_);
  ImGui::SeparatorText("Prison guard");
  ImGui::PushID("CastleGuard");
  int subtype = s.subtype();
  if (room_id == 0x64 && tagged_ && !g.legacy && (recognized || !s.subtype())) {
    const char* role = RoleName(g.role);
    ImGui::SetNextItemWidth(-1);
    if (ImGui::BeginCombo("##Job", role)) {
      auto choice = [&](Role candidate) {
        if (ImGui::Selectable(RoleName(candidate), candidate == g.role))
          subtype = SavedSubtype(candidate, g.short_span);
      };
      if (s.id() == 0x41) {
        choice(Role::kUpper);
        choice(Role::kLower);
      } else {
        choice(Role::kWarden);
      }
      const auto legacy = Resolve(room_id, s.id(), 0, s.x(), s.y(), index);
      if (ImGui::Selectable(
              legacy.legacy ? "Original position rule" : "No patrol",
              !s.subtype()))
        subtype = 0;
      ImGui::EndCombo();
    }
    gui::AutoRegisterLastItem("combo", "GuardJob");
  } else {
    ImGui::TextUnformatted(unsupported || !known_jobs ? "Unverified job"
                                                      : RoleName(g.role));
  }
  if (!HasGuardSheet(room))
    Warning("This room does not load the guard sheet in slot 1.");
  else if (page_.empty())
    Warning(
        "Unrecognized guard art or drawing code. The standard sprite "
        "view cannot confirm its pose.");
  if (!sight_supported()) {
    Warning(
        "This project's cover rules differ or are unavailable. Sight preview "
        "unavailable.");
  }
  if (known_jobs && (unsupported || !recognized)) {
    Warning(
        "The source does not assign this sprite a patrol. Check its job and "
        "subtype.");
  } else if (known_jobs) {
    {
      const std::string job_badge =
          g.legacy ? absl::StrFormat("%s · Legacy (pinned to spawn)",
                                     RoleName(g.role))
          : g.room == 0x64
              ? absl::StrFormat("%s · Subtype $%02X (movable)",
                                RoleName(g.role), subtype)
              : absl::StrFormat("%s · Type-bound ($14A)", RoleName(g.role));
      if (g.legacy && !tagged_) {
        const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
        ImGui::TextColored(gui::ConvertColorToImVec4(theme.warning), "%s",
                           job_badge.c_str());
      } else {
        ImGui::TextDisabled("%s", job_badge.c_str());
      }
    }
    if (sight_supported() && !InBand(g, g.start))
      Warning("This job cannot see outside its corridor.");
    if (g.mobile() && !ValidStart(g))
      Warning(g.room == 0x64
                  ? "Outside the patrol limits. This guard holds position."
                  : "Beyond the usual turn. Return depends on the approach.");
    if (sight_supported() && InDoor(room_id, g.start))
      Warning("The guard stands in the protected doorway.");
    if (sight_supported()) {
      if (ImGui::Checkbox("Preview sight", &handler.show_guard_sight))
        handler.guard_phase = Phase::kStart;
      gui::AutoRegisterLastItem("checkbox", "GuardSight");
      if (ImGui::GetContentRegionAvail().x >
          ImGui::GetItemRectSize().x + ImGui::CalcTextSize("Propose sight").x +
              32)
        ImGui::SameLine();
      DrawSightProposal(
          viewer, g, index, s, [&] { return Cover(viewer, room); },
          sight_rule());
    }
    const bool sight = sight_supported() && handler.show_guard_sight;
    if (sight) {
      auto& collision = viewer.mechanic_collision();
      if (collision.build_sha().empty()) {
        if (gui::AutoSmallButton("Use Build cover"))
          collision.UseBuild(*viewer.project(), room);
      } else if (gui::AutoSmallButton("Use editable cover")) {
        collision.UseEditable();
      }
      Cover(viewer, room);
      if (!collision.build_warning().empty())
        Warning(collision.build_warning().c_str());
      if (collision.build_sha().empty())
        Warning("Editable estimate. Cover and turns may change on Build.");
      else
        ImGui::TextWrapped("Static cover from Build %s",
                           collision.build_sha().c_str());
    }
    if (g.legacy) {
      if (g.spawn != g.start)
        ImGui::TextWrapped("Saved Y %d. Original patrol starts at Y %d.",
                           g.spawn.y, g.start.y);
      if (tagged_) {
        if (g.mobile())
          ImGui::TextWrapped(
              "Moving or attaching starts at the saved tile with a 10-tile "
              "reach on each side. Original turns will change.");
        if (gui::AutoSmallButton("Attach job to sprite"))
          subtype = SavedSubtype(g.role, false);
      } else
        Warning(
            "This guard's job requires its original position and type. "
            "Moving or replacing it is blocked on this source.");
    }
    if (g.editable_span() && tagged_) {
      if (ImGui::RadioButton("4 tiles", g.short_span))
        subtype = SavedSubtype(g.role, true);
      gui::AutoRegisterLastItem("radio", "GuardShort");
      ImGui::SameLine();
      if (ImGui::RadioButton("10 tiles", !g.short_span && !g.legacy))
        subtype = SavedSubtype(g.role, false);
      gui::AutoRegisterLastItem("radio", "GuardLong");
      if (sight)
        gui::TextMutedWrapped("Drag a gold handle to change both sides.");
    }
    if (sight) {
      const auto cover = Cover(viewer, room);
      const auto span = Travel(g, cover);
      if (cover.empty())
        Warning("Room collision unavailable. Sight is incomplete.");
      else if (viewer.mechanic_collision().approximate())
        Warning("Using approximate tile types. Some cover may differ.");
      constexpr const char* kFloors[] = {"Upper", "Lower"};
      ImGui::SetNextItemWidth(ImGui::GetFontSize() * 7.0f);
      ImGui::Combo("Link floor", &link_layer_, kFloors, 2);
      if (link_layer_ != g.layer)
        Warning("Different floors. No sight or contact.");
      if (g.mobile() && span.known) {
        ImGui::Text("Turns at %c %d and %d px", g.vertical() ? 'Y' : 'X',
                    span.first, span.last);
        if (span.first == span.last)
          Warning("Blocked in both directions.");
        else if ((g.vertical() ? g.start.y : g.start.x) < span.first ||
                 (g.vertical() ? g.start.y : g.start.x) > span.last)
          Warning("Starts against cover. The return stops short of the start.");
        else if (span.first != span.min || span.last != span.max)
          Warning("An obstacle makes the guard turn early.");
      }
      auto& phase = handler.guard_phase;
      if (!g.mobile() &&
          (phase == Phase::kFirstTurn || phase == Phase::kLastTurn))
        phase = Phase::kStart;
      ImGui::TextUnformatted("Face");
      ImGui::SameLine();
      auto button = [&](const char* label, Phase p) {
        if (gui::AutoSmallButton(label))
          phase = p;
      };
      button(g.role == Role::kWarden            ? "North"
             : step_before_check_ && span.known ? "First check"
                                                : "Start",
             Phase::kStart);
      ImGui::SameLine();
      button(g.vertical() ? "Up" : "West", Phase::kReverse);
      ImGui::SameLine();
      button(g.vertical() ? "Down" : "East", Phase::kOutbound);
      if (g.mobile() && span.known) {
        button(g.vertical() ? "Top turn" : "Left turn", Phase::kFirstTurn);
        ImGui::SameLine();
        button(g.vertical() ? "Bottom turn" : "Right turn", Phase::kLastTurn);
      }
      g = SightPose(g, span, phase, step_before_check_);
      ImGui::Text("%s at %d, %d px", FacingName(g.facing), g.start.x,
                  g.start.y);
      if (g.role == Role::kWarden)
        gui::TextMutedWrapped("Sweep goes north, east, north, west.");
      if (beta_jobs_) {
        gui::TextMutedWrapped(
            "Teal starts a warning. Red alerts immediately. Cover blocks "
            "both. Blue protects the doorway.");
        ImGui::TextWrapped(
            "%d visible frames to alert. Hide for 8 to clear it.",
            room_id == 0x64 ? 24 : 18);
      } else {
        gui::TextMutedWrapped(
            "Teal sight checks three spots. Red contact alerts immediately. "
            "Blue protects the doorway.");
      }
      gui::TextMutedWrapped(
          "Before the blade returns, same floor only. Static room collision.");
    }
  }
  ImGui::PopID();
  if (subtype != s.subtype()) {
    handler.guard_phase = Phase::kStart;
    handler.UpdateSprite(index, s.id(), s.x(), s.y(), subtype, s.layer(),
                         s.key_drop());
  }
}

void CastleGuardView::Overlay(DungeonCanvasViewer& viewer,
                              const gui::CanvasRuntime& rt,
                              const zelda3::Room& room, Guard& pose) {
  const auto& handler =
      viewer.object_interaction().entity_coordinator().sprite_handler();
  if (!rt.draw_list || !sight_supported() || !handler.show_guard_sight ||
      pose.role == Role::kOrdinary || room.id() != viewer.current_room_id() ||
      (!tagged_ && room.id() == 0x64 && !pose.legacy))
    return;
  const auto cover = Cover(viewer, room);
  const auto span = Travel(pose, cover);
  const auto anchor = pose.start;
  const auto sight =
      SightPose(pose, span, handler.guard_phase, step_before_check_);
  pose.facing = sight.facing;
  if (handler.guard_phase != Phase::kStart)
    pose.start = sight.start;
  DungeonCanvasTransform transform(rt.canvas_p0, rt.scrolling, rt.scale);
  ImDrawList* draw = rt.draw_list;
  // The actors' origins differ from the centers used by the game's probes.
  auto center = [&](int x, int y) {
    return transform.RoomPixelsToScreen({float(x + 8), float(y + 12)});
  };
  const auto top = transform.room_origin_screen();
  const auto bottom = transform.RoomPixelsToScreen({512, 512});
  draw->PushClipRect(top, bottom, true);
  auto stroke = [&](ImVec2 a, ImVec2 b, ImU32 color) {
    draw->AddLine(a, b, kInk, 4.0f);
    draw->AddLine(a, b, color, 2.0f);
  };
  // Door protection is checked before contact and sight. Draw a continuous
  // boundary, independent of whether the facing points towards the door.
  const bool east = room.id() == 0x64;
  const ImVec2 door = east ? center(444, -12) : center(-8, 440);
  draw->AddRectFilled(door, bottom, kDoor);
  stroke(door, east ? ImVec2(door.x, bottom.y) : ImVec2(bottom.x, door.y),
         // yaze-lint: allow-color: Canvas overlay legend.
         IM_COL32(134, 188, 255, 230));
  if (bottom.x - top.x >= 160.0f && bottom.y - top.y >= 160.0f) {
    const char* door_label = "Protected door";
    const ImVec2 dsz = ImGui::CalcTextSize(door_label);
    const ImVec2 dpos =
        east ? ImVec2(std::min(bottom.x - dsz.x - 4.0f, door.x + 4.0f),
                      std::max(top.y + 4.0f, door.y + 18.0f))
             : ImVec2(std::max(top.x + 4.0f, door.x + 16.0f),
                      std::min(bottom.y - dsz.y - 4.0f, door.y + 4.0f));
    draw->AddRectFilled({dpos.x - 2.0f, dpos.y - 1.0f},
                        {dpos.x + dsz.x + 2.0f, dpos.y + dsz.y + 1.0f},
                        ImGui::GetColorU32(ImGuiCol_PopupBg), 2.0f);
    // yaze-lint: allow-color: Canvas overlay legend.
    draw->AddText(dpos, IM_COL32(184, 218, 255, 255), door_label);
  }
  const auto origin = sight.start;
  const int reach = pose.role == Role::kWarden ? 88 : 80;
  // Scanline runs retain the exact per-pixel edge and the game's discrete
  // cover samples without allocating a texture or drawing over the guard.
  for (int y = std::max(0, origin.y - reach);
       y <= std::min(511, origin.y + reach); ++y) {
    int x = std::max(0, origin.x - reach);
    const int end = std::min(511, origin.x + reach);
    while (x <= end) {
      auto detect = [&](int px) {
        return Detect(pose, origin, pose.facing, {px, y}, cover, link_layer_,
                      sight_rule());
      };
      const auto result = detect(x);
      const int first = x++;
      while (x <= end && detect(x) == result)
        ++x;
      if (result != Detection::kContact && result != Detection::kSight)
        continue;
      draw->PrimReserve(6, 4);
      draw->PrimRect(center(first, y), center(x, y + 1),
                     result == Detection::kContact ? kContact : kSight);
    }
  }
  if (pose.mobile() && ValidStart(pose)) {
    auto endpoint = [&](int p) {
      return pose.vertical() ? center(anchor.x, p) : center(p, anchor.y);
    };
    if (span.known) {
      stroke(endpoint(span.first), endpoint(span.last), kPatrol);
      for (const auto [limit, stop] :
           {std::pair{span.min, span.first}, std::pair{span.max, span.last}}) {
        if (limit != stop) {
          const ImVec2 a = endpoint(stop), b = endpoint(limit);
          draw->AddLine(a, b, kBlocked, 1.5f);
          draw->AddCircleFilled(a, 4.5f, kBlocked);
        }
      }
    }
    if (tagged_ && pose.editable_span()) {
      int drawn_handles = 0;
      for (int p : {span.min, span.max}) {
        if (LongRadius(anchor.x, p > anchor.x) <= 64)
          continue;
        const auto c = endpoint(p);
        draw->AddCircleFilled(c, 6 * rt.scale, kInk);
        draw->AddCircleFilled(c, 4 * rt.scale, kPatrol);
        draw->AddCircleFilled(c, 1.5f * rt.scale, kInk);
        ++drawn_handles;
      }
      if (drawn_handles == 0) {
        const ImVec2 hpos = center(anchor.x, anchor.y - 26);
        const char* note = "Edge clamp: 4t max";
        const ImVec2 nsz = ImGui::CalcTextSize(note);
        draw->AddRectFilled(
            {hpos.x - nsz.x * 0.5f - 3.0f, hpos.y - 1.0f},
            {hpos.x + nsz.x * 0.5f + 3.0f, hpos.y + nsz.y + 1.0f},
            ImGui::GetColorU32(ImGuiCol_PopupBg), 2.0f);
        draw->AddText({hpos.x - nsz.x * 0.5f, hpos.y}, kPatrol, note);
      }
    }
    const std::string chip =
        pose.legacy ? absl::StrFormat("%s · legacy", RoleName(pose.role))
                    : (pose.room == 0x64
                           ? absl::StrFormat("%s · %dt", RoleName(pose.role),
                                             pose.short_span ? 4 : 10)
                           : std::string(RoleName(pose.role)));
    const ImVec2 csz = ImGui::CalcTextSize(chip.c_str());
    const ImVec2 cbase = center(anchor.x, anchor.y + 18);
    const ImVec2 cpos(
        std::clamp(cbase.x - csz.x * 0.5f, top.x + 2.0f,
                   std::max(top.x + 2.0f, bottom.x - csz.x - 2.0f)),
        std::clamp(cbase.y, top.y + 2.0f,
                   std::max(top.y + 2.0f, bottom.y - csz.y - 2.0f)));
    draw->AddRectFilled({cpos.x - 3.0f, cpos.y - 1.0f},
                        {cpos.x + csz.x + 3.0f, cpos.y + csz.y + 1.0f},
                        ImGui::GetColorU32(ImGuiCol_PopupBg), 2.0f);
    draw->AddText(cpos, pose.legacy ? kBlocked : kPatrol, chip.c_str());
  }
  if (pose.spawn != pose.start)
    draw->AddRect(center(pose.spawn.x - 8, pose.spawn.y - 12),
                  center(pose.spawn.x + 8, pose.spawn.y + 4), kPatrol, 0, 1.5f);
  if (rt.hovered) {
    auto [x, y] = transform.ScreenToRoomPixelCoordinates(ImGui::GetMousePos());
    const auto result = Detect(pose, origin, pose.facing, {x - 8, y - 12},
                               cover, link_layer_, sight_rule());
    const char* text = nullptr;
    switch (result) {
      case Detection::kContact:
        text = "Contact - immediate alert";
        break;
      case Detection::kSight:
        text = "In sight";
        break;
      case Detection::kHidden:
        text = "Hidden by cover";
        break;
      case Detection::kDoor:
        text = "Protected doorway";
        break;
      case Detection::kUnknown:
        text = "Cover unavailable";
        break;
      default:
        break;
    }
    if (text && x >= 0 && x < 512 && y >= 0 && y < 512)
      ImGui::SetTooltip("%s", text);
  }
  draw->PopClipRect();
}

}  // namespace yaze::editor
