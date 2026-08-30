#pragma once
// PUBLIC header — no OpenCV includes, on purpose. Consumers (Lua plugin
// authors, sol3 bindings, anything outside the engine's own private
// compilation units) never need OpenCV installed to build against this.
// The cv::Mat bridging lives on the private side: src/image_impl.hpp/.cpp.

#include <cstddef>
#include <cstdint>
#include <optional>

namespace thunder {

// A handle into ImageRegistry's slot map. Carries a generation counter, not
// just a slot index — a classic slot-map guard. If a slot is freed and
// reused, a stale handle into it fails to resolve instead of silently
// reading the wrong image.
//
// generation == 0 means "never issued" — a default-constructed ImageHandle
// is recognizably invalid without even asking the registry.
struct ImageHandle {
    uint32_t slot = 0;
    uint32_t generation = 0;

    [[nodiscard]] bool valid() const noexcept { return generation != 0; }

    bool operator==(const ImageHandle& other) const noexcept {
        return slot == other.slot && generation == other.generation;
    }
    bool operator!=(const ImageHandle& other) const noexcept { return !(*this == other); }
};

// A sub-region of an image. Empty (default) means "whole image". Embedded
// directly on Image rather than given its own registry entry, so a
// view/sub-region doesn't need its own ImageHandle. Strip this if Thunder
// doesn't need ROI support yet — nothing else in this header depends on it.
struct Roi {
    int x = 0;
    int y = 0;
    int width = 0;
    int height = 0;

    [[nodiscard]] bool empty() const noexcept { return width <= 0 || height <= 0; }
};

// The Lua/plugin-facing view of an image. Never touches cv::Mat — only
// image_impl.hpp/.cpp (private, OpenCV-visible) know how to turn one of
// these into a real Mat and back. type/channels/rows/cols/step are cached
// here, not looked up only via the handle, so generated wrappers can
// sanity-check shapes without resolving through the registry on every call.
//
// type()/channels() use OpenCV's own integer encoding (e.g. CV_8UC3) so
// toMat()/fromMat() can round-trip them exactly — but the *value* is just an
// int here, so this header still never needs to see <opencv2/core.hpp>.
class Image {
public:
    Image() = default;

    Image(ImageHandle handle, int type, int channels, int rows, int cols, size_t step,
          std::optional<Roi> roi = std::nullopt) noexcept
        : handle_(handle),
          type_(type),
          channels_(channels),
          rows_(rows),
          cols_(cols),
          step_(step),
          roi_(roi) {}

    [[nodiscard]] ImageHandle handle() const noexcept { return handle_; }
    [[nodiscard]] int type() const noexcept { return type_; }
    [[nodiscard]] int channels() const noexcept { return channels_; }
    [[nodiscard]] int rows() const noexcept { return rows_; }
    [[nodiscard]] int cols() const noexcept { return cols_; }
    [[nodiscard]] size_t step() const noexcept { return step_; }
    [[nodiscard]] const std::optional<Roi>& roi() const noexcept { return roi_; }

    [[nodiscard]] bool valid() const noexcept { return handle_.valid(); }

private:
    ImageHandle handle_{};
    int type_ = 0;
    int channels_ = 0;
    int rows_ = 0;
    int cols_ = 0;
    size_t step_ = 0;
    std::optional<Roi> roi_;
};

}  // namespace thunder
