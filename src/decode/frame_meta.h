#ifndef SRC_DECODE_FRAME_META_H
#define SRC_DECODE_FRAME_META_H

#include <cstdint>

// Per-frame metadata bound to the scaled (letterbox) frame, per architecture
// §6 (FrameMeta). Timestamp semantics:
//   ts_capture  = CLOCK_REALTIME (epoch seconds) at the decode frame callback
//                 (this module's capture time; the approved choice for the
//                 MP4-replay stage)
//   observed_at = floor(ts_capture / 0.08) * 0.08   (80 ms slot quantization)
// stream_id / seq identify the source and monotonically increasing frame
// sequence per stream; buf_id is reserved for the shared-memory frame pool
// (filled later, 0 now).
struct FrameMeta {
  uint32_t stream_id = 0;
  uint32_t seq = 0;
  uint32_t buf_id = 0;
  double ts_capture = 0.0;
  double observed_at = 0.0;
};

// Returns the 80 ms slot value for an epoch-seconds timestamp.
inline double QuantizeToSlot(double ts_capture, double slot_seconds = 0.08) {
  return static_cast<double>(static_cast<int64_t>(ts_capture / slot_seconds)) *
         slot_seconds;
}

#endif  // SRC_DECODE_FRAME_META_H