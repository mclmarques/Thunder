#include "thunder/engine.hpp"

#include <stdexcept>
#include <thread>
#include <utility>

#include "opencv2/core/mat.hpp"

#include "engine_core.hpp"
#include "image_impl.hpp"

namespace thunder {

    namespace {
        // A ResultHandle handed to Vortex carries the number of the engine
        // instance that issued it in its upper bits. After a restart the new
        // Governor numbers its jobs from 1 again; without this, an old handle
        // could silently match a new, unrelated job.
        constexpr int kEpochShift = 40;
        constexpr uint64_t kInnerMask = (uint64_t{1} << kEpochShift) - 1;

        ResultHandle encodeHandle(const uint64_t epoch, const ResultHandle inner) {
            return ResultHandle{(epoch << kEpochShift) | (inner.id & kInnerMask)};
        }
    } // namespace

    Engine::Engine() = default;

    Engine::~Engine() {
        shutdown();
    }

    // ---- internals --------------------------------------------------------

    std::shared_ptr<Engine::Core> Engine::current() const {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!core_) {
            throw std::logic_error("Engine is not initialized");
        }
        return core_;
    }

    std::shared_ptr<Engine::Core> Engine::usable() const {
        auto core = current();
        if (core->governor.state() == EngineState::Crashed) {
            throw std::logic_error("Engine is Crashed; call restart()");
        }
        return core;
    }

    std::shared_ptr<Engine::Core> Engine::coreFor(const ResultHandle handle, ResultHandle &inner) const {
        auto core = current();
        if ((handle.id >> kEpochShift) != core->epoch) {
            throw std::out_of_range("ResultHandle belongs to an earlier engine instance");
        }
        inner = ResultHandle{handle.id & kInnerMask};
        return core;
    }

    // Caller must hold mutex_.
    std::shared_ptr<Engine::Core> Engine::makeCoreLocked() {
        auto core = std::make_shared<Core>(++epoch_, stuckTasks_);
        // Attached before initialize(), so a failed start is reported too.
        core->governor.setErrorCallback(errorCallback_);
        core->governor.setPulseCallback(pulseCallback_, pulseInterval_);
        return core;
    }

    /**
     * Winds an old engine down in the background. Its callbacks are detached
     * first so a dying engine cannot report into Vortex. This runs on its own
     * thread because shutdown() can take up to a task timeout (it has to wait
     * for workers, and abandons stuck ones at their deadline), and restart()
     * must not block on an engine that may be broken. The thread owns the Core,
     * which keeps it alive until it is done.
     */
    void Engine::retire(std::shared_ptr<Core> old) {
        old->governor.setErrorCallback(nullptr);
        old->governor.setPulseCallback(nullptr, timing::kVortexPulseInterval);
        std::thread([core = std::move(old)] { core->governor.shutdown(); }).detach();
    }

    // ---- lifecycle --------------------------------------------------------

    void Engine::initialize(EngineConfig config) {
        std::shared_ptr<Core> core;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (core_) {
                throw std::logic_error("Engine::initialize(): already initialized; use restart()");
            }
            config_ = config;
            core = makeCoreLocked();
            // Published before the Governor starts so that, if initialization
            // fails, state() and lastError() still describe the failure.
            core_ = core;
        }
        core->governor.initialize(std::move(config));
    }

    void Engine::shutdown() {
        std::shared_ptr<Core> core;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            core = std::move(core_);
        }
        if (core) {
            core->governor.shutdown();
        }
    }

    void Engine::restart(std::optional<EngineConfig> config) {
        std::shared_ptr<Core> fresh;
        std::shared_ptr<Core> old;
        EngineConfig cfg;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (config) config_ = *config;
            cfg = config_;
            fresh = makeCoreLocked();
            old = std::move(core_);
            core_ = fresh;
        }
        if (old) {
            retire(std::move(old));
        }
        // May throw like initialize(); the new core then stays in Crashed.
        fresh->governor.initialize(std::move(cfg));
    }

    // ---- images -----------------------------------------------------------

    Image Engine::importImage(void *data, const int rows, const int cols, const int type, const size_t step) {
        if (data == nullptr || rows <= 0 || cols <= 0) {
            throw std::invalid_argument("Engine::importImage(): null buffer or non-positive size");
        }
        const auto core = usable();
        // The Mat is a view: it never owns or frees `data`.
        cv::Mat mat(rows, cols, type, data, step != 0 ? step : static_cast<size_t>(cv::Mat::AUTO_STEP));
        return fromMat(std::move(mat), *core->images);
    }

    PixelView Engine::pixels(const Image &image) const {
        const auto core = current();
        const cv::Mat mat = core->images->resolve(image.handle());
        // The registry slot keeps this Mat alive, so the pointer stays valid
        // after our header copy goes out of scope.
        return PixelView{mat.data, mat.rows, mat.cols, mat.type(), mat.step[0]};
    }

    // ---- AUTOMATIC mode ---------------------------------------------------

    ResultHandle Engine::dispatch(const std::vector<Image> &images, const OpId op, const ParamBag &params) {
        if (images.empty()) {
            throw std::invalid_argument("Engine::dispatch(): no images given");
        }
        const auto core = usable();
        const ResultHandle inner = dispatchOperation(core->governor, core->operations, op, images,
                                                     core->images, params);
        return encodeHandle(core->epoch, inner);
    }

    bool Engine::isReady(const ResultHandle handle) const {
        ResultHandle inner;
        const auto core = coreFor(handle, inner);
        return core->governor.isReady(inner);
    }

    ScriptResult Engine::wait(const ResultHandle handle) {
        ResultHandle inner;
        const auto core = coreFor(handle, inner);
        return core->governor.wait(inner);
    }

    void Engine::endRun() {
        current()->governor.endRun();
    }

    // ---- observation ------------------------------------------------------

    EngineState Engine::state() const { return current()->governor.state(); }
    LastError Engine::lastError() const { return current()->governor.lastError(); }
    EngineConfig Engine::config() const { return current()->governor.config(); }

    void Engine::setConfig(EngineConfig config) {
        std::shared_ptr<Core> core;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (!core_) {
                throw std::logic_error("Engine is not initialized");
            }
            config_ = config;  // so restart() keeps using the latest settings
            core = core_;
        }
        core->governor.setConfig(std::move(config));
    }

    void Engine::setErrorCallback(ErrorCallback callback) {
        std::shared_ptr<Core> core;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            errorCallback_ = callback;
            core = core_;
        }
        if (core) core->governor.setErrorCallback(std::move(callback));
    }

    void Engine::setPulseCallback(PulseCallback callback, const std::chrono::milliseconds interval) {
        std::shared_ptr<Core> core;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            pulseCallback_ = callback;
            pulseInterval_ = interval;
            core = core_;
        }
        if (core) core->governor.setPulseCallback(std::move(callback), interval);
    }

    int32_t Engine::activeThreadCount() const { return current()->governor.activeThreadCount(); }
    int32_t Engine::workerCount() const { return current()->governor.liveWorkerCount(); }
    size_t Engine::memoryLimitBytes() const { return current()->governor.memoryLimitBytes(); }
    size_t Engine::currentMemoryUsageBytes() const { return current()->governor.currentMemoryUsageBytes(); }

    std::optional<double> Engine::averageProcessingSpeedMs() const {
        return current()->governor.averageProcessingSpeedMs();
    }

} // namespace thunder