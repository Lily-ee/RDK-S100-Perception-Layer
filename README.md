# ZhengYuan_Visual

板端视觉项目：**视频解码 → 图像处理 → 图像识别 → 输出文件 → 日志落盘**。
运行于 Horizon RDK (D-Robotics) 开发板，aarch64 / Ubuntu。

## 数据流

```
视频源(文件/RTSP/摄像头)
        │
        ▼
   视频解码 (src/decode, video/)     ← 硬件解码器(VPU/JPU/BPU)对接
        │
        ▼
   图像处理 (src/process/)           ← 缩放/归一化/ROI/颜色转换等
        │
        ▼
   图像识别 (src/inference/)         ← 模型加载 + BPU/CPU 推理
        │
        ├──────────────┐
        ▼              ▼
   输出文件          日志落盘
   (src/output/)     (src/logger/)
```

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
│   ├── main.py         # 程序入口
│   ├── pipeline.py     # 流水线编排
│   ├── decode/         # 视频解码
│   ├── process/        # 图像处理
│   ├── inference/      # 图像识别
│   ├── output/         # 输出文件
│   ├── logger/         # 日志落盘
│   └── common/         # 公共工具
├── video/              # 视频处理（视频源/编码/演示脚本）
├── tests/              # 测试文件
├── logs/               # 日志文件（运行时落盘，不入库）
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
| `src/`       | 主要代码（解码/处理/推理/输出/日志） | 是 |
| `video/`     | 视频处理相关（源抽象、编码、演示） | 是 |
| `docs/`      | 说明文档 | 是 |
| `tests/`     | 测试文件 | 是 |
| `logs/`      | 运行时日志落盘 | 否 |
| `output/`    | 运行时输出文件 | 否 |
| `tmp/`       | 临时文件 | 否 |

## 快速开始

```bash
# 环境见 docs/deployment.md
python3 src/main.py
```

详见 [docs/](docs/)。
