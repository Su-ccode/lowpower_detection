/**
 * @file file_reader.cpp
 * @brief MP4 文件读取器实现 — OpenCV VideoCapture 读取本地 MP4
 *
 * 保留媒体时间和本机单调接收时间，并将应用自有的 BGR 帧发布到公共入口。
 */

#include "capture/file_reader.h"
#include "config/app_config.h"
#include "utils/logger.h"
#include "utils/frame_trace.h"
#include "utils/performance.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <thread>

namespace lpd {

FileReader::FileReader(int channel_id, const std::string& file_path,
                       int target_fps, FrameBuffer<ChannelFrame>* output_buffer,
                       bool loop)
    : channel_id_(channel_id), file_path_(file_path),
      target_fps_(target_fps), loop_(loop),
      adapter_(channel_id, "mp4:" + std::to_string(channel_id), output_buffer) {
}

FileReader::~FileReader() {
    stop();
}

bool FileReader::open() {
    if (!adapter_.ready()) return false;
    cap_.open(file_path_);
    if (!cap_.isOpened()) {
        LOG_ERROR("[FileReader] ch%d 无法打开文件: %s", channel_id_, file_path_.c_str());
        return false;
    }

    width_  = static_cast<int>(cap_.get(cv::CAP_PROP_FRAME_WIDTH));
    height_ = static_cast<int>(cap_.get(cv::CAP_PROP_FRAME_HEIGHT));
    source_fps_ = cap_.get(cv::CAP_PROP_FPS);
    if (!std::isfinite(source_fps_) || source_fps_ <= 0) {
        LOG_WARN("[FileReader] ch%d 源帧率不可用，缺失的媒体时间按 25 fps 估算", channel_id_);
        source_fps_ = 25.0;
    }
    // 变速只影响送帧节奏，估算帧时间时仍使用源帧率。
    fps_ = target_fps_ > 0 ? static_cast<double>(target_fps_) : source_fps_;

    LOG_INFO("[FileReader] ch%d 已打开 %dx%d source_fps=%.3f replay_fps=%.3f backend=%s path=%s",
             channel_id_, width_, height_, source_fps_, fps_, cap_.getBackendName().c_str(), file_path_.c_str());
    return true;
}

void FileReader::start() {
    if (running_.load() || thread_.joinable() || !cap_.isOpened()) return;
    adapter_.beginEpoch();
    stop_flag_.store(false);
    running_.store(true);
    thread_ = std::thread(&FileReader::runLoop, this);
}

void FileReader::stop() {
    stop_flag_.store(true);
    running_.store(false);
    if (thread_.joinable()) thread_.join();
    if (cap_.isOpened()) cap_.release();
}

void FileReader::runLoop() {
    using namespace std::chrono;
    auto frame_interval = milliseconds(static_cast<int64_t>(1000.0 / fps_));
    auto last_frame_time = steady_clock::now();
    const double source_frame_interval_ms = 1000.0 / source_fps_;
    double pass_start_ms = 0.0;
    double media_time_ms = 0.0;
    int64_t frames_in_pass = 0;
    std::optional<double> first_position_ms;
    std::optional<double> last_position_ms;
    bool warned_estimate = false;

    while (!stop_flag_.load()) {
        ScopedTimer timer([](double ms) {
            StatsCollector::instance().recordCaptureLatency(0, ms);
        });

        cv::Mat frame;
        if (!cap_.read(frame)) {
            if (loop_ && frames_in_pass > 0 && cap_.set(cv::CAP_PROP_POS_FRAMES, 0)) {
                LOG_INFO("[FileReader] ch%d 文件播完, 循环从头播放", channel_id_);
                // 下一轮承接本轮末帧，让下游状态机看到连续的时间轴。
                pass_start_ms = media_time_ms + source_frame_interval_ms;
                frames_in_pass = 0;
                first_position_ms.reset();
                last_position_ms.reset();
                adapter_.beginEpoch();
                continue;
            }
            LOG_INFO("[FileReader] ch%d 文件播完, 停止 (decoded_frames=%lld)",
                     channel_id_, static_cast<long long>(frame_index_));
            if (eof_observer_) eof_observer_();
            break;
        }

        if (frame.empty()) continue;
        const int64_t recv_ns = captureClockNs();

        // 取刚解码帧的呈现时间。部分后端会在时间戳缺失时重复返回 0。
        const double position_ms = cap_.get(cv::CAP_PROP_POS_MSEC);
        const bool has_position = std::isfinite(position_ms) && position_ms >= 0.0 &&
                                  (!last_position_ms || position_ms > *last_position_ms);
        if (has_position) {
            if (!first_position_ms) {
                // 对齐本轮首帧。此前若有估算帧，则保留它们已推进的时间。
                first_position_ms = position_ms - frames_in_pass * source_frame_interval_ms;
            }
            // 恢复有效时间戳时，维持此前已提交的媒体时间顺序。
            media_time_ms = std::max(media_time_ms, pass_start_ms + (position_ms - *first_position_ms));
            last_position_ms = position_ms;
        } else {
            media_time_ms = frames_in_pass == 0 ? pass_start_ms : media_time_ms + source_frame_interval_ms;
            if (!warned_estimate) {
                LOG_WARN("[FileReader] ch%d frame=%lld 呈现时间不可用，按源帧率 %.3f fps 估算",
                         channel_id_, static_cast<long long>(frame_index_), source_fps_);
                warned_estimate = true;
            }
        }
        ++frames_in_pass;

        // 帧率控制
        auto now = steady_clock::now();
        auto elapsed = duration_cast<milliseconds>(now - last_frame_time);
        if (elapsed < frame_interval) {
            std::this_thread::sleep_for(frame_interval - elapsed);
        }
        last_frame_time = steady_clock::now();

        ChannelFrame cf;
        cf.channel_id   = channel_id_;
        cf.frame        = frame.clone();
        cf.timestamp_ms = duration_cast<milliseconds>(
            system_clock::now().time_since_epoch()).count();
        cf.frame_index  = frame_index_++;
        cf.media_time_ms = std::llround(media_time_ms);
        cf.capture_monotonic_ms = recv_ns / 1000000;
        cf.source.key = adapter_.nextKey();
        cf.source.recv_mono_ns = recv_ns;
        cf.source.clock = has_position ? SourceClock::MEDIA_POSITION : SourceClock::MEDIA_ESTIMATED;
        cf.source.timestamp_us = std::llround((has_position ? position_ms : media_time_ms - pass_start_ms) * 1000);
        traceInputFrame("decode", cf);
        if (!stop_flag_.load()) adapter_.publish(cf, 500);
    }

    running_.store(false);
    LOG_INFO("[FileReader] ch%d 退出", channel_id_);
}

} // namespace lpd
