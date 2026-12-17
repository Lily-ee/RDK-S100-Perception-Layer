#ifndef SRC_DECODE_SEI_TIME_H
#define SRC_DECODE_SEI_TIME_H

#include <cstddef>
#include <cstdint>

// Extracts a capture timestamp from H.264 SEI NAL units in an AnnexB packet.
//
// Supported SEI message: payloadType 5 (user_data_unregistered): 16-byte UUID
// followed by user data. We accept user data that holds a big-endian epoch
// timestamp: either 8-byte seconds+np (int64 seconds since 1970) or 4-byte
// seconds. The value is only accepted when it falls in a plausible wall-clock
// range (2000-01-01 .. 2200-01-01). Returns true and sets *ts on success.
//
// The board's project MP4 files contain an SEI NAL (type 229, 1-byte payload)
// that carries NO timestamp, so this function returns false for them; callers
// then fall back to decode time (CLOCK_REALTIME) and log a warning.
bool ParseSeiCaptureTime(const uint8_t* data, size_t size, double* ts_out);

#endif  // SRC_DECODE_SEI_TIME_H