#if defined(__arm64ec__) || defined(_M_ARM64EC)
#define PIPA_ICD "vulkan_freedreno_x64.dll"
#else
#define PIPA_ICD "vulkan_a650_a64.dll"
#endif
/*
 * a740_d12_vk.cpp - Real Hardware D3D12 Backend over dxil-spirv + Turnip Vulkan 1.3
 *
 * Implements full Direct3D 12 graphics & compute execution on Qualcomm Adreno 740
 * (SM8550) by translating D3D12 DXBC (SM 4/5/5.1) & DXIL (SM 6.0-6.7) shaders to
 * Vulkan 1.3 SPIR-V via Valve's `dxil-spirv` and executing directly on our native
 * Mesa Turnip Vulkan 1.3 ICD (`vulkan_freedreno.dll`).
 */
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#define D3D12DDI_MINOR_HEADER_VERSION 2
#define NTDDI_VERSION 0x0A00000C
#define _WIN32_WINNT  0x0A00
#define WINVER        0x0A00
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
#include <algorithm>
#include <new>
#include <string>
#include <unordered_map>
#include <vector>

#include "a740_d12_vk.h"
#include "dxil_spirv_c.h"

/* ============================================================================
 * Vulkan 1.3 Dynamic Dispatch Table (loaded from vulkan_freedreno.dll)
 * ============================================================================ */

struct A740VkFuncs {
    PFN_vkGetInstanceProcAddr               getInstProc;
    PFN_vkCreateInstance                    createInstance;
    PFN_vkDestroyInstance                   destroyInstance;
    PFN_vkEnumeratePhysicalDevices          enumPhysDevs;
    PFN_vkGetPhysicalDeviceProperties       getPhysProps;
    PFN_vkGetPhysicalDeviceFeatures         getPhysFeats;
    PFN_vkGetPhysicalDeviceFeatures2        getPhysFeats2;
    PFN_vkGetPhysicalDeviceMemoryProperties getPhysMemProps;
    PFN_vkGetPhysicalDeviceQueueFamilyProperties getQueueFamProps;
    PFN_vkCreateDevice                      createDevice;
    PFN_vkDestroyDevice                     destroyDevice;
    PFN_vkGetDeviceProcAddr                 getDevProc;
    PFN_vkGetDeviceQueue                    getDeviceQueue;
    PFN_vkDeviceWaitIdle                    deviceWaitIdle;
    PFN_vkQueueSubmit                       queueSubmit;
    PFN_vkQueueWaitIdle                     queueWaitIdle;

    PFN_vkAllocateMemory                    allocMem;
    PFN_vkFreeMemory                        freeMem;
    PFN_vkMapMemory                         mapMem;
    PFN_vkUnmapMemory                       unmapMem;
    PFN_vkCreateBuffer                      createBuffer;
    PFN_vkDestroyBuffer                     destroyBuffer;
    PFN_vkGetBufferMemoryRequirements       getBufMemReqs;
    PFN_vkBindBufferMemory                  bindBufMem;
    PFN_vkGetBufferDeviceAddress            getBufDevAddr;
    PFN_vkCreateBufferView                  createBufView;
    PFN_vkDestroyBufferView                 destroyBufView;

    PFN_vkCreateImage                       createImage;
    PFN_vkDestroyImage                      destroyImage;
    PFN_vkGetImageMemoryRequirements        getImgMemReqs;
    PFN_vkBindImageMemory                   bindImgMem;
    PFN_vkCreateImageView                   createImgView;
    PFN_vkDestroyImageView                  destroyImgView;
    PFN_vkCreateSampler                     createSampler;
    PFN_vkDestroySampler                    destroySampler;

    PFN_vkCreateShaderModule                createShaderMod;
    PFN_vkDestroyShaderModule               destroyShaderMod;
    PFN_vkCreateDescriptorSetLayout         createDescSetLayout;
    PFN_vkDestroyDescriptorSetLayout        destroyDescSetLayout;
    PFN_vkCreatePipelineLayout              createPipeLayout;
    PFN_vkDestroyPipelineLayout             destroyPipeLayout;
    PFN_vkCreateGraphicsPipelines           createGfxPipes;
    PFN_vkCreateComputePipelines            createCompPipes;
    PFN_vkDestroyPipeline                   destroyPipe;

    PFN_vkCreateDescriptorPool              createDescPool;
    PFN_vkDestroyDescriptorPool             destroyDescPool;
    PFN_vkResetDescriptorPool               resetDescPool;
    PFN_vkAllocateDescriptorSets            allocDescSets;
    PFN_vkUpdateDescriptorSets              updateDescSets;

    PFN_vkCreateCommandPool                 createCmdPool;
    PFN_vkDestroyCommandPool                destroyCmdPool;
    PFN_vkResetCommandPool                  resetCmdPool;
    PFN_vkAllocateCommandBuffers            allocCmdBufs;
    PFN_vkFreeCommandBuffers                freeCmdBufs;
    PFN_vkBeginCommandBuffer                beginCmdBuf;
    PFN_vkEndCommandBuffer                  endCmdBuf;
    PFN_vkResetCommandBuffer                resetCmdBuf;

    PFN_vkCreateSemaphore                   createSem;
    PFN_vkDestroySemaphore                  destroySem;
    PFN_vkGetSemaphoreCounterValue          getSemCounter;
    PFN_vkSignalSemaphore                   signalSem;
    PFN_vkWaitSemaphores                    waitSems;

    PFN_vkCreateFence                       createFence;
    PFN_vkDestroyFence                      destroyFence;
    PFN_vkResetFences                       resetFences;
    PFN_vkWaitForFences                     waitFences;

    PFN_vkCreateQueryPool                   createQueryPool;
    PFN_vkDestroyQueryPool                  destroyQueryPool;

    PFN_vkCmdBindPipeline                   cmdBindPipe;
    PFN_vkCmdBindDescriptorSets             cmdBindDescSets;
    PFN_vkCmdPushConstants                  cmdPushConsts;
    PFN_vkCmdSetViewport                    cmdSetViewport;
    PFN_vkCmdSetScissor                     cmdSetScissor;
    PFN_vkCmdSetBlendConstants              cmdSetBlendConsts;
    PFN_vkCmdSetStencilReference            cmdSetStencilRef;
    PFN_vkCmdSetDepthBounds                 cmdSetDepthBounds;
    PFN_vkCmdSetPrimitiveTopology           cmdSetPrimTopo;
    PFN_vkCmdBindIndexBuffer                cmdBindIdxBuf;
    PFN_vkCmdBindVertexBuffers              cmdBindVtxBufs;
    PFN_vkCmdBeginRendering                 cmdBeginRendering;
    PFN_vkCmdEndRendering                   cmdEndRendering;
    PFN_vkCmdDraw                           cmdDraw;
    PFN_vkCmdDrawIndexed                    cmdDrawIndexed;
    PFN_vkCmdDrawIndirect                   cmdDrawIndirect;
    PFN_vkCmdDrawIndexedIndirect            cmdDrawIdxIndirect;
    PFN_vkCmdDispatch                       cmdDispatch;
    PFN_vkCmdDispatchIndirect               cmdDispatchIndirect;
    PFN_vkCmdCopyBuffer                     cmdCopyBuf;
    PFN_vkCmdCopyImage                      cmdCopyImg;
    PFN_vkCmdCopyBufferToImage              cmdCopyBufToImg;
    PFN_vkCmdCopyImageToBuffer              cmdCopyImgToBuf;
    PFN_vkCmdResolveImage                   cmdResolveImg;
    PFN_vkCmdClearColorImage                cmdClearColorImg;
    PFN_vkCmdClearDepthStencilImage         cmdClearDsImg;
    PFN_vkCmdClearAttachments               cmdClearAttachments;
    PFN_vkCmdPipelineBarrier                cmdPipelineBarrier;
    PFN_vkCmdFillBuffer                     cmdFillBuf;
    PFN_vkCmdBeginQuery                     cmdBeginQuery;
    PFN_vkCmdEndQuery                       cmdEndQuery;
    PFN_vkCmdResetQueryPool                 cmdResetQueryPool;
    PFN_vkCmdCopyQueryPoolResults           cmdCopyQueryResults;
    PFN_vkCmdWriteTimestamp                 cmdWriteTimestamp;
    PFN_vkEnumerateDeviceExtensionProperties enumDevExts;
    PFN_vkCmdBeginConditionalRenderingEXT   cmdBeginCondRender;
    PFN_vkCmdEndConditionalRenderingEXT     cmdEndCondRender;
    PFN_vkCmdBindTransformFeedbackBuffersEXT cmdBindXfbBufs;
    PFN_vkCmdBeginTransformFeedbackEXT      cmdBeginXfb;
    PFN_vkCmdEndTransformFeedbackEXT        cmdEndXfb;
    PFN_vkCmdSetSampleLocationsEXT          cmdSetSampleLocs;
};

struct A740VkDescHeapReg {
    uint64_t gpuBase;
    void    *cpuBase;
    uint32_t count;
    uint32_t stride;
};

struct A740VkHeap {
    VkDeviceMemory mem;
    VkBuffer       buf;
    uint64_t       size;
    uint64_t       gpuVa;
    void          *cpuVa;
    int            isPrimary;
};

struct A740VkTileBinding {
    A740VkHeap *heap;
    uint32_t    tileOffset; /* 64 KiB tile index in heap */
};

struct A740VkResource {
    A740VkHeap     *heap;
    uint64_t        heapOffset;
    D3D12DDI_RESOURCE_TYPE type;
    DXGI_FORMAT     format;
    VkFormat        vkFormat;
    uint64_t        width;
    uint32_t        height;
    uint32_t        depthOrArray;
    uint32_t        mipLevels;
    uint32_t        sampleCount;
    uint32_t        rowPitch;
    VkBuffer        buf;        /* non-null for buffers (aliasing heap->buf) */
    VkImage         image;      /* non-null for textures */
    VkDeviceMemory  ownMem;     /* dedicated VkDeviceMemory for optimal images */
    VkImageLayout   layout;
    VkImageAspectFlags aspect;
    /* Primary/scanout zero-copy (or fallback staging) support */
    void           *primaryCpuVa;
    uint32_t        primaryPitch;
    int             zeroCopyScanout; /* 1 = readbackBuf aliases WDDM primary heap->buf (zero CPU memcpy!) */
    VkBuffer        readbackBuf;
    VkDeviceMemory  readbackMem;
    void           *readbackCpu;
    uint64_t        readbackSize;
    std::vector<VkImageView> ownedViews;
    std::vector<VkBufferView> ownedBufViews;
    std::unordered_map<uint64_t, A740VkTileBinding> tileMap;
};

struct A740VkDescRangeMap {
    D3D12DDI_DESCRIPTOR_RANGE_TYPE type;
    uint32_t baseReg;
    uint32_t regSpace;
    uint32_t numDescs;          /* original D3D12 count (UINT_MAX = unbounded) */
    uint32_t vkDescCount;       /* capped <= 4096 */
    uint32_t offsetInTable;     /* descriptor index offset from table base */
    uint32_t setIdx;
    uint32_t bindingBase;       /* for SRV/UAV: +0=img, +1=buf, +2=texel */
    int      useBindless;       /* 1 if numDescs > 64 or UINT_MAX */
};

struct A740VkRootParamMap {
    D3D12DDI_ROOT_PARAMETER_TYPE type;
    D3D12DDI_SHADER_VISIBILITY   visibility;
    uint32_t shaderReg;
    uint32_t regSpace;
    uint32_t num32BitVals;
    uint32_t pushWordOffset;    /* for 32BIT_CONSTANTS */
    uint32_t set0Binding;       /* for ROOT_CBV/SRV/UAV */
    uint32_t tableSetIdx;       /* for DESCRIPTOR_TABLE */
    std::vector<A740VkDescRangeMap> ranges;
};

struct A740VkStaticSamplerMap {
    uint32_t shaderReg;
    uint32_t regSpace;
    uint32_t set0Binding;
    VkSampler sampler;
};

struct A740VkRootSig {
    std::vector<A740VkRootParamMap>     params;
    std::vector<A740VkStaticSamplerMap> staticSamplers;
    std::vector<VkDescriptorSetLayout>  setLayouts;
    VkPipelineLayout                    pipeLayout;
    uint32_t                            pushConstWords;
    uint32_t                            zeroPushWordIdx;
    int                                 hasBindless;
};

struct A740VkShader {
    int                             stage; /* 0=VS 1=PS 2=GS 3=HS 4=DS 5=CS */
    std::vector<uint32_t>           code;
    std::vector<D3D12DDIARG_SIGNATURE_ENTRY_0012> inSig;
    std::vector<D3D12DDIARG_SIGNATURE_ENTRY_0012> outSig;
    A740VkRootSig                  *hintRootSig;
};

struct A740VkPso {
    int            isCompute;
    VkPipeline     pipeline;
    A740VkRootSig *rootSig;
    VkShaderModule mods[6];
};

struct A740VkFence {
    VkSemaphore timelineSem;
    uint64_t    lastSignaled;
};

struct A740VkQueryHeap {
    VkQueryPool pool;
    D3D12DDI_QUERY_HEAP_TYPE type;
    UINT        count;
};

struct A740VkCmdSig {
    UINT byteStride;
    D3D12DDI_INDIRECT_ARGUMENT_TYPE actionType;
    UINT actionOffset;
};

struct A740VkDevice {
    HMODULE          icdModule;
    A740VkFuncs      fn;
    VkInstance       instance;
    VkPhysicalDevice physDev;
    VkDevice         device;
    VkQueue          queue;
    uint32_t         queueFamily;
    VkPhysicalDeviceProperties       props;
    VkPhysicalDeviceMemoryProperties memProps;
    uint32_t         hostCoherentMemType;
    uint32_t         deviceLocalMemType;
    int              hasDynTopo;
    int              hasCondRender;
    int              hasXfb;
    int              hasSampleLocs;

    /* Helper pool for Present GPU DMA (zero-copy async on primary BO; sync fallback otherwise) */
    VkCommandPool    utilCmdPool;
    VkCommandBuffer  utilCmdBuf;
    VkFence          utilFence;
    int              utilFenceSubmitted;

    /* Dummy fallback resources for null/unbound descriptors */
    VkBuffer         dummyBuf;
    VkDeviceMemory   dummyBufMem;
    VkImage          dummyImg;
    VkDeviceMemory   dummyImgMem;
    VkImageView      dummyImgView;
    VkSampler        dummySampler;

    /* Tracked heaps & descriptor heaps */
    CRITICAL_SECTION             lock;
    std::vector<A740VkHeap *>    heaps;
    std::vector<A740VkDescHeapReg> descHeaps;
    std::vector<VkSampler>       ownedSamplers;
    std::vector<A740VkFence *>   pendingWaitFences;
    std::vector<uint64_t>        pendingWaitVals;
};

struct A740VkBoundRootArg {
    int      kind; /* 0=none 1=buf 2=table */
    uint64_t gpuVa;
    VkBuffer buf;
    uint64_t bufOffset;
    uint64_t bufRange;
    uint64_t tableGpuHandle;
};

enum A740VkBundleOpKind {
    A740_BOP_SET_PSO = 1,
    A740_BOP_SET_ROOT_SIG,
    A740_BOP_SET_ROOT_CONSTS,
    A740_BOP_SET_ROOT_BUF,
    A740_BOP_SET_ROOT_TABLE,
    A740_BOP_SET_TOPO,
    A740_BOP_SET_BLEND,
    A740_BOP_SET_STENCIL,
    A740_BOP_SET_IB,
    A740_BOP_SET_VB,
    A740_BOP_DRAW,
    A740_BOP_DRAW_INDEXED,
    A740_BOP_DISPATCH,
    A740_BOP_EXEC_INDIRECT,
};

struct A740VkBundleOp {
    A740VkBundleOpKind kind;
    int                isCompute;
    uint32_t           u0, u1, u2, u3;
    int32_t            i0;
    uint64_t           u64;
    void              *ptr;
    float              f4[4];
    std::vector<uint32_t> constData;
    D3D12DDI_INDEX_BUFFER_VIEW ibv;
    std::vector<D3D12DDI_VERTEX_BUFFER_VIEW> vbvs;
};

struct A740VkCmdList {
    VkCommandPool    cmdPool;
    VkCommandBuffer  cmdBuf;
    VkDescriptorPool descPool;
    int              isBundle;
    int              recording;
    int              inRenderPass;
    int              inPredication;
    std::vector<A740VkBundleOp> bundleOps;

    A740VkPso       *curPso;
    A740VkRootSig   *gfxRootSig;
    A740VkRootSig   *cmpRootSig;

    uint32_t         gfxPushConsts[64];
    uint32_t         cmpPushConsts[64];
    A740VkBoundRootArg gfxRootArgs[64];
    A740VkBoundRootArg cmpRootArgs[64];
    int              gfxDescDirty;
    int              cmpDescDirty;

    A740VkDescriptor rtvs[8];
    UINT             numRtv;
    A740VkDescriptor dsv;
    int              hasDsv;

    D3D12DDI_PRIMITIVE_TOPOLOGY topology;
    VkViewport       viewports[16];
    UINT             numViewports;
    VkRect2D         scissors[16];
    UINT             numScissors;
    float            blendFactor[4];
    UINT             stencilRef;
    float            minDepthBounds;
    float            maxDepthBounds;

    VkBuffer         vtxBufs[16];
    VkDeviceSize     vtxOffsets[16];
    UINT             vtxDirtyMask;
    VkBuffer         idxBuf;
    VkDeviceSize     idxOffset;
    VkIndexType      idxType;
    int              idxValid;
    /* Stream Output (VK_EXT_transform_feedback), Sample Positions & Multiview */
    VkBuffer         soBufs[4];
    VkDeviceSize     soOffsets[4];
    VkDeviceSize     soSizes[4];
    VkBuffer         soCounterBufs[4];
    VkDeviceSize     soCounterOffsets[4];
    uint32_t         soActiveMask;
    int              inXfb;
    uint32_t         viewInstanceMask;
    uint32_t         samplePosCount;
    VkSampleLocationEXT sampleLocs[16];
};

/* ============================================================================
 * Format Helpers
 * ============================================================================ */

extern "C" VkFormat A740VkFormatFromDxgi(DXGI_FORMAT fmt) {
    switch (fmt) {
    case DXGI_FORMAT_R32G32B32A32_FLOAT:    return VK_FORMAT_R32G32B32A32_SFLOAT;
    case DXGI_FORMAT_R32G32B32A32_UINT:     return VK_FORMAT_R32G32B32A32_UINT;
    case DXGI_FORMAT_R32G32B32A32_SINT:     return VK_FORMAT_R32G32B32A32_SINT;
    case DXGI_FORMAT_R32G32B32_FLOAT:       return VK_FORMAT_R32G32B32_SFLOAT;
    case DXGI_FORMAT_R32G32B32_UINT:        return VK_FORMAT_R32G32B32_UINT;
    case DXGI_FORMAT_R32G32B32_SINT:        return VK_FORMAT_R32G32B32_SINT;
    case DXGI_FORMAT_R16G16B16A16_FLOAT:    return VK_FORMAT_R16G16B16A16_SFLOAT;
    case DXGI_FORMAT_R16G16B16A16_UNORM:    return VK_FORMAT_R16G16B16A16_UNORM;
    case DXGI_FORMAT_R16G16B16A16_UINT:     return VK_FORMAT_R16G16B16A16_UINT;
    case DXGI_FORMAT_R16G16B16A16_SNORM:    return VK_FORMAT_R16G16B16A16_SNORM;
    case DXGI_FORMAT_R16G16B16A16_SINT:     return VK_FORMAT_R16G16B16A16_SINT;
    case DXGI_FORMAT_R32G32_FLOAT:          return VK_FORMAT_R32G32_SFLOAT;
    case DXGI_FORMAT_R32G32_UINT:           return VK_FORMAT_R32G32_UINT;
    case DXGI_FORMAT_R32G32_SINT:           return VK_FORMAT_R32G32_SINT;
    case DXGI_FORMAT_D32_FLOAT_S8X24_UINT:  return VK_FORMAT_D32_SFLOAT_S8_UINT;
    case DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS: return VK_FORMAT_D32_SFLOAT_S8_UINT;
    case DXGI_FORMAT_X32_TYPELESS_G8X24_UINT:  return VK_FORMAT_D32_SFLOAT_S8_UINT;
    case DXGI_FORMAT_R10G10B10A2_UNORM:     return VK_FORMAT_A2B10G10R10_UNORM_PACK32;
    case DXGI_FORMAT_R10G10B10A2_UINT:      return VK_FORMAT_A2B10G10R10_UINT_PACK32;
    case DXGI_FORMAT_R11G11B10_FLOAT:       return VK_FORMAT_B10G11R11_UFLOAT_PACK32;
    case DXGI_FORMAT_R8G8B8A8_UNORM:        return VK_FORMAT_R8G8B8A8_UNORM;
    case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:   return VK_FORMAT_R8G8B8A8_SRGB;
    case DXGI_FORMAT_R8G8B8A8_UINT:         return VK_FORMAT_R8G8B8A8_UINT;
    case DXGI_FORMAT_R8G8B8A8_SNORM:        return VK_FORMAT_R8G8B8A8_SNORM;
    case DXGI_FORMAT_R8G8B8A8_SINT:         return VK_FORMAT_R8G8B8A8_SINT;
    case DXGI_FORMAT_R16G16_FLOAT:          return VK_FORMAT_R16G16_SFLOAT;
    case DXGI_FORMAT_R16G16_UNORM:          return VK_FORMAT_R16G16_UNORM;
    case DXGI_FORMAT_R16G16_UINT:           return VK_FORMAT_R16G16_UINT;
    case DXGI_FORMAT_R16G16_SNORM:          return VK_FORMAT_R16G16_SNORM;
    case DXGI_FORMAT_R16G16_SINT:           return VK_FORMAT_R16G16_SINT;
    case DXGI_FORMAT_D32_FLOAT:             return VK_FORMAT_D32_SFLOAT;
    case DXGI_FORMAT_R32_FLOAT:             return VK_FORMAT_R32_SFLOAT;
    case DXGI_FORMAT_R32_UINT:              return VK_FORMAT_R32_UINT;
    case DXGI_FORMAT_R32_SINT:              return VK_FORMAT_R32_SINT;
    case DXGI_FORMAT_D24_UNORM_S8_UINT:     return VK_FORMAT_D24_UNORM_S8_UINT;
    case DXGI_FORMAT_R24_UNORM_X8_TYPELESS: return VK_FORMAT_D24_UNORM_S8_UINT;
    case DXGI_FORMAT_X24_TYPELESS_G8_UINT:  return VK_FORMAT_D24_UNORM_S8_UINT;
    case DXGI_FORMAT_R8G8_UNORM:            return VK_FORMAT_R8G8_UNORM;
    case DXGI_FORMAT_R8G8_UINT:             return VK_FORMAT_R8G8_UINT;
    case DXGI_FORMAT_R8G8_SNORM:            return VK_FORMAT_R8G8_SNORM;
    case DXGI_FORMAT_R8G8_SINT:             return VK_FORMAT_R8G8_SINT;
    case DXGI_FORMAT_R16_FLOAT:             return VK_FORMAT_R16_SFLOAT;
    case DXGI_FORMAT_D16_UNORM:             return VK_FORMAT_D16_UNORM;
    case DXGI_FORMAT_R16_UNORM:             return VK_FORMAT_R16_UNORM;
    case DXGI_FORMAT_R16_UINT:              return VK_FORMAT_R16_UINT;
    case DXGI_FORMAT_R16_SNORM:             return VK_FORMAT_R16_SNORM;
    case DXGI_FORMAT_R16_SINT:              return VK_FORMAT_R16_SINT;
    case DXGI_FORMAT_R8_UNORM:              return VK_FORMAT_R8_UNORM;
    case DXGI_FORMAT_R8_UINT:               return VK_FORMAT_R8_UINT;
    case DXGI_FORMAT_R8_SNORM:              return VK_FORMAT_R8_SNORM;
    case DXGI_FORMAT_R8_SINT:               return VK_FORMAT_R8_SINT;
    case DXGI_FORMAT_A8_UNORM:              return VK_FORMAT_R8_UNORM;
    case DXGI_FORMAT_R9G9B9E5_SHAREDEXP:    return VK_FORMAT_E5B9G9R9_UFLOAT_PACK32;
    case DXGI_FORMAT_BC1_UNORM:             return VK_FORMAT_BC1_RGBA_UNORM_BLOCK;
    case DXGI_FORMAT_BC1_UNORM_SRGB:        return VK_FORMAT_BC1_RGBA_SRGB_BLOCK;
    case DXGI_FORMAT_BC2_UNORM:             return VK_FORMAT_BC2_UNORM_BLOCK;
    case DXGI_FORMAT_BC2_UNORM_SRGB:        return VK_FORMAT_BC2_SRGB_BLOCK;
    case DXGI_FORMAT_BC3_UNORM:             return VK_FORMAT_BC3_UNORM_BLOCK;
    case DXGI_FORMAT_BC3_UNORM_SRGB:        return VK_FORMAT_BC3_SRGB_BLOCK;
    case DXGI_FORMAT_BC4_UNORM:             return VK_FORMAT_BC4_UNORM_BLOCK;
    case DXGI_FORMAT_BC4_SNORM:             return VK_FORMAT_BC4_SNORM_BLOCK;
    case DXGI_FORMAT_BC5_UNORM:             return VK_FORMAT_BC5_UNORM_BLOCK;
    case DXGI_FORMAT_BC5_SNORM:             return VK_FORMAT_BC5_SNORM_BLOCK;
    case DXGI_FORMAT_B5G6R5_UNORM:          return VK_FORMAT_R5G6B5_UNORM_PACK16;
    case DXGI_FORMAT_B5G5R5A1_UNORM:        return VK_FORMAT_A1R5G5B5_UNORM_PACK16;
    case DXGI_FORMAT_B8G8R8A8_UNORM:
    case DXGI_FORMAT_B8G8R8X8_UNORM:        return VK_FORMAT_B8G8R8A8_UNORM;
    case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
    case DXGI_FORMAT_B8G8R8X8_UNORM_SRGB:   return VK_FORMAT_B8G8R8A8_SRGB;
    case DXGI_FORMAT_BC6H_UF16:             return VK_FORMAT_BC6H_UFLOAT_BLOCK;
    case DXGI_FORMAT_BC6H_SF16:             return VK_FORMAT_BC6H_SFLOAT_BLOCK;
    case DXGI_FORMAT_BC7_UNORM:             return VK_FORMAT_BC7_UNORM_BLOCK;
    case DXGI_FORMAT_BC7_UNORM_SRGB:        return VK_FORMAT_BC7_SRGB_BLOCK;
    default:                                return A740VkTypelessToConcrete(fmt);
    }
}

extern "C" VkFormat A740VkTypelessToConcrete(DXGI_FORMAT fmt) {
    switch (fmt) {
    case DXGI_FORMAT_R32G32B32A32_TYPELESS: return VK_FORMAT_R32G32B32A32_SFLOAT;
    case DXGI_FORMAT_R32G32B32_TYPELESS:    return VK_FORMAT_R32G32B32_SFLOAT;
    case DXGI_FORMAT_R16G16B16A16_TYPELESS: return VK_FORMAT_R16G16B16A16_SFLOAT;
    case DXGI_FORMAT_R32G32_TYPELESS:       return VK_FORMAT_R32G32_SFLOAT;
    case DXGI_FORMAT_R32G8X24_TYPELESS:     return VK_FORMAT_D32_SFLOAT_S8_UINT;
    case DXGI_FORMAT_R10G10B10A2_TYPELESS:  return VK_FORMAT_A2B10G10R10_UNORM_PACK32;
    case DXGI_FORMAT_R8G8B8A8_TYPELESS:     return VK_FORMAT_R8G8B8A8_UNORM;
    case DXGI_FORMAT_B8G8R8A8_TYPELESS:
    case DXGI_FORMAT_B8G8R8X8_TYPELESS:     return VK_FORMAT_B8G8R8A8_UNORM;
    case DXGI_FORMAT_R16G16_TYPELESS:       return VK_FORMAT_R16G16_SFLOAT;
    case DXGI_FORMAT_R32_TYPELESS:          return VK_FORMAT_R32_SFLOAT;
    case DXGI_FORMAT_R24G8_TYPELESS:        return VK_FORMAT_D24_UNORM_S8_UINT;
    case DXGI_FORMAT_R8G8_TYPELESS:         return VK_FORMAT_R8G8_UNORM;
    case DXGI_FORMAT_R16_TYPELESS:          return VK_FORMAT_R16_UNORM;
    case DXGI_FORMAT_R8_TYPELESS:           return VK_FORMAT_R8_UNORM;
    case DXGI_FORMAT_BC1_TYPELESS:          return VK_FORMAT_BC1_RGBA_UNORM_BLOCK;
    case DXGI_FORMAT_BC2_TYPELESS:          return VK_FORMAT_BC2_UNORM_BLOCK;
    case DXGI_FORMAT_BC3_TYPELESS:          return VK_FORMAT_BC3_UNORM_BLOCK;
    case DXGI_FORMAT_BC4_TYPELESS:          return VK_FORMAT_BC4_UNORM_BLOCK;
    case DXGI_FORMAT_BC5_TYPELESS:          return VK_FORMAT_BC5_UNORM_BLOCK;
    case DXGI_FORMAT_BC6H_TYPELESS:         return VK_FORMAT_BC6H_UFLOAT_BLOCK;
    case DXGI_FORMAT_BC7_TYPELESS:          return VK_FORMAT_BC7_UNORM_BLOCK;
    default:                                return VK_FORMAT_UNDEFINED;
    }
}

extern "C" int A740VkFormatIsDepth(DXGI_FORMAT fmt) {
    switch (fmt) {
    case DXGI_FORMAT_D32_FLOAT_S8X24_UINT:
    case DXGI_FORMAT_R32G8X24_TYPELESS:
    case DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS:
    case DXGI_FORMAT_X32_TYPELESS_G8X24_UINT:
    case DXGI_FORMAT_D32_FLOAT:
    case DXGI_FORMAT_D24_UNORM_S8_UINT:
    case DXGI_FORMAT_R24G8_TYPELESS:
    case DXGI_FORMAT_R24_UNORM_X8_TYPELESS:
    case DXGI_FORMAT_X24_TYPELESS_G8_UINT:
    case DXGI_FORMAT_D16_UNORM:
        return 1;
    default:
        return 0;
    }
}

extern "C" int A740VkFormatHasStencil(DXGI_FORMAT fmt) {
    switch (fmt) {
    case DXGI_FORMAT_D32_FLOAT_S8X24_UINT:
    case DXGI_FORMAT_R32G8X24_TYPELESS:
    case DXGI_FORMAT_D24_UNORM_S8_UINT:
    case DXGI_FORMAT_R24G8_TYPELESS:
        return 1;
    default:
        return 0;
    }
}

extern "C" uint32_t A740VkFormatBlockSize(DXGI_FORMAT fmt) {
    switch (fmt) {
    case DXGI_FORMAT_BC1_TYPELESS: case DXGI_FORMAT_BC1_UNORM: case DXGI_FORMAT_BC1_UNORM_SRGB:
    case DXGI_FORMAT_BC4_TYPELESS: case DXGI_FORMAT_BC4_UNORM: case DXGI_FORMAT_BC4_SNORM:
        return 8;
    case DXGI_FORMAT_BC2_TYPELESS: case DXGI_FORMAT_BC2_UNORM: case DXGI_FORMAT_BC2_UNORM_SRGB:
    case DXGI_FORMAT_BC3_TYPELESS: case DXGI_FORMAT_BC3_UNORM: case DXGI_FORMAT_BC3_UNORM_SRGB:
    case DXGI_FORMAT_BC5_TYPELESS: case DXGI_FORMAT_BC5_UNORM: case DXGI_FORMAT_BC5_SNORM:
    case DXGI_FORMAT_BC6H_TYPELESS: case DXGI_FORMAT_BC6H_UF16: case DXGI_FORMAT_BC6H_SF16:
    case DXGI_FORMAT_BC7_TYPELESS: case DXGI_FORMAT_BC7_UNORM: case DXGI_FORMAT_BC7_UNORM_SRGB:
        return 16;
    case DXGI_FORMAT_R32G32B32A32_TYPELESS: case DXGI_FORMAT_R32G32B32A32_FLOAT:
    case DXGI_FORMAT_R32G32B32A32_UINT: case DXGI_FORMAT_R32G32B32A32_SINT:
        return 16;
    case DXGI_FORMAT_R32G32B32_TYPELESS: case DXGI_FORMAT_R32G32B32_FLOAT:
    case DXGI_FORMAT_R32G32B32_UINT: case DXGI_FORMAT_R32G32B32_SINT:
        return 12;
    case DXGI_FORMAT_R16G16B16A16_TYPELESS: case DXGI_FORMAT_R16G16B16A16_FLOAT:
    case DXGI_FORMAT_R16G16B16A16_UNORM: case DXGI_FORMAT_R16G16B16A16_UINT:
    case DXGI_FORMAT_R16G16B16A16_SNORM: case DXGI_FORMAT_R16G16B16A16_SINT:
    case DXGI_FORMAT_R32G32_TYPELESS: case DXGI_FORMAT_R32G32_FLOAT:
    case DXGI_FORMAT_R32G32_UINT: case DXGI_FORMAT_R32G32_SINT:
    case DXGI_FORMAT_D32_FLOAT_S8X24_UINT: case DXGI_FORMAT_R32G8X24_TYPELESS:
        return 8;
    case DXGI_FORMAT_R8G8_TYPELESS: case DXGI_FORMAT_R8G8_UNORM: case DXGI_FORMAT_R8G8_UINT:
    case DXGI_FORMAT_R8G8_SNORM: case DXGI_FORMAT_R8G8_SINT:
    case DXGI_FORMAT_R16_TYPELESS: case DXGI_FORMAT_R16_FLOAT: case DXGI_FORMAT_R16_UNORM:
    case DXGI_FORMAT_R16_UINT: case DXGI_FORMAT_R16_SNORM: case DXGI_FORMAT_R16_SINT:
    case DXGI_FORMAT_D16_UNORM: case DXGI_FORMAT_B5G6R5_UNORM: case DXGI_FORMAT_B5G5R5A1_UNORM:
        return 2;
    case DXGI_FORMAT_R8_TYPELESS: case DXGI_FORMAT_R8_UNORM: case DXGI_FORMAT_R8_UINT:
    case DXGI_FORMAT_R8_SNORM: case DXGI_FORMAT_R8_SINT: case DXGI_FORMAT_A8_UNORM:
        return 1;
    default:
        return 4;
    }
}

extern "C" uint32_t A740VkFormatBlockDim(DXGI_FORMAT fmt) {
    switch (fmt) {
    case DXGI_FORMAT_BC1_TYPELESS: case DXGI_FORMAT_BC1_UNORM: case DXGI_FORMAT_BC1_UNORM_SRGB:
    case DXGI_FORMAT_BC2_TYPELESS: case DXGI_FORMAT_BC2_UNORM: case DXGI_FORMAT_BC2_UNORM_SRGB:
    case DXGI_FORMAT_BC3_TYPELESS: case DXGI_FORMAT_BC3_UNORM: case DXGI_FORMAT_BC3_UNORM_SRGB:
    case DXGI_FORMAT_BC4_TYPELESS: case DXGI_FORMAT_BC4_UNORM: case DXGI_FORMAT_BC4_SNORM:
    case DXGI_FORMAT_BC5_TYPELESS: case DXGI_FORMAT_BC5_UNORM: case DXGI_FORMAT_BC5_SNORM:
    case DXGI_FORMAT_BC6H_TYPELESS: case DXGI_FORMAT_BC6H_UF16: case DXGI_FORMAT_BC6H_SF16:
    case DXGI_FORMAT_BC7_TYPELESS: case DXGI_FORMAT_BC7_UNORM: case DXGI_FORMAT_BC7_UNORM_SRGB:
        return 4;
    default:
        return 1;
    }
}

/* ============================================================================
 * Internal Enum Converters
 * ============================================================================ */

static VkBlendFactor ToVkBlend(D3D12DDI_BLEND b) {
    switch (b) {
    case D3D12DDI_BLEND_ZERO:             return VK_BLEND_FACTOR_ZERO;
    case D3D12DDI_BLEND_ONE:              return VK_BLEND_FACTOR_ONE;
    case D3D12DDI_BLEND_SRC_COLOR:        return VK_BLEND_FACTOR_SRC_COLOR;
    case D3D12DDI_BLEND_INV_SRC_COLOR:    return VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR;
    case D3D12DDI_BLEND_SRC_ALPHA:        return VK_BLEND_FACTOR_SRC_ALPHA;
    case D3D12DDI_BLEND_INV_SRC_ALPHA:    return VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    case D3D12DDI_BLEND_DEST_ALPHA:       return VK_BLEND_FACTOR_DST_ALPHA;
    case D3D12DDI_BLEND_INV_DEST_ALPHA:   return VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA;
    case D3D12DDI_BLEND_DEST_COLOR:       return VK_BLEND_FACTOR_DST_COLOR;
    case D3D12DDI_BLEND_INV_DEST_COLOR:   return VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR;
    case D3D12DDI_BLEND_SRC_ALPHASAT:     return VK_BLEND_FACTOR_SRC_ALPHA_SATURATE;
    case D3D12DDI_BLEND_BLEND_FACTOR:     return VK_BLEND_FACTOR_CONSTANT_COLOR;
    case D3D12DDI_BLEND_INVBLEND_FACTOR:  return VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR;
    case D3D12DDI_BLEND_SRC1_COLOR:       return VK_BLEND_FACTOR_SRC1_COLOR;
    case D3D12DDI_BLEND_INV_SRC1_COLOR:   return VK_BLEND_FACTOR_ONE_MINUS_SRC1_COLOR;
    case D3D12DDI_BLEND_SRC1_ALPHA:       return VK_BLEND_FACTOR_SRC1_ALPHA;
    case D3D12DDI_BLEND_INV_SRC1_ALPHA:   return VK_BLEND_FACTOR_ONE_MINUS_SRC1_ALPHA;
    default:                              return VK_BLEND_FACTOR_ONE;
    }
}

static VkBlendOp ToVkBlendOp(D3D12DDI_BLEND_OP op) {
    switch (op) {
    case D3D12DDI_BLEND_OP_ADD:          return VK_BLEND_OP_ADD;
    case D3D12DDI_BLEND_OP_SUBTRACT:     return VK_BLEND_OP_SUBTRACT;
    case D3D12DDI_BLEND_OP_REV_SUBTRACT: return VK_BLEND_OP_REVERSE_SUBTRACT;
    case D3D12DDI_BLEND_OP_MIN:          return VK_BLEND_OP_MIN;
    case D3D12DDI_BLEND_OP_MAX:          return VK_BLEND_OP_MAX;
    default:                             return VK_BLEND_OP_ADD;
    }
}

static VkCompareOp ToVkCompareOp(D3D12DDI_COMPARISON_FUNC fn) {
    switch (fn) {
    case D3D12DDI_COMPARISON_FUNC_NEVER:         return VK_COMPARE_OP_NEVER;
    case D3D12DDI_COMPARISON_FUNC_LESS:          return VK_COMPARE_OP_LESS;
    case D3D12DDI_COMPARISON_FUNC_EQUAL:         return VK_COMPARE_OP_EQUAL;
    case D3D12DDI_COMPARISON_FUNC_LESS_EQUAL:    return VK_COMPARE_OP_LESS_OR_EQUAL;
    case D3D12DDI_COMPARISON_FUNC_GREATER:       return VK_COMPARE_OP_GREATER;
    case D3D12DDI_COMPARISON_FUNC_NOT_EQUAL:     return VK_COMPARE_OP_NOT_EQUAL;
    case D3D12DDI_COMPARISON_FUNC_GREATER_EQUAL: return VK_COMPARE_OP_GREATER_OR_EQUAL;
    case D3D12DDI_COMPARISON_FUNC_ALWAYS:        return VK_COMPARE_OP_ALWAYS;
    default:                                     return VK_COMPARE_OP_ALWAYS;
    }
}

static VkStencilOp ToVkStencilOp(D3D12DDI_STENCIL_OP op) {
    switch (op) {
    case D3D12DDI_STENCIL_OP_KEEP:     return VK_STENCIL_OP_KEEP;
    case D3D12DDI_STENCIL_OP_ZERO:     return VK_STENCIL_OP_ZERO;
    case D3D12DDI_STENCIL_OP_REPLACE:  return VK_STENCIL_OP_REPLACE;
    case D3D12DDI_STENCIL_OP_INCR_SAT: return VK_STENCIL_OP_INCREMENT_AND_CLAMP;
    case D3D12DDI_STENCIL_OP_DECR_SAT: return VK_STENCIL_OP_DECREMENT_AND_CLAMP;
    case D3D12DDI_STENCIL_OP_INVERT:   return VK_STENCIL_OP_INVERT;
    case D3D12DDI_STENCIL_OP_INCR:     return VK_STENCIL_OP_INCREMENT_AND_WRAP;
    case D3D12DDI_STENCIL_OP_DECR:     return VK_STENCIL_OP_DECREMENT_AND_WRAP;
    default:                           return VK_STENCIL_OP_KEEP;
    }
}

static VkSamplerAddressMode ToVkAddressMode(D3D12DDI_TEXTURE_ADDRESS_MODE m) {
    switch (m) {
    case D3D12DDI_TEXTURE_ADDRESS_MODE_WRAP:       return VK_SAMPLER_ADDRESS_MODE_REPEAT;
    case D3D12DDI_TEXTURE_ADDRESS_MODE_MIRROR:     return VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT;
    case D3D12DDI_TEXTURE_ADDRESS_MODE_CLAMP:      return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    case D3D12DDI_TEXTURE_ADDRESS_MODE_BORDER:     return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER;
    case D3D12DDI_TEXTURE_ADDRESS_MODE_MIRRORONCE: return VK_SAMPLER_ADDRESS_MODE_MIRROR_CLAMP_TO_EDGE;
    default:                                       return VK_SAMPLER_ADDRESS_MODE_REPEAT;
    }
}

static VkPrimitiveTopology ToVkTopology(D3D12DDI_PRIMITIVE_TOPOLOGY t) {
    switch (t) {
    case D3D12DDI_PRIMITIVE_TOPOLOGY_POINTLIST:         return VK_PRIMITIVE_TOPOLOGY_POINT_LIST;
    case D3D12DDI_PRIMITIVE_TOPOLOGY_LINELIST:          return VK_PRIMITIVE_TOPOLOGY_LINE_LIST;
    case D3D12DDI_PRIMITIVE_TOPOLOGY_LINESTRIP:         return VK_PRIMITIVE_TOPOLOGY_LINE_STRIP;
    case D3D12DDI_PRIMITIVE_TOPOLOGY_TRIANGLELIST:      return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    case D3D12DDI_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP:     return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;
    case D3D12DDI_PRIMITIVE_TOPOLOGY_LINELIST_ADJ:      return VK_PRIMITIVE_TOPOLOGY_LINE_LIST_WITH_ADJACENCY;
    case D3D12DDI_PRIMITIVE_TOPOLOGY_LINESTRIP_ADJ:     return VK_PRIMITIVE_TOPOLOGY_LINE_STRIP_WITH_ADJACENCY;
    case D3D12DDI_PRIMITIVE_TOPOLOGY_TRIANGLELIST_ADJ:  return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST_WITH_ADJACENCY;
    case D3D12DDI_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP_ADJ: return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP_WITH_ADJACENCY;
    default:
        if ((UINT)t >= (UINT)D3D12DDI_PRIMITIVE_TOPOLOGY_1_CONTROL_POINT_PATCHLIST)
            return VK_PRIMITIVE_TOPOLOGY_PATCH_LIST;
        return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    }
}

static VkPrimitiveTopology ToVkTopologyFromType(D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE t) {
    switch (t) {
    case D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_POINT:    return VK_PRIMITIVE_TOPOLOGY_POINT_LIST;
    case D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_LINE:     return VK_PRIMITIVE_TOPOLOGY_LINE_LIST;
    case D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_PATCH:    return VK_PRIMITIVE_TOPOLOGY_PATCH_LIST;
    case D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE:
    default:                                        return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    }
}

static VkImageLayout ToVkLayoutFromD3dState(D3D12DDI_RESOURCE_STATES st, int isDepth) {
    if (st & D3D12DDI_RESOURCE_STATE_RENDER_TARGET)
        return VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    if (st & D3D12DDI_RESOURCE_STATE_DEPTH_WRITE)
        return VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
    if (st & D3D12DDI_RESOURCE_STATE_DEPTH_READ)
        return VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL;
    if (st & D3D12DDI_RESOURCE_STATE_UNORDERED_ACCESS)
        return VK_IMAGE_LAYOUT_GENERAL;
    if (st & (D3D12DDI_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12DDI_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE))
        return isDepth ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    if (st & D3D12DDI_RESOURCE_STATE_COPY_DEST)
        return VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    if (st & D3D12DDI_RESOURCE_STATE_COPY_SOURCE)
        return VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    return VK_IMAGE_LAYOUT_GENERAL;
}

static uint32_t FindMemType(const VkPhysicalDeviceMemoryProperties &mp,
                            uint32_t typeBits, VkMemoryPropertyFlags req) {
    for (uint32_t i = 0; i < mp.memoryTypeCount; i++) {
        if ((typeBits & (1u << i)) && ((mp.memoryTypes[i].propertyFlags & req) == req))
            return i;
    }
    for (uint32_t i = 0; i < mp.memoryTypeCount; i++) {
        if (typeBits & (1u << i))
            return i;
    }
    return 0;
}

static VkSampler CreateVkSamplerFromParams(A740VkDevice *vk,
                                           D3D12DDI_FILTER filter,
                                           D3D12DDI_TEXTURE_ADDRESS_MODE addrU,
                                           D3D12DDI_TEXTURE_ADDRESS_MODE addrV,
                                           D3D12DDI_TEXTURE_ADDRESS_MODE addrW,
                                           float mipLodBias, UINT maxAniso,
                                           D3D12DDI_COMPARISON_FUNC cmpFunc,
                                           VkBorderColor borderColor,
                                           float minLod, float maxLod) {
    VkSamplerCreateInfo sci = {};
    sci.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    uint32_t f = (uint32_t)filter;
    sci.mipmapMode = (f & 0x3u) ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST;
    sci.magFilter  = ((f >> 2) & 0x3u) ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    sci.minFilter  = ((f >> 4) & 0x3u) ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    sci.anisotropyEnable = ((f & 0x40u) && maxAniso > 1u) ? VK_TRUE : VK_FALSE;
    sci.maxAnisotropy = (float)(maxAniso > 16u ? 16u : (maxAniso ? maxAniso : 1u));
    sci.compareEnable = (((f >> 7) & 0x3u) == 1u) ? VK_TRUE : VK_FALSE;
    sci.compareOp = ToVkCompareOp(cmpFunc);
    sci.addressModeU = ToVkAddressMode(addrU);
    sci.addressModeV = ToVkAddressMode(addrV);
    sci.addressModeW = ToVkAddressMode(addrW);
    sci.mipLodBias = mipLodBias;
    sci.minLod = minLod;
    sci.maxLod = maxLod;
    sci.borderColor = borderColor;

    VkSampler samp = VK_NULL_HANDLE;
    if (vk->fn.createSampler(vk->device, &sci, NULL, &samp) != VK_SUCCESS)
        return vk->dummySampler;
    return samp;
}

/* ============================================================================
 * GPU VA -> (VkBuffer, offset) and GPU DescHandle -> CPU Descriptor Lookup
 * ============================================================================ */

static int ResolveGpuVa(A740VkDevice *vk, uint64_t gpuVa,
                        VkBuffer *outBuf, uint64_t *outOff, uint64_t *outAvail) {
    if (!vk || gpuVa == 0) return 0;
    EnterCriticalSection(&vk->lock);
    for (size_t i = 0; i < vk->heaps.size(); i++) {
        A740VkHeap *h = vk->heaps[i];
        if (h && h->buf && gpuVa >= h->gpuVa && gpuVa < h->gpuVa + h->size) {
            *outBuf = h->buf;
            *outOff = gpuVa - h->gpuVa;
            if (outAvail) *outAvail = (h->gpuVa + h->size) - gpuVa;
            LeaveCriticalSection(&vk->lock);
            return 1;
        }
    }
    LeaveCriticalSection(&vk->lock);
    return 0;
}

static const A740VkDescriptor *ResolveDescHandle(A740VkDevice *vk, uint64_t gpuHandle,
                                                 uint32_t offsetSlots) {
    if (!vk || gpuHandle == 0) return NULL;
    EnterCriticalSection(&vk->lock);
    for (size_t i = 0; i < vk->descHeaps.size(); i++) {
        const A740VkDescHeapReg &dh = vk->descHeaps[i];
        uint64_t totalBytes = (uint64_t)dh.count * dh.stride;
        if (gpuHandle >= dh.gpuBase && gpuHandle < dh.gpuBase + totalBytes) {
            uint64_t baseSlot = (gpuHandle - dh.gpuBase) / dh.stride;
            uint64_t slot = baseSlot + offsetSlots;
            if (slot < dh.count && dh.cpuBase) {
                const A740VkDescriptor *d =
                    (const A740VkDescriptor *)((const uint8_t *)dh.cpuBase + slot * dh.stride);
                LeaveCriticalSection(&vk->lock);
                return d;
            }
        }
    }
    LeaveCriticalSection(&vk->lock);
    return NULL;
}

/* ============================================================================
 * Image Layout Transitions & Dynamic Rendering Lifecycle
 * ============================================================================ */

static void EndRenderPassIfActive(A740VkDevice *vk, A740VkCmdList *cl) {
    if (cl->inXfb && vk->hasXfb) {
        vk->fn.cmdEndXfb(cl->cmdBuf, 0, 4, cl->soCounterBufs, cl->soCounterOffsets);
        cl->inXfb = 0;
    }
    if (cl->inRenderPass) {
        vk->fn.cmdEndRendering(cl->cmdBuf);
        cl->inRenderPass = 0;
    }
}

static void TransitionImage(A740VkDevice *vk, A740VkCmdList *cl,
                            A740VkResource *res, VkImageLayout newLayout) {
    if (!res || !res->image || res->layout == newLayout) return;
    EndRenderPassIfActive(vk, cl);

    VkImageMemoryBarrier b = {};
    b.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    b.oldLayout = res->layout;
    b.newLayout = newLayout;
    b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = res->image;
    b.subresourceRange.aspectMask = res->aspect;
    b.subresourceRange.baseMipLevel = 0;
    b.subresourceRange.levelCount = res->mipLevels;
    b.subresourceRange.baseArrayLayer = 0;
    b.subresourceRange.layerCount = res->depthOrArray;
    b.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT | VK_ACCESS_MEMORY_READ_BIT;
    b.dstAccessMask = VK_ACCESS_MEMORY_WRITE_BIT | VK_ACCESS_MEMORY_READ_BIT;

    vk->fn.cmdPipelineBarrier(cl->cmdBuf,
                              VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                              VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                              0, 0, NULL, 0, NULL, 1, &b);
    res->layout = newLayout;
}

static void BeginRenderPassIfNeeded(A740VkDevice *vk, A740VkCmdList *cl) {
    if (cl->inRenderPass) return;

    VkRenderingAttachmentInfo colorAtts[8];
    memset(colorAtts, 0, sizeof(colorAtts));
    uint32_t rW = 1, rH = 1;
    int haveSize = 0;

    for (UINT i = 0; i < cl->numRtv && i < 8u; i++) {
        A740VkResource *r = cl->rtvs[i].res;
        if (r && r->image) {
            TransitionImage(vk, cl, r, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
            if (!haveSize) {
                rW = cl->rtvs[i].width ? cl->rtvs[i].width : (uint32_t)r->width;
                rH = cl->rtvs[i].height ? cl->rtvs[i].height : r->height;
                haveSize = 1;
            }
        }
        colorAtts[i].sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
        colorAtts[i].imageView = cl->rtvs[i].imageView;
        colorAtts[i].imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        colorAtts[i].loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
        colorAtts[i].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    }

    VkRenderingAttachmentInfo depthAtt = {};
    VkRenderingAttachmentInfo stencilAtt = {};
    const VkRenderingAttachmentInfo *pDepth = NULL;
    const VkRenderingAttachmentInfo *pStencil = NULL;

    if (cl->hasDsv && cl->dsv.res && cl->dsv.res->image && cl->dsv.imageView) {
        A740VkResource *dr = cl->dsv.res;
        TransitionImage(vk, cl, dr, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL);
        if (!haveSize) {
            rW = cl->dsv.width ? cl->dsv.width : (uint32_t)dr->width;
            rH = cl->dsv.height ? cl->dsv.height : dr->height;
            haveSize = 1;
        }
        depthAtt.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
        depthAtt.imageView = cl->dsv.imageView;
        depthAtt.imageLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
        depthAtt.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
        depthAtt.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        pDepth = &depthAtt;
        if (A740VkFormatHasStencil(dr->format)) {
            stencilAtt = depthAtt;
            pStencil = &stencilAtt;
        }
    }

    if (!haveSize && cl->numViewports > 0) {
        rW = (uint32_t)(cl->viewports[0].x + cl->viewports[0].width);
        rH = (uint32_t)(cl->viewports[0].y + cl->viewports[0].height);
    }
    if (rW == 0) rW = 1;
    if (rH == 0) rH = 1;

    VkRenderingInfo ri = {};
    ri.sType = VK_STRUCTURE_TYPE_RENDERING_INFO;
    ri.renderArea.offset.x = 0;
    ri.renderArea.offset.y = 0;
    ri.renderArea.extent.width = rW;
    ri.renderArea.extent.height = rH;
    ri.layerCount = 1;
    ri.viewMask = cl->viewInstanceMask;
    ri.colorAttachmentCount = cl->numRtv;
    ri.pColorAttachments = cl->numRtv ? colorAtts : NULL;
    ri.pDepthAttachment = pDepth;
    ri.pStencilAttachment = pStencil;

    vk->fn.cmdBeginRendering(cl->cmdBuf, &ri);
    cl->inRenderPass = 1;
}

/* ============================================================================
 * Device Creation & Teardown (Loads native Turnip vulkan_freedreno.dll)
 * ============================================================================ */

#define LOAD_INST(field, name) \
    vk->fn.field = (decltype(vk->fn.field))vk->fn.getInstProc(vk->instance, name)
#define LOAD_DEV(field, name) \
    vk->fn.field = (decltype(vk->fn.field))vk->fn.getDevProc(vk->device, name)

extern "C" A740VkDevice *A740VkDeviceCreate(void) {
    A740VkDevice *vk = new (std::nothrow) A740VkDevice();
    if (!vk) return NULL;
    memset(&vk->fn, 0, sizeof(vk->fn));
    vk->icdModule = NULL;
    vk->instance = VK_NULL_HANDLE;
    vk->physDev = VK_NULL_HANDLE;
    vk->device = VK_NULL_HANDLE;
    vk->queue = VK_NULL_HANDLE;
    vk->queueFamily = 0;
    vk->utilCmdPool = VK_NULL_HANDLE;
    vk->utilCmdBuf = VK_NULL_HANDLE;
    vk->utilFence = VK_NULL_HANDLE;
    vk->utilFenceSubmitted = 0;
    vk->dummyBuf = VK_NULL_HANDLE;
    vk->dummyBufMem = VK_NULL_HANDLE;
    vk->dummyImg = VK_NULL_HANDLE;
    vk->dummyImgMem = VK_NULL_HANDLE;
    vk->dummyImgView = VK_NULL_HANDLE;
    vk->dummySampler = VK_NULL_HANDLE;
    vk->hasDynTopo = 0;
    vk->hasCondRender = 0;
    vk->hasXfb = 0;
    vk->hasSampleLocs = 0;
    InitializeCriticalSection(&vk->lock);

    /* Load native Turnip Vulkan 1.3 ICD directly (fallback to vulkan-1.dll) */
    vk->icdModule = LoadLibraryA(PIPA_ICD);
    if (vk->icdModule) {
        vk->fn.getInstProc = (PFN_vkGetInstanceProcAddr)(void *)GetProcAddress(
            vk->icdModule, "vk_icdGetInstanceProcAddr");
    }
    if (!vk->fn.getInstProc) {
        if (vk->icdModule) FreeLibrary(vk->icdModule);
        vk->icdModule = LoadLibraryA("vulkan-1.dll");
        if (vk->icdModule) {
            vk->fn.getInstProc = (PFN_vkGetInstanceProcAddr)(void *)GetProcAddress(
                vk->icdModule, "vkGetInstanceProcAddr");
        }
    }
    if (!vk->fn.getInstProc) {
        A740VkDeviceDestroy(vk);
        return NULL;
    }

    vk->fn.createInstance = (PFN_vkCreateInstance)vk->fn.getInstProc(VK_NULL_HANDLE, "vkCreateInstance");
    if (!vk->fn.createInstance) {
        A740VkDeviceDestroy(vk);
        return NULL;
    }

    VkApplicationInfo ai = {};
    ai.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    ai.pApplicationName = "Adreno740 D3D12 UMD";
    ai.applicationVersion = VK_MAKE_VERSION(2, 7, 9);
    ai.pEngineName = "Adreno740-Turnip-D3D12";
    ai.engineVersion = VK_MAKE_VERSION(1, 0, 0);
    ai.apiVersion = VK_API_VERSION_1_3;

    VkInstanceCreateInfo ici = {};
    ici.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    ici.pApplicationInfo = &ai;

    if (vk->fn.createInstance(&ici, NULL, &vk->instance) != VK_SUCCESS) {
        A740VkDeviceDestroy(vk);
        return NULL;
    }

    LOAD_INST(destroyInstance,  "vkDestroyInstance");
    LOAD_INST(enumPhysDevs,     "vkEnumeratePhysicalDevices");
    LOAD_INST(getPhysProps,     "vkGetPhysicalDeviceProperties");
    LOAD_INST(getPhysFeats,     "vkGetPhysicalDeviceFeatures");
    LOAD_INST(getPhysFeats2,    "vkGetPhysicalDeviceFeatures2");
    LOAD_INST(getPhysMemProps,  "vkGetPhysicalDeviceMemoryProperties");
    LOAD_INST(getQueueFamProps, "vkGetPhysicalDeviceQueueFamilyProperties");
    LOAD_INST(createDevice,     "vkCreateDevice");
    LOAD_INST(getDevProc,       "vkGetDeviceProcAddr");
    LOAD_INST(enumDevExts,      "vkEnumerateDeviceExtensionProperties");

    if (!vk->fn.enumPhysDevs || !vk->fn.createDevice || !vk->fn.getDevProc) {
        A740VkDeviceDestroy(vk);
        return NULL;
    }

    uint32_t devCount = 0;
    vk->fn.enumPhysDevs(vk->instance, &devCount, NULL);
    if (devCount == 0) {
        A740VkDeviceDestroy(vk);
        return NULL;
    }
    std::vector<VkPhysicalDevice> physDevs(devCount);
    vk->fn.enumPhysDevs(vk->instance, &devCount, physDevs.data());
    vk->physDev = physDevs[0];

    vk->fn.getPhysProps(vk->physDev, &vk->props);
    vk->fn.getPhysMemProps(vk->physDev, &vk->memProps);

    uint32_t qfCount = 0;
    vk->fn.getQueueFamProps(vk->physDev, &qfCount, NULL);
    std::vector<VkQueueFamilyProperties> qfProps(qfCount);
    if (qfCount > 0)
        vk->fn.getQueueFamProps(vk->physDev, &qfCount, qfProps.data());
    vk->queueFamily = 0;
    for (uint32_t i = 0; i < qfCount; i++) {
        if ((qfProps[i].queueFlags & (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT)) ==
            (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT)) {
            vk->queueFamily = i;
            break;
        }
    }

    /* Query supported Vulkan 1.0 / 1.2 / 1.3 features and intersect safely */
    VkPhysicalDeviceVulkan13Features supp13 = {};
    supp13.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES;
    VkPhysicalDeviceVulkan12Features supp12 = {};
    supp12.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;
    supp12.pNext = &supp13;
    VkPhysicalDeviceFeatures2 supp2 = {};
    supp2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
    supp2.pNext = &supp12;
    if (vk->fn.getPhysFeats2) {
        vk->fn.getPhysFeats2(vk->physDev, &supp2);
    } else if (vk->fn.getPhysFeats) {
        vk->fn.getPhysFeats(vk->physDev, &supp2.features);
    }

    VkPhysicalDeviceVulkan13Features en13 = {};
    en13.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES;
    en13.dynamicRendering = supp13.dynamicRendering;
    en13.synchronization2 = supp13.synchronization2;
    en13.maintenance4 = supp13.maintenance4;
    en13.shaderDemoteToHelperInvocation = supp13.shaderDemoteToHelperInvocation;

    VkPhysicalDeviceVulkan12Features en12 = {};
    en12.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;
    en12.pNext = &en13;
    en12.bufferDeviceAddress = supp12.bufferDeviceAddress;
    en12.timelineSemaphore = supp12.timelineSemaphore;
    en12.descriptorIndexing = supp12.descriptorIndexing;
    en12.runtimeDescriptorArray = supp12.runtimeDescriptorArray;
    en12.descriptorBindingPartiallyBound = supp12.descriptorBindingPartiallyBound;
    en12.descriptorBindingUpdateUnusedWhilePending = supp12.descriptorBindingUpdateUnusedWhilePending;
    en12.descriptorBindingVariableDescriptorCount = supp12.descriptorBindingVariableDescriptorCount;
    en12.shaderSampledImageArrayNonUniformIndexing = supp12.shaderSampledImageArrayNonUniformIndexing;
    en12.shaderStorageBufferArrayNonUniformIndexing = supp12.shaderStorageBufferArrayNonUniformIndexing;
    en12.shaderStorageImageArrayNonUniformIndexing = supp12.shaderStorageImageArrayNonUniformIndexing;
    en12.scalarBlockLayout = supp12.scalarBlockLayout;
    en12.uniformBufferStandardLayout = supp12.uniformBufferStandardLayout;
    en12.separateDepthStencilLayouts = supp12.separateDepthStencilLayouts;

    VkPhysicalDeviceFeatures2 en2 = {};
    en2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
    en2.pNext = &en12;
    en2.features.independentBlend = supp2.features.independentBlend;
    en2.features.geometryShader = supp2.features.geometryShader;
    en2.features.tessellationShader = supp2.features.tessellationShader;
    en2.features.sampleRateShading = supp2.features.sampleRateShading;
    en2.features.dualSrcBlend = supp2.features.dualSrcBlend;
    en2.features.logicOp = supp2.features.logicOp;
    en2.features.multiDrawIndirect = supp2.features.multiDrawIndirect;
    en2.features.drawIndirectFirstInstance = supp2.features.drawIndirectFirstInstance;
    en2.features.depthClamp = supp2.features.depthClamp;
    en2.features.depthBiasClamp = supp2.features.depthBiasClamp;
    en2.features.fillModeNonSolid = supp2.features.fillModeNonSolid;
    en2.features.depthBounds = supp2.features.depthBounds;
    en2.features.samplerAnisotropy = supp2.features.samplerAnisotropy;
    en2.features.textureCompressionBC = supp2.features.textureCompressionBC;
    en2.features.fragmentStoresAndAtomics = supp2.features.fragmentStoresAndAtomics;
    en2.features.vertexPipelineStoresAndAtomics = supp2.features.vertexPipelineStoresAndAtomics;
    en2.features.shaderImageGatherExtended = supp2.features.shaderImageGatherExtended;
    en2.features.shaderStorageImageExtendedFormats = supp2.features.shaderStorageImageExtendedFormats;
    en2.features.shaderClipDistance = supp2.features.shaderClipDistance;
    en2.features.shaderCullDistance = supp2.features.shaderCullDistance;
    en2.features.shaderInt64 = supp2.features.shaderInt64;
    en2.features.shaderInt16 = supp2.features.shaderInt16;
    en2.features.imageCubeArray = supp2.features.imageCubeArray;
    en2.features.multiViewport = supp2.features.multiViewport;

    float qPrio = 1.0f;
    VkDeviceQueueCreateInfo qci = {};
    qci.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
    qci.queueFamilyIndex = vk->queueFamily;
    qci.queueCount = 1;
    qci.pQueuePriorities = &qPrio;

    std::vector<const char *> devExts;
    if (vk->fn.enumDevExts) {
        uint32_t ec = 0;
        vk->fn.enumDevExts(vk->physDev, NULL, &ec, NULL);
        if (ec > 0) {
            std::vector<VkExtensionProperties> eps(ec);
            vk->fn.enumDevExts(vk->physDev, NULL, &ec, eps.data());
            for (uint32_t i = 0; i < ec; i++) {
                if (strcmp(eps[i].extensionName, VK_EXT_CONDITIONAL_RENDERING_EXTENSION_NAME) == 0) {
                    devExts.push_back(VK_EXT_CONDITIONAL_RENDERING_EXTENSION_NAME);
                    vk->hasCondRender = 1;
                } else if (strcmp(eps[i].extensionName, VK_EXT_TRANSFORM_FEEDBACK_EXTENSION_NAME) == 0) {
                    devExts.push_back(VK_EXT_TRANSFORM_FEEDBACK_EXTENSION_NAME);
                    vk->hasXfb = 1;
                } else if (strcmp(eps[i].extensionName, VK_EXT_SAMPLE_LOCATIONS_EXTENSION_NAME) == 0) {
                    devExts.push_back(VK_EXT_SAMPLE_LOCATIONS_EXTENSION_NAME);
                    vk->hasSampleLocs = 1;
                }
            }
        }
    }

    VkPhysicalDeviceConditionalRenderingFeaturesEXT condFeat = {};
    condFeat.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_CONDITIONAL_RENDERING_FEATURES_EXT;
    condFeat.conditionalRendering = VK_TRUE;
    VkPhysicalDeviceTransformFeedbackFeaturesEXT xfbFeat = {};
    xfbFeat.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TRANSFORM_FEEDBACK_FEATURES_EXT;
    xfbFeat.transformFeedback = VK_TRUE;
    xfbFeat.geometryStreams = VK_TRUE;
    void *extTail = NULL;
    if (vk->hasCondRender) {
        condFeat.pNext = extTail;
        extTail = &condFeat;
    }
    if (vk->hasXfb) {
        xfbFeat.pNext = extTail;
        extTail = &xfbFeat;
    }
    en13.pNext = extTail;

    VkDeviceCreateInfo dci = {};
    dci.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    dci.pNext = &en2;
    dci.queueCreateInfoCount = 1;
    dci.pQueueCreateInfos = &qci;
    dci.enabledExtensionCount = (uint32_t)devExts.size();
    dci.ppEnabledExtensionNames = devExts.empty() ? NULL : devExts.data();

    if (vk->fn.createDevice(vk->physDev, &dci, NULL, &vk->device) != VK_SUCCESS) {
        A740VkDeviceDestroy(vk);
        return NULL;
    }

    LOAD_DEV(destroyDevice,        "vkDestroyDevice");
    LOAD_DEV(getDeviceQueue,       "vkGetDeviceQueue");
    LOAD_DEV(deviceWaitIdle,       "vkDeviceWaitIdle");
    LOAD_DEV(queueSubmit,          "vkQueueSubmit");
    LOAD_DEV(queueWaitIdle,        "vkQueueWaitIdle");
    LOAD_DEV(allocMem,             "vkAllocateMemory");
    LOAD_DEV(freeMem,              "vkFreeMemory");
    LOAD_DEV(mapMem,               "vkMapMemory");
    LOAD_DEV(unmapMem,             "vkUnmapMemory");
    LOAD_DEV(createBuffer,         "vkCreateBuffer");
    LOAD_DEV(destroyBuffer,        "vkDestroyBuffer");
    LOAD_DEV(getBufMemReqs,        "vkGetBufferMemoryRequirements");
    LOAD_DEV(bindBufMem,           "vkBindBufferMemory");
    LOAD_DEV(getBufDevAddr,        "vkGetBufferDeviceAddress");
    LOAD_DEV(createBufView,        "vkCreateBufferView");
    LOAD_DEV(destroyBufView,       "vkDestroyBufferView");
    LOAD_DEV(createImage,          "vkCreateImage");
    LOAD_DEV(destroyImage,         "vkDestroyImage");
    LOAD_DEV(getImgMemReqs,        "vkGetImageMemoryRequirements");
    LOAD_DEV(bindImgMem,           "vkBindImageMemory");
    LOAD_DEV(createImgView,        "vkCreateImageView");
    LOAD_DEV(destroyImgView,       "vkDestroyImageView");
    LOAD_DEV(createSampler,        "vkCreateSampler");
    LOAD_DEV(destroySampler,       "vkDestroySampler");
    LOAD_DEV(createShaderMod,      "vkCreateShaderModule");
    LOAD_DEV(destroyShaderMod,     "vkDestroyShaderModule");
    LOAD_DEV(createDescSetLayout,  "vkCreateDescriptorSetLayout");
    LOAD_DEV(destroyDescSetLayout, "vkDestroyDescriptorSetLayout");
    LOAD_DEV(createPipeLayout,     "vkCreatePipelineLayout");
    LOAD_DEV(destroyPipeLayout,    "vkDestroyPipelineLayout");
    LOAD_DEV(createGfxPipes,       "vkCreateGraphicsPipelines");
    LOAD_DEV(createCompPipes,      "vkCreateComputePipelines");
    LOAD_DEV(destroyPipe,          "vkDestroyPipeline");
    LOAD_DEV(createDescPool,       "vkCreateDescriptorPool");
    LOAD_DEV(destroyDescPool,      "vkDestroyDescriptorPool");
    LOAD_DEV(resetDescPool,        "vkResetDescriptorPool");
    LOAD_DEV(allocDescSets,        "vkAllocateDescriptorSets");
    LOAD_DEV(updateDescSets,       "vkUpdateDescriptorSets");
    LOAD_DEV(createCmdPool,        "vkCreateCommandPool");
    LOAD_DEV(destroyCmdPool,       "vkDestroyCommandPool");
    LOAD_DEV(resetCmdPool,         "vkResetCommandPool");
    LOAD_DEV(allocCmdBufs,         "vkAllocateCommandBuffers");
    LOAD_DEV(freeCmdBufs,          "vkFreeCommandBuffers");
    LOAD_DEV(beginCmdBuf,          "vkBeginCommandBuffer");
    LOAD_DEV(endCmdBuf,            "vkEndCommandBuffer");
    LOAD_DEV(resetCmdBuf,          "vkResetCommandBuffer");
    LOAD_DEV(createSem,            "vkCreateSemaphore");
    LOAD_DEV(destroySem,           "vkDestroySemaphore");
    LOAD_DEV(getSemCounter,        "vkGetSemaphoreCounterValue");
    LOAD_DEV(signalSem,            "vkSignalSemaphore");
    LOAD_DEV(waitSems,             "vkWaitSemaphores");
    LOAD_DEV(createFence,          "vkCreateFence");
    LOAD_DEV(destroyFence,         "vkDestroyFence");
    LOAD_DEV(resetFences,          "vkResetFences");
    LOAD_DEV(waitFences,           "vkWaitForFences");
    LOAD_DEV(createQueryPool,      "vkCreateQueryPool");
    LOAD_DEV(destroyQueryPool,     "vkDestroyQueryPool");
    LOAD_DEV(cmdBindPipe,          "vkCmdBindPipeline");
    LOAD_DEV(cmdBindDescSets,      "vkCmdBindDescriptorSets");
    LOAD_DEV(cmdPushConsts,        "vkCmdPushConstants");
    LOAD_DEV(cmdSetViewport,       "vkCmdSetViewport");
    LOAD_DEV(cmdSetScissor,        "vkCmdSetScissor");
    LOAD_DEV(cmdSetBlendConsts,    "vkCmdSetBlendConstants");
    LOAD_DEV(cmdSetStencilRef,     "vkCmdSetStencilReference");
    LOAD_DEV(cmdSetDepthBounds,    "vkCmdSetDepthBounds");
    LOAD_DEV(cmdSetPrimTopo,       "vkCmdSetPrimitiveTopology");
    LOAD_DEV(cmdBindIdxBuf,        "vkCmdBindIndexBuffer");
    LOAD_DEV(cmdBindVtxBufs,       "vkCmdBindVertexBuffers");
    LOAD_DEV(cmdBeginRendering,    "vkCmdBeginRendering");
    LOAD_DEV(cmdEndRendering,      "vkCmdEndRendering");
    LOAD_DEV(cmdDraw,              "vkCmdDraw");
    LOAD_DEV(cmdDrawIndexed,       "vkCmdDrawIndexed");
    LOAD_DEV(cmdDrawIndirect,      "vkCmdDrawIndirect");
    LOAD_DEV(cmdDrawIdxIndirect,   "vkCmdDrawIndexedIndirect");
    LOAD_DEV(cmdDispatch,          "vkCmdDispatch");
    LOAD_DEV(cmdDispatchIndirect,  "vkCmdDispatchIndirect");
    LOAD_DEV(cmdCopyBuf,           "vkCmdCopyBuffer");
    LOAD_DEV(cmdCopyImg,           "vkCmdCopyImage");
    LOAD_DEV(cmdCopyBufToImg,      "vkCmdCopyBufferToImage");
    LOAD_DEV(cmdCopyImgToBuf,      "vkCmdCopyImageToBuffer");
    LOAD_DEV(cmdResolveImg,        "vkCmdResolveImage");
    LOAD_DEV(cmdClearColorImg,     "vkCmdClearColorImage");
    LOAD_DEV(cmdClearDsImg,        "vkCmdClearDepthStencilImage");
    LOAD_DEV(cmdClearAttachments,  "vkCmdClearAttachments");
    LOAD_DEV(cmdPipelineBarrier,   "vkCmdPipelineBarrier");
    LOAD_DEV(cmdFillBuf,           "vkCmdFillBuffer");
    LOAD_DEV(cmdBeginQuery,        "vkCmdBeginQuery");
    LOAD_DEV(cmdEndQuery,          "vkCmdEndQuery");
    LOAD_DEV(cmdResetQueryPool,    "vkCmdResetQueryPool");
    LOAD_DEV(cmdCopyQueryResults,  "vkCmdCopyQueryPoolResults");
    LOAD_DEV(cmdWriteTimestamp,    "vkCmdWriteTimestamp");
    if (vk->hasCondRender) {
        LOAD_DEV(cmdBeginCondRender, "vkCmdBeginConditionalRenderingEXT");
        LOAD_DEV(cmdEndCondRender,   "vkCmdEndConditionalRenderingEXT");
        if (!vk->fn.cmdBeginCondRender || !vk->fn.cmdEndCondRender)
            vk->hasCondRender = 0;
    }
    if (vk->hasXfb) {
        LOAD_DEV(cmdBindXfbBufs, "vkCmdBindTransformFeedbackBuffersEXT");
        LOAD_DEV(cmdBeginXfb,    "vkCmdBeginTransformFeedbackEXT");
        LOAD_DEV(cmdEndXfb,      "vkCmdEndTransformFeedbackEXT");
        if (!vk->fn.cmdBindXfbBufs || !vk->fn.cmdBeginXfb || !vk->fn.cmdEndXfb)
            vk->hasXfb = 0;
    }
    if (vk->hasSampleLocs) {
        LOAD_DEV(cmdSetSampleLocs, "vkCmdSetSampleLocationsEXT");
        if (!vk->fn.cmdSetSampleLocs)
            vk->hasSampleLocs = 0;
    }

    vk->hasDynTopo = (vk->fn.cmdSetPrimTopo != NULL) ? 1 : 0;
    vk->fn.getDeviceQueue(vk->device, vk->queueFamily, 0, &vk->queue);

    vk->hostCoherentMemType = FindMemType(
        vk->memProps, ~0u,
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    vk->deviceLocalMemType = FindMemType(
        vk->memProps, ~0u,
        VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT | VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
            VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);

    /* Create utility command pool/buffer/fence for Present readback */
    VkCommandPoolCreateInfo cpci = {};
    cpci.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    cpci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    cpci.queueFamilyIndex = vk->queueFamily;
    vk->fn.createCmdPool(vk->device, &cpci, NULL, &vk->utilCmdPool);

    VkCommandBufferAllocateInfo cbai = {};
    cbai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    cbai.commandPool = vk->utilCmdPool;
    cbai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cbai.commandBufferCount = 1;
    vk->fn.allocCmdBufs(vk->device, &cbai, &vk->utilCmdBuf);

    VkFenceCreateInfo fci = {};
    fci.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
    vk->fn.createFence(vk->device, &fci, NULL, &vk->utilFence);

    /* Create dummy 256B buffer, 1x1 RGBA8 image, and default sampler */
    VkBufferCreateInfo bci = {};
    bci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    bci.size = 256;
    bci.usage = VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
                VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    if (vk->fn.createBuffer(vk->device, &bci, NULL, &vk->dummyBuf) == VK_SUCCESS) {
        VkMemoryRequirements mr = {};
        vk->fn.getBufMemReqs(vk->device, vk->dummyBuf, &mr);
        VkMemoryAllocateInfo mai = {};
        mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        mai.allocationSize = mr.size;
        mai.memoryTypeIndex = FindMemType(vk->memProps, mr.memoryTypeBits,
                                          VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        if (vk->fn.allocMem(vk->device, &mai, NULL, &vk->dummyBufMem) == VK_SUCCESS)
            vk->fn.bindBufMem(vk->device, vk->dummyBuf, vk->dummyBufMem, 0);
    }

    VkImageCreateInfo ici2 = {};
    ici2.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    ici2.imageType = VK_IMAGE_TYPE_2D;
    ici2.format = VK_FORMAT_R8G8B8A8_UNORM;
    ici2.extent = { 1, 1, 1 };
    ici2.mipLevels = 1;
    ici2.arrayLayers = 1;
    ici2.samples = VK_SAMPLE_COUNT_1_BIT;
    ici2.tiling = VK_IMAGE_TILING_OPTIMAL;
    ici2.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    ici2.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    if (vk->fn.createImage(vk->device, &ici2, NULL, &vk->dummyImg) == VK_SUCCESS) {
        VkMemoryRequirements mr = {};
        vk->fn.getImgMemReqs(vk->device, vk->dummyImg, &mr);
        VkMemoryAllocateInfo mai = {};
        mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        mai.allocationSize = mr.size;
        mai.memoryTypeIndex = FindMemType(vk->memProps, mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        if (vk->fn.allocMem(vk->device, &mai, NULL, &vk->dummyImgMem) == VK_SUCCESS) {
            vk->fn.bindImgMem(vk->device, vk->dummyImg, vk->dummyImgMem, 0);
            VkImageViewCreateInfo ivci = {};
            ivci.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
            ivci.image = vk->dummyImg;
            ivci.viewType = VK_IMAGE_VIEW_TYPE_2D;
            ivci.format = VK_FORMAT_R8G8B8A8_UNORM;
            ivci.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
            vk->fn.createImgView(vk->device, &ivci, NULL, &vk->dummyImgView);
        }
    }

    VkSamplerCreateInfo sci = {};
    sci.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    sci.magFilter = VK_FILTER_LINEAR;
    sci.minFilter = VK_FILTER_LINEAR;
    sci.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
    sci.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sci.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    vk->fn.createSampler(vk->device, &sci, NULL, &vk->dummySampler);

    return vk;
}

extern "C" void A740VkDeviceDestroy(A740VkDevice *vk) {
    if (!vk) return;
    if (vk->device && vk->fn.deviceWaitIdle)
        vk->fn.deviceWaitIdle(vk->device);

    if (vk->device) {
        for (size_t i = 0; i < vk->ownedSamplers.size(); i++) {
            if (vk->ownedSamplers[i] && vk->ownedSamplers[i] != vk->dummySampler)
                vk->fn.destroySampler(vk->device, vk->ownedSamplers[i], NULL);
        }
        if (vk->dummySampler) vk->fn.destroySampler(vk->device, vk->dummySampler, NULL);
        if (vk->dummyImgView) vk->fn.destroyImgView(vk->device, vk->dummyImgView, NULL);
        if (vk->dummyImg) vk->fn.destroyImage(vk->device, vk->dummyImg, NULL);
        if (vk->dummyImgMem) vk->fn.freeMem(vk->device, vk->dummyImgMem, NULL);
        if (vk->dummyBuf) vk->fn.destroyBuffer(vk->device, vk->dummyBuf, NULL);
        if (vk->dummyBufMem) vk->fn.freeMem(vk->device, vk->dummyBufMem, NULL);
        if (vk->utilFence) vk->fn.destroyFence(vk->device, vk->utilFence, NULL);
        if (vk->utilCmdPool) vk->fn.destroyCmdPool(vk->device, vk->utilCmdPool, NULL);
        if (vk->fn.destroyDevice) vk->fn.destroyDevice(vk->device, NULL);
    }
    if (vk->instance && vk->fn.destroyInstance)
        vk->fn.destroyInstance(vk->instance, NULL);
    if (vk->icdModule)
        FreeLibrary(vk->icdModule);
    DeleteCriticalSection(&vk->lock);
    delete vk;
}

/* ============================================================================
 * Heaps & Resources
 * ============================================================================ */

extern "C" A740VkHeap *A740VkHeapCreate(A740VkDevice *vk, uint64_t size, int isPrimary,
                                        uint64_t *outGpuVa, void **outCpuVa) {
    if (!vk || !vk->device) return NULL;
    if (size == 0) size = 4096ULL;
    size = (size + 4095ULL) & ~4095ULL;

    A740VkHeap *hp = new (std::nothrow) A740VkHeap();
    if (!hp) return NULL;
    memset(hp, 0, sizeof(*hp));
    hp->size = size;
    hp->isPrimary = isPrimary;

    VkBufferCreateInfo bci = {};
    bci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    bci.size = size;
    bci.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT |
                VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
                VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT |
                VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT | VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT |
                VK_BUFFER_USAGE_STORAGE_TEXEL_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
    bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;

    if (vk->fn.createBuffer(vk->device, &bci, NULL, &hp->buf) != VK_SUCCESS) {
        delete hp;
        return NULL;
    }

    VkMemoryRequirements mr = {};
    vk->fn.getBufMemReqs(vk->device, hp->buf, &mr);

    VkMemoryAllocateFlagsInfo mafi = {};
    mafi.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO;
    mafi.flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT;

    VkMemoryAllocateInfo mai = {};
    mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    mai.pNext = &mafi;
    mai.allocationSize = mr.size;
    mai.memoryTypeIndex = FindMemType(
        vk->memProps, mr.memoryTypeBits,
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);

    if (vk->fn.allocMem(vk->device, &mai, NULL, &hp->mem) != VK_SUCCESS) {
        vk->fn.destroyBuffer(vk->device, hp->buf, NULL);
        delete hp;
        return NULL;
    }

    if (vk->fn.bindBufMem(vk->device, hp->buf, hp->mem, 0) != VK_SUCCESS) {
        vk->fn.freeMem(vk->device, hp->mem, NULL);
        vk->fn.destroyBuffer(vk->device, hp->buf, NULL);
        delete hp;
        return NULL;
    }

    if (vk->fn.mapMem(vk->device, hp->mem, 0, VK_WHOLE_SIZE, 0, &hp->cpuVa) != VK_SUCCESS) {
        hp->cpuVa = NULL;
    }

    if (vk->fn.getBufDevAddr) {
        VkBufferDeviceAddressInfo bdai = {};
        bdai.sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO;
        bdai.buffer = hp->buf;
        hp->gpuVa = vk->fn.getBufDevAddr(vk->device, &bdai);
    }
    if (hp->gpuVa == 0) {
        hp->gpuVa = (uint64_t)(uintptr_t)hp->cpuVa;
    }

    EnterCriticalSection(&vk->lock);
    vk->heaps.push_back(hp);
    LeaveCriticalSection(&vk->lock);

    if (outGpuVa) *outGpuVa = hp->gpuVa;
    if (outCpuVa) *outCpuVa = hp->cpuVa;
    return hp;
}

extern "C" void A740VkHeapDestroy(A740VkDevice *vk, A740VkHeap *hp) {
    if (!vk || !hp) return;
    EnterCriticalSection(&vk->lock);
    auto it = std::find(vk->heaps.begin(), vk->heaps.end(), hp);
    if (it != vk->heaps.end()) vk->heaps.erase(it);
    LeaveCriticalSection(&vk->lock);

    if (hp->cpuVa && hp->mem) vk->fn.unmapMem(vk->device, hp->mem);
    if (hp->buf) vk->fn.destroyBuffer(vk->device, hp->buf, NULL);
    if (hp->mem) vk->fn.freeMem(vk->device, hp->mem, NULL);
    delete hp;
}

extern "C" A740VkResource *A740VkResourceCreate(A740VkDevice *vk, A740VkHeap *hp,
                                                const D3D12DDIARG_CREATERESOURCE_0003 *desc,
                                                uint64_t heapOffset, uint32_t rowPitch,
                                                void *primaryCpuVa, uint32_t primaryPitch) {
    if (!vk || !desc) return NULL;
    A740VkResource *res = new (std::nothrow) A740VkResource();
    if (!res) return NULL;
    res->heap = hp;
    res->heapOffset = heapOffset;
    res->type = desc->ResourceType;
    res->format = desc->Format;
    res->vkFormat = A740VkFormatFromDxgi(desc->Format);
    res->width = desc->Width ? desc->Width : 1ULL;
    res->height = desc->Height ? desc->Height : 1U;
    res->depthOrArray = desc->DepthOrArraySize ? desc->DepthOrArraySize : 1U;
    res->mipLevels = desc->MipLevels ? desc->MipLevels : 1U;
    res->sampleCount = desc->SampleDesc.Count ? desc->SampleDesc.Count : 1U;
    res->rowPitch = rowPitch;
    res->buf = VK_NULL_HANDLE;
    res->image = VK_NULL_HANDLE;
    res->ownMem = VK_NULL_HANDLE;
    res->layout = VK_IMAGE_LAYOUT_UNDEFINED;
    res->aspect = VK_IMAGE_ASPECT_COLOR_BIT;
    res->primaryCpuVa = primaryCpuVa;
    res->primaryPitch = primaryPitch;
    res->zeroCopyScanout = 0;
    res->readbackBuf = VK_NULL_HANDLE;
    res->readbackMem = VK_NULL_HANDLE;
    res->readbackCpu = NULL;
    res->readbackSize = 0;

    if (desc->ResourceType == D3D12DDI_RT_BUFFER) {
        if (hp) res->buf = hp->buf;
        return res;
    }

    int isDepth = A740VkFormatIsDepth(desc->Format);
    res->aspect = isDepth
        ? (A740VkFormatHasStencil(desc->Format)
               ? (VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT)
               : VK_IMAGE_ASPECT_DEPTH_BIT)
        : VK_IMAGE_ASPECT_COLOR_BIT;

    VkImageCreateInfo ici = {};
    ici.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    ici.flags = VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
    if (desc->ResourceType == D3D12DDI_RT_TEXTURE1D) {
        ici.imageType = VK_IMAGE_TYPE_1D;
        ici.extent = { (uint32_t)res->width, 1, 1 };
        ici.arrayLayers = res->depthOrArray;
    } else if (desc->ResourceType == D3D12DDI_RT_TEXTURE3D) {
        ici.imageType = VK_IMAGE_TYPE_3D;
        ici.extent = { (uint32_t)res->width, res->height, res->depthOrArray };
        ici.arrayLayers = 1;
    } else {
        ici.imageType = VK_IMAGE_TYPE_2D;
        ici.extent = { (uint32_t)res->width, res->height, 1 };
        ici.arrayLayers = res->depthOrArray;
        if (res->depthOrArray >= 6u && res->width == res->height)
            ici.flags |= VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT;
    }
    ici.format = (res->vkFormat != VK_FORMAT_UNDEFINED) ? res->vkFormat : VK_FORMAT_R8G8B8A8_UNORM;
    ici.mipLevels = res->mipLevels;
    ici.samples = (VkSampleCountFlagBits)res->sampleCount;
    ici.tiling = VK_IMAGE_TILING_OPTIMAL;
    ici.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;

    VkImageUsageFlags usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                              VK_IMAGE_USAGE_SAMPLED_BIT;
    if (isDepth) {
        usage |= VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
    } else {
        if (A740VkFormatBlockDim(desc->Format) == 1u) {
            usage |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
            if (desc->Format != DXGI_FORMAT_R8G8B8A8_UNORM_SRGB &&
                desc->Format != DXGI_FORMAT_B8G8R8A8_UNORM_SRGB &&
                desc->Format != DXGI_FORMAT_B8G8R8X8_UNORM_SRGB &&
                desc->Format != DXGI_FORMAT_B8G8R8X8_UNORM) {
                usage |= VK_IMAGE_USAGE_STORAGE_BIT;
            }
        }
    }
    ici.usage = usage;

    if (vk->fn.createImage(vk->device, &ici, NULL, &res->image) != VK_SUCCESS) {
        /* Retry without STORAGE_BIT / MUTABLE if format is restrictive */
        ici.usage &= ~VK_IMAGE_USAGE_STORAGE_BIT;
        ici.flags &= ~VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
        if (vk->fn.createImage(vk->device, &ici, NULL, &res->image) != VK_SUCCESS) {
            res->image = VK_NULL_HANDLE;
            return res;
        }
    }

    VkMemoryRequirements mr = {};
    vk->fn.getImgMemReqs(vk->device, res->image, &mr);
    VkMemoryAllocateInfo mai = {};
    mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    mai.allocationSize = mr.size;
    mai.memoryTypeIndex = FindMemType(vk->memProps, mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (vk->fn.allocMem(vk->device, &mai, NULL, &res->ownMem) == VK_SUCCESS) {
        vk->fn.bindImgMem(vk->device, res->image, res->ownMem, 0);
    }

    /* Primary/scanout surfaces:
     *   - Zero-copy path (standard): when hp->isPrimary, hp->buf IS the WDDM scanout GEM BO
     *     (registered via TOPAZGPU_NR_GEM_BY_IOVA -> pfnAllocateCb). Alias it directly so Present
     *     performs ONE pure GPU DMA vkCmdCopyImageToBuffer with ZERO CPU memcpy and ZERO extra RAM!
     *   - Fallback path: if hp->isPrimary is false (non-KMD/mock), allocate host staging readback. */
    if (hp && hp->isPrimary && hp->buf && primaryPitch > 0) {
        res->zeroCopyScanout = 1;
        res->readbackBuf = hp->buf;
        res->readbackSize = hp->size;
    } else if (primaryCpuVa && primaryPitch > 0) {
        uint64_t rbSz = (uint64_t)primaryPitch * res->height;
        rbSz = (rbSz + 4095ULL) & ~4095ULL;
        VkBufferCreateInfo rbci = {};
        rbci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        rbci.size = rbSz;
        rbci.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        if (vk->fn.createBuffer(vk->device, &rbci, NULL, &res->readbackBuf) == VK_SUCCESS) {
            VkMemoryRequirements rmr = {};
            vk->fn.getBufMemReqs(vk->device, res->readbackBuf, &rmr);
            VkMemoryAllocateInfo rmai = {};
            rmai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
            rmai.allocationSize = rmr.size;
            rmai.memoryTypeIndex = FindMemType(
                vk->memProps, rmr.memoryTypeBits,
                VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
            if (vk->fn.allocMem(vk->device, &rmai, NULL, &res->readbackMem) == VK_SUCCESS) {
                vk->fn.bindBufMem(vk->device, res->readbackBuf, res->readbackMem, 0);
                vk->fn.mapMem(vk->device, res->readbackMem, 0, VK_WHOLE_SIZE, 0, &res->readbackCpu);
                res->readbackSize = rbSz;
            }
        }
    }
    return res;
}

extern "C" void A740VkResourceDestroy(A740VkDevice *vk, A740VkResource *res) {
    if (!vk || !res) return;
    for (size_t i = 0; i < res->ownedViews.size(); i++)
        vk->fn.destroyImgView(vk->device, res->ownedViews[i], NULL);
    for (size_t i = 0; i < res->ownedBufViews.size(); i++)
        vk->fn.destroyBufView(vk->device, res->ownedBufViews[i], NULL);
    if (!res->zeroCopyScanout) {
        if (res->readbackCpu && res->readbackMem) vk->fn.unmapMem(vk->device, res->readbackMem);
        if (res->readbackBuf) vk->fn.destroyBuffer(vk->device, res->readbackBuf, NULL);
        if (res->readbackMem) vk->fn.freeMem(vk->device, res->readbackMem, NULL);
    }
    if (res->image) vk->fn.destroyImage(vk->device, res->image, NULL);
    if (res->ownMem) vk->fn.freeMem(vk->device, res->ownMem, NULL);
    delete res;
}

extern "C" uint64_t A740VkResourceGetGpuVa(const A740VkResource *res) {
    if (!res || !res->heap) return 0ULL;
    return res->heap->gpuVa + res->heapOffset;
}

extern "C" void A740VkRegisterDescHeap(A740VkDevice *vk, uint64_t gpuBase, void *cpuBase,
                                       uint32_t count, uint32_t stride) {
    if (!vk || !gpuBase) return;
    EnterCriticalSection(&vk->lock);
    A740VkDescHeapReg r = { gpuBase, cpuBase, count, stride };
    vk->descHeaps.push_back(r);
    LeaveCriticalSection(&vk->lock);
}

extern "C" void A740VkUnregisterDescHeap(A740VkDevice *vk, uint64_t gpuBase) {
    if (!vk || !gpuBase) return;
    EnterCriticalSection(&vk->lock);
    for (size_t i = 0; i < vk->descHeaps.size(); i++) {
        if (vk->descHeaps[i].gpuBase == gpuBase) {
            vk->descHeaps.erase(vk->descHeaps.begin() + (ptrdiff_t)i);
            break;
        }
    }
    LeaveCriticalSection(&vk->lock);
}

/* ============================================================================
 * Descriptor Creation (SRV, UAV, CBV, RTV, DSV, Sampler)
 * ============================================================================ */

static VkComponentSwizzle ToVkSwizzle(uint32_t c) {
    switch (c & 0x7u) {
    case 0: return VK_COMPONENT_SWIZZLE_R;
    case 1: return VK_COMPONENT_SWIZZLE_G;
    case 2: return VK_COMPONENT_SWIZZLE_B;
    case 3: return VK_COMPONENT_SWIZZLE_A;
    case 4: return VK_COMPONENT_SWIZZLE_ZERO;
    case 5: return VK_COMPONENT_SWIZZLE_ONE;
    default: return VK_COMPONENT_SWIZZLE_IDENTITY;
    }
}

static VkImageView CreateImgViewForRes(A740VkDevice *vk, A740VkResource *res,
                                       DXGI_FORMAT viewFmt, VkImageViewType vt,
                                       uint32_t baseMip, uint32_t mipCount,
                                       uint32_t baseLayer, uint32_t layerCount,
                                       uint32_t compMapping, int isDepthView) {
    if (!vk || !res || !res->image) return VK_NULL_HANDLE;
    VkFormat vf = A740VkFormatFromDxgi(viewFmt != DXGI_FORMAT_UNKNOWN ? viewFmt : res->format);
    if (vf == VK_FORMAT_UNDEFINED) vf = res->vkFormat;
    if (vf == VK_FORMAT_UNDEFINED) vf = VK_FORMAT_R8G8B8A8_UNORM;

    VkImageViewCreateInfo ivci = {};
    ivci.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    ivci.image = res->image;
    ivci.viewType = vt;
    ivci.format = vf;
    if (compMapping != 0) {
        ivci.components.r = ToVkSwizzle(compMapping >> 0);
        ivci.components.g = ToVkSwizzle(compMapping >> 3);
        ivci.components.b = ToVkSwizzle(compMapping >> 6);
        ivci.components.a = ToVkSwizzle(compMapping >> 9);
    }
    if (isDepthView) {
        ivci.subresourceRange.aspectMask = res->aspect;
    } else if (A740VkFormatIsDepth(res->format)) {
        ivci.subresourceRange.aspectMask =
            (viewFmt == DXGI_FORMAT_X24_TYPELESS_G8_UINT || viewFmt == DXGI_FORMAT_X32_TYPELESS_G8X24_UINT)
                ? VK_IMAGE_ASPECT_STENCIL_BIT
                : VK_IMAGE_ASPECT_DEPTH_BIT;
    } else {
        ivci.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    }
    ivci.subresourceRange.baseMipLevel = baseMip;
    ivci.subresourceRange.levelCount = (mipCount == 0 || mipCount == ~0u) ? VK_REMAINING_MIP_LEVELS : mipCount;
    ivci.subresourceRange.baseArrayLayer = baseLayer;
    ivci.subresourceRange.layerCount = (layerCount == 0 || layerCount == ~0u) ? VK_REMAINING_ARRAY_LAYERS : layerCount;

    VkImageView iv = VK_NULL_HANDLE;
    if (vk->fn.createImgView(vk->device, &ivci, NULL, &iv) == VK_SUCCESS) {
        res->ownedViews.push_back(iv);
        return iv;
    }
    return VK_NULL_HANDLE;
}

extern "C" void A740VkInitSrv(A740VkDevice *vk, A740VkResource *res,
                              const D3D12DDIARG_CREATE_SHADER_RESOURCE_VIEW_0002 *args,
                              A740VkDescriptor *out) {
    memset(out, 0, sizeof(*out));
    if (!vk || !args) return;
    out->res = res;
    out->format = args->Format;
    if (!res) return;

    if (args->ResourceDimension == D3D12DDI_RD_BUFFER) {
        uint64_t stride = args->Buffer.StructureByteStride
            ? (uint64_t)args->Buffer.StructureByteStride
            : (uint64_t)(args->Format != DXGI_FORMAT_UNKNOWN ? A740VkFormatBlockSize(args->Format) : 4u);
        uint64_t off = res->heapOffset + args->Buffer.FirstElement * stride;
        uint64_t sz  = (uint64_t)args->Buffer.NumElements * stride;
        out->buffer = res->buf;
        out->byteOffset = off;
        out->byteSize = sz ? sz : VK_WHOLE_SIZE;
        out->gpuVa = res->heap ? (res->heap->gpuVa + off) : 0;

        if (args->Buffer.StructureByteStride == 0 && args->Format != DXGI_FORMAT_UNKNOWN &&
            args->Format != DXGI_FORMAT_R32_TYPELESS && res->buf) {
            VkBufferViewCreateInfo bvci = {};
            bvci.sType = VK_STRUCTURE_TYPE_BUFFER_VIEW_CREATE_INFO;
            bvci.buffer = res->buf;
            bvci.format = A740VkFormatFromDxgi(args->Format);
            bvci.offset = off;
            bvci.range = sz ? sz : VK_WHOLE_SIZE;
            if (vk->fn.createBufView(vk->device, &bvci, NULL, &out->bufferView) == VK_SUCCESS) {
                res->ownedBufViews.push_back(out->bufferView);
                out->kind = A740_VK_DESC_SRV_TEXEL;
                return;
            }
        }
        out->kind = A740_VK_DESC_SRV_BUFFER;
        return;
    }

    VkImageViewType vt = VK_IMAGE_VIEW_TYPE_2D;
    uint32_t baseMip = 0, mipCnt = ~0u, baseLayer = 0, layerCnt = ~0u;
    switch (args->ResourceDimension) {
    case D3D12DDI_RD_TEXTURE1D:
        vt = (res->depthOrArray > 1u) ? VK_IMAGE_VIEW_TYPE_1D_ARRAY : VK_IMAGE_VIEW_TYPE_1D;
        baseMip = args->Tex1D.MostDetailedMip;
        mipCnt = args->Tex1D.MipLevels;
        baseLayer = args->Tex1D.FirstArraySlice;
        layerCnt = args->Tex1D.ArraySize;
        break;
    case D3D12DDI_RD_TEXTURE3D:
        vt = VK_IMAGE_VIEW_TYPE_3D;
        baseMip = args->Tex3D.MostDetailedMip;
        mipCnt = args->Tex3D.MipLevels;
        layerCnt = 1;
        break;
    case D3D12DDI_RD_TEXTURECUBE:
        vt = (args->TexCube.NumCubes > 1u) ? VK_IMAGE_VIEW_TYPE_CUBE_ARRAY : VK_IMAGE_VIEW_TYPE_CUBE;
        baseMip = args->TexCube.MostDetailedMip;
        mipCnt = args->TexCube.MipLevels;
        baseLayer = args->TexCube.First2DArrayFace;
        layerCnt = (args->TexCube.NumCubes ? args->TexCube.NumCubes : 1u) * 6u;
        break;
    case D3D12DDI_RD_TEXTURE2D:
    default:
        vt = (args->Tex2D.ArraySize > 1u || res->depthOrArray > 1u)
            ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D;
        baseMip = args->Tex2D.MostDetailedMip;
        mipCnt = args->Tex2D.MipLevels;
        baseLayer = args->Tex2D.FirstArraySlice;
        layerCnt = args->Tex2D.ArraySize;
        break;
    }
    out->kind = A740_VK_DESC_SRV_IMAGE;
    out->width = (uint32_t)res->width;
    out->height = res->height;
    out->imageView = CreateImgViewForRes(vk, res, args->Format, vt, baseMip, mipCnt,
                                         baseLayer, layerCnt, args->Shader4ComponentMapping, 0);
}

extern "C" void A740VkInitUav(A740VkDevice *vk, A740VkResource *res,
                              const D3D12DDIARG_CREATE_UNORDERED_ACCESS_VIEW_0002 *args,
                              A740VkDescriptor *out) {
    memset(out, 0, sizeof(*out));
    if (!vk || !args || !res) return;
    out->res = res;
    out->format = args->Format;

    if (args->ResourceDimension == D3D12DDI_RD_BUFFER) {
        uint64_t stride = args->Buffer.StructureByteStride
            ? (uint64_t)args->Buffer.StructureByteStride
            : (uint64_t)(args->Format != DXGI_FORMAT_UNKNOWN ? A740VkFormatBlockSize(args->Format) : 4u);
        uint64_t off = res->heapOffset + args->Buffer.FirstElement * stride;
        uint64_t sz  = (uint64_t)args->Buffer.NumElements * stride;
        out->buffer = res->buf;
        out->byteOffset = off;
        out->byteSize = sz ? sz : VK_WHOLE_SIZE;
        out->gpuVa = res->heap ? (res->heap->gpuVa + off) : 0;

        if (args->Buffer.StructureByteStride == 0 && args->Format != DXGI_FORMAT_UNKNOWN &&
            args->Format != DXGI_FORMAT_R32_TYPELESS && res->buf) {
            VkBufferViewCreateInfo bvci = {};
            bvci.sType = VK_STRUCTURE_TYPE_BUFFER_VIEW_CREATE_INFO;
            bvci.buffer = res->buf;
            bvci.format = A740VkFormatFromDxgi(args->Format);
            bvci.offset = off;
            bvci.range = sz ? sz : VK_WHOLE_SIZE;
            if (vk->fn.createBufView(vk->device, &bvci, NULL, &out->bufferView) == VK_SUCCESS) {
                res->ownedBufViews.push_back(out->bufferView);
                out->kind = A740_VK_DESC_UAV_TEXEL;
                return;
            }
        }
        out->kind = A740_VK_DESC_UAV_BUFFER;
        return;
    }

    VkImageViewType vt = VK_IMAGE_VIEW_TYPE_2D;
    uint32_t mip = 0, baseLayer = 0, layerCnt = 1;
    if (args->ResourceDimension == D3D12DDI_RD_TEXTURE1D) {
        vt = (args->Tex1D.ArraySize > 1u) ? VK_IMAGE_VIEW_TYPE_1D_ARRAY : VK_IMAGE_VIEW_TYPE_1D;
        mip = args->Tex1D.MipSlice;
        baseLayer = args->Tex1D.FirstArraySlice;
        layerCnt = args->Tex1D.ArraySize ? args->Tex1D.ArraySize : 1u;
    } else if (args->ResourceDimension == D3D12DDI_RD_TEXTURE3D) {
        vt = VK_IMAGE_VIEW_TYPE_3D;
        mip = args->Tex3D.MipSlice;
    } else {
        vt = (args->Tex2D.ArraySize > 1u) ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D;
        mip = args->Tex2D.MipSlice;
        baseLayer = args->Tex2D.FirstArraySlice;
        layerCnt = args->Tex2D.ArraySize ? args->Tex2D.ArraySize : 1u;
    }
    out->kind = A740_VK_DESC_UAV_IMAGE;
    out->width = (uint32_t)res->width;
    out->height = res->height;
    out->imageView = CreateImgViewForRes(vk, res, args->Format, vt, mip, 1, baseLayer, layerCnt, 0, 0);
}

extern "C" void A740VkInitCbv(A740VkDevice *vk,
                              const D3D12DDI_CONSTANT_BUFFER_VIEW_DESC *args,
                              A740VkDescriptor *out) {
    memset(out, 0, sizeof(*out));
    if (!vk || !args) return;
    out->kind = A740_VK_DESC_CBV;
    out->gpuVa = args->BufferLocation;
    out->byteSize = args->SizeInBytes;
    VkBuffer buf = VK_NULL_HANDLE;
    uint64_t off = 0, avail = 0;
    if (ResolveGpuVa(vk, args->BufferLocation, &buf, &off, &avail)) {
        out->buffer = buf;
        out->byteOffset = off;
        if (out->byteSize == 0 || out->byteSize > avail) out->byteSize = avail;
    }
}

extern "C" void A740VkInitRtv(A740VkDevice *vk, A740VkResource *res,
                              const D3D12DDIARG_CREATE_RENDER_TARGET_VIEW_0002 *args,
                              A740VkDescriptor *out) {
    memset(out, 0, sizeof(*out));
    if (!vk || !args || !res) return;
    out->kind = A740_VK_DESC_RTV;
    out->res = res;
    out->format = (args->Format != DXGI_FORMAT_UNKNOWN) ? args->Format : res->format;
    out->width = (uint32_t)res->width;
    out->height = res->height;
    out->pitch = res->rowPitch;
    out->bpp = A740VkFormatBlockSize(out->format);
    out->cpuVa = res->primaryCpuVa;

    uint32_t mip = 0, baseLayer = 0, layerCnt = 1;
    VkImageViewType vt = VK_IMAGE_VIEW_TYPE_2D;
    if (args->ResourceDimension == D3D12DDI_RD_TEXTURE2D) {
        mip = args->Tex2D.MipSlice;
        baseLayer = args->Tex2D.FirstArraySlice;
        layerCnt = args->Tex2D.ArraySize ? args->Tex2D.ArraySize : 1u;
        if (layerCnt > 1u) vt = VK_IMAGE_VIEW_TYPE_2D_ARRAY;
    } else if (args->ResourceDimension == D3D12DDI_RD_TEXTURE1D) {
        vt = (args->Tex1D.ArraySize > 1u) ? VK_IMAGE_VIEW_TYPE_1D_ARRAY : VK_IMAGE_VIEW_TYPE_1D;
        mip = args->Tex1D.MipSlice;
        baseLayer = args->Tex1D.FirstArraySlice;
        layerCnt = args->Tex1D.ArraySize ? args->Tex1D.ArraySize : 1u;
    }
    out->mipLevel = mip;
    out->arraySlice = baseLayer;
    out->width = (uint32_t)std::max<uint64_t>(1ULL, res->width >> mip);
    out->height = std::max<uint32_t>(1U, res->height >> mip);
    out->imageView = CreateImgViewForRes(vk, res, out->format, vt, mip, 1, baseLayer, layerCnt, 0, 0);
}

extern "C" void A740VkInitDsv(A740VkDevice *vk, A740VkResource *res,
                              const D3D12DDIARG_CREATE_DEPTH_STENCIL_VIEW *args,
                              A740VkDescriptor *out) {
    memset(out, 0, sizeof(*out));
    if (!vk || !args || !res) return;
    out->kind = A740_VK_DESC_DSV;
    out->res = res;
    out->format = (args->Format != DXGI_FORMAT_UNKNOWN) ? args->Format : res->format;
    uint32_t mip = 0, baseLayer = 0, layerCnt = 1;
    VkImageViewType vt = VK_IMAGE_VIEW_TYPE_2D;
    if (args->ResourceDimension == D3D12DDI_RD_TEXTURE2D) {
        mip = args->Tex2D.MipSlice;
        baseLayer = args->Tex2D.FirstArraySlice;
        layerCnt = args->Tex2D.ArraySize ? args->Tex2D.ArraySize : 1u;
        if (layerCnt > 1u) vt = VK_IMAGE_VIEW_TYPE_2D_ARRAY;
    }
    out->mipLevel = mip;
    out->arraySlice = baseLayer;
    out->width = (uint32_t)std::max<uint64_t>(1ULL, res->width >> mip);
    out->height = std::max<uint32_t>(1U, res->height >> mip);
    out->imageView = CreateImgViewForRes(vk, res, out->format, vt, mip, 1, baseLayer, layerCnt, 0, 1);
}

extern "C" void A740VkInitSampler(A740VkDevice *vk,
                                  const D3D12DDIARG_CREATE_SAMPLER *args,
                                  A740VkDescriptor *out) {
    memset(out, 0, sizeof(*out));
    if (!vk || !args || !args->pSamplerDesc) return;
    const D3D12DDI_SAMPLER_DESC *s = args->pSamplerDesc;
    VkBorderColor bc = VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK;
    if (s->BorderColor[3] > 0.5f) {
        bc = (s->BorderColor[0] > 0.5f) ? VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE : VK_BORDER_COLOR_FLOAT_OPAQUE_BLACK;
    }
    VkSampler samp = CreateVkSamplerFromParams(vk, s->Filter, s->AddressU, s->AddressV, s->AddressW,
                                               s->MipLODBias, s->MaxAnisotropy, s->ComparisonFunc,
                                               bc, s->MinLOD, s->MaxLOD);
    if (samp && samp != vk->dummySampler) {
        EnterCriticalSection(&vk->lock);
        vk->ownedSamplers.push_back(samp);
        LeaveCriticalSection(&vk->lock);
    }
    out->kind = A740_VK_DESC_SAMPLER;
    out->sampler = samp;
}

/* ============================================================================
 * Root Signature -> Vulkan Descriptor Set Layouts & Pipeline Layout
 * ============================================================================ */

extern "C" A740VkRootSig *A740VkRootSigCreate(A740VkDevice *vk,
                                              const D3D12DDIARG_CREATE_ROOT_SIGNATURE_0013 *args) {
    if (!vk || !args || !args->pRootSignature_1_1) return NULL;
    const D3D12DDI_ROOT_SIGNATURE_0013 *rsDesc = args->pRootSignature_1_1;

    A740VkRootSig *rs = new (std::nothrow) A740VkRootSig();
    if (!rs) return NULL;
    rs->pipeLayout = VK_NULL_HANDLE;
    rs->pushConstWords = 0;
    rs->zeroPushWordIdx = 0;
    rs->hasBindless = 0;

    std::vector<VkDescriptorSetLayoutBinding> set0Bindings;
    std::vector<VkDescriptorBindingFlags> set0Flags;
    uint32_t nextSet0Binding = 0;

    /* Per-table set layouts (Set 1..7; overflow into Set 1 if >7 tables) */
    uint32_t tableCount = 0;
    for (UINT i = 0; i < rsDesc->NumParameters; i++) {
        if (rsDesc->pRootParameters[i].ParameterType == D3D12DDI_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE)
            tableCount++;
    }
    uint32_t numTableSets = tableCount > 7u ? 7u : tableCount;
    std::vector<std::vector<VkDescriptorSetLayoutBinding>> tableBindings(numTableSets);
    std::vector<std::vector<VkDescriptorBindingFlags>> tableFlags(numTableSets);
    std::vector<uint32_t> nextTableBinding(numTableSets, 0);

    uint32_t curTableIdx = 0;
    rs->params.resize(rsDesc->NumParameters);
    for (UINT i = 0; i < rsDesc->NumParameters; i++) {
        const D3D12DDI_ROOT_PARAMETER_0013 &p = rsDesc->pRootParameters[i];
        A740VkRootParamMap &pm = rs->params[i];
        pm.type = p.ParameterType;
        pm.visibility = p.ShaderVisibility;
        pm.shaderReg = 0;
        pm.regSpace = 0;
        pm.num32BitVals = 0;
        pm.pushWordOffset = 0;
        pm.set0Binding = ~0u;
        pm.tableSetIdx = ~0u;

        if (p.ParameterType == D3D12DDI_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS) {
            pm.shaderReg = p.Constants.ShaderRegister;
            pm.regSpace = p.Constants.RegisterSpace;
            pm.num32BitVals = p.Constants.Num32BitValues;
            pm.pushWordOffset = rs->pushConstWords;
            rs->pushConstWords += pm.num32BitVals;
        } else if (p.ParameterType == D3D12DDI_ROOT_PARAMETER_TYPE_CBV ||
                   p.ParameterType == D3D12DDI_ROOT_PARAMETER_TYPE_SRV ||
                   p.ParameterType == D3D12DDI_ROOT_PARAMETER_TYPE_UAV) {
            pm.shaderReg = p.Descriptor.ShaderRegister;
            pm.regSpace = p.Descriptor.RegisterSpace;
            pm.set0Binding = nextSet0Binding++;
            VkDescriptorSetLayoutBinding b = {};
            b.binding = pm.set0Binding;
            b.descriptorType = (p.ParameterType == D3D12DDI_ROOT_PARAMETER_TYPE_CBV)
                ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            b.descriptorCount = 1;
            b.stageFlags = VK_SHADER_STAGE_ALL;
            set0Bindings.push_back(b);
            set0Flags.push_back(VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT);
        } else if (p.ParameterType == D3D12DDI_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE) {
            uint32_t tSet = (curTableIdx < numTableSets) ? curTableIdx : 0u;
            curTableIdx++;
            pm.tableSetIdx = 1u + tSet;
            uint32_t runningOff = 0;

            for (UINT r = 0; r < p.DescriptorTable.NumDescriptorRanges; r++) {
                const D3D12DDI_DESCRIPTOR_RANGE_0013 &dr = p.DescriptorTable.pDescriptorRanges[r];
                A740VkDescRangeMap rm = {};
                rm.type = dr.RangeType;
                rm.baseReg = dr.BaseShaderRegister;
                rm.regSpace = dr.RegisterSpace;
                rm.numDescs = dr.NumDescriptors;
                rm.offsetInTable = (dr.OffsetInDescriptorsFromTableStart == ~0u)
                    ? runningOff : dr.OffsetInDescriptorsFromTableStart;
                rm.setIdx = pm.tableSetIdx;
                rm.useBindless = (dr.NumDescriptors == ~0u || dr.NumDescriptors > 64u) ? 1 : 0;
                rm.vkDescCount = rm.useBindless
                    ? (dr.NumDescriptors == ~0u ? 4096u : std::min<uint32_t>(dr.NumDescriptors, 4096u))
                    : dr.NumDescriptors;
                if (rm.vkDescCount == 0) rm.vkDescCount = 1;
                if (rm.useBindless) rs->hasBindless = 1;
                rm.bindingBase = nextTableBinding[tSet];

                if (rm.useBindless) {
                    if (dr.RangeType == D3D12DDI_DESCRIPTOR_RANGE_TYPE_SRV ||
                        dr.RangeType == D3D12DDI_DESCRIPTOR_RANGE_TYPE_UAV) {
                        VkDescriptorType dt[3] = {
                            (dr.RangeType == D3D12DDI_DESCRIPTOR_RANGE_TYPE_SRV)
                                ? VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE : VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
                            VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                            (dr.RangeType == D3D12DDI_DESCRIPTOR_RANGE_TYPE_SRV)
                                ? VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER : VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER
                        };
                        for (int k = 0; k < 3; k++) {
                            VkDescriptorSetLayoutBinding b = {};
                            b.binding = nextTableBinding[tSet]++;
                            b.descriptorType = dt[k];
                            b.descriptorCount = rm.vkDescCount;
                            b.stageFlags = VK_SHADER_STAGE_ALL;
                            tableBindings[tSet].push_back(b);
                            tableFlags[tSet].push_back(VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT);
                        }
                    } else {
                        VkDescriptorSetLayoutBinding b = {};
                        b.binding = nextTableBinding[tSet]++;
                        b.descriptorType = (dr.RangeType == D3D12DDI_DESCRIPTOR_RANGE_TYPE_CBV)
                            ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER : VK_DESCRIPTOR_TYPE_SAMPLER;
                        b.descriptorCount = rm.vkDescCount;
                        b.stageFlags = VK_SHADER_STAGE_ALL;
                        tableBindings[tSet].push_back(b);
                        tableFlags[tSet].push_back(VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT);
                    }
                } else {
                    for (uint32_t s = 0; s < rm.vkDescCount; s++) {
                        if (dr.RangeType == D3D12DDI_DESCRIPTOR_RANGE_TYPE_SRV ||
                            dr.RangeType == D3D12DDI_DESCRIPTOR_RANGE_TYPE_UAV) {
                            VkDescriptorType dt[3] = {
                                (dr.RangeType == D3D12DDI_DESCRIPTOR_RANGE_TYPE_SRV)
                                    ? VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE : VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
                                VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                                (dr.RangeType == D3D12DDI_DESCRIPTOR_RANGE_TYPE_SRV)
                                    ? VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER : VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER
                            };
                            for (int k = 0; k < 3; k++) {
                                VkDescriptorSetLayoutBinding b = {};
                                b.binding = nextTableBinding[tSet]++;
                                b.descriptorType = dt[k];
                                b.descriptorCount = 1;
                                b.stageFlags = VK_SHADER_STAGE_ALL;
                                tableBindings[tSet].push_back(b);
                                tableFlags[tSet].push_back(VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT);
                            }
                        } else {
                            VkDescriptorSetLayoutBinding b = {};
                            b.binding = nextTableBinding[tSet]++;
                            b.descriptorType = (dr.RangeType == D3D12DDI_DESCRIPTOR_RANGE_TYPE_CBV)
                                ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER : VK_DESCRIPTOR_TYPE_SAMPLER;
                            b.descriptorCount = 1;
                            b.stageFlags = VK_SHADER_STAGE_ALL;
                            tableBindings[tSet].push_back(b);
                            tableFlags[tSet].push_back(VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT);
                        }
                    }
                }
                pm.ranges.push_back(rm);
                if (dr.NumDescriptors != ~0u)
                    runningOff = rm.offsetInTable + dr.NumDescriptors;
            }
        }
    }

    /* Static Samplers -> Set 0 with immutable samplers */
    rs->staticSamplers.resize(rsDesc->NumStaticSamplers);
    for (UINT i = 0; i < rsDesc->NumStaticSamplers; i++) {
        const D3D12DDI_STATIC_SAMPLER &ss = rsDesc->pStaticSamplers[i];
        VkBorderColor bc = VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK;
        if (ss.BorderColor == D3D12DDI_STATIC_BORDER_COLOR_OPAQUE_BLACK)
            bc = VK_BORDER_COLOR_FLOAT_OPAQUE_BLACK;
        else if (ss.BorderColor == D3D12DDI_STATIC_BORDER_COLOR_OPAQUE_WHITE)
            bc = VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE;
        VkSampler samp = CreateVkSamplerFromParams(vk, ss.Filter, ss.AddressU, ss.AddressV, ss.AddressW,
                                                   ss.MipLODBias, ss.MaxAnisotropy, ss.ComparisonFunc,
                                                   bc, ss.MinLOD, ss.MaxLOD);
        rs->staticSamplers[i].shaderReg = ss.ShaderRegister;
        rs->staticSamplers[i].regSpace = ss.RegisterSpace;
        rs->staticSamplers[i].set0Binding = nextSet0Binding++;
        rs->staticSamplers[i].sampler = samp;

        VkDescriptorSetLayoutBinding b = {};
        b.binding = rs->staticSamplers[i].set0Binding;
        b.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER;
        b.descriptorCount = 1;
        b.stageFlags = VK_SHADER_STAGE_ALL;
        b.pImmutableSamplers = &rs->staticSamplers[i].sampler;
        set0Bindings.push_back(b);
        set0Flags.push_back(0);
    }

    if (rs->hasBindless) {
        rs->zeroPushWordIdx = rs->pushConstWords;
        rs->pushConstWords += 1u;
    }
    if (rs->pushConstWords > 64u) rs->pushConstWords = 64u;

    /* Create Set 0 + Table Set Layouts */
    rs->setLayouts.resize(1u + numTableSets, VK_NULL_HANDLE);
    {
        VkDescriptorSetLayoutBindingFlagsCreateInfo bf = {};
        bf.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO;
        bf.bindingCount = (uint32_t)set0Flags.size();
        bf.pBindingFlags = set0Flags.empty() ? NULL : set0Flags.data();

        VkDescriptorSetLayoutCreateInfo dslci = {};
        dslci.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
        dslci.pNext = set0Flags.empty() ? NULL : &bf;
        dslci.bindingCount = (uint32_t)set0Bindings.size();
        dslci.pBindings = set0Bindings.empty() ? NULL : set0Bindings.data();
        vk->fn.createDescSetLayout(vk->device, &dslci, NULL, &rs->setLayouts[0]);
    }
    for (uint32_t t = 0; t < numTableSets; t++) {
        VkDescriptorSetLayoutBindingFlagsCreateInfo bf = {};
        bf.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO;
        bf.bindingCount = (uint32_t)tableFlags[t].size();
        bf.pBindingFlags = tableFlags[t].empty() ? NULL : tableFlags[t].data();

        VkDescriptorSetLayoutCreateInfo dslci = {};
        dslci.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
        dslci.pNext = tableFlags[t].empty() ? NULL : &bf;
        dslci.bindingCount = (uint32_t)tableBindings[t].size();
        dslci.pBindings = tableBindings[t].empty() ? NULL : tableBindings[t].data();
        vk->fn.createDescSetLayout(vk->device, &dslci, NULL, &rs->setLayouts[1u + t]);
    }

    VkPushConstantRange pcr = {};
    pcr.stageFlags = VK_SHADER_STAGE_ALL;
    pcr.offset = 0;
    pcr.size = rs->pushConstWords * 4u;

    VkPipelineLayoutCreateInfo plci = {};
    plci.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    plci.setLayoutCount = (uint32_t)rs->setLayouts.size();
    plci.pSetLayouts = rs->setLayouts.data();
    plci.pushConstantRangeCount = (rs->pushConstWords > 0) ? 1u : 0u;
    plci.pPushConstantRanges = (rs->pushConstWords > 0) ? &pcr : NULL;
    vk->fn.createPipeLayout(vk->device, &plci, NULL, &rs->pipeLayout);
    return rs;
}

extern "C" void A740VkRootSigDestroy(A740VkDevice *vk, A740VkRootSig *rs) {
    if (!vk || !rs) return;
    if (rs->pipeLayout) vk->fn.destroyPipeLayout(vk->device, rs->pipeLayout, NULL);
    for (size_t i = 0; i < rs->setLayouts.size(); i++) {
        if (rs->setLayouts[i]) vk->fn.destroyDescSetLayout(vk->device, rs->setLayouts[i], NULL);
    }
    for (size_t i = 0; i < rs->staticSamplers.size(); i++) {
        if (rs->staticSamplers[i].sampler && rs->staticSamplers[i].sampler != vk->dummySampler)
            vk->fn.destroySampler(vk->device, rs->staticSamplers[i].sampler, NULL);
    }
    delete rs;
}

/* ============================================================================
 * DXBC / DXIL Shader Parsing & Compilation via dxil-spirv
 * ============================================================================ */

static const char *SysValSemanticName(uint32_t sv, int isOutput, int stage) {
    switch (sv) {
    case 1: return "SV_Position";
    case 2: return "SV_ClipDistance";
    case 3: return "SV_CullDistance";
    case 4: return "SV_RenderTargetArrayIndex";
    case 5: return "SV_ViewportArrayIndex";
    case 6: return "SV_VertexID";
    case 7: return "SV_PrimitiveID";
    case 8: return "SV_InstanceID";
    case 9: return "SV_IsFrontFace";
    case 10: return "SV_SampleIndex";
    case 64: return "SV_Target";
    case 65: return "SV_Depth";
    case 66: return "SV_Coverage";
    case 67: return "SV_DepthGreaterEqual";
    case 68: return "SV_DepthLessEqual";
    default:
        if (stage == 1 && isOutput) return "SV_Target";
        return "TEXCOORD";
    }
}

static void AppendU32(std::vector<uint8_t> &v, uint32_t x) {
    v.push_back((uint8_t)(x & 0xFFu));
    v.push_back((uint8_t)((x >> 8) & 0xFFu));
    v.push_back((uint8_t)((x >> 16) & 0xFFu));
    v.push_back((uint8_t)((x >> 24) & 0xFFu));
}

static std::vector<uint8_t> BuildSigChunk(const std::vector<D3D12DDIARG_SIGNATURE_ENTRY_0012> &entries,
                                          int isOutput, int stage) {
    std::vector<uint8_t> chunk;
    uint32_t count = (uint32_t)entries.size();
    AppendU32(chunk, count);
    AppendU32(chunk, 8u);

    uint32_t strBase = 8u + count * 24u;
    std::vector<uint32_t> nameOffsets(count);
    std::vector<uint8_t> strTab;

    for (uint32_t i = 0; i < count; i++) {
        const char *name = SysValSemanticName((uint32_t)entries[i].SystemValue, isOutput, stage);
        nameOffsets[i] = strBase + (uint32_t)strTab.size();
        while (*name) strTab.push_back((uint8_t)*name++);
        strTab.push_back(0);
    }
    while (strTab.size() & 3u) strTab.push_back(0);

    for (uint32_t i = 0; i < count; i++) {
        const D3D12DDIARG_SIGNATURE_ENTRY_0012 &e = entries[i];
        uint32_t sv = (uint32_t)e.SystemValue;
        uint32_t semIdx = (sv == 0u || sv == 64u) ? e.Register : 0u;
        uint32_t compType = (uint32_t)e.RegisterComponentType;
        if (compType == 0) compType = 3u; /* FLOAT32 */
        uint32_t maskRw = (uint32_t)(e.Mask & 0xFu) | ((uint32_t)(e.Mask & 0xFu) << 8);
        AppendU32(chunk, nameOffsets[i]);
        AppendU32(chunk, semIdx);
        AppendU32(chunk, (uint32_t)e.SystemValue);
        AppendU32(chunk, compType);
        AppendU32(chunk, e.Register);
        AppendU32(chunk, maskRw);
    }
    chunk.insert(chunk.end(), strTab.begin(), strTab.end());
    return chunk;
}

static std::vector<uint8_t> WrapRawShexIntoDxbc(const A740VkShader *sh) {
    std::vector<uint8_t> isgn = BuildSigChunk(sh->inSig, 0, sh->stage);
    std::vector<uint8_t> osgn = BuildSigChunk(sh->outSig, 1, sh->stage);
    uint32_t shexBytes = (uint32_t)(sh->code.size() * 4u);

    /* DXBC header: magic(4) + md5(16) + version(4) + totalSize(4) + chunkCount(4) + offsets(3*4) = 44 */
    uint32_t off0 = 44u;
    uint32_t off1 = off0 + 8u + (uint32_t)isgn.size();
    uint32_t off2 = off1 + 8u + (uint32_t)osgn.size();
    uint32_t total = off2 + 8u + shexBytes;

    std::vector<uint8_t> out;
    out.reserve(total);
    AppendU32(out, 0x43425844u); /* 'DXBC' */
    for (int i = 0; i < 4; i++) AppendU32(out, 0u); /* MD5 unused by dxil-spirv */
    AppendU32(out, 1u);          /* version */
    AppendU32(out, total);
    AppendU32(out, 3u);          /* 3 chunks: ISGN, OSGN, SHEX */
    AppendU32(out, off0);
    AppendU32(out, off1);
    AppendU32(out, off2);

    AppendU32(out, 0x4E475349u); /* 'ISGN' */
    AppendU32(out, (uint32_t)isgn.size());
    out.insert(out.end(), isgn.begin(), isgn.end());

    AppendU32(out, 0x4E47534Fu); /* 'OSGN' */
    AppendU32(out, (uint32_t)osgn.size());
    out.insert(out.end(), osgn.begin(), osgn.end());

    AppendU32(out, 0x58454853u); /* 'SHEX' */
    AppendU32(out, shexBytes);
    const uint8_t *cp = (const uint8_t *)sh->code.data();
    out.insert(out.end(), cp, cp + shexBytes);
    return out;
}

extern "C" A740VkShader *A740VkShaderCreate(A740VkDevice *vk, int stage,
                                            const D3D12DDIARG_CREATE_SHADER_0026 *args) {
    (void)vk;
    if (!args || !args->pShaderCode) return NULL;
    A740VkShader *sh = new (std::nothrow) A740VkShader();
    if (!sh) return NULL;
    sh->stage = stage;
    sh->hintRootSig = NULL;

    const uint32_t *code = args->pShaderCode;
    uint32_t dwords = 0;
    if (code[0] == 0x43425844u) {
        /* Full DXBC container: total byte size at code[6] */
        dwords = (code[6] + 3u) / 4u;
    } else {
        /* DxilProgramHeader OR SM4/5 SHEX token stream: dword count at code[1] */
        dwords = code[1];
    }
    if (dwords < 2u || dwords > (16u * 1024u * 1024u)) {
        delete sh;
        return NULL;
    }
    sh->code.assign(code, code + dwords);

    if (args->IOSignatures.Standard && stage != 3 && stage != 4) {
        const D3D12DDIARG_STAGE_IO_SIGNATURES *io = args->IOSignatures.Standard;
        if (io->pInputSignature && io->NumInputSignatureEntries > 0) {
            sh->inSig.assign(io->pInputSignature,
                             io->pInputSignature + io->NumInputSignatureEntries);
        }
        if (io->pOutputSignature && io->NumOutputSignatureEntries > 0) {
            sh->outSig.assign(io->pOutputSignature,
                              io->pOutputSignature + io->NumOutputSignatureEntries);
        }
    }
    return sh;
}

extern "C" void A740VkShaderDestroy(A740VkDevice *vk, A740VkShader *sh) {
    (void)vk;
    delete sh;
}

/* dxil-spirv Remapper Callbacks */
static dxil_spv_bool RemapVertexInput(void *ud, const dxil_spv_d3d_vertex_input *in,
                                      dxil_spv_vulkan_vertex_input *out) {
    (void)ud;
    out->location = in->start_row;
    return DXIL_SPV_TRUE;
}

static int FindRangeInRootSig(const A740VkRootSig *rs, D3D12DDI_DESCRIPTOR_RANGE_TYPE rtype,
                              uint32_t space, uint32_t reg,
                              const A740VkDescRangeMap **outRange) {
    if (!rs) return 0;
    for (size_t i = 0; i < rs->params.size(); i++) {
        const A740VkRootParamMap &pm = rs->params[i];
        if (pm.type != D3D12DDI_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE) continue;
        for (size_t r = 0; r < pm.ranges.size(); r++) {
            const A740VkDescRangeMap &rm = pm.ranges[r];
            if (rm.type != rtype || rm.regSpace != space) continue;
            if (reg >= rm.baseReg &&
                (rm.numDescs == ~0u || (reg - rm.baseReg) < rm.numDescs)) {
                *outRange = &rm;
                return 1;
            }
        }
    }
    return 0;
}

static uint32_t KindToAliasOffset(dxil_spv_resource_kind k) {
    switch (k) {
    case DXIL_SPV_RESOURCE_KIND_RAW_BUFFER:
    case DXIL_SPV_RESOURCE_KIND_STRUCTURED_BUFFER:
        return 1u;
    case DXIL_SPV_RESOURCE_KIND_TYPED_BUFFER:
    case DXIL_SPV_RESOURCE_KIND_TBUFFER:
        return 2u;
    default:
        return 0u;
    }
}

static dxil_spv_bool RemapCbv(void *ud, const dxil_spv_d3d_binding *d3d,
                              dxil_spv_cbv_vulkan_binding *vkOut) {
    const A740VkRootSig *rs = (const A740VkRootSig *)ud;
    memset(vkOut, 0, sizeof(*vkOut));
    if (!rs) return DXIL_SPV_TRUE;

    for (size_t i = 0; i < rs->params.size(); i++) {
        const A740VkRootParamMap &pm = rs->params[i];
        if (pm.type == D3D12DDI_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS &&
            pm.regSpace == d3d->register_space && pm.shaderReg == d3d->register_index) {
            vkOut->push_constant = DXIL_SPV_TRUE;
            vkOut->vulkan.push_constant.offset_in_words = pm.pushWordOffset;
            return DXIL_SPV_TRUE;
        }
        if (pm.type == D3D12DDI_ROOT_PARAMETER_TYPE_CBV &&
            pm.regSpace == d3d->register_space && pm.shaderReg == d3d->register_index) {
            vkOut->push_constant = DXIL_SPV_FALSE;
            vkOut->vulkan.uniform_binding.set = 0;
            vkOut->vulkan.uniform_binding.binding = pm.set0Binding;
            vkOut->vulkan.uniform_binding.descriptor_type = DXIL_SPV_VULKAN_DESCRIPTOR_TYPE_UBO;
            return DXIL_SPV_TRUE;
        }
    }

    const A740VkDescRangeMap *rm = NULL;
    if (FindRangeInRootSig(rs, D3D12DDI_DESCRIPTOR_RANGE_TYPE_CBV,
                           d3d->register_space, d3d->register_index, &rm)) {
        vkOut->push_constant = DXIL_SPV_FALSE;
        vkOut->vulkan.uniform_binding.set = rm->setIdx;
        vkOut->vulkan.uniform_binding.descriptor_type = DXIL_SPV_VULKAN_DESCRIPTOR_TYPE_UBO;
        if (rm->useBindless) {
            vkOut->vulkan.uniform_binding.binding = rm->bindingBase;
            vkOut->vulkan.uniform_binding.root_constant_index = rs->zeroPushWordIdx;
            vkOut->vulkan.uniform_binding.bindless.use_heap = DXIL_SPV_TRUE;
            vkOut->vulkan.uniform_binding.bindless.heap_root_offset = d3d->register_index - rm->baseReg;
        } else {
            vkOut->vulkan.uniform_binding.binding = rm->bindingBase + (d3d->register_index - rm->baseReg);
        }
        return DXIL_SPV_TRUE;
    }
    return DXIL_SPV_TRUE;
}

static dxil_spv_bool RemapSrv(void *ud, const dxil_spv_d3d_binding *d3d,
                              dxil_spv_srv_vulkan_binding *vkOut) {
    const A740VkRootSig *rs = (const A740VkRootSig *)ud;
    memset(vkOut, 0, sizeof(*vkOut));
    if (!rs) return DXIL_SPV_TRUE;

    for (size_t i = 0; i < rs->params.size(); i++) {
        const A740VkRootParamMap &pm = rs->params[i];
        if (pm.type == D3D12DDI_ROOT_PARAMETER_TYPE_SRV &&
            pm.regSpace == d3d->register_space && pm.shaderReg == d3d->register_index) {
            vkOut->buffer_binding.set = 0;
            vkOut->buffer_binding.binding = pm.set0Binding;
            vkOut->buffer_binding.descriptor_type = DXIL_SPV_VULKAN_DESCRIPTOR_TYPE_SSBO;
            return DXIL_SPV_TRUE;
        }
    }

    const A740VkDescRangeMap *rm = NULL;
    if (FindRangeInRootSig(rs, D3D12DDI_DESCRIPTOR_RANGE_TYPE_SRV,
                           d3d->register_space, d3d->register_index, &rm)) {
        uint32_t alias = KindToAliasOffset(d3d->kind);
        vkOut->buffer_binding.set = rm->setIdx;
        vkOut->buffer_binding.descriptor_type = (alias == 1u)
            ? DXIL_SPV_VULKAN_DESCRIPTOR_TYPE_SSBO
            : (alias == 2u ? DXIL_SPV_VULKAN_DESCRIPTOR_TYPE_TEXEL_BUFFER
                           : DXIL_SPV_VULKAN_DESCRIPTOR_TYPE_IDENTITY);
        if (rm->useBindless) {
            vkOut->buffer_binding.binding = rm->bindingBase + alias;
            vkOut->buffer_binding.root_constant_index = rs->zeroPushWordIdx;
            vkOut->buffer_binding.bindless.use_heap = DXIL_SPV_TRUE;
            vkOut->buffer_binding.bindless.heap_root_offset = d3d->register_index - rm->baseReg;
        } else {
            vkOut->buffer_binding.binding = rm->bindingBase + (d3d->register_index - rm->baseReg) * 3u + alias;
        }
        return DXIL_SPV_TRUE;
    }
    return DXIL_SPV_TRUE;
}

static dxil_spv_bool RemapUav(void *ud, const dxil_spv_uav_d3d_binding *d3dUav,
                              dxil_spv_uav_vulkan_binding *vkOut) {
    const A740VkRootSig *rs = (const A740VkRootSig *)ud;
    const dxil_spv_d3d_binding *d3d = &d3dUav->d3d_binding;
    memset(vkOut, 0, sizeof(*vkOut));
    if (!rs) return DXIL_SPV_TRUE;

    for (size_t i = 0; i < rs->params.size(); i++) {
        const A740VkRootParamMap &pm = rs->params[i];
        if (pm.type == D3D12DDI_ROOT_PARAMETER_TYPE_UAV &&
            pm.regSpace == d3d->register_space && pm.shaderReg == d3d->register_index) {
            vkOut->buffer_binding.set = 0;
            vkOut->buffer_binding.binding = pm.set0Binding;
            vkOut->buffer_binding.descriptor_type = DXIL_SPV_VULKAN_DESCRIPTOR_TYPE_SSBO;
            return DXIL_SPV_TRUE;
        }
    }

    const A740VkDescRangeMap *rm = NULL;
    if (FindRangeInRootSig(rs, D3D12DDI_DESCRIPTOR_RANGE_TYPE_UAV,
                           d3d->register_space, d3d->register_index, &rm)) {
        uint32_t alias = KindToAliasOffset(d3d->kind);
        vkOut->buffer_binding.set = rm->setIdx;
        vkOut->buffer_binding.descriptor_type = (alias == 1u)
            ? DXIL_SPV_VULKAN_DESCRIPTOR_TYPE_SSBO
            : (alias == 2u ? DXIL_SPV_VULKAN_DESCRIPTOR_TYPE_TEXEL_BUFFER
                           : DXIL_SPV_VULKAN_DESCRIPTOR_TYPE_IDENTITY);
        if (rm->useBindless) {
            vkOut->buffer_binding.binding = rm->bindingBase + alias;
            vkOut->buffer_binding.root_constant_index = rs->zeroPushWordIdx;
            vkOut->buffer_binding.bindless.use_heap = DXIL_SPV_TRUE;
            vkOut->buffer_binding.bindless.heap_root_offset = d3d->register_index - rm->baseReg;
        } else {
            vkOut->buffer_binding.binding = rm->bindingBase + (d3d->register_index - rm->baseReg) * 3u + alias;
        }
        return DXIL_SPV_TRUE;
    }
    return DXIL_SPV_TRUE;
}

static dxil_spv_bool RemapSampler(void *ud, const dxil_spv_d3d_binding *d3d,
                                  dxil_spv_vulkan_binding *vkOut) {
    const A740VkRootSig *rs = (const A740VkRootSig *)ud;
    memset(vkOut, 0, sizeof(*vkOut));
    if (!rs) return DXIL_SPV_TRUE;

    for (size_t i = 0; i < rs->staticSamplers.size(); i++) {
        if (rs->staticSamplers[i].regSpace == d3d->register_space &&
            rs->staticSamplers[i].shaderReg == d3d->register_index) {
            vkOut->set = 0;
            vkOut->binding = rs->staticSamplers[i].set0Binding;
            return DXIL_SPV_TRUE;
        }
    }

    const A740VkDescRangeMap *rm = NULL;
    if (FindRangeInRootSig(rs, D3D12DDI_DESCRIPTOR_RANGE_TYPE_SAMPLER,
                           d3d->register_space, d3d->register_index, &rm)) {
        vkOut->set = rm->setIdx;
        if (rm->useBindless) {
            vkOut->binding = rm->bindingBase;
            vkOut->root_constant_index = rs->zeroPushWordIdx;
            vkOut->bindless.use_heap = DXIL_SPV_TRUE;
            vkOut->bindless.heap_root_offset = d3d->register_index - rm->baseReg;
        } else {
            vkOut->binding = rm->bindingBase + (d3d->register_index - rm->baseReg);
        }
        return DXIL_SPV_TRUE;
    }
    return DXIL_SPV_TRUE;
}

static VkShaderModule CompileShaderModule(A740VkDevice *vk, const A740VkShader *sh,
                                          const A740VkRootSig *rs,
                                          std::string *outEntry) {
    if (!vk || !sh || sh->code.size() < 2u) return VK_NULL_HANDLE;

    dxil_spv_begin_thread_allocator_context();
    dxil_spv_parsed_blob blob = NULL;
    dxil_spv_result res = DXIL_SPV_ERROR_GENERIC;

    if (sh->code[0] == 0x43425844u) {
        /* Complete DXBC container (contains DXIL or SHEX) */
        res = dxil_spv_parse_dxil_blob(sh->code.data(), sh->code.size() * 4u, &blob);
    } else if (sh->code.size() >= 6u && sh->code[2] == 0x4C495844u) {
        /* Raw DxilProgramHeader: code[2]=='DXIL', code[4]=bitcodeOffset, code[5]=bitcodeSize */
        const uint8_t *base = (const uint8_t *)&sh->code[2];
        uint32_t bcOff = sh->code[4];
        uint32_t bcSize = sh->code[5];
        if ((size_t)bcOff + (size_t)bcSize <= (sh->code.size() - 2u) * 4u) {
            res = dxil_spv_parse_dxil(base + bcOff, bcSize, &blob);
        }
    } else {
        /* Raw SM4/5 SHEX token stream: wrap with ISGN/OSGN into DXBC container */
        std::vector<uint8_t> dxbc = WrapRawShexIntoDxbc(sh);
        res = dxil_spv_parse_dxil_blob(dxbc.data(), dxbc.size(), &blob);
    }

    if (res != DXIL_SPV_SUCCESS || !blob) {
        dxil_spv_end_thread_allocator_context();
        return VK_NULL_HANDLE;
    }

    dxil_spv_converter conv = NULL;
    if (dxil_spv_create_converter(blob, &conv) != DXIL_SPV_SUCCESS || !conv) {
        dxil_spv_parsed_blob_free(blob);
        dxil_spv_end_thread_allocator_context();
        return VK_NULL_HANDLE;
    }

    dxil_spv_converter_set_vertex_input_remapper(conv, RemapVertexInput, NULL);
    dxil_spv_converter_set_cbv_remapper(conv, RemapCbv, (void *)rs);
    dxil_spv_converter_set_srv_remapper(conv, RemapSrv, (void *)rs);
    dxil_spv_converter_set_uav_remapper(conv, RemapUav, (void *)rs);
    dxil_spv_converter_set_sampler_remapper(conv, RemapSampler, (void *)rs);
    if (rs && rs->pushConstWords > 0)
        dxil_spv_converter_set_root_constant_word_count(conv, rs->pushConstWords);

    dxil_spv_option_scalar_block_layout optScalar = {};
    optScalar.base.type = DXIL_SPV_OPTION_SCALAR_BLOCK_LAYOUT;
    optScalar.supported = DXIL_SPV_TRUE;
    optScalar.supports_per_component_robustness = DXIL_SPV_TRUE;
    dxil_spv_converter_add_option(conv, &optScalar.base);

    dxil_spv_option_shader_demote_to_helper optDemote = {};
    optDemote.base.type = DXIL_SPV_OPTION_SHADER_DEMOTE_TO_HELPER;
    optDemote.supported = DXIL_SPV_TRUE;
    dxil_spv_converter_add_option(conv, &optDemote.base);

    VkShaderModule mod = VK_NULL_HANDLE;
    if (dxil_spv_converter_run(conv) == DXIL_SPV_SUCCESS) {
        dxil_spv_compiled_spirv spv = {};
        if (dxil_spv_converter_get_compiled_spirv(conv, &spv) == DXIL_SPV_SUCCESS &&
            spv.data && spv.size >= 20u) {
            const char *ep = "main";
            dxil_spv_converter_get_compiled_entry_point(conv, &ep);
            if (outEntry) *outEntry = ep ? ep : "main";

            VkShaderModuleCreateInfo smci = {};
            smci.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
            smci.codeSize = spv.size;
            smci.pCode = (const uint32_t *)spv.data;
            vk->fn.createShaderMod(vk->device, &smci, NULL, &mod);
        }
    }

    dxil_spv_converter_free(conv);
    dxil_spv_parsed_blob_free(blob);
    dxil_spv_end_thread_allocator_context();
    return mod;
}

/* ============================================================================
 * Graphics & Compute Pipeline State Creation
 * ============================================================================ */

extern "C" A740VkPso *A740VkPsoCreate(A740VkDevice *vk,
                                      const D3D12DDIARG_CREATE_PIPELINE_STATE_0033 *args,
                                      A740VkRootSig *rs,
                                      A740VkShader *vs, A740VkShader *ps,
                                      A740VkShader *gs, A740VkShader *hs,
                                      A740VkShader *ds, A740VkShader *cs,
                                      const A740VkElemLayout *elem,
                                      const A740VkBlendState *blend,
                                      const A740VkDepthStencilState *depthStencil,
                                      const A740VkRasterizerState *rast) {
    if (!vk || !args || !rs || !rs->pipeLayout) return NULL;
    A740VkPso *pso = new (std::nothrow) A740VkPso();
    if (!pso) return NULL;
    memset(pso, 0, sizeof(*pso));
    pso->rootSig = rs;

    /* Compute PSO */
    if (cs) {
        pso->isCompute = 1;
        std::string ep = "main";
        pso->mods[5] = CompileShaderModule(vk, cs, rs, &ep);
        if (!pso->mods[5]) {
            delete pso;
            return NULL;
        }
        VkComputePipelineCreateInfo cpci = {};
        cpci.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
        cpci.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        cpci.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
        cpci.stage.module = pso->mods[5];
        cpci.stage.pName = ep.c_str();
        cpci.layout = rs->pipeLayout;
        if (vk->fn.createCompPipes(vk->device, VK_NULL_HANDLE, 1, &cpci, NULL, &pso->pipeline) != VK_SUCCESS) {
            A740VkPsoDestroy(vk, pso);
            return NULL;
        }
        return pso;
    }

    /* Graphics PSO */
    std::vector<VkPipelineShaderStageCreateInfo> stages;
    std::string epNames[5];
    A740VkShader *shs[5] = { vs, ps, gs, hs, ds };
    VkShaderStageFlagBits vkStages[5] = {
        VK_SHADER_STAGE_VERTEX_BIT,
        VK_SHADER_STAGE_FRAGMENT_BIT,
        VK_SHADER_STAGE_GEOMETRY_BIT,
        VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT,
        VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT
    };
    for (int i = 0; i < 5; i++) {
        if (!shs[i]) continue;
        epNames[i] = "main";
        pso->mods[i] = CompileShaderModule(vk, shs[i], rs, &epNames[i]);
        if (!pso->mods[i]) {
            A740VkPsoDestroy(vk, pso);
            return NULL;
        }
        VkPipelineShaderStageCreateInfo s = {};
        s.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        s.stage = vkStages[i];
        s.module = pso->mods[i];
        s.pName = epNames[i].c_str();
        stages.push_back(s);
    }
    if (stages.empty()) {
        delete pso;
        return NULL;
    }

    /* Vertex Input State */
    std::vector<VkVertexInputBindingDescription> vBindings;
    std::vector<VkVertexInputAttributeDescription> vAttrs;
    if (elem && elem->elements && elem->numElements > 0) {
        uint32_t slotUsedMask = 0;
        uint32_t slotMaxEnd[16] = {};
        VkVertexInputRate slotRate[16] = {};
        for (UINT i = 0; i < elem->numElements; i++) {
            const D3D12DDIARG_INPUT_ELEMENT_DESC &e = elem->elements[i];
            if (e.InputSlot >= 16u) continue;
            VkFormat vf = A740VkFormatFromDxgi(e.Format);
            if (vf == VK_FORMAT_UNDEFINED) vf = VK_FORMAT_R32G32B32A32_SFLOAT;
            uint32_t sz = A740VkFormatBlockSize(e.Format);
            uint32_t off = (e.AlignedByteOffset == ~0u) ? slotMaxEnd[e.InputSlot] : e.AlignedByteOffset;
            slotUsedMask |= (1u << e.InputSlot);
            slotRate[e.InputSlot] = (e.InputSlotClass == D3D12DDI_INPUT_CLASSIFICIATION_PER_INSTANCE_DATA)
                ? VK_VERTEX_INPUT_RATE_INSTANCE : VK_VERTEX_INPUT_RATE_VERTEX;
            if (off + sz > slotMaxEnd[e.InputSlot]) slotMaxEnd[e.InputSlot] = off + sz;

            VkVertexInputAttributeDescription a = {};
            a.location = e.InputRegister;
            a.binding = e.InputSlot;
            a.format = vf;
            a.offset = off;
            vAttrs.push_back(a);
        }
        for (uint32_t s = 0; s < 16u; s++) {
            if (slotUsedMask & (1u << s)) {
                VkVertexInputBindingDescription b = {};
                b.binding = s;
                b.stride = slotMaxEnd[s];
                b.inputRate = slotRate[s];
                vBindings.push_back(b);
            }
        }
    }

    VkPipelineVertexInputStateCreateInfo vi = {};
    vi.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
    vi.vertexBindingDescriptionCount = (uint32_t)vBindings.size();
    vi.pVertexBindingDescriptions = vBindings.empty() ? NULL : vBindings.data();
    vi.vertexAttributeDescriptionCount = (uint32_t)vAttrs.size();
    vi.pVertexAttributeDescriptions = vAttrs.empty() ? NULL : vAttrs.data();

    VkPipelineInputAssemblyStateCreateInfo ia = {};
    ia.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
    ia.topology = ToVkTopologyFromType(args->PrimitiveTopologyType);
    ia.primitiveRestartEnable = (args->IBStripCutValue != D3D12DDI_INDEX_BUFFER_STRIP_CUT_VALUE_DISABLED)
        ? VK_TRUE : VK_FALSE;

    VkPipelineViewportStateCreateInfo vp = {};
    vp.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
    vp.viewportCount = 1;
    vp.scissorCount = 1;

    VkPipelineRasterizationStateCreateInfo rsState = {};
    rsState.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
    rsState.polygonMode = VK_POLYGON_MODE_FILL;
    rsState.cullMode = VK_CULL_MODE_BACK_BIT;
    rsState.frontFace = VK_FRONT_FACE_CLOCKWISE;
    rsState.lineWidth = 1.0f;
    if (rast) {
        const D3D12DDI_RASTERIZER_DESC_0010 &rd = rast->desc;
        rsState.polygonMode = (rd.FillMode == D3D12DDI_FILL_MODE_WIREFRAME)
            ? VK_POLYGON_MODE_LINE : VK_POLYGON_MODE_FILL;
        rsState.cullMode = (rd.CullMode == D3D12DDI_CULL_MODE_NONE) ? VK_CULL_MODE_NONE
            : (rd.CullMode == D3D12DDI_CULL_MODE_FRONT ? VK_CULL_MODE_FRONT_BIT : VK_CULL_MODE_BACK_BIT);
        rsState.frontFace = rd.FrontCounterClockwise ? VK_FRONT_FACE_COUNTER_CLOCKWISE : VK_FRONT_FACE_CLOCKWISE;
        rsState.depthClampEnable = rd.DepthClipEnable ? VK_FALSE : VK_TRUE;
        rsState.depthBiasEnable = (rd.DepthBias != 0 || rd.SlopeScaledDepthBias != 0.0f) ? VK_TRUE : VK_FALSE;
        rsState.depthBiasConstantFactor = (float)rd.DepthBias;
        rsState.depthBiasClamp = rd.DepthBiasClamp;
        rsState.depthBiasSlopeFactor = rd.SlopeScaledDepthBias;
    }

    VkPipelineMultisampleStateCreateInfo ms = {};
    ms.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
    ms.rasterizationSamples = args->SampleDesc.Count
        ? (VkSampleCountFlagBits)args->SampleDesc.Count : VK_SAMPLE_COUNT_1_BIT;
    ms.alphaToCoverageEnable = (blend && blend->desc.AlphaToCoverageEnable) ? VK_TRUE : VK_FALSE;

    VkPipelineDepthStencilStateCreateInfo dsState = {};
    dsState.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
    if (depthStencil) {
        const D3D12DDI_DEPTH_STENCIL_DESC_0025 &dd = depthStencil->desc;
        dsState.depthTestEnable = dd.DepthEnable ? VK_TRUE : VK_FALSE;
        dsState.depthWriteEnable = (dd.DepthWriteMask != 0) ? VK_TRUE : VK_FALSE;
        dsState.depthCompareOp = ToVkCompareOp(dd.DepthFunc);
        dsState.depthBoundsTestEnable = dd.DepthBoundsTestEnable ? VK_TRUE : VK_FALSE;
        dsState.stencilTestEnable = dd.StencilEnable ? VK_TRUE : VK_FALSE;
        dsState.front.failOp = ToVkStencilOp(dd.FrontFace.StencilFailOp);
        dsState.front.depthFailOp = ToVkStencilOp(dd.FrontFace.StencilDepthFailOp);
        dsState.front.passOp = ToVkStencilOp(dd.FrontFace.StencilPassOp);
        dsState.front.compareOp = ToVkCompareOp(dd.FrontFace.StencilFunc);
        dsState.front.compareMask = dd.StencilReadMask;
        dsState.front.writeMask = dd.StencilWriteMask;
        dsState.back.failOp = ToVkStencilOp(dd.BackFace.StencilFailOp);
        dsState.back.depthFailOp = ToVkStencilOp(dd.BackFace.StencilDepthFailOp);
        dsState.back.passOp = ToVkStencilOp(dd.BackFace.StencilPassOp);
        dsState.back.compareOp = ToVkCompareOp(dd.BackFace.StencilFunc);
        dsState.back.compareMask = dd.StencilReadMask;
        dsState.back.writeMask = dd.StencilWriteMask;
    }

    UINT numRt = args->NumRenderTargets <= 8u ? args->NumRenderTargets : 8u;
    VkFormat colorFmts[8];
    VkPipelineColorBlendAttachmentState cbAtts[8];
    memset(cbAtts, 0, sizeof(cbAtts));
    for (UINT i = 0; i < numRt; i++) {
        colorFmts[i] = A740VkFormatFromDxgi(args->RTVFormats[i]);
        if (colorFmts[i] == VK_FORMAT_UNDEFINED) colorFmts[i] = VK_FORMAT_R8G8B8A8_UNORM;
        if (blend) {
            const D3D12DDI_RENDER_TARGET_BLEND_DESC &rb =
                blend->desc.IndependentBlendEnable ? blend->desc.RenderTarget[i] : blend->desc.RenderTarget[0];
            cbAtts[i].blendEnable = rb.BlendEnable ? VK_TRUE : VK_FALSE;
            cbAtts[i].srcColorBlendFactor = ToVkBlend(rb.SrcBlend);
            cbAtts[i].dstColorBlendFactor = ToVkBlend(rb.DestBlend);
            cbAtts[i].colorBlendOp = ToVkBlendOp(rb.BlendOp);
            cbAtts[i].srcAlphaBlendFactor = ToVkBlend(rb.SrcBlendAlpha);
            cbAtts[i].dstAlphaBlendFactor = ToVkBlend(rb.DestBlendAlpha);
            cbAtts[i].alphaBlendOp = ToVkBlendOp(rb.BlendOpAlpha);
            cbAtts[i].colorWriteMask = rb.RenderTargetWriteMask & 0xFu;
        } else {
            cbAtts[i].colorWriteMask = 0xFu;
        }
    }

    VkPipelineColorBlendStateCreateInfo cb = {};
    cb.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
    cb.attachmentCount = numRt;
    cb.pAttachments = numRt ? cbAtts : NULL;

    std::vector<VkDynamicState> dynStates = {
        VK_DYNAMIC_STATE_VIEWPORT,
        VK_DYNAMIC_STATE_SCISSOR,
        VK_DYNAMIC_STATE_BLEND_CONSTANTS,
        VK_DYNAMIC_STATE_STENCIL_REFERENCE,
    };
    if (dsState.depthBoundsTestEnable)
        dynStates.push_back(VK_DYNAMIC_STATE_DEPTH_BOUNDS);
    if (vk->hasDynTopo)
        dynStates.push_back(VK_DYNAMIC_STATE_PRIMITIVE_TOPOLOGY);

    VkPipelineDynamicStateCreateInfo dyn = {};
    dyn.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
    dyn.dynamicStateCount = (uint32_t)dynStates.size();
    dyn.pDynamicStates = dynStates.data();

    VkPipelineRenderingCreateInfo rend = {};
    rend.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO;
    rend.colorAttachmentCount = numRt;
    rend.pColorAttachmentFormats = numRt ? colorFmts : NULL;
    if (args->DSVFormat != DXGI_FORMAT_UNKNOWN) {
        VkFormat df = A740VkFormatFromDxgi(args->DSVFormat);
        rend.depthAttachmentFormat = df;
        if (A740VkFormatHasStencil(args->DSVFormat))
            rend.stencilAttachmentFormat = df;
    }

    VkGraphicsPipelineCreateInfo gpci = {};
    gpci.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
    gpci.pNext = &rend;
    gpci.stageCount = (uint32_t)stages.size();
    gpci.pStages = stages.data();
    gpci.pVertexInputState = &vi;
    gpci.pInputAssemblyState = &ia;
    gpci.pViewportState = &vp;
    gpci.pRasterizationState = &rsState;
    gpci.pMultisampleState = &ms;
    gpci.pDepthStencilState = &dsState;
    gpci.pColorBlendState = &cb;
    gpci.pDynamicState = &dyn;
    gpci.layout = rs->pipeLayout;

    if (vk->fn.createGfxPipes(vk->device, VK_NULL_HANDLE, 1, &gpci, NULL, &pso->pipeline) != VK_SUCCESS) {
        A740VkPsoDestroy(vk, pso);
        return NULL;
    }
    return pso;
}

extern "C" void A740VkPsoDestroy(A740VkDevice *vk, A740VkPso *pso) {
    if (!vk || !pso) return;
    if (pso->pipeline) vk->fn.destroyPipe(vk->device, pso->pipeline, NULL);
    for (int i = 0; i < 6; i++) {
        if (pso->mods[i]) vk->fn.destroyShaderMod(vk->device, pso->mods[i], NULL);
    }
    delete pso;
}

/* ============================================================================
 * Queries, Command Signatures, Timeline Fences
 * ============================================================================ */

extern "C" A740VkQueryHeap *A740VkQueryHeapCreate(A740VkDevice *vk,
                                                  const D3D12DDIARG_CREATE_QUERY_HEAP_0001 *args) {
    if (!vk || !args) return NULL;
    A740VkQueryHeap *qh = new (std::nothrow) A740VkQueryHeap();
    if (!qh) return NULL;
    qh->type = args->Type;
    qh->count = args->Count ? args->Count : 1u;
    qh->pool = VK_NULL_HANDLE;

    VkQueryPoolCreateInfo qpci = {};
    qpci.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO;
    qpci.queryCount = qh->count;
    qpci.queryType = (args->Type == D3D12DDI_QUERY_HEAP_TYPE_TIMESTAMP)
        ? VK_QUERY_TYPE_TIMESTAMP
        : (args->Type == D3D12DDI_QUERY_HEAP_TYPE_PIPELINE_STATISTICS
               ? VK_QUERY_TYPE_PIPELINE_STATISTICS
               : VK_QUERY_TYPE_OCCLUSION);
    vk->fn.createQueryPool(vk->device, &qpci, NULL, &qh->pool);
    return qh;
}

extern "C" void A740VkQueryHeapDestroy(A740VkDevice *vk, A740VkQueryHeap *qh) {
    if (!vk || !qh) return;
    if (qh->pool) vk->fn.destroyQueryPool(vk->device, qh->pool, NULL);
    delete qh;
}

extern "C" A740VkCmdSig *A740VkCmdSigCreate(const D3D12DDIARG_CREATE_COMMAND_SIGNATURE_0001 *args) {
    if (!args) return NULL;
    A740VkCmdSig *cs = new (std::nothrow) A740VkCmdSig();
    if (!cs) return NULL;
    cs->byteStride = args->ByteStride ? args->ByteStride : 16u;
    cs->actionType = D3D12DDI_INDIRECT_ARGUMENT_TYPE_DRAW;
    cs->actionOffset = 0;
    UINT off = 0;
    for (UINT i = 0; i < args->NumArgumentDescs && args->pArgumentDescs; i++) {
        D3D12DDI_INDIRECT_ARGUMENT_TYPE t = args->pArgumentDescs[i].Type;
        if (t == D3D12DDI_INDIRECT_ARGUMENT_TYPE_DRAW ||
            t == D3D12DDI_INDIRECT_ARGUMENT_TYPE_DRAW_INDEXED ||
            t == D3D12DDI_INDIRECT_ARGUMENT_TYPE_DISPATCH) {
            cs->actionType = t;
            cs->actionOffset = off;
            break;
        }
        if (t == D3D12DDI_INDIRECT_ARGUMENT_TYPE_VERTEX_BUFFER_VIEW) off += 16u;
        else if (t == D3D12DDI_INDIRECT_ARGUMENT_TYPE_INDEX_BUFFER_VIEW) off += 16u;
        else if (t == D3D12DDI_INDIRECT_ARGUMENT_TYPE_CONSTANT) off += args->pArgumentDescs[i].Constant.Num32BitValuesToSet * 4u;
        else off += 8u;
    }
    return cs;
}

extern "C" void A740VkCmdSigDestroy(A740VkCmdSig *cs) { delete cs; }

extern "C" A740VkFence *A740VkFenceCreate(A740VkDevice *vk, uint64_t initialValue) {
    if (!vk) return NULL;
    A740VkFence *f = new (std::nothrow) A740VkFence();
    if (!f) return NULL;
    f->timelineSem = VK_NULL_HANDLE;
    f->lastSignaled = initialValue;

    VkSemaphoreTypeCreateInfo stci = {};
    stci.sType = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO;
    stci.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
    stci.initialValue = initialValue;

    VkSemaphoreCreateInfo sci = {};
    sci.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
    sci.pNext = &stci;
    vk->fn.createSem(vk->device, &sci, NULL, &f->timelineSem);
    return f;
}

extern "C" void A740VkFenceDestroy(A740VkDevice *vk, A740VkFence *f) {
    if (!vk || !f) return;
    if (f->timelineSem) vk->fn.destroySem(vk->device, f->timelineSem, NULL);
    delete f;
}

extern "C" void A740VkQueueSignalFence(A740VkDevice *vk, A740VkFence *f, uint64_t val) {
    if (!vk || !f || !f->timelineSem) return;
    VkTimelineSemaphoreSubmitInfo tsi = {};
    tsi.sType = VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO;
    tsi.signalSemaphoreValueCount = 1;
    tsi.pSignalSemaphoreValues = &val;

    VkSubmitInfo si = {};
    si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    si.pNext = &tsi;
    si.signalSemaphoreCount = 1;
    si.pSignalSemaphores = &f->timelineSem;
    vk->fn.queueSubmit(vk->queue, 1, &si, VK_NULL_HANDLE);
    f->lastSignaled = val;
}

extern "C" void A740VkQueueWaitFence(A740VkDevice *vk, A740VkFence *f, uint64_t val) {
    if (!vk || !f || !f->timelineSem) return;
    EnterCriticalSection(&vk->lock);
    vk->pendingWaitFences.push_back(f);
    vk->pendingWaitVals.push_back(val);
    LeaveCriticalSection(&vk->lock);
}

/* ============================================================================
 * Command List Recording & Lazy Descriptor Set Materialization
 * ============================================================================ */

extern "C" A740VkCmdList *A740VkCmdListCreate(A740VkDevice *vk, int isBundle) {
    if (!vk) return NULL;
    A740VkCmdList *cl = new (std::nothrow) A740VkCmdList();
    if (!cl) return NULL;
    cl->cmdPool = VK_NULL_HANDLE;
    cl->cmdBuf = VK_NULL_HANDLE;
    cl->descPool = VK_NULL_HANDLE;
    cl->isBundle = isBundle ? 1 : 0;
    cl->recording = 0;
    cl->inRenderPass = 0;
    cl->inPredication = 0;
    cl->curPso = NULL;
    cl->gfxRootSig = NULL;
    cl->cmpRootSig = NULL;
    cl->gfxDescDirty = 1;
    cl->cmpDescDirty = 1;
    cl->numRtv = 0;
    cl->hasDsv = 0;
    cl->topology = D3D12DDI_PRIMITIVE_TOPOLOGY_TRIANGLELIST;
    cl->numViewports = 0;
    cl->numScissors = 0;
    cl->blendFactor[0] = cl->blendFactor[1] = cl->blendFactor[2] = cl->blendFactor[3] = 1.0f;
    cl->stencilRef = 0;
    cl->minDepthBounds = 0.0f;
    cl->maxDepthBounds = 1.0f;
    cl->vtxDirtyMask = 0;
    cl->idxBuf = VK_NULL_HANDLE;
    cl->idxOffset = 0;
    cl->idxType = VK_INDEX_TYPE_UINT32;
    cl->idxValid = 0;
    cl->soActiveMask = 0;
    cl->inXfb = 0;
    cl->viewInstanceMask = 0;
    cl->samplePosCount = 0;
    memset(cl->soBufs, 0, sizeof(cl->soBufs));
    memset(cl->soOffsets, 0, sizeof(cl->soOffsets));
    memset(cl->soSizes, 0, sizeof(cl->soSizes));
    memset(cl->soCounterBufs, 0, sizeof(cl->soCounterBufs));
    memset(cl->soCounterOffsets, 0, sizeof(cl->soCounterOffsets));
    memset(cl->sampleLocs, 0, sizeof(cl->sampleLocs));
    memset(cl->gfxPushConsts, 0, sizeof(cl->gfxPushConsts));
    memset(cl->cmpPushConsts, 0, sizeof(cl->cmpPushConsts));
    memset(cl->gfxRootArgs, 0, sizeof(cl->gfxRootArgs));
    memset(cl->cmpRootArgs, 0, sizeof(cl->cmpRootArgs));
    memset(cl->rtvs, 0, sizeof(cl->rtvs));
    memset(&cl->dsv, 0, sizeof(cl->dsv));
    memset(cl->vtxBufs, 0, sizeof(cl->vtxBufs));
    memset(cl->vtxOffsets, 0, sizeof(cl->vtxOffsets));

    if (cl->isBundle) {
        /* Bundles inherit RTV/DSV formats dynamically at ExecuteBundle time (vkd3d-proton model) */
        cl->recording = 1;
        return cl;
    }

    VkCommandPoolCreateInfo cpci = {};
    cpci.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    cpci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    cpci.queueFamilyIndex = vk->queueFamily;
    if (vk->fn.createCmdPool(vk->device, &cpci, NULL, &cl->cmdPool) != VK_SUCCESS) {
        delete cl;
        return NULL;
    }

    VkCommandBufferAllocateInfo cbai = {};
    cbai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    cbai.commandPool = cl->cmdPool;
    cbai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cbai.commandBufferCount = 1;
    if (vk->fn.allocCmdBufs(vk->device, &cbai, &cl->cmdBuf) != VK_SUCCESS) {
        vk->fn.destroyCmdPool(vk->device, cl->cmdPool, NULL);
        delete cl;
        return NULL;
    }

    VkDescriptorPoolSize poolSizes[7] = {
        { VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,        2048 },
        { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,        4096 },
        { VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,         4096 },
        { VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,         2048 },
        { VK_DESCRIPTOR_TYPE_SAMPLER,               2048 },
        { VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER,  1024 },
        { VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER,  1024 },
    };
    VkDescriptorPoolCreateInfo dpci = {};
    dpci.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    dpci.maxSets = 2048;
    dpci.poolSizeCount = 7;
    dpci.pPoolSizes = poolSizes;
    vk->fn.createDescPool(vk->device, &dpci, NULL, &cl->descPool);

    /* Begin recording immediately (D3D12 command lists start in open state) */
    VkCommandBufferBeginInfo bi = {};
    bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    if (vk->fn.beginCmdBuf(cl->cmdBuf, &bi) == VK_SUCCESS)
        cl->recording = 1;
    return cl;
}

extern "C" void A740VkCmdListDestroy(A740VkDevice *vk, A740VkCmdList *cl) {
    if (!vk || !cl) return;
    if (cl->descPool) vk->fn.destroyDescPool(vk->device, cl->descPool, NULL);
    if (cl->cmdPool) vk->fn.destroyCmdPool(vk->device, cl->cmdPool, NULL);
    delete cl;
}

extern "C" void A740VkCmdListReset(A740VkDevice *vk, A740VkCmdList *cl) {
    if (!vk || !cl) return;
    if (cl->isBundle) {
        cl->bundleOps.clear();
        cl->recording = 1;
        return;
    }
    if (cl->recording) {
        if (cl->inPredication && vk->hasCondRender) {
            vk->fn.cmdEndCondRender(cl->cmdBuf);
            cl->inPredication = 0;
        }
        EndRenderPassIfActive(vk, cl);
        vk->fn.endCmdBuf(cl->cmdBuf);
        cl->recording = 0;
    }
    vk->fn.resetCmdPool(vk->device, cl->cmdPool, 0);
    if (cl->descPool) vk->fn.resetDescPool(vk->device, cl->descPool, 0);

    cl->inRenderPass = 0;
    cl->inPredication = 0;
    cl->curPso = NULL;
    cl->gfxRootSig = NULL;
    cl->cmpRootSig = NULL;
    cl->gfxDescDirty = 1;
    cl->cmpDescDirty = 1;
    cl->numRtv = 0;
    cl->hasDsv = 0;
    cl->numViewports = 0;
    cl->numScissors = 0;
    cl->vtxDirtyMask = 0;
    cl->idxValid = 0;
    cl->soActiveMask = 0;
    cl->inXfb = 0;
    cl->viewInstanceMask = 0;
    cl->samplePosCount = 0;
    memset(cl->soBufs, 0, sizeof(cl->soBufs));
    memset(cl->soOffsets, 0, sizeof(cl->soOffsets));
    memset(cl->soSizes, 0, sizeof(cl->soSizes));
    memset(cl->soCounterBufs, 0, sizeof(cl->soCounterBufs));
    memset(cl->soCounterOffsets, 0, sizeof(cl->soCounterOffsets));
    memset(cl->gfxRootArgs, 0, sizeof(cl->gfxRootArgs));
    memset(cl->cmpRootArgs, 0, sizeof(cl->cmpRootArgs));

    VkCommandBufferBeginInfo bi = {};
    bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    if (vk->fn.beginCmdBuf(cl->cmdBuf, &bi) == VK_SUCCESS)
        cl->recording = 1;
}

extern "C" void A740VkCmdListClose(A740VkDevice *vk, A740VkCmdList *cl) {
    if (!vk || !cl || !cl->recording) return;
    if (cl->isBundle) {
        cl->recording = 0;
        return;
    }
    if (cl->inPredication && vk->hasCondRender) {
        vk->fn.cmdEndCondRender(cl->cmdBuf);
        cl->inPredication = 0;
    }
    EndRenderPassIfActive(vk, cl);
    vk->fn.endCmdBuf(cl->cmdBuf);
    cl->recording = 0;
}

static void FlushBindings(A740VkDevice *vk, A740VkCmdList *cl, int isCompute) {
    A740VkRootSig *rs = isCompute ? cl->cmpRootSig : cl->gfxRootSig;
    if (!rs && cl->curPso) rs = cl->curPso->rootSig;
    if (!rs || !rs->pipeLayout) return;

    VkPipelineBindPoint bp = isCompute ? VK_PIPELINE_BIND_POINT_COMPUTE : VK_PIPELINE_BIND_POINT_GRAPHICS;
    uint32_t *pushVals = isCompute ? cl->cmpPushConsts : cl->gfxPushConsts;
    if (rs->pushConstWords > 0) {
        if (rs->hasBindless && rs->zeroPushWordIdx < 64u)
            pushVals[rs->zeroPushWordIdx] = 0;
        vk->fn.cmdPushConsts(cl->cmdBuf, rs->pipeLayout, VK_SHADER_STAGE_ALL,
                             0, rs->pushConstWords * 4u, pushVals);
    }

    int &dirty = isCompute ? cl->cmpDescDirty : cl->gfxDescDirty;
    if (!dirty || rs->setLayouts.empty() || !cl->descPool) return;
    dirty = 0;

    A740VkBoundRootArg *args = isCompute ? cl->cmpRootArgs : cl->gfxRootArgs;
    uint32_t numSets = (uint32_t)rs->setLayouts.size();
    std::vector<VkDescriptorSet> sets(numSets, VK_NULL_HANDLE);

    VkDescriptorSetAllocateInfo dsai = {};
    dsai.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    dsai.descriptorPool = cl->descPool;
    dsai.descriptorSetCount = numSets;
    dsai.pSetLayouts = rs->setLayouts.data();
    if (vk->fn.allocDescSets(vk->device, &dsai, sets.data()) != VK_SUCCESS)
        return;

    std::vector<VkWriteDescriptorSet> writes;
    std::vector<VkDescriptorBufferInfo> bufInfos;
    std::vector<VkDescriptorImageInfo> imgInfos;
    std::vector<VkBufferView> texelViews;
    bufInfos.reserve(256);
    imgInfos.reserve(256);
    texelViews.reserve(64);
    writes.reserve(256);

    for (size_t pi = 0; pi < rs->params.size() && pi < 64u; pi++) {
        const A740VkRootParamMap &pm = rs->params[pi];
        const A740VkBoundRootArg &ba = args[pi];

        if (pm.type == D3D12DDI_ROOT_PARAMETER_TYPE_CBV ||
            pm.type == D3D12DDI_ROOT_PARAMETER_TYPE_SRV ||
            pm.type == D3D12DDI_ROOT_PARAMETER_TYPE_UAV) {
            VkDescriptorBufferInfo dbi = {};
            if (ba.kind == 1 && ba.buf) {
                dbi.buffer = ba.buf;
                dbi.offset = ba.bufOffset;
                dbi.range = ba.bufRange ? ba.bufRange : VK_WHOLE_SIZE;
            } else {
                dbi.buffer = vk->dummyBuf;
                dbi.offset = 0;
                dbi.range = 256;
            }
            bufInfos.push_back(dbi);
            VkWriteDescriptorSet w = {};
            w.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            w.dstSet = sets[0];
            w.dstBinding = pm.set0Binding;
            w.descriptorCount = 1;
            w.descriptorType = (pm.type == D3D12DDI_ROOT_PARAMETER_TYPE_CBV)
                ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            w.pBufferInfo = (const VkDescriptorBufferInfo *)(uintptr_t)(bufInfos.size() - 1u);
            writes.push_back(w);
        } else if (pm.type == D3D12DDI_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE &&
                   ba.kind == 2 && ba.tableGpuHandle != 0 && pm.tableSetIdx < numSets) {
            for (size_t ri = 0; ri < pm.ranges.size(); ri++) {
                const A740VkDescRangeMap &rm = pm.ranges[ri];
                uint32_t maxSlots = rm.useBindless ? std::min<uint32_t>(rm.vkDescCount, 256u) : rm.vkDescCount;
                for (uint32_t s = 0; s < maxSlots; s++) {
                    const A740VkDescriptor *d = ResolveDescHandle(vk, ba.tableGpuHandle, rm.offsetInTable + s);
                    if (!d || d->kind == A740_VK_DESC_NONE) continue;

                    VkWriteDescriptorSet w = {};
                    w.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
                    w.dstSet = sets[rm.setIdx];
                    w.descriptorCount = 1;

                    if (rm.type == D3D12DDI_DESCRIPTOR_RANGE_TYPE_CBV && d->buffer) {
                        VkDescriptorBufferInfo dbi = { d->buffer, d->byteOffset, d->byteSize ? d->byteSize : VK_WHOLE_SIZE };
                        bufInfos.push_back(dbi);
                        w.dstBinding = rm.useBindless ? rm.bindingBase : (rm.bindingBase + s);
                        w.dstArrayElement = rm.useBindless ? s : 0u;
                        w.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
                        w.pBufferInfo = (const VkDescriptorBufferInfo *)(uintptr_t)(bufInfos.size() - 1u);
                        writes.push_back(w);
                    } else if (rm.type == D3D12DDI_DESCRIPTOR_RANGE_TYPE_SAMPLER && d->sampler) {
                        VkDescriptorImageInfo dii = { d->sampler, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_UNDEFINED };
                        imgInfos.push_back(dii);
                        w.dstBinding = rm.useBindless ? rm.bindingBase : (rm.bindingBase + s);
                        w.dstArrayElement = rm.useBindless ? s : 0u;
                        w.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER;
                        w.pImageInfo = (const VkDescriptorImageInfo *)(uintptr_t)(imgInfos.size() - 1u);
                        writes.push_back(w);
                    } else if (rm.type == D3D12DDI_DESCRIPTOR_RANGE_TYPE_SRV ||
                               rm.type == D3D12DDI_DESCRIPTOR_RANGE_TYPE_UAV) {
                        int isUav = (rm.type == D3D12DDI_DESCRIPTOR_RANGE_TYPE_UAV);
                        uint32_t baseB = rm.useBindless ? rm.bindingBase : (rm.bindingBase + s * 3u);
                        if ((d->kind == A740_VK_DESC_SRV_IMAGE || d->kind == A740_VK_DESC_UAV_IMAGE) &&
                            d->imageView) {
                            VkImageLayout lay = isUav ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
                            if (d->res && d->res->image && !cl->inRenderPass)
                                TransitionImage(vk, cl, d->res, lay);
                            VkDescriptorImageInfo dii = { VK_NULL_HANDLE, d->imageView, lay };
                            imgInfos.push_back(dii);
                            w.dstBinding = baseB + 0u;
                            w.dstArrayElement = rm.useBindless ? s : 0u;
                            w.descriptorType = isUav ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE : VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
                            w.pImageInfo = (const VkDescriptorImageInfo *)(uintptr_t)(imgInfos.size() - 1u);
                            writes.push_back(w);
                        } else if ((d->kind == A740_VK_DESC_SRV_BUFFER || d->kind == A740_VK_DESC_UAV_BUFFER) &&
                                   d->buffer) {
                            VkDescriptorBufferInfo dbi = { d->buffer, d->byteOffset, d->byteSize ? d->byteSize : VK_WHOLE_SIZE };
                            bufInfos.push_back(dbi);
                            w.dstBinding = baseB + 1u;
                            w.dstArrayElement = rm.useBindless ? s : 0u;
                            w.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
                            w.pBufferInfo = (const VkDescriptorBufferInfo *)(uintptr_t)(bufInfos.size() - 1u);
                            writes.push_back(w);
                        } else if ((d->kind == A740_VK_DESC_SRV_TEXEL || d->kind == A740_VK_DESC_UAV_TEXEL) &&
                                   d->bufferView) {
                            texelViews.push_back(d->bufferView);
                            w.dstBinding = baseB + 2u;
                            w.dstArrayElement = rm.useBindless ? s : 0u;
                            w.descriptorType = isUav ? VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER
                                                     : VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER;
                            w.pTexelBufferView = (const VkBufferView *)(uintptr_t)(texelViews.size() - 1u);
                            writes.push_back(w);
                        }
                    }
                }
            }
        }
    }

    /* Fix up index-encoded pointers into final vector storage */
    for (size_t i = 0; i < writes.size(); i++) {
        VkWriteDescriptorSet &w = writes[i];
        if (w.descriptorType == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER ||
            w.descriptorType == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER) {
            w.pBufferInfo = &bufInfos[(size_t)(uintptr_t)w.pBufferInfo];
        } else if (w.descriptorType == VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE ||
                   w.descriptorType == VK_DESCRIPTOR_TYPE_STORAGE_IMAGE ||
                   w.descriptorType == VK_DESCRIPTOR_TYPE_SAMPLER) {
            w.pImageInfo = &imgInfos[(size_t)(uintptr_t)w.pImageInfo];
        } else {
            w.pTexelBufferView = &texelViews[(size_t)(uintptr_t)w.pTexelBufferView];
        }
    }

    if (!writes.empty())
        vk->fn.updateDescSets(vk->device, (uint32_t)writes.size(), writes.data(), 0, NULL);

    vk->fn.cmdBindDescSets(cl->cmdBuf, bp, rs->pipeLayout, 0, numSets, sets.data(), 0, NULL);
}

static void PrepareGraphicsDraw(A740VkDevice *vk, A740VkCmdList *cl) {
    if (!cl->recording || !cl->curPso || cl->curPso->isCompute || !cl->curPso->pipeline) return;
    /* Transition sampled textures & flush descriptors before entering dynamic render pass */
    FlushBindings(vk, cl, 0);
    BeginRenderPassIfNeeded(vk, cl);
    vk->fn.cmdBindPipe(cl->cmdBuf, VK_PIPELINE_BIND_POINT_GRAPHICS, cl->curPso->pipeline);

    if (vk->hasDynTopo)
        vk->fn.cmdSetPrimTopo(cl->cmdBuf, ToVkTopology(cl->topology));
    if (cl->numViewports > 0)
        vk->fn.cmdSetViewport(cl->cmdBuf, 0, cl->numViewports, cl->viewports);
    if (cl->numScissors > 0)
        vk->fn.cmdSetScissor(cl->cmdBuf, 0, cl->numScissors, cl->scissors);
    vk->fn.cmdSetBlendConsts(cl->cmdBuf, cl->blendFactor);
    vk->fn.cmdSetStencilRef(cl->cmdBuf, VK_STENCIL_FACE_FRONT_AND_BACK, cl->stencilRef);

    if (cl->vtxDirtyMask) {
        for (UINT s = 0; s < 16u; s++) {
            if ((cl->vtxDirtyMask & (1u << s)) && cl->vtxBufs[s]) {
                vk->fn.cmdBindVtxBufs(cl->cmdBuf, s, 1, &cl->vtxBufs[s], &cl->vtxOffsets[s]);
            }
        }
        cl->vtxDirtyMask = 0;
    }
    if (cl->idxValid && cl->idxBuf) {
        vk->fn.cmdBindIdxBuf(cl->cmdBuf, cl->idxBuf, cl->idxOffset, cl->idxType);
    }
    if (cl->soActiveMask && !cl->inXfb && vk->hasXfb) {
        for (UINT s = 0; s < 4u; s++) {
            if ((cl->soActiveMask & (1u << s)) && cl->soBufs[s]) {
                vk->fn.cmdBindXfbBufs(cl->cmdBuf, s, 1, &cl->soBufs[s], &cl->soOffsets[s], &cl->soSizes[s]);
            }
        }
        vk->fn.cmdBeginXfb(cl->cmdBuf, 0, 4, cl->soCounterBufs, cl->soCounterOffsets);
        cl->inXfb = 1;
    }
    if (cl->samplePosCount > 0 && vk->hasSampleLocs) {
        VkSampleLocationsInfoEXT sli = {};
        sli.sType = VK_STRUCTURE_TYPE_SAMPLE_LOCATIONS_INFO_EXT;
        sli.sampleLocationsPerPixel = (VkSampleCountFlagBits)cl->samplePosCount;
        sli.sampleLocationGridSize = { 1, 1 };
        sli.sampleLocationsCount = cl->samplePosCount;
        sli.pSampleLocations = cl->sampleLocs;
        vk->fn.cmdSetSampleLocs(cl->cmdBuf, &sli);
    }
}

extern "C" void A740VkCmdSetPso(A740VkCmdList *cl, A740VkPso *pso) {
    if (!cl) return;
    if (cl->isBundle) {
        A740VkBundleOp op = {};
        op.kind = A740_BOP_SET_PSO;
        op.ptr = pso;
        cl->bundleOps.push_back(std::move(op));
        return;
    }
    cl->curPso = pso;
}

extern "C" void A740VkCmdSetRootSig(A740VkCmdList *cl, int isCompute, A740VkRootSig *rs) {
    if (!cl) return;
    if (cl->isBundle) {
        A740VkBundleOp op = {};
        op.kind = A740_BOP_SET_ROOT_SIG;
        op.isCompute = isCompute;
        op.ptr = rs;
        cl->bundleOps.push_back(std::move(op));
        return;
    }
    if (isCompute) { cl->cmpRootSig = rs; cl->cmpDescDirty = 1; }
    else           { cl->gfxRootSig = rs; cl->gfxDescDirty = 1; }
}

extern "C" void A740VkCmdSetRoot32BitConsts(A740VkCmdList *cl, int isCompute,
                                            UINT rootParamIdx, UINT numVals,
                                            const void *srcData, UINT destOffsetWords) {
    if (!cl || !srcData || numVals == 0) return;
    if (cl->isBundle) {
        A740VkBundleOp op = {};
        op.kind = A740_BOP_SET_ROOT_CONSTS;
        op.isCompute = isCompute;
        op.u0 = rootParamIdx;
        op.u1 = destOffsetWords;
        const uint32_t *src = (const uint32_t *)srcData;
        op.constData.assign(src, src + numVals);
        cl->bundleOps.push_back(std::move(op));
        return;
    }
    A740VkRootSig *rs = isCompute ? cl->cmpRootSig : cl->gfxRootSig;
    if (!rs || rootParamIdx >= rs->params.size()) return;
    uint32_t base = rs->params[rootParamIdx].pushWordOffset + destOffsetWords;
    uint32_t *dst = isCompute ? cl->cmpPushConsts : cl->gfxPushConsts;
    const uint32_t *src = (const uint32_t *)srcData;
    for (UINT i = 0; i < numVals && (base + i) < 64u; i++)
        dst[base + i] = src[i];
}

extern "C" void A740VkCmdSetRootBufView(A740VkDevice *vk, A740VkCmdList *cl, int isCompute,
                                        UINT rootParamIdx, uint64_t gpuVa) {
    if (!cl || rootParamIdx >= 64u) return;
    if (cl->isBundle) {
        A740VkBundleOp op = {};
        op.kind = A740_BOP_SET_ROOT_BUF;
        op.isCompute = isCompute;
        op.u0 = rootParamIdx;
        op.u64 = gpuVa;
        cl->bundleOps.push_back(std::move(op));
        return;
    }
    A740VkBoundRootArg &ba = isCompute ? cl->cmpRootArgs[rootParamIdx] : cl->gfxRootArgs[rootParamIdx];
    ba.kind = 1;
    ba.gpuVa = gpuVa;
    ba.buf = VK_NULL_HANDLE;
    ba.bufOffset = 0;
    ba.bufRange = VK_WHOLE_SIZE;
    ResolveGpuVa(vk, gpuVa, &ba.buf, &ba.bufOffset, &ba.bufRange);
    if (isCompute) cl->cmpDescDirty = 1; else cl->gfxDescDirty = 1;
}

extern "C" void A740VkCmdSetRootDescTable(A740VkDevice *vk, A740VkCmdList *cl, int isCompute,
                                          UINT rootParamIdx, uint64_t gpuHandle) {
    (void)vk;
    if (!cl || rootParamIdx >= 64u) return;
    if (cl->isBundle) {
        A740VkBundleOp op = {};
        op.kind = A740_BOP_SET_ROOT_TABLE;
        op.isCompute = isCompute;
        op.u0 = rootParamIdx;
        op.u64 = gpuHandle;
        cl->bundleOps.push_back(std::move(op));
        return;
    }
    A740VkBoundRootArg &ba = isCompute ? cl->cmpRootArgs[rootParamIdx] : cl->gfxRootArgs[rootParamIdx];
    ba.kind = 2;
    ba.tableGpuHandle = gpuHandle;
    if (isCompute) cl->cmpDescDirty = 1; else cl->gfxDescDirty = 1;
}

extern "C" void A740VkCmdSetTopology(A740VkCmdList *cl, D3D12DDI_PRIMITIVE_TOPOLOGY topo) {
    if (!cl) return;
    if (cl->isBundle) {
        A740VkBundleOp op = {};
        op.kind = A740_BOP_SET_TOPO;
        op.u0 = (uint32_t)topo;
        cl->bundleOps.push_back(std::move(op));
        return;
    }
    cl->topology = topo;
}

extern "C" void A740VkCmdSetViewports(A740VkCmdList *cl, UINT count, const D3D12DDI_VIEWPORT *vps) {
    if (!cl || !vps) return;
    cl->numViewports = count > 16u ? 16u : count;
    for (UINT i = 0; i < cl->numViewports; i++) {
        /* Flip Y via VK_KHR_maintenance1 (core 1.1) negative viewport height so D3D12 +Y-up NDC matches Vulkan! */
        cl->viewports[i].x = vps[i].TopLeftX;
        cl->viewports[i].y = vps[i].TopLeftY + vps[i].Height;
        cl->viewports[i].width = vps[i].Width;
        cl->viewports[i].height = -vps[i].Height;
        cl->viewports[i].minDepth = vps[i].MinDepth;
        cl->viewports[i].maxDepth = vps[i].MaxDepth;
    }
}

extern "C" void A740VkCmdSetScissors(A740VkCmdList *cl, UINT count, const D3D12DDI_RECT *rects) {
    if (!cl || !rects) return;
    cl->numScissors = count > 16u ? 16u : count;
    for (UINT i = 0; i < cl->numScissors; i++) {
        int32_t x = rects[i].left < 0 ? 0 : (int32_t)rects[i].left;
        int32_t y = rects[i].top < 0 ? 0 : (int32_t)rects[i].top;
        int32_t w = (int32_t)rects[i].right - x;
        int32_t h = (int32_t)rects[i].bottom - y;
        cl->scissors[i].offset = { x, y };
        cl->scissors[i].extent = { (uint32_t)(w > 0 ? w : 0), (uint32_t)(h > 0 ? h : 0) };
    }
}

extern "C" void A740VkCmdSetBlendFactor(A740VkCmdList *cl, const FLOAT factor[4]) {
    if (!cl || !factor) return;
    if (cl->isBundle) {
        A740VkBundleOp op = {};
        op.kind = A740_BOP_SET_BLEND;
        memcpy(op.f4, factor, sizeof(op.f4));
        cl->bundleOps.push_back(std::move(op));
        return;
    }
    memcpy(cl->blendFactor, factor, sizeof(cl->blendFactor));
}

extern "C" void A740VkCmdSetStencilRef(A740VkCmdList *cl, UINT ref) {
    if (!cl) return;
    if (cl->isBundle) {
        A740VkBundleOp op = {};
        op.kind = A740_BOP_SET_STENCIL;
        op.u0 = ref;
        cl->bundleOps.push_back(std::move(op));
        return;
    }
    cl->stencilRef = ref;
}

extern "C" void A740VkCmdSetDepthBounds(A740VkCmdList *cl, FLOAT minD, FLOAT maxD) {
    if (!cl) return;
    cl->minDepthBounds = minD;
    cl->maxDepthBounds = maxD;
}

extern "C" void A740VkCmdSetIndexBuffer(A740VkDevice *vk, A740VkCmdList *cl,
                                        const D3D12DDI_INDEX_BUFFER_VIEW *view) {
    if (!vk || !cl) return;
    if (cl->isBundle) {
        A740VkBundleOp op = {};
        op.kind = A740_BOP_SET_IB;
        op.u0 = view ? 1u : 0u;
        if (view) op.ibv = *view;
        cl->bundleOps.push_back(std::move(op));
        return;
    }
    if (!view || view->BufferLocation == 0) { cl->idxValid = 0; return; }
    uint64_t off = 0, avail = 0;
    if (ResolveGpuVa(vk, view->BufferLocation, &cl->idxBuf, &off, &avail)) {
        cl->idxOffset = off;
        cl->idxType = (view->Format == DXGI_FORMAT_R16_UINT) ? VK_INDEX_TYPE_UINT16 : VK_INDEX_TYPE_UINT32;
        cl->idxValid = 1;
    }
}

extern "C" void A740VkCmdSetVertexBuffers(A740VkDevice *vk, A740VkCmdList *cl,
                                          UINT startSlot, UINT numViews,
                                          const D3D12DDI_VERTEX_BUFFER_VIEW *views) {
    if (!vk || !cl || !views) return;
    if (cl->isBundle) {
        A740VkBundleOp op = {};
        op.kind = A740_BOP_SET_VB;
        op.u0 = startSlot;
        op.vbvs.assign(views, views + numViews);
        cl->bundleOps.push_back(std::move(op));
        return;
    }
    for (UINT i = 0; i < numViews && (startSlot + i) < 16u; i++) {
        UINT slot = startSlot + i;
        uint64_t off = 0, avail = 0;
        if (views[i].BufferLocation && ResolveGpuVa(vk, views[i].BufferLocation, &cl->vtxBufs[slot], &off, &avail)) {
            cl->vtxOffsets[slot] = off;
            cl->vtxDirtyMask |= (1u << slot);
        }
    }
}

extern "C" void A740VkCmdSetRenderTargets(A740VkDevice *vk, A740VkCmdList *cl,
                                          UINT numRtv, const A740VkDescriptor *rtvs,
                                          const A740VkDescriptor *dsv) {
    if (!vk || !cl) return;
    EndRenderPassIfActive(vk, cl);
    cl->numRtv = numRtv > 8u ? 8u : numRtv;
    for (UINT i = 0; i < cl->numRtv; i++) cl->rtvs[i] = rtvs[i];
    if (dsv) { cl->dsv = *dsv; cl->hasDsv = 1; }
    else     { cl->hasDsv = 0; }
}

extern "C" void A740VkCmdClearRtv(A740VkDevice *vk, A740VkCmdList *cl,
                                  const A740VkDescriptor *rtv, const FLOAT color[4],
                                  UINT numRects, const D3D12DDI_RECT *rects) {
    if (!vk || !cl || !cl->recording || !rtv || !rtv->res || !rtv->res->image || !color) return;
    A740VkResource *res = rtv->res;
    VkClearColorValue cc = {};
    memcpy(cc.float32, color, sizeof(cc.float32));

    /* Sub-rectangle RTV clears use Vulkan 1.3 dynamic rendering + vkCmdClearAttachments */
    if (numRects > 0 && rects != NULL && rtv->imageView != VK_NULL_HANDLE &&
        vk->fn.cmdClearAttachments && vk->fn.cmdBeginRendering && vk->fn.cmdEndRendering) {
        EndRenderPassIfActive(vk, cl);
        TransitionImage(vk, cl, res, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);

        uint32_t rtW = rtv->width ? rtv->width : (uint32_t)res->width;
        uint32_t rtH = rtv->height ? rtv->height : res->height;
        std::vector<VkClearRect> vkRects;
        vkRects.reserve(numRects);
        for (UINT i = 0; i < numRects; i++) {
            int32_t x0 = rects[i].left < 0 ? 0 : (int32_t)rects[i].left;
            int32_t y0 = rects[i].top < 0 ? 0 : (int32_t)rects[i].top;
            int32_t x1 = (int32_t)rects[i].right > (int32_t)rtW ? (int32_t)rtW : (int32_t)rects[i].right;
            int32_t y1 = (int32_t)rects[i].bottom > (int32_t)rtH ? (int32_t)rtH : (int32_t)rects[i].bottom;
            if (x1 <= x0 || y1 <= y0) continue;
            VkClearRect cr = {};
            cr.rect.offset = { x0, y0 };
            cr.rect.extent = { (uint32_t)(x1 - x0), (uint32_t)(y1 - y0) };
            cr.baseArrayLayer = 0;
            cr.layerCount = 1;
            vkRects.push_back(cr);
        }
        if (vkRects.empty()) return;

        VkRenderingAttachmentInfo ca = {};
        ca.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
        ca.imageView = rtv->imageView;
        ca.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        ca.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
        ca.storeOp = VK_ATTACHMENT_STORE_OP_STORE;

        VkRenderingInfo ri = {};
        ri.sType = VK_STRUCTURE_TYPE_RENDERING_INFO;
        ri.renderArea.offset = { 0, 0 };
        ri.renderArea.extent = { rtW, rtH };
        ri.layerCount = 1;
        ri.colorAttachmentCount = 1;
        ri.pColorAttachments = &ca;

        VkClearAttachment clearAtt = {};
        clearAtt.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        clearAtt.colorAttachment = 0;
        clearAtt.clearValue.color = cc;

        vk->fn.cmdBeginRendering(cl->cmdBuf, &ri);
        vk->fn.cmdClearAttachments(cl->cmdBuf, 1, &clearAtt, (uint32_t)vkRects.size(), vkRects.data());
        vk->fn.cmdEndRendering(cl->cmdBuf);
        return;
    }

    TransitionImage(vk, cl, res, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    VkImageSubresourceRange range = { VK_IMAGE_ASPECT_COLOR_BIT, rtv->mipLevel, 1, rtv->arraySlice, 1 };
    vk->fn.cmdClearColorImg(cl->cmdBuf, res->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &cc, 1, &range);
}

extern "C" void A740VkCmdClearDsv(A740VkDevice *vk, A740VkCmdList *cl,
                                  const A740VkDescriptor *dsv, UINT clearFlags,
                                  FLOAT depth, UINT8 stencil) {
    if (!vk || !cl || !cl->recording || !dsv || !dsv->res || !dsv->res->image) return;
    A740VkResource *res = dsv->res;
    TransitionImage(vk, cl, res, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    VkClearDepthStencilValue cds = { depth, stencil };
    VkImageAspectFlags asp = 0;
    if (clearFlags & 1u) asp |= VK_IMAGE_ASPECT_DEPTH_BIT;
    if ((clearFlags & 2u) && A740VkFormatHasStencil(res->format)) asp |= VK_IMAGE_ASPECT_STENCIL_BIT;
    if (!asp) asp = res->aspect;
    VkImageSubresourceRange range = { asp, dsv->mipLevel, 1, dsv->arraySlice, 1 };
    vk->fn.cmdClearDsImg(cl->cmdBuf, res->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &cds, 1, &range);
}

static void ClearUavCommon(A740VkDevice *vk, A740VkCmdList *cl,
                           const A740VkDescriptor *uav, A740VkResource *res,
                           const uint32_t uvals[4], const float fvals[4], int isFloat) {
    if (!vk || !cl || !cl->recording || !res) return;
    EndRenderPassIfActive(vk, cl);
    if (res->buf != VK_NULL_HANDLE) {
        uint64_t off = (uav && uav->byteSize > 0) ? uav->byteOffset : res->heapOffset;
        uint64_t sz  = (uav && uav->byteSize > 0) ? uav->byteSize   : res->width;
        uint64_t alignedOff = off & ~3ULL;
        uint64_t alignedSz  = sz & ~3ULL;
        if (alignedSz > 0) {
            uint32_t fillWord = uvals[0];
            if (isFloat) memcpy(&fillWord, &fvals[0], 4);
            vk->fn.cmdFillBuf(cl->cmdBuf, res->buf, alignedOff, alignedSz, fillWord);
        }
        return;
    }
    if (res->image != VK_NULL_HANDLE) {
        TransitionImage(vk, cl, res, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        VkClearColorValue cc = {};
        if (isFloat) memcpy(cc.float32, fvals, sizeof(cc.float32));
        else         memcpy(cc.uint32, uvals, sizeof(cc.uint32));
        VkImageSubresourceRange range = {
            VK_IMAGE_ASPECT_COLOR_BIT,
            uav ? uav->mipLevel : 0u, 1u,
            uav ? uav->arraySlice : 0u, 1u
        };
        vk->fn.cmdClearColorImg(cl->cmdBuf, res->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &cc, 1, &range);
    }
}

extern "C" void A740VkCmdClearUavUint(A740VkDevice *vk, A740VkCmdList *cl,
                                      const A740VkDescriptor *uav, A740VkResource *res,
                                      const UINT vals[4]) {
    if (!vals) return;
    uint32_t uv[4] = { vals[0], vals[1], vals[2], vals[3] };
    float fv[4] = { 0, 0, 0, 0 };
    ClearUavCommon(vk, cl, uav, res, uv, fv, 0);
}

extern "C" void A740VkCmdClearUavFloat(A740VkDevice *vk, A740VkCmdList *cl,
                                       const A740VkDescriptor *uav, A740VkResource *res,
                                       const FLOAT vals[4]) {
    if (!vals) return;
    uint32_t uv[4] = { 0, 0, 0, 0 };
    ClearUavCommon(vk, cl, uav, res, uv, vals, 1);
}

extern "C" void A740VkCmdSetPredication(A740VkDevice *vk, A740VkCmdList *cl,
                                        A740VkResource *res, uint64_t offset,
                                        D3D12DDI_PREDICATION_OP op) {
    if (!vk || !cl || !cl->recording || cl->isBundle || !vk->hasCondRender) return;
    if (cl->inPredication) {
        vk->fn.cmdEndCondRender(cl->cmdBuf);
        cl->inPredication = 0;
    }
    if (!res || !res->buf) return;
    VkConditionalRenderingBeginInfoEXT crbi = {};
    crbi.sType = VK_STRUCTURE_TYPE_CONDITIONAL_RENDERING_BEGIN_INFO_EXT;
    crbi.buffer = res->buf;
    crbi.offset = res->heapOffset + offset;
    /* D3D12_PREDICATION_OP_EQUAL_ZERO = 0 (skip if == 0 -> default VK conditional rendering skips on 0),
     * D3D12_PREDICATION_OP_NOT_EQUAL_ZERO = 1 (skip if != 0 -> INVERTED_BIT_EXT). */
    crbi.flags = (op == D3D12DDI_PREDICATION_OP_NOT_EQUAL_ZERO) ? VK_CONDITIONAL_RENDERING_INVERTED_BIT_EXT : 0u;
    vk->fn.cmdBeginCondRender(cl->cmdBuf, &crbi);
    cl->inPredication = 1;
}

extern "C" void A740VkCmdSetSoTargets(A740VkDevice *vk, A740VkCmdList *cl,
                                      UINT startSlot, UINT numViews,
                                      const D3D12DDI_STREAM_OUTPUT_BUFFER_VIEW *views) {
    if (!vk || !cl || cl->isBundle) return;
    if (cl->inXfb && vk->hasXfb) {
        vk->fn.cmdEndXfb(cl->cmdBuf, 0, 4, cl->soCounterBufs, cl->soCounterOffsets);
        cl->inXfb = 0;
    }
    for (UINT i = 0; i < numViews && (startSlot + i) < 4u; i++) {
        UINT slot = startSlot + i;
        cl->soActiveMask &= ~(1u << slot);
        cl->soBufs[slot] = VK_NULL_HANDLE;
        cl->soOffsets[slot] = 0;
        cl->soSizes[slot] = 0;
        cl->soCounterBufs[slot] = VK_NULL_HANDLE;
        cl->soCounterOffsets[slot] = 0;
        if (views && views[i].BufferLocation && views[i].SizeInBytes > 0) {
            uint64_t off = 0, avail = 0;
            if (ResolveGpuVa(vk, views[i].BufferLocation, &cl->soBufs[slot], &off, &avail)) {
                cl->soOffsets[slot] = off;
                cl->soSizes[slot] = views[i].SizeInBytes <= avail ? views[i].SizeInBytes : avail;
                cl->soActiveMask |= (1u << slot);
            }
            if (views[i].BufferFilledSizeLocation) {
                uint64_t coff = 0, cavail = 0;
                if (ResolveGpuVa(vk, views[i].BufferFilledSizeLocation, &cl->soCounterBufs[slot], &coff, &cavail)) {
                    cl->soCounterOffsets[slot] = coff;
                }
            }
        }
    }
}

extern "C" void A740VkCmdSetSamplePositions(A740VkDevice *vk, A740VkCmdList *cl,
                                            UINT numSamplesPerPixel, UINT numPixels,
                                            const D3D12DDI_SAMPLE_POSITION *positions) {
    (void)vk; (void)numPixels;
    if (!cl || cl->isBundle) return;
    if (numSamplesPerPixel == 0 || !positions) {
        cl->samplePosCount = 0;
        return;
    }
    UINT cnt = numSamplesPerPixel > 16u ? 16u : numSamplesPerPixel;
    cl->samplePosCount = cnt;
    for (UINT i = 0; i < cnt; i++) {
        /* D3D12 sample positions are signed [-8..7] in 1/16 pixel increments -> Vulkan [0..1) */
        cl->sampleLocs[i].x = ((float)positions[i].X + 8.0f) / 16.0f;
        cl->sampleLocs[i].y = ((float)positions[i].Y + 8.0f) / 16.0f;
    }
}

extern "C" void A740VkCmdSetViewInstanceMask(A740VkCmdList *cl, UINT mask) {
    if (!cl || cl->isBundle) return;
    cl->viewInstanceMask = mask;
}

static inline uint64_t TileKey(UINT sub, UINT x, UINT y, UINT z) {
    return ((uint64_t)(sub & 0xFFFFu) << 48) |
           ((uint64_t)(z & 0xFFFFu) << 32) |
           ((uint64_t)(y & 0xFFFFu) << 16) |
           (uint64_t)(x & 0xFFFFu);
}

static void TileDimsForBpp(uint32_t bpp, UINT *outW, UINT *outH) {
    /* Standard D3D12 64 KiB 2D tile dimensions */
    if (bpp <= 1u)      { *outW = 256u; *outH = 256u; }
    else if (bpp <= 2u) { *outW = 256u; *outH = 128u; }
    else if (bpp <= 4u) { *outW = 128u; *outH = 128u; }
    else if (bpp <= 8u) { *outW = 128u; *outH = 64u; }
    else                { *outW = 64u;  *outH = 64u; }
}

extern "C" void A740VkQueueUpdateTileMappings(A740VkDevice *vk, A740VkResource *res,
                                              UINT numRegions,
                                              const D3D12DDI_TILED_RESOURCE_COORDINATE *coords,
                                              const D3D12DDI_TILE_REGION_SIZE *sizes,
                                              A740VkHeap *heap, UINT numRanges,
                                              const D3D12DDI_TILE_RANGE_FLAGS *rangeFlags,
                                              const UINT *heapOffsets, const UINT *tileCounts) {
    if (!vk || !res || numRegions == 0 || !coords) return;
    EnterCriticalSection(&vk->lock);
    UINT rIdx = 0, rRem = (tileCounts && numRanges > 0) ? tileCounts[0] : 0u;
    UINT curHeapTile = (heapOffsets && numRanges > 0) ? heapOffsets[0] : 0u;
    D3D12DDI_TILE_RANGE_FLAGS curFlag = (rangeFlags && numRanges > 0) ? rangeFlags[0] : D3D12DDI_TILE_RANGE_FLAG_NONE;

    for (UINT ri = 0; ri < numRegions; ri++) {
        UINT w = (sizes && sizes[ri].UseBox && sizes[ri].Width)  ? sizes[ri].Width  : (sizes ? sizes[ri].NumTiles : 1u);
        UINT h = (sizes && sizes[ri].UseBox && sizes[ri].Height) ? sizes[ri].Height : 1u;
        UINT d = (sizes && sizes[ri].UseBox && sizes[ri].Depth)  ? sizes[ri].Depth  : 1u;
        if (w == 0) w = 1;
        for (UINT dz = 0; dz < d; dz++) {
            for (UINT dy = 0; dy < h; dy++) {
                for (UINT dx = 0; dx < w; dx++) {
                    while (numRanges > 0 && rIdx < numRanges && rRem == 0 && tileCounts) {
                        rIdx++;
                        if (rIdx < numRanges) {
                            rRem = tileCounts[rIdx];
                            curHeapTile = heapOffsets ? heapOffsets[rIdx] : 0u;
                            curFlag = rangeFlags ? rangeFlags[rIdx] : D3D12DDI_TILE_RANGE_FLAG_NONE;
                        }
                    }
                    uint64_t k = TileKey(coords[ri].Subresource, coords[ri].X + dx, coords[ri].Y + dy, coords[ri].Z + dz);
                    if (curFlag == D3D12DDI_TILE_RANGE_FLAG_NULL || heap == NULL) {
                        res->tileMap.erase(k);
                    } else if (curFlag != D3D12DDI_TILE_RANGE_FLAG_SKIP) {
                        res->tileMap[k] = { heap, curHeapTile };
                        if (curFlag != D3D12DDI_TILE_RANGE_FLAG_REUSE_SINGLE_TILE)
                            curHeapTile++;
                    }
                    if (rRem > 0) rRem--;
                }
            }
        }
    }
    LeaveCriticalSection(&vk->lock);
}

extern "C" void A740VkQueueCopyTileMappings(A740VkDevice *vk,
                                            A740VkResource *dstRes, const D3D12DDI_TILED_RESOURCE_COORDINATE *dstCoord,
                                            A740VkResource *srcRes, const D3D12DDI_TILED_RESOURCE_COORDINATE *srcCoord,
                                            const D3D12DDI_TILE_REGION_SIZE *size) {
    if (!vk || !dstRes || !srcRes || !dstCoord || !srcCoord || !size) return;
    UINT w = (size->UseBox && size->Width)  ? size->Width  : (size->NumTiles ? size->NumTiles : 1u);
    UINT h = (size->UseBox && size->Height) ? size->Height : 1u;
    UINT d = (size->UseBox && size->Depth)  ? size->Depth  : 1u;
    EnterCriticalSection(&vk->lock);
    for (UINT dz = 0; dz < d; dz++) {
        for (UINT dy = 0; dy < h; dy++) {
            for (UINT dx = 0; dx < w; dx++) {
                uint64_t sk = TileKey(srcCoord->Subresource, srcCoord->X + dx, srcCoord->Y + dy, srcCoord->Z + dz);
                uint64_t dk = TileKey(dstCoord->Subresource, dstCoord->X + dx, dstCoord->Y + dy, dstCoord->Z + dz);
                auto it = srcRes->tileMap.find(sk);
                if (it != srcRes->tileMap.end()) dstRes->tileMap[dk] = it->second;
                else dstRes->tileMap.erase(dk);
            }
        }
    }
    LeaveCriticalSection(&vk->lock);
}

extern "C" void A740VkCmdCopyTiles(A740VkDevice *vk, A740VkCmdList *cl,
                                   A740VkResource *tiledRes,
                                   const D3D12DDI_TILED_RESOURCE_COORDINATE *coord,
                                   const D3D12DDI_TILE_REGION_SIZE *size,
                                   A740VkResource *bufRes, uint64_t bufOffset,
                                   D3D12DDI_TILE_COPY_FLAGS flags) {
    if (!vk || !cl || !cl->recording || cl->isBundle || !tiledRes || !coord || !size || !bufRes || !bufRes->buf)
        return;
    EndRenderPassIfActive(vk, cl);
    int toTiled = (flags & D3D12DDI_TILE_COPY_FLAG_SWIZZLED_TILED_RESOURCE_TO_LINEAR_BUFFER) == 0;
    UINT numTiles = size->NumTiles ? size->NumTiles : 1u;

    if (tiledRes->buf != VK_NULL_HANDLE) {
        uint64_t tileByteOff = (uint64_t)coord->X * 65536ULL;
        uint64_t bytes = (uint64_t)numTiles * 65536ULL;
        VkBufferCopy bc = {};
        bc.size = bytes;
        if (toTiled) {
            bc.srcOffset = bufRes->heapOffset + bufOffset;
            bc.dstOffset = tiledRes->heapOffset + tileByteOff;
            vk->fn.cmdCopyBuf(cl->cmdBuf, bufRes->buf, tiledRes->buf, 1, &bc);
        } else {
            bc.srcOffset = tiledRes->heapOffset + tileByteOff;
            bc.dstOffset = bufRes->heapOffset + bufOffset;
            vk->fn.cmdCopyBuf(cl->cmdBuf, tiledRes->buf, bufRes->buf, 1, &bc);
        }
        return;
    }
    if (tiledRes->image == VK_NULL_HANDLE) return;

    uint32_t bpp = A740VkFormatBlockSize(tiledRes->format);
    if (bpp == 0) bpp = 4u;
    UINT tw = 128u, th = 128u;
    TileDimsForBpp(bpp, &tw, &th);
    UINT rw = (size->UseBox && size->Width)  ? size->Width  : numTiles;
    UINT rh = (size->UseBox && size->Height) ? size->Height : 1u;
    UINT rd = (size->UseBox && size->Depth)  ? size->Depth  : 1u;
    UINT mip = coord->Subresource % (tiledRes->mipLevels ? tiledRes->mipLevels : 1u);
    UINT layer = coord->Subresource / (tiledRes->mipLevels ? tiledRes->mipLevels : 1u);
    uint32_t mipW = (uint32_t)(tiledRes->width >> mip); if (mipW == 0) mipW = 1u;
    uint32_t mipH = tiledRes->height >> mip;           if (mipH == 0) mipH = 1u;

    TransitionImage(vk, cl, tiledRes,
                    toTiled ? VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL : VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    uint64_t curBufOff = bufRes->heapOffset + bufOffset;
    for (UINT dz = 0; dz < rd; dz++) {
        for (UINT dy = 0; dy < rh; dy++) {
            for (UINT dx = 0; dx < rw; dx++) {
                uint32_t px = (coord->X + dx) * tw;
                uint32_t py = (coord->Y + dy) * th;
                if (px >= mipW || py >= mipH) { curBufOff += 65536ULL; continue; }
                uint32_t cw = (px + tw > mipW) ? (mipW - px) : tw;
                uint32_t ch = (py + th > mipH) ? (mipH - py) : th;
                VkBufferImageCopy bic = {};
                bic.bufferOffset = curBufOff;
                bic.bufferRowLength = tw;
                bic.bufferImageHeight = th;
                bic.imageSubresource = { tiledRes->aspect, mip, layer + coord->Z + dz, 1 };
                bic.imageOffset = { (int32_t)px, (int32_t)py, 0 };
                bic.imageExtent = { cw, ch, 1 };
                if (toTiled)
                    vk->fn.cmdCopyBufToImg(cl->cmdBuf, bufRes->buf, tiledRes->image,
                                           VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &bic);
                else
                    vk->fn.cmdCopyImgToBuf(cl->cmdBuf, tiledRes->image,
                                           VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, bufRes->buf, 1, &bic);
                curBufOff += 65536ULL;
            }
        }
    }
}

extern "C" void A740VkCmdDraw(A740VkDevice *vk, A740VkCmdList *cl,
                              UINT vertCount, UINT instCount, UINT startVert, UINT startInst) {
    if (!vk || !cl || !cl->recording) return;
    if (cl->isBundle) {
        A740VkBundleOp op = {};
        op.kind = A740_BOP_DRAW;
        op.u0 = vertCount; op.u1 = instCount; op.u2 = startVert; op.u3 = startInst;
        cl->bundleOps.push_back(std::move(op));
        return;
    }
    if (!cl->curPso || cl->curPso->isCompute) return;
    PrepareGraphicsDraw(vk, cl);
    vk->fn.cmdDraw(cl->cmdBuf, vertCount, instCount, startVert, startInst);
}

extern "C" void A740VkCmdDrawIndexed(A740VkDevice *vk, A740VkCmdList *cl,
                                     UINT idxCount, UINT instCount, UINT startIdx,
                                     INT baseVert, UINT startInst) {
    if (!vk || !cl || !cl->recording) return;
    if (cl->isBundle) {
        A740VkBundleOp op = {};
        op.kind = A740_BOP_DRAW_INDEXED;
        op.u0 = idxCount; op.u1 = instCount; op.u2 = startIdx; op.i0 = baseVert; op.u3 = startInst;
        cl->bundleOps.push_back(std::move(op));
        return;
    }
    if (!cl->curPso || cl->curPso->isCompute) return;
    PrepareGraphicsDraw(vk, cl);
    vk->fn.cmdDrawIndexed(cl->cmdBuf, idxCount, instCount, startIdx, baseVert, startInst);
}

extern "C" void A740VkCmdDispatch(A740VkDevice *vk, A740VkCmdList *cl, UINT gx, UINT gy, UINT gz) {
    if (!vk || !cl || !cl->recording) return;
    if (cl->isBundle) {
        A740VkBundleOp op = {};
        op.kind = A740_BOP_DISPATCH;
        op.u0 = gx; op.u1 = gy; op.u2 = gz;
        cl->bundleOps.push_back(std::move(op));
        return;
    }
    if (!cl->curPso || !cl->curPso->isCompute || !cl->curPso->pipeline) return;
    EndRenderPassIfActive(vk, cl);
    vk->fn.cmdBindPipe(cl->cmdBuf, VK_PIPELINE_BIND_POINT_COMPUTE, cl->curPso->pipeline);
    FlushBindings(vk, cl, 1);
    vk->fn.cmdDispatch(cl->cmdBuf, gx, gy, gz);
}

extern "C" void A740VkCmdExecuteIndirect(A740VkDevice *vk, A740VkCmdList *cl,
                                         A740VkCmdSig *sig, UINT maxCmds,
                                         A740VkResource *argRes, uint64_t argOff) {
    if (!vk || !cl || !cl->recording || !sig || !argRes || !argRes->buf || maxCmds == 0) return;
    if (cl->isBundle) {
        A740VkBundleOp op = {};
        op.kind = A740_BOP_EXEC_INDIRECT;
        op.ptr = sig;
        op.u0 = maxCmds;
        op.u64 = argOff;
        op.u1 = (uint32_t)((uintptr_t)argRes & 0xffffffffu);
        op.u2 = (uint32_t)(((uintptr_t)argRes >> 32) & 0xffffffffu);
        cl->bundleOps.push_back(std::move(op));
        return;
    }
    uint64_t off = argRes->heapOffset + argOff + sig->actionOffset;
    if (sig->actionType == D3D12DDI_INDIRECT_ARGUMENT_TYPE_DISPATCH) {
        if (!cl->curPso || !cl->curPso->isCompute || !cl->curPso->pipeline) return;
        EndRenderPassIfActive(vk, cl);
        vk->fn.cmdBindPipe(cl->cmdBuf, VK_PIPELINE_BIND_POINT_COMPUTE, cl->curPso->pipeline);
        FlushBindings(vk, cl, 1);
        for (UINT i = 0; i < maxCmds; i++)
            vk->fn.cmdDispatchIndirect(cl->cmdBuf, argRes->buf, off + (uint64_t)i * sig->byteStride);
    } else if (sig->actionType == D3D12DDI_INDIRECT_ARGUMENT_TYPE_DRAW_INDEXED) {
        PrepareGraphicsDraw(vk, cl);
        vk->fn.cmdDrawIdxIndirect(cl->cmdBuf, argRes->buf, off, maxCmds, sig->byteStride);
    } else {
        PrepareGraphicsDraw(vk, cl);
        vk->fn.cmdDrawIndirect(cl->cmdBuf, argRes->buf, off, maxCmds, sig->byteStride);
    }
}

extern "C" void A740VkCmdExecuteBundle(A740VkDevice *vk, A740VkCmdList *primaryCl, A740VkCmdList *bundleCl) {
    if (!vk || !primaryCl || !primaryCl->recording || primaryCl->isBundle || !bundleCl || !bundleCl->isBundle)
        return;
    for (size_t i = 0; i < bundleCl->bundleOps.size(); i++) {
        const A740VkBundleOp &op = bundleCl->bundleOps[i];
        switch (op.kind) {
        case A740_BOP_SET_PSO:
            A740VkCmdSetPso(primaryCl, (A740VkPso *)op.ptr);
            break;
        case A740_BOP_SET_ROOT_SIG:
            A740VkCmdSetRootSig(primaryCl, op.isCompute, (A740VkRootSig *)op.ptr);
            break;
        case A740_BOP_SET_ROOT_CONSTS:
            if (!op.constData.empty())
                A740VkCmdSetRoot32BitConsts(primaryCl, op.isCompute, op.u0, (UINT)op.constData.size(),
                                           op.constData.data(), op.u1);
            break;
        case A740_BOP_SET_ROOT_BUF:
            A740VkCmdSetRootBufView(vk, primaryCl, op.isCompute, op.u0, op.u64);
            break;
        case A740_BOP_SET_ROOT_TABLE:
            A740VkCmdSetRootDescTable(vk, primaryCl, op.isCompute, op.u0, op.u64);
            break;
        case A740_BOP_SET_TOPO:
            A740VkCmdSetTopology(primaryCl, (D3D12DDI_PRIMITIVE_TOPOLOGY)op.u0);
            break;
        case A740_BOP_SET_BLEND:
            A740VkCmdSetBlendFactor(primaryCl, op.f4);
            break;
        case A740_BOP_SET_STENCIL:
            A740VkCmdSetStencilRef(primaryCl, op.u0);
            break;
        case A740_BOP_SET_IB:
            A740VkCmdSetIndexBuffer(vk, primaryCl, op.u0 ? &op.ibv : NULL);
            break;
        case A740_BOP_SET_VB:
            if (!op.vbvs.empty())
                A740VkCmdSetVertexBuffers(vk, primaryCl, op.u0, (UINT)op.vbvs.size(), op.vbvs.data());
            break;
        case A740_BOP_DRAW:
            A740VkCmdDraw(vk, primaryCl, op.u0, op.u1, op.u2, op.u3);
            break;
        case A740_BOP_DRAW_INDEXED:
            A740VkCmdDrawIndexed(vk, primaryCl, op.u0, op.u1, op.u2, op.i0, op.u3);
            break;
        case A740_BOP_DISPATCH:
            A740VkCmdDispatch(vk, primaryCl, op.u0, op.u1, op.u2);
            break;
        case A740_BOP_EXEC_INDIRECT: {
            A740VkResource *argRes = (A740VkResource *)(uintptr_t)(((uint64_t)op.u2 << 32) | (uint64_t)op.u1);
            A740VkCmdExecuteIndirect(vk, primaryCl, (A740VkCmdSig *)op.ptr, op.u0, argRes, op.u64);
            break;
        }
        default:
            break;
        }
    }
}

extern "C" void A740VkCmdCopyBufferRegion(A740VkDevice *vk, A740VkCmdList *cl,
                                          A740VkResource *dst, uint64_t dstOff,
                                          A740VkResource *src, uint64_t srcOff, uint64_t bytes) {
    if (!vk || !cl || !cl->recording || !dst || !src || !dst->buf || !src->buf || bytes == 0) return;
    EndRenderPassIfActive(vk, cl);
    VkBufferCopy reg = { src->heapOffset + srcOff, dst->heapOffset + dstOff, bytes };
    vk->fn.cmdCopyBuf(cl->cmdBuf, src->buf, dst->buf, 1, &reg);
}

static void DecodePitchedLayout(D3D12DDIARG_PLACED_RESOURCE loc, DXGI_FORMAT *fmt,
                                uint32_t *w, uint32_t *h, uint32_t *d, uint32_t *pitch) {
    if (loc.Layout == D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED && loc.pLayout) {
        const D3D12DDIARG_PHYSICAL_SUBRESOURCE_PITCHED_LAYOUT *p =
            (const D3D12DDIARG_PHYSICAL_SUBRESOURCE_PITCHED_LAYOUT *)loc.pLayout;
        *fmt = p->Format; *w = p->PhysicalWidth; *h = p->PhysicalHeight; *d = p->PhysicalDepth; *pitch = p->Pitch;
    } else if (loc.Layout == D3D12DDI_RL_PLACED_VIRTUAL_SUBRESOURCE_PITCHED && loc.pLayout) {
        const D3D12DDIARG_VIRTUAL_SUBRESOURCE_PITCHED_LAYOUT *p =
            (const D3D12DDIARG_VIRTUAL_SUBRESOURCE_PITCHED_LAYOUT *)loc.pLayout;
        *fmt = p->Format; *w = p->VirtualWidth; *h = p->VirtualHeight; *d = p->VirtualDepth; *pitch = p->Pitch;
    }
}

extern "C" void A740VkCmdCopyTextureRegion(A740VkDevice *vk, A740VkCmdList *cl,
                                           A740VkResource *dst, uint64_t dstOff,
                                           D3D12DDIARG_PLACED_RESOURCE dstLoc,
                                           UINT dstX, UINT dstY, UINT dstZ,
                                           A740VkResource *src, uint64_t srcOff,
                                           D3D12DDIARG_PLACED_RESOURCE srcLoc,
                                           const D3D12DDI_BOX *srcBox) {
    if (!vk || !cl || !cl->recording || !dst || !src) return;
    EndRenderPassIfActive(vk, cl);

    int dstIsTex = (dstLoc.Layout == D3D12DDI_RL_SELECT_SUBRESOURCE && dst->image != VK_NULL_HANDLE);
    int srcIsTex = (srcLoc.Layout == D3D12DDI_RL_SELECT_SUBRESOURCE && src->image != VK_NULL_HANDLE);

    if (dstIsTex && !srcIsTex && src->buf) {
        /* Buffer -> Image upload */
        uint32_t sub = (uint32_t)dstOff;
        uint32_t mip = sub % dst->mipLevels;
        uint32_t layer = sub / dst->mipLevels;
        DXGI_FORMAT pf = dst->format;
        uint32_t pw = (uint32_t)std::max<uint64_t>(1ULL, dst->width >> mip);
        uint32_t ph = std::max<uint32_t>(1U, dst->height >> mip);
        uint32_t pd = 1, pitch = dst->rowPitch;
        DecodePitchedLayout(srcLoc, &pf, &pw, &ph, &pd, &pitch);

        uint32_t bsz = A740VkFormatBlockSize(pf);
        uint32_t bdim = A740VkFormatBlockDim(pf);
        uint32_t rowLenTexels = (bsz > 0) ? ((pitch / bsz) * bdim) : pw;
        uint32_t copyW = srcBox ? (uint32_t)(srcBox->Right - srcBox->Left) : pw;
        uint32_t copyH = srcBox ? (uint32_t)(srcBox->Bottom - srcBox->Top) : ph;
        uint32_t copyD = srcBox ? (uint32_t)(srcBox->Back - srcBox->Front) : (pd ? pd : 1u);

        TransitionImage(vk, cl, dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        VkBufferImageCopy bic = {};
        bic.bufferOffset = src->heapOffset + srcOff;
        bic.bufferRowLength = rowLenTexels;
        bic.bufferImageHeight = ph;
        bic.imageSubresource = { dst->aspect, mip, layer, 1 };
        bic.imageOffset = { (int32_t)dstX, (int32_t)dstY, (int32_t)dstZ };
        bic.imageExtent = { copyW ? copyW : 1u, copyH ? copyH : 1u, copyD ? copyD : 1u };
        vk->fn.cmdCopyBufToImg(cl->cmdBuf, src->buf, dst->image,
                               VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &bic);
    } else if (!dstIsTex && srcIsTex && dst->buf) {
        /* Image -> Buffer readback */
        uint32_t sub = (uint32_t)srcOff;
        uint32_t mip = sub % src->mipLevels;
        uint32_t layer = sub / src->mipLevels;
        DXGI_FORMAT pf = src->format;
        uint32_t pw = (uint32_t)std::max<uint64_t>(1ULL, src->width >> mip);
        uint32_t ph = std::max<uint32_t>(1U, src->height >> mip);
        uint32_t pd = 1, pitch = src->rowPitch;
        DecodePitchedLayout(dstLoc, &pf, &pw, &ph, &pd, &pitch);

        uint32_t bsz = A740VkFormatBlockSize(pf);
        uint32_t bdim = A740VkFormatBlockDim(pf);
        uint32_t rowLenTexels = (bsz > 0) ? ((pitch / bsz) * bdim) : pw;
        uint32_t copyW = srcBox ? (uint32_t)(srcBox->Right - srcBox->Left) : pw;
        uint32_t copyH = srcBox ? (uint32_t)(srcBox->Bottom - srcBox->Top) : ph;
        uint32_t copyD = srcBox ? (uint32_t)(srcBox->Back - srcBox->Front) : (pd ? pd : 1u);

        TransitionImage(vk, cl, src, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        VkBufferImageCopy bic = {};
        bic.bufferOffset = dst->heapOffset + dstOff;
        bic.bufferRowLength = rowLenTexels;
        bic.bufferImageHeight = ph;
        bic.imageSubresource = { src->aspect, mip, layer, 1 };
        bic.imageOffset = { srcBox ? (int32_t)srcBox->Left : 0, srcBox ? (int32_t)srcBox->Top : 0, srcBox ? (int32_t)srcBox->Front : 0 };
        bic.imageExtent = { copyW ? copyW : 1u, copyH ? copyH : 1u, copyD ? copyD : 1u };
        vk->fn.cmdCopyImgToBuf(cl->cmdBuf, src->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                               dst->buf, 1, &bic);
    } else if (dstIsTex && srcIsTex) {
        /* Image -> Image */
        uint32_t dSub = (uint32_t)dstOff, sSub = (uint32_t)srcOff;
        uint32_t dMip = dSub % dst->mipLevels, dLay = dSub / dst->mipLevels;
        uint32_t sMip = sSub % src->mipLevels, sLay = sSub / src->mipLevels;
        uint32_t w = srcBox ? (uint32_t)(srcBox->Right - srcBox->Left) : (uint32_t)std::max<uint64_t>(1ULL, src->width >> sMip);
        uint32_t h = srcBox ? (uint32_t)(srcBox->Bottom - srcBox->Top) : std::max<uint32_t>(1U, src->height >> sMip);
        uint32_t d = srcBox ? (uint32_t)(srcBox->Back - srcBox->Front) : 1u;

        TransitionImage(vk, cl, src, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        TransitionImage(vk, cl, dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        VkImageCopy ic = {};
        ic.srcSubresource = { src->aspect, sMip, sLay, 1 };
        ic.srcOffset = { srcBox ? (int32_t)srcBox->Left : 0, srcBox ? (int32_t)srcBox->Top : 0, srcBox ? (int32_t)srcBox->Front : 0 };
        ic.dstSubresource = { dst->aspect, dMip, dLay, 1 };
        ic.dstOffset = { (int32_t)dstX, (int32_t)dstY, (int32_t)dstZ };
        ic.extent = { w ? w : 1u, h ? h : 1u, d ? d : 1u };
        vk->fn.cmdCopyImg(cl->cmdBuf, src->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                          dst->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &ic);
    }
}

extern "C" void A740VkCmdCopyResource(A740VkDevice *vk, A740VkCmdList *cl,
                                      A740VkResource *dst, A740VkResource *src) {
    if (!vk || !cl || !cl->recording || !dst || !src) return;
    EndRenderPassIfActive(vk, cl);
    if (dst->buf && src->buf) {
        uint64_t sz = std::min<uint64_t>(dst->width, src->width);
        if (sz > 0) {
            VkBufferCopy bc = { src->heapOffset, dst->heapOffset, sz };
            vk->fn.cmdCopyBuf(cl->cmdBuf, src->buf, dst->buf, 1, &bc);
        }
    } else if (dst->image && src->image) {
        TransitionImage(vk, cl, src, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        TransitionImage(vk, cl, dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        uint32_t mips = std::min(dst->mipLevels, src->mipLevels);
        uint32_t layers = (dst->type == D3D12DDI_RT_TEXTURE3D) ? 1u : std::min(dst->depthOrArray, src->depthOrArray);
        for (uint32_t m = 0; m < mips; m++) {
            VkImageCopy ic = {};
            ic.srcSubresource = { src->aspect, m, 0, layers };
            ic.dstSubresource = { dst->aspect, m, 0, layers };
            ic.extent = {
                (uint32_t)std::max<uint64_t>(1ULL, std::min(dst->width, src->width) >> m),
                std::max<uint32_t>(1U, std::min(dst->height, src->height) >> m),
                (dst->type == D3D12DDI_RT_TEXTURE3D) ? std::max<uint32_t>(1U, dst->depthOrArray >> m) : 1u
            };
            vk->fn.cmdCopyImg(cl->cmdBuf, src->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                              dst->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &ic);
        }
    }
}

extern "C" void A740VkCmdResolveSubresource(A740VkDevice *vk, A740VkCmdList *cl,
                                            A740VkResource *dst, UINT dstSub,
                                            A740VkResource *src, UINT srcSub) {
    if (!vk || !cl || !cl->recording || !dst || !src || !dst->image || !src->image) return;
    TransitionImage(vk, cl, src, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    TransitionImage(vk, cl, dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    uint32_t dMip = dstSub % dst->mipLevels, dLay = dstSub / dst->mipLevels;
    uint32_t sMip = srcSub % src->mipLevels, sLay = srcSub / src->mipLevels;
    VkImageResolve ir = {};
    ir.srcSubresource = { src->aspect, sMip, sLay, 1 };
    ir.dstSubresource = { dst->aspect, dMip, dLay, 1 };
    ir.extent = { (uint32_t)std::max<uint64_t>(1ULL, dst->width >> dMip),
                  std::max<uint32_t>(1U, dst->height >> dMip), 1u };
    vk->fn.cmdResolveImg(cl->cmdBuf, src->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                         dst->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &ir);
}

extern "C" void A740VkCmdResourceBarrier(A740VkDevice *vk, A740VkCmdList *cl,
                                         UINT count, const D3D12DDIARG_RESOURCE_BARRIER_0022 *barriers,
                                         A740VkResource *const *resolvedResources) {
    if (!vk || !cl || !cl->recording || count == 0 || !barriers) return;
    EndRenderPassIfActive(vk, cl);

    int needMemBarrier = 0;
    for (UINT i = 0; i < count; i++) {
        if (barriers[i].Type == D3D12DDI_RESOURCE_BARRIER_TYPE_TRANSITION && resolvedResources) {
            A740VkResource *r = resolvedResources[i];
            if (r && r->image) {
                VkImageLayout next = ToVkLayoutFromD3dState(barriers[i].Transition.StateAfter,
                                                            A740VkFormatIsDepth(r->format));
                TransitionImage(vk, cl, r, next);
            } else {
                needMemBarrier = 1;
            }
        } else {
            needMemBarrier = 1;
        }
    }
    if (needMemBarrier) {
        VkMemoryBarrier mb = {};
        mb.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
        mb.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
        mb.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
        vk->fn.cmdPipelineBarrier(cl->cmdBuf,
                                  VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                                  VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                                  0, 1, &mb, 0, NULL, 0, NULL);
    }
}

extern "C" void A740VkCmdWriteBufferImmediate(A740VkDevice *vk, A740VkCmdList *cl,
                                              UINT count,
                                              const D3D12DDI_WRITEBUFFERIMMEDIATE_PARAMETER_0032 *params) {
    if (!vk || !cl || !cl->recording || !params) return;
    EndRenderPassIfActive(vk, cl);
    for (UINT i = 0; i < count; i++) {
        VkBuffer buf = VK_NULL_HANDLE;
        uint64_t off = 0, avail = 0;
        if (ResolveGpuVa(vk, params[i].Dst, &buf, &off, &avail) && avail >= 4u) {
            vk->fn.cmdFillBuf(cl->cmdBuf, buf, off & ~3ULL, 4u, params[i].Value);
        }
    }
}

extern "C" void A740VkCmdBeginEndQuery(A740VkDevice *vk, A740VkCmdList *cl,
                                       A740VkQueryHeap *qh, D3D12DDI_QUERY_TYPE type,
                                       UINT index, int isEnd) {
    if (!vk || !cl || !cl->recording || !qh || !qh->pool) return;
    if (type == D3D12DDI_QUERY_TYPE_TIMESTAMP) {
        if (isEnd)
            vk->fn.cmdWriteTimestamp(cl->cmdBuf, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, qh->pool, index);
    } else if (isEnd) {
        vk->fn.cmdEndQuery(cl->cmdBuf, qh->pool, index);
    } else {
        vk->fn.cmdBeginQuery(cl->cmdBuf, qh->pool, index, 0);
    }
}

extern "C" void A740VkCmdResolveQueryData(A740VkDevice *vk, A740VkCmdList *cl,
                                          A740VkQueryHeap *qh, UINT startIdx, UINT count,
                                          A740VkResource *dst, uint64_t dstOff) {
    if (!vk || !cl || !cl->recording || !qh || !qh->pool || !dst || !dst->buf || count == 0) return;
    EndRenderPassIfActive(vk, cl);
    vk->fn.cmdCopyQueryResults(cl->cmdBuf, qh->pool, startIdx, count,
                               dst->buf, dst->heapOffset + dstOff, 8u,
                               VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT);
}

/* ============================================================================
 * Queue Submission & Present Sync to WDDM Scanout Allocation
 * ============================================================================ */

extern "C" int A740VkQueueExecute(A740VkDevice *vk, UINT count, A740VkCmdList *const *lists) {
    if (!vk || !vk->queue || count == 0 || !lists) return 0;
    std::vector<VkCommandBuffer> cbs;
    cbs.reserve(count);
    for (UINT i = 0; i < count; i++) {
        if (lists[i] && lists[i]->cmdBuf) {
            if (lists[i]->recording) A740VkCmdListClose(vk, lists[i]);
            cbs.push_back(lists[i]->cmdBuf);
        }
    }
    if (cbs.empty()) return 0;

    std::vector<VkSemaphore> waitSems;
    std::vector<uint64_t> waitVals;
    std::vector<VkPipelineStageFlags> waitStages;
    EnterCriticalSection(&vk->lock);
    for (size_t i = 0; i < vk->pendingWaitFences.size(); i++) {
        if (vk->pendingWaitFences[i] && vk->pendingWaitFences[i]->timelineSem) {
            waitSems.push_back(vk->pendingWaitFences[i]->timelineSem);
            waitVals.push_back(vk->pendingWaitVals[i]);
            waitStages.push_back(VK_PIPELINE_STAGE_ALL_COMMANDS_BIT);
        }
    }
    vk->pendingWaitFences.clear();
    vk->pendingWaitVals.clear();
    LeaveCriticalSection(&vk->lock);

    VkTimelineSemaphoreSubmitInfo tsi = {};
    tsi.sType = VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO;
    tsi.waitSemaphoreValueCount = (uint32_t)waitVals.size();
    tsi.pWaitSemaphoreValues = waitVals.empty() ? NULL : waitVals.data();

    VkSubmitInfo si = {};
    si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    si.pNext = waitVals.empty() ? NULL : &tsi;
    si.waitSemaphoreCount = (uint32_t)waitSems.size();
    si.pWaitSemaphores = waitSems.empty() ? NULL : waitSems.data();
    si.pWaitDstStageMask = waitStages.empty() ? NULL : waitStages.data();
    si.commandBufferCount = (uint32_t)cbs.size();
    si.pCommandBuffers = cbs.data();

    VkResult vr = vk->fn.queueSubmit(vk->queue, 1, &si, VK_NULL_HANDLE);
    return (vr == VK_SUCCESS) ? 0 : -1;
}

extern "C" void A740VkPresentSyncToScanout(A740VkDevice *vk, A740VkResource *src) {
    if (!vk || !src || !src->image || !src->readbackBuf)
        return;
    if (!src->zeroCopyScanout && (!src->primaryCpuVa || !src->readbackCpu))
        return;

    /* Wait only on previous frame's utility DMA fence before reusing utilCmdBuf (1-frame GPU overlap!) */
    if (vk->utilFenceSubmitted) {
        vk->fn.waitFences(vk->device, 1, &vk->utilFence, VK_TRUE, 2000000000ULL);
        vk->utilFenceSubmitted = 0;
    }
    vk->fn.resetFences(vk->device, 1, &vk->utilFence);
    vk->fn.resetCmdBuf(vk->utilCmdBuf, 0);

    VkCommandBufferBeginInfo bi = {};
    bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vk->fn.beginCmdBuf(vk->utilCmdBuf, &bi);

    VkImageMemoryBarrier b = {};
    b.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    b.oldLayout = src->layout;
    b.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = src->image;
    b.subresourceRange = { src->aspect, 0, 1, 0, 1 };
    b.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
    b.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    vk->fn.cmdPipelineBarrier(vk->utilCmdBuf,
                              VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                              VK_PIPELINE_STAGE_TRANSFER_BIT,
                              0, 0, NULL, 0, NULL, 1, &b);

    uint32_t bpp = A740VkFormatBlockSize(src->format);
    if (bpp == 0) bpp = 4;
    VkBufferImageCopy bic = {};
    bic.bufferOffset = 0;
    bic.bufferRowLength = src->primaryPitch / bpp;
    bic.bufferImageHeight = src->height;
    bic.imageSubresource = { src->aspect, 0, 0, 1 };
    bic.imageExtent = { (uint32_t)src->width, src->height, 1 };
    vk->fn.cmdCopyImgToBuf(vk->utilCmdBuf, src->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                           src->readbackBuf, 1, &bic);

    b.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    b.newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    b.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    b.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    vk->fn.cmdPipelineBarrier(vk->utilCmdBuf,
                              VK_PIPELINE_STAGE_TRANSFER_BIT,
                              VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                              0, 0, NULL, 0, NULL, 1, &b);
    src->layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;

    vk->fn.endCmdBuf(vk->utilCmdBuf);

    VkSubmitInfo si = {};
    si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    si.commandBufferCount = 1;
    si.pCommandBuffers = &vk->utilCmdBuf;
    if (vk->fn.queueSubmit(vk->queue, 1, &si, vk->utilFence) == VK_SUCCESS) {
        if (src->zeroCopyScanout) {
            /* Zero-copy WDDM flip-model scanout: KMD DispScanoutWork/EngThread waits on
             * al->Bo->LastFence before DPU9 MPO3 flip. ZERO CPU memcpy, ZERO CPU stall! */
            vk->utilFenceSubmitted = 1;
        } else if (vk->fn.waitFences(vk->device, 1, &vk->utilFence, VK_TRUE, 2000000000ULL) == VK_SUCCESS) {
            uint64_t bytes = (uint64_t)src->primaryPitch * src->height;
            if (bytes > src->readbackSize) bytes = src->readbackSize;
            memcpy(src->primaryCpuVa, src->readbackCpu, (size_t)bytes);
        }
    }
}
