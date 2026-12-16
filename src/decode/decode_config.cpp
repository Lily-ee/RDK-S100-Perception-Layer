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
    // Strip comments outside quotes (simple: '#' starts a comment).
    const size_t hash = line.find('#');
    if (hash != std::string::npos) line = line.substr(0, hash);
    const std::string t = Trim(line);
    if (t == "streams:") {
      in_streams = true;
      continue;
    }
    if (in_streams) {
      if (!t.empty() && t[0] != '-' &&
          t.find(':') != std::string::npos && t[0] != '{') {
        // A new top-level key ends the streams list.
        if (line.find("  ") == 0 || t.rfind("-", 0) != 0) {
          in_streams = false;
          continue;
        }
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
