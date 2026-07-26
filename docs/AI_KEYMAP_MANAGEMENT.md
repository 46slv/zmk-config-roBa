# AI Keymap Management

## Purpose

`keymap/ai-keymap-model.yaml` is a compact context index for AI-assisted
maintenance and future ZMK/QMK migration. It prevents routine tasks from
requiring a full reread of `config/roBa.keymap`.

The model records semantic facts that are expensive or error-prone to infer
repeatedly:

- physical position numbering
- layer identities and roles
- combos by physical position
- Tap & Hold intent and timing policy
- direct and approximate ZMK/QMK mappings
- firmware-specific behavior that must not disappear during migration

The firmware source of truth remains `config/roBa.keymap`. The model is not a
keymap generator in its current version.

## AI Workflow

For ordinary questions, read only:

1. `keymap/ai-keymap-model.yaml`

For an exact binding edit, additionally read:

2. `docs/ROBA_KEYMAP_MAP.md`
3. only the relevant section of `config/roBa.keymap`

For AML, trackball, scroll, input processor, or custom behavior work, also read:

4. `docs/ZMK_RESEARCH_NOTES.md`

Before trusting the model, run:

```powershell
pwsh.exe -NoProfile -File tools/Test-KeymapAiModel.ps1
```

A hash mismatch means the model may be stale. It is a prompt to inspect the
source diff; it is not permission to update the hash without updating the
semantic content.

## ZMK/QMK Migration Rule

The common unit is user intent, not firmware syntax.

- Simple keys, modifiers, momentary layers, Mod-Tap, and Layer-Tap can usually
  be translated.
- Tap & Hold timing policies must be marked approximate unless their decision
  behavior has been compared explicitly.
- Combos retain physical positions as their identity. A QMK exporter must
  resolve those positions to reference-layer keycodes.
- AML, pointing processors, custom macros, and device configuration remain
  explicit firmware-specific requirements until a target implementation
  exists.
- Unsupported behavior must produce a migration warning or stub. It must never
  be silently dropped.

## Updating the Model

Whenever `config/roBa.keymap` changes:

1. Inspect the keymap diff.
2. Update affected semantics in `keymap/ai-keymap-model.yaml`.
3. Review `docs/ROBA_KEYMAP_MAP.md` and `docs/ZMK_RESEARCH_NOTES.md`.
4. Calculate the new SHA-256:

   ```powershell
   (Get-FileHash -Algorithm SHA256 config/roBa.keymap).Hash.ToLowerInvariant()
   ```

5. Replace `source.sha256`.
6. Run the model check again.

Hash-only updates are invalid because they hide semantic drift.
