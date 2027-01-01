/*
 * Camera hardware of the Xiaomi Pad 6 (pipa): back camera OV13B10, front camera SK Hynix hi846. Based on two sources: our own pipacam
 * driver (clocks, supplies, SMMU, hi846) and camhw.h of windows_oem_xiaomi_umi (BSD-2-Clause-Patent: control bus, receiver, writer).
 * Wiring of the back camera from the Linux device tree for pipa. Data path: sensor RAW10 -> CSIPHY -> CSID lite0 (RDI0) -> IFE lite0
 * writer -> memory. One camera at a time. Every clock switched on here is put back at the end. Included by pipacamks.c.
 */
#include "ov13b10_tables.h"
#include "csiphy_tables.h"
#include "hi846_tables.h"
#include "tuning.h"

#define GCC_CAM_PA  0x0010B000ull
#define CAMCC_PA    0x0AD00000ull
#define CCI0_PHYS   0x0AC4F000ull
#define CCI1_PHYS   0x0AC50000ull
#define VFE_PHYS    0x0ACD9000ull /* lite0; CSID at +0x200, bus writer from +0x1A00 */

/* the control bus has two masters; we use queue 1 of the one the sensor hangs on */
#define IRQ_RESET_DONE 0x01000000u
struct cci_master {
    ULONG n, exec, words, load, rd_done, wr_report, errors, nack, reset, read_data, read_level, timing;
};
static const struct cci_master cci_m0 = {0, 0x400, 0x404, 0x410, 0x00000001, 0x00000100, 0x18000EE6, 0x18000000, 0x3F1, 0x118, 0x11C, 0x100};
static const struct cci_master cci_m1 = {1, 0x600, 0x604, 0x610, 0x00001000, 0x00100000, 0x60EE6000, 0x60000000, 0x3F001, 0x218, 0x21C, 0x200};

struct sensor {
    const char *name;
    ULONG sid;                              /* 7 bit bus address */
    ULONGLONG cci;
    const struct cci_master *bus;
    ULONG cci_rcg, cci_branch;
    ULONG id_reg, id_len, id;
    ULONG mclk_gpio, mclk_rcg, mclk_branch; /* 19.2 MHz sensor clock */
    ULONG sda_gpio, reset_gpio, avdd_gpio;  /* SCL follows SDA; AVDD switch, on = high */
    const char *dvdd;                       /* 1.2 V */
    ULONG lanes, lane_order, settle;
    ULONGLONG phy;
    ULONG phy_number, phy_branch, timer_branch, timer_rcg;
    ULONG width, height, red_x, red_y;      /* sensor output; position of red in the 2x2 color cell */
    ULONG frame_lines;                      /* at 30 fps */
    BOOLEAN full;                           /* a color for every sensor pixel (else one per 2x2 cell) */
    BOOLEAN flip_v, flip_h;                 /* turns the picture upright with the tablet in landscape */
    const struct tuning *tuning;
    ULONG max_gain;                         /* 256 = 1x */
};
static const struct sensor sensor_rear = {
    .name = "OV13B10", .sid = 0x10, .cci = CCI0_PHYS, .bus = &cci_m0, .cci_rcg = 0xC0BC, .cci_branch = 0xC0D4,
    .id_reg = 0x300A, .id_len = 3, .id = 0x560D42,
    .mclk_gpio = 94, .mclk_rcg = 0x5000, .mclk_branch = 0x5018, .sda_gpio = 101, .reset_gpio = 93, .avdd_gpio = 31,
    .dvdd = "PPP_RESOURCE_ID_LDO3_C", .lanes = 4, .lane_order = 0x3210, .settle = 19,
    .phy = 0x0AC6C000ull, .phy_number = 1, .phy_branch = 0x603C, .timer_branch = 0x6038, .timer_rcg = 0x6020,
    .width = 4208, .height = 3120, .red_x = 1, .red_y = 0, .frame_lines = 0x0C7C, .tuning = &tuning_rear, .max_gain = 15 * 256,
};
static const struct sensor sensor_front = {
    .name = "hi846", .sid = 0x20, .cci = CCI1_PHYS, .bus = &cci_m1, .cci_rcg = 0xC0D8, .cci_branch = 0xC0F0,
    .id_reg = 0x0F16, .id_len = 2, .id = 0x4608,
    .mclk_gpio = 97, .mclk_rcg = 0x5054, .mclk_branch = 0x506C, .sda_gpio = 107, .reset_gpio = 109, .avdd_gpio = 84,
    .dvdd = "PPP_RESOURCE_ID_LDO2_C", .lanes = 2, .lane_order = 0x10, .settle = 0x18,
    .phy = 0x0AC72000ull, .phy_number = 4, .phy_branch = 0x609C, .timer_branch = 0x6098, .timer_rcg = 0x6080,
    .width = 1632, .height = 1224, .red_x = 0, .red_y = 1, .frame_lines = 2021, /* 0x09DE at 24 MHz; ours is 19.2 */ .full = TRUE, .flip_v = TRUE,
    .tuning = &tuning_front, .max_gain = 16 * 256,
};

NTSYSAPI NTSTATUS NTAPI ZwFlushBuffersFile(HANDLE file, PIO_STATUS_BLOCK io);
static HANDLE g_log;
static void Log(const char *fmt, ...)
{
    char line[300];
    size_t n = 0;
    va_list va;
    IO_STATUS_BLOCK io;
    va_start(va, fmt);
    RtlStringCbVPrintfA(line, sizeof(line) - 2, fmt, va);
    va_end(va);
    RtlStringCbLengthA(line, sizeof(line) - 2, &n);
    line[n++] = '\r';
    line[n++] = '\n';
    if (g_log) {
        ZwWriteFile(g_log, NULL, NULL, NULL, &io, line, (ULONG)n, NULL, NULL);
        ZwFlushBuffersFile(g_log, &io); /* the last line must survive a hang */
    }
}
static void LogOpen(void)
{
    UNICODE_STRING name = RTL_CONSTANT_STRING(L"\\SystemRoot\\Temp\\pipa-camks.log");
    OBJECT_ATTRIBUTES oa;
    IO_STATUS_BLOCK io;
    InitializeObjectAttributes(&oa, &name, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    ZwCreateFile(&g_log, FILE_APPEND_DATA | SYNCHRONIZE, &oa, &io, NULL, FILE_ATTRIBUTE_NORMAL, FILE_SHARE_READ,
                 FILE_OPEN_IF, FILE_SYNCHRONOUS_IO_NONALERT, NULL, 0);
}

static ULONG rd(volatile UCHAR *b, ULONG o) { return READ_REGISTER_ULONG((volatile ULONG *)(b + o)); }
static void wr(volatile UCHAR *b, ULONG o, ULONG v) { WRITE_REGISTER_ULONG((volatile ULONG *)(b + o), v); }
static void sleep_ms(ULONG ms)
{
    LARGE_INTEGER t;
    t.QuadPart = -10000LL * ms;
    KeDelayExecutionThread(KernelMode, FALSE, &t);
}
static volatile UCHAR *map(ULONGLONG phys, ULONG size, BOOLEAN ro)
{
    PHYSICAL_ADDRESS a;
    a.QuadPart = (LONGLONG)phys;
    return (volatile UCHAR *)MmMapIoSpaceEx(a, size, ro ? PAGE_READONLY | PAGE_NOCACHE : PAGE_READWRITE | PAGE_NOCACHE);
}


static PUCHAR MapPhys(ULONGLONG pa, SIZE_T len) { return (PUCHAR)map(pa, (ULONG)len, FALSE); }
static VOID UnmapPhys(PUCHAR p, SIZE_T len) { if (p) MmUnmapIoSpace(p, len); }
static ULONG R32(PUCHAR b, ULONG o) { return rd(b, o); }
static VOID W32(PUCHAR b, ULONG o, ULONG v) { wr(b, o, v); KeMemoryBarrier(); }
static BOOLEAN PollSetMask(PUCHAR base, ULONG off, ULONG mask, ULONG us, ULONG *last)
{
    ULONG v = 0;
    for (ULONG i = 0; i <= us; i += 10) {
        v = R32(base, off);
        if ((v & mask) == mask) { *last = v; return TRUE; }
        KeStallExecutionProcessor(10);
    }
    *last = v;
    return FALSE;
}

/* --- pins --- */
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

static void pin_set(ULONG pin, ULONG ctl, ULONG level) /* level: 0, 1, or 2 = leave */
{
    PUCHAR p = MapPhys(TlmmPinPa(pin), 0x1000);
    if (!p) return;
    if (level < 2) W32(p, 4, level ? 2u : 0u);
    W32(p, 0, ctl);
    UnmapPhys(p, 0x1000);
}
#define PIN_OUT (1u << 9)
#define PIN_FUNC1(pull) ((pull) | (1u << 2))
#define PIN_PARKED 1u /* input, pull-down */

/* --- supplies, voted for through our power driver --- */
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

static NTSTATUS PepVoteCameraRail(PCSTR pppName, BOOLEAN enable, ULONG microvolts, ULONG mode)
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
        Log("pep: open QCOM_PEPDriver failed st=%08X", st);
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
    Log("pep: vote %-24s en=%lu uv=%lu mode=%lu -> st=%08X rsp_st=%08X eff=%016llX",
            pppName, req.Enable, microvolts, mode, st, resp.Status, resp.Effective);

    ZwClose(hPep);
    return st;
}


/* --- clocks --- */
#define CAMCC_PLL0_OFF              0x0000u
#define PLL_MODE_OFF                0x00u
#define PLL_L_VAL_OFF               0x04u
#define PLL_CAL_L_VAL_OFF           0x08u
#define PLL_USER_CTL_OFF            0x0Cu
#define PLL_USER_CTL_U_OFF          0x10u
#define PLL_USER_CTL_U1_OFF         0x14u
#define PLL_CONFIG_CTL_OFF          0x18u
#define PLL_CONFIG_CTL_U_OFF        0x1Cu
#define PLL_CONFIG_CTL_U1_OFF       0x20u
#define PLL_TEST_CTL_OFF            0x24u
#define PLL_TEST_CTL_U_OFF          0x28u
#define PLL_TEST_CTL_U1_OFF         0x2Cu
#define PLL_STATUS_OFF              0x30u
#define PLL_OPMODE_OFF              0x38u
#define PLL_ALPHA_VAL_OFF           0x40u

#define PLL_OUTCTRL                 (1u << 0)
#define PLL_RESET_N                 (1u << 2)
#define PLL_UPDATE_BYPASS           (1u << 23)
#define PLL_LOCK_DET                (1u << 31)
#define PLL_RUN                     1u
#define PLL_STANDBY                 0u
#define PLL_OUT_MASK                0x7u

static BOOLEAN EnableCamCcPll0(PUCHAR camcc)
{
    ULONG mode = R32(camcc, CAMCC_PLL0_OFF + PLL_MODE_OFF);
    ULONG opm  = R32(camcc, CAMCC_PLL0_OFF + PLL_OPMODE_OFF);
    ULONG uctl = R32(camcc, CAMCC_PLL0_OFF + PLL_USER_CTL_OFF);
    ULONG post = 0;

    Log("pll0: pre mode=%08X opmode=%08X l=%08X uctl=%08X status=%08X",
            mode, opm, R32(camcc, CAMCC_PLL0_OFF + PLL_L_VAL_OFF), uctl,
            R32(camcc, CAMCC_PLL0_OFF + PLL_STATUS_OFF));

    if ((opm & PLL_RUN) && (mode & PLL_OUTCTRL) && (mode & PLL_LOCK_DET)) {
        Log("pll0: already running & locked (l=%08X uctl=%08X)",
                R32(camcc, CAMCC_PLL0_OFF + PLL_L_VAL_OFF), uctl);
        return TRUE;
    }

    W32(camcc, CAMCC_PLL0_OFF + PLL_L_VAL_OFF,       0x0000003Eu);
    W32(camcc, CAMCC_PLL0_OFF + PLL_CAL_L_VAL_OFF,   0x00000044u);
    W32(camcc, CAMCC_PLL0_OFF + PLL_ALPHA_VAL_OFF,   0x00008000u);
    W32(camcc, CAMCC_PLL0_OFF + PLL_CONFIG_CTL_OFF,  0x20485699u);
    W32(camcc, CAMCC_PLL0_OFF + PLL_CONFIG_CTL_U_OFF,0x00002261u);
    W32(camcc, CAMCC_PLL0_OFF + PLL_CONFIG_CTL_U1_OFF,0x329A699Cu);
    W32(camcc, CAMCC_PLL0_OFF + PLL_USER_CTL_OFF,    0x00003100u); /* even/2=600M, odd/3=400M */
    W32(camcc, CAMCC_PLL0_OFF + PLL_USER_CTL_U_OFF,  0x00000805u);
    W32(camcc, CAMCC_PLL0_OFF + PLL_USER_CTL_U1_OFF, 0x00000000u);

    mode = R32(camcc, CAMCC_PLL0_OFF + PLL_MODE_OFF);
    mode |= PLL_UPDATE_BYPASS;
    mode &= ~PLL_OUTCTRL;
    W32(camcc, CAMCC_PLL0_OFF + PLL_MODE_OFF, mode);

    W32(camcc, CAMCC_PLL0_OFF + PLL_OPMODE_OFF, PLL_STANDBY);
    mode |= PLL_RESET_N;
    W32(camcc, CAMCC_PLL0_OFF + PLL_MODE_OFF, mode);
    KeStallExecutionProcessor(10);

    W32(camcc, CAMCC_PLL0_OFF + PLL_OPMODE_OFF, PLL_RUN);
    if (!PollSetMask(camcc, CAMCC_PLL0_OFF + PLL_MODE_OFF, PLL_LOCK_DET, 10000, &post)) {
        Log("pll0: LOCK TIMEOUT mode=%08X status=%08X", post,
                R32(camcc, CAMCC_PLL0_OFF + PLL_STATUS_OFF));
        return FALSE;
    }

    uctl = R32(camcc, CAMCC_PLL0_OFF + PLL_USER_CTL_OFF) | PLL_OUT_MASK;
    W32(camcc, CAMCC_PLL0_OFF + PLL_USER_CTL_OFF, uctl);
    W32(camcc, CAMCC_PLL0_OFF + PLL_MODE_OFF, post | PLL_OUTCTRL);
    Log("pll0: LOCKED mode=%08X uctl=%08X status=%08X",
            R32(camcc, CAMCC_PLL0_OFF + PLL_MODE_OFF), uctl,
            R32(camcc, CAMCC_PLL0_OFF + PLL_STATUS_OFF));
    return TRUE;
}
/* ---------------- APPS SMMU (0x15000000) Inspection & Context-Bank Bypass ----------------
 * Matches drivers/pipapwr/pipapwr.c (U-Boot qcom-hyp-smmu sequence under QHEE EL2):
 * Allocate an unused Context Bank, set CBAR=S1_TRANS_S2_BYPASS (0x0001F000), CBA2R=VA64 (1),
 * SCTLR=0xE0 (CFRE|CFIE|CFCFG, M=0 no translation), then write SMR=VALID|sid and S2CR=cb (TRANS).
 * Never write S2CR TYPE=BYPASS (QHEE substitutes FAULT on BYPASS writes). */
#define APPS_SMMU_PA   0x15000000ull
#define APPS_SMMU_SZ   0x100000u
#define SMMU_CR0       0x000u
#define SMMU_IDR0      0x020u
#define SMMU_IDR1      0x024u
#define SMMU_GFSR      0x048u
#define SMMU_GFSYNR0   0x050u
#define SMMU_GFSYNR1   0x054u
#define SMMU_SMR(n)    (0x800u + 4u * (n))
#define SMMU_S2CR(n)   (0xC00u + 4u * (n))
#define MAX_CAM_SIDS   8u

typedef struct _SMMU_BYPASS_STATE {
    PUCHAR  Base;
    ULONG   Pg;
    ULONG   CbOff;
    ULONG   Cb;
    BOOLEAN CbModified;
    ULONG   ModCount;
    ULONG   ModSlots[MAX_CAM_SIDS];
    ULONG   OrigSmr[MAX_CAM_SIDS];
    ULONG   OrigS2cr[MAX_CAM_SIDS];
} SMMU_BYPASS_STATE;

static BOOLEAN SmmuMatchesSid(ULONG smr, ULONG sid)
{
    ULONG id, mask;
    if (!(smr & 0x80000000u)) return FALSE;
    id   = smr & 0x7FFFu;
    mask = (smr >> 16) & 0x7FFFu;
    return ((sid & ~mask) == (id & ~mask));
}

/* The bank of the last stream. Its CBAR does not read as 0 again after the teardown (the hypervisor keeps it), so it never looks free
 * again: without remembering it every start took another one, and after 15 starts there was none and the pictures froze. */
static ULONG g_cam_bank = 0xFFFFFFFFu;

static BOOLEAN SmmuBankReferenced(SMMU_BYPASS_STATE *st, ULONG nSmg, ULONG bank)
{
    for (ULONG k = 0; k < nSmg; k++) {
        ULONG smr = R32(st->Base, SMMU_SMR(k)), s2cr = R32(st->Base, SMMU_S2CR(k));
        if ((smr & 0x80000000u) && ((s2cr >> 16) & 3u) == 0u && (s2cr & 0xFFu) == bank)
            return TRUE;
    }
    return FALSE;
}

static VOID SmmuSetupCamBypass(SMMU_BYPASS_STATE *st, ULONG skipSmmu)
{
    static const ULONG camSids[MAX_CAM_SIDS] = {
        0x800u, 0x840u, 0xC00u, 0xC40u, 0x801u, 0x841u, 0xC01u, 0xC41u
    };
    ULONG cr0, idr0, idr1, gfsr, nSmg, nCb, pg, cbOff, i, k, cb = 0xFFFFFFFFu;
    BOOLEAN sidCovered[MAX_CAM_SIDS];

    RtlZeroMemory(st, sizeof(*st));
    st->Cb = 0xFFFFFFFFu;
    RtlZeroMemory(sidCovered, sizeof(sidCovered));

    if (skipSmmu) {
        Log("smmu: skipped by flag/param");
        return;
    }

    Log("smmu: mapping APPS SMMU @ %08llX (logging before access)...", APPS_SMMU_PA);
    

    st->Base = MapPhys(APPS_SMMU_PA, APPS_SMMU_SZ);
    if (!st->Base) {
        Log("smmu: MapPhys failed");
        return;
    }

    cr0   = R32(st->Base, SMMU_CR0);
    idr0  = R32(st->Base, SMMU_IDR0);
    idr1  = R32(st->Base, SMMU_IDR1);
    gfsr  = R32(st->Base, SMMU_GFSR);
    nSmg  = idr0 & 0xFFu;
    nCb   = idr1 & 0xFFu;
    pg    = (idr1 & 0x80000000u) ? 0x10000u : 0x1000u;
    cbOff = pg * (1u << (((idr1 >> 28) & 7u) + 1u));
    st->Pg    = pg;
    st->CbOff = cbOff;

    Log("smmu: cr0=%08X (clientpd=%u usfcfg=%u) idr0=%08X (smrg=%lu) idr1=%08X (cb=%lu cbOff=%X) gfsr=%08X syn0=%08X syn1=%08X",
            cr0, (cr0 & 1u), ((cr0 >> 10) & 1u), idr0, nSmg, idr1, nCb, cbOff,
            gfsr, R32(st->Base, SMMU_GFSYNR0), R32(st->Base, SMMU_GFSYNR1));
    if (cbOff + nCb * pg > APPS_SMMU_SZ || nSmg > 128u) {
        Log("smmu: unexpected layout, skip");
        return;
    }

    for (i = 0; i < nSmg; i++) {
        ULONG smr  = R32(st->Base, SMMU_SMR(i));
        ULONG s2cr = R32(st->Base, SMMU_S2CR(i));
        if (!(smr & 0x80000000u)) continue;
        for (k = 0; k < MAX_CAM_SIDS; k++) {
            if (SmmuMatchesSid(smr, camSids[k])) sidCovered[k] = TRUE;
        }
        if ((smr & 0x7FFFu) >= 0x700u && (smr & 0x7FFFu) <= 0xFFFu) {
            Log("smmu: existing cam-range slot %3lu smr=%08X s2cr=%08X", i, smr, s2cr);
        }
    }

    if (cr0 & 1u) {
        Log("smmu: CLIENTPD=1 (global bypass active); no SMR write needed");
        return;
    }

    if (g_cam_bank < nCb && !SmmuBankReferenced(st, nSmg, g_cam_bank))
        cb = g_cam_bank;
    for (i = 0; i < nCb && cb == 0xFFFFFFFFu; i++) {
        BOOLEAN used = FALSE;
        if (R32(st->Base, pg + 4u * i) != 0u) continue;
        for (k = 0; k < nSmg; k++) {
            ULONG smr  = R32(st->Base, SMMU_SMR(k));
            ULONG s2cr = R32(st->Base, SMMU_S2CR(k));
            if ((smr & 0x80000000u) && (((s2cr >> 16) & 3u) == 0u) && ((s2cr & 0xFFu) == i)) {
                used = TRUE;
                break;
            }
        }
        if (!used) cb = i;
    }
    if (cb == 0xFFFFFFFFu) {
        Log("smmu: WARNING no free context bank!");
        return;
    }

    {
        PUCHAR cbBase = st->Base + cbOff + cb * pg;
        W32(st->Base, pg + 4u * cb,          0x0001F000u); /* CBAR: S1_TRANS_S2_BYPASS, VMID 0 */
        W32(st->Base, pg + 0x800u + 4u * cb, 1u);          /* CBA2R: VA64 */
        W32(cbBase, 0x20u, 0u); W32(cbBase, 0x24u, 0u);    /* TTBR0 */
        W32(cbBase, 0x28u, 0u); W32(cbBase, 0x2Cu, 0u);    /* TTBR1 */
        W32(cbBase, 0x30u, 0u);                            /* TCR */
        W32(cbBase, 0x38u, 0u); W32(cbBase, 0x3Cu, 0u);    /* MAIR0/1 */
        W32(cbBase, 0x00u, 0xE0u);                         /* SCTLR: CFRE|CFIE|CFCFG, M=0 (no translation) */
        KeMemoryBarrier();
        st->Cb = g_cam_bank = cb;
        st->CbModified = TRUE;
        Log("smmu: using cb%lu cbar=%08X cba2r=%08X sctlr=%08X",
                cb, R32(st->Base, pg + 4u * cb), R32(st->Base, pg + 0x800u + 4u * cb), R32(cbBase, 0x00u));
    }

    {
        ULONG minSlot = 0u;
        for (k = 0; k < MAX_CAM_SIDS; k++) {
            ULONG slot = nSmg, smrRead = 0, s2crRead = 0;
            if (sidCovered[k]) continue;
            while (minSlot < nSmg) {
                ULONG cand = nSmg;
                for (i = minSlot; i < nSmg; i++) {
                    if (!(R32(st->Base, SMMU_SMR(i)) & 0x80000000u)) {
                        cand = i;
                        break;
                    }
                }
                if (cand == nSmg) {
                    slot = nSmg;
                    break;
                }
                {
                    ULONG origSmr  = R32(st->Base, SMMU_SMR(cand));
                    ULONG origS2cr = R32(st->Base, SMMU_S2CR(cand));
                    W32(st->Base, SMMU_SMR(cand),  0x80000000u | camSids[k]); /* SMR: VALID, mask 0 */
                    W32(st->Base, SMMU_S2CR(cand), cb);                       /* S2CR: TYPE=0 TRANS -> cb */
                    KeMemoryBarrier();
                    smrRead  = R32(st->Base, SMMU_SMR(cand));
                    s2crRead = R32(st->Base, SMMU_S2CR(cand));
                    if (smrRead & 0x80000000u) {
                        st->ModSlots[st->ModCount] = cand;
                        st->OrigSmr[st->ModCount]  = origSmr;
                        st->OrigS2cr[st->ModCount] = origS2cr;
                        st->ModCount++;
                        slot = cand;
                        minSlot = cand + 1u;
                        break;
                    }
                    minSlot = cand + 1u;
                }
            }
            if (slot == nSmg) {
                Log("smmu: no writable free SMR slot for sid %03X", camSids[k]);
                break;
            }
            Log("smmu: sid %03X -> slot %2lu smr=%08X s2cr=%08X",
                    camSids[k], slot, smrRead, s2crRead);
        }
    }
}

static VOID SmmuTeardownCamBypass(SMMU_BYPASS_STATE *st)
{
    ULONG i;
    if (!st->Base) return;
    if (st->CbModified && st->Cb != 0xFFFFFFFFu) {
        PUCHAR cbBase = st->Base + st->CbOff + st->Cb * st->Pg;
        Log("smmu: teardown gfsr=%08X syn0=%08X syn1=%08X cb_fsr=%08X cb_far=%08X:%08X",
                R32(st->Base, SMMU_GFSR), R32(st->Base, SMMU_GFSYNR0), R32(st->Base, SMMU_GFSYNR1),
                R32(cbBase, 0x58u), R32(cbBase, 0x64u), R32(cbBase, 0x60u));
    }
    for (i = st->ModCount; i > 0; i--) {
        ULONG idx = i - 1;
        W32(st->Base, SMMU_SMR(st->ModSlots[idx]),  st->OrigSmr[idx]);
        W32(st->Base, SMMU_S2CR(st->ModSlots[idx]), st->OrigS2cr[idx]);
    }
    if (st->CbModified && st->Cb != 0xFFFFFFFFu) {
        PUCHAR cbBase = st->Base + st->CbOff + st->Cb * st->Pg;
        W32(cbBase, 0x00u, 0u);
        W32(st->Base, st->Pg + 0x800u + 4u * st->Cb, 0u);
        W32(st->Base, st->Pg + 4u * st->Cb, 0u);
        Log("smmu: cb%lu given back, cbar now %08X", st->Cb, R32(st->Base, st->Pg + 4u * st->Cb));
    }
    KeMemoryBarrier();
    UnmapPhys(st->Base, APPS_SMMU_SZ);
    st->Base = NULL;
}

/* --- camera control bus --- */
static BOOLEAN cci_wait(volatile UCHAR *cci, ULONG want, ULONG errors, ULONG *seen)
{
    ULONG s = 0;
    for (ULONG i = 0; i < 150; i++) {
        s |= rd(cci, 0xC0C);
        if (s & (want | errors))
            break;
        if (i < 50) { /* a register write takes about 0.15 ms */
            KeStallExecutionProcessor(10);
            continue;
        }
        sleep_ms(1);
    }
    wr(cci, 0xC08, s);
    wr(cci, 0xC00, 1);
    if (seen)
        *seen = s;
    return (s & want) && !(s & errors);
}

static void cci_setup(volatile UCHAR *cci, const struct cci_master *m)
{
    wr(cci, 0xC04, 0x7fff7ff7);
    wr(cci, 0xC08, 0x7fff7ff7);
    wr(cci, 0xC00, 1);
    wr(cci, 0x004, 0x0f73f3f7);
    Log("cci: version %08x, reset %u", rd(cci, 0), cci_wait(cci, IRQ_RESET_DONE, 0, NULL));
    wr(cci, 0xC04, 0x7fff7ff7);
    /* 400 kHz, i2c-qcom-cci.c at 19.2 MHz */
    wr(cci, m->timing + 0x00, (20u << 16) | 28);
    wr(cci, m->timing + 0x04, (21u << 16) | 21);
    wr(cci, m->timing + 0x08, (13u << 16) | 18);
    wr(cci, m->timing + 0x0C, 32);
    wr(cci, m->timing + 0x10, (1u << 8) | (6u << 4) | 3);
}

static void cci_start_queue(volatile UCHAR *cci, const struct sensor *sn)
{
    const struct cci_master *m = sn->bus;
    wr(cci, m->exec, rd(cci, m->words));
    wr(cci, 0x008, 1u << (2 * m->n + 1));
}

static void cci_recover(volatile UCHAR *cci, const struct sensor *sn)
{
    wr(cci, 0x004, sn->bus->reset);
    cci_wait(cci, IRQ_RESET_DONE, 0, NULL);
}

/* reads len bytes (1..3) at a 16 bit register address */
static BOOLEAN cci_read(volatile UCHAR *cci, const struct sensor *sn, ULONG reg, ULONG len, ULONG *value)
{
    const struct cci_master *m = sn->bus;
    ULONG seen = 0, v = 0, got = 0;
    wr(cci, m->load, 1u | (sn->sid << 4) | (3u << 16));                        /* set address, 3 retries */
    wr(cci, m->load, 6u);                                                      /* lock */
    wr(cci, m->load, 11u | (2u << 4) | ((reg >> 8) << 8) | ((reg & 0xFF) << 16)); /* write the register address */
    wr(cci, m->load, 10u | (len << 4));                                        /* read */
    wr(cci, m->load, 7u);                                                      /* unlock */
    cci_start_queue(cci, sn);
    if (!cci_wait(cci, m->rd_done, m->errors, &seen)) {
        Log("cci: address %02x no answer, status %08x", sn->sid, seen);
        cci_recover(cci, sn);
        return FALSE;
    }
    ULONG words = rd(cci, m->read_level);
    for (ULONG w = 0; w < words && w < 2; w++) {
        ULONG d = rd(cci, m->read_data);
        for (ULONG i = w ? 0 : 1; i < 4 && got < len; i++, got++) /* the first byte is not data */
            v = (v << 8) | ((d >> (8 * i)) & 0xFF);
    }
    *value = v;
    return got == len;
}

/* writes a value of 1 or 2 bytes */
static BOOLEAN cci_write(volatile UCHAR *cci, const struct sensor *sn, ULONG reg, ULONG value, ULONG len)
{
    const struct cci_master *m = sn->bus;
    ULONG seen = 0;
    wr(cci, m->load, 1u | (sn->sid << 4) | (3u << 16));
    wr(cci, m->load, 6u); /* lock */
    ULONG first = 9u | ((2u + len) << 4) | ((reg >> 8) << 8) | ((reg & 0xFF) << 16);
    wr(cci, m->load, first | (((len == 2 ? value >> 8 : value) & 0xFF) << 24));
    if (len == 2)
        wr(cci, m->load, value & 0xFF);
    wr(cci, m->load, 7u); /* unlock */
    wr(cci, m->load, 8u | (1u << 8)); /* report */
    cci_start_queue(cci, sn);
    if (cci_wait(cci, m->wr_report, m->errors, &seen))
        return TRUE;
    Log("cci: write %04x = %x failed, status %08x", reg, value, seen);
    cci_recover(cci, sn);
    return FALSE;
}

static void csiphy_start(volatile UCHAR *phy, ULONG lane_count, ULONG settle)
{
    const UCHAR lanes = lane_count == 4 ? 0xD5 : 0x85; /* data lanes (bits 0, 2, 4, 6) and the clock lane (7) */
    wr(phy, 0x814, lanes);
    wr(phy, 0x818, 0x01);
    wr(phy, 0x81C, 0x02);
    wr(phy, 0x800, 0x03);
    sleep_ms(1);
    wr(phy, 0x800, 0x02);
    for (ULONG i = 0; i < sizeof(csiphy_lanes) / sizeof(csiphy_lanes[0]); i++) {
        const struct phyreg *r = &csiphy_lanes[i];
        wr(phy, r->a, r->kind == 1 ? settle : r->kind == 2 ? 0u : r->v);
        if (r->delay_ms)
            sleep_ms(r->delay_ms);
    }
}
static void csiphy_stop(volatile UCHAR *phy)
{
    wr(phy, 0x814, 0);
    sleep_ms(5);
    wr(phy, 0x818, 0);
    wr(phy, 0x81C, 0);
    wr(phy, 0x800, 0x01);
    sleep_ms(1);
    wr(phy, 0x800, 0);
}

struct cam {
    const struct sensor *sn;
    volatile UCHAR *cci, *phy, *vfe, *csid;
    PUCHAR gcc, camcc;
    UCHAR *buf[2];
    ULONG iova[2], exposure, gain, vts;     /* sensor lines, gain (256 = 1x), frame length in lines */
    ULONG settle;
    SMMU_BYPASS_STATE smmu;
    struct { BOOLEAN gcc; ULONG reg, was; } saved[40];
    ULONG n_saved, gdsc_was, pll_was;
    BOOLEAN powered, streaming, clocks;
};
#define BUFFER_BYTES 0x1000000u /* 4208x3120 takes 16.4 MB */
#define LINE_STRIDE(w) (((w) * 10u / 8u + 15u) & ~15u)

static BOOLEAN branch(struct cam *c, BOOLEAN in_gcc, ULONG reg)
{
    PUCHAR b = in_gcc ? c->gcc : c->camcc;
    ULONG was = R32(b, reg), v = was;
    if (c->n_saved < RTL_NUMBER_OF(c->saved)) {
        c->saved[c->n_saved].gcc = in_gcc;
        c->saved[c->n_saved].reg = reg;
        c->saved[c->n_saved++].was = was;
    }
    W32(b, reg, was | 1u);
    for (ULONG i = 0; i < 2000 && ((v = R32(b, reg)) & 0x80000000u); i++)
        KeStallExecutionProcessor(10);
    if (v & 0x80000000u)
        Log("clock %s %04x stays off (%08x)", in_gcc ? "gcc" : "camcc", reg, v);
    return !(v & 0x80000000u);
}
static BOOLEAN rcg(struct cam *c, ULONG reg, ULONG cfg, BOOLEAN mnd)
{
    ULONG v = 0;
    W32(c->camcc, reg + 4, cfg);
    if (mnd) { W32(c->camcc, reg + 8, 0); W32(c->camcc, reg + 12, 0); W32(c->camcc, reg + 16, 0); }
    W32(c->camcc, reg, R32(c->camcc, reg) | 3u);
    for (ULONG i = 0; i < 500 && ((v = R32(c->camcc, reg)) & 1u); i++)
        KeStallExecutionProcessor(10);
    if (v & 1u)
        Log("clock source %04x: no update", reg);
    return !(v & 1u);
}

static BOOLEAN clocks_on(struct cam *c)
{
    const struct sensor *sn = c->sn;
    static const ULONG gcc_list[] = {0x040, 0x008, 0x018, 0x01C, 0x02C, 0x030};
    const ULONG cam_list[] = {0xC150, 0xC0F4, 0xC114, 0xC11C, sn->cci_branch, sn->mclk_branch, sn->timer_branch, sn->phy_branch,
                              0xC040, 0xC044, 0xC018, 0xC03C, 0xC034};
    BOOLEAN ok = TRUE;
    ULONG v;
    c->n_saved = 0;
    c->clocks = TRUE;
    for (ULONG i = 0; i < RTL_NUMBER_OF(gcc_list); i++) {
        BOOLEAN on = branch(c, TRUE, gcc_list[i]);
        ok &= on || i >= 2;
    }
    if (!ok)
        return FALSE;
    c->gdsc_was = R32(c->camcc, 0xC144);
    c->pll_was = R32(c->camcc, CAMCC_PLL0_OFF + PLL_MODE_OFF);
    W32(c->camcc, 0xC144, c->gdsc_was & ~1u);
    if (!PollSetMask(c->camcc, 0xC148, 0x10000u, 50000, &v)) {
        Log("camera power domain does not come up (%08x)", v);
        return FALSE;
    }
    if (!EnableCamCcPll0(c->camcc))
        return FALSE;
    /* 2 = 600 MHz, 3 = 400 MHz output of PLL0, 0 = the 19.2 MHz crystal; divider coded 2n-1 */
    ok &= rcg(c, 0xC154, 0, FALSE);                    /* xo */
    ok &= rcg(c, 0x7058, (2u << 8) | 14u, TRUE);       /* slow_ahb 80 MHz */
    ok &= rcg(c, 0xC0F8, 3u << 8, FALSE);              /* camnoc 400 MHz */
    ok &= rcg(c, sn->cci_rcg, 0, TRUE);
    ok &= rcg(c, sn->mclk_rcg, 0, TRUE);
    ok &= rcg(c, 0xA068, 3u << 8, FALSE);              /* cphy_rx 400 MHz */
    ok &= rcg(c, sn->timer_rcg, (2u << 8) | 3u, FALSE); /* 300 MHz */
    ok &= rcg(c, 0xC000, 3u << 8, FALSE);              /* ife_lite */
    ok &= rcg(c, 0xC01C, 3u << 8, FALSE);              /* ife_lite_csid */
    for (ULONG i = 0; i < RTL_NUMBER_OF(cam_list); i++)
        ok &= branch(c, FALSE, cam_list[i]);
    return ok;
}

static void clocks_off(struct cam *c)
{
    if (!c->clocks)
        return;
    BOOLEAN domain = FALSE;
    while (c->n_saved) {
        BOOLEAN in_gcc = c->saved[--c->n_saved].gcc;
        if (in_gcc && !domain) { /* all camcc branches are back: now PLL0 and the power domain, if they were off before */
            domain = TRUE;
            if (!(c->pll_was & PLL_OUTCTRL)) {
                W32(c->camcc, 0xC0F8 + 4, 0); W32(c->camcc, 0xC0F8, R32(c->camcc, 0xC0F8) | 1u);
                W32(c->camcc, 0x7058 + 4, 0); W32(c->camcc, 0x7058, R32(c->camcc, 0x7058) | 1u);
                KeStallExecutionProcessor(50);
                W32(c->camcc, PLL_MODE_OFF, R32(c->camcc, PLL_MODE_OFF) & ~PLL_OUTCTRL);
                W32(c->camcc, PLL_USER_CTL_OFF, R32(c->camcc, PLL_USER_CTL_OFF) & ~PLL_OUT_MASK);
                W32(c->camcc, PLL_OPMODE_OFF, PLL_STANDBY);
                W32(c->camcc, PLL_MODE_OFF, R32(c->camcc, PLL_MODE_OFF) & ~PLL_RESET_N);
            }
            if (c->gdsc_was & 1u)
                W32(c->camcc, 0xC144, R32(c->camcc, 0xC144) | 1u);
        }
        W32(in_gcc ? c->gcc : c->camcc, c->saved[c->n_saved].reg, c->saved[c->n_saved].was);
    }
    c->clocks = FALSE;
}

static BOOLEAN sensor_setup(volatile UCHAR *cci, const struct sensor *sn)
{
    if (sn == &sensor_rear) {
        const struct reg *t[2] = {ov13_init, ov13_4208x3120};
        const ULONG n[2] = {RTL_NUMBER_OF(ov13_init), RTL_NUMBER_OF(ov13_4208x3120)};
        for (ULONG k = 0; k < 2; k++)
            for (ULONG i = 0; i < n[k]; i++) {
                if (!cci_write(cci, sn, t[k][i].a, t[k][i].v, 1))
                    return FALSE;
                if (t[k][i].a == 0x0103) /* software reset */
                    sleep_ms(5);
            }
    } else {
        const HI846_REG_ENTRY *t[3] = {g_hi846_init_2lane, g_mode_1632x1224_config, g_mode_1632x1224_mipi_2lane};
        const ULONG n[3] = {RTL_NUMBER_OF(g_hi846_init_2lane), RTL_NUMBER_OF(g_mode_1632x1224_config), RTL_NUMBER_OF(g_mode_1632x1224_mipi_2lane)};
        for (ULONG k = 0; k < 3; k++)
            for (ULONG i = 0; i < n[k]; i++)
                if (!cci_write(cci, sn, t[k][i].Reg, t[k][i].Val, 2))
                    return FALSE;
    }
    return TRUE;
}

static BOOLEAN sensor_stream(struct cam *c, BOOLEAN on)
{
    return cci_write(c->cci, c->sn, c->sn == &sensor_rear ? 0x0100 : 0x0A00, on, 1);
}

static void hw_exposure(struct cam *c)
{
    volatile UCHAR *cci = c->cci;
    const struct sensor *sn = c->sn;
    if (sn == &sensor_rear) {
        ULONG g = c->gain / 2; /* 0x80 = 1x */
        cci_write(cci, sn, 0x380e, c->vts, 2);
        cci_write(cci, sn, 0x3500, 0, 1);
        cci_write(cci, sn, 0x3501, c->exposure, 2);
        cci_write(cci, sn, 0x3508, g < 0x80 ? 0x80 : g > 0x7C0 ? 0x7C0 : g, 2);
    } else {
        ULONG g = c->gain / 16; /* gain = 1 + n / 16 */
        g = g < 16 ? 0 : g - 16;
        cci_write(cci, sn, 0x0006, c->vts, 2);
        cci_write(cci, sn, 0x0074, c->exposure, 2);
        cci_write(cci, sn, 0x0077, g > 240 ? 240 : g, 1);
    }
}

/* while streaming: as a group, so all of it takes effect on the same frame */
static void hw_exposure_group(struct cam *c)
{
    if (c->sn == &sensor_rear) {
        cci_write(c->cci, c->sn, 0x3208, 0x00, 1);
        hw_exposure(c);
        cci_write(c->cci, c->sn, 0x3208, 0x10, 1);
        cci_write(c->cci, c->sn, 0x3208, 0xa0, 1);
    } else {
        cci_write(c->cci, c->sn, 0x0046, 1, 1);
        hw_exposure(c);
        cci_write(c->cci, c->sn, 0x0046, 0, 1);
    }
}

static void hw_stop(struct cam *c)
{
    const struct sensor *sn = c->sn;
    if (c->streaming) {
        /* the writer takes "off" only at a frame start: switch it off while frames still come, then wait for one */
        wr(c->vfe, 0x1C00, 0);
        wr(c->vfe, 0x20, 1);
        wr(c->csid, 0x38, 1u << 12);
        wr(c->csid, 0x80, 1);
        for (ULONG i = 0; i < 20 && !(rd(c->csid, 0x30) & (1u << 12)); i++)
            sleep_ms(10);
        sleep_ms(40);
        sensor_stream(c, FALSE);
        sleep_ms(50);
        wr(c->csid, 0x200, 0);
        wr(c->csid, 0x104, 0);
        wr(c->csid, 0x10, 0x1E);
        sleep_ms(5);
        csiphy_stop(c->phy);
        wr(c->vfe, 0x0C, 2); /* the writer must not keep an address from this session */
        sleep_ms(5);
        c->streaming = FALSE;
    }
    if (c->smmu.Base)
        SmmuTeardownCamBypass(&c->smmu);
    if (c->powered) {
        pin_set(sn->reset_gpio, PIN_OUT, 0);
        sleep_ms(2);
        pin_set(sn->mclk_gpio, PIN_PARKED, 2);
        pin_set(sn->avdd_gpio, PIN_OUT, 0);
        PepVoteCameraRail(sn->dvdd, FALSE, 0, 0);
        PepVoteCameraRail("PPP_RESOURCE_ID_LDO1_C", FALSE, 0, 0);
        pin_set(sn->sda_gpio, PIN_PARKED, 2);
        pin_set(sn->sda_gpio + 1, PIN_PARKED, 2);
        c->powered = FALSE;
    }
    if (c->vfe) UnmapPhys((PUCHAR)c->vfe, 0x2200);
    if (c->phy) UnmapPhys((PUCHAR)c->phy, 0x1000);
    if (c->cci) UnmapPhys((PUCHAR)c->cci, 0x1000);
    c->vfe = c->csid = c->phy = c->cci = NULL;
    if (c->gcc && c->camcc)
        clocks_off(c);
    UnmapPhys(c->camcc, 0x10000);
    UnmapPhys(c->gcc, 0x1000);
    c->gcc = c->camcc = NULL;
    Log("stop: everything off");
}

/* the receiver and memory writer for buffer 0, sensor still silent */
static void receiver_start(struct cam *c)
{
    const struct sensor *sn = c->sn;
    volatile UCHAR *vfe = c->vfe, *csid = c->csid;
    const ULONG stride = LINE_STRIDE(sn->width);
    wr(csid, 0x74, 0);
    wr(csid, 0x24, 0);
    wr(csid, 0x34, 0);
    wr(csid, 0x10, 0x1E);
    sleep_ms(5);
    wr(vfe, 0x0C, 2);
    sleep_ms(10);
    wr(vfe, 0x1A08, 0x03FFFFFF);
    wr(vfe, 0x1ADC, 0);
    wr(vfe, 0x1C08, stride * sn->height);
    wr(vfe, 0x1C64, 0xF);
    wr(vfe, 0x1C0C, 0xFFFF);
    wr(vfe, 0x1C14, stride);
    wr(vfe, 0x1C18, 0);
    wr(vfe, 0x1C38, 0);
    wr(vfe, 0x1C3C, 1);
    wr(vfe, 0x1C30, 0);
    wr(vfe, 0x1C34, 1);
    wr(vfe, 0x1C04, c->iova[0]);
    wr(vfe, 0x1C00, (1u << 16) | 1);
    wr(vfe, 0x20, 1);
    /* RDI0: virtual channel 0, data type RAW10, payload dumped as is */
    wr(csid, 0x200, (0x2Bu << 16) | (0xFu << 12) | (1u << 2) | 3u);
    wr(csid, 0x204, 2);
    wr(csid, 0x210, 1);
    wr(csid, 0x20C, 0);
    wr(csid, 0x218, 1);
    wr(csid, 0x214, 0);
    wr(csid, 0x228, 1);
    wr(csid, 0x224, 0);
    wr(csid, 0x230, 1);
    wr(csid, 0x22C, 0);
    wr(csid, 0x100, (sn->lanes - 1u) | (sn->lane_order << 4) | (sn->phy_number << 20));
    wr(csid, 0x104, (1u << 6) | 1u);
    wr(csid, 0x10, 0x1E); /* the input choice takes effect with a hardware reset */
    sleep_ms(5);
    wr(csid, 0x78, 1);
    wr(csid, 0x28, 0x0FFFFFFF);
    wr(csid, 0x38, 0x7FFFFFFF);
    wr(csid, 0x80, 1);
    wr(csid, 0x24, 0xFFFFFFFF); /* status bits only, the interrupt itself is not connected */
    wr(csid, 0x34, 0xFFFFFFFF);
    wr(csid, 0x208, 0);
    wr(csid, 0x200, rd(csid, 0x200) | 0x80000000u);
    wr(csid, 0x208, 1); /* start at a frame boundary: after the path is on */
    csiphy_start(c->phy, sn->lanes, c->settle);
    wr(vfe, 0x20, 1);
}

/* powers the sensor and starts the stream into buffer 0; on failure everything is off again */
static BOOLEAN hw_start(struct cam *c)
{
    const struct sensor *sn = c->sn;
    ULONG id = 0;
    if (!c->buf[0] || !c->buf[1])
        return FALSE;
    c->gcc = MapPhys(GCC_CAM_PA, 0x1000);
    c->camcc = MapPhys(CAMCC_PA, 0x10000);
    if (!c->gcc || !c->camcc || !clocks_on(c))
        goto fail;
    c->cci = map(sn->cci, 0x1000, FALSE);
    c->phy = map(sn->phy, 0x1000, FALSE);
    c->vfe = map(VFE_PHYS, 0x2200, FALSE);
    if (!c->cci || !c->phy || !c->vfe)
        goto fail;
    c->csid = c->vfe + 0x200;
    SmmuSetupCamBypass(&c->smmu, 0);
    pin_set(sn->reset_gpio, PIN_OUT, 0);
    c->powered = TRUE;
    pin_set(sn->avdd_gpio, PIN_OUT, 1);
    if (!NT_SUCCESS(PepVoteCameraRail("PPP_RESOURCE_ID_LDO1_C", TRUE, 1800000, 7)) ||
        !NT_SUCCESS(PepVoteCameraRail(sn->dvdd, TRUE, 1200000, 7)))
        goto fail;
    sleep_ms(5);
    pin_set(sn->mclk_gpio, PIN_FUNC1(0), 2);
    pin_set(sn->sda_gpio, PIN_FUNC1(3), 2); /* pull-up */
    pin_set(sn->sda_gpio + 1, PIN_FUNC1(3), 2);
    sleep_ms(5);
    pin_set(sn->reset_gpio, PIN_OUT, 1);
    sleep_ms(10);
    cci_setup(c->cci, sn->bus);
    if (!cci_read(c->cci, sn, sn->id_reg, sn->id_len, &id)) {
        Log("start: the %s does not answer", sn->name);
        goto fail;
    }
    Log("start: sensor id %x (%s)", id, sn->name);
    if (id != sn->id || !sensor_setup(c->cci, sn))
        goto fail;
    hw_exposure(c);
    c->settle = sn->settle;
    receiver_start(c);
    c->streaming = TRUE;
    if (!sensor_stream(c, TRUE))
        goto fail;
    Log("start: streaming");
    return TRUE;
fail:
    hw_stop(c);
    return FALSE;
}

#define RDI_SOF (1u << 12)
#define RX_ERRORS 0x0FFFF800u /* above the lanes' start/end bits */
static void hw_clear_sof(struct cam *c)
{
    wr(c->csid, 0x38, RDI_SOF);
    wr(c->csid, 0x80, 1);
}
/* receiver errors since the last call */
static ULONG hw_errors(struct cam *c)
{
    ULONG v = rd(c->csid, 0x20);
    wr(c->csid, 0x28, v);
    wr(c->csid, 0x80, 1);
    return v;
}

/* the next frame start; FALSE if none came in 600 ms or the caller wants to stop */
static BOOLEAN hw_wait_sof(struct cam *c, PKEVENT stop)
{
    LARGE_INTEGER t;
    t.QuadPart = -10000LL; /* 1 ms */
    ULONGLONG end = KeQueryInterruptTime() + 6000000ull;
    while (KeQueryInterruptTime() < end) {
        if (rd(c->csid, 0x30) & RDI_SOF)
            return TRUE;
        if (KeWaitForSingleObject(stop, Executive, KernelMode, FALSE, &t) == STATUS_SUCCESS)
            return FALSE;
    }
    Log("no frame start (rx %08x, packets %u, phy %02x %02x %02x %02x)", rd(c->csid, 0x20), rd(c->csid, 0x160), rd(c->phy, 0x8B0), rd(c->phy, 0x8B4),
        rd(c->phy, 0x8B8), rd(c->phy, 0x8BC));
    return FALSE;
}

/* no frames: try the other receiver settle times */
static BOOLEAN hw_try_settle(struct cam *c, PKEVENT stop)
{
    static const UCHAR other[] = {29, 24, 14, 34, 10};
    for (ULONG i = 0; i < RTL_NUMBER_OF(other); i++) {
        c->settle = other[i];
        sensor_stream(c, FALSE);
        sleep_ms(50);
        csiphy_stop(c->phy);
        receiver_start(c);
        sensor_stream(c, TRUE);
        hw_clear_sof(c);
        BOOLEAN ok = hw_wait_sof(c, stop);
        Log("settle %u: %s", c->settle, ok ? "frames" : "nothing");
        if (ok)
            return TRUE;
        if (KeReadStateEvent(stop))
            break;
    }
    return FALSE;
}

/* the writer takes the address at the next frame start */
static void hw_set_buffer(struct cam *c, ULONG i)
{
    wr(c->vfe, 0x1C04, c->iova[i]);
    wr(c->vfe, 0x20, 1);
}
