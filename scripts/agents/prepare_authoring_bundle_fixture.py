#!/usr/bin/env python3
"""Prepare pinned authoring fixtures without launching a native app."""

import argparse
import configparser
import hashlib
import io
import json
import os
from pathlib import Path, PurePosixPath
import plistlib
import re
import shlex
import shutil
import stat
import subprocess
import sys
import tarfile


def sha256(path):
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        for chunk in iter(lambda: stream.read(65536), b""):
            digest.update(chunk)
    return digest.hexdigest()


def root_path(path):
    path = Path(path).absolute()
    if path.resolve() != path or not path.is_dir():
        raise ValueError("bundle must be a canonical directory without symlinks")
    return path


def outside(path, root):
    path = Path(path).absolute()
    if path.resolve() != path or path == root or root in path.parents:
        raise ValueError("output must be canonical and outside the source bundle")
    return path


def inventory_tree(bundle, *, private=False):
    bundle = root_path(bundle)
    files, directories = {}, []
    for current, dirs, names in os.walk(bundle, followlinks=False):
        for name in sorted(dirs + names):
            path = Path(current) / name
            info = path.lstat()
            relative = path.relative_to(bundle).as_posix()
            if stat.S_ISDIR(info.st_mode):
                directories.append(relative)
            elif stat.S_ISREG(info.st_mode):
                if private and info.st_nlink != 1:
                    raise ValueError("staged file aliases another path: " + relative)
                files[relative] = {"sha256": sha256(path), "bytes": info.st_size,
                                   "mode": stat.S_IMODE(info.st_mode)}
            else:
                raise ValueError("unsupported symlink or special file: " + relative)
    return files, directories


def bundle_tree_sha256(bundle):
    files, directories = inventory_tree(bundle, private=True)
    manifest = {"files": files, "directories": sorted(directories)}
    return hashlib.sha256(json.dumps(manifest, sort_keys=True).encode("utf-8")).hexdigest()


def inventory(bundle):
    bundle = root_path(bundle)
    files, directories = inventory_tree(bundle)
    for required in ("project.yaze", "rom", "manifest.json"):
        if required not in files:
            raise ValueError("missing bundle file: " + required)
    parser = configparser.ConfigParser(interpolation=None, strict=False)
    parser.read(bundle / "project.yaze")
    for key, value in parser.items("files"):
        if not value:
            continue
        relative = PurePosixPath(value)
        if relative.is_absolute() or ".." in relative.parts or "\\" in value:
            raise ValueError("nonportable project path: files." + key)
        if not (bundle / value).exists():
            raise ValueError("missing project resource: files." + key)
    return {"schema_version": 1, "bundle": str(bundle),
            "files": dict(sorted(files.items())),
            "directories": sorted(directories)}


def write_new(path, value):
    path.parent.mkdir(parents=True, exist_ok=True)
    with path.open("x", encoding="utf-8") as stream:
        json.dump(value, stream, indent=2, sort_keys=True)
        stream.write("\n")


def prepare(bundle, inventory_path, expected_hash, destination, receipt):
    bundle = root_path(bundle)
    destination = outside(destination, bundle)
    receipt = outside(receipt, bundle)
    if destination in bundle.parents or destination == receipt or destination in receipt.parents:
        raise ValueError("copy and receipt must be separate from source and each other")
    if destination.exists() or receipt.exists():
        raise ValueError("destination and receipt must not exist")
    raw = Path(inventory_path).read_bytes()
    if len(expected_hash) != 64 or hashlib.sha256(raw).hexdigest() != expected_hash:
        raise ValueError("reviewed inventory SHA-256 mismatch")
    expected = json.loads(raw)
    if inventory(bundle) != expected:
        raise ValueError("source bundle changed since inventory")
    shutil.copytree(bundle, destination, copy_function=shutil.copy2)
    copied = inventory(destination)
    copied["bundle"] = str(bundle)
    if copied != expected or inventory(bundle) != expected:
        raise ValueError("copy/source readback mismatch; retain copy for diagnosis")
    for relative in expected["files"]:
        if os.path.samefile(bundle / relative, destination / relative):
            raise ValueError("copy aliases original file: " + relative)
    result = {"schema_version": 1, "status": "FIXTURE_PREPARED",
              "acceptance": "UNRUN", "native_launched": False,
              "source_bundle": str(bundle), "destination": str(destination),
              "inventory_sha256": expected_hash,
              "files": len(expected["files"]),
              "bytes": sum(row["bytes"] for row in expected["files"].values()),
              "next": "Review/admit normal GUI replay on this intact copy."}
    write_new(receipt, result)
    return result


SAVE_PROFILE = "save-receipt"
HACK_MANIFEST = "source-native/Roms/hack_manifest.json"
PRODUCER_FILE = "transfer/producer-identity.json"
PRODUCER_SOURCES = (
    "src/app/editor/editor_manager_project_io.cc",
    "src/app/editor/editor_manager.cc",
    "src/core/native_save_receipt.cc",
    "src/app/testing/test_manager.h",
)
ORACLE_BUILD = (
    'python3 "$YAZE_PROJECT_CODE_FOLDER/Scripts/Build/authoring_bundle_build.py" '
    '--project "$YAZE_PROJECT_FILE"'
)


def canonical_file(path):
    path = Path(path).absolute()
    if path.resolve() != path or not path.is_file():
        raise ValueError(f"expected a canonical regular file: {path}")
    return path


def file_row(path):
    info = path.stat()
    return {"sha256": sha256(path), "bytes": info.st_size,
            "mode": stat.S_IMODE(info.st_mode)}


def rom_sha1(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha1").hexdigest()


def save_receipt_inventory(bundle, base_rom):
    bundle = root_path(bundle)
    base_rom = canonical_file(base_rom)
    if bundle.suffix != ".yazeproj":
        raise ValueError("Save receipt profile requires a .yazeproj template")
    size = base_rom.stat().st_size
    if not size or size % 0x8000:
        raise ValueError("Save receipt profile requires a nonempty unheadered base ROM")
    files = {name: file_row(canonical_file(bundle / name))
             for name in ("project.yaze", "manifest.json", HACK_MANIFEST)}
    manifest = json.loads((bundle / "manifest.json").read_text(encoding="utf-8"))
    if manifest.get("romChecksum") != rom_sha1(base_rom):
        raise ValueError("template manifest checksum differs from the base ROM")
    directories = ["source-native", "source-native/Roms"]
    for name in ("assets", "project"):
        tree_files, tree_dirs = inventory_tree(bundle / name)
        directories.extend([name, *(f"{name}/{item}" for item in tree_dirs)])
        for relative, row in tree_files.items():
            if relative.endswith(".lock"):
                continue
            parts = PurePosixPath(relative).parts
            if (any(part in (".workspace", "backups", "SaveStates") for part in parts)
                    or relative.lower().endswith((".sfc", ".smc", ".native-save.json",
                                                  ".build.json"))):
                raise ValueError(f"generated artifact inside template resources: {name}/{relative}")
            files[f"{name}/{relative}"] = row
    return {"schema_version": 1, "profile": SAVE_PROFILE, "bundle": str(bundle),
            "base_rom": {"path": str(base_rom), "sha256": sha256(base_rom)},
            "files": dict(sorted(files.items())), "directories": sorted(directories)}


def portable_build_script(script):
    words = shlex.split(script)
    prefix = shlex.split(ORACLE_BUILD)
    remaining = words[len(prefix):]
    if words[:len(prefix)] != prefix or len(remaining) % 2:
        raise ValueError("expected the portable Oracle Build Project command")
    seen = set()
    for option, features in zip(remaining[::2], remaining[1::2]):
        if (option not in ("--enable", "--disable") or option in seen
                or not re.fullmatch(r"[a-z0-9_]+(?:,[a-z0-9_]+)*", features)):
            raise ValueError("only safe Oracle --enable/--disable feature lists are supported")
        seen.add(option)
    return " ".join([ORACLE_BUILD, *remaining])


def local_resource(root, value):
    path = PurePosixPath(value)
    if path.is_absolute() or ".." in path.parts or "\\" in value:
        raise ValueError(f"nonportable fixture path: {value}")
    result = root / value
    if result.resolve() != result or not result.exists():
        raise ValueError(f"missing or redirected fixture resource: {value}")
    return result


def configure_save_receipt(project, sha1):
    config = configparser.ConfigParser(interpolation=None)
    config.optionxform = str
    with project.open(encoding="utf-8") as stream:
        config.read_file(stream)
    if config.defaults() or any(
        "\n" in value for section in config.sections() for value in config[section].values()
    ):
        raise ValueError("fixture descriptors require single-line values without defaults")
    name = config["project"]["name"]
    if "[Build Run acceptance]" not in name:
        config["project"]["name"] = name + " [Build Run acceptance]"
    root = project.parent
    files = config["files"]
    for key in ("lyra_terrain_file", "lyra_build_request_file", "additional_roms"):
        if files.get(key):
            raise ValueError(f"save-receipt profile does not support files.{key}")
    files.update(rom_filename="editing.sfc", rom_backup_folder="backups",
                 code_folder="source-native", output_folder="source-native/Roms",
                 assets_folder="project", patches_folder="project",
                 hack_manifest_file=HACK_MANIFEST, native_save_producer_file=PRODUCER_FILE,
                 native_save_transfer_proof_file="")
    for key, value in files.items():
        if value:
            local_resource(root, value)
    config["rom"].update(role="dev", expected_hash=sha1, write_policy="block",
                         adopt_hash_on_open="true", editor_lock_file=".workspace/editor.lock",
                         editor_control="false")
    workspace = config["workspace"]
    workspace.update(app_data_folder=".workspace/yaze", proposal_folder=".workspace/proposals",
                     sandbox_folder=".workspace/sandboxes", autosave_enabled="false", recent_files="")
    if config.has_section("planning"):
        for key in ("queue_file", "locks_file", "review_boards_dir", "proposals_dir",
                    "checkpoints_file", "expectations_file"):
            config["planning"].pop(key, None)
    config.remove_section("atlas")
    if config.get("graphics_sheets", "custom_gfx_manifest", fallback=""):
        raise ValueError("save-receipt profile does not support a custom graphics manifest")
    for section, key, directory in (
        ("planning", "file", root), ("graphics_sheets", "source_spec", root / "source-native"),
        ("agent_settings", "custom_system_prompt", root),
        ("agent_settings", "builder_blueprint_path", root),
    ):
        if value := config.get(section, key, fallback=""):
            local_resource(directory, value)
    if config.has_section("sprite_assets") and list(config["sprite_assets"]):
        raise ValueError("save-receipt profile requires an empty sprite_assets section")
    if config.has_section("custom_objects"):
        objects = local_resource(root, files["custom_objects_folder"])
        for value in config["custom_objects"].values():
            for entry in value.split(","):
                if entry := entry.strip():
                    local_resource(objects, entry)
    build = config["build"]
    target = build["build_target"]
    if not re.fullmatch(r"source-native/Roms/oos[0-9]+x\.sfc", target):
        raise ValueError("expected an Oracle Build target under source-native/Roms")
    build.update(build_script=portable_build_script(build["build_script"]), run_script="",
                 output_folder="source-native/Roms", git_repository="source-native",
                 asm_entry_point="source-native/Oracle_main.asm", asm_sources="",
                 track_changes="false", build_configurations="", last_build_hash="", build_number="0")
    with project.open("w", encoding="utf-8") as stream:
        config.write(stream, space_around_delimiters=False)
    return root / target


def git_bytes(checkout, *arguments):
    return subprocess.check_output(["git", "-C", str(checkout), *arguments],
                                   env={**os.environ, "GIT_OPTIONAL_LOCKS": "0"})


def verified_commit(checkout, sha):
    if not re.fullmatch(r"[0-9a-f]{40}", sha):
        raise ValueError("expected a full Git commit ID")
    checkout = root_path(checkout)
    if git_bytes(checkout, "rev-parse", "--verify", f"{sha}^{{commit}}").decode().strip() != sha:
        raise ValueError(f"Git commit differs from the requested pin: {sha}")
    return checkout


def pinned_executable(path, digest):
    path = canonical_file(path)
    if not os.access(path, os.X_OK) or sha256(path) != digest:
        raise ValueError(f"executable or SHA-256 mismatch: {path}")
    return {"path": str(path), "sha256": digest}


def stage_fixture_app(app, work, expected_hash):
    info_file = canonical_file(app / "Contents/Info.plist")
    info = plistlib.loads(info_file.read_bytes())
    original_name = info["CFBundleExecutable"]
    if not re.fullmatch(r"[A-Za-z0-9_.-]+", original_name) or original_name in (".", ".."):
        raise ValueError("unsupported CFBundleExecutable")
    source = app / "Contents/MacOS" / original_name
    pinned_executable(source, expected_hash)
    suffix = hashlib.sha256(os.fsencode(work)).hexdigest()[:12]
    name = f"YazeSaveReceipt-{suffix}"
    bundle_id = f"org.yaze.save-receipt.{suffix}"
    staged_app = work / f"{name}.app"
    subprocess.run(["/usr/bin/ditto", str(app), str(staged_app)], check=True)
    original = staged_app / "Contents/MacOS" / original_name
    pinned_executable(original, expected_hash)
    editor = original.with_name(name)
    original.rename(editor)
    info.update(CFBundleExecutable=name, CFBundleIdentifier=bundle_id,
                CFBundleName=name, CFBundleDisplayName=name)
    (staged_app / "Contents/Info.plist").write_bytes(plistlib.dumps(info))
    subprocess.run(["/usr/bin/codesign", "--force", "--deep", "--sign", "-", str(staged_app)],
                   check=True)
    subprocess.run(["/usr/bin/codesign", "--verify", "--deep", "--strict", str(staged_app)],
                   check=True)
    return {"editor": {"path": str(editor), "sha256": sha256(editor)},
            "app_bundle": str(staged_app), "app_name": name, "app_bundle_id": bundle_id}


def prepare_save_receipt(args):
    if sys.platform != "darwin":
        raise ValueError("the native Save receipt profile requires macOS")
    inventory_path = canonical_file(args.inventory)
    raw = inventory_path.read_bytes()
    if hashlib.sha256(raw).hexdigest() != args.inventory_sha256:
        raise ValueError("reviewed inventory SHA-256 mismatch")
    expected = json.loads(raw)
    bundle = root_path(expected["bundle"])
    base_rom = canonical_file(expected["base_rom"]["path"])
    if save_receipt_inventory(bundle, base_rom) != expected:
        raise ValueError("Save receipt source changed since inventory")
    oracle = verified_commit(args.oracle_checkout, args.oracle_commit)
    yaze = verified_commit(args.yaze_checkout, args.editor_commit)
    app = root_path(args.app)
    if app.suffix != ".app":
        raise ValueError("expected a Yaze .app bundle")
    verifier = pinned_executable(args.cli, args.cli_sha256)
    asar = pinned_executable(args.asar, args.asar_sha256)
    work = Path(args.work_dir).absolute()
    protected = (bundle, oracle, yaze, app, base_rom, inventory_path,
                 Path(verifier["path"]), Path(asar["path"]))
    for source in protected:
        outside(work, source)
        if work in source.parents:
            raise ValueError("fixture cannot enclose a protected input")
    if work.exists():
        raise ValueError("fixture work directory must be new")
    scenario = {key: getattr(args, key) for key in ("map_id", "x", "y", "original_tile", "brush_id")}
    for key, limit in (("map_id", 0xbf), ("x", 31), ("y", 31),
                       ("original_tile", 0xfff), ("brush_id", 0xfff)):
        if not 0 <= scenario[key] <= limit:
            raise ValueError(f"invalid Save receipt scenario {key}")
    if scenario["original_tile"] == scenario["brush_id"]:
        raise ValueError("Save receipt scenario must change the selected tile")

    work.mkdir()
    destination = work / "Acceptance.yazeproj"
    destination.mkdir()
    source = destination / "source-native"
    source.mkdir()
    with tarfile.open(fileobj=io.BytesIO(git_bytes(oracle, "archive", args.oracle_commit))) as archive:
        if any(not (member.isfile() or member.isdir()) for member in archive.getmembers()):
            raise ValueError("Oracle archive must contain only files and directories")
        archive.extractall(source, filter="data")
    for name in expected["directories"]:
        (destination / name).mkdir(parents=True, exist_ok=True)
    for name, row in expected["files"].items():
        target = destination / name
        target.parent.mkdir(parents=True, exist_ok=True)
        if target.exists():
            raise ValueError(f"template input collides with the Oracle archive: {name}")
        shutil.copy2(bundle / name, target)
        if file_row(target) != row or target.samefile(bundle / name):
            raise ValueError(f"template copy/readback mismatch: {name}")
    rom = destination / "editing.sfc"
    shutil.copy2(base_rom, rom)
    sha1 = rom_sha1(rom)
    if sha256(rom) != expected["base_rom"]["sha256"] or rom.samefile(base_rom):
        raise ValueError("base ROM copy/readback mismatch")
    (destination / "backups").mkdir()
    (source / "Roms/SaveStates").mkdir(exist_ok=True)
    staged = stage_fixture_app(app, work, args.editor_sha256)
    producer = destination / PRODUCER_FILE
    bindings = []
    for name in PRODUCER_SOURCES:
        target = producer.parent / "producer-source" / name
        target.parent.mkdir(parents=True, exist_ok=True)
        target.write_bytes(git_bytes(yaze, "show", f"{args.editor_commit}:{name}"))
        bindings.append({"path": str(target), "sha256": sha256(target)})
    write_new(producer, {"kind": "yaze.native_save_producer_identity.v1",
                         "source_head": args.editor_commit, "editor": staged["editor"],
                         "verifier": verifier, "source_bindings": bindings})
    project = destination / "project.yaze"
    manifest = destination / "manifest.json"
    output = configure_save_receipt(project, sha1)
    if output.exists():
        raise ValueError("fixture already contains a Build output")
    lease = canonical_file(source / "Scripts/Agents/heavy_lock.py")
    if save_receipt_inventory(bundle, base_rom) != expected:
        raise ValueError("source changed during fixture staging")
    result = {
        "schema_version": 1, "profile": SAVE_PROFILE, "status": "FIXTURE_PREPARED",
        "acceptance": "UNRUN", "native_launched": False, **staged,
        "work_dir": str(work), "destination": str(destination), "project": str(project),
        "rom": str(rom), "manifest": str(manifest), "producer": str(producer), "output": str(output),
        "verifier": verifier, "asar": asar, "lease_helper": {"path": str(lease), "sha256": sha256(lease)},
        "editor_commit": args.editor_commit, "oracle_commit": args.oracle_commit,
        "rom_sha256": sha256(rom), "rom_sha1": sha1, "descriptor_sha256": sha256(project),
        "manifest_sha256": sha256(manifest), "producer_record_sha256": sha256(producer),
        "staged_tree_sha256": bundle_tree_sha256(destination),
        "adopt_hash_on_open": True, "write_policy": "block", "scenario": scenario,
        "source_guard": [expected["base_rom"], *(
            {"path": str(bundle / name), "sha256": row["sha256"]}
            for name, row in expected["files"].items())],
    }
    receipt = work / "fixture.json"
    write_new(receipt, result)
    return {"receipt": str(receipt), "sha256": sha256(receipt), "acceptance": "UNRUN"}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="command", required=True)
    capture = commands.add_parser("inventory")
    capture.add_argument("--bundle", required=True)
    capture.add_argument("--output", required=True)
    copy = commands.add_parser("prepare")
    for option in ("bundle", "inventory", "inventory-sha256", "destination", "receipt"):
        copy.add_argument("--" + option, required=True)
    capture_save = commands.add_parser("save-receipt-inventory")
    for option in ("bundle", "base-rom", "output"):
        capture_save.add_argument("--" + option, required=True)
    save = commands.add_parser("prepare-save-receipt")
    for option in ("inventory", "inventory-sha256", "work-dir", "oracle-checkout", "oracle-commit",
                   "yaze-checkout", "editor-commit", "app", "editor-sha256", "cli", "cli-sha256",
                   "asar", "asar-sha256"):
        save.add_argument("--" + option, required=True)
    for option in ("map-id", "x", "y", "original-tile", "brush-id"):
        save.add_argument("--" + option, required=True, type=lambda value: int(value, 0))
    args = parser.parse_args()
    try:
        if args.command == "inventory":
            bundle = root_path(args.bundle)
            output = outside(args.output, bundle)
            write_new(output, inventory(bundle))
            print(json.dumps({"inventory": str(output), "sha256": sha256(output)}))
        elif args.command == "prepare":
            print(json.dumps(prepare(args.bundle, args.inventory,
                                     args.inventory_sha256, args.destination,
                                     args.receipt)))
        elif args.command == "save-receipt-inventory":
            bundle = root_path(args.bundle)
            output = outside(args.output, bundle)
            write_new(output, save_receipt_inventory(bundle, args.base_rom))
            print(json.dumps({"inventory": str(output), "sha256": sha256(output)}))
        else:
            print(json.dumps(prepare_save_receipt(args)))
    except (ValueError, KeyError, OSError, configparser.Error, subprocess.CalledProcessError,
            tarfile.TarError, plistlib.InvalidFileException) as error:
        parser.exit(1, "error: " + str(error) + "\n")


if __name__ == "__main__":
    main()
