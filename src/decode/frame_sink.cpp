#include "src/decode/frame_sink.h"

#include <cstring>

bool Nv12FileSink::Open(const std::string& path) {
  Close();
  f_ = std::fopen(path.c_str(), "wb");
  if (f_ == nullptr) return false;
  path_ = path;
  frames_ = 0;
  return true;
}

void Nv12FileSink::Close() {
  if (f_ != nullptr) {
    std::fclose(f_);
    f_ = nullptr;
  }
}

bool Nv12FileSink::Write(const uint8_t* y, const uint8_t* uv, int width,
                         int height, int stride, int vstride) {
  if (f_ == nullptr || y == nullptr || uv == nullptr || width <= 0 ||
      height <= 0 || (width % 2) != 0 || (height % 2) != 0 || stride < width ||
      vstride < width) {
    return false;
  }
  for (int r = 0; r < height; ++r) {
    if (std::fwrite(y + static_cast<size_t>(r) * stride, 1, width, f_) !=
        static_cast<size_t>(width)) {
      return false;
    }
  }
  const int cw = width / 2;
  const int ch = height / 2;
  for (int r = 0; r < ch; ++r) {
    if (std::fwrite(uv + static_cast<size_t>(r) * vstride, 1,
                    static_cast<size_t>(cw) * 2, f_) !=
        static_cast<size_t>(cw) * 2) {
      return false;
    }
  }
  if (std::fflush(f_) != 0) return false;
  ++frames_;
  return true;
}
