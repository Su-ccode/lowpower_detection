cmake_minimum_required(VERSION 3.10)
project(lpd_yaml_archive LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(YAML_CPP_SOURCE_DIR "" CACHE PATH "Extracted yaml-cpp 0.9.0 source directory")
if(NOT EXISTS "${YAML_CPP_SOURCE_DIR}/include/yaml-cpp/yaml.h")
    message(FATAL_ERROR "Set YAML_CPP_SOURCE_DIR to the extracted yaml-cpp source directory")
endif()

set(LPD_SRC_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../src")
file(GLOB YAML_CPP_SOURCES
    "${YAML_CPP_SOURCE_DIR}/src/*.cpp"
    "${YAML_CPP_SOURCE_DIR}/src/contrib/*.cpp"
)

add_library(lpd_yaml STATIC "${LPD_SRC_DIR}/config/yaml_reader.cpp" ${YAML_CPP_SOURCES})
target_include_directories(lpd_yaml PRIVATE
    "${LPD_SRC_DIR}"
    "${YAML_CPP_SOURCE_DIR}/include"
    "${YAML_CPP_SOURCE_DIR}/src"
)
target_compile_definitions(lpd_yaml PRIVATE YAML_CPP_STATIC_DEFINE)
