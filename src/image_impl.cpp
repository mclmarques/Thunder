#include "image_impl.hpp"

#include <stdexcept>
#include <utility>

#include "opencv2/core/mat.hpp"

namespace thunder {

    Slot& ImageRegistry::slotAt(uint32_t slot) const {
        std::lock_guard<std::mutex> lock(structuralMutex_);
        const size_t pageIndex = slot / 256;
        const size_t offset = slot % 256;
        // By the time any caller has a slotIndex to look up, the page that
        // covers it was already appended to pages_ under this same lock, in
        // create() — this call just needs to read pages_ safely, not grow it.
        return pages_[pageIndex]->slots[offset];
    }

    ImageHandle ImageRegistry::create(cv::Mat mat) {
        uint32_t slotIndex;
        {
            std::lock_guard<std::mutex> lock(structuralMutex_);
            if (!freeList_.empty()) {
                slotIndex = freeList_.back();
                freeList_.pop_back();
            } else {
                slotIndex = static_cast<uint32_t>(slotCount_++);
                const size_t pageIndex = slotIndex / 256;
                if (pageIndex >= pages_.size()) {
                    pages_.push_back(std::make_unique<Page>());
                }
            }
        }
        // Lock released above; slotAt() takes it again briefly for the
        // lookup — sequential, not nested, so no deadlock risk.
        Slot& slot = slotAt(slotIndex);

        {
            std::lock_guard<std::mutex> lock(slot.matMutex);
            slot.mat = std::move(mat);
        }

        uint32_t gen = ++slot.generation;
        if (gen == 0) {
            gen = ++slot.generation; // 0 is reserved for invalid handles
        }
        slot.alive.store(true, std::memory_order_release);

        return {slotIndex, gen};
    }

    cv::Mat& ImageRegistry::resolve(const ImageHandle& h) {
        {
            std::lock_guard<std::mutex> lock(structuralMutex_);
            if (h.slot >= slotCount_) {
                throw std::out_of_range("ImageHandle refers to a slot that was never allocated");
            }
        }

        Slot& slot = slotAt(h.slot);
        if (!slot.alive.load(std::memory_order_acquire) ||
            slot.generation.load(std::memory_order_relaxed) != h.generation) {
            throw std::runtime_error("stale ImageHandle: slot was released and possibly reused");
        }
        return slot.mat;
    }

    void ImageRegistry::overwrite(const ImageHandle& h, cv::Mat mat) {
        {
            std::lock_guard<std::mutex> lock(structuralMutex_);
            if (h.slot >= slotCount_) {
                throw std::out_of_range("ImageHandle refers to a slot that was never allocated");
            }
        }

        Slot& slot = slotAt(h.slot);
        if (!slot.alive.load(std::memory_order_acquire) ||
            slot.generation.load(std::memory_order_relaxed) != h.generation) {
            throw std::runtime_error("stale ImageHandle: slot was released and possibly reused");
        }

        std::lock_guard<std::mutex> lock(slot.matMutex);
        slot.mat = std::move(mat);
    }

    void ImageRegistry::release(const ImageHandle& h) {
        {
            std::lock_guard<std::mutex> lock(structuralMutex_);
            if (h.slot >= slotCount_) {
                return;
            }
        }

        Slot& slot = slotAt(h.slot);
        if (!slot.alive.load(std::memory_order_acquire) ||
            slot.generation.load(std::memory_order_relaxed) != h.generation) {
            return;
        }

        {
            std::lock_guard<std::mutex> lock(slot.matMutex);
            slot.mat = cv::Mat();
        }

        slot.alive.store(false, std::memory_order_release);

        {
            std::lock_guard<std::mutex> lock(structuralMutex_);
            freeList_.push_back(h.slot);
        }
    }

    cv::Mat toMat(const Image& img, ImageRegistry& reg) {
        cv::Mat& mat = reg.resolve(img.handle());
        if (img.roi() && !img.roi()->empty()) {
            const Roi& roi = *img.roi();
            return mat(cv::Rect(roi.x, roi.y, roi.width, roi.height));
        }
        return mat;
    }

    Image fromMat(cv::Mat mat, ImageRegistry& reg, ImageHandle reuse) {
        const int type = mat.type();
        const int channels = mat.channels();
        const int rows = mat.rows;
        const int cols = mat.cols;
        const size_t step = mat.step[0];

        ImageHandle handle;
        if (reuse.valid()) {
            reg.overwrite(reuse, std::move(mat));
            handle = reuse;
        } else {
            handle = reg.create(std::move(mat));
        }
        return {handle, type, channels, rows, cols, step};
    }

    std::vector<cv::Mat> toMatVector(const std::vector<Image>& imgs, ImageRegistry& reg) {
        std::vector<cv::Mat> mats;
        mats.reserve(imgs.size());
        for (const auto& img : imgs) {
            mats.push_back(toMat(img, reg));
        }
        return mats;
    }

    std::vector<Image> fromMatVector(const std::vector<cv::Mat>& mats, ImageRegistry& reg) {
        std::vector<Image> images;
        images.reserve(mats.size());
        for (const auto& mat : mats) {
            images.push_back(fromMat(mat, reg));
        }
        return images;
    }

}  // namespace thunder