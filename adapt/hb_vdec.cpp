#include "adapt/hb_vdec.h"

#include <cstdio>
#include <cstring>

#include "hb_mem_mgr.h"
#include "hb_media_codec.h"
#include "hb_media_error.h"

// media_codec_context_t is kept opaque in the header so callers do not need
// the SDK headers; it is allocated here.
namespace {
constexpr int kQueueTimeoutMs = 100;
// Bitstream buffer size: at least the SDK default (10 MiB) and at least one
// 4K NV12 frame plus headroom. Measured project packets reach ~0.5 MB (I/P
// frames at 4K), so one frame-size buffer already has ample room; the 10 MiB
// floor matches the SDK default documented in hb_media_codec.h.
constexpr uint32_t kMinBitstreamBufSize = 10u * 1024u * 1024u;
}

bool HbVdec::Open(Codec codec, int width, int height, int frame_buf_count,
                  int bitstream_buf_count, int bitstream_buf_size) {
  if (ctx_ != nullptr) {
    std::fprintf(stderr, "[HbVdec] Open called twice\n");
    return false;
  }
  // The SDK reads private fields of media_codec_context_t (e.g. vpf_context,
  // instance_index) and its official samples zero the whole struct first.
  // `get_default_context` does NOT initialize those private fields, so the
  // struct must be zero-initialized before use (review N1: an uninitialized
  // value here caused SIGSEGV inside hb_mm_mc_start).
  auto* ctx = new media_codec_context_t();
  const media_codec_id_t id =
      (codec == Codec::kH265) ? MEDIA_CODEC_ID_H265 : MEDIA_CODEC_ID_H264;
  hb_s32 ret = hb_mm_mc_get_default_context(id, false, ctx);
  if (ret != 0) {
    std::fprintf(stderr, "[HbVdec] get_default_context failed: 0x%x\n", ret);
    delete ctx;
    return false;
  }
  ctx->codec_id = id;
  ctx->encoder = false;

  mc_video_codec_dec_params_t* p = &ctx->video_dec_params;
  p->feed_mode = MC_FEEDING_MODE_FRAME_SIZE;
  p->pix_fmt = MC_PIXEL_FORMAT_NV12;
  uint32_t frame_bytes =
      static_cast<uint32_t>((static_cast<uint64_t>(width) * height * 3 / 2 +
                             0x3ff) &
                            ~0x3ffull);
  if (bitstream_buf_size <= 0) {
    bitstream_buf_size = static_cast<int>(
        frame_bytes > kMinBitstreamBufSize ? frame_bytes : kMinBitstreamBufSize);
  }
  p->bitstream_buf_size = static_cast<hb_u32>(bitstream_buf_size);
  p->bitstream_buf_count = static_cast<hb_u32>(bitstream_buf_count);
  p->frame_buf_count = static_cast<hb_u32>(frame_buf_count);
  if (id == MEDIA_CODEC_ID_H264) {
    p->h264_dec_config.bandwidth_Opt = true;
    p->h264_dec_config.reorder_enable = true;
    p->h264_dec_config.skip_mode = 0;
  } else {
    p->h265_dec_config.bandwidth_Opt = true;
    p->h265_dec_config.reorder_enable = true;
    p->h265_dec_config.skip_mode = 0;
  }

  ret = hb_mm_mc_initialize(ctx);
  if (ret != 0) {
    std::fprintf(stderr, "[HbVdec] initialize failed: 0x%x\n", ret);
    delete ctx;
    return false;
  }
  ret = hb_mm_mc_configure(ctx);
  if (ret != 0) {
    std::fprintf(stderr, "[HbVdec] configure failed: 0x%x\n", ret);
    hb_mm_mc_release(ctx);
    delete ctx;
    return false;
  }
  mc_av_codec_startup_params_t startup;
  std::memset(&startup, 0, sizeof(startup));
  ret = hb_mm_mc_start(ctx, &startup);
  if (ret != 0) {
    std::fprintf(stderr, "[HbVdec] start failed: 0x%x\n", ret);
    hb_mm_mc_release(ctx);
    delete ctx;
    return false;
  }
  ctx_ = ctx;
  return true;
}

void HbVdec::Close() {
  if (ctx_ == nullptr) return;
  auto* ctx = static_cast<media_codec_context_t*>(ctx_);
  hb_mm_mc_stop(ctx);
  hb_mm_mc_release(ctx);
  delete ctx;
  ctx_ = nullptr;
}

HbVdec::FeedResult HbVdec::Feed(const uint8_t* data, uint32_t size,
                                uint64_t pts, int timeout_ms) {
  if (ctx_ == nullptr || data == nullptr || size == 0) {
    return FeedResult::kFatal;
  }
  auto* ctx = static_cast<media_codec_context_t*>(ctx_);

  media_codec_buffer_t in;
  std::memset(&in, 0, sizeof(in));
  hb_s32 ret = hb_mm_mc_dequeue_input_buffer(ctx, &in, timeout_ms);
  if (ret == HB_MEDIA_ERR_WAIT_TIMEOUT) return FeedResult::kNoBuffer;
  if (ret != 0) {
    std::fprintf(stderr, "[HbVdec] dequeue_input failed: 0x%x\n", ret);
    return FeedResult::kFatal;
  }
  if (size > in.vstream_buf.size) {
    // Permanent error: return the buffer to the pool before reporting it so
    // the decoder does not lose an input buffer.
    std::fprintf(stderr, "[HbVdec] packet %u > bitstream buffer %u\n", size,
                 in.vstream_buf.size);
    in.vstream_buf.size = 0;
    in.vstream_buf.stream_end = false;
    hb_mm_mc_queue_input_buffer(ctx, &in, kQueueTimeoutMs);
    return FeedResult::kFatal;
  }
  std::memcpy(in.vstream_buf.vir_ptr, data, size);
  in.vstream_buf.size = size;
  in.vstream_buf.pts = pts;
  in.vstream_buf.stream_end = false;
  ret = hb_mm_mc_queue_input_buffer(ctx, &in, kQueueTimeoutMs);
  if (ret != 0) {
    // The SDK does not document buffer ownership after a failed queue (its
    // own samples just return an error), so re-queueing the same buffer is
    // not defined. Treat it as fatal and stop the stream; the caller must
    // not retry.
    std::fprintf(stderr, "[HbVdec] queue_input failed: 0x%x\n", ret);
    return FeedResult::kFatal;
  }
  return FeedResult::kOk;
}

bool HbVdec::FeedEos() {
  if (ctx_ == nullptr) return false;
  auto* ctx = static_cast<media_codec_context_t*>(ctx_);
  media_codec_buffer_t in;
  std::memset(&in, 0, sizeof(in));
  hb_s32 ret = hb_mm_mc_dequeue_input_buffer(ctx, &in, 1000);
  if (ret != 0) {
    std::fprintf(stderr, "[HbVdec] dequeue_input(eos) failed: 0x%x\n", ret);
    return false;
  }
  in.vstream_buf.size = 0;
  in.vstream_buf.stream_end = true;
  ret = hb_mm_mc_queue_input_buffer(ctx, &in, kQueueTimeoutMs);
  if (ret != 0) {
    std::fprintf(stderr, "[HbVdec] queue_input(eos) failed: 0x%x\n", ret);
    return false;
  }
  return true;
}

bool HbVdec::Drain() {
  if (ctx_ == nullptr) return false;
  auto* ctx = static_cast<media_codec_context_t*>(ctx_);
  for (;;) {
    media_codec_buffer_t out;
    media_codec_output_buffer_info_t info;
    std::memset(&out, 0, sizeof(out));
    std::memset(&info, 0, sizeof(info));
    // Poll with a short timeout: a zero timeout makes the SDK return
    // HB_MEDIA_ERR_UNKNOWN instead of WAIT_TIMEOUT when no output is ready
    // (observed on board), and 100 ms per idle call costs ~100 ms/frame
    // (~30 s per 300 frames) — 5 ms keeps the loop responsive.
    hb_s32 ret = hb_mm_mc_dequeue_output_buffer(ctx, &out, &info, 5);
    if (ret == HB_MEDIA_ERR_WAIT_TIMEOUT) break;  // nothing ready
    if (ret != 0) {
      std::fprintf(stderr, "[HbVdec] dequeue_output failed: 0x%x\n", ret);
      return false;
    }
    if (out.vframe_buf.frame_end) {
      hb_mm_mc_queue_output_buffer(ctx, &out, kQueueTimeoutMs);
      break;
    }
    if (frame_cb_ && out.vframe_buf.size > 0 && out.vframe_buf.vir_ptr[0]) {
      frame_cb_(out.vframe_buf.vir_ptr[0], out.vframe_buf.vir_ptr[1],
                out.vframe_buf.width, out.vframe_buf.height,
                out.vframe_buf.stride, out.vframe_buf.vstride,
                out.vframe_buf.pts);
    }
    ret = hb_mm_mc_queue_output_buffer(ctx, &out, kQueueTimeoutMs);
    if (ret != 0) {
      std::fprintf(stderr, "[HbVdec] queue_output failed: 0x%x\n", ret);
      return false;
    }
  }
  return true;
}
