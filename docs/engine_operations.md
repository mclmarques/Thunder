# Thunder Engine — Operation Model

The engine exposes work to Lua plugin authors through **two distinct execution
layers**. Both are generated with the help of the OpenCV code-generation
tooling (`hdr_parser.py` output), but they serve different purposes and are
built from different manifests:

1. **Named wrapper functions** — one-to-one bindings of OpenCV calls,
   generated directly from the `hdr_parser.py` JSON. Used for `MANUAL` mode
   and inside `launch{}` blocks, where the developer controls scheduling
   themselves.
2. **The Operation Table (OP_ID dispatch)** — a curated, uniform lookup of
   `OP_ID → operation` that
   layers on top of the generated wrappers. Used for `AUTOMATIC` mode and any
   `dispatch` / `batch` call, where the *engine* — not the developer — owns
   scheduling and needs a consistent unit of work to hand to worker threads.

Neither layer replaces the other. A given OpenCV function may exist only as a
named wrapper, only as a registered operation, or as both

---

## 1. Operating Modes of the Engine

Master-slave architecture; the **master thread** runs the Lua script.

### AUTOMATIC
Engine handles optimization/work division automatically — for simple scripts.

```lua
function blurImage(engine):
    setEngineMode(AUTOMATIC);
    var images = emptyList();
    local result = engine.dispatch(images, BLUR).wait()
    return result;
end
```

`AUTOMATIC` mode only ever talks to the engine through the **Operation
Table**. `BLUR` here is an `OP_ID`, not a function name — the engine looks it
up, unpacks whatever parameters it needs, and schedules it internally.

### MANUAL
Developer creates/dispatches work manually; may wait or run concurrently.

```lua
function blurImage(engine):
    setEngineMode(MANUAL);
    var images = emptyList();

    -- Sync call - hangs master thread until completion
    local contrastIncrease = engine.launch{
        for image in images do
            engine.increaseContrast(image, 0.5)
        end
    }.wait()

    var brightnessResult = engine.launch{
        for image in images do
            -- Example logic here...
        end
    }
    local resultReadyFuture = brightnessResult.result.wait();
    return contrastIncrease;
end
```

`launch` starts a new thread whose lifecycle is **not** managed by the engine
(unlike automatic mode) — devs spawn and start threads themselves. Launched
work is async by default (doesn't block the master thread).

Inside a `launch{}` block, the developer calls **named wrapper functions**
directly (`engine.increaseContrast(image, 0.5)`, `engine.gaussianBlur(image,
ksizeX, ksizeY, sigma)`, ...),  each with its own real, distinct parameter
list, exactly as generated from the OpenCV headers. There is no OP_ID
involved here; the developer is choosing the call, the order, and the
threading model.

### BATCH
Usable inside `AUTOMATIC` or `MANUAL`. Engine handles scheduling for these
code paths — unlike `launch`, a `batch` call is managed by the engine and
starts executing immediately, also async.

```lua
function blurImage(engine):
    setEngineMode(MANUAL);
    var images = emptyList();
    local histogramResult = engine.batch(images, HISTOGRAM)
    local hashResult = engine.batch(images, HASHCOMPUTE)
    local histograms = histogramResult.result.wait()
    local hashes = hashResult.result.wait()
    calculateAverageResults(histograms, hashes);
end
```

**Notes:** the engine maximizes parallelism across available threads; mixing
`batch` with `launch` can exceed system capacity if unmanaged. Excess work
goes into a FIFO queue with a size limit — exceeding it throws an error (type C. See [`engine_failure_handling.md`](engine_failure_handling.md) for more information on error handling)

Like `dispatch`, `batch` always takes an `OP_ID` from the Operation Table —
never a named wrapper call directly. This is what lets the engine treat
`dispatch` and `batch` uniformly: both are "give the engine a list of images
and a known operation, let it schedule the work," whether that happens
automatically or explicitly inside `MANUAL` mode.

---

## 2. Passing Parameters to Operations

Some operations need more than just the image — `BLUR` needs a kernel size
and sigma, `INCREASE_CONTRAST` needs an alpha value. Since `dispatch`/`batch`
schedule work generically, they can't accept an arbitrary call expression the
way a named wrapper can. Instead, an `OP_ID` carries its parameters as a
**named parameter bag** — a Lua table of `key = value` pairs — rather than a
positional vararg list.

The chosen solution was a **a named table with per-field defaults.** Each operation's manifest entry declares a default *per field*, not one default for the op as a whole. A caller only needs to specify the fields they actually want to change — everything else falls back to that field's own schema default:

```lua
-- No parameters at all — every field falls back to its schema default
engine.dispatch(images, HISTOGRAM)

-- Full override — every field specified
engine.dispatch(images, BLUR({ ksizeX = 7, ksizeY = 7, sigmaX = 1.8, sigmaY = 1.8 }))

-- Partial override — only sigma changed, ksize still falls back to default
engine.dispatch(images, BLUR({ sigmaX = 2.4 }))

-- Also partial — different field overridden, independent of the one above
engine.dispatch(images, BLUR({ ksizeX = 9, ksizeY = 9 }))
```

  This is what actually keeps `AUTOMATIC` viable as the default path: a dev
  reaching for `BLUR` doesn't have to understand or restate OpenCV's entire
  `GaussianBlur` signature just to nudge one value, but nothing stops them
  from fully specifying it when a script needs precise control.

**Validation happens before scheduling.** The engine checks the supplied
  bag against the op's manifest schema — known keys only, types checked,
  ranges/constraints enforced where declared — before the work is queued.
  An unknown key or wrong type is rejected at the `dispatch`/`batch` call
  itself, not discovered later as a bad result coming back from a worker
  thread.

This keeps the scheduling contract simple: the engine only ever needs to
resolve `(OP_ID) -> handler`, merge the supplied bag over the field defaults,
validate it, then hand the handler an image plus the resolved parameter set.
It deliberately avoids a model where `dispatch`/`batch` accept an
already-evaluated function call — that would require the engine to schedule
*the result of* a call rather than *the call itself*, which breaks the
"engine owns scheduling" guarantee `dispatch`/`batch` are meant to provide.

---

## 3. Work exeuction options

### 3.1 Tier 1 — Generated Wrapper Functions

- **Source:** `hdr_parser.py`, run against the OpenCV headers for the
  modules Thunder ships (`core`, `imgproc`, `features2d`, `objdetect`,
  `photo`). This produces a JSON description of every class/function
  signature in scope.
- **Output:** one C++ wrapper per OpenCV entry point, each converting
  `thunder::Image` ↔ `cv::Mat` at the boundary and calling straight into
  OpenCV. Each wrapper keeps its own name and its own real parameter list
  (e.g. `Thunder::gaussianBlur(Image&, int ksizeX, int ksizeY, double
  sigma)`).
- **Exposure to Lua:** bound as-is via `sol3` — `engine.increaseContrast(...)`,
  `engine.gaussianBlur(...)`, etc. No dispatch table needed; each wrapper is
  already independently callable.
- **Used by:** `MANUAL` mode, specifically inside `launch{}` blocks, where
  the developer manages threading and calling convention directly.
- **Dev intervention:** effectively none — this tier is mechanically derived
  from OpenCV's own headers.

### 3.2 Tier 2 — The Operation Table (OP_ID Dispatch)

- **Source:** hand-curated manifest. This is *not* the raw `hdr_parser.py` output; it is authored on top of it.
- **Contents per entry:** an `OP_ID` (e.g. `BLUR`, `INCREASE_CONTRAST`, `HISTOGRAM`, `HASHCOMPUTE`), a reference to the Tier 1 wrapper(s) it  invokes, and a parameter schema describing the fields a caller may pass in  the parameter bag(each field with its own type, optional  constraints, and its own default, so a partially-specified bag resolves  field-by-field rather than falling back to a single all-or-nothing default). 
- **Output:** a generated adapter layer mapping `OP_ID → handler`, where each  handler unpacks the parameter bag and calls into the corresponding Tier 1  wrapper(s).
- **Used by:** `AUTOMATIC` mode (`engine.dispatch`) and `BATCH` calls in  either mode (`engine.batch`)
- **Dev intervention:** minimal by design, but not zero. Deciding *which* functions are exposed as schedulable operations, what their `OP_ID` is, and  what their parameter schema looks like is an engine-level design decision.
  It can be generated with tooling that leans on the Tier 1 manifest for signatures, but the curation step itself isn't automatable away entirely.
- **Extensibility:** the `OP_ID` registry is an extensible enum — adding a new operation is a safe minor-version addition, same as noted in the main architecture doc.
