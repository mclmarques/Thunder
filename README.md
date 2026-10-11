# Development Setup Guide

This guide provides instructions for configuring the environment to develop and run the Thunder Engine application in a development environment.

## Prerequisites

- **Language:** C++23
- **Python:** Required for running the code generation pipeline.
- **OpenCV Version:** 4.4.0 (custom build) 
- **OpenCV Modules:** `core`, `imgproc` 

## Environment Setup

### 1. OpenCV Configuration
The project is very depend on the specific version of OpenCV, so use the one defined in the project (4.4.0 as of now)
1. Clone the OpenCV repository:
```bash
git clone https://github.com/opencv/opencv.git vendor/opencv
cd vendor/opencv
git checkout 4.4.0

```


2. Configure OpenCV build:
```bash
cmake -D CMAKE_BUILD_TYPE=Release \
      -D CMAKE_INSTALL_PREFIX=/opt/thunder/opencv-4.4.0 \
      -D CMAKE_POSITION_INDEPENDENT_CODE=ON \
      -D CMAKE_CXX_FLAGS="-include cstdint" \
      -D BUILD_SHARED_LIBS=OFF \
      -D BUILD_LIST=core,imgproc,features2d,objdetect,photo \
      -D BUILD_opencv_apps=OFF \
      -D BUILD_EXAMPLES=OFF \
      -D BUILD_TESTS=OFF \
      -D BUILD_PERF_TESTS=OFF \
      -D BUILD_DOCS=OFF \
      -D BUILD_JAVA=OFF \
      -D BUILD_opencv_python2=OFF \
      -D BUILD_opencv_python3=OFF \
      -D WITH_FFMPEG=OFF \
      -D WITH_GTK=OFF \
      -D WITH_QT=OFF \
      -D WITH_CUDA=OFF \
      -D WITH_IPP=OFF \
      -D WITH_ITT=OFF \
      -D WITH_LAPACK=OFF \
      -D OPENCV_GENERATE_PKGCONFIG=OFF \
	   -D WITH_OPENCL=OFF \
	   -D WITH_PTHREADS_PF=OFF \
      ..
```

3. Build it: 
```bash
cmake --build . --config Release -j"$(nproc)"
cmake --install . --prefix PATH
```
> NOTE: change PATH to the PATH of project/vendor/opencv

### 2. Code Generation Tooling
Thunder Engine utilizes a code generation pipeline to create the bridge between OpenCV and the Lua plugin SDK.
Make sure you already have openCV compiled in the project, and you are using the version the project specified. 
```shell
python pipeline.py --opencv-tag 4.4.0 --header-root ../../vendor/opencv core imgproc
```
