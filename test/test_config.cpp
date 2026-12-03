// 检查内置配置、驻车实验配置和无效配置的加载结果。

#include "config/app_config.h"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>

namespace {

namespace fs = std::filesystem;
using lpd::AppConfig;
using lpd::CaptureMode;

void expect(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

class Fixtures {
public:
    Fixtures() {
        auto temp = (fs::temp_directory_path() / "lpd-config-XXXXXX").string();
        const char* created = mkdtemp(temp.data());
        expect(created != nullptr, "could not create fixture directory");
        directory = created;
    }

    ~Fixtures() {
        std::error_code error;
        fs::remove_all(directory, error);
    }

    std::string write(const char* name, const char* contents) const {
        const auto path = directory / name;
        std::ofstream file(path);
        file << contents;
        file.close();
        expect(file.good(), "could not write fixture");
        return path.string();
    }

private:
    fs::path directory;
};

void checkPresets(AppConfig& config, const fs::path& directory) {
    expect(config.load((directory / "default.yaml").string()), "default YAML");
    expect(config.cameraCount() == 4 && config.cameras[0].mode == CaptureMode::CAMERA,
           "default RTSP camera list");
    expect(config.alert_frame_skip == 5 && config.enable_rtmp && !config.gyro_enabled,
           "default behavior");

    expect(config.load((directory / "mp4.yaml").string()), "four-channel YAML");
    expect(config.cameraCount() == 4 && config.cameras[3].mode == CaptureMode::FILE_MP4 &&
           config.cameras[3].url == "video/test4.mp4" && config.cameras[3].loop,
           "four ordered looping MP4 paths");

    expect(config.load((directory / "mp4_one.yaml").string()), "single-channel YAML");
    expect(config.cameraCount() == 1 && config.cameras[0].url == "video/test1.mp4",
           "reloading replaces the previous camera list");
    expect(config.cameras[0].fps == 0 && !config.cameras[0].loop,
           "single-channel test plays once at the source frame rate");
    expect(config.alert_hold_time_ms == 4000, "single-channel sample bridges short detection gaps");
    expect(!config.parking_event.enabled, "existing presets keep proximity alert behavior");

    // 核对实板实验使用的关注区、观测间隔和录像时长。
    expect(config.load((directory / "parking_mp4.yaml").string()), "parking event YAML");
    const auto& parking = config.parking_event;
    expect(parking.enabled && parking.parked && parking.valid() && parking.right == 480 &&
           parking.dwell_ms == 1000 && parking.max_gap_ms == 400 && parking.clip_ms == 5000,
           "parking observation and recording parameters");
}

void checkCustom(AppConfig& config, const Fixtures& fixtures) {
    const auto path = fixtures.write("board.yml", R"yaml(
cameras:
  - mode: file
    url: 'video/a # b.mp4'
  - mode: mipi
    mipi_fallback: false
    fallback_nodes: [/dev/video40, /dev/video41]
  - mode: usb
    rotation: 270
    pixel_format: nv12
recording:
  frame_drop: drop_newest
streaming:
  rtmp: {enabled: false}
file_sender:
  enabled: true
  port: 19101
gyro:
  enabled: true
  device: /dev/input/event2
)yaml");
    expect(config.load(path), "custom YAML");
    expect(config.cameraCount() == 3 && config.cameras[0].url == "video/a # b.mp4",
           "camera ordering and quoted paths");
    expect(config.cameras[1].url == "/dev/video44" && !config.cameras[1].mipi_fallback &&
           config.cameras[1].fallback_nodes.size() == 2, "MIPI defaults and explicit overrides");
    expect(config.cameras[2].pixel_format == "nv12" && config.cameras[2].rotation == 270,
           "USB overrides");
    expect(config.gyro_enabled && config.gyro_device == "/dev/input/event2" &&
           config.enable_file_sender && config.file_sender_port == 19101 && !config.enable_rtmp &&
           config.recorder_frame_drop == lpd::FrameDropPolicy::DROP_NEWEST, "optional sections");

    const char* invalid[] = {
        "cameras: []\n",
        "cameras: [{mode: usb, fps: slow}]\n",
        "cameras: [{mode: usbb}]\n",
        "cameras: [{mode: file}]\n",
        // 驻车模式需要有效关注区、正数录像时长和单路输入。
        "cameras: [{mode: usb}]\nparking_event: {enabled: true}\n",
        "cameras: [{mode: usb}]\nparking_event: {enabled: true, clip_ms: 0, zone: {right: 640, bottom: 360}}\n",
        "cameras: [{mode: usb}, {mode: usb}]\nparking_event: {enabled: true, zone: {right: 640, bottom: 360}}\n",
        "cameras: [{mode: usb, fps: 25, fps: 30}]\n",
        "cameras: [{mode: usb}]\nstreaming: {rtmp: {enabeld: true}}\n",
        "cameras: [{mode: usb}]\n---\ncameras: [{mode: mipi}]\n",
        "cameras: [\n",
    };
    for (const char* yaml : invalid) {
        expect(!config.load(fixtures.write("invalid.yaml", yaml)), "invalid YAML accepted");
        expect(config.cameraCount() == 3 && config.gyro_enabled, "failed load changed active config");
    }

    expect(config.load(fixtures.write("legacy.config", "camera0_mode=file\ncamera0_url=video/old.mp4\n")),
           "legacy config");
    expect(config.cameraCount() == 1 && config.cameras[0].url == "video/old.mp4" && !config.gyro_enabled,
           "legacy config uses fresh defaults");
}

}  // namespace

int main(int argc, char* argv[]) {
    AppConfig config;
    if (argc == 3 && std::string(argv[1]) == "-c") {
        if (!config.load(argv[2])) return 1;
        config.print();
        return 0;
    }
    if (argc != 2) return 2;
    try {
        const Fixtures fixtures;
        checkPresets(config, argv[1]);
        checkCustom(config, fixtures);
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
    return 0;
}
