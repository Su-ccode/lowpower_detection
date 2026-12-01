# 配置模块

[app_config_yaml.cpp](app_config_yaml.cpp) 将 YAML 读入 [AppConfig](app_config.h)。[app_config.cpp](app_config.cpp) 负责查找文件、补齐默认值和读取旧版 `.config`。配置加载成功后，采集、推理、录制和推流模块共享同一份配置。

## 选择配置文件

```bash
./script/run.sh -c config/board.yaml
LPD_CONFIG=config/board.yaml ./script/run.sh
./script/run.sh --mp4-one
./script/run.sh --mp4
```

通过 `-c` 指定的文件优先。直接运行程序且未指定文件时，会查找 `LPD_CONFIG`、`config/default.yaml` 和 `default.yaml`，再查找同位置的旧版 `default.config`。程序也接受 `.yml` 扩展名。

配置里的相对路径以程序工作目录为准。`script/run.sh` 使用仓库根目录作为工作目录。模板中可删去不需要覆盖的值，保留至少一项 `cameras`。

## 采集源

摄像头列表顺序决定通道号。`camera` 和 `file` 必须提供 `url`。`mipi` 和 `usb` 在未指定 `url` 时分别使用 `/dev/video44` 和 `/dev/video81`。

| `mode` | `url` | 可选字段 |
|---|---|---|
| `camera` | RTSP 或 RTMP 地址 | `width`、`height`、`fps`、`codec`（`h264` 或 `h265`） |
| `file` | 本地 MP4 路径 | `fps` |
| `mipi`、`usb` | V4L2 节点 | `width`、`height`、`fps`、`pixel_format`、`buffer_count`、`set_format`、`mirror`、`rotation` |
| `mipi` 节点回退 | 首选节点 | `mipi_fallback`、`fallback_nodes` |

```yaml
cameras:
  - mode: file
    url: video/test1.mp4
  - mode: mipi
    url: /dev/video44
    width: 3840
    height: 2160
    pixel_format: nv12
    mirror: true
    rotation: 180
    mipi_fallback: true
    fallback_nodes: [/dev/video53, /dev/video62]
  - mode: usb
    url: /dev/video81
    pixel_format: yuyv

streaming:
  rtmp:
    enabled: false
file_sender:
  enabled: true
  port: 19100
```

## 配置字段

[默认模板](../../config/default.yaml)包含各个配置段。路径或 URL 值包含 `#` 时，请使用引号。

| 配置段 | 字段 |
|---|---|
| `model` | `path`、`img_size`、`conf_threshold`、`nms_threshold` |
| `detection` | `watch_frame_skip`、`alert_frame_skip`、`proximity_area_ratio`、`alert_hold_time_ms` |
| `tracker` | `max_age`、`min_hits` |
| `recording` | `output_dir`（录像归档到其下的 `YYYY-MM-DD` 目录）、`fps`、`width`、`height`、`frame_drop`（`drop_oldest` 或 `drop_newest`） |
| `streaming` | `bitrate`、`rtmp.enabled`、`rtmp.url`、`rtsp.enabled`、`rtsp.url` |
| `file_sender` | `enabled`、`port` |
| `behavior` | `approach_speed_threshold` |
| `gyro` | `enabled`、`device`、`misc_device`、`calib_sysfs`、`shake_threshold`、`shake_confirm_ms`、`shake_quiet_ms` |
| `system` | `npu_core_mask`、`headless`、`frame_buffer_size` |

旧配置的 `cameraN_*` 按通道合并成 `cameras` 中的一项。`model_path` 改为 `model.path`，`output_fps` 改为 `recording.fps`，`enable_rtmp` 改为 `streaming.rtmp.enabled`，`enable_file_sender` 改为 `file_sender.enabled`。其余字段参照上表和默认模板填写。迁移前可继续用 `-c board.config` 启动。

文件输入支持 `fps: 0` 按源文件帧率播放，`loop: false` 播完后停止采集。`mp4_one.yaml` 启用了这两个设置，并将告警保持时间设为 4 秒，用于合并样片中短暂低于靠近阈值的画面。需要循环压测时可设置 `loop: true`。

## 验证配置

在 x86 Ubuntu/WSL 上运行配置测试时使用系统的 yaml-cpp 开发包。

```bash
sudo apt install libyaml-cpp-dev
cmake -S . -B build-config -DBUILD_TESTS=ON
cmake --build build-config --target test_config
ctest --test-dir build-config -R '^config$' --output-on-failure
./build-config/test/test_config -c config/board.yaml
```

配置测试可以在开发机运行，无需连接摄像头或 NPU。

## YAML 静态库

AArch64 构建直接链接 `thirdparty/yaml-cpp/liblpd_yaml.a`。库包含 yaml-cpp 0.9.0 和 `yaml_reader.cpp`，由 GNU 10.5 的 AArch64 工具链构建。配置字段的映射仍由主工程编译。[上游发布页](https://github.com/jbeder/yaml-cpp/releases/tag/yaml-cpp-0.9.0)

需要更新 yaml-cpp、修改 `yaml_reader` 接口或切换到不同 C++ 运行库时，用对应工具链和解压后的上游源码重新生成库。

```bash
cmake -S script/yaml-cpp -B build-yaml -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_SYSTEM_NAME=Linux -DCMAKE_SYSTEM_PROCESSOR=aarch64 \
  -DCMAKE_CXX_COMPILER=/path/to/aarch64-linux-gnu-g++ \
  -DYAML_CPP_SOURCE_DIR=/path/to/yaml-cpp-0.9.0
cmake --build build-yaml --parallel
```

可用 `-DLPD_YAML_LIBRARY=/absolute/path/liblpd_yaml.a` 为主工程指定替换库。
