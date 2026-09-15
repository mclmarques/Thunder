#pragma once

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

enum class EngineState : uint8_t {
    Ready,
    Running,
    Degraded,
    Crashed,
};

enum class FailureClass : uint8_t { A, B, C, D };

struct LastError {
    FailureClass type = FailureClass::D;
    int code = 0;
    std::string message;
    std::chrono::system_clock::time_point timestamp{};
};

// Vortex-settable configuration

struct EngineConfig {
    std::optional<size_t> memoryLimitBytes;
    bool enableHangProtection = true;
    std::optional<uint32_t> taskTimeoutMs;
    bool enableDetailedLogging = false;
    bool metricsEnabled = false;

    // nullopt => hardware_concurrency() (the normal case). An explicit
    // value lets Vortex reserve headroom (e.g. leave a core free for UI)
    // without touching the THREAD_LIMIT precondition check, which still
    // runs against the real hardware count regardless of this override —
    // see initialize().
    std::optional<int32_t> threadPoolSize;
};


struct PluginHandle {
    uint64_t id = 0;
    [[nodiscard]] bool valid() const noexcept { return id != 0; }
};
struct ResultHandle {
    uint64_t id = 0;
    [[nodiscard]] bool valid() const noexcept { return id != 0; }
};

struct ScriptResult {
    std::vector<Image> images;
    std::vector<NamedData> data;
    std::vector<int> succeeded;
    std::vector<int> failed;
};

class Governor {
public:
    struct BatchJob;  // fwd; full definition lives in governor.cpp

    // One contiguous slice of a job's task list, handed to a single worker
    // thread. Jobs run strictly sequentially (never two jobs' images
    // interleaved) — see the class-level scheduling note below — so at any
    // moment every ChunkAssignment in the queue belongs to the same
    // `job`. What varies is how many chunks exist and how big each one is,
    // which is decided once per job in dispatchChunksLocked(): the task
    // list is split into as many equal-sized (±1) pieces as there are
    // worker threads, e.g. 12 images over 6 threads -> six chunks of 2.
    struct ChunkAssignment {
        std::shared_ptr<BatchJob> job;
        size_t start = 0;  // inclusive
        size_t end = 0;    // exclusive
    };


    using ErrorCallback = std::function<void(const LastError&)>;
    using PulseCallback = std::function<void(EngineState)>;  // Governor -> Vortex heartbeat
    using ImageTask = std::function<WrapperResult()>;        // one unit of scheduled work

    explicit Governor(ImageRegistry& registry);
    ~Governor();

    Governor(const Governor&) = delete;
    Governor& operator=(const Governor&) = delete;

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

    void shutdown();

    [[nodiscard]] EngineState state() const noexcept { return state_.load(std::memory_order_acquire); }
    [[nodiscard]] LastError lastError() const;

    void setConfig(EngineConfig cfg);
    [[nodiscard]] EngineConfig config() const;

    void setErrorCallback(ErrorCallback cb);
    void setPulseCallback(PulseCallback cb, std::chrono::milliseconds interval);

    // --- Core metrics: always readable by both Vortex and Lua --------------------
    [[nodiscard]] int32_t activeThreadCount() const noexcept { return threadsInUse_.load(std::memory_order_relaxed); }
    [[nodiscard]] size_t memoryLimitBytes() const noexcept { return resolvedMemoryLimitBytes_.load(std::memory_order_relaxed); }
    [[nodiscard]] size_t currentMemoryUsageBytes() const;

    // Returns nullopt when metrics_enabled is false, rather than a stale/zero
    // value, so callers can't mistake "gated off" for "measured zero".
    [[nodiscard]] std::optional<double> averageProcessingSpeedMs() const;


    void recordScriptHeartbeat() noexcept;


    [[nodiscard]] bool tryAcquireThreadSlot() noexcept;
    void releaseThreadSlot() noexcept;


    // Jobs run one at a time, start to finish — no interleaving of images
    // from different submitBatch() calls, even though the current job
    // itself is split across all available worker threads (see
    // ChunkAssignment above). A job submitted while another is running is
    // queued FIFO and started only once the current one fully completes.
    //
    // The queue is currently unbounded — no admission-control rejection.
    // maxQueueDepth()/setMaxQueueDepth() exist as a forward-looking knob
    // for when that's needed, but submitBatch() does not consult it yet.
    ResultHandle submitBatch(std::vector<ImageTask> perImageTasks);

    [[nodiscard]] bool isReady(ResultHandle handle) const;
    ScriptResult wait(ResultHandle handle);

    // Not enforced yet — see the submitBatch() note above.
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

    void transitionTo(EngineState next) noexcept;
    void raise(FailureClass type, int code, const std::string& message);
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

    // Thread accounting for the timeout-preemption helper threads spawned
    // in runOneTask() (not the worker pool itself, which is a fixed size
    // decided once in initialize() and never grows) and for
    // engine.launch().
    std::atomic<int32_t> threadLimit_{0};
    std::atomic<int32_t> threadsInUse_{0};

    // Master-thread (Lua) liveness. Stored as a raw millisecond count since
    // steady_clock::time_point isn't trivially atomic on every platform.
    std::atomic<int64_t> lastMasterPulseMs_{0};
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
    size_t maxQueueDepth_ = 256;  // not enforced yet — see submitBatch()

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
