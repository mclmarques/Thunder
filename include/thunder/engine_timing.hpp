#pragma once

#include <chrono>

namespace thunder::timing {

    // =========================================================================
    // Every engine timing that is a policy decision lives here, so changing a
    // delay means editing exactly one line. Nothing else in the engine may
    // hard-code a duration for these purposes.
    //
    // The values are deliberately generous: the engine runs on CPU (minimum
    // target: Ryzen 5 2600), image operations are slow, and nothing in the
    // application needs real-time liveness updates. Long delays avoid false
    // positives and cut wake-up overhead. The front end (Vortex/Horizon) must
    // expect these delays.
    // =========================================================================

    /**
     * Upper bound on how long the watchdog thread sleeps between housekeeping
     * passes (the master-thread heartbeat check). The watchdog wakes earlier
     * only if Vortex asked for a shorter pulse interval, or the engine shuts
     * down, so this value never delays shutdown.
     */
    inline constexpr std::chrono::milliseconds kWatchdogTick{5000};

    /**
     * Default interval of the heartbeat the engine sends to Vortex (see
     * Governor::setPulseCallback). Vortex may choose another interval.
     */
    inline constexpr std::chrono::milliseconds kVortexPulseInterval{5000};

    /**
     * How long a running script's master thread may go without a heartbeat
     * before the watchdog raises MasterPulseMissed (B-class). A heartbeat is
     * recorded on every engine call the master thread makes, and at least
     * every kWaitHeartbeatSlice while it is blocked in Governor::wait().
     * Detection can lag by up to one kWatchdogTick on top of this.
     */
    inline constexpr std::chrono::milliseconds kMasterPulseDeadline{60000};

    /**
     * While blocked in Governor::wait(), the master thread wakes at least this
     * often to record a heartbeat. This is what keeps a long, legitimate
     * batch from being mistaken for a hung script.
     */
    inline constexpr std::chrono::milliseconds kWaitHeartbeatSlice{5000};

    // Consistency rules: a legitimate blocked master must get several chances
    // to pulse before the deadline, and detection latency must stay bounded.
    static_assert(kWaitHeartbeatSlice * 2 <= kMasterPulseDeadline,
                  "the master thread must be able to pulse at least twice per deadline");
    static_assert(kWatchdogTick * 2 <= kMasterPulseDeadline,
                  "the watchdog must check at least twice per deadline");

} // namespace thunder::timing
