// camtest NAME SECONDS [WIDTH]: opens the camera by name with the Media Foundation reader, prints formats, frame rate, brightness and sharpness
// numbers. Saves nothing.
#include <windows.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mferror.h>
#include <stdio.h>
#include <stdlib.h>
int wmain(int c, wchar_t **v)
{
    IMFAttributes *a = 0; IMFActivate **d = 0; UINT32 n = 0; IMFMediaSource *s = 0; IMFSourceReader *r = 0;
    CoInitializeEx(0, 0); MFStartup(MF_VERSION);
    MFCreateAttributes(&a, 1); a->SetGUID(MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE, MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_GUID);
    HRESULT h = MFEnumDeviceSources(a, &d, &n); printf("cameras %u (%08lx)\n", n, h);
    for (UINT32 i = 0; i < n; i++) { WCHAR *t; UINT32 l; d[i]->GetAllocatedString(MF_DEVSOURCE_ATTRIBUTE_FRIENDLY_NAME, &t, &l); printf("  %ls\n", t); if (!wcscmp(t, v[1]) && !s) { h = d[i]->ActivateObject(IID_PPV_ARGS(&s)); printf("  opened %08lx\n", h); } }
    if (!s) return 1;
    h = MFCreateSourceReaderFromMediaSource(s, 0, &r); printf("reader %08lx\n", h); if (FAILED(h)) return 2;
    UINT32 want = c > 3 ? _wtoi(v[3]) : 1920;
    for (DWORD i = 0; i < 8; i++) { IMFMediaType *t; if (FAILED(r->GetNativeMediaType(0, i, &t))) break; UINT64 z = 0, f = 0; GUID g; t->GetUINT64(MF_MT_FRAME_SIZE, &z); t->GetUINT64(MF_MT_FRAME_RATE, &f); t->GetGUID(MF_MT_SUBTYPE, &g);
        printf("  type %lu: %.4s %ux%u %u/%u\n", i, (char *)&g.Data1, (UINT32)(z >> 32), (UINT32)z, (UINT32)(f >> 32), (UINT32)f); if ((UINT32)(z >> 32) == want) printf("  set %08lx\n", r->SetCurrentMediaType(0, 0, t)); }
    UINT32 W = want, H = want * 9 / 16; LARGE_INTEGER q, t0, t1; QueryPerformanceFrequency(&q); QueryPerformanceCounter(&t0); double first = 0, secs = _wtoi(v[2]), last = 0, worst = 0; int frames = 0;
    for (;;) {
        DWORD st, fl; LONGLONG ts; IMFSample *m = 0; h = r->ReadSample(0, 0, &st, &fl, &ts, &m); QueryPerformanceCounter(&t1); double now = double(t1.QuadPart - t0.QuadPart) / q.QuadPart;
        if (FAILED(h) || (fl & 3)) { printf("read %08lx flags %lx at %.2f s\n", h, fl, now); break; }
        if (m) {
            if (!frames) first = now; else if (now - last > worst) worst = now - last; last = now;
            if (++frames % 30 == 1) { IMFMediaBuffer *b; BYTE *p; DWORD l = 0; m->ConvertToContiguousBuffer(&b); b->Lock(&p, 0, &l);
                if (l >= W * H * 3 / 2) { double y = 0, e = 0, u = 0, w = 0; for (UINT32 j = 8; j < H - 8; j += 4) for (UINT32 i = 8; i < W - 8; i += 4) { y += p[j * W + i]; e += abs(p[j * W + i] - p[j * W + i + 1]); }
                    for (UINT32 j = 0; j < H / 2; j += 4) for (UINT32 i = 0; i < W; i += 8) { u += p[W * H + j * W + i]; w += p[W * H + j * W + i + 1]; }
                    double k = double((H - 16 + 3) / 4) * ((W - 16 + 3) / 4), k2 = double((H / 2 + 3) / 4) * ((W + 7) / 8); printf("  frame %d at %.2f s: brightness %.1f, edges %.2f, U %.1f V %.1f\n", frames, now, y / k, e / k, u / k2, w / k2); } else printf("  frame %d: %lu bytes\n", frames, l);
                b->Unlock(); b->Release(); }
            m->Release();
        }
        if (now > secs + (frames ? first : 8)) break;
    }
    printf("%d frames, first after %.2f s, then %.1f per second, longest gap %.0f ms\n", frames, first, frames > 1 ? (frames - 1) / (last - first) : 0, worst * 1000);
    r->Release(); s->Shutdown(); return 0;
}
