# 跟踪（src/tracker）

ByteTrack 多目标跟踪，每路（相机）一个独立实例，track_id 全局唯一。

## 文件

- `bytetrack/`：ByteTrack 核心（`basetrack` / `byte_tracker` / `kalman_filter` /
  `matching`），派生自 ultralytics（**AGPL-3.0**），纯 numpy + scipy（lap 可选）。
  逐字复制自参考实现 `zhengyuan_perception/perc_s100/perception/bytetrack/`。
- `tracker.py`：`ByteTrackTracker` 封装——每路独立实例 + 全局 track_id 偏移：
  `global = local + (stream_index + 1) * 1e8`（`track_id` 用 int 存，避免 float32
  精度丢失）。

## 用法

```python
from tracker.tracker import ByteTrackTracker
from tracker.bytetrack import ByteTrackArgs

args = ByteTrackArgs(track_high_thresh=0.35, track_low_thresh=0.1,
                     new_track_thresh=0.4, track_buffer=100, match_thresh=0.85,
                     fuse_score=True)
trk = ByteTrackTracker(args, track_id_offset=100000000)
tracks = trk.update(dets)  # dets (N,6) [x1,y1,x2,y2,score,cls]（4K 坐标）
# tracks: [{"track_id": int, "xyxy": (x1,y1,x2,y2), "score": float, "cls": int}]
```

## 许可

- `bytetrack/` 派生自 ultralytics（**AGPL-3.0**），商用闭源分发前需处理（换 MIT
  实现或满足 AGPL 义务），见 `bytetrack/byte_tracker.py` 头注释。

## 实测结论（2026-12-17，板端）

- 单路 20 帧 ID 稳定：同一辆车连续 20 帧 `track_id` 不变（合成检测，4K 坐标）。
- 遮挡 3 帧（`track_buffer=100` 内）ID 保持。
- 4 路各一辆车：track_id 分别为 `100000001 / 200000002 / 300000003 / 400000004`，
  全局无冲突、各落在自己命名空间段（offset = `(stream_index+1)*1e8`）。
- 依赖：numpy + scipy（板端 scipy 1.15.3；lap 可选，缺失时自动回退 scipy）。
