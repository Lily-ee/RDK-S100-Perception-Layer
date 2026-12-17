"""车道映射：4K 像素点 → 规范 lane_id（cv2.pointPolygonTest 点内判）。

**每个相机（视频流）一个独立的 LaneMap**，只含该相机视角下的车道（如 north 相机
的 ``north_through``/``north_left``）。不同相机的 ROI 在各自的 4096×2160 图像坐标
系里，**不能混进同一个 LaneMap**——不同相机 ROI 在各自动图像里位置会重叠，混用会
把某相机图像里的点误判给另一相机的车道。
"""
from __future__ import annotations

from typing import List, Optional, Sequence, Tuple

import cv2
import numpy as np

Point = Tuple[float, float]


def anchor_point(xyxy: Sequence[float], mode: str = "bottom_center") -> Point:
    """取用于车道归属的锚点。``bottom_center`` = 框底边中点（更贴近车辆与路面
    的接触点，透视画面里比几何中心更贴合真实车道），默认用它。"""
    x1, y1, x2, y2 = (float(v) for v in xyxy)
    cx = (x1 + x2) / 2.0
    if mode == "center":
        return (cx, (y1 + y2) / 2.0)
    return (cx, y2)


class LaneMap:
    """一套「像素点 → 规范 lane_id」的映射（ROI 为 4K 像素多边形）。

    lanes: ``[(lane_id, [[x, y], ...]), ...]``，多边形坐标在 4096×2160 原图系。
    """

    def __init__(self, lanes: Sequence[Tuple[str, Sequence[Sequence[float]]]]):
        self._entries: List[Tuple[str, np.ndarray]] = []
        for lane_id, polygon in lanes:
            contour = np.array(polygon, dtype=np.int32).reshape(-1, 1, 2)
            self._entries.append((lane_id, contour))

    def lane_ids(self) -> List[str]:
        return [lane_id for lane_id, _ in self._entries]

    def assign(self, x: float, y: float) -> Optional[str]:
        """返回命中的规范 lane_id；都不命中返回 None（调用方决定丢弃还是沿用上次）。"""
        point = (float(x), float(y))
        for lane_id, contour in self._entries:
            if cv2.pointPolygonTest(contour, point, False) >= 0:
                return lane_id
        return None
