#pragma once
// Engine-internal: the state of one running engine. Private to the library (it
// pulls in OpenCV through image_impl.hpp); the public face is thunder/engine.hpp.

#include <atomic>
#include <cstdint>
#include <memory>
#include <utility>

#include "image_impl.hpp"
#include "thunder/engine.hpp"
#include "thunder/op_registry_core.hpp"

namespace thunder {

    /**
     * Everything that makes up one running engine. It is created fresh by
     * initialize() and restart() and dropped by shutdown(), so a restart
     * shares no state with the engine it replaces.
     *
     * Members are destroyed in reverse order: the Governor (its threads) goes
     * first, then the operation table, and the registry last. The registry is a
     * shared_ptr because every dispatched task keeps its own reference (see
     * dispatchOperation); an abandoned task can therefore outlive this whole
     * struct and still finish safely.
     */
    struct Engine::Core {
        std::shared_ptr<ImageRegistry> images;
        OperationRegistry operations;
        Governor governor;
        uint64_t epoch;

        Core(const uint64_t epochNumber, std::shared_ptr<std::atomic<int32_t> > stuckTasks)
            : images(std::make_shared<ImageRegistry>()),
              operations(buildCoreOperationRegistry()),
              governor(*images, std::move(stuckTasks)),
              epoch(epochNumber) {
        }
    };

} // namespace thunder