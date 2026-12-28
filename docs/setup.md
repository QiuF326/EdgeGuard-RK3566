# 快速复现

## 不接开发板

在项目根目录执行以下命令。只需 CMake 3.18+、C++17 编译器和 Python 3.10+。默认不加载厂商库，不需要相机。

```bash
cmake -S . -B build-host -DEDGE_BOARD=OFF
cmake --build build-host --parallel 2
ctest --test-dir build-host -V
```

可以看到模拟边界序列和 INT8 对照结果。测试覆盖过期、重复帧、跨帧间断、冷却、真实离开后的重入、不同退出边界、音箱失败隔离和构建号。GitHub Actions 配置覆盖这部分和提交内容检查。

## Orange Pi 3B

实测环境为 Ubuntu 22.04 ARM64、厂商内核 5.10.160-rockchip-rk356x、RKNPU 0.9.6、RGA 1.9.3、OpenCV 4.5.4、Rockchip MPP 开发包。使用带厂商驱动的系统。需要 cmake、g++、Python 3、v4l-utils、media-ctl、psmisc。音箱可选，需要用户会话可用的 paplay。

从[依赖清单](../NOTICE.md)取得匹配的头文件、共享库和模型。以下目录都从仓库根目录算起。CMake 接受 -DRKNN_RUNTIME_DIR 和 -DZLM 覆盖。

```text
third_party/rknn-2.5/{rknn_api.h,librknnrt.so}
third_party/reference/3rdparty/zlmediakit/{include/,aarch64/libmk_api.so}
models/yolo11n-int8-rk3566.rknn
```

```bash
cmake -S . -B build -DEDGE_BOARD=ON -DCMAKE_BUILD_TYPE=Release
cmake --build build -j2
ctest --test-dir build --output-on-failure
build/edge_guard --version
```

每次构建板端应用会分配一个版本号，VERSION 指定当前系列的起点。artifacts/versions 中用原子创建目录记录已占用的号。失败构建也占号，切换构建目录仍保留计数。独立克隆不共享计数，发布时结合 SHA-256 确认身份。只跑主机测试或改文档不增加板端版本。

### 模型与静态检查

转换环境用 RKNN-Toolkit2 2.5.0、Python 3.10、NumPy 1.26.4、ONNX 1.16.2、OpenCV。将 [Rockchip 适配版 YOLO11n](https://ftrg.zbox.filez.com/v2/delivery/data/95f00b0fc900458ba134f8b180b3f7a1/examples/yolo11/yolo11n.onnx) 放到 models/yolo11n.onnx，[COCO128](https://github.com/ultralytics/assets/releases/download/v0.0.0/coco128.zip) 放到 .tools/coco128.zip。已有匹配 RKNN 时跳过转换。转换输出路径固定，切勿在已挂接历史模型的目录直接重做转换。验证脚本需要 NumPy。

```bash
python3 scripts/convert-yolo11.py
python3 scripts/run-terminal.py --run-label check --benchmark 100 --dump-outputs 1
python3 scripts/verify-yolo11-decoder.py "$(ls -dt artifacts/check-* | head -1)"
```

静态测试默认使用系统 /opt/rknn_yolov5_demo/model/bus.jpg，可显式加 --check-image 文件。只支持 640 方形输入、三尺度、6/9 个 NCHW INT8 头、80 类、每边 16 个 DFL bin。单输出通用 ONNX 无法直接套用。输出头不匹配时让程序明确报错。

### 同帧规则对照

需要 Python OpenCV。用系统示例图生成 29 秒可重复的水平平移序列。不同内容的图片需要重新选 ROI。

```bash
python3 scripts/boundary-demo.py /opt/rknn_yolov5_demo/model/bus.jpg artifacts/demo
python3 scripts/run-terminal.py --run-label margins --seconds 32 --speaker dry-run \
  --config artifacts/demo/region.json --replay-script artifacts/demo/sequence.txt
```

查看本次 run-manifest.json 的 margin_comparison、speaker 和 pipeline_metrics。只有主规则写 events/。脚本拒绝覆盖已有 demo 目录，重复生成请改目录名。回放通过同一个 NPU、MPP 和 RTSP 服务，标记为 replay，禁止真实出声。

### 现场启动

```bash
python3 scripts/inspect-camera-tree.py
media-ctl -d /dev/media0 -p
pactl list short sinks
```

本机 OV5647 位于 1-0036、/dev/v4l-subdev3，摄像头别名 /dev/video-camera0。使用 cam1 overlay。厂商 IQ 文件 /etc/iqfiles/ov5647_rpi-camera-v1_default.json 的 AecFrameRateMode 需要 isFpsFix=1、FpsValue=25。仅当硬件拓扑匹配且摄像头空闲，才在每次重启后按需恢复模式。该操作会短暂停止并重启厂商 3A，配置媒体链和 VBLANK，不改写 IQ 或引导文件。

```bash
sudo python3 scripts/configure-camera-25fps.py
python3 scripts/run-terminal.py --seconds 60 --speaker off
```

需要 3.5 mm 本地提示时把 off 改成 analog，先检查音量。使用 AudioCodec-Playback，优先播放 config/entry.wav，缺少文件时播放 250 ms 短提示音。每次成功入库后异步检查，合并同一轮通知，超时六秒终止播放器。声音失败单独记账。音箱不接入 RTSP。命令须以普通用户运行，按 Ctrl+C 结束。

局域网客户端可用 VLC 打开 `rtsp://<板端IP>:8554/live/camera`。也可在装有 PyAV、Pillow 的电脑上运行以下命令。

```bash
python3 scripts/monitor-rtsp.py artifacts/client --url "rtsp://${BOARD_IP}:8554/live/camera" --seconds 14 --minimum-seconds 8
```

运行时会开放无鉴权 RTSP 服务，只在可信且获准的局域网测试。抓图、日志和事件保存在本地 artifacts/，按需清理。无自动保留期限。不要把摄像头、事件和模型文件提交到仓库。


## HDMI 控制台

依赖 X11、GTK 3、python3-gi、GStreamer 1.0、RTSP、H.264 parser、videorate、mppvideodec、ximagesink 和中文字体。当前窗口按 2560×1440 显示器设计。先停止占用摄像头或 8554 端口的其他程序。

```bash
DISPLAY=:0 python3 scripts/hdmi.py --speaker
```

先点「音箱自检」，再点「启动摄像头」。勾选提醒后启动才对该轮生效。窗口默认单轮 300 秒，结束保留结果，可再启动。停止、退出或 Esc 均可结束采集。如需回放，把前面的示例生成路径设为 artifacts/stress。回放不播放真实告警。

本地自备短语音放 config/entry.wav，建议单声道、不超过 4 秒。仓库不分发合成语音。无此文件时使用内置短鸣。若无声音，检查音箱供电、物理音量、接线、当前用户 PulseAudio 会话和 pactl list short sinks。回放请求成功只说明操作系统播放器正常返回。
