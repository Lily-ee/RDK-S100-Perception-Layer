#include "src/decode/letterbox.h"

#include <algorithm>
#include <cmath>
#include <cstring>

bool MakeLetterboxParams(int src_w, int src_h, int canvas,
                         LetterboxParams* out) {
  if (src_w <= 0 || src_h <= 0 || canvas <= 0 || out == nullptr) return false;
  const double ratio = std::min(static_cast<double>(canvas) / src_h,
                                static_cast<double>(canvas) / src_w);
  const int content_w = static_cast<int>(std::lround(src_w * ratio));
  const int content_h = static_cast<int>(std::lround(src_h * ratio));
  if (content_w <= 0 || content_h <= 0) return false;
  // NV12 requires even dimensions for the content and the chroma plane.
  if ((content_w & 1) || (content_h & 1)) return false;
  const int pad_x = (canvas - content_w) / 2;
  const int pad_y = (canvas - content_h) / 2;
  out->src_w = src_w;
  out->src_h = src_h;
  out->canvas = canvas;
  out->content_w = content_w;
  out->content_h = content_h;
  out->pad_x = pad_x;
  out->pad_y = pad_y;
  out->ratio = ratio;
  return true;
}

bool ComposeLetterbox(const LetterboxParams& p, const uint8_t* content_y,
                      const uint8_t* content_uv, int content_stride,
                      int content_vstride, uint8_t* canvas_y,
                      uint8_t* canvas_uv) {
  if (canvas_y == nullptr || canvas_uv == nullptr) return false;
  if (content_y == nullptr || content_uv == nullptr) return false;
  const int cw = p.content_w;
  const int ch = p.content_h;
  const int canvas = p.canvas;
  if (cw <= 0 || ch <= 0 || canvas <= 0 || p.pad_x < 0 || p.pad_y < 0 ||
      p.pad_x + cw > canvas || p.pad_y + ch > canvas) {
    return false;
  }
  if ((p.pad_x & 1) != 0) return false;  // NV12 chroma needs even x offset
  // Y plane: fill pad color, then copy content rows at (pad_x, pad_y).
  std::memset(canvas_y, kLetterboxPadY, static_cast<size_t>(canvas) * canvas);
  for (int r = 0; r < ch; ++r) {
    std::memcpy(canvas_y + static_cast<size_t>(p.pad_y + r) * canvas + p.pad_x,
                content_y + static_cast<size_t>(r) * content_stride, cw);
  }
  // UV plane: letterbox the chroma plane independently, exactly like the
  // official NV12 preprocessing helper (resize_nv12_yuv -> letterbox_resize_gray
  // on U and V, canvas/2 square, content/2, top = pad/2, bottom = pad - pad/2).
  // This avoids the 1-row chroma phase mismatch that a Y-aligned copy would
  // introduce when pad_y is odd (227 for 4096x2160 -> 960x506).
  const int canvas_cw = canvas / 2;
  const int canvas_ch = canvas / 2;
  const int ccw = cw / 2;
  const int cch = ch / 2;
  const int uv_pad_y = (canvas_ch - cch) / 2;   // 113 for 480 - 253
  const int uv_pad_x = (canvas_cw - ccw) / 2;   // 0
  std::memset(canvas_uv, kLetterboxPadUV,
              static_cast<size_t>(canvas) * canvas / 2);
  for (int r = 0; r < cch; ++r) {
    // Each content UV row is cw bytes (ccw pairs of U,V). In NV12 the UV
    // plane uses the same row stride as the Y plane; the PYM output's
    // vstride field is the luma plane height (506), not the UV row stride.
    (void)content_vstride;
    std::memcpy(canvas_uv + static_cast<size_t>(uv_pad_y + r) * canvas +
                    uv_pad_x * 2,
                content_uv + static_cast<size_t>(r) * content_stride, cw);
  }
  return true;
}

double LetterboxToOrigX(const LetterboxParams& p, double x) {
  return (x - p.pad_x) / p.ratio;
}
double LetterboxToOrigY(const LetterboxParams& p, double y) {
  return (y - p.pad_y) / p.ratio;
}