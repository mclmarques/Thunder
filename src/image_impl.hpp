#pragma once // Solves the include guard warning

// Standard Library Includes
#include <cstdint> // Solves uint32_t and uint64_t
#include <vector>  // Solves std::vector

// OpenCV Includes
#include <opencv2/core.hpp> // Solves the 'cv' namespace

namespace thunder {
    class ImageRegistry {
    public:
        ImageHandle create(cv::Mat mat);
        cv::Mat&    resolve(const ImageHandle& h);   // stale/invalid -> throws or empty Mat
        void        release(const ImageHandle& h);
    private:
        struct Slot { cv::Mat mat; uint32_t generation = 0; bool alive = false; };
        std::vector<Slot> slots_;
        std::vector<uint64_t> freeList_;
    };

    cv::Mat toMat(const Image& img, ImageRegistry& reg);              // view, or ROI sub-view via operator()
    Image   fromMat(cv::Mat mat, ImageRegistry& reg, ImageHandle reuse = {});
}