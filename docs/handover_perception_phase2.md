# 交接文档：感知层 · 阶段二（端到端流水线）已完成

> 面向下一位接管本项目的智能体 / 同事。**开工前先读仓库根目录 `AGENTS.md`**
> （所有工作在板端、先审批后写入、改完独立对抗审查再提交、走新分支、临时文件放
> `/tmp` 测后清理、结论必须附证据）。
> 本文档基于 `main` 分支 HEAD `739c905`（2026-12-23）。**最新代码状态以 `src/README.md` 为准**。

---

## 0. 一句话现状

**感知层端到端已跑通**：4 路 MP4 → C++ VPU 硬解 + VPS 缩放 + letterbox 960×960 →
POSIX 共享内存 → Python 读帧 → YOLO11 BPU 推理 → ByteTrack 跟踪 → 车道映射（4K 坐标）
→ 组装 `PerceptionFrame` → 原子写 `/var/run/traffic-control/perception.json`。
**一键启动：`python3 src/run.py`**（main 先起、vdec 后起，自动 make，默认每路 750 帧）。

实测：750 帧/路 → `processed=2999/3000`（99.97%）、`vdec rc=0 main rc=0`、
`observed_at ≤ now`、8 下游 null、无 bbox。单帧耗时分解（main 主线程）：
detect 7.25ms / track 6.69ms / lane 0.09ms / assemble 0.10ms ≈ 14.1ms。

---

## 1. 已完成任务（按提交顺序，均在 `main`）

| 提交 | 内容 |
|---|---|
| `9269025` | **共享内存桥**：`src/common/frame_shm.{h,cpp,py}`，POSIX shm 帧池 + 每路 8 槽 seqlock 环形缓冲（丢旧取新）；`main.cpp` 默认写 shm |
| `e586eb6` | **YOLO11 BPU 推理**：`src/inference/yolo11_bpu.py`（hbm_runtime、NV12 双平面输入、single 输出反量化、NMS、反算 4K 坐标） |
| `e1dc0c1` | `src/inference/README.md` 补实测结论 |
| `165b918` | **ByteTrack 跟踪**：`src/tracker/`（每路独立实例 + `track_id=(i+1)*1e8` 全局偏移；修了 reset 跨路污染全局计数器的 bug） |
| `18deeaa` | **输出层**：`src/output/{schema,assemble,lane_map}.py`（契约校验、8 lane_id、原子写、点内判、底边中点锚点） |
| `1f1824e` | **端到端流水线**：`src/main.py`（read_since→detect→track→lane→assemble→atomic_write；`rate_hz`/`heartbeat_empty` 门控）+ `src/common/config.py` |
| `c66c44f` | 重写 `src/README.md`（10 章） |
| `ab449f0` | **一键启动** `src/run.py` + `src/run.md`（main 先起、vdec 后起；自动 make；清旧 shm；信号路径清理+回收） |
| `4fd34e2` | **PTS 墙钟节拍**（MP4 模拟 RTSP 到达）：file 源喂包前 `sleep_until`，12.5fps→80ms/帧；RTSP 不节拍 |
| `10d582f` | **ts_capture = 视频起始 epoch + 源 PTS**（file 源，`time.video_start_epoch: 1789342800`）；RTSP 仍走真实采集时间 |
| `739c905` | **文档-代码一致性修正**（11 文件；独立审查 `review-docs` 2 轮通过） |

### 关键实测事实

- **节拍**：30 帧/路 wall≈3.1s（12.5fps）；east 25fps→1.86s。**RTSP 源不节拍**（`pace = sc.type != "rtsp"`）。
- **时间戳**：`ts_capture = 1789342800 + PTS`（0, 0.08, ...；east 0, 0.04, ...）；`observed_at` 按 80ms 槽量化。
  - **east0914.mp4 实为 25fps（PTS 步长 40ms）**，其他 3 路 12.5fps（80ms）。
  - **west0914.mp4 creation_time 早 3 秒**，统一锚点下 west 偏 3 秒（用户已确认接受）。
- **丢帧**：无节拍时 1833/3000；节拍后 2999/3000（**节拍是丢帧改善的关键**）。
- **线程**：vdec 4 解码线程绑 CPU1..4（各 ~2% CPU）；main.py **单线程、未绑核**（~43% CPU）。
- **VPU/BPU 利用率不可读**（无 sysfs 计数器；`hbtop`/`hb_monitor` 因 GLIBC 不匹配跑不了；`/proc/bpu0_*` 无权限）。
- 共享内存：4 路×12 槽 ≈ 66.4MB（66,357,568 B；8 槽时为 42.2MB / 44,238,400 B）；layout 见 `src/common/frame_shm.h`。
- 模型：`models/ftbdd_960_bigcal_nash_e_960x960_nv12.hbm`（6,492,344 B，3 类 car/bus/van，960×960 NV12，输出 `[1,7,18900]` INT16）。
- 数据：`video/20260914/{north,east,south,west}0914.mp4`（4096×2160，约 600~606s；north/south/west 12.5fps，east 25fps）。

---

## 2. 下一步工作（按优先级 × 步骤）

> 每条：**目标 → 步骤 → 验收 → 依赖/备注**。开工前都要走「先审批 → 新分支 → 实现 →
> 独立对抗审查 → 提交 → fast-forward 合 main」流程。

### P0（最高优先，最影响正确性/可用性）

#### P0-1 测速启用（`speed.enabled: true`）
现状：`config/app.yaml` 的 `speed.enabled: false` → `speed_mps` 恒 `null`（决策层排队判定需要 speed）。
**注意**：`main` 当前的 `src/common/config.py` **没有** `speed_enabled`/`speed_meters_per_pixel` 字段（`load_config` 不读 `speed.enabled`）；需一并从 stash 取回 `config.py` 的改动。
**⚠ 不要整包 `git stash apply/pop`**：stash 的 `config/app.yaml` 把 **`output.path` 改成了 `output/perception.json`（开发用）**，整包取会破坏决策层输出路径（契约红线）。
**步骤**：
1. 从 `git stash@{0}` 取回**测速相关**部分（`src/speed/speed.py`、`src/speed/lane_map.py`（从 output 迁入）、`src/speed/README.md`、`__init__.py`）+ `src/common/config.py` 的 speed 字段改动；**不要**整包取（stash 里还有 verify/annotate、jsonl_writer 等）。
2. **迁移收尾**：`src/output/lane_map.py` 目前仍在 `main` 且被 `src/main.py:24` 导入——迁移到 `src/speed/lane_map.py` 时**同时改 `main.py` 的 import 并删 `src/output/lane_map.py`**，避免出现两份 `LaneMap`。
3. `src/main.py` 接入 `SpeedEstimator`（按路实例，喂 `anchor_point` 的 4K 坐标 + `meta["observed_at"]`）。
4. `config/app.yaml`：`speed.enabled: true`（**只改这一项，勿改 `output.path`**）；`lanes.yaml` 的 `speed_calibration.meters_per_pixel=0.00473`（已存在）。
5. 实测：速度值合理、`speed_mps` 在 JSON 中出现。
**验收**：`perception.json` 的 `detections[].speed_mps` 非 null、合理（m/s）；`observed_at` 语义不变。

#### P0-2 真实 RTSP 联调（当前仅代码/配置预留，未接真机）
现状：`video.streams[].type: file` + MP4 回放；RTSP 代码路径（`StreamSource::OpenRtsp`、重连）已实现但**未真机验证**。
**步骤**：
1. 确认现场相机 RTSP URL、传输（tcp/udp）、NTP 同步、SEI 时间格式（是否含采集时刻）。
2. 把 `video.streams` 的 `type: rtsp` + `src: rtsp://...`；`time.capture_source` 可能需改 `sei`（相机有 NTP 时）。**注意 `capture_source: rtcp_sr` 目前是静默回退 decode_time**（未实现），现场若选 rtcp_sr 会静默得到 decode_time。
3. 验证 `type: rtsp` **不节拍**（`pace=false`）、**不走 PTS+epoch**（走 SEI/decode_time）——两路隔离是硬约束。
4. 长连接/断线重连实测。
**验收**：RTSP 4 路能持续出帧、`observed_at` 语义正确、重连生效。

#### P0-3 端到端「不丢帧」的吞吐保障（已知缺口）
现状：单线程串行，节拍下 2999/3000 能跟上；但 **无节拍/MP4 一次性灌**时会丢（1833/3000）；更大负载未验证。
**步骤**：
1. 量化各阶段耗时（已测：detect 7.25 / track 6.69 / lane 0.09 / assemble 0.10 ms）。
2. 评估按 `docs/architecture.md` §8 并行化（4 worker 线程共享 1 个 model；注意 Python GIL、ByteTrack 纯 Python 的 GIL 竞争——可考虑每路一进程）、或单帧时延优化。
3. 评估共享内存环容量（当前 **12 槽**：按 12.5fps 约 0.96s；east 25fps 下约 0.48s）。
   （历史：8 槽时 12.5fps 约 0.64s / east 约 0.32s；8→12 后实测丢掉帧 5~7→1~2。）
**验收**：稳定 `processed ≈ 总帧数`（无节拍/高负载下也达标），给出证据。

#### P0-4 下游占用 `occupancy`（目前全部占位 `null`）
现状：`downstream.enabled: false` → 8 条 `occupancy: null`（占位）。契约要求「拿不到填 null，不是 0」。
**步骤**：
1. 接入真实下游测量（或按 `docs/architecture.md` 设计有多路口联动时由下一路口边缘机提供）。
2. 若仍无测量，保持 8 条 null（现状已符合契约）。
**验收**：`occupancy` 在 `[0,1]` 或 `null`；每帧发全 8 方向；不填 0。

### P1（重要，但不阻塞主链路）

#### P1-1 日志落盘（`src/logger/` 目前占位无代码；`logs/` 预留）
**步骤**：实现滚动日志（按配置 `app.log_dir`），或至少 main.py 的运行日志落盘。
**验收**：运行后 `logs/` 有日志文件；不影响主链路。

#### P1-2 `tests/` 自动化测试（目前为空，只有 README）
按 `docs/architecture.md` §9 测试分层：
- 第 1 层：tracker 单元测试（ID 连续性、新轨迹初始化、track_buffer 后 ID 复用）→ `tests/`
- 第 3 层：ID 稳定性专项（停止线等待区同车 ID 不变）
- 第 4 层：端到端 golden JSON（schema、8 lane_id、`observed_at≤now`、空场景心跳、`occupancy` null 语义）
- 第 2 层：MOT 指标（MOTA/IDF1/IDs）需现场标注真值。
- 第 5 层：板上性能/稳定性（时延、丢帧、内存、BPU 利用率）→ `/tmp` 探针，测后清理。
**验收**：`pytest tests/` 通过。

#### P1-3 离线标注 / 调试 JSONL / 离线检验（用户在 stash 里的 WIP，未合入）
现状：`stash@{0}` 有 `verify/annotate.py`、`src/output/jsonl_writer.py`、`src/speed/` 等 WIP。
**已对齐的决策**（供参考）：
- 调试 JSONL：**每周期一行**、与决策层 JSON **同构** + 额外调试字段（bbox/class_name/camera + source_frames）→ `verify/output/<run_id>/detections_debug_<run_id>.jsonl`；
- 离线标注：**按时间戳**对齐（t0=首帧 observed_at，帧号=round((obs-t0)*fps)），480p、源 fps；`verify/` 脚本 + `verify/output/`；
- **决策层 JSON 框架绝对不能改**；检验配置与生产完全同配置；
- 视频输出**只在 `verify/`**，不改主链路。
**步骤**：取回 stash 相关部分 → 逐项按上述决策实现 → 独立审查 → 合 main。

### P2（后续优化/补充）

- P2-1 文档完善：`docs/architecture.md` 与实现的差距（如 CPU5 绑核未实现、design 的 dma-buf 等）。
- P2-2 模型/后处理调优：east 25fps 与其它 12.5fps 的差异（是否要统一帧率）；`capture_source` 在 RTSP 下的语义。
- P2-3 清理：已合并的旧分支（`feat/*` 一堆）；`stash@{0}` 取用后清理。
- P2-4 BPU/VPU 利用率观测：解决 `hbtop`/`hb_monitor` GLIBC 不匹配或拿 `/proc/bpu0_*` 权限，建立性能基线。

---

## 3. 关键约束（必须遵守，勿违反）

1. **`observed_at` 必须 ≤ now**（决策层红线）；file 源现用 `video_start_epoch + PTS`（需 epoch ≤ now；**代码无未来时间戳拦截**，设成未来值会静默违反红线）。
2. **8 个规范 lane_id**：`north_through, north_left, east_through, east_left, south_through, south_left, west_through, west_left`（多出/拼错即抛错）。
3. **每帧发全部 8 个下游方向**；`occupancy` 拿不到填 `null`，**不是 0**。
4. **track_id 跨帧稳定、全局唯一**（前缀 `(i+1)*1e8`）。
5. **决策层 JSON 原子写**（tmp+fsync+os.replace）；**不含 bbox/class_name** 等调试字段。
6. **MP4 模仿 RTSP 与真实 RTSP 是两条独立路**：PTS 节拍、PTS+epoch 时间戳**只在 file 源生效**；RTSP 走真实采集时间、不节拍。
7. **不要为 MP4 模拟改 RTSP 行为**；参考代码可抄进项目但**不要依赖项目外路径/不存在的模块**；能用成熟库就别自造。
8. **1 路 = 1 相机 = 1 独立 LaneMap/ByteTrack**；车道 ROI 在 4096×2160 坐标系。

---

## 4. 关键入口 / 位置

| 项 | 位置 |
|---|---|
| 一键启动 | `python3 src/run.py`（说明 `src/run.md`）|
| Python 流水线 | `src/main.py`（入口）|
| C++ 解码 | `src/decode/main.cpp`（`RunOne`）→ `src/decode/vdec`|
| 共享内存桥 | `src/common/frame_shm.{h,cpp,py}` |
| 配置加载 | `src/common/config.py`（Python）、`src/decode/decode_config.{h,cpp}`（C++）|
| 推理 | `src/inference/yolo11_bpu.py` |
| 跟踪 | `src/tracker/tracker.py` + `src/tracker/bytetrack/` |
| 输出 | `src/output/{schema,assemble,lane_map}.py` |
| 配置 | `config/app.yaml`、`config/lanes.yaml` |
| 详细文档 | `src/README.md`（最新）、`docs/architecture.md`（设计）、`docs/deployment.md`、`docs/usage.md` |
| 架构/交接 | `docs/architecture.md`、`docs/handover_perception_phase1.md`（**阶段一快照，已过时**）|

## 5. 常用命令（板端，项目根目录）

```bash
# 一键端到端（推荐）
python3 src/run.py            # 默认每路 750 帧；自动 make、清旧 shm

# 手动（顺序不能反：先 main 后 vdec）
make -C src/decode
python3 src/main.py --config config/app.yaml --lanes config/lanes.yaml &
./src/decode/vdec --config config/app.yaml --frames 750

# 首次若 /var/run/traffic-control 不存在：
sudo mkdir -p /var/run/traffic-control && sudo chown -R sunrise:sunrise /var/run/traffic-control

# 输出：/var/run/traffic-control/perception.json（原子写）
# 临时/探针放 /tmp，测后清理；shm 在 /dev/shm/zhenguan_visual_frames
```

## 6. 已知问题 / 备注

- `east0914.mp4` 实为 25fps（PTS 40ms），与 `app.yaml` 里写的 `fps: 12.5` 不一致（既有素材问题，注释已标注）。
- `west0914.mp4` creation_time 早 3 秒（统一 epoch 下 west 偏 3 秒，已确认接受）。
- 串行基线吞吐：节拍下 2999/3000 能跟上，但**无节拍（MP4 一次性灌）会丢帧**；更高负载待验证。
- `src/process/`、`src/logger/` 是**占位目录（无代码）**；`logs/`/`output/` 预留。`logs/` 下现有 3 个 `.md` 是**人工粘贴的运行记录**（被 `.gitignore` 忽略），不是代码写的日志。
- RTSP 未真机验证；`/var/run/traffic-control` 需手动创建权限（首次）。
- 文档-代码一致性已在 `739c905` 修正；如再改代码，记得同步文档（`src/README.md` 是主文档）。
