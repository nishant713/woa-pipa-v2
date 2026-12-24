/*
 * pipavcam.dll - Windows 11 virtual camera for the pipa front camera (Claude, 14 Dec 2026).
 *
 * A Media Foundation media source, registered with MFCreateVirtualCamera (pipavcam_setup.exe) and
 * loaded by the Windows Frame Server service.  Apps (Camera, Teams, browsers) then see
 * "pipa front camera" like any webcam.  Frames come from pipacam.sys (\\.\PipaCam, RAW10 GBRG
 * 1632x1224); this DLL debayers them (2x2 cells -> 816x612), runs auto exposure / gray-world white
 * balance / gamma, and hands out NV12 816x612 @ 30 fps.
 *
 * Log: C:\ProgramData\pipacam\pipavcam.log (the Frame Server runs as LOCAL SERVICE).
 */
#define WIN32_LEAN_AND_MEAN
#define INITGUID
#include <windows.h>
#include <winioctl.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mferror.h>
#include <ks.h>
#include <ksmedia.h>
#include <ksproxy.h>
#include <stdio.h>
#include <stdint.h>
#include <math.h>
#include <new>
#include <share.h>
#include "../pipacam_ioctl.h"

/* {6E3B1C1A-7C1F-4B8C-9A51-50495041564D}  "PIPAVM" */
DEFINE_GUID(CLSID_PipaVCam, 0x6e3b1c1a, 0x7c1f, 0x4b8c, 0x9a, 0x51, 0x50, 0x49, 0x50, 0x41, 0x56, 0x4d);

/* not in the mingw headers */
DEFINE_GUID(PINNAME_VIDEO_CAPTURE_, 0xfb6c4281, 0x0353, 0x11d1, 0x90, 0x5f, 0x00, 0x00, 0xc0, 0xcc, 0x16, 0xba);
DEFINE_GUID(MF_DEVICESTREAM_STREAM_CATEGORY_, 0x2939e7b8, 0xa62e, 0x4579, 0xb6, 0x74, 0xd4, 0x07, 0x3d, 0xfa, 0xbb, 0xba);
DEFINE_GUID(MF_DEVICESTREAM_STREAM_ID_, 0x11bd5120, 0xd124, 0x446b, 0x88, 0xe6, 0x17, 0x06, 0x02, 0x57, 0xff, 0xf9);
DEFINE_GUID(MF_DEVICESTREAM_FRAMESERVER_SHARED_, 0x1cb378e9, 0xb279, 0x41d4, 0xaf, 0x97, 0x34, 0xa2, 0x43, 0xe6, 0x83, 0x20);
DEFINE_GUID(MF_DEVICESTREAM_ATTRIBUTE_FRAMESOURCE_TYPES_, 0x17145fd1, 0x1b2b, 0x423c, 0x80, 0x01, 0x2b, 0x68, 0x33, 0xed, 0x35, 0x88);
DEFINE_GUID(MFSampleExtension_Token_, 0x8294da66, 0xf328, 0x4805, 0xb5, 0x51, 0x00, 0xde, 0xb4, 0xc5, 0x7a, 0x61);
DEFINE_GUID(MF_VIRTUALCAMERA_CONFIGURATION_APP_PACKAGE_FAMILY_NAME_, 0x658abe51, 0x8044, 0x462e, 0x97, 0xea, 0xe6, 0x76, 0xfd, 0x72, 0x05, 0x5f);
DEFINE_GUID(IID_IMFMediaSourceEx_, 0x3c9b2eb9, 0x86d5, 0x4514, 0xa3, 0x94, 0xf5, 0x66, 0x64, 0xf9, 0xf0, 0xd8);
DEFINE_GUID(IID_IMFMediaStream2_, 0xc5bc37d6, 0x75c7, 0x46a1, 0xa1, 0x32, 0x81, 0xb5, 0xf7, 0x23, 0xc2, 0x0f);
DEFINE_GUID(IID_IKsControl_, 0x28f54685, 0x06fd, 0x11d2, 0xb2, 0x7a, 0x00, 0xa0, 0xc9, 0x22, 0x31, 0x96);
#define MFFrameSourceTypes_Color_ 1
DEFINE_GUID(MF_DEVICEMFT_SENSORPROFILE_COLLECTION_, 0x36ebdc44, 0xb12c, 0x441b, 0x89, 0xf4, 0x08, 0xb2, 0xf4, 0x1a, 0x9c, 0xfc);
DEFINE_GUID(KSCAMERAPROFILE_Legacy_, 0xb4894d81, 0x62b7, 0x4eec, 0x87, 0x40, 0x80, 0x65, 0x8c, 0x4a, 0x9d, 0x3e);
/* IMFSensorProfile / IMFSensorProfileCollection (Windows SDK mfidl.h; mfsensorgroup.dll) */
struct IMFSensorProfile_ : public IUnknown {
   virtual HRESULT STDMETHODCALLTYPE GetProfileId(void *id) = 0;
   virtual HRESULT STDMETHODCALLTYPE AddProfileFilter(UINT32 streamId, LPCWSTR filter) = 0;
};
struct IMFSensorProfileCollection_ : public IUnknown {
   virtual DWORD STDMETHODCALLTYPE GetProfileCount(void) = 0;
   virtual HRESULT STDMETHODCALLTYPE GetProfile(DWORD i, IMFSensorProfile_ **p) = 0;
   virtual HRESULT STDMETHODCALLTYPE AddProfile(IMFSensorProfile_ *p) = 0;
};
DEFINE_GUID(MF_VIRTUALCAMERA_PROVIDE_ASSOCIATED_CAMERA_SOURCES_, 0xf0273718, 0x4a4d, 0x4ac5, 0xa1, 0x5d, 0x30, 0x5e, 0xb5, 0xe9, 0x06, 0x67);
DEFINE_GUID(MFT_TRANSFORM_CLSID_Attribute_, 0x6821c42b, 0x65a4, 0x4e82, 0x99, 0xbc, 0x9a, 0x88, 0x20, 0x5e, 0xcd, 0x0c);

/* IMFMediaStream2 (Windows SDK mfidl.h; not in the mingw headers) */
struct __declspec(uuid("C5BC37D6-75C7-46A1-A132-81B5F723C20F")) IMFMediaStream2 : public IMFMediaStream {
   virtual HRESULT STDMETHODCALLTYPE SetStreamState(MF_STREAM_STATE value) = 0;
   virtual HRESULT STDMETHODCALLTYPE GetStreamState(MF_STREAM_STATE *value) = 0;
};

#define OW 816
#define OH 612
#define FPS 30

static HMODULE g_module;
static volatile LONG g_dllRefs;
static FILE *g_log;
static CRITICAL_SECTION g_logLock;

static void LOG(const char *fmt, ...)
{
   EnterCriticalSection(&g_logLock);
   if (!g_log) {
      CreateDirectoryA("C:\\ProgramData\\pipacam", NULL);
      g_log = _fsopen("C:\\ProgramData\\pipacam\\pipavcam.log", "a", _SH_DENYNO);
      if (!g_log) {   /* account without write access there: one file per process in Windows\Temp */
         char p[MAX_PATH];
         snprintf(p, sizeof p, "C:\\Windows\\Temp\\pipavcam_%lu.log", GetCurrentProcessId());
         g_log = _fsopen(p, "a", _SH_DENYNO);
      }
   }
   if (g_log) {
      SYSTEMTIME t;
      GetLocalTime(&t);
      fprintf(g_log, "%02u:%02u:%02u.%03u [%lu] ", t.wHour, t.wMinute, t.wSecond, t.wMilliseconds, GetCurrentProcessId());
      va_list ap;
      va_start(ap, fmt);
      vfprintf(g_log, fmt, ap);
      va_end(ap);
      fputc('\n', g_log);
      fflush(g_log);
   }
   LeaveCriticalSection(&g_logLock);
}

static const char *iidstr(REFIID r, char *b)
{
   snprintf(b, 64, "{%08lX-%04X-%04X-%02X%02X-%02X%02X%02X%02X%02X%02X}", r.Data1, r.Data2, r.Data3,
            r.Data4[0], r.Data4[1], r.Data4[2], r.Data4[3], r.Data4[4], r.Data4[5], r.Data4[6], r.Data4[7]);
   return b;
}
#define QI_MISS(who, riid) do { char _b[64]; LOG("%s QI miss %s", who, iidstr(riid, _b)); } while (0)

/* IMFSampleAllocatorControl (Windows SDK mfidl.h; not in the mingw headers) */
struct __declspec(uuid("DA62B958-3A38-4A97-BD27-149C640C0771")) IMFSampleAllocatorControl_ : public IUnknown {
   virtual HRESULT STDMETHODCALLTYPE SetDefaultAllocator(DWORD id, IUnknown *alloc) = 0;
   virtual HRESULT STDMETHODCALLTYPE GetAllocatorUsage(DWORD id, DWORD *inId, int *usage) = 0;
};
DEFINE_GUID(IID_IMFSampleAllocatorControl_, 0xda62b958, 0x3a38, 0x4a97, 0xbd, 0x27, 0x14, 0x9c, 0x64, 0x0c, 0x07, 0x71);

/* ------------------------------------------------------------------------------------------------
 * Frame producer: \\.\PipaCam -> NV12 816x612.  One per media source.
 * ------------------------------------------------------------------------------------------------ */
struct Producer {
   HANDLE dev = INVALID_HANDLE_VALUE;
   uint8_t *frame = nullptr;          /* header + raw */
   uint8_t *nv12 = nullptr;           /* OW*OH*3/2 */
   uint32_t *bgra = nullptr;          /* OW*OH half-res picture, true orientation */
   uint32_t *full = nullptr;          /* 1632x1224 picture when an app picked the full size */
   bool wantFull = false;
   unsigned long seq = 0;
   PIPACAM_CTRL ctrl = { 0x09D8, 0x40, 512, 0 };
   float wb[3] = { 1.f, 1.f, 1.f };
   uint8_t gamma[1024];
   DWORD lastLog = 0;
   DWORD lastStart = 0;
   unsigned long got = 0;
   int rot = 0;                       /* clockwise degrees applied to the output, follows the screen */
   mutable uint32_t *view = nullptr;  /* rotated picture at the output size */
   mutable size_t viewLen = 0;
   DWORD rotTick = 0;

   static DWORD regDword(const wchar_t *key, const wchar_t *name, DWORD def)
   {
      DWORD v = 0, n = sizeof v;
      if (RegGetValueW(HKEY_LOCAL_MACHINE, key, name, RRF_RT_REG_DWORD, NULL, &v, &n)) return def;
      return v;
   }
   /* The sensor is fixed to the body, upright when the panel is in its native portrait orientation.
    * Override: HKLM\SOFTWARE\pipacam, DWORD Rotate = 0/90/180/270. */
   void updateRotation()
   {
      DWORD now = GetTickCount();
      if (rotTick && now - rotTick < 500) return;
      rotTick = now ? now : 1;
      DWORD o = regDword(L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\AutoRotation", L"LastOrientation", 3);
      int r = (int)((360 - (o & 3) * 90) % 360);
      DWORD f = regDword(L"SOFTWARE\\pipacam", L"Rotate", 0xFFFFFFFF);
      if (f != 0xFFFFFFFF) r = (int)((f % 360) / 90 * 90);
      if (r != rot) LOG("rotation %d (orientation %lu)", r, o);
      rot = r;
   }

   bool open()
   {
      for (int i = 0; i < 1024; i++) {
         double v = i / 1023.0;
         double s = v <= 0.0031308 ? 12.92 * v : 1.055 * pow(v, 1.0 / 2.4) - 0.055;
         gamma[i] = (uint8_t)(s * 255.0 + 0.5);
      }
      frame = (uint8_t *)malloc(sizeof(PIPACAM_FRAME_HDR) + 2048 * 1224);
      nv12 = (uint8_t *)malloc(OW * OH * 3 / 2);
      bgra = (uint32_t *)calloc((size_t)OW * OH, 4);
      if (!frame || !nv12 || !bgra) return false;
      memset(nv12, 16, OW * OH);
      memset(nv12 + OW * OH, 128, OW * OH / 2);
      dev = CreateFileA("\\\\.\\PipaCam", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
      if (dev == INVALID_HANDLE_VALUE) { LOG("open \\\\.\\PipaCam failed %lu", GetLastError()); return false; }
      DWORD br;
      BOOL ok = DeviceIoControl(dev, IOCTL_PIPACAM_START, &ctrl, sizeof ctrl, NULL, 0, &br, NULL);
      LOG("PipaCam START -> %d (%lu)", ok, ok ? 0 : GetLastError());
      return ok != FALSE;
   }
   void close()
   {
      if (dev != INVALID_HANDLE_VALUE) {
         DWORD br;
         DeviceIoControl(dev, IOCTL_PIPACAM_STOP, NULL, 0, NULL, 0, &br, NULL);
         CloseHandle(dev);
         dev = INVALID_HANDLE_VALUE;
         LOG("PipaCam stopped after %lu frames", got);
      }
      free(frame); frame = nullptr;
      free(nv12); nv12 = nullptr;
      free(bgra); bgra = nullptr;
      free(full); full = nullptr;
      free(view); view = nullptr; viewLen = 0;
   }
   void ae(double meanG)
   {
      const double target = 0.18 * 959.0;
      double ratio = target / (meanG < 1.0 ? 1.0 : meanG);
      if (ratio > 0.9 && ratio < 1.1) return;
      if (ratio > 4.0) ratio = 4.0;
      if (ratio < 0.25) ratio = 0.25;
      ratio = pow(ratio, 0.6);
      double total = ctrl.exposure_lines * (1.0 + ctrl.analog_gain / 16.0) * (ctrl.digital_gain / 512.0) * ratio;
      double e = total, a = 1.0, d = 1.0;
      if (e > 2520.0) { a = e / 2520.0; e = 2520.0; }
      if (a > 16.0) { d = a / 16.0; a = 16.0; }
      if (d > 8.0) d = 8.0;
      if (e < 6.0) e = 6.0;
      PIPACAM_CTRL c = { (unsigned long)e, (unsigned long)((a - 1.0) * 16.0 + 0.5), (unsigned long)(d * 512.0 + 0.5), 0 };
      if (c.exposure_lines != ctrl.exposure_lines || c.analog_gain != ctrl.analog_gain || c.digital_gain != ctrl.digital_gain) {
         DWORD br;
         ctrl = c;
         DeviceIoControl(dev, IOCTL_PIPACAM_SET_CTRL, &c, sizeof c, NULL, 0, &br, NULL);
      }
   }
   /* pull one new frame (waits up to ~250 ms) and convert; false = no new frame (nv12 keeps the last) */
   bool next()
   {
      DWORD br;
      const DWORD bytes = sizeof(PIPACAM_FRAME_HDR) + 2048 * 1224;
      if (dev == INVALID_HANDLE_VALUE) return false;
      if (!DeviceIoControl(dev, IOCTL_PIPACAM_GET_FRAME, &seq, sizeof seq, frame, bytes, &br, NULL) || br < bytes) {
         DWORD now = GetTickCount();
         const DWORD err = GetLastError();
         if (now - lastLog > 5000) { lastLog = now; LOG("GET_FRAME failed %lu", err); }
         /* 21: the driver stream stopped (idle stop, or another handle stopped it): start it again */
         if (err == ERROR_NOT_READY && now - lastStart > 1000) {
            lastStart = now;
            seq = 0;
            BOOL ok = DeviceIoControl(dev, IOCTL_PIPACAM_START, &ctrl, sizeof ctrl, NULL, 0, &br, NULL);
            LOG("PipaCam restart -> %d", ok);
         }
         return false;
      }
      const PIPACAM_FRAME_HDR *h = (const PIPACAM_FRAME_HDR *)frame;
      seq = h->seq;
      got++;
      updateRotation();
      const uint8_t *raw = frame + sizeof *h;
      double sr = 0, sg = 0, sb = 0;
      const float k = 1.0667f;
      const float wr = wb[0] * k, wg = wb[1] * k, wbb = wb[2] * k;
      uint8_t *Y = nv12, *UV = nv12 + OW * OH;
      for (int y = 0; y < OH; y++) {
         /* true orientation = vertical flip of the sensor image (apps mirror previews themselves) */
         const int oy = OH - 1 - y;
         const uint8_t *r0 = raw + (size_t)(2 * y) * 2048, *r1 = r0 + 2048;
         uint8_t *yo = Y + (size_t)oy * OW;
         uint8_t *uvo = UV + (size_t)(oy / 2) * OW;
         uint32_t *bo = bgra + (size_t)oy * OW;
         for (int cx = 0; cx < OW / 2; cx++) {
            const uint8_t *a = r0 + cx * 5, *b = r1 + cx * 5;
            int R2[2], G2_[2], B2[2];
            for (int hh = 0; hh < 2; hh++) {
               int k0 = 2 * hh, k1 = 2 * hh + 1;
               int g1 = (((int)a[k0] << 2) | ((a[4] >> (2 * k0)) & 3)) - 64;
               int bl = (((int)a[k1] << 2) | ((a[4] >> (2 * k1)) & 3)) - 64;
               int rd = (((int)b[k0] << 2) | ((b[4] >> (2 * k0)) & 3)) - 64;
               int g2 = (((int)b[k1] << 2) | ((b[4] >> (2 * k1)) & 3)) - 64;
               if (g1 < 0) g1 = 0;
               if (g2 < 0) g2 = 0;
               if (rd < 0) rd = 0;
               if (bl < 0) bl = 0;
               int g = (g1 + g2) >> 1;
               sr += rd; sg += g; sb += bl;
               int rr = (int)(rd * wr), gg = (int)(g * wg), bb = (int)(bl * wbb);
               R2[hh] = gamma[rr > 1023 ? 1023 : rr];
               G2_[hh] = gamma[gg > 1023 ? 1023 : gg];
               B2[hh] = gamma[bb > 1023 ? 1023 : bb];
               bo[2 * cx + hh] = 0xFF000000u | ((uint32_t)R2[hh] << 16) | ((uint32_t)G2_[hh] << 8) | (uint32_t)B2[hh];
               /* BT.601 limited range */
               yo[2 * cx + hh] = (uint8_t)(((66 * R2[hh] + 129 * G2_[hh] + 25 * B2[hh] + 128) >> 8) + 16);
            }
            if (!(oy & 1)) {
               int r = (R2[0] + R2[1]) >> 1, g = (G2_[0] + G2_[1]) >> 1, bl = (B2[0] + B2[1]) >> 1;
               uvo[2 * cx]     = (uint8_t)(((-38 * r - 74 * g + 112 * bl + 128) >> 8) + 128);
               uvo[2 * cx + 1] = (uint8_t)(((112 * r - 94 * g - 18 * bl + 128) >> 8) + 128);
            }
         }
      }
      if (wantFull || rot) {
         if (!full) full = (uint32_t *)calloc((size_t)1632 * 1224, 4);
         if (full) {
            /* full size: each 2x2 GBRG cell gives 4 pixels - own green, shared red/blue */
            for (int cy = 0; cy < 1224 / 2; cy++) {
               const uint8_t *r0 = raw + (size_t)(2 * cy) * 2048, *r1 = r0 + 2048;
               uint32_t *o0 = full + (size_t)(1223 - 2 * cy) * 1632;      /* vertical flip */
               uint32_t *o1 = full + (size_t)(1222 - 2 * cy) * 1632;
               for (int g = 0; g < 1632 / 4; g++) {
                  const uint8_t *a = r0 + g * 5, *b = r1 + g * 5;
                  for (int hh = 0; hh < 2; hh++) {
                     int k0 = 2 * hh, k1 = 2 * hh + 1;
                     int g1 = (((int)a[k0] << 2) | ((a[4] >> (2 * k0)) & 3)) - 64;
                     int bl = (((int)a[k1] << 2) | ((a[4] >> (2 * k1)) & 3)) - 64;
                     int rd = (((int)b[k0] << 2) | ((b[4] >> (2 * k0)) & 3)) - 64;
                     int g2 = (((int)b[k1] << 2) | ((b[4] >> (2 * k1)) & 3)) - 64;
                     if (g1 < 0) g1 = 0;
                     if (g2 < 0) g2 = 0;
                     if (rd < 0) rd = 0;
                     if (bl < 0) bl = 0;
                     int rr = (int)(rd * wr), bb = (int)(bl * wbb), ga = (int)(((g1 + g2) >> 1) * wg);
                     int gg1 = (int)(g1 * wg), gg2 = (int)(g2 * wg);
                     uint32_t R = gamma[rr > 1023 ? 1023 : rr], B = gamma[bb > 1023 ? 1023 : bb];
                     uint32_t GA = gamma[ga > 1023 ? 1023 : ga];
                     uint32_t G1 = gamma[gg1 > 1023 ? 1023 : gg1], G2 = gamma[gg2 > 1023 ? 1023 : gg2];
                     int x = 4 * g + 2 * hh;
                     o0[x]     = 0xFF000000u | (R << 16) | (G1 << 8) | B;
                     o0[x + 1] = 0xFF000000u | (R << 16) | (GA << 8) | B;
                     o1[x]     = 0xFF000000u | (R << 16) | (GA << 8) | B;
                     o1[x + 1] = 0xFF000000u | (R << 16) | (G2 << 8) | B;
                  }
               }
            }
         }
      }
      if (sr > 1000 && sb > 1000) {
         float tr = (float)(sg / sr), tb = (float)(sg / sb);
         if (tr > 4) tr = 4;
         if (tb > 4) tb = 4;
         wb[0] = 0.9f * wb[0] + 0.1f * tr;
         wb[2] = 0.9f * wb[2] + 0.1f * tb;
      }
      ae(sg / ((double)OW * OH));
      DWORD now = GetTickCount();
      if (now - lastLog > 10000) {
         lastLog = now;
         LOG("frame %lu exp %lu again %lu dgain %lu meanG %.0f wb %.2f/%.2f", h->seq, ctrl.exposure_lines,
             ctrl.analog_gain, ctrl.digital_gain, sg / ((double)OW * OH), wb[0], wb[2]);
      }
      return true;
   }
};

/* Rotate the full picture into a W x H buffer (bilinear).  90/270 turn the 4:3 sensor picture into a 3:4
 * one, so the centre 4:3 part of it is used and the frame stays landscape without black bars. */
static void rotate_view(const uint32_t *src, int rot, uint32_t *dst, int W, int H)
{
   const int SW = 1632, SH = 1224;
   /* source position in 16.16 as a function of the output pixel: s = s0 + x * dx + y * dy */
   int64_t x0, y0, xx, xy, yx, yy;                  /* sx = x0 + ox*xx + oy*xy, sy = y0 + ox*yx + oy*yy */
   if (rot == 180) {
      xx = -((int64_t)SW << 16) / W; xy = 0; x0 = ((int64_t)(SW - 1) << 16);
      yx = 0; yy = -((int64_t)SH << 16) / H; y0 = ((int64_t)(SH - 1) << 16);
   } else {
      const int cw = SH, ch = SH * 3 / 4, top = (SW - ch) / 2;     /* crop of the rotated picture */
      const int64_t stepx = ((int64_t)cw << 16) / W, stepy = ((int64_t)ch << 16) / H;
      xx = 0; yy = 0;
      if (rot == 90) {                              /* sx = ry, sy = SH-1-rx */
         xy = stepy; x0 = (int64_t)top << 16;
         yx = -stepx; y0 = (int64_t)(SH - 1) << 16;
      } else {                                      /* 270: sx = SW-1-ry, sy = rx */
         xy = -stepy; x0 = (int64_t)(SW - 1 - top) << 16;
         yx = stepx; y0 = 0;
      }
   }
   for (int oy = 0; oy < H; oy++) {
      int64_t sx = x0 + oy * xy, sy = y0 + oy * yy;
      uint32_t *o = dst + (size_t)oy * W;
      for (int ox = 0; ox < W; ox++, sx += xx, sy += yx) {
         int ix = (int)(sx >> 16), iy = (int)(sy >> 16);
         ix = ix < 0 ? 0 : ix > SW - 2 ? SW - 2 : ix;
         iy = iy < 0 ? 0 : iy > SH - 2 ? SH - 2 : iy;
         const uint32_t fx = (uint32_t)(sx >> 8) & 255, fy = (uint32_t)(sy >> 8) & 255;
         const uint32_t *p = src + (size_t)iy * SW + ix;
         const uint32_t a = p[0], b = p[1], c = p[SW], d = p[SW + 1];
         const uint32_t rb0 = (((a & 0xFF00FF) * (256 - fx) + (b & 0xFF00FF) * fx) >> 8) & 0xFF00FF;
         const uint32_t rb1 = (((c & 0xFF00FF) * (256 - fx) + (d & 0xFF00FF) * fx) >> 8) & 0xFF00FF;
         const uint32_t g0 = (((a & 0x00FF00) * (256 - fx) + (b & 0x00FF00) * fx) >> 8) & 0x00FF00;
         const uint32_t g1 = (((c & 0x00FF00) * (256 - fx) + (d & 0x00FF00) * fx) >> 8) & 0x00FF00;
         const uint32_t rb = ((rb0 * (256 - fy) + rb1 * fy) >> 8) & 0xFF00FF;
         const uint32_t g = ((g0 * (256 - fy) + g1 * fy) >> 8) & 0x00FF00;
         o[ox] = 0xFF000000u | rb | g;
      }
   }
}

/* picture -> one output frame (W x H, NV12 or RGB32) at dst with the given pitch */
static void render_frame(const Producer &pr, int W, int H, bool rgb, BYTE *dst, LONG pitch)
{
   const uint32_t *src = (W > OW && pr.full) ? pr.full : pr.bgra;
   int SW = (src == pr.full) ? 1632 : OW, SH = (src == pr.full) ? 1224 : OH;
   if (pr.rot && pr.full) {
      if (pr.viewLen < (size_t)W * H) {
         free(pr.view);
         pr.view = (uint32_t *)malloc((size_t)W * H * 4);
         pr.viewLen = pr.view ? (size_t)W * H : 0;
      }
      if (pr.view) {
         rotate_view(pr.full, pr.rot, pr.view, W, H);
         src = pr.view; SW = W; SH = H;
      }
   }
   if (!src) {
      for (int y = 0; y < H; y++) memset(dst + (LONG_PTR)y * pitch, rgb ? 0x80 : 128, rgb ? W * 4 : W);
      if (!rgb) for (int y = 0; y < H / 2; y++) memset(dst + (LONG_PTR)(H + y) * pitch, 128, W);
      return;
   }
   if (rgb) {
      for (int y = 0; y < H; y++) {
         uint32_t *o = (uint32_t *)(dst + (LONG_PTR)y * pitch);
         const uint32_t *row = src + (size_t)(y * SH / H) * SW;
         if (W == SW) memcpy(o, row, (size_t)W * 4);
         else for (int x = 0; x < W; x++) o[x] = row[x * SW / W];
      }
      return;
   }
   BYTE *uvp = dst + (LONG_PTR)pitch * H;
   for (int y = 0; y < H; y++) {
      const uint32_t *row = src + (size_t)(y * SH / H) * SW;
      BYTE *yo = dst + (LONG_PTR)y * pitch;
      BYTE *uvo = uvp + (LONG_PTR)(y / 2) * pitch;
      for (int x = 0; x < W; x += 2) {
         uint32_t p0 = row[x * SW / W], p1 = row[(x + 1) * SW / W];
         int r0 = (p0 >> 16) & 255, g0 = (p0 >> 8) & 255, b0 = p0 & 255;
         int r1 = (p1 >> 16) & 255, g1 = (p1 >> 8) & 255, b1 = p1 & 255;
         yo[x]     = (BYTE)(((66 * r0 + 129 * g0 + 25 * b0 + 128) >> 8) + 16);
         yo[x + 1] = (BYTE)(((66 * r1 + 129 * g1 + 25 * b1 + 128) >> 8) + 16);
         if (!(y & 1)) {
            int r = (r0 + r1) >> 1, g = (g0 + g1) >> 1, b = (b0 + b1) >> 1;
            uvo[x]     = (BYTE)(((-38 * r - 74 * g + 112 * b + 128) >> 8) + 128);
            uvo[x + 1] = (BYTE)(((112 * r - 94 * g - 18 * b + 128) >> 8) + 128);
         }
      }
   }
}

/* ------------------------------------------------------------------------------------------------ */
class Source;

class Stream : public IMFMediaStream2, public IKsControl {
public:
   volatile LONG ref = 1;
   CRITICAL_SECTION cs;
   IMFMediaEventQueue *queue = nullptr;
   IMFStreamDescriptor *sd = nullptr;
   Source *source;                   /* weak (the source owns us) */
   MF_STREAM_STATE state = MF_STREAM_STATE_STOPPED;
   bool shutdown = false;
   /* producer thread */
   HANDLE thread = nullptr, wake = nullptr;
   volatile LONG quit = 0;
   Producer prod;
   bool prodOpen = false;
   IMFVideoSampleAllocator *alloc = nullptr;   /* the Frame Server's allocator (IMFSampleAllocatorControl) */
   bool allocInit = false;
   IUnknown *tokens[16];
   int ntokens = 0, pending = 0;     /* outstanding RequestSample calls */
   LONGLONG t0 = 0;

   Stream(Source *s) : source(s) { InitializeCriticalSection(&cs); }
   virtual ~Stream()
   {
      DeleteCriticalSection(&cs);
   }
   HRESULT init();
   void startThread();
   void stopThread();
   static DWORD WINAPI threadMain(LPVOID p) { ((Stream *)p)->run(); return 0; }
   void run();

   /* IUnknown */
   STDMETHODIMP QueryInterface(REFIID riid, void **ppv) override
   {
      if (!ppv) return E_POINTER;
      if (riid == IID_IUnknown || riid == IID_IMFMediaEventGenerator || riid == IID_IMFMediaStream || riid == IID_IMFMediaStream2_)
         *ppv = static_cast<IMFMediaStream2 *>(this);
      else if (riid == IID_IKsControl_)
         *ppv = static_cast<IKsControl *>(this);
      else { QI_MISS("stream", riid); *ppv = nullptr; return E_NOINTERFACE; }
      AddRef();
      return S_OK;
   }
   STDMETHODIMP_(ULONG) AddRef() override { return InterlockedIncrement(&ref); }
   STDMETHODIMP_(ULONG) Release() override
   {
      LONG r = InterlockedDecrement(&ref);
      if (!r) delete this;
      return r;
   }
   /* IMFMediaEventGenerator */
   STDMETHODIMP GetEvent(DWORD f, IMFMediaEvent **e) override
   {
      IMFMediaEventQueue *q;
      EnterCriticalSection(&cs);
      if (shutdown) { LeaveCriticalSection(&cs); return MF_E_SHUTDOWN; }
      q = queue; q->AddRef();
      LeaveCriticalSection(&cs);
      HRESULT hr = q->GetEvent(f, e);
      q->Release();
      return hr;
   }
   STDMETHODIMP BeginGetEvent(IMFAsyncCallback *cb, IUnknown *st) override
   {
      EnterCriticalSection(&cs);
      HRESULT hr = shutdown ? MF_E_SHUTDOWN : queue->BeginGetEvent(cb, st);
      LeaveCriticalSection(&cs);
      return hr;
   }
   STDMETHODIMP EndGetEvent(IMFAsyncResult *r, IMFMediaEvent **e) override
   {
      EnterCriticalSection(&cs);
      HRESULT hr = shutdown ? MF_E_SHUTDOWN : queue->EndGetEvent(r, e);
      LeaveCriticalSection(&cs);
      return hr;
   }
   STDMETHODIMP QueueEvent(MediaEventType t, REFGUID g, HRESULT s, const PROPVARIANT *v) override
   {
      EnterCriticalSection(&cs);
      HRESULT hr = shutdown ? MF_E_SHUTDOWN : queue->QueueEventParamVar(t, g, s, v);
      LeaveCriticalSection(&cs);
      return hr;
   }
   /* IMFMediaStream */
   STDMETHODIMP GetMediaSource(IMFMediaSource **ms) override;
   STDMETHODIMP GetStreamDescriptor(IMFStreamDescriptor **p) override
   {
      LOG("stream GetStreamDescriptor");
      if (!p) return E_POINTER;
      EnterCriticalSection(&cs);
      if (shutdown) { LeaveCriticalSection(&cs); return MF_E_SHUTDOWN; }
      *p = sd; sd->AddRef();
      LeaveCriticalSection(&cs);
      return S_OK;
   }
   STDMETHODIMP RequestSample(IUnknown *token) override
   {
      static LONG n;
      if (InterlockedIncrement(&n) <= 5) LOG("stream RequestSample %p", token);
      EnterCriticalSection(&cs);
      if (shutdown) { LeaveCriticalSection(&cs); return MF_E_SHUTDOWN; }
      if (state != MF_STREAM_STATE_RUNNING) { LeaveCriticalSection(&cs); return MF_E_INVALIDREQUEST; }
      if (ntokens < 16) {
         tokens[ntokens++] = token;
         if (token) token->AddRef();
      }
      pending++;
      LeaveCriticalSection(&cs);
      SetEvent(wake);
      return S_OK;
   }
   /* IMFMediaStream2 */
   STDMETHODIMP SetStreamState(MF_STREAM_STATE v) override
   {
      LOG("stream SetStreamState %d", (int)v);
      EnterCriticalSection(&cs);
      if (shutdown) { LeaveCriticalSection(&cs); return MF_E_SHUTDOWN; }
      bool was = state == MF_STREAM_STATE_RUNNING;
      state = v;
      LeaveCriticalSection(&cs);
      if (v == MF_STREAM_STATE_RUNNING && !was) startThread();
      else if (v != MF_STREAM_STATE_RUNNING && was) stopThread();
      return S_OK;
   }
   STDMETHODIMP GetStreamState(MF_STREAM_STATE *v) override
   {
      if (!v) return E_POINTER;
      EnterCriticalSection(&cs);
      *v = state;
      LeaveCriticalSection(&cs);
      return S_OK;
   }

   /* IKsControl: no properties */
   STDMETHODIMP KsProperty(PKSPROPERTY p, ULONG pl, LPVOID d, ULONG dl, ULONG *br) override
   { (void)pl; (void)d; (void)dl; if (br) *br = 0; if (p) { char b[64]; LOG("stream KsProperty %s id %lu flags 0x%lx", iidstr(p->Set, b), p->Id, p->Flags); } return HRESULT_FROM_WIN32(ERROR_SET_NOT_FOUND); }
   STDMETHODIMP KsMethod(PKSMETHOD m, ULONG ml, LPVOID d, ULONG dl, ULONG *br) override
   { (void)m; (void)ml; (void)d; (void)dl; if (br) *br = 0; return HRESULT_FROM_WIN32(ERROR_SET_NOT_FOUND); }
   STDMETHODIMP KsEvent(PKSEVENT e, ULONG el, LPVOID d, ULONG dl, ULONG *br) override
   { (void)e; (void)el; (void)d; (void)dl; if (br) *br = 0; return HRESULT_FROM_WIN32(ERROR_SET_NOT_FOUND); }

   void setAllocator(IUnknown *a)
   {
      EnterCriticalSection(&cs);
      if (alloc) { alloc->Release(); alloc = nullptr; }
      allocInit = false;
      HRESULT hr = a ? a->QueryInterface(__uuidof(IMFVideoSampleAllocator), (void **)&alloc) : E_POINTER;
      LeaveCriticalSection(&cs);
      LOG("stream setAllocator %p -> 0x%08lx", a, hr);
   }
   void initAllocator()
   {
      if (!alloc || allocInit) return;
      IMFMediaTypeHandler *th = nullptr;
      IMFMediaType *cur = nullptr;
      HRESULT hr = E_FAIL;
      if (sd && SUCCEEDED(sd->GetMediaTypeHandler(&th))) {
         if (SUCCEEDED(th->GetCurrentMediaType(&cur))) {
            hr = alloc->InitializeSampleAllocator(10, cur);
            cur->Release();
         }
         th->Release();
      }
      allocInit = SUCCEEDED(hr);
      LOG("stream InitializeSampleAllocator -> 0x%08lx", hr);
   }

   HRESULT start(bool first)
   {
      initAllocator();
      EnterCriticalSection(&cs);
      state = MF_STREAM_STATE_RUNNING;
      LeaveCriticalSection(&cs);
      startThread();
      (void)first;
      return QueueEvent(MEStreamStarted, GUID_NULL, S_OK, nullptr);
   }
   HRESULT stop()
   {
      EnterCriticalSection(&cs);
      state = MF_STREAM_STATE_STOPPED;
      LeaveCriticalSection(&cs);
      stopThread();
      if (alloc && allocInit) { alloc->UninitializeSampleAllocator(); allocInit = false; }
      return QueueEvent(MEStreamStopped, GUID_NULL, S_OK, nullptr);
   }
   void doShutdown()
   {
      stopThread();
      EnterCriticalSection(&cs);
      shutdown = true;
      for (int i = 0; i < ntokens; i++) if (tokens[i]) tokens[i]->Release();
      ntokens = 0;
      if (queue) { queue->Shutdown(); queue->Release(); queue = nullptr; }
      if (sd) { sd->Release(); sd = nullptr; }
      if (alloc) { if (allocInit) alloc->UninitializeSampleAllocator(); alloc->Release(); alloc = nullptr; allocInit = false; }
      LeaveCriticalSection(&cs);
   }
};

class Source : public IMFMediaSourceEx, public IMFGetService, public IKsControl, public IMFSampleAllocatorControl_ {
public:
   volatile LONG ref = 1;
   CRITICAL_SECTION cs;
   IMFMediaEventQueue *queue = nullptr;
   IMFPresentationDescriptor *pd = nullptr;
   IMFAttributes *attrs = nullptr;
   Stream *stream = nullptr;
   bool shutdown = false, started = false, everStarted = false;

   Source() { InitializeCriticalSection(&cs); InterlockedIncrement(&g_dllRefs); }
   virtual ~Source() { DeleteCriticalSection(&cs); InterlockedDecrement(&g_dllRefs); }

   HRESULT init()
   {
      HRESULT hr = MFCreateEventQueue(&queue);
      if (FAILED(hr)) return hr;
      hr = MFCreateAttributes(&attrs, 4);
      if (FAILED(hr)) return hr;
      /* sensor profile "Legacy" with no constraints (Microsoft's VCamSample does the same; the Frame
       * Server / Camera app look for MF_DEVICEMFT_SENSORPROFILE_COLLECTION on the source attributes) */
      {
         HMODULE sg = LoadLibraryW(L"mfsensorgroup.dll");
         typedef HRESULT (WINAPI *PCP)(REFGUID, UINT32, LPCWSTR, IMFSensorProfile_ **);
         typedef HRESULT (WINAPI *PCC)(IMFSensorProfileCollection_ **);
         PCP cp = sg ? (PCP)GetProcAddress(sg, "MFCreateSensorProfile") : nullptr;
         PCC cc = sg ? (PCC)GetProcAddress(sg, "MFCreateSensorProfileCollection") : nullptr;
         IMFSensorProfileCollection_ *col = nullptr;
         IMFSensorProfile_ *prof = nullptr;
         HRESULT h1 = E_FAIL, h2 = E_FAIL, h3 = E_FAIL, h4 = E_FAIL;
         if (cp && cc && SUCCEEDED(h1 = cc(&col)) && SUCCEEDED(h2 = cp(KSCAMERAPROFILE_Legacy_, 0, nullptr, &prof))) {
            h3 = prof->AddProfileFilter(0, L"((RES==;FRT<=30,1;SUT==))");
            h4 = col->AddProfile(prof);
            attrs->SetUnknown(MF_DEVICEMFT_SENSORPROFILE_COLLECTION_, col);
         }
         LOG("sensor profile: %p %p col 0x%08lx prof 0x%08lx filter 0x%08lx add 0x%08lx", cp, cc, h1, h2, h3, h4);
         if (prof) prof->Release();
         if (col) col->Release();
      }
      stream = new (std::nothrow) Stream(this);
      if (!stream) return E_OUTOFMEMORY;
      hr = stream->init();
      if (FAILED(hr)) return hr;
      IMFStreamDescriptor *sd = stream->sd;
      hr = MFCreatePresentationDescriptor(1, &sd, &pd);
      if (FAILED(hr)) return hr;
      pd->SelectStream(0);
      LOG("source created");
      return S_OK;
   }

   /* IUnknown */
   STDMETHODIMP QueryInterface(REFIID riid, void **ppv) override
   {
      if (!ppv) return E_POINTER;
      if (riid == IID_IUnknown || riid == IID_IMFMediaEventGenerator || riid == IID_IMFMediaSource || riid == IID_IMFMediaSourceEx_)
         *ppv = static_cast<IMFMediaSourceEx *>(this);
      else if (riid == IID_IMFGetService)
         *ppv = static_cast<IMFGetService *>(this);
      else if (riid == IID_IKsControl_)
         *ppv = static_cast<IKsControl *>(this);
      else if (riid == IID_IMFSampleAllocatorControl_)
         *ppv = static_cast<IMFSampleAllocatorControl_ *>(this);
      else { QI_MISS("source", riid); *ppv = nullptr; return E_NOINTERFACE; }
      AddRef();
      return S_OK;
   }
   STDMETHODIMP_(ULONG) AddRef() override { return InterlockedIncrement(&ref); }
   STDMETHODIMP_(ULONG) Release() override
   {
      LONG r = InterlockedDecrement(&ref);
      if (!r) {
         if (!shutdown) Shutdown();
         if (stream) stream->Release();
         if (pd) pd->Release();
         if (attrs) attrs->Release();
         delete this;
      }
      return r;
   }
   /* IMFMediaEventGenerator */
   STDMETHODIMP GetEvent(DWORD f, IMFMediaEvent **e) override
   {
      IMFMediaEventQueue *q;
      EnterCriticalSection(&cs);
      if (shutdown) { LeaveCriticalSection(&cs); return MF_E_SHUTDOWN; }
      q = queue; q->AddRef();
      LeaveCriticalSection(&cs);
      HRESULT hr = q->GetEvent(f, e);
      q->Release();
      return hr;
   }
   STDMETHODIMP BeginGetEvent(IMFAsyncCallback *cb, IUnknown *st) override
   {
      EnterCriticalSection(&cs);
      HRESULT hr = shutdown ? MF_E_SHUTDOWN : queue->BeginGetEvent(cb, st);
      LeaveCriticalSection(&cs);
      return hr;
   }
   STDMETHODIMP EndGetEvent(IMFAsyncResult *r, IMFMediaEvent **e) override
   {
      EnterCriticalSection(&cs);
      HRESULT hr = shutdown ? MF_E_SHUTDOWN : queue->EndGetEvent(r, e);
      LeaveCriticalSection(&cs);
      return hr;
   }
   STDMETHODIMP QueueEvent(MediaEventType t, REFGUID g, HRESULT s, const PROPVARIANT *v) override
   {
      EnterCriticalSection(&cs);
      HRESULT hr = shutdown ? MF_E_SHUTDOWN : queue->QueueEventParamVar(t, g, s, v);
      LeaveCriticalSection(&cs);
      return hr;
   }
   /* IMFMediaSource */
   STDMETHODIMP GetCharacteristics(DWORD *c) override
   {
      LOG("source %s", "GetCharacteristics");
      if (!c) return E_POINTER;
      if (shutdown) return MF_E_SHUTDOWN;
      *c = MFMEDIASOURCE_IS_LIVE;
      return S_OK;
   }
   STDMETHODIMP CreatePresentationDescriptor(IMFPresentationDescriptor **p) override
   {
      LOG("source %s", "CreatePresentationDescriptor");
      if (!p) return E_POINTER;
      EnterCriticalSection(&cs);
      HRESULT hr = shutdown ? MF_E_SHUTDOWN : pd->Clone(p);
      LeaveCriticalSection(&cs);
      return hr;
   }
   STDMETHODIMP Start(IMFPresentationDescriptor *p, const GUID *fmt, const PROPVARIANT *startPos) override
   {
      LOG("source Start");
      if (!p) return E_INVALIDARG;
      if (fmt && *fmt != GUID_NULL) return MF_E_UNSUPPORTED_TIME_FORMAT;
      EnterCriticalSection(&cs);
      if (shutdown) { LeaveCriticalSection(&cs); return MF_E_SHUTDOWN; }
      BOOL sel = FALSE;
      IMFStreamDescriptor *sd = nullptr;
      HRESULT hr = p->GetStreamDescriptorByIndex(0, &sel, &sd);
      if (sd) sd->Release();
      if (SUCCEEDED(hr) && sel) {
         PROPVARIANT v;
         PropVariantInit(&v);
         v.vt = VT_UNKNOWN;
         v.punkVal = static_cast<IMFMediaStream2 *>(stream);
         hr = queue->QueueEventParamVar(everStarted ? MEUpdatedStream : MENewStream, GUID_NULL, S_OK, &v);
         everStarted = true;
         LeaveCriticalSection(&cs);
         stream->start(true);
         EnterCriticalSection(&cs);
      }
      started = true;
      PROPVARIANT t;
      PropVariantInit(&t);
      t.vt = VT_I8;
      t.hVal.QuadPart = MFGetSystemTime();
      hr = queue->QueueEventParamVar(MESourceStarted, GUID_NULL, S_OK, startPos && startPos->vt != VT_EMPTY ? startPos : &t);
      LeaveCriticalSection(&cs);
      return hr;
   }
   STDMETHODIMP Stop() override
   {
      LOG("source Stop");
      EnterCriticalSection(&cs);
      if (shutdown) { LeaveCriticalSection(&cs); return MF_E_SHUTDOWN; }
      started = false;
      LeaveCriticalSection(&cs);
      stream->stop();
      return QueueEvent(MESourceStopped, GUID_NULL, S_OK, nullptr);
   }
   STDMETHODIMP Pause() override { return MF_E_INVALID_STATE_TRANSITION; }
   STDMETHODIMP Shutdown() override
   {
      LOG("source Shutdown");
      EnterCriticalSection(&cs);
      if (shutdown) { LeaveCriticalSection(&cs); return MF_E_SHUTDOWN; }
      shutdown = true;
      LeaveCriticalSection(&cs);
      if (stream) stream->doShutdown();
      EnterCriticalSection(&cs);
      if (queue) { queue->Shutdown(); queue->Release(); queue = nullptr; }
      LeaveCriticalSection(&cs);
      return S_OK;
   }
   /* IMFMediaSourceEx */
   STDMETHODIMP GetSourceAttributes(IMFAttributes **a) override
   {
      LOG("source %s", "GetSourceAttributes");
      if (!a) return E_POINTER;
      *a = attrs; attrs->AddRef();
      return S_OK;
   }
   STDMETHODIMP GetStreamAttributes(DWORD id, IMFAttributes **a) override
   {
      LOG("source %s", "GetStreamAttributes");
      if (!a) return E_POINTER;
      if (id != 0) return MF_E_INVALIDSTREAMNUMBER;
      return stream->sd->QueryInterface(IID_IMFAttributes, (void **)a);
   }
   STDMETHODIMP SetD3DManager(IUnknown *m) override { LOG("source SetD3DManager %p", m); return S_OK; }
   /* IMFSampleAllocatorControl: samples come from the Frame Server's allocator (system memory: no D3D manager set) */
   STDMETHODIMP SetDefaultAllocator(DWORD id, IUnknown *a) override
   {
      LOG("source SetDefaultAllocator %lu %p", id, a);
      if (id != 0) return MF_E_INVALIDSTREAMNUMBER;
      if (stream) stream->setAllocator(a);
      return S_OK;
   }
   STDMETHODIMP GetAllocatorUsage(DWORD id, DWORD *inId, int *usage) override
   {
      LOG("source GetAllocatorUsage %lu", id);
      if (!inId || !usage) return E_POINTER;
      *inId = id;
      *usage = 0;   /* MFSampleAllocatorUsage_UsesProvidedAllocator (as Microsoft's VCamSample) */
      return S_OK;
   }
   /* IMFGetService */
   STDMETHODIMP GetService(REFGUID s, REFIID r, LPVOID *o) override { char b[64], c[64]; LOG("source GetService %s %s", iidstr(s, b), iidstr(r, c)); if (o) *o = nullptr; return MF_E_UNSUPPORTED_SERVICE; }
   /* IKsControl: no properties */
   STDMETHODIMP KsProperty(PKSPROPERTY p, ULONG pl, LPVOID d, ULONG dl, ULONG *br) override
   { (void)pl; (void)d; (void)dl; if (br) *br = 0; if (p) { char b[64]; LOG("source KsProperty %s id %lu flags 0x%lx len %lu data %lu", iidstr(p->Set, b), p->Id, p->Flags, pl, dl); }
     /* "which property sets do you support?" (SETSUPPORT, Set = GUID_NULL): none - answer with an empty list
      * instead of an error */
     if (p && (p->Flags & 0x100) && IsEqualGUID(p->Set, GUID_NULL)) return S_OK;
     return HRESULT_FROM_WIN32(ERROR_SET_NOT_FOUND); }
   STDMETHODIMP KsMethod(PKSMETHOD m, ULONG ml, LPVOID d, ULONG dl, ULONG *br) override
   { (void)m; (void)ml; (void)d; (void)dl; if (br) *br = 0; return HRESULT_FROM_WIN32(ERROR_SET_NOT_FOUND); }
   STDMETHODIMP KsEvent(PKSEVENT e, ULONG el, LPVOID d, ULONG dl, ULONG *br) override
   { (void)e; (void)el; (void)d; (void)dl; if (br) *br = 0; return HRESULT_FROM_WIN32(ERROR_SET_NOT_FOUND); }
};

STDMETHODIMP Stream::GetMediaSource(IMFMediaSource **ms)
{
   if (!ms) return E_POINTER;
   if (shutdown) return MF_E_SHUTDOWN;
   *ms = static_cast<IMFMediaSourceEx *>(source);
   (*ms)->AddRef();
   return S_OK;
}

HRESULT Stream::init()
{
   HRESULT hr = MFCreateEventQueue(&queue);
   if (FAILED(hr)) return hr;
   wake = CreateEventW(nullptr, FALSE, FALSE, nullptr);
   /* 816x612 (default), 1632x1224 (full sensor) and 640x480, each NV12 and RGB32 */
   static const int sizes[3][2] = { { OW, OH }, { 1632, 1224 }, { 640, 480 } };
   IMFMediaType *types[6] = {};
   int nt = 0;
   for (int si = 0; si < 3; si++) {
      for (int f = 0; f < 2; f++) {
         IMFMediaType *t = nullptr;
         if (FAILED(MFCreateMediaType(&t))) continue;
         const int w = sizes[si][0], h = sizes[si][1];
         t->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
         t->SetGUID(MF_MT_SUBTYPE, f ? MFVideoFormat_RGB32 : MFVideoFormat_NV12);
         t->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
         t->SetUINT32(MF_MT_ALL_SAMPLES_INDEPENDENT, TRUE);
         t->SetUINT32(MF_MT_FIXED_SIZE_SAMPLES, TRUE);
         t->SetUINT32(MF_MT_DEFAULT_STRIDE, f ? w * 4 : w);
         t->SetUINT32(MF_MT_SAMPLE_SIZE, f ? w * h * 4 : w * h * 3 / 2);
         t->SetUINT64(MF_MT_FRAME_SIZE, ((UINT64)w << 32) | (UINT64)h);
         t->SetUINT64(MF_MT_FRAME_RATE, ((UINT64)FPS << 32) | 1);
         t->SetUINT64(MF_MT_PIXEL_ASPECT_RATIO, ((UINT64)1 << 32) | 1);
         t->SetUINT32(MF_MT_AVG_BITRATE, (UINT32)((UINT64)w * h * (f ? 32 : 12) * FPS));
         types[nt++] = t;
      }
   }
   hr = MFCreateStreamDescriptor(0, nt, types, &sd);
   if (SUCCEEDED(hr)) {
      IMFMediaTypeHandler *th = nullptr;
      if (SUCCEEDED(sd->GetMediaTypeHandler(&th))) { th->SetCurrentMediaType(types[0]); th->Release(); }
      sd->SetGUID(MF_DEVICESTREAM_STREAM_CATEGORY_, PINNAME_VIDEO_CAPTURE_);
      sd->SetUINT32(MF_DEVICESTREAM_STREAM_ID_, 0);
      sd->SetUINT32(MF_DEVICESTREAM_FRAMESERVER_SHARED_, 1);
      sd->SetUINT32(MF_DEVICESTREAM_ATTRIBUTE_FRAMESOURCE_TYPES_, MFFrameSourceTypes_Color_);
   }
   for (int i = 0; i < nt; i++) types[i]->Release();
   return hr;
}

void Stream::startThread()
{
   if (thread) return;
   InterlockedExchange(&quit, 0);
   t0 = MFGetSystemTime();
   thread = CreateThread(nullptr, 0, threadMain, this, 0, nullptr);
   LOG("stream thread started");
}

void Stream::stopThread()
{
   if (!thread) return;
   InterlockedExchange(&quit, 1);
   SetEvent(wake);
   WaitForSingleObject(thread, 5000);
   CloseHandle(thread);
   thread = nullptr;
   LOG("stream thread stopped");
}

void Stream::run()
{
   AddRef();
   /* which of our types did the app pick? */
   bool rgbOut = false;
   int W = OW, H = OH;
   {
      IMFMediaTypeHandler *th = nullptr;
      IMFMediaType *cur = nullptr;
      GUID sub = GUID_NULL;
      if (sd && SUCCEEDED(sd->GetMediaTypeHandler(&th))) {
         if (SUCCEEDED(th->GetCurrentMediaType(&cur))) {
            UINT64 fs = 0;
            cur->GetGUID(MF_MT_SUBTYPE, &sub);
            if (SUCCEEDED(cur->GetUINT64(MF_MT_FRAME_SIZE, &fs)) && (fs >> 32) && (UINT32)fs) { W = (int)(fs >> 32); H = (int)(UINT32)fs; }
            cur->Release();
         }
         th->Release();
      }
      rgbOut = (sub == MFVideoFormat_RGB32);
      LOG("stream run: output %s %dx%d", rgbOut ? "RGB32" : "NV12", W, H);
   }
   prod.wantFull = W > OW;
   if (!prodOpen) prodOpen = prod.open();
   while (!quit) {
      bool fresh = prodOpen && prod.next();     /* blocks up to ~250 ms for a sensor frame */
      if (!prodOpen) Sleep(1000 / FPS);           /* no camera: gray frames at the frame rate */
      else if (!fresh) Sleep(5);
      /* One sample per pass, then fetch again. Draining every outstanding request here never returns
       * when the app re-requests as fast as we render: the same picture repeats and the driver's 5 s
       * idle stop fires. */
      for (int once = 0; once < 1; once++) {
         IUnknown *tok = nullptr;
         EnterCriticalSection(&cs);
         if (shutdown || state != MF_STREAM_STATE_RUNNING || pending == 0) { LeaveCriticalSection(&cs); break; }
         pending--;
         if (ntokens) {
            tok = tokens[0];
            memmove(tokens, tokens + 1, sizeof(tokens[0]) * (ntokens - 1));
            ntokens--;
         }
         LeaveCriticalSection(&cs);
         IMFMediaBuffer *buf = nullptr;
         IMFSample *s = nullptr;
         const DWORD bytes = rgbOut ? (DWORD)W * H * 4 : (DWORD)W * H * 3 / 2;
         if (alloc) {
            if (!allocInit) initAllocator();
            HRESULT ah = allocInit ? alloc->AllocateSample(&s) : E_FAIL;
            if (SUCCEEDED(ah) && s && SUCCEEDED(s->GetBufferByIndex(0, &buf))) {
               IMF2DBuffer *b2 = nullptr;
               BYTE *scan0 = nullptr;
               LONG pitch = 0;
               if (SUCCEEDED(buf->QueryInterface(IID_IMF2DBuffer, (void **)&b2)) && SUCCEEDED(b2->Lock2D(&scan0, &pitch))) {
                  render_frame(prod, W, H, rgbOut, scan0, pitch);
                  b2->Unlock2D();
               } else {
                  BYTE *p = nullptr;
                  if (SUCCEEDED(buf->Lock(&p, nullptr, nullptr))) {
                     render_frame(prod, W, H, rgbOut, p, rgbOut ? W * 4 : W);
                     buf->Unlock();
                  }
               }
               if (b2) b2->Release();
               buf->SetCurrentLength(bytes);
               s->SetSampleTime(MFGetSystemTime());
               s->SetSampleDuration(10000000LL / FPS);
               if (tok) s->SetUnknown(MFSampleExtension_Token_, tok);
               PROPVARIANT v;
               PropVariantInit(&v);
               v.vt = VT_UNKNOWN;
               v.punkVal = s;
               QueueEvent(MEMediaSample, GUID_NULL, S_OK, &v);
               buf->Release();
               s->Release();
               if (tok) tok->Release();
               continue;
            }
            if (buf) { buf->Release(); buf = nullptr; }
            if (s) { s->Release(); s = nullptr; }
            static LONG an;
            if (InterlockedIncrement(&an) <= 5) LOG("AllocateSample failed 0x%08lx - own buffer", ah);
         }
         if (SUCCEEDED(MFCreateMemoryBuffer(bytes, &buf))) {
            BYTE *p = nullptr;
            if (SUCCEEDED(buf->Lock(&p, nullptr, nullptr))) {
               render_frame(prod, W, H, rgbOut, p, rgbOut ? W * 4 : W);
               buf->Unlock();
               buf->SetCurrentLength(bytes);
            }
            if (SUCCEEDED(MFCreateSample(&s))) {
               s->AddBuffer(buf);
               s->SetSampleTime(MFGetSystemTime());
               s->SetSampleDuration(10000000LL / FPS);
               if (tok) s->SetUnknown(MFSampleExtension_Token_, tok);
               PROPVARIANT v;
               PropVariantInit(&v);
               v.vt = VT_UNKNOWN;
               v.punkVal = s;
               QueueEvent(MEMediaSample, GUID_NULL, S_OK, &v);
               s->Release();
            }
            buf->Release();
         }
         if (tok) tok->Release();
      }
      EnterCriticalSection(&cs);
      int pend = pending;
      LeaveCriticalSection(&cs);
      if (pend == 0) WaitForSingleObject(wake, 100);
   }
   if (prodOpen) { prod.close(); prodOpen = false; }
   Release();
}

/* ------------------------------------------------------------------------------------------------
 * Activator: the Frame Server CoCreates our CLSID and asks for IMFActivate (setup Start failed with
 * E_NOINTERFACE without it); ActivateObject then makes the media source.
 * ------------------------------------------------------------------------------------------------ */
#define FWD0(name) STDMETHODIMP name() override { LOG("activator " #name); return attrs->name(); }
#define AL(what, k, hr) do { char _b[64]; LOG("activator %s %s -> 0x%08lx", what, iidstr(k, _b), (unsigned long)(hr)); } while (0)
class Activator : public IMFActivate {
public:
   volatile LONG ref = 1;
   IMFAttributes *attrs = nullptr;
   Source *source = nullptr;
   Activator() { InterlockedIncrement(&g_dllRefs); }
   virtual ~Activator()
   {
      LOG("activator released");
      if (source) source->Release();
      if (attrs) attrs->Release();
      InterlockedDecrement(&g_dllRefs);
   }
   HRESULT init()
   {
      HRESULT hr = MFCreateAttributes(&attrs, 4);
      if (FAILED(hr)) return hr;
      attrs->SetUINT32(MF_VIRTUALCAMERA_PROVIDE_ASSOCIATED_CAMERA_SOURCES_, 1);
      attrs->SetGUID(MFT_TRANSFORM_CLSID_Attribute_, CLSID_PipaVCam);
      return S_OK;
   }
   STDMETHODIMP QueryInterface(REFIID riid, void **ppv) override
   {
      if (!ppv) return E_POINTER;
      if (riid == IID_IUnknown || riid == IID_IMFAttributes || riid == IID_IMFActivate) {
         *ppv = static_cast<IMFActivate *>(this);
         AddRef();
         return S_OK;
      }
      QI_MISS("activator", riid);
      *ppv = nullptr;
      return E_NOINTERFACE;
   }
   STDMETHODIMP_(ULONG) AddRef() override { return InterlockedIncrement(&ref); }
   STDMETHODIMP_(ULONG) Release() override
   {
      LONG r = InterlockedDecrement(&ref);
      if (!r) delete this;
      return r;
   }
   /* IMFActivate */
   STDMETHODIMP ActivateObject(REFIID riid, void **ppv) override
   {
      LOG("ActivateObject");
      if (!ppv) return E_POINTER;
      if (!source) {
         Source *s = new (std::nothrow) Source();
         if (!s) return E_OUTOFMEMORY;
         HRESULT hr = s->init();
         if (FAILED(hr)) { LOG("source init failed 0x%08lx", hr); s->Release(); return hr; }
         /* the Frame Server passes its settings as activator attributes: hand them on */
         attrs->CopyAllItems(s->attrs);
         source = s;
      }
      HRESULT hr = source->QueryInterface(riid, ppv);
      if (FAILED(hr)) LOG("ActivateObject QI failed 0x%08lx", hr);
      return hr;
   }
   STDMETHODIMP ShutdownObject() override
   {
      LOG("ShutdownObject");
      if (source) { source->Shutdown(); source->Release(); source = nullptr; }
      return S_OK;
   }
   STDMETHODIMP DetachObject() override
   {
      LOG("DetachObject");
      if (source) { source->Release(); source = nullptr; }
      return S_OK;
   }
   /* IMFAttributes -> attrs */
   STDMETHODIMP GetItem(REFGUID k, PROPVARIANT *v) override { HRESULT hr = attrs->GetItem(k, v); AL("GetItem", k, hr); return hr; }
   STDMETHODIMP GetItemType(REFGUID k, MF_ATTRIBUTE_TYPE *t) override { HRESULT hr = attrs->GetItemType(k, t); AL("GetItemType", k, hr); return hr; }
   STDMETHODIMP CompareItem(REFGUID k, REFPROPVARIANT v, BOOL *r) override { return attrs->CompareItem(k, v, r); }
   STDMETHODIMP Compare(IMFAttributes *a, MF_ATTRIBUTES_MATCH_TYPE m, BOOL *r) override { return attrs->Compare(a, m, r); }
   STDMETHODIMP GetUINT32(REFGUID k, UINT32 *v) override { HRESULT hr = attrs->GetUINT32(k, v); AL("GetUINT32", k, hr); return hr; }
   STDMETHODIMP GetUINT64(REFGUID k, UINT64 *v) override { HRESULT hr = attrs->GetUINT64(k, v); AL("GetUINT64", k, hr); return hr; }
   STDMETHODIMP GetDouble(REFGUID k, double *v) override { return attrs->GetDouble(k, v); }
   STDMETHODIMP GetGUID(REFGUID k, GUID *v) override { HRESULT hr = attrs->GetGUID(k, v); AL("GetGUID", k, hr); return hr; }
   STDMETHODIMP GetStringLength(REFGUID k, UINT32 *l) override { HRESULT hr = attrs->GetStringLength(k, l); AL("GetStringLength", k, hr); return hr; }
   STDMETHODIMP GetString(REFGUID k, LPWSTR v, UINT32 n, UINT32 *l) override { HRESULT hr = attrs->GetString(k, v, n, l); AL("GetString", k, hr); return hr; }
   STDMETHODIMP GetAllocatedString(REFGUID k, LPWSTR *v, UINT32 *l) override { HRESULT hr = attrs->GetAllocatedString(k, v, l); AL("GetAllocatedString", k, hr); return hr; }
   STDMETHODIMP GetBlobSize(REFGUID k, UINT32 *s) override { HRESULT hr = attrs->GetBlobSize(k, s); AL("GetBlobSize", k, hr); return hr; }
   STDMETHODIMP GetBlob(REFGUID k, UINT8 *b, UINT32 n, UINT32 *s) override { return attrs->GetBlob(k, b, n, s); }
   STDMETHODIMP GetAllocatedBlob(REFGUID k, UINT8 **b, UINT32 *s) override { HRESULT hr = attrs->GetAllocatedBlob(k, b, s); AL("GetAllocatedBlob", k, hr); return hr; }
   STDMETHODIMP GetUnknown(REFGUID k, REFIID r, LPVOID *p) override { char b[64]; LOG("activator GetUnknown %s", iidstr(k, b)); return attrs->GetUnknown(k, r, p); }
   STDMETHODIMP SetItem(REFGUID k, REFPROPVARIANT v) override { AL("SetItem", k, 0); return attrs->SetItem(k, v); }
   STDMETHODIMP DeleteItem(REFGUID k) override { return attrs->DeleteItem(k); }
   FWD0(DeleteAllItems)
   STDMETHODIMP SetUINT32(REFGUID k, UINT32 v) override { AL("SetUINT32", k, (HRESULT)v); return attrs->SetUINT32(k, v); }
   STDMETHODIMP SetUINT64(REFGUID k, UINT64 v) override { return attrs->SetUINT64(k, v); }
   STDMETHODIMP SetDouble(REFGUID k, double v) override { return attrs->SetDouble(k, v); }
   STDMETHODIMP SetGUID(REFGUID k, REFGUID v) override { AL("SetGUID", k, 0); return attrs->SetGUID(k, v); }
   STDMETHODIMP SetString(REFGUID k, LPCWSTR v) override { char b[64]; LOG("activator SetString %s = %ls", iidstr(k, b), v ? v : L""); return attrs->SetString(k, v); }
   STDMETHODIMP SetBlob(REFGUID k, const UINT8 *b, UINT32 s) override { return attrs->SetBlob(k, b, s); }
   STDMETHODIMP SetUnknown(REFGUID k, IUnknown *u) override { char b[64]; LOG("activator SetUnknown %s", iidstr(k, b)); return attrs->SetUnknown(k, u); }
   FWD0(LockStore)
   FWD0(UnlockStore)
   STDMETHODIMP GetCount(UINT32 *c) override { HRESULT hr = attrs->GetCount(c); LOG("activator GetCount -> %u", c ? *c : 0); return hr; }
   STDMETHODIMP GetItemByIndex(UINT32 i, GUID *k, PROPVARIANT *v) override { return attrs->GetItemByIndex(i, k, v); }
   STDMETHODIMP CopyAllItems(IMFAttributes *d) override { LOG("activator CopyAllItems"); return attrs->CopyAllItems(d); }
};

/* ------------------------------------------------------------------------------------------------
 * COM plumbing
 * ------------------------------------------------------------------------------------------------ */
class Factory : public IClassFactory {
public:
   STDMETHODIMP QueryInterface(REFIID riid, void **ppv) override
   {
      if (!ppv) return E_POINTER;
      if (riid == IID_IUnknown || riid == IID_IClassFactory) { *ppv = this; AddRef(); return S_OK; }
      *ppv = nullptr;
      return E_NOINTERFACE;
   }
   STDMETHODIMP_(ULONG) AddRef() override { InterlockedIncrement(&g_dllRefs); return 2; }
   STDMETHODIMP_(ULONG) Release() override { InterlockedDecrement(&g_dllRefs); return 1; }
   STDMETHODIMP CreateInstance(IUnknown *outer, REFIID riid, void **ppv) override
   {
      if (outer) return CLASS_E_NOAGGREGATION;
      if (!ppv) return E_POINTER;
      *ppv = nullptr;
      /* the Frame Server wants an activator (IMFActivate); a direct IMFMediaSource request gets the source */
      if (riid == IID_IMFMediaSource || riid == IID_IMFMediaSourceEx_) {
         LOG("CreateInstance (source)");
         Source *s = new (std::nothrow) Source();
         if (!s) return E_OUTOFMEMORY;
         HRESULT hr = s->init();
         if (SUCCEEDED(hr)) hr = s->QueryInterface(riid, ppv);
         s->Release();
         return hr;
      }
      {
         char exe[MAX_PATH] = "", user[128] = "";
         DWORD n = sizeof user;
         GetModuleFileNameA(NULL, exe, MAX_PATH);
         GetUserNameA(user, &n);
         LOG("CreateInstance (activator) in %s as %s", exe, user);
      }
      Activator *a = new (std::nothrow) Activator();
      if (!a) return E_OUTOFMEMORY;
      HRESULT hr = a->init();
      if (SUCCEEDED(hr)) hr = a->QueryInterface(riid, ppv);
      if (FAILED(hr)) LOG("CreateInstance failed 0x%08lx", hr);
      a->Release();
      return hr;
   }
   STDMETHODIMP LockServer(BOOL l) override { if (l) InterlockedIncrement(&g_dllRefs); else InterlockedDecrement(&g_dllRefs); return S_OK; }
};
static Factory g_factory;

extern "C" BOOL WINAPI DllMain(HINSTANCE h, DWORD r, LPVOID p)
{
   (void)p;
   if (r == DLL_PROCESS_ATTACH) {
      g_module = h;
      InitializeCriticalSection(&g_logLock);
      DisableThreadLibraryCalls(h);
   }
   return TRUE;
}

extern "C" __declspec(dllexport) HRESULT WINAPI DllGetClassObject(REFCLSID c, REFIID r, void **ppv)
{
   if (c != CLSID_PipaVCam) return CLASS_E_CLASSNOTAVAILABLE;
   return g_factory.QueryInterface(r, ppv);
}

extern "C" __declspec(dllexport) HRESULT WINAPI DllCanUnloadNow(void)
{
   return g_dllRefs == 0 ? S_OK : S_FALSE;
}

static const wchar_t *kClsidKey = L"Software\\Classes\\CLSID\\{6E3B1C1A-7C1F-4B8C-9A51-50495041564D}";

extern "C" __declspec(dllexport) HRESULT WINAPI DllRegisterServer(void)
{
   wchar_t path[MAX_PATH];
   GetModuleFileNameW(g_module, path, MAX_PATH);
   HKEY k;
   wchar_t sub[256];
   swprintf(sub, 256, L"%s\\InprocServer32", kClsidKey);
   if (RegCreateKeyExW(HKEY_LOCAL_MACHINE, sub, 0, nullptr, 0, KEY_WRITE, nullptr, &k, nullptr)) return E_FAIL;
   RegSetValueExW(k, nullptr, 0, REG_SZ, (const BYTE *)path, (DWORD)((wcslen(path) + 1) * 2));
   RegSetValueExW(k, L"ThreadingModel", 0, REG_SZ, (const BYTE *)L"Both", 10);
   RegCloseKey(k);
   if (!RegCreateKeyExW(HKEY_LOCAL_MACHINE, kClsidKey, 0, nullptr, 0, KEY_WRITE, nullptr, &k, nullptr)) {
      const wchar_t *n = L"pipa front camera source";
      RegSetValueExW(k, nullptr, 0, REG_SZ, (const BYTE *)n, (DWORD)((wcslen(n) + 1) * 2));
      RegCloseKey(k);
   }
   return S_OK;
}

extern "C" __declspec(dllexport) HRESULT WINAPI DllUnregisterServer(void)
{
   RegDeleteTreeW(HKEY_LOCAL_MACHINE, kClsidKey);
   return S_OK;
}
