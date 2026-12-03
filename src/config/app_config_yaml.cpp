// 读取应用的 YAML 配置并校验各模式所需的字段。

#include "config/app_config.h"
#include "config/yaml_reader.h"
#include "utils/logger.h"

#include <map>
#include <utility>

namespace lpd {
namespace {

class ConfigMap {
public:
    ConfigMap(const yaml::Node& node, std::string path) : path_(std::move(path)) {
        if (!node) return;
        if (!node.isMap()) {
            throw node.error(path_ + " 应为映射");
        }
        for (const auto& entry : node.entries()) {
            std::string key;
            entry.first.read(key);
            if (!fields_.emplace(key, entry.second).second) {
                throw entry.first.error(fieldPath(key) + " 重复定义");
            }
        }
    }

    yaml::Node take(const std::string& key) {
        auto field = fields_.extract(key);
        if (field.empty()) return {};
        return field.mapped();
    }

    ConfigMap section(const std::string& key) {
        return ConfigMap(take(key), fieldPath(key));
    }

    template <typename T>
    yaml::Node read(const std::string& key, T& target) {
        const yaml::Node value = take(key);
        if (!value) return {};
        try {
            value.read(target);
        } catch (const yaml::Error&) {
            throw value.error(fieldPath(key) + " 的值类型无效");
        }
        return value;
    }

    void rejectUnknown() const {
        if (fields_.empty()) return;
        const auto& field = *fields_.begin();
        throw field.second.error("未知配置项 " + fieldPath(field.first));
    }

private:
    std::string fieldPath(const std::string& key) const {
        return path_.empty() ? key : path_ + "." + key;
    }

    std::string path_;
    std::map<std::string, yaml::Node> fields_;
};

AppConfig::CameraConfig readCamera(const yaml::Node& node, size_t index) {
    const auto suffix = std::to_string(index);
    const auto path = "cameras[" + suffix + "]";
    if (!node.isMap()) {
        throw node.error(path + " 应为映射");
    }
    ConfigMap entry(node, path);
    AppConfig::CameraConfig camera;
    camera.name = "camera" + suffix;

    std::string mode = "camera";
    entry.read("mode", mode);
    if (mode != "camera" && mode != "file" && mode != "mipi" && mode != "usb") {
        throw node.error(path + ".mode 应为 camera、file、mipi 或 usb");
    }
    camera.mode = AppConfig::parseCaptureMode(mode);
    camera.mipi_fallback = camera.mode == CaptureMode::MIPI_CAMERA;
    if (camera.mode == CaptureMode::USB_CAMERA) camera.pixel_format = "yuyv";

    entry.read("url", camera.url);
    entry.read("width", camera.width);
    entry.read("height", camera.height);
    entry.read("fps", camera.fps);
    entry.read("codec", camera.codec);
    entry.read("loop", camera.loop);
    entry.read("pixel_format", camera.pixel_format);
    entry.read("buffer_count", camera.buffer_count);
    entry.read("set_format", camera.set_format);
    entry.read("mirror", camera.mirror);
    entry.read("rotation", camera.rotation);
    entry.read("mipi_fallback", camera.mipi_fallback);
    entry.read("fallback_nodes", camera.fallback_nodes);
    entry.rejectUnknown();
    if (camera.url.empty() && (camera.mode == CaptureMode::CAMERA || camera.mode == CaptureMode::FILE_MP4)) {
        throw node.error(path + ".url 不能为空");
    }
    return camera;
}

}  // namespace

bool AppConfig::loadYaml(std::istream& file, const std::string& path) {
    try {
        const auto document = yaml::Node::loadSingle(file);
        if (!document.isMap()) {
            LOG_ERROR("配置文件 %s 应包含一份 YAML 映射", path.c_str());
            return false;
        }
        ConfigMap root(document, "");

        const auto inputs = root.take("cameras");
        if (!inputs.isSequence() || inputs.size() == 0) {
            throw inputs.error("cameras 应为非空列表");
        }
        cameras.reserve(inputs.size());
        for (size_t index = 0; index < inputs.size(); ++index) {
            cameras.push_back(readCamera(inputs.item(index), index));
        }

        auto model = root.section("model");
        model.read("path", model_path);
        model.read("img_size", img_size);
        model.read("conf_threshold", conf_threshold);
        model.read("nms_threshold", nms_threshold);
        model.rejectUnknown();

        auto detection = root.section("detection");
        detection.read("watch_frame_skip", watch_frame_skip);
        detection.read("alert_frame_skip", alert_frame_skip);
        detection.read("proximity_area_ratio", proximity_area_ratio);
        detection.read("alert_hold_time_ms", alert_hold_time_ms);
        detection.rejectUnknown();

        // 驻车配置按单路原图定义关注区，启用后校验矩形和事件时间阈值。
        auto parking = root.section("parking_event");
        const auto parking_enabled = parking.read("enabled", parking_event.enabled);
        parking.read("parked", parking_event.parked);
        parking.read("dwell_ms", parking_event.dwell_ms);
        parking.read("max_gap_ms", parking_event.max_gap_ms);
        parking.read("clip_ms", parking_event.clip_ms);
        auto zone = parking.section("zone");
        zone.read("left", parking_event.left);
        zone.read("top", parking_event.top);
        zone.read("right", parking_event.right);
        zone.read("bottom", parking_event.bottom);
        zone.rejectUnknown();
        parking.rejectUnknown();
        if (parking_event.enabled && (!parking_event.valid() || cameras.size() != 1)) {
            throw parking_enabled.error("parking_event 需要单路输入、有效的原图关注区和正数时长");
        }

        auto tracker = root.section("tracker");
        tracker.read("max_age", tracker_max_age);
        tracker.read("min_hits", tracker_min_hits);
        tracker.rejectUnknown();

        auto recording = root.section("recording");
        recording.read("output_dir", output_dir);
        recording.read("fps", output_fps);
        const auto queue_capacity = recording.read("queue_capacity", recording_queue_capacity);
        if (recording_queue_capacity <= 0) {
            throw queue_capacity.error("recording.queue_capacity 应为正数");
        }
        recording.read("width", output_width);
        recording.read("height", output_height);
        std::string frame_drop = "drop_oldest";
        const auto frame_drop_node = recording.read("frame_drop", frame_drop);
        if (frame_drop == "drop_newest") {
            recorder_frame_drop = FrameDropPolicy::DROP_NEWEST;
        } else if (frame_drop != "drop_oldest") {
            throw frame_drop_node.error("recording.frame_drop 应为 drop_oldest 或 drop_newest");
        }
        recording.rejectUnknown();

        auto streaming = root.section("streaming");
        streaming.read("bitrate", stream_bitrate);
        auto rtmp = streaming.section("rtmp");
        rtmp.read("enabled", enable_rtmp);
        rtmp.read("url", rtmp_url);
        rtmp.rejectUnknown();
        auto rtsp = streaming.section("rtsp");
        rtsp.read("enabled", enable_rtsp);
        rtsp.read("url", rtsp_url);
        rtsp.rejectUnknown();
        streaming.rejectUnknown();

        auto file_sender = root.section("file_sender");
        file_sender.read("enabled", enable_file_sender);
        file_sender.read("port", file_sender_port);
        file_sender.rejectUnknown();

        auto behavior = root.section("behavior");
        behavior.read("approach_speed_threshold", behavior_approach_speed_thresh);
        behavior.rejectUnknown();

        auto gyro = root.section("gyro");
        gyro.read("enabled", gyro_enabled);
        gyro.read("shake_threshold", gyro_shake_threshold);
        gyro.read("shake_confirm_ms", gyro_shake_confirm_ms);
        gyro.read("shake_quiet_ms", gyro_shake_quiet_ms);
        gyro.read("device", gyro_device);
        gyro.read("misc_device", gyro_misc_device);
        gyro.read("calib_sysfs", gyro_calib_sysfs);
        gyro.rejectUnknown();

        auto system = root.section("system");
        system.read("npu_core_mask", npu_core_mask);
        system.read("headless", headless);
        system.read("frame_buffer_size", frame_buffer_size);
        system.rejectUnknown();

        root.rejectUnknown();
        return true;
    } catch (const yaml::Error& error) {
        LOG_ERROR("YAML 配置文件 %s 无效: %s", path.c_str(), error.what());
        return false;
    }
}

}  // namespace lpd
