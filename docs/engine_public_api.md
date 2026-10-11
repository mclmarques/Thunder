# Engine Properties & Public API

The full read/write surface of the engine, split by which side of the
integration it belongs to. For the behavior behind each config parameter,
see [`engine_configuration.md`](engine_configuration.md); for the Lua
methods, see [`lua_plugin_sdk.md`](lua_plugin_sdk.md).

## Vortex-facing

- `memory_limit`, `enable_hang_protection`, `task_timeout_ms`,
  `enable_detailed_logging`, `metrics_enabled` (read/write)
- `EngineState` / `lastError` (read)


> **Note:** check the [engine_configuration](vortex_engine_contract.md) file for more information

## Lua-facing

Plugins can read `EngineState`, `lastError`, and live counters — useful for
manual scheduling decisions in `MANUAL` mode (see
[`engine_operations.md`](engine_operations.md)). Metrics are two-tier:

- **Core — always available:** thread count, memory usage. Cheap to
  sample; gating these behind `metrics_enabled` would defeat their purpose
  for plugin authors.
- **Extended — gated by `metrics_enabled`:** CPU usage, average processing
  speed, per-task timing. Higher overhead, opt-in.

## Access Matrix

| Property | Vortex | Lua |
|---|---|---|
| Config parameters | read/write | — |
| `EngineState` / `lastError` | read | read |
| Core metrics (threads, memory) | read | read — always on |
| Extended metrics (CPU, avg speed) | read (if enabled) | read (if enabled) |
| `setEngineMode`, `dispatch`/`launch`/`batch` | — | call |
| `Image` | — | narrowed object |
