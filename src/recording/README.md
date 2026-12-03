# `src/recording/` — 录像模块

传统告警把 2×2 合成帧硬件编码为 MP4。驻车告警从对应通道独立取帧，并逐事件记录录像覆盖。

## 文件

| 文件 | 说明 |
|------|------|
| [recorder.h](recorder.h) | 录像器接口 — MPP H.264 编码 + FFmpeg MP4 mux |
| [recorder.cpp](recorder.cpp) | 录像器实现 |
| [event_recorder.h](event_recorder.h) · [event_recorder.cpp](event_recorder.cpp) | 驻车事件取帧、录像窗口和覆盖记录 |

## 驻车录像与覆盖核对

打开 `parking_event.enabled` 时，采集线程把同一通道的画面送入推理队列和录像旁路。检测线程按新鲜观测提交时间窗口，`EventRecorder` 从采集旁路按 `recording.fps` 选帧，再由现有 `Recorder` 和 `MppEncoder` 编码。MP4 回放用源媒体时间，实时输入用采集时的单调时钟。驻车文件保存单路采集画面，传统告警保存 2×2 合成画面。

| 改进 | 实现与查证 |
| --- | --- |
| 录像取帧独立于推理回调 | 保留触发前短历史，检测跳帧或失败时，已经触发的录像继续按自己的采样槽取帧。 [EventRecorder](event_recorder.cpp) |
| 逐事件追踪实际覆盖 | 用同一 `event_id` 关联触发日志、MP4 和 `recording.output_dir/events/<event_id>.json`。JSON 保存请求区间、实际源首末帧、首尾缺失、内部缺口、路径和状态。 [字段与实板回归](../../docs/W04_EXP04_RECORDING_REGRESSION.md#事件记录) |
| 队列和收尾可核查 | `recording.queue_capacity` 默认 30 帧。每段分别记容量、入队高水位和实际丢弃数，正常停止时排空队列并写完 MP4。实验五沿用实验四的慢消费者和正常退出证据。 [慢消费者验收](../../docs/W04_EXP05_SLOW_CONSUMER.md) |

查录像时先用事件 ID 对上请求，再用事件 JSON 看实际源时间和缺口，最后用 `ffprobe` 的包级 PTS、DTS 和 duration 核对输出时间轴。输出达到请求时长时，仍要检查内部缺口。 [面试复述](../../docs/W04_EXP04_RECORDING_REGRESSION.md#面试复述)

## 传统告警数据流

```
Pipeline (ALERT 模式)
  │  composeGrid() → 1280×1080 BGR 合成帧
  ▼
Recorder::write(composite_frame)
  │
  └── 提交至编码队列

编码线程
  ├── MppEncoder::encodeFrame(bgr, 1280, 1080)
  │     ├── [RGA] imcvtcolor(BGR → YUV420P)     # 硬件颜色空间转换
  │     ├── mpp_encode_put_frame()               # MPP H.264 编码
  │     └── mpp_encode_get_packet() → H.264 NAL  # 取编码输出
  │
  ├── 用单调时钟采样时间生成 AVPacket 的 PTS/DTS
  └── av_interleaved_write_frame()               # FFmpeg MP4 写入
```

## 接口

```cpp
Recorder rec;
rec.initialize(config);              // 创建 clips/ 目录

// ALERT 开始
rec.start();                         // 打开当日目录下的 MP4
                                     // → MPP 编码器 (1280×1080 H.264)
                                     // → FFmpeg MP4 muxer

// ALERT 期间
rec.write(composite_frame);          // 入队，后台编码 + 写入

// ALERT 结束
std::string path = rec.stop();       // 处理完队列中的帧 → 写 MP4 trailer → 返回路径
// → path = "clips/2026-07-26/alert_20260726_143052_123456.mp4"
```

## 编码参数

| 参数 | 值 | 来源 |
|------|-----|------|
| 分辨率 | 1280×1080 | `config.output_width/height` |
| 编码器标称帧率 | 25 fps | `config.output_fps`，实际播放间隔按采样时间写入 |
| 码率 | 2 Mbps (VBR) | `config.stream_bitrate` |
| 编码器 | H.264 Baseline | MPP 硬件编码 |
| 封装 | MP4 | FFmpeg avformat |

## 硬件加速

- **MPP 编码**: RK3588 硬编码 H.264，比 CPU 软编码快 10× 以上
- **RGA 颜色转换**: BGR → YUV420P，比 `cv::cvtColor` 快 3~5×
- RGA 失败自动回退 OpenCV 软件转换

## 输出

```
clips/
 └── 2026-07-26/
     └── alert_20260726_143052_123456.mp4
```

## 与 Pipeline 联动

传统告警由 Pipeline 状态机打开、写入并关闭 Recorder。

```
Pipeline::enterAlert()
  → Recorder::start()             # 创建新 MP4 文件

Pipeline::onInferCycle() [ALERT，有新画面]
  → composeGrid()                 # 4×640×640 → 1280×1080
  → Recorder::write(composite)    # 逐帧写入

Pipeline::exitAlert()
  → path = Recorder::stop()       # 收尾 MP4 → 返回文件路径
  → StreamPusher::pushTask(path)  # 推流
  → FileSender::sendFile(path)    # TCP 发送 (可选)
```
