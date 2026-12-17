"""共享内存读端（Python）：解码侧(C++) → 推理侧(Python) 的取帧桥。

与 src/common/frame_shm.h 的字节布局严格一致。不依赖 numpy（返回 bytes），
调用方可自行 wrap 成 numpy。POSIX 共享内存对象通过 /dev/shm/<name> 访问。

内存序说明：写端用 release 屏障发布；本读端为纯 Python，seqlock/数据均为普通
读、无显式 acquire 屏障。aarch64 弱内存序下理论上存在「数据读被重排到 seqlock
读之前」的极小概率，靠 seqlock 双读 + seq 校验 + 重试缓解；若实测出现撕裂读，
需换成带 acquire 语义的读实现（如 C 扩展）。
"""
from __future__ import annotations

import mmap
import os
import struct

MAGIC = b"ZYVFRAME"
VERSION = 1

_HEADER = struct.Struct("<8s7Q")       # ShmHeader = 64 字节
_SLOT_HEAD = struct.Struct("<Q3Q2d")   # seqlock(8) + ShmFrameMeta(40) = 48 字节


class FrameShmError(Exception):
    pass


class FrameShmReader:
    """只读地映射共享内存，并按 seqlock 协议读取每路最新完整帧。"""

    def __init__(self, name: str):
        if not name.startswith("/"):
            raise FrameShmError("shm name must start with '/'")
        self.name = name
        self._mm = None
        self.num_streams = 0
        self.slots_per_stream = 0
        self.frame_w = 0
        self.frame_h = 0
        self.frame_bytes = 0
        self.slot_stride = 0
        self.total_bytes = 0

    def __enter__(self):
        self.open()
        return self

    def __exit__(self, *exc):
        self.close()

    def open(self) -> None:
        path = "/dev/shm/" + self.name.lstrip("/")
        fd = os.open(path, os.O_RDONLY)
        try:
            st = os.fstat(fd)
            self._mm = mmap.mmap(fd, st.st_size, access=mmap.ACCESS_READ)
        finally:
            os.close(fd)

        magic, version, num_streams, slots, fw, fh, fb, total = _HEADER.unpack_from(
            self._mm, 0
        )
        if magic != MAGIC or version != VERSION:
            raise FrameShmError(f"bad shm header: magic={magic!r} version={version}")
        self.num_streams = num_streams
        self.slots_per_stream = slots
        self.frame_w = fw
        self.frame_h = fh
        self.frame_bytes = fb
        self.slot_stride = 48 + fb
        self.total_bytes = total

    def close(self) -> None:
        if self._mm is not None:
            self._mm.close()
            self._mm = None

    def _slot_offset(self, stream_id: int, slot: int) -> int:
        return 64 + (stream_id * self.slots_per_stream + slot) * self.slot_stride

    def _seqlock(self, stream_id: int, slot: int) -> int:
        return struct.unpack_from("<Q", self._mm, self._slot_offset(stream_id, slot))[0]

    def _read_slot_stable(self, stream_id: int, slot: int):
        """读某槽的 meta（seqlock 双读校验）；不稳定返回 None。"""
        for _ in range(16):
            off = self._slot_offset(stream_id, slot)
            seqlock, s_id, seq, buf_id, ts_capture, observed_at = _SLOT_HEAD.unpack_from(
                self._mm, off
            )
            if seqlock == 0 or (seqlock & 1):
                continue  # 未写过 / 正在写
            if struct.unpack_from("<Q", self._mm, off)[0] != seqlock:
                continue  # 双读不一致，槽被复用/改写
            return {
                "stream_id": s_id,
                "seq": seq,
                "buf_id": buf_id,
                "ts_capture": ts_capture,
                "observed_at": observed_at,
            }
        return None

    def read_latest(self, stream_id: int):
        """返回该路最新完整帧 (meta_dict, nv12_bytes)；无帧或读不到返回 None。

        先轻扫本路各槽取「seq 最大且 seqlock 偶数双读稳定」的槽，再对该槽做一次
        单窗口读取（读 seqlock→读 meta+像素→复读 seqlock 一致），并校验 meta.seq
        仍等于轻扫到的 seq，防止「旧 meta + 新像素」错配（若把校验拆成两个阶段，
        两次之间写端恰好完成一次完整覆盖会漏检）。
        """
        if self._mm is None:
            raise FrameShmError("not open")
        for _attempt in range(8):
            best_slot = None
            best_seq = -1
            for slot in range(self.slots_per_stream):
                meta = self._read_slot_stable(stream_id, slot)
                if meta is not None and meta["seq"] > best_seq:
                    best_slot = slot
                    best_seq = meta["seq"]
            if best_slot is None:
                return None
            for _ in range(16):
                off = self._slot_offset(stream_id, best_slot)
                a = struct.unpack_from("<Q", self._mm, off)[0]
                if a == 0 or (a & 1):
                    continue  # 未写过 / 正在写
                seqlock, s_id, seq, buf_id, ts_capture, observed_at = _SLOT_HEAD.unpack_from(
                    self._mm, off
                )
                nv12 = self._mm[off + 48: off + 48 + self.frame_bytes]
                if struct.unpack_from("<Q", self._mm, off)[0] != a:
                    continue  # 读像素期间被改写，重试
                if seq != best_seq:
                    break  # 槽被另一帧覆盖，重扫
                return {
                    "stream_id": s_id,
                    "seq": seq,
                    "buf_id": buf_id,
                    "ts_capture": ts_capture,
                    "observed_at": observed_at,
                }, nv12
        return None
