/*
 * a740_d12_vkd3d.h - Strict TU-isolated pure-C POD ABI between Microsoft WDDM
 * OpenAdapter12 DDI (adreno740_d3d12umd.cpp, includes <d3d12umddi.h>) and
 * upstream vkd3d-proton (a740_d12_vkd3d.c, includes <vkd3d.h>).
 *
 * ZERO WDK and ZERO D3D12/Vulkan headers are included here so both translation
 * units compile cleanly without DXGI_FORMAT / D3D12_* typedef collisions.
 */
#ifndef A740_D12_VKD3D_H
#define A740_D12_VKD3D_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Opaque handles owned by a740_d12_vkd3d.c */
typedef struct A740Vkd3dDevice    A740Vkd3dDevice;
typedef struct A740Vkd3dQueue     A740Vkd3dQueue;
typedef struct A740Vkd3dAllocator A740Vkd3dAllocator;
typedef struct A740Vkd3dCmdList   A740Vkd3dCmdList;
typedef struct A740Vkd3dHeap      A740Vkd3dHeap;
typedef struct A740Vkd3dResource  A740Vkd3dResource;
typedef struct A740Vkd3dDescHeap  A740Vkd3dDescHeap;
typedef struct A740Vkd3dRootSig   A740Vkd3dRootSig;
typedef struct A740Vkd3dPso       A740Vkd3dPso;
typedef struct A740Vkd3dFence     A740Vkd3dFence;
typedef struct A740Vkd3dQueryHeap A740Vkd3dQueryHeap;
typedef struct A740Vkd3dCmdSig    A740Vkd3dCmdSig;
typedef struct A740Vkd3dPipeLib   A740Vkd3dPipeLib;

/* Normalized D3D12 command list / queue types matching D3D12_COMMAND_LIST_TYPE */
enum {
    A740_CL_TYPE_DIRECT  = 0,
    A740_CL_TYPE_BUNDLE  = 1,
    A740_CL_TYPE_COMPUTE = 2,
    A740_CL_TYPE_COPY    = 3
};

/* Normalized heap properties (matching D3D12_HEAP_TYPE / CPU_PAGE / MEMORY_POOL) */
typedef struct A740D12HeapDesc {
    uint64_t sizeBytes;
    uint64_t alignment;
    uint32_t ddiMemoryPool;      /* 0=L0, 1=L1 */
    uint32_t ddiCpuPageProperty; /* 0=Unknown, 1=NotAvailable, 2=WriteCombine, 3=WriteBack */
    uint32_t ddiHeapFlags;       /* raw D3D12DDI_HEAP_FLAGS */
    uint32_t isPrimary;
} A740D12HeapDesc;

typedef struct A740D12ClearValue {
    uint32_t valid;
    uint32_t format;
    uint32_t isDepth;
    float    color[4];
    float    depth;
    uint8_t  stencil;
} A740D12ClearValue;

typedef struct A740D12ResourceDesc {
    uint32_t dimension;      /* 1=Buffer, 2=Tex1D, 3=Tex2D, 4=Tex3D */
    uint64_t alignment;
    uint64_t width;
    uint32_t height;
    uint16_t depthOrArray;
    uint16_t mipLevels;
    uint32_t format;         /* DXGI_FORMAT */
    uint32_t sampleCount;
    uint32_t sampleQuality;
    uint32_t layout;         /* 0=Unknown, 1=RowMajor, 2=64KB_UndefinedSwizzle, 3=64KB_StandardSwizzle */
    uint32_t d3d12Flags;     /* ALREADY mapped to D3D12_RESOURCE_FLAGS! */
    uint32_t initialState;   /* D3D12_RESOURCE_STATES */
} A740D12ResourceDesc;

typedef struct A740D12InputElement {
    uint32_t inputSlot;
    uint32_t alignedByteOffset;
    uint32_t format;
    uint32_t inputSlotClass;
    uint32_t instanceDataStepRate;
    uint32_t inputRegister;
} A740D12InputElement;

typedef struct A740D12RtBlend {
    uint32_t blendEnable;
    uint32_t logicOpEnable;
    uint32_t srcBlend;
    uint32_t destBlend;
    uint32_t blendOp;
    uint32_t srcBlendAlpha;
    uint32_t destBlendAlpha;
    uint32_t blendOpAlpha;
    uint32_t logicOp;
    uint8_t  writeMask;
} A740D12RtBlend;

typedef struct A740D12BlendDesc {
    uint32_t       alphaToCoverage;
    uint32_t       independentBlend;
    A740D12RtBlend rt[8];
} A740D12BlendDesc;

typedef struct A740D12DepthStencilOp {
    uint32_t failOp;
    uint32_t depthFailOp;
    uint32_t passOp;
    uint32_t func;
    uint8_t  stencilReadMask;
    uint8_t  stencilWriteMask;
} A740D12DepthStencilOp;

typedef struct A740D12DepthStencilDesc {
    uint32_t              depthEnable;
    uint32_t              depthWriteMask;
    uint32_t              depthFunc;
    uint32_t              stencilEnable;
    uint8_t               stencilReadMask;
    uint8_t               stencilWriteMask;
    A740D12DepthStencilOp frontFace;
    A740D12DepthStencilOp backFace;
    uint32_t              depthBoundsTestEnable;
    uint32_t              hasSeparateMasks;
} A740D12DepthStencilDesc;

typedef struct A740D12RasterizerDesc {
    uint32_t fillMode;
    uint32_t cullMode;
    uint32_t frontCounterClockwise;
    int32_t  depthBias;
    float    depthBiasClamp;
    float    slopeScaledDepthBias;
    uint32_t depthClipEnable;
    uint32_t multisampleEnable;
    uint32_t antialiasedLineEnable;
    uint32_t forcedSampleCount;
    uint32_t conservativeRaster;
} A740D12RasterizerDesc;

typedef struct A740D12SoDeclEntry {
    uint32_t    stream;
    const char *semanticName;
    uint32_t    semanticIndex;
    uint8_t     startComponent;
    uint8_t     componentCount;
    uint8_t     outputSlot;
} A740D12SoDeclEntry;

typedef struct A740D12StreamOutputDesc {
    const A740D12SoDeclEntry *entries;
    uint32_t                  numEntries;
    const uint32_t           *bufferStrides;
    uint32_t                  numStrides;
    uint32_t                  rasterizedStream;
} A740D12StreamOutputDesc;

typedef struct A740D12ShaderBytecode {
    const void *code;
    size_t      size;
} A740D12ShaderBytecode;

typedef struct A740D12ViewInstanceLoc {
    uint32_t viewportArrayIndex;
    uint32_t renderTargetArrayIndex;
} A740D12ViewInstanceLoc;

typedef struct A740D12GraphicsPsoDesc {
    A740Vkd3dRootSig             *rootSig;
    A740D12ShaderBytecode         vs;
    A740D12ShaderBytecode         ps;
    A740D12ShaderBytecode         ds;
    A740D12ShaderBytecode         hs;
    A740D12ShaderBytecode         gs;
    A740D12StreamOutputDesc       so;
    A740D12BlendDesc              blend;
    uint32_t                      sampleMask;
    A740D12RasterizerDesc         rasterizer;
    A740D12DepthStencilDesc       depthStencil;
    const A740D12InputElement    *inputElements;
    uint32_t                      numInputElements;
    uint32_t                      ibStripCutValue;
    uint32_t                      primitiveTopologyType;
    uint32_t                      numRenderTargets;
    uint32_t                      rtvFormats[8];
    uint32_t                      dsvFormat;
    uint32_t                      sampleCount;
    uint32_t                      sampleQuality;
    uint32_t                      viewInstanceCount;
    const A740D12ViewInstanceLoc *viewInstanceLocs;
    uint32_t                      viewInstancingFlags;
} A740D12GraphicsPsoDesc;

typedef struct A740D12DescRange {
    uint32_t rangeType;
    uint32_t numDescriptors;
    uint32_t baseShaderRegister;
    uint32_t registerSpace;
    uint32_t flags;
    uint32_t offsetInDescriptorsFromTableStart;
} A740D12DescRange;

typedef struct A740D12RootParam {
    uint32_t               parameterType;
    uint32_t               shaderVisibility;
    uint32_t               numRanges;
    const A740D12DescRange *ranges;
    uint32_t               shaderRegister;
    uint32_t               registerSpace;
    uint32_t               num32BitValues;
    uint32_t               descriptorFlags;
} A740D12RootParam;

typedef struct A740D12StaticSampler {
    uint32_t filter;
    uint32_t addressU;
    uint32_t addressV;
    uint32_t addressW;
    float    mipLODBias;
    uint32_t maxAnisotropy;
    uint32_t comparisonFunc;
    uint32_t borderColor;
    float    minLOD;
    float    maxLOD;
    uint32_t shaderRegister;
    uint32_t registerSpace;
    uint32_t shaderVisibility;
} A740D12StaticSampler;

typedef struct A740D12RootSigDesc {
    uint32_t                    numParameters;
    const A740D12RootParam     *parameters;
    uint32_t                    numStaticSamplers;
    const A740D12StaticSampler *staticSamplers;
    uint32_t                    flags;
} A740D12RootSigDesc;

typedef struct A740D12SrvDesc {
    uint32_t format;
    uint32_t ddiDim;        /* 1=Buf, 2=1D, 3=2D, 4=3D, 5=Cube */
    uint32_t shader4Mapping;
    uint32_t isMultisample;
    uint32_t isArray;
    uint64_t firstElement;
    uint32_t numElements;
    uint32_t structStride;
    uint32_t bufFlags;
    uint32_t mostDetailedMip;
    uint32_t mipLevels;
    uint32_t firstArraySlice;
    uint32_t arraySize;
    uint32_t planeSlice;
    float    minLODClamp;
} A740D12SrvDesc;

typedef struct A740D12UavDesc {
    uint32_t           format;
    uint32_t           ddiDim;
    uint32_t           isArray;
    A740Vkd3dResource *counterRes;
    uint64_t           firstElement;
    uint32_t           numElements;
    uint32_t           structStride;
    uint64_t           counterOffsetBytes;
    uint32_t           bufFlags;
    uint32_t           mipSlice;
    uint32_t           firstArrayOrW;
    uint32_t           arrayOrWSize;
    uint32_t           planeSlice;
} A740D12UavDesc;

typedef struct A740D12RtvDesc {
    uint32_t format;
    uint32_t ddiDim;
    uint32_t isMultisample;
    uint32_t isArray;
    uint64_t firstElement;
    uint32_t numElements;
    uint32_t mipSlice;
    uint32_t firstArrayOrW;
    uint32_t arrayOrWSize;
    uint32_t planeSlice;
} A740D12RtvDesc;

typedef struct A740D12DsvDesc {
    uint32_t format;
    uint32_t ddiDim;
    uint32_t isMultisample;
    uint32_t isArray;
    uint32_t flags;
    uint32_t mipSlice;
    uint32_t firstArraySlice;
    uint32_t arraySize;
} A740D12DsvDesc;

typedef struct A740D12SamplerDesc {
    uint32_t filter;
    uint32_t addressU;
    uint32_t addressV;
    uint32_t addressW;
    float    mipLODBias;
    uint32_t maxAnisotropy;
    uint32_t comparisonFunc;
    float    borderColor[4];
    float    minLOD;
    float    maxLOD;
} A740D12SamplerDesc;

typedef struct A740D12SamplerDesc2 {
    uint32_t filter;
    uint32_t addressU;
    uint32_t addressV;
    uint32_t addressW;
    float    mipLODBias;
    uint32_t maxAnisotropy;
    uint32_t comparisonFunc;
    union {
        float    floatBorderColor[4];
        uint32_t uintBorderColor[4];
    };
    float    minLOD;
    float    maxLOD;
    uint32_t flags;
} A740D12SamplerDesc2;

typedef struct A740D12Barrier {
    uint32_t           type;         /* 0=Transition, 1=Aliasing, 2=UAV */
    uint32_t           flags;
    A740Vkd3dResource *res;          /* Transition/UAV or Aliasing After */
    A740Vkd3dResource *beforeRes;    /* Aliasing Before */
    uint32_t           subresource;
    uint32_t           stateBefore;
    uint32_t           stateAfter;
} A740D12Barrier;

typedef struct A740D12TexCopyLoc {
    A740Vkd3dResource *res;
    uint32_t           isSubresourceIndex;
    uint32_t           subresourceIndex;
    uint64_t           placedOffset;
    uint32_t           format;
    uint32_t           width;
    uint32_t           height;
    uint32_t           depth;
    uint32_t           rowPitch;
} A740D12TexCopyLoc;

typedef struct A740D12Box {
    uint32_t left, top, front, right, bottom, back;
} A740D12Box;

typedef struct A740D12Rect {
    int32_t left, top, right, bottom;
} A740D12Rect;

typedef struct A740D12Viewport {
    float topLeftX, topLeftY, width, height, minDepth, maxDepth;
} A740D12Viewport;

typedef struct A740D12VertexBufferView {
    uint64_t bufferLocation;
    uint32_t sizeInBytes;
    uint32_t strideInBytes;
} A740D12VertexBufferView;

typedef struct A740D12StreamOutputView {
    uint64_t bufferLocation;
    uint64_t sizeInBytes;
    uint64_t bufferFilledSizeLocation;
} A740D12StreamOutputView;

typedef struct A740D12IndirectArgDesc {
    uint32_t type;
    uint32_t slotOrParam;
    uint32_t destOffset32;
    uint32_t num32BitValues;
} A740D12IndirectArgDesc;

typedef struct A740D12TileCoord {
    uint32_t x, y, z, subresource;
} A740D12TileCoord;

typedef struct A740D12TileRegionSize {
    uint32_t numTiles;
    uint32_t useBox;
    uint32_t width;
    uint16_t height;
    uint16_t depth;
} A740D12TileRegionSize;

typedef struct A740D12CapsInfo {
    uint32_t maxFeatureLevel; /* e.g. 0xc100 (12_1) or 0xc000 (12_0) */
    uint32_t highestShaderModel; /* e.g. 0x66 */
    uint32_t resourceBindingTier;
    uint32_t resourceHeapTier;
    uint32_t tiledResourcesTier;
    uint32_t conservativeRasterTier;
    uint32_t programmableSamplePosTier;
    uint32_t viewInstancingTier;
    uint32_t outputMergerLogicOp;
    uint32_t typedUavLoadAdditional;
    uint32_t depthBoundsTest;
    uint32_t waveOps;
    uint32_t waveLaneMin;
    uint32_t waveLaneMax;
    uint32_t totalLaneCount;
} A740D12CapsInfo;

/* Device lifecycle & capabilities */
A740Vkd3dDevice *A740Vkd3dDeviceCreate(void);
void             A740Vkd3dDeviceDestroy(A740Vkd3dDevice *dev);
void             A740Vkd3dDeviceQueryCaps(A740Vkd3dDevice *dev, A740D12CapsInfo *out);
int              A740Vkd3dCheckFormatSupport(A740Vkd3dDevice *dev, uint32_t dxgiFormat,
                                             uint32_t *outSupport1, uint32_t *outSupport2);
int              A740Vkd3dCheckMsaaQualityLevels(A740Vkd3dDevice *dev, uint32_t dxgiFormat,
                                                 uint32_t sampleCount, uint32_t flags,
                                                 uint32_t *outNumQualityLevels);
void             A740Vkd3dDeviceGetResAllocInfo(A740Vkd3dDevice *dev, const A740D12ResourceDesc *desc,
                                                uint64_t *outSize, uint64_t *outAlign);
void             A740Vkd3dResGetAllocInfo(A740Vkd3dDevice *dev, A740Vkd3dResource *res,
                                          uint64_t *outSize, uint64_t *outAlign);

/* Queues, allocators (command pools), command lists, fences */
A740Vkd3dQueue     *A740Vkd3dQueueCreate(A740Vkd3dDevice *dev, uint32_t clType);
void                A740Vkd3dQueueDestroy(A740Vkd3dQueue *q);
void                A740Vkd3dQueueExecute(A740Vkd3dQueue *q, uint32_t count, A740Vkd3dCmdList **lists);
void                A740Vkd3dQueueSignal(A740Vkd3dQueue *q, A740Vkd3dFence *f, uint64_t val, int hasReadbackHeaps);
void                A740Vkd3dQueueWait(A740Vkd3dQueue *q, A740Vkd3dFence *f, uint64_t val);
int                 A740Vkd3dQueueSignalAsync(A740Vkd3dQueue *q, A740Vkd3dFence *f, uint64_t val);
int                 A740Vkd3dQueueWaitAsync(A740Vkd3dQueue *q, A740Vkd3dFence *f, uint64_t val);
void                A740Vkd3dQueueUpdateTileMappings(A740Vkd3dQueue *q, A740Vkd3dResource *res,
                                                     uint32_t numRegions, const A740D12TileCoord *coords,
                                                     const A740D12TileRegionSize *sizes, A740Vkd3dHeap *heap,
                                                     uint32_t numRanges, const uint32_t *rangeFlags,
                                                     const uint32_t *heapOffsets, const uint32_t *tileCounts,
                                                     uint32_t flags);
void                A740Vkd3dQueueCopyTileMappings(A740Vkd3dQueue *q, A740Vkd3dResource *dst,
                                                   const A740D12TileCoord *dstCoord, A740Vkd3dResource *src,
                                                   const A740D12TileCoord *srcCoord, const A740D12TileRegionSize *size,
                                                   uint32_t flags);

A740Vkd3dAllocator *A740Vkd3dAllocatorCreate(A740Vkd3dDevice *dev, uint32_t clType);
void                A740Vkd3dAllocatorDestroy(A740Vkd3dAllocator *a);
void                A740Vkd3dAllocatorReset(A740Vkd3dDevice *dev, A740Vkd3dAllocator *a);

A740Vkd3dCmdList   *A740Vkd3dCmdListCreate(A740Vkd3dDevice *dev, uint32_t clType);
void                A740Vkd3dCmdListDestroy(A740Vkd3dCmdList *cl);
int                 A740Vkd3dCmdListReset(A740Vkd3dCmdList *cl, A740Vkd3dAllocator *alloc, A740Vkd3dPso *pso);
int                 A740Vkd3dCmdListClose(A740Vkd3dCmdList *cl);

A740Vkd3dFence     *A740Vkd3dFenceCreate(A740Vkd3dDevice *dev, uint64_t initialVal);
void                A740Vkd3dFenceDestroy(A740Vkd3dFence *f);
void                A740Vkd3dFenceWaitCpu(A740Vkd3dFence *f, uint64_t val);
uint64_t            A740Vkd3dFenceGetCompletedValue(A740Vkd3dFence *f);
int                 A740Vkd3dFenceSignalCpu(A740Vkd3dFence *f, uint64_t val);
int                 A740Vkd3dFenceSetEvent(A740Vkd3dFence *f, uint64_t val, void *win32Event);
void                A740Vkd3dDeviceWaitIdle(A740Vkd3dDevice *dev);

/* Heaps, resources, primary zero-copy scanout buffer */
A740Vkd3dHeap      *A740Vkd3dHeapCreate(A740Vkd3dDevice *dev, const A740D12HeapDesc *desc);
void                A740Vkd3dHeapDestroy(A740Vkd3dHeap *hp);
void               *A740Vkd3dHeapGetCpuPtr(A740Vkd3dHeap *hp);

A740Vkd3dResource  *A740Vkd3dResCreateCommitted(A740Vkd3dDevice *dev, const A740D12HeapDesc *hpDesc,
                                                const A740D12ResourceDesc *resDesc,
                                                const A740D12ClearValue *clearVal);
A740Vkd3dResource  *A740Vkd3dResCreatePlaced(A740Vkd3dDevice *dev, A740Vkd3dHeap *hp, uint64_t heapOffset,
                                             const A740D12ResourceDesc *resDesc,
                                             const A740D12ClearValue *clearVal);
A740Vkd3dResource  *A740Vkd3dResCreateReserved(A740Vkd3dDevice *dev, const A740D12ResourceDesc *resDesc,
                                               const A740D12ClearValue *clearVal);
/* Sentinel value in A740D12ResourceDesc::layout requesting VK_IMAGE_TILING_OPTIMAL
 * (UBWC 4.0 + Macrotiling) from A740Vkd3dResCreateLinearExternal without changing
 * its C symbol signature. */
#define A740_D12_EXT_LAYOUT_OPTIMAL 0xA7400001u

A740Vkd3dResource  *A740Vkd3dResCreateExternal(A740Vkd3dDevice *dev, const A740D12ResourceDesc *resDesc,
                                               uint32_t importGemName, int useOptimalTiling,
                                               uint32_t *outGemName, uint32_t *outRowPitch,
                                               uint64_t *outTotalSize, uint32_t *outBoOffset);
A740Vkd3dResource  *A740Vkd3dResCreateLinearExternal(A740Vkd3dDevice *dev, const A740D12ResourceDesc *resDesc,
                                                     uint32_t importGemName, uint32_t *outGemName,
                                                     uint32_t *outRowPitch, uint64_t *outTotalSize,
                                                     uint32_t *outBoOffset);
void                A740Vkd3dResDestroy(A740Vkd3dResource *res);
uint64_t            A740Vkd3dResGetGpuVa(A740Vkd3dResource *res);
void               *A740Vkd3dResGetCpuPtr(A740Vkd3dResource *res);
int                 A740Vkd3dResMap(A740Vkd3dResource *res, uint32_t subresource, void **outPtr);
void                A740Vkd3dResUnmap(A740Vkd3dResource *res, uint32_t subresource);
void               *A740Vkd3dResAcquireCpuPtr(A740Vkd3dResource *res);
int                 A740Vkd3dResGetSubresourceLayout(A740Vkd3dResource *res, uint32_t subresource,
                                                     uint64_t *outOffset, uint32_t *outRowPitch,
                                                     uint32_t *outDepthPitch);
int                 A740Vkd3dResFlushCpuWrites(A740Vkd3dResource *res);
void                A740Vkd3dResGetMipPacking(A740Vkd3dDevice *dev, A740Vkd3dResource *res,
                                              uint32_t *outNumPackedMips,
                                              uint32_t *outNumTilesForPackedMips);

typedef struct A740D12PresentDiag {
    uint32_t curLayout;
    uint32_t restoreLayout;
    uint32_t vkFmt;
    int32_t  submitVr;
    int32_t  waitVr;
    uint32_t sampledCount;
    uint32_t nonZeroRgbCount;
    uint32_t px[4]; /* TL, center, Q1, Q3 */
} A740D12PresentDiag;

/* Zero-copy WDDM Primary BO staging buffer allocated on vkd3d's VkDevice (for TOPAZGPU_NR_GEM_BY_IOVA) */
int                 A740Vkd3dResAttachPrimaryScanout(A740Vkd3dDevice *dev, A740Vkd3dResource *res,
                                                     uint32_t width, uint32_t height, uint32_t pitch,
                                                     uint64_t totalBytes, uint64_t *outGpuIova, void **outCpuPtr);
int                 A740Vkd3dPresentZeroCopy(A740Vkd3dDevice *dev, A740Vkd3dQueue *q, A740Vkd3dResource *src,
                                             A740D12PresentDiag *outDiag);

/* Descriptor heaps (1:1 pass-through!) */
uint32_t            A740Vkd3dGetDescIncrement(A740Vkd3dDevice *dev, uint32_t type);
A740Vkd3dDescHeap  *A740Vkd3dDescHeapCreate(A740Vkd3dDevice *dev, uint32_t type, uint32_t numDescs,
                                           uint32_t shaderVisible, uint64_t *outCpuStart, uint64_t *outGpuStart);
void                A740Vkd3dDescHeapDestroy(A740Vkd3dDescHeap *dh);
void                A740Vkd3dCreateCbv(A740Vkd3dDevice *dev, uint64_t gpuVa, uint32_t sizeBytes, uint64_t dstCpu);
void                A740Vkd3dCreateSrv(A740Vkd3dDevice *dev, A740Vkd3dResource *res, const A740D12SrvDesc *desc, uint64_t dstCpu);
void                A740Vkd3dCreateUav(A740Vkd3dDevice *dev, A740Vkd3dResource *res, const A740D12UavDesc *desc, uint64_t dstCpu);
void                A740Vkd3dCreateRtv(A740Vkd3dDevice *dev, A740Vkd3dResource *res, const A740D12RtvDesc *desc, uint64_t dstCpu);
void                A740Vkd3dCreateDsv(A740Vkd3dDevice *dev, A740Vkd3dResource *res, const A740D12DsvDesc *desc, uint64_t dstCpu);
void                A740Vkd3dCreateSampler(A740Vkd3dDevice *dev, const A740D12SamplerDesc *desc, uint64_t dstCpu);
void                A740Vkd3dCreateSampler2(A740Vkd3dDevice *dev, const A740D12SamplerDesc2 *desc, uint64_t dstCpu);
void                A740Vkd3dCopyDescriptors(A740Vkd3dDevice *dev,
                                             uint32_t numDst, const uint64_t *dstStarts, const uint32_t *dstSizes,
                                             uint32_t numSrc, const uint64_t *srcStarts, const uint32_t *srcSizes,
                                             uint32_t heapType);
void                A740Vkd3dCopyDescriptorsSimple(A740Vkd3dDevice *dev, uint32_t count,
                                                   uint64_t dstStart, uint64_t srcStart, uint32_t heapType);

/* Root signatures, PSOs, query heaps, command signatures */
A740Vkd3dRootSig   *A740Vkd3dRootSigCreate(A740Vkd3dDevice *dev, const A740D12RootSigDesc *desc);
void                A740Vkd3dRootSigDestroy(A740Vkd3dRootSig *rs);
A740Vkd3dPso       *A740Vkd3dGraphicsPsoCreate(A740Vkd3dDevice *dev, const A740D12GraphicsPsoDesc *desc);
A740Vkd3dPso       *A740Vkd3dComputePsoCreate(A740Vkd3dDevice *dev, A740Vkd3dRootSig *rs, A740D12ShaderBytecode cs);
void                A740Vkd3dPsoDestroy(A740Vkd3dPso *pso);

A740Vkd3dPipeLib   *A740Vkd3dPipeLibCreate(A740Vkd3dDevice *dev, const void *blob, size_t blobSize, int32_t *outHr);
void                A740Vkd3dPipeLibDestroy(A740Vkd3dPipeLib *lib);
int32_t             A740Vkd3dPipeLibStore(A740Vkd3dPipeLib *lib, const uint16_t *nameUtf16, A740Vkd3dPso *pso);
size_t              A740Vkd3dPipeLibGetSerializedSize(A740Vkd3dPipeLib *lib);
int32_t             A740Vkd3dPipeLibSerialize(A740Vkd3dPipeLib *lib, void *outBuf, size_t bufSize);
A740Vkd3dPso       *A740Vkd3dPipeLibLoadGraphicsPso(A740Vkd3dDevice *dev, A740Vkd3dPipeLib *lib,
                                                    const uint16_t *nameUtf16, const A740D12GraphicsPsoDesc *desc,
                                                    int32_t *outHr);
A740Vkd3dPso       *A740Vkd3dPipeLibLoadComputePso(A740Vkd3dDevice *dev, A740Vkd3dPipeLib *lib,
                                                   const uint16_t *nameUtf16, A740Vkd3dRootSig *rs,
                                                   A740D12ShaderBytecode cs, int32_t *outHr);

A740Vkd3dQueryHeap *A740Vkd3dQueryHeapCreate(A740Vkd3dDevice *dev, uint32_t type, uint32_t count);
void                A740Vkd3dQueryHeapDestroy(A740Vkd3dQueryHeap *qh);
A740Vkd3dCmdSig    *A740Vkd3dCmdSigCreate(A740Vkd3dDevice *dev, uint32_t byteStride, uint32_t numArgs,
                                          const A740D12IndirectArgDesc *args, A740Vkd3dRootSig *rs);
void                A740Vkd3dCmdSigDestroy(A740Vkd3dCmdSig *cs);

/* Command list recording */
void A740Vkd3dCmdDraw(A740Vkd3dCmdList *cl, uint32_t vtxCnt, uint32_t instCnt, uint32_t startVtx, uint32_t startInst);
void A740Vkd3dCmdDrawIndexed(A740Vkd3dCmdList *cl, uint32_t idxCnt, uint32_t instCnt, uint32_t startIdx, int32_t baseVtx, uint32_t startInst);
void A740Vkd3dCmdDispatch(A740Vkd3dCmdList *cl, uint32_t gx, uint32_t gy, uint32_t gz);
void A740Vkd3dCmdCopyBufferRegion(A740Vkd3dCmdList *cl, A740Vkd3dResource *dst, uint64_t dstOff,
                                  A740Vkd3dResource *src, uint64_t srcOff, uint64_t numBytes);
void A740Vkd3dCmdCopyTextureRegion(A740Vkd3dCmdList *cl, const A740D12TexCopyLoc *dst, uint32_t dx, uint32_t dy, uint32_t dz,
                                   const A740D12TexCopyLoc *src, const A740D12Box *srcBox);
void A740Vkd3dCmdCopyResource(A740Vkd3dCmdList *cl, A740Vkd3dResource *dst, A740Vkd3dResource *src);
void A740Vkd3dCmdCopyTiles(A740Vkd3dCmdList *cl, A740Vkd3dResource *tiledRes, const A740D12TileCoord *coord,
                           const A740D12TileRegionSize *size, A740Vkd3dResource *buf, uint64_t bufOff, uint32_t flags);
void A740Vkd3dCmdResolveSubresource(A740Vkd3dCmdList *cl, A740Vkd3dResource *dst, uint32_t dstSub,
                                    A740Vkd3dResource *src, uint32_t srcSub, uint32_t format);
void A740Vkd3dCmdResolveSubresourceRegion(A740Vkd3dCmdList *cl, A740Vkd3dResource *dst, uint32_t dstSub,
                                          uint32_t dstX, uint32_t dstY, A740Vkd3dResource *src, uint32_t srcSub,
                                          const A740D12Rect *srcRect, uint32_t format, uint32_t mode);
void A740Vkd3dCmdClearRtv(A740Vkd3dCmdList *cl, uint64_t rtvCpu, const float color[4], uint32_t numRects, const A740D12Rect *rects);
void A740Vkd3dCmdClearDsv(A740Vkd3dCmdList *cl, uint64_t dsvCpu, uint32_t clearFlags, float depth, uint8_t stencil,
                          uint32_t numRects, const A740D12Rect *rects);
void A740Vkd3dCmdClearUavUint(A740Vkd3dCmdList *cl, uint64_t gpuH, uint64_t cpuH, A740Vkd3dResource *res,
                              const uint32_t vals[4], uint32_t numRects, const A740D12Rect *rects);
void A740Vkd3dCmdClearUavFloat(A740Vkd3dCmdList *cl, uint64_t gpuH, uint64_t cpuH, A740Vkd3dResource *res,
                               const float vals[4], uint32_t numRects, const A740D12Rect *rects);
void A740Vkd3dCmdDiscardResource(A740Vkd3dCmdList *cl, A740Vkd3dResource *res, uint32_t numRects, const A740D12Rect *rects,
                                 uint32_t firstSub, uint32_t numSubs, int hasRegion);
void A740Vkd3dCmdResourceBarrier(A740Vkd3dCmdList *cl, uint32_t count, const A740D12Barrier *barriers);
void A740Vkd3dCmdExecuteBundle(A740Vkd3dCmdList *cl, A740Vkd3dCmdList *bundle);
void A740Vkd3dCmdExecuteIndirect(A740Vkd3dCmdList *cl, A740Vkd3dCmdSig *sig, uint32_t maxCount,
                                 A740Vkd3dResource *argBuf, uint64_t argOff,
                                 A740Vkd3dResource *cntBuf, uint64_t cntOff);
void A740Vkd3dCmdBeginQuery(A740Vkd3dCmdList *cl, A740Vkd3dQueryHeap *qh, uint32_t type, uint32_t idx);
void A740Vkd3dCmdEndQuery(A740Vkd3dCmdList *cl, A740Vkd3dQueryHeap *qh, uint32_t type, uint32_t idx);
void A740Vkd3dCmdResolveQueryData(A740Vkd3dCmdList *cl, A740Vkd3dQueryHeap *qh, uint32_t type,
                                  uint32_t startIdx, uint32_t numQueries, A740Vkd3dResource *dst, uint64_t dstOff);
void A740Vkd3dCmdSetPredication(A740Vkd3dCmdList *cl, A740Vkd3dResource *buf, uint64_t offset, uint32_t op);
void A740Vkd3dCmdSetTopology(A740Vkd3dCmdList *cl, uint32_t topo);
void A740Vkd3dCmdSetViewports(A740Vkd3dCmdList *cl, uint32_t count, const A740D12Viewport *vps);
void A740Vkd3dCmdSetScissors(A740Vkd3dCmdList *cl, uint32_t count, const A740D12Rect *rects);
void A740Vkd3dCmdSetBlendFactor(A740Vkd3dCmdList *cl, const float factor[4]);
void A740Vkd3dCmdSetStencilRef(A740Vkd3dCmdList *cl, uint32_t ref);
void A740Vkd3dCmdSetFrontAndBackStencilRef(A740Vkd3dCmdList *cl, uint32_t frontRef, uint32_t backRef);
void A740Vkd3dCmdSetDepthBounds(A740Vkd3dCmdList *cl, float minD, float maxD);
void A740Vkd3dCmdSetSamplePositions(A740Vkd3dCmdList *cl, uint32_t numSamples, uint32_t numPixels, const int8_t *xyPairs);
void A740Vkd3dCmdSetViewInstanceMask(A740Vkd3dCmdList *cl, uint32_t mask);
void A740Vkd3dCmdWriteBufferImmediate(A740Vkd3dCmdList *cl, uint32_t count, const uint64_t *dests, const uint32_t *vals, const uint32_t *modes);
void A740Vkd3dCmdSetPso(A740Vkd3dCmdList *cl, A740Vkd3dPso *pso);
void A740Vkd3dCmdSetDescriptorHeaps(A740Vkd3dCmdList *cl, uint32_t count, A740Vkd3dDescHeap **heaps);
void A740Vkd3dCmdSetRootSig(A740Vkd3dCmdList *cl, int isCompute, A740Vkd3dRootSig *rs);
void A740Vkd3dCmdSetRootDescTable(A740Vkd3dCmdList *cl, int isCompute, uint32_t idx, uint64_t gpuHandle);
void A740Vkd3dCmdSetRoot32BitConst(A740Vkd3dCmdList *cl, int isCompute, uint32_t idx, uint32_t val, uint32_t off);
void A740Vkd3dCmdSetRoot32BitConsts(A740Vkd3dCmdList *cl, int isCompute, uint32_t idx, uint32_t num, const void *data, uint32_t off);
void A740Vkd3dCmdSetRootCbv(A740Vkd3dCmdList *cl, int isCompute, uint32_t idx, uint64_t va);
void A740Vkd3dCmdSetRootSrv(A740Vkd3dCmdList *cl, int isCompute, uint32_t idx, uint64_t va);
void A740Vkd3dCmdSetRootUav(A740Vkd3dCmdList *cl, int isCompute, uint32_t idx, uint64_t va);
void A740Vkd3dCmdSetIndexBuffer(A740Vkd3dCmdList *cl, uint64_t va, uint32_t sizeBytes, uint32_t format, int valid);
void A740Vkd3dCmdSetVertexBuffers(A740Vkd3dCmdList *cl, uint32_t startSlot, uint32_t numViews, const A740D12VertexBufferView *views);
void A740Vkd3dCmdSetSoTargets(A740Vkd3dCmdList *cl, uint32_t startSlot, uint32_t numViews, const A740D12StreamOutputView *views);
void A740Vkd3dCmdSetRenderTargets(A740Vkd3dCmdList *cl, uint32_t numRtv, const uint64_t *rtvCpu, int singleHandle, uint64_t dsvCpu, int hasDsv);
void A740Vkd3dCmdClearRootArguments(A740Vkd3dCmdList *cl);

/* Diagnostic error queries (non-invasive) */
int32_t A740Vkd3dGetLastError(char *outBuf, size_t bufCap);
int32_t A740Vkd3dGetDeviceRemovedReason(A740Vkd3dDevice *dev);

#ifdef __cplusplus
}
#endif

#endif /* A740_D12_VKD3D_H */
