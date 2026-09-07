#pragma once
#include <array>
#include <atomic>
#include <memory>
#include <mutex>
#include <vector>
#include "opencv2/core/mat.hpp"
#include "thunder/image.hpp"

namespace thunder {

    struct Slot {
        cv::Mat mat;
        std::atomic<uint32_t> generation{0};
        std::atomic<bool> alive{false};
        std::mutex matMutex;   // protects `mat` only
    };

    struct Page {
        std::array<Slot, 256> slots;
    };

    class ImageRegistry {
    public:
        ImageHandle create(cv::Mat mat);
        cv::Mat& resolve(const ImageHandle& h);
        void overwrite(const ImageHandle& h, cv::Mat mat);
        void release(const ImageHandle& h);

    private:
        // Self-contained and thread-safe: takes structuralMutex_ internally
        // just long enough to look up the Page pointer, then returns a
        // reference straight into that Page. The returned Slot& stays valid
        // forever after this call returns and the lock is released — Pages
        // are only ever appended to `pages_`, never moved or freed — so
        // callers don't need to hold any lock themselves to use it safely.
        [[nodiscard]] Slot& slotAt(uint32_t slot) const;

        std::vector<std::unique_ptr<Page>> pages_;
        std::vector<uint32_t> freeList_;
        size_t slotCount_ = 0;
        mutable std::mutex structuralMutex_;   // protects freeList_, slotCount_, pages_
    };

    cv::Mat toMat(const Image& img, ImageRegistry& reg);
    Image fromMat(cv::Mat mat, ImageRegistry& reg, ImageHandle reuse = ImageHandle{});
    std::vector<cv::Mat> toMatVector(const std::vector<Image>& imgs, ImageRegistry& reg);
    std::vector<Image> fromMatVector(const std::vector<cv::Mat>& mats, ImageRegistry& reg);

}  // namespace thunder