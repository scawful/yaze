#include "cli/service/resources/command_handler.h"

#include <algorithm>
#include <iostream>
#include <optional>
#include <utility>

#include "absl/flags/declare.h"
#include "absl/flags/flag.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "cli/service/rom/rom_sandbox_manager.h"
#include "core/dungeon_stream_layout_adapter.h"
#include "core/source_artifact_publisher.h"
#include "rom/page_tile16_admission.h"
#include "util/macro.h"
#include "util/rom_hash.h"
#include "zelda3/dungeon/dungeon_rom_addresses.h"
#include "zelda3/dungeon/dungeon_stream_allocator.h"

ABSL_DECLARE_FLAG(bool, sandbox);
ABSL_DECLARE_FLAG(std::string, rom);

namespace yaze {

namespace {
// z3ed saves refuse stale special-overworld CRCs instead of resealing them
// (Rom::SaveToFile); restores the Rom's own setting when the command ends.
class ScopedStrictSpecialOverworldCrcs {
 public:
  explicit ScopedStrictSpecialOverworldCrcs(Rom& rom)
      : rom_(rom),
        previous_(rom.reseal_stale_special_overworld_crcs_on_save()) {
    rom_.SetResealStaleSpecialOverworldCrcsOnSave(false);
  }
  ~ScopedStrictSpecialOverworldCrcs() {
    rom_.SetResealStaleSpecialOverworldCrcsOnSave(previous_);
  }
  ScopedStrictSpecialOverworldCrcs(const ScopedStrictSpecialOverworldCrcs&) =
      delete;
  ScopedStrictSpecialOverworldCrcs& operator=(
      const ScopedStrictSpecialOverworldCrcs&) = delete;

 private:
  Rom& rom_;
  bool previous_;
};
}  // namespace
namespace cli {
namespace resources {
namespace {

absl::StatusOr<std::filesystem::path> CaptureRomPathIdentity(
    const std::filesystem::path& path) {
  std::error_code absolute_ec;
  const std::filesystem::path absolute =
      std::filesystem::absolute(path, absolute_ec);
  if (absolute_ec) {
    return absl::FailedPreconditionError(
        absl::StrFormat("Cannot capture ROM path identity for %s: %s",
                        path.string(), absolute_ec.message()));
  }

  // Resolve symlinks before collapsing '..': link/../rom.sfc can identify a
  // different file than the lexically normalized spelling.
  std::error_code canonical_ec;
  const std::filesystem::path canonical =
      std::filesystem::weakly_canonical(absolute, canonical_ec);
  if (canonical_ec) {
    return absl::FailedPreconditionError(
        absl::StrFormat("Cannot capture ROM path identity for %s: %s",
                        absolute.string(), canonical_ec.message()));
  }
  return canonical.lexically_normal();
}

absl::StatusOr<int> ParseStrictRoomId(absl::string_view raw) {
  const std::string text(raw);
  if (text.empty()) {
    return absl::InvalidArgumentError("--room cannot be empty");
  }
  try {
    size_t consumed = 0;
    const int room_id = std::stoi(text, &consumed, 0);
    if (consumed != text.size() || room_id < 0) {
      return absl::InvalidArgumentError(
          absl::StrFormat("Invalid room id: %s", text));
    }
    return room_id;
  } catch (...) {
    return absl::InvalidArgumentError(
        absl::StrFormat("Invalid room id: %s", text));
  }
}

bool OffsetInRanges(uint32_t offset,
                    const std::vector<RenderBaselinePcRange>& ranges) {
  for (const auto& range : ranges) {
    if (offset >= range.begin && offset < range.end) {
      return true;
    }
  }
  return false;
}

std::string FormatPcRanges(const std::vector<RenderBaselinePcRange>& ranges) {
  std::vector<std::string> parts;
  parts.reserve(ranges.size());
  for (const auto& range : ranges) {
    parts.push_back(absl::StrFormat("[0x%06X,0x%06X)", range.begin, range.end));
  }
  return absl::StrJoin(parts, ",");
}

absl::StatusOr<zelda3::DungeonStreamLayout> RenderSpriteLayout(
    const Rom& baseline, const project::YazeProject& project) {
  constexpr auto kind = core::DungeonStreamType::kSprites;
  if (const auto* declared =
          project.hack_manifest.GetDungeonStreamLayout(kind)) {
    return core::ToDungeonStreamAllocatorLayout(kind, *declared);
  }
  if (!project.hack_manifest_file.empty()) {
    return absl::FailedPreconditionError(
        "Project manifest has no verified sprite storage layout");
  }
  // Unmanifested retail projects use the stock sprite pool only.
  ASSIGN_OR_RETURN(const auto first,
                   zelda3::ReadDungeonSpriteStream(baseline, 0));
  zelda3::DungeonStreamLayout layout;
  layout.kind = zelda3::DungeonStreamKind::kSprite;
  layout.pointer_table_pc = first.pointer_slot_pc;
  layout.pointer_count = zelda3::kNumberOfRooms;
  layout.pointer_encoding = zelda3::DungeonPointerEncoding::kFixedBank16;
  layout.pointer_bank = 0x09;
  layout.data_ranges = {
      {zelda3::kSpritesDataEmptyRoom, zelda3::kSpritesDataEndExclusive}};
  layout.allocation_ranges = {
      {zelda3::kSpritesData, zelda3::kSpritesDataEndExclusive}};
  return layout;
}

absl::Status CheckSpriteOwnership(const Rom& baseline, const Rom& draft,
                                  const project::YazeProject& project,
                                  const zelda3::DungeonStreamRecord& before,
                                  const zelda3::DungeonStreamRecord& after) {
  ASSIGN_OR_RETURN(const auto layout, RenderSpriteLayout(baseline, project));
  ASSIGN_OR_RETURN(const auto rooms,
                   zelda3::ResolveDungeonRoomLayout(baseline.vector()));
  ASSIGN_OR_RETURN(const auto inventory,
                   zelda3::InventoryDungeonStreams(baseline, layout));
  if (!inventory.ok() ||
      inventory.streams.size() + inventory.reserved_streams.size() !=
          static_cast<size_t>(rooms.room_count)) {
    return absl::FailedPreconditionError(
        "Incomplete sprite inventory for --baseline-of");
  }
  // Include aliases and the OOSR split tables. A changed shared header alone
  // changes every room reading the stream, even for an empty sprite list.
  for (const auto* group : {&inventory.streams, &inventory.reserved_streams}) {
    for (const auto& stream : *group) {
      if (stream.room_id == before.room_id)
        continue;
      if (!std::equal(stream.encoded_stream.begin(),
                      stream.encoded_stream.end(),
                      draft.data() + stream.data_pc) ||
          !std::equal(baseline.data() + stream.pointer_slot_pc,
                      baseline.data() + stream.pointer_slot_pc + 2,
                      draft.data() + stream.pointer_slot_pc)) {
        return absl::FailedPreconditionError(
            absl::StrFormat("Draft changes sprite data shared with room 0x%03X",
                            stream.room_id));
      }
    }
  }
  // Both a relocation and the tail of a growing in-place edit must occupy
  // allocator-owned free space in the original image.
  const uint32_t begin =
      before.data_pc == after.data_pc ? before.logical_end_pc : after.data_pc;
  const auto& free = inventory.allocatable_free_intervals;
  if (begin < after.logical_end_pc &&
      !std::any_of(
          free.begin(), free.end(),
          [&](const auto& range) {
            return range.begin <= begin && after.logical_end_pc <= range.end;
          })) {
    return absl::FailedPreconditionError(
        "Draft sprite destination is outside free allocator-owned space");
  }
  return absl::OkStatus();
}

}  // namespace

absl::StatusOr<RenderBaselineProof> VerifyRenderDraftBaseline(
    const Rom& draft_rom, const Rom& baseline_rom,
    const std::string& baseline_path, const project::YazeProject& project,
    int room_id) {
  if (!draft_rom.is_loaded() || !baseline_rom.is_loaded()) {
    return absl::FailedPreconditionError(
        "Both draft ROM and --baseline-of ROM must be loaded");
  }
  if (room_id < 0) {
    return absl::InvalidArgumentError(
        absl::StrFormat("Invalid room id: %d", room_id));
  }
  if (project.rom_metadata.expected_hash.empty()) {
    return absl::FailedPreconditionError(
        "Rendering with --baseline-of requires --project-context with [rom] "
        "expected_hash.");
  }
  if (util::ComputeRomIdentityHashes(baseline_rom.data(), baseline_rom.size())
          .Match(project.rom_metadata.expected_hash) ==
      util::RomHashMatch::kMismatch) {
    return absl::FailedPreconditionError(absl::StrFormat(
        "--baseline-of ROM differs from --project-context expected_hash (%s): "
        "%s",
        project.rom_metadata.expected_hash, baseline_path));
  }
  if (draft_rom.size() != baseline_rom.size()) {
    return absl::FailedPreconditionError(absl::StrFormat(
        "Draft ROM size (%zu bytes) differs from --baseline-of ROM size (%zu "
        "bytes)",
        draft_rom.size(), baseline_rom.size()));
  }

  ASSIGN_OR_RETURN(const auto baseline_stream,
                   zelda3::ReadDungeonSpriteStream(baseline_rom, room_id));
  ASSIGN_OR_RETURN(const auto draft_stream,
                   zelda3::ReadDungeonSpriteStream(draft_rom, room_id));
  if (baseline_stream.pointer_slot_pc != draft_stream.pointer_slot_pc) {
    return absl::FailedPreconditionError(absl::StrFormat(
        "Draft ROM room 0x%03X sprite pointer slot (0x%06X) differs from "
        "--baseline-of slot (0x%06X)",
        room_id, draft_stream.pointer_slot_pc,
        baseline_stream.pointer_slot_pc));
  }

  std::vector<RenderBaselinePcRange> allowed_ranges;
  if (baseline_stream.data_pc == draft_stream.data_pc) {
    allowed_ranges.push_back(
        {baseline_stream.data_pc, std::max(baseline_stream.logical_end_pc,
                                           draft_stream.logical_end_pc)});
  } else {
    allowed_ranges.push_back({baseline_stream.pointer_slot_pc,
                              baseline_stream.pointer_slot_pc + 2u});
    allowed_ranges.push_back(
        {draft_stream.data_pc, draft_stream.logical_end_pc});
  }

  uint32_t total_diff_bytes = 0;
  uint32_t unauthorized_diff_bytes = 0;
  std::vector<std::string> unauthorized_samples;
  constexpr size_t kMaxSamples = 8;
  const uint8_t* const baseline_ptr = baseline_rom.data();
  const uint8_t* const draft_ptr = draft_rom.data();
  for (size_t i = 0; i < draft_rom.size(); ++i) {
    if (baseline_ptr[i] == draft_ptr[i]) {
      continue;
    }
    ++total_diff_bytes;
    if (!OffsetInRanges(static_cast<uint32_t>(i), allowed_ranges)) {
      ++unauthorized_diff_bytes;
      if (unauthorized_samples.size() < kMaxSamples) {
        unauthorized_samples.push_back(absl::StrFormat(
            "0x%06X (0x%02X->0x%02X)", i, baseline_ptr[i], draft_ptr[i]));
      }
    }
  }
  if (unauthorized_diff_bytes > 0) {
    return absl::FailedPreconditionError(absl::StrFormat(
        "Draft ROM differs from --baseline-of outside room 0x%03X sprite "
        "bytes: %u unauthorized of %u changed byte(s); allowed=%s; "
        "samples=%s%s",
        room_id, unauthorized_diff_bytes, total_diff_bytes,
        FormatPcRanges(allowed_ranges),
        absl::StrJoin(unauthorized_samples, ", "),
        unauthorized_diff_bytes > kMaxSamples ? ", ..." : ""));
  }

  RETURN_IF_ERROR(CheckSpriteOwnership(baseline_rom, draft_rom, project,
                                       baseline_stream, draft_stream));
  RenderBaselineProof proof;
  proof.baseline_path = baseline_path;
  proof.baseline_sha256 = core::ComputeSourceArtifactSha256(std::string_view(
      reinterpret_cast<const char*>(baseline_ptr), baseline_rom.size()));
  proof.draft_sha256 = core::ComputeSourceArtifactSha256(std::string_view(
      reinterpret_cast<const char*>(draft_ptr), draft_rom.size()));
  proof.room_id = room_id;
  proof.changed_bytes = total_diff_bytes;
  proof.allowed_ranges = std::move(allowed_ranges);
  proof.baseline_rom = &baseline_rom;
  return proof;
}

absl::StatusOr<std::filesystem::path> ResolveStableArtifactPath(
    const std::filesystem::path& path) {
  std::error_code absolute_ec;
  const std::filesystem::path absolute =
      std::filesystem::absolute(path, absolute_ec);
  if (absolute_ec) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "Cannot normalize path %s: %s", path.string(), absolute_ec.message()));
  }
  // Resolve every existing component once. Publication then uses this stable
  // path instead of following a caller-supplied parent symlink a second time.
  // Do not collapse '..' before symlink resolution changes its parent.
  std::error_code canonical_ec;
  const std::filesystem::path canonical =
      std::filesystem::weakly_canonical(absolute, canonical_ec);
  if (canonical_ec) {
    return absl::FailedPreconditionError(
        absl::StrFormat("Cannot safely resolve path %s: %s", absolute.string(),
                        canonical_ec.message()));
  }
  const std::filesystem::path resolved = canonical.lexically_normal();
  const std::filesystem::path parent = resolved.parent_path();
  std::error_code parent_ec;
  const auto parent_status = std::filesystem::status(parent, parent_ec);
  if (parent_ec || !std::filesystem::exists(parent_status) ||
      !std::filesystem::is_directory(parent_status)) {
    return absl::FailedPreconditionError(absl::StrFormat(
        "Artifact parent directory must already exist: %s%s", parent.string(),
        !parent_ec ? "" : absl::StrFormat(" (%s)", parent_ec.message())));
  }
  return resolved;
}

absl::StatusOr<bool> PathsAlias(const std::filesystem::path& lhs,
                                const std::filesystem::path& rhs) {
  ASSIGN_OR_RETURN(const auto normalized_lhs, ResolveStableArtifactPath(lhs));
  ASSIGN_OR_RETURN(const auto normalized_rhs, ResolveStableArtifactPath(rhs));
  if (normalized_lhs == normalized_rhs) {
    return true;
  }

  std::error_code equivalent_ec;
  const bool equivalent = std::filesystem::equivalent(
      normalized_lhs, normalized_rhs, equivalent_ec);
  if (!equivalent_ec) {
    return equivalent;
  }

  // equivalent() reports an error when either path does not exist. Lexical
  // normalization above is sufficient in that case. If both paths do exist,
  // fail closed rather than risk truncating a ROM we could not compare.
  std::error_code lhs_exists_ec;
  std::error_code rhs_exists_ec;
  const bool lhs_exists =
      std::filesystem::exists(normalized_lhs, lhs_exists_ec);
  const bool rhs_exists =
      std::filesystem::exists(normalized_rhs, rhs_exists_ec);
  if (lhs_exists_ec || rhs_exists_ec || (lhs_exists && rhs_exists)) {
    return absl::FailedPreconditionError(absl::StrFormat(
        "Could not safely compare paths %s and %s: %s", normalized_lhs.string(),
        normalized_rhs.string(), equivalent_ec.message()));
  }
  return false;
}

absl::Status RejectArtifactRomAliases(
    absl::string_view option_name, const std::filesystem::path& artifact_path,
    const CommandInvocationContext& invocation_context) {
  if (invocation_context.active_rom_path.has_value()) {
    ASSIGN_OR_RETURN(
        const bool aliases_active_rom,
        PathsAlias(artifact_path, *invocation_context.active_rom_path));
    if (aliases_active_rom) {
      return absl::InvalidArgumentError(absl::StrFormat(
          "%s path aliases the active ROM; choose a separate artifact file: "
          "%s",
          option_name, artifact_path.string()));
    }
  }

  if (invocation_context.source_rom_path.has_value()) {
    ASSIGN_OR_RETURN(
        const bool aliases_source_rom,
        PathsAlias(artifact_path, *invocation_context.source_rom_path));
    if (aliases_source_rom) {
      return absl::InvalidArgumentError(absl::StrFormat(
          "%s path aliases the %s; choose a separate artifact file: %s",
          option_name,
          invocation_context.sandbox_enabled ? "sandbox source ROM"
                                             : "source ROM",
          artifact_path.string()));
    }
  }

  return absl::OkStatus();
}

absl::Status CommandHandler::Run(const std::vector<std::string>& args,
                                 Rom* rom_context,
                                 std::string* captured_output) {
  // 1. Parse arguments
  ArgumentParser parser(args);

  const auto compiled_receipt = parser.GetString("compiled-build-receipt");
  if (compiled_receipt.has_value() ||
      parser.HasFlag("compiled-build-receipt")) {
    if (!AcceptsCompiledBuildReceipt()) {
      return absl::InvalidArgumentError(absl::StrFormat(
          "%s does not accept --compiled-build-receipt", GetName()));
    }
    if (!compiled_receipt.has_value() || compiled_receipt->empty()) {
      return absl::InvalidArgumentError(
          "--compiled-build-receipt requires a receipt path");
    }
    if (!parser.GetString("project-context").has_value()) {
      return absl::InvalidArgumentError(
          "--compiled-build-receipt requires --project-context");
    }
    if (parser.HasFlag("write") || parser.GetString("write").has_value() ||
        parser.HasFlag("sandbox") || parser.GetString("sandbox").has_value() ||
        absl::GetFlag(FLAGS_sandbox)) {
      return absl::InvalidArgumentError(
          "--compiled-build-receipt is read-only; --write and --sandbox are "
          "refused");
    }
  }

  const auto baseline_of = parser.GetString("baseline-of");
  int baseline_room_id = -1;
  if (baseline_of.has_value() || parser.HasFlag("baseline-of")) {
    if (!AcceptsBaselineOf()) {
      return absl::InvalidArgumentError(
          absl::StrFormat("%s does not accept --baseline-of", GetName()));
    }
    if (!baseline_of.has_value() || baseline_of->empty()) {
      return absl::InvalidArgumentError(
          "--baseline-of requires a saved ROM path");
    }
    if (compiled_receipt.has_value() ||
        parser.HasFlag("compiled-build-receipt")) {
      return absl::InvalidArgumentError(
          "--baseline-of cannot be combined with --compiled-build-receipt");
    }
    if (!parser.GetString("project-context").has_value()) {
      return absl::InvalidArgumentError(
          "--baseline-of requires --project-context");
    }
    if (parser.HasFlag("write") || parser.GetString("write").has_value() ||
        parser.HasFlag("sandbox") || parser.GetString("sandbox").has_value() ||
        absl::GetFlag(FLAGS_sandbox)) {
      return absl::InvalidArgumentError(
          "--baseline-of is read-only; --write and --sandbox are refused");
    }
    const auto room_arg = parser.GetString("room");
    if (!room_arg.has_value()) {
      return absl::InvalidArgumentError("--baseline-of requires --room");
    }
    ASSIGN_OR_RETURN(baseline_room_id, ParseStrictRoomId(*room_arg));
  }

  // 2. Validate arguments
  auto validation_status = ValidateArgs(parser);
  if (!validation_status.ok()) {
    std::cerr << "Error: " << validation_status.message() << "\n\n";
    std::cerr << "Usage: " << GetUsage() << "\n";
    return validation_status;
  }

  // 3. Get format string (output format). Some commands reuse --format for
  //    data formatting (hex/ascii/both). If so, fall back to default output.
  std::string format_str = parser.GetString("format").value_or(
      (SupportsJsonFlag() && parser.HasFlag("json")) ? "json"
                                                     : GetDefaultFormat());

  // 4. Create output formatter
  auto formatter_or = OutputFormatter::FromString(format_str);
  if (!formatter_or.ok()) {
    if (format_str == "hex" || format_str == "ascii" || format_str == "both" ||
        format_str == "binary") {
      formatter_or = OutputFormatter::FromString(GetDefaultFormat());
    } else {
      return formatter_or.status();
    }
  }
  OutputFormatter formatter = std::move(formatter_or.value());

  // 5. Setup command context
  CommandContext::Config config;
  config.external_rom_context = rom_context;
  config.format = format_str;
  config.verbose = parser.HasFlag("verbose");

  // Check for --rom override
  if (auto rom_path = parser.GetString("rom"); rom_path.has_value()) {
    config.rom_path = *rom_path;
  }

  // Check for --symbols override
  if (auto symbols_path = parser.GetString("symbols");
      symbols_path.has_value()) {
    config.symbols_path = *symbols_path;
  }

  // Optional project runtime context used to mirror editor feature/custom object
  // behavior during CLI execution.
  if (auto project_path = parser.GetString("project-context");
      project_path.has_value()) {
    config.project_context_path = *project_path;
  }
  // Saved-room readers also receive --project from review scripts. Never
  // silently discard a supplied project or pick between two different ones.
  if (GetName() == "dungeon-export-room" ||
      GetName() == "dungeon-describe-room") {
    const auto project = parser.GetString("project");
    if (project || parser.HasFlag("project")) {
      if (!project || project->empty() || project->starts_with("--"))
        return absl::InvalidArgumentError("--project requires a project file");
      if (config.project_context_path &&
          *config.project_context_path != *project)
        return absl::InvalidArgumentError(
            "--project and --project-context disagree");
      config.project_context_path = *project;
    }
  }

  // Check for --mock-rom flag
  const bool image_render = GetName() == "overworld-render" ||
                            GetName() == "dungeon-render" ||
                            GetName() == "sprite-render";
  const bool dungeon_room_read = GetName() == "dungeon-describe-room" ||
                                 GetName() == "dungeon-export-room" ||
                                 GetName() == "dungeon-list-objects" ||
                                 GetName() == "dungeon-object-extents" ||
                                 GetName() == "dungeon-get-room-tiles" ||
                                 GetName() == "dungeon-room-diff";
  if ((image_render || dungeon_room_read) && !config.project_context_path) {
    // Match CommandContext::Initialize, including the top-level --rom flag.
    const auto path = std::filesystem::u8path(
        rom_context && rom_context->is_loaded()
            ? rom_context->filename()
            : config.rom_path.value_or(absl::GetFlag(FLAGS_rom)));
    if (path.filename() == "rom" && std::filesystem::absolute(path)
                                            .lexically_normal()
                                            .parent_path()
                                            .extension() == ".yazeproj") {
      const auto sibling_project = path.parent_path() / "project.yaze";
      std::error_code ec;
      if (image_render ||
          std::filesystem::is_regular_file(sibling_project, ec)) {
        config.project_context_path = sibling_project.string();
      }
    }
  }
  config.use_mock_rom = parser.HasFlag("mock-rom");
  config.ignore_legacy_tile_patterns =
      parser.HasFlag("ignore-legacy-tile-patterns");

  CommandContext context(config);

  // 6. Get ROM (loads if needed) - only if command requires it
  Rom* rom = nullptr;
  std::optional<Rom> sandbox_rom;
  std::optional<ScopedRomReadOnly> read_only_scope;
  std::optional<ScopedStrictSpecialOverworldCrcs> strict_crc_scope;
  bool sandbox_enabled = false;
  CommandInvocationContext invocation_context;
  std::optional<core::CompiledBuildIdentity> compiled_build;
  std::optional<Rom> baseline_rom;
  std::optional<RenderBaselineProof> baseline_proof;

  // Set symbol provider regardless of ROM loading (it might load its own symbols)
  SetSymbolProvider(context.GetSymbolProvider());

  const bool has_rom_source =
      (rom_context != nullptr && rom_context->is_loaded()) ||
      config.use_mock_rom || config.rom_path.has_value() ||
      !absl::GetFlag(FLAGS_rom).empty() || compiled_receipt.has_value();

  if (RequiresRomForArgs(parser) || (OptionalRom() && has_rom_source) ||
      (rom_context != nullptr && rom_context->is_loaded())) {
    ASSIGN_OR_RETURN(rom, context.GetRom());
    if (!rom->filename().empty()) {
      ASSIGN_OR_RETURN(
          const auto rom_path_identity,
          CaptureRomPathIdentity(std::filesystem::path(rom->filename())));
      invocation_context.source_rom_path = rom_path_identity;
      invocation_context.active_rom_path = rom_path_identity;
    }
    SetRomContext(rom);
    SetProjectContext(context.GetProjectContext());

    // Explicit revision-5 admission: CLI flag, YAZE_EXPERIMENTAL_PAGE_TILE16=1,
    // or saved project opt-in. None is automatic; absent all three,
    // InspectLyraLayout keeps refusing. Writes still need --write, and handlers
    // that check the flag directly (native-source import, endpoint plans)
    // still require it.
    auto admit_page_tile16 = [&](Rom* target) {
      if (target == nullptr) {
        return;
      }
      if (parser.HasLyraWriteAdmission() ||
          rom::EnvRequestsExperimentalPageTile16()) {
        target->EnableExperimentalPageTile16();
        return;
      }
      if (const auto* project = context.GetProjectContext();
          project != nullptr) {
        rom::AdmitProjectExperimentalPageTile16(*project, target);
      }
    };
    admit_page_tile16(rom);

    if (baseline_of.has_value()) {
      const auto* project = context.GetProjectContext();
      if (project == nullptr) {
        return absl::FailedPreconditionError(
            "--baseline-of requires a loaded project context");
      }
      ASSIGN_OR_RETURN(
          const auto baseline_path,
          CaptureRomPathIdentity(std::filesystem::path(
              reinterpret_cast<const char8_t*>(baseline_of->data()),
              reinterpret_cast<const char8_t*>(baseline_of->data() +
                                               baseline_of->size()))));
      baseline_rom.emplace();
      RETURN_IF_ERROR(baseline_rom->LoadFromFile(baseline_path.string()));
      ASSIGN_OR_RETURN(
          baseline_proof,
          VerifyRenderDraftBaseline(*rom, *baseline_rom, baseline_path.string(),
                                    *project, baseline_room_id));
      invocation_context.baseline_proof = &*baseline_proof;
      read_only_scope.emplace(*rom);
    }

    if (image_render && rom->InspectLyraLayout().presence !=
                            ::yaze::rom::LyraLayoutPresence::kAbsent) {
      const auto* project = context.GetProjectContext();
      if (!project || project->rom_metadata.expected_hash.empty()) {
        return absl::FailedPreconditionError(
            "Rendering a native overworld ROM requires a matched "
            "--project-context "
            "with [rom] expected_hash.");
      }
      if (!compiled_receipt && !baseline_proof &&
          ::yaze::util::ComputeRomIdentityHashes(rom->data(), rom->size())
                  .Match(project->rom_metadata.expected_hash) ==
              ::yaze::util::RomHashMatch::kMismatch) {
        return absl::FailedPreconditionError(
            "Render ROM differs from --project-context expected_hash. "
            "For supported compiled exports supply a verified "
            "--compiled-build-receipt.");
      }
    }

    if (compiled_receipt.has_value()) {
      const auto* project = context.GetProjectContext();
      if (project == nullptr) {
        return absl::FailedPreconditionError(
            "--compiled-build-receipt requires a loaded project context");
      }
      std::error_code receipt_ec;
      const auto receipt_path = std::filesystem::absolute(
          std::filesystem::u8path(*compiled_receipt), receipt_ec);
      if (receipt_ec) {
        return absl::InvalidArgumentError(
            absl::StrFormat("Cannot resolve --compiled-build-receipt %s: %s",
                            *compiled_receipt, receipt_ec.message()));
      }
      // The loaded cartridge may be a copy or move of the Build output; the
      // receipt binds it by content.
      const auto root_policy =
          GetName() == "dungeon-render" ||
                  GetName() == "dungeon-action-review" ||
                  GetName() == "overworld-render" ||
                  GetName() == "overworld-tile16-catalog"
              ? core::BuildReceiptRoot::kProjectOrPublishedSnapshot
              : core::BuildReceiptRoot::kProjectCode;
      ASSIGN_OR_RETURN(compiled_build, core::VerifyProjectBuildReceipt(
                                           *project, receipt_path, rom->data(),
                                           rom->size(), root_policy));
      RETURN_IF_ERROR(core::CheckCompiledBuildBytes(*compiled_build,
                                                    rom->data(), rom->size()));
      invocation_context.compiled_build = &*compiled_build;
      read_only_scope.emplace(*rom);
    }

    if (absl::GetFlag(FLAGS_sandbox) || parser.HasFlag("sandbox")) {
      sandbox_enabled = true;
      auto sandbox_or =
          RomSandboxManager::Instance().CreateSandbox(*rom, "cli");
      if (!sandbox_or.ok()) {
        return sandbox_or.status();
      }
      invocation_context.sandbox_enabled = true;
      if (!invocation_context.source_rom_path.has_value()) {
        ASSIGN_OR_RETURN(invocation_context.source_rom_path,
                         CaptureRomPathIdentity(
                             std::filesystem::path(sandbox_or->source_rom)));
      }
      ASSIGN_OR_RETURN(invocation_context.active_rom_path,
                       CaptureRomPathIdentity(sandbox_or->rom_path));
      sandbox_rom.emplace();
      auto load_status =
          sandbox_rom->LoadFromFile(sandbox_or->rom_path.string());
      if (!load_status.ok()) {
        return load_status;
      }
      // Sandbox reload clears session admission; re-apply the same explicit
      // flag/project opt-in, or adopt from the already-admitted source bytes.
      admit_page_tile16(&*sandbox_rom);
      if (!sandbox_rom->experimental_page_tile16() &&
          rom->experimental_page_tile16()) {
        sandbox_rom->AdoptExperimentalPageTile16(*rom);
      }
      rom = &*sandbox_rom;
      SetRomContext(rom);
    }

    // Sandbox creation materializes a copy before the active command policy
    // applies. Guard the active ROM through Execute and any automatic save,
    // and restore externally supplied ROM state on every return path.
    const auto* active_project = context.GetProjectContext();
    if (active_project != nullptr &&
        active_project->rom_metadata.write_policy ==
            project::RomWritePolicy::kReadOnly) {
      read_only_scope.emplace(*rom);
    }

    strict_crc_scope.emplace(*rom);
    // Writers often stage a fresh Rom and seal their output, which would
    // carry unchecked bytes forward. Refuse --write on stale CRCs up front;
    // lyra-crc-check/lyra-crc-refresh (--out) remain available.
    if ((parser.HasFlag("write") || parser.GetString("write").has_value()) &&
        rom->is_loaded() && rom->InspectLyraLayout().has_stale_crcs()) {
      return absl::FailedPreconditionError(
          "Special-overworld CRCs are stale; --write refused. Run `z3ed "
          "lyra-crc-check --rom=<image>` and `z3ed lyra-crc-refresh "
          "--rom=<image> --out=<copy>` first.");
    }

    // 7. Ensure labels are loaded if required
    if (RequiresLabels()) {
      RETURN_IF_ERROR(context.EnsureLabelsLoaded(rom));
    }
  } else if (OptionalRom()) {
    RETURN_IF_ERROR(context.InitializeProjectContextOnly());
    SetRomContext(nullptr);
    SetProjectContext(context.GetProjectContext());
  } else if (rom_context != nullptr && rom_context->is_loaded()) {
    rom = rom_context;
  }

  // 8. Begin output formatting
  formatter.BeginObject(GetOutputTitle());

  // 9. Execute command business logic
  auto execute_status =
      ExecuteWithContext(rom, parser, formatter, invocation_context);
  if (!execute_status.ok()) {
    // Preserve structured output for failing commands so callers can inspect
    // machine-readable diagnostics even when status is non-OK.
    formatter.EndObject();
    if (captured_output) {
      *captured_output = formatter.GetOutput();
    } else {
      formatter.Print();
    }
    return execute_status;
  }

  if (sandbox_enabled && rom != nullptr && rom->dirty()) {
    auto save_status = rom->SaveToFile({.save_new = false});
    if (!save_status.ok()) {
      return save_status;
    }
  }

  // 10. Finalize and print output
  formatter.EndObject();

  if (captured_output) {
    *captured_output = formatter.GetOutput();
  } else {
    formatter.Print();
  }

  return absl::OkStatus();
}

CommandHandler::Descriptor CommandHandler::Describe() const {
  Descriptor descriptor;
  descriptor.display_name = GetName();  // Use GetName() for display.
  descriptor.summary = "Command summary not provided.";
  descriptor.todo_reference = "todo#unassigned";
  return descriptor;
}

}  // namespace resources
}  // namespace cli
}  // namespace yaze
