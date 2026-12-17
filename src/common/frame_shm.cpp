#include "src/common/frame_shm.h"

#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cstring>

namespace zy_shm {

uint64_t TotalSize(uint64_t num_streams, uint64_t slots_per_stream,
                   uint64_t frame_bytes) {
  return sizeof(ShmHeader) +
         num_streams * slots_per_stream * (sizeof(ShmSlot) + frame_bytes);
}

namespace {

// 返回 stream_id 那一路第 slot 号槽的字节地址。
uint8_t* SlotBase(uint8_t* base, uint64_t stream_id, uint64_t slot,
                  uint64_t slots_per_stream, uint64_t frame_bytes) {
  const uint64_t stride = sizeof(ShmSlot) + frame_bytes;
  const uint64_t off =
      sizeof(ShmHeader) + (stream_id * slots_per_stream + slot) * stride;
  return base + off;
}

}  // namespace

bool FrameShmWriter::Open(const std::string& name, uint64_t num_streams,
                          uint64_t slots_per_stream, uint64_t frame_w,
                          uint64_t frame_h) {
  Close();
  if (name.empty() || name[0] != '/') {
    error_ = "shm name must start with '/'";
    return false;
  }
  if (num_streams == 0 || slots_per_stream == 0 || frame_w == 0 ||
      frame_h == 0 || (frame_w % 2) != 0 || (frame_h % 2) != 0) {
    error_ = "invalid shm parameters";
    return false;
  }
  frame_w_ = frame_w;
  frame_h_ = frame_h;
  frame_bytes_ = frame_w * frame_h * 3 / 2;
  num_streams_ = num_streams;
  slots_per_stream_ = slots_per_stream;
  name_ = name;

  const uint64_t total = TotalSize(num_streams, slots_per_stream, frame_bytes_);
  const int fd = ::shm_open(name.c_str(), O_RDWR | O_CREAT, 0666);
  if (fd < 0) {
    error_ = "shm_open failed";
    return false;
  }
  if (::ftruncate(fd, static_cast<off_t>(total)) != 0) {
    error_ = "ftruncate failed";
    ::close(fd);
    return false;
  }
  void* p = ::mmap(nullptr, total, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
  if (p == MAP_FAILED) {
    error_ = "mmap failed";
    ::close(fd);
    return false;
  }
  fd_ = fd;
  base_ = static_cast<uint8_t*>(p);

  ShmHeader* h = reinterpret_cast<ShmHeader*>(base_);
  const bool ours = (std::memcmp(h->magic, kMagic, sizeof(kMagic)) == 0) &&
                    h->version == kVersion && h->num_streams == num_streams &&
                    h->slots_per_stream == slots_per_stream &&
                    h->frame_w == frame_w && h->frame_h == frame_h &&
                    h->frame_bytes == frame_bytes_ && h->total_bytes == total;
  if (!ours) {
    // 认领（或重建）该区域：清零并写入头部。
    std::memset(base_, 0, total);
    std::memcpy(h->magic, kMagic, sizeof(kMagic));
    h->version = kVersion;
    h->num_streams = num_streams;
    h->slots_per_stream = slots_per_stream;
    h->frame_w = frame_w;
    h->frame_h = frame_h;
    h->frame_bytes = frame_bytes_;
    h->total_bytes = total;
  }

  // 跨进程重启保持 seq 单调：每路从现存最大 seq + 1 继续（跳过未写/写中槽）。
  resume_seq_.assign(num_streams, 0);
  for (uint64_t s = 0; s < num_streams; ++s) {
    uint64_t hi = 0;
    for (uint64_t k = 0; k < slots_per_stream; ++k) {
      ShmSlot* slot = reinterpret_cast<ShmSlot*>(
          SlotBase(base_, s, k, slots_per_stream, frame_bytes_));
      const uint64_t sl = __atomic_load_n(&slot->seqlock, __ATOMIC_ACQUIRE);
      if (sl == 0 || (sl & 1)) continue;  // 未写过 / 崩溃遗留的写中槽
      const uint64_t next = slot->meta.seq + 1;
      if (next > hi) hi = next;
    }
    resume_seq_[s] = hi;
  }
  return true;
}

void FrameShmWriter::Close() {
  if (base_ != nullptr) {
    ::munmap(base_, TotalSize(num_streams_, slots_per_stream_, frame_bytes_));
    base_ = nullptr;
  }
  if (fd_ >= 0) {
    ::close(fd_);
    fd_ = -1;
  }
}

bool FrameShmWriter::Write(uint64_t stream_id, uint64_t seq, double ts_capture,
                           double observed_at, const uint8_t* y,
                           const uint8_t* uv) {
  if (!is_open() || stream_id >= num_streams_ || y == nullptr || uv == nullptr) {
    return false;
  }
  const uint64_t slot = seq % slots_per_stream_;
  uint8_t* sb = SlotBase(base_, stream_id, slot, slots_per_stream_, frame_bytes_);
  ShmSlot* s = reinterpret_cast<ShmSlot*>(sb);
  uint8_t* pixels = sb + sizeof(ShmSlot);

  // seqlock 写：置奇数（正在写）→ 写像素与 meta → 置偶数（完成）。
  const uint64_t cur = __atomic_load_n(&s->seqlock, __ATOMIC_RELAXED);
  __atomic_store_n(&s->seqlock, cur + 1, __ATOMIC_RELAXED);
  __atomic_thread_fence(__ATOMIC_RELEASE);

  const uint64_t y_bytes = frame_w_ * frame_h_;
  std::memcpy(pixels, y, y_bytes);
  std::memcpy(pixels + y_bytes, uv, frame_bytes_ - y_bytes);

  s->meta.stream_id = stream_id;
  s->meta.seq = seq;
  s->meta.buf_id = slot;
  s->meta.ts_capture = ts_capture;
  s->meta.observed_at = observed_at;

  __atomic_thread_fence(__ATOMIC_RELEASE);
  __atomic_store_n(&s->seqlock, cur + 2, __ATOMIC_RELEASE);
  return true;
}

void FrameShmWriter::Unlink(const std::string& name) {
  if (!name.empty()) ::shm_unlink(name.c_str());
}

}  // namespace zy_shm
