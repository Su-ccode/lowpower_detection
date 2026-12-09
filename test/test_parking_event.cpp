/**
 * @file test_parking_event.cpp
 * @brief 驻车事件规则测试
 *
 * 用构造的观测验证驻车状态变化、触发帧和录像窗口。
 */

#include "analysis/parking_event.h"

#include <cstdio>
#include <cstdlib>
#include <string_view>

using namespace lpd;

namespace {

// 在断言失败时输出诊断并退出，Release 构建也会执行检查。
void check(bool passed, const char* message) {
    if (passed) return;
    std::fprintf(stderr, "FAIL: %s\n", message);
    std::exit(1);
}

// 用同一跟踪 ID 构造入区和区外的人员框。
const ParkingPerson inside{7, 210, 120, 250, 200};
const ParkingPerson outside{7, 40, 100, 100, 200};

// 表示测试输入中的一帧观测，可独立注入驻车状态和推理结果状态。
struct Sample {
    int64_t time_ms;
    std::vector<ParkingPerson> people;
    ParkingFreshness freshness = ParkingFreshness::FRESH;
    bool parked = true;
};

// 逐帧运行给定序列，输出状态轨迹并返回每帧决策供断言。
std::vector<ParkingDecision> replay(const char* name, const std::vector<Sample>& samples) {
    ParkingEventConfig config;
    config.left = 160;
    config.top = 180;
    config.right = 480;
    config.bottom = 320;
    ParkingEvent event(config);
    std::vector<ParkingDecision> decisions;
    std::printf("\n%s\nframe,time_ms,from,to,reason,recording\n", name);

    for (size_t index = 0; index < samples.size(); ++index) {
        const auto& sample = samples[index];
        const auto frame = static_cast<int64_t>(index);
        const auto decision = event.observe(sample.parked, sample.time_ms,
                                            {frame, sample.freshness, sample.people});
        std::printf("%lld,%lld,%s,%s,%s,", static_cast<long long>(frame),
                    static_cast<long long>(sample.time_ms), parkingStateName(decision.before),
                    parkingStateName(decision.after), decision.reason);
        if (decision.recording) {
            std::printf("[%lld %lld) track=%d", static_cast<long long>(decision.recording->begin_ms),
                        static_cast<long long>(decision.recording->end_ms), decision.recording->track_id);
        }
        std::puts("");
        decisions.push_back(decision);
    }
    return decisions;
}

// 断言观测序列没有提交任何录像请求。
void noRequests(const std::vector<ParkingDecision>& decisions) {
    for (const auto& decision : decisions) check(!decision.recording, "unexpected recording request");
}

// 验证恰好达到停留阈值时触发，以及录像结束后持续占区仍沿用同一事件。
void positiveAndDuplicate() {
    auto decisions = replay("positive and continued occupancy", {
        {4000, {inside}}, {4250, {inside}}, {4500, {inside}}, {4750, {inside}}, {5000, {inside}},
        {5250, {inside}}, {9999, {inside}}, {10000, {inside}}, {10250, {inside}}, {11000, {inside}}
    });
    check(decisions[0].after == ParkingState::OBSERVING, "candidate should start on first inside frame");
    check(decisions[4].recording.has_value(), "expected a request at frame 4");
    const auto request = *decisions[4].recording;
    check(request.track_id == 7 && request.frame_index == 4 &&
          request.begin_ms == 5000 && request.end_ms == 10000, "incorrect recording request");
    check(request.first_observation_ms == 4000 && request.fresh_observations == 5 &&
          request.max_observation_gap_ms == 250, "incorrect dwell evidence");
    check(decisions[4].after == ParkingState::TRIGGERED, "expected triggered state");
    decisions[4].recording.reset();
    noRequests(decisions);
}

// 验证缺失新鲜观测时按相邻有效帧的时间差重新计时。
void interrupted(ParkingFreshness freshness, const char* reason) {
    const auto decisions = replay(reason, {
        {4000, {inside}}, {4250, {inside}}, {4500, {inside}, freshness},
        {4750, {inside}}, {5000, {inside}}
    });
    check(decisions[2].reason == std::string_view(reason), "wrong freshness decision");
    check(decisions[3].reason == std::string_view("observation_gap"), "gap should restart candidate");
    noRequests(decisions);
}

// 验证空场、区外、驻车关闭和不同人员交替四种情况。
void negatives() {
    noRequests(replay("empty scene", {{4000, {}}, {4400, {}}, {4800, {}}, {5200, {}}}));
    // 边框与关注区相交时，仍以底边中心判定是否入区。
    const ParkingPerson nearBoundary{7, 445, 100, 525, 220};
    noRequests(replay("outside zone even as box overlaps", {
        {4000, {outside}}, {4400, {nearBoundary}}, {4800, {nearBoundary}}, {5200, {outside}}
    }));
    noRequests(replay("not parked", {
        {4000, {inside}, ParkingFreshness::FRESH, false}, {4400, {inside}, ParkingFreshness::FRESH, false},
        {4800, {inside}, ParkingFreshness::FRESH, false}, {5200, {inside}, ParkingFreshness::FRESH, false}
    }));
    auto other = inside;
    other.track_id = 8;
    noRequests(replay("different people cannot combine dwell", {
        {4000, {inside}}, {4400, {inside}}, {4800, {other}}, {5000, {other}}
    }));
}

// 验证原图坐标、间隔上限和录像窗口结束后的重新布防。
void boundariesAndRearm() {
    const auto mapped = mapParkingBox({7, 180, 256, 240, 320}, 640, 640, 640, 360);
    check(mapped.y2 == 180.0, "model geometry must map to original frame");
    // 第一轮录像仍有效时，重新入区的目标需要等到窗口结束才能触发。
    const auto decisions = replay("maximum allowed gap, clip overlap, and rearm", {
        {0, {mapped}}, {400, {mapped}}, {800, {mapped}}, {1000, {mapped}},
        {1100, {}}, {4800, {mapped}}, {5200, {mapped}}, {5600, {mapped}},
        {5800, {mapped}}, {6000, {mapped}}
    });
    check(decisions[3].recording && decisions[3].recording->begin_ms == 1000, "400 ms gap is inclusive");
    check(decisions[4].after == ParkingState::IDLE, "fresh empty frame should rearm");
    check(decisions[8].reason == std::string_view("recording_in_progress") && !decisions[8].recording,
          "second recording must not overlap the first");
    check(decisions[9].recording && decisions[9].recording->begin_ms == 6000, "reentry should trigger after clip");
}

// 重开的源和较旧 epoch 中同一个跟踪 ID 不能共同满足停留阈值。
void sourceEpochSeparatesDwell() {
    ParkingEventConfig config;
    config.left = 160;
    config.top = 180;
    config.right = 480;
    config.bottom = 320;
    ParkingEvent event(config);
    ParkingFrame frame{0, ParkingFreshness::FRESH, {inside}, 0, {"usb:0", 0, 1, 0}};
    for (int i = 0; i < 3; ++i) {
        frame.source_key.frame_id = i;
        check(!event.observe(true, 400 * i, frame).recording, "first epoch has not met dwell");
    }
    frame.source_key.source_epoch = 2;
    for (int i = 0; i < 5; ++i) {
        frame.source_key.frame_id = i;
        const auto result = event.observe(true, 1000 + 250 * i, frame);
        check(result.recording.has_value() == (i == 4), "dwell crossed the source epoch boundary");
        if (result.recording) {
            check(result.recording->source_key.source_epoch == 2 &&
                  result.recording->first_observation_ms == 1000,
                  "wrong source epoch or dwell start in the trigger");
        }
    }
}

} // namespace

// 执行全部驻车回归场景，成功时输出统一的通过标记。
int main() {
    positiveAndDuplicate();
    interrupted(ParkingFreshness::FAILED, "inference_failed");
    interrupted(ParkingFreshness::CACHED, "cached_inference");
    negatives();
    boundariesAndRearm();
    sourceEpochSeparatesDwell();
    std::puts("\nPASS: all parking event scenarios");
}
