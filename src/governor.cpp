#include "thunder/governor.hpp"

#include <algorithm>
#include <fstream>
#include <future>
#include <istream>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>

#include "thunder/error.hpp"
#include "image_impl.hpp"  // endRun() releases the registry

namespace thunder {

    namespace {

        /**
         * Scans a "Key: value [unit]" style file (/proc/meminfo, /proc/self/status)
         * for one key and returns its numeric value.
         *
         * Lines are read whole and matched by prefix, so entries without a unit
         * or with a non-numeric value cannot desynchronize the parse.
         *
         * @param in   Stream positioned at the start of the file.
         * @param key  Key including its trailing colon, e.g. "MemAvailable:".
         * @return     The value, or std::nullopt if the key is absent or not numeric.
         */
        std::optional<long long> findNumericField(std::istream &in, const std::string_view key) {
            std::string line;
            while (std::getline(in, line)) {
                if (line.compare(0, key.size(), key) != 0) continue;
                std::istringstream fields(line.substr(key.size()));
                long long value = 0;
                if (fields >> value) return value;
                return std::nullopt;
            }
            return std::nullopt;
        }

    } // namespace

    /**
     * One unit of scheduled work, tracked from submission through completion.
     *
     * `items[i]` belongs to `tasks[i]` and is written by exactly one worker,
     * so no lock is needed for it. `done` is published last, so a waiter that
     * observes it may read every other field without further locking.
     */
    struct Governor::BatchJob {
        std::vector<ImageTask> tasks;
        std::vector<ItemResult> items;
        std::atomic<size_t> remaining{0};
        std::atomic<bool> done{false};
        std::mutex mtx;
        std::condition_variable cv;
    };

    /** Creates a governor bound to an image registry. Call initialize() before use. */
    Governor::Governor(ImageRegistry &registry) : registry_(registry) {
    }

    /** Stops all worker threads. Equivalent to shutdown(). */
    Governor::~Governor() { shutdown(); }

    /**
     * Returns the number of hardware threads of the machine.
     *
     * @throws EngineError ErrorCode::HardwareThreadCountUnavailable (A-class)
     *         if the runtime cannot report a thread count. There is no safe
     *         fallback: guessing would size the pool and thread limit wrongly.
     */
    int32_t Governor::queryHardwareThreadFloor() {
        const auto count = std::thread::hardware_concurrency();
        if (count == 0) {
            throwError(ErrorCode::HardwareThreadCountUnavailable,
                       "std::thread::hardware_concurrency() returned 0");
        }
        return static_cast<int32_t>(count);
    }

    /**
     * Returns the memory currently available to the system, in bytes, as
     * reported by "MemAvailable" in /proc/meminfo.
     *
     * @throws EngineError ErrorCode::AvailableMemoryUnavailable (A-class) if
     *         /proc/meminfo cannot be opened (including on platforms without
     *         procfs) or has no valid, positive MemAvailable entry. There is
     *         no safe fallback: the memory limit is derived from this value.
     */
    size_t Governor::queryAvailableMemoryBytes() {
        constexpr const char *kMeminfoPath = "/proc/meminfo";
        std::ifstream meminfo(kMeminfoPath);
        if (!meminfo) {
            throwError(ErrorCode::AvailableMemoryUnavailable,
                       std::string("cannot open ") + kMeminfoPath);
        }
        const auto availableKb = findNumericField(meminfo, "MemAvailable:");
        if (!availableKb || *availableKb <= 0) {
            throwError(ErrorCode::AvailableMemoryUnavailable,
                       std::string("no valid MemAvailable entry in ") + kMeminfoPath);
        }
        return static_cast<size_t>(*availableKb) * 1024;
    }

    /**
     * Boots the engine: validates the hardware, resolves the thread pool size
     * and memory limit, starts the worker pool and the watchdog, and moves
     * the engine to EngineState::Ready.
     *
     * All probing and validation happens before any state is changed or any
     * thread is started. If one of them fails, the failure is recorded
     * through raise() (lastError(), EngineState::Crashed, error callback) and
     * rethrown, so initialization halts with nothing to clean up.
     *
     * @param engineConfig  Initial configuration; its overrides take precedence
     *                      over values derived from the hardware.
     * @throws EngineError  A-class, for any failure listed above.
     */
    void Governor::initialize(EngineConfig engineConfig) {
        int32_t hwThreads = 0;
        int32_t poolSize = 0;
        size_t availableMemory = 0;
        try {
            // The hardware count is always the real one, independent of the
            // threadPoolSize override below: it bounds threadLimit_.
            hwThreads = queryHardwareThreadFloor();
            availableMemory = queryAvailableMemoryBytes();

            poolSize = engineConfig.threadPoolSize.value_or(hwThreads);
            if (poolSize <= 0) {
                throwError(ErrorCode::InvalidThreadPoolSize,
                           "got " + std::to_string(poolSize));
            }
        } catch (const EngineError &error) {
            raise(error);
            throw;
        }

        {
            std::lock_guard lock(configMutex_);
            activeConfig_ = engineConfig;
            pendingConfig_ = engineConfig;
        }

        const size_t limit = engineConfig.memoryLimitBytes.value_or(
            static_cast<size_t>(static_cast<double>(availableMemory) * 0.9));
        resolvedMemoryLimitBytes_.store(limit, std::memory_order_relaxed);

        threadLimit_.store(hwThreads, std::memory_order_relaxed);
        threadsInUse_ = std::make_shared<std::atomic<int32_t>>(0);  // fresh counter; see header
        shuttingDown_.store(false, std::memory_order_relaxed);

        pool_.reserve(static_cast<size_t>(poolSize));
        for (int32_t i = 0; i < poolSize; ++i) {
            pool_.emplace_back(&Governor::workerLoop, this);
        }
        watchdog_ = std::thread(&Governor::watchdogLoop, this);

        transitionTo(EngineState::Ready);
    }

    /**
     * Registers an already-validated Lua script and returns a handle to it.
     * Load once, run many times. Stub: no Lua parsing happens yet; the path is
     * only stored.
     */
    PluginHandle Governor::loadPlugin(const std::string &path) {
        std::lock_guard<std::mutex> lock(pluginsMutex_);
        const uint64_t id = nextHandleId_++;
        plugins_[id] = path;
        return PluginHandle{id};
    }

    /**
     * Executes the entry function of a loaded plugin.
     *
     * Latches the pending configuration, so a job finishes under the
     * configuration it started with. Stub: the sol3 invocation is not wired up
     * yet, so the engine goes Running and straight back to Ready, which keeps
     * the watchdog and pulse machinery testable without Lua.
     *
     * @throws std::invalid_argument if the handle is invalid or unknown.
     * @return An empty ResultHandle until a real ScriptResult exists.
     */
    ResultHandle Governor::runScript(PluginHandle handle) {
        if (!handle.valid()) {
            throw std::invalid_argument("runScript(): invalid PluginHandle");
        }
        {
            std::lock_guard<std::mutex> lock(pluginsMutex_);
            if (plugins_.find(handle.id) == plugins_.end()) {
                throw std::invalid_argument("runScript(): unknown PluginHandle");
            }
        }

        {
            std::lock_guard<std::mutex> lock(configMutex_);
            activeConfig_ = pendingConfig_;
        }

        recordScriptHeartbeat();
        scriptRunning_.store(true, std::memory_order_relaxed);
        transitionTo(EngineState::Running);

        scriptRunning_.store(false, std::memory_order_relaxed);
        transitionTo(EngineState::Ready);

        return ResultHandle{0};
    }

    /**
     * Stops the watchdog and the worker pool and joins their threads. Safe to
     * call more than once.
     *
     * The job that is currently running finishes normally. Jobs that have not
     * started yet are cancelled: each of their items fails with "engine shut
     * down before the job started", so nobody blocks forever in wait(). Once
     * this has been called, submitBatch() throws.
     */
    void Governor::shutdown() {
        std::deque<std::shared_ptr<BatchJob>> notStarted;
        {
            std::lock_guard<std::mutex> lock(queueMutex_);
            shuttingDown_.store(true, std::memory_order_release);
            notStarted.swap(pendingJobs_);
        }
        {
            // Wake the watchdog out of its (possibly long) sleep. Taking its
            // mutex between setting the flag and notifying rules out a lost
            // wake-up.
            std::lock_guard<std::mutex> lock(watchdogMutex_);
        }
        watchdogCv_.notify_all();
        for (const auto &job: notStarted) {
            cancelJob(job, "engine shut down before the job started");
        }

        queueCv_.notify_all();
        for (auto &t: pool_) {
            if (t.joinable()) t.join();
        }
        pool_.clear();
        if (watchdog_.joinable()) watchdog_.join();
    }

    /**
     * Stores a new configuration. It does not apply immediately: it is latched
     * into the active configuration when the next job starts (runScript() or
     * submitBatch()), so an in-flight job keeps the configuration it began with.
     */
    void Governor::setConfig(EngineConfig cfg) {
        std::lock_guard<std::mutex> lock(configMutex_);
        pendingConfig_ = cfg;
    }

    /** Returns the active configuration, i.e. the one the current job runs under. */
    EngineConfig Governor::config() const {
        std::lock_guard<std::mutex> lock(configMutex_);
        return activeConfig_;
    }

    /** Returns the most recent error recorded by raise(). */
    LastError Governor::lastError() const {
        std::lock_guard<std::mutex> lock(errorMutex_);
        return lastError_;
    }

    /**
     * Sets the callback invoked by raise() for every recorded error. The
     * callback runs on whichever thread raised the error, so it must be
     * thread-safe and must not block.
     */
    void Governor::setErrorCallback(ErrorCallback cb) {
        std::lock_guard<std::mutex> lock(callbackMutex_);
        errorCallback_ = std::move(cb);
    }

    /**
     * Sets the heartbeat callback and its interval. The watchdog thread calls
     * it with the current EngineState once per interval; Vortex uses the
     * stream of pulses to detect a crashed or frozen engine.
     */
    void Governor::setPulseCallback(PulseCallback cb, std::chrono::milliseconds interval) {
        {
            std::lock_guard<std::mutex> lock(callbackMutex_);
            pulseCallback_ = std::move(cb);
            pulseInterval_ = interval;
        }
        // The watchdog may be in the middle of a long sleep planned with the
        // old interval; make it re-plan now.
        {
            std::lock_guard<std::mutex> lock(watchdogMutex_);
            watchdogRefresh_.store(true, std::memory_order_release);
        }
        watchdogCv_.notify_all();
    }

    /** Publishes a new engine state. */
    void Governor::transitionTo(EngineState next) noexcept {
        state_.store(next, std::memory_order_release);
    }

    /**
     * Records an engine failure by code, building the error from the catalog.
     * Shorthand for raise(EngineError(code, detail)).
     *
     * @param code    Catalog code of the failure.
     * @param detail  Optional occurrence-specific context.
     */
    void Governor::raise(const ErrorCode code, const std::string &detail) {
        raise(EngineError(code, detail));
    }

    /**
     * Records an engine failure: stores it as lastError(), applies the state
     * transition of its class, and notifies the error callback.
     *
     * Class semantics:
     *  - A: EngineState::Crashed. The Governor does not attempt recovery;
     *       Vortex must discard this instance and restart the engine.
     *  - B: handled internally; the engine returns to Ready. This is why a
     *       killed hung plugin is a B-class failure and not an A.
     *  - C: EngineState::Degraded. A resource constraint (thread limit, task
     *       timeout) was hit and is reported for the plugin to act on; the
     *       engine keeps running.
     *  - D: debug information. No state transition. Raise it only when
     *       enableDetailedLogging is on.
     *
     * An ordinary per-item failure (bad image, bad parameters) is not raised
     * at all; see runOneTask(). Only engine-level constraint hits belong here.
     */
    void Governor::raise(const EngineError &error) {
        const LastError record{
            error.failureClass(), static_cast<int>(error.code()), error.what(), error.timestamp()
        };
        {
            std::lock_guard<std::mutex> lock(errorMutex_);
            lastError_ = record;
        }

        switch (error.failureClass()) {
            case FailureClass::A: transitionTo(EngineState::Crashed);
                break;
            case FailureClass::B: transitionTo(EngineState::Ready);
                break;
            case FailureClass::C: transitionTo(EngineState::Degraded);
                break;
            case FailureClass::D: break;
        }

        ErrorCallback cb;
        {
            std::lock_guard<std::mutex> lock(callbackMutex_);
            cb = errorCallback_;
        }
        if (cb) cb(record);
    }

    /**
     * Returns the resident set size (RSS) of this process in bytes, or 0 if
     * it cannot be read.
     */
    size_t Governor::currentMemoryUsageBytes() const {
        std::ifstream status("/proc/self/status");
        if (!status) return 0;
        std::string key, unit;
        long long value = 0;
        while (status >> key >> value >> unit) {
            if (key == "VmRSS:") return static_cast<size_t>(value) * 1024;
        }
        return 0;
    }

    /**
     * Returns the average time per task in milliseconds, or std::nullopt when
     * metrics are disabled. Also nullopt until per-task timing is recorded in
     * runOneTask(): returning 0 would look like a measurement, which is the
     * confusion metricsEnabled gating exists to prevent.
     */
    std::optional<double> Governor::averageProcessingSpeedMs() const {
        if (!config().metricsEnabled) return std::nullopt;
        return std::nullopt;
    }

    /** Marks the script's master thread as alive right now. Called by the script runner. */
    void Governor::recordScriptHeartbeat() const noexcept {
        using namespace std::chrono;
        lastMasterPulseMs_.store(
            duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count(),
            std::memory_order_relaxed);
    }

    /**
     * Tries to reserve one slot under the engine's thread limit.
     *
     * @return true if a slot was reserved (release it with releaseThreadSlot()),
     *         false if the limit is reached. The caller reports that case as
     *         ErrorCode::ThreadLimitReached; the requested work is not scheduled.
     */
    bool Governor::tryAcquireThreadSlot() noexcept {
        int32_t inUse = threadsInUse_->load(std::memory_order_relaxed);
        const int32_t limit = threadLimit_.load(std::memory_order_relaxed);
        while (inUse < limit) {
            if (threadsInUse_->compare_exchange_weak(inUse, inUse + 1, std::memory_order_acq_rel)) {
                return true;
            }
        }
        return false;
    }

    /** Returns a slot obtained from tryAcquireThreadSlot(). */
    void Governor::releaseThreadSlot() noexcept {
        threadsInUse_->fetch_sub(1, std::memory_order_acq_rel);
    }

    /**
     * Sets or clears the task timeout requested by the running plugin.
     * Takes part in resolveTaskTimeoutMs(); a user-defined value still wins.
     *
     * @param ms  Timeout in milliseconds, or std::nullopt to clear the override.
     */
    void Governor::setPluginTaskTimeoutOverride(std::optional<uint32_t> ms) noexcept {
        pluginTaskTimeoutOverrideMs_.store(ms ? static_cast<int64_t>(*ms) : -1, std::memory_order_relaxed);
    }

    /**
     * Resolves the effective task timeout in milliseconds by priority:
     * user-defined (EngineConfig), then plugin-defined, then the engine
     * default of 5000 ms (V1).
     */
    uint32_t Governor::resolveTaskTimeoutMs() const {
        const EngineConfig cfg = config();
        if (cfg.taskTimeoutMs) return *cfg.taskTimeoutMs;
        const int64_t pluginMs = pluginTaskTimeoutOverrideMs_.load(std::memory_order_relaxed);
        if (pluginMs >= 0) return static_cast<uint32_t>(pluginMs);
        return 5000;
    }

    /**
     * Splits a job into contiguous chunks and appends them to the work queue.
     * There is at most one chunk per worker thread and never more chunks than
     * tasks, and chunk sizes differ by at most one. Each worker later runs one
     * whole chunk, so no per-image queue contention exists.
     *
     * Also latches the pending configuration into the active one, since this
     * is when the job starts.
     *
     * The caller must hold queueMutex_ (lock order: queueMutex_, then configMutex_).
     */
    void Governor::dispatchChunksLocked(const std::shared_ptr<BatchJob> &job) {
        // This is the moment a job starts, so this is where the pending
        // configuration takes effect. Latching at submission instead would
        // let a job waiting in pendingJobs_ change the config of the job
        // that is running right now.
        {
            std::lock_guard<std::mutex> lock(configMutex_);
            activeConfig_ = pendingConfig_;
        }

        const size_t n = job->tasks.size();
        const size_t poolSize = pool_.size();
        const size_t chunkCount = std::max<size_t>(1, std::min(n, poolSize));
        const size_t base = n / chunkCount;
        const size_t remainder = n % chunkCount; // the first `remainder` chunks get one extra task

        size_t start = 0;
        for (size_t c = 0; c < chunkCount; ++c) {
            const size_t size = base + (c < remainder ? 1 : 0);
            if (size == 0) break;
            queue_.push_back(ChunkAssignment{job, start, start + size});
            start += size;
        }
    }

    /**
     * Called when the current job has finished. Clears it and, if another job
     * is waiting in pendingJobs_, makes it current and queues its chunks.
     * Workers that find the queue empty simply go back to waiting.
     */
    void Governor::advanceToNextJob() {
        std::shared_ptr<BatchJob> next;
        {
            std::lock_guard<std::mutex> lock(queueMutex_);
            currentJob_.reset();
            if (!pendingJobs_.empty()) {
                next = pendingJobs_.front();
                pendingJobs_.pop_front();
                currentJob_ = next;
                dispatchChunksLocked(next);
            }
        }
        if (next) queueCv_.notify_all();
    }

    /**
     * Schedules one task per image as a single job and returns immediately.
     *
     * Jobs run strictly one after another: if a job is already running, this
     * one waits in pendingJobs_ (FIFO, currently unbounded). Only one job's
     * chunks are ever in the work queue. The pending configuration is latched
     * into the active one when the job starts, not when it is submitted.
     *
     * @throws std::invalid_argument if no tasks are given.
     * @throws std::logic_error if the engine has been shut down.
     * @return Handle for isReady() and wait().
     */
    ResultHandle Governor::submitBatch(std::vector<ImageTask> perImageTasks) {
        recordScriptHeartbeat();
        if (perImageTasks.empty()) {
            throw std::invalid_argument("submitBatch(): no tasks given");
        }

        auto job = std::make_shared<BatchJob>();
        job->tasks = std::move(perImageTasks);
        job->items.resize(job->tasks.size());
        for (size_t i = 0; i < job->items.size(); ++i) {
            job->items[i].index = static_cast<int>(i);
            job->items[i].error = "task did not run";  // overwritten by the worker
        }
        job->remaining.store(job->tasks.size(), std::memory_order_relaxed);

        uint64_t id;
        {
            std::lock_guard<std::mutex> lock(queueMutex_);
            // Checked under queueMutex_, the same lock shutdown() holds when it
            // flips the flag and takes the pending jobs, so a job is either
            // refused here or is seen (and cancelled) by shutdown().
            if (shuttingDown_.load(std::memory_order_acquire)) {
                throw std::logic_error("submitBatch(): the engine has been shut down");
            }
            {
                std::lock_guard<std::mutex> jobsLock(jobsMutex_);  // order: queueMutex_, then jobsMutex_
                id = nextHandleId_++;
                jobs_[id] = job;
            }
            if (currentJob_) {
                pendingJobs_.push_back(job);
            } else {
                currentJob_ = job;
                dispatchChunksLocked(job);
            }
        }
        queueCv_.notify_all();
        return ResultHandle{id};
    }

    /**
     * Finishes a job that never started. Every item is marked Failed with the
     * given reason and the job is marked done, so any wait() on it returns.
     * No worker has touched such a job, so its items need no locking.
     */
    void Governor::cancelJob(const std::shared_ptr<BatchJob> &job, const std::string &reason) {
        for (size_t i = 0; i < job->items.size(); ++i) {
            ItemResult &item = job->items[i];
            item.index = static_cast<int>(i);
            item.status = ItemStatus::Failed;
            item.error = reason;
        }
        job->remaining.store(0, std::memory_order_relaxed);
        {
            std::lock_guard<std::mutex> lock(job->mtx);
            job->done.store(true, std::memory_order_release);
        }
        job->cv.notify_all();
    }

    /**
     * Non-blocking check of whether a submitted job has finished.
     *
     * @throws std::out_of_range if the handle is unknown (never issued, or dropped by endRun()).
     */
    bool Governor::isReady(ResultHandle handle) const {
        recordScriptHeartbeat();  // a polling script is alive
        std::shared_ptr<BatchJob> job;
        {
            std::lock_guard<std::mutex> lock(jobsMutex_);
            auto it = jobs_.find(handle.id);
            if (it == jobs_.end()) throw std::out_of_range("isReady(): unknown ResultHandle");
            job = it->second;
        }
        return job->done.load(std::memory_order_acquire);
    }

    /**
     * Blocks until the job finishes and returns its ScriptResult. Can be
     * called any number of times, from any thread: every call returns its own
     * copy. The job's result stays stored until endRun() drops it.
     *
     * @throws std::out_of_range if the handle is unknown (never issued, or
     *         dropped by endRun()).
     */
    ScriptResult Governor::wait(ResultHandle handle) {
        std::shared_ptr<BatchJob> job;
        {
            std::lock_guard<std::mutex> lock(jobsMutex_);
            auto it = jobs_.find(handle.id);
            if (it == jobs_.end()) throw std::out_of_range("wait(): unknown ResultHandle");
            job = it->second;
        }
        {
            // Wait in slices and record a heartbeat on each, so a long but
            // healthy batch is never mistaken for a hung script. The slice
            // only bounds how often we wake to pulse: completion still wakes
            // this thread immediately.
            std::unique_lock<std::mutex> lock(job->mtx);
            while (!job->done.load(std::memory_order_acquire)) {
                recordScriptHeartbeat();
                job->cv.wait_for(lock, timing::kWaitHeartbeatSlice,
                                 [&] { return job->done.load(std::memory_order_acquire); });
            }
        }

        // Once `done` is set nobody writes job->items any more, so any number
        // of waiters may copy it at the same time without a lock.
        ScriptResult result;
        result.items = job->items;
        result.finalize();
        return result;
    }

    /**
     * Ends a run: Vortex is done with the results. Drops every image in the
     * registry and every stored job result, and returns the engine
     * to Ready. Old ImageHandles and ResultHandles become invalid; plugins
     * stay loaded. Refuses while any work is in flight, since freeing images
     * under running tasks would fail them, and refuses on a Crashed engine,
     * which only a restart can recover.
     *
     * @throws std::logic_error if work is in flight or the engine is Crashed.
     */
    void Governor::endRun() {
        if (state() == EngineState::Crashed) {
            throw std::logic_error("endRun(): engine is Crashed and must be restarted");
        }
        {
            std::lock_guard<std::mutex> lock(queueMutex_);
            if (scriptRunning_.load(std::memory_order_relaxed) || currentJob_ || !pendingJobs_.empty()) {
                throw std::logic_error("endRun(): work is still in flight");
            }
        }
        {
            std::lock_guard<std::mutex> lock(jobsMutex_);
            jobs_.clear();
        }
        registry_.releaseAll();
        transitionTo(EngineState::Ready);
    }

    /**
     * Stores the outcome of one task. The call that accounts for the last
     * outstanding task of a job finishes the job: it first retires the job
     * from the scheduler (and starts the next pending one), and only then
     * marks it done and wakes its waiters. That order matters: a thread that
     * returns from wait() or sees isReady() == true must find the engine
     * already idle, otherwise an immediate endRun() could be refused while
     * the finished job is still registered as current. Starting the next job
     * first is safe, since every task of this job has already stored its
     * outcome.
     */
    void Governor::recordOutcome(BatchJob &job, const size_t index, ItemResult item) {
        item.index = static_cast<int>(index);
        job.items[index] = std::move(item);
        if (job.remaining.fetch_sub(1, std::memory_order_acq_rel) == 1) {
            advanceToNextJob();
            {
                std::lock_guard<std::mutex> lock(job.mtx);
                job.done.store(true, std::memory_order_release);
            }
            job.cv.notify_all();
        }
    }

    /**
     * Runs one task of a job and stores its ItemResult. Every item ends with
     * exactly one outcome: Ok, Failed (the task threw anything at all) or
     * TimedOut.
     *
     * An ordinary per-item failure (corrupt image, parameters rejected by
     * OpenCV) is data, not an engine-health event: it goes into the item's
     * status and error text for the plugin to read from ScriptResult and is
     * never raised as a C-class error. Otherwise every bad image in a batch
     * would look like a real thread-limit hit to anything listening on the
     * error callback. Its only other visibility is an opt-in D-class note
     * (ErrorCode::ItemFailed).
     *
     * With hang protection disabled the task runs inline. With it enabled the
     * task runs on a helper thread that is waited on for the resolved task
     * timeout. Two engine-level constraints can be hit, both reported as
     * C-class errors while the engine keeps running:
     *  - ThreadLimitReached: no slot for a helper thread, so the task runs
     *    inline without preemption instead of being dropped.
     *  - TaskTimeout: the item is recorded as TimedOut and the task abandoned.
     */
    void Governor::runOneTask(const std::shared_ptr<BatchJob> &job, size_t index) {
        const ImageTask &task = job->tasks[index];
        const EngineConfig cfg = config();
        const int itemIndex = static_cast<int>(index);

        auto describe = [](const std::exception_ptr &ep) -> std::string {
            try {
                std::rethrow_exception(ep);
            } catch (const std::exception &e) {
                return e.what();
            } catch (...) {
                return "unknown (non-std) exception";
            }
        };

        auto recordSuccess = [&](const WrapperResult &r) {
            recordOutcome(*job, index, makeSuccessItem(itemIndex, r));
        };

        auto recordFailure = [&](const ItemStatus status, std::string message) {
            if (cfg.enableDetailedLogging && status == ItemStatus::Failed) {
                raise(ErrorCode::ItemFailed, message);
            }
            ItemResult item;
            item.index = itemIndex;
            item.status = status;
            item.error = std::move(message);
            recordOutcome(*job, index, std::move(item));
        };

        auto runInline = [&]() {
            std::optional<WrapperResult> result;
            std::string error;
            try {
                result = task();
            } catch (...) {
                error = describe(std::current_exception());
            }
            if (result) recordSuccess(*result);
            else recordFailure(ItemStatus::Failed, std::move(error));
        };

        if (!cfg.enableHangProtection) {
            runInline();
            return;
        }

        if (!tryAcquireThreadSlot()) {
            raise(ErrorCode::ThreadLimitReached);
            runInline();
            return;
        }

        auto promise = std::make_shared<std::promise<WrapperResult> >();
        std::future<WrapperResult> future = promise->get_future();
        std::thread runner([task, promise]() {
            try {
                promise->set_value(task());
            } catch (...) {
                try { promise->set_exception(std::current_exception()); } catch (...) {
                }
            }
        });

        const auto timeoutMs = resolveTaskTimeoutMs();
        if (future.wait_for(std::chrono::milliseconds(timeoutMs)) == std::future_status::timeout) {
            raise(ErrorCode::TaskTimeout);
            recordFailure(ItemStatus::TimedOut,
                          "task exceeded the timeout of " + std::to_string(timeoutMs) + " ms");
            // A blocking OpenCV call cannot be interrupted, only abandoned.
            // The runner is detached and a reaper thread returns its thread
            // slot once, and if, the call eventually finishes. Until then the
            // slot stays occupied (the soft-hang caveat).
            runner.detach();
            // The reaper holds its own copy of the slot counter instead of
            // `this`, so it stays valid even if the Governor is destroyed
            // while the abandoned call is still running.
            std::thread([slots = threadsInUse_, fut = std::move(future)]() mutable {
                fut.wait();
                slots->fetch_sub(1, std::memory_order_acq_rel);
            }).detach();
            return;
        }

        releaseThreadSlot();
        runner.join();
        std::optional<WrapperResult> result;
        std::string error;
        try {
            result = future.get();
        } catch (...) {
            error = describe(std::current_exception());
        }
        if (result) recordSuccess(*result);
        else recordFailure(ItemStatus::Failed, std::move(error));
    }

    /**
     * Body of every pool thread. Waits for chunks on the work queue and runs
     * each one to completion, one runOneTask() per index, before taking the
     * next. The split into chunks was decided up front by
     * dispatchChunksLocked(). Exits once shutdown() is requested and the
     * queue is drained.
     */
    void Governor::workerLoop() {
        for (;;) {
            ChunkAssignment chunk;
            {
                std::unique_lock<std::mutex> lock(queueMutex_);
                queueCv_.wait(lock, [this] {
                    return shuttingDown_.load(std::memory_order_acquire) || !queue_.empty();
                });
                if (shuttingDown_.load(std::memory_order_acquire) && queue_.empty()) {
                    return;
                }
                chunk = std::move(queue_.front());
                queue_.pop_front();
            }
            for (size_t i = chunk.start; i < chunk.end; ++i) {
                runOneTask(chunk.job, i);
            }
        }
    }

    /**
     * Body of the watchdog thread. It sleeps until the next thing that needs
     * doing (at most timing::kWatchdogTick, or sooner if Vortex asked for a
     * shorter pulse interval), wakes immediately on shutdown, and then does
     * two things:
     *  - While a script is running with hang protection on, checks the master
     *    thread's last heartbeat. If it is older than
     *    timing::kMasterPulseDeadline, raises ErrorCode::MasterPulseMissed
     *    (B-class): the script is considered killed and the engine returns to
     *    Ready without a restart.
     *  - Sends the pulse callback to Vortex once per configured interval.
     *    The interval cannot be finer than what the watchdog wakes for, which
     *    is why it wakes at least that often while a callback is set.
     */
    void Governor::watchdogLoop() {
        using namespace std::chrono;
        auto lastPulseSent = steady_clock::now();

        while (true) {
            milliseconds sleepFor = timing::kWatchdogTick;
            {
                std::lock_guard<std::mutex> lock(callbackMutex_);
                if (pulseCallback_ && pulseInterval_ < sleepFor) {
                    sleepFor = std::max(pulseInterval_, milliseconds(1));
                }
            }
            {
                std::unique_lock<std::mutex> lock(watchdogMutex_);
                watchdogCv_.wait_for(lock, sleepFor, [&] {
                    return shuttingDown_.load(std::memory_order_acquire) ||
                           watchdogRefresh_.exchange(false, std::memory_order_acq_rel);
                });
            }
            if (shuttingDown_.load(std::memory_order_acquire)) {
                break;
            }

            if (scriptRunning_.load(std::memory_order_relaxed) && config().enableHangProtection) {
                const auto nowMs = duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
                const auto lastMs = lastMasterPulseMs_.load(std::memory_order_relaxed);
                if (lastMs != 0 && (nowMs - lastMs) > timing::kMasterPulseDeadline.count()) {
                    scriptRunning_.store(false, std::memory_order_relaxed);
                    raise(ErrorCode::MasterPulseMissed);
                }
            }

            PulseCallback cb;
            milliseconds interval{};
            {
                std::lock_guard<std::mutex> lock(callbackMutex_);
                cb = pulseCallback_;
                interval = pulseInterval_;
            }
            if (cb && (steady_clock::now() - lastPulseSent) >= interval) {
                lastPulseSent = steady_clock::now();
                cb(state());
            }
        }
    }
} // namespace thunder