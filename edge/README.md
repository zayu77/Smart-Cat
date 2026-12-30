# Smart-Cat Edge C++ 工程

这是 Smart-Cat 板端 C++17 工程。当前已包含 V4L2 摄像头采集、JPEG/PNG/PPM 图像解码、RGB 预处理、YOLO 后处理和可选 RKNN C API 后端，用于逐步替换 Python 板端主流程。工程保持模块化，后续再接入 HX711、SYN6288、SQLite 和 MQTT。

## 本地构建

```bash
cmake -S edge -B edge/build -DCMAKE_BUILD_TYPE=Debug
cmake --build edge/build
ctest --test-dir edge/build --output-on-failure
edge/build/smart_cat_edge --version
edge/build/smart_cat_edge --simulate
```

Windows PowerShell 可以使用 Visual Studio 的 CMake 或 MinGW CMake。项目不依赖 OpenCV、RKNN 或 GPIO 库，所以第一步可以在开发机完成。

## WSL Ubuntu 构建

WSL Ubuntu 22.04 适合做 Linux 侧的工程验证：

```bash
cd /mnt/d/vscode/Smart-Cat
cmake -S edge -B edge/build-wsl -DCMAKE_BUILD_TYPE=Debug
cmake --build edge/build-wsl --parallel
ctest --test-dir edge/build-wsl --output-on-failure
edge/build-wsl/smart_cat_edge --self-test
```

WSL 可以验证 C++、CMake、CTest、Linux 编译器和大部分硬件无关代码。RK3576 NPU、板载 GPIO、板端 UART 和实际 V4L2 设备仍需在鲁班猫上验证。

## V4L2 摄像头采集

Linux 构建会使用 `open`、`ioctl`、`mmap` 和 `poll` 访问 V4L2 设备。默认请求 `/dev/video0`、`640x480`、`MJPG` 和 4 个 MMAP 缓冲区。每个 `CameraFrame` 都包含实际宽高、像素格式、帧序号、驱动时间戳、时间戳类型和复制出的图像字节。

重量稳定后可以把单调时钟作为截止点传给 `read_frame_after(cutoff_ns)`。接口会跳过截止点之前以及等于截止点的帧，只接受之后的有效帧。驱动没有提供 `CLOCK_MONOTONIC` 时间戳时会报告错误，避免把稳定前的旧画面当成新帧。

在 WSL 或板端运行采集冒烟测试：

```bash
edge/build-wsl/smart_cat_edge --camera-smoke /dev/video0 640 480 10 MJPG
```

如果摄像头只支持 YUYV，可改用：

```bash
edge/build-wsl/smart_cat_edge --camera-smoke /dev/video0 640 480 10 YUYV
```

Windows 构建会使用同一套配置校验和接口桩，实际 V4L2 打开操作只在 Linux 构建中启用。WSL 没有映射摄像头时出现 `open /dev/video0: No such file or directory` 属于预期结果。

板端验收前先查看设备支持的格式：

```bash
v4l2-ctl --list-formats-ext -d /dev/video0
```

板端验收至少保留以下结果：

1. 连续读取 10 帧，序号递增，字节数大于 0，实际格式与设备支持列表一致。
2. 用摄像头支持的另一组分辨率重复测试，记录驱动实际返回的宽高。
3. 结束进程后再次启动，确认设备可以重新打开。
4. 运行期间拔出摄像头，记录错误信息。重新插入后再次启动，确认设备节点可以恢复。

WSL 没有 `/dev/video0` 时，可以运行无硬件 Linux 测试：

```bash
cd /home/zayu/projects/smart-cat-07
cmake -S /mnt/d/vscode/Smart-Cat/edge -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

其中 6 项 `camera_*` 测试使用临时文件和链接器包装的 `ioctl`、`poll` 响应，覆盖取帧、判稳后新帧、超时、断开重连、清理和异常缓冲区。它们用于验证资源管理和状态转换，不代表真实摄像头格式已经在 WSL 中工作。

## RK3576 ARM64 构建

准备 `aarch64-linux-gnu-g++` 交叉编译器后，复制并修改：

```text
edge/cmake/aarch64-linux-gnu.toolchain.cmake.example
```

然后执行：

```bash
cmake -S edge -B edge/build-rk3576 \
  -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_TOOLCHAIN_FILE="$PWD/edge/cmake/aarch64-linux-gnu.toolchain.cmake.example"
cmake --build edge/build-rk3576 --parallel
```

WSL Ubuntu 22.04 已验证 `g++-aarch64-linux-gnu` 可以生成 AArch64 ELF。当前工程还没有链接 RKNN、libgpiod、termios、SQLite 或 MQTT。交叉编译器验证成功后再逐个引入板端依赖。

如果 WSL 安装了 `qemu-user-static`，可以先验证 ARM64 程序入口：

```bash
qemu-aarch64-static -L /usr/aarch64-linux-gnu \
  edge/build-rk3576/smart_cat_edge --version
qemu-aarch64-static -L /usr/aarch64-linux-gnu \
  edge/build-rk3576/smart_cat_edge --self-test
```

## RKNN C API 后端

PC 和 WSL 默认使用不链接 RKNN 的构建，可以验证图像预处理和 YOLO 解码。板端需要提供 `rknn_api.h` 和 `librknnrt.so` 的实际路径：

```bash
cmake -S edge -B edge/build-rk3576-rknn \
  -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_TOOLCHAIN_FILE="$PWD/edge/cmake/aarch64-linux-gnu.toolchain.cmake.example" \
  -DSMART_CAT_BUILD_TESTS=OFF \
  -DSMART_CAT_ENABLE_RKNN=ON \
  -DSMART_CAT_RKNN_INCLUDE_DIR=/path/to/rknn/include \
  -DSMART_CAT_RKNN_LIBRARY=/path/to/librknnrt.so
cmake --build edge/build-rk3576-rknn --parallel
```

构建后先查询模型输入输出属性：

```bash
edge/build-rk3576-rknn/smart_cat_edge --rknn-info models/yolo_product_detector.rknn
```

程序会读取模型实际的张量类型、布局、字节数和维度。后处理支持 Python 当前使用的 `[1, 7, 8400]` 通道优先输出，也支持行优先输出。真实 RKNN 后端接入前，先用 `--rknn-info` 确认模型属性，再固定图片逐图对齐。

确认模型属性后，可以对单张 JPG、PNG 或 PPM 图片执行一次 C++ 推理：

```bash
edge/build-rk3576-rknn/smart_cat_edge \
  --rknn-infer yolov11model-train/product_yolov11/images/val/apple_12.jpg \
  models/yolo_product_detector.rknn 0.35
```

该命令会根据模型输入属性自动选择尺寸、布局和数据类型，然后执行后处理。当前输出用于和 Python 逐图比对，尚未接入商品计价状态机。

摄像头帧可以直接送入同一条推理链路。MJPG 会在内存中解码，YUYV 会在内存中转换为 RGB，不需要先写入临时图片：

```bash
edge/build-rk3576-rknn/smart_cat_edge \
  --camera-rknn-smoke /dev/video0 640 480 3 \
  models/yolo_product_detector.rknn MJPG 0.35
```

把 `MJPG` 改成 `YUYV` 可以验证另一种采集格式。每帧会打印 `capture_ms`、`decode_ms`、`preprocess_ms`、`infer_ms`、`postprocess_ms` 和 `total_ms`。当前命令用于 08 的链路验收，仍未替代 Python 交易主流程。

## HX711 与 SYN6288

09 的硬件后端默认关闭，便于在 PC 和 WSL 编译。板端使用 `libgpiod` v1 和 `termios` 构建：

```bash
cmake -S edge -B edge/build-rk3576-p09 \
  -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_TOOLCHAIN_FILE="$PWD/edge/cmake/aarch64-linux-gnu.toolchain.cmake.example" \
  -DSMART_CAT_BUILD_TESTS=OFF \
  -DSMART_CAT_ENABLE_GPIOD=ON \
  -DSMART_CAT_GPIOD_INCLUDE_DIR=/path/to/gpiod/include \
  -DSMART_CAT_GPIOD_LIBRARY=/path/to/libgpiod.so
```

先在没有外设的环境检查 SYN6288 帧：

```bash
edge/build-wsl/smart_cat_edge --syn6288-frame "测试" gb2312
```

板端连接 HX711 后，使用 GPIO chip 和 line offset 读取样本。示例对应当前 Python 配置的 `gpiochip4`、DOUT line 6、SCK line 4：

```bash
edge/build-rk3576-p09/smart_cat_edge \
  --hx711-read gpiochip4 6 gpiochip4 4 10 0 1
```

参数末尾的两个数字分别是 `offset` 和 `scale`。程序会打印原始样本、中值离群值过滤结果和克重。去皮与已知重量标定仍建议先使用现有 Python 工具生成校准值，再把结果传给 C++。

C++ 也提供分步校准命令。确认秤盘为空时执行去皮：

```bash
sudo edge/build-rk3576-p09/smart_cat_edge \
  --hx711-tare gpiochip4 6 gpiochip4 4 20
```

记下输出的 `offset`，放上已知重量后执行标定。例如已知重量为 500 克、空秤 offset 为 173114：

```bash
sudo edge/build-rk3576-p09/smart_cat_edge \
  --hx711-calibrate gpiochip4 6 gpiochip4 4 20 500 173114
```

输出的 `scale` 是 raw counts per gram，之后把 offset 和 scale 传给 `--hx711-read`。

SYN6288 实际播报命令：

```bash
edge/build-rk3576-p09/smart_cat_edge \
  --syn6288-speak /dev/ttyS10 "测试播报" 9600 gb2312 0
```

`--syn6288-speak` 默认使用音量 0。最后一个参数可以改成 0～16 的音量。执行硬件测试前要确认 GPIO 没有被 sysfs 或其他进程占用，串口设备和 TX/RX/GND 接线正确。HX711 读取超时和 UART 打开失败会直接返回错误，不会继续使用无效数据。

## 多线程交易状态机

10 的第一阶段提供硬件无关的 `TransactionPipeline`。称重事件进入有界事件队列，取帧、推理和播报分别由工作线程处理。稳定重量触发后生成交易 ID，后续任务都必须携带相同 ID。重量在推理或播报期间发生较大变化时，当前交易会取消并使旧结果失效。

```bash
edge/build-wsl/smart_cat_edge --transaction-sim
```

预期状态顺序为 `WAIT_STABLE -> CAPTURE -> INFER -> SPEAK -> WAIT_REMOVE -> IDLE`。当前回调使用模拟取帧、推理和播报，下一步再接入真实 V4L2、RKNN、HX711 和 SYN6288 对象。

真实外设单笔验收使用下面的命令。参数中的 `offset=173119` 和 `scale=204.386` 是当前板端 650 克标定结果：

```bash
sudo edge/build-rk3576-p09/smart_cat_edge \
  --transaction-hardware-once models/yolo_product_detector.rknn \
  /dev/video0 /dev/ttyS10 gpiochip4 6 gpiochip4 4 \
  173119 204.386 MJPG 60
```

程序会持续读取 HX711，检测到稳定重量后取判稳之后的新摄像头帧，执行 RKNN 推理，再通过音量 0 的 SYN6288 播报。最后的 `60` 是等待一笔交易完成的最长秒数。YUYV 摄像头可以把 `MJPG` 换成 `YUYV`。

多笔连续交易使用 `--transaction-hardware-loop`。下面的 `3` 表示同一进程完成 3 笔交易，`180` 是总等待秒数：

```bash
sudo edge/build-rk3576-p09/smart_cat_edge \
  --transaction-hardware-loop models/yolo_product_detector.rknn \
  /dev/video0 /dev/ttyS10 gpiochip4 6 gpiochip4 4 \
  173119 204.386 3 MJPG 180
```

为了扩大推理期间的重量变化窗口，可以追加 `infer_delay_ms`。例如追加 `2000` 会在推理线程开始时等待 2 秒，便于在这段时间改变秤盘重量：

```bash
sudo edge/build-rk3576-p09/smart_cat_edge \
  --transaction-hardware-loop models/yolo_product_detector.rknn \
  /dev/video0 /dev/ttyS10 gpiochip4 6 gpiochip4 4 \
  173119 204.386 1 MJPG 60 2000
```

如果重量偏离稳定重量超过守护阈值，当前交易会取消，旧推理结果会被丢弃。恢复商品重量或清空秤盘后，程序才会继续等待下一笔。

真实硬件模式默认要求重量连续稳定约 800 ms，再结合 3 个样本通过稳定判定。这样可以减少商品刚放上秤时立即结算的情况。

## 目录约定

```text
edge/
├── CMakeLists.txt
├── cmake/        工具链文件
├── include/      公共头文件
├── src/          C++ 实现和程序入口
└── tests/        CTest 单元测试
```

后续模块会按 `hal`、`camera`、`inference`、`business`、`storage` 和 `network` 分层加入。Python 版本继续作为功能和结果对照基线。

## SQLite 交易存储与离线 outbox

启用 SQLite 后，交易记录和待发送消息会在同一个 SQLite 事务中提交。`transaction_id` 同时是交易表主键和 outbox 唯一键，重复提交不会产生重复待发送消息。发布回调返回成功后才标记 `published_at`，失败只增加 `attempts`，消息继续保留。

```bash
edge/build-wsl/smart_cat_edge --store-demo /tmp/smartcat-store.db
edge/build-wsl/smart_cat_edge --store-demo /tmp/smartcat-store.db online
```

第一条命令模拟离线发布，预期 `pending=1`。第二条命令模拟恢复联网，预期 `pending=0 published=1`。板端 ARM64 构建已链接系统 `libsqlite3.so.0` 并运行同样的演示。

板端已经加入无第三方依赖的 MQTT 3.1.1 socket 客户端。它支持明文 TCP、QoS 0/1、PUBACK、用户名密码和 outbox 主题。使用实际 broker 发布待发送消息：

```bash
edge/build-rk3576-p09/smart_cat_edge \
  --outbox-publish /home/cat/Smart-Cat/data/transactions.db \
  <broker-host> 1883 smart-cat-edge 1
```

连接失败时数据库不会被清空，后续重新执行该命令会继续读取 pending 消息。当前 CLI 没有把 MQTT 凭据写入命令行，带认证 broker 需要下一步加入配置文件读取。

### 第 11 项板端验收步骤

先在板端建立一个干净数据库，并模拟一笔离线交易：

```bash
cd ~/Smart-Cat
mkdir -p data
rm -f data/transactions.db
edge/build-rk3576-p09/smart_cat_edge --store-demo data/transactions.db
```

预期输出包含 `pending=1 published=0`。再次执行同一条命令，预期仍只有 1 条 pending 消息，用于确认重复交易 ID 不会产生重复 outbox 记录。

验证 broker 不可用时消息会保留：

```bash
edge/build-rk3576-p09/smart_cat_edge \
  --outbox-publish data/transactions.db 127.0.0.1 1883 smart-cat-edge 1
```

预期看到 `outbox publish failed`。此时不要删除数据库，下一次成功连接时仍应能够发布这条消息。

准备一个可访问板端的 MQTT broker，并在订阅端监听主题 `smart-cat/transactions`。然后执行：

```bash
edge/build-rk3576-p09/smart_cat_edge \
  --outbox-publish data/transactions.db <broker-host> 1883 smart-cat-edge 1
```

预期订阅端收到 1 条 JSON 消息，程序输出 `published=1` 或 pending 数量降为 0。再次执行发布命令，预期不再收到重复消息，pending 保持为 0。

最后做断网恢复测试。先创建 pending 消息，断开板端到 broker 的网络后执行发布命令，确认发布失败且数据库文件仍存在。恢复网络后再次执行相同命令，确认消息只发布 1 次并从 outbox 移除。断电或重启进程后重复检查 pending 数量，用于确认 SQLite 持久化。

当前 `--store-demo` 使用的是演示主题 `smart-cat/transactions`。真实硬件交易也可以在命令末尾追加数据库路径和主题。交易完成并且播报成功后，程序会自动写入 SQLite，并在 outbox 中创建待发布消息：

```bash
sudo edge/build-rk3576-p09/smart_cat_edge \
  --transaction-hardware-once models/yolo_product_detector.rknn \
  /dev/video0 /dev/ttyS10 gpiochip4 6 gpiochip4 4 \
  173119 204.386 MJPG 60 0 data/transactions.db smart-cat/transactions
```

输出中的 `stored transaction=<id> pending=1` 表示交易已经持久化。随后执行 `--outbox-publish` 即可上传该交易，上传失败时消息仍会留在数据库中。

## 第 12 项 systemd 部署

仓库提供了 C++ 交易服务和 MQTT outbox 定时补传的 systemd 单元。先把 `edge/build-rk3576-p09/smart_cat_edge`、`deploy/` 和模型同步到板端，然后执行：

```bash
cd ~/Smart-Cat
sudo deploy/install_systemd.sh
sudo editor /etc/smart-cat/edge.env
```

确认校准值、设备路径、模型路径、数据库路径和 broker 地址后启动服务：

```bash
sudo systemctl restart smart-cat-edge.service
sudo systemctl restart smart-cat-outbox.timer
systemctl status smart-cat-edge.service --no-pager
systemctl list-timers smart-cat-outbox.timer --no-pager
```

`smart-cat-edge.service` 使用 C++ service 模式持续运行交易状态机，异常退出后由 systemd 自动重启。`smart-cat-outbox.timer` 每 30 秒触发一次 outbox 发布，broker 暂时不可用时不会删除消息。查看运行日志：

```bash
journalctl -u smart-cat-edge.service -f
journalctl -u smart-cat-outbox.service -n 50 --no-pager
```

