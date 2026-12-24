/*
 * a740_d12_vk.h - Real Hardware D3D12 Execution Backend over dxil-spirv + Turnip Vulkan 1.3
 *
 * Dynamically loads native Mesa Turnip (`vulkan_freedreno.dll`) directly on Adreno 740
 * hardware and compiles D3D12 DXBC (SM 5.x) & DXIL (SM 6.x) shaders via Valve's
 * `dxil-spirv` into SPIR-V 1.3+ for native Adreno 740 execution.
 */
#pragma once

#include <stdint.h>
#include <stddef.h>

#ifndef VK_NO_PROTOTYPES
#define VK_NO_PROTOTYPES
#endif
#include <vulkan/vulkan.h>
#include <d3d12umddi.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct A740VkDevice A740VkDevice;
typedef struct A740VkHeap A740VkHeap;
typedef struct A740VkResource A740VkResource;
typedef struct A740VkRootSig A740VkRootSig;
typedef struct A740VkShader A740VkShader;
typedef struct A740VkPso A740VkPso;
typedef struct A740VkCmdList A740VkCmdList;
typedef struct A740VkFence A740VkFence;
typedef struct A740VkQueryHeap A740VkQueryHeap;
typedef struct A740VkCmdSig A740VkCmdSig;

typedef enum A740VkDescKind {
    A740_VK_DESC_NONE = 0,
    A740_VK_DESC_CBV,
    A740_VK_DESC_SRV_IMAGE,
    A740_VK_DESC_SRV_BUFFER,
    A740_VK_DESC_SRV_TEXEL,
    A740_VK_DESC_UAV_IMAGE,
    A740_VK_DESC_UAV_BUFFER,
    A740_VK_DESC_UAV_TEXEL,
    A740_VK_DESC_RTV,
    A740_VK_DESC_DSV,
    A740_VK_DESC_SAMPLER,
} A740VkDescKind;

/* Stored inline inside each 128-byte descriptor slot in A740D12DescriptorHeap */
typedef struct A740VkDescriptor {
    uint32_t        kind;         /* A740VkDescKind */
    uint32_t        width;
    uint32_t        height;
    uint32_t        pitch;
    uint32_t        bpp;
    uint32_t        mipLevel;
    uint32_t        arraySlice;
    DXGI_FORMAT     format;
    uint64_t        gpuVa;
    uint64_t        byteOffset;
    uint64_t        byteSize;
    void           *cpuVa;
    A740VkResource *res;
    VkImageView     imageView;
    VkBufferView    bufferView;
    VkSampler       sampler;
    VkBuffer        buffer;
} A740VkDescriptor;

typedef struct A740VkElemLayout {
    UINT numElements;
    D3D12DDIARG_INPUT_ELEMENT_DESC *elements;
} A740VkElemLayout;

typedef struct A740VkBlendState {
    D3D12DDI_BLEND_DESC_0010 desc;
} A740VkBlendState;

typedef struct A740VkDepthStencilState {
    D3D12DDI_DEPTH_STENCIL_DESC_0025 desc;
} A740VkDepthStencilState;

typedef struct A740VkRasterizerState {
    D3D12DDI_RASTERIZER_DESC_0010 desc;
} A740VkRasterizerState;

/* Format conversion helpers */
VkFormat A740VkFormatFromDxgi(DXGI_FORMAT fmt);
VkFormat A740VkTypelessToConcrete(DXGI_FORMAT fmt);
int      A740VkFormatIsDepth(DXGI_FORMAT fmt);
int      A740VkFormatHasStencil(DXGI_FORMAT fmt);
uint32_t A740VkFormatBlockSize(DXGI_FORMAT fmt);
uint32_t A740VkFormatBlockDim(DXGI_FORMAT fmt);

/* Device lifecycle */
A740VkDevice *A740VkDeviceCreate(void);
void          A740VkDeviceDestroy(A740VkDevice *vk);

/* Heaps & Resources */
A740VkHeap *A740VkHeapCreate(A740VkDevice *vk, uint64_t size, int isPrimary,
                             uint64_t *outGpuVa, void **outCpuVa);
void        A740VkHeapDestroy(A740VkDevice *vk, A740VkHeap *hp);

A740VkResource *A740VkResourceCreate(A740VkDevice *vk, A740VkHeap *hp,
                                     const D3D12DDIARG_CREATERESOURCE_0003 *desc,
                                     uint64_t heapOffset, uint32_t rowPitch,
                                     void *primaryCpuVa, uint32_t primaryPitch);
void            A740VkResourceDestroy(A740VkDevice *vk, A740VkResource *res);
uint64_t        A740VkResourceGetGpuVa(const A740VkResource *res);

/* Descriptor Heap Registration (so GPU descriptor handles resolve back to CPU slots) */
void A740VkRegisterDescHeap(A740VkDevice *vk, uint64_t gpuBase, void *cpuBase,
                            uint32_t count, uint32_t stride);
void A740VkUnregisterDescHeap(A740VkDevice *vk, uint64_t gpuBase);

/* Views & Samplers */
void A740VkInitSrv(A740VkDevice *vk, A740VkResource *res,
                   const D3D12DDIARG_CREATE_SHADER_RESOURCE_VIEW_0002 *args,
                   A740VkDescriptor *out);
void A740VkInitUav(A740VkDevice *vk, A740VkResource *res,
                   const D3D12DDIARG_CREATE_UNORDERED_ACCESS_VIEW_0002 *args,
                   A740VkDescriptor *out);
void A740VkInitCbv(A740VkDevice *vk,
                   const D3D12DDI_CONSTANT_BUFFER_VIEW_DESC *args,
                   A740VkDescriptor *out);
void A740VkInitRtv(A740VkDevice *vk, A740VkResource *res,
                   const D3D12DDIARG_CREATE_RENDER_TARGET_VIEW_0002 *args,
                   A740VkDescriptor *out);
void A740VkInitDsv(A740VkDevice *vk, A740VkResource *res,
                   const D3D12DDIARG_CREATE_DEPTH_STENCIL_VIEW *args,
                   A740VkDescriptor *out);
void A740VkInitSampler(A740VkDevice *vk,
                       const D3D12DDIARG_CREATE_SAMPLER *args,
                       A740VkDescriptor *out);

/* Root Signature, Shaders, Pipelines, Queries, Command Signatures */
A740VkRootSig *A740VkRootSigCreate(A740VkDevice *vk,
                                   const D3D12DDIARG_CREATE_ROOT_SIGNATURE_0013 *args);
void           A740VkRootSigDestroy(A740VkDevice *vk, A740VkRootSig *rs);

/* stage: 0=VS, 1=PS, 2=GS, 3=HS, 4=DS, 5=CS */
A740VkShader *A740VkShaderCreate(A740VkDevice *vk, int stage,
                                 const D3D12DDIARG_CREATE_SHADER_0026 *args);
void          A740VkShaderDestroy(A740VkDevice *vk, A740VkShader *sh);

A740VkPso *A740VkPsoCreate(A740VkDevice *vk,
                           const D3D12DDIARG_CREATE_PIPELINE_STATE_0033 *args,
                           A740VkRootSig *rs,
                           A740VkShader *vs, A740VkShader *ps,
                           A740VkShader *gs, A740VkShader *hs,
                           A740VkShader *ds, A740VkShader *cs,
                           const A740VkElemLayout *elem,
                           const A740VkBlendState *blend,
                           const A740VkDepthStencilState *depthStencil,
                           const A740VkRasterizerState *rast);
void       A740VkPsoDestroy(A740VkDevice *vk, A740VkPso *pso);

A740VkQueryHeap *A740VkQueryHeapCreate(A740VkDevice *vk,
                                       const D3D12DDIARG_CREATE_QUERY_HEAP_0001 *args);
void             A740VkQueryHeapDestroy(A740VkDevice *vk, A740VkQueryHeap *qh);

A740VkCmdSig *A740VkCmdSigCreate(const D3D12DDIARG_CREATE_COMMAND_SIGNATURE_0001 *args);
void          A740VkCmdSigDestroy(A740VkCmdSig *cs);

/* Timeline Fences */
A740VkFence *A740VkFenceCreate(A740VkDevice *vk, uint64_t initialValue);
void         A740VkFenceDestroy(A740VkDevice *vk, A740VkFence *f);
void         A740VkQueueSignalFence(A740VkDevice *vk, A740VkFence *f, uint64_t val);
void         A740VkQueueWaitFence(A740VkDevice *vk, A740VkFence *f, uint64_t val);

/* Command Lists */
A740VkCmdList *A740VkCmdListCreate(A740VkDevice *vk, int isBundle);
void           A740VkCmdListDestroy(A740VkDevice *vk, A740VkCmdList *cl);
void           A740VkCmdListReset(A740VkDevice *vk, A740VkCmdList *cl);
void           A740VkCmdListClose(A740VkDevice *vk, A740VkCmdList *cl);
void           A740VkCmdExecuteBundle(A740VkDevice *vk, A740VkCmdList *primaryCl, A740VkCmdList *bundleCl);
void A740VkCmdSetPredication(A740VkDevice *vk, A740VkCmdList *cl,
                             A740VkResource *res, uint64_t offset,
                             D3D12DDI_PREDICATION_OP op);
void A740VkCmdSetSoTargets(A740VkDevice *vk, A740VkCmdList *cl,
                           UINT startSlot, UINT numViews,
                           const D3D12DDI_STREAM_OUTPUT_BUFFER_VIEW *views);
void A740VkCmdSetSamplePositions(A740VkDevice *vk, A740VkCmdList *cl,
                                 UINT numSamplesPerPixel, UINT numPixels,
                                 const D3D12DDI_SAMPLE_POSITION *positions);
void A740VkCmdSetViewInstanceMask(A740VkCmdList *cl, UINT mask);
void A740VkQueueUpdateTileMappings(A740VkDevice *vk, A740VkResource *res,
                                   UINT numRegions,
                                   const D3D12DDI_TILED_RESOURCE_COORDINATE *coords,
                                   const D3D12DDI_TILE_REGION_SIZE *sizes,
                                   A740VkHeap *heap, UINT numRanges,
                                   const D3D12DDI_TILE_RANGE_FLAGS *rangeFlags,
                                   const UINT *heapOffsets, const UINT *tileCounts);
void A740VkQueueCopyTileMappings(A740VkDevice *vk,
                                 A740VkResource *dstRes, const D3D12DDI_TILED_RESOURCE_COORDINATE *dstCoord,
                                 A740VkResource *srcRes, const D3D12DDI_TILED_RESOURCE_COORDINATE *srcCoord,
                                 const D3D12DDI_TILE_REGION_SIZE *size);
void A740VkCmdCopyTiles(A740VkDevice *vk, A740VkCmdList *cl,
                        A740VkResource *tiledRes,
                        const D3D12DDI_TILED_RESOURCE_COORDINATE *coord,
                        const D3D12DDI_TILE_REGION_SIZE *size,
                        A740VkResource *bufRes, uint64_t bufOffset,
                        D3D12DDI_TILE_COPY_FLAGS flags);

void A740VkCmdSetPso(A740VkCmdList *cl, A740VkPso *pso);
void A740VkCmdSetRootSig(A740VkCmdList *cl, int isCompute, A740VkRootSig *rs);
void A740VkCmdSetRoot32BitConsts(A740VkCmdList *cl, int isCompute,
                                 UINT rootParamIdx, UINT numVals,
                                 const void *srcData, UINT destOffsetWords);
void A740VkCmdSetRootBufView(A740VkDevice *vk, A740VkCmdList *cl, int isCompute,
                             UINT rootParamIdx, uint64_t gpuVa);
void A740VkCmdSetRootDescTable(A740VkDevice *vk, A740VkCmdList *cl, int isCompute,
                               UINT rootParamIdx, uint64_t gpuHandle);
void A740VkCmdSetTopology(A740VkCmdList *cl, D3D12DDI_PRIMITIVE_TOPOLOGY topo);
void A740VkCmdSetViewports(A740VkCmdList *cl, UINT count, const D3D12DDI_VIEWPORT *vps);
void A740VkCmdSetScissors(A740VkCmdList *cl, UINT count, const D3D12DDI_RECT *rects);
void A740VkCmdSetBlendFactor(A740VkCmdList *cl, const FLOAT factor[4]);
void A740VkCmdSetStencilRef(A740VkCmdList *cl, UINT ref);
void A740VkCmdSetDepthBounds(A740VkCmdList *cl, FLOAT minD, FLOAT maxD);
void A740VkCmdSetIndexBuffer(A740VkDevice *vk, A740VkCmdList *cl,
                             const D3D12DDI_INDEX_BUFFER_VIEW *view);
void A740VkCmdSetVertexBuffers(A740VkDevice *vk, A740VkCmdList *cl,
                               UINT startSlot, UINT numViews,
                               const D3D12DDI_VERTEX_BUFFER_VIEW *views);
void A740VkCmdSetRenderTargets(A740VkDevice *vk, A740VkCmdList *cl,
                               UINT numRtv, const A740VkDescriptor *rtvs,
                               const A740VkDescriptor *dsv);
void A740VkCmdClearRtv(A740VkDevice *vk, A740VkCmdList *cl,
                       const A740VkDescriptor *rtv, const FLOAT color[4],
                       UINT numRects, const D3D12DDI_RECT *rects);
void A740VkCmdClearDsv(A740VkDevice *vk, A740VkCmdList *cl,
                       const A740VkDescriptor *dsv, UINT clearFlags,
                       FLOAT depth, UINT8 stencil);
void A740VkCmdClearUavUint(A740VkDevice *vk, A740VkCmdList *cl,
                           const A740VkDescriptor *uav, A740VkResource *res,
                           const UINT vals[4]);
void A740VkCmdClearUavFloat(A740VkDevice *vk, A740VkCmdList *cl,
                            const A740VkDescriptor *uav, A740VkResource *res,
                            const FLOAT vals[4]);
void A740VkCmdDraw(A740VkDevice *vk, A740VkCmdList *cl,
                   UINT vertCount, UINT instCount, UINT startVert, UINT startInst);
void A740VkCmdDrawIndexed(A740VkDevice *vk, A740VkCmdList *cl,
                          UINT idxCount, UINT instCount, UINT startIdx,
                          INT baseVert, UINT startInst);
void A740VkCmdDispatch(A740VkDevice *vk, A740VkCmdList *cl, UINT gx, UINT gy, UINT gz);
void A740VkCmdExecuteIndirect(A740VkDevice *vk, A740VkCmdList *cl,
                              A740VkCmdSig *sig, UINT maxCmds,
                              A740VkResource *argRes, uint64_t argOff);
void A740VkCmdCopyBufferRegion(A740VkDevice *vk, A740VkCmdList *cl,
                               A740VkResource *dst, uint64_t dstOff,
                               A740VkResource *src, uint64_t srcOff, uint64_t bytes);
void A740VkCmdCopyTextureRegion(A740VkDevice *vk, A740VkCmdList *cl,
                                A740VkResource *dst, uint64_t dstOff,
                                D3D12DDIARG_PLACED_RESOURCE dstLoc,
                                UINT dstX, UINT dstY, UINT dstZ,
                                A740VkResource *src, uint64_t srcOff,
                                D3D12DDIARG_PLACED_RESOURCE srcLoc,
                                const D3D12DDI_BOX *srcBox);
void A740VkCmdCopyResource(A740VkDevice *vk, A740VkCmdList *cl,
                           A740VkResource *dst, A740VkResource *src);
void A740VkCmdResolveSubresource(A740VkDevice *vk, A740VkCmdList *cl,
                                 A740VkResource *dst, UINT dstSub,
                                 A740VkResource *src, UINT srcSub);
void A740VkCmdResourceBarrier(A740VkDevice *vk, A740VkCmdList *cl,
                              UINT count, const D3D12DDIARG_RESOURCE_BARRIER_0022 *barriers,
                              A740VkResource *const *resolvedResources);
void A740VkCmdWriteBufferImmediate(A740VkDevice *vk, A740VkCmdList *cl,
                                   UINT count,
                                   const D3D12DDI_WRITEBUFFERIMMEDIATE_PARAMETER_0032 *params);
void A740VkCmdBeginEndQuery(A740VkDevice *vk, A740VkCmdList *cl,
                            A740VkQueryHeap *qh, D3D12DDI_QUERY_TYPE type,
                            UINT index, int isEnd);
void A740VkCmdResolveQueryData(A740VkDevice *vk, A740VkCmdList *cl,
                               A740VkQueryHeap *qh, UINT startIdx, UINT count,
                               A740VkResource *dst, uint64_t dstOff);

/* Queue execution & Present readback to WDDM scanout BO */
int  A740VkQueueExecute(A740VkDevice *vk, UINT count, A740VkCmdList *const *lists);
void A740VkPresentSyncToScanout(A740VkDevice *vk, A740VkResource *src);

#ifdef __cplusplus
}
#endif
