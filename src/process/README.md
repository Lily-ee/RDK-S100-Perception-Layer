# 图像处理（占位目录，当前无代码）

> ⚠ 当前 `src/process/` **没有任何代码**，仅为预留目录。
> 实际的图像处理逻辑分布在：
> - 缩放/letterbox：`src/decode/letterbox.*`（C++，VPS 缩放后合成 960×960）与
>   `src/inference/yolo11_bpu.py`（推理后处理：反量化/NMS/坐标反算）；
> - 模型输入预处理：已由解码侧完成（VPS 缩放 + letterbox 输出 960×960 NV12）。
