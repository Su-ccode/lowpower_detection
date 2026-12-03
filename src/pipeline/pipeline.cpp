/**
 * @file pipeline.cpp
 * @brief Pipeline 全局状态机 + 2×2 合成实现
 *
 * 调度传统告警与可选的驻车规则，进入 ALERT 后合成画面并写入 MP4。
 * WATCH: 轮询推理结果，检查任意通道是否有人靠近
 * ALERT: RGA 2×2 合成 1280×1080 → MPP 编码 → MP4 录制
 */

#include "pipeline/pipeline.h"
#include "utils/rga_helper.h"
#include "utils/logger.h"
#include "utils/performance.h"

#include <chrono>
#include <string_view>
#include <sys/stat.h>
#include <utility>

namespace lpd {
namespace {

// 返回实时驻车观测与录像截止时间共用的单调时钟读数。
int64_t monotonicMs() {
    using namespace std::chrono;
    return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}

} // namespace

Pipeline::Pipeline() = default;

Pipeline::~Pipeline() {
    stop();
}

bool Pipeline::initialize(const AppConfig& config) {
    config_ = config;
    LOG_INFO("Pipeline 初始化中...");
    if (config.parking_event.enabled) {
        if (config.cameraCount() != 1 || !config.parking_event.valid()) {
            LOG_ERROR("驻车事件需要单路输入、有效的原图关注区和正数时长");
            return false;
        }
        parking_event_.emplace(config.parking_event);
        const auto& p = config.parking_event;
        LOG_INFO("驻车事件 parked=%s zone=[%d,%d,%d,%d] dwell_ms=%d max_gap_ms=%d clip_ms=%d",
                 p.parked ? "true" : "false", p.left, p.top, p.right, p.bottom,
                 p.dwell_ms, p.max_gap_ms, p.clip_ms);
    }

    // 1. 采集模块
    capture_ = std::make_unique<CaptureManager>();
    if (!capture_->initialize(config)) {
        LOG_ERROR("CaptureManager 初始化失败");
        return false;
    }
    channel_count_ = capture_->getChannelCount();
    if (channel_count_ > static_cast<int>(latest_frames_.size())) {
        LOG_ERROR("2×2 录像最多支持 %zu 路，当前配置 %d 路", latest_frames_.size(), channel_count_);
        return false;
    }
    LOG_INFO("  [OK] CaptureManager (%d channels)", channel_count_);
    // 单路文件沿用源时间。传统告警若还依赖实时陀螺仪，则使用本机时钟。
    use_media_clock_ = channel_count_ == 1 && config.cameras.front().mode == CaptureMode::FILE_MP4 &&
                       (parking_event_ || !config.gyro_enabled);
    if (use_media_clock_) LOG_INFO("单路 MP4 告警按源媒体时间计时");

    // 2. 推理模块
    inference_ = std::make_unique<InferenceEngine>();
    if (!inference_->initialize(config)) {
        LOG_ERROR("InferenceEngine 初始化失败");
        return false;
    }
    inference_->setResultCallback([this](const InferResult& r) {
        onInferResult(r);
    });
    inference_->setCycleCallback([this] { onInferCycle(); });
    LOG_INFO("  [OK] InferenceEngine");

    // 3. 六轴传感器 (陀螺仪晃动检测)
    gyro_reader_ = std::make_unique<GyroReader>();
    {
        GyroReader::Config gyro_cfg;
        gyro_cfg.enabled           = config.gyro_enabled;
        gyro_cfg.shake_threshold_dps = config.gyro_shake_threshold;
        gyro_cfg.shake_confirm_ms  = config.gyro_shake_confirm_ms;
        gyro_cfg.shake_quiet_ms    = config.gyro_shake_quiet_ms;
        gyro_cfg.gyro_device       = config.gyro_device;
        gyro_cfg.misc_device       = config.gyro_misc_device;
        gyro_cfg.calib_sysfs       = config.gyro_calib_sysfs;
        if (!gyro_reader_->initialize(gyro_cfg)) {
            LOG_ERROR("GyroReader 初始化失败");
            return false;
        }
    }
    LOG_INFO("  [OK] GyroReader (enabled=%s)", config.gyro_enabled ? "true" : "false");

    // 4. 录像模块
    recorder_ = std::make_unique<Recorder>();
    if (!recorder_->initialize(config)) {
        LOG_ERROR("Recorder 初始化失败");
        return false;
    }
    LOG_INFO("  [OK] Recorder");

    // 5. 推流模块
    stream_pusher_ = std::make_unique<StreamPusher>();
    if (!stream_pusher_->initialize(config)) {
        LOG_ERROR("StreamPusher 初始化失败");
        return false;
    }
    LOG_INFO("  [OK] StreamPusher");

    // 6. TCP 文件传输服务
    if (config.enable_file_sender) {
        file_sender_ = std::make_unique<FileSender>();
        if (!file_sender_->initialize(config)) {
            LOG_ERROR("FileSender 初始化失败");
            return false;
        }
        LOG_INFO("  [OK] FileSender (port=%d)", config.file_sender_port);
    }

    LOG_INFO("Pipeline 初始化完成");
    return true;
}

void Pipeline::start() {
    running_ = true;
    StatsCollector::instance().enterWatch();  // 初始状态为 WATCH
    stream_pusher_->start();
    capture_->startAll();
    inference_->start(capture_.get());
    if (gyro_reader_) gyro_reader_->start();
    if (file_sender_)  file_sender_->start();
    LOG_INFO("Pipeline 所有子模块已启动");
}

void Pipeline::stop() {
    running_ = false;
    LOG_INFO("Pipeline 停止中...");

    // 停采集和推理后再收尾，避免在途回调开启或写入另一段录像。
    if (capture_)       capture_->stopAll();
    if (inference_)     inference_->stop();
    if (state_ == PipelineState::ALERT) exitAlert();
    parking_recording_end_ms_.reset();

    // 4. 停陀螺仪
    if (gyro_reader_)   gyro_reader_->stop();

    // 5. 停录像和推流
    if (recorder_)      recorder_->stopAll();
    if (stream_pusher_) stream_pusher_->stop();

    // 6. 最后停 FileSender (发 Bye 通知客户端优雅退出)
    if (file_sender_)   file_sender_->stop();

    LOG_INFO("Pipeline 已停止");
}

void Pipeline::run() {
    while (running_) {
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
    }
}

void Pipeline::printStats() const {
    LOG_INFO("========== Pipeline 统计 ==========");
    LOG_INFO("  Channel count: %d", channel_count_);
    LOG_INFO("  Alert count: %d", alert_count_);
    LOG_INFO("  State: %s", (state_ == PipelineState::WATCH) ? "WATCH" : "ALERT");
    LOG_INFO("====================================");
}

// ================================================================
// 推理结果回调
// ================================================================

void Pipeline::onInferResult(const InferResult& result) {
    if (!running_) return;
    int ch = result.channel_id;
    if (ch < 0 || ch >= channel_count_) return;

    infer_result_count_++;
    if (!result.tracks.empty()) 
        track_frame_count_++;
    for (const auto& kv : result.proximity_states) {
        if (kv.second.area_ratio > max_area_ratio_) {
            max_area_ratio_ = kv.second.area_ratio;
        }
        if (kv.second.is_close) {
            close_frame_count_++;
            break;
        }
    }

    // 存储最新帧
    if (!result.frame.empty()) {
        latest_frames_[ch] = result.frame;
        frame_ready_[ch] = true;
        frames_updated_ = true;
    }
    // 驻车模式把当前观测直接交给状态机。文件观测须携带源时间。
    if (parking_event_) {
        if (result.parking_frame && (!use_media_clock_ || result.media_time_ms)) {
            const int64_t time_ms = use_media_clock_ ? *result.media_time_ms : monotonicMs();
            onParkingFrame(*result.parking_frame, time_ms, !result.frame.empty());
        }
        return;
    }
    close_detected_ |= result.alert_triggered;
    if (use_media_clock_) cycle_media_time_ms_ = result.media_time_ms;
}

void Pipeline::onInferCycle() {
    if (!running_) return;
    const bool updated = std::exchange(frames_updated_, false);
    // 实时输入断帧时，已有录像仍按单调时钟到期。文件模式由后续画面推进。
    if (parking_event_) {
        if (!use_media_clock_) finishParkingRecording(monotonicMs());
        return;
    }
    const bool close = std::exchange(close_detected_, false);
    // 取用本轮帧时间。没有新帧时，文件告警的保持期暂停推进。
    const auto media_time_ms = std::exchange(cycle_media_time_ms_, std::nullopt);
    if (use_media_clock_ && !media_time_ms) return;

    const bool shaking = (updated || state_ == PipelineState::ALERT) &&
                         gyro_reader_ && gyro_reader_->isEnabled() && gyro_reader_->isShaking();
    using namespace std::chrono;
    const auto now = media_time_ms
        ? duration_cast<steady_clock::duration>(milliseconds(*media_time_ms))
        : steady_clock::now().time_since_epoch();

    if (close || shaking) {
        last_trigger_time_ = now;
        if (state_ == PipelineState::WATCH) {
            if (media_time_ms) LOG_INFO("回放进入告警 media_time_ms=%lld", static_cast<long long>(*media_time_ms));
            enterAlert();
        }
    }
    if (state_ != PipelineState::ALERT) return;

    if (updated && recorder_->isRecording()) {
        recorder_->write(composeGrid());
    }
    if (!close && !shaking &&
        now - last_trigger_time_ >= milliseconds(config_.alert_hold_time_ms)) {
        if (media_time_ms) LOG_INFO("回放退出告警 media_time_ms=%lld", static_cast<long long>(*media_time_ms));
        exitAlert();
    }
}

void Pipeline::onParkingFrame(const ParkingFrame& frame, int64_t time_ms, bool frame_updated) {
    // 先处理窗口结束，再判断当前帧。边界帧属于后续时间窗口。
    finishParkingRecording(time_ms);
    const auto result = parking_event_->observe(config_.parking_event.parked, time_ms, frame);
    const auto frame_index = static_cast<long long>(frame.index);
    const auto timestamp = static_cast<long long>(time_ms);
    if (result.before != result.after || frame.freshness == ParkingFreshness::FAILED ||
        std::string_view(result.reason) == "observation_gap") {
        LOG_INFO("[ParkingEvent] frame=%lld time_ms=%lld %s→%s reason=%s",
                 frame_index, timestamp, parkingStateName(result.before),
                 parkingStateName(result.after), result.reason);
    } else {
        LOG_DEBUG("[ParkingEvent] frame=%lld time_ms=%lld state=%s reason=%s",
                  frame_index, timestamp, parkingStateName(result.after), result.reason);
    }
    if (result.recording) {
        const auto& clip = *result.recording;
        LOG_INFO("[ParkingEvent] recording frame=%lld track=%d begin_ms=%lld end_ms=%lld",
                 frame_index, clip.track_id, static_cast<long long>(clip.begin_ms),
                 static_cast<long long>(clip.end_ms));
        parking_recording_end_ms_ = clip.end_ms;
        enterAlert();
    }
    // 录制区间内的画面继续入队，文件回放用媒体时间写入录像 PTS。
    if (parking_recording_end_ms_ && frame_updated && recorder_->isRecording()) {
        const auto media_time_ms = use_media_clock_ ? std::optional<int64_t>{time_ms} : std::nullopt;
        recorder_->write(composeGrid(), media_time_ms);
    }
}

void Pipeline::finishParkingRecording(int64_t time_ms) {
    if (!parking_recording_end_ms_ || time_ms < *parking_recording_end_ms_) return;
    LOG_INFO("[ParkingEvent] recording window ended time_ms=%lld", static_cast<long long>(time_ms));
    parking_recording_end_ms_.reset();
    exitAlert();
}

// ================================================================
// 状态转换
// ================================================================

void Pipeline::enterAlert() {
    state_ = PipelineState::ALERT;
    alert_count_++;

    // 通知推理引擎切换到 ALERT 跳帧策略
    if (inference_) inference_->setAlertMode(true);
    StatsCollector::instance().enterAlert();

    LOG_INFO("========================================");
    LOG_INFO("WATCH → ALERT (第 %d 次触发)", alert_count_);
    LOG_INFO("开始 2×2 合成录像...");
    LOG_INFO("========================================");

    if (!recorder_->start()) LOG_ERROR("告警已触发，录像启动失败");
}

void Pipeline::exitAlert() {
    state_ = PipelineState::WATCH;

    // 通知推理引擎切换回 WATCH 跳帧策略
    if (inference_) inference_->setAlertMode(false);
    StatsCollector::instance().enterWatch();

    std::string saved_path = recorder_->stop();

    // 记录生成的录像文件 (供测试查询)
    if (!saved_path.empty()) {
        alert_files_.push_back(saved_path);
    }

    LOG_INFO("========================================");
    LOG_INFO("ALERT → WATCH");
    if (!saved_path.empty()) LOG_INFO("录像已保存: %s", saved_path.c_str());
    LOG_INFO("========================================");

    // 提交推流任务
    if (!saved_path.empty() && config_.enable_rtmp) {
        StreamTask task;
        task.channel_id = 0;
        task.file_path = saved_path;
        task.timestamp_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::system_clock::now().time_since_epoch()).count();
        if (!stream_pusher_->pushTask(task))
            LOG_WARN("推流任务提交失败");
        else
            LOG_INFO("推流任务已提交: %s", saved_path.c_str());
    }

    // TCP 文件发送 (新增)
    if (!saved_path.empty() && file_sender_ && file_sender_->isRunning()) {
        file_sender_->sendFile(saved_path);
        LOG_INFO("文件发送任务已提交: %s", saved_path.c_str());
    }
}

// ================================================================
// 2×2 合成: 640×640×4 → 1280×1080
// ================================================================

cv::Mat Pipeline::composeGrid() {
    const int tile_w = 640;
    const int tile_h = 540;
    const int out_w  = 1280;
    const int out_h  = 1080;

    cv::Mat composite(out_h, out_w, CV_8UC3, cv::Scalar(0, 0, 0));

    RgaHelper& rga = RgaHelper::get();

    for (int i = 0; i < channel_count_; ++i) {
        // 缺失通道填黑色
        cv::Mat src;
        if (frame_ready_[i] && !latest_frames_[i].empty()) {
            src = latest_frames_[i];
        } else {
            src = blackTile(config_.img_size);
        }

        cv::Mat tile(tile_h, tile_w, CV_8UC3);

        // RGA resize 640×640 → 640×540
        bool rga_ok = false;
        if (rga.isAvailable()) {
            rga_ok = rga.resize(src, tile);
        }

        if (!rga_ok) {
            cv::resize(src, tile, cv::Size(tile_w, tile_h));
        }

        // 放入 2×2 网格: row=i/2, col=i%2
        int row = i / 2, col = i % 2;
        int x = col * tile_w, y = row * tile_h;
        tile.copyTo(composite(cv::Rect(x, y, tile_w, tile_h)));
    }

    return composite;
}

cv::Mat Pipeline::blackTile(int size) {
    static cv::Mat black(size, size, CV_8UC3, cv::Scalar(0, 0, 0));
    return black;
}

} // namespace lpd
