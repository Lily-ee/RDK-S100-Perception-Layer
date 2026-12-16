#ifndef SRC_DECODE_FRAME_SINK_H
#define SRC_DECODE_FRAME_SINK_H

#include <cstdint>
#include <cstdio>
#include <string>

// Sink for decoded NV12 frames of one stream. Writes each frame as tightly
// packed NV12 (Y plane W*H then UV plane W*H/2, row by row) into a single
// file. The decoder buffer may have larger strides (e.g. 4096 for 3840-wide
// video), so rows are copied according to the frame's width/height.
class Nv12FileSink {
 public:
  Nv12FileSink() = default;
  ~Nv12FileSink() { Close(); }
  Nv12FileSink(const Nv12FileSink&) = delete;
  Nv12FileSink& operator=(const Nv12FileSink&) = delete;

  bool Open(const std::string& path);
  void Close();
  // Writes one decoded NV12 frame. Returns false on write failure.
  bool Write(const uint8_t* y, const uint8_t* uv, int width, int height,
             int stride, int vstride);
  uint64_t frames() const { return frames_; }
  const std::string& path() const { return path_; }

 private:
  FILE* f_ = nullptr;
  std::string path_;
  uint64_t frames_ = 0;
};

#endif  // SRC_DECODE_FRAME_SINK_H
