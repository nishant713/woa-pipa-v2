/*
 * a740_dxbc_wrap.h - Pure C/C++ DXBC/DXIL container synthesizer for WDDM D3D12 DDI.
 *
 * Microsoft d3d12core.dll strips the outer DXBC container before calling UMD
 * Create*Shader_0026:
 *   - SM 4.x / 5.x: pShaderCode is a raw SHDR/SHEX token stream + IOSignatures
 *   - SM 6.x:       pShaderCode is a raw DxilProgramHeader ('DXIL') + IOSignatures
 *                   (or occasionally a full 'DXBC' container)
 *
 * This header reconstructs a spec-compliant DXBC container with:
 *   - ISGN/ISG1 (input signature), OSGN/OSG1 (output signature),
 *     optional PCSG/PSG1 (tessellation patch constant signature),
 *   - SHDR / SHEX / DXIL payload chunk,
 *   - Genuine Microsoft DXBC MD5 digest in bytes [4..20) so cache keys never collide.
 *
 * Non-sysval semantics use "__WDDM_REG__" with SemanticIndex = Register so upstream
 * vkd3d-proton (with our state.c __WDDM_REG__ patch) matches vertex inputs and
 * cross-stage IO cleanly across SM4, SM5, SM6, and mixed pipelines.
 */
#ifndef A740_DXBC_WRAP_H
#define A740_DXBC_WRAP_H

#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

#define A740_FOURCC(a, b, c, d) \
    ((uint32_t)(uint8_t)(a) | ((uint32_t)(uint8_t)(b) << 8) | \
     ((uint32_t)(uint8_t)(c) << 16) | ((uint32_t)(uint8_t)(d) << 24))

#define A740_TAG_DXBC A740_FOURCC('D', 'X', 'B', 'C')
#define A740_TAG_DXIL A740_FOURCC('D', 'X', 'I', 'L')
#define A740_TAG_SHEX A740_FOURCC('S', 'H', 'E', 'X')
#define A740_TAG_SHDR A740_FOURCC('S', 'H', 'D', 'R')
#define A740_TAG_ISGN A740_FOURCC('I', 'S', 'G', 'N')
#define A740_TAG_ISG1 A740_FOURCC('I', 'S', 'G', '1')
#define A740_TAG_OSGN A740_FOURCC('O', 'S', 'G', 'N')
#define A740_TAG_OSG1 A740_FOURCC('O', 'S', 'G', '1')
#define A740_TAG_PCSG A740_FOURCC('P', 'C', 'S', 'G')
#define A740_TAG_PSG1 A740_FOURCC('P', 'S', 'G', '1')

typedef struct A740DxbcSigEntry {
    uint32_t systemValue;
    uint32_t reg;
    uint8_t  mask;
    uint8_t  stream;
    uint32_t componentType;
    uint32_t minPrecision;
} A740DxbcSigEntry;

static inline void a740_put_u32(uint8_t *dst, uint32_t v)
{
    dst[0] = (uint8_t)(v & 0xFFu);
    dst[1] = (uint8_t)((v >> 8) & 0xFFu);
    dst[2] = (uint8_t)((v >> 16) & 0xFFu);
    dst[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static inline uint32_t a740_get_u32(const uint8_t *src)
{
    return (uint32_t)src[0] |
           ((uint32_t)src[1] << 8) |
           ((uint32_t)src[2] << 16) |
           ((uint32_t)src[3] << 24);
}

static inline uint32_t a740_rotl32(uint32_t x, uint32_t s)
{
    return (x << s) | (x >> (32u - s));
}

static inline void a740_md5_transform(uint32_t state[4], const uint32_t x[16])
{
    static const uint32_t k[64] = {
        0xd76aa478u, 0xe8c7b756u, 0x242070dbu, 0xc1bdceeeu,
        0xf57c0fafu, 0x4787c62au, 0xa8304613u, 0xfd469501u,
        0x698098d8u, 0x8b44f7afu, 0xffff5bb1u, 0x895cd7beu,
        0x6b901122u, 0xfd987193u, 0xa679438eu, 0x49b40821u,
        0xf61e2562u, 0xc040b340u, 0x265e5a51u, 0xe9b6c7aau,
        0xd62f105du, 0x02441453u, 0xd8a1e681u, 0xe7d3fbc8u,
        0x21e1cde6u, 0xc33707d6u, 0xf4d50d87u, 0x455a14edu,
        0xa9e3e905u, 0xfcefa3f8u, 0x676f02d9u, 0x8d2a4c8au,
        0xfffa3942u, 0x8771f681u, 0x6d9d6122u, 0xfde5380cu,
        0xa4beea44u, 0x4bdecfa9u, 0xf6bb4b60u, 0xbebfbc70u,
        0x289b7ec6u, 0xeaa127fau, 0xd4ef3085u, 0x04881d05u,
        0xd9d4d039u, 0xe6db99e5u, 0x1fa27cf8u, 0xc4ac5665u,
        0xf4292244u, 0x432aff97u, 0xab9423a7u, 0xfc93a039u,
        0x655b59c3u, 0x8f0ccc92u, 0xffeff47du, 0x85845dd1u,
        0x6fa87e4fu, 0xfe2ce6e0u, 0xa3014314u, 0x4e0811a1u,
        0xf7537e82u, 0xbd3af235u, 0x2ad7d2bbu, 0xeb86d391u
    };
    static const uint8_t s[64] = {
        7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22,
        5,  9, 14, 20, 5,  9, 14, 20, 5,  9, 14, 20, 5,  9, 14, 20,
        4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23,
        6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21
    };
    uint32_t a = state[0], b = state[1], c = state[2], d = state[3];
    uint32_t i;

    for (i = 0; i < 64u; ++i)
    {
        uint32_t f, g, tmp;
        if (i < 16u)
        {
            f = (b & c) | ((~b) & d);
            g = i;
        }
        else if (i < 32u)
        {
            f = (d & b) | ((~d) & c);
            g = (5u * i + 1u) & 15u;
        }
        else if (i < 48u)
        {
            f = b ^ c ^ d;
            g = (3u * i + 5u) & 15u;
        }
        else
        {
            f = c ^ (b | (~d));
            g = (7u * i) & 15u;
        }
        tmp = d;
        d = c;
        c = b;
        b = b + a740_rotl32(a + f + k[i] + x[g], s[i]);
        a = tmp;
    }
    state[0] += a;
    state[1] += b;
    state[2] += c;
    state[3] += d;
}

/* Official Microsoft DXBC MD5 variant hashing bytes [20..totalSize) */
static inline void a740_dxbc_compute_md5(uint8_t *dxbc, size_t totalSize)
{
    uint32_t state[4] = { 0x67452301u, 0xefcdab89u, 0x98badcfeu, 0x10325476u };
    const uint8_t *data;
    size_t len, off, rem;
    uint32_t block[16];
    uint8_t pad[64];
    uint32_t bitLen;
    size_t i;

    if (!dxbc || totalSize < 20u)
        return;

    data = dxbc + 20u;
    len  = totalSize - 20u;
    off  = 0;

    while (off + 64u <= len)
    {
        for (i = 0; i < 16u; ++i)
            block[i] = a740_get_u32(data + off + i * 4u);
        a740_md5_transform(state, block);
        off += 64u;
    }

    rem    = len - off;
    bitLen = (uint32_t)(len * 8u);

    memset(pad, 0, sizeof(pad));
    if (rem > 0)
        memcpy(pad, data + off, rem);
    pad[rem] = 0x80u;

    if (rem >= 56u)
    {
        for (i = 0; i < 16u; ++i)
            block[i] = a740_get_u32(pad + i * 4u);
        a740_md5_transform(state, block);
        memset(block, 0, sizeof(block));
        block[0]  = bitLen;
        block[15] = (uint32_t)((len >> 2) | 1u);
        a740_md5_transform(state, block);
    }
    else
    {
        for (i = 0; i < 16u; ++i)
            block[i] = a740_get_u32(pad + i * 4u);
        block[14] = bitLen;
        block[15] = (uint32_t)((len >> 2) | 1u);
        a740_md5_transform(state, block);
    }

    for (i = 0; i < 4u; ++i)
        a740_put_u32(dxbc + 4u + i * 4u, state[i]);
}

static inline const char *a740_dxbc_sysval_name(uint32_t sv, int isOutput, int stage, uint32_t reg)
{
    switch (sv)
    {
        case 1u:  return "SV_Position";
        case 2u:  return "SV_ClipDistance";
        case 3u:  return "SV_CullDistance";
        case 4u:  return "SV_RenderTargetArrayIndex";
        case 5u:  return "SV_ViewportArrayIndex";
        case 6u:  return "SV_VertexID";
        case 7u:  return "SV_PrimitiveID";
        case 8u:  return "SV_InstanceID";
        case 9u:  return "SV_IsFrontFace";
        case 10u: return "SV_SampleIndex";
        case 11u:
        case 12u:
        case 13u:
        case 14u:
        case 17u:
        case 18u:
        case 19u:
        case 21u:
        case 22u: return "SV_TessFactor";
        case 15u:
        case 16u:
        case 20u: return "SV_InsideTessFactor";
        case 23u: return "SV_Barycentrics";
        case 24u: return "SV_ShadingRate";
        case 25u: return "SV_CullPrimitive";
        case 64u: return "SV_Target";
        case 65u: return "SV_Depth";
        case 66u: return "SV_Coverage";
        case 67u: return "SV_DepthGreaterEqual";
        case 68u: return "SV_DepthLessEqual";
        case 69u: return "SV_StencilRef";
        case 70u: return "SV_InnerCoverage";
        default:
            if (stage == 1 && isOutput && reg < 8u)
                return "SV_Target";
            if (stage == 1 && isOutput && reg == 0xFFFFFFFFu)
                return "SV_Depth";
            return "__WDDM_REG__";
    }
}

static inline const char *a740_dxbc_resolve_entry(const A740DxbcSigEntry *e, uint32_t entryIdx,
                                                  int isOutput, int stage,
                                                  int *depthEmitted, uint32_t *clipIdx, uint32_t *cullIdx,
                                                  uint32_t *outSv, uint32_t *outSemIdx)
{
    uint32_t sv = e->systemValue;
    uint32_t semIdx = 0u;
    uint32_t compMask = (uint32_t)(e->mask & 0xFu);
    uint32_t firstComp = 0u;
    const char *name = a740_dxbc_sysval_name(sv, isOutput, stage, e->reg);
    (void)clipIdx;
    (void)cullIdx;

    if (compMask != 0u)
    {
        while (firstComp < 4u && !(compMask & (1u << firstComp)))
            firstComp++;
    }

    if (sv == 64u || (sv == 0u && stage == 1 && isOutput && e->reg < 8u))
    {
        sv = 64u; /* D3D_NAME_TARGET */
        semIdx = e->reg;
    }
    else if (sv == 65u || sv == 67u || sv == 68u)
    {
        *depthEmitted = 1;
        semIdx = 0u;
    }
    else if (sv == 0u && stage == 1 && isOutput && e->reg == 0xFFFFFFFFu)
    {
        if (!*depthEmitted)
        {
            *depthEmitted = 1;
            sv = 65u; /* D3D_NAME_DEPTH */
            semIdx = 0u;
            name = "SV_Depth";
        }
        else
        {
            sv = 0u;
            semIdx = entryIdx;
            name = "__WDDM_REG__";
        }
    }
    else if (sv == 0u && stage == 0 && !isOutput)
    {
        /* VS inputs map 1:1 to InputRegister for D3D12_INPUT_ELEMENT_DESC */
        semIdx = e->reg;
    }
    else if (sv == 0u)
    {
        /* Inter-stage varyings can pack multiple semantics into disjoint components of the same register
         * (e.g. reg 1 mask 0x1 and reg 1 mask 0xe). Encode (reg << 2) | firstComp so every packed element
         * gets a unique injective SemanticIndex while staying deterministic across adjacent stages. */
        semIdx = (e->reg << 2) | firstComp;
    }
    else if (sv == 2u || sv == 3u)
    {
        /* Deterministic (reg << 2) | firstComp matches cross-stage partial consumption of
         * SV_ClipDistance / SV_CullDistance without sequential-counter drift. */
        semIdx = (e->reg << 2) | firstComp;
    }
    else if (sv >= 11u && sv <= 14u)
    {
        /* D3D10_SB_NAME quad edge factors [11..14] -> D3D_NAME_FINAL_QUAD_EDGE_TESSFACTOR (11) */
        semIdx = sv - 11u;
        sv = 11u;
    }
    else if (sv >= 15u && sv <= 16u)
    {
        /* D3D10_SB_NAME quad inside factors [15..16] -> D3D_NAME_FINAL_QUAD_INSIDE_TESSFACTOR (12) */
        semIdx = sv - 15u;
        sv = 12u;
    }
    else if (sv >= 17u && sv <= 19u)
    {
        /* D3D10_SB_NAME tri edge factors [17..19] -> D3D_NAME_FINAL_TRI_EDGE_TESSFACTOR (13) */
        semIdx = sv - 17u;
        sv = 13u;
    }
    else if (sv == 20u)
    {
        /* D3D10_SB_NAME tri inside factor [20] -> D3D_NAME_FINAL_TRI_INSIDE_TESSFACTOR (14) */
        semIdx = 0u;
        sv = 14u;
    }
    else if (sv == 21u)
    {
        /* D3D10_SB_NAME line detail factor [21] -> D3D_NAME_FINAL_LINE_DETAIL_TESSFACTOR (15) */
        semIdx = 0u;
        sv = 15u;
    }
    else if (sv == 22u)
    {
        /* D3D10_SB_NAME line density factor [22] -> D3D_NAME_FINAL_LINE_DENSITY_TESSFACTOR (16) */
        semIdx = 1u;
        sv = 16u;
    }
    else if ((sv > 25u && sv < 64u) || sv > 70u)
    {
        /* Unknown/undefined D3D10_SB_NAME value -> treat as generic varying */
        sv = 0u;
        semIdx = (e->reg << 2) | firstComp;
    }

    if (outSv)
        *outSv = sv;
    if (outSemIdx)
        *outSemIdx = semIdx;
    return name;
}

static inline uint8_t *a740_dxbc_build_sig_chunk(const A740DxbcSigEntry *entries, uint32_t count,
                                                 int isOutput, int stage,
                                                 uint32_t *outTag, size_t *outSize,
                                                 uint32_t baseTag, uint32_t v1Tag)
{
    int useV1 = 0;
    uint32_t entryStride;
    size_t strBase, strBytes = 0, totalSize;
    uint32_t i;
    uint8_t *buf;
    size_t strOff;
    uint32_t clipIdx = 0, cullIdx = 0;
    int depthEmitted = 0;

    for (i = 0; i < count; ++i)
    {
        if (entries[i].stream != 0u || entries[i].minPrecision != 0u)
        {
            useV1 = 1;
            break;
        }
    }

    *outTag     = useV1 ? v1Tag : baseTag;
    entryStride = useV1 ? 32u : 24u;
    strBase     = 8u + (size_t)count * entryStride;

    for (i = 0; i < count; ++i)
    {
        const char *name = a740_dxbc_resolve_entry(&entries[i], i, isOutput, stage,
                                                   &depthEmitted, &clipIdx, &cullIdx, NULL, NULL);
        strBytes += strlen(name) + 1u;
    }
    strBytes = (strBytes + 3u) & ~(size_t)3u;
    totalSize = strBase + strBytes;

    buf = (uint8_t *)calloc(1, totalSize);
    if (!buf)
    {
        *outSize = 0;
        return NULL;
    }

    a740_put_u32(buf + 0, count);
    a740_put_u32(buf + 4, 8u);

    strOff = strBase;
    clipIdx = 0;
    cullIdx = 0;
    depthEmitted = 0;
    for (i = 0; i < count; ++i)
    {
        const A740DxbcSigEntry *e = &entries[i];
        uint32_t semIdx = 0u;
        uint32_t sv = 0u;
        const char *name = a740_dxbc_resolve_entry(e, i, isOutput, stage,
                                                   &depthEmitted, &clipIdx, &cullIdx, &sv, &semIdx);
        size_t nameLen = strlen(name) + 1u;
        uint32_t compType = e->componentType;
        uint32_t compMask = (uint32_t)(e->mask & 0xFu);
        /* DXBC ReadWriteMask: AlwaysReadsMask for inputs, NeverWritesMask (0 = all written) for outputs */
        uint32_t maskRw = compMask | (isOutput ? 0u : (compMask << 8));
        uint8_t *ep = buf + 8u + (size_t)i * entryStride;

        memcpy(buf + strOff, name, nameLen);

        if (useV1)
        {
            a740_put_u32(ep + 0,  (uint32_t)e->stream);
            a740_put_u32(ep + 4,  (uint32_t)strOff);
            a740_put_u32(ep + 8,  semIdx);
            a740_put_u32(ep + 12, sv);
            a740_put_u32(ep + 16, compType);
            a740_put_u32(ep + 20, e->reg);
            a740_put_u32(ep + 24, maskRw);
            a740_put_u32(ep + 28, e->minPrecision);
        }
        else
        {
            a740_put_u32(ep + 0,  (uint32_t)strOff);
            a740_put_u32(ep + 4,  semIdx);
            a740_put_u32(ep + 8,  sv);
            a740_put_u32(ep + 12, compType);
            a740_put_u32(ep + 16, e->reg);
            a740_put_u32(ep + 20, maskRw);
        }

        strOff += nameLen;
    }

    *outSize = totalSize;
    return buf;
}

static inline int A740WrapDdiShaderToDxbc(int stage, const uint32_t *code,
                                          const A740DxbcSigEntry *inSig, uint32_t numIn,
                                          const A740DxbcSigEntry *outSig, uint32_t numOut,
                                          const A740DxbcSigEntry *pcSig, uint32_t numPc,
                                          uint8_t **outBuf, size_t *outSize)
{
    uint32_t dwords, codeBytes, payloadTag;
    uint8_t *isgn = NULL, *osgn = NULL, *pcsg = NULL, *dxbc = NULL;
    uint32_t isgnTag = 0, osgnTag = 0, pcsgTag = 0;
    size_t isgnSz = 0, osgnSz = 0, pcsgSz = 0;
    uint32_t chunkCount = 0;
    uint32_t chunkTags[4];
    const uint8_t *chunkPtrs[4];
    size_t chunkSizes[4];
    size_t headerSize, totalSize, off;
    uint32_t i;

    if (!outBuf || !outSize)
        return -1;
    *outBuf  = NULL;
    *outSize = 0;
    if (!code)
        return -1;

    /* Pass-through if already a complete DXBC container */
    if (code[0] == A740_TAG_DXBC)
    {
        uint32_t sz = code[6];
        if (sz < 32u || sz > (64u * 1024u * 1024u))
            return -1;
        dxbc = (uint8_t *)malloc(sz);
        if (!dxbc)
            return -1;
        memcpy(dxbc, code, sz);
        *outBuf  = dxbc;
        *outSize = sz;
        return 0;
    }

    /* Raw DxilProgramHeader OR SM4/5 SHDR/SHEX stream: dword count at code[1] */
    dwords = code[1];
    if (dwords < 2u || dwords > (16u * 1024u * 1024u))
        return -1;
    codeBytes = dwords * 4u;

    if (dwords >= 6u && code[2] == A740_TAG_DXIL)
        payloadTag = A740_TAG_DXIL;
    else if (((code[0] >> 4) & 0xFu) >= 5u)
        payloadTag = A740_TAG_SHEX;
    else
        payloadTag = A740_TAG_SHDR;

    /* Synthesize signature chunks (required by vkd3d-proton for BOTH SM4/5 and SM6 graphics stages) */
    if (stage != 5 /* not CS */)
    {
        isgn = a740_dxbc_build_sig_chunk(inSig, numIn, 0, stage, &isgnTag, &isgnSz, A740_TAG_ISGN, A740_TAG_ISG1);
        osgn = a740_dxbc_build_sig_chunk(outSig, numOut, 1, stage, &osgnTag, &osgnSz, A740_TAG_OSGN, A740_TAG_OSG1);
        if (!isgn || !osgn)
            goto fail;
        chunkTags[chunkCount]  = isgnTag; chunkPtrs[chunkCount]  = isgn; chunkSizes[chunkCount]  = isgnSz; chunkCount++;
        chunkTags[chunkCount]  = osgnTag; chunkPtrs[chunkCount]  = osgn; chunkSizes[chunkCount]  = osgnSz; chunkCount++;
        if (numPc > 0 && pcSig)
        {
            pcsg = a740_dxbc_build_sig_chunk(pcSig, numPc, (stage == 3) ? 1 : 0, stage,
                                             &pcsgTag, &pcsgSz, A740_TAG_PCSG, A740_TAG_PSG1);
            if (!pcsg)
                goto fail;
            chunkTags[chunkCount] = pcsgTag; chunkPtrs[chunkCount] = pcsg; chunkSizes[chunkCount] = pcsgSz; chunkCount++;
        }
        else if (stage == 3 || stage == 4)
        {
            /* Always emit an empty PSG1 patch-constant signature chunk for HS/DS even when numPc == 0. */
            pcsg = a740_dxbc_build_sig_chunk(NULL, 0u, (stage == 3) ? 1 : 0, stage,
                                             &pcsgTag, &pcsgSz, A740_TAG_PSG1, A740_TAG_PSG1);
            if (!pcsg)
                goto fail;
            chunkTags[chunkCount] = pcsgTag; chunkPtrs[chunkCount] = pcsg; chunkSizes[chunkCount] = pcsgSz; chunkCount++;
        }
    }

    chunkTags[chunkCount]  = payloadTag;
    chunkPtrs[chunkCount]  = (const uint8_t *)code;
    chunkSizes[chunkCount] = codeBytes;
    chunkCount++;

    headerSize = 32u + (size_t)chunkCount * 4u;
    totalSize  = headerSize;
    for (i = 0; i < chunkCount; ++i)
        totalSize += 8u + chunkSizes[i];

    dxbc = (uint8_t *)calloc(1, totalSize);
    if (!dxbc)
        goto fail;

    a740_put_u32(dxbc + 0,  A740_TAG_DXBC);
    /* bytes [4..20) populated below by a740_dxbc_compute_md5 */
    a740_put_u32(dxbc + 20, 1u); /* version 1 */
    a740_put_u32(dxbc + 24, (uint32_t)totalSize);
    a740_put_u32(dxbc + 28, chunkCount);

    off = headerSize;
    for (i = 0; i < chunkCount; ++i)
    {
        a740_put_u32(dxbc + 32u + (size_t)i * 4u, (uint32_t)off);
        a740_put_u32(dxbc + off,      chunkTags[i]);
        a740_put_u32(dxbc + off + 4u, (uint32_t)chunkSizes[i]);
        memcpy(dxbc + off + 8u, chunkPtrs[i], chunkSizes[i]);
        off += 8u + chunkSizes[i];
    }

    a740_dxbc_compute_md5(dxbc, totalSize);

    free(pcsg);
    free(osgn);
    free(isgn);
    *outBuf  = dxbc;
    *outSize = totalSize;
    return 0;

fail:
    free(dxbc);
    free(pcsg);
    free(osgn);
    free(isgn);
    return -1;
}

#ifdef __cplusplus
}
#endif

#endif /* A740_DXBC_WRAP_H */
