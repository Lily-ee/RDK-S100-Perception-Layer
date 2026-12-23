# ZhengYuan_Visual

板端视觉项目：**视频解码 → 图像处理 → 图像识别 → 输出文件 → 日志落盘**。
运行于 Horizon RDK (D-Robotics) 开发板，aarch64 / Ubuntu。

## 数据流

```
视频源(文件/RTSP)
        │
        ▼
   视频解码 (src/decode, adapt/)     ← VPU 硬解 + VPS 缩放 + letterbox，写共享内存
        │
        ▼
   共享内存桥 (src/common/)          ← POSIX shm 帧池 + 每路元数据环形缓冲
        │
        ▼
   图像识别 (src/inference/)         ← YOLO11 BPU 推理
   目标跟踪 (src/tracker/)           ← ByteTrack（每路实例 + 全局 track_id）
   车道映射 (src/output/lane_map.py) ← 4K 点内判
        │
        ▼
   输出文件 (src/output/)            ← 组装 PerceptionFrame + 原子写 perception.json
```

> 注：`src/process/`、`src/logger/` 为**占位目录（当前无代码）**；日志落盘尚未实现
> （`logs/` 为预留）。

## 目录结构

```
ZhengYuan_Visual/
├── README.md           # 项目总览（本文件）
├── .gitignore          # git 忽略规则
├── .gitattributes      # 换行/文本规范
├── docs/               # 说明文档
├── patches/            # 驱动补丁
├── adapt/              # 适配代码（板端 SDK/BPU/VPU 适配封装）
├── models/             # 模型文件（.bin/.onnx 等）
├── config/             # 配置文件
├── src/                # 主要代码
│   ├── main.py         # Python 流水线入口（推理/组装）
│   ├── run.py          # 一键启动编排（先 main 后 vdec）
│   ├── decode/         # 视频解码（C++ vdec）
│   ├── common/         # 共享内存桥 + Python 配置加载
│   ├── inference/      # 图像识别（YOLO11 BPU）
│   ├── tracker/        # 目标跟踪（ByteTrack）
│   ├── output/         # 输出组装（schema/assemble/lane_map）
│   ├── process/        # 占位（当前无代码）
│   ├── logger/         # 占位（当前无代码）
│   └── README.md       # src 详细说明
├── video/              # 视频素材（不入库）
├── tests/              # 测试文件
├── logs/               # 日志文件（预留，当前代码未写日志；不入库）
├── output/             # 输出文件（识别结果/截图，不入库）
└── tmp/                # 临时文件（不入库）
```

## 目录职责速查

| 目录 | 职责 | 是否入 git |
|------|------|-----------|
| `patches/`   | 驱动补丁（内核/编解码器/BPU 补丁） | 是 |
| `adapt/`     | 板端适配代码（HB SDK 封装、硬件抽象） | 是 |
| `models/`    | 模型文件（大文件默认不入库） | 部分 |
| `config/`    | 配置文件（app.yaml 等） | 是 |
| `src/`       | 主要代码（解码/共享内存/推理/跟踪/输出） | 是 |
| `video/`     | 视频素材（素材文件不入库，仅 README 入库） | 部分 |
| `docs/`      | 说明文档 | 是 |
| `tests/`     | 测试文件 | 是 |
| `logs/`      | 日志文件（预留，当前代码未写日志） | 否 |
| `output/`    | 运行时输出文件 | 否 |
| `tmp/`       | 临时文件 | 否 |

## 快速开始

```bash
# 环境见 docs/deployment.md
python3 src/run.py        # 一键启动（自动 make + 先 main 后 vdec，端到端写 perception.json）
```
详见 `src/README.md`（项目源码说明）与 [docs/](docs/)。
