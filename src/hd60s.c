// hd60s: userspace driver for the Elgato Game Capture HD60 S on macOS and Linux (libusb).
//
// Protocol (reverse engineered from Game Capture HD 2.11.14 USB traces):
//  * Control: vendor requests on EP0. 0xC0/0x5066 = I2C bridge, 0xC0/0x509C = bridge
//    registers, plus a few bridge commands (0xC1, 0xC2, 0xC6, 0xC7, 0xEC). We replay the
//    recorded init sequence from init_seq.h.
//  * Video: interface 0 alt 2, isochronous EP 0x83, 32 KiB per microframe. The payload is a
//    raw BT.656-style byte stream: every line starts with an SAV code `FF 00 00 XY`
//    (XY bit5 = vertical blanking), followed by width*2 bytes of YUY2.
//  * Audio: interleaved in the same stream as `FF 00 FF NN` + NN*4 bytes of
//    48 kHz stereo int16 (NN is 2 in practice).
#include "hd60s.h"
#include "init_seq.h"

#include <libusb.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <math.h>
#ifdef __APPLE__
#include <mach/mach_time.h>
#else
#include <time.h>
#endif

#define VID 0x0fd9
// Product IDs seen on HD60 S units (hardware revisions; same protocol). See issue #3.
static const uint16_t PIDS[] = { 0x005e, 0x0074 };
#define EP_VIDEO 0x83
#define ISO_PKT 32768
#define ISO_PKTS_PER_XFER 32
#define NUM_XFERS 8

#define MAX_W 2048
#define MAX_H 1200
#define AUDIO_CHUNK 480 // frames per audio callback (10 ms)

struct hd60s {
  hd60s_callbacks cb;
  libusb_context *ctx;
  libusb_device_handle *h;
  struct libusb_transfer *xfers[NUM_XFERS];
  int active_xfers;
  volatile int running;
  pthread_t thread;

  // parser state
  uint8_t code[4];
  int code_len;      // >0 while collecting an FF-prefixed code
  int audio_left;    // bytes of audio payload still to read
  uint8_t audio_tmp[4];
  int audio_tmp_len;
  int in_active;     // currently inside an active video line
  uint8_t *frame;    // MAX_W*2 * MAX_H
  int line;          // current line index within frame
  int line_pos;      // bytes written into current line
  int width_bytes;   // line length of the first line of the frame
  int last_width, last_height;
  int cur_field, interlaced, pending_f0, field0_lines;
  int16_t audio_peak;
  uint64_t audio_samples;
  int16_t audio_buf[AUDIO_CHUNK * 2];
  int audio_frames;
  uint64_t frames_out, bad_lines;
  int in_colorspace;   // HD60S_CS_* of the HDMI input, -1 = unknown
  int csc_applied;     // which matrix is loaded (-1 = none yet)
  int tx_logged, tx_logs; // last HDMI OUT state logged, and how many times
  int audio_param;     // chip 0xD4 reg 0x002A: audio packing interval (timing dependent)
  uint64_t lines_total; // all SAV codes seen (active + blanking lines)
  uint64_t cal_t0, cal_samples0, cal_lines0;
  pthread_mutex_t ctl_mx; // serialises receiver register access
  FILE *dump;          // HD60S_DUMP=<file>: raw stream for debugging (first 200 MB)
  size_t dumped;
};

static uint64_t now_ns(void) {
#ifdef __APPLE__
  static mach_timebase_info_data_t tb;
  if (!tb.denom) mach_timebase_info(&tb);
  return mach_absolute_time() * tb.numer / tb.denom;
#else
  struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
  return (uint64_t)ts.tv_sec * 1000000000ull + ts.tv_nsec;
#endif
}

static void logf_(hd60s *d, const char *fmt, ...) {
  char buf[512];
  va_list ap; va_start(ap, fmt); vsnprintf(buf, sizeof buf, fmt, ap); va_end(ap);
  if (d && d->cb.on_log) d->cb.on_log(d->cb.user, buf);
  else fprintf(stderr, "hd60s: %s\n", buf);
}

// ---------------------------------------------------------------- parser

static inline int row_of(hd60s *d, int line) {
  int r = d->interlaced ? line * 2 + d->cur_field : line;
  return r < MAX_H ? r : MAX_H - 1;
}

static void end_line(hd60s *d) {
  if (!d->in_active) return;
  if (d->line == 0 && d->cur_field == 0) d->width_bytes = d->line_pos;
  else if (d->line_pos != d->width_bytes && d->line > 0) {
    d->bad_lines++;
    if (d->line_pos < d->width_bytes) // pad short line with the previous line of this field
      memcpy(d->frame + (size_t)row_of(d, d->line) * MAX_W * 2 + d->line_pos,
             d->frame + (size_t)row_of(d, d->line - 1) * MAX_W * 2 + d->line_pos, d->width_bytes - d->line_pos);
  }
  d->in_active = 0;
  if (d->line < MAX_H - 1) d->line++;
}

static void emit(hd60s *d, int h) {
  int w = d->width_bytes / 2;
  if (h >= 120 && w >= 160 && d->cb.on_video) {
    if (w != d->last_width || h != d->last_height) {
      logf_(d, "video format: %dx%d%s", w, h, d->interlaced ? "i" : "p");
      d->last_width = w; d->last_height = h;
    }
    d->cb.on_video(d->cb.user, d->frame, w, h, MAX_W * 2, now_ns());
    d->frames_out++;
  }
}

// Called at the start of vertical blanking after a field/frame of active lines.
static void end_field(hd60s *d) {
  if (d->cur_field == 1) {                // second field of an interlaced frame
    if (!d->interlaced) d->interlaced = 1; // (first frame after switching may be garbled)
    emit(d, d->field0_lines + d->line);
    d->pending_f0 = 0;
  } else if (d->interlaced && !d->pending_f0) {
    d->field0_lines = d->line; d->pending_f0 = 1; // wait for field 1
  } else {
    if (d->pending_f0) d->interlaced = 0;  // two F0 fields in a row: progressive source
    d->pending_f0 = 0;
    emit(d, d->line);
  }
  d->line = 0; d->line_pos = 0;
}

static void push_audio_bytes(hd60s *d, const uint8_t *p, int n) {
  while (n > 0) {
    int take = 4 - d->audio_tmp_len; if (take > n) take = n;
    memcpy(d->audio_tmp + d->audio_tmp_len, p, take);
    d->audio_tmp_len += take; p += take; n -= take;
    if (d->audio_tmp_len == 4) {
      d->audio_tmp_len = 0;
      d->audio_buf[d->audio_frames * 2] = (int16_t)(d->audio_tmp[0] | d->audio_tmp[1] << 8);
      d->audio_buf[d->audio_frames * 2 + 1] = (int16_t)(d->audio_tmp[2] | d->audio_tmp[3] << 8);
      for (int k = 0; k < 2; k++) { int16_t s = d->audio_buf[d->audio_frames * 2 + k]; int a = s < 0 ? -(int)s : s; if (a > 32767) a = 32767; if (a > d->audio_peak) d->audio_peak = (int16_t)a; }
      d->audio_samples++;
      if (++d->audio_frames == AUDIO_CHUNK) {
        if (d->cb.on_audio) d->cb.on_audio(d->cb.user, d->audio_buf, AUDIO_CHUNK, now_ns());
        d->audio_frames = 0;
      }
    }
  }
}

static inline void put_pixels(hd60s *d, const uint8_t *p, size_t n) {
  if (!d->in_active || !n) return;
  size_t room = MAX_W * 2 - d->line_pos;
  if (n > room) n = room;
  memcpy(d->frame + (size_t)row_of(d, d->line) * MAX_W * 2 + d->line_pos, p, n);
  d->line_pos += (int)n;
}

static void handle_code(hd60s *d) {
  uint8_t *c = d->code;
  if (c[1] == 0x00 && c[2] == 0x00) { // timing reference
    uint8_t xy = c[3];
    if (xy & 0x10) return;            // EAV: ignore, SAV delimits lines
    d->lines_total++;
    int vblank = (xy & 0x20) != 0, field = (xy & 0x40) != 0;
    end_line(d);
    if (vblank) {
      if (d->line > 0) end_field(d);
    } else {
      if (field != d->cur_field) { if (d->line > 0) end_field(d); d->cur_field = field; d->line = 0; }
      d->in_active = 1; d->line_pos = 0;
    }
  } else if (c[1] == 0x00 && c[2] == 0xff) { // audio packet
    d->audio_left = c[3] * 4;
  } else {
    put_pixels(d, c, 4); // not a code after all
  }
}

static void parse(hd60s *d, const uint8_t *p, size_t n) {
  const uint8_t *end = p + n;
  while (p < end) {
    if (d->audio_left) {
      int take = d->audio_left; if (take > end - p) take = (int)(end - p);
      push_audio_bytes(d, p, take);
      d->audio_left -= take; p += take;
      continue;
    }
    if (d->code_len) {
      d->code[d->code_len++] = *p++;
      if (d->code_len == 2 && d->code[1] != 0x00) { // FF not followed by 00: pixel data
        put_pixels(d, d->code, 2); d->code_len = 0;
      } else if (d->code_len == 4) {
        d->code_len = 0; handle_code(d);
      }
      continue;
    }
    const uint8_t *ff = memchr(p, 0xff, end - p);
    if (!ff) { put_pixels(d, p, end - p); return; }
    put_pixels(d, p, ff - p);
    d->code[0] = 0xff; d->code_len = 1;
    p = ff + 1;
  }
}

// ---------------------------------------------------------------- USB

static void LIBUSB_CALL iso_cb(struct libusb_transfer *t) {
  hd60s *d = t->user_data;
  if (t->status == LIBUSB_TRANSFER_COMPLETED) {
    for (int i = 0; i < t->num_iso_packets; i++) {
      struct libusb_iso_packet_descriptor *pd = &t->iso_packet_desc[i];
      if (pd->actual_length) {
        const uint8_t *pkt = libusb_get_iso_packet_buffer_simple(t, i);
        if (d->dump && d->dumped < (200u << 20)) { fwrite(pkt, 1, pd->actual_length, d->dump); d->dumped += pd->actual_length; }
        parse(d, pkt, pd->actual_length);
      }
    }
  } else if (t->status != LIBUSB_TRANSFER_CANCELLED) {
    logf_(d, "iso transfer status %d", t->status);
  }
  if (d->running && t->status != LIBUSB_TRANSFER_CANCELLED && t->status != LIBUSB_TRANSFER_NO_DEVICE) {
    if (libusb_submit_transfer(t) == 0) return;
    logf_(d, "resubmit failed");
  }
  d->active_xfers--;
}

// ---------------------------------------------------------------- HDMI receiver registers
// The receiver is reached through the bridge: writes are 0xC0/0x509C with [reg, value] (reg 0x00
// selects the bank); reads are 0xC0/0x5066 OUT [0x9D, 0x01, reg] followed by a 1-byte IN.

static int rx_write(hd60s *d, uint8_t reg, uint8_t val) {
  uint8_t b[2] = {reg, val};
  return libusb_control_transfer(d->h, 0x40, 0xc0, 0x509c, 0, b, 2, 500) == 2 ? 0 : -1;
}

static int rx_read(hd60s *d, uint8_t bank, uint8_t reg) {
  uint8_t sel[3] = {0x9d, 0x01, reg}, v = 0;
  if (rx_write(d, 0x00, bank)) return -1;
  if (libusb_control_transfer(d->h, 0x40, 0xc0, 0x5066, 0, sel, 3, 500) != 3) return -1;
  if (libusb_control_transfer(d->h, 0xc0, 0xc0, 0x5066, 0, &v, 1, 500) != 1) return -1;
  return v;
}

// The HDMI OUT port (TV passthrough) is driven by an ITE IT66121 transmitter at I2C 0x9A (reads
// 0x9B). The card's own microcontroller sets it up, so bridge60 only looks at it, for the log.
static int tx_read(hd60s *d, uint8_t reg) {
  uint8_t sel[3] = {0x9b, 0x01, reg}, v = 0;
  if (libusb_control_transfer(d->h, 0x40, 0xc0, 0x5066, 0, sel, 3, 500) != 3) return -1;
  if (libusb_control_transfer(d->h, 0xc0, 0xc0, 0x5066, 0, &v, 1, 500) != 1) return -1;
  return v;
}

static void log_hdmi_out(hd60s *d) {
  int rst = tx_read(d, 0x04), st = tx_read(d, 0x0e), mute = tx_read(d, 0xc1);
  if (rst < 0 || st < 0 || mute < 0) return;
  int key = (st & 0x60) << 16 | rst << 8 | mute; // 0x0E bit 6 = TV connected, bit 5 = TV powered
  if (key == d->tx_logged || d->tx_logs >= 20) return;
  d->tx_logged = key; d->tx_logs++;
  logf_(d, "HDMI out: TV %s, picture %s (04=%02x 0e=%02x c1=%02x)",
        !(st & 0x40) ? "not connected" : st & 0x20 ? "connected" : "connected but off",
        mute & 1 ? "muted" : rst & 0x08 ? "off" : "on", rst, st, mute);
}

// Colour-space converter settings (bank 0, regs 0x92-0xA4, plus reg 0x03), taken from
// Game Capture HD traces. RGB sources get an RGB->YCbCr matrix; YCbCr sources get identity.
static const uint8_t CSC_RGB[19] = {0x40, 0x08, 0x02, 0x03, 0x65, 0x7e, 0x28, 0x78, 0xb9, 0x0b,
                                    0x65, 0x79, 0xd6, 0x7f, 0x45, 0x01, 0x27, 0x08, 0x02};
static const uint8_t CSC_YUV[19] = {0x62, 0x10, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x10,
                                    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x10, 0x00};

static const char *cs_name(int cs) {
  switch (cs) {
  case HD60S_CS_RGB: return "RGB";
  case HD60S_CS_YUV422: return "YCbCr 4:2:2";
  case HD60S_CS_YUV444: return "YCbCr 4:4:4";
  case HD60S_CS_YUV420: return "YCbCr 4:2:0";
  default: return "unknown";
  }
}

// The bridge packs HDMI audio into the stream at an interval set by chip 0xD4 reg 0x002A, and the
// right value depends on the video timing (Game Capture HD writes 0x6E for 1080p60, 0x37 for
// 1080i60). Rather than hard-code a table, measure the delivered sample rate and rescale the
// value until it lands on a standard rate. Output rate is inversely proportional to the value.
static void calibrate_audio(hd60s *d) {
  uint64_t now = now_ns(), samples = d->audio_samples, lines = d->lines_total;
  double dt = (now - d->cal_t0) / 1e9;
  uint64_t ds = samples - d->cal_samples0, dl = lines - d->cal_lines0;
  d->cal_t0 = now; d->cal_samples0 = samples; d->cal_lines0 = lines;
  if (dt < 1.0 || dt > 10.0 || dl < dt * 5000) return; // need a steady signal
  double rate = ds / dt;
  if (rate < 4000) return;                              // no audio (DVI / muted source)
  if (fabs(rate - 48000) < 1500 || fabs(rate - 44100) < 1300) return; // already right
  int p = (int)(d->audio_param * rate / 48000.0 + 0.5);
  if (p < 8) p = 8; if (p > 250) p = 250;
  if (p == d->audio_param) return;
  uint8_t b[4] = {0xd4, 0x00, 0x2a, (uint8_t)p};
  if (libusb_control_transfer(d->h, 0x40, 0xc0, 0x5066, 0, b, 4, 500) == 4) {
    logf_(d, "audio arriving at %.0f Hz; packing interval 0x%02x -> 0x%02x", rate, d->audio_param, p);
    d->audio_param = p;
    d->cal_samples0 = d->audio_samples; d->cal_t0 = now_ns(); // fresh window after the change
  }
}

// Works out the input colour space. The receiver (MStar MST3367) keeps packet-received flags in
// bank 2 reg 0x0B (bit 3 = AVI InfoFrame seen) and the InfoFrame's data bytes from reg 0x48 on
// (0x48 = byte 1: bits 6:5 = Y1:Y0; bit 7 is the chip's own flag). Bank 1 reg 0x01 bit 2 is set
// for HDMI and clear for DVI, which has no InfoFrames and is always RGB.
// Returns HD60S_CS_*, or -1 if it can't tell right now (keep the current setting).
static int read_colorspace(hd60s *d, int *flags, int *db1) {
  int link = rx_read(d, 1, 0x01);
  *flags = rx_read(d, 2, 0x0b);
  *db1 = rx_read(d, 2, 0x48);
  if (link < 0 || *flags < 0 || *db1 < 0) return -1;
  if (*flags & 0x08) {
    int cs = (*db1 >> 5) & 3;
    return cs == HD60S_CS_YUV420 ? -1 : cs; // the HD60 S can't receive 4:2:0: a bad read
  }
  return link & 0x04 ? -1 : HD60S_CS_RGB;
}

int hd60s_poll_input(hd60s *d) {
  if (!d) return -1;
  pthread_mutex_lock(&d->ctl_mx);
  int flags, db1, cs = read_colorspace(d, &flags, &db1);
  if (cs >= 0 && cs != d->in_colorspace) { // changed: read again, in case the source is mid-switch
    usleep(20000);
    if (read_colorspace(d, &flags, &db1) != cs) cs = -1;
  }
  if (cs >= 0) {
    if (cs != d->in_colorspace)
      logf_(d, "HDMI input is %s (packets %02x, AVI byte 1 %02x)", cs_name(cs), flags, db1);
    d->in_colorspace = cs;
    int want = cs == HD60S_CS_RGB ? HD60S_CS_RGB : HD60S_CS_YUV444;
    if (want != d->csc_applied) {
      const uint8_t *m = want == HD60S_CS_RGB ? CSC_RGB : CSC_YUV;
      int err = rx_write(d, 0x00, 0x00);
      for (int i = 0; i < 19 && !err; i++) err = rx_write(d, 0x92 + i, m[i]);
      if (!err) err = rx_write(d, 0x03, want == HD60S_CS_RGB ? 0xc8 : 0xc0);
      if (!err) { d->csc_applied = want; logf_(d, "colour converter set for %s", want == HD60S_CS_RGB ? "RGB" : "YCbCr"); }
      else logf_(d, "failed to set colour converter");
    }
  }
  calibrate_audio(d);
  log_hdmi_out(d);
  pthread_mutex_unlock(&d->ctl_mx);
  return d->in_colorspace;
}

static int hexval(char c) { return c <= '9' ? c - '0' : (c | 32) - 'a' + 10; }

static int run_init(hd60s *d) {
  uint8_t buf[256];
  int errors = 0;
  for (size_t i = 0; i < HD60S_INIT_COUNT; i++) {
    const hd60s_op *op = &HD60S_INIT[i];
    if (op->delay_us) usleep(op->delay_us);
    // Leave the HDMI OUT transmitter (0x9A) alone. The recording mutes it (reg 0xC1 = 1) and ends
    // before Game Capture HD unmutes it, which left the TV black until the card was replugged.
    if (op->val == 0x5066 && op->type == 0x40 && !strncmp(op->hex, "9a", 2)) continue;
    if (op->op == 'A') {
      int r = libusb_set_interface_alt_setting(d->h, 0, op->type);
      if (r) { logf_(d, "set alt %d failed: %s", op->type, libusb_error_name(r)); return -1; }
      continue;
    }
    if (!(op->type & 0x80))
      for (int k = 0; k < op->len; k++) buf[k] = (uint8_t)(hexval(op->hex[2 * k]) << 4 | hexval(op->hex[2 * k + 1]));
    int r = libusb_control_transfer(d->h, op->type, op->req, op->val, op->idx, buf, op->len, 1000);
    if (r < 0) {
      logf_(d, "init step %zu (req %02x val %04x) failed: %s", i, op->req, op->val, libusb_error_name(r));
      if (++errors > 5) return -1;
    }
  }
  return 0;
}

static void *event_thread(void *arg) {
  hd60s *d = arg;
  struct timeval tv = {0, 100000};
  while (d->running || d->active_xfers > 0)
    libusb_handle_events_timeout_completed(d->ctx, &tv, NULL);
  return NULL;
}

// Like libusb_open_device_with_vid_pid, but reports why opening failed (e.g. EACCES on Linux).
static int open_device(hd60s *d) {
  libusb_device **list;
  ssize_t n = libusb_get_device_list(d->ctx, &list);
  if (n < 0) return (int)n;
  int r = LIBUSB_ERROR_NOT_FOUND;
  for (ssize_t i = 0; i < n; i++) {
    struct libusb_device_descriptor dd;
    if (libusb_get_device_descriptor(list[i], &dd) || dd.idVendor != VID) continue;
    int known = 0;
    for (size_t k = 0; k < sizeof PIDS / sizeof *PIDS; k++) known |= dd.idProduct == PIDS[k];
    if (!known) continue;
    r = libusb_open(list[i], &d->h);
    if (r == 0) {
      int speed = libusb_get_device_speed(list[i]);
      if (speed > 0 && speed < LIBUSB_SPEED_SUPER)
        logf_(d, "warning: HD60 S is on a USB 2 port; it needs USB 3 for 1080p60");
      break;
    }
  }
  libusb_free_device_list(list, 1);
  return r;
}

hd60s *hd60s_start(const hd60s_callbacks *cb) {
  hd60s *d = calloc(1, sizeof *d);
  if (cb) d->cb = *cb;
  d->frame = calloc(1, (size_t)MAX_W * 2 * MAX_H);
  d->in_colorspace = -1; d->csc_applied = HD60S_CS_RGB; // the recorded init loads the RGB matrix
  d->tx_logged = -1;
  d->audio_param = 0x6e;                                 // value in the recorded (1080p60) init
  pthread_mutex_init(&d->ctl_mx, NULL);
  if (getenv("HD60S_DUMP")) d->dump = fopen(getenv("HD60S_DUMP"), "wb");
  if (libusb_init(&d->ctx)) { logf_(d, "libusb_init failed"); goto fail; }
  int r = open_device(d);
  if (r == LIBUSB_ERROR_NOT_FOUND) { logf_(d, "HD60 S not found (is it plugged in?)"); goto fail; }
  if (r == LIBUSB_ERROR_ACCESS) {
#ifdef __linux__
    logf_(d, "HD60 S open failed: permission denied (install the udev rule: see docs/LINUX.md)");
#else
    logf_(d, "HD60 S open failed: permission denied");
#endif
    goto fail;
  }
  if (r) { logf_(d, "HD60 S open failed: %s", libusb_error_name(r)); goto fail; }
#ifdef __linux__
  libusb_set_auto_detach_kernel_driver(d->h, 1); // harmless if no kernel driver is bound
#endif
  int cfg = 0;
  libusb_get_configuration(d->h, &cfg);
  if (cfg != 1) libusb_set_configuration(d->h, 1);
  r = libusb_claim_interface(d->h, 0);
  if (r) { logf_(d, "claim interface 0 failed: %s (is another app using the HD60 S?)", libusb_error_name(r)); goto fail; }
  libusb_claim_interface(d->h, 1);

  logf_(d, "running init sequence (%zu steps)...", (size_t)HD60S_INIT_COUNT);
  if (run_init(d)) goto fail;
  logf_(d, "init done, starting stream");
  hd60s_poll_input(d);

  d->running = 1;
  for (int i = 0; i < NUM_XFERS; i++) {
    struct libusb_transfer *t = libusb_alloc_transfer(ISO_PKTS_PER_XFER);
    uint8_t *buf = malloc((size_t)ISO_PKT * ISO_PKTS_PER_XFER);
    libusb_fill_iso_transfer(t, d->h, EP_VIDEO, buf, ISO_PKT * ISO_PKTS_PER_XFER, ISO_PKTS_PER_XFER, iso_cb, d, 1000);
    libusb_set_iso_packet_lengths(t, ISO_PKT);
    t->flags = LIBUSB_TRANSFER_FREE_BUFFER;
    d->xfers[i] = t;
    if ((r = libusb_submit_transfer(t))) { logf_(d, "submit failed: %s", libusb_error_name(r)); d->running = 0; break; }
    d->active_xfers++;
  }
  pthread_create(&d->thread, NULL, event_thread, d);
  if (!d->running) { hd60s_stop(d); return NULL; }
  return d;
fail:
  if (d->h) libusb_close(d->h);
  if (d->ctx) libusb_exit(d->ctx);
  free(d->frame); free(d);
  return NULL;
}

void hd60s_get_stats(hd60s *d, hd60s_stats *s) {
  memset(s, 0, sizeof *s);
  s->in_colorspace = -1;
  if (!d) return;
  s->frames = d->frames_out; s->bad_lines = d->bad_lines; s->audio_samples = d->audio_samples;
  s->width = d->last_width; s->height = d->last_height; s->interlaced = d->interlaced;
  s->audio_peak = d->audio_peak; d->audio_peak = 0;
  s->in_colorspace = d->in_colorspace;
}

int hd60s_alive(hd60s *d) { return d && d->active_xfers > 0; }

void hd60s_stop(hd60s *d) {
  if (!d) return;
  d->running = 0;
  for (int i = 0; i < NUM_XFERS; i++) if (d->xfers[i]) libusb_cancel_transfer(d->xfers[i]);
  pthread_join(d->thread, NULL);
  for (int i = 0; i < NUM_XFERS; i++) if (d->xfers[i]) libusb_free_transfer(d->xfers[i]);
  libusb_set_interface_alt_setting(d->h, 0, 0);
  libusb_release_interface(d->h, 1);
  libusb_release_interface(d->h, 0);
  libusb_close(d->h);
  libusb_exit(d->ctx);
  logf_(d, "stopped (%llu frames, %llu bad lines)", d->frames_out, d->bad_lines);
  pthread_mutex_destroy(&d->ctl_mx);
  if (d->dump) fclose(d->dump);
  free(d->frame); free(d);
}
