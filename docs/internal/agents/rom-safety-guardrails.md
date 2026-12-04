# ROM Safety Guardrails (Yaze)

Treat ROM writes as high-risk: fail closed rather than best-effort.

## Workflow & Preflight
- For manual or scratch edits, clone and checksum the ROM first: `./scripts/rom_safety_preflight.sh path/to/rom.sfc`.
- Keep `workspace_settings.backup_on_save=true` enabled.

## Transaction & Write-Fence Contracts
- Safety-critical CLI writers (`src/cli/handlers/game/`, `src/cli/handlers/rom/`) are dry-run by default, require CAS/manifest guards where applicable, wrap mutations in `ScopedRomTransaction`, require backups (`require_backup=true`), and verify readback after save. Consult each handler's `ValidateArgs`/`Execute` and `z3ed <cmd> --help` for exact flags and JSON schemas.
- Save-time write allow-lists use `yaze::rom::WriteFence` + `yaze::rom::ScopedWriteFence` (`src/rom/write_fence.h`). Stacked fences are logically ANDed.
- Shared Oracle ROM preflight checks live in `src/zelda3/dungeon/oracle_rom_safety_preflight.{h,cc}` (used by GUI save and collision/water-fill CLI importers).
- Output/report artifact paths must join `CommandInvocationContext` alias guards (`ResolveStableArtifactPath`, `RejectArtifactRomAliases`) so reports cannot overwrite or alias active/sandbox ROMs.

## Regression Smoke (`oracle-smoke-check`)
```bash
z3ed oracle-smoke-check --rom path/to/rom.sfc --format=json
z3ed oracle-smoke-check --rom path/to/rom.sfc --strict-readiness --min-d6-track-rooms=4 --format=json
```
Readiness checks emit `"ran"` or `"skipped"` explicitly (`oracle_smoke_check_commands.{h,cc}`); GUI equivalent is panel `oracle.validation` (`src/app/editor/oracle/panels/oracle_validation_panel.h`).
