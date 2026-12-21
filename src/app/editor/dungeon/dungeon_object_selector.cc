// Related header
#include "dungeon_object_selector.h"
#include "absl/strings/str_format.h"
#include "util/i18n/tr.h"

// C system headers
#include <cstring>
#include <filesystem>

// C++ standard library headers
#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <iterator>

// Third-party library headers
#include "imgui/imgui.h"
#include "imgui/imgui_internal.h"

// Project headers
#include "app/editor/dungeon/ui/window/object_tile_editor_panel.h"
#include "app/gfx/resource/arena.h"
#include "app/gui/automation/widget_auto_register.h"
#include "app/gui/core/drag_drop.h"
#include "app/gui/core/icons.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/theme_manager.h"
#include "app/gui/core/ui_helpers.h"
#include "app/gui/widgets/centered_icon_button.h"
#include "app/gui/widgets/themed_widgets.h"
#include "app/gui/widgets/tile_selector_widget.h"
#include "core/features.h"
#include "rom/rom.h"
#include "zelda3/dungeon/custom_object.h"  // For CustomObjectManager
#include "zelda3/dungeon/dimension_service.h"
#include "zelda3/dungeon/draw_routines/draw_routine_symbology.h"
#include "zelda3/dungeon/dungeon_object_editor.h"
#include "zelda3/dungeon/dungeon_object_registry.h"
#include "zelda3/dungeon/minecart_object_semantics.h"
#include "zelda3/dungeon/object_drawer.h"
#include "zelda3/dungeon/object_layer_semantics.h"
#include "zelda3/dungeon/object_tile_editor.h"
#include "zelda3/dungeon/room.h"
#include "zelda3/dungeon/room_object.h"  // For GetObjectName()

namespace yaze::editor {

namespace {

constexpr int kPersistedCustomSubtypeSlots = 16;
constexpr const char* kObjectGridDensityLabels[] = {"Compact", "Medium",
                                                    "Large"};

struct BrowserNameStrip {
  ImVec2 position;
  ImVec2 size;
};

BrowserNameStrip ReserveBrowserNameStrip() {
  const BrowserNameStrip strip{
      ImGui::GetCursorScreenPos(),
      ImVec2(std::max(1.0f, ImGui::GetContentRegionAvail().x),
             ImGui::GetTextLineHeight())};
  ImGui::Dummy(strip.size);
  return strip;
}

void DrawBrowserNameStrip(const BrowserNameStrip& strip,
                          const std::string& label) {
  // Paint after the grid has resolved hover, into space reserved before it.
  // Long names stay on one line and never move the cards under the pointer.
  auto* draw_list = ImGui::GetWindowDrawList();
  const ImVec2 end(strip.position.x + strip.size.x,
                   strip.position.y + strip.size.y);
  draw_list->PushClipRect(strip.position, end, true);
  draw_list->AddText(
      strip.position,
      ImGui::GetColorU32(
          gui::ThemeManager::Get().GetCurrentTheme().text_primary),
      label.c_str());
  draw_list->PopClipRect();
}

float GetObjectGridItemSize(int density) {
  switch (density) {
    case 0:
      return gui::ScaledPx(76.0f);
    case 2:
      return gui::ScaledPx(128.0f);
    case 1:
    default:
      return gui::ScaledPx(96.0f);
  }
}

ImU32 ThemeColor(const ImVec4& color) {
  return ImGui::ColorConvertFloat4ToU32(color);
}

ImVec4 WithAlpha(ImVec4 color, float alpha) {
  color.w = alpha;
  return color;
}

void DrawFallbackPreviewTile(ImDrawList* draw_list, ImVec2 top_left,
                             ImVec2 size, const ImVec4& accent_color,
                             const char* label) {
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  draw_list->AddRectFilled(
      top_left, ImVec2(top_left.x + size.x, top_left.y + size.y),
      ThemeColor(WithAlpha(theme.agent.panel_bg_darker, 0.72f)), 2.0f);
  draw_list->AddRectFilled(top_left,
                           ImVec2(top_left.x + 2.0f, top_left.y + size.y),
                           ThemeColor(WithAlpha(accent_color, 0.72f)), 2.0f);

  ImVec2 label_size = ImGui::CalcTextSize(label);
  if (label_size.x > size.x - 4.0f || label_size.y > size.y - 4.0f) {
    return;
  }
  ImVec2 label_pos(top_left.x + (size.x - label_size.x) / 2,
                   top_left.y + (size.y - label_size.y) / 2);
  draw_list->AddText(label_pos,
                     ThemeColor(WithAlpha(theme.text_primary, 0.82f)), label);
}

const char* CustomObjectMappingOriginLabel(
    zelda3::CustomObjectMappingOrigin origin) {
  switch (origin) {
    case zelda3::CustomObjectMappingOrigin::kDefaultFilename:
      return "Oracle default filename";
    case zelda3::CustomObjectMappingOrigin::kConfiguredFilename:
      return "Configured filename";
    case zelda3::CustomObjectMappingOrigin::kConfiguredSlotUnmapped:
      return "Configured slot unmapped";
  }
  return "Unknown mapping";
}

}  // namespace

DungeonObjectSelectorGridLayout ResolveDungeonObjectSelectorGridLayout(
    float available_width, float preferred_item_size, float item_spacing,
    float min_item_size) {
  const float safe_spacing = std::max(item_spacing, 0.0f);
  const float usable_width = std::max(available_width, 1.0f);
  const float safe_min_item_size =
      std::min(std::max(min_item_size, 1.0f), usable_width);
  const float clamped_preferred_item_size =
      std::clamp(preferred_item_size, safe_min_item_size, usable_width);

  DungeonObjectSelectorGridLayout layout;
  layout.columns = std::max(
      1, static_cast<int>((usable_width + safe_spacing) /
                          (clamped_preferred_item_size + safe_spacing)));
  layout.item_size = clamped_preferred_item_size;
  const float total_spacing = safe_spacing * (layout.columns - 1);
  const float occupied_width =
      layout.item_size * layout.columns + total_spacing;
  layout.leading_inset = std::max((usable_width - occupied_width) * 0.5f, 0.0f);
  return layout;
}

// Share spare horizontal space among the visible cards. Keep integer edges
// and a small centered remainder instead of leaving a wide empty gutter.
DungeonObjectSelectorGridLayout ResolveObjectPreviewGrid(float width,
                                                         float preferred,
                                                         float spacing) {
  // A fractional density must fit an entire integer card before adding
  // another column. Otherwise the first few widths undershoot the request.
  auto layout = ResolveDungeonObjectSelectorGridLayout(
      width, std::ceil(preferred), spacing);
  const float available =
      std::max(1.f, width) - (layout.columns - 1) * std::max(0.f, spacing);
  layout.item_size = std::floor(available / layout.columns);
  layout.leading_inset =
      std::floor((available - layout.columns * layout.item_size) / 2.f);
  return layout;
}

DungeonObjectPreviewFit ResolveDungeonObjectPreviewFit(float source_width,
                                                       float source_height,
                                                       float box_width,
                                                       float box_height) {
  DungeonObjectPreviewFit fit;
  if (source_width <= 0.0f || source_height <= 0.0f || box_width <= 0.0f ||
      box_height <= 0.0f) {
    return fit;
  }

  const float scale =
      std::min(box_width / source_width, box_height / source_height);
  fit.valid = true;
  fit.width = source_width * scale;
  fit.height = source_height * scale;
  fit.x = (box_width - fit.width) * 0.5f;
  fit.y = (box_height - fit.height) * 0.5f;
  return fit;
}

bool MatchesDungeonObjectStreamFilter(int object_id, int selected_filter) {
  switch (selected_filter) {
    case 1:
      return object_id >= 0x000 && object_id <= 0x0F7;
    case 2:
      return object_id >= 0x100 && object_id <= 0x13F;
    case 3:
      return object_id >= 0xF80 && object_id <= 0xFFF;
    case 0:
    default:
      return true;
  }
}

bool IsDungeonCustomObjectRuntimeSlot(int object_id, int subtype) {
  return subtype >= 0 &&
         subtype < zelda3::CustomObjectManager::RuntimeSubtypeCountForObject(
                       object_id);
}

bool IsMinecartGraphicsRuntimeSlot(int object_id, int subtype) {
  return object_id == 0x31 &&
         zelda3::IsMinecartTrackGraphicsSubtype(object_id, subtype);
}

std::string FormatCustomObjectFilenameLabel(const std::string& filename) {
  if (filename.empty()) {
    return "Unknown custom runtime slot";
  }
  std::string stem = std::filesystem::path(filename).stem().string();
  if (stem.empty()) {
    return "Unknown custom runtime slot";
  }
  std::replace(stem.begin(), stem.end(), '_', ' ');
  stem[0] =
      static_cast<char>(std::toupper(static_cast<unsigned char>(stem[0])));
  return stem;
}

std::string GetDungeonCustomObjectSlotName(int object_id, int subtype) {
  static constexpr std::array<const char*, 16> kObject31Names = {
      "Pit track horizontal",           "Pit track vertical",
      "Pit track corner top-left",      "Pit track corner top-right",
      "Pit track corner bottom-left",   "Pit track corner bottom-right",
      "Floor track vertical",           "Floor track horizontal",
      "Floor track corner top-left",    "Floor track corner top-right",
      "Floor track corner bottom-left", "Floor track corner bottom-right",
      "Floor track any direction",      "Sword House wall object",
      "Pit track any direction",        "Small statue",
  };
  static constexpr std::array<const char*, 11> kObject32Names = {
      "Ice furnace",         "Firewood",
      "Ice chair",           "Floor track T north",
      "Floor track T south", "Floor track T east",
      "Floor track T west",  "Pit track T north",
      "Pit track T south",   "Pit track T east",
      "Pit track T west",
  };
  static constexpr std::array<const char*, 2> kObject54Names = {
      "Kydreeok body",
      "Manhandla body",
  };
  if (object_id == 0x31 && subtype >= 0 &&
      subtype < static_cast<int>(kObject31Names.size())) {
    return kObject31Names[subtype];
  }
  if (object_id == 0x32 && subtype >= 0 &&
      IsDungeonCustomObjectRuntimeSlot(object_id, subtype)) {
    const auto binding = zelda3::CustomObjectManager::Get().ResolveSlotBinding(
        object_id, subtype);
    if (subtype >= static_cast<int>(kObject32Names.size())) {
      return (binding.ok() && !binding->filename.empty())
                 ? FormatCustomObjectFilenameLabel(binding->filename)
                 : "Unknown custom runtime slot";
    }
    const auto& defaults =
        zelda3::CustomObjectManager::DefaultSubtypeFilenamesForObject(0x32);
    if (binding.ok() &&
        binding->origin ==
            zelda3::CustomObjectMappingOrigin::kConfiguredFilename &&
        !binding->filename.empty() &&
        (subtype >= static_cast<int>(defaults.size()) ||
         binding->filename != defaults[static_cast<size_t>(subtype)])) {
      return FormatCustomObjectFilenameLabel(binding->filename);
    }
    return kObject32Names[subtype];
  }
  if (object_id == 0x54 && subtype >= 0 &&
      subtype < static_cast<int>(kObject54Names.size())) {
    return kObject54Names[subtype];
  }
  if (object_id == 0x6E &&
      IsDungeonCustomObjectRuntimeSlot(object_id, subtype)) {
    return subtype == 0 ? "Prison table" : "Minish wall hole";
  }
  return "Unknown custom runtime slot";
}

const zelda3::ExpandedEntityCatalog* ExpandedCatalogLookup::Resolve(
    const Rom* rom) {
  if (injected_ != nullptr) {
    return injected_;
  }
  if (const auto* active = zelda3::ExpandedEntityCatalog::ActiveCatalog()) {
    return active;
  }
  if (rom == nullptr || !rom->is_loaded()) {
    return nullptr;
  }
  if (!attempted_ || owned_rom_ != rom) {
    attempted_ = true;
    owned_rom_ = rom;
    auto catalog = std::make_shared<zelda3::ExpandedEntityCatalog>();
    owned_ = catalog->LoadFromRom(*rom).ok() ? std::move(catalog) : nullptr;
  }
  return owned_.get();
}

std::shared_ptr<const zelda3::ExpandedEntityCatalog>
ExpandedCatalogLookup::ResolveShared(const Rom* rom) {
  const zelda3::ExpandedEntityCatalog* resolved = Resolve(rom);
  if (resolved == nullptr) {
    return nullptr;
  }
  if (resolved == owned_.get()) {
    return owned_;
  }
  return std::shared_ptr<const zelda3::ExpandedEntityCatalog>(
      std::shared_ptr<void>(), resolved);
}

void ExpandedCatalogLookup::Invalidate() {
  owned_.reset();
  owned_rom_ = nullptr;
  attempted_ = false;
}

bool ExpandedCatalogHasObjects(const zelda3::ExpandedEntityCatalog* catalog) {
  return catalog != nullptr && !catalog->objects().empty();
}

bool ExpandedCatalogHasDoors(const zelda3::ExpandedEntityCatalog* catalog) {
  return catalog != nullptr && !catalog->doors().empty();
}

std::string ExpandedObjectDisplayName(const zelda3::ExpandedObjectDef& def) {
  if (!def.display_name.empty()) {
    return def.display_name;
  }
  if (!def.slug.empty()) {
    return def.slug;
  }
  return absl::StrFormat("Expanded 0x%03X", def.id);
}

std::vector<std::string> ExpandedObjectCategories(
    const zelda3::ExpandedEntityCatalog& catalog) {
  std::vector<std::string> categories;
  for (const auto& [id, def] : catalog.objects()) {
    (void)id;
    if (!def.category.empty() && std::find(categories.begin(), categories.end(),
                                           def.category) == categories.end()) {
      categories.push_back(def.category);
    }
  }
  std::sort(categories.begin(), categories.end());
  return categories;
}

bool MatchesExpandedObjectSearch(const zelda3::ExpandedObjectDef& def,
                                 std::string_view query) {
  const size_t first = query.find_first_not_of(" \t");
  if (first == std::string_view::npos) {
    return true;
  }
  query = query.substr(first, query.find_last_not_of(" \t") - first + 1);
  const std::string needle = workbench::DungeonBrowserFold(query);
  const auto contains = [&needle](std::string_view haystack) {
    return workbench::DungeonBrowserFold(haystack).find(needle) !=
           std::string::npos;
  };
  if (contains(def.slug) || contains(def.display_name) ||
      contains(def.category)) {
    return true;
  }
  for (const std::string& tag : def.tags) {
    if (contains(tag)) {
      return true;
    }
  }
  std::string_view number = needle;
  bool prefixed = false;
  if (number.starts_with("0x")) {
    number.remove_prefix(2);
    prefixed = true;
  } else if (number.starts_with("$")) {
    number.remove_prefix(1);
    prefixed = true;
  }
  const bool all_hex =
      !number.empty() &&
      std::all_of(number.begin(), number.end(),
                  [](unsigned char c) { return std::isxdigit(c) != 0; });
  if (!all_hex) {
    return false;
  }
  const std::string hex =
      workbench::DungeonBrowserFold(absl::StrFormat("%03X", def.id));
  return prefixed ? std::string_view(hex).starts_with(number)
                  : hex.find(number) != std::string::npos;
}

std::vector<const zelda3::ExpandedObjectDef*> FilterExpandedObjects(
    const zelda3::ExpandedEntityCatalog& catalog,
    const ExpandedObjectFilter& filter) {
  std::vector<const zelda3::ExpandedObjectDef*> result;
  const std::string category = workbench::DungeonBrowserFold(filter.category);
  for (const auto& [id, def] : catalog.objects()) {
    (void)id;
    if (!category.empty() &&
        workbench::DungeonBrowserFold(def.category) != category) {
      continue;
    }
    if (MatchesExpandedObjectSearch(def, filter.query)) {
      result.push_back(&def);
    }
  }
  if (filter.sort_by_name) {
    std::stable_sort(
        result.begin(), result.end(), [](const auto* a, const auto* b) {
          return workbench::DungeonBrowserFold(ExpandedObjectDisplayName(*a)) <
                 workbench::DungeonBrowserFold(ExpandedObjectDisplayName(*b));
        });
  }
  return result;
}

std::vector<ExpandedParamChoice> ResolveExpandedParamChoices(
    const zelda3::ExpandedObjectDef& def) {
  constexpr size_t kMaxChoices = 16;  // MakeExpanded keeps a 4-bit param.
  std::vector<ExpandedParamChoice> choices;
  if (!def.variants.empty()) {
    for (size_t i = 0; i < def.variants.size() && i < kMaxChoices; ++i) {
      const std::string& name = def.variants[i].name;
      choices.push_back(
          {static_cast<uint8_t>(i),
           name.empty() ? absl::StrFormat("Variant %zu", i) : name});
    }
  } else if (!def.param_options.empty()) {
    for (const auto& option : def.param_options) {
      if (option.value >= kMaxChoices) {
        continue;
      }
      const std::string& label =
          !option.label.empty() ? option.label : option.name;
      choices.push_back(
          {option.value,
           label.empty() ? absl::StrFormat("Param %d", option.value) : label});
    }
  } else if (def.variant_count > 1) {
    for (size_t i = 0; i < def.variant_count && i < kMaxChoices; ++i) {
      choices.push_back(
          {static_cast<uint8_t>(i), absl::StrFormat("Variant %zu", i)});
    }
  }
  return choices;
}

bool ExpandedObjectUsesLengthParam(const zelda3::ExpandedObjectDef& def) {
  return def.param_schema_kind == "length" &&
         ResolveExpandedParamChoices(def).empty();
}

uint8_t NormalizeExpandedParam(const zelda3::ExpandedObjectDef& def,
                               int requested) {
  const uint8_t clamped = static_cast<uint8_t>(std::clamp(requested, 0, 0x0F));
  const auto choices = ResolveExpandedParamChoices(def);
  if (!choices.empty()) {
    for (const auto& choice : choices) {
      if (choice.value == clamped) {
        return clamped;
      }
    }
    for (const auto& choice : choices) {
      if (choice.value == (def.default_param & 0x0F)) {
        return choice.value;
      }
    }
    return choices.front().value;
  }
  if (ExpandedObjectUsesLengthParam(def)) {
    return clamped;
  }
  return static_cast<uint8_t>(def.default_param & 0x0F);
}

std::string FormatExpandedTile8Size(
    const zelda3::ExpandedEntityCatalog& catalog,
    const zelda3::ExpandedObjectDef& def, uint8_t param) {
  const auto [width, height] =
      catalog.ResolveObjectDimensionsTiles(def.id, param);
  return absl::StrFormat("%dx%d Tile8", width, height);
}

absl::StatusOr<zelda3::RoomObject> MakeExpandedPlacementObject(
    const zelda3::ExpandedEntityCatalog& catalog, uint16_t expanded_id,
    uint8_t param, uint8_t user_flags) {
  if (expanded_id < zelda3::kMinExpandedObjectId ||
      expanded_id > zelda3::kMaxExpandedObjectId) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "Expanded object ID 0x%03X is outside 0x%03X..0x%03X", expanded_id,
        zelda3::kMinExpandedObjectId, zelda3::kMaxExpandedObjectId));
  }
  const auto* def = catalog.FindObject(expanded_id);
  if (def == nullptr) {
    return absl::NotFoundError(
        absl::StrFormat("Unknown expanded object ID 0x%03X", expanded_id));
  }
  if (param > 0x0F) {
    return absl::InvalidArgumentError(
        absl::StrFormat("Expanded object param 0x%02X exceeds 0x0F", param));
  }
  uint8_t flags = user_flags & (zelda3::kExpandedFlagBothBgs |
                                zelda3::kExpandedFlagNoCollision);
  if ((def->entry_flags & zelda3::kExpandedEntryFlagAllowHvFlip) != 0) {
    flags |=
        user_flags & (zelda3::kExpandedFlagHFlip | zelda3::kExpandedFlagVFlip);
  }
  if ((def->entry_flags & zelda3::kExpandedEntryFlagForceBothBgs) != 0) {
    flags |= zelda3::kExpandedFlagBothBgs;
  }
  return zelda3::RoomObject::MakeExpanded(expanded_id, 0, 0, param, flags, 0);
}

ExpandedResidentArtStatus CheckExpandedObjectResidentArt(
    const zelda3::ExpandedEntityCatalog& catalog,
    const zelda3::ExpandedObjectDef& def, const zelda3::Room* room) {
  ExpandedResidentArtStatus status;
  if (def.ActiveResidentFingerprints() == nullptr) {
    return status;
  }
  if (room == nullptr) {
    status.state = ExpandedResidentArtStatus::State::kUnknown;
    status.message = "Open a room to compare its graphics with this art.";
    return status;
  }
  const absl::Status verified =
      catalog.VerifyObjectResidentArt(def.id, room->get_gfx_buffer());
  if (verified.ok()) {
    status.state = ExpandedResidentArtStatus::State::kMatches;
    return status;
  }
  status.state = ExpandedResidentArtStatus::State::kMismatch;
  status.message = std::string(verified.message());
  return status;
}

DungeonObjectSelector::~DungeonObjectSelector() {
  RetirePreviewCache();
}

bool DungeonObjectSelector::IsRepresentableChestObjectId(int object_id) {
  const auto category = zelda3::ObjectCategories::GetObjectCategory(object_id);
  return category.ok() && *category == "Chests";
}

ImU32 DungeonObjectSelector::GetObjectTypeColor(int object_id) {
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  const auto category = zelda3::ObjectCategories::GetObjectCategory(object_id);
  if (!category.ok())
    return ImGui::GetColorU32(theme.dungeon.object_default);
  if (*category == "Walls")
    return ImGui::GetColorU32(theme.dungeon.object_wall);
  if (*category == "Floors")
    return ImGui::GetColorU32(theme.dungeon.object_floor);
  if (*category == "Decorations")
    return ImGui::GetColorU32(theme.dungeon.object_decoration);
  if (*category == "Chests")
    return ImGui::GetColorU32(theme.item_color);
  if (*category == "Stairs")
    return ImGui::GetColorU32(theme.selection_primary);
  if (*category == "Doors")
    return ImGui::GetColorU32(theme.transport_color);
  if (*category == "Interactive")
    return ImGui::GetColorU32(theme.agent.status_success);
  return ImGui::GetColorU32(theme.music_zone_color);
}

std::string DungeonObjectSelector::GetObjectTypeSymbol(int object_id) {
  const auto category = zelda3::ObjectCategories::GetObjectCategory(object_id);
  if (!category.ok())
    return "?";
  if (*category == "Walls")
    return "|";
  if (*category == "Floors")
    return "_";
  if (*category == "Decorations")
    return "~";
  if (*category == "Chests")
    return "C";
  if (*category == "Stairs")
    return "^";
  if (*category == "Doors")
    return "D";
  if (*category == "Interactive")
    return "o";
  return "S";
}

void DungeonObjectSelector::SelectObject(int obj_id, int subtype) {
  const int runtime_count =
      zelda3::CustomObjectManager::RuntimeSubtypeCountForObject(obj_id);
  if (runtime_count > 0 && subtype < 0 &&
      core::FeatureFlags::get().kEnableCustomObjects) {
    // In custom-enabled projects these IDs are dispatch families, not one
    // subtype-free object. Selection must come from Custom Assets so the exact
    // runtime slot and its decoded source asset are known.
    return;
  }
  if (subtype >= 0) {
    if ((runtime_count > 0 &&
         !IsDungeonCustomObjectRuntimeSlot(obj_id, subtype)) ||
        (runtime_count == 0 && subtype >= kPersistedCustomSubtypeSlots)) {
      return;
    }
    if (runtime_count > 0) {
      if (!core::FeatureFlags::get().kEnableCustomObjects) {
        return;
      }
      SynchronizeCustomObjectGeneration();
      if (!GetCustomObjectAssetStatus(obj_id, subtype).ok()) {
        return;
      }
    }
  }

  selected_object_id_ = obj_id;
  if (subtype >= 0 && IsDungeonCustomObjectRuntimeSlot(obj_id, subtype)) {
    custom_asset_family_id_ = obj_id;
    custom_asset_subtype_ = subtype;
  }

  // Create and update preview object
  uint8_t size = zelda3::DefaultRoomObjectSizeForPlacement(obj_id);
  if (subtype >= 0) {
    // Oracle custom objects use the explicitly selected size as a subtype.
    size =
        zelda3::CanonicalRoomObjectSize(obj_id, static_cast<uint8_t>(subtype));
  }
  preview_object_ = zelda3::RoomObject(obj_id, 0, 0, size, 0);
  preview_object_.SetRom(rom_);
  object_loaded_ = true;
  preview_uses_custom_override_ =
      core::FeatureFlags::get().kEnableCustomObjects &&
      zelda3::CustomObjectManager::Get()
          .GetObjectInternal(obj_id, preview_object_.size_ & 0x1F)
          .ok();

  // Notify callback
  if (object_selected_callback_) {
    object_selected_callback_(preview_object_);
  }
}

absl::Status DungeonObjectSelector::SelectExpandedObject(
    uint16_t expanded_id, std::optional<uint8_t> param) {
  const zelda3::ExpandedEntityCatalog* catalog = expanded_catalog();
  if (!ExpandedCatalogHasObjects(catalog)) {
    return absl::FailedPreconditionError(
        "No expanded object catalog (OOSO) is loaded");
  }
  const zelda3::ExpandedObjectDef* def = catalog->FindObject(expanded_id);
  if (def == nullptr) {
    return absl::NotFoundError(
        absl::StrFormat("Unknown expanded object ID 0x%03X", expanded_id));
  }
  const uint8_t resolved_param = NormalizeExpandedParam(
      *def, param.has_value() ? static_cast<int>(*param) : def->default_param);
  uint8_t flags = 0;
  if (expanded_flip_h_) {
    flags |= zelda3::kExpandedFlagHFlip;
  }
  if (expanded_flip_v_) {
    flags |= zelda3::kExpandedFlagVFlip;
  }
  auto object =
      MakeExpandedPlacementObject(*catalog, expanded_id, resolved_param, flags);
  if (!object.ok()) {
    return object.status();
  }
  expanded_selected_id_ = expanded_id;
  expanded_param_ = resolved_param;
  selected_object_id_ = -1;
  preview_object_ = *object;
  preview_object_.SetRom(rom_);
  object_loaded_ = true;
  preview_uses_custom_override_ = false;
  if (object_selected_callback_) {
    object_selected_callback_(preview_object_);
  }
  return absl::OkStatus();
}

ExpandedResidentArtStatus DungeonObjectSelector::GetExpandedResidentArtStatus(
    const zelda3::ExpandedEntityCatalog& catalog,
    const zelda3::ExpandedObjectDef& def) {
  if (def.ActiveResidentFingerprints() == nullptr) {
    return {};
  }
  const zelda3::Room* room =
      rooms_ != nullptr ? rooms_->GetIfLoaded(current_room_id_) : nullptr;
  const int room_key = room != nullptr ? current_room_id_ : -1;
  const uint64_t revision = room != nullptr ? room->graphics_revision() : 0;
  if (room_key != expanded_art_cache_room_ ||
      revision != expanded_art_cache_revision_) {
    expanded_art_cache_.clear();
    expanded_art_cache_room_ = room_key;
    expanded_art_cache_revision_ = revision;
  }
  const auto cached = expanded_art_cache_.find(def.id);
  if (cached != expanded_art_cache_.end()) {
    return cached->second;
  }
  auto status = CheckExpandedObjectResidentArt(catalog, def, room);
  expanded_art_cache_[def.id] = status;
  return status;
}

bool DungeonObjectSelector::DrawMinecartPalette() {
  SynchronizeCustomObjectGeneration();
  if (!core::FeatureFlags::get().kEnableCustomObjects) {
    ImGui::TextDisabled("This project has no custom rail assets.");
    return false;
  }
  const auto layout = ResolveDungeonObjectSelectorGridLayout(
      ImGui::GetContentRegionAvail().x, 64.0f, ImGui::GetStyle().ItemSpacing.x);
  bool chosen = false;
  gui::IdScope rail_palette_id("MinecartRailPalette");
  // Keep the complete catalog visible, with the same shape order in both
  // families. These are artwork choices; behavior is edited separately.
  static constexpr std::array<std::array<int, 7>, 2> kFamilies = {
      {{7, 6, 8, 9, 10, 11, 12}, {0, 1, 2, 3, 4, 5, 14}}};
  for (size_t family = 0; family < kFamilies.size(); ++family) {
    ImGui::TextDisabled("%s",
                        family == 0 ? "Floor-style rails" : "Pit-style rails");
    int column = 0;
    for (int subtype : kFamilies[family]) {
      if (column)
        ImGui::SameLine();
      const auto status = GetCustomObjectAssetStatus(0x31, subtype);
      const auto name = GetDungeonCustomObjectSlotName(0x31, subtype);
      const auto label = absl::StrFormat("##Rail%d", subtype);
      {
        gui::DisabledScope disabled(!status.ok());
        if (ImGui::Selectable(label.c_str(),
                              object_loaded_ && preview_object_.id_ == 0x31 &&
                                  preview_object_.size_ == subtype,
                              0, ImVec2(layout.item_size, layout.item_size))) {
          SelectObject(0x31, subtype);
          chosen = true;
        }
        gui::AutoRegisterLastItem("selectable",
                                  absl::StrFormat("Rail%d", subtype));
        if (status.ok()) {
          gui::BeginRoomObjectDragSource(0x31, current_room_id_, 0, 0, subtype);
        }
      }
      const auto top = ImGui::GetItemRectMin();
      auto obj = MakePreviewObject(0x31);
      obj.size_ = subtype;
      const bool rendered =
          status.ok() && ImGui::IsItemVisible() &&
          DrawObjectPreview(obj, ImVec2(top.x + 3, top.y + 3),
                            ImVec2(layout.item_size - 6, layout.item_size - 6));
      if (!rendered) {
        ImGui::GetWindowDrawList()->AddText(
            top, ImGui::GetColorU32(ImGuiCol_TextDisabled),
            status.ok() ? "Preview..." : "Missing");
      }
      if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled) &&
          gui::TileSelectorWidget::ShouldShowHoverTooltip(
              show_hover_details_, ImGui::GetIO().KeyAlt)) {
        ImGui::BeginTooltip();
        ImGui::TextUnformatted(name.c_str());
        ImGui::TextUnformatted(status.ok()
                                   ? "Click, then place on the room canvas."
                                   : std::string(status.message()).c_str());
        if (status.ok() && family == 0) {
          ImGui::TextUnformatted(
              "Uses fixed floor tiles; check the room's graphics and palette.");
        }
        ImGui::EndTooltip();
      }
      column = (column + 1) % layout.columns;
    }
  }
  return chosen;
}

void DungeonObjectSelector::DrawWorkbenchBrowser() {
  gui::AutoWidgetScope scope("Dungeon/ObjectBrowser");
  DrawNewObjectDialog();
  if (!custom_object_action_error_.empty()) {
    ImGui::TextWrapped("%s", custom_object_action_error_.c_str());
  }
  SynchronizeCustomObjectGeneration();
  constexpr const char* categories[] = {
      "All objects", "Walls",         "Floors",        "Decorations",
      "Interactive", "Stairs",        "Doors",         "Chests",
      "Special",     "Custom assets", "Expanded ($F7)"};
  workbench::DrawDungeonBrowserControls(browser_state_, categories,
                                        &show_hover_details_);
  const bool icons =
      browser_state_.view == workbench::DungeonBrowserView::kIcons;
  const bool show_hover_tooltip =
      gui::TileSelectorWidget::ShouldShowHoverTooltip(show_hover_details_,
                                                      ImGui::GetIO().KeyAlt);
  const float spacing = ImGui::GetStyle().ItemSpacing.x;
  if (browser_state_.category == 10) {
    DrawExpandedObjectBrowser(browser_state_.search, /*draw_search=*/false,
                              browser_state_.sort == 1);
    return;
  }
  if (browser_state_.category == 9) {
    DrawReloadAssetsButton();
    if (!core::FeatureFlags::get().kEnableCustomObjects) {
      ImGui::TextDisabled("Custom objects are disabled");
      return;
    }
    {
      const char* new_label = ICON_MD_ADD " New custom object...";
      const float new_btn_w = ImGui::CalcTextSize(new_label).x +
                              ImGui::GetStyle().FramePadding.x * 2.0f;
      if (ImGui::GetItemRectMax().x + spacing + new_btn_w <=
          ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x) {
        ImGui::SameLine(0.0f, spacing);
      }
      {
        gui::DisabledScope disabled(!create_dialog_.has_host());
        if (ImGui::SmallButton(new_label)) {
          const int initial_family =
              custom_asset_family_id_ == 0x6E ? 0x54 : custom_asset_family_id_;
          create_dialog_.Open(initial_family);
        }
        gui::AutoRegisterLastItem("button", "new_custom_object",
                                  "Create a new custom object");
      }
      if (!create_dialog_.has_host() &&
          ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
        ImGui::SetTooltip("%s", tr("Open a project to create custom objects"));
      } else if (create_dialog_.has_host() && ImGui::IsItemHovered()) {
        ImGui::SetTooltip("%s", tr("Create a new custom object"));
      }
    }
    DrawWorkbenchCustomAssetPreview();
    struct Asset {
      int id;
      int slot;
      std::string name;
    };
    std::vector<Asset> assets;
    for (int id : zelda3::CustomObjectManager::RuntimeObjectIds(
             /*include_prison=*/true)) {
      const int count =
          std::min(zelda3::CustomObjectManager::Get().GetSubtypeCount(id),
                   kPersistedCustomSubtypeSlots);
      for (int slot = 0; slot < count; ++slot) {
        const std::string name = GetDungeonCustomObjectSlotName(id, slot);
        const std::string key = absl::StrFormat("%02X:%02X", id, slot);
        if (workbench::DungeonBrowserMatches(browser_state_.search, id, name) ||
            workbench::DungeonBrowserFold(key).find(
                workbench::DungeonBrowserFold(browser_state_.search)) !=
                std::string::npos)
          assets.push_back({id, slot, name});
      }
    }
    if (browser_state_.sort == 1)
      std::stable_sort(assets.begin(), assets.end(),
                       [](const Asset& a, const Asset& b) {
                         return workbench::DungeonBrowserFold(a.name) <
                                workbench::DungeonBrowserFold(b.name);
                       });
    if (ImGui::BeginChild("##CustomLibrary", ImVec2(0, 0),
                          ImGuiChildFlags_None)) {
      const auto layout = ResolveObjectPreviewGrid(
          ImGui::GetContentRegionAvail().x,
          GetObjectGridItemSize(object_grid_density_), spacing);
      int column = 0;
      for (const auto& asset : assets) {
        if (icons) {
          if (column > 0)
            ImGui::SameLine(0.0f, spacing);
          else
            ImGui::SetCursorPosX(ImGui::GetCursorPosX() + layout.leading_inset);
        }
        gui::IdScope asset_id(asset.id * 1000 + asset.slot);
        const auto status = GetCustomObjectAssetStatus(asset.id, asset.slot);
        bool picked = false;
        const bool selected = custom_asset_family_id_ == asset.id &&
                              custom_asset_subtype_ == asset.slot;
        {
          gui::StyleVarGuard alpha_guard(ImGuiStyleVar_Alpha,
                                         status.ok() ? 1.0f : 0.55f);
          const auto preview = [&](ImVec2 pos, ImVec2 size) {
            auto object = MakePreviewObject(asset.id);
            object.size_ = zelda3::CanonicalRoomObjectSize(
                asset.id, static_cast<uint8_t>(asset.slot));
            return DrawObjectPreview(object, pos, size);
          };
          const auto badge = absl::StrFormat("%02X:%02X", asset.id, asset.slot);
          picked =
              icons ? workbench::DrawDungeonBrowserIcon(
                          asset.id, asset.name, selected, layout.item_size,
                          preview, badge, show_hover_tooltip, /*compact=*/true)
                    : workbench::DrawDungeonBrowserRow(asset.id, asset.name,
                                                       selected, preview, badge,
                                                       show_hover_tooltip);
        }
        if (!status.ok() && show_hover_tooltip && ImGui::IsItemHovered())
          ImGui::SetTooltip("%s", std::string(status.message()).c_str());
        if (picked) {
          custom_asset_family_id_ = asset.id;
          custom_asset_subtype_ = asset.slot;
          custom_object_action_error_.clear();
          if (status.ok()) {
            SelectObject(asset.id, asset.slot);
          }
        }
        DrawObjectContextMenu(asset.id, asset.slot);
        if (status.ok())
          gui::BeginRoomObjectDragSource(
              static_cast<uint16_t>(asset.id), current_room_id_, 0, 0,
              zelda3::CanonicalRoomObjectSize(
                  asset.id, static_cast<uint8_t>(asset.slot)));
        column = (column + 1) % layout.columns;
      }
      if (assets.empty())
        ImGui::TextDisabled("No matches");
      DrawLibraryContextMenu();
    }
    ImGui::EndChild();
    return;
  }
  std::vector<std::pair<int, std::string>> entries;
  for (const auto range : {std::pair{0x000, 0x0F7}, std::pair{0x100, 0x13F},
                           std::pair{0xF80, 0xFFF}}) {
    for (int id = range.first; id <= range.second; ++id) {
      if (core::FeatureFlags::get().kEnableCustomObjects &&
          zelda3::CustomObjectManager::RuntimeSubtypeCountForObject(id) > 0)
        continue;
      if (browser_state_.category > 0) {
        const auto category = zelda3::ObjectCategories::GetObjectCategory(id);
        if (!category.ok() || *category != categories[browser_state_.category])
          continue;
      }
      std::string name = zelda3::GetObjectName(id);
      if (workbench::DungeonBrowserMatches(browser_state_.search, id, name))
        entries.emplace_back(id, std::move(name));
    }
  }
  if (browser_state_.sort == 1)
    std::stable_sort(entries.begin(), entries.end(),
                     [](const auto& a, const auto& b) {
                       return workbench::DungeonBrowserFold(a.second) <
                              workbench::DungeonBrowserFold(b.second);
                     });
  if (ImGui::BeginChild("##ObjectLibrary", ImVec2(0, 0),
                        ImGuiChildFlags_None)) {
    const auto layout = ResolveObjectPreviewGrid(
        ImGui::GetContentRegionAvail().x,
        GetObjectGridItemSize(object_grid_density_), spacing);
    int column = 0;
    for (const auto& [id, name] : entries) {
      if (icons) {
        if (column > 0)
          ImGui::SameLine(0.0f, spacing);
        else
          ImGui::SetCursorPosX(ImGui::GetCursorPosX() + layout.leading_inset);
      }
      gui::IdScope entry_id(id);
      const auto preview = [&, id = id](ImVec2 pos, ImVec2 size) {
        return DrawObjectPreview(MakePreviewObject(id), pos, size);
      };
      const bool picked =
          icons ? workbench::DrawDungeonBrowserIcon(
                      id, name, selected_object_id_ == id, layout.item_size,
                      preview, {}, show_hover_tooltip, /*compact=*/true)
                : workbench::DrawDungeonBrowserRow(
                      id, name, selected_object_id_ == id, preview, {},
                      show_hover_tooltip);
      if (picked)
        SelectObject(id);
      gui::AutoRegisterLastItem("selectable",
                                absl::StrFormat("place_object_%03X", id));
      DrawObjectContextMenu(id);
      gui::BeginRoomObjectDragSource(
          static_cast<uint16_t>(id), current_room_id_, 0, 0,
          zelda3::DefaultRoomObjectSizeForPlacement(id));
      column = (column + 1) % layout.columns;
    }
    if (entries.empty())
      ImGui::TextDisabled("No matches");
    DrawLibraryContextMenu();
  }
  ImGui::EndChild();
}

void DungeonObjectSelector::DrawObjectAssetBrowser(float minimum_grid_height) {
  DrawNewObjectDialog();
  if (browser_mode_ == BrowserMode::kObjects &&
      !custom_object_action_error_.empty()) {
    ImGui::TextWrapped("%s", custom_object_action_error_.c_str());
  }
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();

  // Object ranges supported by the room-object stream codec.
  struct ObjectRange {
    int start;
    int end;
    const char* label;
  };
  static const ObjectRange ranges[] = {
      {0x00, 0xF7, "Type 1"},
      {0x100, 0x13F, "Type 2"},
      {0xF80, 0xFFF, "Type 3"},
  };

  SynchronizeCustomObjectGeneration();
  auto& obj_manager = zelda3::CustomObjectManager::Get();
  int custom_count = 0;
  for (const int object_id :
       zelda3::CustomObjectManager::RuntimeObjectIds(/*include_prison=*/true)) {
    custom_count += std::min(obj_manager.GetSubtypeCount(object_id),
                             kPersistedCustomSubtypeSlots);
  }

  const std::string custom_mode_label =
      absl::StrFormat("Custom Assets (%d)", custom_count);
  const zelda3::ExpandedEntityCatalog* expanded_catalog_for_tabs =
      expanded_catalog();
  const std::string expanded_mode_label =
      ExpandedCatalogHasObjects(expanded_catalog_for_tabs)
          ? absl::StrFormat("Expanded (%zu)",
                            expanded_catalog_for_tabs->objects().size())
          : std::string("Expanded");
  // Keep every tab on one row while they fit; at large font scales or narrow
  // widths the third tab wraps to its own row instead of clipping.
  const ImGuiStyle& tab_style = ImGui::GetStyle();
  const float tabs_width =
      ImGui::CalcTextSize(tr("Objects")).x +
      ImGui::CalcTextSize(custom_mode_label.c_str()).x +
      ImGui::CalcTextSize(expanded_mode_label.c_str()).x +
      (tab_style.FramePadding.x * 2.0f + tab_style.ItemSpacing.x) * 3.0f;
  const int tab_columns =
      ImGui::GetContentRegionAvail().x >= tabs_width ? 3 : 2;
  if (ImGui::BeginTable(
          "##ObjectBrowserMode", tab_columns,
          ImGuiTableFlags_SizingStretchSame | ImGuiTableFlags_NoPadOuterX)) {
    ImGui::TableNextColumn();
    if (ImGui::Selectable(tr("Objects"), browser_mode_ == BrowserMode::kObjects,
                          0, ImVec2(ImGui::GetContentRegionAvail().x, 0.0f))) {
      browser_mode_ = BrowserMode::kObjects;
    }
    ImGui::TableNextColumn();
    if (ImGui::Selectable(custom_mode_label.c_str(),
                          browser_mode_ == BrowserMode::kCustomAssets, 0,
                          ImVec2(ImGui::GetContentRegionAvail().x, 0.0f))) {
      browser_mode_ = BrowserMode::kCustomAssets;
    }
    ImGui::TableNextColumn();
    if (ImGui::Selectable(expanded_mode_label.c_str(),
                          browser_mode_ == BrowserMode::kExpanded, 0,
                          ImVec2(ImGui::GetContentRegionAvail().x, 0.0f))) {
      browser_mode_ = BrowserMode::kExpanded;
    }
    gui::AutoRegisterLastItem("selectable", "browser_mode_expanded");
    ImGui::EndTable();
  }

  if (browser_mode_ == BrowserMode::kCustomAssets) {
    DrawCustomObjectAssetBrowser();
    return;
  }
  if (browser_mode_ == BrowserMode::kExpanded) {
    ImGui::Spacing();
    DrawExpandedObjectBrowser(expanded_search_buffer_, /*draw_search=*/true,
                              /*sort_by_name=*/false);
    return;
  }
  ImGui::Spacing();

  const ImGuiStyle& style = ImGui::GetStyle();
  const float control_spacing = std::max(2.0f, style.ItemSpacing.x * 0.5f);
  {
    gui::StyleVarGuard toolbar_spacing_guard(
        ImGuiStyleVar_ItemSpacing,
        ImVec2(control_spacing, std::max(2.0f, style.ItemSpacing.y * 0.5f)));

    const float toolbar_width =
        std::max(ImGui::GetContentRegionAvail().x, 1.0f);
    const float button_h = ImGui::GetFrameHeight();
    const bool has_search = object_search_buffer_[0] != '\0';
    const float size_btn_w = button_h;
    const float more_btn_w = button_h;
    const float clear_btn_w = has_search ? button_h : 0.0f;
    const float search_w =
        std::max(ImGui::GetFontSize() * 4.6f,
                 toolbar_width - size_btn_w - more_btn_w - clear_btn_w -
                     control_spacing * (has_search ? 3.0f : 2.0f));

    ImGui::SetNextItemWidth(search_w);
    ImGui::InputTextWithHint("##ObjectSearch", "Search by name or hex ID...",
                             object_search_buffer_,
                             sizeof(object_search_buffer_));
    if (has_search) {
      ImGui::SameLine(0.0f, control_spacing);
      if (gui::SmallIconButton(ICON_MD_CLOSE "##ClearSearch", clear_btn_w)) {
        object_search_buffer_[0] = '\0';
      }
      if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip(tr("Clear search"));
      }
    }
    ImGui::SameLine(0.0f, control_spacing);
    const char* size_icon = object_grid_density_ == 0
                                ? "S"
                                : (object_grid_density_ == 2 ? "L" : "M");
    if (ImGui::Button(size_icon, ImVec2(size_btn_w, 0.0f))) {
      object_grid_density_ = (object_grid_density_ + 1) % 3;
    }
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip(tr("Card size: %s (click to cycle)"),
                        kObjectGridDensityLabels[object_grid_density_]);
    }
    ImGui::SameLine(0.0f, control_spacing);
    if (gui::SmallIconButton(ICON_MD_TUNE "##ObjectSelectorMore", more_btn_w)) {
      ImGui::OpenPopup("##ObjectSelectorOptionsPopup");
    }
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip(tr("Object selector options"));
    }

    static const char* kFilterLabels[] = {
        "All categories", "Walls", "Floors", "Chests",
        "Doorways",       "Decor", "Stairs"};
    static const char* kStreamLabels[] = {"All streams", "Type 1", "Type 2",
                                          "Type 3"};

    const float used_width = ImGui::GetFrameHeight() +
                             ImGui::CalcTextSize("Used here").x +
                             style.ItemInnerSpacing.x;
    const float category_width =
        std::max(1.0f, toolbar_width - used_width - control_spacing);

    ImGui::SetNextItemWidth(category_width);
    ImGui::Combo("##ObjectFilterType", &object_type_filter_, kFilterLabels,
                 IM_ARRAYSIZE(kFilterLabels));
    if (object_type_filter_ == 4 && ImGui::IsItemHovered()) {
      ImGui::SetTooltip(
          tr("Doorways are tile objects. Use the Door Editor "
             "to place or change room doors."));
    }
    ImGui::SameLine(0.0f, control_spacing);
    ImGui::Checkbox("Used here", &used_here_only_);
    if (ImGui::BeginPopup("##ObjectSelectorOptionsPopup")) {
      const bool has_filters = object_search_buffer_[0] != '\0' ||
                               object_type_filter_ != 0 ||
                               object_stream_filter_ != 0 || used_here_only_;
      if (ImGui::MenuItem(tr("Clear filters"), nullptr, false, has_filters)) {
        object_search_buffer_[0] = '\0';
        object_type_filter_ = 0;
        object_stream_filter_ = 0;
        used_here_only_ = false;
      }

      ImGui::SetNextItemWidth(ImGui::GetFontSize() * 10.0f);
      ImGui::Combo("Object stream", &object_stream_filter_, kStreamLabels,
                   IM_ARRAYSIZE(kStreamLabels));

      ImGui::SeparatorText(tr("Display"));
      ImGui::Checkbox(tr("Show thumbnails"), &enable_object_previews_);
      if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip(
            tr("Show rendered object thumbnails in the selector.\n"
               "Requires a room to be loaded and may cost some performance."));
      }
      ImGui::Checkbox(tr("Hover details (Alt)"), &show_hover_details_);
      if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip(
            tr("Show object details tooltip on hover.\n"
               "Hold Alt anytime to peek while disabled."));
      }
      ImGui::SeparatorText(tr("Card size"));
      for (int density = 0; density < 3; ++density) {
        if (ImGui::MenuItem(kObjectGridDensityLabels[density], nullptr,
                            object_grid_density_ == density)) {
          object_grid_density_ = density;
        }
      }

      ImGui::EndPopup();
    }
  }

  const auto name_strip = ReserveBrowserNameStrip();
  std::string browser_name =
      selected_object_id_ >= 0
          ? absl::StrFormat("0x%03X  %s", selected_object_id_,
                            zelda3::GetObjectName(selected_object_id_))
          : tr("Point to an object; right-click for details");

  // The grid is the selector's sole scroll owner. Calculate its geometry only
  // after entering the child so themed padding and the scrollbar are included.
  const float child_height = std::max(ImGui::GetContentRegionAvail().y,
                                      std::max(minimum_grid_height, 1.0f));
  if (ImGui::BeginChild("##ObjectGrid", ImVec2(0, child_height),
                        ImGuiChildFlags_None)) {
    const float item_spacing = control_spacing;
    // Measure inside the child after padding and scrollbar reservation.
    const auto grid_layout = ResolveObjectPreviewGrid(
        ImGui::GetContentRegionAvail().x,
        GetObjectGridItemSize(object_grid_density_), item_spacing);
    const float item_size = grid_layout.item_size;
    const int columns = grid_layout.columns;
    gui::StyleVarGuard grid_spacing_guard(
        ImGuiStyleVar_ItemSpacing,
        ImVec2(item_spacing, std::max(item_spacing, style.ItemSpacing.y)));

    // Iterate through all object ranges
    for (const auto& range : ranges) {
      if (!MatchesDungeonObjectStreamFilter(range.start,
                                            object_stream_filter_)) {
        continue;
      }

      if (object_stream_filter_ == 0) {
        ImGui::TextDisabled("%s  0x%03X-0x%03X", range.label, range.start,
                            range.end);
      }

      int current_column = 0;

      for (int obj_id = range.start; obj_id <= range.end; ++obj_id) {
        if (core::FeatureFlags::get().kEnableCustomObjects &&
            zelda3::CustomObjectManager::RuntimeSubtypeCountForObject(obj_id) >
                0) {
          // Custom-enabled runtime families are shown only in Custom Assets,
          // where an exact subtype and validated source asset are required.
          continue;
        }
        if (!MatchesObjectFilter(obj_id, object_type_filter_)) {
          continue;
        }
        if (!MatchesRoomUsage(obj_id))
          continue;
        if (!MatchesDungeonObjectStreamFilter(obj_id, object_stream_filter_)) {
          continue;
        }

        std::string full_name = zelda3::GetObjectName(obj_id);
        if (!MatchesObjectSearch(obj_id, full_name)) {
          continue;
        }

        if (current_column > 0) {
          ImGui::SameLine(0.0f, item_spacing);
        } else {
          ImGui::SetCursorPosX(ImGui::GetCursorPosX() +
                               grid_layout.leading_inset);
        }

        gui::IdScope obj_scope(obj_id);

        // Create selectable button for object
        bool is_selected = (selected_object_id_ == obj_id);
        ImVec2 button_size(item_size, item_size);

        // The item rectangle also positions the art, footer and outline.
        // Keep the half-spacing outside both the card and its hit target.
        if (ImGui::Selectable("", is_selected,
                              ImGuiSelectableFlags_NoPadWithHalfSpacing,
                              button_size)) {
          SelectObject(obj_id);
        }
        const bool item_visible = ImGui::IsItemVisible();
        // Routine symbology — one fast registry lookup per visible card only.
        // Off-screen items are skipped entirely (no work queued until culled).
        zelda3::DrawRoutineSymbology sym;
        if (item_visible) {
          sym = zelda3::GetSymbologyForObject(static_cast<int16_t>(obj_id));
        }
        ImVec2 button_pos = ImGui::GetItemRectMin();
        DrawObjectContextMenu(obj_id);
        gui::BeginRoomObjectDragSource(
            static_cast<uint16_t>(obj_id), current_room_id_, 0, 0,
            zelda3::DefaultRoomObjectSizeForPlacement(obj_id));
        ImDrawList* draw_list = ImGui::GetWindowDrawList();
        const bool show_id = item_size >= 32.0f;
        const float footer_height =
            show_id ? std::min(item_size * 0.32f, ImGui::GetFontSize() + 3.0f)
                    : 0.0f;
        const float card_padding = std::min(3.0f, item_size * 0.08f);
        const ImVec2 preview_pos(button_pos.x + card_padding,
                                 button_pos.y + card_padding);
        const ImVec2 preview_box(
            std::max(1.0f, item_size - card_padding * 2.0f),
            std::max(1.0f, item_size - footer_height - card_padding * 2.0f));

        // Only attempt graphical preview if enabled (performance optimization)
        bool rendered = false;
        if (item_visible && enable_object_previews_) {
          rendered = DrawObjectPreview(MakePreviewObject(obj_id), preview_pos,
                                       preview_box);
        }

        if (item_visible && !rendered) {
          std::string symbol = GetObjectTypeSymbol(obj_id);
          DrawFallbackPreviewTile(
              draw_list, preview_pos, preview_box,
              ImGui::ColorConvertU32ToFloat4(GetObjectTypeColor(obj_id)),
              symbol.c_str());
        }

        const bool item_hovered = ImGui::IsItemHovered();
        if (item_visible && (is_selected || item_hovered)) {
          const ImU32 border_color =
              ImGui::GetColorU32(is_selected ? theme.dungeon.selection_primary
                                             : theme.agent.panel_border);
          draw_list->AddRect(
              button_pos,
              ImVec2(button_pos.x + item_size, button_pos.y + item_size),
              border_color, 2.0f, is_selected ? 2.0f : 1.0f);
        }

        // Compact routine symbology badge — top-right corner overlay, drawn
        // over both graphical thumbnails and fallback tiles.  Only rendered
        // for visible cards (sym is only populated when item_visible).
        // Skipped for unmapped objects (badge == "?") to reduce visual noise.
        if (item_visible && !sym.badge.empty() && sym.badge != "?") {
          const ImVec2 badge_text_size =
              ImGui::CalcTextSize(sym.badge.c_str(), nullptr, true);
          const float badge_pad = 2.0f;
          const float badge_w = badge_text_size.x + badge_pad * 2.0f;
          const float badge_h = badge_text_size.y + badge_pad;
          const ImVec2 badge_tl(button_pos.x + item_size - badge_w,
                                button_pos.y);
          const ImVec2 badge_br(button_pos.x + item_size,
                                button_pos.y + badge_h);
          draw_list->AddRectFilled(
              badge_tl, badge_br,
              ImGui::GetColorU32(WithAlpha(theme.agent.panel_bg_darker, 0.82f)),
              1.5f);
          // BothBG routines use the wall-accent color; others use secondary
          // text so the badge never competes with the thumbnail content.
          const gui::Color badge_color =
              sym.dual_layer ? theme.dungeon.object_wall : theme.text_secondary;
          draw_list->AddText(
              ImVec2(badge_tl.x + badge_pad, badge_tl.y + badge_pad * 0.5f),
              ImGui::GetColorU32(badge_color), sym.badge.c_str());
        }

        if (item_visible && show_id) {
          const ImVec2 card_bottom(button_pos.x + item_size,
                                   button_pos.y + item_size);
          const float footer_y = card_bottom.y - footer_height;
          draw_list->AddRectFilled(
              ImVec2(button_pos.x, footer_y), card_bottom,
              ImGui::GetColorU32(WithAlpha(theme.agent.panel_bg_darker, 0.88f)),
              2.0f);
          std::string id_text = absl::StrFormat("%03X", obj_id);
          ImVec2 id_size = ImGui::CalcTextSize(id_text.c_str());
          ImVec2 id_pos = ImVec2(button_pos.x + (item_size - id_size.x) / 2,
                                 footer_y + (footer_height - id_size.y) * 0.5f);
          draw_list->AddText(id_pos, ImGui::GetColorU32(theme.text_primary),
                             id_text.c_str());
        }

        if (item_hovered) {
          browser_name = absl::StrFormat("0x%03X  %s", obj_id, full_name);
          if (gui::TileSelectorWidget::ShouldShowHoverTooltip(
                  show_hover_details_, ImGui::GetIO().KeyAlt)) {
            ImGui::BeginTooltip();
            DrawObjectDetails(obj_id, -1);
            ImGui::EndTooltip();
          }
        }

        current_column = (current_column + 1) % columns;
      }  // end object loop
    }  // end range loop
    DrawLibraryContextMenu();
  }

  ImGui::EndChild();
  DrawBrowserNameStrip(name_strip, browser_name);
}

namespace {

constexpr size_t kExpandedSearchCapacity = 64;

const char* ExpandedDrawKindLabel(zelda3::ExpandedObjectDrawKind kind) {
  switch (kind) {
    case zelda3::ExpandedObjectDrawKind::kNull:
      return "None";
    case zelda3::ExpandedObjectDrawKind::kBytecodeTilemap:
      return "Bytecode tilemap";
    case zelda3::ExpandedObjectDrawKind::kOrientedVariants:
      return "Oriented variants";
    case zelda3::ExpandedObjectDrawKind::kParametricRoutine:
      return "Parametric routine";
  }
  return "Unknown";
}

}  // namespace

void DungeonObjectSelector::DrawExpandedObjectSummary(
    const zelda3::ExpandedEntityCatalog& catalog,
    const zelda3::ExpandedObjectDef& def, uint8_t param) {
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  ImGui::TextColored(theme.selection_primary, "0x%03X  %s", def.id,
                     ExpandedObjectDisplayName(def).c_str());
  if (!def.slug.empty()) {
    ImGui::TextColored(theme.text_secondary, "%s", def.slug.c_str());
  }
  if (!def.category.empty()) {
    ImGui::Text("Category: %s", def.category.c_str());
  }
  ImGui::Text("Size: %s", FormatExpandedTile8Size(catalog, def, param).c_str());
  ImGui::Text("Draw: %s", ExpandedDrawKindLabel(def.draw_kind));
  const auto choices = ResolveExpandedParamChoices(def);
  if (!choices.empty()) {
    ImGui::Text("Variants: %zu", choices.size());
  } else if (ExpandedObjectUsesLengthParam(def)) {
    ImGui::TextUnformatted("Length parameter: 0-15");
  }
  if ((def.entry_flags & zelda3::kExpandedEntryFlagForceBothBgs) != 0) {
    ImGui::TextUnformatted("Draws on both BGs");
  }
  ImGui::Text("Source: %s%s", def.compiled_in_rom ? "ROM table" : "manifest",
              def.has_json_overlay ? " + JSON overlay" : "");
  const ExpandedResidentArtStatus art =
      GetExpandedResidentArtStatus(catalog, def);
  switch (art.state) {
    case ExpandedResidentArtStatus::State::kMismatch:
      ImGui::TextColored(gui::GetWarningColor(),
                         ICON_MD_WARNING " Resident art mismatch: %s",
                         art.message.c_str());
      break;
    case ExpandedResidentArtStatus::State::kUnknown:
      ImGui::TextColored(theme.text_secondary, "%s", art.message.c_str());
      break;
    case ExpandedResidentArtStatus::State::kMatches:
      ImGui::TextColored(gui::GetSuccessColor(),
                         ICON_MD_CHECK_CIRCLE " Resident art verified");
      break;
    case ExpandedResidentArtStatus::State::kNotRequired:
      break;
  }
}

void DungeonObjectSelector::DrawExpandedObjectSelection(
    const zelda3::ExpandedEntityCatalog& catalog) {
  const zelda3::ExpandedObjectDef* def =
      expanded_selected_id_ >= 0
          ? catalog.FindObject(static_cast<uint16_t>(expanded_selected_id_))
          : nullptr;
  if (def == nullptr) {
    gui::TextWrapScope wrap(0.0f);
    ImGui::TextDisabled("%s",
                        tr("Pick an expanded object, then place it on the "
                           "room canvas."));
    return;
  }

  const float panel_height =
      std::clamp(ImGui::GetContentRegionAvail().y * 0.45f,
                 ImGui::GetFrameHeight() * 5.0f, ImGui::GetFontSize() * 16.0f);
  if (!ImGui::BeginChild("##ExpandedSelection", ImVec2(0, panel_height),
                         ImGuiChildFlags_Borders)) {
    ImGui::EndChild();
    return;
  }
  {
    // The wrap scope must end before the child does.
    gui::TextWrapScope wrap(0.0f);
    bool changed = false;
    const auto choices = ResolveExpandedParamChoices(*def);
    if (!choices.empty()) {
      std::string preview = "Variant";
      for (const auto& choice : choices) {
        if (choice.value == expanded_param_) {
          preview = absl::StrFormat("%X  %s", choice.value, choice.label);
        }
      }
      ImGui::SetNextItemWidth(-1.0f);
      if (ImGui::BeginCombo("##ExpandedParam", preview.c_str())) {
        for (const auto& choice : choices) {
          const std::string label =
              absl::StrFormat("%X  %s", choice.value, choice.label);
          if (ImGui::Selectable(label.c_str(),
                                choice.value == expanded_param_)) {
            expanded_param_ = choice.value;
            changed = true;
          }
        }
        ImGui::EndCombo();
      }
      gui::AutoRegisterLastItem("combo", "expanded_param");
    } else if (ExpandedObjectUsesLengthParam(*def)) {
      ImGui::SetNextItemWidth(-1.0f);
      changed |= ImGui::SliderInt("##ExpandedLength", &expanded_param_, 0, 15,
                                  "Length %d");
      gui::AutoRegisterLastItem("slider", "expanded_length");
    }
    if ((def->entry_flags & zelda3::kExpandedEntryFlagAllowHvFlip) != 0) {
      changed |= ImGui::Checkbox("H flip", &expanded_flip_h_);
      const float next_x =
          ImGui::GetItemRectMax().x + ImGui::GetStyle().ItemSpacing.x +
          ImGui::GetFrameHeight() + ImGui::CalcTextSize("V flip").x +
          ImGui::GetStyle().ItemInnerSpacing.x;
      if (next_x <=
          ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x) {
        ImGui::SameLine();
      }
      changed |= ImGui::Checkbox("V flip", &expanded_flip_v_);
    }
    if (changed) {
      const absl::Status status = SelectExpandedObject(
          def->id, static_cast<uint8_t>(std::clamp(expanded_param_, 0, 0x0F)));
      expanded_error_ =
          status.ok() ? std::string() : std::string(status.message());
    }
    if (!expanded_error_.empty()) {
      ImGui::TextColored(gui::GetErrorColor(), "%s", expanded_error_.c_str());
    }
    DrawExpandedObjectSummary(
        catalog, *def,
        static_cast<uint8_t>(std::clamp(expanded_param_, 0, 0x0F)));
  }
  ImGui::EndChild();
}

void DungeonObjectSelector::DrawExpandedObjectBrowser(char* search,
                                                      bool draw_search,
                                                      bool sort_by_name) {
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  const zelda3::ExpandedEntityCatalog* catalog = expanded_catalog();
  if (!ExpandedCatalogHasObjects(catalog)) {
    gui::TextWrapScope wrap(0.0f);
    ImGui::TextColored(
        theme.text_secondary, "%s",
        tr("No expanded object table (OOSO) is loaded. Expanded ($F7) objects "
           "appear here when the ROM or project manifest provides one."));
    return;
  }

  if (draw_search) {
    const bool has_search = search[0] != '\0';
    const float clear_width =
        has_search
            ? ImGui::GetFrameHeight() + ImGui::GetStyle().ItemInnerSpacing.x
            : 0.0f;
    ImGui::SetNextItemWidth(
        std::max(1.0f, ImGui::GetContentRegionAvail().x - clear_width));
    ImGui::InputTextWithHint("##ExpandedSearch",
                             "Search name, slug or hex ID...", search,
                             kExpandedSearchCapacity);
    gui::AutoRegisterLastItem("input_text", "expanded_search");
    if (has_search) {
      ImGui::SameLine(0.0f, ImGui::GetStyle().ItemInnerSpacing.x);
      if (gui::SmallIconButton(ICON_MD_CLOSE "##ClearExpandedSearch")) {
        search[0] = '\0';
      }
      ImGui::SetItemTooltip("%s", tr("Clear search"));
    }
  }

  const std::vector<std::string> categories =
      ExpandedObjectCategories(*catalog);
  if (!categories.empty()) {
    const std::string preview = expanded_category_.empty()
                                    ? std::string(tr("All categories"))
                                    : expanded_category_;
    ImGui::SetNextItemWidth(-1.0f);
    if (ImGui::BeginCombo("##ExpandedCategory", preview.c_str())) {
      if (ImGui::Selectable(tr("All categories"), expanded_category_.empty())) {
        expanded_category_.clear();
      }
      for (const std::string& category : categories) {
        if (ImGui::Selectable(category.c_str(),
                              category == expanded_category_)) {
          expanded_category_ = category;
        }
      }
      ImGui::EndCombo();
    }
    gui::AutoRegisterLastItem("combo", "expanded_category");
  }

  DrawExpandedObjectSelection(*catalog);

  const auto entries =
      FilterExpandedObjects(*catalog, {.query = search,
                                       .category = expanded_category_,
                                       .sort_by_name = sort_by_name});
  const float list_height =
      std::max(ImGui::GetContentRegionAvail().y, ImGui::GetFontSize() * 10.0f);
  if (ImGui::BeginChild("##ExpandedObjectList", ImVec2(0, list_height),
                        ImGuiChildFlags_None)) {
    const ImGuiStyle& style = ImGui::GetStyle();
    const float line_height = ImGui::GetTextLineHeight();
    const float pad = std::max(2.0f, style.FramePadding.y * 0.5f);
    const float row_height = line_height * 2.0f + pad * 2.0f;
    for (const zelda3::ExpandedObjectDef* def : entries) {
      gui::IdScope entry_scope(static_cast<int>(def->id));
      const bool selected = expanded_selected_id_ == def->id;
      if (ImGui::Selectable("##ExpandedRow", selected, 0,
                            ImVec2(0.0f, row_height))) {
        const absl::Status status = SelectExpandedObject(def->id);
        expanded_error_ =
            status.ok() ? std::string() : std::string(status.message());
      }
      gui::AutoRegisterLastItem(
          "selectable", absl::StrFormat("place_expanded_%03X", def->id));
      if (ImGui::IsItemVisible()) {
        const ImVec2 min = ImGui::GetItemRectMin();
        const ImVec2 max = ImGui::GetItemRectMax();
        const ExpandedResidentArtStatus art =
            GetExpandedResidentArtStatus(*catalog, *def);
        const bool mismatch =
            art.state == ExpandedResidentArtStatus::State::kMismatch;
        const float badge_width =
            mismatch ? ImGui::CalcTextSize(ICON_MD_WARNING).x + pad : 0.0f;
        const float text_width =
            std::max(4.0f, max.x - min.x - pad * 2.0f - badge_width);
        const uint8_t param = NormalizeExpandedParam(*def, def->default_param);
        std::string detail = FormatExpandedTile8Size(*catalog, *def, param);
        if (!def->slug.empty()) {
          detail = def->slug + "  " + detail;
        }
        const auto variant_count = ResolveExpandedParamChoices(*def).size();
        if (variant_count > 1) {
          detail += absl::StrFormat("  %zu var", variant_count);
        }
        auto* draw = ImGui::GetWindowDrawList();
        draw->PushClipRect(min, max, true);
        draw->AddText(ImVec2(min.x + pad, min.y + pad),
                      ImGui::GetColorU32(theme.text_primary),
                      workbench::DungeonBrowserEllipsize(
                          absl::StrFormat("0x%03X  %s", def->id,
                                          ExpandedObjectDisplayName(*def)),
                          text_width)
                          .c_str());
        draw->AddText(
            ImVec2(min.x + pad, min.y + pad + line_height),
            ImGui::GetColorU32(theme.text_secondary),
            workbench::DungeonBrowserEllipsize(detail, text_width).c_str());
        if (mismatch) {
          draw->AddText(ImVec2(max.x - badge_width, min.y + pad),
                        ImGui::GetColorU32(gui::GetWarningColor()),
                        ICON_MD_WARNING);
        }
        draw->PopClipRect();
      }
      if (ImGui::IsItemHovered() &&
          gui::TileSelectorWidget::ShouldShowHoverTooltip(
              show_hover_details_, ImGui::GetIO().KeyAlt)) {
        ImGui::BeginTooltip();
        {
          gui::TextWrapScope wrap(ImGui::GetCursorPosX() +
                                  ImGui::GetFontSize() * 20.0f);
          DrawExpandedObjectSummary(
              *catalog, *def, NormalizeExpandedParam(*def, def->default_param));
        }
        ImGui::EndTooltip();
      }
      if (ImGui::BeginPopupContextItem("##ExpandedActions")) {
        if (ImGui::MenuItem(tr("Copy hex ID"))) {
          ImGui::SetClipboardText(absl::StrFormat("0x%03X", def->id).c_str());
        }
        if (ImGui::MenuItem(tr("Copy slug"), nullptr, false,
                            !def->slug.empty())) {
          ImGui::SetClipboardText(def->slug.c_str());
        }
        ImGui::EndPopup();
      }
    }
    if (entries.empty()) {
      ImGui::TextDisabled("%s", tr("No matches"));
    }
  }
  ImGui::EndChild();
}

void DungeonObjectSelector::DrawNewObjectDialog() {
  if (const auto created = create_dialog_.Draw()) {
    InvalidatePreviewCache();
    SynchronizeCustomObjectGeneration();
    custom_asset_family_id_ = created->first;
    custom_asset_subtype_ = created->second;
    const absl::Status open_status =
        OpenExistingCustomObjectEditor(static_cast<int16_t>(created->first),
                                       created->second, current_room_id_);
    custom_object_action_error_ =
        open_status.ok() ? std::string() : std::string(open_status.message());
  }
}

void DungeonObjectSelector::DrawNewObjectMenuItem(int family_id) {
  if (ImGui::MenuItem(tr("New custom object..."), nullptr, false,
                      create_dialog_.has_host())) {
    create_dialog_.Open(family_id);
  }
  if (!create_dialog_.has_host() &&
      ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
    ImGui::SetTooltip("%s", tr("Open a project to create custom objects"));
  }
}

void DungeonObjectSelector::DrawLibraryContextMenu() {
  if (core::FeatureFlags::get().kEnableCustomObjects &&
      ImGui::BeginPopupContextWindow(
          "##LibraryActions",
          ImGuiPopupFlags_MouseButtonRight | ImGuiPopupFlags_NoOpenOverItems)) {
    DrawNewObjectMenuItem(custom_asset_family_id_);
    ImGui::EndPopup();
  }
}

void DungeonObjectSelector::DrawObjectContextMenu(int object_id, int subtype) {
  if (!ImGui::BeginPopupContextItem("##ObjectActions"))
    return;
  const bool supported =
      subtype >= 0
          ? GetCustomObjectAssetStatus(object_id, subtype).ok()
          : zelda3::ObjectTileEditor::IsEditableStandardObject(object_id);
  const bool has_context = rooms_ && rooms_->GetIfLoaded(current_room_id_);
  const bool can_edit =
      supported && has_context &&
      (subtype >= 0 ? tile_editor_panel_ != nullptr
                    : static_cast<bool>(edit_object_tiles_callback_));
  if (ImGui::MenuItem("Edit tiles...", nullptr, false, can_edit)) {
    const auto status =
        subtype >= 0 ? OpenExistingCustomObjectEditor(object_id, subtype,
                                                      current_room_id_)
                     : edit_object_tiles_callback_(
                           current_room_id_, MakePreviewObject(object_id));
    custom_object_action_error_ =
        status.ok() ? "" : std::string(status.message());
  }
  if (!supported && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
    ImGui::SetTooltip(
        "Tile editing is available for straight walls, 4x4 corners, "
        "fixed 2x2 objects and custom assets. This layout is not supported "
        "yet.");
  }
  if (core::FeatureFlags::get().kEnableCustomObjects)
    DrawNewObjectMenuItem(subtype >= 0 ? object_id : custom_asset_family_id_);
  ImGui::Separator();
  if (ImGui::BeginMenu("Details")) {
    DrawObjectDetails(object_id, subtype);
    ImGui::EndMenu();
  }
  ImGui::EndPopup();
}

void DungeonObjectSelector::DrawObjectDetails(int object_id, int subtype) {
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  gui::TextWrapScope wrap_scope(ImGui::GetCursorPosX() +
                                ImGui::GetFontSize() * 20.0f);
  if (subtype >= 0) {
    auto& manager = zelda3::CustomObjectManager::Get();
    const auto binding = manager.ResolveSlotBinding(object_id, subtype);
    ImGui::TextColored(theme.selection_primary, "Custom 0x%02X:%02X", object_id,
                       subtype);
    ImGui::TextWrapped(
        "%s", GetDungeonCustomObjectSlotName(object_id, subtype).c_str());
    ImGui::Separator();
    ImGui::TextWrapped("File: %s", binding.ok() && !binding->filename.empty()
                                       ? binding->filename.c_str()
                                       : "(unmapped)");
    if (binding.ok()) {
      ImGui::TextWrapped("Mapping: %s",
                         CustomObjectMappingOriginLabel(binding->origin));
    }
    const auto status = GetCustomObjectAssetStatus(object_id, subtype);
    ImGui::TextColored(
        status.ok() ? theme.agent.status_success : theme.agent.status_error,
        "%s",
        status.ok() ? "Asset decoded and ready"
                    : std::string(status.message()).c_str());
  } else {
    ImGui::TextColored(theme.selection_primary, "Object 0x%03X", object_id);
    ImGui::TextWrapped("%s", zelda3::GetObjectName(object_id).c_str());
    const auto sym =
        zelda3::GetSymbologyForObject(static_cast<int16_t>(object_id));
    ImGui::Text("Subtype %d", zelda3::GetObjectSubtype(object_id));
    if (!sym.family.empty()) {
      ImGui::TextWrapped("Routine: %s", sym.family.c_str());
    }
    if (sym.dual_layer) {
      ImGui::TextColored(theme.dungeon.object_wall,
                         "BothBG: writes to BG1 and BG2");
    }
    const auto* room = rooms_ ? rooms_->GetIfLoaded(current_room_id_) : nullptr;
    if (rom_ && room) {
      const uint8_t size = zelda3::DefaultRoomObjectSizeForPlacement(object_id);
      const uint32_t key = MakeLayoutCacheKey(object_id, size, room);
      auto layout = layout_cache_.find(key);
      if (layout == layout_cache_.end()) {
        zelda3::ObjectTileEditor editor(rom_);
        auto captured = editor.CaptureObjectLayout(
            object_id, *room, current_palette_group_, size);
        if (captured.ok()) {
          layout = layout_cache_.emplace(key, std::move(*captured)).first;
        }
      }
      if (layout != layout_cache_.end()) {
        const auto& value = layout->second;
        ImGui::Text("Tiles: %zu", value.cells.size());
        if (value.bounds_width > 0 && value.bounds_height > 0) {
          // Large floor/wall objects must not expand the details past the menu.
          const float preview_w = ImGui::GetFontSize() * 12.3f;
          const float preview_h = ImGui::GetFontSize() * 9.2f;
          const float scale = std::min({4.0f, preview_w / value.bounds_width,
                                        preview_h / value.bounds_height});
          const ImVec2 origin = ImGui::GetCursorScreenPos();
          const ImVec2 size(value.bounds_width * scale,
                            value.bounds_height * scale);
          auto* draw = ImGui::GetWindowDrawList();
          draw->PushClipRect(
              origin, ImVec2(origin.x + size.x, origin.y + size.y), true);
          for (const auto& cell : value.cells) {
            const ImVec2 start(origin.x + cell.rel_x * scale,
                               origin.y + cell.rel_y * scale);
            const ImVec2 end(start.x + scale, start.y + scale);
            draw->AddRectFilled(start, end,
                                ThemeColor(theme.dungeon.grid_cell_highlight));
            draw->AddRect(start, end, ThemeColor(theme.agent.panel_border));
          }
          draw->PopClipRect();
          ImGui::Dummy(size);
        }
      }
    }
  }
}

bool DungeonObjectSelector::MatchesRoomUsage(int obj_id) const {
  if (!used_here_only_)
    return true;
  const auto* room = rooms_ ? rooms_->GetIfLoaded(current_room_id_) : nullptr;
  if (!room)
    return false;
  const auto& objects = room->GetTileObjects();
  return std::any_of(
      objects.begin(), objects.end(),
      [obj_id](const auto& object) { return object.id_ == obj_id; });
}

bool DungeonObjectSelector::MatchesObjectFilter(int obj_id, int filter_type) {
  constexpr std::array<const char*, 6> kCategories = {
      "Walls", "Floors", "Chests", "Doors", "Decorations", "Stairs"};
  if (filter_type < 1 || filter_type > static_cast<int>(kCategories.size())) {
    return true;
  }
  const auto category = zelda3::ObjectCategories::GetObjectCategory(obj_id);
  return category.ok() && *category == kCategories[filter_type - 1];
}

bool DungeonObjectSelector::MatchesObjectSearch(int obj_id,
                                                const std::string& name,
                                                int subtype) const {
  if (object_search_buffer_[0] == '\0') {
    return true;
  }

  auto to_lower = [](std::string value) {
    std::transform(value.begin(), value.end(), value.begin(),
                   [](unsigned char c) { return std::tolower(c); });
    return value;
  };

  std::string needle = to_lower(object_search_buffer_);
  std::string name_lower = to_lower(name);

  std::string id_hex = absl::StrFormat("%03X", obj_id);
  std::string id_lower = to_lower(id_hex);
  std::string id_pref = "0x" + id_lower;

  if (name_lower.find(needle) != std::string::npos) {
    return true;
  }
  if (id_lower.find(needle) != std::string::npos ||
      id_pref.find(needle) != std::string::npos) {
    return true;
  }

  if (subtype >= 0) {
    std::string sub_hex = absl::StrFormat("%02X", subtype);
    std::string sub_lower = to_lower(sub_hex);
    std::string combined = id_lower + ":" + sub_lower;
    std::string combined_pref = "0x" + combined;
    if (combined.find(needle) != std::string::npos ||
        combined_pref.find(needle) != std::string::npos) {
      return true;
    }
  }

  return false;
}

void DungeonObjectSelector::CalculateObjectDimensions(
    const zelda3::RoomObject& object, int& width, int& height) {
  auto [w, h] = zelda3::DimensionService::Get().GetPixelDimensions(object);
  width = std::min(w, 256);
  height = std::min(h, 256);
}

void DungeonObjectSelector::EnsureRegistryInitialized() {
  if (registry_initialized_)
    return;
  object_registry_.RegisterVanillaRange(0x000, 0x1FF);
  registry_initialized_ = true;
}

void DungeonObjectSelector::SynchronizeCustomObjectGeneration() {
  const bool custom_objects_enabled =
      core::FeatureFlags::get().kEnableCustomObjects;
  const uint64_t generation =
      zelda3::CustomObjectManager::Get().asset_generation();
  const bool custom_feature_changed =
      custom_objects_enabled != observed_custom_objects_enabled_;
  if (generation == observed_custom_object_generation_ &&
      !custom_feature_changed) {
    return;
  }

  if (rooms_ != nullptr) {
    rooms_->ForEachMaterialized(
        [](int, zelda3::Room& room) { room.MarkObjectsDirty(); });
  }
  InvalidatePreviewCache();
  observed_custom_object_generation_ = generation;
  observed_custom_objects_enabled_ = custom_objects_enabled;

  const int object_id = preview_object_.id_;
  const int subtype = preview_object_.size_ & 0x1F;
  const bool fixed_runtime_slot =
      IsDungeonCustomObjectRuntimeSlot(object_id, subtype);
  auto& custom_object_manager = zelda3::CustomObjectManager::Get();
  const bool exact_override_mapped_now =
      !fixed_runtime_slot &&
      !custom_object_manager.ResolveFilename(object_id, subtype).empty();
  if (!object_loaded_ || preview_object_.is_expanded_ ||
      (!fixed_runtime_slot && !preview_uses_custom_override_ &&
       !exact_override_mapped_now)) {
    return;
  }

  // A subtype-free vanilla selection for a custom runtime family stores an
  // ordinary size in the
  // same bits used by Oracle's custom dispatch. Never reinterpret that queued
  // placement across either feature-state edge; require a fresh selection.
  if (fixed_runtime_slot && custom_feature_changed) {
    object_loaded_ = false;
    selected_object_id_ = -1;
    preview_uses_custom_override_ = false;
    if (placement_invalidated_callback_) {
      placement_invalidated_callback_();
    }
    return;
  }

  // With the feature stably disabled, these object IDs retain vanilla size
  // semantics. A custom-asset cache or mapping change is irrelevant to that
  // queued placement.
  if (fixed_runtime_slot && !custom_objects_enabled) {
    return;
  }

  if (fixed_runtime_slot &&
      !GetCustomObjectAssetStatus(object_id, subtype).ok()) {
    object_loaded_ = false;
    selected_object_id_ = -1;
    preview_uses_custom_override_ = false;
    if (placement_invalidated_callback_) {
      placement_invalidated_callback_();
    }
    return;
  }

  if (!fixed_runtime_slot) {
    preview_uses_custom_override_ =
        custom_objects_enabled &&
        custom_object_manager.GetObjectInternal(object_id, subtype).ok();
  }

  if (object_selected_callback_) {
    object_selected_callback_(preview_object_);
  }
}

void DungeonObjectSelector::DetachRuntimeContext() {
  edit_object_tiles_callback_ = {};
  rom_ = nullptr;
  game_data_ = nullptr;
  rooms_ = nullptr;
  tile_editor_panel_ = nullptr;
  open_tile_editor_window_callback_ = {};
  open_minecart_editor_window_callback_ = {};
  custom_object_action_error_.clear();
  object_loaded_ = false;
  selected_object_id_ = -1;
  expanded_selected_id_ = -1;
  expanded_error_.clear();
  expanded_art_cache_.clear();
  expanded_lookup_.SetInjected(nullptr);
  expanded_lookup_.Invalidate();
  preview_uses_custom_override_ = false;
  placement_invalidated_callback_ = {};
  InvalidatePreviewCache();
  observed_custom_object_generation_ =
      zelda3::CustomObjectManager::Get().asset_generation();
  observed_custom_objects_enabled_ =
      core::FeatureFlags::get().kEnableCustomObjects;
}

absl::Status DungeonObjectSelector::GetCustomObjectAssetStatus(int object_id,
                                                               int subtype) {
  if (!IsDungeonCustomObjectRuntimeSlot(object_id, subtype)) {
    return absl::OutOfRangeError(
        "Custom object subtype is outside the runtime dispatch table");
  }

  const uint32_t key =
      (static_cast<uint32_t>(object_id) << 8) | static_cast<uint32_t>(subtype);
  if (const auto cached = custom_asset_status_cache_.find(key);
      cached != custom_asset_status_cache_.end()) {
    return cached->second;
  }

  auto object_or =
      zelda3::CustomObjectManager::Get().GetObjectInternal(object_id, subtype);
  absl::Status status = object_or.ok() ? absl::OkStatus() : object_or.status();
  custom_asset_status_cache_.emplace(key, status);
  return status;
}

zelda3::RoomObject DungeonObjectSelector::MakePreviewObject(int obj_id) const {
  zelda3::RoomObject obj(obj_id, 0, 0,
                         zelda3::DefaultRoomObjectSizeForPlacement(obj_id), 0);
  obj.SetRom(rom_);
  return obj;
}

void DungeonObjectSelector::InvalidatePreviewCache() {
  RetirePreviewCache();
  layout_cache_.clear();
  custom_asset_status_cache_.clear();
  ++preview_cache_invalidations_;
}

void DungeonObjectSelector::RetirePreviewCache() {
  auto& arena = gfx::Arena::Get();
  for (auto& [key, preview] : preview_cache_) {
    (void)key;
    if (preview != nullptr) {
      arena.RetireBitmap(preview->bitmap());
    }
  }
  preview_cache_.clear();
  failed_preview_keys_.clear();
}

void DungeonObjectSelector::SynchronizePreviewCacheRoomContext(
    const zelda3::Room& room) {
  const uint64_t object_tile_revision = rom_ ? rom_->object_tile_revision() : 0;
  if (current_room_id_ == cached_preview_room_id_ &&
      room.graphics_revision() == cached_preview_graphics_revision_ &&
      object_tile_revision == cached_preview_object_tile_revision_ &&
      room.blockset() == cached_preview_blockset_ &&
      room.render_entrance_blockset() == cached_preview_entrance_blockset_ &&
      room.palette() == cached_preview_palette_ &&
      room.floor1() == cached_preview_floor1_ &&
      room.floor2() == cached_preview_floor2_) {
    return;
  }

  InvalidatePreviewCache();
  cached_preview_room_id_ = current_room_id_;
  cached_preview_graphics_revision_ = room.graphics_revision();
  cached_preview_object_tile_revision_ = object_tile_revision;
  cached_preview_blockset_ = room.blockset();
  cached_preview_entrance_blockset_ = room.render_entrance_blockset();
  cached_preview_palette_ = room.palette();
  cached_preview_floor1_ = room.floor1();
  cached_preview_floor2_ = room.floor2();
}

uint32_t DungeonObjectSelector::MakeLayoutCacheKey(int object_id,
                                                   uint8_t preview_size,
                                                   const zelda3::Room* room) {
  uint8_t room_floor = 0;
  if (room != nullptr) {
    if (object_id == 0xC4) {
      room_floor = room->floor1() & 0x0F;
    } else if (object_id == 0xDB) {
      room_floor = room->floor2() & 0x0F;
    }
  }

  return (static_cast<uint32_t>(object_id) << 16) |
         (static_cast<uint32_t>(preview_size) << 8) | room_floor;
}

bool DungeonObjectSelector::GetOrCreatePreview(const zelda3::RoomObject& object,
                                               gfx::BackgroundBuffer** out) {
  if (out == nullptr) {
    return false;
  }
  *out = nullptr;
  if (!rom_ || !rom_->is_loaded()) {
    return false;
  }
  SynchronizeCustomObjectGeneration();

  // Check if room context changed - invalidate cache if so
  const zelda3::Room* room =
      rooms_ != nullptr ? rooms_->GetIfLoaded(current_room_id_) : nullptr;
  if (room == nullptr) {
    return false;
  }
  SynchronizePreviewCacheRoomContext(*room);

  // Check if already in cache
  // Key: object, subtype, blockset, palette, and both room floor nibbles.
  // Room/entrance changes clear the complete cache before this lookup.
  const uint8_t preview_size =
      zelda3::CanonicalRoomObjectSize(object.id_, object.size());
  int subtype = preview_size & 0x1F;
  uint64_t cache_key =
      (static_cast<uint64_t>(object.id_) << 32) |
      (static_cast<uint64_t>(subtype) << 24) |
      (static_cast<uint64_t>(cached_preview_blockset_) << 16) |
      (static_cast<uint64_t>(cached_preview_palette_) << 8) |
      (static_cast<uint64_t>(cached_preview_floor1_ & 0x0F) << 4) |
      static_cast<uint64_t>(cached_preview_floor2_ & 0x0F);

  auto it = preview_cache_.find(cache_key);
  if (it != preview_cache_.end()) {
    *out = it->second.get();
    return (*out)->bitmap().texture() != nullptr;
  }
  // Objects whose layout cannot be captured or rendered stay failed until the
  // cache is invalidated; without this every visible card rebuilt an
  // ObjectDrawer and two 512x512 buffers each frame.
  if (failed_preview_keys_.count(cache_key) != 0) {
    return false;
  }

  // Create new preview using ObjectTileEditor
  const uint8_t* gfx_data = room->get_gfx_buffer().data();

  zelda3::ObjectTileEditor editor(rom_);
  auto layout_or = editor.CaptureObjectLayout(
      object.id_, *room, current_palette_group_, preview_size);
  if (!layout_or.ok()) {
    failed_preview_keys_.insert(cache_key);
    return false;
  }
  const auto& layout = layout_or.value();

  // Create preview buffer large enough for object
  int bmp_w = std::max(8, layout.bounds_width * 8);
  int bmp_h = std::max(8, layout.bounds_height * 8);
  auto preview = std::make_unique<gfx::BackgroundBuffer>(bmp_w, bmp_h);
  preview->EnsureBitmapInitialized();

  // Render layout to bitmap
  auto render_status = editor.RenderLayoutToBitmap(
      layout, preview->bitmap(), gfx_data, current_palette_group_);
  if (!render_status.ok()) {
    gfx::Arena::Get().RetireBitmap(preview->bitmap());
    failed_preview_keys_.insert(cache_key);
    return false;
  }

  auto& bitmap = preview->bitmap();
  // Texture creation and SDL sync
  if (!bitmap.surface()) {
    gfx::Arena::Get().RetireBitmap(bitmap);
    failed_preview_keys_.insert(cache_key);
    return false;
  }
  SDL_LockSurface(bitmap.surface());
  memcpy(bitmap.surface()->pixels, bitmap.mutable_data().data(),
         bitmap.mutable_data().size());
  SDL_UnlockSurface(bitmap.surface());

  // Install the owner before queuing CREATE. The renderer may defer this
  // command until DoRender, so the Bitmap address must remain valid even when
  // this frame falls back to the symbolic preview.
  auto [cache_it, inserted] =
      preview_cache_.try_emplace(cache_key, std::move(preview));
  if (!inserted) {
    if (preview != nullptr) {
      gfx::Arena::Get().RetireBitmap(preview->bitmap());
    }
    *out = cache_it->second.get();
    return (*out)->bitmap().texture() != nullptr;
  }

  *out = cache_it->second.get();
  auto& cached_bitmap = (*out)->bitmap();
  gfx::Arena::Get().QueueTextureCommand(gfx::Arena::TextureCommandType::CREATE,
                                        &cached_bitmap);
  gfx::Arena::Get().ProcessTextureQueue(nullptr);

  // A null texture is an expected deferred state when the Arena has no active
  // renderer yet. Keep the cache entry and its queued owner alive; the next
  // frame will draw it after DoRender processes CREATE.
  return cached_bitmap.texture() != nullptr;
}

bool DungeonObjectSelector::DrawObjectPreview(const zelda3::RoomObject& object,
                                              ImVec2 top_left,
                                              ImVec2 box_size) {
  gfx::BackgroundBuffer* preview = nullptr;
  if (!GetOrCreatePreview(object, &preview)) {
    return false;
  }

  // Draw the cached preview image
  auto& bitmap = preview->bitmap();
  if (!bitmap.texture()) {
    return false;
  }

  const DungeonObjectPreviewFit fit = ResolveDungeonObjectPreviewFit(
      static_cast<float>(bitmap.width()), static_cast<float>(bitmap.height()),
      box_size.x, box_size.y);
  if (!fit.valid) {
    return false;
  }

  const ImVec2 image_top_left(top_left.x + fit.x, top_left.y + fit.y);
  const ImVec2 image_bottom_right(image_top_left.x + fit.width,
                                  image_top_left.y + fit.height);
  ImGui::GetWindowDrawList()->AddImage((ImTextureID)(intptr_t)bitmap.texture(),
                                       image_top_left, image_bottom_right,
                                       ImVec2(0, 0), ImVec2(1, 1),
                                       ImGui::GetColorU32(IM_COL32_WHITE));
  return true;
}

absl::Status DungeonObjectSelector::OpenExistingCustomObjectEditor(
    int16_t object_id, int subtype, int room_id) {
  if (tile_editor_panel_ == nullptr) {
    return absl::FailedPreconditionError(
        "Object Tile Editor panel is unavailable");
  }

  const absl::Status open_status = tile_editor_panel_->OpenForCustomObject(
      object_id, subtype, room_id, rooms_, current_palette_group_);
  if (!open_status.ok()) {
    if (tile_editor_panel_->IsOpen() && open_tile_editor_window_callback_) {
      (void)open_tile_editor_window_callback_();
    }
    return open_status;
  }
  if (!open_tile_editor_window_callback_ ||
      !open_tile_editor_window_callback_()) {
    tile_editor_panel_->Close();
    return absl::NotFoundError(
        "Object Tile Editor window is not registered in this session");
  }
  return absl::OkStatus();
}

void DungeonObjectSelector::DrawReloadAssetsButton() {
  if (ImGui::SmallButton(tr("Reload assets"))) {
    zelda3::CustomObjectManager::Get().ReloadAll();
    SynchronizeCustomObjectGeneration();
    custom_object_action_error_.clear();
  }
  gui::AutoRegisterLastItem("button", "reload_assets");
  if (ImGui::IsItemHovered())
    ImGui::SetTooltip("%s", tr("Reload assets from disk"));
}

void DungeonObjectSelector::DrawWorkbenchCustomAssetPreview() {
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  auto& obj_manager = zelda3::CustomObjectManager::Get();

  const auto runtime_ids =
      zelda3::CustomObjectManager::RuntimeObjectIds(/*include_prison=*/true);
  if (runtime_ids.empty()) {
    return;
  }
  bool valid_family = false;
  for (int id : runtime_ids) {
    if (custom_asset_family_id_ == id) {
      valid_family = true;
      break;
    }
  }
  if (!valid_family) {
    custom_asset_family_id_ = runtime_ids.front();
    custom_asset_subtype_ = 0;
  }
  const int subtype_count =
      std::min(obj_manager.GetSubtypeCount(custom_asset_family_id_),
               kPersistedCustomSubtypeSlots);
  if (subtype_count <= 0) {
    return;
  }
  if (custom_asset_subtype_ < 0 || custom_asset_subtype_ >= subtype_count) {
    custom_asset_subtype_ = 0;
  }

  const std::string selected_name = GetDungeonCustomObjectSlotName(
      custom_asset_family_id_, custom_asset_subtype_);
  const auto selected_binding_or = obj_manager.ResolveSlotBinding(
      custom_asset_family_id_, custom_asset_subtype_);
  const std::string selected_filename =
      selected_binding_or.ok() ? selected_binding_or->filename : "";
  const absl::Status selected_asset_status = GetCustomObjectAssetStatus(
      custom_asset_family_id_, custom_asset_subtype_);
  const bool selected_asset_ready = selected_asset_status.ok();

  ImGui::Separator();
  const float preview_dim = gui::ScaledPx(48.0f);
  const ImVec2 preview_min = ImGui::GetCursorScreenPos();
  ImGui::InvisibleButton("##custom_asset_preview",
                         ImVec2(preview_dim, preview_dim));
  gui::AutoRegisterLastItem("custom", "custom_asset_preview",
                            selected_name.c_str());
  const ImVec2 preview_max(preview_min.x + preview_dim,
                           preview_min.y + preview_dim);
  ImDrawList* draw_list = ImGui::GetWindowDrawList();
  draw_list->AddRectFilled(
      preview_min, preview_max,
      ImGui::GetColorU32(WithAlpha(theme.agent.panel_bg_darker, 0.85f)), 2.0f);
  const float pad = 3.0f;
  const ImVec2 inner_pos(preview_min.x + pad, preview_min.y + pad);
  const ImVec2 inner_size(std::max(1.0f, preview_dim - pad * 2.0f),
                          std::max(1.0f, preview_dim - pad * 2.0f));
  bool rendered = false;
  if (enable_object_previews_) {
    auto preview_obj = MakePreviewObject(custom_asset_family_id_);
    preview_obj.size_ = zelda3::CanonicalRoomObjectSize(
        custom_asset_family_id_, static_cast<uint8_t>(custom_asset_subtype_));
    rendered = DrawObjectPreview(preview_obj, inner_pos, inner_size);
  }
  if (!rendered) {
    const std::string sub_text = absl::StrFormat("%02X", custom_asset_subtype_);
    DrawFallbackPreviewTile(draw_list, inner_pos, inner_size,
                            selected_asset_ready ? theme.agent.status_success
                                                 : theme.agent.status_error,
                            sub_text.c_str());
  }
  draw_list->AddRect(preview_min, preview_max,
                     ImGui::GetColorU32(theme.agent.panel_border), 2.0f);

  ImGui::SameLine();
  ImGui::BeginGroup();
  ImGui::TextColored(theme.selection_primary, "0x%02X:%02X  %s",
                     custom_asset_family_id_, custom_asset_subtype_,
                     selected_name.c_str());
  ImGui::TextDisabled("%s", selected_filename.empty()
                                ? "(unmapped)"
                                : selected_filename.c_str());
  if (selected_asset_ready) {
    ImGui::TextColored(theme.agent.status_success, ICON_MD_CHECK_CIRCLE " %s",
                       tr("Asset ready"));
  } else {
    gui::TextWrapScope wrap_scope(0.0f);
    ImGui::TextColored(theme.agent.status_error, ICON_MD_ERROR " %s",
                       std::string(selected_asset_status.message()).c_str());
  }
  ImGui::EndGroup();

  const bool has_room_context =
      rooms_ != nullptr && rooms_->GetIfLoaded(current_room_id_) != nullptr;
#if defined(__EMSCRIPTEN__)
  constexpr bool kCanPublishCustomAssets = false;
#else
  constexpr bool kCanPublishCustomAssets = true;
#endif
  const bool can_edit = selected_asset_ready && has_room_context &&
                        tile_editor_panel_ != nullptr &&
                        kCanPublishCustomAssets;
  const bool can_use_in_room = selected_asset_ready && has_room_context;

  if (ImGui::BeginTable(
          "##WorkbenchCustomAssetActions", 2,
          ImGuiTableFlags_SizingStretchSame | ImGuiTableFlags_NoPadOuterX)) {
    ImGui::TableNextColumn();
    {
      gui::DisabledScope disabled(!can_edit);
      if (ImGui::SmallButton(ICON_MD_EDIT " Edit Tile Layout")) {
        const absl::Status status = OpenExistingCustomObjectEditor(
            static_cast<int16_t>(custom_asset_family_id_),
            custom_asset_subtype_, current_room_id_);
        if (status.ok()) {
          custom_object_action_error_.clear();
        } else {
          custom_object_action_error_ = std::string(status.message());
        }
      }
      gui::AutoRegisterLastItem("button", "edit_custom_object_tiles",
                                "Edit selected custom object tiles");
    }
    if (!kCanPublishCustomAssets &&
        ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
      ImGui::SetTooltip(
          "%s", tr("Custom asset publishing is desktop-only until browser "
                   "persistence can be verified."));
    }

    ImGui::TableNextColumn();
    {
      gui::DisabledScope disabled(!can_use_in_room);
      if (ImGui::SmallButton(ICON_MD_ADD " Place in Room")) {
        SelectObject(custom_asset_family_id_, custom_asset_subtype_);
        custom_object_action_error_.clear();
      }
      gui::AutoRegisterLastItem("button", "place_custom_object",
                                "Place selected custom object in room");
    }
    ImGui::EndTable();
  }

  if (IsMinecartGraphicsRuntimeSlot(custom_asset_family_id_,
                                    custom_asset_subtype_) &&
      open_minecart_editor_window_callback_) {
    if (ImGui::SmallButton(ICON_MD_TRAIN " Minecart Routes & Collision")) {
      if (open_minecart_editor_window_callback_()) {
        custom_object_action_error_.clear();
      } else {
        custom_object_action_error_ =
            "Minecart Tracks window is unavailable in this session";
      }
    }
    gui::AutoRegisterLastItem("button", "minecart_routes_collision",
                              "Open Minecart Tracks editor");
  }
  ImGui::Separator();
}

void DungeonObjectSelector::DrawCustomObjectAssetBrowser() {
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  auto& obj_manager = zelda3::CustomObjectManager::Get();
  const std::string custom_base_path = obj_manager.GetBasePath();

  DrawReloadAssetsButton();
  ImGui::SameLine();
  if (custom_base_path.empty()) {
    ImGui::TextWrapped("%s", tr("Choose an asset folder in project settings."));
  } else {
    ImGui::TextDisabled("%s", tr("Asset folder"));
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip("%s", custom_base_path.c_str());
  }

  if (!core::FeatureFlags::get().kEnableCustomObjects) {
    ImGui::TextColored(
        theme.warning, ICON_MD_WARNING
        " Custom Objects is disabled for this project. Enable the feature "
        "before editing or placing runtime assets.");
    return;
  }

  ImGui::TextDisabled("%s", tr("Card size"));
  ImGui::SameLine();
  ImGui::SetNextItemWidth(-1.0f);
  ImGui::Combo("##CustomAssetCardSize", &object_grid_density_,
               kObjectGridDensityLabels,
               IM_ARRAYSIZE(kObjectGridDensityLabels));

  struct CustomAssetFamily {
    int object_id;
    const char* label;
    const char* description;
  };
  const std::string object31_label =
      absl::StrFormat("Tracks + Props (%d)", obj_manager.GetSubtypeCount(0x31));
  const std::string object32_label = absl::StrFormat(
      "Ice & Custom Props (%d)", obj_manager.GetSubtypeCount(0x32));
  const std::string object54_label = absl::StrFormat(
      "Boss Bodies + Sprite Objects (%d)", obj_manager.GetSubtypeCount(0x54));
  const std::array<CustomAssetFamily, 4> kFamilies = {{
      {0x31, object31_label.c_str(),
       "Minecart tile layouts, the Sword House wall object, and a small "
       "statue"},
      {0x32, object32_label.c_str(),
       "Custom object 0x32 layouts configured for the active project"},
      {0x54, object54_label.c_str(),
       "Kydreeok and Manhandla body tilemaps, then any new 0x54 objects"},
      {0x6E, "Prison objects (2)", "Wood table and Minish wall hole"},
  }};
  const auto families = std::span(kFamilies).first(
      zelda3::CustomObjectManager::RuntimeObjectIds(/*include_prison=*/true)
          .size());
  const CustomAssetFamily* selected_family = &kFamilies.front();
  for (const auto& family : families) {
    if (custom_asset_family_id_ == family.object_id) {
      selected_family = &family;
      break;
    }
  }
  if (custom_asset_family_id_ != selected_family->object_id) {
    custom_asset_family_id_ = selected_family->object_id;
    custom_asset_subtype_ = 0;
  }
  ImGui::TextDisabled("%s", tr("Asset family"));
  ImGui::SetNextItemWidth(-1.0f);
  if (ImGui::BeginCombo("##CustomAssetFamily", selected_family->label)) {
    for (const auto& family : families) {
      const bool selected = custom_asset_family_id_ == family.object_id;
      if (ImGui::Selectable(family.label, selected)) {
        custom_asset_family_id_ = family.object_id;
        custom_asset_subtype_ = 0;
        selected_family = &family;
        custom_object_action_error_.clear();
      }
      if (selected) {
        ImGui::SetItemDefaultFocus();
      }
    }
    ImGui::EndCombo();
  }
  if (ImGui::IsItemHovered())
    ImGui::SetTooltip("%s", tr(selected_family->description));

  {
    gui::DisabledScope disabled(!create_dialog_.has_host() ||
                                custom_asset_family_id_ == 0x6E);
    if (ImGui::Button(ICON_MD_ADD " New custom object...", ImVec2(-1, 0))) {
      create_dialog_.Open(custom_asset_family_id_);
    }
  }
  if (custom_asset_family_id_ == 0x6E &&
      ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
    ImGui::SetTooltip("%s", tr("The prison handler has two fixed slots"));
  } else if (!create_dialog_.has_host() &&
             ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
    ImGui::SetTooltip("%s", tr("Open a project to create custom objects"));
  } else if (create_dialog_.has_host() && ImGui::IsItemHovered()) {
    ImGui::SetTooltip("%s", tr("Create a custom object in this family"));
  }

  const auto name_strip = ReserveBrowserNameStrip();
  std::string browser_name = absl::StrFormat(
      "0x%02X:%02X  %s", custom_asset_family_id_, custom_asset_subtype_,
      GetDungeonCustomObjectSlotName(custom_asset_family_id_,
                                     custom_asset_subtype_));
  {
    const ImGuiStyle& style = ImGui::GetStyle();
    const float item_spacing = std::max(2.0f, style.ItemSpacing.x * 0.5f);
    const auto grid_layout = ResolveObjectPreviewGrid(
        ImGui::GetContentRegionAvail().x,
        GetObjectGridItemSize(object_grid_density_), item_spacing);
    const int columns = grid_layout.columns;
    const float item_size = grid_layout.item_size;
    gui::StyleVarGuard grid_spacing_guard(
        ImGuiStyleVar_ItemSpacing,
        ImVec2(item_spacing, std::max(item_spacing, style.ItemSpacing.y)));
    int custom_col = 0;
    for (const int obj_id : zelda3::CustomObjectManager::RuntimeObjectIds(
             /*include_prison=*/true)) {
      if (obj_id != custom_asset_family_id_) {
        continue;
      }
      const int subtype_count = std::min(obj_manager.GetSubtypeCount(obj_id),
                                         kPersistedCustomSubtypeSlots);
      for (int subtype = 0; subtype < subtype_count; ++subtype) {
        const std::string subtype_name =
            GetDungeonCustomObjectSlotName(obj_id, subtype);

        if (custom_col > 0) {
          ImGui::SameLine(0.0f, item_spacing);
        } else {
          ImGui::SetCursorPosX(ImGui::GetCursorPosX() +
                               grid_layout.leading_inset);
        }

        gui::IdScope custom_obj_scope(obj_id * 1000 + subtype);

        const absl::Status asset_status =
            GetCustomObjectAssetStatus(obj_id, subtype);
        const bool asset_ready = asset_status.ok();

        const bool is_selected = custom_asset_family_id_ == obj_id &&
                                 custom_asset_subtype_ == subtype;
        ImVec2 button_size(item_size, item_size);

        if (ImGui::Selectable("", is_selected,
                              ImGuiSelectableFlags_NoPadWithHalfSpacing,
                              button_size)) {
          custom_asset_family_id_ = obj_id;
          custom_asset_subtype_ = subtype;
          custom_object_action_error_.clear();
        }
        const bool item_visible = ImGui::IsItemVisible();
        ImVec2 button_pos = ImGui::GetItemRectMin();
        DrawObjectContextMenu(obj_id, subtype);
        if (asset_ready && rooms_ != nullptr &&
            rooms_->GetIfLoaded(current_room_id_) != nullptr) {
          gui::BeginRoomObjectDragSource(
              static_cast<uint16_t>(obj_id), current_room_id_, 0, 0,
              zelda3::CanonicalRoomObjectSize(obj_id,
                                              static_cast<uint8_t>(subtype)));
        }
        ImDrawList* draw_list = ImGui::GetWindowDrawList();
        const bool show_id = item_size >= 44.0f;
        const float footer_height =
            show_id ? std::min(item_size * 0.32f, ImGui::GetFontSize() + 3.0f)
                    : 0.0f;
        const float card_padding = std::min(3.0f, item_size * 0.08f);
        const ImVec2 preview_pos(button_pos.x + card_padding,
                                 button_pos.y + card_padding);
        const ImVec2 preview_box(
            std::max(1.0f, item_size - card_padding * 2.0f),
            std::max(1.0f, item_size - footer_height - card_padding * 2.0f));

        bool rendered = false;
        if (item_visible && enable_object_previews_) {
          auto temp_obj = MakePreviewObject(obj_id);
          temp_obj.size_ = zelda3::CanonicalRoomObjectSize(
              obj_id, static_cast<uint8_t>(subtype));
          rendered = DrawObjectPreview(temp_obj, preview_pos, preview_box);
        }

        if (item_visible && !rendered) {
          std::string sub_text = absl::StrFormat("%02X", subtype);
          DrawFallbackPreviewTile(draw_list, preview_pos, preview_box,
                                  asset_ready ? theme.agent.status_success
                                              : theme.agent.status_error,
                                  sub_text.c_str());
        }

        const bool item_hovered = ImGui::IsItemHovered();
        if (item_visible && (is_selected || item_hovered)) {
          const ImU32 border_color =
              ImGui::GetColorU32(is_selected ? theme.dungeon.selection_primary
                                             : theme.agent.panel_border);
          draw_list->AddRect(
              button_pos,
              ImVec2(button_pos.x + item_size, button_pos.y + item_size),
              border_color, 2.0f, is_selected ? 2.0f : 1.0f);
        }

        if (item_visible && show_id) {
          const ImVec2 card_bottom(button_pos.x + item_size,
                                   button_pos.y + item_size);
          const float footer_y = card_bottom.y - footer_height;
          draw_list->AddRectFilled(
              ImVec2(button_pos.x, footer_y), card_bottom,
              ImGui::GetColorU32(WithAlpha(theme.agent.panel_bg_darker, 0.88f)),
              2.0f);
          std::string id_text = absl::StrFormat("%02X:%02X", obj_id, subtype);
          ImVec2 id_size = ImGui::CalcTextSize(id_text.c_str());
          ImVec2 id_pos = ImVec2(button_pos.x + (item_size - id_size.x) / 2,
                                 footer_y + (footer_height - id_size.y) * 0.5f);
          draw_list->AddText(id_pos, ImGui::GetColorU32(theme.text_primary),
                             id_text.c_str());
        }

        if (item_hovered) {
          browser_name =
              absl::StrFormat("0x%02X:%02X  %s", obj_id, subtype, subtype_name);
          if (gui::TileSelectorWidget::ShouldShowHoverTooltip(
                  show_hover_details_, ImGui::GetIO().KeyAlt)) {
            ImGui::BeginTooltip();
            DrawObjectDetails(obj_id, subtype);
            ImGui::EndTooltip();
          }
        }

        custom_col = (custom_col + 1) % columns;
      }
    }
  }
  DrawBrowserNameStrip(name_strip, browser_name);
  ImGui::Separator();
  const std::string selected_name = GetDungeonCustomObjectSlotName(
      custom_asset_family_id_, custom_asset_subtype_);
  const auto selected_binding_or = obj_manager.ResolveSlotBinding(
      custom_asset_family_id_, custom_asset_subtype_);
  const std::string selected_filename =
      selected_binding_or.ok() ? selected_binding_or->filename : "";
  const absl::Status selected_asset_status = GetCustomObjectAssetStatus(
      custom_asset_family_id_, custom_asset_subtype_);
  const auto selected_path_or =
      zelda3::ResolveCustomObjectAssetPath(custom_base_path, selected_filename);
  const bool selected_asset_ready = selected_asset_status.ok();
  ImGui::TextColored(theme.selection_primary, "0x%02X:%02X  %s",
                     custom_asset_family_id_, custom_asset_subtype_,
                     selected_name.c_str());
  ImGui::SameLine();
  ImGui::TextDisabled("%s", selected_filename.empty()
                                ? "(unmapped)"
                                : selected_filename.c_str());
  if (selected_binding_or.ok()) {
    const ImVec4 mapping_color =
        selected_binding_or->origin ==
                zelda3::CustomObjectMappingOrigin::kConfiguredFilename
            ? theme.agent.status_active
            : (selected_binding_or->origin ==
                       zelda3::CustomObjectMappingOrigin::
                           kConfiguredSlotUnmapped
                   ? theme.agent.status_error
                   : theme.text_secondary);
    ImGui::TextColored(
        mapping_color, tr("Mapping: %s"),
        tr(CustomObjectMappingOriginLabel(selected_binding_or->origin)));
  }
  if (selected_asset_ready) {
    ImGui::TextColored(theme.agent.status_success,
                       ICON_MD_CHECK_CIRCLE " Asset ready");
    if (selected_path_or.ok() && ImGui::IsItemHovered()) {
      ImGui::SetTooltip("%s", selected_path_or->string().c_str());
    }
  } else {
    ImGui::TextColored(theme.agent.status_error, ICON_MD_ERROR " %s",
                       selected_asset_status.message().data());
  }
  {
    gui::TextWrapScope wrap_scope(0.0f);
    if (custom_asset_family_id_ == 0x31 && custom_asset_subtype_ == 13) {
      ImGui::TextDisabled(
          "%s", tr("Custom 0x31 wall object; separate from vanilla wall and "
                   "corner tile tables"));
    } else if (IsMinecartGraphicsRuntimeSlot(custom_asset_family_id_,
                                             custom_asset_subtype_)) {
      ImGui::TextDisabled("%s", tr("Tile layout only; behavior is separate"));
    }
    if (custom_asset_family_id_ == 0x54) {
      ImGui::TextColored(theme.warning, ICON_MD_WARNING
                         " Tilemap editing is available; external boss pixels "
                         "are not loaded into the room preview yet.");
      if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip(
            "%s",
            tr("Oracle forces nonzero body tiles into graphics page 0x300 and "
               "DMA-loads separate Kydreeok or Manhandla graphics at runtime. "
               "Yaze currently preserves the correct tilemap geometry and raw "
               "source words, but the displayed pixels are not visual-parity "
               "evidence."));
      }
    }
  }
  if (!custom_object_action_error_.empty()) {
    ImGui::TextColored(theme.agent.status_error, ICON_MD_ERROR " %s",
                       custom_object_action_error_.c_str());
  }

  const bool has_room_context =
      rooms_ != nullptr && rooms_->GetIfLoaded(current_room_id_) != nullptr;
#if defined(__EMSCRIPTEN__)
  constexpr bool kCanPublishCustomAssets = false;
#else
  constexpr bool kCanPublishCustomAssets = true;
#endif
  const bool can_edit = selected_asset_ready && has_room_context &&
                        tile_editor_panel_ != nullptr &&
                        kCanPublishCustomAssets;
  const bool can_use_in_room = selected_asset_ready && has_room_context;
  if (ImGui::BeginTable(
          "##CustomAssetActions", 2,
          ImGuiTableFlags_SizingStretchSame | ImGuiTableFlags_NoPadOuterX)) {
    ImGui::TableNextColumn();
    {
      gui::DisabledScope disabled(!can_edit);
      if (ImGui::Button(ICON_MD_EDIT " Edit Tile Layout",
                        ImVec2(-1.0f, 0.0f))) {
        const absl::Status status = OpenExistingCustomObjectEditor(
            static_cast<int16_t>(custom_asset_family_id_),
            custom_asset_subtype_, current_room_id_);
        if (status.ok()) {
          custom_object_action_error_.clear();
        } else {
          custom_object_action_error_ = std::string(status.message());
        }
      }
    }
    if (!kCanPublishCustomAssets &&
        ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
      ImGui::SetTooltip(
          "%s", tr("Custom asset publishing is desktop-only until browser "
                   "persistence can be verified."));
    }

    ImGui::TableNextColumn();
    {
      gui::DisabledScope disabled(!can_use_in_room);
      if (ImGui::Button(ICON_MD_ADD " Place in Room", ImVec2(-1.0f, 0.0f))) {
        SelectObject(custom_asset_family_id_, custom_asset_subtype_);
        custom_object_action_error_.clear();
      }
    }
    ImGui::EndTable();
  }

  if (IsMinecartGraphicsRuntimeSlot(custom_asset_family_id_,
                                    custom_asset_subtype_)) {
    const bool can_open_minecart =
        static_cast<bool>(open_minecart_editor_window_callback_);
    {
      gui::DisabledScope disabled(!can_open_minecart);
      if (ImGui::Button(ICON_MD_TRAIN " Minecart Routes & Collision",
                        ImVec2(-1.0f, 0.0f))) {
        if (open_minecart_editor_window_callback_()) {
          custom_object_action_error_.clear();
        } else {
          custom_object_action_error_ =
              "Minecart Tracks window is unavailable in this session";
        }
      }
    }
  }
}

}  // namespace yaze::editor
