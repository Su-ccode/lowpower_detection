/**
 * @file v4l2_capture.h
 * @brief V4L2 流式采集接口
 *
 * 封装 MMAP 抓帧。调用方仅在 DQBUF 成功后至 QBUF 归还前读取驱动缓冲。
 */

#ifndef LOW_POWER_V4L2_CAPTURE_H
#define LOW_POWER_V4L2_CAPTURE_H

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace lpd {

constexpr uint32_t kMaxVideoPlanes = 4;

// 保存请求参数。fps 为 0 时保持驱动帧周期。
struct V4L2CaptureConfig {
    std::string video_node;
    uint32_t width = 1920;
    uint32_t height = 1080;
    uint32_t pixel_format = 0;
    uint32_t buffer_count = 4;
    bool set_format = true;
    int fps = 0;
};

// 借用一个驱动平面。bytes_used 包含 data_offset，mapped_length 是容量。
struct CapturedPlane {
    const uint8_t* data = nullptr;
    size_t mapped_length = 0;
    uint32_t bytes_used = 0;
    uint32_t stride = 0;
    uint32_t data_offset = 0;
    int dmabuf_fd = -1;
};

// 保存一次成功出队的驱动元数据及借用平面，归还后不能访问数据。
struct CapturedFrame {
    uint32_t buffer_index = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t pixel_format = 0;
    uint32_t plane_count = 0;
    uint32_t sequence = 0;
    int64_t timestamp_us = 0;
    int64_t recv_mono_ns = 0;
    uint32_t flags = 0;
    std::array<CapturedPlane, kMaxVideoPlanes> planes{};
};

// 管理一次设备打开、流启停及 MMAP 缓冲取还。
class V4L2Capture {
public:
    V4L2Capture() = default;
    ~V4L2Capture();

    V4L2Capture(const V4L2Capture&) = delete;
    V4L2Capture& operator=(const V4L2Capture&) = delete;

    int open(const V4L2CaptureConfig& config);
    int start();
    // 返回 0 表示成功，1 表示等待超时，负值表示设备错误。
    int dequeue(CapturedFrame* frame, int timeout_ms);
    int requeue(uint32_t buffer_index);
    void stop();
    void close();

    // 返回驱动报告帧率，无法查询时为 0。
    double fps() const { return fps_; }
    uint32_t width() const { return width_; }
    uint32_t height() const { return height_; }
    uint32_t pixelFormat() const { return pixel_format_; }
    uint32_t planeCount() const { return plane_count_; }

private:
    struct MappedPlane {
        void* address = nullptr;
        size_t length = 0;
        int dmabuf_fd = -1;
    };
    struct MappedBuffer {
        std::array<MappedPlane, kMaxVideoPlanes> planes{};
    };

    int configure(const V4L2CaptureConfig& config);
    int requestAndMapBuffers(uint32_t count);

    // 尝试导出一个 MMAP 平面，保留调用结果。导出失败仍可使用原有映射。
    int exportPlane(uint32_t index, uint32_t plane) const;
    int queueBuffer(uint32_t index);
    int ioctlRetry(unsigned long request, void* argument) const;
    bool isMplane() const;

    int fd_ = -1;
    bool streaming_ = false;
    uint32_t buf_type_ = 0;
    uint32_t width_ = 0;
    uint32_t height_ = 0;
    uint32_t pixel_format_ = 0;
    uint32_t plane_count_ = 0;
    double fps_ = 0;
    std::array<uint32_t, kMaxVideoPlanes> strides_{};
    std::vector<MappedBuffer> buffers_;
};

} // namespace lpd

#endif // LOW_POWER_V4L2_CAPTURE_H
