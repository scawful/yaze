"""Unit and integration tests for scripts/agents/ui-ux-lint.py and pre-commit.sh.

Run: python3 -m unittest scripts/agents/tests/test_ui_ux_lint.py
"""

from __future__ import annotations

import importlib.util
import io
import json
import subprocess
import sys
import tempfile
import unittest
from contextlib import redirect_stdout
from pathlib import Path

AGENTS_DIR = Path(__file__).resolve().parents[1]
SCRIPTS_DIR = AGENTS_DIR.parent
REPO_ROOT = SCRIPTS_DIR.parent
LINT_SCRIPT = AGENTS_DIR / "ui-ux-lint.py"
PRE_COMMIT_SCRIPT = SCRIPTS_DIR / "pre-commit.sh"


def _load_linter():
    spec = importlib.util.spec_from_file_location("ui_ux_lint", LINT_SCRIPT)
    module = importlib.util.module_from_spec(spec)
    sys.modules["ui_ux_lint"] = module
    spec.loader.exec_module(module)
    return module


lint = _load_linter()


def _write(root: Path, rel_path: str, content: str) -> Path:
    target = root / rel_path
    target.parent.mkdir(parents=True, exist_ok=True)
    target.write_text(content, encoding="utf-8")
    return target


def _git(cwd: Path, *args: str, check: bool = True) -> subprocess.CompletedProcess[str]:
    proc = subprocess.run(
        ["git", *args],
        cwd=cwd,
        capture_output=True,
        text=True,
        check=False,
    )
    if check and proc.returncode != 0:
        raise AssertionError(
            f"git {' '.join(args)} failed ({proc.returncode}): {proc.stderr}"
        )
    return proc


def _init_repo(root: Path) -> None:
    _git(root, "init")
    _git(root, "config", "user.email", "test@example.com")
    _git(root, "config", "user.name", "Test User")


def _run_cli(args: list[str], cwd: Path | None = None) -> tuple[int, str, str]:
    proc = subprocess.run(
        [sys.executable, str(LINT_SCRIPT), *args],
        cwd=cwd or REPO_ROOT,
        capture_output=True,
        text=True,
        check=False,
    )
    return proc.returncode, proc.stdout, proc.stderr


class TestOverflow(unittest.TestCase):
    def test_control_labels_and_icon_aliases(self):
        masks = lint.build_source_masks(
            'const char* action = ICON_MD_MORE_HORIZ "##menu";\n'
            'ImGui::Button(\n  "...##tools");\n'
            'gui::ToolButton("…");\nImGui::Button("Customize");\n'
            'ImGui::BeginMenu("More");\nImGui::MenuItem("Open...");\n'
            'ImGui::TextDisabled("Loading…");\n// ICON_MD_MORE_VERT\n'
            'ImGui::Button("Edit###tile");\n')
        findings = lint.check_overflow_buttons("toolbar.cc", masks, None)
        self.assertEqual([v.line for v in findings], [1, 3, 4, 5, 6])
        self.assertEqual(lint.check_overflow_buttons("toolbar.cc", masks, {7}), [])


class TestRule1ClippedIconButtons(unittest.TestCase):
    def test_flags_single_icon_variants(self):
        code = "\n".join(
            [
                "void Draw() {",
                "  if (ImGui::SmallButton(ICON_MD_DELETE)) {}",
                '  if (ImGui::SmallButton(ICON_MD_CONTENT_COPY "##copy_id")) {}',
                '  if (ImGui::SmallButton(ICON_MD_ADD "###add_btn")) {}',
                '  if (ImGui::SmallButton(ICON_MD_REFRESH "   ##id")) {}',
                "  if (ImGui::SmallButton(",
                "          ICON_MD_CLOSE",
                '          "##multiline")) {}',
                "  if (ImGui::SmallButton(open ? ICON_MD_EXPAND_MORE",
                "                               : ICON_MD_CHEVRON_RIGHT)) {}",
                '  if (ImGui::SmallButton(absl::StrFormat("%s##row_%d", ICON_MD_DELETE, 1).c_str())) {}',
                '  if (ImGui::SmallButton(absl::StrCat(ICON_MD_STOP, "##stop").c_str())) {}',
                "}",
            ]
        )
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            rel = "src/app/editor/dungeon/foo.cc"
            _write(root, rel, code)
            violations = lint.lint_targets(root, {rel: (code, None)})
            lines = [v.line for v in violations]
            self.assertEqual([2, 3, 4, 5, 6, 9, 11, 12], lines)
            for v in violations:
                self.assertEqual(lint.RULE_CLIPPED_ICON, v.rule)
                self.assertIn("gui::CenteredIconButton", v.remediation)
                self.assertIn("gui::SmallIconButton", v.remediation)

    def test_allows_labeled_icons_and_centered_helpers(self):
        code = "\n".join(
            [
                "void Draw() {",
                '  if (ImGui::SmallButton(ICON_MD_CANCEL " Cancel")) {}',
                '  if (ImGui::SmallButton(ICON_MD_ADD " New##NewBtn")) {}',
                "  if (ImGui::SmallButton(ICON_MD_OPEN_IN_NEW",
                '                         " View Full History##history")) {}',
                '  if (ImGui::SmallButton(absl::StrFormat("%s %s###copy", ICON_MD_CONTENT_COPY, tr("Copy")).c_str())) {}',
                '  if (ImGui::SmallButton(absl::StrCat(ICON_MD_CLOSE " ", tr("Done##d")).c_str())) {}',
                '  if (ImGui::SmallButton("Plain Text")) {}',
                '  if (gui::CenteredIconButton(ICON_MD_DELETE "##ok", 24.0f)) {}',
                '  if (gui::SmallIconButton(ICON_MD_EDIT "##ok2")) {}',
                "  float w = SmallButtonWidth(ICON_MD_FILTER_LIST);",
                "  // ImGui::SmallButton(ICON_MD_DELETE);",
                "}",
            ]
        )
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            rel = "src/app/editor/graphics/bar.cc"
            _write(root, rel, code)
            violations = lint.lint_targets(root, {rel: (code, None)})
            self.assertEqual([], violations)


class TestRule2ColorLiterals(unittest.TestCase):
    def test_flags_hardcoded_colors_and_raw_push_style_color(self):
        code = "\n".join(
            [
                "void Draw() {",
                "  ImU32 c = IM_COL32(255, 0, 0, 255);",
                "  ImGui::PushStyleColor(ImGuiCol_Text, theme_vec);",
                "  PushStyleColor(ImGuiCol_Button, theme_vec);",
                "  ImGui::TextColored(ImVec4(1.0f, 0.2f, 0.2f, 1.0f), \"err\");",
                "  ImGui::TextColored(ImVec4(0.0f, 0.0f, 0.0f, 1.0f), \"blk\");",
                "  ImVec4 rgb_lit(1.0f, 0.5f, 0.0f, alpha);",
                "}",
            ]
        )
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            rel = "src/app/editor/overworld/colors.cc"
            _write(root, rel, code)
            violations = lint.lint_targets(root, {rel: (code, None)})
            self.assertEqual([2, 3, 4, 5, 6, 7], [v.line for v in violations])
            for v in violations:
                self.assertEqual(lint.RULE_COLOR_LITERAL, v.rule)
                self.assertIn("ThemeManager", v.remediation)
                self.assertIn("gui::StyleColorGuard", v.remediation)

    def test_allows_transparent_theme_helpers_and_opt_out(self):
        code = "\n".join(
            [
                "void Draw() {",
                "  ImVec4 t1 = ImVec4(0, 0, 0, 0);",
                "  ImVec4 t2 = ImVec4(0.0f, 0.0f, 0.0f, 0.0f);",
                "  ImVec4 t3 = ImVec4{};",
                "  ImVec4 dyn = ImVec4(accent.x, accent.y, accent.z, 0.25f);",
                "  ImVec4 themed = gui::ConvertColorToImVec4(theme.accent);",
                "  gui::StyleColorGuard guard(ImGuiCol_Button, gui::GetPrimaryVec4());",
                "  ImU32 ok = IM_COL32(255, 255, 255, 255); // yaze-lint: allow-color",
                "  // yaze-lint: allow-color",
                "  ImGui::PushStyleColor(ImGuiCol_Text, themed);",
                "  // ImVec4(1.0f, 0.0f, 0.0f, 1.0f);",
                '  const char* doc = "ImVec4(1.0f, 0.0f, 0.0f, 1.0f)";',
                "}",
            ]
        )
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            rel = "src/app/editor/overworld/clean_colors.cc"
            _write(root, rel, code)
            violations = lint.lint_targets(root, {rel: (code, None)})
            self.assertEqual([], violations)

    def test_inline_allow_color_does_not_leak_to_next_line(self):
        code = "\n".join(
            [
                "void Draw() {",
                "  ImU32 ok = IM_COL32(10, 20, 30, 255); // yaze-lint: allow-color",
                "  ImVec4 bad = ImVec4(1.0f, 0.0f, 0.0f, 1.0f);",
                "}",
            ]
        )
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            rel = "src/app/editor/sprite/no_leak.cc"
            _write(root, rel, code)
            violations = lint.lint_targets(root, {rel: (code, None)})
            self.assertEqual([3], [v.line for v in violations])


class TestRule3HoverTooltips(unittest.TestCase):
    def test_flags_unguarded_tooltip_in_target_subdirs(self):
        for subdir in ("overworld", "graphics", "sprite", "dungeon", "planning", "oracle"):
            code = "\n".join(
                [
                    "void Draw() {",
                    "  if (ImGui::IsItemHovered()) {",
                    "    ImGui::BeginTooltip();",
                    '    ImGui::Text("Big preview");',
                    "    ImGui::EndTooltip();",
                    "  }",
                    "}",
                ]
            )
            with tempfile.TemporaryDirectory() as tmp:
                root = Path(tmp)
                rel = f"src/app/editor/{subdir}/preview.cc"
                _write(root, rel, code)
                violations = lint.lint_targets(root, {rel: (code, None)})
                self.assertEqual([3], [v.line for v in violations], subdir)
                self.assertEqual(lint.RULE_HOVER_TOOLTIP, violations[0].rule)

    def test_allows_non_target_subdirs(self):
        code = "void Draw() { if (ImGui::IsItemHovered()) { ImGui::BeginTooltip(); ImGui::EndTooltip(); } }\n"
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            rel = "src/app/editor/shell/status.cc"
            _write(root, rel, code)
            self.assertEqual([], lint.lint_targets(root, {rel: (code, None)}))

    def test_allows_all_documented_guards_and_rejects_stale_or_comment_guards(self):
        guards = [
            "if (gui::TileSelectorWidget::ShouldShowHoverTooltip(flag, ImGui::GetIO().KeyAlt)) {",
            "if (show_hover_details_ && ImGui::IsItemHovered()) {",
            "if (show_tile_hover_tooltips_ && hovered) {",
            "if (ImGui::GetIO().KeyAlt && hovered) {",
            "// yaze-lint: allow-tooltip\nif (hovered) {",
        ]
        for guard in guards:
            code = f"void Draw() {{\n  {guard}\n    ImGui::BeginTooltip();\n    ImGui::EndTooltip();\n  }}\n}}\n"
            with tempfile.TemporaryDirectory() as tmp:
                root = Path(tmp)
                rel = "src/app/editor/overworld/guarded.cc"
                _write(root, rel, code)
                self.assertEqual([], lint.lint_targets(root, {rel: (code, None)}), guard)

        # Guard in a regular comment (without allow-tooltip) must NOT suppress,
        # and an allow-tooltip for an earlier tooltip must NOT leak to a later one.
        stale = "\n".join(
            [
                "void Draw() {",
                "  // show_hover should be added eventually",
                "  ImGui::BeginTooltip();",
                "  ImGui::EndTooltip();",
                "  // yaze-lint: allow-tooltip",
                "  ImGui::BeginTooltip();",
                "  ImGui::EndTooltip();",
                "  ImGui::BeginTooltip();",
                "  ImGui::EndTooltip();",
                "}",
            ]
        )
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            rel = "src/app/editor/graphics/stale.cc"
            _write(root, rel, stale)
            violations = lint.lint_targets(root, {rel: (stale, None)})
            self.assertEqual([3, 8], [v.line for v in violations])

        # Guard older than 15 lines does not cover a distant BeginTooltip().
        far_lines = ["if (show_hover_details_) {", "  // pad"] + [
            "  int x = 0;" for _ in range(16)
        ] + ["  ImGui::BeginTooltip();", "  ImGui::EndTooltip();", "}"]
        far_code = "\n".join(far_lines)
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            rel = "src/app/editor/dungeon/far.cc"
            _write(root, rel, far_code)
            violations = lint.lint_targets(root, {rel: (far_code, None)})
            self.assertEqual([19], [v.line for v in violations])


class TestRule4EmbeddedTools(unittest.TestCase):
    def test_flags_unwired_workbench_and_embedded_tools(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            _write(
                root,
                "src/app/editor/dungeon/hidden_studio_panel.h",
                "class HiddenStudioPanel : public WindowContent {\n"
                ' public: std::string GetId() const override { return "dungeon.hidden_studio"; }\n'
                "};\n",
            )
            _write(
                root,
                "src/app/editor/dungeon/dungeon_editor.h",
                "class HiddenStudioPanel;\nclass DungeonEditor { HiddenStudioPanel* hidden_ = nullptr; };\n",
            )
            reg_cc = (
                '#include "app/editor/dungeon/hidden_studio_panel.h"\n'
                "void DungeonEditor::Initialize(WorkspaceWindowManager* wm) {\n"
                "  auto panel = std::make_unique<HiddenStudioPanel>();\n"
                "  hidden_ = panel.get();\n"
                "  wm->RegisterWindowContent(std::move(panel), WorkbenchTool());\n"
                "}\n"
            )
            _write(root, "src/app/editor/dungeon/dungeon_editor.cc", reg_cc)
            # References in tests, user_settings, and panel_admission must NOT count.
            _write(
                root,
                "src/app/testing/dungeon_ui_test.cc",
                'const char* id = "dungeon.hidden_studio";\n',
            )
            _write(
                root,
                "src/app/editor/system/session/user_settings.cc",
                'const char* hidden[] = {"dungeon.hidden_studio"};\n',
            )

            violations = lint.lint_targets(
                root, {"src/app/editor/dungeon/dungeon_editor.cc": (reg_cc, None)}
            )
            self.assertEqual(1, len(violations))
            self.assertEqual(lint.RULE_UNWIRED_EMBEDDED, violations[0].rule)
            self.assertIn("dungeon.hidden_studio", violations[0].message)

    def test_flags_header_inline_embedded_tool_and_descriptor_registration(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            header = (
                "class InlineHiddenPanel : public WindowContent {\n"
                ' public:\n'
                '  std::string GetId() const override { return "ow.inline_hidden"; }\n'
                "  WindowPresentationPolicy GetPresentationPolicy() const override {\n"
                '    return WindowPresentationPolicy::EmbeddedTool().WithHost("OW");\n'
                "  }\n"
                "};\n"
            )
            _write(root, "src/app/editor/overworld/inline_hidden_panel.h", header)
            _write(
                root,
                "src/app/editor/overworld/inline_hidden_panel.cc",
                "REGISTER_PANEL(InlineHiddenPanel);\n",
            )
            desc_cc = (
                "void Register(WorkspaceWindowManager* wm) {\n"
                "  wm->RegisterPanel({\n"
                '      .card_id = "ow.desc_hidden",\n'
                "      .presentation = WindowPresentationPolicy::EmbeddedTool().WithHost(\"OW\"),\n"
                "  });\n"
                "}\n"
            )
            _write(root, "src/app/editor/overworld/ow_reg.cc", desc_cc)

            violations = lint.lint_targets(
                root,
                {
                    "src/app/editor/overworld/inline_hidden_panel.h": (header, None),
                    "src/app/editor/overworld/ow_reg.cc": (desc_cc, None),
                },
            )
            self.assertEqual(2, len(violations))
            msgs = "\n".join(v.message for v in violations)
            self.assertIn("ow.inline_hidden", msgs)
            self.assertIn("ow.desc_hidden", msgs)

    def test_allows_when_wired_in_host_toolbar_or_opted_out(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            _write(
                root,
                "src/app/editor/dungeon/wall_kit_panel.h",
                "class WallKitPanel : public WindowContent {\n"
                ' public: std::string GetId() const override { return "dungeon.wall_kit"; }\n'
                "};\n",
            )
            reg_cc = (
                "WindowPresentationPolicy WorkbenchTool() {\n"
                '  return WindowPresentationPolicy::EmbeddedTool().WithHost("Workbench");\n'
                "}\n"
                "void Init(WorkspaceWindowManager* wm) {\n"
                "  auto p = std::make_unique<WallKitPanel>();\n"
                "  wm->RegisterWindowContent(std::move(p), WorkbenchTool());\n"
                "  wm->RegisterWindowContent(std::make_unique<SecretDiag>(),\n"
                "      WorkbenchTool()); // yaze-lint: allow-embedded\n"
                "}\n"
            )
            _write(root, "src/app/editor/dungeon/dungeon_editor.cc", reg_cc)
            _write(
                root,
                "src/app/editor/dungeon/dungeon_workbench_content.cc",
                'void DrawRail() { Open("dungeon.wall_kit"); }\n',
            )
            violations = lint.lint_targets(
                root, {"src/app/editor/dungeon/dungeon_editor.cc": (reg_cc, None)}
            )
            self.assertEqual([], violations)


class TestRule5HardcodedItemWidth(unittest.TestCase):
    def test_flags_large_raw_pixel_set_next_item_width(self):
        code = "\n".join(
            [
                "void Draw(bool compact) {",
                "  ImGui::SetNextItemWidth(80);",
                "  ImGui::SetNextItemWidth(172);",
                "  ImGui::SetNextItemWidth(320.0f);",
                "  SetNextItemWidth((140.0f));",
                "  ImGui::SetNextItemWidth(compact ? 120.0f : 220.0f);",
                "  ImGui::SetNextItemWidth(",
                "      200.0f);",
                "}",
            ]
        )
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            rel = "src/app/editor/graphics/widths.cc"
            _write(root, rel, code)
            violations = lint.lint_targets(root, {rel: (code, None)})
            self.assertEqual([2, 3, 4, 5, 6, 7], [v.line for v in violations])
            for v in violations:
                self.assertEqual(lint.RULE_ITEM_WIDTH, v.rule)
                self.assertIn("GetFontSize()", v.remediation)
                self.assertIn("ScaledPx", v.remediation)

    def test_allows_em_scaled_small_stretch_and_opt_out(self):
        code = "\n".join(
            [
                "void Draw(bool compact, float avail) {",
                "  ImGui::SetNextItemWidth(-1.0f);",
                "  ImGui::SetNextItemWidth(-FLT_MIN);",
                "  ImGui::SetNextItemWidth(42.0f);",
                "  ImGui::SetNextItemWidth(79.5f);",
                "  ImGui::SetNextItemWidth(gui::ScaledPx(160.0f));",
                "  ImGui::SetNextItemWidth(gui::ScaledSize(90.0f, 0.0f).x);",
                "  ImGui::SetNextItemWidth(ImGui::GetFontSize() * 14.0f);",
                "  ImGui::SetNextItemWidth(std::min(avail, ImGui::GetFontSize() * 12.0f));",
                "  ImGui::SetNextItemWidth(gui::LayoutHelpers::GetComboWidth());",
                "  ImGui::SetNextItemWidth(compact ? gui::ScaledPx(90.0f) : ImGui::GetFontSize() * 12.0f);",
                "  ImGui::SetNextItemWidth(240.0f); // yaze-lint: allow-width",
                "  // yaze-lint: allow-width",
                "  ImGui::SetNextItemWidth(320.0f);",
                "  // ImGui::SetNextItemWidth(280.0f);",
                '  const char* doc = "ImGui::SetNextItemWidth(280.0f)";',
                "}",
            ]
        )
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            rel = "src/app/editor/oracle/clean_widths.cc"
            _write(root, rel, code)
            violations = lint.lint_targets(root, {rel: (code, None)})
            self.assertEqual([], violations)

    def test_inline_allow_width_does_not_leak_and_staged_ignores_legacy(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            _init_repo(root)
            rel = "src/app/editor/graphics/legacy_widths.cc"
            _write(
                root,
                rel,
                "\n".join(
                    [
                        "void Draw() {",
                        "  ImGui::SetNextItemWidth(160.0f);",
                        "  ImGui::SetNextItemWidth(200.0f); // yaze-lint: allow-width",
                        "}",
                    ]
                )
                + "\n",
            )
            _git(root, "add", ".")
            _git(root, "commit", "-m", "legacy width debt")

            # Clean em-scaled addition on the same file must pass --staged.
            _write(
                root,
                rel,
                "\n".join(
                    [
                        "void Draw() {",
                        "  ImGui::SetNextItemWidth(160.0f);",
                        "  ImGui::SetNextItemWidth(200.0f); // yaze-lint: allow-width",
                        "  ImGui::SetNextItemWidth(ImGui::GetFontSize() * 10.0f);",
                        "}",
                    ]
                )
                + "\n",
            )
            _git(root, "add", rel)
            rc, out, err = _run_cli(["--root", str(root), "--staged"])
            self.assertEqual(0, rc, out + err)

            # Adding a raw 180px SetNextItemWidth without allow-width must fail --staged.
            _write(
                root,
                rel,
                "\n".join(
                    [
                        "void Draw() {",
                        "  ImGui::SetNextItemWidth(160.0f);",
                        "  ImGui::SetNextItemWidth(200.0f); // yaze-lint: allow-width",
                        "  ImGui::SetNextItemWidth(180.0f);",
                        "}",
                    ]
                )
                + "\n",
            )
            _git(root, "add", rel)
            rc, out, err = _run_cli(["--root", str(root), "--staged", "--json"])
            self.assertEqual(1, rc, out + err)
            payload = json.loads(out)
            self.assertEqual(1, payload["total_violations"])
            self.assertEqual(lint.RULE_ITEM_WIDTH, payload["violations"][0]["rule"])
            self.assertEqual(4, payload["violations"][0]["line"])


class TestDiffModesAndPreCommitIntegration(unittest.TestCase):
    def test_diff_base_and_staged_ignore_untouched_debt_and_catch_added_lines(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            _init_repo(root)

            # Base commit already contains legacy debt.
            _write(
                root,
                "src/app/editor/overworld/legacy.cc",
                "\n".join(
                    [
                        "void Legacy() {",
                        "  ImGui::SmallButton(ICON_MD_DELETE);",
                        "  ImVec4 old_col = ImVec4(1.0f, 0.0f, 0.0f, 1.0f);",
                        "  if (ImGui::IsItemHovered()) {",
                        "    ImGui::BeginTooltip();",
                        "    ImGui::EndTooltip();",
                        "  }",
                        "}",
                    ]
                )
                + "\n",
            )
            _git(root, "add", ".")
            _git(root, "commit", "-m", "base with legacy debt")
            base_rev = _git(root, "rev-parse", "HEAD").stdout.strip()

            # Clean unrelated edit on same file must PASS --diff-base and --staged.
            _write(
                root,
                "src/app/editor/overworld/legacy.cc",
                "\n".join(
                    [
                        "void Legacy() {",
                        "  ImGui::SmallButton(ICON_MD_DELETE);",
                        "  ImVec4 old_col = ImVec4(1.0f, 0.0f, 0.0f, 1.0f);",
                        "  if (ImGui::IsItemHovered()) {",
                        "    ImGui::BeginTooltip();",
                        "    ImGui::EndTooltip();",
                        "  }",
                        '  ImGui::SmallButton(ICON_MD_REFRESH " Refresh");',
                        "}",
                    ]
                )
                + "\n",
            )
            rc, out, err = _run_cli(["--root", str(root), "--diff-base", base_rev])
            self.assertEqual(0, rc, out + err)

            _git(root, "add", "src/app/editor/overworld/legacy.cc")
            rc, out, err = _run_cli(["--root", str(root), "--staged"])
            self.assertEqual(0, rc, out + err)

            # Stage a new violation while keeping an un-staged clean version on disk:
            # --staged MUST inspect the staged index blob and fail!
            _write(
                root,
                "src/app/editor/overworld/legacy.cc",
                "\n".join(
                    [
                        "void Legacy() {",
                        "  ImGui::SmallButton(ICON_MD_DELETE);",
                        "  ImVec4 old_col = ImVec4(1.0f, 0.0f, 0.0f, 1.0f);",
                        "  if (ImGui::IsItemHovered()) {",
                        "    ImGui::BeginTooltip();",
                        "    ImGui::EndTooltip();",
                        "  }",
                        '  ImGui::SmallButton(ICON_MD_SAVE "##save_icon");',
                        "}",
                    ]
                )
                + "\n",
            )
            _git(root, "add", "src/app/editor/overworld/legacy.cc")
            # Overwrite disk with clean version WITHOUT staging it.
            _write(
                root,
                "src/app/editor/overworld/legacy.cc",
                "\n".join(
                    [
                        "void Legacy() {",
                        "  ImGui::SmallButton(ICON_MD_DELETE);",
                        "  ImVec4 old_col = ImVec4(1.0f, 0.0f, 0.0f, 1.0f);",
                        "  if (ImGui::IsItemHovered()) {",
                        "    ImGui::BeginTooltip();",
                        "    ImGui::EndTooltip();",
                        "  }",
                        '  gui::CenteredIconButton(ICON_MD_SAVE "##save_icon", 24.0f);',
                        "}",
                    ]
                )
                + "\n",
            )
            rc, out, err = _run_cli(["--root", str(root), "--staged", "--json"])
            self.assertEqual(1, rc, out + err)
            payload = json.loads(out)
            self.assertEqual("staged", payload["mode"])
            self.assertEqual(1, payload["total_violations"])
            self.assertEqual(8, payload["violations"][0]["line"])

            # Meanwhile --diff-base inspects working tree relative to base -> clean!
            rc, out, err = _run_cli(["--root", str(root), "--diff-base", base_rev])
            self.assertEqual(0, rc, out + err)

    def test_all_audit_vs_strict_and_files_mode(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            _write(
                root,
                "src/app/editor/sprite/sample.cc",
                "void Draw() { ImVec4 c(0.1f, 0.2f, 0.3f, 1.0f); }\n",
            )
            rc, out, err = _run_cli(["--root", str(root), "--all", "--json"])
            self.assertEqual(0, rc, out + err)
            data = json.loads(out)
            self.assertEqual(1, data["counts_by_rule"][lint.RULE_COLOR_LITERAL])

            rc_strict, _, _ = _run_cli(["--root", str(root), "--all", "--strict"])
            self.assertEqual(1, rc_strict)

            rc_files, out_files, _ = _run_cli(
                ["--root", str(root), "--files", "src/app/editor/sprite/sample.cc"]
            )
            self.assertEqual(1, rc_files)
            self.assertIn("hardcoded-color-literal", out_files)

    def test_pre_commit_script_syntax_and_flag(self):
        proc = subprocess.run(
            ["bash", "-n", str(PRE_COMMIT_SCRIPT)],
            cwd=REPO_ROOT,
            capture_output=True,
            text=True,
            check=False,
        )
        self.assertEqual(0, proc.returncode, proc.stderr)
        text = PRE_COMMIT_SCRIPT.read_text(encoding="utf-8")
        self.assertIn("--skip-ui-lint", text)
        self.assertIn("scripts/agents/ui-ux-lint.py --staged", text)


if __name__ == "__main__":
    unittest.main()
