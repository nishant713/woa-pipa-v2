// d3dprobe: D3D11 check (32/64-bit). Hardware device, triangle, pixel readback, flip-model presents.
#define COBJMACROS
#define INITGUID
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_4.h>
#include <d3dcompiler.h>
#include <stdio.h>
static LRESULT CALLBACK wp(HWND h, UINT m, WPARAM w, LPARAM l) { return DefWindowProcW(h, m, w, l); }
static void who(const char *n) { HMODULE m = GetModuleHandleA(n); char p[MAX_PATH]; if (m && GetModuleFileNameA(m, p, MAX_PATH)) printf("  loaded %s\n", p); }
#define CK(x) do { HRESULT hr_ = (x); if (FAILED(hr_)) { printf("FAIL line %d hr %08lX\n", __LINE__, (unsigned long)hr_); return 1; } } while (0)
int main(void)
{
    setvbuf(stdout, 0, _IONBF, 0); printf("d3dprobe %d-bit\n", (int)sizeof(void *) * 8);
    WNDCLASSW wc = { 0, wp, 0, 0, GetModuleHandleW(0), 0, 0, 0, 0, L"d3dprobe" }; RegisterClassW(&wc);
    HWND h = CreateWindowExW(WS_EX_TOPMOST, L"d3dprobe", L"d3dprobe", WS_POPUP | WS_VISIBLE, 950, 100, 800, 600, 0, 0, wc.hInstance, 0);
    DXGI_SWAP_CHAIN_DESC sd = {{ 800, 600, {0, 1}, DXGI_FORMAT_R8G8B8A8_UNORM }, {1, 0}, DXGI_USAGE_RENDER_TARGET_OUTPUT, 3, h, TRUE, DXGI_SWAP_EFFECT_FLIP_DISCARD, 0 };
    D3D_FEATURE_LEVEL fl; ID3D11Device *d; ID3D11DeviceContext *c; IDXGISwapChain *s;
    CK(D3D11CreateDeviceAndSwapChain(0, D3D_DRIVER_TYPE_HARDWARE, 0, 0, 0, 0, D3D11_SDK_VERSION, &sd, &s, &d, &fl, &c));
    IDXGIDevice *gd; IDXGIAdapter *ga; DXGI_ADAPTER_DESC ad; CK(ID3D11Device_QueryInterface(d, &IID_IDXGIDevice, (void **)&gd)); CK(IDXGIDevice_GetAdapter(gd, &ga)); CK(IDXGIAdapter_GetDesc(ga, &ad));
    printf("adapter %ls vendor %04X feature level %X\n", ad.Description, ad.VendorId, fl);
    who("adreno740_d3d11umd_x86.dll"); who("adreno740_d3d11umd_a64.dll"); who("adreno740_d3d11umd_x64.dll"); who("vulkan_freedreno_x86.dll"); who("d3d10warp.dll");
    static const char hl[] = "float4 v(uint i:SV_VertexID):SV_Position{float2 p[3]={float2(0,.8),float2(.8,-.6),float2(-.8,-.6)};return float4(p[i],0,1);} float4 f():SV_Target{return float4(1,.5,0,1);}";
    ID3DBlob *vb, *pb; ID3D11VertexShader *vs; ID3D11PixelShader *ps;
    CK(D3DCompile(hl, sizeof(hl) - 1, 0, 0, 0, "v", "vs_5_0", 0, 0, &vb, 0)); CK(D3DCompile(hl, sizeof(hl) - 1, 0, 0, 0, "f", "ps_5_0", 0, 0, &pb, 0));
    CK(ID3D11Device_CreateVertexShader(d, ID3D10Blob_GetBufferPointer(vb), ID3D10Blob_GetBufferSize(vb), 0, &vs)); CK(ID3D11Device_CreatePixelShader(d, ID3D10Blob_GetBufferPointer(pb), ID3D10Blob_GetBufferSize(pb), 0, &ps));
    ID3D11Texture2D *bb, *st; ID3D11RenderTargetView *rt; CK(IDXGISwapChain_GetBuffer(s, 0, &IID_ID3D11Texture2D, (void **)&bb)); CK(ID3D11Device_CreateRenderTargetView(d, (ID3D11Resource *)bb, 0, &rt));
    D3D11_TEXTURE2D_DESC td; ID3D11Texture2D_GetDesc(bb, &td); td.Usage = D3D11_USAGE_STAGING; td.BindFlags = 0; td.CPUAccessFlags = D3D11_CPU_ACCESS_READ; td.MiscFlags = 0; CK(ID3D11Device_CreateTexture2D(d, &td, 0, &st));
    D3D11_VIEWPORT vp = { 0, 0, 800, 600, 0, 1 }; float cl[4] = { 0, 0, 1, 1 }; int bad = 0; unsigned n; LARGE_INTEGER f, a, b; QueryPerformanceFrequency(&f); QueryPerformanceCounter(&a);
    for (n = 0; n < 300; n++) {
        MSG m; while (PeekMessageW(&m, 0, 0, 0, PM_REMOVE)) DispatchMessageW(&m);
        ID3D11DeviceContext_OMSetRenderTargets(c, 1, &rt, 0); ID3D11DeviceContext_RSSetViewports(c, 1, &vp); ID3D11DeviceContext_ClearRenderTargetView(c, rt, cl);
        ID3D11DeviceContext_IASetPrimitiveTopology(c, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST); ID3D11DeviceContext_VSSetShader(c, vs, 0, 0); ID3D11DeviceContext_PSSetShader(c, ps, 0, 0); ID3D11DeviceContext_Draw(c, 3, 0);
        if (n % 60 == 0) { D3D11_MAPPED_SUBRESOURCE mr; ID3D11DeviceContext_CopyResource(c, (ID3D11Resource *)st, (ID3D11Resource *)bb); CK(ID3D11DeviceContext_Map(c, (ID3D11Resource *)st, 0, D3D11_MAP_READ, 0, &mr));
            unsigned char *p = (unsigned char *)mr.pData + 300 * mr.RowPitch + 1600, *q = mr.pData; if (n == 0) printf("centre %d,%d,%d corner %d,%d,%d\n", p[0], p[1], p[2], q[0], q[1], q[2]);
            if (p[0] < 250 || p[1] < 125 || p[1] > 130 || p[2] || q[0] || q[2] < 250) bad++; ID3D11DeviceContext_Unmap(c, (ID3D11Resource *)st, 0); }
        CK(IDXGISwapChain_Present(s, 1, 0));
    }
    QueryPerformanceCounter(&b); printf("%u frames %.1f fps, removed %08lX\n%s\n", n, n * (double)f.QuadPart / (b.QuadPart - a.QuadPart), (unsigned long)ID3D11Device_GetDeviceRemovedReason(d), bad ? "FAIL pixels" : "PASS"); return bad ? 4 : 0;
}
