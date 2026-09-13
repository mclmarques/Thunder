#include "thunder/op_types.hpp"

#include "generated/core_generated.hpp"  // needs real OpenCV — see op_types.hpp's file header
#include "thunder/op_registry_core.hpp"

namespace thunder {

// First real, hand-curated manifest entry (engine_operations.md 3.2 —
// "manifest.json ... does not exist yet"). This is what an eventual
// generated-from-manifest adapter layer would produce for this one op;
// until that tooling exists, entries are added here by hand as they're
// curated. ADD/ABSDIFF/etc. — anything needing two distinct image operands
// — deliberately does NOT get an entry: those stay Tier-1-only, called
// directly inside launch{} (see op_types.hpp's OperationHandler comment).
OperationRegistry buildCoreOperationRegistry() {
    OperationRegistry registry;

    registry.registerOp(OperationDescriptor{
        OpId::ConvertScaleAbs,
        {
            // OpenCV's own convertScaleAbs defaults to alpha=1, beta=0
            // (an identity transform) when called without them — mirrored
            // here so `engine.dispatch(images, CONVERT_SCALE_ABS)` with no
            // overrides is a harmless no-op rather than a surprise.
            FieldSchema{"alpha", ParamType::Number, ParamValue{1.0}, 0.0, std::nullopt, nullptr},
            FieldSchema{"beta", ParamType::Number, ParamValue{0.0}, std::nullopt, std::nullopt, nullptr},
        },
        [](const std::vector<Image>& images, ImageRegistry& reg, const ResolvedParams& p) -> WrapperResult {
            return generated::op_CONVERT_SCALE_ABS(images, reg, p.getNumber("alpha"), p.getNumber("beta"));
        },
    });

    return registry;
}

}  // namespace thunder
