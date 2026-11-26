#include "thunder/op_types.hpp"

#include "generated/core_generated.hpp"  // needs real OpenCV — see op_types.hpp's file header
#include "generated/imgproc_generated.hpp"
#include "thunder/op_registry_core.hpp"
#include <opencv2/imgproc.hpp>
#include <cmath>
#include <limits>

namespace thunder {

// A validator for kernel sizes and other dimensions that require odd integer values.
static bool validateIsInt(const ParamValue& val) {
    if (!std::holds_alternative<double>(val)) return false;
    const double n = std::get<double>(val);
    if (std::isnan(n) || std::isinf(n)) return false;
    return n >= std::numeric_limits<int>::min() && n <= std::numeric_limits<int>::max();
}

static bool validateOddInteger(const ParamValue& val) {
    if (!std::holds_alternative<double>(val)) return false;
    const double n = std::get<double>(val);
    double intPart;
    if (std::modf(n, &intPart) != 0.0) return false;
    return (static_cast<int>(intPart) % 2) != 0;
}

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
        "CONVERT_SCALE_ABS",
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

    registry.registerOp(OperationDescriptor{
        OpId::GaussianBlur,
        "GAUSSIAN_BLUR",
        {
            FieldSchema{"ksizeX", ParamType::Number, ParamValue{3.0}, 1.0, std::nullopt, validateOddInteger},
            FieldSchema{"ksizeY", ParamType::Number, ParamValue{3.0}, 1.0, std::nullopt, validateOddInteger},
            FieldSchema{"sigmaX", ParamType::Number, ParamValue{0.0}, std::nullopt, std::nullopt, nullptr},
            FieldSchema{"sigmaY", ParamType::Number, ParamValue{0.0}, std::nullopt, std::nullopt, nullptr},
            FieldSchema{"borderType", ParamType::Number, ParamValue{static_cast<double>(cv::BORDER_DEFAULT)}, 0.0, 16.0, validateIsInt},
        },
        [](const std::vector<Image>& images, ImageRegistry& reg, const ResolvedParams& p) -> WrapperResult {
            cv::Size ksize(static_cast<int>(p.getNumber("ksizeX")), static_cast<int>(p.getNumber("ksizeY")));
            return generated::op_GAUSSIAN_BLUR(images, reg, ksize, p.getNumber("sigmaX"), p.getNumber("sigmaY"), static_cast<int>(p.getNumber("borderType")));
        },
    });

    registry.registerOp(OperationDescriptor{
        OpId::CvtColor,
        "CVT_COLOR",
        {
            FieldSchema{"code", ParamType::Number, ParamValue{static_cast<double>(cv::COLOR_BGR2GRAY)}, 0.0, 350.0, validateIsInt},
            FieldSchema{"dstCn", ParamType::Number, ParamValue{0.0}, 0.0, std::nullopt, nullptr},
        },
        [](const std::vector<Image>& images, ImageRegistry& reg, const ResolvedParams& p) -> WrapperResult {
            return generated::op_CVT_COLOR(images, reg, static_cast<int>(p.getNumber("code")), static_cast<int>(p.getNumber("dstCn")));
        },
    });

    registry.registerOp(OperationDescriptor{
        OpId::Resize,
        "RESIZE",
        {
            FieldSchema{"dsizeX", ParamType::Number, ParamValue{0.0}, 0.0, std::nullopt, nullptr},
            FieldSchema{"dsizeY", ParamType::Number, ParamValue{0.0}, 0.0, std::nullopt, nullptr},
            FieldSchema{"fx", ParamType::Number, ParamValue{0.0}, 0.0, std::nullopt, nullptr},
            FieldSchema{"fy", ParamType::Number, ParamValue{0.0}, 0.0, std::nullopt, nullptr},
            FieldSchema{"interpolation", ParamType::Number, ParamValue{static_cast<double>(cv::INTER_LINEAR)}, 0.0, 8.0, validateIsInt},
        },
        [](const std::vector<Image>& images, ImageRegistry& reg, const ResolvedParams& p) -> WrapperResult {
            cv::Size dsize(static_cast<int>(p.getNumber("dsizeX")), static_cast<int>(p.getNumber("dsizeY")));
            double fx = p.getNumber("fx");
            double fy = p.getNumber("fy");
            if (dsize.width <= 0 || dsize.height <= 0 && (fx <= 0.0 || fy <= 0.0)) {
                throw std::invalid_argument("RESIZE requires either positive dsize or both fx and fy > 0");
            }
            return generated::op_RESIZE(images, reg, dsize, fx, fy, static_cast<int>(p.getNumber("interpolation")));
        },
    });

    registry.registerOp(OperationDescriptor{
        OpId::Threshold,
        "THRESHOLD",
        {
            FieldSchema{"thresh", ParamType::Number, ParamValue{0.0}, std::nullopt, std::nullopt, nullptr},
            FieldSchema{"maxval", ParamType::Number, ParamValue{0.0}, std::nullopt, std::nullopt, nullptr},
            FieldSchema{"type", ParamType::Number, ParamValue{static_cast<double>(cv::THRESH_BINARY)}, 0.0, 16.0, validateIsInt},
        },
        [](const std::vector<Image>& images, ImageRegistry& reg, const ResolvedParams& p) -> WrapperResult {
            return generated::op_THRESHOLD(images, reg, p.getNumber("thresh"), p.getNumber("maxval"), static_cast<int>(p.getNumber("type")));
        },
    });

    registry.registerOp(OperationDescriptor{
        OpId::Flip,
        "FLIP",
        {
            FieldSchema{"flipCode", ParamType::Number, ParamValue{1.0}, std::nullopt, std::nullopt, validateIsInt},
        },
        [](const std::vector<Image>& images, ImageRegistry& reg, const ResolvedParams& p) -> WrapperResult {
            return generated::op_FLIP(images, reg, static_cast<int>(p.getNumber("flipCode")));
        },
    });

    return registry;
}

}  // namespace thunder
