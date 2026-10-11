# Engine ↔ Lua Plugin SDK Contract

This is the SDK-style surface exposed to Lua plugin authors through the `engine` global. For how Vortex drives the engine itself, see [`vortex_engine_contract.md`](. vortex_engine_contract.md). 

For how `dispatch`/`launch`/`batch` actually schedule work, see
[`engine_operations.md`](engine_operations.md).

## Image Protection Mode

```
engine.enableImageProtection(status: boolean, swap: boolean = true)
```

- `status = false` (**default**) — plugin gets a single `images` array with direct references to Vortex-owned buffers (see Image Handoff in [`vortex_engine_contract.md`](vortex_engine_contract.md)). Mutations are real and immediate.
- `status = true`  plugin gets **two** index-aligned arrays instead of one:
  - `original` **read-only** 
    
  - `images` — **read-write** working copies (`images[i]` starts as a duplicate of `original[i]`). This is what the dev mutates; ops run against `images`, never `original`.
  - `swap = true` (**default whenever `status = true`**) — `original` is offloaded to disk, paged back in on demand. Costs I/O, saves RAM.
  - `swap = false` — `original` stays resident in RAM.

![Image protection representation](diagrams/image_protection_mode.png){width=60%}

**Default output source:** results are pulled from `images` by default, not
`original` — a script can explicitly return from `original` for an
intentional pass-through, but `images` is the default.

This is a **per-run setting, not a global default** — a script opts in when
its job needs it.

## The `engine` Global

| Method | Mode | Behavior |
|---|---|---|
| `setEngineMode(AUTOMATIC \| MANUAL)` | both | Switches optimization strategy |
| `engine.dispatch(list, OP)` | AUTOMATIC | Auto-scheduled, returns a future |
| `engine.launch{ ... }` | MANUAL | Developer-defined block |
| `engine.batch(list, OP)` | AUTOMATIC or MANUAL | Engine-scheduled, non-blocking |

The operation registry (`BLUR`, `INCREASE_CONTRAST`, `HISTOGRAM`,
`HASHCOMPUTE`, ...) is an **extensible enum** See [`engine_operations.md`](engine_operations.md)
for how modes, the two execution layers, and parameter bags all fit together.

## Result / Output Contract

The engine hands results back to Vortex through **predefined data
structures** — it never writes files directly. As noted in
[`thunder_architecture.md`](thunder_architecture.md)
![Script Result](diagrams/ScriptResult.png)

- `images` — from `images` (protection on) or the direct references
  (protection off); index-aligned with the original input list.
- `data` — arbitrary structured output (e.g. similarity scores); Vortex
  decides how to persist it (txt, csv, db row, ...).
- `succeeded` / `failed` — indices into the original input list, keeping
  positional pairing valid even if a script returns a filtered/reordered
  subset. See
  [`engine_failure_handling.md`](engine_failure_handling.md) for how
  partial results end up split across these two arrays.


## `Image` Object (Lua-facing)

No `load()`/`save()` — Vortex owns those (see Image Handoff in
[`vortex_engine_contract.md`](vortex_engine_contract.md)). Minimum
surface:

- `width()`
- `height()`
- `format()`
- `clone()`
- implicit handle passing into `dispatch`/`launch`/`batch`
