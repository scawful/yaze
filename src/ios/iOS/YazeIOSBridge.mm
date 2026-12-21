#import "YazeIOSBridge.h"

#include <algorithm>
#include <string>
#include "app/editor/graphics/graphics_editor.h"
#include "app/editor/palette/palette_editor.h"
#include "app/gfx/resource/arena.h"
#include "app/gfx/util/palette_manager.h"
#include "zelda3/game_data.h"

#include "app/application.h"
#include "app/controller.h"
#include "app/editor/dungeon/dungeon_editor_v2.h"
#include "app/editor/editor.h"
#include "app/editor/dungeon/selectors/object_selector_content.h"
#include "app/editor/overworld/overworld_editor.h"
#include "app/editor/overworld/maps/overworld_property_edit.h"
#include "zelda3/dungeon/dungeon_room_layout.h"
#include "app/editor/editor_manager.h"
#include "app/editor/shell/feedback/toast_manager.h"
#include "app/platform/ios/ios_platform_state.h"
#include "app/platform/sdl_compat.h"
#include "core/hack_manifest.h"
#include "hacks/oracle/oracle_progression.h"
#include "core/project.h"
#include "rom/rom.h"

namespace {
using yaze::editor::DungeonEditorV2;
using yaze::editor::EditorType;
using yaze::editor::GraphicsEditor;
using yaze::editor::PaletteEditor;
using yaze::editor::OverworldEditor;

// Deliberately transient. A new editing session starts Pencil-only.
bool finger_tap_editing = false;

yaze::editor::EditorManager* LocalManager() {
  auto* controller = yaze::Application::Instance().GetController();
  return controller ? controller->editor_manager() : nullptr;
}

yaze::editor::Editor* FocusedEditor() {
  auto* manager = LocalManager();
  return manager && manager->TabletCanvasActive() ? manager->GetCurrentEditor() : nullptr;
}

PaletteEditor* TabletPaletteEditor(yaze::editor::Editor* editor) {
  if (!editor || editor->type() != EditorType::kPalette) return nullptr;
  auto* palettes = static_cast<PaletteEditor*>(editor);
  if (!palettes->game_data() || palettes->audition_state().active ||
      !yaze::gfx::PaletteManager::Get().IsManaging(palettes->game_data())) return nullptr;
  return palettes;
}
}  // namespace

@implementation YazeIOSBridge

// Reuse the desktop property clipboard without requiring a live editor or ROM.
+ (NSDictionary<NSString *, NSNumber *> *)tabletMetadata:(NSDictionary<NSString *, NSNumber *> *)values
                                                source:(NSInteger)source
                                                target:(NSInteger)target
                                              palettes:(BOOL)palettes {
  using Field = yaze::editor::OverworldPropertyField;
  using Scope = yaze::editor::OverworldMapMetadataClipboardScope;
  if (source < 0 || source >= 192 || target < 0 || target >= 192) return @{};
  yaze::editor::OverworldMapMetadataClipboard clip;
  clip.valid = true;
  clip.source_map_id = static_cast<int>(source);
  clip.scope = Scope::kAll;
  clip.area_graphics = values[@"area_graphics"].intValue;
  clip.animated_graphics = values[@"animated_gfx"].intValue;
  clip.sprite_graphics[0] = values[@"sprite_graphics_p0"].intValue;
  clip.area_palette = values[@"area_palette"].intValue;
  clip.main_palette = values[@"main_palette"].intValue;
  clip.area_specific_bg_color = values[@"area_specific_bg_color"].intValue;
  clip.sprite_palette[0] = values[@"sprite_palette_p0"].intValue;
  NSMutableDictionary *result = [NSMutableDictionary dictionary];
  for (const auto& edit : yaze::editor::BuildOverworldMetadataPasteEdits(
           static_cast<int>(target), clip, palettes ? Scope::kPalettes : Scope::kGraphics)) {
    if (edit.index != 0) continue;
    NSString *key = nil;
    switch (edit.field) {
      case Field::kAreaGraphics: key = @"area_graphics"; break;
      case Field::kAnimatedGraphics: key = @"animated_gfx"; break;
      case Field::kSpriteGraphics: key = @"sprite_graphics_p0"; break;
      case Field::kAreaPalette: key = @"area_palette"; break;
      case Field::kMainPalette: key = @"main_palette"; break;
      case Field::kAreaSpecificBgColor: key = @"area_specific_bg_color"; break;
      case Field::kSpritePalette: key = @"sprite_palette_p0"; break;
      default: continue;
    }
    if (values[key]) result[key] = @(edit.value);
  }
  return result;
}


+ (void)loadRomAtPath:(NSString *)path {
  if (!path || path.length == 0) {
    return;
  }
  std::string cpp_path([path UTF8String]);
  yaze::Application::Instance().LoadRom(cpp_path);
}

// nil means the requested project is the active editor session.
+ (NSString *)openProjectAtPath:(NSString *)path {
  auto *controller = yaze::Application::Instance().GetController();
  auto *manager = controller ? controller->editor_manager() : nullptr;
  if (!manager || !path.length) {
    return @"The editor is not ready to open a project.";
  }
  const auto status = manager->OpenRomOrProject(path.UTF8String);
  if (!status.ok()) {
    return [NSString stringWithUTF8String:status.ToString().c_str()] ?:
        @"Yaze could not open this project.";
  }
  if (manager->HasPendingUnsavedSessionAction()) {
    return @"Finish the pending save decision in Yaze.";
  }
  const auto *project = manager->GetCurrentProject();
  auto *rom = controller->GetCurrentRom();
  if (!project || project->filepath.empty() || !rom || !rom->is_loaded()) {
    return @"Finish opening the project in Yaze.";
  }
  NSString *active = [NSString stringWithUTF8String:project->filepath.c_str()];
  NSString *expected = [path.pathExtension.lowercaseString isEqualToString:@"yazeproj"]
      ? [path stringByAppendingPathComponent:@"project.yaze"] : path;
  if (![active.stringByResolvingSymlinksInPath isEqualToString:expected.stringByResolvingSymlinksInPath] &&
      ![active.stringByResolvingSymlinksInPath isEqualToString:path.stringByResolvingSymlinksInPath]) {
    return @"The selected project has not become active.";
  }
  return nil;
}

+ (NSString *)currentRomTitle {
  auto *controller = yaze::Application::Instance().GetController();
  if (!controller) {
    return @"";
  }
  auto *rom = controller->GetCurrentRom();
  if (!rom || !rom->is_loaded()) {
    return @"";
  }
  return [NSString stringWithUTF8String:rom->title().c_str()];
}

+ (void)setOverlayTopInset:(double)inset {
  yaze::platform::ios::SetOverlayTopInset(static_cast<float>(inset));
}

+ (void)setTouchScale:(double)scale {
  yaze::platform::ios::SetTouchScale(static_cast<float>(scale));
}

+ (void)showProjectFileEditor {
  auto *controller = yaze::Application::Instance().GetController();
  if (!controller || !controller->editor_manager()) {
    return;
  }
  controller->editor_manager()->ShowProjectFileEditor();
}

+ (void)showProjectManagement {
  auto *controller = yaze::Application::Instance().GetController();
  if (!controller || !controller->editor_manager()) {
    return;
  }
  controller->editor_manager()->ShowProjectManagement();
}

+ (void)showPanelBrowser {
  auto *controller = yaze::Application::Instance().GetController();
  if (!controller || !controller->editor_manager()) {
    return;
  }
  auto *ui_coordinator = controller->editor_manager()->ui_coordinator();
  if (ui_coordinator) {
    ui_coordinator->ShowWindowBrowser();
  }
}

+ (void)showCommandPalette {
  auto *controller = yaze::Application::Instance().GetController();
  if (!controller || !controller->editor_manager()) {
    return;
  }
  auto *ui_coordinator = controller->editor_manager()->ui_coordinator();
  if (ui_coordinator) {
    ui_coordinator->ShowCommandPalette();
  }
}

// ─── Editor Actions ─────────────────────────────

+ (void)saveRom {
  auto *controller = yaze::Application::Instance().GetController();
  if (!controller || !controller->editor_manager()) {
    return;
  }
  auto status = controller->editor_manager()->SaveRom();
  if (!status.ok()) {
    auto *toast = controller->editor_manager()->toast_manager();
    if (toast) {
      toast->Show(std::string(status.message()),
                  yaze::editor::ToastType::kError);
    }
  }
}

+ (void)undo {
  auto *controller = yaze::Application::Instance().GetController();
  if (!controller || !controller->editor_manager()) {
    return;
  }
  auto *editor = controller->editor_manager()->GetCurrentEditor();
  if (editor) {
    [self finishTabletGesture];
    (void)editor->Undo();
  }
}

+ (void)redo {
  auto *controller = yaze::Application::Instance().GetController();
  if (!controller || !controller->editor_manager()) {
    return;
  }
  auto *editor = controller->editor_manager()->GetCurrentEditor();
  if (editor) {
    [self finishTabletGesture];
    (void)editor->Redo();
  }
}

+ (void)switchToEditor:(NSString *)editorName {
  if (!editorName || editorName.length == 0) {
    return;
  }
  auto *controller = yaze::Application::Instance().GetController();
  if (!controller || !controller->editor_manager()) {
    return;
  }
  [self endTabletCanvas];
  std::string name([editorName UTF8String]);
  for (size_t i = 0; i < yaze::editor::kEditorNames.size(); ++i) {
    if (name == yaze::editor::kEditorNames[i]) {
      controller->editor_manager()->SwitchToEditor(
          static_cast<yaze::editor::EditorType>(i), /*force_visible=*/true);
      return;
    }
  }
}

+ (void)switchToImGuiEditor:(nullable NSString *)editorName
                       roomID:(NSInteger)roomID {
  NSString *copiedEditor = [editorName copy];
  dispatch_async(dispatch_get_main_queue(), ^{
    NSMutableDictionary *info = [NSMutableDictionary dictionaryWithObject:@"imgui" forKey:@"mode"];
    if (copiedEditor.length > 0) {
      info[@"editor"] = copiedEditor;
    }
    if (roomID >= 0) {
      info[@"roomID"] = @(roomID);
    }
    [[NSNotificationCenter defaultCenter] postNotificationName:@"yaze.workspace.switchMode"
                                                        object:nil
                                                      userInfo:info];
  });
}

+ (void)switchToCompanionWorkspace {
  dispatch_async(dispatch_get_main_queue(), ^{
    [[NSNotificationCenter defaultCenter] postNotificationName:@"yaze.workspace.switchMode"
                                                        object:nil
                                                      userInfo:@{@"mode": @"companion"}];
  });
}

+ (NSArray<NSString *> *)availableEditorTypes {
  // Return user-facing editor types (skip Unknown, Hex, Agent, Settings).
  NSMutableArray<NSString *> *result = [NSMutableArray array];
  for (size_t i = 0; i < yaze::editor::kEditorNames.size(); ++i) {
    auto type = static_cast<yaze::editor::EditorType>(i);
    switch (type) {
      case yaze::editor::EditorType::kUnknown:
      case yaze::editor::EditorType::kHex:
      case yaze::editor::EditorType::kAgent:
      case yaze::editor::EditorType::kSettings:
        continue;
      default:
        [result
            addObject:[NSString
                          stringWithUTF8String:yaze::editor::kEditorNames[i]]];
        break;
    }
  }
  return result;
}

+ (BOOL)tabletCanvasActive {
  return FocusedEditor() != nullptr;
}

+ (BOOL)fingerTapEditing {
  return finger_tap_editing;
}

+ (void)setFingerTapEditing:(BOOL)enabled {
  finger_tap_editing = enabled;
}

+ (BOOL)beginTabletCanvas {
  auto* manager = LocalManager();
  auto* editor = manager ? manager->GetCurrentEditor() : nullptr;
  auto* rom = manager ? manager->GetCurrentRom() : nullptr;
  if (!editor || !rom || !rom->is_loaded() || editor->rom() != rom ||
      yaze::zelda3::IsCompiledSplitTableRom(rom->vector())) return NO;
  if (editor->type() == EditorType::kOverworld) {
    auto* map = static_cast<OverworldEditor*>(editor);
    if (!map->CanUseTabletMap() || map->event_overlay_edit_mode()) return NO;
    map->FinishTabletStroke();
    map->SetEditingMode(yaze::editor::EditingMode::DRAW_TILE);
  } else if (editor->type() == EditorType::kDungeon) {
    auto* dungeon = static_cast<DungeonEditorV2*>(editor);
    if (!dungeon->object_selector_panel()) return NO;
    dungeon->FinishTabletStroke();
  } else if (editor->type() == EditorType::kGraphics) {
    auto* graphics = static_cast<GraphicsEditor*>(editor);
    auto* pixels = graphics->pixel_editor();
    auto* target = graphics->state().SourceTarget();
    if (!pixels || !graphics->game_data() ||
        yaze::gfx::Arena::Get().gfx_sheets_owner() != graphics->game_data() ||
        graphics->state().selection.is_floating ||
        pixels->annotation_tool().active() || pixels->IsActiveCanvasPoppedOut() ||
        (target && target->is_4bpp_preview && !graphics->state().active_scratch_asset_id))
      return NO;
    graphics->FinishPixelGesture();
    graphics->SetPixelTool(yaze::editor::PixelTool::kPencil);
  } else if (auto* palettes = TabletPaletteEditor(editor)) {
    const auto [bank, index] = palettes->ActivePresetTarget();
    if (index < 0 || !palettes->TabletPanel(bank)) return NO;
  } else {
    return NO;
  }
  finger_tap_editing = false;
  manager->SetTabletCanvas(true);
  return YES;
}

+ (void)finishTabletGesture {
  auto* editor = FocusedEditor();
  if (!editor) return;
  [[NSNotificationCenter defaultCenter] postNotificationName:@"YazeReleaseTabletPointer"
                                                     object:nil];
  if (editor->type() == EditorType::kOverworld)
    static_cast<OverworldEditor*>(editor)->FinishTabletStroke();
  else if (editor->type() == EditorType::kDungeon)
    static_cast<DungeonEditorV2*>(editor)->FinishTabletStroke();
  else if (editor->type() == EditorType::kGraphics)
    static_cast<GraphicsEditor*>(editor)->FinishPixelGesture();
}

+ (void)endTabletCanvas {
  [self finishTabletGesture];
  if (auto* manager = LocalManager()) manager->SetTabletCanvas(false);
}

+ (NSDictionary<NSString *, NSNumber *> *)tabletContext {
  auto* editor = FocusedEditor();
  if (!editor) return @{};
  if (editor->type() == EditorType::kOverworld) {
    auto* map = static_cast<OverworldEditor*>(editor);
    return @{@"target": @(map->current_map_id()), @"tool": @(map->current_tile16_id()),
             @"count": @(map->DisplayedMapCount()), @"limit": @(map->EditableTile16Count())};
  }
  if (editor->type() == EditorType::kGraphics) {
    const auto& state = static_cast<GraphicsEditor*>(editor)->state();
    return @{@"target": @(state.current_sheet_id), @"tool": @(state.current_color_index),
             @"count": @(yaze::zelda3::kNumGfxSheets), @"limit": @([self tabletInk].count),
             @"session": @(LocalManager()->GetCurrentSessionId()),
             @"scratch": @(state.active_scratch_asset_id.value_or(0)),
             @"isScratch": @(state.active_scratch_asset_id.has_value())};
  }
  if (editor->type() != EditorType::kDungeon) return @{};
  auto* dungeon = static_cast<DungeonEditorV2*>(editor);
  auto* viewer = dungeon->ActiveRoomViewer();
  const auto* obj = viewer ? viewer->object_interaction().GetPlacementPreview() : nullptr;
  return @{@"target": @(dungeon->current_room_id()), @"tool": @(obj ? int(obj->id_) : -1),
           @"session": @(LocalManager()->GetCurrentSessionId()), @"count": @(dungeon->rooms().size())};
}

+ (BOOL)chooseTabletTarget:(NSInteger)target {
  auto* editor = FocusedEditor();
  if (!editor || target < 0 || target >= [self tabletContext][@"count"].integerValue)
    return NO;
  [self finishTabletGesture];
  if (editor->type() == EditorType::kOverworld) {
    static_cast<OverworldEditor*>(editor)->JumpToMap(static_cast<int>(target));
  } else if (editor->type() == EditorType::kGraphics) {
    auto* graphics = static_cast<GraphicsEditor*>(editor);
    if (!yaze::gfx::Arena::Get().gfx_sheets()[target].is_active()) return NO;
    return graphics->OpenSheetPreservingContext(static_cast<int>(target), false).ok();
  } else if (editor->type() == EditorType::kDungeon) {
    auto* dungeon = static_cast<DungeonEditorV2*>(editor);
    if (auto* panel = dungeon->object_selector_panel()) panel->CancelPlacement();
    dungeon->SelectWorkspaceRoom(static_cast<int>(target));
  }
  return YES;
}

+ (BOOL)chooseTabletTool:(NSInteger)tool {
  auto* editor = FocusedEditor();
  if (!editor) return NO;
  [self finishTabletGesture];
  if (editor->type() == EditorType::kOverworld) {
    auto* map = static_cast<OverworldEditor*>(editor);
    if (tool < 0 || tool >= map->EditableTile16Count()) return NO;
    map->RequestTile16Selection(static_cast<int>(tool));
    map->SetEditingMode(yaze::editor::EditingMode::DRAW_TILE);
    return map->current_tile16_id() == tool;
  }
  if (editor->type() == EditorType::kGraphics) {
    auto* graphics = static_cast<GraphicsEditor*>(editor);
    auto* pixels = graphics->pixel_editor();
    if (!pixels || tool < 0 || tool >= 16 || !pixels->CanPickTabletColor(tool)) return NO;
    graphics->mutable_state().current_color_index = static_cast<uint8_t>(tool);
    graphics->SetPixelTool(yaze::editor::PixelTool::kPencil);
    return YES;
  }
  if (editor->type() != EditorType::kDungeon) return NO;
  auto* dungeon = static_cast<DungeonEditorV2*>(editor);
  auto* panel = dungeon->object_selector_panel();
  if (!panel || tool < -1 || tool >= 0xF8) return NO;
  auto* viewer = panel->ResolveCanvasViewer();
  if (!viewer || viewer != dungeon->GetViewerForRoom(dungeon->current_room_id())) return NO;
  panel->CancelPlacement();
  auto& interaction = viewer->object_interaction();
  interaction.CancelReplaceSelection();
  if (tool == -1) return YES;
  panel->SelectObject(static_cast<int>(tool));
  const auto* preview = interaction.GetPlacementPreview();
  return preview && preview->id_ == tool;
}

+ (NSArray<NSNumber *> *)tabletInk {
  auto* editor = FocusedEditor();
  if (!editor || editor->type() != EditorType::kGraphics) return @[];
  auto* pixels = static_cast<GraphicsEditor*>(editor)->pixel_editor();
  if (!pixels) return @[];
  const auto colors = pixels->TabletColors();
  NSMutableArray* inks = [NSMutableArray array];
  for (int i = 0; i < std::min<int>(16, colors.size()); ++i)
    [inks addObject:(pixels->CanPickTabletColor(i) ? @(colors[i].snes()) : @(-1))];
  return inks;
}

+ (NSString *)tabletSourceLabel {
  auto* editor = FocusedEditor();
  if (!editor || editor->type() != EditorType::kGraphics) return @"";
  auto* pixels = static_cast<GraphicsEditor*>(editor)->pixel_editor();
  return pixels ? [NSString stringWithUTF8String:pixels->TabletSourceLabel().c_str()] : @"";
}

+ (NSDictionary<NSString *, id> *)tabletPalette {
  auto* palettes = TabletPaletteEditor(FocusedEditor());
  if (!palettes) return @{};
  const auto [bank, index] = palettes->ActivePresetTarget();
  auto& groups = palettes->game_data()->palette_groups;
  auto* group = groups.get_group(bank);
  auto* panel = palettes->TabletPanel(bank);
  if (!panel || !group || index < 0 || index >= group->size()) return @{};
  const auto& row = group->palette_ref(index);
  if (!row.size()) return @{};
  NSMutableArray* banks = [NSMutableArray array];
  for (const auto* key : yaze::gfx::kPaletteGroupAddressesKeys) {
    const auto* candidate = groups.get_group(key);
    if (candidate && candidate->size() && palettes->TabletPanel(key))
      [banks addObject:[NSString stringWithUTF8String:key]];
  }
  NSMutableArray* colors = [NSMutableArray array];
  for (size_t i = 0; i < row.size(); ++i) [colors addObject:@(row[i].snes())];
  const int selected = std::clamp(panel->GetSelectedColorIndex(), 0, int(row.size()) - 1);
  return @{@"session": @(LocalManager()->GetCurrentSessionId()),
           @"bank": [NSString stringWithUTF8String:bank.c_str()], @"banks": banks,
           @"index": @(index), @"count": @(group->size()), @"columns": @(panel->ColorsPerRow()),
           @"selected": @(selected), @"colors": colors};
}

+ (BOOL)selectTabletBank:(NSString *)bank palette:(NSInteger)palette color:(NSInteger)color {
  auto* palettes = TabletPaletteEditor(FocusedEditor());
  if (!palettes || !bank.length || palette < 0 || color < 0) return NO;
  const std::string key(bank.UTF8String);
  auto* group = palettes->game_data()->palette_groups.get_group(key);
  auto* panel = palettes->TabletPanel(key);
  if (!panel || !group || palette >= group->size() ||
      color >= group->palette_ref(palette).size() || panel->ColorsPerRow() <= 0) return NO;
  palettes->SetSelectedGroup(key);
  panel->SetSelectedPaletteIndex(palette);
  panel->SetSelectedRowIndex(color / panel->ColorsPerRow());
  panel->SetSelectedColorIndex(color);
  return YES;
}

+ (nullable NSString *)changeTabletColor:(NSInteger)value
    snapshot:(NSDictionary<NSString *, id> *)snapshot {
  NSDictionary* live = [self tabletPalette];
  if (!live.count || ![live isEqualToDictionary:snapshot] || value < 0 || value > 0x7fff)
    return @"The palette changed. Check the selection and try again.";
  NSString* bank = live[@"bank"];
  auto status = yaze::gfx::PaletteManager::Get().SetColor(
      bank.UTF8String, [live[@"index"] intValue], [live[@"selected"] intValue],
      yaze::gfx::SnesColor(static_cast<uint16_t>(value)));
  if (!status.ok()) return [NSString stringWithUTF8String:status.ToString().c_str()];
  return nil;
}

// Snapshot one visible brush from the live editor atlas (including drafts).
// Swift owns this small copy. No SDL or renderer pointer crosses the bridge.
+ (nullable NSData *)tabletTilePixels:(NSInteger)tile {
  auto* editor = FocusedEditor();
  if (!editor || editor->type() != EditorType::kOverworld) return nil;
  auto* map = static_cast<OverworldEditor*>(editor);
  if (tile < 0 || tile >= map->EditableTile16Count()) return nil;
  const auto& atlas = map->tile16_blockset().atlas;
  const int columns = atlas.width() / 16;
  if (columns <= 0 || !atlas.surface() || tile / columns >= atlas.height() / 16 ||
      atlas.vector().size() < static_cast<size_t>(atlas.width()) * atlas.height()) return nil;
  const auto* palette = yaze::platform::GetSurfacePalette(atlas.surface());
  if (!palette || !palette->colors) return nil;
  uint8_t rgba[16 * 16 * 4];
  for (int i = 0; i < 256; ++i) {
    const auto index = atlas.GetPixel((tile % columns) * 16 + i % 16,
                                      (tile / columns) * 16 + i / 16);
    if (index >= palette->ncolors) return nil;
    const auto& color = palette->colors[index];
    rgba[4 * i] = color.r;
    rgba[4 * i + 1] = color.g;
    rgba[4 * i + 2] = color.b;
    rgba[4 * i + 3] = 255;
  }
  return [NSData dataWithBytes:rgba length:sizeof(rgba)];
}

+ (NSDictionary<NSNumber *, NSNumber *> *)tabletRoomObjectCounts {
  auto* editor = FocusedEditor();
  if (!editor || editor->type() != EditorType::kDungeon) return @{};
  auto* dungeon = static_cast<DungeonEditorV2*>(editor);
  const int id = dungeon->current_room_id();
  if (id < 0 || id >= static_cast<int>(dungeon->rooms().size())) return @{};
  auto& room = dungeon->rooms()[id];
  if (!room.IsLoaded()) return @{};
  NSMutableDictionary<NSNumber *, NSNumber *> *counts = [NSMutableDictionary dictionary];
  for (const auto& object : room.GetTileObjects()) {
    // Only offer types supported by chooseTabletTool.
    const int type = object.id_;
    if (type < 0 || type >= 0xF8) continue;
    counts[@(type)] = @(counts[@(type)].integerValue + 1);
  }
  return counts;
}

+ (NSDictionary<NSNumber *, NSString *> *)tabletLoadedSheetLabels {
  auto* editor = FocusedEditor();
  if (!editor || editor->type() != EditorType::kGraphics) return @{};
  const auto* browser = static_cast<GraphicsEditor*>(editor)->sheet_browser_panel();
  auto& sheets = yaze::gfx::Arena::Get().gfx_sheets();
  NSMutableDictionary<NSNumber *, NSString *> *labels = [NSMutableDictionary dictionary];
  for (uint16_t id = 0; id < yaze::zelda3::kNumGfxSheets; ++id) {
    if (!sheets[id].is_active()) continue;
    const std::string label = browser ? browser->SheetLabel(id) : "";
    labels[@(id)] = [NSString stringWithUTF8String:label.c_str()] ?: @"";
  }
  return labels;
}

+ (NSString *)tabletObjectName:(NSInteger)object {
  const auto name = yaze::zelda3::GetObjectName(static_cast<int>(object));
  return [NSString stringWithUTF8String:name.c_str()] ?: @"";
}

+ (nullable NSString *)saveTabletSession {
  if (!FocusedEditor()) return @"Open the local editor before saving.";
  [self finishTabletGesture];
  const auto status = LocalManager()->SaveCurrentSession(/*allow_dialogs=*/false);
  if (status.ok()) return nil;
  return [NSString stringWithUTF8String:std::string(status.message()).c_str()];
}

// ─── Editor Status ──────────────────────────────

+ (nullable NSString *)currentEditorType {
  auto *controller = yaze::Application::Instance().GetController();
  if (!controller || !controller->editor_manager()) {
    return nil;
  }
  auto *editor = controller->editor_manager()->GetCurrentEditor();
  if (!editor) {
    return nil;
  }
  auto index = yaze::editor::EditorTypeIndex(editor->type());
  if (index < yaze::editor::kEditorNames.size()) {
    return [NSString stringWithUTF8String:yaze::editor::kEditorNames[index]];
  }
  return @"Unknown";
}

+ (nullable NSString *)currentRoomStatus {
  auto *controller = yaze::Application::Instance().GetController();
  if (!controller || !controller->editor_manager()) {
    return nil;
  }
  auto *editor = controller->editor_manager()->GetCurrentEditor();
  if (!editor || editor->type() != yaze::editor::EditorType::kDungeon) {
    return nil;
  }
  auto *dungeon_editor =
      static_cast<yaze::editor::DungeonEditorV2 *>(editor);
  int room_id = dungeon_editor->current_room_id();
  return [NSString stringWithFormat:@"Room 0x%03X", room_id];
}

+ (NSArray<NSDictionary *> *)getActiveDungeonRooms {
  auto *controller = yaze::Application::Instance().GetController();
  if (!controller || !controller->editor_manager()) {
    return @[];
  }
  auto *editor = controller->editor_manager()->GetCurrentEditor();
  if (!editor || editor->type() != yaze::editor::EditorType::kDungeon) {
    return @[];
  }

  auto *dungeon_editor = static_cast<yaze::editor::DungeonEditorV2 *>(editor);
  const int current_room = dungeon_editor->current_room_id();
  NSMutableArray<NSDictionary *> *rooms = [NSMutableArray array];

  const auto &active_rooms = dungeon_editor->active_rooms();
  if (![self tabletCanvasActive] && active_rooms.Size > 0) {
    for (int i = 0; i < active_rooms.Size; ++i) {
      const int room_id = active_rooms[i];
      if (room_id < 0 || room_id >= yaze::zelda3::kNumberOfRooms) {
        continue;
      }
      const std::string label = yaze::zelda3::GetRoomLabel(room_id);
      [rooms addObject:@{
        @"room_id" : @(room_id),
        @"name" : [NSString stringWithUTF8String:label.c_str()],
        @"is_current" : @(room_id == current_room),
      }];
    }
    return rooms;
  }

  const int count = static_cast<int>(dungeon_editor->rooms().size());
  for (int room_id = 0; room_id < count; ++room_id) {
    const std::string label = yaze::zelda3::GetRoomLabel(room_id);
    [rooms addObject:@{
      @"room_id" : @(room_id),
      @"name" : [NSString stringWithUTF8String:label.c_str()],
      @"is_current" : @(room_id == current_room),
    }];
  }
  return rooms;
}

+ (void)focusDungeonRoom:(NSInteger)roomID {
  if (roomID < 0 || roomID >= yaze::zelda3::kNumberOfRooms) {
    return;
  }

  auto *controller = yaze::Application::Instance().GetController();
  if (!controller || !controller->editor_manager()) {
    return;
  }

  auto *editor = controller->editor_manager()->GetCurrentEditor();
  if (!editor || editor->type() != yaze::editor::EditorType::kDungeon) {
    controller->editor_manager()->SwitchToEditor(yaze::editor::EditorType::kDungeon,
                                                  /*force_visible=*/true);
    editor = controller->editor_manager()->GetCurrentEditor();
  }
  if (!editor || editor->type() != yaze::editor::EditorType::kDungeon) {
    return;
  }

  auto *dungeon_editor = static_cast<yaze::editor::DungeonEditorV2 *>(editor);
  dungeon_editor->add_room(static_cast<int>(roomID));
}

// ─── Oracle Integration ──────────────────────────

+ (OracleProgressionData)getProgressionState {
  OracleProgressionData data = {};
  auto *controller = yaze::Application::Instance().GetController();
  if (!controller || !controller->editor_manager()) {
    return data;
  }

  const auto *project = controller->editor_manager()->GetCurrentProject();
  if (!project || !project->hack_manifest.loaded()) {
    return data;
  }

  // Note: In a real scenario, this would read from a loaded .srm file
  // or live emulator state. For now, return the default zero state.
  yaze::core::OracleProgressionState state;
  data.crystal_bitfield = state.crystal_bitfield;
  data.game_state = state.game_state;
  data.oosprog = state.oosprog;
  data.oosprog2 = state.oosprog2;
  data.side_quest = state.side_quest;
  data.pendants = state.pendants;
  data.crystal_count = state.GetCrystalCount();
  return data;
}

+ (nullable NSString *)getStoryEventsJSON {
  auto *controller = yaze::Application::Instance().GetController();
  if (!controller || !controller->editor_manager()) {
    return nil;
  }

  const auto *project = controller->editor_manager()->GetCurrentProject();
  if (!project || !project->hack_manifest.loaded() ||
      !project->hack_manifest.HasProjectRegistry()) {
    return nil;
  }

  const auto &graph = project->hack_manifest.project_registry().story_events;
  if (!graph.loaded()) {
    return nil;
  }

  // Build a JSON array of events
  NSMutableArray *events = [NSMutableArray array];
  for (const auto &node : graph.nodes()) {
    NSMutableDictionary *event = [NSMutableDictionary dictionary];
    event[@"id"] = [NSString stringWithUTF8String:node.id.c_str()];
    event[@"name"] = [NSString stringWithUTF8String:node.name.c_str()];
    event[@"notes"] = [NSString stringWithUTF8String:node.notes.c_str()];

    NSMutableArray *flags = [NSMutableArray array];
    for (const auto &f : node.flags) {
      [flags addObject:[NSString stringWithUTF8String:f.name.c_str()]];
    }
    event[@"flags"] = flags;

    NSMutableArray *locations = [NSMutableArray array];
    for (const auto &loc : node.locations) {
      [locations addObject:[NSString stringWithUTF8String:loc.name.c_str()]];
    }
    event[@"locations"] = locations;

    NSMutableArray *text_ids = [NSMutableArray array];
    for (const auto &tid : node.text_ids) {
      [text_ids addObject:[NSString stringWithUTF8String:tid.c_str()]];
    }
    event[@"text_ids"] = text_ids;

    NSMutableArray *scripts = [NSMutableArray array];
    for (const auto &s : node.scripts) {
      [scripts addObject:[NSString stringWithUTF8String:s.c_str()]];
    }
    event[@"scripts"] = scripts;

    NSMutableArray *deps = [NSMutableArray array];
    for (const auto &d : node.dependencies) {
      [deps addObject:[NSString stringWithUTF8String:d.c_str()]];
    }
    event[@"dependencies"] = deps;

    NSMutableArray *unlocks = [NSMutableArray array];
    for (const auto &u : node.unlocks) {
      [unlocks addObject:[NSString stringWithUTF8String:u.c_str()]];
    }
    event[@"unlocks"] = unlocks;

    [events addObject:event];
  }

  NSError *error = nil;
  NSData *jsonData = [NSJSONSerialization dataWithJSONObject:events
                                                    options:0
                                                      error:&error];
  if (error || !jsonData) {
    return nil;
  }
  return [[NSString alloc] initWithData:jsonData encoding:NSUTF8StringEncoding];
}

+ (NSArray<NSDictionary *> *)getDungeonRooms:(NSString *)dungeonId {
  if (!dungeonId) {
    return @[];
  }

  auto *controller = yaze::Application::Instance().GetController();
  if (!controller || !controller->editor_manager()) {
    return @[];
  }

  const auto *project = controller->editor_manager()->GetCurrentProject();
  if (!project || !project->hack_manifest.loaded() ||
      !project->hack_manifest.HasProjectRegistry()) {
    return @[];
  }

  std::string target_id([dungeonId UTF8String]);
  const auto &registry = project->hack_manifest.project_registry();

  for (const auto &dungeon : registry.dungeons) {
    if (dungeon.id == target_id) {
      NSMutableArray *rooms = [NSMutableArray array];
      for (const auto &room : dungeon.rooms) {
        [rooms addObject:@{
          @"room_id" : @(room.id),
          @"name" : [NSString stringWithUTF8String:room.name.c_str()],
          @"type" : [NSString stringWithUTF8String:room.type.c_str()],
        }];
      }
      return rooms;
    }
  }
  return @[];
}

@end
