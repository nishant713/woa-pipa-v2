/*
 * camss_stage2.c - Stage 2 Front Camera (hi846) CSIPHY4 + CSID2 + VFE_LITE0 RAW10 capture.
 * 13 Dec (Claude): the stock pipa dtbo puts the front sensor (cam-sensor@1, CCI master 1, MCLK3,
 * reset gpio109) on csiphy-sd-index 4, not 3 (rear OV13B10 = csiphy 1, as in Linux). The "csiphy3"
 * names below now drive CSIPHY4: base 0x0AC72000, cam_cc_csi4phytimer 0x6080/0x6098, csiphy4 0x609C.
 *
 * Addresses & sequences verified directly from pipa.dts, sm8250.dtsi,
 * camcc-sm8250.c, clk-alpha-pll.c, camss-csiphy-3ph-1-0.c, camss-csid-gen2.c,
 * camss-vfe-480.c, camss-vfe.c, and hi846.c.
 */
#include "pipacam_common.h"
#include "hi846_tables.h"

/* ---------------- CAM_CC PLL0 & Stage 2 Clocks ---------------- */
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

#define CAMCC_CSI3PHYTIMER_RCGR     0x6080u   /* 13 Dec (Claude): really CSI4PHYTIMER - stock pipa dtbo: front cam qcom,cam-sensor@1 csiphy-sd-index = 4 */
#define CAMCC_CSI3PHYTIMER_CBCR     0x6098u   /* cam_cc_csi4phytimer_clk */
#define CAMCC_CSIPHY3_CBCR          0x609Cu   /* cam_cc_csiphy4_clk */
#define CAMCC_SLOW_AHB_RCGR         0x7058u
#define CAMCC_CPHY_RX_RCGR          0xA068u
#define CAMCC_IFE_LITE_RCGR         0xC000u
#define CAMCC_IFE_LITE_CBCR         0xC018u
#define CAMCC_IFE_LITE_CSID_RCGR    0xC01Cu
#define CAMCC_IFE_LITE_CSID_CBCR    0xC034u
#define CAMCC_IFE_LITE_CPHY_RX_CBCR 0xC03Cu
#define CAMCC_IFE_LITE_AHB_CBCR     0xC040u
#define CAMCC_IFE_LITE_AXI_CBCR     0xC044u
#define CAMCC_CAMNOC_RCGR           0xC0F8u

/* RCG2 CFG_RCGR: src_sel in [10:8], src_div (hid = 2*div - 1) in [4:0]
 * cam_cc_parent_map_0: 0=BI_TCXO, 2=PLL0_OUT_EVEN(600MHz), 3=PLL0_OUT_ODD(400MHz) */
#define RCG_CFG(src, hid)           ((((src) & 7u) << 8) | ((hid) & 0x1Fu))

static BOOLEAN EnableCamCcPll0(PUCHAR camcc)
{
    ULONG mode = R32(camcc, CAMCC_PLL0_OFF + PLL_MODE_OFF);
    ULONG opm  = R32(camcc, CAMCC_PLL0_OFF + PLL_OPMODE_OFF);
    ULONG uctl = R32(camcc, CAMCC_PLL0_OFF + PLL_USER_CTL_OFF);
    ULONG post = 0;

    LogLine("pll0: pre mode=%08X opmode=%08X l=%08X uctl=%08X status=%08X",
            mode, opm, R32(camcc, CAMCC_PLL0_OFF + PLL_L_VAL_OFF), uctl,
            R32(camcc, CAMCC_PLL0_OFF + PLL_STATUS_OFF));

    if ((opm & PLL_RUN) && (mode & PLL_OUTCTRL) && (mode & PLL_LOCK_DET)) {
        LogLine("pll0: already running & locked (l=%08X uctl=%08X)",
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
        LogLine("pll0: LOCK TIMEOUT mode=%08X status=%08X", post,
                R32(camcc, CAMCC_PLL0_OFF + PLL_STATUS_OFF));
        return FALSE;
    }

    uctl = R32(camcc, CAMCC_PLL0_OFF + PLL_USER_CTL_OFF) | PLL_OUT_MASK;
    W32(camcc, CAMCC_PLL0_OFF + PLL_USER_CTL_OFF, uctl);
    W32(camcc, CAMCC_PLL0_OFF + PLL_MODE_OFF, post | PLL_OUTCTRL);
    LogLine("pll0: LOCKED mode=%08X uctl=%08X status=%08X",
            R32(camcc, CAMCC_PLL0_OFF + PLL_MODE_OFF), uctl,
            R32(camcc, CAMCC_PLL0_OFF + PLL_STATUS_OFF));
    return TRUE;
}

static BOOLEAN EnableStage2Clocks(PUCHAR camcc)
{
    BOOLEAN ok = TRUE;

    if (!EnableCamCcPll0(camcc)) {
        return FALSE;
    }

    ok &= ConfigRcgRaw(camcc, "camnoc_axi_400m",    CAMCC_CAMNOC_RCGR,        RCG_CFG(3, 0),  FALSE);
    ok &= ConfigRcgRaw(camcc, "slow_ahb_80m",       CAMCC_SLOW_AHB_RCGR,      RCG_CFG(2, 14), TRUE);
    ok &= ConfigRcgRaw(camcc, "cphy_rx_400m",       CAMCC_CPHY_RX_RCGR,       RCG_CFG(3, 0),  FALSE);
    ok &= ConfigRcgRaw(camcc, "csi3phytimer_300m",  CAMCC_CSI3PHYTIMER_RCGR,  RCG_CFG(2, 3),  FALSE);
    ok &= ConfigRcgRaw(camcc, "ife_lite_400m",      CAMCC_IFE_LITE_RCGR,      RCG_CFG(3, 0),  FALSE);
    ok &= ConfigRcgRaw(camcc, "ife_lite_csid_400m", CAMCC_IFE_LITE_CSID_RCGR, RCG_CFG(3, 0),  FALSE);

    ok &= EnableBranch(camcc, "cam_cc_csi3phytimer",  CAMCC_CSI3PHYTIMER_CBCR,     20000);
    ok &= EnableBranch(camcc, "cam_cc_csiphy3",       CAMCC_CSIPHY3_CBCR,          20000);
    ok &= EnableBranch(camcc, "cam_cc_ife_lite_ahb",  CAMCC_IFE_LITE_AHB_CBCR,     20000);
    ok &= EnableBranch(camcc, "cam_cc_ife_lite_axi",  CAMCC_IFE_LITE_AXI_CBCR,     20000);
    ok &= EnableBranch(camcc, "cam_cc_ife_lite",      CAMCC_IFE_LITE_CBCR,         20000);
    ok &= EnableBranch(camcc, "cam_cc_ife_lite_cphy", CAMCC_IFE_LITE_CPHY_RX_CBCR, 20000);
    ok &= EnableBranch(camcc, "cam_cc_ife_lite_csid", CAMCC_IFE_LITE_CSID_CBCR,    20000);
    return ok;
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
        LogLine("smmu: skipped by flag/param");
        return;
    }

    LogLine("smmu: mapping APPS SMMU @ %08llX (logging before access)...", APPS_SMMU_PA);
    LogFlush();

    st->Base = MapPhys(APPS_SMMU_PA, APPS_SMMU_SZ);
    if (!st->Base) {
        LogLine("smmu: MapPhys failed");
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

    LogLine("smmu: cr0=%08X (clientpd=%u usfcfg=%u) idr0=%08X (smrg=%lu) idr1=%08X (cb=%lu cbOff=%X) gfsr=%08X syn0=%08X syn1=%08X",
            cr0, (cr0 & 1u), ((cr0 >> 10) & 1u), idr0, nSmg, idr1, nCb, cbOff,
            gfsr, R32(st->Base, SMMU_GFSYNR0), R32(st->Base, SMMU_GFSYNR1));
    if (cbOff + nCb * pg > APPS_SMMU_SZ || nSmg > 128u) {
        LogLine("smmu: unexpected layout, skip");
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
            LogLine("smmu: existing cam-range slot %3lu smr=%08X s2cr=%08X", i, smr, s2cr);
        }
    }

    if (cr0 & 1u) {
        LogLine("smmu: CLIENTPD=1 (global bypass active); no SMR write needed");
        return;
    }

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
        LogLine("smmu: WARNING no free context bank!");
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
        st->Cb = cb;
        st->CbModified = TRUE;
        LogLine("smmu: using cb%lu cbar=%08X cba2r=%08X sctlr=%08X",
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
                    LogLine("smmu: slot %2lu read-only/locked (smr=%08X), skipping", cand, smrRead);
                    minSlot = cand + 1u;
                }
            }
            if (slot == nSmg) {
                LogLine("smmu: no writable free SMR slot for sid %03X", camSids[k]);
                break;
            }
            LogLine("smmu: sid %03X -> slot %2lu smr=%08X s2cr=%08X",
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
        LogLine("smmu: teardown gfsr=%08X syn0=%08X syn1=%08X cb_fsr=%08X cb_far=%08X:%08X",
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
    }
    KeMemoryBarrier();
    UnmapPhys(st->Base, APPS_SMMU_SZ);
    st->Base = NULL;
}

/* ---------------- CSIPHY3 (0x0AC70000) ---------------- */
#define CSIPHY3_PA                  0x0AC72000ull   /* CSIPHY4 (sm8250.dtsi camss reg "csiphy4") */
#define CSIPHY3_SZ                  0x1000u
#define CSIPHY_CMN_OFF              0x800u
#define CSIPHY_STATUS_OFF           0x0B0u
#define CSIPHY_CTRL(n)              (CSIPHY_CMN_OFF + 4u * (n))
#define CSIPHY_STATUS(n)            (CSIPHY_CMN_OFF + CSIPHY_STATUS_OFF + 4u * (n))

#define P_DEF   0u
#define P_STL   1u
#define P_DNP   2u
#define P_SKEW  3u

typedef struct _CSIPHY_REG_OP {
    USHORT Off;
    UCHAR  Val;
    UCHAR  Type;
} CSIPHY_REG_OP;

/* SM8250 GEN2 1.2.1 2PH table from drivers/media/platform/qcom/camss/camss-csiphy-3ph-1-0.c */
static const CSIPHY_REG_OP g_csiphy_sm8250[] = {
    { 0x0030, 0x00, P_DEF }, { 0x0900, 0x05, P_DEF }, { 0x0908, 0x10, P_DEF }, { 0x0904, 0x00, P_DEF },
    { 0x0904, 0x07, P_DEF }, { 0x0004, 0x0C, P_DEF }, { 0x002C, 0x01, P_DEF }, { 0x0034, 0x07, P_DEF },
    { 0x0010, 0x02, P_DEF }, { 0x001C, 0x08, P_DEF }, { 0x003C, 0xB8, P_DEF }, { 0x0008, 0x10, P_STL },
    { 0x0000, 0x8D, P_DEF }, { 0x000C, 0x00, P_DNP }, { 0x0038, 0xFE, P_DEF }, { 0x0014, 0x60, P_DEF },
    { 0x0028, 0x00, P_DNP }, { 0x0024, 0x00, P_DNP }, { 0x0800, 0x02, P_DEF }, { 0x0884, 0x01, P_DEF },
    { 0x0730, 0x00, P_DEF }, { 0x0C80, 0x05, P_DEF }, { 0x0C88, 0x10, P_DEF }, { 0x0C84, 0x00, P_DEF },
    { 0x0C84, 0x07, P_DEF }, { 0x0704, 0x0C, P_DEF }, { 0x072C, 0x01, P_DEF }, { 0x0734, 0x07, P_DEF },
    { 0x0710, 0x02, P_DEF }, { 0x071C, 0x08, P_DEF }, { 0x073C, 0xB8, P_DEF }, { 0x0708, 0x10, P_STL },
    { 0x0700, 0x80, P_DEF }, { 0x070C, 0xA5, P_DEF }, { 0x0738, 0x1F, P_DEF }, { 0x0714, 0x60, P_DEF },
    { 0x0728, 0x04, P_DEF }, { 0x0724, 0x00, P_DNP }, { 0x0800, 0x02, P_DEF }, { 0x0884, 0x01, P_DEF },
    { 0x0230, 0x00, P_DEF }, { 0x0A00, 0x05, P_DEF }, { 0x0A08, 0x10, P_DEF }, { 0x0A04, 0x00, P_DEF },
    { 0x0A04, 0x07, P_DEF }, { 0x0204, 0x0C, P_DEF }, { 0x022C, 0x01, P_DEF }, { 0x0234, 0x07, P_DEF },
    { 0x0210, 0x02, P_DEF }, { 0x021C, 0x08, P_DEF }, { 0x023C, 0xB8, P_DEF }, { 0x0208, 0x10, P_STL },
    { 0x0200, 0x8D, P_DEF }, { 0x020C, 0x00, P_DNP }, { 0x0238, 0xFE, P_DEF }, { 0x0214, 0x60, P_DEF },
    { 0x0228, 0x00, P_DNP }, { 0x0224, 0x00, P_DNP }, { 0x0800, 0x02, P_DEF }, { 0x0884, 0x01, P_DEF },
    { 0x0430, 0x00, P_DEF }, { 0x0B00, 0x05, P_DEF }, { 0x0B08, 0x10, P_DEF }, { 0x0B04, 0x00, P_DEF },
    { 0x0B04, 0x07, P_DEF }, { 0x0404, 0x0C, P_DEF }, { 0x042C, 0x01, P_DEF }, { 0x0434, 0x07, P_DEF },
    { 0x0410, 0x02, P_DEF }, { 0x041C, 0x08, P_DEF }, { 0x043C, 0xB8, P_DEF }, { 0x0408, 0x10, P_STL },
    { 0x0400, 0x8D, P_DEF }, { 0x040C, 0x00, P_DNP }, { 0x0438, 0xFE, P_DEF }, { 0x0414, 0x60, P_DEF },
    { 0x0428, 0x00, P_DNP }, { 0x0424, 0x00, P_DNP }, { 0x0800, 0x02, P_DEF }, { 0x0884, 0x01, P_DEF },
    { 0x0630, 0x00, P_DEF }, { 0x0C00, 0x05, P_DEF }, { 0x0C08, 0x10, P_DEF }, { 0x0C04, 0x00, P_DEF },
    { 0x0C04, 0x07, P_DEF }, { 0x0604, 0x0C, P_DEF }, { 0x062C, 0x01, P_DEF }, { 0x0634, 0x07, P_DEF },
    { 0x0610, 0x02, P_DEF }, { 0x061C, 0x08, P_DEF }, { 0x063C, 0xB8, P_DEF }, { 0x0608, 0x10, P_STL },
    { 0x0600, 0x8D, P_DEF }, { 0x060C, 0x00, P_DNP }, { 0x0638, 0xFE, P_DEF }, { 0x0614, 0x60, P_DEF },
    { 0x0628, 0x00, P_DNP }, { 0x0624, 0x00, P_DNP }, { 0x0800, 0x02, P_DEF }, { 0x0884, 0x01, P_DEF },
};

static VOID Csiphy3ResetAndEnable(PUCHAR phy, ULONG settleCnt)
{
    ULONG i, ver;

    W32(phy, CSIPHY_CTRL(0), 0x1u);
    MsSleep(6);
    W32(phy, CSIPHY_CTRL(0), 0x0u);

    W32(phy, CSIPHY_CTRL(6), 0x2u); /* SHOW_REV_ID */
    ver = (R32(phy, CSIPHY_STATUS(12)) & 0xFFu)
        | ((R32(phy, CSIPHY_STATUS(13)) & 0xFFu) << 8)
        | ((R32(phy, CSIPHY_STATUS(14)) & 0xFFu) << 16)
        | ((R32(phy, CSIPHY_STATUS(15)) & 0xFFu) << 24);
    LogLine("csiphy4: hw_version=%08X settle_cnt=0x%02lX", ver, settleCnt);

    /* 2 data lanes (pos 0, 1) + clock lane: BIT(7) | BIT(0) | BIT(2) = 0x85 */
    W32(phy, CSIPHY_CTRL(5), 0x85u);
    W32(phy, CSIPHY_CTRL(6), 0x01u); /* COMMON_PWRDN_B */
    W32(phy, CSIPHY_CTRL(7), 0x02u);
    W32(phy, CSIPHY_CTRL(0), 0x00u);

    for (i = 0; i < RTL_NUMBER_OF(g_csiphy_sm8250); i++) {
        ULONG val;
        if (g_csiphy_sm8250[i].Type == P_DNP || g_csiphy_sm8250[i].Type == P_SKEW) {
            continue;
        }
        val = (g_csiphy_sm8250[i].Type == P_STL) ? (settleCnt & 0xFFu) : (ULONG)g_csiphy_sm8250[i].Val;
        W32(phy, g_csiphy_sm8250[i].Off, val);
    }

    for (i = 11; i < 22; i++) {
        W32(phy, CSIPHY_CTRL(i), 0u);
    }
    LogLine("csiphy4: lanes enabled ctrl5=%08X ctrl6=%08X st0=%08X",
            R32(phy, CSIPHY_CTRL(5)), R32(phy, CSIPHY_CTRL(6)), R32(phy, CSIPHY_STATUS(0)));
}

static VOID Csiphy3ClearStatus(PUCHAR phy)
{
    ULONG i;
    for (i = 0; i < 11u; i++) {
        ULONG v = R32(phy, CSIPHY_STATUS(i)) & 0xFFu;
        W32(phy, CSIPHY_CTRL(22u + i), v);
    }
    W32(phy, CSIPHY_CTRL(10), 1u);
    W32(phy, CSIPHY_CTRL(10), 0u);
    for (i = 22u; i < 33u; i++) {
        W32(phy, CSIPHY_CTRL(i), 0u);
    }
}

static VOID Csiphy3LogStatus(PUCHAR phy, PCSTR tag)
{
    LogLine("csiphy4 %s st[0..10]=%02X %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X",
            tag,
            R32(phy, CSIPHY_STATUS(0)) & 0xFFu, R32(phy, CSIPHY_STATUS(1)) & 0xFFu,
            R32(phy, CSIPHY_STATUS(2)) & 0xFFu, R32(phy, CSIPHY_STATUS(3)) & 0xFFu,
            R32(phy, CSIPHY_STATUS(4)) & 0xFFu, R32(phy, CSIPHY_STATUS(5)) & 0xFFu,
            R32(phy, CSIPHY_STATUS(6)) & 0xFFu, R32(phy, CSIPHY_STATUS(7)) & 0xFFu,
            R32(phy, CSIPHY_STATUS(8)) & 0xFFu, R32(phy, CSIPHY_STATUS(9)) & 0xFFu,
            R32(phy, CSIPHY_STATUS(10)) & 0xFFu);
}

static VOID Csiphy3Disable(PUCHAR phy)
{
    W32(phy, CSIPHY_CTRL(5), 0u);
    W32(phy, CSIPHY_CTRL(6), 0u);
}

/* ---------------- VFE_LITE0 (0x0ACD9000) & CSID2 (0x0ACD9200) ---------------- */
#define VFE_LITE0_PA            0x0ACD9000ull
#define VFE_LITE0_SZ            0x2200u
#define CSID2_OFF               0x0200u

/* VFE Lite registers (vfe_is_lite = true) */
#define VFE_HW_VERSION          0x0000u
#define VFE_GLOBAL_RESET_CMD    0x000Cu
#define VFE_REG_UPDATE_CMD      0x0020u
#define VFE_IRQ_CMD             0x0024u
#define VFE_IRQ_MASK(n)         (0x0028u + 4u * (n))
#define VFE_IRQ_CLEAR(n)        (0x0034u + 4u * (n))
#define VFE_IRQ_STATUS(n)       (0x0040u + 4u * (n))
#define VFE_IRQ_RESET_ACK       (1u << 17)
#define VFE_IRQ_BUS_TOP         (1u << 4)

#define VFE_BUS_BASE            0x1A00u
#define VFE_BUS_WM_CGC_OVERRIDE (VFE_BUS_BASE + 0x008u)
#define VFE_BUS_IRQ_MASK(n)     (VFE_BUS_BASE + 0x018u + 4u * (n))
#define VFE_BUS_IRQ_CLEAR(n)    (VFE_BUS_BASE + 0x020u + 4u * (n))
#define VFE_BUS_IRQ_STATUS(n)   (VFE_BUS_BASE + 0x028u + 4u * (n))
#define VFE_BUS_IRQ_CLR_GLOBAL  (VFE_BUS_BASE + 0x030u)
#define VFE_BUS_WM_TEST_BUS     (VFE_BUS_BASE + 0x0DCu)
#define VFE_BUS_WM_CFG(wm)      (VFE_BUS_BASE + 0x200u + 0x100u * (wm))
#define VFE_BUS_WM_IMAGE_ADDR(wm) (VFE_BUS_BASE + 0x204u + 0x100u * (wm))
#define VFE_BUS_WM_FRAME_INCR(wm) (VFE_BUS_BASE + 0x208u + 0x100u * (wm))
#define VFE_BUS_WM_IMAGE_CFG_0(wm) (VFE_BUS_BASE + 0x20Cu + 0x100u * (wm))
#define VFE_BUS_WM_IMAGE_CFG_2(wm) (VFE_BUS_BASE + 0x214u + 0x100u * (wm))
#define VFE_BUS_WM_PACKER_CFG(wm)  (VFE_BUS_BASE + 0x218u + 0x100u * (wm))
#define VFE_BUS_WM_IRQ_SUB_PER(wm) (VFE_BUS_BASE + 0x230u + 0x100u * (wm))
#define VFE_BUS_WM_IRQ_SUB_PAT(wm) (VFE_BUS_BASE + 0x234u + 0x100u * (wm))
#define VFE_BUS_WM_FDROP_PER(wm)   (VFE_BUS_BASE + 0x238u + 0x100u * (wm))
#define VFE_BUS_WM_FDROP_PAT(wm)   (VFE_BUS_BASE + 0x23Cu + 0x100u * (wm))
#define VFE_BUS_WM_BURST_LIM(wm)   (VFE_BUS_BASE + 0x264u + 0x100u * (wm))

#define VFE_BUS_RDI0_RUP        (1u << 0)
#define VFE_BUS_COMP0_DONE      (1u << 4)

/* CSID Lite registers (csid_is_lite = true, base = vfe_lite0 + 0x200) */
#define CSID_HW_VERSION         0x000u
#define CSID_RST_STROBES        0x010u
#define CSID_RX_IRQ_STATUS      0x020u
#define CSID_RX_IRQ_MASK        0x024u
#define CSID_RX_IRQ_CLEAR       0x028u
#define CSID_RDI0_IRQ_STATUS    0x030u
#define CSID_RDI0_IRQ_MASK      0x034u
#define CSID_RDI0_IRQ_CLEAR     0x038u
#define CSID_TOP_IRQ_STATUS     0x070u
#define CSID_TOP_IRQ_MASK       0x074u
#define CSID_TOP_IRQ_CLEAR      0x078u
#define CSID_IRQ_CMD            0x080u
#define CSID_CSI2_RX_CFG0       0x100u
#define CSID_CSI2_RX_CFG1       0x104u
#define CSID_RDI0_CFG0          0x200u
#define CSID_RDI0_CFG1          0x204u
#define CSID_RDI0_CTRL          0x208u
#define CSID_RDI0_FRM_DROP_PAT  0x20Cu
#define CSID_RDI0_FRM_DROP_PER  0x210u
#define CSID_RDI0_IRQ_SUB_PAT   0x214u
#define CSID_RDI0_IRQ_SUB_PER   0x218u
#define CSID_RDI0_PIX_DROP_PAT  0x224u
#define CSID_RDI0_PIX_DROP_PER  0x228u
#define CSID_RDI0_LINE_DROP_PAT 0x22Cu
#define CSID_RDI0_LINE_DROP_PER 0x230u
#define CSID_TPG_CTRL           0x600u
#define CSID_TPG_VC_CFG0        0x604u
#define CSID_TPG_VC_CFG1        0x608u
#define CSID_TPG_LFSR_SEED      0x60Cu
#define CSID_TPG_DT0_CFG0       0x610u
#define CSID_TPG_DT0_CFG1       0x614u
#define CSID_TPG_DT0_CFG2       0x618u
#define CSID_TPG_BARS_CFG       0x640u
#define CSID_TPG_BOX_CFG        0x644u

#define CAM_W                   1632u
#define CAM_H                   1224u
#define CAM_BPL                 2048u /* roundup(1632 * 10 / 8, 16) */
#define CAM_FRAME_BYTES         (CAM_BPL * CAM_H) /* 2,506,752 B */

static BOOLEAN VfeLiteResetAndArm(PUCHAR vfe, ULONG pa0)
{
    ULONG st = 0;

    LogLine("vfe_lite0: pre hw_version=%08X", R32(vfe, VFE_HW_VERSION));
    W32(vfe, VFE_IRQ_MASK(0), VFE_IRQ_RESET_ACK);
    W32(vfe, VFE_GLOBAL_RESET_CMD, (1u << 1)); /* GLOBAL_RESET_HW_AND_REG for lite */
    if (!PollSetMask(vfe, VFE_IRQ_STATUS(0), VFE_IRQ_RESET_ACK, 50000, &st)) {
        LogLine("vfe_lite0: reset timeout irq_st=%08X", st);
        return FALSE;
    }
    W32(vfe, VFE_IRQ_CLEAR(0), st);
    W32(vfe, VFE_IRQ_CMD, 1u);

    /* Arm VFE_LITE0 WM0 + IRQs */
    W32(vfe, VFE_IRQ_MASK(0), VFE_IRQ_RESET_ACK | VFE_IRQ_BUS_TOP);
    W32(vfe, VFE_BUS_IRQ_CLEAR(0), 0xFFFFFFFFu);
    W32(vfe, VFE_BUS_IRQ_CLR_GLOBAL, 1u);
    W32(vfe, VFE_BUS_IRQ_MASK(0), VFE_BUS_RDI0_RUP | VFE_BUS_COMP0_DONE);

    W32(vfe, VFE_BUS_WM_CGC_OVERRIDE, 0x03FFFFFFu);
    W32(vfe, VFE_BUS_WM_TEST_BUS, 0u);
    W32(vfe, VFE_BUS_WM_FRAME_INCR(0), CAM_FRAME_BYTES);
    W32(vfe, VFE_BUS_WM_BURST_LIM(0), 0xFu);
    W32(vfe, VFE_BUS_WM_IMAGE_CFG_0(0), 0xFFFFu);
    W32(vfe, VFE_BUS_WM_IMAGE_CFG_2(0), CAM_BPL);
    W32(vfe, VFE_BUS_WM_PACKER_CFG(0), 0u);
    W32(vfe, VFE_BUS_WM_FDROP_PER(0), 0u);
    W32(vfe, VFE_BUS_WM_FDROP_PAT(0), 1u);
    W32(vfe, VFE_BUS_WM_IRQ_SUB_PER(0), 0u);
    W32(vfe, VFE_BUS_WM_IRQ_SUB_PAT(0), 1u);
    W32(vfe, VFE_BUS_WM_CFG(0), (1u << 0) | (1u << 16)); /* EN | MODE_MIPI_RAW */
    W32(vfe, VFE_BUS_WM_IMAGE_ADDR(0), pa0);
    W32(vfe, VFE_REG_UPDATE_CMD, 1u); /* RDI0 reg update */

    LogLine("vfe_lite0: armed hw_ver=%08X wm_addr=%08X bpl=%u size=%u",
            R32(vfe, VFE_HW_VERSION), pa0, CAM_BPL, CAM_FRAME_BYTES);
    return TRUE;
}

static BOOLEAN Csid2ResetAndStart(PUCHAR csid, BOOLEAN useTpg)
{
    ULONG st = 0, cfg0;

    LogLine("csid2: pre hw_version=%08X", R32(csid, CSID_HW_VERSION));
    W32(csid, CSID_TOP_IRQ_CLEAR, 1u);
    W32(csid, CSID_IRQ_CMD, 1u);
    W32(csid, CSID_TOP_IRQ_MASK, 1u);
    W32(csid, CSID_IRQ_CMD, 1u);
    W32(csid, CSID_RST_STROBES, 0x1Eu);

    if (!PollSetMask(csid, CSID_TOP_IRQ_STATUS, 1u, 50000, &st)) {
        LogLine("csid2: reset timeout top_st=%08X", st);
        return FALSE;
    }
    W32(csid, CSID_TOP_IRQ_CLEAR, st);
    W32(csid, CSID_RX_IRQ_CLEAR, 0xFFFFFFFFu);
    W32(csid, CSID_RDI0_IRQ_CLEAR, 0xFFFFFFFFu);
    W32(csid, CSID_IRQ_CMD, 1u);

    /* Enable RX/RDI0 status bits so polling observes frame & packet/ECC status */
    W32(csid, CSID_RX_IRQ_MASK, 0xFFFFFFFFu);
    W32(csid, CSID_RDI0_IRQ_MASK, 0xFFFFFFFFu);

    if (useTpg) {
        W32(csid, CSID_TPG_VC_CFG0, (0u << 0) | (1u << 10) | (0u << 16));
        W32(csid, CSID_TPG_VC_CFG1, (0x740u << 0) | (0x3FFu << 12));
        W32(csid, CSID_TPG_LFSR_SEED, 0x12345678u);
        W32(csid, CSID_TPG_DT0_CFG0, ((CAM_H & 0x1FFFu) << 0) | ((CAM_W & 0x1FFFu) << 16));
        W32(csid, CSID_TPG_DT0_CFG1, 0x2Bu); /* MIPI_CSI2_DT_RAW10 */
        /* PAYLOAD_MODE = 1 (csid_testgen_modes[2] = Alternating 0x55/0xAA), ENCODE_FORMAT = 2 (RAW10) */
        W32(csid, CSID_TPG_DT0_CFG2, (1u << 0) | (0xBEu << 4) | (2u << 16));
        W32(csid, CSID_TPG_BARS_CFG, 0u);
        W32(csid, CSID_TPG_BOX_CFG, 0u);
        W32(csid, CSID_TPG_CTRL, (1u << 0) | (1u << 1) | (1u << 2) | ((2u - 1u) << 4) | (0x64u << 8) | (0xAu << 20));
    } else {
        W32(csid, CSID_TPG_CTRL, 0u);
    }

    /* RDI0: BYTE_CNTR | FMT_MEASURE | TIMESTAMP | DECODE_PAYLOAD_ONLY(0xF) | DT_RAW10(0x2B) | VC=0 | DT_ID=0 */
    cfg0 = (1u << 0) | (1u << 1) | (1u << 2) | (0xFu << 12) | (0x2Bu << 16);
    W32(csid, CSID_RDI0_CFG0, cfg0);
    W32(csid, CSID_RDI0_CFG1, 2u);
    W32(csid, CSID_RDI0_FRM_DROP_PER, 1u);
    W32(csid, CSID_RDI0_FRM_DROP_PAT, 0u);
    W32(csid, CSID_RDI0_IRQ_SUB_PER, 1u);
    W32(csid, CSID_RDI0_IRQ_SUB_PAT, 0u);
    W32(csid, CSID_RDI0_PIX_DROP_PER, 1u);
    W32(csid, CSID_RDI0_PIX_DROP_PAT, 0u);
    W32(csid, CSID_RDI0_LINE_DROP_PER, 1u);
    W32(csid, CSID_RDI0_LINE_DROP_PAT, 0u);
    W32(csid, CSID_RDI0_CTRL, 0u);
    W32(csid, CSID_RDI0_CFG0, cfg0 | (1u << 31)); /* ENABLE */

    /* CSI2_RX_CFG0: num_lanes-1=1 (2 lanes), dl0=0, dl1=1 (0x10 << 4 = 0x100), phy_num_sel=3 (CSIPHY3 << 20) */
    W32(csid, CSID_CSI2_RX_CFG0, (1u << 0) | (0x10u << 4) | (4u << 20));   /* phy_num_sel = csiphy id 4 (Linux csid-gen2) */
    W32(csid, CSID_CSI2_RX_CFG1, (1u << 0) | (1u << 6)); /* ECC_EN | MISR_EN */
    W32(csid, CSID_RDI0_CTRL, 1u); /* RESUME_AT_FRAME_BOUNDARY */

    LogLine("csid2: started (%s) hw_ver=%08X rx_cfg0=%08X rdi0_cfg0=%08X",
            useTpg ? "TPG" : "SENSOR", R32(csid, CSID_HW_VERSION),
            R32(csid, CSID_CSI2_RX_CFG0), R32(csid, CSID_RDI0_CFG0));
    return TRUE;
}

static VOID Csid2Stop(PUCHAR csid)
{
    W32(csid, CSID_TPG_CTRL, 0u);
    W32(csid, CSID_RDI0_CTRL, 0u);
    W32(csid, CSID_RDI0_CFG0, R32(csid, CSID_RDI0_CFG0) & ~(1u << 31));
}

/* ---------------- File Dump & Buffer Verification ---------------- */
static BOOLEAN WriteRawFile(PCWSTR dosPath, const UCHAR *buf, ULONG len)
{
    UNICODE_STRING path;
    OBJECT_ATTRIBUTES oa;
    IO_STATUS_BLOCK io;
    HANDLE h = NULL;
    NTSTATUS st;

    RtlInitUnicodeString(&path, dosPath);
    InitializeObjectAttributes(&oa, &path, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    st = ZwCreateFile(&h,
                      GENERIC_WRITE | SYNCHRONIZE,
                      &oa,
                      &io,
                      NULL,
                      FILE_ATTRIBUTE_NORMAL,
                      FILE_SHARE_READ,
                      FILE_OVERWRITE_IF,
                      FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE,
                      NULL,
                      0);
    if (!NT_SUCCESS(st)) {
        LogLine("dump: ZwCreateFile %ws failed st=%08X", dosPath, st);
        return FALSE;
    }
    st = ZwWriteFile(h, NULL, NULL, NULL, &io, (PVOID)buf, len, NULL, NULL);
    ZwClose(h);
    LogLine("dump: wrote %lu bytes to %ws -> st=%08X written=%Iu",
            len, dosPath, st, io.Information);
    return NT_SUCCESS(st);
}

static ULONG CountNonZeroBytes(const UCHAR *buf, ULONG len, ULONG *firstNonZeroOff)
{
    ULONG i, nz = 0;
    *firstNonZeroOff = 0xFFFFFFFFu;
    for (i = 0; i < len; i += 4) {
        ULONG w = *(const volatile ULONG *)(buf + i);
        if (w != 0u) {
            if (*firstNonZeroOff == 0xFFFFFFFFu) *firstNonZeroOff = i;
            nz += 4;
        }
    }
    return nz;
}

/* ---------------- Hi846 Program & Poll Loop ---------------- */
static BOOLEAN Hi846WriteTable(PUCHAR cci, PCSTR label, const HI846_REG_ENTRY *tbl, ULONG cnt)
{
    ULONG i, irq = 0;
    NTSTATUS st;
    for (i = 0; i < cnt; i++) {
        st = CciWriteReg16(cci, 1, 0x20, tbl[i].Reg, tbl[i].Val, &irq);
        if (!NT_SUCCESS(st)) {
            LogLine("hi846: %s write idx=%lu reg=%04X val=%04X FAILED st=%08X irq=%08X",
                    label, i, tbl[i].Reg, tbl[i].Val, st, irq);
            return FALSE;
        }
    }
    LogLine("hi846: %s wrote %lu regs OK", label, cnt);
    return TRUE;
}

static BOOLEAN PollCapture(PUCHAR vfe, PUCHAR csid, ULONG pa0, ULONG pa1, ULONG maxMs,
                           ULONG *outActiveBuf, ULONG *outCompCount, ULONG *outRupCount)
{
    ULONG t, curIdx = 0, rupCnt = 0, compCnt = 0;
    ULONG lastRx = 0, lastRdi = 0;

    *outActiveBuf = 0;
    for (t = 0; t < maxMs; t += 2) {
        ULONG vfeSt = R32(vfe, VFE_IRQ_STATUS(0));
        ULONG busSt = R32(vfe, VFE_BUS_IRQ_STATUS(0));
        ULONG rxSt  = R32(csid, CSID_RX_IRQ_STATUS);
        ULONG rdiSt = R32(csid, CSID_RDI0_IRQ_STATUS);

        if (rxSt) {
            lastRx |= rxSt;
            W32(csid, CSID_RX_IRQ_CLEAR, rxSt);
        }
        if (rdiSt) {
            lastRdi |= rdiSt;
            W32(csid, CSID_RDI0_IRQ_CLEAR, rdiSt);
        }
        if (rxSt || rdiSt) {
            W32(csid, CSID_IRQ_CMD, 1u);
        }

        if (busSt) {
            W32(vfe, VFE_BUS_IRQ_CLEAR(0), busSt);
            W32(vfe, VFE_BUS_IRQ_CLR_GLOBAL, 1u);
            if (busSt & VFE_BUS_RDI0_RUP) {
                rupCnt++;
                curIdx = (rupCnt & 1u);
                W32(vfe, VFE_BUS_WM_IMAGE_ADDR(0), curIdx ? pa1 : pa0);
                W32(vfe, VFE_REG_UPDATE_CMD, 1u);
            }
            if (busSt & VFE_BUS_COMP0_DONE) {
                compCnt++;
                *outActiveBuf = (compCnt >= 2u) ? 1u : 0u;
                if (compCnt >= 2u) {
                    break;
                }
            }
        }
        if (vfeSt) {
            W32(vfe, VFE_IRQ_CLEAR(0), vfeSt);
            W32(vfe, VFE_IRQ_CMD, 1u);
        }
        MsSleep(2);
    }

    *outCompCount = compCnt;
    *outRupCount  = rupCnt;
    LogLine("capture poll: ms=%lu comp=%lu rup=%lu rx_irq=%08X rdi0_irq=%08X vfe_st=%08X bus_st=%08X",
            t, compCnt, rupCnt, lastRx, lastRdi,
            R32(vfe, VFE_IRQ_STATUS(0)), R32(vfe, VFE_BUS_IRQ_STATUS(0)));
    return (compCnt > 0u);
}

/* ---------------- Stage 2 Orchestration ---------------- */
VOID RunStage2Capture(ULONG tpgMode, ULONG skipSmmu)
{
    PUCHAR gcc = NULL, camcc = NULL, cci = NULL, phy = NULL, vfe = NULL, csid = NULL;
    PUCHAR dmaVirt = NULL;
    PHYSICAL_ADDRESS low = { 0 }, high = { 0 }, boundary = { 0 };
    ULONGLONG dmaPa = 0;
    ULONG pa0, pa1;
    ULONG savedCtl[5] = { 0 }, savedIo[5] = { 0 };
    static const ULONG pins[5] = { 84, 97, 107, 108, 109 };
    ULONG i, irq = 0, nz0 = 0, nz1 = 0, fnz0 = 0, fnz1 = 0;
    ULONG activeBuf = 0, compCnt = 0, rupCnt = 0;
    UCHAR idLo = 0, idHi = 0, reg34 = 0;
    NTSTATUS stLo, stHi;
    SMMU_BYPASS_STATE smmu;
    BOOLEAN sensorPowered = FALSE;

    RtlZeroMemory(&smmu, sizeof(smmu));
    LogLine("=== pipacam Stage 2: Front camera (hi846 -> csiphy4 -> csid2 -> vfe_lite0 -> RAM) tpg=%lu skipSmmu=%lu ===",
            tpgMode, skipSmmu);

    ProbeCameraPowerRails();
    for (i = 0; i < 5; i++) TlmmSave(pins[i], &savedCtl[i], &savedIo[i]);
    LogFlush();

    /* 1. Map GCC, CAMCC, CCI1, CSIPHY3, VFE_LITE0 */
    gcc   = MapPhys(GCC_CAM_PA, GCC_CAM_SZ);
    camcc = MapPhys(CAMCC_PA, CAMCC_SZ);
    cci   = MapPhys(CCI1_PA, CCI1_SZ);
    phy   = MapPhys(CSIPHY3_PA, CSIPHY3_SZ);
    vfe   = MapPhys(VFE_LITE0_PA, VFE_LITE0_SZ);
    if (!gcc || !camcc || !cci || !phy || !vfe) {
        LogLine("map failed gcc=%p camcc=%p cci=%p phy=%p vfe=%p", gcc, camcc, cci, phy, vfe);
        goto cleanup;
    }
    csid = vfe + CSID2_OFF;

    /* 2. Clocks & Titan GDSC + Stage 2 PLL0 / RCGs / Branches */
    if (!EnableCameraClocksAndPower(gcc, camcc)) {
        LogLine("Stage 1 clock/gdsc failed; aborting");
        goto cleanup;
    }
    if (!EnableStage2Clocks(camcc)) {
        LogLine("Stage 2 PLL0/clock enable failed; aborting");
        goto cleanup;
    }
    LogFlush();

    /* 3. Allocate 8MB physically contiguous non-cached DMA buffer < 4GB */
    high.QuadPart = 0xFFFFFFFFull;
    dmaVirt = (PUCHAR)MmAllocateContiguousMemorySpecifyCache(
        0x800000u, low, high, boundary, MmNonCached);
    if (!dmaVirt) {
        LogLine("dma: MmAllocateContiguousMemorySpecifyCache(8MB <4GB) FAILED");
        goto cleanup;
    }
    RtlZeroMemory(dmaVirt, 0x800000u);
    dmaPa = (ULONGLONG)MmGetPhysicalAddress(dmaVirt).QuadPart;
    pa0 = (ULONG)dmaPa;
    pa1 = (ULONG)(dmaPa + 0x400000ull);
    LogLine("dma: allocated 8MB va=%p pa=%08llX (pa0=%08X pa1=%08X)", dmaVirt, dmaPa, pa0, pa1);
    LogFlush();

    /* 4. Check/program APPS SMMU bypass if needed */
    SmmuSetupCamBypass(&smmu, skipSmmu);
    LogFlush();

    /* 5. Power up hi846 sensor (unless pure TPG test) */
    if (!tpgMode) {
        TlmmSetGpioOut(109, 0, 0, 0);
        TlmmSetGpioOut(84,  1, 0, 0);
        (void)PepVoteCameraRail("PPP_RESOURCE_ID_LDO1_C", TRUE, 1800000u, 7u);
        (void)PepVoteCameraRail("PPP_RESOURCE_ID_LDO2_C", TRUE, 1200000u, 7u);
        MsSleep(5);
        TlmmSetFunc(97, 1, 0, 0);  /* cam_mclk3 */
        MsSleep(2);
        TlmmSetFunc(107, 1, 3, 0); /* cci1_sda */
        TlmmSetFunc(108, 1, 3, 0); /* cci1_scl */
        MsSleep(2);
        TlmmSetGpioOut(109, 1, 0, 0);
        MsSleep(5);
        sensorPowered = TRUE;

        if (!CciResetAndInit(cci, 1, TRUE)) {
            LogLine("cci1: 400kHz init failed, retrying 100kHz");
            if (!CciResetAndInit(cci, 1, FALSE)) goto teardown;
        }
        stLo = CciReadReg16(cci, 1, 0x20, 0x0F16, &idLo, &irq);
        stHi = CciReadReg16(cci, 1, 0x20, 0x0F17, &idHi, &irq);
        LogLine("hi846: ID st=(%08X,%08X) val=0x%02X%02X", stLo, stHi, idHi, idLo);
        if (!NT_SUCCESS(stLo) || !NT_SUCCESS(stHi) || idHi != 0x08 || idLo != 0x46) {
            LogLine("hi846: unexpected chip ID; aborting Stage 2");
            goto teardown;
        }
    }

    /* 6. Arm VFE_LITE0 -> start CSID2 -> start CSIPHY3 -> start hi846 */
    if (!VfeLiteResetAndArm(vfe, pa0)) goto teardown;
    if (!Csid2ResetAndStart(csid, (BOOLEAN)(tpgMode != 0))) goto teardown;

    if (!tpgMode) {
        Csiphy3ResetAndEnable(phy, 0x18u); /* 200MHz link @ 300MHz timer -> settle_cnt=24 (0x18) */

        if (!Hi846WriteTable(cci, "init_2lane", g_hi846_init_2lane, RTL_NUMBER_OF(g_hi846_init_2lane))) goto teardown;
        if (!Hi846WriteTable(cci, "cfg_1632x1224", g_mode_1632x1224_config, RTL_NUMBER_OF(g_mode_1632x1224_config))) goto teardown;
        if (!Hi846WriteTable(cci, "mipi_2lane", g_mode_1632x1224_mipi_2lane, RTL_NUMBER_OF(g_mode_1632x1224_mipi_2lane))) goto teardown;

        {
            UCHAR r06 = 0, r07 = 0, r900 = 0, r901 = 0, r902 = 0, r903 = 0, rA00pre = 0, rA00post = 0;
            Csiphy3ClearStatus(phy);
            Csiphy3LogStatus(phy, "pre-stream");
            (void)CciReadReg16(cci, 1, 0x20, 0x0034, &reg34, &irq);
            (void)CciReadReg16(cci, 1, 0x20, 0x0006, &r06, &irq);
            (void)CciReadReg16(cci, 1, 0x20, 0x0007, &r07, &irq);
            (void)CciReadReg16(cci, 1, 0x20, 0x0900, &r900, &irq);
            (void)CciReadReg16(cci, 1, 0x20, 0x0901, &r901, &irq);
            (void)CciReadReg16(cci, 1, 0x20, 0x0902, &r902, &irq);
            (void)CciReadReg16(cci, 1, 0x20, 0x0903, &r903, &irq);
            (void)CciReadReg16(cci, 1, 0x20, 0x0A00, &rA00pre, &irq);
            LogLine("hi846: verify 0x0034=%02X 0x0006=%02X%02X 0x0900=%02X%02X 0x0902=%02X%02X 0x0A00pre=%02X",
                    reg34, r06, r07, r900, r901, r902, r903, rA00pre);
            LogFlush();

            if (!NT_SUCCESS(CciWriteReg8(cci, 1, 0x20, 0x0A00, 0x01u, &irq))) {
                LogLine("hi846: write 0x0A00=1 failed irq=%08X", irq);
                goto teardown;
            }
            MsSleep(10);
            (void)CciReadReg16(cci, 1, 0x20, 0x0A00, &rA00post, &irq);
            LogLine("hi846: 0x0A00post=%02X", rA00post);
            Csiphy3LogStatus(phy, "post-0A00");
        }
    }

    (void)PollCapture(vfe, csid, pa0, pa1, 1200, &activeBuf, &compCnt, &rupCnt);

    if (!tpgMode && compCnt == 0u) {
        /* Sweep CSID2 CGC / PHY_NUM_SEL / settle_cnt / lane_assign while hi846 streams */
        static const struct { ULONG settle; ULONG ctrl5; ULONG phySel; ULONG rxCfg1; ULONG laneAssign; PCSTR label; } sweeps[] = {
            { 0x18u, 0x85u, 4u, 0xC1u, 0x10u, "phy4_cgc" },
            { 0x12u, 0x85u, 4u, 0xC1u, 0x10u, "phy4_stl12" },
            { 0x20u, 0x85u, 4u, 0xC1u, 0x10u, "phy4_stl20" },
            { 0x18u, 0x85u, 4u, 0xC1u, 0x01u, "phy4_swap01" },
            { 0x18u, 0x85u, 5u, 0xC1u, 0x10u, "physel5" },
            { 0x18u, 0xD5u, 4u, 0xC1u, 0x32u, "phy4_ln23" },
        };
        ULONG s;
        Csiphy3LogStatus(phy, "post-poll0");
        for (s = 0; s < RTL_NUMBER_OF(sweeps) && compCnt == 0u; s++) {
            LogLine("sweep[%lu] %s: stl=0x%02lX ctrl5=%02X phySel=%lu rxCfg1=%02X assign=%02X",
                    s, sweeps[s].label, sweeps[s].settle, sweeps[s].ctrl5, sweeps[s].phySel, sweeps[s].rxCfg1, sweeps[s].laneAssign);
            Csiphy3ResetAndEnable(phy, sweeps[s].settle);
            W32(phy, CSIPHY_CTRL(5), sweeps[s].ctrl5);
            Csiphy3ClearStatus(phy);
            W32(csid, CSID_RX_IRQ_CLEAR, 0xFFFFFFFFu);
            W32(csid, CSID_RDI0_IRQ_CLEAR, 0xFFFFFFFFu);
            W32(csid, CSID_IRQ_CMD, 1u);
            W32(csid, CSID_RDI0_CFG0, R32(csid, CSID_RDI0_CFG0) | (1u << 8)); /* CGC_ALWAYS_ON */
            W32(csid, CSID_CSI2_RX_CFG0, (1u << 0) | (sweeps[s].laneAssign << 4) | (sweeps[s].phySel << 20));
            W32(csid, CSID_CSI2_RX_CFG1, sweeps[s].rxCfg1);
            (void)PollCapture(vfe, csid, pa0, pa1, 300, &activeBuf, &compCnt, &rupCnt);
            Csiphy3LogStatus(phy, sweeps[s].label);
            if (compCnt > 0u) {
                LogLine("SWEEP HIT: %s captured comp=%lu rup=%lu!", sweeps[s].label, compCnt, rupCnt);
                break;
            }
        }
    }

    if (!tpgMode) {
        Csiphy3LogStatus(phy, "post-poll");
        (void)CciWriteReg8(cci, 1, 0x20, 0x0A00, 0x00u, &irq);
        Csiphy3Disable(phy);
    }
    Csid2Stop(csid);
    W32(vfe, VFE_BUS_WM_CFG(0), 0u);

    nz0 = CountNonZeroBytes(dmaVirt, CAM_FRAME_BYTES, &fnz0);
    nz1 = CountNonZeroBytes(dmaVirt + 0x400000u, CAM_FRAME_BYTES, &fnz1);
    LogLine("dma check: buf0 nz=%lu (first=%08X) buf1 nz=%lu (first=%08X) activeBuf=%lu",
            nz0, fnz0, nz1, fnz1, activeBuf);
    {
        const UCHAR *src = (activeBuf == 1u && nz1 > 0u) ? (dmaVirt + 0x400000u)
                         : (nz0 > 0u ? dmaVirt : (nz1 > 0u ? dmaVirt + 0x400000u : dmaVirt));
        LogLine("sample bytes [0..15]: %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X",
                src[0], src[1], src[2], src[3], src[4], src[5], src[6], src[7],
                src[8], src[9], src[10], src[11], src[12], src[13], src[14], src[15]);
        if (nz0 > 0u || nz1 > 0u) {
            (void)WriteRawFile(tpgMode ? L"\\DosDevices\\C:\\Users\\Public\\pipacam_tpg.raw"
                                       : L"\\DosDevices\\C:\\Users\\Public\\pipacam_front.raw",
                               src, CAM_FRAME_BYTES);
            LogLine("SUCCESS: Stage 2 captured RAW10 frame (%ux%u, bpl=%u)", CAM_W, CAM_H, CAM_BPL);
        } else if (!tpgMode) {
            /* Diagnostic fallback: run 1-frame CSID2 internal TPG test to isolate CSIPHY3/sensor vs VFE/SMMU DMA */
            LogLine("hi846 captured 0 bytes -> running 300ms CSID2 TPG self-test into buf1...");
            RtlZeroMemory(dmaVirt, 0x800000u);
            if (VfeLiteResetAndArm(vfe, pa0) && Csid2ResetAndStart(csid, TRUE)) {
                (void)PollCapture(vfe, csid, pa0, pa1, 300, &activeBuf, &compCnt, &rupCnt);
                Csid2Stop(csid);
                W32(vfe, VFE_BUS_WM_CFG(0), 0u);
                nz0 = CountNonZeroBytes(dmaVirt, CAM_FRAME_BYTES, &fnz0);
                nz1 = CountNonZeroBytes(dmaVirt + 0x400000u, CAM_FRAME_BYTES, &fnz1);
                LogLine("tpg fallback: comp=%lu rup=%lu buf0 nz=%lu buf1 nz=%lu", compCnt, rupCnt, nz0, nz1);
                if (nz0 > 0u || nz1 > 0u) {
                    const UCHAR *tsrc = (nz1 > 0u) ? (dmaVirt + 0x400000u) : dmaVirt;
                    (void)WriteRawFile(L"\\DosDevices\\C:\\Users\\Public\\pipacam_tpg.raw", tsrc, CAM_FRAME_BYTES);
                }
            }
        }
    }

teardown:
    if (csid) Csid2Stop(csid);
    if (phy)  Csiphy3Disable(phy);
    if (vfe)  {
        W32(vfe, VFE_BUS_WM_CFG(0), 0u);
        W32(vfe, VFE_GLOBAL_RESET_CMD, (1u << 1));
    }
    SmmuTeardownCamBypass(&smmu);
    if (sensorPowered) {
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
    }
    LogLine("Stage 2 complete; sensor & pipeline powered off");

cleanup:
    LogFlush();
    if (dmaVirt) MmFreeContiguousMemory(dmaVirt);
    UnmapPhys(vfe, VFE_LITE0_SZ);
    UnmapPhys(phy, CSIPHY3_SZ);
    UnmapPhys(cci, CCI1_SZ);
    UnmapPhys(camcc, CAMCC_SZ);
    UnmapPhys(gcc, GCC_CAM_SZ);
}

/* =====================================================================================================
 * Stage 3 (Claude, 14 Dec 2026): continuous streaming for user mode (\\.\PipaCam, pipacam_ioctl.h).
 * Same bring-up as RunStage2Capture (which stays as the boot self-test), then a polling loop:
 * ping-pong write-master buffers, every finished frame copied into a cached "latest frame" buffer that
 * IOCTL_PIPACAM_GET_FRAME hands out.  No camera interrupt is wired yet, so the loop polls the VFE bus
 * status every ~1 ms (a frame is 33 ms).  Exposure / gains are applied by this thread only (CCI is not
 * shared between threads).
 * ===================================================================================================== */
#include "pipacam_ioctl.h"

volatile LONG g_camHwBusy = 0;           /* 1 while the boot self-test or the stream owns the hardware */

static FAST_MUTEX   g_frameLock;          /* g_latest*, g_status */
static KEVENT       g_frameEvent;         /* set on each new frame (synchronization) */
static PUCHAR       g_latest;             /* CAM_FRAME_BYTES, cached */
static PIPACAM_FRAME_HDR g_latestHdr;
static PIPACAM_STATUS    g_status;
static HANDLE       g_streamThread;
static PVOID        g_streamThreadObj;
static volatile LONG g_streamStop;
static volatile LONG g_lastClientTick;    /* tick (ms) of the last GET_FRAME, for the 5 s idle stop */
static volatile LONG g_ctrlDirty;
static PIPACAM_CTRL g_ctrlWanted = { 0x09D8u, 0x40u, 512u, 0 };
static PIPACAM_CTRL g_ctrlApplied;
static BOOLEAN      g_streamInit;

static ULONG TickMs(VOID)
{
    LARGE_INTEGER t;
    KeQueryTickCount(&t);
    return (ULONG)((t.QuadPart * KeQueryTimeIncrement()) / 10000ull);
}

static VOID StatusMsg(ULONG state, PCSTR msg)
{
    ExAcquireFastMutex(&g_frameLock);
    g_status.state = state;
    if (msg) RtlStringCbCopyA(g_status.message, sizeof(g_status.message), msg);
    ExReleaseFastMutex(&g_frameLock);
    LogLine("stream: state %lu %s", state, msg ? msg : "");
}

VOID CamStreamInit(VOID)
{
    ExInitializeFastMutex(&g_frameLock);
    KeInitializeEvent(&g_frameEvent, SynchronizationEvent, FALSE);
    RtlZeroMemory(&g_status, sizeof(g_status));
    g_status.version = PIPACAM_IF_VERSION;
    RtlStringCbCopyA(g_status.message, sizeof(g_status.message), "idle");
    g_streamInit = TRUE;
}

/* hi846 exposure / gain (Linux hi846.c: FLL 0x0006, EXPOSURE 0x0074 16-bit, ANALOG_GAIN 0x0077 8-bit,
 * digital gain = MWB Gr/Gb/R/B 0x0078..0x007F 16-bit each, GROUPED_PARA_HOLD 0x0046) */
static VOID Hi846ApplyCtrl(PUCHAR cci, const PIPACAM_CTRL *c)
{
    ULONG irq = 0, exp = c->exposure_lines, fll = 0x09DEu, ag = c->analog_gain, dg = c->digital_gain;
    if (exp < 6u) exp = 6u;
    if (exp > 0xFFFFu - 6u) exp = 0xFFFFu - 6u;
    if (exp > fll - 6u) fll = exp + 6u;
    if (ag > 240u) ag = 240u;
    if (dg < 512u) dg = 512u;
    if (dg > 8191u) dg = 8191u;
    (void)CciWriteReg8(cci, 1, 0x20, 0x0046, 0x01u, &irq);
    (void)CciWriteReg16(cci, 1, 0x20, 0x0006, (USHORT)fll, &irq);
    (void)CciWriteReg16(cci, 1, 0x20, 0x0074, (USHORT)exp, &irq);
    (void)CciWriteReg8(cci, 1, 0x20, 0x0077, (UCHAR)ag, &irq);
    (void)CciWriteReg16(cci, 1, 0x20, 0x0078, (USHORT)dg, &irq);
    (void)CciWriteReg16(cci, 1, 0x20, 0x007A, (USHORT)dg, &irq);
    (void)CciWriteReg16(cci, 1, 0x20, 0x007C, (USHORT)dg, &irq);
    (void)CciWriteReg16(cci, 1, 0x20, 0x007E, (USHORT)dg, &irq);
    (void)CciWriteReg8(cci, 1, 0x20, 0x0046, 0x00u, &irq);
    g_ctrlApplied.exposure_lines = exp;
    g_ctrlApplied.analog_gain = ag;
    g_ctrlApplied.digital_gain = dg;
}

static KSTART_ROUTINE CamStreamThread;
static VOID CamStreamThread(PVOID ctx)
{
    PUCHAR gcc = NULL, camcc = NULL, cci = NULL, phy = NULL, vfe = NULL, csid = NULL, dmaVirt = NULL;
    PHYSICAL_ADDRESS low = { 0 }, high = { 0 }, boundary = { 0 };
    ULONG pa[2], savedCtl[5] = { 0 }, savedIo[5] = { 0 };
    static const ULONG pins[5] = { 84, 97, 107, 108, 109 };
    ULONG i, irq = 0, programmed = 0, writing = 0xFFFFFFFFu, frames = 0, drops = 0, csidErr = 0;
    ULONG secStart, secFrames = 0, lastFrameTick, noFrameLogged = 0;
    UCHAR idLo = 0, idHi = 0;
    SMMU_BYPASS_STATE smmu;
    BOOLEAN sensorPowered = FALSE, ok = FALSE;
    NTSTATUS err = STATUS_UNSUCCESSFUL;
    UNREFERENCED_PARAMETER(ctx);

    RtlZeroMemory(&smmu, sizeof(smmu));
    StatusMsg(PIPACAM_STATE_STARTING, "starting");
    LogLine("=== pipacam Stage 3: streaming front camera ===");
    LogFlush();

    for (i = 0; i < 5; i++) TlmmSave(pins[i], &savedCtl[i], &savedIo[i]);
    gcc   = MapPhys(GCC_CAM_PA, GCC_CAM_SZ);
    camcc = MapPhys(CAMCC_PA, CAMCC_SZ);
    cci   = MapPhys(CCI1_PA, CCI1_SZ);
    phy   = MapPhys(CSIPHY3_PA, CSIPHY3_SZ);
    vfe   = MapPhys(VFE_LITE0_PA, VFE_LITE0_SZ);
    if (!gcc || !camcc || !cci || !phy || !vfe) { StatusMsg(PIPACAM_STATE_FAILED, "MMIO map failed"); goto cleanup; }
    csid = vfe + CSID2_OFF;

    if (!EnableCameraClocksAndPower(gcc, camcc) || !EnableStage2Clocks(camcc)) {
        StatusMsg(PIPACAM_STATE_FAILED, "camera clocks / GDSC failed");
        goto cleanup;
    }
    high.QuadPart = 0xFFFFFFFFull;
    dmaVirt = (PUCHAR)MmAllocateContiguousMemorySpecifyCache(0x800000u, low, high, boundary, MmNonCached);
    if (!dmaVirt) { err = STATUS_INSUFFICIENT_RESOURCES; StatusMsg(PIPACAM_STATE_FAILED, "no 8 MB DMA buffer below 4 GB"); goto cleanup; }
    RtlZeroMemory(dmaVirt, 0x800000u);
    pa[0] = (ULONG)MmGetPhysicalAddress(dmaVirt).QuadPart;
    pa[1] = pa[0] + 0x400000u;
    SmmuSetupCamBypass(&smmu, 0);

    TlmmSetGpioOut(109, 0, 0, 0);
    TlmmSetGpioOut(84,  1, 0, 0);
    (void)PepVoteCameraRail("PPP_RESOURCE_ID_LDO1_C", TRUE, 1800000u, 7u);
    (void)PepVoteCameraRail("PPP_RESOURCE_ID_LDO2_C", TRUE, 1200000u, 7u);
    MsSleep(5);
    TlmmSetFunc(97, 1, 0, 0);
    MsSleep(2);
    TlmmSetFunc(107, 1, 3, 0);
    TlmmSetFunc(108, 1, 3, 0);
    MsSleep(2);
    TlmmSetGpioOut(109, 1, 0, 0);
    MsSleep(5);
    sensorPowered = TRUE;
    if (!CciResetAndInit(cci, 1, TRUE) && !CciResetAndInit(cci, 1, FALSE)) { StatusMsg(PIPACAM_STATE_FAILED, "CCI1 init failed"); goto teardown; }
    (void)CciReadReg16(cci, 1, 0x20, 0x0F16, &idLo, &irq);
    (void)CciReadReg16(cci, 1, 0x20, 0x0F17, &idHi, &irq);
    if (idHi != 0x08 || idLo != 0x46) { StatusMsg(PIPACAM_STATE_FAILED, "hi846 not found on CCI1"); goto teardown; }

    if (!VfeLiteResetAndArm(vfe, pa[0])) { StatusMsg(PIPACAM_STATE_FAILED, "VFE-lite reset failed"); goto teardown; }
    if (!Csid2ResetAndStart(csid, FALSE)) { StatusMsg(PIPACAM_STATE_FAILED, "CSID2 reset failed"); goto teardown; }
    Csiphy3ResetAndEnable(phy, 0x18u);
    if (!Hi846WriteTable(cci, "init_2lane", g_hi846_init_2lane, RTL_NUMBER_OF(g_hi846_init_2lane)) ||
        !Hi846WriteTable(cci, "cfg_1632x1224", g_mode_1632x1224_config, RTL_NUMBER_OF(g_mode_1632x1224_config)) ||
        !Hi846WriteTable(cci, "mipi_2lane", g_mode_1632x1224_mipi_2lane, RTL_NUMBER_OF(g_mode_1632x1224_mipi_2lane))) {
        StatusMsg(PIPACAM_STATE_FAILED, "hi846 register tables failed");
        goto teardown;
    }
    {
        PIPACAM_CTRL c = g_ctrlWanted;
        InterlockedExchange(&g_ctrlDirty, 0);
        Hi846ApplyCtrl(cci, &c);
    }
    Csiphy3ClearStatus(phy);
    if (!NT_SUCCESS(CciWriteReg8(cci, 1, 0x20, 0x0A00, 0x01u, &irq))) { StatusMsg(PIPACAM_STATE_FAILED, "hi846 stream on failed"); goto teardown; }

    ok = TRUE;
    err = STATUS_SUCCESS;
    ExAcquireFastMutex(&g_frameLock);
    g_status.frames = g_status.drops = g_status.csid_errors = g_status.fps_x10 = 0;
    g_status.last_error = 0;
    ExReleaseFastMutex(&g_frameLock);
    StatusMsg(PIPACAM_STATE_STREAMING, "streaming 1632x1224 RAW10 GBRG");
    LogFlush();
    secStart = lastFrameTick = TickMs();
    InterlockedExchange(&g_lastClientTick, (LONG)secStart);

    while (!InterlockedCompareExchange(&g_streamStop, 0, 0)) {
        ULONG busSt = R32(vfe, VFE_BUS_IRQ_STATUS(0));
        ULONG vfeSt = R32(vfe, VFE_IRQ_STATUS(0));
        ULONG rxSt  = R32(csid, CSID_RX_IRQ_STATUS);
        ULONG rdiSt = R32(csid, CSID_RDI0_IRQ_STATUS);
        ULONG now = TickMs();

        if (rxSt || rdiSt) {
            if (rxSt) W32(csid, CSID_RX_IRQ_CLEAR, rxSt);
            if (rdiSt) W32(csid, CSID_RDI0_IRQ_CLEAR, rdiSt);
            W32(csid, CSID_IRQ_CMD, 1u);
            if (rxSt & 0xFFFFFF00u) {   /* bits above the per-lane SOT/EOT status = CRC/ECC/overflow errors */
                if (csidErr < 8u) LogLine("stream: csid rx irq %08X rdi0 %08X", rxSt, rdiSt);
                csidErr++;
            }
        }
        if (vfeSt) {
            W32(vfe, VFE_IRQ_CLEAR(0), vfeSt);
            W32(vfe, VFE_IRQ_CMD, 1u);
        }
        if (busSt) {
            W32(vfe, VFE_BUS_IRQ_CLEAR(0), busSt);
            W32(vfe, VFE_BUS_IRQ_CLR_GLOBAL, 1u);
            /* a frame done belongs to the buffer latched at the previous reg update: handle it first */
            if ((busSt & VFE_BUS_COMP0_DONE) && writing != 0xFFFFFFFFu) {
                const UCHAR *src = dmaVirt + (writing ? 0x400000u : 0u);
                LARGE_INTEGER qpc = KeQueryPerformanceCounter(NULL);
                frames++;
                secFrames++;
                lastFrameTick = now;
                ExAcquireFastMutex(&g_frameLock);
                RtlCopyMemory(g_latest, src, CAM_FRAME_BYTES);
                g_latestHdr.version = PIPACAM_IF_VERSION;
                g_latestHdr.seq = frames;
                g_latestHdr.width = CAM_W;
                g_latestHdr.height = CAM_H;
                g_latestHdr.bpl = CAM_BPL;
                g_latestHdr.bytes = CAM_FRAME_BYTES;
                g_latestHdr.qpc_time = (unsigned long long)qpc.QuadPart;
                g_latestHdr.exposure_lines = g_ctrlApplied.exposure_lines;
                g_latestHdr.analog_gain = g_ctrlApplied.analog_gain;
                g_latestHdr.digital_gain = g_ctrlApplied.digital_gain;
                g_status.frames = frames;
                g_status.drops = drops;
                g_status.csid_errors = csidErr;
                ExReleaseFastMutex(&g_frameLock);
                KeSetEvent(&g_frameEvent, IO_NO_INCREMENT, FALSE);
                writing = 0xFFFFFFFFu;
            } else if (busSt & VFE_BUS_COMP0_DONE) {
                drops++;
            }
            if (busSt & VFE_BUS_RDI0_RUP) {
                if (writing != 0xFFFFFFFFu) drops++;   /* previous frame never completed */
                writing = programmed;                  /* the address just latched */
                programmed ^= 1u;
                W32(vfe, VFE_BUS_WM_IMAGE_ADDR(0), pa[programmed]);
                W32(vfe, VFE_REG_UPDATE_CMD, 1u);
            }
        }
        if (InterlockedExchange(&g_ctrlDirty, 0)) {
            PIPACAM_CTRL c;
            ExAcquireFastMutex(&g_frameLock);
            c = g_ctrlWanted;
            ExReleaseFastMutex(&g_frameLock);
            Hi846ApplyCtrl(cci, &c);
        }
        if (now - secStart >= 1000u) {
            ExAcquireFastMutex(&g_frameLock);
            g_status.fps_x10 = (secFrames * 10000u) / (now - secStart);
            g_status.exposure_lines = g_ctrlApplied.exposure_lines;
            g_status.analog_gain = g_ctrlApplied.analog_gain;
            g_status.digital_gain = g_ctrlApplied.digital_gain;
            ExReleaseFastMutex(&g_frameLock);
            secStart = now;
            secFrames = 0;
        }
        if (now - lastFrameTick > 1500u && noFrameLogged < 3u) {
            noFrameLogged++;
            LogLine("stream: no frame for %lu ms bus=%08X vfe=%08X", now - lastFrameTick, busSt, vfeSt);
            Csiphy3LogStatus(phy, "noframe");
            LogFlush();
            lastFrameTick = now;
        }
        /* signed: GET_FRAME may store a tick newer than 'now' (sampled at the loop top); unsigned that read as
         * ~49 days idle and stopped the stream */
        if ((LONG)(now - (ULONG)InterlockedCompareExchange(&g_lastClientTick, 0, 0)) > 5000) {
            LogLine("stream: no client for 5 s - stopping");
            break;
        }
        MsSleep(1);
    }
    LogLine("stream: %lu frames, %lu drops, %lu csid errors", frames, drops, csidErr);
    StatusMsg(PIPACAM_STATE_STOPPING, "stopping");
    (void)CciWriteReg8(cci, 1, 0x20, 0x0A00, 0x00u, &irq);
    MsSleep(40);

teardown:
    if (csid) Csid2Stop(csid);
    if (phy)  Csiphy3Disable(phy);
    if (vfe) {
        W32(vfe, VFE_BUS_WM_CFG(0), 0u);
        W32(vfe, VFE_GLOBAL_RESET_CMD, (1u << 1));
        MsSleep(2);
    }
    SmmuTeardownCamBypass(&smmu);
    if (sensorPowered) {
        TlmmSetGpioOut(109, 0, 0, 0);
        MsSleep(1);
        TlmmSetGpioOut(84,  0, 0, 0);
        (void)PepVoteCameraRail("PPP_RESOURCE_ID_LDO2_C", FALSE, 0u, 0u);
        (void)PepVoteCameraRail("PPP_RESOURCE_ID_LDO1_C", FALSE, 0u, 0u);
        for (i = 0; i < 5; i++)
            if (pins[i] == 97 || pins[i] == 107 || pins[i] == 108) TlmmRestore(pins[i], savedCtl[i], savedIo[i]);
    }
cleanup:
    if (dmaVirt) MmFreeContiguousMemory(dmaVirt);
    UnmapPhys(vfe, VFE_LITE0_SZ);
    UnmapPhys(phy, CSIPHY3_SZ);
    UnmapPhys(cci, CCI1_SZ);
    UnmapPhys(camcc, CAMCC_SZ);
    UnmapPhys(gcc, GCC_CAM_SZ);
    ExAcquireFastMutex(&g_frameLock);
    if (!ok) g_status.last_error = (ULONG)err;
    ExReleaseFastMutex(&g_frameLock);
    if (ok) StatusMsg(PIPACAM_STATE_IDLE, "stopped");
    else if (g_status.state != PIPACAM_STATE_FAILED) StatusMsg(PIPACAM_STATE_FAILED, "start failed");
    LogFlush();
    InterlockedExchange(&g_camHwBusy, 0);
    KeSetEvent(&g_frameEvent, IO_NO_INCREMENT, FALSE);   /* wake a waiting reader */
    PsTerminateSystemThread(STATUS_SUCCESS);
}

/* join a finished / stopping stream thread (PASSIVE_LEVEL) */
static VOID CamStreamJoin(VOID)
{
    if (g_streamThreadObj) {
        KeWaitForSingleObject(g_streamThreadObj, Executive, KernelMode, FALSE, NULL);
        ObDereferenceObject(g_streamThreadObj);
        g_streamThreadObj = NULL;
    }
    if (g_streamThread) {
        ZwClose(g_streamThread);
        g_streamThread = NULL;
    }
}

VOID CamStreamStop(VOID)
{
    if (!g_streamInit) return;
    InterlockedExchange(&g_streamStop, 1);
    CamStreamJoin();
}

VOID CamStreamSetCtrl(const PIPACAM_CTRL *c)
{
    ExAcquireFastMutex(&g_frameLock);
    if (c->exposure_lines != PIPACAM_KEEP) g_ctrlWanted.exposure_lines = c->exposure_lines;
    if (c->analog_gain    != PIPACAM_KEEP) g_ctrlWanted.analog_gain    = c->analog_gain;
    if (c->digital_gain   != PIPACAM_KEEP) g_ctrlWanted.digital_gain   = c->digital_gain;
    ExReleaseFastMutex(&g_frameLock);
    InterlockedExchange(&g_ctrlDirty, 1);
}

NTSTATUS CamStreamStart(const PIPACAM_CTRL *c)
{
    NTSTATUS st;
    if (!g_streamInit) return STATUS_DEVICE_NOT_READY;
    if (c) CamStreamSetCtrl(c);
    if (g_streamThreadObj) {
        /* already running (or finished and not joined yet) */
        LARGE_INTEGER zero;
        zero.QuadPart = 0;
        if (KeWaitForSingleObject(g_streamThreadObj, Executive, KernelMode, FALSE, &zero) == STATUS_TIMEOUT &&
            !InterlockedCompareExchange(&g_streamStop, 0, 0)) {
            InterlockedExchange(&g_lastClientTick, (LONG)TickMs());
            return STATUS_SUCCESS;
        }
        CamStreamJoin();
    }
    if (InterlockedCompareExchange(&g_camHwBusy, 1, 0) != 0) return STATUS_DEVICE_BUSY;   /* boot self-test running */
    if (!g_latest) {
        g_latest = (PUCHAR)ExAllocatePool2(POOL_FLAG_NON_PAGED, CAM_FRAME_BYTES, 'maCP');
        if (!g_latest) { InterlockedExchange(&g_camHwBusy, 0); return STATUS_INSUFFICIENT_RESOURCES; }
    }
    ExAcquireFastMutex(&g_frameLock);
    RtlZeroMemory(&g_latestHdr, sizeof(g_latestHdr));
    ExReleaseFastMutex(&g_frameLock);
    InterlockedExchange(&g_streamStop, 0);
    InterlockedExchange(&g_lastClientTick, (LONG)TickMs());
    st = PsCreateSystemThread(&g_streamThread, THREAD_ALL_ACCESS, NULL, NULL, NULL, CamStreamThread, NULL);
    if (!NT_SUCCESS(st)) { g_streamThread = NULL; InterlockedExchange(&g_camHwBusy, 0); return st; }
    st = ObReferenceObjectByHandle(g_streamThread, THREAD_ALL_ACCESS, *PsThreadType, KernelMode, &g_streamThreadObj, NULL);
    if (!NT_SUCCESS(st)) g_streamThreadObj = NULL;
    return STATUS_SUCCESS;
}

/* out = PIPACAM_FRAME_HDR + data.  Waits up to 250 ms for a frame newer than lastSeq. */
NTSTATUS CamStreamGetFrame(ULONG lastSeq, PUCHAR out, ULONG outLen, ULONG *written)
{
    LARGE_INTEGER to;
    ULONG tries;
    *written = 0;
    if (!g_streamInit || !g_latest) return STATUS_DEVICE_NOT_READY;
    if (outLen < sizeof(PIPACAM_FRAME_HDR) + CAM_FRAME_BYTES) return STATUS_BUFFER_TOO_SMALL;
    InterlockedExchange(&g_lastClientTick, (LONG)TickMs());
    for (tries = 0; tries < 5; tries++) {
        ExAcquireFastMutex(&g_frameLock);
        if (g_latestHdr.seq != 0 && g_latestHdr.seq != lastSeq) {
            RtlCopyMemory(out, &g_latestHdr, sizeof(g_latestHdr));
            RtlCopyMemory(out + sizeof(g_latestHdr), g_latest, CAM_FRAME_BYTES);
            ExReleaseFastMutex(&g_frameLock);
            *written = sizeof(PIPACAM_FRAME_HDR) + CAM_FRAME_BYTES;
            return STATUS_SUCCESS;
        }
        if (g_status.state != PIPACAM_STATE_STREAMING && g_status.state != PIPACAM_STATE_STARTING) {
            ExReleaseFastMutex(&g_frameLock);
            return STATUS_DEVICE_NOT_READY;
        }
        ExReleaseFastMutex(&g_frameLock);
        to.QuadPart = -500000LL;   /* 50 ms */
        (void)KeWaitForSingleObject(&g_frameEvent, Executive, KernelMode, FALSE, &to);
    }
    return STATUS_TIMEOUT;
}

VOID CamStreamGetStatus(PIPACAM_STATUS *s)
{
    if (!g_streamInit) { RtlZeroMemory(s, sizeof(*s)); return; }
    ExAcquireFastMutex(&g_frameLock);
    *s = g_status;
    ExReleaseFastMutex(&g_frameLock);
    s->version = PIPACAM_IF_VERSION;
}

VOID CamStreamCleanup(VOID)
{
    CamStreamStop();
    if (g_latest) { ExFreePoolWithTag(g_latest, 'maCP'); g_latest = NULL; }
}
