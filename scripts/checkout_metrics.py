"""Optional per-attempt timings. All durations use the monotonic clock."""
from __future__ import annotations

import hashlib
import json
import platform
import time
from collections import Counter
from contextlib import contextmanager
from contextvars import ContextVar
from datetime import datetime
from importlib import metadata
from pathlib import Path

from transaction_utils import append_jsonl


_active = ContextVar("checkout_metrics", default=None)


def rss_mib():
    try:
        for line in Path("/proc/self/status").read_text().splitlines():
            if line.startswith("VmRSS:"):
                return round(int(line.split()[1]) / 1024, 2)
    except OSError:
        pass
    return None


def environment(args):
    import cv2

    model = Path(args.model or "models/yolo_product_detector.rknn")
    try:
        lite = metadata.version("rknn-toolkit-lite2")
    except metadata.PackageNotFoundError:
        lite = None
    try:
        driver = Path("/sys/kernel/debug/rknpu/version").read_text().strip()
    except OSError:
        driver = None
    return {
        "system": platform.platform(), "python": platform.python_version(),
        "opencv": cv2.__version__, "rknn_toolkit_lite2": lite, "npu_driver": driver,
        "model": str(model), "model_sha256": hashlib.sha256(model.read_bytes()).hexdigest() if model.is_file() else None,
        "labels": str(args.labels or "models/yolo_product_detector.labels.json"),
        "imgsz": args.rknn_imgsz, "layout": args.rknn_layout, "float_input": args.rknn_float_input,
        "conf": args.det_conf, "iou": args.det_iou, "max_det": args.det_max,
        "score_sigmoid": args.det_score_sigmoid,
        "camera": {"device": args.device, "width": args.width, "height": args.height, "warmup": args.warmup},
    }


def runtime_version(detector):
    try:
        return str(detector.rknn.get_sdk_version())
    except Exception:
        return None


def annotate(**fields):
    trace = _active.get()
    if trace is not None:
        trace.row.update(fields)


def mark(name):
    trace = _active.get()
    if trace is not None:
        trace.ms[name] = round((time.monotonic() - trace.stable_at) * 1000, 3)


@contextmanager
def measure(name):
    trace = _active.get()
    if trace is None:
        yield
        return
    start = time.monotonic()
    try:
        yield
    finally:
        trace.ms[name] = round((time.monotonic() - start) * 1000, 3)


@contextmanager
def measuring(trace):
    token = _active.set(trace)
    try:
        yield
    finally:
        _active.reset(token)


class Attempt:
    def __init__(self, triggered_at, stable_at, **fields):
        self.stable_at = stable_at
        self.ms = {"trigger_to_stable": round((stable_at - triggered_at) * 1000, 3)}
        self.row = dict(timestamp=datetime.now().isoformat(timespec="milliseconds"), **fields)

    def save(self, path, code):
        self.ms["stable_to_finish"] = round((time.monotonic() - self.stable_at) * 1000, 3)
        if self.row.get("priced") and "stable_to_uart" in self.ms:
            self.ms["stable_to_quote"] = self.ms["stable_to_uart"]
        self.row.setdefault("rss_mib", rss_mib())
        append_jsonl(path, dict(self.row, ms=self.ms, exit_code=code))


def distribution(values):
    import numpy as np

    if not values:
        return {"n": 0}
    p50, p95 = np.percentile(values, [50, 95])
    return {"n": len(values), "p50": round(float(p50), 3), "p95": round(float(p95), 3), "max": max(values)}


def summarize_attempts(path):
    rows = []
    skipped = 0
    for line in path.read_text(encoding="utf-8").splitlines():
        try:
            row = json.loads(line)
            if not isinstance(row, dict) or "exit_code" not in row or not isinstance(row.get("ms"), dict):
                raise ValueError
            rows.append(row)
        except ValueError:
            skipped += 1
    if not rows:
        raise ValueError(f"No complete measurements in {path}")
    report = {"attempts": len(rows), "invalid_lines": skipped}
    for phase in ("cold", "warm"):
        group = [r for r in rows if r["phase"] == phase]
        ok = [r for r in group if r["exit_code"] == 0]
        stages = sorted({k for r in ok for k in r["ms"]})
        report[phase] = {
            "attempts": len(group), "completed": len(ok),
            "cancelled": sum(r["exit_code"] == 2 for r in group),
            "failed": sum(r["exit_code"] not in (0, 2) for r in group),
            "committed": sum(bool(r.get("committed")) for r in group),
            "tts_errors": sum(bool(r.get("tts_error")) for r in group),
            "mqtt_errors": sum(bool(r.get("mqtt_error") or r.get("device_event_error")) for r in group),
            "preloaded": sum(bool(r.get("preloaded")) for r in group),
            "rknn_init_ms": distribution([r["rknn_init_ms"] for r in group if r.get("rknn_init_ms") is not None]),
            "statuses": dict(Counter(r.get("status") for r in ok)),
            "rss_mib": distribution([r["rss_mib"] for r in group if r.get("rss_mib") is not None]),
            "ms": {k: distribution([r["ms"][k] for r in ok if k in r["ms"]]) for k in stages},
        }
    return report
