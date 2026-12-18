#include "paletteset_editor_panel.h"
#include "util/i18n/tr.h"

#include <algorithm>
#include <memory>
#include <unordered_set>

#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "app/gfx/resource/arena.h"
#include "app/gfx/types/snes_palette.h"
#include "app/gfx/types/snes_palette_layout.h"
#include "app/gui/core/color.h"
#include "app/gui/core/font_roles.h"
#include "app/gui/core/icons.h"
#include "app/gui/core/input.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/theme_manager.h"
#include "app/gui/core/ui_config.h"
#include "app/gui/core/ui_helpers.h"
#include "app/gui/widgets/empty_state.h"
#include "app/gui/widgets/themed_widgets.h"
#include "imgui/imgui.h"
#include "util/macro.h"

namespace yaze {
namespace editor {

using ImGui::BeginChild;
using ImGui::BeginGroup;
using ImGui::BeginTable;
using ImGui::EndChild;
using ImGui::EndGroup;
using ImGui::EndTable;
using ImGui::SameLine;
using ImGui::Selectable;
using ImGui::Separator;
using ImGui::SetNextItemWidth;
using ImGui::TableHeadersRow;
using ImGui::TableNextColumn;
using ImGui::TableNextRow;
using ImGui::TableSetupColumn;
using ImGui::Text;

namespace {

constexpr int kDungeonPalettesetCount =
    0x29;  // 0x00..0x28; 0x29..0x47 overlap OW
constexpr int kLegacyOverworldAuxCount =
    20;  // 0x00..0x13 vanilla; 0x14+ extended

gfx::palette_group_internal::OverworldPaletteLayout ActiveOverworldLayout(
    const zelda3::GameData& data) {
  return data.overworld_palette_layout.value_or(
      gfx::palette_group_internal::OverworldPaletteLayout::Legacy());
}

gfx::PaletteGroup* LookupOverworldGroup(zelda3::GameData& data,
                                        const std::string& group_name) {
  if (group_name == "ow_aux") {
    return &data.palette_groups.overworld_aux;
  }
  if (group_name == "ow_animated") {
    return &data.palette_groups.overworld_animated;
  }
  if (group_name == "ow_main") {
    return &data.palette_groups.overworld_main;
  }
  return nullptr;
}

class LambdaUndoAction final : public UndoAction {
 public:
  LambdaUndoAction(std::string description,
                   std::function<absl::Status()> undo_fn,
                   std::function<absl::Status()> redo_fn)
      : description_(std::move(description)),
        undo_fn_(std::move(undo_fn)),
        redo_fn_(std::move(redo_fn)) {}

  absl::Status Undo() override { return undo_fn_(); }
  absl::Status Redo() override { return redo_fn_(); }
  std::string Description() const override { return description_; }
  size_t MemoryUsage() const override {
    return sizeof(*this) + description_.size();
  }

 private:
  std::string description_;
  std::function<absl::Status()> undo_fn_;
  std::function<absl::Status()> redo_fn_;
};

}  // namespace

absl::StatusOr<int> PalettesetEditorPanel::ResolveDungeonMainPaletteIndex(
    const Rom& rom, const zelda3::GameData& data, uint8_t paletteset_id) {
  if (paletteset_id >= zelda3::kNumPalettesets) {
    return absl::OutOfRangeError(absl::StrFormat(
        "Dungeon paletteset 0x%02X out of range", paletteset_id));
  }
  const uint8_t byte_offset = data.paletteset_ids[paletteset_id][0];
  const uint32_t ptr_pc = zelda3::kDungeonPalettePointerTable + byte_offset;
  if (ptr_pc + 1 >= rom.size()) {
    return absl::OutOfRangeError(absl::StrFormat(
        "Dungeon palette pointer table PC 0x%06X out of ROM bounds", ptr_pc));
  }
  ASSIGN_OR_RETURN(const uint16_t word, rom.ReadWord(ptr_pc));
  const int index = static_cast<int>(word) / zelda3::kDungeonPaletteBytes;
  const int max_count =
      static_cast<int>(data.palette_groups.dungeon_main.size());
  if (max_count > 0 && (index < 0 || index >= max_count)) {
    return absl::OutOfRangeError(
        absl::StrFormat("Resolved dungeon_main index %d (word 0x%04X / %d) out "
                        "of range [0..%d)",
                        index, word, zelda3::kDungeonPaletteBytes, max_count));
  }
  return index;
}

uint32_t PalettesetEditorPanel::LegacyOverworldPaletteSetTablePc(
    const zelda3::GameData& data) {
  const auto it = zelda3::kVersionConstantsMap.find(data.version);
  if (it != zelda3::kVersionConstantsMap.end() &&
      it->second.kOverworldMapPaletteGroup != 0) {
    return it->second.kOverworldMapPaletteGroup;
  }
  return ::zelda3_us_pointers.kOverworldMapPaletteGroup;
}

absl::StatusOr<std::array<uint8_t, 4>>
PalettesetEditorPanel::ReadOverworldPaletteSet(const Rom& rom,
                                               const zelda3::GameData& data,
                                               int set_index) {
  const auto layout = ActiveOverworldLayout(data);
  const uint32_t legacy_pc = LegacyOverworldPaletteSetTablePc(data);
  ASSIGN_OR_RETURN(const uint32_t pc, layout.ResolvePaletteSetAddress(
                                          set_index, legacy_pc, rom.size()));
  if (pc + 4 > rom.size()) {
    return absl::OutOfRangeError(absl::StrFormat(
        "Overworld PaletteSet 0x%02X PC 0x%06X out of ROM bounds", set_index,
        pc));
  }
  std::array<uint8_t, 4> bytes{};
  for (int i = 0; i < 4; ++i) {
    ASSIGN_OR_RETURN(bytes[i], rom.ReadByte(pc + i));
  }
  return bytes;
}

absl::Status PalettesetEditorPanel::WriteDungeonPalettesetByte(
    uint8_t paletteset_id, int slot, uint8_t value) {
  if (!rom_ || !rom_->is_loaded() || !game_data_) {
    return absl::FailedPreconditionError("ROM or GameData is not loaded");
  }
  if (paletteset_id >= zelda3::kNumPalettesets || slot < 0 || slot >= 4) {
    return absl::OutOfRangeError(
        "Dungeon paletteset index or slot out of range");
  }
  const uint8_t old_val = game_data_->paletteset_ids[paletteset_id][slot];
  if (old_val == value) {
    return absl::OkStatus();
  }
  auto apply = [this, paletteset_id, slot](uint8_t v) -> absl::Status {
    const uint32_t pc = zelda3::kPalettesetIdsAddress +
                        static_cast<uint32_t>(paletteset_id) * 4 +
                        static_cast<uint32_t>(slot);
    if (pc < rom_->size()) {
      RETURN_IF_ERROR(rom_->WriteByte(pc, v));
    }
    game_data_->paletteset_ids[paletteset_id][slot] = v;
    rom_->set_dirty(true);
    NotifyPaletteChanged("dungeon_main", paletteset_id);
    return absl::OkStatus();
  };
  RETURN_IF_ERROR(apply(value));
  if (undo_manager_) {
    undo_manager_->Push(std::make_unique<LambdaUndoAction>(
        absl::StrFormat("Edit Dungeon Paletteset $%02X[%d] -> $%02X",
                        paletteset_id, slot, value),
        [apply, old_val]() { return apply(old_val); },
        [apply, value]() { return apply(value); }));
  }
  return absl::OkStatus();
}

absl::Status PalettesetEditorPanel::WriteOverworldPaletteSetByte(
    int set_index, int slot, uint8_t value) {
  if (!rom_ || !rom_->is_loaded() || !game_data_) {
    return absl::FailedPreconditionError("ROM or GameData is not loaded");
  }
  if (slot < 0 || slot >= 4) {
    return absl::OutOfRangeError("Overworld PaletteSet slot out of range");
  }
  const auto layout = ActiveOverworldLayout(*game_data_);
  const uint32_t legacy_pc = LegacyOverworldPaletteSetTablePc(*game_data_);
  ASSIGN_OR_RETURN(const uint32_t pc, layout.ResolvePaletteSetAddress(
                                          set_index, legacy_pc, rom_->size()));
  ASSIGN_OR_RETURN(const uint8_t old_val, rom_->ReadByte(pc + slot));
  if (old_val == value) {
    return absl::OkStatus();
  }
  auto apply = [this, pc, set_index, slot](uint8_t v) -> absl::Status {
    RETURN_IF_ERROR(rom_->WriteByte(pc + slot, v));
    if (set_index >= 0 &&
        set_index < gfx::palette_group_internal::OverworldPaletteLayout::
                        kLegacyPaletteSetCount &&
        (kDungeonPalettesetCount + set_index) <
            static_cast<int>(zelda3::kNumPalettesets)) {
      game_data_->paletteset_ids[kDungeonPalettesetCount + set_index][slot] = v;
    }
    rom_->set_dirty(true);
    NotifyPaletteChanged("ow_aux", v);
    return absl::OkStatus();
  };
  RETURN_IF_ERROR(apply(value));
  if (undo_manager_) {
    undo_manager_->Push(std::make_unique<LambdaUndoAction>(
        absl::StrFormat("Edit OW PaletteSet $%02X[%d] -> $%02X", set_index,
                        slot, value),
        [apply, old_val]() { return apply(old_val); },
        [apply, value]() { return apply(value); }));
  }
  return absl::OkStatus();
}

absl::Status PalettesetEditorPanel::SetOverworldPaletteColor(
    const std::string& group_name, int palette_idx, int color_idx,
    const gfx::SnesColor& new_color) {
  if (!rom_ || !rom_->is_loaded() || !game_data_) {
    return absl::FailedPreconditionError("ROM or GameData is not loaded");
  }
  auto* group = LookupOverworldGroup(*game_data_, group_name);
  if (group == nullptr) {
    return absl::InvalidArgumentError(
        absl::StrFormat("Unsupported overworld palette group: %s", group_name));
  }
  auto* palette = group->mutable_palette(palette_idx);
  if (palette == nullptr || color_idx < 0 ||
      static_cast<size_t>(color_idx) >= palette->size()) {
    return absl::OutOfRangeError(
        "Overworld palette or color index out of range");
  }
  const auto layout = ActiveOverworldLayout(*game_data_);
  ASSIGN_OR_RETURN(
      const uint32_t pc,
      gfx::palette_group_internal::ResolvePaletteColorAddress(
          layout, group_name, palette_idx, color_idx, rom_->size()));
  const gfx::SnesColor old_color = (*palette)[color_idx];
  if (old_color.snes() == new_color.snes()) {
    return absl::OkStatus();
  }
  auto apply = [this, group_name, palette_idx, color_idx,
                pc](const gfx::SnesColor& c) -> absl::Status {
    auto* grp = LookupOverworldGroup(*game_data_, group_name);
    if (!grp) {
      return absl::FailedPreconditionError("Palette group unavailable");
    }
    auto* pal = grp->mutable_palette(palette_idx);
    if (!pal || static_cast<size_t>(color_idx) >= pal->size()) {
      return absl::OutOfRangeError("Palette color unavailable");
    }
    RETURN_IF_ERROR(rom_->WriteWord(pc, c.snes()));
    (*pal)[color_idx] = c;
    (*pal)[color_idx].set_modified(true);
    rom_->set_dirty(true);
    NotifyPaletteChanged(group_name, palette_idx);
    return absl::OkStatus();
  };
  RETURN_IF_ERROR(apply(new_color));
  if (undo_manager_) {
    undo_manager_->Push(std::make_unique<LambdaUndoAction>(
        absl::StrFormat("Edit %s[$%02X][%d] -> $%04X", group_name, palette_idx,
                        color_idx, new_color.snes()),
        [apply, old_color]() { return apply(old_color); },
        [apply, new_color]() { return apply(new_color); }));
  }
  return absl::OkStatus();
}

std::vector<int> PalettesetEditorPanel::FindOverworldPaletteSetsUsingAux(
    int aux_index) const {
  std::vector<int> users;
  if (!rom_ || !rom_->is_loaded() || !game_data_ || aux_index < 0) {
    return users;
  }
  const auto layout = ActiveOverworldLayout(*game_data_);
  const int count = layout.PaletteSetCount();
  for (int i = 0; i < count; ++i) {
    auto entry = ReadOverworldPaletteSet(*rom_, *game_data_, i);
    if (!entry.ok()) {
      continue;
    }
    if ((*entry)[0] == aux_index || (*entry)[1] == aux_index) {
      users.push_back(i);
    }
  }
  return users;
}

std::optional<int> PalettesetEditorPanel::FindFreeOverworldAuxSlot(
    int exclude_slot) const {
  if (!rom_ || !rom_->is_loaded() || !game_data_) {
    return std::nullopt;
  }
  const auto layout = ActiveOverworldLayout(*game_data_);
  const int total_aux =
      static_cast<int>(game_data_->palette_groups.overworld_aux.size());
  if (total_aux <= 0) {
    return std::nullopt;
  }
  std::unordered_set<int> used;
  const int set_count = layout.PaletteSetCount();
  for (int i = 0; i < set_count; ++i) {
    auto entry = ReadOverworldPaletteSet(*rom_, *game_data_, i);
    if (entry.ok()) {
      used.insert((*entry)[0]);
      used.insert((*entry)[1]);
    }
  }
  // Prefer extended aux slots (>= 0x14 / 20) so vanilla slots stay untouched.
  for (int slot = kLegacyOverworldAuxCount; slot < total_aux; ++slot) {
    if (slot == exclude_slot || used.contains(slot)) {
      continue;
    }
    if (layout
            .Resolve(
                gfx::palette_group_internal::OverworldPaletteKind::kAuxiliary,
                slot, rom_->size())
            .ok()) {
      return slot;
    }
  }
  // Fallback to any unreferenced legacy slot.
  for (int slot = 0; slot < std::min(kLegacyOverworldAuxCount, total_aux);
       ++slot) {
    if (slot == exclude_slot || used.contains(slot)) {
      continue;
    }
    if (layout
            .Resolve(
                gfx::palette_group_internal::OverworldPaletteKind::kAuxiliary,
                slot, rom_->size())
            .ok()) {
      return slot;
    }
  }
  return std::nullopt;
}

absl::StatusOr<int> PalettesetEditorPanel::CloneOverworldAuxToFreeSlot(
    int set_index, int aux_slot_0_or_1) {
  if (!rom_ || !rom_->is_loaded() || !game_data_) {
    return absl::FailedPreconditionError("ROM or GameData is not loaded");
  }
  if (aux_slot_0_or_1 != 0 && aux_slot_0_or_1 != 1) {
    return absl::InvalidArgumentError("aux_slot must be 0 (Aux1) or 1 (Aux2)");
  }
  ASSIGN_OR_RETURN(const auto entry,
                   ReadOverworldPaletteSet(*rom_, *game_data_, set_index));
  const int src_aux = entry[aux_slot_0_or_1];
  const auto* src_pal =
      game_data_->palette_groups.overworld_aux.mutable_palette(src_aux);
  if (src_pal == nullptr || src_pal->empty()) {
    return absl::OutOfRangeError(
        absl::StrFormat("Source overworld_aux $%02X is out of range", src_aux));
  }
  const auto free_slot = FindFreeOverworldAuxSlot(src_aux);
  if (!free_slot.has_value()) {
    return absl::ResourceExhaustedError(
        "No free overworld_aux slot available to clone into");
  }
  const int dst_aux = *free_slot;
  auto* dst_pal =
      game_data_->palette_groups.overworld_aux.mutable_palette(dst_aux);
  if (dst_pal == nullptr || dst_pal->size() != src_pal->size()) {
    return absl::FailedPreconditionError(absl::StrFormat(
        "Destination overworld_aux $%02X has incompatible size", dst_aux));
  }

  const auto layout = ActiveOverworldLayout(*game_data_);
  const uint32_t legacy_pc = LegacyOverworldPaletteSetTablePc(*game_data_);
  ASSIGN_OR_RETURN(
      const uint32_t set_pc,
      layout.ResolvePaletteSetAddress(set_index, legacy_pc, rom_->size()));
  std::vector<uint32_t> color_pcs;
  color_pcs.reserve(src_pal->size());
  for (size_t c = 0; c < src_pal->size(); ++c) {
    ASSIGN_OR_RETURN(
        const uint32_t pc,
        gfx::palette_group_internal::ResolvePaletteColorAddress(
            layout, "ow_aux", dst_aux, static_cast<int>(c), rom_->size()));
    color_pcs.push_back(pc);
  }

  const gfx::SnesPalette old_dst_pal = *dst_pal;
  const gfx::SnesPalette new_dst_pal = *src_pal;
  const uint8_t old_set_val = entry[aux_slot_0_or_1];
  const uint8_t new_set_val = static_cast<uint8_t>(dst_aux);

  auto apply_state = [this, dst_aux, set_index, aux_slot_0_or_1, set_pc,
                      color_pcs](const gfx::SnesPalette& pal_data,
                                 uint8_t set_val) -> absl::Status {
    auto* target =
        game_data_->palette_groups.overworld_aux.mutable_palette(dst_aux);
    if (!target || target->size() != pal_data.size()) {
      return absl::FailedPreconditionError("Destination ow_aux unavailable");
    }
    for (size_t c = 0; c < pal_data.size(); ++c) {
      RETURN_IF_ERROR(rom_->WriteWord(color_pcs[c], pal_data[c].snes()));
      (*target)[c] = pal_data[c];
      (*target)[c].set_modified(true);
    }
    RETURN_IF_ERROR(rom_->WriteByte(set_pc + aux_slot_0_or_1, set_val));
    if (set_index >= 0 &&
        set_index < gfx::palette_group_internal::OverworldPaletteLayout::
                        kLegacyPaletteSetCount &&
        (kDungeonPalettesetCount + set_index) <
            static_cast<int>(zelda3::kNumPalettesets)) {
      game_data_->paletteset_ids[kDungeonPalettesetCount + set_index]
                                [aux_slot_0_or_1] = set_val;
    }
    rom_->set_dirty(true);
    NotifyPaletteChanged("ow_aux", dst_aux);
    return absl::OkStatus();
  };

  RETURN_IF_ERROR(apply_state(new_dst_pal, new_set_val));
  if (undo_manager_) {
    undo_manager_->Push(std::make_unique<LambdaUndoAction>(
        absl::StrFormat("Clone ow_aux $%02X -> free $%02X (OW Set $%02X)",
                        src_aux, dst_aux, set_index),
        [apply_state, old_dst_pal, old_set_val]() {
          return apply_state(old_dst_pal, old_set_val);
        },
        [apply_state, new_dst_pal, new_set_val]() {
          return apply_state(new_dst_pal, new_set_val);
        }));
  }
  return dst_aux;
}

void PalettesetEditorPanel::NotifyPaletteChanged(const std::string& group_name,
                                                 int palette_idx) {
  gfx::Arena::Get().NotifyPaletteModified(group_name, palette_idx);
  if (on_palette_changed_) {
    on_palette_changed_();
  }
}

absl::Status PalettesetEditorPanel::Update() {
  if (!rom() || !rom()->is_loaded() || !game_data()) {
    gui::DrawEmptyState(gui::EmptyNoRom(/*compact=*/true));
    return absl::OkStatus();
  }

  Text(ICON_MD_PALETTE " Paletteset Editor");
  SameLine();
  ImGui::Checkbox(tr("Show All Colors"), &show_all_colors_);
  if (ImGui::IsItemHovered()) {
    ImGui::SetTooltip(tr("Show full palette rows instead of first 8 swatches"));
  }
  if (undo_manager_ != nullptr) {
    SameLine();
    {
      gui::DisabledScope disabled(!undo_manager_->CanUndo());
      if (ImGui::SmallButton(ICON_MD_UNDO " Undo##PalettesetUndo")) {
        const auto s = undo_manager_->Undo();
        status_is_error_ = !s.ok();
        status_banner_ =
            s.ok() ? "Undid palette edit" : std::string(s.message());
      }
      if (undo_manager_->CanUndo() && ImGui::IsItemHovered()) {
        ImGui::SetTooltip("Undo: %s",
                          undo_manager_->GetUndoDescription().c_str());
      }
    }
    SameLine();
    {
      gui::DisabledScope disabled(!undo_manager_->CanRedo());
      if (ImGui::SmallButton(ICON_MD_REDO " Redo##PalettesetRedo")) {
        const auto s = undo_manager_->Redo();
        status_is_error_ = !s.ok();
        status_banner_ =
            s.ok() ? "Redid palette edit" : std::string(s.message());
      }
      if (undo_manager_->CanRedo() && ImGui::IsItemHovered()) {
        ImGui::SetTooltip("Redo: %s",
                          undo_manager_->GetRedoDescription().c_str());
      }
    }
  }

  if (!status_banner_.empty()) {
    gui::ThemedTextF(status_is_error_ ? gui::SemanticColor::Error
                                      : gui::SemanticColor::Success,
                     "%s", status_banner_.c_str());
    SameLine();
    if (ImGui::SmallButton(tr("Dismiss##DismissPalSetMsg"))) {
      status_banner_.clear();
      status_is_error_ = false;
    }
  }

  Separator();

  if (ImGui::BeginTabBar("##PalettesetModeTabs")) {
    ImGuiTabItemFlags dungeon_flags = ImGuiTabItemFlags_None;
    ImGuiTabItemFlags ow_flags = ImGuiTabItemFlags_None;
    if (requested_mode_.has_value()) {
      if (*requested_mode_ == Mode::kDungeon) {
        dungeon_flags |= ImGuiTabItemFlags_SetSelected;
      } else {
        ow_flags |= ImGuiTabItemFlags_SetSelected;
      }
      requested_mode_.reset();
    }

    if (ImGui::BeginTabItem(ICON_MD_CASTLE
                            " Dungeon Palettesets (0x00-0x28)##DungeonTab",
                            nullptr, dungeon_flags)) {
      mode_ = Mode::kDungeon;
      DrawDungeonTab();
      ImGui::EndTabItem();
    }

    const auto layout = ActiveOverworldLayout(*game_data_);
    const std::string ow_tab_label = absl::StrFormat(
        ICON_MD_TERRAIN " Overworld PaletteSets & Aux (0x00-0x%02X)##OwTab",
        std::max(0, layout.MaxPaletteSetSelector()));
    if (ImGui::BeginTabItem(ow_tab_label.c_str(), nullptr, ow_flags)) {
      mode_ = Mode::kOverworld;
      DrawOverworldTab();
      ImGui::EndTabItem();
    }

    ImGui::EndTabBar();
  }

  return absl::OkStatus();
}

void PalettesetEditorPanel::DrawDungeonTab() {
  if (BeginTable("##PalettesetLayout", 2,
                 ImGuiTableFlags_Borders | ImGuiTableFlags_Resizable)) {
    TableSetupColumn("Palettesets", ImGuiTableColumnFlags_WidthFixed,
                     gui::ScaledPx(180));
    TableSetupColumn("Editor", ImGuiTableColumnFlags_WidthStretch);
    TableHeadersRow();
    TableNextRow();

    TableNextColumn();
    DrawPalettesetList();

    TableNextColumn();
    DrawPalettesetEditor();

    EndTable();
  }
}

void PalettesetEditorPanel::DrawPalettesetList() {
  if (BeginChild("##PalettesetListChild", ImVec2(0, 420))) {
    gui::ScopedTabularFont tabular;
    ImGuiListClipper clipper;
    clipper.Begin(kDungeonPalettesetCount);
    while (clipper.Step()) {
      for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; ++row) {
        const auto idx = static_cast<uint8_t>(row);
        gui::IdScope paletteset_scope(row);
        const auto resolved =
            ResolveDungeonMainPaletteIndex(*rom_, *game_data_, idx);
        const std::string label =
            resolved.ok()
                ? absl::StrFormat("0x%02X  (Main #%02d)", idx, *resolved)
                : absl::StrFormat("0x%02X", idx);
        const bool is_selected = (selected_paletteset_ == idx);
        if (Selectable(label.c_str(), is_selected)) {
          selected_paletteset_ = idx;
        }
      }
    }
  }
  EndChild();
}

void PalettesetEditorPanel::DrawPalettesetEditor() {
  if (selected_paletteset_ >= 72) {
    selected_paletteset_ = 71;
  }

  std::string paletteset_label =
      absl::StrFormat("Dungeon Paletteset 0x%02X", selected_paletteset_);
  {
    gui::ScopedTabularFont tabular;
    Text("%s", paletteset_label.c_str());
  }
  if (selected_paletteset_ >= kDungeonPalettesetCount) {
    gui::ThemedTextF(
        gui::SemanticColor::Warning,
        tr("Note: raw ID 0x%02X overlaps Overworld PaletteSet 0x%02X — edit in "
           "the Overworld tab."),
        selected_paletteset_, selected_paletteset_ - kDungeonPalettesetCount);
  }

  rom()->resource_label()->SelectableLabelWithNameEdit(
      false, "paletteset", std::to_string(selected_paletteset_),
      paletteset_label);

  Separator();

  auto paletteset_ids = game_data()->paletteset_ids[selected_paletteset_];

  // Dungeon Main Palette (two-level lookup via kDungeonPalettePointerTable)
  BeginGroup();
  Text(ICON_MD_LANDSCAPE " Dungeon Main Palette");
  {
    gui::ScopedTabularFont tabular;
    uint8_t offset_byte = paletteset_ids[0];
    SetNextItemWidth(gui::ScaledPx(80.f));
    if (gui::InputHexByte("##DungeonMainOffset", &offset_byte)) {
      const auto s =
          WriteDungeonPalettesetByte(selected_paletteset_, 0, offset_byte);
      if (!s.ok()) {
        status_banner_ = std::string(s.message());
        status_is_error_ = true;
      }
    }
    SameLine();
    const auto resolved = ResolveDungeonMainPaletteIndex(*rom_, *game_data_,
                                                         selected_paletteset_);
    if (resolved.ok()) {
      Text(tr("Ptr offset $%02X -> dungeon_main #%d ($%02X)"),
           game_data()->paletteset_ids[selected_paletteset_][0], *resolved,
           *resolved);
    } else {
      Text(tr("Ptr offset $%02X"),
           game_data()->paletteset_ids[selected_paletteset_][0]);
    }
  }

  const auto resolved_main =
      ResolveDungeonMainPaletteIndex(*rom_, *game_data_, selected_paletteset_);
  if (resolved_main.ok()) {
    auto* dungeon_palette =
        game_data()->palette_groups.dungeon_main.mutable_palette(
            *resolved_main);
    if (dungeon_palette) {
      DrawPalettePreview(*dungeon_palette, "dungeon_main");
    } else {
      ImGui::TextColored(gui::GetWarningVec4(),
                         ICON_MD_WARNING " Palette index out of range");
    }
  } else {
    ImGui::TextColored(gui::GetWarningVec4(), ICON_MD_WARNING " %s",
                       std::string(resolved_main.status().message()).c_str());
  }
  EndGroup();

  Separator();

  // Sprite Auxiliary Palettes
  const char* sprite_labels[] = {"Sprite Aux 1", "Sprite Aux 2",
                                 "Sprite Aux 3"};
  const char* sprite_icons[] = {ICON_MD_PERSON, ICON_MD_PETS,
                                ICON_MD_SMART_TOY};
  gfx::PaletteGroup* sprite_groups[] = {
      &game_data()->palette_groups.sprites_aux1,
      &game_data()->palette_groups.sprites_aux2,
      &game_data()->palette_groups.sprites_aux3};

  for (int slot = 0; slot < 3; slot++) {
    gui::IdScope slot_scope(slot);
    BeginGroup();

    Text("%s %s", sprite_icons[slot], sprite_labels[slot]);
    {
      gui::ScopedTabularFont tabular;
      uint8_t aux_val =
          game_data()->paletteset_ids[selected_paletteset_][slot + 1];
      SetNextItemWidth(gui::ScaledPx(80.f));
      if (gui::InputHexByte("##SpriteAuxIdx", &aux_val)) {
        const auto s =
            WriteDungeonPalettesetByte(selected_paletteset_, slot + 1, aux_val);
        if (!s.ok()) {
          status_banner_ = std::string(s.message());
          status_is_error_ = true;
        }
      }
      SameLine();
      Text(tr("Index: %d ($%02X)"),
           game_data()->paletteset_ids[selected_paletteset_][slot + 1],
           game_data()->paletteset_ids[selected_paletteset_][slot + 1]);
    }

    auto* sprite_palette = sprite_groups[slot]->mutable_palette(
        game_data()->paletteset_ids[selected_paletteset_][slot + 1]);
    if (sprite_palette) {
      DrawPalettePreview(*sprite_palette, sprite_labels[slot]);
    } else {
      ImGui::TextColored(gui::GetWarningVec4(),
                         ICON_MD_WARNING " Palette index out of range");
    }

    EndGroup();
    if (slot < 2) {
      Separator();
    }
  }
}

void PalettesetEditorPanel::DrawOverworldTab() {
  const auto layout = ActiveOverworldLayout(*game_data_);
  const int set_count = std::max(1, layout.PaletteSetCount());
  if (selected_ow_paletteset_ >= set_count) {
    selected_ow_paletteset_ = static_cast<uint8_t>(set_count - 1);
  }

  {
    gui::ScopedTabularFont tabular;
    ImGui::TextDisabled(
        "OW Sets: %d (%s) · ow_aux: %zu (%s) · ow_anim: %zu", set_count,
        layout.has_palette_set_extension() ? "Legacy + Extended" : "Legacy",
        game_data_->palette_groups.overworld_aux.size(),
        layout.has_aux_extension() ? "Extended" : "Legacy",
        game_data_->palette_groups.overworld_animated.size());
  }

  if (BeginTable("##OwPalettesetLayout", 2,
                 ImGuiTableFlags_Borders | ImGuiTableFlags_Resizable)) {
    TableSetupColumn("OW PaletteSets", ImGuiTableColumnFlags_WidthFixed,
                     gui::ScaledPx(210));
    TableSetupColumn("Aux & Animated Editor",
                     ImGuiTableColumnFlags_WidthStretch);
    TableHeadersRow();
    TableNextRow();

    TableNextColumn();
    DrawOverworldPalettesetList(set_count);

    TableNextColumn();
    DrawOverworldPalettesetEditor(set_count);

    EndTable();
  }
}

void PalettesetEditorPanel::DrawOverworldPalettesetList(int set_count) {
  if (BeginChild("##OwPalettesetListChild", ImVec2(0, 440))) {
    gui::ScopedTabularFont tabular;
    ImGuiListClipper clipper;
    clipper.Begin(set_count);
    while (clipper.Step()) {
      for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; ++row) {
        gui::IdScope row_scope(row);
        const bool is_ext = row >=
                            gfx::palette_group_internal::
                                OverworldPaletteLayout::kLegacyPaletteSetCount;
        const auto entry = ReadOverworldPaletteSet(*rom_, *game_data_, row);
        std::string label;
        if (entry.ok()) {
          label = absl::StrFormat("%s0x%02X  [%02X %02X %02X]",
                                  is_ext ? "Ext " : "", row, (*entry)[0],
                                  (*entry)[1], (*entry)[2]);
        } else {
          label = absl::StrFormat("%s0x%02X", is_ext ? "Ext " : "", row);
        }
        const bool is_selected = (selected_ow_paletteset_ == row);
        if (Selectable(label.c_str(), is_selected)) {
          selected_ow_paletteset_ = static_cast<uint8_t>(row);
        }
      }
    }
  }
  EndChild();
}

void PalettesetEditorPanel::DrawOverworldPalettesetEditor(int set_count) {
  const int set_idx =
      std::clamp<int>(selected_ow_paletteset_, 0, set_count - 1);
  const auto layout = ActiveOverworldLayout(*game_data_);
  const uint32_t legacy_pc = LegacyOverworldPaletteSetTablePc(*game_data_);
  const auto pc_or =
      layout.ResolvePaletteSetAddress(set_idx, legacy_pc, rom_->size());
  const auto entry_or = ReadOverworldPaletteSet(*rom_, *game_data_, set_idx);

  {
    gui::ScopedTabularFont tabular;
    const bool is_ext = set_idx >=
                        gfx::palette_group_internal::OverworldPaletteLayout::
                            kLegacyPaletteSetCount;
    if (pc_or.ok()) {
      Text("Overworld PaletteSet 0x%02X (%s · PC 0x%06X)", set_idx,
           is_ext ? "Extended" : "Legacy", *pc_or);
    } else {
      Text("Overworld PaletteSet 0x%02X", set_idx);
    }
  }
  if (!entry_or.ok()) {
    gui::ThemedTextF(gui::SemanticColor::Warning, "%s",
                     std::string(entry_or.status().message()).c_str());
    return;
  }

  const auto entry = *entry_or;
  const auto free_aux_slot = FindFreeOverworldAuxSlot();

  Separator();

  // Aux 1 & Aux 2 (overworld_aux)
  const char* aux_titles[2] = {"Aux 1 (overworld_aux)",
                               "Aux 2 (overworld_aux)"};
  for (int slot = 0; slot < 2; ++slot) {
    gui::IdScope aux_scope(slot);
    BeginGroup();
    Text(ICON_MD_PALETTE " %s", aux_titles[slot]);

    uint8_t aux_idx = entry[slot];
    {
      gui::ScopedTabularFont tabular;
      SetNextItemWidth(gui::ScaledPx(76.f));
      if (gui::InputHexByte("##OwAuxIdx", &aux_idx)) {
        const auto s = WriteOverworldPaletteSetByte(set_idx, slot, aux_idx);
        if (!s.ok()) {
          status_banner_ = std::string(s.message());
          status_is_error_ = true;
        }
      }
      SameLine();
      const auto users = FindOverworldPaletteSetsUsingAux(entry[slot]);
      if (users.size() <= 1) {
        gui::ThemedTextF(gui::SemanticColor::Success, tr("Exclusive to $%02X"),
                         set_idx);
      } else {
        std::string list;
        const size_t limit = std::min<size_t>(users.size(), 6);
        for (size_t i = 0; i < limit; ++i) {
          if (i > 0) {
            list += ", ";
          }
          list += absl::StrFormat("$%02X", users[i]);
        }
        if (users.size() > limit) {
          list += absl::StrFormat(" +%zu", users.size() - limit);
        }
        gui::ThemedTextF(gui::SemanticColor::Warning,
                         tr("Shared by %zu sets (%s)"), users.size(),
                         list.c_str());
      }
    }

    SameLine();
    {
      gui::DisabledScope clone_disabled(!free_aux_slot.has_value());
      const std::string clone_label =
          free_aux_slot.has_value()
              ? absl::StrFormat(ICON_MD_CONTENT_COPY
                                " Clone -> $%02X##CloneOwAux_%d",
                                *free_aux_slot, slot)
              : absl::StrFormat(
                    ICON_MD_CONTENT_COPY " Clone -> Free##CloneOwAux_%d", slot);
      if (ImGui::SmallButton(clone_label.c_str())) {
        const auto cloned = CloneOverworldAuxToFreeSlot(set_idx, slot);
        if (cloned.ok()) {
          status_is_error_ = false;
          status_banner_ = absl::StrFormat(
              "Cloned ow_aux $%02X -> free slot $%02X for OW Set $%02X "
              "(Undoable)",
              entry[slot], *cloned, set_idx);
        } else {
          status_is_error_ = true;
          status_banner_ = std::string(cloned.status().message());
        }
      }
      if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
        if (free_aux_slot.has_value()) {
          ImGui::SetTooltip(
              tr("Copy ow_aux $%02X into unreferenced slot $%02X and bind "
                 "this PaletteSet to it (one Undo reverts both)"),
              entry[slot], *free_aux_slot);
        } else {
          ImGui::SetTooltip(
              "%s", tr("No unreferenced overworld_aux slot available."));
        }
      }
    }

    if (entry[slot] == 0xFF) {
      ImGui::TextDisabled("%s", tr("Unused ($FF)"));
    } else if (auto* aux_pal =
                   game_data_->palette_groups.overworld_aux.mutable_palette(
                       entry[slot])) {
      DrawEditableOverworldPaletteGrid(*aux_pal, "ow_aux", entry[slot]);
    } else {
      ImGui::TextColored(
          gui::GetWarningVec4(),
          ICON_MD_WARNING " ow_aux $%02X out of range (max $%02zX)",
          entry[slot],
          game_data_->palette_groups.overworld_aux.size() > 0
              ? game_data_->palette_groups.overworld_aux.size() - 1
              : 0);
    }
    EndGroup();
    Separator();
  }

  // Animated palette (overworld_animated)
  {
    gui::IdScope anim_scope("ow_anim");
    BeginGroup();
    Text(ICON_MD_ANIMATION " Animated (overworld_animated)");
    uint8_t anim_idx = entry[2];
    {
      gui::ScopedTabularFont tabular;
      SetNextItemWidth(gui::ScaledPx(76.f));
      if (gui::InputHexByte("##OwAnimIdx", &anim_idx)) {
        const auto s = WriteOverworldPaletteSetByte(set_idx, 2, anim_idx);
        if (!s.ok()) {
          status_banner_ = std::string(s.message());
          status_is_error_ = true;
        }
      }
      SameLine();
      Text(tr("Index: %d ($%02X)"), entry[2], entry[2]);
    }
    if (entry[2] == 0xFF) {
      ImGui::TextDisabled("%s", tr("Unused ($FF)"));
    } else if (auto* anim_pal = game_data_->palette_groups.overworld_animated
                                    .mutable_palette(entry[2])) {
      DrawEditableOverworldPaletteGrid(*anim_pal, "ow_animated", entry[2]);
    } else {
      ImGui::TextColored(gui::GetWarningVec4(),
                         ICON_MD_WARNING " ow_animated $%02X out of range",
                         entry[2]);
    }
    EndGroup();
  }
}

void PalettesetEditorPanel::DrawPalettePreview(gfx::SnesPalette& palette,
                                               const char* label) {
  gui::IdScope preview_scope(label);
  DrawPaletteGrid(palette, false);
}

void PalettesetEditorPanel::DrawEditableOverworldPaletteGrid(
    gfx::SnesPalette& palette, const std::string& group_name, int palette_idx) {
  gui::IdScope grid_scope(
      absl::StrFormat("%s_%d", group_name, palette_idx).c_str());
  DrawPaletteGrid(palette, /*editable=*/true, group_name, palette_idx);
}

void PalettesetEditorPanel::DrawPaletteGrid(gfx::SnesPalette& palette,
                                            bool editable,
                                            const std::string& group_name,
                                            int palette_idx) {
  if (palette.empty()) {
    Text(tr("(Empty palette)"));
    return;
  }

  size_t colors_to_show = (show_all_colors_ || editable)
                              ? palette.size()
                              : std::min<size_t>(8, palette.size());
  colors_to_show = std::min(colors_to_show, palette.size());
  const size_t cols_per_row =
      (group_name == "ow_aux" || group_name == "ow_animated") ? 7 : 8;

  for (size_t color_idx = 0; color_idx < colors_to_show; color_idx++) {
    gui::IdScope color_scope(static_cast<int>(color_idx));

    if ((color_idx % cols_per_row) != 0) {
      SameLine(0.0f, ImGui::GetStyle().ItemSpacing.y);
    }

    ImGuiColorEditFlags flags =
        ImGuiColorEditFlags_NoAlpha | ImGuiColorEditFlags_NoTooltip;
    if (!editable) {
      flags |= ImGuiColorEditFlags_NoPicker;
    }

    if (gui::SnesColorButton(absl::StrCat("Color", color_idx),
                             palette[color_idx], flags)) {
      if (editable) {
        ImGui::OpenPopup("##EditOwSwatchPopup");
      }
    }

    if (editable && ImGui::BeginPopup("##EditOwSwatchPopup")) {
      gfx::SnesColor draft = palette[color_idx];
      if (gui::SnesColorEdit4("BGR555##OwSwatchEdit", &draft,
                              ImGuiColorEditFlags_NoAlpha)) {
        const auto s = SetOverworldPaletteColor(
            group_name, palette_idx, static_cast<int>(color_idx), draft);
        if (!s.ok()) {
          status_banner_ = std::string(s.message());
          status_is_error_ = true;
        }
      }
      {
        gui::ScopedTabularFont tabular;
        ImGui::TextDisabled("SNES $%04X · RGB(%d,%d,%d)", draft.snes(),
                            draft.rom_color().red, draft.rom_color().green,
                            draft.rom_color().blue);
      }
      ImGui::EndPopup();
    }

    if (ImGui::IsItemHovered()) {
      auto& color = palette[color_idx];
      ImGui::BeginTooltip();  // yaze-lint: allow-tooltip
      gui::ScopedTabularFont tabular;
      ImGui::Text(tr("Color %zu%s\nRGB: %d, %d, %d\nSNES: $%04X"), color_idx,
                  editable ? " (click to edit)" : "", color.rom_color().red,
                  color.rom_color().green, color.rom_color().blue,
                  color.snes());
      ImGui::EndTooltip();
    }
  }

  if (!show_all_colors_ && !editable && palette.size() > 8) {
    SameLine();
    gui::ScopedTabularFont tabular;
    Text(tr("(+%zu more)"), palette.size() - 8);
  }
}

}  // namespace editor
}  // namespace yaze
