# Inspect and stage sprite graphics rows

Use `gfx-spriteset-slot` to see which rooms and overworld phases share a row. A check without `--write` uses a detached image in memory. A write creates a new file under the system temporary directory. The command leaves the project, room headers and map selectors unchanged.

```sh
z3ed gfx-spriteset-slot --rom="$bundle/rom" --project-context="$bundle/project.yaze" \
  --row=0x78 --slot=0 --expect-raw=0x0E --sheet=0xB0 --format=json
```

Use the effective table index and a slot from 0 through 3. A raw byte of zero is empty. Other bytes encode the global sheet ID minus `0x73`. Supply `--world` only for unused rows. World 0 is Light, 1 Dark, 2 Special, 3 Dungeon and 4 Minish. Change compiler-owned rows at their source.

## See the full table before choosing a slot

Read the project once to see all 144 rows, including rows referenced only
by rooms with empty sprite lists. Each row shows the four saved bytes,
what Build will write, the slots owned by the compiler, and every room or
overworld map phase using the row.

```sh
z3ed gfx-spriteset-slot --rom="$bundle/rom" --project-context="$bundle/project.yaze" \
  --inspect --row all --format=json
```

Use `--inspect --row 0x6B` for one row. Omit `--row` to see just compiler
assignments. Inspection rejects edits and output files. An empty user list
does not guarantee a free row. Check `unresolved_rooms` and `unresolved_phases`
for missing headers or out-of-range references. Resolve any gaps and check
runtime overrides and event uses before assigning a row.

## Share a change with another editor

When a single-slot preview changes a used row in a native project with a code folder, its JSON includes `review_plan`. Save that array with the proposal. It contains all four original bytes and every consumer, including child maps and rooms with empty sprite lists. The next editor can check the plan against a newer save without copying IDs by hand.

```sh
jq -e '.review_plan | select(type == "array" and length > 0)' preview.json > edits.json
z3ed gfx-spriteset-slot --rom="$bundle/rom" --project-context="$bundle/project.yaze" \
  --plan=edits.json --format=json
```

Generate a fresh preview if the row or its users changed. Review the resulting graphics in each affected phase. A clean comparison checks the requested bytes and consumers. The actor's draw routine determines which graphic appears.

## Stage multiple rows together

For a shared row where several slots must change together, supply four global sheet IDs in slot order. For example, `{"row":"78","before":"0E0F1850","sheets":["B0","82","95","C3"],"users":["room:123"]}` changes slots 0 and 2. The tool checks the full old row, every consumer and all four sheets in each affected world. A compiler assignment in any slot blocks a full row change. Use the single slot form to preserve empty slots.

For a native layout, pass `--plan edits.json` in place of the single row flags. Check the current values before using this example.

```json
[
  {"row":"37","before":"00000000","slot":0,"sheet":"FD","world":0,
   "clone_from":"0F","source_before":"33494E3B"},
  {"row":"78","before":"0E0F1850","slot":0,"sheet":"F9","users":["room:123"]}
]
```

An unused destination takes all four bytes from the donor, then replaces the indicated slot. The donor must have a consumer in that world. For an existing row, list all current consumers as `room:123` or `map:22:1`, using uppercase hex and a decimal phase. Each row may appear once as a destination. A destination cannot be a donor.

```sh
z3ed gfx-spriteset-slot --rom="$bundle/rom" --project-context="$bundle/project.yaze" \
  --plan=edits.json --format=json
```

Review each `before`, `after` and `shared_users` result. To create a temporary copy, repeat with `--write --out="$TMPDIR/slot-review.sfc"`. A changed byte, changed consumer list, invalid sheet, existing output or failed readback stops publication. Cloned rows remain unused until assigned separately.
