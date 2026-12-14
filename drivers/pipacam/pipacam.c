/*
 * pipacam.c - Stage 1 camera bring-up & hardware probe for Xiaomi Pad 6 (pipa, SM8250).
 *
 * Non-PnP KMDF probe driver (safe alongside qcpep):
 *   1. Read-only SPMI PMIC regulator state probe (PM8150 SID 1 & PM8150L/C SID 5 LDOs/BOB).
 *   2. GCC camera branches + CAMCC titan_top_gdsc (POLL_CFG_GDSCR 0xC144 -> 0xC148) +
 *      CAMCC clocks at BI_TCXO 19.2 MHz (camnoc_axi, slow_ahb, cci_1, mclk3).
 *   3. Front camera (SK Hynix hi846 @ cci1 bus 1, addr 0x20) power-on + CCI polled probe
 *      reading chip ID regs 0x0F16 (expect 0x46) and 0x0F17 (expect 0x08).
 *   4. Writes diagnostics to \SystemRoot\Temp\pipa-cam.log and DbgPrintEx, then powers sensor down.
 */
#include "pipacam_common.h"
#include <stdarg.h>

/* ---------------- Logging ---------------- */
#define LOG_BUF_CAP 65536
static CHAR g_logBuf[LOG_BUF_CAP];
static ULONG g_logLen = 0;
static FAST_MUTEX g_logLock;
static volatile LONG g_stopRequested = 0;
static HANDLE g_workerThreadHandle = NULL;
static WDFDEVICE g_controlDevice;
static WDFFILEOBJECT g_streamOwner;   /* the handle that started the stream */

VOID LogFlush(VOID)
{
    UNICODE_STRING path;
    OBJECT_ATTRIBUTES oa;
    IO_STATUS_BLOCK io;
    HANDLE h = NULL;
    PCHAR snap = NULL;
    ULONG snapLen = 0;
    NTSTATUS st;

    if (KeGetCurrentIrql() != PASSIVE_LEVEL) {
        return;
    }

    ExAcquireFastMutex(&g_logLock);
    snapLen = g_logLen;
    if (snapLen > 0) {
        snap = (PCHAR)ExAllocatePool2(POOL_FLAG_PAGED, snapLen, 'gLmC');
        if (snap) {
            RtlCopyMemory(snap, g_logBuf, snapLen);
        }
    }
    ExReleaseFastMutex(&g_logLock);

    if (!snap || snapLen == 0) {
        if (snap) ExFreePoolWithTag(snap, 'gLmC');
        return;
    }

    RtlInitUnicodeString(&path, L"\\SystemRoot\\Temp\\pipa-cam.log");
    InitializeObjectAttributes(&oa, &path, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    st = ZwCreateFile(&h,
                      GENERIC_WRITE | SYNCHRONIZE,
                      &oa,
                      &io,
                      NULL,
                      FILE_ATTRIBUTE_NORMAL,
                      FILE_SHARE_READ | FILE_SHARE_WRITE,
                      FILE_OVERWRITE_IF,
                      FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE,
                      NULL,
                      0);
    if (NT_SUCCESS(st)) {
        ZwWriteFile(h, NULL, NULL, NULL, &io, snap, snapLen, NULL, NULL);
        ZwClose(h);
    }
    ExFreePoolWithTag(snap, 'gLmC');
}

VOID LogLine(PCSTR fmt, ...)
{
    CHAR line[512];
    LARGE_INTEGER sysTime, locTime;
    TIME_FIELDS tf;
    SIZE_T hdrLen = 0, bodyLen = 0;
    va_list ap;

    KeQuerySystemTimePrecise(&sysTime);
    ExSystemTimeToLocalTime(&sysTime, &locTime);
    RtlTimeToTimeFields(&locTime, &tf);

    RtlStringCbPrintfA(line, sizeof(line), "[%02d:%02d:%02d.%03d] ",
                       tf.Hour, tf.Minute, tf.Second, tf.Milliseconds);
    RtlStringCbLengthA(line, sizeof(line), &hdrLen);

    va_start(ap, fmt);
    RtlStringCbVPrintfA(line + hdrLen, sizeof(line) - hdrLen - 2, fmt, ap);
    va_end(ap);

    RtlStringCbLengthA(line, sizeof(line) - 2, &bodyLen);
    line[bodyLen++] = '\r';
    line[bodyLen++] = '\n';
    line[bodyLen] = '\0';

    DbgPrintEx(DPFLTR_IHVDRIVER_ID, DPFLTR_ERROR_LEVEL, "pipacam: %s", line);

    if (KeGetCurrentIrql() <= APC_LEVEL) {
        ExAcquireFastMutex(&g_logLock);
        if (g_logLen + bodyLen < LOG_BUF_CAP) {
            RtlCopyMemory(g_logBuf + g_logLen, line, bodyLen);
            g_logLen += (ULONG)bodyLen;
        }
        ExReleaseFastMutex(&g_logLock);
    }
}

/* ---------------- MMIO & Sleep Helpers ---------------- */
PUCHAR MapPhys(ULONGLONG pa, SIZE_T len)
{
    PHYSICAL_ADDRESS a;
    a.QuadPart = (LONGLONG)pa;
    return (PUCHAR)MmMapIoSpaceEx(a, len, PAGE_READWRITE | PAGE_NOCACHE);
}

VOID UnmapPhys(PUCHAR p, SIZE_T len)
{
    if (p) {
        MmUnmapIoSpace(p, len);
    }
}

ULONG R32(PUCHAR base, ULONG off)
{
    return READ_REGISTER_ULONG((volatile ULONG *)(base + off));
}

VOID W32(PUCHAR base, ULONG off, ULONG val)
{
    WRITE_REGISTER_ULONG((volatile ULONG *)(base + off), val);
    KeMemoryBarrier();
}

VOID MsSleep(ULONG ms)
{
    LARGE_INTEGER dt;
    dt.QuadPart = -10000LL * (LONGLONG)ms;
    KeDelayExecutionThread(KernelMode, FALSE, &dt);
}

/* ---------------- TLMM (SM8250 3-tile map) ---------------- */
#define TLMM_BASE     0x0F100000ull
#define TLMM_TILE_MAP "SSSSNNNNNNNNNNNNNNNNNNNNSSSSNNNNSSSSSSSSSSSSSSSSSSSSSSSSSSSSSSSSSSNNNSSSSSSSSNNNNNNNNSSSSSSSNNNNNNNNNNNNNNNNNNNNNNNNNNNNNNNNNSSSSSSSSWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWW"
#define TLMM_MAX_PIN  180u

static ULONGLONG TlmmPinPa(ULONG pin)
{
    CHAR t;
    ULONGLONG tileOff = 0;
    if (pin >= TLMM_MAX_PIN) return 0;
    t = TLMM_TILE_MAP[pin];
    if (t == 'S') tileOff = 0x400000ull;
    else if (t == 'N') tileOff = 0x800000ull;
    else tileOff = 0ull;
    return TLMM_BASE + tileOff + 0x1000ull * pin;
}

VOID TlmmDump(PCSTR tag, ULONG pin)
{
    ULONGLONG pa = TlmmPinPa(pin);
    PUCHAR p = pa ? MapPhys(pa, 0x1000) : NULL;
    if (!p) {
        LogLine("tlmm: %s gpio%lu map failed", tag, pin);
        return;
    }
    LogLine("tlmm: %-14s gpio%3lu @%08llX ctl=%08X io=%08X",
            tag, pin, pa, R32(p, 0), R32(p, 4));
    UnmapPhys(p, 0x1000);
}

VOID TlmmSave(ULONG pin, ULONG *ctl, ULONG *io)
{
    ULONGLONG pa = TlmmPinPa(pin);
    PUCHAR p = pa ? MapPhys(pa, 0x1000) : NULL;
    if (p) {
        *ctl = R32(p, 0);
        *io  = R32(p, 4);
        UnmapPhys(p, 0x1000);
    }
}

VOID TlmmRestore(ULONG pin, ULONG ctl, ULONG io)
{
    ULONGLONG pa = TlmmPinPa(pin);
    PUCHAR p = pa ? MapPhys(pa, 0x1000) : NULL;
    if (p) {
        W32(p, 4, io);
        W32(p, 0, ctl);
        UnmapPhys(p, 0x1000);
    }
}

VOID TlmmSetFunc(ULONG pin, ULONG func, ULONG pull, ULONG drv)
{
    ULONGLONG pa = TlmmPinPa(pin);
    PUCHAR p = pa ? MapPhys(pa, 0x1000) : NULL;
    if (p) {
        W32(p, 0, (pull & 3u) | ((func & 0xFu) << 2) | ((drv & 7u) << 6));
        UnmapPhys(p, 0x1000);
    }
}

VOID TlmmSetGpioOut(ULONG pin, ULONG val, ULONG pull, ULONG drv)
{
    ULONGLONG pa = TlmmPinPa(pin);
    PUCHAR p = pa ? MapPhys(pa, 0x1000) : NULL;
    if (p) {
        W32(p, 4, val ? 2u : 0u);
        W32(p, 0, (pull & 3u) | (0u << 2) | ((drv & 7u) << 6) | (1u << 9));
        UnmapPhys(p, 0x1000);
    }
}

/* ---------------- SPMI Observer Read-Only Probe ---------------- */
#define SPMI_CORE_PA  0x0C440000ull
#define SPMI_CORE_SZ  0x1100
#define SPMI_CNFG_PA  0x0C40A000ull
#define SPMI_CNFG_SZ  0x2000
#define SPMI_OBS_PA   0x0E600000ull
#define SPMI_OBS_SZ   0x10000

static NTSTATUS SpmiObsRead(PUCHAR core, PUCHAR obs, UCHAR sid, USHORT addr, UCHAR *buf, ULONG len, LONG *outApid)
{
    USHORT ppid = (USHORT)(((USHORT)sid << 8) | (addr >> 8));
    LONG apid = -1;
    ULONG n, off, st = 0, d, i, t;

    if (outApid) *outApid = -1;
    if (len < 1 || len > 4) return STATUS_INVALID_PARAMETER;
    for (n = 0; 0x900 + 4 * n < SPMI_CORE_SZ; n++) {
        ULONG v = R32(core, 0x900 + 4 * n);
        if (v && ((v >> 8) & 0xFFFu) == ppid) {
            apid = (LONG)n;
            break;
        }
    }
    if (apid < 0) return STATUS_NOT_FOUND;
    if (outApid) *outApid = apid;

    off = 0x80u * (ULONG)apid;
    W32(obs, off + 0x00, (15u << 27) | ((addr & 0xFFu) << 4) | (len - 1u));
    for (t = 0; t < 1000; t++) {
        st = R32(obs, off + 0x08);
        if (st) break;
        KeStallExecutionProcessor(1);
    }
    if (!(st & 1u) || (st & 0xEu)) return STATUS_IO_DEVICE_ERROR;
    d = R32(obs, off + 0x18);
    for (i = 0; i < len; i++) {
        buf[i] = (UCHAR)(d >> (8 * i));
    }
    return STATUS_SUCCESS;
}

VOID ProbeCameraPowerRails(VOID)
{
    static const struct {
        UCHAR sid;
        USHORT periph;
        PCSTR name;
    } rails[] = {
        { 1, 0x4400, "PM8150 L5A (csiphy 0.88V)" },
        { 1, 0x4800, "PM8150 L9A (csiphy_pll 1.2V)" },
        { 5, 0x1D00, "PM8150L S4C" },
        { 5, 0x2000, "PM8150L S8C (L2C/L3C parent)" },
        { 5, 0x4000, "PM8150L L1C (vddio 1.8V)" },
        { 5, 0x4100, "PM8150L L2C (front vddd 1.2V)" },
        { 5, 0x4200, "PM8150L L3C (rear vddd 1.2V)" },
        { 5, 0xA000, "PM8150L BOB (vana parent)" },
        { 1, 0x1A00, "PM8150 S4A (L1C parent 1.8V)" },
    };
    PUCHAR core = MapPhys(SPMI_CORE_PA, SPMI_CORE_SZ);
    PUCHAR cnfg = MapPhys(SPMI_CNFG_PA, SPMI_CNFG_SZ);
    PUCHAR obs  = MapPhys(SPMI_OBS_PA, SPMI_OBS_SZ);
    ULONG i, sid1Cnt = 0, sid5Cnt = 0;

    if (!core || !obs) {
        LogLine("spmi: map failed core=%p obs=%p", core, obs);
        UnmapPhys(core, SPMI_CORE_SZ);
        UnmapPhys(cnfg, SPMI_CNFG_SZ);
        UnmapPhys(obs, SPMI_OBS_SZ);
        return;
    }

    LogLine("spmi: arb_ver=%08X cnfg=%p (read-only observer)", R32(core, 0), cnfg);

    for (i = 0; i < RTL_NUMBER_OF(rails); i++) {
        UCHAR bType[2] = { 0 }, bVset[2] = { 0 }, bEn = 0, bMode = 0;
        LONG apid = -1;
        NTSTATUS st1 = SpmiObsRead(core, obs, rails[i].sid, (USHORT)(rails[i].periph + 0x04), bType, 2, &apid);
        ULONG ee = (cnfg && apid >= 0 && (0x700 + 4 * (ULONG)apid < SPMI_CNFG_SZ))
                     ? (R32(cnfg, 0x700 + 4 * (ULONG)apid) & 7u)
                     : 0xFFu;
        if (!NT_SUCCESS(st1)) {
            LogLine("spmi: %-28s sid%u %04X apid=%ld ee=%lu -> st=%08X",
                    rails[i].name, rails[i].sid, rails[i].periph, apid, ee, st1);
            continue;
        }
        (void)SpmiObsRead(core, obs, rails[i].sid, (USHORT)(rails[i].periph + 0x40), bVset, 2, NULL);
        (void)SpmiObsRead(core, obs, rails[i].sid, (USHORT)(rails[i].periph + 0x45), &bMode, 1, NULL);
        (void)SpmiObsRead(core, obs, rails[i].sid, (USHORT)(rails[i].periph + 0x46), &bEn, 1, NULL);
        {
            ULONG mv = (ULONG)bVset[0] | ((ULONG)bVset[1] << 8);
            LogLine("spmi: %-28s apid=%3ld ee=%lu type=%02X:%02X en=%02X(%s) mode=%02X vset=%lumV",
                    rails[i].name, apid, ee, bType[0], bType[1], bEn, (bEn & 0x80) ? "ON" : "off", bMode, mv);
        }
    }

    /* Quick count of LDO/SMPS APIDs visible on SID 1 and SID 5 */
    for (i = 0; 0x900 + 4 * i < SPMI_CORE_SZ; i++) {
        ULONG v = R32(core, 0x900 + 4 * i);
        ULONG ppid = (v >> 8) & 0xFFFu;
        if (!v) continue;
        if ((ppid >> 8) == 1) sid1Cnt++;
        if ((ppid >> 8) == 5) sid5Cnt++;
    }
    LogLine("spmi: apid count sid1=%lu sid5=%lu", sid1Cnt, sid5Cnt);

    UnmapPhys(obs, SPMI_OBS_SZ);
    UnmapPhys(cnfg, SPMI_CNFG_SZ);
    UnmapPhys(core, SPMI_CORE_SZ);
}

/* ---------------- QualcommPEP Rail Vote IOCTL ---------------- */
#define IOCTL_PEP_PIPA_RAIL_VOTE CTL_CODE(FILE_DEVICE_UNKNOWN, 0x8FE, METHOD_BUFFERED, FILE_ANY_ACCESS)

typedef struct _PEP_PIPA_RAIL_VOTE_REQ {
    CHAR  PppName[48];
    ULONG Enable;
    ULONG Microvolts;
    ULONG Mode;
    ULONG Reserved;
} PEP_PIPA_RAIL_VOTE_REQ;

typedef struct _PEP_PIPA_RAIL_VOTE_RESP {
    NTSTATUS  Status;
    ULONG     Reserved;
    ULONGLONG Effective;
} PEP_PIPA_RAIL_VOTE_RESP;

NTSTATUS PepVoteCameraRail(PCSTR pppName, BOOLEAN enable, ULONG microvolts, ULONG mode)
{
    UNICODE_STRING devName;
    OBJECT_ATTRIBUTES oa;
    IO_STATUS_BLOCK iosb;
    HANDLE hPep = NULL;
    PEP_PIPA_RAIL_VOTE_REQ req;
    PEP_PIPA_RAIL_VOTE_RESP resp;
    NTSTATUS st;

    RtlInitUnicodeString(&devName, L"\\DosDevices\\QCOM_PEPDriver");
    InitializeObjectAttributes(&oa, &devName, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    st = ZwCreateFile(&hPep, GENERIC_READ | GENERIC_WRITE, &oa, &iosb, NULL,
                      FILE_ATTRIBUTE_NORMAL, FILE_SHARE_READ | FILE_SHARE_WRITE,
                      FILE_OPEN, FILE_SYNCHRONOUS_IO_NONALERT, NULL, 0);
    if (!NT_SUCCESS(st)) {
        LogLine("pep: open QCOM_PEPDriver failed st=%08X", st);
        return st;
    }

    RtlZeroMemory(&req, sizeof(req));
    RtlZeroMemory(&resp, sizeof(resp));
    RtlStringCchCopyA(req.PppName, RTL_NUMBER_OF(req.PppName), pppName);
    req.Enable = enable ? 1u : 0u;
    req.Microvolts = microvolts;
    req.Mode = mode;

    st = ZwDeviceIoControlFile(hPep, NULL, NULL, NULL, &iosb, IOCTL_PEP_PIPA_RAIL_VOTE,
                               &req, sizeof(req), &resp, sizeof(resp));
    LogLine("pep: vote %-24s en=%lu uv=%lu mode=%lu -> st=%08X rsp_st=%08X eff=%016llX",
            pppName, req.Enable, microvolts, mode, st, resp.Status, resp.Effective);

    ZwClose(hPep);
    return st;
}

/* ---------------- GCC & CAMCC Clocks ---------------- */
#define GCC_CAM_BCR       0x000
#define GCC_CAM_AHB       0x008
#define GCC_QMIP_NRT_AHB  0x018
#define GCC_QMIP_RT_AHB   0x01C
#define GCC_CAM_HF_AXI    0x02C
#define GCC_CAM_SF_AXI    0x030
#define GCC_CAM_XO        0x040

#define CAMCC_MCLK3_RCGR     0x5054
#define CAMCC_MCLK3_CBCR     0x506C
#define CAMCC_SLOW_AHB_RCGR  0x7058
#define CAMCC_CCI1_RCGR      0xC0D8
#define CAMCC_CCI1_CBCR      0xC0F0
#define CAMCC_CPAS_AHB_CBCR  0xC0F4
#define CAMCC_CAMNOC_RCGR    0xC0F8
#define CAMCC_CAMNOC_CBCR    0xC114
#define CAMCC_CAMNOC_XO_CBCR 0xC11C
#define CAMCC_TITAN_GDSCR    0xC144
#define CAMCC_TITAN_CFG_GDSC 0xC148
#define CAMCC_CORE_AHB_CBCR  0xC150
#define CAMCC_XO_RCGR        0xC154

BOOLEAN PollZeroMask(PUCHAR base, ULONG off, ULONG mask, ULONG maxUs, ULONG *lastVal)
{
    ULONG i, v = 0;
    for (i = 0; i <= maxUs; i += 10) {
        v = R32(base, off);
        if ((v & mask) == 0) {
            if (lastVal) *lastVal = v;
            return TRUE;
        }
        KeStallExecutionProcessor(10);
    }
    if (lastVal) *lastVal = v;
    return FALSE;
}

BOOLEAN PollSetMask(PUCHAR base, ULONG off, ULONG mask, ULONG maxUs, ULONG *lastVal)
{
    ULONG i, v = 0;
    for (i = 0; i <= maxUs; i += 10) {
        v = R32(base, off);
        if ((v & mask) == mask) {
            if (lastVal) *lastVal = v;
            return TRUE;
        }
        KeStallExecutionProcessor(10);
    }
    if (lastVal) *lastVal = v;
    return FALSE;
}

BOOLEAN EnableBranch(PUCHAR base, PCSTR name, ULONG off, ULONG timeoutUs)
{
    ULONG before = R32(base, off), after = 0;
    BOOLEAN ok;
    W32(base, off, before | 1u);
    ok = PollZeroMask(base, off, 0x80000000u, timeoutUs, &after);
    LogLine("clk: %-22s @+%04X %08X -> %08X (%s)", name, off, before, after, ok ? "ON" : "TIMEOUT");
    return ok;
}

BOOLEAN ConfigRcgRaw(PUCHAR camcc, PCSTR name, ULONG rcgrOff, ULONG cfgVal, BOOLEAN hasMnd)
{
    ULONG cmdBefore = R32(camcc, rcgrOff + 0x00);
    ULONG cfgBefore = R32(camcc, rcgrOff + 0x04);
    ULONG cmdAfter = 0;
    BOOLEAN ok;

    W32(camcc, rcgrOff + 0x04, cfgVal);
    if (hasMnd) {
        W32(camcc, rcgrOff + 0x08, 0u); /* M */
        W32(camcc, rcgrOff + 0x0C, 0u); /* N */
        W32(camcc, rcgrOff + 0x10, 0u); /* D */
    }
    W32(camcc, rcgrOff + 0x00, cmdBefore | 0x3u); /* ROOT_EN | UPDATE */
    ok = PollZeroMask(camcc, rcgrOff + 0x00, 1u, 5000, &cmdAfter);
    LogLine("rcg: %-22s @+%04X cmd %08X->%08X cfg %08X->%08X (%s)",
            name, rcgrOff, cmdBefore, cmdAfter, cfgBefore, R32(camcc, rcgrOff + 0x04), ok ? "OK" : "UPD_TIMEOUT");
    return ok;
}

static BOOLEAN ConfigRcgXo(PUCHAR camcc, PCSTR name, ULONG rcgrOff, BOOLEAN hasMnd)
{
    return ConfigRcgRaw(camcc, name, rcgrOff, 0u, hasMnd);
}

BOOLEAN EnableCameraClocksAndPower(PUCHAR gcc, PUCHAR camcc)
{
    ULONG gdscBefore, cfgBefore, gdscAfter = 0, cfgAfter = 0;
    BOOLEAN ok = TRUE, cpasOk, cci1Ok;

    LogLine("gcc: pre bcr=%08X ahb=%08X nrt=%08X rt=%08X hf=%08X sf=%08X xo=%08X",
            R32(gcc, GCC_CAM_BCR), R32(gcc, GCC_CAM_AHB), R32(gcc, GCC_QMIP_NRT_AHB),
            R32(gcc, GCC_QMIP_RT_AHB), R32(gcc, GCC_CAM_HF_AXI), R32(gcc, GCC_CAM_SF_AXI), R32(gcc, GCC_CAM_XO));

    ok &= EnableBranch(gcc, "gcc_camera_xo",       GCC_CAM_XO,       20000);
    ok &= EnableBranch(gcc, "gcc_camera_ahb",      GCC_CAM_AHB,      20000);
    (void)EnableBranch(gcc, "gcc_qmip_cam_nrt",    GCC_QMIP_NRT_AHB,  2000);
    (void)EnableBranch(gcc, "gcc_qmip_cam_rt",     GCC_QMIP_RT_AHB,   2000);
    (void)EnableBranch(gcc, "gcc_camera_hf_axi",   GCC_CAM_HF_AXI,    2000);
    (void)EnableBranch(gcc, "gcc_camera_sf_axi",   GCC_CAM_SF_AXI,    2000);

    gdscBefore = R32(camcc, CAMCC_TITAN_GDSCR);
    cfgBefore  = R32(camcc, CAMCC_TITAN_CFG_GDSC);
    LogLine("gdsc: titan_top pre gdscr=%08X cfg_gdscr=%08X", gdscBefore, cfgBefore);

    /* Uncollapse titan_top_gdsc (POLL_CFG_GDSCR -> poll 0xC148 bit 16 GDSC_POWER_UP_COMPLETE) */
    W32(camcc, CAMCC_TITAN_GDSCR, gdscBefore & ~1u);
    KeStallExecutionProcessor(5);
    if (!PollSetMask(camcc, CAMCC_TITAN_CFG_GDSC, 0x00010000u, 50000, &cfgAfter)) {
        gdscAfter = R32(camcc, CAMCC_TITAN_GDSCR);
        LogLine("gdsc: titan_top TIMEOUT! gdscr=%08X cfg=%08X (mmcx rail likely off!)", gdscAfter, cfgAfter);
        return FALSE;
    }
    gdscAfter = R32(camcc, CAMCC_TITAN_GDSCR);
    LogLine("gdsc: titan_top ON gdscr=%08X cfg_gdscr=%08X", gdscAfter, cfgAfter);

    /* Configure XO / AHB / NOC / CCI1 / MCLK3 at 19.2 MHz BI_TCXO */
    ConfigRcgXo(camcc, "cam_cc_xo_src",        CAMCC_XO_RCGR,       FALSE);
    ConfigRcgXo(camcc, "cam_cc_slow_ahb_src",  CAMCC_SLOW_AHB_RCGR, TRUE);
    ConfigRcgXo(camcc, "cam_cc_camnoc_src",    CAMCC_CAMNOC_RCGR,   FALSE);
    ConfigRcgXo(camcc, "cam_cc_cci_1_src",     CAMCC_CCI1_RCGR,     TRUE);
    ConfigRcgXo(camcc, "cam_cc_mclk3_src",     CAMCC_MCLK3_RCGR,    TRUE);

    (void)EnableBranch(camcc, "cam_cc_core_ahb",      CAMCC_CORE_AHB_CBCR,  20000);
    cpasOk = EnableBranch(camcc, "cam_cc_cpas_ahb",   CAMCC_CPAS_AHB_CBCR,  20000);
    (void)EnableBranch(camcc, "cam_cc_camnoc_axi",    CAMCC_CAMNOC_CBCR,    20000);
    (void)EnableBranch(camcc, "cam_cc_camnoc_dcd_xo", CAMCC_CAMNOC_XO_CBCR, 20000);
    cci1Ok = EnableBranch(camcc, "cam_cc_cci_1",      CAMCC_CCI1_CBCR,      20000);
    (void)EnableBranch(camcc, "cam_cc_mclk3",         CAMCC_MCLK3_CBCR,     20000);

    LogLine("gcc: post nrt=%08X rt=%08X hf=%08X sf=%08X",
            R32(gcc, GCC_QMIP_NRT_AHB), R32(gcc, GCC_QMIP_RT_AHB),
            R32(gcc, GCC_CAM_HF_AXI), R32(gcc, GCC_CAM_SF_AXI));

    return (BOOLEAN)(ok && cpasOk && cci1Ok);
}

/* ---------------- Qualcomm CCI1 Polled I2C ---------------- */
#define CCI_HW_VERSION              0x000
#define CCI_RESET_CMD               0x004
#define CCI_RESET_CMD_MASK          0x0F73F3F7u
#define CCI_QUEUE_START             0x008
#define CCI_HALT_REQ                0x034
#define CCI_I2C_Mm_SCL_CTL(m)       (0x100 + 0x100 * (m))
#define CCI_I2C_Mm_SDA_CTL_0(m)     (0x104 + 0x100 * (m))
#define CCI_I2C_Mm_SDA_CTL_1(m)     (0x108 + 0x100 * (m))
#define CCI_I2C_Mm_SDA_CTL_2(m)     (0x10C + 0x100 * (m))
#define CCI_I2C_Mm_MISC_CTL(m)      (0x110 + 0x100 * (m))
#define CCI_I2C_Mm_READ_DATA(m)     (0x118 + 0x100 * (m))
#define CCI_I2C_Mm_READ_BUF_LVL(m)  (0x11C + 0x100 * (m))
#define CCI_I2C_Mm_Qn_EXEC_CNT(m,q) (0x300 + 0x200 * (m) + 0x100 * (q))
#define CCI_I2C_Mm_Qn_CUR_CNT(m,q)  (0x304 + 0x200 * (m) + 0x100 * (q))
#define CCI_I2C_Mm_Qn_REPORT(m,q)   (0x30C + 0x200 * (m) + 0x100 * (q))
#define CCI_I2C_Mm_Qn_LOAD(m,q)     (0x310 + 0x200 * (m) + 0x100 * (q))
#define CCI_IRQ_GLOBAL_CLEAR_CMD    0xC00
#define CCI_IRQ_MASK_0              0xC04
#define CCI_IRQ_CLEAR_0             0xC08
#define CCI_IRQ_STATUS_0            0xC0C

#define CCI_IRQ_RST_DONE_ACK        (1u << 24)
#define CCI_IRQ_M1_RD_DONE          (1u << 12)
#define CCI_IRQ_M1_Q0_REPORT        (1u << 16)
#define CCI_IRQ_M1_Q1_REPORT        (1u << 20)
#define CCI_IRQ_M1_NACK             ((1u << 29) | (1u << 30))
#define CCI_IRQ_M1_ERR              0x60EE6000u

#define CCI_SET_PARAM               1u
#define CCI_REPORT                  8u
#define CCI_WRITE                   9u
#define CCI_READ                    10u
#define CCI_REPORT_IRQ_EN           (1u << 8)

static VOID CciClearIrq(PUCHAR cci, ULONG mask)
{
    W32(cci, CCI_IRQ_CLEAR_0, mask);
    W32(cci, CCI_IRQ_GLOBAL_CLEAR_CMD, 1u);
}

BOOLEAN CciResetAndInit(PUCHAR cci, ULONG master, BOOLEAN fastMode)
{
    ULONG ver = R32(cci, CCI_HW_VERSION);
    ULONG st = 0, t;

    LogLine("cci1: hw_version=%08X pre_irq_st=%08X pre_mask=%08X",
            ver, R32(cci, CCI_IRQ_STATUS_0), R32(cci, CCI_IRQ_MASK_0));

    /* Enable CCI internal status bits; SPI line is unconnected in GIC so CPU is not interrupted */
    W32(cci, CCI_IRQ_MASK_0, 0x7FFF7FF7u);
    CciClearIrq(cci, 0xFFFFFFFFu);

    W32(cci, CCI_RESET_CMD, CCI_RESET_CMD_MASK);
    for (t = 0; t < 50000; t += 10) {
        st = R32(cci, CCI_IRQ_STATUS_0);
        if (st & CCI_IRQ_RST_DONE_ACK) break;
        KeStallExecutionProcessor(10);
    }
    CciClearIrq(cci, st);
    if (!(st & CCI_IRQ_RST_DONE_ACK)) {
        LogLine("cci1: reset timeout (irq_st=%08X)", st);
        return FALSE;
    }

    W32(cci, CCI_IRQ_MASK_0, 0x7FFF7FF7u);

    /* Timings from Linux drivers/i2c/busses/i2c-qcom-cci.c @ 19.2 MHz */
    if (!fastMode) {
        /* 100 kHz standard mode */
        W32(cci, CCI_I2C_Mm_SCL_CTL(master),   (78u << 16) | 114u);
        W32(cci, CCI_I2C_Mm_SDA_CTL_0(master), (28u << 16) | 28u);
        W32(cci, CCI_I2C_Mm_SDA_CTL_1(master), (10u << 16) | 77u);
        W32(cci, CCI_I2C_Mm_SDA_CTL_2(master), 118u);
        W32(cci, CCI_I2C_Mm_MISC_CTL(master),  (1u << 8) | (6u << 4) | 1u);
    } else {
        /* 400 kHz fast mode */
        W32(cci, CCI_I2C_Mm_SCL_CTL(master),   (20u << 16) | 28u);
        W32(cci, CCI_I2C_Mm_SDA_CTL_0(master), (21u << 16) | 21u);
        W32(cci, CCI_I2C_Mm_SDA_CTL_1(master), (13u << 16) | 18u);
        W32(cci, CCI_I2C_Mm_SDA_CTL_2(master), 32u);
        W32(cci, CCI_I2C_Mm_MISC_CTL(master),  (1u << 8) | (6u << 4) | 3u);
    }
    LogLine("cci1: m%lu init OK (%s), scl=%08X", master, fastMode ? "400k" : "100k", R32(cci, CCI_I2C_Mm_SCL_CTL(master)));
    return TRUE;
}

static NTSTATUS CciWaitQueue(PUCHAR cci, ULONG master, ULONG queue, ULONG doneBits, ULONG *outIrq)
{
    ULONG cnt = R32(cci, CCI_I2C_Mm_Qn_CUR_CNT(master, queue));
    ULONG t, st = 0;

    W32(cci, CCI_I2C_Mm_Qn_EXEC_CNT(master, queue), cnt);
    W32(cci, CCI_QUEUE_START, 1u << (master * 2u + queue));

    for (t = 0; t < 50000; t += 10) {
        st = R32(cci, CCI_IRQ_STATUS_0);
        if (st & (doneBits | CCI_IRQ_M1_ERR)) break;
        KeStallExecutionProcessor(10);
    }
    if (outIrq) *outIrq = st;
    if (st) CciClearIrq(cci, st);

    if (st & CCI_IRQ_M1_ERR) {
        W32(cci, CCI_HALT_REQ, (master == 1) ? 2u : 1u);
        MsSleep(2);
        CciClearIrq(cci, 0xFFFFFFFFu);
        return (st & CCI_IRQ_M1_NACK) ? STATUS_NO_SUCH_DEVICE : STATUS_IO_DEVICE_ERROR;
    }
    if (!(st & doneBits)) {
        return STATUS_IO_TIMEOUT;
    }
    return STATUS_SUCCESS;
}

NTSTATUS CciReadReg16(PUCHAR cci, ULONG master, UCHAR addr7, USHORT reg16, UCHAR *valOut, ULONG *irqLog)
{
    NTSTATUS st;
    ULONG w, lvl, data, irq = 0;

    CciClearIrq(cci, 0xFFFFFFFFu);

    /* Phase 1: Write 2-byte big-endian register address on Queue 0 */
    if (R32(cci, CCI_I2C_Mm_Qn_CUR_CNT(master, 0)) != 0) {
        W32(cci, CCI_I2C_Mm_Qn_LOAD(master, 0), CCI_REPORT | CCI_REPORT_IRQ_EN);
        (void)CciWaitQueue(cci, master, 0, CCI_IRQ_M1_Q0_REPORT, &irq);
    }
    W32(cci, CCI_I2C_Mm_Qn_LOAD(master, 0), CCI_SET_PARAM | ((ULONG)(addr7 & 0x7Fu) << 4));
    w = (CCI_WRITE | (2u << 4)) | (((ULONG)(reg16 >> 8) & 0xFFu) << 8) | (((ULONG)(reg16 & 0xFFu)) << 16);
    W32(cci, CCI_I2C_Mm_Qn_LOAD(master, 0), w);
    W32(cci, CCI_I2C_Mm_Qn_LOAD(master, 0), CCI_REPORT | CCI_REPORT_IRQ_EN);

    st = CciWaitQueue(cci, master, 0, CCI_IRQ_M1_Q0_REPORT, &irq);
    if (irqLog) *irqLog = irq;
    if (!NT_SUCCESS(st)) return st;

    /* Phase 2: Read 1 byte on Queue 1 */
    if (R32(cci, CCI_I2C_Mm_Qn_CUR_CNT(master, 1)) != 0) {
        W32(cci, CCI_I2C_Mm_Qn_LOAD(master, 1), CCI_REPORT | CCI_REPORT_IRQ_EN);
        (void)CciWaitQueue(cci, master, 1, CCI_IRQ_M1_Q1_REPORT, &irq);
    }
    W32(cci, CCI_I2C_Mm_Qn_LOAD(master, 1), CCI_SET_PARAM | ((ULONG)(addr7 & 0x7Fu) << 4));
    W32(cci, CCI_I2C_Mm_Qn_LOAD(master, 1), CCI_READ | (1u << 4));

    st = CciWaitQueue(cci, master, 1, CCI_IRQ_M1_RD_DONE | CCI_IRQ_M1_Q1_REPORT, &irq);
    if (irqLog) *irqLog = irq;
    if (!NT_SUCCESS(st)) return st;

    lvl = R32(cci, CCI_I2C_Mm_READ_BUF_LVL(master));
    if (lvl == 0) return STATUS_DATA_ERROR;
    data = R32(cci, CCI_I2C_Mm_READ_DATA(master));
    while (lvl > 1) { (void)R32(cci, CCI_I2C_Mm_READ_DATA(master)); lvl--; }

    /* Byte 0 [7:0] is dummy first byte in Qualcomm CCI READ_DATA FIFO; actual byte is [15:8] */
    *valOut = (UCHAR)((data >> 8) & 0xFFu);
    return STATUS_SUCCESS;
}

NTSTATUS CciWriteReg8(PUCHAR cci, ULONG master, UCHAR addr7, USHORT reg16, UCHAR val8, ULONG *irqLog)
{
    ULONG w, irq = 0;
    NTSTATUS st;

    CciClearIrq(cci, 0xFFFFFFFFu);
    if (R32(cci, CCI_I2C_Mm_Qn_CUR_CNT(master, 0)) != 0) {
        W32(cci, CCI_I2C_Mm_Qn_LOAD(master, 0), CCI_REPORT | CCI_REPORT_IRQ_EN);
        (void)CciWaitQueue(cci, master, 0, CCI_IRQ_M1_Q0_REPORT, &irq);
    }
    W32(cci, CCI_I2C_Mm_Qn_LOAD(master, 0), CCI_SET_PARAM | ((ULONG)(addr7 & 0x7Fu) << 4));
    w = (CCI_WRITE | (3u << 4))
      | (((ULONG)(reg16 >> 8) & 0xFFu) << 8)
      | (((ULONG)(reg16 & 0xFFu)) << 16)
      | ((ULONG)val8 << 24);
    W32(cci, CCI_I2C_Mm_Qn_LOAD(master, 0), w);
    W32(cci, CCI_I2C_Mm_Qn_LOAD(master, 0), CCI_REPORT | CCI_REPORT_IRQ_EN);

    st = CciWaitQueue(cci, master, 0, CCI_IRQ_M1_Q0_REPORT, &irq);
    if (irqLog) *irqLog = irq;
    return st;
}

NTSTATUS CciWriteReg16(PUCHAR cci, ULONG master, UCHAR addr7, USHORT reg16, USHORT val16, ULONG *irqLog)
{
    ULONG w0, w1, irq = 0;
    NTSTATUS st;

    CciClearIrq(cci, 0xFFFFFFFFu);
    if (R32(cci, CCI_I2C_Mm_Qn_CUR_CNT(master, 0)) != 0) {
        W32(cci, CCI_I2C_Mm_Qn_LOAD(master, 0), CCI_REPORT | CCI_REPORT_IRQ_EN);
        (void)CciWaitQueue(cci, master, 0, CCI_IRQ_M1_Q0_REPORT, &irq);
    }
    W32(cci, CCI_I2C_Mm_Qn_LOAD(master, 0), CCI_SET_PARAM | ((ULONG)(addr7 & 0x7Fu) << 4));
    w0 = (CCI_WRITE | (4u << 4))
       | (((ULONG)(reg16 >> 8) & 0xFFu) << 8)
       | (((ULONG)(reg16 & 0xFFu)) << 16)
       | (((ULONG)(val16 >> 8) & 0xFFu) << 24);
    w1 = (ULONG)(val16 & 0xFFu);
    W32(cci, CCI_I2C_Mm_Qn_LOAD(master, 0), w0);
    W32(cci, CCI_I2C_Mm_Qn_LOAD(master, 0), w1);
    W32(cci, CCI_I2C_Mm_Qn_LOAD(master, 0), CCI_REPORT | CCI_REPORT_IRQ_EN);

    st = CciWaitQueue(cci, master, 0, CCI_IRQ_M1_Q0_REPORT, &irq);
    if (irqLog) *irqLog = irq;
    return st;
}

/* ---------------- Stage 1 Front Sensor Probe ---------------- */
static VOID RunStage1Probe(VOID)
{
    PUCHAR gcc = NULL, camcc = NULL, cci = NULL;
    ULONG savedCtl[5] = { 0 }, savedIo[5] = { 0 };
    static const ULONG pins[5] = { 84, 97, 107, 108, 109 };
    ULONG i, irq = 0;
    UCHAR idLo = 0, idHi = 0;
    NTSTATUS stLo, stHi;

    LogLine("=== pipacam Stage 1: Front camera (hi846 @ cci1 bus1:0x20) ===");

    /* 1. SPMI PMIC regulator state (read-only) */
    ProbeCameraPowerRails();
    LogFlush();

    /* 2. Pre-state TLMM snapshot */
    TlmmDump("pre vana_en", 84);
    TlmmDump("pre mclk3",   97);
    TlmmDump("pre cci1_sda",107);
    TlmmDump("pre cci1_scl",108);
    TlmmDump("pre rst_n",  109);
    for (i = 0; i < 5; i++) TlmmSave(pins[i], &savedCtl[i], &savedIo[i]);
    LogFlush();

    /* 3. Enable GCC & CAMCC clocks + titan_top_gdsc */
    gcc   = MapPhys(GCC_CAM_PA, GCC_CAM_SZ);
    camcc = MapPhys(CAMCC_PA, CAMCC_SZ);
    if (!gcc || !camcc) {
        LogLine("map failed gcc=%p camcc=%p", gcc, camcc);
        goto cleanup;
    }

    if (!EnableCameraClocksAndPower(gcc, camcc)) {
        LogLine("aborting before CCI probe (titan_top_gdsc or cam_cc clock not up)");
        goto cleanup;
    }
    LogFlush();

    /* 4. Map CCI1 & probe hi846 */
    cci = MapPhys(CCI1_PA, CCI1_SZ);
    if (!cci) {
        LogLine("cci1: map failed");
        goto cleanup;
    }

    /* Power-up sequence matching hi846.c + pipa.dtb:
     * assert reset -> enable VANA (gpio84) + VDDIO (L1C 1.8V) + VDDD (L2C 1.2V) -> MCLK3 -> CCI1 -> release reset */
    TlmmSetGpioOut(109, 0, 0, 0); /* assert active-low reset */
    TlmmSetGpioOut(84,  1, 0, 0); /* enable front VANA (gpio84 HIGH) */
    (void)PepVoteCameraRail("PPP_RESOURCE_ID_LDO1_C", TRUE, 1800000u, 7u);
    (void)PepVoteCameraRail("PPP_RESOURCE_ID_LDO2_C", TRUE, 1200000u, 7u);
    MsSleep(5);

    ProbeCameraPowerRails();
    LogFlush();

    TlmmSetFunc(97, 1, 0, 0);      /* gpio97 = cam_mclk3 (func 1, no pull, 2 mA) */
    MsSleep(2);

    TlmmSetFunc(107, 1, 3, 0);     /* gpio107 = cci1_1 SDA (func 1, PU, 2 mA) */
    TlmmSetFunc(108, 1, 3, 0);     /* gpio108 = cci1_1 SCL (func 1, PU, 2 mA) */
    MsSleep(2);

    TlmmSetGpioOut(109, 1, 0, 0); /* deassert active-low reset (HIGH) */
    MsSleep(5);

    TlmmDump("on  vana_en", 84);
    TlmmDump("on  mclk3",   97);
    TlmmDump("on  cci1_sda",107);
    TlmmDump("on  cci1_scl",108);
    TlmmDump("on  rst_n",  109);

    if (!CciResetAndInit(cci, 1, FALSE)) {
        goto sensor_off;
    }

    stLo = CciReadReg16(cci, 1, 0x20, 0x0F16, &idLo, &irq);
    LogLine("hi846: read 0x0F16 @0x20 -> st=%08X val=0x%02X irq=%08X", stLo, idLo, irq);
    stHi = CciReadReg16(cci, 1, 0x20, 0x0F17, &idHi, &irq);
    LogLine("hi846: read 0x0F17 @0x20 -> st=%08X val=0x%02X irq=%08X", stHi, idHi, irq);

    if (NT_SUCCESS(stLo) && NT_SUCCESS(stHi)) {
        LogLine("SUCCESS: Front camera detected! hi846 CHIP_ID = 0x%02X%02X (expect 0x0846)", idHi, idLo);
    } else {
        /* Scan a few candidate 7-bit addresses on bus 1 in case sensor responds differently */
        static const UCHAR probeAddrs[] = { 0x20, 0x21, 0x2D, 0x36, 0x10 };
        LogLine("hi846: primary probe failed, resetting CCI and testing 400kHz + alt addrs...");
        if (CciResetAndInit(cci, 1, TRUE)) {
            for (i = 0; i < RTL_NUMBER_OF(probeAddrs); i++) {
                UCHAR v = 0;
                NTSTATUS s = CciReadReg16(cci, 1, probeAddrs[i], 0x0F16, &v, &irq);
                LogLine("cci1 scan: addr=0x%02X reg=0x0F16 -> st=%08X val=0x%02X irq=%08X",
                        probeAddrs[i], s, v, irq);
            }
        }
    }

sensor_off:
    /* Leave front sensor cleanly powered down after Stage 1 probe */
    TlmmSetGpioOut(109, 0, 0, 0);
    MsSleep(1);
    TlmmSetGpioOut(84,  0, 0, 0);
    (void)PepVoteCameraRail("PPP_RESOURCE_ID_LDO2_C", FALSE, 0u, 0u);
    (void)PepVoteCameraRail("PPP_RESOURCE_ID_LDO1_C", FALSE, 0u, 0u);
    for (i = 0; i < 5; i++) {
        if (pins[i] == 97 || pins[i] == 107 || pins[i] == 108) {
            TlmmRestore(pins[i], savedCtl[i], savedIo[i]);
        }
    }
    LogLine("hi846: Stage 1 probe complete; sensor powered off");

cleanup:
    LogFlush();
    UnmapPhys(cci, CCI1_SZ);
    UnmapPhys(camcc, CAMCC_SZ);
    UnmapPhys(gcc, GCC_CAM_SZ);
}

/* ---------------- Driver Entry & Worker ---------------- */
static ULONG ReadParamDword(PCWSTR name, ULONG defVal)
{
    UNICODE_STRING keyPath, valName;
    OBJECT_ATTRIBUTES oa;
    HANDLE hKey = NULL;
    ULONG val = defVal;

    RtlInitUnicodeString(&keyPath, L"\\Registry\\Machine\\SYSTEM\\CurrentControlSet\\Services\\pipacam\\Parameters");
    InitializeObjectAttributes(&oa, &keyPath, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    if (NT_SUCCESS(ZwOpenKey(&hKey, KEY_READ, &oa))) {
        UCHAR buf[sizeof(KEY_VALUE_PARTIAL_INFORMATION) + sizeof(ULONG)];
        PKEY_VALUE_PARTIAL_INFORMATION info = (PKEY_VALUE_PARTIAL_INFORMATION)buf;
        ULONG resLen = 0;
        RtlInitUnicodeString(&valName, name);
        if (NT_SUCCESS(ZwQueryValueKey(hKey, &valName, KeyValuePartialInformation, info, sizeof(buf), &resLen)) &&
            info->Type == REG_DWORD && info->DataLength == sizeof(ULONG)) {
            RtlCopyMemory(&val, info->Data, sizeof(ULONG));
        }
        ZwClose(hKey);
    }
    return val;
}

static BOOLEAN FlagFileExists(PCWSTR pathStr)
{
    UNICODE_STRING path;
    OBJECT_ATTRIBUTES oa;
    IO_STATUS_BLOCK io;
    HANDLE h = NULL;
    NTSTATUS st;

    RtlInitUnicodeString(&path, pathStr);
    InitializeObjectAttributes(&oa, &path, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    st = ZwOpenFile(&h, FILE_READ_ATTRIBUTES | SYNCHRONIZE, &oa, &io,
                    FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                    FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE);
    if (NT_SUCCESS(st)) {
        ZwClose(h);
        return TRUE;
    }
    return FALSE;
}

static KSTART_ROUTINE CamWorkerThread;
static VOID CamWorkerThread(PVOID ctx)
{
    ULONG delaySec, stage, disabled, tpgMode, skipSmmu;
    ULONG i;
    UNREFERENCED_PARAMETER(ctx);

    delaySec = ReadParamDword(L"DelaySeconds", 12);
    stage    = ReadParamDword(L"Stage", 2);
    disabled = ReadParamDword(L"DisableProbe", 0);
    tpgMode  = ReadParamDword(L"TpgMode", 0);
    skipSmmu = ReadParamDword(L"SkipSmmu", 0);

    for (i = 0; i < delaySec && !InterlockedCompareExchange(&g_stopRequested, 0, 0); i++) {
        MsSleep(1000);
    }
    if (InterlockedCompareExchange(&g_stopRequested, 0, 0)) {
        PsTerminateSystemThread(STATUS_SUCCESS);
        return;
    }

    if (FlagFileExists(L"\\SystemRoot\\System32\\drivers\\pipa-cam\\flag_off")) {
        disabled = 1;
    } else if (FlagFileExists(L"\\SystemRoot\\System32\\drivers\\pipa-cam\\flag_stage1")) {
        stage = 1;
    }
    if (FlagFileExists(L"\\SystemRoot\\System32\\drivers\\pipa-cam\\flag_tpg")) {
        tpgMode = 1;
    }
    if (FlagFileExists(L"\\SystemRoot\\System32\\drivers\\pipa-cam\\flag_nosmmu")) {
        skipSmmu = 1;
    }

    LogLine("boot: DelaySeconds=%lu Stage=%lu DisableProbe=%lu TpgMode=%lu SkipSmmu=%lu",
            delaySec, stage, disabled, tpgMode, skipSmmu);
    if (!disabled && stage == 2) {
        if (InterlockedCompareExchange(&g_camHwBusy, 1, 0) == 0) {   /* 14 Dec (Claude): not while an app streams */
            RunStage2Capture(tpgMode, skipSmmu);
            InterlockedExchange(&g_camHwBusy, 0);
        } else {
            LogLine("boot: camera busy (app streaming) - boot self-test skipped");
        }
    } else if (!disabled && stage >= 3) {
        LogLine("boot: Stage %lu - no boot capture, PipaCam waits for apps", stage);
        LogFlush();
    } else if (!disabled && stage == 1) {
        RunStage1Probe();
    } else {
        LogFlush();
    }
    PsTerminateSystemThread(STATUS_SUCCESS);
}

static VOID CamUnload(WDFDRIVER Driver)
{
    PVOID threadObj = NULL;
    UNREFERENCED_PARAMETER(Driver);

    InterlockedExchange(&g_stopRequested, 1);
    CamStreamCleanup();
    if (g_controlDevice) { WdfObjectDelete(g_controlDevice); g_controlDevice = NULL; }
    if (g_workerThreadHandle) {
        if (NT_SUCCESS(ObReferenceObjectByHandle(g_workerThreadHandle, THREAD_ALL_ACCESS, *PsThreadType,
                                                 KernelMode, &threadObj, NULL))) {
            KeWaitForSingleObject(threadObj, Executive, KernelMode, FALSE, NULL);
            ObDereferenceObject(threadObj);
        }
        ZwClose(g_workerThreadHandle);
        g_workerThreadHandle = NULL;
    }
}

/* ---------------- 14 Dec (Claude): PipaCam control device for user mode (pipacam_ioctl.h) ---------------- */
DECLARE_CONST_UNICODE_STRING(g_devName, L"\\Device\\PipaCam");
DECLARE_CONST_UNICODE_STRING(g_symName, L"\\DosDevices\\PipaCam");
/* SYSTEM + Administrators all, everyone read/write (a camera app runs as the user) */
DECLARE_CONST_UNICODE_STRING(g_sddl, L"D:P(A;;GA;;;SY)(A;;GA;;;BA)(A;;GRGW;;;WD)(A;;GRGW;;;RC)");

static EVT_WDF_IO_QUEUE_IO_DEVICE_CONTROL CamEvtIoctl;
static VOID CamEvtIoctl(WDFQUEUE Queue, WDFREQUEST Request, size_t OutLen, size_t InLen, ULONG Code)
{
    NTSTATUS st = STATUS_INVALID_DEVICE_REQUEST;
    ULONG_PTR info = 0;
    PVOID inBuf = NULL, outBuf = NULL;
    size_t got = 0;
    UNREFERENCED_PARAMETER(Queue);
    UNREFERENCED_PARAMETER(OutLen);

    switch (Code) {
    case IOCTL_PIPACAM_START: {
        PIPACAM_CTRL *c = NULL;
        if (InLen >= sizeof(PIPACAM_CTRL) &&
            NT_SUCCESS(WdfRequestRetrieveInputBuffer(Request, sizeof(PIPACAM_CTRL), &inBuf, &got))) {
            c = (PIPACAM_CTRL *)inBuf;
        }
        st = CamStreamStart(c);
        if (NT_SUCCESS(st)) g_streamOwner = WdfRequestGetFileObject(Request);
        LogLine("ioctl: START -> %08X", st);
        LogFlush();
        break;
    }
    case IOCTL_PIPACAM_STOP:
        CamStreamStop();
        st = STATUS_SUCCESS;
        LogLine("ioctl: STOP");
        LogFlush();
        break;
    case IOCTL_PIPACAM_SET_CTRL:
        st = WdfRequestRetrieveInputBuffer(Request, sizeof(PIPACAM_CTRL), &inBuf, &got);
        if (NT_SUCCESS(st)) CamStreamSetCtrl((PIPACAM_CTRL *)inBuf);
        break;
    case IOCTL_PIPACAM_GET_FRAME: {
        ULONG lastSeq = 0, written = 0;
        if (InLen >= sizeof(ULONG) && NT_SUCCESS(WdfRequestRetrieveInputBuffer(Request, sizeof(ULONG), &inBuf, &got)))
            lastSeq = *(ULONG *)inBuf;
        st = WdfRequestRetrieveOutputBuffer(Request, sizeof(PIPACAM_FRAME_HDR), &outBuf, &got);
        if (NT_SUCCESS(st)) {
            st = CamStreamGetFrame(lastSeq, (PUCHAR)outBuf, (ULONG)got, &written);
            info = written;
        }
        break;
    }
    case IOCTL_PIPACAM_GET_STATUS:
        st = WdfRequestRetrieveOutputBuffer(Request, sizeof(PIPACAM_STATUS), &outBuf, &got);
        if (NT_SUCCESS(st)) {
            CamStreamGetStatus((PIPACAM_STATUS *)outBuf);
            info = sizeof(PIPACAM_STATUS);
        }
        break;
    default:
        break;
    }
    WdfRequestCompleteWithInformation(Request, st, info);
}

static EVT_WDF_FILE_CLEANUP CamEvtFileCleanup;
static VOID CamEvtFileCleanup(WDFFILEOBJECT FileObject)
{
    /* the app that started the stream closed its handle (or died): stop.  Other handles
     * (a status query) do not stop it. */
    if (FileObject == g_streamOwner) {
        g_streamOwner = NULL;
        CamStreamStop();
        LogLine("file: owner handle closed - stream stopped");
        LogFlush();
    }
}

static NTSTATUS CamCreateControlDevice(WDFDRIVER Driver)
{
    PWDFDEVICE_INIT init;
    WDF_FILEOBJECT_CONFIG fcfg;
    WDF_IO_QUEUE_CONFIG qcfg;
    WDFDEVICE dev;
    NTSTATUS st;

    init = WdfControlDeviceInitAllocate(Driver, &g_sddl);
    if (!init) return STATUS_INSUFFICIENT_RESOURCES;
    WdfDeviceInitSetExclusive(init, FALSE);
    WdfDeviceInitSetDeviceType(init, PIPACAM_DEVICE_TYPE);
    st = WdfDeviceInitAssignName(init, &g_devName);
    if (!NT_SUCCESS(st)) { WdfDeviceInitFree(init); return st; }
    WDF_FILEOBJECT_CONFIG_INIT(&fcfg, WDF_NO_EVENT_CALLBACK, WDF_NO_EVENT_CALLBACK, CamEvtFileCleanup);
    WdfDeviceInitSetFileObjectConfig(init, &fcfg, WDF_NO_OBJECT_ATTRIBUTES);
    st = WdfDeviceCreate(&init, WDF_NO_OBJECT_ATTRIBUTES, &dev);
    if (!NT_SUCCESS(st)) { if (init) WdfDeviceInitFree(init); return st; }
    st = WdfDeviceCreateSymbolicLink(dev, &g_symName);
    if (!NT_SUCCESS(st)) { WdfObjectDelete(dev); return st; }
    WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&qcfg, WdfIoQueueDispatchSequential);
    qcfg.EvtIoDeviceControl = CamEvtIoctl;
    st = WdfIoQueueCreate(dev, &qcfg, WDF_NO_OBJECT_ATTRIBUTES, WDF_NO_HANDLE);
    if (!NT_SUCCESS(st)) { WdfObjectDelete(dev); return st; }
    WdfControlFinishInitializing(dev);
    g_controlDevice = dev;
    return STATUS_SUCCESS;
}

NTSTATUS DriverEntry(PDRIVER_OBJECT DriverObject, PUNICODE_STRING RegistryPath)
{
    WDF_DRIVER_CONFIG cfg;
    NTSTATUS st;

    ExInitializeFastMutex(&g_logLock);

    WDF_DRIVER_CONFIG_INIT(&cfg, WDF_NO_EVENT_CALLBACK);
    cfg.DriverInitFlags |= WdfDriverInitNonPnpDriver;
    cfg.EvtDriverUnload = CamUnload;

    st = WdfDriverCreate(DriverObject, RegistryPath, WDF_NO_OBJECT_ATTRIBUTES, &cfg, WDF_NO_HANDLE);
    if (!NT_SUCCESS(st)) {
        return st;
    }

    CamStreamInit();
    {
        NTSTATUS cst = CamCreateControlDevice(WdfGetDriver());
        LogLine("control device PipaCam -> %08X", cst);
    }

    st = PsCreateSystemThread(&g_workerThreadHandle, THREAD_ALL_ACCESS, NULL, NULL, NULL, CamWorkerThread, NULL);
    if (!NT_SUCCESS(st)) {
        g_workerThreadHandle = NULL;
        LogLine("PsCreateSystemThread failed: %08X", st);
    }
    return STATUS_SUCCESS;
}
