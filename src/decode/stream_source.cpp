#include "src/decode/stream_source.h"

#include <chrono>
#include <cstdio>
#include <cstring>
#include <thread>

extern "C" {
#include <libavformat/avformat.h>
#include <libavcodec/avcodec.h>
#include <libavutil/intreadwrite.h>
}

namespace {

// Returns true if the buffer starts with an AnnexB start code (00 00 01 or
// 00 00 00 01).
bool HasStartCode(const uint8_t* p, size_t n) {
  if (n >= 4 && p[0] == 0 && p[1] == 0 && p[2] == 0 && p[3] == 1) return true;
  if (n >= 3 && p[0] == 0 && p[1] == 0 && p[2] == 1) return true;
  return false;
}

void AppendStartCode(std::vector<uint8_t>* out) {
  out->push_back(0);
  out->push_back(0);
  out->push_back(0);
  out->push_back(1);
}

// Appends an AVCC extradata blob converted to AnnexB (SPS/PPS NALs).
// extradata layout: 1 byte version (1) + 3 bytes reserved + 1 byte
// lengthSizeMinusOne (in low 2 bits) + 1 byte numOfSequenceParameterSets
// (in low 5 bits) + [len16 + SPS]* + 1 byte numOfPictureParameterSets +
// [len16 + PPS]*.
bool AppendExtradataAsAnnexB(const uint8_t* ed, int size,
                             std::vector<uint8_t>* out) {
  if (ed == nullptr || size < 7) return false;
  const uint8_t* p = ed;
  const uint8_t* end = ed + size;
  // Layout: version(1), profile(1), compat(1), level(1), lengthSizeMinusOne(1),
  //         numOfSequenceParameterSets(1), ...
  if (p + 6 > end) return false;
  p += 5;
  int num_sps = (*p++) & 0x1f;
  for (int i = 0; i < num_sps; ++i) {
    if (p + 2 > end) return false;
    int len = (p[0] << 8) | p[1];
    p += 2;
    if (p + len > end) return false;
    AppendStartCode(out);
    out->insert(out->end(), p, p + len);
    p += len;
  }
  if (p >= end) return true;  // no PPS present
  int num_pps = *p++;
  for (int i = 0; i < num_pps; ++i) {
    if (p + 2 > end) return false;
    int len = (p[0] << 8) | p[1];
    p += 2;
    if (p + len > end) return false;
    AppendStartCode(out);
    out->insert(out->end(), p, p + len);
    p += len;
  }
  return true;
}

// Converts one AVCC access unit to AnnexB in *out (length-prefixed NAL units
// with a 4-byte length field become start-code separated NAL units).
bool AvccToAnnexB(const uint8_t* data, int size, int nalu_len_size,
                  std::vector<uint8_t>* out) {
  if (data == nullptr || size <= 0 || nalu_len_size < 1 ||
      nalu_len_size > 4) {
    return false;
  }
  int p = 0;
  int count = 0;
  while (p + nalu_len_size <= size) {
    uint32_t len = 0;
    for (int i = 0; i < nalu_len_size; ++i) {
      len = (len << 8) | data[p + i];
    }
    p += nalu_len_size;
    if (len == 0 || p + static_cast<int>(len) > size) {
      return false;
    }
    AppendStartCode(out);
    out->insert(out->end(), data + p, data + p + len);
    p += static_cast<int>(len);
    ++count;
  }
  // Reject trailing bytes that do not form a complete NAL length field.
  return count > 0 && p == size;
}

}  // namespace

bool StreamSource::Open(const std::string& path) {
  return OpenInput(path, false);
}

bool StreamSource::OpenRtsp(const std::string& url,
                            const std::string& transport, int timeout_ms,
                            int reconnect_ms, int max_reconnects) {
  rtsp_url_ = url;
  rtsp_transport_ = (transport == "udp") ? "udp" : "tcp";
  rtsp_timeout_ms_ = timeout_ms;
  rtsp_reconnect_ms_ = reconnect_ms;
  rtsp_max_reconnects_ = max_reconnects;
  rtsp_reconnects_ = 0;
  is_rtsp_ = true;
  return OpenInput(url, true);
}

bool StreamSource::OpenInput(const std::string& path, bool is_rtsp) {
  Close();
  is_rtsp_ = is_rtsp;
  if (is_rtsp) {
    // Required before using network protocols with libavformat.
    static bool network_inited = false;
    if (!network_inited) {
      avformat_network_init();
      network_inited = true;
    }
  }
  AVFormatContext* fmt = nullptr;
  AVDictionary* opts = nullptr;
  if (is_rtsp) {
    av_dict_set(&opts, "rtsp_transport", rtsp_transport_.c_str(), 0);
    // stimeout is in microseconds (socket timeout while reading).
    char tmo[32];
    std::snprintf(tmo, sizeof(tmo), "%d", rtsp_timeout_ms_ * 1000);
    av_dict_set(&opts, "stimeout", tmo, 0);
    // Keep the input buffer modest and avoid reorder queue stalls.
    av_dict_set(&opts, "max_delay", "500000", 0);
  }
  int ret = avformat_open_input(&fmt, path.c_str(), nullptr,
                                opts ? &opts : nullptr);
  av_dict_free(&opts);
  if (ret >= 0) {
    ret = avformat_find_stream_info(fmt, nullptr);
    if (ret >= 0) {
      int v = av_find_best_stream(fmt, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
      if (v >= 0) {
        const AVCodecParameters* par = fmt->streams[v]->codecpar;
        // AVCC (length-prefixed) detection: explicit whitelist of tags
        // ('avc1'/'avc3') OR extradata that is not AnnexB (e.g. mkv stores
        // AVCC extradata with an empty tag). Anything else is treated as
        // AnnexB passthrough and validated on the first packet.
        const bool is_avcc =
            (par->codec_id == AV_CODEC_ID_H264 &&
             par->extradata_size > 0 &&
             (par->codec_tag == MKTAG('a', 'v', 'c', '1') ||
              par->codec_tag == MKTAG('a', 'v', 'c', '3') ||
              !HasStartCode(par->extradata,
                            static_cast<size_t>(par->extradata_size))));
        if (is_avcc) {
          if (!AppendExtradataAsAnnexB(par->extradata, par->extradata_size,
                                       &extradata_)) {
            error_ = "bad AVCC extradata";
            avformat_close_input(&fmt);
            return false;
          }
        }
        fmt_ctx_ = fmt;
        video_stream_ = v;
        width_ = par->width;
        height_ = par->height;
        annexb_ = false;
        passthrough_ = !is_avcc;
        checked_first_packet_ = false;
        pkt_ = av_packet_alloc();
        if (pkt_ == nullptr) {
          error_ = "av_packet_alloc failed";
          Close();
          return false;
        }
        return true;
      }
    }
    avformat_close_input(&fmt);
  }
  // Raw AnnexB elementary stream (local files only).
  if (!is_rtsp && OpenAnnexB(path)) {
    return true;
  }
  if (error_.empty()) error_ = "cannot open " + path;
  return false;
}

void StreamSource::Close() {
  if (pkt_ != nullptr) {
    AVPacket* p = static_cast<AVPacket*>(pkt_);
    av_packet_free(&p);
    pkt_ = nullptr;
  }
  if (fmt_ctx_ != nullptr) {
    AVFormatContext* f = static_cast<AVFormatContext*>(fmt_ctx_);
    avformat_close_input(&f);
    fmt_ctx_ = nullptr;
  }
  video_stream_ = -1;
  extradata_.clear();
  data_.clear();
  data_.shrink_to_fit();
  pos_ = 0;
  annexb_ = false;
  passthrough_ = false;
  checked_first_packet_ = false;
  width_ = 0;
  height_ = 0;
  is_rtsp_ = false;
}

bool StreamSource::ReconnectRtsp() {
  if (!is_rtsp_) return false;
  if (rtsp_max_reconnects_ > 0 && rtsp_reconnects_ >= rtsp_max_reconnects_) {
    return false;
  }
  ++rtsp_reconnects_;
  std::fprintf(stderr, "[StreamSource] rtsp reconnect %d\n", rtsp_reconnects_);
  if (rtsp_reconnect_ms_ > 0) {
    std::this_thread::sleep_for(std::chrono::milliseconds(rtsp_reconnect_ms_));
  }
  // Drop only the avformat context; reset stream state so the new connection
  // re-reads codec parameters.
  if (pkt_ != nullptr) {
    AVPacket* p = static_cast<AVPacket*>(pkt_);
    av_packet_unref(p);
  }
  if (fmt_ctx_ != nullptr) {
    AVFormatContext* f = static_cast<AVFormatContext*>(fmt_ctx_);
    avformat_close_input(&f);
    fmt_ctx_ = nullptr;
  }
  video_stream_ = -1;
  extradata_.clear();
  passthrough_ = false;
  checked_first_packet_ = false;
  is_rtsp_ = true;
  error_.clear();
  return OpenInput(rtsp_url_, true);
}

bool StreamSource::OpenAnnexB(const std::string& path) {
  FILE* f = std::fopen(path.c_str(), "rb");
  if (f == nullptr) {
    error_ = "open failed: " + path;
    return false;
  }
  std::fseek(f, 0, SEEK_END);
  long size = std::ftell(f);
  std::fseek(f, 0, SEEK_SET);
  if (size <= 0) {
    std::fclose(f);
    error_ = "empty file: " + path;
    return false;
  }
  data_.resize(static_cast<size_t>(size));
  size_t got = std::fread(data_.data(), 1, data_.size(), f);
  std::fclose(f);
  if (got != data_.size()) {
    error_ = "short read: " + path;
    return false;
  }
  // Reject files that are not AnnexB at all (e.g. a container that failed
  // to open above).
  if (!HasStartCode(data_.data(), data_.size())) {
    error_ = "not an AnnexB stream: " + path;
    return false;
  }
  pos_ = 0;
  annexb_ = true;
  return true;
}

namespace {
// Returns the offset of the next start code at or after `from`, or npos.
size_t FindStartCode(const std::vector<uint8_t>& d, size_t from) {
  for (size_t i = from; i + 2 < d.size(); ++i) {
    if (d[i] == 0 && d[i + 1] == 0 && (d[i + 2] == 1 || (d[i + 2] == 0 &&
        i + 3 < d.size() && d[i + 3] == 1))) {
      return i;
    }
  }
  return std::string::npos;
}

size_t NalStartAfter(const std::vector<uint8_t>& d, size_t sc) {
  if (sc + 3 < d.size() && d[sc] == 0 && d[sc + 1] == 0 && d[sc + 2] == 0 &&
      d[sc + 3] == 1) {
    return sc + 4;
  }
  return sc + 3;
}
}  // namespace

int StreamSource::NextAnnexB(std::vector<uint8_t>* buf, double* pts) {
  buf->clear();
  // One access unit = a group of NAL units. A new access unit starts at the
  // first VCL NAL (type 1..5) after a previous VCL NAL, or at a non-VCL NAL
  // (type 6..9: SEI/SPS/PPS/AUD) that follows a VCL NAL. Raw streams carry
  // no PTS, so pts is -1.
  if (pos_ >= data_.size()) return 0;
  const size_t start = pos_;
  size_t first_sc = FindStartCode(data_, pos_);
  if (first_sc == std::string::npos) {
    pos_ = data_.size();
    return 0;
  }
  size_t p = first_sc;
  bool seen_vcl = false;
  size_t end = data_.size();
  while (true) {
    const size_t sc = p;
    const size_t nal_start = NalStartAfter(data_, sc);
    if (nal_start >= data_.size()) {
      end = sc;
      break;
    }
    const int nal_type = data_[nal_start] & 0x1f;
    const bool is_vcl = (nal_type >= 1 && nal_type <= 5);
    const bool is_aug = (nal_type == 6 || nal_type == 7 || nal_type == 8 ||
                         nal_type == 9);
    if (seen_vcl && (is_vcl || is_aug)) {
      end = sc;  // next access unit begins here
      break;
    }
    if (is_vcl) seen_vcl = true;
    const size_t next_sc = FindStartCode(data_, nal_start + 1);
    if (next_sc == std::string::npos) {
      end = data_.size();
      break;
    }
    p = next_sc;
  }
  if (end <= start) return 0;
  buf->insert(buf->end(), data_.begin() + start, data_.begin() + end);
  pos_ = end;
  if (pts != nullptr) *pts = -1.0;
  ++frame_index_;
  return 1;
}

int StreamSource::NextContainer(std::vector<uint8_t>* buf, double* pts) {
  AVPacket* pkt = static_cast<AVPacket*>(pkt_);
  for (;;) {
    int ret = av_read_frame(static_cast<AVFormatContext*>(fmt_ctx_), pkt);
    if (ret == AVERROR_EOF) return 0;
    if (ret < 0) {
      char errbuf[128] = {0};
      av_strerror(ret, errbuf, sizeof(errbuf));
      error_ = std::string("av_read_frame failed: ") + errbuf;
      return -1;
    }
    if (pkt->stream_index != video_stream_) {
      av_packet_unref(pkt);
      continue;
    }
    buf->clear();
    // Container packets already carry start codes (AnnexB) or are AVCC.
    if (pkt->size >= 5 && HasStartCode(pkt->data, pkt->size)) {
      buf->insert(buf->end(), pkt->data, pkt->data + pkt->size);
      checked_first_packet_ = true;
    } else if (passthrough_ && !checked_first_packet_) {
      error_ = "container stream classified AnnexB but first packet has no "
               "start code";
      av_packet_unref(pkt);
      return -1;
    } else {
      // AVCC: NAL length size = (extradata[4] & 3) + 1 (normally 4).
      int nalu_len_size = 4;
      if (fmt_ctx_ != nullptr) {
        AVFormatContext* f = static_cast<AVFormatContext*>(fmt_ctx_);
        if (f->streams[video_stream_]->codecpar->extradata_size >= 5) {
          nalu_len_size =
              (f->streams[video_stream_]->codecpar->extradata[4] & 3) + 1;
        }
      }
      if (!AvccToAnnexB(pkt->data, pkt->size, nalu_len_size, buf)) {
        error_ = "AVCC->AnnexB conversion failed";
        av_packet_unref(pkt);
        return -1;
      }
    }
    if (!extradata_.empty()) {
      // Prepend SPS/PPS on every packet: makes every keyframe decodable
      // independently and is harmless for the decoder (evidence: probe test).
      std::vector<uint8_t> with_hdr;
      with_hdr.reserve(extradata_.size() + buf->size());
      with_hdr.insert(with_hdr.end(), extradata_.begin(), extradata_.end());
      with_hdr.insert(with_hdr.end(), buf->begin(), buf->end());
      buf->swap(with_hdr);
    }
    if (pts != nullptr) {
      int64_t ts = pkt->pts;
      *pts = (ts == AV_NOPTS_VALUE)
                 ? -1.0
                 : static_cast<double>(ts) *
                       av_q2d(static_cast<AVFormatContext*>(fmt_ctx_)
                                  ->streams[video_stream_]
                                  ->time_base);
    }
    av_packet_unref(pkt);
    return 1;
  }
}

int StreamSource::Next(std::vector<uint8_t>* buf, double* pts) {
  if (annexb_) return NextAnnexB(buf, pts);
  if (fmt_ctx_ == nullptr) return 0;
  int n = NextContainer(buf, pts);
  if (n < 0 && is_rtsp_) {
    // For RTSP input, a read error is often a dropped connection: try to
    // reconnect and continue instead of ending the stream.
    while (ReconnectRtsp()) {
      n = NextContainer(buf, pts);
      if (n >= 0) break;
    }
  }
  if (n >= 0) rtsp_reconnects_ = 0;
  return n;
}