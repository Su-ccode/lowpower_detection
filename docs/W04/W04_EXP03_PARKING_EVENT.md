# W04 实验 3 驻车触发与录像

2026-12-03 完成手写观测验证和 RK3588 实板联调。驻车状态通过 YAML 的 `parked` 字段注入。 [实验配置](../config/parking_mp4.yaml)

## 驻车规则

人员框回映到原图后，以底边中心判断是否入区。本实验用矩形关注区，边界计入区内。同一跟踪 ID 有 1,000 ms 的持续入区观测且相邻有效观测间隔最多 400 ms 时，发出一笔 5,000 ms 的录像请求。推理失败和复用结果都不能继续累计。一次新鲜观测确认区内无人，或者驻车关闭，才会为下一轮重新布防。已有录像窗口结束后才接受下一笔请求。 [事件判定](../src/analysis/parking_event.cpp) · [推理接入](../src/inference/inference_engine.cpp) · [录像接入](../src/pipeline/pipeline.cpp)

## 手写观测

| 用例 | 结果 | 触发帧与录像窗口 |
| --- | --- | --- |
| 4.00–5.00 s 每隔 250 ms 有一次新鲜入区观测 | 候选转为已触发，目标持续停留到 11.00 s 仍只有一笔请求 | 第 4 帧，`[5.000, 10.000) s` |
| 4.50 s 推理失败 | 4.75 s 时发现有效观测间隔为 500 ms，重新计时 | 5.00 s 时无请求 |
| 4.50 s 复用上一帧检测 | 与推理失败用例相同，从 4.75 s 重新计时 | 5.00 s 时无请求 |
| 空场、区外经过、驻车关闭 | 各用例均零请求 | 无 |

另验证了 400 ms 的间隔边界、不同目标分别计时、空场后重新布防，以及连续请求的录像窗口不重叠。测试输出逐条记录帧号、时间、前后状态、原因和请求。 [测试序列](../test/test_parking_event.cpp) · [板端测试输出](../runs/w04_exp03/board-20261203/parking-unit.log)

## RK3588 实板

固定文件 `people_crossing.mp4` 的两轮回放各处理 186 帧，逐帧媒体时间与 W3 清单在毫秒精度下全部一致。开启驻车后，第 1 帧在 0.083 s 开始观测，第 13 帧在 1.083 s 发出唯一录像请求 `[1.083, 6.083) s`。第 73 帧恰好到达结束边界，仍有人在区内且没有重复请求。关闭驻车后，186 帧均记录为 `not_parked`，生成零段录像。 [逐帧状态和原因](../runs/w04_exp03/board-20261203/board-events.csv)

实板生成的 H.264 MP4 包含源视频第 13–72 帧，共 60 帧，分辨率 1280×1080，时长 5.000333 s。输出帧时间相对首帧与源媒体时间一致，FFmpeg 完整解码通过。原单路 MP4 告警配置也另跑一轮，原有靠近告警触发一次并保存录像。 [文件与校验值](../runs/w04_exp03/board-20261203/verification.json)

## 手动复测

### 1. 在 WSL 验证手写观测

这一项在 WSL 的项目目录即可完成，无需接板。

```bash
cd /home/liuguanyi/workspace/projects/edge-ai/lowpower_detection
test_dir=$(mktemp -d)
g++ -std=c++17 -Isrc test/test_parking_event.cpp src/analysis/parking_event.cpp \
  -o "$test_dir/test_parking_event"
"$test_dir/test_parking_event"
```

预期末行是 `PASS: all parking event scenarios`。正例在 `frame=4` 对应的 5,000 ms 处仅有一笔 `[5000 10000)` 请求。故障例在 4,500 ms 记录 `inference_failed`，4,750 ms 记录 `observation_gap`，到 5,000 ms 仍没有请求。

### 2. 进入 RK3588 准备配置

本次验收目录仍在板端时，从 Windows PowerShell 直接进入。连着多个 ADB 设备时，用 `adb.exe -s <序列号>` 指定 RK3588。目录不存在或需要验证新改动时，按文末步骤重新部署。

```powershell
adb.exe devices -l
adb.exe shell -t "cd /workspace/projects/w04-exp03.N2dYub && exec bash"
```

以下命令在板端 Bash 执行。本轮使用固定样片 `video/people_crossing.mp4`，正负两轮使用独立的日志和录像目录。

```bash
./script/run.sh --check
retest=$(mktemp -d "$PWD/manual-retest.XXXXXX")

sed "s|^  output_dir: clips$|  output_dir: $retest/clips-parked|" \
  config/parking_mp4.yaml > "$retest/parked.yaml"

sed -e 's/^  parked: true$/  parked: false/' \
    -e "s|^  output_dir: clips$|  output_dir: $retest/clips-not-parked|" \
  config/parking_mp4.yaml > "$retest/not-parked.yaml"

printf '本轮输出目录 %s\n' "$retest"
```

### 3. 分别回放驻车开启和关闭

先跑驻车开启。`LPD_LOG_LEVEL=0` 会保存每帧判定，25 秒到时发送 SIGINT 让程序收尾。先确认日志包含 `decoded_frames=186` 和 `frame=185`，再判断告警结果。

```bash
LPD_LOG_LEVEL=0 timeout --preserve-status -s INT 25s \
  ./script/run.sh -c "$retest/parked.yaml" > "$retest/parked.log" 2>&1

grep -E 'decoded_frames=186|\[ParkingEvent\] frame=185 |\[ParkingEvent\] recording|Alert count:' "$retest/parked.log"
grep -Fc '[ParkingEvent] recording frame=' "$retest/parked.log"
```

预期请求数为 `1`，触发日志含 `frame=13 track=1 begin_ms=1083 end_ms=6083`，收尾日志含 `recording window ended time_ms=6083` 和 `Alert count: 1`。

再跑驻车关闭。保持视频、模型和关注区相同。

```bash
LPD_LOG_LEVEL=0 timeout --preserve-status -s INT 25s \
  ./script/run.sh -c "$retest/not-parked.yaml" > "$retest/not-parked.log" 2>&1

grep -E 'decoded_frames=186|\[ParkingEvent\] frame=185 |Alert count:' "$retest/not-parked.log"
grep -Fc '[ParkingEvent] recording frame=' "$retest/not-parked.log" || true
find "$retest/clips-not-parked" -type f -name '*.mp4' | wc -l
```

预期第 185 帧的判定原因为 `not_parked`，`Alert count: 0`，最后两个计数均为 `0`，分别表示录像请求数和 MP4 文件数。

### 4. 检查正例录像

```bash
find "$retest/clips-parked" -type f -name '*.mp4'
clip=$(find "$retest/clips-parked" -type f -name '*.mp4' -print -quit)

ffprobe -v error -select_streams v:0 -count_frames \
  -show_entries stream=codec_name,width,height,nb_read_frames,duration \
  -of default=noprint_wrappers=1 "$clip"
ffmpeg -v error -xerror -i "$clip" -f null - && echo '完整解码通过'
```

预期仅有一段 H.264 MP4，分辨率 1280×1080，共 60 帧，时长约 5.000 秒。完整的运行日志和录像都在第二步输出的 `manual-retest.*` 目录。

### 需要重建部署时

在 WSL 项目目录构建并打包，生成 `release/lowpower_detection-rk3588.tar.gz`。

```bash
cd /home/liuguanyi/workspace/projects/edge-ai/lowpower_detection
JOBS=4 ./build.sh --tests
./package.sh
```

在 Windows PowerShell 把包推到一个新的板端目录。最后一条命令会进入新发布目录，从第二步的板端 Bash 命令接着做。

```powershell
$package = Join-Path $env:TEMP 'lowpower_detection-rk3588.tar.gz'
Copy-Item -LiteralPath '\\wsl.localhost\Ubuntu\home\liuguanyi\workspace\projects\edge-ai\lowpower_detection\release\lowpower_detection-rk3588.tar.gz' -Destination $package
$boardDir = (adb.exe shell 'mktemp -d /workspace/projects/w04-exp03-retest.XXXXXX').Trim()
adb.exe push $package "$boardDir/lowpower_detection-rk3588.tar.gz"
adb.exe shell "tar -xzf '$boardDir/lowpower_detection-rk3588.tar.gz' -C '$boardDir'"
adb.exe shell -t "cd '$boardDir/lowpower_detection' && exec bash"
```
