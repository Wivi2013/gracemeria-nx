#pragma once
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct NxvDecoder NxvDecoder;

enum NxvCodec { NXV_HEVC = 1, NXV_H264 = 2, NXV_WMV3 = 3 };

typedef struct NxvPicture {
  const uint8_t *data[3];
  int linesize[3];
  int width, height;
  int nv12;
} NxvPicture;

NxvDecoder *nxv_open(int codec, const uint8_t *extradata, int extradata_size, int width, int height, int hw, char *why,
                     int why_size);
int nxv_decode(NxvDecoder *d, const uint8_t *data, int size, NxvPicture *out);
void nxv_flush(NxvDecoder *d);
void nxv_close(NxvDecoder *d);
typedef struct NxvStats {
  uint64_t frames, restores, vic_frames, cpu_frames, checked, checked_differ, checked_samples;
  double send_ms, receive_ms, transfer_ms;
  uint32_t nvdec_hz, nvdec_max_hz, vic_hz;
} NxvStats;
void nxv_stats(NxvDecoder *d, NxvStats *out);
void nxv_options(int keep_max_clock, int vic_copy, int verify, const char *dump_dir);
int nxv_is_hw(const NxvDecoder *d);
const char *nxv_version(void);

#ifdef __cplusplus
}
#endif
