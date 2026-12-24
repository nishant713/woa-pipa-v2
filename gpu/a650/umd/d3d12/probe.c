#define COBJMACROS
#define INITGUID
#include "vkd3d_windows.h"
#include "vkd3d_d3d12.h"
#include "vkd3d.h"
#include <stdio.h>
int main(int argc, char **argv)
{
    struct vkd3d_instance_create_info ii; struct vkd3d_device_create_info di;
    ID3D12Device *dev = NULL; HRESULT hr; HMODULE m;
    const char *icd = argc > 1 ? argv[1] : "C:\\Windows\\System32\\vulkan_a650_a64.dll";
    setvbuf(stdout, NULL, _IONBF, 0);
    m = LoadLibraryExA(icd, NULL, LOAD_WITH_ALTERED_SEARCH_PATH);
    printf("icd %s -> %p err %lu\n", icd, (void *)m, m ? 0 : GetLastError());
    if (!m) return 1;
    memset(&ii, 0, sizeof(ii));
    ii.pfn_vkGetInstanceProcAddr = (PFN_vkGetInstanceProcAddr)(void *)GetProcAddress(m, "vk_icdGetInstanceProcAddr");
    if (!ii.pfn_vkGetInstanceProcAddr) ii.pfn_vkGetInstanceProcAddr = (PFN_vkGetInstanceProcAddr)(void *)GetProcAddress(m, "vkGetInstanceProcAddr");
    memset(&di, 0, sizeof(di));
    di.minimum_feature_level = D3D_FEATURE_LEVEL_11_0;
    di.instance_create_info = &ii;
    di.independent = true;
    hr = vkd3d_create_device(&di, &IID_ID3D12Device, (void **)&dev);
    printf("vkd3d_create_device hr=0x%08lx\n", (unsigned long)hr);
    if (FAILED(hr)) return 2;
    {
        static const D3D_FEATURE_LEVEL l[] = {D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_12_0, D3D_FEATURE_LEVEL_12_1, D3D_FEATURE_LEVEL_12_2};
        D3D12_FEATURE_DATA_FEATURE_LEVELS fl = {5, l, 0};
        D3D12_FEATURE_DATA_SHADER_MODEL sm = {D3D_SHADER_MODEL_6_6};
        D3D12_FEATURE_DATA_D3D12_OPTIONS o = {0};
        D3D12_FEATURE_DATA_ROOT_SIGNATURE rs = {D3D_ROOT_SIGNATURE_VERSION_1_1};
        ID3D12CommandQueue *q = NULL; ID3D12Fence *f = NULL; D3D12_COMMAND_QUEUE_DESC qd = {0};
        ID3D12Device_CheckFeatureSupport(dev, D3D12_FEATURE_FEATURE_LEVELS, &fl, sizeof(fl));
        ID3D12Device_CheckFeatureSupport(dev, D3D12_FEATURE_SHADER_MODEL, &sm, sizeof(sm));
        ID3D12Device_CheckFeatureSupport(dev, D3D12_FEATURE_D3D12_OPTIONS, &o, sizeof(o));
        ID3D12Device_CheckFeatureSupport(dev, D3D12_FEATURE_ROOT_SIGNATURE, &rs, sizeof(rs));
        printf("max feature level 0x%x  shader model 0x%x  binding tier %d  tiled tier %d  root sig %d\n",
               fl.MaxSupportedFeatureLevel, sm.HighestShaderModel, o.ResourceBindingTier, o.TiledResourcesTier, rs.HighestVersion);
        hr = ID3D12Device_CreateCommandQueue(dev, &qd, &IID_ID3D12CommandQueue, (void **)&q);
        printf("command queue hr=0x%08lx\n", (unsigned long)hr);
        hr = ID3D12Device_CreateFence(dev, 0, D3D12_FENCE_FLAG_NONE, &IID_ID3D12Fence, (void **)&f);
        printf("fence hr=0x%08lx\n", (unsigned long)hr);
        if (q && f) {
            HANDLE e = CreateEventA(NULL, FALSE, FALSE, NULL);
            ID3D12CommandQueue_Signal(q, f, 1);
            ID3D12Fence_SetEventOnCompletion(f, 1, e);
            printf("fence wait %lu value %llu\n", WaitForSingleObject(e, 3000), (unsigned long long)ID3D12Fence_GetCompletedValue(f));
        }
    }
    printf("done\n");
    return 0;
}
