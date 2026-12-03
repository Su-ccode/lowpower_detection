/**
 * @file recorder.cpp
 * @brief 录像模块 — MPP H.264 硬编码 + FFmpeg MP4 mux
 *
 * ALERT 时接收 1280×1080 合成帧，硬件编码保存为 MP4。
 */

#include "recording/recorder.h"
#include "utils/mpp_encoder.h"
#include "utils/logger.h"
#include "utils/experiment_options.h"
#include "utils/performance.h"

#include <cstdio>
#include <cstring>
#include <chrono>
#include <ctime>
#include <filesystem>

extern "C" {
#include <libavformat/avformat.h>
#include <libavcodec/avcodec.h>
}

namespace lpd {

static bool createOutputDirectory(const std::filesystem::path& path) {
    std::error_code error;

    // std::filesystem::create_directories() 会在目录已存在时返回 false，但不报错。
    std::filesystem::create_directories(path, error);
    if (!error) 
        return true;
    LOG_ERROR("[Recorder] 创建录像目录失败: %s (%s)", path.string().c_str(), error.message().c_str());
    
    return false;
}

Recorder::Recorder() = default;

Recorder::~Recorder() {
    stop();
}

bool Recorder::initialize(const AppConfig& config) {
    if (config.recording_queue_capacity <= 0 || config.output_fps <= 0) return false;
    config_ = config;
    output_dir_ = config.output_dir;
    drop_policy_ = config.recorder_frame_drop;
    encoder_delay_ms_ = config.parking_event.enabled ? experimentOption("LPD_W04_ENCODER_DELAY_MS") : 0;

    if (!createOutputDirectory(output_dir_)) 
        return false;

    LOG_INFO("[Recorder] 初始化完成, 输出目录: %s, 丢帧策略: %s", output_dir_.c_str(),
             drop_policy_ == FrameDropPolicy::DROP_OLDEST ? "drop_oldest" : "drop_newest");
    return true;
}

bool Recorder::start(const std::string& event_id) {
    if (is_recording_) {
        LOG_WARN("[Recorder] 已在录制中");
        return false;
    }

    last_result_ = {};
    last_result_.queue_capacity = config_.recording_queue_capacity;

    int w = config_.output_width;   // 1280
    int h = config_.output_height;  // 1080
    int fps = config_.output_fps;

    // 按录制开始时的本地日期归档。
    const auto now = std::chrono::system_clock::now();
    const auto seconds = std::chrono::floor<std::chrono::seconds>(now);
    const auto timestamp = std::chrono::system_clock::to_time_t(seconds);
    const auto microseconds = std::chrono::duration_cast<std::chrono::microseconds>(now - seconds);
    std::tm tm_buf{};
#ifdef _WIN32
    if (localtime_s(&tm_buf, &timestamp) != 0) return false;
#else
    if (!localtime_r(&timestamp, &tm_buf)) return false;
#endif
    char day[16];
    char date_time[32];
    if (!std::strftime(day, sizeof(day), "%Y-%m-%d", &tm_buf) ||
        !std::strftime(date_time, sizeof(date_time), "%Y%m%d_%H%M%S", &tm_buf)) {
        return false;
    }
    
    const auto day_directory = std::filesystem::path(output_dir_) / day;
    if (!createOutputDirectory(day_directory)) return false;
    char filename[64];
    std::snprintf(filename, sizeof(filename), "alert_%s_%06lld.mp4", date_time,
                  static_cast<long long>(microseconds.count()));
    output_path_ = (day_directory / (event_id.empty() ? filename : event_id + ".mp4")).string();
    last_result_.path = output_path_;

    // 初始化 MPP 编码器
    encoder_ = std::make_unique<MppEncoder>();
    if (encoder_->init(w, h, fps, config_.stream_bitrate, 264) < 0) {
        LOG_ERROR("[Recorder] MPP 编码器初始化失败");
        encoder_.reset();
        return false;
    }

    // 初始化 FFmpeg MP4 muxer
    avformat_alloc_output_context2(&fmt_ctx_, nullptr, "mp4", output_path_.c_str());
    if (!fmt_ctx_) {
        LOG_ERROR("[Recorder] 创建 MP4 输出上下文失败");
        encoder_.reset();
        return false;
    }

    AVStream* stream = avformat_new_stream(fmt_ctx_, nullptr);
    if (!stream) {
        LOG_ERROR("[Recorder] 创建视频流失败");
        avformat_free_context(fmt_ctx_);
        fmt_ctx_ = nullptr;
        encoder_.reset();
        return false;
    }
    stream->codecpar->codec_type = AVMEDIA_TYPE_VIDEO;
    stream->codecpar->codec_id   = AV_CODEC_ID_H264;
    stream->codecpar->width      = w;
    stream->codecpar->height     = h;
    stream->time_base            = {1, fps * 1000};
    video_stream_ = stream;

    // 获取 MPP 编码器 extradata (SPS/PPS)
    uint8_t header[1024];
    int header_size = sizeof(header);
    if (encoder_->getHeader(header, &header_size) == 0 && header_size > 0) {
        stream->codecpar->extradata = static_cast<uint8_t*>(av_mallocz(header_size + AV_INPUT_BUFFER_PADDING_SIZE));
        memcpy(stream->codecpar->extradata, header, header_size);
        stream->codecpar->extradata_size = header_size;
    }

    if (!(fmt_ctx_->oformat->flags & AVFMT_NOFILE)) {
        if (avio_open(&fmt_ctx_->pb, output_path_.c_str(), AVIO_FLAG_WRITE) < 0) {
            LOG_ERROR("[Recorder] 无法打开输出文件: %s", output_path_.c_str());
            avformat_free_context(fmt_ctx_);
            fmt_ctx_ = nullptr;
            encoder_.reset();
            return false;
        }
    }

    if (avformat_write_header(fmt_ctx_, nullptr) < 0) {
        LOG_ERROR("[Recorder] 写 MP4 头失败");
        avio_closep(&fmt_ctx_->pb);
        avformat_free_context(fmt_ctx_);
        fmt_ctx_ = nullptr;
        encoder_.reset();
        return false;
    }

    is_recording_ = true;
    frame_index_ = 0;
    write_failed_ = false;
    start_time_ = std::chrono::steady_clock::now();

    // 每次录像单独统计编码队列的容量、峰值和丢弃。
    encode_queue_ = std::make_unique<FrameBuffer<EncodeTask>>(last_result_.queue_capacity, "encode_queue");
    encode_running_.store(true);
    encode_thread_ = std::thread(&Recorder::encodeLoop, this);

    LOG_INFO("[Recorder] 开始录制: %s (%dx%d %dfps)", output_path_.c_str(), w, h, fps);
    return true;
}

void Recorder::write(const cv::Mat& composite_frame, std::optional<int64_t> media_time_ms,
                     std::optional<RecordedSourceFrame> source) {
    if (!is_recording_ || !encode_queue_ || composite_frame.empty()) return;
    const auto receive_time = std::chrono::steady_clock::now();

    int w = config_.output_width;
    int h = config_.output_height;

    // Resize（如有需要）在推理线程完成，减轻编码线程负担
    cv::Mat frame_to_encode;
    if (composite_frame.cols != w || composite_frame.rows != h) {
        cv::resize(composite_frame, frame_to_encode, cv::Size(w, h));
    } else {
        frame_to_encode = composite_frame;
    }

    // 克隆帧数据（调用方持有临时对象，共享 cv::Mat 内部 buffer 会导致竞争）
    EncodeTask task;
    task.frame = frame_to_encode.clone();
    task.receive_time = receive_time;
    task.media_time_ms = media_time_ms;
    task.source = source;

    // 超时后按策略丢帧。逐次记录实际弹出或拒绝，统计覆盖缺口。
    if (encode_queue_->push(std::move(task), 10)) return;
    if (drop_policy_ == FrameDropPolicy::DROP_OLDEST) {
        EncodeTask old;
        if (encode_queue_->tryPop(old)) ++last_result_.queue_dropped;
        if (encode_queue_->push(std::move(task), 10)) return;
    }
    ++last_result_.queue_dropped;
    LOG_DEBUG("[Recorder] 编码队列拒绝当前帧 frame=%lld", source ? static_cast<long long>(source->frame_index) : -1LL);
}

// ================================================================
// 编码线程主循环
// ================================================================

void Recorder::encodeLoop() {
    int w = config_.output_width;
    int h = config_.output_height;
    const AVRational microseconds{1, 1000000};
    int64_t first_pts = 0;
    int64_t last_dts = AV_NOPTS_VALUE;

    EncodeTask task;
    while (encode_queue_->waitAndPop(task)) {  // shutdown + empty → false
        if (task.frame.empty() || !encoder_ || write_failed_) continue;
        // 测试时在编码消费者侧施加背压，默认直接进入硬件编码。
        if (encoder_delay_ms_ > 0) std::this_thread::sleep_for(std::chrono::milliseconds(encoder_delay_ms_));

        // MPP 硬件编码 (在独立线程中安全阻塞)
        uint8_t pkt_buf[1024 * 1024];  // 1MB
        int pkt_size = sizeof(pkt_buf);
        // MP4 回放的输出时间戳随源帧推进。实时录制沿用相对接收时间。
        const auto pts = task.media_time_ms
            ? *task.media_time_ms * 1000
            : std::chrono::duration_cast<std::chrono::microseconds>(task.receive_time - start_time_).count();
        int64_t packet_pts;
        int ret = encoder_->encodeFrame(task.frame.data, w, h, pkt_buf, &pkt_size, 0, pts, &packet_pts);

        if (ret == 0 && pkt_size > 0) {
            // 包装为 AVPacket 并写入 MP4
            AVPacket pkt;
            av_init_packet(&pkt);
            pkt.data         = pkt_buf;
            pkt.size         = pkt_size;
            pkt.stream_index = video_stream_->index;
            // 以第一个编码包为原点，片段的时间轴从 0 开始。
            if (frame_index_ == 0) first_pts = packet_pts;
            pkt.pts          = packet_pts - first_pts;
            pkt.dts          = pkt.pts;
            pkt.duration     = av_rescale_q(1, {1, config_.output_fps}, microseconds);

            av_packet_rescale_ts(&pkt, microseconds, video_stream_->time_base);
            // 两个采样可能在 MP4 时基下落入同一个 tick。
            if (last_dts != AV_NOPTS_VALUE && pkt.dts <= last_dts) {
                pkt.dts = last_dts + 1;
                pkt.pts = pkt.dts;
            }
            last_dts = pkt.dts;
            const int write_result = av_interleaved_write_frame(fmt_ctx_, &pkt);
            if (write_result < 0) {
                LOG_ERROR("[Recorder] 写视频包失败: %d (%s)", write_result, output_path_.c_str());
                write_failed_ = true;
                continue;
            }
            frame_index_++;
            // 同步 MPP 输出包携带输入帧 PTS，匹配后才确认该采样槽已落盘。
            if (task.source && packet_pts == pts) last_result_.source_frames.push_back(*task.source);

            // 统计录制延迟: 收到帧 → MP4 封装完成
            auto now = std::chrono::steady_clock::now();
            double latency_ms = std::chrono::duration<double, std::milli>(
                now - task.receive_time).count();
            StatsCollector::instance().recordRecordLatency(latency_ms);
        }
    }

    LOG_INFO("[Recorder] 编码线程退出 (已编码 %lld 帧)", (long long)frame_index_);
}

std::string Recorder::stop() {
    if (!is_recording_) return "";

    // 1. 关闭编码队列 → 唤醒编码线程处理剩余帧后退出
    if (encode_queue_) {
        encode_queue_->shutdown();
    }

    // 2. 等待编码线程退出（它会处理完队列中剩余帧）
    if (encode_thread_.joinable()) {
        encode_thread_.join();
    }
    if (encode_queue_) last_result_.queue_peak = encode_queue_->peakSize();
    last_result_.packets_written = frame_index_;
    encode_queue_.reset();

    // 3. 释放 MPP 编码器 (内部会刷新缓冲区)
    encoder_.reset();

    // 4. 关闭 FFmpeg muxer
    if (fmt_ctx_) {
        const int trailer_result = av_write_trailer(fmt_ctx_);
        const int close_result = (fmt_ctx_->oformat->flags & AVFMT_NOFILE)
            ? 0 : avio_closep(&fmt_ctx_->pb);
        if (trailer_result < 0 || close_result < 0) {
            LOG_ERROR("[Recorder] MP4 收尾失败: trailer=%d close=%d (%s)",
                      trailer_result, close_result, output_path_.c_str());
            write_failed_ = true;
        }
        avformat_free_context(fmt_ctx_);
        fmt_ctx_ = nullptr;
    }

    is_recording_ = false;
    std::string path = output_path_;
    output_path_.clear();
    if (frame_index_ == 0) {
        std::error_code error;
        std::filesystem::remove(path, error);
        LOG_WARN("[Recorder] 录像无有效帧: %s", path.c_str());
        return "";
    }
    if (write_failed_) return "";
    LOG_INFO("[Recorder] 录制完成: %s (%lld frames)", path.c_str(), (long long)frame_index_);
    return path;
}

void Recorder::stopAll() {
    if (is_recording_) stop();
}

} // namespace lpd
