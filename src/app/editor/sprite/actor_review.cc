#include "app/editor/sprite/actor_review.h"

#include <algorithm>
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "app/editor/dungeon/dungeon_editor_v2.h"
#include "app/editor/editor_manager.h"
#include "app/editor/graphics/graphics_editor.h"
#include "app/editor/graphics/graphics_scratch_storage.h"
#include "app/editor/overworld/overworld_editor.h"
#include "app/editor/sprite/sprite_editor.h"
#include "app/gui/core/style_guard.h"
#include "util/macro.h"
#include "zelda3/gfx_sheet_inventory.h"
#include "zelda3/gfx_sheet_png.h"
#include "zelda3/resource_labels.h"
#include "zelda3/sprite/sprite_oam_tables.h"
#include "zelda3/sprite/sprite_sheet_slots.h"

namespace yaze::editor {
SpriteEditor::SpriteEditor(Rom* rom) : rom_(rom) {
  type_ = EditorType::kSprite;
}
SpriteEditor::~SpriteEditor() = default;
ActorReview& SpriteEditor::actor_review() {
  if (!actor_review_)
    actor_review_ = std::make_unique<ActorReview>();
  return *actor_review_;
}
void SpriteEditor::set_rom(Rom* rom) {
  if (rom_ != rom) {
    actor_review_.reset();
    sheets_loaded_ = rom && rom->is_loaded() && game_data() != nullptr;
    gfx_buffer_loaded_ = false;
    vanilla_sync_.valid = false;
    custom_sync_.valid = false;
    vanilla_preview_needs_update_ = true;
    preview_needs_update_ = true;
    room_palette_cache_.reset();
    usage_areas_.reset();
    usage_rooms_.reset();
    usage_rom_ = nullptr;
    tile_check_key_.clear();
    tile_issues_.clear();
  }
  rom_ = rom;
}
void SpriteEditor::SetGameData(zelda3::GameData* game_data) {
  Editor::SetGameData(game_data);
  sheets_loaded_ = rom_ && rom_->is_loaded() && game_data != nullptr;
  gfx_buffer_loaded_ = false;
  vanilla_sync_.valid = false;
  custom_sync_.valid = false;
  vanilla_preview_needs_update_ = true;
  preview_needs_update_ = true;
  room_palette_cache_.reset();
}
namespace {
using core::ActorProposal;
using Decision = LiveProposalDecision;

struct Scene {
  std::vector<zelda3::Sprite>* sprites = nullptr;
  OverworldEditor* overworld = nullptr;
  DungeonEditorV2* dungeon = nullptr;
  std::vector<size_t> rows;
  std::vector<core::ActorPlacement> matching;
  std::array<int, 2> origin{};
};
absl::StatusOr<Scene> ReadScene(const ActorProposal& p,
                                EditorManager& manager) {
  Scene scene;
  auto* set = manager.GetCurrentEditorSet();
  if (!set)
    return absl::FailedPreconditionError("Open the proposal's ROM session");
  if (p.domain == "overworld") {
    auto* ow = set->GetEditorAs<OverworldEditor>(EditorType::kOverworld);
    if (!ow || !ow->overworld().is_loaded() ||
        p.target >= ow->overworld().materialized_map_count() ||
        ow->game_state() != p.phase)
      return absl::FailedPreconditionError(
          "Open the proposed map and story phase");
    auto* map = ow->overworld().overworld_map(p.target);
    if (!map || map->parent() != p.target)
      return absl::InvalidArgumentError(
          "Target must be the sprite's parent area");
    scene.overworld = ow;
    scene.sprites = ow->overworld().mutable_sprites(p.phase);
    scene.origin = {OverworldCanvasLayout::GridX(p.target) * 512,
                    OverworldCanvasLayout::GridY(p.target) * 512};
  } else {
    auto* dungeon = set->GetEditorAs<DungeonEditorV2>(EditorType::kDungeon);
    auto* room = dungeon ? dungeon->rooms().GetIfLoaded(p.target) : nullptr;
    if (!room || dungeon->current_room_id() != p.target)
      return absl::FailedPreconditionError("Open the proposed room");
    room->EnsureSpritesLoaded();
    scene.dungeon = dungeon;
    scene.sprites = &room->GetSprites();
  }
  for (size_t i = 0; i < scene.sprites->size(); ++i) {
    const auto& s = (*scene.sprites)[i];
    if (s.deleted() || s.id() != p.sprite_id ||
        (scene.overworld && s.map_id() != p.target))
      continue;
    scene.rows.push_back(i);
    if (scene.overworld)
      scene.matching.push_back(
          {(s.x() - scene.origin[0]) / 16, (s.y() - scene.origin[1]) / 16,
           s.overworld_x_flags(), s.overworld_y_flags(), 0, s.placement_id()});
    else
      scene.matching.push_back(
          {s.x(), s.y(), s.subtype(), s.layer(), s.key_drop(), {}});
  }
  return scene;
}

absl::Status OpenScene(const ActorProposal& p, EditorManager& m) {
  const bool ow = p.domain == "overworld";
  const auto type = ow ? EditorType::kOverworld : EditorType::kDungeon;
  RETURN_IF_ERROR(m.EnsureEditorAssetsLoaded(type));
  auto* set = m.GetCurrentEditorSet();
  if (!set)
    return absl::FailedPreconditionError("No current ROM session");
  if (ow) {
    auto* editor = set->GetEditorAs<OverworldEditor>(type);
    if (!editor || p.target >= editor->overworld().materialized_map_count())
      return absl::OutOfRangeError("Map unavailable in this ROM");
    editor->SetPreviewStoryState(p.phase);
    editor->SelectMapForEditing(p.target, false);
  } else {
    auto* editor = set->GetEditorAs<DungeonEditorV2>(type);
    if (!editor || p.target >= editor->rooms().size())
      return absl::OutOfRangeError("Room unavailable in this ROM");
    editor->SelectWorkspaceRoom(p.target);
  }
  m.SwitchToEditor(type, true);
  return absl::OkStatus();
}

// A revision may build on this review's own last acceptance. Any other
// change to the same-type stream still requires a fresh offer.
absl::StatusOr<ActorProposal> CurrentPlacement(const ActorReviewEntry& e,
                                               const Scene& scene) {
  auto p = e.offered;
  p.destination = e.destination;
  auto status = core::CheckActorPlacement(p, scene.matching);
  if (status.ok())
    return p;
  if (!e.accepted_scene)
    return status;
  p.expected = *e.accepted_scene;
  p.instance = e.accepted_instance;
  RETURN_IF_ERROR(core::CheckActorPlacement(p, scene.matching));
  return p;
}

const core::CustomGfxAsset* FindArt(const core::CustomGfxManifest& m,
                                    const core::ActorFrame& f) {
  if (f.page < 0)
    return nullptr;
  for (const auto& asset : m.assets)
    if (asset.id == f.asset && static_cast<size_t>(f.page) < asset.pages.size())
      return &asset;
  return nullptr;
}
absl::StatusOr<GraphicsScratchAsset> ReadArt(const core::CustomGfxManifest& m,
                                             const core::CustomGfxAsset& a,
                                             int page) {
  ASSIGN_OR_RETURN(
      auto path, core::ResolveCustomGfxAssetPath(m.code_root, a.yaze_4bpp_bin));
  ASSIGN_OR_RETURN(auto art,
                   graphics_scratch_storage::ImportBin(
                       path.string(), a.bpp, a.pages[page].offset, a.label));
  ASSIGN_OR_RETURN(auto palette,
                   core::ResolveCustomGfxPalettePath(m, a, a.pages[page]));
  ASSIGN_OR_RETURN(art.palette, core::LoadBgr555PaletteFile(palette));
  return art;
}
std::optional<core::ActorFrame> DefaultFrame(const ActorProposal& p,
                                             const Scene& scene,
                                             EditorManager& m) {
  auto* project = m.GetCurrentProject();
  const auto* layout = zelda3::SpriteOamRegistry::ResolvePreviewLayout(
      p.sprite_id, project ? project->hack_manifest.hack_name() : std::string{},
      scene.dungeon ? zelda3::SpritePreviewScope::kDungeon
                    : zelda3::SpritePreviewScope::kOverworld);
  if (!layout || layout->NeedsArt() || layout->tiles.empty())
    return {};
  auto first = layout->tiles.front();
  int left = first.x_offset, top = first.y_offset, right = left + 8,
      bottom = top + 8;
  const int slot = zelda3::SpriteSlotForTile(first.tile_id);
  for (const auto& t : layout->tiles) {
    if (t.flip_x || t.flip_y || t.palette != first.palette ||
        zelda3::SpriteSlotForTile(t.tile_id) != slot)
      return {};
    left = std::min(left, int(t.x_offset));
    top = std::min(top, int(t.y_offset));
    right = std::max(right, t.x_offset + (t.size_16x16 ? 16 : 8));
    bottom = std::max(bottom, t.y_offset + (t.size_16x16 ? 16 : 8));
  }
  core::ActorFrame f{};
  f.label = "Standing preview";
  f.anchor_x = left;
  f.anchor_y = top;
  f.width = (right - left) / 8;
  if (!f.width || right - left > 64 || bottom - top > 64 ||
      (right - left) % 8 || (bottom - top) % 8)
    return {};
  f.tiles.assign(f.width * ((bottom - top) / 8), -1);
  for (const auto& t : layout->tiles) {
    if ((t.x_offset - left) % 8 || (t.y_offset - top) % 8)
      return {};
    const int size = t.size_16x16 ? 2 : 1;
    for (int y = 0; y < size; ++y)
      for (int x = 0; x < size; ++x) {
        int tile = t.tile_id + y * 16 + x;
        if (zelda3::SpriteSlotForTile(tile) != slot)
          return {};
        int index = ((t.y_offset - top) / 8 + y) * f.width +
                    (t.x_offset - left) / 8 + x;
        if (f.tiles[index] != -1)
          return {};
        f.tiles[index] = tile % 64;
      }
  }
  if (slot < 0 || slot >= 8)
    return {};
  const auto* map = scene.overworld
                        ? scene.overworld->overworld().overworld_map(p.target)
                        : nullptr;
  const auto* room =
      scene.dungeon ? scene.dungeon->rooms().GetIfLoaded(p.target) : nullptr;
  if ((scene.overworld && !map) || (scene.dungeon && !room))
    return {};
  int sheet = scene.overworld ? map->static_graphics(8 + slot)
                              : room->blocks()[8 + slot];
  f.native = core::ActorFrame::Native{slot, sheet, first.palette};
  return f;
}

absl::StatusOr<GraphicsScratchAsset> ReadNativeArt(const ActorProposal& p,
                                                   EditorManager& manager) {
  ASSIGN_OR_RETURN(auto scene, ReadScene(p, manager));
  const auto n = *p.frame->native;
  if (n.slot < 0 || n.slot >= 8 || n.palette < 0 || n.palette >= 8)
    return absl::InvalidArgumentError("Native frame slot/palette out of range");
  auto* data = manager.GetCurrentGameData();
  if (!data)
    return absl::FailedPreconditionError("Load this character's graphics");
  const int base =
      128 + n.palette * 16 + (zelda3::IsHighHalfSpriteSheet(n.sheet) ? 8 : 0);
  GraphicsScratchAsset art;
  art.bpp = 3;
  art.name = p.name;
  auto world = zelda3::GfxSheetWindowWorld::kDungeon;
  if (scene.overworld) {
    const auto* map = scene.overworld->overworld().overworld_map(p.target);
    if (!map || map->static_graphics(8 + n.slot) != n.sheet)
      return absl::FailedPreconditionError(
          "Map sprite sheet assignment changed");
    const auto& colors = map->current_palette();
    if (colors.size() < base + 8)
      return absl::FailedPreconditionError("Map sprite palette is unavailable");
    for (int i = 0; i < 8; ++i)
      art.palette[i] = colors[base + i].snes();
    world = static_cast<zelda3::GfxSheetWindowWorld>(
        OverworldCanvasLayout::WorldForMap(p.target));
  } else {
    const auto* room = scene.dungeon->rooms().GetIfLoaded(p.target);
    if (!room || room->blocks()[8 + n.slot] != n.sheet)
      return absl::FailedPreconditionError(
          "Room sprite sheet assignment changed");
    const auto colors = zelda3::BuildDungeonSpriteRenderPalette(*room, data);
    for (int i = 0; i < 8; ++i) {
      auto c = colors[base + i];
      art.palette[i] = (c.r >> 3) | ((c.g >> 3) << 5) | ((c.b >> 3) << 10);
    }
  }
  const auto pixels = data->GraphicsSheetPixels(n.sheet, world);
  if (pixels.size() != 4096 ||
      data->IsUnclaimedGraphicsSheetForWorld(n.sheet, world))
    return absl::FailedPreconditionError(
        "The scene has no character pixels in this slot");
  if (pixels.data() != data->sheet_store.Sheet(n.sheet).data())
    return absl::FailedPreconditionError(
        "This character uses a world-specific source. Open its world graphics "
        "binding.");
  art.pixels.assign(pixels.begin(), pixels.end());
  return art;
}
const GraphicsScratchAsset* LiveArt(GraphicsScratchView* scratch,
                                    const GraphicsScratchAsset& source) {
  if (scratch)
    for (const auto& a : scratch->library().assets)
      if (a.source_path == source.source_path &&
          a.source_offset == source.source_offset && a.bpp == source.bpp &&
          scratch->BindingFor(a.id))
        return &a;
  return &source;
}
}  // namespace

absl::Status ApplyActorPlacement(const ActorProposal& p, EditorManager& m) {
  ASSIGN_OR_RETURN(auto scene, ReadScene(p, m));
  RETURN_IF_ERROR(core::CheckActorPlacement(p, scene.matching));
  const int index =
      p.instance < 0 ? -1 : static_cast<int>(scene.rows[p.instance]);
  const auto dest = p.destination.value_or(std::array<int, 2>{});
  if (auto* ow = scene.overworld) {
    auto* service = ow->entity_mutation_service();
    if (!service)
      return absl::FailedPreconditionError("Placement service unavailable");
    const ImVec2 pos(scene.origin[0] + 16 * dest[0],
                     scene.origin[1] + 16 * dest[1]);
    const int screen = p.target + dest[0] / 32 + 8 * (dest[1] / 32);
    if (p.destination) {
      auto built = BuildOverworldSpriteForInsertion(
          ow->overworld().overworld_maps(), pos, screen, p.sprite_id);
      if (!built.ok())
        return built.status();
      if (built->map_id() != p.target)
        return absl::OutOfRangeError("Destination leaves the proposed area");
    }
    if (index < 0) {
      ow->SetCurrentEntity(nullptr);
      auto result = service->InsertSpriteAt(pos, screen, p.phase, p.sprite_id,
                                            p.insertion_properties[0],
                                            p.insertion_properties[1]);
      if (result.ok())
        ow->SetCurrentEntity(result.entity);
      if (result.has_warning())
        m.toast_manager()->Show(result.warning_message, ToastType::kWarning);
      return result.status;
    }
    auto* s = &(*scene.sprites)[index];
    if (!p.destination) {
      ow->SetCurrentEntity(nullptr);
      return service->DeleteSprite(s, p.phase).status;
    }
    auto draft = *s;
    draft.set_x(static_cast<int>(pos.x));
    draft.set_y(static_cast<int>(pos.y));
    return ow->ApplySpriteEdit(s, draft);
  }
  auto* handler = scene.dungeon->ActorProposalHandler(p.target);
  if (!handler)
    return absl::FailedPreconditionError("Open the editable room canvas");
  if (index < 0)
    return handler->AddSpriteAt(
        p.sprite_id, dest[0], dest[1], p.insertion_properties[0],
        p.insertion_properties[1], p.insertion_properties[2]);
  handler->SelectSprite(index);
  if (!p.destination)
    handler->DeleteSelected();
  else {
    const auto& s = (*scene.sprites)[index];
    handler->UpdateSprite(index, s.id(), dest[0], dest[1], s.subtype(),
                          s.layer(), s.key_drop());
  }
  return handler->mutation_status();
}

absl::Status ActorReview::Offer(ActorProposal proposal) {
  const auto id = proposal.id;
  auto it = entries_.find(id);
  if (it != entries_.end()) {
    auto& entry = it->second;
    if (!proposal.frame && !entry.original_binding && entry.offered.frame)
      proposal.frame = entry.offered.frame;
    if (entry.original_binding && proposal.frame &&
        (entry.original_binding->asset != proposal.frame->asset ||
         entry.original_binding->page != proposal.frame->page ||
         entry.original_binding->native != proposal.frame->native))
      return absl::FailedPreconditionError(
          "Revision changed the original artwork binding");
    if (entry.draft_id && entry.original_binding && proposal.frame &&
        (entry.original_binding->tiles != proposal.frame->tiles ||
         entry.original_binding->underlay != proposal.frame->underlay ||
         entry.original_binding->width != proposal.frame->width))
      return absl::FailedPreconditionError(
          "A different character frame needs its own proposal while this one "
          "has a pixel draft");
    RETURN_IF_ERROR(core::CheckActorRevision(entry.offered, proposal));
    for (const auto& px : proposal.pixels) {
      auto old = entry.original_pixels.find({px.x, px.y});
      if (old != entry.original_pixels.end() && px.before != old->second)
        return absl::FailedPreconditionError(
            "Revision changed an original pixel guard");
    }
    if (entry.offered.destination != proposal.destination) {
      if (!entry.local_destination)
        entry.destination = proposal.destination;
      entry.placement = Decision::kPending;
      entry.notice = "The offered placement changed. Review it again.";
    }
    if (entry.offered.pixels != proposal.pixels ||
        entry.offered.frame != proposal.frame) {
      entry.refresh_draft = true;
      entry.artwork = Decision::kPending;
      entry.notice = "The offered artwork changed. Review it again.";
    }
  } else {
    if (entries_.size() >= 128)
      return absl::ResourceExhaustedError("Character proposal inbox is full");
    entries_[id].destination = proposal.destination;
  }
  auto& entry = entries_.at(id);
  for (const auto& px : proposal.pixels)
    entry.original_pixels.emplace(std::pair{px.x, px.y}, px.before);
  if (proposal.frame)
    entry.original_binding = proposal.frame;
  rendered_id_.clear();
  entry.thumbnail.reset();
  entry.offered = std::move(proposal);
  selected_ = id;
  return absl::OkStatus();
}

const ActorReviewEntry* ActorReview::Selected() const {
  auto it = entries_.find(selected_);
  return it == entries_.end() ? nullptr : &it->second;
}

namespace {
void ObserveBrushEdits(ActorReviewEntry& e, const GraphicsScratchView* view) {
  if (!view || !e.draft_id || e.observed_revision == view->revision())
    return;
  const auto* draft = view->AssetById(e.draft_id);
  if (!draft || e.observed_pixels.size() != draft->pixels.size() ||
      e.draft_seed.size() != draft->pixels.size())
    return;
  for (size_t i = 0; i < draft->pixels.size(); ++i) {
    auto color = draft->pixels[i];
    if (color == e.observed_pixels[i])
      continue;
    if (color == e.draft_seed[i])
      e.local_pixels.erase(i);
    else
      e.local_pixels[i] = color;
  }
  e.observed_pixels = draft->pixels;
  e.observed_revision = view->revision();
}
std::vector<core::ActorPixel> EditedPixels(ActorReviewEntry& e,
                                           const GraphicsScratchView* view) {
  ObserveBrushEdits(e, view);
  const auto* draft =
      view && e.draft_id ? view->AssetById(e.draft_id) : nullptr;
  if (!draft || e.draft_seed.size() != 4096 || !e.offered.frame)
    return e.offered.pixels;
  std::map<int, core::ActorPixel> changes;
  for (const auto& p : e.offered.pixels)
    changes[p.y * 128 + p.x] = p;
  for (const auto* layer :
       {&e.offered.frame->tiles, &e.offered.frame->underlay})
    for (int tile : *layer) {
      if (tile < 0)
        continue;
      for (int y = 0; y < 8; ++y)
        for (int x = 0; x < 8; ++x) {
          int sx = tile % 16 * 8 + x, sy = tile / 16 * 8 + y, i = sy * 128 + sx;
          auto local = e.local_pixels.find(i);
          if (local == e.local_pixels.end())
            continue;
          auto original = e.original_pixels.find({sx, sy});
          int before = original == e.original_pixels.end() ? e.draft_baseline[i]
                                                           : original->second;
          if (local->second == before)
            changes.erase(i);
          else
            changes[i] = {sx, sy, before, local->second};
        }
    }
  std::vector<core::ActorPixel> result;
  for (const auto& [offset, p] : changes)
    result.push_back(p);
  return result;
}

absl::Status RefreshDraft(ActorReviewEntry& e, GraphicsScratchView& view) {
  if (!e.refresh_draft || !e.draft_id)
    return absl::OkStatus();
  const auto* draft = view.AssetById(e.draft_id);
  if (!draft)
    return absl::OkStatus();
  if (e.draft_seed.size() != draft->pixels.size() ||
      e.draft_baseline.size() != draft->pixels.size())
    return absl::FailedPreconditionError(
        "Character draft lost its original page");
  ObserveBrushEdits(e, &view);
  auto seed = e.draft_baseline;
  for (const auto& px : e.offered.pixels)
    seed[px.y * 128 + px.x] = px.after;
  auto merged = seed;
  for (const auto& [offset, color] : e.local_pixels)
    merged[offset] = color;
  RETURN_IF_ERROR(view.ReplaceCharacterDraft(e.draft_id, merged));
  e.observed_pixels = std::move(merged);
  e.observed_revision = view.revision();
  e.draft_seed = std::move(seed);
  e.refresh_draft = false;
  return absl::OkStatus();
}

absl::Status EditArtwork(ActorReviewEntry& e, EditorManager& m,
                         const core::CustomGfxManifest* manifest,
                         const core::CustomGfxAsset* asset, bool accept) {
  const auto& frame = *e.offered.frame;
  RETURN_IF_ERROR(m.EnsureEditorAssetsLoaded(EditorType::kGraphics));
  auto* graphics = m.GetCurrentEditorSet()->GetGraphicsEditor();
  if (!graphics)
    return absl::FailedPreconditionError("Pixel Editor unavailable");
  // The project manifest owns the path, palette, page and Save command.
  std::optional<GraphicsScratchAsset> native;
  if (frame.native) {
    ASSIGN_OR_RETURN(native, ReadNativeArt(e.offered, m));
  } else {
    RETURN_IF_ERROR(
        graphics->OpenCustomSheetPage(*manifest, *asset, frame.page));
  }
  auto* view = graphics->character_artwork();
  if (!view)
    return absl::FailedPreconditionError(
        "Open the Pixel Editor in this session");
  const uint64_t bound = view->selected_id();
  RETURN_IF_ERROR(RefreshDraft(e, *view));
  auto edits = EditedPixels(e, view);
  if (accept) {
    const auto* live = native ? &*native : view->AssetById(bound);
    std::map<std::pair<int, int>, int> accepted;
    for (auto& p : edits) {
      const auto key = std::pair{p.x, p.y};
      accepted[key] = p.after;
      auto old = e.applied_pixels.find(key);
      if (old != e.applied_pixels.end() &&
          live->pixels[p.y * 128 + p.x] == old->second)
        p.before = old->second;
    }
    // Withdraw a previously accepted pixel only while it still contains
    // the value this review wrote. Later brush work remains the user's.
    for (const auto& [key, value] : e.applied_pixels) {
      if (accepted.contains(key))
        continue;
      int original = e.draft_baseline.size() == 4096
                         ? e.draft_baseline[key.second * 128 + key.first]
                         : value;
      if (auto it = e.original_pixels.find(key); it != e.original_pixels.end())
        original = it->second;
      if (live->pixels[key.second * 128 + key.first] == value &&
          value != original)
        edits.push_back({key.first, key.second, value, original});
    }
    if (frame.native) {
      RETURN_IF_ERROR(
          graphics->ApplyCharacterSheet(frame.native->sheet, edits));
    } else {
      RETURN_IF_ERROR(view->ApplyCharacterPixels(bound, edits));
    }
    e.applied_pixels = std::move(accepted);
    m.SwitchToEditor(EditorType::kGraphics, true);
    return absl::OkStatus();
  }
  if (!e.draft_id || !view->AssetById(e.draft_id)) {
    const auto* bound_asset = view->AssetById(bound);
    if (!native && !bound_asset)
      return absl::FailedPreconditionError(
          "Character artwork sheet unavailable");
    auto copy = native ? *native : *bound_asset;
    copy.name = e.offered.name + " / " + frame.label;
    e.draft_baseline = copy.pixels;
    for (const auto& p : edits) {
      if (copy.pixels[p.y * 128 + p.x] != p.before)
        return absl::FailedPreconditionError(
            "A proposed pixel already has a local edit");
      copy.pixels[p.y * 128 + p.x] = p.after;
    }
    e.draft_seed = copy.pixels;
    e.observed_pixels = copy.pixels;
    e.local_pixels.clear();
    ASSIGN_OR_RETURN(e.draft_id, view->CreateCharacterDraft(std::move(copy)));
  }
  graphics->ShowCharacterDraft(e.draft_id);
  graphics->SetScratchPreview(e.offered.name + " / " + frame.label,
                              [frame](const GraphicsScratchAsset& art) {
                                return RenderActorFrame(frame, art, {});
                              });
  m.SwitchToEditor(EditorType::kGraphics, true);
  return absl::OkStatus();
}

std::vector<std::string> SharedScenes(const ActorProposal& p,
                                      EditorManager& m) {
  std::vector<std::string> lines;
  auto* rom = m.GetCurrentRom();
  if (!rom || !p.frame)
    return lines;
  if (p.frame->native) {
    auto usage = zelda3::BuildGfxSheetInventory(
        *rom, zelda3::CollectOverworldAreaGfx(*rom, m.GetCurrentGameData()),
        zelda3::CollectRoomGfx(*rom));
    if (!usage.ok())
      return {std::string(usage.status().message())};
    for (const auto& s : usage->sheets)
      if (s.gfx == p.frame->native->sheet) {
        for (int area : s.usage.ow_areas_sprite)
          lines.push_back(absl::StrFormat("Map %02X %s", area,
                                          zelda3::GetOverworldMapLabel(area)));
        for (int room : s.usage.rooms_sprite)
          lines.push_back(absl::StrFormat("Room %03X %s", room,
                                          zelda3::GetRoomLabel(room)));
        break;
      }
  } else {
    // One project BIN can be dispatched by ASM for only some subtypes.
    // List placed instances as possible uses, alongside the manifest's names.
    auto* set = m.GetCurrentEditorSet();
    auto* ow = set ? static_cast<OverworldEditor*>(
                         set->GetExistingEditor(EditorType::kOverworld))
                   : nullptr;
    if (ow && ow->overworld().is_loaded()) {
      std::set<int> maps;
      for (int phase = 0; phase < 3; ++phase) {
        const auto* ow_sprites = ow->overworld().mutable_sprites(phase);
        if (!ow_sprites)
          continue;
        for (const auto& s : *ow_sprites)
          if (!s.deleted() && s.id() == p.sprite_id)
            maps.insert(s.map_id());
      }
      for (int map : maps)
        lines.push_back(absl::StrFormat("Map %02X %s", map,
                                        zelda3::GetOverworldMapLabel(map)));
    }
    for (const auto& [id, info] : zelda3::CollectRoomGfx(*rom)) {
      auto* d = set ? static_cast<DungeonEditorV2*>(
                          set->GetExistingEditor(EditorType::kDungeon))
                    : nullptr;
      const auto* loaded = d ? d->rooms().GetIfLoaded(id) : nullptr;
      auto match = [&](const auto& rows) {
        return std::any_of(rows.begin(), rows.end(), [&](const auto& s) {
          return !s.deleted() && s.id() == p.sprite_id;
        });
      };
      bool found;
      if (loaded && loaded->AreSpritesLoaded())
        found = match(loaded->GetSprites());
      else {
        auto room = zelda3::LoadRoomHeaderFromRom(rom, id);
        room.LoadSprites(false);
        found = match(room.GetSprites());
      }
      if (found)
        lines.push_back(
            absl::StrFormat("Room %03X %s", id, zelda3::GetRoomLabel(id)));
    }
  }
  return lines;
}

void ShowDecision(const char* label, Decision decision) {
  if (decision != Decision::kPending)
    ImGui::Text("%s %s", label,
                decision == Decision::kAccepted ? "accepted" : "rejected");
}
}  // namespace

absl::Status ActorReview::ValidatePlacement(EditorManager& manager) const {
  if (!Selected())
    return absl::FailedPreconditionError("Choose a character");
  const auto& p = Selected()->offered;
  ASSIGN_OR_RETURN(auto scene, ReadScene(p, manager));
  return CurrentPlacement(*Selected(), scene).status();
}
absl::Status ActorReview::ShowScene(EditorManager& manager) {
  if (!Selected())
    return absl::FailedPreconditionError("Choose a character");
  auto& e = entries_.at(selected_);
  RETURN_IF_ERROR(OpenScene(e.offered, manager));
  ASSIGN_OR_RETURN(auto scene, ReadScene(e.offered, manager));
  if (!e.offered.frame)
    e.offered.frame = DefaultFrame(e.offered, scene, manager);
  const auto current = CurrentPlacement(e, scene);
  if (scene.overworld) {
    auto tile = e.destination;
    if ((!show_after_ || !tile) && e.offered.instance >= 0) {
      const auto& old = e.offered.expected[e.offered.instance];
      tile = {{old.x, old.y}};
    }
    if (tile) {
      scene.overworld->LocateOverworldTile(
          e.offered.target + (*tile)[0] / 32 + 8 * ((*tile)[1] / 32),
          scene.origin[0] / 16 + (*tile)[0], scene.origin[1] / 16 + (*tile)[1]);
    }
    scene.overworld->SetEntityEditMode(EntityEditMode::SPRITES);
    if (current.ok() && current->instance >= 0)
      scene.overworld->SetCurrentEntity(
          &(*scene.sprites)[scene.rows[current->instance]]);
  } else if (current.ok() && current->instance >= 0) {
    if (auto* handler = scene.dungeon->ActorProposalHandler(e.offered.target))
      handler->SelectSprite(scene.rows[current->instance]);
  }
  return absl::OkStatus();
}
absl::Status ActorReview::SetDestination(std::array<int, 2> destination) {
  auto pos = entries_.find(selected_);
  if (pos == entries_.end())
    return absl::FailedPreconditionError("Choose a character");
  auto& e = pos->second;
  int limit = e.offered.domain == "dungeon" ? 31 : 63;
  if (destination[0] < 0 || destination[1] < 0 || destination[0] > limit ||
      destination[1] > limit)
    return absl::InvalidArgumentError("Placement is outside this scene");
  e.destination = destination;
  e.local_destination = true;
  e.placement = Decision::kPending;
  return absl::OkStatus();
}
absl::Status ActorReview::AcceptPlacement(EditorManager& m) {
  RETURN_IF_ERROR(ShowScene(m));
  auto& e = entries_.at(selected_);
  ASSIGN_OR_RETURN(auto scene, ReadScene(e.offered, m));
  ASSIGN_OR_RETURN(auto proposal, CurrentPlacement(e, scene));
  if (proposal.instance >= 0 || proposal.destination) {
    RETURN_IF_ERROR(ApplyActorPlacement(proposal, m));
    ASSIGN_OR_RETURN(scene, ReadScene(e.offered, m));
    e.accepted_scene = scene.matching;
    e.accepted_instance = !proposal.destination ? -1
                          : proposal.instance < 0
                              ? static_cast<int>(scene.matching.size()) - 1
                              : proposal.instance;
  }
  e.placement = Decision::kAccepted;
  return absl::OkStatus();
}
absl::Status ActorReview::Artwork(SpriteEditor& sprites, EditorManager& m,
                                  bool accept) {
  if (!Selected() || !Selected()->offered.frame)
    return absl::FailedPreconditionError("Choose a character frame");
  auto& e = entries_.at(selected_);
  sprites.RefreshCustomGfxManifestIfChanged();
  const auto& manifest = sprites.custom_gfx_manifest();
  const auto* asset = manifest ? FindArt(*manifest, *e.offered.frame) : nullptr;
  if (!asset && !e.offered.frame->native)
    return absl::NotFoundError(
        "Character artwork is unavailable in this project");
  RETURN_IF_ERROR(
      EditArtwork(e, m, manifest ? &*manifest : nullptr, asset, accept));
  if (accept)
    e.artwork = Decision::kAccepted;
  rendered_id_.clear();
  return absl::OkStatus();
}
bool ActorReview::Draw(SpriteEditor& sprites, EditorManager& m) {
  auto selected_it = entries_.find(selected_);
  if (entries_.empty() || selected_it == entries_.end())
    return false;
  ImGui::TextUnformatted("Proposed characters");
  if (ImGui::BeginCombo("Character",
                        selected_it->second.offered.name.c_str())) {
    sprites.RefreshCustomGfxManifestIfChanged();
    const auto& manifest = sprites.custom_gfx_manifest();
    for (auto& [id, e] : entries_) {
      gui::IdScope entry_id(id.c_str());
      const auto& offer = e.offered;
      std::array<int, 2> point{0, 0};
      if (offer.instance >= 0 &&
          offer.instance < static_cast<int>(offer.expected.size())) {
        point = {offer.expected[offer.instance].x,
                 offer.expected[offer.instance].y};
      } else if (offer.destination.has_value()) {
        point = *offer.destination;
      }
      std::string label =
          absl::StrFormat("%s — %s %02X (%d, %d)", offer.name, offer.domain,
                          offer.target, point[0], point[1]);
      if (offer.expected.size() > 1 && offer.instance >= 0)
        absl::StrAppend(&label, " · copy ", offer.instance + 1, " of ",
                        offer.expected.size());
      if (!e.thumbnail && offer.frame && (e.source || !offer.frame->native)) {
        e.thumbnail.emplace();
        if (!e.source && manifest) {
          if (const auto* asset = FindArt(*manifest, *offer.frame)) {
            auto art = ReadArt(*manifest, *asset, offer.frame->page);
            if (art.ok())
              e.source = std::move(*art);
          }
        }
        if (e.source)
          e.thumbnail->art = RenderActorFrame(*offer.frame, *e.source, {});
      }
      const bool has_thumbnail = e.thumbnail && !e.thumbnail->art.empty();
      const ImVec2 cursor = ImGui::GetCursorScreenPos();
      const float height = has_thumbnail ? 32.f : ImGui::GetTextLineHeight();
      if (ImGui::Selectable("##character", id == selected_, 0,
                            ImVec2(0, height))) {
        selected_ = id;
        const auto status = ShowScene(m);
        if (!status.ok())
          e.notice = std::string(status.message());
      }
      auto* draw = ImGui::GetWindowDrawList();
      if (has_thumbnail) {
        const auto& image = e.thumbnail->art;
        const float scale = std::min(32.f / image.width, 32.f / image.height);
        e.thumbnail->DrawPixels(draw, cursor.x, cursor.y, scale);
      }
      draw->AddText({cursor.x + (has_thumbnail ? 38.f : 0.f),
                     cursor.y + (height - ImGui::GetTextLineHeight()) / 2.f},
                    ImGui::GetColorU32(ImGuiCol_Text), label.c_str());
    }
    ImGui::EndCombo();
  }
  auto& e = entries_.at(selected_);
  const auto& p = e.offered;
  gui::IdScope selected_id(p.id.c_str());
  auto report = [&](absl::Status s) {
    e.notice = s.ok() ? "" : std::string(s.message());
    return s.ok();
  };
  if (ImGui::Button(p.domain == "dungeon" ? "Show in room" : "Show on map"))
    report(ShowScene(m));
  ImGui::SameLine();
  if (ImGui::RadioButton("Before", !show_after_))
    show_after_ = false;
  ImGui::SameLine();
  if (ImGui::RadioButton("After", show_after_))
    show_after_ = true;
  auto scene = ReadScene(p, m);
  auto guard =
      scene.ok() ? CurrentPlacement(e, *scene).status() : scene.status();
  if (e.destination && e.placement == Decision::kPending) {
    auto input = *e.destination;
    if (ImGui::InputInt2("Placement (tiles)", input.data()))
      report(SetDestination(input));
  }
  if (p.HasPlacementChange() || e.local_destination) {
    if (!p.destination)
      ImGui::TextUnformatted("Remove this character");
    ShowDecision("Placement", e.placement);
    if (e.placement != Decision::kPending &&
        ImGui::SmallButton("Review placement again"))
      e.placement = Decision::kPending;
    if (e.placement == Decision::kPending) {
      {
        gui::DisabledScope disabled(!guard.ok());
        if (ImGui::Button("Accept placement")) {
          report(AcceptPlacement(m));
        }
      }
      ImGui::SameLine();
      if (ImGui::Button("Reject placement"))
        e.placement = Decision::kRejected;
      if (!guard.ok())
        ImGui::TextWrapped("%s", std::string(guard.message()).c_str());
    }
  }

  ghost_->frame = -10;
  if (rendered_id_ != p.id)
    ghost_->art = {};
  ghost_->original_index.reset();
  ghost_->position.reset();
  if (!p.frame) {
    ghost_->art = {};
    rendered_id_.clear();
  }
  ghost_->anchor_x = 0;
  ghost_->anchor_y = 0;
  if (p.frame) {
    sprites.RefreshCustomGfxManifestIfChanged();
    const auto& manifest = sprites.custom_gfx_manifest();
    const auto* asset = manifest ? FindArt(*manifest, *p.frame) : nullptr;
    if (!asset && !p.frame->native) {
      rendered_id_.clear();
      ghost_->art = {};
      ImGui::TextWrapped("Project artwork unavailable: %s",
                         p.frame->asset.c_str());
    } else {
      ImGui::TextWrapped("%s / %s", p.name.c_str(), p.frame->label.c_str());
      if (asset) {
        ImGui::TextWrapped("%s", asset->pages[p.frame->page].label.c_str());
        ImGui::TextWrapped("Palette: %s", asset->palette_label.c_str());
      } else
        ImGui::TextUnformatted("Uses this scene's sprite palette");
      std::optional<GraphicsScratchAsset> native;
      if (p.frame->native) {
        auto result = ReadNativeArt(p, m);
        if (result.ok())
          native = std::move(*result);
        else
          e.notice = std::string(result.status().message());
      }
      if (!e.source && (native || asset)) {
        auto a = native ? absl::StatusOr<GraphicsScratchAsset>(*native)
                        : ReadArt(*manifest, *asset, p.frame->page);
        if (a.ok())
          e.source = std::move(*a);
        else
          e.notice = std::string(a.status().message());
      }
      auto* editor_set = m.GetCurrentEditorSet();
      auto* graphics =
          editor_set ? static_cast<GraphicsEditor*>(
                           editor_set->GetExistingEditor(EditorType::kGraphics))
                     : nullptr;
      auto* scratch = graphics ? graphics->character_artwork() : nullptr;
      if (e.source && (asset || native)) {
        if (scratch && e.refresh_draft) {
          auto status = RefreshDraft(e, *scratch);
          if (!status.ok())
            e.notice = std::string(status.message());
        }
        const auto* art = native ? &*native : LiveArt(scratch, *e.source);
        const auto edits = EditedPixels(e, scratch);
        const bool after = show_after_ && e.artwork != Decision::kRejected;
        auto* game_data = m.GetCurrentGameData();
        const uint64_t revision =
            (scratch ? scratch->revision() : 0) +
            (native && game_data
                 ? game_data->sheet_store.Revision(p.frame->native->sheet)
                 : 0);
        if (rendered_id_ != p.id || rendered_revision_ != revision ||
            rendered_after_ != after) {
          ghost_->art =
              RenderActorFrame(*p.frame, after ? *art : *e.source,
                               after && e.artwork == Decision::kPending
                                   ? edits
                                   : std::vector<core::ActorPixel>{});
          rendered_id_ = p.id;
          rendered_revision_ = revision;
          rendered_after_ = after;
        }
        ghost_->anchor_x = p.frame->anchor_x;
        ghost_->anchor_y = p.frame->anchor_y;
        auto cursor = ImGui::GetCursorScreenPos();
        ghost_->DrawPixels(ImGui::GetWindowDrawList(), cursor.x, cursor.y, 2.f);
        ImGui::Dummy(
            {float(ghost_->art.width * 2), float(ghost_->art.height * 2)});
        if (ImGui::Button("Edit Graphics"))
          report(Artwork(sprites, m, false));
        if ((!edits.empty() || !p.pixels.empty() ||
             !e.applied_pixels.empty()) &&
            e.artwork == Decision::kPending) {
          ImGui::SameLine();
          if (ImGui::Button("Accept artwork"))
            report(Artwork(sprites, m, true));
          ImGui::SameLine();
          if (ImGui::Button("Reject artwork"))
            e.artwork = Decision::kRejected;
        }
        ShowDecision("Artwork", e.artwork);
        if (e.artwork != Decision::kPending &&
            ImGui::SmallButton("Review artwork again")) {
          e.artwork = Decision::kPending;
          rendered_id_.clear();
        }
        if (ImGui::TreeNode("Shared artwork and palette")) {
          if (!e.sharing_loaded || ImGui::SmallButton("Refresh shared uses")) {
            e.shared_scenes = SharedScenes(p, m);
            e.sharing_loaded = true;
          }
          if (asset)
            ImGui::TextWrapped("%s", asset->pages[p.frame->page].label.c_str());
          if (scene.ok())
            for (const auto& row : scene->matching)
              ImGui::BulletText("Same sprite type at (%d,%d)", row.x, row.y);
          if (asset) {
            const auto palette = core::ResolveCustomGfxPalettePath(
                *manifest, *asset, asset->pages[p.frame->page]);
            for (const auto& other : manifest->assets) {
              if (other.id == asset->id)
                continue;
              for (const auto& page : other.pages) {
                auto other_palette =
                    core::ResolveCustomGfxPalettePath(*manifest, other, page);
                const bool shares_pixels =
                    other.yaze_4bpp_bin == asset->yaze_4bpp_bin &&
                    page.offset == asset->pages[p.frame->page].offset;
                const bool shares_palette = palette.ok() &&
                                            other_palette.ok() &&
                                            *palette == *other_palette;
                if (shares_pixels || shares_palette)
                  ImGui::BulletText("%s (%s)", other.label.c_str(),
                                    shares_pixels ? "artwork" : "palette");
              }
            }
          }
          ImGui::TextUnformatted(asset ? "Other scenes with this sprite type"
                                       : "Scenes using this sprite sheet");
          for (const auto& label : e.shared_scenes)
            ImGui::BulletText("%s", label.c_str());
          ImGui::TreePop();
        }
      }
    }
  }

  if (scene.ok()) {
    // Resolve the stream row again after an accept (insertions reallocate).
    scene = ReadScene(p, m);
    if (scene.ok()) {
      auto current = CurrentPlacement(e, *scene);
      guard = current.status();
      auto position = e.destination;
      if (!show_after_ || e.placement == Decision::kRejected) {
        if (p.instance < 0)
          position.reset();
        else
          position = {{p.expected[p.instance].x, p.expected[p.instance].y}};
      }
      if (current.ok() && current->instance >= 0)
        ghost_->original_index = scene->rows[current->instance];
      if (guard.ok()) {
        ghost_->target = p.target;
        ghost_->phase = p.phase;
        ghost_->name = p.name;
        ghost_->sprite_id = p.sprite_id;
        ghost_->subtype = p.domain == "dungeon" && p.instance >= 0
                              ? p.expected[p.instance].a
                              : p.insertion_properties[0];
        ghost_->layer = p.domain == "dungeon" && p.instance >= 0
                            ? p.expected[p.instance].b
                            : p.insertion_properties[1];
        if (position)
          ghost_->position = ImVec2(scene->origin[0] + 16 * (*position)[0],
                                    scene->origin[1] + 16 * (*position)[1]);
        ghost_->frame = ImGui::GetFrameCount();
        if (scene->overworld)
          scene->overworld->ShowActorPreview(ghost_);
        else
          scene->dungeon->ShowActorPreview(p.target, ghost_);
      }
    }
  }
  if (!e.notice.empty())
    ImGui::TextWrapped("%s", e.notice.c_str());
  return true;
}
}  // namespace yaze::editor
