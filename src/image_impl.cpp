#include "image_impl.hpp"

#include <stdexcept>
#include <utility>

#include "opencv2/core/mat.hpp"

namespace thunder {
    ImageHandle ImageRegistry::create(cv::Mat mat) {
        if (!freeList_.empty()) {
            const auto slotIndex = static_cast<uint32_t>(freeList_.back());
            freeList_.pop_back();
            Slot &slot = slots_[slotIndex];
            slot.mat = std::move(mat);
            slot.generation += 1; // bump so any stale handle to this slot now fails to resolve
            slot.alive = true;
            return ImageHandle{slotIndex, slot.generation};
        }

        const auto slotIndex = static_cast<uint32_t>(slots_.size());
        Slot slot;
        slot.mat = std::move(mat);
        slot.generation = 1; // 0 is reserved for "invalid" on ImageHandle
        slot.alive = true;
        slots_.push_back(std::move(slot));
        return ImageHandle{slotIndex, slots_.back().generation};
    }

    cv::Mat &ImageRegistry::resolve(const ImageHandle &h) {
        // Decision made here, flagged for review: resolve() throws on a
        // stale/invalid handle rather than returning a sentinel empty Mat.
        // Matches "no try/catch in generated code, exceptions propagate until
        // Tier 1 exists" — swap this for a different contract if you'd rather
        // generated ops check a sentinel explicitly.
        if (h.slot >= slots_.size()) {
            throw std::out_of_range("ImageHandle refers to a slot that was never allocated");
        }
        Slot &slot = slots_[h.slot];
        if (!slot.alive || slot.generation != h.generation) {
            throw std::runtime_error("stale ImageHandle: slot was released and possibly reused");
        }
        return slot.mat;
    }

    void ImageRegistry::release(const ImageHandle &h) {
        if (h.slot >= slots_.size()) return;
        Slot &slot = slots_[h.slot];
        if (!slot.alive || slot.generation != h.generation) return; // already released/stale: no-op
        slot.alive = false;
        slot.mat = cv::Mat(); // drop the buffer now rather than waiting for slot reuse
        freeList_.push_back(h.slot);
    }

    cv::Mat toMat(const Image &img, ImageRegistry &reg) {
        cv::Mat &mat = reg.resolve(img.handle()); // throws on stale/invalid, per resolve()'s contract
        if (img.roi() && !img.roi()->empty()) {
            const Roi &roi = *img.roi();
            return mat(cv::Rect(roi.x, roi.y, roi.width, roi.height)); // view, not a copy
        }
        return mat;
    }

    Image fromMat(cv::Mat mat, ImageRegistry &reg, ImageHandle reuse) {
        const int type = mat.type();
        const int channels = mat.channels();
        const int rows = mat.rows;
        const int cols = mat.cols;
        const size_t step = mat.step[0];

        ImageHandle handle;
        if (reuse.valid()) {
            reg.resolve(reuse) = std::move(mat); // throws if reuse is itself stale
            handle = reuse;
        } else {
            handle = reg.create(std::move(mat));
        }
        return Image(handle, type, channels, rows, cols, step);
    }

    std::vector<cv::Mat> toMatVector(const std::vector<Image> &imgs, ImageRegistry &reg) {
        std::vector<cv::Mat> mats;
        mats.reserve(imgs.size());
        for (const auto &img: imgs) {
            mats.push_back(toMat(img, reg)); // reuses existing toMat — ROI handling comes for free
        }
        return mats;
    }

    std::vector<Image> fromMatVector(std::vector<cv::Mat> mats, ImageRegistry &reg) {
        std::vector<Image> images;
        images.reserve(mats.size());
        for (auto &mat: mats) {
            images.push_back(fromMat(std::move(mat), reg));
            // no `reuse` — count is unknown ahead of time, so every output gets a fresh slot
        }
        return images;
    }
} // namespace thunder
