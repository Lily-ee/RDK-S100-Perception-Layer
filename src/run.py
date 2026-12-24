#!/usr/bin/env python3
"""一键启动端到端流水线（先 main.py，后 vdec）。

用法（项目根目录）：
    python3 src/run.py [--frames N] [--config FILE] [--lanes FILE]
                       [--max-frames N] [--output PATH] [--no-build]
                       [--keep-shm]

启动顺序（关键，避免「vdec 先跑完只剩环里最后 N 帧」）：
    1) 构建 C++ 解码侧（make -C src/decode；失败则中止）
    2) 清理旧的共享内存对象 /dev/shm/zhenguan_visual_frames
    3) 先起 python3 src/main.py（后台，等共享内存有帧）
    4) 后起 ./src/decode/vdec --frames N（前台/后台）
    5) 等两者退出，汇总退出码；默认清理 shm（--keep-shm 可保留）

本脚本只做「编排」，不改变任何业务逻辑；决策层 JSON 由 main.py 原子写出。
"""
from __future__ import annotations

import argparse
import os
import signal
import subprocess
import sys
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SHM_NAME = "/zhenguan_visual_frames"          # 默认，可在 config/app.yaml 的 shm.name 改

MAIN_SCRIPT = os.path.join("src", "main.py")
VDEC_BIN = os.path.join("src", "decode", "vdec")


def _shm_name_from_config(config_path: str) -> str:
    """尽量从配置读 shm.name；读不到就用默认。"""
    try:
        import yaml  # 板端有 PyYAML
        with open(config_path, "r", encoding="utf-8") as f:
            app = yaml.safe_load(f) or {}
        name = (app.get("shm") or {}).get("name")
        if name:
            return str(name)
    except Exception:  # noqa: BLE001 - 配置读不到时保持默认
        pass
    return SHM_NAME


def _shm_dev_path(name: str) -> str:
    return "/dev/shm/" + name.lstrip("/")


def _cleanup_shm(shm_path: str) -> None:
    try:
        os.unlink(shm_path)
    except FileNotFoundError:
        pass
    except OSError:
        pass


def _terminate_all(procs) -> None:
    """terminate 所有进程并 wait 回收（避免僵尸）。"""
    for pr in procs:
        if pr is not None and pr.poll() is None:
            try:
                pr.terminate()
            except OSError:
                pass
    for pr in procs:
        if pr is None:
            continue
        try:
            pr.wait(timeout=5)
        except subprocess.TimeoutExpired:
            try:
                pr.kill()
            except OSError:
                pass
            try:
                pr.wait(timeout=5)
            except subprocess.TimeoutExpired:
                pass


def main(argv=None) -> int:
    p = argparse.ArgumentParser(description="一键启动端到端流水线（main 先起，vdec 后起）")
    p.add_argument("--frames", type=int, default=750,
                   help="vdec 每路最多解码的包数（默认 750）")
    p.add_argument("--config", default="config/app.yaml")
    p.add_argument("--lanes", default="config/lanes.yaml")
    p.add_argument("--max-frames", type=int, default=0,
                   help="main.py 累计处理帧数上限（0=不限）")
    p.add_argument("--output", default=None,
                   help="覆盖 perception.json 输出路径（默认用 config 的 output.path）")
    p.add_argument("--no-build", action="store_true",
                   help="跳过 make -C src/decode 构建")
    p.add_argument("--keep-shm", action="store_true",
                   help="结束后保留共享内存对象（默认清理）")
    args = p.parse_args(argv)

    os.chdir(ROOT)

    # 1) 构建 C++ 解码侧
    if not args.no_build:
        rc = subprocess.call(["make", "-C", "src/decode"])
        if rc != 0:
            print("[run] build failed (make -C src/decode rc=%d)" % rc, file=sys.stderr)
            return 2
    if not os.path.isfile(VDEC_BIN):
        print("[run] vdec not found: %s (run without --no-build or build it first)"
              % VDEC_BIN, file=sys.stderr)
        return 2

    # 2) 清理旧共享内存（避免读到上一次运行残留）
    shm_name = _shm_name_from_config(args.config)
    shm_path = _shm_dev_path(shm_name)
    try:
        os.unlink(shm_path)
        print("[run] removed old shm: %s" % shm_path)
    except FileNotFoundError:
        pass
    except OSError as exc:  # noqa: BLE001
        print("[run] cannot remove old shm %s: %s" % (shm_path, exc), file=sys.stderr)

    main_proc = None
    vdec_proc = None
    interrupted = False

    def _on_signal(*_a):
        nonlocal interrupted
        interrupted = True
        _terminate_all([vdec_proc, main_proc])
        # 抛 SystemExit 触发 finally 里的 shm 清理
        raise SystemExit(130)

    signal.signal(signal.SIGINT, _on_signal)
    signal.signal(signal.SIGTERM, _on_signal)

    try:
        # 3) 先起 main.py（后台）
        main_cmd = [sys.executable, MAIN_SCRIPT, "--config", args.config,
                    "--lanes", args.lanes]
        if args.max_frames:
            main_cmd += ["--max-frames", str(args.max_frames)]
        if args.output:
            main_cmd += ["--output", args.output]
        main_proc = subprocess.Popen(main_cmd)
        print("[run] started main.py (pid=%d)" % main_proc.pid)

        # 等 main 初始化（模型加载）后立刻起 vdec；main 的 open(wait_s=1.0) 兜住
        # vdec 创建 shm 的短暂时间，所以这里只等很短（避免 main 先超时）。
        time.sleep(0.5)

        # 4) 后起 vdec
        vdec_cmd = [VDEC_BIN, "--config", args.config, "--frames", str(args.frames)]
        vdec_proc = subprocess.Popen(vdec_cmd)

        vdec_rc = vdec_proc.wait()
        # vdec 结束后，main.py 会处理环里剩余帧，然后因无新帧（idle）退出
        main_rc = main_proc.wait()
    finally:
        # 任何退出路径（正常/异常/信号）都清理并回收子进程
        _terminate_all([vdec_proc, main_proc])
        if not args.keep_shm:
            _cleanup_shm(shm_path)

    if interrupted:
        return 130
    print("[run] vdec rc=%d, main rc=%d" % (vdec_rc, main_rc))
    return 0 if (vdec_rc == 0 and main_rc == 0) else 1


if __name__ == "__main__":
    sys.exit(main())
