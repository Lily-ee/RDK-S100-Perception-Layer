# 视频解码（src/decode + adapt/hb_vdec）

C++ VPU 硬解模块：4 路视频源 → `hb_mm_mc_*` 硬件解码（H.264）→ NV12 输出。

## 构建

```bash
make -C src/decode        # 产物 src/decode/vdec
make -C src/decode clean
```

依赖：`/usr/hobot` 下 `libhbmem/libalog/libmultimedia`，ffmpeg 的 `libavformat/libavcodec/libavutil`。
头文件：`/usr/hobot/include/hb_media_codec.h`、`hb_mem_mgr.h`。

## 运行

```bash
./src/decode/vdec --config config/app.yaml --frames 300 --keep 10 --out-dir /tmp/decode_out
```

- `--frames N`：每路最多解码 N 个包（不指定 = 全部）
- `--keep N`：每路写前 N 帧 NV12（0 = 全部帧；不指定 = 不写文件）
- `--out-dir`：输出目录（默认 `output/decode`）
- `--stream ID`：只解码指定的 stream id
- `--scaled`：每路输出 letterbox 960×960 NV12（`<name>_960.nv12`）与 FrameMeta
  JSONL（`<name>_meta.jsonl`，含 stream_id/seq/buf_id/ts_capture/observed_at）

输出：每路一个 `<name>.nv12`，紧密打包 NV12（Y 平面 width×height + UV 平面 width×height/2），
每帧 `width*height*3/2` 字节（4096×2160 = 13,271,040 字节）。

## 已验证事实（板端实测，2026-12-16）

- `--frames 300 --keep 10`：4 路各 `packets=300 decoded=300 written=10`，wall≈11.4s，exit 0；
  输出文件各 132,710,400 字节 = 10 × 4096×2160×3/2。
- 4 路并行时 VPU 为单引擎串行（4×~2.8s ≈ 11.3s）。
- 输入为 `.mp4`（H.264, 4096×2160）时，模块内部把 AVCC 码流转为 AnnexB 并前置 SPS/PPS；
  直接喂 mp4 包给解码器会报 `SEQERR(00005000)`（官方 demo 实测）。
- 解码器 context 必须零初始化后使用（SDK 私有字段 `vpf_context` 不在 `get_default_context` 中初始化）；
  非零会导致 `hb_mm_mc_start` 内 SIGSEGV。
## VPS 缩放 + letterbox + FrameMeta（2026-12-16 实测）

- 流程：VDEC 硬解 4096×2160 NV12 → VPS PYM（BL1 层，全幅 1024×540）→ 960×506 →
  letterbox 到 960×960（Y 内容居中，上下 pad 127 灰边；UV 独立 letterbox，pad 128）。
- letterbox 参数：ratio=min(960/H,960/W)=0.234375，content 960×506，pad_x=0，pad_y=227。
  坐标反算（960 → 原图）：x_orig=(x_960-pad_x)/ratio，y_orig=(y_960-pad_y)/ratio。
- FrameMeta：ts_capture=CLOCK_REALTIME（帧回调时刻），observed_at=floor(ts/0.08)*0.08。
- 绑核：4 个解码线程分别 pin 到 CPU1..4（pthread_setaffinity_np）。
- 实测：`--frames 5 --scaled` 4 路各 scaled=5、6,912,000 B；4 路 300 帧 scaled=300、wall≈11-12s。
