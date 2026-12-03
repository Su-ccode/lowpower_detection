# W04 实验 4 独立取帧与录像覆盖回归

2026-12-03 在 RK3588 完成八项固定文件回归。驻车事件通过采集旁路取得本路原始画面，录像线程按配置的帧率选帧，使用现有 Recorder 和 MppEncoder 写入 MP4。检测帧可以主动跳过或失败，已触发的录像继续从采集旁路取帧。传统靠近告警另跑一轮，正常产出录像。 [录像调度](../src/recording/event_recorder.cpp) · [采集旁路](../src/capture/capture_manager.cpp) · [传统告警复跑](../runs/w04_exp04/board-20261203/legacy.log)

## 事件记录

每个请求在 `recording.output_dir/events/<event_id>.json` 留下一条最终记录。触发日志、录像文件名和最终记录使用同一 ID。JSON 包含触发帧、请求的半开时间区间、实际首末帧及其源时间、内部缺口、编码队列统计、输出路径和最终状态。

录像覆盖按采样槽计算。实验使用 12 fps，5 秒窗口需要 60 个槽。内部缺口的 `slots` 使用半开编号区间，另记录相邻两个已写入帧的源时间。首尾缺口单列。板端对封装文件重新解码，覆盖完整且可读记为 `READY`，文件可读且覆盖不足记为 `PARTIAL`，无可用片段记为 `FAILED`。实时摄像头路径已接线，本轮验收输入为单路 MP4。

## 实板结果

| 用例 | 结果 | 录像覆盖 |
| --- | --- | --- |
| 入区正例 | 第 13 帧触发，`READY` | 请求 `[1.083, 6.083) s`，实际第 13–72 帧，60 帧，输出 5.000333 s |
| 空场 | 24 帧均为空场，零事件 | 无录像 |
| 区外经过 | 179 帧有人在区外，零事件 | 无录像 |
| 主动丢检测帧 | 每三帧丢一帧，触发仍在第 13 帧，`READY` | 窗口内跳过检测的 20 帧均进入录像，完整 60 帧 |
| 推理失败 | 第 13 帧记录 `inference_failed`，等第 14 帧触发，`READY` | 请求 `[1.167, 6.167) s`，实际第 14–73 帧，60 帧 |
| 录制中 SIGINT | 队列排空且文件可播放，`PARTIAL` | 实际第 13–27 帧，15 帧，输出 1.250333 s，末尾缺 45 个槽 |
| 放慢编码消费者 | 每帧加 200 ms，`PARTIAL` | 队列容量 4、峰值 4、丢弃 33，写入 27 帧，记录 21 段内部缺口 |
| 模拟输出目录不可创建 | 有触发和最终记录，`FAILED` | 无可用 MP4 |

五个可用 MP4 均用 Windows FFplay 播放至结束，并在板端用 FFmpeg 完整解码。各片段的包级 PTS 逐个和对应源帧的相对时间核对一致。慢消费者样例仍有 5.000333 s 的播放时长，但中间缺 33 个应录帧，因此覆盖不足。 [校验汇总](../runs/w04_exp04/board-20261203/summary.json) · [正例包时间线](../runs/w04_exp04/board-20261203/positive/event-timeline.json) · [提前退出包时间线](../runs/w04_exp04/board-20261203/shutdown/event-timeline.json) · [慢消费者包时间线](../runs/w04_exp04/board-20261203/slow/event-timeline.json)

## 面试复述

> 固定样片从 0 编号。驻车开启后，第 1 帧首次确认同一目标的脚点在关注区内，源时间是 0.083 秒。到第 13 帧，也就是 1.083 秒，新鲜入区观测累计满 1 秒，相邻有效观测的间隔也都在 400 ms 以内，所以这帧触发。我请求录制源视频的 `[1.083, 6.083) s`。按 12 fps 应录 60 帧，实际写入第 13–72 帧，首末帧的源时间是 1.083 和 6.000 秒。第 73 帧到了右端点，属于窗口之外。
>
> 查丢帧时，我先用 `event_id` 把触发日志、事件 JSON 和 MP4 对上。检测侧看 `injected_drop` 或 `inference_failed`，录像侧看 `queue.dropped`、`internal_gaps` 和首尾缺失。在主动跳帧回归中，窗口内跳过检测的 20 帧仍全部写入录像。放慢编码后，队列容量、峰值都是 4，实际丢了 33 帧，只写入 27 帧。这个文件仍能播约 5 秒，所以我会用 `ffprobe` 核对输出时长，再用事件记录确认源片段确实缺帧，状态是 `PARTIAL`。

[正例触发与收尾日志](../runs/w04_exp04/board-20261203/positive/trace.log) · [正例事件 JSON](../runs/w04_exp04/board-20261203/positive/event-1796281383507839-242953-1.json) · [跳帧回归日志](../runs/w04_exp04/board-20261203/drop/trace.log) · [慢消费者事件 JSON](../runs/w04_exp04/board-20261203/slow/event-1796281453553761-244837-1.json)

## 复跑

在 WSL 项目目录构建并打包。把发布包和回归脚本上传到 RK3588 的新目录，确认发布目录里有 `video/people_crossing.mp4` 和 `config/parking_mp4.yaml`。运行脚本会创建本轮输出目录，保留每个用例的配置、日志、事件 JSON、MP4 和包时间线。 [回归脚本](../test/run_w04_exp04_on_board.sh)

```bash
# 在 WSL 构建并打包。
JOBS=4 ./build.sh --tests
./package.sh
```

```bash
# 在 RK3588 上，进入包含 script、config 和 video 的发布目录。
./script/run.sh --check
bash /path/to/run_w04_exp04_on_board.sh "$PWD"
```

正常结束时输出 `PASS: all eight recording regression scenarios`。可在各用例目录用 `event_id` 搜索触发与收尾日志；包级时间线用于核对片段播放时长，源区间以事件 JSON 的 `first_frame`、`last_frame` 和 `internal_gaps` 为准。
