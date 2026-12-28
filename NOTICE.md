# 来源与边界

这是基于厂商 BSP、公开模型与示例开发的个人工程。项目使用 AI 辅助实现、代码审阅和测试设计。模型训练、传感器底层驱动和媒体库分别来自上游。没有自行训练 YOLO11n。

- 早期参考 [shum-elli/rknn_cam_rtsp](https://github.com/shum-elli/rknn_cam_rtsp/tree/855a1f576d75da646c6c3bed5623e87b753af925)。早期学习目录保留在本地。本仓库不带原示例的 MPP 封装、YOLOv5 后处理、模型权重或预编译库。新版直接使用 MPP 接口管理 NV12 输入和 H.264 输出。
- 构建依赖 [ZLMediaKit C API](https://github.com/ZLMediaKit/ZLMediaKit)。测试时使用上述固定版本示例的 3rdparty/zlmediakit 文件夹，单独放到 third_party/reference/3rdparty/，保留随附许可。libmk_api.so SHA-256 为 `0ee5b83c4c82b8cabe2f556da846aaedf9e3165fe233052404e57486edb79817`。
- RKNN 运行库取自 [airockchip/rknn-toolkit2](https://github.com/airockchip/rknn-toolkit2/tree/2c723177a94fac65cbc036d722907ddbc91980cf/rknpu2/runtime/Linux/librknn_api)。取 include/rknn_api.h、aarch64/librknnrt.so 放在 third_party/rknn-2.5/ 中。运行库 SHA-256 为 `4b6cc575bedf8952b13db4b1190fa3b3d2ac213f00be774ff6ccd19d651970c0`。
- 模型与头布局参考 [Rockchip YOLO11 示例](https://github.com/airockchip/rknn_model_zoo/tree/main/examples/yolo11) 和 [Ultralytics](https://github.com/ultralytics/ultralytics)。已测 RK3566 INT8 模型 SHA-256 为 `6eaec18e9f2863723db9f6b366fad555290b1299a93ba6aa4c6acc7c1bea433b`。COCO128 只用于量化校准。
- 设备树与驱动学习参考 [Orange Pi Linux](https://github.com/orangepi-xunlong/linux-orangepi/tree/5b622f37c74d893f8a16a9d236fc4152abb6129a)。参考源与板载内核构建时间不同。没有在这个应用仓库中重新发布内核源码或镜像。

第三方组件的用途、许可与分发条件请查阅各自上游。本仓库未统一授权第三方资产。
