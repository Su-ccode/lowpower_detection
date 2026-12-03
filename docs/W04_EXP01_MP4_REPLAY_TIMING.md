# W04 实验 1 同帧回归复查与 MP4 回放计时

2026-12-03 完成实验一的同帧复查、代码接入和 WSL 验证。新版程序的 RK3588 实板复验待补，当天板端未连接。

## 同帧回归

沿用 W3 在 RK3588 的实跑记录。固定样片为 `people_crossing.mp4`，共 186 帧。已在发布入口复跑第 54、108、126、185 帧，四帧的原图、实际模型输入和检测 CSV 均与原归档逐字节一致。主程序与同模型单图重放的检测分数、NMS 后原图框一致。 [W3 实验 4](../../base/03_yolov8_demo/docs/W03_EXP04_MAIN_VIDEO_REGRESSION.md#抽样结果) · [发布入口复跑日志](../../base/03_yolov8_demo/runs/main_video_regression/board-20261201/release-entry/comparison.log) · [主程序与同模型重放对照](../../base/03_yolov8_demo/runs/main_video_regression/board-20261201/main_vs_replay.csv)

九输出单图 demo 和视频主程序共用同一份无损原图。以第 54 帧为例，原图为 `640×360`，demo 的 letterbox 上下各填充 140 像素，主程序直接缩放到 `640×640`。两条路径最早在提交给模型的输入像素出现差异。原图、提交输入、回映所需参数和检测框均可查原归档。 [主程序第 54 帧](../../base/03_yolov8_demo/runs/main_video_regression/board-20261201/main/54/) · [单图 demo 第 54 帧](../../base/03_yolov8_demo/runs/main_video_regression/board-20261201/demo/54/)

## 源媒体时间与告警

`FileReader` 保留现有采集时间戳，并为文件帧提供 `media_time_ms`。该字段取解码后的呈现时间，以首帧为零，经推理回调传给状态机。关闭陀螺仪的单路 MP4 用它计量 `alert_hold_time_ms`。实时输入、多路输入和启用陀螺仪的会话使用本机单调时钟。 [FileReader](../src/capture/file_reader.cpp) · [状态机](../src/pipeline/pipeline.cpp) · [时钟使用说明](../src/pipeline/README.md)

| 送帧速度 | 帧时间对照 W3 清单 | 告警进入 → 退出的媒体时间 | 实际经过时间 |
| --- | --- | --- | --- |
| 12 fps | 186/186，最大差 0 ms | 0 → 2000 ms | 2008 ms |
| 24 fps | 186/186，最大差 0 ms | 0 → 2000 ms | 998 ms |

逐帧比对以 W3 的 `PTS × time_base` 转换成毫秒取整。OpenCV 从第 178 帧起返回无效时间，程序按样片源帧率 12 fps 估算，末帧得到 15,417 ms。变帧率视频在估算段可能有偏差。 [固定视频的逐帧 PTS 清单](../videos/people_crossing.ffprobe.json)

告警用 WSL 上的实际读取和状态机验证，两轮注入同一组检测结果，首帧有人靠近，后续均无靠近。配置 `watch_frame_skip=1`、`alert_frame_skip=2`、`alert_hold_time_ms=2000`。短片播完且媒体时间尚未达到保持阈值时，告警持续到程序停止并收尾。循环回放第二轮的第一帧从 15,500 ms 继续累计。

## 构建与实板复验

在 `lowpower_detection` 项目根目录交叉编译通过。

```bash
cmake --build build-jammy --target low_power_detection test_capture test_config --parallel 4
```

RK3588 接回并部署新版程序后，从发布目录运行 `./run.sh --mp4-one`，用 `回放进入告警` 和 `回放退出告警` 日志核对 `media_time_ms`，同时检查录像。 [单路 MP4 配置](../config/mp4_one.yaml)
