#include "thunder/governor.hpp"

#include <fstream>
#include <future>
#include <stdexcept>

namespace thunder {

// One unit of scheduled work, tracked from submission through completion.
// Lives entirely in the .cpp: nothing outside Governor needs its shape,
// only the shared_ptr<BatchJob> handle threaded through ChunkAssignment/jobs_.
struct Governor::BatchJob {
    std::vector<ImageTask> tasks;
    std::vector<std::optional<WrapperResult>> results;
    std::vector<int> succeeded;
    std::vector<int> failed;
    std::atomic<size_t> remaining{0};
    std::atomic<bool> done{false};
    std::mutex mtx;
    std::condition_variable cv;
};

Governor::Governor(ImageRegistry& registry) : registry_(registry) {}

Governor::~Governor() { shutdown(); }

// ---------------------------------------------------------------------------
// Lifecycle
// ---------------------------------------------------------------------------

int32_t Governor::queryHardwareThreadFloor() {
    const auto n = std::thread::hardware_concurrency();
    return n > 0 ? static_cast<int32_t>(n) : 4;  // 4 is a conservative guess, not a real floor
}

size_t Governor::queryAvailableMemoryBytes() {
    // Linux/Android only — matches the JNI/DirectByteBuffer context this
    // engine already assumes elsewhere (see image handoff in
    // thunder_architecture.md). Falls back rather than throwing so a
    // missing /proc doesn't block initialize() outright; the memory limit
    // parameter is adjustable at runtime anyway.
    std::ifstream meminfo("/proc/meminfo");
    if (!meminfo) {
        return size_t{1} << 30;  // 1 GiB fallback
    }
    std::string key, unit;
    long long value = 0;
    while (meminfo >> key >> value >> unit) {
        if (key == "MemAvailable:") {
            return static_cast<size_t>(value) * 1024;  // kB -> bytes
        }
    }
    return size_t{1} << 30;
}

void Governor::initialize(EngineConfig cfg) {
    // Hardware-floor precondition check. thunder_architecture.md: "fails
    // outright if unmet" — this throws rather than transitioning into any
    // EngineState, because there's no initialized engine yet to be in one.
    // Always against the real hardware count, independent of
    // cfg.threadPoolSize below.
    const int32_t hwThreads = queryHardwareThreadFloor();
    if (hwThreads <= 0) {
        throw std::runtime_error("Governor::initialize(): could not determine a usable thread count");
    }

    const int32_t poolSize = cfg.threadPoolSize.value_or(hwThreads);
    if (poolSize <= 0) {
        throw std::invalid_argument("Governor::initialize(): threadPoolSize override must be positive");
    }

    {
        std::lock_guard<std::mutex> lock(configMutex_);
        activeConfig_ = cfg;
        pendingConfig_ = cfg;
    }

    const size_t available = queryAvailableMemoryBytes();
    const size_t limit = cfg.memoryLimitBytes.value_or(
        static_cast<size_t>(static_cast<double>(available) * 0.9));
    resolvedMemoryLimitBytes_.store(limit, std::memory_order_relaxed);

    threadLimit_.store(hwThreads, std::memory_order_relaxed);
    threadsInUse_.store(0, std::memory_order_relaxed);
    shuttingDown_.store(false, std::memory_order_relaxed);

    pool_.reserve(static_cast<size_t>(poolSize));
    for (int32_t i = 0; i < poolSize; ++i) {
        pool_.emplace_back(&Governor::workerLoop, this);
    }
    watchdog_ = std::thread(&Governor::watchdogLoop, this);

    transitionTo(EngineState::Ready);
}

PluginHandle Governor::loadPlugin(const std::string& path) {
    // STUB — see header. Vortex has already validated the script; this just
    // reserves a handle. No Lua parsing happens here yet.
    std::lock_guard<std::mutex> lock(pluginsMutex_);
    const uint64_t id = nextHandleId_++;
    plugins_[id] = path;
    return PluginHandle{id};
}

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

    // Latch the active config for this run (architecture.md: "an in-flight
    // job finishes under the config it started with").
    {
        std::lock_guard<std::mutex> lock(configMutex_);
        activeConfig_ = pendingConfig_;
    }

    recordScriptHeartbeat();
    scriptRunning_.store(true, std::memory_order_relaxed);
    transitionTo(EngineState::Running);

    // STUB — this is where the master thread would actually invoke sol3
    // against the loaded Lua chunk. Until that's wired up, we just flip the
    // state back so the lifecycle is exercisable end-to-end for testing the
    // watchdog/pulse machinery independently of Lua being ready.
    scriptRunning_.store(false, std::memory_order_relaxed);
    transitionTo(EngineState::Ready);

    return ResultHandle{0};  // no real ScriptResult yet — nothing ran
}

void Governor::shutdown() {
    shuttingDown_.store(true, std::memory_order_release);
    queueCv_.notify_all();
    for (auto& t : pool_) {
        if (t.joinable()) t.join();
    }
    pool_.clear();
    if (watchdog_.joinable()) watchdog_.join();
}

// ---------------------------------------------------------------------------
// Config / error / callbacks
// ---------------------------------------------------------------------------

void Governor::setConfig(EngineConfig cfg) {
    std::lock_guard<std::mutex> lock(configMutex_);
    pendingConfig_ = cfg;
    // activeConfig_ deliberately untouched — see runScript()/submitBatch(),
    // which latch pendingConfig_ -> activeConfig_ at the start of each job.
}

EngineConfig Governor::config() const {
    std::lock_guard<std::mutex> lock(configMutex_);
    return activeConfig_;
}

LastError Governor::lastError() const {
    std::lock_guard<std::mutex> lock(errorMutex_);
    return lastError_;
}

void Governor::setErrorCallback(ErrorCallback cb) {
    std::lock_guard<std::mutex> lock(callbackMutex_);
    errorCallback_ = std::move(cb);
}

void Governor::setPulseCallback(PulseCallback cb, std::chrono::milliseconds interval) {
    std::lock_guard<std::mutex> lock(callbackMutex_);
    pulseCallback_ = std::move(cb);
    pulseInterval_ = interval;
}

void Governor::transitionTo(EngineState next) noexcept {
    state_.store(next, std::memory_order_release);
}

void Governor::raise(FailureClass type, int code, const std::string& message) {
    LastError err{type, code, message, std::chrono::system_clock::now()};
    {
        std::lock_guard<std::mutex> lock(errorMutex_);
        lastError_ = err;
    }

    // See file header for the class semantics ("who fixes it"):
    //   A -> Crashed. Governor does not attempt recovery itself — see the
    //        "ON RESTART" note in governor.hpp; Vortex must discard this
    //        instance.
    //   B -> handled internally; engine self-heals back to Ready. No new
    //        instance needed — this is what makes a killed hung/misbehaving
    //        plugin run a B and not an A.
    //   C -> Degraded; a resource constraint (thread limit, task timeout)
    //        was hit and reported straight through for the plugin to act
    //        on. The engine itself keeps running.
    //   D -> debug info only; no state transition. Callers should only
    //        raise(D, ...) when enableDetailedLogging is on — see
    //        runOneTask() for the pattern.
    // NOTE: an ordinary per-item failure (bad image, bad params) is NOT
    // routed through here at all — see runOneTask(). Only genuine
    // engine-level constraint hits belong in this channel.
    switch (type) {
        case FailureClass::A: transitionTo(EngineState::Crashed); break;
        case FailureClass::B: transitionTo(EngineState::Ready); break;
        case FailureClass::C: transitionTo(EngineState::Degraded); break;
        case FailureClass::D: break;
    }

    ErrorCallback cb;
    {
        std::lock_guard<std::mutex> lock(callbackMutex_);
        cb = errorCallback_;
    }
    if (cb) cb(err);
}

// ---------------------------------------------------------------------------
// Metrics
// ---------------------------------------------------------------------------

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

std::optional<double> Governor::averageProcessingSpeedMs() const {
    if (!config().metricsEnabled) return std::nullopt;
    // TODO: wire up once per-task timing is actually being recorded in
    // runOneTask(). Returning 0 here (rather than nullopt) would look like
    // a measured value, which is exactly the confusion metricsEnabled
    // gating is meant to prevent — so this stays nullopt until it's real.
    return std::nullopt;
}

// ---------------------------------------------------------------------------
// Master-thread liveness
// ---------------------------------------------------------------------------

void Governor::recordScriptHeartbeat() noexcept {
    using namespace std::chrono;
    lastMasterPulseMs_.store(
        duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count(),
        std::memory_order_relaxed);
}

// ---------------------------------------------------------------------------
// Thread-limit gate
// ---------------------------------------------------------------------------

bool Governor::tryAcquireThreadSlot() noexcept {
    int32_t inUse = threadsInUse_.load(std::memory_order_relaxed);
    const int32_t limit = threadLimit_.load(std::memory_order_relaxed);
    while (inUse < limit) {
        if (threadsInUse_.compare_exchange_weak(inUse, inUse + 1, std::memory_order_acq_rel)) {
            return true;
        }
    }
    return false;  // THREAD LIMIT | C — caller's request just isn't scheduled
}

void Governor::releaseThreadSlot() noexcept {
    threadsInUse_.fetch_sub(1, std::memory_order_acq_rel);
}

// ---------------------------------------------------------------------------
// Task timeout resolution (Note 2's priority chain: user > plugin > default)
// ---------------------------------------------------------------------------

void Governor::setPluginTaskTimeoutOverride(std::optional<uint32_t> ms) noexcept {
    pluginTaskTimeoutOverrideMs_.store(ms ? static_cast<int64_t>(*ms) : -1, std::memory_order_relaxed);
}

uint32_t Governor::resolveTaskTimeoutMs() const {
    const EngineConfig cfg = config();
    if (cfg.taskTimeoutMs) return *cfg.taskTimeoutMs;                       // 1. user-defined
    const int64_t pluginMs = pluginTaskTimeoutOverrideMs_.load(std::memory_order_relaxed);
    if (pluginMs >= 0) return static_cast<uint32_t>(pluginMs);              // 2. plugin-defined
    return 5000;                                                            // 3. default (V1)
}

// ---------------------------------------------------------------------------
// Scheduling: sequential jobs, each split into equal chunks across threads
// ---------------------------------------------------------------------------

void Governor::dispatchChunksLocked(const std::shared_ptr<BatchJob>& job) {
    const size_t n = job->tasks.size();
    const size_t poolSize = pool_.size();
    // Never split into more chunks than there are images, and never more
    // than one chunk per worker thread.
    const size_t chunkCount = std::max<size_t>(1, std::min(n, poolSize));
    const size_t base = n / chunkCount;
    const size_t remainder = n % chunkCount;  // first `remainder` chunks get one extra task

    size_t start = 0;
    for (size_t c = 0; c < chunkCount; ++c) {
        const size_t size = base + (c < remainder ? 1 : 0);
        if (size == 0) break;  // fewer tasks than pool slots — later chunks are empty, stop
        queue_.push_back(ChunkAssignment{job, start, start + size});
        start += size;
    }
}

void Governor::advanceToNextJob() {
    std::shared_ptr<BatchJob> next;
    {
        std::lock_guard<std::mutex> lock(queueMutex_);
        currentJob_.reset();  // the job that just finished is no longer current
        if (!pendingJobs_.empty()) {
            next = pendingJobs_.front();
            pendingJobs_.pop_front();
            currentJob_ = next;
            dispatchChunksLocked(next);
        }
    }
    if (next) queueCv_.notify_all();
    // If there's nothing pending, worker threads simply find queue_ empty
    // and go back to waiting — no explicit "idle" state needed.
}

ResultHandle Governor::submitBatch(std::vector<ImageTask> perImageTasks) {
    if (perImageTasks.empty()) {
        throw std::invalid_argument("submitBatch(): no tasks given");
    }

    // Latch config for this job, same as runScript().
    {
        std::lock_guard<std::mutex> lock(configMutex_);
        activeConfig_ = pendingConfig_;
    }

    auto job = std::make_shared<BatchJob>();
    job->tasks = std::move(perImageTasks);
    job->results.resize(job->tasks.size());
    job->remaining.store(job->tasks.size(), std::memory_order_relaxed);

    uint64_t id;
    {
        std::lock_guard<std::mutex> lock(jobsMutex_);
        id = nextHandleId_++;
        jobs_[id] = job;
    }

    // Jobs are strictly sequential: if one is already running, this one
    // just waits its turn in pendingJobs_ (FIFO, currently unbounded — see
    // the maxQueueDepth_ note in governor.hpp). Only ever one job's chunks
    // sit in `queue_` at a time.
    {
        std::lock_guard<std::mutex> lock(queueMutex_);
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

bool Governor::isReady(ResultHandle handle) const {
    std::shared_ptr<BatchJob> job;
    {
        std::lock_guard<std::mutex> lock(jobsMutex_);
        auto it = jobs_.find(handle.id);
        if (it == jobs_.end()) throw std::out_of_range("isReady(): unknown ResultHandle");
        job = it->second;
    }
    return job->done.load(std::memory_order_acquire);
}

ScriptResult Governor::wait(ResultHandle handle) {
    std::shared_ptr<BatchJob> job;
    {
        std::lock_guard<std::mutex> lock(jobsMutex_);
        auto it = jobs_.find(handle.id);
        if (it == jobs_.end()) throw std::out_of_range("wait(): unknown ResultHandle");
        job = it->second;
    }
    {
        std::unique_lock<std::mutex> lock(job->mtx);
        job->cv.wait(lock, [&] { return job->done.load(std::memory_order_acquire); });
    }

    ScriptResult result;
    result.succeeded = job->succeeded;
    result.failed = job->failed;
    for (auto& r : job->results) {
        if (!r) continue;
        if (r->hasImage()) result.images.push_back(r->image());
        if (r->hasData()) result.data.push_back(NamedData{std::string{}, r->data()});
    }

    std::lock_guard<std::mutex> lock(jobsMutex_);
    jobs_.erase(handle.id);
    return result;
}

void Governor::recordOutcome(BatchJob& job, size_t index, bool ok) {
    {
        std::lock_guard<std::mutex> lock(job.mtx);
        if (ok) job.succeeded.push_back(static_cast<int>(index));
        else job.failed.push_back(static_cast<int>(index));
    }
    if (job.remaining.fetch_sub(1, std::memory_order_acq_rel) == 1) {
        // Last outstanding item for this job, across every chunk — by
        // definition every worker holding a piece of it has already
        // finished calling recordOutcome for its own slice (see
        // dispatchChunksLocked()'s doc comment for why this is safe to act
        // on immediately rather than waiting for those workers to return
        // to workerLoop() first).
        {
            std::lock_guard<std::mutex> lock(job.mtx);
            job.done.store(true, std::memory_order_release);
        }
        job.cv.notify_all();
        advanceToNextJob();
    }
}

void Governor::runOneTask(const std::shared_ptr<BatchJob>& job, size_t index) {
    const ImageTask& task = job->tasks[index];
    const EngineConfig cfg = config();

    // An ordinary per-item failure (corrupt image, bad params rejected by
    // OpenCV) is data, not an engine-health event — see the file header's
    // "IMPORTANT" note. It goes straight into job->failed for the plugin to
    // see via ScriptResult; it must NOT go through raise(C, ...), or every
    // bad image in a batch would look identical to a real thread-limit hit
    // to anything listening on the error callback. The only visibility it
    // gets is an opt-in D-class debug note.
    auto recordItemFailure = [&](const std::exception& e) {
        if (cfg.enableDetailedLogging) {
            raise(FailureClass::D, 0, std::string("item failed (data, not an engine fault): ") + e.what());
        }
        recordOutcome(*job, index, false);
    };

    auto runInline = [&]() {
        try {
            job->results[index] = task();
            recordOutcome(*job, index, true);
        } catch (const std::exception& e) {
            recordItemFailure(e);
        }
    };

    if (!cfg.enableHangProtection) {
        runInline();
        return;
    }

    // Preemptive timeout needs a helper thread — an arbitrary blocking
    // OpenCV call can't be interrupted in place, only abandoned. This is
    // the same soft-hang limitation thunder_architecture.md already flags
    // for enable_hang_protection=false, just scoped to a single task
    // instead of the whole engine: we stop *waiting* on the timeout, but
    // the underlying OS thread may keep running until it finishes on its
    // own. A background reaper below reclaims its thread-limit slot once
    // that eventually happens, so the leak isn't permanent.
    if (!tryAcquireThreadSlot()) {
        // Genuine engine-level constraint (THREAD_LIMIT) — this IS a
        // C-class event: reported straight through, engine keeps running,
        // the plugin decides what to do. Degrades gracefully to running
        // the item without preemption rather than dropping it outright.
        raise(FailureClass::C, 1, "thread limit reached; running task without hang protection");
        runInline();
        return;
    }

    auto promise = std::make_shared<std::promise<WrapperResult>>();
    std::future<WrapperResult> future = promise->get_future();
    std::thread runner([task, promise]() {
        try {
            promise->set_value(task());
        } catch (...) {
            try { promise->set_exception(std::current_exception()); } catch (...) {}
        }
    });

    const auto timeoutMs = resolveTaskTimeoutMs();
    if (future.wait_for(std::chrono::milliseconds(timeoutMs)) == std::future_status::timeout) {
        // Genuine engine-level constraint (task_timeout_ms) — also
        // C-class, same reasoning as the thread-limit branch above.
        raise(FailureClass::C, 2, "task exceeded task_timeout_ms; abandoning (soft-hang caveat)");
        recordOutcome(*job, index, false);
        runner.detach();
        std::thread([this, fut = std::move(future)]() mutable {
            fut.wait();          // best-effort reclaim once/if it finishes
            releaseThreadSlot();
        }).detach();
        return;
    }

    releaseThreadSlot();
    runner.join();
    try {
        job->results[index] = future.get();
        recordOutcome(*job, index, true);
    } catch (const std::exception& e) {
        recordItemFailure(e);
    }
}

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
        // A chunk is one contiguous slice of the current job — process it
        // to completion (one runOneTask() per index) before going back to
        // look for more work, rather than returning to the queue after
        // every single image. This is the "equal division of labor" part:
        // dispatchChunksLocked() already decided this worker's share up
        // front, so there's no per-image queue contention to arbitrate.
        for (size_t i = chunk.start; i < chunk.end; ++i) {
            runOneTask(chunk.job, i);
        }
    }
}

// ---------------------------------------------------------------------------
// Watchdog: master-thread liveness + Governor -> Vortex heartbeat
// ---------------------------------------------------------------------------

void Governor::watchdogLoop() {
    using namespace std::chrono;
    auto lastPulseSent = steady_clock::now();

    while (!shuttingDown_.load(std::memory_order_acquire)) {
        std::this_thread::sleep_for(milliseconds(100));

        if (scriptRunning_.load(std::memory_order_relaxed) && config().enableHangProtection) {
            const auto nowMs = duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
            const auto lastMs = lastMasterPulseMs_.load(std::memory_order_relaxed);
            // NOTE: no dedicated master_pulse_timeout_ms parameter exists
            // yet in thunder_architecture.md's config table — this reuses
            // task_timeout_ms with a heuristic multiplier as a placeholder.
            // Worth formalizing as its own knob once this is validated.
            const int64_t masterTimeoutMs = static_cast<int64_t>(resolveTaskTimeoutMs()) * 4;
            if (lastMs != 0 && (nowMs - lastMs) > masterTimeoutMs) {
                scriptRunning_.store(false, std::memory_order_relaxed);
                // B-class: self-healed back to Ready inside raise(), no
                // restart() requested from Vortex. See conversation notes
                // on why a killed/hung script is B and not A.
                raise(FailureClass::B, 10,
                      "master thread missed its pulse deadline — presumed hung; killed and reset to Ready");
            }
        }

        PulseCallback cb;
        std::chrono::milliseconds interval{};
        {
            std::lock_guard<std::mutex> lock(callbackMutex_);
            cb = pulseCallback_;
            interval = pulseInterval_;
        }
        if (cb && (steady_clock::now() - lastPulseSent) >= interval) {
            cb(state());
            lastPulseSent = steady_clock::now();
        }
    }
}

}  // namespace thunder
