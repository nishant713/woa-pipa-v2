/*
 * pipacam_view.exe - live view of the pipa front camera (Claude, 14 Dec 2026).
 * Talks to pipacam.sys through \\.\PipaCam (pipacam_ioctl.h): starts streaming, pulls RAW10 frames,
 * debayers them (GBRG, 2x2 -> 816x612 RGB), auto exposure + gray-world white balance + gamma,
 * and shows them in a window.
 *
 * Keys:  S / click "snapshot" area = save a full-resolution photo (BMP) to Pictures\pipacam\
 *        M = mirror on/off (default on = selfie view)    A = auto exposure on/off
 *        Up/Down = exposure (manual)    Left/Right = analog gain (manual)    Esc = quit
 * Log:   C:\elish\pipacam_view.log (fetched by the PC cycle)
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winioctl.h>
#include <shlobj.h>
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <math.h>
#include "../pipacam_ioctl.h"

#define FW 1632
#define FH 1224
#define BPL 2048
#define VW (FW / 2)
#define VH (FH / 2)

static HANDLE g_dev = INVALID_HANDLE_VALUE;
static HWND g_wnd;
static uint8_t *g_frame;                 /* header + raw */
static uint32_t *g_view;                 /* VW*VH BGRA (display) */
static uint32_t *g_back;                 /* being built */
static CRITICAL_SECTION g_lock;
static volatile LONG g_quit, g_snap;
static int g_mirror = 1, g_ae = 1;
static PIPACAM_CTRL g_ctrl = { 0x09D8, 0x40, 512, 0 };
static float g_wb[3] = { 1.0f, 1.0f, 1.0f };   /* r g b gains (gray world, smoothed) */
static uint8_t g_gamma[1024];
static char g_statusLine[256] = "starting...";
static FILE *g_log;
static DWORD g_lastFrameMs;
static double g_fps;

static void logf_(const char *fmt, ...)
{
   va_list ap;
   SYSTEMTIME t;
   if (!g_log) return;
   GetLocalTime(&t);
   fprintf(g_log, "%02u:%02u:%02u.%03u ", t.wHour, t.wMinute, t.wSecond, t.wMilliseconds);
   va_start(ap, fmt);
   vfprintf(g_log, fmt, ap);
   va_end(ap);
   fputc('\n', g_log);
   fflush(g_log);
}

/* 10-bit sample (x, y) from MIPI RAW10: 4 pixels in 5 bytes, 5th byte holds the 2 low bits of each */
static inline unsigned px10(const uint8_t *raw, int x, int y)
{
   const uint8_t *g = raw + (size_t)y * BPL + (size_t)(x >> 2) * 5;
   int k = x & 3;
   return ((unsigned)g[k] << 2) | ((g[4] >> (2 * k)) & 3u);
}

static void build_gamma(void)
{
   for (int i = 0; i < 1024; i++) {
      double v = i / 1023.0;
      /* sRGB-ish curve */
      double s = v <= 0.0031308 ? 12.92 * v : 1.055 * pow(v, 1.0 / 2.4) - 0.055;
      g_gamma[i] = (uint8_t)(s * 255.0 + 0.5);
   }
}

/* 2x2 GBRG cell -> one RGB pixel.  Row 0: G B, row 1: R G.  Black level 64.
 * Returns the mean green level (0..959) for auto exposure, and channel sums for white balance. */
static double debayer_half(const uint8_t *raw, uint32_t *out, double sum[3])
{
   double gsum = 0;
   float wr = g_wb[0], wg = g_wb[1], wb = g_wb[2];
   sum[0] = sum[1] = sum[2] = 0;
   for (int y = 0; y < VH; y++) {
      /* the sensor image is upside down + mirrored: a vertical flip gives the true image,
       * rotate 180 gives the mirror (selfie) view */
      int oy = VH - 1 - y;
      const uint8_t *r0 = raw + (size_t)(2 * y) * BPL, *r1 = r0 + BPL;
      uint32_t *o = out + (size_t)oy * VW;
      for (int cx = 0; cx < VW / 2; cx++) {          /* a 5-byte group = 4 pixels = 2 cells */
         const uint8_t *a = r0 + cx * 5, *b = r1 + cx * 5;
         for (int h = 0; h < 2; h++) {
            int k0 = 2 * h, k1 = 2 * h + 1;
            int G1 = (((int)a[k0] << 2) | ((a[4] >> (2 * k0)) & 3)) - 64;
            int B  = (((int)a[k1] << 2) | ((a[4] >> (2 * k1)) & 3)) - 64;
            int R  = (((int)b[k0] << 2) | ((b[4] >> (2 * k0)) & 3)) - 64;
            int G2 = (((int)b[k1] << 2) | ((b[4] >> (2 * k1)) & 3)) - 64;
            if (G1 < 0) G1 = 0;
            if (G2 < 0) G2 = 0;
            if (R < 0) R = 0;
            if (B < 0) B = 0;
            int G = (G1 + G2) >> 1;
            sum[0] += R; sum[1] += G; sum[2] += B;
            gsum += G;
            int rr = (int)(R * wr * 1.0667f), gg = (int)(G * wg * 1.0667f), bb = (int)(B * wb * 1.0667f); /* 959 -> 1023 */
            if (rr > 1023) rr = 1023;
            if (gg > 1023) gg = 1023;
            if (bb > 1023) bb = 1023;
            int x = 2 * cx + h;
            int ox = g_mirror ? (VW - 1 - x) : x;
            o[ox] = 0xFF000000u | ((uint32_t)g_gamma[rr] << 16) | ((uint32_t)g_gamma[gg] << 8) | g_gamma[bb];
         }
      }
   }
   return gsum / ((double)VW * VH);
}

static void save_snapshot(const uint8_t *raw)
{
   /* full resolution: bilinear-free "nearest cell" debayer at full size (each output pixel takes its
    * own sample and the missing two colours from its 2x2 cell) - simple and sharp enough */
   char dir[MAX_PATH], path[MAX_PATH * 2];
   SYSTEMTIME t;
   if (SHGetFolderPathA(NULL, CSIDL_MYPICTURES, NULL, 0, dir) != S_OK) strcpy(dir, "C:\\Users\\Public");
   strcat(dir, "\\pipacam");
   CreateDirectoryA(dir, NULL);
   GetLocalTime(&t);
   snprintf(path, sizeof path, "%s\\pipacam_%04u%02u%02u_%02u%02u%02u.bmp", dir, t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
   int stride = FW * 3;
   uint8_t *img = (uint8_t *)malloc((size_t)stride * FH);
   if (!img) return;
   for (int y = 0; y < FH; y++) {
      int cy = y & ~1;
      /* true image = raw flipped vertically; a BMP is stored bottom-up, so file row y = raw line y */
      uint8_t *o = img + (size_t)y * stride;
      for (int x = 0; x < FW; x++) {
         int cx = x & ~1;
         int G1 = (int)px10(raw, cx, cy) - 64, B = (int)px10(raw, cx + 1, cy) - 64;
         int R = (int)px10(raw, cx, cy + 1) - 64, G2 = (int)px10(raw, cx + 1, cy + 1) - 64;
         int self = (int)px10(raw, x, y) - 64;
         int isG = ((x & 1) == (y & 1));
         int r = R, g = isG ? self : (G1 + G2) / 2, b = B;
         if (!isG && (y & 1)) r = self;           /* R site */
         if (!isG && !(y & 1)) b = self;          /* B site */
         int rr = (int)(r * g_wb[0] * 1.0667f), gg = (int)(g * g_wb[1] * 1.0667f), bb = (int)(b * g_wb[2] * 1.0667f);
         rr = rr < 0 ? 0 : rr > 1023 ? 1023 : rr;
         gg = gg < 0 ? 0 : gg > 1023 ? 1023 : gg;
         bb = bb < 0 ? 0 : bb > 1023 ? 1023 : bb;
         o[x * 3 + 0] = g_gamma[bb];
         o[x * 3 + 1] = g_gamma[gg];
         o[x * 3 + 2] = g_gamma[rr];
      }
   }
   BITMAPFILEHEADER fh = { 0 };
   BITMAPINFOHEADER ih = { 0 };
   ih.biSize = sizeof ih; ih.biWidth = FW; ih.biHeight = FH; ih.biPlanes = 1; ih.biBitCount = 24;
   ih.biSizeImage = (DWORD)stride * FH;
   fh.bfType = 0x4D42; fh.bfOffBits = sizeof fh + sizeof ih; fh.bfSize = fh.bfOffBits + ih.biSizeImage;
   FILE *f = fopen(path, "wb");
   if (f) {
      fwrite(&fh, sizeof fh, 1, f); fwrite(&ih, sizeof ih, 1, f);
      fwrite(img, 1, (size_t)stride * FH, f);
      fclose(f);
      logf_("snapshot %s", path);
      snprintf(g_statusLine, sizeof g_statusLine, "saved %s", path);
   }
   /* the raw frame too, for offline work */
   strcpy(path + strlen(path) - 4, ".raw");
   f = fopen(path, "wb");
   if (f) { fwrite(raw, 1, (size_t)BPL * FH, f); fclose(f); }
   free(img);
}

static void auto_exposure(double meanG)
{
   /* target: mean green ~ 18 % of full scale (linear) */
   const double target = 0.18 * 959.0;
   double ratio = target / (meanG < 1.0 ? 1.0 : meanG);
   if (ratio > 0.9 && ratio < 1.1) return;
   if (ratio > 4.0) ratio = 4.0;
   if (ratio < 0.25) ratio = 0.25;
   ratio = pow(ratio, 0.6);                       /* damped */
   /* total gain = exposure_lines * again(1+a/16) * dgain/512; spend exposure first (max 2520 = 30 fps),
    * then analog gain (max 16x), then digital gain */
   double ag = 1.0 + g_ctrl.analog_gain / 16.0, dg = g_ctrl.digital_gain / 512.0;
   double total = g_ctrl.exposure_lines * ag * dg * ratio;
   double exp = total, a = 1.0, d = 1.0;
   if (exp > 2520.0) { a = exp / 2520.0; exp = 2520.0; }
   if (a > 16.0) { d = a / 16.0; a = 16.0; }
   if (d > 8.0) d = 8.0;
   if (exp < 6.0) exp = 6.0;
   PIPACAM_CTRL c;
   c.exposure_lines = (unsigned long)exp;
   c.analog_gain = (unsigned long)((a - 1.0) * 16.0 + 0.5);
   c.digital_gain = (unsigned long)(d * 512.0 + 0.5);
   c.reserved = 0;
   if (c.exposure_lines != g_ctrl.exposure_lines || c.analog_gain != g_ctrl.analog_gain || c.digital_gain != g_ctrl.digital_gain) {
      DWORD br;
      g_ctrl = c;
      DeviceIoControl(g_dev, IOCTL_PIPACAM_SET_CTRL, &c, sizeof c, NULL, 0, &br, NULL);
   }
}

static DWORD WINAPI capture_thread(LPVOID p)
{
   (void)p;
   DWORD br;
   unsigned long seq = 0;
   const DWORD frameBytes = sizeof(PIPACAM_FRAME_HDR) + BPL * FH;
   DWORD t0 = GetTickCount(), n = 0, lastLog = 0, fails = 0;
   if (!DeviceIoControl(g_dev, IOCTL_PIPACAM_START, &g_ctrl, sizeof g_ctrl, NULL, 0, &br, NULL)) {
      DWORD e = GetLastError();
      snprintf(g_statusLine, sizeof g_statusLine, "START failed, error %lu", e);
      logf_("START failed %lu", e);
   } else {
      logf_("START ok");
   }
   while (!g_quit) {
      if (!DeviceIoControl(g_dev, IOCTL_PIPACAM_GET_FRAME, &seq, sizeof seq, g_frame, frameBytes, &br, NULL) ||
          br < frameBytes) {
         DWORD e = GetLastError();
         PIPACAM_STATUS st = { 0 };
         DeviceIoControl(g_dev, IOCTL_PIPACAM_GET_STATUS, NULL, 0, &st, sizeof st, &br, NULL);
         snprintf(g_statusLine, sizeof g_statusLine, "no frame (error %lu) - driver: state %lu %s err %08lX",
                  e, st.state, st.message, st.last_error);
         if (fails++ < 10 || (fails % 50) == 0) logf_("%s", g_statusLine);
         InvalidateRect(g_wnd, NULL, FALSE);
         if (st.state == PIPACAM_STATE_FAILED || st.state == PIPACAM_STATE_IDLE) {
            Sleep(1000);
            if (fails < 4) DeviceIoControl(g_dev, IOCTL_PIPACAM_START, &g_ctrl, sizeof g_ctrl, NULL, 0, &br, NULL);
         }
         continue;
      }
      PIPACAM_FRAME_HDR *h = (PIPACAM_FRAME_HDR *)g_frame;
      const uint8_t *raw = g_frame + sizeof *h;
      seq = h->seq;
      double sum[3];
      double meanG = debayer_half(raw, g_back, sum);
      /* gray world white balance, smoothed */
      if (sum[0] > 1000 && sum[2] > 1000) {
         float tr = (float)(sum[1] / sum[0]), tb = (float)(sum[1] / sum[2]);
         if (tr > 4) tr = 4;
         if (tb > 4) tb = 4;
         g_wb[0] = 0.9f * g_wb[0] + 0.1f * tr;
         g_wb[2] = 0.9f * g_wb[2] + 0.1f * tb;
      }
      if (g_ae) auto_exposure(meanG);
      if (InterlockedExchange(&g_snap, 0)) save_snapshot(raw);
      EnterCriticalSection(&g_lock);
      uint32_t *t = g_view; g_view = g_back; g_back = t;
      LeaveCriticalSection(&g_lock);
      n++;
      DWORD now = GetTickCount();
      if (now - t0 >= 1000) { g_fps = n * 1000.0 / (now - t0); n = 0; t0 = now; }
      snprintf(g_statusLine, sizeof g_statusLine,
               "frame %lu  %.1f fps  exp %lu  again %lu  dgain %lu  mean %.0f  AE %s  mirror %s   [S]nap [M]irror [A]E",
               h->seq, g_fps, h->exposure_lines, h->analog_gain, h->digital_gain, meanG, g_ae ? "on" : "off", g_mirror ? "on" : "off");
      if (now - lastLog > 5000) { lastLog = now; logf_("%s", g_statusLine); }
      g_lastFrameMs = now;
      InvalidateRect(g_wnd, NULL, FALSE);
   }
   DeviceIoControl(g_dev, IOCTL_PIPACAM_STOP, NULL, 0, NULL, 0, &br, NULL);
   return 0;
}

static LRESULT CALLBACK wndproc(HWND w, UINT m, WPARAM wp, LPARAM lp)
{
   switch (m) {
   case WM_PAINT: {
      PAINTSTRUCT ps;
      HDC dc = BeginPaint(w, &ps);
      RECT rc;
      GetClientRect(w, &rc);
      int cw = rc.right, ch = rc.bottom - 28;
      /* fit 4:3 into the client area */
      int dw = cw, dh = cw * VH / VW;
      if (dh > ch) { dh = ch; dw = ch * VW / VH; }
      int dx = (cw - dw) / 2, dy = (ch - dh) / 2;
      BITMAPINFO bi = { 0 };
      bi.bmiHeader.biSize = sizeof bi.bmiHeader;
      bi.bmiHeader.biWidth = VW; bi.bmiHeader.biHeight = -VH;
      bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32;
      HBRUSH bk = (HBRUSH)GetStockObject(BLACK_BRUSH);
      RECT r1 = { 0, 0, cw, dy }, r2 = { 0, dy + dh, cw, rc.bottom }, r3 = { 0, dy, dx, dy + dh }, r4 = { dx + dw, dy, cw, dy + dh };
      FillRect(dc, &r1, bk); FillRect(dc, &r2, bk); FillRect(dc, &r3, bk); FillRect(dc, &r4, bk);
      SetStretchBltMode(dc, HALFTONE);
      EnterCriticalSection(&g_lock);
      StretchDIBits(dc, dx, dy, dw, dh, 0, 0, VW, VH, g_view, &bi, DIB_RGB_COLORS, SRCCOPY);
      LeaveCriticalSection(&g_lock);
      SetBkMode(dc, TRANSPARENT);
      SetTextColor(dc, RGB(255, 255, 255));
      TextOutA(dc, 8, rc.bottom - 24, g_statusLine, (int)strlen(g_statusLine));
      EndPaint(w, &ps);
      return 0;
   }
   case WM_ERASEBKGND:
      return 1;
   case WM_LBUTTONUP:
      InterlockedExchange(&g_snap, 1);
      return 0;
   case WM_KEYDOWN: {
      DWORD br;
      int manual = 0;
      if (wp == 'S' || wp == VK_SPACE) InterlockedExchange(&g_snap, 1);
      else if (wp == 'M') g_mirror = !g_mirror;
      else if (wp == 'A') g_ae = !g_ae;
      else if (wp == VK_ESCAPE) DestroyWindow(w);
      else if (wp == VK_UP)    { g_ctrl.exposure_lines = g_ctrl.exposure_lines * 5 / 4 + 1; manual = 1; }
      else if (wp == VK_DOWN)  { g_ctrl.exposure_lines = g_ctrl.exposure_lines * 4 / 5; manual = 1; }
      else if (wp == VK_RIGHT) { g_ctrl.analog_gain = g_ctrl.analog_gain + 16 > 240 ? 240 : g_ctrl.analog_gain + 16; manual = 1; }
      else if (wp == VK_LEFT)  { g_ctrl.analog_gain = g_ctrl.analog_gain < 16 ? 0 : g_ctrl.analog_gain - 16; manual = 1; }
      if (manual) {
         g_ae = 0;
         DeviceIoControl(g_dev, IOCTL_PIPACAM_SET_CTRL, &g_ctrl, sizeof g_ctrl, NULL, 0, &br, NULL);
      }
      return 0;
   }
   case WM_DESTROY:
      PostQuitMessage(0);
      return 0;
   }
   return DefWindowProcA(w, m, wp, lp);
}

int WINAPI WinMain(HINSTANCE inst, HINSTANCE prev, LPSTR cmd, int show)
{
   (void)prev; (void)cmd;
   CreateDirectoryA("C:\\elish", NULL);
   g_log = fopen("C:\\elish\\pipacam_view.log", "a");
   logf_("=== pipacam_view start");
   InitializeCriticalSection(&g_lock);
   build_gamma();
   g_frame = (uint8_t *)malloc(sizeof(PIPACAM_FRAME_HDR) + BPL * FH);
   g_view = (uint32_t *)calloc((size_t)VW * VH, 4);
   g_back = (uint32_t *)calloc((size_t)VW * VH, 4);
   g_dev = CreateFileA("\\\\.\\PipaCam", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
   if (g_dev == INVALID_HANDLE_VALUE) {
      char m[256];
      snprintf(m, sizeof m, "Cannot open \\\\.\\PipaCam (error %lu).\nIs pipacam.sys loaded (Stage 3 build)?", GetLastError());
      logf_("%s", m);
      MessageBoxA(NULL, m, "pipacam", MB_OK | MB_ICONERROR);
      return 1;
   }
   WNDCLASSA wc = { 0 };
   wc.lpfnWndProc = wndproc; wc.hInstance = inst; wc.lpszClassName = "pipacam";
   wc.hCursor = LoadCursor(NULL, IDC_ARROW);
   RegisterClassA(&wc);
   g_wnd = CreateWindowA("pipacam", "pipa front camera", WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT, 900, 760, NULL, NULL, inst, NULL);
   ShowWindow(g_wnd, show == SW_HIDE ? SW_SHOW : show);
   HANDLE th = CreateThread(NULL, 0, capture_thread, NULL, 0, NULL);
   MSG msg;
   while (GetMessageA(&msg, NULL, 0, 0) > 0) { TranslateMessage(&msg); DispatchMessageA(&msg); }
   InterlockedExchange(&g_quit, 1);
   WaitForSingleObject(th, 2000);
   CloseHandle(g_dev);
   logf_("=== pipacam_view end");
   if (g_log) fclose(g_log);
   return 0;
}
