#include <atomic>
#include <cassert>
#include <chrono>
#include <cstdio>
#include <mutex>
#include <thread>

#include "thunder/governor.hpp"

// Minimal stand-in: Governor only holds a reference, never dereferences it
// in this pass, so a forward-declared incomplete type's address is enough.
namespace thunder { class ImageRegistry {}; }

using namespace thunder;
using namespace std::chrono_literals;

int main() {
    ImageRegistry reg;
    Governor gov(reg);

    std::atomic<int> pulseCount{0};
    gov.setPulseCallback([&](EngineState) { pulseCount.fetch_add(1, std::memory_order_relaxed); }, 50ms);

    std::mutex seenMtx;
    LastError seen{};
    std::atomic<bool> errorFired{false};
    gov.setErrorCallback([&](const LastError& e) {
        std::lock_guard<std::mutex> lock(seenMtx);
        seen = e;
        errorFired.store(true, std::memory_order_release);
    });

    EngineConfig cfg;
    cfg.taskTimeoutMs = 100;  // short, so the timeout path below is fast to exercise
    gov.initialize(cfg);
    assert(gov.state() == EngineState::Ready);
    printf("initialize(): OK, threadLimit-derived pool started, memoryLimit=%zu bytes\n",
           gov.memoryLimitBytes());

    // --- Happy path: a batch of trivial successful tasks --------------------
    std::vector<Governor::ImageTask> tasks;
    for (int i = 0; i < 5; ++i) {
        tasks.emplace_back([i]() -> WrapperResult {
            return WrapperResult::fromData(static_cast<double>(i * 2));
        });
    }
    auto handle = gov.submitBatch(std::move(tasks));
    auto result = gov.wait(handle);
    assert(result.succeeded.size() == 5);
    assert(result.failed.empty());
    printf("submitBatch() happy path: %zu succeeded, %zu failed\n",
           result.succeeded.size(), result.failed.size());

    // --- One task throws: must not take the rest of the batch down, and —
    //     per the refined failure-class model — an ordinary per-item
    //     failure must NOT look like an engine-health event to anything
    //     listening on the error callback. It stays silent by default. ------
    std::vector<Governor::ImageTask> mixed;
    mixed.emplace_back([]() -> WrapperResult { return WrapperResult::fromData(1.0); });
    mixed.emplace_back([]() -> WrapperResult { throw std::runtime_error("simulated bad image"); });
    mixed.emplace_back([]() -> WrapperResult { return WrapperResult::fromData(3.0); });
    auto handle2 = gov.submitBatch(std::move(mixed));
    auto result2 = gov.wait(handle2);
    printf("mixed batch: %zu succeeded, %zu failed (expect 2 / 1)\n",
           result2.succeeded.size(), result2.failed.size());
    assert(result2.succeeded.size() == 2);
    assert(result2.failed.size() == 1);
    assert(!errorFired.load(std::memory_order_acquire));  // silent — data, not an engine fault
    printf("ordinary item failure stayed silent (no error callback), as expected\n");

    // Same kind of failure, but with detailed logging on: now it should
    // surface as a D-class debug note, with no EngineState change.
    cfg.enableDetailedLogging = true;
    gov.setConfig(cfg);
    std::vector<Governor::ImageTask> mixed2;
    mixed2.emplace_back([]() -> WrapperResult { throw std::runtime_error("simulated bad image 2"); });
    auto handle2b = gov.submitBatch(std::move(mixed2));
    gov.wait(handle2b);
    assert(errorFired.load(std::memory_order_acquire));
    {
        std::lock_guard<std::mutex> lock(seenMtx);
        assert(seen.type == FailureClass::D);
    }
    printf("with detailed logging on: item failure surfaced as D-class (state=%d, unaffected)\n",
           static_cast<int>(gov.state()));
    cfg.enableDetailedLogging = false;
    gov.setConfig(cfg);

    // --- A task that exceeds task_timeout_ms: soft-hang path -----------------
    errorFired.store(false, std::memory_order_release);
    std::vector<Governor::ImageTask> slow;
    slow.emplace_back([]() -> WrapperResult {
        std::this_thread::sleep_for(500ms);  // well past the 100ms timeout above
        return WrapperResult::fromData(42.0);
    });
    auto handle3 = gov.submitBatch(std::move(slow));
    auto result3 = gov.wait(handle3);
    printf("slow task: %zu succeeded, %zu failed (expect 0 / 1)\n",
           result3.succeeded.size(), result3.failed.size());
    assert(result3.failed.size() == 1);
    assert(errorFired.load(std::memory_order_acquire));

    // Let the watchdog send a couple of Vortex heartbeats before shutdown.
    std::this_thread::sleep_for(150ms);
    const int pulses = pulseCount.load(std::memory_order_acquire);
    printf("pulseCount after ~150ms at 50ms interval: %d (expect >= 2)\n", pulses);
    assert(pulses >= 2);

    // --- Master-thread hang detection (B-class self-heal) --------------------
    errorFired.store(false, std::memory_order_release);
    gov.recordScriptHeartbeat();
    // Simulate runScript() marking a script as running, without going
    // through the (currently stubbed) full runScript() path.
    // We reach in via the public surface only: there's no setter for
    // scriptRunning_ on purpose (it's driven by runScript()), so this test
    // just confirms runScript()'s own transitions instead.
    auto rh = gov.runScript(gov.loadPlugin("/fake/plugin.lua"));
    (void)rh;
    printf("runScript() stub round-trip: state=%d (expect Ready=%d)\n",
           static_cast<int>(gov.state()), static_cast<int>(EngineState::Ready));
    assert(gov.state() == EngineState::Ready);

    gov.shutdown();
    printf("shutdown(): OK\n");
    printf("\nALL SMOKE CHECKS PASSED\n");
    return 0;
}
