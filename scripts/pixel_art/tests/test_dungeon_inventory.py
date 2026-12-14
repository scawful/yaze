"""Pinned source extraction and artifact guards; standard library, no ROM/build."""
import copy
import hashlib
import importlib.util
import io
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest
from contextlib import redirect_stderr, redirect_stdout
from unittest.mock import patch

TOOL = Path(__file__).resolve().parents[1] / 'dungeon_inventory.py'
spec = importlib.util.spec_from_file_location('dungeon_inventory', TOOL)
inv = importlib.util.module_from_spec(spec)
spec.loader.exec_module(inv)
ROOT = TOOL.parents[2]


class DungeonInventoryTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.contract = inv.read_json(inv.DEFAULT_CONTRACT)
        cls.inventory = inv.build_inventory(ROOT)

    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.home = Path(self.temp.name)
        self.root = self.home / 'checkout'
        self.root.mkdir()
        for item in self.contract['source_files']:
            target = self.root / item['path']
            target.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(ROOT / item['path'], target)
        self.contract_path = self.home / 'contract.json'
        self.edited_contract = copy.deepcopy(self.contract)
        self.save_contract()

    def save_contract(self):
        self.contract_path.write_text(json.dumps(self.edited_contract))

    def modify(self, path, before, after, refresh=False):
        target = self.root / path
        text = target.read_text()
        self.assertIn(before, text)
        target.write_text(text.replace(before, after, 1))
        if refresh:
            for item in self.edited_contract['source_files']:
                if item['path'] == path:
                    item['sha256'] = inv.digest(target.read_bytes())
            self.save_contract()

    def build(self):
        return inv.build_inventory(self.root, self.contract_path)

    def binding_fixture(self):
        inventory = self.inventory
        profile_data = inv.read_json(TOOL.with_name('profiles') / 'oracle-sky-dungeon-family.json')
        profile = self.home / 'profile.json'
        profile.write_text(json.dumps(profile_data))
        rows = []
        for routine in inventory['routines']:
            rid = routine['id']
            rows.append({'routine_id': rid, 'routine_name': routine['name'],
                         'classification_status': 'UNCLASSIFIED_MULTIPURPOSE_PRIMITIVE',
                         'primary_family_id': None, 'secondary_family_ids': [],
                         'source_basis': {'function': routine['function'],
                                          'definition': routine['function_source'],
                                          'registration': routine['registration_source'],
                                          'source_commit': inventory['source_commit']},
                         'dispatch_exception_keys': sorted({key for obj in inventory['objects']
                             if obj['routine_id_default'] == rid or obj['routine_id_custom_enabled'] == rid
                             for key in obj['dispatch_exception_keys']}),
                         'actual_character_usage': 'NOT_MEASURED'})
        data = {'schema_version': 1, 'kind': 'routine_to_style_family_accounting',
                'source_commit': inventory['source_commit'], 'source_files': inventory['source_files'],
                'family_profile': profile.name, 'bindings': rows,
                'counts': {'registered_routines': 135, 'objects_joined': 448, 'serializable_objects_joined': 440}}
        path = self.home / 'bindings.json'
        path.write_text(json.dumps(data))
        return data, path

    def test_exact_population_aliases_and_known_objects(self):
        data = self.inventory
        objects = {obj['id']: obj for obj in data['objects']}
        self.assertEqual(len(objects), 448)
        self.assertEqual({obj['id'] for obj in data['objects'] if obj['room_stream_representable']},
                         set(range(248)) | set(range(0x100, 0x140)) | set(range(0xF80, 0x1000)))
        self.assertEqual({row['id'] for row in data['routines']}, set(range(135)))
        self.assertEqual([objects[i]['routine_id_default'] for i in (0x100, 0xF98, 0xF99, 0xFB1)], [116, 92, 39, 114])
        self.assertEqual([objects[i]['parser_payload_word_count'] for i in (0xF99, 0xF9A, 0xFB1, 0xFB2)], [8, 4, 24, 12])
        for oid in range(248, 256):
            self.assertFalse(objects[oid]['room_stream_representable'])
            self.assertIn('rejected', objects[oid]['status'])
        self.assertEqual(objects[0xFF3]['dispatch_exception_keys'], ['full_layer_mask'])
        self.assertEqual(objects[0xF98]['dispatch_exception_keys'], ['big_key_lock_dispatch'])
        self.assertIn('big_chest_dispatch', objects[0xFB1]['dispatch_exception_keys'])
        self.assertIsNone(data['vanilla_disassembly_source'])
        self.assertTrue(all(obj['vanilla_disassembly'] is None for obj in objects.values()))

    def test_custom_families_and_layer_semantics(self):
        data = self.inventory
        objects = {obj['id']: obj for obj in data['objects']}
        self.assertEqual([len(row['default_slots']) for row in data['custom_families']], [16, 5, 2])
        self.assertEqual(data['counts']['custom_default_subtype_slots'], 23)
        self.assertEqual(data['custom_families'][1]['default_slots'][3:], [
            {'subtype': 3, 'filename': 'minish_stump.bin'},
            {'subtype': 4, 'filename': 'minish_wall_hole.bin'},
        ])
        for oid in (0x31, 0x32, 0x54):
            self.assertEqual((objects[oid]['routine_id_default'], objects[oid]['routine_id_custom_enabled']), (38, 130))
        routines = {row['id']: row for row in data['routines']}
        self.assertFalse(routines[3]['draws_to_both_bgs_metadata'])  # Historical BothBG function name differs.
        self.assertEqual(data['layer_semantics']['YazeBG1'], '$7E2000 / hardware BG2')
        self.assertEqual(data['actual_character_usage'], 'NOT_MEASURED')

    def test_deterministic_portable_and_source_unchanged(self):
        before = {p: inv.digest((self.root / p).read_bytes()) for p in inv.Sources(self.root, self.edited_contract).raw}
        first, second = self.build(), self.build()
        self.assertEqual(first, second)
        text = json.dumps(first)
        self.assertNotIn(str(self.root), text)
        self.assertNotIn(str(Path.home()) + '/', text)
        self.assertNotIn('file://', text)
        for path, pin in before.items():
            self.assertEqual(inv.digest((self.root / path).read_bytes()), pin)

    def test_fingerprint_drift_precedes_all_parsing_and_no_output(self):
        self.modify(inv.REG, '#include', '// changed\n#include')
        with patch.object(inv, 'parse_constants', side_effect=RuntimeError('must not parse')) as parse:
            with self.assertRaisesRegex(inv.InventoryError, 'SOURCE_FINGERPRINT_MISMATCH'):
                self.build()
            parse.assert_not_called()
        output = self.home / 'result.json'
        with redirect_stderr(io.StringIO()):
            self.assertEqual(inv.main(['--source-root', str(self.root), '--contract', str(self.contract_path),
                                      '--output', str(output)]), 2)
        self.assertFalse(output.exists())

    def test_missing_source_fails_before_parsing(self):
        (self.root / inv.REG).unlink()
        with self.assertRaisesRegex(inv.InventoryError, 'SOURCE_FINGERPRINT_MISMATCH'):
            self.build()

    def test_refreshed_pin_does_not_accept_conditional_mapping(self):
        self.modify(inv.REG, 'object_to_routine_map_[0x00] = 0;',
                    'if (true) { object_to_routine_map_[0x00] = 0; }', refresh=True)
        with self.assertRaisesRegex(inv.InventoryError, 'SOURCE_GRAMMAR'):
            self.build()

    def test_refreshed_pin_does_not_accept_unsupported_loop(self):
        self.modify(inv.REG, 'id <= 0x02', 'id < 0x03', refresh=True)
        with self.assertRaisesRegex(inv.InventoryError, 'SOURCE_GRAMMAR'):
            self.build()

    def test_duplicate_mapping_fails(self):
        self.modify(inv.REG, 'object_to_routine_map_.clear();',
                    'object_to_routine_map_.clear(); object_to_routine_map_[0x00] = 0;', refresh=True)
        with self.assertRaisesRegex(inv.InventoryError, 'DUPLICATE_OBJECT_MAPPING'):
            self.build()

    def test_extra_builder_module_fails(self):
        self.modify(inv.REG, 'draw_routines::RegisterSpecialRoutines(routines_);',
                    'draw_routines::RegisterSpecialRoutines(routines_); MoreRoutines(routines_);', refresh=True)
        with self.assertRaisesRegex(inv.InventoryError, 'registry builder/module set'):
            self.build()

    def test_unknown_registration_statement_and_field_fail(self):
        path = inv.MODULES['Rightwards']
        for before, after in [('registry.push_back(DrawRoutineInfo{', 'Unknown(); registry.push_back(DrawRoutineInfo{'),
                              ('.base_width = 2,', '.unknown_field = 2, .base_width = 2,')]:
            original = (self.root / path).read_bytes()
            self.modify(path, before, after, refresh=True)
            with self.assertRaisesRegex(inv.InventoryError, 'SOURCE_GRAMMAR'):
                self.build()
            (self.root / path).write_bytes(original)

    def test_duplicate_routine_id_fails(self):
        path = inv.MODULES['Rightwards']
        self.modify(path, '.id = DrawRoutineIds::kRightwards2x4_1to15or26,',
                    '.id = DrawRoutineIds::kRightwards2x2_1to15or32,', refresh=True)
        with self.assertRaisesRegex(inv.InventoryError, 'DUPLICATE_ROUTINE_ID'):
            self.build()

    def test_unconsumed_count_statements_fail(self):
        self.modify(inv.PARSER, 'int ObjectParser::GetSubtype2TileCount(int16_t object_id) const {',
                    'int ObjectParser::GetSubtype2TileCount(int16_t object_id) const { Unexpected();', refresh=True)
        with self.assertRaisesRegex(inv.InventoryError, 'SOURCE_GRAMMAR'):
            self.build()

    def test_arbitrary_count_expression_not_executed(self):
        self.modify(inv.PARSER, 'object_id >= 0x100 && object_id <= 0x10F', 'dangerous_call(object_id)', refresh=True)
        with self.assertRaisesRegex(inv.InventoryError, 'SOURCE_GRAMMAR'):
            self.build()

    def test_unconsumed_name_array_expression_fails(self):
        self.modify(inv.NAMES, '"Corner (top, concave)', 'Unrecognized(), "Corner (top, concave)', refresh=True)
        with self.assertRaisesRegex(inv.InventoryError, 'SOURCE_GRAMMAR'):
            self.build()

    def test_changed_subtype1_helper_is_not_silently_reinterpreted(self):
        self.modify(inv.PARSER, 'if (count > 0)', 'if (count > 1)', refresh=True)
        with self.assertRaisesRegex(inv.InventoryError, 'SOURCE_GRAMMAR'):
            self.build()

    def test_changed_custom_lookup_is_not_silently_reinterpreted(self):
        self.modify(inv.REG, 'object_id == 0x54', 'object_id == 0x55', refresh=True)
        with self.assertRaisesRegex(inv.InventoryError, 'SOURCE_GRAMMAR'):
            self.build()

    def test_refreshed_pin_does_not_accept_unreviewed_custom_slot(self):
        self.modify(inv.CUSTOM, '"minish_wall_hole.bin",',
                    '"minish_wall_hole.bin", "unreviewed.bin",', refresh=True)
        with self.assertRaisesRegex(inv.InventoryError, 'SOURCE_POPULATION'):
            self.build()

    def test_profile_source_range_id_status_and_palette_guards(self):
        _, bindings = self.binding_fixture()
        path = self.home / 'profile.json'
        original = inv.read_json(path)
        mutations = [lambda d: d['sources']['S1'].update(sha256='0' * 64),
                     lambda d: d['sources']['S1'].update(lines=[1, 999999]),
                     lambda d: d['families'][0].update(source_refs=['MISSING']),
                     lambda d: d['draft_modules'][0].update(family_ids=['MISSING']),
                     lambda d: d['families'][0].update(engine_status='COMPLETE'),
                     lambda d: d['palette_contract']['per_family_bindings'].pop(),
                     lambda d: d['palette_contract']['per_family_bindings'][0].update(tilemap_bank=3)]
        for mutation in mutations:
            changed = copy.deepcopy(original)
            mutation(changed)
            path.write_text(json.dumps(changed))
            with self.assertRaisesRegex(inv.InventoryError, 'FAMILY_'):
                inv.validate_families(self.inventory, bindings)

    def test_profile_family_module_backlink_is_bidirectional(self):
        _, bindings = self.binding_fixture()
        path = self.home / 'profile.json'
        profile = inv.read_json(path)
        family = profile['families'][0]
        other_module = next(module for module in profile['draft_modules'] if family['id'] not in module['family_ids'])
        family['draft_modules'].append(other_module['id'])
        path.write_text(json.dumps(profile))
        with self.assertRaisesRegex(inv.InventoryError, 'family/module backlink mismatch'):
            inv.validate_families(self.inventory, bindings)

    def test_profile_external_source_is_explicitly_unbound_without_opt_in(self):
        _, bindings = self.binding_fixture()
        result = inv.validate_families(self.inventory, bindings)
        self.assertEqual(result['profile_validation']['checked_yaze_source_refs'], 40)
        self.assertEqual(result['profile_validation']['unbound_optional_usdasm_refs'], ['S38', 'S39'])

    def test_output_exclusive_symlink_and_source_tree_guards(self):
        data = b'{"kind":"artifact"}\n'
        output = self.home / 'new.json'
        inv.publish(output, data, self.root)
        self.assertEqual(output.read_bytes(), data)
        with self.assertRaisesRegex(inv.InventoryError, 'OUTPUT_EXISTS'):
            inv.publish(output, b'changed', self.root)
        link = self.home / 'alias.json'
        link.symlink_to(output)
        with self.assertRaisesRegex(inv.InventoryError, 'OUTPUT_EXISTS'):
            inv.publish(link, b'changed', self.root)
        self.assertEqual(output.read_bytes(), data)
        with self.assertRaisesRegex(inv.InventoryError, 'OUTPUT_PATH'):
            inv.publish(self.root / 'do-not-write.json', data, self.root)
        with self.assertRaisesRegex(inv.InventoryError, 'OUTPUT_PATH'):
            inv.publish(self.home / 'out.sfc', data, self.root)

    def test_contract_duplicate_key_and_source_path_escape(self):
        self.contract_path.write_text('{"schema_version":1,"schema_version":2}')
        with self.assertRaisesRegex(inv.InventoryError, 'DUPLICATE_JSON_KEY'):
            self.build()
        self.edited_contract['source_files'][0]['path'] = '../outside.cc'
        self.save_contract()
        with self.assertRaisesRegex(inv.InventoryError, 'SOURCE_CONTRACT'):
            self.build()

    def test_optional_usdasm_is_explicit_and_pinned(self):
        # Default extraction succeeded without creating any external source.
        with self.assertRaisesRegex(inv.InventoryError, 'SOURCE_FINGERPRINT_MISMATCH'):
            inv.build_inventory(self.root, self.contract_path, self.home / 'absent-external')
        external = self.home / 'external'
        external.mkdir()
        (external / 'bank_01.asm').write_text('not the pinned disassembly')
        with self.assertRaisesRegex(inv.InventoryError, 'SOURCE_FINGERPRINT_MISMATCH'):
            inv.build_inventory(self.root, self.contract_path, external)

    def test_family_join_and_missing_duplicate_unknown_status(self):
        data, path = self.binding_fixture()
        result = inv.validate_families(self.inventory, path)
        self.assertEqual((result['registered_routines'], result['objects_joined'], result['serializable_objects_joined']), (135, 448, 440))
        mutations = [lambda d: d['bindings'].pop(), lambda d: d['bindings'].append(d['bindings'][0]),
                     lambda d: d['bindings'][0].update(classification_status='ALL_ART_COMPLETE'),
                     lambda d: d['bindings'][0].update(primary_family_id='MISSING'),
                     lambda d: d['bindings'][0].update(actual_character_usage='COMPLETE'),
                     lambda d: d['counts'].update(objects_joined=447)]
        for mutation in mutations:
            changed = copy.deepcopy(data)
            mutation(changed)
            path.write_text(json.dumps(changed))
            with self.assertRaisesRegex(inv.InventoryError, 'FAMILY_BINDING'):
                inv.validate_families(self.inventory, path)

    def test_family_source_drift_and_wrapper_omission_fail(self):
        data, path = self.binding_fixture()
        for change in ['source', 'wrapper']:
            changed = copy.deepcopy(data)
            if change == 'source':
                changed['source_files'][0]['sha256'] = '0' * 64
            else:
                next(row for row in changed['bindings'] if row['routine_id'] == 130)['dispatch_exception_keys'] = []
            path.write_text(json.dumps(changed))
            with self.assertRaisesRegex(inv.InventoryError, 'FAMILY_'):
                inv.validate_families(self.inventory, path)


class RefreshPinsTest(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.home = Path(self.temp.name)
        self.root = self.home / 'checkout'
        self.root.mkdir()
        contract = inv.read_json(inv.DEFAULT_CONTRACT)
        bindings = inv.read_json(TOOL.with_name('contracts') / 'dungeon_object_families.json')
        profile = inv.read_json(TOOL.with_name('profiles') / 'oracle-sky-dungeon-family.json')
        paths = {item['path'] for item in contract['source_files']}
        paths.update(item['path'] for item in profile['sources'].values() if item['root'] == 'yaze')
        for rel in sorted(paths):
            target = self.root / rel
            target.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(ROOT / rel, target)
        self.contract_path = self.home / 'contract.json'
        self.bindings_path = self.home / 'bindings.json'
        self.profile_path = self.home / 'profile.json'
        bindings['family_profile'] = self.profile_path.name
        self.contract_path.write_text(inv.format_json(contract), encoding='utf-8')
        self.bindings_path.write_text(inv.format_json(bindings), encoding='utf-8')
        self.profile_path.write_text(inv.format_json(profile), encoding='utf-8')
        # Synchronize the temp fixture to the current checkout so these tests
        # run independently of whether committed pin files are already refreshed.
        inv.refresh_pins(self.root, self.contract_path, bindings_path=self.bindings_path,
                         dry_run=False, accept_reviewed_counts=True)

    def run_cli(self, *extra):
        stdout, stderr = io.StringIO(), io.StringIO()
        argv = ['--source-root', str(self.root), '--contract', str(self.contract_path), *extra]
        with redirect_stdout(stdout), redirect_stderr(stderr):
            code = inv.main(argv)
        return code, stdout.getvalue(), stderr.getvalue()

    def test_refresh_pins_noop_dry_run_and_apply(self):
        code, out, err = self.run_cli('--family-bindings', str(self.bindings_path), '--refresh-pins', '--dry-run')
        self.assertEqual(code, 0, err)
        self.assertEqual(out, '')
        self.assertIn('no pin updates needed', err)

        special = self.root / inv.MODULES['Special']
        palette = self.root / 'src/app/editor/graphics/paletteset_editor_panel.cc'
        old_special_sha = inv.digest(special.read_bytes())
        before_bindings = inv.read_json(self.bindings_path)
        before_r131 = next(row for row in before_bindings['bindings'] if row['routine_id'] == 131)
        old_r131_line = before_r131['source_basis']['definition']['line']
        old_usdasm_sha = inv.read_json(self.profile_path)['sources']['S38']['sha256']

        special.write_text('// reviewed shift\n\n' + special.read_text(encoding='utf-8'), encoding='utf-8')
        palette.write_text(palette.read_text(encoding='utf-8') + '\n// palette note\n', encoding='utf-8')
        new_special_sha = inv.digest(special.read_bytes())
        new_palette_sha = inv.digest(palette.read_bytes())

        code, _, err = self.run_cli('--family-bindings', str(self.bindings_path), '--check')
        self.assertEqual(code, 2)
        self.assertIn('SOURCE_FINGERPRINT_MISMATCH', err)

        snap_contract = self.contract_path.read_bytes()
        snap_bindings = self.bindings_path.read_bytes()
        snap_profile = self.profile_path.read_bytes()

        code, out, err = self.run_cli('--family-bindings', str(self.bindings_path), '--refresh-pins', '--dry-run')
        self.assertEqual(code, 0, err)
        self.assertIn('--- a/contract.json', out)
        self.assertIn('--- a/bindings.json', out)
        self.assertIn('--- a/profile.json', out)
        self.assertIn(f'-      "sha256": "{old_special_sha}"', out)
        self.assertIn(f'+      "sha256": "{new_special_sha}"', out)
        self.assertIn(new_palette_sha, out)
        self.assertIn('DRY RUN:', err)
        self.assertIn('REVIEW_REQUIRED: profile source line ranges', err)
        self.assertEqual(self.contract_path.read_bytes(), snap_contract)
        self.assertEqual(self.bindings_path.read_bytes(), snap_bindings)
        self.assertEqual(self.profile_path.read_bytes(), snap_profile)

        code, out, err = self.run_cli('--family-bindings', str(self.bindings_path), '--refresh-pins')
        self.assertEqual(code, 0, err)
        self.assertIn('REFRESHED:', err)
        self.assertIn(new_special_sha, out)

        after_bindings = inv.read_json(self.bindings_path)
        after_r131 = next(row for row in after_bindings['bindings'] if row['routine_id'] == 131)
        self.assertEqual(after_r131['source_basis']['definition']['line'], old_r131_line + 2)
        self.assertEqual(after_r131['classification_status'], before_r131['classification_status'])
        self.assertEqual(after_r131['primary_family_id'], before_r131['primary_family_id'])
        self.assertEqual(after_r131['rationale'], before_r131['rationale'])

        after_profile = inv.read_json(self.profile_path)
        self.assertEqual(after_profile['sources']['S37']['sha256'], new_palette_sha)
        self.assertEqual(after_profile['sources']['S38']['sha256'], old_usdasm_sha)

        code, out, err = self.run_cli('--family-bindings', str(self.bindings_path), '--check')
        self.assertEqual(code, 0, err)
        self.assertIn('PASS_SOURCE_METADATA_ONLY', out)

    def test_refresh_pins_rejects_grammar_violation_without_writing(self):
        snap_contract = self.contract_path.read_bytes()
        snap_bindings = self.bindings_path.read_bytes()
        snap_profile = self.profile_path.read_bytes()
        reg = self.root / inv.REG
        text = reg.read_text(encoding='utf-8')
        self.assertIn('object_to_routine_map_[0x00] = 0;', text)
        reg.write_text(text.replace('object_to_routine_map_[0x00] = 0;',
                                    'if (true) { object_to_routine_map_[0x00] = 0; }', 1), encoding='utf-8')
        code, out, err = self.run_cli('--family-bindings', str(self.bindings_path), '--refresh-pins')
        self.assertEqual(code, 2)
        self.assertEqual(out, '')
        self.assertIn('SOURCE_GRAMMAR', err)
        self.assertEqual(self.contract_path.read_bytes(), snap_contract)
        self.assertEqual(self.bindings_path.read_bytes(), snap_bindings)
        self.assertEqual(self.profile_path.read_bytes(), snap_profile)

    def test_refresh_pins_adds_new_routine_as_unclassified_and_updates_counts(self):
        before_bindings = inv.read_json(self.bindings_path)
        next_id = len(before_bindings['bindings'])
        hdr = self.root / inv.HDR
        hdr_text = hdr.read_text(encoding='utf-8')
        anchor = 'constexpr int kCustomObject = 130;'
        self.assertIn(anchor, hdr_text)
        hdr.write_text(hdr_text.replace(anchor, f'{anchor}\nconstexpr int kTestRefreshRoutine = {next_id};', 1),
                       encoding='utf-8')
        special = self.root / inv.MODULES['Special']
        special_text = special.read_text(encoding='utf-8')
        fn_anchor = 'void RegisterSpecialRoutines('
        reg_anchor = '  // Custom Object routine (ID 130)'
        self.assertIn(fn_anchor, special_text)
        self.assertIn(reg_anchor, special_text)
        special_text = special_text.replace(
            fn_anchor, 'void DrawTestRefreshRoutine(const DrawContext& ctx) {}\n\n' + fn_anchor, 1)
        special_text = special_text.replace(
            reg_anchor,
            '  registry.push_back(DrawRoutineInfo{\n'
            '      .id = DrawRoutineIds::kTestRefreshRoutine,\n'
            '      .name = "TestRefreshRoutine",\n'
            '      .function = DrawTestRefreshRoutine,\n'
            '      .draws_to_both_bgs = false,\n'
            '      .base_width = 3,\n'
            '      .base_height = 2,\n'
            '      .min_tiles = 6,\n'
            '      .category = DrawRoutineInfo::Category::Special,\n'
            '  });\n\n' + reg_anchor,
            1,
        )
        special.write_text(special_text, encoding='utf-8')

        snap_contract = self.contract_path.read_bytes()
        snap_bindings = self.bindings_path.read_bytes()
        snap_profile = self.profile_path.read_bytes()

        code, out, err = self.run_cli('--family-bindings', str(self.bindings_path), '--refresh-pins', '--dry-run')
        self.assertEqual(code, 2, err)
        self.assertIn(f'"registered_routines": {next_id + 1}', out)
        self.assertIn('"TestRefreshRoutine"', out)
        self.assertIn(f'REVIEW_REQUIRED: routine_range [0, {next_id - 1}]->[0, {next_id}]', err)
        self.assertIn(f'REVIEW_REQUIRED: expected_counts registered_routines {next_id}->{next_id + 1}', err)
        self.assertIn('REVIEW_REQUIRED: newly registered routine IDs', err)
        self.assertIn('--accept-reviewed-counts', err)
        self.assertEqual(self.contract_path.read_bytes(), snap_contract)
        self.assertEqual(self.bindings_path.read_bytes(), snap_bindings)
        self.assertEqual(self.profile_path.read_bytes(), snap_profile)

        code, out, err = self.run_cli('--family-bindings', str(self.bindings_path), '--refresh-pins')
        self.assertEqual(code, 2, err)
        self.assertEqual(out, '')
        self.assertIn(f'REVIEW_REQUIRED: routine_range [0, {next_id - 1}]->[0, {next_id}]', err)
        self.assertIn(f'REVIEW_REQUIRED: expected_counts registered_routines {next_id}->{next_id + 1}', err)
        self.assertIn('--accept-reviewed-counts', err)
        self.assertEqual(self.contract_path.read_bytes(), snap_contract)
        self.assertEqual(self.bindings_path.read_bytes(), snap_bindings)
        self.assertEqual(self.profile_path.read_bytes(), snap_profile)

        code, out, err = self.run_cli('--family-bindings', str(self.bindings_path), '--refresh-pins',
                                      '--dry-run', '--accept-reviewed-counts')
        self.assertEqual(code, 0, err)
        self.assertIn(f'"registered_routines": {next_id + 1}', out)
        self.assertIn('"TestRefreshRoutine"', out)
        self.assertIn(f'REVIEW_REQUIRED: routine_range [0, {next_id - 1}]->[0, {next_id}]', err)
        self.assertIn('REVIEW_REQUIRED: newly registered routine IDs', err)
        self.assertEqual(self.contract_path.read_bytes(), snap_contract)

        code, _, err = self.run_cli('--family-bindings', str(self.bindings_path), '--refresh-pins',
                                    '--accept-reviewed-counts')
        self.assertEqual(code, 0, err)
        self.assertIn(f'REVIEW_REQUIRED: expected_counts registered_routines {next_id}->{next_id + 1}', err)
        after_contract = inv.read_json(self.contract_path)
        self.assertEqual(after_contract['routine_range'], [0, next_id])
        self.assertEqual(after_contract['expected_counts']['registered_routines'], next_id + 1)
        after_bindings = inv.read_json(self.bindings_path)
        added = next(row for row in after_bindings['bindings'] if row['routine_id'] == next_id)
        self.assertEqual(added['routine_name'], 'TestRefreshRoutine')
        self.assertEqual(added['classification_status'], 'UNCLASSIFIED_MULTIPURPOSE_PRIMITIVE')
        self.assertIsNone(added['primary_family_id'])
        self.assertEqual(after_bindings['counts']['registered_routines'], next_id + 1)

        code, out, err = self.run_cli('--family-bindings', str(self.bindings_path), '--check')
        self.assertEqual(code, 0, err)
        self.assertIn('PASS_SOURCE_METADATA_ONLY', out)

    def test_refresh_pins_flag_removed_routine_and_target_guards(self):
        code, _, err = self.run_cli('--dry-run')
        self.assertEqual(code, 2)
        self.assertIn('REFRESH_PINS', err)

        code, _, err = self.run_cli('--accept-reviewed-counts')
        self.assertEqual(code, 2)
        self.assertIn('REFRESH_PINS', err)

        code, _, err = self.run_cli('--refresh-pins', '--check')
        self.assertEqual(code, 2)
        self.assertIn('REFRESH_PINS', err)

        code, _, err = self.run_cli('--refresh-pins', '--output', str(self.home / 'out.json'))
        self.assertEqual(code, 2)
        self.assertIn('REFRESH_PINS', err)

        special = self.root / inv.MODULES['Special']
        special.write_text('// symlink check\n' + special.read_text(encoding='utf-8'), encoding='utf-8')
        snap = self.contract_path.read_bytes()
        link = self.home / 'contract-link.json'
        link.symlink_to(self.contract_path)
        stdout, stderr = io.StringIO(), io.StringIO()
        with redirect_stdout(stdout), redirect_stderr(stderr):
            code = inv.main(['--source-root', str(self.root), '--contract', str(link), '--refresh-pins'])
        self.assertEqual(code, 2)
        self.assertIn('REFRESH_PINS', stderr.getvalue())
        self.assertEqual(self.contract_path.read_bytes(), snap)

        bad_bindings = inv.read_json(self.bindings_path)
        extra = copy.deepcopy(bad_bindings['bindings'][0])
        extra['routine_id'] = 999
        bad_bindings['bindings'].append(extra)
        self.bindings_path.write_text(inv.format_json(bad_bindings), encoding='utf-8')
        snap_bindings = self.bindings_path.read_bytes()
        code, _, err = self.run_cli('--family-bindings', str(self.bindings_path), '--refresh-pins')
        self.assertEqual(code, 2)
        self.assertIn('removed routine ID requires manual review', err)
        self.assertEqual(self.contract_path.read_bytes(), snap)
        self.assertEqual(self.bindings_path.read_bytes(), snap_bindings)

        (self.root / inv.REG).unlink()
        code, _, err = self.run_cli('--refresh-pins')
        self.assertEqual(code, 2)
        self.assertIn('SOURCE_FINGERPRINT_MISMATCH', err)
        self.assertEqual(self.contract_path.read_bytes(), snap)

    def test_refresh_pins_blocks_unreviewed_custom_slot_count_and_allows_annotation_only(self):
        # Control: annotation-only source drift (no expected_counts or routine_range change)
        # succeeds without --accept-reviewed-counts while surfacing the annotation review notice.
        room_obj = self.root / 'src/zelda3/dungeon/room_object.cc'
        room_obj.write_text(room_obj.read_text(encoding='utf-8') + '\n// reviewed annotation note\n', encoding='utf-8')
        code, out, err = self.run_cli('--family-bindings', str(self.bindings_path), '--refresh-pins', '--dry-run')
        self.assertEqual(code, 0, err)
        self.assertIn('--- a/contract.json', out)
        self.assertIn('REVIEW_REQUIRED: contract annotation lines in changed files', err)
        self.assertNotIn('REVIEW_REQUIRED: expected_counts', err)
        self.assertNotIn('REVIEW_REQUIRED: routine_range', err)

        code, _, err = self.run_cli('--family-bindings', str(self.bindings_path), '--refresh-pins')
        self.assertEqual(code, 0, err)
        self.assertIn('REFRESHED:', err)
        self.assertIn('REVIEW_REQUIRED: contract annotation lines in changed files', err)

        code, out, err = self.run_cli('--family-bindings', str(self.bindings_path), '--check')
        self.assertEqual(code, 0, err)
        self.assertIn('PASS_SOURCE_METADATA_ONLY', out)

        # Example: an unreviewed custom slot count change fails without --accept-reviewed-counts
        # and writes nothing until explicitly accepted.
        old_slots = inv.read_json(self.contract_path)['expected_counts']['custom_default_subtype_slots']
        custom = self.root / inv.CUSTOM
        text = custom.read_text(encoding='utf-8')
        anchor = '"furnace.bin",'
        self.assertIn(anchor, text)
        custom.write_text(text.replace(anchor, '"furnace.bin", "unreviewed.bin",', 1), encoding='utf-8')

        snap_contract = self.contract_path.read_bytes()
        snap_bindings = self.bindings_path.read_bytes()
        snap_profile = self.profile_path.read_bytes()
        expected_notice = f'REVIEW_REQUIRED: expected_counts custom_default_subtype_slots {old_slots}->{old_slots + 1}'

        code, out, err = self.run_cli('--family-bindings', str(self.bindings_path), '--refresh-pins', '--dry-run')
        self.assertEqual(code, 2, err)
        self.assertIn(f'"custom_default_subtype_slots": {old_slots + 1}', out)
        self.assertIn(expected_notice, err)
        self.assertIn('--accept-reviewed-counts', err)
        self.assertEqual(self.contract_path.read_bytes(), snap_contract)
        self.assertEqual(self.bindings_path.read_bytes(), snap_bindings)
        self.assertEqual(self.profile_path.read_bytes(), snap_profile)

        code, out, err = self.run_cli('--family-bindings', str(self.bindings_path), '--refresh-pins')
        self.assertEqual(code, 2, err)
        self.assertEqual(out, '')
        self.assertIn(expected_notice, err)
        self.assertIn('--accept-reviewed-counts', err)
        self.assertEqual(self.contract_path.read_bytes(), snap_contract)
        self.assertEqual(self.bindings_path.read_bytes(), snap_bindings)
        self.assertEqual(self.profile_path.read_bytes(), snap_profile)

        with self.assertRaisesRegex(inv.InventoryError, 'REFRESH_PINS'):
            inv.refresh_pins(self.root, self.contract_path, bindings_path=self.bindings_path, dry_run=False)
        self.assertEqual(self.contract_path.read_bytes(), snap_contract)

        code, _, err = self.run_cli('--family-bindings', str(self.bindings_path), '--refresh-pins',
                                    '--accept-reviewed-counts')
        self.assertEqual(code, 0, err)
        self.assertIn(expected_notice, err)
        self.assertEqual(inv.read_json(self.contract_path)['expected_counts']['custom_default_subtype_slots'],
                         old_slots + 1)

        code, out, err = self.run_cli('--family-bindings', str(self.bindings_path), '--check')
        self.assertEqual(code, 0, err)
        self.assertIn('PASS_SOURCE_METADATA_ONLY', out)

    def test_refresh_pins_preserves_profile_unicode_escaping(self):
        committed_profile = (TOOL.with_name('profiles') / 'oracle-sky-dungeon-family.json').read_text(encoding='utf-8')
        self.assertIn('\\u2013', committed_profile)
        self.assertNotIn('\u2013', committed_profile)
        self.assertIn('\\u2013', self.profile_path.read_text(encoding='utf-8'))
        self.assertNotIn('\u2013', self.profile_path.read_text(encoding='utf-8'))

        palette = self.root / 'src/app/editor/graphics/paletteset_editor_panel.cc'
        palette.write_text(palette.read_text(encoding='utf-8') + '\n// unicode escape check\n', encoding='utf-8')
        code, out, err = self.run_cli('--family-bindings', str(self.bindings_path), '--refresh-pins', '--dry-run')
        self.assertEqual(code, 0, err)
        self.assertIn('--- a/profile.json', out)
        self.assertNotIn('engine_constraints', out)
        self.assertNotIn('\u2013', out)

        code, _, err = self.run_cli('--family-bindings', str(self.bindings_path), '--refresh-pins')
        self.assertEqual(code, 0, err)
        after_ascii = self.profile_path.read_text(encoding='utf-8')
        self.assertIn('\\u2013', after_ascii)
        self.assertNotIn('\u2013', after_ascii)

        # Control: a profile file that already uses literal UTF-8 keeps literal UTF-8.
        self.profile_path.write_text(inv.format_json(inv.read_json(self.profile_path), ensure_ascii=False),
                                     encoding='utf-8')
        palette.write_text(palette.read_text(encoding='utf-8') + '\n// literal utf8 check\n', encoding='utf-8')
        code, out, err = self.run_cli('--family-bindings', str(self.bindings_path), '--refresh-pins')
        self.assertEqual(code, 0, err)
        self.assertNotIn('engine_constraints', out)
        after_utf8 = self.profile_path.read_text(encoding='utf-8')
        self.assertIn('\u2013', after_utf8)
        self.assertNotIn('\\u2013', after_utf8)

    def test_refresh_pins_warns_on_dirty_git_tree(self):
        porcelain = ' M src/zelda3/dungeon/room.cc\nR  old.cc -> src/zelda3/dungeon/room_object.cc\n'
        with patch.object(inv.subprocess, 'run',
                          return_value=subprocess.CompletedProcess(['git'], 0, stdout=porcelain, stderr='')):
            self.assertEqual(inv.dirty_tree_paths(self.root),
                             ['old.cc', 'src/zelda3/dungeon/room.cc', 'src/zelda3/dungeon/room_object.cc'])
        with patch.object(inv.subprocess, 'run',
                          return_value=subprocess.CompletedProcess(['git'], 128, stdout='', stderr='')):
            self.assertEqual(inv.dirty_tree_paths(self.root), [])

        with patch.object(inv, 'checkout_commit', return_value='deadbeef' * 5):
            with patch.object(inv, 'dirty_tree_paths', return_value=['src/zelda3/dungeon/room.cc']):
                code, _, err = self.run_cli('--family-bindings', str(self.bindings_path), '--refresh-pins', '--dry-run')
                self.assertEqual(code, 0, err)
                self.assertIn('WARNING:', err)
                self.assertIn('src/zelda3/dungeon/room.cc', err)
                self.assertIn('HEAD', err)

            with patch.object(inv, 'dirty_tree_paths', return_value=['README.md']):
                code, _, err = self.run_cli('--family-bindings', str(self.bindings_path), '--refresh-pins', '--dry-run')
                self.assertEqual(code, 0, err)
                self.assertIn('WARNING:', err)
                self.assertIn('dirty', err)
                self.assertIn('HEAD', err)

            with patch.object(inv, 'dirty_tree_paths', return_value=[]):
                code, _, err = self.run_cli('--family-bindings', str(self.bindings_path), '--refresh-pins', '--dry-run')
                self.assertEqual(code, 0, err)
                self.assertNotIn('WARNING:', err)


if __name__ == '__main__':
    unittest.main()
