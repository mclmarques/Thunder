#pragma once

#include <optional>
#include <string>
#include <variant>
#include <vector>

#include "thunder/image.hpp"

namespace thunder {
    using DataValue = std::variant<
        std::monostate,
        bool,
        double,
        std::string,
        std::vector<double>
    >;

    struct NamedData {
        std::string name;
        DataValue value;
    };

    class WrapperResult {
    public:
        WrapperResult() = default;  // void op, no output params

        static WrapperResult fromImage(Image image) {
            WrapperResult r;
            // FIX: Removed std::move since Image is trivially copyable
            r.image_ = image;
            return r;
        }

        static WrapperResult fromData(DataValue data) {
            WrapperResult r;
            r.data_ = std::move(data);
            return r;
        }

        static WrapperResult fromOutputs(std::vector<NamedData> outputs,
                                          std::optional<Image> image = std::nullopt) {
            WrapperResult r;
            r.outputs_ = std::move(outputs);
            // FIX: Removed std::move since std::optional<Image> is trivially copyable
            r.image_ = image;
            return r;
        }

        [[nodiscard]] bool hasImage() const noexcept { return image_.has_value(); }
        [[nodiscard]] bool hasData() const noexcept { return data_.has_value(); }
        [[nodiscard]] bool hasOutputs() const noexcept { return !outputs_.empty(); }

        [[nodiscard]] const Image& image() const { return *image_; }
        [[nodiscard]] const DataValue& data() const { return *data_; }
        [[nodiscard]] const std::vector<NamedData>& outputs() const { return outputs_; }

    private:
        // FIX: Explicitly default-initializing to suppress the Clang-Tidy warning
        std::optional<Image> image_ = std::nullopt;
        std::optional<DataValue> data_ = std::nullopt;
        std::vector<NamedData> outputs_ = {};
    };

}  // namespace thunder