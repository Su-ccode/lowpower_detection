/**
 * @file local_camera_reader.h
 * @brief V4L2 本地摄像头读取器
 *
 * 管理本地摄像头采集线程、驱动缓冲取还及公共帧发布。
 */

#ifndef LOW_POWER_LOCAL_CAMERA_READER_H
#define LOW_POWER_LOCAL_CAMERA_READER_H

#include "capture/bgr_frame.h"
#include "capture/v4l2_capture.h"
#include "config/app_config.h"
#include "capture/input_adapter.h"
#include "utils/types.h"

#include <atomic>
#include <utility>
#include <cstdint>
#include <string>
#include <thread>

namespace lpd {

// 将一个 V4L2 设备转换成公共帧，并管理采集线程寿命。
class LocalCameraReader {
public:
    LocalCameraReader(int channel_id, const AppConfig::CameraConfig& cam_config,
                      FrameBuffer<ChannelFrame>* output_buffer);
    ~LocalCameraReader();

    LocalCameraReader(const LocalCameraReader&) = delete;
    LocalCameraReader& operator=(const LocalCameraReader&) = delete;

    bool open();
    void start();
    void stop();

    bool isRunning() const { return running_.load(); }
    int getWidth() const { return width_; }
    int getHeight() const { return height_; }
    double getFps() const { return fps_; }

    // 在采集开始前设置帧旁路，FrameHub 在采集线程执行旁路回调。
    void setFrameObserver(CaptureFrameObserver observer) { adapter_.setObserver(std::move(observer)); }

private:
    bool openNode(const std::string& node);
    void runLoop();
    uint32_t pixelFormat() const;

    int channel_id_ = 0;
    AppConfig::CameraConfig cam_config_;
    InputAdapter adapter_;

    V4L2Capture capture_;
    BgrWorkspace workspace_;

    std::atomic<bool> running_{false};
    std::atomic<bool> stop_flag_{false};
    std::thread thread_;

    int width_ = 0;
    int height_ = 0;
    double fps_ = 0;
    int64_t frame_index_ = 0;
};

} // namespace lpd

#endif // LOW_POWER_LOCAL_CAMERA_READER_H
