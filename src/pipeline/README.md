# `src/pipeline/` — 管道模块

全局 WATCH/ALERT 状态机 + RGA 2×2 合成，是整个系统的调度中心。
ALERT 支持双触发源：人体靠近 (NPU) **或** 车身晃动 (陀螺仪)，两者通过 OR 逻辑联动。

## 文件

| 文件 | 说明 |
|------|------|
| [pipeline.h](pipeline.h) | 管道接口 — 全局状态机 + composeGrid 声明 |
| [pipeline.cpp](pipeline.cpp) | 管道实现 — 状态转换 + RGA 合成 |

## 状态机

```
          ┌──────────────────────────────────────────┐
          │               WATCH                       │
          │  - 低帧率扫描 (每10帧推理1次)              │
          │  - 更新 latest_frames_[4]                  │
          │  - 检查: 任意通道 is_close?                  │
          │  - 检查: gyro_reader_->isShaking()?         │
          └────────────┬─────────────────────────────┘
                       │ person_close OR shaking → enterAlert()
                       ▼
          ┌──────────────────────────────────────────┐
          │               ALERT                       │
          │  - 每帧处理 (高帧率)                       │
          │  - composeGrid() → 1280×1080               │
          │  - Recorder::write(composite)              │
          │  - 检查: 全部通道无 close AND 无晃动 > 2s?  │
          └────────────┬─────────────────────────────┘
                       │ 保持时间到期 → exitAlert()
                       ▼
          ┌──────────────────────────────────────────┐
          │  退出 ALERT                                │
          │  - Recorder::stop() → MP4 路径             │
          │  - StreamPusher::pushTask(path)            │
          │  - FileSender::sendFile(path)              │
          │  - → WATCH                                 │
          └──────────────────────────────────────────┘
```

**全局 ALERT 策略**: 任意通道有人靠近 **或** 陀螺仪检测到晃动 → 立即 ALERT。
全部通道无人靠近 **且** 晃动停止，持续达到 `alert_hold_time_ms` 后返回 WATCH。
无冷却期 (WATCH→ALERT 零延迟)，默认保持 2 秒 (ALERT→WATCH)。

关闭陀螺仪的单路 MP4 回放用源媒体时间计算保持期。帧的呈现时间由读取器直接取得，首帧归零。
时间戳缺失或倒退时按源帧率估算并记录警告，变帧率视频在估算段可能有偏差。配置中的 `fps` 可以改变送帧速度。
没有新帧时媒体时间不推进，循环回放时继续累计，程序停止时照常收尾录像。实时输入、多路输入和启用陀螺仪的会话用本机单调时钟。

### 驻车录像

启用 `parking_event` 后，采集线程把一路画面分别交给推理队列和录像旁路。推理按新鲜观测决定触发帧和录像区间。录像线程从旁路按 `recording.fps` 选择帧，复用 Recorder 和 MppEncoder。文件回放按源媒体时间取帧，实时输入按采集时的单调时钟取帧。驻车录像写入该路采集画面，传统告警继续使用原有合成录像。

录像结束后，`recording.output_dir/events/<event_id>.json` 记录请求、实际首末帧、内部缺口、队列统计和文件状态。完整覆盖且可读为 `READY`，文件可读而采样槽缺失为 `PARTIAL`，无法生成可用片段为 `FAILED`。编码队列的容量可在 `recording.queue_capacity` 指定，默认 30 帧。

### ALERT 触发源

| 触发源 | 来源 | 机制 |
|--------|------|------|
| 人体靠近 | InferenceEngine 回调 `InferResult` | `result.alert_triggered` (任意通道 bbox 面积 > 阈值) |
| 车身晃动 | GyroReader 轮询 | `gyro_reader_->isShaking()` (原子变量, lock-free) |

> 两个触发源可同时或独立触发。只有两者都消失且超过 `alert_hold_time_ms` 才退出 ALERT。

## 2×2 合成 (composeGrid)

```
输入: latest_frames_[0..3]  (640×640 BGR, 带检测框)
  │
  ├── 通道 0: [RGA] imresize(640×640 → 640×540) → tile @ (0, 0)
  ├── 通道 1: [RGA] imresize(640×640 → 640×540) → tile @ (640, 0)
  ├── 通道 2: [RGA] imresize(640×640 → 640×540) → tile @ (0, 540)
  ├── 通道 3: [RGA] imresize(640×640 → 640×540) → tile @ (640, 540)
  │
  └── 缺失通道 → 黑色 640×640 tile → 缩放至 640×540
  │
输出: 1280×1080 BGR 合成图
```

```
    640        640
  ┌───────┬───────┐
  │       │       │
  │ ch0   │ ch1   │ 540
  │       │       │
  ├───────┼───────┤
  │       │       │
  │ ch2   │ ch3   │ 540
  │       │       │
  └───────┴───────┘
```

**RGA 优先 + CPU fallback**: 每路先尝试 RGA `imresize`，失败则使用 `cv::resize` + `cv::copyTo`。

## 初始化流程

```cpp
Pipeline::initialize(config)
  ├── CaptureManager::initialize()          # 创建 4 路采集器
  ├── InferenceEngine::initialize()         # 加载 RKNN 模型 (3 核各一份)
  │     ├── setResultCallback(onInferResult)  # 更新各通道最新画面和触发状态
  │     └── setCycleCallback(onInferCycle)    # 本轮结果处理完后更新告警和录像
  ├── GyroReader::initialize(config)        # 扫描/校准/启停陀螺仪 (可选)
  ├── Recorder::initialize()               # 创建 clips/ 目录
  ├── StreamPusher::initialize()           # 读取 RTMP URL
  └── FileSender::initialize(config)       # 读取 TCP 端口 (可选)
```

## 回调驱动的运行模型

Pipeline 不持有独立主循环线程。推理结果由 `InferenceEngine` 通过回调推送：

```
InferenceEngine::inferLoop() (独立线程)
  ├→ Pipeline::onInferResult(result) → 更新最新画面和靠近状态
  └→ Pipeline::onInferCycle()
       ├── WATCH: 检查 any_close OR isShaking → enterAlert()
       └── ALERT: 有新画面时合成一次并调用 Recorder::write()
                  → 用单调时钟检查保持时间 → exitAlert()
                        ├── StreamPusher::pushTask(mp4_path)
                        └── FileSender::sendFile(mp4_path)
```

单次播放的文件到达 EOF 后，推理循环仍会检查告警保持时间，随后正常封尾录像。

## 统计

```cpp
pipeline.printStats();
// ========== Pipeline 统计 ==========
//   Channel count: 4
//   Alert count: 3
//   State: WATCH
//   Gyro enabled: yes
// ====================================
```
