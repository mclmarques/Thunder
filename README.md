# Thunder Engine

High-performance native image processing engine written in C++23, built on OpenCV 4.4.0. Thunder Engine exposes a C ABI and compiles into a shared library (`libThunder.so`) designed for high-throughput batch and pipeline operations.

---

## Prerequisites & Environment Setup

- **Operating System:** Linux x86_64
- **Language / Compiler:** C++23 compliant compiler (GCC 13+ or Clang 16+)
- **Build System:** CMake 4.3 or newer
- **Python:** Python 3.10+ 
- **OpenCV Version:** 4.4.0 with modules: `core`, `imgproc`, `features2d`, `objdetect`, `photo`

---

## OpenCV Configuration

Thunder links against OpenCV 4.4.0. The build configuration in `CMakeLists.txt` looks for OpenCV under `vendor/opencv/lib64/cmake/opencv4`.

A pre-built distribution of OpenCV 4.4.0 is already provided in `vendor/opencv/`.

If you need to recompile OpenCV 4.4.0 from source:
```bash
# From Thunder-master root
git clone https://github.com/opencv/opencv.git vendor/opencv-src
cd vendor/opencv-src
git checkout 4.4.0
mkdir build && cd build

cmake -D CMAKE_BUILD_TYPE=Release \
      -D CMAKE_INSTALL_PREFIX=$(pwd)/../../vendor/opencv \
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

cmake --build . --config Release -j"$(nproc)"
cmake --install .
```

---

## Code Generation Tooling

Thunder Engine provides an automated code generation pipeline to generate C++ wrappers from OpenCV headers:
```bash
cd tools/codegen
python3 pipeline.py --opencv-tag 4.4.0 --header-root ../../vendor/opencv core imgproc
```
Generated sources are output to `src/generated/` and automatically detected during CMake builds.

---

## Compiling Thunder Engine

To configure and compile `libThunder.so`:

```bash
# 1. Generate build files
cmake -B build -S . -DCMAKE_BUILD_TYPE=Release

# 2. Compile the shared library
cmake --build build -j"$(nproc)"
```

The output shared library is produced at:
```
build/libThunder.so
```

---

## Exporting to Consumer Applications

To use the compiled engine with consumer applications (such as Photo Processor):
```bash
# Copy library to consumer app's JNA native path
cp build/libThunder.so PATH_TO_PHOTO_PROCESSOR/src/main/resources/linux-x86-64/
```
