# Vortex ↔ Engine Contract

This is the integration surface Vortex (the controller/application) uses to
boot, drive, and monitor the Thunder engine. For the parallel surface
exposed to Lua plugin authors, see [`lua_plugin_sdk.md`](lua_plugin_sdk.md).

## Lifecycle

| Call | Direction | Purpose |
|---|-|---|
| `initialize(EngineConfig)` | Vortex → Engine | Boots the engine, applies initial Parameters. Also runs the hardware-floor precondition check — fails outright if unmet. |
| `loadPlugin(path) -> PluginHandle` | Vortex → Engine | Loads an **already-validated** Lua script. Separate from execution — load once, run many times. |
| `runScript(PluginHandle, args) -> ResultHandle` | Vortex → Engine | Executes the loaded plugin's entry function. |
| `shutdown()` | Vortex → Engine | Graceful stop. |
| `restart()` | Vortex → Engine | Used after a `Crashed` (A-class) state. |

![Integration between Vortex and Thunder](diagrams/interation_vortex_engine.png)

## Observable State

```
EngineState:
  Ready     — initialized, idle, no script running
  Running   — actively executing a script
  Degraded  — a C-class error occurred; engine continues
  Failed   — B-class failure; engine performed a controlled abort
  Crashed - A-class error; Vortex will restart the engine
```

> Note: The crashed state is not guaranteed. If the engine crashes, it may not be able to send that information. This can also be detected by a missing heartbeat from the engine 

`lastError { class: A|B|C|D, code, message, timestamp }` is readable
alongside state.

![States of the engine](diagrams/engine_states.png)

**Note:** if the engine crashes, this is detected by the hang-protection
system, since the engine may not be able to communicate the crash to the
controller itself. For this reason, disabling hang protection is not
recommended — without it, there's no way for the program to gracefully exit
execution. See [`engine_configuration.md`](engine_configuration.md) for
the `enable_hang_protection` parameter.

## Configuration

Vortex-settable at any time (applies on the next dispatched job):
`memory_limit`, `enable_hang_protection`, `task_timeout_ms`,
`enable_detailed_logging`, `metrics_enabled`.

`task_timeout_ms` is also settable by plugins — see
[`engine_configuration.md`](engine_configuration.md) for the full
parameter table and the priority order between user, plugin, and default
values.

## Events

Generalized to class-level, so new specific failures don't require new
event types:

- `onAClassError(details)`
- `onBClassError(details)`
- `onCClassError(details)`

Vortex reacts by class: A/B → prep for `restart()`; C → log/surface, script
keeps running. Full breakdown of what each class means in
[`engine_failure_handling.md`](engine_failure_handling.md).

## Image Handoff

The engine does no file I/O for images. Vortex owns loading, closing,
saving, and file-level error handling, and passes **references to
already-loaded image data** into `runScript(...)`.

Mechanism: Vortex decodes into a raw pixel buffer, passes it across the JNI
boundary as a `DirectByteBuffer` (zero-copy) with width/height/channel/stride
metadata. The engine wraps that buffer in a `thunder::Image` without copying
— a plugin's `Image` is a view over memory Vortex still owns (unless Image
Protection mode is active — see [`lua_plugin_sdk.md`](lua_plugin_sdk.md)).

![Image hand off overview](diagrams/image_handoff.png)

## Capabilities & Requirements Manifest

Preparing the environment for the engine and a plugin happens in two passes:

1. **First run** — targets the engine itself: scans hardware to determine
   things like thread pool size and memory limit.
2. **On plugin load** — determines things like supported file formats and
   restrictions the plugin imposes (e.g. the engine's floor requirement is
   12 GB RAM / 10 GB available, but a plugin may require at least 16 GB). In
   that case, Vortex won't allow the engine to start unless the user disables plugin validation.

See [`engine_configuration.md`](engine_configuration.md) for the `Plugin
Validation` parameter itself.
vortex_validations.png
![Valdiations for plugin](diagrams/vortex_validations.png){width=35%}

