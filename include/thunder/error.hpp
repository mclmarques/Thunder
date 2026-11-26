#pragma once

#include "thunder/export.hpp"

#include <chrono>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <string_view>

namespace thunder {

    /**
     * Severity class of an engine failure. The class decides who is
     * responsible for recovering and which EngineState the Governor moves to.
     */
    enum class FailureClass {
        /** Fatal. The engine cannot continue and Vortex must discard and restart it. */
        A,
        /** Critical but recoverable. The engine heals itself and returns to Ready. */
        B,
        /** Warning. A resource limit was hit; the engine keeps running in a degraded state. */
        C,
        /** Debug information only. Never changes engine state. */
        D
    };

    /**
     * Every engine-level failure the Thunder engine can report.
     *
     * Numeric values are part of the Vortex-facing contract: they are stable,
     * unique across all classes, and grouped by failure class (1xxx = A,
     * 2xxx = B, 3xxx = C, 4xxx = D). Never renumber or reuse a value; only
     * append new ones. Each code is described in errorInfo().
     *
     * Per-item failures (a corrupt image, parameters rejected by OpenCV) are
     * data and are reported through ScriptResult::failed; ItemFailed exists
     * only as an opt-in debug note about them.
     */
    enum class ErrorCode : int32_t {
        /** The number of hardware threads could not be determined. */
        HardwareThreadCountUnavailable = 1001,
        /** The amount of available system memory could not be determined. */
        AvailableMemoryUnavailable = 1002,
        /** EngineConfig::threadPoolSize was set to a non-positive value. */
        InvalidThreadPoolSize = 1003,

        /** The script's master thread stopped sending heartbeats and was presumed hung. */
        MasterPulseMissed = 2001,

        /** A stuck worker could not be replaced because the thread limit was reached; the pool shrank. */
        ThreadLimitReached = 3001,
        /** A task exceeded the resolved task timeout and was abandoned. */
        TaskTimeout = 3002,

        /** A single work item failed; reported only when detailed logging is enabled. */
        ItemFailed = 4001
    };

    /**
     * Static description of an ErrorCode, as stored in the error catalog.
     */
    struct ErrorInfo {
        /** The code this entry describes. */
        ErrorCode code;
        /** Severity class of the code. */
        FailureClass failureClass;
        /** Identifier of the enumerator, e.g. "TaskTimeout". */
        std::string_view name;
        /** Generic human-readable description, independent of any occurrence. */
        std::string_view message;
    };

    /**
     * Looks up the catalog entry for a code. This is the single place that
     * defines the failure class and default message of every ErrorCode.
     * A value outside the enum (e.g. from a bad cast) yields an "Unknown"
     * entry classified as A.
     */
    [[nodiscard]] ErrorInfo errorInfo(ErrorCode code) noexcept;

    /** Returns "A", "B", "C" or "D". */
    [[nodiscard]] std::string_view toString(FailureClass failureClass) noexcept;

    /**
     * Exception carrying one occurrence of an engine failure: the code, its
     * class (derived from the catalog, never supplied by the caller), an
     * optional occurrence-specific detail string, and the creation time.
     *
     * what() returns "<Name>: <catalog message>" with ": <detail>" appended
     * when a detail was given.
     */
    class THUNDER_API EngineError : public std::runtime_error {
    public:
        /**
         * @param code    Catalog code for this failure.
         * @param detail  Optional context for this occurrence (a path, a value, ...).
         */
        explicit EngineError(ErrorCode code, std::string detail = {});

        /** The catalog code of this failure. */
        [[nodiscard]] ErrorCode code() const noexcept { return code_; }

        /** The failure class, taken from the catalog entry of code(). */
        [[nodiscard]] FailureClass failureClass() const noexcept { return failureClass_; }

        /** Occurrence-specific context; empty when none was given. */
        [[nodiscard]] const std::string &detail() const noexcept { return detail_; }

        /** The moment this error was created. */
        [[nodiscard]] std::chrono::system_clock::time_point timestamp() const noexcept { return timestamp_; }

    private:
        ErrorCode code_;
        FailureClass failureClass_;
        std::string detail_;
        std::chrono::system_clock::time_point timestamp_;
    };

    /**
     * Throws an EngineError. This is the one entry point engine code uses to
     * signal a failure by exception, so every thrown error is built from the
     * catalog.
     *
     * @param code    Catalog code for this failure.
     * @param detail  Optional context for this occurrence.
     */
    [[noreturn]] void throwError(ErrorCode code, std::string detail = {});

} // namespace thunder