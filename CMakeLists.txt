cmake_minimum_required(VERSION 4.3)
project(Thunder)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

find_package(OpenCV REQUIRED COMPONENTS core imgproc imgcodecs)

add_library(Thunder SHARED library.cpp)

target_include_directories(Thunder PRIVATE ${OpenCV_INCLUDE_DIRS})
target_link_libraries(Thunder PRIVATE ${OpenCV_LIBS})
set_target_properties(Thunder PROPERTIES
        CXX_VISIBILITY_PRESET hidden
        VISIBILITY_INLINES_HIDDEN ON
)