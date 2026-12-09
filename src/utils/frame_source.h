/**
 * @file frame_source.h
 * @brief 公共帧来源元数据
 *
 * 定义帧身份、源时间戳及其时钟域、本机接收时间和原始缓冲的平面布局。
 */

#ifndef LOW_POWER_FRAME_SOURCE_H
#define LOW_POWER_FRAME_SOURCE_H

#include <array>
#include <chrono>
#include <cstdint>
#include <optional>
#include <string>

namespace lpd {

// 帧号只在本次打开或回放轮次内有效。日志按 source_id、epoch、frame_id 关联。
struct SourceFrameKey {
    std::string source_id;
    int camera_id = -1;
    uint64_t source_epoch = 0;
    uint64_t frame_id = 0;

    bool sameEpoch(const SourceFrameKey& other) const {
        return source_id == other.source_id && camera_id == other.camera_id &&
               source_epoch == other.source_epoch;
    }
};

// 描述时间的来源。V4L2 的未知时钟不能与本机单调时间相减。
enum class SourceClock { UNKNOWN, MEDIA_POSITION, MEDIA_ESTIMATED, V4L2_MONOTONIC, V4L2_UNKNOWN };

// 描述采集缓冲中一个内存平面。压缩负载的 stride 为 0。
struct SourcePlane {
    uint32_t stride = 0;
    uint32_t offset = 0;
    uint32_t bytes_used = 0;
};

// 保留可用于诊断的原始布局和时间，无指向驱动内存的引用。
struct FrameSource {
    SourceFrameKey key;
    SourceClock clock = SourceClock::UNKNOWN;
    std::optional<int64_t> timestamp_us;
    int64_t recv_mono_ns = 0;
    std::optional<uint32_t> driver_sequence;
    std::optional<uint32_t> buffer_index;
    uint32_t driver_flags = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t fourcc = 0;
    uint32_t plane_count = 0;
    std::array<SourcePlane, 4> planes{};
};

// 读取与现有实时驻车时钟相同的本机单调时钟，精度保留到纳秒。
inline int64_t captureClockNs() {
    using namespace std::chrono;
    return duration_cast<nanoseconds>(steady_clock::now().time_since_epoch()).count();
}

}  // namespace lpd

#endif  // LOW_POWER_FRAME_SOURCE_H
