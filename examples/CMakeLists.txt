# SPDX-License-Identifier: MIT
#
# libimx296 examples. Built two ways:
#  - in-tree, from the top-level CMakeLists.txt (add_subdirectory(examples));
#  - standalone, against the installed package, the way another project
#    would use it:
#      cmake -S examples -B /tmp/ex -DCMAKE_PREFIX_PATH=/usr/local && cmake --build /tmp/ex
cmake_minimum_required(VERSION 3.22)
project(imx296_examples LANGUAGES CXX)

if(NOT TARGET jetson_imx296::imx296)
  find_package(jetson_imx296 REQUIRED)
endif()

add_executable(capture_one capture_one.cc)
target_compile_features(capture_one PRIVATE cxx_std_20)
target_link_libraries(capture_one PRIVATE jetson_imx296::imx296)
