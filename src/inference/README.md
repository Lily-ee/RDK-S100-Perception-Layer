# 图像识别（src/inference）

YOLO11 车辆检测在 RDK S100 BPU 上的推理模块（`hbm_runtime`）。

## 职责

- 加载 `.hbm` 模型，吃 C++ 解码侧通过共享内存（`src/common/frame_shm`）送来的
  960×960 letterbox NV12 帧（C++ 已做 VPS 缩放 + letterbox，本模块不再缩放）。
- 输出 `(N, 6)` 检测框，列顺序 `[x1, y1, x2, y2, score, cls]`，坐标已反算回
  **4096×2160 原图像素坐标系**（硬约束：不裁剪、坐标统一在 4K 原图系）。

## 文件

- `yolo11_bpu.py`：`Yolo11BpuDetector`。核心流程 `detect(nv12: bytes) -> np.ndarray`：
  拆 NV12（Y + UV 双平面）→ `hbm_runtime.run()` → 反量化 → single 张量 decode
  （cxcywh→xyxy、conf 过滤、剔退化框、NMS）→ letterbox 反算回 4K → 二次剔退化框。

## 模型（板上实测 2026-12-17）

| 项 | 值 |
|----|----|
| 文件 | `models/ftbdd_960_bigcal_nash_e_960x960_nv12.hbm` |
| 输入 | `images_y (1,960,960,1)` + `images_uv (1,480,480,2)`（NV12 双平面，Y 在前） |
| 输出 | `output0 (1,7,18900)` INT16（single 单张量） |
| 反量化 | per-tensor scale=0.02933694 / zero_point=0（从 `output_quants` 动态读，不写死） |
| 通道语义 | ch0..3=cxcywh（960 像素，模型已内置 DFL）；ch4..6=已 sigmoid 概率 |
| 类别 | 0=car 1=bus 2=van（`FTBDD_NAMES`） |
| 后处理 | 不做 DFL / 不做 sigmoid / 不乘 stride；conf=0.35、iou=0.40、agnostic NMS、max_det=300 |

## 用法

```python
from inference.yolo11_bpu import Yolo11BpuDetector
det = Yolo11BpuDetector("models/ftbdd_960_bigcal_nash_e_960x960_nv12.hbm",
                        src_w=4096, src_h=2160, conf=0.35, iou=0.40)
dets = det.detect(nv12_bytes)  # (N,6) 4K 原图坐标框
```

## 实测结论（2026-12-17，板端）

- 4 路各 15 帧解码 → 推理：每路 12~22 框，坐标全部落在 [0,4096]×[0,2160]，无 NaN。
- 单帧推理耗时约 5.4 ms（首帧含模型加载约 38~48 ms）。
- letterbox 反算参数与 C++ `src/decode/letterbox.h` 一致：4096×2160→960 时
  ratio=0.234375、content=960×506、pad_x=0、pad_y=227。
- 独立对抗审查（review-infer）结论「通过」（修复 1 处：clip 后二次退化框过滤）。

## 已知边界

- `Yolo11BpuDetector` 目前只支持方形输入（`input_w == input_h`，本模型 960×960）。
- 反量化 scale 依赖 `hbm_runtime` 运行时 `output_quants`，不写死；换模型需按新
  `output_quants` 复核后处理。
