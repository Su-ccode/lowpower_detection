/**
 * @file pipeline.h
 * @brief 管道调度器 — 全局 WATCH/ALERT 状态机 + 2×2 合成
 *
 * 状态机 (全局):
 *   WATCH ──任意通道有人靠近──▶ ALERT (开始 2×2 录制)
 *   ALERT ──全部通道无靠近持续 hold_time──▶ WATCH (停止录制 + 推流)
 *
 * 2×2 合成: 4 路 640×640 带框帧 → RGA imresize 640×540 tile → 拼接 1280×1080
 */

#ifndef LOW_POWER_PIPELINE_H
#define LOW_POWER_PIPELINE_H

#include "config/app_config.h"
#include "utils/types.h"
#include "capture/capture_manager.h"
#include "inference/inference_engine.h"
#include "recording/recorder.h"
#include "streaming/stream_pusher.h"
#include "streaming/file_sender.h"
#include "sensors/gyro_reader.h"

#include <memory>
#include <thread>
#include <atomic>
#include <array>
#include <chrono>
#include <cstdint>
#include <optional>

namespace lpd {

enum class PipelineState {
    WATCH,   // 低帧率监控
    ALERT,   // 高帧率报警 + 2×2 合成录像
};

// 管理采集、推理、告警和录像。推理线程串行推进运行中的告警状态。
class Pipeline {
public:
    Pipeline();
    ~Pipeline();

    Pipeline(const Pipeline&) = delete;
    Pipeline& operator=(const Pipeline&) = delete;

    bool initialize(const AppConfig& config);
    void start();
    void stop();
    void run();
    void printStats() const;

    /// 测试接口: 查询 ALERT 触发次数、生成录像和诊断统计
    int getAlertCount() const { return alert_count_; }
    PipelineState getState() const { return state_; }
    const std::vector<std::string>& getAlertFiles() const { return alert_files_; }
    int getInferResultCount() const { return infer_result_count_; }
    int getTrackFrameCount() const { return track_frame_count_; }
    int getCloseFrameCount() const { return close_frame_count_; }
    float getMaxAreaRatio() const { return max_area_ratio_; }

private:
    // 接收推理结果，更新画面，并根据配置选择对应的告警规则。
    void onInferResult(const InferResult& result);

    // 在一批推理回调结束后结算告警保持期。实时输入的录像到期也在这里检查。
    void onInferCycle();

    // 用本帧观测推进驻车事件，并按当前时间轴处理录像窗口。
    // frame_updated 表示本次回调已提供可供录像使用的画面。
    void onParkingFrame(const ParkingFrame& frame, int64_t time_ms, bool frame_updated);

    // 到达录像窗口右端时停止录制。time_ms 与录像请求使用同一时间轴。
    void finishParkingRecording(int64_t time_ms);

    /// 进入 ALERT
    void enterAlert();

    /// 退出 ALERT
    void exitAlert();

    /// 2×2 合成: 4 路 640×640 → RGA 缩放拼接 → 1280×1080
    cv::Mat composeGrid();

    /// 填充缺失通道为黑色 640×640
    static cv::Mat blackTile(int size);

    AppConfig config_;

    std::unique_ptr<CaptureManager> capture_;
    std::unique_ptr<InferenceEngine> inference_;
    std::unique_ptr<GyroReader> gyro_reader_;
    std::unique_ptr<Recorder> recorder_;
    std::unique_ptr<StreamPusher> stream_pusher_;
    std::unique_ptr<FileSender> file_sender_;

    // 全局状态
    PipelineState state_ = PipelineState::WATCH;
    // 最近一次传统告警触发的时间。整个运行期使用初始化时选定的时钟。
    std::chrono::steady_clock::duration last_trigger_time_{};
    bool use_media_clock_ = false;
    // 仅记录当前推理周期收到的媒体时间，空闲周期保留原告警时刻。
    std::optional<int64_t> cycle_media_time_ms_;
    std::optional<ParkingEvent> parking_event_;
    // 活跃驻车录像窗口的右端点。事件布防状态由 parking_event_ 独立管理。
    std::optional<int64_t> parking_recording_end_ms_;
    bool close_detected_ = false;
    bool frames_updated_ = false;
    int alert_count_ = 0;
    std::vector<std::string> alert_files_;  // 已生成的录像文件列表

    // 每路最新帧 (640×640 带框 BGR)
    std::array<cv::Mat, 4> latest_frames_;
    std::array<bool, 4> frame_ready_ = {false, false, false, false};

    // 测试诊断统计
    int infer_result_count_ = 0;
    int track_frame_count_ = 0;
    int close_frame_count_ = 0;
    float max_area_ratio_ = 0.0f;

    std::atomic<bool> running_{false};
    int channel_count_ = 0;
};

} // namespace lpd

#endif // LOW_POWER_PIPELINE_H
