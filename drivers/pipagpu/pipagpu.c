/*
 * pipagpu - boot-start helper for Xiaomi Pad 6 (pipa) GPU bring-up.
 *
 * Nothing powers the Adreno CX domain at boot, so qcsmmu8250 hangs the bus when it touches the
 * GPU SMMU (MMU1 @0x3DA0000). This driver has no device: its DriverEntry (boot phase, before PnP
 * starts demand-start device drivers) turns on the GCC GPU clocks, GPUCC AHB/CXO, the GPU CX GDSC
 * and the SMMU clock vote (offsets from Linux gcc-sm8250.c / gpucc-sm8250.c), then stays loaded.
 * Proven step by step by the pipapwr GPU probe.
 */
#include <ntddk.h>
#include <ntstrsafe.h>

/* 2026-11-28: 0 = leave GX GDSC collapsed and do not vote MX/GFX from the apps RSC, as Linux does before the GMU
   boots (the GPU RSC/GMU vote and power GX themselves). The GPU RSC handshake (RSCC_CONTROL_ACK bit1) never
   completed with GX forced on. */
#define PIPAGPU_GX_ON 0
#define LOG(fmt, ...) DbgPrintEx(DPFLTR_IHVDRIVER_ID, DPFLTR_ERROR_LEVEL, "pipagpu: " fmt "\n", __VA_ARGS__)

static PUCHAR Map(ULONGLONG pa, SIZE_T len)
{
    PHYSICAL_ADDRESS a; a.QuadPart = (LONGLONG)pa;
    return (PUCHAR)MmMapIoSpaceEx(a, len, PAGE_READWRITE | PAGE_NOCACHE);
}
static ULONG R(PUCHAR b, ULONG o) { return READ_REGISTER_ULONG((volatile ULONG *)(b + o)); }
static VOID  W(PUCHAR b, ULONG o, ULONG v) { WRITE_REGISTER_ULONG((volatile ULONG *)(b + o), v); }
static VOID  Set(PUCHAR b, ULONG o, ULONG bits) { W(b, o, R(b, o) | bits); KeStallExecutionProcessor(10); }


/* ---- RPMh: vote the GFX rail (ARC "gfx.lvl") through an apps-RSC active TCS ----
 * cmd-db (reserved mem 0x80820000, sm8250.dtsi aop_cmd_db_mem) gives the ARC address and level
 * table; apps RSC DRV2 @0x18220000, TCS block +0xD00, TCS stride 0x2A0, cmd stride 0x14
 * (rpmh-rsc.c, sm8250 tcs-config: ACTIVE 2 first). One write, response required, then poll. */
#pragma pack(push, 1)
typedef struct { USHORT slv, hdr_off, data_off, cnt, ver, rsvd[3]; } RSC_HDR;
typedef struct { UCHAR id[8]; ULONG prio[2]; ULONG addr; USHORT len, off; } ENT_HDR;
#pragma pack(pop)

static BOOLEAN CmdDbFind(PUCHAR db, const char *name, USHORT want, ULONG *addr, ULONG *lvl)
{
    PUCHAR data = db + 8 + 8 * sizeof(RSC_HDR) + 8;
    ULONG i, j, k;
    if (db[4] != 0xDB || db[5] != 0x30 || db[6] != 0x03 || db[7] != 0x0C) { LOG("cmd-db: bad magic %02X%02X%02X%02X", db[4], db[5], db[6], db[7]); return FALSE; }
    for (i = 0; i < 8; i++) {
        RSC_HDR *h = (RSC_HDR *)(db + 8 + i * sizeof(RSC_HDR));
        if (!h->cnt) continue;
        for (j = 0; j < h->cnt; j++) {
            ENT_HDR *e = (ENT_HDR *)(data + h->hdr_off + j * sizeof(ENT_HDR));
            for (k = 0; k < 8 && name[k] && e->id[k] == (UCHAR)name[k]; k++);
            if (k < 8 && (name[k] || e->id[k])) continue;
            {
                USHORT *v = (USHORT *)(data + h->data_off + e->off);
                ULONG n = e->len / 2, best = n ? n - 1 : 0;
                for (k = 0; k < n; k++) if (v[k] >= want) { best = k; break; }
                LOG("cmd-db: %s addr=%05X levels=%lu pick hlvl %lu (vlvl %u)", name, e->addr, n, best, n ? v[best] : 0);
                *addr = e->addr; *lvl = best; return TRUE;
            }
        }
    }
    LOG("cmd-db: %s not found", name); return FALSE;
}


static VOID RpmhWrite(PUCHAR tcs, const char *name, ULONG addr, ULONG lvl)
{
    ULONG id, t;
    PUCHAR c;
    for (id = 0; id < 2; id++) if (R(tcs + id * 0x2A0, 0x18)) break;       /* DRV_STATUS != 0 -> idle */
    if (id == 2) { LOG("rpmh: no idle active TCS for %s", name); return; }
    c = tcs + id * 0x2A0;
    W(c, 0x30, 8 | (1u << 8) | (1u << 16));     /* MSGID: len 8, resp req, write */
    W(c, 0x34, addr);
    W(c, 0x38, lvl);
    W(c, 0x10, 1);
    W(c, 0x1C, 1);
    W(c, 0x14, 0);
    W(c, 0x14, 1u << 16);
    W(c, 0x14, (1u << 16) | (1u << 24));
    for (t = 0; t < 10000 && !(R(tcs, 0x04) & (1u << id)); t++) KeStallExecutionProcessor(10);
    LOG("rpmh: tcs%lu %s=%lu irq_status=%08X cmd_status=%08X (%lu0 us)%s", id, name, lvl,
        R(tcs, 0x04), R(c, 0x3C), t, t >= 10000 ? " TIMEOUT" : "");
    /* leave the TCS exactly as the PEP's RPMh survey expects a quiescent one: no enable, no
       wait-for-completion, no AMC mode, no pending IRQ (a leftover WAIT bit marks it "configured") */
    W(c, 0x1C, 0); W(c, 0x10, 0); W(c, 0x14, 0);
    W(c, 0x30, 0); W(c, 0x34, 0); W(c, 0x38, 0);
    W(tcs, 0x08, 1u << id);
    LOG("rpmh: tcs%lu after cleanup ctrl=%08X en=%08X wait=%08X status=%08X irq_en=%08X irq_st=%08X", id,
        R(c, 0x14), R(c, 0x1C), R(c, 0x10), R(c, 0x18), R(tcs, 0x00), R(tcs, 0x04));
}

static VOID VoteGfxRail(VOID)
{
    PUCHAR io = NULL, rsc = Map(0x18220000ull, 0x4000), tcs;
    PUCHAR db = (PUCHAR)ExAllocatePool2(POOL_FLAG_NON_PAGED, 0x20000, 'ugpP');
    ULONG addr, lvl, t, dbpa = 0x80820000, dblen = 0;
    {   /* AOP msg RAM dictionary (downstream "qcom,cmd-db" reg 0xC3F000C): cmd-db base, size */
        PUCHAR dict = Map(0x0C3F0000ull, 0x1000);
        if (dict) { dbpa = R(dict, 0xC); dblen = R(dict, 0x10); MmUnmapIoSpace(dict, 0x1000); }
        LOG("cmd-db: dictionary base=%08X size=%X", dbpa, dblen);
        if (!dbpa || dbpa == 0xFFFFFFFF) dbpa = 0x80820000;
    }
    io = Map(dbpa, 0x20000);
    if (!io || !rsc || !db) { LOG("rpmh: map/alloc failed io=%p rsc=%p", io, rsc); goto out; }
    /* copy with aligned 32-bit reads: device mappings fault on the unaligned accesses parsing needs */
    if (!dblen || dblen > 0x20000) dblen = 0x20000;
    RtlZeroMemory(db, 0x20000);
    for (t = 0; t < dblen; t += 4) *(ULONG *)(db + t) = R(io, t);
    tcs = rsc + 0xD00;
    /* MX must be >= GFX: raise MX to NOM first (ARC aggregates max, so this only raises), then GFX to SVS */
    if (CmdDbFind(db, "mx.lvl", 256, &addr, &lvl)) RpmhWrite(tcs, "mx.lvl", addr, lvl);
    if (CmdDbFind(db, "gfx.lvl", 128, &addr, &lvl)) RpmhWrite(tcs, "gfx.lvl", addr, lvl);
out:
    if (io) MmUnmapIoSpace(io, 0x20000);
    if (db) ExFreePoolWithTag(db, 'ugpP');
    if (rsc) MmUnmapIoSpace(rsc, 0x4000);
}


/* ---- Secure world (SCM) calls, as Linux drivers/firmware/qcom/qcom_scm-smc.c does on SM8250 ----
 * SMCCC 64-bit standard call, owner SIP: x0 = 0x42000000 | svc<<8 | cmd, x1 = arginfo, x2.. = args,
 * x6 = session (QCOM A6 quirk). Returns x0 = status (0 ok, 1 = interrupted -> resume), x1.. = results.
 * MSVC has no SMC intrinsic and no inline asm, so the 15-instruction thunk below runs from executable
 * non-paged pool (no HVCI on pipa). It loads x0..x7 from regs[], executes SMC #0, stores x0..x7 back. */
static const ULONG g_SmcThunk[] = {
    0xa9be7bfd, /* stp x29,x30,[sp,#-32]! */  0xf9000bf3, /* str x19,[sp,#16] */  0xaa0003f3, /* mov x19,x0 */
    0xa9400660, 0xa9410e62, 0xa9421664, 0xa9431e66,   /* ldp x0..x7,[x19..] */
    0xd4000003, /* smc #0 */
    0xa9000660, 0xa9010e62, 0xa9021664, 0xa9031e66,   /* stp x0..x7,[x19..] */
    0xf9400bf3, /* ldr x19,[sp,#16] */  0xa8c27bfd, /* ldp x29,x30,[sp],#32 */  0xd65f03c0 /* ret */
};
typedef VOID (*SMC_FN)(ULONG64 *regs);
static SMC_FN g_Smc;

typedef NTSTATUS (NTAPI *FLUSH_ICACHE_FN)(HANDLE, PVOID, SIZE_T);   /* resolved at run time: a missing import would stop pipagpu loading */

#define SCM_SVC_BOOT 0x01
#define SCM_SVC_PIL  0x02
#define SCM_SVC_INFO 0x06
#define GPU_PAS_ID   13

/* returns x0 (SCM status); *r1 = x1 */
static LONG64 Scm(ULONG svc, ULONG cmd, ULONG arginfo, ULONG64 a0, ULONG64 a1, ULONG64 a2, ULONG64 *r1)
{
    ULONG64 regs[8];
    ULONG busy = 0;
    if (!g_Smc) return -1000;
    for (;;) {
        RtlZeroMemory(regs, sizeof(regs));
        regs[0] = 0x42000000ull | (svc << 8) | cmd;
        regs[1] = arginfo; regs[2] = a0; regs[3] = a1; regs[4] = a2;
        g_Smc(regs);
        while (regs[0] == 1) {           /* QCOM_SCM_INTERRUPTED: resume with the session TZ returned in x6 */
            ULONG64 x6 = regs[6];
            regs[0] = 1; regs[1] = arginfo; regs[2] = a0; regs[3] = a1; regs[4] = a2; regs[5] = 0; regs[6] = x6; regs[7] = 0;
            g_Smc(regs);
        }
        if ((LONG64)regs[0] == -12 && busy++ < 20) {   /* QCOM_SCM_V2_EBUSY */
            LARGE_INTEGER d; d.QuadPart = -300000; KeDelayExecutionThread(KernelMode, FALSE, &d); continue;
        }
        break;
    }
    if (r1) *r1 = regs[1];
    return (LONG64)regs[0];
}

static BOOLEAN ScmAvail(ULONG svc, ULONG cmd)
{
    ULONG64 r = 0;
    LONG64 st = Scm(SCM_SVC_INFO, 0x01, 1, 0x02000000ull | (svc << 8) | cmd, 0, 0, &r);
    LOG("scm: is_call_available(svc %02X cmd %02X) st=%lld res=%llu", svc, cmd, st, r);
    return st == 0 && r != 0;
}

static NTSTATUS ReadFileAll(PCWSTR path, PUCHAR *out, ULONG *len)
{
    UNICODE_STRING us; OBJECT_ATTRIBUTES oa; IO_STATUS_BLOCK io; HANDLE h; NTSTATUS st;
    FILE_STANDARD_INFORMATION fi;
    *out = NULL; *len = 0;
    RtlInitUnicodeString(&us, path);
    InitializeObjectAttributes(&oa, &us, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    st = ZwCreateFile(&h, GENERIC_READ | SYNCHRONIZE, &oa, &io, NULL, FILE_ATTRIBUTE_NORMAL, FILE_SHARE_READ,
                      FILE_OPEN, FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE, NULL, 0);
    if (!NT_SUCCESS(st)) return st;
    st = ZwQueryInformationFile(h, &io, &fi, sizeof(fi), FileStandardInformation);
    if (NT_SUCCESS(st) && (fi.EndOfFile.QuadPart == 0 || fi.EndOfFile.QuadPart > 0x100000)) st = STATUS_INVALID_IMAGE_FORMAT;
    if (NT_SUCCESS(st)) {
        *len = fi.EndOfFile.LowPart;
        *out = (PUCHAR)ExAllocatePool2(POOL_FLAG_NON_PAGED, *len, 'zgpP');
        if (!*out) st = STATUS_INSUFFICIENT_RESOURCES;
        else st = ZwReadFile(h, NULL, NULL, NULL, &io, *out, *len, NULL, NULL);
        if (!NT_SUCCESS(st) && *out) { ExFreePoolWithTag(*out, 'zgpP'); *out = NULL; }
    }
    ZwClose(h);
    return st;
}

/* Zap shader loader, split like Linux qcom_mdt_load() + adreno zap_shader_load_mdt():
 *  here (boot, GPU powered down): PAS_INIT_IMAGE (authenticates the metadata: ELF header + hash segment),
 *    PAS_MEM_SETUP for the reserved zap region, copy the loadable segments (a650_zap.bNN) into it.
 *    Stage 1 (2026-11-29 11:41) proved SMC from Windows works and TZ accepts pipa's Xiaomi-signed metadata.
 *  in qcdxkm8250 (local patch, its PIL zap loader +0x2b9068 replaced): PAS_AUTH_AND_RESET(13) once the GMU
 *    has the GPU powered, as Linux a6xx_hw_init does; SET_REMOTE_STATE(resume) if the image is already up.
 * The metadata buffer is never freed (TZ may refer to it until auth). */
#define ZAP_REGION_PA 0x8681A000ull   /* sm8250.dtsi gpu_mem, inside the UEFI "PIL Reserved" range */
#define ZAP_REGION_SZ 0x2000u

static BOOLEAN ZapLoadSegments(PUCHAR mdt, ULONG mlen)
{
    /* ELF32 (the a650_zap header is ELFCLASS32): e_phoff @28, e_phentsize @42, e_phnum @44;
       phdr: type, offset, vaddr, paddr, filesz, memsz, flags, align */
    ULONG phoff, phent, phnum, i, minpa = 0xFFFFFFFF, maxpa = 0, n = 0;
    PUCHAR reg; LONG64 s; ULONG64 r = 0;
    if (mlen < 52 || mdt[4] != 1) { LOG("zap: not ELF32"); return FALSE; }
    phoff = *(ULONG *)(mdt + 28); phent = *(USHORT *)(mdt + 42); phnum = *(USHORT *)(mdt + 44);
    if (phent < 32 || phoff + phent * phnum > mlen) { LOG("zap: bad phdrs"); return FALSE; }
    for (i = 0; i < phnum; i++) {
        ULONG *ph = (ULONG *)(mdt + phoff + i * phent);
        if (ph[0] != 1 || ((ph[6] >> 24) & 7) == 2) continue;      /* PT_LOAD, not the hash segment */
        if (ph[3] < minpa) minpa = ph[3];
        if (ph[3] + ph[5] > maxpa) maxpa = ph[3] + ph[5];
    }
    if (maxpa <= minpa) { LOG("zap: no loadable segment"); return FALSE; }
    maxpa = (maxpa + 0xFFF) & ~0xFFFu;
    if (maxpa - minpa > ZAP_REGION_SZ) { LOG("zap: image %X > region", maxpa - minpa); return FALSE; }
    s = Scm(SCM_SVC_PIL, 0x02, 3, GPU_PAS_ID, ZAP_REGION_PA, maxpa - minpa, &r);
    LOG("zap: PAS_MEM_SETUP(13, %llX, %X) st=%lld res=%llu", ZAP_REGION_PA, maxpa - minpa, s, r);
    if (s != 0 || r != 0) return FALSE;
    reg = Map(ZAP_REGION_PA, ZAP_REGION_SZ);
    if (!reg) { LOG("zap: cannot map region"); return FALSE; }
    RtlZeroMemory(reg, maxpa - minpa);
    for (i = 0; i < phnum; i++) {
        ULONG *ph = (ULONG *)(mdt + phoff + i * phent);
        WCHAR path[64]; PUCHAR seg = NULL; ULONG slen = 0; NTSTATUS st;
        if (ph[0] != 1 || ((ph[6] >> 24) & 7) == 2 || !ph[4]) continue;
        RtlStringCchPrintfW(path, 64, L"\\SystemRoot\\System32\\drivers\\a650_zap.b%02lu", i);
        st = ReadFileAll(path, &seg, &slen);
        if (!NT_SUCCESS(st) || slen < ph[4]) { LOG("zap: segment %lu st=%08X len=%lu need %lu", i, st, slen, ph[4]); if (seg) ExFreePoolWithTag(seg, 'zgpP'); MmUnmapIoSpace(reg, ZAP_REGION_SZ); return FALSE; }
        RtlCopyMemory(reg + (ph[3] - minpa), seg, ph[4]);
        LOG("zap: segment %lu (%lu bytes) -> %llX", i, ph[4], ZAP_REGION_PA + (ph[3] - minpa));
        ExFreePoolWithTag(seg, 'zgpP'); n++;
    }
    KeMemoryBarrier();
    MmUnmapIoSpace(reg, ZAP_REGION_SZ);
    LOG("zap: %lu segment(s) staged; qcdx will call PAS_AUTH_AND_RESET(13) after GMU start", n);
    return n != 0;
}

static VOID ZapProbeThread(PVOID ctx)
{
    PUCHAR mdt = NULL, meta = NULL; ULONG mlen = 0, i; NTSTATUS st = STATUS_UNSUCCESSFUL;
    PHYSICAL_ADDRESS lo, hi, bnd, pa; ULONG64 r = 0; LONG64 s;
    UNREFERENCED_PARAMETER(ctx);
    g_Smc = (SMC_FN)ExAllocatePool2(POOL_FLAG_NON_PAGED_EXECUTE, sizeof(g_SmcThunk), 'cgpP');
    if (!g_Smc) { LOG("scm: no executable pool"); goto out; }
    RtlCopyMemory((PVOID)g_Smc, g_SmcThunk, sizeof(g_SmcThunk));
    {   UNICODE_STRING fn; FLUSH_ICACHE_FN fl;
        RtlInitUnicodeString(&fn, L"ZwFlushInstructionCache");
        fl = (FLUSH_ICACHE_FN)MmGetSystemRoutineAddress(&fn);
        KeMemoryBarrier();
        if (fl) fl(NtCurrentProcess(), (PVOID)g_Smc, sizeof(g_SmcThunk)); else LOG("scm: ZwFlushInstructionCache not found (fresh pool, continuing)");
    }
    LOG("scm: probing secure world (SMC) ...");
    ScmAvail(SCM_SVC_INFO, 0x01);
    ScmAvail(SCM_SVC_PIL, 0x01);        /* PAS_INIT_IMAGE */
    ScmAvail(SCM_SVC_PIL, 0x02);        /* PAS_MEM_SETUP */
    ScmAvail(SCM_SVC_PIL, 0x05);        /* PAS_AUTH_AND_RESET */
    ScmAvail(SCM_SVC_BOOT, 0x0a);       /* SET_REMOTE_STATE */
    s = Scm(SCM_SVC_PIL, 0x07, 1, GPU_PAS_ID, 0, 0, &r);
    LOG("scm: pas_is_supported(13) st=%lld res=%llu", s, r);
    for (i = 0; i < 120; i++) {         /* the boot volume is not readable yet when boot drivers start */
        LARGE_INTEGER d; d.QuadPart = -10000000;
        st = ReadFileAll(L"\\SystemRoot\\System32\\drivers\\a650_zap.mdt", &mdt, &mlen);
        if (NT_SUCCESS(st) || (st != STATUS_OBJECT_PATH_NOT_FOUND && st != STATUS_DEVICE_NOT_READY &&
                               st != STATUS_OBJECT_NAME_NOT_FOUND && st != STATUS_NO_SUCH_DEVICE)) break;
        if (st == STATUS_OBJECT_NAME_NOT_FOUND && i > 30) break;
        KeDelayExecutionThread(KernelMode, FALSE, &d);
    }
    LOG("zap: a650_zap.mdt st=%08X len=%lu (after %lu s)", st, mlen, i);
    if (!NT_SUCCESS(st)) goto out;
    lo.QuadPart = 0; hi.QuadPart = 0xFFFFFFFF; bnd.QuadPart = 0;
    meta = (PUCHAR)MmAllocateContiguousMemorySpecifyCache(mlen, lo, hi, bnd, MmNonCached);
    if (!meta) { LOG("zap: no contiguous memory"); goto out; }
    RtlCopyMemory(meta, mdt, mlen);
    KeMemoryBarrier();
    pa = MmGetPhysicalAddress(meta);
    s = Scm(SCM_SVC_PIL, 0x01, 0x82 /* ARGS(2, VAL, RW) */, GPU_PAS_ID, (ULONG64)pa.QuadPart, 0, &r);
    LOG("zap: PAS_INIT_IMAGE(13, meta pa %llX len %lu) st=%lld res=%llu  -> %s", pa.QuadPart, mlen, s, r,
        (s == 0 && r == 0) ? "ACCEPTED (signature ok)" : "rejected");
    if (s == 0 && r == 0) { ZapLoadSegments(mdt, mlen); meta = NULL; /* keep the metadata for TZ */ }
out:
    if (meta) MmFreeContiguousMemorySpecifyCache(meta, mlen, MmNonCached);
    if (mdt) ExFreePoolWithTag(mdt, 'zgpP');
    PsTerminateSystemThread(STATUS_SUCCESS);
}

static VOID Unload(PDRIVER_OBJECT d) { UNREFERENCED_PARAMETER(d); }

NTSTATUS DriverEntry(PDRIVER_OBJECT drv, PUNICODE_STRING path)
{
    PUCHAR gcc71, gcc52, gpucc, smmu; ULONG t, v;
    UNREFERENCED_PARAMETER(path);
    drv->DriverUnload = Unload;
    gcc71 = Map(0x00171000ull, 0x1000);
    gcc52 = Map(0x00152000ull, 0x1000);
    gpucc = Map(0x03D90000ull, 0x9000);
    smmu  = Map(0x03DA0000ull, 0x1000);
    if (!gcc71 || !gcc52 || !gpucc || !smmu) { LOG("map failed"); return STATUS_SUCCESS; }
    Set(gcc71, 0x004, 1);                          /* gcc_gpu_cfg_ahb_clk */
    Set(gcc52, 0x000, (1u << 15) | (1u << 16));    /* gcc_gpu_gpll0(_div)_clk_src votes */
    Set(gcc71, 0x00C, 1);                          /* gcc_gpu_memnoc_gfx_clk */
    Set(gcc71, 0x018, 1);                          /* gcc_gpu_snoc_dvm_gfx_clk */
    Set(gpucc, 0x1078, 1);                         /* gpu_cc_ahb_clk */
    Set(gpucc, 0x109C, 1);                         /* gpu_cc_cxo_clk */
    v = R(gpucc, 0x106C);
    W(gpucc, 0x106C, v & ~1u);                     /* GPU CX GDSC: clear SW_COLLAPSE */
    for (t = 0; t < 1000 && !(R(gpucc, 0x1540) & 0x80000000u); t++) KeStallExecutionProcessor(10);
    Set(gpucc, 0x5000, 1);                         /* gpu_cc_hlos1_vote_gpu_smmu_clk */
    /* (after the CX GDSC is up, or the branch registers do not hold) remaining GPUCC CX branches fed by AHB/CXO (gpucc-sm8250.c): the GPU SMMU's implementation
       page (0x3DA6000) stalled qcsmmu's write with only the above on */
    Set(gpucc, 0x107C, 1);                         /* gpu_cc_crc_ahb_clk */
    Set(gpucc, 0x1088, 1);                         /* gpu_cc_cx_apb_clk */
    Set(gpucc, 0x108C, 1);                         /* gpu_cc_cx_snoc_dvm_clk */
    Set(gpucc, 0x1004, 1);                         /* gpu_cc_cxo_aon_clk */
    LOG("CX branches: crc_ahb=%08X cx_apb=%08X cx_snoc_dvm=%08X cxo_aon=%08X",
        R(gpucc, 0x107C), R(gpucc, 0x1088), R(gpucc, 0x108C), R(gpucc, 0x1004));
    {   /* GMU clock (gpucc-sm8250.c): gpu_cc_gmu_clk_src RCG @0x1120 = 200 MHz from GPLL0_OUT_MAIN_DIV
           (src sel 6, div 1.5 -> field 2), then gpu_cc_cx_gmu_clk @0x1098. qcdx's adapter start hangs a CPU
           on a register access after the SMMU step; an unclocked GMU is the prime suspect. */
        ULONG c0 = R(gpucc, 0x1120), f0 = R(gpucc, 0x1124), b0 = R(gpucc, 0x1098);
        W(gpucc, 0x1124, (f0 & ~0x71Fu) | (6u << 8) | 2u);
        W(gpucc, 0x1120, R(gpucc, 0x1120) | 1u);                         /* CMD_RCGR UPDATE */
        for (t = 0; t < 500 && (R(gpucc, 0x1120) & 1u); t++) KeStallExecutionProcessor(1);
        Set(gpucc, 0x1098, 1);                                            /* gpu_cc_cx_gmu_clk */
        for (t = 0; t < 500 && (R(gpucc, 0x1098) & 0x80000000u); t++) KeStallExecutionProcessor(1);
        LOG("gmu clk: rcg cmd %08X->%08X cfg %08X->%08X  cx_gmu %08X->%08X (%lu us)",
            c0, R(gpucc, 0x1120), f0, R(gpucc, 0x1124), b0, R(gpucc, 0x1098), t);
    }
    /* 0x3DA6000 (GPU SMMU "implementation defined 1" page) is NOT readable from HLOS: a read hangs the CPU */
    LOG("GPU CX on: gdscr %08X -> %08X hw_ctrl %08X (%lu0 us); gpu smmu sCR0=%08X IDR0=%08X",
        v, R(gpucc, 0x106C), R(gpucc, 0x1540), t, R(smmu, 0), R(smmu, 0x20));
    {   /* qcdx rejects the display controller version it reads (table entry 0x3a): log what the
           hardware reports. MDSS is running (UEFI framebuffer), so these reads are safe. */
        PUCHAR mdss = Map(0x0AE00000ull, 0x2000);
        if (mdss) { LOG("mdss: HW_VERSION=%08X  mdp HW_VERSION=%08X", R(mdss, 0x0), R(mdss, 0x1000)); MmUnmapIoSpace(mdss, 0x2000); }
    }
#if PIPAGPU_GX_ON
    VoteGfxRail();
    /* GX GDSC (GPU_CC_GX_GDSCR 0x100C, CFG 0x1010, clamp 0x1508 - gpucc-sm8250.c gpu_gx_gdsc).
       Never touches GPU core registers itself. */
    v = R(gpucc, 0x100C);
    W(gpucc, 0x1508, R(gpucc, 0x1508) & ~1u);               /* deassert GMEM clamp (CLAMP_IO) */
    W(gpucc, 0x1508, R(gpucc, 0x1508) | 0x10u); KeStallExecutionProcessor(1);   /* AON_RESET: GMEM reset pulse */
    W(gpucc, 0x1508, R(gpucc, 0x1508) & ~0x10u);
    W(gpucc, 0x100C, v & ~1u);
    for (t = 0; t < 1000 && !(R(gpucc, 0x100C) & 0x80000000u) && !(R(gpucc, 0x1010) & 0x10000u); t++)
        KeStallExecutionProcessor(10);
    if ((R(gpucc, 0x100C) & 0x80000000u) || (R(gpucc, 0x1010) & 0x10000u)) {
        LOG("GX ON: gdscr %08X -> %08X cfg %08X clamp %08X (%lu0 us)", v, R(gpucc, 0x100C), R(gpucc, 0x1010), R(gpucc, 0x1508), t);
    } else {
        W(gpucc, 0x100C, v);                                 /* give up: restore collapse + clamp */
        W(gpucc, 0x1508, R(gpucc, 0x1508) | 1u);
        LOG("GX did not power up: gdscr %08X cfg %08X (%lu0 us) - restored", R(gpucc, 0x100C), R(gpucc, 0x1010), t);
    }
#else
    (VOID)VoteGfxRail;   /* kept for PIPAGPU_GX_ON=1 */
    LOG("GX left collapsed, no MX/GFX vote (PIPAGPU_GX_ON=0): gx_gdscr=%08X", R(gpucc, 0x100C));
#endif
    {   /* Probe ladder (2026-11-26): qcdx's adapter start freezes a core on a register access. Read one register in
           each GPU block, safest first, logging BEFORE each read, so the last line in the KD log names the block
           that does not answer. If boot freezes after a "probe ..." line, delete claude\gpu_power_on.txt. */
        PUCHAR gmu, gpu;
        Set(gcc71, 0x154, 1);                         /* gcc_ddrss_gpu_axi_clk (Linux a650 GMU "axi" clock) */
#if PIPAGPU_GX_ON
        Set(gpucc, 0x1064, 1);                        /* gpu_cc_gx_gmu_clk (GX domain, needs GX GDSC on) */
#endif
        for (t = 0; t < 500 && (R(gpucc, 0x1064) & 0x80000000u); t++) KeStallExecutionProcessor(1);
        LOG("probe: ddrss_gpu_axi[71154]=%08X (%lu us)", R(gcc71, 0x154), t);
        LOG("probe: gx_gmu_clk[1064]=%08X cx_gmu_clk[1098]=%08X gx_gdscr=%08X", R(gpucc, 0x1064), R(gpucc, 0x1098), R(gpucc, 0x100C));
        gmu = Map(0x03D6A000ull, 0x1000);
        if (gmu) { LOG("probe: GMU 0x3D6A000 read..."); LOG("probe: GMU +0=%08X +4=%08X", R(gmu, 0), R(gmu, 4)); MmUnmapIoSpace(gmu, 0x1000); }
        gpu = PIPAGPU_GX_ON ? Map(0x03D00000ull, 0x1000) : NULL;   /* GX off: GPU core regs would hang */
        if (gpu) { LOG("probe: GPU core 0x3D00000 read..."); LOG("probe: GPU +0=%08X +4=%08X", R(gpu, 0), R(gpu, 4)); MmUnmapIoSpace(gpu, 0x1000); }
        {   /* a650 FAL10 vote veto (Linux a6xx_gmu_fw_start writes 1 to both GPU_GMU_CX_GMU_CX_FAL_INTF and
               ..._FALNEXT_INTF for the a650 family). qcdx (8cx build) writes only one of them. */
            PUCHAR fal = Map(0x03D7E000ull, 0x1000);
            if (fal) { W(fal, 0x3C0, 1); W(fal, 0x3C4, 1); LOG("probe: FAL_INTF=%08X FALNEXT_INTF=%08X", R(fal, 0x3C0), R(fal, 0x3C4)); MmUnmapIoSpace(fal, 0x1000); }
        }
        {   /* GMU_GENERAL_7 (0x1f9cc -> 0x3D7E730) = 1: TCM retention, written by Linux a6xx_gmu_fw_start for
               a6xx (non-a7xx) before a6xx_rpmh_start. qcdx's model-0x71 path writes the a7xx CX_MISC variant instead. */
            PUCHAR g = Map(0x03D7E000ull, 0x1000);
            if (g) { W(g, 0x730, 1); LOG("probe: GMU_GENERAL_7=%08X", R(g, 0x730)); MmUnmapIoSpace(g, 0x1000); }
        }
        /* (2026-11-28) Reading the GPU PDC TCS area past 0xB295514 raised an external abort (WHEA 0x124):
           that part of the PDC is access-protected (AOP-owned), consistent with Linux 'pdc_in_aop' on a650. */
        LOG("probe: done");
    }
    {   HANDLE th;
        if (NT_SUCCESS(PsCreateSystemThread(&th, THREAD_ALL_ACCESS, NULL, NULL, NULL, ZapProbeThread, NULL))) ZwClose(th);
        else LOG("zap: thread create failed");
    }
    MmUnmapIoSpace(gcc71, 0x1000); MmUnmapIoSpace(gcc52, 0x1000); MmUnmapIoSpace(gpucc, 0x9000); MmUnmapIoSpace(smmu, 0x1000);
    return STATUS_SUCCESS;
}
