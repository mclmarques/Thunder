//
// Place in src/hash_compute.cpp
//
#include "thunder/hash_compute.hpp"
#include "hash_compute_impl.hpp"

namespace thunder::ops {

// ---------------- Impl ----------------

HashCompute::Impl::Impl(HashAlgorithm algorithm) : algorithm_(algorithm) {
#if THUNDER_HAS_IMG_HASH
    switch (algorithm_) {
        case HashAlgorithm::Average: hasher_ = cv::img_hash::AverageHash::create();      break;
        case HashAlgorithm::P:       hasher_ = cv::img_hash::PHash::create();            break;
        case HashAlgorithm::Marr:    hasher_ = cv::img_hash::MarrHildrethHash::create(); break;
        case HashAlgorithm::Block:   hasher_ = cv::img_hash::BlockMeanHash::create();    break;
    }
#endif
}

HashResult HashCompute::Impl::computeOne(const cv::Mat& mat) const {
    HashResult result;
#if THUNDER_HAS_IMG_HASH
    if (mat.empty()) {
        result.valid = false;      // C-class: bad input, don't throw — partial result
        return result;
    }
    cv::Mat hashMat;
    hasher_->compute(mat, hashMat);
    result.hash.assign(hashMat.datastart, hashMat.dataend);
    result.valid = true;
#else
    // This core build was linked without OpenCV's img_hash module.
    // Reported as an invalid result rather than a compile error for callers,
    // matching the engine's "log + continue" failure behavior.
    result.valid = false;
#endif
    return result;
}

// ---------------- HashCompute ----------------

HashCompute::HashCompute(HashAlgorithm algorithm)
    : pImpl(std::make_unique<Impl>(algorithm)) {}

HashCompute::~HashCompute() = default;
HashCompute::HashCompute(HashCompute&&) noexcept = default;
HashCompute& HashCompute::operator=(HashCompute&&) noexcept = default;

HashResult HashCompute::compute(const Image& image) const {
    // Assumes Image exposes an internal-only accessor to the underlying cv::Mat,
    // e.g. `const cv::Mat& native() const`. It can stay a public C++ method —
    // Lua exposure is controlled separately by what you register in the sol3
    // usertype, so this doesn't leak into the plugin SDK surface.
    return pImpl->computeOne(image.native());
}

std::vector<HashResult> HashCompute::compute(const std::vector<Image>& images) const {
    std::vector<HashResult> results;
    results.reserve(images.size());
    for (const auto& img : images) {
        results.push_back(pImpl->computeOne(img.native()));
    }
    return results;
}

double HashCompute::compare(const HashResult& a, const HashResult& b, HashAlgorithm algorithm) {
#if THUNDER_HAS_IMG_HASH
    if (!a.valid || !b.valid || a.hash.empty() || a.hash.size() != b.hash.size()) {
        return -1.0;
    }

    cv::Mat matA(1, static_cast<int>(a.hash.size()), CV_8U, const_cast<uint8_t*>(a.hash.data()));
    cv::Mat matB(1, static_cast<int>(b.hash.size()), CV_8U, const_cast<uint8_t*>(b.hash.data()));

    cv::Ptr<cv::img_hash::ImgHashBase> hasher;
    switch (algorithm) {
        case HashAlgorithm::Average: hasher = cv::img_hash::AverageHash::create();      break;
        case HashAlgorithm::P:       hasher = cv::img_hash::PHash::create();            break;
        case HashAlgorithm::Marr:    hasher = cv::img_hash::MarrHildrethHash::create(); break;
        case HashAlgorithm::Block:   hasher = cv::img_hash::BlockMeanHash::create();    break;
    }
    return hasher->compare(matA, matB);
#else
    (void)a; (void)b; (void)algorithm;
    return -1.0;
#endif
}

} // namespace thunder::ops
