// dstest: opens every camera the way Firefox does (DirectShow). Prints the formats, runs a YUY2 graph at 640x480 and 1280x720 for 3 s each, prints
// frame counts and brightness. Saves nothing.
#include <windows.h>
#include <dshow.h>
#include <qedit.h>
#include <stdio.h>
#include <string.h>
#include <initializer_list>
static const GUID clsid_grab = {0xC1F400A0, 0x3F08, 0x11d3, {0x9F, 0x0B, 0x00, 0x60, 0x08, 0x03, 0x9E, 0x37}}, clsid_null = {0xC1F400A4, 0x3F08, 0x11d3, {0x9F, 0x0B, 0x00, 0x60, 0x08, 0x03, 0x9E, 0x37}};
static const GUID iid_grab = {0x6B652FFF, 0x11FE, 0x4fce, {0x92, 0xAD, 0x02, 0x66, 0xB5, 0xD7, 0xC7, 0x8F}}, iid_cb = {0x0579154A, 0x2B53, 0x4994, {0xB0, 0xD0, 0xE7, 0x73, 0x14, 0x8E, 0xFF, 0x85}};
struct CB : ISampleGrabberCB { int n = 0; double last = 0, change = 0; long len = 0;
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID i, void **p) override { if (i == IID_IUnknown || i == iid_cb) { *p = this; return S_OK; } *p = 0; return E_NOINTERFACE; }
    ULONG STDMETHODCALLTYPE AddRef() override { return 2; } ULONG STDMETHODCALLTYPE Release() override { return 1; }
    HRESULT STDMETHODCALLTYPE SampleCB(double, IMediaSample *) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE BufferCB(double, BYTE *b, long l) override { double s = 0; long k = 0; for (long i = 0; i < l; i += 202, k++) s += b[i & ~1L]; s /= k; change += s > last ? s - last : last - s; last = s; len = l; n++; return S_OK; } };
int main(int ac, char **av)
{
    bool clock = ac > 1; // any argument: with the graph's clock (Firefox: its own sink takes pictures at once, without waiting for their time)
    CoInitializeEx(0, COINIT_MULTITHREADED); ICreateDevEnum *e; IEnumMoniker *m = 0; IMoniker *k;
    CoCreateInstance(CLSID_SystemDeviceEnum, 0, CLSCTX_INPROC, IID_PPV_ARGS(&e)); HRESULT h = e->CreateClassEnumerator(CLSID_VideoInputDeviceCategory, &m, 0); if (h != S_OK) { printf("no cameras %08lx\n", h); return 1; }
    while (m->Next(1, &k, 0) == S_OK) {
        IPropertyBag *b; VARIANT v; VariantInit(&v); k->BindToStorage(0, 0, IID_PPV_ARGS(&b)); b->Read(L"FriendlyName", &v, 0); printf("== %ls\n", v.bstrVal);
        for (int want : {640, 1280}) {
            IBaseFilter *f = 0, *g = 0, *z = 0; h = k->BindToObject(0, 0, IID_PPV_ARGS(&f)); if (FAILED(h)) { printf("  open %08lx\n", h); break; }
            IGraphBuilder *gr; ICaptureGraphBuilder2 *c; CoCreateInstance(CLSID_FilterGraph, 0, CLSCTX_INPROC, IID_PPV_ARGS(&gr)); CoCreateInstance(CLSID_CaptureGraphBuilder2, 0, CLSCTX_INPROC, IID_PPV_ARGS(&c)); c->SetFiltergraph(gr); gr->AddFilter(f, L"cam");
            IAMStreamConfig *sc = 0; h = c->FindInterface(&PIN_CATEGORY_CAPTURE, 0, f, IID_IAMStreamConfig, (void **)&sc); if (!sc) { printf("  no stream config %08lx\n", h); break; }
            int n = 0, sz = 0; sc->GetNumberOfCapabilities(&n, &sz); AM_MEDIA_TYPE *use = 0;
            for (int i = 0; i < n; i++) { AM_MEDIA_TYPE *t = 0; VIDEO_STREAM_CONFIG_CAPS caps; if (sc->GetStreamCaps(i, &t, (BYTE *)&caps) != S_OK) continue; VIDEOINFOHEADER *vi = (VIDEOINFOHEADER *)t->pbFormat;
                if (want == 640) printf("  %d: %.4s %ldx%ld %s\n", i, (char *)&t->subtype.Data1, vi->bmiHeader.biWidth, vi->bmiHeader.biHeight, t->formattype == FORMAT_VideoInfo ? "v1" : "other"); if (t->subtype == MEDIASUBTYPE_YUY2 && vi->bmiHeader.biWidth == want && (want == 640 || vi->bmiHeader.biHeight == 720)) use = t; }
            if (!use) { printf("  no YUY2 %d\n", want); continue; }
            h = sc->SetFormat(use); printf("  %d: set %08lx", want, h); h = CoCreateInstance(clsid_grab, 0, CLSCTX_INPROC, IID_PPV_ARGS(&g)); if (FAILED(h)) { printf(" no grabber %08lx\n", h); continue; } CoCreateInstance(clsid_null, 0, CLSCTX_INPROC, IID_PPV_ARGS(&z)); gr->AddFilter(g, L"g"); gr->AddFilter(z, L"z");
            ISampleGrabber *sg; g->QueryInterface(iid_grab, (void **)&sg); CB cb; sg->SetMediaType(use); sg->SetCallback(&cb, 1); h = c->RenderStream(&PIN_CATEGORY_CAPTURE, &MEDIATYPE_Video, f, g, z); printf(", connect %08lx", h);
            if (!clock) { IMediaFilter *mf; gr->QueryInterface(IID_PPV_ARGS(&mf)); mf->SetSyncSource(0); } IMediaControl *mc; gr->QueryInterface(IID_PPV_ARGS(&mc)); h = mc->Run(); Sleep(3500); printf(", run %08lx, %d frames of %ld bytes, brightness %.1f, change per frame %.3f\n", h, cb.n, cb.len, cb.last, cb.n ? cb.change / cb.n : 0); mc->Stop(); sg->SetCallback(0, 1);
            gr->RemoveFilter(z); gr->RemoveFilter(g); gr->RemoveFilter(f); f->Release(); sc->Release(); c->Release(); gr->Release(); Sleep(700);
        }
    }
    printf("done\n"); fflush(stdout); ExitProcess(0);
}
