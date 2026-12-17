"""PYTHON ByteTrack —— 从 ultralytics 8.3.0 剥离的独立实现。

来源与许可
----------
``STrack`` / ``BYTETracker`` 主体逐行取自
``ultralytics/trackers/byte_tracker.py``（ultralytics YOLO, **AGPL-3.0**）。
本项目选用 ultralytics 系模型，本来就在 AGPL-3.0 约束下，**不引入新的许可风险**；
但把这段代码放进自己的仓库意味着**它同样是 AGPL-3.0 代码**，不能再闭源分发。
若要商用且不愿开源，必须换成 MIT 许可的实现（如 BoxMOT 中 lapx 版
的 ByteTrack，或自研）—— 这一条需要在商用前由项目负责人确认。

与原实现的差异（只有三处，全部不影响数值）
------------------------------------------
1. 依赖：原版 ``from ..utils import LOGGER`` / ``from ..utils.ops import xywh2ltwh``
   会拉起 ultralytics 顶层（连带 torch）。这里改为本模块内的纯 numpy 实现。
2. 入参：原版 ``update(results)`` 接收一个「有 ``.conf`` / ``.xywh`` / ``.cls``
   属性的对象」（ultralytics 的 ``Boxes``）。这里接受 **numpy 数组**，
   因为板上检测器直接产出 numpy，没必要再造一个 Boxes。
3. 出参：原版返回 ``(N, 7)`` 数组 ``[x1, y1, x2, y2, track_id, score, cls]``。
   这里**同样返回这个格式**（外加 ``idx`` 列），保证调用方代码可以直接比对。

算法本身（卡尔曼预测、两阶段关联、置信度融合、重复轨迹去除、
丢失轨迹回收）**一行都没有改**。
"""

import numpy as np

from .basetrack import BaseTrack, TrackState
from .kalman_filter import KalmanFilterXYAH
from . import matching

__all__ = ["STrack", "BYTETracker"]


def xywh2ltwh(x):
    """[cx, cy, w, h] → [x1, y1, w, h]。与原 ``ultralytics.utils.ops.xywh2ltwh`` 一致。"""
    y = np.copy(x)
    y[..., 0] = x[..., 0] - x[..., 2] / 2
    y[..., 1] = x[..., 1] - x[..., 3] / 2
    return y


class STrack(BaseTrack):
    """单条轨迹：维护 tlwh 与 8 维卡尔曼状态。"""

    shared_kalman = KalmanFilterXYAH()

    def __init__(self, xywh, score, cls):
        """xywh 为 [cx, cy, w, h, idx]（长度 5）；本项目不支持带角度的 OBB（长度 6）。"""
        super().__init__()
        assert len(xywh) in {5, 6}, f"expected 5 or 6 values but got {len(xywh)}"
        self._tlwh = np.asarray(xywh2ltwh(xywh[:4]), dtype=np.float32)
        self.kalman_filter = None
        self.mean, self.covariance = None, None
        self.is_activated = False

        self.score = score
        self.tracklet_len = 0
        self.cls = cls
        self.idx = xywh[-1]
        self.angle = xywh[4] if len(xywh) == 6 else None

    def predict(self):
        mean_state = self.mean.copy()
        if self.state != TrackState.Tracked:
            mean_state[7] = 0
        self.mean, self.covariance = self.kalman_filter.predict(mean_state, self.covariance)

    @staticmethod
    def multi_predict(stracks):
        if len(stracks) <= 0:
            return
        multi_mean = np.asarray([st.mean.copy() for st in stracks])
        multi_covariance = np.asarray([st.covariance for st in stracks])
        for i, st in enumerate(stracks):
            if st.state != TrackState.Tracked:
                multi_mean[i][7] = 0
        multi_mean, multi_covariance = STrack.shared_kalman.multi_predict(multi_mean, multi_covariance)
        for i, (mean, cov) in enumerate(zip(multi_mean, multi_covariance)):
            stracks[i].mean = mean
            stracks[i].covariance = cov

    @staticmethod
    def multi_gmc(stracks, H=np.eye(2, 3)):
        """全局运动补偿（BoT-SORT 用）。ByteTrack 不启用，保留以保持接口完整。"""
        if len(stracks) > 0:
            multi_mean = np.asarray([st.mean.copy() for st in stracks])
            multi_covariance = np.asarray([st.covariance for st in stracks])

            R = H[:2, :2]
            R8x8 = np.kron(np.eye(4, dtype=float), R)
            t = H[:2, 2]

            for i, (mean, cov) in enumerate(zip(multi_mean, multi_covariance)):
                mean = R8x8.dot(mean)
                mean[:2] += t
                cov = R8x8.dot(cov).dot(R8x8.transpose())

                stracks[i].mean = mean
                stracks[i].covariance = cov

    def activate(self, kalman_filter, frame_id):
        self.kalman_filter = kalman_filter
        self.track_id = self.next_id()
        self.mean, self.covariance = self.kalman_filter.initiate(self.convert_coords(self._tlwh))

        self.tracklet_len = 0
        self.state = TrackState.Tracked
        if frame_id == 1:
            self.is_activated = True
        self.frame_id = frame_id
        self.start_frame = frame_id

    def re_activate(self, new_track, frame_id, new_id=False):
        self.mean, self.covariance = self.kalman_filter.update(
            self.mean, self.covariance, self.convert_coords(new_track.tlwh)
        )
        self.tracklet_len = 0
        self.state = TrackState.Tracked
        self.is_activated = True
        self.frame_id = frame_id
        if new_id:
            self.track_id = self.next_id()
        self.score = new_track.score
        self.cls = new_track.cls
        self.angle = new_track.angle
        self.idx = new_track.idx

    def update(self, new_track, frame_id):
        self.frame_id = frame_id
        self.tracklet_len += 1

        new_tlwh = new_track.tlwh
        self.mean, self.covariance = self.kalman_filter.update(
            self.mean, self.covariance, self.convert_coords(new_tlwh)
        )
        self.state = TrackState.Tracked
        self.is_activated = True

        self.score = new_track.score
        self.cls = new_track.cls
        self.angle = new_track.angle
        self.idx = new_track.idx

    def convert_coords(self, tlwh):
        return self.tlwh_to_xyah(tlwh)

    @property
    def tlwh(self):
        if self.mean is None:
            return self._tlwh.copy()
        ret = self.mean[:4].copy()
        ret[2] *= ret[3]
        ret[:2] -= ret[2:] / 2
        return ret

    @property
    def xyxy(self):
        ret = self.tlwh.copy()
        ret[2:] += ret[:2]
        return ret

    @staticmethod
    def tlwh_to_xyah(tlwh):
        ret = np.asarray(tlwh).copy()
        ret[:2] += ret[2:] / 2
        ret[2] /= ret[3]
        return ret

    @property
    def xywh(self):
        ret = np.asarray(self.tlwh).copy()
        ret[:2] += ret[2:] / 2
        return ret

    @property
    def xywha(self):
        if self.angle is None:
            # 原版这里会 LOGGER.warning，本项目 heading 未实现，静默退化为 xywh。
            return self.xywh
        return np.concatenate([self.xywh, self.angle[None]])

    @property
    def result(self):
        coords = self.xyxy if self.angle is None else self.xywha
        return coords.tolist() + [self.track_id, self.score, self.cls, self.idx]

    def __repr__(self):
        return f"OT_{self.track_id}_({self.start_frame}-{self.end_frame})"


class ByteTrackArgs:
    """替代 ultralytics 的 ``IterableSimpleNamespace``，只保存用到的 6 个参数。

    字段名与 ``configs/bytetrack_traffic.yaml`` 完全一致，直接 ``**yaml_dict`` 构造。
    """

    __slots__ = (
        "tracker_type",
        "track_high_thresh",
        "track_low_thresh",
        "new_track_thresh",
        "track_buffer",
        "match_thresh",
        "fuse_score",
        "gmc_method",
        "proximity_thresh",
        "appearance_thresh",
        "with_reid",
    )

    def __init__(
        self,
        track_high_thresh=0.5,
        track_low_thresh=0.1,
        new_track_thresh=0.6,
        track_buffer=30,
        match_thresh=0.8,
        fuse_score=True,
        tracker_type="bytetrack",
        **ignored,
    ):
        self.tracker_type = tracker_type
        self.track_high_thresh = float(track_high_thresh)
        self.track_low_thresh = float(track_low_thresh)
        self.new_track_thresh = float(new_track_thresh)
        self.track_buffer = int(track_buffer)
        self.match_thresh = float(match_thresh)
        self.fuse_score = bool(fuse_score)
        # 以下字段 ByteTrack 不读，只是为了让同一份 yaml 也能喂给 BoT-SORT 时不出错。
        self.gmc_method = ignored.get("gmc_method", "sparseOptFlow")
        self.proximity_thresh = float(ignored.get("proximity_thresh", 0.5))
        self.appearance_thresh = float(ignored.get("appearance_thresh", 0.25))
        self.with_reid = bool(ignored.get("with_reid", False))


class BYTETracker:
    """ByteTrack 主类。

    与原版的唯一接口差异：``update()`` 接收 numpy 数组而不是 ``Boxes`` 对象。
    """

    def __init__(self, args, frame_rate=30):
        self.tracked_stracks = []
        self.lost_stracks = []
        self.removed_stracks = []

        self.frame_id = 0
        self.args = args
        # 注意：原版公式就是 frame_rate / 30.0，不是「秒 × fps」。
        # 调用方传 frame_rate=30 时 max_time_lost 恒等于 track_buffer。
        self.max_time_lost = int(frame_rate / 30.0 * args.track_buffer)
        self.kalman_filter = self.get_kalmanfilter()
        self.reset_id()

    def update(self, bboxes_xyxy, scores, classes, img=None):
        """喂入一帧检测结果，返回已激活轨迹。

        参数
        ----
        bboxes_xyxy : (N, 4) float 数组，x1y1x2y2 像素坐标
        scores      : (N,) float 数组
        classes     : (N,) int 数组
        img         : 只为保持与原版签名兼容，ByteTrack 不用（GMC 是 BoT-SORT 的事）

        返回
        ----
        (M, 8) float32 数组，列 = [x1, y1, x2, y2, track_id, score, cls, idx]
        track_id 浮点存储（与原版一致），调用方取 int()。
        """
        self.frame_id += 1
        activated_stracks = []
        refind_stracks = []
        lost_stracks = []
        removed_stracks = []

        scores = np.asarray(scores, dtype=np.float32).reshape(-1)
        bboxes = np.asarray(bboxes_xyxy, dtype=np.float32).reshape(-1, 4)
        cls = np.asarray(classes).reshape(-1)

        # xyxy → xywh，再拼上序号列（原版从 results.xywh 取，这里自己算）
        # 注意：原版 results.xywh 来自 ultralytics 的 ``ops.xyxy2xywh``，公式是
        #     cx = (x1 + x2) / 2     而不是 x1 + (x2 - x1) / 2
        #     cy = (y1 + y2) / 2
        #     w  = x2 - x1           h = y2 - y1
        # 两种写法数学等价，但 float32 下舍入不同（实测 530.1667 vs 530.1666）。
        # 第一帧的卡尔曼初始状态就差了 1 ulp，后续每帧都会放大，最后导致框和 ID
        # 全都对不上。所以这里**必须照抄原公式**，不能"简化"。
        w = bboxes[:, 2] - bboxes[:, 0]
        h = bboxes[:, 3] - bboxes[:, 1]
        cx = (bboxes[:, 0] + bboxes[:, 2]) / 2
        cy = (bboxes[:, 1] + bboxes[:, 3]) / 2
        xywh = np.stack([cx, cy, w, h], axis=1).astype(np.float32)
        bboxes = np.concatenate([xywh, np.arange(len(xywh)).reshape(-1, 1)], axis=-1)
        cls = cls.astype(np.float32)

        remain_inds = scores >= self.args.track_high_thresh
        inds_low = scores > self.args.track_low_thresh
        inds_high = scores < self.args.track_high_thresh

        inds_second = inds_low & inds_high
        dets_second = bboxes[inds_second]
        dets = bboxes[remain_inds]
        scores_keep = scores[remain_inds]
        scores_second = scores[inds_second]
        cls_keep = cls[remain_inds]
        cls_second = cls[inds_second]

        detections = self.init_track(dets, scores_keep, cls_keep, img)
        unconfirmed = []
        tracked_stracks = []
        for track in self.tracked_stracks:
            if not track.is_activated:
                unconfirmed.append(track)
            else:
                tracked_stracks.append(track)

        # 第一次关联：高分框
        strack_pool = self.joint_stracks(tracked_stracks, self.lost_stracks)
        self.multi_predict(strack_pool)
        if hasattr(self, "gmc") and img is not None:
            warp = self.gmc.apply(img, dets)
            STrack.multi_gmc(strack_pool, warp)
            STrack.multi_gmc(unconfirmed, warp)

        dists = self.get_dists(strack_pool, detections)
        matches, u_track, u_detection = matching.linear_assignment(dists, thresh=self.args.match_thresh)

        for itracked, idet in matches:
            track = strack_pool[itracked]
            det = detections[idet]
            if track.state == TrackState.Tracked:
                track.update(det, self.frame_id)
                activated_stracks.append(track)
            else:
                track.re_activate(det, self.frame_id, new_id=False)
                refind_stracks.append(track)

        # 第二次关联：低分框
        detections_second = self.init_track(dets_second, scores_second, cls_second, img)
        r_tracked_stracks = [strack_pool[i] for i in u_track if strack_pool[i].state == TrackState.Tracked]
        dists = matching.iou_distance(r_tracked_stracks, detections_second)
        matches, u_track, u_detection_second = matching.linear_assignment(dists, thresh=0.5)
        for itracked, idet in matches:
            track = r_tracked_stracks[itracked]
            det = detections_second[idet]
            if track.state == TrackState.Tracked:
                track.update(det, self.frame_id)
                activated_stracks.append(track)
            else:
                track.re_activate(det, self.frame_id, new_id=False)
                refind_stracks.append(track)

        for it in u_track:
            track = r_tracked_stracks[it]
            if track.state != TrackState.Lost:
                track.mark_lost()
                lost_stracks.append(track)

        # 未确认轨迹（通常只有起始一帧）
        detections = [detections[i] for i in u_detection]
        dists = self.get_dists(unconfirmed, detections)
        matches, u_unconfirmed, u_detection = matching.linear_assignment(dists, thresh=0.7)
        for itracked, idet in matches:
            unconfirmed[itracked].update(detections[idet], self.frame_id)
            activated_stracks.append(unconfirmed[itracked])
        for it in u_unconfirmed:
            track = unconfirmed[it]
            track.mark_removed()
            removed_stracks.append(track)

        # 新建轨迹
        for inew in u_detection:
            track = detections[inew]
            if track.score < self.args.new_track_thresh:
                continue
            track.activate(self.kalman_filter, self.frame_id)
            activated_stracks.append(track)

        # 回收超时的丢失轨迹
        for track in self.lost_stracks:
            if self.frame_id - track.end_frame > self.max_time_lost:
                track.mark_removed()
                removed_stracks.append(track)

        self.tracked_stracks = [t for t in self.tracked_stracks if t.state == TrackState.Tracked]
        self.tracked_stracks = self.joint_stracks(self.tracked_stracks, activated_stracks)
        self.tracked_stracks = self.joint_stracks(self.tracked_stracks, refind_stracks)
        self.lost_stracks = self.sub_stracks(self.lost_stracks, self.tracked_stracks)
        self.lost_stracks.extend(lost_stracks)
        self.lost_stracks = self.sub_stracks(self.lost_stracks, self.removed_stracks)
        self.tracked_stracks, self.lost_stracks = self.remove_duplicate_stracks(self.tracked_stracks, self.lost_stracks)
        self.removed_stracks.extend(removed_stracks)
        if len(self.removed_stracks) > 1000:
            self.removed_stracks = self.removed_stracks[-999:]

        return np.asarray([x.result for x in self.tracked_stracks if x.is_activated], dtype=np.float32)

    def get_kalmanfilter(self):
        return KalmanFilterXYAH()

    def init_track(self, dets, scores, cls, img=None):
        return [STrack(xyxy, s, c) for (xyxy, s, c) in zip(dets, scores, cls)] if len(dets) else []

    def get_dists(self, tracks, detections):
        dists = matching.iou_distance(tracks, detections)
        if self.args.fuse_score:
            dists = matching.fuse_score(dists, detections)
        return dists

    def multi_predict(self, tracks):
        STrack.multi_predict(tracks)

    @staticmethod
    def reset_id():
        STrack.reset_id()

    def reset(self):
        self.tracked_stracks = []
        self.lost_stracks = []
        self.removed_stracks = []
        self.frame_id = 0
        self.kalman_filter = self.get_kalmanfilter()
        self.reset_id()

    @staticmethod
    def joint_stracks(tlista, tlistb):
        exists = {}
        res = []
        for t in tlista:
            exists[t.track_id] = 1
            res.append(t)
        for t in tlistb:
            tid = t.track_id
            if not exists.get(tid, 0):
                exists[tid] = 1
                res.append(t)
        return res

    @staticmethod
    def sub_stracks(tlista, tlistb):
        track_ids_b = {t.track_id for t in tlistb}
        return [t for t in tlista if t.track_id not in track_ids_b]

    @staticmethod
    def remove_duplicate_stracks(stracksa, stracksb):
        pdist = matching.iou_distance(stracksa, stracksb)
        pairs = np.where(pdist < 0.15)
        dupa, dupb = [], []
        for p, q in zip(*pairs):
            timep = stracksa[p].frame_id - stracksa[p].start_frame
            timeq = stracksb[q].frame_id - stracksb[q].start_frame
            if timep > timeq:
                dupb.append(q)
            else:
                dupa.append(p)
        resa = [t for i, t in enumerate(stracksa) if i not in dupa]
        resb = [t for i, t in enumerate(stracksb) if i not in dupb]
        return resa, resb
