#pragma once

#include <cmath>
#include <map>
#include <memory>
#include "app/editor/dungeon/dungeon_art_plan.h"
#include "app/gfx/resource/arena.h"
#include "app/gui/automation/widget_auto_register.h"
#include "app/platform/asset_loader.h"
#include "core/proposal_queue.h"
#include "imgui/imgui.h"
#include "util/platform_paths.h"

namespace yaze::editor::dungeon_art {
inline bool DungeonGroup(const std::string& group) {
  static const std::set<std::string> groups = {"Cave of Flames",
                                               "Deepwood Shrine",
                                               "Temple of Droplets",
                                               "Palace of Winds",
                                               "Minish Curated Props",
                                               "MC & Zelda Dungeon Props",
                                               "MCGFX Sewer",
                                               "MCGFX Castle",
                                               "MCGFX Dark Castle",
                                               "MCGFX Interiors",
                                               "Dark Castle",
                                               "Bright Castle",
                                               "Blue Dungeon",
                                               "Moss Dungeon",
                                               "Frost Dungeon",
                                               "Mine Gold",
                                               "Mine Ore",
                                               "Mine Timber",
                                               "Interior Blue",
                                               "Interior Stone",
                                               "Interior Warm"};
  return groups.count(group);
}

struct Art {
  std::string name, group, digest;
  // Catalog identity comes from the loader, never from a proposal path.
  fs::path catalog;
  std::string source_id;
  int width = 0, height = 0, bpp = 0;
  gfx::Bitmap bitmap;
  CatalogAssetPreview source;
  bool queued = false;
  void Prepare() {
    if (queued)
      return;
    queued = true;
    auto* image = &source;

    std::vector<SDL_Color> colors;
    for (auto c : image->palette) {
      auto expand = [](unsigned v) {
        return static_cast<uint8_t>((v & 31) * 255 / 31);
      };
      colors.push_back({expand(c), expand(c >> 5), expand(c >> 10), 255});
    }
    colors[0].a = 0;
    bitmap.Create(width, height, 8, image->indexed_pixels);
    bitmap.SetPalette(colors);
    bitmap.metadata().purpose = gfx::Bitmap::BitmapPurpose::kPreview;
    gfx::Arena::Get().QueueTextureCommand(
        gfx::Arena::TextureCommandType::CREATE, &bitmap);

    source = {};
  }
  ~Art() {
    if (queued)
      gfx::Arena::Get().RetireBitmap(bitmap);
  }
  bool Matches(const Stamp& s) const {
    return digest == s.digest && s.Valid() && s.sx + s.w <= width &&
           s.sy + s.h <= height;
  }
  void Draw(ImVec2 pos, float scale, int x, int y, int w, int h,
            int alpha = 255) {
    Prepare();
    if (!bitmap.texture())
      return;
    ImGui::GetWindowDrawList()->AddImage(
        (ImTextureID)(intptr_t)bitmap.texture(), pos,
        {pos.x + w * scale, pos.y + h * scale},
        {float(x) / width, float(y) / height},
        {float(x + w) / width, float(y + h) / height},
        // yaze-lint: allow-color: Preview contrast over game art.
        IM_COL32(255, 255, 255, alpha));
  }
};

struct Picker {
  // A menu click is consumed by the matching room viewport in this frame.
  int request_frame = -1;
  Plan plan;
  std::string status, project_file, group, selected, library, load_error;
  std::map<std::string, std::unique_ptr<Art>> art;
  std::set<std::string> groups;
  ImGuiTextFilter search;
  Stamp brush;
  bool armed = false, original = false, discard = false;
  int moving = -1, room = -1, crop_x = -1, crop_y = -1;
  const void* owner = nullptr;
  fs::path queue;
  int active = -1;

  // Retain only dungeon sheets and props. Catalog metadata never supplies a
  // project write path. Plan files can reference only verified loaded IDs.
  std::map<std::string, std::string> shelves;
  std::string shelf;
  fs::path shelf_directory;
  std::set<std::string> loaded_shelves;
  bool LoadShelf(const std::string& key) {
    if (key.empty() || loaded_shelves.count(key))
      return true;
    if (!shelves.count(key) ||
        !LoadLibrary(shelf_directory / (key + ".catalog.json"), key))
      return false;
    loaded_shelves.insert(key);
    return true;
  }
  void Discover(const fs::path& directory) {
    shelf_directory = directory;
    for (int n = 1; n <= 9; ++n) {
      std::string key = "0" + std::to_string(n);
      auto bytes = io::Read(directory / (key + ".catalog.json"));
      if (!bytes.ok() || !*bytes)
        continue;
      auto doc = Json::parse(**bytes, nullptr, false);
      if (doc.is_object() && doc["title"].is_string() &&
          io::Text(doc["title"].get<std::string>(), 128))
        shelves[key] = doc["title"].get<std::string>();
    }
  }
  bool LoadLibrary(const fs::path& path, const std::string& key = "") {
    auto sheets = LoadCatalogSheetSources(path.string());
    if (!sheets.ok()) {
      status = std::string(sheets.status().message());
      return false;
    }
    const auto count = art.size();
    for (const auto& sheet : *sheets) {
      auto id = key.empty() ? sheet.asset_id : key + "/" + sheet.asset_id;
      if (sheet.page != 0 || (key.empty() && !DungeonGroup(sheet.group)) ||
          sheet.palette.empty() || sheet.pixel_width > 512 ||
          sheet.pixel_height > 512 || art.count(id))
        continue;
      auto image = AssembleCatalogAsset(*sheets, sheet.asset_id);
      if (!image.ok() || image->is_rgba || image->palette.empty() ||
          image->indexed_pixels.size() !=
              size_t(image->width) * image->height ||
          image->indexed_pixels.empty() || image->palette.size() > 256 ||
          *std::max_element(image->indexed_pixels.begin(),
                            image->indexed_pixels.end()) >=
              image->palette.size())
        continue;
      auto a = std::make_unique<Art>();
      a->catalog = path;
      a->source_id = sheet.asset_id;
      a->name = sheet.name.empty() ? sheet.title : sheet.name;
      a->group = sheet.group;
      a->width = image->width;
      a->height = image->height;
      a->bpp = image->bpp;
      a->digest = Fingerprint(*image);
      a->source = std::move(*image);
      if (key.empty())
        groups.insert(sheet.group);
      art.emplace(id, std::move(a));
    }
    if (art.size() == count) {
      status = "No indexed dungeon art found.";
      return false;
    }
    if (key.empty())
      library = path.string();
    status.clear();
    return true;
  }

  void Open(const project::YazeProject* project, const void* rom, int id,
            const std::string& before) {
    owner = rom;
    room = id;
    project_file = project ? project->filepath : "";
    if (project && !project_file.empty()) {
      queue = core::ProposalQueueDirectory(*project);
      auto st =
          plan.Open(fs::path(project_file).parent_path(), queue, id, before);
      if (!st.ok())
        load_error = std::string(st.message());
    } else
      load_error = "Preview only. Open a project to save a plan.";
    std::error_code ec;
    auto directory = util::PlatformPaths::GetHomeDirectory() /
                     "Zelda/ReferenceLibrary/working/Painter-1220";
    Discover(directory);
    for (const auto& s : plan.items())
      if (s.asset.size() > 3 && s.asset[2] == '/')
        LoadShelf(s.asset.substr(0, 2));
    auto local = util::PlatformPaths::GetHomeDirectory() /
                 "Zelda/ReferenceLibrary/organized/minish-cap/catalog.json";
    if (fs::is_regular_file(local, ec) && LoadLibrary(local))
      return;
    if (project && !project->art_catalog_file.empty() &&
        LoadLibrary(project->GetAbsolutePath(project->art_catalog_file)))
      return;
    auto bundled =
        AssetLoader::FindAssetFile("graphics/catalog/minish/catalog.json");
    const auto warning = status;
    if (bundled.ok() && LoadLibrary(*bundled)) {
      if (!warning.empty())
        status = "Using bundled art. " + warning;
    } else if (status.empty())
      status = "Minish Cap catalog unavailable.";
  }

  void Cancel() {
    armed = false;
    moving = -1;
    crop_x = -1;
    active = -1;
    discard = false;
  }
  void Select(const std::string& id) {
    Cancel();
    original = false;
    selected = id;
    const auto& a = *art.at(id);
    brush = {
        id, a.digest, 0, 0, std::min(a.width, 128), std::min(a.height, 128)};
    armed = a.width <= 128 && a.height <= 128;
    status = armed ? "Click in the room to add a reference."
                   : "Drag over the sheet to choose a crop.";
  }

  void Source() {
    ImGui::SetNextItemWidth(-1);
    if (ImGui::BeginCombo("##Library", shelf.empty()
                                           ? "Minish Cap dungeons"
                                           : shelves.at(shelf).c_str())) {
      auto pick = [&](std::string key) {
        Cancel();
        if (!LoadShelf(key))
          return;
        shelf = key;
        selected.clear();
        group.clear();
        search.Clear();
        status.clear();
      };
      if (ImGui::Selectable("Minish Cap dungeons", shelf.empty()))
        pick("");
      for (const auto& [key, title] : shelves)
        if (ImGui::Selectable(title.c_str(), shelf == key))
          pick(key);
      ImGui::EndCombo();
    }
    if (ImGui::IsItemHovered() && shelf.empty())
      ImGui::SetTooltip("%s", library.c_str());
    if (shelf.empty()) {
      ImGui::SetNextItemWidth(-1);
      if (ImGui::BeginCombo(
              "##Group", group.empty() ? "All dungeon art" : group.c_str())) {
        if (ImGui::Selectable("All dungeon art", group.empty())) {
          Cancel();
          selected.clear();
          group.clear();
        }
        for (auto& g : groups)
          if (ImGui::Selectable(g.c_str(), group == g)) {
            Cancel();
            selected.clear();
            group = g;
          }
        ImGui::EndCombo();
      }
    }
    ImGui::SetNextItemWidth(-1);
    search.Draw("##Find");
    if (!search.IsActive() && !ImGui::IsItemActive()) {
      auto p = ImGui::GetItemRectMin();
      ImGui::GetWindowDrawList()->AddText(
          {p.x + 6, p.y + 3}, ImGui::GetColorU32(ImGuiCol_TextDisabled),
          "Search props and sheets");
    }
    // Let the list resize before showing the crop. Otherwise a one-frame
    // overflow adds a scrollbar that changes the crop scale during a drag.
    const bool had_selection = !selected.empty();
    const float space = ImGui::GetContentRegionAvail().y;
    if (ImGui::BeginChild(
            "Assets",
            {0, std::max(85.f, space * (selected.empty() ? 1.f : 0.48f))})) {
      int count = 0;
      for (auto& [id, ptr] : art) {
        if (shelf.empty() ? id.find('/') != std::string::npos
                          : !id.starts_with(shelf + "/"))
          continue;
        auto& a = *ptr;
        if ((!group.empty() && a.group != group) ||
            !search.PassFilter((a.name + " " + a.group + " " + id).c_str()))
          continue;
        ++count;
        ImGui::PushID(id.c_str());
        ImVec2 p = ImGui::GetCursorScreenPos();
        if (ImGui::Selectable("##art", id == selected,
                              ImGuiSelectableFlags_NoAutoClosePopups, {0, 44}))
          Select(id);
        if (ImGui::IsItemVisible()) {
          float z = std::min(40.f / a.width, 40.f / a.height);
          a.Draw({p.x + 21 - a.width * z / 2, p.y + 22 - a.height * z / 2}, z,
                 0, 0, a.width, a.height);
          auto* dl = ImGui::GetWindowDrawList();
          dl->AddText({p.x + 48, p.y + 2}, ImGui::GetColorU32(ImGuiCol_Text),
                      a.name.c_str());
          dl->AddText({p.x + 48, p.y + 22},
                      ImGui::GetColorU32(ImGuiCol_TextDisabled),
                      a.group.c_str());
          if (ImGui::IsItemHovered())
            ImGui::SetTooltip("%s\n%d x %d px, %d bpp", a.name.c_str(), a.width,
                              a.height, a.bpp);
        }
        ImGui::PopID();
      }
      if (!count)
        ImGui::TextWrapped("No matches. Try another group or clear search.");
    }
    ImGui::EndChild();
    if (!had_selection || selected.empty())
      return;
    auto& a = *art.at(selected);
    ImGui::TextWrapped("%s", a.name.c_str());
    ImGui::Text("%d x %d px  /  %d bpp", brush.w, brush.h, a.bpp);
    ImGui::TextDisabled("Drag a crop up to 128 x 128");
    auto p = ImGui::GetCursorScreenPos();
    float z = std::max(
        .25f, std::min({5.f, ImGui::GetContentRegionAvail().x / a.width,
                        ImGui::GetContentRegionAvail().y / a.height}));
    ImGui::InvisibleButton("##crop", {a.width * z, a.height * z});
    a.Draw(p, z, 0, 0, a.width, a.height);
    auto mouse = ImGui::GetMousePos();
    int x = std::clamp(int((mouse.x - p.x) / z), 0, a.width - 1) / 8 * 8;
    int y = std::clamp(int((mouse.y - p.y) / z), 0, a.height - 1) / 8 * 8;
    if (ImGui::IsItemActivated()) {
      brush.asset = selected;
      brush.digest = a.digest;
      crop_x = x;
      crop_y = y;
      moving = -1;
      active = -1;
      original = false;
    }
    if (crop_x >= 0 && (ImGui::IsItemActive() || ImGui::IsItemDeactivated())) {
      x = std::clamp(x, crop_x - 120, crop_x + 120);
      y = std::clamp(y, crop_y - 120, crop_y + 120);
      brush.sx = std::min(x, crop_x);
      brush.sy = std::min(y, crop_y);
      brush.w = std::min(a.width, std::max(x, crop_x) + 8) - brush.sx;
      brush.h = std::min(a.height, std::max(y, crop_y) + 8) - brush.sy;
      armed = true;
      status = "Click in the room to add this crop.";
    }
    if (ImGui::IsItemDeactivated())
      crop_x = -1;
    if (armed && brush.asset == selected)
      ImGui::GetWindowDrawList()->AddRect(
          {p.x + brush.sx * z, p.y + brush.sy * z},
          {p.x + (brush.sx + brush.w) * z, p.y + (brush.sy + brush.h) * z},
          // yaze-lint: allow-color: Preview contrast over game art.
          IM_COL32(255, 205, 70, 255));
  }

  void Canvas(gfx::Bitmap& base) {
    auto next = plan.items();
    const float side =
        std::max(120.f, std::min(ImGui::GetContentRegionAvail().x,
                                 ImGui::GetContentRegionAvail().y - 105.f));
    const float scale = side / 512.f;
    auto p = ImGui::GetCursorScreenPos();
    ImGui::InvisibleButton("##RoomPlan", {side, side});
    auto* dl = ImGui::GetWindowDrawList();
    dl->AddImage((ImTextureID)(intptr_t)base.texture(), p,
                 {p.x + side, p.y + side});
    auto mouse = ImGui::GetMousePos();
    int x = std::clamp(int((mouse.x - p.x) / scale), 0, 511);
    int y = std::clamp(int((mouse.y - p.y) / scale), 0, 511);
    auto render = [&](const Stamp& s, bool outline, int alpha) {
      ImVec2 a{p.x + scale * s.x, p.y + scale * s.y},
          b{a.x + s.w * scale, a.y + s.h * scale};
      auto it = art.find(s.asset);
      if (it != art.end() && it->second->Matches(s)) {
        it->second->Draw(a, scale, s.sx, s.sy, s.w, s.h, alpha);
        if (outline)
          // yaze-lint: allow-color: Preview contrast over game art.
          dl->AddRect(a, b, IM_COL32(255, 213, 70, 255), 0.f, 2.f);
      } else {
        // yaze-lint: allow-color: Preview contrast over game art.
        dl->AddRect(a, b, IM_COL32(255, 93, 87, 255), 0.f, 2.f);
        // yaze-lint: allow-color: Preview contrast over game art.
        dl->AddLine(a, b, IM_COL32(255, 93, 87, 255));
      }
    };
    if (!original) {
      int hit = -1;
      for (int i = 0; i < int(next.size()); ++i) {
        const auto& s = next[i];
        if (i != moving || !ImGui::IsItemHovered())
          render(s, i == active, 255);
        if (x >= s.x && x < s.x + s.w && y >= s.y && y < s.y + s.h)
          hit = i;
      }
      if (ImGui::IsItemHovered()) {
        if (armed) {
          brush.x = std::min(x / 8 * 8, (512 - brush.w) / 8 * 8);
          brush.y = std::min(y / 8 * 8, (512 - brush.h) / 8 * 8);
          render(brush, true, 192);
          if (ImGui::IsMouseClicked(0)) {
            if (moving >= 0)
              next[moving] = brush;
            else
              next.push_back(brush);
            if (plan.Edit(next))
              status = "Click a reference to move or remove it.";
            else
              status =
                  next.size() > 64 ? "Room plan limit reached." : "Unchanged.";
            Cancel();
          }
        } else if (ImGui::IsMouseClicked(0))
          active = hit;
      }
    }
    if (active >= 0 && active < int(next.size())) {
      auto& s = next[active];
      ImGui::TextWrapped("%s  (%d, %d)", s.asset.c_str(), s.x, s.y);
      if (!armed) {
        if (ImGui::Button("Move")) {
          selected.clear();
          brush = s;
          moving = active;
          armed = true;
          original = false;
        }
        ImGui::SameLine();
        if (ImGui::Button("Remove")) {
          next.erase(next.begin() + active);
          plan.Edit(next);
          Cancel();
        }
      }
    }
    if (armed) {
      if (ImGui::Button("Cancel placement") ||
          ImGui::IsKeyPressed(ImGuiKey_Escape))
        Cancel();
      ImGui::SameLine();
      ImGui::Text("X %d  Y %d", brush.x, brush.y);
      ImGui::TextWrapped(moving >= 0
                             ? "Click to move this reference."
                             : "Click once to place this reference. Save plan "
                               "keeps it separate from room objects.");
    }
    if (!load_error.empty())
      ImGui::TextWrapped("%s", load_error.c_str());
    else if (!status.empty())
      ImGui::TextWrapped("%s", status.c_str());
    else
      ImGui::TextWrapped(
          "Choose art or click a placed reference to move or remove it.");
  }

  absl::Status SavePlan(const std::string& before) {
    if (!load_error.empty())
      return absl::FailedPreconditionError(load_error);
    // The picker can stay open through an external library edit. Re-read
    // each used catalog once, and release its pixels before the next one.
    std::map<fs::path, std::set<const Art*>> sources;
    for (const auto& stamp : plan.items()) {
      const auto found = art.find(stamp.asset);
      if (found == art.end() || !found->second->Matches(stamp) ||
          found->second->catalog.empty() || found->second->source_id.empty())
        return absl::FailedPreconditionError(
            "A reference no longer matches its source. Draft retained.");
      sources[found->second->catalog].insert(found->second.get());
    }
    for (const auto& [path, assets] : sources) {
      auto sheets = LoadCatalogSheetSources(path.string());
      if (!sheets.ok())
        return absl::FailedPreconditionError(
            "Cannot read the art library. Restore it and save again.");
      for (const auto* item : assets) {
        auto fresh = AssembleCatalogAsset(*sheets, item->source_id);
        if (!fresh.ok() || fresh->is_rgba ||
            Fingerprint(*fresh) != item->digest)
          return absl::AbortedError(
              item->name +
              " changed while this plan was open. Draft retained.");
      }
    }
    return plan.Save(before);
  }

  void Draw(gfx::Bitmap& base, const std::string& before) {
    ImGui::Text("Room $%03X   %zu references%s", room, plan.items().size(),
                plan.dirty() ? "   Unsaved" : "");
    ImGui::SameLine();
    if (ImGui::Checkbox("Original", &original))
      Cancel();
    ImGui::SameLine();
    ImGui::BeginDisabled(!plan.can_undo());
    if (ImGui::Button("Undo")) {
      plan.Undo();
      Cancel();
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::BeginDisabled(!plan.can_redo());
    if (ImGui::Button("Redo")) {
      plan.Redo();
      Cancel();
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    bool missing =
        std::any_of(plan.items().begin(), plan.items().end(), [&](auto& s) {
          auto it = art.find(s.asset);
          return it == art.end() || !it->second->Matches(s);
        });
    ImGui::BeginDisabled(!load_error.empty() || !plan.dirty() || missing);
    if (ImGui::Button("Save plan")) {
      auto result = SavePlan(before);
      status = result.ok() ? "Plan saved in project proposals."
                           : std::string(result.message());
      if (result.ok())
        discard = false;
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (ImGui::Button("Close")) {
      if (!plan.dirty())
        ImGui::CloseCurrentPopup();
      else
        discard = true;
    }
    gui::AutoRegisterLastItem("button", "Close dungeon art plan");
    if (discard) {
      ImGui::TextUnformatted("Discard unsaved room plan?");
      ImGui::SameLine();
      if (ImGui::Button("Discard draft"))
        ImGui::CloseCurrentPopup();
      ImGui::SameLine();
      if (ImGui::Button("Keep editing"))
        discard = false;
    } else if (missing)
      ImGui::TextWrapped(
          "Red outlines indicate missing or changed art. Check the library "
          "before saving.");
    else
      ImGui::TextDisabled(
          "Visual plan only. Room graphics, objects and collision stay "
          "unchanged.");
    const float width =
        std::clamp(ImGui::GetContentRegionAvail().x * .34f, 190.f, 360.f);
    if (ImGui::BeginChild("##Sources", {width, 0}, ImGuiChildFlags_Borders))
      Source();
    ImGui::EndChild();
    ImGui::SameLine();
    if (ImGui::BeginChild("##Review", {0, 0}))
      Canvas(base);
    ImGui::EndChild();
  }
};

inline std::string RoomDigest(const gfx::Bitmap& b, int blockset, int palette,
                              uint64_t resolved) {
  std::string bytes = Json::array({blockset, palette, resolved}).dump();
  bytes.append(reinterpret_cast<const char*>(b.data()), b.size());
  return core::ComputeSourceArtifactSha256(bytes);
}
}  // namespace yaze::editor::dungeon_art
