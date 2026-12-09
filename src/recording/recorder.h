/**
 * @file recorder.h
 * @brief MP4 录像模块 — MPP H.264 硬编码 + FFmpeg MP4 mux
 *
 * Alert 状态下接收 2×2 合成帧(1280×1080 BGR)，硬件编码保存为 MP4。
 */

#ifndef LOW_POWER_RECORDER_H
#define LOW_POWER_RECORDER_H

#include "config/app_config.h"
#include "utils/frame_buffer.h"
#include <opencv2/opencv.hpp>
#include <string>
#include <memory>
#include <thread>
#include <atomic>
#include <cstdint>
#include <chrono>
#include <optional>
#include <vector>

struct AVFormatContext;
struct AVStream;

#include "utils/mpp_encoder.h"

namespace lpd {

// 标识已写入的源帧和该帧覆盖的录像采样槽。
// 保留成功写入帧的源时间、采样槽和公共帧身份。
struct RecordedSourceFrame {
    int64_t frame_index;
    int64_t source_time_ms;
    int64_t slot;
    SourceFrameKey source_key{};
};

// 保存最近一次录像的封装结果和独立的队列计数。
struct RecordingResult {
    std::string path;
    std::vector<RecordedSourceFrame> source_frames;
    size_t packets_written = 0;
    size_t queue_capacity = 0;
    size_t queue_peak = 0;
    size_t queue_dropped = 0;
};

// 保存异步编码所需的画面和时间。接收时间用于性能统计，媒体时间用于文件回放。
struct EncodeTask {
    cv::Mat frame;
    std::chrono::steady_clock::time_point receive_time;
    std::optional<int64_t> media_time_ms;  // 传统实时录制可留空。
    std::optional<RecordedSourceFrame> source;
};

// 管理一个异步 H.264 MP4 文件。调用方串行打开、送帧和收尾。
class Recorder {
public:
    Recorder();
    ~Recorder();

    // 删除拷贝构造和赋值操作符，确保 Recorder 不能被复制。
    Recorder(const Recorder&) = delete;
    Recorder& operator=(const Recorder&) = delete;

    /// 初始化 (创建输出目录)
    bool initialize(const AppConfig& config);

    // 开启 MP4 文件。event_id 非空时使用该标识命名文件。
    bool start(const std::string& event_id = {});

    // 将合成 BGR 画面放入编码队列。若提供 media_time_ms，使用该时间生成录像 PTS。
    // source 将成功封装的包关联到采集帧和事件采样槽。
    void write(const cv::Mat& composite_frame, std::optional<int64_t> media_time_ms = std::nullopt,
               std::optional<RecordedSourceFrame> source = std::nullopt);

    /// 停止录制并保存文件
    /// @return MP4 文件路径
    std::string stop();

    // 在 stop 返回后读取，包含实际写入帧和队列峰值。
    const RecordingResult& lastResult() const { return last_result_; }

    /// 是否正在录制
    bool isRecording() const { return is_recording_; }

    /// 停止所有录制
    void stopAll();

private:
    /// 编码线程主循环
    void encodeLoop();

    AppConfig config_;
    std::string output_dir_;

    // MPP 编码器 (仅编码线程访问)
    std::unique_ptr<MppEncoder> encoder_;

    // FFmpeg muxer (仅编码线程访问)
    AVFormatContext* fmt_ctx_ = nullptr;
    AVStream* video_stream_ = nullptr;

    // 异步编码队列 + 线程
    std::unique_ptr<FrameBuffer<EncodeTask>> encode_queue_;
    std::thread encode_thread_;

    // 编码线程运行标志，停止时置 false，encodeLoop() 退出后置 true。
    std::atomic<bool> encode_running_{false};
    FrameDropPolicy drop_policy_ = FrameDropPolicy::DROP_OLDEST;

    std::string output_path_;
    RecordingResult last_result_;
    int encoder_delay_ms_ = 0;
    
    // 录像状态标志，外部线程可读写。若为 true，write() 会将画面放入编码队列；若为 false，write() 会丢弃画面。
    std::atomic<bool> is_recording_{false};
    int64_t frame_index_ = 0;
    bool write_failed_ = false;
    std::chrono::steady_clock::time_point start_time_;
};

} // namespace lpd

#endif // LOW_POWER_RECORDER_H
