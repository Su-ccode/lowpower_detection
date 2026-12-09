# @file CMakeLists.txt
# @brief 端侧检测项目的构建入口
#
# 配置检测主程序、模块测试和板端安装文件。

cmake_minimum_required(VERSION 3.10)
project(low_power_detection VERSION 1.0.0 LANGUAGES CXX)

# ================= 编译选项 =================
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -pthread")
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
set(CMAKE_EXE_LINKER_FLAGS "${CMAKE_EXE_LINKER_FLAGS} -Wl,--allow-shlib-undefined")

# 默认 Release，可通过 -DCMAKE_BUILD_TYPE=Debug 覆盖
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release)
endif()
set(CMAKE_CXX_FLAGS_RELEASE "-O2 -DNDEBUG")
set(CMAKE_CXX_FLAGS_DEBUG   "-O0 -g")

message(STATUS "Build type: ${CMAKE_BUILD_TYPE}")

# ================= 路径配置 =================
set(PROJECT_ROOT ${CMAKE_CURRENT_SOURCE_DIR})
set(PROJECT_SRC_DIR ${PROJECT_ROOT}/src)

# 三方库根目录 (支持环境变量覆盖)
set(THIRD_PARTY_ROOT "${PROJECT_ROOT}/thirdparty"
    CACHE PATH "Third-party libraries root")

# ================= 依赖查找 =================
# -- RKNN --
set(RKNN_PATH "$ENV{RKNN_API_PATH}" CACHE PATH "RKNN API path")
if(NOT RKNN_PATH)
    set(RKNN_PATH "${THIRD_PARTY_ROOT}/rknn")
endif()
if(NOT EXISTS "${RKNN_PATH}/include/rknn_api.h")
    message(FATAL_ERROR "RKNN not found at ${RKNN_PATH}. Set RKNN_API_PATH/RKNN_PATH or create thirdparty/rknn/")
endif()
set(LIB_RKNN_RT  "${RKNN_PATH}/lib/librknnrt.so")
set(LIB_RKNN_API "${RKNN_PATH}/lib/librknn_api.so")

# -- MPP --
set(MPP_PATH "$ENV{MPP_PATH}" CACHE PATH "Rockchip MPP path")
if(NOT MPP_PATH)
    set(MPP_PATH "${THIRD_PARTY_ROOT}/mpp")
endif()
if(NOT EXISTS "${MPP_PATH}/include/rockchip/rk_mpi.h")
    message(FATAL_ERROR "MPP not found at ${MPP_PATH}. Set MPP_PATH or create thirdparty/mpp/")
endif()
set(LIB_MPP "${MPP_PATH}/lib/librockchip_mpp.so")

# -- RGA --
set(RGA_PATH "$ENV{RGA_PATH}" CACHE PATH "Rockchip RGA path")
if(NOT RGA_PATH)
    set(RGA_PATH "${THIRD_PARTY_ROOT}/rga")
endif()
if(NOT EXISTS "${RGA_PATH}/include/im2d.h")
    message(FATAL_ERROR "RGA not found at ${RGA_PATH}. Set RGA_PATH or create thirdparty/rga/")
endif()
set(LIB_RGA "${RGA_PATH}/lib/librga.so")

# -- FFmpeg --
set(FFMPEG_PATH "$ENV{FFMPEG_ROOT}" CACHE PATH "FFmpeg lite path")
if(NOT FFMPEG_PATH)
    set(FFMPEG_PATH "${THIRD_PARTY_ROOT}/ffmpeg-lite")
endif()
if(NOT EXISTS "${FFMPEG_PATH}/include/libavformat/avformat.h")
    message(FATAL_ERROR "FFmpeg not found at ${FFMPEG_PATH}. Set FFMPEG_ROOT/FFMPEG_PATH or create thirdparty/ffmpeg-lite/")
endif()

# -- OpenCV --
set(OPENCV_PATH "$ENV{OPENCV_ROOT}" CACHE PATH "OpenCV path")
if(NOT OPENCV_PATH)
    set(OPENCV_PATH "${THIRD_PARTY_ROOT}/opencv4-1")
endif()
if(NOT EXISTS "${OPENCV_PATH}/include/opencv4/opencv2/opencv.hpp")
    message(FATAL_ERROR "OpenCV not found at ${OPENCV_PATH}. Set OPENCV_ROOT/OPENCV_PATH or create thirdparty/opencv4-1/")
endif()
file(GLOB OPENCV_LIBS "${OPENCV_PATH}/lib/libopencv_core.so")
file(GLOB OPENCV_IMGPROC "${OPENCV_PATH}/lib/libopencv_imgproc.so")
file(GLOB OPENCV_VIDEOIO "${OPENCV_PATH}/lib/libopencv_videoio.so")
list(APPEND OPENCV_LIBS ${OPENCV_IMGPROC} ${OPENCV_VIDEOIO})

# ================= 头文件路径 =================
include_directories(
    ${PROJECT_ROOT}
    ${PROJECT_SRC_DIR}
    ${PROJECT_ROOT}/thirdparty/stb_image
    ${RKNN_PATH}/include
    ${MPP_PATH}/include
    ${RGA_PATH}/include
    ${FFMPEG_PATH}/include
    ${OPENCV_PATH}/include
    ${OPENCV_PATH}/include/opencv4
)

# ================= YAML 配置依赖 =================
set(LPD_YAML_READER_SOURCE "${PROJECT_SRC_DIR}/config/yaml_reader.cpp")
set(LPD_YAML_LIBRARY "" CACHE FILEPATH "Path to a compatible prebuilt LPD YAML archive")
if(LPD_YAML_LIBRARY OR CMAKE_SYSTEM_PROCESSOR MATCHES "^(aarch64|arm64)$")
    if(NOT LPD_YAML_LIBRARY)
        set(LPD_YAML_LIBRARY "${PROJECT_ROOT}/thirdparty/yaml-cpp/liblpd_yaml.a")
    endif()
    if(NOT EXISTS "${LPD_YAML_LIBRARY}")
        message(FATAL_ERROR "YAML static library not found: ${LPD_YAML_LIBRARY}")
    endif()
    add_library(lpd_yaml STATIC IMPORTED)
    set_target_properties(lpd_yaml PROPERTIES IMPORTED_LOCATION "${LPD_YAML_LIBRARY}")
else()
    # Native configuration tests can use the host's yaml-cpp development package.
    find_package(yaml-cpp CONFIG REQUIRED)
    add_library(lpd_yaml STATIC "${LPD_YAML_READER_SOURCE}")
    target_link_libraries(lpd_yaml PRIVATE yaml-cpp::yaml-cpp)
endif()

# ================= 源文件 =================
set(LPD_CONFIG_SOURCES
    ${PROJECT_SRC_DIR}/config/app_config.cpp
    ${PROJECT_SRC_DIR}/config/app_config_yaml.cpp
)
add_library(lpd_config STATIC ${LPD_CONFIG_SOURCES})
target_link_libraries(lpd_config PRIVATE lpd_yaml)

# 递归收集 src/ 下所有 .cpp 文件
file(GLOB_RECURSE SRC_SOURCES
    ${PROJECT_SRC_DIR}/*.cpp
)
list(REMOVE_ITEM SRC_SOURCES ${LPD_CONFIG_SOURCES} "${LPD_YAML_READER_SOURCE}")
message(STATUS "Sources: ${SRC_SOURCES}")

# ================= 构建目标 =================
add_executable(low_power_detection ${SRC_SOURCES})

# ================= 链接库 =================
target_link_libraries(low_power_detection
    lpd_config

    # FFmpeg
    ${FFMPEG_PATH}/lib/libavcodec.so
    ${FFMPEG_PATH}/lib/libavformat.so
    ${FFMPEG_PATH}/lib/libavutil.so

    # OpenCV
    ${OPENCV_LIBS}

    # Rockchip
    ${LIB_MPP}
    ${LIB_RGA}
    ${LIB_RKNN_API}
    ${LIB_RKNN_RT}

    # 系统
    pthread
    dl
)

# ================= RPATH =================
set_target_properties(low_power_detection PROPERTIES
    BUILD_RPATH "${FFMPEG_PATH}/lib;${OPENCV_PATH}/lib;${RKNN_PATH}/lib;${MPP_PATH}/lib;${RGA_PATH}/lib"
    INSTALL_RPATH "${FFMPEG_PATH}/lib;${OPENCV_PATH}/lib;${RKNN_PATH}/lib;${MPP_PATH}/lib;${RGA_PATH}/lib"
)

# ================= 测试 =================
option(BUILD_TESTS "Build module tests" OFF)
if(BUILD_TESTS)
    message(STATUS "Tests: ENABLED")
    enable_testing()
    add_subdirectory(test)
else()
    message(STATUS "Tests: disabled (use -DBUILD_TESTS=ON to enable)")
endif()

# ================= 安装 =================
install(TARGETS low_power_detection DESTINATION bin)
# 将驻车示例与其他配置一起发布，板端可直接用 -c 选择。
install(FILES config/default.yaml config/mp4.yaml config/mp4_one.yaml config/parking_mp4.yaml
              config/parking_usb_exp_d.yaml
        DESTINATION etc/low_power_detection)
install(FILES thirdparty/licenses/yaml-cpp-LICENSE DESTINATION share/low_power_detection/licenses)
install(DIRECTORY models/ DESTINATION share/low_power_detection/models
        FILES_MATCHING PATTERN "*.rknn")

message(STATUS "============================================")
message(STATUS "  Low Power Detection - Build Configuration")
message(STATUS "  Platform: ${CMAKE_SYSTEM_NAME} ${CMAKE_SYSTEM_PROCESSOR}")
message(STATUS "  Source:   ${PROJECT_SRC_DIR}")
message(STATUS "  RKNN:     ${RKNN_PATH}")
message(STATUS "  MPP:      ${MPP_PATH}")
message(STATUS "  RGA:      ${RGA_PATH}")
message(STATUS "  FFmpeg:   ${FFMPEG_PATH}")
message(STATUS "  OpenCV:   ${OPENCV_PATH}")
message(STATUS "============================================")
