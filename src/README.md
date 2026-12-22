# src —— ZhengYuan_Visual 感知层源码说明

> 本文档描述 `src/` 下主要代码的结构、数据流与运行方式，内容以 `main` 分支
> （`1f1824e`）的实际代码为准。仅写有代码/实测证据支撑的结论；【待验证】项明确标注。

---

## 1. 项目目标与业务背景

- **定位**：智能交通「感知层」，运行在 **Horizon RDK S100**（aarch64 / Ubuntu，
  6×Cortex-A78AE @1.5GHz，1×BPU Nash 80 TOPS，12GB LPDDR5）。
- **业务场景**：红绿灯路口检测排队车辆。感知层把车辆检测/跟踪/车道归属结果以
  `PerceptionFrame` JSON 形式交给外部决策层 `smart-traffic-control`，用于
  「停止线前等待车辆计数 → 逻辑决策」。
- **已确认输入**：4 路视频源，单路 4K@12.5（帧周期 80ms）；当前以 4 路 MP4 回放
  （`video/20260914/*.mp4`）代替现场 RTSP；相机支持 NTP（当前 `time.capture_source`
  设为 `decode_time`，因为 4 路 MP4 的 SEI 不含采集时刻）。
- **输出契约（硬约束）**：
  1. `observed_at` 用同一 NTP 时钟、单位秒、**必须 ≤ now**；
  2. **8 个规范 lane_id**（`north/east/south/west` × `through/left`），多出/拼错即抛错；
  3. `track_id` 跨帧稳定、全局唯一；
  4. `occupancy` 拿不到填 **null**（不是 0）；
  5. 每帧发**全部**下游方向（缺条目会让决策层保留旧状态）；
  6. **原子写**：临时文件 + `os.replace()` → `/var/run/traffic-control/perception.json`。

---

## 2. 整体架构与模块划分

```
┌───────────────────────────── RDK S100 ─────────────────────────────┐
│ C++ 解码进程 (src/decode/vdec)                                      │
│  4 路源 → VPU 硬解 4K → VPS 硬件缩放 960×506 → letterbox 960×960    │
│  → FrameMeta(80ms 槽) → POSIX 共享内存帧池 + 每路元数据环形缓冲      │
└──────────────────────────────▲──────────────────────────────────────┘
                               │ /dev/shm/zhenguan_visual_frames (src/common)
┌──────────────────────────────┴──────────────────────────────────────┐
│ Python 推理/组装进程 (src/main.py)                                   │
│  取帧 → YOLO11 BPU 推理 → ByteTrack → 车道映射 → 组装 JSON → 原子写   │
└──────────────────────────────────────────────────────────────────────┘
                               │ /var/run/traffic-control/perception.json
┌──────────────────────────────▼──────────────────────────────────────┐
│ 决策层 smart-traffic-control（外部，不在本仓库）                      │
└──────────────────────────────────────────────────────────────────────┘
```

| 模块 | 位置 | 职责 |
|---|---|---|
| 视频解码 | `src/decode/` + `adapt/hb_vdec`、`adapt/hb_vps` | C++：4 路源 → VPU 硬解 → VPS 缩放 → letterbox → 时间戳 → 写共享内存 |
| 共享内存桥 | `src/common/frame_shm.{h,cpp,py}` | POSIX shm 帧池 + 每路 seqlock 环形缓冲（C++ 写端 / Python 读端） |
| 配置加载 | `src/common/config.py` | Python 解析 `app.yaml` + `lanes.yaml`（解码侧另有 C++ 解析 `decode_config`） |
| 图像识别 | `src/inference/yolo11_bpu.py` | YOLO11 BPU 推理（`hbm_runtime`），输出 4K 原图坐标检测框 |
| 目标跟踪 | `src/tracker/` | ByteTrack（每路独立实例）+ 全局 `track_id` 命名空间偏移 |
| 通道映射 | `src/output/lane_map.py` | `LaneMap`（点内判）+ `anchor_point`（框底边中点）；当前位于 `src/output/` |
| 输出组装 | `src/output/assemble.py`、`schema.py` | 组装 `PerceptionFrame`、契约校验、原子写 |
| 入口 | `src/main.py` | Python 流水线主循环（串行基线，单线程循环 4 路） |

> 说明：架构设计中的「车道映射 + 测速并迁入 `src/speed/`」「调试 JSONL」「离线标注
> 视频」「解码 PTS 节拍」等属后续分支/stash 中的工作，**当前 `main` 尚未包含**。

---

## 3. 技术栈与关键依赖

| 类别 | 依赖 | 用途 |
|---|---|---|
| 语言 | C++17（g++）、Python 3.10.12 | 解码侧 / 推理组装侧 |
| 硬件 SDK | `/usr/hobot`：`libhbmem`、`libmultimedia`、`libvpf`（VPU 解码 / VPS 缩放 / 内存管理）；`libalog`、`libvio`、`libcam` 仅链接未调用 | 硬解、硬件缩放 |
| 推理运行时 | `hbm_runtime`（UCP 3.13.6，板端已装） | 加载 `.hbm` 模型并推理（NV12 输入） |
| 视频解封装 | ffmpeg 4.4.2：`libavformat` / `libavcodec` / `libavutil` | MP4/RTSP 解封装 + AVCC→AnnexB |
| Python | numpy 1.26.4、opencv (cv2) 4.11.0、scipy 1.15.3、PyYAML 5.4.1 | 图像处理、点内判、ByteTrack 求解、配置解析 |
| 模型 | `models/ftbdd_960_bigcal_nash_e_960x960_nv12.hbm`（6,492,344 B） | FT-BDD 3 类（0=car 1=bus 2=van），输入 960×960 NV12 双平面，输出 `[1,7,18900]` INT16 |

---

## 4. 目录结构与代码入口

```
src/
├── main.py              # Python 流水线入口（取帧→检测→跟踪→车道→组装→写 JSON）
├── pipeline.py          # 占位（未使用）
├── decode/
│   ├── main.cpp         # C++ 解码入口（vdec）
│   ├── Makefile         # 构建 vdec
│   ├── stream_source.*  # 输入源（MP4 容器 / AnnexB / RTSP）
│   ├── letterbox.*      # letterbox 参数与合成（4096×2160→960×960）
│   ├── frame_meta.h     # FrameMeta + 80ms 槽量化
│   ├── frame_sink.*     # NV12 写文件（调试）
│   ├── sei_time.*       # SEI 采集时刻解析
│   └── decode_config.*  # C++ 侧解析 app.yaml
├── common/
│   ├── frame_shm.h/.cpp # 共享内存写端（C++）
│   ├── frame_shm.py     # 共享内存读端（Python）
│   └── config.py        # Python 配置加载
├── inference/
│   └── yolo11_bpu.py    # Yolo11BpuDetector（hbm_runtime 推理 + 后处理）
├── tracker/
│   ├── bytetrack/       # ByteTrack 核心（ultralytics 派生，AGPL-3.0）
│   └── tracker.py       # ByteTrackTracker（每路实例 + 全局 track_id 偏移）
├── output/
│   ├── schema.py        # VehicleObservation / DownstreamReport / PerceptionFrame
│   ├── assemble.py      # assemble() + atomic_write_json()
│   └── lane_map.py      # LaneMap + anchor_point
├── process/ logger/ README.md  # 占位/说明
```
- 其他：`adapt/`（VPU/VPS 硬件封装）、`config/`（`app.yaml`、`lanes.yaml`）、
  `models/`（模型，`.gitignore` 忽略）、`docs/`（设计文档）、`video/`（素材，不入库）、
  `logs/`、`output/`、`tmp/`（运行时产物，不入库）。

---

## 5. 详细运行说明

**C++ 解码侧构建**（项目根目录）：
```bash
make -C src/decode        # 产物 src/decode/vdec；make -C src/decode clean
```

**依次运行（板端）**：
```bash
# 1) 解码：写共享内存（默认无文件输出）
./src/decode/vdec --config config/app.yaml --frames 300

# 2) 推理/组装：从共享内存取帧 → 检测 → 跟踪 → 车道 → 原子写 JSON
python3 src/main.py --config config/app.yaml --lanes config/lanes.yaml
```
**关键参数**：
- `vdec`：`--config`、`--frames N`（每路最多解码 N 包，默认全部）、`--keep N`
  （写前 N 帧 4K NV12，调试）、`--out-dir DIR`（额外写 960 NV12 + meta，调试）、
  `--stream ID`（只解一路）；源 `w/h` 必须与配置一致（否则该路失败 rc=1）。
- `main.py`：`--max-frames N`（累计帧数上限，0=不限）、`--idle-exit-s S`
  （无新帧超时退出）、`--output PATH`（覆盖 `output.path`，调试）。

**输出**：`perception.json` 写到 `config/app.yaml` 的 `output.path`
（默认 `/var/run/traffic-control/perception.json`，原子写）。

---

## 6. 数据与接口

### 6.1 共享内存布局（`src/common/frame_shm.h`）
`ShmHeader(64B) + 每路 num_slots × [seqlock(8B) + ShmFrameMeta(40B) + NV12(1,382,400B)]`。
`buf_id = seq % slots_per_stream`，`NV12` 紧密打包（先 Y 后 UV）。容量 4 路 × 8 槽 ≈ 42.2MB
（44,238,400 B = 64 + 4×8×(48 + 1,382,400)）。
写端每路一个解码线程（seqlock，丢旧取新、不阻塞）；读端 `read_since(stream_id, last_seq)`
按 `seq` 升序取新帧。

### 6.2 配置（`config/app.yaml`）
- `video.streams`：4 路源（`type: file` + MP4；RTSP 预留）；`shm`（`name`、`slots_per_stream`）；
- `time`：`capture_source: decode_time`、`slot_ms: 80`；
- `model`：path/classes/score_thres/nms_thres；
- `tracker`：`track_high_thresh: 0.35`、`track_low_thresh: 0.1`、`new_track_thresh: 0.4`、
  `track_buffer: 100`、`match_thresh: 0.85`、`fuse_score: true`、`global_offset: 100000000`；
- `output`：`path`、`atomic_write`、`rate_hz: null`、`heartbeat_empty: true`；
- `speed.enabled: false`（当前未启用测速，`speed_mps` 恒为 null）、`downstream.enabled: false`。
- `config/lanes.yaml`：8 个规范车道 ROI（4096×2160 坐标）+ `speed_calibration`。

### 6.3 输出 JSON（决策层契约）
```json
{
  "observed_at": 1730000000.0,
  "detections": [
    {"track_id": 101, "lane_id": "north_through", "observed_at": 1730000000.0,
     "speed_mps": null, "confidence": 0.93}
  ],
  "downstream": [
    {"lane_id": "east_through", "occupancy": null, "observed_at": 1730000000.0}
  ]
}
```
- 时间戳语义（architecture §6）：`detections[].observed_at` = 视频处理时间（80ms 槽量化）；
  顶层 `observed_at` = 组装时刻；`downstream[].observed_at` = 组装时刻（本阶段无下游测量）。
- 决策层 JSON **不含 bbox / class_name** 等调试字段。

---

## 7. 核心业务流程

**入口一：C++ 解码（`src/decode/main.cpp` → `RunOne`）**
1. 按 `video.streams` 为每路起线程（`i` 绑 CPU1..4）；`StreamSource` 打开（MP4/RTSP）；
2. `HbVdec::Open`（VPU 硬解）；`MakeLetterboxParams` + `HbVps::Open`（VPS PYM 缩放）；
3. 喂包循环：`src.Next()` →（MP4 按源 PTS 节拍，见注）→ `dec.Feed` / `dec.Drain`；
4. 帧回调：`NowRealtimeSeconds`（或 SEI 时间）→ `QuantizeToSlot`（80ms 槽）→
   `vps.Scale` → `ComposeLetterbox` → `shm->Write(stream_id, seq, ts_capture, observed_at, y, uv)`；
5. 收尾 `FeedEos` + 排空；返回各流 `ok/packets/decoded/scaled`。

> 注：`main` 当前**未包含**「按源 PTS 墙钟节拍」改动（在 stash/后续分支）；当前文件源
> 为尽快解码，多个帧可能落在环内并被覆盖（丢旧取新）。

**入口二：Python 流水线（`src/main.py` → `main()`）**
1. `load_config` 读 `app.yaml` + `lanes.yaml` → 建 `Yolo11BpuDetector`、每路
   `ByteTrackTracker`（offset `(i+1)*1e8`）、每路 `LaneMap`、`FrameShmReader`；
2. 主循环（`while True`）：
   - 对每路 `read_since(i, last_seq[i])` 取新帧 → `detector.detect(nv12)` →
     `trackers[i].update(dets)` → `anchor_point`（框底边中点）→ `lane_maps[i].assign`；
   - 有新区帧时：`assemble(detections)` → `atomic_write_json(frame, cfg.output_path)`
     （`rate_hz` 节流、`heartbeat_empty` 门控；无新帧不写，避免空心跳覆盖真实帧）；
3. 无新帧超过 `idle_exit_s` 或达到 `max_frames` 退出；打印
   `processed=… frames, emitted=…, detections=…`。

**关键类/函数**：
| 符号 | 位置 | 说明 |
|---|---|---|
| `make_letterbox_params` / `ComposeLetterbox` | `src/decode/letterbox.*` | 4096×2160→960×960，ratio=0.234375、pad_x=0、pad_y=227 |
| `FrameShmWriter::Write` / `FrameShmReader.read_since` | `src/common/frame_shm.*` | 共享内存发布/顺序消费 |
| `Yolo11BpuDetector.detect` | `src/inference/yolo11_bpu.py` | 反量化→decode→NMS→反算 4K 坐标 |
| `ByteTrackTracker.update` | `src/tracker/tracker.py` | 每路跟踪 + 全局 track_id 偏移 |
| `LaneMap.assign` / `anchor_point` | `src/output/lane_map.py` | 点内判 + 底边中点锚点 |
| `assemble` / `atomic_write_json` | `src/output/assemble.py` | 组装 PerceptionFrame + 原子写 |

---

## 8. 质量与运维

- **已实测结论（板端，来源：各模块 README 的实测记录）**：
  - 解码：4 路 `--frames 30` 各 `packets=30 decoded=30 scaled=30`；`--frames 300` 约 11.8s。
  - 共享内存：4 路各 10 帧读到 `seq=9, buf_id=1`，NV12 1,382,400B，跨进程重启 seq 单调。
  - 推理：4 路各检出 12~22 辆车，坐标落在 [0,4096]×[0,2160]，单帧推理约 5.4ms。
  - 跟踪：单路 20 帧 ID 稳定；4 路 track_id `100000001/200000002/300000003/400000004` 无冲突。
  - 组装：`observed_at ≤ now`、8 下游 null、无 bbox、字段精确为契约字段。
- **已知缺口/待验证**：
  - **串行基线吞吐**：单推理线程循环 4 路，吞吐是否满足 4 路×12.5fps（50fps）为
    【待验证】；共享内存环容量 8 槽（约 0.64s），解码快于处理时会「丢旧取新」。
  - 测速未启用（`speed.enabled: false`）；下游占用全部占位 null。
  - RTSP 仅代码/配置预留，未接真机验证。
- **运维**：输出目录 `output/`、临时目录 `tmp/`（均不入库）；`logs/` 目前为**预留**
  （当前代码未写日志文件）；测试临时文件写 `/tmp` 并在测后清理；共享内存对象
  `/dev/shm/zhenguan_visual_frames`（`shm_unlink` 清理）。

---

## 9. 协作规范

- **总规范见仓库根目录 `AGENTS.md`**（必须遵守）：
  - 一切工作在板端完成（本地仅作中转）；写入前先向用户审批；
  - 每次代码改动后调用**新的子智能体**做独立对抗审查，确认后再 `git commit`；
  - 探索/结构调整走新分支；临时文件放 `/tmp` 测后清理；结论必须有证据。
- **分支策略**：功能开发开 `feat/<name>` 分支，验证通过后 fast-forward 合并 `main`；
  不直接改 `main`（除非已评审合并）。
- **代码/文档规范**：说明文档只写有完整证据链支撑的结论，主观判断/推测不写入；
  结论与证据分开标注；参考来源可在注释标注但不得依赖项目外路径/不存在的模块。
- **提交/评审**：小步提交，提交信息清晰描述改动与原因；合并前需独立对抗审查通过 + 端到端验证。
- **文档位置**：`docs/architecture.md`（架构）、`docs/handover_perception_phase1.md`
  （阶段一交接）、`docs/deployment.md`、`docs/usage.md`、`docs/models.md`；
  各模块 README 在对应目录下（`src/decode/README.md`、`src/common/README.md`、
  `src/inference/README.md`、`src/tracker/README.md`、`src/output/README.md`）。

---

## 10. 许可提示

- `src/tracker/bytetrack/` 派生自 ultralytics（**AGPL-3.0**），商用闭源分发前需处理
  （换 MIT 实现或满足 AGPL 义务）。
---

## 11. 整体数据流转流程（两步：C++ 解码 → Python 推理/组装）
视频源(4路MP4)
   │  (src/decode: StreamSource 解封装 → AVCC→AnnexB + SPS/PPS)
   ▼
VPU 硬解 4K (HbVdec, 每路一线程, 绑 CPU1..4)
   │  ★帧回调: 取时间戳(NowRealtimeSeconds) → 80ms 槽量化
   ▼   │    ts_capture = NowRealtimeSeconds()  (CLOCK_REALTIME)
   │        observed_at = QuantizeToSlot(ts_capture, 80ms)
   ▼
VPS 硬件缩放 4096×2160 → 960×506 (HbVps PYM)
   │
   ▼
letterbox 补边 → 960×960 NV12 (ComposeLetterbox, pad 127/128)
   │
   ▼
★共享内存: 每路 8 槽的环形缓冲 (frame_shm)
   │  写: seqlock + 丢旧取新 (不阻塞)
   │  ├─ ShmHeader(64B)
   │  ├─ 每路槽: seqlock(8) + FrameMeta{stream_id,seq,buf_id,ts_capture,observed_at}(40) + NV12(1,382,400)
   │  └─ buf_id = seq % 8
   ▼
Python 读: FrameShmReader.read_since(stream_id, last_seq)
   │  (按 seq 升序取新帧; seqlock 双读校验)
      ★ detections[].observed_at = meta["observed_at"] (80ms 槽)
   ▼
YOLO11 BPU 推理 (hbm_runtime.run)
   │  输入 960×960 NV12 双平面
   │  输出 [1,7,18900] INT16 → 反量化 → cxcywh→xyxy → conf≥0.35 → NMS(iou 0.40)
   │  → 反算回 4096×2160 原图坐标
   ▼
ByteTrack 跟踪 (每路独立实例)
   │  track_id = 局部 id + (i+1)*1e8  → 全局唯一
   ▼
车道映射 (每路独立 LaneMap)
   │  anchor_point(框底边中点) → cv2.pointPolygonTest → 8 个规范 lane_id
   ▼
组装 PerceptionFrame (assemble)
   │  detections: track_id/lane_id/observed_at/speed_mps(null)/confidence
   │   detections[].observed_at = 帧槽值 (解码侧打)
   │   顶层 observed_at = time.time()  (组装时刻)
   │   downstream: 8 条占位 null(otherwise null)
   ▼
原子写 (atomic_write_json): tmp + fsync + os.replace
   ▼
/var/run/traffic-control/perception.json  ← 决策层读取


注意：当前 capture_source: decode_time，所以 ts_capture 是“解码这一帧那一刻的墙钟”，不是相机真正的采集时刻（MP4 的 SEI 不含时间，交接文档已记录）