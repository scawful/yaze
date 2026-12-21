#pragma once

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "app/editor/graphics/catalog_tile_transfer.h"
#include "app/editor/graphics/minish_painter_request.h"
#include "app/platform/asset_loader.h"
#include "imgui/imgui.h"

namespace yaze::editor {

// Independent source viewer. Never interpret a catalog index as a map tile.
struct MinishPainterArt {
  const project::YazeProject* owner = nullptr;
  std::string path, notice, loaded;
  std::vector<CatalogSheetSource> sources;
  std::vector<int> assets;
  CatalogAssetPreview image;
  std::string selected;
  char search[128]{};
  int page = -1, zoom = 2, u = -1, v = -1;
  bool open = false;

  static bool Minish(const CatalogSheetSource& source) {
    return source.game == "The Legend of Zelda: The Minish Cap" ||
           source.game == "The Legend of Zelda: The Minish Cap (_MC Style)";
  }
  static std::string Label(const CatalogSheetSource& s) {
    return s.group + " / " + (s.name.empty() ? s.title : s.name);
  }
  static std::string Id(const CatalogSheetSource& s) {
    return s.asset_id.empty() ? s.id : s.asset_id;
  }
  bool Select(int i) {
    if (i < 0 || i >= static_cast<int>(sources.size()) || !Minish(sources[i]))
      return false;
    auto art = AssembleCatalogAsset(sources, Id(sources[i]));
    if (!art.ok() || art->is_rgba || art->width <= 0 || art->height <= 0 ||
        art->width > 4096 || art->height > 4096 ||
        art->indexed_pixels.size() !=
            static_cast<size_t>(art->width) * art->height ||
        art->palette.empty() ||
        *std::max_element(art->indexed_pixels.begin(),
                          art->indexed_pixels.end()) >= art->palette.size()) {
      notice = "Cannot verify these source pixels and colors.";
      return false;
    }
    image = std::move(*art);
    selected = Id(sources[i]);
    notice.clear();
    u = v = -1;
    return true;
  }
  bool Load(const std::string& file) {
    auto data = LoadCatalogSheetSources(file);
    if (!data.ok()) {
      notice = "Minish catalog unavailable. Previous selection kept.";
      return false;
    }
    MinishPainterArt next;
    next.sources = std::move(*data);
    std::set<std::string> seen;
    for (size_t i = 0; i < next.sources.size(); ++i) {
      const auto& item = next.sources[i];
      if (Minish(item) && seen.insert(Id(item)).second)
        next.assets.push_back(static_cast<int>(i));
    }
    if (next.assets.empty() || !next.Select(next.assets.front())) {
      notice = "No supported Minish artwork in this catalog.";
      return false;
    }
    next.owner = owner;
    next.path = path;
    next.page = page;
    next.open = open;
    next.zoom = zoom;
    next.loaded = file;
    *this = std::move(next);
    return true;
  }
  static std::string Village() {
    const auto* home = std::getenv("HOME");
    if (!home || !*home)
      return {};
    const auto file =
        std::filesystem::path(home) /
        "Zelda/ReferenceLibrary/working/Painter-1220/04.catalog.json";
    std::error_code ec;
    if (!std::filesystem::is_regular_file(file, ec) || ec ||
        std::filesystem::is_symlink(file, ec) || ec)
      return {};
    return file.string();
  }
  void Draw() {
    ImGui::Text("Minish World  $%02X", page);
    ImGui::TextWrapped(
        "Source reference only. Select an 8 x 8 tile to read its coordinates.");
    const auto village = Village();
    const auto inside =
        AssetLoader::FindAssetFile("graphics/catalog/minish/catalog.json");
    if (loaded.empty() && notice.empty()) {
      if (village.empty() || !Load(village)) {
        if (inside.ok())
          Load(inside->string());
        else
          notice = "Minish artwork unavailable.";
      }
    }
    if (!village.empty() && ImGui::Button("Village and props"))
      Load(village);
    if (inside.ok()) {
      if (!village.empty() && ImGui::GetContentRegionAvail().x > 260)
        ImGui::SameLine();
      if (ImGui::Button("Indoor art"))
        Load(inside->string());
    }
    if (!notice.empty())
      ImGui::TextWrapped("%s", notice.c_str());
    if (assets.empty())
      return;
    ImGui::TextDisabled("%s  /  %d assets",
                        loaded == village ? "Village and props" : "Indoor art",
                        static_cast<int>(assets.size()));
    ImGui::SetNextItemWidth(-1);
    ImGui::InputTextWithHint("##MWSearch", "Find Minish art", search,
                             sizeof(search));
    const float line = ImGui::GetTextLineHeightWithSpacing();
    if (ImGui::BeginChild("##MWAssets", {0, 5 * line},
                          ImGuiChildFlags_Borders)) {
      int matches = 0;
      for (int i : assets) {
        const auto& s = sources[i];
        auto label = Label(s);
        auto text = label + " " + s.category + " " + Id(s);
        if (std::search(text.begin(), text.end(), search,
                        search + std::strlen(search),
                        [](unsigned char a, unsigned char b) {
                          return std::tolower(a) == std::tolower(b);
                        }) == text.end())
          continue;
        ++matches;
        ImGui::PushID(i);
        if (ImGui::Selectable(label.c_str(), selected == Id(s)))
          Select(i);
        if (ImGui::IsItemHovered())
          ImGui::SetTooltip("%s\n%s", label.c_str(), Id(s).c_str());
        ImGui::PopID();
      }
      if (!matches)
        ImGui::TextDisabled("No matching art");
    }
    ImGui::EndChild();
    ImGui::TextWrapped("%s", selected.c_str());
    ImGui::Text("%d x %d   %d bpp   %d colors", image.width, image.height,
                image.bpp, static_cast<int>(image.palette.size()));
    const float zoom_space = ImGui::GetContentRegionAvail().x -
                             ImGui::CalcTextSize("Zoom").x -
                             ImGui::GetStyle().ItemInnerSpacing.x;
    ImGui::SetNextItemWidth(std::clamp(zoom_space, 1.0f, 100.0f));
    ImGui::SliderInt("Zoom", &zoom, 1, 4, "%dx", ImGuiSliderFlags_AlwaysClamp);
    if (u >= 0)
      ImGui::Text("Tile (%d, %d)   Pixel (%d, %d)", u, v, u * 8, v * 8);
    else
      ImGui::TextDisabled("Select a source tile");
    if (ImGui::BeginChild("##MWPixels", {0, 0}, ImGuiChildFlags_Borders,
                          ImGuiWindowFlags_HorizontalScrollbar)) {
      const auto origin = ImGui::GetCursorScreenPos();
      ImGui::InvisibleButton(
          "##Artwork", {float(image.width * zoom), float(image.height * zoom)});
      if (ImGui::IsItemClicked()) {
        const auto mouse = ImGui::GetMousePos();
        u = int(mouse.x - origin.x) / (8 * zoom);
        v = int(mouse.y - origin.y) / (8 * zoom);
      }
      auto* draw = ImGui::GetWindowDrawList();
      const auto at = [&](int x, int y) {
        return ImVec2(origin.x + x * zoom, origin.y + y * zoom);
      };
      const auto lo = draw->GetClipRectMin(), hi = draw->GetClipRectMax();
      const int left = std::max(0, int((lo.x - origin.x) / zoom));
      const int right =
          std::min(image.width, int((hi.x - origin.x) / zoom) + 1);
      const int top = std::max(0, int((lo.y - origin.y) / zoom));
      const int bottom =
          std::min(image.height, int((hi.y - origin.y) / zoom) + 1);
      for (int y = top; y < bottom; ++y) {
        for (int x = left; x < right;) {
          auto index = image.indexed_pixels[y * image.width + x];
          int end = x + 1;
          while (end < right &&
                 image.indexed_pixels[y * image.width + end] == index)
            ++end;
          const auto c = image.palette[index];
          if (index) {
            // Preserve the source SNES palette verbatim across UI themes.
            const auto pixel = IM_COL32(
                (c & 31) * 255 / 31, ((c >> 5) & 31) * 255 / 31,
                ((c >> 10) & 31) * 255 / 31, 255);  // yaze-lint: allow-color
            draw->AddRectFilled(at(x, y), at(end, y + 1), pixel);
          }
          x = end;
        }
      }
      // Fixed gold reticle over the source artwork.
      constexpr ImU32 kTileMark =
          IM_COL32(255, 215, 50, 255);  // yaze-lint: allow-color
      if (u >= 0)
        draw->AddRect(at(u * 8, v * 8), at((u + 1) * 8, (v + 1) * 8),
                      kTileMark);
    }
    ImGui::EndChild();
  }
};
}  // namespace yaze::editor
