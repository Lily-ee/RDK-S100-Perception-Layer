# 交接文档：感知层 · 阶段一（解码侧）已完成

> ⚠ **时效说明（2026-12-23）**：本文档是**阶段一的快照**（当时 HEAD `e474b93`），
> 文中「❌ 未做」「下一步」「`buf_id` 恒 0」等描述**已过时**——共享内存桥、YOLO11 推理、
> ByteTrack、车道映射、组装+原子写、一键启动 `src/run.py` 等**均已实现并合入 `main`**。
> **最新状态以 `src/README.md` 为准**；本文档保留作阶段一历史记录。

> 面向下一位接管本项目的智能体。遵循仓库根目录 `AGENTS.md`（所有工作一律在板端、
> 先审批后写入、改完独立对抗审查再提交、走新分支、临时文件放 `/tmp` 测后清理、结论附证据）。
> 本文档中“结论”均附板端实测证据；【方案/待验证】按架构文档约定。

## 0. 一句话

> 说明：e474b93 提交说明里的“按用户确认”指本会话中用户明确要求把 time.capture_source 设为
> decode_time（对话记录不在仓库内，无法入库引用）。

解码侧（C++ 进程）已完成并合并到 `main`（HEAD `e474b93`）：
**4 路视频 → VPU 硬解 4K → VPS 硬件缩放 → letterbox 960×960 → FrameMeta 时间戳（80ms 槽）→ 输出文件**。
**下一步是按 architecture.md §5/§6 做「共享内存帧池 + 每路元数据环形缓冲」（`src/common`）**，让解码侧把 960×960 帧 + FrameMeta 交给 Python 推理/组装侧。

## 1. 环境与板端

- 板端：`ssh -i C:\Users\Administrator\.ssh\id_ed25519_rdk sunrise@192.168.0.115`（密码 sunrise）。
- 项目：`/home/sunrise/ZhengYuan_Visual`，分支 `main`，工作区干净。
- 板端：RDK S100（aarch64，6×A78AE），`/usr/hobot` SDK（`hb_media_codec` / `hb_mem_mgr` /
  `hbn_vpf`(PYM) 头文件与库），系统 ffmpeg 4.4.2（libavformat 58.76.100）。
- 模型：`models/ftbdd_960_bigcal_nash_e_960x960_nv12.hbm`（6,492,344 B，车辆检测 3 类
  car/bus/van；输入 960×960 NV12 双平面 images_y(1,960,960,1)+images_uv(1,480,480,2)；
  输出 [1,7,18900] INT16，4 框(cx,cy,w,h)+3 类概率；无内置 NMS；conf 0.35/iou 0.40。
  模型细节来源：本地 `模型ftbdd_960_bigcal说明.md`（未入库），classes/scale 等需板上实测确认。
  models 路径被 `.gitignore` 忽略（不入库，板端已存在）。
- 4 路视频素材：`video/20260914/{north,east,south,west}0914.mp4`（H.264 Baseline 4096×2160，avg 12.5fps）。

## 2. 已完成模块（`src/decode/` + `adapt/`）

| 文件 | 职责 |
|---|---|
| `adapt/hb_vdec.{h,cpp}` | VPU 硬解封装（`hb_mm_mc_*`）。context 必须零初始化（`new media_codec_context_t()`）；Feed 三态 kOk/kNoBuffer/kFatal；Drain 5ms 轮询；位流缓冲取 max(frame_bytes, 10MiB)（4K 帧时 = 10,632,192 B）。 |
| `adapt/hb_vps.{h,cpp}` | VPS（PYM hbn_vnode）全幅缩放：4096×2160 → 960×506，选 BL1 层（1024×540 全幅 region → out 960×506，**无裁剪**）；输入 staging graphic buf memcpy。 |
| `src/decode/stream_source.{h,cpp}` | 输入源：MP4 容器（AVCC→AnnexB + 每包前置 SPS/PPS）、裸 AnnexB 文件、**RTSP（OpenRtsp，libavformat `rtsp_transport/stimeout/max_delay` + 重连）**。 |
| `src/decode/letterbox.{h,cpp}` | letterbox 参数（4096×2160→960：ratio 0.234375，content 960×506，pad_x 0，pad_y 227）与 960×960 合成（Y pad 127；UV 独立 letterbox pad 128）；坐标反算 `x_orig=(x-pad_x)/ratio`。 |
| `src/decode/frame_meta.h` | `FrameMeta{stream_id,seq,buf_id,ts_capture,observed_at}` + `QuantizeToSlot`（80ms 槽）。 |
| `src/decode/sei_time.{h,cpp}` | 解析 H.264 SEI 采集时刻（payloadType 5 user_data_unregistered，16B UUID+8/4B epoch）。**当前 mp4 的 SEI 不含时间**。 |
| `src/decode/decode_config.{h,cpp}` | 解析 config/app.yaml：`video.streams`、`video.transport/rtsp_timeout_ms/reconnect_ms/max_reconnects`、`time.capture_source/slot_ms`；type 校验。 |
| `src/decode/frame_sink.{h,cpp}` | NV12 紧密打包写文件。 |
| `src/decode/main.cpp` | 入口：4 路各一线程（按流序号 i 绑 CPU1..4）；默认流程做 解码→VPS→letterbox→960×960 文件 + FrameMeta JSONL。 |
| `src/decode/Makefile` | 构建 `src/decode/vdec` |

### 运行（板端，项目根目录）

```bash
make -C src/decode
./src/decode/vdec --config config/app.yaml --frames 300 --out-dir /tmp/decode_out
```
参数：`--frames N`（每路包数，默认全部）、`--keep N`（额外写前 N 帧 4K NV12，调试）、`--out-dir DIR`、`--stream ID`。
默认输出（无开关）：`<name>_960.nv12`（960×960 letterbox NV12，1,382,400 B/帧）+ `<name>_meta.jsonl`（每帧一行 FrameMeta）。

### 配置要点（config/app.yaml）

- `time.capture_source: decode_time`（**当前设定**，见下）；`time.slot_ms: 80`。
- `video.streams`：4 路 `type: file` + mp4，w/h 4096×2160（必须与实拍一致，否则该路报错）。
- RTSP 预留：`video.transport: tcp`、`rtsp_timeout_ms: 3000`、`reconnect_ms: 1000`、`max_reconnects: 5`；
  `type: rtsp` + `src: "rtsp://..."` 即可（示例注释在 streams 下方）。
- `model:` 段仍是 TODO 占位（path/classes 待填，input 960×960 已对）；下一阶段填实际模型路径
  `models/ftbdd_960_bigcal_nash_e_960x960_nv12.hbm` 与 `classes: [car,bus,van]`。

## 3. 已验证事实（板端实测，2026-12-16/17）

- 默认流程 `--frames 5`：4 路 `ok=1 scaled=5`，每路 6,912,000 B（=5×960×960×1.5），meta 5 行，
  seq 连续、`observed_at ≤ ts_capture`、按 `observed_at=floor(ts_capture/slot)*slot` 对齐到 slot。
  复现：`./src/decode/vdec --config config/app.yaml --frames 5 --out-dir /tmp/<dir>`。
  **注意**：`slot_ms=80` 是 4K@12.5 的设计帧周期（时钟槽）；MP4 回放时 decode 时刻间隔是实测
  ≈10~30ms（非 12.5fps 节拍），所以“同槽同 observed_at”是槽机制而非回放帧间隔的实测结论。
- 4 路 300 帧（复测 11.59s）：各 `scaled=300`，wall≈11.8s，每路 414,720,000 B。
- 4 路解码线程绑核：`taskset -cp` 实测一次性采样中 4 个线程分别在 CPU1/2/3/4
  （命令：后台运行 `vdec --frames 300`，`for t in /proc/<pid>/task/*; do taskset -cp $t; done`）。
- 配置校验（实测）：w/h 与视频不符 → 该路 ok=0、汇总 rc=1（其余路仍 ok=1）；
  type 非法或与 src 不匹配 → rc=2（config error）；`--scaled` 已移除（未知参数 rc=2）。
- RTSP 预留：假 URL `rtsp://127.0.0.1:8554/north` → Connection refused，open 失败 rc=1；
  **重连路径（ReconnectRtsp）尚未在真机/长连接上验证**。
- **SEI 事实**：4 路 MP4 有 SEI NAL，但 payloadType=229、payload 仅 1 字节，各路口值不同且每帧递增 2
  （north 首帧 09→11→…，east 93→95→…，south 1b→1d→…，west 2a→2c→…），**不含采集时刻**；
  `capture_source: sei` 会回退 decode_time 并 warning。因此当前把 `capture_source` 设为 `decode_time`。
  （真机 RTSP 相机若按 SEI 带 epoch 时间，改回 `sei` 即可。）
- 已知坑（改代码时务必看）：
  - MP4 直接喂解码器报 `SEQERR(00005000)` → 必须 AVCC→AnnexB + 前置 SPS/PPS（已做）。
  - `media_codec_context_t` 必须零初始化（`vpf_context` 未初始化 → `hb_mm_mc_start` SIGSEGV）。
  - PYM 缩放的 UV 行 stride 与 Y 相同（用 content_stride，不能用 vstride）——曾导致画面偏灰/错色。
  - PYM `set_attr` 要求：oSrc 层不能直接 960×506（-983049）；必须选金字塔层（本实现 BL1 1024×540 → 960×506）。
  - 根分区 45G：不要全量写 960/4K 文件；测试用 `--frames N`，测后清理 /tmp。

## 4. 架构现状对照（architecture.md）

| 架构项 | 状态 |
|---|---|
| §5 C++ 解码线程：RTSP→VDEC硬解(4K)→VPS缩放→打时间戳 | ✅ 已实现（RTSP 代码/配置预留，当前用 mp4；绑核 CPU1..4；默认打时间戳） |
| §5 共享内存帧池 + 每路元数据环形缓冲（`src/common`） | ❌ **未做 → 下一步** |
| §5 Python 推理线程（YOLO11 hbm_runtime）/ ByteTrack / 车道映射 / 测速 / 下游占用 / 组装 | ❌ 未做 |
| §5 输出线程（schema 校验 + 原子写 perception.json + 日志） | ❌ 未做 |
| §6 FrameMeta（stream_id,seq,buf_id,ts_capture,observed_at） | ✅ 结构 + 80ms 槽已有；`buf_id` 恒 0（等共享内存帧池） |
| §10 `src/common`（时钟、共享内存、环形缓冲、配置，双端） | ❌ 未做 |
| §9 测试分层（tests/） | ❌ 未做 |

## 5. 下一步（交给下一个智能体）

按 architecture.md §5/§6，当前 **C++ 解码侧 → Python 推理侧** 之间的桥还没做。下一步是：

**「共享内存帧池 + 每路元数据环形缓冲」（`src/common`，C++/Python 双端）**

- `src/common` 实现：dma-buf 帧池（NV12 960×960，dma-buf 句柄 + mmap，供 Python `hbm_runtime`/`hbn_vnode` 零拷贝喂 BPU；
  架构 §11-2 待验证，保底小图一次 memcpy） + 每路 `FrameMeta` 环形缓冲（含 stream_id, seq, buf_id, ts_capture, observed_at）。
- 解码侧 `src/decode/main.cpp` 把现在的「写文件」输出换成「写共享内存帧池 + 环形缓冲」；
  FrameMeta.buf_id 指向帧池槽位。背压策略：丢旧取新（不阻塞解码线程）、seq 防缓冲复用错配。
- 架构 §5 其它点：CPU0 主控/时钟（配置、背压/丢帧、生命周期）；Python 推理线程绑 CPU5；
  ByteTrack 每路独立实例且 `track_id` 全局唯一（`(index+1)*1e8` 偏移）；`PerceptionFrame` 组装后
  由 CPU0 输出线程 schema 校验 + 原子写 `perception.json`（见 docs/perception 接口契约）。
- Python 侧（`src/inference/` + `src/tracker/` + `src/output/`）按 §5 串行基线接入：取帧 → hbm_runtime 推理 → NMS → ByteTrack → lane/speed → downstream → 组装 PerceptionFrame → 原子写。
- 需要先确认/对齐：模型 `config/app.yaml model.path/classes`（hbm 已在 models/），输出反量化参数（模型说明：per-tensor scale≈0.02914, zero_point=0，输出 [1,7,18900]，cxcywh，conf 0.35/iou 0.40）。
- 先看 `src/decode/README.md`、`docs/architecture.md` §5/§6、`docs/models.md`、交接说明 `docs/handover_perception_phase1.md`（本文）。

## 6. 未决/待确认

- 旧分支 `feat/decode`、`feat/config`、`feat/architecture-doc` 已被 main 包含/合入（fast-forward），可择机删除。
- 本文档 `docs/handover_perception_phase1.md` 为新增交接文档；`docs/models.md` 仍是占位，模型信息暂以本文档/本地说明为准。

- `capture_source: rtcp_sr` 目前是静默回退 decode_time（只有 `sei` 会解析 SEI）；若要用 RTCP SR 时间需实现后再设。

- RTSP 真机参数（相机 URL、SEI 时间格式、是否 NTP 同步）需现场确认后才把 `capture_source` 改回 `sei`。
- 共享内存帧池的 dma-buf 零拷贝路径（§11-2）需板上探头验证，保底小图 memcpy。
- 模型输出后处理/坐标反算需要按模型说明实现（坐标在 960 输入空间，用 letterbox 的 ratio/pad_x/pad_y 反算回 4096×2160；`x_orig=(x-pad_x)/ratio, y_orig=(y-pad_y)/ratio`；ROI 坐标基准已改为 4K(4096×2160)）。