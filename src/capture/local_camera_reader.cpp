/**
 * @file local_camera_reader.cpp
 * @brief V4L2 本地摄像头读取器实现
 *
 * 采集并转换 V4L2 帧，在归还驱动缓冲后发布应用自有图像。
 */

#include "capture/local_camera_reader.h"
#include "capture/rga_convert.h"
#include "utils/logger.h"
#include "utils/frame_trace.h"
#include "utils/performance.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <linux/videodev2.h>

namespace lpd {

namespace {

// 负责一次成功出队对应的归还。提前返回或转换异常也要归还同一个 buffer index。
class CaptureLease {
public:
    CaptureLease(V4L2Capture& capture, uint32_t index) : capture_(capture), index_(index) {}
    ~CaptureLease() { if (active_) release(); }
    CaptureLease(const CaptureLease&) = delete;
    CaptureLease& operator=(const CaptureLease&) = delete;

    int release() {
        active_ = false;
        return capture_.requeue(index_);
    }

private:
    V4L2Capture& capture_;
    uint32_t index_;
    bool active_ = true;
};

}  // namespace

LocalCameraReader::LocalCameraReader(int channel_id, const AppConfig::CameraConfig& cam_config,
                                     FrameBuffer<ChannelFrame>* output_buffer)
    : channel_id_(channel_id), cam_config_(cam_config),
      adapter_(channel_id, (cam_config.mode == CaptureMode::USB_CAMERA ? "usb:" : "mipi:") +
                           std::to_string(channel_id), output_buffer) {
}

LocalCameraReader::~LocalCameraReader() {
    stop();
}

uint32_t LocalCameraReader::pixelFormat() const {
    std::string lower = cam_config_.pixel_format;
    std::transform(lower.begin(), lower.end(), lower.begin(), ::tolower);
    if (lower == "nv12") return V4L2_PIX_FMT_NV12;
    if (lower == "yuyv" || lower == "yuy2") return V4L2_PIX_FMT_YUYV;
    if (lower == "bgr24" || lower == "bgr3") return V4L2_PIX_FMT_BGR24;
    if (lower == "mjpg" || lower == "mjpeg") return V4L2_PIX_FMT_MJPEG;
    return 0;
}

bool LocalCameraReader::openNode(const std::string& node) {
    V4L2CaptureConfig cfg;
    cfg.video_node = node;
    cfg.width = static_cast<uint32_t>(cam_config_.width);
    cfg.height = static_cast<uint32_t>(cam_config_.height);
    cfg.pixel_format = pixelFormat();
    cfg.buffer_count = static_cast<uint32_t>(cam_config_.buffer_count);
    cfg.set_format = cam_config_.set_format;
    cfg.fps = cam_config_.fps;
    if (!cfg.pixel_format) {
        LOG_ERROR("[LocalCameraReader] 不支持配置的格式 %s", cam_config_.pixel_format.c_str());
        return false;
    }

    LOG_INFO("[LocalCameraReader] ch%d 尝试打开 %s", channel_id_, node.c_str());
    if (capture_.open(cfg) != 0) {
        capture_.close();
        return false;
    }
    const auto negotiated = capture_.pixelFormat();
    if (negotiated != V4L2_PIX_FMT_YUYV && negotiated != V4L2_PIX_FMT_NV12 &&
        negotiated != V4L2_PIX_FMT_BGR24 && negotiated != V4L2_PIX_FMT_MJPEG) {
        LOG_ERROR("[LocalCameraReader] 协商的格式 %#x 无转换实现", negotiated);
        capture_.close();
        return false;
    }
    if (capture_.start() != 0) {
        capture_.close();
        return false;
    }

    width_ = static_cast<int>(capture_.width());
    height_ = static_cast<int>(capture_.height());
    fps_ = capture_.fps();
    cam_config_.url = node;
    LOG_INFO("[LocalCameraReader] ch%d 已打开 %s %dx%d negotiated_fps=%.3f fourcc=%#x",
             channel_id_, node.c_str(), width_, height_, fps_, negotiated);
    return true;
}

bool LocalCameraReader::open() {
    if (!adapter_.ready()) return false;

    if (openNode(cam_config_.url)) return true;

    if (cam_config_.mode == CaptureMode::MIPI_CAMERA && cam_config_.mipi_fallback) {
        for (const auto& node : cam_config_.fallback_nodes) {
            if (node == cam_config_.url) continue;
            if (openNode(node)) return true;
        }
    }

    LOG_ERROR("[LocalCameraReader] ch%d 打开 V4L2 摄像头失败: %s",
              channel_id_, cam_config_.url.c_str());
    return false;
}

void LocalCameraReader::start() {
    if (running_.load() || thread_.joinable()) return;
    adapter_.beginEpoch();
    stop_flag_.store(false);
    running_.store(true);
    thread_ = std::thread(&LocalCameraReader::runLoop, this);
}

void LocalCameraReader::stop() {
    stop_flag_.store(true);
    running_.store(false);
    if (thread_.joinable()) thread_.join();
    capture_.close();
}

void LocalCameraReader::runLoop() {
    const int output_w = width_ > 0 ? width_ : cam_config_.width;
    const int output_h = height_ > 0 ? height_ : cam_config_.height;

    if (workspace_.ensure(static_cast<uint32_t>(output_w), static_cast<uint32_t>(output_h)) != 0) {
        LOG_ERROR("[LocalCameraReader] ch%d BGR 工作区准备失败", channel_id_);
        running_.store(false);
        return;
    }

    while (!stop_flag_.load()) {
        ScopedTimer timer([](double ms) {
            StatsCollector::instance().recordCaptureLatency(0, ms);
        });

        CapturedFrame captured;
        int ret = capture_.dequeue(&captured, 100);
        if (ret == 1) continue;
        if (ret < 0) {
            LOG_WARN("[LocalCameraReader] ch%d dequeue 失败，结束本次采集", channel_id_);
            break;
        }

        CaptureLease lease(capture_, captured.buffer_index);
        ChannelFrame cf;
        cf.channel_id = channel_id_;
        cf.frame_index = frame_index_++;
        cf.capture_monotonic_ms = captured.recv_mono_ns / 1000000;
        cf.timestamp_ms = captured.timestamp_us > 0 ? captured.timestamp_us / 1000 : cf.capture_monotonic_ms;
        auto& source = cf.source;
        source.key = adapter_.nextKey();
        source.recv_mono_ns = captured.recv_mono_ns;
        if (captured.timestamp_us > 0) source.timestamp_us = captured.timestamp_us;
        source.driver_sequence = captured.sequence;
        source.buffer_index = captured.buffer_index;
        source.driver_flags = captured.flags;
        source.clock = (captured.flags & V4L2_BUF_FLAG_TIMESTAMP_MASK) == V4L2_BUF_FLAG_TIMESTAMP_MONOTONIC
                           ? SourceClock::V4L2_MONOTONIC : SourceClock::V4L2_UNKNOWN;
        source.width = captured.width;
        source.height = captured.height;
        source.fourcc = captured.pixel_format;
        source.plane_count = captured.plane_count;
        for (uint32_t i = 0; i < captured.plane_count; ++i) {
            const auto& plane = captured.planes[i];
            source.planes[i] = {captured.pixel_format == V4L2_PIX_FMT_MJPEG ? 0 : plane.stride,
                                plane.data_offset, plane.bytes_used};
        }
        traceInputFrame("dqbuf", cf);

        const char* backend = "-";
        try {
            BgrFrame bgr = workspace_.makeFrame(captured.sequence, captured.timestamp_us);
            if (!(captured.flags & V4L2_BUF_FLAG_ERROR) &&
                convertCapturedFrameToBgr(captured, &bgr, &backend) == 0 &&
                applyBgrTransform(&bgr, cam_config_.mirror, cam_config_.rotation) == 0) {
                const cv::Mat view(static_cast<int>(bgr.height), static_cast<int>(bgr.width), CV_8UC3,
                                   bgr.data, bgr.stride);
                cf.frame = view.clone();
                traceInputFrame("handoff_owned", cf, "ok", backend);
            }
        } catch (const cv::Exception& error) {
            LOG_WARN("[LocalCameraReader] ch%d 帧转换异常 sequence=%u: %s",
                     channel_id_, captured.sequence, error.what());
        }

        // 自有副本建立后即可归还。录像旁路和等待推理队列都在 QBUF 之后执行。
        const int returned = lease.release();
        traceInputFrame("qbuf", cf, returned == 0 ? "ok" : "error");
        if (returned != 0) break;
        if (cf.frame.empty()) {
            traceInputFrame("convert_drop", cf);
            LOG_WARN("[LocalCameraReader] ch%d 帧转换失败 sequence=%u", channel_id_, captured.sequence);
        } else if (!stop_flag_.load()) {
            // UVC 实时输入遇到慢消费者时按配置淘汰帧，保持采集线程可继续出队。
            adapter_.publish(cf, cam_config_.mode == CaptureMode::USB_CAMERA ? 0 : 100);
        }
    }

    running_.store(false);
    LOG_INFO("[LocalCameraReader] ch%d 退出", channel_id_);
}

} // namespace lpd
