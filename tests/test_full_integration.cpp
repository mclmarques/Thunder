#include <cassert>
#include <cstdio>

#include "opencv2/core.hpp"
#include "thunder/op_registry_core.hpp"
#include "image_impl.hpp"

using namespace thunder;

int main() {
    ImageRegistry imgReg;
    Governor gov(imgReg);
    gov.initialize(EngineConfig{});

    OperationRegistry registry = buildCoreOperationRegistry();

    // Three tiny real images, each filled with a distinct constant value,
    // so a wrong index or a shared-state bug between tasks would show up
    // as a wrong pixel value rather than passing by coincidence.
    std::vector<Image> images;
    for (int fill : {10, 50, 100}) {
        cv::Mat mat(4, 4, CV_8UC1, cv::Scalar(fill));
        images.push_back(fromMat(mat, imgReg));
    }

    // alpha=2, beta=1 -> convertScaleAbs computes |src*alpha + beta|,
    // saturated to uint8. For fills 10/50/100 that's 21/101/201.
    ParamBag bag;
    bag["alpha"] = ParamValue{2.0};
    bag["beta"] = ParamValue{1.0};
    auto handle = dispatchOperation(gov, registry, OpId::ConvertScaleAbs, images, imgReg, bag);
    ScriptResult result = gov.wait(handle);

    assert(result.succeeded.size() == 3);
    assert(result.failed.empty());
    assert(result.images.size() == 3);

    const int expected[3] = {21, 101, 201};
    for (size_t i = 0; i < result.images.size(); ++i) {
        cv::Mat out = toMat(result.images[i], imgReg);
        const int actual = out.at<uchar>(0, 0);
        printf("image %zu: expected=%d actual=%d\n", i, expected[i], actual);
        assert(actual == expected[i]);
    }

    printf("\nFULL INTEGRATION CHECK PASSED: real cv::Mat -> dispatchOperation -> "
           "Governor -> generated::op_CONVERT_SCALE_ABS -> correct pixels\n");

    gov.shutdown();
    return 0;
}
