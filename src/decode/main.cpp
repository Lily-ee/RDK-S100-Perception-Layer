// ZhengYuan_Visual 解码侧入口：4 路视频源 → VPU 硬件解码 → VPS 硬件缩放
// → letterbox 补边 → FrameMeta（打时间戳）→ 输出。
//
// 用法：
//   vdec --config config/app.yaml [--frames N] [--keep N] [--out-dir DIR]
//        [--stream ID] [--help]
//
//   --config   主配置（读取 video.streams 的 4 路源）
//   --frames   每路最多解码的包数（未指定 = 全部）
//   --keep     每路把前 N 帧的 4K NV12 写入文件（未指定 = 不写；调试用，需 --out-dir）
//   --out-dir  可选：额外把 960 NV12 + meta 写文件到此目录（默认只写共享内存）
//   --stream   只解码指定 id 的一路（调试用）
//
// 默认流程（打时间戳并入默认流程，无开关）：
//   CPU1..4 各一个解码线程（按流序号 0..3 绑 CPU1..4）；每线程：
//   StreamSource(file/rtsp) → HbVdec(VPU 硬解 4K) →
//   HbVps(VPS PYM 全幅缩放 → 960x506) → letterbox 补边 → 960x960 NV12 +
//   FrameMeta{stream_id, seq, buf_id, ts_capture, observed_at}。
//   每帧发布到共享内存帧池 + 每路元数据环形缓冲（src/common/frame_shm）。
//   加 --out-dir 时同时写文件：<out-dir>/<name>_960.nv12 与 <name>_meta.jsonl。
//
// 时间戳：capture_source=sei 时从 SEI 取采集时刻（找不到时回退到
// CLOCK_REALTIME 并打印警告）；capture_source=decode_time 时用帧回调时刻
// 的 CLOCK_REALTIME。observed_at=floor(ts_capture/slot)*slot（slot 由
// config time.slot_ms 指定，默认 80ms）。
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <pthread.h>
#include <sched.h>
#include <string>
#include <thread>
#include <vector>

#include "src/common/frame_shm.h"
#include "adapt/hb_vdec.h"
#include "adapt/hb_vps.h"
#include "src/decode/decode_config.h"
#include "src/decode/frame_meta.h"
#include "src/decode/frame_sink.h"
#include "src/decode/letterbox.h"
#include "src/decode/sei_time.h"
#include "src/decode/stream_source.h"

namespace {

constexpr int kCanvas = 960;  // model input canvas (app.yaml model 960x960)

struct Options {
  std::string config = "config/app.yaml";
  int frames = -1;        // -1 = all
  int keep = -1;          // -1 = no raw 4K file written; 0 = all; N = first N
  std::string out_dir;    // "" = shared memory only (default); else dump files here
  int stream = -1;        // -1 = all streams
};

struct StreamResult {
  int id = 0;
  std::string name;
  bool ok = false;
  int packets_read = 0;
  uint64_t frames_decoded = 0;
  uint64_t frames_written = 0;   // 4K raw (--keep)
  uint64_t frames_scaled = 0;    // 960x960 letterbox
  double wall_s = 0.0;
  std::string error;
};

void PrintUsage(const char* prog) {
  std::printf(
      "Usage: %s [--config FILE] [--frames N] [--keep N] [--out-dir DIR]\n"
      "          [--stream ID] [--help]\n"
      "  --frames N   max packets per stream (default: all)\n"
      "  --keep N     write first N 4K NV12 frames per stream (debug only);\n"
      "               default: do not write 4K files\n"
      "  --out-dir    optional file dump directory (default: shared memory only)\n"
      "  --stream ID  decode only this stream id\n"
      "Default flow publishes 960x960 NV12 + FrameMeta to shared memory.\n",
      prog);
}

// Parses a non-negative decimal integer; returns false on garbage.
bool ParseInt(const char* s, int* out) {
  if (s == nullptr || *s == '\0') return false;
  char* end = nullptr;
  long v = std::strtol(s, &end, 10);
  if (end == s || *end != '\0' || v < 0 || v > 1000000000L) return false;
  *out = static_cast<int>(v);
  return true;
}

bool ParseArgs(int argc, char** argv, Options* o) {
  for (int i = 1; i < argc; ++i) {
    const std::string a = argv[i];
    auto next = [&](const char* name) -> const char* {
      if (i + 1 >= argc) {
        std::fprintf(stderr, "missing value for %s\n", name);
        return nullptr;
      }
      return argv[++i];
    };
    if (a == "--help" || a == "-h") {
      PrintUsage(argv[0]);
      std::exit(0);
    } else if (a == "--config") {
      const char* v = next("--config");
      if (!v) return false;
      o->config = v;
    } else if (a == "--frames") {
      const char* v = next("--frames");
      if (!v) return false;
      if (!ParseInt(v, &o->frames)) {
        std::fprintf(stderr, "invalid --frames: %s\n", v);
        return false;
      }
    } else if (a == "--keep") {
      const char* v = next("--keep");
      if (!v) return false;
      if (!ParseInt(v, &o->keep)) {
        std::fprintf(stderr, "invalid --keep: %s\n", v);
        return false;
      }
    } else if (a == "--out-dir") {
      const char* v = next("--out-dir");
      if (!v) return false;
      o->out_dir = v;
    } else if (a == "--stream") {
      const char* v = next("--stream");
      if (!v) return false;
      if (!ParseInt(v, &o->stream)) {
        std::fprintf(stderr, "invalid --stream: %s\n", v);
        return false;
      }
    } else {
      std::fprintf(stderr, "unknown option: %s\n", a.c_str());
      PrintUsage(argv[0]);
      return false;
    }
  }
  return true;
}

// Pins the current thread to one CPU (architecture §5: decode threads on
// CPU1..4). Returns true on success.
bool PinThreadToCpu(int cpu) {
  cpu_set_t set;
  CPU_ZERO(&set);
  CPU_SET(cpu, &set);
  return pthread_setaffinity_np(pthread_self(), sizeof(set), &set) == 0;
}

double NowRealtimeSeconds() {
  struct timespec ts;
  clock_gettime(CLOCK_REALTIME, &ts);
  return ts.tv_sec + ts.tv_nsec / 1e9;
}

StreamResult RunOne(const StreamConfig& sc, int cpu, const VideoOptions& vopt,
                    const TimeOptions& topt, const Options& opt,
                    zy_shm::FrameShmWriter* shm) {
  StreamResult r;
  r.id = sc.id;
  r.name = sc.name;
  const auto t0 = std::chrono::steady_clock::now();

  // Architecture §5: 4 decode threads -> CPU1..4, by stream sequence index
  // (not by stream id).
  if (!PinThreadToCpu(cpu)) {
    std::fprintf(stderr, "[stream %d] pin to cpu%d failed\n", sc.id, cpu);
  }

  StreamSource src;
  bool opened = false;
  if (sc.type == "rtsp") {
    opened = src.OpenRtsp(sc.src, vopt.transport, vopt.timeout_ms,
                          vopt.reconnect_ms, vopt.max_reconnects);
  } else {
    opened = src.Open(sc.src);
  }
  if (!opened) {
    r.error = "open source failed: " + src.error();
    return r;
  }
  // Use the actual stream size as the truth. Config w/h must match.
  const int src_w = src.width();
  const int src_h = src.height();
  std::printf("[stream %d %s] source: %dx%d %s (%s)\n", sc.id,
              sc.name.c_str(), src_w, src_h,
              src.is_annexb() ? "annexb" : (src.is_rtsp() ? "rtsp" : "container"),
              sc.type.c_str());
  if (src_w <= 0 || src_h <= 0) {
    r.error = "stream has no valid video size";
    return r;
  }
  if (src_w != sc.width || src_h != sc.height) {
    r.error = "config w/h (" + std::to_string(sc.width) + "x" +
              std::to_string(sc.height) + ") != actual source (" +
              std::to_string(src_w) + "x" + std::to_string(src_h) + ")";
    return r;
  }

  HbVdec dec;
  // bitstream_buf_count=8 (default 6): extra input-buffer headroom for
  // I-frame bursts.
  if (!dec.Open(HbVdec::Codec::kH264, src_w, src_h, /*frame_buf_count=*/6,
                /*bitstream_buf_count=*/8)) {
    r.error = "decoder open failed";
    return r;
  }

  LetterboxParams lb;
  if (!MakeLetterboxParams(src_w, src_h, kCanvas, &lb)) {
    r.error = "letterbox params failed";
    dec.Close();
    return r;
  }
  const int scaled_w = lb.content_w;
  const int scaled_h = lb.content_h;

  HbVps vps;
  Nv12FileSink sink;
  Nv12FileSink scaled_sink;
  FILE* meta_file = nullptr;
  const bool want_dump = !opt.out_dir.empty();
  const bool want_write = want_dump && (opt.keep >= 0);
  const std::string out_path = opt.out_dir + "/" + sc.name + ".nv12";
  const std::string scaled_path = opt.out_dir + "/" + sc.name + "_960.nv12";
  const std::string meta_path = opt.out_dir + "/" + sc.name + "_meta.jsonl";
  if (!vps.Open(src_w, src_h, scaled_w, scaled_h)) {
    r.error = "vps open failed";
    dec.Close();
    return r;
  }
  if (want_write && !sink.Open(out_path)) {
    r.error = "cannot open output: " + out_path;
    vps.Close();
    dec.Close();
    return r;
  }
  if (want_dump && !scaled_sink.Open(scaled_path)) {
    r.error = "cannot open scaled output: " + scaled_path;
    if (want_write) sink.Close();
    vps.Close();
    dec.Close();
    return r;
  }
  if (want_dump) {
    meta_file = std::fopen(meta_path.c_str(), "w");
    if (meta_file == nullptr) {
      r.error = "cannot open meta file: " + meta_path;
      scaled_sink.Close();
      if (want_write) sink.Close();
      vps.Close();
      dec.Close();
      return r;
    }
  }

  // 960x960 letterbox canvas buffers (Y: 960*960, UV: 480*480*2).
  std::vector<uint8_t> canvas_y(static_cast<size_t>(kCanvas) * kCanvas);
  std::vector<uint8_t> canvas_uv(static_cast<size_t>(kCanvas) * kCanvas / 2);

  std::vector<uint8_t> packet;
  double pts = -1.0;
  uint64_t decoded = 0;
  uint64_t written = 0;
  uint64_t scaled = 0;
  uint32_t seq = shm != nullptr
                     ? static_cast<uint32_t>(shm->resume_seq(
                           static_cast<uint64_t>(sc.id)))
                     : 0;
  bool write_failed = false;
  const uint64_t keep_limit =
      (opt.keep > 0) ? static_cast<uint64_t>(opt.keep) : 0;  // 0 = unlimited
  // Capture time per fed packet (FIFO): SEI time when available, else NaN so
  // the frame callback falls back to decode time.
  std::deque<double> pkt_capture;
  bool warned_no_sei = false;
  const double slot = static_cast<double>(topt.slot_ms) / 1000.0;

  // VPS result callback: compose the letterbox canvas (consumed right after
  // Scale() returns, in the frame callback below).
  vps.SetOutCallback([&](const uint8_t* y, const uint8_t* uv, int /*w*/, int /*h*/,
                         int stride, int vstride) {
    if (!ComposeLetterbox(lb, y, uv, stride, vstride, canvas_y.data(),
                          canvas_uv.data())) {
      write_failed = true;
    }
  });

  dec.SetFrameCallback([&](const uint8_t* y, const uint8_t* uv, int w, int h,
                           int stride, int vstride, uint64_t) {
    ++decoded;
    if (want_write && (keep_limit == 0 || written < keep_limit)) {
      if (!sink.Write(y, uv, w, h, stride, vstride)) {
        write_failed = true;
      } else {
        ++written;
      }
    }
    // Capture time: SEI time assigned to this packet; else decode time.
    double ts_capture;
    if (!pkt_capture.empty()) {
      ts_capture = pkt_capture.front();
      pkt_capture.pop_front();
    } else {
      ts_capture = -1.0;
    }
    if (ts_capture <= 0.0) {
      if (topt.capture_source == "sei" && !warned_no_sei) {
        warned_no_sei = true;
        std::fprintf(stderr,
                     "[stream %d %s] warning: capture_source=sei but no SEI "
                     "capture time found in the stream; falling back to "
                     "decode_time (CLOCK_REALTIME)\n",
                     sc.id, sc.name.c_str());
      }
      ts_capture = NowRealtimeSeconds();
    }
    const double observed_at = QuantizeToSlot(ts_capture, slot);
    if (!vps.Scale(y, uv, w, h, stride, vstride)) {
      write_failed = true;
      return;
    }
    if (write_failed) {
      return;  // ComposeLetterbox failed inside the VPS callback
    }
    ++scaled;
    if (shm != nullptr &&
        !shm->Write(static_cast<uint64_t>(sc.id), seq, ts_capture, observed_at,
                    canvas_y.data(), canvas_uv.data())) {
      write_failed = true;
      return;
    }
    if (want_dump) {
      const uint64_t buf_id = seq % shm->slots_per_stream();
      if (!scaled_sink.Write(canvas_y.data(), canvas_uv.data(), kCanvas, kCanvas,
                             kCanvas, kCanvas)) {
        write_failed = true;
        return;
      }
      if (std::fprintf(meta_file,
                       "{\"stream_id\":%u,\"seq\":%u,\"buf_id\":%llu,"
                       "\"ts_capture\":%.6f,\"observed_at\":%.6f}\n",
                       static_cast<unsigned>(sc.id), seq,
                       static_cast<unsigned long long>(buf_id),
                       ts_capture, observed_at) < 0) {
        write_failed = true;
        return;
      }
    }
    ++seq;
  });

  int packets = 0;
  // File-source real-time pacing (MP4 mimics RTSP): feed packets at the source
  // PTS cadence (12.5 fps -> 80 ms/frame) so the shared-memory ring is never
  // flooded and observed_at (decode_time) keeps real video spacing. RTSP
  // sources already arrive in real time; no extra pacing there.
  const bool pace = (sc.type != "rtsp");
  bool pace_init = false;
  double pace_pts0 = 0.0;
  const auto pace_wall0 = std::chrono::steady_clock::now();
  for (;;) {
    if (opt.frames >= 0 && packets >= opt.frames) break;
    const int n = src.Next(&packet, &pts);
    if (n == 0) break;
    if (n < 0) {
      r.error = "source read failed: " + src.error();
      break;
    }
    ++packets;
    if (pace && pts >= 0.0) {
      if (!pace_init) {
        pace_init = true;
        pace_pts0 = pts;
      }
      const double target_s = pts - pace_pts0;
      const auto target = pace_wall0 +
          std::chrono::duration_cast<std::chrono::steady_clock::duration>(
              std::chrono::duration<double>(target_s));
      // Sleep until the source-PTS instant; if the decoder is behind (target
      // already passed) this returns immediately (never blocks).
      std::this_thread::sleep_until(target);
    }
    // Capture time for this access unit: SEI (when configured) or NaN.
    double sei_ts = -1.0;
    if (topt.capture_source == "sei" && !packet.empty()) {
      double t = 0.0;
      if (ParseSeiCaptureTime(packet.data(), packet.size(), &t)) sei_ts = t;
    }
    // File source with a configured epoch anchor: capture time = anchor + PTS
    // (maps the video's PTS timeline back to NTP epoch). RTSP keeps its own
    // real capture-time source (SEI / decode_time) — never altered by this.
    if (sc.type != "rtsp" && topt.video_start_epoch > 0.0 && pts >= 0.0) {
      sei_ts = topt.video_start_epoch + pts;
    }
    pkt_capture.push_back(sei_ts);
    while (true) {
      HbVdec::FeedResult fr = dec.Feed(
          packet.data(), static_cast<uint32_t>(packet.size()),
          static_cast<uint64_t>(pts < 0 ? 0 : pts * 1000000.0));
      if (fr == HbVdec::FeedResult::kOk) break;
      if (fr == HbVdec::FeedResult::kFatal) {
        r.error = "decoder feed failed";
        break;
      }
      if (!dec.Drain()) {
        r.error = "decoder drain failed";
        break;
      }
    }
    if (!r.error.empty()) break;
    if (!dec.Drain()) {
      r.error = "decoder drain failed";
      break;
    }
    if (write_failed) {
      r.error = "write/scale failed";
      break;
    }
  }

  if (r.error.empty() && packets > 0) {
    if (!dec.FeedEos()) {
      r.error = "decoder feed eos failed";
    } else {
      uint64_t prev = decoded;
      int idle = 0;
      for (int i = 0; i < 2000; ++i) {
        if (!dec.Drain()) {
          r.error = "decoder drain(eos) failed";
          break;
        }
        if (decoded != prev) {
          prev = decoded;
          idle = 0;
        } else if (++idle >= 100) {
          break;
        }
      }
    }
  }
  if (write_failed && r.error.empty()) r.error = "write/scale failed";
  dec.Close();
  if (want_write) sink.Close();
  vps.Close();
  scaled_sink.Close();
  if (meta_file) std::fclose(meta_file);

  r.packets_read = packets;
  r.frames_decoded = decoded;
  r.frames_written = written;
  r.frames_scaled = scaled;
  r.wall_s = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0)
                 .count();
  r.ok = r.error.empty();
  return r;
}

}  // namespace

int main(int argc, char** argv) {
  Options opt;
  if (!ParseArgs(argc, argv, &opt)) return 2;

  std::vector<StreamConfig> streams;
  std::string err;
  if (!LoadStreamConfigs(opt.config, &streams, &err)) {
    std::fprintf(stderr, "config error: %s\n", err.c_str());
    return 2;
  }
  VideoOptions vopt;
  if (!LoadVideoOptions(opt.config, &vopt, &err)) {
    std::fprintf(stderr, "config error: %s\n", err.c_str());
    return 2;
  }
  TimeOptions topt;
  if (!LoadTimeOptions(opt.config, &topt, &err)) {
    std::fprintf(stderr, "config error: %s\n", err.c_str());
    return 2;
  }
  ShmOptions shopt;
  if (!LoadShmOptions(opt.config, &shopt, &err)) {
    std::fprintf(stderr, "config error: %s\n", err.c_str());
    return 2;
  }
  for (const auto& s : streams) {
    std::string verr;
    if (!ValidateStreamConfig(s, &verr)) {
      std::fprintf(stderr, "config error: %s\n", verr.c_str());
      return 2;
    }
  }
  std::vector<StreamConfig> selected;
  for (const auto& s : streams) {
    if (opt.stream < 0 || s.id == opt.stream) selected.push_back(s);
  }
  if (selected.empty()) {
    std::fprintf(stderr, "no matching stream\n");
    return 2;
  }
  if (!opt.out_dir.empty()) {
    std::error_code ec;
    std::filesystem::create_directories(opt.out_dir, ec);
    if (ec) {
      std::fprintf(stderr, "cannot create %s: %s\n", opt.out_dir.c_str(),
                   ec.message().c_str());
      return 2;
    }
  }

  // Shared-memory frame pool sized by the total configured streams (ids 0..n-1
  // address the per-stream rings; --stream still writes into its own id's ring).
  zy_shm::FrameShmWriter shm;
  if (!shm.Open(shopt.name, static_cast<uint64_t>(streams.size()),
                static_cast<uint64_t>(shopt.slots_per_stream), kCanvas,
                kCanvas)) {
    std::fprintf(stderr, "shm open failed: %s\n", shm.error().c_str());
    return 2;
  }

  const size_t n = selected.size();
  std::vector<StreamResult> results(n);
  std::vector<std::thread> threads;
  threads.reserve(n);
  for (size_t i = 0; i < n; ++i) {
    // Bind decode thread i to CPU1..4 by stream sequence index (i), not id.
    threads.emplace_back([&, i]() {
      results[i] = RunOne(selected[i], 1 + static_cast<int>(i), vopt, topt,
                          opt, &shm);
    });
  }
  for (auto& t : threads) t.join();
  shm.Close();

  int rc = 0;
  for (const auto& r : results) {
    std::printf(
        "[result] stream=%d name=%s ok=%d packets=%d decoded=%llu written=%llu "
        "scaled=%llu wall=%.2fs%s%s\n",
        r.id, r.name.c_str(), r.ok ? 1 : 0, r.packets_read,
        static_cast<unsigned long long>(r.frames_decoded),
        static_cast<unsigned long long>(r.frames_written),
        static_cast<unsigned long long>(r.frames_scaled), r.wall_s,
        r.error.empty() ? "" : " err=", r.error.c_str());
    if (!r.ok) rc = 1;
  }
  return rc;
}