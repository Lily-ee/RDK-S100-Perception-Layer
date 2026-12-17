#include "src/decode/sei_time.h"

#include <cmath>
#include <cstring>
#include <string>
#include <vector>

namespace {
// Plausible epoch window in seconds: 2000-01-01 .. 2200-01-01.
constexpr double kMinEpoch = 946684800.0;
constexpr double kMaxEpoch = 7258118400.0;

double BeToDouble4(const uint8_t* p) {
  uint32_t v = (static_cast<uint32_t>(p[0]) << 24) |
               (static_cast<uint32_t>(p[1]) << 16) |
               (static_cast<uint32_t>(p[2]) << 8) | p[3];
  return static_cast<double>(v);
}
double BeToDouble8(const uint8_t* p) {
  uint64_t v = 0;
  for (int i = 0; i < 8; ++i) v = (v << 8) | p[i];
  return static_cast<double>(v);
}
bool Plausible(double v) { return v > kMinEpoch && v < kMaxEpoch; }

// Returns true if the SEI message (payloadType 5) carries a timestamp.
bool ParseUserDataSei(const uint8_t* payload, size_t len, double* ts) {
  if (len < 16) return false;
  // The 16-byte UUID is vendor specific; skip it. (No UUID whitelist is
  // enforced yet: the real camera SEI format must be confirmed on site.)
  const uint8_t* ud = payload + 16;  // skip 16-byte UUID
  const size_t ulen = len - 16;
  if (ulen >= 8) {
    const double v = BeToDouble8(ud);
    if (Plausible(v)) {
      *ts = v;
      return true;
    }
    // milliseconds?
    const double vm = v / 1000.0;
    if (Plausible(vm)) {
      *ts = vm;
      return true;
    }
  }
  if (ulen >= 4) {
    const double v = BeToDouble4(ud);
    if (Plausible(v)) {
      *ts = v;
      return true;
    }
  }
  return false;
}

// Scans one AnnexB NAL payload (after its start code and NAL header byte) as
// a sequence of SEI messages. Returns true if a timestamp was found.
bool ParseSeiMessageSet(const uint8_t* p, size_t n, double* ts) {
  size_t i = 0;
  while (i + 2 <= n) {
    // payloadType (0xFF extension runs)
    uint32_t ptype = 0;
    while (i < n && p[i] == 0xFF) {
      ptype += 255;
      ++i;
    }
    if (i >= n) break;
    ptype += p[i++];
    // payloadSize
    uint32_t psize = 0;
    while (i < n && p[i] == 0xFF) {
      psize += 255;
      ++i;
    }
    if (i >= n) break;
    psize += p[i++];
    if (i + psize > n) break;
    if (ptype == 5 && ParseUserDataSei(p + i, psize, ts)) return true;
    i += psize;
  }
  return false;
}
}  // namespace

bool ParseSeiCaptureTime(const uint8_t* data, size_t size, double* ts_out) {
  if (data == nullptr || size < 4 || ts_out == nullptr) return false;
  size_t i = 0;
  while (i + 3 < size) {
    // find start code
    size_t sc = std::string::npos;
    for (size_t k = i; k + 2 < size; ++k) {
      if (data[k] == 0 && data[k + 1] == 0 &&
          (data[k + 2] == 1 || (data[k + 2] == 0 && k + 3 < size &&
                               data[k + 3] == 1))) {
        sc = k;
        break;
      }
    }
    if (sc == std::string::npos) break;
    const bool long_sc = (sc + 3 < size && data[sc] == 0 &&
                          data[sc + 1] == 0 && data[sc + 2] == 0 &&
                          data[sc + 3] == 1);
    const size_t nal = sc + (long_sc ? 4 : 3);
    if (nal >= size) break;
    // find next start code
    size_t next = nal + 1;
    while (next + 2 < size) {
      if (data[next] == 0 && data[next + 1] == 0 &&
          (data[next + 2] == 1 || (data[next + 2] == 0 && next + 3 < size &&
                                   data[next + 3] == 1))) {
        break;
      }
      ++next;
    }
    if (next + 2 >= size) next = size;
    const uint8_t nal_type = data[nal] & 0x1f;
    if (nal_type == 6) {
      // SEI RBSP starts after the NAL header byte; strip emulation
      // prevention bytes (00 00 03 -> 00 00).
      std::vector<uint8_t> rbsp;
      rbsp.reserve(next - nal);
      for (size_t k = nal + 1; k < next; ++k) {
        if (k + 2 < next && data[k] == 0 && data[k + 1] == 0 &&
            data[k + 2] == 3) {
          rbsp.push_back(0);
          rbsp.push_back(0);
          k += 2;
        } else {
          rbsp.push_back(data[k]);
        }
      }
      if (ParseSeiMessageSet(rbsp.data(), rbsp.size(), ts_out)) return true;
    }
    i = next;
  }
  return false;
}