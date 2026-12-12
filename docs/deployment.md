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
5. 运行：`python3 src/main.py`。

（待补充具体型号与版本）
