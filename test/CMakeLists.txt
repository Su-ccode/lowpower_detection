# @file CMakeLists.txt
# @brief 模块测试的构建入口
#
# 注册模块测试、压力测试和参数扫描程序，并设置它们的源码和依赖。

# ================================================================
# Test CMakeLists.txt — 模块测试 / 压力测试 / 超参数扫描
#
# 用法:
#   cd build && cmake .. -DBUILD_TESTS=ON && make -j$(nproc)
#
# 模块测试:
#   ./test_capture <mp4_file> [frames]
#   ./test_encoder [w] [h] [frames] [bitrate]
#   ./test_inference <model.rknn> [mp4_file] [frames]
#   ./test_recorder [frames] [w] [h]
#   ./test_tcp_sender [port] [clips_dir]
#
# 压力测试:
#   ./test_capture_stress <mp4_file> [channels] [duration_sec]
#   ./test_encoder_stress [frames] [w] [h] [bitrate_kbps]
#
# 超参数扫描:
#   ./test_param_sweep <mp4_file> [max_combinations]
# ================================================================

# 收集项目源文件 (排除 main.cpp)
file(GLOB_RECURSE LPD_LIB_SOURCES ${PROJECT_SRC_DIR}/*.cpp)
list(REMOVE_ITEM LPD_LIB_SOURCES "${PROJECT_SRC_DIR}/main.cpp" ${LPD_CONFIG_SOURCES} "${LPD_YAML_READER_SOURCE}")

include_directories(${CMAKE_CURRENT_SOURCE_DIR})

# 公共链接库
set(TEST_COMMON_LIBS
    lpd_config
    ${FFMPEG_PATH}/lib/libavcodec.so
    ${FFMPEG_PATH}/lib/libavformat.so
    ${FFMPEG_PATH}/lib/libavutil.so
    ${OPENCV_LIBS}
    ${LIB_MPP}
    ${LIB_RGA}
    ${LIB_RKNN_API}
    ${LIB_RKNN_RT}
    pthread dl
)

set(TEST_COMMON_RPATH
    "${FFMPEG_PATH}/lib;${OPENCV_PATH}/lib;${RKNN_PATH}/lib;${MPP_PATH}/lib;${RGA_PATH}/lib"
)

# 辅助宏: 添加测试可执行文件
macro(add_lpd_test name)
    add_executable(${name} ${name}.cpp ${LPD_LIB_SOURCES})
    target_link_libraries(${name} ${TEST_COMMON_LIBS})
    set_target_properties(${name} PROPERTIES BUILD_RPATH "${TEST_COMMON_RPATH}")
endmacro()

# ================================================================
# 模块测试
# ================================================================
add_executable(test_config test_config.cpp)
target_link_libraries(test_config PRIVATE lpd_config)
add_test(NAME config COMMAND test_config "${PROJECT_ROOT}/config")

# 驻车状态机测试只编译规则模块，可独立验证观测序列。
add_executable(test_parking_event test_parking_event.cpp ${PROJECT_SRC_DIR}/analysis/parking_event.cpp)
add_test(NAME parking_event COMMAND test_parking_event)

# 纯采集探针不链接模型、解码或录像模块。
add_executable(test_usb_capture test_usb_capture.cpp ${PROJECT_SRC_DIR}/capture/v4l2_capture.cpp)

# 文件适配回归可在 CPU 环境使用真实固定 MP4，验证帧身份、节流和回绕。
add_executable(test_file_adapter test_file_adapter.cpp
    ${PROJECT_SRC_DIR}/capture/file_reader.cpp
    ${PROJECT_SRC_DIR}/capture/input_adapter.cpp
    ${PROJECT_SRC_DIR}/utils/frame_trace.cpp)
target_link_libraries(test_file_adapter PRIVATE lpd_config ${OPENCV_LIBS})
set_target_properties(test_file_adapter PROPERTIES BUILD_RPATH "${TEST_COMMON_RPATH}")

add_lpd_test(test_capture)
add_lpd_test(test_encoder)
add_lpd_test(test_inference)
target_link_libraries(test_inference "${OPENCV_PATH}/lib/libopencv_imgcodecs.so")
add_lpd_test(test_recorder)
add_lpd_test(test_tcp_sender)

# ================================================================
# 压力测试
# ================================================================
add_lpd_test(test_capture_stress)
add_lpd_test(test_encoder_stress)

# ================================================================
# 超参数扫描 (集成测试)
# ================================================================
add_lpd_test(test_param_sweep)

message(STATUS "=== Test Targets ===")
message(STATUS "  Module:   test_capture | test_encoder | test_inference | test_recorder | test_tcp_sender")
message(STATUS "  Stress:   test_capture_stress | test_encoder_stress")
message(STATUS "  Sweep:    test_param_sweep")
