//
// Place in src/hash_compute_impl.hpp
//
#ifndef THUNDER_HASH_COMPUTE_IMPL_H
#define THUNDER_HASH_COMPUTE_IMPL_H

#include "thunder/hash_compute.hpp"

#if THUNDER_HAS_IMG_HASH
#include <opencv2/img_hash.hpp>
#endif

namespace thunder::ops {

class HashCompute::Impl {
public:
    explicit Impl(HashAlgorithm algorithm);

    [[nodiscard]] HashResult computeOne(const cv::Mat& mat) const;

private:
    HashAlgorithm algorithm_;
#if THUNDER_HAS_IMG_HASH
    cv::Ptr<cv::img_hash::ImgHashBase> hasher_;
#endif
};

} // namespace thunder::ops

#endif //THUNDER_HASH_COMPUTE_IMPL_H
