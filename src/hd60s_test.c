// Test: stream for N seconds, report fps, save last frame (raw YUY2) and audio (WAV).
#include "hd60s.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
static int frames, W, H; static FILE *fa; static long audio_frames; static unsigned char *last;
static void on_video(void *u, const uint8_t *p, int w, int h, int stride, uint64_t ts) {
  frames++; W = w; H = h;
  if (!last) last = malloc(2048 * 2 * 1200);
  for (int y = 0; y < h; y++) memcpy(last + (size_t)y * w * 2, p + (size_t)y * stride, w * 2);
}
static void on_audio(void *u, const int16_t *s, int n, uint64_t ts) { fwrite(s, 4, n, fa); audio_frames += n; }
static void on_log(void *u, const char *m) { fprintf(stderr, "[hd60s] %s\n", m); }
static void wav_header(FILE *f, long n) {
  unsigned int data = n * 4, riff = 36 + data, sr = 48000, br = 48000 * 4, fmt = 16; unsigned short pcm = 1, ch = 2, ba = 4, bits = 16;
  fseek(f, 0, SEEK_SET); fwrite("RIFF", 1, 4, f); fwrite(&riff, 4, 1, f); fwrite("WAVEfmt ", 1, 8, f); fwrite(&fmt, 4, 1, f);
  fwrite(&pcm, 2, 1, f); fwrite(&ch, 2, 1, f); fwrite(&sr, 4, 1, f); fwrite(&br, 4, 1, f); fwrite(&ba, 2, 1, f); fwrite(&bits, 2, 1, f);
  fwrite("data", 1, 4, f); fwrite(&data, 4, 1, f);
}
int main(int argc, char **argv) {
  int secs = argc > 1 ? atoi(argv[1]) : 5; const char *dir = argc > 2 ? argv[2] : ".";
  char p[1024]; snprintf(p, sizeof p, "%s/audio.wav", dir); fa = fopen(p, "wb"); fseek(fa, 44, SEEK_SET);
  hd60s_callbacks cb = {on_video, on_audio, on_log, NULL};
  hd60s *d = hd60s_start(&cb); if (!d) return 1;
  int prev = 0;
  for (int i = 0; i < secs; i++) { sleep(1); hd60s_poll_input(d); fprintf(stderr, "fps=%d  %dx%d\n", frames - prev, W, H); prev = frames; }
  hd60s_stop(d);
  wav_header(fa, audio_frames); fclose(fa);
  if (last) { snprintf(p, sizeof p, "%s/frame_%dx%d.yuyv", dir, W, H); FILE *f = fopen(p, "wb"); fwrite(last, 1, (size_t)W * H * 2, f); fclose(f); }
  fprintf(stderr, "audio seconds: %.2f\n", audio_frames / 48000.0);
  return 0;
}
