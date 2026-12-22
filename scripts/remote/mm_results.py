"""Check the job identity and each expected MM test executable's report."""

import json
import os
from pathlib import Path
import re
import sys
import xml.etree.ElementTree as ET


def receipt_root(commit):
    if not re.fullmatch("[0-9a-f]{40}", commit):
        raise ValueError("invalid requested commit")
    state = Path(os.environ.get("XDG_STATE_HOME", ""))
    if not state.is_absolute():
        state = Path.home() / ".local" / "state"
    return state / "yaze" / "remote-mm" / commit


def read_summary(folder):
    summary = folder / "summary.txt"
    if summary.is_symlink() or not summary.is_file():
        raise ValueError("missing summary")
    fields = {}
    for line in summary.read_text(encoding="utf-8-sig").splitlines():
        name, delim, value = line.partition("=")
        if delim and name in fields:
            raise ValueError(f"duplicate summary field {name}")
        if delim:
            fields[name] = value
    return fields


def object_result(folder, requested, config):
    path = folder / "objects.json"
    if path.is_symlink() or not path.is_file():
        raise ValueError("missing object receipt")
    detail = json.loads(path.read_text(encoding="utf-8"))
    if (not isinstance(detail, dict) or detail.get("sha") != requested
            or not config or detail.get("config") != config):
        raise ValueError("object commit or configuration mismatch")
    files = detail.get("files")
    if not isinstance(files, list) or not files or not all(isinstance(f, str) for f in files):
        raise ValueError("invalid object source list")
    outputs = detail.get("objects")
    if (not isinstance(outputs, list) or not outputs or any(
            not isinstance(p, str) or not p.endswith(".obj") or config not in Path(p).parts
            for p in outputs)):
        raise ValueError("invalid or empty object result")
    return files, len(outputs)


def read_reports(folder, requested, mode, object_files=(), *, legacy=False):
    fields = read_summary(folder)
    # The original flat checkout reports predate checked_head and reports.
    legacy = legacy and "checked_head" not in fields and "reports" not in fields
    if fields.get("sha") != requested or (not legacy and fields.get("checked_head") != requested):
        raise ValueError("remote checkout differs from requested commit")
    if fields.get("mode") != mode:
        raise ValueError("remote mode differs from request")
    if object_files or fields.get("targets") == "selected-objects":
        if not object_files or fields.get("targets") != "selected-objects" or mode != "build":
            raise ValueError("object request differs from remote target")
        files, count = object_result(folder, requested, fields.get("config"))
        if files != list(object_files):
            raise ValueError("object sources differ from request")
        print(f"[mac] {count} Windows objects checked, compile only")
    if "z3ed" in fields.get("targets", "").split():
        cli = fields.get("z3ed_commit", "")
        if len(cli) < 7 or not requested.startswith(cli):
            raise ValueError("z3ed was built for a different commit")
    expected = fields.get("reports", "").split(",") if fields.get("reports") else []
    if legacy:
        expected = ["junit.xml"]
    allowed = {"junit.xml", "junit-yaze_test_core.xml", "junit-yaze_test_cli.xml",
               "junit-yaze_test_unit.xml"}
    if (set(expected) - allowed or len(set(expected)) != len(expected)
            or set(expected) != {f.name for f in folder.glob("junit*.xml")}):
        raise ValueError("missing, duplicate or unexpected test report")
    if (mode == "build" and expected) or (mode != "build" and "junit.xml" not in expected):
        raise ValueError("reports do not match requested test mode")
    passed = skipped = 0
    failures = []
    for name in expected:
        report = folder / name
        if report.is_symlink() or not report.is_file():
            raise ValueError(f"expected a regular file for {name}")
        root = ET.parse(report).getroot()
        cases = list(root.iter("testcase"))
        if root.tag not in ("testsuites", "testsuite") or not cases:
            raise ValueError(f"no test cases in {name}")
        if "tests" in root.attrib and int(root.attrib["tests"]) != len(cases):
            raise ValueError(f"incomplete report {name}")
        if any(int(root.get(k, "0")) for k in ("failures", "errors")) and not any(
            failed(case) for case in cases
        ):
            raise ValueError(f"unaccounted failures in {name}")
        for case in cases:
            if failed(case):
                suite, test = case.get("classname", ""), case.get("name", "")
                full = test if not suite or test.startswith(suite) else f"{suite}.{test}"
                failures.append(f"{full} ({name})")
            elif (case.find("skipped") is not None or case.get("status") in
                  ("notrun", "disabled", "skipped") or case.get("result") == "skipped"):
                skipped += 1
            else:
                passed += 1
    return passed, failures, skipped, fields.get("exit")


def failed(case):
    return (case.find("failure") is not None or case.find("error") is not None
            or case.get("status") in ("fail", "failed", "error"))


def matching_results(commit, checkout, *, proof=False):
    """List local evidence or find an executed test for this exact revision."""
    shared = receipt_root(commit)
    local = checkout / "build" / "remote-mm"
    found = False
    for base, pattern in ((shared, "*/summary.txt"), (local, "*/*/summary.txt"),
                          (local, "*/summary.txt")):
        for summary in sorted(base.glob(pattern), reverse=True):
            folder = summary.parent
            if base.is_symlink() or any(p.is_symlink() for p in (folder, folder.parent)):
                continue
            try:
                fields = read_summary(folder)
                if fields.get("sha") != commit:
                    continue
                mode = fields.get("mode")
                if mode not in ("filter", "stable", "unit", "build"):
                    continue
                if proof and mode == "build":
                    continue
                found = True
                target = fields.get("filter") or fields.get("targets") or mode
                timing = " · ".join(
                    f"{fields[key]}s {label}" for key, label in (
                        ("lock_wait_s", "queued"), ("configure_s", "configuring"),
                        ("build_s", "building"), ("test_s", "testing"))
                    if key in fields and (key != "test_s" or mode != "build"))
                location = f"{timing} · {folder}" if timing else str(folder)
                if base == shared and fields.get("exit") == "0":
                    seal = folder / ".verified"
                    if (seal.is_symlink() or not seal.is_file()
                            or seal.read_text().strip() != commit):
                        if not proof:
                            print(f"Unverified · {target} · {location}")
                        continue
                if mode == "build":
                    ok = fields.get("exit") == "0"
                    label = "Built" if ok else "Build failed"
                    if target == "selected-objects" and ok:
                        files, count = object_result(folder, commit, fields.get("config"))
                        label = f"Compiled {count} {'object' if count == 1 else 'objects'}"
                        target = ", ".join(files)
                    print(f"{label} · {target} · {location}")
                    continue
                passed, failures, skipped, code = read_reports(
                    folder, commit, mode, legacy=base == local and folder.parent == local)
                ok = code == "0" and passed > 0 and not failures
                if proof and not ok:
                    continue
                status = "" if ok else "Failed or no tests · "
                print(f"{status}{passed} passed, {len(failures)} failed, "
                      f"{skipped} skipped · {target} · {location}")
                if proof:
                    return 0
            except (OSError, ValueError, ET.ParseError) as exc:
                if not proof:
                    print(f"Incomplete · {exc} · {folder}")
    if not found and not proof:
        print(f"No local MM reports for {commit}")
    return 1 if proof else 0


def main(folder, commit, mode, object_files=()):
    if not re.fullmatch("[0-9a-f]{40}", commit):
        raise ValueError("invalid requested commit")
    passed, failures, skipped, code = read_reports(folder, commit, mode, object_files)
    total = passed + len(failures) + skipped
    if mode != "build":
        print(f"[mac] tests: {passed} passed, {len(failures)} failed, {skipped} skipped (of {total})")
        for failure in failures[:40]:
            print(f"[mac]   FAILED {failure}")
        if skipped * 4 > total:
            print("[mac] WARNING: more than a quarter skipped, see test.log")
        if failures or not passed:
            return 1
    return 0 if code == "0" else 1


if __name__ == "__main__":
    try:
        if len(sys.argv) == 3 and sys.argv[1] == "--directory":
            print(receipt_root(sys.argv[2]))
            sys.exit(0)
        if len(sys.argv) == 4 and sys.argv[1] in ("--results", "--proof"):
            sys.exit(matching_results(sys.argv[2], Path(sys.argv[3]),
                                      proof=sys.argv[1] == "--proof"))
        sys.exit(main(Path(sys.argv[1]), sys.argv[2], sys.argv[3], sys.argv[4:]))
    except (ValueError, OSError, ET.ParseError) as exc:
        sys.exit(f"[mac] incomplete MM evidence: {exc}")
