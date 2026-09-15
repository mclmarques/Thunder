#include <atomic>
#include <algorithm>
#include <cassert>
#include <cstdio>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <vector>

#include "thunder/governor.hpp"

namespace thunder { class ImageRegistry {}; }

using namespace thunder;
using namespace std::chrono_literals;

int main() {
    setvbuf(stdout, nullptr, _IONBF, 0);
    ImageRegistry reg;
    Governor gov(reg);
    EngineConfig cfg;
    cfg.threadPoolSize = 6;  // force multi-threaded division regardless of the host's real core count
    gov.initialize(cfg);

    const int32_t threads = gov.activeThreadCount();  // 0 right now — no tasks running yet
    (void)threads;

    // --- Equitable division: N images should split into chunks that are
    //     equal, or differ by at most 1 (never one thread doing much more
    //     than another). We can't read pool size directly from the public
    //     API, so we infer chunk boundaries indirectly: give every task a
    //     small sleep and record which OS thread ran it, then check the
    //     per-thread item counts differ by at most 1. -----------------------
    {
        std::mutex mtx;
        std::vector<std::thread::id> ranOn;

        std::vector<Governor::ImageTask> tasks;
        for (int i = 0; i < 12; ++i) {
            tasks.emplace_back([&mtx, &ranOn]() -> WrapperResult {
                std::this_thread::sleep_for(5ms);  // long enough that pool threads don't finish before others start
                std::lock_guard<std::mutex> lock(mtx);
                ranOn.push_back(std::this_thread::get_id());
                return WrapperResult::fromData(1.0);
            });
        }
        auto handle = gov.submitBatch(std::move(tasks));
        auto result = gov.wait(handle);
        assert(result.succeeded.size() == 12);

        std::unordered_map<std::thread::id, int> counts;
        for (auto& id : ranOn) counts[id]++;
        int minCount = 999, maxCount = 0;
        for (auto& [id, c] : counts) {
            minCount = std::min(minCount, c);
            maxCount = std::max(maxCount, c);
        }
        printf("12 images across %zu distinct threads: min=%d max=%d (expect max-min <= 1)\n",
               counts.size(), minCount, maxCount);
        assert(maxCount - minCount <= 1);
    }

    // --- Strict sequencing: submit two jobs back to back. While the first
    //     is still running, no task from the second job should start. -----
    {
        std::atomic<int> jobAInFlight{0};
        std::atomic<bool> jobBStartedEarly{false};

        std::vector<Governor::ImageTask> jobA;
        for (int i = 0; i < 4; ++i) {
            jobA.emplace_back([&]() -> WrapperResult {
                jobAInFlight.fetch_add(1);
                std::this_thread::sleep_for(20ms);
                jobAInFlight.fetch_sub(1);
                return WrapperResult::fromData(1.0);
            });
        }
        std::vector<Governor::ImageTask> jobB;
        for (int i = 0; i < 4; ++i) {
            // The only thing that can prove overlap is another jobA task
            // still being *inside* its closure concurrently — this is the
            // one check with a genuine happens-before guarantee: the last
            // jobA task's decrement happens-before recordOutcome() (same
            // thread, program order), which happens-before
            // advanceToNextJob() dispatches jobB (same thread), which
            // happens-before any worker picks up a jobB chunk (via the
            // queueMutex_ acquire/release). A separate "did the main thread
            // finish noticing A completed" flag has no such guarantee and
            // would just be testing the test's own bookkeeping, not the
            // engine.
            jobB.emplace_back([&]() -> WrapperResult {
                if (jobAInFlight.load() > 0) {
                    jobBStartedEarly.store(true);
                }
                return WrapperResult::fromData(2.0);
            });
        }

        auto handleA = gov.submitBatch(std::move(jobA));
        auto handleB = gov.submitBatch(std::move(jobB));  // submitted immediately after, while A is still running

        auto resultA = gov.wait(handleA);
        auto resultB = gov.wait(handleB);

        assert(resultA.succeeded.size() == 4);
        assert(resultB.succeeded.size() == 4);
        assert(!jobBStartedEarly.load());
        printf("job B did not start until job A fully completed, as expected\n");
    }

    gov.shutdown();
    printf("\nALL SCHEDULING CHECKS PASSED\n");
    return 0;
}
