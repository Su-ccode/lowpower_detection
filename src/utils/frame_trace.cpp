/**
 * @file frame_trace.cpp
 * @brief 逐帧日志实现
 *
 * 记录帧身份、时钟、缓冲取还和处理阶段，供实验 D 与事件清单关联。
 */

#include "utils/frame_trace.h"

#include "utils/experiment_options.h"
#include "utils/logger.h"

#include <sstream>

namespace lpd {

const char* sourceClockName(SourceClock clock) {
    switch (clock) {
        case SourceClock::MEDIA_POSITION: return "media_position";
        case SourceClock::MEDIA_ESTIMATED: return "media_estimated";
        case SourceClock::V4L2_MONOTONIC: return "v4l2_monotonic";
        case SourceClock::V4L2_UNKNOWN: return "v4l2_unknown";
        default: return "unknown";
    }
}

bool frameTraceEnabled() {
    static const bool enabled = experimentOption("LPD_INPUT_TRACE") > 0;
    return enabled;
}

void traceInputFrame(const char* stage, const ChannelFrame& frame, const char* result, const char* module) {
    if (!frameTraceEnabled() || frame.source.key.source_id.empty()) return;
    const auto& source = frame.source;
    const auto& key = source.key;
    const int64_t timeline = frame.media_time_ms.value_or(frame.capture_monotonic_ms);
    std::ostringstream planes;
    for (uint32_t i = 0; i < source.plane_count; ++i) {
        if (i) planes << ',';
        const auto& plane = source.planes[i];
        planes << plane.stride << ':' << plane.offset << ':' << plane.bytes_used;
    }
    LOG_INFO("[FrameTrace] stage=%s source_id=%s camera_id=%d source_epoch=%llu frame_id=%llu index=%lld "
             "recv_ns=%lld trace_ns=%lld source_us=%lld clock=%s timeline_ms=%lld "
             "width=%d height=%d format=%s stride=%zu owner=%s result=%s module=%s "
             "seq=%lld buf=%lld flags=%#x raw_wh=%ux%u raw_fourcc=%#x planes=%s",
             stage, key.source_id.c_str(), key.camera_id, static_cast<unsigned long long>(key.source_epoch),
             static_cast<unsigned long long>(key.frame_id), static_cast<long long>(frame.frame_index),
             static_cast<long long>(source.recv_mono_ns), static_cast<long long>(captureClockNs()),
             static_cast<long long>(source.timestamp_us.value_or(-1)), sourceClockName(source.clock),
             static_cast<long long>(timeline), frame.frame.cols, frame.frame.rows,
             frame.frame.empty() ? "-" : "BGR24", frame.frame.empty() ? size_t{0} : frame.frame.step[0],
             frame.frame.empty() ? "-" : "app_refcount", result, module,
             source.driver_sequence ? static_cast<long long>(*source.driver_sequence) : -1LL,
             source.buffer_index ? static_cast<long long>(*source.buffer_index) : -1LL,
             source.driver_flags, source.width, source.height, source.fourcc,
             source.plane_count ? planes.str().c_str() : "-");
}

}  // namespace lpd
