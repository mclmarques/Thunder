//
// thunder::ops::HashCompute — wraps OpenCV's img_hash module.
// Place in include/thunder/hash_compute.hpp
//
#ifndef THUNDER_HASH_COMPUTE_H
#define THUNDER_HASH_COMPUTE_H

#include <cstdint>
#include <memory>
#include <vector>

#include "thunder/image.hpp"

namespace thunder::ops {

// Result of hashing a single image. `valid == false` means this image
// failed (e.g. corrupt data, or img_hash unavailable in this core build) —
// this is what lets HASHCOMPUTE participate in the engine's documented
// partial-result behavior instead of failing the whole batch.
struct HashResult {
    std::vector<uint8_t> hash;
    bool valid = false;
};

// Kept as an enum rather than exposing OpenCV's img_hash types directly,
// so nothing above this wrapper needs to know OpenCV exists.
enum class HashAlgorithm {
    Average,   // cv::img_hash::AverageHash — fastest, least precise
    P,         // cv::img_hash::PHash       — good general-purpose default
    Marr,      // cv::img_hash::MarrHildrethHash
    Block      // cv::img_hash::BlockMeanHash
};

class HashCompute {
public:
    explicit HashCompute(HashAlgorithm algorithm = HashAlgorithm::P);
    ~HashCompute();

    HashCompute(const HashCompute&) = delete;
    HashCompute& operator=(const HashCompute&) = delete;
    HashCompute(HashCompute&&) noexcept;
    HashCompute& operator=(HashCompute&&) noexcept;

    // Single image — used by engine.dispatch(image, HASHCOMPUTE).
    [[nodiscard]] HashResult compute(const Image& image) const;

    // Batch entry point — used by engine.batch(images, HASHCOMPUTE).
    // Never throws on a per-image failure; a bad image just comes back
    // with HashResult::valid == false.
    [[nodiscard]] std::vector<HashResult> compute(const std::vector<Image>& images) const;

    // Compares two hashes produced by the SAME algorithm. Lower = more similar.
    // Returns -1.0 if they aren't comparable (different algorithm/length, or invalid).
    static double compare(const HashResult& a, const HashResult& b, HashAlgorithm algorithm);

private:
    class Impl;
    std::unique_ptr<Impl> pImpl;
};

} // namespace thunder::ops

#endif //THUNDER_HASH_COMPUTE_H
