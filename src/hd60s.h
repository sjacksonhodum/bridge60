// hd60s: userspace driver for the Elgato Game Capture HD60 S (0fd9:005e / 0fd9:0074) on macOS.
#pragma once
#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct hd60s hd60s;

// Called from the USB thread for every complete frame. `yuyv` is packed YUY2
// (Y0 U Y1 V), `stride` bytes per line. Timestamp is in nanoseconds (mach time).
typedef void (*hd60s_video_cb)(void *user, const uint8_t *yuyv, int width, int height, int stride, uint64_t ts_ns);
// Interleaved stereo int16 samples at 48 kHz.
typedef void (*hd60s_audio_cb)(void *user, const int16_t *samples, int frames, uint64_t ts_ns);
typedef void (*hd60s_log_cb)(void *user, const char *msg);

typedef struct {
  hd60s_video_cb on_video;
  hd60s_audio_cb on_audio;
  hd60s_log_cb on_log;
  void *user;
} hd60s_callbacks;

// Opens the device, runs the init sequence and starts streaming on a background thread.
// Returns NULL on failure (details go to on_log).
hd60s *hd60s_start(const hd60s_callbacks *cb);
void hd60s_stop(hd60s *dev);
// Returns 0 once streaming has died (device unplugged etc.); call hd60s_stop and restart.
int hd60s_alive(hd60s *dev);

typedef struct {
  uint64_t frames, bad_lines, audio_samples;
  int width, height, interlaced;
  int audio_peak; // max |sample| since the last call (0..32767)
  int in_colorspace; // HD60S_CS_*, -1 if unknown
} hd60s_stats;

// HDMI input colour space, from the source's AVI InfoFrame.
enum { HD60S_CS_RGB = 0, HD60S_CS_YUV422 = 1, HD60S_CS_YUV444 = 2, HD60S_CS_YUV420 = 3 };

// Reads the input colour space and reprograms the card's colour converter if it changed.
// Call every second or two while streaming (blocking: a few USB control transfers).
int hd60s_poll_input(hd60s *dev);
void hd60s_get_stats(hd60s *dev, hd60s_stats *out);

#ifdef __cplusplus
}
#endif
