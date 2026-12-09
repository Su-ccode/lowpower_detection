/**
 * @file input_adapter.cpp
 * @brief 公共帧入口与分发实现
 *
 * 为输入帧分配来源身份，并向录像旁路和推理队列分发应用自有帧。
 */

#include "capture/input_adapter.h"

#include "utils/frame_trace.h"
#include "utils/logger.h"
#include "utils/performance.h"

namespace lpd {

void FrameHub::publish(const ChannelFrame& frame, int timeout_ms) {
    if (!buffer_ || frame.frame.empty() || frame.frame.type() != CV_8UC3) 
        return;

    traceInputFrame("publish", frame);
    if (observer_) observer_(frame);

    if (buffer_->push(frame, timeout_ms)) 
        return;
    if (AppConfig::getInstance().recorder_frame_drop == FrameDropPolicy::DROP_OLDEST) {
        ChannelFrame old;
        if (buffer_->tryPop(old)) {
            StatsCollector::instance().recordDroppedFrame();
            traceInputFrame("queue_drop_oldest", old);
        }
        if (buffer_->push(frame, timeout_ms)) 
            return;
    }
    StatsCollector::instance().recordDroppedFrame();
    traceInputFrame("queue_drop_current", frame);
    LOG_WARN("[FrameHub] ch%d 推理队列未接收帧 frame=%lld", frame.channel_id,
             static_cast<long long>(frame.frame_index));
}

InputAdapter::InputAdapter(int camera_id, std::string source_id, FrameBuffer<ChannelFrame>* buffer)
    : next_{std::move(source_id), camera_id, 0, 0}, hub_(buffer) {}

void InputAdapter::beginEpoch() {
    ++next_.source_epoch;
    next_.frame_id = 0;
}

SourceFrameKey InputAdapter::nextKey() {
    auto key = next_;
    ++next_.frame_id;
    return key;
}

}  // namespace lpd
