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

list(FIND OpenCV_LIBS "opencv_img_hash" _img_hash_idx)
if(_img_hash_idx GREATER -1)
    set(THUNDER_HAS_IMG_HASH 1)
else()
    set(THUNDER_HAS_IMG_HASH 0)
endif()

# 1. Automatically grab all generated .cpp files so you don't have to update this
#    every time you run the python pipeline for a new module.
file(GLOB GENERATED_SOURCES "src/generated/*_generated.cpp")

# 2. Add the generated sources to the target
add_library(Thunder SHARED
        src/image_impl.hpp
        ${GENERATED_SOURCES}
)

target_include_directories(Thunder
        PUBLIC
        "${CMAKE_CURRENT_SOURCE_DIR}/include"

        PRIVATE
        # 3. Add src/ to include paths so #include "image_impl.hpp" resolves
        "${CMAKE_CURRENT_SOURCE_DIR}/src"
        "${OpenCV_INCLUDE_DIRS}"
)

target_link_libraries(Thunder
        PRIVATE
        ${OpenCV_LIBS}
)

target_compile_definitions(Thunder
        PRIVATE
        THUNDER_HAS_IMG_HASH=${THUNDER_HAS_IMG_HASH}
)

set_target_properties(Thunder PROPERTIES
        CXX_VISIBILITY_PRESET hidden
        VISIBILITY_INLINES_HIDDEN ON
)