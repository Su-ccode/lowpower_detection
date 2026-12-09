/**
 * @file parking_event.cpp
 * @brief 驻车事件分析器
 *
 * 实现原图关注区判定、连续入区观测和录像请求。
 */

#include "analysis/parking_event.h"

#include <algorithm>
#include <set>

namespace lpd {

ParkingPerson mapParkingBox(ParkingPerson box, int input_width, int input_height,
                            int original_width, int original_height) {
    const double width = original_width;
    const double height = original_height;
    // 主程序直接缩放画面，横纵坐标各自使用对应的比例。
    const double sx = width / input_width;
    const double sy = height / input_height;
    box.x1 = std::clamp(box.x1 * sx, 0.0, width);
    box.x2 = std::clamp(box.x2 * sx, 0.0, width);
    box.y1 = std::clamp(box.y1 * sy, 0.0, height);
    box.y2 = std::clamp(box.y2 * sy, 0.0, height);
    return box;
}

const char* parkingStateName(ParkingState state) {
    switch (state) {
        case ParkingState::IDLE: return "idle";
        case ParkingState::OBSERVING: return "observing";
        case ParkingState::TRIGGERED: return "triggered";
    }
    return "unknown";
}

bool ParkingEvent::inZone(const ParkingPerson& person) const {
    const double x = (person.x1 + person.x2) * 0.5;
    return person.x1 < person.x2 && person.y1 < person.y2 &&
           x >= config_.left && x <= config_.right &&
           person.y2 >= config_.top && person.y2 <= config_.bottom;
}

ParkingDecision ParkingEvent::observe(bool parked, int64_t time_ms, const ParkingFrame& frame) {
    const auto before = state_;
    auto decision = [&](const char* reason, std::optional<ParkingRecording> recording = std::nullopt) {
        return ParkingDecision{before, state_, reason, recording};
    };

    // 重连与循环回放切断观测连续性。新 epoch 必须重新累计停留。
    if (!frame.source_key.source_id.empty() &&
        (!epoch_ || !epoch_->sameEpoch(frame.source_key))) {
        epoch_ = frame.source_key;
        candidates_.clear();
        last_fresh_ms_.reset();
        recording_end_ms_.reset();
        state_ = ParkingState::IDLE;
    }
    if (!parked) {
        candidates_.clear();
        state_ = ParkingState::IDLE;
        return decision("not_parked");
    }
    // 保留上次有效观测的时间，下一帧新鲜结果才能判定实际间隔。
    if (frame.freshness == ParkingFreshness::FAILED) return decision("inference_failed");
    if (frame.freshness == ParkingFreshness::CACHED) return decision("cached_inference");
    if (last_fresh_ms_ && time_ms <= *last_fresh_ms_) return decision("non_increasing_time");
    last_fresh_ms_ = time_ms;

    std::set<int> present;
    for (const auto& person : frame.people) {
        if (inZone(person)) present.insert(person.track_id);
    }
    if (present.empty()) {
        candidates_.clear();
        state_ = ParkingState::IDLE;
        return decision(frame.people.empty() ? "empty_scene" : "outside_zone");
    }
    // 录像窗口结束后仍保留本轮占区状态，直到新鲜观测确认区内无人。
    if (state_ == ParkingState::TRIGGERED) return decision("event_already_triggered");
    state_ = ParkingState::OBSERVING;

    // 逐个跟踪 ID 累计停留，下一轮只承接本帧仍在区内的候选。
    std::map<int, Candidate> current;
    std::optional<int> qualified;
    bool restarted = false;
    bool continued = false;
    for (int id : present) {
        Candidate candidate{time_ms, time_ms, 1, 0};
        const auto previous = candidates_.find(id);
        if (previous != candidates_.end()) {
            const auto gap_ms = time_ms - previous->second.last_ms;
            if (gap_ms > config_.max_gap_ms) {
                restarted = true;
            } else {
                candidate.first_ms = previous->second.first_ms;
                candidate.observations = previous->second.observations + 1;
                candidate.max_gap_ms = std::max(previous->second.max_gap_ms, gap_ms);
                continued = true;
            }
        }
        current.emplace(id, candidate);
        if (!qualified && time_ms - candidate.first_ms >= config_.dwell_ms) qualified = id;
    }
    candidates_.swap(current);

    if (!qualified) {
        if (restarted) return decision("observation_gap");
        return decision(continued ? "dwell_pending" : "entered_zone");
    }
    if (recording_end_ms_ && time_ms < *recording_end_ms_) return decision("recording_in_progress");

    recording_end_ms_ = time_ms + config_.clip_ms;
    const auto& dwell = candidates_.at(*qualified);
    const ParkingRecording recording{*qualified, frame.index, time_ms, *recording_end_ms_,
                                     frame.source_key, dwell.first_ms, dwell.observations, dwell.max_gap_ms};
    candidates_.clear();
    state_ = ParkingState::TRIGGERED;
    return decision("dwell_reached", recording);
}

} // namespace lpd
