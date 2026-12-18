"""Python 配置加载：解析 app.yaml + lanes.yaml（PyYAML）。

只解析推理/组装侧需要的字段；解码侧有独立的 C++ 解析
（src/decode/decode_config.cpp），两者读取同一份 app.yaml。
"""
from __future__ import annotations

from dataclasses import dataclass, field
from typing import Dict, List, Optional, Tuple

import yaml


class ConfigError(Exception):
    pass


@dataclass
class StreamConf:
    id: int
    name: str
    direction: str
    src: str
    width: int
    height: int


@dataclass
class Config:
    shm_name: str
    shm_slots: int
    model_path: str
    model_classes: List[int]
    score_thres: float
    nms_thres: float
    agnostic_nms: bool
    max_det: int
    track_high_thresh: float
    track_low_thresh: float
    new_track_thresh: float
    track_buffer: int
    match_thresh: float
    fuse_score: bool
    global_offset: int
    output_path: str
    rate_hz: Optional[float]
    heartbeat_empty: bool
    streams: List[StreamConf]
    # direction(north/east/south/west) -> [(lane_id, polygon), ...]
    lanes: Dict[str, List[Tuple[str, List[List[float]]]]]


def load_config(app_yaml: str = "config/app.yaml",
                lanes_yaml: str = "config/lanes.yaml") -> Config:
    with open(app_yaml, "r", encoding="utf-8") as f:
        app = yaml.safe_load(f) or {}
    with open(lanes_yaml, "r", encoding="utf-8") as f:
        lanes_doc = yaml.safe_load(f) or {}

    shm = app.get("shm") or {}
    model = app.get("model") or {}
    tracker = app.get("tracker") or {}
    output = app.get("output") or {}
    video = app.get("video") or {}

    streams: List[StreamConf] = []
    for s in video.get("streams") or []:
        if not isinstance(s, dict) or "id" not in s or "w" not in s or "h" not in s:
            raise ConfigError(f"video.streams 条目缺 id/w/h：{s!r}")
        streams.append(StreamConf(
            id=int(s["id"]),
            name=str(s.get("name", "")),
            direction=str(s.get("dir", "")),
            src=str(s.get("src", "")),
            width=int(s["w"]),
            height=int(s["h"]),
        ))

    lanes: Dict[str, List[Tuple[str, List[List[float]]]]] = {}
    for direction, d in (lanes_doc.get("lanes") or {}).items():
        entries: List[Tuple[str, List[List[float]]]] = []
        for lane_id, polygon in (d or {}).items():
            entries.append((str(lane_id), polygon))
        lanes[str(direction)] = entries

    rate_hz = output.get("rate_hz")
    rate_hz = float(rate_hz) if rate_hz is not None else None
    heartbeat_empty = bool(output.get("heartbeat_empty", True))

    return Config(
        shm_name=str(shm.get("name", "/zhenguan_visual_frames")),
        shm_slots=int(shm.get("slots_per_stream", 8)),
        model_path=str(model.get("path", "")),
        model_classes=[int(c) for c in (model.get("classes") or [0, 1, 2])],
        score_thres=float(model.get("score_thres", 0.35)),
        nms_thres=float(model.get("nms_thres", 0.40)),
        agnostic_nms=bool(model.get("agnostic_nms", True)),
        max_det=int(model.get("max_det", 300)),
        track_high_thresh=float(tracker.get("track_high_thresh", 0.35)),
        track_low_thresh=float(tracker.get("track_low_thresh", 0.1)),
        new_track_thresh=float(tracker.get("new_track_thresh", 0.4)),
        track_buffer=int(tracker.get("track_buffer", 100)),
        match_thresh=float(tracker.get("match_thresh", 0.85)),
        fuse_score=bool(tracker.get("fuse_score", True)),
        global_offset=int(tracker.get("global_offset", 100000000)),
        output_path=str(output.get("path", "/var/run/traffic-control/perception.json")),
        rate_hz=rate_hz,
        heartbeat_empty=heartbeat_empty,
        streams=streams,
        lanes=lanes,
    )
