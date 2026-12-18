#include "app/editor/dungeon/workspace/room_graphics_content.h"
#include "util/i18n/tr.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <vector>

#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "app/editor/dungeon/dungeon_editor_v2.h"
#include "app/editor/dungeon/ui/window/dungeon_panel_access.h"
#include "app/editor/events/core_events.h"
#include "app/editor/graphics/catalog_tile_browser.h"
#include "app/editor/graphics/graphics_edit_context.h"
#include "app/editor/graphics/graphics_editor.h"
#include "app/editor/graphics/sheet_image_import.h"
#include "app/editor/graphics/usage_preview.h"
#include "app/editor/registry/content_registry.h"
#include "app/gfx/types/snes_palette.h"
#include "app/gfx/util/palette_manager.h"
#include "app/gui/automation/widget_auto_register.h"
#include "app/gui/canvas/canvas.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/theme_manager.h"
#include "app/gui/core/ui_config.h"
#include "app/platform/sdl_compat.h"
#include "imgui/imgui.h"
#include "util/indexed_png.h"
#include "zelda3/dungeon/custom_object.h"
#include "zelda3/dungeon/room_layer_manager.h"
#include "zelda3/gfx_sheet_storage.h"

namespace yaze {
namespace editor {

namespace {

void DrawRoomGraphicsScaleControl(gui::AdaptiveSheetScaleMode* mode) {
  constexpr const char* kLabels[] = {"Fit", "1x", "2x", "4x"};
  int selected = static_cast<int>(*mode);
  ImGui::AlignTextToFramePadding();
  ImGui::TextDisabled("%s", tr("Scale"));
  ImGui::SameLine();
  ImGui::SetNextItemWidth(gui::ScaledSize(80.0f, 0.0f).x);
  if (ImGui::Combo("##RoomGraphicsScale", &selected, kLabels,
                   IM_ARRAYSIZE(kLabels))) {
    *mode = static_cast<gui::AdaptiveSheetScaleMode>(selected);
  }
}

void OpenRoomSlotInGraphics(DungeonEditorV2* editor, const zelda3::Room& room,
                            int slot, int sheet_id,
                            const std::function<void(int)>& fallback_open) {
  if (sheet_id < 0 || sheet_id >= static_cast<int>(zelda3::kNumGfxSheets) ||
      sheet_id == 0xFF) {
    return;
  }
  auto* bus = ContentRegistry::Context::event_bus();
  if (editor == nullptr || bus == nullptr) {
    if (fallback_open) {
      fallback_open(sheet_id);
    } else if (editor != nullptr) {
      editor->OpenSheetInGraphicsEditor(sheet_id, false);
    }
    return;
  }

  const int room_id = room.id();
  const zelda3::GameData* owner = editor->game_data();
  const Rom* source_rom = editor->rom();
  auto pal = MakeDungeonSlotPaletteSelection(room, slot, owner);
  auto ctx_or = MakeDungeonSlotGraphicsEditContext(room, slot, owner);
  if (ctx_or.ok()) {
    ctx_or->refresh_palettes =
        [editor, owner, source_rom, room_id,
         slot](GraphicsEditContext& target_ctx) -> absl::Status {
      if (editor->game_data() != owner || editor->rom() != source_rom) {
        return absl::FailedPreconditionError("Dungeon source session changed");
      }
      const auto* live_room = editor->rooms().GetIfMaterialized(room_id);
      if (live_room == nullptr || !live_room->IsLoaded()) {
        return absl::FailedPreconditionError("Dungeon source room unavailable");
      }
      auto refreshed =
          MakeDungeonSlotGraphicsEditContext(*live_room, slot, owner);
      if (!refreshed.ok()) {
        return refreshed.status();
      }
      return UpdateGraphicsContextPalettes(target_ctx, std::move(*refreshed));
    };
    ctx_or->resolve_live_source = ctx_or->refresh_palettes;
    ctx_or->preview_revision = [editor, owner, source_rom,
                                room_id]() -> absl::StatusOr<uint64_t> {
      if (editor->game_data() != owner || editor->rom() != source_rom) {
        return absl::FailedPreconditionError("Dungeon source session changed");
      }
      const auto* live_room = editor->rooms().GetIfMaterialized(room_id);
      if (live_room == nullptr || !live_room->IsLoaded()) {
        return absl::FailedPreconditionError("Dungeon source room unavailable");
      }
      constexpr uint64_t kPrime = 1099511628211ULL;
      uint64_t hash = 1469598103934665603ULL;
      auto add = [&](uint64_t value) {
        hash = (hash ^ value) * kPrime;
      };
      add(static_cast<uint64_t>(live_room->palette()));
      add(static_cast<uint64_t>(live_room->blockset()));
      add(static_cast<uint64_t>(live_room->spriteset()));
      add(live_room->resolved_main_blockset());
      add(live_room->composite_source_revision());
      add(gfx::PaletteManager::Get().ColorRevision(owner));
      for (const uint8_t b : live_room->blocks()) {
        add(b);
        if (owner != nullptr && owner->sheet_store.HasSheet(b)) {
          const auto pixels = owner->sheet_store.Sheet(b);
          for (const uint8_t px : pixels) {
            add(px);
          }
        }
      }
      return hash;
    };
    ctx_or->render_preview =
        [editor, owner, source_rom,
         room_id]() -> absl::StatusOr<usage_preview::PreviewImage> {
      if (editor->game_data() != owner || editor->rom() != source_rom) {
        return absl::FailedPreconditionError("Dungeon source session changed");
      }
      if (room_id < 0 || room_id >= static_cast<int>(editor->rooms().size())) {
        return absl::InvalidArgumentError("Dungeon room out of range");
      }
      auto& live_room = editor->rooms()[room_id];
      if (!live_room.IsLoaded()) {
        return absl::FailedPreconditionError("Dungeon source room unavailable");
      }
      live_room.MarkGraphicsDirty();
      live_room.PrepareForRender();
      zelda3::RoomLayerManager layers;
      layers.ApplyLayerMerging(live_room.layer_merging());
      layers.ApplyRoomEffect(live_room.effect());
      layers.ApplyGameLayerRegisters(live_room.GameLayerRegisters());
      gfx::Bitmap composite;
      live_room.RenderComposite(layers, composite);
      return usage_preview::SnapshotBitmap(composite);
    };
    ctx_or->return_to_source = [room_id]() {
      if (auto* ret_bus = ContentRegistry::Context::event_bus()) {
        ret_bus->Publish(JumpToRoomRequestEvent::Create(room_id));
      }
    };
  }

  OpenGraphicsSheetRequestEvent req;
  req.sheet_id = sheet_id;
  req.palette = std::move(pal);
  if (ctx_or.ok()) {
    req.source_context = std::move(*ctx_or);
  }
  req.oosg_world = zelda3::GfxSheetWindowWorld::kDungeon;
  req.switch_to_graphics = true;
  req.open_pixel_editor = true;
  bus->Publish(req);
}

}  // namespace

RoomGraphicsContent::~RoomGraphicsContent() {
  ClearPickerPreviews();
  for (auto& preview : sheet_previews_) {
    gfx::Arena::Get().RetireBitmap(preview);
  }
}

void RoomGraphicsContent::ClearPickerPreviews() {
  for (auto& [id, bitmap] : picker_previews_) {
    gfx::Arena::Get().RetireBitmap(bitmap);
  }
  picker_previews_.clear();
}

void RoomGraphicsContent::DetachRuntimeContext() {
  runtime_detached_ = true;
  current_room_id_ = nullptr;
  rooms_ = nullptr;
  renderer_ = nullptr;
  assignment_callback_ = {};
  usage_callback_ = {};
  kit_index_provider_ = {};
  kit_list_provider_ = {};
  kit_apply_callback_ = {};
  kit_clear_callback_ = {};
  slot_open_callback_ = {};
  slot_import_callback_ = {};
}

void RoomGraphicsContent::DrawSharedUsage(int roomset) {
  if (!usage_callback_) {
    ImGui::TextDisabled("Shared usage unavailable.");
    return;
  }
  const auto usage = usage_callback_(roomset);
  if (!usage.ok()) {
    ImGui::TextWrapped("Shared usage unavailable: %s",
                       std::string(usage.status().message()).c_str());
    return;
  }
  const auto summary = absl::StrFormat(
      "Shared by %d room%s and %d map screen%s", usage->rooms.size(),
      usage->rooms.size() == 1 ? "" : "s", usage->ow_areas.size(),
      usage->ow_areas.size() == 1 ? "" : "s");
  ImGui::TextWrapped("%s", summary.c_str());
  if (usage->unscanned_rooms || usage->unscanned_ow_areas) {
    ImGui::TextWrapped(
        "Incomplete scan: %d rooms / %d map screens unavailable.",
        usage->unscanned_rooms, usage->unscanned_ow_areas);
  }
  const bool expanded = ImGui::TreeNode("Shared assignment details");
  gui::AutoRegisterLastItem("tree", "Shared assignment details");
  if (!expanded)
    return;
  ImGui::TextWrapped("%s", usage->uses_live_overworld
                               ? "Includes unsaved room and map selections."
                               : "Includes unsaved room selections; maps read "
                                 "from ROM until the overworld is loaded.");
  ImGui::TextWrapped(
      "Map screens include large-map children. Zero inherits "
      "each room or map's main group.");
  if (ImGui::BeginChild("##SharedRoomGraphicsUsage", ImVec2(0, 150),
                        ImGuiChildFlags_Borders)) {
    const auto draw_ids = [](const char* label, const std::vector<int>& ids,
                             int digits) {
      const auto title = absl::StrFormat("%s (%d)", label, ids.size());
      ImGui::TextWrapped("%s", title.c_str());
      if (ids.empty()) {
        ImGui::TextDisabled("None");
        return;
      }
      std::string text;
      for (const int id : ids) {
        if (!text.empty())
          text += ", ";
        text += absl::StrFormat("%0*X", digits, id);
      }
      ImGui::TextWrapped("%s", text.c_str());
    };
    draw_ids("Rooms using this assignment", usage->rooms, 3);
    draw_ids("Map screens using this assignment", usage->ow_areas, 2);
    draw_ids("Map references overridden by custom sheets",
             usage->overridden_ow_areas, 2);
    draw_ids("Map references using a separate ROM table",
             usage->independent_ow_areas, 2);
  }
  ImGui::EndChild();
  ImGui::TreePop();
}

void RoomGraphicsContent::DrawAssignmentControls(
    zelda3::Room& room, const zelda3::RoomGraphicsSummary& summary) {
  auto* data = rooms_->game_data();
  const auto blocks = room.blocks();
  if (!data || selected_slot_ < 0 || selected_slot_ >= 16)
    return;
  const auto& slot_info = summary.slots[static_cast<size_t>(selected_slot_)];
  const bool room_slot = selected_slot_ >= 3 && selected_slot_ <= 6;
  const bool editable =
      room_slot && room.blockset() < data->room_blockset_ids.size();
  ImGui::Separator();
  ImGui::Text("Slot %d / Sheet %02X", selected_slot_, blocks[selected_slot_]);
  {
    std::string meta = absl::StrFormat("%dbpp · %s", slot_info.bpp,
                                       slot_info.source_label.empty()
                                           ? "Vanilla"
                                           : slot_info.source_label.c_str());
    if (slot_info.shared_room_count > 0) {
      meta +=
          absl::StrFormat(" · shared by %d room%s", slot_info.shared_room_count,
                          slot_info.shared_room_count == 1 ? "" : "s");
    }
    ImGui::TextDisabled("%s", meta.c_str());
  }
  if (room.EffectiveBlockset() != room.blockset()) {
    ImGui::TextDisabled("Wall-kit effective blockset %02X (room %02X)",
                        room.EffectiveBlockset(), room.blockset());
  }
  if (slot_open_callback_ || slot_import_callback_) {
    const int sheet_id = blocks[selected_slot_];
    if (slot_open_callback_) {
      if (ImGui::SmallButton(ICON_MD_EDIT " Edit Sheet")) {
        const auto ctx = CurrentDungeonWindowContext();
        OpenRoomSlotInGraphics(ctx.editor, room, selected_slot_, sheet_id,
                               slot_open_callback_);
      }
      gui::AutoRegisterLastItem("button", "Edit Sheet");
    }
    if (slot_import_callback_) {
      if (slot_open_callback_)
        ImGui::SameLine();
      if (ImGui::SmallButton(ICON_MD_FILE_UPLOAD " Import Image")) {
        slot_import_callback_(sheet_id);
      }
      gui::AutoRegisterLastItem("button", "Import Image");
    }
  }
  if (room.HasGraphicsSheetOverride(blocks[selected_slot_]) ||
      !room.graphics_sheet_overrides().empty()) {
    if (slot_open_callback_ || slot_import_callback_)
      ImGui::SameLine();
    if (ImGui::SmallButton(ICON_MD_CLEAR " Clear Preview Override")) {
      auto overrides = room.graphics_sheet_overrides();
      const uint16_t target_sheet = blocks[selected_slot_];
      if (overrides.count(target_sheet) != 0) {
        overrides.erase(target_sheet);
      } else {
        overrides.clear();
      }
      room.SetGraphicsSheetOverrides(std::move(overrides));
      room.LoadRoomGraphics();
      room.CopyRoomGraphicsToBuffer();
      room.RenderRoomGraphics();
      RefreshSheetPreviews(room);
      catalog_drop_status_.clear();
      catalog_drop_error_ = false;
    }
    gui::AutoRegisterLastItem("button", "Clear Preview Override");
  }
  if (!catalog_drop_status_.empty()) {
    if (catalog_drop_error_) {
      ImGui::TextColored(gui::GetErrorVec4(), "%s",
                         catalog_drop_status_.c_str());
    } else {
      ImGui::TextWrapped("%s", catalog_drop_status_.c_str());
    }
  }
  if (editable) {
    const auto assigned =
        data->room_blockset_ids[room.blockset()][selected_slot_ - 3];
    ImGui::TextDisabled(
        "%s / Room group %02X",
        assigned == 0 ? "Inherited from main group" : "Room override",
        room.blockset());
    DrawSharedUsage(room.blockset());
    {
      gui::DisabledScope disabled(!assignment_callback_);
      if (ImGui::Button("Choose replacement sheet")) {
        show_picker_ = !show_picker_;
        pending_sheet_ = -1;
        ClearPickerPreviews();
      }
      gui::AutoRegisterLastItem("button", "Choose replacement sheet");
      if (assigned != 0) {
        ImGui::SameLine();
        if (ImGui::Button("Use main group")) {
          const auto status =
              assignment_callback_(room.id(), selected_slot_, 0);
          assignment_error_ = status.ok() ? "" : std::string(status.message());
          show_picker_ = false;
        }
        gui::AutoRegisterLastItem("button", "Use main group");
      }
    }
  } else {
    ImGui::TextDisabled("%s", selected_slot_ < 8
                                  ? "Main group / animation source"
                              : selected_slot_ < 12 ? "Fixed sprite source"
                                                    : "Spriteset source");
    ImGui::TextWrapped(
        "Assignment editing is available for room override slots 3-6.");
  }
  if (!assignment_error_.empty())
    ImGui::TextWrapped("%s", assignment_error_.c_str());
  if (editable && show_picker_)
    DrawAssignmentPicker(room);
}

void RoomGraphicsContent::ApplyCatalogArtDropToSlot(
    zelda3::Room& room, int slot, const gui::CatalogArtDragPayload& payload,
    const zelda3::RoomGraphicsSummary& summary) {
  if (slot < 0 || slot >= 8) {
    return;
  }
  const auto preview_or = ResolveCatalogArtPayload(payload);
  if (!preview_or.ok()) {
    catalog_drop_status_ = std::string(preview_or.status().message());
    catalog_drop_error_ = true;
    return;
  }
  const auto& full = *preview_or;
  if (full.width <= 0 || full.height <= 0 || full.indexed_pixels.empty()) {
    catalog_drop_status_ = "Dropped catalog art is empty.";
    catalog_drop_error_ = true;
    return;
  }

  int src_x = std::clamp(payload.x, 0, full.width - 1);
  int src_y = std::clamp(payload.y, 0, full.height - 1);
  int crop_w = payload.width > 0 ? std::min(payload.width, full.width - src_x)
                                 : full.width - src_x;
  int crop_h = payload.height > 0
                   ? std::min(payload.height, full.height - src_y)
                   : full.height - src_y;
  crop_w = std::clamp(crop_w, 1, 128);
  crop_h = std::clamp(crop_h, 1, 32);

  util::PngImage png;
  png.width = crop_w;
  png.height = crop_h;
  png.indexed = true;
  if (!full.palette.empty()) {
    png.palette.resize(full.palette.size());
    for (size_t i = 0; i < full.palette.size(); ++i) {
      const auto rgb = gfx::ConvertSnesToRgb(full.palette[i]);
      png.palette[i] = {static_cast<uint8_t>(rgb.red),
                        static_cast<uint8_t>(rgb.green),
                        static_cast<uint8_t>(rgb.blue),
                        static_cast<uint8_t>(i == 0 ? 0 : 255)};
    }
  } else {
    const int pal_count = 1 << std::clamp(full.bpp, 2, 4);
    png.palette.resize(static_cast<size_t>(pal_count));
    for (int i = 0; i < pal_count; ++i) {
      const uint8_t v =
          static_cast<uint8_t>((i * 255) / std::max(1, pal_count - 1));
      png.palette[static_cast<size_t>(i)] = {
          v, v, v, static_cast<uint8_t>(i == 0 ? 0 : 255)};
    }
  }
  png.indices.resize(static_cast<size_t>(crop_w) * crop_h, 0);
  for (int y = 0; y < crop_h; ++y) {
    for (int x = 0; x < crop_w; ++x) {
      const size_t src_idx =
          static_cast<size_t>(src_y + y) * full.width + (src_x + x);
      uint8_t px = src_idx < full.indexed_pixels.size()
                       ? full.indexed_pixels[src_idx]
                       : 0;
      if (px >= png.palette.size()) {
        px = 0;
      }
      png.indices[static_cast<size_t>(y) * crop_w + x] = px;
    }
  }

  SheetImageReduceOptions opts;
  opts.target_palette_bgr555.assign(8, 0);
  const auto& rendered = room.rendered_palette();
  const int half = room.BackgroundPaletteOffset(slot);
  if (rendered.size() >= static_cast<size_t>(half + 8)) {
    for (int c = 1; c < 8; ++c) {
      const auto& col = rendered[static_cast<size_t>(half + c)];
      opts.target_palette_bgr555[static_cast<size_t>(c)] =
          gfx::ConvertRgbToSnes(snes_color{col.r, col.g, col.b});
    }
  } else {
    for (int c = 1; c < 8; ++c) {
      const uint16_t v = static_cast<uint16_t>((c * 31) / 7);
      opts.target_palette_bgr555[static_cast<size_t>(c)] =
          static_cast<uint16_t>((v << 10) | (v << 5) | v);
    }
  }

  const auto imported_or = PrepareImportedSheetImage(
      png, SheetImageColorMode::kTargetPalette, /*bpp=*/3, opts);
  if (!imported_or.ok()) {
    catalog_drop_status_ = std::string(imported_or.status().message());
    catalog_drop_error_ = true;
    return;
  }

  constexpr size_t kSheetBytes = 128 * 32;
  std::vector<uint8_t> sheet_pixels(kSheetBytes, 0);
  const auto& gfx_buffer = room.get_gfx_buffer();
  const size_t base_offset = static_cast<size_t>(slot) * kSheetBytes;
  if (base_offset + kSheetBytes <= gfx_buffer.size()) {
    for (size_t idx = 0; idx < kSheetBytes; ++idx) {
      sheet_pixels[idx] = gfx_buffer[base_offset + idx] & 0x07;
    }
  }
  const int copy_w = std::min(128, imported_or->width);
  const int copy_h = std::min(32, imported_or->height);
  for (int y = 0; y < copy_h; ++y) {
    for (int x = 0; x < copy_w; ++x) {
      sheet_pixels[static_cast<size_t>(y) * 128 + x] =
          imported_or
              ->indices[static_cast<size_t>(y) * imported_or->width + x] &
          0x07;
    }
  }

  const uint16_t sheet_id = room.blocks()[static_cast<size_t>(slot)];
  auto overrides = room.graphics_sheet_overrides();
  overrides[sheet_id] = std::move(sheet_pixels);
  room.SetGraphicsSheetOverrides(std::move(overrides));
  room.LoadRoomGraphics();
  room.CopyRoomGraphicsToBuffer();
  room.RenderRoomGraphics();
  RefreshSheetPreviews(room);

  int shared_count = summary.slots[static_cast<size_t>(slot)].shared_room_count;
  if (slot >= 3 && slot <= 6 && usage_callback_) {
    if (const auto usage = usage_callback_(room.blockset()); usage.ok()) {
      shared_count =
          std::max(shared_count, static_cast<int>(usage->rooms.size()));
    }
  }
  catalog_drop_status_ = absl::StrFormat(
      "Preview override on Slot %02d (Sheet %02X): %s fitted to room palette "
      "(ROM untouched; sheet shared by %d room%s).",
      slot, sheet_id, payload.source_id, shared_count,
      shared_count == 1 ? "" : "s");
  catalog_drop_error_ = false;
  selected_slot_ = slot;
}

void RoomGraphicsContent::DrawAssignmentPicker(const zelda3::Room& room) {
  const auto* data = rooms_->game_data();
  if (!data || !assignment_callback_)
    return;
  // Use the loaded room's actual palette half. Thumbnails are local display
  // copies; the session store and its palettes are never changed by browsing.
  std::vector<gfx::SnesColor> colors;
  const auto& rendered = room.rendered_palette();
  if (rendered.size() < 16) {
    ImGui::TextWrapped("Load the room palette to preview replacement sheets.");
    return;
  }
  const int half = room.BackgroundPaletteOffset(selected_slot_);
  for (int index = 0; index < 8; ++index) {
    const auto color = rendered[index == 0 ? 0 : half + index];
    colors.emplace_back(color.r, color.g, color.b);
  }
  ImGui::TextDisabled(
      "Preview: room palette row 0. Select a sheet, then apply.");
  if (pending_sheet_ > 0) {
    if (ImGui::Button("Apply to shared group")) {
      const auto status =
          assignment_callback_(room.id(), selected_slot_, pending_sheet_);
      assignment_error_ = status.ok() ? "" : std::string(status.message());
      if (status.ok())
        show_picker_ = false;
    }
    gui::AutoRegisterLastItem("button", "Apply to shared group");
    ImGui::SameLine();
    ImGui::Text("Sheet %02X", pending_sheet_);
  }
  if (ImGui::BeginChild("##RoomSheetPicker", ImVec2(0, 220),
                        ImGuiChildFlags_Borders)) {
    std::vector<int> candidates;
    const bool has_dungeon_window =
        data->gfx_sheet_window.has_value() ||
        !data
             ->source_world_sheet_pixels[static_cast<size_t>(
                 zelda3::GfxSheetWindowWorld::kDungeon)]
             .empty();
    const int sheet_limit =
        has_dungeon_window
            ? std::max(
                  static_cast<int>(zelda3::GraphicsSheetStore::kSheetCount),
                  static_cast<int>(zelda3::kGfxSheetWindowDefaultBase +
                                   zelda3::kGfxSheetWindowDefaultCount))
            : static_cast<int>(zelda3::GraphicsSheetStore::kSheetCount);
    for (int id = 1; id < sheet_limit; ++id) {
      const bool has_global =
          id < static_cast<int>(zelda3::GraphicsSheetStore::kSheetCount) &&
          data->sheet_store.HasSheet(id);
      const bool has_pixels =
          has_global ||
          !data->GraphicsSheetPixels(static_cast<uint16_t>(id),
                                     zelda3::GfxSheetWindowWorld::kDungeon)
               .empty();
      if (has_pixels &&
          !data->IsUnclaimedGraphicsSheetForWorld(
              static_cast<size_t>(id), zelda3::GfxSheetWindowWorld::kDungeon) &&
          zelda3::GetGfxSheetStorageKind(id) !=
              zelda3::GfxSheetStorageKind::kCompressed2bpp)
        candidates.push_back(id);
    }
    ImGuiListClipper clipper;
    clipper.Begin(static_cast<int>(candidates.size()), 54.0f);
    while (clipper.Step()) {
      for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; ++row) {
        const int id = candidates[row];
        auto& preview = picker_previews_[id];
        const auto pixels = data->GraphicsSheetPixels(
            static_cast<uint16_t>(id), zelda3::GfxSheetWindowWorld::kDungeon);
        const std::vector<uint8_t> current(pixels.begin(), pixels.end());
        if (!preview.is_active() || preview.vector() != current) {
          preview.Create(128, 32, 8, current);
        }
        preview.SetPalette(gfx::SnesPalette(colors));
        if (preview.texture())
          preview.UpdateTexture();
        else
          preview.CreateTexture();
        const auto position = ImGui::GetCursorScreenPos();
        const auto label = absl::StrFormat("Sheet %02X##replacement", id);
        gui::IdScope sheet_scope(id);
        if (ImGui::Selectable(label.c_str(), pending_sheet_ == id, 0,
                              ImVec2(0, 50)))
          pending_sheet_ = id;
        gui::AutoRegisterLastItem("selectable",
                                  absl::StrFormat("Sheet %02X", id));
        if (preview.texture()) {
          ImGui::GetWindowDrawList()->AddImage(
              (ImTextureID)preview.texture(),
              ImVec2(position.x + 84, position.y + 8),
              ImVec2(position.x + 212, position.y + 40), ImVec2(0, 0),
              ImVec2(1, 1), IM_COL32_WHITE);
        }
      }
    }
  }
  ImGui::EndChild();
}

void RoomGraphicsContent::RefreshSheetPreviews(const zelda3::Room& room) {
  const auto blocks = room.blocks();
  if (blocks.size() < sheet_previews_.size()) {
    preview_cache_valid_ = false;
    return;
  }

  bool needs_refresh = palette_dirty_ || !preview_cache_valid_ ||
                       preview_room_id_ != room.id() ||
                       preview_graphics_revision_ != room.graphics_revision();
  if (!needs_refresh) {
    for (size_t i = 0; i < preview_block_ids_.size(); ++i) {
      if (preview_block_ids_[i] != blocks[i]) {
        needs_refresh = true;
        break;
      }
    }
  }
  if (!needs_refresh) {
    return;
  }

  std::vector<SDL_Color> palette_colors;
  if (SDL_Surface* bg_surface = room.bg1_buffer().bitmap().surface()) {
    if (SDL_Palette* palette = platform::GetSurfacePalette(bg_surface)) {
      palette_colors.assign(palette->colors,
                            palette->colors + palette->ncolors);
    }
  }

  const auto& gfx_buffer = room.get_gfx_buffer();
  constexpr size_t kSheetBytes = 128 * 32;
  for (size_t i = 0; i < sheet_previews_.size(); ++i) {
    preview_block_ids_[i] = blocks[i];
    const size_t offset = i * kSheetBytes;
    auto& meta = sheet_preview_metadata_[i];
    meta = {};
    meta.block_id = blocks[i];
    meta.source_offset = offset;
    if (offset + kSheetBytes > gfx_buffer.size()) {
      gfx::Arena::Get().RetireBitmap(sheet_previews_[i]);
      sheet_previews_[i] = gfx::Bitmap();
      continue;
    }

    std::vector<uint8_t> sheet_pixels(
        gfx_buffer.begin() + offset, gfx_buffer.begin() + offset + kSheetBytes);
    meta.nonzero_pixels = static_cast<int>(
        std::count_if(sheet_pixels.begin(), sheet_pixels.end(),
                      [](uint8_t value) { return value != 0; }));
    sheet_previews_[i].Create(128, 32, 8,
                              static_cast<int>(gfx::BitmapFormat::kIndexed),
                              sheet_pixels);
    if (!palette_colors.empty()) {
      sheet_previews_[i].SetPalette(palette_colors);
    }
    // Bitmap::Create keeps an existing texture and advances its generation,
    // superseding pending commands. Updating preserves handles that may already
    // appear in this frame's draw list instead of destroying them during Draw.
    if (sheet_previews_[i].texture() != nullptr) {
      sheet_previews_[i].UpdateTexture();
    } else {
      sheet_previews_[i].CreateTexture();
    }
    meta.width = sheet_previews_[i].width();
    meta.height = sheet_previews_[i].height();
    meta.bitmap_active = sheet_previews_[i].is_active();
    meta.has_surface = sheet_previews_[i].surface() != nullptr;
    meta.palette_colors = static_cast<int>(palette_colors.size());
    meta.has_texture = sheet_previews_[i].texture() != nullptr;
  }

  preview_room_id_ = room.id();
  preview_graphics_revision_ = room.graphics_revision();
  preview_cache_valid_ = true;
  palette_dirty_ = false;
}

void RoomGraphicsContent::Draw(bool* p_open) {
  gui::AutoWidgetScope scope("Dungeon/RoomGraphics");
  (void)p_open;
  if (runtime_detached_) {
    ImGui::TextDisabled("Room graphics session closed.");
    return;
  }
  // Resolve the active dungeon editor lazily when this panel is hosted through
  // the workspace window system instead of the legacy direct constructor.
  if (current_room_id_ == nullptr || rooms_ == nullptr) {
    const auto ctx = CurrentDungeonWindowContext();
    if (ctx) {
      current_room_id_ = ctx.editor->mutable_current_room_id();
      rooms_ = &ctx.editor->rooms();
      renderer_ = ctx.editor->renderer();
      assignment_callback_ = [editor = ctx.editor](int room, int slot,
                                                   int sheet) {
        return editor->EditRoomGraphicsSheet(room, slot, sheet);
      };
      usage_callback_ = [editor = ctx.editor](int roomset) {
        return editor->GetRoomGraphicsUsage(roomset);
      };
      if (!kit_index_provider_) {
        kit_index_provider_ = [editor = ctx.editor]() {
          return editor->GetGraphicsKitIndex();
        };
      }
      if (!kit_list_provider_) {
        kit_list_provider_ = [editor = ctx.editor]() {
          return editor->ListGraphicsKits();
        };
        kit_apply_callback_ = [editor = ctx.editor](int room_id,
                                                    std::string_view kit_id) {
          return editor->ApplyGraphicsKitPreview(room_id, kit_id);
        };
        kit_clear_callback_ = [editor = ctx.editor](int room_id) {
          editor->ClearGraphicsKitPreview(room_id);
        };
      }
      if (!slot_open_callback_) {
        slot_open_callback_ = [editor = ctx.editor](int sheet_id) {
          editor->OpenSheetInGraphicsEditor(sheet_id, false);
        };
      }
      if (!slot_import_callback_) {
        slot_import_callback_ = [editor = ctx.editor](int sheet_id) {
          editor->OpenSheetInGraphicsEditor(sheet_id, true);
        };
      }
    }
  }

  if (current_room_id_ == nullptr || rooms_ == nullptr) {
    ImGui::TextDisabled(tr("No room data available"));
    return;
  }

  const int active_room_id = *current_room_id_;
  if (active_room_id < 0 ||
      active_room_id >= static_cast<int>(rooms_->size())) {
    ImGui::TextDisabled(tr("Invalid room ID: %d"), active_room_id);
    return;
  }

  auto& room = (*rooms_)[active_room_id];
  if (selection_room_ != active_room_id ||
      selection_group_ != room.blockset()) {
    const bool room_changed = selection_room_ != active_room_id;
    selection_room_ = active_room_id;
    selection_group_ = room.blockset();
    show_picker_ = false;
    pending_sheet_ = -1;
    assignment_error_.clear();
    if (room_changed) {
      preview_kit_selected_.clear();
      preview_kit_status_.clear();
      preview_kit_error_ = false;
      catalog_drop_status_.clear();
      catalog_drop_error_ = false;
    }
    ClearPickerPreviews();
  }
  // Rebuild pixels and palettes together when entrance/header context changes.
  // Loading only the sheet IDs can label old pixels with the new assignment.
  room.PrepareForRender();
  RefreshSheetPreviews(room);

  if (renderer_ != nullptr) {
    gfx::Arena::Get().ProcessTextureQueue(renderer_);
  }
  auto blocks = room.blocks();
  const zelda3::GraphicsKitIndex* kit_index =
      kit_index_provider_ ? kit_index_provider_() : nullptr;
  const zelda3::RoomGraphicsSummary summary =
      kit_index ? kit_index->SummarizeRoom(room)
                : zelda3::GraphicsKitIndex::Build({}).SummarizeRoom(room);

  constexpr int kBlockWidth = 128;
  constexpr int kBlockHeight = 32;
  constexpr int kPreferredBlocksPerRow = 2;
  constexpr float kPadding = 4.0f;

  const int block_count = static_cast<int>(blocks.size());
  ImGui::Text(tr("Room %03X Graphics Blocks"), active_room_id);
  ImGui::TextDisabled(tr("Main %02X | Room %02X | Sprites %02X | Palette %02X"),
                      room.resolved_main_blockset(), room.blockset(),
                      room.spriteset(), room.palette());
  if (!summary.active_kit_ids.empty()) {
    ImGui::TextDisabled("Active kits: %s",
                        absl::StrJoin(summary.active_kit_ids, ", ").c_str());
  }
  auto& asset_manager = zelda3::CustomObjectManager::Get();
  const auto patterns = asset_manager.GetTilePatterns();
  if (!patterns.ok()) {
    ImGui::TextWrapped("%s", patterns.status().ToString().c_str());
  } else if (*patterns) {
    ImGui::TextWrapped("%s", tr("Standard object patterns: source file"));
    ImGui::TextWrapped("%s", (*patterns)->source_path.c_str());
    ImGui::TextDisabled(tr("%zu tile words; ROM bytes unchanged"),
                        (*patterns)->words.size());
  }
  if (!patterns.ok() || *patterns) {
    if (gui::AutoSmallButton(tr("Reload Pattern Source"))) {
      asset_manager.ReloadAll();
    }
  }
  ImGui::Checkbox(tr("Source Trace"), &show_source_trace_);
  ImGui::SameLine();
  DrawRoomGraphicsScaleControl(&sheet_scale_mode_);
  if (kit_list_provider_) {
    const auto kits = kit_list_provider_();
    if (!kits.empty()) {
      const char* combo_preview = preview_kit_selected_.empty()
                                      ? "None (Room default)"
                                      : preview_kit_selected_.c_str();
      ImGui::AlignTextToFramePadding();
      ImGui::TextDisabled("%s", tr("Try Kit"));
      ImGui::SameLine();
      ImGui::SetNextItemWidth(std::max(ImGui::GetFontSize() * 9.2f,
                                       ImGui::GetContentRegionAvail().x));
      if (ImGui::BeginCombo("##TryRoomKit", combo_preview)) {
        if (ImGui::Selectable("None (Room default)",
                              preview_kit_selected_.empty())) {
          preview_kit_selected_.clear();
          preview_kit_status_.clear();
          preview_kit_error_ = false;
          if (kit_clear_callback_) {
            kit_clear_callback_(room.id());
          }
        }
        gui::AutoRegisterLastItem("selectable", "None (Room default)");
        for (const auto& kit_id : kits) {
          if (ImGui::Selectable(kit_id.c_str(),
                                preview_kit_selected_ == kit_id)) {
            preview_kit_selected_ = kit_id;
            if (kit_apply_callback_) {
              const auto st = kit_apply_callback_(room.id(), kit_id);
              preview_kit_error_ = !st.ok();
              preview_kit_status_ =
                  st.ok() ? absl::StrFormat("Preview only: %s (ROM unchanged)",
                                            kit_id)
                          : std::string(st.message());
            }
          }
          gui::AutoRegisterLastItem("selectable", kit_id);
        }
        ImGui::EndCombo();
      }
      gui::AutoRegisterLastItem("combo", "Try Kit");
      if (!preview_kit_status_.empty()) {
        if (preview_kit_error_) {
          ImGui::TextColored(gui::GetErrorVec4(), "%s",
                             preview_kit_status_.c_str());
        } else {
          ImGui::TextDisabled("%s", preview_kit_status_.c_str());
        }
      }
    }
  }
  ImGui::Separator();
  const float available_width = ImGui::GetContentRegionAvail().x;

  const gui::AdaptiveSheetGridLayout sheet_layout =
      gui::ResolveAdaptiveSheetGridLayout(
          available_width, kBlockWidth, kBlockHeight, block_count,
          kPreferredBlocksPerRow, sheet_scale_mode_, 0.35f, 4.0f, kPadding,
          kPadding * 2.0f);
  const float footer_row_height = ImGui::GetFrameHeightWithSpacing() + 2.0f;
  const ImVec2 canvas_size(
      std::max(available_width, sheet_layout.content_width + kPadding * 2.0f),
      sheet_layout.content_height + kPadding * 2.0f +
          ((block_count + sheet_layout.columns - 1) / sheet_layout.columns) *
              footer_row_height);

  gui::CanvasFrameOptions frame_opts;
  frame_opts.canvas_size = canvas_size;
  frame_opts.draw_grid = false;
  frame_opts.draw_overlay = false;
  frame_opts.draw_context_menu = false;
  frame_opts.render_popups = false;

  // The canvas backdrop must yield hit testing to the slot buttons below.
  ImGui::SetNextItemAllowOverlap();
  auto rt = gui::BeginCanvas(room_gfx_canvas_, frame_opts);

  const float grid_width = sheet_layout.content_width + kPadding * 2.0f;
  const float x_offset = std::max(0.0f, (canvas_size.x - grid_width) * 0.5f);
  ImDrawList* draw_list = ImGui::GetWindowDrawList();
  const auto ctx = CurrentDungeonWindowContext();
  for (int i = 0; i < block_count; ++i) {
    const uint8_t block_id = blocks[static_cast<size_t>(i)];
    const int row = i / sheet_layout.columns;
    const int col = i % sheet_layout.columns;
    const ImVec2 local_pos(
        x_offset + kPadding + col * (sheet_layout.item_width + kPadding),
        kPadding +
            row * (sheet_layout.item_height + kPadding + footer_row_height));

    if (i < static_cast<int>(sheet_previews_.size()) &&
        sheet_previews_[static_cast<size_t>(i)].texture() != 0) {
      gui::BitmapPreviewOptions preview_opts;
      preview_opts.dest_pos = local_pos;
      preview_opts.dest_size =
          ImVec2(sheet_layout.item_width, sheet_layout.item_height);
      preview_opts.draw_context_menu = false;
      preview_opts.draw_grid = false;
      preview_opts.draw_overlay = false;
      preview_opts.render_popups = false;
      preview_opts.ensure_texture = true;
      gui::DrawBitmapPreview(rt, sheet_previews_[static_cast<size_t>(i)],
                             preview_opts);
    } else {
      const ImVec2 zero = room_gfx_canvas_.zero_point();
      const float scale = room_gfx_canvas_.global_scale();
      const ImVec2 screen_pos(zero.x + local_pos.x, zero.y + local_pos.y);
      const ImVec2 screen_end(screen_pos.x + sheet_layout.item_width * scale,
                              screen_pos.y + sheet_layout.item_height * scale);
      draw_list->AddRect(screen_pos, screen_end,
                         ImGui::GetColorU32(gui::GetOutlineVec4()));
      draw_list->AddText(ImVec2(screen_pos.x + 6.0f, screen_pos.y + 6.0f),
                         ImGui::GetColorU32(gui::GetTextSecondaryVec4()),
                         block_id == 0 ? "Empty" : "Missing");
    }
    const auto zero = room_gfx_canvas_.zero_point();
    const ImVec2 start(zero.x + local_pos.x, zero.y + local_pos.y);
    const ImVec2 end(start.x + sheet_layout.item_width,
                     start.y + sheet_layout.item_height);
    const auto saved_cursor = ImGui::GetCursorScreenPos();
    ImGui::SetCursorScreenPos(start);
    {
      gui::IdScope slot_scope(i);
      if (ImGui::InvisibleButton(
              "##RoomSheetSlot",
              ImVec2(sheet_layout.item_width, sheet_layout.item_height),
              ImGuiButtonFlags_EnableNav)) {
        selected_slot_ = i;
        show_picker_ = false;
        assignment_error_.clear();
      }
      if (ImGui::IsItemHovered() &&
          ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
        selected_slot_ = i;
        OpenRoomSlotInGraphics(ctx.editor, room, i, block_id,
                               slot_open_callback_);
      }
      gui::AutoRegisterLastItem("button", absl::StrFormat("Slot %02d", i));
      if (i < 8 && ImGui::BeginDragDropTarget()) {
        draw_list->AddRect(
            start, end, ImGui::GetColorU32(gui::GetSuccessVec4()), 0.0f, 2.0f);
        if (const ImGuiPayload* payload =
                ImGui::AcceptDragDropPayload(gui::kDragPayloadCatalogArt);
            payload &&
            payload->DataSize == sizeof(gui::CatalogArtDragPayload)) {
          const auto& art_payload =
              *static_cast<const gui::CatalogArtDragPayload*>(payload->Data);
          ApplyCatalogArtDropToSlot(room, i, art_payload, summary);
        }
        ImGui::EndDragDropTarget();
      }
      if (i == selected_slot_)
        draw_list->AddRect(start, end, ImGui::GetColorU32(ImGuiCol_NavCursor),
                           0.0f, 2.0f);
      if (i < static_cast<int>(summary.slots.size())) {
        const auto& slot_info = summary.slots[static_cast<size_t>(i)];
        const char* src_tag =
            slot_info.source == zelda3::RoomGraphicsSlotSource::kOverride
                ? " OVR"
            : slot_info.source == zelda3::RoomGraphicsSlotSource::kKit ? " KIT"
            : slot_info.source ==
                    zelda3::RoomGraphicsSlotSource::kAlternateStyle
                ? " STY"
                : "";
        const auto badge = absl::StrFormat("%dbpp%s", slot_info.bpp, src_tag);
        const ImVec2 badge_sz = ImGui::CalcTextSize(badge.c_str());
        if (badge_sz.x + 8.0f <= sheet_layout.item_width) {
          const ImVec2 b_min(end.x - badge_sz.x - 6.0f, start.y + 2.0f);
          const ImVec2 b_max(end.x - 2.0f, start.y + badge_sz.y + 4.0f);
          ImVec4 bg_col = gui::GetSurfaceVec4();
          bg_col.w = 0.78f;
          draw_list->AddRectFilled(b_min, b_max, ImGui::GetColorU32(bg_col),
                                   2.0f);
          draw_list->AddText(ImVec2(b_min.x + 3.0f, b_min.y + 1.0f),
                             ImGui::GetColorU32(ImGuiCol_Text), badge.c_str());
        }
      }
      const char* role = i < 3    ? "Main"
                         : i < 7  ? "Room"
                         : i == 7 ? "Main/anim"
                         : i < 12 ? "Fixed sprite"
                                  : "Spriteset";
      const std::string full_edit_label =
          absl::StrFormat(ICON_MD_EDIT " Edit Sheet $%02X", block_id);
      const std::string short_edit_label =
          absl::StrFormat(ICON_MD_EDIT " $%02X", block_id);
      const float frame_pad_x = ImGui::GetStyle().FramePadding.x * 2.0f;
      const float full_btn_w =
          ImGui::CalcTextSize(full_edit_label.c_str()).x + frame_pad_x;
      const float short_btn_w =
          ImGui::CalcTextSize(short_edit_label.c_str()).x + frame_pad_x;
      const std::string label =
          absl::StrFormat("%02d %s / %02X", i, role, block_id);
      const float label_w = ImGui::CalcTextSize(label.c_str()).x;
      const bool use_full_btn =
          label_w + full_btn_w + 8.0f <= sheet_layout.item_width;
      const std::string& btn_text =
          use_full_btn ? full_edit_label : short_edit_label;
      const float btn_w = use_full_btn ? full_btn_w : short_btn_w;
      const float text_max_x = std::max(start.x, end.x - btn_w - 4.0f);
      draw_list->PushClipRect(ImVec2(start.x, end.y),
                              ImVec2(text_max_x, end.y + footer_row_height),
                              true);
      draw_list->AddText(ImVec2(start.x, end.y + 3.0f),
                         ImGui::GetColorU32(ImGuiCol_Text), label.c_str());
      draw_list->PopClipRect();

      const bool can_edit_slot =
          block_id != 0xFF && (ctx.editor != nullptr || slot_open_callback_);
      if (can_edit_slot) {
        ImGui::SetCursorScreenPos(ImVec2(end.x - btn_w, end.y + 1.0f));
        gui::DisabledScope disabled(block_id == 0xFF);
        const std::string edit_btn_id =
            absl::StrFormat("%s##SlotEditBtn_%d", btn_text, i);
        if (ImGui::SmallButton(edit_btn_id.c_str())) {
          selected_slot_ = i;
          OpenRoomSlotInGraphics(ctx.editor, room, i, block_id,
                                 slot_open_callback_);
        }
        gui::AutoRegisterLastItem("button",
                                  absl::StrFormat("Edit Sheet %02X", block_id));
        if (ImGui::IsItemHovered()) {
          const std::string tip =
              absl::StrFormat("Edit Sheet $%02X (%s) %s %03X %s", block_id,
                              role, tr("in Graphics Editor with Room"),
                              room.id(), tr("palette & live preview"));
          ImGui::SetTooltip("%s", tip.c_str());
        }
      }
    }
    ImGui::SetCursorScreenPos(saved_cursor);
  }

  gui::EndCanvas(room_gfx_canvas_, rt, frame_opts);
  DrawAssignmentControls(room, summary);

  if (show_source_trace_ &&
      ImGui::CollapsingHeader(ICON_MD_BUG_REPORT " Source Trace",
                              ImGuiTreeNodeFlags_DefaultOpen)) {
    ImGui::TextDisabled(tr(
        "Source: Room::get_gfx_buffer() -> preview bitmap -> queued texture"));
    ImGui::TextDisabled(tr("Room buffer bytes: %zu"),
                        room.get_gfx_buffer().size());
    ImGui::Separator();
    for (int i = 0;
         i < std::min(block_count,
                      static_cast<int>(sheet_preview_metadata_.size()));
         ++i) {
      const auto& meta = sheet_preview_metadata_[static_cast<size_t>(i)];
      const uintptr_t texture_value = reinterpret_cast<uintptr_t>(
          sheet_previews_[static_cast<size_t>(i)].texture());
      gui::IdScope trace_scope(i);
      ImGui::Text(
          tr("Slot %02d | Block %02X | Buf +0x%04zX | %dx%d | nz=%d | pal=%d | "
             "active=%d surf=%d tex=%d (0x%zx)"),
          i, meta.block_id, meta.source_offset, meta.width, meta.height,
          meta.nonzero_pixels, meta.palette_colors, meta.bitmap_active,
          meta.has_surface, meta.has_texture, texture_value);
    }
  }
}

}  // namespace editor
}  // namespace yaze
