"""数据关联用的距离矩阵与匈牙利求解。

从 ultralytics 8.3.0 ``ultralytics/trackers/utils/matching.py`` 剥离，
但**去掉了对 ultralytics 的依赖**：

原版 ``iou_distance`` 调用 ``ultralytics.utils.metrics.bbox_ioa``。那个文件
需要 torch 才能 import，板上没有 torch。这里把 ``bbox_ioa(iou=True)`` 的
实现原样抄下来（公式、``eps=1e-7``、``np.minimum/np.maximum + clip(0)``
全部一致），保证算出来的 IoU 矩阵逐位相同。

求解器
------
原版默认用 C++ 扩展 ``lap.lapjv``（``use_lap=True``）。这里默认也用 lap，
但 **lap 装不上时自动退回 scipy**，不再像原版那样试图 pip 安装。

注意：lap 和 scipy 两种求解器在代价矩阵存在并列最优时可能给出不同的匹配，
从而产生不同的 track_id。要做严格逐帧对比，两边必须用同一个求解器 ——
对比脚本会显式打印实际用的是哪个。
"""

import numpy as np
import scipy
from scipy.spatial.distance import cdist

# 求解器探测：一次导入，全局复用。
_LAP_AVAILABLE = False
_LAP_IMPORT_ERROR = None
try:  # pragma: no cover - 取决于环境
    import lap as _lap

    assert _lap.__version__  # 防止同名目录冒充包
    _LAP_AVAILABLE = True
except (ImportError, AssertionError, AttributeError) as exc:  # pragma: no cover
    _lap = None
    _LAP_IMPORT_ERROR = exc


def solver_name() -> str:
    """返回当前实际会使用的求解器名，给日志和对比脚本用。"""
    return "lap" if _LAP_AVAILABLE else "scipy"


def bbox_ioa(box1, box2, iou=False, eps=1e-7):
    """IoU 矩阵。box1 (n,4) / box2 (m,4)，均为 x1y1x2y2。

    与原 ``ultralytics.utils.metrics.bbox_ioa`` 逐行一致。
    """
    b1_x1, b1_y1, b1_x2, b1_y2 = box1.T
    b2_x1, b2_y1, b2_x2, b2_y2 = box2.T

    inter_area = (np.minimum(b1_x2[:, None], b2_x2) - np.maximum(b1_x1[:, None], b2_x1)).clip(0) * (
        np.minimum(b1_y2[:, None], b2_y2) - np.maximum(b1_y1[:, None], b2_y1)
    ).clip(0)

    area = (b2_x2 - b2_x1) * (b2_y2 - b2_y1)
    if iou:
        box1_area = (b1_x2 - b1_x1) * (b1_y2 - b1_y1)
        area = area + box1_area[:, None] - inter_area

    return inter_area / (area + eps)


def linear_assignment(cost_matrix: np.ndarray, thresh: float, use_lap: bool = True) -> tuple:
    """匈牙利匹配。返回 (matches, unmatched_a, unmatched_b)。"""
    if cost_matrix.size == 0:
        return np.empty((0, 2), dtype=int), tuple(range(cost_matrix.shape[0])), tuple(range(cost_matrix.shape[1]))

    if use_lap and _LAP_AVAILABLE:
        _, x, y = _lap.lapjv(cost_matrix, extend_cost=True, cost_limit=thresh)
        matches = [[ix, mx] for ix, mx in enumerate(x) if mx >= 0]
        unmatched_a = np.where(x < 0)[0]
        unmatched_b = np.where(y < 0)[0]
    else:
        x, y = scipy.optimize.linear_sum_assignment(cost_matrix)
        matches = np.asarray([[x[i], y[i]] for i in range(len(x)) if cost_matrix[x[i], y[i]] <= thresh])
        if len(matches) == 0:
            unmatched_a = list(np.arange(cost_matrix.shape[0]))
            unmatched_b = list(np.arange(cost_matrix.shape[1]))
        else:
            unmatched_a = list(set(np.arange(cost_matrix.shape[0])) - set(matches[:, 0]))
            unmatched_b = list(set(np.arange(cost_matrix.shape[1])) - set(matches[:, 1]))

    return matches, unmatched_a, unmatched_b


def iou_distance(atracks: list, btracks: list) -> np.ndarray:
    """轨迹与检测之间的 IoU 代价矩阵（1 - IoU）。"""
    if atracks and isinstance(atracks[0], np.ndarray) or btracks and isinstance(btracks[0], np.ndarray):
        atlbrs = atracks
        btlbrs = btracks
    else:
        atlbrs = [track.xywha if track.angle is not None else track.xyxy for track in atracks]
        btlbrs = [track.xywha if track.angle is not None else track.xyxy for track in btracks]

    ious = np.zeros((len(atlbrs), len(btlbrs)), dtype=np.float32)
    if len(atlbrs) and len(btlbrs):
        if len(atlbrs[0]) == 5 and len(btlbrs[0]) == 5:
            # 带角度的 OBB 情形走 probiou，本项目不会用到（angle 恒为 None）。
            raise NotImplementedError("本模块不支持带角度的 OBB 跟踪（项目只用水平框）")
        else:
            ious = bbox_ioa(
                np.ascontiguousarray(atlbrs, dtype=np.float32),
                np.ascontiguousarray(btlbrs, dtype=np.float32),
                iou=True,
            )
    return 1 - ious


def embedding_distance(tracks: list, detections: list, metric: str = "cosine") -> np.ndarray:
    """外观特征距离。ByteTrack 不用，保留接口。"""
    cost_matrix = np.zeros((len(tracks), len(detections)), dtype=np.float32)
    if cost_matrix.size == 0:
        return cost_matrix
    det_features = np.asarray([track.curr_feat for track in detections], dtype=np.float32)
    track_features = np.asarray([track.smooth_feat for track in tracks], dtype=np.float32)
    cost_matrix = np.maximum(0.0, cdist(track_features, det_features, metric))
    return cost_matrix


def fuse_score(cost_matrix: np.ndarray, detections: list) -> np.ndarray:
    """把检测置信度融进代价矩阵（fuse_score=True 时生效）。"""
    if cost_matrix.size == 0:
        return cost_matrix
    iou_sim = 1 - cost_matrix
    det_scores = np.array([det.score for det in detections])
    det_scores = np.expand_dims(det_scores, axis=0).repeat(cost_matrix.shape[0], axis=0)
    fuse_sim = iou_sim * det_scores
    return 1 - fuse_sim
