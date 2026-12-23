# 使用说明

```bash
# 一键启动（自动 make + 先 main.py 后 vdec，端到端写 /var/run/traffic-control/perception.json）
python3 src/run.py

# 单独跑推理/组装（顺序不能反：先起 main.py，再起 vdec 写共享内存；详见 src/run.md）
python3 src/main.py

# 运行测试（当前 tests/ 为空，仅 README）
pytest tests/        # 或 python3 -m pytest tests/
```

运行产物：
- 日志 → `logs/`（预留，当前代码未写日志）
- 输出 → `output/`（预留）
- 临时 → `tmp/`
- 决策层 JSON → `/var/run/traffic-control/perception.json`（`config/app.yaml` 的 `output.path`）
