"""Checkout regressions with simulated post-NMS detections, no RKNN hardware."""

import json
from pathlib import Path
from unittest.mock import Mock

import cv2
import numpy as np
import pytest

from dashboard_data import summarize, update_transaction_record
from device_policy import apply_policy_to_record
from product_memory import add_product_memory, match_product_memory
from recognize_product_detector_rknn import recognize_product_detector_rknn
from transaction_utils import append_jsonl, build_transaction
from voice_accessibility import pending_text, price_text


PRODUCTS = {
    "apple": {"name": "苹果", "unit_price": 9.9, "unit": "斤"},
    "orange": {"name": "橙子", "unit_price": 7.8, "unit": "斤"},
}
APPLE = {"product_id": "apple", "confidence": 0.96, "bbox_xyxy": [10, 10, 40, 40]}
ORANGE = {"product_id": "orange", "confidence": 0.78, "bbox_xyxy": [60, 60, 90, 90]}


def scene(path, background, box=None, color=(0, 0, 240)):
    image = np.full((100, 100, 3), background, np.uint8)
    if box:
        x1, y1, x2, y2 = box
        image[y1:y2, x1:x2] = color
    ok, encoded = cv2.imencode(".png", image)
    assert ok
    encoded.tofile(str(path))
    return path


def recognize(tmp_path, detections, weight_g=500, **kwargs):
    products_path = tmp_path / "products.json"
    products_path.write_text(json.dumps(PRODUCTS), encoding="utf-8")
    detector = Mock()
    detector.predict_image.return_value = detections
    return recognize_product_detector_rknn(
        tmp_path / "query.png", tmp_path / "unused.rknn", products_path,
        detector=detector, weight_g=weight_g, memory_path=tmp_path / "memory.jsonl", **kwargs,
    )


@pytest.mark.parametrize("topk,score", [(3, 0.96), (1, 0.96), (3, 0.80)])
def test_mixed_products_block_price_and_memory(tmp_path, topk, score):
    image = scene(tmp_path / "query.png", (0, 0, 240))
    add_product_memory(tmp_path / "memory.jsonl", {"source_image": str(image)}, "apple", PRODUCTS["apple"])
    result = recognize(tmp_path, [dict(APPLE, confidence=score), ORANGE], topk=topk)
    assert result["status"] == "mixed_products"
    assert result["memory_match"] is None
    assert result["product_id"] == "unknown"
    assert result["total_price"] is None
    assert len(result["detections"]) == 2
    record = build_transaction(result, image, "test")
    apply_policy_to_record(record, {"low_confidence_action": "accept", "voice_template": "报价"})
    assert record["status"] == "mixed_products"
    assert record["total_price"] is None
    assert summarize([record])["total_weight_g"] == 0
    assert summarize([record])["total_sales"] == 0
    for text in (record["voice_text"], pending_text(record), price_text(record)):
        assert "分开称重" in text


def test_mixed_products_cannot_be_repriced_or_bound(tmp_path):
    record = build_transaction(recognize(tmp_path, [APPLE, ORANGE]), tmp_path / "query.png", "test")
    records = tmp_path / "transactions.jsonl"
    append_jsonl(records, record)
    with pytest.raises(ValueError, match="分开称重"):
        update_transaction_record(records, tmp_path / "products.json", record["transaction_id"], {"product_id": "apple"})
    with pytest.raises(ValueError, match="分开称重"):
        add_product_memory(tmp_path / "memory.jsonl", record, "apple", PRODUCTS["apple"])
    assert not (tmp_path / "memory.jsonl").exists()


def test_two_apples_use_total_weight(tmp_path):
    result = recognize(tmp_path, [APPLE, dict(ORANGE, product_id="apple")])
    assert result["status"] == "accepted"
    assert result["total_price"] == 9.9


def test_match_uses_current_box_even_when_product_moves(tmp_path):
    seed = scene(tmp_path / "seed.png", (255, 0, 0), APPLE["bbox_xyxy"])
    scene(tmp_path / "query.png", (0, 255, 0), ORANGE["bbox_xyxy"])
    record = {"source_image": str(seed), "detections": [APPLE]}
    add_product_memory(tmp_path / "memory.jsonl", record, "apple", PRODUCTS["apple"])
    result = recognize(tmp_path, [dict(ORANGE, confidence=0.4)])
    assert result["status"] == "memory_matched"
    assert result["product_id"] == "apple"
    assert result["memory_match"]["similarity"] == pytest.approx(1)


def test_tray_region_ignores_outer_border_and_rejects_empty_or_ambiguous(tmp_path):
    seed = scene(tmp_path / "seed.png", (255, 0, 0), [20, 20, 80, 80])
    memory = tmp_path / "memory.jsonl"
    record = {"source_image": str(seed)}
    add_product_memory(memory, record, "apple", PRODUCTS["apple"])
    query = scene(tmp_path / "query.png", (0, 255, 0), [20, 20, 80, 80])
    assert recognize(tmp_path, [])["status"] == "memory_matched"
    assert recognize(tmp_path, [], weight_g=0)["total_price"] is None
    add_product_memory(memory, record, "orange", PRODUCTS["orange"])
    ambiguous = recognize(tmp_path, [])
    assert ambiguous["total_price"] is None
    assert ambiguous["memory_lookup"]["status"] == "ambiguous"
    assert ambiguous["memory_lookup"]["similarity_gap"] == 0
    scene(query, (128, 128, 128))
    empty = recognize(tmp_path, [])
    assert empty["total_price"] is None
    assert empty["memory_lookup"]["status"] == "below_threshold"
    assert empty["memory_lookup"]["similarity"] < 0.88


def test_insufficient_evidence_preserves_manual_review(tmp_path, monkeypatch):
    image = scene(tmp_path / "query.png", (0, 0, 240))
    add_product_memory(tmp_path / "memory.jsonl", {"source_image": str(image)}, "apple", PRODUCTS["apple"])
    monkeypatch.setattr("product_memory.cosine_similarity", lambda a, b: 0.9051)
    result = recognize(tmp_path, [])
    record = build_transaction(result, image, "test")
    apply_policy_to_record(record, {})
    assert record["status"] == "needs_confirm"
    assert record["total_price"] is None
    assert record["memory_lookup"]["similarity"] == 0.9051
    assert recognize(tmp_path, [], memory_threshold=0.88)["status"] == "memory_matched"


def test_invalid_box_cannot_fall_back_to_background(tmp_path):
    image = scene(tmp_path / "query.png", (0, 0, 240))
    memory = tmp_path / "memory.jsonl"
    invalid = dict(APPLE, confidence=0.5, bbox_xyxy=[110, 10, 120, 40])
    add_product_memory(memory, {"source_image": str(image)}, "apple", PRODUCTS["apple"])
    result = recognize(tmp_path, [invalid])
    assert result["memory_lookup"]["status"] == "error"
    assert result["total_price"] is None
    with pytest.raises(ValueError, match="bounding box"):
        add_product_memory(memory, {"source_image": str(image), "detections": [invalid]}, "apple", PRODUCTS["apple"])


def test_only_compatible_features_are_compared(tmp_path: Path):
    image = scene(tmp_path / "query.png", (0, 0, 240))
    memory = tmp_path / "memory.jsonl"
    record = {"source_image": str(image), "detections": [APPLE]}
    item = add_product_memory(memory, record, "apple", PRODUCTS["apple"])
    for version, box, expected in [
        ("hsv-grid-v1", APPLE["bbox_xyxy"], True),
        ("hsv-grid-v1", None, False),
        ("future", APPLE["bbox_xyxy"], False),
    ]:
        legacy = dict(item, feature_version=version, bbox_xyxy=box)
        memory.write_text(json.dumps(legacy) + "\n", encoding="utf-8")
        assert match_product_memory(image, PRODUCTS, memory) is None
        match = match_product_memory(image, PRODUCTS, memory, bbox_xyxy=APPLE["bbox_xyxy"])
        assert bool(match) is expected
