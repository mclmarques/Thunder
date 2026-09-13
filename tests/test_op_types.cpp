#include <cassert>
#include <cstdio>

#include "thunder/op_types.hpp"

namespace thunder { class ImageRegistry {}; }

using namespace thunder;

int main() {
    ImageRegistry imgReg;
    Governor gov(imgReg);
    gov.initialize(EngineConfig{});

    // A fake OP_ID with a two-field schema mirroring engine_operations.md's
    // own BLUR example: independent per-field defaults, partial overrides
    // resolve field-by-field rather than falling back to one all-or-nothing
    // default. The handler itself doesn't touch OpenCV at all — it just
    // proves resolveParams() produced what the caller asked for.
    OperationRegistry registry;
    registry.registerOp(OperationDescriptor{
        OpId::ConvertScaleAbs,
        {
            FieldSchema{"alpha", ParamType::Number, ParamValue{1.0}, 0.0, std::nullopt, nullptr},
            FieldSchema{"beta", ParamType::Number, ParamValue{0.0}, std::nullopt, std::nullopt, nullptr},
        },
        [](const std::vector<Image>&, ImageRegistry&, const ResolvedParams& p) -> WrapperResult {
            // Encodes (alpha, beta) into the result so the test can check
            // exactly what resolution produced, without needing a real Mat.
            return WrapperResult::fromData(p.getNumber("alpha") * 1000.0 + p.getNumber("beta"));
        },
    });

    // --- No overrides: every field falls back to its schema default -------
    {
        std::vector<Image> images(3);  // default-constructed Image is fine — the fake handler never dereferences it
        auto handle = dispatchOperation(gov, registry, OpId::ConvertScaleAbs, images, imgReg);
        auto result = gov.wait(handle);
        assert(result.succeeded.size() == 3);
        for (auto& d : result.data) {
            assert(std::get<double>(d.value) == 1000.0);  // alpha=1.0, beta=0.0
        }
        printf("no-override dispatch: all 3 images got default (alpha=1.0, beta=0.0)\n");
    }

    // --- Partial override: only beta changed, alpha still defaults --------
    {
        std::vector<Image> images(2);
        ParamBag bag;
        bag["beta"] = ParamValue{5.0};
        auto handle = dispatchOperation(gov, registry, OpId::ConvertScaleAbs, images, imgReg, bag);
        auto result = gov.wait(handle);
        assert(result.succeeded.size() == 2);
        for (auto& d : result.data) {
            assert(std::get<double>(d.value) == 1005.0);  // alpha=1.0 (default), beta=5.0 (override)
        }
        printf("partial-override dispatch: alpha stayed default, beta took the override\n");
    }

    // --- Unknown key: rejected before scheduling, not after ----------------
    {
        std::vector<Image> images(1);
        ParamBag bag;
        bag["gamma"] = ParamValue{1.0};  // not in this op's schema
        bool threw = false;
        try {
            dispatchOperation(gov, registry, OpId::ConvertScaleAbs, images, imgReg, bag);
        } catch (const std::invalid_argument&) {
            threw = true;
        }
        assert(threw);
        printf("unknown parameter rejected at dispatch time, as expected\n");
    }

    // --- Range violation: alpha has min=0.0 -------------------------------
    {
        std::vector<Image> images(1);
        ParamBag bag;
        bag["alpha"] = ParamValue{-1.0};
        bool threw = false;
        try {
            dispatchOperation(gov, registry, OpId::ConvertScaleAbs, images, imgReg, bag);
        } catch (const std::invalid_argument&) {
            threw = true;
        }
        assert(threw);
        printf("out-of-range parameter rejected at dispatch time, as expected\n");
    }

    // --- Unregistered OP_ID -------------------------------------------------
    {
        bool threw = false;
        try {
            [[maybe_unused]] const auto& d = registry.at(OpId::Invalid);
        } catch (const std::out_of_range&) {
            threw = true;
        }
        assert(threw);
        printf("unregistered OP_ID correctly reported as not found\n");
    }

    gov.shutdown();
    printf("\nALL OP_TYPES CHECKS PASSED\n");
    return 0;
}
