# 架构设计 · ZhengYuan_Visual（感知层）

> 本文档遵循 `AGENTS.md` §4：只写有证据链支持的结论；设计决策标注为【方案】，
> 未经板上验证的标注为【待验证】，二者均不作为结论。证据来源见文末 §12。

## 1. 项目定位与已确认需求

- **定位**：智能交通「感知层」，向决策层 `smart-traffic-control` 输出 `PerceptionFrame` JSON。
- **已确认参数**（用户拍板）：
  - A. 视频源：**4 路 RTSP 网络流**
  - B. 单路：**4K@12.5**（帧周期 80ms）
  - C. 时钟：**相机支持 NTP**
  - D. 输出：按决策层接口契约组装 JSON（§3）
- **语言分工**（用户拍板）：**C++ 优先（解码侧）**，**Python（推理 + 组装侧）**。

## 2. 硬件能力基线（结论）

| 项 | 数值 | 证据 |
|---|---|---|
| BPU | 1× BPU Nash，**80 TOPS**（S100P 为 128） | [S100 硬件介绍](https://developer.d-robotics.cc/rdk_s_doc/01_Quick_start/01_hardware_introduction/01_rdk_s100/01_rdk_s100_kit) |
| CPU / 内存 | 6× Cortex-A78AE @1.5GHz / 12GB LPDDR5 | 同上 |
| VPU 解码 | H.264/H.265 **4K@90fps**，输出 4:2:0/4:2:2；VPU 整体最多 **32 实例** | [编解码文档](https://developer.d-robotics.cc/rdk_s_doc/Advanced_development/multimedia_development/S100/codec) |
| 官方多路能力（参考） | 官方 sunrise camera：**最大 12 路 1080p@30 解码**；解码+编码合计 ≤ 4K@90（注：位于 S600 应用目录，对 S100 为跨型号参考【待验证】） | [sunrise camera 说明](https://developer.d-robotics.cc/rdk_s_doc/Advanced_development/multimedia_development/S600_multimedia_application/sunrise_camera_user_guide) |
| BPU 推理接口 | Python `hbm_runtime`（底层 libhbucp）；C/C++ 为 UCP；输入为**分离 NV12** | [Model Zoo 使用说明](https://d-robotics.github.io/model_zoo_doc/rdk_s_guide/) |
| 模型支持 | Model Zoo `rdk_s` 分支含 **YOLO11、ByteTrack**，均支持 S100 | 同上 |

**负载推算（结论，由上述规格推算）**：
- 4×4K@12.5 = 3840×2160×12.5×4 ≈ **414.7 MP/s**；
- VPU 上限 4K@90 = 3840×2160×90 ≈ 746.5 MP/s；
- 结论：4 路解码占用约 **55.5%** 解码能力（硬解余量充足）。

## 3. 输出契约（结论，来源：决策层接口文档《感知层→决策层 接口文档》）

**8 个规范车道 ID**（小写、下划线，多出/拼错即抛错）：
`north_through, north_left, east_through, east_left, south_through, south_left, west_through, west_left`

**车辆检测记录**：`track_id`(int≥0,必填) · `lane_id`(必填) · `observed_at`(float秒,必填) · `speed_mps`(≥0或null) · `confidence`([0,1]或null)

**下游占用记录**：`lane_id`(必填) · `occupancy`([0,1]或null，**必填**；拿不到填 null 不填 0) · `observed_at`(必填)

**硬约束（结论）**：
1. `observed_at` 用同一 NTP 时钟、单位秒、**必须 ≤ now**（未来时间戳被丢弃）。
2. `track_id` 跨帧稳定（丢跟踪会重置决策层 130s 等待计时）。
3. 上报频率 **≥2 Hz**；0 辆车也发空列表心跳；3s 无数据→降级，6s→全红。
4. **原子写**：临时文件 + `os.replace()` → `/var/run/traffic-control/perception.json`。
5. 每帧**必须发全部下游方向**（缺条目会保留旧状态，可能误判）。

## 4. 总体架构（分层）

```
┌────────────────────────────────────────────────────────────────────┐
│ 决策层 smart-traffic-control（外部，不在本仓库）                      │
│   每 0.5s 读 perception.json · 3s 降级 / 6s 全红                     │
└──────────────────────────────▲─────────────────────────────────────┘
                               │ 原子写（临时文件 + os.replace）
┌──────────────────────────────┴─────────────────────────────────────┐
│ 感知层 ZhengYuan_Visual（本仓库 · RDK S100）                         │
│  ┌───────────────────────┐   共享   ┌────────────────────────────┐  │
│  │ C++ 进程 · 解码侧      │  内存   │ Python 进程 · 推理/组装侧    │  │
│  │ VPU硬解+VPS缩放+打时间戳 │ ─────► │ YOLO11+ByteTrack+JSON      │  │
│  └───────────────────────┘         └────────────────────────────┘  │
│  横切：NTP时钟 · 配置(app.yaml) · 日志(logs/) · 测试(tests/)         │
└──────────────────────────────▲─────────────────────────────────────┘
                               │ 4× RTSP（4K@12.5 · NTP 授时）
```

## 5. 进程/线程核心架构【方案】

```
┌────────────────────── C++ 进程 · 解码侧 ──────────────────────┐
│ CPU1  [解码线程1] RTSP→VDEC硬解(4K)→VPS缩放→打时间戳 ──┐      │
│ CPU2  [解码线程2] RTSP→VDEC硬解(4K)→VPS缩放→打时间戳 ──┤      │
│ CPU3  [解码线程3] RTSP→VDEC硬解(4K)→VPS缩放→打时间戳 ──┼─► 共享内存│
│ CPU4  [解码线程4] RTSP→VDEC硬解(4K)→VPS缩放→打时间戳 ──┘      │
│ CPU0  [主控/时钟] NTP授时·配置·背压/丢帧(丢旧取新)·生命周期        │
└──────────────────────────────────────────────────────────────┘
                             │ dma-buf NV12(小图) + {stream_id, observed_at, buf_id}
                             ▼
               ┌── 共享内存帧池 + 每路元数据环形缓冲 ──┐
                             │
┌────────────────────── Python 进程 · 推理/组装侧 ─────────────────┐
│ CPU5  [推理线程] for s in 0..3: 取帧→run()(batch=1)→NMS          │
│       → ByteTrack(每路独立实例,track_id全局唯一) → 车道映射 → 测速  │
│       → 下游占用 → 组装 PerceptionFrame                          │
│ CPU0  [输出线程] schema校验 → 原子写 perception.json → 日志 logs/ │
└──────────────────────────────────────────────────────────────────┘
```

- `VPS缩放`：4K→模型输入尺寸，**硬件缩放，CPU 不碰像素**【方案】；输入尺寸【待验证】§11-3。
- 绑核 6×A78 = 4 解码 + 1 推理 + 1 主控/输出【方案，串行基线】；亲和性按实测微调【待验证】。
  注（当前实现）：**只有 C++ vdec 的 4 个解码线程绑了 CPU1..4**；Python `main.py`
  是**单线程且未显式绑核**（没有 CPU5 绑推理线程）——实现与本节设计【方案】仍有差距。
- 注：图中 CPU0 出现两次——承载 C++ 主控/时钟线程与 Python 输出线程，二者均为轻量 I/O 型，共享一核【方案】。
- 注：本节为「串行基线（单推理线程循环 4 路）」，§8 为其并行演进候选，二者关系见 §8【方案】。

## 6. 时间戳机制（结论 + 方案）

**绑定方式【方案】**：时间戳不写入像素，作为帧元数据与像素通过 `buf_id` 绑定。

```c
struct FrameMeta {
    uint32_t stream_id;    // 0..3
    uint32_t seq;          // 每路递增，防缓冲复用错配
    uint32_t buf_id;       // 指向 NV12 帧池中的像素块
    double   ts_capture;   // 采集时刻(NTP)
    double   observed_at;  // 量化到 80ms 槽后的「视频处理时间」
};
```

**暂存链路【方案】**：解码打标 → 写入 `FrameMeta` → 共享内存环形缓冲暂存 → Python 读入帧级局部变量 → NMS/ByteTrack 不携带时间戳 → 组装时写入每条记录。

**两种时间戳语义【方案，依据：项目需求（用户指定）】**：

| 字段 | 语义 | 时钟来源 |
|---|---|---|
| `detections[].observed_at` | 视频处理时间 | NTP 采集时刻 → 80ms 槽量化 |
| `downstream[].observed_at` | 下游占位（occupancy=null）取组装时刻；真实下游测量取该测量帧 80ms 槽（待实现） | 组装时刻 `CLOCK_REALTIME` / NTP 槽 |
| 顶层 `observed_at` | JSON 组装时间 | 组装/写入时刻 `CLOCK_REALTIME` |

- 80ms 槽量化：`observed_at = floor(ts_capture / 0.08) * 0.08`，使 4 路近同时帧共享同一槽值【方案】。
- 精度与 ≤now：时间戳用 `double`(float64) 存 epoch 秒【方案】；`observed_at ≤ now` 由组装时取当前 `CLOCK_REALTIME` 保证【方案】。
- 下游占位时间戳（2026-12-17 用户定夺）：本阶段无下游测量，`downstream` 为 8 条
  `occupancy=null` 占位，其 `observed_at` 取**组装时刻**（与顶层一致）；接入真实下游
  测量后再改用该测量帧的 80ms 槽值【方案】。

## 7. BPU 推理结构（结论 + 方案）

- **逐路推理，非合并 batch**【方案】。官方模型为 batch=1；合并 batch=4 需重编译 HBM，非标准路径【待验证】§11-4。
- `hbm_runtime.run()` 在 C++ 侧**释放 GIL**，支持多线程并发调用；调度参数含 `priority / bpu_cores(List[int]) / custom_id / device_id`，官方 demo 为「4 线程各绑 `bpu_cores=[i]`」【结论，[Python 接口手册](https://developer.d-robotics.cc/rdk_s_doc/Algorithm_Application/python-api)】。
- BPU 为单硬件引擎（1× BPU Nash）【结论，[硬件介绍](https://developer.d-robotics.cc/rdk_s_doc/01_Quick_start/01_hardware_introduction/01_rdk_s100/01_rdk_s100_kit)】；多实例真实并行度【待验证】§11-1（社区报告称 S100P 为单加速器、多任务串行，且非官方文档，[社区报告](https://forum.d-robotics.cc/t/topic/35326)）。
- 负载：4 路 × 12.5fps = 50 帧/s；YOLO11@640 单帧毫秒级，串行已满足 80ms 帧周期【方案估算，待实测】。

## 8. 后处理并行 + 流水线【方案】

本节为 §5 串行基线（单推理线程循环 4 路）的**并行演进候选**：默认先按 §5 串行跑通，再据 §11-1 BPU 并行度实测决定是否切换；并行时 4 worker 共享推理核（BPU 单引擎使 `run()` 串行排队，收益主要来自 BPU/CPU 重叠，而非多核并行）【方案】。

```
Python 进程：1 个 model 实例 + 4 worker 线程
  w0: run(f0) → NMS → ByteTrack0 → lane/speed ─┐
  w1:      run(f1) → NMS → ByteTrack1 → …      ├─► 结果队列
  w2:           run(f2) → NMS → ByteTrack2 → … │   （按 observed_at 排序）
  w3:                run(f3) → NMS → ByteTrack3┘
                                             │
                                       组装线程：原子写 JSON
```

- **收益来源**：BPU 串行排队，但 w(i) 的 CPU 后处理与 w(i+1) 的 BPU 重叠（软件流水线），串行 4×(BPU+CPU) → 约 4×BPU + 1×CPU【方案】。
- **时间账**：ByteTrack 单次更新 **2.37ms**（[evaluator 实测](https://github.com/D-Robotics/rdk_model_zoo/blob/rdk_s/samples/vision/bytetrack/evaluator/README_cn.md)）；BPU 单帧【待验证】。4K@12.5 帧周期 80ms，串行/并行均为候选，是否满足实时以 §11-6 BPU 实测为准【方案】。
- **线程 vs 进程**：默认 4 线程（共享 1 个 model 实例，热路径 numpy/cython-bbox 部分释放 GIL）；仅当 GIL 实测成瓶颈才升级多进程（代价：4× 模型内存）【方案】。
- **正确性红线**：① 并行结果乱序 → 组装前按 `observed_at` 排序；② `track_id` 全局唯一 → 原子计数器/路前缀【方案】。

## 9. 跟踪器接入与测试体系（结论 + 方案）

**接入**：ByteTrack 为 CPU 状态机，位于 YOLO11 检测之后：`detections → BYTETracker.update() → {track_id, bbox}`。每路一个独立实例；官方 sample 为「行人 + YOLOv5x」，tracker 核心（BYTETracker 关联算法）可复用【结论，[ByteTrack sample](https://github.com/D-Robotics/rdk_model_zoo/blob/rdk_s/samples/vision/bytetrack/README_cn.md)】；本项目将检测模型换为「车辆 + YOLO11」【方案】（YOLO11 在 S100 的支持见 §2）。

**调参**（结论，[evaluator](https://github.com/D-Robotics/rdk_model_zoo/blob/rdk_s/samples/vision/bytetrack/evaluator/README_cn.md)）：`score-thres`(0.25) · `track-thresh`(0.3) · `match-thresh` · `track-buffer`。

**测试分层【方案】**：

| 层 | 内容 | 落点 |
|---|---|---|
| 1 tracker 单元测试 | ID 连续性、新轨迹初始化、`track_buffer` 后 ID 复用 | `tests/` |
| 2 MOT 指标 | MOTA / IDF1 / **IDs(ID 跳变)**，py-motmetrics/TrackEval | `tests/` |
| 3 ID 稳定性专项 | 停止线等待区内同车 ID 不变（契约 §2.3） | `tests/` golden |
| 4 端到端 golden JSON | 字段/schema、8 lane_id 合法、`observed_at≤now`、空场景心跳、`occupancy` null 语义 | `tests/` + `src/output/` 校验器 |
| 5 板上性能/稳定性 | 时延、丢帧、内存、BPU 利用率、tracker 耗时基线 | `/tmp` 探针（测后清理） |

**测试数据**：官方 `track_test.mp4`（先验证链路）+ 现场录制 4 路 RTSP 文件 + 车道 ROI 标定 + 少量人工标注真值【方案】。

> 注意【结论】：官方 `MOTA 80.3 / IDF1 77.3` 为 MOT17 **行人**数据集数字，**不代表本项目车辆场景**，须用现场数据重评，重点看 IDs。

## 10. 目录映射【方案】

| 目录 | 模块 | 语言 |
|---|---|---|
| `src/decode/` | RTSP 收流 + VDEC 硬解 + VPS 缩放 + 打时间戳 | C++ |
| `src/process/` | 时间槽量化 + NMS 后处理 | Python |
| `src/inference/` | YOLO11 BPU 推理（hbm_runtime） | Python |
| `src/tracker/`（新增） | ByteTrack 封装 + 每路实例 + 全局 track_id | Python |
| `src/output/` | schema 校验(8 lane_id) + 组装 + 原子写 | Python |
| `src/logger/` | 日志落盘 | Python |
| `src/common/` | 时钟、共享内存、环形缓冲、配置 | 双端 |
| `adapt/` | VPU(libmm)/VPS/BPU(libhbucp) 硬件抽象 | C++ |
| `models/` | YOLO11 `.hbm` | — |
| `config/app.yaml` | 4 路源、时间同步、lane ROI 映射、输出路径、模型 | — |
| `tests/` | 第 1–4 层测试 | Python |

## 11. 待验证项汇总（不写成结论）

1. **BPU 多核真实并行度**：4 线程绑 core 0~3 是否真并行、吞吐是否高于单线程。
2. **跨进程零拷贝**：dma-buf 句柄 + mmap 喂 `hbm_runtime` 是否免拷贝（保底：小图一次 memcpy 也极廉价）。
3. **模型输入尺寸**：4K 广角下远处小车精度 vs 速度的取舍（640/672/更大或 ROI 裁切）。
4. **合并 batch**：batch=4 HBM 编译是否可行（当前无官方证据支持）。
5. **车辆场景 ByteTrack ID 稳定性**：现场数据重评，官方数字是行人 MOT17。
6. **BPU 单帧实测时延**：用于验证 §8 时间账。

## 12. 证据来源

1. [RDK S100 硬件介绍](https://developer.d-robotics.cc/rdk_s_doc/01_Quick_start/01_hardware_introduction/01_rdk_s100/01_rdk_s100_kit)
2. [编解码文档（VPU/JPU）](https://developer.d-robotics.cc/rdk_s_doc/Advanced_development/multimedia_development/S100/codec)
3. [Model Zoo 使用说明（rdk_s 分支）](https://d-robotics.github.io/model_zoo_doc/rdk_s_guide/)
4. [hbm_runtime Python 接口手册](https://developer.d-robotics.cc/rdk_s_doc/Algorithm_Application/python-api)
5. [sunrise camera 说明（多路能力）](https://developer.d-robotics.cc/rdk_s_doc/Advanced_development/multimedia_development/S600_multimedia_application/sunrise_camera_user_guide)
6. [ByteTrack sample README](https://github.com/D-Robotics/rdk_model_zoo/blob/rdk_s/samples/vision/bytetrack/README_cn.md)
7. [ByteTrack evaluator（指标/耗时/调参）](https://github.com/D-Robotics/rdk_model_zoo/blob/rdk_s/samples/vision/bytetrack/evaluator/README_cn.md)
8. [社区：S100P BPU 多实例并发讨论](https://forum.d-robotics.cc/t/topic/35326)
9. 决策层接口文档《感知层→决策层 接口文档》（用户提供，见本地 `docs/perception-interface (2).md`）
