cmake_minimum_required(VERSION 4.3)
project(Thunder)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

find_package(OpenCV REQUIRED COMPONENTS core imgproc imgcodecs)

add_library(Thunder SHARED
        include/thunder/image.hpp
        src/image.cpp
        src/image_impl.hpp
        include/thunder/hash_compute.hpp
        include/thunder/hash_compute_impl.hpp)

target_include_directories(Thunder
        PUBLIC  ${CMAKE_CURRENT_SOURCE_DIR}/include
        PRIVATE ${OpenCV_INCLUDE_DIRS})

target_link_libraries(Thunder PRIVATE ${OpenCV_LIBS})
set_target_properties(Thunder PROPERTIES
        CXX_VISIBILITY_PRESET hidden
        VISIBILITY_INLINES_HIDDEN ON
)