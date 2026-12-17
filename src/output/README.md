# 输出（src/output）

决策层契约的组装与落盘：schema 校验（8 lane_id、observed_at、occupancy null）、
车道映射、PerceptionFrame 组装、原子写 `perception.json`。

## 文件

- `schema.py`：`VehicleObservation` / `DownstreamReport` / `PerceptionFrame`
  （逐字复用参考实现，与接口契约逐字段对齐；8 规范 lane_id 校验、`occupancy`
  null 语义、`observed_at` 有限性校验）。
- `lane_map.py`：`LaneMap`（`cv2.pointPolygonTest` 点内判）+ `anchor_point`
  （框底边中点锚点），ROI 在 4096×2160 原图系。
- `assemble.py`：`assemble()`（组装 PerceptionFrame，顶层 observed_at=组装时刻，
  downstream=8 方向 null）+ `atomic_write_json()`（tmp+fsync+os.replace 原子写）。

## 时间戳语义（architecture §6）

| 字段 | 值 |
|------|----|
| `detections[].observed_at` | 视频处理时间（FrameMeta 80ms 槽量化值） |
| 顶层 `observed_at` | 组装时刻（`time.time()`，CLOCK_REALTIME） |
| `downstream[].observed_at` | 组装时刻（本阶段无下游测量） |

## 实测结论（2026-12-17，板端）

- 车道点内判（每相机独立 LaneMap）：north/east/south/west 各相机 2 条车道点内判正确、多边形外返回 None。
- 组装：2 条检测 + 8 条下游方向（occupancy 全 null），顶层 `observed_at≈now`，`detection.observed_at ≤ 顶层`。
- 原子写：tmp + fsync + os.replace 成功，JSON 字段精确为契约字段（检测 5 字段、下游 3 字段）。

## 重要设计说明

- **每个相机一个独立 LaneMap**（各自 4096×2160 图像坐标系），不能把 4 个相机的
  8 条车道混进一个 LaneMap——不同相机 ROI 在各自图像里位置会重叠，混用会误判。
