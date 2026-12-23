#ifndef SRC_DECODE_DECODE_CONFIG_H
#define SRC_DECODE_DECODE_CONFIG_H

#include <string>
#include <vector>

struct StreamConfig {
  int id = 0;
  std::string name;   // camera_north ...
  std::string dir;    // north ...
  std::string type;   // file | rtsp
  std::string src;    // path relative to project root or absolute, or rtsp:// URL
  int fps = 0;
  int width = 0;
  int height = 0;
};

// Video-level options (config/app.yaml `video:` section). Used for RTSP input.
struct VideoOptions {
  std::string transport = "tcp";   // rtsp_transport: tcp | udp
  int timeout_ms = 3000;           // RTSP socket timeout
  int reconnect_ms = 1000;         // wait between reconnect attempts
  int max_reconnects = 5;          // 0 = unlimited
};

// Time-level options (config/app.yaml `time:` section).
struct TimeOptions {
  std::string capture_source = "sei";  // sei | rtcp_sr | decode_time
  int slot_ms = 80;                    // observed_at slot size in ms
  // File-source PTS + epoch anchor: when > 0 and the source is a file, the
  // capture time becomes video_start_epoch + source PTS (maps video time back
  // to NTP epoch). Key omitted = disabled (fall back to capture_source logic);
  // an explicit 0 is rejected by LoadTimeOptions (must be > 0). Must be <= now
  // (contract: observed_at <= now); no future-timestamp guard in code.
  double video_start_epoch = 0.0;
};

// Shared-memory bridge options (config/app.yaml `shm:` section).
struct ShmOptions {
  std::string name = "/zhenguan_visual_frames";  // POSIX shm object name
  int slots_per_stream = 8;                      // ring slots per stream
};

// Minimal parser for config/app.yaml `video.streams` (list of flow-style
// maps). Only the fields the decode module needs are extracted; unknown
// content is ignored. Returns false on malformed input.
bool LoadStreamConfigs(const std::string& yaml_path,
                       std::vector<StreamConfig>* out, std::string* error);

// Parses the video-level options (`video.transport`, `video.rtsp_timeout_ms`,
// `video.reconnect_ms`, `video.max_reconnects`) from config/app.yaml.
// Missing keys keep the defaults. Returns false on malformed input.
bool LoadVideoOptions(const std::string& yaml_path, VideoOptions* out,
                      std::string* error);

// Parses the time-level options (`time.capture_source`, `time.slot_ms`,
// `time.video_start_epoch`).
bool LoadTimeOptions(const std::string& yaml_path, TimeOptions* out,
                     std::string* error);

// Parses the shm-level options (`shm.name`, `shm.slots_per_stream`).
bool LoadShmOptions(const std::string& yaml_path, ShmOptions* out,
                    std::string* error);

// Validates a stream entry: type must be "file" or "rtsp"; a file src must
// not be an rtsp:// URL, and an rtsp src must be one. Returns false with a
// human-readable *error on mismatch.
bool ValidateStreamConfig(const StreamConfig& sc, std::string* error);

#endif  // SRC_DECODE_DECODE_CONFIG_H