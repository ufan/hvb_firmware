cmake_minimum_required(VERSION 3.21)
project(psb_sdk_consumer LANGUAGES CXX)

find_package(Psb CONFIG REQUIRED)

add_executable(psb_sdk_consumer main.cpp)
target_link_libraries(psb_sdk_consumer PRIVATE Psb::Core Psb::Store)
target_compile_features(psb_sdk_consumer PRIVATE cxx_std_17)
target_compile_options(psb_sdk_consumer PRIVATE -Wall -Wextra)
