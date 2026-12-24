# 一键启动（src/run.py）

一键启动端到端流水线：**先起 `main.py`（推理/组装），后起 `vdec`（解码）**。
参数、退出码、常见问题见下文。

## 用法

项目根目录执行：

```bash
python3 src/run.py                # 默认每路 750 帧；自动构建、自动清旧 shm
```

可选参数：

| 参数 | 默认 | 说明 |
|------|------|------|
| `--frames N` | `750` | `vdec` 每路最多解码的包数 |
| `--config FILE` | `config/app.yaml` | 主配置 |
| `--lanes FILE` | `config/lanes.yaml` | 车道 ROI 配置 |
| `--max-frames N` | `0`（不限） | `main.py` 累计处理帧数上限 |
| `--output PATH` | 用 config 的 `output.path` | 覆盖 `perception.json` 输出路径 |
| `--no-build` | 关 | 跳过 `make -C src/decode` |
| `--keep-shm` | 关 | 结束后保留共享内存对象（默认清理） |

## 启动顺序（为什么）

```
1) make -C src/decode         # 构建（失败则中止）
2) 删除 /dev/shm/zhenguan_visual_frames   # 清掉上次残留
3) 起 main.py（后台）         # 等共享内存有帧
4) 起 vdec --frames N（后）   # 写共享内存；main 边读边处理
5) vdec 结束后，main 处理完环内剩余帧，超时无新帧自动退出
```

**为什么必须 main 先起**：共享内存环每路只有 `slots_per_stream`（当前 12）槽（丢旧取新）。若 vdec 先跑完，
环里只剩每路最后 12 帧，`main.py` 只能处理 48 帧（8 槽时实测 `processed=32`；12 槽未单独实测）；main 先起
则能逐帧读取，不会只拿到尾部。

## 退出码

- `0`：vdec 与 main 都正常退出
- `1`：其一非 0（见终端各自输出）
- `2`：构建失败 / `vdec` 不存在 / 配置错误
- `130`：被 Ctrl-C 中断（会 terminate 两个子进程）

## 输出

- 决策层 JSON：`config/app.yaml` 的 `output.path`
  （默认 `/var/run/traffic-control/perception.json`，原子写）
- 该目录需有写权限；首次运行可能需：
  `sudo mkdir -p /var/run/traffic-control && sudo chown -R sunrise:sunrise /var/run/traffic-control`

## 常见问题

| 现象 | 原因 / 处理 |
|------|-------------|
| `PermissionError: /var/run/traffic-control` | 目录不存在或无写权限，按上面命令创建并授权 |
| `processed=` 帧数很少（如 32） | vdec 先跑完、环只剩尾部；用 `src/run.py` 让 main 先起 |
| 共享内存残留 | 默认会自动清；手动 `rm -f /dev/shm/zhenguan_visual_frames` |
| make 失败 | 检查 `/usr/hobot` SDK 与 g++；可先手动 `make -C src/decode` 看报错 |

## 与 `src/README.md` 的关系

完整架构、数据流转、时间戳链路、模块职责见 `src/README.md`；本文件只讲一键启动。
