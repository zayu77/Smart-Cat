# Smart-Cat systemd 部署

这组文件用于板端 C++ 交易服务的开机启动和 MQTT outbox 定时补传。

## 安装

将 `deploy/`、`edge/build-rk3576-p09/smart_cat_edge` 和模型同步到 `/home/cat/Smart-Cat`，然后执行：

```bash
sudo deploy/install_systemd.sh
sudo editor /etc/smart-cat/edge.env
sudo systemctl restart smart-cat-edge.service
sudo systemctl restart smart-cat-outbox.timer
```

安装脚本第一次运行会创建 `/etc/smart-cat/edge.env`。后续运行会保留已有配置文件，避免覆盖校准值和 broker 设置。

## 服务职责

- `smart-cat-edge.service` 持续运行 C++ 交易状态机的 service 模式，直到收到 systemd 停止信号，异常退出后由 systemd 重启。
- `smart-cat-outbox.timer` 每 30 秒触发 `smart-cat-outbox.service`，发布 SQLite outbox 中的消息。
- 两个服务都把标准输出和错误输出写入 journal。

## 验收

```bash
systemctl is-enabled smart-cat-edge.service smart-cat-outbox.timer
systemctl is-active smart-cat-edge.service smart-cat-outbox.timer
journalctl -u smart-cat-edge.service -n 50 --no-pager
journalctl -u smart-cat-outbox.service -n 50 --no-pager
```

放置商品后应能在 edge 服务日志中看到 `stored transaction=`。broker 可用时 outbox 日志应出现 `published=1 pending=0`。停止 edge 服务后再次启动，服务应能恢复。故意配置不可达 broker 时，outbox 消息应继续保留，恢复地址后由下一次 timer 触发补传。
