/*
 * adreno740_d3d12umd.cpp - Global Hardware Direct3D 12 User-Mode Driver for
 * Qualcomm Adreno 740 (SM8550), ARM64X & 32-bit x86 WOW64.
 *
 * Implements Microsoft's WDDM 2.4+ Direct3D 12 DDI (`OpenAdapter12`,
 * WDK 10.0.26100 <d3d12umddi.h>, DDI 0098 R8 + DDI 0041 R4) backed by
 * statically linked upstream `vkd3d-proton` (libvkd3d-proton.a + dxil-spirv +
 * built-in SPIR-V meta shaders) running on Mesa Turnip Vulkan 1.3 ICD
 * (`vulkan_freedreno.dll` / `vulkan_freedreno_x86.dll`) with direct linear
 * external KMT GEM zero-copy scanout into stock Windows `dxgi.dll` MPO3 flip.
 *
 * ZERO Windows system DLLs (`d3d12.dll`, `d3d12core.dll`, `dxgi.dll`) are
 * modified, replaced, or imported.
 */
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#define D3D12DDI_MINOR_HEADER_VERSION 2
#define NTDDI_VERSION               0x0A00000C
#define _WIN32_WINNT                0x0A00
#define WINVER                      0x0A00
#define __in
#define __out
#define __inout
#define __in_opt
#define __out_opt
#define __inout_opt

#include <windows.h>
typedef LONG NTSTATUS;
#ifndef _Return_type_success_
#define _Return_type_success_(x)
#endif
#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <d3d10umddi.h>
#include <d3d12umddi.h>

#include "../../kmd/a740_pm4.h"
#include "../../kmd/src/adreno740_escape.h"
#include "../../kmd/src/msm_drm_k.h"
#include "a740_d12_vkd3d.h"
#include "a740_dxbc_wrap.h"

#ifndef TOPAZGPU_ALLOC_F_D3D12
#define TOPAZGPU_ALLOC_F_D3D12 0x2
#endif
#ifndef TOPAZGPU_ALLOC_F_UBWC
#define TOPAZGPU_ALLOC_F_UBWC 0x10
#endif
#ifndef TOPAZGPU_NR_SCANOUT_HINT
#define TOPAZGPU_NR_SCANOUT_HINT 0x1004u
#endif
#ifndef TOPAZGPU_NR_DPU_UBWC_INFO
#define TOPAZGPU_NR_DPU_UBWC_INFO 0x1009u
#endif
#ifndef A740_D11_ALLOC_TAG_OPTIMAL
#define A740_D11_ALLOC_TAG_OPTIMAL 0xA740D111u
#endif

/* ============================================================================
 * Logging & Constants
 * ============================================================================ */

#define A740_DEFAULT_PITCH_ALIGN  256U
#define A740_DEFAULT_OFFSET_ALIGN 512U

#ifndef DXGI_ERROR_DEVICE_HUNG
#define DXGI_ERROR_DEVICE_HUNG ((HRESULT)0x887A0006L)
#endif

/* Normalized D3D12 API constants (isolated from <d3d12.h> to prevent WDK typedef clashes) */
#define A740_D12_STATE_COMMON                    0x00000000u
#define A740_D12_STATE_VERTEX_AND_CONSTANT_BUF   0x00000001u
#define A740_D12_STATE_INDEX_BUFFER              0x00000002u
#define A740_D12_STATE_RENDER_TARGET             0x00000004u
#define A740_D12_STATE_UNORDERED_ACCESS          0x00000008u
#define A740_D12_STATE_DEPTH_WRITE               0x00000010u
#define A740_D12_STATE_DEPTH_READ                0x00000020u
#define A740_D12_STATE_NON_PIXEL_SHADER_RES      0x00000040u
#define A740_D12_STATE_PIXEL_SHADER_RES          0x00000080u
#define A740_D12_STATE_STREAM_OUT                0x00000100u
#define A740_D12_STATE_INDIRECT_ARGUMENT         0x00000200u
#define A740_D12_STATE_COPY_DEST                 0x00000400u
#define A740_D12_STATE_COPY_SOURCE               0x00000800u
#define A740_D12_STATE_RESOLVE_DEST              0x00001000u
#define A740_D12_STATE_RESOLVE_SOURCE            0x00002000u
#define A740_D12_STATE_GENERIC_READ              (0x0001u | 0x0002u | 0x0040u | 0x0080u | 0x0200u | 0x0800u)
#define A740_D12_STATE_PRESENT                   0x00000000u
#define A740_D12_ALL_SUBRESOURCES                0xFFFFFFFFu

#define A740_D12_STENCIL_OP_KEEP                 1u
#define A740_D12_DEPTH_WRITE_MASK_ALL            1u
#define A740_D12_COMPARISON_LESS                 2u
#define A740_D12_COMPARISON_ALWAYS               8u

/* D3D12_FORMAT_SUPPORT1 / SUPPORT2 bitmasks returned by A740Vkd3dCheckFormatSupport */
#define A740_FS1_BUFFER                          0x00000001u
#define A740_FS1_IA_VERTEX_BUFFER                0x00000002u
#define A740_FS1_SHADER_SAMPLE                   0x00000200u
#define A740_FS1_RENDER_TARGET                   0x00004000u
#define A740_FS1_BLENDABLE                       0x00008000u
#define A740_FS1_DEPTH_STENCIL                   0x00010000u
#define A740_FS1_DISPLAY                         0x00080000u
#define A740_FS1_MULTISAMPLE_RENDERTARGET        0x00200000u
#define A740_FS1_MULTISAMPLE_LOAD                0x00400000u
#define A740_FS1_SHADER_GATHER                   0x00800000u
#define A740_FS1_TYPED_UAV                       0x02000000u

#define A740_FS2_UAV_TYPED_LOAD                  0x00000040u
#define A740_FS2_OUTPUT_MERGER_LOGIC_OP          0x00000100u
#define A740_FS2_TILED                           0x00000200u

static volatile LONG g_D3d12LogInit = 0; /* 0=pending, 1=disabled, 2=enabled */
static LONG g_D3d12LogCount   = 0;
static char g_D3d12LogPath[260] = "";

static bool D12LogEnabled(void) {
    LONG st = InterlockedCompareExchange(&g_D3d12LogInit, 0, 0);
    if (st != 0) return st == 2;
    char env[260] = "";
    DWORD n = GetEnvironmentVariableA("ADRENO_D3D12_LOG_FILE", env, (DWORD)sizeof(env));
    if (n > 0 && n < sizeof(env) && !(env[0] == '0' && env[1] == '\0')) {
        if (env[0] == '1' && env[1] == '\0') {
            snprintf(g_D3d12LogPath, sizeof(g_D3d12LogPath), "C:\\Users\\Public\\adreno740_d3d12.log");
        } else {
            snprintf(g_D3d12LogPath, sizeof(g_D3d12LogPath), "%s", env);
        }
        InterlockedExchange(&g_D3d12LogInit, 2);
        return true;
    }
    InterlockedExchange(&g_D3d12LogInit, 1);
    return false;
}

static void D12Log(const char *fmt, ...) {
    if (!D12LogEnabled()) return;
    if (InterlockedIncrement(&g_D3d12LogCount) > 512) return;
    char buf[512];
    int p = snprintf(buf, sizeof(buf), "[p%lu] ", (unsigned long)GetCurrentProcessId());
    if (p < 0) p = 0;
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf + p, sizeof(buf) - (size_t)p, fmt, ap);
    va_end(ap);
    if (n <= 0) return;
    int total = p + n;
    if (total >= (int)sizeof(buf)) total = (int)sizeof(buf) - 1;
    HANDLE h = CreateFileA(g_D3d12LogPath,
                           FILE_APPEND_DATA,
                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           NULL, OPEN_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL,
                           NULL);
    if (h != INVALID_HANDLE_VALUE) {
        DWORD w = 0;
        WriteFile(h, buf, (DWORD)total, &w, NULL);
        CloseHandle(h);
    }
}

/* ============================================================================
 * Adreno 740 WDDM D3D12 Private Objects (Thin Bridge to vkd3d-proton)
 * ============================================================================ */

struct A740D12Heap;
struct A740D12Resource;

struct A740D12Adapter {
    D3D12DDI_HRTADAPTER           hRTAdapter;
    D3DDDI_ADAPTERCALLBACKS       adapterCallbacks;
    bool                          hasAdapterCallbacks;
    D3D12DDI_HRTTABLE             clTables[4];
    DWORD                         featureLevelOverride;
    uint32_t                      chipId;
    uint32_t                      gmemBytes;
    uint64_t                      maxFreqHz;
    uint64_t                      vaStart;
    uint64_t                      vaSize;
};

struct A740D12Device {
    A740D12Adapter                                *adapter;
    D3D12DDI_HRTDEVICE                             hRTDevice;
    D3DDDI_DEVICECALLBACKS                         ktCallbacks;
    bool                                           hasKtCallbacks;
    D3D12DDI_CORELAYER_DEVICECALLBACKS_0003        umCallbacks;
    D3D12DDI_CORELAYER_DEVICECALLBACKS_0022        umCallbacks0022;
    bool                                           hasUmCallbacks;
    bool                                           hasUmCallbacks0022;
    UINT                                           ddiVersion;
    UINT                                           interfaceVer;
    D3DKMT_HANDLE                                  pagingQueue;
    D3DKMT_HANDLE                                  pagingSyncObj;
    HANDLE                                         hWddmContext;
    uint64_t                                       nextCpuVaAlloc;
    A740Vkd3dDevice                               *vk;
    A740D12CapsInfo                                caps;
    volatile LONG                                  readbackHeapCount;
    CRITICAL_SECTION                               lock;
    SRWLOCK                                        mappedTexLock;
    A740D12Heap                                   *mappedTextures;
};

struct A740D12Bo {
    uint32_t       gemHandle;
    uint64_t       gpuVa;
    uint64_t       mmapOff;
    uint64_t       size;
    void          *cpuVa;
    D3DKMT_HANDLE  hWddmAlloc;
    bool           ownsWddmAlloc;
    bool           isMsmBacked;
    bool           ownsCpuVa;
};

struct A740D12Heap {
    A740D12Device             *dev;
    A740D12Bo                  bo;
    A740Vkd3dHeap             *vkHeap;
    A740Vkd3dResource         *spanBuf;      /* lazy full-size placed buffer for standalone vkHeap MapHeap */
    A740D12Resource           *committedRes; /* non-NULL for committed resources so D12MapHeap resolves CPU ptr */
    HANDLE                     hRTResource;  /* runtime resource handle for CPU-visible committed textures */
    D3DKMT_HANDLE              sysmemAlloc;  /* optional ExistingSysMem KMT allocation */
    bool                       sysmemAssocWithRes;
    bool                       sysmemAttempted;
    bool                       cpuTexMapped; /* currently linked into dev->mappedTextures */
    bool                       cpuWriteDirty;   /* CPU may have written mapped texture since MapHeap */
    bool                       pendingGpuWrite; /* GPU copy/resolve recorded against mapped WRITE_BACK texture */
    A740D12Heap               *mappedNext;
    UINT64                     byteSize;
    D3D12DDI_MEMORY_POOL       pool;
    D3D12DDI_CPU_PAGE_PROPERTY cpuProp;
    D3D12DDI_HEAP_FLAGS        flags;
};

struct A740D12Resource {
    A740D12Device            *dev;
    A740D12Heap              *heap;
    A740Vkd3dResource        *vkRes;
    A740D12Resource          *presentShadow; /* lazy linear KMT shadow for non-primary blt Present */
    D3D12DDI_HRTRESOURCE      hRTResource;
    D3DKMT_HANDLE             kmtAlloc;
    bool                      kmtOwned;
    bool                      kmtAssocWithRes;
    bool                      isDirectLinear;
    bool                      isOptimalExternal;
    uint32_t                  gemName;
    uint32_t                  boOffset;
    D3D12DDI_RESOURCE_TYPE    type;
    D3D12DDI_TEXTURE_LAYOUT   origLayout;
    UINT64                    width;
    UINT                      height;
    UINT16                    depthOrArray;
    UINT16                    mipLevels;
    UINT                      sampleCount;
    DXGI_FORMAT               format;
    UINT                      rowPitch;
    UINT64                    totalBytes;
    UINT64                    heapOffset;
    D3D12DDI_RESOURCE_STATES  state;
};

struct A740D12Fence {
    A740D12Device     *dev;
    A740Vkd3dFence    *vkFence;
    volatile uint64_t *valPtr;
    uint64_t           fallbackVal;
};

struct A740D12DescriptorHeap {
    A740D12Device                *dev;
    D3D12DDI_DESCRIPTOR_HEAP_TYPE type;
    UINT                          numDescriptors;
    A740Vkd3dDescHeap            *vkHeap;
    uint64_t                      cpuStart;
    uint64_t                      gpuStart;
};

struct A740D12CommandPool {
    A740D12Device      *dev;
    A740Vkd3dAllocator *allocs[4]; /* lazily created per A740_CL_TYPE_{DIRECT,BUNDLE,COMPUTE,COPY} */
    uint32_t            resetCount;
};

struct A740D12CommandRecorder {
    A740D12Device               *dev;
    A740D12CommandPool          *pool;
    D3D12DDI_COMMAND_QUEUE_FLAGS queueFlags;
};

struct A740D12CommandList {
    A740D12Device             *dev;
    D3D12DDI_HRTCOMMANDLIST    hRTCommandList;
    D3D12DDI_COMMAND_LIST_TYPE type;
    uint32_t                   clType;
    A740Vkd3dCmdList          *vkCl;
    A740Vkd3dAllocator        *fallbackAlloc;
    bool                       closed;
    bool                       synchronousPresent;
    uint32_t                   drawCount;
    uint32_t                   dispatchCount;
    uint32_t                   barrierCount;
    uint32_t                   clearCount;
    uint32_t                   copyCount;
};

struct A740D12Admission {
    UINT64 value;
    HANDLE event;
};

struct A740D12CommandQueue {
    A740D12Device               *dev;
    D3D12DDI_HRTCOMMANDQUEUE     hRTQueue;
    HANDLE                       hWddmCtx;
    D3D12DDI_COMMAND_QUEUE_FLAGS flags;
    uint32_t                     clType;
    UINT                         nodeMask;
    A740Vkd3dQueue              *vkQueue;
    uint64_t                     submittedCount;

    /* WDDM <-> vkd3d monitored-fence synchronization bridge.
     * D3D12Core broadcasts single-node queue Signal/Wait directly onto hWddmCtx via D3DKMT without
     * calling UMD pfnSignalFence/pfnWaitForFence. This bridge gates every ECL from both sides:
     *   1) admit(): EnqueueCpuEvent on hWddmCtx -> waits for earlier WDDM waits before vkd3d runs ECL
     *   2) retire_after(): GPU wait on hWddmCtx for doneFence >= value -> holds runtime Signal/Present
     *      until worker thread observes vkd3d execFence >= value and CPU-signals doneFence! */
    bool                         hasFenceBridge;
    bool                         hasUnbridgedVkWork;
    D3DKMT_HANDLE                doneFence;
    A740Vkd3dFence              *execFence;
    A740Vkd3dFence              *admitFence;
    CRITICAL_SECTION             submitLock;
    SRWLOCK                      lock;
    CONDITION_VARIABLE           retiredCv;
    UINT64                       submitted;
    UINT64                       signaled;
    bool                         exiting;
    A740D12Admission            *pending;
    UINT                         pendingHead;
    UINT                         pendingCount;
    UINT                         pendingCap;
    HANDLE                      *freeEvents;
    UINT                         freeCount;
    UINT                         freeCap;
    HANDLE                       workerThread;
    HANDLE                       wakeEvent;
    HANDLE                       doneEvent;
    UINT64                       eclCount;
    UINT64                       gatedCount;
};

struct A740D12ElemLayoutObj {
    A740D12Device       *dev;
    A740D12InputElement *elements;
    uint32_t             numElements;
};

struct A740D12BlendObj {
    A740D12Device   *dev;
    A740D12BlendDesc desc;
};

struct A740D12DepthStencilObj {
    A740D12Device          *dev;
    A740D12DepthStencilDesc desc;
};

struct A740D12RasterizerObj {
    A740D12Device        *dev;
    A740D12RasterizerDesc desc;
};

struct A740D12ShaderObj {
    A740D12Device      *dev;
    uint8_t            *dxbc;
    size_t              dxbcSize;
    int                 stage;
    /* Optional GS StreamOutput declaration captured from CreateGsSo_0026 */
    bool                hasStreamOutput;
    A740D12SoDeclEntry *soEntries;
    uint32_t            soNumEntries;
    uint32_t           *soStrides;
    uint32_t            soNumStrides;
    uint32_t            soRasterizedStream;
};

struct A740D12RootSigObj   { A740D12Device *dev; A740Vkd3dRootSig   *vk; };
struct A740D12PsoObj       { A740D12Device *dev; A740Vkd3dPso       *vk; };
struct A740D12QueryHeapObj { A740D12Device *dev; A740Vkd3dQueryHeap *vk; };
struct A740D12CmdSigObj    { A740D12Device *dev; A740Vkd3dCmdSig    *vk; };

struct A740D12PipeLibObj {
    A740D12Device    *dev;
    A740Vkd3dPipeLib *vkLib;
    void             *initialBlob;
};

/* ============================================================================
 * WDDM DDI -> Normalized D3D12 Enum & Bitmask Helpers
 * ============================================================================ */

static uint32_t A740ClTypeFromDdi(D3D12DDI_COMMAND_LIST_TYPE t, D3D12DDI_COMMAND_QUEUE_FLAGS qf) {
    if (t == D3D12DDI_COMMAND_LIST_TYPE_BUNDLE) return A740_CL_TYPE_BUNDLE;
    if (qf & D3D12DDI_COMMAND_QUEUE_FLAG_3D)      return A740_CL_TYPE_DIRECT;
    if (qf & D3D12DDI_COMMAND_QUEUE_FLAG_COMPUTE) return A740_CL_TYPE_COMPUTE;
    if (qf & D3D12DDI_COMMAND_QUEUE_FLAG_COPY)    return A740_CL_TYPE_COPY;
    return A740_CL_TYPE_DIRECT;
}

static uint32_t A740ClTypeFromQueueFlags(D3D12DDI_COMMAND_QUEUE_FLAGS qf) {
    if (qf & D3D12DDI_COMMAND_QUEUE_FLAG_3D)      return A740_CL_TYPE_DIRECT;
    if (qf & D3D12DDI_COMMAND_QUEUE_FLAG_COMPUTE) return A740_CL_TYPE_COMPUTE;
    if (qf & D3D12DDI_COMMAND_QUEUE_FLAG_COPY)    return A740_CL_TYPE_COPY;
    return A740_CL_TYPE_DIRECT;
}

static uint32_t A740TranslateResFlags(D3D12DDI_RESOURCE_FLAGS_0003 f, D3D12DDI_RESOURCE_TYPE rtype) {
    uint32_t out = 0u;
    bool isBuf = (rtype == D3D12DDI_RT_BUFFER);
    if (f & D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET)                         out |= 0x001u; /* ALLOW_RENDER_TARGET */
    if (f & D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL)                         out |= 0x002u; /* ALLOW_DEPTH_STENCIL */
    if (f & D3D12DDI_RESOURCE_FLAG_0022_UNORDERED_ACCESS)                      out |= 0x004u; /* ALLOW_UNORDERED_ACCESS */
    if (!isBuf && (f & D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL) &&
        !(f & D3D12DDI_RESOURCE_FLAG_0003_SHADER_RESOURCE))                    out |= 0x008u; /* DENY_SHADER_RESOURCE */
    if (f & D3D12DDI_RESOURCE_FLAG_0003_CROSS_ADAPTER)                         out |= 0x010u; /* ALLOW_CROSS_ADAPTER */
    if (f & D3D12DDI_RESOURCE_FLAG_0003_SIMULTANEOUS_ACCESS)                   out |= 0x020u; /* ALLOW_SIMULTANEOUS_ACCESS */
    if (f & D3D12DDI_RESOURCE_FLAG_0020_VIDEO_DECODE_REFERENCE_ONLY)           out |= 0x040u; /* VIDEO_DECODE_REFERENCE_ONLY */
    if (f & D3D12DDI_RESOURCE_FLAG_0088_RAYTRACING_ACCELERATION_STRUCTURE)     out |= 0x100u; /* RAYTRACING_ACCELERATION_STRUCTURE */
    /* D3D12DDI_RESOURCE_FLAG_0111_USE_TIGHT_ALIGNMENT = 0x8000 (NOT 0x400 which is 0041_4MB_ALIGNED!) */
    if ((UINT)f & 0x8000u)                                                     out |= 0x400u; /* D3D12_RESOURCE_FLAG_USE_TIGHT_ALIGNMENT */
    return out;
}

static void A740FillResDesc(A740D12ResourceDesc *out, const D3D12DDIARG_CREATERESOURCE_0003 *r) {
    memset(out, 0, sizeof(*out));
    if (!r) return;
    out->dimension     = (uint32_t)r->ResourceType;
    out->alignment     = 0ULL;
    out->width         = r->Width;
    out->height        = r->Height ? r->Height : 1u;
    out->depthOrArray  = r->DepthOrArraySize ? r->DepthOrArraySize : 1u;
    out->mipLevels     = (r->ResourceType == D3D12DDI_RT_BUFFER) ? 1u : r->MipLevels;
    out->format        = (r->ResourceType == D3D12DDI_RT_BUFFER) ? 0u : (uint32_t)r->Format;
    out->sampleCount   = r->SampleDesc.Count ? r->SampleDesc.Count : 1u;
    out->sampleQuality = (r->ResourceType == D3D12DDI_RT_BUFFER) ? 0u : r->SampleDesc.Quality;
    out->layout        = (r->ResourceType == D3D12DDI_RT_BUFFER) ? 1u : (uint32_t)r->Layout;
    out->d3d12Flags    = A740TranslateResFlags(r->Flags, r->ResourceType);
    out->initialState  = (uint32_t)r->InitialResourceState;
}

static bool A740IsDepthFormat(DXGI_FORMAT fmt) {
    switch (fmt) {
    case DXGI_FORMAT_D32_FLOAT_S8X24_UINT:
    case DXGI_FORMAT_D32_FLOAT:
    case DXGI_FORMAT_D24_UNORM_S8_UINT:
    case DXGI_FORMAT_D16_UNORM:
        return true;
    default:
        return false;
    }
}

static void A740FillClearValue(A740D12ClearValue *out, const D3D12DDI_CLEAR_VALUES *cv) {
    memset(out, 0, sizeof(*out));
    if (!cv || cv->Format == DXGI_FORMAT_UNKNOWN) return;
    out->valid   = 1u;
    out->format  = (uint32_t)cv->Format;
    out->isDepth = A740IsDepthFormat(cv->Format) ? 1u : 0u;
    if (out->isDepth) {
        out->depth   = cv->DepthStencil.Depth;
        out->stencil = cv->DepthStencil.Stencil;
    } else {
        memcpy(out->color, cv->Color, sizeof(out->color));
    }
}

static void A740FillHeapDesc(A740D12HeapDesc *out, const D3D12DDIARG_CREATEHEAP_0001 *h, UINT64 resolvedBytes) {
    memset(out, 0, sizeof(*out));
    if (!h) return;
    out->sizeBytes          = resolvedBytes;
    out->alignment          = h->Alignment;
    out->ddiMemoryPool      = (uint32_t)h->MemoryPool;
    /* CRITICAL: WDDM D3D12DDI_CPU_PAGE_PROPERTY is 0-based (0=NOT_AVAIL, 1=WC, 2=WB),
     * whereas D3D12_CPU_PAGE_PROPERTY is 1-based (1=NOT_AVAIL, 2=WC, 3=WB)! */
    out->ddiCpuPageProperty = (uint32_t)h->CPUPageProperty + 1u;
    out->ddiHeapFlags       = (uint32_t)h->Flags;
    out->isPrimary          = (h->Flags & D3D12DDI_HEAP_FLAG_PRIMARY) ? 1u : 0u;
}

/* ============================================================================
 * KMD MSM Escape & BO Helpers (Direct to Adreno740.sys for Primary Scanout)
 * ============================================================================ */

static int A740EscapeDev(A740D12Device *dev, uint32_t nr, void *data, uint32_t size) {
    if (!dev || !dev->adapter || !dev->hasKtCallbacks || !dev->ktCallbacks.pfnEscapeCb ||
        !dev->adapter->hRTAdapter.handle || size > TOPAZGPU_ESC_MAX_DATA) {
        return -1;
    }
    struct topazgpu_escape esc;
    memset(&esc, 0, sizeof(esc));
    esc.magic = TOPAZGPU_ESC_MAGIC;
    esc.nr    = nr;
    esc.size  = size;
    if (data && size > 0) memcpy(esc.data, data, size);

    D3DDDICB_ESCAPE cb;
    memset(&cb, 0, sizeof(cb));
    cb.hDevice               = dev->hRTDevice.handle;
    cb.pPrivateDriverData    = &esc;
    cb.PrivateDriverDataSize = sizeof(esc);
    HRESULT hr = dev->ktCallbacks.pfnEscapeCb(dev->adapter->hRTAdapter.handle, &cb);
    if (FAILED(hr) || esc.ret < 0) return -1;
    if (data && size > 0) memcpy(data, esc.data, size);
    return 0;
}

static bool A740BoResolveByIova(A740D12Device *dev, uint64_t iova, uint32_t *outHandle, uint32_t *outOffset) {
    if (outHandle) *outHandle = 0;
    if (outOffset) *outOffset = 0;
    if (!dev || iova == 0ULL) return false;
    struct topazgpu_gem_by_iova q;
    memset(&q, 0, sizeof(q));
    q.iova = iova;
    if (A740EscapeDev(dev, TOPAZGPU_NR_GEM_BY_IOVA, &q, sizeof(q)) != 0 || q.handle == 0u)
        return false;
    if (outHandle) *outHandle = q.handle;
    if (outOffset) *outOffset = q.offset;
    return true;
}

static bool A740BoAlloc(A740D12Device *dev, uint64_t size, uint32_t flags, A740D12Bo *out) {
    memset(out, 0, sizeof(*out));
    if (size == 0) size = 4096ULL;
    size = (size + 4095ULL) & ~4095ULL;
    out->size = size;

    struct drm_msm_gem_new gn;
    memset(&gn, 0, sizeof(gn));
    gn.size  = size;
    gn.flags = flags ? flags : MSM_BO_CACHED_COHERENT;
    if (A740EscapeDev(dev, DRM_COMMAND_BASE + DRM_MSM_GEM_NEW, &gn, sizeof(gn)) == 0 && gn.handle != 0) {
        out->gemHandle   = gn.handle;
        out->isMsmBacked = true;

        struct drm_msm_gem_info gi;
        memset(&gi, 0, sizeof(gi));
        gi.handle = gn.handle;
        gi.info   = MSM_INFO_GET_IOVA;
        if (A740EscapeDev(dev, DRM_COMMAND_BASE + DRM_MSM_GEM_INFO, &gi, sizeof(gi)) == 0)
            out->gpuVa = gi.value;

        memset(&gi, 0, sizeof(gi));
        gi.handle = gn.handle;
        gi.info   = MSM_INFO_GET_OFFSET;
        if (A740EscapeDev(dev, DRM_COMMAND_BASE + DRM_MSM_GEM_INFO, &gi, sizeof(gi)) == 0) {
            out->mmapOff = gi.value;
            struct topazgpu_mmap mm;
            memset(&mm, 0, sizeof(mm));
            mm.offset = out->mmapOff;
            mm.size   = size;
            if (A740EscapeDev(dev, TOPAZGPU_NR_MMAP, &mm, sizeof(mm)) == 0 && mm.addr != 0) {
                out->cpuVa     = (void *)(uintptr_t)mm.addr;
                out->ownsCpuVa = true;
            }
        }
        if (out->gpuVa != 0 && out->cpuVa != NULL)
            return true;
    }

    if (!out->cpuVa) {
        out->cpuVa = VirtualAlloc(NULL, (SIZE_T)size, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
        if (!out->cpuVa) return false;
        out->ownsCpuVa = true;
    }
    if (out->gpuVa == 0) {
        EnterCriticalSection(&dev->lock);
        out->gpuVa = dev->nextCpuVaAlloc;
        dev->nextCpuVaAlloc += (size + 0xFFFFULL) & ~0xFFFFULL;
        LeaveCriticalSection(&dev->lock);
    }
    return true;
}

static void A740BoFree(A740D12Device *dev, A740D12Bo *bo) {
    if (!bo) return;
    if (bo->hWddmAlloc && bo->ownsWddmAlloc && dev &&
        dev->hasUmCallbacks0022 && dev->umCallbacks0022.pfnDeallocateCb) {
        D3D12DDICB_DEALLOCATE_0022 da;
        memset(&da, 0, sizeof(da));
        da.NumAllocations = 1;
        da.HandleList     = &bo->hWddmAlloc;
        (void)dev->umCallbacks0022.pfnDeallocateCb(dev->hRTDevice, &da);
    }
    if (bo->isMsmBacked) {
        if (bo->cpuVa && bo->ownsCpuVa) {
            struct topazgpu_mmap mm;
            memset(&mm, 0, sizeof(mm));
            mm.addr = (uintptr_t)bo->cpuVa;
            mm.size = bo->size;
            (void)A740EscapeDev(dev, TOPAZGPU_NR_MUNMAP, &mm, sizeof(mm));
        }
        if (bo->gemHandle) {
            struct drm_gem_close cl;
            cl.handle = bo->gemHandle;
            cl.pad    = 0;
            (void)A740EscapeDev(dev, TOPAZGPU_NR_GEM_CLOSE, &cl, sizeof(cl));
        }
    } else if (bo->cpuVa && bo->ownsCpuVa) {
        VirtualFree(bo->cpuVa, 0, MEM_RELEASE);
    }
    memset(bo, 0, sizeof(*bo));
}

static uint32_t A740FormatBpp(DXGI_FORMAT fmt) {
    switch (fmt) {
    case DXGI_FORMAT_R32G32B32A32_TYPELESS:
    case DXGI_FORMAT_R32G32B32A32_FLOAT:
    case DXGI_FORMAT_R32G32B32A32_UINT:
    case DXGI_FORMAT_R32G32B32A32_SINT:
        return 16;
    case DXGI_FORMAT_R32G32B32_TYPELESS:
    case DXGI_FORMAT_R32G32B32_FLOAT:
    case DXGI_FORMAT_R32G32B32_UINT:
    case DXGI_FORMAT_R32G32B32_SINT:
        return 12;
    case DXGI_FORMAT_R16G16B16A16_TYPELESS:
    case DXGI_FORMAT_R16G16B16A16_FLOAT:
    case DXGI_FORMAT_R16G16B16A16_UNORM:
    case DXGI_FORMAT_R16G16B16A16_UINT:
    case DXGI_FORMAT_R16G16B16A16_SNORM:
    case DXGI_FORMAT_R16G16B16A16_SINT:
    case DXGI_FORMAT_R32G32_TYPELESS:
    case DXGI_FORMAT_R32G32_FLOAT:
    case DXGI_FORMAT_R32G32_UINT:
    case DXGI_FORMAT_R32G32_SINT:
        return 8;
    case DXGI_FORMAT_R8G8_TYPELESS:
    case DXGI_FORMAT_R8G8_UNORM:
    case DXGI_FORMAT_R16_TYPELESS:
    case DXGI_FORMAT_R16_FLOAT:
    case DXGI_FORMAT_R16_UNORM:
    case DXGI_FORMAT_R16_UINT:
    case DXGI_FORMAT_D16_UNORM:
    case DXGI_FORMAT_B5G6R5_UNORM:
        return 2;
    case DXGI_FORMAT_R8_TYPELESS:
    case DXGI_FORMAT_R8_UNORM:
    case DXGI_FORMAT_R8_UINT:
    case DXGI_FORMAT_A8_UNORM:
        return 1;
    default:
        return 4;
    }
}

static uint32_t A740D3dFormat(DXGI_FORMAT fmt) {
    switch (fmt) {
    case DXGI_FORMAT_B8G8R8A8_UNORM:
    case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
    case DXGI_FORMAT_B8G8R8A8_TYPELESS:
        return 21; /* D3DDDIFMT_A8R8G8B8 */
    case DXGI_FORMAT_B8G8R8X8_UNORM:
    case DXGI_FORMAT_B8G8R8X8_UNORM_SRGB:
    case DXGI_FORMAT_B8G8R8X8_TYPELESS:
        return 22; /* D3DDDIFMT_X8R8G8B8 */
    case DXGI_FORMAT_R10G10B10A2_UNORM:
    case DXGI_FORMAT_R10G10B10A2_TYPELESS:
        return 31; /* D3DDDIFMT_A2B10G10R10 */
    case DXGI_FORMAT_R8G8B8A8_UNORM:
    case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
    case DXGI_FORMAT_R8G8B8A8_TYPELESS:
        return 32; /* D3DDDIFMT_A8B8G8R8 */
    case DXGI_FORMAT_R16G16B16A16_FLOAT:
    case DXGI_FORMAT_R16G16B16A16_TYPELESS:
        return 113; /* D3DDDIFMT_A16B16G16R16F */
    default:
        return 21;
    }
}

/* Exact Mesa viogpu_win Gallium enum pipe_format IDs (src/util/format/u_formats.h,
 * matching topaz_wddm.cpp reserved[0] interop ABI). */
static uint32_t A740PipeFormat(DXGI_FORMAT fmt) {
    switch (fmt) {
    case DXGI_FORMAT_R8G8B8A8_UNORM:
    case DXGI_FORMAT_R8G8B8A8_TYPELESS:
        return 53u;  /* PIPE_FORMAT_R8G8B8A8_UNORM */
    case DXGI_FORMAT_B8G8R8A8_UNORM:
    case DXGI_FORMAT_B8G8R8A8_TYPELESS:
        return 54u;  /* PIPE_FORMAT_B8G8R8A8_UNORM */
    case DXGI_FORMAT_R16G16B16A16_FLOAT:
    case DXGI_FORMAT_R16G16B16A16_TYPELESS:
        return 83u;  /* PIPE_FORMAT_R16G16B16A16_FLOAT */
    case DXGI_FORMAT_R10G10B10A2_UNORM:
    case DXGI_FORMAT_R10G10B10A2_TYPELESS:
        return 112u; /* PIPE_FORMAT_R10G10B10A2_UNORM */
    case DXGI_FORMAT_B8G8R8X8_UNORM:
    case DXGI_FORMAT_B8G8R8X8_TYPELESS:
        return 125u; /* PIPE_FORMAT_B8G8R8X8_UNORM */
    case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
        return 159u; /* PIPE_FORMAT_B8G8R8A8_SRGB */
    case DXGI_FORMAT_B8G8R8X8_UNORM_SRGB:
        return 160u; /* PIPE_FORMAT_B8G8R8X8_SRGB */
    case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
        return 163u; /* PIPE_FORMAT_R8G8B8A8_SRGB */
    default:
        return 0u;   /* PIPE_FORMAT_NONE */
    }
}

static UINT64 AlignUp64(UINT64 v, UINT64 a) {
    if (a <= 1) return v;
    return (v + a - 1) & ~(a - 1);
}

static UINT64 CalcResBytes(const D3D12DDIARG_CREATERESOURCE_0003 *r, UINT *outPitch) {
    if (!r) { if (outPitch) *outPitch = 0; return 4096ULL; }
    if (r->ResourceType == D3D12DDI_RT_BUFFER) {
        if (outPitch) *outPitch = (UINT)r->Width;
        return AlignUp64(r->Width, 4096ULL);
    }
    UINT bpp   = A740FormatBpp(r->Format);
    UINT pitch = (UINT)AlignUp64(r->Width * bpp, A740_DEFAULT_PITCH_ALIGN);
    UINT h     = r->Height ? r->Height : 1U;
    UINT d     = r->DepthOrArraySize ? r->DepthOrArraySize : 1U;
    if (outPitch) *outPitch = pitch;
    return AlignUp64((UINT64)pitch * h * d, 4096ULL);
}

/* ============================================================================
 * Error Callbacks, WDDM Residency, KMT Allocation & Mapped Texture Helpers
 * ============================================================================ */

static void A740SetDeviceError(A740D12Device *dev, HRESULT hr) {
    D12Log("D12 DeviceError: dev=%p hr=0x%08lx\n", (void *)dev, (unsigned long)hr);
    if (dev && dev->hasUmCallbacks && dev->umCallbacks.pfnSetErrorCb)
        dev->umCallbacks.pfnSetErrorCb(dev->hRTDevice, hr);
}

static void A740SetCmdListError(A740D12CommandList *cl, HRESULT hr) {
    D12Log("D12 CmdListError: cl=%p hr=0x%08lx\n", (void *)cl, (unsigned long)hr);
    if (cl && cl->dev && cl->dev->hasUmCallbacks && cl->dev->umCallbacks.pfnSetCommandListErrorCb)
        cl->dev->umCallbacks.pfnSetCommandListErrorCb(cl->hRTCommandList, hr);
}

static HRESULT A740MakeResident(A740D12Device *dev, D3DKMT_HANDLE hAlloc) {
    if (!dev || !hAlloc)
        return E_INVALIDARG;
    if (!dev->hasKtCallbacks || !dev->ktCallbacks.pfnMakeResidentCb || !dev->pagingQueue)
        return S_OK;

    D3DDDI_MAKERESIDENT mr;
    memset(&mr, 0, sizeof(mr));
    mr.hPagingQueue          = dev->pagingQueue;
    mr.NumAllocations        = 1;
    mr.AllocationList        = &hAlloc;
    mr.Flags.CantTrimFurther = 1;
    mr.Flags.MustSucceed     = 1;

    HRESULT hr = dev->ktCallbacks.pfnMakeResidentCb(dev->hRTDevice.handle, &mr);
    if (hr == E_PENDING) {
        if (!dev->ktCallbacks.pfnWaitForSynchronizationObjectFromCpuCb || !dev->pagingSyncObj) {
            D12Log("D12 MakeResident: E_PENDING missing CPU wait callback or pagingSyncObj\n");
            return E_FAIL;
        }
        D3DDDICB_WAITFORSYNCHRONIZATIONOBJECTFROMCPU w;
        memset(&w, 0, sizeof(w));
        w.ObjectCount       = 1;
        w.ObjectHandleArray = &dev->pagingSyncObj;
        w.FenceValueArray   = &mr.PagingFenceValue;
        hr = dev->ktCallbacks.pfnWaitForSynchronizationObjectFromCpuCb(dev->hRTDevice.handle, &w);
    }
    if (FAILED(hr))
        D12Log("D12 MakeResident FAIL: alloc=0x%x hr=0x%08lx\n", (unsigned)hAlloc, (unsigned long)hr);
    return hr;
}

static HRESULT A740RegisterKmtAlloc(A740D12Device *dev, HANDLE hRTRes,
                                    const struct topazgpu_alloc *ta, void *sysMemPtr,
                                    bool isPrimary, D3DKMT_HANDLE *outAlloc, bool *outAssocWithRes)
{
    if (outAlloc)        *outAlloc = 0;
    if (outAssocWithRes) *outAssocWithRes = false;
    if (!dev || !ta)     return E_INVALIDARG;

    if (dev->hasUmCallbacks0022 && dev->umCallbacks0022.pfnAllocateCb) {
        D3D12DDI_ALLOCATION_INFO_0022 ai;
        D3D12DDICB_ALLOCATE_0022 al;

        if (sysMemPtr != NULL) {
            if (!hRTRes) return E_INVALIDARG;
            memset(&ai, 0, sizeof(ai));
            ai.pSystemMem            = sysMemPtr;
            ai.pPrivateDriverData    = (void *)ta;
            ai.PrivateDriverDataSize = sizeof(*ta);
            ai.Flags                 = D3D12DDI_ALLOCATION_INFO_FLAGS_0022_NONE;
            memset(&al, 0, sizeof(al));
            al.hResource       = hRTRes;
            al.NumAllocations  = 1;
            al.pAllocationInfo = &ai;
            HRESULT hr = dev->umCallbacks0022.pfnAllocateCb(dev->hRTDevice, &al);
            if (SUCCEEDED(hr) && ai.hAllocation) {
                if (outAlloc)        *outAlloc = ai.hAllocation;
                if (outAssocWithRes) *outAssocWithRes = true;
                return S_OK;
            }
            return FAILED(hr) ? hr : E_FAIL;
        }

        HRESULT hr = E_FAIL;
        if (hRTRes) {
            memset(&ai, 0, sizeof(ai));
            ai.pPrivateDriverData    = (void *)ta;
            ai.PrivateDriverDataSize = sizeof(*ta);
            ai.VidPnSourceId         = ta->vidpn;
            ai.Flags                 = isPrimary
                ? D3D12DDI_ALLOCATION_INFO_FLAGS_0022_PRIMARY
                : D3D12DDI_ALLOCATION_INFO_FLAGS_0022_NONE;
            memset(&al, 0, sizeof(al));
            al.hResource       = hRTRes;
            al.NumAllocations  = 1;
            al.pAllocationInfo = &ai;
            hr = dev->umCallbacks0022.pfnAllocateCb(dev->hRTDevice, &al);
            if (SUCCEEDED(hr) && ai.hAllocation) {
                if (outAlloc)        *outAlloc = ai.hAllocation;
                if (outAssocWithRes) *outAssocWithRes = true;
                return S_OK;
            }
            if (isPrimary) {
                memset(&ai, 0, sizeof(ai));
                ai.pPrivateDriverData    = (void *)ta;
                ai.PrivateDriverDataSize = sizeof(*ta);
                ai.VidPnSourceId         = ta->vidpn;
                ai.Flags                 = D3D12DDI_ALLOCATION_INFO_FLAGS_0022_NONE;
                memset(&al, 0, sizeof(al));
                al.hResource       = hRTRes;
                al.NumAllocations  = 1;
                al.pAllocationInfo = &ai;
                hr = dev->umCallbacks0022.pfnAllocateCb(dev->hRTDevice, &al);
                if (SUCCEEDED(hr) && ai.hAllocation) {
                    if (outAlloc)        *outAlloc = ai.hAllocation;
                    if (outAssocWithRes) *outAssocWithRes = true;
                    return S_OK;
                }
            }
        }

        memset(&ai, 0, sizeof(ai));
        ai.pPrivateDriverData    = (void *)ta;
        ai.PrivateDriverDataSize = sizeof(*ta);
        ai.VidPnSourceId         = ta->vidpn;
        ai.Flags                 = D3D12DDI_ALLOCATION_INFO_FLAGS_0022_NONE;
        memset(&al, 0, sizeof(al));
        al.hResource       = NULL;
        al.NumAllocations  = 1;
        al.pAllocationInfo = &ai;
        hr = dev->umCallbacks0022.pfnAllocateCb(dev->hRTDevice, &al);
        if (SUCCEEDED(hr) && ai.hAllocation) {
            if (outAlloc)        *outAlloc = ai.hAllocation;
            if (outAssocWithRes) *outAssocWithRes = false;
            return S_OK;
        }
        return FAILED(hr) ? hr : E_FAIL;
    }

    if (sysMemPtr == NULL && dev->hasKtCallbacks && dev->ktCallbacks.pfnAllocateCb) {
#if defined(D3D_UMD_INTERFACE_VERSION) && (D3D_UMD_INTERFACE_VERSION >= D3D_UMD_INTERFACE_VERSION_WIN7)
        D3DDDI_ALLOCATIONINFO2 ai2;
        memset(&ai2, 0, sizeof(ai2));
        ai2.pPrivateDriverData    = (void *)ta;
        ai2.PrivateDriverDataSize = sizeof(*ta);
        D3DDDICB_ALLOCATE al;
        memset(&al, 0, sizeof(al));
        al.hResource        = hRTRes;
        al.NumAllocations   = 1;
        al.pAllocationInfo2 = &ai2;
        HRESULT hr = dev->ktCallbacks.pfnAllocateCb(dev->hRTDevice.handle, &al);
        if (SUCCEEDED(hr) && ai2.hAllocation) {
            if (outAlloc)        *outAlloc = ai2.hAllocation;
            if (outAssocWithRes) *outAssocWithRes = (hRTRes != NULL);
            return S_OK;
        }
        return FAILED(hr) ? hr : E_FAIL;
#else
        D3DDDI_ALLOCATIONINFO ai;
        memset(&ai, 0, sizeof(ai));
        ai.pPrivateDriverData    = (void *)ta;
        ai.PrivateDriverDataSize = sizeof(*ta);
        D3DDDICB_ALLOCATE al;
        memset(&al, 0, sizeof(al));
        al.hResource       = hRTRes;
        al.NumAllocations  = 1;
        al.pAllocationInfo = &ai;
        HRESULT hr = dev->ktCallbacks.pfnAllocateCb(dev->hRTDevice.handle, &al);
        if (SUCCEEDED(hr) && ai.hAllocation) {
            if (outAlloc)        *outAlloc = ai.hAllocation;
            if (outAssocWithRes) *outAssocWithRes = (hRTRes != NULL);
            return S_OK;
        }
        return FAILED(hr) ? hr : E_FAIL;
#endif
    }

    return E_NOTIMPL;
}

static HRESULT A740ReleaseKmtAlloc(A740D12Device *dev, HANDLE hRTRes, D3DKMT_HANDLE hAlloc, bool assocWithRes) {
    if (!dev || (!hAlloc && !assocWithRes))
        return S_OK;
    if (!dev->hasUmCallbacks0022 || !dev->umCallbacks0022.pfnDeallocateCb)
        return S_OK;

    D3D12DDICB_DEALLOCATE_0022 da;
    memset(&da, 0, sizeof(da));
    if (assocWithRes && hRTRes) {
        da.hResource = hRTRes;
        HRESULT hr = dev->umCallbacks0022.pfnDeallocateCb(dev->hRTDevice, &da);
        if (SUCCEEDED(hr) || !hAlloc)
            return hr;
    }
    if (hAlloc) {
        memset(&da, 0, sizeof(da));
        da.NumAllocations = 1;
        da.HandleList     = &hAlloc;
        return dev->umCallbacks0022.pfnDeallocateCb(dev->hRTDevice, &da);
    }
    return S_OK;
}

static bool A740IsLinearExternalFormat(DXGI_FORMAT fmt) {
    switch (fmt) {
    case DXGI_FORMAT_B8G8R8A8_UNORM:
    case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
    case DXGI_FORMAT_B8G8R8A8_TYPELESS:
    case DXGI_FORMAT_B8G8R8X8_UNORM:
    case DXGI_FORMAT_B8G8R8X8_UNORM_SRGB:
    case DXGI_FORMAT_B8G8R8X8_TYPELESS:
    case DXGI_FORMAT_R8G8B8A8_UNORM:
    case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
    case DXGI_FORMAT_R8G8B8A8_TYPELESS:
    case DXGI_FORMAT_R10G10B10A2_UNORM:
    case DXGI_FORMAT_R16G16B16A16_FLOAT:
        return true;
    default:
        return false;
    }
}

static bool A740IsShareableTexture(const D3D12DDIARG_CREATEHEAP_0001 *pHeapArgs, const A740D12ResourceDesc *rd) {
    if (!pHeapArgs || !rd) return false;
    if (pHeapArgs->CPUPageProperty != D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE) return false;
    if (rd->dimension != 3u /* TEXTURE2D */) return false;
    if (rd->width == 0ULL || rd->height == 0u) return false;
    if (rd->depthOrArray != 1u || rd->mipLevels != 1u || rd->sampleCount != 1u) return false;
    /* ALLOW_RENDER_TARGET (0x01) | ALLOW_SIMULTANEOUS_ACCESS (0x20), !ALLOW_UNORDERED_ACCESS (0x04) */
    if ((rd->d3d12Flags & 0x01u) == 0u) return false;
    if ((rd->d3d12Flags & 0x20u) == 0u) return false;
    if ((rd->d3d12Flags & 0x04u) != 0u) return false;
    return A740IsLinearExternalFormat((DXGI_FORMAT)rd->format);
}

static void A740SendScanoutHint(A740D12Device *dev, uint32_t enable) {
    (void)A740EscapeDev(dev, TOPAZGPU_NR_SCANOUT_HINT, &enable, (uint32_t)sizeof(enable));
}

static bool A740IsUbwcPrimaryFormat(DXGI_FORMAT fmt) {
    switch (fmt) {
        case DXGI_FORMAT_B8G8R8A8_UNORM:
        case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
        case DXGI_FORMAT_B8G8R8X8_UNORM:
        case DXGI_FORMAT_B8G8R8X8_UNORM_SRGB:
        case DXGI_FORMAT_R8G8B8A8_UNORM:
        case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
        case DXGI_FORMAT_R10G10B10A2_UNORM:
            return true;
        default:
            return false;
    }
}

static bool A740QueryDpuUbwcReady(A740D12Device *dev) {
    const char *env = getenv("ADRENO_DPU_UBWC");
    if (env != NULL && env[0] == '0' && env[1] == '\0')
        return false;
    struct topazgpu_dpu_ubwc_info info;
    memset(&info, 0, sizeof(info));
    if (A740EscapeDev(dev, TOPAZGPU_NR_DPU_UBWC_INFO, &info, (uint32_t)sizeof(info)) != 0)
        return false;
    return info.ready != 0u && info.scanout_eligible != 0u && info.ubwc_locked_out == 0u;
}

static bool A740QueryBoUbwcMeta(A740D12Device *dev, uint32_t gemHandle,
                                uint32_t *outPixOff, uint32_t *outPixPitch,
                                uint32_t *outFlagPitch, uint32_t *outTotalBytes) {
    if (!dev || gemHandle == 0u) return false;
    struct {
        uint64_t modifier;
        uint32_t magic, version, width, height;
        uint32_t pixel_offset, pixel_pitch, flag_pitch, total_bytes;
        uint32_t flags, reserved;
    } meta;
    memset(&meta, 0, sizeof(meta));
    struct drm_msm_gem_info gi;
    memset(&gi, 0, sizeof(gi));
    gi.handle = gemHandle;
    gi.info   = MSM_INFO_GET_METADATA;
    gi.value  = (uint64_t)(uintptr_t)&meta;
    gi.len    = (uint32_t)sizeof(meta);
    if (A740EscapeDev(dev, DRM_COMMAND_BASE + DRM_MSM_GEM_INFO, &gi, (uint32_t)sizeof(gi)) != 0)
        return false;
    if (gi.len < sizeof(meta))
        return false;
    if (meta.modifier != 0x0500000000000001ULL ||
        meta.magic != 0x34574255u || meta.version != 1u ||
        (meta.flags & 0x1u) == 0u ||
        meta.pixel_pitch == 0u || meta.flag_pitch == 0u || meta.total_bytes == 0u)
        return false;
    if (outPixOff)     *outPixOff     = meta.pixel_offset;
    if (outPixPitch)   *outPixPitch   = meta.pixel_pitch;
    if (outFlagPitch)  *outFlagPitch  = meta.flag_pitch;
    if (outTotalBytes) *outTotalBytes = meta.total_bytes;
    return true;
}

static HRESULT A740CreateLinearExternalRes(A740D12Device *dev, A740D12Resource *res, HANDLE hRTRes,
                                           const A740D12ResourceDesc *rd, bool isPrimary)
{
    if (!dev || !dev->vk || !res || !rd)
        return E_INVALIDARG;
    if (rd->dimension != 3u || rd->width == 0ULL || rd->height == 0u ||
        rd->depthOrArray != 1u || rd->sampleCount != 1u ||
        !A740IsLinearExternalFormat((DXGI_FORMAT)rd->format))
        return E_INVALIDARG;

    bool tryUbwcPrimary = isPrimary &&
                          rd->width >= 16ULL &&
                          rd->mipLevels <= 1u &&
                          ((rd->d3d12Flags & 0x04u /* ALLOW_UNORDERED_ACCESS */) == 0u) &&
                          A740IsUbwcPrimaryFormat((DXGI_FORMAT)rd->format) &&
                          A740QueryDpuUbwcReady(dev);
    bool useOptimal = !isPrimary || tryUbwcPrimary;
    bool ubwcActive = false;
    A740D12ResourceDesc extRd = *rd;
    extRd.layout = useOptimal ? A740_D12_EXT_LAYOUT_OPTIMAL : 0u;
    uint32_t gemName = 0u, extPitch = 0u, boOff = 0u;
    uint64_t extSize = 0ULL;
    if (isPrimary) A740SendScanoutHint(dev, 1u);
    A740Vkd3dResource *vkRes = A740Vkd3dResCreateLinearExternal(
        dev->vk, &extRd, 0u, &gemName, &extPitch, &extSize, &boOff);
    if (isPrimary) A740SendScanoutHint(dev, 0u);
    if (vkRes && tryUbwcPrimary && gemName != 0u) {
        uint32_t pixOff = 0u, pixPitch = 0u, flagPitch = 0u, totalBytes = 0u;
        if (A740QueryBoUbwcMeta(dev, gemName, &pixOff, &pixPitch, &flagPitch, &totalBytes) &&
            totalBytes <= extSize) {
            ubwcActive = true;
            extPitch = pixPitch;
        } else {
            /* Turnip declined UBWC (e.g. TU_DEBUG=noubwc or mutable swap):
             * fall back seamlessly to WC linear scanout primary! */
            A740Vkd3dResDestroy(vkRes);
            vkRes = NULL;
            gemName = 0u; extPitch = 0u; boOff = 0u; extSize = 0ULL;
            useOptimal = false;
            tryUbwcPrimary = false;
            extRd.layout = 0u;
            A740SendScanoutHint(dev, 1u);
            vkRes = A740Vkd3dResCreateLinearExternal(
                dev->vk, &extRd, 0u, &gemName, &extPitch, &extSize, &boOff);
            A740SendScanoutHint(dev, 0u);
        }
    }
    if (!vkRes || gemName == 0u || extPitch == 0u || extSize == 0ULL || extSize > 0x20000000ULL) {
        if (vkRes) A740Vkd3dResDestroy(vkRes);
        return E_OUTOFMEMORY;
    }

    struct topazgpu_alloc ta;
    memset(&ta, 0, sizeof(ta));
    ta.magic       = TOPAZGPU_ALLOC_MAGIC;
    ta.kind        = TOPAZGPU_ALLOC_UMD;
    ta.width       = (unsigned)rd->width;
    ta.height      = rd->height;
    ta.pitch       = extPitch;
    ta.format      = A740D3dFormat((DXGI_FORMAT)rd->format);
    ta.bo          = gemName;
    ta.bo_offset   = boOff;
    ta.size        = (unsigned)extSize;
    ta.vidpn       = 0u;
    ta.flags       = TOPAZGPU_ALLOC_F_D3D12 | (isPrimary ? TOPAZGPU_ALLOC_F_PRIMARY : 0u) |
                     (ubwcActive ? TOPAZGPU_ALLOC_F_UBWC : 0u);
    ta.reserved[0] = useOptimal ? A740_D11_ALLOC_TAG_OPTIMAL : A740PipeFormat((DXGI_FORMAT)rd->format);
    ta.reserved[1] = rd->format;
    ta.reserved[2] = 0u; /* reserved for D3D11 NV12 UV GEM handle */
    ta.reserved[3] = rd->d3d12Flags;

    D3DKMT_HANDLE kmtAlloc = 0;
    bool assocWithRes = false;
    HRESULT hr = A740RegisterKmtAlloc(dev, hRTRes, &ta, NULL, isPrimary, &kmtAlloc, &assocWithRes);
    if (SUCCEEDED(hr) && kmtAlloc != 0)
        hr = A740MakeResident(dev, kmtAlloc);
    if (FAILED(hr) || kmtAlloc == 0) {
        if (kmtAlloc != 0)
            (void)A740ReleaseKmtAlloc(dev, hRTRes, kmtAlloc, assocWithRes);
        A740Vkd3dResDestroy(vkRes);
        return FAILED(hr) ? hr : E_FAIL;
    }

    res->vkRes             = vkRes;
    res->kmtAlloc          = kmtAlloc;
    res->kmtOwned          = true;
    res->kmtAssocWithRes   = assocWithRes;
    res->isDirectLinear    = !useOptimal;
    res->isOptimalExternal = useOptimal;
    res->gemName           = gemName;
    res->boOffset          = boOff;
    res->rowPitch          = extPitch;
    res->totalBytes        = extSize;
    return S_OK;
}

static bool A740UntrackMappedTexture(A740D12Device *dev, A740D12Heap *hp, bool *outShouldFlush) {
    if (outShouldFlush) *outShouldFlush = false;
    if (!dev || !hp) return false;
    bool removed = false;
    AcquireSRWLockExclusive(&dev->mappedTexLock);
    A740D12Heap **pp = &dev->mappedTextures;
    while (*pp && *pp != hp)
        pp = &(*pp)->mappedNext;
    if (*pp) {
        if (outShouldFlush) {
            *outShouldFlush = (hp->cpuProp == D3D12DDI_CPU_PAGE_PROPERTY_WRITE_COMBINE) ||
                              (hp->cpuProp == D3D12DDI_CPU_PAGE_PROPERTY_WRITE_BACK && hp->cpuWriteDirty);
        }
        *pp = hp->mappedNext;
        hp->mappedNext      = NULL;
        hp->cpuTexMapped    = false;
        hp->cpuWriteDirty   = false;
        hp->pendingGpuWrite = false;
        removed             = true;
    }
    ReleaseSRWLockExclusive(&dev->mappedTexLock);
    return removed;
}

static void A740NoteGpuTextureWrite(A740D12Resource *dst) {
    if (!dst || !dst->dev || !dst->heap || dst->type == D3D12DDI_RT_BUFFER)
        return;
    A740D12Heap *hp = dst->heap;
    if (hp->cpuProp != D3D12DDI_CPU_PAGE_PROPERTY_WRITE_BACK)
        return;
    if (hp->cpuTexMapped) {
        AcquireSRWLockExclusive(&dst->dev->mappedTexLock);
        if (hp->cpuTexMapped)
            hp->pendingGpuWrite = true;
        ReleaseSRWLockExclusive(&dst->dev->mappedTexLock);
    }
}

static int A740FlushMappedTextures(A740D12Device *dev) {
    if (!dev) return 0;
    int rc = 0;
    AcquireSRWLockExclusive(&dev->mappedTexLock);
    for (A740D12Heap *hp = dev->mappedTextures; hp != NULL; hp = hp->mappedNext) {
        if (!hp->committedRes || !hp->committedRes->vkRes)
            continue;
        bool shouldFlush = false;
        if (hp->cpuProp == D3D12DDI_CPU_PAGE_PROPERTY_WRITE_COMBINE) {
            /* WRITE_COMBINE (API 2): persistently mapped upload texture — always publish CPU writes. */
            shouldFlush = true;
        } else if (hp->cpuProp == D3D12DDI_CPU_PAGE_PROPERTY_WRITE_BACK) {
            /* WRITE_BACK (API 3): flush pending CPU writes; if GPU wrote while mapped (readback),
             * avoid clobbering GPU results with stale staging bytes on subsequent ECLs. */
            shouldFlush = hp->cpuWriteDirty;
            if (hp->pendingGpuWrite) {
                hp->cpuWriteDirty   = false;
                hp->pendingGpuWrite = false;
            }
        }
        if (shouldFlush) {
            int r = A740Vkd3dResFlushCpuWrites(hp->committedRes->vkRes);
            if (r != 0 && rc == 0)
                rc = r;
        }
    }
    ReleaseSRWLockExclusive(&dev->mappedTexLock);
    return rc;
}

/* ============================================================================
 * D3D12 Command Queue Monitored-Fence Bridge & Queue Functions (0001)
 * ============================================================================ */

static HANDLE A740QueueTakeEvent(A740D12CommandQueue *q) {
    HANDLE ev = NULL;
    AcquireSRWLockExclusive(&q->lock);
    if (q->freeCount > 0U)
        ev = q->freeEvents[--q->freeCount];
    ReleaseSRWLockExclusive(&q->lock);
    return ev ? ev : CreateEventW(NULL, FALSE, FALSE, NULL);
}

static void A740QueuePutEvent(A740D12CommandQueue *q, HANDLE ev) {
    if (!ev) return;
    AcquireSRWLockExclusive(&q->lock);
    if (q->freeCount == q->freeCap) {
        UINT cap = q->freeCap ? q->freeCap * 2U : 8U;
        HANDLE *arr = (HANDLE *)realloc(q->freeEvents, cap * sizeof(*arr));
        if (arr) {
            q->freeEvents = arr;
            q->freeCap    = cap;
        }
    }
    if (q->freeCount < q->freeCap) {
        q->freeEvents[q->freeCount++] = ev;
        ev = NULL;
    }
    ReleaseSRWLockExclusive(&q->lock);
    if (ev) CloseHandle(ev);
}

/* Caller holds q->lock. */
static bool A740QueuePushAdmission(A740D12CommandQueue *q, UINT64 value, HANDLE ev) {
    if (q->pendingCount == q->pendingCap) {
        UINT cap = q->pendingCap ? q->pendingCap * 2U : 16U;
        A740D12Admission *ring = (A740D12Admission *)malloc(cap * sizeof(*ring));
        if (!ring) return false;
        for (UINT i = 0; i < q->pendingCount; i++)
            ring[i] = q->pending[(q->pendingHead + i) % q->pendingCap];
        free(q->pending);
        q->pending     = ring;
        q->pendingHead = 0;
        q->pendingCap  = cap;
    }
    A740D12Admission a;
    a.value = value;
    a.event = ev;
    q->pending[(q->pendingHead + q->pendingCount++) % q->pendingCap] = a;
    return true;
}

static void A740QueueSignalDone(A740D12CommandQueue *q, UINT64 value) {
    A740D12Device *dev = q->dev;
    if (!dev || !dev->hasKtCallbacks || !dev->ktCallbacks.pfnSignalSynchronizationObjectFromCpuCb || !q->doneFence)
        return;
    D3DDDICB_SIGNALSYNCHRONIZATIONOBJECTFROMCPU sig;
    memset(&sig, 0, sizeof(sig));
    sig.ObjectCount       = 1;
    sig.ObjectHandleArray = &q->doneFence;
    sig.FenceValueArray   = &value;
    HRESULT hr = dev->ktCallbacks.pfnSignalSynchronizationObjectFromCpuCb(dev->hRTDevice.handle, &sig);
    if (FAILED(hr))
        D12Log("D12 Queue %p: signal_done(%llu) FAIL hr=0x%08lx\n", (void *)q, (unsigned long long)value, (unsigned long)hr);
}

static DWORD WINAPI A740D12QueueWorker(LPVOID param) {
    A740D12CommandQueue *q = (A740D12CommandQueue *)param;
    UINT64 armed = 0ULL;
    bool drained = false;

    for (;;) {
        AcquireSRWLockExclusive(&q->lock);
        UINT64 submitted = q->submitted;
        bool exiting     = q->exiting;
        A740D12Admission head;
        head.value = 0ULL;
        head.event = NULL;
        if (q->pendingCount > 0U && !exiting)
            head = q->pending[q->pendingHead];
        ReleaseSRWLockExclusive(&q->lock);

        UINT64 done = A740Vkd3dFenceGetCompletedValue(q->execFence);
        if (done == UINT64_MAX) {
            static volatile LONG s_DevLostLog = 0;
            if (InterlockedIncrement(&s_DevLostLog) <= 4) {
                int32_t rem = (q->dev && q->dev->vk) ? A740Vkd3dGetDeviceRemovedReason(q->dev->vk) : 0;
                D12Log("D12 QueueWorker: execFence=UINT64_MAX (DEVICE LOST!) sub=%llu sig=%llu rem=0x%08lx\n",
                       (unsigned long long)submitted, (unsigned long long)q->signaled, (unsigned long)rem);
            }
            /* Device lost / GPU reset: unblock all WDDM waiters up to submitted so runtime doesn't deadlock. */
            done = submitted;
        }
        if (done > q->signaled) {
            A740QueueSignalDone(q, done);
            AcquireSRWLockExclusive(&q->lock);
            q->signaled = done;
            WakeAllConditionVariable(&q->retiredCv);
            ReleaseSRWLockExclusive(&q->lock);
        }

        if (exiting && !drained) {
            A740Vkd3dFenceSignalCpu(q->admitFence, submitted);
            drained = true;
        }
        if (exiting && done >= submitted)
            break;

        bool setEvOk = true;
        if (done < submitted && armed != done + 1ULL) {
            if (A740Vkd3dFenceSetEvent(q->execFence, done + 1ULL, q->doneEvent) == 0) {
                armed = done + 1ULL;
            } else {
                setEvOk = false;
                static volatile LONG s_SetEvErrLog = 0;
                if (InterlockedIncrement(&s_SetEvErrLog) <= 8) {
                    D12Log("D12 Queue %p: FenceSetEvent(%llu) FAIL (bounded poll fallback)\n",
                           (void *)q, (unsigned long long)(done + 1ULL));
                }
            }
        }

        HANDLE handles[3];
        handles[0] = q->wakeEvent;
        handles[1] = q->doneEvent;
        handles[2] = head.event;
        DWORD waitMs = (done < submitted) ? (setEvOk ? 50U : 10U) : INFINITE;
        DWORD r = WaitForMultipleObjects(head.event ? 3U : 2U, handles, FALSE, waitMs);
        if (r == WAIT_OBJECT_0 + 2U) {
            A740Vkd3dFenceSignalCpu(q->admitFence, head.value);
            AcquireSRWLockExclusive(&q->lock);
            if (q->pendingCount > 0U) {
                q->pendingHead = (q->pendingHead + 1U) % q->pendingCap;
                q->pendingCount--;
            }
            ReleaseSRWLockExclusive(&q->lock);
            A740QueuePutEvent(q, head.event);
        } else if (r == WAIT_FAILED) {
            Sleep(1);
        }
    }
    return 0;
}

static void A740QueueAdmit(A740D12CommandQueue *q, UINT64 value) {
    A740D12Device *dev = q->dev;
    HANDLE ev = A740QueueTakeEvent(q);
    if (!ev) return;

    D3DDDICB_SIGNALSYNCHRONIZATIONOBJECTFROMGPU2 sig;
    memset(&sig, 0, sizeof(sig));
    sig.Flags.SignalAtSubmission = 1;
    sig.Flags.EnqueueCpuEvent    = 1;
    sig.BroadcastContextCount    = 1;
    sig.BroadcastContextArray    = &q->hWddmCtx;
    sig.CpuEventHandle           = ev;

    HRESULT hr = dev->ktCallbacks.pfnSignalSynchronizationObjectFromGpu2Cb(dev->hRTDevice.handle, &sig);
    if (FAILED(hr)) {
        D12Log("D12 Queue %p: admit(%llu) FAIL hr=0x%08lx\n", (void *)q, (unsigned long long)value, (unsigned long)hr);
        A740QueuePutEvent(q, ev);
        return;
    }
    if (WaitForSingleObject(ev, 0) == WAIT_OBJECT_0) {
        A740QueuePutEvent(q, ev);
        return;
    }

    A740Vkd3dQueueWaitAsync(q->vkQueue, q->admitFence, value);
    AcquireSRWLockExclusive(&q->lock);
    bool queued = A740QueuePushAdmission(q, value, ev);
    ReleaseSRWLockExclusive(&q->lock);
    if (!queued) {
        A740Vkd3dFenceSignalCpu(q->admitFence, value);
        A740QueuePutEvent(q, ev);
        return;
    }
    q->gatedCount++;
}

static void A740QueueRetireAfter(A740D12CommandQueue *q, UINT64 value) {
    A740D12Device *dev = q->dev;
    D3DDDICB_WAITFORSYNCHRONIZATIONOBJECTFROMGPU wait;
    memset(&wait, 0, sizeof(wait));
    wait.hContext                 = q->hWddmCtx;
    wait.ObjectCount              = 1;
    wait.ObjectHandleArray        = &q->doneFence;
    wait.MonitoredFenceValueArray = &value;

    HRESULT hr = dev->ktCallbacks.pfnWaitForSynchronizationObjectFromGpuCb(dev->hRTDevice.handle, &wait);
    if (FAILED(hr))
        D12Log("D12 Queue %p: retire_after(%llu) FAIL hr=0x%08lx\n", (void *)q, (unsigned long long)value, (unsigned long)hr);
}

static void A740QueueWaitRetired(A740D12CommandQueue *q, DWORD timeoutMs) {
    if (!q || !q->hasFenceBridge) return;
    AcquireSRWLockExclusive(&q->lock);
    UINT64 target = q->submitted;
    while (q->signaled < target) {
        if (!SleepConditionVariableSRW(&q->retiredCv, &q->lock, timeoutMs, 0)) {
            D12Log("D12 Queue %p: WaitRetired timeout (signaled=%llu < target=%llu)\n",
                   (void *)q, (unsigned long long)q->signaled, (unsigned long long)target);
            break;
        }
    }
    ReleaseSRWLockExclusive(&q->lock);
}

static VOID APIENTRY D12ExecuteCommandLists(
    D3D12DDI_HCOMMANDQUEUE hQueue, UINT Count, const D3D12DDI_HCOMMANDLIST *pCmdLists)
{
    A740D12CommandQueue *q = (A740D12CommandQueue *)hQueue.pDrvPrivate;
    if (!q || !q->vkQueue || !pCmdLists || Count == 0) return;

    A740Vkd3dCmdList *stackLists[16];
    A740Vkd3dCmdList **arr = (Count <= 16U)
        ? stackLists
        : (A740Vkd3dCmdList **)calloc(Count, sizeof(*arr));
    if (!arr) {
        A740SetDeviceError(q->dev, E_OUTOFMEMORY);
        return;
    }

    UINT n = 0;
    bool syncPresent = false;
    uint32_t totDraws = 0, totDisp = 0, totCopies = 0;
    for (UINT i = 0; i < Count; i++) {
        A740D12CommandList *cl = (A740D12CommandList *)pCmdLists[i].pDrvPrivate;
        if (cl && cl->vkCl) {
            arr[n++] = cl->vkCl;
            if (cl->synchronousPresent)
                syncPresent = true;
            totDraws  += cl->drawCount;
            totDisp   += cl->dispatchCount;
            totCopies += cl->copyCount;
        }
    }
    if (n > 0) {
        /* Publish CPU writes to any persistently mapped CPU-visible textures BEFORE GPU submission. */
        if (A740FlushMappedTextures(q->dev) != 0) {
            D12Log("D12 ECL: FlushMappedTextures FAIL\n");
            A740SetDeviceError(q->dev, E_FAIL);
            if (arr != stackLists) free(arr);
            return;
        }

        EnterCriticalSection(&q->submitLock);
        UINT64 value = q->submitted + 1ULL;
        if (q->hasFenceBridge) {
            A740QueueAdmit(q, value);
            A740Vkd3dQueueExecute(q->vkQueue, n, arr);
            A740Vkd3dQueueSignalAsync(q->vkQueue, q->execFence, value);
            A740QueueRetireAfter(q, value);
            q->hasUnbridgedVkWork = false;
            AcquireSRWLockExclusive(&q->lock);
            q->submitted = value;
            ReleaseSRWLockExclusive(&q->lock);
            SetEvent(q->wakeEvent);
        } else {
            A740Vkd3dQueueExecute(q->vkQueue, n, arr);
            q->submitted = value;
        }
        q->eclCount++;
        UINT64 ec = q->eclCount;
        UINT64 gc = q->gatedCount;
        LeaveCriticalSection(&q->submitLock);

        if (syncPresent) {
            /* Legacy blt Present shadow copy: retire GPU copy and monitored-fence signal
             * before dxgkrnl Present enters locks that could block SignalFromCpu. */
            if (q->hasFenceBridge) {
                bool timedOut = false;
                AcquireSRWLockExclusive(&q->lock);
                while (q->signaled < value) {
                    if (!SleepConditionVariableSRW(&q->retiredCv, &q->lock, 5000U, 0)) {
                        timedOut = true;
                        break;
                    }
                }
                ReleaseSRWLockExclusive(&q->lock);
                if (timedOut) {
                    D12Log("D12 ECL: synchronousPresent wait timeout (val=%llu)\n",
                           (unsigned long long)value);
                    A740SetDeviceError(q->dev, DXGI_ERROR_DEVICE_HUNG);
                    if (arr != stackLists) free(arr);
                    return;
                }
            } else if (q->dev && q->dev->vk) {
                A740Vkd3dDeviceWaitIdle(q->dev->vk);
            }
        }

        if (ec <= 12ULL || (ec % 128ULL) == 0ULL || totCopies >= 64U || totDisp >= 16U) {
            D12Log("D12 ECL #%llu(bridge=%d gated=%llu sync=%d): n=%u draws=%u disp=%u copies=%u\n",
                   (unsigned long long)ec, q->hasFenceBridge ? 1 : 0, (unsigned long long)gc,
                   syncPresent ? 1 : 0, n, totDraws, totDisp, totCopies);
        }
    }
    if (arr != stackLists) free(arr);
    q->submittedCount += Count;
}

static VOID APIENTRY D12UpdateTileMappings(
    D3D12DDI_HCOMMANDQUEUE hQueue, D3D12DDI_HRESOURCE hRes, UINT NumRegions,
    const D3D12DDI_TILED_RESOURCE_COORDINATE *pCoords, const D3D12DDI_TILE_REGION_SIZE *pSizes,
    D3D12DDI_HHEAP hHeap, UINT NumRanges, const D3D12DDI_TILE_RANGE_FLAGS *pRangeFlags,
    const UINT *pHeapOffsets, const UINT *pTileCounts, D3D12DDI_TILE_MAPPING_FLAGS Flags)
{
    A740D12CommandQueue *q = (A740D12CommandQueue *)hQueue.pDrvPrivate;
    A740D12Resource *res   = (A740D12Resource *)hRes.pDrvPrivate;
    A740D12Heap *hp        = (A740D12Heap *)hHeap.pDrvPrivate;
    if (!q || !q->vkQueue || !res || !res->vkRes) return;

    A740D12TileCoord *cArr = NULL;
    A740D12TileRegionSize *sArr = NULL;
    if (NumRegions > 0 && pCoords) {
        cArr = (A740D12TileCoord *)calloc(NumRegions, sizeof(*cArr));
        if (!cArr) {
            A740SetDeviceError(q->dev, E_OUTOFMEMORY);
            return;
        }
        for (UINT i = 0; i < NumRegions; i++) {
            cArr[i].x = pCoords[i].X; cArr[i].y = pCoords[i].Y;
            cArr[i].z = pCoords[i].Z; cArr[i].subresource = pCoords[i].Subresource;
        }
    }
    if (NumRegions > 0 && pSizes) {
        sArr = (A740D12TileRegionSize *)calloc(NumRegions, sizeof(*sArr));
        if (!sArr) {
            free(cArr);
            A740SetDeviceError(q->dev, E_OUTOFMEMORY);
            return;
        }
        for (UINT i = 0; i < NumRegions; i++) {
            sArr[i].numTiles = pSizes[i].NumTiles;
            sArr[i].useBox   = pSizes[i].UseBox ? 1u : 0u;
            sArr[i].width    = pSizes[i].Width;
            sArr[i].height   = pSizes[i].Height;
            sArr[i].depth    = pSizes[i].Depth;
        }
    }

    EnterCriticalSection(&q->submitLock);
    A740Vkd3dQueueUpdateTileMappings(
        q->vkQueue, res->vkRes, NumRegions, cArr, sArr,
        hp ? hp->vkHeap : NULL, NumRanges, (const uint32_t *)pRangeFlags,
        pHeapOffsets, pTileCounts, (uint32_t)Flags);
    q->hasUnbridgedVkWork = true;
    LeaveCriticalSection(&q->submitLock);

    free(sArr);
    free(cArr);
}

static VOID APIENTRY D12CopyTileMappings(
    D3D12DDI_HCOMMANDQUEUE hQueue, D3D12DDI_HRESOURCE hDst, const D3D12DDI_TILED_RESOURCE_COORDINATE *pDstCoord,
    D3D12DDI_HRESOURCE hSrc, const D3D12DDI_TILED_RESOURCE_COORDINATE *pSrcCoord,
    const D3D12DDI_TILE_REGION_SIZE *pSize, D3D12DDI_TILE_MAPPING_FLAGS Flags)
{
    A740D12CommandQueue *q = (A740D12CommandQueue *)hQueue.pDrvPrivate;
    A740D12Resource *dst   = (A740D12Resource *)hDst.pDrvPrivate;
    A740D12Resource *src   = (A740D12Resource *)hSrc.pDrvPrivate;
    if (!q || !q->vkQueue || !dst || !dst->vkRes || !src || !src->vkRes ||
        !pDstCoord || !pSrcCoord || !pSize) return;

    A740D12TileCoord dc = { pDstCoord->X, pDstCoord->Y, pDstCoord->Z, pDstCoord->Subresource };
    A740D12TileCoord sc = { pSrcCoord->X, pSrcCoord->Y, pSrcCoord->Z, pSrcCoord->Subresource };
    A740D12TileRegionSize rs = { pSize->NumTiles, pSize->UseBox ? 1u : 0u, pSize->Width, pSize->Height, pSize->Depth };
    EnterCriticalSection(&q->submitLock);
    A740Vkd3dQueueCopyTileMappings(q->vkQueue, dst->vkRes, &dc, src->vkRes, &sc, &rs, (uint32_t)Flags);
    q->hasUnbridgedVkWork = true;
    LeaveCriticalSection(&q->submitLock);
}

static VOID APIENTRY D12SignalFence(
    D3D12DDI_HCOMMANDQUEUE hQueue, D3D12DDIARG_FENCE_OPERATION *pOp)
{
    A740D12CommandQueue *q = (A740D12CommandQueue *)hQueue.pDrvPrivate;
    if (!q || !q->dev || !pOp) return;
    pOp->PhysicalAdapterMask = 1U;
    A740D12Fence *f = (A740D12Fence *)pOp->Fence.pDrvPrivate;
    if (!f) return;
    EnterCriticalSection(&q->submitLock);
    if (q->vkQueue && f->vkFence) {
        if (q->hasFenceBridge) {
            /* With FenceBridge active, dxgkrnl already orders monitored fence signals on
             * q->hWddmCtx behind q->doneFence; bridge any unbridged sparse tile work and
             * signal the vkd3d fence asynchronously without stalling the CPU. */
            if (q->hasUnbridgedVkWork) {
                UINT64 val = q->submitted + 1ULL;
                A740Vkd3dQueueSignalAsync(q->vkQueue, q->execFence, val);
                A740QueueRetireAfter(q, val);
                q->hasUnbridgedVkWork = false;
                AcquireSRWLockExclusive(&q->lock);
                q->submitted = val;
                ReleaseSRWLockExclusive(&q->lock);
                SetEvent(q->wakeEvent);
            }
            A740Vkd3dQueueSignalAsync(q->vkQueue, f->vkFence, pOp->Value);
        } else {
            int hasRb = (InterlockedCompareExchange(&q->dev->readbackHeapCount, 0, 0) > 0) ? 1 : 0;
            A740Vkd3dQueueSignal(q->vkQueue, f->vkFence, pOp->Value, hasRb);
        }
    }
    if (f->valPtr) *f->valPtr = pOp->Value;
    f->fallbackVal = pOp->Value;
    LeaveCriticalSection(&q->submitLock);
}

static VOID APIENTRY D12WaitForFence(
    D3D12DDI_HCOMMANDQUEUE hQueue, D3D12DDIARG_FENCE_OPERATION *pOp)
{
    A740D12CommandQueue *q = (A740D12CommandQueue *)hQueue.pDrvPrivate;
    if (!pOp) return;
    pOp->PhysicalAdapterMask = 1U;
    if (!q || !q->vkQueue) return;
    A740D12Fence *f = (A740D12Fence *)pOp->Fence.pDrvPrivate;
    if (f && f->vkFence) {
        EnterCriticalSection(&q->submitLock);
        A740Vkd3dQueueWait(q->vkQueue, f->vkFence, pOp->Value);
        LeaveCriticalSection(&q->submitLock);
    }
}

/* ============================================================================
 * D3D12 Command List 3D Functions (0040) -> Upstream vkd3d-proton
 * ============================================================================ */

static VOID APIENTRY D12CloseCommandList(D3D12DDI_HCOMMANDLIST hCl) {
    A740D12CommandList *cl = (A740D12CommandList *)hCl.pDrvPrivate;
    if (!cl) return;
    if (!cl->vkCl) {
        A740SetCmdListError(cl, E_INVALIDARG);
        return;
    }
    if (A740Vkd3dCmdListClose(cl->vkCl) != 0)
        A740SetCmdListError(cl, E_FAIL);
    cl->closed = true;
}

static VOID APIENTRY D12ResetCmdList_0040(
    D3D12DDI_HCOMMANDLIST hCl, const D3D12DDIARG_RESETCOMMANDLIST_0040 *pArgs)
{
    A740D12CommandList *cl = (A740D12CommandList *)hCl.pDrvPrivate;
    if (!cl) return;
    cl->synchronousPresent = false;
    if (!cl->dev || !cl->vkCl) {
        A740SetCmdListError(cl, E_INVALIDARG);
        return;
    }

    A740Vkd3dAllocator *alloc = NULL;
    if (pArgs && pArgs->hDrvCommandRecorder.pDrvPrivate) {
        A740D12CommandRecorder *rec = (A740D12CommandRecorder *)pArgs->hDrvCommandRecorder.pDrvPrivate;
        if (rec && rec->pool) {
            uint32_t idx = (cl->clType < 4u) ? cl->clType : 0u;
            if (!rec->pool->allocs[idx] && cl->dev->vk)
                rec->pool->allocs[idx] = A740Vkd3dAllocatorCreate(cl->dev->vk, idx);
            alloc = rec->pool->allocs[idx];
        }
    }
    if (!alloc) {
        if (!cl->fallbackAlloc && cl->dev->vk)
            cl->fallbackAlloc = A740Vkd3dAllocatorCreate(cl->dev->vk, cl->clType);
        alloc = cl->fallbackAlloc;
    }

    if (!alloc) {
        A740SetCmdListError(cl, E_INVALIDARG);
        return;
    }
    if (A740Vkd3dCmdListReset(cl->vkCl, alloc, NULL) != 0) {
        A740SetCmdListError(cl, E_FAIL);
        return;
    }

    cl->closed        = false;
    cl->drawCount     = 0;
    cl->dispatchCount = 0;
    cl->barrierCount  = 0;
    cl->clearCount    = 0;
    cl->copyCount     = 0;
}

static VOID APIENTRY D12DrawInstanced(
    D3D12DDI_HCOMMANDLIST hCl, UINT VertexCountPerInstance, UINT InstanceCount,
    UINT StartVertexLocation, UINT StartInstanceLocation)
{
    A740D12CommandList *cl = (A740D12CommandList *)hCl.pDrvPrivate;
    if (!cl || !cl->vkCl) return;
    A740Vkd3dCmdDraw(cl->vkCl, VertexCountPerInstance, InstanceCount, StartVertexLocation, StartInstanceLocation);
    cl->drawCount++;
}

static VOID APIENTRY D12DrawIndexedInstanced(
    D3D12DDI_HCOMMANDLIST hCl, UINT IndexCountPerInstance, UINT InstanceCount,
    UINT StartIndexLocation, INT BaseVertexLocation, UINT StartInstanceLocation)
{
    A740D12CommandList *cl = (A740D12CommandList *)hCl.pDrvPrivate;
    if (!cl || !cl->vkCl) return;
    A740Vkd3dCmdDrawIndexed(cl->vkCl, IndexCountPerInstance, InstanceCount,
                            StartIndexLocation, BaseVertexLocation, StartInstanceLocation);
    cl->drawCount++;
}

static VOID APIENTRY D12Dispatch(D3D12DDI_HCOMMANDLIST hCl, UINT gx, UINT gy, UINT gz) {
    A740D12CommandList *cl = (A740D12CommandList *)hCl.pDrvPrivate;
    if (!cl || !cl->vkCl) return;
    A740Vkd3dCmdDispatch(cl->vkCl, gx, gy, gz);
    cl->dispatchCount++;
}

static VOID APIENTRY D12ClearUavUint(
    D3D12DDI_HCOMMANDLIST hCl, D3D12DDI_GPU_DESCRIPTOR_HANDLE GpuH, D3D12DDI_CPU_DESCRIPTOR_HANDLE CpuH,
    D3D12DDI_HRESOURCE hRes, const UINT Vals[4], UINT NumRects, const D3D12DDI_RECT *pRects)
{
    A740D12CommandList *cl = (A740D12CommandList *)hCl.pDrvPrivate;
    A740D12Resource *res   = (A740D12Resource *)hRes.pDrvPrivate;
    if (cl && cl->vkCl && res && res->vkRes && Vals) {
        A740Vkd3dCmdClearUavUint(cl->vkCl, GpuH.ptr, (uint64_t)(uintptr_t)CpuH.ptr, res->vkRes,
                                 Vals, NumRects, (const A740D12Rect *)pRects);
        cl->clearCount++;
    }
}

static VOID APIENTRY D12ClearUavFloat(
    D3D12DDI_HCOMMANDLIST hCl, D3D12DDI_GPU_DESCRIPTOR_HANDLE GpuH, D3D12DDI_CPU_DESCRIPTOR_HANDLE CpuH,
    D3D12DDI_HRESOURCE hRes, const FLOAT Vals[4], UINT NumRects, const D3D12DDI_RECT *pRects)
{
    A740D12CommandList *cl = (A740D12CommandList *)hCl.pDrvPrivate;
    A740D12Resource *res   = (A740D12Resource *)hRes.pDrvPrivate;
    if (cl && cl->vkCl && res && res->vkRes && Vals) {
        A740Vkd3dCmdClearUavFloat(cl->vkCl, GpuH.ptr, (uint64_t)(uintptr_t)CpuH.ptr, res->vkRes,
                                  Vals, NumRects, (const A740D12Rect *)pRects);
        cl->clearCount++;
    }
}

static VOID APIENTRY D12ClearRenderTargetView(
    D3D12DDI_HCOMMANDLIST hCl, D3D12DDI_CPU_DESCRIPTOR_HANDLE Rtv, const FLOAT Color[4],
    UINT NumRects, const D3D12DDI_RECT *pRects)
{
    A740D12CommandList *cl = (A740D12CommandList *)hCl.pDrvPrivate;
    if (cl && cl->vkCl && Rtv.ptr && Color) {
        A740Vkd3dCmdClearRtv(cl->vkCl, (uint64_t)(uintptr_t)Rtv.ptr, Color,
                             NumRects, (const A740D12Rect *)pRects);
        cl->clearCount++;
    }
}

static VOID APIENTRY D12ClearDepthStencilView(
    D3D12DDI_HCOMMANDLIST hCl, D3D12DDI_CPU_DESCRIPTOR_HANDLE Dsv, UINT ClearFlags,
    FLOAT Depth, UINT8 Stencil, UINT NumRects, const D3D12DDI_RECT *pRects)
{
    A740D12CommandList *cl = (A740D12CommandList *)hCl.pDrvPrivate;
    if (cl && cl->vkCl && Dsv.ptr) {
        A740Vkd3dCmdClearDsv(cl->vkCl, (uint64_t)(uintptr_t)Dsv.ptr, ClearFlags, Depth, Stencil,
                             NumRects, (const A740D12Rect *)pRects);
        cl->clearCount++;
    }
}

static VOID APIENTRY D12DiscardResource(
    D3D12DDI_HCOMMANDLIST hCl, D3D12DDI_HRESOURCE hRes, const D3D12DDIARG_DISCARD_RESOURCE_0003 *pReg)
{
    A740D12CommandList *cl = (A740D12CommandList *)hCl.pDrvPrivate;
    A740D12Resource *res   = (A740D12Resource *)hRes.pDrvPrivate;
    if (!cl || !cl->vkCl || !res || !res->vkRes) return;
    if (pReg) {
        A740Vkd3dCmdDiscardResource(cl->vkCl, res->vkRes, pReg->NumRects,
                                    (const A740D12Rect *)pReg->pRects,
                                    pReg->FirstSubresource, pReg->NumSubresources, 1);
    } else {
        A740Vkd3dCmdDiscardResource(cl->vkCl, res->vkRes, 0, NULL, 0, 0, 0);
    }
}

static void A740DxgiFormatBlockDim(DXGI_FORMAT fmt, UINT *outBw, UINT *outBh) {
    switch (fmt) {
    case DXGI_FORMAT_BC1_TYPELESS:
    case DXGI_FORMAT_BC1_UNORM:
    case DXGI_FORMAT_BC1_UNORM_SRGB:
    case DXGI_FORMAT_BC2_TYPELESS:
    case DXGI_FORMAT_BC2_UNORM:
    case DXGI_FORMAT_BC2_UNORM_SRGB:
    case DXGI_FORMAT_BC3_TYPELESS:
    case DXGI_FORMAT_BC3_UNORM:
    case DXGI_FORMAT_BC3_UNORM_SRGB:
    case DXGI_FORMAT_BC4_TYPELESS:
    case DXGI_FORMAT_BC4_UNORM:
    case DXGI_FORMAT_BC4_SNORM:
    case DXGI_FORMAT_BC5_TYPELESS:
    case DXGI_FORMAT_BC5_UNORM:
    case DXGI_FORMAT_BC5_SNORM:
    case DXGI_FORMAT_BC6H_TYPELESS:
    case DXGI_FORMAT_BC6H_UF16:
    case DXGI_FORMAT_BC6H_SF16:
    case DXGI_FORMAT_BC7_TYPELESS:
    case DXGI_FORMAT_BC7_UNORM:
    case DXGI_FORMAT_BC7_UNORM_SRGB:
        *outBw = 4u;
        *outBh = 4u;
        return;
    case DXGI_FORMAT_R8G8_B8G8_UNORM:
    case DXGI_FORMAT_G8R8_G8B8_UNORM:
    case DXGI_FORMAT_YUY2:
        *outBw = 2u;
        *outBh = 1u;
        return;
    default:
        *outBw = 1u;
        *outBh = 1u;
        return;
    }
}

static bool FillCopyLocation(A740D12TexCopyLoc *out, const D3D12DDIARG_BUFFER_PLACEMENT *pPl,
                             D3D12DDIARG_PLACED_RESOURCE loc)
{
    memset(out, 0, sizeof(*out));
    if (!pPl) return false;
    A740D12Resource *r = (A740D12Resource *)pPl->BaseAddress.UMD.hResource.pDrvPrivate;
    out->res = r ? r->vkRes : NULL;
    if (loc.Layout == D3D12DDI_RL_SELECT_SUBRESOURCE) {
        out->isSubresourceIndex = 1u;
        out->subresourceIndex   = (uint32_t)pPl->BaseAddress.UMD.Offset;
        return true;
    } else if (loc.Layout == D3D12DDI_RL_PLACED_VIRTUAL_SUBRESOURCE_PITCHED && loc.pLayout) {
        const D3D12DDIARG_VIRTUAL_SUBRESOURCE_PITCHED_LAYOUT *v =
            (const D3D12DDIARG_VIRTUAL_SUBRESOURCE_PITCHED_LAYOUT *)loc.pLayout;
        UINT bw = 1u, bh = 1u;
        A740DxgiFormatBlockDim(v->Format, &bw, &bh);
        out->isSubresourceIndex = 0u;
        out->placedOffset       = pPl->BaseAddress.UMD.Offset;
        out->format             = (uint32_t)v->Format;
        out->width              = v->PhysicalWidth * bw;
        out->height             = v->PhysicalHeight * bh;
        out->depth              = v->PhysicalDepth ? v->PhysicalDepth : 1u;
        out->rowPitch           = v->Pitch;
        return true;
    } else if (loc.Layout == D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED && loc.pLayout) {
        const D3D12DDIARG_PHYSICAL_SUBRESOURCE_PITCHED_LAYOUT *p =
            (const D3D12DDIARG_PHYSICAL_SUBRESOURCE_PITCHED_LAYOUT *)loc.pLayout;
        /* WDDM PHYSICAL_SUBRESOURCE_PITCHED_LAYOUT encodes Width/Height in block units
         * (e.g. 4x4 blocks for BC1-BC7, 2x1 for YUY2/R8G8_B8G8/G8R8_G8B8), while
         * D3D12_SUBRESOURCE_FOOTPRINT expects texels. */
        UINT bw = 1u, bh = 1u;
        A740DxgiFormatBlockDim(p->Format, &bw, &bh);
        out->isSubresourceIndex = 0u;
        out->placedOffset       = pPl->BaseAddress.UMD.Offset;
        out->format             = (uint32_t)p->Format;
        out->width              = p->PhysicalWidth * bw;
        out->height             = p->PhysicalHeight * bh;
        out->depth              = p->PhysicalDepth ? p->PhysicalDepth : 1u;
        out->rowPitch           = p->Pitch;
        return true;
    }
    return false;
}

static VOID APIENTRY D12CopyTextureRegion(
    D3D12DDI_HCOMMANDLIST hCl,
    const D3D12DDIARG_BUFFER_PLACEMENT *pDst, D3D12DDIARG_PLACED_RESOURCE DstLoc, UINT DstX, UINT DstY, UINT DstZ,
    const D3D12DDIARG_BUFFER_PLACEMENT *pSrc, D3D12DDIARG_PLACED_RESOURCE SrcLoc, const D3D12DDI_BOX *pBox)
{
    A740D12CommandList *cl = (A740D12CommandList *)hCl.pDrvPrivate;
    if (!cl || !cl->vkCl || !pDst || !pSrc) return;
    A740D12TexCopyLoc dl, sl;
    if (!FillCopyLocation(&dl, pDst, DstLoc) || !FillCopyLocation(&sl, pSrc, SrcLoc)) {
        A740SetCmdListError(cl, E_INVALIDARG);
        return;
    }
    if (!dl.res || !sl.res) {
        A740SetCmdListError(cl, E_INVALIDARG);
        return;
    }
    A740NoteGpuTextureWrite((A740D12Resource *)pDst->BaseAddress.UMD.hResource.pDrvPrivate);
    A740D12Box box;
    if (pBox) {
        box.left = pBox->Left; box.top = pBox->Top; box.front = pBox->Front;
        box.right = pBox->Right; box.bottom = pBox->Bottom; box.back = pBox->Back;
    }
    A740Vkd3dCmdCopyTextureRegion(cl->vkCl, &dl, DstX, DstY, DstZ, &sl, pBox ? &box : NULL);
    cl->copyCount++;
}

static VOID APIENTRY D12ResourceCopy(D3D12DDI_HCOMMANDLIST hCl, D3D12DDI_HRESOURCE hDst, D3D12DDI_HRESOURCE hSrc) {
    A740D12CommandList *cl = (A740D12CommandList *)hCl.pDrvPrivate;
    A740D12Resource *dst   = (A740D12Resource *)hDst.pDrvPrivate;
    A740D12Resource *src   = (A740D12Resource *)hSrc.pDrvPrivate;
    if (cl && cl->vkCl && dst && dst->vkRes && src && src->vkRes) {
        A740NoteGpuTextureWrite(dst);
        A740Vkd3dCmdCopyResource(cl->vkCl, dst->vkRes, src->vkRes);
        cl->copyCount++;
    }
}

static VOID APIENTRY D12CopyTiles(
    D3D12DDI_HCOMMANDLIST hCl, D3D12DDI_HRESOURCE hTiledRes,
    const D3D12DDI_TILED_RESOURCE_COORDINATE *pCoord, const D3D12DDI_TILE_REGION_SIZE *pSize,
    D3D12DDI_HRESOURCE hBufRes, UINT64 BufOffset, D3D12DDI_TILE_COPY_FLAGS Flags)
{
    A740D12CommandList *cl = (A740D12CommandList *)hCl.pDrvPrivate;
    A740D12Resource *tRes  = (A740D12Resource *)hTiledRes.pDrvPrivate;
    A740D12Resource *bRes  = (A740D12Resource *)hBufRes.pDrvPrivate;
    if (cl && cl->vkCl && tRes && tRes->vkRes && bRes && bRes->vkRes && pCoord && pSize) {
        A740D12TileCoord c = { pCoord->X, pCoord->Y, pCoord->Z, pCoord->Subresource };
        A740D12TileRegionSize s = { pSize->NumTiles, pSize->UseBox ? 1u : 0u, pSize->Width, pSize->Height, pSize->Depth };
        A740Vkd3dCmdCopyTiles(cl->vkCl, tRes->vkRes, &c, &s, bRes->vkRes, BufOffset, (uint32_t)Flags);
        cl->copyCount++;
    }
}

static VOID APIENTRY D12CopyBufferRegion(
    D3D12DDI_HCOMMANDLIST hCl, D3D12DDIARG_BUFFER_PLACEMENT Dst, D3D12DDIARG_BUFFER_PLACEMENT Src, UINT64 NumBytes)
{
    A740D12CommandList *cl = (A740D12CommandList *)hCl.pDrvPrivate;
    A740D12Resource *dst   = (A740D12Resource *)Dst.BaseAddress.UMD.hResource.pDrvPrivate;
    A740D12Resource *src   = (A740D12Resource *)Src.BaseAddress.UMD.hResource.pDrvPrivate;
    if (cl && cl->vkCl && dst && dst->vkRes && src && src->vkRes) {
        A740Vkd3dCmdCopyBufferRegion(cl->vkCl,
                                     dst->vkRes, Dst.BaseAddress.UMD.Offset,
                                     src->vkRes, Src.BaseAddress.UMD.Offset, NumBytes);
        cl->copyCount++;
    }
}

static VOID APIENTRY D12ResolveSubresource(
    D3D12DDI_HCOMMANDLIST hCl, D3D12DDI_HRESOURCE hDst, UINT DstSub,
    D3D12DDI_HRESOURCE hSrc, UINT SrcSub, DXGI_FORMAT fmt)
{
    A740D12CommandList *cl = (A740D12CommandList *)hCl.pDrvPrivate;
    A740D12Resource *dst   = (A740D12Resource *)hDst.pDrvPrivate;
    A740D12Resource *src   = (A740D12Resource *)hSrc.pDrvPrivate;
    if (cl && cl->vkCl && dst && dst->vkRes && src && src->vkRes) {
        A740NoteGpuTextureWrite(dst);
        A740Vkd3dCmdResolveSubresource(cl->vkCl, dst->vkRes, DstSub, src->vkRes, SrcSub, (uint32_t)fmt);
        cl->copyCount++;
    }
}

static VOID APIENTRY D12ResolveSubresourceRegion_0027(
    D3D12DDI_HCOMMANDLIST hCl, D3D12DDI_HRESOURCE hDst, UINT DstSub, UINT DstX, UINT DstY,
    D3D12DDI_HRESOURCE hSrc, UINT SrcSub, D3D12DDI_RECT *pSrcRect, DXGI_FORMAT fmt, D3D12DDI_RESOLVE_MODE mode)
{
    A740D12CommandList *cl = (A740D12CommandList *)hCl.pDrvPrivate;
    A740D12Resource *dst   = (A740D12Resource *)hDst.pDrvPrivate;
    A740D12Resource *src   = (A740D12Resource *)hSrc.pDrvPrivate;
    if (cl && cl->vkCl && dst && dst->vkRes && src && src->vkRes) {
        A740NoteGpuTextureWrite(dst);
        A740Vkd3dCmdResolveSubresourceRegion(cl->vkCl, dst->vkRes, DstSub, DstX, DstY,
                                             src->vkRes, SrcSub, (const A740D12Rect *)pSrcRect,
                                             (uint32_t)fmt, (uint32_t)mode);
        cl->copyCount++;
    }
}

static VOID APIENTRY D12ExecuteBundle(D3D12DDI_HCOMMANDLIST hCl, D3D12DDI_HCOMMANDLIST hBundle) {
    A740D12CommandList *cl = (A740D12CommandList *)hCl.pDrvPrivate;
    A740D12CommandList *bd = (A740D12CommandList *)hBundle.pDrvPrivate;
    if (cl && cl->vkCl && bd && bd->vkCl) {
        A740Vkd3dCmdExecuteBundle(cl->vkCl, bd->vkCl);
        cl->drawCount += bd->drawCount;
    }
}

static VOID APIENTRY D12ExecuteIndirect(
    D3D12DDI_HCOMMANDLIST hCl, D3D12DDI_HCOMMANDSIGNATURE hSig, UINT MaxCommandCount,
    D3D12DDIARG_BUFFER_PLACEMENT ArgBuf, D3D12DDIARG_BUFFER_PLACEMENT CountBuf)
{
    A740D12CommandList *cl  = (A740D12CommandList *)hCl.pDrvPrivate;
    A740D12CmdSigObj *sig   = (A740D12CmdSigObj *)hSig.pDrvPrivate;
    A740D12Resource *argRes = (A740D12Resource *)ArgBuf.BaseAddress.UMD.hResource.pDrvPrivate;
    A740D12Resource *cntRes = (A740D12Resource *)CountBuf.BaseAddress.UMD.hResource.pDrvPrivate;
    if (cl && cl->vkCl && sig && sig->vk && argRes && argRes->vkRes) {
        A740Vkd3dCmdExecuteIndirect(cl->vkCl, sig->vk, MaxCommandCount,
                                    argRes->vkRes, ArgBuf.BaseAddress.UMD.Offset,
                                    cntRes ? cntRes->vkRes : NULL, CountBuf.BaseAddress.UMD.Offset);
        cl->drawCount++;
    }
}

static VOID APIENTRY D12ResourceBarrier_0022(
    D3D12DDI_HCOMMANDLIST hCl, UINT Count, const D3D12DDIARG_RESOURCE_BARRIER_0022 *pBarriers)
{
    A740D12CommandList *cl = (A740D12CommandList *)hCl.pDrvPrivate;
    if (!cl || !cl->vkCl || Count == 0 || !pBarriers) return;

    A740D12Barrier stackArr[16];
    A740D12Barrier *arr = (Count <= 16U)
        ? stackArr
        : (A740D12Barrier *)calloc(Count, sizeof(*arr));
    if (!arr) {
        A740SetCmdListError(cl, E_OUTOFMEMORY);
        return;
    }

    UINT n = 0;
    for (UINT i = 0; i < Count; i++) {
        A740D12Barrier &b = arr[n];
        memset(&b, 0, sizeof(b));
        b.flags = (uint32_t)(pBarriers[i].Flags & (D3D12DDI_RESOURCE_BARRIER_FLAG_BEGIN_ONLY |
                                                   D3D12DDI_RESOURCE_BARRIER_FLAG_END_ONLY));
        if (pBarriers[i].Type == D3D12DDI_RESOURCE_BARRIER_TYPE_TRANSITION) {
            A740D12Resource *r = (A740D12Resource *)pBarriers[i].Transition.hResource.pDrvPrivate;
            if (r) {
                r->state      = pBarriers[i].Transition.StateAfter;
                b.type        = 0u;
                b.res         = r->vkRes;
                b.subresource = pBarriers[i].Transition.Subresource;
                b.stateBefore = (uint32_t)pBarriers[i].Transition.StateBefore;
                b.stateAfter  = (uint32_t)pBarriers[i].Transition.StateAfter;
                n++;
            }
        } else if (pBarriers[i].Type == D3D12DDI_RESOURCE_BARRIER_TYPE_UAV) {
            A740D12Resource *r = (A740D12Resource *)pBarriers[i].UAV.hResource.pDrvPrivate;
            b.type = 2u;
            b.res  = r ? r->vkRes : NULL;
            n++;
        } else if (pBarriers[i].Type == D3D12DDI_RESOURCE_BARRIER_TYPE_0022_RANGED) {
            if (!(pBarriers[i].Flags & D3D12DDI_RESOURCE_BARRIER_FLAG_0022_ALIASING))
                continue;
            A740D12Resource *r = (A740D12Resource *)pBarriers[i].Ranged.hResource.pDrvPrivate;
            b.type      = 1u; /* Aliasing */
            b.flags     = 0u;
            b.beforeRes = NULL;
            b.res       = r ? r->vkRes : NULL;
            n++;
        } else if (pBarriers[i].Type == D3D12DDI_RESOURCE_BARRIER_TYPE_ALIASING) {
            b.type      = 1u;
            b.flags     = 0u;
            b.beforeRes = NULL;
            b.res       = NULL;
            n++;
        }
    }

    if (n > 0)
        A740Vkd3dCmdResourceBarrier(cl->vkCl, n, arr);
    if (arr != stackArr) free(arr);
    cl->barrierCount += Count;
}

static VOID APIENTRY D12ClBlt(D3D12DDI_HCOMMANDLIST, const D3D12DDIARG_BLT *) {}

static VOID APIENTRY D12ClPresent_0028(
    D3D12DDI_HCOMMANDLIST hCl, D3D12DDI_HCOMMANDQUEUE hQueue,
    const D3D12DDIARG_PRESENT_0001 *pPres, D3D12DDI_PRESENT_0028 *pOut)
{
    static volatile LONG s_PresLog = 0;
    if (!pOut) return;
    memset(pOut, 0, sizeof(*pOut));

    A740D12CommandList *cl = (A740D12CommandList *)hCl.pDrvPrivate;
    A740D12CommandQueue *q = (A740D12CommandQueue *)hQueue.pDrvPrivate;
    A740D12Device *dev     = cl ? cl->dev : (q ? q->dev : NULL);

    if (!pPres || pPres->SurfacesToPresent != 1 || !pPres->phSurfacesToPresent) {
        if (cl) A740SetCmdListError(cl, E_INVALIDARG);
        else    A740SetDeviceError(dev, E_INVALIDARG);
        return;
    }

    if (pPres->hDstResource.pDrvPrivate) {
        A740D12Resource *dst = (A740D12Resource *)pPres->hDstResource.pDrvPrivate;
        if (dst) {
            pOut->hDstAllocation = dst->kmtAlloc
                ? dst->kmtAlloc
                : (dst->heap ? dst->heap->bo.hWddmAlloc : 0U);
        }
    }

    A740D12Resource *src = (A740D12Resource *)pPres->phSurfacesToPresent[0].hSurface.pDrvPrivate;
    D3DKMT_HANDLE srcAlloc = src
        ? (src->kmtAlloc ? src->kmtAlloc : (src->heap ? src->heap->bo.hWddmAlloc : 0U))
        : 0U;
    bool usedShadow = false;

    /* Non-primary blt Present (e.g. 9On12 blt backbuffers or UBWC optimal shared textures):
     * lazily allocate a direct linear KMT shadow surface, record CopyResource on hCl,
     * set AddedGpuWork = TRUE, and mark synchronousPresent so ECL retires before dxgkrnl Present. */
    if (src && (srcAlloc == 0U || src->isOptimalExternal)) {
        if (pPres->phSurfacesToPresent[0].SubResourceIndex != 0 ||
            pPres->hDstResource.pDrvPrivate != NULL ||
            src->type != D3D12DDI_RT_TEXTURE2D ||
            src->sampleCount != 1U || src->depthOrArray != 1U || src->mipLevels != 1U ||
            !A740IsLinearExternalFormat(src->format) ||
            !cl || !cl->vkCl || !dev || !dev->vk || !src->vkRes) {
            D12Log("D12 Present Shadow UNSUP: src=%p type=%u %llux%u fmt=%u mips=%u arr=%u smp=%u sub=%u\n",
                   (void *)src, (unsigned)src->type, (unsigned long long)src->width, src->height,
                   (unsigned)src->format, (unsigned)src->mipLevels, (unsigned)src->depthOrArray,
                   src->sampleCount, pPres->phSurfacesToPresent[0].SubResourceIndex);
            A740SetDeviceError(dev, E_NOTIMPL);
            return;
        }
        if (!src->presentShadow) {
            A740D12Resource *shadow = (A740D12Resource *)calloc(1, sizeof(*shadow));
            if (!shadow) {
                A740SetDeviceError(dev, E_OUTOFMEMORY);
                return;
            }
            shadow->dev          = dev;
            shadow->hRTResource  = src->hRTResource;
            shadow->type         = D3D12DDI_RT_TEXTURE2D;
            shadow->width        = src->width;
            shadow->height       = src->height;
            shadow->depthOrArray = 1U;
            shadow->mipLevels    = 1U;
            shadow->sampleCount  = 1U;
            shadow->format       = src->format;

            A740D12ResourceDesc srd;
            memset(&srd, 0, sizeof(srd));
            srd.dimension    = 3u; /* TEXTURE2D */
            srd.width        = src->width;
            srd.height       = src->height;
            srd.depthOrArray = 1u;
            srd.mipLevels    = 1u;
            srd.format       = (uint32_t)src->format;
            srd.sampleCount  = 1u;
            srd.d3d12Flags   = 0x01u; /* ALLOW_RENDER_TARGET */
            srd.initialState = A740_D12_STATE_COMMON;

            HRESULT hrSh = A740CreateLinearExternalRes(dev, shadow, src->hRTResource.handle, &srd, true);
            if (FAILED(hrSh)) {
                D12Log("D12 Present Shadow CREATE FAIL: %llux%u fmt=%u hr=0x%08lx\n",
                       (unsigned long long)src->width, src->height, (unsigned)src->format,
                       (unsigned long)hrSh);
                free(shadow);
                A740SetDeviceError(dev, hrSh);
                return;
            }
            src->presentShadow = shadow;
            D12Log("D12 Present Shadow OK: src=%p shadow=%p %llux%u fmt=%u pitch=%u gem=%u alloc=0x%x\n",
                   (void *)src, (void *)shadow, (unsigned long long)shadow->width, shadow->height,
                   (unsigned)shadow->format, shadow->rowPitch, shadow->gemName, (unsigned)shadow->kmtAlloc);
        }

        A740D12Resource *shadow = src->presentShadow;
        A740D12Barrier bar[2];
        memset(bar, 0, sizeof(bar));
        bar[0].type        = 0u;
        bar[0].res         = src->vkRes;
        bar[0].subresource = A740_D12_ALL_SUBRESOURCES;
        bar[0].stateBefore = A740_D12_STATE_PRESENT;
        bar[0].stateAfter  = A740_D12_STATE_COPY_SOURCE;
        bar[1].type        = 0u;
        bar[1].res         = shadow->vkRes;
        bar[1].subresource = A740_D12_ALL_SUBRESOURCES;
        bar[1].stateBefore = A740_D12_STATE_COMMON;
        bar[1].stateAfter  = A740_D12_STATE_COPY_DEST;
        A740Vkd3dCmdResourceBarrier(cl->vkCl, 2, bar);
        A740Vkd3dCmdCopyResource(cl->vkCl, shadow->vkRes, src->vkRes);
        bar[0].stateBefore = A740_D12_STATE_COPY_SOURCE;
        bar[0].stateAfter  = A740_D12_STATE_PRESENT;
        bar[1].stateBefore = A740_D12_STATE_COPY_DEST;
        bar[1].stateAfter  = A740_D12_STATE_COMMON;
        A740Vkd3dCmdResourceBarrier(cl->vkCl, 2, bar);

        cl->copyCount++;
        cl->synchronousPresent = true;
        pOut->AddedGpuWork     = TRUE;
        src                    = shadow;
        srcAlloc               = shadow->kmtAlloc;
        usedShadow             = true;
    }

    HANDLE ctx = q ? q->hWddmCtx : NULL;
    if (!src || !srcAlloc || !ctx) {
        D12Log("D12 Present ERR: src=%p alloc=0x%x ctx=%p\n",
               (void *)src, (unsigned)srcAlloc, (void *)ctx);
        A740SetDeviceError(dev, E_INVALIDARG);
        return;
    }

    LONG presIdx = InterlockedIncrement(&s_PresLog);
    int zcRc = 0;
    A740D12PresentDiag diag;
    memset(&diag, 0, sizeof(diag));

    /* Modern windowed DXGI Flip-Model Presents arrive with Flags.Blt=1, Flags.Flip=0,
     * hDstResource==NULL on direct linear primaries (e.g. fl=0x31). With FenceBridge active,
     * dxgkrnl already orders DWM composition behind q->doneFence on q->hWddmCtx, so only
     * synchronously drain when an explicit destination surface (true Blt-to-dst) is provided. */
    bool hasExplicitDst = (pPres->hDstResource.pDrvPrivate != NULL);
    bool needSyncWait   = !usedShadow && hasExplicitDst;

    if (!src->isDirectLinear) {
        /* Legacy fallback primary (only if direct linear external allocation was unavailable) */
        if (q && q->hasFenceBridge)
            A740QueueWaitRetired(q, 5000U);
        if (dev && dev->vk && src->vkRes) {
            zcRc = A740Vkd3dPresentZeroCopy(dev->vk, q->vkQueue, src->vkRes,
                                            (presIdx <= 5) ? &diag : NULL);
        }
    } else if (needSyncWait) {
        if (q && q->hasFenceBridge)
            A740QueueWaitRetired(q, 5000U);
        else if (dev && dev->vk)
            A740Vkd3dDeviceWaitIdle(dev->vk);
    } else if (q && !q->hasFenceBridge && dev && dev->vk) {
        A740Vkd3dDeviceWaitIdle(dev->vk);
    }

    pOut->hContext                  = ctx;
    pOut->hSrcAllocation            = srcAlloc;
    pOut->BroadcastSrcAllocation[0] = srcAlloc;
    pOut->BackBufferMultiplicity    = 1;

    if (presIdx <= 5 || presIdx == 100 || presIdx == 150 || zcRc != 0) {
        if (src->isDirectLinear) {
            D12Log("D12 Present(direct): #%ld shadow=%d src=%p %ux%u pitch=%u gem=%u alloc=0x%x dst=0x%x ctx=%p fl=0x%x\n",
                   (long)presIdx, usedShadow ? 1 : 0, (void *)src,
                   (unsigned)src->width, src->height, src->rowPitch, src->gemName,
                   (unsigned)pOut->hSrcAllocation, (unsigned)pOut->hDstAllocation,
                   (void *)pOut->hContext, (unsigned)pPres->Flags.Value);
        } else {
            D12Log("D12 Present(legacy): #%ld rc=%d src=%p %ux%u alloc=0x%x dst=0x%x ctx=%p fl=0x%x "
                   "lay=%u->%u vkFmt=%u vr=%d/%d rgbNZ=%u/%u px=%08x/%08x/%08x/%08x\n",
                   (long)presIdx, zcRc, (void *)src,
                   (unsigned)src->width, src->height,
                   (unsigned)pOut->hSrcAllocation, (unsigned)pOut->hDstAllocation,
                   (void *)pOut->hContext, (unsigned)pPres->Flags.Value,
                   diag.curLayout, diag.restoreLayout, diag.vkFmt,
                   (int)diag.submitVr, (int)diag.waitVr,
                   diag.nonZeroRgbCount, diag.sampledCount,
                   diag.px[0], diag.px[1], diag.px[2], diag.px[3]);
        }
    }
}

static VOID APIENTRY D12ClPresent_0051(
    D3D12DDI_HCOMMANDLIST hCl, D3D12DDI_HCOMMANDQUEUE hQueue,
    const D3D12DDIARG_PRESENT_0001 *pPres, D3D12DDI_PRESENT_0051 *pOut,
    D3D12DDI_PRESENT_CONTEXTS_0051 *pContexts, D3D12DDI_PRESENT_HWQUEUES_0051 *pHwQueues)
{
    static volatile LONG s_Pres51Log = 0;
    if (InterlockedIncrement(&s_Pres51Log) <= 5) {
        D12Log("D12 ClPresent_0051: enter cl=%p q=%p pPres=%p fl=0x%x\n",
               hCl.pDrvPrivate, hQueue.pDrvPrivate, (const void *)pPres,
               pPres ? (unsigned)pPres->Flags.Value : 0u);
    }
    D3D12DDI_PRESENT_0028 oldOut;
    memset(&oldOut, 0, sizeof(oldOut));
    D12ClPresent_0028(hCl, hQueue, pPres, &oldOut);
    if (pOut) {
        memset(pOut, 0, sizeof(*pOut));
        pOut->BroadcastSrcAllocation[0] = oldOut.hSrcAllocation;
        pOut->BroadcastDstAllocation[0] = oldOut.hDstAllocation;
        UINT maxBc = (UINT)(sizeof(oldOut.BroadcastSrcAllocation) / sizeof(oldOut.BroadcastSrcAllocation[0]));
        UINT nBc   = (oldOut.BroadcastContextCount < maxBc) ? oldOut.BroadcastContextCount : maxBc;
        for (UINT i = 0; i < nBc; i++) {
            pOut->BroadcastSrcAllocation[i + 1] = oldOut.BroadcastSrcAllocation[i];
            pOut->BroadcastDstAllocation[i + 1] = oldOut.BroadcastDstAllocation[i];
        }
        pOut->AddedGpuWork              = oldOut.AddedGpuWork;
        pOut->BackBufferMultiplicity    = oldOut.BackBufferMultiplicity;
        pOut->SyncIntervalOverrideValid = oldOut.SyncIntervalOverrideValid;
        pOut->SyncIntervalOverride      = oldOut.SyncIntervalOverride;
    }
    if (pContexts) {
        memset(pContexts, 0, sizeof(*pContexts));
        pContexts->hContext              = oldOut.hContext;
        pContexts->BroadcastContextCount = oldOut.BroadcastContextCount;
        memcpy(pContexts->BroadcastContext, oldOut.BroadcastContext, sizeof(oldOut.BroadcastContext));
    }
    if (pHwQueues)
        memset(pHwQueues, 0, sizeof(*pHwQueues));
}

static VOID APIENTRY D12BeginQuery(D3D12DDI_HCOMMANDLIST hCl, D3D12DDI_HQUERYHEAP hQh, D3D12DDI_QUERY_TYPE Type, UINT Index) {
    A740D12CommandList *cl  = (A740D12CommandList *)hCl.pDrvPrivate;
    A740D12QueryHeapObj *qh = (A740D12QueryHeapObj *)hQh.pDrvPrivate;
    if (cl && cl->vkCl && qh && qh->vk)
        A740Vkd3dCmdBeginQuery(cl->vkCl, qh->vk, (uint32_t)Type, Index);
}
static VOID APIENTRY D12EndQuery(D3D12DDI_HCOMMANDLIST hCl, D3D12DDI_HQUERYHEAP hQh, D3D12DDI_QUERY_TYPE Type, UINT Index) {
    A740D12CommandList *cl  = (A740D12CommandList *)hCl.pDrvPrivate;
    A740D12QueryHeapObj *qh = (A740D12QueryHeapObj *)hQh.pDrvPrivate;
    if (cl && cl->vkCl && qh && qh->vk)
        A740Vkd3dCmdEndQuery(cl->vkCl, qh->vk, (uint32_t)Type, Index);
}
static VOID APIENTRY D12ResolveQueryData(
    D3D12DDI_HCOMMANDLIST hCl, D3D12DDI_HQUERYHEAP hQh, D3D12DDI_QUERY_TYPE Type, UINT StartIdx, UINT Count,
    D3D12DDI_HRESOURCE hDst, UINT64 DstOff)
{
    A740D12CommandList *cl  = (A740D12CommandList *)hCl.pDrvPrivate;
    A740D12QueryHeapObj *qh = (A740D12QueryHeapObj *)hQh.pDrvPrivate;
    A740D12Resource *dst    = (A740D12Resource *)hDst.pDrvPrivate;
    if (cl && cl->vkCl && qh && qh->vk && dst && dst->vkRes)
        A740Vkd3dCmdResolveQueryData(cl->vkCl, qh->vk, (uint32_t)Type, StartIdx, Count, dst->vkRes, DstOff);
}
static VOID APIENTRY D12SetPredication(
    D3D12DDI_HCOMMANDLIST hCl, D3D12DDI_HRESOURCE hBuf, UINT64 AlignedOffset, D3D12DDI_PREDICATION_OP Op)
{
    A740D12CommandList *cl = (A740D12CommandList *)hCl.pDrvPrivate;
    A740D12Resource *res   = (A740D12Resource *)hBuf.pDrvPrivate;
    if (cl && cl->vkCl)
        A740Vkd3dCmdSetPredication(cl->vkCl, res ? res->vkRes : NULL, AlignedOffset, (uint32_t)Op);
}
static VOID APIENTRY D12IaSetTopology(D3D12DDI_HCOMMANDLIST hCl, D3D12DDI_PRIMITIVE_TOPOLOGY t) {
    A740D12CommandList *cl = (A740D12CommandList *)hCl.pDrvPrivate;
    if (cl && cl->vkCl) A740Vkd3dCmdSetTopology(cl->vkCl, (uint32_t)t);
}
static VOID APIENTRY D12RsSetViewports(D3D12DDI_HCOMMANDLIST hCl, UINT n, const D3D12DDI_VIEWPORT *v) {
    A740D12CommandList *cl = (A740D12CommandList *)hCl.pDrvPrivate;
    if (cl && cl->vkCl && (n == 0u || v)) A740Vkd3dCmdSetViewports(cl->vkCl, n, (const A740D12Viewport *)v);
}
static VOID APIENTRY D12RsSetScissorRects(D3D12DDI_HCOMMANDLIST hCl, UINT n, const D3D12DDI_RECT *r) {
    A740D12CommandList *cl = (A740D12CommandList *)hCl.pDrvPrivate;
    if (cl && cl->vkCl && (n == 0u || r)) A740Vkd3dCmdSetScissors(cl->vkCl, n, (const A740D12Rect *)r);
}
static VOID APIENTRY D12OmSetBlendFactor(D3D12DDI_HCOMMANDLIST hCl, const FLOAT f[4]) {
    A740D12CommandList *cl = (A740D12CommandList *)hCl.pDrvPrivate;
    if (cl && cl->vkCl && f) A740Vkd3dCmdSetBlendFactor(cl->vkCl, f);
}
static VOID APIENTRY D12OmSetStencilRef(D3D12DDI_HCOMMANDLIST hCl, UINT ref) {
    A740D12CommandList *cl = (A740D12CommandList *)hCl.pDrvPrivate;
    if (cl && cl->vkCl) A740Vkd3dCmdSetStencilRef(cl->vkCl, ref);
}
static VOID APIENTRY D12OmSetFrontAndBackStencilRef(D3D12DDI_HCOMMANDLIST hCl, UINT FrontRef, UINT BackRef) {
    A740D12CommandList *cl = (A740D12CommandList *)hCl.pDrvPrivate;
    if (!cl) return;
    if (!cl->vkCl) {
        A740SetCmdListError(cl, E_INVALIDARG);
        return;
    }
    A740Vkd3dCmdSetFrontAndBackStencilRef(cl->vkCl, FrontRef, BackRef);
}
static VOID APIENTRY D12SetPipelineState(D3D12DDI_HCOMMANDLIST hCl, D3D12DDI_HPIPELINESTATE hPso) {
    A740D12CommandList *cl = (A740D12CommandList *)hCl.pDrvPrivate;
    A740D12PsoObj *pso     = (A740D12PsoObj *)hPso.pDrvPrivate;
    if (cl && cl->vkCl && pso && pso->vk)
        A740Vkd3dCmdSetPso(cl->vkCl, pso->vk);
}
static VOID APIENTRY D12SetDescriptorHeaps(D3D12DDI_HCOMMANDLIST hCl, UINT NumHeaps, D3D12DDI_HDESCRIPTORHEAP *pHeaps) {
    A740D12CommandList *cl = (A740D12CommandList *)hCl.pDrvPrivate;
    if (!cl || !cl->vkCl) return;
    A740Vkd3dDescHeap *arr[2] = { NULL, NULL };
    UINT n = 0;
    for (UINT i = 0; pHeaps && i < NumHeaps && n < 2U; i++) {
        A740D12DescriptorHeap *dh = (A740D12DescriptorHeap *)pHeaps[i].pDrvPrivate;
        if (dh && dh->vkHeap) arr[n++] = dh->vkHeap;
    }
    A740Vkd3dCmdSetDescriptorHeaps(cl->vkCl, n, arr);
}
static VOID APIENTRY D12SetGfxRootSig(D3D12DDI_HCOMMANDLIST hCl, D3D12DDI_HROOTSIGNATURE hRs) {
    A740D12CommandList *cl = (A740D12CommandList *)hCl.pDrvPrivate;
    A740D12RootSigObj *rs  = (A740D12RootSigObj *)hRs.pDrvPrivate;
    if (cl && cl->vkCl) A740Vkd3dCmdSetRootSig(cl->vkCl, 0, rs ? rs->vk : NULL);
}
static VOID APIENTRY D12SetCmpRootSig(D3D12DDI_HCOMMANDLIST hCl, D3D12DDI_HROOTSIGNATURE hRs) {
    A740D12CommandList *cl = (A740D12CommandList *)hCl.pDrvPrivate;
    A740D12RootSigObj *rs  = (A740D12RootSigObj *)hRs.pDrvPrivate;
    if (cl && cl->vkCl) A740Vkd3dCmdSetRootSig(cl->vkCl, 1, rs ? rs->vk : NULL);
}
static VOID APIENTRY D12SetGfxRootDescTable(D3D12DDI_HCOMMANDLIST hCl, UINT idx, D3D12DDI_GPU_DESCRIPTOR_HANDLE h) {
    A740D12CommandList *cl = (A740D12CommandList *)hCl.pDrvPrivate;
    if (cl && cl->vkCl) A740Vkd3dCmdSetRootDescTable(cl->vkCl, 0, idx, h.ptr);
}
static VOID APIENTRY D12SetCmpRootDescTable(D3D12DDI_HCOMMANDLIST hCl, UINT idx, D3D12DDI_GPU_DESCRIPTOR_HANDLE h) {
    A740D12CommandList *cl = (A740D12CommandList *)hCl.pDrvPrivate;
    if (cl && cl->vkCl) A740Vkd3dCmdSetRootDescTable(cl->vkCl, 1, idx, h.ptr);
}
static VOID APIENTRY D12SetGfxRoot32BitConst(D3D12DDI_HCOMMANDLIST hCl, UINT idx, UINT val, UINT off) {
    A740D12CommandList *cl = (A740D12CommandList *)hCl.pDrvPrivate;
    if (cl && cl->vkCl) A740Vkd3dCmdSetRoot32BitConst(cl->vkCl, 0, idx, val, off);
}
static VOID APIENTRY D12SetCmpRoot32BitConst(D3D12DDI_HCOMMANDLIST hCl, UINT idx, UINT val, UINT off) {
    A740D12CommandList *cl = (A740D12CommandList *)hCl.pDrvPrivate;
    if (cl && cl->vkCl) A740Vkd3dCmdSetRoot32BitConst(cl->vkCl, 1, idx, val, off);
}
static VOID APIENTRY D12SetGfxRoot32BitConsts(D3D12DDI_HCOMMANDLIST hCl, UINT idx, UINT n, const VOID *pData, UINT off) {
    A740D12CommandList *cl = (A740D12CommandList *)hCl.pDrvPrivate;
    if (cl && cl->vkCl) A740Vkd3dCmdSetRoot32BitConsts(cl->vkCl, 0, idx, n, pData, off);
}
static VOID APIENTRY D12SetCmpRoot32BitConsts(D3D12DDI_HCOMMANDLIST hCl, UINT idx, UINT n, const VOID *pData, UINT off) {
    A740D12CommandList *cl = (A740D12CommandList *)hCl.pDrvPrivate;
    if (cl && cl->vkCl) A740Vkd3dCmdSetRoot32BitConsts(cl->vkCl, 1, idx, n, pData, off);
}
static VOID APIENTRY D12SetGfxRootCbv(D3D12DDI_HCOMMANDLIST hCl, UINT idx, D3D12DDI_GPU_VIRTUAL_ADDRESS va) {
    A740D12CommandList *cl = (A740D12CommandList *)hCl.pDrvPrivate;
    if (cl && cl->vkCl) A740Vkd3dCmdSetRootCbv(cl->vkCl, 0, idx, va);
}
static VOID APIENTRY D12SetCmpRootCbv(D3D12DDI_HCOMMANDLIST hCl, UINT idx, D3D12DDI_GPU_VIRTUAL_ADDRESS va) {
    A740D12CommandList *cl = (A740D12CommandList *)hCl.pDrvPrivate;
    if (cl && cl->vkCl) A740Vkd3dCmdSetRootCbv(cl->vkCl, 1, idx, va);
}
static VOID APIENTRY D12SetGfxRootSrv(D3D12DDI_HCOMMANDLIST hCl, UINT idx, D3D12DDI_GPU_VIRTUAL_ADDRESS va) {
    A740D12CommandList *cl = (A740D12CommandList *)hCl.pDrvPrivate;
    if (cl && cl->vkCl) A740Vkd3dCmdSetRootSrv(cl->vkCl, 0, idx, va);
}
static VOID APIENTRY D12SetCmpRootSrv(D3D12DDI_HCOMMANDLIST hCl, UINT idx, D3D12DDI_GPU_VIRTUAL_ADDRESS va) {
    A740D12CommandList *cl = (A740D12CommandList *)hCl.pDrvPrivate;
    if (cl && cl->vkCl) A740Vkd3dCmdSetRootSrv(cl->vkCl, 1, idx, va);
}
static VOID APIENTRY D12SetGfxRootUav(D3D12DDI_HCOMMANDLIST hCl, UINT idx, D3D12DDI_GPU_VIRTUAL_ADDRESS va) {
    A740D12CommandList *cl = (A740D12CommandList *)hCl.pDrvPrivate;
    if (cl && cl->vkCl) A740Vkd3dCmdSetRootUav(cl->vkCl, 0, idx, va);
}
static VOID APIENTRY D12SetCmpRootUav(D3D12DDI_HCOMMANDLIST hCl, UINT idx, D3D12DDI_GPU_VIRTUAL_ADDRESS va) {
    A740D12CommandList *cl = (A740D12CommandList *)hCl.pDrvPrivate;
    if (cl && cl->vkCl) A740Vkd3dCmdSetRootUav(cl->vkCl, 1, idx, va);
}
static VOID APIENTRY D12IaSetIndexBuffer(D3D12DDI_HCOMMANDLIST hCl, const D3D12DDI_INDEX_BUFFER_VIEW *v) {
    A740D12CommandList *cl = (A740D12CommandList *)hCl.pDrvPrivate;
    if (!cl || !cl->vkCl) return;
    if (v) A740Vkd3dCmdSetIndexBuffer(cl->vkCl, v->BufferLocation, v->SizeInBytes, (uint32_t)v->Format, 1);
    else   A740Vkd3dCmdSetIndexBuffer(cl->vkCl, 0, 0, 0, 0);
}
static VOID APIENTRY D12IaSetVertexBuffers(
    D3D12DDI_HCOMMANDLIST hCl, UINT StartSlot, UINT NumViews, const D3D12DDI_VERTEX_BUFFER_VIEW *pViews)
{
    A740D12CommandList *cl = (A740D12CommandList *)hCl.pDrvPrivate;
    if (!cl || !cl->vkCl) return;
    if (!pViews || NumViews == 0) {
        A740Vkd3dCmdSetVertexBuffers(cl->vkCl, StartSlot, NumViews, NULL);
        return;
    }
    A740D12VertexBufferView v[32];
    UINT n = (NumViews > 32U) ? 32U : NumViews;
    for (UINT i = 0; i < n; i++) {
        v[i].bufferLocation = pViews[i].BufferLocation;
        v[i].sizeInBytes    = pViews[i].SizeInBytes;
        v[i].strideInBytes  = pViews[i].StrideInBytes;
    }
    A740Vkd3dCmdSetVertexBuffers(cl->vkCl, StartSlot, n, v);
}
static VOID APIENTRY D12SoSetTargets(
    D3D12DDI_HCOMMANDLIST hCl, UINT StartSlot, UINT NumViews, const D3D12DDI_STREAM_OUTPUT_BUFFER_VIEW *pViews)
{
    A740D12CommandList *cl = (A740D12CommandList *)hCl.pDrvPrivate;
    if (!cl || !cl->vkCl) return;
    if (!pViews || NumViews == 0) {
        A740Vkd3dCmdSetSoTargets(cl->vkCl, StartSlot, NumViews, NULL);
        return;
    }
    A740D12StreamOutputView v[4];
    UINT n = (NumViews > 4U) ? 4U : NumViews;
    for (UINT i = 0; i < n; i++) {
        v[i].bufferLocation           = pViews[i].BufferLocation;
        v[i].sizeInBytes              = pViews[i].SizeInBytes;
        v[i].bufferFilledSizeLocation = pViews[i].BufferFilledSizeLocation;
    }
    A740Vkd3dCmdSetSoTargets(cl->vkCl, StartSlot, n, v);
}
static VOID APIENTRY D12OmSetRenderTargets(
    D3D12DDI_HCOMMANDLIST hCl, UINT NumRtv, const D3D12DDI_CPU_DESCRIPTOR_HANDLE *pRtv,
    BOOL SingleHandle, const D3D12DDI_CPU_DESCRIPTOR_HANDLE *pDsv)
{
    A740D12CommandList *cl = (A740D12CommandList *)hCl.pDrvPrivate;
    if (!cl || !cl->vkCl) return;
    uint64_t rtvs[8] = {0};
    UINT n = (NumRtv > 8U) ? 8U : NumRtv;
    if (SingleHandle && pRtv && n > 0) {
        rtvs[0] = (uint64_t)(uintptr_t)pRtv[0].ptr;
    } else if (pRtv) {
        for (UINT i = 0; i < n; i++)
            rtvs[i] = (uint64_t)(uintptr_t)pRtv[i].ptr;
    }
    uint64_t dsv = (pDsv && pDsv->ptr) ? (uint64_t)(uintptr_t)pDsv->ptr : 0ULL;
    A740Vkd3dCmdSetRenderTargets(cl->vkCl, n, (n > 0 && pRtv) ? rtvs : NULL,
                                 SingleHandle ? 1 : 0, dsv, (pDsv && pDsv->ptr) ? 1 : 0);
}
static VOID APIENTRY D12SetMarker(D3D12DDI_HCOMMANDLIST, UINT64) {}
static VOID APIENTRY D12ClearRootArguments(D3D12DDI_HCOMMANDLIST hCl) {
    A740D12CommandList *cl = (A740D12CommandList *)hCl.pDrvPrivate;
    static volatile LONG s_ClearRootLog = 0;
    LONG n = InterlockedIncrement(&s_ClearRootLog);
    if (n <= 8) {
        D12Log("D12 ClearRootArguments #%ld: cl=%p clType=%u isCompute=%u draws=%u disp=%u copies=%u\n",
               (long)n, (void *)cl, cl ? cl->clType : 0u,
               (cl && cl->clType == A740_CL_TYPE_COMPUTE) ? 1u : 0u,
               cl ? cl->drawCount : 0u, cl ? cl->dispatchCount : 0u, cl ? cl->copyCount : 0u);
    }
    if (cl && cl->vkCl) A740Vkd3dCmdClearRootArguments(cl->vkCl);
}

static VOID APIENTRY D12OmSetDepthBounds_0025(D3D12DDI_HCOMMANDLIST hCl, FLOAT MinD, FLOAT MaxD) {
    A740D12CommandList *cl = (A740D12CommandList *)hCl.pDrvPrivate;
    if (cl && cl->vkCl) A740Vkd3dCmdSetDepthBounds(cl->vkCl, MinD, MaxD);
}
static VOID APIENTRY D12SetSamplePositions_0027(
    D3D12DDI_HCOMMANDLIST hCl, UINT NumSamplesPerPixel, UINT NumPixels, D3D12DDI_SAMPLE_POSITION *pPositions)
{
    A740D12CommandList *cl = (A740D12CommandList *)hCl.pDrvPrivate;
    if (cl && cl->vkCl) A740Vkd3dCmdSetSamplePositions(cl->vkCl, NumSamplesPerPixel, NumPixels, (const int8_t *)pPositions);
}
static VOID APIENTRY D12SetProtectedResSession_0030(D3D12DDI_HCOMMANDLIST, D3D12DDI_HPROTECTEDRESOURCESESSION_0030) {}
static VOID APIENTRY D12WriteBufferImmediate_0032(
    D3D12DDI_HCOMMANDLIST hCl, UINT Count, const D3D12DDI_WRITEBUFFERIMMEDIATE_PARAMETER_0032 *pParams,
    const D3D12DDI_WRITEBUFFERIMMEDIATE_MODE_0032 *pModes)
{
    A740D12CommandList *cl = (A740D12CommandList *)hCl.pDrvPrivate;
    if (!cl || !cl->vkCl || Count == 0 || !pParams) return;
    uint64_t stackD[16];
    uint32_t stackV[16];
    uint64_t *d = (Count <= 16U) ? stackD : (uint64_t *)calloc(Count, sizeof(uint64_t));
    uint32_t *v = (Count <= 16U) ? stackV : (uint32_t *)calloc(Count, sizeof(uint32_t));
    if (d && v) {
        for (UINT i = 0; i < Count; i++) {
            d[i] = pParams[i].Dst;
            v[i] = pParams[i].Value;
        }
        A740Vkd3dCmdWriteBufferImmediate(cl->vkCl, Count, d, v, (const uint32_t *)pModes);
    } else {
        A740SetCmdListError(cl, E_OUTOFMEMORY);
    }
    if (d && d != stackD) free(d);
    if (v && v != stackV) free(v);
}
static VOID APIENTRY D12SetViewInstanceMask_0033(D3D12DDI_HCOMMANDLIST hCl, UINT Mask) {
    A740D12CommandList *cl = (A740D12CommandList *)hCl.pDrvPrivate;
    if (cl && cl->vkCl) A740Vkd3dCmdSetViewInstanceMask(cl->vkCl, Mask);
}

/* ============================================================================
 * D3D12 Core Device Functions (0040 & 0096)
 * ============================================================================ */

static UINT A740MapVkd3dFormatSupport(uint32_t s1, uint32_t s2) {
    UINT ddi = 0U;
    if (s1 & A740_FS1_SHADER_SAMPLE)            ddi |= D3D12DDI_FORMAT_SUPPORT_SHADER_SAMPLE;
    if (s1 & A740_FS1_RENDER_TARGET)            ddi |= D3D12DDI_FORMAT_SUPPORT_RENDERTARGET;
    if (s1 & A740_FS1_BLENDABLE)                ddi |= D3D12DDI_FORMAT_SUPPORT_BLENDABLE;
    if (s1 & A740_FS1_MULTISAMPLE_RENDERTARGET) ddi |= D3D12DDI_FORMAT_SUPPORT_MULTISAMPLE_RENDERTARGET;
    if (s1 & A740_FS1_MULTISAMPLE_LOAD)         ddi |= D3D12DDI_FORMAT_SUPPORT_MULTISAMPLE_LOAD;
    if (s1 & A740_FS1_IA_VERTEX_BUFFER)         ddi |= D3D12DDI_FORMAT_SUPPORT_VERTEX_BUFFER;
    if (s1 & A740_FS1_TYPED_UAV)                ddi |= D3D12DDI_FORMAT_SUPPORT_UAV_WRITES;
    if (s1 & A740_FS1_BUFFER)                   ddi |= D3D12DDI_FORMAT_SUPPORT_BUFFER;
    if (s1 & A740_FS1_SHADER_GATHER)            ddi |= D3D12DDI_FORMAT_SUPPORT_SHADER_GATHER;
    if (s1 & A740_FS1_DISPLAY)                  ddi |= D3D12DDI_FORMAT_SUPPORT_DISPLAY;
    if (s2 & A740_FS2_OUTPUT_MERGER_LOGIC_OP)   ddi |= D3D12DDI_FORMAT_SUPPORT_OUTPUT_MERGER_LOGIC_OP;
    if (s2 & A740_FS2_UAV_TYPED_LOAD)           ddi |= D3D12DDI_FORMAT_SUPPORT_UAV_READS;
    if (s2 & A740_FS2_TILED)                    ddi |= D3D12DDI_FORMAT_SUPPORT_TILED;
    return ddi;
}

/* Trim Vulkan depth/plane capabilities to what D3D12Core's typeless cast-set validator allows. */
static UINT A740DepthPlaneSupportMask(DXGI_FORMAT fmt, uint32_t s1) {
    switch (fmt) {
    case DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS:
    case DXGI_FORMAT_X32_TYPELESS_G8X24_UINT:
    case DXGI_FORMAT_R24_UNORM_X8_TYPELESS:
    case DXGI_FORMAT_X24_TYPELESS_G8_UINT:
        return D3D12DDI_FORMAT_SUPPORT_SHADER_SAMPLE |
               D3D12DDI_FORMAT_SUPPORT_MULTISAMPLE_LOAD |
               D3D12DDI_FORMAT_SUPPORT_SHADER_GATHER;
    case DXGI_FORMAT_R32G8X24_TYPELESS:
    case DXGI_FORMAT_R24G8_TYPELESS:
    case DXGI_FORMAT_D32_FLOAT_S8X24_UINT:
    case DXGI_FORMAT_D32_FLOAT:
    case DXGI_FORMAT_D24_UNORM_S8_UINT:
    case DXGI_FORMAT_D16_UNORM:
        return ~(UINT)(D3D12DDI_FORMAT_SUPPORT_RENDERTARGET | D3D12DDI_FORMAT_SUPPORT_BLENDABLE);
    default:
        if (s1 & A740_FS1_DEPTH_STENCIL)
            return ~(UINT)(D3D12DDI_FORMAT_SUPPORT_RENDERTARGET | D3D12DDI_FORMAT_SUPPORT_BLENDABLE);
        return ~0U;
    }
}

static DXGI_FORMAT A740CanonicalTypedFormat(DXGI_FORMAT fmt) {
    switch (fmt) {
    case DXGI_FORMAT_R32G32B32A32_TYPELESS: return DXGI_FORMAT_R32G32B32A32_FLOAT;
    case DXGI_FORMAT_R32G32B32_TYPELESS:    return DXGI_FORMAT_R32G32B32_FLOAT;
    case DXGI_FORMAT_R16G16B16A16_TYPELESS: return DXGI_FORMAT_R16G16B16A16_FLOAT;
    case DXGI_FORMAT_R32G32_TYPELESS:       return DXGI_FORMAT_R32G32_FLOAT;
    case DXGI_FORMAT_R32G8X24_TYPELESS:     return DXGI_FORMAT_D32_FLOAT_S8X24_UINT;
    case DXGI_FORMAT_R10G10B10A2_TYPELESS:  return DXGI_FORMAT_R10G10B10A2_UNORM;
    case DXGI_FORMAT_R8G8B8A8_TYPELESS:     return DXGI_FORMAT_R8G8B8A8_UNORM;
    case DXGI_FORMAT_R16G16_TYPELESS:       return DXGI_FORMAT_R16G16_FLOAT;
    case DXGI_FORMAT_R32_TYPELESS:          return DXGI_FORMAT_D32_FLOAT;
    case DXGI_FORMAT_R24G8_TYPELESS:        return DXGI_FORMAT_D24_UNORM_S8_UINT;
    case DXGI_FORMAT_R8G8_TYPELESS:         return DXGI_FORMAT_R8G8_UNORM;
    case DXGI_FORMAT_R16_TYPELESS:          return DXGI_FORMAT_R16_UNORM;
    case DXGI_FORMAT_R8_TYPELESS:           return DXGI_FORMAT_R8_UNORM;
    case DXGI_FORMAT_B8G8R8A8_TYPELESS:     return DXGI_FORMAT_B8G8R8A8_UNORM;
    case DXGI_FORMAT_B8G8R8X8_TYPELESS:     return DXGI_FORMAT_B8G8R8X8_UNORM;
    case DXGI_FORMAT_BC1_TYPELESS:          return DXGI_FORMAT_BC1_UNORM;
    case DXGI_FORMAT_BC2_TYPELESS:          return DXGI_FORMAT_BC2_UNORM;
    case DXGI_FORMAT_BC3_TYPELESS:          return DXGI_FORMAT_BC3_UNORM;
    case DXGI_FORMAT_BC4_TYPELESS:          return DXGI_FORMAT_BC4_UNORM;
    case DXGI_FORMAT_BC5_TYPELESS:          return DXGI_FORMAT_BC5_UNORM;
    case DXGI_FORMAT_BC6H_TYPELESS:         return DXGI_FORMAT_BC6H_UF16;
    case DXGI_FORMAT_BC7_TYPELESS:          return DXGI_FORMAT_BC7_UNORM;
    default:                                return fmt;
    }
}

static LONG g_FmtLogCount = 0;
static VOID APIENTRY D12CheckFormatSupport(D3D12DDI_HDEVICE hDev, DXGI_FORMAT fmt, UINT *pOut) {
    if (!pOut) return;

    A740D12Device *dev = (A740D12Device *)hDev.pDrvPrivate;
    uint32_t s1 = 0u, s2 = 0u;
    UINT flags = 0U;
    if (dev && dev->vk) {
        if (A740Vkd3dCheckFormatSupport(dev->vk, (uint32_t)fmt, &s1, &s2) == 0)
            flags = A740MapVkd3dFormatSupport(s1, s2) & A740DepthPlaneSupportMask(fmt, s1);

        /* Upstream vkd3d-proton skips rendering/MSAA queries on *_TYPELESS formats.
         * Query the canonical typed member and propagate MULTISAMPLE_RENDERTARGET
         * (and TILED) so MSAA typeless color/depth textures pass D3D12Core validation. */
        DXGI_FORMAT canon = A740CanonicalTypedFormat(fmt);
        if (canon != fmt) {
            uint32_t cs1 = 0u, cs2 = 0u;
            if (A740Vkd3dCheckFormatSupport(dev->vk, (uint32_t)canon, &cs1, &cs2) == 0) {
                UINT extra = 0U;
                if (cs1 & A740_FS1_MULTISAMPLE_RENDERTARGET)
                    extra |= D3D12DDI_FORMAT_SUPPORT_MULTISAMPLE_RENDERTARGET;
                if (cs2 & A740_FS2_TILED)
                    extra |= D3D12DDI_FORMAT_SUPPORT_TILED;
                flags |= (extra & A740DepthPlaneSupportMask(fmt, cs1));
            }
        }

        /* Upstream vkd3d-proton omits DISPLAY from B8G8R8X8_UNORM / _SRGB. */
        if ((fmt == DXGI_FORMAT_B8G8R8X8_UNORM || fmt == DXGI_FORMAT_B8G8R8X8_UNORM_SRGB) &&
            (flags & D3D12DDI_FORMAT_SUPPORT_RENDERTARGET)) {
            flags |= D3D12DDI_FORMAT_SUPPORT_DISPLAY;
        }
    }

    if (fmt == DXGI_FORMAT_R10G10B10_XR_BIAS_A2_UNORM && flags == 0U)
        flags = D3D12DDI_FORMAT_SUPPORT_NOT_SUPPORTED;

    if (InterlockedIncrement(&g_FmtLogCount) <= 12)
        D12Log("D12 CheckFormatSupport(vkd3d): fmt=%u s1=0x%x s2=0x%x -> 0x%08x\n",
               (unsigned)fmt, s1, s2, flags);
    *pOut = flags;
}

static VOID APIENTRY D12CheckMultisampleQualityLevels(
    D3D12DDI_HDEVICE hDev, DXGI_FORMAT fmt, UINT SampleCount,
    D3D12DDI_MULTISAMPLE_QUALITY_LEVEL_FLAGS Flags, UINT *pNum)
{
    if (!pNum) return;
    *pNum = 0U;
    /* Cast-set members without MULTISAMPLE_RENDERTARGET (depth/stencil plane SRVs) must report 0. */
    if ((A740DepthPlaneSupportMask(fmt, 0u) & D3D12DDI_FORMAT_SUPPORT_MULTISAMPLE_RENDERTARGET) == 0U)
        return;

    A740D12Device *dev = (A740D12Device *)hDev.pDrvPrivate;
    if (!dev || !dev->vk)
        return;

    DXGI_FORMAT queryFmt = A740CanonicalTypedFormat(fmt);
    if (fmt == DXGI_FORMAT_R10G10B10_XR_BIAS_A2_UNORM) {
        uint32_t s1 = 0u, s2 = 0u;
        if (A740Vkd3dCheckFormatSupport(dev->vk, (uint32_t)fmt, &s1, &s2) != 0 ||
            (s1 == 0u && s2 == 0u)) {
            return;
        }
    }
    if (SampleCount > 1U) {
        uint32_t s1 = 0u, s2 = 0u;
        if (A740Vkd3dCheckFormatSupport(dev->vk, (uint32_t)queryFmt, &s1, &s2) != 0 ||
            (s1 & A740_FS1_MULTISAMPLE_RENDERTARGET) == 0u) {
            return;
        }
    }

    uint32_t levels = 0u;
    if (A740Vkd3dCheckMsaaQualityLevels(dev->vk, (uint32_t)queryFmt, SampleCount, (uint32_t)Flags, &levels) == 0)
        *pNum = levels;
}

static VOID APIENTRY D12GetMipPacking(
    D3D12DDI_HDEVICE hDev, D3D12DDI_HRESOURCE hRes, UINT *pNumPackedMips, UINT *pNumTilesForPackedMips)
{
    uint32_t packedMips = 0u, packedTiles = 0u;
    A740D12Device *dev = (A740D12Device *)hDev.pDrvPrivate;
    A740D12Resource *r = (A740D12Resource *)hRes.pDrvPrivate;
    if (dev && dev->vk && r && r->vkRes)
        A740Vkd3dResGetMipPacking(dev->vk, r->vkRes, &packedMips, &packedTiles);
    if (pNumPackedMips) *pNumPackedMips = packedMips;
    if (pNumTilesForPackedMips) *pNumTilesForPackedMips = packedTiles;
}

/* State sub-objects */
static SIZE_T APIENTRY D12CalcElemLayoutSize_0010(D3D12DDI_HDEVICE, const D3D12DDIARG_CREATEELEMENTLAYOUT_0010 *) {
    return sizeof(A740D12ElemLayoutObj);
}
static VOID APIENTRY D12CreateElemLayout_0010(
    D3D12DDI_HDEVICE hDev, const D3D12DDIARG_CREATEELEMENTLAYOUT_0010 *pArgs, D3D12DDI_HELEMENTLAYOUT hObj)
{
    A740D12ElemLayoutObj *el = (A740D12ElemLayoutObj *)hObj.pDrvPrivate;
    if (!el) return;
    memset(el, 0, sizeof(*el));
    el->dev = (A740D12Device *)hDev.pDrvPrivate;
    if (pArgs && pArgs->pVertexElements && pArgs->NumElements > 0) {
        el->elements = (A740D12InputElement *)calloc(pArgs->NumElements, sizeof(*el->elements));
        if (!el->elements) {
            A740SetDeviceError(el->dev, E_OUTOFMEMORY);
            return;
        }
        for (UINT i = 0; i < pArgs->NumElements; i++) {
            el->elements[i].inputSlot            = pArgs->pVertexElements[i].InputSlot;
            el->elements[i].alignedByteOffset    = pArgs->pVertexElements[i].AlignedByteOffset;
            el->elements[i].format               = (uint32_t)pArgs->pVertexElements[i].Format;
            el->elements[i].inputSlotClass       = (uint32_t)pArgs->pVertexElements[i].InputSlotClass;
            el->elements[i].instanceDataStepRate = pArgs->pVertexElements[i].InstanceDataStepRate;
            el->elements[i].inputRegister        = pArgs->pVertexElements[i].InputRegister;
        }
        el->numElements = pArgs->NumElements;
    }
}
static VOID APIENTRY D12DestroyElemLayout(D3D12DDI_HDEVICE, D3D12DDI_HELEMENTLAYOUT hObj) {
    A740D12ElemLayoutObj *el = (A740D12ElemLayoutObj *)hObj.pDrvPrivate;
    if (el && el->elements) { free(el->elements); el->elements = NULL; }
}

static SIZE_T APIENTRY D12CalcBlendSize_0010(D3D12DDI_HDEVICE, const D3D12DDI_BLEND_DESC_0010 *) {
    return sizeof(A740D12BlendObj);
}
static VOID APIENTRY D12CreateBlend_0010(
    D3D12DDI_HDEVICE hDev, const D3D12DDI_BLEND_DESC_0010 *pArgs, D3D12DDI_HBLENDSTATE hObj)
{
    A740D12BlendObj *b = (A740D12BlendObj *)hObj.pDrvPrivate;
    if (!b) return;
    memset(b, 0, sizeof(*b));
    b->dev = (A740D12Device *)hDev.pDrvPrivate;
    if (pArgs) {
        b->desc.alphaToCoverage  = pArgs->AlphaToCoverageEnable ? 1u : 0u;
        b->desc.independentBlend = pArgs->IndependentBlendEnable ? 1u : 0u;
        for (int i = 0; i < 8; i++) {
            b->desc.rt[i].blendEnable    = pArgs->RenderTarget[i].BlendEnable ? 1u : 0u;
            b->desc.rt[i].logicOpEnable  = pArgs->RenderTarget[i].LogicOpEnable ? 1u : 0u;
            b->desc.rt[i].srcBlend       = (uint32_t)pArgs->RenderTarget[i].SrcBlend;
            b->desc.rt[i].destBlend      = (uint32_t)pArgs->RenderTarget[i].DestBlend;
            b->desc.rt[i].blendOp        = (uint32_t)pArgs->RenderTarget[i].BlendOp;
            b->desc.rt[i].srcBlendAlpha  = (uint32_t)pArgs->RenderTarget[i].SrcBlendAlpha;
            b->desc.rt[i].destBlendAlpha = (uint32_t)pArgs->RenderTarget[i].DestBlendAlpha;
            b->desc.rt[i].blendOpAlpha   = (uint32_t)pArgs->RenderTarget[i].BlendOpAlpha;
            b->desc.rt[i].logicOp        = (uint32_t)pArgs->RenderTarget[i].LogicOp;
            b->desc.rt[i].writeMask      = pArgs->RenderTarget[i].RenderTargetWriteMask;
        }
    }
}
static VOID APIENTRY D12DestroyBlend(D3D12DDI_HDEVICE, D3D12DDI_HBLENDSTATE) {}

static void A740FillDepthStencilOp(A740D12DepthStencilOp *dst, const D3D12DDI_DEPTH_STENCILOP_DESC *src,
                                   BOOL enable, uint8_t readMask, uint8_t writeMask)
{
    if (!enable || !src) {
        dst->failOp           = A740_D12_STENCIL_OP_KEEP;
        dst->depthFailOp      = A740_D12_STENCIL_OP_KEEP;
        dst->passOp           = A740_D12_STENCIL_OP_KEEP;
        dst->func             = A740_D12_COMPARISON_ALWAYS;
        dst->stencilReadMask  = readMask;
        dst->stencilWriteMask = writeMask;
        return;
    }
    dst->failOp           = (uint32_t)src->StencilFailOp;
    dst->depthFailOp      = (uint32_t)src->StencilDepthFailOp;
    dst->passOp           = (uint32_t)src->StencilPassOp;
    dst->func             = (uint32_t)src->StencilFunc;
    dst->stencilReadMask  = readMask;
    dst->stencilWriteMask = writeMask;
}

static SIZE_T APIENTRY D12CalcDepthStencilSize_0025(D3D12DDI_HDEVICE, const D3D12DDI_DEPTH_STENCIL_DESC_0025 *) {
    return sizeof(A740D12DepthStencilObj);
}
static VOID APIENTRY D12CreateDepthStencil_0025(
    D3D12DDI_HDEVICE hDev, const D3D12DDI_DEPTH_STENCIL_DESC_0025 *pArgs, D3D12DDI_HDEPTHSTENCILSTATE hObj)
{
    A740D12DepthStencilObj *ds = (A740D12DepthStencilObj *)hObj.pDrvPrivate;
    if (!ds) return;
    memset(ds, 0, sizeof(*ds));
    ds->dev = (A740D12Device *)hDev.pDrvPrivate;
    if (pArgs) {
        ds->desc.depthEnable           = pArgs->DepthEnable ? 1u : 0u;
        ds->desc.depthWriteMask        = (uint32_t)pArgs->DepthWriteMask;
        ds->desc.depthFunc             = (uint32_t)pArgs->DepthFunc;
        ds->desc.stencilEnable         = pArgs->StencilEnable ? 1u : 0u;
        ds->desc.stencilReadMask       = pArgs->StencilReadMask;
        ds->desc.stencilWriteMask      = pArgs->StencilWriteMask;
        A740FillDepthStencilOp(&ds->desc.frontFace, &pArgs->FrontFace, pArgs->FrontEnable,
                               pArgs->StencilReadMask, pArgs->StencilWriteMask);
        A740FillDepthStencilOp(&ds->desc.backFace, &pArgs->BackFace, pArgs->BackEnable,
                               pArgs->StencilReadMask, pArgs->StencilWriteMask);
        ds->desc.depthBoundsTestEnable = pArgs->DepthBoundsTestEnable ? 1u : 0u;
        ds->desc.hasSeparateMasks      = 0u;
    }
}
static SIZE_T APIENTRY D12CalcDepthStencilSize_0095(D3D12DDI_HDEVICE, const D3D12DDI_DEPTH_STENCIL_DESC_0095 *) {
    return sizeof(A740D12DepthStencilObj);
}
static VOID APIENTRY D12CreateDepthStencil_0095(
    D3D12DDI_HDEVICE hDev, const D3D12DDI_DEPTH_STENCIL_DESC_0095 *pArgs, D3D12DDI_HDEPTHSTENCILSTATE hObj)
{
    A740D12DepthStencilObj *ds = (A740D12DepthStencilObj *)hObj.pDrvPrivate;
    if (!ds) return;
    memset(ds, 0, sizeof(*ds));
    ds->dev = (A740D12Device *)hDev.pDrvPrivate;
    if (pArgs) {
        uint8_t fRead  = pArgs->FrontFaceStencilReadMask;
        uint8_t fWrite = pArgs->FrontFaceStencilWriteMask;
        uint8_t bRead  = pArgs->BackFaceStencilReadMask;
        uint8_t bWrite = pArgs->BackFaceStencilWriteMask;
        ds->desc.depthEnable           = pArgs->DepthEnable ? 1u : 0u;
        ds->desc.depthWriteMask        = (uint32_t)pArgs->DepthWriteMask;
        ds->desc.depthFunc             = (uint32_t)pArgs->DepthFunc;
        ds->desc.stencilEnable         = pArgs->StencilEnable ? 1u : 0u;
        ds->desc.stencilReadMask       = pArgs->FrontEnable ? fRead : bRead;
        ds->desc.stencilWriteMask      = pArgs->FrontEnable ? fWrite : bWrite;
        A740FillDepthStencilOp(&ds->desc.frontFace, &pArgs->FrontFace, pArgs->FrontEnable, fRead, fWrite);
        A740FillDepthStencilOp(&ds->desc.backFace, &pArgs->BackFace, pArgs->BackEnable, bRead, bWrite);
        ds->desc.depthBoundsTestEnable = pArgs->DepthBoundsTestEnable ? 1u : 0u;
        ds->desc.hasSeparateMasks      = 1u;
    }
}
static VOID APIENTRY D12DestroyDepthStencil(D3D12DDI_HDEVICE, D3D12DDI_HDEPTHSTENCILSTATE) {}

static SIZE_T APIENTRY D12CalcRasterizerSize_0010(D3D12DDI_HDEVICE, const D3D12DDI_RASTERIZER_DESC_0010 *) {
    return sizeof(A740D12RasterizerObj);
}
static VOID APIENTRY D12CreateRasterizer_0010(
    D3D12DDI_HDEVICE hDev, const D3D12DDI_RASTERIZER_DESC_0010 *pArgs, D3D12DDI_HRASTERIZERSTATE hObj)
{
    A740D12RasterizerObj *r = (A740D12RasterizerObj *)hObj.pDrvPrivate;
    if (!r) return;
    memset(r, 0, sizeof(*r));
    r->dev = (A740D12Device *)hDev.pDrvPrivate;
    if (pArgs) {
        r->desc.fillMode              = (uint32_t)pArgs->FillMode;
        r->desc.cullMode              = (uint32_t)pArgs->CullMode;
        r->desc.frontCounterClockwise = pArgs->FrontCounterClockwise ? 1u : 0u;
        r->desc.depthBias             = pArgs->DepthBias;
        r->desc.depthBiasClamp        = pArgs->DepthBiasClamp;
        r->desc.slopeScaledDepthBias  = pArgs->SlopeScaledDepthBias;
        r->desc.depthClipEnable       = pArgs->DepthClipEnable ? 1u : 0u;
        r->desc.multisampleEnable     = pArgs->MultisampleEnable ? 1u : 0u;
        r->desc.antialiasedLineEnable = pArgs->AntialiasedLineEnable ? 1u : 0u;
        r->desc.forcedSampleCount     = pArgs->ForcedSampleCount;
        r->desc.conservativeRaster    = (uint32_t)pArgs->ConservativeRasterizationMode;
    }
}
static VOID APIENTRY D12DestroyRasterizer(D3D12DDI_HDEVICE, D3D12DDI_HRASTERIZERSTATE) {}

/* Shader bytecode repackaging (DXBC/DXIL + ISGN/OSGN/PCSG + MD5) */
static A740DxbcSigEntry *ConvertSigEntries(const D3D12DDIARG_SIGNATURE_ENTRY_0012 *src, UINT count) {
    if (!src || count == 0) return NULL;
    A740DxbcSigEntry *out = (A740DxbcSigEntry *)calloc(count, sizeof(*out));
    if (!out) return NULL;
    for (UINT i = 0; i < count; i++) {
        out[i].systemValue   = (uint32_t)src[i].SystemValue;
        out[i].reg           = src[i].Register;
        out[i].mask          = src[i].Mask;
        out[i].stream        = src[i].Stream;
        out[i].componentType = (uint32_t)src[i].RegisterComponentType;
        out[i].minPrecision  = (uint32_t)src[i].MinPrecision;
    }
    return out;
}

static SIZE_T APIENTRY D12CalcShaderSize_0026(D3D12DDI_HDEVICE, const D3D12DDIARG_CREATE_SHADER_0026 *) {
    return sizeof(A740D12ShaderObj);
}
static VOID D12CreateShaderStage_0026(
    D3D12DDI_HDEVICE hDev, int stage, const D3D12DDIARG_CREATE_SHADER_0026 *pArgs, D3D12DDI_HSHADER hObj)
{
    A740D12ShaderObj *sh = (A740D12ShaderObj *)hObj.pDrvPrivate;
    if (!sh) return;
    memset(sh, 0, sizeof(*sh));
    sh->dev   = (A740D12Device *)hDev.pDrvPrivate;
    sh->stage = stage;
    if (!pArgs || !pArgs->pShaderCode) {
        A740SetDeviceError(sh->dev, E_INVALIDARG);
        return;
    }

    A740DxbcSigEntry *inSig = NULL, *outSig = NULL, *pcSig = NULL;
    uint32_t numIn = 0, numOut = 0, numPc = 0;
    bool oom = false;

    if ((stage == 3 || stage == 4) && pArgs->IOSignatures.Tessellation) {
        const D3D12DDIARG_TESSELLATION_IO_SIGNATURES *tio = pArgs->IOSignatures.Tessellation;
        if (tio->pInputSignature && tio->NumInputSignatureEntries > 0) {
            inSig = ConvertSigEntries(tio->pInputSignature, tio->NumInputSignatureEntries);
            if (!inSig) oom = true; else numIn = tio->NumInputSignatureEntries;
        }
        if (!oom && tio->pOutputSignature && tio->NumOutputSignatureEntries > 0) {
            outSig = ConvertSigEntries(tio->pOutputSignature, tio->NumOutputSignatureEntries);
            if (!outSig) oom = true; else numOut = tio->NumOutputSignatureEntries;
        }
        if (!oom && tio->pPatchConstantSignature && tio->NumPatchConstantSignatureEntries > 0) {
            pcSig = ConvertSigEntries(tio->pPatchConstantSignature, tio->NumPatchConstantSignatureEntries);
            if (!pcSig) oom = true; else numPc = tio->NumPatchConstantSignatureEntries;
        }
    } else if (stage != 5 && pArgs->IOSignatures.Standard) {
        const D3D12DDIARG_STAGE_IO_SIGNATURES *sio = pArgs->IOSignatures.Standard;
        if (sio->pInputSignature && sio->NumInputSignatureEntries > 0) {
            inSig = ConvertSigEntries(sio->pInputSignature, sio->NumInputSignatureEntries);
            if (!inSig) oom = true; else numIn = sio->NumInputSignatureEntries;
        }
        if (!oom && sio->pOutputSignature && sio->NumOutputSignatureEntries > 0) {
            outSig = ConvertSigEntries(sio->pOutputSignature, sio->NumOutputSignatureEntries);
            if (!outSig) oom = true; else numOut = sio->NumOutputSignatureEntries;
        }
    }

    if (oom) {
        D12Log("D12 CreateShader(stage=%d): OOM sigs in=%u out=%u pc=%u\n", stage, numIn, numOut, numPc);
        A740SetDeviceError(sh->dev, E_OUTOFMEMORY);
    } else if (A740WrapDdiShaderToDxbc(stage, pArgs->pShaderCode, inSig, numIn, outSig, numOut, pcSig, numPc,
                                       &sh->dxbc, &sh->dxbcSize) != 0) {
        D12Log("D12 CreateShader(stage=%d): WrapDxbc FAIL c0=0x%08x c1=0x%08x c2=0x%08x in=%u out=%u pc=%u\n",
               stage, pArgs->pShaderCode[0], pArgs->pShaderCode[1], pArgs->pShaderCode[2], numIn, numOut, numPc);
        A740SetDeviceError(sh->dev, E_OUTOFMEMORY);
    } else {
        static volatile LONG s_ShLog = 0;
        if (InterlockedIncrement(&s_ShLog) <= 16) {
            D12Log("D12 CreateShader(stage=%d): OK c0=0x%08x dw=%u c2=0x%08x in=%u out=%u pc=%u dxbcSz=%zu\n",
                   stage, pArgs->pShaderCode[0], pArgs->pShaderCode[1], pArgs->pShaderCode[2],
                   numIn, numOut, numPc, sh->dxbcSize);
        }
    }
    free(pcSig);
    free(outSig);
    free(inSig);
}

static VOID APIENTRY D12CreateVertexShader_0026(D3D12DDI_HDEVICE d, const D3D12DDIARG_CREATE_SHADER_0026 *a, D3D12DDI_HSHADER h)   { D12CreateShaderStage_0026(d, 0, a, h); }
static VOID APIENTRY D12CreatePixelShader_0026(D3D12DDI_HDEVICE d, const D3D12DDIARG_CREATE_SHADER_0026 *a, D3D12DDI_HSHADER h)    { D12CreateShaderStage_0026(d, 1, a, h); }
static VOID APIENTRY D12CreateGeometryShader_0026(D3D12DDI_HDEVICE d, const D3D12DDIARG_CREATE_SHADER_0026 *a, D3D12DDI_HSHADER h) { D12CreateShaderStage_0026(d, 2, a, h); }
static VOID APIENTRY D12CreateHullShader_0026(D3D12DDI_HDEVICE d, const D3D12DDIARG_CREATE_SHADER_0026 *a, D3D12DDI_HSHADER h)     { D12CreateShaderStage_0026(d, 3, a, h); }
static VOID APIENTRY D12CreateDomainShader_0026(D3D12DDI_HDEVICE d, const D3D12DDIARG_CREATE_SHADER_0026 *a, D3D12DDI_HSHADER h)   { D12CreateShaderStage_0026(d, 4, a, h); }
static VOID APIENTRY D12CreateComputeShader_0026(D3D12DDI_HDEVICE d, const D3D12DDIARG_CREATE_SHADER_0026 *a, D3D12DDI_HSHADER h)  { D12CreateShaderStage_0026(d, 5, a, h); }

/* Map DDI stream-output register declarations onto the exact semantic name/index generated by
 * a740_dxbc_build_sig_chunk() for the preceding VS/DS/GS output signature. */
static bool A740PopulateStreamOutput(
    A740D12ShaderObj *sh, int sigStage,
    const D3D12DDIARG_SIGNATURE_ENTRY_0012 *outSig, UINT numOut,
    const D3D12DDIARG_CREATE_GEOMETRY_SHADER_WITH_STREAM_OUTPUT_0026 *pArgs)
{
    sh->soRasterizedStream = pArgs->RasterizedStream;
    if (pArgs->NumEntries > 0 && pArgs->pOutputStreamDecl) {
        sh->soEntries = (A740D12SoDeclEntry *)calloc(pArgs->NumEntries, sizeof(*sh->soEntries));
        if (!sh->soEntries) return false;

        for (UINT i = 0; i < pArgs->NumEntries; i++) {
            const D3D12DDIARG_STREAM_OUTPUT_DECLARATION_ENTRY &e = pArgs->pOutputStreamDecl[i];
            uint8_t m = e.RegisterMask & 0xFu;
            uint8_t first = 0u, cnt = 0u;
            while (first < 4u && !(m & (1u << first))) first++;
            for (uint8_t b = 0u; b < 4u; b++) {
                if (m & (1u << b)) cnt++;
            }

            sh->soEntries[i].stream         = e.Stream;
            sh->soEntries[i].outputSlot     = (uint8_t)e.OutputSlot;
            sh->soEntries[i].componentCount = cnt ? cnt : 1u;

            if (e.RegisterIndex == 0xFFFFFFFFu) {
                /* Stream-output padding gap */
                sh->soEntries[i].semanticName   = NULL;
                sh->soEntries[i].semanticIndex  = 0u;
                sh->soEntries[i].startComponent = 0u;
                sh->soEntries[i].componentCount = cnt;
                continue;
            }

            bool matched = false;
            for (UINT j = 0; outSig && j < numOut; j++) {
                const D3D12DDIARG_SIGNATURE_ENTRY_0012 &s = outSig[j];
                uint32_t sv = (uint32_t)s.SystemValue;
                uint32_t sMask = (uint32_t)(s.Mask & 0xFu);
                uint32_t sFirst = 0u;
                if (sMask != 0u) {
                    while (sFirst < 4u && !(sMask & (1u << sFirst))) sFirst++;
                }
                uint32_t semIdx = 0u;
                if (sv == 0u || sv == 2u || sv == 3u) semIdx = (s.Register << 2) | sFirst;
                else if (sv >= 11u && sv <= 14u)      semIdx = sv - 11u;
                else if (sv >= 15u && sv <= 16u)      semIdx = sv - 15u;
                else if (sv >= 17u && sv <= 19u)      semIdx = sv - 17u;
                else if (sv == 21u || sv == 22u)      semIdx = sv - 21u;
                else if (sv > 25u && sv < 64u)        semIdx = (s.Register << 2) | sFirst;

                if (s.Register == e.RegisterIndex && s.Stream == e.Stream && (sMask & (1u << first))) {
                    sh->soEntries[i].semanticName   = a740_dxbc_sysval_name(sv, 1, sigStage, s.Register);
                    sh->soEntries[i].semanticIndex  = semIdx;
                    sh->soEntries[i].startComponent = (uint8_t)(first >= sFirst ? (first - sFirst) : 0u);
                    matched = true;
                    break;
                }
            }
            if (!matched) {
                sh->soEntries[i].semanticName   = "__WDDM_REG__";
                sh->soEntries[i].semanticIndex  = (e.RegisterIndex << 2) | first;
                sh->soEntries[i].startComponent = 0u;
            }
        }
        sh->soNumEntries = pArgs->NumEntries;
    }

    if (pArgs->NumStrides > 0 && pArgs->BufferStridesInBytes) {
        sh->soStrides = (uint32_t *)calloc(pArgs->NumStrides, sizeof(uint32_t));
        if (!sh->soStrides) return false;
        memcpy(sh->soStrides, pArgs->BufferStridesInBytes, pArgs->NumStrides * sizeof(uint32_t));
        sh->soNumStrides = pArgs->NumStrides;
    }
    sh->hasStreamOutput = true;
    return true;
}

static SIZE_T APIENTRY D12CalcGsSoSize_0026(D3D12DDI_HDEVICE, const D3D12DDIARG_CREATE_GEOMETRY_SHADER_WITH_STREAM_OUTPUT_0026 *) {
    return sizeof(A740D12ShaderObj);
}
static VOID APIENTRY D12CreateGsSo_0026(
    D3D12DDI_HDEVICE hDev, const D3D12DDIARG_CREATE_GEOMETRY_SHADER_WITH_STREAM_OUTPUT_0026 *pArgs, D3D12DDI_HSHADER hObj)
{
    A740D12Device *dev   = (A740D12Device *)hDev.pDrvPrivate;
    A740D12ShaderObj *sh = (A740D12ShaderObj *)hObj.pDrvPrivate;
    if (!sh) return;
    if (!pArgs) {
        memset(sh, 0, sizeof(*sh));
        A740SetDeviceError(dev, E_INVALIDARG);
        return;
    }

    int sigStage = 2;
    if (pArgs->CreateShader.pShaderCode) {
        D12CreateShaderStage_0026(hDev, 2, &pArgs->CreateShader, hObj);
    } else {
        /* 8.2: Stream output without a geometry shader (VS/DS -> SO): pShaderCode is NULL,
         * while IOSignatures.Standard still describes the preceding VS/DS output signature. */
        memset(sh, 0, sizeof(*sh));
        sh->dev   = dev;
        sh->stage = 0;
        sigStage  = 0;
    }

    const D3D12DDIARG_STAGE_IO_SIGNATURES *sio = pArgs->CreateShader.IOSignatures.Standard;
    const D3D12DDIARG_SIGNATURE_ENTRY_0012 *outSig = sio ? sio->pOutputSignature : NULL;
    UINT numOut = sio ? sio->NumOutputSignatureEntries : 0u;
    if (!A740PopulateStreamOutput(sh, sigStage, outSig, numOut, pArgs)) {
        free(sh->dxbc);      sh->dxbc      = NULL; sh->dxbcSize   = 0;
        free(sh->soEntries); sh->soEntries = NULL; sh->soNumEntries = 0;
        free(sh->soStrides); sh->soStrides = NULL; sh->soNumStrides = 0;
        sh->hasStreamOutput = false;
        A740SetDeviceError(dev, E_OUTOFMEMORY);
    }
}
static VOID APIENTRY D12DestroyShader(D3D12DDI_HDEVICE, D3D12DDI_HSHADER hObj) {
    A740D12ShaderObj *sh = (A740D12ShaderObj *)hObj.pDrvPrivate;
    if (!sh) return;
    free(sh->dxbc);      sh->dxbc      = NULL;
    free(sh->soEntries); sh->soEntries = NULL;
    free(sh->soStrides); sh->soStrides = NULL;
}

/* Root signature & PSO */
static void A740FormatPipeLibName(UINT index, uint16_t outName[9]) {
    static const char hex[] = "0123456789abcdef";
    for (UINT i = 0; i < 8U; i++) {
        UINT shift = 28U - (i * 4U);
        outName[i] = (uint16_t)(unsigned char)hex[(index >> shift) & 0xFu];
    }
    outName[8] = 0u;
}

static SIZE_T APIENTRY D12CalcRootSigSize_0013(D3D12DDI_HDEVICE, const D3D12DDIARG_CREATE_ROOT_SIGNATURE_0013 *) {
    return sizeof(A740D12RootSigObj);
}
static HRESULT APIENTRY D12CreateRootSig_0013(
    D3D12DDI_HDEVICE hDev, const D3D12DDIARG_CREATE_ROOT_SIGNATURE_0013 *pArgs, D3D12DDI_HROOTSIGNATURE hObj)
{
    A740D12Device *dev    = (A740D12Device *)hDev.pDrvPrivate;
    A740D12RootSigObj *rs = (A740D12RootSigObj *)hObj.pDrvPrivate;
    if (!dev || !dev->vk || !rs || !pArgs ||
        pArgs->Version != D3D12DDI_ROOT_SIGNATURE_VERSION_1_1 ||
        !pArgs->pRootSignature_1_1) {
        D12Log("D12 CreateRootSig_0013: INVALIDARG ver=%u pRS=%p dev=%p\n",
               pArgs ? (unsigned)pArgs->Version : 0xFFFFu,
               pArgs ? (const void *)pArgs->pRootSignature_1_1 : NULL, (void *)dev);
        return E_INVALIDARG;
    }

    memset(rs, 0, sizeof(*rs));
    rs->dev = dev;

    const D3D12DDI_ROOT_SIGNATURE_0013 *src = pArgs->pRootSignature_1_1;
    uint32_t totalRanges = 0;
    for (UINT i = 0; i < src->NumParameters; i++) {
        if (src->pRootParameters[i].ParameterType == D3D12DDI_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE)
            totalRanges += src->pRootParameters[i].DescriptorTable.NumDescriptorRanges;
    }

    A740D12RootParam *params     = src->NumParameters ? (A740D12RootParam *)calloc(src->NumParameters, sizeof(*params)) : NULL;
    A740D12DescRange *allRanges  = totalRanges ? (A740D12DescRange *)calloc(totalRanges, sizeof(*allRanges)) : NULL;
    A740D12StaticSampler *samps  = src->NumStaticSamplers ? (A740D12StaticSampler *)calloc(src->NumStaticSamplers, sizeof(*samps)) : NULL;
    if ((src->NumParameters && !params) || (totalRanges && !allRanges) || (src->NumStaticSamplers && !samps)) {
        free(samps); free(allRanges); free(params);
        return E_OUTOFMEMORY;
    }

    uint32_t rCursor = 0;
    for (UINT i = 0; params && i < src->NumParameters; i++) {
        const D3D12DDI_ROOT_PARAMETER_0013 &sp = src->pRootParameters[i];
        A740D12RootParam &dp = params[i];
        dp.parameterType    = (uint32_t)sp.ParameterType;
        dp.shaderVisibility = (uint32_t)sp.ShaderVisibility;
        if (sp.ParameterType == D3D12DDI_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE) {
            dp.numRanges = sp.DescriptorTable.NumDescriptorRanges;
            dp.ranges    = (dp.numRanges && allRanges) ? &allRanges[rCursor] : NULL;
            for (UINT j = 0; j < dp.numRanges && allRanges; j++) {
                const D3D12DDI_DESCRIPTOR_RANGE_0013 &sr = sp.DescriptorTable.pDescriptorRanges[j];
                A740D12DescRange &dr = allRanges[rCursor++];
                dr.rangeType                         = (uint32_t)sr.RangeType;
                dr.numDescriptors                    = sr.NumDescriptors;
                dr.baseShaderRegister                = sr.BaseShaderRegister;
                dr.registerSpace                     = sr.RegisterSpace;
                dr.flags                             = (uint32_t)sr.Flags;
                dr.offsetInDescriptorsFromTableStart = sr.OffsetInDescriptorsFromTableStart;
            }
        } else if (sp.ParameterType == D3D12DDI_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS) {
            dp.shaderRegister = sp.Constants.ShaderRegister;
            dp.registerSpace  = sp.Constants.RegisterSpace;
            dp.num32BitValues = sp.Constants.Num32BitValues;
        } else {
            dp.shaderRegister  = sp.Descriptor.ShaderRegister;
            dp.registerSpace   = sp.Descriptor.RegisterSpace;
            dp.descriptorFlags = (uint32_t)sp.Descriptor.Flags;
        }
    }

    for (UINT i = 0; samps && i < src->NumStaticSamplers; i++) {
        const D3D12DDI_STATIC_SAMPLER &ss = src->pStaticSamplers[i];
        samps[i].filter           = (uint32_t)ss.Filter;
        samps[i].addressU         = (uint32_t)ss.AddressU;
        samps[i].addressV         = (uint32_t)ss.AddressV;
        samps[i].addressW         = (uint32_t)ss.AddressW;
        samps[i].mipLODBias       = ss.MipLODBias;
        samps[i].maxAnisotropy    = ss.MaxAnisotropy;
        samps[i].comparisonFunc   = (uint32_t)ss.ComparisonFunc;
        samps[i].borderColor      = (uint32_t)ss.BorderColor;
        samps[i].minLOD           = ss.MinLOD;
        samps[i].maxLOD           = ss.MaxLOD;
        samps[i].shaderRegister   = ss.ShaderRegister;
        samps[i].registerSpace    = ss.RegisterSpace;
        samps[i].shaderVisibility = (uint32_t)ss.ShaderVisibility;
    }

    A740D12RootSigDesc desc;
    desc.numParameters     = src->NumParameters;
    desc.parameters        = params;
    desc.numStaticSamplers = src->NumStaticSamplers;
    desc.staticSamplers    = samps;
    desc.flags             = (uint32_t)src->Flags;

    rs->vk = A740Vkd3dRootSigCreate(dev->vk, &desc);

    static volatile LONG s_RsLog = 0;
    if (!rs->vk || InterlockedIncrement(&s_RsLog) <= 8) {
        char vkErr[160] = { 0 };
        int32_t vkHr = !rs->vk ? A740Vkd3dGetLastError(vkErr, sizeof(vkErr)) : 0;
        int32_t rem  = !rs->vk ? A740Vkd3dGetDeviceRemovedReason(dev->vk) : 0;
        D12Log("D12 CreateRootSig_0013: params=%u ranges=%u samps=%u flags=0x%x -> vk=%p%s%s (vkHr=0x%08lx rem=0x%08lx)\n",
               src->NumParameters, totalRanges, src->NumStaticSamplers, (unsigned)src->Flags,
               (void *)rs->vk, vkErr[0] ? " err=" : "", vkErr, (unsigned long)vkHr, (unsigned long)rem);
    }

    free(samps);
    free(allRanges);
    free(params);
    return rs->vk ? S_OK : E_FAIL;
}
static VOID APIENTRY D12DestroyRootSig(D3D12DDI_HDEVICE, D3D12DDI_HROOTSIGNATURE hObj) {
    A740D12RootSigObj *rs = (A740D12RootSigObj *)hObj.pDrvPrivate;
    if (rs && rs->vk) { A740Vkd3dRootSigDestroy(rs->vk); rs->vk = NULL; }
}

static SIZE_T APIENTRY D12CalcPsoSize_0033(D3D12DDI_HDEVICE, const D3D12DDIARG_CREATE_PIPELINE_STATE_0033 *) {
    return sizeof(A740D12PsoObj);
}
static HRESULT APIENTRY D12CreatePso_0033(
    D3D12DDI_HDEVICE hDev, const D3D12DDIARG_CREATE_PIPELINE_STATE_0033 *pArgs,
    D3D12DDI_HPIPELINESTATE hObj, D3D12DDI_HRTPIPELINESTATE)
{
    A740D12Device *dev = (A740D12Device *)hDev.pDrvPrivate;
    A740D12PsoObj *pso = (A740D12PsoObj *)hObj.pDrvPrivate;
    if (!dev || !dev->vk || !pso || !pArgs) return E_INVALIDARG;

    memset(pso, 0, sizeof(*pso));
    pso->dev = dev;

    A740D12RootSigObj *rs  = (A740D12RootSigObj *)pArgs->hRootSignature.pDrvPrivate;
    A740D12ShaderObj  *cs  = (A740D12ShaderObj *)pArgs->hComputeShader.pDrvPrivate;
    A740D12PipeLibObj *lib = (A740D12PipeLibObj *)pArgs->LibraryReference.hLibrary.pDrvPrivate;

    if (cs != NULL) {
        if (!cs->dxbc || cs->dxbcSize == 0) {
            D12Log("D12 CreatePso_0033(cs): INVALIDARG cs->dxbc=%p sz=%zu\n", (void *)cs->dxbc, cs->dxbcSize);
            return E_INVALIDARG;
        }
        A740D12ShaderBytecode bc = { cs->dxbc, cs->dxbcSize };
        if (lib) {
            if (!lib->vkLib) {
                D12Log("D12 CreatePso_0033(cs,lib): INVALIDARG vkLib=NULL\n");
                return E_INVALIDARG;
            }
            uint16_t name[9];
            A740FormatPipeLibName(pArgs->LibraryReference.PipelineIndex, name);
            int32_t hrLoad = 0;
            pso->vk = A740Vkd3dPipeLibLoadComputePso(dev->vk, lib->vkLib, name, rs ? rs->vk : NULL, bc, &hrLoad);
            if (pso->vk)
                return S_OK;
            HRESULT hr = FAILED((HRESULT)hrLoad) ? (HRESULT)hrLoad : E_INVALIDARG;
            if (hr == D3D12_ERROR_DRIVER_VERSION_MISMATCH || hr == D3D12_ERROR_ADAPTER_NOT_FOUND) {
                D12Log("D12 CreatePso_0033(cs,lib): idx=%u hr=0x%08lx (mismatch)\n",
                       pArgs->LibraryReference.PipelineIndex, (unsigned long)hr);
                return hr;
            }
            /* Cache miss (e.g. legacy 0-byte UMD blob inside a valid d3d12core TOC):
             * fall through to compile from pArgs and populate lib->vkLib for future loads. */
            static volatile LONG s_CsLibMissLog = 0;
            if (InterlockedIncrement(&s_CsLibMissLog) <= 8) {
                D12Log("D12 CreatePso_0033(cs,lib): idx=%u miss hr=0x%08lx -> fallback compile\n",
                       pArgs->LibraryReference.PipelineIndex, (unsigned long)hr);
            }
        }
        pso->vk = A740Vkd3dComputePsoCreate(dev->vk, rs ? rs->vk : NULL, bc);
        if (pso->vk && lib && lib->vkLib) {
            uint16_t name[9];
            A740FormatPipeLibName(pArgs->LibraryReference.PipelineIndex, name);
            (void)A740Vkd3dPipeLibStore(lib->vkLib, name, pso->vk);
        }
        static volatile LONG s_CsPsoLog = 0;
        if (!pso->vk || InterlockedIncrement(&s_CsPsoLog) <= 8) {
            char vkErr[160] = { 0 };
            int32_t vkHr = !pso->vk ? A740Vkd3dGetLastError(vkErr, sizeof(vkErr)) : 0;
            int32_t rem  = !pso->vk ? A740Vkd3dGetDeviceRemovedReason(dev->vk) : 0;
            D12Log("D12 CreatePso_0033(vkd3d): compute=1 vkPso=%p csSz=%zu%s%s (vkHr=0x%08lx rem=0x%08lx)\n",
                   (void *)pso->vk, cs->dxbcSize, vkErr[0] ? " err=" : "", vkErr,
                   (unsigned long)vkHr, (unsigned long)rem);
        }
        return pso->vk ? S_OK : E_FAIL;
    }

    A740D12ShaderObj       *vs  = (A740D12ShaderObj *)pArgs->hVertexShader.pDrvPrivate;
    A740D12ShaderObj       *ps  = (A740D12ShaderObj *)pArgs->hPixelShader.pDrvPrivate;
    A740D12ShaderObj       *ds  = (A740D12ShaderObj *)pArgs->hDomainShader.pDrvPrivate;
    A740D12ShaderObj       *hs  = (A740D12ShaderObj *)pArgs->hHullShader.pDrvPrivate;
    A740D12ShaderObj       *gs  = (A740D12ShaderObj *)pArgs->hGeometryShader.pDrvPrivate;
    A740D12ElemLayoutObj   *el  = (A740D12ElemLayoutObj *)pArgs->hElementLayout.pDrvPrivate;
    A740D12BlendObj        *bl  = (A740D12BlendObj *)pArgs->hBlendState.pDrvPrivate;
    A740D12DepthStencilObj *dss = (A740D12DepthStencilObj *)pArgs->hDepthStencilState.pDrvPrivate;
    A740D12RasterizerObj   *ra  = (A740D12RasterizerObj *)pArgs->hRasterizerState.pDrvPrivate;

    A740D12GraphicsPsoDesc g;
    memset(&g, 0, sizeof(g));
    g.rootSig = rs ? rs->vk : NULL;
    if (vs && vs->dxbc) { g.vs.code = vs->dxbc; g.vs.size = vs->dxbcSize; }
    if (ps && ps->dxbc) { g.ps.code = ps->dxbc; g.ps.size = ps->dxbcSize; }
    if (ds && ds->dxbc) { g.ds.code = ds->dxbc; g.ds.size = ds->dxbcSize; }
    if (hs && hs->dxbc) { g.hs.code = hs->dxbc; g.hs.size = hs->dxbcSize; }
    /* 8.2: Attach stream output even when gs->dxbc == NULL (VS/DS stream output without GS) */
    if (gs) {
        if (gs->dxbc && gs->dxbcSize > 0) {
            g.gs.code = gs->dxbc;
            g.gs.size = gs->dxbcSize;
        }
        if (gs->hasStreamOutput) {
            g.so.entries          = gs->soEntries;
            g.so.numEntries       = gs->soNumEntries;
            g.so.bufferStrides    = gs->soStrides;
            g.so.numStrides       = gs->soNumStrides;
            g.so.rasterizedStream = gs->soRasterizedStream;
        }
    }
    if (bl) {
        g.blend = bl->desc;
    } else {
        for (int i = 0; i < 8; i++) g.blend.rt[i].writeMask = 0xFu;
    }
    g.sampleMask = pArgs->SampleMask;
    if (ra) {
        g.rasterizer = ra->desc;
    } else {
        g.rasterizer.fillMode        = 3u; /* SOLID */
        g.rasterizer.cullMode        = 3u; /* BACK */
        g.rasterizer.depthClipEnable = 1u;
    }
    if (dss) {
        g.depthStencil = dss->desc;
    } else {
        g.depthStencil.depthEnable    = 1u;
        g.depthStencil.depthWriteMask = A740_D12_DEPTH_WRITE_MASK_ALL;
        g.depthStencil.depthFunc      = A740_D12_COMPARISON_LESS;
        A740FillDepthStencilOp(&g.depthStencil.frontFace, NULL, FALSE, 0u, 0u);
        A740FillDepthStencilOp(&g.depthStencil.backFace, NULL, FALSE, 0u, 0u);
    }
    if (el && el->elements && el->numElements > 0) {
        g.inputElements    = el->elements;
        g.numInputElements = el->numElements;
    }
    g.ibStripCutValue       = (uint32_t)pArgs->IBStripCutValue;
    g.primitiveTopologyType = (uint32_t)pArgs->PrimitiveTopologyType;
    g.numRenderTargets      = pArgs->NumRenderTargets;
    for (int i = 0; i < 8; i++) g.rtvFormats[i] = (uint32_t)pArgs->RTVFormats[i];
    g.dsvFormat     = (uint32_t)pArgs->DSVFormat;
    g.sampleCount   = pArgs->SampleDesc.Count ? pArgs->SampleDesc.Count : 1u;
    g.sampleQuality = pArgs->SampleDesc.Quality;

    A740D12ViewInstanceLoc viLocs[4];
    if (pArgs->ViewInstancingDesc.ViewInstanceCount > 0 && pArgs->ViewInstancingDesc.pViewInstanceLocations) {
        UINT vc = pArgs->ViewInstancingDesc.ViewInstanceCount;
        if (vc > 4U) vc = 4U;
        for (UINT i = 0; i < vc; i++) {
            viLocs[i].viewportArrayIndex     = pArgs->ViewInstancingDesc.pViewInstanceLocations[i].ViewportArrayIndex;
            viLocs[i].renderTargetArrayIndex = pArgs->ViewInstancingDesc.pViewInstanceLocations[i].RenderTargetArrayIndex;
        }
        g.viewInstanceCount   = vc;
        g.viewInstanceLocs    = viLocs;
        g.viewInstancingFlags = (uint32_t)pArgs->ViewInstancingDesc.Flags;
    }

    if (lib) {
        if (!lib->vkLib) {
            D12Log("D12 CreatePso_0033(gfx,lib): INVALIDARG vkLib=NULL\n");
            return E_INVALIDARG;
        }
        uint16_t name[9];
        A740FormatPipeLibName(pArgs->LibraryReference.PipelineIndex, name);
        int32_t hrLoad = 0;
        pso->vk = A740Vkd3dPipeLibLoadGraphicsPso(dev->vk, lib->vkLib, name, &g, &hrLoad);
        if (pso->vk)
            return S_OK;
        HRESULT hr = FAILED((HRESULT)hrLoad) ? (HRESULT)hrLoad : E_INVALIDARG;
        if (hr == D3D12_ERROR_DRIVER_VERSION_MISMATCH || hr == D3D12_ERROR_ADAPTER_NOT_FOUND) {
            D12Log("D12 CreatePso_0033(gfx,lib): idx=%u rts=%u hr=0x%08lx (mismatch)\n",
                   pArgs->LibraryReference.PipelineIndex, pArgs->NumRenderTargets, (unsigned long)hr);
            return hr;
        }
        /* Cache miss (e.g. legacy 0-byte UMD blob inside a valid d3d12core TOC):
         * fall through to compile from pArgs and populate lib->vkLib for future loads. */
        static volatile LONG s_GfxLibMissLog = 0;
        if (InterlockedIncrement(&s_GfxLibMissLog) <= 8) {
            D12Log("D12 CreatePso_0033(gfx,lib): idx=%u rts=%u miss hr=0x%08lx -> fallback compile\n",
                   pArgs->LibraryReference.PipelineIndex, pArgs->NumRenderTargets, (unsigned long)hr);
        }
    }

    pso->vk = A740Vkd3dGraphicsPsoCreate(dev->vk, &g);
    if (pso->vk && lib && lib->vkLib) {
        uint16_t name[9];
        A740FormatPipeLibName(pArgs->LibraryReference.PipelineIndex, name);
        (void)A740Vkd3dPipeLibStore(lib->vkLib, name, pso->vk);
    }
    static volatile LONG s_GfxPsoLog = 0;
    if (!pso->vk || InterlockedIncrement(&s_GfxPsoLog) <= 8) {
        char vkErr[160] = { 0 };
        int32_t vkHr = !pso->vk ? A740Vkd3dGetLastError(vkErr, sizeof(vkErr)) : 0;
        int32_t rem  = !pso->vk ? A740Vkd3dGetDeviceRemovedReason(dev->vk) : 0;
        D12Log("D12 CreatePso_0033(vkd3d): compute=0 rts=%u dsv=%u vs=%zu ps=%zu rs=%p vkPso=%p%s%s (vkHr=0x%08lx rem=0x%08lx)\n",
               pArgs->NumRenderTargets, (unsigned)pArgs->DSVFormat, g.vs.size, g.ps.size,
               (void *)g.rootSig, (void *)pso->vk, vkErr[0] ? " err=" : "", vkErr,
               (unsigned long)vkHr, (unsigned long)rem);
    }
    return pso->vk ? S_OK : E_FAIL;
}

static SIZE_T APIENTRY D12CalcPsoSize_0075(D3D12DDI_HDEVICE, const D3D12DDIARG_CREATE_PIPELINE_STATE_0075 *) {
    return sizeof(A740D12PsoObj);
}
static HRESULT APIENTRY D12CreatePso_0075(
    D3D12DDI_HDEVICE hDev, const D3D12DDIARG_CREATE_PIPELINE_STATE_0075 *pArgs,
    D3D12DDI_HPIPELINESTATE hObj, D3D12DDI_HRTPIPELINESTATE hRTObj)
{
    if (!pArgs) {
        D12Log("D12 CreatePso_0075: INVALIDARG pArgs=NULL\n");
        return E_INVALIDARG;
    }
    if (pArgs->hMeshShader.pDrvPrivate || pArgs->hAmplificationShader.pDrvPrivate) {
        D12Log("D12 CreatePso_0075: E_NOTIMPL mesh=%p amp=%p\n",
               pArgs->hMeshShader.pDrvPrivate, pArgs->hAmplificationShader.pDrvPrivate);
        return E_NOTIMPL;
    }
    static volatile LONG s_Pso75Log = 0;
    if (InterlockedIncrement(&s_Pso75Log) <= 12) {
        D12Log("D12 CreatePso_0075: enter cs=%p vs=%p ps=%p rs=%p lib=%p rts=%u dsv=%u smp=%u\n",
               pArgs->hComputeShader.pDrvPrivate, pArgs->hVertexShader.pDrvPrivate,
               pArgs->hPixelShader.pDrvPrivate, pArgs->hRootSignature.pDrvPrivate,
               pArgs->LibraryReference.hLibrary.pDrvPrivate, pArgs->NumRenderTargets,
               (unsigned)pArgs->DSVFormat, pArgs->SampleDesc.Count);
    }
#if defined(__clang__) || defined(__GNUC__)
    static_assert(__builtin_offsetof(D3D12DDIARG_CREATE_PIPELINE_STATE_0075, hMeshShader) ==
                  sizeof(D3D12DDIARG_CREATE_PIPELINE_STATE_0033),
                  "D3D12DDIARG_CREATE_PIPELINE_STATE_0075 prefix must match 0033");
#else
    static_assert(offsetof(D3D12DDIARG_CREATE_PIPELINE_STATE_0075, hMeshShader) ==
                  sizeof(D3D12DDIARG_CREATE_PIPELINE_STATE_0033),
                  "D3D12DDIARG_CREATE_PIPELINE_STATE_0075 prefix must match 0033");
#endif
    D3D12DDIARG_CREATE_PIPELINE_STATE_0033 legacyArgs;
    memcpy(&legacyArgs, pArgs, sizeof(legacyArgs));
    return D12CreatePso_0033(hDev, &legacyArgs, hObj, hRTObj);
}
static VOID APIENTRY D12DestroyPso(D3D12DDI_HDEVICE, D3D12DDI_HPIPELINESTATE hObj) {
    A740D12PsoObj *pso = (A740D12PsoObj *)hObj.pDrvPrivate;
    if (pso && pso->vk) { A740Vkd3dPsoDestroy(pso->vk); pso->vk = NULL; }
}

/* Command Queues, Pools, Recorders, Lists & Fences */
static SIZE_T APIENTRY D12CalcCmdQueueSize_0023(D3D12DDI_HDEVICE, const D3D12DDIARG_CREATECOMMANDQUEUE_0023 *) {
    return sizeof(A740D12CommandQueue);
}
static void A740ReleaseCmdQueue(A740D12Device *dev, A740D12CommandQueue *q) {
    if (!q) return;

    if (q->workerThread) {
        AcquireSRWLockExclusive(&q->lock);
        q->exiting = true;
        ReleaseSRWLockExclusive(&q->lock);
        if (q->wakeEvent) SetEvent(q->wakeEvent);
        WaitForSingleObject(q->workerThread, INFINITE);
        CloseHandle(q->workerThread);
        q->workerThread = NULL;
    }

    for (UINT i = 0; i < q->pendingCount; i++) {
        HANDLE ev = q->pending[(q->pendingHead + i) % q->pendingCap].event;
        if (ev) CloseHandle(ev);
    }
    for (UINT i = 0; i < q->freeCount; i++) {
        if (q->freeEvents[i]) CloseHandle(q->freeEvents[i]);
    }
    free(q->pending);    q->pending    = NULL; q->pendingCount = q->pendingHead = q->pendingCap = 0;
    free(q->freeEvents); q->freeEvents = NULL; q->freeCount = q->freeCap = 0;

    /* Destroy WDDM context AFTER worker finishes so every doneFence wait is already released. */
    if (dev && q->hWddmCtx && dev->hasUmCallbacks && dev->umCallbacks.pfnDestroyContextCb) {
        D3DDDICB_DESTROYCONTEXT dc;
        memset(&dc, 0, sizeof(dc));
        dc.hContext = q->hWddmCtx;
        dev->umCallbacks.pfnDestroyContextCb(q->hRTQueue, &dc);
        q->hWddmCtx = NULL;
    }
    if (dev && q->doneFence && dev->hasKtCallbacks && dev->ktCallbacks.pfnDestroySynchronizationObjectCb) {
        D3DDDICB_DESTROYSYNCHRONIZATIONOBJECT ds;
        memset(&ds, 0, sizeof(ds));
        ds.hSyncObject = q->doneFence;
        dev->ktCallbacks.pfnDestroySynchronizationObjectCb(dev->hRTDevice.handle, &ds);
        q->doneFence = 0;
    }
    if (q->wakeEvent) { CloseHandle(q->wakeEvent); q->wakeEvent = NULL; }
    if (q->doneEvent) { CloseHandle(q->doneEvent); q->doneEvent = NULL; }
    if (q->execFence)  { A740Vkd3dFenceDestroy(q->execFence);  q->execFence  = NULL; }
    if (q->admitFence) { A740Vkd3dFenceDestroy(q->admitFence); q->admitFence = NULL; }
    if (q->vkQueue)    { A740Vkd3dQueueDestroy(q->vkQueue);    q->vkQueue    = NULL; }
    DeleteCriticalSection(&q->submitLock);
    q->hasFenceBridge = false;
}

static HRESULT APIENTRY D12CreateCmdQueue_0023(
    D3D12DDI_HDEVICE hDev, const D3D12DDIARG_CREATECOMMANDQUEUE_0023 *pArgs,
    D3D12DDI_HCOMMANDQUEUE hQueue, D3D12DDI_HRTCOMMANDQUEUE hRTQueue)
{
    A740D12Device *dev = (A740D12Device *)hDev.pDrvPrivate;
    if (!dev || !dev->vk || !pArgs || !hQueue.pDrvPrivate) return E_INVALIDARG;
    const UINT validQueueMask = (UINT)(D3D12DDI_COMMAND_QUEUE_FLAG_3D |
                                       D3D12DDI_COMMAND_QUEUE_FLAG_COMPUTE |
                                       D3D12DDI_COMMAND_QUEUE_FLAG_COPY);
    if (((UINT)pArgs->QueueFlags & validQueueMask) == 0u ||
        ((UINT)pArgs->QueueFlags & ~validQueueMask) != 0u) {
        D12Log("D12 CreateCommandQueue_0023: reject unsupported QueueFlags=0x%x\n",
               (UINT)pArgs->QueueFlags);
        return E_INVALIDARG;
    }
    if (((UINT)pArgs->QueueCreationFlags & ~(UINT)D3D12DDI_COMMAND_QUEUE_CREATION_FLAG_GLOBAL_REALTIME_PRIORITY) != 0u) {
        D12Log("D12 CreateCommandQueue_0023: reject invalid QueueCreationFlags=0x%x\n",
               (UINT)pArgs->QueueCreationFlags);
        return E_INVALIDARG;
    }
    A740D12CommandQueue *q = (A740D12CommandQueue *)hQueue.pDrvPrivate;
    memset(q, 0, sizeof(*q));
    q->dev      = dev;
    q->hRTQueue = hRTQueue;
    q->flags    = pArgs->QueueFlags;
    q->clType   = A740ClTypeFromQueueFlags(pArgs->QueueFlags);
    q->nodeMask = pArgs->NodeMask ? pArgs->NodeMask : 1U;
    InitializeCriticalSection(&q->submitLock);
    InitializeSRWLock(&q->lock);
    InitializeConditionVariable(&q->retiredCv);

    q->vkQueue = A740Vkd3dQueueCreate(dev->vk, q->clType);
    if (!q->vkQueue) {
        DeleteCriticalSection(&q->submitLock);
        return E_FAIL;
    }

    if (dev->hasUmCallbacks && dev->umCallbacks.pfnCreateContextCb) {
        D3DDDICB_CREATECONTEXT cc;
        memset(&cc, 0, sizeof(cc));
        HRESULT hrCtx = dev->umCallbacks.pfnCreateContextCb(hRTQueue, &cc);
        if (FAILED(hrCtx)) {
            memset(&cc, 0, sizeof(cc));
            cc.NodeOrdinal    = 0;
            cc.EngineAffinity = 1;
            hrCtx = dev->umCallbacks.pfnCreateContextCb(hRTQueue, &cc);
        }
        if (FAILED(hrCtx)) {
            D12Log("D12 CreateCommandQueue_0023: CreateContextCb FAIL hr=0x%08lx\n", (unsigned long)hrCtx);
            A740ReleaseCmdQueue(dev, q);
            return hrCtx;
        }
        q->hWddmCtx = cc.hContext;
    }

    /* Install WDDM monitored-fence <-> vkd3d execution bridge. */
    bool canBridge = q->hWddmCtx != NULL && dev->hasKtCallbacks &&
                     dev->ktCallbacks.pfnCreateSynchronizationObject2Cb != NULL &&
                     dev->ktCallbacks.pfnDestroySynchronizationObjectCb != NULL &&
                     dev->ktCallbacks.pfnSignalSynchronizationObjectFromGpu2Cb != NULL &&
                     dev->ktCallbacks.pfnWaitForSynchronizationObjectFromGpuCb != NULL &&
                     dev->ktCallbacks.pfnSignalSynchronizationObjectFromCpuCb != NULL;
    if (canBridge) {
        q->execFence  = A740Vkd3dFenceCreate(dev->vk, 0ULL);
        q->admitFence = A740Vkd3dFenceCreate(dev->vk, 0ULL);
        D3DDDICB_CREATESYNCHRONIZATIONOBJECT2 fobj;
        memset(&fobj, 0, sizeof(fobj));
        fobj.Info.Type = D3DDDI_MONITORED_FENCE;
        fobj.Info.MonitoredFence.InitialFenceValue = 0ULL;
        HRESULT hrF = (q->execFence && q->admitFence)
            ? dev->ktCallbacks.pfnCreateSynchronizationObject2Cb(dev->hRTDevice.handle, &fobj)
            : E_OUTOFMEMORY;
        if (SUCCEEDED(hrF)) {
            q->doneFence = fobj.hSyncObject;
            q->wakeEvent = CreateEventW(NULL, FALSE, FALSE, NULL);
            q->doneEvent = CreateEventW(NULL, FALSE, FALSE, NULL);
            if (q->wakeEvent && q->doneEvent) {
                q->workerThread = CreateThread(NULL, 0, A740D12QueueWorker, q, 0, NULL);
            }
            if (q->workerThread) {
                q->hasFenceBridge = true;
            } else {
                D12Log("D12 CreateCommandQueue_0023: worker/event init FAIL err=%lu (falling back)\n",
                       (unsigned long)GetLastError());
                if (q->doneFence) {
                    D3DDDICB_DESTROYSYNCHRONIZATIONOBJECT ds;
                    memset(&ds, 0, sizeof(ds));
                    ds.hSyncObject = q->doneFence;
                    dev->ktCallbacks.pfnDestroySynchronizationObjectCb(dev->hRTDevice.handle, &ds);
                    q->doneFence = 0;
                }
                if (q->wakeEvent) { CloseHandle(q->wakeEvent); q->wakeEvent = NULL; }
                if (q->doneEvent) { CloseHandle(q->doneEvent); q->doneEvent = NULL; }
                if (q->execFence)  { A740Vkd3dFenceDestroy(q->execFence);  q->execFence  = NULL; }
                if (q->admitFence) { A740Vkd3dFenceDestroy(q->admitFence); q->admitFence = NULL; }
            }
        } else {
            D12Log("D12 CreateCommandQueue_0023: CreateSyncObj2(MONITORED_FENCE) FAIL hr=0x%08lx\n",
                   (unsigned long)hrF);
            if (q->execFence)  { A740Vkd3dFenceDestroy(q->execFence);  q->execFence  = NULL; }
            if (q->admitFence) { A740Vkd3dFenceDestroy(q->admitFence); q->admitFence = NULL; }
        }
    }

    D12Log("D12 CreateCommandQueue_0023(vkd3d): flags=0x%x clType=%u ctx=%p bridge=%d doneFence=0x%x\n",
           (UINT)q->flags, q->clType, (void *)q->hWddmCtx, q->hasFenceBridge ? 1 : 0, (UINT)q->doneFence);
    return S_OK;
}
static VOID APIENTRY D12DestroyCmdQueue_0023(D3D12DDI_HDEVICE hDev, D3D12DDI_HCOMMANDQUEUE hQueue) {
    A740D12Device *dev     = (A740D12Device *)hDev.pDrvPrivate;
    A740D12CommandQueue *q = (A740D12CommandQueue *)hQueue.pDrvPrivate;
    if (!q) return;
    D12Log("D12 DestroyCommandQueue: q=%p bridge=%d ecls=%llu gated=%llu signaled=%llu/%llu\n",
           (void *)q, q->hasFenceBridge ? 1 : 0, (unsigned long long)q->eclCount,
           (unsigned long long)q->gatedCount, (unsigned long long)q->signaled,
           (unsigned long long)q->submitted);
    A740ReleaseCmdQueue(dev, q);
}

static SIZE_T APIENTRY D12CalcCmdQueueSize_0050(D3D12DDI_HDEVICE, const D3D12DDIARG_CREATECOMMANDQUEUE_0050 *) {
    return sizeof(A740D12CommandQueue);
}

static HRESULT APIENTRY D12CreateCmdQueue_0050(
    D3D12DDI_HDEVICE hDev, const D3D12DDIARG_CREATECOMMANDQUEUE_0050 *pArgs,
    D3D12DDI_HCOMMANDQUEUE hQueue, D3D12DDI_HRTCOMMANDQUEUE hRTQueue)
{
    if (!pArgs) return E_INVALIDARG;
    if (pArgs->SchedulingGroup.pDrvPrivate) return E_NOTIMPL;
    D3D12DDIARG_CREATECOMMANDQUEUE_0023 legacyArgs;
    memset(&legacyArgs, 0, sizeof(legacyArgs));
    legacyArgs.QueueFlags         = pArgs->QueueFlags;
    legacyArgs.NodeMask           = pArgs->NodeMask;
    legacyArgs.QueueCreationFlags = pArgs->QueueCreationFlags;
    return D12CreateCmdQueue_0023(hDev, &legacyArgs, hQueue, hRTQueue);
}

static SIZE_T APIENTRY D12CalcCmdPoolSize_0040(D3D12DDI_HDEVICE, const D3D12DDIARG_CREATE_COMMAND_POOL_0040 *) {
    return sizeof(A740D12CommandPool);
}
static HRESULT APIENTRY D12CreateCmdPool_0040(
    D3D12DDI_HDEVICE hDev, const D3D12DDIARG_CREATE_COMMAND_POOL_0040 *, D3D12DDI_HCOMMANDPOOL_0040 hPool)
{
    if (!hPool.pDrvPrivate) return E_INVALIDARG;
    A740D12CommandPool *p = (A740D12CommandPool *)hPool.pDrvPrivate;
    memset(p, 0, sizeof(*p));
    p->dev = (A740D12Device *)hDev.pDrvPrivate;
    return S_OK;
}
static VOID APIENTRY D12DestroyCmdPool_0040(D3D12DDI_HDEVICE, D3D12DDI_HCOMMANDPOOL_0040 hPool) {
    A740D12CommandPool *p = (A740D12CommandPool *)hPool.pDrvPrivate;
    if (!p) return;
    for (int i = 0; i < 4; i++) {
        if (p->allocs[i]) {
            A740Vkd3dAllocatorDestroy(p->allocs[i]);
            p->allocs[i] = NULL;
        }
    }
}
static VOID APIENTRY D12ResetCmdPool_0040(D3D12DDI_HDEVICE, D3D12DDI_HCOMMANDPOOL_0040 hPool) {
    A740D12CommandPool *p = (A740D12CommandPool *)hPool.pDrvPrivate;
    if (!p) return;
    for (int i = 0; i < 4; i++) {
        if (p->allocs[i] && p->dev && p->dev->vk)
            A740Vkd3dAllocatorReset(p->dev->vk, p->allocs[i]);
    }
    p->resetCount++;
}

static SIZE_T APIENTRY D12CalcCmdRecorderSize_0040(D3D12DDI_HDEVICE, const D3D12DDIARG_CREATE_COMMAND_RECORDER_0040 *) {
    return sizeof(A740D12CommandRecorder);
}
static HRESULT APIENTRY D12CreateCmdRecorder_0040(
    D3D12DDI_HDEVICE hDev, const D3D12DDIARG_CREATE_COMMAND_RECORDER_0040 *pArgs, D3D12DDI_HCOMMANDRECORDER_0040 hRec)
{
    if (!hRec.pDrvPrivate) return E_INVALIDARG;
    A740D12CommandRecorder *r = (A740D12CommandRecorder *)hRec.pDrvPrivate;
    memset(r, 0, sizeof(*r));
    r->dev        = (A740D12Device *)hDev.pDrvPrivate;
    r->queueFlags = pArgs ? pArgs->QueueFlags : D3D12DDI_COMMAND_QUEUE_FLAG_NONE;
    return S_OK;
}
static VOID APIENTRY D12DestroyCmdRecorder_0040(D3D12DDI_HDEVICE, D3D12DDI_HCOMMANDRECORDER_0040) {}
static VOID APIENTRY D12SetCmdPoolTarget_0040(
    D3D12DDI_HDEVICE, D3D12DDI_HCOMMANDRECORDER_0040 hRec, D3D12DDI_HCOMMANDPOOL_0040 hPool)
{
    A740D12CommandRecorder *r = (A740D12CommandRecorder *)hRec.pDrvPrivate;
    if (r) r->pool = (A740D12CommandPool *)hPool.pDrvPrivate;
}

static SIZE_T APIENTRY D12CalcCmdListSize_0040(D3D12DDI_HDEVICE, const D3D12DDIARG_CREATE_COMMAND_LIST_0040 *) {
    return sizeof(A740D12CommandList);
}
static HRESULT APIENTRY D12CreateCmdList_0040(
    D3D12DDI_HDEVICE hDev, const D3D12DDIARG_CREATE_COMMAND_LIST_0040 *pArgs,
    D3D12DDI_HCOMMANDLIST hCl, D3D12DDI_HRTCOMMANDLIST hRTCl)
{
    A740D12Device *dev = (A740D12Device *)hDev.pDrvPrivate;
    if (!dev || !dev->vk || !pArgs || !hCl.pDrvPrivate) return E_INVALIDARG;
    A740D12CommandList *cl = (A740D12CommandList *)hCl.pDrvPrivate;
    memset(cl, 0, sizeof(*cl));
    cl->dev            = dev;
    cl->hRTCommandList = hRTCl;
    cl->type           = pArgs->Type;
    cl->clType         = A740ClTypeFromDdi(pArgs->Type, pArgs->QueueFlags);
    cl->closed         = true;
    cl->vkCl           = A740Vkd3dCmdListCreate(dev->vk, cl->clType);
    if (!cl->vkCl) return E_FAIL;

    if (dev->hasUmCallbacks && dev->umCallbacks.pfnSetCommandListDDITableCb && dev->adapter)
        dev->umCallbacks.pfnSetCommandListDDITableCb(hRTCl, dev->adapter->clTables[0]);

    D12Log("D12 CreateCommandList_0040(vkd3d): type=%u qf=0x%x clType=%u vkCl=%p\n",
           (UINT)cl->type, (UINT)pArgs->QueueFlags, cl->clType, (void *)cl->vkCl);
    return S_OK;
}
static VOID APIENTRY D12DestroyCmdList(D3D12DDI_HDEVICE, D3D12DDI_HCOMMANDLIST hCl) {
    A740D12CommandList *cl = (A740D12CommandList *)hCl.pDrvPrivate;
    if (!cl) return;
    if (cl->vkCl)          { A740Vkd3dCmdListDestroy(cl->vkCl);          cl->vkCl          = NULL; }
    if (cl->fallbackAlloc) { A740Vkd3dAllocatorDestroy(cl->fallbackAlloc); cl->fallbackAlloc = NULL; }
}

static SIZE_T APIENTRY D12CalcFenceSize(D3D12DDI_HDEVICE, const D3D12DDIARG_CREATE_FENCE *) {
    return sizeof(A740D12Fence);
}
static HRESULT APIENTRY D12CreateFence(
    D3D12DDI_HDEVICE hDev, D3D12DDI_HFENCE hFence, const D3D12DDIARG_CREATE_FENCE *pArgs)
{
    A740D12Device *dev = (A740D12Device *)hDev.pDrvPrivate;
    A740D12Fence *f    = (A740D12Fence *)hFence.pDrvPrivate;
    if (!dev || !dev->vk || !f || !pArgs) return E_INVALIDARG;
    memset(f, 0, sizeof(*f));
    f->dev     = dev;
    f->vkFence = A740Vkd3dFenceCreate(dev->vk, 0);
    return f->vkFence ? S_OK : E_FAIL;
}
static VOID APIENTRY D12DestroyFence(D3D12DDI_HDEVICE, D3D12DDI_HFENCE hFence) {
    A740D12Fence *f = (A740D12Fence *)hFence.pDrvPrivate;
    if (f && f->vkFence) { A740Vkd3dFenceDestroy(f->vkFence); f->vkFence = NULL; }
}

/* Descriptor Heaps (1:1 Zero-Translation Pass-Through to vkd3d-proton!) */
static SIZE_T APIENTRY D12CalcDescHeapSize(D3D12DDI_HDEVICE, const D3D12DDIARG_CREATE_DESCRIPTOR_HEAP_0001 *) {
    return sizeof(A740D12DescriptorHeap);
}
static HRESULT APIENTRY D12CreateDescHeap(
    D3D12DDI_HDEVICE hDev, const D3D12DDIARG_CREATE_DESCRIPTOR_HEAP_0001 *pArgs, D3D12DDI_HDESCRIPTORHEAP hHeap)
{
    A740D12Device *dev        = (A740D12Device *)hDev.pDrvPrivate;
    A740D12DescriptorHeap *dh = (A740D12DescriptorHeap *)hHeap.pDrvPrivate;
    if (!dev || !dev->vk || !dh || !pArgs) return E_INVALIDARG;

    memset(dh, 0, sizeof(*dh));
    dh->dev            = dev;
    dh->type           = pArgs->Type;
    dh->numDescriptors = pArgs->NumDescriptors;
    /* CRITICAL: D3D12DDI_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE = 0x2 (NOT 0x1!) */
    uint32_t shaderVis = (pArgs->Flags & D3D12DDI_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE) ? 1u : 0u;
    dh->vkHeap = A740Vkd3dDescHeapCreate(dev->vk, (uint32_t)pArgs->Type, dh->numDescriptors,
                                         shaderVis, &dh->cpuStart, &dh->gpuStart);
    if (dh->vkHeap && !shaderVis && dh->gpuStart == 0ULL) {
        /* Every DDI heap needs a non-zero GPU handle distinct from shader-visible handles. */
        dh->gpuStart = (1ULL << 62) | dh->cpuStart;
    }
    static volatile LONG s_DhLog = 0;
    if (!dh->vkHeap || InterlockedIncrement(&s_DhLog) <= 8) {
        char vkErr[160] = { 0 };
        int32_t vkHr = !dh->vkHeap ? A740Vkd3dGetLastError(vkErr, sizeof(vkErr)) : 0;
        D12Log("D12 CreateDescHeap: type=%u num=%u flags=0x%x sv=%u -> vkHeap=%p%s%s (vkHr=0x%08lx)\n",
               (unsigned)pArgs->Type, pArgs->NumDescriptors, (unsigned)pArgs->Flags, shaderVis,
               (void *)dh->vkHeap, vkErr[0] ? " err=" : "", vkErr, (unsigned long)vkHr);
    }
    return dh->vkHeap ? S_OK : E_OUTOFMEMORY;
}
static VOID APIENTRY D12DestroyDescHeap(D3D12DDI_HDEVICE, D3D12DDI_HDESCRIPTORHEAP hHeap) {
    A740D12DescriptorHeap *dh = (A740D12DescriptorHeap *)hHeap.pDrvPrivate;
    if (dh && dh->vkHeap) { A740Vkd3dDescHeapDestroy(dh->vkHeap); dh->vkHeap = NULL; }
}
static UINT APIENTRY D12GetDescSize(D3D12DDI_HDEVICE hDev, D3D12DDI_DESCRIPTOR_HEAP_TYPE t) {
    A740D12Device *dev = (A740D12Device *)hDev.pDrvPrivate;
    UINT sz = (dev && dev->vk) ? A740Vkd3dGetDescIncrement(dev->vk, (uint32_t)t) : 64U;
    D12Log("D12 GetDescSize(vkd3d): type=%u -> %u\n", (unsigned)t, sz);
    return sz;
}
static D3D12DDI_CPU_DESCRIPTOR_HANDLE APIENTRY D12GetCpuDescStart(D3D12DDI_HDEVICE, D3D12DDI_HDESCRIPTORHEAP hHeap) {
    A740D12DescriptorHeap *dh = (A740D12DescriptorHeap *)hHeap.pDrvPrivate;
    D3D12DDI_CPU_DESCRIPTOR_HANDLE h;
    h.ptr = dh ? (SIZE_T)(uintptr_t)dh->cpuStart : 0;
    return h;
}
static D3D12DDI_GPU_DESCRIPTOR_HANDLE APIENTRY D12GetGpuDescStart(D3D12DDI_HDEVICE, D3D12DDI_HDESCRIPTORHEAP hHeap) {
    A740D12DescriptorHeap *dh = (A740D12DescriptorHeap *)hHeap.pDrvPrivate;
    D3D12DDI_GPU_DESCRIPTOR_HANDLE h;
    h.ptr = dh ? dh->gpuStart : 0ULL;
    return h;
}

static VOID APIENTRY D12CreateCbv(
    D3D12DDI_HDEVICE hDev, const D3D12DDI_CONSTANT_BUFFER_VIEW_DESC *pArgs, D3D12DDI_CPU_DESCRIPTOR_HANDLE dst)
{
    A740D12Device *dev = (A740D12Device *)hDev.pDrvPrivate;
    if (!dev || !dev->vk || !dst.ptr) return;
    if (pArgs) A740Vkd3dCreateCbv(dev->vk, pArgs->BufferLocation, pArgs->SizeInBytes, (uint64_t)(uintptr_t)dst.ptr);
    else       A740Vkd3dCreateCbv(dev->vk, 0ULL, 0u, (uint64_t)(uintptr_t)dst.ptr);
}

/* Resolve WDDM ArraySize == 0xFFFFFFFF (-1 = all remaining slices) BEFORE deciding isArray,
 * so single-slice Texture2D/1D/Cube views are never wrongly promoted to TEXTURE*ARRAY. */
static void A740ResolveViewArray(const A740D12Resource *r, UINT firstSlice, UINT rawSize,
                                 bool isCube, uint32_t *outSize, uint32_t *outIsArray)
{
    uint32_t resDepth = (r && r->depthOrArray > 0u) ? (uint32_t)r->depthOrArray : (isCube ? 6u : 1u);
    uint32_t resolved = rawSize;
    if (resolved == 0xFFFFFFFFu && r != NULL) {
        if (isCube) {
            resolved = (resDepth > firstSlice) ? ((resDepth - firstSlice) / 6u) : 1u;
            if (resolved == 0u) resolved = 1u;
        } else {
            resolved = (resDepth > firstSlice) ? (resDepth - firstSlice) : 1u;
        }
    }
    /* Match D3D12 DDI: rawSize == 0xFFFFFFFF (-1) is only passed for *_ARRAY views (including
     * NULL Texture*Array descriptors where r == NULL), so preserve isArray=1 when rawSize > 1. */
    uint32_t isArr = isCube
        ? (((r && r->depthOrArray > 6u) || firstSlice > 0u || rawSize > 1u) ? 1u : 0u)
        : (((r && r->depthOrArray > 1u) || firstSlice > 0u || rawSize > 1u) ? 1u : 0u);
    if (outSize)    *outSize    = resolved;
    if (outIsArray) *outIsArray = isArr;
}

static VOID APIENTRY D12CreateSrv(
    D3D12DDI_HDEVICE hDev, const D3D12DDIARG_CREATE_SHADER_RESOURCE_VIEW_0002 *pArgs, D3D12DDI_CPU_DESCRIPTOR_HANDLE dst)
{
    A740D12Device *dev = (A740D12Device *)hDev.pDrvPrivate;
    if (!dev || !dev->vk || !pArgs || !dst.ptr) return;
    A740D12Resource *r = (A740D12Resource *)pArgs->hDrvResource.pDrvPrivate;

    A740D12SrvDesc d;
    memset(&d, 0, sizeof(d));
    d.format         = (uint32_t)pArgs->Format;
    d.ddiDim         = (uint32_t)pArgs->ResourceDimension;
    d.shader4Mapping = pArgs->Shader4ComponentMapping;
    d.isMultisample  = (r && r->sampleCount > 1u) ? 1u : 0u;

    switch (pArgs->ResourceDimension) {
    case D3D12DDI_RD_BUFFER:
        d.firstElement = pArgs->Buffer.FirstElement;
        d.numElements  = pArgs->Buffer.NumElements;
        d.structStride = pArgs->Buffer.StructureByteStride;
        d.bufFlags     = (uint32_t)pArgs->Buffer.Flags;
        break;
    case D3D12DDI_RD_TEXTURE1D:
        d.mostDetailedMip = pArgs->Tex1D.MostDetailedMip;
        d.mipLevels       = pArgs->Tex1D.MipLevels;
        d.firstArraySlice = pArgs->Tex1D.FirstArraySlice;
        d.minLODClamp     = pArgs->Tex1D.ResourceMinLODClamp;
        A740ResolveViewArray(r, pArgs->Tex1D.FirstArraySlice, pArgs->Tex1D.ArraySize, false, &d.arraySize, &d.isArray);
        break;
    case D3D12DDI_RD_TEXTURE2D:
        d.mostDetailedMip = pArgs->Tex2D.MostDetailedMip;
        d.mipLevels       = pArgs->Tex2D.MipLevels;
        d.firstArraySlice = pArgs->Tex2D.FirstArraySlice;
        d.planeSlice      = pArgs->Tex2D.PlaneSlice;
        d.minLODClamp     = pArgs->Tex2D.ResourceMinLODClamp;
        A740ResolveViewArray(r, pArgs->Tex2D.FirstArraySlice, pArgs->Tex2D.ArraySize, false, &d.arraySize, &d.isArray);
        break;
    case D3D12DDI_RD_TEXTURE3D:
        d.mostDetailedMip = pArgs->Tex3D.MostDetailedMip;
        d.mipLevels       = pArgs->Tex3D.MipLevels;
        d.minLODClamp     = pArgs->Tex3D.ResourceMinLODClamp;
        break;
    case D3D12DDI_RD_TEXTURECUBE:
        d.mostDetailedMip = pArgs->TexCube.MostDetailedMip;
        d.mipLevels       = pArgs->TexCube.MipLevels;
        d.firstArraySlice = pArgs->TexCube.First2DArrayFace;
        d.minLODClamp     = pArgs->TexCube.ResourceMinLODClamp;
        A740ResolveViewArray(r, pArgs->TexCube.First2DArrayFace, pArgs->TexCube.NumCubes, true, &d.arraySize, &d.isArray);
        break;
    default:
        A740SetDeviceError(dev, E_INVALIDARG);
        return;
    }

    A740Vkd3dCreateSrv(dev->vk, r ? r->vkRes : NULL, &d, (uint64_t)(uintptr_t)dst.ptr);
}

static VOID APIENTRY D12CreateUav(
    D3D12DDI_HDEVICE hDev, const D3D12DDIARG_CREATE_UNORDERED_ACCESS_VIEW_0002 *pArgs, D3D12DDI_CPU_DESCRIPTOR_HANDLE dst)
{
    A740D12Device *dev = (A740D12Device *)hDev.pDrvPrivate;
    if (!dev || !dev->vk || !pArgs || !dst.ptr) return;
    A740D12Resource *r = (A740D12Resource *)pArgs->hDrvResource.pDrvPrivate;

    A740D12UavDesc d;
    memset(&d, 0, sizeof(d));
    d.format = (uint32_t)pArgs->Format;
    d.ddiDim = (uint32_t)pArgs->ResourceDimension;

    switch (pArgs->ResourceDimension) {
    case D3D12DDI_RD_BUFFER: {
        A740D12Resource *cnt = (A740D12Resource *)pArgs->Buffer.hDrvCounterResource.pDrvPrivate;
        d.counterRes         = cnt ? cnt->vkRes : NULL;
        d.firstElement       = pArgs->Buffer.FirstElement;
        d.numElements        = pArgs->Buffer.NumElements;
        d.structStride       = pArgs->Buffer.StructureByteStride;
        d.counterOffsetBytes = pArgs->Buffer.CounterOffsetInBytes;
        d.bufFlags           = (uint32_t)pArgs->Buffer.Flags;
        break;
    }
    case D3D12DDI_RD_TEXTURE1D:
        d.mipSlice      = pArgs->Tex1D.MipSlice;
        d.firstArrayOrW = pArgs->Tex1D.FirstArraySlice;
        A740ResolveViewArray(r, pArgs->Tex1D.FirstArraySlice, pArgs->Tex1D.ArraySize, false, &d.arrayOrWSize, &d.isArray);
        break;
    case D3D12DDI_RD_TEXTURE2D:
        d.mipSlice      = pArgs->Tex2D.MipSlice;
        d.firstArrayOrW = pArgs->Tex2D.FirstArraySlice;
        d.planeSlice    = pArgs->Tex2D.PlaneSlice;
        A740ResolveViewArray(r, pArgs->Tex2D.FirstArraySlice, pArgs->Tex2D.ArraySize, false, &d.arrayOrWSize, &d.isArray);
        break;
    case D3D12DDI_RD_TEXTURE3D:
        d.mipSlice      = pArgs->Tex3D.MipSlice;
        d.firstArrayOrW = pArgs->Tex3D.FirstW;
        d.arrayOrWSize  = pArgs->Tex3D.WSize;
        break;
    default:
        A740SetDeviceError(dev, E_INVALIDARG);
        return;
    }

    A740Vkd3dCreateUav(dev->vk, r ? r->vkRes : NULL, &d, (uint64_t)(uintptr_t)dst.ptr);
}

static VOID APIENTRY D12CreateRtv(
    D3D12DDI_HDEVICE hDev, const D3D12DDIARG_CREATE_RENDER_TARGET_VIEW_0002 *pArgs, D3D12DDI_CPU_DESCRIPTOR_HANDLE dst)
{
    A740D12Device *dev = (A740D12Device *)hDev.pDrvPrivate;
    if (!dev || !dev->vk || !pArgs || !dst.ptr) return;
    A740D12Resource *r = (A740D12Resource *)pArgs->hDrvResource.pDrvPrivate;

    A740D12RtvDesc d;
    memset(&d, 0, sizeof(d));
    d.format        = (uint32_t)pArgs->Format;
    d.ddiDim        = (uint32_t)pArgs->ResourceDimension;
    d.isMultisample = (r && r->sampleCount > 1u) ? 1u : 0u;

    switch (pArgs->ResourceDimension) {
    case D3D12DDI_RD_BUFFER:
        d.firstElement = pArgs->Buffer.FirstElement;
        d.numElements  = pArgs->Buffer.NumElements;
        break;
    case D3D12DDI_RD_TEXTURE1D:
        d.mipSlice      = pArgs->Tex1D.MipSlice;
        d.firstArrayOrW = pArgs->Tex1D.FirstArraySlice;
        A740ResolveViewArray(r, pArgs->Tex1D.FirstArraySlice, pArgs->Tex1D.ArraySize, false, &d.arrayOrWSize, &d.isArray);
        break;
    case D3D12DDI_RD_TEXTURE2D:
        d.mipSlice      = pArgs->Tex2D.MipSlice;
        d.firstArrayOrW = pArgs->Tex2D.FirstArraySlice;
        d.planeSlice    = pArgs->Tex2D.PlaneSlice;
        A740ResolveViewArray(r, pArgs->Tex2D.FirstArraySlice, pArgs->Tex2D.ArraySize, false, &d.arrayOrWSize, &d.isArray);
        break;
    case D3D12DDI_RD_TEXTURE3D:
        d.mipSlice      = pArgs->Tex3D.MipSlice;
        d.firstArrayOrW = pArgs->Tex3D.FirstW;
        d.arrayOrWSize  = pArgs->Tex3D.WSize;
        break;
    case D3D12DDI_RD_TEXTURECUBE:
        d.mipSlice      = pArgs->TexCube.MipSlice;
        d.firstArrayOrW = pArgs->TexCube.FirstArraySlice;
        A740ResolveViewArray(r, pArgs->TexCube.FirstArraySlice, pArgs->TexCube.ArraySize, false, &d.arrayOrWSize, NULL);
        d.isArray       = 1u;
        break;
    default:
        A740SetDeviceError(dev, E_INVALIDARG);
        return;
    }

    A740Vkd3dCreateRtv(dev->vk, r ? r->vkRes : NULL, &d, (uint64_t)(uintptr_t)dst.ptr);
}

static VOID APIENTRY D12CreateDsv(
    D3D12DDI_HDEVICE hDev, const D3D12DDIARG_CREATE_DEPTH_STENCIL_VIEW *pArgs, D3D12DDI_CPU_DESCRIPTOR_HANDLE dst)
{
    A740D12Device *dev = (A740D12Device *)hDev.pDrvPrivate;
    if (!dev || !dev->vk || !pArgs || !dst.ptr) return;
    A740D12Resource *r = (A740D12Resource *)pArgs->hDrvResource.pDrvPrivate;

    A740D12DsvDesc d;
    memset(&d, 0, sizeof(d));
    d.format        = (uint32_t)pArgs->Format;
    d.ddiDim        = (uint32_t)pArgs->ResourceDimension;
    d.flags         = (uint32_t)(pArgs->Flags & 0x3u);
    d.isMultisample = (r && r->sampleCount > 1u) ? 1u : 0u;

    switch (pArgs->ResourceDimension) {
    case D3D12DDI_RD_TEXTURE1D:
        d.mipSlice        = pArgs->Tex1D.MipSlice;
        d.firstArraySlice = pArgs->Tex1D.FirstArraySlice;
        A740ResolveViewArray(r, pArgs->Tex1D.FirstArraySlice, pArgs->Tex1D.ArraySize, false, &d.arraySize, &d.isArray);
        break;
    case D3D12DDI_RD_TEXTURE2D:
        d.mipSlice        = pArgs->Tex2D.MipSlice;
        d.firstArraySlice = pArgs->Tex2D.FirstArraySlice;
        A740ResolveViewArray(r, pArgs->Tex2D.FirstArraySlice, pArgs->Tex2D.ArraySize, false, &d.arraySize, &d.isArray);
        break;
    case D3D12DDI_RD_TEXTURECUBE:
        d.mipSlice        = pArgs->TexCube.MipSlice;
        d.firstArraySlice = pArgs->TexCube.FirstArraySlice;
        A740ResolveViewArray(r, pArgs->TexCube.FirstArraySlice, pArgs->TexCube.ArraySize, false, &d.arraySize, NULL);
        d.isArray         = 1u;
        break;
    default:
        A740SetDeviceError(dev, E_INVALIDARG);
        return;
    }

    A740Vkd3dCreateDsv(dev->vk, r ? r->vkRes : NULL, &d, (uint64_t)(uintptr_t)dst.ptr);
}

static VOID APIENTRY D12CreateSampler(
    D3D12DDI_HDEVICE hDev, const D3D12DDIARG_CREATE_SAMPLER *pArgs, D3D12DDI_CPU_DESCRIPTOR_HANDLE dst)
{
    A740D12Device *dev = (A740D12Device *)hDev.pDrvPrivate;
    if (!dev || !dev->vk || !dst.ptr) return;
    if (!pArgs || !pArgs->pSamplerDesc) {
        A740SetDeviceError(dev, E_INVALIDARG);
        return;
    }
    const D3D12DDI_SAMPLER_DESC *s = pArgs->pSamplerDesc;

    A740D12SamplerDesc d;
    memset(&d, 0, sizeof(d));
    d.filter         = (uint32_t)s->Filter;
    d.addressU       = (uint32_t)s->AddressU;
    d.addressV       = (uint32_t)s->AddressV;
    d.addressW       = (uint32_t)s->AddressW;
    d.mipLODBias     = s->MipLODBias;
    d.maxAnisotropy  = s->MaxAnisotropy;
    d.comparisonFunc = (uint32_t)s->ComparisonFunc;
    memcpy(d.borderColor, s->BorderColor, sizeof(d.borderColor));
    d.minLOD         = s->MinLOD;
    d.maxLOD         = s->MaxLOD;
    A740Vkd3dCreateSampler(dev->vk, &d, (uint64_t)(uintptr_t)dst.ptr);
}

static VOID APIENTRY D12CreateSampler_0096(
    D3D12DDI_HDEVICE hDev, const D3D12DDIARG_CREATE_SAMPLER_0096 *pArgs, D3D12DDI_CPU_DESCRIPTOR_HANDLE dst)
{
    A740D12Device *dev = (A740D12Device *)hDev.pDrvPrivate;
    if (!dev || !dev->vk || !dst.ptr) return;
    if (!pArgs || !pArgs->pSamplerDesc) {
        A740SetDeviceError(dev, E_INVALIDARG);
        return;
    }
    const D3D12DDI_SAMPLER_DESC_0096 *s = pArgs->pSamplerDesc;

    A740D12SamplerDesc2 d;
    memset(&d, 0, sizeof(d));
    d.filter         = (uint32_t)s->Filter;
    d.addressU       = (uint32_t)s->AddressU;
    d.addressV       = (uint32_t)s->AddressV;
    d.addressW       = (uint32_t)s->AddressW;
    d.mipLODBias     = s->MipLODBias;
    d.maxAnisotropy  = s->MaxAnisotropy;
    d.comparisonFunc = (uint32_t)s->ComparisonFunc;
    memcpy(d.uintBorderColor, s->UintBorderColor, sizeof(d.uintBorderColor));
    d.minLOD         = s->MinLOD;
    d.maxLOD         = s->MaxLOD;
    d.flags          = (uint32_t)s->Flags;
    A740Vkd3dCreateSampler2(dev->vk, &d, (uint64_t)(uintptr_t)dst.ptr);
}

static VOID APIENTRY D12CopyDescriptors(
    D3D12DDI_HDEVICE hDev, UINT NumDst, const D3D12DDI_CPU_DESCRIPTOR_HANDLE *pDstStarts, const UINT *pDstSizes,
    UINT NumSrc, const D3D12DDI_CPU_DESCRIPTOR_HANDLE *pSrcStarts, const UINT *pSrcSizes, D3D12DDI_DESCRIPTOR_HEAP_TYPE Type)
{
    A740D12Device *dev = (A740D12Device *)hDev.pDrvPrivate;
    if (!dev || !dev->vk || NumDst == 0 || NumSrc == 0 || !pDstStarts || !pSrcStarts) return;

    uint64_t stackDst[16], stackSrc[16];
    uint64_t *dArr = (NumDst <= 16U) ? stackDst : (uint64_t *)calloc(NumDst, sizeof(uint64_t));
    uint64_t *sArr = (NumSrc <= 16U) ? stackSrc : (uint64_t *)calloc(NumSrc, sizeof(uint64_t));
    if (dArr && sArr) {
        for (UINT i = 0; i < NumDst; i++) dArr[i] = (uint64_t)(uintptr_t)pDstStarts[i].ptr;
        for (UINT i = 0; i < NumSrc; i++) sArr[i] = (uint64_t)(uintptr_t)pSrcStarts[i].ptr;
        A740Vkd3dCopyDescriptors(dev->vk, NumDst, dArr, pDstSizes, NumSrc, sArr, pSrcSizes, (uint32_t)Type);
    } else {
        A740SetDeviceError(dev, E_OUTOFMEMORY);
    }
    if (dArr && dArr != stackDst) free(dArr);
    if (sArr && sArr != stackSrc) free(sArr);
}

static VOID APIENTRY D12CopyDescriptorsSimple(
    D3D12DDI_HDEVICE hDev, UINT NumDesc, D3D12DDI_CPU_DESCRIPTOR_HANDLE DstStart,
    D3D12DDI_CPU_DESCRIPTOR_HANDLE SrcStart, D3D12DDI_DESCRIPTOR_HEAP_TYPE Type)
{
    A740D12Device *dev = (A740D12Device *)hDev.pDrvPrivate;
    if (dev && dev->vk && NumDesc > 0 && DstStart.ptr && SrcStart.ptr) {
        A740Vkd3dCopyDescriptorsSimple(dev->vk, NumDesc,
                                       (uint64_t)(uintptr_t)DstStart.ptr,
                                       (uint64_t)(uintptr_t)SrcStart.ptr,
                                       (uint32_t)Type);
    }
}

/* Heaps & Resources (Standalone / Committed / Direct Linear KMT / Placed / Reserved) */
static void A740WrapCommittedSysmem(A740D12Device *dev, A740D12Heap *hp) {
    if (!dev || !dev->vk || !hp || !hp->hRTResource || !hp->committedRes || !hp->committedRes->vkRes)
        return;
    char flag[4] = {0};
    if (GetEnvironmentVariableA("ADRENO740_D12_SYSMEM_WRAP", flag, (DWORD)sizeof(flag)) != 1 || flag[0] != '1')
        return;

    void *cpuPtr = A740Vkd3dResAcquireCpuPtr(hp->committedRes->vkRes);
    if (!cpuPtr || (((uintptr_t)cpuPtr) & 0xFFFu) != 0u)
        return;

    uint64_t allocSz = 0ULL, allocAlign = 0ULL;
    A740Vkd3dResGetAllocInfo(dev->vk, hp->committedRes->vkRes, &allocSz, &allocAlign);
    if (allocSz == 0ULL || allocSz == UINT64_MAX)
        return;
    allocSz = AlignUp64(allocSz, 4096ULL);
    if (allocSz > 0x20000000ULL)
        return;

    struct topazgpu_alloc ta;
    memset(&ta, 0, sizeof(ta));
    ta.magic       = TOPAZGPU_ALLOC_MAGIC;
    ta.kind        = TOPAZGPU_ALLOC_SYSMEM;
    ta.width       = (unsigned)hp->committedRes->width;
    ta.height      = hp->committedRes->height;
    ta.pitch       = hp->committedRes->rowPitch;
    ta.format      = A740D3dFormat(hp->committedRes->format);
    ta.size        = (unsigned)allocSz;
    ta.flags       = TOPAZGPU_ALLOC_F_D3D12;
    ta.reserved[0] = A740PipeFormat(hp->committedRes->format);
    ta.reserved[1] = (unsigned)hp->committedRes->format;
    ta.reserved[2] = 0u;

    D3DKMT_HANDLE hAlloc = 0;
    bool assoc = false;
    HRESULT hr = A740RegisterKmtAlloc(dev, hp->hRTResource, &ta, cpuPtr, false, &hAlloc, &assoc);
    if (SUCCEEDED(hr) && hAlloc != 0) {
        hp->sysmemAlloc        = hAlloc;
        hp->sysmemAssocWithRes = assoc;
        D12Log("D12 SysmemWrap OK: hp=%p cpu=%p sz=%llu alloc=0x%x\n",
               (void *)hp, cpuPtr, (unsigned long long)allocSz, (unsigned)hAlloc);
    } else {
        D12Log("D12 SysmemWrap FAIL: hp=%p cpu=%p sz=%llu hr=0x%08lx\n",
               (void *)hp, cpuPtr, (unsigned long long)allocSz, (unsigned long)hr);
    }
}

static HRESULT APIENTRY D12MapHeap(D3D12DDI_HDEVICE hDev, D3D12DDI_HHEAP hHeap, VOID **ppData) {
    A740D12Device *dev = (A740D12Device *)hDev.pDrvPrivate;
    A740D12Heap *hp    = (A740D12Heap *)hHeap.pDrvPrivate;
    if (!dev || !dev->vk || !hp || !ppData) return E_INVALIDARG;
    *ppData = NULL;

    /* 5.1: Standalone vkHeap without companion span buffer: lazily place a full-size buffer */
    if (!hp->spanBuf && !hp->committedRes && hp->vkHeap) {
        A740D12ResourceDesc bd;
        memset(&bd, 0, sizeof(bd));
        bd.dimension    = 1u; /* BUFFER */
        bd.width        = hp->byteSize ? hp->byteSize : 65536ULL;
        bd.height       = 1u;
        bd.depthOrArray = 1u;
        bd.mipLevels    = 1u;
        bd.sampleCount  = 1u;
        bd.layout       = 1u; /* ROW_MAJOR */
        if (hp->cpuProp == D3D12DDI_CPU_PAGE_PROPERTY_WRITE_COMBINE)
            bd.initialState = A740_D12_STATE_GENERIC_READ;
        else if (hp->cpuProp == D3D12DDI_CPU_PAGE_PROPERTY_WRITE_BACK)
            bd.initialState = A740_D12_STATE_COPY_DEST;
        else
            bd.initialState = A740_D12_STATE_COMMON;
        hp->spanBuf = A740Vkd3dResCreatePlaced(dev->vk, hp->vkHeap, 0ULL, &bd, NULL);
        if (!hp->spanBuf) {
            void *hPtr = A740Vkd3dHeapGetCpuPtr(hp->vkHeap);
            if (hPtr) {
                *ppData = hPtr;
                return S_OK;
            }
            D12Log("D12 MapHeap FAIL: standalone heap %p spanBuf creation failed\n", (void *)hp);
            return E_OUTOFMEMORY;
        }
    }

    /* 5.2: Committed textures (CPU-visible vs GPU-only) */
    if (hp->committedRes && hp->committedRes->vkRes &&
        hp->committedRes->type != D3D12DDI_RT_BUFFER && !hp->spanBuf) {
        if (hp->cpuProp == D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE) {
            /* GPU-only texture: NEVER return E_INVALIDARG (which triggers dxgkrnl device removal). */
            *ppData = NULL;
            return S_OK;
        }
        if (hp->hRTResource && !hp->sysmemAttempted) {
            hp->sysmemAttempted = true;
            A740WrapCommittedSysmem(dev, hp);
        }
        void *cpuPtr = A740Vkd3dResAcquireCpuPtr(hp->committedRes->vkRes);
        if (cpuPtr) {
            AcquireSRWLockExclusive(&dev->mappedTexLock);
            hp->cpuWriteDirty   = true;
            hp->pendingGpuWrite = false;
            if (!hp->cpuTexMapped) {
                hp->cpuTexMapped    = true;
                hp->mappedNext      = dev->mappedTextures;
                dev->mappedTextures = hp;
            }
            ReleaseSRWLockExclusive(&dev->mappedTexLock);
            (void)A740Vkd3dResMap(hp->committedRes->vkRes, 0, NULL);
            *ppData = cpuPtr;
            return S_OK;
        }
        /* GPU-only texture (NOT_AVAILABLE / UNKNOWN layout): NEVER return E_INVALIDARG
         * (which triggers dxgkrnl device removal). Leave *ppData = NULL and return S_OK. */
        *ppData = NULL;
        return S_OK;
    }

    void *ptr = NULL;
    A740Vkd3dResource *mapTarget = hp->spanBuf
        ? hp->spanBuf
        : (hp->committedRes ? hp->committedRes->vkRes : NULL);
    if (mapTarget) {
        if (A740Vkd3dResMap(mapTarget, 0, &ptr) != 0 || !ptr)
            ptr = A740Vkd3dResGetCpuPtr(mapTarget);
    }
    if (!ptr && hp->vkHeap)
        ptr = A740Vkd3dHeapGetCpuPtr(hp->vkHeap);
    if (!ptr)
        ptr = hp->bo.cpuVa;
    if (!ptr) {
        D12Log("D12 MapHeap: E_OUTOFMEMORY hp=%p span=%p cRes=%p vkH=%p boVa=%p\n",
               (void *)hp, (void *)hp->spanBuf, (void *)hp->committedRes, (void *)hp->vkHeap, hp->bo.cpuVa);
    }
    *ppData = ptr;
    return (ptr != NULL) ? S_OK : E_OUTOFMEMORY;
}

static VOID APIENTRY D12UnmapHeap(D3D12DDI_HDEVICE hDev, D3D12DDI_HHEAP hHeap) {
    A740D12Device *dev = (A740D12Device *)hDev.pDrvPrivate;
    A740D12Heap *hp    = (A740D12Heap *)hHeap.pDrvPrivate;
    if (!hp) return;

    /* 5.3: Committed texture unmap: untrack, flush CPU writes if dirty, and unmap inner resource */
    if (hp->committedRes && hp->committedRes->vkRes &&
        hp->committedRes->type != D3D12DDI_RT_BUFFER && !hp->spanBuf) {
        bool shouldFlush = false;
        bool wasMapped = A740UntrackMappedTexture(dev, hp, &shouldFlush);
        if (wasMapped) {
            if (shouldFlush) {
                int rc = A740Vkd3dResFlushCpuWrites(hp->committedRes->vkRes);
                if (rc != 0)
                    D12Log("D12 UnmapHeap: FlushCpuWrites FAIL hp=%p rc=%d\n", (void *)hp, rc);
            }
            A740Vkd3dResUnmap(hp->committedRes->vkRes, 0);
        }
        return;
    }

    A740Vkd3dResource *mapTarget = hp->spanBuf
        ? hp->spanBuf
        : (hp->committedRes ? hp->committedRes->vkRes : NULL);
    if (mapTarget)
        A740Vkd3dResUnmap(mapTarget, 0);
}

static D3D12DDI_HEAP_AND_RESOURCE_SIZES APIENTRY D12CalcHeapResSizes_0030(
    D3D12DDI_HDEVICE, const D3D12DDIARG_CREATEHEAP_0001 *pHeap, const D3D12DDIARG_CREATERESOURCE_0003 *pRes,
    D3D12DDI_HPROTECTEDRESOURCESESSION_0030)
{
    D3D12DDI_HEAP_AND_RESOURCE_SIZES s;
    s.Heap     = pHeap ? sizeof(A740D12Heap) : 0;
    s.Resource = pRes  ? sizeof(A740D12Resource) : 0;
    return s;
}

static HRESULT APIENTRY D12CreateHeapAndResource_0030(
    D3D12DDI_HDEVICE hDev, const D3D12DDIARG_CREATEHEAP_0001 *pHeapArgs, D3D12DDI_HHEAP hHeap,
    D3D12DDI_HRTRESOURCE hRTRes, const D3D12DDIARG_CREATERESOURCE_0003 *pResArgs,
    const D3D12DDI_CLEAR_VALUES *pClear, D3D12DDI_HPROTECTEDRESOURCESESSION_0030 hProt, D3D12DDI_HRESOURCE hRes)
{
    A740D12Device *dev   = (A740D12Device *)hDev.pDrvPrivate;
    A740D12Heap *hp      = (A740D12Heap *)hHeap.pDrvPrivate;
    A740D12Resource *res = (A740D12Resource *)hRes.pDrvPrivate;
    if (!dev || !dev->vk) return E_INVALIDARG;
    if (hProt.pDrvPrivate) return E_NOTIMPL;

    UINT pitch = 0;
    UINT64 resBytes = CalcResBytes(pResArgs, &pitch);

    A740D12ResourceDesc rd;
    A740D12ClearValue cv;
    if (pResArgs) A740FillResDesc(&rd, pResArgs);
    A740FillClearValue(&cv, pClear);

    /* Case A: Standalone Heap (pHeapArgs != NULL, pResArgs == NULL) */
    if (pHeapArgs && hp && !pResArgs) {
        memset(hp, 0, sizeof(*hp));
        hp->dev      = dev;
        hp->byteSize = (pHeapArgs->ByteSize == 0ULL || pHeapArgs->ByteSize == UINT64_MAX) ? 65536ULL : pHeapArgs->ByteSize;
        hp->pool     = pHeapArgs->MemoryPool;
        hp->cpuProp  = pHeapArgs->CPUPageProperty;
        hp->flags    = pHeapArgs->Flags;

        A740D12HeapDesc hd;
        A740FillHeapDesc(&hd, pHeapArgs, hp->byteSize);
        hp->vkHeap = A740Vkd3dHeapCreate(dev->vk, &hd);
        if (!hp->vkHeap) {
            D12Log("D12 CreateHeap FAIL: sz=%llu align=%llu pool=%u cpu=%u flags=0x%x\n",
                   (unsigned long long)hp->byteSize, (unsigned long long)pHeapArgs->Alignment,
                   (unsigned)pHeapArgs->MemoryPool, (unsigned)pHeapArgs->CPUPageProperty,
                   (unsigned)pHeapArgs->Flags);
            memset(hp, 0, sizeof(*hp));
            return E_OUTOFMEMORY;
        }
        if (hp->cpuProp == D3D12DDI_CPU_PAGE_PROPERTY_WRITE_BACK)
            InterlockedIncrement(&dev->readbackHeapCount);
        if (hp->byteSize >= (32ULL << 20)) {
            static volatile LONG s_BigLogA = 0;
            if (InterlockedIncrement(&s_BigLogA) <= 48) {
                D12Log("D12 BigAlloc[CaseA]: hp=%p sz=%lluMB pool=%u cpu=%u hfl=0x%x\n",
                       (void *)hp, (unsigned long long)(hp->byteSize >> 20),
                       (unsigned)hp->pool, (unsigned)hp->cpuProp, (unsigned)hp->flags);
            }
        }
        return S_OK;
    }

    /* Case B: Committed Resource (pHeapArgs != NULL, pResArgs != NULL) */
    if (pHeapArgs && hp && pResArgs && res) {
        memset(hp, 0, sizeof(*hp));
        hp->dev      = dev;
        hp->byteSize = (pHeapArgs->ByteSize == 0ULL || pHeapArgs->ByteSize == UINT64_MAX) ? resBytes : pHeapArgs->ByteSize;
        hp->pool     = pHeapArgs->MemoryPool;
        hp->cpuProp  = pHeapArgs->CPUPageProperty;
        hp->flags    = pHeapArgs->Flags;
        bool isPrimary = (pHeapArgs->Flags & D3D12DDI_HEAP_FLAG_PRIMARY) != 0;

        memset(res, 0, sizeof(*res));
        res->dev          = dev;
        res->heap         = hp;
        res->hRTResource  = hRTRes;
        res->type         = pResArgs->ResourceType;
        res->origLayout   = pResArgs->Layout;
        res->width        = pResArgs->Width;
        res->height       = pResArgs->Height ? pResArgs->Height : 1U;
        res->depthOrArray = pResArgs->DepthOrArraySize ? pResArgs->DepthOrArraySize : 1U;
        res->mipLevels    = pResArgs->MipLevels ? pResArgs->MipLevels : 1U;
        res->sampleCount  = pResArgs->SampleDesc.Count ? pResArgs->SampleDesc.Count : 1U;
        res->format       = pResArgs->Format;
        res->rowPitch     = pitch;
        res->totalBytes   = resBytes;
        res->state        = pResArgs->InitialResourceState;
        hp->committedRes  = res;

        /* 4.1: Direct Zero-Copy Swapchain Primary (linear VkImage + KMT GEM export + MakeResident) */
        if (isPrimary) {
            HRESULT hrExt = A740CreateLinearExternalRes(dev, res, hRTRes.handle, &rd, true);
            if (SUCCEEDED(hrExt)) {
                hp->bo.hWddmAlloc    = res->kmtAlloc;
                hp->bo.ownsWddmAlloc = false;
                D12Log("D12 PrimaryDirect(KMT): %ux%u fmt=%u pitch=%u off=%u sz=%llu gem=%u alloc=0x%x\n",
                       (unsigned)res->width, res->height, (unsigned)res->format,
                       res->rowPitch, res->boOffset, (unsigned long long)res->totalBytes,
                       res->gemName, (unsigned)res->kmtAlloc);
                return S_OK;
            }
            D12Log("D12 PrimaryDirect(KMT) fallback: %ux%u fmt=%u hr=0x%08lx\n",
                   (unsigned)res->width, res->height, (unsigned)res->format, (unsigned long)hrExt);
        }

        /* 4.2: Shareable Textures (9On12 FLIPEX / 11On12): direct linear KMT GEM so CreateSharedHandle works before Present */
        if (!isPrimary && A740IsShareableTexture(pHeapArgs, &rd)) {
            HRESULT hrSh = A740CreateLinearExternalRes(dev, res, hRTRes.handle, &rd, false);
            if (SUCCEEDED(hrSh)) {
                hp->bo.hWddmAlloc    = res->kmtAlloc;
                hp->bo.ownsWddmAlloc = false;
                D12Log("D12 ShareableTex(KMT): %ux%u fmt=%u pitch=%u off=%u sz=%llu gem=%u alloc=0x%x\n",
                       (unsigned)res->width, res->height, (unsigned)res->format,
                       res->rowPitch, res->boOffset, (unsigned long long)res->totalBytes,
                       res->gemName, (unsigned)res->kmtAlloc);
                return S_OK;
            }
            D12Log("D12 ShareableTex(KMT) fallback: %ux%u fmt=%u hr=0x%08lx\n",
                   (unsigned)res->width, res->height, (unsigned)res->format, (unsigned long)hrSh);
        }

        A740D12HeapDesc hd;
        A740FillHeapDesc(&hd, pHeapArgs, hp->byteSize);

        /* Always back heap+buffer calls with a real vkd3d heap + offset-0 placed buffer
         * (including < 64 KiB heaps and ByteSize == UINT64_MAX committed buffers) so any
         * subsequent placed resource referencing this heap/buffer aliases the exact same memory. */
        if (!isPrimary && pResArgs->ResourceType == D3D12DDI_RT_BUFFER) {
            UINT64 heapBytes = pHeapArgs->ByteSize;
            UINT64 heapAlign = pHeapArgs->Alignment;
            if (heapBytes == 0ULL || heapBytes == UINT64_MAX) {
                uint64_t infoSz = 0ULL, infoAlign = 0ULL;
                A740Vkd3dDeviceGetResAllocInfo(dev->vk, &rd, &infoSz, &infoAlign);
                if (infoSz == 0ULL || infoSz == UINT64_MAX) {
                    D12Log("D12 CaseB Heap+Buf INVALID SIZE: width=%llu\n",
                           (unsigned long long)pResArgs->Width);
                    memset(hp, 0, sizeof(*hp));
                    memset(res, 0, sizeof(*res));
                    return E_INVALIDARG;
                }
                heapBytes = infoSz;
                if (infoAlign > heapAlign)
                    heapAlign = infoAlign;
            }
            if (heapBytes < resBytes)
                heapBytes = resBytes;
            UINT64 alignedSz = AlignUp64(heapBytes, 65536ULL);
            if (alignedSz < 65536ULL)
                alignedSz = 65536ULL;
            hp->byteSize = alignedSz;

            A740D12HeapDesc hhd;
            A740FillHeapDesc(&hhd, pHeapArgs, alignedSz);
            if (heapAlign > hhd.alignment)
                hhd.alignment = heapAlign;

            hp->vkHeap = A740Vkd3dHeapCreate(dev->vk, &hhd);
            if (hp->vkHeap) {
                res->vkRes = A740Vkd3dResCreatePlaced(dev->vk, hp->vkHeap, 0ULL, &rd, NULL);
                if (!res->vkRes) {
                    A740Vkd3dHeapDestroy(hp->vkHeap);
                    hp->vkHeap = NULL;
                } else {
                    static volatile LONG s_HeapBufLog = 0;
                    if (InterlockedIncrement(&s_HeapBufLog) <= 12) {
                        D12Log("D12 CaseB Heap+Buf OK: hp=%p sz=%llu hfl=0x%x cpu=%u vkH=%p vkR=%p\n",
                               (void *)hp, (unsigned long long)alignedSz, (unsigned)pHeapArgs->Flags,
                               (unsigned)pHeapArgs->CPUPageProperty, (void *)hp->vkHeap, (void *)res->vkRes);
                    }
                }
            }
        } else {
            res->vkRes = A740Vkd3dResCreateCommitted(dev->vk, &hd, &rd, &cv);
        }
        if (!res->vkRes) {
            D12Log("D12 CreateCommitted FAIL: pool=%u cpu=%u hflags=0x%x type=%u %llux%ux%u mips=%u fmt=%u lay=%u rflags=0x%x st=0x%x\n",
                   (unsigned)pHeapArgs->MemoryPool, (unsigned)pHeapArgs->CPUPageProperty, (unsigned)pHeapArgs->Flags,
                   (unsigned)pResArgs->ResourceType, (unsigned long long)pResArgs->Width, (unsigned)pResArgs->Height,
                   (unsigned)pResArgs->DepthOrArraySize, (unsigned)pResArgs->MipLevels, (unsigned)pResArgs->Format,
                   (unsigned)pResArgs->Layout, (unsigned)pResArgs->Flags, (unsigned)pResArgs->InitialResourceState);
            if (hp->vkHeap) { A740Vkd3dHeapDestroy(hp->vkHeap); hp->vkHeap = NULL; }
            memset(hp, 0, sizeof(*hp));
            memset(res, 0, sizeof(*res));
            return E_OUTOFMEMORY;
        }
        if (pResArgs->ResourceType != D3D12DDI_RT_BUFFER &&
            (pHeapArgs->CPUPageProperty == D3D12DDI_CPU_PAGE_PROPERTY_WRITE_COMBINE ||
             pHeapArgs->CPUPageProperty == D3D12DDI_CPU_PAGE_PROPERTY_WRITE_BACK)) {
            hp->hRTResource = hRTRes.handle;
        }
        if (hp->cpuProp == D3D12DDI_CPU_PAGE_PROPERTY_WRITE_BACK)
            InterlockedIncrement(&dev->readbackHeapCount);
        if (hp->byteSize >= (32ULL << 20) || resBytes >= (32ULL << 20)) {
            static volatile LONG s_BigLogB = 0;
            if (InterlockedIncrement(&s_BigLogB) <= 48) {
                D12Log("D12 BigAlloc[CaseB]: hp=%p hsz=%lluMB rsz=%lluMB pool=%u cpu=%u hfl=0x%x type=%u %llux%ux%u mips=%u fmt=%u rfl=0x%x vkH=%p\n",
                       (void *)hp, (unsigned long long)(hp->byteSize >> 20), (unsigned long long)(resBytes >> 20),
                       (unsigned)hp->pool, (unsigned)hp->cpuProp, (unsigned)hp->flags,
                       (unsigned)pResArgs->ResourceType, (unsigned long long)pResArgs->Width,
                       (unsigned)pResArgs->Height, (unsigned)pResArgs->DepthOrArraySize,
                       (unsigned)pResArgs->MipLevels, (unsigned)pResArgs->Format,
                       (unsigned)pResArgs->Flags, (void *)hp->vkHeap);
            }
        }

        /* Legacy primary fallback (only reached if A740CreateLinearExternalRes failed) */
        if (isPrimary) {
            uint64_t scanIova = 0ULL;
            void *scanCpu = NULL;
            uint32_t resolvedBo = 0u, resolvedOff = 0u;
            bool primaryZeroCopy = false;

            if (A740Vkd3dResAttachPrimaryScanout(dev->vk, res->vkRes,
                                                 (uint32_t)res->width, res->height,
                                                 pitch, resBytes, &scanIova, &scanCpu) == 0 &&
                A740BoResolveByIova(dev, scanIova, &resolvedBo, &resolvedOff)) {
                hp->bo.gemHandle   = resolvedBo;
                hp->bo.gpuVa       = scanIova;
                hp->bo.cpuVa       = scanCpu;
                hp->bo.size        = resBytes;
                hp->bo.isMsmBacked = false; /* lifetime owned by res->vkRes */
                hp->bo.ownsCpuVa   = false;
                primaryZeroCopy    = true;
            } else {
                A740BoAlloc(dev, resBytes, MSM_BO_CACHED_COHERENT | MSM_BO_SCANOUT, &hp->bo);
            }

            struct topazgpu_alloc ta;
            memset(&ta, 0, sizeof(ta));
            ta.magic       = TOPAZGPU_ALLOC_MAGIC;
            ta.kind        = TOPAZGPU_ALLOC_UMD;
            ta.width       = (unsigned)res->width;
            ta.height      = res->height;
            ta.pitch       = pitch;
            ta.format      = A740D3dFormat(res->format);
            ta.bo          = hp->bo.gemHandle;
            ta.bo_offset   = primaryZeroCopy ? resolvedOff : 0u;
            ta.size        = (unsigned)resBytes;
            ta.flags       = TOPAZGPU_ALLOC_F_D3D12 | TOPAZGPU_ALLOC_F_PRIMARY;
            ta.reserved[0] = A740PipeFormat(res->format);
            ta.reserved[1] = (unsigned)res->format;
            ta.reserved[2] = 0u;
            ta.reserved[3] = rd.d3d12Flags;

            D3DKMT_HANDLE kmtAlloc = 0;
            bool assocWithRes = false;
            HRESULT hrAlloc = A740RegisterKmtAlloc(dev, hRTRes.handle, &ta, NULL, true, &kmtAlloc, &assocWithRes);
            if (SUCCEEDED(hrAlloc) && kmtAlloc != 0) {
                (void)A740MakeResident(dev, kmtAlloc);
                res->kmtAlloc        = kmtAlloc;
                res->kmtOwned        = true;
                res->kmtAssocWithRes = assocWithRes;
                hp->bo.hWddmAlloc    = kmtAlloc;
                hp->bo.ownsWddmAlloc = false;
            }
            D12Log("D12 PrimaryFallback: %ux%u fmt=%u pitch=%u off=%u zeroCopy=%d gem=%u hr=0x%08lx alloc=0x%x\n",
                   (unsigned)res->width, (unsigned)res->height, (unsigned)res->format, pitch,
                   primaryZeroCopy ? resolvedOff : 0u, primaryZeroCopy ? 1 : 0,
                   hp->bo.gemHandle, (unsigned long)hrAlloc, (unsigned)res->kmtAlloc);
        }
        return S_OK;
    }

    /* Case C & D: Placed or Reserved Resource (pHeapArgs == NULL, pResArgs != NULL) */
    if (!pHeapArgs && pResArgs && res) {
        memset(res, 0, sizeof(*res));
        res->dev          = dev;
        res->hRTResource  = hRTRes;
        res->type         = pResArgs->ResourceType;
        res->origLayout   = pResArgs->Layout;
        res->width        = pResArgs->Width;
        res->height       = pResArgs->Height ? pResArgs->Height : 1U;
        res->depthOrArray = pResArgs->DepthOrArraySize ? pResArgs->DepthOrArraySize : 1U;
        res->mipLevels    = pResArgs->MipLevels ? pResArgs->MipLevels : 1U;
        res->sampleCount  = pResArgs->SampleDesc.Count ? pResArgs->SampleDesc.Count : 1U;
        res->format       = pResArgs->Format;
        res->rowPitch     = pitch;
        res->totalBytes   = resBytes;
        res->state        = pResArgs->InitialResourceState;

        A740D12Heap *existingHp = hp;
        A740D12Resource *parent = (A740D12Resource *)pResArgs->ReuseBufferGPUVA.BaseAddress.UMD.hResource.pDrvPrivate;
        UINT64 heapOff = (parent ? parent->heapOffset : 0ULL) + pResArgs->ReuseBufferGPUVA.BaseAddress.UMD.Offset;
        if (!existingHp && parent) {
            existingHp = parent->heap;
        }
        res->heap       = existingHp;
        res->heapOffset = heapOff;

        static volatile LONG s_PlacedLog = 0;
        LONG logIdx = InterlockedIncrement(&s_PlacedLog);
        if (existingHp && existingHp->vkHeap) {
            /* DDI omits Alignment; recover 4 KiB (or 64 KiB MSAA) small alignment when placed at
             * a sub-default offset and vkd3d confirms support. */
            if (rd.dimension != 1u /* BUFFER */ && !(rd.d3d12Flags & 0x400u /* USE_TIGHT_ALIGNMENT */)) {
                UINT64 defAlign = (rd.sampleCount > 1u) ? (4ULL << 20) : 65536ULL;
                if ((heapOff & (defAlign - 1ULL)) != 0ULL) {
                    A740D12ResourceDesc smallRd = rd;
                    smallRd.alignment = (rd.sampleCount > 1u) ? 65536ULL : 4096ULL;
                    uint64_t infoSz = 0ULL, infoAlign = 0ULL;
                    A740Vkd3dDeviceGetResAllocInfo(dev->vk, &smallRd, &infoSz, &infoAlign);
                    if (infoSz != UINT64_MAX && infoAlign == smallRd.alignment &&
                        (heapOff & (infoAlign - 1ULL)) == 0ULL) {
                        rd.alignment = infoAlign;
                    }
                }
            }
            res->vkRes = A740Vkd3dResCreatePlaced(dev->vk, existingHp->vkHeap, heapOff, &rd, &cv);
            if (!res->vkRes) {
                /* Never silently fall back to committed allocation — fail cleanly so heap aliasing
                 * semantics are never silently broken. */
                D12Log("D12 CreatePlaced FAIL: hp=%p off=0x%llx hsz=%llu hfl=0x%x type=%u %llux%ux%u mips=%u fmt=%u lay=%u rflags=0x%x st=0x%x\n",
                       (void *)existingHp, (unsigned long long)heapOff, (unsigned long long)existingHp->byteSize,
                       (unsigned)existingHp->flags, (unsigned)pResArgs->ResourceType,
                       (unsigned long long)pResArgs->Width, (unsigned)pResArgs->Height,
                       (unsigned)pResArgs->DepthOrArraySize, (unsigned)pResArgs->MipLevels,
                       (unsigned)pResArgs->Format, (unsigned)pResArgs->Layout,
                       (unsigned)pResArgs->Flags, (unsigned)pResArgs->InitialResourceState);
                memset(res, 0, sizeof(*res));
                return E_OUTOFMEMORY;
            }
            if (logIdx <= 16) {
                D12Log("D12 CreatePlaced OK: hp=%p par=%p off=0x%llx type=%u %llux%u mips=%u fmt=%u lay=%u rfl=0x%x\n",
                       (void *)existingHp, (void *)parent, (unsigned long long)heapOff,
                       (unsigned)pResArgs->ResourceType, (unsigned long long)pResArgs->Width,
                       (unsigned)pResArgs->Height, (unsigned)pResArgs->MipLevels,
                       (unsigned)pResArgs->Format, (unsigned)pResArgs->Layout, (unsigned)pResArgs->Flags);
            }
            return S_OK;
        } else if (existingHp || parent) {
            D12Log("D12 CreatePlaced FAIL(no vkHeap): hp=%p par=%p off=0x%llx type=%u %llux%u fmt=%u\n",
                   (void *)existingHp, (void *)parent, (unsigned long long)heapOff,
                   (unsigned)pResArgs->ResourceType, (unsigned long long)pResArgs->Width,
                   (unsigned)pResArgs->Height, (unsigned)pResArgs->Format);
            memset(res, 0, sizeof(*res));
            return E_INVALIDARG;
        } else {
            res->vkRes = A740Vkd3dResCreateReserved(dev->vk, &rd, &cv);
            if (logIdx <= 16 || !res->vkRes) {
                D12Log("D12 CreateReserved %s: hp=%p par=%p off=0x%llx type=%u %llux%ux%u mips=%u fmt=%u lay=%u rflags=0x%x st=0x%x\n",
                       res->vkRes ? "OK" : "FAIL", (void *)hp, (void *)parent, (unsigned long long)heapOff,
                       (unsigned)pResArgs->ResourceType, (unsigned long long)pResArgs->Width,
                       (unsigned)pResArgs->Height, (unsigned)pResArgs->DepthOrArraySize,
                       (unsigned)pResArgs->MipLevels, (unsigned)pResArgs->Format,
                       (unsigned)pResArgs->Layout, (unsigned)pResArgs->Flags,
                       (unsigned)pResArgs->InitialResourceState);
            }
            if (!res->vkRes) {
                memset(res, 0, sizeof(*res));
                return E_OUTOFMEMORY;
            }
            return S_OK;
        }
    }

    return S_OK;
}

/* DDI 0088 Resource Layout -> Legacy Resource State Translator */
static D3D12DDI_RESOURCE_STATES A740BarrierLayoutToState(D3D12DDI_BARRIER_LAYOUT layout) {
    switch (layout) {
    case D3D12DDI_BARRIER_LAYOUT_GENERIC_READ:
    case D3D12DDI_BARRIER_LAYOUT_DIRECT_QUEUE_GENERIC_READ:
    case D3D12DDI_BARRIER_LAYOUT_COMPUTE_QUEUE_GENERIC_READ:
    case D3D12DDI_BARRIER_LAYOUT_LEGACY_DIRECT_QUEUE_GENERIC_READ_COMPUTE_QUEUE_ACCESSIBLE:
        return (D3D12DDI_RESOURCE_STATES)A740_D12_STATE_GENERIC_READ;
    case D3D12DDI_BARRIER_LAYOUT_RENDER_TARGET:
        return (D3D12DDI_RESOURCE_STATES)A740_D12_STATE_RENDER_TARGET;
    case D3D12DDI_BARRIER_LAYOUT_UNORDERED_ACCESS:
    case D3D12DDI_BARRIER_LAYOUT_DIRECT_QUEUE_UNORDERED_ACCESS:
    case D3D12DDI_BARRIER_LAYOUT_COMPUTE_QUEUE_UNORDERED_ACCESS:
        return (D3D12DDI_RESOURCE_STATES)A740_D12_STATE_UNORDERED_ACCESS;
    case D3D12DDI_BARRIER_LAYOUT_DEPTH_STENCIL_WRITE:
        return (D3D12DDI_RESOURCE_STATES)A740_D12_STATE_DEPTH_WRITE;
    case D3D12DDI_BARRIER_LAYOUT_DEPTH_STENCIL_READ:
        return (D3D12DDI_RESOURCE_STATES)A740_D12_STATE_DEPTH_READ;
    case D3D12DDI_BARRIER_LAYOUT_SHADER_RESOURCE:
    case D3D12DDI_BARRIER_LAYOUT_DIRECT_QUEUE_SHADER_RESOURCE:
    case D3D12DDI_BARRIER_LAYOUT_COMPUTE_QUEUE_SHADER_RESOURCE:
    case D3D12DDI_BARRIER_LAYOUT_LEGACY_SHADER_RESOURCE:
        return (D3D12DDI_RESOURCE_STATES)(A740_D12_STATE_PIXEL_SHADER_RES | A740_D12_STATE_NON_PIXEL_SHADER_RES);
    case D3D12DDI_BARRIER_LAYOUT_LEGACY_PIXEL_SHADER_RESOURCE:
        return (D3D12DDI_RESOURCE_STATES)A740_D12_STATE_PIXEL_SHADER_RES;
    case D3D12DDI_BARRIER_LAYOUT_COPY_SOURCE:
    case D3D12DDI_BARRIER_LAYOUT_DIRECT_QUEUE_COPY_SOURCE:
    case D3D12DDI_BARRIER_LAYOUT_COMPUTE_QUEUE_COPY_SOURCE:
    case D3D12DDI_BARRIER_LAYOUT_LEGACY_COPY_SOURCE:
        return (D3D12DDI_RESOURCE_STATES)A740_D12_STATE_COPY_SOURCE;
    case D3D12DDI_BARRIER_LAYOUT_COPY_DEST:
    case D3D12DDI_BARRIER_LAYOUT_DIRECT_QUEUE_COPY_DEST:
    case D3D12DDI_BARRIER_LAYOUT_COMPUTE_QUEUE_COPY_DEST:
    case D3D12DDI_BARRIER_LAYOUT_LEGACY_COPY_DEST:
        return (D3D12DDI_RESOURCE_STATES)A740_D12_STATE_COPY_DEST;
    case D3D12DDI_BARRIER_LAYOUT_RESOLVE_SOURCE:
        return (D3D12DDI_RESOURCE_STATES)A740_D12_STATE_RESOLVE_SOURCE;
    case D3D12DDI_BARRIER_LAYOUT_RESOLVE_DEST:
        return (D3D12DDI_RESOURCE_STATES)A740_D12_STATE_RESOLVE_DEST;
    default:
        return (D3D12DDI_RESOURCE_STATES)A740_D12_STATE_COMMON;
    }
}

static void A740TranslateCreateRes0088(D3D12DDIARG_CREATERESOURCE_0003 *dst, const D3D12DDIARG_CREATERESOURCE_0088 *src) {
    memset(dst, 0, sizeof(*dst));
    if (!src) return;
    dst->ReuseBufferGPUVA     = src->ReuseBufferGPUVA;
    dst->ResourceType         = src->ResourceType;
    dst->Width                = src->Width;
    dst->Height               = src->Height;
    dst->DepthOrArraySize     = src->DepthOrArraySize;
    dst->MipLevels            = src->MipLevels;
    dst->Format               = src->Format;
    dst->SampleDesc           = src->SampleDesc;
    dst->Layout               = src->Layout;
    dst->Flags                = src->Flags;
    dst->InitialResourceState = A740BarrierLayoutToState(src->InitialBarrierLayout);
    dst->pRowMajorLayout      = src->pRowMajorLayout;
}

static D3D12DDI_HEAP_AND_RESOURCE_SIZES APIENTRY D12CalcHeapResSizes_0088(
    D3D12DDI_HDEVICE hDev, const D3D12DDIARG_CREATEHEAP_0001 *pHeap,
    const D3D12DDIARG_CREATERESOURCE_0088 *pRes, D3D12DDI_HPROTECTEDRESOURCESESSION_0030 hProt)
{
    D3D12DDIARG_CREATERESOURCE_0003 legacyRes;
    if (pRes) A740TranslateCreateRes0088(&legacyRes, pRes);
    return D12CalcHeapResSizes_0030(hDev, pHeap, pRes ? &legacyRes : NULL, hProt);
}

static HRESULT APIENTRY D12CreateHeapAndResource_0088(
    D3D12DDI_HDEVICE hDev, const D3D12DDIARG_CREATEHEAP_0001 *pHeapArgs, D3D12DDI_HHEAP hHeap,
    D3D12DDI_HRTRESOURCE hRTRes, const D3D12DDIARG_CREATERESOURCE_0088 *pResArgs,
    const D3D12DDI_CLEAR_VALUES *pClear, D3D12DDI_HPROTECTEDRESOURCESESSION_0030 hProt, D3D12DDI_HRESOURCE hRes)
{
    if (hProt.pDrvPrivate) {
        D12Log("D12 CreateHeapAndResource_0088: E_NOTIMPL hProt=%p\n", hProt.pDrvPrivate);
        return E_NOTIMPL;
    }
    D3D12DDIARG_CREATERESOURCE_0003 legacyRes;
    if (pResArgs) {
        if (pResArgs->NumCastableFormats != 0 ||
            pResArgs->SamplerFeedbackMipRegion.Width != 0 ||
            pResArgs->SamplerFeedbackMipRegion.Height != 0 ||
            pResArgs->SamplerFeedbackMipRegion.Depth != 0) {
            D12Log("D12 CreateHeapAndResource_0088: E_NOTIMPL cast=%u sf=%ux%ux%u type=%u fmt=%u %llux%u\n",
                   pResArgs->NumCastableFormats, pResArgs->SamplerFeedbackMipRegion.Width,
                   pResArgs->SamplerFeedbackMipRegion.Height, pResArgs->SamplerFeedbackMipRegion.Depth,
                   (unsigned)pResArgs->ResourceType, (unsigned)pResArgs->Format,
                   (unsigned long long)pResArgs->Width, pResArgs->Height);
            return E_NOTIMPL;
        }
        A740TranslateCreateRes0088(&legacyRes, pResArgs);
    }
    HRESULT hr = D12CreateHeapAndResource_0030(hDev, pHeapArgs, hHeap, hRTRes,
                                               pResArgs ? &legacyRes : NULL, pClear, hProt, hRes);
    if (FAILED(hr)) {
        D12Log("D12 CreateHeapAndResource_0088: FAIL hr=0x%08lx hp=%p res=%p type=%u fmt=%u %llux%u\n",
               (unsigned long)hr, (const void *)pHeapArgs, (const void *)pResArgs,
               pResArgs ? (unsigned)pResArgs->ResourceType : 0u,
               pResArgs ? (unsigned)pResArgs->Format : 0u,
               pResArgs ? (unsigned long long)pResArgs->Width : 0ULL,
               pResArgs ? pResArgs->Height : 0u);
    }
    return hr;
}

static VOID APIENTRY D12DestroyHeapAndResource(D3D12DDI_HDEVICE hDev, D3D12DDI_HHEAP hHeap, D3D12DDI_HRESOURCE hRes) {
    A740D12Device *dev   = (A740D12Device *)hDev.pDrvPrivate;
    A740D12Resource *res = (A740D12Resource *)hRes.pDrvPrivate;
    A740D12Heap *hp      = (A740D12Heap *)hHeap.pDrvPrivate;

    if (hp && hp->byteSize >= (32ULL << 20)) {
        static volatile LONG s_BigFreeLog = 0;
        if (InterlockedIncrement(&s_BigFreeLog) <= 32) {
            D12Log("D12 BigFree: hp=%p sz=%lluMB vkH=%p vkR=%p\n",
                   (void *)hp, (unsigned long long)(hp->byteSize >> 20),
                   (void *)hp->vkHeap, (void *)(res ? res->vkRes : NULL));
        }
    }

    /* 5.5: Untrack mapped texture and release ExistingSysMem KMT allocation BEFORE freeing backing vkRes */
    bool retainBacking = false;
    if (hp) {
        A740UntrackMappedTexture(dev, hp, NULL);
        if (hp->sysmemAlloc) {
            HRESULT hrDe = A740ReleaseKmtAlloc(dev, hp->hRTResource, hp->sysmemAlloc, hp->sysmemAssocWithRes);
            if (FAILED(hrDe)) {
                D12Log("D12 DestroyHeap: sysmem DeallocateCb FAIL alloc=0x%x hr=0x%08lx (retaining backing)\n",
                       (unsigned)hp->sysmemAlloc, (unsigned long)hrDe);
                retainBacking = true;
            }
            hp->sysmemAlloc        = 0;
            hp->sysmemAssocWithRes = false;
        }
    }

    if (hp && hp->committedRes == res)
        hp->committedRes = NULL;
    if (res && res->heap && res->heap->committedRes == res) {
        if (res->heap != hp)
            A740UntrackMappedTexture(dev, res->heap, NULL);
        res->heap->committedRes = NULL;
    }

    if (res) {
        if (res->presentShadow) {
            A740D12Resource *sh = res->presentShadow;
            res->presentShadow = NULL;
            if (sh->vkRes) {
                A740Vkd3dResDestroy(sh->vkRes);
                sh->vkRes = NULL;
            }
            if (sh->kmtOwned && sh->kmtAlloc) {
                (void)A740ReleaseKmtAlloc(dev, sh->hRTResource.handle, sh->kmtAlloc, sh->kmtAssocWithRes);
                sh->kmtAlloc = 0;
            }
            free(sh);
        }
        if (res->vkRes) {
            if (!retainBacking)
                A740Vkd3dResDestroy(res->vkRes);
            res->vkRes = NULL;
        }
        if (res->kmtOwned && res->kmtAlloc) {
            D3DKMT_HANDLE ka = res->kmtAlloc;
            if (hp && hp->bo.hWddmAlloc == ka) {
                hp->bo.hWddmAlloc    = 0;
                hp->bo.ownsWddmAlloc = false;
            }
            (void)A740ReleaseKmtAlloc(dev, res->hRTResource.handle, ka, res->kmtAssocWithRes);
            res->kmtAlloc        = 0;
            res->kmtOwned        = false;
            res->kmtAssocWithRes = false;
        }
    }

    if (hp) {
        if (dev && hp->cpuProp == D3D12DDI_CPU_PAGE_PROPERTY_WRITE_BACK)
            InterlockedDecrement(&dev->readbackHeapCount);
        if (hp->spanBuf) {
            A740Vkd3dResDestroy(hp->spanBuf);
            hp->spanBuf = NULL;
        }
        if (hp->vkHeap) {
            A740Vkd3dHeapDestroy(hp->vkHeap);
            hp->vkHeap = NULL;
        }
        A740BoFree(dev, &hp->bo);
    }
}

static HRESULT APIENTRY D12MakeResident(D3D12DDI_HDEVICE, D3D12DDIARG_MAKERESIDENT_0001 *pArgs) {
    if (pArgs) pArgs->WaitMask = 0;
    return S_OK;
}
static HRESULT APIENTRY D12Evict(D3D12DDI_HDEVICE, const D3D12DDIARG_EVICT *) { return S_OK; }

static DXGI_FORMAT A740DxgiFormatFromAlloc(const struct topazgpu_alloc *priv) {
    if (priv->reserved[1] != 0u)
        return (DXGI_FORMAT)priv->reserved[1];
    switch (priv->format) {
    case 21:  return DXGI_FORMAT_B8G8R8A8_UNORM;
    case 22:  return DXGI_FORMAT_B8G8R8X8_UNORM;
    case 31:  return DXGI_FORMAT_R10G10B10A2_UNORM;
    case 32:  return DXGI_FORMAT_R8G8B8A8_UNORM;
    case 113: return DXGI_FORMAT_R16G16B16A16_FLOAT;
    default:  return DXGI_FORMAT_B8G8R8A8_UNORM;
    }
}

static D3D12DDI_HEAP_AND_RESOURCE_SIZES APIENTRY D12CalcOpenHeapResSizes(D3D12DDI_HDEVICE, const D3D12DDIARG_OPENHEAP_0003 *) {
    D3D12DDI_HEAP_AND_RESOURCE_SIZES s = { sizeof(A740D12Heap), sizeof(A740D12Resource) };
    return s;
}

static HRESULT APIENTRY D12OpenHeapAndResource(
    D3D12DDI_HDEVICE hDev, const D3D12DDIARG_OPENHEAP_0003 *pOpen, D3D12DDI_HHEAP hHeap,
    D3D12DDI_HRTRESOURCE hRTRes, D3D12DDI_HRESOURCE hRes)
{
    A740D12Device *dev   = (A740D12Device *)hDev.pDrvPrivate;
    A740D12Heap *hp      = (A740D12Heap *)hHeap.pDrvPrivate;
    A740D12Resource *res = (A740D12Resource *)hRes.pDrvPrivate;
    if (!dev || !dev->vk || (!hp && !res) || !pOpen || pOpen->NumAllocations == 0 || !pOpen->pOpenAllocationInfo)
        return E_INVALIDARG;

    if (hp)  memset(hp, 0, sizeof(*hp));
    if (res) memset(res, 0, sizeof(*res));

    const struct topazgpu_alloc *priv = NULL;
    if (pOpen->pOpenAllocationInfo[0].pPrivateDriverData &&
        pOpen->pOpenAllocationInfo[0].PrivateDriverDataSize >= sizeof(*priv)) {
        priv = (const struct topazgpu_alloc *)pOpen->pOpenAllocationInfo[0].pPrivateDriverData;
    } else if (pOpen->pPrivateDriverData && pOpen->PrivateDriverDataSize >= sizeof(*priv)) {
        priv = (const struct topazgpu_alloc *)pOpen->pPrivateDriverData;
    }

    if (!priv || priv->magic != TOPAZGPU_ALLOC_MAGIC || priv->bo == 0u ||
        (res && (priv->width == 0u || priv->height == 0u))) {
        D12Log("D12 OpenHeapAndResource REJECT: num=%u res=%p priv=%p magic=0x%x bo=%u %ux%u\n",
               pOpen->NumAllocations, (void *)res, (const void *)priv,
               priv ? priv->magic : 0u, priv ? priv->bo : 0u,
               priv ? priv->width : 0u, priv ? priv->height : 0u);
        return E_INVALIDARG;
    }

    D3DKMT_HANDLE hAlloc = pOpen->pOpenAllocationInfo[0].hAllocation;
    if (hAlloc != 0) {
        HRESULT hrRes = A740MakeResident(dev, hAlloc);
        if (FAILED(hrRes)) {
            D12Log("D12 OpenHeapAndResource MakeResident FAIL: alloc=0x%x hr=0x%08lx\n",
                   (unsigned)hAlloc, (unsigned long)hrRes);
            return hrRes;
        }
    }

    /* Heap-only open (hRes == NULL): record KMT allocation metadata cleanly without texture import. */
    if (!res) {
        hp->dev              = dev;
        hp->byteSize         = priv->size ? (UINT64)priv->size : 65536ULL;
        hp->pool             = D3D12DDI_MEMORY_POOL_L0;
        hp->cpuProp          = D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE;
        hp->bo.hWddmAlloc    = hAlloc;
        hp->bo.ownsWddmAlloc = false;
        hp->committedRes     = NULL;
        D12Log("D12 OpenHeapAndResource(heap-only) OK: gem=%u alloc=0x%x sz=%llu\n",
               priv->bo, (unsigned)hAlloc, (unsigned long long)hp->byteSize);
        return S_OK;
    }

    DXGI_FORMAT dxgiFmt = A740DxgiFormatFromAlloc(priv);
    A740D12ResourceDesc rd;
    memset(&rd, 0, sizeof(rd));
    rd.dimension    = 3u; /* TEXTURE2D */
    rd.width        = priv->width;
    rd.height       = priv->height;
    rd.depthOrArray = 1u;
    rd.mipLevels    = 1u;
    rd.format       = (uint32_t)dxgiFmt;
    rd.sampleCount  = 1u;
    rd.d3d12Flags   = (priv->flags & TOPAZGPU_ALLOC_F_D3D12)
        ? priv->reserved[3]
        : (0x01u | 0x20u); /* D3D11 interop default: ALLOW_RENDER_TARGET | ALLOW_SIMULTANEOUS_ACCESS */
    rd.initialState = (uint32_t)pOpen->InitialResourceState;

    bool isOptimal = (priv->reserved[0] == A740_D11_ALLOC_TAG_OPTIMAL);
    rd.layout = isOptimal ? A740_D12_EXT_LAYOUT_OPTIMAL : 0u;
    uint32_t outGem = 0u, outPitch = 0u, outOff = 0u;
    uint64_t outSize = 0ULL;
    A740Vkd3dResource *vkRes = A740Vkd3dResCreateLinearExternal(
        dev->vk, &rd, priv->bo, &outGem, &outPitch, &outSize, &outOff);
    if (!vkRes) {
        D12Log("D12 OpenHeapAndResource IMPORT FAIL: gem=%u %ux%u fmt=%u opt=%d\n",
               priv->bo, priv->width, priv->height, (unsigned)dxgiFmt, isOptimal ? 1 : 0);
        return E_OUTOFMEMORY;
    }

    if (hp) {
        hp->dev              = dev;
        hp->byteSize         = outSize ? outSize : (UINT64)priv->size;
        hp->pool             = D3D12DDI_MEMORY_POOL_L0;
        hp->cpuProp          = D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE;
        hp->bo.hWddmAlloc    = hAlloc;
        hp->bo.ownsWddmAlloc = false;
        hp->committedRes     = res;
    }
    res->dev               = dev;
    res->heap              = hp;
    res->vkRes             = vkRes;
    res->hRTResource       = hRTRes;
    res->kmtAlloc          = hAlloc;
    res->kmtOwned          = false; /* runtime owns opened KMT allocation */
    res->kmtAssocWithRes   = false;
    res->isDirectLinear    = !isOptimal;
    res->isOptimalExternal = isOptimal;
    res->gemName           = priv->bo;
    res->boOffset          = outOff;
    res->type              = D3D12DDI_RT_TEXTURE2D;
    res->origLayout        = isOptimal ? D3D12DDI_TL_UNDEFINED : D3D12DDI_TL_ROW_MAJOR;
    res->width             = priv->width;
    res->height            = priv->height;
    res->depthOrArray      = 1u;
    res->mipLevels         = 1u;
    res->sampleCount       = 1u;
    res->format            = dxgiFmt;
    res->rowPitch          = outPitch ? outPitch : priv->pitch;
    res->totalBytes        = outSize ? outSize : (UINT64)priv->size;
    res->state             = pOpen->InitialResourceState;

    D12Log("D12 OpenHeapAndResource OK: gem=%u alloc=0x%x %ux%u fmt=%u pitch=%u opt=%d d12fl=0x%x\n",
           priv->bo, (unsigned)hAlloc, priv->width, priv->height,
           (unsigned)dxgiFmt, outPitch ? outPitch : priv->pitch, isOptimal ? 1 : 0, rd.d3d12Flags);
    return S_OK;
}

static D3D12DDI_HEAP_AND_RESOURCE_SIZES APIENTRY D12CalcOpenHeapResSizes_0043(
    D3D12DDI_HDEVICE hDev, const D3D12DDIARG_OPENHEAP_0003 *pOpen, D3D12DDI_HPROTECTEDRESOURCESESSION_0030)
{
    return D12CalcOpenHeapResSizes(hDev, pOpen);
}

static HRESULT APIENTRY D12OpenHeapAndResource_0043(
    D3D12DDI_HDEVICE hDev, const D3D12DDIARG_OPENHEAP_0003 *pOpen, D3D12DDI_HHEAP hHeap,
    D3D12DDI_HRTRESOURCE hRTRes, D3D12DDI_HPROTECTEDRESOURCESESSION_0030 hProt, D3D12DDI_HRESOURCE hRes)
{
    if (hProt.pDrvPrivate) return E_NOTIMPL;
    return D12OpenHeapAndResource(hDev, pOpen, hHeap, hRTRes, hRes);
}

/* Query Heaps & Command Signatures */
static SIZE_T APIENTRY D12CalcQueryHeapSize(D3D12DDI_HDEVICE, const D3D12DDIARG_CREATE_QUERY_HEAP_0001 *) {
    return sizeof(A740D12QueryHeapObj);
}
static HRESULT APIENTRY D12CreateQueryHeap(
    D3D12DDI_HDEVICE hDev, const D3D12DDIARG_CREATE_QUERY_HEAP_0001 *pArgs, D3D12DDI_HQUERYHEAP hObj)
{
    A740D12Device *dev      = (A740D12Device *)hDev.pDrvPrivate;
    A740D12QueryHeapObj *qh = (A740D12QueryHeapObj *)hObj.pDrvPrivate;
    if (!dev || !dev->vk || !qh || !pArgs) return E_INVALIDARG;
    memset(qh, 0, sizeof(*qh));
    qh->dev = dev;
    qh->vk  = A740Vkd3dQueryHeapCreate(dev->vk, (uint32_t)pArgs->Type, pArgs->Count);
    return qh->vk ? S_OK : E_FAIL;
}
static VOID APIENTRY D12DestroyQueryHeap(D3D12DDI_HDEVICE, D3D12DDI_HQUERYHEAP hObj) {
    A740D12QueryHeapObj *qh = (A740D12QueryHeapObj *)hObj.pDrvPrivate;
    if (qh && qh->vk) { A740Vkd3dQueryHeapDestroy(qh->vk); qh->vk = NULL; }
}

static SIZE_T APIENTRY D12CalcCmdSigSize(D3D12DDI_HDEVICE, const D3D12DDIARG_CREATE_COMMAND_SIGNATURE_0001 *) {
    return sizeof(A740D12CmdSigObj);
}
static HRESULT APIENTRY D12CreateCmdSig(
    D3D12DDI_HDEVICE hDev, const D3D12DDIARG_CREATE_COMMAND_SIGNATURE_0001 *pArgs, D3D12DDI_HCOMMANDSIGNATURE hObj)
{
    A740D12Device *dev   = (A740D12Device *)hDev.pDrvPrivate;
    A740D12CmdSigObj *cs = (A740D12CmdSigObj *)hObj.pDrvPrivate;
    if (!dev || !dev->vk || !cs || !pArgs || pArgs->NumArgumentDescs == 0 || !pArgs->pArgumentDescs)
        return E_INVALIDARG;

    memset(cs, 0, sizeof(*cs));
    cs->dev = dev;

    A740D12IndirectArgDesc *arr = (A740D12IndirectArgDesc *)calloc(pArgs->NumArgumentDescs, sizeof(*arr));
    if (!arr) return E_OUTOFMEMORY;

    for (UINT i = 0; i < pArgs->NumArgumentDescs; i++) {
        const D3D12DDI_INDIRECT_ARGUMENT_DESC &s = pArgs->pArgumentDescs[i];
        arr[i].type = (uint32_t)s.Type;
        switch (s.Type) {
        case D3D12DDI_INDIRECT_ARGUMENT_TYPE_VERTEX_BUFFER_VIEW:
            arr[i].slotOrParam = s.VertexBuffer.Slot;
            break;
        case D3D12DDI_INDIRECT_ARGUMENT_TYPE_CONSTANT:
            arr[i].slotOrParam    = s.Constant.RootParameterIndex;
            arr[i].destOffset32   = s.Constant.DestOffsetIn32BitValues;
            arr[i].num32BitValues = s.Constant.Num32BitValuesToSet;
            break;
        case D3D12DDI_INDIRECT_ARGUMENT_TYPE_CONSTANT_BUFFER_VIEW:
            arr[i].slotOrParam = s.ConstantBufferView.RootParameterIndex;
            break;
        case D3D12DDI_INDIRECT_ARGUMENT_TYPE_SHADER_RESOURCE_VIEW:
            arr[i].slotOrParam = s.ShaderResourceView.RootParameterIndex;
            break;
        case D3D12DDI_INDIRECT_ARGUMENT_TYPE_UNORDERED_ACCESS_VIEW:
            arr[i].slotOrParam = s.UnorderedAccessView.RootParameterIndex;
            break;
        default:
            break;
        }
    }

    A740D12RootSigObj *rs = (A740D12RootSigObj *)pArgs->hRootSignature.pDrvPrivate;
    cs->vk = A740Vkd3dCmdSigCreate(dev->vk, pArgs->ByteStride, pArgs->NumArgumentDescs, arr, rs ? rs->vk : NULL);
    free(arr);
    return cs->vk ? S_OK : E_FAIL;
}
static VOID APIENTRY D12DestroyCmdSig(D3D12DDI_HDEVICE, D3D12DDI_HCOMMANDSIGNATURE hObj) {
    A740D12CmdSigObj *cs = (A740D12CmdSigObj *)hObj.pDrvPrivate;
    if (cs && cs->vk) { A740Vkd3dCmdSigDestroy(cs->vk); cs->vk = NULL; }
}

/* Resource Info Queries */
static D3D12DDI_GPU_VIRTUAL_ADDRESS APIENTRY D12CheckResGpuVa(D3D12DDI_HDEVICE, D3D12DDI_HRESOURCE hRes) {
    A740D12Resource *r = (A740D12Resource *)hRes.pDrvPrivate;
    if (!r) return 0ULL;
    if (r->vkRes) {
        uint64_t va = A740Vkd3dResGetGpuVa(r->vkRes);
        if (va) return va;
    }
    return r->heap ? r->heap->bo.gpuVa : 0ULL;
}

static VOID APIENTRY D12CheckResAllocInfo_0022(
    D3D12DDI_HDEVICE hDev, const D3D12DDIARG_CREATERESOURCE_0003 *pRes, D3D12DDI_RESOURCE_OPTIMIZATION_FLAGS,
    UINT32 AlignmentRestriction, UINT, D3D12DDI_RESOURCE_ALLOCATION_INFO_0022 *pOut)
{
    if (!pOut) return;
    memset(pOut, 0, sizeof(*pOut));
    A740D12Device *dev = (A740D12Device *)hDev.pDrvPrivate;

    /* 5.7: Buffers always have fixed 64 KiB placement alignment (clamp AlignmentRestriction <= 64 KiB) */
    if (pRes && pRes->ResourceType == D3D12DDI_RT_BUFFER) {
        UINT32 clamped  = (AlignmentRestriction > 65536U) ? 65536U : AlignmentRestriction;
        UINT32 bufAlign = clamped ? clamped : 65536U;
        pOut->ResourceDataSize              = pRes->Width;
        pOut->ResourceDataAlignment         = bufAlign;
        pOut->AdditionalDataHeaderAlignment = 1U;
        pOut->AdditionalDataAlignment       = 1U;
        pOut->Layout                        = D3D12DDI_TL_ROW_MAJOR;
        return;
    }

    uint64_t sz = 0ULL, align = 65536ULL;
    if (dev && dev->vk && pRes) {
        A740D12ResourceDesc rd;
        A740FillResDesc(&rd, pRes);
        rd.alignment = (uint64_t)AlignmentRestriction;
        A740Vkd3dDeviceGetResAllocInfo(dev->vk, &rd, &sz, &align);
    }
    if (sz == 0ULL) {
        UINT pitch = 0;
        sz = CalcResBytes(pRes, &pitch);
    }
    pOut->ResourceDataSize              = sz;
    pOut->ResourceDataAlignment         = (sz == UINT64_MAX) ? (UINT32)align : (align ? (UINT32)align : 65536U);
    pOut->AdditionalDataHeaderAlignment = 1U;
    pOut->AdditionalDataAlignment       = 1U;
    pOut->Layout = (pRes && pRes->Layout != D3D12DDI_TL_UNDEFINED) ? pRes->Layout : D3D12DDI_TL_ROW_MAJOR;
}

static VOID APIENTRY D12CheckResAllocInfo_0088(
    D3D12DDI_HDEVICE hDev, const D3D12DDIARG_CREATERESOURCE_0088 *pRes, D3D12DDI_RESOURCE_OPTIMIZATION_FLAGS Flags,
    UINT32 AlignmentRestriction, UINT NodeMask, D3D12DDI_RESOURCE_ALLOCATION_INFO_0022 *pOut)
{
    D3D12DDIARG_CREATERESOURCE_0003 legacyRes;
    if (pRes) A740TranslateCreateRes0088(&legacyRes, pRes);
    D12CheckResAllocInfo_0022(hDev, pRes ? &legacyRes : NULL, Flags, AlignmentRestriction, NodeMask, pOut);
}

static VOID APIENTRY D12CheckSubresourceInfo(
    D3D12DDI_HDEVICE, D3D12DDI_HRESOURCE hRes, UINT Subresource, D3D12DDI_SUBRESOURCE_INFO *pOut)
{
    if (!pOut) return;
    memset(pOut, 0, sizeof(*pOut));
    A740D12Resource *r = (A740D12Resource *)hRes.pDrvPrivate;
    if (!r) return;

    if (r->type == D3D12DDI_RT_BUFFER) {
        pOut->Offset      = 0ULL;
        pOut->RowStride   = r->width;
        pOut->DepthStride = r->width;
        return;
    }

    uint64_t off = 0ULL;
    uint32_t rowPitch = 0u, depthPitch = 0u;
    if (r->vkRes && A740Vkd3dResGetSubresourceLayout(r->vkRes, Subresource, &off, &rowPitch, &depthPitch) == 0) {
        pOut->Offset      = off;
        pOut->RowStride   = rowPitch;
        pOut->DepthStride = depthPitch;
    }
}

static VOID APIENTRY D12CheckExistingResAllocInfo_0022(
    D3D12DDI_HDEVICE hDev, D3D12DDI_HRESOURCE hRes, D3D12DDI_RESOURCE_ALLOCATION_INFO_0022 *pOut)
{
    if (!pOut) return;
    memset(pOut, 0, sizeof(*pOut));
    A740D12Device *dev = (A740D12Device *)hDev.pDrvPrivate;
    A740D12Resource *r = (A740D12Resource *)hRes.pDrvPrivate;
    if (r && r->type == D3D12DDI_RT_BUFFER) {
        pOut->ResourceDataSize              = r->width;
        pOut->ResourceDataAlignment         = 65536U;
        pOut->AdditionalDataHeaderAlignment = 1U;
        pOut->AdditionalDataAlignment       = 1U;
        pOut->Layout                        = D3D12DDI_TL_ROW_MAJOR;
        return;
    }

    uint64_t sz = r ? r->totalBytes : 4096ULL;
    uint64_t align = 65536ULL;
    if (dev && dev->vk && r && r->vkRes) {
        A740Vkd3dResGetAllocInfo(dev->vk, r->vkRes, &sz, &align);
    }
    pOut->ResourceDataSize              = sz;
    pOut->ResourceDataAlignment         = (sz == UINT64_MAX) ? (UINT32)align : (align ? (UINT32)align : 65536U);
    pOut->AdditionalDataHeaderAlignment = 1U;
    pOut->AdditionalDataAlignment       = 1U;
    pOut->Layout = (r && r->origLayout != D3D12DDI_TL_UNDEFINED) ? r->origLayout : D3D12DDI_TL_ROW_MAJOR;
    /* 5.7: CPU-visible existing textures expose vkd3d's linear staging memory -> report ROW_MAJOR */
    if (r && r->type != D3D12DDI_RT_BUFFER && r->vkRes && A740Vkd3dResAcquireCpuPtr(r->vkRes) != NULL)
        pOut->Layout = D3D12DDI_TL_ROW_MAJOR;
}

static HRESULT APIENTRY D12OfferResources(D3D12DDI_HDEVICE, const D3D12DDIARG_OFFERRESOURCES *) { return S_OK; }
static HRESULT APIENTRY D12ReclaimResources(D3D12DDI_HDEVICE, D3D12DDIARG_RECLAIMRESOURCES_0001 *pArgs) {
    if (pArgs) {
        for (UINT i = 0; pArgs->pDiscarded && i < pArgs->NumObjects; i++) pArgs->pDiscarded[i] = FALSE;
        pArgs->WaitMask = 0;
    }
    return S_OK;
}
static UINT APIENTRY D12GetImplicitPhysAdapterMask(D3D12DDI_HDEVICE) { return 1U; }
static UINT APIENTRY D12GetPresentPrivDataSize(D3D12DDI_HDEVICE, const D3D12DDIARG_PRESENT_0001 *) { return 0U; }
static VOID APIENTRY D12QueryNodeMap(D3D12DDI_HDEVICE, UINT n, UINT *pMap) {
    if (pMap) for (UINT i = 0; i < n; i++) pMap[i] = i;
}
static HRESULT APIENTRY D12RetrieveShaderComment(D3D12DDI_HDEVICE, D3D12DDI_HPIPELINESTATE, WCHAR *, SIZE_T *pSz) {
    if (pSz) *pSz = 0; return S_OK;
}
static D3DKMT_HANDLE APIENTRY D12CheckResAllocHandle(D3D12DDI_HDEVICE, D3D12DDI_HRESOURCE hRes) {
    A740D12Resource *r = (A740D12Resource *)hRes.pDrvPrivate;
    if (!r) return 0U;
    if (r->kmtAlloc) return r->kmtAlloc;
    if (r->presentShadow && r->presentShadow->kmtAlloc) return r->presentShadow->kmtAlloc;
    if (r->heap && r->heap->sysmemAlloc) return r->heap->sysmemAlloc;
    return r->heap ? r->heap->bo.hWddmAlloc : 0U;
}

/* 8.1: Real ID3D12PipelineLibrary1 DDIs backed by A740Vkd3dPipeLib* */
static SIZE_T APIENTRY D12CalcPipelineLibSize_0010(D3D12DDI_HDEVICE, const D3D12DDIARG_CREATE_PIPELINE_LIBRARY_0010 *) {
    return sizeof(A740D12PipeLibObj);
}

static HRESULT APIENTRY D12CreatePipelineLib_0010(
    D3D12DDI_HDEVICE hDev, const D3D12DDIARG_CREATE_PIPELINE_LIBRARY_0010 *pArgs, D3D12DDI_HPIPELINELIBRARY hLib)
{
    A740D12Device *dev      = (A740D12Device *)hDev.pDrvPrivate;
    A740D12PipeLibObj *lib  = (A740D12PipeLibObj *)hLib.pDrvPrivate;
    if (!dev || !dev->vk || !lib || !pArgs) return E_INVALIDARG;

    memset(lib, 0, sizeof(*lib));
    lib->dev = dev;

    if (pArgs->InitialDataSize > 0) {
        if (!pArgs->pInitialData) return E_INVALIDARG;
        lib->initialBlob = malloc(pArgs->InitialDataSize);
        if (!lib->initialBlob) return E_OUTOFMEMORY;
        memcpy(lib->initialBlob, pArgs->pInitialData, pArgs->InitialDataSize);
    }

    int32_t hrLib = 0;
    lib->vkLib = A740Vkd3dPipeLibCreate(dev->vk, lib->initialBlob, pArgs->InitialDataSize, &hrLib);
    D12Log("D12 CreatePipelineLib_0010: initSz=%zu hr=0x%08lx vkLib=%p\n",
           (size_t)pArgs->InitialDataSize, (unsigned long)hrLib, (void *)lib->vkLib);
    if (!lib->vkLib) {
        free(lib->initialBlob);
        lib->initialBlob = NULL;
        return FAILED((HRESULT)hrLib) ? (HRESULT)hrLib : E_INVALIDARG;
    }
    return S_OK;
}

static VOID APIENTRY D12DestroyPipelineLib_0010(D3D12DDI_HDEVICE, D3D12DDI_HPIPELINELIBRARY hLib) {
    A740D12PipeLibObj *lib = (A740D12PipeLibObj *)hLib.pDrvPrivate;
    if (!lib) return;
    if (lib->vkLib) {
        A740Vkd3dPipeLibDestroy(lib->vkLib);
        lib->vkLib = NULL;
    }
    free(lib->initialBlob);
    lib->initialBlob = NULL;
}

static HRESULT APIENTRY D12AddPsoToLib_0010(
    D3D12DDI_HDEVICE, D3D12DDI_HPIPELINELIBRARY hLib, D3D12DDI_HPIPELINESTATE hPso, UINT PipelineIndex)
{
    A740D12PipeLibObj *lib = (A740D12PipeLibObj *)hLib.pDrvPrivate;
    A740D12PsoObj *pso     = (A740D12PsoObj *)hPso.pDrvPrivate;
    if (!lib || !lib->vkLib || !pso || !pso->vk) return E_INVALIDARG;

    uint16_t name[9];
    A740FormatPipeLibName(PipelineIndex, name);
    return (HRESULT)A740Vkd3dPipeLibStore(lib->vkLib, name, pso->vk);
}

static SIZE_T APIENTRY D12CalcSerializedLibSize_0010(D3D12DDI_HDEVICE, D3D12DDI_HPIPELINELIBRARY hLib) {
    A740D12PipeLibObj *lib = (A740D12PipeLibObj *)hLib.pDrvPrivate;
    if (!lib || !lib->vkLib) return 0;
    return (SIZE_T)A740Vkd3dPipeLibGetSerializedSize(lib->vkLib);
}

static HRESULT APIENTRY D12SerializeLib_0010(D3D12DDI_HDEVICE, D3D12DDI_HPIPELINELIBRARY hLib, VOID *pData) {
    A740D12PipeLibObj *lib = (A740D12PipeLibObj *)hLib.pDrvPrivate;
    if (!lib || !lib->vkLib || !pData) return E_INVALIDARG;
    size_t sz = A740Vkd3dPipeLibGetSerializedSize(lib->vkLib);
    return (HRESULT)A740Vkd3dPipeLibSerialize(lib->vkLib, pData, sz);
}

static VOID APIENTRY D12GetDebugAllocInfo_0014(
    D3D12DDI_HDEVICE, D3D12DDI_HANDLE_AND_TYPE, UINT *pNumVa,
    D3D12DDI_DEBUG_VIRTUAL_ADDRESS_ALLOCATION_INFO_0012 *, UINT *pNumKmt, D3D12DDI_DEBUG_KMT_ALLOCATION_INFO_0014 *)
{
    if (pNumVa) *pNumVa = 0;
    if (pNumKmt) *pNumKmt = 0;
}

/* DDI 0096 / R8 Background Processing & Meta Commands */
static VOID APIENTRY D12SetBackgroundProcessingMode_0062(
    D3D12DDI_HDEVICE, D3D12DDI_BACKGROUND_PROCESSING_MODE_0062,
    D3D12DDI_MEASUREMENTS_ACTION_0062, BOOL *pFurtherMeasurementsDesired)
{
    if (pFurtherMeasurementsDesired) *pFurtherMeasurementsDesired = FALSE;
}

static HRESULT APIENTRY D12EnumerateMetaCommands(
    D3D12DDI_HDEVICE, UINT *pNumMetaCommands, D3D12DDIARG_META_COMMAND_DESC *)
{
    if (pNumMetaCommands) *pNumMetaCommands = 0;
    return S_OK;
}

static HRESULT APIENTRY D12EnumerateMetaCommandParameters(
    D3D12DDI_HDEVICE, GUID, D3D12DDI_META_COMMAND_PARAMETER_STAGE,
    UINT *pParameterCount, D3D12DDIARG_META_COMMAND_PARAMETER_DESC *)
{
    if (pParameterCount) *pParameterCount = 0;
    return E_INVALIDARG;
}

/* Extended features table (0020/0021 & 0096) */
static HRESULT APIENTRY D12GetSupportedExtFeatures(D3D12DDI_HDEVICE, UINT32 *pCount, D3D12DDI_FEATURE_0020 *) {
    if (pCount) *pCount = 0; return S_OK;
}
static HRESULT APIENTRY D12GetSupportedExtFeatures_0096(
    D3D12DDI_HDEVICE hDev, D3D12DDI_FEATURE_0020, UINT32 *pCount, D3D12DDI_FEATURE_0020 *pFeats)
{
    return D12GetSupportedExtFeatures(hDev, pCount, pFeats);
}
static HRESULT APIENTRY D12GetSupportedExtFeatureVersions(D3D12DDI_HDEVICE, D3D12DDI_FEATURE_0020, UINT32 *pCount, UINT32 *) {
    if (pCount) *pCount = 0; return E_INVALIDARG;
}
static HRESULT APIENTRY D12EnableExtFeature(D3D12DDI_HDEVICE, D3D12DDI_FEATURE_0020, UINT32) { return E_INVALIDARG; }
static HRESULT APIENTRY D12SetExtFeatureCallbacks(D3D12DDI_HDEVICE, D3D12DDI_TABLE_TYPE, const VOID *, SIZE_T) { return S_OK; }

/* DXGI Base Functions for D3D12 Swapchains (stock Windows dxgi.dll MPO3 path!) */
static HRESULT APIENTRY D12DxgiPresent(DXGI_DDI_ARG_PRESENT *) { return S_OK; }
static HRESULT APIENTRY D12DxgiGetGammaCaps(DXGI_DDI_ARG_GET_GAMMA_CONTROL_CAPS *p) {
    if (p && p->pGammaCapabilities) memset(p->pGammaCapabilities, 0, sizeof(*p->pGammaCapabilities));
    return S_OK;
}
static HRESULT APIENTRY D12DxgiSetDisplayMode(DXGI_DDI_ARG_SETDISPLAYMODE *) { return S_OK; }
static HRESULT APIENTRY D12DxgiSetResPrio(DXGI_DDI_ARG_SETRESOURCEPRIORITY *) { return S_OK; }
static HRESULT APIENTRY D12DxgiQueryResidency(DXGI_DDI_ARG_QUERYRESOURCERESIDENCY *p) {
    if (p && p->pStatus) for (UINT i = 0; i < p->Resources; i++) p->pStatus[i] = DXGI_DDI_RESIDENCY_FULLY_RESIDENT;
    return S_OK;
}
static HRESULT APIENTRY D12DxgiRotate(DXGI_DDI_ARG_ROTATE_RESOURCE_IDENTITIES *) { return S_OK; }
static HRESULT APIENTRY D12DxgiBlt(DXGI_DDI_ARG_BLT *) { return S_OK; }
static HRESULT APIENTRY D12DxgiResolveShared(DXGI_DDI_ARG_RESOLVESHAREDRESOURCE *) { return S_OK; }
static HRESULT APIENTRY D12DxgiBlt1(DXGI_DDI_ARG_BLT1 *) { return S_OK; }
static HRESULT APIENTRY D12DxgiOffer(DXGI_DDI_ARG_OFFERRESOURCES *) { return S_OK; }
static HRESULT APIENTRY D12DxgiReclaim(DXGI_DDI_ARG_RECLAIMRESOURCES *) { return S_OK; }
static HRESULT APIENTRY D12DxgiGetMpoCaps(DXGI_DDI_ARG_GETMULTIPLANEOVERLAYCAPS *p) {
    if (p) { memset(&p->MultiplaneOverlayCaps, 0, sizeof(p->MultiplaneOverlayCaps)); p->MultiplaneOverlayCaps.MaxPlanes = 1; }
    return S_OK;
}
static HRESULT APIENTRY D12DxgiGetMpoGroupCaps(DXGI_DDI_ARG_GETMULTIPLANEOVERLAYGROUPCAPS *p) {
    if (p) {
        memset(&p->MultiplaneOverlayGroupCaps, 0, sizeof(p->MultiplaneOverlayGroupCaps));
        p->MultiplaneOverlayGroupCaps.NumPlanes        = 1;
        p->MultiplaneOverlayGroupCaps.MaxStretchFactor = 8.0f;
        p->MultiplaneOverlayGroupCaps.MaxShrinkFactor  = 0.25f;
    }
    return S_OK;
}
static HRESULT APIENTRY D12DxgiPresentMpo(DXGI_DDI_ARG_PRESENTMULTIPLANEOVERLAY *) { return S_OK; }
static HRESULT APIENTRY D12DxgiPresent1(DXGI_DDI_ARG_PRESENT1 *) { return S_OK; }
static HRESULT APIENTRY D12DxgiCheckPresentDur(DXGI_DDI_ARG_CHECKPRESENTDURATIONSUPPORT *p) {
    if (p) { p->ClosestSmallerDuration = p->DesiredPresentDuration; p->ClosestLargerDuration = p->DesiredPresentDuration; }
    return S_OK;
}
static HRESULT APIENTRY D12DxgiTrimResidency(DXGI_DDI_ARG_TRIMRESIDENCYSET *) { return S_OK; }
static HRESULT APIENTRY D12DxgiCheckMpoColor(DXGI_DDI_ARG_CHECKMULTIPLANEOVERLAYCOLORSPACESUPPORT *p) {
    if (p) p->Supported = TRUE; return S_OK;
}
static HRESULT APIENTRY D12DxgiPresentMpo1(DXGI_DDI_ARG_PRESENTMULTIPLANEOVERLAY1 *) { return S_OK; }

/* ============================================================================
 * D3D12 Adapter DDI (OpenAdapter12)
 * ============================================================================ */

static SIZE_T APIENTRY D12CalcPrivateDeviceSize(D3D12DDI_HADAPTER, const D3D12DDIARG_CALCPRIVATEDEVICESIZE *) {
    return sizeof(A740D12Device);
}

static HRESULT APIENTRY D12CreateDevice(D3D12DDI_HADAPTER hAdapter, const D3D12DDIARG_CREATEDEVICE_0003 *pArgs) {
    D12Log("D12 CreateDevice(vkd3d-proton): enter hAdapter=%p\n", hAdapter.pDrvPrivate);
    if (!hAdapter.pDrvPrivate || !pArgs || !pArgs->hDrvDevice.pDrvPrivate) return E_INVALIDARG;
    A740D12Device *dev = (A740D12Device *)pArgs->hDrvDevice.pDrvPrivate;
    memset(dev, 0, sizeof(*dev));
    dev->adapter   = (A740D12Adapter *)hAdapter.pDrvPrivate;
    dev->hRTDevice = pArgs->hRTDevice;
    if (pArgs->pKTCallbacks) {
        dev->ktCallbacks    = *pArgs->pKTCallbacks;
        dev->hasKtCallbacks = true;
    }
    if (pArgs->p12UMCallbacks) {
        dev->umCallbacks        = *pArgs->p12UMCallbacks;
        dev->hasUmCallbacks     = true;
    }
    if (pArgs->p12UMCallbacks_0022) {
        dev->umCallbacks0022    = *pArgs->p12UMCallbacks_0022;
        dev->hasUmCallbacks0022 = true;
    }
    dev->interfaceVer   = pArgs->Interface;
    dev->ddiVersion     = pArgs->Version;
    dev->nextCpuVaAlloc = 0x0000001000000000ULL;
    InitializeCriticalSection(&dev->lock);
    InitializeSRWLock(&dev->mappedTexLock);

    dev->vk = A740Vkd3dDeviceCreate();
    if (!dev->vk) {
        D12Log("D12 CreateDevice(vkd3d-proton): FATAL A740Vkd3dDeviceCreate failed\n");
        DeleteCriticalSection(&dev->lock);
        return E_FAIL;
    }
    A740Vkd3dDeviceQueryCaps(dev->vk, &dev->caps);

    /* 3.1: Create device WDDM paging queue for A740MakeResident */
    if (dev->hasKtCallbacks && dev->ktCallbacks.pfnCreatePagingQueueCb) {
        D3DDDICB_CREATEPAGINGQUEUE pq;
        memset(&pq, 0, sizeof(pq));
        pq.Priority             = D3DDDI_PAGINGQUEUE_PRIORITY_NORMAL;
        pq.PhysicalAdapterIndex = 0;
        HRESULT hrPq = dev->ktCallbacks.pfnCreatePagingQueueCb(dev->hRTDevice.handle, &pq);
        if (SUCCEEDED(hrPq)) {
            dev->pagingQueue   = pq.hPagingQueue;
            dev->pagingSyncObj = pq.hSyncObject;
        } else {
            D12Log("D12 CreateDevice: CreatePagingQueueCb FAIL hr=0x%08lx\n", (unsigned long)hrPq);
        }
    }

    D12Log("D12 CreateDevice(vkd3d-proton): ready vk=%p fl=0x%x sm=0x%x pq=0x%x\n",
           (void *)dev->vk, dev->caps.maxFeatureLevel, dev->caps.highestShaderModel,
           (unsigned)dev->pagingQueue);
    return S_OK;
}

static VOID APIENTRY D12DestroyDevice(D3D12DDI_HDEVICE hDevice) {
    A740D12Device *dev = (A740D12Device *)hDevice.pDrvPrivate;
    D12Log("D12 DestroyDevice(vkd3d-proton): dev=%p vk=%p pq=0x%x\n",
           (void *)dev, dev ? (void *)dev->vk : NULL, dev ? (unsigned)dev->pagingQueue : 0u);
    if (!dev) return;
    if (dev->vk) {
        A740Vkd3dDeviceDestroy(dev->vk);
        dev->vk = NULL;
    }
    if (dev->pagingQueue && dev->hasKtCallbacks && dev->ktCallbacks.pfnDestroyPagingQueueCb) {
        D3DDDI_DESTROYPAGINGQUEUE dpq;
        memset(&dpq, 0, sizeof(dpq));
        dpq.hPagingQueue = dev->pagingQueue;
        dev->ktCallbacks.pfnDestroyPagingQueueCb(dev->hRTDevice.handle, &dpq);
        dev->pagingQueue   = 0;
        dev->pagingSyncObj = 0;
    }
    DeleteCriticalSection(&dev->lock);
    D12Log("D12 DestroyDevice(vkd3d-proton): done\n");
}

static HRESULT APIENTRY D12CloseAdapter(D3D12DDI_HADAPTER hAdapter) {
    A740D12Adapter *a = (A740D12Adapter *)hAdapter.pDrvPrivate;
    D12Log("D12 CloseAdapter: a=%p\n", (void *)a);
    if (a) free(a);
    return S_OK;
}

static const UINT64 g_SupportedVersions[] = {
    D3D12DDI_SUPPORTED_0098,
    D3D12DDI_SUPPORTED_0041,
};

static HRESULT APIENTRY D12GetSupportedVersions(D3D12DDI_HADAPTER, UINT32 *puEntries, UINT64 *pSupported) {
    if (!puEntries) return E_INVALIDARG;
    const UINT32 cnt = (UINT32)(sizeof(g_SupportedVersions) / sizeof(g_SupportedVersions[0]));
    if (pSupported) {
        UINT32 n = (*puEntries < cnt) ? *puEntries : cnt;
        for (UINT32 i = 0; i < n; i++) pSupported[i] = g_SupportedVersions[i];
    }
    *puEntries = cnt;
    return S_OK;
}

static D3D12DDI_3DPIPELINELEVEL A740PipelineLevel(const A740D12Adapter *a) {
    if (a && a->featureLevelOverride != 0)
        return (D3D12DDI_3DPIPELINELEVEL)a->featureLevelOverride;
    /* Match vkd3d-proton FL 12_1 default (required by GravityMark 1.89, UE5, and
     * modern DX12 titles). Overridable via ADRENO740_D12_FL_OVERRIDE=12_0. */
    return D3D12DDI_3DPIPELINELEVEL_12_1;
}

static DWORD A740ReadFlOverrideEnv(void) {
    char buf[32];
    DWORD n = GetEnvironmentVariableA("ADRENO740_D12_FL_OVERRIDE", buf, (DWORD)sizeof(buf));
    if (n == 0 || n >= sizeof(buf)) return 0;
    if (strcmp(buf, "11_0") == 0 || strcmp(buf, "11.0") == 0) return (DWORD)D3D12DDI_3DPIPELINELEVEL_11_0;
    if (strcmp(buf, "11_1") == 0 || strcmp(buf, "11.1") == 0) return (DWORD)D3D12DDI_3DPIPELINELEVEL_11_1;
    if (strcmp(buf, "12_0") == 0 || strcmp(buf, "12.0") == 0) return (DWORD)D3D12DDI_3DPIPELINELEVEL_12_0;
    if (strcmp(buf, "12_1") == 0 || strcmp(buf, "12.1") == 0) return (DWORD)D3D12DDI_3DPIPELINELEVEL_12_1;
    return 0;
}

template <typename T>
static auto A740SetGpuUploadHeapCap(T *o, int) -> decltype((void)o->L1MemoryFullyCpuAccessible) {
    o->L1MemoryFullyCpuAccessible = TRUE;
}
template <typename T>
static auto A740SetGpuUploadHeapCap(T *o, long) -> decltype((void)o->GPUUploadHeapSupported) {
    o->GPUUploadHeapSupported = TRUE;
}
static inline void A740SetGpuUploadHeapCap(...) {}

template <typename T>
static auto A740SetDynamicDepthBiasCap(T *o, int) -> decltype((void)o->DynamicDepthBiasSupported) {
    o->DynamicDepthBiasSupported = TRUE;
}
static inline void A740SetDynamicDepthBiasCap(...) {}

template <typename T>
static auto A740SetIndepStencilCap(T *o, int) -> decltype((void)o->IndependentFrontAndBackStencilRefMaskSupported) {
    o->IndependentFrontAndBackStencilRefMaskSupported = TRUE;
}
static inline void A740SetIndepStencilCap(...) {}

static HRESULT D12CapsAnswer(const D3D12DDIARG_GETCAPS *pCaps, const void *src, size_t srcSz) {
    size_t n = (pCaps->DataSize < srcSz) ? pCaps->DataSize : srcSz;
    memcpy(pCaps->pData, src, n);
    if (pCaps->DataSize > srcSz)
        memset((uint8_t *)pCaps->pData + srcSz, 0, pCaps->DataSize - srcSz);
    return S_OK;
}

static HRESULT APIENTRY D12GetCaps(D3D12DDI_HADAPTER hAdapter, const D3D12DDIARG_GETCAPS *pCaps) {
    if (!pCaps || !pCaps->pData || pCaps->DataSize == 0) return E_INVALIDARG;
    const A740D12Adapter *a = (const A740D12Adapter *)hAdapter.pDrvPrivate;
    HRESULT hr = E_INVALIDARG;

    switch ((int)pCaps->Type) {
    case D3D12DDICAPS_TYPE_3DPIPELINESUPPORT: {
        /* Feature Level 12_1 (overridable via ADRENO740_D12_FL_OVERRIDE) */
        D3D12DDI_3DPIPELINELEVEL level = A740PipelineLevel(a);
        hr = D12CapsAnswer(pCaps, &level, sizeof(level));
        break;
    }
    case D3D12DDICAPS_TYPE_0081_3DPIPELINESUPPORT1: {
        if (pCaps->DataSize < sizeof(D3D12DDI_3DPIPELINESUPPORT1_DATA_0081)) { hr = E_INVALIDARG; break; }
        D3D12DDI_3DPIPELINESUPPORT1_DATA_0081 *d = (D3D12DDI_3DPIPELINESUPPORT1_DATA_0081 *)pCaps->pData;
        D3D12DDI_3DPIPELINELEVEL level = A740PipelineLevel(a);
        if (d->HighestRuntimeSupportedFeatureLevel < level) level = d->HighestRuntimeSupportedFeatureLevel;
        d->MaximumDriverSupportedFeatureLevel = level;
        hr = S_OK;
        break;
    }
    case D3D12DDICAPS_TYPE_MEMORY_ARCHITECTURE: {
        D3D12DDI_MEMORY_ARCHITECTURE_CAPS_0041 m;
        memset(&m, 0, sizeof(m));
        m.UMA           = TRUE;
        m.IOCoherent    = TRUE;
        m.CacheCoherent = FALSE;
        hr = D12CapsAnswer(pCaps, &m, sizeof(m));
        break;
    }
    case D3D12DDICAPS_TYPE_ARCHITECTURE_INFO: {
        D3D12DDI_ARCHITECTURE_INFO_DATA ai;
        memset(&ai, 0, sizeof(ai));
        ai.TileBasedDeferredRenderer = TRUE;
        hr = D12CapsAnswer(pCaps, &ai, sizeof(ai));
        break;
    }
    case D3D12DDICAPS_TYPE_D3D12_OPTIONS: {
        D3D12DDI_D3D12_OPTIONS_DATA_0089 o;
        memset(&o, 0, sizeof(o));
        o.ResourceBindingTier           = D3D12DDI_RESOURCE_BINDING_TIER_3;
        o.ConservativeRasterizationTier = D3D12DDI_CONSERVATIVE_RASTERIZATION_TIER_2; /* Turnip A7xx HW EXT_conservative_rasterization */
        o.TiledResourcesTier            = D3D12DDI_TILED_RESOURCES_TIER_2;
        o.CrossNodeSharingTier          = D3D12DDI_CROSS_NODE_SHARING_TIER_NOT_SUPPORTED;
        o.VPAndRTArrayIndexFromAnyShaderFeedingRasterizerSupportedWithoutGSEmulation = TRUE;
        o.OutputMergerLogicOp           = TRUE; /* Turnip logicOp = true */
        o.ResourceHeapTier              = D3D12DDI_RESOURCE_HEAP_TIER_2;
        o.DepthBoundsTestSupported      = TRUE;
        o.CopyQueueTimestampQueriesSupported = TRUE; /* Turnip CP_ALWAYS_ON_COUNTER 19.2 MHz */
        o.ViewInstancingTier            = D3D12DDI_VIEW_INSTANCING_TIER_3; /* Turnip KHR_multiview + EXT_shader_viewport_index_layer */
        o.ReservedBufferPlacementSupported = TRUE;
        o.ProgrammableSamplePositionsTier  = D3D12DDI_PROGRAMMABLE_SAMPLE_POSITIONS_TIER_1;
        o.WriteBufferImmediateQueueFlags   = D3D12DDI_COMMAND_QUEUE_FLAG_3D |
                                             D3D12DDI_COMMAND_QUEUE_FLAG_COMPUTE |
                                             D3D12DDI_COMMAND_QUEUE_FLAG_COPY;
        hr = D12CapsAnswer(pCaps, &o, sizeof(o));
        break;
    }
    case D3D12DDICAPS_TYPE_SHADER: {
        D3D12DDI_SHADER_CAPS_0084 sc;
        memset(&sc, 0, sizeof(sc));
        sc.MinPrecision                  = D3D12DDI_SHADER_MIN_PRECISION_16_BIT;
        sc.ShaderSpecifiedStencilRef     = TRUE; /* Turnip EXT_shader_stencil_export = true */
        sc.TypedUAVLoadAdditionalFormats = TRUE; /* Turnip shaderStorageImageReadWithoutFormat = true */
        /* Turnip on Adreno 740 does NOT expose VK_EXT_fragment_shader_interlock; report FALSE
         * honestly at FL 12_0 (and only TRUE if user explicitly overrides FL to 12_1). */
        sc.ROVs                          = (A740PipelineLevel(a) >= D3D12DDI_3DPIPELINELEVEL_12_1) ? TRUE : FALSE;
        sc.WaveOps                       = TRUE;
        sc.WaveLaneCountMin              = 64;
        sc.WaveLaneCountMax              = 128;
        sc.TotalLaneCount                = 1536;
        sc.Native16BitOps                = TRUE; /* Turnip shaderFloat16 + shaderInt16 + KHR_16bit_storage */
        hr = D12CapsAnswer(pCaps, &sc, sizeof(sc));
        break;
    }
    case D3D12DDICAPS_TYPE_0011_SHADER_MODELS: {
        static const D3D12DDI_SHADER_MODEL models[] = {
            D3D12DDI_SHADER_MODEL_5_1_RELEASE_0011,
            D3D12DDI_SHADER_MODEL_6_0_RELEASE_0011,
            D3D12DDI_SHADER_MODEL_6_1_RELEASE_0033,
            D3D12DDI_SHADER_MODEL_6_2_RELEASE_0042,
            D3D12DDI_SHADER_MODEL_6_3_RELEASE_0054,
            D3D12DDI_SHADER_MODEL_6_4_RELEASE_0062,
            D3D12DDI_SHADER_MODEL_6_5_RELEASE_0071,
            D3D12DDI_SHADER_MODEL_6_6_RELEASE_0082,
        };
        if (pCaps->DataSize < sizeof(D3D12DDI_D3D12_SHADER_MODELS_DATA_0011)) { hr = E_INVALIDARG; break; }
        const D3D12DDI_D3D12_SHADER_MODELS_DATA_0011 *sm = (const D3D12DDI_D3D12_SHADER_MODELS_DATA_0011 *)pCaps->pData;
        if (!sm->pNumShaderModelsSupported) { hr = E_INVALIDARG; break; }
        const UINT cnt = (UINT)(sizeof(models) / sizeof(models[0]));
        if (sm->pShaderModelsSupported) {
            UINT n = (*sm->pNumShaderModelsSupported < cnt) ? *sm->pNumShaderModelsSupported : cnt;
            memcpy(sm->pShaderModelsSupported, models, n * sizeof(models[0]));
        }
        *sm->pNumShaderModelsSupported = cnt;
        hr = S_OK;
        break;
    }
    case D3D12DDICAPS_TYPE_GPUVA_CAPS: {
        D3D12DDI_GPUVA_CAPS_0004 gv;
        memset(&gv, 0, sizeof(gv));
        gv.MaxGPUVirtualAddressBitsPerResource = 39;
        hr = D12CapsAnswer(pCaps, &gv, sizeof(gv));
        break;
    }
    case D3D12DDICAPS_TYPE_TEXTURE_LAYOUT:
    case D3D12DDICAPS_TYPE_TEXTURE_LAYOUT1:
    case D3D12DDICAPS_TYPE_0022_TEXTURE_LAYOUT: {
        if (pCaps->pInfo) { hr = E_INVALIDARG; break; }
        D3D12DDI_TEXTURE_LAYOUT_CAPS_0026 tl;
        memset(&tl, 0, sizeof(tl));
        hr = D12CapsAnswer(pCaps, &tl, sizeof(tl));
        break;
    }
    case D3D12DDICAPS_TYPE_TEXTURE_LAYOUT_SETS: {
        const UINT *info = (const UINT *)pCaps->pInfo;
        if (!info || info[0] != D3D12DDI_TL_ROW_MAJOR || info[1] != D3D12DDI_FUNCUNIT_COMBINED) {
            hr = E_UNEXPECTED;
            break;
        }
        D3D12DDI_ROW_MAJOR_LAYOUT_CAPS rm;
        memset(&rm, 0, sizeof(rm));
        for (int i = 0; i < 2; i++) {
            rm.SubCaps[i].MaxElementSize      = 16;
            rm.SubCaps[i].BaseOffsetAlignment = A740_DEFAULT_OFFSET_ALIGN;
            rm.SubCaps[i].PitchAlignment      = A740_DEFAULT_PITCH_ALIGN;
            rm.SubCaps[i].DepthPitchAlignment = A740_DEFAULT_PITCH_ALIGN;
        }
        hr = D12CapsAnswer(pCaps, &rm, sizeof(rm));
        break;
    }
    case D3D12DDICAPS_TYPE_0022_CPU_PAGE_TABLE_FALSE_POSITIVES: {
        D3D12DDI_COMMAND_QUEUE_FLAGS none = D3D12DDI_COMMAND_QUEUE_FLAG_NONE;
        hr = D12CapsAnswer(pCaps, &none, sizeof(none));
        break;
    }
    case D3D12DDICAPS_TYPE_0023_UMD_BASED_COMMAND_QUEUE_PRIORITY: {
        D3D12DDICAPS_UMD_BASED_COMMAND_QUEUE_PRIORITY_DATA_0023 pr;
        memset(&pr, 0, sizeof(pr));
        hr = D12CapsAnswer(pCaps, &pr, sizeof(pr));
        break;
    }
    case D3D12DDICAPS_TYPE_0050_HARDWARE_SCHEDULING_CAPS: {
        D3D12DDICAPS_HARDWARE_SCHEDULING_CAPS_0050 hs;
        memset(&hs, 0, sizeof(hs));
        hr = D12CapsAnswer(pCaps, &hs, sizeof(hs));
        break;
    }
    case D3D12DDICAPS_TYPE_EXECUTECOMMANDLISTS_PARALLELISM: {
        /* vkd3d-proton records Vulkan command buffers independently per D3D12 command list. */
        BOOL yes = TRUE;
        hr = D12CapsAnswer(pCaps, &yes, sizeof(yes));
        break;
    }
    case D3D12DDICAPS_TYPE_0033_ADAPTER_COMPUTE_ONLY:
    case D3D12DDICAPS_TYPE_0073_SUPPORT_BATCHED_MARKERS: {
        BOOL no = FALSE;
        hr = D12CapsAnswer(pCaps, &no, sizeof(no));
        break;
    }
    case D3D12DDICAPS_TYPE_OPTIONS_0090: {
        D3D12DDI_OPTIONS_DATA_0090 o90;
        memset(&o90, 0, sizeof(o90));
        o90.RelaxedFormatCastingSupported = FALSE; /* D12CreateHeapAndResource_0088 rejects castable format lists */
        hr = D12CapsAnswer(pCaps, &o90, sizeof(o90));
        break;
    }
    case D3D12DDICAPS_TYPE_OPTIONS_0091: {
        D3D12DDI_OPTIONS_DATA_0091 o91;
        memset(&o91, 0, sizeof(o91));
        o91.UnrestrictedBufferTextureCopyPitchSupported = TRUE;
        o91.UnrestrictedVertexElementAlignmentSupported = TRUE;
        o91.InvertedViewportHeightFlipsYSupported       = TRUE;
        o91.InvertedViewportDepthFlipsZSupported        = TRUE;
        hr = D12CapsAnswer(pCaps, &o91, sizeof(o91));
        break;
    }
    case D3D12DDICAPS_TYPE_OPTIONS_0093: {
        D3D12DDI_OPTIONS_DATA_0093 o93;
        memset(&o93, 0, sizeof(o93));
        A740SetIndepStencilCap(&o93, 0);
        hr = D12CapsAnswer(pCaps, &o93, sizeof(o93));
        break;
    }
    case D3D12DDICAPS_TYPE_OPTIONS_0098: {
        /* Adreno 740 is UMA (all GPU memory is CPU-accessible) -> enable GPU Upload Heaps
         * and dynamic depth bias (Turnip VK_EXT_extended_dynamic_state / dynamic depth bias). */
        D3D12DDI_OPTIONS_DATA_0098 o98;
        memset(&o98, 0, sizeof(o98));
        A740SetGpuUploadHeapCap(&o98, 0);
        A740SetDynamicDepthBiasCap(&o98, 0);
        hr = D12CapsAnswer(pCaps, &o98, sizeof(o98));
        break;
    }
    case D3D12DDICAPS_TYPE_OPTIONS_0101: {
        D3D12DDI_OPTIONS_DATA_0101 o101;
        memset(&o101, 0, sizeof(o101));
        hr = D12CapsAnswer(pCaps, &o101, sizeof(o101));
        break;
    }
    case D3D12DDICAPS_TYPE_OPTIONS_0109: {
        D3D12DDI_OPTIONS_DATA_0109 o109;
        memset(&o109, 0, sizeof(o109));
        o109.RecreateAtTier = D3D12DDI_RECREATE_AT_TIER_NOT_SUPPORTED;
        hr = D12CapsAnswer(pCaps, &o109, sizeof(o109));
        break;
    }
    case D3D12DDICAPS_TYPE_0030_PROTECTED_RESOURCE_SESSION_SUPPORT:
    case D3D12DDICAPS_TYPE_0074_PROTECTED_RESOURCE_SESSION_TYPE_COUNT:
    case D3D12DDICAPS_TYPE_SAMPLER_FEEDBACK_0073:
    case D3D12DDICAPS_TYPE_0103_WAVE_MMA:
    case D3D12DDICAPS_TYPE_SHADER_MODEL_6_8_OPTIONS_0110: {
        static const UINT zero[8] = {0};
        hr = D12CapsAnswer(pCaps, zero, sizeof(zero));
        break;
    }
    case D3D12DDICAPS_TYPE_OPTIONS1_0103: {
        D3D12DDI_OPTIONS_DATA_0103 o103;
        memset(&o103, 0, sizeof(o103));
        o103.WorkGraphsTier = D3D12DDI_WORK_GRAPHS_TIER_NOT_SUPPORTED;
        hr = D12CapsAnswer(pCaps, &o103, sizeof(o103));
        break;
    }
    case D3D12DDICAPS_TYPE_OPTIONS_0110: {
        D3D12DDI_OPTIONS_DATA_0110 o110;
        memset(&o110, 0, sizeof(o110));
        o110.ExecuteIndirectTier = D3D12DDI_EXECUTE_INDIRECT_TIER_1_0;
        hr = D12CapsAnswer(pCaps, &o110, sizeof(o110));
        break;
    }
    default:
        hr = E_INVALIDARG;
        break;
    }
    D12Log("D12 GetCaps: type=%u sz=%u -> 0x%08lx\n", (unsigned)pCaps->Type, (unsigned)pCaps->DataSize, (unsigned long)hr);
    return hr;
}

static HRESULT APIENTRY D12GetOptionalDdiTables(D3D12DDI_HADAPTER, UINT32 *puEntries, D3D12DDI_TABLE_REQUEST *) {
    if (puEntries) *puEntries = 0;
    return S_OK;
}

static void A740FillCore0040(D3D12DDI_DEVICE_FUNCS_CORE_0040 *f) {
    f->pfnCheckFormatSupport                       = D12CheckFormatSupport;
    f->pfnCheckMultisampleQualityLevels            = D12CheckMultisampleQualityLevels;
    f->pfnGetMipPacking                            = D12GetMipPacking;
    f->pfnCalcPrivateElementLayoutSize             = D12CalcElemLayoutSize_0010;
    f->pfnCreateElementLayout                      = D12CreateElemLayout_0010;
    f->pfnDestroyElementLayout                     = D12DestroyElemLayout;
    f->pfnCalcPrivateBlendStateSize                = D12CalcBlendSize_0010;
    f->pfnCreateBlendState                         = D12CreateBlend_0010;
    f->pfnDestroyBlendState                        = D12DestroyBlend;
    f->pfnCalcPrivateDepthStencilStateSize         = D12CalcDepthStencilSize_0025;
    f->pfnCreateDepthStencilState                  = D12CreateDepthStencil_0025;
    f->pfnDestroyDepthStencilState                 = D12DestroyDepthStencil;
    f->pfnCalcPrivateRasterizerStateSize           = D12CalcRasterizerSize_0010;
    f->pfnCreateRasterizerState                    = D12CreateRasterizer_0010;
    f->pfnDestroyRasterizerState                   = D12DestroyRasterizer;
    f->pfnCalcPrivateShaderSize                    = D12CalcShaderSize_0026;
    f->pfnCreateVertexShader                       = D12CreateVertexShader_0026;
    f->pfnCreatePixelShader                        = D12CreatePixelShader_0026;
    f->pfnCreateGeometryShader                     = D12CreateGeometryShader_0026;
    f->pfnCreateComputeShader                      = D12CreateComputeShader_0026;
    f->pfnCalcPrivateGeometryShaderWithStreamOutput = D12CalcGsSoSize_0026;
    f->pfnCreateGeometryShaderWithStreamOutput     = D12CreateGsSo_0026;
    f->pfnCalcPrivateTessellationShaderSize        = D12CalcShaderSize_0026;
    f->pfnCreateHullShader                         = D12CreateHullShader_0026;
    f->pfnCreateDomainShader                       = D12CreateDomainShader_0026;
    f->pfnDestroyShader                            = D12DestroyShader;
    f->pfnCalcPrivateCommandQueueSize              = D12CalcCmdQueueSize_0023;
    f->pfnCreateCommandQueue                       = D12CreateCmdQueue_0023;
    f->pfnDestroyCommandQueue                      = D12DestroyCmdQueue_0023;
    f->pfnCalcPrivateCommandPoolSize               = D12CalcCmdPoolSize_0040;
    f->pfnCreateCommandPool                        = D12CreateCmdPool_0040;
    f->pfnDestroyCommandPool                       = D12DestroyCmdPool_0040;
    f->pfnResetCommandPool                         = D12ResetCmdPool_0040;
    f->pfnCalcPrivatePipelineStateSize             = D12CalcPsoSize_0033;
    f->pfnCreatePipelineState                      = D12CreatePso_0033;
    f->pfnDestroyPipelineState                     = D12DestroyPso;
    f->pfnCalcPrivateCommandListSize               = D12CalcCmdListSize_0040;
    f->pfnCreateCommandList                        = D12CreateCmdList_0040;
    f->pfnDestroyCommandList                       = D12DestroyCmdList;
    f->pfnCalcPrivateFenceSize                     = D12CalcFenceSize;
    f->pfnCreateFence                              = D12CreateFence;
    f->pfnDestroyFence                             = D12DestroyFence;
    f->pfnCalcPrivateDescriptorHeapSize            = D12CalcDescHeapSize;
    f->pfnCreateDescriptorHeap                     = D12CreateDescHeap;
    f->pfnDestroyDescriptorHeap                    = D12DestroyDescHeap;
    f->pfnGetDescriptorSizeInBytes                 = D12GetDescSize;
    f->pfnGetCPUDescriptorHandleForHeapStart       = D12GetCpuDescStart;
    f->pfnGetGPUDescriptorHandleForHeapStart       = D12GetGpuDescStart;
    f->pfnCreateShaderResourceView                 = D12CreateSrv;
    f->pfnCreateConstantBufferView                 = D12CreateCbv;
    f->pfnCreateSampler                            = D12CreateSampler;
    f->pfnCreateUnorderedAccessView                = D12CreateUav;
    f->pfnCreateRenderTargetView                   = D12CreateRtv;
    f->pfnCreateDepthStencilView                   = D12CreateDsv;
    f->pfnCalcPrivateRootSignatureSize             = D12CalcRootSigSize_0013;
    f->pfnCreateRootSignature                      = D12CreateRootSig_0013;
    f->pfnDestroyRootSignature                     = D12DestroyRootSig;
    f->pfnMapHeap                                  = D12MapHeap;
    f->pfnUnmapHeap                                = D12UnmapHeap;
    f->pfnCalcPrivateHeapAndResourceSizes          = D12CalcHeapResSizes_0030;
    f->pfnCreateHeapAndResource                    = D12CreateHeapAndResource_0030;
    f->pfnDestroyHeapAndResource                   = D12DestroyHeapAndResource;
    f->pfnMakeResident                             = D12MakeResident;
    f->pfnEvict                                    = D12Evict;
    f->pfnCalcPrivateOpenedHeapAndResourceSizes    = D12CalcOpenHeapResSizes;
    f->pfnOpenHeapAndResource                      = D12OpenHeapAndResource;
    f->pfnCopyDescriptors                          = D12CopyDescriptors;
    f->pfnCopyDescriptorsSimple                    = D12CopyDescriptorsSimple;
    f->pfnCalcPrivateQueryHeapSize                 = D12CalcQueryHeapSize;
    f->pfnCreateQueryHeap                          = D12CreateQueryHeap;
    f->pfnDestroyQueryHeap                         = D12DestroyQueryHeap;
    f->pfnCalcPrivateCommandSignatureSize          = D12CalcCmdSigSize;
    f->pfnCreateCommandSignature                   = D12CreateCmdSig;
    f->pfnDestroyCommandSignature                  = D12DestroyCmdSig;
    f->pfnCheckResourceVirtualAddress              = D12CheckResGpuVa;
    f->pfnCheckResourceAllocationInfo              = D12CheckResAllocInfo_0022;
    f->pfnCheckSubresourceInfo                     = D12CheckSubresourceInfo;
    f->pfnCheckExistingResourceAllocationInfo      = D12CheckExistingResAllocInfo_0022;
    f->pfnOfferResources                           = D12OfferResources;
    f->pfnReclaimResources                         = D12ReclaimResources;
    f->pfnGetImplicitPhysicalAdapterMask           = D12GetImplicitPhysAdapterMask;
    f->pfnGetPresentPrivateDriverDataSize          = D12GetPresentPrivDataSize;
    f->pfnQueryNodeMap                             = D12QueryNodeMap;
    f->pfnRetrieveShaderComment                    = D12RetrieveShaderComment;
    f->pfnCheckResourceAllocationHandle            = D12CheckResAllocHandle;
    f->pfnCalcPrivatePipelineLibrarySize           = D12CalcPipelineLibSize_0010;
    f->pfnCreatePipelineLibrary                    = D12CreatePipelineLib_0010;
    f->pfnDestroyPipelineLibrary                   = D12DestroyPipelineLib_0010;
    f->pfnAddPipelineStateToLibrary                = D12AddPsoToLib_0010;
    f->pfnCalcSerializedLibrarySize                = D12CalcSerializedLibSize_0010;
    f->pfnSerializeLibrary                         = D12SerializeLib_0010;
    f->pfnGetDebugAllocationInfo                   = D12GetDebugAllocInfo_0014;
    f->pfnCalcPrivateCommandRecorderSize           = D12CalcCmdRecorderSize_0040;
    f->pfnCreateCommandRecorder                    = D12CreateCmdRecorder_0040;
    f->pfnDestroyCommandRecorder                   = D12DestroyCmdRecorder_0040;
    f->pfnCommandRecorderSetCommandPoolAsTarget    = D12SetCmdPoolTarget_0040;
}

static void A740FillCore0096(D3D12DDI_DEVICE_FUNCS_CORE_0096 *f) {
    f->pfnCheckFormatSupport                       = D12CheckFormatSupport;
    f->pfnCheckMultisampleQualityLevels            = D12CheckMultisampleQualityLevels;
    f->pfnGetMipPacking                            = D12GetMipPacking;
    f->pfnCalcPrivateElementLayoutSize             = D12CalcElemLayoutSize_0010;
    f->pfnCreateElementLayout                      = D12CreateElemLayout_0010;
    f->pfnDestroyElementLayout                     = D12DestroyElemLayout;
    f->pfnCalcPrivateBlendStateSize                = D12CalcBlendSize_0010;
    f->pfnCreateBlendState                         = D12CreateBlend_0010;
    f->pfnDestroyBlendState                        = D12DestroyBlend;
    f->pfnCalcPrivateDepthStencilStateSize         = D12CalcDepthStencilSize_0095;
    f->pfnCreateDepthStencilState                  = D12CreateDepthStencil_0095;
    f->pfnDestroyDepthStencilState                 = D12DestroyDepthStencil;
    f->pfnCalcPrivateRasterizerStateSize           = D12CalcRasterizerSize_0010;
    f->pfnCreateRasterizerState                    = D12CreateRasterizer_0010;
    f->pfnDestroyRasterizerState                   = D12DestroyRasterizer;
    f->pfnCalcPrivateShaderSize                    = D12CalcShaderSize_0026;
    f->pfnCreateVertexShader                       = D12CreateVertexShader_0026;
    f->pfnCreatePixelShader                        = D12CreatePixelShader_0026;
    f->pfnCreateGeometryShader                     = D12CreateGeometryShader_0026;
    f->pfnCreateComputeShader                      = D12CreateComputeShader_0026;
    f->pfnCalcPrivateGeometryShaderWithStreamOutput = D12CalcGsSoSize_0026;
    f->pfnCreateGeometryShaderWithStreamOutput     = D12CreateGsSo_0026;
    f->pfnCalcPrivateTessellationShaderSize        = D12CalcShaderSize_0026;
    f->pfnCreateHullShader                         = D12CreateHullShader_0026;
    f->pfnCreateDomainShader                       = D12CreateDomainShader_0026;
    f->pfnDestroyShader                            = D12DestroyShader;
    f->pfnCalcPrivateCommandQueueSize              = D12CalcCmdQueueSize_0050;
    f->pfnCreateCommandQueue                       = D12CreateCmdQueue_0050;
    f->pfnDestroyCommandQueue                      = D12DestroyCmdQueue_0023;
    f->pfnCalcPrivateCommandPoolSize               = D12CalcCmdPoolSize_0040;
    f->pfnCreateCommandPool                        = D12CreateCmdPool_0040;
    f->pfnDestroyCommandPool                       = D12DestroyCmdPool_0040;
    f->pfnResetCommandPool                         = D12ResetCmdPool_0040;
    f->pfnCalcPrivatePipelineStateSize             = D12CalcPsoSize_0075;
    f->pfnCreatePipelineState                      = D12CreatePso_0075;
    f->pfnDestroyPipelineState                     = D12DestroyPso;
    f->pfnCalcPrivateCommandListSize               = D12CalcCmdListSize_0040;
    f->pfnCreateCommandList                        = D12CreateCmdList_0040;
    f->pfnDestroyCommandList                       = D12DestroyCmdList;
    f->pfnCalcPrivateFenceSize                     = D12CalcFenceSize;
    f->pfnCreateFence                              = D12CreateFence;
    f->pfnDestroyFence                             = D12DestroyFence;
    f->pfnCalcPrivateDescriptorHeapSize            = D12CalcDescHeapSize;
    f->pfnCreateDescriptorHeap                     = D12CreateDescHeap;
    f->pfnDestroyDescriptorHeap                    = D12DestroyDescHeap;
    f->pfnGetDescriptorSizeInBytes                 = D12GetDescSize;
    f->pfnGetCPUDescriptorHandleForHeapStart       = D12GetCpuDescStart;
    f->pfnGetGPUDescriptorHandleForHeapStart       = D12GetGpuDescStart;
    f->pfnCreateShaderResourceView                 = D12CreateSrv;
    f->pfnCreateConstantBufferView                 = D12CreateCbv;
    f->pfnCreateSampler                            = D12CreateSampler_0096;
    f->pfnCreateUnorderedAccessView                = D12CreateUav;
    f->pfnCreateRenderTargetView                   = D12CreateRtv;
    f->pfnCreateDepthStencilView                   = D12CreateDsv;
    f->pfnCalcPrivateRootSignatureSize             = D12CalcRootSigSize_0013;
    f->pfnCreateRootSignature                      = D12CreateRootSig_0013;
    f->pfnDestroyRootSignature                     = D12DestroyRootSig;
    f->pfnMapHeap                                  = D12MapHeap;
    f->pfnUnmapHeap                                = D12UnmapHeap;
    f->pfnCalcPrivateHeapAndResourceSizes          = D12CalcHeapResSizes_0088;
    f->pfnCreateHeapAndResource                    = D12CreateHeapAndResource_0088;
    f->pfnDestroyHeapAndResource                   = D12DestroyHeapAndResource;
    f->pfnMakeResident                             = D12MakeResident;
    f->pfnEvict                                    = D12Evict;
    f->pfnCalcPrivateOpenedHeapAndResourceSizes    = D12CalcOpenHeapResSizes_0043;
    f->pfnOpenHeapAndResource                      = D12OpenHeapAndResource_0043;
    f->pfnCopyDescriptors                          = D12CopyDescriptors;
    f->pfnCopyDescriptorsSimple                    = D12CopyDescriptorsSimple;
    f->pfnCalcPrivateQueryHeapSize                 = D12CalcQueryHeapSize;
    f->pfnCreateQueryHeap                          = D12CreateQueryHeap;
    f->pfnDestroyQueryHeap                         = D12DestroyQueryHeap;
    f->pfnCalcPrivateCommandSignatureSize          = D12CalcCmdSigSize;
    f->pfnCreateCommandSignature                   = D12CreateCmdSig;
    f->pfnDestroyCommandSignature                  = D12DestroyCmdSig;
    f->pfnCheckResourceVirtualAddress              = D12CheckResGpuVa;
    f->pfnCheckResourceAllocationInfo              = D12CheckResAllocInfo_0088;
    f->pfnCheckSubresourceInfo                     = D12CheckSubresourceInfo;
    f->pfnCheckExistingResourceAllocationInfo      = D12CheckExistingResAllocInfo_0022;
    f->pfnOfferResources                           = D12OfferResources;
    f->pfnReclaimResources                         = D12ReclaimResources;
    f->pfnGetImplicitPhysicalAdapterMask           = D12GetImplicitPhysAdapterMask;
    f->pfnGetPresentPrivateDriverDataSize          = D12GetPresentPrivDataSize;
    f->pfnQueryNodeMap                             = D12QueryNodeMap;
    f->pfnRetrieveShaderComment                    = D12RetrieveShaderComment;
    f->pfnCheckResourceAllocationHandle            = D12CheckResAllocHandle;
    f->pfnCalcPrivatePipelineLibrarySize           = D12CalcPipelineLibSize_0010;
    f->pfnCreatePipelineLibrary                    = D12CreatePipelineLib_0010;
    f->pfnDestroyPipelineLibrary                   = D12DestroyPipelineLib_0010;
    f->pfnAddPipelineStateToLibrary                = D12AddPsoToLib_0010;
    f->pfnCalcSerializedLibrarySize                = D12CalcSerializedLibSize_0010;
    f->pfnSerializeLibrary                         = D12SerializeLib_0010;
    f->pfnGetDebugAllocationInfo                   = D12GetDebugAllocInfo_0014;
    f->pfnCalcPrivateCommandRecorderSize           = D12CalcCmdRecorderSize_0040;
    f->pfnCreateCommandRecorder                    = D12CreateCmdRecorder_0040;
    f->pfnDestroyCommandRecorder                   = D12DestroyCmdRecorder_0040;
    f->pfnCommandRecorderSetCommandPoolAsTarget    = D12SetCmdPoolTarget_0040;
    f->pfnSetBackgroundProcessingMode              = D12SetBackgroundProcessingMode_0062;
    f->pfnEnumerateMetaCommands                    = D12EnumerateMetaCommands;
    f->pfnEnumerateMetaCommandParameters           = D12EnumerateMetaCommandParameters;
}

static void A740FillCmdList0040(D3D12DDI_COMMAND_LIST_FUNCS_3D_0040 *c) {
    c->pfnCloseCommandList                   = D12CloseCommandList;
    c->pfnResetCommandList                   = D12ResetCmdList_0040;
    c->pfnDrawInstanced                      = D12DrawInstanced;
    c->pfnDrawIndexedInstanced               = D12DrawIndexedInstanced;
    c->pfnDispatch                           = D12Dispatch;
    c->pfnClearUnorderedAccessViewUint       = D12ClearUavUint;
    c->pfnClearUnorderedAccessViewFloat      = D12ClearUavFloat;
    c->pfnClearRenderTargetView              = D12ClearRenderTargetView;
    c->pfnClearDepthStencilView              = D12ClearDepthStencilView;
    c->pfnDiscardResource                    = D12DiscardResource;
    c->pfnCopyTextureRegion                  = D12CopyTextureRegion;
    c->pfnResourceCopy                       = D12ResourceCopy;
    c->pfnCopyTiles                          = D12CopyTiles;
    c->pfnCopyBufferRegion                   = D12CopyBufferRegion;
    c->pfnResourceResolveSubresource         = D12ResolveSubresource;
    c->pfnExecuteBundle                      = D12ExecuteBundle;
    c->pfnExecuteIndirect                    = D12ExecuteIndirect;
    c->pfnResourceBarrier                    = D12ResourceBarrier_0022;
    c->pfnBlt                                = D12ClBlt;
    c->pfnPresent                            = D12ClPresent_0028;
    c->pfnBeginQuery                         = D12BeginQuery;
    c->pfnEndQuery                           = D12EndQuery;
    c->pfnResolveQueryData                   = D12ResolveQueryData;
    c->pfnSetPredication                     = D12SetPredication;
    c->pfnIaSetTopology                      = D12IaSetTopology;
    c->pfnRsSetViewports                     = D12RsSetViewports;
    c->pfnRsSetScissorRects                  = D12RsSetScissorRects;
    c->pfnOmSetBlendFactor                   = D12OmSetBlendFactor;
    c->pfnOmSetStencilRef                    = D12OmSetStencilRef;
    c->pfnSetPipelineState                   = D12SetPipelineState;
    c->pfnSetDescriptorHeaps                 = D12SetDescriptorHeaps;
    c->pfnSetComputeRootSignature            = D12SetCmpRootSig;
    c->pfnSetGraphicsRootSignature           = D12SetGfxRootSig;
    c->pfnSetComputeRootDescriptorTable      = D12SetCmpRootDescTable;
    c->pfnSetGraphicsRootDescriptorTable     = D12SetGfxRootDescTable;
    c->pfnSetComputeRoot32BitConstant        = D12SetCmpRoot32BitConst;
    c->pfnSetGraphicsRoot32BitConstant       = D12SetGfxRoot32BitConst;
    c->pfnSetComputeRoot32BitConstants       = D12SetCmpRoot32BitConsts;
    c->pfnSetGraphicsRoot32BitConstants      = D12SetGfxRoot32BitConsts;
    c->pfnSetComputeRootConstantBufferView   = D12SetCmpRootCbv;
    c->pfnSetGraphicsRootConstantBufferView  = D12SetGfxRootCbv;
    c->pfnSetComputeRootShaderResourceView   = D12SetCmpRootSrv;
    c->pfnSetGraphicsRootShaderResourceView  = D12SetGfxRootSrv;
    c->pfnSetComputeRootUnorderedAccessView  = D12SetCmpRootUav;
    c->pfnSetGraphicsRootUnorderedAccessView = D12SetGfxRootUav;
    c->pfnIASetIndexBuffer                   = D12IaSetIndexBuffer;
    c->pfnIASetVertexBuffers                 = D12IaSetVertexBuffers;
    c->pfnSOSetTargets                       = D12SoSetTargets;
    c->pfnOMSetRenderTargets                 = D12OmSetRenderTargets;
    c->pfnSetMarker                          = D12SetMarker;
    c->pfnClearRootArguments                 = D12ClearRootArguments;
    c->pfnAtomicCopyBufferRegion             = D12CopyBufferRegion;
    c->pfnOMSetDepthBounds                   = D12OmSetDepthBounds_0025;
    c->pfnSetSamplePositions                 = D12SetSamplePositions_0027;
    c->pfnResourceResolveSubresourceRegion   = D12ResolveSubresourceRegion_0027;
    c->pfnSetProtectedResourceSession        = D12SetProtectedResSession_0030;
    c->pfnWriteBufferImmediate               = D12WriteBufferImmediate_0032;
    c->pfnSetViewInstanceMask                = D12SetViewInstanceMask_0033;
}

static void A740FillCmdList0095(D3D12DDI_COMMAND_LIST_FUNCS_3D_0095 *c) {
    c->pfnCloseCommandList                   = D12CloseCommandList;
    c->pfnResetCommandList                   = D12ResetCmdList_0040;
    c->pfnDrawInstanced                      = D12DrawInstanced;
    c->pfnDrawIndexedInstanced               = D12DrawIndexedInstanced;
    c->pfnDispatch                           = D12Dispatch;
    c->pfnClearUnorderedAccessViewUint       = D12ClearUavUint;
    c->pfnClearUnorderedAccessViewFloat      = D12ClearUavFloat;
    c->pfnClearRenderTargetView              = D12ClearRenderTargetView;
    c->pfnClearDepthStencilView              = D12ClearDepthStencilView;
    c->pfnDiscardResource                    = D12DiscardResource;
    c->pfnCopyTextureRegion                  = D12CopyTextureRegion;
    c->pfnResourceCopy                       = D12ResourceCopy;
    c->pfnCopyTiles                          = D12CopyTiles;
    c->pfnCopyBufferRegion                   = D12CopyBufferRegion;
    c->pfnResourceResolveSubresource         = D12ResolveSubresource;
    c->pfnExecuteBundle                      = D12ExecuteBundle;
    c->pfnExecuteIndirect                    = D12ExecuteIndirect;
    c->pfnResourceBarrier                    = D12ResourceBarrier_0022;
    c->pfnBlt                                = D12ClBlt;
    c->pfnPresent                            = D12ClPresent_0051;
    c->pfnBeginQuery                         = D12BeginQuery;
    c->pfnEndQuery                           = D12EndQuery;
    c->pfnResolveQueryData                   = D12ResolveQueryData;
    c->pfnSetPredication                     = D12SetPredication;
    c->pfnIaSetTopology                      = D12IaSetTopology;
    c->pfnRsSetViewports                     = D12RsSetViewports;
    c->pfnRsSetScissorRects                  = D12RsSetScissorRects;
    c->pfnOmSetBlendFactor                   = D12OmSetBlendFactor;
    c->pfnOmSetStencilRef                    = D12OmSetStencilRef;
    c->pfnOmSetFrontAndBackStencilRef        = D12OmSetFrontAndBackStencilRef;
    c->pfnSetPipelineState                   = D12SetPipelineState;
    c->pfnSetDescriptorHeaps                 = D12SetDescriptorHeaps;
    c->pfnSetComputeRootSignature            = D12SetCmpRootSig;
    c->pfnSetGraphicsRootSignature           = D12SetGfxRootSig;
    c->pfnSetComputeRootDescriptorTable      = D12SetCmpRootDescTable;
    c->pfnSetGraphicsRootDescriptorTable     = D12SetGfxRootDescTable;
    c->pfnSetComputeRoot32BitConstant        = D12SetCmpRoot32BitConst;
    c->pfnSetGraphicsRoot32BitConstant       = D12SetGfxRoot32BitConst;
    c->pfnSetComputeRoot32BitConstants       = D12SetCmpRoot32BitConsts;
    c->pfnSetGraphicsRoot32BitConstants      = D12SetGfxRoot32BitConsts;
    c->pfnSetComputeRootConstantBufferView   = D12SetCmpRootCbv;
    c->pfnSetGraphicsRootConstantBufferView  = D12SetGfxRootCbv;
    c->pfnSetComputeRootShaderResourceView   = D12SetCmpRootSrv;
    c->pfnSetGraphicsRootShaderResourceView  = D12SetGfxRootSrv;
    c->pfnSetComputeRootUnorderedAccessView  = D12SetCmpRootUav;
    c->pfnSetGraphicsRootUnorderedAccessView = D12SetGfxRootUav;
    c->pfnIASetIndexBuffer                   = D12IaSetIndexBuffer;
    c->pfnIASetVertexBuffers                 = D12IaSetVertexBuffers;
    c->pfnSOSetTargets                       = D12SoSetTargets;
    c->pfnOMSetRenderTargets                 = D12OmSetRenderTargets;
    c->pfnSetMarker                          = D12SetMarker;
    c->pfnClearRootArguments                 = D12ClearRootArguments;
    c->pfnAtomicCopyBufferRegion             = D12CopyBufferRegion;
    c->pfnOMSetDepthBounds                   = D12OmSetDepthBounds_0025;
    c->pfnSetSamplePositions                 = D12SetSamplePositions_0027;
    c->pfnResourceResolveSubresourceRegion   = D12ResolveSubresourceRegion_0027;
    c->pfnSetProtectedResourceSession        = D12SetProtectedResSession_0030;
    c->pfnWriteBufferImmediate               = D12WriteBufferImmediate_0032;
    c->pfnSetViewInstanceMask                = D12SetViewInstanceMask_0033;
}

static HRESULT APIENTRY D12FillDdiTable(
    D3D12DDI_HADAPTER hAdapter, D3D12DDI_TABLE_TYPE Type, VOID *pTable, SIZE_T TableSize, UINT Index, D3D12DDI_HRTTABLE hRTTable)
{
    A740D12Adapter *a = (A740D12Adapter *)hAdapter.pDrvPrivate;
    if (!pTable || TableSize == 0) return E_INVALIDARG;
    memset(pTable, 0, TableSize);

    switch (Type) {
    case D3D12DDI_TABLE_TYPE_DEVICE_CORE: {
        if (TableSize == sizeof(D3D12DDI_DEVICE_FUNCS_CORE_0096)) {
            A740FillCore0096((D3D12DDI_DEVICE_FUNCS_CORE_0096 *)pTable);
            return S_OK;
        }
        if (TableSize == sizeof(D3D12DDI_DEVICE_FUNCS_CORE_0040)) {
            A740FillCore0040((D3D12DDI_DEVICE_FUNCS_CORE_0040 *)pTable);
            return S_OK;
        }
        return E_INVALIDARG;
    }

    case D3D12DDI_TABLE_TYPE_COMMAND_LIST_3D: {
        if (TableSize == sizeof(D3D12DDI_COMMAND_LIST_FUNCS_3D_0095)) {
            A740FillCmdList0095((D3D12DDI_COMMAND_LIST_FUNCS_3D_0095 *)pTable);
            if (a && Index < 4U) a->clTables[Index] = hRTTable;
            return S_OK;
        }
        if (TableSize == sizeof(D3D12DDI_COMMAND_LIST_FUNCS_3D_0040)) {
            A740FillCmdList0040((D3D12DDI_COMMAND_LIST_FUNCS_3D_0040 *)pTable);
            if (a && Index < 4U) a->clTables[Index] = hRTTable;
            return S_OK;
        }
        return E_INVALIDARG;
    }

    case D3D12DDI_TABLE_TYPE_COMMAND_QUEUE_3D: {
        if (TableSize < sizeof(D3D12DDI_COMMAND_QUEUE_FUNCS_CORE_0001)) return E_INVALIDARG;
        D3D12DDI_COMMAND_QUEUE_FUNCS_CORE_0001 *q = (D3D12DDI_COMMAND_QUEUE_FUNCS_CORE_0001 *)pTable;
        q->pfnExecuteCommandLists = D12ExecuteCommandLists;
        q->pfnUpdateTileMappings  = D12UpdateTileMappings;
        q->pfnCopyTileMappings    = D12CopyTileMappings;
        q->pfnSignalFence         = D12SignalFence;
        q->pfnWaitForFence        = D12WaitForFence;
        return S_OK;
    }

    case D3D12DDI_TABLE_TYPE_0020_EXTENDED_FEATURES: {
        D3D12DDI_EXTENDED_FEATURES_FUNCS_0021 ef;
        memset(&ef, 0, sizeof(ef));
        ef.pfnGetSupportedExtendedFeatures        = D12GetSupportedExtFeatures;
        ef.pfnGetSupportedExtendedFeatureVersions = D12GetSupportedExtFeatureVersions;
        ef.pfnEnableExtendedFeature               = D12EnableExtFeature;
        ef.pfnSetExtendedFeatureCallbacks         = D12SetExtFeatureCallbacks;
        memcpy(pTable, &ef, (TableSize < sizeof(ef)) ? TableSize : sizeof(ef));
        return S_OK;
    }

    case D3D12DDI_TABLE_TYPE_0096_EXTENDED_FEATURES: {
        if (TableSize != sizeof(D3D12DDI_EXTENDED_FEATURES_FUNCS_0096)) return E_INVALIDARG;
        D3D12DDI_EXTENDED_FEATURES_FUNCS_0096 *ef = (D3D12DDI_EXTENDED_FEATURES_FUNCS_0096 *)pTable;
        ef->pfnGetSupportedExtendedFeatures        = D12GetSupportedExtFeatures_0096;
        ef->pfnGetSupportedExtendedFeatureVersions = D12GetSupportedExtFeatureVersions;
        ef->pfnEnableExtendedFeature               = D12EnableExtFeature;
        ef->pfnSetExtendedFeatureCallbacks         = D12SetExtFeatureCallbacks;
        return S_OK;
    }

    case D3D12DDI_TABLE_TYPE_DXGI: {
        DXGI_DDI_BASE_FUNCTIONS *b = (DXGI_DDI_BASE_FUNCTIONS *)pTable;
        if (TableSize >= sizeof(DXGI_DDI_BASE_FUNCTIONS)) {
            b->pfnPresent                 = D12DxgiPresent;
            b->pfnGetGammaCaps            = D12DxgiGetGammaCaps;
            b->pfnSetDisplayMode          = D12DxgiSetDisplayMode;
            b->pfnSetResourcePriority     = D12DxgiSetResPrio;
            b->pfnQueryResourceResidency  = D12DxgiQueryResidency;
            b->pfnRotateResourceIdentities = D12DxgiRotate;
            b->pfnBlt                     = D12DxgiBlt;
        }
        if (TableSize >= sizeof(DXGI1_1_DDI_BASE_FUNCTIONS)) {
            ((DXGI1_1_DDI_BASE_FUNCTIONS *)pTable)->pfnResolveSharedResource = D12DxgiResolveShared;
        }
        if (TableSize >= sizeof(DXGI1_2_DDI_BASE_FUNCTIONS)) {
            DXGI1_2_DDI_BASE_FUNCTIONS *b2 = (DXGI1_2_DDI_BASE_FUNCTIONS *)pTable;
            b2->pfnBlt1                    = D12DxgiBlt1;
            b2->pfnOfferResources          = D12DxgiOffer;
            b2->pfnReclaimResources        = D12DxgiReclaim;
            b2->pfnGetMultiplaneOverlayCaps = D12DxgiGetMpoCaps;
            b2->pfnPresentMultiplaneOverlay = D12DxgiPresentMpo;
        }
        if (TableSize >= sizeof(DXGI1_3_DDI_BASE_FUNCTIONS)) {
            DXGI1_3_DDI_BASE_FUNCTIONS *b3 = (DXGI1_3_DDI_BASE_FUNCTIONS *)pTable;
            b3->pfnGetMultiplaneOverlayGroupCaps = D12DxgiGetMpoGroupCaps;
            b3->pfnPresent1                      = D12DxgiPresent1;
            b3->pfnCheckPresentDurationSupport   = D12DxgiCheckPresentDur;
        }
        if (TableSize >= sizeof(DXGI1_4_DDI_BASE_FUNCTIONS)) {
            DXGI1_4_DDI_BASE_FUNCTIONS *b4 = (DXGI1_4_DDI_BASE_FUNCTIONS *)pTable;
            b4->pfnTrimResidencySet                    = D12DxgiTrimResidency;
            b4->pfnCheckMultiplaneOverlayColorSpaceSupport = D12DxgiCheckMpoColor;
            b4->pfnPresentMultiplaneOverlay1           = D12DxgiPresentMpo1;
        }
        return S_OK;
    }

    default:
        return E_INVALIDARG;
    }
}

static void D12GetProcessExeA(char *out, size_t outCap) {
    char path[MAX_PATH];
    DWORD n = GetModuleFileNameA(NULL, path, (DWORD)sizeof(path));
    if (n == 0 || n >= sizeof(path)) {
        snprintf(out, outCap, "unknown");
        return;
    }
    const char *base = strrchr(path, '\\');
    snprintf(out, outCap, "%s", base ? base + 1 : path);
}

static bool D12IsDwmProcess(void) {
    WCHAR path[MAX_PATH];
    DWORD n = GetModuleFileNameW(NULL, path, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) return false;
    const WCHAR *base = wcsrchr(path, L'\\');
    return _wcsicmp(base ? base + 1 : path, L"dwm.exe") == 0;
}

static void D12PinSelfModuleOnce(void) {
    static volatile LONG s_Pinned = 0;
    if (InterlockedCompareExchange(&s_Pinned, 1, 0) == 0) {
        HMODULE selfMod = NULL;
        /* Pin adreno740_d3d12umd.dll (which statically embeds libvkd3d-proton.a + winpthreads)
         * so d3d12core.dll never unloads it mid-process after D12CloseAdapter (fixes Explorer.EXE
         * 0xC0000005 crash in ntdll!LdrUnloadDll during short-lived D3D12 probe teardown). */
        (void)GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                                 GET_MODULE_HANDLE_EX_FLAG_PIN,
                                 (LPCSTR)&D12PinSelfModuleOnce, &selfMod);
    }
}

extern "C" __declspec(dllexport) HRESULT APIENTRY OpenAdapter12(D3D12DDIARG_OPENADAPTER *pOpen) {
    if (!pOpen || !pOpen->pAdapterFuncs) return E_INVALIDARG;
    /* Keep dwm.exe on our rock-solid 120 FPS D3D11/MPO3 path; all apps get global vkd3d-proton D3D12 */
    if (D12IsDwmProcess()) {
        D12Log("D12 OpenAdapter12: skipping dwm.exe (stays on D3D11/MPO3)\n");
        return (HRESULT)0x887A0004L;
    }
    D12PinSelfModuleOnce();
    char exeName[64];
    D12GetProcessExeA(exeName, sizeof(exeName));

    A740D12Adapter *a = (A740D12Adapter *)calloc(1, sizeof(A740D12Adapter));
    if (!a) return E_OUTOFMEMORY;
    a->hRTAdapter = pOpen->hRTAdapter;
    if (pOpen->pAdapterCallbacks) {
        a->adapterCallbacks    = *pOpen->pAdapterCallbacks;
        a->hasAdapterCallbacks = true;
    }
    a->featureLevelOverride = A740ReadFlOverrideEnv();
    a->chipId    = 0x43050A01U;
    a->gmemBytes = 3U * 1024U * 1024U;
    a->maxFreqHz = 680000000ULL;
    a->vaStart   = 0x0000000010000000ULL;
    a->vaSize    = 0x0000007F00000000ULL;

    pOpen->hAdapter.pDrvPrivate                    = a;
    pOpen->pAdapterFuncs->pfnCalcPrivateDeviceSize = D12CalcPrivateDeviceSize;
    pOpen->pAdapterFuncs->pfnCreateDevice          = D12CreateDevice;
    pOpen->pAdapterFuncs->pfnCloseAdapter          = D12CloseAdapter;
    pOpen->pAdapterFuncs->pfnGetSupportedVersions  = D12GetSupportedVersions;
    pOpen->pAdapterFuncs->pfnGetCaps               = D12GetCaps;
    pOpen->pAdapterFuncs->pfnGetOptionalDDITables  = D12GetOptionalDdiTables;
    pOpen->pAdapterFuncs->pfnFillDDITable          = D12FillDdiTable;
    pOpen->pAdapterFuncs->pfnDestroyDevice         = D12DestroyDevice;
    D12Log("D12 OpenAdapter12(vkd3d-proton): exe=%s Adreno 740 (0x%08x) DDI 0098/0041 diag1 flOv=0x%lx ready\n",
           exeName, a->chipId, (unsigned long)a->featureLevelOverride);
    return S_OK;
}

BOOL WINAPI DllMain(HINSTANCE hInst, DWORD reason, LPVOID reserved) {
    (void)hInst; (void)reason; (void)reserved;
    return TRUE;
}
