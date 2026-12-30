"""Hardware-free tests covering the actual transaction, timing and diagnostic paths."""
from __future__ import annotations

import json
import sys
import threading
import time
from pathlib import Path
from types import SimpleNamespace
from unittest.mock import Mock

import cv2
import numpy as np
import pytest

import board_checks
import smart_scale_demo as demo
import smart_scale_service as service
from checkout_metrics import Attempt, measuring, summarize_attempts


class Camera:
    def __init__(self, *args):
        self.index = 0

    def isOpened(self):
        return True

    def set(self, *args):
        pass

    def read(self):
        value = (50, 140, 230)[self.index % 3]
        self.index += 1
        return True, np.full((64, 64, 3), value, np.uint8)

    def release(self):
        pass


class Runtime:
    def load_rknn(self, path):
        return 0

    def init_runtime(self):
        self.calls = 0
        return 0

    def get_sdk_version(self):
        return "mock"

    def inference(self, inputs):
        self.calls += 1
        x = inputs[0][0, 0, 0, 0]
        output = np.zeros((1, 7, 10), dtype=np.float32)
        output[0, :4, 0] = [0.5, 0.5, 0.6, 0.6]
        if x < 200:
            output[0, 4 if x < 100 else 6, 0] = 0.95
        return [output]

    def release(self):
        pass


def install_stubs(monkeypatch):
    monkeypatch.setattr(cv2, "VideoCapture", Camera)
    monkeypatch.setattr(demo.CameraCapture, "drain_buffer", lambda *a, **kw: None)
    monkeypatch.setitem(sys.modules, "rknnlite.api", SimpleNamespace(RKNNLite=Runtime))


@pytest.fixture
def hardware(monkeypatch, tmp_path):
    monkeypatch.chdir(tmp_path)
    install_stubs(monkeypatch)
    Path("models").mkdir()
    Path("models/yolo_product_detector.rknn").write_bytes(b"test")
    Path("models/yolo_product_detector.labels.json").write_text('{"names":["apple","banana","orange"],"imgsz":32}')
    Path("config").mkdir()
    Path("config/products.json").write_text('{"apple":{"name":"apple","unit_price":5},"orange":{"name":"orange","unit_price":7}}')
    Path("config/device_runtime.json").write_text('{"mqtt":{"enabled":true},"tts":{"backend":"mock"}}')
    monkeypatch.setattr(service, "publish_device_event", Mock(side_effect=AssertionError("live MQTT")))
    monkeypatch.setattr(demo, "publish_record", Mock(side_effect=AssertionError("live MQTT")))
    monkeypatch.setattr(demo, "speak_text", Mock(return_value=None))


def lines(path):
    return [json.loads(line) for line in Path(path).read_text(encoding="utf-8").splitlines()]


def start_service(monkeypatch, weights, *options, monitor_weight=500, tts="mock"):
    readings = iter(weights)

    class Scale:
        def read_once(self, *args):
            if threading.current_thread().name == "weight-guard":
                return 0, monitor_weight
            try:
                return 0, next(readings)
            except StopIteration:
                pytest.fail("Unexpected extra sample")

    monkeypatch.setattr(service, "WeightReader", lambda *a: Scale())
    monkeypatch.setattr(sys, "argv", ["service", "--test-dir", "out", "--poll-interval", "0",
                                    "--cooldown", "0", "--stable-samples", "2", "--verbose",
                                    *options, "--", "--tts", tts])
    return service.main()


@pytest.mark.parametrize("final_weight", [0, 550, 496, float("nan")])
def test_final_recheck_aborts_without_side_effects(hardware, monkeypatch, final_weight):
    assert start_service(monkeypatch, [500, 500, final_weight], "--once") == 2
    assert not Path("out/transactions.jsonl").exists()
    demo.speak_text.assert_not_called()
    demo.publish_record.assert_not_called()
    assert summarize_attempts(Path("out/profile.jsonl"))["cold"]["cancelled"] == 1


def test_guard_latches_temporary_removal(hardware, monkeypatch):
    assert start_service(monkeypatch, [500, 500, 500], "--once", monitor_weight=0) == 2
    demo.speak_text.assert_not_called()
    assert not Path("out/transactions.jsonl").exists()


def test_rearm_requires_two_consecutive_empty_samples(hardware, monkeypatch):
    # Stable load, held load, a single spurious zero, true removal, second load.
    weights = [0, 500, 500, 500, 500, 0, 500, 500, 0, 0, 0, 500, 500, 501]
    assert start_service(monkeypatch, weights, "--limit", "2", "--cold-start") == 0
    records = lines("out/transactions.jsonl")
    assert len(records) == 2
    assert [r["weight_source"]["verified_g"] for r in records] == [500, 501]
    demo.publish_record.assert_not_called()
    service.publish_device_event.assert_not_called()
    assert not Path("records").exists()
    assert not Path("outputs").exists()
    rows = lines("out/profile.jsonl")
    assert [r["preloaded"] for r in rows] == [False, True]
    assert [r["phase"] for r in rows] == ["cold", "warm"]
    assert rows[0]["frame_seq"] < rows[1]["frame_seq"]
    for row in rows:
        assert {"trigger_to_stable", "capture", "image_read", "image_write", "preprocess",
                "inference", "postprocess", "recheck", "record_write", "tts"} <= row["ms"].keys()
        assert "stable_to_quote" not in row["ms"]
    assert summarize_attempts(Path("out/profile.jsonl"))["warm"]["completed"] == 1


def test_uart_and_mqtt_failure_after_commit(hardware, monkeypatch):
    Path("test.json").write_text("{}")
    order = []
    monkeypatch.setattr("transaction_utils.os.fsync", lambda fd: order.append("sync"))

    def broken_uart(*a, **kw):
        order.append("uart")
        assert len(lines("out/transactions.jsonl")) == 1
        raise OSError("UART offline")

    def offline(*a):
        order.append("mqtt")
        raise TimeoutError("broker offline")

    monkeypatch.setattr(demo, "speak_text", broken_uart)
    monkeypatch.setattr(demo, "publish_record", offline)
    assert start_service(monkeypatch, [500, 500, 500], "--once", "--test-mqtt-config", "test.json") == 0
    assert order == ["sync", "uart", "mqtt"]
    record, = lines("out/transactions.jsonl")
    errors = [e for e in lines("out/events.jsonl") if e["status"] == "error"]
    assert {e["event_type"] for e in errors} == {"tts_failed", "mqtt_failed"}
    assert all(e["transaction_id"] == record["transaction_id"] for e in errors)
    stats = summarize_attempts(Path("out/profile.jsonl"))["cold"]
    assert stats["committed"] == stats["tts_errors"] == stats["mqtt_errors"] == 1


def test_write_failure_never_quotes(hardware, monkeypatch):
    monkeypatch.setattr(demo, "append_jsonl", Mock(side_effect=OSError("full")))
    assert start_service(monkeypatch, [500, 500, 500], "--once") == 1
    demo.speak_text.assert_not_called()
    demo.publish_record.assert_not_called()


def test_standalone_checks_hardware_weight(hardware, monkeypatch):
    read = Mock(side_effect=[(1, 500, [1]), (0, 0, [0])])
    monkeypatch.setattr(demo, "read_hx711_weight", read)
    with pytest.raises(demo.WeightChanged):
        demo.run_transaction(*demo.parse_transaction_args([]))
    demo.speak_text.assert_not_called()
    assert not Path("records/transactions.jsonl").exists()


def child_with_stubs(*args):
    with pytest.MonkeyPatch.context() as mp:
        install_stubs(mp)
        service._child_transaction(*args)


@pytest.mark.parametrize("last,code", [(500, 0), (0, 2)])
def test_spawned_transaction_must_ask_parent(hardware, monkeypatch, last, code):
    monkeypatch.setattr(service, "_child_transaction", child_with_stubs)
    assert start_service(monkeypatch, [500, 500, last], "--once", "--subprocess-transaction", tts="none") == code
    assert Path("out/transactions.jsonl").exists() == (code == 0)
    assert lines("out/profile.jsonl")[0]["exit_code"] == code


def test_serial_timing_excludes_unpriced_prompts(hardware, monkeypatch):
    from syn6288_tts import speak_syn6288
    from unittest.mock import MagicMock
    serial = MagicMock()
    serial.return_value.__enter__.return_value.write.side_effect = len
    monkeypatch.setitem(sys.modules, "serial", SimpleNamespace(Serial=serial))
    now = time.monotonic()
    path = Path("profile.jsonl")
    for priced in (True, False):
        trace = Attempt(now - 0.3, now, phase="warm", priced=priced)
        with measuring(trace):
            speak_syn6288("test", post_delay=0)
        trace.save(path, 0)
    with path.open("a") as f:
        f.write('{"incomplete":')
    report = summarize_attempts(path)
    assert report["invalid_lines"] == 1
    ms = report["warm"]["ms"]
    assert ms["stable_to_quote"]["n"] == 1
    assert ms["stable_to_uart"]["n"] == 2
    assert ms["trigger_to_stable"]["p95"] == 300


def test_matrix_detects_reused_runtime_drift(hardware, monkeypatch):
    monkeypatch.setattr("builtins.input", lambda *a: "")
    inference = Runtime.inference

    def drift(self, inputs):
        outputs = inference(self, inputs)
        if self.calls > 1:
            outputs[0][0, 0, 1] += 1
        return outputs

    monkeypatch.setattr(Runtime, "inference", drift)
    cfg, *_ = demo.parse_transaction_args([])
    report = board_checks.matrix(Path("matrix"), cfg, 2)
    assert set(report) == set("ABCD")
    assert report["A"]["raw_changes_vs_A"] == 0
    assert report["B"]["raw_changes_vs_A"] == 5
    assert all(item["prediction_mismatches"] == 0 for item in report.values())
    samples = lines("matrix/samples.jsonl")
    assert len(samples) == 24
    for sample in samples:
        assert sample["frame_seq"] and sample["captured_ns"]
        assert (Path("matrix") / sample["image"]).exists()
        with np.load(Path("matrix") / sample["tensors"]) as data:
            assert set(data.files) == {"input", "out_0"}


def test_guided_checkout_and_baseline(hardware, monkeypatch):
    from unittest.mock import MagicMock
    from tts_output import speak_text

    Path("config/hx711_scale.json").write_text("{}")
    monkeypatch.setattr("builtins.input", lambda *a: "")
    monkeypatch.setattr(demo, "speak_text", speak_text)
    serial = MagicMock()
    serial.return_value.__enter__.return_value.write.side_effect = len
    monkeypatch.setitem(sys.modules, "serial", SimpleNamespace(Serial=serial))
    monkeypatch.setattr(demo, "publish_record", Mock(side_effect=ConnectionRefusedError("offline")))

    def simulate(cmd, check):
        argv = cmd[3:]
        directory = Path(argv[argv.index("--test-dir") + 1])
        if directory.name == "fault":
            serial.side_effect = OSError("missing serial")
            weights = [0] + [500] * 6
        else:
            serial.side_effect = None
            weights = []
            checks = [500, 0, 600] if directory.name == "weight" else [500, 500]
            for final in checks:
                weights.extend([0] + [500] * 5 + [final, 0, 0])
        if "--test-hold" in argv:
            argv[argv.index("--test-hold") + 1] = "0"
        values = iter(weights)

        def read(*a):
            if threading.current_thread().name == "weight-guard":
                return 0, 500
            try:
                return 0, next(values)
            except StopIteration:
                pytest.fail("Unexpected extra read")

        with monkeypatch.context() as mp:
            mp.setattr(service, "WeightReader", lambda *a: SimpleNamespace(read_once=read))
            mp.setattr(sys, "argv", ["service", "--verbose", "--poll-interval", "0", "--cooldown", "0", *argv])
            return SimpleNamespace(returncode=service.main())

    monkeypatch.setattr(board_checks, "subprocess", SimpleNamespace(run=simulate))
    monkeypatch.setattr(sys, "argv", ["board_checks", "checkout", "--out", "guard"])
    assert board_checks.main() == 0
    assert all(board_checks.check_results(Path("guard")).values())
    monkeypatch.setattr(sys, "argv", ["board_checks", "baseline", "--out", "timing", "--count", "1"])
    assert board_checks.main() == 0
    result = json.loads(Path("timing/profile.summary.json").read_text())
    assert result["cold"]["preloaded"] == 0
    assert result["warm"]["preloaded"] == 1
    assert result["warm"]["ms"]["stable_to_quote"]["n"] == 1
