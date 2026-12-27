cmake_minimum_required(VERSION 3.16)
project(dpkg VERSION 1.0.0 LANGUAGES C)

add_executable(dpkg src/dpkg.c)
target_compile_features(dpkg PRIVATE c_std_11)

add_executable(apt src/apt.c)
target_compile_features(apt PRIVATE c_std_11)
target_link_libraries(apt PRIVATE urlmon)

if(MSVC)
    target_compile_definitions(dpkg PRIVATE _CRT_SECURE_NO_WARNINGS)
endif()
