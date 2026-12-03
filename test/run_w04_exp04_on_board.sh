#!/usr/bin/env bash
# 在 RK3588 的独立发布目录运行驻车录像回归并保存事件明细。
set -euo pipefail

if (( $# != 1 )); then
    printf 'Usage: %s <board-release-dir>\n' "$0" >&2
    exit 2
fi
cd -- "$1"
root=$(mktemp -d "$PWD/w04-exp04.XXXXXX")
printf 'Run directory %s\n' "$root"
runner=$PWD/script/run.sh
pid=

# 退场时只停止本轮主进程，等待编码队列与 MP4 尾部写完。
stop_case() {
    if [[ -n "$pid" ]]; then
        kill -INT "$pid" 2>/dev/null || true
        wait "$pid"
        pid=
    fi
}
trap stop_case EXIT

# 生成固定分辨率和帧率的黑场，保留原样片用于正例和区外例。
ffmpeg -v error -f lavfi -i color=black:size=640x360:rate=12 -t 2 \
    -c:v libx264 -pix_fmt yuv420p "$root/empty.mp4"

# 在临时目录改写实验配置，确保源文件与报告可一起复跑。
make_case() {
    local name=$1
    mkdir -p "$root/$name"
    sed "s|^  output_dir: clips$|  output_dir: \"$root/$name/clips\"|" \
        config/parking_mp4.yaml > "$root/$name/config.yaml"
}

# 每次执行一组输入。提前退出用例在收到请求后等一秒再发送 SIGINT。
run_case() {
    local name=$1 last_frame=$2
    shift 2
    local log="$root/$name/main.log"
    env LPD_LOG_LEVEL=0 "$@" "$runner" -c "$root/$name/config.yaml" > "$log" 2>&1 &
    pid=$!
    local ready=0
    for ((attempt=0; attempt<160; ++attempt)); do
        if [[ "$name" == shutdown ]]; then
            if grep -Fq '[ParkingEvent] recording frame=' "$log"; then
                sleep 1
                ready=1
                break
            fi
        elif grep -Fq "[ParkingEvent] frame=$last_frame " "$log" && grep -Fq 'decoded_frames=' "$log"; then
            ready=1
            break
        fi
        if ! kill -0 "$pid" 2>/dev/null; then break; fi
        sleep 0.25
    done
    stop_case
    if (( !ready )); then tail -30 "$log" >&2; return 1; fi
    printf 'Finished %s\n' "$name"
}

for case_name in positive empty outside drop failure shutdown slow unavailable; do make_case "$case_name"; done
sed -i "s|video/people_crossing.mp4|$root/empty.mp4|" "$root/empty/config.yaml"
sed -i 's|left: 160, top: 180, right: 480, bottom: 360|left: 0, top: 0, right: 16, bottom: 16|' "$root/outside/config.yaml"
sed -i '/^  fps: 12$/a\  queue_capacity: 4' "$root/slow/config.yaml"

# 占用本轮日期目录的文件名，验证编码器无法创建输出时仍留下 FAILED 记录。
mkdir -p "$root/unavailable/clips"
touch "$root/unavailable/clips/$(date +%F)"

run_case positive 185
run_case empty 23
run_case outside 185
# 每三帧跳过一次时，最后一次检测观测是 184，帧 185 仍被采集。
run_case drop 184 LPD_W04_DROP_DETECTION_EVERY=3
run_case failure 185 LPD_W04_FAIL_DETECTION_FRAME=13
run_case shutdown 185
run_case slow 185 LPD_W04_ENCODER_DELAY_MS=200
run_case unavailable 185

# 导出每个可用录像的包级时间戳，并检查文件可完整解码。
for case_name in positive drop failure shutdown slow; do
    clip=$(find "$root/$case_name/clips" -type f -name '*.mp4' -print -quit)
    test -n "$clip"
    ffprobe -v error -select_streams v:0 -show_packets \
        -show_entries 'packet=pts_time,dts_time,duration_time,flags' \
        -of json "$clip" > "$root/$case_name/event-timeline.json"
    ffmpeg -v error -xerror -i "$clip" -vsync 0 -enc_time_base 1:12000 -f null - \
        2> "$root/$case_name/decode.log"
done

# 对照事件清单和输出时间轴，用录像记录中的源首末帧核对时间跨度。
python3 - "$root" <<'PY'
from decimal import Decimal
import json
from pathlib import Path
import re
import sys

root = Path(sys.argv[1])
expected = {"positive": "READY", "drop": "READY", "failure": "READY",
            "shutdown": "PARTIAL", "slow": "PARTIAL", "unavailable": "FAILED"}
summary = {}

for name in ("empty", "outside"):
    directory = root / name
    assert not list(directory.glob("clips/events/*.json")), name
    assert not list(directory.glob("clips/**/*.mp4")), name
    log = (directory / "main.log").read_text()
    assert "Alert count: 0" in log and "[ParkingEvent] recording frame=" not in log, name
    summary[name] = {"events": 0}

for name, state in expected.items():
    directory = root / name
    manifests = list(directory.glob("clips/events/*.json"))
    assert len(manifests) == 1, (name, manifests)
    event = json.loads(manifests[0].read_text())
    log = (directory / "main.log").read_text()
    assert event["status"] == state and event["event_id"] in log, (name, event)
    assert event["queue"]["peak"] <= event["queue"]["capacity"], (name, event)
    assert event["requested_ms"][1] - event["requested_ms"][0] == 5000, (name, event)
    summary[name] = event
    if state == "FAILED":
        assert event["decoded_frames"] == 0 and event["first_frame"] is None and not list(directory.glob("clips/**/*.mp4")), event
        continue
    packets = json.loads((directory / "event-timeline.json").read_text())["packets"]
    assert len(packets) == event["packets_written"] == event["decoded_frames"], (name, event)
    dts = [Decimal(packet["dts_time"]) for packet in packets]
    assert dts[0] == 0 and all(a < b for a, b in zip(dts, dts[1:])), name
    assert "K" in packets[0]["flags"], name
    duration = max(Decimal(p["pts_time"]) + Decimal(p["duration_time"]) for p in packets)
    source_span = event["last_frame"]["source_time_ms"] - event["first_frame"]["source_time_ms"]
    assert abs(Decimal(packets[-1]["pts_time"]) - Decimal(source_span) / 1000) <= Decimal("0.001"), name
    summary[name]["packet_duration_seconds"] = str(duration)
    if state == "READY":
        assert len(packets) == event["expected_slots"] == 60 and not event["internal_gaps"], name
        assert event["missing_prefix_slots"] == event["missing_suffix_slots"] == 0, name
        assert abs(duration - 5) <= Decimal("0.002"), (name, duration)
    if name == "positive":
        assert event["trigger_frame"] == 13 and event["requested_ms"] == [1083, 6083], event
    if name == "drop":
        skipped = {int(i) for i in re.findall(r'frame=(\d+) reason=injected_drop', log)}
        first, last = event["first_frame"]["frame"], event["last_frame"]["frame"]
        assert len(skipped & set(range(first, last + 1))) > 0 and last - first + 1 == len(packets), event
    if name == "failure":
        assert "frame=13 time_ms=1083" in log and "reason=inference_failed" in log and event["trigger_frame"] > 13, event
    if name == "shutdown":
        assert event["finish_reason"] == "shutdown" and event["missing_suffix_slots"] > 0, event
    if name == "slow":
        assert event["queue"]["capacity"] == event["queue"]["peak"] == 4 and event["queue"]["dropped"] > 0, event
        assert event["internal_gaps"], event

(root / "summary.json").write_text(json.dumps(summary, indent=2) + "\n")
print("PASS: all eight recording regression scenarios")
PY
