/*
 * pipapwr.c - Xiaomi Pad 6 (pipa) radio power: QCA6390 enable lines + BT UART pins.
 * Binds to ACPI\PIPA6390 (\_SB.WPWR, appended by make_pipa_k.py --pipa-wpwr).
 *
 * From pipa-mainline sm8250-xiaomi-pipa.dts (qca6390-pmu):
 *   wlan-enable-gpios = <&tlmm 20 GPIO_ACTIVE_HIGH>;  bt-enable-gpios = <&tlmm 21 GPIO_ACTIVE_HIGH>;
 *   pinctrl: function gpio, drive-strength 16, bias-pull-up.
 * uart6 (BT HCI, QUP0 SE6 @0x998000): gpio16-19 function qup6.
 * PMU supply rails (S4A/S5A/S6A/S8C, L16A) are expected on from boot; not voted here.
 * Stage 2 (BT): Qualcomm's qcuart cannot open uart6 here (its clock comes from a qcpep-private P-state
 * interface our PEP lacks: open -> STATUS_DEVICE_NOT_READY). So after power-on this driver drives the
 * GENI UART itself in polled FIFO mode (Linux qcom_geni_serial.c / qcom-geni-se.c): votes
 * gcc_qupv3_wrap0_s6_clk (GCC 0x152008 bit 16), 115200 8N1, sends H4 HCI_Reset and the QCA version
 * request (btqca.c EDL_PATCH_VER_REQ 0x19 via opcode 0xFC00) and logs the reply bytes.
 * TLMM north tile 0x0F900000, ctl = 0x1000*pin: [1:0] pull, [5:2] func, [8:6] drive, [9] OE; io: [0] in, [1] out.
 */
#include <ntddk.h>
#include <wdf.h>
#include <ntstrsafe.h>
#include <bthxddi.h>

#define LOG(fmt, ...) DbgPrintEx(DPFLTR_IHVDRIVER_ID, DPFLTR_ERROR_LEVEL, "pipapwr: " fmt "\n", __VA_ARGS__)
#define TLMM_NORTH 0x0F900000ull
#define PULL_UP    3u
#define DRV_16MA   7u

DRIVER_INITIALIZE DriverEntry;
EVT_WDF_DRIVER_DEVICE_ADD PwrDeviceAdd;
EVT_WDF_DEVICE_D0_ENTRY PwrD0Entry;

static PUCHAR Map(ULONG pin)
{
    PHYSICAL_ADDRESS a; a.QuadPart = TLMM_NORTH + 0x1000ull * pin;
    return (PUCHAR)MmMapIoSpaceEx(a, 0x1000, PAGE_READWRITE | PAGE_NOCACHE);
}
static VOID Show(PCSTR n, ULONG pin)
{
    PUCHAR p = Map(pin); if (!p) return;
    LOG("gpio%lu (%s) ctl=%08X io=%08X", pin, n, READ_REGISTER_ULONG((volatile ULONG *)p), READ_REGISTER_ULONG((volatile ULONG *)(p + 4)));
    MmUnmapIoSpace(p, 0x1000);
}
static VOID SetFunc(ULONG pin, ULONG func, ULONG pull, ULONG drv)
{
    PUCHAR p = Map(pin); if (!p) return;
    WRITE_REGISTER_ULONG((volatile ULONG *)p, pull | (func << 2) | (drv << 6));
    MmUnmapIoSpace(p, 0x1000);
}
static VOID SetOut(ULONG pin, ULONG v)
{
    PUCHAR p = Map(pin); if (!p) return;
    WRITE_REGISTER_ULONG((volatile ULONG *)(p + 4), v ? 2u : 0u);
    WRITE_REGISTER_ULONG((volatile ULONG *)p, PULL_UP | (0u << 2) | (DRV_16MA << 6) | (1u << 9));
    MmUnmapIoSpace(p, 0x1000);
}


/* ---------------- GENI UART (QUP0 SE6 @0x998000) polled probe ---------------- */
#define SE6_BASE        0x00998000ull
#define QUP0_WRAP       0x009C0000ull
#define GCC_VOTE_PAGE   0x00152000ull
#define GCC_RCG_PAGE    0x00117000ull
#define R(o)            READ_REGISTER_ULONG((volatile ULONG *)(se + (o)))
#define W(o, v)         WRITE_REGISTER_ULONG((volatile ULONG *)(se + (o)), (v))
#define GENI_FORCE_DEFAULT_REG 0x20
#define GENI_OUTPUT_CTRL 0x24
#define GENI_CGC_CTRL   0x28
#define SE_GENI_STATUS  0x40
#define GENI_SER_M_CLK_CFG 0x48
#define GENI_SER_S_CLK_CFG 0x4c
#define GENI_FW_REVISION_RO 0x68
#define SE_GENI_CLK_SEL 0x7c
#define SE_UART_LOOPBACK_CFG 0x22c
#define SE_GENI_DMA_MODE_EN 0x258
#define SE_UART_TX_TRANS_CFG 0x25c
#define SE_GENI_TX_PACKING_CFG0 0x260
#define SE_GENI_TX_PACKING_CFG1 0x264
#define SE_UART_TX_WORD_LEN 0x268
#define SE_UART_TX_STOP_BIT_LEN 0x26c
#define SE_UART_TX_TRANS_LEN 0x270
#define SE_UART_RX_TRANS_CFG 0x280
#define SE_GENI_RX_PACKING_CFG0 0x284
#define SE_GENI_RX_PACKING_CFG1 0x288
#define SE_UART_RX_WORD_LEN 0x28c
#define SE_UART_RX_STALE_CNT 0x294
#define SE_UART_TX_PARITY_CFG 0x2a4
#define SE_UART_RX_PARITY_CFG 0x2a8
#define SE_UART_MANUAL_RFR 0x2ac
#define SE_GENI_M_CMD0  0x600
#define SE_GENI_M_CMD_CTRL_REG 0x604
#define SE_GENI_M_IRQ_STATUS 0x610
#define SE_GENI_M_IRQ_EN 0x614
#define SE_GENI_M_IRQ_CLEAR 0x618
#define SE_GENI_S_CMD0  0x630
#define SE_GENI_S_CMD_CTRL_REG 0x634
#define SE_GENI_S_IRQ_STATUS 0x640
#define SE_GENI_S_IRQ_EN 0x644
#define SE_GENI_S_IRQ_CLEAR 0x648
#define SE_GENI_TX_FIFOn 0x700
#define SE_GENI_RX_FIFOn 0x780
#define SE_GENI_TX_FIFO_STATUS 0x800
#define SE_GENI_RX_FIFO_STATUS 0x804
#define SE_GENI_RX_WATERMARK_REG 0x810
#define SE_GENI_RX_RFR_WATERMARK_REG 0x814
#define SE_GENI_IOS     0x908
#define SE_GSI_EVENT_EN 0xe18
#define SE_IRQ_EN       0xe1c
#define SE_HW_PARAM_1   0xe28
#define SE_DMA_GENERAL_CFG 0xe30

static BOOLEAN g_verbose = FALSE;
static UCHAR g_nvmBaud;   /* QCA baud code written into the NVM HCI tag: 0 = 115200, 0x0E = 3000000 */

static PUCHAR MapPhys(ULONGLONG pa, SIZE_T len)
{
    PHYSICAL_ADDRESS a; a.QuadPart = (LONGLONG)pa;
    return (PUCHAR)MmMapIoSpaceEx(a, len, PAGE_READWRITE | PAGE_NOCACHE);
}

/* ---------------- apps SMMU: map PCIe0 stream IDs (QCA6390 Wi-Fi DMA) ----------------
 * pipa UEFI leaves no SMR for PCIe0 (SID 0x1c00 root port, 0x1c01 bus1 dev0) and sCR0.USFCFG=1,
 * so card DMA faults and the card then stalls the CPU on the next MMIO read.
 * Same sequence as U-Boot drivers/iommu/qcom-hyp-smmu.c (EL1 under QHEE): take a free context bank,
 * CBAR = S1_TRANS_S2_BYPASS VMID 0, SCTLR without M (no translation), then SMR = SID|VALID and
 * S2CR = TRANS->cb. Never S2CR BYPASS (hypervisor). Only plain 32-bit stores (QHEE emulates them). */
#define SMMU_BASE   0x15000000ull
#define SMMU_SIZE   0x100000
static ULONG SR(PUCHAR b, ULONG o) { return READ_REGISTER_ULONG((volatile ULONG *)(b + o)); }
static VOID  SW(PUCHAR b, ULONG o, ULONG v) { WRITE_REGISTER_ULONG((volatile ULONG *)(b + o), v); }
static VOID SmmuMapPcie(VOID)
{
    static const ULONG sids[] = { 0x1c01, 0x1c00 };
    PUCHAR b = MapPhys(SMMU_BASE, SMMU_SIZE);
    ULONG idr0, idr1, nsmr, ncb, pg, cbOff, i, k, cb = 0xFFFFFFFF;
    if (!b) { LOG("smmu: map failed"); return; }
    idr0 = SR(b, 0x20); idr1 = SR(b, 0x24);
    nsmr = idr0 & 0xFF; ncb = idr1 & 0xFF; pg = (idr1 & 0x80000000u) ? 0x10000 : 0x1000;
    cbOff = pg * (1u << (((idr1 >> 28) & 7) + 1));
    LOG("smmu: scr0=%08X idr0=%08X idr1=%08X nsmr=%u ncb=%u cb@+%X", SR(b, 0), idr0, idr1, nsmr, ncb, cbOff);
    if (cbOff + ncb * pg > SMMU_SIZE || nsmr > 128) { LOG("smmu: unexpected layout, skip"); goto out; }
    /* already mapped? reuse its context bank */
    for (i = 0; i < nsmr; i++) {
        ULONG smr = SR(b, 0x800 + 4 * i);
        if ((smr & 0x80000000u) && (smr & 0x7FFF) == sids[0]) { LOG("smmu: sid %X already in smr%u s2cr=%08X", sids[0], i, SR(b, 0xC00 + 4 * i)); goto out; }
    }
    /* free context bank: CBAR == 0 (S2_TRANS, VMID 0, never configured) and not referenced by any S2CR */
    for (i = 0; i < ncb && cb == 0xFFFFFFFF; i++) {
        BOOLEAN used = FALSE;
        if (SR(b, pg + 4 * i) != 0) continue;
        for (k = 0; k < nsmr; k++)
            if ((SR(b, 0x800 + 4 * k) & 0x80000000u) && ((SR(b, 0xC00 + 4 * k) >> 16) & 3) == 0 && (SR(b, 0xC00 + 4 * k) & 0xFF) == i) used = TRUE;
        if (!used) cb = i;
    }
    if (cb == 0xFFFFFFFF) { LOG("smmu: no free context bank"); goto out; }
    {
        PUCHAR c = b + cbOff + cb * pg;
        LOG("smmu: using cb%u (cbar=%08X sctlr=%08X)", cb, SR(b, pg + 4 * cb), SR(c, 0));
        SW(b, pg + 4 * cb, 0x0001F000);            /* CBAR: S1_TRANS_S2_BYPASS, VMID 0 (same as CB0-5) */
        SW(b, pg + 0x800 + 4 * cb, 1);             /* CBA2R: VA64 */
        SW(c, 0x20, 0); SW(c, 0x24, 0); SW(c, 0x28, 0); SW(c, 0x2C, 0);   /* TTBR0/1 */
        SW(c, 0x30, 0); SW(c, 0x38, 0); SW(c, 0x3C, 0);                    /* TCR, MAIR0/1 */
        SW(c, 0x00, 0xE0);                         /* SCTLR: CFRE|CFIE|CFCFG, M=0 */
        KeMemoryBarrier();
        LOG("smmu: cb%u cbar=%08X cba2r=%08X sctlr=%08X", cb, SR(b, pg + 4 * cb), SR(b, pg + 0x800 + 4 * cb), SR(c, 0));
    }
    for (k = 0; k < sizeof(sids) / sizeof(sids[0]); k++) {
        for (i = 0; i < nsmr; i++) if (!(SR(b, 0x800 + 4 * i) & 0x80000000u)) break;
        if (i == nsmr) { LOG("smmu: no free smr"); break; }
        SW(b, 0x800 + 4 * i, 0x80000000u | sids[k]);   /* SMR: valid, mask 0 */
        SW(b, 0xC00 + 4 * i, cb);                      /* S2CR: TRANS -> cb */
        KeMemoryBarrier();
        LOG("smmu: sid %X -> smr%u=%08X s2cr=%08X", sids[k], i, SR(b, 0x800 + 4 * i), SR(b, 0xC00 + 4 * i));
    }
out:
    MmUnmapIoSpace(b, SMMU_SIZE);
}

/* ---------------- SPMI (PMIC arbiter v5) read-only probe ----------------
 * Battery gauge (PM8150B FG gen4, SID 2 @0x4000), charger (@0x1000) and Type-C/VBUS live behind SPMI.
 * Same sequence as Linux drivers/spmi/spmi-pmic-arb.c v5: find APID for PPID (sid<<8 | addr>>8) in
 * core+0x900+4*apid, then use the EE0 observer channel obsrvr + 0x80*apid: CMD = (READ=15)<<27 |
 * (addr&0xff)<<4 | (len-1); poll STATUS bit0; data in RDATA0. Observer reads only, no writes. */
#define SPMI_CORE   0x0c440000ull
#define SPMI_CORE_SZ 0x1100
#define SPMI_OBS    0x0e600000ull
#define SPMI_OBS_SZ 0x10000
static PUCHAR g_spmiCore, g_spmiObs;
static LONG SpmiApid(USHORT ppid)
{
    ULONG n, v, found = 0xFFFF;
    for (n = 0; 0x900 + 4 * n < SPMI_CORE_SZ; n++) {
        v = SR(g_spmiCore, 0x900 + 4 * n);
        if (v && ((v >> 8) & 0xFFF) == ppid) { found = n; break; }   /* first mapping: observer reads are per-EE, any APID works */
    }
    return found == 0xFFFF ? -1 : (LONG)found;
}
static NTSTATUS SpmiRead(UCHAR sid, USHORT addr, UCHAR *buf, ULONG len)
{
    LONG apid = SpmiApid((USHORT)((sid << 8) | (addr >> 8)));
    ULONG off, st = 0, i, d, t;
    if (apid < 0 || len < 1 || len > 4) return STATUS_NOT_FOUND;
    off = 0x80 * (ULONG)apid;
    SW(g_spmiObs, off + 0x00, (15u << 27) | ((addr & 0xFFu) << 4) | (len - 1));
    for (t = 0; t < 1000; t++) { st = SR(g_spmiObs, off + 0x08); if (st) break; KeStallExecutionProcessor(1); }
    if (!(st & 1) || (st & 0xE)) return STATUS_IO_DEVICE_ERROR;
    d = SR(g_spmiObs, off + 0x18);
    for (i = 0; i < len; i++) buf[i] = (UCHAR)(d >> (8 * i));
    return STATUS_SUCCESS;
}
static VOID SpmiProbe(VOID)
{
    static const struct { UCHAR sid; USHORT addr; UCHAR len; PCSTR name; } r[] = {
        { 2, 0x4009, 2, "fg msoc" }, { 2, 0x41A0, 2, "fg vbat" }, { 2, 0x41A2, 2, "fg ibat" },
        { 2, 0x4288, 2, "fg temp" }, { 2, 0x1006, 1, "chg status1" }, { 2, 0x110B, 1, "chg powerpath" },
        { 2, 0x1104, 1, "dcdc/otg sts" }, { 2, 0x1506, 1, "typec misc" }, { 0, 0x0104, 1, "pm8150 rev" },
        /* 12 Dec: why did the last reset happen?  PMIC5 PON (pm8150 PON_PBS 0x0800): pon reason 1/2,
         * warm reset reason 1/2, poff reason 1/2, fault reason 1/2, s3 reset reason */
        { 0, 0x08C0, 2, "pon reason" }, { 0, 0x08C2, 2, "warm rst reason" }, { 0, 0x08C5, 2, "poff reason" },
        { 0, 0x08C8, 2, "fault reason" }, { 0, 0x08CA, 1, "s3 rst reason" }, { 0, 0x0808, 2, "pon gen1 8" },
        { 0, 0x080A, 2, "warm gen1 A" }, { 0, 0x080C, 2, "poff gen1 C" },
    };
    UCHAR b[4]; ULONG i; NTSTATUS st;
    if (!g_spmiCore) g_spmiCore = MapPhys(SPMI_CORE, SPMI_CORE_SZ);
    if (!g_spmiObs)  g_spmiObs  = MapPhys(SPMI_OBS, SPMI_OBS_SZ);
    if (!g_spmiCore || !g_spmiObs) { LOG("spmi: map failed"); return; }
    LOG("spmi: arb version %08X", SR(g_spmiCore, 0));
    for (i = 0; i < RTL_NUMBER_OF(r); i++) {
        RtlZeroMemory(b, sizeof(b));
        st = SpmiRead(r[i].sid, r[i].addr, b, r[i].len);
        LOG("spmi: %-14s sid%u %04X apid %ld st %lX = %02X %02X", r[i].name, r[i].sid, r[i].addr,
            SpmiApid((USHORT)((r[i].sid << 8) | (r[i].addr >> 8))), st, b[0], b[1]);
    }
    if (SpmiRead(2, 0x4009, b, 2) == 0) LOG("spmi: battery ~%u%%", (ULONG)(((b[0] < b[1] ? b[0] : b[1]) - 1) * 98 / 253 + 1));
    if (SpmiRead(2, 0x41A0, b, 2) == 0) LOG("spmi: vbat %u mV", (ULONG)(((ULONGLONG)(b[1] << 8 | b[0]) * 122070) / 1000000));
    if (SpmiRead(2, 0x41A2, b, 2) == 0) LOG("spmi: ibat %ld mA (neg = charging)", (LONG)(((LONGLONG)(SHORT)(b[1] << 8 | b[0]) * 488281) / 1000000));
}

/* ---------------- GPU power probe (opt-in: \SystemRoot\pipa_gpuprobe.flag) ----------------
 * qcsmmu8250 froze the boot on MMU1 = Adreno SMMU @0x3DA0000, probably because the GPU CX domain was
 * off. Turn on what Linux enables for adreno_smmu (gcc-sm8250.c / gpucc-sm8250.c) step by step, logging
 * before each access so a hang shows exactly where. Only runs if the flag file exists (phase10 places it). */
#define GCC_BASE    0x00100000ull
#define GPUCC_BASE  0x03D90000ull
#define GPUSMMU     0x03DA0000ull
static BOOLEAN FileExists(PCWSTR path)
{
    UNICODE_STRING u; OBJECT_ATTRIBUTES oa; IO_STATUS_BLOCK io; HANDLE h; NTSTATUS st;
    RtlInitUnicodeString(&u, path);
    InitializeObjectAttributes(&oa, &u, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    st = ZwOpenFile(&h, FILE_READ_ATTRIBUTES | SYNCHRONIZE, &oa, &io, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, FILE_SYNCHRONOUS_IO_NONALERT);
    if (NT_SUCCESS(st)) ZwClose(h);
    return NT_SUCCESS(st);
}
static VOID GcSet(PUCHAR b, ULONG o, ULONG bits, PCSTR n)
{
    ULONG v = SR(b, o);
    SW(b, o, v | bits);
    KeStallExecutionProcessor(10);
    LOG("gpu: %s [%05X] %08X -> %08X", n, o, v, SR(b, o));
}
static VOID GpuProbe(VOID)
{
    PUCHAR gcc, gcc52, gpucc, smmu; ULONG t, v;
    if (!FileExists(L"\\SystemRoot\\pipa_gpuprobe.flag")) { LOG("gpu: probe off (no flag)"); return; }
    gcc = MapPhys(GCC_BASE + 0x71000, 0x1000);
    gcc52 = MapPhys(GCC_BASE + 0x52000, 0x1000);
    gpucc = MapPhys(GPUCC_BASE, 0x9000);
    smmu = MapPhys(GPUSMMU, 0x10000);
    if (!gcc || !gcc52 || !gpucc || !smmu) { LOG("gpu: map failed"); return; }
    LOG("gpu: step1 GCC branches");
    GcSet(gcc, 0x004, 1, "gcc_gpu_cfg_ahb_clk");
    GcSet(gcc52, 0x000, (1u << 15) | (1u << 16), "gcc_gpu_gpll0(_div)_clk_src votes");
    GcSet(gcc, 0x00C, 1, "gcc_gpu_memnoc_gfx_clk");
    GcSet(gcc, 0x018, 1, "gcc_gpu_snoc_dvm_gfx_clk");
    LOG("gpu: step2 read GPUCC (needs cfg_ahb)");
    LOG("gpu: cx_gdscr=%08X gx_gdscr=%08X hw_ctrl=%08X", SR(gpucc, 0x106C), SR(gpucc, 0x100C), SR(gpucc, 0x1540));
    LOG("gpu: step3 GPUCC branches");
    GcSet(gpucc, 0x1078, 1, "gpu_cc_ahb_clk");
    GcSet(gpucc, 0x109C, 1, "gpu_cc_cxo_clk");
    LOG("gpu: step4 CX GDSC on");
    v = SR(gpucc, 0x106C);
    SW(gpucc, 0x106C, v & ~1u);   /* clear SW_COLLAPSE */
    for (t = 0; t < 1000 && !(SR(gpucc, 0x1540) & 0x80000000u); t++) KeStallExecutionProcessor(10);
    LOG("gpu: cx_gdscr %08X -> %08X hw_ctrl=%08X after %lu0 us", v, SR(gpucc, 0x106C), SR(gpucc, 0x1540), t);
    GcSet(gpucc, 0x5000, 1, "gpu_cc_hlos1_vote_gpu_smmu_clk");
    LOG("gpu: step5 read Adreno SMMU");
    LOG("gpu: smmu sCR0=%08X IDR0=%08X IDR1=%08X", SR(smmu, 0x0), SR(smmu, 0x20), SR(smmu, 0x24));
    LOG("gpu: probe done - SMMU readable");
    MmUnmapIoSpace(gcc, 0x1000); MmUnmapIoSpace(gcc52, 0x1000); MmUnmapIoSpace(gpucc, 0x9000); MmUnmapIoSpace(smmu, 0x10000);
}

static VOID MsSleep(ULONG ms) { LARGE_INTEGER t; t.QuadPart = -10000LL * ms; KeDelayExecutionThread(KernelMode, FALSE, &t); }

static VOID UartSetup(PUCHAR se, ULONG div)
{
    ULONG v;
    /* stop anything running on either sequencer */
    if (R(SE_GENI_STATUS) & (1u << 12)) { W(SE_GENI_S_CMD_CTRL_REG, 1u << 1); KeStallExecutionProcessor(1000); }
    if (R(SE_GENI_STATUS) & 1u)         { W(SE_GENI_M_CMD_CTRL_REG, 1u << 1); KeStallExecutionProcessor(1000); }
    /* geni_se_init(): irq clear, io init, fifo mode */
    W(SE_GSI_EVENT_EN, 0); W(SE_GENI_M_IRQ_CLEAR, 0xFFFFFFFF); W(SE_GENI_S_IRQ_CLEAR, 0xFFFFFFFF);
    W(GENI_CGC_CTRL, R(GENI_CGC_CTRL) | 0x7F);
    W(SE_DMA_GENERAL_CFG, R(SE_DMA_GENERAL_CFG) | 0xF);
    W(GENI_OUTPUT_CTRL, 0x7F);
    W(GENI_FORCE_DEFAULT_REG, 1);
    W(SE_IRQ_EN, R(SE_IRQ_EN) | 0xC);           /* GENI M/S irq to the top level ... */
    W(SE_GENI_M_IRQ_EN, 0); W(SE_GENI_S_IRQ_EN, 0);  /* ... but nothing enabled while we poll */
    W(SE_GENI_DMA_MODE_EN, R(SE_GENI_DMA_MODE_EN) & ~1u);
    /* packing: 8 bit words, 4 per FIFO entry, lsb first (values from geni_se_config_packing) */
    W(SE_GENI_TX_PACKING_CFG0, 0x4380E); W(SE_GENI_TX_PACKING_CFG1, 0xC3E0E);
    W(SE_GENI_RX_PACKING_CFG0, 0x4380E); W(SE_GENI_RX_PACKING_CFG1, 0xC3E0E);
    v = (R(SE_HW_PARAM_1) >> 16) & 0x3F; if (v < 4) v = 16;
    W(SE_GENI_RX_WATERMARK_REG, 2); W(SE_GENI_RX_RFR_WATERMARK_REG, v - 2);
    W(SE_UART_RX_STALE_CNT, 10 * 16);
    /* termios: 8N1, ignore CTS for the probe, RFR automatic */
    W(SE_UART_LOOPBACK_CFG, 0);
    W(SE_UART_TX_TRANS_CFG, (R(SE_UART_TX_TRANS_CFG) & ~1u) | (1u << 1));
    W(SE_UART_RX_TRANS_CFG, R(SE_UART_RX_TRANS_CFG) & ~(1u << 3));
    W(SE_UART_TX_PARITY_CFG, R(SE_UART_TX_PARITY_CFG) & ~1u);
    W(SE_UART_RX_PARITY_CFG, R(SE_UART_RX_PARITY_CFG) & ~1u);
    W(SE_UART_TX_WORD_LEN, 8); W(SE_UART_RX_WORD_LEN, 8); W(SE_UART_TX_STOP_BIT_LEN, 0);
    W(SE_UART_MANUAL_RFR, 0);
    W(SE_GENI_CLK_SEL, 0);
    W(GENI_SER_M_CLK_CFG, 1u | (div << 4)); W(GENI_SER_S_CLK_CFG, 1u | (div << 4));
    /* start the receiver */
    W(SE_GENI_S_CMD0, 1u << 27);
}

static VOID UartTx(PUCHAR se, const UCHAR *b, ULONG n)
{
    ULONG i, w, t;
    W(SE_GENI_M_IRQ_CLEAR, 0xFFFFFFFF);
    W(SE_UART_TX_TRANS_LEN, n);
    W(SE_GENI_M_CMD0, 1u << 27);
    for (i = 0; i < n; i += 4) {
        w = 0; for (t = 0; t < 4 && i + t < n; t++) w |= (ULONG)b[i + t] << (8 * t);
        for (t = 0; t < 20000 && (R(SE_GENI_TX_FIFO_STATUS) & 0x0FFFFFFF) >= 14; t++) KeStallExecutionProcessor(50);
        W(SE_GENI_TX_FIFOn, w);
    }
    for (t = 0; t < 20000 && !(R(SE_GENI_M_IRQ_STATUS) & 1u); t++) KeStallExecutionProcessor(100);
    if (g_verbose) LOG("tx %lu bytes m_irq=%08X status=%08X ios=%08X", n, R(SE_GENI_M_IRQ_STATUS), R(SE_GENI_STATUS), R(SE_GENI_IOS));
    if (!(R(SE_GENI_M_IRQ_STATUS) & 1u)) { W(SE_GENI_M_CMD_CTRL_REG, 1u << 2); KeStallExecutionProcessor(1000); }
    W(SE_GENI_M_IRQ_CLEAR, 0xFFFFFFFF);
}

static ULONG UartRx(PUCHAR se, UCHAR *out, ULONG cap, ULONG ms)
{
    ULONG got = 0, el, st, wc, i, k, nb, w;
    for (el = 0; el < ms && got < cap; ) {
        st = R(SE_GENI_RX_FIFO_STATUS);
        wc = st & 0x1FFFFFF;
        if (!wc) { if (got) { KeStallExecutionProcessor(3000); if (!(R(SE_GENI_RX_FIFO_STATUS) & 0x1FFFFFF)) break; continue; } MsSleep(2); el += 2; continue; }
        for (i = 0; i < wc && got < cap; i++) {
            w = R(SE_GENI_RX_FIFOn);
            nb = 4;
            if (i == wc - 1 && (st & 0x80000000u)) { nb = (st >> 28) & 7; if (!nb) nb = 4; }
            for (k = 0; k < nb && got < cap; k++) out[got++] = (UCHAR)(w >> (8 * k));
        }
        W(SE_GENI_S_IRQ_CLEAR, 0xFFFFFFFF);
    }
    return got;
}

static VOID Dump(PCSTR what, const UCHAR *b, ULONG n)
{
    ULONG i;
    LOG("%s: %lu bytes", what, n);
    for (i = 0; i < n; i += 8)
        LOG("  %02X %02X %02X %02X %02X %02X %02X %02X", b[i], i+1<n?b[i+1]:0, i+2<n?b[i+2]:0, i+3<n?b[i+3]:0,
            i+4<n?b[i+4]:0, i+5<n?b[i+5]:0, i+6<n?b[i+6]:0, i+7<n?b[i+7]:0);
}


/* ---------------- QCA6390 firmware download (Linux drivers/bluetooth/btqca.c) ---------------- */
static ULONG g_rxn, g_rxp; static UCHAR g_rxb[512];

static BOOLEAN RxByte(PUCHAR se, UCHAR *b, ULONG ms)
{
    if (g_rxp >= g_rxn) { g_rxp = 0; g_rxn = UartRx(se, g_rxb, sizeof(g_rxb), ms); if (!g_rxn) return FALSE; }
    *b = g_rxb[g_rxp++]; return TRUE;
}
/* read one H4 event (04 evt len payload); returns payload length or -1 */
static LONG ReadEvent(PUCHAR se, UCHAR *evt, UCHAR *p, ULONG cap, ULONG ms)
{
    UCHAR t = 0, len, i;
    do {
        if (!RxByte(se, &t, ms)) return -1;
        if (t == 0xFD) { static const UCHAR ack = 0xFC; UartTx(se, &ack, 1); }   /* IBS wake-ind -> ack */
    } while (t != 0x04);
    if (!RxByte(se, evt, ms) || !RxByte(se, &len, ms)) return -1;
    for (i = 0; i < len; i++) { UCHAR c; if (!RxByte(se, &c, ms)) return -1; if (i < cap) p[i] = c; }
    return len;
}
/* send H4 command, wait for Command Complete for that opcode; returns status byte or 0xFFFF */
static ULONG HciCmd(PUCHAR se, USHORT op, const UCHAR *par, UCHAR plen, UCHAR *ret, ULONG cap, ULONG ms)
{
    UCHAR pkt[4 + 255], evt, p[64]; LONG n; ULONG tries;
    pkt[0] = 1; pkt[1] = (UCHAR)op; pkt[2] = (UCHAR)(op >> 8); pkt[3] = plen;
    if (plen) RtlCopyMemory(pkt + 4, par, plen);
    UartTx(se, pkt, 4u + plen);
    for (tries = 0; tries < 8; tries++) {
        n = ReadEvent(se, &evt, p, sizeof(p), ms);
        if (n < 0) return 0xFFFF;
        if (evt == 0x0E && n >= 4 && p[1] == (UCHAR)op && p[2] == (UCHAR)(op >> 8)) {
            if (ret) RtlCopyMemory(ret, p, min((ULONG)n, cap));
            return p[3];
        }
        if (g_verbose) LOG("bt: op %04X: other event %02X len %ld", op, evt, n);
    }
    return 0xFFFF;
}

static NTSTATUS LoadBtFile(PCWSTR path, UCHAR **buf, ULONG *len)
{
    UNICODE_STRING us; OBJECT_ATTRIBUTES oa; IO_STATUS_BLOCK io; HANDLE h; NTSTATUS st;
    FILE_STANDARD_INFORMATION fsi;
    RtlInitUnicodeString(&us, path);
    InitializeObjectAttributes(&oa, &us, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    st = ZwCreateFile(&h, GENERIC_READ | SYNCHRONIZE, &oa, &io, NULL, FILE_ATTRIBUTE_NORMAL, FILE_SHARE_READ,
                      FILE_OPEN, FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE, NULL, 0);
    if (!NT_SUCCESS(st)) return st;
    st = ZwQueryInformationFile(h, &io, &fsi, sizeof(fsi), FileStandardInformation);
    if (NT_SUCCESS(st) && (fsi.EndOfFile.QuadPart < 16 || fsi.EndOfFile.QuadPart > 0x100000)) st = STATUS_INVALID_IMAGE_FORMAT;
    if (NT_SUCCESS(st)) {
        *len = fsi.EndOfFile.LowPart;
        *buf = (UCHAR *)ExAllocatePool2(POOL_FLAG_PAGED, *len, 'tbPP');
        if (!*buf) st = STATUS_INSUFFICIENT_RESOURCES;
        else { st = ZwReadFile(h, NULL, NULL, NULL, &io, *buf, *len, NULL, NULL); if (!NT_SUCCESS(st)) { ExFreePool(*buf); *buf = NULL; } }
    }
    ZwClose(h);
    return st;
}

/* NVM tweak (11 Dec, BT range test): exactly what Linux btqca does - baud code, IBS bit 0x80 in the HCI tag, deep sleep on */
static VOID NvmFixup(UCHAR *d, ULONG size)
{
    ULONG tl, length, type, idx; UCHAR *data;
    if (size < 4) return;
    tl = d[0] | (d[1] << 8) | (d[2] << 16) | ((ULONG)d[3] << 24); length = tl >> 8; type = tl & 0xFF;
    data = d + 4;
    if (type == 4 && size >= 8) { tl = d[4] | (d[5] << 8) | (d[6] << 16) | ((ULONG)d[7] << 24); length = tl >> 8; type = tl & 0xFF; data = d + 8; }
    if (type != 2 || (ULONG)(data - d) + length > size) { LOG("bt: nvm type %lu - not patched", type); return; }
    for (idx = 0; idx + 12 <= length; ) {
        USHORT tag = data[idx] | (data[idx + 1] << 8), tlen = data[idx + 2] | (data[idx + 3] << 8);
        UCHAR *v = data + idx + 12;
        if (idx + 12 + tlen > length) break;
        if (tag == 17 && tlen >= 3) { LOG("bt: nvm HCI tag %02X %02X %02X -> baud code %02X, IBS bit on (as Linux btqca)", v[0], v[1], v[2], g_nvmBaud); v[0] |= 0x80; v[1] = g_nvmBaud; }
        if (tag == 27 && tlen >= 1) { LOG("bt: nvm deep-sleep tag %02X -> on (as Linux btqca)", v[0]); v[0] |= 0x01; }
        if (tag == 2 && tlen == 6) LOG("bt: nvm bd_addr %02X:%02X:%02X:%02X:%02X:%02X", v[5], v[4], v[3], v[2], v[1], v[0]);
        idx += 12 + tlen;
    }
}

static BOOLEAN Download(PUCHAR se, PCWSTR path, BOOLEAN nvm)
{
    UCHAR *d = NULL, seg[2 + 243]; ULONG size = 0, off, segsz, nseg = 0, mode = 0, st;
    NTSTATUS ns = LoadBtFile(path, &d, &size);
    LOG("bt: load %ws st=%08X size=%lu", path, ns, size);
    if (!NT_SUCCESS(ns)) return FALSE;
    if (nvm) NvmFixup(d, size);
    else if (size >= 4 + 12) { mode = d[4 + 10]; LOG("bt: patch total=%lu data=%lu dl_mode=%lu rom_build=%04X patch=%04X", 
        d[4] | (d[5] << 8) | (d[6] << 16), d[8] | (d[9] << 8) | (d[10] << 16), mode, d[18] | (d[19] << 8), d[20] | (d[21] << 8)); }
    g_verbose = FALSE;
    for (off = 0; off < size; off += segsz) {
        BOOLEAN last;
        segsz = min(243u, size - off);
        last = (off + segsz >= size) || segsz < 243;
        seg[0] = 0x1E; seg[1] = (UCHAR)segsz; RtlCopyMemory(seg + 2, d + off, segsz);
        if (!last && (mode == 1 || mode == 3)) {          /* QCA_SKIP_EVT_VSE / VSE_CC: no reply expected */
            UCHAR pkt[4 + 245]; pkt[0] = 1; pkt[1] = 0x00; pkt[2] = 0xFC; pkt[3] = (UCHAR)(segsz + 2);
            RtlCopyMemory(pkt + 4, seg, segsz + 2); UartTx(se, pkt, 6 + segsz);
        } else {
            UCHAR r[8];
            st = HciCmd(se, 0xFC00, seg, (UCHAR)(segsz + 2), r, sizeof(r), 2000);
            if (st != 0 || r[4] != 0x1E) { g_verbose = TRUE; LOG("bt: segment %lu at %lu failed st=%lX rtype=%02X", nseg, off, st, r[4]); ExFreePool(d); return FALSE; }
        }
        nseg++;
    }
    LOG("bt: %ws sent in %lu segments", nvm ? L"NVM" : L"patch", nseg);
    ExFreePool(d);
    return TRUE;
}

static BOOLEAN BtFirmware(PUCHAR se, UCHAR rom, const UCHAR *bdaddr)
{
    WCHAR p1[80], p2[80]; UCHAR r[16]; ULONG st;
    static const UCHAR nolog[] = { 0x14, 0x00 };
    LARGE_INTEGER t0, t1;
    RtlStringCchPrintfW(p1, 80, L"\\SystemRoot\\System32\\drivers\\htbtfw%02x.tlv", rom);
    RtlStringCchPrintfW(p2, 80, L"\\SystemRoot\\System32\\drivers\\htnv%02x.bin", rom);
    /* honor CTS during the download so the controller can throttle us */
    W(SE_UART_TX_TRANS_CFG, R(SE_UART_TX_TRANS_CFG) & ~(1u << 1));
    KeQuerySystemTimePrecise(&t0);
    if (!Download(se, p1, FALSE)) return FALSE;
    MsSleep(10);
    if (!Download(se, p2, TRUE)) return FALSE;
    KeQuerySystemTimePrecise(&t1);
    LOG("bt: firmware download took %lu ms", (ULONG)((t1.QuadPart - t0.QuadPart) / 10000));
    st = HciCmd(se, 0xFC17, nolog, 2, NULL, 0, 1000);
    LOG("bt: disable soc logging st=%lX", st);
    st = HciCmd(se, 0x0C03, NULL, 0, NULL, 0, 2000);
    LOG("bt: HCI_Reset after fw st=%lX", st);
    RtlZeroMemory(r, sizeof(r));
    st = HciCmd(se, 0x1001, NULL, 0, r, sizeof(r), 1000);       /* Read_Local_Version_Information */
    LOG("bt: local version st=%lX hci_ver=%02X hci_rev=%04X lmp_ver=%02X manuf=%04X lmp_sub=%04X", st, r[4], r[5] | (r[6] << 8), r[7], r[8] | (r[9] << 8), r[10] | (r[11] << 8));
    RtlZeroMemory(r, sizeof(r));
    st = HciCmd(se, 0x1009, NULL, 0, r, sizeof(r), 1000);       /* Read_BD_ADDR */
    LOG("bt: bd_addr st=%lX %02X:%02X:%02X:%02X:%02X:%02X", st, r[9], r[8], r[7], r[6], r[5], r[4]);
    if (bdaddr) {     /* EDL_WRITE_BD_ADDR (btqca.c qca_set_bdaddr): 6 bytes, little endian */
        st = HciCmd(se, 0xFC14, bdaddr, 6, NULL, 0, 1000);
        LOG("bt: write bd_addr st=%lX", st);
        RtlZeroMemory(r, sizeof(r));
        st = HciCmd(se, 0x1009, NULL, 0, r, sizeof(r), 1000);
        LOG("bt: bd_addr now st=%lX %02X:%02X:%02X:%02X:%02X:%02X", st, r[9], r[8], r[7], r[6], r[5], r[4]);
    }
    return TRUE;
}

/* gcc_qupv3_wrap0_s6_clk_src RCG @0x117730 (CMD,CFG,M,N,D; DFS enable = +0x14 bit0). Boot leaves it on
 * XO bypass. Program an ftbl entry from GPLL0_OUT_EVEN (300 MHz, src 6) /1 * M/N, dual-edge MND, the way
 * clk-rcg2.c does: 7.3728 MHz = 384/15625 (115200 x16), 48 MHz = 4/25 (3 Mbaud x16). Returns the rate or 0. */
static ULONG SetS6Clock(ULONG m, ULONG n, ULONG hz)
{
    PUCHAR rcg = MapPhys(GCC_RCG_PAGE, 0x1000); ULONG ok = 0;
    if (rcg) {
        volatile ULONG *r = (volatile ULONG *)(rcg + 0x730);
        ULONG dfs = READ_REGISTER_ULONG(r + 5), cfg0 = READ_REGISTER_ULONG(r + 1), t;
        if (!(dfs & 1)) {
            WRITE_REGISTER_ULONG(r + 2, m);
            WRITE_REGISTER_ULONG(r + 3, (~(n - m)) & 0xFFFF);
            WRITE_REGISTER_ULONG(r + 4, (~n) & 0xFFFF);
            WRITE_REGISTER_ULONG(r + 1, (cfg0 & ~0x37FFu) | 1u | (6u << 8) | 0x2000u);
            WRITE_REGISTER_ULONG(r, READ_REGISTER_ULONG(r) | 1u);
            for (t = 0; t < 500 && (READ_REGISTER_ULONG(r) & 1u); t++) KeStallExecutionProcessor(1);
            if (!(READ_REGISTER_ULONG(r) & 1u)) ok = hz;
        }
        LOG("bt: s6 clock %lu Hz: cfg %08X -> %08X dfs %08X %s", hz, cfg0, READ_REGISTER_ULONG(r + 1), dfs, ok ? "ok" : "FAILED");
        MmUnmapIoSpace(rcg, 0x1000);
    }
    return ok;
}

static BOOLEAN ReadVersion(PUCHAR se, UCHAR *rom)
{
    static const UCHAR ver[] = { 0x00 + 0x19 };
    UCHAR r[24]; ULONG st;
    RtlZeroMemory(r, sizeof(r));
    st = HciCmd(se, 0xFC00, ver, 1, r, sizeof(r), 1000);
    /* CC payload: ncmd, op(2), status, rtype 0x19, len 0x0C, product(4), patch(2), rom(2), soc(4) */
    if (st != 0 || r[4] != 0x19) { LOG("bt: version request failed st=%lX rtype=%02X", st, r[4]); return FALSE; }
    {
        ULONG socid = r[14] | (r[15] << 8) | (r[16] << 16) | ((ULONG)r[17] << 24);
        ULONG romv = r[12] | (r[13] << 8);
        ULONG socver = (socid << 16) | (romv & 0xFFFF);
        *rom = (UCHAR)(((socver & 0xF00) >> 4) | (socver & 0xF));
        LOG("bt: soc_id=%08X rom_ver=%04X patch=%04X -> fw rom %02X", socid, romv, r[10] | (r[11] << 8), *rom);
    }
    return TRUE;
}


static PUCHAR BtProbe(const UCHAR *bdaddr, BOOLEAN fast)
{
    PUCHAR gcc, wrap, se; ULONG qver, samp, n, fw, sclk; UCHAR rom;

    gcc = MapPhys(GCC_VOTE_PAGE, 0x1000);
    if (!gcc) { LOG("bt: map gcc failed"); return NULL; }
    n = READ_REGISTER_ULONG((volatile ULONG *)(gcc + 0x8));
    WRITE_REGISTER_ULONG((volatile ULONG *)(gcc + 0x8), n | (1u << 16));   /* gcc_qupv3_wrap0_s6_clk */
    KeStallExecutionProcessor(100);
    MmUnmapIoSpace(gcc, 0x1000);
    wrap = MapPhys(QUP0_WRAP, 0x1000);
    qver = wrap ? READ_REGISTER_ULONG((volatile ULONG *)(wrap + 0x4)) : 0;
    if (wrap) MmUnmapIoSpace(wrap, 0x1000);
    samp = (qver >= 0x20050000) ? 16 : 32;
    sclk = SetS6Clock(384, 15625, 7372800);
    if (!sclk) return NULL;
    se = MapPhys(SE6_BASE, 0x4000);
    if (!se) { LOG("bt: map se6 failed"); return NULL; }
    fw = R(GENI_FW_REVISION_RO);
    if (((fw >> 8) & 0xFF) != 2) { LOG("bt: SE6 is not UART firmware (%08X) - abort", fw); MmUnmapIoSpace(se, 0x4000); return NULL; }
    UartSetup(se, sclk / (115200 * samp));
    g_rxn = g_rxp = 0;
    UartRx(se, g_rxb, sizeof(g_rxb), 50);           /* drain anything pending */
    g_rxn = g_rxp = 0;
    n = HciCmd(se, 0x0C03, NULL, 0, NULL, 0, 1000);
    LOG("bt: HCI_Reset @115200 st=%lX", n);
    if (n != 0 || !ReadVersion(se, &rom)) goto fail;
    g_nvmBaud = 0;
    if (fast) {
        /* hci_qca.c qca_set_speed() for QCA6390: EDL baud command, give it 300 ms, then follow on the host */
        static const UCHAR baud[] = { 0x01, 0x48, 0xFC, 0x01, 0x0E };
        UartTx(se, baud, sizeof(baud));
        MsSleep(300);
        if (SetS6Clock(4, 25, 48000000)) {
            UartSetup(se, 48000000 / (3000000 * samp));
            MsSleep(10);
            g_rxn = g_rxp = 0;
            UartRx(se, g_rxb, sizeof(g_rxb), 20);      /* drop the (garbled) baud response */
            g_rxn = g_rxp = 0;
            if (ReadVersion(se, &rom)) { g_nvmBaud = 0x0E; LOG("bt: running at 3 Mbaud"); }
            else { LOG("bt: no answer at 3 Mbaud"); goto fail; }
        } else goto fail;
    }
    if (BtFirmware(se, rom, bdaddr)) {
        LOG("bt: controller ready");
        return se;                       /* stays mapped: the HCI transport uses it */
    }
fail:
    LOG("bt: setup failed s_irq=%08X rxfifo=%08X ios=%08X", R(SE_GENI_S_IRQ_STATUS), R(SE_GENI_RX_FIFO_STATUS), R(SE_GENI_IOS));
    MmUnmapIoSpace(se, 0x4000);
    return NULL;
}


/* ======================================================================================
 * HCI transport for the Windows Bluetooth stack (BthMini).
 * This FDO (\_SB.WPWR) is a tiny bus driver: once the controller is up it adds a child PDO with
 * compatible ID MS_BTHX_BTHMINI, so the inbox BthMini/BthPort stack loads on it. The child forwards
 * the IOCTL_BTHX_* requests here (model: Windows-driver-samples bluetooth/serialhcibus).
 *  - TX: H4 frames written polled to the GENI TX FIFO (CTS honored), serialized by a wait lock.
 *  - RX: uart6 interrupt (GSIV 0x27F from WPWR _CRS): ISR drains the RX FIFO into a ring,
 *        DPC parses H4 (event / ACL) and completes READ_HCI requests or parks packets in a list.
 * ====================================================================================== */

#define RING_SIZE   8192
#define MAX_PKT     (4 + 1021)

typedef struct _PKT { LIST_ENTRY le; ULONG len; UCHAR type; UCHAR data[1]; } PKT, *PPKT;

typedef struct _FDO_CTX {
    WDFDEVICE dev;
    PUCHAR se;                      /* QUP0 SE6, set once the controller is ready (ISR data path) */
    PUCHAR seMask;                  /* QUP0 SE6 mapped at D0 entry, used to mask a stray interrupt */
    WDFINTERRUPT irq;
    BOOLEAN started, ready, childAdded, battAdded, audioAdded;
    UCHAR bdaddr[6];
    /* RX ring (ISR producer, DPC consumer; synchronized with the interrupt lock) */
    UCHAR ring[RING_SIZE]; ULONG rhead, rtail, rdrop;
    /* H4 parser (DPC only) */
    UCHAR pk[1 + MAX_PKT]; ULONG pkn, pkneed; UCHAR pktype; BOOLEAN hdrDone;
    /* read side */
    WDFSPINLOCK pktLock;
    WDFQUEUE ioQueue, evtQueue, aclQueue;
    LIST_ENTRY evtList, aclList; ULONG evtCount, aclCount;
    WDFSPINLOCK txLock;    /* spinlock: the WAKE_ACK is sent straight from the RX DPC */
    BTHX_CAPABILITIES caps;
    ULONG cntTx, cntEvt, cntAcl, cntSco, isrCount, ioctlLogged, polls, rawLogged;
    volatile BOOLEAN ibsAwake; ULONG ibsWakeInd, ibsSleepInd, ibsWakeTimeout;
    KEVENT wakeAck; WDFWORKITEM ackWork;
    WDFSPINLOCK parseLock;
    WDFTIMER poll;
    /* 11 Dec: link probe (signal strength / tx power of the connected device, every 2 s) */
    volatile USHORT linkHandle; volatile BOOLEAN linkLe; volatile LONG probePending;
    ULONG probeCount, probeAcl;
    /* 29 Dec: radio off in standby */
    WDFDEVICE child; KEVENT childGone, childDead, ctl; BOOLEAN lingering; volatile LONG dispOff, onBatt; PVOID cbDisp, cbAc; PUCHAR maskSave;
} FDO_CTX, *PFDO_CTX;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(FDO_CTX, FdoCtx)

typedef struct _PDO_CTX { WDFDEVICE parent; BOOLEAN radio; } PDO_CTX, *PPDO_CTX;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(PDO_CTX, PdoCtx)

EVT_WDF_INTERRUPT_ISR BtIsr;
EVT_WDF_INTERRUPT_DPC BtDpc;
EVT_WDF_IO_QUEUE_IO_DEVICE_CONTROL FdoIoctl;
EVT_WDF_IO_QUEUE_IO_DEVICE_CONTROL PdoIoctl;
EVT_WDF_IO_QUEUE_IO_INTERNAL_DEVICE_CONTROL PdoInternalIoctl;

#define RXBITS ((1u << 26) | (1u << 27))       /* RX_FIFO_WATERMARK | RX_FIFO_LAST */

/* move RX FIFO bytes into the ring; caller holds the interrupt lock (or is the ISR) */
static VOID DrainFifo(PFDO_CTX c)
{
    PUCHAR se = c->se; ULONG st, wc, i, k, nb, w;
    for (;;) {
        st = R(SE_GENI_RX_FIFO_STATUS); wc = st & 0x1FFFFFF;
        if (!wc) break;
        for (i = 0; i < wc; i++) {
            w = R(SE_GENI_RX_FIFOn);
            nb = 4;
            if (i == wc - 1 && (st & 0x80000000u)) { nb = (st >> 28) & 7; if (!nb) nb = 4; }
            for (k = 0; k < nb; k++) {
                ULONG nh = (c->rhead + 1) % RING_SIZE;
                if (nh == c->rtail) { c->rdrop++; continue; }
                c->ring[c->rhead] = (UCHAR)(w >> (8 * k)); c->rhead = nh;
            }
        }
    }
}

BOOLEAN BtIsr(WDFINTERRUPT irq, ULONG msgId)
{
    PFDO_CTX c = FdoCtx(WdfInterruptGetDevice(irq));
    PUCHAR se = c->se; ULONG m, s;
    UNREFERENCED_PARAMETER(msgId);
    if (!se) {      /* not ours yet: make sure the (level) line drops, or a single CPU livelocks */
        se = c->seMask;
        if (!se) return FALSE;
        W(SE_IRQ_EN, 0); W(SE_GENI_M_IRQ_EN, 0); W(SE_GENI_S_IRQ_EN, 0);
        W(SE_GENI_M_IRQ_CLEAR, 0xFFFFFFFF); W(SE_GENI_S_IRQ_CLEAR, 0xFFFFFFFF);
        c->rdrop++;
        return TRUE;
    }
    m = R(SE_GENI_M_IRQ_STATUS); s = R(SE_GENI_S_IRQ_STATUS);
    c->isrCount++;
    if (!((m & (RXBITS | 0x80000000u)) | s)) return FALSE;
    DrainFifo(c);
    W(SE_GENI_S_IRQ_CLEAR, s);
    W(SE_GENI_M_IRQ_CLEAR, m & ~1u);           /* leave M_CMD_DONE for the TX poller */
    WdfInterruptQueueDpcForIsr(irq);
    return TRUE;
}

static VOID CompleteRead(WDFREQUEST req, UCHAR type, const UCHAR *data, ULONG len)
{
    PBTHX_HCI_READ_WRITE_CONTEXT h; size_t cap; NTSTATUS st;
    ULONG need = (ULONG)FIELD_OFFSET(BTHX_HCI_READ_WRITE_CONTEXT, Data) + len;
    st = WdfRequestRetrieveOutputBuffer(req, need, (PVOID *)&h, &cap);
    if (!NT_SUCCESS(st)) { WdfRequestComplete(req, st); return; }
    h->Type = type; h->DataLen = len;
    RtlCopyMemory(h->Data, data, len);
    WdfRequestCompleteWithInformation(req, STATUS_SUCCESS, need);
}

/* a complete packet from the controller: hand to a waiting READ_HCI or park it */
static VOID Deliver(PFDO_CTX c, UCHAR type, const UCHAR *data, ULONG len)
{
    WDFQUEUE q = (type == HciPacketEvent) ? c->evtQueue : c->aclQueue;
    PLIST_ENTRY list = (type == HciPacketEvent) ? &c->evtList : &c->aclList;
    PULONG cnt = (type == HciPacketEvent) ? &c->evtCount : &c->aclCount;
    WDFREQUEST req; NTSTATUS st; PPKT p;
    if (type == HciPacketEvent) c->cntEvt++; else c->cntAcl++;
    WdfSpinLockAcquire(c->pktLock);
    st = WdfIoQueueRetrieveNextRequest(q, &req);
    if (NT_SUCCESS(st)) {
        WdfSpinLockRelease(c->pktLock);
        CompleteRead(req, type, data, len);
        return;
    }
    p = (PPKT)ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(PKT) + len, 'kPtB');
    if (p && *cnt < 512) {
        p->len = len; p->type = type; RtlCopyMemory(p->data, data, len);
        InsertTailList(list, &p->le); (*cnt)++;
        p = NULL;
    }
    WdfSpinLockRelease(c->pktLock);
    if (p) ExFreePool(p);
}

/* 11 Dec link probe: note the connection handle from the controller's events and swallow the
 * Command Complete events of our own Read_RSSI (0x1405) / Read_Transmit_Power_Level (0x0C2D) /
 * LE Read PHY (0x2030) probes, so the Windows stack never sees them.  ev = event code, len, params */
/* 11 Dec: absolute RSSI of nearby devices from scan results (inquiry / LE advertising reports),
 * for comparing the radio with Linux.  Each address is logged at most every 3 s. */
static struct { UCHAR a[6]; ULONG64 t; } g_scanSeen[24];
static VOID ScanLog(const UCHAR *addr, int rssi, PCSTR kind)
{
    ULONG i, free = 0xFF, oldest = 0; ULONG64 now = KeQueryInterruptTime();
    for (i = 0; i < RTL_NUMBER_OF(g_scanSeen); i++) {
        if (RtlCompareMemory(g_scanSeen[i].a, addr, 6) == 6) {
            if (now - g_scanSeen[i].t < 30000000ull) return;
            free = i; break;
        }
        if (g_scanSeen[i].t < g_scanSeen[oldest].t) oldest = i;
    }
    if (free == 0xFF) free = oldest;
    RtlCopyMemory(g_scanSeen[free].a, addr, 6); g_scanSeen[free].t = now;
    LOG("bt: scan %s %02X:%02X:%02X:%02X:%02X:%02X rssi %d dBm", kind, addr[5], addr[4], addr[3], addr[2], addr[1], addr[0], rssi);
}

static BOOLEAN LinkWatch(PFDO_CTX c, const UCHAR *e, ULONG n)
{
    if (n < 2) return FALSE;
    if ((e[0] == 0x22 || e[0] == 0x2F) && n >= 17) {               /* Inquiry Result with RSSI / Extended Inquiry Result */
        ScanLog(e + 3, (int)(signed char)e[16], "inquiry");
        return FALSE;
    }
    if (e[0] == 0x3E && n >= 14 && e[2] == 0x02) {                 /* LE Advertising Report (first report) */
        ULONG dl = e[12];
        if (13 + dl < n) ScanLog(e + 6, (int)(signed char)e[13 + dl], "le");
        return FALSE;
    }
    if (e[0] == 0x3E && n >= 18 && e[2] == 0x0D) {                 /* LE Extended Advertising Report (first report) */
        ScanLog(e + 7, (int)(signed char)e[17], "le-ext");
        return FALSE;
    }
    if (e[0] == 0x03 && n >= 5 && e[2] == 0) {                     /* Connection Complete (BR/EDR) */
        c->linkHandle = (USHORT)((e[3] | (e[4] << 8)) & 0x0FFF); c->linkLe = FALSE;
        LOG("bt: link up (BR/EDR) handle %03X", c->linkHandle);
    } else if (e[0] == 0x3E && n >= 6 && (e[2] == 0x01 || e[2] == 0x0A) && e[3] == 0) {   /* LE (Enhanced) Connection Complete */
        c->linkHandle = (USHORT)((e[4] | (e[5] << 8)) & 0x0FFF); c->linkLe = TRUE;
        LOG("bt: link up (LE) handle %03X", c->linkHandle);
    } else if (e[0] == 0x05 && n >= 6) {                           /* Disconnection Complete */
        USHORT h = (USHORT)((e[3] | (e[4] << 8)) & 0x0FFF);
        LOG("bt: link down handle %03X reason %02X", h, e[5]);
        if (h == c->linkHandle) c->linkHandle = 0xFFFF;
    } else if (e[0] == 0x0E && n >= 6 && c->probePending) {        /* Command Complete */
        USHORT op = (USHORT)(e[3] | (e[4] << 8));
        if (op == 0x1405 && n >= 9) {          /* status, handle(2), rssi (signed dBm) */
            LOG("bt: probe rssi st=%02X %d dBm (handle %03X, %s)", e[5], (int)(signed char)e[8], (e[6] | (e[7] << 8)) & 0xFFF, c->linkLe ? "LE" : "BR/EDR");
            InterlockedDecrement(&c->probePending); return TRUE;
        }
        if (op == 0x0C2D && n >= 9) {          /* status, handle(2), tx power level (signed dBm) */
            LOG("bt: probe tx power st=%02X %d dBm", e[5], (int)(signed char)e[8]);
            InterlockedDecrement(&c->probePending); return TRUE;
        }
        if (op == 0x1401 && n >= 10) {         /* status, handle(2), failed contact counter(2): our packets the mouse never acked */
            LOG("bt: probe failed contacts st=%02X %u", e[5], e[8] | (e[9] << 8));
            InterlockedDecrement(&c->probePending); return TRUE;
        }
        if (op == 0x1403 && n >= 9) {          /* status, handle(2), link quality 0..255 */
            LOG("bt: probe link quality st=%02X %u, acl in last 2 s %lu", e[5], e[8], c->cntAcl - c->probeAcl);
            c->probeAcl = c->cntAcl;
            InterlockedDecrement(&c->probePending); return TRUE;
        }
        if (op == 0x2030 && n >= 10) {         /* status, handle(2), tx phy, rx phy */
            LOG("bt: probe LE phy st=%02X tx %u rx %u", e[5], e[8], e[9]);
            InterlockedDecrement(&c->probePending); return TRUE;
        }
    }
    return FALSE;
}

static VOID ParseByte(PFDO_CTX c, UCHAR b)
{
    if (c->pkn == 0) {
        /* QCA in-band sleep (hci_qca.c): FD = controller wants to send (needs our WAKE_ACK FC),
         * FC = ack of our wake, FE = controller going to sleep */
        if (b == 0xFD) {   /* answer at once from the DPC (a work item added visible input lag) */
            static const UCHAR ack = 0xFC;
            c->ibsWakeInd++;
            WdfSpinLockAcquire(c->txLock); UartTx(c->se, &ack, 1); c->ibsAwake = TRUE; WdfSpinLockRelease(c->txLock);
            return;
        }
        if (b == 0xFC) { c->ibsAwake = TRUE; KeSetEvent(&c->wakeAck, 0, FALSE); return; }
        if (b == 0xFE) { c->ibsAwake = FALSE; c->ibsSleepInd++; return; }
        if (b != 0x04 && b != 0x02 && b != 0x03) return;   /* wait for an event, ACL or SCO type byte */
        c->pktype = b; c->pkneed = (b == 0x02) ? 5 : 3; c->hdrDone = FALSE;   /* evt: 1+2, sco: 1+2+1 -> see below */
        if (b == 0x03) c->pkneed = 4;
    }
    c->pk[c->pkn++] = b;
    if (c->pkn < c->pkneed) return;
    if (!c->hdrDone) {                                 /* header complete: add the payload length */
        ULONG pl = (c->pktype == 0x04) ? c->pk[2] : (c->pktype == 0x03) ? c->pk[3] : (ULONG)(c->pk[3] | (c->pk[4] << 8));
        c->hdrDone = TRUE;
        c->pkneed += pl;
        if (c->pkneed > sizeof(c->pk)) { c->pkn = 0; return; }   /* garbage - resync */
        if (pl) return;
    }
    if (c->pktype == 0x04 && LinkWatch(c, c->pk + 1, c->pkn - 1)) { c->pkn = 0; return; }   /* our probe's answer */
    if (c->pktype == 0x03) c->cntSco++;                /* SCO over HCI is not supported: drop, but stay in sync */
    else Deliver(c, c->pktype == 0x04 ? (UCHAR)HciPacketEvent : (UCHAR)HciPacketAclData, c->pk + 1, c->pkn - 1);
    c->pkn = 0;
}

static VOID ProcessRing(PFDO_CTX c, WDFINTERRUPT irq)
{
    UCHAR tmp[256]; ULONG n, i;
    WdfSpinLockAcquire(c->parseLock);
    for (;;) {
        n = 0;
        WdfInterruptAcquireLock(irq);
        while (c->rtail != c->rhead && n < sizeof(tmp)) { tmp[n++] = c->ring[c->rtail]; c->rtail = (c->rtail + 1) % RING_SIZE; }
        WdfInterruptReleaseLock(irq);
        if (!n) break;
        for (i = 0; i < n; i++) ParseByte(c, tmp[i]);
    }
    WdfSpinLockRelease(c->parseLock);
}

VOID BtDpc(WDFINTERRUPT irq, WDFOBJECT obj)
{
    UNREFERENCED_PARAMETER(obj);
    ProcessRing(FdoCtx(WdfInterruptGetDevice(irq)), irq);
}

/* safety-net RX poll (50 ms): normally the uart6 interrupt does the work */
EVT_WDF_TIMER RxPoll;
VOID RxPoll(WDFTIMER t)
{
    PFDO_CTX c = FdoCtx((WDFDEVICE)WdfTimerGetParentObject(t));
    if (!c->ready) return;
    WdfInterruptAcquireLock(c->irq);
    DrainFifo(c);
    { PUCHAR se = c->se; W(SE_GENI_S_IRQ_CLEAR, R(SE_GENI_S_IRQ_STATUS) & RXBITS); }
    WdfInterruptReleaseLock(c->irq);
    ProcessRing(c, c->irq);
    c->polls++;
}

EVT_WDF_WORKITEM AckWork;
VOID AckWork(WDFWORKITEM wi)
{
    PFDO_CTX c = FdoCtx((WDFDEVICE)WdfWorkItemGetParentObject(wi));
    static const UCHAR ack = 0xFC;
    WdfSpinLockAcquire(c->txLock);
    if (!c->se) { WdfSpinLockRelease(c->txLock); return; }
    UartTx(c->se, &ack, 1);
    c->ibsAwake = TRUE;
    WdfSpinLockRelease(c->txLock);
}

static NTSTATUS WriteHci(PFDO_CTX c, WDFREQUEST req, size_t inLen)
{
    PBTHX_HCI_READ_WRITE_CONTEXT h; size_t len; NTSTATUS st; UCHAR *buf;
    st = WdfRequestRetrieveInputBuffer(req, sizeof(BTHX_HCI_READ_WRITE_CONTEXT), (PVOID *)&h, &len);
    if (!NT_SUCCESS(st)) return st;
    UNREFERENCED_PARAMETER(inLen);
    if (h->DataLen > MAX_PKT || FIELD_OFFSET(BTHX_HCI_READ_WRITE_CONTEXT, Data) + h->DataLen > len) return STATUS_INVALID_PARAMETER;
    if (h->Type != HciPacketCommand && h->Type != HciPacketAclData) return STATUS_INVALID_PARAMETER;
    if (!c->ready) return STATUS_DEVICE_NOT_READY;
    buf = (UCHAR *)ExAllocatePool2(POOL_FLAG_NON_PAGED, 1 + h->DataLen, 'xTtB');
    if (!buf) return STATUS_INSUFFICIENT_RESOURCES;
    buf[0] = h->Type; RtlCopyMemory(buf + 1, h->Data, h->DataLen);
    if (!c->ibsAwake) {        /* HCI_IBS_WAKE_IND, wait for WAKE_ACK (no lock held while waiting) */
        static const UCHAR wake = 0xFD; ULONG tries; LARGE_INTEGER to; to.QuadPart = -10000LL * 20;
        for (tries = 0; tries < 10 && !c->ibsAwake; tries++) {
            KeClearEvent(&c->wakeAck);
            WdfSpinLockAcquire(c->txLock); if (c->se) UartTx(c->se, &wake, 1); WdfSpinLockRelease(c->txLock);
            KeWaitForSingleObject(&c->wakeAck, Executive, KernelMode, FALSE, &to);
        }
        if (!c->ibsAwake) { c->ibsWakeTimeout++; c->ibsAwake = TRUE; LOG("bthx: no WAKE_ACK from controller, sending anyway"); }
    }
    WdfSpinLockAcquire(c->txLock);
    if (!c->se || !c->ready) { WdfSpinLockRelease(c->txLock); ExFreePool(buf); return STATUS_DEVICE_NOT_CONNECTED; }
    UartTx(c->se, buf, 1 + h->DataLen);
    WdfSpinLockRelease(c->txLock);
    ExFreePool(buf);
    c->cntTx++;
    WdfRequestCompleteWithInformation(req, STATUS_SUCCESS, h->DataLen);
    return STATUS_PENDING;   /* already completed */
}

VOID FdoIoctl(WDFQUEUE q, WDFREQUEST req, size_t outLen, size_t inLen, ULONG code)
{
    PFDO_CTX c = FdoCtx(WdfIoQueueGetDevice(q));
    NTSTATUS st = STATUS_SUCCESS; ULONG_PTR info = 0; PVOID p;
    switch (code) {
    case IOCTL_BTHX_GET_VERSION:
        st = WdfRequestRetrieveOutputBuffer(req, sizeof(BTHX_VERSION), &p, NULL);
        if (NT_SUCCESS(st)) { RtlCopyMemory(p, &Microsoft_BTHX_DDI_Version, sizeof(BTHX_VERSION)); info = sizeof(BTHX_VERSION); }
        break;
    case IOCTL_BTHX_SET_VERSION:
        st = WdfRequestRetrieveInputBuffer(req, sizeof(BTHX_VERSION), &p, NULL);
        if (NT_SUCCESS(st)) LOG("bthx: set version %lx", ((BTHX_VERSION *)p)->Version);
        break;
    case IOCTL_BTHX_QUERY_CAPABILITIES:
        st = WdfRequestRetrieveOutputBuffer(req, sizeof(BTHX_CAPABILITIES), &p, NULL);
        if (NT_SUCCESS(st)) { RtlCopyMemory(p, &c->caps, sizeof(BTHX_CAPABILITIES)); info = sizeof(BTHX_CAPABILITIES); }
        break;
    case IOCTL_BTHX_WRITE_HCI:
        st = WriteHci(c, req, inLen);
        if (st == STATUS_PENDING) return;
        break;
    case IOCTL_BTHX_READ_HCI: {
        BTHX_HCI_PACKET_TYPE *pt; PPKT pk = NULL; WDFQUEUE tq; PLIST_ENTRY list; PULONG cnt;
        st = WdfRequestRetrieveInputBuffer(req, sizeof(BTHX_HCI_PACKET_TYPE), (PVOID *)&pt, NULL);
        if (!NT_SUCCESS(st)) break;
        if (*pt == HciPacketEvent) { tq = c->evtQueue; list = &c->evtList; cnt = &c->evtCount; }
        else if (*pt == HciPacketAclData) { tq = c->aclQueue; list = &c->aclList; cnt = &c->aclCount; }
        else { st = STATUS_INVALID_PARAMETER; break; }
        WdfSpinLockAcquire(c->pktLock);
        if (!c->ready) st = STATUS_DEVICE_NOT_CONNECTED;      /* radio off, a program still holds the old device */
        else if (!IsListEmpty(list)) { pk = CONTAINING_RECORD(RemoveHeadList(list), PKT, le); (*cnt)--; }
        else st = WdfRequestForwardToIoQueue(req, tq);
        WdfSpinLockRelease(c->pktLock);
        if (pk) { CompleteRead(req, pk->type, pk->data, pk->len); ExFreePool(pk); return; }
        if (NT_SUCCESS(st)) return;
        break; }
    default:
        UNREFERENCED_PARAMETER(outLen);
        st = STATUS_NOT_SUPPORTED;
        LOG("bthx: unknown ioctl %08lX", code);
    }
    WdfRequestCompleteWithInformation(req, st, info);
}

/* ---------------- child PDO for BthMini ---------------- */
VOID PdoIoctl(WDFQUEUE q, WDFREQUEST req, size_t outLen, size_t inLen, ULONG code)
{
    PPDO_CTX pc = PdoCtx(WdfIoQueueGetDevice(q));
    WDF_REQUEST_FORWARD_OPTIONS fo; NTSTATUS st;
    UNREFERENCED_PARAMETER(outLen); UNREFERENCED_PARAMETER(inLen); UNREFERENCED_PARAMETER(code);
    WDF_REQUEST_FORWARD_OPTIONS_INIT(&fo);
    st = WdfRequestForwardToParentDeviceIoQueue(req, FdoCtx(pc->parent)->ioQueue, &fo);
    if (!NT_SUCCESS(st)) WdfRequestComplete(req, st);
}
VOID PdoInternalIoctl(WDFQUEUE q, WDFREQUEST req, size_t outLen, size_t inLen, ULONG code)
{
    PdoIoctl(q, req, outLen, inLen, code);
}

/* the radio's PDO is really gone (removed, all handles closed): only now may the same id be added again */
EVT_WDF_OBJECT_CONTEXT_CLEANUP PdoCleanup;
VOID PdoCleanup(WDFOBJECT o)
{
    PPDO_CTX pc = PdoCtx((WDFDEVICE)o);
    if (pc->radio) KeSetEvent(&FdoCtx(pc->parent)->childGone, 0, FALSE);
}

/* Windows has told every Bluetooth driver above that the radio is gone: nothing will use the chip any more */
EVT_WDF_DEVICE_SURPRISE_REMOVAL PdoSurprise;
VOID PdoSurprise(WDFDEVICE d) { KeSetEvent(&FdoCtx(PdoCtx(d)->parent)->childDead, 0, FALSE); }

static NTSTATUS AddChild(PFDO_CTX c)
{
    PWDFDEVICE_INIT init; NTSTATUS st; WDFDEVICE child; WDF_OBJECT_ATTRIBUTES a; WDF_IO_QUEUE_CONFIG qc;
    WDF_PNPPOWER_EVENT_CALLBACKS pp; WDF_DEVICE_PNP_CAPABILITIES caps;
    DECLARE_CONST_UNICODE_STRING(hwid, L"PIPA\\QCA6390_UART");
    DECLARE_CONST_UNICODE_STRING(compat, L"MS_BTHX_BTHMINI");
    DECLARE_CONST_UNICODE_STRING(inst, L"00");
    DECLARE_CONST_UNICODE_STRING(text, L"Qualcomm QCA6390 Bluetooth (pipa)");
    DECLARE_CONST_UNICODE_STRING(loc, L"pipa uart6");
    init = WdfPdoInitAllocate(c->dev);
    if (!init) return STATUS_INSUFFICIENT_RESOURCES;
    st = WdfPdoInitAssignDeviceID(init, &hwid);
    if (NT_SUCCESS(st)) st = WdfPdoInitAddHardwareID(init, &hwid);
    if (NT_SUCCESS(st)) st = WdfPdoInitAddCompatibleID(init, &compat);
    if (NT_SUCCESS(st)) st = WdfPdoInitAssignInstanceID(init, &inst);
    if (NT_SUCCESS(st)) st = WdfPdoInitAddDeviceText(init, &text, &loc, 0x409);
    if (!NT_SUCCESS(st)) { WdfDeviceInitFree(init); return st; }
    WdfPdoInitSetDefaultLocale(init, 0x409);
    WdfPdoInitAllowForwardingRequestToParent(init);
    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pp); pp.EvtDeviceSurpriseRemoval = PdoSurprise;
    WdfDeviceInitSetPnpPowerEventCallbacks(init, &pp);
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&a, PDO_CTX);
    a.EvtCleanupCallback = PdoCleanup;
    st = WdfDeviceCreate(&init, &a, &child);
    if (!NT_SUCCESS(st)) { WdfDeviceInitFree(init); return st; }
    PdoCtx(child)->parent = c->dev;
    PdoCtx(child)->radio = TRUE;
    KeClearEvent(&c->childGone); KeClearEvent(&c->childDead);
    WDF_DEVICE_PNP_CAPABILITIES_INIT(&caps);
    caps.Removable = WdfFalse; caps.SurpriseRemovalOK = WdfTrue; caps.UniqueID = WdfTrue;
    WdfDeviceSetPnpCapabilities(child, &caps);
    WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&qc, WdfIoQueueDispatchParallel);
    qc.EvtIoDeviceControl = PdoIoctl;
    qc.EvtIoInternalDeviceControl = PdoInternalIoctl;
    qc.PowerManaged = WdfFalse;   /* BthMini sends IOCTLs from its AddDevice, before this PDO is in D0 */
    st = WdfIoQueueCreate(child, &qc, WDF_NO_OBJECT_ATTRIBUTES, NULL);
    if (!NT_SUCCESS(st)) { WdfObjectDelete(child); return st; }
    WdfFdoLockStaticChildListForIteration(c->dev);
    st = WdfFdoAddStaticChild(c->dev, child);
    WdfFdoUnlockStaticChildListFromIteration(c->dev);
    if (!NT_SUCCESS(st)) WdfObjectDelete(child);
    else c->child = child;
    return st;
}

/* ---------------- bring-up thread ---------------- */
/* battery: a second static child, PIPA\PM8150B_BATT, for pipabatt.sys (reads the PM8150B fuel gauge over SPMI) */
static NTSTATUS AddSimpleChild(PFDO_CTX c, PCWSTR hwidS, PCWSTR instS, PCWSTR textS)
{
    PWDFDEVICE_INIT init; NTSTATUS st; WDFDEVICE child; WDF_OBJECT_ATTRIBUTES a;
    UNICODE_STRING hwid, inst, text;
    DECLARE_CONST_UNICODE_STRING(loc, L"pipapwr");
    RtlInitUnicodeString(&hwid, hwidS); RtlInitUnicodeString(&inst, instS); RtlInitUnicodeString(&text, textS);
    init = WdfPdoInitAllocate(c->dev);
    if (!init) return STATUS_INSUFFICIENT_RESOURCES;
    st = WdfPdoInitAssignDeviceID(init, &hwid);
    if (NT_SUCCESS(st)) st = WdfPdoInitAddHardwareID(init, &hwid);
    if (NT_SUCCESS(st)) st = WdfPdoInitAssignInstanceID(init, &inst);
    if (NT_SUCCESS(st)) st = WdfPdoInitAddDeviceText(init, &text, &loc, 0x409);
    if (!NT_SUCCESS(st)) { WdfDeviceInitFree(init); return st; }
    WdfPdoInitSetDefaultLocale(init, 0x409);
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&a, PDO_CTX);
    st = WdfDeviceCreate(&init, &a, &child);
    if (!NT_SUCCESS(st)) { WdfDeviceInitFree(init); return st; }
    PdoCtx(child)->parent = c->dev;
    WdfFdoLockStaticChildListForIteration(c->dev);
    st = WdfFdoAddStaticChild(c->dev, child);
    WdfFdoUnlockStaticChildListFromIteration(c->dev);
    if (!NT_SUCCESS(st)) WdfObjectDelete(child);
    return st;
}

static VOID GetBdAddr(PFDO_CTX c)
{
    WDFKEY k; UNICODE_STRING n; ULONG lo = 0, hi = 0; BOOLEAN have = FALSE;
    RtlInitUnicodeString(&n, L"BdAddrLo");
    if (NT_SUCCESS(WdfDeviceOpenRegistryKey(c->dev, PLUGPLAY_REGKEY_DEVICE, KEY_READ | KEY_WRITE, WDF_NO_OBJECT_ATTRIBUTES, &k))) {
        UNICODE_STRING n2; RtlInitUnicodeString(&n2, L"BdAddrHi");
        if (NT_SUCCESS(WdfRegistryQueryULong(k, &n, &lo)) && NT_SUCCESS(WdfRegistryQueryULong(k, &n2, &hi))) have = TRUE;
        if (!have) {   /* first boot: make one up and keep it (Xiaomi-style OUI-less, but stable per install) */
            LARGE_INTEGER t; ULONG seed;
            KeQuerySystemTimePrecise(&t); seed = t.LowPart ^ (ULONG)(t.QuadPart >> 32) ^ (ULONG)(ULONG_PTR)c;
            seed = seed * 1103515245u + 12345u; lo = seed ^ (seed >> 13);
            seed = seed * 1103515245u + 12345u; hi = 0x2200 | ((seed >> 16) & 0xFF);   /* 22:xx:... */
            WdfRegistryAssignULong(k, &n, lo); WdfRegistryAssignULong(k, &n2, hi);
            LOG("bt: generated bd_addr");
        }
        WdfRegistryClose(k);
    }
    c->bdaddr[0] = (UCHAR)lo; c->bdaddr[1] = (UCHAR)(lo >> 8); c->bdaddr[2] = (UCHAR)(lo >> 16);
    c->bdaddr[3] = (UCHAR)(lo >> 24); c->bdaddr[4] = (UCHAR)hi; c->bdaddr[5] = (UCHAR)(hi >> 8);
}


/* send one HCI command from the driver (same wake handshake as WriteHci); PASSIVE_LEVEL */
static VOID ProbeCmd(PFDO_CTX c, USHORT op, const UCHAR *par, UCHAR plen)
{
    UCHAR b[8]; ULONG tries; LARGE_INTEGER to; to.QuadPart = -10000LL * 20;
    b[0] = 1; b[1] = (UCHAR)op; b[2] = (UCHAR)(op >> 8); b[3] = plen; RtlCopyMemory(b + 4, par, plen);
    if (!c->ibsAwake) {
        static const UCHAR wake = 0xFD;
        for (tries = 0; tries < 10 && !c->ibsAwake; tries++) {
            KeClearEvent(&c->wakeAck);
            WdfSpinLockAcquire(c->txLock); if (c->se) UartTx(c->se, &wake, 1); WdfSpinLockRelease(c->txLock);
            KeWaitForSingleObject(&c->wakeAck, Executive, KernelMode, FALSE, &to);
        }
        c->ibsAwake = TRUE;
    }
    InterlockedIncrement(&c->probePending);
    WdfSpinLockAcquire(c->txLock); if (c->se) UartTx(c->se, b, 4u + plen); WdfSpinLockRelease(c->txLock);
}

/* ---- 29 Dec: radio off in standby ----
 * Parameters\\StandbyOff 1: OffDelaySec (30) after the display goes off, on battery only (OnAc 1: always), the
 * child PDO is reported missing, BT_EN goes low, and everything is set up again when the display is back.
 * Not while something streams (headphones). Force 1 = off now, 2 = on now, looked at every 2 s with the
 * display on. Log \\SystemRoot\\pipa-bt.log. */
static VOID FLog(const char *fmt, ...)
{
    char line[256]; size_t n = 0; IO_STATUS_BLOCK io; va_list va; HANDLE h; UNICODE_STRING name; OBJECT_ATTRIBUTES oa;
    LARGE_INTEGER t, l; TIME_FIELDS f;
    KeQuerySystemTimePrecise(&t); ExSystemTimeToLocalTime(&t, &l); RtlTimeToTimeFields(&l, &f);
    RtlStringCbPrintfA(line, sizeof(line), "%02d-%02d %02d:%02d:%02d ", f.Month, f.Day, f.Hour, f.Minute, f.Second);
    RtlStringCbLengthA(line, sizeof(line), &n);
    va_start(va, fmt); RtlStringCbVPrintfA(line + n, sizeof(line) - n, fmt, va); va_end(va);
    RtlStringCbCatA(line, sizeof(line), "\r\n");
    RtlStringCbLengthA(line, sizeof(line), &n);
    RtlInitUnicodeString(&name, L"\\SystemRoot\\pipa-bt.log");
    InitializeObjectAttributes(&oa, &name, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    if (!NT_SUCCESS(ZwCreateFile(&h, FILE_APPEND_DATA | SYNCHRONIZE, &oa, &io, NULL, FILE_ATTRIBUTE_NORMAL, FILE_SHARE_READ,
                                 FILE_OPEN_IF, FILE_SYNCHRONOUS_IO_NONALERT, NULL, 0))) return;
    ZwWriteFile(h, NULL, NULL, NULL, &io, line, (ULONG)n, NULL, NULL);
    ZwClose(h);
}

static ULONG Param(PCWSTR name, ULONG def)
{
    RTL_QUERY_REGISTRY_TABLE q[2]; ULONG v = def;
    RtlZeroMemory(q, sizeof(q));
    q[0].Flags = RTL_QUERY_REGISTRY_DIRECT | RTL_QUERY_REGISTRY_TYPECHECK;
    q[0].Name = (PWSTR)name; q[0].EntryContext = &v;
    q[0].DefaultType = (REG_DWORD << RTL_QUERY_REGISTRY_TYPECHECK_SHIFT) | REG_NONE;
    if (!NT_SUCCESS(RtlQueryRegistryValues(RTL_REGISTRY_SERVICES, L"pipapwr\\Parameters", q, NULL, NULL))) return def;
    return v;
}

static NTSTATUS PowerSetting(LPCGUID guid, PVOID value, ULONG length, PVOID context)
{
    static const GUID disp = { 0x6fe69556, 0x704a, 0x47a0, { 0x8f, 0x24, 0xc2, 0x8d, 0x93, 0x6f, 0xda, 0x47 } };
    PFDO_CTX c = (PFDO_CTX)context; ULONG v;
    if (!value || length < sizeof(ULONG)) return STATUS_SUCCESS;
    v = *(ULONG *)value;
    if (RtlEqualMemory(guid, &disp, sizeof(GUID))) InterlockedExchange(&c->dispOff, v == 0);
    else InterlockedExchange(&c->onBatt, v != 0);          /* 0 = mains */
    KeSetEvent(&c->ctl, 0, FALSE);
    return STATUS_SUCCESS;
}

/* gcc_qupv3_wrap0_s6_clk, bit 16 of the QUP vote register */
static VOID S6Vote(BOOLEAN on)
{
    PUCHAR g = MapPhys(GCC_VOTE_PAGE, 0x1000); ULONG v;
    if (!g) return;
    v = READ_REGISTER_ULONG((volatile ULONG *)(g + 0x8));
    WRITE_REGISTER_ULONG((volatile ULONG *)(g + 0x8), on ? (v | (1u << 16)) : (v & ~(1u << 16)));
    KeStallExecutionProcessor(100);
    MmUnmapIoSpace(g, 0x1000);
}

static BOOLEAN RadioUp(PFDO_CTX c)
{
    PUCHAR se; NTSTATUS st;
    if (c->maskSave) {
        S6Vote(TRUE);
        WdfInterruptAcquireLock(c->irq); c->seMask = c->maskSave; c->maskSave = NULL; WdfInterruptReleaseLock(c->irq);
    }
    /* BT_EN low->high so the QCA6390 BT core boots fresh, then talk to it */
    SetOut(21, 0); MsSleep(50); SetOut(21, 1); MsSleep(150);
    se = BtProbe(c->bdaddr, TRUE);
    if (!se) {      /* retry the proven 115200 path from a fresh controller boot */
        SetOut(21, 0); MsSleep(50); SetOut(21, 1); MsSleep(150);
        se = BtProbe(c->bdaddr, FALSE);
    }
    if (!se) return FALSE;
    /* switch RX to interrupt mode */
    W(SE_GENI_S_IRQ_CLEAR, 0xFFFFFFFF); W(SE_GENI_M_IRQ_CLEAR, 0xFFFFFFFF);
    c->linkHandle = 0xFFFF;
    c->rhead = c->rtail = 0; c->pkn = 0; c->ibsAwake = TRUE;
    c->se = se;
    W(SE_GENI_S_IRQ_EN, RXBITS);
    W(SE_GENI_M_IRQ_EN, RXBITS);
    c->ready = TRUE;
    g_verbose = FALSE;
    WdfTimerStart(c->poll, WDF_REL_TIMEOUT_IN_MS(50));
    st = AddChild(c);
    c->childAdded = NT_SUCCESS(st);
    LOG("bt: HCI transport up, child PDO st=%08X (stray irqs before ready: %lu)", st, c->rdrop);
    return TRUE;
}

/* FALSE = Windows has not let go of the radio yet; the chip stays powered */
static BOOLEAN RadioDown(PFDO_CTX c)
{
    LARGE_INTEGER to; PUCHAR se; ULONG i; WDFREQUEST req;
    if (c->child) {
        NTSTATUS st = WdfPdoMarkMissing(c->child);
        c->child = NULL; c->childAdded = FALSE;
        if (!NT_SUCCESS(st)) FLog("mark missing st=%08X", st);
    }
    to.QuadPart = -10000LL * 1000;
    /* 31 Dec: a program frozen in standby can keep a handle on the old device for hours. Windows has already sent
     * the surprise removal then, so 3 s after that the chip may go off; RadioUp waits for the handle later. */
    for (i = 0; i < 20; i++) {
        if (KeWaitForSingleObject(&c->childGone, Executive, KernelMode, FALSE, &to) == STATUS_SUCCESS) break;
        if (i >= 3 && KeReadStateEvent(&c->childDead) && Param(L"OffWhileHeld", 1)) { c->lingering = TRUE; break; }
    }
    if (i == 20) return FALSE;
    WdfSpinLockAcquire(c->txLock); c->ready = FALSE; WdfSpinLockRelease(c->txLock);
    WdfTimerStop(c->poll, TRUE);
    se = c->se;
    if (se) {
        WdfInterruptAcquireLock(c->irq);
        W(SE_IRQ_EN, 0); W(SE_GENI_M_IRQ_EN, 0); W(SE_GENI_S_IRQ_EN, 0);
        W(SE_GENI_M_IRQ_CLEAR, 0xFFFFFFFF); W(SE_GENI_S_IRQ_CLEAR, 0xFFFFFFFF);
        c->rhead = c->rtail = 0;
        WdfInterruptReleaseLock(c->irq);
        KeFlushQueuedDpcs();
        WdfWorkItemFlush(c->ackWork);
        WdfSpinLockAcquire(c->txLock); WdfSpinLockRelease(c->txLock);      /* a sender still inside is done after this */
        WdfInterruptAcquireLock(c->irq);
        c->se = NULL;
        c->maskSave = c->seMask; c->seMask = NULL;      /* the interrupt must not touch the port without its clock */
        WdfInterruptReleaseLock(c->irq);
        MmUnmapIoSpace(se, 0x4000);
        S6Vote(FALSE);
    }
    WdfSpinLockAcquire(c->pktLock);
    while (!IsListEmpty(&c->evtList)) ExFreePool(CONTAINING_RECORD(RemoveHeadList(&c->evtList), PKT, le));
    while (!IsListEmpty(&c->aclList)) ExFreePool(CONTAINING_RECORD(RemoveHeadList(&c->aclList), PKT, le));
    c->evtCount = c->aclCount = 0;
    WdfSpinLockRelease(c->pktLock);
    while (NT_SUCCESS(WdfIoQueueRetrieveNextRequest(c->evtQueue, &req))) WdfRequestComplete(req, STATUS_DEVICE_NOT_CONNECTED);
    while (NT_SUCCESS(WdfIoQueueRetrieveNextRequest(c->aclQueue, &req))) WdfRequestComplete(req, STATUS_DEVICE_NOT_CONNECTED);
    c->pkn = 0;
    SetOut(21, 0);
    return TRUE;
}

static VOID ControlLoop(PFDO_CTX c)
{
    BOOLEAN up = TRUE, pending = FALSE; ULONGLONG offAt = 0; ULONG lastTraffic = 0, fails = 0;
    for (;;) {
        LARGE_INTEGER to; ULONG force = 0; BOOLEAN want = TRUE; ULONGLONG t0;
        BOOLEAN off = c->dispOff != 0;
        to.QuadPart = -10000LL * (off ? 5000 : 2000);
        /* screen off and nothing left to do: sleep until the display or the charger changes */
        KeWaitForSingleObject(&c->ctl, Executive, KernelMode, FALSE, (off && !up && !pending) ? NULL : &to);
        off = c->dispOff != 0;
        if (!off) { offAt = 0; force = Param(L"Force", 0); if (force == 1) want = FALSE; }
        else {
            ULONGLONG now = KeQueryInterruptTime(); ULONG tr = c->cntTx + c->cntAcl;
            if (!offAt) { offAt = now; lastTraffic = tr; }
            if (!Param(L"StandbyOff", 0) || (!c->onBatt && !Param(L"OnAc", 0))) want = TRUE;
            else if (!up) want = FALSE;
            else if (now - offAt >= (ULONGLONG)Param(L"OffDelaySec", 30) * 10000000ULL) {
                if (tr - lastTraffic > 600) { FLog("standby: busy (%lu packets), radio stays on", tr - lastTraffic); offAt = now; lastTraffic = tr; }
                else want = FALSE;
            }
        }
        t0 = KeQueryInterruptTime();
        if (!want && (up || pending)) {
            BOOLEAN ok = RadioDown(c);
            if (ok && c->lingering) FLog("a sleeping program still holds the old device: chip off anyway");
            if (ok || !pending) FLog(ok ? "radio off in %lu ms" : "Windows still holds the radio after %lu ms", (ULONG)((KeQueryInterruptTime() - t0) / 10000));
            up = FALSE; pending = !ok; fails = 0;
        } else if (!want) fails = 0;
        else if (!up && fails < 3) {
            if (pending) {                               /* half way down: finish that first */
                if (!RadioDown(c)) { FLog("still waiting for Windows to let go"); continue; }
                pending = FALSE;
            }
            if (c->lingering) {                          /* the same device id may only come back when the old one is gone */
                LARGE_INTEGER w; w.QuadPart = -10000LL * 20000;
                if (KeWaitForSingleObject(&c->childGone, Executive, KernelMode, FALSE, &w) != STATUS_SUCCESS) { FLog("wake: old device still held after 20 s"); continue; }
                c->lingering = FALSE; FLog("wake: old device let go after %lu ms", (ULONG)((KeQueryInterruptTime() - t0) / 10000));
            }
            up = RadioUp(c);
            if (!up) fails++;
            FLog("radio %s in %lu ms, child %d", up ? "on" : "FAILED to start", (ULONG)((KeQueryInterruptTime() - t0) / 10000), c->childAdded);
        }
    }
}

static KSTART_ROUTINE BtThread;
static VOID BtThread(PVOID ctx)
{
    static const GUID disp = { 0x6fe69556, 0x704a, 0x47a0, { 0x8f, 0x24, 0xc2, 0x8d, 0x93, 0x6f, 0xda, 0x47 } };
    static const GUID acdc = { 0x5d3e9a59, 0xe9d5, 0x4b00, { 0xa6, 0xbd, 0xff, 0x34, 0xff, 0x51, 0x65, 0x48 } };
    PFDO_CTX c = (PFDO_CTX)ctx;
    GetBdAddr(c);
    if (RadioUp(c)) {
        PoRegisterPowerSettingCallback(NULL, &disp, PowerSetting, c, &c->cbDisp);
        PoRegisterPowerSettingCallback(NULL, &acdc, PowerSetting, c, &c->cbAc);
        ControlLoop(c);             /* never returns */
    }
    PsTerminateSystemThread(STATUS_SUCCESS);
}

/* Hang catcher: when a stuck CPU blocks debugger break-in, set this from WinDbg
   (ed pipapwr!g_PipaBugcheckSec 0n120) and the watchdog thread bugchecks (0xE2, manually initiated)
   that many seconds after driver load, so the debugger gets control with every CPU's state. */
volatile ULONG g_PipaBugcheckSec = 0;

static VOID HangCatcher(PVOID ctx)
{
    LARGE_INTEGER d; ULONGLONG t0 = KeQueryInterruptTime();
    UNREFERENCED_PARAMETER(ctx);
    d.QuadPart = -10000000LL;                 /* 1 s */
    for (;;) {
        ULONG lim = g_PipaBugcheckSec;
        KeDelayExecutionThread(KernelMode, FALSE, &d);
        if (lim && (KeQueryInterruptTime() - t0) / 10000000ULL >= lim) {
            DbgPrintEx(DPFLTR_IHVDRIVER_ID, DPFLTR_ERROR_LEVEL, "pipapwr: hang catcher firing after %lu s\n", lim);
            KeBugCheckEx(0xE2, 0x50495041, lim, 0, 0);
        }
    }
}

NTSTATUS DriverEntry(PDRIVER_OBJECT drv, PUNICODE_STRING path)
{
    WDF_DRIVER_CONFIG cfg;
    HANDLE th;
    {   /* arm from the service key: HangCatcherSec (DWORD), written by phase10 when claude\hang_catcher.txt exists */
        RTL_QUERY_REGISTRY_TABLE q[2]; ULONG v = 0, def = 0;
        RtlZeroMemory(q, sizeof(q));
        q[0].Flags = RTL_QUERY_REGISTRY_DIRECT | RTL_QUERY_REGISTRY_TYPECHECK;
        q[0].Name = L"HangCatcherSec"; q[0].EntryContext = &v;
        q[0].DefaultType = (REG_DWORD << RTL_QUERY_REGISTRY_TYPECHECK_SHIFT) | REG_DWORD;
        q[0].DefaultData = &def; q[0].DefaultLength = sizeof(ULONG);
        if (NT_SUCCESS(RtlQueryRegistryValues(RTL_REGISTRY_ABSOLUTE, path->Buffer, q, NULL, NULL)) && v) {
            g_PipaBugcheckSec = v;
            DbgPrintEx(DPFLTR_IHVDRIVER_ID, DPFLTR_ERROR_LEVEL, "pipapwr: hang catcher armed: bugcheck 0xE2 after %lu s\n", v);
        }
    }
    if (NT_SUCCESS(PsCreateSystemThread(&th, THREAD_ALL_ACCESS, NULL, NULL, NULL, HangCatcher, NULL))) ZwClose(th);
    WDF_DRIVER_CONFIG_INIT(&cfg, PwrDeviceAdd);
    return WdfDriverCreate(drv, path, WDF_NO_OBJECT_ATTRIBUTES, &cfg, WDF_NO_HANDLE);
}

NTSTATUS PwrDeviceAdd(WDFDRIVER drv, PWDFDEVICE_INIT init)
{
    WDF_PNPPOWER_EVENT_CALLBACKS pnp; WDFDEVICE dev; WDF_OBJECT_ATTRIBUTES a; NTSTATUS st;
    WDF_INTERRUPT_CONFIG ic; WDF_IO_QUEUE_CONFIG qc; PFDO_CTX c;
    UNREFERENCED_PARAMETER(drv);
    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnp);
    pnp.EvtDeviceD0Entry = PwrD0Entry;
    WdfDeviceInitSetPnpPowerEventCallbacks(init, &pnp);
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&a, FDO_CTX);
    st = WdfDeviceCreate(&init, &a, &dev);
    if (!NT_SUCCESS(st)) return st;
    c = FdoCtx(dev); c->dev = dev;
    InitializeListHead(&c->evtList); InitializeListHead(&c->aclList);
    c->caps.MaxAclTransferInSize = MAX_PKT;
    c->caps.ScoSupport = ScoSupportHCIBypass;
    c->caps.MaxScoChannels = 1;
    c->caps.IsDeviceIdleCapable = FALSE;
    c->caps.IsDeviceWakeCapable = FALSE;
    WDF_OBJECT_ATTRIBUTES_INIT(&a); a.ParentObject = dev;
    st = WdfSpinLockCreate(&a, &c->pktLock); if (!NT_SUCCESS(st)) return st;
    st = WdfSpinLockCreate(&a, &c->txLock); if (!NT_SUCCESS(st)) return st;
    st = WdfSpinLockCreate(&a, &c->parseLock); if (!NT_SUCCESS(st)) return st;
    KeInitializeEvent(&c->wakeAck, NotificationEvent, FALSE);
    KeInitializeEvent(&c->childGone, NotificationEvent, FALSE); KeInitializeEvent(&c->childDead, NotificationEvent, FALSE);
    KeInitializeEvent(&c->ctl, SynchronizationEvent, FALSE);
    c->ibsAwake = TRUE;
    {
        WDF_WORKITEM_CONFIG wc; WDF_OBJECT_ATTRIBUTES wa;
        WDF_WORKITEM_CONFIG_INIT(&wc, AckWork); wc.AutomaticSerialization = FALSE;
        WDF_OBJECT_ATTRIBUTES_INIT(&wa); wa.ParentObject = dev;
        st = WdfWorkItemCreate(&wc, &wa, &c->ackWork); if (!NT_SUCCESS(st)) return st;
    }
    {
        WDF_TIMER_CONFIG tc; WDF_OBJECT_ATTRIBUTES ta;
        WDF_TIMER_CONFIG_INIT_PERIODIC(&tc, RxPoll, 50);
        tc.AutomaticSerialization = FALSE;
        WDF_OBJECT_ATTRIBUTES_INIT(&ta); ta.ParentObject = dev;
        st = WdfTimerCreate(&tc, &ta, &c->poll); if (!NT_SUCCESS(st)) return st;
    }
    WDF_INTERRUPT_CONFIG_INIT(&ic, BtIsr, BtDpc);
    st = WdfInterruptCreate(dev, &ic, WDF_NO_OBJECT_ATTRIBUTES, &c->irq);
    LOG("interrupt create st=%08X", st);
    if (!NT_SUCCESS(st)) return st;
    /* forwarded BTHX requests; passive because WRITE_HCI does polled TX under a wait lock */
    WDF_IO_QUEUE_CONFIG_INIT(&qc, WdfIoQueueDispatchParallel);
    qc.EvtIoDeviceControl = FdoIoctl;
    qc.EvtIoInternalDeviceControl = FdoIoctl;
    qc.PowerManaged = WdfFalse;
    WDF_OBJECT_ATTRIBUTES_INIT(&a); a.ExecutionLevel = WdfExecutionLevelPassive;
    st = WdfIoQueueCreate(dev, &qc, &a, &c->ioQueue); if (!NT_SUCCESS(st)) return st;
    WDF_IO_QUEUE_CONFIG_INIT(&qc, WdfIoQueueDispatchManual);
    qc.PowerManaged = WdfFalse;
    st = WdfIoQueueCreate(dev, &qc, WDF_NO_OBJECT_ATTRIBUTES, &c->evtQueue); if (!NT_SUCCESS(st)) return st;
    st = WdfIoQueueCreate(dev, &qc, WDF_NO_OBJECT_ATTRIBUTES, &c->aclQueue);
    return st;
}

NTSTATUS PwrD0Entry(WDFDEVICE dev, WDF_POWER_DEVICE_STATE prev)
{
    PFDO_CTX c = FdoCtx(dev); ULONG i;
    LOG("D0 entry (from D%d)", (int)prev - 1);
    if (c->started) {
        /* resume: BT_EN stays high, so the controller keeps its firmware; re-assert our SE6 clock vote and
         * the RX interrupt enables in case the QUP lost them (full re-init on loss is not implemented yet) */
        PUCHAR g = MapPhys(GCC_VOTE_PAGE, 0x1000), se = c->se;
        if (g) { WRITE_REGISTER_ULONG((volatile ULONG *)(g + 0x8), READ_REGISTER_ULONG((volatile ULONG *)(g + 0x8)) | (1u << 16)); MmUnmapIoSpace(g, 0x1000); }
        if (se && c->ready) {
            LOG("resume: se6 fw=%08X s_en=%08X status=%08X", R(GENI_FW_REVISION_RO), R(SE_GENI_S_IRQ_EN), R(SE_GENI_STATUS));
            W(SE_GENI_S_IRQ_EN, RXBITS); W(SE_GENI_M_IRQ_EN, RXBITS); W(SE_IRQ_EN, R(SE_IRQ_EN) | 0xC);
            if (!(R(SE_GENI_STATUS) & (1u << 12))) W(SE_GENI_S_CMD0, 1u << 27);   /* receiver stopped: restart */
        }
        return STATUS_SUCCESS;
    }
    c->started = TRUE;
    SmmuMapPcie();
    SpmiProbe();
    { static BOOLEAN once; if (!once) { once = TRUE; GpuProbe(); } }
    if (!c->battAdded) {
        NTSTATUS bst = AddSimpleChild(c, L"PIPA\\PM8150B_BATT", L"01", L"pipa Battery");
        c->battAdded = NT_SUCCESS(bst);
        LOG("battery child PDO st=%08X (kdquick)", bst);
    }
    if (!c->audioAdded) {   /* 11 Dec: pipa audio (ADSP + 4x AW88261) runs on its own child PDO */
        NTSTATUS ast = AddSimpleChild(c, L"PIPA\\PIPAAUDIO", L"01", L"pipa Audio");
        c->audioAdded = NT_SUCCESS(ast);
        LOG("audio child PDO st=%08X", ast);
    }
    {   /* uart6's interrupt gets connected right after this callback: clock SE6 and mask it first */
        PUCHAR g = MapPhys(GCC_VOTE_PAGE, 0x1000), se;
        if (g) { WRITE_REGISTER_ULONG((volatile ULONG *)(g + 0x8), READ_REGISTER_ULONG((volatile ULONG *)(g + 0x8)) | (1u << 16)); MmUnmapIoSpace(g, 0x1000); }
        KeStallExecutionProcessor(100);
        se = c->seMask = MapPhys(SE6_BASE, 0x4000);
        if (se) {
            LOG("se6 before mask: se_irq_en=%08X m_en=%08X s_en=%08X m_st=%08X s_st=%08X", R(SE_IRQ_EN), R(SE_GENI_M_IRQ_EN),
                R(SE_GENI_S_IRQ_EN), R(SE_GENI_M_IRQ_STATUS), R(SE_GENI_S_IRQ_STATUS));
            W(SE_IRQ_EN, 0); W(SE_GENI_M_IRQ_EN, 0); W(SE_GENI_S_IRQ_EN, 0);
            W(SE_GENI_M_IRQ_CLEAR, 0xFFFFFFFF); W(SE_GENI_S_IRQ_CLEAR, 0xFFFFFFFF);
        }
    }
    for (i = 16; i <= 19; i++) SetFunc(i, 1 /* qup6 */, PULL_UP, 1 /* 4 mA */);
    SetOut(21, 1);                         /* BT_EN */
    KeStallExecutionProcessor(20000);
    SetOut(20, 1);                         /* WLAN_EN */
    KeStallExecutionProcessor(20000);
    Show("wlan_en", 20); Show("bt_en", 21);
    {
        HANDLE th; NTSTATUS st = PsCreateSystemThread(&th, THREAD_ALL_ACCESS, NULL, NULL, NULL, BtThread, c);
        LOG("bt thread start st=%08X", st);
        if (NT_SUCCESS(st)) ZwClose(th);
    }
    return STATUS_SUCCESS;
}
