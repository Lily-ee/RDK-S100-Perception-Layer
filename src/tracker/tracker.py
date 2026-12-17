"""ByteTrack 跟踪封装：每路一个独立实例 + 全局 track_id 命名空间偏移。

架构 §5：ByteTrack 每路独立实例；track_id 全局唯一用「路前缀」——
``global_track_id = local_track_id + (stream_index + 1) * 1e8``
（对齐 config/app.yaml ``tracker.global_offset=100000000``）。
"""
from __future__ import annotations

from typing import Dict, List

import numpy as np

from .bytetrack import BYTETracker, ByteTrackArgs

__all__ = ["ByteTrackTracker", "ByteTrackArgs"]


class ByteTrackTracker:
    """一个视频流（相机）的独立 ByteTrack 实例。"""

    def __init__(self, args: ByteTrackArgs, track_id_offset: int = 0):
        self._tracker = BYTETracker(args=args)
        self._offset = int(track_id_offset)

    def update(self, dets: np.ndarray) -> List[Dict[str, object]]:
        """喂入一帧检测，返回本帧已激活轨迹。

        dets：``(N, 6)`` float32 数组，列 ``[x1, y1, x2, y2, score, cls]``
        （4K 原图坐标）。空帧（``(0, 6)``）也推进 frame_id，保证遮挡超时按
        真实帧数计，而不是"有检测的帧数"计。

        返回：``list[dict]``，每个 ``{"track_id": int(全局), "xyxy": (x1,y1,x2,y2),
        "score": float, "cls": int}``。track_id 用 int 存储并加偏移，避免把
        (1e8 + 局部 id) 塞进 float32 丢失精度。
        """
        dets = np.asarray(dets, dtype=np.float32)
        if dets.ndim != 2 or (dets.shape[0] > 0 and dets.shape[1] != 6):
            raise ValueError(f"dets 必须是 (N,6)，实际 {dets.shape}")
        if dets.shape[0] == 0:
            boxes = np.zeros((0, 4), np.float32)
            scores = np.zeros((0,), np.float32)
            cls = np.zeros((0,), np.float32)
        else:
            boxes = dets[:, :4].astype(np.float32, copy=False)
            scores = dets[:, 4].astype(np.float32, copy=False)
            cls = dets[:, 5].astype(np.float32, copy=False)
        tracks = self._tracker.update(boxes, scores, cls)
        out: List[Dict[str, object]] = []
        for t in tracks:
            out.append({
                "track_id": int(t[4]) + self._offset,  # int + int，精确
                "xyxy": (float(t[0]), float(t[1]), float(t[2]), float(t[3])),
                "score": float(t[5]),
                "cls": int(t[6]),
            })
        return out

    def reset(self) -> None:
        """断流重连后调用：清空本实例轨迹，避免旧轨迹与新车硬匹配。

        注意：**不**调用 ``BYTETracker.reset()``——它会链式执行
        ``BaseTrack.reset_id()`` 把进程级全局计数器 ``BaseTrack._count`` 清零，
        导致单路 reset 污染其它路的 ID 分配、跨路 track_id 冲突（独立审查 review-tracker
        实测：单路 reset 后另一路新轨迹被 joint_stracks 静默丢弃）。这里只清本实例的
        轨迹列表与 frame_id，保留全局单调计数（id 有 offset 命名空间，无需归零）。
        """
        self._tracker.tracked_stracks = []
        self._tracker.lost_stracks = []
        self._tracker.removed_stracks = []
        self._tracker.frame_id = 0
        self._tracker.kalman_filter = self._tracker.get_kalmanfilter()
