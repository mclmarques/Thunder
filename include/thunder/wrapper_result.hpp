#pragma once
// PUBLIC header — no OpenCV includes. This is what every generated Tier 0
// wrapper returns: either the Image it produced, a scalar/structured data
// value (cv::fastAtan2, HASHCOMPUTE, histogram stats, ...), or neither
// (void ops like cv::setUseIPP). The engine's dispatch/batch machinery is
// what folds many single-call WrapperResults into a ScriptResult
// (images/data/succeeded/failed) — this type only needs to represent one
// call's outcome.

#include <optional>
#include <string>
#include <variant>
#include <vector>

#include "thunder/image.hpp"

namespace thunder {

// Deliberately narrow — extend as generated ops need more shapes (e.g. a
// cv::Size or cv::Scalar-shaped return will need its own alternative once
// something in core/imgproc actually returns one). std::monostate covers
// void ops.
using DataValue = std::variant<
    std::monostate,
    bool,
    double,
    std::string,
    std::vector<double>
>;

class WrapperResult {
public:
    WrapperResult() = default;  // void op

    static WrapperResult fromImage(Image image) {
        WrapperResult r;
        r.image_ = std::move(image);
        return r;
    }

    static WrapperResult fromData(DataValue data) {
        WrapperResult r;
        r.data_ = std::move(data);
        return r;
    }

    [[nodiscard]] bool hasImage() const noexcept { return image_.has_value(); }
    [[nodiscard]] bool hasData() const noexcept { return data_.has_value(); }

    // Caller checks hasImage()/hasData() first — these don't throw on their
    // own, they're just std::optional's usual precondition.
    [[nodiscard]] const Image& image() const { return *image_; }
    [[nodiscard]] const DataValue& data() const { return *data_; }

private:
    std::optional<Image> image_;
    std::optional<DataValue> data_;
};

}  // namespace thunder
