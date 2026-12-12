#!/usr/bin/env python3
"""Prepare editable proposal bundles; Yaze remains the only model/save writer.

The packet is local and contains private ROM/source data. It is not a share ZIP.
No operation writes the original project, imports pixel mockups, or launches apps.
"""
import argparse
import configparser
from datetime import datetime, timezone
import hashlib
from io import BytesIO
from itertools import zip_longest
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys

SCHEMA = "yaze.proposal-workbench.v1"
FEEDBACK_SCHEMA = "yaze.proposal-feedback.v1"

# Unified editor entrance slots: DungeonEditorV2 prepends the explicit spawn
# points (0..6) to the regular entrances, so regular ID N is slot 7 + N.
SPAWN_POINT_COUNT = 7
MAX_REGULAR_ENTRANCES = 0x100
ENTRANCE_SLOT_COUNT = SPAWN_POINT_COUNT + MAX_REGULAR_ENTRANCES


def slot_from_regular_entrance(regular_id):
    if not 0 <= regular_id < MAX_REGULAR_ENTRANCES:
        raise ValueError(
            f"Regular entrance {regular_id:#x} is outside 0x00..{MAX_REGULAR_ENTRANCES - 1:#x}")
    return SPAWN_POINT_COUNT + regular_id


def slot_from_spawn_point(spawn_point):
    if not 0 <= spawn_point < SPAWN_POINT_COUNT:
        raise ValueError(f"Spawn point {spawn_point} is outside 0..{SPAWN_POINT_COUNT - 1}")
    return spawn_point


def regular_entrance_from_slot(slot):
    """Regular entrance ID for a unified slot, or None for a spawn point."""
    return slot - SPAWN_POINT_COUNT if slot >= SPAWN_POINT_COUNT else None


def is_ephemeral_runtime_file(relative_path):
    """Mirror core::IsEphemeralProposalRuntimeFile (src/core/proposal_workspace.cc)."""
    return (relative_path in (".rom-editor.lock", ".yaze-message-source-sync.lock",
                              "manifest.json", "project.yaze.native-save.json")
            or relative_path.startswith("backups/")
            or relative_path.endswith(".native-save.json"))


def digest(path):
    # Most project assets are tiny. Avoid zeroing file_digest's 256 KiB
    # buffer for every individual source, while still bounding large reads.
    sha = hashlib.sha256()
    with open(path, "rb", buffering=0) as stream:
        while block := stream.read(65536):
            sha.update(block)
    return sha.hexdigest()


def write_json(path, value):
    with path.open("x", encoding="utf-8") as stream:
        json.dump(value, stream, indent=2, sort_keys=True)
        stream.write("\n")


def is_junction(path):
    # Windows junctions can also lead outside the bundle. Python 3.11
    # predates os.path.isjunction, but exposes the directory reparse tag.
    if os.name != "nt":
        return False
    if hasattr(os.path, "isjunction"):
        return os.path.isjunction(path)
    import stat
    return os.lstat(path).st_reparse_tag == stat.IO_REPARSE_TAG_MOUNT_POINT


def inventory_files(root):
    """Walk an isolated tree without resolving each file's ancestors anew."""
    if root.is_symlink() or is_junction(root):
        raise ValueError(f"Symlink is not an isolated proposal asset: {root}")
    pending = [(root, "")]
    while pending:
        directory, prefix = pending.pop()
        with os.scandir(directory) as entries:
            subdirs = []
            for entry in sorted(entries, key=lambda item: item.name):
                name = prefix + entry.name
                if entry.is_symlink() or is_junction(entry.path):
                    raise ValueError(f"Symlink is not an isolated proposal asset: {entry.path}")
                if entry.is_dir(follow_symlinks=False):
                    subdirs.append((entry.path, name + "/"))
                elif entry.is_file(follow_symlinks=False):
                    yield name, entry.path
                else:
                    raise ValueError(f"Unsupported bundle entry: {entry.path}")
            pending.extend(reversed(subdirs))


def inventory(root):
    return {name: digest(path) for name, path in inventory_files(root)}


def within(root, value):
    path = (root / value).resolve()
    if not path.is_relative_to(root):
        raise ValueError(f"Project path escapes the bundle: {value}")
    return path


BUILD_PATHS = ("output_folder", "build_target", "asm_entry_point", "git_repository")
CACHE_DIRS = {".cache", ".workspace", ".git", "__pycache__", ".ruff_cache",
              ".pytest_cache", "CMakeFiles", "build", "node_modules"}


def reject_symlinks(path, root):
    # Check the lexical path before resolve() can hide an intervening symlink.
    for parent in (path, *path.parents):
        if parent == root:
            break
        if parent.is_symlink():
            raise ValueError(f"Symlink is not an isolated proposal asset: {parent}")


def checked_path(root, value):
    reject_symlinks(root / value, root)
    return within(root, value)


def z3ed_json(args, executable=None):
    tool = executable or os.environ.get("OOS_Z3ED_BIN") or "z3ed"
    result = subprocess.run([tool, *args, "--format=json"], capture_output=True, text=True)
    if result.returncode:
        raise ValueError(result.stderr.strip() or result.stdout.strip() or
                         f"z3ed exited with {result.returncode}")
    return json.loads(result.stdout)


def room_count(rom, executable):
    # Legacy images have no OOSR descriptor. For either possible copier-header
    # offset, let the native loader strip the header and validate the split tables.
    with rom.open("rb") as stream:
        for offset in (0x7FE80, 0x80080):
            stream.seek(offset)
            if stream.read(4) == b"OOSR":
                return z3ed_json(["oracle-alloc-status", f"--rom={rom}"],
                                 executable)["layout"]["room_count"]
    return 296


def list_bindings(config, bind):
    """Apply the same containment/relocation rule to paths embedded in lists."""
    changes = {}
    annotations = config.get("atlas", "annotations", fallback="")
    if annotations:
        changes["atlas", "annotations"] = ",".join(
            bind(value.strip()) for value in annotations.split(",") if value.strip())
    if config.has_section("sprite_assets"):
        for key, value in config.items("sprite_assets"):
            asset = json.loads(value)
            for field in ("zsm_path", "source_path"):
                if asset.get(field):
                    asset[field] = bind(asset[field])
            for row in asset.get("graphics_sources", []):
                if row.get("path"):
                    row["path"] = bind(row["path"])
            if asset != json.loads(value):
                changes["sprite_assets", key] = json.dumps(asset)
    return changes


def snapshot_inputs(project, config, output):
    """Map private relative filenames to the original working-tree files."""
    files = {}
    changes = {}
    private_source = Path("proposal-source")
    code = config.get("files", "code_folder", fallback="")
    shared = (project / code).resolve() if code else project
    external = not shared.is_relative_to(project)

    def add(path, relative):
        previous = files.setdefault(relative.as_posix(), path)
        if previous != path:
            raise ValueError(f"Private snapshot path collision: {relative}")

    directories = set()

    def collect_tree(root, path, prefix=Path()):
        path = checked_path(root, path)
        relative = prefix / path.relative_to(root)
        if path.is_file():
            add(path, relative)
        elif path.is_dir():
            directories.add(relative)
            for child in sorted(path.iterdir()):
                if child.name not in CACHE_DIRS:
                    collect_tree(root, child, prefix)
        elif path.exists():
            raise ValueError(f"Unsupported bundle entry: {path}")

    def collect(value, directory_only=False):
        path = checked_path(project, value)
        if directory_only:
            directories.add(path.relative_to(project))
        else:
            collect_tree(project, path)

    if external:
        if (output.is_relative_to(shared) or shared.is_relative_to(output)
                or project.is_relative_to(shared) or not shared.is_dir()
                or (project / private_source).exists()):
            raise ValueError("Shared source and private snapshot must be distinct directories")
        # Git's inventory excludes ignored build products and administrative
        # worktrees. Read current files, including local edits and new sources.
        reject_symlinks(project / code, project)
        if (shared / ".git").exists():
            listing = subprocess.run(
                ["git", "-C", str(shared), "ls-files", "-z", "--cached", "--others",
                 "--exclude-standard"], capture_output=True, check=True)
            for name in listing.stdout.split(b"\0"):
                relative = Path(os.fsdecode(name))
                if name and not CACHE_DIRS.intersection(relative.parts):
                    path = checked_path(shared, relative)
                    if path.is_file():
                        add(path, private_source / relative)
        else:
            collect_tree(shared, shared, private_source)
        # A declared sheet may be an ignored, locally authored input.
        spec = config.get("graphics_sheets", "source_spec", fallback="")
        if spec:
            spec_file = checked_path(shared, spec)
            add(spec_file, private_source / spec_file.relative_to(shared))
            for sheet in json.loads(spec_file.read_text())["sheets"]:
                asset = checked_path(spec_file.parent, sheet["source"])
                add(asset, private_source / asset.relative_to(shared))

    for section, keys in (("files", config["files"]), ("build", BUILD_PATHS),
                          ("atlas", ("symbols", "export_folder")),
                          ("agent_settings", ("custom_system_prompt", "builder_blueprint_path"))):
        for key in keys:
            value = config.get(section, key, fallback="")
            if not value or key == "additional_roms":
                continue
            original = (project / value).resolve()
            if external and (section, key) in {("files", "code_folder"),
                                               ("build", "git_repository"),
                                               ("build", "asm_entry_point")} and original.is_relative_to(shared):
                relative = checked_path(shared, original).relative_to(shared)
                changes[section, key] = (private_source / relative).as_posix()
                if original.is_file():
                    add(original, private_source / relative)
            else:
                collect(value, key in {"rom_backup_folder", "output_folder", "export_folder",
                                       "git_repository"})
                if Path(value).is_absolute():
                    changes[section, key] = str(output / "Draft.yazeproj" /
                                                within(project, value).relative_to(project))
    def bind_list_input(value):
        collect(value)
        return within(project, value).relative_to(project).as_posix()

    changes.update(list_bindings(config, bind_list_input))
    # Preview manifests use paths relative to the manifest's own directory.
    preview = config.get("files", "overworld_graphics_preview", fallback="")
    if preview:
        preview = checked_path(project, preview)
        if preview.is_file():
            def collect_preview_paths(node):
                if isinstance(node, list):
                    for item in node:
                        collect_preview_paths(item)
                elif isinstance(node, dict):
                    # Area metadata holds palette and tile overrides that
                    # the native editor loads alongside raw graphics spans.
                    for key in ("path", "metadata_path"):
                        value = node.get(key)
                        if isinstance(value, str) and value:
                            asset = checked_path(preview.parent, value)
                            if not asset.is_file():
                                raise ValueError(f"Missing graphics preview input: {asset}")
                            collect(asset)
                    for item in node.values():
                        collect_preview_paths(item)
            collect_preview_paths(json.loads(preview.read_text()))

    for value in ("project.yaze", "manifest.json", "project.yaze.native-save.json"):
        collect(value)
    built = config.get("build", "build_target", fallback="")
    if built:
        collect(Path(built).with_suffix(".build.json"))
        collect(str(built) + ".build.json")
    return files, directories, changes


def descriptor(path):
    config = configparser.ConfigParser(interpolation=None, strict=True)
    config.read_string(path.read_text(encoding="utf-8"))
    return config


def validate_paths(root, config):
    # Existing Yaze bundle-relative contract. Lists need their own resolver;
    # refuse them instead of accidentally retaining a shared edit target.
    for key, value in config.items("files"):
        if not value:
            continue
        if key == "additional_roms":
            raise ValueError("Multiple-ROM proposals need explicit per-ROM custody")
        checked_path(root, value)
    for section, keys in (("build", BUILD_PATHS), ("atlas", ("symbols", "export_folder")),
                          ("planning", ("file",)),
                          ("agent_settings", ("custom_system_prompt", "builder_blueprint_path"))):
        for key in keys:
            value = config.get(section, key, fallback="")
            if value:
                checked_path(root, value)
    list_bindings(config, lambda value: str(checked_path(root, value)))
    if config.get("build", "asm_sources", fallback=""):
        raise ValueError("Explicit asm_sources lists are not supported in v1")
    for key in ("build_script", "run_script"):
        command = config.get("build", key, fallback="")
        # Commands are trusted project content, never run by this helper.
        # Require relocation-aware variables for an enabled workflow.
        if command and "$YAZE_PROJECT_" not in command:
            raise ValueError(f"{key} must use YAZE_PROJECT_* variables")
    rom = within(root, config.get("files", "rom_filename"))
    if not rom.is_file():
        raise ValueError("The editing ROM is missing")
    spec = config.get("graphics_sheets", "source_spec", fallback="")
    if spec:
        code = within(root, config.get("files", "code_folder"))
        within(code, spec)
    built = config.get("build", "build_target", fallback="")
    if built and within(root, built) == rom:
        raise ValueError("Build target must differ from the authoring ROM")
    manifest_rel = config.get("files", "hack_manifest_file", fallback="")
    if manifest_rel:
        manifest_path = checked_path(root, manifest_rel)
        if manifest_path.is_file():
            manifest_data = json.loads(manifest_path.read_text(encoding="utf-8"))
            pipeline = (manifest_data.get("build_pipeline")
                        if isinstance(manifest_data, dict) else None)
            if isinstance(pipeline, dict):
                dev_val = pipeline.get("dev_rom") or ""
                patched_val = pipeline.get("patched_rom") or ""
                dev_resolved = checked_path(root, dev_val) if dev_val else rom
                if patched_val:
                    patched_resolved = checked_path(root, patched_val)
                    if patched_resolved == dev_resolved:
                        raise ValueError(
                            "hack_manifest.json patched_rom must differ from dev_rom")
    return rom


def prepare_bundle_manifest(draft, history, rom_rel):
    """Preserve the inherited receipt and describe the actual copied draft."""
    manifest = draft / "manifest.json"
    data = {}
    if manifest.exists():
        data = json.loads(manifest.read_text(encoding="utf-8"))
        if not isinstance(data, dict):
            raise ValueError("Bundle manifest.json must contain an object")
        manifest.rename(history / manifest.name)
    with (draft / rom_rel).open("rb") as stream:
        checksum = hashlib.file_digest(stream, "sha1").hexdigest()
    config = descriptor(draft / "project.yaze")
    now = datetime.now(timezone.utc).isoformat()
    data.setdefault("version", 2)
    data.setdefault("createdAt", now)
    data["lastModifiedAt"] = now
    data["name"] = config.get("project", "name", fallback="Proposal draft")
    data["romChecksum"] = checksum
    if "rom_sha1" in data:
        data["rom_sha1"] = checksum
    # A copied draft was not saved by the source bundle's historical editor.
    # Its original producer and checksum remain verbatim in inherited-history.
    data.pop("editorProducer", None)
    write_json(manifest, data)


def sanitize_draft_hack_manifest(draft, rom_rel):
    """Rewrite draft hack_manifest build_pipeline paths to stay isolated and distinct."""
    draft_config = descriptor(draft / "project.yaze")
    manifest_rel = draft_config.get("files", "hack_manifest_file", fallback="")
    if not manifest_rel:
        return
    manifest_path = checked_path(draft, manifest_rel)
    if not manifest_path.is_file():
        return
    manifest_data = json.loads(manifest_path.read_text(encoding="utf-8"))
    if not isinstance(manifest_data, dict):
        return
    pipeline = manifest_data.get("build_pipeline")
    if not isinstance(pipeline, dict):
        return
    pipeline["dev_rom"] = rom_rel
    built_rel = draft_config.get("build", "build_target", fallback="")
    fallback_patched = None
    if built_rel:
        try:
            resolved_built = checked_path(draft, built_rel).relative_to(draft).as_posix()
            if resolved_built != rom_rel:
                fallback_patched = resolved_built
        except ValueError:
            fallback_patched = None
    raw_patched = pipeline.get("patched_rom", "")
    if raw_patched:
        needs_rewrite = False
        try:
            resolved_patched = checked_path(draft, raw_patched)
            if resolved_patched == (draft / rom_rel).resolve():
                needs_rewrite = True
        except ValueError:
            needs_rewrite = True
        if needs_rewrite:
            if fallback_patched is None:
                out_dir = draft_config.get("files", "output_folder", fallback="output") or "output"
                try:
                    out_rel = checked_path(draft, out_dir).relative_to(draft).as_posix()
                except ValueError:
                    out_rel = "output"
                fallback_patched = (
                    f"{out_rel.rstrip('/')}/patched.sfc" if out_rel else "output/patched.sfc")
                if (draft / fallback_patched).resolve() == (draft / rom_rel).resolve():
                    fallback_patched = "output/proposal_patched.sfc"
            pipeline["patched_rom"] = fallback_patched
    manifest_path.write_text(json.dumps(manifest_data, indent=2) + "\n", encoding="utf-8")


def replace_fields(text, changes):
    """Keep all unrelated labels, comments, ordering and settings verbatim."""
    section = ""
    out = []
    for line in text.splitlines(keepends=True):
        stripped = line.strip()
        if stripped.startswith("[") and stripped.endswith("]"):
            section = stripped[1:-1]
        if "=" in line and not stripped.startswith(("#", ";")):
            key = line.split("=", 1)[0].strip()
            pair = (section, key)
            if pair in changes:
                line = f"{key}={changes[pair]}\n"
        out.append(line)
    return "".join(out)


def prepare(project, output, domain, target, proposal_id, entrance=None,
            references=(), context_note="", z3ed=None, regular_entrance=None,
            spawn_point=None):
    """`entrance` is the unified editor slot; prefer `regular_entrance` (CLI/ROM
    entrance ID, stored as slot 7 + ID) or `spawn_point` (0..6)."""
    project, output = project.resolve(), output.resolve()
    if project.suffix != ".yazeproj" or not (project / "project.yaze").is_file():
        raise ValueError("Use an existing self-contained .yazeproj directory")
    if output.exists() or output.is_relative_to(project) or project.is_relative_to(output):
        raise ValueError("Output must be a new directory outside the source bundle")
    if domain not in ("overworld", "dungeon"):
        raise ValueError("Domain must be overworld or dungeon")
    if not re.fullmatch(r"[A-Za-z0-9_.-]{1,100}", proposal_id):
        raise ValueError("Proposal ID must use 1..100 letters, digits, dots, underscores or hyphens")
    named = [value is not None for value in (entrance, regular_entrance, spawn_point)]
    if sum(named) > 1:
        raise ValueError("Choose one graphics entrance: regular ID, spawn point, or unified slot")
    if regular_entrance is not None:
        entrance = slot_from_regular_entrance(regular_entrance)
    elif spawn_point is not None:
        entrance = slot_from_spawn_point(spawn_point)
    elif entrance is not None and not 0 <= entrance < ENTRANCE_SLOT_COUNT:
        raise ValueError(f"Unified graphics entrance slot must be 0..{ENTRANCE_SLOT_COUNT - 1}")
    if domain == "dungeon" and entrance is None:
        raise ValueError("Dungeon proposals require an explicit graphics entrance "
                         "(regular ID, spawn point 0..6, or unified slot)")
    if domain == "overworld" and entrance is not None:
        raise ValueError("Overworld proposals cannot select dungeon graphics entrances")
    config = descriptor(checked_path(project, "project.yaze"))
    rom = checked_path(project, config.get("files", "rom_filename"))
    if not 0 <= target < (192 if domain == "overworld" else room_count(rom, z3ed)):
        raise ValueError("Target is outside the supported map/room range")
    files, directories, changes = snapshot_inputs(project, config, output)
    original = {relative: digest(source) for relative, source in files.items()}
    refs = [(p.resolve(), digest(p.resolve())) for p in references]
    output.mkdir(parents=True)
    draft = output / "Draft.yazeproj"
    for directory in sorted(directories):
        (draft / directory).mkdir(parents=True, exist_ok=True)
    for relative, source in files.items():
        dest = draft / relative
        dest.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(source, dest)
    if inventory(draft) != original:
        raise ValueError("Input changed during copy; incomplete draft retained")
    history = output / "inherited-history"
    history.mkdir()
    receipt = draft / "project.yaze.native-save.json"
    if receipt.exists():
        receipt.rename(history / receipt.name)
    # A copied build is not the output of this draft's future real Save/Build.
    built = config.get("build", "build_target", fallback="")
    if built:
        rel = within(project, built).relative_to(project)
        for inherited in (rel, rel.with_suffix(".build.json"), Path(str(rel) + ".build.json")):
            old = draft / inherited
            if old.is_file():
                dest = history / inherited
                dest.parent.mkdir(parents=True, exist_ok=True)
                old.rename(dest)
    text = (draft / "project.yaze").read_text()
    # Relocate only known path fields, not dialogue, labels or shell source.
    changes["workspace", "recent_files"] = ""
    changes["planning", "file"] = ""  # Do not write the live shared plan.
    changes["project", "name"] = f"{config.get('project', 'name', fallback='Project')} — {proposal_id} draft"
    (draft / "project.yaze").write_text(replace_fields(text, changes))
    rom_rel = rom.relative_to(project).as_posix()
    prepare_bundle_manifest(draft, history, rom_rel)
    sanitize_draft_hack_manifest(draft, rom_rel)
    validate_paths(draft, descriptor(draft / "project.yaze"))
    baseline_rom = output / "baseline.rom"
    shutil.copy2(draft / rom.relative_to(project), baseline_rom)
    baseline = inventory(draft)
    write_json(output / "baseline.json", baseline)
    # Retain editable source/graphics bytes, not just their hashes. Bundled
    # executables and old backups are immutable provenance, not edit baselines.
    captured = {}
    for relative, sha in baseline.items():
        if relative == rom_rel or Path(relative).parts[0] in ("tools", "backups"):
            continue
        dest = output / "baseline-files" / relative
        dest.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(draft / relative, dest)
        if digest(dest) != sha:
            raise ValueError(f"Baseline copy changed: {relative}")
        captured[relative] = sha
    write_json(output / "baseline-files.json", captured)
    unbound = []
    for index, (path, sha) in enumerate(refs):
        dest = output / "references" / f"{index:03d}-{path.name}"
        dest.parent.mkdir(exist_ok=True)
        shutil.copy2(path, dest)
        unbound.append({"path": str(dest.relative_to(output)), "sha256": sha,
                        "state": "unbound-reference-only"})
    final_files, final_directories, _ = snapshot_inputs(project, descriptor(project / "project.yaze"), output)
    if final_directories != directories or {name: digest(path) for name, path in final_files.items()} != original:
        raise ValueError("Source changed during preparation; incomplete draft retained")
    packet = {"schema": SCHEMA, "proposal_id": proposal_id, "domain": domain,
              "target": target, "graphics_entrance_slot": entrance,
              "graphics_entrance_id": regular_entrance,
              "graphics_spawn_point": spawn_point,
              "context_note": context_note,
              "original_project": str(project), "original_inventory": original,
              "draft_project": "Draft.yazeproj", "rom": str(rom.relative_to(project)),
              "baseline_inventory_sha256": digest(output / "baseline.json"),
              "baseline_files_inventory_sha256": digest(output / "baseline-files.json"),
              "baseline_rom_sha256": digest(baseline_rom), "references": unbound,
              "proof": "prepared-only; normal Save/reopen/Build/Run not performed",
              "delivery": "private; contains ROM and source; not a public package"}
    write_json(output / "proposal.json", packet)
    return packet


def load_packet(root):
    root = root.resolve()
    data = json.loads((root / "proposal.json").read_text())
    if data.get("schema") != SCHEMA:
        raise ValueError("Unsupported proposal schema")
    for name, field in (("baseline.json", "baseline_inventory_sha256"),
                        ("baseline-files.json", "baseline_files_inventory_sha256"),
                        ("baseline.rom", "baseline_rom_sha256")):
        if digest(root / name) != data[field]:
            raise ValueError(f"Proposal baseline changed: {name}")
    # Derive paths from the directory entries, never from untrusted keys.
    expected = json.loads((root / "baseline-files.json").read_text())
    if not isinstance(expected, dict):
        raise ValueError("Invalid proposal source baseline inventory")
    for relative, path in inventory_files(root / "baseline-files"):
        if relative in expected and digest(path) != expected.pop(relative):
            raise ValueError(f"Proposal source baseline changed: {relative}")
    if expected:
        raise ValueError(f"Proposal source baseline changed: {next(iter(expected))}")
    draft = within(root, data["draft_project"])
    rom = validate_paths(draft, descriptor(checked_path(draft, "project.yaze")))
    if checked_path(draft, data["rom"]) != rom:
        raise ValueError("Descriptor does not bind this proposal's draft ROM")
    return data, draft


def launch_plan(root, executable):
    data, draft = load_packet(root)
    flags = [str(executable.resolve()), f"--proposal={root.resolve()}",
             f"--rom_file={draft / 'project.yaze'}",
             f"--editor={data['domain'].title()}", "--startup_welcome=hide",
             "--startup_dashboard=hide", "--startup_sidebar=hide"]
    if data["domain"] == "dungeon":
        flags += [f"--room={data['target']}",
                  f"--graphics_entrance={data['graphics_entrance_slot']}",
                  "--open_panels=proposal.workbench"]
    else:
        flags += [f"--map={data['target']}", "--open_panels=proposal.workbench"]
    return {"argv": flags, "env": {"YAZE_APP_DATA_DIR": str(root.resolve() / "app-data")},
            "cwd": str(draft), "unbound_references": data["references"],
            "note": "Launch through the owned app/window host; no launch performed. "
                    "Reference images are not imported into the model. "
                    "Save normally before Build/Run."}


def byte_spans(before, after):
    """Coalesce contiguous byte changes; report offsets, never whole ROM data."""
    return stream_byte_spans(BytesIO(before), BytesIO(after))


def stream_byte_spans(before, after):
    """Skip identical pages in native bytes comparison, including on large drafts."""
    result, start, offset = [], None, 0
    while True:
        left, right = before.read(16384), after.read(16384)
        if left == right:
            if start is not None:
                result.append({"offset": start, "length": offset - start})
                start = None
            if not left:
                return result
        else:
            # None marks absent bytes on append/truncate. A run may continue
            # across several pages, or end on the very first unchanged byte.
            for index, (a, b) in enumerate(zip_longest(left, right), offset):
                if a != b:
                    if start is None:
                        start = index
                elif start is not None:
                    result.append({"offset": start, "length": index - start})
                    start = None
        offset += max(len(left), len(right))


def saved_feedback(root):
    """Surface feedback-*.json exports and the unsent note draft beside proposal.json."""
    root = root.resolve()
    saved = []
    for path in sorted(root.glob("feedback-*.json")):
        if path.is_symlink() or not path.is_file():
            continue
        entry = {"path": path.name, "sha256": digest(path)}
        try:
            report = json.loads(path.read_text())
        except (ValueError, OSError):
            entry["status"] = "unreadable"
        else:
            if not isinstance(report, dict) or report.get("schema") != FEEDBACK_SCHEMA:
                entry["status"] = "unrecognized"
            else:
                entry["status"] = "ok"
                for key in ("note", "edited_rom_sha256", "rom_changed_bytes"):
                    if key in report:
                        entry[key] = report[key]
                entry["changed_file_count"] = len(report.get("changed_files", []))
                entry["ephemeral_file_count"] = len(report.get("ephemeral_changed_files", []))
                entry["semantic_diff_status"] = (report.get("semantic_diff") or {}).get("status")
        saved.append(entry)
    draft_path = root / "note-draft.txt"
    note_draft = None
    if draft_path.is_symlink():
        note_draft = {"path": draft_path.name, "status": "refused-symlink"}
    elif draft_path.is_file():
        note_draft = {"path": draft_path.name, "status": "ok",
                      "text": draft_path.read_text(encoding="utf-8", errors="replace")}
    return saved, note_draft


def feedback(root, z3ed=None):
    data, draft = load_packet(root)
    before = json.loads((root / "baseline.json").read_text())
    after = inventory(draft)
    files, ephemeral = [], []
    for p in sorted(before.keys() | after.keys()):
        if before.get(p) == after.get(p):
            continue
        change = {"path": p, "before_sha256": before.get(p), "after_sha256": after.get(p)}
        (ephemeral if is_ephemeral_runtime_file(p) else files).append(change)
    saved, note_draft = saved_feedback(root)
    rom = within(draft, data["rom"])
    edited_hash = after.get(rom.relative_to(draft).as_posix())
    if edited_hash is None:
        # A case-only rename can leave the descriptor valid but change the
        # spelling returned by scandir. Require the same inventoried file.
        edited_hash = digest(rom)
        if not any(sha == edited_hash and rom.samefile(draft / name)
                   for name, sha in after.items()):
            raise ValueError("Draft ROM changed during feedback; retry after saving")
    spans = []
    if edited_hash != data["baseline_rom_sha256"]:
        with (root / "baseline.rom").open("rb") as base, rom.open("rb") as edited:
            spans = stream_byte_spans(base, edited)
    semantic = {"status": "rom_unchanged"}
    if spans:
        dungeon = data["domain"] == "dungeon"
        args = ["dungeon-room-diff" if dungeon else "overworld-map-diff",
                f"--rom={rom}", f"--baseline={root / 'baseline.rom'}",
                f"--{'room' if dungeon else 'map'}={data['target']:#x}"]
        if dungeon:
            # z3ed takes a regular entrance ID, not the unified editor slot;
            # an explicit spawn point has no regular ID, so z3ed uses each
            # ROM's default for the room.
            regular = regular_entrance_from_slot(data["graphics_entrance_slot"])
            if regular is not None:
                args.append(f"--graphics-entrance={regular:#x}")
        else:
            args.append("--include-children")
            if descriptor(draft / "project.yaze").getboolean(
                    "feature_flags", "experimental_page_tile16", fallback=False):
                args.append("--experimental-page-tile16")
        try:
            report = z3ed_json(args, z3ed)
            if not isinstance(report.get("rooms" if dungeon else "maps"), list):
                raise ValueError("z3ed returned an incomplete target comparison")
            if not dungeon and report.get("mode") != "area":
                raise ValueError("The companion z3ed does not support area comparisons")
            semantic = {"status": "compared", "report": report}
        except (ValueError, OSError) as error:
            semantic = {"status": "unavailable", "reason": str(error)}
    if digest(rom) != edited_hash:
        raise ValueError("Draft ROM changed during feedback; retry after saving")
    return {"schema": FEEDBACK_SCHEMA, "proposal_id": data["proposal_id"],
            "domain": data["domain"], "target": data["target"],
            "context_note": data.get("context_note", ""),
            "graphics_entrance_slot": data["graphics_entrance_slot"],
            "baseline_rom_sha256": data["baseline_rom_sha256"],
            "edited_rom_sha256": edited_hash,
            "changed_files": files, "ephemeral_changed_files": ephemeral,
            "saved_feedback": saved, "note_draft": note_draft,
            "rom_changed_spans": spans,
            "rom_changed_bytes": sum(s["length"] for s in spans),
            "unbound_references": data["references"],
            "semantic_diff": semantic,
            "adoption": "never automatic; review revised draft against preserved baseline"}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    sub = parser.add_subparsers(dest="command", required=True)
    prep = sub.add_parser("prepare")
    prep.add_argument("--project", type=Path, required=True)
    prep.add_argument("--out", type=Path, required=True)
    prep.add_argument("--domain", choices=("overworld", "dungeon"), required=True)
    prep.add_argument("--target", type=lambda x: int(x, 0), required=True)
    prep.add_argument("--proposal-id", required=True)
    entrance = prep.add_mutually_exclusive_group()
    entrance.add_argument("--graphics-entrance", type=lambda x: int(x, 0),
                          help="Regular entrance ID (0x00..0xFF, the z3ed/ROM numbering)")
    entrance.add_argument("--graphics-spawn", type=lambda x: int(x, 0),
                          help="Explicit spawn point 0..6")
    entrance.add_argument("--graphics-slot", type=lambda x: int(x, 0),
                          help="Unified editor slot (spawn points 0..6, then 7 + regular ID)")
    prep.add_argument("--z3ed", type=Path, help="Matching z3ed for expanded room metadata")
    prep.add_argument("--reference", type=Path, action="append", default=[])
    prep.add_argument("--context-note", default="")
    launch = sub.add_parser("launch-plan")
    launch.add_argument("packet", type=Path)
    launch.add_argument("--yaze", type=Path, required=True)
    export = sub.add_parser("feedback")
    export.add_argument("--z3ed", type=Path, help="Matching z3ed for saved target comparisons")
    export.add_argument("packet", type=Path)
    for command in (launch, export):
        command.add_argument("--out", type=Path)
    args = parser.parse_args()
    try:
        if args.command == "prepare":
            result = prepare(args.project, args.out, args.domain, args.target,
                             args.proposal_id, args.graphics_slot, args.reference,
                             args.context_note, args.z3ed, args.graphics_entrance,
                             args.graphics_spawn)
        elif args.command == "launch-plan":
            result = launch_plan(args.packet, args.yaze)
        else:
            result = feedback(args.packet, args.z3ed)
        if args.command != "prepare" and args.out:
            write_json(args.out, result)
        elif args.command == "prepare":
            print(json.dumps({key: result[key] for key in
                              ("proposal_id", "domain", "target", "proof")}, indent=2))
        else:
            print(json.dumps(result, indent=2))
    except (ValueError, OSError, configparser.Error, KeyError, subprocess.CalledProcessError) as error:
        parser.exit(2, f"proposal workbench: {error}\n")


if __name__ == "__main__":
    main()
