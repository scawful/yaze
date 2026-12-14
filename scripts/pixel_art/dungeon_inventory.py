#!/usr/bin/env python3
"""Read pinned C++ metadata; emit portable dungeon inventory, never ROM or art data."""
from __future__ import annotations

import argparse
import ast
from collections import Counter
import copy
import difflib
import hashlib
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile

BASE = "src/zelda3/dungeon/"
REG = BASE + "draw_routines/draw_routine_registry.cc"
HDR = REG[:-2] + "h"
NAMES = BASE + "room_object.h"
PARSER = BASE + "object_parser.cc"
CUSTOM = BASE + "custom_object.cc"
MODULES = {name: BASE + "draw_routines/" + name.lower() + "_routines.cc"
           for name in ("Rightwards", "Downwards", "Diagonal", "Corner", "Special")}
DEFAULT_CONTRACT = Path(__file__).with_name("contracts") / "dungeon_inventory.sources.json"
STATUS = {"SOURCE_SEMANTICS", "SOURCE_NAMED_USE", "UNCLASSIFIED_MULTIPURPOSE_PRIMITIVE",
          "BASE_NO_DRAW_WITH_POSSIBLE_OVERRIDES", "EXTERNAL_CUSTOM_DATA_UNCLASSIFIED"}
NUM = r"(?:0x[0-9A-Fa-f]+|[0-9]+)"
VALUE = rf"(?:{NUM}|DrawRoutineIds::\w+)"


class InventoryError(ValueError):
    """Stable error code followed by a bounded explanation."""


def require(value, code, detail):
    if not value:
        raise InventoryError(f"{code}: {detail}")


def digest(data):
    return hashlib.sha256(data).hexdigest()


def unique_pairs(pairs):
    value = {}
    for key, item in pairs:
        require(key not in value, "DUPLICATE_JSON_KEY", key)
        value[key] = item
    return value


def read_json(path):
    try:
        return json.loads(Path(path).read_text(encoding="utf-8"), object_pairs_hook=unique_pairs)
    except (OSError, UnicodeError, json.JSONDecodeError) as error:
        raise InventoryError(f"JSON_INPUT: {Path(path).name}: {error.__class__.__name__}") from error


def uncomment(text):
    pattern = r'"(?:\\.|[^"\\])*"|\'(?:\\.|[^\'\\])*\'|//[^\n]*|/\*[\s\S]*?\*/'
    return re.sub(pattern, lambda m: ''.join('\n' if c == '\n' else ' ' for c in m[0])
                  if m[0].startswith(('//', '/*')) else m[0], text)


def close_at(text, start, opening='{', closing='}'):
    require(start < len(text) and text[start] == opening, "SOURCE_GRAMMAR", "missing opener")
    depth, quote, index = 0, None, start
    while index < len(text):
        char = text[index]
        if quote:
            if char == '\\':
                index += 2
                continue
            if char == quote:
                quote = None
        elif char in ('"', "'"):
            quote = char
        elif char == opening:
            depth += 1
        elif char == closing:
            depth -= 1
            if depth == 0:
                return index
        index += 1
    raise InventoryError("SOURCE_GRAMMAR: unterminated definition")


def chunks(text):
    """Outer comma fields, preserving nested lambda expressions and offsets."""
    last, stack, quote, index = 0, [], None, 0
    while index < len(text):
        char = text[index]
        if quote:
            if char == '\\':
                index += 2
                continue
            if char == quote:
                quote = None
        elif char in ('"', "'"):
            quote = char
        elif char in '([{':
            stack.append(char)
        elif char in ')]}':
            require(stack and stack.pop() == {')': '(', ']': '[', '}': '{'}[char],
                    "SOURCE_GRAMMAR", "unbalanced field")
        elif char == ',' and not stack:
            yield last, text[last:index]
            last = index + 1
        index += 1
    require(not stack and quote is None, "SOURCE_GRAMMAR", "unbalanced fields")
    if text[last:].strip():
        yield last, text[last:]


def relative_source(path):
    value = Path(path)
    require(isinstance(path, str) and not value.is_absolute() and '..' not in value.parts
            and path.startswith(BASE) and value.suffix in ('.cc', '.h'),
            "SOURCE_CONTRACT", "invalid source path")
    return path


class Sources:
    def __init__(self, root, contract, usdasm_root=None):
        self.root = Path(root).resolve()
        require(contract.get('schema_version') == 1 and
                contract.get('kind') == 'yaze-dungeon-inventory-source-contract',
                "SOURCE_CONTRACT", "unsupported contract")
        self.contract = contract
        self.raw, self.text, self.clean = {}, {}, {}
        failures = []
        for entry in contract['source_files']:
            name = relative_source(entry['path'])
            require(name not in self.raw, "SOURCE_CONTRACT", "duplicate source path")
            path = (self.root / name).resolve()
            require(path.is_relative_to(self.root), "SOURCE_CONTRACT", "source escapes root")
            try:
                self.raw[name] = path.read_bytes()
            except OSError:
                failures.append(name + ' (missing)')
                continue
            if digest(self.raw[name]) != entry['sha256']:
                failures.append(name)
        self.usdasm = None
        if usdasm_root is not None:
            pin = contract['optional_usdasm_source']
            require(pin['path'] == 'bank_01.asm', "SOURCE_CONTRACT", "unexpected external source")
            try:
                self.usdasm = (Path(usdasm_root) / 'bank_01.asm').read_bytes()
            except OSError:
                failures.append('usdasm/bank_01.asm (missing)')
            if self.usdasm is not None and digest(self.usdasm) != pin['sha256']:
                failures.append('usdasm/bank_01.asm')
        # No source parsing occurs until *all* fingerprints, including an opted-in
        # external source, pass. Parse only these captured immutable bytes below.
        require(not failures, "SOURCE_FINGERPRINT_MISMATCH", ', '.join(failures))
        try:
            self.text = {name: data.decode('utf-8') for name, data in self.raw.items()}
        except UnicodeError as error:
            raise InventoryError("SOURCE_GRAMMAR: source is not UTF-8") from error
        self.clean = {name: uncomment(text) for name, text in self.text.items()}

    def line(self, path, position):
        return self.text[path].count('\n', 0, position) + 1

    def ref(self, path, position, end=None):
        result = {'path': path, 'line': self.line(path, position)}
        if end is not None:
            result['end_line'] = self.line(path, end)
        return result

    def body(self, path, signature):
        text = self.clean[path]
        require(text.count(signature) == 1, "SOURCE_GRAMMAR", f"unique definition required: {signature}")
        start = text.index('{', text.index(signature))
        end = close_at(text, start)
        return text[start + 1:end], start + 1, end

    def array(self, path, pattern):
        matches = list(re.finditer(pattern, self.clean[path]))
        require(len(matches) == 1, "SOURCE_GRAMMAR", "unique array required")
        start = matches[0].end() - 1
        end = close_at(self.clean[path], start)
        return self.clean[path][start + 1:end], start + 1, end

    def check_refs(self, value):
        if isinstance(value, dict):
            if 'path' in value and 'line' in value:
                path = value['path']
                require(path in self.text and 1 <= value['line'] <= len(self.text[path].splitlines()),
                        "SOURCE_REFERENCE", path)
                require(value['line'] <= value.get('end_line', value['line']) <= len(self.text[path].splitlines()),
                        "SOURCE_REFERENCE", "invalid end line")
            for child in value.values():
                self.check_refs(child)
        elif isinstance(value, list):
            for child in value:
                self.check_refs(child)


def parse_constants(source):
    body, _, _ = source.body(HDR, 'namespace DrawRoutineIds {')
    constants, pos = {}, 0
    while body[pos:].strip():
        match = re.match(r'\s*constexpr int (\w+)\s*=\s*(' + NUM + r')\s*;', body[pos:])
        require(match, "SOURCE_GRAMMAR", "unsupported routine constant")
        require(match[1] not in constants, "DUPLICATE_CONSTANT", match[1])
        constants[match[1]] = int(match[2], 0) if match[2].startswith('0x') else int(match[2])
        pos += match.end()
    return constants


def number(value, constants):
    value = value.strip()
    if re.fullmatch(NUM, value):
        return int(value, 0) if value.startswith('0x') else int(value)
    if value.startswith('DrawRoutineIds::') and value.split('::')[-1] in constants:
        return constants[value.split('::')[-1]]
    raise InventoryError('SOURCE_GRAMMAR: unsupported numeric expression')


def parse_mappings(source, constants):
    body, start, _ = source.body(REG, 'void DrawRoutineRegistry::BuildObjectMapping()')
    clear = re.match(r'\s*object_to_routine_map_\.clear\(\);', body)
    require(clear, "SOURCE_GRAMMAR", "mapping clear required")
    pos, mappings = clear.end(), {}
    loop = re.compile(r'\s*for\s*\(int id\s*(?:=\s*(' + NUM + r')\s*;\s*id\s*<=\s*(' + NUM +
                      r')\s*;\s*id\+\+|:\s*\{([^}]+)\})\s*\)\s*\{\s*'
                      r'object_to_routine_map_\[id\]\s*=\s*(' + VALUE + r');\s*\}')
    literal = re.compile(r'\s*object_to_routine_map_\[(' + NUM + r')\]\s*=\s*(' + VALUE + r');')
    while body[pos:].strip():
        match = loop.match(body, pos)
        if match:
            if match[1]:
                low, high = number(match[1], constants), number(match[2], constants)
                require(0 <= low <= high < 4096, "SOURCE_GRAMMAR", "invalid mapping range")
                ids = range(low, high + 1)
            else:
                ids = [number(value, constants) for _, value in chunks(match[3])]
            rid = number(match[4], constants)
        else:
            match = literal.match(body, pos)
            require(match, "SOURCE_GRAMMAR", "unsupported mapping statement/control flow")
            ids, rid = [number(match[1], constants)], number(match[2], constants)
        # Reference the statement's first token, not preceding whitespace.
        token = pos + len(body[pos:match.end()]) - len(body[pos:match.end()].lstrip())
        end = match.end() if match.re is loop else None
        ref = source.ref(REG, start + token, start + end if end is not None else None)
        for oid in ids:
            require(oid not in mappings, "DUPLICATE_OBJECT_MAPPING", hex(oid))
            mappings[oid] = (rid, ref)
        pos = match.end()
    return mappings


def parse_routines(source, constants):
    body, _, _ = source.body(REG, 'void DrawRoutineRegistry::BuildRegistry()')
    expected = ('routines_.clear(); routine_map_.clear(); ' +
                ' '.join(f'draw_routines::Register{name}Routines(routines_);' for name in MODULES) +
                ' for (auto& info : routines_) { routine_map_[info.id] = &info; } BuildObjectMapping();')
    require(re.sub(r'\s+', '', body) == re.sub(r'\s+', '', expected),
            "SOURCE_GRAMMAR", "unsupported registry builder/module set")
    routines = {}
    allowed = {'id', 'name', 'function', 'draws_to_both_bgs', 'base_width', 'base_height', 'min_tiles', 'category'}
    for module, path in MODULES.items():
        body, start, _ = source.body(path, 'void Register' + module + 'Routines(')
        alias = re.match(r'\s*using Category = DrawRoutineInfo::Category;', body)
        pos = alias.end() if alias else 0
        while body[pos:].strip():
            match = re.compile(r'\s*registry\.push_back\(\s*DrawRoutineInfo\s*\{').match(body, pos)
            require(match, "SOURCE_GRAMMAR", f"unsupported registration statement/control flow in {module} at line {source.line(path, start + pos)}: {body[pos:pos + 65].strip()}")
            opening = match.end() - 1
            end = close_at(body, opening)
            suffix = re.match(r'\s*\)\s*;', body[end + 1:])
            require(suffix, "SOURCE_GRAMMAR", "registration terminator")
            fields = {}
            for offset, chunk in chunks(body[opening + 1:end]):
                field = re.fullmatch(r'\s*\.(\w+)\s*=\s*([\s\S]*?)\s*', chunk)
                require(field and field[1] in allowed, "SOURCE_GRAMMAR", "unknown registration field")
                require(field[1] not in fields, "SOURCE_GRAMMAR", "duplicate registration field")
                fields[field[1]] = (field[2], start + opening + 1 + offset)
            require(allowed - {'min_tiles'} <= fields.keys(), "SOURCE_GRAMMAR", "missing registration field")
            rid = number(fields['id'][0], constants)
            require(rid not in routines, "DUPLICATE_ROUTINE_ID", str(rid))
            fn = fields['function'][0]
            identifier = re.fullmatch(r'\w+', fn)
            # Function bodies are opaque metadata, not executed/interpreted C++.
            require(identifier or re.fullmatch(r'\[\]\s*\(const DrawContext& ctx\)\s*\{[\s\S]*\}', fn),
                    "SOURCE_GRAMMAR", "unsupported function metadata expression")
            definition = None
            if identifier:
                definitions = list(re.finditer(r'\bvoid\s+' + re.escape(fn) + r'\s*\(', source.clean[path]))
                require(len(definitions) == 1, "SOURCE_GRAMMAR", "routine function definition")
                definition = source.ref(path, definitions[0].start())
            if definition is None:
                definition = source.ref(path, fields['function'][1])
            require(fields['draws_to_both_bgs'][0] in ('true', 'false'), "SOURCE_GRAMMAR", "BG boolean")
            category_expr = fields['category'][0]
            category_match = re.fullmatch(r'(?:DrawRoutineInfo::Category|Category)::(Special|Rightwards|Downwards|Diagonal|Corner)', category_expr)
            require(category_match and (not category_expr.startswith('Category::') or alias),
                    "SOURCE_GRAMMAR", "routine category")
            category = category_match[1]
            require(re.fullmatch(r'"(?:\\.|[^"\\])*"', fields['name'][0]),
                    "SOURCE_GRAMMAR", "routine name string literal")
            token = pos + len(body[pos:match.end()]) - len(body[pos:match.end()].lstrip())
            routines[rid] = {
                'id': rid, 'symbol': next((key for key, value in constants.items() if value == rid), None),
                'name': json.loads(fields['name'][0]), 'category': category,
                'draws_to_both_bgs_metadata': fields['draws_to_both_bgs'][0] == 'true',
                'base_width_chars': number(fields['base_width'][0], constants),
                'base_height_chars': number(fields['base_height'][0], constants),
                'min_payload_words': number(fields.get('min_tiles', ('0',))[0], constants),
                'function': fn if identifier else '<inline lambda>',
                'registration_source': source.ref(path, start + token, start + end),
                'function_source': definition}
            pos = end + 1 + suffix.end()
    return routines


def string_array(source, path, pattern):
    body, start, end = source.array(path, pattern)
    values = []
    for offset, chunk in chunks(body):
        require(re.fullmatch(r'\s*"(?:\\.|[^"\\])*"\s*', chunk), "SOURCE_GRAMMAR", "unsupported string array")
        token = offset + len(chunk) - len(chunk.lstrip())
        values.append((json.loads(chunk), source.ref(path, start + token)))
    return values, source.ref(path, start - 1, end)


def condition(expression):
    text = ' '.join(expression.replace('&&', ' and ').replace('||', ' or ').split())
    try:
        tree = ast.parse(text, mode='eval')
    except SyntaxError as error:
        raise InventoryError('SOURCE_GRAMMAR: invalid count condition') from error
    allowed = (ast.Expression, ast.BoolOp, ast.And, ast.Or, ast.Compare, ast.Name,
               ast.Load, ast.Constant, ast.GtE, ast.LtE, ast.Eq, ast.Gt, ast.Lt, ast.NotEq)
    require(all(isinstance(node, allowed) for node in ast.walk(tree)), "SOURCE_GRAMMAR", "unsupported condition")
    require(all(not isinstance(node, ast.Name) or node.id == 'object_id' for node in ast.walk(tree)),
            "SOURCE_GRAMMAR", "unexpected condition variable")
    require(all(not isinstance(node, ast.Constant) or type(node.value) is int for node in ast.walk(tree)),
            "SOURCE_GRAMMAR", "noninteger condition constant")
    return tree.body


def matches(node, oid):
    if isinstance(node, ast.Name):
        return oid
    if isinstance(node, ast.Constant):
        return node.value
    if isinstance(node, ast.BoolOp):
        values = [matches(child, oid) for child in node.values]
        return all(values) if isinstance(node.op, ast.And) else any(values)
    if isinstance(node, ast.Compare):
        left = matches(node.left, oid)
        for operator, child in zip(node.ops, node.comparators):
            right = matches(child, oid)
            value = {ast.Eq: left == right, ast.NotEq: left != right,
                     ast.GtE: left >= right, ast.LtE: left <= right,
                     ast.Gt: left > right, ast.Lt: left < right}[type(operator)]
            if not value:
                return False
            left = right
        return True
    raise InventoryError('SOURCE_GRAMMAR: unexpected condition node')


def count_branches(source, typ):
    body, start, _ = source.body(PARSER, 'int ObjectParser::GetSubtype' + str(typ) + 'TileCount(')
    branches, pos = [], 0
    while body[pos:].strip():
        first = re.match(r'\s*if\s*\(', body[pos:])
        if first:
            opening = pos + first.end() - 1
            end = close_at(body, opening, '(', ')')
            tail = re.match(r'\s*\{\s*return\s+(' + NUM + r');\s*\}', body[end + 1:])
            require(tail, "SOURCE_GRAMMAR", "count branch must return one literal")
            token = pos + first[0].index('if')
            branches.append((condition(body[opening + 1:end]), int(tail[1], 0), source.ref(PARSER, start + token)))
            pos = end + 1 + tail.end()
            continue
        last = re.fullmatch(r'\s*return\s+(' + NUM + r');\s*', body[pos:])
        require(last, "SOURCE_GRAMMAR", "unconsumed count-function statements")
        return branches, (int(last[1], 0), source.ref(PARSER, start + pos + last[0].index('return')))
    raise InventoryError('SOURCE_GRAMMAR: count function lacks default')


def parse_counts(source):
    body, start, _ = source.array(PARSER, r'kSubtype1TileLengths\[0xF8\]\s*=\s*\{')
    values = []
    for offset, chunk in chunks(body):
        require(re.fullmatch(r'\s*' + NUM + r'\s*', chunk), "SOURCE_GRAMMAR", "count array literal")
        token = offset + len(chunk) - len(chunk.lstrip())
        values.append((int(chunk.strip(), 0), source.ref(PARSER, start + token)))
    require(len(values) == 248, "SOURCE_POPULATION", "subtype1 count array")
    helper, helper_start, _ = source.body(PARSER, 'static inline int GetSubtype1TileCount(int object_id)')
    expected = """int index = object_id & 0xFF;
      if (index < 0xF8) { int count = kSubtype1TileLengths[index];
        if (count > 0) { return count; }
        if (IsSubtype1LogicOnlyZeroTileObject(index)) { return 0; }
        return 8; } return 8;"""
    logic, _, _ = source.body(PARSER, 'static inline bool IsSubtype1LogicOnlyZeroTileObject(int object_id)')
    require(re.sub(r'\s+', '', helper) == re.sub(r'\s+', '', expected) and
            re.sub(r'\s+', '', logic) == 'intindex=object_id&0xFF;returnindex>=0xD3&&index<=0xD6;',
            "SOURCE_GRAMMAR", "unsupported subtype1 count helper")
    alias = helper_start + helper.rindex('return 8;')
    branches = {typ: count_branches(source, typ) for typ in (2, 3)}

    def lookup(oid, typ):
        if typ == 1:
            return values[oid] if oid < 248 else (8, source.ref(PARSER, alias))
        cases, default = branches[typ]
        return next(((value, ref) for expr, value, ref in cases if matches(expr, oid)), default)
    return lookup


def id_set(ranges):
    return {item for low, high in ranges for item in range(low, high + 1)}


def vanilla_reference(source, objects):
    if source.usdasm is None:
        return None
    text = source.usdasm.decode('utf-8')
    symbols, tables = {}, {}
    for match in re.finditer(r'^#?([A-Za-z_]\w*):\s*$', text, re.M):
        following = re.search(r'^#_([0-9A-F]{6}):', text[match.end():], re.M)
        if following:
            symbols[match[1]] = (following[1], text.count('\n', 0, match.start()) + 1)
    for match in re.finditer(r'^#_([0-9A-F]{6}):\s*dw\s+([^;\n]+)', text, re.M):
        tables[int(match[1], 16)] = (match[2].strip(), text.count('\n', 0, match.start()) + 1)
    for obj in objects:
        if not obj['room_stream_representable']:
            continue
        typ, oid = obj['subtype'], obj['id']
        index = oid if typ == 1 else oid - 0x100 if typ == 2 else oid - 0xF80
        routine_addr = (0x018200, 0x018470, 0x0185F0)[typ - 1] + index * 2
        data_addr = (0x018000, 0x0183F0, 0x0184F0)[typ - 1] + index * 2
        require(routine_addr in tables and data_addr in tables, "SOURCE_GRAMMAR", "vanilla pointer-table gap")
        label, table_line = tables[routine_addr]
        require(label in symbols, "SOURCE_GRAMMAR", "vanilla label missing")
        obj['vanilla_disassembly'] = {
            'routine_table_cpu': f'{routine_addr:06X}', 'routine_label': label,
            'routine_cpu': symbols[label][0], 'routine_table_line': table_line,
            'routine_definition_line': symbols[label][1], 'tile_data_table_cpu': f'{data_addr:06X}',
            'tile_data_expression': tables[data_addr][0], 'tile_data_table_line': tables[data_addr][1],
            'asm_object_number': f'0x{oid if typ != 3 else 0x200 + index:03X}'}
    return source.contract['optional_usdasm_source']


def checkout_commit(root):
    result = subprocess.run(['git', '-C', str(root), 'rev-parse', 'HEAD'], text=True,
                            stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, check=False)
    return result.stdout.strip() if result.returncode == 0 else None


def dirty_tree_paths(root):
    try:
        result = subprocess.run(
            ['git', '-C', str(root), '-c', 'core.quotepath=false', 'status', '--porcelain', '--untracked-files=no'],
            text=True, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, check=False)
    except OSError:
        return []
    if result.returncode != 0:
        return []
    paths = []
    for line in result.stdout.splitlines():
        if len(line) < 4:
            continue
        entry = line[3:]
        if ' -> ' in entry:
            old_path, new_path = entry.split(' -> ', 1)
            paths.extend([old_path, new_path])
        else:
            paths.append(entry)
    return sorted(set(paths))


def _build_inventory_from_contract(source_root, contract, usdasm_root=None, *, enforce_population=True):
    source = Sources(source_root, contract, usdasm_root)
    constants = parse_constants(source)
    custom_lookup, _, _ = source.body(REG, 'int DrawRoutineRegistry::GetRoutineIdForObject(\n    int16_t object_id, bool custom_objects_enabled)')
    expected_lookup = """if (object_id == 0x31 || object_id == 0x32 || object_id == 0x54) {
      return custom_objects_enabled ? DrawRoutineIds::kCustomObject : DrawRoutineIds::kNothing;
      } auto it = object_to_routine_map_.find(object_id);
      if (it != object_to_routine_map_.end()) { return it->second; } return -1;"""
    require(re.sub(r'\s+', '', custom_lookup) == re.sub(r'\s+', '', expected_lookup) and
            contract['custom_family_ids'] == [0x31, 0x32, 0x54],
            "SOURCE_GRAMMAR", "unsupported custom lookup semantics")
    mappings = parse_mappings(source, constants)
    routines = parse_routines(source, constants)
    require(set(mappings) == id_set(contract['registry_ranges']), "SOURCE_POPULATION", "registry ID set")
    if enforce_population:
        require(set(routines) == id_set([contract['routine_range']]), "SOURCE_POPULATION", "routine ID set")
    else:
        require(routines and set(routines) == set(range(len(routines))), "SOURCE_POPULATION", "non-contiguous routine ID set")
    require(not ({rid for rid, _ in mappings.values()} - routines.keys()), "SOURCE_POPULATION", "unregistered mapping")
    names, name_counts = {}, {}
    for typ, base in ((1, 0), (2, 0x100), (3, 0xF80)):
        values, _ = string_array(source, NAMES, r'Type' + str(typ) + r'RoomObjectNames\[\]\s*=\s*\{')
        name_counts[str(typ)] = len(values)
        names.update({base + index: value for index, value in enumerate(values)})
    valid = id_set(contract['serializable_ranges'])
    require(set(names) == valid, "SOURCE_POPULATION", "canonical name/stream ID set")
    annotations = contract['annotations']
    source.check_refs(annotations)
    count = parse_counts(source)
    objects = []
    for oid, (rid, ref) in sorted(mappings.items()):
        typ = 1 if oid < 0x100 else 2 if oid < 0x200 else 3
        words, words_ref = count(oid, typ)
        objects.append({
            'id': oid, 'hex': f'0x{oid:03X}', 'subtype': typ,
            'name': names.get(oid, (f'Unknown Type1 (0x{oid:02X})', None))[0],
            'name_source': names.get(oid, (None, None))[1], 'room_stream_representable': oid in valid,
            'status': 'stream-representable' if oid in valid else 'registry-only-alias-rejected-by-save-validator',
            'routine_id_default': rid, 'routine_name_default': routines[rid]['name'],
            'routine_id_custom_enabled': 130 if oid in contract['custom_family_ids'] else rid,
            'mapping_source': ref, 'parser_payload_word_count': words,
            'parser_payload_count_source': words_ref,
            'dispatch_exception_keys': [item['key'] for item in annotations['dispatch_exceptions'] if oid in item['ids']],
            'actual_character_usage': 'NOT_MEASURED', 'vanilla_disassembly': None})
    custom = []
    for oid, symbol in ((0x31, 'kSubtype1Filenames'), (0x32, 'kSubtype2Filenames'), (0x54, 'kSubtype54Filenames')):
        values, array_ref = string_array(source, CUSTOM, re.escape(symbol) + r'\s*=\s*\{')
        # Preserve the audit's declaration reference, not just the initializer.
        array_ref['line'] = source.line(CUSTOM, source.clean[CUSTOM].index(symbol))
        custom.append({'id': oid, 'hex': f'0x{oid:03X}', 'default_routine': 38, 'enabled_routine': 130,
                       'default_slots': [{'subtype': index, 'filename': value[0]} for index, value in enumerate(values)],
                       'source': array_ref,
                       'tile_word_transform': 'source_word==0 remains no-op; otherwise OR0x0300' if oid == 0x54
                       else 'nonzero source tile word unchanged'})
    used = {obj['routine_id_default'] for obj in objects}
    enabled = {obj['routine_id_custom_enabled'] for obj in objects}
    counts = {'mapped_registry_objects': len(objects), 'room_stream_representable_objects': len(valid),
              'registry_only_aliases': len(objects) - len(valid), 'name_array_counts': name_counts,
              'registered_routines': len(routines), 'default_mapping_routines_used': len(used),
              'custom_enabled_mapping_routines_used': len(enabled), 'unregistered_mapped_routine_ids': sorted(used - routines.keys()),
              'registered_not_used_by_default_mapping': sorted(routines.keys() - used),
              'mapped_to_nothing_default': sum(obj['routine_id_default'] == 38 for obj in objects),
              'canonical_stream_unmapped_ids': sorted(valid - mappings.keys()),
              'unmapped_metadata_range_within_12bit': {'first': '0x140', 'last': '0xF7F', 'count': 3648},
              'custom_runtime_families': len(custom), 'custom_default_subtype_slots': sum(len(item['default_slots']) for item in custom)}
    if enforce_population:
        require(counts == contract['expected_counts'], "SOURCE_POPULATION", "counts differ from reviewed contract")
    inventory = {'schema_version': 1, 'kind': 'portable-source-backed-dungeon-object-metadata-inventory',
                 'source_root': '.', 'source_repository': 'yaze', 'source_commit': contract['source_commit'],
                 'checkout_commit': checkout_commit(source.root), 'source_files': contract['source_files'],
                 'method': 'Pinned source metadata; complete finite mapping/registration/array/count grammar; reviewed dispatcher annotations. No C++ execution, ROM or artwork reads.',
                 'counts': counts, **annotations, 'custom_families': custom,
                 'routines': [routines[rid] for rid in sorted(routines)], 'objects': objects,
                 'vanilla_disassembly_source': vanilla_reference(source, objects),
                 'layer_semantics': {'YazeBG1': '$7E2000 / hardware BG2', 'YazeBG2': '$7E4000 / hardware BG1',
                                     'rule': 'BothBG metadata, ordered stream list, fixed/mixed dispatcher routing, flags and context all matter; names alone do not establish layer coverage.'},
                 'actual_character_usage': 'NOT_MEASURED'}
    source.check_refs(inventory)
    return inventory


def build_inventory(source_root, contract_path=DEFAULT_CONTRACT, usdasm_root=None):
    return _build_inventory_from_contract(source_root, read_json(contract_path), usdasm_root)


def validate_profile(profile, source_root, usdasm_root=None):
    """Check profile provenance and draft ID accounting, not pixel or hardware parity."""
    require(profile.get('schema_version') == 1, "FAMILY_PROFILE", "unsupported profile")
    roots = {'yaze': Path(source_root).resolve()}
    if usdasm_root is not None:
        roots['usdasm'] = Path(usdasm_root).resolve()
    checked, unbound, cached = Counter(), [], {}
    sources = profile['sources']
    require(isinstance(sources, dict) and sources, "FAMILY_PROFILE", "source references required")
    for ref_id, item in sources.items():
        root_name, relative = item['root'], Path(item['path'])
        require(root_name in ('yaze', 'usdasm') and not relative.is_absolute() and
                '..' not in relative.parts, "FAMILY_PROFILE", "invalid source root/path")
        require((root_name == 'yaze' and relative.as_posix().startswith('src/') and relative.suffix in ('.cc', '.h')) or
                (root_name == 'usdasm' and relative.as_posix() == 'bank_01.asm'),
                "FAMILY_PROFILE", "unsupported profile source")
        require(re.fullmatch(r'[0-9a-f]{64}', item['sha256']), "FAMILY_PROFILE", "invalid source hash")
        low, high = item['lines']
        require(type(low) is int and type(high) is int and 1 <= low <= high,
                "FAMILY_PROFILE", "invalid source line range")
        if root_name not in roots:
            unbound.append(ref_id)
            continue
        key = (root_name, relative.as_posix())
        if key not in cached:
            path = (roots[root_name] / relative).resolve()
            require(path.is_relative_to(roots[root_name]), "FAMILY_PROFILE", "source escapes root")
            try:
                cached[key] = path.read_bytes()
            except OSError as error:
                raise InventoryError('FAMILY_SOURCE_MISMATCH: missing ' + relative.as_posix()) from error
        data = cached[key]
        require(digest(data) == item['sha256'], "FAMILY_SOURCE_MISMATCH", relative.as_posix())
        require(high <= len(data.decode('utf-8').splitlines()), "FAMILY_PROFILE", "source range exceeds file")
        checked[root_name] += 1

    def refs(value):
        if isinstance(value, dict):
            for key, child in value.items():
                if key == 'source_refs':
                    require(isinstance(child, list) and set(child) <= sources.keys(),
                            "FAMILY_PROFILE", "unknown source reference ID")
                refs(child)
        elif isinstance(value, list):
            for child in value:
                refs(child)
    refs(profile)
    families = profile['families']
    ids = {item['id'] for item in families}
    require(len(ids) == len(families) == 24, "FAMILY_PROFILE", "expected24 unique family IDs")
    modules = profile['draft_modules']
    module_ids = {item['id'] for item in modules}
    modules_by_id = {item['id']: item for item in modules}
    require(len(module_ids) == len(modules), "FAMILY_PROFILE", "duplicate draft module ID")
    for family in families:
        require(set(family['draft_modules']) <= module_ids and family['source_refs'],
                "FAMILY_PROFILE", "family module/source references required")
        require(all(family['id'] in modules_by_id[mid]['family_ids'] for mid in family['draft_modules']),
                "FAMILY_PROFILE", "family/module backlink mismatch")
        require(family['engine_status'] == 'UNMAPPED_UNVERIFIED' and
                family['art_status'] in ('DRAWN_SAMPLES_ONLY', 'MISSING'),
                "FAMILY_PROFILE", "unverified family statuses required")
    for module in modules:
        require(module['family_ids'] and set(module['family_ids']) <= ids,
                "FAMILY_PROFILE", "unknown draft module family")
        require(module['engine_status'] == 'UNMAPPED_UNVERIFIED' and module['join_status'] == 'UNVERIFIED' and
                module['art_status'] == 'DRAWN', "FAMILY_PROFILE", "draft status mismatch")
        require(all(module['id'] in family['draft_modules'] for family in families
                    if family['id'] in module['family_ids']), "FAMILY_PROFILE", "module/family backlink mismatch")
    palettes = profile['palette_contract']
    bindings = palettes['per_family_bindings']
    require(len(bindings) == len(ids) and {item['family_id'] for item in bindings} == ids,
            "FAMILY_PROFILE", "one palette binding per family required")
    unallocated = ('palette_set', 'main_palette_id', 'tilemap_bank', 'sheet_slot', 'half', 'index_to_cgram')
    require(not palettes['production_palette_sets'] and all(item['status'] == 'UNALLOCATED' and
            all(item[key] is None for key in unallocated) for item in bindings),
            "FAMILY_PROFILE", "production palette remains unallocated")
    budget = profile['tile_budget']
    require(budget['status'] == 'UNALLOCATED' and budget['production_max_characters'] is None and
            budget['production_max_unique_characters'] is None,
            "FAMILY_PROFILE", "production tile budget remains unallocated")
    return {'status': 'PASS_SOURCE_REFS_AND_DRAFT_IDS_ONLY', 'checked_yaze_source_refs': checked['yaze'],
            'checked_usdasm_source_refs': checked['usdasm'], 'unbound_optional_usdasm_refs': unbound,
            'families': len(ids), 'draft_modules': len(module_ids), 'production_palette_bindings': 'UNALLOCATED',
            'actual_character_usage': 'NOT_MEASURED'}


def _validate_families_data(inventory, data, profile, source_root=None, usdasm_root=None):
    require(data.get('schema_version') == 1 and data.get('kind') == 'routine_to_style_family_accounting',
            "FAMILY_BINDING", "unsupported bindings")
    require(data.get('source_commit') == inventory['source_commit'] and data.get('source_files') == inventory['source_files'],
            "FAMILY_SOURCE_MISMATCH", "binding source provenance differs")
    profile_result = validate_profile(profile, source_root or Path(__file__).resolve().parents[2], usdasm_root)
    families = profile['families']
    ids = {item['id'] for item in families}
    rows = {}
    routines = {row['id']: row for row in inventory['routines']}
    for row in data['bindings']:
        rid = row['routine_id']
        require(rid not in rows and rid in routines, "FAMILY_BINDING", "duplicate/unknown routine ID")
        require(row['routine_name'] == routines[rid]['name'], "FAMILY_BINDING", "routine name mismatch")
        require(row['classification_status'] in STATUS, "FAMILY_BINDING", "unknown classification status")
        require(row['primary_family_id'] is None or row['primary_family_id'] in ids, "FAMILY_BINDING", "unknown primary family")
        require(set(row['secondary_family_ids']) <= ids and
                len(set(row['secondary_family_ids'])) == len(row['secondary_family_ids']),
                "FAMILY_BINDING", "unknown/duplicate secondary family")
        require(row['classification_status'] not in ('SOURCE_SEMANTICS', 'SOURCE_NAMED_USE') or
                row['primary_family_id'] in ids, "FAMILY_BINDING", "source classification needs a family")
        expected_source = {'function': routines[rid]['function'], 'definition': routines[rid]['function_source'],
                           'registration': routines[rid]['registration_source'], 'source_commit': inventory['source_commit']}
        require(row['source_basis'] == expected_source, "FAMILY_BINDING", "routine source metadata mismatch")
        expected_exceptions = {key for obj in inventory['objects']
                               if obj['routine_id_default'] == rid or obj['routine_id_custom_enabled'] == rid
                               for key in obj['dispatch_exception_keys']}
        require(set(row['dispatch_exception_keys']) == expected_exceptions, "FAMILY_BINDING", "dispatch exception union mismatch")
        for field, key, serializable in [('default_object_ids', 'routine_id_default', False),
                                         ('custom_enabled_object_ids', 'routine_id_custom_enabled', False),
                                         ('default_serializable_object_ids', 'routine_id_default', True)]:
            expected = [obj['id'] for obj in inventory['objects'] if obj[key] == rid
                        and (not serializable or obj['room_stream_representable'])]
            if field in row:
                require(row[field] == expected, "FAMILY_BINDING", field + ' mismatch')
        require(row.get('actual_character_usage', data.get('actual_character_usage')) == 'NOT_MEASURED', "FAMILY_BINDING", "character usage must remain unmeasured")
        rows[rid] = row
    require(rows.keys() == routines.keys(), "FAMILY_BINDING", "missing routine bindings")
    for obj in inventory['objects']:
        require(obj['routine_id_default'] in rows and obj['routine_id_custom_enabled'] in rows,
                "FAMILY_BINDING", "unresolved object route")
    expected_counts = {'registered_routines': len(rows), 'objects_joined': len(inventory['objects']),
                       'serializable_objects_joined': sum(obj['room_stream_representable'] for obj in inventory['objects'])}
    require(all(data['counts'].get(key) == value for key, value in expected_counts.items()),
            "FAMILY_BINDING", "declared join counts differ")
    if 'classification_statuses' in data['counts']:
        require(dict(Counter(row['classification_status'] for row in rows.values())) == data['counts']['classification_statuses'],
                "FAMILY_BINDING", "classification counts differ")
    return {'status': 'PASS_METADATA_JOIN_ONLY', **expected_counts, 'custom_enabled_objects_joined': len(inventory['objects']),
            'families': len(ids), 'profile_validation': profile_result, 'actual_character_usage': 'NOT_MEASURED'}


def validate_families(inventory, bindings_path, profile_path=None, source_root=None, usdasm_root=None):
    bindings_path = Path(bindings_path)
    data = read_json(bindings_path)
    require(data.get('schema_version') == 1 and data.get('kind') == 'routine_to_style_family_accounting',
            "FAMILY_BINDING", "unsupported bindings")
    require(data.get('source_commit') == inventory['source_commit'] and data.get('source_files') == inventory['source_files'],
            "FAMILY_SOURCE_MISMATCH", "binding source provenance differs")
    profile = read_json(profile_path or bindings_path.parent / data['family_profile'])
    return _validate_families_data(inventory, data, profile, source_root, usdasm_root)


def publish(output, payload, source_root):
    output = Path(output).absolute()
    require(output.suffix == '.json', "OUTPUT_PATH", "output must be a JSON artifact")
    require(not output.resolve().is_relative_to(Path(source_root).resolve()), "OUTPUT_PATH", "output inside source tree refused")
    require(output.parent.is_dir(), "OUTPUT_PATH", "parent directory must already exist")
    try:
        # Exclusive creation rejects existing files, symlinks, and output races.
        with output.open('xb') as stream:
            stream.write(payload)
    except FileExistsError as error:
        raise InventoryError('OUTPUT_EXISTS: choose a fresh artifact path') from error


def format_json(data, *, ensure_ascii=None, reference_text=None):
    if ensure_ascii is None:
        ensure_ascii = True if reference_text is None else reference_text.isascii()
    return json.dumps(data, indent=2, ensure_ascii=ensure_ascii) + '\n'


def _diff_label(path, source_root):
    resolved = Path(path).resolve()
    root = Path(source_root).resolve()
    return resolved.relative_to(root).as_posix() if resolved.is_relative_to(root) else Path(path).name


def _atomic_write_text(path, text):
    target = Path(path)
    require(target.is_file() and not target.is_symlink() and target.suffix == '.json',
            "REFRESH_PINS", "pin target must be an existing regular JSON file")
    mode = target.stat().st_mode & 0o777
    data = text.encode('utf-8')
    fd, tmp_name = tempfile.mkstemp(prefix=f'.{target.name}.', suffix='.tmp', dir=str(target.parent))
    tmp_path = Path(tmp_name)
    try:
        with os.fdopen(fd, 'wb') as stream:
            stream.write(data)
        os.chmod(tmp_path, mode)
        os.replace(tmp_path, target)
    except BaseException:
        try:
            tmp_path.unlink(missing_ok=True)
        except OSError:
            pass
        raise


def _changed_annotation_refs(value, changed_sources, out):
    if isinstance(value, dict):
        if 'path' in value and 'line' in value and value['path'] in changed_sources:
            out.append((value['path'], value['line']))
        for child in value.values():
            _changed_annotation_refs(child, changed_sources, out)
    elif isinstance(value, list):
        for child in value:
            _changed_annotation_refs(child, changed_sources, out)


def _diff_reviewed_counts(old_contract, new_contract):
    changes = []
    old_range = old_contract.get('routine_range')
    new_range = new_contract.get('routine_range')
    if old_range != new_range:
        changes.append(('routine_range', old_range, new_range))
    old_counts = old_contract.get('expected_counts') or {}
    new_counts = new_contract.get('expected_counts') or {}
    seen = set()
    for key in list(new_counts.keys()) + list(old_counts.keys()):
        if key in seen:
            continue
        seen.add(key)
        old_val = old_counts.get(key)
        new_val = new_counts.get(key)
        if old_val != new_val:
            changes.append((f'expected_counts {key}', old_val, new_val))
    return changes


def _format_count_review_notices(changed_counts):
    return [f'REVIEW_REQUIRED: {label} {old}->{new}' for label, old, new in changed_counts]


def _refresh_contract_data(source_root, contract, usdasm_root=None):
    require(contract.get('schema_version') == 1 and
            contract.get('kind') == 'yaze-dungeon-inventory-source-contract',
            "SOURCE_CONTRACT", "unsupported contract")
    root = Path(source_root).resolve()
    refreshed = copy.deepcopy(contract)
    seen, missing, changed_sources = set(), [], set()
    for entry in refreshed['source_files']:
        name = relative_source(entry['path'])
        require(name not in seen, "SOURCE_CONTRACT", "duplicate source path")
        seen.add(name)
        path = (root / name).resolve()
        require(path.is_relative_to(root), "SOURCE_CONTRACT", "source escapes root")
        try:
            raw = path.read_bytes()
        except OSError:
            missing.append(name + ' (missing)')
            continue
        new_sha = digest(raw)
        if new_sha != entry['sha256']:
            changed_sources.add(name)
            entry['sha256'] = new_sha
    if usdasm_root is not None:
        pin = refreshed['optional_usdasm_source']
        require(pin['path'] == 'bank_01.asm', "SOURCE_CONTRACT", "unexpected external source")
        try:
            raw = (Path(usdasm_root) / 'bank_01.asm').read_bytes()
        except OSError:
            missing.append('usdasm/bank_01.asm (missing)')
        else:
            new_sha = digest(raw)
            if new_sha != pin['sha256']:
                changed_sources.add('usdasm/bank_01.asm')
                pin['sha256'] = new_sha
            usdasm_commit = checkout_commit(usdasm_root)
            if usdasm_commit is not None:
                pin['source_commit'] = usdasm_commit
    require(not missing, "SOURCE_FINGERPRINT_MISMATCH", ', '.join(missing))
    commit = checkout_commit(root)
    if commit is not None:
        refreshed['source_commit'] = commit
    provisional = _build_inventory_from_contract(root, refreshed, usdasm_root, enforce_population=False)
    routine_ids = [row['id'] for row in provisional['routines']]
    refreshed['routine_range'] = [routine_ids[0], routine_ids[-1]]
    refreshed['expected_counts'] = copy.deepcopy(provisional['counts'])
    inventory = _build_inventory_from_contract(root, refreshed, usdasm_root, enforce_population=True)
    changed_annotations = []
    _changed_annotation_refs(refreshed['annotations'], changed_sources, changed_annotations)
    changed_counts = _diff_reviewed_counts(contract, refreshed)
    return refreshed, inventory, changed_sources, changed_annotations, changed_counts


def _refresh_profile_data(profile, source_root, usdasm_root=None):
    require(profile.get('schema_version') == 1, "FAMILY_PROFILE", "unsupported profile")
    refreshed = copy.deepcopy(profile)
    roots = {'yaze': Path(source_root).resolve()}
    if usdasm_root is not None:
        roots['usdasm'] = Path(usdasm_root).resolve()
    commit = checkout_commit(roots['yaze'])
    if (commit is not None and isinstance(refreshed.get('source_roots'), dict) and
            isinstance(refreshed['source_roots'].get('yaze'), dict)):
        refreshed['source_roots']['yaze']['commit'] = commit
    sources = refreshed['sources']
    require(isinstance(sources, dict) and sources, "FAMILY_PROFILE", "source references required")
    cached, changed_refs = {}, []
    for ref_id, item in sources.items():
        root_name, relative = item['root'], Path(item['path'])
        require(root_name in ('yaze', 'usdasm') and not relative.is_absolute() and
                '..' not in relative.parts, "FAMILY_PROFILE", "invalid source root/path")
        require((root_name == 'yaze' and relative.as_posix().startswith('src/') and relative.suffix in ('.cc', '.h')) or
                (root_name == 'usdasm' and relative.as_posix() == 'bank_01.asm'),
                "FAMILY_PROFILE", "unsupported profile source")
        low, high = item['lines']
        require(type(low) is int and type(high) is int and 1 <= low <= high,
                "FAMILY_PROFILE", "invalid source line range")
        if root_name not in roots:
            continue
        key = (root_name, relative.as_posix())
        if key not in cached:
            path = (roots[root_name] / relative).resolve()
            require(path.is_relative_to(roots[root_name]), "FAMILY_PROFILE", "source escapes root")
            try:
                cached[key] = path.read_bytes()
            except OSError as error:
                raise InventoryError('FAMILY_SOURCE_MISMATCH: missing ' + relative.as_posix()) from error
        data = cached[key]
        new_sha = digest(data)
        if new_sha != item['sha256']:
            changed_refs.append((ref_id, relative.as_posix(), list(item['lines'])))
            item['sha256'] = new_sha
        try:
            line_count = len(data.decode('utf-8').splitlines())
        except UnicodeError as error:
            raise InventoryError("FAMILY_PROFILE: source is not UTF-8") from error
        require(high <= line_count, "FAMILY_PROFILE", "source range exceeds file")
    validate_profile(refreshed, roots['yaze'], usdasm_root)
    return refreshed, changed_refs


def _refresh_bindings_data(inventory, data, profile, source_root, usdasm_root=None):
    require(data.get('schema_version') == 1 and data.get('kind') == 'routine_to_style_family_accounting',
            "FAMILY_BINDING", "unsupported bindings")
    refreshed = copy.deepcopy(data)
    refreshed['source_commit'] = inventory['source_commit']
    refreshed['source_files'] = copy.deepcopy(inventory['source_files'])
    routines = {row['id']: row for row in inventory['routines']}
    existing_ids = set()
    for row in refreshed['bindings']:
        rid = row['routine_id']
        require(rid not in existing_ids, "FAMILY_BINDING", f"duplicate routine ID: {rid}")
        require(rid in routines, "FAMILY_BINDING", f"removed routine ID requires manual review: {rid}")
        existing_ids.add(rid)
        routine = routines[rid]
        row['routine_name'] = routine['name']
        row['source_basis'] = {'function': routine['function'], 'definition': routine['function_source'],
                               'registration': routine['registration_source'], 'source_commit': inventory['source_commit']}
        row['dispatch_exception_keys'] = sorted({key for obj in inventory['objects']
                                                 if obj['routine_id_default'] == rid or obj['routine_id_custom_enabled'] == rid
                                                 for key in obj['dispatch_exception_keys']})
        for field, key, serializable in [('default_object_ids', 'routine_id_default', False),
                                         ('custom_enabled_object_ids', 'routine_id_custom_enabled', False),
                                         ('default_serializable_object_ids', 'routine_id_default', True)]:
            if field in row:
                row[field] = [obj['id'] for obj in inventory['objects'] if obj[key] == rid
                              and (not serializable or obj['room_stream_representable'])]
    new_ids = sorted(routines.keys() - existing_ids)
    for rid in new_ids:
        routine = routines[rid]
        exceptions = sorted({key for obj in inventory['objects']
                             if obj['routine_id_default'] == rid or obj['routine_id_custom_enabled'] == rid
                             for key in obj['dispatch_exception_keys']})
        refreshed['bindings'].append({
            'routine_id': rid,
            'routine_name': routine['name'],
            'classification_status': 'UNCLASSIFIED_MULTIPURPOSE_PRIMITIVE',
            'primary_family_id': None,
            'secondary_family_ids': [],
            'rationale': 'Newly registered routine added by --refresh-pins; requires reviewed art-family classification.',
            'source_basis': {'function': routine['function'], 'definition': routine['function_source'],
                             'registration': routine['registration_source'], 'source_commit': inventory['source_commit']},
            'dispatch_exception_keys': exceptions,
        })
    counts = refreshed['counts']
    counts['registered_routines'] = len(refreshed['bindings'])
    counts['objects_joined'] = len(inventory['objects'])
    counts['serializable_objects_joined'] = sum(obj['room_stream_representable'] for obj in inventory['objects'])
    if 'classification_statuses' in counts:
        actual = Counter(row['classification_status'] for row in refreshed['bindings'])
        ordered = {key: actual[key] for key in counts['classification_statuses'] if key in actual}
        for key, value in actual.items():
            if key not in ordered:
                ordered[key] = value
        counts['classification_statuses'] = ordered
    validation = _validate_families_data(inventory, refreshed, profile, source_root, usdasm_root)
    return refreshed, new_ids, validation


def _write_pin_updates(updates):
    for target, old_text, new_text in updates:
        if new_text != old_text:
            require(target.is_file() and not target.is_symlink() and target.suffix == '.json',
                    "REFRESH_PINS", "pin target must be an existing regular JSON file")
    for target, old_text, new_text in updates:
        if new_text != old_text:
            _atomic_write_text(target, new_text)


def _refresh_pins_plan(source_root, contract_path=DEFAULT_CONTRACT, usdasm_root=None,
                       bindings_path=None, profile_path=None, *, dry_run=False):
    contract_path = Path(contract_path)
    contract = read_json(contract_path)
    old_contract_text = contract_path.read_text(encoding='utf-8')
    refreshed_contract, inventory, changed_sources, changed_annotations, changed_counts = _refresh_contract_data(
        source_root, contract, usdasm_root)
    pinned_paths = {relative_source(entry['path']) for entry in refreshed_contract['source_files']}
    updates = [(contract_path, old_contract_text, format_json(refreshed_contract, reference_text=old_contract_text))]
    new_routines, changed_profile_refs, family_validation = [], [], None
    if bindings_path is not None:
        bindings_path = Path(bindings_path)
        bindings_data = read_json(bindings_path)
        require(bindings_data.get('schema_version') == 1 and
                bindings_data.get('kind') == 'routine_to_style_family_accounting',
                "FAMILY_BINDING", "unsupported bindings")
        old_bindings_text = bindings_path.read_text(encoding='utf-8')
        resolved_profile_path = Path(profile_path) if profile_path else bindings_path.parent / bindings_data['family_profile']
        profile_data = read_json(resolved_profile_path)
        old_profile_text = resolved_profile_path.read_text(encoding='utf-8')
        refreshed_profile, changed_profile_refs = _refresh_profile_data(profile_data, source_root, usdasm_root)
        pinned_paths.update(
            Path(item['path']).as_posix()
            for item in refreshed_profile['sources'].values()
            if item['root'] == 'yaze'
        )
        refreshed_bindings, new_routines, family_validation = _refresh_bindings_data(
            inventory, bindings_data, refreshed_profile, source_root, usdasm_root)
        updates.append((bindings_path, old_bindings_text, format_json(refreshed_bindings, reference_text=old_bindings_text)))
        updates.append((resolved_profile_path, old_profile_text, format_json(refreshed_profile, reference_text=old_profile_text)))
    dirty_tree_files = dirty_tree_paths(source_root) if checkout_commit(source_root) is not None else []
    dirty_pinned_files = sorted(path for path in dirty_tree_files if path in pinned_paths)
    if usdasm_root is not None and checkout_commit(usdasm_root) is not None:
        usdasm_dirty = dirty_tree_paths(usdasm_root)
        if 'bank_01.asm' in usdasm_dirty:
            dirty_pinned_files = sorted(set(dirty_pinned_files) | {'usdasm/bank_01.asm'})
        dirty_tree_files = sorted(set(dirty_tree_files) | {f'usdasm/{path}' for path in usdasm_dirty})
    diffs, changed_files = [], []
    for target, old_text, new_text in updates:
        if new_text == old_text:
            continue
        label = _diff_label(target, source_root)
        changed_files.append(label)
        diff_lines = list(difflib.unified_diff(
            old_text.splitlines(), new_text.splitlines(),
            fromfile=f'a/{label}', tofile=f'b/{label}', lineterm=''))
        if diff_lines:
            diffs.append('\n'.join(diff_lines) + '\n')
    count_review_notices = _format_count_review_notices(changed_counts)
    result = {
        'dry_run': dry_run,
        'changed_files': changed_files,
        'changed_sources': sorted(changed_sources),
        'changed_annotation_refs': changed_annotations,
        'changed_counts': changed_counts,
        'count_review_notices': count_review_notices,
        'new_routine_ids': new_routines,
        'changed_profile_refs': changed_profile_refs,
        'dirty_tree_files': dirty_tree_files,
        'dirty_pinned_files': dirty_pinned_files,
        'diff': ''.join(diffs),
        'counts': inventory['counts'],
        'family_binding_validation': family_validation,
    }
    return result, updates


def refresh_pins(source_root, contract_path=DEFAULT_CONTRACT, usdasm_root=None,
                 bindings_path=None, profile_path=None, *, dry_run=False,
                 accept_reviewed_counts=False):
    result, updates = _refresh_pins_plan(
        source_root, contract_path, usdasm_root, bindings_path, profile_path, dry_run=dry_run)
    if not dry_run:
        if result['changed_counts'] and not accept_reviewed_counts:
            raise InventoryError(
                'REFRESH_PINS: ' + '; '.join(result['count_review_notices']) +
                '; pass --accept-reviewed-counts after review')
        _write_pin_updates(updates)
    return result


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--source-root', type=Path, default=Path(__file__).resolve().parents[2])
    parser.add_argument('--contract', type=Path, default=DEFAULT_CONTRACT)
    parser.add_argument('--usdasm-root', type=Path, help='explicit optional pinned vanilla source checkout')
    parser.add_argument('--family-bindings', type=Path)
    parser.add_argument('--family-profile', type=Path)
    parser.add_argument('--output', type=Path, help='new JSON artifact outside source tree; existing paths refused')
    parser.add_argument('--check', action='store_true', help='print validation summary instead of full inventory')
    parser.add_argument('--refresh-pins', action='store_true',
                        help='explicitly rewrite pinned source hashes/metadata from --source-root after full grammar validation')
    parser.add_argument('--dry-run', action='store_true',
                        help='with --refresh-pins, print unified diff without writing pin files')
    parser.add_argument('--accept-reviewed-counts', action='store_true',
                        help='with --refresh-pins, accept reviewed expected_counts or routine_range changes')
    args = parser.parse_args(argv)
    try:
        require(not args.family_profile or args.family_bindings, "FAMILY_BINDING", "--family-profile requires --family-bindings")
        require(not args.dry_run or args.refresh_pins, "REFRESH_PINS", "--dry-run requires --refresh-pins")
        require(not args.accept_reviewed_counts or args.refresh_pins, "REFRESH_PINS",
                "--accept-reviewed-counts requires --refresh-pins")
        if args.refresh_pins:
            require(not args.output, "REFRESH_PINS", "--refresh-pins cannot be combined with --output")
            require(not args.check, "REFRESH_PINS", "--refresh-pins cannot be combined with --check")
            result, updates = _refresh_pins_plan(args.source_root, args.contract, args.usdasm_root,
                                                 args.family_bindings, args.family_profile, dry_run=args.dry_run)
            if result['dirty_pinned_files']:
                print(
                    f"WARNING: git working tree has uncommitted changes in pinned source file(s): "
                    f"{', '.join(result['dirty_pinned_files'])}; source_commit from HEAD may not match hashed bytes",
                    file=sys.stderr,
                )
            elif result['dirty_tree_files']:
                print(
                    f"WARNING: git working tree is dirty ({len(result['dirty_tree_files'])} tracked file(s) modified); "
                    f"source_commit comes from HEAD",
                    file=sys.stderr,
                )
            blocked = bool(result['changed_counts']) and not args.accept_reviewed_counts
            if not blocked and not args.dry_run:
                _write_pin_updates(updates)
            if result['diff'] and (not blocked or args.dry_run):
                sys.stdout.write(result['diff'])
            mode = 'DRY RUN' if args.dry_run else ('REFUSED' if blocked else 'REFRESHED')
            if blocked and not args.dry_run:
                print("REFUSED: pin files not written (reviewed counts/routine_range changed)", file=sys.stderr)
            elif result['changed_files']:
                print(f"{mode}: {len(result['changed_files'])} file(s): {', '.join(result['changed_files'])}", file=sys.stderr)
            else:
                print(f"{mode}: no pin updates needed", file=sys.stderr)
            for notice in result['count_review_notices']:
                print(notice, file=sys.stderr)
            if result['new_routine_ids']:
                print(f"REVIEW_REQUIRED: newly registered routine IDs defaulted to UNCLASSIFIED_MULTIPURPOSE_PRIMITIVE: {result['new_routine_ids']}", file=sys.stderr)
            if result['changed_annotation_refs']:
                ann_summary = ', '.join(f"{path}:{line}" for path, line in result['changed_annotation_refs'])
                print(f"REVIEW_REQUIRED: contract annotation lines in changed files: {ann_summary}", file=sys.stderr)
            if result['changed_profile_refs']:
                refs_summary = ', '.join(f"{ref_id} ({path}:{lines[0]}-{lines[1]})" for ref_id, path, lines in result['changed_profile_refs'])
                print(f"REVIEW_REQUIRED: profile source line ranges in changed files: {refs_summary}", file=sys.stderr)
            if blocked:
                print("REFRESH_PINS: expected_counts or routine_range changed; inspect REVIEW_REQUIRED notices and re-run with --accept-reviewed-counts", file=sys.stderr)
                return 2
            return 0
        inventory = build_inventory(args.source_root, args.contract, args.usdasm_root)
        if args.family_bindings:
            inventory['family_binding_validation'] = validate_families(inventory, args.family_bindings, args.family_profile, args.source_root, args.usdasm_root)
        payload = format_json(inventory, ensure_ascii=False).encode('utf-8')
        if args.output:
            publish(args.output, payload, args.source_root)
        if args.check:
            print(json.dumps({'status': 'PASS_SOURCE_METADATA_ONLY', 'counts': inventory['counts'],
                              'inventory_sha256': digest(payload), 'inventory_bytes': len(payload),
                              'family_binding_validation': inventory.get('family_binding_validation'),
                              'actual_character_usage': 'NOT_MEASURED'}, indent=2))
        elif not args.output:
            sys.stdout.buffer.write(payload)
        return 0
    except (InventoryError, OSError, KeyError, TypeError, json.JSONDecodeError) as error:
        print(str(error) if isinstance(error, InventoryError) else 'INVALID_INPUT: ' + error.__class__.__name__, file=sys.stderr)
        return 2


if __name__ == '__main__':
    raise SystemExit(main())
