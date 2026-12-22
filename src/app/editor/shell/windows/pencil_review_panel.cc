#include "app/editor/shell/windows/pencil_review_panel.h"

#include <algorithm>
#include <chrono>
#include <memory>
#include <utility>

#include "absl/strings/str_format.h"
#include "app/editor/dungeon/dungeon_editor_v2.h"
#include "app/editor/editor_manager.h"
#include "app/editor/events/core_events.h"
#include "app/editor/graphics/graphics_editor.h"
#include "app/editor/graphics/graphics_plane_check.h"
#include "app/editor/overworld/overworld_editor.h"
#include "app/editor/registry/content_registry.h"
#include "app/editor/shell/windows/pencil_review.h"
#include "app/editor/shell/windows/proposal_preview.h"
#include "app/editor/shell/windows/proposal_preview_data.h"
#include "app/gui/core/icons.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/ui_helpers.h"
#include "core/project.h"
#include "imgui/imgui.h"
#include "util/macro.h"

namespace yaze::editor::pencil {
namespace {
using Clock = std::chrono::steady_clock;
using Path = std::filesystem::path;

absl::Status Hold(const std::string& why) {
  return absl::FailedPreconditionError(why);
}

std::string Title(const Review& r) {
  if (r.terrain)
    return absl::StrFormat("Overworld $%02X", r.id);
  if (r.kind == Kind::kObjectArt)
    return absl::StrFormat("Room $%03X · %s", r.id,
                           r.variant < 0
                               ? "default"
                               : absl::StrFormat("entrance $%02X", r.variant));
  if (r.kind == Kind::kSprite)
    return r.variant < 0 ? absl::StrFormat("Sprite $%02X", r.id)
                         : absl::StrFormat("Sprite $%02X · subtype $%02X", r.id,
                                           r.variant);
  if (r.kind == Kind::kDialogue)
    return "Dialogue";
  if (r.kind == Kind::kRoom)
    return absl::StrFormat("Room $%03X", r.id);
  return absl::StrFormat("Sheet $%02X", r.id);
}

void DrawDialogue(const Review& r, size_t session_id) {
  const bool many = r.dialogue_drafts.size() > 1;
  for (const auto& entry : r.dialogue_drafts) {
    gui::IdScope item(entry.id);
    const auto label = absl::StrFormat("$%03X · %s", entry.id, entry.bank);
    if (many) {
      ImGui::SetNextItemOpen(&entry == &r.dialogue_drafts.front(),
                             ImGuiCond_Once);
      if (!ImGui::CollapsingHeader(label.c_str()))
        continue;
    }
    auto* bus = ContentRegistry::Context::event_bus();
    {
      gui::DisabledScope disabled(bus == nullptr);
      if (gui::SmallIconButton(ICON_MD_OPEN_IN_NEW) && bus)
        bus->Publish(JumpToMessageRequestEvent::Create(entry.id, session_id));
    }
    ImGui::SetItemTooltip("Open $%03X in Message Editor", entry.id);
    ImGui::SameLine();
    if (gui::SmallIconButton(ICON_MD_CONTENT_COPY))
      ImGui::SetClipboardText(entry.after.c_str());
    ImGui::SetItemTooltip("Copy proposed text");
    if (!many) {
      ImGui::SameLine();
      ImGui::TextDisabled("%s", label.c_str());
    }
    const auto line = [](const char* mark, const char* hint,
                         const std::string& text) {
      ImGui::TextDisabled("%s", mark);
      ImGui::SetItemTooltip("%s", hint);
      ImGui::SameLine();
      ImGui::PushTextWrapPos(0.0f);
      ImGui::TextUnformatted(text.empty() ? "(empty)" : text.c_str());
      ImGui::PopTextWrapPos();
    };
    line("-", "Saved text at sync", entry.before);
    line("+", "Proposed text", entry.after);
  }
}

ProposalPreviewPage Page(const Review& r) {
  ProposalPreviewPage page{};
  page.image = r.image;
  page.sha256 = r.image_sha;
  if (r.terrain) {
    page.label = "Saved map · outlined cells will change";
    for (const auto& c : r.terrain->cells)
      page.marks.push_back(
          {ProposalPreviewPage::Mark::kRect,
           0xffaa00ff,
           {{c.x / 32.f, c.y / 32.f}, {(c.x + 1) / 32.f, (c.y + 1) / 32.f}}});
  } else if (r.kind == Kind::kRoom) {
    page.label = "Placement · red before, cyan after";
  } else if (r.kind == Kind::kObjectArt) {
    page.label = "Object artwork · saved on left, mobile on right";
  } else if (r.kind == Kind::kSprite) {
    page.label = absl::StrFormat("Indexed PNG · %d %s · palette below",
                                 r.draft_pages.size(),
                                 r.draft_pages.size() == 1 ? "page" : "pages");
  } else {
    page.label = "Index values · saved above, iPad below";
  }
  return page;
}

// Preview reads the current editor model. Apply runs the same checks again
// and uses the domain's normal command, history and persistence policy.
absl::Status Check(EditorManager& manager, const Review& r, bool apply) {
  auto* editors = manager.GetCurrentEditorSet();
  if (!editors)
    return Hold("Open the paired project first.");
  if (r.read_only())
    return apply ? Hold("Use Message Editor to change the text.")
                 : absl::OkStatus();
  if (r.terrain) {
    RETURN_IF_ERROR(manager.EnsureEditorAssetsLoaded(EditorType::kOverworld));
    auto* world = editors->GetEditorAs<OverworldEditor>(EditorType::kOverworld);
    if (!world)
      return Hold("Overworld is unavailable.");
    ASSIGN_OR_RETURN(auto cells, world->ClassifyLiveProposalCells(*r.terrain));
    if (cells.conflicts)
      return Hold(absl::StrFormat(
          "%d cells conflict with the desktop draft. Sync again.",
          cells.conflicts));
    if (!cells.ready)
      return Hold("These tiles are already in the draft.");
    if (!apply)
      return absl::OkStatus();
    auto& inbox = world->live_proposals();
    auto* active = inbox.Selected();
    if (active && active->decision == LiveProposalDecision::kPending &&
        active->id != r.terrain->id)
      return Hold("Finish the active Overworld review first.");
    RETURN_IF_ERROR(world->OfferLiveProposal(*r.terrain).status());
    return world->AcceptLiveProposal(r.terrain->id).status();
  }
  if (r.kind == Kind::kRoom) {
    RETURN_IF_ERROR(manager.EnsureEditorAssetsLoaded(EditorType::kDungeon));
    auto* dungeon = editors->GetEditorAs<DungeonEditorV2>(EditorType::kDungeon);
    if (!dungeon)
      return Hold("Dungeon is unavailable.");
    ASSIGN_OR_RETURN(auto data, dungeon->ExportRoomDocument(r.id));
    ASSIGN_OR_RETURN(auto room, ParseDungeonRoomDocument(data));
    ASSIGN_OR_RETURN(auto placed, Place(r, room));
    ASSIGN_OR_RETURN(auto json, SerializeDungeonRoomDocument(placed));
    ASSIGN_OR_RETURN(
        auto plan, dungeon->PreviewRoomTransfer(r.id, -1, json,
                                                {.domains = kTransferObjects}));
    if (!plan.changed())
      return Hold("The room already matches.");
    return apply ? dungeon->ApplyRoomTransfer(plan) : absl::OkStatus();
  }
  RETURN_IF_ERROR(manager.EnsureEditorAssetsLoaded(EditorType::kGraphics));
  auto* graphics = editors->GetEditorAs<GraphicsEditor>(EditorType::kGraphics);
  if (!graphics)
    return Hold("Graphics is unavailable.");
  const auto& state = graphics->state();
  if (state.selection.is_floating)
    return Hold("Finish the floating selection in Graphics first.");
  if (r.detached()) {
    auto* scratch = graphics->scratch_view();
    if (!scratch)
      return Hold("Open Graphics first.");
    const auto origin =
        "iPad " + r.path.parent_path().filename().string().substr(0, 16);
    for (const auto& asset : scratch->library().assets)
      if (asset.source == origin)
        return Hold("Already in Graphics Scratch as " + asset.name + ".");
    const size_t count = r.kind == Kind::kStudy ? 1 : r.draft_pages.size();
    if (count == 0 || count + scratch->library().assets.size() >
                          GraphicsScratchLibrary::kMaxAssets)
      return Hold("Make room in Graphics Scratch for this drawing.");
    if (!apply)
      return absl::OkStatus();
    if (!r.draft_pages.empty())
      return scratch->CreateDetachedDrafts(r.draft_pages, origin).status();
    GraphicsScratchAsset asset;
    asset.name = Title(r) + " · " + r.study;
    asset.bpp = r.bpp;
    asset.pixels.assign(r.pixels.begin(), r.pixels.end());
    for (const auto& pixel : r.edits)
      asset.pixels[pixel.y * 128 + pixel.x] = pixel.after;
    const int limit = (1 << r.bpp) - 1;
    for (int i = 0; i <= limit; ++i)
      asset.palette[i] = ((i * 31 + limit / 2) / limit) * 0x421;
    return scratch->CreateDetachedDraft(std::move(asset), origin).status();
  }
  auto policy = manager.GetCurrentProject()->rom_metadata.write_policy;
  if (policy != project::RomWritePolicy::kAllow &&
      policy != project::RomWritePolicy::kWarn)
    return Hold(
        "This project protects shared sheets. Send a variation for Scratch.");
  std::optional<zelda3::GfxSheetWindowWorld> world;
  if (r.id >= 0xdf)
    world = static_cast<zelda3::GfxSheetWindowWorld>(r.variant);
  if (world && state.oosg_edit_world != world)
    return Hold("Open " + Title(r) + " in " + r.window +
                " in Graphics, then refresh.");
  RETURN_IF_ERROR(CheckGraphicsPlane(state, r.id, world, true));
  const auto* store = ActiveSheetStore(state);
  if (!store || !store->HasSheet(r.id))
    return Hold("Sheet is unavailable in this project.");
  const auto bytes = store->Sheet(r.id);
  if (!std::equal(bytes.begin(), bytes.end(), r.pixels.begin(), r.pixels.end()))
    return Hold(
        "This sheet has changed. Keep the desktop draft and sync again.");
  return apply ? graphics->ApplyCharacterSheet(r.id, r.edits)
               : absl::OkStatus();
}

class Inbox {
 public:
  bool Draw(EditorManager& manager) {
    const auto* project = manager.GetCurrentProject();
    auto* rom = manager.GetCurrentRom();
    if (!project || !rom || !rom->is_loaded()) {
      Reset();
      return false;
    }
    if (session_ != manager.GetCurrentSessionId() ||
        source_.project != project->filepath ||
        source_.rom != rom->filename() ||
        source_.project_id != project->metadata.project_id) {
      Reset();
      session_ = manager.GetCurrentSessionId();
      source_ = {Home(), project->filepath, rom->filename(),
                 project->metadata.project_id};
    }
    if (!open_ && Clock::now() >= scan_)
      Scan();
    if (!open_ && paths_.empty())
      return false;
    gui::IdScope id(this);
    if (!open_) {
      const auto count = absl::StrFormat("iPad (%d)", paths_.size());
      if (ImGui::SmallButton(count.c_str())) {
        open_ = true;
        Select(manager, 0);
      }
      return open_;
    }
    if (ImGui::SmallButton(ICON_MD_ARROW_BACK " Proposals")) {
      open_ = false;
      ClearReview();
      return true;
    }
    ImGui::SameLine();
    if (gui::SmallIconButton(ICON_MD_REFRESH)) {
      auto path = paths_.empty() ? Path{} : paths_[index_];
      Scan();
      auto it = std::find(paths_.begin(), paths_.end(), path);
      Select(manager, it == paths_.end() ? 0 : it - paths_.begin());
    }
    ImGui::SetItemTooltip("Refresh iPad reviews");
    if (paths_.empty()) {
      gui::TextMutedWrapped("No iPad reviews.");
      return true;
    }
    if (paths_.size() > 1) {
      {
        gui::DisabledScope disabled(!index_);
        if (gui::SmallIconButton(ICON_MD_CHEVRON_LEFT))
          Select(manager, index_ - 1);
      }
      ImGui::SameLine();
      ImGui::Text("iPad %zu / %zu", index_ + 1, paths_.size());
      ImGui::SameLine();
      {
        gui::DisabledScope disabled(index_ + 1 >= paths_.size());
        if (gui::SmallIconButton(ICON_MD_CHEVRON_RIGHT))
          Select(manager, index_ + 1);
      }
    }
    if (selected_) {
      const auto& r = *selected_;
      if (r.kind == Kind::kDialogue) {
        DrawDialogue(r, session_);
      } else {
        ImGui::TextWrapped("%s · %s", Title(r).c_str(), r.summary.c_str());
        preview_.DrawPage(r.revision, page_);
      }
      if (r.terrain && ImGui::TreeNode("Tile changes")) {
        for (auto& c : r.terrain->cells)
          ImGui::Text("(%d, %d)  $%03X → $%03X", c.x, c.y, c.expected,
                      c.proposed);
        ImGui::TreePop();
      }
      if (!applied_ && !r.read_only()) {
        gui::DisabledScope disabled(!status_.ok());
        if (ImGui::Button(r.detached() ? "Copy to Scratch" : "Apply")) {
          status_ = Apply(manager);
          applied_ = status_.ok();
        }
        ImGui::SetItemTooltip(
            "%s",
            r.detached()
                ? "Create an independent Graphics drawing. The shared sheet "
                  "stays unchanged."
                : "Apply to the open draft as one undo step. Save separately.");
      }
    }
    if (!status_.ok())
      ImGui::TextWrapped("%s", std::string(status_.message()).c_str());
    if (applied_)
      ImGui::TextWrapped(
          "%s",
          selected_->detached()
              ? "Saved in Graphics Scratch. The shared sheet is unchanged."
              : "Applied to draft. Save to keep it.");
    return true;
  }

 private:
  void ClearReview() {
    selected_.reset();
    preview_.Clear();
    status_ = absl::OkStatus();
    applied_ = false;
  }
  void Reset() {
    ClearReview();
    paths_.clear();
    source_ = {};
    open_ = false;
    scan_ = {};
  }
  void Scan() {
    paths_ = List(source_.home);
    scan_ = Clock::now() + std::chrono::seconds(10);
  }
  void Select(EditorManager& manager, size_t index) {
    ClearReview();
    index_ = index;
    if (!paths_.empty())
      status_ = Load(manager);
  }
  absl::Status Load(EditorManager& manager) {
    ASSIGN_OR_RETURN(auto version, SavedVersion(source_));
    ASSIGN_OR_RETURN(auto r, Read(source_, version, paths_[index_]));
    if (r.kind != Kind::kDialogue) {
      page_ = Page(r);
      RETURN_IF_ERROR(ReadProposalPreviewImage(page_).status());
    }
    selected_ = std::move(r);
    return Check(manager, *selected_, false);
  }
  absl::Status Apply(EditorManager& manager) {
    ASSIGN_OR_RETURN(auto version, SavedVersion(source_));
    ASSIGN_OR_RETURN(auto current, Read(source_, version, selected_->path));
    if (current.revision != selected_->revision)
      return Hold("The iPad review changed. Refresh to see the new version.");
    return Check(manager, current, true);
  }
  Source source_;
  size_t session_ = 0, index_ = 0;
  Clock::time_point scan_{};
  std::vector<Path> paths_;
  std::optional<Review> selected_;
  ProposalPreviewPage page_;
  ProposalPreview preview_;
  bool open_ = false, applied_ = false;
  absl::Status status_;
};
}  // namespace
std::function<bool()> MakeInbox(EditorManager& manager) {
  return [&manager, inbox = std::make_shared<Inbox>()] {
    return inbox->Draw(manager);
  };
}
}  // namespace yaze::editor::pencil
