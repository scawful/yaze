# Dungeon route assertions and Small Key spending

Use `dungeon-path-audit` to check a recorded Oracle D4 interaction against the reviewed progression intent. Use `dungeon-key-balance` to explore what spending orders the selected room and door data could permit. Both commands return a structured result for a successful query, including when a witness violates the assertion.

## Check a recorded D4 interaction

```sh
z3ed dungeon-path-audit --rom "$CART" --assert pre_mask_w0 \
  --receipt "$REPLAY" --oracle-root "$ORACLE_CHECKOUT" --format=json
```

Choose the trusted local Oracle checkout explicitly. This operation executes that checkout's `Scripts/QA/d4_route_regression.py` with Python 3. It uses the loaded cartridge bytes, the supplied replay and the checkout's pinned `Tests/progression/d4_key_intent.json`. It does not start an emulator.

The `Dungeon Route Assertion` result includes `check`, `verdict`, `reason`, the receipt path, and SHA-256 identities for the cartridge, replay, evaluator and intent. Read `verdict` to distinguish `satisfied`, `violated`, and `unknown`. The evaluator checks controller observations, target identity and ancestry. Arbitrary scenario labels cannot establish the outcome. A check applies to that recorded interaction only.

The existing check IDs are `pre_mask_surface`, `pre_mask_w0`, `zero_key_rescue`, `post_warden_pot`, and `earned_mask_dive`. Oracle's `Tests/progression/d4_controls/README.md` identifies the cartridges and receipts for a conforming pre-Mask surface attempt and two Layout A dry-key counterexamples. A single pot probe cannot qualify the entire route.

## Explore Small Key orders

```sh
z3ed dungeon-key-balance --rom "$CART" --project "$PROJECT" \
  --dungeon D1 --start-room 0x4A --goal-room 0x3A --starting-keys 0 --format=json
```

A bare dungeon ID such as `ID02` selects a census-derived owner when the project has no owner registry. `--starting-keys` defaults to zero. The search treats each room as a region, credits each listed Small Key source once and pairs reciprocal outer ordinary or Small Key doors only at matching offsets. Opened seams stay open in both directions. Two different doors can each consume a key even when their far rooms are already accessible.

The `Dungeon Key Order` report names the first shortest spend order that reaches the goal and the first shortest terminal order that cannot pay its way there. An empty witness is meaningful when the start region already reaches the goal or is stranded before spending. `search_exhausted` states whether every relevant combination of opened locks fit the bounded search. A missing witness from a truncated search reports `unknown`.

Use the witnesses to choose a playtest. Assuming all sources are accessible within a room can overestimate the keys available. Excluding other door types, stairs, warps and falls can omit actual connections. Inspect each omitted door in `excluded_faces` by room, direction, Tile8 offset and reason. The result explicitly reports its modeling assumptions and `gameplay_verdict: unknown`. The ordinary aggregate `dungeon-key-balance` command still works without the two endpoint flags.

The native entry point `zelda3::AnalyzeDungeonKeyOrders` also accepts author-supplied regions smaller than a room. Callers which have evidence for the two sides of an interior lock can model them as separate regions.
