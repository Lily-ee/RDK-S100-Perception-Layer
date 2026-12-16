// ZhengYuan_Visual 解码侧入口：4 路视频源 → VPU 硬件解码 → VPS 硬件缩放
// → letterbox 补边 → FrameMeta → 输出。
//
// 用法：
//   vdec --config config/app.yaml [--frames N] [--keep N] [--out-dir DIR]
//        [--stream ID] [--scaled] [--help]
//
//   --config   主配置（读取 video.streams 的 4 路源）
//   --frames   每路最多解码的包数（未指定 = 全部）
//   --keep     每路把前 N 帧的 4K NV12 写入文件（未指定 = 不写）
//   --out-dir  NV12 输出目录（默认 output/decode）
//   --stream   只解码指定 id 的一路（调试用）
//   --scaled   每路把前 N 帧的 letterbox 960x960 NV12 写到 out-dir/<name>_960.nv12
//              并把 FrameMeta 写到 out-dir/<name>_meta.jsonl
//
// 架构（architecture.md §5/§6）：
//   CPU1..4 各一个解码线程；每线程：StreamSource → HbVdec(VPU 硬解 4K) →
//   HbVps(VPS PYM 全幅缩放 → 960x506) → letterbox 补边 → 960x960 NV12 +
//   FrameMeta{stream_id, seq, ts_capture, observed_at}。
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <pthread.h>
#include <sched.h>
#include <string>
#include <thread>
#include <vector>

#include "adapt/hb_vdec.h"
#include "adapt/hb_vps.h"
#include "src/decode/decode_config.h"
#include "src/decode/frame_meta.h"
#include "src/decode/frame_sink.h"
#include "src/decode/letterbox.h"
#include "src/decode/stream_source.h"

namespace {

constexpr int kCanvas = 960;      // model input canvas (app.yaml model 960x960)
constexpr double kSlotSeconds = 0.08;  // 80 ms time slot (app.yaml time.slot_ms=80)

struct Options {
  std::string config = "config/app.yaml";
  int frames = -1;        // -1 = all
  int keep = -1;          // -1 = no file written; 0 = all frames; N = first N
  std::string out_dir = "output/decode";
  int stream = -1;        // -1 = all streams
  bool scaled = false;    // write letterbox 960x960 + FrameMeta
};

struct StreamResult {
  int id = 0;
  std::string name;
  bool ok = false;
  int packets_read = 0;
  uint64_t frames_decoded = 0;
  uint64_t frames_written = 0;
  uint64_t frames_scaled = 0;
  double wall_s = 0.0;
  std::string error;
};

void PrintUsage(const char* prog) {
  std::printf(
      "Usage: %s [--config FILE] [--frames N] [--keep N] [--out-dir DIR]\n"
      "          [--stream ID] [--scaled] [--help]\n"
      "  --frames N   max packets per stream (default: all)\n"
      "  --keep N     write first N 4K NV12 frames per stream; 0 = all frames;\n"
      "               default: do not write files\n"
      "  --out-dir    output directory (default output/decode)\n"
      "  --stream ID  decode only this stream id\n"
      "  --scaled     write letterbox 960x960 NV12 + FrameMeta JSONL\n",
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
    } else if (a == "--scaled") {
      o->scaled = true;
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

StreamResult RunOne(const StreamConfig& sc, const Options& opt) {
  StreamResult r;
  r.id = sc.id;
  r.name = sc.name;
  const auto t0 = std::chrono::steady_clock::now();

  // Architecture §5: stream i -> CPU1..4 (4 decode threads).
  if (!PinThreadToCpu(1 + sc.id)) {
    std::fprintf(stderr, "[stream %d] pin to cpu%d failed\n", sc.id, 1 + sc.id);
  }

  StreamSource src;
  if (!src.Open(sc.src)) {
    r.error = "open source failed: " + src.error();
    return r;
  }
  std::printf("[stream %d %s] source: %dx%d %s\n", sc.id, sc.name.c_str(),
              src.width(), src.height(),
              src.is_annexb() ? "annexb" : "container");

  HbVdec dec;
  if (!dec.Open(HbVdec::Codec::kH264, sc.width, sc.height)) {
    r.error = "decoder open failed";
    return r;
  }

  // Letterbox geometry for this source frame size.
  LetterboxParams lb;
  if (!MakeLetterboxParams(sc.width, sc.height, kCanvas, &lb)) {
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
  const bool want_write = (opt.keep >= 0);
  const bool want_write_scaled = (opt.scaled);
  const std::string out_path = opt.out_dir + "/" + sc.name + ".nv12";
  const std::string scaled_path = opt.out_dir + "/" + sc.name + "_960.nv12";
  const std::string meta_path = opt.out_dir + "/" + sc.name + "_meta.jsonl";
  if (want_write && !sink.Open(out_path)) {
    r.error = "cannot open output: " + out_path;
    dec.Close();
    return r;
  }
  if (want_write_scaled) {
    if (!vps.Open(sc.width, sc.height, scaled_w, scaled_h)) {
      r.error = "vps open failed";
      dec.Close();
      return r;
    }
    if (!scaled_sink.Open(scaled_path)) {
      r.error = "cannot open scaled output: " + scaled_path;
      vps.Close();
      dec.Close();
      return r;
    }
    meta_file = std::fopen(meta_path.c_str(), "w");
    if (meta_file == nullptr) {
      r.error = "cannot open meta file: " + meta_path;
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
  uint32_t seq = 0;
  bool write_failed = false;
  const uint64_t keep_limit =
      (opt.keep > 0) ? static_cast<uint64_t>(opt.keep) : 0;  // 0 = unlimited

  // VPS result callback: compose the letterbox canvas and write it.
  vps.SetOutCallback([&](const uint8_t* y, const uint8_t* uv, int /*w*/, int /*h*/,
                         int stride, int vstride) {
    if (!ComposeLetterbox(lb, y, uv, stride, vstride, canvas_y.data(),
                          canvas_uv.data())) {
      write_failed = true;
      return;
    }
    if (!scaled_sink.Write(canvas_y.data(), canvas_uv.data(), kCanvas, kCanvas,
                           kCanvas, kCanvas)) {
      write_failed = true;
      return;
    }
    ++scaled;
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
    if (want_write_scaled) {
      // Timestamp: CLOCK_REALTIME at frame receipt (approved for MP4 replay).
      struct timespec ts;
      clock_gettime(CLOCK_REALTIME, &ts);
      const double ts_capture = ts.tv_sec + ts.tv_nsec / 1e9;
      const double observed_at = QuantizeToSlot(ts_capture, kSlotSeconds);
      if (!vps.Scale(y, uv, w, h, stride, vstride)) {
        write_failed = true;
        return;
      }
      FrameMeta m;
      m.stream_id = static_cast<uint32_t>(sc.id);
      m.seq = seq++;
      m.buf_id = 0;
      m.ts_capture = ts_capture;
      m.observed_at = observed_at;
      if (std::fprintf(meta_file,
                       "{\"stream_id\":%u,\"seq\":%u,\"buf_id\":%u,"
                       "\"ts_capture\":%.6f,\"observed_at\":%.6f}\n",
                       m.stream_id, m.seq, m.buf_id, m.ts_capture,
                       m.observed_at) < 0) {
        write_failed = true;
        return;
      }
    }
  });

  int packets = 0;
  for (;;) {
    if (opt.frames >= 0 && packets >= opt.frames) break;
    const int n = src.Next(&packet, &pts);
    if (n == 0) break;
    if (n < 0) {
      r.error = "source read failed: " + src.error();
      break;
    }
    ++packets;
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
  if (want_write_scaled) {
    vps.Close();
    scaled_sink.Close();
    if (meta_file) std::fclose(meta_file);
  }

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
  std::vector<StreamConfig> selected;
  for (const auto& s : streams) {
    if (opt.stream < 0 || s.id == opt.stream) selected.push_back(s);
  }
  if (selected.empty()) {
    std::fprintf(stderr, "no matching stream\n");
    return 2;
  }
  if (opt.keep >= 0 || opt.scaled) {
    std::error_code ec;
    std::filesystem::create_directories(opt.out_dir, ec);
    if (ec) {
      std::fprintf(stderr, "cannot create %s: %s\n", opt.out_dir.c_str(),
                   ec.message().c_str());
      return 2;
    }
  }
  if (opt.keep < 0 && !opt.scaled) {
    std::fprintf(stdout,
                 "[warn] --keep/--scaled not given: frames are decoded but "
                 "nothing is written\n");
  }

  const size_t n = selected.size();
  std::vector<StreamResult> results(n);
  std::vector<std::thread> threads;
  threads.reserve(n);
  for (size_t i = 0; i < n; ++i) {
    threads.emplace_back([&, i]() { results[i] = RunOne(selected[i], opt); });
  }
  for (auto& t : threads) t.join();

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