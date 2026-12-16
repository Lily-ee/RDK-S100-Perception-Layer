#ifndef SRC_DECODE_STREAM_SOURCE_H
#define SRC_DECODE_STREAM_SOURCE_H

#include <cstdint>
#include <string>
#include <vector>

// Reads one access unit (packet) per Next() call from a video file.
//
// Supported inputs:
//  - MP4/MOV/MKV container with H.264 (avc1): packets are length-prefixed
//    (AVCC); they are converted to AnnexB start codes and the stream's
//    SPS/PPS (extradata) is prepended so the VPU decoder can decode from any
//    keyframe. Evidence: earlier board test showed feeding raw mp4 packets
//    directly caused "Fail to DEC_PIC_HDR ... SEQERR(00005000)".
//  - Raw AnnexB elementary stream (.h264/.h265): packets are split on
//    00 00 01 / 00 00 00 01 start codes.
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

  // Opens a file. Returns false on failure (see error()).
  bool Open(const std::string& path);
  void Close();

  // Reads the next access unit into *buf. Returns:
  //   1 -> buf holds one packet; *pts is its timestamp in seconds or -1
  //   0 -> end of input
  //  -1 -> error (see error())
  int Next(std::vector<uint8_t>* buf, double* pts);

  int width() const { return width_; }
  int height() const { return height_; }
  bool is_annexb() const { return annexb_; }
  const std::string& error() const { return error_; }

 private:
  bool OpenAnnexB(const std::string& path);
  int NextAnnexB(std::vector<uint8_t>* buf, double* pts);
  int NextContainer(std::vector<uint8_t>* buf, double* pts);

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

  // AnnexB reader state
  std::vector<uint8_t> data_;
  size_t pos_ = 0;
  uint64_t frame_index_ = 0;
};

#endif  // SRC_DECODE_STREAM_SOURCE_H
