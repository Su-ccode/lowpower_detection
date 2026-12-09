/**
 * @file test_usb_capture.cpp
 * @brief USB 纯采集测试
 *
 * 在板端执行 V4L2 MMAP 取还并输出逐帧元数据。无需解码、推理或录像。
 */

#include "capture/v4l2_capture.h"
#include "utils/frame_source.h"

#include <charconv>
#include <iostream>
#include <linux/videodev2.h>
#include <string_view>
#include <vector>

namespace {

int positiveNumber(std::string_view text) {
    int value = 0;
    const auto parsed = std::from_chars(text.data(), text.data() + text.size(), value);
    return parsed.ec == std::errc{} && parsed.ptr == text.data() + text.size() && value > 0 ? value : 0;
}

// 只保留归还缓冲之后仍可安全访问的标量和各内存平面信息。
struct Sample {
    uint32_t sequence, flags, buffer_index;
    int64_t source_us, recv_ns;
    std::array<lpd::SourcePlane, lpd::kMaxVideoPlanes> planes;
};

}  // namespace

// 采集指定帧数，遇到设备错误或连续超时则写出已取得的样本并返回非零。
int main(int argc, char** argv) {
    if (argc != 7 || std::string_view(argv[2]).size() != 4) {
        std::cerr << "Usage: " << argv[0] << " NODE FOURCC WIDTH HEIGHT FPS FRAME_COUNT\n";
        return 2;
    }
    const int width = positiveNumber(argv[3]);
    const int height = positiveNumber(argv[4]);
    const int fps = positiveNumber(argv[5]);
    const int target = positiveNumber(argv[6]);
    if (!width || !height || !fps || !target) return 2;

    const char* code = argv[2];
    lpd::V4L2CaptureConfig config;
    config.video_node = argv[1];
    config.width = width;
    config.height = height;
    config.fps = fps;
    config.pixel_format = v4l2_fourcc(code[0], code[1], code[2], code[3]);
    lpd::V4L2Capture capture;
    if (capture.open(config) != 0 || capture.start() != 0) return 1;

    const auto plane_count = capture.planeCount();
    std::vector<Sample> samples;
    int consecutive_timeouts = 0;
    int timeouts = 0;
    bool failed = false;
    while (samples.size() < static_cast<size_t>(target)) {
        lpd::CapturedFrame frame;
        const int status = capture.dequeue(&frame, 500);
        if (status == 1) {
            ++timeouts;
            if (++consecutive_timeouts < 10) continue;
            std::cerr << "capture_timeout consecutive=" << consecutive_timeouts << '\n';
            failed = true;
            break;
        }
        if (status != 0 || capture.requeue(frame.buffer_index) != 0) {
            std::cerr << "capture_failed stage=" << (status != 0 ? "dqbuf" : "qbuf") << '\n';
            failed = true;
            break;
        }
        consecutive_timeouts = 0;
        Sample sample{frame.sequence, frame.flags, frame.buffer_index, frame.timestamp_us, frame.recv_mono_ns, {}};
        for (uint32_t i = 0; i < plane_count; ++i) {
            sample.planes[i].stride = frame.planes[i].stride;
            sample.planes[i].offset = frame.planes[i].data_offset;
            sample.planes[i].bytes_used = frame.planes[i].bytes_used;
        }
        samples.push_back(sample);
    }
    capture.stop();

    // 测量期间不写逐帧日志，降低终端或重定向输出对接收节奏的影响。
    for (const auto& sample : samples) {
        std::cout << "[UsbCapture] seq=" << sample.sequence << " flags=" << sample.flags
                  << " buf=" << sample.buffer_index << " source_us=" << sample.source_us
                  << " clock=" << ((sample.flags & V4L2_BUF_FLAG_TIMESTAMP_MASK) == V4L2_BUF_FLAG_TIMESTAMP_MONOTONIC
                                       ? "v4l2_monotonic" : "v4l2_unknown")
                  << " recv_ns=" << sample.recv_ns << " planes=";
        for (uint32_t i = 0; i < plane_count; ++i) {
            const auto& plane = sample.planes[i];
            if (i > 0) std::cout << ',';
            std::cout << plane.stride << ':' << plane.offset << ':' << plane.bytes_used;
        }
        std::cout << '\n';
    }
    std::cout << "[UsbCaptureSummary] requested_frames=" << target << " captured_frames=" << samples.size()
              << " wait_timeouts=" << timeouts << '\n';
    return failed ? 1 : 0;
}
