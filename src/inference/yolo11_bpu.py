"""YOLO11 BPU 推理（RDK S100 / hbm_runtime）。

输入：C++ 解码侧已 letterbox 好的 960×960 紧密打包 NV12（来自 src/common/frame_shm）。
输出：``(N, 6)`` float32 数组，列顺序 ``[x1, y1, x2, y2, score, cls]``，坐标为
**4096×2160 原图像素坐标系**（硬约束：不裁剪、坐标统一在 4K 原图系）。

模型：``ftbdd_960_bigcal_nash_e_960x960_nv12.hbm``，single 单张量输出
``[1, 7, 18900]`` INT16（ch0..3=cxcywh、ch4..6=已 sigmoid 的类别概率），
per-tensor 反量化 scale≈0.02934（实测 0.02933694）/ zero_point=0（运行时从 output_quants 读，不写死）。
模型说明：本地 ``模型ftbdd_960_bigcal说明.md``；后处理与坐标反算对齐参考实现
``zhengyuan_perception/perc_s100/perception/bpu_detector.py`` 的 ``_decode_single``。
"""
from __future__ import annotations

import math
from typing import Dict, List, Optional, Tuple

import numpy as np

FTBDD_NAMES: Dict[int, str] = {0: "car", 1: "bus", 2: "van"}


class LetterboxParams:
    """与 C++ ``src/decode/letterbox.h`` 的 ``MakeLetterboxParams`` 同一公式。

    ratio = min(canvas/src_h, canvas/src_w)；content = lround(src*ratio)；
    pad = (canvas - content) // 2；反算 ``x_orig=(x-pad_x)/ratio``。
    """

    def __init__(self, src_w: int, src_h: int, canvas: int):
        if src_w <= 0 or src_h <= 0 or canvas <= 0:
            raise ValueError("invalid letterbox geometry")
        self.src_w = src_w
        self.src_h = src_h
        self.canvas = canvas
        self.ratio = min(canvas / src_h, canvas / src_w)
        # std::lround 对正数等价于 floor(x+0.5)，用 np.floor 复刻（避免 Python
        # round() 的银行家舍入在半值处与 C++ 不一致）。
        self.content_w = int(np.floor(src_w * self.ratio + 0.5))
        self.content_h = int(np.floor(src_h * self.ratio + 0.5))
        if self.content_w <= 0 or self.content_h <= 0:
            raise ValueError("letterbox content too small")
        if (self.content_w & 1) or (self.content_h & 1):
            raise ValueError("letterbox content must be even (NV12)")
        self.pad_x = (canvas - self.content_w) // 2
        self.pad_y = (canvas - self.content_h) // 2

    def to_orig_x(self, x: np.ndarray) -> np.ndarray:
        return (x - self.pad_x) / max(self.ratio, 1e-9)

    def to_orig_y(self, y: np.ndarray) -> np.ndarray:
        return (y - self.pad_y) / max(self.ratio, 1e-9)


def _nms(boxes: np.ndarray, scores: np.ndarray, iou_thresh: float) -> np.ndarray:
    """纯 numpy IoU NMS，返回保留下标。"""
    if boxes.size == 0:
        return np.zeros((0,), dtype=np.int64)
    x1, y1, x2, y2 = boxes[:, 0], boxes[:, 1], boxes[:, 2], boxes[:, 3]
    areas = np.maximum(0.0, x2 - x1) * np.maximum(0.0, y2 - y1)
    order = scores.argsort()[::-1]
    keep: List[int] = []
    while order.size > 0:
        i = int(order[0])
        keep.append(i)
        if order.size == 1:
            break
        rest = order[1:]
        xx1 = np.maximum(x1[i], x1[rest])
        yy1 = np.maximum(y1[i], y1[rest])
        xx2 = np.minimum(x2[i], x2[rest])
        yy2 = np.minimum(y2[i], y2[rest])
        inter = np.maximum(0.0, xx2 - xx1) * np.maximum(0.0, yy2 - yy1)
        union = areas[i] + areas[rest] - inter
        iou = np.where(union > 0, inter / np.maximum(union, 1e-12), 0.0)
        order = rest[iou <= iou_thresh]
    return np.asarray(keep, dtype=np.int64)


def _filter_and_nms(dets: np.ndarray, conf: float, iou: float,
                    agnostic: bool, classes: Optional[List[int]],
                    max_det: int) -> np.ndarray:
    """置信度过滤 → 类别过滤 → NMS → max_det（与参考实现 filter_and_nms 一致）。"""
    if dets.size == 0:
        return np.zeros((0, 6), dtype=np.float32)
    dets = dets[dets[:, 4] >= conf]
    if dets.size == 0:
        return np.zeros((0, 6), dtype=np.float32)
    if classes:
        want = set(int(c) for c in classes)
        dets = dets[np.isin(dets[:, 5].astype(np.int64), list(want))]
        if dets.size == 0:
            return np.zeros((0, 6), dtype=np.float32)
    if agnostic:
        dets = dets[_nms(dets[:, :4], dets[:, 4], iou)]
    else:
        picked: List[np.ndarray] = []
        for c in np.unique(dets[:, 5]):
            sub = dets[dets[:, 5] == c]
            picked.append(sub[_nms(sub[:, :4], sub[:, 4], iou)])
        dets = np.concatenate(picked, axis=0) if picked else np.zeros((0, 6), np.float32)
    if dets.shape[0] > max_det:
        order = dets[:, 4].argsort()[::-1][:max_det]
        dets = dets[order]
    return dets.astype(np.float32)


class Yolo11BpuDetector:
    """单个 hbm_runtime 模型实例；``detect(nv12)`` 返回 4K 原图坐标框。"""

    def __init__(self, model_path: str, src_w: int, src_h: int,
                 conf: float = 0.35, iou: float = 0.40,
                 classes: Tuple[int, ...] = (0, 1, 2), max_det: int = 300,
                 core_mask: Optional[List[int]] = None):
        import hbm_runtime  # 延迟 import：无 BPU 的环境仍可 import 本模块做纯函数测试

        self._runtime = hbm_runtime.HB_HBMRuntime(model_path)
        name = self._runtime.model_names[0]
        self.model_name = name
        self.input_names = list(self._runtime.input_names[name])
        self.output_names = list(self._runtime.output_names[name])
        self.input_shapes = self._runtime.input_shapes[name]
        self.output_shapes = self._runtime.output_shapes[name]
        self.output_quants = self._runtime.output_quants[name]

        # NV12：inputs[0]=Y (1,H,W,1)，inputs[1]=UV (1,H/2,W/2,2)
        self.input_h = int(self.input_shapes[self.input_names[0]][1])
        self.input_w = int(self.input_shapes[self.input_names[0]][2])
        if self.input_w != self.input_h:
            raise ValueError(f"模型输入必须为方形画布，实际 {self.input_w}x{self.input_h}")
        self.src_w = src_w
        self.src_h = src_h
        self.lb = LetterboxParams(src_w, src_h, self.input_w)

        self.conf = conf
        self.iou = iou
        self.classes = list(classes)
        self.max_det = max_det
        if core_mask is not None:
            try:
                self._runtime.set_scheduling_params(
                    bpu_cores={self.model_name: core_mask})
            except Exception:  # noqa: BLE001 - 调度参数失败不应阻断推理
                pass

    def _dequant(self, tensor, quant_info) -> np.ndarray:
        """按 hbm_runtime 的 output_quants 反量化（int16 → float32）。"""
        if quant_info is None or getattr(quant_info, "quant_type", None) != 1:
            return np.asarray(tensor, dtype=np.float32)
        scale = quant_info.scale
        zero_point = quant_info.zero_point
        if np.ndim(scale) == 0 or np.size(scale) == 1:
            s = float(np.asarray(scale, dtype=np.float32).reshape(-1)[0])
            z = float(np.asarray(zero_point, dtype=np.float32).reshape(-1)[0])
            return (np.asarray(tensor, dtype=np.float32) - z) * s
        shape = [1] * np.ndim(tensor)
        shape[int(quant_info.axis)] = -1
        s = np.asarray(scale, dtype=np.float32).reshape(shape)
        z = np.asarray(zero_point, dtype=np.float32).reshape(shape)
        return (np.asarray(tensor, dtype=np.float32) - z) * s

    def detect(self, nv12: bytes) -> np.ndarray:
        """``nv12``：960×960 紧密打包 NV12 bytes → ``(N,6)`` 4K 原图坐标框。"""
        area = self.input_h * self.input_w
        if len(nv12) != area * 3 // 2:
            raise ValueError(f"NV12 长度 {len(nv12)} != 期望 {area * 3 // 2}")
        # 紧密打包：先 Y(area)，再 UV(area/2)。copy() 保证可写/连续。
        y = np.frombuffer(nv12, dtype=np.uint8, count=area).reshape(
            1, self.input_h, self.input_w, 1).copy()
        uv = np.frombuffer(nv12, dtype=np.uint8, count=area // 2,
                           offset=area).reshape(
            1, self.input_h // 2, self.input_w // 2, 2).copy()
        feed = {
            self.model_name: {
                self.input_names[0]: y,
                self.input_names[1]: uv,
            }
        }
        raw = self._runtime.run(feed)[self.model_name]
        return self._decode(raw)

    def _decode(self, outputs) -> np.ndarray:
        """single 单张量 ``[1, 4+nc, N]`` → ``(N,6)`` 4K 原图坐标框。

        模型内部已做 DFL、概率已 sigmoid，坐标单位是 960 输入像素，因此：
        **不做 DFL、不做 sigmoid、不乘 stride**，直接切片 → cxcywh 转 xyxy →
        过滤 → NMS → 反算回原图。
        """
        key = self.output_names[0]
        raw = self._dequant(outputs[key], self.output_quants[key])
        pred = np.asarray(raw, dtype=np.float32).reshape(raw.shape[1], -1).T  # (N, 4+nc)
        nc = pred.shape[1] - 4
        scores_all = pred[:, 4:4 + nc]
        if scores_all.size == 0:
            return np.zeros((0, 6), dtype=np.float32)
        max_scores = scores_all.max(axis=1)
        cls_ids = scores_all.argmax(axis=1)

        # 先用 conf 粗筛（18900 个 anchor 通常只剩几百个），再做 NMS
        keep = max_scores >= float(self.conf)
        if not np.any(keep):
            return np.zeros((0, 6), dtype=np.float32)
        boxes = pred[keep, :4]
        scores = max_scores[keep]
        ids = cls_ids[keep].astype(np.float32)

        cx, cy, bw, bh = boxes[:, 0], boxes[:, 1], boxes[:, 2], boxes[:, 3]
        xyxy = np.stack([cx - bw * 0.5, cy - bh * 0.5, cx + bw * 0.5, cy + bh * 0.5],
                        axis=1)
        # 退化框（宽高 <= 0）会让 ByteTrack IoU 出现 0/0=NaN，必须剔除
        ok = (xyxy[:, 2] > xyxy[:, 0]) & (xyxy[:, 3] > xyxy[:, 1]) & (bw > 0) & (bh > 0)
        if not np.any(ok):
            return np.zeros((0, 6), dtype=np.float32)
        xyxy, scores, ids = xyxy[ok], scores[ok], ids[ok]

        dets = np.hstack([xyxy, scores[:, None], ids[:, None]]).astype(np.float32)
        dets = _filter_and_nms(dets, conf=self.conf, iou=self.iou, agnostic=True,
                               classes=self.classes, max_det=self.max_det)
        if dets.size == 0:
            return dets

        # 960 输入坐标 → 4096×2160 原图坐标 + 裁到画面内
        out = dets.copy()
        out[:, [0, 2]] = self.lb.to_orig_x(out[:, [0, 2]])
        out[:, [1, 3]] = self.lb.to_orig_y(out[:, [1, 3]])
        out[:, [0, 2]] = np.clip(out[:, [0, 2]], 0, self.src_w)
        out[:, [1, 3]] = np.clip(out[:, [1, 3]], 0, self.src_h)
        # clip 后可能把 pad 带内的框压成 x2==x1 / y2==y1 的退化框，必须再剔
        # （否则下游 ByteTrack 的 IoU 出现 0/0=NaN，scipy 会抛错）
        if out.shape[0]:
            out = out[(out[:, 2] > out[:, 0]) & (out[:, 3] > out[:, 1])]
        return out

    def close(self) -> None:
        self._runtime = None
