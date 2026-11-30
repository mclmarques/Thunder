cmake_minimum_required(VERSION 4.3)

project(Thunder)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Point CMake to the in-project OpenCV configuration.
set(OpenCV_DIR
        "${CMAKE_CURRENT_SOURCE_DIR}/vendor/opencv/lib64/cmake/opencv4"
)

# Required OpenCV components.
find_package(OpenCV REQUIRED COMPONENTS
        core
        imgproc
        features2d
        objdetect
        photo
)

# Optional component.
find_package(OpenCV QUIET COMPONENTS img_hash)

find_package(Threads REQUIRED)

list(FIND OpenCV_LIBS "opencv_img_hash" _img_hash_idx)
if(_img_hash_idx GREATER -1)
    set(THUNDER_HAS_IMG_HASH 1)
else()
    set(THUNDER_HAS_IMG_HASH 0)
endif()

# 1. Automatically grab all generated .cpp files so you don't have to update this
#    every time you run the python pipeline for a new module.
#    CONFIGURE_DEPENDS added: without it, CMake only re-runs this glob when you
#    manually re-run `cmake`, so a freshly-generated module wouldn't show up
#    until then. With it, a plain rebuild notices the new file too.
file(GLOB GENERATED_SOURCES CONFIGURE_DEPENDS "src/generated/*_generated.cpp")

# 1b. Same idea for include/thunder/*.hpp — these aren't required for the
#     build (headers don't need to be listed as sources to compile), but
#     src/image_impl.hpp was already listed below for IDE visibility, so
#     the new public headers get the same treatment rather than being
#     invisible to CLion's project tree / "find usages".
file(GLOB THUNDER_PUBLIC_HEADERS CONFIGURE_DEPENDS "include/thunder/*.hpp")

# 2. Add the generated sources to the target.
#    image_impl.cpp is new — image_impl.hpp only had declarations before;
#    without its .cpp, ImageRegistry/toMat/fromMat are declared but never
#    defined, so anything calling them (every generated op) fails to link.
#
#    error.cpp defines the error catalog and EngineError (see
#    include/thunder/error.hpp, which the public-header glob above already
#    covers). governor.cpp depends on it, and so will every future caller
#    of throwError().
add_library(Thunder SHARED
        src/image_impl.hpp
        src/image_impl.cpp
        src/error.cpp
        src/governor.cpp
        src/op_registry_core.cpp
        src/thunder_c_api.cpp
        ${THUNDER_PUBLIC_HEADERS}
        ${GENERATED_SOURCES}
        src/engine.cpp
)

target_include_directories(Thunder
        PUBLIC
        # include/thunder/image.hpp and include/thunder/wrapper_result.hpp
        # both resolve through this already — no path changes needed here,
        # `#include "thunder/image.hpp"` was always going to find them once
        # the files existed.
        "${CMAKE_CURRENT_SOURCE_DIR}/include"

        PRIVATE
        # 3. Add src/ to include paths so #include "image_impl.hpp" resolves
        "${CMAKE_CURRENT_SOURCE_DIR}/src"
        "${OpenCV_INCLUDE_DIRS}"
)

target_link_libraries(Thunder
        PRIVATE
        ${OpenCV_LIBS}
        Threads::Threads
)

# errorInfo() in src/error.cpp has no `default:` label on purpose, so that
# adding an ErrorCode without a catalog entry is a compile error rather than
# a silent "Unknown". That guarantee only holds if -Wswitch is an error.
target_compile_options(Thunder
        PRIVATE
        $<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:-Werror=switch>
)

target_compile_definitions(Thunder
        PRIVATE
        THUNDER_HAS_IMG_HASH=${THUNDER_HAS_IMG_HASH}
)

set_target_properties(Thunder PROPERTIES
        CXX_VISIBILITY_PRESET hidden
        VISIBILITY_INLINES_HIDDEN ON
)