# Engine Parameters & Configuration

Runtime knobs Vortex sets on the engine, and how/when they take effect. For
the read/write access matrix (who can see or set each of these), see
[`engine_public_api.md`](engine_public_api.md).

## Parameters

| Parameter | Description | Default Behavior (if not overridden) |
|--|-------------|---|
| **Memory limit** | By default, the engine reserves ~10% of currently available RAM as free margin. For example: 8 GB usable on a system with only that amount means the engine allocates up to 7.2 GB (rounded). Adjustable in configs at runtime or startup. | 10% of the available memory |
| **Hardware acceleration** | Currently not applicable for this version of Thunder Engine. Future releases may expose GPU options, manual CPU/GPU fallback controls when a user reports auto-tuning issues on specific hardware. | N/A (CPU-only) |
| **Hang Protection Enable/Disable** (`enable_hang_protection`) | Boolean flag determining if internal watchdog mechanisms are active during execution. `true` (default): the engine actively monitors worker thread health and task completion times via controller-side properties — if an operation stalls beyond the configured timeout, it triggers a graceful abort rather than freezing indefinitely. `false`: disables all internal hang detection timeouts to allow maximum possible throughput, or for debugging scenarios where indefinite blocking is expected (e.g. system-wide wait states). This exposes the engine to potential soft-hangs which rely solely on OS-level crash signals if not resolved by external intervention. | `true` (default) — safety-first configuration suitable for production deployments in the Vortex/Horizon context |
| **Task Timeout Threshold** (`task_timeout_ms`) | Duration (in milliseconds) an operation must run before Hang Protection triggers abort and returns control to the controller/scripting layer (configurable per batch or globally). Adjust based on expected job durations for your workload type. | `5000` ms; 3–6s recommended range depending on image resolution + operation being processed concurrently |
| **Debug Mode** (`enable_detailed_logging`) | Prints detailed logs of engine operations, including performance metrics that may affect operation (e.g. low RAM warnings, thread pool exhaustion events), plus Lua script-level logging output to console. Useful for diagnostics in development or production monitoring. Includes: operation timing per job queue slot, and memory consumption trends per process lifecycle cycle. | `false` (recommended default); set to `true` only when troubleshooting specific hangs/memory pressure issues, to avoid exposing sensitive performance data prematurely |
| **Performance Metrics Export** (`metrics_enabled`) | Logs statistics related to engine internals: number of threads created vs. active processing slots; average CPU load per task dispatch interval (e.g. every 50 ms sampling window); memory usage snapshots over configured time intervals; hardware acceleration status, if applicable for future releases. Helps build dashboards or alert systems integrated with Vortex's monitoring infrastructure. | `false` by default, due to binary/dependency overhead. Opt-in at runtime when observability requirements demand deeper visibility into engine health, without impacting throughput significantly through excessive logging volume. |
| **Plugin Validation** | By default, the controller performs validations requested by plugins to ensure the environment can execute them. This can allow running plugins even when certain conditions are not met, if the user disables it. | `true` |

> **Note:** config changes apply on the next dispatched job, not
> immediately — an in-flight job finishes under the config it started with.

## `task_timeout_ms` Priority

Task Timeout Threshold measures the time a thread takes to process one
image, implemented directly in the engine core, transparent to dev and
user. Plugins and users can both modify this parameter, resolved with the
following priority:

1. User-defined (`null` by default)
2. Plugin-defined (`null` by default)
3. Default value, set by Vortex (`5000` ms on V1)

![Priority of task timeout](diagrams/timeout_priority.png)

## Basic Metrics Collection

There is some basic metrics collection always happening — available memory,
thread count, and similar — used to determine environment configurations.
This is distinct from the opt-in Extended metrics gated by
`metrics_enabled` (CPU usage, average processing speed, per-task timing) —
see [`engine_public_api.md`](engine_public_api.md) for the full
core/extended metrics split.

