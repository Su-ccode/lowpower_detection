/**
 * @file inference_engine.cpp
 * @brief 推理引擎实现 — 多 NPU 核心并行推理
 *
 * 架构:
 *   - 3 个 RknnDetector 实例，分别绑定 NPU Core 0/1/2
 *   - inferLoop 分两阶段:
 *       Phase 1: 轮询 4 路 FrameBuffer，通过 ThreadPool 并行提交到不同 NPU 核心
 *       Phase 2: 收集检测结果，串行执行跟踪/靠近/行为分析（每路独立上下文）
 *
 * 资源调度: 4 framebuffer → 3 NPU 核心，轮询分配 + 互斥锁保护
 *   负载不均时某路会短暂等待，但 WATCH 模式（跳帧）下几乎无竞争
 *
 * 参考: mulcamera_capture/main.cpp (多 rknn_lite + global_pool 并行调度)
 */

#include "inference/inference_engine.h"
#include "utils/logger.h"
#include "utils/frame_trace.h"
#include "utils/experiment_options.h"
#include "utils/performance.h"
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <thread>

namespace lpd {
namespace {

// 保存样本的公共帧键与实际时钟。最后原子发布 CSV，便于核对产物是否写完。
bool writeFrameMetadata(const std::filesystem::path& directory, const ChannelFrame& frame) {
    if (frame.source.key.source_id.empty()) return true;
    const auto& source = frame.source;
    const auto& key = source.key;
    const auto temporary = directory / "frame.csv.tmp";
    std::ofstream out(temporary);
    out << "source_id,camera_id,source_epoch,frame_id,index,recv_ns,source_us,clock,timeline_ms,seq,buf,"
           "width,height,stride,pixel_format,planes\n"
        << key.source_id << ',' << key.camera_id << ',' << key.source_epoch << ',' << key.frame_id
        << ',' << frame.frame_index << ',' << source.recv_mono_ns << ',' << source.timestamp_us.value_or(-1)
        << ',' << sourceClockName(source.clock) << ',' << frame.media_time_ms.value_or(frame.capture_monotonic_ms)
        << ',' << (source.driver_sequence ? int64_t(*source.driver_sequence) : -1)
        << ',' << (source.buffer_index ? int64_t(*source.buffer_index) : -1)
        << ',' << frame.frame.cols << ',' << frame.frame.rows << ',' << frame.frame.step[0] << ",BGR24,";
    for (uint32_t i = 0; i < source.plane_count; ++i) {
        if (i) out << ';';
        const auto& plane = source.planes[i];
        out << plane.stride << ':' << plane.offset << ':' << plane.bytes_used;
    }
    out << '\n';
    out.close();
    if (!out) return false;
    std::error_code error;
    std::filesystem::rename(temporary, directory / "frame.csv", error);
    return !error;
}

}  // namespace

InferenceEngine::InferenceEngine() = default;

InferenceEngine::~InferenceEngine() {
    stop();
}

bool InferenceEngine::initialize(const AppConfig& config) {
    config_ = config;
    sample_first_detection_ = experimentOption("LPD_SAMPLE_FIRST_DETECTION") > 0;
    sample_saved_ = false;
    sample_dir_.clear();
    const char* sample_dir = std::getenv("LPD_SAMPLE_DIR");
    if (sample_dir && *sample_dir) {
        if (config.cameraCount() != 1) {
            LOG_ERROR("[InferenceEngine] LPD_SAMPLE_DIR requires one camera");
            return false;
        }
        sample_dir_ = sample_dir;
    }
    if (sample_first_detection_) {
        std::error_code error;
        if (sample_dir_.empty() || !std::filesystem::is_directory(sample_dir_, error) ||
            !std::filesystem::is_empty(sample_dir_, error)) {
            LOG_ERROR("[InferenceEngine] LPD_SAMPLE_FIRST_DETECTION requires an empty LPD_SAMPLE_DIR");
            return false;
        }
    }

    // 创建 3 个 RKNN 检测器，分别绑定 NPU Core 0/1/2
    // RK3588 三核 NPU，每个核心加载同一模型，独立上下文
    const int npu_cores[MAX_NPU_CORES] = {1, 2, 3};  // 1=Core0, 2=Core1, 3=Core2

    for (int i = 0; i < MAX_NPU_CORES; i++) {
        auto det = std::make_unique<RknnDetector>();
        if (!det->init(config.model_path, npu_cores[i],
                       config.conf_threshold, config.nms_threshold)) {
            LOG_ERROR("[InferenceEngine] NPU Core %d 检测器初始化失败", i);
            // 容错: 部分核心失败仍可继续运行
            continue;
        }
        detectors_[num_detectors_] = std::move(det);
        num_detectors_++;
    }
    if (num_detectors_ == 0) {
        LOG_ERROR("[InferenceEngine] 所有 NPU 核心初始化失败");
        return false;
    }

    // 创建线程池 (检测器数量 + 1 用于缓冲)
    infer_pool_ = std::make_unique<dpool::ThreadPool>(num_detectors_ + 1);

    LOG_INFO("[InferenceEngine] 初始化完成 (model=%s, img_size=%d, npu_cores=%d)",
             config.model_path.c_str(), config.img_size, num_detectors_);
    return true;
}

void InferenceEngine::start(CaptureManager* capture) {
    capture_ = capture;
    if (!capture_) {
        LOG_ERROR("[InferenceEngine] CaptureManager 为空");
        return;
    }

    int n = capture_->getChannelCount();

    // 为每路创建独立的跟踪和分析上下文（frame_size = 640×640）
    channel_ctxs_.resize(n);
    for (int i = 0; i < n; ++i) {
        auto& ctx = channel_ctxs_[i];
        Tracker::Config tracker_cfg;
        tracker_cfg.max_age  = config_.tracker_max_age;
        tracker_cfg.min_hits = config_.tracker_min_hits;
        ctx.tracker = std::make_unique<Tracker>(tracker_cfg);
        ProximityMonitor::Config proximity_cfg;
        proximity_cfg.area_ratio_threshold = config_.proximity_area_ratio;
        ctx.proximity = std::make_unique<ProximityMonitor>(proximity_cfg);
        ctx.proximity->setFrameSize(config_.img_size, config_.img_size);  // 640×640
        ctx.behavior  = std::make_unique<BehaviorAnalyzer>();
    }

    stop_flag_.store(false);
    running_.store(true);
    infer_thread_ = std::thread(&InferenceEngine::inferLoop, this);

    LOG_INFO("[InferenceEngine] 推理线程已启动 (%d channels, %d npu cores)",
             n, num_detectors_);
}

void InferenceEngine::stop() {
    stop_flag_.store(true);
    running_.store(false);
    if (infer_thread_.joinable()) infer_thread_.join();
    LOG_INFO("[InferenceEngine] 已停止");
}

// ================================================================
// 主循环: Phase 1 并行 NPU 检测 → Phase 2 串行后处理
//
// 跳帧策略 (由 alert_mode_ 决定):
//   WATCH: 每帧从 buffer 消费，仅 1/watch_frame_skip 帧做 NPU 推理+回调
//          其余帧直接丢弃 (不推理、不回调)，buffer 不堆积
//   ALERT: 每帧从 buffer 消费，仅 1/alert_frame_skip 帧做 NPU 推理
//          但每帧都回调 Pipeline (复用缓存检测框)，确保 compose+record 不丢帧
// ================================================================

void InferenceEngine::setAlertMode(bool alert) {
    bool was_alert = alert_mode_.exchange(alert);
    if (was_alert != alert) {
        // 模式切换时清除缓存标记，强制下一帧做完整 NPU 推理
        for (auto& ctx : channel_ctxs_) {
            ctx.has_cached_result = false;
            ctx.frame_count = 0;
        }
        LOG_INFO("[InferenceEngine] 模式切换: %s → %s",
                 was_alert ? "ALERT" : "WATCH",
                 alert ? "ALERT" : "WATCH");
    }
}

DetectResult InferenceEngine::inferFrame(int detector_index, const ChannelFrame& frame) {
    std::lock_guard<std::mutex> lock(detector_mutexes_[detector_index]);
    auto& detector = *detectors_[detector_index];
    if (sample_dir_.empty() || frame.channel_id != 0 || sample_saved_) 
        return detector.infer(frame.frame);

    const auto directory = std::filesystem::path(sample_dir_) / std::to_string(frame.frame_index);
    std::error_code error;
    // 保留按帧号预建目录的选样方式。自动选样只在有公共帧键的输入上工作。
    if (sample_first_detection_ ? frame.source.key.source_id.empty()
                                : !std::filesystem::is_directory(directory, error)) {
        return detector.infer(frame.frame);
    }

    InferenceSample sample;
    auto result = detector.infer(frame.frame, &sample);
    if (sample_first_detection_) {
        if (!sample.complete || result.boxes.empty()) return result;
        if (!std::filesystem::create_directory(directory, error)) {
            LOG_ERROR("[InferenceEngine] cannot create sample directory: %s", directory.c_str());
            return result;
        }
    }
    if (!detector.writeSample(directory.string(), frame.frame, result, sample) ||
        !writeFrameMetadata(directory, frame)) {
        LOG_ERROR("[InferenceEngine] sample export failed: %s", directory.c_str());
        return result;
    }
    sample_saved_ = sample_first_detection_;
    traceInputFrame("sample_saved", frame, "ok", result.preprocess_backend);
    return result;
}

void InferenceEngine::inferLoop() {
    using namespace std::chrono;
    int n = capture_->getChannelCount();
    const int drop_every = config_.parking_event.enabled ? experimentOption("LPD_W04_DROP_DETECTION_EVERY") : 0;
    const int fail_frame = config_.parking_event.enabled ? experimentOption("LPD_W04_FAIL_DETECTION_FRAME", -1) : -1;

    while (!stop_flag_.load()) {
        auto iter_start = steady_clock::now();

        // ============================================================
        // Phase 1: 收集所有通道的帧，按模式决定是否跳帧
        // ============================================================
        // 保留采集帧和时间信息，等待本轮推理或缓存绘制完成。
        struct InferTask {
            ChannelFrame frame;
            std::future<DetectResult> future;
            bool use_cached = false;
            DetectResult cached_result;
        };
        std::vector<InferTask> tasks;

        bool is_alert = alert_mode_.load();
        int skip_interval = is_alert ? config_.alert_frame_skip : config_.watch_frame_skip;
        if (skip_interval < 1) skip_interval = 1;

        for (int ch = 0; ch < n; ++ch) {
            ChannelFrame cframe;
            if (!capture_->tryGetFrame(ch, cframe)) continue;
            if (cframe.frame.empty()) continue;
            // 故障注入只影响检测。采集旁路已经发布了该帧。
            if (drop_every > 0 && (cframe.frame_index + 1) % drop_every == 0) {
                traceInputFrame("infer", cframe, "injected_drop");
                LOG_INFO("[Detection] frame=%lld reason=injected_drop", static_cast<long long>(cframe.frame_index));
                continue;
            }

            auto& ctx = channel_ctxs_[ch];
            // 缓存检测和跟踪生命周期不能跨输入重开或回放回绕。
            if (!cframe.source.key.source_id.empty() &&
                (!ctx.source_epoch || !ctx.source_epoch->sameEpoch(cframe.source.key))) {
                ctx.source_epoch = cframe.source.key;
                ctx.frame_count = 0;
                ctx.has_cached_result = false;
                ctx.tracker->reset();
                ctx.proximity->reset();
                ctx.behavior->reset();
            }
            ctx.frame_count++;

            // FPS 统计 (每帧都计数，跳帧也算处理)
            if (is_alert) {
                StatsCollector::instance().tickAlertFrame();
            } else {
                StatsCollector::instance().tickWatchFrame();
            }

            // 判断是否跳帧
            bool do_skip = (skip_interval > 1) && ctx.has_cached_result
                           && (ctx.frame_count % skip_interval != 0);

            // WATCH 跳帧不回调，ALERT 跳帧沿用检测结果并保留当前帧的时间。
            if (do_skip && !is_alert) {
                traceInputFrame("infer", cframe, "skipped");
                continue;
            }

            InferTask task;
            task.frame = std::move(cframe);
            task.use_cached = do_skip;
            if (do_skip) {
                task.cached_result = ctx.last_detect_result;
            } else {
                int det_idx = rr_counter_.fetch_add(1, std::memory_order_relaxed) % num_detectors_;
                task.future = infer_pool_->submit(
                    [this, det_idx, fail_frame, frame = task.frame]() {
                        if (frame.frame_index == fail_frame) {
                            LOG_WARN("[Detection] frame=%lld reason=injected_failure",
                                     static_cast<long long>(frame.frame_index));
                            return DetectResult{};
                        }
                        return inferFrame(det_idx, frame);
                    });
            }
            tasks.push_back(std::move(task));
        }

        // ============================================================
        // Phase 2: 后处理 + 回调
        // ALERT: 所有帧都走这里 (含跳帧复用的)
        // WATCH: 仅推理帧走这里
        // ============================================================

        for (auto& task : tasks) {
            const auto& cframe = task.frame;
            int ch = cframe.channel_id;
            if (ch < 0 || ch >= static_cast<int>(channel_ctxs_.size())) continue;
            auto& ctx = channel_ctxs_[ch];

            if (task.use_cached) {
                // ---- ALERT 跳帧: 只画框，不更新 tracker/proximity ----
                // 轨迹和靠近状态复用上次完整推理结果，避免缓存检测框
                // 让 tracker 来回 toggle，导致 track 无法清除、hold_time 无法触发
                traceInputFrame("infer", cframe, "cached");
                DetectResult det = task.cached_result;
                InferResult result;
                result.channel_id       = ch;
                result.timestamp_ms     = cframe.timestamp_ms;
                result.media_time_ms    = cframe.media_time_ms;
                result.frame            = drawBoxesOnly(cframe.frame, det);
                result.tracks           = ctx.last_full_result.tracks;
                result.proximity_states = ctx.last_full_result.proximity_states;
                result.behaviors        = ctx.last_full_result.behaviors;
                result.alert_triggered  = ctx.last_full_result.alert_triggered;
                // 缓存框可用于画面显示，驻车计时只消费新鲜推理结果。
                if (config_.parking_event.enabled) {
                    result.parking_frame = ParkingFrame{cframe.frame_index, ParkingFreshness::CACHED, {},
                                                        cframe.capture_monotonic_ms, cframe.source.key};
                }

                if (result_cb_) result_cb_(result);
            } else {
                // ---- 完整推理: NPU 检测 → 后处理 ----
                DetectResult det = task.future.get();
                traceInputFrame("infer", cframe, det.succeeded ? "fresh" : "failed", det.preprocess_backend);
                ctx.last_detect_result = det;
                // 本帧失败时让下一帧重新推理，缩短连续缺少新鲜观测的时间。
                ctx.has_cached_result = det.succeeded || !config_.parking_event.enabled;

                InferResult result = processResult(cframe, det);

                // 缓存完整结果 (供 ALERT 跳帧复用)
                ctx.last_full_result = result;

                if (result_cb_) result_cb_(result);
            }
        }

        if (!stop_flag_.load() && cycle_cb_) cycle_cb_();

        // 记录推理延迟 (仅对真正做了后处理的帧)
        if (!tasks.empty()) {
            auto iter_end = steady_clock::now();
            double total_ms = duration<double, std::milli>(iter_end - iter_start).count();
            double per_frame_ms = total_ms / static_cast<double>(tasks.size());
            for (size_t i = 0; i < tasks.size(); ++i) {
                StatsCollector::instance().recordInferenceLatency(per_frame_ms);
            }
        }

        if (tasks.empty()) {
            std::this_thread::sleep_for(milliseconds(5));
        }
    }
}

// ================================================================
// 单帧后处理: 跟踪 → 靠近 → 行为 → 画框
// (检测结果由 Phase 1 传入，此处不执行 NPU 推理)
// ================================================================

InferResult InferenceEngine::processResult(const ChannelFrame& cframe,
                                            const DetectResult& det) {
    InferResult result;
    result.channel_id   = cframe.channel_id;
    result.timestamp_ms = cframe.timestamp_ms;
    result.media_time_ms = cframe.media_time_ms;
    if (config_.parking_event.enabled) {
        result.parking_frame = ParkingFrame{cframe.frame_index,
                                            det.succeeded ? ParkingFreshness::FRESH : ParkingFreshness::FAILED,
                                            {}, cframe.capture_monotonic_ms, cframe.source.key};
        // 失败时保留跟踪历史，由后续有效观测的时间差判断候选是否连续。
        if (!det.succeeded) {
            result.frame = drawBoxesOnly(cframe.frame, det);
            return result;
        }
    }

    int ch = cframe.channel_id;
    if (ch < 0 || ch >= static_cast<int>(channel_ctxs_.size())) return result;

    auto& ctx = channel_ctxs_[ch];

    // Step 1: 转换检测结果为 Track 格式
    std::vector<Track> detections = convertDetections(det);

    // 无人检测: 立即清除所有 track 和靠近状态
    // 避免 zombie track 的旧坐标被 proximity 误判为 "仍靠近"
    if (detections.empty()) {
        ctx.tracker->reset();
        ctx.proximity->reset();
        result.alert_triggered = false;
        // 画空帧(无框)
        cv::Mat annotated(cv::Size(config_.img_size, config_.img_size), CV_8UC3,
                          cv::Scalar(0, 0, 0));
        if (!cframe.frame.empty()) {
            cv::Mat display_frame;
            if (cframe.frame.cols != config_.img_size ||
                cframe.frame.rows != config_.img_size) {
                cv::resize(cframe.frame, display_frame,
                           cv::Size(config_.img_size, config_.img_size));
            } else {
                display_frame = cframe.frame.clone();
            }
            display_frame.copyTo(annotated);
        }
        result.frame = annotated;
        return result;
    }

    // Step 2: 跟踪
    // 驻车规则只使用本帧实际匹配到的轨迹，停留累计基于新鲜人员框。
    std::vector<Track> tracks = ctx.tracker->update(detections, config_.parking_event.enabled);
    // 关注区使用原图坐标，先把模型画布上的人员框回映。
    if (result.parking_frame) {
        auto& people = result.parking_frame->people;
        people.reserve(tracks.size());
        for (const auto& track : tracks) {
            people.push_back(mapParkingBox({track.track_id, track.x1, track.y1, track.x2, track.y2},
                                          det.input_width, det.input_height, cframe.frame.cols, cframe.frame.rows));
        }
    }

    // Step 3: 靠近判断
    auto proximity_states = ctx.proximity->update(tracks);

    // Step 4: 行为分析
    auto behaviors = ctx.behavior->analyze(tracks, proximity_states);

    // Step 5: 在 640×640 图像上画框
    // 将原帧缩放到推理分辨率用于显示
    cv::Mat annotated(cv::Size(config_.img_size, config_.img_size), CV_8UC3,
                      cv::Scalar(0, 0, 0));

    cv::Mat display_frame;
    if (!cframe.frame.empty()) {
        if (cframe.frame.cols != config_.img_size ||
            cframe.frame.rows != config_.img_size) {
            cv::resize(cframe.frame, display_frame,
                       cv::Size(config_.img_size, config_.img_size));
        } else {
            display_frame = cframe.frame.clone();
        }
        display_frame.copyTo(annotated);
    }

    // 画检测框
    for (const auto& t : tracks) {
        cv::Scalar color(0, 255, 0);  // 绿色
        cv::rectangle(annotated,
                       cv::Point(static_cast<int>(t.x1), static_cast<int>(t.y1)),
                       cv::Point(static_cast<int>(t.x2), static_cast<int>(t.y2)),
                       color, 2);

        char label[64];
        auto bit = behaviors.find(t.track_id);
        const char* behavior_label = (bit != behaviors.end())
            ? bit->second.label.c_str() : "detected";
        snprintf(label, sizeof(label), "ID%d %s %.2f", t.track_id, behavior_label, t.confidence);
        cv::putText(annotated, label,
                     cv::Point(static_cast<int>(t.x1), static_cast<int>(t.y1) - 5),
                     cv::FONT_HERSHEY_SIMPLEX, 0.4, color, 1);
    }

    result.frame            = annotated;
    result.tracks           = tracks;
    result.proximity_states = proximity_states;
    result.behaviors        = behaviors;

    // 检查是否有任何人靠近
    for (const auto& kv : proximity_states) {
        if (kv.second.is_close) {
            result.alert_triggered = true;
            break;
        }
    }

    return result;
}

// ================================================================
// 仅画框 (不更新 tracker/proximity/behavior)，ALERT 跳帧复用
// ================================================================

cv::Mat InferenceEngine::drawBoxesOnly(const cv::Mat& frame, const DetectResult& det) {
    cv::Mat annotated(cv::Size(config_.img_size, config_.img_size), CV_8UC3,
                      cv::Scalar(0, 0, 0));

    if (!frame.empty()) {
        cv::Mat display_frame;
        if (frame.cols != config_.img_size || frame.rows != config_.img_size) {
            cv::resize(frame, display_frame, cv::Size(config_.img_size, config_.img_size));
        } else {
            display_frame = frame.clone();
        }
        display_frame.copyTo(annotated);
    }

    // 画检测框 (无需 track_id 和 behavior label，简化为 "detected")
    for (const auto& box : det.boxes) {
        if (box.class_id != 0) continue;  // 只画 person

        cv::Scalar color(0, 255, 0);
        cv::rectangle(annotated,
                       cv::Point(static_cast<int>(box.x1), static_cast<int>(box.y1)),
                       cv::Point(static_cast<int>(box.x2), static_cast<int>(box.y2)),
                       color, 2);

        char label[32];
        snprintf(label, sizeof(label), "person %.2f", box.confidence);
        cv::putText(annotated, label,
                     cv::Point(static_cast<int>(box.x1), static_cast<int>(box.y1) - 5),
                     cv::FONT_HERSHEY_SIMPLEX, 0.4, color, 1);
    }

    return annotated;
}

std::vector<Track> InferenceEngine::convertDetections(const DetectResult& det) {
    std::vector<Track> tracks;
    for (const auto& box : det.boxes) {
        // 只保留 person 类 (COCO class 0)
        if (box.class_id != 0) continue;

        Track t;
        t.x1         = box.x1;
        t.y1         = box.y1;
        t.x2         = box.x2;
        t.y2         = box.y2;
        t.confidence = box.confidence;
        tracks.push_back(t);
    }
    return tracks;
}

} // namespace lpd
