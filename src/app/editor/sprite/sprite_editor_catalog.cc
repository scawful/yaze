#include "app/editor/sprite/sprite_editor.h"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <filesystem>
#include <set>
#include <string_view>
#include <system_error>

#include "absl/strings/str_cat.h"
#include "app/editor/editor_manager.h"
#include "app/editor/events/core_events.h"
#include "app/editor/registry/content_registry.h"
#include "app/editor/registry/editor_context.h"
#include "app/editor/sprite/sprite_draw_import.h"
#include "app/editor/system/workspace/workspace_window_manager.h"
#include "app/gui/core/style_guard.h"
#include "core/project.h"
#include "core/source_artifact_publisher.h"
#include "util/file_util.h"
#include "util/i18n/tr.h"

namespace yaze::editor {

namespace {

std::string FileStamp(const std::filesystem::path& path) {
  if (path.empty()) {
    return {};
  }
  std::error_code error;
  const auto mtime = std::filesystem::last_write_time(path, error);
  if (error) {
    return "missing";
  }
  const auto size = std::filesystem::file_size(path, error);
  if (error) {
    return "missing";
  }
  return absl::StrCat(static_cast<int64_t>(mtime.time_since_epoch().count()),
                      ":", size);
}

bool IsMatchStopWord(std::string_view token) {
  static constexpr std::string_view kStopWords[] = {
      "the",     "and",  "for",   "with", "sprite",  "sprites", "sheet",
      "sheets",  "gfx",  "4bpp",  "3bpp", "2bpp",    "bin",     "custom",
      "vanilla", "npc",  "enemy", "boss", "pack",    "packs",   "overworld",
      "dungeon", "kit",  "kits",  "link", "player",  "hero",    "state",
      "idle",    "walk", "phase", "sub",  "subtype", "copy",    "draw",
  };
  for (std::string_view stop : kStopWords) {
    if (token == stop) {
      return true;
    }
  }
  return false;
}

std::string NormalizeSlug(std::string_view input) {
  std::string out;
  out.reserve(input.size());
  for (unsigned char ch : input) {
    if (std::isalnum(ch)) {
      out.push_back(static_cast<char>(std::tolower(ch)));
    }
  }
  return out;
}

std::set<std::string> ExtractMatchTokens(std::string_view input) {
  std::set<std::string> tokens;
  std::string current;
  auto flush = [&]() {
    if (current.size() >= 3 && !IsMatchStopWord(current)) {
      tokens.insert(current);
    }
    current.clear();
  };
  for (unsigned char ch : input) {
    if (std::isalnum(ch)) {
      current.push_back(static_cast<char>(std::tolower(ch)));
    } else {
      flush();
    }
  }
  flush();
  return tokens;
}

int CategoryPriorityBonus(std::string_view category) {
  if (category == "bosses" || category == "enemies" || category == "npcs" ||
      category == "mounts") {
    return 3;
  }
  if (category == "packs") {
    return 2;
  }
  if (category == "items" || category == "masks" || category == "player") {
    return 1;
  }
  return 0;
}

std::vector<const core::CustomGfxAsset*> MatchManifestAssets(
    const core::CustomGfxManifest& manifest, std::string_view explicit_asset_id,
    const std::vector<std::string_view>& keys,
    const std::vector<std::string_view>& names) {
  if (!explicit_asset_id.empty()) {
    for (const auto& asset : manifest.assets) {
      if (asset.id == explicit_asset_id) {
        return {&asset};
      }
    }
    return {};
  }

  std::set<std::string> query_slugs;
  std::set<std::string> query_tokens;
  for (const auto* list : {&keys, &names}) {
    for (std::string_view text : *list) {
      if (text.empty()) {
        continue;
      }
      if (std::string slug = NormalizeSlug(text); slug.size() >= 3) {
        query_slugs.insert(std::move(slug));
      }
      for (auto& token : ExtractMatchTokens(text)) {
        query_tokens.insert(std::move(token));
      }
    }
  }
  if (query_slugs.empty() && query_tokens.empty()) {
    return {};
  }

  struct ScoredMatch {
    const core::CustomGfxAsset* asset = nullptr;
    int score = 0;
    int id_token_hits = 0;
    int category_bonus = 0;
  };
  std::vector<ScoredMatch> scored;

  for (const auto& asset : manifest.assets) {
    if (asset.category == "dungeon_kits") {
      continue;
    }
    const std::string compiled_stem =
        std::filesystem::path(asset.compiled_4bpp).stem().string();
    const std::string bin_stem =
        std::filesystem::path(asset.yaze_4bpp_bin).stem().string();

    const std::string id_slug = NormalizeSlug(asset.id);
    const std::string compiled_slug = NormalizeSlug(compiled_stem);
    const std::string bin_slug = NormalizeSlug(bin_stem);
    const std::string label_slug = NormalizeSlug(asset.label);

    int score = 0;
    if ((!id_slug.empty() && query_slugs.count(id_slug)) ||
        (!compiled_slug.empty() && query_slugs.count(compiled_slug)) ||
        (!bin_slug.empty() && query_slugs.count(bin_slug))) {
      score += 1000;
    } else if (!label_slug.empty() && query_slugs.count(label_slug)) {
      score += 800;
    }

    std::set<std::string> id_tokens = ExtractMatchTokens(asset.id);
    for (auto& tok : ExtractMatchTokens(compiled_stem)) {
      id_tokens.insert(std::move(tok));
    }
    for (auto& tok : ExtractMatchTokens(bin_stem)) {
      id_tokens.insert(std::move(tok));
    }
    const std::set<std::string> label_tokens = ExtractMatchTokens(asset.label);

    int id_token_hits = 0;
    for (const auto& tok : id_tokens) {
      if (query_tokens.count(tok)) {
        ++id_token_hits;
      }
    }
    int label_token_hits = 0;
    for (const auto& tok : label_tokens) {
      if (query_tokens.count(tok)) {
        ++label_token_hits;
      }
    }

    score += id_token_hits * 120 + label_token_hits * 40;
    if (score >= 800 || id_token_hits >= 1 || label_token_hits >= 2) {
      scored.push_back({&asset, score, id_token_hits,
                        CategoryPriorityBonus(asset.category)});
    }
  }

  std::sort(scored.begin(), scored.end(),
            [](const ScoredMatch& a, const ScoredMatch& b) {
              if (a.score != b.score) {
                return a.score > b.score;
              }
              if (a.id_token_hits != b.id_token_hits) {
                return a.id_token_hits > b.id_token_hits;
              }
              if (a.category_bonus != b.category_bonus) {
                return a.category_bonus > b.category_bonus;
              }
              return a.asset->id < b.asset->id;
            });

  constexpr size_t kMaxMatches = 4;
  std::vector<const core::CustomGfxAsset*> out;
  out.reserve(std::min(scored.size(), kMaxMatches));
  for (size_t i = 0; i < scored.size() && i < kMaxMatches; ++i) {
    out.push_back(scored[i].asset);
  }
  return out;
}

}  // namespace

absl::Status SpriteEditor::ImportCatalogDraw(
    const zelda3::SpriteSourceBinding& binding,
    const std::string& catalog_key) {
  if (binding.role != "draw")
    return absl::InvalidArgumentError("Only draw bindings can be imported");
  RefreshCatalogIfChanged();
  RETURN_IF_ERROR(OpenCatalogSource(binding));
  auto frames = sprite_authoring::ImportDrawAsset(
      catalog_source_->lines, catalog_source_->label_line, binding.adapter);
  if (!frames.ok())
    return frames.status();
  if (frames->empty())
    return absl::InvalidArgumentError("Imported draw asset has no frames");
  CreateNewZSprite();
  auto& asset = custom_sprite_bindings_.back();
  asset.catalog_key = catalog_key;
  asset.draw_adapter = binding.adapter;
  asset.source_path = binding.path;
  asset.source_label = binding.label;
  asset.source_sha256 =
      core::ComputeSourceArtifactSha256(catalog_source_->content);
  ApplyCurrentSpriteBinding();
  source_check_status_ = absl::OkStatus();
  source_checked_ = true;
  auto& sprite = custom_sprites_.back();
  sprite.sprName = binding.label + " (draw copy)";
  sprite.userRoutines.emplace_back(
      "Import provenance", "; Draw-data copy from " + binding.path + " : " +
                               binding.label +
                               "\n; Source ASM remains authoritative. Graphics "
                               "and timing require authoring.\n");
  sprite.editor.Frames = std::move(*frames);
  sprite.animations.clear();
  sprite.animations.emplace_back(
      0,
      static_cast<uint8_t>(std::clamp<int>(
          static_cast<int>(sprite.editor.Frames.size()) - 1, 0, 255)),
      6, "Preview (author timing)");
  if (dependencies_.window_manager) {
    auto visible = dependencies_.window_manager->GetVisibleWindowIds(
        dependencies_.session_id);
    visible.push_back("sprite.custom_editor");
    dependencies_.window_manager->SetVisibleWindows(dependencies_.session_id,
                                                    visible);
  }
  return absl::OkStatus();
}

void SpriteEditor::SetDependencies(const EditorDependencies& deps) {
  Editor::SetDependencies(deps);
  if (deps.rom != nullptr && deps.rom != rom_) {
    set_rom(deps.rom);
  }
  RefreshCatalogIfChanged();
}

void SpriteEditor::RefreshCatalogIfChanged() {
  const auto* owner = project();
  const std::string path =
      owner && !owner->sprite_catalog_file.empty()
          ? owner->GetAbsolutePath(owner->sprite_catalog_file)
          : "";
  const std::string root =
      owner && !owner->sprite_source_root.empty()
          ? owner->GetAbsolutePath(owner->sprite_source_root)
          : "";
  const std::string file_stamp = path.empty() ? std::string() : FileStamp(path);
  if (owner != catalog_project_ || path != catalog_path_ ||
      root != catalog_source_root_ || file_stamp != catalog_file_stamp_ ||
      dependencies_.session_id != catalog_session_id_) {
    (void)ReloadSpriteCatalog();
  }
  RefreshCustomGfxManifestIfChanged();
}

void SpriteEditor::RefreshCustomGfxManifestIfChanged() {
  const auto* owner = project();
  const std::string key =
      owner ? absl::StrCat(owner->filepath, "|", owner->code_folder, "|",
                           owner->graphics_sheets.custom_gfx_manifest)
            : "";
  std::string manifest_stamp;
  if (owner != nullptr) {
    if (auto resolved = core::CustomGfxManifest::ResolveManifestPath(*owner);
        resolved.ok()) {
      manifest_stamp = FileStamp(*resolved);
    } else {
      manifest_stamp = "unresolved";
    }
  }
  if (owner == custom_gfx_manifest_project_ &&
      key == custom_gfx_manifest_key_ &&
      manifest_stamp == custom_gfx_manifest_stamp_ &&
      dependencies_.session_id == custom_gfx_manifest_session_id_) {
    return;
  }

  custom_gfx_manifest_.reset();
  custom_gfx_manifest_project_ = owner;
  custom_gfx_manifest_key_ = key;
  custom_gfx_manifest_stamp_ = manifest_stamp;
  custom_gfx_manifest_session_id_ = dependencies_.session_id;

  if (!owner) {
    custom_gfx_manifest_status_ = absl::OkStatus();
    return;
  }
  auto loaded = core::CustomGfxManifest::Load(*owner);
  if (!loaded.ok()) {
    custom_gfx_manifest_status_ = loaded.status();
    return;
  }
  custom_gfx_manifest_ = std::move(*loaded);
  custom_gfx_manifest_status_ = absl::OkStatus();
}

std::vector<const core::CustomGfxAsset*>
SpriteEditor::FindMatchingCustomGfxAssets(
    const zelda3::SpriteCatalogFamily& family,
    const zelda3::SpriteCatalogVariant* variant) {
  RefreshCustomGfxManifestIfChanged();
  if (!custom_gfx_manifest_.has_value()) {
    return {};
  }
  const std::string explicit_id = zelda3::ResolveCustomGfxId(family, variant);
  std::vector<std::string_view> keys;
  std::vector<std::string_view> names;
  if (!family.key.empty()) {
    keys.push_back(family.key);
  }
  if (!family.name.empty()) {
    names.push_back(family.name);
  }
  if (variant) {
    if (!variant->key.empty()) {
      keys.push_back(variant->key);
    }
    if (!variant->name.empty()) {
      names.push_back(variant->name);
    }
  }
  return MatchManifestAssets(*custom_gfx_manifest_, explicit_id, keys, names);
}

std::vector<const core::CustomGfxAsset*>
SpriteEditor::FindMatchingCustomGfxAssetsForKeyOrName(
    const std::string& query_key, const std::string& query_name,
    const std::string& explicit_asset_id) {
  RefreshCustomGfxManifestIfChanged();
  if (!custom_gfx_manifest_.has_value()) {
    return {};
  }
  std::string resolved_explicit = explicit_asset_id;
  if (resolved_explicit.empty() && !query_key.empty() &&
      sprite_catalog_.has_value()) {
    for (const auto& family : sprite_catalog_->families()) {
      if (family.key == query_key) {
        resolved_explicit = zelda3::ResolveCustomGfxId(family);
        break;
      }
      for (const auto& variant : family.variants) {
        if (variant.key == query_key) {
          resolved_explicit = zelda3::ResolveCustomGfxId(family, &variant);
          break;
        }
      }
      if (!resolved_explicit.empty()) {
        break;
      }
    }
  }
  std::vector<std::string_view> keys;
  std::vector<std::string_view> names;
  if (!query_key.empty()) {
    keys.push_back(query_key);
  }
  if (!query_name.empty()) {
    names.push_back(query_name);
  }
  return MatchManifestAssets(*custom_gfx_manifest_, resolved_explicit, keys,
                             names);
}

absl::Status SpriteEditor::JumpToCustomSheet(const std::string& asset_id,
                                             std::optional<size_t> page_index,
                                             bool open_pixel_editor) {
  if (asset_id.empty()) {
    return absl::InvalidArgumentError("Custom graphics asset id is empty");
  }
  RefreshCustomGfxManifestIfChanged();
  if (!custom_gfx_manifest_.has_value()) {
    return custom_gfx_manifest_status_.ok()
               ? absl::FailedPreconditionError(
                     "Custom graphics manifest is not loaded")
               : custom_gfx_manifest_status_;
  }
  const core::CustomGfxAsset* found = nullptr;
  for (const auto& asset : custom_gfx_manifest_->assets) {
    if (asset.id == asset_id) {
      found = &asset;
      break;
    }
  }
  if (!found) {
    return absl::NotFoundError(
        absl::StrCat("Custom graphics asset not found: ", asset_id));
  }
  if (page_index.has_value() && *page_index >= found->pages.size()) {
    return absl::OutOfRangeError(absl::StrCat(
        "Custom graphics page ", *page_index, " out of range for ", asset_id));
  }
  if (jump_to_custom_sheet_callback_) {
    jump_to_custom_sheet_callback_(asset_id, page_index, open_pixel_editor);
    return absl::OkStatus();
  }
  EventBus* bus = dependencies_.global_context
                      ? &dependencies_.global_context->GetEventBus()
                      : ContentRegistry::Context::event_bus();
  if (!bus) {
    return absl::FailedPreconditionError("Navigation event bus is unavailable");
  }
  bus->Publish(JumpToCustomSheetRequestEvent::Create(
      asset_id, page_index, open_pixel_editor, dependencies_.session_id));
  return absl::OkStatus();
}

void SpriteEditor::DrawCustomGfxAssetJumpList(
    const std::vector<const core::CustomGfxAsset*>& matches,
    absl::Status* out_status) {
  if (matches.empty()) {
    return;
  }
  absl::Status* status_target = out_status ? out_status : &status_;
  ImGui::TextDisabled("%s", tr("Custom Graphics Sheets:"));
  for (size_t i = 0; i < matches.size(); ++i) {
    const auto* asset = matches[i];
    if (!asset) {
      continue;
    }
    gui::IdScope index_scope(static_cast<int>(i));
    gui::IdScope asset_scope(asset->id.c_str());
    ImGui::BulletText("%s (%s, %zu pg)", asset->id.c_str(),
                      asset->category.c_str(), asset->pages.size());
    ImGui::SameLine();
    if (ImGui::SmallButton(tr("View in Custom Sheets"))) {
      const absl::Status jump_status = JumpToCustomSheet(asset->id);
      if (!jump_status.ok()) {
        *status_target = jump_status;
      }
    }
    if (!asset->pages.empty()) {
      ImGui::SameLine();
      if (ImGui::SmallButton(tr("Edit Page 1"))) {
        const absl::Status jump_status =
            JumpToCustomSheet(asset->id, size_t{0}, true);
        if (!jump_status.ok()) {
          *status_target = jump_status;
        }
      }
    }
  }
}

absl::Status SpriteEditor::ReloadSpriteCatalog() {
  // Clear first: a failed reload must never display a previous project's data.
  sprite_catalog_.reset();
  catalog_source_.reset();
  catalog_source_status_ = absl::OkStatus();
  catalog_filter_.Clear();
  catalog_family_index_ = 0;
  catalog_raw_subtype_ = 0;
  catalog_scroll_to_label_ = false;
  catalog_project_ = project();
  catalog_session_id_ = dependencies_.session_id;
  catalog_path_ =
      project() && !project()->sprite_catalog_file.empty()
          ? project()->GetAbsolutePath(project()->sprite_catalog_file)
          : "";
  catalog_source_root_ =
      project() && !project()->sprite_source_root.empty()
          ? project()->GetAbsolutePath(project()->sprite_source_root)
          : "";
  catalog_file_stamp_ =
      catalog_path_.empty() ? std::string() : FileStamp(catalog_path_);
  if (catalog_path_.empty()) {
    catalog_status_ = absl::FailedPreconditionError(
        "Choose a sprite catalog for this project.");
  } else {
    auto result = zelda3::SpriteCatalog::Load(catalog_path_);
    catalog_status_ = result.status();
    if (result.ok())
      sprite_catalog_ = std::move(*result);
  }
  return catalog_status_;
}

absl::Status SpriteEditor::OpenCatalogSource(
    const zelda3::SpriteSourceBinding& binding) {
  catalog_source_.reset();
  auto result = zelda3::ReadSpriteSource(catalog_source_root_, binding);
  catalog_source_status_ = result.status();
  if (result.ok()) {
    catalog_source_ = std::move(*result);
    catalog_scroll_to_label_ = true;
  }
  return catalog_source_status_;
}

void SpriteEditor::DrawSpriteCatalog() {
  RefreshCatalogIfChanged();
  ImGui::TextUnformatted(tr("Sprite Catalog — read-only"));
  if (!project()) {
    ImGui::TextWrapped(
        tr("Open a Yaze project to browse its custom sprite catalog."));
    return;
  }
  auto update_project_catalog_path =
      [this](const std::function<void(project::YazeProject&)>& edit) {
        if (project() != nullptr) {
          edit(*project());
        }
        auto* editor_manager =
            static_cast<EditorManager*>(dependencies_.custom_data);
        if (editor_manager != nullptr &&
            editor_manager->IsCurrentProjectContextOwnedBySession(
                dependencies_.session_id)) {
          if (auto* active = editor_manager->GetCurrentProject();
              active != nullptr && active != project()) {
            edit(*active);
          }
          editor_manager->MarkCurrentProjectDirty();
        }
        sprite_bindings_pending_ = true;
      };
  if (ImGui::Button(tr("Choose catalog..."))) {
    const auto path = util::FileDialogWrapper::ShowOpenFileDialog(
        {{{"Sprite catalog", "json"}}});
    if (!path.empty()) {
      update_project_catalog_path([&path](project::YazeProject& target) {
        target.sprite_catalog_file = path;
      });
      (void)ReloadSpriteCatalog();
    }
  }
  ImGui::SameLine();
  if (ImGui::Button(tr("Choose source root..."))) {
    const auto path = util::FileDialogWrapper::ShowOpenFolderDialog();
    if (!path.empty()) {
      update_project_catalog_path([&path](project::YazeProject& target) {
        target.sprite_source_root = path;
      });
      (void)ReloadSpriteCatalog();
    }
  }
  ImGui::SameLine();
  if (ImGui::Button(tr("Reload catalog")))
    (void)ReloadSpriteCatalog();
  ImGui::TextWrapped(
      tr("Save the project to retain these paths. Source files and ROM data "
         "are not changed."));
  ImGui::TextWrapped("%s: %s", tr("Catalog"), catalog_path_.c_str());
  ImGui::TextWrapped("%s: %s", tr("Source root"), catalog_source_root_.c_str());
  if (!catalog_status_.ok()) {
    ImGui::TextWrapped("%s", catalog_status_.ToString().c_str());
    return;
  }
  if (!sprite_catalog_)
    return;
  ImGui::Separator();
  catalog_filter_.DrawWithHint(tr("Filter families / variants"),
                               tr("name or key"));
  const auto& families = sprite_catalog_->families();
  if (families.empty()) {
    ImGui::TextDisabled("%s", tr("Catalog contains no sprite families."));
    return;
  }
  catalog_family_index_ = std::clamp(catalog_family_index_, 0,
                                     static_cast<int>(families.size()) - 1);
  for (size_t i = 0; i < families.size(); ++i) {
    const auto& family = families[i];
    bool visible = catalog_filter_.PassFilter(family.name.c_str()) ||
                   catalog_filter_.PassFilter(family.key.c_str());
    for (const auto& variant : family.variants) {
      visible |= catalog_filter_.PassFilter(variant.name.c_str()) ||
                 catalog_filter_.PassFilter(variant.key.c_str());
    }
    if (!visible)
      continue;
    gui::IdScope index_scope(static_cast<int>(i));
    gui::IdScope family_scope(family.key.c_str());
    if (ImGui::Selectable(family.name.c_str(),
                          catalog_family_index_ == static_cast<int>(i))) {
      catalog_family_index_ = static_cast<int>(i);
      catalog_raw_subtype_ = family.variants.empty()
                                 ? 0
                                 : family.variants.front().authored_subtype;
      catalog_source_.reset();
      catalog_source_status_ = absl::OkStatus();
    }
    ImGui::SameLine();
    ImGui::TextDisabled("$%02X", family.main_id);
  }
  const auto& family = families[catalog_family_index_];
  ImGui::Separator();
  ImGui::Text("%s ($%02X)", family.name.c_str(), family.main_id);
  for (size_t v = 0; v < family.variants.size(); ++v) {
    const auto& variant = family.variants[v];
    gui::IdScope variant_index_scope(static_cast<int>(v));
    gui::IdScope variant_scope(variant.key.c_str());
    if (ImGui::Selectable(variant.name.c_str(),
                          catalog_raw_subtype_ == variant.authored_subtype)) {
      catalog_raw_subtype_ = variant.authored_subtype;
      catalog_source_.reset();
      catalog_source_status_ = absl::OkStatus();
    }
    ImGui::SameLine();
    ImGui::TextDisabled("$%02X", variant.authored_subtype);
  }
  if (ImGui::InputInt(tr("Inspect raw subtype (decimal)"),
                      &catalog_raw_subtype_)) {
    catalog_source_.reset();
    catalog_source_status_ = absl::OkStatus();
  }
  const auto result =
      sprite_catalog_->Resolve(family.main_id, catalog_raw_subtype_);
  if (result.variant)
    ImGui::Text("%s: %s", tr("Resolved variant"), result.variant->name.c_str());
  ImGui::TextWrapped("%s", result.explanation.c_str());
  ImGui::TextWrapped(
      tr("Preview unavailable in catalog. Import literal draw tables to edit a "
         "copy in Custom Sprites. Select "
         "the correct graphics sheets there; catalog graphics are not bound."));
  ImGui::TextWrapped(
      tr("Source remains read-only. Placement and runtime generation are "
         "unavailable."));
  DrawCustomGfxAssetJumpList(
      FindMatchingCustomGfxAssets(family, result.variant),
      &catalog_source_status_);

  auto draw_bindings =
      [this, &result](const std::vector<zelda3::SpriteSourceBinding>& sources) {
        for (size_t i = 0; i < sources.size(); ++i) {
          const auto& binding = sources[i];
          gui::IdScope index_scope(static_cast<int>(i));
          gui::IdScope binding_scope(binding.role.c_str());
          if (ImGui::SmallButton(tr("View source")))
            (void)OpenCatalogSource(binding);
          if (binding.role == "draw") {
            ImGui::SameLine();
            if (ImGui::SmallButton(tr("Import draw copy"))) {
              catalog_source_status_ = ImportCatalogDraw(
                  binding, result.variant ? result.variant->key : "");
            }
          }
          ImGui::SameLine();
          ImGui::TextWrapped("%s: %s — %s", binding.role.c_str(),
                             binding.label.c_str(), binding.path.c_str());
        }
      };
  {
    gui::IdScope family_sources_scope("family_sources");
    draw_bindings(family.sources);
  }
  if (result.variant) {
    gui::IdScope variant_sources_scope("variant_sources");
    draw_bindings(result.variant->sources);
  }
  if (!catalog_source_status_.ok())
    ImGui::TextWrapped("%s", catalog_source_status_.ToString().c_str());
  if (catalog_source_) {
    ImGui::Separator();
    ImGui::TextWrapped("%s:%d (%s)", catalog_source_->path.c_str(),
                       catalog_source_->label_line, tr("read-only"));
    if (ImGui::BeginChild("CatalogSource", ImVec2(0, 0),
                          ImGuiChildFlags_Borders,
                          ImGuiWindowFlags_HorizontalScrollbar)) {
      if (catalog_scroll_to_label_) {
        ImGui::SetScrollY(std::max(0, catalog_source_->label_line - 1) *
                          ImGui::GetTextLineHeightWithSpacing());
        catalog_scroll_to_label_ = false;
      }
      ImGuiListClipper clipper;
      clipper.Begin(static_cast<int>(catalog_source_->lines.size()));
      while (clipper.Step()) {
        for (int line = clipper.DisplayStart; line < clipper.DisplayEnd;
             ++line) {
          ImGui::Text("%s %5d  %s",
                      line + 1 == catalog_source_->label_line ? ">" : " ",
                      line + 1, catalog_source_->lines[line].c_str());
        }
      }
    }
    ImGui::EndChild();
  }
}
}  // namespace yaze::editor
