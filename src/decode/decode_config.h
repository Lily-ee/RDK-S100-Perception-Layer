#ifndef SRC_DECODE_DECODE_CONFIG_H
#define SRC_DECODE_DECODE_CONFIG_H

#include <string>
#include <vector>

struct StreamConfig {
  int id = 0;
  std::string name;   // camera_north ...
  std::string dir;    // north ...
  std::string type;   // file | rtsp
  std::string src;    // path relative to project root or absolute
  int fps = 0;
  int width = 0;
  int height = 0;
};

// Minimal parser for config/app.yaml `video.streams` (list of flow-style
// maps). Only the fields the decode module needs are extracted; unknown
// content is ignored. Returns false on malformed input.
bool LoadStreamConfigs(const std::string& yaml_path,
                       std::vector<StreamConfig>* out, std::string* error);

#endif  // SRC_DECODE_DECODE_CONFIG_H
