#pragma once
#include <array>
#include <atomic>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <vector>
#include "opencv2/core/mat.hpp"
#include "thunder/image.hpp"

namespace thunder {

    struct Slot {
        cv::Mat mat;
        std::atomic<uint32_t> generation{0};
        std::atomic<bool> alive{false};
        // Reader/writer lock over `mat` only. Many readers can copy the Mat
        // *header* concurrently (cheap — no pixel data copy); a write takes
        // the exclusive lock just long enough to swap the header in.
        // Does NOT protect against a reader still processing a Mat that
        // shares a pixel buffer with one a writer later mutates in place —
        // that's Image Protection mode's job (deferred; see architecture
        // doc), out of scope for this registry.
        mutable std::shared_mutex matMutex;
    };

    struct Page {
        std::array<Slot, 256> slots;
    };

    class ImageRegistry {
    public:
        ImageHandle create(cv::Mat mat);

        // Returns a snapshot of the Mat header — safe to use without
        // holding any lock afterward (see matMutex's comment for what
        // "safe" does and doesn't cover). Cheap: cv::Mat's copy just bumps
        // a refcount, it never copies pixel data.
        cv::Mat resolve(const ImageHandle& h) const;

        void overwrite(const ImageHandle& h, cv::Mat mat) const;
        void release(const ImageHandle& h);

    private:
        [[nodiscard]] Slot& slotAt(uint32_t slot) const;

        std::vector<std::unique_ptr<Page>> pages_;
        std::vector<uint32_t> freeList_;
        size_t slotCount_ = 0;
        mutable std::mutex structuralMutex_;   // protects freeList_, slotCount_, pages_
    };

    cv::Mat toMat(const Image& img, const ImageRegistry& reg);
    Image fromMat(cv::Mat mat, ImageRegistry& reg, ImageHandle reuse = ImageHandle{});
    std::vector<cv::Mat> toMatVector(const std::vector<Image>& imgs, const ImageRegistry& reg);
    std::vector<Image> fromMatVector(const std::vector<cv::Mat>& mats, ImageRegistry& reg);

}  // namespace thunder