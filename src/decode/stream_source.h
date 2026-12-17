#ifndef SRC_DECODE_STREAM_SOURCE_H
#define SRC_DECODE_STREAM_SOURCE_H

#include <cstdint>
#include <string>
#include <vector>

// Reads one access unit (packet) per Next() call from a video source.
//
// Supported inputs:
//  - MP4/MOV/MKV container with H.264 (avc1): packets are length-prefixed
//    (AVCC); they are converted to AnnexB start codes and the stream's
//    SPS/PPS (extradata) is prepended so the VPU decoder can decode from any
//    keyframe. Evidence: earlier board test showed feeding raw mp4 packets
//    directly caused "Fail to DEC_PIC_HDR ... SEQERR(00005000)".
//  - Raw AnnexB elementary stream (.h264/.h265): packets are split on
//    00 00 01 / 00 00 00 01 start codes.
//  - RTSP (rtsp:// URL): opened through libavformat with rtsp_transport,
//    timeout, and reconnect support (see OpenRtsp).
//
// The source reads the whole AnnexB stream into memory once (~300 MB per
// project video); the project supports at most 4 sources (one per thread,
// ~1.2 GB total) and the board has 12 GB of RAM.
class StreamSource {
 public:
  StreamSource() = default;
  ~StreamSource() { Close(); }
  StreamSource(const StreamSource&) = delete;
  StreamSource& operator=(const StreamSource&) = delete;

  // Opens a local file / container. Returns false on failure (see error()).
  bool Open(const std::string& path);

  // Opens an RTSP URL. transport is "tcp" or "udp"; timeout_ms is the socket
  // timeout used while reading; reconnect_ms is the wait between reconnect
  // attempts and max_reconnects the number of attempts per failure (0 =
  // unlimited). Returns false on failure (see error()).
  bool OpenRtsp(const std::string& url, const std::string& transport,
                int timeout_ms, int reconnect_ms = 1000,
                int max_reconnects = 5);

  void Close();

  // Reads the next access unit into *buf. Returns:
  //   1 -> buf holds one packet; *pts is its timestamp in seconds or -1
  //   0 -> end of input
  //  -1 -> error (see error())
  int Next(std::vector<uint8_t>* buf, double* pts);

  int width() const { return width_; }
  int height() const { return height_; }
  bool is_annexb() const { return annexb_; }
  bool is_rtsp() const { return is_rtsp_; }
  const std::string& error() const { return error_; }

 private:
  bool OpenAnnexB(const std::string& path);
  bool OpenInput(const std::string& path, bool is_rtsp);
  int NextAnnexB(std::vector<uint8_t>* buf, double* pts);
  int NextContainer(std::vector<uint8_t>* buf, double* pts);
  bool ReconnectRtsp();

  bool annexb_ = false;
  bool passthrough_ = false;    // container stream whose packets are AnnexB
  bool checked_first_packet_ = false;
  void* fmt_ctx_ = nullptr;     // AVFormatContext* (opaque)
  void* pkt_ = nullptr;         // AVPacket* (opaque)
  int video_stream_ = -1;
  std::vector<uint8_t> extradata_;  // AnnexB SPS/PPS prefix (container path)
  int width_ = 0;
  int height_ = 0;
  std::string error_;

  // RTSP state
  bool is_rtsp_ = false;
  std::string rtsp_url_;
  std::string rtsp_transport_ = "tcp";
  int rtsp_timeout_ms_ = 3000;
  int rtsp_reconnect_ms_ = 1000;
  int rtsp_max_reconnects_ = 5;
  int rtsp_reconnects_ = 0;

  // AnnexB reader state
  std::vector<uint8_t> data_;
  size_t pos_ = 0;
  uint64_t frame_index_ = 0;
};

#endif  // SRC_DECODE_STREAM_SOURCE_H