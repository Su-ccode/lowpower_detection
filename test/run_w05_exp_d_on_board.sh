#!/usr/bin/env bash
# @file run_w05_exp_d_on_board.sh
# @brief 实验 D 板端运行脚本
#
# 在 RK3588 的独立结果目录执行一个实验阶段，并保留运行和失败证据。

set -euo pipefail

usage() {
    cat >&2 <<'EOF'
Usage:
  run_w05_exp_d_on_board.sh capture RELEASE NEW_RUN_DIR NODE FOURCC WIDTH HEIGHT FPS
  run_w05_exp_d_on_board.sh mp4 RELEASE NEW_RUN_DIR
  run_w05_exp_d_on_board.sh usb RELEASE NEW_RUN_DIR CONFIG CAPTURE_JSON positive|negative [SECONDS]
EOF
    exit 2
}
(( $# >= 3 )) || usage
step=$1
release=$(realpath -- "$2")
run=$3
shift 3
case "$step:$#" in
    capture:5|mp4:0|usb:3|usb:4) ;;
    *) usage ;;
esac
here=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
mkdir -- "$run"
run=$(realpath -- "$run")
report="$here/report_w05_exp_d.py"

case "$step" in
    capture)
        node=$1
        fourcc=$2
        width=$3
        height=$4
        fps=$5
        # 先记录 v4l2-ctl 自身的协商结果，再用相同参数获取逐帧序号与时间。
        v4l2-ctl -d "$node" --list-devices > "$run/devices.log" 2>&1
        v4l2-ctl -d "$node" --list-formats-ext > "$run/modes.log" 2>&1
        status=0
        timeout 90s v4l2-ctl -d "$node" \
            --set-fmt-video="width=$width,height=$height,pixelformat=$fourcc" \
            --set-parm="$fps" --get-fmt-video --get-parm --stream-mmap=4 --stream-count=450 \
            > "$run/v4l2-ctl.log" 2>&1 || status=$?
        printf '%s\n' "$status" > "$run/v4l2-ctl.exit"
        (( status == 0 )) || exit "$status"

        timeout 90s "$release/tests/test_usb_capture" "$node" "$fourcc" "$width" "$height" "$fps" 450 \
            > "$run/capture.log" 2>&1 || status=$?
        printf '%s\n' "$status" > "$run/capture.exit"
        python3 "$report" capture "$run/capture.log" --output "$run/capture.json"
        exit "$status"
        ;;
    mp4)
        # 复用 W4 的全部录像场景和解码检查，在正、负例增加独立的帧证据。
        LPD_INPUT_TRACE=1 bash "$here/run_w04_exp04_on_board.sh" "$release" | tee "$run/w04.log"
        result=$(sed -n 's/^Run directory //p' "$run/w04.log")
        printf '%s\n' "$result" > "$run/w04-result-dir.txt"
        for scene in positive empty outside; do
            expect=negative
            [[ "$scene" != positive ]] || expect=positive
            python3 "$report" chain "$result/$scene/main.log" --clips "$result/$scene/clips" \
                --expect "$expect" --output "$run/$scene.json"
        done
        ;;
    usb)
        config=$(realpath -- "$1")
        capture=$(realpath -- "$2")
        expect=$3
        seconds=${4:-20}
        [[ "$expect" == positive || "$expect" == negative ]] || usage
        # 保留有效配置，并把录像写入本轮专属目录。
        python3 - "$config" "$run" <<'PY'
import json
from pathlib import Path
import sys

source, run = map(Path, sys.argv[1:])
text = source.read_text(encoding="utf-8")
entry = "  output_dir: clips"
if text.splitlines().count(entry) != 1:
    raise SystemExit("USB config must contain exactly one '  output_dir: clips' line")
(run / "config.yaml").write_text(text.replace(entry + "\n", "  output_dir: " + json.dumps(str(run / "clips")) + "\n", 1),
                                 encoding="utf-8")
PY
        sample_env=()
        sample_args=()
        if [[ "$expect" == positive ]]; then
            # 只保存第一帧产生有效框的 USB 样本，并将样本与本轮取还和 Tensor 记录一起验收。
            mkdir -- "$run/samples"
            sample_env=("LPD_SAMPLE_DIR=$run/samples" LPD_SAMPLE_FIRST_DETECTION=1)
            sample_args=(--samples "$run/samples")
        fi
        status=0
        env LPD_INPUT_TRACE=1 "${sample_env[@]}" timeout --preserve-status --signal=INT --kill-after=15s "${seconds}s" \
            "$release/script/run.sh" --config "$run/config.yaml" > "$run/main.log" 2>&1 || status=$?
        printf '%s\n' "$status" > "$run/app.exit"
        verify=0
        python3 "$report" chain "$run/main.log" --clips "$run/clips" --expect "$expect" \
            --same-usb-mode "$capture" "${sample_args[@]}" --output "$run/chain.json" || verify=$?
        if [[ "$expect" == positive ]] && [[ -d "$run/clips" ]]; then
            clip=$(find "$run/clips" -type f -name '*.mp4' -print -quit)
            if [[ -n "$clip" ]]; then
                ffprobe -v error -select_streams v:0 -show_streams -show_packets -of json "$clip" \
                    > "$run/recording-timeline.json"
                ffmpeg -v error -xerror -i "$clip" -f null - > "$run/recording-decode.log" 2>&1
            fi
        fi
        (( status == 0 )) || exit "$status"
        exit "$verify"
        ;;
esac
