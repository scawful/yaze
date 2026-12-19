#include "palette_editor.h"
#include "util/i18n/tr.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <functional>

#include "absl/status/status.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "app/editor/palette/palette_category.h"
#include "app/editor/palette/palette_utility.h"
#include "app/editor/shell/feedback/toast_manager.h"
#include "app/editor/system/session/hack_manifest_save_validation.h"
#include "app/editor/system/workspace/workspace_window_manager.h"
#include "app/gfx/debug/performance/performance_profiler.h"
#include "app/gfx/types/snes_palette.h"
#include "app/gfx/util/palette_manager.h"
#include "app/gui/app/editor_layout.h"
#include "app/gui/automation/widget_auto_register.h"
#include "app/gui/canvas/item_context_menu.h"
#include "app/gui/core/color.h"
#include "app/gui/core/font_roles.h"
#include "app/gui/core/icons.h"
#include "app/gui/core/popup_id.h"
#include "app/gui/core/search.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/theme_manager.h"
#include "app/gui/core/ui_helpers.h"
#include "app/gui/widgets/palette_editor_widget.h"
#include "app/gui/widgets/themed_widgets.h"
#include "core/project.h"
#include "imgui/imgui.h"
#include "util/macro.h"

#include <cstring>

namespace yaze {
namespace editor {

using ImGui::AcceptDragDropPayload;
using ImGui::BeginChild;
using ImGui::BeginDragDropTarget;
using ImGui::BeginGroup;
using ImGui::BeginPopup;
using ImGui::BeginPopupContextItem;
using ImGui::Button;
using ImGui::ColorButton;
using ImGui::ColorPicker4;
using ImGui::EndChild;
using ImGui::EndDragDropTarget;
using ImGui::EndGroup;
using ImGui::EndPopup;
using ImGui::GetStyle;
using ImGui::OpenPopup;
using ImGui::SameLine;
using ImGui::Selectable;
using ImGui::Separator;
using ImGui::SetClipboardText;
using ImGui::Text;

using namespace gfx;

constexpr ImGuiColorEditFlags kPalButtonFlags = ImGuiColorEditFlags_NoAlpha |
                                                ImGuiColorEditFlags_NoPicker |
                                                ImGuiColorEditFlags_NoTooltip;

constexpr ImGuiColorEditFlags kColorPopupFlags =
    ImGuiColorEditFlags_NoInputs | ImGuiColorEditFlags_NoAlpha |
    ImGuiColorEditFlags_DisplayRGB | ImGuiColorEditFlags_DisplayHSV |
    ImGuiColorEditFlags_DisplayHex;

namespace {
void DrawColorDropTargetOutline(ImVec2 min, ImVec2 max) {
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  ImGui::GetForegroundDrawList()->AddRect(
      min, max, ImGui::GetColorU32(gui::ConvertColorToImVec4(theme.accent)),
      0.0f, 2.0f);
}

bool AcceptImGuiColorDrop(SnesColor* color, ImVec2 min, ImVec2 max) {
  if (!color || !BeginDragDropTarget()) {
    return false;
  }

  bool changed = false;
  constexpr ImGuiDragDropFlags kFlags =
      ImGuiDragDropFlags_AcceptBeforeDelivery |
      ImGuiDragDropFlags_AcceptNoDrawDefaultRect |
      ImGuiDragDropFlags_AcceptNoPreviewTooltip;
  auto accept = [&](const char* type, size_t components) {
    if (changed) {
      return;
    }
    if (const ImGuiPayload* payload = AcceptDragDropPayload(type, kFlags)) {
      DrawColorDropTargetOutline(min, max);
      if (payload->IsDelivery()) {
        ImVec4 dropped{};
        std::memcpy(&dropped.x, payload->Data, sizeof(float) * components);
        if (components == 3) {
          dropped.w = 1.0f;
        }
        *color = SnesColor(dropped);
        changed = true;
      }
    }
  };

  accept(IMGUI_PAYLOAD_TYPE_COLOR_3F, 3);
  accept(IMGUI_PAYLOAD_TYPE_COLOR_4F, 4);
  EndDragDropTarget();
  return changed;
}

int CustomFormatString(char* buf, size_t buf_size, const char* fmt, ...) {
  va_list args;
  va_start(args, fmt);
#ifdef IMGUI_USE_STB_SPRINTF
  int w = stbsp_vsnprintf(buf, (int)buf_size, fmt, args);
#else
  int w = vsnprintf(buf, buf_size, fmt, args);
#endif
  va_end(args);
  if (buf == nullptr)
    return w;
  if (w == -1 || w >= (int)buf_size)
    w = (int)buf_size - 1;
  buf[w] = 0;
  return w;
}

static inline float color_saturate(float f) {
  return (f < 0.0f) ? 0.0f : (f > 1.0f) ? 1.0f : f;
}

#define F32_TO_INT8_SAT(_VAL)            \
  ((int)(color_saturate(_VAL) * 255.0f + \
         0.5f))  // Saturated, always output 0..255

// Right-click menu for a custom palette swatch. Returns true when the color
// was removed; the caller must stop using `index` for this frame.
bool DrawCustomColorContextMenu(
    std::vector<gfx::SnesColor>& colors, int index,
    const std::function<void(const gfx::SnesColor&)>& on_edited) {
  if (!BeginPopupContextItem()) {
    return false;
  }
  // Edit color directly in the popup
  if (gui::SnesColorEdit4("Edit Color", &colors[index], kColorPopupFlags)) {
    on_edited(colors[index]);
  }
  Separator();
  gui::SnesColorCopyMenuItems(colors[index]);
  Separator();
  bool removed = false;
  gui::RenderMenuItem(gui::MenuItemSpec::Destructive(
      "Remove from Custom Palette", ICON_MD_DELETE,
      [&removed]() { removed = true; },
      /*confirm=*/false));
  EndPopup();
  if (removed) {
    colors.erase(colors.begin() + index);
  }
  return removed;
}
}  // namespace

void PaletteEditor::Initialize() {
  // Register all panels with WorkspaceWindowManager (done once during
  // initialization)
  if (!dependencies_.window_manager)
    return;
  auto* window_manager = dependencies_.window_manager;
  const size_t session_id = dependencies_.session_id;

  window_manager->RegisterPanel(
      {.card_id = "palette.control_panel",
       .display_name = "Palette",
       .window_title = " Palette",
       .icon = ICON_MD_PALETTE,
       .category = "Palette",
       .presentation = WindowPresentationPolicy::CoreWorkspace(),
       .shortcut_hint = "Ctrl+Shift+P",
       .visibility_flag = &show_control_panel_,
       .priority = 10,
       .enabled_condition = [this]() { return rom_ && rom_->is_loaded(); },
       .disabled_tooltip = "Load a ROM first"});

  window_manager->RegisterPanel(
      {.card_id = "palette.ow_main",
       .display_name = "Overworld Main",
       .window_title = " Overworld Main",
       .icon = ICON_MD_LANDSCAPE,
       .category = "Palette",
       .presentation = WindowPresentationPolicy::OptionalPopOut(),
       .shortcut_hint = "Ctrl+Alt+1",
       .visibility_flag = &show_ow_main_panel_,
       .priority = 20,
       .enabled_condition = [this]() { return rom_ && rom_->is_loaded(); },
       .disabled_tooltip = "Load a ROM first"});

  window_manager->RegisterPanel(
      {.card_id = "palette.ow_aux",
       .display_name = "Overworld Auxiliary",
       .window_title = " Overworld Auxiliary",
       .icon = ICON_MD_LANDSCAPE,
       .category = "Palette",
       .presentation = WindowPresentationPolicy::OptionalPopOut(),
       .visibility_flag = &show_ow_aux_panel_,
       .priority = 25,
       .enabled_condition = [this]() { return rom_ && rom_->is_loaded(); },
       .disabled_tooltip = "Load a ROM first"});

  window_manager->RegisterPanel(
      {.card_id = "palette.ow_animated",
       .display_name = "Overworld Animated",
       .window_title = " Overworld Animated",
       .icon = ICON_MD_WATER,
       .category = "Palette",
       .presentation = WindowPresentationPolicy::OptionalPopOut(),
       .shortcut_hint = "Ctrl+Alt+2",
       .visibility_flag = &show_ow_animated_panel_,
       .priority = 30,
       .enabled_condition = [this]() { return rom_ && rom_->is_loaded(); },
       .disabled_tooltip = "Load a ROM first"});

  window_manager->RegisterPanel(
      {.card_id = "palette.dungeon_main",
       .display_name = "Dungeon Main",
       .window_title = " Dungeon Main",
       .icon = ICON_MD_CASTLE,
       .category = "Palette",
       .presentation = WindowPresentationPolicy::OptionalPopOut(),
       .shortcut_hint = "Ctrl+Alt+3",
       .visibility_flag = &show_dungeon_main_panel_,
       .priority = 40,
       .enabled_condition = [this]() { return rom_ && rom_->is_loaded(); },
       .disabled_tooltip = "Load a ROM first"});

  window_manager->RegisterPanel(
      {.card_id = "palette.sprites",
       .display_name = "Global Sprite Palettes",
       .window_title = " SNES Palette",
       .icon = ICON_MD_PETS,
       .category = "Palette",
       .presentation = WindowPresentationPolicy::OptionalPopOut(),
       .shortcut_hint = "Ctrl+Alt+4",
       .visibility_flag = &show_sprite_panel_,
       .priority = 50,
       .enabled_condition = [this]() { return rom_ && rom_->is_loaded(); },
       .disabled_tooltip = "Load a ROM first"});

  window_manager->RegisterPanel(
      {.card_id = "palette.sprites_aux1",
       .display_name = "Sprites Aux 1",
       .window_title = " Sprites Aux 1",
       .icon = ICON_MD_FILTER_1,
       .category = "Palette",
       .presentation = WindowPresentationPolicy::OptionalPopOut(),
       .shortcut_hint = "Ctrl+Alt+7",
       .visibility_flag = &show_sprites_aux1_panel_,
       .priority = 51,
       .enabled_condition = [this]() { return rom_ && rom_->is_loaded(); },
       .disabled_tooltip = "Load a ROM first"});

  window_manager->RegisterPanel(
      {.card_id = "palette.sprites_aux2",
       .display_name = "Sprites Aux 2",
       .window_title = " Sprites Aux 2",
       .icon = ICON_MD_FILTER_2,
       .category = "Palette",
       .presentation = WindowPresentationPolicy::OptionalPopOut(),
       .shortcut_hint = "Ctrl+Alt+8",
       .visibility_flag = &show_sprites_aux2_panel_,
       .priority = 52,
       .enabled_condition = [this]() { return rom_ && rom_->is_loaded(); },
       .disabled_tooltip = "Load a ROM first"});

  window_manager->RegisterPanel(
      {.card_id = "palette.sprites_aux3",
       .display_name = "Sprites Aux 3",
       .window_title = " Sprites Aux 3",
       .icon = ICON_MD_FILTER_3,
       .category = "Palette",
       .presentation = WindowPresentationPolicy::OptionalPopOut(),
       .shortcut_hint = "Ctrl+Alt+9",
       .visibility_flag = &show_sprites_aux3_panel_,
       .priority = 53,
       .enabled_condition = [this]() { return rom_ && rom_->is_loaded(); },
       .disabled_tooltip = "Load a ROM first"});

  window_manager->RegisterPanel(
      {.card_id = "palette.equipment",
       .display_name = "Equipment Palettes",
       .window_title = " Equipment Palettes",
       .icon = ICON_MD_SHIELD,
       .category = "Palette",
       .presentation = WindowPresentationPolicy::OptionalPopOut(),
       .shortcut_hint = "Ctrl+Alt+5",
       .visibility_flag = &show_equipment_panel_,
       .priority = 60,
       .enabled_condition = [this]() { return rom_ && rom_->is_loaded(); },
       .disabled_tooltip = "Load a ROM first"});

  window_manager->RegisterPanel(
      {.card_id = "palette.hud",
       .display_name = "HUD Palettes",
       .window_title = " HUD Palettes",
       .icon = ICON_MD_DASHBOARD,
       .category = "Palette",
       .presentation = WindowPresentationPolicy::OptionalPopOut(),
       .visibility_flag = &show_hud_panel_,
       .priority = 70,
       .enabled_condition = [this]() { return rom_ && rom_->is_loaded(); },
       .disabled_tooltip = "Load a ROM first"});

  window_manager->RegisterPanel(
      {.card_id = "palette.swords",
       .display_name = "Sword Palettes",
       .window_title = " Sword Palettes",
       .icon = ICON_MD_HARDWARE,
       .category = "Palette",
       .presentation = WindowPresentationPolicy::OptionalPopOut(),
       .visibility_flag = &show_swords_panel_,
       .priority = 61,
       .enabled_condition = [this]() { return rom_ && rom_->is_loaded(); },
       .disabled_tooltip = "Load a ROM first"});

  window_manager->RegisterPanel(
      {.card_id = "palette.shields",
       .display_name = "Shield Palettes",
       .window_title = " Shield Palettes",
       .icon = ICON_MD_SECURITY,
       .category = "Palette",
       .presentation = WindowPresentationPolicy::OptionalPopOut(),
       .visibility_flag = &show_shields_panel_,
       .priority = 62,
       .enabled_condition = [this]() { return rom_ && rom_->is_loaded(); },
       .disabled_tooltip = "Load a ROM first"});

  window_manager->RegisterPanel(
      {.card_id = "palette.grass",
       .display_name = "Grass Palettes",
       .window_title = " Grass Palettes",
       .icon = ICON_MD_GRASS,
       .category = "Palette",
       .presentation = WindowPresentationPolicy::OptionalPopOut(),
       .visibility_flag = &show_grass_panel_,
       .priority = 35,
       .enabled_condition = [this]() { return rom_ && rom_->is_loaded(); },
       .disabled_tooltip = "Load a ROM first"});

  window_manager->RegisterPanel(
      {.card_id = "palette.3d_object",
       .display_name = "3D Object Palettes",
       .window_title = " 3D Object Palettes",
       .icon = ICON_MD_VIEW_IN_AR,
       .category = "Palette",
       .presentation = WindowPresentationPolicy::OptionalPopOut(),
       .visibility_flag = &show_3d_object_panel_,
       .priority = 80,
       .enabled_condition = [this]() { return rom_ && rom_->is_loaded(); },
       .disabled_tooltip = "Load a ROM first"});

  window_manager->RegisterPanel(
      {.card_id = "palette.ow_mini_map",
       .display_name = "Overworld Mini Map",
       .window_title = " Overworld Mini Map",
       .icon = ICON_MD_MAP,
       .category = "Palette",
       .presentation = WindowPresentationPolicy::OptionalPopOut(),
       .visibility_flag = &show_ow_mini_map_panel_,
       .priority = 36,
       .enabled_condition = [this]() { return rom_ && rom_->is_loaded(); },
       .disabled_tooltip = "Load a ROM first"});

  window_manager->RegisterPanel(
      {.card_id = "palette.quick_access",
       .display_name = "Quick Access",
       .window_title = " Color Harmony",
       .icon = ICON_MD_COLOR_LENS,
       .category = "Palette",
       .presentation = WindowPresentationPolicy::OptionalPopOut(),
       .shortcut_hint = "Ctrl+Alt+Q",
       .visibility_flag = &show_quick_access_,
       .priority = 70,
       .enabled_condition = [this]() { return rom_ && rom_->is_loaded(); },
       .disabled_tooltip = "Load a ROM first"});

  window_manager->RegisterPanel(
      {.card_id = "palette.custom",
       .display_name = "Custom Palette",
       .window_title = " Palette Editor",
       .icon = ICON_MD_BRUSH,
       .category = "Palette",
       .presentation = WindowPresentationPolicy::OptionalPopOut(),
       .shortcut_hint = "Ctrl+Alt+C",
       .visibility_flag = &show_custom_palette_,
       .priority = 80,
       .enabled_condition = [this]() { return rom_ && rom_->is_loaded(); },
       .disabled_tooltip = "Load a ROM first"});

  // Show control panel by default when Palette Editor is activated
  window_manager->OpenWindow(session_id, "palette.control_panel");
}

// ============================================================================
// Helper Panel Classes
// ============================================================================

class PaletteControlPanel : public WindowContent {
 public:
  explicit PaletteControlPanel(std::function<void()> draw_callback)
      : draw_callback_(std::move(draw_callback)) {}

  std::string GetId() const override { return "palette.control_panel"; }
  std::string GetDisplayName() const override { return "Palette"; }
  std::string GetIcon() const override { return ICON_MD_PALETTE; }
  std::string GetEditorCategory() const override { return "Palette"; }
  WindowPresentationPolicy GetPresentationPolicy() const override {
    return WindowPresentationPolicy::CoreWorkspace();
  }
  int GetPriority() const override { return 10; }
  float GetPreferredWidth() const override { return 900.0f; }

  void Draw(bool* p_open) override {
    if (p_open && !*p_open)
      return;
    if (draw_callback_)
      draw_callback_();
  }

 private:
  std::function<void()> draw_callback_;
};

class QuickAccessPalettePanel : public WindowContent {
 public:
  explicit QuickAccessPalettePanel(std::function<void()> draw_callback)
      : draw_callback_(std::move(draw_callback)) {}

  std::string GetId() const override { return "palette.quick_access"; }
  std::string GetDisplayName() const override { return "Quick Access"; }
  std::string GetIcon() const override { return ICON_MD_COLOR_LENS; }
  std::string GetEditorCategory() const override { return "Palette"; }
  WindowPresentationPolicy GetPresentationPolicy() const override {
    return WindowPresentationPolicy::OptionalPopOut();
  }
  int GetPriority() const override { return 70; }
  float GetPreferredWidth() const override { return 340.0f; }

  void Draw(bool* p_open) override {
    if (p_open && !*p_open)
      return;
    if (draw_callback_)
      draw_callback_();
  }

 private:
  std::function<void()> draw_callback_;
};

class CustomPalettePanel : public WindowContent {
 public:
  explicit CustomPalettePanel(std::function<void()> draw_callback)
      : draw_callback_(std::move(draw_callback)) {}

  std::string GetId() const override { return "palette.custom"; }
  std::string GetDisplayName() const override { return "Custom Palette"; }
  std::string GetIcon() const override { return ICON_MD_BRUSH; }
  std::string GetEditorCategory() const override { return "Palette"; }
  WindowPresentationPolicy GetPresentationPolicy() const override {
    return WindowPresentationPolicy::OptionalPopOut();
  }
  int GetPriority() const override { return 80; }
  float GetPreferredWidth() const override { return 420.0f; }

  void Draw(bool* p_open) override {
    if (p_open && !*p_open)
      return;
    if (draw_callback_)
      draw_callback_();
  }

 private:
  std::function<void()> draw_callback_;
};

PaletteEditor::~PaletteEditor() {
  EndPresetAudition();
}

void PaletteEditor::SetDependencies(const EditorDependencies& deps) {
  Editor::SetDependencies(deps);
  RefreshPaletteCatalogIfChanged();
  RefreshPalettePresetsIfChanged();
  ApplyPanelDependencies();
}

namespace {
template <typename Panel>
Panel* ResolveSessionPalettePanel(WorkspaceWindowManager* window_manager,
                                  size_t session_id, const char* panel_id,
                                  Rom* rom) {
  auto* panel = dynamic_cast<Panel*>(
      window_manager->GetWindowContent(session_id, panel_id));
  return panel != nullptr && panel->IsOwnedByRom(rom) ? panel : nullptr;
}
}  // namespace

void PaletteEditor::RefreshPanelReferences() {
  auto* window_manager = dependencies_.window_manager;
  if (window_manager == nullptr) {
    ow_main_panel_ = nullptr;
    ow_aux_panel_ = nullptr;
    ow_anim_panel_ = nullptr;
    dungeon_main_panel_ = nullptr;
    sprite_global_panel_ = nullptr;
    sprite_aux1_panel_ = nullptr;
    sprite_aux2_panel_ = nullptr;
    sprite_aux3_panel_ = nullptr;
    equipment_panel_ = nullptr;
    hud_panel_ = nullptr;
    swords_panel_ = nullptr;
    shields_panel_ = nullptr;
    grass_panel_ = nullptr;
    object_3d_panel_ = nullptr;
    ow_mini_map_panel_ = nullptr;
    return;
  }

  const size_t session_id = dependencies_.session_id;
  ow_main_panel_ = ResolveSessionPalettePanel<OverworldMainPalettePanel>(
      window_manager, session_id, "palette.ow_main", rom_);
  ow_aux_panel_ = ResolveSessionPalettePanel<OverworldAuxPalettePanel>(
      window_manager, session_id, "palette.ow_aux", rom_);
  ow_anim_panel_ = ResolveSessionPalettePanel<OverworldAnimatedPalettePanel>(
      window_manager, session_id, "palette.ow_animated", rom_);
  dungeon_main_panel_ = ResolveSessionPalettePanel<DungeonMainPalettePanel>(
      window_manager, session_id, "palette.dungeon_main", rom_);
  sprite_global_panel_ = ResolveSessionPalettePanel<SpritePalettePanel>(
      window_manager, session_id, "palette.global_sprites", rom_);
  sprite_aux1_panel_ = ResolveSessionPalettePanel<SpritesAux1PalettePanel>(
      window_manager, session_id, "palette.sprites_aux1", rom_);
  sprite_aux2_panel_ = ResolveSessionPalettePanel<SpritesAux2PalettePanel>(
      window_manager, session_id, "palette.sprites_aux2", rom_);
  sprite_aux3_panel_ = ResolveSessionPalettePanel<SpritesAux3PalettePanel>(
      window_manager, session_id, "palette.sprites_aux3", rom_);
  equipment_panel_ = ResolveSessionPalettePanel<EquipmentPalettePanel>(
      window_manager, session_id, "palette.armors", rom_);
  hud_panel_ = ResolveSessionPalettePanel<HudPalettePanel>(
      window_manager, session_id, "palette.hud", rom_);
  swords_panel_ = ResolveSessionPalettePanel<SwordsPalettePanel>(
      window_manager, session_id, "palette.swords", rom_);
  shields_panel_ = ResolveSessionPalettePanel<ShieldsPalettePanel>(
      window_manager, session_id, "palette.shields", rom_);
  grass_panel_ = ResolveSessionPalettePanel<GrassPalettePanel>(
      window_manager, session_id, "palette.grass", rom_);
  object_3d_panel_ = ResolveSessionPalettePanel<Object3DPalettePanel>(
      window_manager, session_id, "palette.3d_object", rom_);
  ow_mini_map_panel_ = ResolveSessionPalettePanel<OverworldMiniMapPalettePanel>(
      window_manager, session_id, "palette.ow_mini_map", rom_);
}

void PaletteEditor::ApplyPanelDependencies() {
  // WorkspaceWindowManager owns these panels and may have already destroyed
  // them while the session-close event is still rebinding editor dependencies.
  RefreshPanelReferences();
  PaletteLabelBridge bridge;
  bridge.get_palette_label = [this](const std::string& group, int index) {
    return GetPaletteLabel(group, index);
  };
  bridge.get_subpalette_label = [this](const std::string& group, int index,
                                       int row) {
    return GetSubpaletteLabel(group, index, row);
  };
  bridge.has_custom_palette_label = [this](const std::string& group,
                                           int index) {
    return HasCustomPaletteLabel(group, index);
  };
  bridge.has_custom_subpalette_label = [this](const std::string& group,
                                              int index, int row) {
    return HasCustomSubpaletteLabel(group, index, row);
  };
  bridge.set_palette_label = [this](const std::string& group, int index,
                                    const std::string& label) {
    return SetPaletteLabel(group, index, label);
  };
  bridge.set_subpalette_label = [this](const std::string& group, int index,
                                       int row, const std::string& label) {
    return SetSubpaletteLabel(group, index, row, label);
  };
  const auto apply = [this, &bridge](PaletteGroupPanel* panel) {
    if (panel == nullptr) {
      return;
    }
    panel->SetToastManager(dependencies_.toast_manager);
    panel->SetProject(dependencies_.project);
    panel->SetLabelBridge(bridge);
  };
  apply(ow_main_panel_);
  apply(ow_aux_panel_);
  apply(ow_anim_panel_);
  apply(dungeon_main_panel_);
  apply(sprite_global_panel_);
  apply(sprite_aux1_panel_);
  apply(sprite_aux2_panel_);
  apply(sprite_aux3_panel_);
  apply(equipment_panel_);
  apply(hud_panel_);
  apply(swords_panel_);
  apply(shields_panel_);
  apply(grass_panel_);
  apply(object_3d_panel_);
  apply(ow_mini_map_panel_);
}

absl::Status PaletteEditor::Load() {
  gfx::ScopedTimer timer("PaletteEditor::Load");

  if (!rom() || !rom()->is_loaded()) {
    return absl::NotFoundError("ROM not open, no palettes to display");
  }

  // Initialize the labels
  for (int i = 0; i < kNumPalettes; i++) {
    rom()->resource_label()->CreateOrGetLabel(
        "Palette Group Name", std::to_string(i),
        std::string(kPaletteGroupNames[i]));
  }

  // Initialize the centralized PaletteManager with GameData
  // This must be done before creating any palette cards
  if (game_data()) {
    gfx::PaletteManager::Get().Initialize(game_data());
  } else {
    // Fallback to legacy ROM-only initialization
    gfx::PaletteManager::Get().Initialize(rom_);
  }

  // Register WindowContent instances with WorkspaceWindowManager
  if (dependencies_.window_manager) {
    auto* window_manager = dependencies_.window_manager;

    // Create and register palette panels
    // Note: WorkspaceWindowManager takes ownership via unique_ptr

    // Overworld Main
    auto ow_main =
        std::make_unique<OverworldMainPalettePanel>(rom_, game_data());
    ow_main_panel_ = ow_main.get();
    window_manager->RegisterWindowContent(std::move(ow_main));

    // Overworld Auxiliary
    auto ow_aux = std::make_unique<OverworldAuxPalettePanel>(rom_, game_data());
    ow_aux_panel_ = ow_aux.get();
    window_manager->RegisterWindowContent(std::move(ow_aux));

    // Overworld Animated
    auto ow_anim =
        std::make_unique<OverworldAnimatedPalettePanel>(rom_, game_data());
    ow_anim_panel_ = ow_anim.get();
    window_manager->RegisterWindowContent(std::move(ow_anim));

    // Dungeon Main
    auto dungeon_main =
        std::make_unique<DungeonMainPalettePanel>(rom_, game_data());
    dungeon_main_panel_ = dungeon_main.get();
    window_manager->RegisterWindowContent(std::move(dungeon_main));

    // Global Sprites
    auto sprite_global =
        std::make_unique<SpritePalettePanel>(rom_, game_data());
    sprite_global_panel_ = sprite_global.get();
    window_manager->RegisterWindowContent(std::move(sprite_global));

    // Sprites Aux 1
    auto sprite_aux1 =
        std::make_unique<SpritesAux1PalettePanel>(rom_, game_data());
    sprite_aux1_panel_ = sprite_aux1.get();
    window_manager->RegisterWindowContent(std::move(sprite_aux1));

    // Sprites Aux 2
    auto sprite_aux2 =
        std::make_unique<SpritesAux2PalettePanel>(rom_, game_data());
    sprite_aux2_panel_ = sprite_aux2.get();
    window_manager->RegisterWindowContent(std::move(sprite_aux2));

    // Sprites Aux 3
    auto sprite_aux3 =
        std::make_unique<SpritesAux3PalettePanel>(rom_, game_data());
    sprite_aux3_panel_ = sprite_aux3.get();
    window_manager->RegisterWindowContent(std::move(sprite_aux3));

    // Equipment
    auto equipment = std::make_unique<EquipmentPalettePanel>(rom_, game_data());
    equipment_panel_ = equipment.get();
    window_manager->RegisterWindowContent(std::move(equipment));

    // HUD
    auto hud = std::make_unique<HudPalettePanel>(rom_, game_data());
    hud_panel_ = hud.get();
    window_manager->RegisterWindowContent(std::move(hud));

    // Swords
    auto swords = std::make_unique<SwordsPalettePanel>(rom_, game_data());
    swords_panel_ = swords.get();
    window_manager->RegisterWindowContent(std::move(swords));

    // Shields
    auto shields = std::make_unique<ShieldsPalettePanel>(rom_, game_data());
    shields_panel_ = shields.get();
    window_manager->RegisterWindowContent(std::move(shields));

    // Grass
    auto grass = std::make_unique<GrassPalettePanel>(rom_, game_data());
    grass_panel_ = grass.get();
    window_manager->RegisterWindowContent(std::move(grass));

    // 3D Objects
    auto object_3d = std::make_unique<Object3DPalettePanel>(rom_, game_data());
    object_3d_panel_ = object_3d.get();
    window_manager->RegisterWindowContent(std::move(object_3d));

    // Overworld Mini Map
    auto ow_mini_map =
        std::make_unique<OverworldMiniMapPalettePanel>(rom_, game_data());
    ow_mini_map_panel_ = ow_mini_map.get();
    window_manager->RegisterWindowContent(std::move(ow_mini_map));

    ApplyPanelDependencies();

    // Register utility panels with callbacks
    window_manager->RegisterWindowContent(std::make_unique<PaletteControlPanel>(
        [this]() { DrawControlPanel(); }));
    window_manager->RegisterWindowContent(
        std::make_unique<QuickAccessPalettePanel>(
            [this]() { DrawQuickAccessPanel(); }));
    window_manager->RegisterWindowContent(std::make_unique<CustomPalettePanel>(
        [this]() { DrawCustomPalettePanel(); }));
  }

  return absl::OkStatus();
}

absl::Status PaletteEditor::BeginSaveTransaction() {
  auto& manager = gfx::PaletteManager::Get();
  if (!game_data() || !manager.IsManaging(game_data())) {
    return absl::FailedPreconditionError(
        "Cannot save palettes from an inactive ROM session");
  }
  return manager.BeginSaveTransaction();
}

void PaletteEditor::RollbackSaveTransaction() {
  gfx::PaletteManager::Get().RollbackSaveTransaction();
}

void PaletteEditor::CommitSaveTransaction() {
  gfx::PaletteManager::Get().CommitSaveTransaction();
}

absl::Status PaletteEditor::Save() {
  if (!rom_ || !rom_->is_loaded()) {
    return absl::FailedPreconditionError("ROM not loaded");
  }
  if (!game_data() || !gfx::PaletteManager::Get().IsManaging(game_data())) {
    return absl::FailedPreconditionError(
        "Cannot save palettes from an inactive ROM session");
  }

  auto& palette_manager = gfx::PaletteManager::Get();
  ASSIGN_OR_RETURN(const auto ranges,
                   palette_manager.GetModifiedColorWriteRanges(game_data()));
  if (dependencies_.project != nullptr &&
      dependencies_.project->hack_manifest.loaded()) {
    if (!ranges.empty()) {
      RETURN_IF_ERROR(ValidateHackManifestSaveConflicts(
          dependencies_.project->hack_manifest,
          dependencies_.project->rom_metadata.write_policy, ranges, "palettes",
          "PaletteEditor", dependencies_.toast_manager));
    }
  }

  // Delegate to PaletteManager for centralized save.
  RETURN_IF_ERROR(palette_manager.SaveAllToRom());

  // Mark ROM as needing file save
  rom_->set_dirty(true);

  if (catalog_dirty_) {
    RETURN_IF_ERROR(SavePaletteCatalog());
  }

  return absl::OkStatus();
}

bool PaletteEditor::CanUndo() const {
  const auto& manager = gfx::PaletteManager::Get();
  return game_data() && manager.IsManaging(game_data()) && manager.CanUndo();
}

bool PaletteEditor::CanRedo() const {
  const auto& manager = gfx::PaletteManager::Get();
  return game_data() && manager.IsManaging(game_data()) && manager.CanRedo();
}

std::string PaletteEditor::GetUndoDescription() const {
  const auto& manager = gfx::PaletteManager::Get();
  if (!game_data() || !manager.IsManaging(game_data())) {
    return "";
  }
  return manager.GetUndoDescription();
}

std::string PaletteEditor::GetRedoDescription() const {
  const auto& manager = gfx::PaletteManager::Get();
  if (!game_data() || !manager.IsManaging(game_data())) {
    return "";
  }
  return manager.GetRedoDescription();
}

absl::Status PaletteEditor::Undo() {
  if (!game_data() || !gfx::PaletteManager::Get().IsManaging(game_data())) {
    return absl::FailedPreconditionError(
        "Cannot undo palettes from an inactive ROM session");
  }

  gfx::PaletteManager::Get().Undo();
  return absl::OkStatus();
}

absl::Status PaletteEditor::Redo() {
  if (!game_data() || !gfx::PaletteManager::Get().IsManaging(game_data())) {
    return absl::FailedPreconditionError(
        "Cannot redo palettes from an inactive ROM session");
  }

  gfx::PaletteManager::Get().Redo();
  return absl::OkStatus();
}

absl::Status PaletteEditor::Copy() {
  auto* panel = GetPanelForGroup(selected_group_);
  if (!panel) {
    return absl::FailedPreconditionError("No active palette group");
  }
  auto msg_or = panel->CopySelectionToClipboard();
  if (!msg_or.ok()) {
    if (dependencies_.toast_manager) {
      dependencies_.toast_manager->Show(std::string(msg_or.status().message()),
                                        ToastType::kWarning);
    }
    return msg_or.status();
  }
  if (dependencies_.toast_manager) {
    dependencies_.toast_manager->Show(*msg_or, ToastType::kInfo);
  }
  return absl::OkStatus();
}

absl::Status PaletteEditor::Paste() {
  auto* panel = GetPanelForGroup(selected_group_);
  if (!panel) {
    return absl::FailedPreconditionError("No active palette group");
  }
  auto msg_or = panel->PasteSelectionFromClipboard();
  if (!msg_or.ok()) {
    if (dependencies_.toast_manager) {
      dependencies_.toast_manager->Show(std::string(msg_or.status().message()),
                                        ToastType::kWarning);
    }
    return msg_or.status();
  }
  if (dependencies_.toast_manager) {
    dependencies_.toast_manager->Show(*msg_or, ToastType::kInfo);
  }
  return absl::OkStatus();
}

absl::Status PaletteEditor::Find() {
  focus_search_ = true;
  if (dependencies_.window_manager) {
    dependencies_.window_manager->OpenWindow(dependencies_.session_id,
                                             "palette.control_panel");
    if (ImGui::GetCurrentContext() != nullptr) {
      const std::string window_name =
          dependencies_.window_manager->GetWorkspaceWindowName(
              dependencies_.session_id, "palette.control_panel");
      if (!window_name.empty()) {
        ImGui::SetWindowFocus(window_name.c_str());
      }
    }
  }
  return absl::OkStatus();
}

absl::Status PaletteEditor::Update() {
  // Panel drawing is handled centrally by WorkspaceWindowManager::DrawAllVisiblePanels()
  // via the WindowContent implementations registered in Load().
  // No local drawing needed here - this fixes duplicate panel rendering.
  return absl::OkStatus();
}

void PaletteEditor::DrawQuickAccessTab() {
  BeginChild("QuickAccessPalettes", ImVec2(0, 0), ImGuiChildFlags_Borders);

  Text("%s", tr("Custom Palette"));
  DrawCustomPalette();

  Separator();

  // Current color picker with more options
  BeginGroup();
  Text("%s", tr("Current Color"));
  gui::SnesColorEdit4("##CurrentColorPicker", &current_color_,
                      kColorPopupFlags);

  char buf[64];
  auto col = current_color_.rgb();
  int cr = F32_TO_INT8_SAT(col.x / 255.0f);
  int cg = F32_TO_INT8_SAT(col.y / 255.0f);
  int cb = F32_TO_INT8_SAT(col.z / 255.0f);

  CustomFormatString(buf, IM_ARRAYSIZE(buf), "RGB: %d, %d, %d", cr, cg, cb);
  Text("%s", buf);

  CustomFormatString(buf, IM_ARRAYSIZE(buf), "SNES: $%04X",
                     current_color_.snes());
  Text("%s", buf);

  if (Button(tr("Copy to Clipboard"))) {
    SetClipboardText(buf);
  }
  EndGroup();

  Separator();

  // Recently used colors
  Text("%s", tr("Recently Used Colors"));
  for (int i = 0; i < static_cast<int>(recently_used_colors_.size()); i++) {
    gui::IdScope recent_scope(i);
    if (i % 8 != 0)
      SameLine();
    ImVec4 displayColor =
        gui::ConvertSnesColorToImVec4(recently_used_colors_[i]);
    if (ImGui::ColorButton("##recent", displayColor)) {
      // Set as current color
      current_color_ = recently_used_colors_[i];
    }
  }

  EndChild();
}

/**
 * @brief Draw custom palette editor with enhanced ROM hacking features
 *
 * Enhanced Features:
 * - Drag-and-drop color reordering
 * - Context menu for each color with advanced options
 * - Export/import functionality for palette sharing
 * - Integration with recently used colors
 * - Undo/redo support for palette modifications
 *
 * Performance Notes:
 * - Efficient color conversion caching
 * - Minimal redraws with dirty region tracking
 * - Batch operations for multiple color changes
 */
void PaletteEditor::DrawCustomPalette() {
  if (BeginChild("ColorPalette", ImVec2(0, 40), ImGuiChildFlags_None,
                 ImGuiWindowFlags_HorizontalScrollbar)) {
    for (int i = 0; i < static_cast<int>(custom_palette_.size()); i++) {
      gui::IdScope custom_scope(i);
      if (i > 0)
        SameLine(0.0f, GetStyle().ItemSpacing.y);

      // Enhanced color button with context menu and drag-drop support
      ImVec4 displayColor = gui::ConvertSnesColorToImVec4(custom_palette_[i]);
      bool open_color_picker = ImGui::ColorButton(
          absl::StrFormat("##customPal%d", i).c_str(), displayColor);
      const ImVec2 swatch_min = ImGui::GetItemRectMin();
      const ImVec2 swatch_max = ImGui::GetItemRectMax();
      if (ImGui::IsItemHovered() &&
          ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
        open_color_picker = true;
      }

      if (open_color_picker) {
        current_color_ = custom_palette_[i];
        edit_palette_index_ = i;
        ImGui::OpenPopup(gui::MakePopupId(gui::EditorNames::kPalette,
                                          "CustomPaletteColorEdit")
                             .c_str());
      }

      if (DrawCustomColorContextMenu(
              custom_palette_, i,
              [this](const SnesColor& c) { AddRecentlyUsedColor(c); })) {
        break;
      }

      if (AcceptImGuiColorDrop(&custom_palette_[i], swatch_min, swatch_max)) {
        AddRecentlyUsedColor(custom_palette_[i]);
      }
    }

    SameLine();
    if (ImGui::Button("+")) {
      custom_palette_.push_back(SnesColor(0x7FFF));
    }

    SameLine();
    if (ImGui::Button(tr("Clear"))) {
      custom_palette_.clear();
    }

    SameLine();
    if (ImGui::Button(tr("Export"))) {
      std::string clipboard;
      for (const auto& color : custom_palette_) {
        clipboard += absl::StrFormat("$%04X,", color.snes());
      }
      SetClipboardText(clipboard.c_str());
    }
  }
  EndChild();

  // Color picker popup for custom palette editing
  if (ImGui::BeginPopup(
          gui::MakePopupId(gui::EditorNames::kPalette, "CustomPaletteColorEdit")
              .c_str())) {
    if (edit_palette_index_ >= 0 &&
        edit_palette_index_ < static_cast<int>(custom_palette_.size())) {
      if (gui::SnesColorEdit4(
              "Edit Color", &custom_palette_[edit_palette_index_],
              kColorPopupFlags | ImGuiColorEditFlags_PickerHueWheel)) {
        // Color was changed, add to recently used
        AddRecentlyUsedColor(custom_palette_[edit_palette_index_]);
      }
    }
    ImGui::EndPopup();
  }
}

absl::Status PaletteEditor::DrawPaletteGroup(int category,
                                             bool /*right_side*/) {
  if (!rom()->is_loaded() || !game_data()) {
    return absl::NotFoundError("ROM not open, no palettes to display");
  }

  auto palette_group_name = kPaletteGroupNames[category];
  gfx::PaletteGroup* palette_group =
      game_data()->palette_groups.get_group(palette_group_name.data());
  const int size = static_cast<int>(palette_group->size());

  for (int j = 0; j < size; j++) {
    gfx::SnesPalette* palette = palette_group->mutable_palette(j);
    const int pal_size = static_cast<int>(palette->size());

    BeginGroup();

    {
      gui::IdScope pal_scope(j);
      BeginGroup();
      rom()->resource_label()->SelectableLabelWithNameEdit(
          false, palette_group_name.data(), /*key=*/std::to_string(j),
          "Unnamed Palette");
      EndGroup();

      for (int n = 0; n < pal_size; n++) {
        gui::IdScope color_scope(n);
        if (n > 0 && n % 8 != 0)
          SameLine(0.0f, 2.0f);

        auto popup_id =
            absl::StrCat(kPaletteCategoryNames[category].data(), j, "_", n);

        ImVec4 displayColor = gui::ConvertSnesColorToImVec4((*palette)[n]);
        if (ImGui::ColorButton(popup_id.c_str(), displayColor)) {
          current_color_ = (*palette)[n];
          AddRecentlyUsedColor(current_color_);
        }
        const ImVec2 swatch_min = ImGui::GetItemRectMin();
        const ImVec2 swatch_max = ImGui::GetItemRectMax();
        if (ImGui::IsItemHovered() &&
            ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
          current_color_ = (*palette)[n];
          AddRecentlyUsedColor(current_color_);
          OpenPopup(popup_id.c_str());
        }
        {
          const SnesColor original_color = (*palette)[n];
          if (AcceptImGuiColorDrop(&(*palette)[n], swatch_min, swatch_max)) {
            history_.RecordChange(
                /*group_name=*/std::string(kPaletteGroupNames[category]),
                /*palette_index=*/j, /*color_index=*/n, original_color,
                (*palette)[n]);
            (*palette)[n].set_modified(true);
            AddRecentlyUsedColor((*palette)[n]);
          }
        }

        if (BeginPopupContextItem(popup_id.c_str())) {
          RETURN_IF_ERROR(HandleColorPopup(*palette, category, j, n))
        }
      }
    }
    EndGroup();

    if (j < size - 1) {
      Separator();
    }
  }
  return absl::OkStatus();
}

void PaletteEditor::AddRecentlyUsedColor(const SnesColor& color) {
  // Check if color already exists in recently used
  auto it = std::find_if(
      recently_used_colors_.begin(), recently_used_colors_.end(),
      [&color](const SnesColor& c) { return c.snes() == color.snes(); });

  // If found, remove it to re-add at front
  if (it != recently_used_colors_.end()) {
    recently_used_colors_.erase(it);
  }

  // Add at front
  recently_used_colors_.insert(recently_used_colors_.begin(), color);

  // Limit size
  if (recently_used_colors_.size() > 16) {
    recently_used_colors_.pop_back();
  }
}

absl::Status PaletteEditor::HandleColorPopup(gfx::SnesPalette& palette, int i,
                                             int j, int n) {
  auto col = gfx::ToFloatArray(palette[n]);
  auto original_color = palette[n];

  if (gui::SnesColorEdit4("Edit Color", &palette[n], kColorPopupFlags)) {
    history_.RecordChange(/*group_name=*/std::string(kPaletteGroupNames[i]),
                          /*palette_index=*/j, /*color_index=*/n,
                          original_color, palette[n]);
    palette[n].set_modified(true);

    // Add to recently used colors
    AddRecentlyUsedColor(palette[n]);
  }

  // Color information display
  char buf[64];
  int cr = F32_TO_INT8_SAT(col[0]);
  int cg = F32_TO_INT8_SAT(col[1]);
  int cb = F32_TO_INT8_SAT(col[2]);

  Text(tr("RGB: %d, %d, %d"), cr, cg, cb);
  Text(tr("SNES: $%04X"), palette[n].snes());

  Separator();

  if (ImGui::BeginMenu(ICON_MD_CONTENT_COPY " Copy as")) {
    gui::SnesColorCopyMenuItems(palette[n]);
    CustomFormatString(buf, IM_ARRAYSIZE(buf), "(%.3ff, %.3ff, %.3ff)", col[0],
                       col[1], col[2]);
    if (ImGui::MenuItem(ICON_MD_CONTENT_COPY " Copy as Float", buf)) {
      SetClipboardText(buf);
    }
    ImGui::EndMenu();
  }

  // Add a button to add this color to custom palette
  if (ImGui::MenuItem(ICON_MD_ADD " Add to Custom Palette")) {
    custom_palette_.push_back(palette[n]);
  }

  EndPopup();
  return absl::OkStatus();
}

absl::Status PaletteEditor::EditColorInPalette(gfx::SnesPalette& palette,
                                               int index) {
  if (index < 0 || index >= static_cast<int>(palette.size())) {
    return absl::InvalidArgumentError("Index out of bounds");
  }

  // Get the current color
  auto color = palette[index];
  auto currentColor = color.rgb();
  if (ColorPicker4("Color Picker", (float*)&palette[index])) {
    // The color was modified, update it in the palette
    palette[index] = gui::ConvertImVec4ToSnesColor(currentColor);

    // Add to recently used colors
    AddRecentlyUsedColor(palette[index]);
  }
  return absl::OkStatus();
}

absl::Status PaletteEditor::ResetColorToOriginal(
    gfx::SnesPalette& palette, int index,
    const gfx::SnesPalette& originalPalette) {
  if (index < 0 || index >= static_cast<int>(palette.size()) ||
      index >= static_cast<int>(originalPalette.size())) {
    return absl::InvalidArgumentError("Index out of bounds");
  }
  auto color = originalPalette[index];
  auto originalColor = color.rgb();
  palette[index] = gui::ConvertImVec4ToSnesColor(originalColor);
  return absl::OkStatus();
}

// ============================================================================
// Panel-Based UI Methods
// ============================================================================

namespace {
std::string ToLowerAscii(std::string_view text) {
  std::string out(text);
  std::transform(out.begin(), out.end(), out.begin(), [](unsigned char c) {
    return static_cast<char>(std::tolower(c));
  });
  return out;
}

bool ContainsInsensitive(std::string_view haystack, std::string_view needle) {
  if (needle.empty()) {
    return true;
  }
  return ToLowerAscii(haystack).find(ToLowerAscii(needle)) != std::string::npos;
}
}  // namespace

void PaletteEditor::DrawControlPanel() {
  auto& manager = gfx::PaletteManager::Get();
  if (!game_data() || !manager.IsManaging(game_data())) {
    ImGui::TextDisabled(
        "%s",
        tr("Palette controls are unavailable for an inactive ROM session."));
    return;
  }
  RefreshPanelReferences();
  RefreshPaletteCatalogIfChanged();
  RefreshPalettePresetsIfChanged();
  const size_t modified_count = manager.GetModifiedColorCount();
  const bool pending =
      manager.HasUnsavedChanges() || (rom_ && rom_->dirty()) || catalog_dirty_;
  const bool can_save = pending && dependencies_.window_manager != nullptr;
  {
    gui::DisabledScope disabled_save(!can_save);
    const bool save = ImGui::Button(ICON_MD_SAVE " Save ROM");
    gui::AutoRegisterLastItem("button", "Save ROM");
    if (save)
      dependencies_.window_manager->TriggerSaveRom();
  }
  if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
    const char* tip =
        can_save ? tr("Save through the application, including pending editor "
                      "changes.")
                 : (!dependencies_.window_manager
                        ? tr("Disabled: application save handler unavailable.")
                        : tr("Disabled: no unsaved palette or ROM changes to "
                             "save."));
    ImGui::SetTooltip("%s", tip);
  }
  ImGui::SameLine();
  const bool can_undo = CanUndo();
  {
    gui::DisabledScope disabled_undo(!can_undo);
    if (gui::ThemedIconButton(ICON_MD_UNDO, "Undo palette edit")) {
      if (auto st = Undo(); !st.ok() && dependencies_.toast_manager) {
        dependencies_.toast_manager->Show(std::string(st.message()),
                                          ToastType::kError);
      }
    }
    gui::AutoRegisterLastItem("button", "Undo palette edit");
  }
  if (!can_undo && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
    ImGui::SetTooltip("%s", tr("Disabled: no palette edits to undo."));
  }
  ImGui::SameLine();
  const bool can_redo = CanRedo();
  {
    gui::DisabledScope disabled_redo(!can_redo);
    if (gui::ThemedIconButton(ICON_MD_REDO, "Redo palette edit")) {
      if (auto st = Redo(); !st.ok() && dependencies_.toast_manager) {
        dependencies_.toast_manager->Show(std::string(st.message()),
                                          ToastType::kError);
      }
    }
    gui::AutoRegisterLastItem("button", "Redo palette edit");
  }
  if (!can_redo && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
    ImGui::SetTooltip("%s", tr("Disabled: no undone palette edits to redo."));
  }
  ImGui::SameLine();
  if (gui::ThemedIconButton(ICON_MD_MORE_HORIZ, "Palette tools"))
    ImGui::OpenPopup("PaletteTools");
  gui::AutoRegisterLastItem("button", "Palette tools");
  bool discard_requested = false;
  if (ImGui::BeginPopup("PaletteTools")) {
    if (ImGui::MenuItem(tr("Refresh editor previews"))) {
      const auto result = manager.ApplyPreviewChanges();
      if (!result.ok() && dependencies_.toast_manager)
        dependencies_.toast_manager->Show(std::string(result.message()),
                                          ToastType::kError);
    }
    if (!catalog_path_.empty() &&
        ImGui::MenuItem(tr("Save palette labels to catalog"), nullptr, false,
                        catalog_dirty_ || palette_catalog_.has_value())) {
      const auto st = SavePaletteCatalog();
      if (dependencies_.toast_manager) {
        dependencies_.toast_manager->Show(
            st.ok() ? "Saved palette_catalog.json." : std::string(st.message()),
            st.ok() ? ToastType::kSuccess : ToastType::kError);
      }
    }
    if (!catalog_path_.empty() &&
        ImGui::MenuItem(tr("Reload palette catalog"))) {
      (void)ReloadPaletteCatalog();
    }
    if (ImGui::MenuItem(tr("Discard palette changes..."), nullptr, false,
                        manager.HasUnsavedChanges()))
      discard_requested = true;
    gui::AutoRegisterLastItem("menu", "Discard palette changes");
    ImGui::Separator();
    if (ImGui::MenuItem(tr("Color reference")))
      dependencies_.window_manager->OpenWindow(dependencies_.session_id,
                                               "palette.quick_access");
    if (ImGui::MenuItem(tr("Custom swatches")))
      dependencies_.window_manager->OpenWindow(dependencies_.session_id,
                                               "palette.custom");
    ImGui::EndPopup();
  }
  if (discard_requested)
    ImGui::OpenPopup("Discard palette changes?###ConfirmPaletteDiscard");
  if (ImGui::BeginPopupModal("Discard palette changes?###ConfirmPaletteDiscard",
                             nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
    ImGui::Text(tr("Discard changes to %zu colors?"), modified_count);
    if (ImGui::Button(tr("Discard"))) {
      manager.DiscardAllChanges();
      ImGui::CloseCurrentPopup();
    }
    ImGui::SameLine();
    if (ImGui::Button(tr("Cancel")))
      ImGui::CloseCurrentPopup();
    gui::AutoRegisterLastItem("button", "Cancel discard");
    ImGui::EndPopup();
  }
  ImGui::SameLine();
  if (modified_count)
    ImGui::TextDisabled(tr("%zu edited colors"), modified_count);
  else if (catalog_dirty_)
    ImGui::TextColored(gui::GetPrimaryVec4(), "%s",
                       tr("Palette labels pending save"));
  else
    ImGui::TextDisabled("%s", pending ? tr("ROM has unsaved changes")
                                      : tr("No pending palette edits"));
  ImGui::Separator();

  if (ImGui::RadioButton(tr("Palettes"), control_tab_ == 0))
    control_tab_ = 0;
  gui::AutoRegisterLastItem("radio", "Palettes");
  ImGui::SameLine();
  if (ImGui::RadioButton(tr("Presets"), control_tab_ == 1))
    control_tab_ = 1;
  gui::AutoRegisterLastItem("radio", "Presets");
  ImGui::SameLine();
  if (ImGui::RadioButton(tr("Catalog"), control_tab_ == 2))
    control_tab_ = 2;
  gui::AutoRegisterLastItem("radio", "Catalog");
  ImGui::Separator();
  if (control_tab_ == 1) {
    DrawPalettePresets();
    return;
  }
  if (control_tab_ == 2) {
    DrawPaletteCatalog();
    return;
  }

  const float nav_width =
      std::clamp(ImGui::GetContentRegionAvail().x * 0.27f,
                 ImGui::GetFontSize() * 12.0f, ImGui::GetFontSize() * 19.0f);
  ImGui::BeginChild("PaletteNavColumn", ImVec2(nav_width, 0));
  DrawSearchBar();
  const bool searching = search_buffer_[0] != '\0';
  const float groups_height =
      searching ? std::min(ImGui::GetContentRegionAvail().y * 0.34f,
                           ImGui::GetTextLineHeightWithSpacing() * 11.0f)
                : std::min(ImGui::GetContentRegionAvail().y * 0.58f,
                           ImGui::GetTextLineHeightWithSpacing() * 21.5f);
  ImGui::BeginChild("PaletteGroups", ImVec2(0, groups_height));
  DrawCategorizedPaletteList();
  ImGui::EndChild();
  ImGui::Separator();
  ImGui::BeginChild("GroupPalettes", ImVec2(0, 0));
  DrawGroupPalettesOrSearchResults();
  ImGui::EndChild();
  ImGui::EndChild();

  ImGui::SameLine();
  ImGui::BeginChild("PaletteSelection", ImVec2(0, 0), ImGuiChildFlags_None,
                    ImGuiWindowFlags_AlwaysVerticalScrollbar);
  if (auto* panel = GetPanelForGroup(selected_group_)) {
    ImGui::TextUnformatted(GetGroupDisplayName(selected_group_).c_str());
    ImGui::SameLine();
    if (gui::ThemedIconButton(ICON_MD_OPEN_IN_NEW, "Open comparison window"))
      dependencies_.window_manager->OpenWindow(dependencies_.session_id,
                                               panel->GetId());
    gui::AutoRegisterLastItem("button", "Open comparison window");
    panel->SetFilterQuery(search_buffer_);
    {
      gui::IdScope group_scope(selected_group_.c_str());
      panel->DrawEmbedded();
    }
  }
  ImGui::EndChild();
}

void PaletteEditor::DrawQuickAccessPanel() {
  // Current color picker with side-by-side comparison & tabular readouts
  ImGui::BeginGroup();
  ImGui::Text("%s", tr("Current Color"));
  if (!current_color_original_.has_value()) {
    current_color_original_ = current_color_;
  }
  if (gui::DrawColorBeforeAfterComparison(
          "##QuickAccessCompare", *current_color_original_, current_color_)) {
    current_color_ = *current_color_original_;
  }
  gui::SnesColorEdit4("##CurrentColorPicker", &current_color_,
                      kColorPopupFlags);

  gui::DrawPaletteColorReadout(current_color_);
  const gui::PaletteColorReadout readout =
      gui::FormatPaletteColorReadout(current_color_);

  if (ImGui::Button(tr("Copy SNES Hex"), ImVec2(-1, 0))) {
    SetClipboardText(readout.snes_hex.c_str());
  }
  ImGui::EndGroup();

  ImGui::Separator();

  // Recently used colors
  ImGui::Text("%s", tr("Recently Used Colors"));
  if (recently_used_colors_.empty()) {
    ImGui::TextDisabled("%s", tr("No recently used colors yet"));
  } else {
    for (int i = 0; i < static_cast<int>(recently_used_colors_.size()); i++) {
      gui::IdScope recent_scope(i);
      if (i % 8 != 0)
        SameLine();
      ImVec4 displayColor =
          gui::ConvertSnesColorToImVec4(recently_used_colors_[i]);
      if (ImGui::ColorButton("##recent", displayColor, kPalButtonFlags,
                             ImVec2(28, 28))) {
        // Set as current color and update comparison baseline
        current_color_ = recently_used_colors_[i];
        current_color_original_ = current_color_;
      }
      if (ImGui::IsItemHovered()) {
        const auto tip =
            gui::FormatPaletteColorReadout(recently_used_colors_[i]);
        gui::ScopedTabularFont tabular_font;
        ImGui::SetTooltip("%s  |  %s  |  %s", tip.snes_hex.c_str(),
                          tip.rgb888_text.c_str(), tip.oklab_l_text.c_str());
      }
    }
  }
}

void PaletteEditor::DrawCustomPalettePanel() {
  ImGui::TextWrapped("%s",
                     tr("Create your own custom color palette for reference. "
                        "Colors can be added from any palette group or created "
                        "from scratch."));

  ImGui::Separator();

  // Custom palette color grid
  if (custom_palette_.empty()) {
    ImGui::TextDisabled("%s", tr("Your custom palette is empty."));
    ImGui::Text("%s",
                tr("Click + to add colors or drag colors from any palette."));
  } else {
    for (int i = 0; i < static_cast<int>(custom_palette_.size()); i++) {
      gui::IdScope custom_scope(i);
      if (i > 0 && i % 16 != 0)
        SameLine(0.0f, 2.0f);

      // Enhanced color button with context menu and drag-drop support
      ImVec4 displayColor = gui::ConvertSnesColorToImVec4(custom_palette_[i]);
      bool open_color_picker =
          ImGui::ColorButton(absl::StrFormat("##customPal%d", i).c_str(),
                             displayColor, kPalButtonFlags, ImVec2(28, 28));
      const ImVec2 swatch_min = ImGui::GetItemRectMin();
      const ImVec2 swatch_max = ImGui::GetItemRectMax();
      if (ImGui::IsItemHovered() &&
          ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
        open_color_picker = true;
      }

      if (open_color_picker) {
        current_color_ = custom_palette_[i];
        current_color_original_ = custom_palette_[i];
        custom_edit_original_color_ = custom_palette_[i];
        edit_palette_index_ = i;
        ImGui::OpenPopup(gui::MakePopupId(gui::EditorNames::kPalette,
                                          "PanelCustomPaletteColorEdit")
                             .c_str());
      }

      if (DrawCustomColorContextMenu(
              custom_palette_, i,
              [this](const SnesColor& c) { AddRecentlyUsedColor(c); })) {
        break;
      }

      if (AcceptImGuiColorDrop(&custom_palette_[i], swatch_min, swatch_max)) {
        AddRecentlyUsedColor(custom_palette_[i]);
      }
    }
  }

  ImGui::Separator();

  // Buttons for palette management
  if (ImGui::Button(ICON_MD_ADD " Add Color")) {
    custom_palette_.push_back(SnesColor(0x7FFF));
  }

  const bool empty_custom = custom_palette_.empty();
  ImGui::SameLine();
  {
    gui::DisabledScope disabled_clear(empty_custom);
    if (ImGui::Button(ICON_MD_DELETE " Clear All")) {
      custom_palette_.clear();
    }
  }
  if (empty_custom &&
      ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
    ImGui::SetTooltip("%s", tr("Disabled: custom palette is already empty."));
  }

  ImGui::SameLine();
  {
    gui::DisabledScope disabled_export(empty_custom);
    if (ImGui::Button(ICON_MD_CONTENT_COPY " Export")) {
      std::string clipboard;
      for (const auto& color : custom_palette_) {
        clipboard += absl::StrFormat("$%04X,", color.snes());
      }
      if (!clipboard.empty()) {
        clipboard.pop_back();  // Remove trailing comma
      }
      SetClipboardText(clipboard.c_str());
    }
  }
  if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
    ImGui::SetTooltip(
        "%s", empty_custom
                  ? tr("Disabled: add at least one color before exporting.")
                  : tr("Copy palette as comma-separated SNES values"));
  }

  // Color picker popup for custom palette editing
  if (ImGui::BeginPopup(gui::MakePopupId(gui::EditorNames::kPalette,
                                         "PanelCustomPaletteColorEdit")
                            .c_str())) {
    if (edit_palette_index_ >= 0 &&
        edit_palette_index_ < static_cast<int>(custom_palette_.size())) {
      const SnesColor orig = custom_edit_original_color_.value_or(
          custom_palette_[edit_palette_index_]);
      if (gui::DrawColorBeforeAfterComparison(
              "##CustomPopupCompare", orig,
              custom_palette_[edit_palette_index_])) {
        custom_palette_[edit_palette_index_] = orig;
      }
      if (gui::SnesColorEdit4(
              "Edit Color", &custom_palette_[edit_palette_index_],
              kColorPopupFlags | ImGuiColorEditFlags_PickerHueWheel)) {
        // Color was changed, add to recently used
        AddRecentlyUsedColor(custom_palette_[edit_palette_index_]);
      }
      gui::DrawPaletteColorReadout(custom_palette_[edit_palette_index_]);
    }
    ImGui::EndPopup();
  }
}

PaletteGroupPanel* PaletteEditor::GetPanelForGroup(const std::string& group) {
  if (group == "ow_main")
    return ow_main_panel_;
  if (group == "ow_aux")
    return ow_aux_panel_;
  if (group == "ow_animated")
    return ow_anim_panel_;
  if (group == "dungeon_main")
    return dungeon_main_panel_;
  if (group == "global_sprites")
    return sprite_global_panel_;
  if (group == "sprites_aux1")
    return sprite_aux1_panel_;
  if (group == "sprites_aux2")
    return sprite_aux2_panel_;
  if (group == "sprites_aux3")
    return sprite_aux3_panel_;
  if (group == "armors")
    return equipment_panel_;
  if (group == "hud")
    return hud_panel_;
  if (group == "swords")
    return swords_panel_;
  if (group == "shields")
    return shields_panel_;
  if (group == "grass")
    return grass_panel_;
  if (group == "3d_object")
    return object_3d_panel_;
  if (group == "ow_mini_map")
    return ow_mini_map_panel_;
  return nullptr;
}

void PaletteEditor::JumpToPalette(const std::string& group_name,
                                  int palette_index) {
  if (!dependencies_.window_manager)
    return;
  RefreshPanelReferences();
  if (auto* panel = GetPanelForGroup(group_name)) {
    selected_group_ = group_name;
    panel->SetSelectedPaletteIndex(palette_index);
    dependencies_.window_manager->OpenWindow(dependencies_.session_id,
                                             "palette.control_panel");
  }
}

absl::Status PaletteEditor::OpenGroupPanelFloating(
    const std::string& group_name, int palette_index, int color_index) {
  auto* window_manager = dependencies_.window_manager;
  if (window_manager == nullptr) {
    return absl::FailedPreconditionError("Window manager is unavailable");
  }
  RefreshPanelReferences();
  auto* panel = GetPanelForGroup(group_name);
  if (panel == nullptr) {
    return absl::InvalidArgumentError(
        absl::StrFormat("Unknown palette group '%s'", group_name));
  }
  selected_group_ = group_name;
  panel->SetSelectedPaletteIndex(palette_index);
  if (color_index >= 0) {
    panel->SetSelectedColorIndex(color_index);
  }
  const std::string panel_id = "palette." + group_name;
  const size_t session_id = dependencies_.session_id;
  window_manager->SetWindowPinned(session_id, panel_id, true);
  if (!window_manager->IsWindowOpen(session_id, panel_id)) {
    if (!window_manager->OpenWindowFloating(session_id, panel_id)) {
      window_manager->OpenWindow(session_id, panel_id);
    }
  } else {
    window_manager->OpenWindow(session_id, panel_id);
  }
  return absl::OkStatus();
}

// ============================================================================
// Category and Search UI Methods
// ============================================================================

void PaletteEditor::DrawSearchBar() {
  if (focus_search_) {
    ImGui::SetKeyboardFocusHere();
    focus_search_ = false;
  }
  gui::SearchBox("##PaletteSearch", search_buffer_, sizeof(search_buffer_),
                 tr("Search name, row, $hex..."), -1.0f);
}

bool PaletteEditor::PaletteMatchesFilter(const std::string& group_name,
                                         int palette_index,
                                         std::string_view query,
                                         int* matched_row_out) const {
  if (query.empty()) {
    return true;
  }
  const std::string hex_tokens =
      absl::StrFormat("%d %02x $%02x 0x%02x", palette_index, palette_index,
                      palette_index, palette_index);
  if (ContainsInsensitive(hex_tokens, query) ||
      ContainsInsensitive(GetPaletteLabel(group_name, palette_index), query)) {
    return true;
  }
  const int rows = core::PaletteCatalog::DefaultSubpaletteCount(group_name);
  for (int r = 0; r < rows; ++r) {
    if (ContainsInsensitive(GetSubpaletteLabel(group_name, palette_index, r),
                            query) ||
        ContainsInsensitive(absl::StrFormat("row %d r%d", r + 1, r + 1),
                            query)) {
      if (matched_row_out) {
        *matched_row_out = r;
      }
      return true;
    }
  }
  return false;
}

bool PaletteEditor::PassesSearchFilter(const std::string& group_name) const {
  if (search_buffer_[0] == '\0')
    return true;

  if (gui::FuzzyMatch(search_buffer_, group_name) ||
      gui::FuzzyMatch(search_buffer_, GetGroupDisplayName(group_name))) {
    return true;
  }
  if (game_data()) {
    if (const auto* pal_group =
            game_data()->palette_groups.get_group(group_name)) {
      for (int i = 0; i < static_cast<int>(pal_group->size()); ++i) {
        if (PaletteMatchesFilter(group_name, i, search_buffer_)) {
          return true;
        }
      }
    }
  }
  return false;
}

void PaletteEditor::DrawCategorizedPaletteList() {
  for (const auto& category : GetPaletteCategories()) {
    bool heading_drawn = false;
    for (const auto& group : category.group_names) {
      if (!GetPanelForGroup(group) || !PassesSearchFilter(group))
        continue;
      if (!heading_drawn) {
        ImGui::TextDisabled("%s", category.display_name.c_str());
        heading_drawn = true;
      }
      const std::string display = GetGroupDisplayName(group);
      const bool selected = (selected_group_ == group);
      const bool modified = gfx::PaletteManager::Get().IsGroupModified(group);
      std::string label = display;
      if (game_data()) {
        if (const auto* pal_group =
                game_data()->palette_groups.get_group(group)) {
          label = absl::StrFormat("%s (%zu)", display, pal_group->size());
        }
      }
      if (modified)
        label += " *";

      const float avail_w = std::max(40.0f, ImGui::GetContentRegionAvail().x);
      const std::string visible_label =
          palette_utility::EllipsizeTextToWidth(label, avail_w);
      std::optional<gui::StyleColorGuard> active_guard;
      if (selected) {
        active_guard.emplace(ImGuiCol_Text, gui::GetPrimaryVec4());
      }
      if (ImGui::Selectable(
              absl::StrFormat("%s##Group_%s", visible_label, group).c_str(),
              selected, ImGuiSelectableFlags_None, ImVec2(avail_w, 0.0f)))
        selected_group_ = group;
      gui::AutoRegisterLastItem("selectable", display);
      if (visible_label != label && ImGui::IsItemHovered()) {
        ImGui::SetTooltip("%s", label.c_str());
      }
    }
  }
}

void PaletteEditor::DrawGroupPalettesOrSearchResults() {
  if (!game_data()) {
    return;
  }
  const std::string query(search_buffer_);
  const bool searching = !query.empty();

  struct PaletteListItem {
    std::string group;
    int index = 0;
    int matched_row = -1;
  };
  std::vector<PaletteListItem> items;

  if (searching) {
    for (const auto& category : GetPaletteCategories()) {
      for (const auto& group : category.group_names) {
        if (!GetPanelForGroup(group)) {
          continue;
        }
        const auto* pal_group = game_data()->palette_groups.get_group(group);
        if (!pal_group) {
          continue;
        }
        const bool group_matched =
            gui::FuzzyMatch(query, group) ||
            gui::FuzzyMatch(query, GetGroupDisplayName(group));
        for (int i = 0; i < static_cast<int>(pal_group->size()); ++i) {
          int matched_row = -1;
          if (group_matched ||
              PaletteMatchesFilter(group, i, query, &matched_row)) {
            items.push_back({group, i, matched_row});
          }
        }
      }
    }
    ImGui::TextDisabled(tr("Matches (%zu)"), items.size());
  } else {
    if (const auto* pal_group =
            game_data()->palette_groups.get_group(selected_group_)) {
      for (int i = 0; i < static_cast<int>(pal_group->size()); ++i) {
        items.push_back({selected_group_, i, -1});
      }
    }
    ImGui::TextDisabled(tr("Palettes (%zu)"), items.size());
  }

  auto* active_panel = GetPanelForGroup(selected_group_);
  const int active_index =
      active_panel ? active_panel->GetSelectedPaletteIndex() : -1;

  for (const auto& item : items) {
    gui::IdScope row_scope(item.group.c_str());
    gui::IdScope idx_scope(item.index);
    const auto* pal_group = game_data()->palette_groups.get_group(item.group);
    if (!pal_group || item.index < 0 ||
        item.index >= static_cast<int>(pal_group->size())) {
      continue;
    }

    const bool is_selected =
        (item.group == selected_group_ && item.index == active_index);
    const bool is_modified =
        gfx::PaletteManager::Get().IsPaletteModified(item.group, item.index);
    const bool is_custom = HasCustomPaletteLabel(item.group, item.index);
    const std::string pal_name = GetPaletteLabel(item.group, item.index);

    if (list_rename_group_ == item.group && list_rename_index_ == item.index) {
      const float icon_w = ImGui::GetFrameHeight();
      const float spacing = ImGui::GetStyle().ItemSpacing.x;
      ImGui::SetNextItemWidth(std::max(
          48.0f,
          ImGui::GetContentRegionAvail().x - (icon_w * 2.0f + spacing * 2.0f)));
      if (focus_list_rename_) {
        ImGui::SetKeyboardFocusHere();
        focus_list_rename_ = false;
      }
      const bool enter = ImGui::InputText(
          "##ListPalRename", list_rename_buf_, sizeof(list_rename_buf_),
          ImGuiInputTextFlags_EnterReturnsTrue |
              ImGuiInputTextFlags_AutoSelectAll);
      const bool esc =
          ImGui::IsItemFocused() && ImGui::IsKeyPressed(ImGuiKey_Escape, false);
      ImGui::SameLine();
      const bool ok_btn =
          gui::ThemedIconButton(ICON_MD_CHECK, "Save palette name");
      ImGui::SameLine();
      const bool cancel_btn =
          gui::ThemedIconButton(ICON_MD_CLOSE, "Cancel rename");
      if (enter || ok_btn) {
        const auto st =
            SetPaletteLabel(item.group, item.index, list_rename_buf_);
        if (!st.ok() && dependencies_.toast_manager) {
          dependencies_.toast_manager->Show(std::string(st.message()),
                                            ToastType::kError);
        }
        list_rename_index_ = -1;
      } else if (esc || cancel_btn) {
        list_rename_index_ = -1;
      }
      continue;
    }

    palette_utility::DrawCompactSwatchStrip(pal_group->palette_ref(item.index),
                                            4, ImVec2(9, 9));
    ImGui::SameLine();

    std::string row_text =
        searching
            ? absl::StrFormat("%s $%02X %s", GetGroupDisplayName(item.group),
                              item.index, pal_name)
            : absl::StrFormat("$%02X %s", item.index, pal_name);
    if (is_modified) {
      row_text += " *";
    }

    const float avail_w = std::max(40.0f, ImGui::GetContentRegionAvail().x);
    const std::string visible_text =
        palette_utility::EllipsizeTextToWidth(row_text, avail_w);

    std::optional<gui::StyleColorGuard> text_guard;
    if (is_selected || is_custom) {
      text_guard.emplace(ImGuiCol_Text, gui::GetPrimaryVec4());
    }
    if (ImGui::Selectable(
            absl::StrFormat("%s##PalListItem", visible_text).c_str(),
            is_selected, ImGuiSelectableFlags_AllowDoubleClick,
            ImVec2(avail_w, 0.0f))) {
      selected_group_ = item.group;
      if (auto* target_panel = GetPanelForGroup(item.group)) {
        target_panel->SetSelectedPaletteIndex(item.index);
        if (item.matched_row >= 0) {
          target_panel->SetSelectedRowIndex(item.matched_row);
        }
      }
      if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
        list_rename_group_ = item.group;
        list_rename_index_ = item.index;
        focus_list_rename_ = true;
        const size_t n =
            std::min(sizeof(list_rename_buf_) - 1, pal_name.size());
        std::memcpy(list_rename_buf_, pal_name.data(), n);
        list_rename_buf_[n] = '\0';
      }
    }
    if (visible_text != row_text && ImGui::IsItemHovered()) {
      ImGui::SetTooltip("%s", row_text.c_str());
    }
    if (ImGui::BeginPopupContextItem("PalListCtx")) {
      if (ImGui::MenuItem(tr("Rename palette..."), "Double-click")) {
        list_rename_group_ = item.group;
        list_rename_index_ = item.index;
        focus_list_rename_ = true;
        const size_t n =
            std::min(sizeof(list_rename_buf_) - 1, pal_name.size());
        std::memcpy(list_rename_buf_, pal_name.data(), n);
        list_rename_buf_[n] = '\0';
      }
      if (is_custom && ImGui::MenuItem(tr("Reset label to default"))) {
        (void)SetPaletteLabel(item.group, item.index, "");
      }
      ImGui::EndPopup();
    }
    if (item.matched_row >= 0) {
      const std::string match_hint = absl::StrFormat(
          "  -> Row %d: %s", item.matched_row + 1,
          GetSubpaletteLabel(item.group, item.index, item.matched_row));
      const float hint_w = std::max(40.0f, ImGui::GetContentRegionAvail().x);
      const std::string visible_hint =
          palette_utility::EllipsizeTextToWidth(match_hint, hint_w);
      ImGui::TextDisabled("%s", visible_hint.c_str());
      if (visible_hint != match_hint && ImGui::IsItemHovered()) {
        ImGui::SetTooltip("%s", match_hint.c_str());
      }
    }
  }
}

}  // namespace editor
}  // namespace yaze
