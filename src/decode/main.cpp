// ZhengYuan_Visual 解码侧入口：4 路视频源 → VPU 硬件解码 → NV12 输出。
//
// 用法：
//   vdec --config config/app.yaml [--frames N] [--keep N] [--out-dir DIR]
//        [--stream ID] [--help]
//
//   --config   主配置（读取 video.streams 的 4 路源）
//   --frames   每路最多解码的包数（未指定 = 全部）
//   --keep     每路写入 NV12 文件的前 N 帧（未指定 = 不写文件）
//   --out-dir  NV12 输出目录（默认 output/decode）
//   --stream   只解码指定 id 的一路（调试用）
//
// 注意：--frames 不指定时会解完整条视频；--keep 不指定时不落盘（避免写满
// 45G 根分区）。写文件前请确认剩余磁盘空间。
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <thread>
#include <vector>

#include "adapt/hb_vdec.h"
#include "src/decode/decode_config.h"
#include "src/decode/frame_sink.h"
#include "src/decode/stream_source.h"

namespace {

struct Options {
  std::string config = "config/app.yaml";
  int frames = -1;        // -1 = all
  int keep = -1;          // -1 = no file written; 0 = all frames; N = first N
  std::string out_dir = "output/decode";
  int stream = -1;        // -1 = all streams
};

struct StreamResult {
  int id = 0;
  std::string name;
  bool ok = false;
  int packets_read = 0;
  uint64_t frames_decoded = 0;
  uint64_t frames_written = 0;
  double wall_s = 0.0;
  std::string error;
};

void PrintUsage(const char* prog) {
  std::printf(
      "Usage: %s [--config FILE] [--frames N] [--keep N] [--out-dir DIR]\n"
      "          [--stream ID] [--help]\n"
      "  --frames N   max packets per stream (default: all)\n"
      "  --keep N     write first N NV12 frames per stream; 0 = all frames;\n"
      "               default: do not write files\n"
      "  --out-dir    NV12 output directory (default output/decode)\n"
      "  --stream ID  decode only this stream id\n",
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

StreamResult RunOne(const StreamConfig& sc, const Options& opt) {
  StreamResult r;
  r.id = sc.id;
  r.name = sc.name;
  const auto t0 = std::chrono::steady_clock::now();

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

  Nv12FileSink sink;
  const std::string out_path = opt.out_dir + "/" + sc.name + ".nv12";
  const bool want_write = (opt.keep >= 0);
  if (want_write) {
    if (!sink.Open(out_path)) {
      r.error = "cannot open output: " + out_path;
      dec.Close();
      return r;
    }
  }

  std::vector<uint8_t> packet;
  double pts = -1.0;
  uint64_t decoded = 0;
  uint64_t written = 0;
  bool write_failed = false;
  const uint64_t keep_limit =
      (opt.keep > 0) ? static_cast<uint64_t>(opt.keep) : 0;  // 0 = unlimited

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
    // Feed; on "no input buffer" drain output and retry with the same packet.
    // A fatal feed error (e.g. packet larger than the bitstream buffer) stops
    // this stream instead of spinning forever.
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
      r.error = "write failed";
      break;
    }
  }

  // End of stream: ask the decoder for the remaining buffered frames. Skip
  // when nothing was fed: with no sequence header the SDK decoder rejects
  // the EOS packet and reports an error (seen with --frames 0).
  if (r.error.empty() && packets > 0) {
    if (!dec.FeedEos()) {
      r.error = "decoder feed eos failed";
    } else {
      // Drain until no more frames are produced. Under 4-stream load the VPU
      // (single engine, serial) can take noticeably longer to emit the tail,
      // so idle out only after ~0.5 s without a new frame.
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
        } else if (++idle >= 100) {  // 100 * 5 ms ≈ 0.5 s
          break;
        }
      }
    }
  }
  dec.Close();
  if (want_write) sink.Close();

  r.packets_read = packets;
  r.frames_decoded = decoded;
  r.frames_written = written;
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
  if (opt.keep >= 0) {
    std::error_code ec;
    std::filesystem::create_directories(opt.out_dir, ec);
    if (ec) {
      std::fprintf(stderr, "cannot create %s: %s\n", opt.out_dir.c_str(),
                   ec.message().c_str());
      return 2;
    }
  } else {
    std::fprintf(stdout,
                 "[warn] --keep not given: frames are decoded but no NV12 file "
                 "is written\n");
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
        "wall=%.2fs%s%s\n",
        r.id, r.name.c_str(), r.ok ? 1 : 0, r.packets_read,
        static_cast<unsigned long long>(r.frames_decoded),
        static_cast<unsigned long long>(r.frames_written), r.wall_s,
        r.error.empty() ? "" : " err=", r.error.c_str());
    if (!r.ok) rc = 1;
  }
  return rc;
}
