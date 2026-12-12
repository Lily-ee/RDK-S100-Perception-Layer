"""流水线编排：解码 -> 图像处理 -> 图像识别 -> 输出文件 -> 日志落盘。"""


class Pipeline:
    """占位实现，后续串联各模块。"""

    def run(self):
        raise NotImplementedError
