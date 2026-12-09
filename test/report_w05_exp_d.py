#!/usr/bin/env python3
# @file report_w05_exp_d.py
# @brief 实验 D 归档核对工具
#
# 从日志和录像清单统计采集与新检测节奏，校验缓冲取还、同帧样本和录像覆盖。

"""汇总 W5 实验 D 的纯采集、应用取还、新推理结果和驻车录像证据。"""
import argparse
from collections import Counter, defaultdict
import csv
import json
import math
from pathlib import Path
import re


def fields(line, marker):
    """提取指定日志标记后的 key=value 字段。"""
    return dict(re.findall(r"(\w+)=([^\s]+)", line.split(marker, 1)[1]))


def timing(values, unit_ms):
    """按顺序统计相邻时间差，保留非递增样本数。"""
    if len(values) < 2:
        return {"samples": len(values), "fps": None, "max_gap_ms": None}
    gaps = [(b - a) / unit_ms for a, b in zip(values, values[1:])]
    ordered = sorted(gaps)
    span = sum(gaps)
    return {"samples": len(values), "span_ms": span, "fps": 1000 * len(gaps) / span if span > 0 else None,
            "p50_ms": ordered[(len(ordered) - 1) // 2], "p95_ms": ordered[math.ceil(len(ordered) * 0.95) - 1],
            "max_gap_ms": ordered[-1], "non_increasing": sum(gap <= 0 for gap in gaps)}


def sequence_gaps(rows):
    """按 32 位驱动序号统计缺号，单列重复或回退。"""
    sequence = [int(row["seq"]) for row in rows]
    deltas = [(b - a) % (2**32) for a, b in zip(sequence, sequence[1:])]
    return {"missing": sum(delta - 1 for delta in deltas if 1 < delta < 2**31),
            "repeated_or_reversed": sum(delta == 0 or delta >= 2**31 for delta in deltas)}


def capture_report(lines):
    """优先以本机接收时间统计帧率，另列驱动时间戳及其域。"""
    rows = [fields(line, "[UsbCapture]") for line in lines if "[UsbCapture]" in line]
    requests = [fields(line, "[V4L2]") for line in lines if "[V4L2] request=" in line]
    mode = [fields(line, "[V4L2] negotiated") for line in lines if "[V4L2] negotiated" in line]
    summary = [fields(line, "[UsbCaptureSummary]") for line in lines if "[UsbCaptureSummary]" in line]
    clocks = dict(Counter(row["clock"] for row in rows))
    return {"request": requests[-1] if requests else None, "negotiated": mode[-1] if mode else None, "counts": summary[-1] if summary else None,
            "receive": timing([int(row["recv_ns"]) for row in rows], 1_000_000),
            "driver_clocks": clocks,
            "driver_timing": {clock: timing([int(row["source_us"]) for row in rows
                                            if row["clock"] == clock and int(row["source_us"]) > 0], 1000)
                              for clock in clocks},
            "driver_sequence_gaps": sequence_gaps(rows),
            "driver_error_frames": sum(bool(int(row["flags"]) & 0x40) for row in rows),
            "example_frame": rows[0] if rows else None}


def frame_key(row):
    """构造同一输入轮次内可关联的帧键。"""
    return tuple(row[key] for key in ("source_id", "camera_id", "source_epoch", "frame_id"))


def chain_report(lines, events):
    """核对公共帧的发布、USB 缓冲取还顺序，以及事件关联到新结果的情况。"""
    rows = [fields(line, "[FrameTrace]") for line in lines if "[FrameTrace]" in line]
    stages = Counter(row["stage"] for row in rows)
    infer = defaultdict(list)
    dequeued = defaultdict(list)
    fresh_keys = set()
    usb_frames = defaultdict(list)
    for row in rows:
        key = frame_key(row)
        if row["source_id"].startswith("usb:"):
            usb_frames[key].append(row)
        if row["stage"] == "dqbuf":
            dequeued[key[:3]].append(row)
        if row["stage"] == "infer" and row["result"] == "fresh":
            fresh_keys.add(key)
            infer[key[:3]].append(row)

    violation = []
    trace = None
    for key, items in usb_frames.items():
        names = [row["stage"] for row in items]
        dq = [row for row in items if row["stage"] == "dqbuf"]
        returned = [row for row in items if row["stage"] == "qbuf"]
        if (len(dq) != 1 or len(returned) != 1 or returned[0]["result"] != "ok" or
                dq[0]["buf"] != returned[0]["buf"] or dq[0]["seq"] != returned[0]["seq"] or
                names.index("dqbuf") >= names.index("qbuf")):
            violation.append(key)
            continue
        if "publish" in names:
            expected = ("dqbuf", "handoff_owned", "qbuf", "publish")
            stages_in_order = [name for name in names if name in expected]
            if stages_in_order != list(expected):
                violation.append(key)
            elif trace is None:
                trace = [items[names.index(name)] for name in expected]

    linked_events = []
    for event in events:
        key = tuple(str(event.get(name)) for name in ("source_id", "camera_id", "source_epoch", "trigger_frame_id"))
        linked_events.append({"event_id": event["event_id"], "trigger_is_fresh": key in fresh_keys,
                              "dwell": event.get("dwell"), "requested_ms": event["requested_ms"],
                              "first_frame": event["first_frame"], "last_frame": event["last_frame"],
                              "internal_gaps": event["internal_gaps"], "status": event["status"],
                              "output_path": event["output_path"]})
    receive = [int(row["recv_ns"]) for row in rows if row["stage"] == ("dqbuf" if dequeued else "decode")]
    return {
        "negotiated": [fields(line, "[V4L2] negotiated") for line in lines if "[V4L2] negotiated" in line],
        "stages": dict(stages),
        "encoder_messages": [line.strip() for line in lines if "[MppEncoder] initialized" in line],
        "result_counts": dict(Counter(row["result"] for row in rows if row["stage"] == "infer")),
        "capture_modules": dict(Counter(row["module"] for row in rows if row["stage"] == "handoff_owned")),
        "preprocess_modules": dict(Counter(row["module"] for row in rows if row["stage"] == "infer" and
                                         row["result"] in ("fresh", "failed"))),
        "capture_receive": timing(receive, 1_000_000),
        "fresh_by_epoch": {"/".join(key): timing([int(row["timeline_ms"]) for row in group], 1)
                           for key, group in infer.items()},
        "usb_sequence_gaps": {"/".join(key): sequence_gaps(group) for key, group in dequeued.items()},
        "usb_take_return_violations": violation,
        "usb_take_return_example": trace,
        "events": linked_events,
    }


def one_csv_row(path):
    """读取恰好一行元数据，避免把缺失或重复的记录当作有效证据。"""
    with path.open(encoding="utf-8", newline="") as stream:
        rows = list(csv.DictReader(stream))
    if len(rows) != 1:
        raise ValueError(f"Expected one data row in {path}")
    return rows[0]


def sample_evidence(lines, samples):
    """验证样本的原图、实际模型输入、原图框和同键 V4L2 取还日志。"""
    paths = sorted(samples.glob("*/frame.csv"))
    if len(paths) != 1:
        raise ValueError(f"Expected one completed sample in {samples}, found {len(paths)}")
    path = paths[0].parent
    frame = one_csv_row(path / "frame.csv")
    detector = one_csv_row(path / "sample.csv")
    width, height = int(frame["width"]), int(frame["height"])
    if width <= 0 or height <= 0 or frame["pixel_format"] != "BGR24" or int(frame["stride"]) < width * 3:
        raise ValueError("Invalid public frame layout")
    if (width, height) != (int(detector["width"]), int(detector["height"])):
        raise ValueError("Original size in frame.csv and sample.csv differs")
    with (path / "original.ppm").open("rb") as ppm:
        if (ppm.readline() != b"P6\n" or tuple(map(int, ppm.readline().split())) != (width, height)
                or ppm.readline() != b"255\n"
                or (path / "original.ppm").stat().st_size - ppm.tell() != width * height * 3):
            raise ValueError("Original PPM shape or byte count differs from the frame record")
    model_width, model_height = int(detector["input_width"]), int(detector["input_height"])
    input_bytes = (path / "input_rgb_nhwc_u8.bin").stat().st_size
    if model_width <= 0 or model_height <= 0 or input_bytes != model_width * model_height * 3:
        raise ValueError("Model input byte count differs from NHWC uint8 shape")
    with (path / "detections.csv").open(encoding="utf-8", newline="") as stream:
        boxes = list(csv.DictReader(stream))
    if not boxes or len(boxes) != int(detector["detections"]):
        raise ValueError("Sample must have the reported nonzero number of boxes")
    for box in boxes:
        x1, y1, x2, y2 = (float(box[field]) for field in ("x1", "y1", "x2", "y2"))
        if not (0 <= x1 <= x2 <= width and 0 <= y1 <= y2 <= height):
            raise ValueError("Sample box is outside the original image")

    rows = [fields(line, "[FrameTrace]") for line in lines if "[FrameTrace]" in line]
    stages = ("dqbuf", "handoff_owned", "qbuf", "publish", "sample_saved", "infer")
    same_frame = [row for row in rows if frame_key(row) == frame_key(frame) and row["stage"] in stages]
    if [row["stage"] for row in same_frame] != list(stages):
        raise ValueError("Sample has no complete same-frame capture, handoff and inference trace")
    if (same_frame[2]["result"] != "ok" or same_frame[4]["result"] != "ok"
            or same_frame[5]["result"] != "fresh" or not frame["source_id"].startswith("usb:")):
        raise ValueError("Sample was not released and inferred successfully on the USB path")
    for row in same_frame:
        if any(row[field] != frame[field] for field in ("index", "recv_ns", "source_us", "clock",
                                                        "timeline_ms", "seq", "buf")):
            raise ValueError("Sample timing or buffer metadata differs from its frame trace")
        if row["planes"].replace(",", ";") != frame["planes"]:
            raise ValueError("Sample native planes differ from its frame trace")

    return {"directory": str(path), "frame": frame, "model_input_shape": [1, model_height, model_width, 3],
            "model_input_bytes": input_bytes, "detections": len(boxes),
            "preprocess": same_frame[-1]["module"]}


def board_evidence(lines, report, samples):
    """核对 REQBUFS、逐平面 EXPBUF 与模型/原生 Tensor 查询记录。"""
    ioctls = [fields(line, "[V4L2IO]") for line in lines if "[V4L2IO]" in line]
    requests = [row for row in ioctls if row["ioctl"] == "VIDIOC_REQBUFS"]
    exports = [row for row in ioctls if row["ioctl"] == "VIDIOC_EXPBUF"]
    tensors = [fields(line, "[RknnTensor]") for line in lines if "[RknnTensor]" in line]
    evidence = {"reqbufs": requests, "expbuf": exports, "rknn_tensors": tensors, "errors": []}
    errors = evidence["errors"]

    if len(requests) != 1 or requests[0].get("ret") != "0" or requests[0].get("memory") != "MMAP":
        errors.append("Missing successful MMAP REQBUFS record")
    elif len(report["negotiated"]) == 1:
        planes = int(report["negotiated"][0]["planes"])
        count = int(requests[0]["returned"])
        expected = {(str(index), str(plane)) for index in range(count) for plane in range(planes)}
        recorded = {(row["buf"], row["plane"]) for row in exports
                    if (int(row["ret"]) == 0 and int(row["fd"]) >= 0) or
                       (int(row["ret"]) < 0 and int(row["errno"]) > 0 and int(row["fd"]) == -1)}
        if count < 2 or not planes or len(exports) != len(expected) or recorded != expected:
            errors.append("EXPBUF outcomes do not cover the requested buffer planes")
    else:
        errors.append("Expected one USB negotiated mode")

    counts = [row for row in tensors if row["scope"] == "count"]
    required = ("dims", "rank", "fmt", "type", "qnt_type", "fl", "zp", "scale", "size", "w_stride",
                "size_with_stride", "name")
    if not counts:
        errors.append("RKNN tensor count records missing")
    for count in counts:
        core = count["core"]
        for scope in ("model", "native"):
            rows = [row for row in tensors if row["scope"] == scope and row["core"] == core]
            expected = {(direction, str(index)) for direction in ("input", "output")
                        for index in range(int(count[direction + "s"]))}
            returned = {(row["io"], row["index"]) for row in rows if row["ret"] == "0"
                        and all(row.get(field) for field in required) and int(row["rank"]) > 0}
            if not expected or len(rows) != len(expected) or returned != expected:
                errors.append(f"Incomplete RKNN {scope} tensor attributes for core {core}")

    try:
        evidence["sample"] = sample_evidence(lines, samples)
    except (OSError, KeyError, ValueError) as error:
        errors.append(str(error))
    return evidence


def main():
    """写 JSON 报告。给定正负例时检查所需证据和事件结果。"""
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("mode", choices=("capture", "chain"))
    parser.add_argument("log", type=Path)
    parser.add_argument("--clips", type=Path)
    parser.add_argument("--same-usb-mode", type=Path, help="纯采集报告 capture.json")
    parser.add_argument("--expect", choices=("positive", "negative"))
    parser.add_argument("--samples", type=Path, help="验证本轮 USB 同帧产物及板端补证")
    parser.add_argument("--dwell-ms", type=int, default=1000)
    parser.add_argument("--max-gap-ms", type=int, default=400)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    if args.samples and args.mode != "chain":
        parser.error("--samples requires chain mode")
    lines = args.log.read_text(encoding="utf-8", errors="replace").splitlines()
    passed = True
    if args.mode == "capture":
        report = capture_report(lines)
        counts = report["counts"]
        passed = counts is not None and int(counts["captured_frames"]) == int(counts["requested_frames"])
    else:
        events = [json.loads(path.read_text()) for path in sorted(args.clips.glob("events/*.json"))] if args.clips else []
        report = chain_report(lines, events)
        passed = bool(report["result_counts"].get("fresh")) and not report["usb_take_return_violations"]
        if args.same_usb_mode:
            baseline = json.loads(args.same_usb_mode.read_text(encoding="utf-8"))
            expected = baseline.get("negotiated")
            actual = report["negotiated"]
            keys = ("node", "width", "height", "fourcc", "fps")
            same_mode = bool(expected and len(actual) == 1 and
                             all(expected.get(k) == actual[0].get(k) for k in keys))
            report["same_usb_mode"] = same_mode
            passed &= bool(baseline.get("passed") and same_mode and report["usb_take_return_example"])
        if args.expect == "negative":
            observed_long_enough = any(timing["samples"] >= 2 and timing.get("span_ms", 0) >= args.dwell_ms
                                       for timing in report["fresh_by_epoch"].values())
            passed &= observed_long_enough and not events and not (args.clips and any(args.clips.rglob("*.mp4")))
        if args.expect == "positive":
            records = report["events"]
            passed &= len(records) == 1
            if len(records) == 1:
                event = records[0]
                dwell = event["dwell"]
                clip = Path(event["output_path"]).name
                have_clip = bool(args.clips and clip and any(p.name == clip for p in args.clips.rglob("*.mp4")))
                passed &= bool(have_clip and dwell and dwell["fresh_observations"] >= 2 and
                               dwell["max_gap_ms"] <= args.max_gap_ms and
                               event["requested_ms"][0] - dwell["first_ms"] >= args.dwell_ms and
                               event["trigger_is_fresh"] and event["status"] == "READY")
        if args.samples:
            report["board_evidence"] = board_evidence(lines, report, args.samples)
            passed &= not report["board_evidence"]["errors"]
    report["passed"] = bool(passed)
    args.output.write_text(json.dumps(report, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
    print(f"{'PASS' if passed else 'FAIL'} {args.output}")
    return 0 if passed else 1


if __name__ == "__main__":
    raise SystemExit(main())
