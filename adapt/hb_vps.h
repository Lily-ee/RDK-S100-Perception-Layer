#ifndef ADAPT_HB_VPS_H
#define ADAPT_HB_VPS_H

#include <cstdint>
#include <functional>

// Hardware scaling on the RDK VPS (VPS PYM, hbn_vnode HB_PYM).
//
// One instance binds to one decoding thread. It takes full-frame NV12 input
// (e.g. 4096x2160 from the VPU decoder) and produces a full-frame scaled NV12
// output (e.g. 960x506) using the PYM pyramid level whose full-frame size is
// closest to the requested output (no cropping of the input frame).
// Frame order is preserved (one SendFrame -> one GetFrameGroup per frame).
class HbVps {
 public:
  // Callback delivers the scaled NV12 frame: Y plane and UV plane with the
  // output width/height/stride.
  using OutCallback = std::function<void(const uint8_t* y, const uint8_t* uv,
                                         int width, int height, int stride,
                                         int vstride)>;

  HbVps() = default;
  ~HbVps() { Close(); }
  HbVps(const HbVps&) = delete;
  HbVps& operator=(const HbVps&) = delete;

  // Opens the PYM node for the given input size and output size, and starts it.
  // out_w/out_h must be even and within (in_wh/2^L, in_wh/2^(L-1)] for some
  // pyramid level L (see implementation notes).
  bool Open(int in_w, int in_h, int out_w, int out_h);
  void Close();
  bool IsOpen() const { return vnode_ != nullptr; }

  // Scales one NV12 frame (input Y/UV planes with in_stride; the caller keeps
  // the input valid for the duration of this call). On success the callback
  // is invoked with the scaled frame. Returns false on error.
  bool Scale(const uint8_t* in_y, const uint8_t* in_uv, int in_width,
             int in_height, int in_stride, int in_vstride);

  void SetOutCallback(OutCallback cb) { out_cb_ = std::move(cb); }

 private:
  void* vnode_ = nullptr;   // hbn_vnode_handle_t (opaque)
  void* in_buf_ = nullptr;  // hb_mem_graphic_buf_t* input staging buffer
  int in_w_ = 0, in_h_ = 0, in_stride_ = 0;
  int out_w_ = 0, out_h_ = 0;
  OutCallback out_cb_;
};

#endif  // ADAPT_HB_VPS_H