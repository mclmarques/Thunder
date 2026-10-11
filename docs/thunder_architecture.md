# Thunder Engine — Architecture Overview

Thunder is a static-library engine that powers image-processing plugins for
the Vortex + Horizon application, while staying as independent from the
application layer as possible. It exposes two distinct integration surfaces:

- **With Vortex** — methods/properties Vortex uses to control and stay
  updated on engine state.
- **With Plugins** — an SDK-style surface, exposed to Lua, that plugin
  authors call to do image-processing work.

This file is the map of the documentation set. Each linked file goes deep on
one part of the system; this file explains how the pieces fit together.

## Documentation Map

| File | Covers |
|---|-----|
| [`engine_operations.md`](engine_operations.md) | The three operating modes (`AUTOMATIC`, `MANUAL`, `BATCH`), the two execution layers (generated wrapper functions vs. the Operation Table), and how parameters are passed into dispatched operations. |
| [`vortex_engine_contract.md`](vortex_engine_contract.md) | The Vortex ↔ Engine integration surface: lifecycle calls, observable state, events, image handoff, and the capabilities/requirements manifest. |
| [`engine_configuration.md`](engine_configuration.md) | Runtime parameters and configs — memory limit, hang protection, task timeout, logging, metrics, plugin validation — and when they take effect. |
| [`lua_plugin_sdk.md`](lua_plugin_sdk.md) | The Engine ↔ Lua Plugin SDK surface: image protection mode, the `engine` global, the `ScriptResult` output contract, and the `Image` object. |
| [`engine_public_api.md`](engine_public_api.md) | The full property/method surface, broken down by what's exposed to Vortex vs. to Lua plugins. |
| [`engine_failure_handling.md`](engine_failure_handling.md) | The engine's failure classes (A/B/C/D), what triggers each, and how they behave. |
| [`openCV-v1.0.0-alpha.md`](./openCV-v1.0.0-alpha.md) | The OpenCV 4.4.0 custom build, module selection, and CMake integration used as Thunder's core toolset. |

## System at a Glance

![Overview](diagrams/overview.png)

## Implementation Details

- **Language:** C++23, compiled as a shared library.
- **Core toolset:** OpenCV, statically linked. Different core builds may
  ship different OpenCV versions/components — see
  [`openCV-v1.0.0-alpha.md`](./openCV-v1.0.0-alpha.md) for the current build
  (4.4.0, restricted to `core`, `imgproc`).
- **Scripting:** Lua integration via `sol3` (likely).
- **Versioning:** engine ↔ controller retains backward compatibility where
  possible, but not guaranteed across large version jumps. Minor increments
  always stay compatible within the same feature line (a V2.0.0 plugin works
  on V2.0.1 or V2.1.1). This rule also governs the `ScriptResult` data
  structures (see [`lua_plugin_sdk.md`](lua_plugin_sdk.md)) — since
  results are handed back via predefined structures rather than files, a
  structure shape change is a version-breaking change like any other public
  API change, and couples engine ↔ controller ↔ frontend compatibility
  together.

![Compatibility Overview](diagrams/comaptibility_oveview.png)

## How a Job Flows Through the System

1. Vortex boots the engine (`initialize`), then loads an already-validated
   Lua plugin (`loadPlugin`). See
   [`vortex_engine_contract.md`](vortex_engine_contract.md).
2. Vortex decodes an image on disk and hands the engine a zero-copy view
   over the pixel buffer (`runScript`, image handoff) — the engine never
   does file I/O itself.
3. The Lua script picks an operating mode — `AUTOMATIC` for simple scripts
   dispatched through the Operation Table, or `MANUAL` for scripts that call
   generated wrapper functions directly and manage their own threads. Both
   can use `batch` for engine-scheduled async work. Full detail in
   [`engine_operations.md`](engine_operations.md).
4. The script optionally turns on Image Protection Mode to work against a
   mutable copy while preserving the original buffer — see
   [`lua_plugin_sdk.md`](lua_plugin_sdk.md).
5. Work runs under whatever `EngineConfig` is active — memory limit, hang
   protection, timeouts — detailed in
   [`engine_configuration.md`](engine_configuration.md). Anything that
   goes wrong is classified into one of four failure classes, described in
   [`engine_failure_handling.md`](engine_failure_handling.md).
6. Results come back to Vortex as a `ScriptResult` — never as files — and
   Vortex decides how to persist them.

## Plugin Developer Tooling

Two audiences need tooling: C++ developers integrating the engine into Vortex, and Lua plugin authors writing scripts against the `engine` global.
See [`plugin_developer_tooling.md`](./plugin_developer_tooling.md) for both.
