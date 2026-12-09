/**
 * @file event_recorder.cpp
 * @brief 驻车事件录像实现
 *
 * 按源时间选帧，并记录事件所请求的时段、实际首末帧和采样槽覆盖。
 */

#include "recording/event_recorder.h"

#include "utils/logger.h"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <unistd.h>

namespace lpd {
namespace {

// 按 JSON 字符串规则转义文件名和事件标识。
void jsonString(std::ostream& out, const std::string& text) {
    static const char hex[] = "0123456789abcdef";
    out << '"';
    for (unsigned char c : text) {
        if (c == '"' || c == '\\') out << '\\' << c;
        else if (c < 0x20) out << "\\u00" << hex[c >> 4] << hex[c & 15];
        else out << static_cast<char>(c);
    }
    out << '"';
}

// 将成功封装的边界帧写为可关联原视频的对象。
void jsonFrame(std::ostream& out, const RecordedSourceFrame* frame) {
    if (!frame) {
        out << "null";
        return;
    }
    out << "{\"frame\":" << frame->frame_index << ",\"source_time_ms\":"
        << frame->source_time_ms << ",\"slot\":" << frame->slot
        << ",\"frame_id\":" << frame->source_key.frame_id << '}';
}

// 用和文件输入相同的解码后端检查已封装片段，返回可读帧数。
int64_t decodedFrames(const std::string& path) {
    if (path.empty()) return 0;
    cv::VideoCapture clip(path, cv::CAP_FFMPEG);
    int64_t frames = 0;
    while (clip.grab()) ++frames;
    return frames;
}

}  // namespace

EventRecorder::EventRecorder(const AppConfig& config, Recorder& recorder, bool file_source, ClipCallback on_clip)
    : recorder_(recorder), file_source_(file_source), fps_(config.output_fps),
      history_capacity_(2 * static_cast<size_t>(fps_)), output_dir_(config.output_dir),
      on_clip_(std::move(on_clip)) {}

EventRecorder::~EventRecorder() {
    stop();
}

void EventRecorder::start() {
    worker_ = std::thread(&EventRecorder::run, this);
}

void EventRecorder::pushFrame(const ChannelFrame& frame) {
    if (file_source_ && !frame.media_time_ms) return;
    std::lock_guard<std::mutex> lock(mutex_);
    // 持有 cv::Mat 引用即可。淘汰旧帧让较慢的录像分支也能保持有界。
    if (frames_.size() == history_capacity_) frames_.pop_front();
    frames_.push_back(frame);
    changed_.notify_one();
}

void EventRecorder::endSource() {
    std::lock_guard<std::mutex> lock(mutex_);
    source_ended_ = true;
    changed_.notify_one();
}

std::string EventRecorder::submit(int channel, const ParkingRecording& request) {
    using namespace std::chrono;
    std::lock_guard<std::mutex> lock(mutex_);
    const auto ticks = duration_cast<microseconds>(system_clock::now().time_since_epoch()).count();
    const auto id = "event-" + std::to_string(ticks) + "-" + std::to_string(getpid()) + "-" +
                    std::to_string(++sequence_);
    LOG_INFO("[ParkingEvent] recording frame=%lld track=%d begin_ms=%lld end_ms=%lld event_id=%s channel=%d",
             static_cast<long long>(request.frame_index), request.track_id,
             static_cast<long long>(request.begin_ms), static_cast<long long>(request.end_ms),
             id.c_str(), channel);
    events_.push_back({id, channel, request});
    changed_.notify_one();
    return id;
}

void EventRecorder::stop() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        stopping_ = true;
        changed_.notify_one();
    }
    if (worker_.joinable()) worker_.join();
}

int64_t EventRecorder::frameTime(const ChannelFrame& frame) const {
    return file_source_ ? *frame.media_time_ms : frame.capture_monotonic_ms;
}

void EventRecorder::run() {
    for (;;) {
        std::unique_lock<std::mutex> lock(mutex_);
        changed_.wait(lock, [&] { return stopping_ || !events_.empty(); });
        if (events_.empty()) return;
        const Event event = std::move(events_.front());
        events_.pop_front();
        lock.unlock();
        record(event);
    }
}

bool EventRecorder::nextFrame(const Event& event, ChannelFrame& frame, const char*& finish_reason) {
    std::unique_lock<std::mutex> lock(mutex_);
    for (;;) {
        if (!frames_.empty()) {
            const auto& key = frames_.front().source.key;
            const auto& trigger = event.request.source_key;
            if (!trigger.source_id.empty() && !key.sameEpoch(trigger)) {
                // 已排队的旧帧可淘汰。新 epoch 的帧保留给后续事件。
                if (key.source_id == trigger.source_id && key.source_epoch < trigger.source_epoch) {
                    frames_.pop_front();
                    continue;
                }
                finish_reason = "source_epoch_changed";
                return false;
            }
            if (frameTime(frames_.front()) < event.request.begin_ms) {
                frames_.pop_front();
                continue;
            }
            if (frameTime(frames_.front()) >= event.request.end_ms) {
                finish_reason = "window_end";
                LOG_INFO("[ParkingEvent] recording window ended time_ms=%lld event_id=%s",
                         static_cast<long long>(frameTime(frames_.front())), event.id.c_str());
                return false;
            }
            frame = std::move(frames_.front());
            frames_.pop_front();
            return true;
        }
        if (source_ended_ || stopping_) {
            finish_reason = source_ended_ ? "source_eof" : "shutdown";
            return false;
        }
        if (file_source_) {
            changed_.wait(lock);
        } else {
            const auto remaining = event.request.end_ms - captureClockMs();
            if (remaining <= 0) {
                finish_reason = "window_end";
                return false;
            }
            changed_.wait_for(lock, std::chrono::milliseconds(remaining));
        }
    }
}

void EventRecorder::record(const Event& event) {
    const auto& window = event.request;
    const int64_t expected_slots = ((window.end_ms - window.begin_ms) * fps_ + 999) / 1000;
    const char* finish_reason = "recorder_start_failed";
    std::string path;
    if (recorder_.start(event.id)) {
        int64_t last_slot = -1;
        ChannelFrame frame;
        while (nextFrame(event, frame, finish_reason)) {
            const auto time_ms = frameTime(frame);
            // 对齐最接近的录像采样槽。以媒体时间选帧并容纳毫秒取整误差。
            const auto slot = ((time_ms - window.begin_ms) * fps_ + 500) / 1000;
            if (slot <= last_slot || slot >= expected_slots) continue;
            last_slot = slot;
            recorder_.write(frame.frame, time_ms - window.begin_ms,
                            RecordedSourceFrame{frame.frame_index, time_ms, slot, frame.source.key});
        }
        path = recorder_.stop();
    }

    const auto& result = recorder_.lastResult();
    const auto& frames = result.source_frames;
    const auto decoded = decodedFrames(path);
    const bool playable = decoded > 0 && static_cast<size_t>(decoded) == result.packets_written;
    const bool complete = static_cast<int64_t>(frames.size()) == expected_slots;
    const char* status = playable ? (complete ? "READY" : "PARTIAL") : "FAILED";

    // 汇总实际包覆盖。首尾缺失单列，内部缺口用半开槽编号区间表示。
    const auto directory = std::filesystem::path(output_dir_) / "events";
    std::error_code error;
    std::filesystem::create_directories(directory, error);
    const auto manifest = directory / (event.id + ".json");
    const auto staging = directory / (event.id + ".tmp");
    std::ofstream out(staging);
    out << "{\n  \"event_id\":";
    jsonString(out, event.id);
    out << ",\n  \"channel\":" << event.channel << ",\n  \"track_id\":" << window.track_id
        << ",\n  \"trigger_frame\":" << window.frame_index
        << ",\n  \"source_id\":";
    jsonString(out, window.source_key.source_id);
    out << ",\n  \"camera_id\":" << window.source_key.camera_id
        << ",\n  \"source_epoch\":" << window.source_key.source_epoch
        << ",\n  \"trigger_frame_id\":" << window.source_key.frame_id
        << ",\n  \"dwell\":{\"first_ms\":" << window.first_observation_ms
        << ",\"fresh_observations\":" << window.fresh_observations
        << ",\"max_gap_ms\":" << window.max_observation_gap_ms << '}'
        << ",\n  \"time_base\":\"" << (file_source_ ? "media_ms" : "monotonic_ms") << "\""
        << ",\n  \"requested_ms\":[" << window.begin_ms << ',' << window.end_ms << ']'
        << ",\n  \"sample_fps\":" << fps_ << ",\n  \"expected_slots\":" << expected_slots
        << ",\n  \"first_frame\":";
    jsonFrame(out, frames.empty() ? nullptr : &frames.front());
    out << ",\n  \"last_frame\":";
    jsonFrame(out, frames.empty() ? nullptr : &frames.back());
    out << ",\n  \"missing_prefix_slots\":" << (frames.empty() ? expected_slots : frames.front().slot)
        << ",\n  \"missing_suffix_slots\":" << (frames.empty() ? 0 : expected_slots - frames.back().slot - 1)
        << ",\n  \"internal_gaps\":[";
    bool have_gap = false;
    for (size_t i = 1; i < frames.size(); ++i) {
        if (frames[i].slot == frames[i - 1].slot + 1) continue;
        if (have_gap) out << ',';
        out << "{\"slots\":[" << frames[i - 1].slot + 1 << ',' << frames[i].slot
            << "],\"between_source_ms\":[" << frames[i - 1].source_time_ms << ','
            << frames[i].source_time_ms << "]}";
        have_gap = true;
    }
    out << "],\n  \"packets_written\":" << result.packets_written << ",\n  \"decoded_frames\":" << decoded
        << ",\n  \"queue\":{\"capacity\":" << result.queue_capacity << ",\"peak\":" << result.queue_peak
        << ",\"dropped\":" << result.queue_dropped << "},\n  \"finish_reason\":\"" << finish_reason
        << "\",\n  \"status\":\"" << status << "\",\n  \"output_path\":";
    jsonString(out, result.path);
    out << "\n}\n";
    out.close();
    if (out) std::filesystem::rename(staging, manifest, error);
    if (!out || error) LOG_ERROR("[EventRecorder] event_id=%s 保存事件记录失败: %s", event.id.c_str(), manifest.c_str());
    LOG_INFO("[EventRecorder] event_id=%s status=%s reason=%s packets=%zu queue_capacity=%zu queue_peak=%zu queue_dropped=%zu manifest=%s",
             event.id.c_str(), status, finish_reason, result.packets_written, result.queue_capacity,
             result.queue_peak, result.queue_dropped, manifest.c_str());
    if (playable && on_clip_) on_clip_(path);
}

}  // namespace lpd
