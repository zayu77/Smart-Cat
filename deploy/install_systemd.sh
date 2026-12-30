#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
SYSTEMD_DIR=/etc/systemd/system
CONFIG_DIR=/etc/smart-cat

if [[ "$(id -u)" -ne 0 ]]; then
  echo "Run this installer with sudo." >&2
  exit 1
fi

install -d -m 0755 "$CONFIG_DIR"
install -d -m 0755 "$ROOT_DIR/data"
chmod 0755 "$ROOT_DIR/deploy/run_edge_service.sh" "$ROOT_DIR/deploy/run_outbox_publish.sh"
install -m 0644 "$ROOT_DIR/deploy/systemd/smart-cat-edge.service" "$SYSTEMD_DIR/"
install -m 0644 "$ROOT_DIR/deploy/systemd/smart-cat-outbox.service" "$SYSTEMD_DIR/"
install -m 0644 "$ROOT_DIR/deploy/systemd/smart-cat-outbox.timer" "$SYSTEMD_DIR/"

created_config=0
if [[ ! -f "$CONFIG_DIR/edge.env" ]]; then
  install -m 0600 "$ROOT_DIR/deploy/systemd/smart-cat-edge.env.example" "$CONFIG_DIR/edge.env"
  created_config=1
  echo "Created $CONFIG_DIR/edge.env. Review board paths and calibration before starting services."
else
  echo "Keeping existing $CONFIG_DIR/edge.env"
fi

systemctl daemon-reload
systemctl enable smart-cat-edge.service smart-cat-outbox.timer
if [[ "$created_config" -eq 1 ]]; then
  echo "Services are enabled but not started. Edit $CONFIG_DIR/edge.env, then run:"
  echo "  systemctl restart smart-cat-edge.service smart-cat-outbox.timer"
  exit 0
fi
systemctl restart smart-cat-edge.service
systemctl restart smart-cat-outbox.timer
systemctl --no-pager --full status smart-cat-edge.service smart-cat-outbox.timer || true
