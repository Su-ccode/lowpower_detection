/**
 * @file parking_event.h
 * @brief 驻车事件分析器
 *
 * 分析视频帧中人员的驻车行为，检测入区事件并生成录像请求。
 */

#ifndef LOW_POWER_PARKING_EVENT_H
#define LOW_POWER_PARKING_EVENT_H

#include "utils/frame_source.h"

#include <cstdint>
#include <map>
#include <optional>
#include <vector>

namespace lpd {

// 保存驻车模式的开关、原图关注区和时间阈值。矩形四条边均计入区内。
struct ParkingEventConfig {
    bool enabled = false;
    bool parked = false;  // 由配置注入的当前驻车状态。
    int left = 0;
    int top = 0;
    int right = 0;
    int bottom = 0;
    int dwell_ms = 1000;
    int max_gap_ms = 400;
    int clip_ms = 5000;

    // 检查关注区的坐标顺序和毫秒阈值是否可用。
    bool valid() const {
        return left >= 0 && top >= 0 && right > left && bottom > top &&
               dwell_ms > 0 && max_gap_ms > 0 && clip_ms > 0;
    }
};

// 保存人员的跟踪 ID 和像素坐标下的边界框。
struct ParkingPerson {
    int track_id;
    double x1, y1, x2, y2;
};

// 将直接缩放后的模型框回映到原图边界。输入和原图尺寸均须为正。
ParkingPerson mapParkingBox(ParkingPerson box, int input_width, int input_height,
                            int original_width, int original_height);

// 区分本帧推理成功、推理失败和复用历史推理三种情况。
enum class ParkingFreshness { FRESH, FAILED, CACHED };

// 保存一帧供事件状态机使用的观测。新鲜空列表表示本帧未观察到人员。
struct ParkingFrame {
    int64_t index;
    ParkingFreshness freshness;
    std::vector<ParkingPerson> people;  // 原图坐标中本帧实际观测到的人员。
    int64_t capture_monotonic_ms = 0;  // 实时输入的采集时刻。
    SourceFrameKey source_key{};
};

// 表示一轮入区事件当前的阶段。TRIGGERED 持续到重新布防。
enum class ParkingState { IDLE, OBSERVING, TRIGGERED };

// 返回写入日志的稳定状态名称。
const char* parkingStateName(ParkingState state);

// 表示由指定帧触发的录像请求。录像覆盖 [begin_ms, end_ms)。
struct ParkingRecording {
    int track_id;
    int64_t frame_index;
    int64_t begin_ms;
    int64_t end_ms;
    SourceFrameKey source_key{};
    // 本次停留只统计同一跟踪 ID 在区内的新鲜结果。
    int64_t first_observation_ms = 0;
    uint64_t fresh_observations = 0;
    int64_t max_observation_gap_ms = 0;
};

// 保存一次观测前后的状态、判定原因和本次新产生的录像请求。
struct ParkingDecision {
    ParkingState before;
    ParkingState after;
    const char* reason;  // 可直接记录的静态原因字符串。
    std::optional<ParkingRecording> recording;
};

// 按人员轨迹累计驻车入区时间，每轮占区最多产生一次录像请求。
// 调用方在同一线程中按时间顺序提交观测。
class ParkingEvent {
public:
    // 按值保存本次事件判定使用的关注区和时间阈值。
    explicit ParkingEvent(ParkingEventConfig config) : config_(config) {}

    // 根据当前驻车状态和本帧观测推进事件。time_ms 与录像请求采用同一时间轴。
    ParkingDecision observe(bool parked, int64_t time_ms, const ParkingFrame& frame);

private:
    // 记录同一跟踪 ID 当前一段连续入区观测的起止时间。
    struct Candidate {
        int64_t first_ms;
        int64_t last_ms;
        uint64_t observations;
        int64_t max_gap_ms;
    };

    // 检查人员框的底边中心是否位于原图关注区。
    bool inZone(const ParkingPerson& person) const;

    ParkingEventConfig config_;
    ParkingState state_ = ParkingState::IDLE;
    std::map<int, Candidate> candidates_;
    std::optional<int64_t> last_fresh_ms_;
    std::optional<SourceFrameKey> epoch_;
    // 上次请求的结束时间独立于事件布防状态，用于避免两段录像重叠。
    std::optional<int64_t> recording_end_ms_;
};

} // namespace lpd

#endif
