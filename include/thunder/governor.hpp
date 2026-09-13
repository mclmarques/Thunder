#pragma once
// thunder::Governor — the engine-side master.
//
// Not to be confused with the Lua "master thread" (see thunder_architecture.md,
// "Master-slave architecture"). The master thread runs a *single* Lua script;
// the Governor is the one object per engine instance that owns everything
// around that: memory accounting, thread accounting, hang protection, the
// EngineState machine, and the Vortex-facing lifecycle calls described in
// thunder_architecture.md's "Vortex <-> Engine Contract".
//
// ONE GOVERNOR PER PROJECT
// ------------------------
// A Governor instance is the unit of isolation. If Vortex ever runs more
// than one project concurrently, each gets its own Governor (own memory
// limit, own thread pool, own LastError) rather than sharing one — this is
// what keeps one project's routine C-class noise from clobbering another
// project's A-class emergency in a shared slot. lastError()/state() below
// are truthful per-instance engine facts; deciding what to surface to a
// user and when (always show A, gate D behind a debug toggle, etc.) is
// Vortex's policy layered on top, not something Governor tracks.
//
// FAILURE CLASSES — "who is responsible for fixing it", not just "what
// broke". This is the resolution of an earlier ambiguity in
// thunder_architecture.md's A/B/C labels; the named conditions there map
// cleanly onto this once read this way:
//   A — ABORT (FATAL): the engine itself is compromised. Self-heal isn't
//       trustworthy, so Vortex discards this instance and constructs a new
//       one. Governor deliberately has no restart()-in-place for this
//       reason — see below.
//   B — MEM_LIMIT (and, by the same logic, a wedged master thread — see
//       masterPulse()): the *plugin* misbehaved. The engine kills that run
//       and self-heals back to Ready on its own (no new instance needed),
//       and reports it so Vortex/the user can decide whether to re-run.
//   C — THREAD_LIMIT (and per-task hang-protection timeouts, same
//       resource-constraint flavor): reported straight through — the
//       plugin decides whether to retry or skip. The engine does not
//       intervene beyond reporting.
//   D — debug info only, gated by enable_detailed_logging.
// IMPORTANT: an ordinary per-image failure (corrupt input, bad params
// causing an OpenCV exception) is NOT any of the above — it's not an
// engine-health event, just data the plugin already gets back via
// ScriptResult.failed[]. It must not be routed through raise()/the A-D
// channel, or routine bad input would look identical to a real
// thread-limit hit to anything listening for onCClassError.
//
// ON RESTART: A-class recovery is "Vortex discards this object and builds
// a new one", not a method call on the crashed instance. In practice this
// is safe to do in the same process rather than requiring a separate
// process boundary, because of the soft-hang-abandonment pattern used
// throughout this file (see runOneTask): individual stuck operations are
// abandoned and reaped in the background rather than blocked on, so
// shutdown()/destruction doesn't wait on a wedged op the way it would if
// pool threads joined on their tasks directly. The one thing that pattern
// doesn't yet cover is the master thread itself once sol3 is wired in —
// masterPulse()'s hang detection should detach-and-abandon it the same way,
// not try to join it.
//
// SCOPE OF THIS FIRST PASS
// ------------------------
// What IS implemented here:
//   - EngineState machine + LastError reporting
//   - EngineConfig storage with "applies on next dispatched job" semantics
//   - Core metrics (always-on) + extended metrics (gated by metrics_enabled)
//   - Thread-limit accounting shared by the worker pool and engine.launch()
//   - The bounded FIFO + worker pool that AUTOMATIC/BATCH scheduling needs
//   - Two independent hang-protection signals:
//       1. per-image task timeout (task_timeout_ms) — the one already named
//          in thunder_architecture.md
//       2. master-thread liveness pulse (masterPulse()) — new; catches a
//          script wedged outside of any dispatch/batch/launch call, which
//          (1) cannot see
//   - Governor -> Vortex heartbeat emission
//
// What is INTENTIONALLY a stub:
//   - loadPlugin/runScript's actual Lua/sol3 wiring
//   - OP_ID -> handler resolution (engine_operations.md §3.2). That table is
//     generated from manifest.json, which "does not exist yet" per that doc.
//     submitBatch() below is the primitive that table will sit on top of —
//     it already does the scheduling/timeout/partial-result work, it just
//     doesn't yet know what an OP_ID is.

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include "thunder/image.hpp"
#include "thunder/wrapper_result.hpp"

namespace thunder {

class ImageRegistry;

// --------------------------------------------------------------------------
// Observable state (thunder_architecture.md, "Observable state")
// ---------------------------------------------------------------------------
enum class EngineState : uint8_t {
    Ready,     // initialized, idle, no script running
    Running,   // actively executing a script
    Degraded,  // a C-class error occurred; engine continues
    Crashed,   // B-class failure; engine performed a controlled abort
};

enum class FailureClass : uint8_t { A, B, C, D };

struct LastError {
    FailureClass klass = FailureClass::D;
    int code = 0;
    std::string message;
    std::chrono::system_clock::time_point timestamp{};
};

// Vortex-settable configuration
// `std::nullopt` means "not overridden at this level" so the priority chain in Note 2 (user > plugin > default) can be
// resolved without a separate sentinel value.
struct EngineConfig {
    std::optional<size_t> memoryLimitBytes;    // nullopt => 10% margin, computed live
    bool enableHangProtection = true;
    std::optional<uint32_t> taskTimeoutMs;     // nullopt => resolved via priority chain
    bool enableDetailedLogging = false;
    bool metricsEnabled = false;
};

// Opaque handles. Real IDs, not pointers — safe to hand across the JNI
// boundary the same way ImageHandle is (see image.hpp's rationale).
struct PluginHandle {
    uint64_t id = 0;
    [[nodiscard]] bool valid() const noexcept { return id != 0; }
};
struct ResultHandle {
    uint64_t id = 0;
    [[nodiscard]] bool valid() const noexcept { return id != 0; }
};

// thunder_architecture.md, "Result / Output contract". Versioned public API
// surface — a shape change here is a version-breaking change like any other.
struct ScriptResult {
    std::vector<Image> images;         // index-aligned with the original input list
    std::vector<NamedData> data;       // arbitrary structured output
    std::vector<int> succeeded;        // indices into the original input list
    std::vector<int> failed;           // ditto — partial results are first-class
};

class Governor {
public:
    struct BatchJob;  // fwd; full definition lives in governor.cpp
    struct QueueItem {
        std::shared_ptr<BatchJob> job;
        size_t index = 0;
    };


    using ErrorCallback = std::function<void(const LastError&)>;
    using PulseCallback = std::function<void(EngineState)>;  // Governor -> Vortex heartbeat
    using ImageTask = std::function<WrapperResult()>;        // one unit of scheduled work

    explicit Governor(ImageRegistry& registry);
    ~Governor();

    Governor(const Governor&) = delete;
    Governor& operator=(const Governor&) = delete;

    // --- Vortex-facing lifecycle -------------------------------------------------
    // initialize() runs the hardware-floor precondition check and derives
    // thread pool size / memory limit from the live environment before
    // flipping state to Ready. Throws if the hardware floor isn't met —
    // per thunder_architecture.md this "fails outright if unmet", it does
    // not produce a Degraded/Crashed state (there's no engine yet to be in
    // either state).
    void initialize(EngineConfig cfg);

    // STUB: real implementation needs the Vortex-side script validator and
    // the sol3 script-loading path. What's here today just reserves a
    // PluginHandle and records the path; it does not parse or validate Lua.
    PluginHandle loadPlugin(const std::string& path);

    // STUB: needs sol3 + the OP_ID table before a real Lua master thread can
    // run. What's here spins up the master-thread bookkeeping (state ->
    // Running, resets the pulse clock) so the watchdog and pulse machinery
    // below can be exercised/tested independently of Lua being wired up.
    ResultHandle runScript(PluginHandle handle);

    void shutdown();  // graceful stop

    // NOTE: deliberately no restart(). A-class recovery is "Vortex discards
    // this instance and constructs a new one" (see file header) — a method
    // that reinitializes a crashed Governor in place would imply trusting
    // state we've just said isn't trustworthy. shutdown() + destructor +
    // a fresh `Governor` + initialize() is the real sequence; it belongs
    // at the call site, not inside the class that just crashed.

    // --- Vortex-facing observable state ------------------------------------------
    [[nodiscard]] EngineState state() const noexcept { return state_.load(std::memory_order_acquire); }
    [[nodiscard]] LastError lastError() const;

    // --- Vortex-facing config -----------------------------------------------------
    // Settable at any time; per thunder_architecture.md, "config changes
    // apply on the next dispatched job, not immediately." We implement that
    // as a pending/active split rather than mutating live state, so an
    // in-flight job keeps running under the config it started with.
    void setConfig(EngineConfig cfg);
    [[nodiscard]] EngineConfig config() const;

    void setErrorCallback(ErrorCallback cb);
    void setPulseCallback(PulseCallback cb, std::chrono::milliseconds interval);

    // --- Core metrics: always readable by both Vortex and Lua --------------------
    [[nodiscard]] int32_t activeThreadCount() const noexcept { return threadsInUse_.load(std::memory_order_relaxed); }
    [[nodiscard]] size_t memoryLimitBytes() const noexcept { return resolvedMemoryLimitBytes_.load(std::memory_order_relaxed); }
    [[nodiscard]] size_t currentMemoryUsageBytes() const;

    // --- Extended metrics: gated by metrics_enabled -------------------------------
    // Returns nullopt when metrics_enabled is false, rather than a stale/zero
    // value, so callers can't mistake "gated off" for "measured zero".
    [[nodiscard]] std::optional<double> averageProcessingSpeedMs() const;

    // --- Master-thread liveness ----------------------------------------------------
    // The Lua master thread calls this periodically (once per Lua-level
    // "tick", or however the sol3 integration ends up exposing it) while a
    // script is running. See the file header for why this exists alongside
    // task_timeout_ms rather than instead of it.
    void masterPulse() noexcept;

    // --- Thread-limit gate ----------------------------------------------------------
    // Shared primitive: both the worker pool (growing to service a batch)
    // and engine.launch() (dev-spawned, but still an engine-facilitated
    // thread) must go through this. Matches "THREAD LIMIT | C" exactly:
    // returns false rather than throwing — the caller's request just isn't
    // scheduled, the engine itself does not crash.
    [[nodiscard]] bool tryAcquireThreadSlot() noexcept;
    void releaseThreadSlot() noexcept;

    // --- Generic scheduling primitive for AUTOMATIC/BATCH ---------------------------
    // Takes one ImageTask per unit of work (in practice: one closure per
    // image, each closure already bound to the right Tier-1 op_* call and
    // its resolved parameter bag — see engine_operations.md §2 on how that
    // bag gets resolved upstream of this call). This function:
    //   - enforces the bounded FIFO queue depth (architecture.md: "Excess
    //     work goes into a FIFO queue with a size limit — exceeding it
    //     throws an error or aborts")
    //   - runs each task under the per-image task_timeout_ms if hang
    //     protection is enabled
    //   - catches exceptions per-task (an OpenCV exception from one bad
    //     image must not fail the whole batch — see the partial-result note
    //     in "Failure behavior") and records that index into `failed`
    //     instead of `succeeded`
    // Throws std::runtime_error if the queue is already at maxQueueDepth().
    ResultHandle submitBatch(std::vector<ImageTask> perImageTasks);

    [[nodiscard]] bool isReady(ResultHandle handle) const;
    ScriptResult wait(ResultHandle handle);

    [[nodiscard]] size_t maxQueueDepth() const noexcept { return maxQueueDepth_; }
    void setMaxQueueDepth(size_t depth) noexcept { maxQueueDepth_ = depth; }

    // Plugin-level task-timeout override (Note 2's priority chain: user >
    // plugin > default). Set from plugin metadata when a script starts;
    // distinct from the Vortex/user-level override carried in EngineConfig.
    void setPluginTaskTimeoutOverride(std::optional<uint32_t> ms) noexcept;

private:
    void watchdogLoop();
    void workerLoop();
    void runOneTask(const std::shared_ptr<BatchJob>& job, size_t index);
    void recordOutcome(BatchJob& job, size_t index, bool ok);
    void transitionTo(EngineState next) noexcept;
    void raise(FailureClass klass, int code, const std::string& message);
    [[nodiscard]] uint32_t resolveTaskTimeoutMs() const;
    static size_t queryAvailableMemoryBytes();
    static int32_t queryHardwareThreadFloor();

    ImageRegistry& registry_;

    mutable std::mutex configMutex_;
    EngineConfig activeConfig_;   // snapshot in effect for in-flight jobs
    EngineConfig pendingConfig_;  // written by setConfig(); latched in at next job start

    std::atomic<EngineState> state_{EngineState::Ready};
    mutable std::mutex errorMutex_;
    LastError lastError_{};

    mutable std::mutex callbackMutex_;
    ErrorCallback errorCallback_;
    PulseCallback pulseCallback_;
    std::chrono::milliseconds pulseInterval_{1000};

    // See setPluginTaskTimeoutOverride(). -1 == unset.
    std::atomic<int64_t> pluginTaskTimeoutOverrideMs_{-1};

    // Thread accounting, shared by pool growth and engine.launch().
    std::atomic<int32_t> threadLimit_{0};
    std::atomic<int32_t> threadsInUse_{0};

    // Master-thread (Lua) liveness. Stored as a raw millisecond count since
    // steady_clock::time_point isn't trivially atomic on every platform.
    std::atomic<int64_t> lastMasterPulseMs_{0};
    std::atomic<bool> scriptRunning_{false};

    std::atomic<size_t> resolvedMemoryLimitBytes_{0};

    // Bounded FIFO for batch jobs — one entry per (job, image-index) pair,
    // not one entry per job, so worker threads can pull individual images
    // from different in-flight batches rather than serializing whole jobs.
    std::deque<QueueItem> queue_;
    mutable std::mutex queueMutex_;
    std::condition_variable queueCv_;
    size_t maxQueueDepth_ = 256;

    std::vector<std::thread> pool_;
    std::thread watchdog_;
    std::atomic<bool> shuttingDown_{false};

    mutable std::mutex jobsMutex_;
    std::unordered_map<uint64_t, std::shared_ptr<BatchJob>> jobs_;
    uint64_t nextHandleId_{1};

    mutable std::mutex pluginsMutex_;
    std::unordered_map<uint64_t, std::string> plugins_;  // id -> path, until sol3 wiring lands
};

}  // namespace thunder
