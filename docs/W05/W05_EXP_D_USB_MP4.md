# W5 实验 D｜USB 纯采集与驻车链路

RK3588 上已完成 USB 纯采集、固定 MP4 回归、USB 空场和单次入区验收。12 月 8 日补齐 V4L2、RKNN Tensor 和同帧证据。 [运行归档](../../runs/w05_exp_d/README.md)

## 本次代码修改

- **统一输入。** `FileReader` 和 `LocalCameraReader` 经 `InputAdapter → FrameHub` 发布自有 BGR24 帧，携带来源、相机、epoch、帧号、平面 stride、源时间和本机单调时间。推理与录像复用该帧接口。 [公共入口](../../src/capture/input_adapter.h) · [来源字段](../../src/utils/frame_source.h)
- **接通 USB 并明确缓冲归还。** 增加 MJPG 解码和实际帧率协商。V4L2 记录 `REQBUFS` 与各平面的 `EXPBUF` 返回值，出队后先解码与复制成应用自有帧，再 `QBUF`，最后发布给下游。 [V4L2 采集](../../src/capture/v4l2_capture.cpp) · [USB 交接](../../src/capture/local_camera_reader.cpp)
- **补齐推理和同帧证据。** 按帧区分新结果、跳帧、缓存与失败。启动时记录 RKNN 的模型及原生 Tensor 属性。USB 正例自动保存首个有检测框帧的原图、实际模型输入、原图坐标框和帧元数据。 [推理及抽样](../../src/inference/inference_engine.cpp) · [Tensor 查询与样本保存](../../src/inference/rknn_detector.cpp)
- **关联事件和录像。** 驻车触发保存源帧键、停留观测数和最大间隔。录像记录请求时段、实录首末帧和采样槽覆盖，便于和 MP4 包时间线核对。 [事件清单生成](../../src/recording/event_recorder.cpp)

## 实验安排与验收范围

在同一块 RK3588 上按顺序完成 USB 纯采集、固定 MP4 回归、USB 实时正负例。固定 MP4 先验证驻车规则和录像，随后用同一个公共帧接口接入 USB。12 月 7 日保留采集基线、W4 回归和 USB 正负例。12 月 8 日在同一 USB 模式下补录缓冲 ioctl、完整 Tensor 属性及一帧可追溯的模型输入。 [按日期查阅运行结果](../../runs/w05_exp_d/README.md)

驻车实验使用同一组阈值，目标在关注区内连续停留至少 `1000 ms`，相邻有效观测间隔至多 `400 ms`，触发后请求录制 `5000 ms`。USB 正例的关注区为原图坐标 `[320,360,960,720]`，按人员框底边中心确认是否入区。 [USB 实跑配置](../../runs/w05_exp_d/board-20261208/usb-closeout-single/config.yaml) · [驻车规则](../../src/analysis/parking_event.cpp)

## 1. USB 纯采集与实际出帧

| 检查项 | 12 月 7 日板端结果 |
| --- | --- |
| 节点与枚举 | UVC `/dev/video20`，720p 下枚举出 MJPG 30 FPS 和 YUYV 10 FPS。 |
| 请求与协商 | 请求 MJPG `1280×720 @ 15 FPS`，实际协商为单平面 MJPG `1280×720 @ 30 FPS`。`bytesperline=0`，`sizeimage=460800`。 |
| 测得的采集节奏 | 用户态收到 450 帧，实测 10.47 FPS。相邻接收间隔 P50/P95/最大为 100.01/100.10/103.93 ms。 |
| 停顿与连续性 | 记录 1 次等待超时。450 帧的驱动序号无缺口，时间戳持续递增，驱动标记的错误帧为 0。 |

先看 `modes.log` 里的可选档位，再看 `v4l2-ctl.log` 和应用的协商结果。实测 FPS 采用 `(帧数 - 1) / (末帧接收时间 - 首帧接收时间)`。MJPG 是压缩负载，每帧读 `bytesused` 指定的有效字节。`sizeimage` 是协商的缓冲大小，解码后的 BGR24 行步长为 3840 字节。12 月 8 日正例保持同一协商档位，该轮实测接收 19.91 FPS。两次实测对应不同采样时段。 [档位枚举](../../runs/w05_exp_d/board-20261207/capture-request-15/modes.log) · [V4L2 协商](../../runs/w05_exp_d/board-20261207/capture-request-15/v4l2-ctl.log) · [450 帧逐帧记录](../../runs/w05_exp_d/board-20261207/capture-request-15/capture.log) · [采集摘要](../../runs/w05_exp_d/board-20261207/capture-request-15/capture.json) · [12 月 8 日复测](../../runs/w05_exp_d/board-20261208/usb-closeout-single/chain.json)

## 2. 固定 MP4 回归

12 月 3 日的 W4 八项回归是对照基线。接入公共帧接口后，12 月 7 日用同一条 `people_crossing.mp4` 在 RK3588 上复跑。`FileReader` 的 `VideoCapture` 日志确认后端为 `FFMPEG`，实际解码 `640×360 @ 12 FPS` 共 186 帧。驻车和录像用媒体时间，回放速度另行控制送帧节奏。 [W4 基线](../W04/W04_EXP04_RECORDING_REGRESSION.md) · [MP4 后端日志](../../runs/w05_exp_d/board-20261207/mp4-positive/trace.log) · [读取器](../../src/capture/file_reader.cpp)

八项回归通过，覆盖正常入区、空场、区外、检测跳帧、推理失败、录制中断、慢消费者和录像输出目录不可创建的失败场景。正例第 1 帧首次入区，媒体时间为 83 ms，第 13 帧在 1083 ms 触发。期间有 13 次新观测，最大间隔 84 ms。请求区间 `[1083,6083) ms`，实际首末源帧为 13 和 72，源时刻为 1083 和 6000 ms。60 个采样槽全覆盖，录制文件完整解码。空场和区外均为零事件。 [八项回归汇总](../../runs/w05_exp_d/board-20261207/mp4-regression.json) · [正例事件清单](../../runs/w05_exp_d/board-20261207/mp4-positive/events/event-1796636476408180-25735-1.json) · [正例包时间线](../../runs/w05_exp_d/board-20261207/mp4-positive/recording-timeline.json)

## 3. USB 正负例与 15 FPS 判断

采集按 `dqbuf` 计数，发布按 `publish` 计数。`fresh` 表示 RKNN 推理和输出解析成功的新结果，成功检测到空场也计入。`skipped` 是跳过推理的帧，`cached` 是沿用历史检测的帧。驻车使用同一目标的新鲜观测，观察间隔按这些帧的本机单调接收时间计算。

| 用例 | 采集 / 发布 / 新结果 | 新结果关联帧的最大间隔 | 事件 |
| --- | --- | --- | --- |
| 12 月 7 日空场 | 291 / 290 / 287 | 53 ms | 零事件 |
| 12 月 7 日隔帧入区 | 446 / 445 / 225 | 136 ms | 一次触发，50 个槽全覆盖 |
| 12 月 8 日补证复测 | 371 / 370 / 188，另有 134 次跳帧、48 次缓存 | 105 ms | 第 249 帧单次触发，50 个槽全覆盖 |

12 月 7 日隔帧正例的整轮新结果约为 9.24 次/秒，触发前同一目标有 9 次新观测，最大间隔 136 ms。12 月 8 日补证正例的整轮新结果为 10.09 次/秒，在 `1596039–1597043 ms` 的 1004 ms 内有 11 次新观测，停留窗口内最大间隔 104 ms。若关注应用何时收到结果，可看 `infer` 阶段的 `trace_ns`，本轮新结果日志间隔 P95 为 134.50 ms、最大 140.63 ms。 [空场报告](../../runs/w05_exp_d/board-20261207/usb-negative-clear/chain.json) · [12 月 7 日隔帧正例](../../runs/w05_exp_d/board-20261207/usb-positive-single/chain.json) · [12 月 8 日复测报告](../../runs/w05_exp_d/board-20261208/usb-closeout-single/chain.json)

这两个正例说明，在这组场景和阈值下，低于 15 次/秒的新检测仍能触发并录全。判断某一轮是否够用，要核对同一目标的连续观测、最大间隔、触发次数和录像覆盖。摄像头固定 15 FPS 采集档位本轮未协商到。

12 月 8 日第一轮在一次新鲜空场观测后重新布防，随后再次触发，两段录像均完整。运行归档保留随后从空场开始、只入镜一次的单次触发验收轮次。

### 录像覆盖如何查

以 `event_id` 串联触发日志、事件清单和 MP4。事件 JSON 的 `requested_ms` 为半开区间，`first_frame`、`last_frame` 记录实际源时刻和采样槽。先看首尾缺槽与 `internal_gaps`，再用包时间线、包数和解码帧数核对输出文件。

12 月 8 日请求 `[1597043,1602043) ms`，时基为本机单调时钟。实际首末源帧为 249、346，源时刻为 1597043、1601911 ms，槽号为 0、49。10 FPS 录像共 50 个槽，均有对应帧，完整解码 50 帧，状态 `READY`。输出 H.264 MP4 为 `1280×1080`，封装时长 4.968 s。验收按事件请求区间内的采样槽覆盖判断，文件时长由实际包时间戳和持续时长决定。 [事件清单](../../runs/w05_exp_d/board-20261208/usb-closeout-single/events/event-1796720070736335-27411-1.json) · [包时间线](../../runs/w05_exp_d/board-20261208/usb-closeout-single/recording-timeline.json) · [录像](../../runs/w05_exp_d/board-20261208/usb-closeout-single/clips/2026-12-08/event-1796720070736335-27411-1.mp4)

## 4. 公共帧、缓冲取还和同帧核对

帧键为 `(source_id, camera_id, source_epoch, frame_id)`。`source_id` 区分 USB 和 MP4，`camera_id` 是逻辑相机位。输入重开或文件回绕时进入新 epoch，`frame_id` 从 0 开始。旧字段 `frame_index` 继续用于与现有事件记录关联。MP4 的源时间属于媒体时钟，源呈现时间不可用时，日志标记按源帧率估算。USB 保留 V4L2 的驱动时间和 flags，同时在 `DQBUF` 成功返回后打本机单调时间。 [公共帧定义](../../src/utils/frame_source.h) · [逐帧字段](../../src/utils/frame_trace.cpp)

两个输入都发布引用计数管理的 BGR24 图像，宽高和行步长取自各自的图像对象。MP4 解码后复制出自有图像，本轮发布宽高为 640×360。USB 另外携带原始 MJPG 平面的 stride、offset 和 bytesused，发布宽高为 1280×720。下游消费的是应用自有图像，最后一个引用释放时回收像素内存。USB 驱动缓冲单独在发布前由采集线程归还。 [帧发布](../../src/capture/input_adapter.cpp) · [USB 归还路径](../../src/capture/local_camera_reader.cpp)

### `REQBUFS`、`EXPBUF`、`DQBUF` 和 `QBUF`

12 月 8 日 `VIDIOC_REQBUFS` 使用 MMAP，`ret=0`，请求 4 个缓冲，返回 4 个。各缓冲的 plane 0 均成功执行 `VIDIOC_EXPBUF`，当时返回 FD 4–7。`DQBUF` 与 `QBUF` 按帧键、Buffer Index、驱动序号和时间戳配对，371 对全部成功。应用侧持有时间用 `(qbuf.trace_ns - dqbuf.recv_ns) / 10^6` 计算，包含出队后的转换、复制和归还。全轮 P50/P95/最大为 **18.48 / 22.40 / 23.57 ms**。 [V4L2 与逐帧日志](../../runs/w05_exp_d/board-20261208/usb-closeout-single/trace.log)

| 第 129 帧的核对项 | 记录 |
| --- | --- |
| 帧与驱动缓冲 | `usb:0 / 0 / 1 / 129`，驱动序号 129，Buffer Index 1，`stride:offset:bytesused=0:0:120028` |
| 源时间与接收时间 | `source_us=1590967111`，时钟域 `v4l2_monotonic`，`recv_ns=1591015329143` |
| 交接和归还 | `handoff_owned` 时应用持有 `1280×720` BGR24，步长 3840 字节。`qbuf.trace_ns=1591033774138`，持有约 18.445 ms，归还后发布。 |
| 实际模型输入 | RGB NHWC `uint8`，`[1,640,640,3]`，1,228,800 字节。整图直接缩放，横向比例 0.5，纵向比例 640/720，四边 padding 均为 0。 |
| 原图坐标框 | 横纵坐标分别按各自比例回映。共 1 个框，`xyxy=(972.75,3.375,1279.25,716.625)`，类别 ID 为 5，分数为 0.5293。 |

日志里这帧依次经过 `dqbuf → handoff_owned → qbuf → publish → sample_saved → infer`。首个有框的样本用于核对像素和坐标，第 249 帧是独立的驻车触发帧，两者都可以按各自帧键追溯。 [帧元数据](../../runs/w05_exp_d/board-20261208/usb-closeout-single/clips/samples/129/frame.csv) · [样本尺寸](../../runs/w05_exp_d/board-20261208/usb-closeout-single/clips/samples/129/sample.csv) · [无损原图](../../runs/w05_exp_d/board-20261208/usb-closeout-single/clips/samples/129/original.ppm) · [实际模型输入](../../runs/w05_exp_d/board-20261208/usb-closeout-single/clips/samples/129/input_rgb_nhwc_u8.bin) · [原图框](../../runs/w05_exp_d/board-20261208/usb-closeout-single/clips/samples/129/detections.csv)

## 5. 设备链路、Tensor 属性与内存边界

| 阶段 | 实测格式和模块 | 缓冲和完成证据 |
| --- | --- | --- |
| USB 采集与解码 | MJPG `1280×720`。stb_image 在 CPU 解码 JPEG，OpenCV 转 BGR24。 | 应用直接读取驱动 MMAP 的压缩字节。解码生成新图，逐行复制到工作区再建立应用自有帧。发布时驱动缓冲已归还。 |
| 固定 MP4 | OpenCV `VideoCapture`，实际后端 `FFMPEG`，输出 BGR24。 | 应用自有 `cv::Mat` 通过公共入口发布。MP4 日志可核对 VideoCapture 后端。 |
| RGA 预处理 | BGR24 经 `imresize` 和 `imcvtcolor` 变成 `640×640` RGB。 | 两个 API 均成功后才记 `module=RGA`，12 月 8 日的 188 个新结果均走该路径。RGA 导入自有分配的 DMA32 暂存，CPU 在 `Mat` 与暂存间复制，再把 RGB 复制到检测器的模型输入缓冲。 |
| RKNN | `rknn_inputs_set` 提交应用的 RGB NHWC `uint8`，`rknn_run` 执行，`rknn_outputs_get` 用 `want_float=1` 取应用侧浮点输出。 | 后处理完成后释放输出。产品路径中 RGA 输出和 RKNN 输入之间已有独立应用缓冲和复制。 |
| 事件与录像 | FrameHub 分给推理及录像，Recorder 选取录像帧，MPP 编码 H.264，FFmpeg 封装。 | 录像侧可暂存同一 BGR `cv::Mat` 引用，编码队列持有自己的副本。转换后的 I420 复制入 MPP 内部 `MppBuffer`，编码完成取包后释放引用。 |

录像日志记录了 `[MppEncoder] initialized 1280x1080 10fps 2000kbps codec=264`。结合编码器的 `encode_put_frame`、`encode_get_packet` 调用路径以及可解码的 H.264 输出，可以确认 MPP 参与了录像编码。 [板端日志](../../runs/w05_exp_d/board-20261208/usb-closeout-single/trace.log) · [编码器实现](../../src/utils/mpp_encoder.cpp)

板端三个 NPU core 均取得 1 输入和 1 输出，模型与原生 Tensor 共 12 条属性记录。`images` 为 `[1,640,640,3]`、NHWC、FP16，宽 stride 640，模型与原生大小均为 2,457,600 字节。`output0` 为 `[1,84,8400]`、FP16，SDK layout 为 `UNDEFINED`，模型大小 1,411,200 字节，原生大小 1,478,400 字节。两张量返回 `qnt_type=2`、`zp=0`、`scale=1`。SDK 查询描述模型张量，应用提交和取回的表示由各自的调用参数指定。 [板端 Tensor 与模块日志](../../runs/w05_exp_d/board-20261208/usb-closeout-single/trace.log) · [预处理](../../src/utils/rga_helper.cpp) · [编码](../../src/utils/mpp_encoder.cpp)

本周核对了 MMAP 映射、应用层帧引用共享、RGA 自有 DMA32 暂存和显式复制点。`EXPBUF` 成功确认 V4L2 可导出 FD，USB MJPG 实跑走 CPU 解码。预处理调用采用 RGA API 的同步返回，复制前后有 DMA 同步调用。完整共享 FD 的跨硬件时序、缓存一致性及 CPU/DDR 性能对照留到后续阶段。当前固定 MP4 使用 FFmpeg 后端，W6 的 MPP 文件回放和 W7 的多路负载另行验收。

## 6. 复跑和离线核对

### 在 WSL 构建板端包

从 `lowpower_detection` 根目录执行。发布目录选在构建目录内，便于区分实验版本。

```bash
export BUILD_DIR="$PWD/build-w05-d"
export RELEASE_ROOT="$BUILD_DIR/board-release"
JOBS=6 ./build.sh --tests
./package.sh
```

将发布的 `$RELEASE_ROOT/lowpower_detection-rk3588.tar.gz` 解压到 RK3588 的独立目录。包内有 `experiments/w05_d/run_w05_exp_d_on_board.sh`，板端需要 `v4l2-ctl`、Python 3、`ffprobe` 和 `ffmpeg`。

### 在板端执行各阶段

先确认实际摄像头节点和档位，再执行纯采集和 MP4 回归。以下为本次板端的参数。

```bash
release="$PWD/lowpower_detection"
run="$release/experiments/w05_d/run_w05_exp_d_on_board.sh"
"$release/script/run.sh" --check
v4l2-ctl --list-devices
v4l2-ctl -d /dev/video20 --list-formats-ext
bash "$run" capture "$release" capture-usb /dev/video20 MJPG 1280 720 15
bash "$run" mp4 "$release" mp4-check
```

复制 USB 模板，按实际画面确认关注区。空场用逐帧推理，隔帧正例使用 `watch_frame_skip: 2` 和 `alert_frame_skip: 2`。实验录像用 10 FPS 采样。一轮正例从空场开始，入镜站稳约 4 秒后退出，保持画面无人直到录像收尾。每次运行用新的结果目录。

```bash
sed -e 's|url: /dev/video0|url: /dev/video20|' -e 's/^  fps: 12$/  fps: 10/' \
    "$release/config/parking_usb_exp_d.yaml" > usb.yaml
sed -e 's/watch_frame_skip: 1/watch_frame_skip: 2/' \
    -e 's/alert_frame_skip: 1/alert_frame_skip: 2/' usb.yaml > usb-skip2.yaml
bash "$run" usb "$release" usb-negative ./usb.yaml ./capture-usb/capture.json negative 15
bash "$run" usb "$release" usb-positive ./usb-skip2.yaml ./capture-usb/capture.json positive 45
```

### 用归档重新核对

从 `lowpower_detection` 根目录运行。报告检查 USB 模式、取还顺序、同帧产物、Tensor 查询以及单次触发与录像覆盖。这个命令只读取 `runs/` 归档。

```bash
baseline=runs/w05_exp_d/board-20261207
accepted=runs/w05_exp_d/board-20261208/usb-closeout-single
report=$(mktemp)
python3 test/report_w05_exp_d.py chain "$accepted/trace.log" --clips "$accepted" \
    --expect positive --same-usb-mode "$baseline/capture-request-15/capture.json" \
    --samples "$accepted/clips/samples" --output "$report"
```
