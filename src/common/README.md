# 公共工具

解码侧(C++) 与推理侧(Python) 共享的跨进程模块。

## frame_shm（共享内存帧池 + 每路元数据环形缓冲）

- `frame_shm.h` / `frame_shm.cpp`：C++ 写端（解码侧 `src/decode/vdec` 使用）。
- `frame_shm.py`：Python 读端（推理侧 `FrameShmReader.read_latest()` 取最新帧、
  `read_since()` 按 seq 顺序消费，供跟踪逐帧处理）。`FrameShmReader.open(wait_s)`
  可轮询等待 shm 出现（默认 0=立即抛错；`main.py` 传 `wait_s=1.0`，因 main 先起时
  shm 尚由 vdec 稍后创建）。
- 字节布局与 seqlock（丢旧取新背压）协议见 `frame_shm.h` 头注释；参数来自
  `config/app.yaml` 的 `shm:` 段（`name`、`slots_per_stream`）。
- NV12 紧密打包：先 Y（frame_w×frame_h）再 UV（frame_w×frame_h/2），
  与 `Nv12FileSink` 写出的文件内容一致。

### 板上实测结论（2026-12-17）

- 编译 `g++ -O2 -std=c++17 -Wall -Wextra`：0 警告 0 错误。
- 4 路各 10 帧：读端取到 seq=9、buf_id=1（=9%8）、NV12 长 1,382,400 B，
  `observed_at ≤ ts_capture` 且按 80ms 槽对齐；`buf_id == seq % slots_per_stream`。
- 跨进程重启（不删 shm 再跑 5 帧）：seq 从 10 续起、读到 seq=14、buf_id=6，
  未返回上一次运行的陈旧帧。
- 独立对抗审查（子智能体 review-shm）结论「通过」。

### 已知残余风险

- 读端为纯 Python 普通读，无显式 acquire 屏障（aarch64 弱内存序）；写端 release
  发布 + 读端 seqlock 双读 + seq 校验 + 重试缓解。真实 RTSP 长期运行若出现偶发
  坏帧，需换带 acquire 语义的读实现（见 `frame_shm.py` 模块 docstring）。

## config（Python 配置加载）

- `config.py`：用 PyYAML 解析 `app.yaml`（shm / model / tracker / output / video.streams）
  与 `lanes.yaml`（每相机 ROI），供推理/组装侧（`src/main.py`）使用；解码侧有独立的
  C++ 解析（`src/decode/decode_config.cpp`），两者读同一份 app.yaml。
