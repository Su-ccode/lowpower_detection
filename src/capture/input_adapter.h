/**
 * @file input_adapter.h
 * @brief 公共帧入口与分发接口
 *
 * 定义 MP4 和 V4L2 共用的帧身份分配接口，以及向录像和推理分发应用自有帧的约定。
 */

#ifndef LOW_POWER_INPUT_ADAPTER_H
#define LOW_POWER_INPUT_ADAPTER_H

#include "config/app_config.h"
#include "utils/frame_buffer.h"
#include "utils/types.h"

namespace lpd {

// 单路输入的分发入口。先分流录像，再把帧交给有界推理队列。
class FrameHub {
public:
    // buffer 由 CaptureManager 或测试调用方持有，寿命覆盖输入线程。
    explicit FrameHub(FrameBuffer<ChannelFrame>* buffer) : buffer_(buffer) {}

    bool ready() const { return buffer_ != nullptr; }

    // 仅在输入线程启动前更新录像观察者。
    void setObserver(CaptureFrameObserver observer) { observer_ = std::move(observer); }

    // 发布可能等待推理队列。调用前必须归还源端借用的缓冲。
    void publish(const ChannelFrame& frame, int timeout_ms);

private:
    FrameBuffer<ChannelFrame>* buffer_;
    CaptureFrameObserver observer_;
};

// 为每路输入分配帧身份，并将公共帧交给 FrameHub。
class InputAdapter {
public:
    InputAdapter(int camera_id, std::string source_id, FrameBuffer<ChannelFrame>* buffer);

    bool ready() const { return hub_.ready(); }
    void setObserver(CaptureFrameObserver observer) { hub_.setObserver(std::move(observer)); }

    // 在一次打开或新的时间线开始时调用。frame_id 在新 epoch 从 0 重新开始。
    void beginEpoch();

    // 取下一帧身份。USB 在出队时分配，使转换失败也能在记录中定位。
    SourceFrameKey nextKey();

    // pixels 必须是应用持有的 BGR24，调用后下游可共享只读引用。
    void publish(const ChannelFrame& frame, int timeout_ms) { hub_.publish(frame, timeout_ms); }

private:
    SourceFrameKey next_;
    FrameHub hub_;
};

}  // namespace lpd

#endif  // LOW_POWER_INPUT_ADAPTER_H
