#!/usr/bin/env python3
"""感知层流水线入口：解码帧 → 检测 → 跟踪 → 车道 → 组装 → 原子写 perception.json。

串行基线（architecture §5）：单推理线程循环 4 路；每路独立 ByteTrack 实例 + 独立
LaneMap（各自 4096×2160 图像坐标系）。解码侧（C++ vdec）写共享内存，本进程读帧。

用法（项目根目录）：
    python3 src/main.py [--config config/app.yaml] [--lanes config/lanes.yaml]
                        [--max-frames N] [--idle-exit-s S] [--output PATH]
"""
from __future__ import annotations

import argparse
import os
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))  # 使 src/ 可 import

from common.config import load_config  # noqa: E402
from common.frame_shm import FrameShmReader  # noqa: E402
from inference.yolo11_bpu import Yolo11BpuDetector  # noqa: E402
from output.assemble import assemble, atomic_write_json  # noqa: E402
from output.lane_map import LaneMap, anchor_point  # noqa: E402
from tracker.bytetrack import ByteTrackArgs  # noqa: E402
from tracker.tracker import ByteTrackTracker  # noqa: E402


def main(argv=None) -> int:
    p = argparse.ArgumentParser(description="感知层流水线")
    p.add_argument("--config", default="config/app.yaml")
    p.add_argument("--lanes", default="config/lanes.yaml")
    p.add_argument("--max-frames", type=int, default=0,
                   help="累计处理帧数上限（0=不限）")
    p.add_argument("--idle-exit-s", type=float, default=2.0,
                   help="连续无新帧超过此秒数则退出")
    p.add_argument("--output", default=None,
                   help="覆盖 config 的 output.path（测试/现场调试用）")
    args = p.parse_args(argv)

    cfg = load_config(args.config, args.lanes)
    if args.output:
        cfg.output_path = args.output
    if not cfg.streams:
        print("no streams in config", file=sys.stderr)
        return 1
    if not cfg.model_path:
        print("model.path 未配置", file=sys.stderr)
        return 1

    # 当前 4 路同分辨率（4096×2160），检测器一套；若未来分辨率不同需按路分检测器。
    src_w, src_h = cfg.streams[0].width, cfg.streams[0].height

    detector = Yolo11BpuDetector(
        cfg.model_path, src_w, src_h,
        conf=cfg.score_thres, iou=cfg.nms_thres,
        classes=tuple(cfg.model_classes), max_det=cfg.max_det,
    )

    track_args = ByteTrackArgs(
        track_high_thresh=cfg.track_high_thresh,
        track_low_thresh=cfg.track_low_thresh,
        new_track_thresh=cfg.new_track_thresh,
        track_buffer=cfg.track_buffer,
        match_thresh=cfg.match_thresh,
        fuse_score=cfg.fuse_score,
    )
    n = len(cfg.streams)
    trackers = [ByteTrackTracker(track_args, track_id_offset=(i + 1) * cfg.global_offset)
                for i in range(n)]
    lane_maps = [LaneMap(cfg.lanes.get(s.direction, [])) for s in cfg.streams]

    reader = FrameShmReader(cfg.shm_name)
    reader.open(wait_s=1.0)  # main 先起时等待 shm 出现；超 1 秒报错

    last_seq = [-1] * n
    processed = 0
    frames_emitted = 0
    total_detections = 0
    last_emit = 0.0
    min_interval = (1.0 / cfg.rate_hz) if cfg.rate_hz else 0.0
    idle_since = time.time()
    try:
        while True:
            detections = []
            any_new = False
            for i in range(n):
                for meta, nv12 in reader.read_since(i, last_seq[i]):
                    any_new = True
                    last_seq[i] = meta["seq"]
                    dets = detector.detect(nv12)
                    tracks = trackers[i].update(dets)
                    for t in tracks:
                        ax, ay = anchor_point(t["xyxy"])
                        lane = lane_maps[i].assign(ax, ay)
                        if lane is None:
                            continue
                        detections.append(
                            (t["track_id"], lane, meta["observed_at"], None, t["score"])
                        )
                    processed += 1
                    if args.max_frames > 0 and processed >= args.max_frames:
                        break
                if args.max_frames > 0 and processed >= args.max_frames:
                    break

            # 仅在有新区帧时组装+写；空闲轮询不写空帧（否则以 ~50Hz 覆盖上一真实帧）。
            if any_new:
                now = time.time()
                if now - last_emit >= min_interval:
                    frame = assemble(detections)
                    total_detections += len(frame.detections)
                    if frame.detections or cfg.heartbeat_empty:
                        if not atomic_write_json(frame, cfg.output_path):
                            print("atomic write failed: %s" % cfg.output_path,
                                  file=sys.stderr)
                        else:
                            frames_emitted += 1
                        last_emit = now

            if args.max_frames > 0 and processed >= args.max_frames:
                break
            if not any_new:
                if time.time() - idle_since > args.idle_exit_s:
                    break
            else:
                idle_since = time.time()
            time.sleep(0.02)
    finally:
        reader.close()
        detector.close()

    print("processed=%d frames, emitted=%d, detections=%d, wrote %s" % (
        processed, frames_emitted, total_detections, cfg.output_path))
    return 0


if __name__ == "__main__":
    sys.exit(main())
