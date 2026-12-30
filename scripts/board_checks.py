"""Summarize live checkouts or isolate camera/RKNN behavior without billing."""
from __future__ import annotations

import argparse
import hashlib
import json
import shutil
import socket
import subprocess
import sys
import time
from contextlib import ExitStack
from datetime import datetime
from pathlib import Path

import numpy as np

from checkout_metrics import Attempt, distribution, environment, measuring, rss_mib, runtime_version, summarize_attempts
from predict_rknn_detector import RKNNDetector
from smart_scale_demo import CameraCapture, parse_transaction_args
from transaction_utils import append_jsonl

SCENES = {"apple": "苹果", "orange": "橙子", "empty": "空秤"}
GROUPS = {
    "A": ("fixed", "new"), "B": ("fixed", "reuse"),
    "C": ("live", "new"), "D": ("live", "reuse"),
}


def write_json(path, data):
    path.write_text(json.dumps(data, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")


def open_detector(cfg):
    return RKNNDetector(
        Path(cfg.model or "models/yolo_product_detector.rknn"),
        Path(cfg.labels or "models/yolo_product_detector.labels.json"),
        cfg.rknn_imgsz, cfg.rknn_layout, cfg.rknn_float_input, cfg.det_score_sigmoid,
    )


def capture(camera, path, scene, cfg):
    input(f"请将秤盘切换为【{SCENES[scene]}】，手离开画面，按回车采集 > ")
    camera.capture(path, cfg.warmup)
    return {"frame_seq": camera.frame_seq, "captured_ns": camera.captured_ns}


def references(root, cfg, fixed_dir):
    target = root / "references"
    target.mkdir()
    frames = {}
    with ExitStack() as stack:
        camera = None
        if not fixed_dir:
            print("先采集三张固定参考图。")
            camera = stack.enter_context(CameraCapture(cfg.device, cfg.width, cfg.height))
        for scene in SCENES:
            path = target / f"{scene}.jpg"
            if camera is not None:
                frames[scene] = capture(camera, path, scene, cfg)
            else:
                shutil.copyfile(Path(fixed_dir) / path.name, path)
                frames[scene] = {"frame_seq": None, "captured_ns": None}
    return frames


def compare_reference(path, tensor, outputs):
    with np.load(path, allow_pickle=False) as ref:
        same_input = np.array_equal(ref["input"], tensor)
        compatible = len(ref.files) == len(outputs) + 1 and all(
            ref[f"out_{i}"].shape == array.shape for i, array in enumerate(outputs)
        )
        if not same_input or not compatible:
            return {"same_input": same_input, "compatible_outputs": compatible, "raw_changed": True}
        delta = max(float(np.max(np.abs(ref[f"out_{i}"].astype(np.float64) - array)))
                    for i, array in enumerate(outputs))
        return {"same_input": True, "raw_max_abs_diff": delta, "raw_changed": delta != 0}


def run_group(root, group, cfg, rounds, refs, baselines):
    source, mode = GROUPS[group]
    folder = root / group
    folder.mkdir()
    rows = []
    previous = None
    print(f"\n[{group}] {source} / {mode}", flush=True)
    with ExitStack() as resources:
        camera = None
        if source == "live":
            camera = resources.enter_context(CameraCapture(cfg.device, cfg.width, cfg.height))
        shared = resources.enter_context(open_detector(cfg)) if mode == "reuse" else None
        for index, scene in enumerate(list(SCENES) * rounds, start=1):
            stem = f"{index:04d}_{scene}"
            image = folder / f"{stem}.jpg" if camera else root / "references" / f"{scene}.jpg"
            frame = capture(camera, image, scene, cfg) if camera else refs[scene]
            start = time.monotonic()
            trace = Attempt(start, start, group=group, index=index, expected=scene, **frame)
            archive = folder / f"{stem}.npz"
            with ExitStack() as one, measuring(trace):
                detector = shared if shared is not None else one.enter_context(open_detector(cfg))
                if index == 1:
                    trace.row["runtime_sdk"] = runtime_version(detector)
                tensor, outputs, boxes = detector.infer_image(image, cfg.det_conf, cfg.det_iou, cfg.det_max)
                # Save before releasing the runtime or recycling its buffers.
                np.savez_compressed(archive, input=tensor, **{f"out_{i}": a for i, a in enumerate(outputs)})
                digest = hashlib.sha256(tensor.tobytes()).hexdigest()
                if source == "fixed":
                    ref = baselines.setdefault(scene, archive)
                    trace.row.update(compare_reference(ref, tensor, outputs))
            labels = sorted({b["product_id"] for b in boxes})
            expected = [] if scene == "empty" else [scene]
            score = max((b["confidence"] for b in boxes), default=0.0)
            trace.ms.pop("trigger_to_stable")
            row = dict(trace.row, ms=trace.ms, image=image.relative_to(root).as_posix(),
                       tensors=archive.relative_to(root).as_posix(), input_sha256=digest,
                       repeated_input=digest == previous, detections=boxes, top_score=score,
                       prediction_mismatch=labels != expected, rss_mib=rss_mib())
            previous = digest
            append_jsonl(root / "samples.jsonl", row)
            rows.append(row)
            print(f"[{group} {index}] {scene} -> {labels} score={score:.4f}", flush=True)
    return {
        "source": source, "runtime": mode, "samples": len(rows),
        "prediction_mismatches": sum(r["prediction_mismatch"] for r in rows),
        "identical_consecutive_inputs": sum(r["repeated_input"] for r in rows),
        "raw_changes_vs_A": sum(r["raw_changed"] for r in rows) if source == "fixed" else None,
        "inference_ms": distribution([r["ms"]["inference"] for r in rows]),
        "rss_mib": distribution([r["rss_mib"] for r in rows if r["rss_mib"] is not None]),
        "top_scores": {s: distribution([r["top_score"] for r in rows if r["expected"] == s]) for s in SCENES},
    }


def matrix(root, cfg, rounds, fixed_dir=None, fixed_only=False):
    if rounds < 1:
        raise ValueError("rounds must be positive")
    root.mkdir(parents=True, exist_ok=False)
    write_json(root / "environment.json", dict(environment(cfg), rounds=rounds, started=datetime.now().isoformat()))
    refs = references(root, cfg, fixed_dir)
    baselines = {}
    results = {}
    for group in ("AB" if fixed_only else "ABCD"):
        try:
            results[group] = run_group(root, group, cfg, rounds, refs, baselines)
        except Exception as exc:
            results[group] = {"error": str(exc)}
            write_json(root / "summary.json", results)
            raise
        write_json(root / "summary.json", results)
        print(json.dumps(results[group], ensure_ascii=False))
    return results


def service_run(root, options):
    if root.exists():
        raise FileExistsError(f"Choose a new output directory: {root}")
    command = [sys.executable, "-u", str(Path(__file__).with_name("smart_scale_service.py")),
               "--test-dir", str(root), *options]
    result = subprocess.run(command, check=False)
    path = root / "profile.jsonl"
    if not path.exists() or not path.stat().st_size:
        raise RuntimeError(f"No measurements saved, service exit={result.returncode}")
    report = summarize_attempts(path)
    write_json(root / "profile.summary.json", report)
    return report


def check_results(root):
    def rows(path):
        if not path.exists():
            return []
        return [json.loads(line) for line in path.read_text(encoding="utf-8").splitlines()]

    normal = rows(root / "weight" / "profile.jsonl")
    records = rows(root / "weight" / "transactions.jsonl")
    faults = rows(root / "fault" / "profile.jsonl")
    saved = rows(root / "fault" / "transactions.jsonl")
    errors = {r["event_type"] for r in rows(root / "fault" / "events.jsonl")
              if saved and r.get("transaction_id") == saved[0]["transaction_id"]}
    cancelled = [r["exit_code"] for r in normal] == [0, 2, 2]
    return {
        "stable_priced_once": len(records) == 1 and records[0]["total_price"] is not None
                              and len(normal) == 3 and normal[0].get("transaction_id") == records[0]["transaction_id"],
        "first_quote_sent": bool(normal and "stable_to_quote" in normal[0]["ms"]),
        "remove_and_add_cancelled": cancelled and all("stable_to_dispatch" not in r["ms"] for r in normal[1:])
                                    and normal[1].get("last_guard_g") is not None
                                    and normal[1]["last_guard_g"] < normal[1]["weight_g"]
                                    and normal[2].get("last_guard_g") is not None
                                    and normal[2]["last_guard_g"] > normal[2]["weight_g"],
        "fault_record_preserved": len(saved) == len(faults) == 1 and faults[0].get("committed") is True
                                  and saved[0]["transaction_id"] == faults[0].get("transaction_id"),
        "uart_error_logged": "tts_failed" in errors,
        "mqtt_error_logged": "mqtt_failed" in errors,
    }


def checkout_checks(root):
    root.mkdir(parents=True, exist_ok=False)
    print("保持空秤启动，每次看到 [IDLE] ready 再放苹果。")
    print("第 1 次正常称重，看到 WAIT_REMOVE 后再保持 5 秒，然后清空。")
    print("第 2 次看到 RUN_TRANSACTION 就拿走苹果。")
    print("第 3 次看到 RUN_TRANSACTION 就再加一个苹果，保持到 WAIT_REMOVE。")
    input("按回车开始 > ")
    service_run(root / "weight", ["--test-hold", "3", "--limit", "3", "--", "--tts", "syn6288"])
    input("清空秤盘，回车后按提示再正常称重一次。本轮模拟串口和 MQTT 故障 > ")
    # Reserve a non-listening local port so the test never talks to a real broker.
    with socket.socket() as offline:
        offline.bind(("127.0.0.1", 0))
        config = root / "offline.json"
        write_json(config, {"host": "127.0.0.1", "port": offline.getsockname()[1], "connect_timeout": 1})
        service_run(root / "fault", ["--once", "--test-mqtt-config", str(config), "--",
                                     "--tts", "syn6288", "--tts-port", "/dev/smart-cat-missing-uart"])
    checks = check_results(root)
    write_json(root / "summary.json", checks)
    print(json.dumps(checks, indent=2))
    return all(checks.values())


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="command", required=True)
    report = commands.add_parser("report", help="Summarize a service timing JSONL file.")
    report.add_argument("profile", type=Path)
    for name in ("checkout", "baseline"):
        run = commands.add_parser(name, help="Run isolated weight checks or collect service timings.")
        run.add_argument("--out", type=Path, required=True)
        if name == "baseline":
            run.add_argument("--count", type=int, default=10, help="Warm attempts after one cold attempt.")
            run.add_argument("--test-mqtt-config", help="Optional dedicated test broker config.")
    check = commands.add_parser("matrix", help="Run alternating apple/orange/empty comparisons.")
    check.add_argument("--out", required=True, type=Path, help="New directory, never overwrites old runs.")
    check.add_argument("--rounds", type=int, default=3)
    check.add_argument("--fixed-dir", type=Path, help="Existing apple.jpg, orange.jpg and empty.jpg.")
    check.add_argument("--fixed-only", action="store_true", help="Run A and B only.")
    check.add_argument("--runtime-config", default="config/device_runtime.json")
    args = parser.parse_args()
    if args.command in ("checkout", "baseline"):
        for required in ("config/hx711_scale.json", "config/products.json", "config/device_runtime.json",
                         "models/yolo_product_detector.rknn", "models/yolo_product_detector.labels.json"):
            if not Path(required).is_file():
                parser.error(f"Missing board file: {required}")
        if args.command == "checkout":
            ok = checkout_checks(args.out)
            print(f"Report: {args.out / 'summary.json'}")
            return 0 if ok else 1
        if args.count < 1:
            parser.error("count must be positive")
        print(f"先放一次苹果做冷启动，再按 [IDLE] ready 提示称重 {args.count} 次，每次到 WAIT_REMOVE 后清空。", flush=True)
        options = ["--cold-start", "--limit", str(args.count + 1)]
        if args.test_mqtt_config:
            options.extend(["--test-mqtt-config", args.test_mqtt_config])
        results = service_run(args.out, [*options, "--", "--tts", "syn6288"])
        target = args.out / "profile.summary.json"
        n = results["warm"]["ms"].get("stable_to_quote", {}).get("n", 0)
        print(f"预热后有效报价 {n}/{args.count}，报告 {target}")
        return 0 if n == args.count and results["cold"]["ms"].get("stable_to_quote") else 1
    if args.command == "report":
        results = summarize_attempts(args.profile)
        target = args.profile.with_suffix(".summary.json")
        write_json(target, results)
        print(json.dumps(results, indent=2, ensure_ascii=False))
    else:
        cfg, *_ = parse_transaction_args(["--runtime-config", args.runtime_config])
        matrix(args.out, cfg, args.rounds, args.fixed_dir, args.fixed_only)
        target = args.out / "summary.json"
    print(f"Report: {target}")


if __name__ == "__main__":
    raise SystemExit(main())
