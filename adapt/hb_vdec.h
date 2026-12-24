#ifndef ADAPT_HB_VDEC_H
#define ADAPT_HB_VDEC_H

#include <cstdint>
#include <functional>

// Thin wrapper around the Horizon media codec C API (hb_mm_mc_*) for H.264/H.265
// hardware decoding on RDK. All calls run in the caller's thread; one instance
// per decoding thread (architecture §5: one decoder thread per stream).
class HbVdec {
 public:
  using FrameCallback = std::function<void(const uint8_t* y, const uint8_t* uv,
                                           int width, int height, int stride,
                                           int vstride, uint64_t pts)>;

  enum class Codec { kH264 = 0, kH265 = 1 };
  enum class FeedResult { kOk, kNoBuffer, kFatal };

  HbVdec() = default;
  ~HbVdec() { Close(); }
  HbVdec(const HbVdec&) = delete;
  HbVdec& operator=(const HbVdec&) = delete;

  // Initializes + configures + starts the decoder for NV12 output.
  // width/height only size the bitstream buffer (no scaling here).
  // bitstream_buf_count 8 (was 6): gives more headroom for I-frame bursts
  // (measured cur_in peak 5 vs threshold 6; now threshold 8).
  bool Open(Codec codec, int width, int height, int frame_buf_count = 6,
            int bitstream_buf_count = 8, int bitstream_buf_size = 0);
  // Stops + releases the decoder. Safe to call multiple times.
  void Close();

  // Feeds one complete packet (AnnexB) into the decoder input buffer.
  // kNoBuffer: no input buffer became free within timeout_ms — retry later
  //            after draining output; kFatal: a permanent error (e.g. packet
  //            larger than the bitstream buffer) — caller must stop.
  FeedResult Feed(const uint8_t* data, uint32_t size, uint64_t pts,
                  int timeout_ms = 1000);
  // Signals end-of-stream (empty packet with stream_end=TRUE). Returns false
  // on a fatal error.
  bool FeedEos();
  // Drains all output frames currently ready (non-blocking). Each decoded
  // frame invokes the callback; a frame_end buffer ends the drain.
  bool Drain();

  // Sets a callback invoked for every decoded frame (NV12 planes).
  void SetFrameCallback(FrameCallback cb) { frame_cb_ = std::move(cb); }

 private:
  void* ctx_ = nullptr;  // opaque media_codec_context_t*
  FrameCallback frame_cb_;
};

#endif  // ADAPT_HB_VDEC_H
