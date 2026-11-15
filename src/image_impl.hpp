#pragma once
#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <vector>
#include "opencv2/core/mat.hpp"
#include "thunder/image.hpp"

namespace thunder {

    /** Packs a slot's generation and liveness into one word; see Slot::state. */
    constexpr uint64_t packSlotState(const uint32_t generation, const bool alive) noexcept {
        return (static_cast<uint64_t>(generation) << 1) | (alive ? 1u : 0u);
    }

    struct Slot {
        cv::Mat mat;
        // Generation (bits 1..32) and liveness (bit 0) in ONE atomic word, so
        // "is this handle still the live owner of the slot, and if so release
        // it" is a single compare-exchange. With two separate atomics, two
        // threads could both pass the check and release the same image twice,
        // or one could release a newer image that reused the slot.
        std::atomic<uint64_t> state{0};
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

        // Releasing a stale or unknown handle is a silent no-op. Safe to call
        // concurrently for the same handle: exactly one call frees it.
        void release(const ImageHandle& h);

        // Frees every live image and returns how many were freed. All
        // handles issued so far become stale. Call it only while no work is
        // running: an image created concurrently with the call may survive it.
        size_t releaseAll();

    private:
        bool tryRelease(const ImageHandle& h);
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