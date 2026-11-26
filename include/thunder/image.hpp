#pragma once

#include "thunder/export.hpp"

#include <cstdint>
#include <optional>

namespace thunder {

class ImageRegistry;  // defined in image_impl.hpp (engine-internal)

// Opaque handle into ImageRegistry's slot table. generation == 0 is reserved
// for "invalid" — a default-constructed ImageHandle is never valid.
struct THUNDER_API ImageHandle {
    uint32_t slot = 0;
    uint32_t generation = 0;

    bool valid() const { return generation != 0; }
};

// Region of interest, in pixels, relative to the backing Mat's origin.
struct THUNDER_API Roi {
    int x = 0;
    int y = 0;
    int width = 0;
    int height = 0;

    bool empty() const { return width <= 0 || height <= 0; }
};

// Lua-facing image handle. A thin, script-safe wrapper over a slot in
// ImageRegistry — never owns pixel data directly (see image_impl.hpp).
class THUNDER_API Image {
public:
    Image() = default;
    // `registry` is engine-internal and never exposed to scripts; it only
    // lets clone() reach the pixels. Set by fromMat().
    Image(ImageHandle handle, int type, int channels, int rows, int cols, size_t step,
          ImageRegistry* registry = nullptr)
        : handle_(handle), type_(type), channels_(channels), rows_(rows), cols_(cols), step_(step),
          registry_(registry) {}

    const ImageHandle& handle() const { return handle_; }

    int width() const { return cols_; }
    int height() const { return rows_; }
    int channels() const { return channels_; }
    int format() const { return type_; }  // OpenCV Mat type (e.g. CV_8UC3)
    size_t step() const { return step_; }

    // Full copy: duplicates the pixel data into a NEW registry slot and
    // returns an Image for it (same metadata and ROI, new handle). The copy
    // is independent: changing it does not change this image. Costs a full
    // image of extra memory, so it is meant for plugin development, not for
    // release plugins. Defined in image_impl.cpp. Throws std::logic_error if
    // this Image is not bound to a registry (e.g. default-constructed).
    Image clone() const;

    const std::optional<Roi>& roi() const { return roi_; }
    void setRoi(Roi roi) { roi_ = roi; }
    void clearRoi() { roi_.reset(); }

private:
    ImageHandle handle_;
    int type_ = 0;
    int channels_ = 0;
    int rows_ = 0;
    int cols_ = 0;
    size_t step_ = 0;
    std::optional<Roi> roi_;
    ImageRegistry* registry_ = nullptr;
};

}  // namespace thunder