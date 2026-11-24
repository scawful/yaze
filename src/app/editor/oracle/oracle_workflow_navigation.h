#ifndef YAZE_APP_EDITOR_ORACLE_ORACLE_WORKFLOW_NAVIGATION_H
#define YAZE_APP_EDITOR_ORACLE_ORACLE_WORKFLOW_NAVIGATION_H

#include <algorithm>
#include <cctype>
#include <optional>
#include <string>
#include <vector>

#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "app/editor/events/core_events.h"
#include "app/editor/graphics/catalog_tile_browser.h"
#include "app/editor/layout/layout_manager.h"
#include "app/editor/oracle/story_event_graph_navigation.h"
#include "app/editor/registry/content_registry.h"
#include "app/editor/system/workspace/workspace_window_manager.h"
#include "core/custom_gfx_manifest.h"
#include "core/hack_manifest.h"
#include "core/project.h"

namespace yaze::editor {

enum class WorkflowTargetKind {
  kUnknown,
  kDungeonRoom,
  kOverworldMap,
  kMessage,
  kSprite,
  kStoryEvent,
  kAssemblySymbol,
  kCustomGfxSheet,
  kGraphicsCatalog,
  kGraphicsSheet,
  kDungeonArea,
};

struct ResolvedWorkflowTarget {
  WorkflowTargetKind kind = WorkflowTargetKind::kUnknown;
  std::string prefix;
  std::string raw_value;
  std::string normalized_id;
  int numeric_id = -1;
  std::optional<size_t> page;
};

struct WorkflowJumpResult {
  bool dispatched = false;
  WorkflowTargetKind kind = WorkflowTargetKind::kUnknown;
  std::string target_description;
  std::string warning;
};

namespace workflow_nav_detail {

inline std::string TrimWhitespace(const std::string& input) {
  const size_t start = input.find_first_not_of(" \t\r\n");
  if (start == std::string::npos) {
    return "";
  }
  const size_t end = input.find_last_not_of(" \t\r\n");
  return input.substr(start, end - start + 1);
}

inline std::string ToLowerAscii(std::string value) {
  std::transform(
      value.begin(), value.end(), value.begin(),
      [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return value;
}

inline void SplitCustomSheetPage(const std::string& value, std::string* base_id,
                                 std::optional<size_t>* page) {
  const std::string trimmed = TrimWhitespace(value);
  const size_t sep = trimmed.find_last_of("@#");
  if (sep != std::string::npos && sep > 0 && sep + 1 < trimmed.size()) {
    const std::string suffix = trimmed.substr(sep + 1);
    if (const auto parsed = ParseStoryEventIntLoose(suffix);
        parsed.has_value() && *parsed >= 0) {
      *base_id = TrimWhitespace(trimmed.substr(0, sep));
      *page = static_cast<size_t>(*parsed);
      return;
    }
  }
  *base_id = trimmed;
  page->reset();
}

}  // namespace workflow_nav_detail

inline std::optional<int> ParseWorkflowIntLoose(const std::string& input) {
  return ParseStoryEventIntLoose(input);
}

inline ResolvedWorkflowTarget ResolveWorkflowTarget(
    const std::string& raw_target) {
  ResolvedWorkflowTarget result;
  const std::string trimmed = workflow_nav_detail::TrimWhitespace(raw_target);
  const size_t colon = trimmed.find(':');
  if (colon == std::string::npos) {
    result.raw_value = trimmed;
    result.normalized_id = trimmed;
    return result;
  }

  result.prefix = workflow_nav_detail::ToLowerAscii(trimmed.substr(0, colon));
  result.raw_value =
      workflow_nav_detail::TrimWhitespace(trimmed.substr(colon + 1));

  if (result.prefix == "room") {
    result.kind = WorkflowTargetKind::kDungeonRoom;
    result.numeric_id = ParseStoryEventIntLoose(result.raw_value).value_or(-1);
    result.normalized_id = result.raw_value;
  } else if (result.prefix == "map" || result.prefix == "overworld" ||
             result.prefix == "ow") {
    result.kind = WorkflowTargetKind::kOverworldMap;
    result.numeric_id = ParseStoryEventIntLoose(result.raw_value).value_or(-1);
    result.normalized_id = result.raw_value;
  } else if (result.prefix == "msg" || result.prefix == "message" ||
             result.prefix == "text" || result.prefix == "dialogue") {
    result.kind = WorkflowTargetKind::kMessage;
    result.numeric_id = ParseStoryEventIntLoose(result.raw_value).value_or(-1);
    result.normalized_id = result.raw_value;
  } else if (result.prefix == "sprite" || result.prefix == "actor") {
    result.kind = WorkflowTargetKind::kSprite;
    result.numeric_id = ParseStoryEventIntLoose(result.raw_value).value_or(-1);
    result.normalized_id = result.raw_value;
  } else if (result.prefix == "story" || result.prefix == "event" ||
             result.prefix == "story_event") {
    result.kind = WorkflowTargetKind::kStoryEvent;
    result.normalized_id = result.raw_value;
  } else if (result.prefix == "asm" || result.prefix == "symbol" ||
             result.prefix == "script" || result.prefix == "code") {
    result.kind = WorkflowTargetKind::kAssemblySymbol;
    result.normalized_id = result.raw_value;
  } else if (result.prefix == "custom" || result.prefix == "custom_gfx" ||
             result.prefix == "gfx" || result.prefix == "asset") {
    result.kind = WorkflowTargetKind::kCustomGfxSheet;
    workflow_nav_detail::SplitCustomSheetPage(
        result.raw_value, &result.normalized_id, &result.page);
  } else if (result.prefix == "catalog" || result.prefix == "art") {
    result.kind = WorkflowTargetKind::kGraphicsCatalog;
    result.normalized_id = result.raw_value;
  } else if (result.prefix == "sheet") {
    result.kind = WorkflowTargetKind::kGraphicsSheet;
    workflow_nav_detail::SplitCustomSheetPage(
        result.raw_value, &result.normalized_id, &result.page);
    if (const auto parsed = ParseStoryEventIntLoose(result.normalized_id);
        parsed.has_value() && *parsed >= 0) {
      result.numeric_id = *parsed;
    }
  } else if (result.prefix == "area" || result.prefix == "dungeon") {
    result.kind = WorkflowTargetKind::kDungeonArea;
    result.normalized_id = result.raw_value;
    if (result.raw_value.size() >= 2 &&
        (result.raw_value[0] == 'D' || result.raw_value[0] == 'd')) {
      result.numeric_id =
          ParseStoryEventIntLoose(result.raw_value.substr(1)).value_or(-1);
    } else {
      result.numeric_id =
          ParseStoryEventIntLoose(result.raw_value).value_or(-1);
    }
  }

  return result;
}

inline std::optional<int> ResolveDungeonEntranceRoom(
    int dungeon_number, const core::HackManifest* manifest = nullptr,
    const std::string& label_hint = "") {
  if (manifest == nullptr ||
      (!manifest->loaded() && !manifest->HasProjectRegistry())) {
    return std::nullopt;
  }
  const std::string wanted_id =
      dungeon_number > 0 ? absl::StrCat("d", dungeon_number)
                         : workflow_nav_detail::ToLowerAscii(
                               workflow_nav_detail::TrimWhitespace(label_hint));
  const std::string wanted_hint = workflow_nav_detail::ToLowerAscii(
      workflow_nav_detail::TrimWhitespace(label_hint));

  for (const auto& entry : manifest->project_registry().dungeons) {
    const std::string id_lower = workflow_nav_detail::ToLowerAscii(entry.id);
    const std::string name_lower =
        workflow_nav_detail::ToLowerAscii(entry.name);
    const bool matches_id =
        !wanted_id.empty() &&
        (id_lower == wanted_id ||
         (!wanted_hint.empty() && wanted_hint.rfind(id_lower, 0) == 0));
    const bool matches_name =
        !wanted_hint.empty() &&
        (name_lower == wanted_hint ||
         wanted_hint.find(name_lower) != std::string::npos);
    if (!matches_id && !matches_name) {
      continue;
    }
    for (const auto& room : entry.rooms) {
      if (workflow_nav_detail::ToLowerAscii(room.type) == "entrance" &&
          room.id >= 0) {
        return room.id;
      }
    }
    if (!entry.rooms.empty() && entry.rooms.front().id >= 0) {
      return entry.rooms.front().id;
    }
  }
  return std::nullopt;
}

inline std::optional<std::string> ResolveStoryEventForDungeon(
    int dungeon_number, const std::string& label_hint,
    const core::StoryEventGraph* graph) {
  if (graph == nullptr || !graph->loaded()) {
    return std::nullopt;
  }
  const std::string d_tag =
      dungeon_number > 0 ? absl::StrCat("d", dungeon_number) : "";
  const std::string hint_lower = workflow_nav_detail::ToLowerAscii(
      workflow_nav_detail::TrimWhitespace(label_hint));
  for (const auto& node : graph->nodes()) {
    const std::string id_lower = workflow_nav_detail::ToLowerAscii(node.id);
    const std::string name_lower = workflow_nav_detail::ToLowerAscii(node.name);
    if (!d_tag.empty() &&
        (id_lower == d_tag || name_lower.find(d_tag) != std::string::npos)) {
      return node.id;
    }
    if (!hint_lower.empty() &&
        (name_lower.find(hint_lower) != std::string::npos ||
         hint_lower.find(name_lower) != std::string::npos)) {
      return node.id;
    }
  }
  return std::nullopt;
}

inline const core::CustomGfxAsset* FindCustomGfxAssetForSheet(
    const core::CustomGfxManifest& manifest, const std::string& query) {
  const std::string needle = workflow_nav_detail::ToLowerAscii(
      workflow_nav_detail::TrimWhitespace(query));
  if (needle.empty()) {
    return nullptr;
  }
  for (const auto& asset : manifest.assets) {
    if (workflow_nav_detail::ToLowerAscii(asset.id) == needle ||
        workflow_nav_detail::ToLowerAscii(asset.label) == needle) {
      return &asset;
    }
  }
  for (const auto& asset : manifest.assets) {
    for (const auto& page : asset.pages) {
      if (workflow_nav_detail::ToLowerAscii(page.hex) == needle ||
          workflow_nav_detail::ToLowerAscii(page.label) == needle) {
        return &asset;
      }
    }
  }
  for (const auto& asset : manifest.assets) {
    if (workflow_nav_detail::ToLowerAscii(asset.id).find(needle) !=
            std::string::npos ||
        workflow_nav_detail::ToLowerAscii(asset.label).find(needle) !=
            std::string::npos) {
      return &asset;
    }
  }
  return nullptr;
}

inline bool OpenWorkflowPanel(const std::string& window_id,
                              bool force_visible_cross_category = true) {
  auto* lm = ContentRegistry::Context::layout_manager();
  if (lm == nullptr) {
    return false;
  }
  auto* wm = lm->window_manager();
  if (wm == nullptr) {
    return false;
  }
  const size_t sid = wm->GetActiveSessionId();
  wm->RegisterRegistryWindowContentsForSession(sid);
  wm->OpenWindow(sid, window_id);
  if (force_visible_cross_category) {
    if (const auto* desc = wm->GetWindowDescriptor(sid, window_id);
        desc != nullptr && desc->category != wm->GetActiveCategory()) {
      wm->SetWindowPinned(sid, window_id, true);
    }
  }
  return wm->GetWindowDescriptor(sid, window_id) != nullptr;
}

inline WorkflowJumpResult DispatchWorkflowTargetJump(
    const std::string& raw_target, EventBus* event_bus = nullptr,
    size_t session_id = 0, const core::HackManifest* manifest = nullptr,
    const core::CustomGfxManifest* custom_gfx = nullptr) {
  WorkflowJumpResult out;
  const ResolvedWorkflowTarget resolved = ResolveWorkflowTarget(raw_target);
  out.kind = resolved.kind;
  EventBus* bus =
      event_bus != nullptr ? event_bus : ContentRegistry::Context::event_bus();

  switch (resolved.kind) {
    case WorkflowTargetKind::kDungeonRoom:
      if (bus != nullptr && resolved.numeric_id >= 0) {
        bus->Publish(
            JumpToRoomRequestEvent::Create(resolved.numeric_id, session_id));
        out.dispatched = true;
        out.target_description =
            absl::StrFormat("Room $%02X", resolved.numeric_id);
      } else {
        out.warning = "Invalid room target: " + raw_target;
      }
      return out;

    case WorkflowTargetKind::kOverworldMap:
      if (bus != nullptr &&
          IsValidOverworldMapJumpTarget(resolved.numeric_id)) {
        bus->Publish(
            JumpToMapRequestEvent::Create(resolved.numeric_id, session_id));
        out.dispatched = true;
        out.target_description =
            absl::StrFormat("Map $%02X", resolved.numeric_id);
      } else {
        out.warning = "Invalid overworld map target: " + raw_target;
      }
      return out;

    case WorkflowTargetKind::kMessage:
      if (bus != nullptr && resolved.numeric_id >= 0) {
        bus->Publish(
            JumpToMessageRequestEvent::Create(resolved.numeric_id, session_id));
        out.dispatched = true;
        out.target_description =
            absl::StrFormat("Message $%03X", resolved.numeric_id);
      } else {
        out.warning = "Invalid message target: " + raw_target;
      }
      return out;

    case WorkflowTargetKind::kSprite:
      if (bus != nullptr && resolved.numeric_id >= 0) {
        bus->Publish(JumpToSpriteDirectoryRequestEvent::Create(
            resolved.numeric_id, session_id));
        out.dispatched = true;
        out.target_description =
            absl::StrFormat("Sprite $%02X", resolved.numeric_id);
      } else {
        out.warning = "Invalid sprite target: " + raw_target;
      }
      return out;

    case WorkflowTargetKind::kStoryEvent:
      if (bus != nullptr && !resolved.normalized_id.empty()) {
        bus->Publish(JumpToStoryEventRequestEvent::Create(
            resolved.normalized_id, session_id));
        OpenWorkflowPanel("oracle.story_event_graph");
        out.dispatched = true;
        out.target_description = "Story " + resolved.normalized_id;
      } else {
        out.warning = "Invalid story event target: " + raw_target;
      }
      return out;

    case WorkflowTargetKind::kAssemblySymbol:
      if (bus != nullptr && !resolved.normalized_id.empty()) {
        bus->Publish(JumpToAssemblySymbolRequestEvent::Create(
            resolved.normalized_id, session_id));
        out.dispatched = true;
        out.target_description = "ASM " + resolved.normalized_id;
      } else {
        out.warning = "Invalid assembly symbol target: " + raw_target;
      }
      return out;

    case WorkflowTargetKind::kCustomGfxSheet: {
      if (resolved.normalized_id.empty()) {
        out.warning = "Empty custom graphics target";
        return out;
      }
      if (custom_gfx != nullptr &&
          (!custom_gfx->assets.empty() || !custom_gfx->manifest_path.empty())) {
        if (const auto* asset = FindCustomGfxAssetForSheet(
                *custom_gfx, resolved.normalized_id)) {
          if (bus != nullptr) {
            bus->Publish(JumpToCustomSheetRequestEvent::Create(
                asset->id, resolved.page, /*open_editor=*/true, session_id));
            out.dispatched = true;
            out.target_description = "Custom GFX " + asset->id;
            return out;
          }
        }
        CatalogTileBrowserFocusRequest focus;
        focus.search = resolved.normalized_id;
        focus.asset_id_or_name = resolved.normalized_id;
        RequestCatalogTileBrowserFocus(focus);
        OpenWorkflowPanel("graphics.project_assets");
        OpenWorkflowPanel("graphics.sheet_browser_v2");
        out.dispatched = true;
        out.target_description = "Catalog/Assets " + resolved.normalized_id;
        out.warning =
            "Asset absent from CustomGfxManifest; opened Graphics Catalog.";
        return out;
      }
      if (bus != nullptr) {
        bus->Publish(JumpToCustomSheetRequestEvent::Create(
            resolved.normalized_id, resolved.page, /*open_editor=*/true,
            session_id));
        out.dispatched = true;
        out.target_description = "Custom GFX " + resolved.normalized_id;
      }
      return out;
    }

    case WorkflowTargetKind::kGraphicsCatalog: {
      CatalogTileBrowserFocusRequest focus;
      focus.search = resolved.normalized_id;
      focus.asset_id_or_name = resolved.normalized_id;
      RequestCatalogTileBrowserFocus(focus);
      OpenWorkflowPanel("graphics.sheet_browser_v2");
      out.dispatched = true;
      out.target_description = resolved.normalized_id.empty()
                                   ? "Graphics Catalog"
                                   : "Catalog: " + resolved.normalized_id;
      return out;
    }

    case WorkflowTargetKind::kGraphicsSheet: {
      if (custom_gfx != nullptr &&
          (!custom_gfx->assets.empty() || !custom_gfx->manifest_path.empty())) {
        if (const auto* asset = FindCustomGfxAssetForSheet(
                *custom_gfx, resolved.normalized_id)) {
          if (bus != nullptr) {
            bus->Publish(JumpToCustomSheetRequestEvent::Create(
                asset->id, resolved.page, /*open_editor=*/true, session_id));
            out.dispatched = true;
            out.target_description = "Custom GFX " + asset->id;
            return out;
          }
        }
      }
      CatalogTileBrowserFocusRequest focus;
      focus.search = resolved.normalized_id;
      focus.asset_id_or_name = resolved.normalized_id;
      RequestCatalogTileBrowserFocus(focus);
      OpenWorkflowPanel("graphics.sheet_browser_v2");
      OpenWorkflowPanel("graphics.project_assets");
      out.dispatched = true;
      out.target_description = "Sheet " + resolved.raw_value;
      return out;
    }

    case WorkflowTargetKind::kDungeonArea: {
      if (const auto room_id = ResolveDungeonEntranceRoom(
              resolved.numeric_id, manifest, resolved.normalized_id)) {
        if (bus != nullptr) {
          bus->Publish(JumpToRoomRequestEvent::Create(*room_id, session_id));
          out.dispatched = true;
          out.target_description = absl::StrFormat("Room $%02X", *room_id);
          return out;
        }
      }
      if (manifest != nullptr &&
          (manifest->loaded() || manifest->HasProjectRegistry())) {
        if (const auto story_id = ResolveStoryEventForDungeon(
                resolved.numeric_id, resolved.normalized_id,
                &manifest->project_registry().story_events)) {
          if (bus != nullptr) {
            bus->Publish(
                JumpToStoryEventRequestEvent::Create(*story_id, session_id));
            OpenWorkflowPanel("oracle.story_event_graph");
            out.dispatched = true;
            out.target_description = "Story " + *story_id;
            return out;
          }
        }
      }
      out.warning = "No room or story target for area: " + raw_target;
      return out;
    }

    case WorkflowTargetKind::kUnknown:
      out.warning = "Unrecognized target prefix: " + raw_target;
      return out;
  }
  return out;
}

inline WorkflowJumpResult DispatchProjectWorkflowTargetJump(
    const std::string& raw_target,
    const core::CustomGfxManifest* cached_custom_gfx = nullptr) {
  auto* project = ContentRegistry::Context::current_project();
  const core::HackManifest* manifest =
      (project != nullptr && project->hack_manifest.loaded())
          ? &project->hack_manifest
          : nullptr;
  std::optional<core::CustomGfxManifest> loaded_custom;
  if (cached_custom_gfx == nullptr && project != nullptr &&
      project->project_opened()) {
    auto gfx_or = core::CustomGfxManifest::Load(*project);
    if (gfx_or.ok()) {
      loaded_custom = std::move(*gfx_or);
      cached_custom_gfx = &(*loaded_custom);
    }
  }
  return DispatchWorkflowTargetJump(
      raw_target, ContentRegistry::Context::event_bus(),
      /*session_id=*/0, manifest, cached_custom_gfx);
}

}  // namespace yaze::editor

#endif  // YAZE_APP_EDITOR_ORACLE_ORACLE_WORKFLOW_NAVIGATION_H
