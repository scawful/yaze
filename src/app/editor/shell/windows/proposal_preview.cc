#include "app/editor/shell/windows/proposal_preview.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <list>

#include "app/editor/shell/windows/proposal_preview_data.h"
#include "app/gui/core/font_roles.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/ui_config.h"
#include "app/gui/core/ui_helpers.h"
#include "imgui/imgui.h"

namespace yaze::editor {
namespace {
using Page = ProposalPreviewPage;

ImU32 Color(uint32_t rgba) {
  // Keep the colors chosen by the author of the packet.
  return IM_COL32(rgba >> 24, (rgba >> 16) & 255,
                  (rgba >> 8) & 255,  // yaze-lint: allow-color
                  rgba & 255);
}

void DrawDiagram(const Page& page, float width) {
  const float height = page.byte_map ? 36.f : width;
  const auto origin = ImGui::GetCursorScreenPos();
  auto* dl = ImGui::GetWindowDrawList();
  dl->AddRectFilled(origin, {origin.x + width, origin.y + height},
                    ImGui::GetColorU32(ImGuiCol_FrameBg));
  if (page.byte_map) {
    for (size_t i = 0; i < page.changed_bytes.size(); ++i) {
      const auto n = page.changed_bytes[i];
      if (!n)
        continue;
      const auto lo = origin.x + width * i / page.changed_bytes.size();
      const auto hi = origin.x + width * (i + 1) / page.changed_bytes.size();
      const auto intensity =
          std::min(255, 120 + static_cast<int>(std::log2(n + 1) * 12));
      dl->AddRectFilled(
          {lo, origin.y}, {std::max(lo + 1.f, hi), origin.y + height},
          ImGui::GetColorU32(ImGuiCol_PlotHistogram, intensity / 255.f));
    }
  } else {
    const auto grid = ImGui::GetColorU32(ImGuiCol_Border);
    for (int i = 0; i <= 8; ++i) {
      const float n = width * i / 8;
      dl->AddLine({origin.x + n, origin.y}, {origin.x + n, origin.y + height},
                  grid);
      dl->AddLine({origin.x, origin.y + n}, {origin.x + width, origin.y + n},
                  grid);
    }
    const auto point = [&](const std::array<float, 2>& p) {
      return ImVec2(origin.x + width * p[0], origin.y + height * p[1]);
    };
    for (const auto& mark : page.marks) {
      if (mark.points.empty())
        continue;
      const auto first = point(mark.points.front());
      const auto col = Color(mark.color_rgba);
      if (mark.kind == Page::Mark::kRect && mark.points.size() == 2) {
        const auto last = point(mark.points.back());
        dl->AddRectFilled(first, last, ImGui::GetColorU32(col, .35f));
        dl->AddRect(first, last, col);
      } else if (mark.kind == Page::Mark::kPath) {
        for (size_t i = 1; i < mark.points.size(); ++i)
          dl->AddLine(point(mark.points[i - 1]), point(mark.points[i]), col,
                      2.f);
      } else {
        dl->AddCircleFilled(first, 4.f, col);
      }
    }
  }
  dl->AddRect(origin, {origin.x + width, origin.y + height},
              ImGui::GetColorU32(ImGuiCol_Border),
              ImGui::GetStyle().FrameRounding);
  ImGui::Dummy({width, height});
}
std::string_view PageRole(std::string_view label) {
  if (label.starts_with("Proposed design"))
    return "Design";
  if (label.starts_with("Room reference"))
    return "Room reference";
  if (label.starts_with("Design board"))
    return "Board";
  if (label.starts_with("Proposed actor position"))
    return "Placement";
  if (label.ends_with("Sprite reference"))
    return "Sprite";
  return {};
}
std::filesystem::file_time_type IndexTime(
    const std::filesystem::path& directory, const std::string& revision) {
  if (directory.empty() || revision.size() != 64 ||
      revision.find_first_not_of("0123456789abcdef") != std::string::npos)
    return std::filesystem::file_time_type::min();
  std::error_code ec;
  return std::filesystem::last_write_time(
      directory / "previews" / (revision + ".json"), ec);
}
struct AtlasImage {
  ImGuiContext* ctx = nullptr;
  ImFontAtlas* atlas = nullptr;
  ImFontAtlasRectId rect = ImFontAtlasRectId_Invalid;
  int width = 0;
  int height = 0;
  std::string error;

  void Release() {
    if (rect != ImFontAtlasRectId_Invalid &&
        ImGui::GetCurrentContext() == ctx && ImGui::GetIO().Fonts == atlas)
      atlas->RemoveCustomRect(rect);
    rect = ImFontAtlasRectId_Invalid;
    error.clear();
  }

  void Upload(const Page& page, int max_side = 640) {
    ctx = ImGui::GetCurrentContext();
    atlas = ImGui::GetIO().Fonts;
    if (!atlas->RendererHasTextures ||
        atlas->TexDesiredFormat != ImTextureFormat_RGBA32) {
      error = "Color preview unavailable in this renderer.";
      return;
    }
    const auto png = ReadProposalPreviewImage(page);
    if (!png.ok()) {
      error = std::string(png.status().message());
      return;
    }
    const double factor = std::min(
        1., static_cast<double>(max_side) / std::max(png->width, png->height));
    width = std::max(1, static_cast<int>(png->width * factor));
    height = std::max(1, static_cast<int>(png->height * factor));
    ImFontAtlasRect bounds;
    rect = atlas->AddCustomRect(width, height, &bounds);
    if (rect == ImFontAtlasRectId_Invalid) {
      error = "Preview texture is unavailable.";
      return;
    }
    atlas->TexPixelsUseColors = true;
    for (int y = 0; y < height; ++y) {
      auto* row = static_cast<uint8_t*>(
          atlas->TexData->GetPixelsAt(bounds.x, bounds.y + y));
      const int source_y = y * png->height / height;
      for (int x = 0; x < width; ++x) {
        const auto i = source_y * png->width + x * png->width / width;
        const uint8_t* pixel = png->indexed
                                   ? png->palette[png->indices[i]].data()
                                   : png->rgba.data() + i * 4;
        std::memcpy(row + x * 4, pixel, 4);
      }
    }
  }
  bool Bounds(ImFontAtlasRect& bounds) {
    return rect != ImFontAtlasRectId_Invalid &&
           ImGui::GetCurrentContext() == ctx && ImGui::GetIO().Fonts == atlas &&
           atlas->GetCustomRect(rect, &bounds);
  }
  ~AtlasImage() { Release(); }
};
}  // namespace

struct ProposalPreview::State : AtlasImage {
  std::filesystem::path directory;
  std::string revision;
  std::chrono::steady_clock::time_point next_check{};
  std::filesystem::file_time_type index_time{};
  std::vector<Page> pages;
  size_t current = 0;
};

struct ProposalPreview::Thumbnails {
  struct Item : AtlasImage {
    std::string revision;
    std::filesystem::file_time_type index_time{};
    std::chrono::steady_clock::time_point next_check{};
  };
  std::filesystem::path directory;
  std::list<Item> items;
  int lookup_frame = -1;
};

ProposalPreview::ProposalPreview() = default;
ProposalPreview::~ProposalPreview() = default;
void ProposalPreview::Clear() {
  state_.reset();
  thumbnails_.reset();
}

bool ProposalPreview::DrawThumbnail(const core::ProposalQueueEntry& row,
                                    const std::filesystem::path& directory,
                                    ImVec2 pos, float size) {
  if (size <= 0 || !ImGui::IsRectVisible(pos, {pos.x + size, pos.y + size}))
    return false;
  if (!thumbnails_ || thumbnails_->directory != directory) {
    thumbnails_ = std::make_unique<Thumbnails>();
    thumbnails_->directory = directory;
  }
  auto& cache = *thumbnails_;
  auto item = std::find_if(
      cache.items.begin(), cache.items.end(),
      [&](const auto& t) { return t.revision == row.revision_sha256; });
  const auto frame = ImGui::GetFrameCount();
  const bool fresh = item == cache.items.end();
  if (fresh) {
    if (cache.lookup_frame == frame)
      return false;
    if (cache.items.size() == 32)
      cache.items.pop_back();
    item = cache.items.emplace(cache.items.begin());
    item->revision = row.revision_sha256;
  } else {
    cache.items.splice(cache.items.begin(), cache.items, item);
  }
  const auto now = std::chrono::steady_clock::now();
  ImFontAtlasRect bounds;
  const bool invalid =
      item->rect != ImFontAtlasRectId_Invalid && !item->Bounds(bounds);
  if ((fresh || invalid || now >= item->next_check) &&
      cache.lookup_frame != frame) {
    cache.lookup_frame = frame;
    item->next_check = now + std::chrono::seconds(10);
    const auto modified = IndexTime(directory, row.revision_sha256);
    if (fresh || invalid || item->index_time != modified) {
      item->Release();
      item->index_time = modified;
      if (modified != std::filesystem::file_time_type::min()) {
        auto pages =
            LoadIndexedProposalPreviewPages(directory, row.revision_sha256);
        if (!pages.empty())
          item->Upload(pages.front(), 80);
      }
    }
  }
  if (!item->Bounds(bounds))
    return false;
  auto uv0 = bounds.uv0;
  auto uv1 = bounds.uv1;
  if (item->width > item->height) {
    const float trim = .5f * (uv1.x - uv0.x) *
                       (1.f - static_cast<float>(item->height) / item->width);
    uv0.x += trim;
    uv1.x -= trim;
  } else if (item->height > item->width) {
    const float trim = .5f * (uv1.y - uv0.y) *
                       (1.f - static_cast<float>(item->width) / item->height);
    uv0.y += trim;
    uv1.y -= trim;
  }
  ImGui::GetWindowDrawList()->AddImageRounded(
      item->atlas->TexRef, pos, {pos.x + size, pos.y + size}, uv0, uv1,
      IM_COL32_WHITE, ImGui::GetStyle().FrameRounding);
  return true;
}

void ProposalPreview::Draw(const core::ProposalQueueEntry& entry,
                           const std::filesystem::path& directory) {
  const bool changed = !state_ || state_->directory != directory ||
                       state_->revision != entry.revision_sha256;
  if (changed) {
    state_ = std::make_unique<State>();
    state_->directory = directory;
    state_->revision = entry.revision_sha256;
  }
  auto& s = *state_;
  const auto now = std::chrono::steady_clock::now();
  if (changed || now >= s.next_check) {
    s.next_check = now + std::chrono::seconds(5);
    const auto modified = IndexTime(directory, s.revision);
    if (changed || s.index_time != modified) {
      s.Release();
      s.index_time = modified;
      s.current = 0;
      s.pages = LoadProposalPreviewPages(entry, directory);
    }
  }
  DrawLoadedPages();
}

void ProposalPreview::DrawPage(const std::string& revision,
                               const ProposalPreviewPage& page) {
  if (!state_ || state_->revision != revision || !state_->directory.empty()) {
    state_ = std::make_unique<State>();
    state_->revision = revision;
    state_->pages = {page};
  }
  DrawLoadedPages();
}

void ProposalPreview::DrawLoadedPages() {
  auto& s = *state_;
  if (s.pages.empty()) {
    gui::TextRoleScope caption_role(gui::TextRole::kCaption);
    gui::TextMutedUnformatted("No preview available for this revision.");
    return;
  }
  gui::IdScope preview_id(this);
  if (s.pages.size() > 1) {
    const bool roles =
        s.pages.size() <= 3 &&
        std::all_of(s.pages.begin(), s.pages.end(),
                    [](const Page& p) { return !PageRole(p.label).empty(); });
    if (roles) {
      for (size_t i = 0; i < s.pages.size(); ++i) {
        if (i)
          ImGui::SameLine();
        const std::string label(PageRole(s.pages[i].label));
        const auto width = ImGui::CalcTextSize(label.c_str()).x +
                           2 * ImGui::GetStyle().FramePadding.x;
        gui::IdScope page_id(static_cast<int>(i));
        if (ImGui::Selectable(label.c_str(), s.current == i, 0,
                              {width, ImGui::GetFrameHeight()}) &&
            s.current != i) {
          s.Release();
          s.current = i;
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal))
          ImGui::SetTooltip("%s", s.pages[i].label.c_str());
      }
    } else {
      ImGui::SetNextItemWidth(-1);
      if (ImGui::BeginCombo("##PreviewPage",
                            s.pages[s.current].label.c_str())) {
        for (size_t i = 0; i < s.pages.size(); ++i) {
          gui::IdScope page_id(static_cast<int>(i));
          if (ImGui::Selectable(s.pages[i].label.c_str(), s.current == i) &&
              s.current != i) {
            s.Release();
            s.current = i;
          }
        }
        ImGui::EndCombo();
      }
    }
  }
  const auto& page = s.pages[s.current];
  if (s.pages.size() == 1 || !PageRole(page.label).empty()) {
    gui::TextRoleScope caption_role(gui::TextRole::kCaption);
    gui::TextMutedWrapped("%s", page.label.c_str());
  }
  const float width = std::max(1.f, ImGui::GetContentRegionAvail().x);
  if (page.image.empty() && page.image_png.empty()) {
    DrawDiagram(page,
                page.byte_map ? width : std::min(gui::ScaledPx(300.f), width));
  } else {
    ImFontAtlasRect bounds;
    if (s.rect != ImFontAtlasRectId_Invalid && !s.Bounds(bounds))
      s.Release();
    if (s.rect == ImFontAtlasRectId_Invalid && s.error.empty())
      s.Upload(page);
    if (!s.error.empty()) {
      gui::TextRoleScope caption_role(gui::TextRole::kCaption);
      gui::TextMutedWrapped("%s", s.error.c_str());
    } else if (s.atlas->GetCustomRect(s.rect, &bounds)) {
      const auto origin = ImGui::GetCursorScreenPos();
      const float available =
          std::clamp(ImGui::GetContentRegionAvail().y, gui::ScaledPx(144.f),
                     gui::ScaledPx(480.f));
      const float height = std::min(available, width * s.height / s.width);
      auto scale = std::min(width / s.width, height / s.height);
      if (scale > 1.f)
        scale = std::floor(scale);
      const auto left = std::floor(origin.x + (width - scale * s.width) * .5f);
      const auto top = std::floor(origin.y + (height - scale * s.height) * .5f);
      auto* dl = ImGui::GetWindowDrawList();
      const float rounding = ImGui::GetStyle().FrameRounding;
      dl->AddRectFilled(origin, {origin.x + width, origin.y + height},
                        ImGui::GetColorU32(ImGuiCol_FrameBg), rounding);
      auto& io = ImGui::GetPlatformIO();
      const bool nearest =
          io.DrawCallback_SetSamplerNearest && io.DrawCallback_SetSamplerLinear;
      if (nearest)
        dl->AddCallback(io.DrawCallback_SetSamplerNearest, nullptr);
      dl->AddImage(s.atlas->TexRef, {left, top},
                   {left + s.width * scale, top + s.height * scale}, bounds.uv0,
                   bounds.uv1);
      if (nearest)
        dl->AddCallback(io.DrawCallback_SetSamplerLinear, nullptr);
      for (const auto& mark : page.marks) {
        if (mark.kind != Page::Mark::kRect || mark.points.size() != 2)
          continue;
        const auto at = [&](const auto& p) {
          return ImVec2{left + p[0] * s.width * scale,
                        top + p[1] * s.height * scale};
        };
        dl->AddRect(at(mark.points[0]), at(mark.points[1]),
                    Color(mark.color_rgba));
      }
      dl->AddRect(origin, {origin.x + width, origin.y + height},
                  ImGui::GetColorU32(ImGuiCol_Border), rounding);
      ImGui::Dummy({width, height});
    }
  }
}
}  // namespace yaze::editor
