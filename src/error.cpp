#include "thunder/error.hpp"

#include <utility>

namespace thunder {

    ErrorInfo errorInfo(const ErrorCode code) noexcept {
        // No default label: with -Wswitch, adding an ErrorCode without a
        // catalog entry here is a compiler warning.
        switch (code) {
            case ErrorCode::HardwareThreadCountUnavailable:
                return {code, FailureClass::A, "HardwareThreadCountUnavailable",
                        "could not determine the number of hardware threads"};
            case ErrorCode::AvailableMemoryUnavailable:
                return {code, FailureClass::A, "AvailableMemoryUnavailable",
                        "could not determine the available system memory"};
            case ErrorCode::InvalidThreadPoolSize:
                return {code, FailureClass::A, "InvalidThreadPoolSize",
                        "thread pool size override must be positive"};
            case ErrorCode::MasterPulseMissed:
                return {code, FailureClass::B, "MasterPulseMissed",
                        "master thread missed its pulse deadline; presumed hung, killed and reset to Ready"};
            case ErrorCode::ThreadLimitReached:
                return {code, FailureClass::C, "ThreadLimitReached",
                        "thread limit reached; a stuck worker could not be replaced and the worker pool shrank"};
            case ErrorCode::TaskTimeout:
                return {code, FailureClass::C, "TaskTimeout",
                        "task exceeded the task timeout and was abandoned (soft-hang caveat)"};
            case ErrorCode::ItemFailed:
                return {code, FailureClass::D, "ItemFailed",
                        "work item failed (data, not an engine fault)"};
        }
        return {code, FailureClass::A, "Unknown", "unknown error code"};
    }

    std::string_view toString(const FailureClass failureClass) noexcept {
        switch (failureClass) {
            case FailureClass::A: return "A";
            case FailureClass::B: return "B";
            case FailureClass::C: return "C";
            case FailureClass::D: return "D";
        }
        return "?";
    }

    namespace {
        /** Builds the what() text for an error: "<Name>: <message>[: <detail>]". */
        std::string formatMessage(const ErrorInfo &info, const std::string &detail) {
            std::string text;
            text.reserve(info.name.size() + info.message.size() + detail.size() + 4);
            text.append(info.name).append(": ").append(info.message);
            if (!detail.empty()) {
                text.append(": ").append(detail);
            }
            return text;
        }
    } // namespace

    EngineError::EngineError(const ErrorCode code, std::string detail)
        : std::runtime_error(formatMessage(errorInfo(code), detail)),
          code_(code),
          failureClass_(errorInfo(code).failureClass),
          detail_(std::move(detail)),
          timestamp_(std::chrono::system_clock::now()) {
    }

    void throwError(const ErrorCode code, std::string detail) {
        throw EngineError(code, std::move(detail));
    }

} // namespace thunder