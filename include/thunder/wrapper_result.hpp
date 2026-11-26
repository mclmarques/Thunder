#pragma once

#include "thunder/export.hpp"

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

    struct THUNDER_API NamedData {
        std::string name;
        DataValue value;
    };

    /**
     * Class that standardizes the returns types for Vortex
     */
    class THUNDER_API WrapperResult {
    public:
        WrapperResult() = default;  // void op, no output params

        static WrapperResult fromImage(Image image) {
            WrapperResult r;
            r.image_ = image;
            return r;
        }

        // NEW — for ops whose output arity is variable (split, etc.)
        static WrapperResult fromImages(std::vector<Image> images) {
            WrapperResult r;
            r.images_ = std::move(images);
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
            r.image_ = image;
            return r;
        }

        [[nodiscard]] bool hasImage() const noexcept { return image_.has_value(); }
        [[nodiscard]] bool hasImages() const noexcept { return !images_.empty(); }  // NEW
        [[nodiscard]] bool hasData() const noexcept { return data_.has_value(); }
        [[nodiscard]] bool hasOutputs() const noexcept { return !outputs_.empty(); }

        [[nodiscard]] const Image& image() const { return *image_; }
        [[nodiscard]] const std::vector<Image>& images() const { return images_; }  // NEW
        [[nodiscard]] const DataValue& data() const { return *data_; }
        [[nodiscard]] const std::vector<NamedData>& outputs() const { return outputs_; }

    private:
        std::optional<Image> image_ = std::nullopt;
        std::vector<Image> images_ = {};  // NEW
        std::optional<DataValue> data_ = std::nullopt;
        std::vector<NamedData> outputs_ = {};
    };

}  // namespace thunder