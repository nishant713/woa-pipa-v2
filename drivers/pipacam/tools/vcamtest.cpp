/*
 * vcamtest.exe - open "pipa front camera" the way apps do (Media Foundation, through the Frame Server)
 * and record every step's result.  Claude, 14 Dec 2026.
 * Output: C:\elish\vcamtest.txt (+ C:\elish\vcamtest_frame.bmp if a frame arrives).  No admin needed.
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mferror.h>
#include <stdio.h>
#include <stdint.h>

static FILE *o;
#define P(...) do { fprintf(o, __VA_ARGS__); fputc('\n', o); fflush(o); } while (0)

static void save_bmp(const char *fn, const BYTE *p, LONG pitch, UINT w, UINT h, bool rgb32)
{
   FILE *f = fopen(fn, "wb");
   if (!f) return;
   int stride = w * 3;
   BITMAPFILEHEADER fh = { 0 };
   BITMAPINFOHEADER ih = { 0 };
   ih.biSize = sizeof ih; ih.biWidth = w; ih.biHeight = -(LONG)h; ih.biPlanes = 1; ih.biBitCount = 24;
   ih.biSizeImage = stride * h;
   fh.bfType = 0x4D42; fh.bfOffBits = sizeof fh + sizeof ih; fh.bfSize = fh.bfOffBits + ih.biSizeImage;
   fwrite(&fh, sizeof fh, 1, f); fwrite(&ih, sizeof ih, 1, f);
   BYTE *row = (BYTE *)malloc(stride);
   for (UINT y = 0; y < h; y++) {
      for (UINT x = 0; x < w; x++) {
         int r, g, b;
         if (rgb32) {
            const BYTE *q = p + (size_t)y * pitch + x * 4;
            b = q[0]; g = q[1]; r = q[2];
         } else {
            int Y = p[(size_t)y * pitch + x] - 16;
            const BYTE *uv = p + (size_t)pitch * h + (size_t)(y / 2) * pitch + (x & ~1u);
            int U = uv[0] - 128, V = uv[1] - 128;
            r = (298 * Y + 409 * V + 128) >> 8;
            g = (298 * Y - 100 * U - 208 * V + 128) >> 8;
            b = (298 * Y + 516 * U + 128) >> 8;
         }
         row[x * 3 + 0] = (BYTE)(b < 0 ? 0 : b > 255 ? 255 : b);
         row[x * 3 + 1] = (BYTE)(g < 0 ? 0 : g > 255 ? 255 : g);
         row[x * 3 + 2] = (BYTE)(r < 0 ? 0 : r > 255 ? 255 : r);
      }
      fwrite(row, 1, stride, f);
   }
   free(row);
   fclose(f);
}

int WINAPI WinMain(HINSTANCE, HINSTANCE, LPSTR, int)
{
   CreateDirectoryA("C:\\elish", NULL);
   o = fopen("C:\\elish\\vcamtest.txt", "a");
   if (!o) return 1;
   SYSTEMTIME t; GetLocalTime(&t);
   P("== vcamtest %04u-%02u-%02u %02u:%02u:%02u", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
   CoInitializeEx(NULL, COINIT_MULTITHREADED);
   HRESULT hr = MFStartup(MF_VERSION, MFSTARTUP_FULL);
   P("MFStartup 0x%08lx", hr);

   IMFAttributes *ea = NULL;
   MFCreateAttributes(&ea, 1);
   ea->SetGUID(MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE, MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_GUID);
   IMFActivate **devs = NULL;
   UINT32 n = 0;
   hr = MFEnumDeviceSources(ea, &devs, &n);
   P("MFEnumDeviceSources 0x%08lx, %u camera(s)", hr, n);
   int pick = -1;
   for (UINT32 i = 0; i < n; i++) {
      WCHAR *name = NULL, *link = NULL;
      UINT32 l;
      devs[i]->GetAllocatedString(MF_DEVSOURCE_ATTRIBUTE_FRIENDLY_NAME, &name, &l);
      devs[i]->GetAllocatedString(MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_SYMBOLIC_LINK, &link, &l);
      P("  [%u] %ls  link %ls", i, name ? name : L"?", link ? link : L"?");
      if (name && wcsstr(name, L"pipa") && pick < 0) pick = (int)i;
      CoTaskMemFree(name);
      CoTaskMemFree(link);
   }
   if (pick < 0) { P("no 'pipa' camera found"); goto out; }
   {
      IMFMediaSource *src = NULL;
      hr = devs[pick]->ActivateObject(IID_PPV_ARGS(&src));
      P("ActivateObject 0x%08lx", hr);
      if (FAILED(hr)) goto out;
      IMFPresentationDescriptor *pd = NULL;
      hr = src->CreatePresentationDescriptor(&pd);
      P("CreatePresentationDescriptor 0x%08lx", hr);
      if (SUCCEEDED(hr)) {
         DWORD sc = 0;
         pd->GetStreamDescriptorCount(&sc);
         for (DWORD s = 0; s < sc; s++) {
            BOOL sel; IMFStreamDescriptor *sd = NULL; IMFMediaTypeHandler *th = NULL; DWORD tc = 0;
            pd->GetStreamDescriptorByIndex(s, &sel, &sd);
            if (sd && SUCCEEDED(sd->GetMediaTypeHandler(&th))) {
               th->GetMediaTypeCount(&tc);
               for (DWORD k = 0; k < tc; k++) {
                  IMFMediaType *mt = NULL; GUID sub; UINT32 w = 0, h = 0, fn = 0, fd = 0;
                  th->GetMediaTypeByIndex(k, &mt);
                  mt->GetGUID(MF_MT_SUBTYPE, &sub);
                  MFGetAttributeSize(mt, MF_MT_FRAME_SIZE, &w, &h);
                  MFGetAttributeRatio(mt, MF_MT_FRAME_RATE, &fn, &fd);
                  P("  stream %lu type %lu: %c%c%c%c %ux%u %u/%u fps", s, k, (char)sub.Data1, (char)(sub.Data1 >> 8),
                    (char)(sub.Data1 >> 16), (char)(sub.Data1 >> 24), w, h, fn, fd);
                  mt->Release();
               }
               th->Release();
            }
            if (sd) sd->Release();
         }
         pd->Release();
      }
      IMFSourceReader *rd = NULL;
      hr = MFCreateSourceReaderFromMediaSource(src, NULL, &rd);
      P("MFCreateSourceReaderFromMediaSource 0x%08lx", hr);
      if (FAILED(hr)) { src->Shutdown(); src->Release(); goto out; }
      /* every offered type: select it, read 20 frames, report the rate; save frame 15 of each NV12 type */
      for (DWORD ti = 0; ti < 6; ti++) {
         IMFMediaType *nt = NULL;
         hr = rd->GetNativeMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM, ti, &nt);
         if (FAILED(hr)) break;
         hr = rd->SetCurrentMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM, NULL, nt);
         nt->Release();
         IMFMediaType *cur = NULL;
         UINT32 w = 0, h = 0; GUID sub = GUID_NULL;
         rd->GetCurrentMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM, &cur);
         if (cur) { MFGetAttributeSize(cur, MF_MT_FRAME_SIZE, &w, &h); cur->GetGUID(MF_MT_SUBTYPE, &sub); cur->Release(); }
         bool rgb = sub == MFVideoFormat_RGB32;
         P("type %lu: SetCurrentMediaType 0x%08lx -> %ux%u %s", ti, hr, w, h, rgb ? "RGB32" : sub == MFVideoFormat_NV12 ? "NV12" : "?");
         DWORD t0 = GetTickCount(), t1 = 0;
         int got = 0;
         for (int i = 0; i < 40 && got < 20 && GetTickCount() - t0 < 10000; i++) {
            DWORD si = 0, fl = 0; LONGLONG ts = 0; IMFSample *smp = NULL;
            hr = rd->ReadSample(MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0, &si, &fl, &ts, &smp);
            if (FAILED(hr)) { P("  ReadSample 0x%08lx", hr); break; }
            if (!smp) continue;
            if (++got == 5) t1 = GetTickCount();
            if (got == 15 && !rgb) {
               IMFMediaBuffer *b = NULL;
               if (SUCCEEDED(smp->ConvertToContiguousBuffer(&b))) {
                  BYTE *p = NULL; DWORD len = 0;
                  if (SUCCEEDED(b->Lock(&p, NULL, &len))) {
                     char fn[96];
                     snprintf(fn, sizeof fn, "C:\\elish\\vcamtest_%ux%u.bmp", w, h);
                     save_bmp(fn, p, w, w, h, false);
                     P("  saved %s (%lu bytes)", fn, len);
                     b->Unlock();
                  }
                  b->Release();
               }
            }
            smp->Release();
         }
         DWORD t2 = GetTickCount();
         P("  %d frames, %.1f fps (frames 5..%d)", got, (got > 5 && t2 > t1) ? (got - 5) * 1000.0 / (t2 - t1) : 0.0, got);
      }
      rd->Release();
      src->Shutdown();
      src->Release();
   }
out:
   for (UINT32 i = 0; i < n; i++) devs[i]->Release();
   CoTaskMemFree(devs);
   MFShutdown();
   fclose(o);
   MessageBoxA(NULL, "Done - C:\\elish\\vcamtest.txt", "vcamtest", MB_OK);
   return 0;
}
