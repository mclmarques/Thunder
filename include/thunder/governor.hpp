#pragma once

#include "thunder/export.hpp"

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

#include "thunder/engine_timing.hpp"
#include "thunder/error.hpp"
#include "thunder/image.hpp"
#include "thunder/script_result.hpp"
#include "thunder/wrapper_result.hpp"

namespace thunder {

class ImageRegistry;

enum class EngineState : uint8_t {
    Ready,
    Running,
    Degraded,
    Crashed,
};

struct THUNDER_API LastError {
    FailureClass type = FailureClass::D;
    int code = 0;
    std::string message;
    std::chrono::system_clock::time_point timestamp{};
};

// Vortex-settable configuration

struct THUNDER_API EngineConfig {
    std::optional<size_t> memoryLimitBytes;
    bool enableHangProtection = true;
    std::optional<uint32_t> taskTimeoutMs;
    bool enableDetailedLogging = false;
    bool metricsEnabled = false;


    std::optional<int32_t> threadPoolSize;
};


struct THUNDER_API PluginHandle {
    uint64_t id = 0;
    [[nodiscard]] bool valid() const noexcept { return id != 0; }
};
struct THUNDER_API ResultHandle {
    uint64_t id = 0;
    [[nodiscard]] bool valid() const noexcept { return id != 0; }
};

// ScriptResult / ItemResult live in thunder/script_result.hpp

class Governor {
public:
    struct BatchJob;

    struct ChunkAssignment {
        std::shared_ptr<BatchJob> job;
        size_t start = 0;  // inclusive
        size_t end = 0;    // exclusive
    };


    using ErrorCallback = std::function<void(const LastError&)>;
    using PulseCallback = std::function<void(EngineState)>;  // Governor -> Vortex heartbeat
    using ImageTask = std::function<WrapperResult()>;        // one unit of scheduled work

    // `abandonedTasks` counts tasks that were abandoned after a timeout and are
    // still running. The caller may pass its own counter so the count survives
    // this Governor (the Engine does, across restarts); by default a private
    // one is used.
    explicit Governor(ImageRegistry& registry,
                      std::shared_ptr<std::atomic<int32_t>> abandonedTasks =
                          std::make_shared<std::atomic<int32_t>>(0));
    ~Governor();

    Governor(const Governor&) = delete;
    Governor& operator=(const Governor&) = delete;

    void initialize(EngineConfig engineConfig);

    // STUB: real implementation needs the Vortex-side script validator and
    // the sol3 script-loading path. What's here today just reserves a
    // PluginHandle and records the path; it does not parse or validate Lua.
    PluginHandle loadPlugin(const std::string& path);

    // STUB: needs sol3 + the OP_ID table before a real Lua master thread can
    // run. What's here spins up the master-thread bookkeeping (state ->
    // Running, resets the pulse clock) so the watchdog and pulse machinery
    // below can be exercised/tested independently of Lua being wired up.
    ResultHandle runScript(PluginHandle handle);

    void shutdown();

    [[nodiscard]] EngineState state() const noexcept { return state_.load(std::memory_order_acquire); }
    [[nodiscard]] LastError lastError() const;

    void setConfig(EngineConfig cfg);
    [[nodiscard]] EngineConfig config() const;

    void setErrorCallback(ErrorCallback cb);
    void setPulseCallback(PulseCallback cb, std::chrono::milliseconds interval);

    // --- Core metrics: always readable by both Vortex and Lua --------------------
    [[nodiscard]] int32_t activeThreadCount() const noexcept { return busyWorkers_.load(std::memory_order_relaxed); }
    // Worker threads that still pull work: the pool size minus workers that were
    // abandoned and not replaced. 0 means no job can run any more.
    [[nodiscard]] int32_t liveWorkerCount() const noexcept { return liveWorkers_.load(std::memory_order_relaxed); }
    // Tasks abandoned after a timeout that have not returned yet. Such a task
    // may still read and write the pixel buffers it was given, so a caller that
    // owns those buffers must not free them while this is above zero.
    [[nodiscard]] int32_t abandonedTaskCount() const noexcept { return abandonedTasks_->load(std::memory_order_relaxed); }
    [[nodiscard]] size_t memoryLimitBytes() const noexcept { return resolvedMemoryLimitBytes_.load(std::memory_order_relaxed); }
    [[nodiscard]] size_t currentMemoryUsageBytes() const;

    // Returns nullopt when metrics_enabled is false
    [[nodiscard]] std::optional<double> averageProcessingSpeedMs() const;


    // Marks the script's master thread as alive. Recorded automatically by
    // submitBatch(), isReady() and wait() (at least every
    // timing::kWaitHeartbeatSlice while blocked), so a script only needs to
    // call this itself if it runs long stretches without touching the engine.
    void recordScriptHeartbeat() const noexcept;


    [[nodiscard]] bool tryAcquireThreadSlot() noexcept;
    void releaseThreadSlot() noexcept;


    // Jobs run one at a time, start to finish — no interleaving of images
    // from different submitBatch() calls, even though the current job
    // itself is split across all available worker threads. A job submitted while another is running is
    // queued FIFO and started only once the current one fully completes.
    //
    ResultHandle submitBatch(std::vector<ImageTask> perImageTasks);

    [[nodiscard]] bool isReady(ResultHandle handle) const;
    // Blocks until the job is done. Repeatable: every call returns a fresh copy
    // of the result, which stays stored until endRun() drops it.
    ScriptResult wait(ResultHandle handle);

    // Release trigger. Vortex calls this when it has finished reading the
    // results of a run. The engine then drops everything the run produced
    // (every image in the registry, plus every stored job result)
    // and returns to Ready, which also clears Degraded. Plugins stay loaded.
    // Throws std::logic_error while work is still in flight or if the engine
    // is Crashed (a crashed engine must be restarted, not reused).
    void endRun();
    void releaseImage(const Image& image);

    // Not enforced yet — to be defined in the future
    [[nodiscard]] size_t maxQueueDepth() const noexcept { return maxQueueDepth_; }
    void setMaxQueueDepth(size_t depth) noexcept { maxQueueDepth_ = depth; }

    // Plugin-level task-timeout override (Note 2's priority chain: user >
    // plugin > default). Set from plugin metadata when a script starts;
    // distinct from the Vortex/user-level override carried in EngineConfig.
    void setPluginTaskTimeoutOverride(std::optional<uint32_t> ms) noexcept;

private:
    // Per-worker bookkeeping shared with the watchdog; defined in governor.cpp.
    struct Worker;

    void watchdogLoop();
    void workerLoop(std::shared_ptr<Worker> self);

    // Runs one task on the calling worker thread and stores its ItemResult.
    // Returns false if the watchdog abandoned this worker while the task ran;
    // the worker must then exit without touching the Governor.
    bool runOneTask(const std::shared_ptr<Worker>& worker, const std::shared_ptr<BatchJob>& job,
                    size_t index, size_t chunkEnd);

    // Starts one pool worker. Caller must hold workersMutex_.
    std::shared_ptr<Worker> spawnWorkerLocked();

    // --- hang protection (see the "Task timeouts" notes in governor.cpp) ---
    // A worker calls this after publishing a task deadline; it wakes the
    // watchdog only if the deadline is earlier than the watchdog planned for.
    void announceDeadline(std::chrono::steady_clock::time_point deadline);
    // Earliest deadline of any running task (time_point::max() if none).
    [[nodiscard]] std::chrono::steady_clock::time_point earliestDeadline();
    // Abandons every worker whose task passed its deadline.
    void abandonExpiredWorkers(std::chrono::steady_clock::time_point now);
    // Fails all queued work when no worker thread is left to run it.
    void failStrandedWork();

    void recordOutcome(BatchJob& job, size_t index, ItemResult item);

    // Splits `job`'s task list into as many equal-sized (±1) contiguous
    // chunks as there are worker threads (fewer if the job has fewer tasks
    // than threads) and pushes one ChunkAssignment per chunk onto queue_.
    // Caller must hold queueMutex_ — this only touches queue_, it doesn't
    // lock anything itself, so it can be called from both submitBatch()
    // (job starts immediately, engine was idle) and advanceToNextJob()
    // (job starts because the previous one just finished).
    void dispatchChunksLocked(const std::shared_ptr<BatchJob>& job);

    // Called exactly once per job, from recordOutcome() at the moment that
    // job's last outstanding item completes. Clears currentJob_ and, if
    // pendingJobs_ isn't empty, pops and starts the next one. This is the
    // "sequential" part of the scheduler: nothing else ever sets
    // currentJob_.
    void advanceToNextJob();

    // Finishes a job that never started: every item becomes Failed with
    // `reason`, and the job is marked done so wait() returns. Must only be
    // called for a job no worker has touched (i.e. one still in pendingJobs_).
    void cancelJob(const std::shared_ptr<BatchJob>& job, const std::string& reason);

    void transitionTo(EngineState next) noexcept;

    /**
     * Records an engine failure by catalog code. Shorthand for
     * raise(EngineError(code, detail)).
     */
    void raise(ErrorCode code, const std::string& detail = {});

    /**
     * Records an engine failure: stores it as lastError(), applies the state
     * transition of its failure class and notifies the error callback.
     */
    void raise(const EngineError& error);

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
    std::chrono::milliseconds pulseInterval_{timing::kVortexPulseInterval};

    // See setPluginTaskTimeoutOverride(). -1 == unset.
    std::atomic<int64_t> pluginTaskTimeoutOverrideMs_{-1};

    // Thread accounting. threadLimit_ (the machine's hardware thread count)
    // bounds the threads that live OUTSIDE the worker pool: workers abandoned
    // after a timeout, and later the threads of engine.launch(). Each such
    // thread holds one slot of threadsInUse_ until it finishes. The pool
    // itself is not counted. When no slot is free, a stuck worker is not
    // replaced (ErrorCode::ThreadLimitReached) and the pool shrinks.
    std::atomic<int32_t> threadLimit_{0};
    // See abandonedTaskCount(). Shared so an abandoned worker can decrement it
    // after the Governor is gone.
    std::shared_ptr<std::atomic<int32_t>> abandonedTasks_;
    // Shared (not a plain atomic) because an abandoned worker may outlive the
    // Governor. It holds its own copy of this pointer and returns its slot
    // there, so it never touches the Governor.
    std::shared_ptr<std::atomic<int32_t>> threadsInUse_ = std::make_shared<std::atomic<int32_t>>(0);

    // Master-thread (Lua) liveness. Stored as a raw millisecond count since
    // steady_clock::time_point isn't trivially atomic on every platform.
    mutable std::atomic<int64_t> lastMasterPulseMs_{0};  // mutable: recording a pulse is not a state change
    std::atomic<bool> scriptRunning_{false};

    std::atomic<size_t> resolvedMemoryLimitBytes_{0};

    // Sequential job scheduling: at most one of these is non-null at a
    // time. currentJob_ is the job whose chunks are presently sitting in
    // (or being drained from) `queue_`; pendingJobs_ holds whatever was
    // submitted while it was busy, FIFO, unbounded (see submitBatch()).
    std::shared_ptr<BatchJob> currentJob_;
    std::deque<std::shared_ptr<BatchJob>> pendingJobs_;

    std::deque<ChunkAssignment> queue_;
    mutable std::mutex queueMutex_;
    std::condition_variable queueCv_;
    size_t maxQueueDepth_ = 256;  // not enforced yet

    // The worker pool. Workers abandoned after a timeout are removed from this
    // list and detached. liveWorkers_ counts the workers that still pull work
    // (the pool minus abandoned ones that were not replaced); shutdown() waits
    // for it to reach zero. busyWorkers_ counts workers inside a task right now.
    std::mutex workersMutex_;
    std::condition_variable workersCv_;
    std::vector<std::shared_ptr<Worker>> workers_;   // guarded by workersMutex_
    std::atomic<int32_t> liveWorkers_{0};
    std::atomic<int32_t> busyWorkers_{0};

    std::thread watchdog_;
    std::atomic<bool> shuttingDown_{false};
    std::atomic<bool> watchdogStop_{false};

    // The watchdog sleeps on watchdogCv_ instead of a fixed sleep, so
    // shutdown() and setPulseCallback() can wake it at once however long its
    // tick is. watchdogRefresh_ tells it to re-read its settings.
    std::mutex watchdogMutex_;
    std::condition_variable watchdogCv_;
    std::atomic<bool> watchdogRefresh_{false};
    // The instant the watchdog planned to wake next; guarded by watchdogMutex_.
    std::chrono::steady_clock::time_point plannedWake_ = std::chrono::steady_clock::time_point::max();

    mutable std::mutex jobsMutex_;
    std::unordered_map<uint64_t, std::shared_ptr<BatchJob>> jobs_;
    uint64_t nextHandleId_{1};

    mutable std::mutex pluginsMutex_;
    std::unordered_map<uint64_t, std::string> plugins_;  // id -> path, until sol3 wiring is done
};

}  // namespace thunder