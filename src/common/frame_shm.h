#ifndef SRC_COMMON_FRAME_SHM_H
#define SRC_COMMON_FRAME_SHM_H

// 解码侧(C++) 与 推理/组装侧(Python) 之间的共享内存桥
// (architecture.md §5/§6、§10)。单个 POSIX 共享内存对象，C++ 写端与
// Python 读端使用完全相同的字节布局。
//
// 布局（自底向上，offset 单位字节）：
//   [ShmHeader: 64B]
//   [stream 0: slot 0 | slot 1 | ... | slot (slots_per_stream-1)]
//   [stream 1: ...]
//   ...
//   [stream (num_streams-1): ...]
//
//   ShmHeader   = { char magic[8]="ZYVFRAME"; uint64 version=1;
//                   uint64 num_streams; uint64 slots_per_stream;
//                   uint64 frame_w; uint64 frame_h; uint64 frame_bytes;
//                   uint64 total_bytes; }                    // 64 B
//   ShmFrameMeta= { uint64 stream_id; uint64 seq; uint64 buf_id;
//                   double ts_capture; double observed_at; }  // 40 B
//   每个 slot    = { uint64 seqlock(8B) | ShmFrameMeta(40B) | NV12 像素(frame_bytes) }
//
// NV12 像素为紧密打包：先 Y 平面(frame_w*frame_h)，再 UV 平面(frame_w*frame_h/2)，
// 与 Nv12FileSink 写出的文件内容一致。
//
// 同步协议（seqlock + 丢旧取新背压，写端不阻塞）：
//   写端（每路一个解码线程）对第 seq 帧：
//     slot = seq % slots_per_stream
//     seqlock += 1              // 奇数 = 正在写
//     release 屏障
//     写 NV12 像素（先 Y 后 UV）
//     写 ShmFrameMeta{stream_id, seq, buf_id=slot, ts_capture, observed_at}
//     release 屏障
//     seqlock += 1              // 偶数 = 已完成
//   槽满覆盖最旧（丢旧取新）。slot 有效当且仅当 seqlock 非零且为偶数；
//   meta.seq 每路单调递增，用于防缓冲复用错配（读者双读 seqlock 校验）。
//
//   读端（Python）：在本路 slots 中取 meta.seq 最大、且 seqlock 偶数并
//   双读一致的槽；若最新槽正在写，回退到次新的完整槽。
//
//   跨进程重启：Open 时扫描每路现存槽的最大 seq，写端从 max+1 继续，保持 seq
//   单调，避免读端长期读到上一次运行的陈旧帧（seq 是"防缓冲复用错配"的锚）。
//   内存序：写端用 release 屏障发布；读端（纯 Python）为普通读，无显式 acquire，
//   靠 seqlock 双读 + seq 校验缓解（aarch64 弱内存序，详见 frame_shm.py）。

#include <cstdint>
#include <string>
#include <vector>

namespace zy_shm {

constexpr char kMagic[8] = {'Z', 'Y', 'V', 'F', 'R', 'A', 'M', 'E'};
constexpr uint64_t kVersion = 1;

// 64 字节、自然 8 对齐。
struct ShmHeader {
  char magic[8];
  uint64_t version;
  uint64_t num_streams;
  uint64_t slots_per_stream;
  uint64_t frame_w;
  uint64_t frame_h;
  uint64_t frame_bytes;
  uint64_t total_bytes;
};
static_assert(sizeof(ShmHeader) == 64, "ShmHeader must be 64 bytes");

// 40 字节、自然 8 对齐。
struct ShmFrameMeta {
  uint64_t stream_id;
  uint64_t seq;
  uint64_t buf_id;
  double ts_capture;
  double observed_at;
};
static_assert(sizeof(ShmFrameMeta) == 40, "ShmFrameMeta must be 40 bytes");

// 48 字节头部，之后紧跟 frame_bytes 的 NV12 像素。
struct ShmSlot {
  uint64_t seqlock;
  ShmFrameMeta meta;
};
static_assert(sizeof(ShmSlot) == 48, "ShmSlot must be 48 bytes");

// 整个共享内存对象的总字节数。
uint64_t TotalSize(uint64_t num_streams, uint64_t slots_per_stream,
                   uint64_t frame_bytes);

// 写端（C++ 解码进程）。一个对象映射整块区域；每个解码线程只写自己那一路
// 的 slots，因此对不同 stream_id 并发调用 Write() 无需加锁。
class FrameShmWriter {
 public:
  FrameShmWriter() = default;
  ~FrameShmWriter() { Close(); }
  FrameShmWriter(const FrameShmWriter&) = delete;
  FrameShmWriter& operator=(const FrameShmWriter&) = delete;

  // 打开（不存在则创建）共享内存对象并 mmap；新建时清零并写头部。
  bool Open(const std::string& name, uint64_t num_streams,
            uint64_t slots_per_stream, uint64_t frame_w, uint64_t frame_h);
  void Close();

  // 把一帧写入 stream_id 那一路的第 (seq % slots_per_stream) 号槽。
  // y / uv 为紧密打包平面：y 大小 frame_w*frame_h，uv 大小 frame_w*frame_h/2
  // （NV12）。失败返回 false，永不阻塞。
  bool Write(uint64_t stream_id, uint64_t seq, double ts_capture,
             double observed_at, const uint8_t* y, const uint8_t* uv);

  uint64_t frame_bytes() const { return frame_bytes_; }
  uint64_t slots_per_stream() const { return slots_per_stream_; }
  // 打开时扫描到的每路恢复起点 seq（= 现存最大 seq + 1），用于跨进程重启保持
  // seq 单调。
  uint64_t resume_seq(uint64_t stream_id) const {
    return stream_id < resume_seq_.size() ? resume_seq_[stream_id] : 0;
  }
  bool is_open() const { return base_ != nullptr; }
  const std::string& error() const { return error_; }

  // 按名字删除共享内存对象（运行结束后的清理）。
  static void Unlink(const std::string& name);

 private:
  uint8_t* base_ = nullptr;
  uint64_t frame_bytes_ = 0;
  uint64_t frame_w_ = 0;
  uint64_t frame_h_ = 0;
  uint64_t num_streams_ = 0;
  uint64_t slots_per_stream_ = 0;
  std::vector<uint64_t> resume_seq_;
  int fd_ = -1;
  std::string name_;
  std::string error_;
};

}  // namespace zy_shm

#endif  // SRC_COMMON_FRAME_SHM_H
