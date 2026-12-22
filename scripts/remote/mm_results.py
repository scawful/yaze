"""Check the job identity and each expected MM test executable's report."""

import json
from pathlib import Path
import re
import sys
import xml.etree.ElementTree as ET


def read_reports(folder, requested, mode, object_files=()):
    fields = {}
    for line in (folder / "summary.txt").read_text(encoding="utf-8-sig").splitlines():
        name, delim, value = line.partition("=")
        if delim and name in fields:
            raise ValueError(f"duplicate summary field {name}")
        if delim:
            fields[name] = value
    if fields.get("sha") != requested or fields.get("checked_head") != requested:
        raise ValueError("remote checkout differs from requested commit")
    if fields.get("mode") != mode:
        raise ValueError("remote mode differs from request")
    if object_files or fields.get("targets") == "selected-objects":
        if not object_files or fields.get("targets") != "selected-objects" or mode != "build":
            raise ValueError("object request differs from remote target")
        path = folder / "objects.json"
        if path.is_symlink() or not path.is_file():
            raise ValueError("missing object receipt")
        detail = json.loads(path.read_text(encoding="utf-8"))
        config = fields.get("config")
        if (not isinstance(detail, dict) or detail.get("sha") != requested
                or detail.get("files") != list(object_files)
                or not config or detail.get("config") != config):
            raise ValueError("object source, commit or configuration mismatch")
        outputs = detail.get("objects")
        if (not isinstance(outputs, list) or not outputs or any(
                not isinstance(p, str) or not p.endswith(".obj") or config not in Path(p).parts
                for p in outputs)):
            raise ValueError("invalid or empty object result")
        print(f"[mac] {len(outputs)} Windows objects checked, compile only")
    if "z3ed" in fields.get("targets", "").split():
        cli = fields.get("z3ed_commit", "")
        if len(cli) < 7 or not requested.startswith(cli):
            raise ValueError("z3ed was built for a different commit")
    expected = fields.get("reports", "").split(",") if fields.get("reports") else []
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
        sys.exit(main(Path(sys.argv[1]), sys.argv[2], sys.argv[3], sys.argv[4:]))
    except (ValueError, OSError, ET.ParseError) as exc:
        sys.exit(f"[mac] incomplete MM evidence: {exc}")
