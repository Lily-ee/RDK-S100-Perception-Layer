"""独立 ByteTrack：不依赖 ultralytics、不依赖 torch。

用于 RDK S100 板端（那里没有 ultralytics），也用于服务器上的等价性对比。

许可提醒
--------
``byte_tracker.py`` / ``basetrack.py`` / ``kalman_filter.py`` / ``matching.py``
均派生自 ultralytics（AGPL-3.0）。派生关系决定它们同样是 AGPL-3.0，
商用闭源分发前必须处理（换 MIT 实现或满足 AGPL 义务）。

用法
----
    from tracker.bytetrack import BYTETracker, ByteTrackArgs, solver_name

    args = ByteTrackArgs(**yaml_dict)          # 参数名同 bytetrack_traffic.yaml
    tracker = BYTETracker(args=args, frame_rate=30)
    out = tracker.update(xyxy_np, conf_np, cls_np)
    # out: (M, 8) = [x1, y1, x2, y2, track_id, score, cls, idx]
"""

from .basetrack import BaseTrack, TrackState
from .byte_tracker import ByteTrackArgs, BYTETracker, STrack
from .matching import solver_name

__all__ = ["BaseTrack", "TrackState", "STrack", "BYTETracker", "ByteTrackArgs", "solver_name"]
