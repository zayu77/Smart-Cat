#!/usr/bin/env bash
set -euo pipefail

: "${SMART_CAT_BINARY:?SMART_CAT_BINARY is not configured}"
: "${SMART_CAT_MODEL:?SMART_CAT_MODEL is not configured}"
: "${SMART_CAT_CAMERA:?SMART_CAT_CAMERA is not configured}"
: "${SMART_CAT_UART:?SMART_CAT_UART is not configured}"
: "${SMART_CAT_DOUT_CHIP:?SMART_CAT_DOUT_CHIP is not configured}"
: "${SMART_CAT_DOUT_LINE:?SMART_CAT_DOUT_LINE is not configured}"
: "${SMART_CAT_SCK_CHIP:?SMART_CAT_SCK_CHIP is not configured}"
: "${SMART_CAT_SCK_LINE:?SMART_CAT_SCK_LINE is not configured}"
: "${SMART_CAT_OFFSET:?SMART_CAT_OFFSET is not configured}"
: "${SMART_CAT_SCALE:?SMART_CAT_SCALE is not configured}"
: "${SMART_CAT_DATABASE:?SMART_CAT_DATABASE is not configured}"

mkdir -p "$(dirname "$SMART_CAT_DATABASE")"

exec "$SMART_CAT_BINARY" \
  --transaction-hardware-service "$SMART_CAT_MODEL" \
  "$SMART_CAT_CAMERA" "$SMART_CAT_UART" \
  "$SMART_CAT_DOUT_CHIP" "$SMART_CAT_DOUT_LINE" \
  "$SMART_CAT_SCK_CHIP" "$SMART_CAT_SCK_LINE" \
  "$SMART_CAT_OFFSET" "$SMART_CAT_SCALE" \
  "${SMART_CAT_FORMAT:-MJPG}" \
  "${SMART_CAT_TIMEOUT_SECONDS:-86400}" "${SMART_CAT_INFER_DELAY_MS:-0}" \
  "$SMART_CAT_DATABASE" "${SMART_CAT_TOPIC:-smart-cat/transactions}"
