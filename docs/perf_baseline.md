# 性能基线（硬件资源监控）

> 本文档记录 **端到端流水线在板端的硬件资源占用基线**，以及监控工具的使用方法。
> 基线基于 `main`（`965882b`）实测。仅写有实测证据支撑的结论。

---

## 1. 监控工具

板端已装（`/usr/hobot/bin/`，`PATH` 可达）：

| 工具 | 作用 |
|---|---|
| `hrt_ucp_monitor` | 硬件 IP 占用率（BPU/DSP/VPU/JPU/GDC/STITCH/PYM/ISP）+ ION 内存 + 进程内存 RSS/HBMEM |
| `hrut_ddr` | DDR 读写带宽（AXI 总线，MiB/s），**需 sudo** |

官方文档：
- [hrt_ucp_monitor 工具介绍](https://developer.d-robotics.cc/oe_s_doc/guide/ucp/ucp_tools/ucp_monitor.html)
- [板端资源评估](https://developer.d-robotics.cc/oe_s_doc/guide/model_deployment/board_resource_evaluation.html)

### 1.1 `hrt_ucp_monitor` 用法

```bash
hrt_ucp_monitor -b -d 1000 -t 180          # 批处理, 每 1000ms 刷, 跑 180 秒
hrt_ucp_monitor -b -e bpu,vpu -t 60        # 只看 BPU+VPU
hrt_ucp_monitor -b > ucp_monitor.txt 2>&1  # 重定向到文件
```
参数（`-h` 实测）：`-b` 批处理、`-d <ms>` 刷新间隔 [100,10000]（默认 1000）、`-f <n>` BPU/DSP
每秒采样 [10,1000]（默认 500）、`-t <秒>` 运行时长、`-n <次数>` 最大刷新次数、
`-e <iplist>` 指定 IP（`bpu,dsp,gdc,stitch,pym,isp,jpu,vpu`）。

输出块示例：
```
|            IP            %LOADING              |
|           BPU0              10.0               |
|           DSP0              0.0                |
|           VPU0             50.0                |
| ION Info                                       |
|                  total     used     free        |
| cma_reserved      1.0G    16.9M  1007.1M        |
| ion_cma         512.0M    12.8M   499.3M        |
| carveout        512.0M     2.0M   509.3M        |
| Process Mem Info                               |
|       PID  PROC                 RSS    HBMEM    |
```

### 1.2 `hrut_ddr` 用法

```bash
sudo hrut_ddr -t "all" -p 1000000 -n 1 -N 180 > ddr.txt 2>&1
```
- `-t "all"` 监控范围（all/ vdo/cam/bpu/cpu …）；`-p 1000000` 采样周期(us)；`-n 1` 每周期采样数；
- `-N 180` 总表数（**≈秒**：本次实测 `-N 180` 产生 181 行、Elapsed 到 180999ms，由此换算）；
  **需要 sudo**（非 root 报 `Open failed!`，实测 exit 255）；
- 输出：`Elapsed time[...] ... Read| 4319|4317 ... Write| 4465|4463 ...`（MiB/s）。

---

## 2. 本次实测（`--frames 1400`，4 路，端到端）

**运行方式**：`python3 src/run.py --frames 1400`（≈112s；north/south/west 1400 帧 @12.5fps，
east 1400 帧 @25fps），期间并行跑 `hrt_ucp_monitor -b -d 1000 -t 180` 与
`sudo hrut_ddr -t all -p 1000000 -n 1 -N 180`。

**跑的结果**：
```
stream=0/2/3 wall=112.7s, stream=1(east) wall=56.7s
processed=5590 frames, emitted=1225, detections=16205
[run] vdec rc=0, main rc=0
```
（`processed=5590` = 4 路×1400 中 main.py 实际处理的帧数；**少于 4×1400 的原因是共享内存环
`slots_per_stream=8` 的「丢旧取新」**（本次测量时槽数为 8；现为 12，见 `config/app.yaml`）
（`src/common/frame_shm.py` 注释「已被覆盖的旧帧…自然读不到」）——
main.py 消费速度跟不上时，被覆盖的旧帧读不到。**不是**因为 east 25fps。）

### 2.1 VPU / BPU 占用率（hrt_ucp_monitor，112 个 1s 样本）

| 指标 | min | avg | max |
|---|---|---|---|
| **VPU0 %LOADING** | 32.0 | **44.3** | **57.7** |
| **BPU0 %LOADING** | 0.0 | **11.2** | **15.2** |

- VPU 平均 44.3%、峰值 57.7%（峰值对应 I 帧轮次）；**余量：按峰值 42.3%、按平均 55.7%**。
- BPU 平均 11.2%、峰值 15.2%（YOLO11 推理，单帧约 7ms × 50 帧/s）；**余量：按峰值 84.8%、按平均 88.8%**。

### 2.2 ION 内存（hrt_ucp_monitor 口径）

| heap | used（稳定值） | 池容量 |
|---|---|---|
| cma_reserved | **16.9 MB** | 1.0 GB |
| ion_cma | **12.8 MB** | 512 MB |
| carveout | **12.7 MB → 2.0 MB**（结束回落） | 512 MB |

`hrt_ucp_monitor` 视角下三项 used 稳定值之和 ≈ **42.4 MB**（16.9 + 12.8 + 12.7），三个 heap 是**各自独立的池**
（容量分别为 1.0G / 512M / 512M）——相比池容量，占用很小、池子几乎全空。
注：`ion_cma` 与 `carveout` 的末 2 个样本回落为 0.0M / 2.0M（运行结束释放）。

### 2.3 DDR 带宽（hrut_ddr，181 个 1s 样本）

| 方向 | min | avg | max |
|---|---|---|---|
| Read (MiB/s) | 10 | **2387** | **4644** |
| Write (MiB/s) | 2 | **2259** | **4675** |

- 峰值 ~4.6 GB/s（读/写），均值 ~2.3 GB/s。板端 DDR 上限本次未采集（需查板卡规格）。

---

## 3. 两种 ION 统计口径的差异（重要，避免误读）

| 工具/来源 | 读数 | 说明 |
|---|---|---|
| **`hrt_ucp_monitor`** | cma_reserved used **16.9M** / ion_cma **12.8M** / carveout **2M**（本次实测） | 应用侧可控的 ION 占用 |
| **内核 debugfs** `/sys/kernel/debug/ion/heaps/*` | 空载 cma_reserved `total=56,492,032`（≈54MB） | **含内核驱动/内核模块（modprobe 的 ispstat/vpu 等）的分配**（空载 allocations 明细里全是 `modprobe`/`Xorg`，无 vdec） |

**⚠ 纠正一个之前的错误结论**：曾据「debugfs 运行中 cma_reserved total≈970MB」推断
「cma_reserved 只剩 54MB、加到 8 会 OOM」——**这个说法不成立（且该运行中数字无法复核）**：
- 所引「运行中 `total=1,016,987,648`（≈970MB）」**无存档快照/日志可查**（`/tmp/perf_200/` 里没有
  该快照，仓库/git 历史也无）——**不应作为依据引用**。
- 空载 cma_reserved 实测 `total=56,492,032 B`（≈54MB，`client` 行之和恰等于 total，
  无重复），**空闲 ~970MB**。
- debugfs 口径的 `total` **不是“vdec 4 路占用”**：它含内核驱动（modprobe/ispstat/vpu）
  的分配；且「client 行重复统计」的说法仅在运行期观察到、无快照佐证，**不作结论**。
- `hrt_ucp_monitor` 口径下三项 used 之和 ≈ 42.4MB、池容量（1G/512M/512M）几乎全空。

**结论**：**不能**用 debugfs 的 `total` 直接判定「剩余内存」；判断内存预算应看
`hrt_ucp_monitor` 的 ION Info（两种口径不同，需分别记录；debugfs 仅供参考其 client 明细）。

---

## 4. 基线结论 / 后续建议

| 问题 | 结论（基于本次实测） |
|---|---|
| VPU 是否瓶颈？ | 否：avg 44.3%、peak 57.7%（余量：按峰值 42.3% / 按平均 55.7%） |
| BPU 是否瓶颈？ | 否：avg 11.2%、peak 15.2%（余量：按峰值 84.8% / 按平均 88.8%） |
| 内存（ION）够不够？ | `hrt_ucp_monitor` 口径三项 used 之和 ≈ 42.4MB，池容量几乎全空；本次 `packets=decoded=scaled=1400/路`（**无丢帧**）。**结论：暂无需扩展缓冲**（`kNoBuffer` 未单独计数，见下）。 |
| 是否需要扩 `bitstream_buf_count`/`frame_buf_count`？ | 本次结果：4 路各 1400 帧 `decoded=1400`（每路无丢帧）、VPU/BPU 有余量、ION 占用小 → **暂不需要**；若未来负载增大/短 GOP 再评估（须以 `hrt_ucp_monitor` 口径 + 实测为准）。 |
| 24 小时稳定？ | **未验证**。本次仅 ~112s。VPU/BPU 余量充足、ION 用量小 → 短期健康，**24h 需长跑验证**（建议用同样的监控脚本，注意 `hrt_ucp_monitor -t` 与 `hrut_ddr -N` 要设长）。 |

**产物位置**（保留）：`/tmp/perf_200/`（`run.log`、`ucp_monitor.txt`、`ddr.txt`）。

> 备注：本次 `hrt_ucp_monitor` 采样为 1s 粒度（`-d 1000`），**I 帧轮次的瞬时峰值可能未被
> 1s 平均完全捕捉**（峰值 57.7% 可能略低于真实瞬时值）；这一点本次未进一步测量。

**关于 `kNoBuffer` 计数**：代码里 `HbVdec::Feed` 会返回 `kNoBuffer`（`adapt/hb_vdec.cpp`），
但 `src/decode/main.cpp` 的 Feed 循环**对 kNoBuffer 是静默重试（不计数、不打印）**。
本次 `run.log` 中无 kNoBuffer 相关行，**因此无法从本次实测得出「kNoBuffer=0」的结论**
（可依据的只有 `packets=decoded=scaled=1400/路` 即无丢帧）。如需量化 kNoBuffer，需加计数/日志。
