#include "src/decode/decode_config.h"

#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>

namespace {

std::string Trim(const std::string& s) {
  size_t a = 0, b = s.size();
  while (a < b && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
  while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
  return s.substr(a, b - a);
}

// Strips a trailing '#' comment from a YAML line, but only when the '#'
// is outside quoted strings (so a '#' inside "..." / '...' is preserved).
std::string StripComment(const std::string& line) {
  bool in_single = false;
  bool in_double = false;
  bool escaped = false;
  for (size_t i = 0; i < line.size(); ++i) {
    const char c = line[i];
    if (escaped) {
      escaped = false;
      continue;
    }
    if (in_double && c == '\\') {
      escaped = true;
      continue;
    }
    if (c == '\'' && !in_double) in_single = !in_single;
    else if (c == '"' && !in_single) in_double = !in_double;
    else if (c == '#' && !in_single && !in_double) {
      // A comment starts at '#' (YAML also requires it to be preceded by
      // whitespace or line start; accept either).
      return line.substr(0, i);
    }
  }
  return line;
}

// Extracts the value of `key:` from a flow-style map body `{...}`.
// Handles quoted and unquoted values; returns false if not present.
bool Field(const std::string& body, const std::string& key, std::string* out) {
  const std::string needle = key + ":";
  size_t pos = 0;
  while ((pos = body.find(needle, pos)) != std::string::npos) {
    // must be at start or preceded by space/comma/{
    const bool boundary =
        pos == 0 || body[pos - 1] == ' ' || body[pos - 1] == ',' ||
        body[pos - 1] == '{';
    if (!boundary) {
      pos += needle.size();
      continue;
    }
    size_t v = pos + needle.size();
    while (v < body.size() && std::isspace(static_cast<unsigned char>(body[v]))) ++v;
    std::string val;
    if (v < body.size() && (body[v] == '"' || body[v] == '\'')) {
      const char q = body[v++];
      while (v < body.size() && body[v] != q) {
        if (body[v] == '\\' && v + 1 < body.size()) ++v;
        val.push_back(body[v++]);
      }
    } else {
      while (v < body.size() && body[v] != ',' && body[v] != '}') {
        val.push_back(body[v++]);
      }
    }
    *out = Trim(val);
    return true;
  }
  return false;
}

}  // namespace

bool LoadStreamConfigs(const std::string& yaml_path,
                       std::vector<StreamConfig>* out, std::string* error) {
  out->clear();
  std::ifstream f(yaml_path);
  if (!f) {
    if (error) *error = "cannot open " + yaml_path;
    return false;
  }
  std::string line;
  bool in_streams = false;
  while (std::getline(f, line)) {
    line = StripComment(line);
    const std::string t = Trim(line);
    if (t == "streams:") {
      in_streams = true;
      continue;
    }
    if (in_streams) {
      if (!t.empty() && t[0] != '-' &&
          t.find(':') != std::string::npos && t[0] != '{') {
        // A new top-level key ends the streams list.
        in_streams = false;
        continue;
      }
      if (t.rfind("-", 0) != 0) continue;  // only "- {...}" items
      const size_t lb = t.find('{');
      const size_t rb = t.rfind('}');
      if (lb == std::string::npos || rb == std::string::npos) continue;
      const std::string body = t.substr(lb + 1, rb - lb - 1);
      StreamConfig sc;
      std::string v;
      if (Field(body, "id", &v)) sc.id = std::atoi(v.c_str());
      if (Field(body, "name", &v)) sc.name = v;
      if (Field(body, "dir", &v)) sc.dir = v;
      if (Field(body, "type", &v)) sc.type = v;
      if (Field(body, "src", &v)) sc.src = v;
      if (Field(body, "fps", &v)) sc.fps = std::atoi(v.c_str());
      if (Field(body, "w", &v)) sc.width = std::atoi(v.c_str());
      if (Field(body, "h", &v)) sc.height = std::atoi(v.c_str());
      if (sc.src.empty() || sc.width <= 0 || sc.height <= 0) {
        if (error) *error = "incomplete stream entry: " + t;
        return false;
      }
      out->push_back(sc);
    }
  }
  if (out->empty()) {
    if (error) *error = "no streams found in " + yaml_path;
    return false;
  }
  return true;
}

bool LoadVideoOptions(const std::string& yaml_path, VideoOptions* out,
                      std::string* error) {
  if (out == nullptr) return false;
  std::ifstream g(yaml_path);
  if (!g) {
    if (error) *error = "cannot open " + yaml_path;
    return false;
  }
  bool in_video = false;
  std::string line;
  while (std::getline(g, line)) {
    line = StripComment(line);
    if (line.empty()) continue;
    if (line[0] != ' ' && line[0] != '\t') {
      const size_t colon = line.find(':');
      if (colon == std::string::npos) continue;
      in_video = (Trim(line.substr(0, colon)) == "video");
      continue;
    }
    if (!in_video) continue;
    const size_t colon = line.find(':');
    if (colon == std::string::npos) continue;
    const std::string key = Trim(line.substr(0, colon));
    std::string val = Trim(line.substr(colon + 1));
    if (!val.empty() && (val[0] == '"' || val[0] == '\'')) {
      const char q = val[0];
      const size_t endq = val.find(q, 1);
      if (endq != std::string::npos) val = val.substr(1, endq - 1);
    }
    if (key == "transport" && !val.empty()) {
      if (val != "tcp" && val != "udp") {
        if (error) *error = "video.transport must be tcp|udp, got " + val;
        return false;
      }
      out->transport = val;
    } else if (key == "rtsp_timeout_ms" && !val.empty()) {
      long v = std::strtol(val.c_str(), nullptr, 10);
      if (v <= 0) {
        if (error) *error = "video.rtsp_timeout_ms must be > 0";
        return false;
      }
      out->timeout_ms = static_cast<int>(v);
    } else if (key == "reconnect_ms" && !val.empty()) {
      long v = std::strtol(val.c_str(), nullptr, 10);
      if (v < 0) {
        if (error) *error = "video.reconnect_ms must be >= 0";
        return false;
      }
      out->reconnect_ms = static_cast<int>(v);
    } else if (key == "max_reconnects" && !val.empty()) {
      long v = std::strtol(val.c_str(), nullptr, 10);
      if (v < 0) {
        if (error) *error = "video.max_reconnects must be >= 0";
        return false;
      }
      out->max_reconnects = static_cast<int>(v);
    }
  }
  return true;
}

bool LoadTimeOptions(const std::string& yaml_path, TimeOptions* out,
                     std::string* error) {
  if (out == nullptr) return false;
  std::ifstream g(yaml_path);
  if (!g) {
    if (error) *error = "cannot open " + yaml_path;
    return false;
  }
  bool in_time = false;
  std::string line;
  while (std::getline(g, line)) {
    line = StripComment(line);
    if (line.empty()) continue;
    if (line[0] != ' ' && line[0] != '\t') {
      const size_t colon = line.find(':');
      if (colon == std::string::npos) continue;
      in_time = (Trim(line.substr(0, colon)) == "time");
      continue;
    }
    if (!in_time) continue;
    const size_t colon = line.find(':');
    if (colon == std::string::npos) continue;
    const std::string key = Trim(line.substr(0, colon));
    std::string val = Trim(line.substr(colon + 1));
    if (!val.empty() && (val[0] == '"' || val[0] == '\'')) {
      const char q = val[0];
      const size_t endq = val.find(q, 1);
      if (endq != std::string::npos) val = val.substr(1, endq - 1);
    }
    if (key == "capture_source" && !val.empty()) {
      if (val != "sei" && val != "rtcp_sr" && val != "decode_time") {
        if (error) *error = "time.capture_source must be sei|rtcp_sr|decode_time, got " + val;
        return false;
      }
      out->capture_source = val;
    } else if (key == "slot_ms" && !val.empty()) {
      long v = std::strtol(val.c_str(), nullptr, 10);
      if (v <= 0) {
        if (error) *error = "time.slot_ms must be > 0";
        return false;
      }
      out->slot_ms = static_cast<int>(v);
    } else if (key == "video_start_epoch" && !val.empty()) {
      double v = std::strtod(val.c_str(), nullptr);
      if (!(v > 0.0)) {
        if (error) *error = "time.video_start_epoch must be > 0";
        return false;
      }
      out->video_start_epoch = v;
    }
  }
  return true;
}

bool LoadShmOptions(const std::string& yaml_path, ShmOptions* out,
                    std::string* error) {
  if (out == nullptr) return false;
  std::ifstream g(yaml_path);
  if (!g) {
    if (error) *error = "cannot open " + yaml_path;
    return false;
  }
  bool in_shm = false;
  std::string line;
  while (std::getline(g, line)) {
    line = StripComment(line);
    if (line.empty()) continue;
    if (line[0] != ' ' && line[0] != '\t') {
      const size_t colon = line.find(':');
      if (colon == std::string::npos) continue;
      in_shm = (Trim(line.substr(0, colon)) == "shm");
      continue;
    }
    if (!in_shm) continue;
    const size_t colon = line.find(':');
    if (colon == std::string::npos) continue;
    const std::string key = Trim(line.substr(0, colon));
    std::string val = Trim(line.substr(colon + 1));
    if (!val.empty() && (val[0] == '"' || val[0] == '\'')) {
      const char q = val[0];
      const size_t endq = val.find(q, 1);
      if (endq != std::string::npos) val = val.substr(1, endq - 1);
    }
    if (key == "name" && !val.empty()) {
      if (val[0] != '/') {
        if (error) *error = "shm.name must start with '/'";
        return false;
      }
      out->name = val;
    } else if (key == "slots_per_stream" && !val.empty()) {
      long v = std::strtol(val.c_str(), nullptr, 10);
      if (v <= 0 || v > 1024) {
        if (error) *error = "shm.slots_per_stream must be 1..1024";
        return false;
      }
      out->slots_per_stream = static_cast<int>(v);
    }
  }
  return true;
}

bool ValidateStreamConfig(const StreamConfig& sc, std::string* error) {
  if (sc.name.empty()) {
    if (error) *error = "stream " + std::to_string(sc.id) + ": name is empty";
    return false;
  }
  if (sc.type != "file" && sc.type != "rtsp") {
    if (error) *error = "stream " + sc.name + ": invalid type '" + sc.type +
                        "' (must be file|rtsp)";
    return false;
  }
  const bool is_rtsp_url = sc.src.rfind("rtsp://", 0) == 0 ||
                           sc.src.rfind("rtsps://", 0) == 0;
  if (sc.type == "file" && is_rtsp_url) {
    if (error) *error = "stream " + sc.name +
                        ": type=file but src is an rtsp URL (" + sc.src + ")";
    return false;
  }
  if (sc.type == "rtsp" && !is_rtsp_url) {
    if (error) *error = "stream " + sc.name +
                        ": type=rtsp but src is not an rtsp:// URL (" +
                        sc.src + ")";
    return false;
  }
  if (sc.width <= 0 || sc.height <= 0) {
    if (error) *error = "stream " + sc.name + ": invalid w/h";
    return false;
  }
  return true;
}