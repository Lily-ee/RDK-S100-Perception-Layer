# 部署与环境搭建

## 依赖

- 系统：Ubuntu (RDK, aarch64)
- Python3 + 必要依赖
- HB SDK / BPU / VPU 运行库（按板端型号）

## 步骤

1. 安装驱动补丁（如需要）：见 `patches/`。
2. 配置环境变量与 SDK 路径：见 `adapt/`。
3. 放置模型文件到 `models/`。
4. 编辑 `config/app.yaml`。
5. 运行：`python3 src/run.py`（一键启动，自动 make + 先 main.py 后 vdec，端到端写 perception.json）。
   首次运行若 `/var/run/traffic-control` 不存在，需先 `sudo mkdir -p /var/run/traffic-control && sudo chown -R sunrise:sunrise /var/run/traffic-control`。

（待补充具体型号与版本）
