# Engine Failure Handling

The engine classifies runtime problems into four classes. Vortex reacts
differently to each — see the Events section of
[`vortex_engine_contract.md`](vortex_engine_contract.md) for how these
surface as `onAClassError` / `onBClassError` / `onCClassError` events, and
[`vortex_engine_contract.md`](vortex_engine_contract.md) (Observable
State) for how class A and C map onto `EngineState`.

## The Four Classes

### Class A - ABORT Execution (FATAL) 
A fatal state, that can be emitted from the engine or infered though the hang protection system in the Vortex controller. 

In this case, the Vortex controller fixes the issue by restarting the engine completely. 

### Class B
This is a critical error, where the engine runs into an error but is able to recover. (Vortex doesn't need to perform any action, it only shows a warning in the UI

Ex.: Reaching the maximum memory available
The engine has maximum memory allocation limits configured via the **Memory Limit** parameter (see [`engine_configuration.md`](engine_configuration.md)). If exceeded, this triggers an abort execution event

*(Note: ABORT Execution is a separate concept from
Memory Overflow handling.)*

### Class C
This is a warning that something will not continue to execute as expected. 
Ex.: reaching the limit of work in the queue of the engine / trying to excceed the number of threads the engine can spawn.
The engine has a limit on the number of threads it can spawn. 
If this limit is reached and a new thread is requested, thread creation returns an error — the engine itself does not crash, but the requested work is not scheduled.

### Class D — Debug Information
Debug-level information, not an operational failure.

![Overview of the different errors](diagrams/engine_errors.png)

## Severity Notes

- **A errors** — the most critical, considered an edge case. This is the
  engine's last resort before it crashes outright. Requires an engine
  restart to guarantee system integrity when launching a new job.
- **B errors** — runtime errors that will stop the execution, but won't
  need an engine restart.
- **C errors** — not critical; the engine continues execution. Still
  important to be aware of, since they can change the course of execution —
  e.g. if the thread limit is reached and `.launch` is called, it won't
  execute and won't be scheduled. See
  [`engine_operations.md`](engine_operations.md) for what `launch` and
  `batch` normally do.
- **D errors** — debug information.

## Failure Behavior: Partial Results

The error is logged and a warning is shown to the user, but the operation
continues, due to the independent nature of each unit of work. The engine
returns a partial-result handle populated with whatever succeeded — e.g.
100 images sent, 1 corrupt → 99 come back.

![Partial results flow](diagrams/Partial_errors.png)

This is why `ScriptResult.succeeded` and `ScriptResult.failed` are separate
index lists rather than a single pass/fail flag — see
[`lua_plugin_sdk.md`](lua_plugin_sdk.md) (Result / Output Contract) for
the full `ScriptResult` shape.
