# 低功耗检测

[![Platform](https://img.shields.io/badge/platform-RK3588-orange)](https://www.rock-chips.com/)
[![Language](https://img.shields.io/badge/language-C%2B%2B17-blue)](https://en.cppreference.com/w/cpp/17)
[![License](https://img.shields.io/badge/license-MIT-green)](LICENSE)

> [English](#low-power-detection) | **中文**

一个智能监控系统，以低帧率值守模式运行，当有人靠近**或检测到车身晃动**（通过陀螺仪）时自动切换到高帧率录像。支持 4 路 **2×2 合成录像**，全硬件加速（MPP + RGA + 三核 NPU）。

---

## 目录

- [概述](#概述)
- [特性](#特性)
- [架构](#架构)
- [数据流](#数据流)
- [项目结构](#项目结构)
- [快速开始](#快速开始)
- [配置](#配置)
- [从源码构建](#从源码构建)
- [测试](#测试)
- [路线图](#路线图)
- [许可证](#许可证)

---

## 概述

**Low Power Detection** 是一个面向 **瑞芯微 RK3588** 嵌入式平台的 C++ 智能监控管道。支持 4 路视频采集（RTSP 摄像头、MIPI/USB V4L2 或本地 MP4 文件）、**三核 NPU 并行**人体检测、自动告警录像 — 聚焦低功耗与模块化架构。

### 状态机

```
  ┌──────────┐  有人靠近 OR 晃动         ┌──────────┐
  │  WATCH   │ ────────────────────────▶ │  ALERT   │
  │ 值守     │                            │ 报警     │
  │ skip=10* │   ◀────────────────────── │ skip=5*  │
  │ ~3 fps   │  无人 + 无晃动 持续        │ ~25 fps  │
  └──────────┘  hold_time ms              └──────────┘
       * 由                                │
     watch_frame_skip            ┌────────┴────────────┐
     配置                        │  RGA 2x2 合成        │
                                 │  4×640x640 → 1280x1080│
                                 │  (每帧)              │
                                 └────────┬────────────┘
                                          │
                                 ┌────────┴────────────┐
                                 │  MPP H.264 编码      │
                                 │  + FFmpeg MP4 封装   │
                                 └────────┬────────────┘
                                          │
                                 ┌────────┴────────────┐
                                 │  RTMP 推流 (告警后)  │
                                 └─────────────────────┘
            * 由 alert_frame_skip 配置
```

- **WATCH** — 低帧率值守：跳帧，每 `watch_frame_skip` 帧运行一次 NPU 推理（skip=10 时约 3 fps 推理），最小化 NPU/功耗使用。跳过的帧被丢弃（无回调）。
- **ALERT** — 全帧率录像：**每一帧**都触发 2×2 合成 + MPP 编码 + MP4 录制。NPU 推理可按 `alert_frame_skip` 跳帧（例如每 5 帧推理一次），跳过的帧复用缓存的检测结果。
- **转换** — 全局状态：**任意通道检测到有人靠近 OR 陀螺仪检测到晃动** → ALERT。所有通道清除 + 无晃动持续 `alert_hold_time_ms` → WATCH。

### 告警触发源

| 触发源 | 数据来源 | 检测方式 |
|--------|---------|---------|
| 人体靠近 | NPU 推理（每通道） | BBox 面积占比 > `proximity_area_ratio` |
| 车身晃动 | SH3001/L3G4200D 陀螺仪 | 三轴角速度合成幅值 > 阈值 |

两个来源均输入同一状态机 — 如果**任一**触发，则进入并维持 ALERT，直到**两者**都消失持续 `alert_hold_time_ms`。

---

## 特性

| 特性 | 描述 |
|------|------|
| **多通道** | 最多 4 路独立摄像头输入（RTSP/MIPI/USB/MP4） |
| **三核 NPU 并行** | 3 个 RknnDetector 实例绑定 NPU Core 0/1/2，ThreadPool 并行调度 |
| **硬件编解码** | MPP 硬件解码（H.264/H.265）+ 编码 |
| **RGA 图像处理** | 硬件缩放、色彩转换、2×2 合成（CPU 回退） |
| **2×2 合成录像** | 4 路合并为单个 1280×1080 MP4 |
| **智能录像** | 告警时自动触发 MPP 编码的 MP4 片段 |
| **RTMP 推流** | 通过 RTMP 推送录像片段 |
| **人体跟踪** | 基于 IoU 的多目标跟踪器（可配置 max_age、min_hits） |
| **行为分析** | 6 种启发式标签：靠近/离开/接近/静止/徘徊/检测到 |
| **跳帧推理** | 模式感知：WATCH 丢弃跳帧；ALERT 每帧合成，仅跳过 NPU |
| **性能监控** | StatsCollector：采集/推理/录制延迟、WATCH/ALERT FPS、丢帧率 |
| **陀螺仪晃动检测** | 三轴角速度 → 幅值 → 去抖 → 晃动状态 |
| **模块解耦** | 采集、推理、陀螺仪、管道为独立线程 |
| **文件配置** | YAML 格式，无需重新编译 |
| **RGA 回退** | 所有 RGA 操作优雅降级到 OpenCV CPU 路径 |

---

## 架构

```
┌──────────────────────────────────────────────────────────────────┐
│                       main.cpp (入口)                             │
│  1. 加载 AppConfig 单例 (YAML 文件)                             │
│  2. 创建 Pipeline (采集 + 推理 + 陀螺仪 + 录制 + 推流)            │
│  3. 启动所有线程，等待 SIGINT/SIGTERM                             │
└──────────────────────────────────────────────────────────────────┘
                              │
      ┌───────────────────────┼───────────────────────┐
      ▼                       ▼                       ▼
┌───────────┐  ChannelFrame  ┌─────────────────┐  StreamTask  ┌───────────┐
│  Capture  │───FrameBuffer──▶│  InferenceEngine │───callback──▶│ Streaming │
│ & Decode  │  (每通道)      │                  │             │ (RTMP)    │
│ 4 通道    │                │ 阶段 1: 并行     │             └───────────┘
└───────────┘                │  NPU 检测        │
                             │  (3 NPU 核心)    │
┌───────────┐                │                  │
│  Gyro     │───isShaking()─▶│ 阶段 2: 跟踪 +   │
│  Reader   │                │  靠近 +          │
│ (~20Hz)   │                │  行为 + 画框     │
└───────────┘                └────────┬────────┘
                                      │
                            InferResult 回调
                                      ▼
                             ┌───────────────┐
                             │   Pipeline    │
                             │  状态机       │
                             │  + composeGrid│
                             └───────┬───────┘
                                     │ ALERT: 合成帧
                                     ▼
                             ┌───────────────┐
                             │   Recording   │
                             │  MPP 编码 +   │
                             │  FFmpeg MP4   │
                             └───────────────┘
```

```mermaid
flowchart TD
    A["摄像头 / 视频文件"]
    B["视频采集 / FFmpeg 解封装"]
    C["MPP 硬件解码 · VPU"]
    D["NV12 视频帧"]
    E["RGA 图像预处理<br/>Resize / Letterbox / 色域转换"]
    F["模型输入 Tensor"]
    G["RKNN Runtime · NPU<br/>YOLO 推理"]
    H["C++ 后处理 · CPU<br/>Decode / NMS"]
    I["事件判断与管理"]
    J["MPP 硬件编码 · VPU"]
    K["FFmpeg 封装"]
    L["事件录像文件"]

    A --> B
    B -->|压缩码流| C
    C --> D
    D --> E --> F --> G --> H --> I
    D -->|录像帧| J
    I -.->|录像控制| J
    J --> K --> L

    classDef vpu fill:#dbeafe,stroke:#60a5fa,color:#1e3a5f
    classDef rga fill:#dcfce7,stroke:#86c99c,color:#14532d
    classDef npu fill:#e0e7ff,stroke:#818cf8,color:#312e81
    classDef cpu fill:#fef3c7,stroke:#d6b45c,color:#713f12

    class C,J vpu
    class E rga
    class G npu
    class B,H,I,K cpu

```

### 多 NPU 并行推理

```
┌────────────────────────────────────────────┐
│         InferenceEngine::inferLoop()        │
│                                             │
│  阶段 1: 从 4 个通道收集帧                  │
│    channel 0 ──► 轮询 ──► NPU Core 0        │
│    channel 1 ──► 轮询 ──► NPU Core 1        │
│    channel 2 ──► 轮询 ──► NPU Core 2        │
│    channel 3 ──► 轮询 ──► NPU Core 0        │──► dpool::ThreadPool (4 线程)
│         │         (每检测器互斥锁)           │
│         └──────── 3 个 future 待处理 ───────┘
│                                             │
│  阶段 2: 收集 future，串行                  │
│    每通道: 跟踪 → 靠近 → 行为 → 画框 → 回调 │
└────────────────────────────────────────────┘
```

每个 NPU 核心拥有**自己的** `rknn_context`（独立的 `rknn_init` + `rknn_set_core_mask`），加载相同的 `person_detect.rknn` 模型。第 4 个通道轮询到第一个可用核心，由互斥锁阻塞直到该核心空闲。

**模式感知跳帧：** InferenceEngine 从 Pipeline 状态机接收 `setAlertMode(bool)`：
- **WATCH** — 仅 `1/watch_frame_skip` 帧获得 NPU 推理 + 回调。跳过的帧完全丢弃（无回调，无合成）。
- **ALERT** — 仅 `1/alert_frame_skip` 帧获得 NPU 推理，但**每一帧**都触发回调。跳过的帧复用最近的检测结果（缓存的跟踪位置和行为标签附加到当前原始帧）。这确保以全帧率连续录制，同时 NPU 工作负载可配置。

### 硬件加速栈

```
MPP 解码  →  RGA (YUV→BGR)  →  RGA (缩放+RGB)  →  NPU (rknn_run) × 3 核心
  (H.264)       (stream_loader)      (rknn_detector)       (并行推理)

RGA (4 × 640→540 瓦片)  →  MPP 编码 (H.264)  →  FFmpeg MP4 / RTMP
  (pipeline composeGrid)     (recorder/pusher)        (输出)
```

### 线程模型

| 线程 | 数量 | 角色 |
|------|------|------|
| 采集 | 每通道 1 个 | 解复用 + MPP 解码 + RGA YUV→BGR → FrameBuffer |
| 推理 | 1 主 + ThreadPool(4) | 轮询通道，调度 NPU 任务，收集结果 |
| NPU 工作线程 | 池线程，≤3 活跃 | 在分配的 NPU 核心上运行 `rknn_run()`（互斥锁保护） |
| 陀螺仪读取 | 1（可选） | 以 ~20Hz 读取 `/dev/input/eventX`，更新晃动状态 |
| 推流 | 1 | 阻塞等待 StreamTask 队列，FFmpeg RTMP 推流 |
| 主线程 | 1 | 等待退出信号 |

### 解耦策略

| 边界 | 机制 | 通信 |
|------|------|------|
| 采集 ↔ 推理 | `FrameBuffer<ChannelFrame>`（有界阻塞队列） | 生产者-消费者，背压 |
| 推理 → 管道 | 回调（`std::function<void(InferResult)>`） | 每帧每通道同步通知 |
| 陀螺仪 → 管道 | `GyroReader::isShaking()`（原子 bool） | `onInferResult()` 中无锁轮询 |
| 管道 → 录制 | `Recorder::write(cv::Mat)` | ALERT 期间直接调用 |
| 管道 → 推流 | `FrameBuffer<StreamTask>`（文件路径队列） | 推送文件路径，唤醒推流线程 |
| 配置 ↔ 所有模块 | `AppConfig` 单例 | 加载后只读 |

---

## 数据流

```
每帧旅程（CAMERA 模式，单通道）：

① FFmpeg 解复用      RTSP → av_read_frame → AVPacket (H.264)
② MPP 硬件解码       → NV12 DMA 帧
③ RGA YUV→BGR        → cv::Mat BGR (1920×1080) → FrameBuffer[ch]

④ CaptureManager::tryGetFrame(ch)  →  收到 ChannelFrame
⑤ [阶段 1 — ThreadPool] RGA 预处理 1920×1080→640×640 BGR→RGB
⑥ [阶段 1 — ThreadPool] 在分配核心上 NPU rknn_run → float 张量
⑦ [阶段 1 — ThreadPool] 后处理：NMS + 坐标映射 → DetectResult

⑧ [阶段 2 — 主线程] convertDetections → std::vector<Track>
⑨ [阶段 2 — 主线程] IoU 跟踪器更新
⑩ [阶段 2 — 主线程] 靠近判断（bbox 面积比）
⑪ [阶段 2 — 主线程] 行为分析（靠近速度分析）
⑫ [阶段 2 — 主线程] 在 640×640 显示帧上画框

⑬ Pipeline::onInferResult(result):
      检查 result.alert_triggered   (有人靠近)
      检查 gyro_reader_->isShaking() (车身晃动)
      should_alert = 有人 OR 晃动

⑭ WATCH: 存储帧；如果 should_alert → enterAlert()
⑮ ALERT: 每帧 → composeGrid (4×640×640 → RGA 瓦片 → 1280×1080) + Recorder.write(合成帧)；
      如果 should_alert（有人靠近 OR 陀螺仪晃动）则刷新时间戳；
      注意：NPU 推理可按 alert_frame_skip 跳帧（复用缓存检测），
      但合成 + 录制始终每帧运行，以实现流畅的全帧率录像。
      如果 shouldExitAlert（无人 + 无晃动持续 alert_hold_time_ms）→ exitAlert()

⑯ exitAlert: MPP 编码刷新 → FFmpeg MP4 封装 → StreamPusher RTMP 推流（或 TCP FileSender）
```

---

## 项目结构

```
low_power_detection/
├── README.md
├── LICENSE
├── change.log                        # 详细变更历史
├── CMakeLists.txt                    # 构建配置（C++17，GLOB_RECURSE）
├── build.sh                         # WSL 交叉编译并生成发布目录
├── package.sh                       # 发布包打包脚本
├── script/
│   ├── run.sh                        # 多模式启动器
│   └── run_mp4.sh                    # MP4 兼容封装
├── config/
│   ├── default.yaml                # 默认配置模板
│   ├── mp4.yaml                    # 4 路 MP4 测试配置
│   └── mp4_one.yaml                # 1 路 MP4 测试配置
├── todo.md
│
├── src/
│   ├── main.cpp                      # 入口点：解析参数，启动 Pipeline
│   │
│   ├── config/
│   │   ├── app_config.h              # 单例：所有配置字段 + 解析
│   │   └── app_config.cpp            # 配置加载与默认值
│   │
│   ├── capture/
│   │   ├── capture_manager.h/.cpp    # 多通道管理器（4 种模式）
│   │   ├── stream_loader.h/.cpp      # RTSP：FFmpeg 解复用 + MPP 解码 + RGA
│   │   ├── file_reader.h/.cpp        # MP4：OpenCV VideoCapture 读取器
│   │   ├── local_camera_reader.h/.cpp # MIPI/USB：V4L2 采集
│   │   ├── v4l2_capture.h/.cpp       # V4L2 MMAP 缓冲区管理
│   │   ├── bgr_frame.h/.cpp          # BGR 帧工作区
│   │   └── rga_convert.h/.cpp        # RGA YUV→BGR 转换
│   │
│   ├── inference/
│   │   ├── rknn_detector.h/.cpp      # 单核 RKNN 检测器（加载→预处理→推理→NMS）
│   │   ├── tracker.h/.cpp            # IoU 多目标跟踪器（每通道）
│   │   └── inference_engine.h/.cpp   # 多 NPU 编排器：
│   │                                   #   3×RknnDetector (Core 0/1/2)
│   │                                   #   阶段 1：ThreadPool 并行调度
│   │                                   #   阶段 2：串行跟踪/靠近/行为
│   │
│   ├── sensors/
│   │   ├── gyro_reader.h             # 陀螺仪读取：设备扫描 + 校准 + 读取循环
│   │   └── gyro_reader.cpp           # 晃动检测：幅值 + 去抖状态机
│   │
│   ├── analysis/
│   │   ├── proximity.h/.cpp          # BBox 面积比 + 线性回归 → 近/远
│   │   └── behavior.h/.cpp           # 从跟踪历史生成 6 种启发式标签
│   │
│   ├── recording/
│   │   └── recorder.h/.cpp           # MPP H.264 编码 + FFmpeg MP4 封装
│   │
│   ├── streaming/
│   │   └── stream_pusher.h/.cpp      # RTMP 推流器（告警后 MP4 → FFmpeg RTMP）
│   │
│   ├── pipeline/
│   │   └── pipeline.h/.cpp           # 全局 WATCH/ALERT 状态机 + RGA 2×2 合成
│   │
│   └── utils/
│       ├── types.h                   # 共享类型：Track, ChannelFrame, InferResult, ...
│       ├── frame_buffer.h            # 线程安全有界阻塞队列
│       ├── logger.h                  # 带时间戳的日志宏
│       ├── performance.h             # 每阶段计时插桩
│       ├── memory_pool.hpp           # 预分配固定大小块分配器
│       ├── thread_pool.hpp           # 动态工作线程池（dpool::ThreadPool）
│       ├── dma_alloc.h/.cpp          # DMA32 堆分配器（/dev/dma_heap/...）
│       ├── rga_helper.h/.cpp         # RGA 封装（缩放/cvtColor + CPU 回退）
│       ├── mpp_decoder.h/.cpp        # MPP 硬件解码器（rk_mpi）
│       └── mpp_encoder.h/.cpp        # MPP 硬件编码器（BGR→YUV RGA + H.264）
│
├── models/
│   └── person_detect.rknn            # YOLOv8 人体检测模型（640×640）
│
├── docs/
│   └── six_axsis/                    # 陀螺仪传感器参考代码（驱动接口）
│       ├── gyroApp.c                 # 陀螺仪读取示例（L3G4200D / SH3001）
│       ├── accelApp.c                # 加速度计读取示例
│       ├── sh3001.h                  # SH3001 寄存器定义
│       ├── sh3001_gyro.c             # SH3001 陀螺仪驱动
│       └── sh3001_acc.c             # SH3001 加速度计驱动
│
└── thirdparty/                       # 第三方库（指向 SDK 的符号链接）
    ├── rknn/                         # librknn_api.so, librknnrt.so
    ├── mpp/                          # librockchip_mpp.so
    ├── rga/                          # librga.so
    ├── ffmpeg-lite/                  # libavcodec, libavformat, libavutil
    └── opencv4-1/                    # libopencv_core, imgproc, videoio
```

---

## 快速开始

### 前置条件

- **硬件**：瑞芯微 RK3588 开发板
- **软件**：Linux（aarch64）、C++17 编译器、CMake 3.10+
- **库**：RKNN、MPP、RGA、FFmpeg-lite、OpenCV 4.x
- **设备**：`/dev/rknpu`、`/dev/mpp_service`、`/dev/rga`、`/dev/dma_heap/system-uncached-dma32`
- **陀螺仪（可选）**：`/dev/gyrosensor`、`/sys/class/sensor_class/gyro_calibration`、名称为 "gyro" 的 `/dev/input/event*`

### 1. 克隆

```bash
git clone https://github.com/Hww76/lowpower_detection.git
cd lowpower_detection
```

### 2. 准备编译环境

在 x86_64 Ubuntu/WSL 安装 CMake 和 Make，并将 Arm GNU Toolchain 11.3.Rel1 放在 `/opt/toolchains/`。默认使用 `/opt/toolchains/arm-gnu-toolchain-11.3.rel1-x86_64-aarch64-none-linux-gnu`。如果安装在其他位置，可用 `TOOLCHAIN_DIR` 指定工具链根目录或 `bin/` 目录。

### 3. 放置模型

```bash
cp /path/to/your_person_detect.rknn models/person_detect.rknn
```

### 4. 编辑配置

复制 `config/default.yaml` 为 `config/board.yaml`，修改 `cameras` 中的采集源。文件输入可使用 `config/mp4_one.yaml` 或 `config/mp4.yaml`，陀螺仪晃动检测由 `gyro.enabled` 控制。

### 5. 构建

在 WSL 仓库根目录运行 `./build.sh`。编译成功后生成 `release/lowpower_detection/`，目标为 Ubuntu 22.04 / glibc 2.35 的 RK3588。

### 6. 运行

使用下面的发布包将程序部署到板端。`./run.sh --mp4-one` 使用单路 MP4，`./run.sh --mipi --gyro` 使用 MIPI 摄像头与陀螺仪。自定义配置可通过 `./run.sh -c config/board.yaml` 加载。

### 7. 打包部署到 RK3588

在 WSL 仓库根目录编译并打包，然后上传到 RK3588。

```bash
./build.sh
./package.sh
scp release/lowpower_detection-rk3588.tar.gz rock@BOARD_IP:/tmp/
```

编译成功后会重新生成 `release/lowpower_detection/`。`bin/` 存放主程序，`lib/` 存放板端共享库，`config/` 和 `models/` 存放配置与 RKNN 模型。`video/` 提供 MP4 输入，录像和性能统计分别写入 `clips/` 和 `log/`。用 `./build.sh --tests` 编译时，板端测试工具也会复制到 `tests/`。

在板上执行：

```bash
tar -xzf /tmp/lowpower_detection-rk3588.tar.gz
cd lowpower_detection
./run.sh --check
./run.sh --mp4-one
```

仓库有 `videos/people_crossing.mp4` 时，打包会提供它作为 `video/test1.mp4` 的默认样片。可在仓库的 `video/` 放入自定义 `test1.mp4` 至 `test4.mp4` 后重新编译打包。两份 MP4 预设默认只做本地录像。接实机摄像头时，修改 `config/default.yaml` 或用 `./run.sh -c config/board.yaml` 指定配置。

发布包复用板端的 FFmpeg、MPP 和 RKNN，随包提供匹配的 OpenCV 和 RGA。[兼容性与实板验证记录](problem/rk3588-jammy-deployment/README.md)。

---

## 配置

参见 [default.yaml](config/default.yaml) 和[配置字段说明](src/config/README.md)。

相对路径以程序工作目录为准。`script/run.sh` 从仓库根目录启动程序。已有的 `.config` 文件可通过 `-c` 或 `LPD_CONFIG` 继续加载。

CMake 将三份 YAML 模板安装到 `<prefix>/etc/low_power_detection`。使用安装后的程序时，可通过 `-c` 指定配置文件，从 `<prefix>/share/low_power_detection` 启动即可沿用模板中的模型相对路径。

### 采集模式

```yaml
cameras:
  - mode: camera
    url: "rtsp://admin:pass@192.168.1.101:554/stream"
    codec: h264
  - mode: file
    url: video/test1.mp4
  - mode: mipi
    url: /dev/video44
    width: 3840
    height: 2160
    pixel_format: nv12
  - mode: usb
    url: /dev/video81
    pixel_format: yuyv
```

### 关键参数

| 参数 | 默认值 | 描述 |
|------|--------|------|
| `model.img_size` | 640 | NPU 模型输入尺寸（640×640） |
| `model.conf_threshold` | 0.4 | 检测置信度阈值 |
| `model.nms_threshold` | 0.45 | NMS IoU 阈值 |
| `detection.proximity_area_ratio` | 0.12 | BBox 面积 > 12% → "接近" |
| `detection.alert_hold_time_ms` | 2000 | 无任何触发后退出 ALERT 的毫秒数 |
| `detection.watch_frame_skip` | 10 | WATCH 中每 N 帧推理一次（丢弃其余） |
| `detection.alert_frame_skip` | 5 | ALERT 中每 N 帧推理一次（非推理帧仍合成+录制） |
| `tracker.max_age` | 5 | 删除跟踪前最大连续丢失次数（推理帧中） |
| `tracker.min_hits` | 2 | 确认跟踪前最小连续命中次数 |
| `recording.width` | 1280 | 2×2 合成宽度（2 × 640 瓦片） |
| `recording.height` | 1080 | 2×2 合成高度（2 × 540 瓦片） |
| `streaming.bitrate` | 2000000 | 录制/推流码率（2 Mbps） |
| `streaming.rtmp.enabled` | true | 告警后启用 RTMP 推流 |
| `system.npu_core_mask` | 0 | NPU 核心：0=自动（三核并行），1~3=指定核心 |

### 陀螺仪晃动检测参数

| 参数 | 默认值 | 描述 |
|------|--------|------|
| `gyro.enabled` | false | 启用陀螺仪晃动检测 |
| `gyro.shake_threshold` | 15.0 | 角速度幅值阈值（°/s） |
| `gyro.shake_confirm_ms` | 200 | 幅值需持续高于阈值多久才确认晃动 |
| `gyro.shake_quiet_ms` | 2000 | 幅值需持续低于阈值多久才结束晃动 |
| `gyro.device` | （自动） | 手动输入设备路径（空 = 自动扫描 `/dev/input/event*`） |
| `gyro.misc_device` | `/dev/gyrosensor` | 传感器启用/禁用的杂项控制设备 |
| `gyro.calib_sysfs` | `/sys/class/sensor_class/gyro_calibration` | 校准 sysfs 节点 |

---

## 从源码构建

### 在 WSL 交叉编译

```bash
./build.sh                  # 默认构建主程序并更新发布目录
./build.sh --tests          # 同时构建并发布测试工具
./build.sh --clean --tests  # 先清理已有目标后重新构建
```

用 `JOBS` 可指定并行数，用 `BUILD_DIR` 可覆盖默认构建目录 `build-jammy/`。

### 依赖

| 库 | 用途 | 来源 |
|----|------|------|
| `librknnrt.so` | NPU 运行时（三核并行推理） | 瑞芯微 SDK |
| `librockchip_mpp.so` | 硬件编解码（H.264 解码 + 编码） | 瑞芯微 SDK |
| `librga.so` | 硬件图像处理（缩放/色彩转换/合成） | 瑞芯微 SDK |
| `ffmpeg-lite` | RTSP/RTMP 解复用、MP4 封装、RTMP 推流 | 瑞芯微 SDK / 自编译 |
| OpenCV 4.x | 图像处理、VideoCapture（FILE 模式） | 瑞芯微 SDK / 自编译 |
| yaml-cpp | YAML 配置解析 | 随仓库提供的 AArch64 静态库 |
| pthread, dl | 线程、动态加载 | 系统 |

---

## 测试

> 模块测试 · 压力测试 · 超参数扫描 — 硬件相关测试在 RK3588 板上运行。

### 构建测试

```bash
./build.sh --tests
```

测试程序发布到 `release/lowpower_detection/tests/`。

### 模块测试

单独验证各个模块。

| 测试 | 覆盖内容 |
|------|---------|
| `./test_capture <mp4> [帧数]` | FileReader：打开、读取 N 帧、循环、停止 |
| `./test_encoder [宽] [高] [帧数] [kbps]` | MppEncoder：初始化、编码、头信息、错误处理 |
| `./test_inference <model.rknn> [mp4] [帧数]` | RknnDetector：模型加载、单帧推理、延迟统计 |
| `./test_recorder [帧数] [宽] [高]` | Recorder：初始化、启动/写入/停止循环、重复循环 |

### 压力测试

持续负载以验证吞吐量和资源稳定性。

| 测试 | 覆盖内容 |
|------|---------|
| `./test_capture_stress <mp4> [路数] [秒]` | N 路并发 FileReader 读取、帧完整性、实际 FPS vs 目标 |
| `./test_encoder_stress [帧数] [宽] [高] [kbps]` | MppEncoder 持续编码 1000+ 帧、延迟分布（p50/p95/p99）、GOP、码率 |

### 超参数扫描

笛卡尔积遍历检测阈值以找到最优参数集。

```bash
./test_param_sweep <mp4文件> [最大组合数]
```

**扫描参数：**

| 参数 | 值 | 数量 |
|------|----|------|
| `model.conf_threshold` | 0.20, 0.30, 0.40, 0.50 | 4 |
| `detection.proximity_area_ratio` | 0.05, 0.08, 0.12, 0.15, 0.20 | 5 |
| `detection.watch_frame_skip` | 5, 10, 15 | 3 |
| `model.nms_threshold` | 0.30, 0.45, 0.60 | 3 |

总计：**72 种组合**（15 秒视频约 24 分钟）。

**输出：**
- `param_sweep_log.csv` — 每组合一行：参数、`alert_triggered`（是/否）、告警次数、生成的视频文件列表、运行时长
- 控制台摘要 — 按每个参数分组的告警率 + 最容易触发的 Top-5 组合

---

## 路线图

- [x] 项目骨架与架构设计
- [x] 配置单例与 YAML 解析器
- [x] 线程安全工具（FrameBuffer、MemoryPool、ThreadPool、Logger）
- [x] 所有模块的头文件接口
- [x] DMA 分配器 + RGA 辅助（硬件缩放/色彩转换封装）
- [x] MPP 解码器 + 编码器（硬件 H.264 编解码）
- [x] StreamLoader（FFmpeg + MPP）+ FileReader（OpenCV）+ V4L2 采集（MIPI/USB）
- [x] RKNN NPU 检测器（RGA 预处理 + YOLOv8 NMS）
- [x] 多 NPU 并行推理（3×RknnDetector 在 Core 0/1/2，ThreadPool 调度）
- [x] 跟踪器（IoU）+ 靠近 + 行为分析
- [x] InferenceEngine（两阶段并行检测 → 串行后处理）
- [x] 管道状态机（全局 WATCH ↔ ALERT，人 OR 晃动触发）
- [x] RGA 2×2 合成（4×640×640 → 1280×1080）
- [x] Recorder（MPP 编码 + FFmpeg MP4 封装）
- [x] StreamPusher（FFmpeg RTMP 推流）
- [x] 陀螺仪晃动检测（SH3001/L3G4200D 通过 Linux 输入子系统）
- [x] `run.sh` 多模式启动器（mp4/mipi/usb/mixed/sweep + --gyro）
- [x] 模块测试 + 压力测试 + 超参数扫描（7 个测试目标）
- [x] WATCH/ALERT 可配置跳帧（watch_frame_skip + alert_frame_skip）
- [x] 跟踪器僵尸轨迹修复（可配置 max_age/min_hits，零检测时重置）
- [x] 性能监控（StatsCollector：延迟百分位、分状态 FPS、丢帧率）
- [ ] RK3588 端到端集成测试

---

## 许可证

本项目基于 MIT 许可证授权。详见 [LICENSE](LICENSE)。

MIT License
