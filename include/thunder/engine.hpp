#pragma once

#include "thunder/export.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <vector>

#include "thunder/governor.hpp"
#include "thunder/image.hpp"
#include "thunder/op_types.hpp"
#include "thunder/script_result.hpp"

namespace thunder {

    /**
     * Read-only description of an image's pixels, for handing results back to
     * Vortex (which wraps `data` in a DirectByteBuffer). Covers the whole
     * backing image; an ROI set on the Image is not applied.
     *
     * Valid only until the image is modified, endRun() is called, or the
     * engine is shut down or restarted. Copy or consume the pixels before then.
     */
    struct THUNDER_API PixelView {
        const uint8_t *data = nullptr;
        int rows = 0;
        int cols = 0;
        int type = 0;   // OpenCV Mat type, e.g. CV_8UC3
        size_t step = 0;  // bytes per row
    };

    /**
     * The one object Vortex (and later the Lua bindings) talks to. It owns the
     * image registry, the operation table and the Governor, and exposes the
     * AUTOMATIC-mode workflow:
     *
     *   initialize()  ->  importImage() ...  ->  dispatch()  ->  wait()
     *                 ->  pixels() to read results  ->  endRun()   (repeat)
     *   shutdown() / restart()
     *
     * Everything is thread-safe. A call that is already running when
     * shutdown() or restart() happens finishes against the instance it started
     * on, so it can neither crash nor see a half-built engine.
     *
     * ---- Lifetime rules (read these) -------------------------------------
     *
     *  - Images are handles into the engine. importImage() wraps Vortex's
     *    pixel buffer WITHOUT copying; Vortex keeps owning that memory and
     *    must keep it alive until endRun(), shutdown() or restart() AND until
     *    stuckTaskCount() is zero. Operations may modify those pixels in place where it is safe to do so.
     *
     *  - A task that exceeds its timeout is abandoned, not killed: C++ cannot
     *    stop a thread that is inside an OpenCV call. Such a task may keep
     *    reading and writing its pixel buffer until it returns, which is what
     *    stuckTaskCount() reports. Everything the task itself touches inside
     *    the engine (the image registry) is kept alive by the task, so it can
     *    finish safely even after the engine was destroyed. Only Vortex's own
     *    buffers are outside that guarantee, hence the rule above.
     *
     *  - restart() replaces the whole engine with a fresh one. Every Image and
     *    ResultHandle from before it is invalid and must be dropped. (A
     *    ResultHandle is detected and rejected; an Image is not, so do not
     *    reuse one.)
     */
    class THUNDER_API Engine {
    public:
        using ErrorCallback = Governor::ErrorCallback;
        using PulseCallback = Governor::PulseCallback;

        Engine();

        /** Shuts the engine down (see shutdown()). */
        ~Engine();

        Engine(const Engine &) = delete;
        Engine &operator=(const Engine &) = delete;

        // ---- lifecycle ----------------------------------------------------

        /**
         * Boots the engine. If this throws EngineError (an A-class failure such
         * as an invalid thread pool size), the engine stays in the Crashed
         * state so state() and lastError() can be read; call restart() with a
         * corrected config to recover.
         *
         * @throws std::logic_error if already initialized (use restart()).
         */
        void initialize(EngineConfig config = {});

        /**
         * Stops the engine: the running job finishes, jobs that have not started
         * fail, workers are joined. Afterwards initialize() may be called
         * again. A task already abandoned is not waited for.
         */
        void shutdown();

        /**
         * Replaces the engine with a fresh one, using `config` or, if none is
         * given, the last config. Works from any state, including Crashed and
         * the "every worker is stuck" state: the new engine shares nothing
         * with the old one, so stuck threads cannot affect it. The old engine
         * winds down in the background and restart() never waits for it.
         * Invalidates all previous Images and ResultHandles (see above).
         */
        void restart(std::optional<EngineConfig> config = std::nullopt);

        // ---- images -------------------------------------------------------

        /**
         * Registers a Vortex pixel buffer as an image, zero-copy.
         * `step` is the bytes per row, 0 for tightly packed rows.
         *
         * @throws std::invalid_argument for a null buffer or non-positive size.
         * @throws std::logic_error if the engine is not initialized or Crashed.
         */
        Image importImage(void *data, int rows, int cols, int type, size_t step = 0);

        /** Reads an image's pixels back (see PixelView for validity). */
        [[nodiscard]] PixelView pixels(const Image &image) const;

        // ---- AUTOMATIC mode -----------------------------------------------

        /**
         * Runs `op` on every image as one job and returns immediately. The
         * parameter bag is validated before anything is scheduled.
         *
         * @throws std::invalid_argument for an empty image list or a bad
         *         parameter (unknown key, wrong type, out of range).
         * @throws std::out_of_range if `op` is not registered.
         * @throws std::logic_error if the engine is not initialized or Crashed.
         */
        ResultHandle dispatch(const std::vector<Image> &images, OpId op, const ParamBag &params = {});

        [[nodiscard]] bool isReady(ResultHandle handle) const;

        /**
         * Blocks until the job is done and returns its result. May be called any
         * number of times until endRun().
         *
         * @throws std::out_of_range if the handle is unknown, already dropped by
         *         endRun(), or from before a restart().
         */
        ScriptResult wait(ResultHandle handle);

        /**
         * Vortex is done with the results: drops every image and stored result
         * and returns the engine to Ready. Throws std::logic_error while work
         * is still in flight.
         */
        void endRun();

        // ---- observation --------------------------------------------------
        // These throw std::logic_error if the engine was never initialized.

        [[nodiscard]] EngineState state() const;
        [[nodiscard]] LastError lastError() const;
        [[nodiscard]] EngineConfig config() const;
        void setConfig(EngineConfig config);

        /** Callbacks survive restart(); they are re-attached to the new engine. */
        void setErrorCallback(ErrorCallback callback);
        void setPulseCallback(PulseCallback callback, std::chrono::milliseconds interval);

        /** Workers inside a task right now. */
        [[nodiscard]] int32_t activeThreadCount() const;
        /** Workers that still pull work. 0 means no job can run: call restart(). */
        [[nodiscard]] int32_t workerCount() const;
        [[nodiscard]] size_t memoryLimitBytes() const;
        [[nodiscard]] size_t currentMemoryUsageBytes() const;
        [[nodiscard]] std::optional<double> averageProcessingSpeedMs() const;

        /**
         * Abandoned tasks that have not returned yet, across restarts and
         * shutdowns. While it is above zero, Vortex must not free pixel buffers
         * it imported (see the lifetime rules).
         */
        [[nodiscard]] int32_t stuckTaskCount() const noexcept {
            return stuckTasks_->load(std::memory_order_acquire);
        }

    private:
        struct Core;

        std::shared_ptr<Core> current() const;
        std::shared_ptr<Core> usable() const;
        std::shared_ptr<Core> coreFor(ResultHandle handle, ResultHandle &inner) const;
        std::shared_ptr<Core> makeCoreLocked();
        static void retire(std::shared_ptr<Core> old);

        mutable std::mutex mutex_;  // guards everything below except stuckTasks_
        std::shared_ptr<Core> core_;
        EngineConfig config_;
        uint64_t epoch_ = 0;
        ErrorCallback errorCallback_;
        PulseCallback pulseCallback_;
        std::chrono::milliseconds pulseInterval_{timing::kVortexPulseInterval};

        // Shared with every Core and every worker, so the count survives them.
        std::shared_ptr<std::atomic<int32_t>> stuckTasks_ = std::make_shared<std::atomic<int32_t>>(0);
    };

} // namespace thunder