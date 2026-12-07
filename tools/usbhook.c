// USB call logger for Game Capture HD (x86_64, injected via DYLD_INSERT_LIBRARIES)
#include <IOKit/IOKitLib.h>
#include <IOKit/IOCFPlugIn.h>
#include <IOKit/usb/IOUSBLib.h>
#include <CoreFoundation/CoreFoundation.h>
#include <stdio.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <stddef.h>
#include <pthread.h>
#include <mach/mach_time.h>

#define DYLD_INTERPOSE(_r, _o) \
  __attribute__((used)) static struct { const void *r; const void *o; } _interpose_##_o \
  __attribute__((section("__DATA,__interpose"))) = {(const void *)(unsigned long)&_r, (const void *)(unsigned long)&_o};

static FILE *g_log, *g_raw;
static pthread_mutex_t g_mx = PTHREAD_MUTEX_INITIALIZER;
static unsigned long long g_rawBytes, g_rawCap = 400ull << 20;
static double g_t0;

static double now(void) {
  static mach_timebase_info_data_t tb; if (!tb.denom) mach_timebase_info(&tb);
  return (double)mach_absolute_time() * tb.numer / tb.denom / 1e9;
}
static void L(const char *fmt, ...) {
  pthread_mutex_lock(&g_mx);
  if (!g_log) {
    const char *d = getenv("USBHOOK_DIR"); char p[1024];
    snprintf(p, sizeof p, "%s/usb.log", d ? d : "/tmp"); g_log = fopen(p, "w");
    snprintf(p, sizeof p, "%s/raw.bin", d ? d : "/tmp"); g_raw = fopen(p, "wb");
    g_t0 = now();
  }
  fprintf(g_log, "%10.6f ", now() - g_t0);
  va_list ap; va_start(ap, fmt); vfprintf(g_log, fmt, ap); va_end(ap);
  fputc('\n', g_log); fflush(g_log);
  pthread_mutex_unlock(&g_mx);
}
static void hex(char *out, const void *p, size_t n, size_t max) {
  const unsigned char *b = p; size_t m = n < max ? n : max; out[0] = 0;
  for (size_t i = 0; i < m; i++) sprintf(out + strlen(out), "%02x", b[i]);
  if (n > max) strcat(out, "...");
}
static void raw(const void *p, size_t n, int pipe) {
  if (!n) return;
  pthread_mutex_lock(&g_mx);
  if (g_raw && g_rawBytes < g_rawCap) {
    // record header: 'R', pipe, len32
    unsigned char h[6] = {'R', (unsigned char)pipe, n & 255, (n >> 8) & 255, (n >> 16) & 255, (n >> 24) & 255};
    fwrite(h, 1, 6, g_raw); fwrite(p, 1, n, g_raw); g_rawBytes += n + 6;
  }
  pthread_mutex_unlock(&g_mx);
}

static void logreq(const char *tag, int pipe, IOUSBDevRequest *r, IOReturn kr, UInt32 done) {
  char h[700]; int in = r->bmRequestType & 0x80;
  hex(h, r->pData, in ? done : r->wLength, 300);
  L("%s pipe=%d type=%02x req=%02x val=%04x idx=%04x len=%u kr=%08x done=%u %s %s", tag, pipe,
    r->bmRequestType, r->bRequest, r->wValue, r->wIndex, r->wLength, kr, done, in ? "IN" : "OUT", h);
}

// ---------- vtable patching helpers ----------
#define NSLOTS 160
static void **clone_vt(void *obj) {
  void ***o = (void ***)obj; void **vt = malloc(NSLOTS * sizeof(void *));
  memcpy(vt, *o, NSLOTS * sizeof(void *)); return vt;
}
#define SLOT(T, f) (offsetof(T, f) / sizeof(void *))

// ---------- device interface ----------
typedef IOUSBDeviceInterface942 DevI;
static void **dev_orig;
typedef IOReturn (*DevReq_t)(void *, IOUSBDevRequest *);
typedef IOReturn (*DevReqTO_t)(void *, IOUSBDevRequestTO *);
typedef IOReturn (*DevReqA_t)(void *, IOUSBDevRequest *, IOAsyncCallback1, void *);
typedef IOReturn (*DevReqATO_t)(void *, IOUSBDevRequestTO *, IOAsyncCallback1, void *);
typedef IOReturn (*U8_t)(void *, UInt8);
typedef IOReturn (*V_t)(void *);

static IOReturn h_DeviceRequest(void *s, IOUSBDevRequest *r) {
  IOReturn kr = ((DevReq_t)dev_orig[SLOT(DevI, DeviceRequest)])(s, r);
  logreq("DEVREQ", -1, r, kr, r->wLenDone); return kr;
}
static IOReturn h_DeviceRequestTO(void *s, IOUSBDevRequestTO *r) {
  IOReturn kr = ((DevReqTO_t)dev_orig[SLOT(DevI, DeviceRequestTO)])(s, r);
  IOUSBDevRequest q = {r->bmRequestType, r->bRequest, r->wValue, r->wIndex, r->wLength, r->pData, r->wLenDone};
  logreq("DEVREQTO", -1, &q, kr, r->wLenDone); return kr;
}
typedef struct { IOAsyncCallback1 cb; void *ref; IOUSBDevRequest req; int pipe; const char *tag;
                 void *buf; UInt32 size; void *frames; UInt32 nframes; int lowlat; } Ctx;
static void ctl_cb(void *ref, IOReturn res, void *arg0) {
  Ctx *c = ref; logreq(c->tag, c->pipe, &c->req, res, (UInt32)(uintptr_t)arg0);
  if (c->cb) c->cb(c->ref, res, arg0); free(c);
}
static IOReturn h_DeviceRequestAsync(void *s, IOUSBDevRequest *r, IOAsyncCallback1 cb, void *ref) {
  Ctx *c = calloc(1, sizeof *c); c->cb = cb; c->ref = ref; c->req = *r; c->pipe = -1; c->tag = "DEVREQ_A";
  return ((DevReqA_t)dev_orig[SLOT(DevI, DeviceRequestAsync)])(s, r, ctl_cb, c);
}
static IOReturn h_DeviceRequestAsyncTO(void *s, IOUSBDevRequestTO *r, IOAsyncCallback1 cb, void *ref) {
  Ctx *c = calloc(1, sizeof *c); c->cb = cb; c->ref = ref; c->pipe = -1; c->tag = "DEVREQ_ATO";
  IOUSBDevRequest q = {r->bmRequestType, r->bRequest, r->wValue, r->wIndex, r->wLength, r->pData, 0}; c->req = q;
  return ((DevReqATO_t)dev_orig[SLOT(DevI, DeviceRequestAsyncTO)])(s, r, ctl_cb, c);
}
static IOReturn h_SetConfiguration(void *s, UInt8 v) {
  IOReturn kr = ((U8_t)dev_orig[SLOT(DevI, SetConfiguration)])(s, v); L("SETCONFIG %d kr=%08x", v, kr); return kr;
}
static IOReturn h_ResetDevice(void *s) {
  IOReturn kr = ((V_t)dev_orig[SLOT(DevI, ResetDevice)])(s); L("RESETDEVICE kr=%08x", kr); return kr;
}
static IOReturn h_ReEnum(void *s, UInt32 o) {
  IOReturn kr = ((IOReturn(*)(void *, UInt32))dev_orig[SLOT(DevI, USBDeviceReEnumerate)])(s, o);
  L("REENUMERATE opt=%u kr=%08x", o, kr); return kr;
}
static void patch_dev(void *obj) {
  void **vt = clone_vt(obj); if (!dev_orig) dev_orig = clone_vt(obj);
  vt[SLOT(DevI, DeviceRequest)] = h_DeviceRequest;
  vt[SLOT(DevI, DeviceRequestTO)] = h_DeviceRequestTO;
  vt[SLOT(DevI, DeviceRequestAsync)] = h_DeviceRequestAsync;
  vt[SLOT(DevI, DeviceRequestAsyncTO)] = h_DeviceRequestAsyncTO;
  vt[SLOT(DevI, SetConfiguration)] = h_SetConfiguration;
  vt[SLOT(DevI, ResetDevice)] = h_ResetDevice;
  vt[SLOT(DevI, USBDeviceReEnumerate)] = h_ReEnum;
  *(void ***)obj = vt; L("patched device iface %p", obj);
}

// ---------- interface interface ----------
typedef IOUSBInterfaceInterface942 IfI;
static void **if_orig;
static unsigned long long g_reads[32];

static IOReturn h_ControlRequest(void *s, UInt8 p, IOUSBDevRequest *r) {
  IOReturn kr = ((IOReturn(*)(void *, UInt8, IOUSBDevRequest *))if_orig[SLOT(IfI, ControlRequest)])(s, p, r);
  logreq("CTRL", p, r, kr, r->wLenDone); return kr;
}
static IOReturn h_ControlRequestTO(void *s, UInt8 p, IOUSBDevRequestTO *r) {
  IOReturn kr = ((IOReturn(*)(void *, UInt8, IOUSBDevRequestTO *))if_orig[SLOT(IfI, ControlRequestTO)])(s, p, r);
  IOUSBDevRequest q = {r->bmRequestType, r->bRequest, r->wValue, r->wIndex, r->wLength, r->pData, r->wLenDone};
  logreq("CTRLTO", p, &q, kr, r->wLenDone); return kr;
}
static IOReturn h_ControlRequestAsync(void *s, UInt8 p, IOUSBDevRequest *r, IOAsyncCallback1 cb, void *ref) {
  Ctx *c = calloc(1, sizeof *c); c->cb = cb; c->ref = ref; c->req = *r; c->pipe = p; c->tag = "CTRL_A";
  return ((IOReturn(*)(void *, UInt8, IOUSBDevRequest *, IOAsyncCallback1, void *))if_orig[SLOT(IfI, ControlRequestAsync)])(s, p, r, ctl_cb, c);
}
static IOReturn h_ControlRequestAsyncTO(void *s, UInt8 p, IOUSBDevRequestTO *r, IOAsyncCallback1 cb, void *ref) {
  Ctx *c = calloc(1, sizeof *c); c->cb = cb; c->ref = ref; c->pipe = p; c->tag = "CTRL_ATO";
  IOUSBDevRequest q = {r->bmRequestType, r->bRequest, r->wValue, r->wIndex, r->wLength, r->pData, 0}; c->req = q;
  return ((IOReturn(*)(void *, UInt8, IOUSBDevRequestTO *, IOAsyncCallback1, void *))if_orig[SLOT(IfI, ControlRequestAsyncTO)])(s, p, r, ctl_cb, c);
}
static IOReturn h_SetAlt(void *s, UInt8 a) {
  IOReturn kr = ((U8_t)if_orig[SLOT(IfI, SetAlternateInterface)])(s, a); L("SETALT %d kr=%08x", a, kr); return kr;
}
static IOReturn h_WritePipe(void *s, UInt8 p, void *b, UInt32 n) {
  char h[700]; hex(h, b, n, 300);
  IOReturn kr = ((IOReturn(*)(void *, UInt8, void *, UInt32))if_orig[SLOT(IfI, WritePipe)])(s, p, b, n);
  L("WRITEPIPE pipe=%d n=%u kr=%08x %s", p, n, kr, h); return kr;
}
static IOReturn h_WritePipeTO(void *s, UInt8 p, void *b, UInt32 n, UInt32 a, UInt32 c) {
  char h[700]; hex(h, b, n, 300);
  IOReturn kr = ((IOReturn(*)(void *, UInt8, void *, UInt32, UInt32, UInt32))if_orig[SLOT(IfI, WritePipeTO)])(s, p, b, n, a, c);
  L("WRITEPIPETO pipe=%d n=%u kr=%08x %s", p, n, kr, h); return kr;
}
static void wr_cb(void *ref, IOReturn res, void *arg0) {
  Ctx *c = ref; L("WRITEPIPE_A done pipe=%d kr=%08x n=%lu", c->pipe, res, (unsigned long)arg0);
  if (c->cb) c->cb(c->ref, res, arg0); free(c);
}
static IOReturn h_WritePipeAsync(void *s, UInt8 p, void *b, UInt32 n, IOAsyncCallback1 cb, void *ref) {
  char h[700]; hex(h, b, n, 300); L("WRITEPIPE_A pipe=%d n=%u %s", p, n, h);
  Ctx *c = calloc(1, sizeof *c); c->cb = cb; c->ref = ref; c->pipe = p;
  return ((IOReturn(*)(void *, UInt8, void *, UInt32, IOAsyncCallback1, void *))if_orig[SLOT(IfI, WritePipeAsync)])(s, p, b, n, wr_cb, c);
}
static IOReturn h_ReadPipe(void *s, UInt8 p, void *b, UInt32 *n) {
  UInt32 req = *n;
  IOReturn kr = ((IOReturn(*)(void *, UInt8, void *, UInt32 *))if_orig[SLOT(IfI, ReadPipe)])(s, p, b, n);
  char h[200]; hex(h, b, *n, 64);
  if (g_reads[p & 31]++ < 400) L("READPIPE pipe=%d req=%u got=%u kr=%08x %s", p, req, *n, kr, h);
  raw(b, *n, p); return kr;
}
static IOReturn h_ReadPipeTO(void *s, UInt8 p, void *b, UInt32 *n, UInt32 a, UInt32 c) {
  UInt32 req = *n;
  IOReturn kr = ((IOReturn(*)(void *, UInt8, void *, UInt32 *, UInt32, UInt32))if_orig[SLOT(IfI, ReadPipeTO)])(s, p, b, n, a, c);
  char h[200]; hex(h, b, *n, 64);
  if (g_reads[p & 31]++ < 400) L("READPIPETO pipe=%d req=%u got=%u kr=%08x %s", p, req, *n, kr, h);
  raw(b, *n, p); return kr;
}
static void rd_cb(void *ref, IOReturn res, void *arg0) {
  Ctx *c = ref; UInt32 n = (UInt32)(uintptr_t)arg0; char h[200]; hex(h, c->buf, n, 64);
  if (g_reads[c->pipe & 31]++ < 400) L("READPIPE_A done pipe=%d req=%u got=%u kr=%08x %s", c->pipe, c->size, n, res, h);
  raw(c->buf, n, c->pipe);
  if (c->cb) c->cb(c->ref, res, arg0); free(c);
}
static IOReturn h_ReadPipeAsync(void *s, UInt8 p, void *b, UInt32 n, IOAsyncCallback1 cb, void *ref) {
  Ctx *c = calloc(1, sizeof *c); c->cb = cb; c->ref = ref; c->pipe = p; c->buf = b; c->size = n;
  return ((IOReturn(*)(void *, UInt8, void *, UInt32, IOAsyncCallback1, void *))if_orig[SLOT(IfI, ReadPipeAsync)])(s, p, b, n, rd_cb, c);
}
static IOReturn h_ReadPipeAsyncTO(void *s, UInt8 p, void *b, UInt32 n, UInt32 a, UInt32 t, IOAsyncCallback1 cb, void *ref) {
  Ctx *c = calloc(1, sizeof *c); c->cb = cb; c->ref = ref; c->pipe = p; c->buf = b; c->size = n;
  return ((IOReturn(*)(void *, UInt8, void *, UInt32, UInt32, UInt32, IOAsyncCallback1, void *))if_orig[SLOT(IfI, ReadPipeAsyncTO)])(s, p, b, n, a, t, rd_cb, c);
}
static void iso_cb(void *ref, IOReturn res, void *arg0) {
  Ctx *c = ref; unsigned char *b = c->buf; size_t off = 0, tot = 0; int bad = 0;
  for (UInt32 i = 0; i < c->nframes; i++) {
    UInt16 req, act; IOReturn st;
    if (c->lowlat) { IOUSBLowLatencyIsocFrame *f = (IOUSBLowLatencyIsocFrame *)c->frames + i; req = f->frReqCount; act = f->frActCount; st = f->frStatus; }
    else { IOUSBIsocFrame *f = (IOUSBIsocFrame *)c->frames + i; req = f->frReqCount; act = f->frActCount; st = f->frStatus; }
    if (st) bad++;
    raw(b + off, act, c->pipe); tot += act; off += req;
  }
  if (g_reads[c->pipe & 31]++ < 400) {
    char h[200]; hex(h, c->buf, 48, 48);
    L("ISOC done pipe=%d frames=%u total=%zu badframes=%d kr=%08x first=%s", c->pipe, c->nframes, tot, bad, res, h);
  }
  if (c->cb) c->cb(c->ref, res, arg0); free(c);
}
static IOReturn h_ReadIsoch(void *s, UInt8 p, void *b, UInt64 fs, UInt32 nf, IOUSBIsocFrame *fl, IOAsyncCallback1 cb, void *ref) {
  Ctx *c = calloc(1, sizeof *c); c->cb = cb; c->ref = ref; c->pipe = p; c->buf = b; c->frames = fl; c->nframes = nf;
  if (g_reads[p & 31] < 5) L("ISOC submit pipe=%d frames=%u reqcount0=%u", p, nf, fl[0].frReqCount);
  return ((IOReturn(*)(void *, UInt8, void *, UInt64, UInt32, IOUSBIsocFrame *, IOAsyncCallback1, void *))if_orig[SLOT(IfI, ReadIsochPipeAsync)])(s, p, b, fs, nf, fl, iso_cb, c);
}
static IOReturn h_LLReadIsoch(void *s, UInt8 p, void *b, UInt64 fs, UInt32 nf, UInt32 uf, IOUSBLowLatencyIsocFrame *fl, IOAsyncCallback1 cb, void *ref) {
  Ctx *c = calloc(1, sizeof *c); c->cb = cb; c->ref = ref; c->pipe = p; c->buf = b; c->frames = fl; c->nframes = nf; c->lowlat = 1;
  if (g_reads[p & 31] < 5) L("LLISOC submit pipe=%d frames=%u upd=%u reqcount0=%u", p, nf, uf, fl[0].frReqCount);
  return ((IOReturn(*)(void *, UInt8, void *, UInt64, UInt32, UInt32, IOUSBLowLatencyIsocFrame *, IOAsyncCallback1, void *))if_orig[SLOT(IfI, LowLatencyReadIsochPipeAsync)])(s, p, b, fs, nf, uf, fl, iso_cb, c);
}
static void patch_if(void *obj) {
  void **vt = clone_vt(obj); if (!if_orig) if_orig = clone_vt(obj);
  vt[SLOT(IfI, ControlRequest)] = h_ControlRequest;
  vt[SLOT(IfI, ControlRequestTO)] = h_ControlRequestTO;
  vt[SLOT(IfI, ControlRequestAsync)] = h_ControlRequestAsync;
  vt[SLOT(IfI, ControlRequestAsyncTO)] = h_ControlRequestAsyncTO;
  vt[SLOT(IfI, SetAlternateInterface)] = h_SetAlt;
  vt[SLOT(IfI, WritePipe)] = h_WritePipe;
  vt[SLOT(IfI, WritePipeTO)] = h_WritePipeTO;
  vt[SLOT(IfI, WritePipeAsync)] = h_WritePipeAsync;
  vt[SLOT(IfI, ReadPipe)] = h_ReadPipe;
  vt[SLOT(IfI, ReadPipeTO)] = h_ReadPipeTO;
  vt[SLOT(IfI, ReadPipeAsync)] = h_ReadPipeAsync;
  vt[SLOT(IfI, ReadPipeAsyncTO)] = h_ReadPipeAsyncTO;
  vt[SLOT(IfI, ReadIsochPipeAsync)] = h_ReadIsoch;
  vt[SLOT(IfI, LowLatencyReadIsochPipeAsync)] = h_LLReadIsoch;
  *(void ***)obj = vt; L("patched interface iface %p", obj);
}

// ---------- plugin interception ----------
typedef struct { void *plugin; int kind; } PEnt;
static PEnt g_pl[64]; static int g_npl;
static void **pl_orig;
static HRESULT h_QI(void *self, REFIID iid, LPVOID *ppv) {
  HRESULT r = ((HRESULT(*)(void *, REFIID, LPVOID *))pl_orig[1])(self, iid, ppv);
  int kind = 0; for (int i = 0; i < g_npl; i++) if (g_pl[i].plugin == self) kind = g_pl[i].kind;
  CFUUIDBytes u = iid;
  L("QueryInterface kind=%d iid=%02x%02x%02x%02x... r=%x obj=%p", kind, u.byte0, u.byte1, u.byte2, u.byte3, r, ppv ? *ppv : 0);
  if (r == S_OK && ppv && *ppv) {
    if (kind == 1) patch_dev(*ppv); else if (kind == 2) patch_if(*ppv);
  }
  return r;
}
static kern_return_t my_IOCreatePlugIn(io_service_t svc, CFUUIDRef pt, CFUUIDRef it, IOCFPlugInInterface ***pp, SInt32 *score) {
  kern_return_t kr = IOCreatePlugInInterfaceForService(svc, pt, it, pp, score);
  int kind = 0;
  if (CFEqual(pt, kIOUSBDeviceUserClientTypeID)) kind = 1;
  else if (CFEqual(pt, kIOUSBInterfaceUserClientTypeID)) kind = 2;
  io_name_t nm = ""; IORegistryEntryGetName(svc, nm);
  L("IOCreatePlugIn svc=%s kind=%d kr=%08x", nm, kind, kr);
  if (kr == KERN_SUCCESS && kind && pp && *pp) {
    if (g_npl < 64) { g_pl[g_npl].plugin = *pp; g_pl[g_npl].kind = kind; g_npl++; }
    void ***o = (void ***)*pp;
    void **vt = malloc(16 * sizeof(void *)); memcpy(vt, *o, 9 * sizeof(void *));
    if (!pl_orig) { pl_orig = malloc(16 * sizeof(void *)); memcpy(pl_orig, *o, 9 * sizeof(void *)); }
    vt[1] = h_QI; *o = vt;
  }
  return kr;
}
DYLD_INTERPOSE(my_IOCreatePlugIn, IOCreatePlugInInterfaceForService)

__attribute__((constructor)) static void init(void) { L("usbhook loaded pid=%d", getpid()); }
