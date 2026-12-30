#!/usr/bin/env bash
set -euo pipefail

: "${SMART_CAT_BINARY:?SMART_CAT_BINARY is not configured}"
: "${SMART_CAT_DATABASE:?SMART_CAT_DATABASE is not configured}"
: "${SMART_CAT_MQTT_HOST:?SMART_CAT_MQTT_HOST is not configured}"
: "${SMART_CAT_MQTT_PORT:?SMART_CAT_MQTT_PORT is not configured}"

exec "$SMART_CAT_BINARY" \
  --outbox-publish "$SMART_CAT_DATABASE" \
  "$SMART_CAT_MQTT_HOST" "$SMART_CAT_MQTT_PORT" \
  "${SMART_CAT_MQTT_CLIENT_ID:-smart-cat-edge}" \
  "${SMART_CAT_MQTT_QOS:-1}"
