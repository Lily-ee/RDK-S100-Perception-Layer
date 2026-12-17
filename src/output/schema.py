"""数据契约（与决策层 `perception-interface.md` 逐字段对齐）。

设计原则
--------
1. 决策层只认 8 个规范 ``lane_id``；出现别的值一律在构造时就抛错
   （接口文档 §6.3：多出或改名会直接报 ``unknown lane_id``）。
2. ``to_dict()`` 默认只输出契约字段；``bbox`` / ``class_name`` 这类调试字段
   只在 ``extra_fields=True`` 时才出现，避免给决策层塞没约定的字段。
3. 测不到速度时填 ``None``（= 未知），**绝不用 0 冒充未知**
   （接口文档 §2.4 / §3 红线）。
"""

from __future__ import annotations

import json
import math
from dataclasses import dataclass
from typing import Any, Dict, Iterable, List, Optional, Sequence, Tuple

# ---------------------------------------------------------------------------
# 规范车道 ID：接口文档 §2.1，只有这 8 个，小写 + 下划线
# ---------------------------------------------------------------------------
CANONICAL_LANE_IDS: Tuple[str, ...] = (
    "north_through",
    "north_left",
    "east_through",
    "east_left",
    "south_through",
    "south_left",
    "west_through",
    "west_left",
)
CANONICAL_LANE_ID_SET = frozenset(CANONICAL_LANE_IDS)

CONTRACT_DETECTION_FIELDS: Tuple[str, ...] = (
    "track_id",
    "lane_id",
    "observed_at",
    "speed_mps",
    "confidence",
)
CONTRACT_DOWNSTREAM_FIELDS: Tuple[str, ...] = ("lane_id", "occupancy", "observed_at")
CONTRACT_FRAME_FIELDS: Tuple[str, ...] = ("observed_at", "detections", "downstream")


def check_lane_id(lane_id: Any) -> str:
    """校验规范 lane_id，非法值直接报错。"""
    if not isinstance(lane_id, str) or lane_id not in CANONICAL_LANE_ID_SET:
        raise ValueError(
            f"unknown lane_id: {lane_id!r}；决策层只认这 8 个规范 ID："
            + ", ".join(CANONICAL_LANE_IDS)
        )
    return lane_id


def _as_float(value: Any, what: str) -> float:
    if isinstance(value, bool) or not isinstance(value, (int, float)):
        try:
            value = float(value)
        except (TypeError, ValueError):
            raise ValueError(f"{what} 必须是数字，收到 {value!r}") from None
    value = float(value)
    if not math.isfinite(value):
        raise ValueError(f"{what} 必须是有限数，收到 {value!r}")
    return value


def _as_track_id(value: Any) -> int:
    if isinstance(value, bool) or not isinstance(value, int):
        raise ValueError(f"track_id 必须是整数（≥0），收到 {value!r}")
    if value < 0:
        raise ValueError(f"track_id 必须 ≥ 0，收到 {value!r}")
    return int(value)


# ---------------------------------------------------------------------------
# 契约 A：单车观测
# ---------------------------------------------------------------------------
@dataclass(frozen=True)
class VehicleObservation:
    """一辆车的一次观测（接口文档 §2）。

    必填：track_id / lane_id / observed_at
    选填：speed_mps（强烈建议提供）/ confidence（预留，决策层当前忽略）
    调试：bbox / class_name（默认不出现在 JSON 里）
    """

    track_id: int
    lane_id: str
    observed_at: float
    speed_mps: Optional[float] = None
    confidence: Optional[float] = None
    bbox: Optional[Tuple[float, float, float, float]] = None
    class_name: Optional[str] = None

    def __post_init__(self) -> None:
        object.__setattr__(self, "track_id", _as_track_id(self.track_id))
        object.__setattr__(self, "lane_id", check_lane_id(self.lane_id))
        object.__setattr__(self, "observed_at", _as_float(self.observed_at, "observed_at"))

        if self.speed_mps is not None:
            speed = _as_float(self.speed_mps, "speed_mps")
            if speed < 0:
                raise ValueError(f"speed_mps 必须 ≥ 0 或 null，收到 {self.speed_mps!r}")
            object.__setattr__(self, "speed_mps", speed)

        if self.confidence is not None:
            conf = _as_float(self.confidence, "confidence")
            if not 0.0 <= conf <= 1.0:
                raise ValueError(f"confidence 必须落在 [0,1] 或 null，收到 {self.confidence!r}")
            object.__setattr__(self, "confidence", conf)

        if self.bbox is not None:
            if len(self.bbox) != 4:
                raise ValueError("bbox 必须是 (x1, y1, x2, y2)")
            object.__setattr__(self, "bbox", tuple(float(v) for v in self.bbox))

    def to_dict(self, extra_fields: bool = False) -> Dict[str, Any]:
        out: Dict[str, Any] = {
            "track_id": self.track_id,
            "lane_id": self.lane_id,
            "observed_at": round(self.observed_at, 3),
            "speed_mps": None if self.speed_mps is None else round(self.speed_mps, 3),
            "confidence": None if self.confidence is None else round(self.confidence, 3),
        }
        if extra_fields:
            out["bbox"] = None if self.bbox is None else [round(v, 1) for v in self.bbox]
            out["class_name"] = self.class_name
        return out

    @classmethod
    def from_dict(cls, data: Dict[str, Any]) -> "VehicleObservation":
        return cls(
            track_id=data["track_id"],
            lane_id=data["lane_id"],
            observed_at=data["observed_at"],
            speed_mps=data.get("speed_mps"),
            confidence=data.get("confidence"),
            bbox=data.get("bbox"),
            class_name=data.get("class_name"),
        )


# ---------------------------------------------------------------------------
# 契约 B：下游占用
# ---------------------------------------------------------------------------
@dataclass(frozen=True)
class DownstreamReport:
    """下游路段占用（接口文档 §3）。

    ``occupancy=None`` 表示未知 —— 决策层会把未知按“拥堵”处理，
    这比误报 0（畅通）安全得多。
    """

    lane_id: str
    occupancy: Optional[float]
    observed_at: float

    def __post_init__(self) -> None:
        object.__setattr__(self, "lane_id", check_lane_id(self.lane_id))
        object.__setattr__(self, "observed_at", _as_float(self.observed_at, "observed_at"))
        if self.occupancy is not None:
            occ = _as_float(self.occupancy, "occupancy")
            if not 0.0 <= occ <= 1.0:
                raise ValueError(f"occupancy 必须落在 [0,1] 或 null，收到 {self.occupancy!r}")
            object.__setattr__(self, "occupancy", occ)

    def to_dict(self) -> Dict[str, Any]:
        return {
            "lane_id": self.lane_id,
            "occupancy": None if self.occupancy is None else round(self.occupancy, 4),
            "observed_at": round(self.observed_at, 3),
        }

    @classmethod
    def from_dict(cls, data: Dict[str, Any]) -> "DownstreamReport":
        return cls(
            lane_id=data["lane_id"],
            occupancy=data.get("occupancy"),
            observed_at=data["observed_at"],
        )


# ---------------------------------------------------------------------------
# 每帧打包
# ---------------------------------------------------------------------------
@dataclass(frozen=True)
class PerceptionFrame:
    """一个上报周期打包的一帧（接口文档 §4）。"""

    observed_at: float
    detections: Tuple[VehicleObservation, ...] = ()
    downstream: Tuple[DownstreamReport, ...] = ()

    def __post_init__(self) -> None:
        object.__setattr__(self, "observed_at", _as_float(self.observed_at, "observed_at"))
        object.__setattr__(self, "detections", tuple(self.detections))
        object.__setattr__(self, "downstream", tuple(self.downstream))

    # -- 序列化 ------------------------------------------------------------
    def to_dict(self, extra_fields: bool = False,
                detections_extra: Optional[bool] = None) -> Dict[str, Any]:
        """``detections_extra`` 为 None 时与 ``extra_fields`` 相同；
        单独给值只影响 detections 是否带 bbox/class_name
        （调试用 JSONL 走这条路，决策层读的 json 快照不受影响）。"""
        det_extra = extra_fields if detections_extra is None else bool(detections_extra)
        return {
            "observed_at": round(self.observed_at, 3),
            "detections": [d.to_dict(extra_fields=det_extra) for d in self.detections],
            "downstream": [d.to_dict() for d in self.downstream],
        }

    def to_json(self, extra_fields: bool = False,
                detections_extra: Optional[bool] = None) -> str:
        return json.dumps(
            self.to_dict(extra_fields=extra_fields, detections_extra=detections_extra),
            ensure_ascii=False,
            separators=(",", ":"),
        )

    @classmethod
    def from_dict(cls, data: Dict[str, Any]) -> "PerceptionFrame":
        return cls(
            observed_at=data["observed_at"],
            detections=tuple(VehicleObservation.from_dict(d) for d in data.get("detections") or ()),
            downstream=tuple(DownstreamReport.from_dict(d) for d in data.get("downstream") or ()),
        )

    @classmethod
    def from_json(cls, payload: str) -> "PerceptionFrame":
        return cls.from_dict(json.loads(payload))

    # -- 便捷查询 ----------------------------------------------------------
    def lane_counts(self) -> Dict[str, int]:
        counts: Dict[str, int] = {}
        for det in self.detections:
            counts[det.lane_id] = counts.get(det.lane_id, 0) + 1
        return counts

    @property
    def is_heartbeat_only(self) -> bool:
        """0 辆车的心跳帧（接口文档 §2.5 要求照发）。"""
        return not self.detections


def lane_counts_text(counts: Dict[str, int]) -> str:
    """把 ``{lane_id: n}`` 打成日志用的一行文本。"""
    if not counts:
        return "-"
    return " ".join(f"{k}:{v}" for k, v in sorted(counts.items()))


def sort_detections(observations: Iterable[VehicleObservation]) -> List[VehicleObservation]:
    """稳定排序：让同一帧的输出可复现（决策层 diff 友好）。"""
    return sorted(observations, key=lambda o: (o.track_id, o.lane_id))
