#!/usr/bin/env python3
"""Behavioral regression tests for the PR debt gate and standalone budget."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

SCRIPTS = Path(__file__).resolve().parent


class ImGuiDebtDeltaTest(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        self.run_git('init', '-q')
        self.run_git('config', 'user.email', 'test@example.invalid')
        self.run_git('config', 'user.name', 'Test')
        (self.root / 'src/app/editor').mkdir(parents=True)
        (self.root / 'src/app/gui').mkdir(parents=True)
        (self.root / 'src/app/gui/empty.h').write_text('// empty\n')
        dest = self.root / 'scripts/agents'
        dest.mkdir(parents=True)
        for name in ('imgui-debt-delta.py', 'imgui-literal-audit.sh'):
            shutil.copyfile(SCRIPTS / name, dest / name)
        self.write('existing.cc', 'ImVec4(1, 1, 1, 1);\n' * 20)
        self.run_git('add', '.')
        self.run_git('commit', '-qm', 'baseline')

    def run_git(self, *args):
        return subprocess.run(['git', *args], cwd=self.root, check=True,
                              capture_output=True, text=True)

    def write(self, name, text):
        (self.root / 'src/app/editor' / name).write_text(text)

    def audit(self, *args):
        return subprocess.run(['bash', 'scripts/agents/imgui-literal-audit.sh',
                               *args], cwd=self.root, capture_output=True, text=True)

    def test_existing_debt_passes_delta_but_fails_strict_budget(self):
        self.assertNotEqual(self.audit().returncode, 0)
        self.assertEqual(self.audit('--base-ref', 'HEAD').returncode, 0)

    def test_same_file_increase_fails(self):
        self.write('existing.cc', 'ImVec4(1, 1, 1, 1);\n' * 21)
        result = self.audit('--base-ref', 'HEAD')
        self.assertNotEqual(result.returncode, 0)
        self.assertIn('increases 20 -> 21', result.stdout)

    def test_reduction_elsewhere_cannot_offset_new_debt(self):
        self.write('existing.cc', '// removed\n')
        self.write('new.cc', 'ImVec4(1, 1, 1, 1);\n')
        self.assertNotEqual(self.audit('--base-ref', 'HEAD').returncode, 0)

    def test_new_debt_below_global_budget_still_fails(self):
        self.write('new.h', 'ImGui::BeginDisabled();\n')
        self.assertNotEqual(self.audit('--base-ref', 'HEAD').returncode, 0)

    def test_reduction_and_deletion_pass(self):
        self.write('existing.cc', '// reduced\n')
        self.assertEqual(self.audit('--base-ref', 'HEAD').returncode, 0)
        (self.root / 'src/app/editor/existing.cc').unlink()
        self.assertEqual(self.audit('--base-ref', 'HEAD').returncode, 0)

    def test_gui_scope_implementation_exclusion_matches_full_audit(self):
        (self.root / 'src/app/gui/style_guard.h').write_text('ImGui::PushID(1);\n')
        self.assertEqual(self.audit('--base-ref', 'HEAD').returncode, 0)
        (self.root / 'src/app/gui/view.cc').write_text('ImGui::PushID(1);\n')
        self.assertNotEqual(self.audit('--base-ref', 'HEAD').returncode, 0)

    def test_invalid_baseline_fails_closed(self):
        self.assertNotEqual(self.audit('--base-ref', 'does-not-exist').returncode, 0)


if __name__ == '__main__':
    unittest.main()
