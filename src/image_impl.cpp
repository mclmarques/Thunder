#include "image_impl.hpp"

#include <stdexcept>
#include <utility>

#include "opencv2/core/mat.hpp"

namespace thunder {

    Slot& ImageRegistry::slotAt(const uint32_t slot) const {
        std::lock_guard<std::mutex> lock(structuralMutex_);
        const size_t pageIndex = slot / 256;
        const size_t offset = slot % 256;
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
        Slot& slot = slotAt(slotIndex);

        {
            std::lock_guard<std::shared_mutex> lock(slot.matMutex);
            slot.mat = std::move(mat);
        }

        // The slot is free (or fresh), so nobody but us writes its state.
        // New generation = previous + 1; 0 is reserved for invalid handles.
        uint32_t gen = static_cast<uint32_t>(slot.state.load(std::memory_order_relaxed) >> 1) + 1;
        if (gen == 0) {
            gen = 1;
        }
        slot.state.store(packSlotState(gen, true), std::memory_order_release);

        return {slotIndex, gen};
    }

    cv::Mat ImageRegistry::resolve(const ImageHandle& h) const {
        {
            std::lock_guard<std::mutex> lock(structuralMutex_);
            if (h.slot >= slotCount_) {
                throw std::out_of_range("ImageHandle refers to a slot that was never allocated");
            }
        }

        Slot& slot = slotAt(h.slot);
        const uint64_t live = packSlotState(h.generation, true);
        if (!h.valid() || slot.state.load(std::memory_order_acquire) != live) {
            throw std::runtime_error("stale ImageHandle: slot was released and possibly reused");
        }

        // Shared lock: many readers copy this Mat's header concurrently.
        // The copy is cheap (header + refcount bump, no pixel data), so the
        // contended window stays tiny even under heavy read concurrency.
        std::shared_lock<std::shared_mutex> lock(slot.matMutex);

        // Re-validate: the state could have changed between the check above
        // and acquiring this lock (release() could have interleaved) —
        // without this, a recycled slot could hand back the wrong image with
        // no error.
        if (slot.state.load(std::memory_order_acquire) != live) {
            throw std::runtime_error("stale ImageHandle: slot was released and possibly reused");
        }

        return slot.mat;  // header copy while still holding the shared lock
    }

    void ImageRegistry::overwrite(const ImageHandle& h, cv::Mat mat) const {
        {
            std::lock_guard<std::mutex> lock(structuralMutex_);
            if (h.slot >= slotCount_) {
                throw std::out_of_range("ImageHandle refers to a slot that was never allocated");
            }
        }

        Slot& slot = slotAt(h.slot);
        const uint64_t live = packSlotState(h.generation, true);
        if (!h.valid() || slot.state.load(std::memory_order_acquire) != live) {
            throw std::runtime_error("stale ImageHandle: slot was released and possibly reused");
        }

        // Exclusive lock: waits for any in-flight reads' (brief) header
        // copy to finish, then blocks new reads until the swap completes.
        std::unique_lock<std::shared_mutex> lock(slot.matMutex);
        if (slot.state.load(std::memory_order_acquire) != live) {
            throw std::runtime_error("stale ImageHandle: slot was released and possibly reused");
        }
        slot.mat = std::move(mat);
    }

    bool ImageRegistry::tryRelease(const ImageHandle& h) {
        {
            std::lock_guard<std::mutex> lock(structuralMutex_);
            if (h.slot >= slotCount_) {
                return false;
            }
        }

        Slot& slot = slotAt(h.slot);
        // The claim: exactly one caller can turn this exact (generation,
        // alive) word into (generation, dead); every other caller, and any
        // stale handle whose slot was already reused, fails the exchange.
        uint64_t expected = packSlotState(h.generation, true);
        if (!h.valid() ||
            !slot.state.compare_exchange_strong(expected, packSlotState(h.generation, false),
                                                std::memory_order_acq_rel)) {
            return false;
        }

        {
            std::unique_lock<std::shared_mutex> lock(slot.matMutex);
            slot.mat = cv::Mat();
        }

        {
            // Only after the Mat is cleared may the slot be reused.
            std::lock_guard<std::mutex> lock(structuralMutex_);
            freeList_.push_back(h.slot);
        }

        return true;
    }

    void ImageRegistry::release(const ImageHandle& h) {
        tryRelease(h);
    }

    size_t ImageRegistry::releaseAll() {
        size_t slotCount;
        {
            std::lock_guard<std::mutex> lock(structuralMutex_);
            slotCount = slotCount_;
        }
        size_t freed = 0;
        for (uint32_t i = 0; i < slotCount; ++i) {
            const uint64_t state = slotAt(i).state.load(std::memory_order_acquire);
            if ((state & 1u) == 0) {
                continue;  // already free
            }
            // Same claim as release(): if another thread frees this slot
            // first, tryRelease() fails and the image is simply not counted.
            if (tryRelease(ImageHandle{i, static_cast<uint32_t>(state >> 1)})) {
                ++freed;
            }
        }
        return freed;
    }

    cv::Mat toMat(const Image& img, const ImageRegistry& reg) {
        cv::Mat mat = reg.resolve(img.handle());  // shared-lock-protected snapshot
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
        return {handle, type, channels, rows, cols, step, &reg};
    }

    Image Image::clone() const {
        if (registry_ == nullptr) {
            throw std::logic_error("Image::clone(): image is not bound to a registry");
        }
        // Full copy of the backing pixels (the ROI is not applied: the copy
        // keeps the same ROI as this image). cv::Mat::clone() allocates new,
        // contiguous memory, so the copy's row step can differ from ours.
        cv::Mat copy = registry_->resolve(handle_).clone();
        const size_t newStep = copy.step[0];
        Image result(*this);
        result.handle_ = registry_->create(std::move(copy));
        result.step_ = newStep;
        return result;
    }

    std::vector<cv::Mat> toMatVector(const std::vector<Image>& imgs, const ImageRegistry& reg) {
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