// Bridge60 OBS plugin: "Elgato HD60 S (Bridge60)" source, fed directly over USB.
//
// The plugin owns the USB device. Settings are read from settings.json and live status is
// written to status.json in the Bridge60 support directory, so the menu bar app (or a
// user with a text editor) can control it while OBS runs.
#include <obs-module.h>
#include <util/platform.h>
#include <util/threading.h>
#include <util/dstr.h>
#include <pthread.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <math.h>
#include <unistd.h>
#include "../hd60s.h"

#define BRIDGE60_VERSION "0.2.0"

OBS_DECLARE_MODULE()
OBS_MODULE_USE_DEFAULT_LOCALE("bridge60", "en-US")
MODULE_EXPORT const char *obs_module_description(void) { return "bridge60: direct USB capture for the Elgato HD60 S"; }

// ------------------------------------------------------------------ settings

typedef struct {
  bool enabled;        // own the USB device (off = let Game Capture HD use it)
  bool full_range;     // HDMI color range: false = Standard (16-235), true = Expanded (0-255)
  int fps_limit;       // 60 or 30
  bool audio;          // forward HDMI audio
  int crop_mode;       // 0 none, 1 = 4:3 center, 2 = custom
  bool deinterlace;    // auto-enable OBS's Yadif 2x deinterlacer for interlaced input
  int crop_l, crop_r, crop_t, crop_b;
} b60_settings;

static struct {
  pthread_mutex_t mx;
  b60_settings cfg;
  int64_t cfg_mtime;
  struct dstr dir, settings_path, status_path;

  hd60s *dev;
  char state[32];      // streaming | no_signal | no_device | disabled | starting
  char last_error[256];
  uint64_t started_ns, last_frame_ns, frame_counter, last_input_poll;
  double fps;
  uint64_t fps_frames, fps_t0;
  int out_w, out_h;

  obs_source_t *sources[8];
  bool auto_deint[8];
  bool in_interlaced; int in_height; // last reported input format  // we switched deinterlacing on for this source (so we may switch it off)
  int nsources;

  pthread_t thread;
  volatile bool quit;
  os_event_t *wake;
} g;

static void default_settings(b60_settings *s) {
  memset(s, 0, sizeof *s);
  s->enabled = true; s->full_range = false; s->fps_limit = 60; s->audio = true; s->deinterlace = true;
}

static void support_dir(struct dstr *out) {
#ifdef __APPLE__
  dstr_printf(out, "%s/Library/Application Support/Bridge60", getenv("HOME"));
#else
  const char *x = getenv("XDG_CONFIG_HOME");
  if (x && *x) dstr_printf(out, "%s/bridge60", x); else dstr_printf(out, "%s/.config/bridge60", getenv("HOME"));
#endif
}

static void write_default_settings(void) {
  obs_data_t *d = obs_data_create();
  obs_data_set_bool(d, "enabled", true);
  obs_data_set_string(d, "color_range", "standard");
  obs_data_set_int(d, "fps_limit", 60);
  obs_data_set_bool(d, "audio", true);
  obs_data_set_string(d, "deinterlace", "auto");
  obs_data_set_string(d, "crop_mode", "none");
  obs_data_set_int(d, "crop_left", 0); obs_data_set_int(d, "crop_right", 0);
  obs_data_set_int(d, "crop_top", 0); obs_data_set_int(d, "crop_bottom", 0);
  obs_data_save_json_pretty_safe(d, g.settings_path.array, ".tmp", ".bak");
  obs_data_release(d);
}

// Reload settings.json if it changed. Returns true if it was (re)loaded.
static bool load_settings(void) {
  struct stat st;
  if (stat(g.settings_path.array, &st) != 0) { write_default_settings(); if (stat(g.settings_path.array, &st) != 0) return false; }
#ifdef __APPLE__
  int64_t mt = (int64_t)st.st_mtimespec.tv_sec * 1000000000LL + st.st_mtimespec.tv_nsec;
#else
  int64_t mt = (int64_t)st.st_mtim.tv_sec * 1000000000LL + st.st_mtim.tv_nsec;
#endif
  if (mt == g.cfg_mtime) return false;
  obs_data_t *d = obs_data_create_from_json_file(g.settings_path.array);
  if (!d) return false;
  b60_settings s; default_settings(&s);
  if (obs_data_has_user_value(d, "enabled")) s.enabled = obs_data_get_bool(d, "enabled");
  s.full_range = strcmp(obs_data_get_string(d, "color_range"), "expanded") == 0;
  int fl = (int)obs_data_get_int(d, "fps_limit"); s.fps_limit = (fl == 30) ? 30 : 60;
  if (obs_data_has_user_value(d, "audio")) s.audio = obs_data_get_bool(d, "audio");
  s.deinterlace = strcmp(obs_data_get_string(d, "deinterlace"), "off") != 0;
  const char *cm = obs_data_get_string(d, "crop_mode");
  s.crop_mode = !strcmp(cm, "4:3") ? 1 : !strcmp(cm, "custom") ? 2 : 0;
  s.crop_l = (int)obs_data_get_int(d, "crop_left") & ~1;  // keep YUY2 pairs aligned
  s.crop_r = (int)obs_data_get_int(d, "crop_right") & ~1;
  s.crop_t = (int)obs_data_get_int(d, "crop_top");
  s.crop_b = (int)obs_data_get_int(d, "crop_bottom");
  obs_data_release(d);
  pthread_mutex_lock(&g.mx); g.cfg = s; g.cfg_mtime = mt; pthread_mutex_unlock(&g.mx);
  blog(LOG_INFO, "[bridge60] settings: enabled=%d range=%s fps=%d audio=%d crop=%d:%d,%d,%d,%d", s.enabled,
       s.full_range ? "expanded" : "standard", s.fps_limit, s.audio, s.crop_mode, s.crop_l, s.crop_r, s.crop_t, s.crop_b);
  return true;
}

// ------------------------------------------------------------------ device callbacks

static void on_video(void *u, const uint8_t *p, int w, int h, int stride, uint64_t ts) {
  (void)u; (void)ts;
  pthread_mutex_lock(&g.mx);
  b60_settings s = g.cfg;
  g.last_frame_ns = os_gettime_ns();
  g.frame_counter++; g.fps_frames++;
  if (s.fps_limit == 30 && (g.frame_counter & 1)) { pthread_mutex_unlock(&g.mx); return; }

  int cl = 0, cr = 0, ct = 0, cb = 0;
  if (s.crop_mode == 1 && w * 3 > h * 4) { cl = cr = ((w - h * 4 / 3) / 2) & ~1; }
  else if (s.crop_mode == 2) { cl = s.crop_l; cr = s.crop_r; ct = s.crop_t; cb = s.crop_b; }
  if (cl + cr > w - 64) cl = cr = 0;
  if (ct + cb > h - 64) ct = cb = 0;
  struct obs_source_frame f = {0};
  f.data[0] = (uint8_t *)p + (size_t)ct * stride + (size_t)cl * 2;
  f.linesize[0] = stride;
  f.width = w - cl - cr; f.height = h - ct - cb;
  f.format = VIDEO_FORMAT_YUY2;
  f.timestamp = os_gettime_ns();
  f.full_range = s.full_range;
  enum video_range_type range = s.full_range ? VIDEO_RANGE_FULL : VIDEO_RANGE_PARTIAL;
  video_format_get_parameters_for_format(VIDEO_CS_709, range, VIDEO_FORMAT_YUY2, f.color_matrix, f.color_range_min, f.color_range_max);
  g.out_w = f.width; g.out_h = f.height;
  for (int i = 0; i < g.nsources; i++) obs_source_output_video(g.sources[i], &f);
  pthread_mutex_unlock(&g.mx);
}

static void on_audio(void *u, const int16_t *samples, int frames, uint64_t ts) {
  (void)u; (void)ts;
  pthread_mutex_lock(&g.mx);
  if (g.cfg.audio) {
    struct obs_source_audio a = {0};
    a.data[0] = (const uint8_t *)samples;
    a.frames = frames;
    a.speakers = SPEAKERS_STEREO;
    a.format = AUDIO_FORMAT_16BIT;
    a.samples_per_sec = 48000;
    a.timestamp = os_gettime_ns() - util_mul_div64(frames, 1000000000ULL, 48000);
    for (int i = 0; i < g.nsources; i++) obs_source_output_audio(g.sources[i], &a);
  }
  pthread_mutex_unlock(&g.mx);
}

static void on_log(void *u, const char *msg) {
  (void)u;
  blog(LOG_INFO, "[bridge60] %s", msg);
  if (strstr(msg, "fail") || strstr(msg, "not found")) {
    pthread_mutex_lock(&g.mx); snprintf(g.last_error, sizeof g.last_error, "%s", msg); pthread_mutex_unlock(&g.mx);
  }
}

// ------------------------------------------------------------------ manager thread

static void set_state(const char *s) { pthread_mutex_lock(&g.mx); snprintf(g.state, sizeof g.state, "%s", s); pthread_mutex_unlock(&g.mx); }

// Interlaced (1080i) input arrives as woven frames: field 0 on even rows (earlier in time),
// field 1 on odd rows. Turn on OBS's Yadif 2x (top field first) so motion doesn't comb, and
// turn it back off for progressive input - but never override a mode the user picked.
static void update_deinterlacing(void) {
  pthread_mutex_lock(&g.mx);
  bool streaming = g.dev && !strcmp(g.state, "streaming") && g.in_height > 0;
  bool want = streaming && g.in_interlaced && g.cfg.deinterlace;
  bool progressive = streaming && !g.in_interlaced;
  for (int i = 0; i < g.nsources; i++) {
    obs_source_t *s = g.sources[i];
    enum obs_deinterlace_mode mode = obs_source_get_deinterlace_mode(s);
    if (want && mode == OBS_DEINTERLACE_MODE_DISABLE && !g.auto_deint[i]) {
      obs_source_set_deinterlace_mode(s, OBS_DEINTERLACE_MODE_YADIF_2X);
      obs_source_set_deinterlace_field_order(s, OBS_DEINTERLACE_FIELD_ORDER_TOP);
      g.auto_deint[i] = true;
      blog(LOG_INFO, "[bridge60] interlaced input: enabled Yadif 2x deinterlacing");
    } else if (g.auto_deint[i] && (progressive || !g.cfg.deinterlace) && mode == OBS_DEINTERLACE_MODE_YADIF_2X) {
      obs_source_set_deinterlace_mode(s, OBS_DEINTERLACE_MODE_DISABLE);
      g.auto_deint[i] = false;
      blog(LOG_INFO, "[bridge60] deinterlacing switched off (%s)", progressive ? "progressive input" : "disabled in settings");
    }
  }
  pthread_mutex_unlock(&g.mx);
}

static void write_status(void) {
  hd60s_stats st; hd60s_get_stats(g.dev, &st);
  pthread_mutex_lock(&g.mx);
  g.in_interlaced = st.interlaced; g.in_height = st.height;
  obs_data_t *d = obs_data_create();
  obs_data_set_string(d, "version", BRIDGE60_VERSION);
  obs_data_set_string(d, "state", g.state);
  obs_data_set_int(d, "updated", (long long)time(NULL));
  obs_data_set_int(d, "pid", (long long)getpid());
  obs_data_set_int(d, "input_width", st.width);
  obs_data_set_int(d, "input_height", st.height);
  obs_data_set_bool(d, "interlaced", st.interlaced);
  static const char *cs[] = {"RGB", "YCbCr 4:2:2", "YCbCr 4:4:4", "YCbCr 4:2:0"};
  obs_data_set_string(d, "input_colorspace", st.in_colorspace >= 0 && st.in_colorspace < 4 ? cs[st.in_colorspace] : "");
  obs_data_set_double(d, "fps", g.fps);
  obs_data_set_int(d, "output_width", g.out_w);
  obs_data_set_int(d, "output_height", g.out_h);
  obs_data_set_int(d, "output_fps", g.cfg.fps_limit == 30 ? (int)(g.fps / 2 + 0.5) : (int)(g.fps + 0.5));
  obs_data_set_bool(d, "audio_enabled", g.cfg.audio);
  obs_data_set_double(d, "audio_peak_db", st.audio_peak > 0 ? 20.0 * log10(st.audio_peak / 32767.0) : -120.0);
  obs_data_set_int(d, "frames", (long long)st.frames);
  obs_data_set_int(d, "bad_lines", (long long)st.bad_lines);
  obs_data_set_int(d, "sources", g.nsources);
  obs_data_set_string(d, "last_error", g.last_error);
  pthread_mutex_unlock(&g.mx);
  obs_data_save_json_safe(d, g.status_path.array, ".tmp", NULL);
  obs_data_release(d);
}

static void stop_device(void) {
  if (g.dev) { hd60s_stop(g.dev); g.dev = NULL; }
}

static void *manager(void *arg) {
  (void)arg;
  os_set_thread_name("bridge60-manager");
  uint64_t next_retry = 0;
  while (!g.quit) {
    load_settings();
    pthread_mutex_lock(&g.mx);
    bool want = g.cfg.enabled && g.nsources > 0;
    pthread_mutex_unlock(&g.mx);
    uint64_t now = os_gettime_ns();

    if (!want) {
      stop_device();
      set_state(g.cfg.enabled ? "idle" : "disabled");
    } else {
      if (g.dev && !hd60s_alive(g.dev)) { blog(LOG_WARNING, "[bridge60] stream died, reconnecting"); stop_device(); next_retry = now + 1000000000ULL; }
      // Watchdog: device streaming but no frames for 4 s -> re-run init (input change, glitch).
      if (g.dev && now - g.last_frame_ns > 4000000000ULL && now - g.started_ns > 6000000000ULL) {
        blog(LOG_WARNING, "[bridge60] no frames for 4s, reinitialising"); stop_device(); next_retry = now;
      }
      if (!g.dev && now >= next_retry) {
        set_state("starting");
        pthread_mutex_lock(&g.mx); g.last_error[0] = 0; pthread_mutex_unlock(&g.mx);
        hd60s_callbacks cb = {on_video, on_audio, on_log, NULL};
        g.dev = hd60s_start(&cb);
        g.started_ns = g.last_frame_ns = os_gettime_ns();
        if (!g.dev) { set_state("no_device"); next_retry = now + 3000000000ULL; }
      }
      if (g.dev) set_state(os_gettime_ns() - g.last_frame_ns < 1000000000ULL ? "streaming" : "no_signal");
      // Follow source changes (e.g. RGB console -> YCbCr camera) by re-reading the AVI InfoFrame.
      if (g.dev && now - g.last_input_poll > 2000000000ULL) { hd60s_poll_input(g.dev); g.last_input_poll = now; }
      update_deinterlacing();
    }

    // fps over the last ~second
    pthread_mutex_lock(&g.mx);
    now = os_gettime_ns();
    if (now - g.fps_t0 >= 1000000000ULL) {
      g.fps = g.fps_t0 ? g.fps_frames * 1e9 / (double)(now - g.fps_t0) : 0;
      g.fps_frames = 0; g.fps_t0 = now;
    }
    if (strcmp(g.state, "streaming") != 0) g.fps = 0;
    pthread_mutex_unlock(&g.mx);

    write_status();
    os_event_timedwait(g.wake, 500);
  }
  stop_device();
  set_state("stopped");
  write_status();
  return NULL;
}

// ------------------------------------------------------------------ source

static const char *src_name(void *u) { (void)u; return "Elgato HD60 S (bridge60)"; }

struct b60_source { obs_source_t *source; };

static void *src_create(obs_data_t *settings, obs_source_t *source) {
  (void)settings;
  struct b60_source *ctx = bzalloc(sizeof *ctx);
  ctx->source = source;
  pthread_mutex_lock(&g.mx);
  if (g.nsources < 8) { g.auto_deint[g.nsources] = false; g.sources[g.nsources++] = source; }
  pthread_mutex_unlock(&g.mx);
  os_event_signal(g.wake);
  return ctx;
}

static void src_destroy(void *data) {
  struct b60_source *ctx = data;
  pthread_mutex_lock(&g.mx);
  for (int i = 0; i < g.nsources; i++)
    if (g.sources[i] == ctx->source) { --g.nsources; g.sources[i] = g.sources[g.nsources]; g.auto_deint[i] = g.auto_deint[g.nsources]; g.auto_deint[g.nsources] = false; break; }
  pthread_mutex_unlock(&g.mx);
  bfree(ctx);
  os_event_signal(g.wake);
}

static bool open_settings_clicked(obs_properties_t *props, obs_property_t *p, void *data) {
  (void)props; (void)p; (void)data;
#ifdef __APPLE__
  if (system("open -b com.bridge60.menubar 2>/dev/null") != 0) {
    struct dstr cmd = {0}; dstr_printf(&cmd, "open -t \"%s\"", g.settings_path.array);
    (void)system(cmd.array); dstr_free(&cmd);
  }
#else
  // The tray app if it's installed (it brings up its Settings window), else the JSON in an editor.
  // Inside Flatpak OBS the host's bridge60 isn't visible, so this falls back to xdg-open (portal).
  struct dstr cmd = {0};
  dstr_printf(&cmd, "(B=$(command -v bridge60 || echo \"$HOME/.local/bin/bridge60\"); "
                    "if [ -x \"$B\" ]; then \"$B\" --settings; else xdg-open \"%s\"; fi) >/dev/null 2>&1 &",
              g.settings_path.array);
  if (system(cmd.array) != 0) blog(LOG_WARNING, "[bridge60] couldn't open settings");
  dstr_free(&cmd);
#endif
  return false;
}

static obs_properties_t *src_properties(void *data) {
  (void)data;
  obs_properties_t *p = obs_properties_create();
  pthread_mutex_lock(&g.mx);
  struct dstr s = {0};
  if (!strcmp(g.state, "streaming"))
    dstr_printf(&s, "Status: streaming %dx%d @ %.0f fps", g.out_w, g.out_h, g.fps);
  else
    dstr_printf(&s, "Status: %s %s", g.state, g.last_error);
  pthread_mutex_unlock(&g.mx);
  obs_properties_add_text(p, "status", s.array, OBS_TEXT_INFO);
  dstr_free(&s);
  obs_properties_add_button(p, "open_settings", "Open bridge60 settings", open_settings_clicked);
  return p;
}

static struct obs_source_info bridge60_source = {
  .id = "bridge60_hd60s",
  .type = OBS_SOURCE_TYPE_INPUT,
  .output_flags = OBS_SOURCE_ASYNC_VIDEO | OBS_SOURCE_AUDIO | OBS_SOURCE_DO_NOT_DUPLICATE,
  .get_name = src_name,
  .create = src_create,
  .destroy = src_destroy,
  .get_properties = src_properties,
  .icon_type = OBS_ICON_TYPE_CAMERA,
};

bool obs_module_load(void) {
  pthread_mutex_init(&g.mx, NULL);
  default_settings(&g.cfg);
  snprintf(g.state, sizeof g.state, "idle");
  support_dir(&g.dir);
  os_mkdirs(g.dir.array);
  dstr_printf(&g.settings_path, "%s/settings.json", g.dir.array);
  dstr_printf(&g.status_path, "%s/status.json", g.dir.array);
  load_settings();
  os_event_init(&g.wake, OS_EVENT_TYPE_AUTO);
  pthread_create(&g.thread, NULL, manager, NULL);
  obs_register_source(&bridge60_source);
  blog(LOG_INFO, "[bridge60] loaded v%s, support dir %s", BRIDGE60_VERSION, g.dir.array);
#ifdef __linux__
  blog(LOG_WARNING, "[bridge60] Linux support is EXPERIMENTAL and untested on real hardware");
#endif
  return true;
}

void obs_module_unload(void) {
  g.quit = true;
  os_event_signal(g.wake);
  pthread_join(g.thread, NULL);
  os_event_destroy(g.wake);
  dstr_free(&g.dir); dstr_free(&g.settings_path); dstr_free(&g.status_path);
}
