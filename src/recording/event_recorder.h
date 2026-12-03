// 管理驻车录像的独立取帧、编码窗口和事件结果。
#ifndef LOW_POWER_EVENT_RECORDER_H
#define LOW_POWER_EVENT_RECORDER_H

#include "analysis/parking_event.h"
#include "recording/recorder.h"
#include "utils/types.h"

#include <condition_variable>
#include <deque>
#include <functional>
#include <mutex>
#include <thread>

namespace lpd {

// 在专用线程中从采集旁路选帧，复用 Recorder 封装 MP4。调用方先关闭
// 采集和推理，再停止本对象，使所有已提交事件完成收尾。
class EventRecorder {
public:
    using ClipCallback = std::function<void(const std::string&)>;

    // 借用已初始化的 Recorder，文件模式按源时间推进，实时模式按采集时钟推进。
    EventRecorder(const AppConfig& config, Recorder& recorder, bool file_source, ClipCallback on_clip);
    ~EventRecorder();

    // 启动专用录像线程。调用方应先启动本对象，再启动采集。
    void start();

    // 暂存一帧用于选帧。短历史可覆盖推理返回前已经到达的触发帧。
    void pushFrame(const ChannelFrame& frame);

    // 通知文件帧流到达 EOF。之后到达的录像请求仍可读取已缓存的尾部画面。
    void endSource();

    // 提交录像窗口并返回唯一事件 ID。触发日志和录像路径使用同一标识。
    std::string submit(int channel, const ParkingRecording& request);

    // 停止接收并等待已提交的事件排空及写入最终记录。
    void stop();

private:
    // 将事件标识、来源通道和判定模块提交的时间窗口交给录像线程。
    struct Event {
        std::string id;
        int channel;
        ParkingRecording request;
    };

    // 消费事件队列。一次处理一个窗口，避免并行争用编码器。
    void run();

    // 在半开窗口内按录像帧率选帧，并根据实际封装结果结算事件。
    void record(const Event& event);

    // 取下一帧。达到窗口右边界时保留该帧供后续请求使用。
    bool nextFrame(const Event& event, ChannelFrame& frame, const char*& finish_reason);

    // 返回录像和触发规则共用的帧时间。
    int64_t frameTime(const ChannelFrame& frame) const;

    Recorder& recorder_;
    const bool file_source_;
    const int fps_;
    const size_t history_capacity_;
    const std::string output_dir_;
    ClipCallback on_clip_;

    std::mutex mutex_;
    std::condition_variable changed_;
    std::deque<ChannelFrame> frames_;  // 采集线程发布的最近画面，由录像线程顺序取用。
    std::deque<Event> events_;
    bool source_ended_ = false;
    bool stopping_ = false;
    unsigned sequence_ = 0;
    std::thread worker_;
};

}  // namespace lpd

#endif  // LOW_POWER_EVENT_RECORDER_H
