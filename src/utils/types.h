/**
 * @file types.h
 * @brief 公共数据结构定义 — 所有模块共享
 *
 * 定义 Track、ProximityState、BehaviorResult 等核心数据结构，
 * 以及模块间通信用的 ChannelFrame、InferResult、StreamTask。
 */

#ifndef LOW_POWER_TYPES_H
#define LOW_POWER_TYPES_H

#include "analysis/parking_event.h"
#include "utils/frame_source.h"

#include <opencv2/opencv.hpp>
#include <string>
#include <vector>
#include <map>
#include <optional>
#include <functional>
#include <chrono>
#include <cstdint>

namespace lpd {

// ================================================================
// 检测与跟踪
// ================================================================

/// 单条跟踪结果 (对应 Python Track)
struct Track {
    int track_id = 0;
    float x1 = 0.0f, y1 = 0.0f, x2 = 0.0f, y2 = 0.0f;
    float confidence = 0.0f;

    float width()  const { return x2 - x1; }
    float height() const { return y2 - y1; }
    float area()   const { return width() * height(); }
    float cx()     const { return (x1 + x2) * 0.5f; }
    float cy()     const { return (y1 + y2) * 0.5f; }
};

// ================================================================
// 靠近判断
// ================================================================

/// 单个人物的靠近状态 (对应 Python ProximityState)
struct ProximityState {
    int track_id = 0;
    float area_ratio = 0.0f;       // bbox 面积 / 帧面积 (0.0 ~ 1.0)
    bool is_close = false;          // area_ratio >= 阈值
    float approach_speed = 0.0f;    // 面积变化率 (正=靠近, 负=远离)
};

// ================================================================
// 行为分析
// ================================================================

/// 单个 track 的行为分析结果 (对应 Python BehaviorResult)
struct BehaviorResult {
    int track_id = 0;
    std::string label;              // "approaching"|"departing"|"close"|"stationary"|"lingering"|"detected"
    float confidence = 0.0f;
};

// ================================================================
// 模块间通信
// ================================================================

/// 采集解码模块 → 推理模块 的数据包
struct ChannelFrame {
    int channel_id = 0;
    cv::Mat frame;                  // BGR 图像 (cv::Mat 引用计数, 轻量拷贝)
    int64_t timestamp_ms = 0;       // 兼容旧消费者；新代码使用 source 中带时钟域的时间。
    int64_t frame_index = 0;        // 帧序号 (单调递增)
    // 文件首帧起算的媒体时间，循环回放时继续累计。实时输入留空。
    std::optional<int64_t> media_time_ms;
    // 实时驻车的采集时钟。触发与录像共用该帧时间。
    int64_t capture_monotonic_ms = 0;
    // USB 和 MP4 的公共身份、时间与原始布局。frame 持有解码后的 BGR24 内存。
    FrameSource source;
};

// 从采集线程分流同一帧。观察者应只暂存画面引用，避免阻塞采集。
using CaptureFrameObserver = std::function<void(const ChannelFrame&)>;

// 返回与现场录像到期检查共用的单调时钟毫秒读数。
inline int64_t captureClockMs() {
    return captureClockNs() / 1000000;
}

/// 推理模块输出 (供 Pipeline 使用)
struct InferResult {
    int channel_id = 0;
    cv::Mat frame;                               // 标记后的原始帧
    std::vector<Track> tracks;                   // 检测+跟踪结果
    std::map<int, ProximityState> proximity_states;  // key=track_id
    std::map<int, BehaviorResult> behaviors;    // key=track_id
    bool alert_triggered = false;                // 是否触发了 ALERT
    int64_t timestamp_ms = 0;
    // 沿用本帧的媒体时间。缓存推理时，时间仍指向当前帧。
    std::optional<int64_t> media_time_ms;
    // 驻车模式下的逐帧观测，携带新鲜度和原图坐标。
    std::optional<ParkingFrame> parking_frame;
};

/// 推流任务 (Pipeline → 推流线程)
struct StreamTask {
    int channel_id = 0;
    std::string file_path;          // MP4 文件路径
    int64_t timestamp_ms = 0;
};

} // namespace lpd

#endif // LOW_POWER_TYPES_H
