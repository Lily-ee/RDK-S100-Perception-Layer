# 视频解码（src/decode + adapt/hb_vdec + adapt/hb_vps）

C++ 硬解 + VPS 缩放 + 时间戳模块：4 路视频源 → 硬件解码（H.264）→ VPS 硬件缩放
→ letterbox 960×960 → FrameMeta（打时间戳）→ 输出。

## 构建

```bash
make -C src/decode        # 产物 src/decode/vdec
make -C src/decode clean
```

依赖：`/usr/hobot` 下 `libhbmem/libalog/libmultimedia`，ffmpeg 的 `libavformat/libavcodec/libavutil`。
头文件：`/usr/hobot/include/hb_media_codec.h`、`hb_mem_mgr.h`、`hbn_pfm*`（VPS PYM）。

## 运行

```bash
./src/decode/vdec --config config/app.yaml --frames 300 --out-dir /tmp/decode_out
```

- `--frames N`：每路最多解码 N 个包（不指定 = 全部）
- `--keep N`：每路写前 N 帧 4K NV12（`<name>.nv12`，调试用；不指定 = 不写）
- `--out-dir`：输出目录（默认 `output/decode`）
- `--stream ID`：只解码指定的 stream id

**默认流程（无开关）**：每路输出
- `<name>_960.nv12`：letterbox 960×960 NV12（内容 960×506 居中、上下 pad 127/UV 128）
- `<name>_meta.jsonl`：FrameMeta（stream_id / seq / buf_id / ts_capture / observed_at）

## 输入类型（config/app.yaml `video.streams`）

- `type: file`：本地 mp4/容器或裸 AnnexB 文件（当前项目 4 路 mp4）。
- `type: rtsp`（预留）：`src: "rtsp://..."`；RTSP 参数在 `config/app.yaml` 的
  `video:` 段：`transport`(tcp/udp)、`rtsp_timeout_ms`、`reconnect_ms`、
  `max_reconnects`（每次失败最大重连次数，0=无限；成功读到一包后计数清零）。代码路径已实现（libavformat 打开 + 断线重连），
  当前未接实际相机。
- `type` 字段校验：只允许 `file|rtsp`；`file` 的 src 不能是 rtsp://，`rtsp` 的 src
  必须是 rtsp://；不符 → 配置错误 rc=2。
- w/h 校验：以 `src.width()/height()` 为准；config 的 w/h 必须与视频实际尺寸一致，
  不一致 → 该路报错失败。

## 时间戳（config/app.yaml `time.capture_source`，当前设为 `decode_time`）

- **file 源**（`type: file`）且配置了 `time.video_start_epoch` 时：`ts_capture = video_start_epoch + 源 PTS`
  （如 1789342800 + PTS），把视频时间映射回 NTP epoch；RTSP 源**不**走此路径。
- 否则按 `capture_source` 逻辑：
  - 当前配置：`decode_time`（MP4 回放阶段：4 路 mp4 的 SEI 为 type 229、1 字节 payload，不含时间）。
- `sei`：从 H.264 SEI（payloadType 5, user_data_unregistered，16 字节 UUID + 8/4 字节
  epoch）解析采集时刻；**当前 4 路 MP4 的 SEI 为 type 229、1 字节 payload，不含时间**，
  因此自动回退为 CLOCK_REALTIME（解码帧回调时刻）并打印一次 warning。
- `decode_time`：直接用 CLOCK_REALTIME（帧回调时刻）。
- `rtcp_sr`：预留但尚未实现（会回退 decode_time）。
- `observed_at = floor(ts_capture / slot_ms*1e-3) * slot_ms*1e-3`（app.yaml `time.slot_ms: 80`）。
- RTSP 阶段应使用 SEI 采集时刻（相机需 NTP 同步，见 app.yaml 注释）。

## 绑核（architecture.md §5）

4 个解码线程按**流序号**（选中流的顺序 i）分别 pin 到 CPU1..4，不是按 stream id。

## 已验证事实（板端实测）

- 2026-12-17：`--frames 5`（默认流程）4 路各 `ok=1 scaled=5`、每路 6,912,000 B，
  meta 每路 5 行、seq 连续、observed_at ≤ ts_capture、槽对齐。
- 2026-12-17：4 路 300 帧默认流程 各 `scaled=300`、wall≈11.8s、每路 414,720,000 B。
- 绑核：4 个解码线程分别在 CPU1/2/3/4（taskset 实测）。
- 配置校验：w/h 不一致 → rc=1（该路失败）；type 非法/不匹配 → rc=2；
  `--scaled` 已移除（未知参数 rc=2）。
- RTSP：`rtsp://127.0.0.1:8554/north`（无服务）→ 连接被拒，报错并退出 rc=1，
  说明 RTSP 打开路径已接通。
- 4 路并行时 VPU 为单引擎串行；解码器 context 必须零初始化（vpf_context 未初始化
  会导致 hb_mm_mc_start 内 SIGSEGV）。
- MP4 输入需 AVCC→AnnexB + 前置 SPS/PPS（否则 SEQERR 00005000）。