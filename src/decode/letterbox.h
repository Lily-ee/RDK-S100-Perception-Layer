#ifndef SRC_DECODE_LETTERBOX_H
#define SRC_DECODE_LETTERBOX_H

#include <cstdint>

// Letterbox parameters for a source frame -> square model input canvas.
// Contract (model doc 模型ftbdd_960_bigcal说明.md):
//   ratio = min(canvas / H, canvas / W)
//   content = (round(W * ratio), round(H * ratio))
//   pad_x = (canvas - content_w) / 2, pad_y = (canvas - content_h) / 2
//   BGR pad color (127,127,127) in NV12: Y=127, U=V=128.
// Inverse mapping of model-space boxes back to the original frame:
//   x_orig = (x_canvas - pad_x) / ratio
//   y_orig = (y_canvas - pad_y) / ratio
struct LetterboxParams {
  int src_w = 0;
  int src_h = 0;
  int canvas = 0;
  int content_w = 0;
  int content_h = 0;
  int pad_x = 0;
  int pad_y = 0;
  double ratio = 0.0;
};

// Computes letterbox params for src_w x src_h -> canvas x canvas.
// Returns false if the content would be smaller than 1 pixel or not even.
bool MakeLetterboxParams(int src_w, int src_h, int canvas,
                         LetterboxParams* out);

// Builds the canvas NV12 frame (canvas x canvas, tightly packed):
// fills the whole canvas with Y=127, UV=128, then places the content frame
// (content_w x content_h, from content_y/content_uv with their strides) at
// (pad_x, pad_y). The content is copied, never rescaled.
bool ComposeLetterbox(const LetterboxParams& p, const uint8_t* content_y,
                      const uint8_t* content_uv, int content_stride,
                      int content_vstride, uint8_t* canvas_y,
                      uint8_t* canvas_uv);

// Inverse mapping helpers (canvas/model space -> original frame space).
double LetterboxToOrigX(const LetterboxParams& p, double x);
double LetterboxToOrigY(const LetterboxParams& p, double y);

// Fill/UV constants for the letterbox pad.
constexpr uint8_t kLetterboxPadY = 127;
constexpr uint8_t kLetterboxPadUV = 128;

#endif  // SRC_DECODE_LETTERBOX_H