#pragma once

#include <cstdint>
#include <optional>

namespace thunder {

// Opaque handle into ImageRegistry's slot table. generation == 0 is reserved
// for "invalid" — a default-constructed ImageHandle is never valid.
struct ImageHandle {
    uint32_t slot = 0;
    uint32_t generation = 0;

    bool valid() const { return generation != 0; }
};

// Region of interest, in pixels, relative to the backing Mat's origin.
struct Roi {
    int x = 0;
    int y = 0;
    int width = 0;
    int height = 0;

    bool empty() const { return width <= 0 || height <= 0; }
};

// Lua-facing image handle. A thin, script-safe wrapper over a slot in
// ImageRegistry — never owns pixel data directly (see image_impl.hpp).
class Image {
public:
    Image() = default;
    Image(ImageHandle handle, int type, int channels, int rows, int cols, size_t step)
        : handle_(handle), type_(type), channels_(channels), rows_(rows), cols_(cols), step_(step) {}

    const ImageHandle& handle() const { return handle_; }

    int width() const { return cols_; }
    int height() const { return rows_; }
    int channels() const { return channels_; }
    int format() const { return type_; }  // OpenCV Mat type (e.g. CV_8UC3)
    size_t step() const { return step_; }

    // Ad-hoc, script-controlled copy — distinct from the engine-managed
    // original/images split (see Image Protection mode).
    Image clone() const { return *this; }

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
};

}  // namespace thunder
