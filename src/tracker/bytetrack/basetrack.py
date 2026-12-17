"""ByteTrack 轨迹基类。

从 ultralytics 8.3.0 ``ultralytics/trackers/basetrack.py`` 逐行剥离，
**算法逻辑未做任何改动**，只删掉注释、把 ``TrackState`` 换成 ``IntEnum``
（数值必须与原版一致：New=0 / Tracked=1 / Lost=2 / Removed=3）。

为什么自己维护一份
------------------
原实现藏在 ``ultralytics.trackers`` 里，而 ``import ultralytics.trackers``
会顺带拉起 ``ultralytics.__init__`` → ``models`` / ``nn`` / ``torch`` 全套
（实测导入后 ``sys.modules`` 里有 60+ 个 ultralytics 子模块和 torch 本体）。
RK3588 板子上没有 ultralytics 也没有 torch，所以跟踪器必须能独立运行。
"""

from collections import OrderedDict
from enum import IntEnum

import numpy as np


class TrackState(IntEnum):
    """轨迹状态。数值与 ultralytics 原版完全一致。"""

    New = 0
    Tracked = 1
    Lost = 2
    Removed = 3


class BaseTrack:
    """所有轨迹的基类。保留了原有属性，避免子类行为变化。"""

    # 全局 ID 计数器：整个进程内所有 BaseTrack 子类共享。
    # 多相机靠 track_id_offset 区分命名空间，不靠各自独立计数。
    _count = 0

    def __init__(self):
        self.track_id = 0
        self.is_activated = False
        self.state = TrackState.New
        self.history = OrderedDict()
        self.features = []
        self.curr_feature = None
        self.score = 0
        self.start_frame = 0
        self.frame_id = 0
        self.time_since_update = 0
        self.location = (np.inf, np.inf)

    @property
    def end_frame(self):
        """最近一次被更新的帧号。"""
        return self.frame_id

    @staticmethod
    def next_id():
        """分配下一个全局轨迹 ID（从 1 开始）。"""
        BaseTrack._count += 1
        return BaseTrack._count

    def activate(self, *args):
        raise NotImplementedError

    def predict(self):
        raise NotImplementedError

    def update(self, *args, **kwargs):
        raise NotImplementedError

    def mark_lost(self):
        self.state = TrackState.Lost

    def mark_removed(self):
        self.state = TrackState.Removed

    @staticmethod
    def reset_id():
        """清零全局 ID 计数器（断流重连时用）。"""
        BaseTrack._count = 0
