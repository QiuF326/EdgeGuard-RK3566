# 版本与回退

采用三段项目版本号。第一段表示架构阶段，第二段表示功能系列，第三段按板端应用构建递增。它是本工程的构建编号约定。版本只在验证后打标签。文档、主机单测、重复运行同一程序不占新号。

| 版本 | 时间 | 变化和证据 |
| --- | --- | --- |
| [v2.1.3](docs/2.1.3.json) | 2026-12-28 | 链接后自动归档，版本与二进制哈希核对，运行清单区分工作区和构建源码。短时实拍、RTSP、静态解码一致性与上一版程序回退检查通过。 |
| [v2.1.2](docs/2.1.2.json) | 2026-12-28 | 增加同帧四组规则对照和可复现的位移回放，强化输入布局检查。归档二进制可用。 |
| [v2.1.1](docs/2.1.1.json) | 2026-12-28 | 独立整理 C++ 工程，聚焦 YOLO11n，直接调用 MPP，加入整数门限、退出滞回、音箱适配和重启后模式预检。保留源码、实测摘要和二进制哈希，未保留该版独立可执行文件。 |
| 1.1.1 历史基线 | 2026-11-27 | 早期实验目录，已有 YOLO11n、最新帧、NV12 叠图、RTSP 和事件保存。事后给基线编号，当时无 Git 提交和标签。原程序 SHA-256 为 `8295e6ed4126c71d5ec27fc7c48348a416ffc036d0a3b333be936d33434f72cb`。 |

## 构建纪律

1. 开发分支按问题拆分，明确测试输入、目标和上版回退路径。保留工作区的 artifacts/versions，不放入 Git。
2. VERSION 是本次发布的版本下限。板端应用每次构建都先独占一个版本目录，失败也不回收。脚本按当前系列内最高占号继续递增。新系列更新 VERSION，例如 2.2.1。
3. 从 2.1.3 起，链接成功自动保存 edge_guard 和 build.json。文件以独占模式创建。源码摘要按 LF 归一化，覆盖 CMakeLists.txt 和 src/。模型、运行库、配置与进程另有哈希。不同机器的本地序列独立，以主板的归档和 Git 标签为发布依据。
4. 验证后更新 VERSION、CHANGELOG 和 docs/版本号.json，核对二进制，执行提交检查，再建立对应的注释标签。发布后不移动标签。构建归档不代表验收通过。
5. 正式构建前核对 git status，使用干净源码。脚本和文档以标签下的内容为准。换机后应带回构建账本，避免重复分号。

## 检查与回退

```bash
git log --oneline --decorate
python3 scripts/check-release.py
python3 scripts/verify-release.py 2.1.3
python3 scripts/verify-release.py 2.1.2 artifacts/versions/2.1.2/edge_guard
python3 scripts/run-terminal.py --binary artifacts/versions/2.1.2/edge_guard --check-image /opt/rknn_yolov5_demo/model/bus.jpg
```

有 Git 标签的工作区可以核对源码和可选二进制。实际板端回退通过指定旧可执行文件完成，不覆盖新程序。启动器默认选 build/edge_guard。旧版与新版在同一张图上各检出 4 人。回退只验证应用静态推理，未涉及系统镜像、内核、全套依赖和现场长时回归。
