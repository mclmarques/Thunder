#pragma once

#include <cstdint>
#include <vector>

#include "opencv2/core/mat.hpp"
#include "thunder/image.hpp"  // ImageHandle, Image, Roi

namespace thunder {

    class ImageRegistry {
    public:
        ImageHandle create(cv::Mat mat);
        cv::Mat& resolve(const ImageHandle& h);
        void release(const ImageHandle& h);

    private:
        struct Slot {
            cv::Mat mat;
            uint32_t generation = 0;
            bool alive = false;
        };

        std::vector<Slot> slots_;
        std::vector<uint32_t> freeList_;
    };

    // Views/wraps the Mat backing an Image (throws on stale/invalid handle).
    cv::Mat toMat(const Image& img, ImageRegistry& reg);

    // Wraps a cv::Mat result back into an Image, optionally reusing an existing handle/slot.
    Image fromMat(cv::Mat mat, ImageRegistry& reg, ImageHandle reuse = ImageHandle{});
    
    std::vector<cv::Mat> toMatVector(const std::vector<Image>& imgs, ImageRegistry& reg);
    std::vector<Image> fromMatVector(std::vector<cv::Mat> mats, ImageRegistry& reg);

}  // namespace thunder