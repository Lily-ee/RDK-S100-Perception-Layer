"""组装 PerceptionFrame 并原子写 perception.json。

契约见 ``docs/architecture.md`` §3：detections 里 track_id/lane_id/observed_at 必填、
speed_mps/confidence 可空；downstream 每帧发**全部 8 个规范方向**，occupancy 拿不到填
null（不是 0、不是缺条目）。

时间戳（architecture §6）：
- ``detections[].observed_at`` = 视频处理时间（FrameMeta 的 80ms 槽量化值）。
- 顶层 ``observed_at`` = 组装时刻（``time.time()``，CLOCK_REALTIME）。
- ``downstream[].observed_at`` = 组装时刻（本阶段无下游测量，null 用组装时刻）。
"""
from __future__ import annotations

import os
import time
from typing import Optional, Sequence, Tuple

from .schema import (
    CANONICAL_LANE_IDS,
    DownstreamReport,
    PerceptionFrame,
    VehicleObservation,
    sort_detections,
)

# 一条检测：(track_id, lane_id, observed_at, speed_mps, confidence)
Detection = Tuple[int, str, float, Optional[float], Optional[float]]


def assemble(detections: Sequence[Detection]) -> PerceptionFrame:
    """组装一帧。

    detections 每条自带 observed_at（视频处理时间）；speed_mps 本阶段恒 None
    （config ``speed.enabled=false``）；downstream = 8 规范方向、occupancy=None。
    """
    top = time.time()
    obs = [
        VehicleObservation(track_id=tid, lane_id=lane, observed_at=obs_at,
                           speed_mps=speed, confidence=conf)
        for (tid, lane, obs_at, speed, conf) in detections
    ]
    downstream = [
        DownstreamReport(lane_id=lane, occupancy=None, observed_at=top)
        for lane in CANONICAL_LANE_IDS
    ]
    return PerceptionFrame(
        observed_at=top,
        detections=tuple(sort_detections(obs)),
        downstream=tuple(downstream),
    )


def atomic_write_json(frame: PerceptionFrame, path: str) -> bool:
    """原子写：先写同目录 ``.tmp`` 并 fsync，再 ``os.replace`` 覆盖目标。

    决策层每个控制周期读一次该文件；非原子写会读到写了一半的 JSON。缺 fsync
    可能「文件已改名但内容还在页缓存」，掉电留下空文件。
    """
    directory = os.path.dirname(os.path.abspath(path))
    if directory:
        os.makedirs(directory, exist_ok=True)
    tmp = path + ".tmp"
    try:
        with open(tmp, "w", encoding="utf-8") as fh:
            fh.write(frame.to_json())
            fh.flush()
            os.fsync(fh.fileno())
        os.replace(tmp, path)
        return True
    except OSError:
        return False
