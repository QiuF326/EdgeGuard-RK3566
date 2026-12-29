# RK3566 人体检测选型实验

本轮沿用 2.2.1 程序和 YOLO11n。板端带 HDMI 的历史记录约 13.24 次检测/秒，推理相关调用平均 72.18 ms。要稳定做到 15 次/秒，串行检测线程平均每帧只有 66.67 ms。后处理约 0.09 ms，单靠去掉 NMS 无法补齐差距。优先测模型计算和数据传输，再考虑减少输入像素。25 FPS 编码与检测吞吐分开统计。

## 为什么同时测三款

- YOLO11n 已跑通实机，是回退和对照基线。
- YOLOv8n 的 Rockchip 导出与基线使用相同的九个输出。可沿用 DFL 解码和 NMS，降低切换风险。用它检验更低推理开销能否缩短连续三次命中的确认时间。
- YOLO26n 的一对一检测头可以免 NMS。当前单输出含最终筛选，实验在筛选前导出坐标和分类分数，按人体类别过滤。需要专门的两输出解码，不能直接喂给九输出检测器。即使去掉 NMS 也要计算取回张量的代价。
- [Rockchip 参考性能](https://github.com/airockchip/rknn_model_zoo#model-performance-benchmarkfps)适合安排实验顺序。最终按本机同时运行摄像头、编码、HDMI 和告警时的结果选型。

## 在电脑复现

Python 3.12 环境使用 numpy 1.26.4、onnx 1.16.2、onnxruntime 1.32.0 和 opencv-python-headless 4.10.0.84。在 artifacts/ai-lab 下放置 [yolo26n.onnx](https://github.com/ultralytics/assets/releases/download/v8.4.0/yolo26n.onnx)、[yolov8n.onnx](https://ftrg.zbox.filez.com/v2/delivery/data/95f00b0fc900458ba134f8b180b3f7a1/examples/yolov8/yolov8n.onnx)、[yolo11n.onnx](https://ftrg.zbox.filez.com/v2/delivery/data/95f00b0fc900458ba134f8b180b3f7a1/examples/yolo11/yolo11n.onnx)、[bus.jpg](https://github.com/ultralytics/ultralytics/raw/main/ultralytics/assets/bus.jpg)，将 [COCO8](https://github.com/ultralytics/assets/releases/download/v0.0.0/coco8.zip) 解压到同一目录。三份模型按 SHA256 校验，原文件不进仓库。

```sh
python scripts/test_person_eval.py
python scripts/prepare_candidates.py artifacts/ai-lab artifacts/ai-lab/bus.jpg
python scripts/person_eval.py artifacts/ai-lab artifacts/ai-lab/coco8
python scripts/person_eval.py artifacts/ai-lab artifacts/ai-lab/coco8 --crop
```

graph-check.json 记录布局和拆图对比。阈值 0.35 下，原图、左右翻转、亮度减半、宽屏拉伸和空白图分别检测到 4、4、4、4、0 人，拆图前后框和分数最大差值均为零。只覆盖这些输入，密集人群的 TopK 截断和多类别冲突仍要验证。

person-eval.json 与 person-crop.json 记录图片和标注摘要、各门限下的命中、误检和漏检。支持替换为自采数据，按场次划分 images/val 和 labels/val，每张图对应一个同名 txt，空场景放空文件。每行写类别和归一化中心坐标、宽高，人体类别为 0。按置信度降序与未匹配真值做 IoU ≥ 0.5 的一对一匹配。

## 固定机位实验

1280×720 全景缩到 640×640 时，实际图像占 640×360。保留中间 800×720，可以让有效图像占 640×576，人体理论高度增加 60%，仍只推理一次。警戒区左右各留 80 像素余量，但横跨裁剪线的人可能被截断。实验按原图比例截取中间 62.5% 宽度，将框映射回原图后，用底边中点判断是否进入横向 25% 至 75%、纵向 20% 至底边的区域。

下表为 COCO8 验证集 4 图、10 个人体标注，其中 8 个在区域内。固定置信度 0.35，表内数字是命中数，六组均无误检。图片保留各自宽高比，并非实机 720p 视频。

| 模型 | 全图输入，全部人 | 裁剪输入，全部人 | 全图输入，区内人 | 裁剪输入，区内人 |
| --- | ---: | ---: | ---: | ---: |
| YOLOv8n | 3 | 4 | 2 | 3 |
| YOLO11n | 3 | 4 | 2 | 3 |
| YOLO26n | 4 | 3 | 3 | 2 |

裁剪的收益方向随模型改变，因此保持全图默认。全图门限降到 0.20 时，26n 命中 7 个并误检 1 个，11n 命中 6 个并误检 3 个。单帧误检与最终误报警不是同一指标。样本极少且与 COCO128 校准来源可能重合，只作为解码与对照流程检查。

## 板端转换与发布条件

在独立实验目录放置两个候选 ONNX 和 scripts 下的 prepare_candidates.py、convert-candidate.py。沿用[转换环境](setup.md)和 128 张预处理校准图的绝对路径清单。每次指定全新的输出目录，保留转换记录和模型摘要。

```sh
python convert-candidate.py yolov8n "$CALIBRATION" v8-trial
python convert-candidate.py yolo26n "$CALIBRATION" v26-trial
```

转换后先检查输出布局、量化参数、坐标与同图预测，再做整机对比。按同一误报预算比较现场进入事件召回、重复提醒和首次告警时间。要求检测 ≥15 FPS、采集到结果的 P95 ≤200 ms、编码约 25 FPS。保存对照结果、模型哈希与回退验证之后再决定是否统一发布。

## 独立计时工具

在项目根目录执行以下命令。转换输出目录分别使用 artifacts/ai-lab/yolov8n-int8 和 artifacts/ai-lab/yolo26n-int8，缺失的候选会记录为 UNVERIFIED。需要板端 OpenCV 4 开发包和 RKNN 运行库。该工具单独编译，不改应用构建号。

```sh
mkdir -p artifacts/ai-lab
cd artifacts/ai-lab
sdk=../../third_party/rknn-2.5
g++ -std=c++17 -O3 -Wall -I"$sdk" ../../scripts/npu_probe.cpp -L"$sdk" -lrknnrt $(pkg-config --cflags --libs opencv4) -o probe
python3 ../../scripts/probe_candidates.py
```

使用板载 bus.jpg 静态图，预热 10 次，测量 100 次。comparison 目录下每个模型有样本 CSV、输出布局日志和 JSON 摘要。JSON 耗时数组依次是均值和 P95，单位为毫秒。开始前检查主程序是否运行。该工具只检查接口执行情况，不判断检测结果是否正确。

首次 YOLO11n INT8 测量中，提交输入、运行、取输出、释放分别平均 0.798、50.559、3.798、0.008 ms。按每轮完整调用统计，均值 55.164 ms、P95 68.207 ms。计时不含图片预处理、后处理、摄像头、编码或显示。运行时可能在取输出时等待计算完成，因此不能把 3.798 ms 全部归为内存复制。与带显示运行时存在差距，需同样本逐项开启负载才能定位原因。
