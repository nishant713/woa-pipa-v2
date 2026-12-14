/* pipa: what does a D3D11 app (Chromium/ANGLE) see on the Adreno UMD?
 * Prints feature level, CheckFormatSupport/2 for the formats ANGLE + Skia need, the feature-support
 * blocks ANGLE reads, and tries the texture kinds Chromium creates for shared images.
 * Run with ELISH_UMD=1 so the UMD gate lets this process in. Output: stdout (redirect to a file). */
#define COBJMACROS
#define INITGUID
#include <windows.h>
#include <stdio.h>
#include <d3d11.h>
#include <d3d11_1.h>
#include <dxgi1_2.h>

static const struct { DXGI_FORMAT f; const char *n; } fmts[] = {
   { DXGI_FORMAT_B8G8R8A8_UNORM, "B8G8R8A8_UNORM" }, { DXGI_FORMAT_R8G8B8A8_UNORM, "R8G8B8A8_UNORM" },
   { DXGI_FORMAT_B8G8R8X8_UNORM, "B8G8R8X8_UNORM" }, { DXGI_FORMAT_R8_UNORM, "R8_UNORM" },
   { DXGI_FORMAT_R8G8_UNORM, "R8G8_UNORM" }, { DXGI_FORMAT_A8_UNORM, "A8_UNORM" },
   { DXGI_FORMAT_R16G16B16A16_FLOAT, "R16G16B16A16_FLOAT" }, { DXGI_FORMAT_R10G10B10A2_UNORM, "R10G10B10A2_UNORM" },
   { DXGI_FORMAT_D24_UNORM_S8_UINT, "D24_UNORM_S8_UINT" }, { DXGI_FORMAT_D32_FLOAT, "D32_FLOAT" },
   { DXGI_FORMAT_R24G8_TYPELESS, "R24G8_TYPELESS" }, { DXGI_FORMAT_NV12, "NV12" },
   { DXGI_FORMAT_R8G8B8A8_UNORM_SRGB, "R8G8B8A8_UNORM_SRGB" }, { DXGI_FORMAT_B5G6R5_UNORM, "B5G6R5_UNORM" },
   { DXGI_FORMAT_R16_UNORM, "R16_UNORM" }, { DXGI_FORMAT_R32_FLOAT, "R32_FLOAT" },
};

static void tex(ID3D11Device *dev, const char *what, DXGI_FORMAT f, UINT bind, UINT misc, UINT ms)
{
   D3D11_TEXTURE2D_DESC td = { 256, 256, 1, 1, f, { ms, 0 }, D3D11_USAGE_DEFAULT, bind, 0, misc };
   ID3D11Texture2D *t = NULL;
   HRESULT hr = ID3D11Device_CreateTexture2D(dev, &td, NULL, &t);
   printf("  tex %-34s fmt %3u bind 0x%03x misc 0x%04x ms %u -> 0x%08lx", what, f, bind, misc, ms, hr);
   if (SUCCEEDED(hr) && (bind & D3D11_BIND_RENDER_TARGET)) {
      ID3D11RenderTargetView *v = NULL;
      HRESULT h2 = ID3D11Device_CreateRenderTargetView(dev, (ID3D11Resource *)t, NULL, &v);
      printf("  rtv 0x%08lx", h2);
      if (v) ID3D11RenderTargetView_Release(v);
   }
   if (SUCCEEDED(hr) && (misc & (D3D11_RESOURCE_MISC_SHARED | D3D11_RESOURCE_MISC_SHARED_NTHANDLE))) {
      IDXGIResource1 *r = NULL; HANDLE h = NULL;
      if (SUCCEEDED(ID3D11Texture2D_QueryInterface(t, &IID_IDXGIResource1, (void **)&r))) {
         HRESULT h3 = (misc & D3D11_RESOURCE_MISC_SHARED_NTHANDLE)
            ? IDXGIResource1_CreateSharedHandle(r, NULL, DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE, NULL, &h)
            : IDXGIResource1_GetSharedHandle(r, &h);
         printf("  sharedhandle 0x%08lx %p", h3, h);
         if (h && (misc & D3D11_RESOURCE_MISC_SHARED_NTHANDLE)) CloseHandle(h);
         IDXGIResource1_Release(r);
      }
   }
   printf("\n");
   if (t) ID3D11Texture2D_Release(t);
}

int main(void)
{
   /* works by double-click too: opt in to the UMD gate ourselves and write the result file ourselves */
   SetEnvironmentVariableA("ELISH_UMD", "1");
   SetEnvironmentVariableA("ELISH_TRACE", "1");   /* UMD share: lines -> C:\\elish\\umdgate.log */
   CreateDirectoryA("C:\\elish", NULL);
   if (!freopen("C:\\elish\\d3d11caps.txt", "w", stdout)) return 2;
   setvbuf(stdout, NULL, _IONBF, 0);
   { SYSTEMTIME st; GetLocalTime(&st); printf("d3d11caps %04u-%02u-%02u %02u:%02u:%02u\n", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond); }
   IDXGIFactory1 *fac = NULL;
   HRESULT hr = CreateDXGIFactory1(&IID_IDXGIFactory1, (void **)&fac);
   if (FAILED(hr)) { printf("FAIL CreateDXGIFactory1 0x%08lx\n", hr); return 1; }
   IDXGIAdapter1 *ad = NULL, *pick = NULL;
   for (UINT i = 0; IDXGIFactory1_EnumAdapters1(fac, i, &ad) == S_OK; i++) {
      DXGI_ADAPTER_DESC1 d; IDXGIAdapter1_GetDesc1(ad, &d);
      printf("adapter %u: %ls vendor 0x%04x device 0x%04x flags 0x%x vram %llu shared %llu\n", i, d.Description,
             d.VendorId, d.DeviceId, d.Flags, (unsigned long long)d.DedicatedVideoMemory, (unsigned long long)d.SharedSystemMemory);
      if (!pick && wcsstr(d.Description, L"Adreno")) { pick = ad; continue; }
      IDXGIAdapter1_Release(ad);
   }
   if (!pick) { printf("FAIL: no Adreno adapter\n"); return 1; }

   /* same order Chromium/ANGLE asks for */
   D3D_FEATURE_LEVEL fls[] = { D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1,
                               D3D_FEATURE_LEVEL_10_0, D3D_FEATURE_LEVEL_9_3 };
   for (int pass = 0; pass < 2; pass++) {
      UINT flags = pass ? D3D11_CREATE_DEVICE_BGRA_SUPPORT : 0;
      D3D_FEATURE_LEVEL got = 0; ID3D11Device *dev = NULL; ID3D11DeviceContext *ctx = NULL;
      hr = D3D11CreateDevice((IDXGIAdapter *)pick, D3D_DRIVER_TYPE_UNKNOWN, NULL, flags, fls, 5,
                             D3D11_SDK_VERSION, &dev, &got, &ctx);
      printf("\n== D3D11CreateDevice flags 0x%x = 0x%08lx, feature level 0x%x\n", flags, hr, got);
      if (FAILED(hr)) continue;
      if (pass == 1) {
         for (unsigned i = 0; i < sizeof fmts / sizeof fmts[0]; i++) {
            UINT s = 0; HRESULT h1 = ID3D11Device_CheckFormatSupport(dev, fmts[i].f, &s);
            D3D11_FEATURE_DATA_FORMAT_SUPPORT2 s2 = { fmts[i].f, 0 };
            HRESULT h2 = ID3D11Device_CheckFeatureSupport(dev, D3D11_FEATURE_FORMAT_SUPPORT2, &s2, sizeof s2);
            printf("fmt %-22s CheckFormatSupport 0x%08lx caps 0x%08x | support2 0x%08lx 0x%08x |%s%s%s%s%s%s%s%s\n",
                   fmts[i].n, h1, s, h2, s2.OutFormatSupport2,
                   (s & D3D11_FORMAT_SUPPORT_TEXTURE2D) ? " TEX2D" : "",
                   (s & D3D11_FORMAT_SUPPORT_RENDER_TARGET) ? " RT" : "",
                   (s & D3D11_FORMAT_SUPPORT_BLENDABLE) ? " BLEND" : "",
                   (s & D3D11_FORMAT_SUPPORT_SHADER_SAMPLE) ? " SAMPLE" : "",
                   (s & D3D11_FORMAT_SUPPORT_MIP) ? " MIP" : "",
                   (s & D3D11_FORMAT_SUPPORT_DEPTH_STENCIL) ? " DS" : "",
                   (s & D3D11_FORMAT_SUPPORT_DISPLAY) ? " DISPLAY" : "",
                   (s & D3D11_FORMAT_SUPPORT_SHADER_LOAD) ? " LOAD" : "");
         }
         D3D11_FEATURE_DATA_THREADING th = { 0 };
         hr = ID3D11Device_CheckFeatureSupport(dev, D3D11_FEATURE_THREADING, &th, sizeof th);
         printf("THREADING 0x%08lx concurrent %d cmdlists %d\n", hr, th.DriverConcurrentCreates, th.DriverCommandLists);
         D3D11_FEATURE_DATA_D3D11_OPTIONS o = { 0 };
         hr = ID3D11Device_CheckFeatureSupport(dev, D3D11_FEATURE_D3D11_OPTIONS, &o, sizeof o);
         printf("OPTIONS 0x%08lx discard %d copyWithOverlap %d mapNoOverwriteDyn(cb/srv) %d/%d constBufOffset %d logicOp %d\n",
                hr, o.DiscardAPIsSeenByDriver, o.CopyWithOverlap, o.MapNoOverwriteOnDynamicConstantBuffer,
                o.MapNoOverwriteOnDynamicBufferSRV, o.ConstantBufferOffsetting, o.OutputMergerLogicOp);
         D3D11_FEATURE_DATA_D3D10_X_HARDWARE_OPTIONS hw = { 0 };
         hr = ID3D11Device_CheckFeatureSupport(dev, D3D11_FEATURE_D3D10_X_HARDWARE_OPTIONS, &hw, sizeof hw);
         printf("D3D10_X_HW 0x%08lx cs4x %d\n", hr, hw.ComputeShaders_Plus_RawAndStructuredBuffers_Via_Shader_4_x);
         UINT q = 0;
         hr = ID3D11Device_CheckMultisampleQualityLevels(dev, DXGI_FORMAT_B8G8R8A8_UNORM, 4, &q);
         printf("MSAA4 BGRA 0x%08lx levels %u\n", hr, q);
      }
      printf("-- textures (Chromium shared-image kinds)\n");
      UINT rs = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
      tex(dev, "BGRA rt|srv", DXGI_FORMAT_B8G8R8A8_UNORM, rs, 0, 1);
      tex(dev, "RGBA rt|srv", DXGI_FORMAT_R8G8B8A8_UNORM, rs, 0, 1);
      tex(dev, "BGRA rt|srv SHARED", DXGI_FORMAT_B8G8R8A8_UNORM, rs, D3D11_RESOURCE_MISC_SHARED, 1);
      tex(dev, "BGRA rt|srv KEYEDMUTEX", DXGI_FORMAT_B8G8R8A8_UNORM, rs, D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX, 1);
      tex(dev, "BGRA rt|srv NTHANDLE|KEYEDMUTEX", DXGI_FORMAT_B8G8R8A8_UNORM, rs,
          D3D11_RESOURCE_MISC_SHARED_NTHANDLE | D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX, 1);
      tex(dev, "BGRA rt|srv NTHANDLE|SHARED", DXGI_FORMAT_B8G8R8A8_UNORM, rs,
          D3D11_RESOURCE_MISC_SHARED_NTHANDLE | D3D11_RESOURCE_MISC_SHARED, 1);
      tex(dev, "RGBA rt|srv|uav", DXGI_FORMAT_R8G8B8A8_UNORM, rs | D3D11_BIND_UNORDERED_ACCESS, 0, 1);
      tex(dev, "BGRA rt ms4", DXGI_FORMAT_B8G8R8A8_UNORM, D3D11_BIND_RENDER_TARGET, 0, 4);
      tex(dev, "D24S8 ds", DXGI_FORMAT_D24_UNORM_S8_UINT, D3D11_BIND_DEPTH_STENCIL, 0, 1);
      tex(dev, "R24G8_TYPELESS ds|srv", DXGI_FORMAT_R24G8_TYPELESS, D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE, 0, 1);
      tex(dev, "NV12 srv", DXGI_FORMAT_NV12, D3D11_BIND_SHADER_RESOURCE, 0, 1);
      ID3D11DeviceContext_Release(ctx); ID3D11Device_Release(dev);
   }
   printf("\nRESULT: DONE\n");
   fflush(stdout);
   MessageBoxA(NULL, "Done - result in C:\\elish\\d3d11caps.txt", "d3d11caps", MB_OK);
   return 0;
}
