#include "adapt/hb_vps.h"

#include <cstdio>
#include <cstring>
#include <vector>

#include "hbn_vpf_interface.h"
#include "hbn_vpf_data_info.h"
#include "hbn_pym_cfg.h"
#include "hbn_error.h"
#include "hb_mem_mgr.h"

// Implementation notes (evidence: board probes 2026-12-16):
// - PYM only supports power-of-2 pyramid levels: output channel i uses
//   ratio 1<<i (ochn0 = SRC full size, ochn1 = BL0 = 1/2, ochn2 = BL1 = 1/4,
//   ...). The chosen channel must have region_width/height == the full-frame
//   size of that level (no crop) and out_width/out_height in (region/2, region].
// - For 4096x2160 -> 960x506 this is channel 2 (BL1 = 1024x540, region
//   1024x540 -> out 960x506). Direct SRC 4096x2160 -> 960x506 is rejected by
//   the driver (set_attr = -983049).
// - PYM cannot pad; letterbox padding is done in src/decode/letterbox.
namespace {
constexpr int kMaxChannels = 6;
constexpr int kMinSide = 32;
constexpr int kQueueTimeoutMs = 100;

inline int AlignUp16(int x) { return (x + 15) & ~15; }
inline int AlignDown2(int x) { return x & ~1; }

struct VpsState {
  hbn_vnode_handle_t vnode = 0;
  hb_mem_graphic_buf_t in_buf;
  int in_w = 0, in_h = 0;
  int out_w = 0, out_h = 0;
  int out_chn = -1;
  bool started = false;
};
}  // namespace

bool HbVps::Open(int in_w, int in_h, int out_w, int out_h) {
  Close();
  if (in_w <= 0 || in_h <= 0 || out_w <= 0 || out_h <= 0) return false;
  if ((in_w & 1) || (in_h & 1) || (out_w & 1) || (out_h & 1)) {
    std::fprintf(stderr, "[HbVps] odd sizes unsupported: in %dx%d out %dx%d\n",
                 in_w, in_h, out_w, out_h);
    return false;
  }

  // Pick the pyramid level L whose full-frame size (in/2^L) bounds out and
  // satisfies out in (region/2, region] (the PYM DS factor limit).
  int out_chn = -1;
  for (int i = 0; i < kMaxChannels; ++i) {
    const int ratio = 1 << i;
    const int blw = AlignDown2(in_w / ratio);
    const int blh = AlignDown2(in_h / ratio);
    if (blw < kMinSide || blh < kMinSide) continue;
    if (out_w > blw || out_h > blh) continue;
    // DS factor must be in (1/2, 1]: out > region/2
    if (out_w * 2 <= blw || out_h * 2 <= blh) continue;
    out_chn = i;
    break;
  }
  if (out_chn < 0) {
    std::fprintf(stderr, "[HbVps] no PYM level supports %dx%d -> %dx%d\n", in_w,
                 in_h, out_w, out_h);
    return false;
  }

  pym_cfg_t cfg;
  std::memset(&cfg, 0, sizeof(cfg));
  cfg.hw_id = 0;
  cfg.pym_mode = 3;  // offline (M2M) mode, same as official sample
  cfg.output_buf_num = 4;
  cfg.fb_buf_num = 2;
  cfg.layer_num_trans_next = 0;
  cfg.layer_num_share_prev = -1;
  cfg.out_buf_noinvalid = 1;
  cfg.out_buf_noncached = 0;
  cfg.in_buf_noclean = 1;
  cfg.in_buf_noncached = 0;
  cfg.magicNumber = 0x12345678;  // MAGIC_NUMBER, vp_sensors/vp_sensors.h:44
  cfg.chn_ctrl.pixel_num_before_sol = 2;
  cfg.chn_ctrl.suffix_hb_val = 100;
  cfg.chn_ctrl.prefix_hb_val = 2;
  cfg.chn_ctrl.suffix_vb_val = 10;
  cfg.chn_ctrl.prefix_vb_val = 0;
  cfg.chn_ctrl.bl_max_layer_en = 5;
  cfg.chn_ctrl.src_in_width = in_w;
  cfg.chn_ctrl.src_in_height = in_h;
  cfg.chn_ctrl.src_in_stride_y = AlignUp16(in_w);
  cfg.chn_ctrl.src_in_stride_uv = AlignUp16(in_w);

  // Enable all valid pyramid levels (as the official sample does), then set
  // the selected channel to the requested output size.
  for (int i = 0; i < kMaxChannels; ++i) {
    const int ratio = 1 << i;
    const int blw = AlignDown2(in_w / ratio);
    const int blh = AlignDown2(in_h / ratio);
    if (blw < kMinSide || blh < kMinSide) continue;
    cfg.chn_ctrl.ds_roi_sel[i] = (i == 0) ? 0 : 1;
    cfg.chn_ctrl.ds_roi_layer[i] = (i == 0) ? 0 : (i - 1);
    cfg.chn_ctrl.ds_roi_en |= (1u << i);
    roi_box_t* b = &cfg.chn_ctrl.ds_roi_info[i];
    b->start_left = 0;
    b->start_top = 0;
    b->region_width = blw;
    b->region_height = blh;
    b->out_width = AlignDown2(blw);
    b->out_height = AlignDown2(blh);
    b->wstride_uv = AlignUp16(b->out_width);
    b->wstride_y = AlignUp16(b->out_width);
    b->vstride = b->out_height;
  }
  {
    roi_box_t* b = &cfg.chn_ctrl.ds_roi_info[out_chn];
    const int ratio = 1 << out_chn;
    b->region_width = AlignDown2(in_w / ratio);
    b->region_height = AlignDown2(in_h / ratio);
    b->out_width = out_w;
    b->out_height = out_h;
    b->wstride_uv = AlignUp16(out_w);
    b->wstride_y = AlignUp16(out_w);
    b->vstride = out_h;
  }

  hbn_vnode_handle_t vnode = 0;
  int32_t ret = hbn_vnode_open(HB_PYM, cfg.hw_id, -1 /*AUTO_ALLOC_ID*/,
                              &vnode);
  if (ret != 0) {
    std::fprintf(stderr, "[HbVps] hbn_vnode_open failed: %d\n", ret);
    return false;
  }
  ret = hbn_vnode_set_attr(vnode, &cfg);
  if (ret != 0) {
    std::fprintf(stderr, "[HbVps] set_attr failed: %d\n", ret);
    hbn_vnode_close(vnode);
    return false;
  }
  ret = hbn_vnode_set_ichn_attr(vnode, 0, &cfg);
  if (ret != 0) {
    std::fprintf(stderr, "[HbVps] set_ichn_attr failed: %d\n", ret);
    hbn_vnode_close(vnode);
    return false;
  }
  ret = hbn_vnode_set_ochn_attr(vnode, 0, &cfg);
  if (ret != 0) {
    std::fprintf(stderr, "[HbVps] set_ochn_attr failed: %d\n", ret);
    hbn_vnode_close(vnode);
    return false;
  }
  hbn_buf_alloc_attr_t aa;
  std::memset(&aa, 0, sizeof(aa));
  aa.buffers_num = cfg.output_buf_num;
  aa.is_contig = 1;
  aa.flags = HB_MEM_USAGE_CPU_READ_OFTEN | HB_MEM_USAGE_CPU_WRITE_OFTEN |
             HB_MEM_USAGE_CACHED;
  ret = hbn_vnode_set_ochn_buf_attr(vnode, 0, &aa);
  if (ret != 0) {
    std::fprintf(stderr, "[HbVps] set_ochn_buf_attr failed: %d\n", ret);
    hbn_vnode_close(vnode);
    return false;
  }
  ret = hbn_vnode_start(vnode);
  if (ret != 0) {
    std::fprintf(stderr, "[HbVps] hbn_vnode_start failed: %d\n", ret);
    hbn_vnode_close(vnode);
    return false;
  }

  auto* st = new VpsState();
  st->vnode = vnode;
  st->in_w = in_w;
  st->in_h = in_h;
  st->out_w = out_w;
  st->out_h = out_h;
  st->out_chn = out_chn;
  st->started = true;
  std::memset(&st->in_buf, 0, sizeof(st->in_buf));
  const int64_t flags = HB_MEM_USAGE_MAP_INITIALIZED |
                        HB_MEM_USAGE_CPU_READ_OFTEN |
                        HB_MEM_USAGE_CPU_WRITE_OFTEN | HB_MEM_USAGE_CACHED |
                        HB_MEM_USAGE_GRAPHIC_CONTIGUOUS_BUF;
  ret = hb_mem_alloc_graph_buf(in_w, in_h, MEM_PIX_FMT_NV12, flags, in_w, in_h,
                               &st->in_buf);
  if (ret != 0) {
    std::fprintf(stderr, "[HbVps] input buffer alloc failed: %d\n", ret);
    hbn_vnode_stop(vnode);
    hbn_vnode_close(vnode);
    delete st;
    return false;
  }
  vnode_ = st;
  return true;
}

void HbVps::Close() {
  if (vnode_ == nullptr) return;
  auto* st = static_cast<VpsState*>(vnode_);
  if (st->in_buf.fd[0] > 0) hb_mem_free_buf(st->in_buf.fd[0]);
  if (st->started) {
    hbn_vnode_stop(st->vnode);
  }
  hbn_vnode_close(st->vnode);
  delete st;
  vnode_ = nullptr;
}

bool HbVps::Scale(const uint8_t* in_y, const uint8_t* in_uv, int in_width,
                  int in_height, int in_stride, int in_vstride) {
  if (vnode_ == nullptr || in_y == nullptr || in_uv == nullptr) return false;
  auto* st = static_cast<VpsState*>(vnode_);
  if (in_width != st->in_w || in_height != st->in_h) {
    std::fprintf(stderr, "[HbVps] input size mismatch: %dx%d vs %dx%d\n",
                 in_width, in_height, st->in_w, st->in_h);
    return false;
  }

  // Copy the decoded frame into the PYM input staging buffer (NV12: Y then UV;
  // the graphic buffer stride is the width, so rows are contiguous).
  // Input stride may be larger than width (e.g. 4096 for 4096-wide), so copy
  // row by row.
  uint8_t* dst_y = st->in_buf.virt_addr[0];
  uint8_t* dst_uv = st->in_buf.virt_addr[1];
  for (int r = 0; r < in_height; ++r) {
    std::memcpy(dst_y + static_cast<size_t>(r) * st->in_buf.stride,
                in_y + static_cast<size_t>(r) * in_stride, in_width);
  }
  for (int r = 0; r < in_height / 2; ++r) {
    std::memcpy(dst_uv + static_cast<size_t>(r) * st->in_buf.stride,
                in_uv + static_cast<size_t>(r) * in_vstride, in_width);
  }

  hbn_vnode_image_t img;
  std::memset(&img, 0, sizeof(img));
  img.buffer = st->in_buf;
  img.info.tv.tv_sec = 0;
  int32_t ret = hbn_vnode_sendframe(st->vnode, 0, &img);
  if (ret != 0) {
    std::fprintf(stderr, "[HbVps] sendframe failed: %d\n", ret);
    return false;
  }
  hbn_vnode_image_group_t out;
  std::memset(&out, 0, sizeof(out));
  ret = hbn_vnode_getframe_group(st->vnode, 0, 1000, &out);
  if (ret != 0) {
    std::fprintf(stderr, "[HbVps] getframe_group failed: %d\n", ret);
    return false;
  }
  const hb_mem_graphic_buf_t* g = &out.buf_group.graph_group[st->out_chn];
  if (out_cb_ && g->width > 0 && g->virt_addr[0] != nullptr) {
    out_cb_(g->virt_addr[0], g->virt_addr[1], g->width, g->height, g->stride,
            g->vstride);
  }
  hbn_vnode_releaseframe_group(st->vnode, 0, &out);
  return true;
}