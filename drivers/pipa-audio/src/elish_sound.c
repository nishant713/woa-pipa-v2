/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Xiaomi Mi Pad 5 Pro (elish) ADSP Real-Time Audio Engine:
 * SMMU 0x1801 + TLMM WEST MI2S2 + AFE 0x1004 + ADM + ASM + WaveRT Cyclic Buffer Feeder
 */
#include "elish_hw.h"

/* pipa (29 Dec): threads hold a reference on the driver. With PsCreateSystemThread, disabling the device
 * unloaded the code under the watch thread (bugcheck 0xCE, dump 122926-15078-01). */
PDRIVER_OBJECT g_elish_driver;

/* pipa (28 Dec): microphones on demand.  pipa's Android mixer_paths.xml uses the same two inputs as elish:
 * main-mic = WCD938x ADC1, top-mic = ADC4 / INP5.  Nothing is touched at start-up: the codec, LPASS votes,
 * clocks and the ADSP stream come up when an app starts recording and go away MIC_IDLE_MS after it stops,
 * because the elish always-on bring-up would keep LPASS awake in standby.
 * Off unless System32\\drivers\\pipa-audio\\flag_mic exists (any content, not empty). */
#define MIC_IDLE_MS 3000
#define ELISH_MIC_LOG 1
#define ELISH_DEBUG_LOG   0

#define TLMM_WEST_PHYS      0x0F100000ULL
#define TLMM_SIZE           0x00100000u
#define SMMU_PHYS           0x15000000ULL
#define SMMU_SIZE           0x00100000u
#define AUDIO_STREAM_SID    0x1801u
#define AUDIO_STREAM_BITS   (1ULL << 32)

#define GPIO_CFG(pin)       ((pin) * 0x1000u)
#define GPIO_IO(pin)        ((pin) * 0x1000u + 4u)
#define CFG_8MA             (3u << 6)
#define CFG_OUTPUT          (1u << 9)

#define APR_SVC_AFE         4u
#define APR_SVC_ASM         7u
#define APR_SVC_ADM         8u
#define APR_BASIC_RSP       0x000110E8u

#define AFE_PORT_TERT_MI2S  0x1004u
#define AFE_PORT_TERT_TDM_RX 0x9020u   /* pipa: 4x AW88261 on TERTIARY_TDM_RX_0 (Linux sm8250-xiaomi-pipa) */
#define AFE_MOD_TDM         0x0001028Au
#define AFE_PARAM_TDM_CFG   0x0001029Du
#define AFE_PARAM_SLOT_MAP  0x00010297u
#define AFE_CLK_TER_TDM_IBIT 0x204u
#define TDM_BCLK_HZ         12288000u  /* 48 kHz x 8 slots x 32 bit */
#define AFE_CMD_START       0x000100E5u
#define AFE_CMD_STOP        0x000100E6u
#define AFE_CMD_SET_PARAM2  0x000100EFu
#define AFE_SVC_SET_PARAM   0x000100F3u
#define AFE_MOD_I2S         0x0001020Cu
#define AFE_PARAM_I2S       0x0001020Du
#define AFE_MOD_CLOCK       0x0001028Fu
#define AFE_PARAM_CLOCK     0x00010290u

#define ADM_CMD_OPEN_V5     0x00010326u
#define ADM_RSP_OPEN_V5     0x00010329u
#define ADM_CMD_CLOSE_V5    0x00010327u
#define ADM_CMD_ROUTE_V5    0x00010325u

#define ASM_CMD_MAP         0x00010D92u
#define ASM_RSP_MAP         0x00010D93u
#define ASM_CMD_UNMAP       0x00010D94u
#define ASM_CMD_OPEN_WR_V3  0x00010DB3u
#define ASM_CMD_FMT_V2      0x00010D98u
#define ASM_CMD_RUN_V2      0x00010DAAu
#define ASM_CMD_WRITE_V2    0x00010DABu
#define ASM_EVT_WR_DONE_V2  0x00010D99u
#define ASM_CMD_OPEN_RD_V3  0x00010DB4u
#define ASM_CMD_ENCDEC_CFG  0x00010C10u
#define ASM_PARAM_ENC_CFG   0x00010DA3u
#define ASM_CMD_READ_V2     0x00010DACu
#define ASM_EVT_RD_DONE_V2  0x00010D9Au
#define ASM_CMD_CLOSE       0x00010BCDu
#define AFE_PORT_TX_CDC_DMA3 0xB037u
#define AFE_PARAM_CDC_DMA   0x000102B8u

#define RATE                48000u
#define PERIODS             6u
#define PERIOD_FRAMES       480u /* 10 ms at 48 kHz */
#define PERIOD_BYTES        (PERIOD_FRAMES * 4u) /* 1920 bytes */
#define BUFFER_BYTES        (PERIODS * 8192u)    /* 24 KiB */
#define SESSION             1u
#define STREAM_PORT         ((SESSION << 8) | 1u)
#define SESSION_CAP         2u
#define STREAM_PORT_CAP     ((SESSION_CAP << 8) | 1u)
#define WRITE_TOKEN         0x80000000u
#define READ_TOKEN          0x40000000u

static volatile u8 *g_tlmm_west;
static u32 g_pin_cfg[4], g_pin_io[4];
static BOOLEAN g_pins_on;

static u8 *g_dma_va;
static u64 g_dma_dsp_addr;
static u32 g_map_handle, g_copp;
static BOOLEAN g_hw_open, g_afe_on, g_mapped, g_copp_open, g_stream_open;
static volatile LONG g_returned_mask, g_written_done;

/* Playback thread state */
static KMUTEX g_play_lock;
static BOOLEAN g_play_lock_init;
static PETHREAD g_play_thread;
static volatile LONG g_play_stop;
static u8 *g_cyclic_buf;
static u32 g_cyclic_size;
static volatile LONG64 g_play_pos;
static volatile LONG g_vol_atten = 128; /* -16 dB default */
static volatile LONG g_vol_dirty = 0;

/* Capture state (WCD9380 + SWR2 + TX_CODEC_DMA_TX_3) */
static u8 *g_cap_dma_va;
static u64 g_cap_dma_dsp_addr;
static u32 g_cap_map_handle, g_cap_copp;
static u16 g_cap_port = AFE_PORT_TX_CDC_DMA3;
static u16 g_cap_ch = 1;
static BOOLEAN g_mic_ready, g_cap_afe_on, g_cap_mapped, g_cap_copp_open, g_cap_stream_open;
static volatile LONG g_cap_returned_mask;
static KMUTEX g_cap_lock;
static BOOLEAN g_cap_lock_init;
static PETHREAD g_cap_thread;
static volatile LONG g_cap_stop;
static PETHREAD g_init_thread;
static KEVENT   g_init_done_event;
static BOOLEAN  g_init_event_init;
static volatile LONG g_init_stop;

static void elish_sound_close_hw(void);
static u8 *g_cap_cyclic_buf;
static u32 g_cap_cyclic_size;
static volatile LONG64 g_cap_pos;
static volatile u32 g_rd_evt_op, g_rd_evt_w0, g_rd_evt_w1;

static BOOLEAN smmu_setup_audio_bypass(void)
{
    volatile u8 *smmu = (volatile u8 *)elish_map_io(SMMU_PHYS, SMMU_SIZE, FALSE);
    if (!smmu) return FALSE;
    u32 idr0 = elish_rd32(smmu, 0x020), idr1 = elish_rd32(smmu, 0x024);
    u32 matches = idr0 & 0xffu, num_cb = idr1 & 0xffu;
    u32 page_sz = (idr1 >> 31) ? 0x10000u : 0x1000u;
    u32 num_pages = 2u << ((idr1 >> 28) & 7u);
    BOOLEAN used_cb[128] = { FALSE };
    u32 free_idx = 0xFFFFFFFFu, covered_idx = 0xFFFFFFFFu, covered_s2cr = 0;
    BOOLEAN covered = FALSE;
    for (u32 n = 0; n < matches && n < 128u; n++) {
        u32 smr = elish_rd32(smmu, 0x800 + 4 * n), s2cr = elish_rd32(smmu, 0xc00 + 4 * n);
        if (smr & ELISH_BIT(31)) {
            if ((s2cr & 0xffu) < 128u) used_cb[s2cr & 0xffu] = TRUE;
            u32 id = smr & 0x7fffu, mask = (smr >> 16) & 0x7fffu;
            if (((id ^ AUDIO_STREAM_SID) & ~mask) == 0) {
                covered = TRUE;
                covered_idx = n;
                covered_s2cr = s2cr;
            }
        } else if (n >= 12u && free_idx == 0xFFFFFFFFu) {
            free_idx = n;
        }
    }
    BOOLEAN ok = covered;
    if (covered && (covered_s2cr & 0x30000u) == 0u) {
        u32 cb = covered_s2cr & 0xffu;
        u32 cb_off = (num_pages + cb) * page_sz;
        if (cb < num_cb && cb_off + 0x1000u <= SMMU_SIZE && (elish_rd32(smmu, cb_off) & 1u) != 0u) {
            /* Another SMMU driver enabled translation on this CB; switch our SMR to a fresh bypass CB */
            covered = FALSE;
            free_idx = covered_idx;
            ok = FALSE;
        }
    }
    if (!covered && free_idx != 0xFFFFFFFFu) {
        u32 free_cb = 0xFFFFFFFFu;
        for (u32 cb = 12u; cb < num_cb && cb < 128u; cb++) {
            u32 cb_off = (num_pages + cb) * page_sz;
            if (cb_off + 0x1000u > SMMU_SIZE) break;
            if (!used_cb[cb] && (elish_rd32(smmu, cb_off) & 1u) == 0) { free_cb = cb; break; }
        }
        if (free_cb != 0xFFFFFFFFu) {
            u32 cb_off = (num_pages + free_cb) * page_sz;
            elish_wr32(smmu, cb_off, 0u);
            elish_wr32(smmu, page_sz + 0x800u + 4u * free_cb, 1u);
            elish_wr32(smmu, page_sz + 4u * free_cb, 0x00210000u);
            elish_wr32(smmu, 0xc00u + 4u * free_idx, free_cb);
            elish_wr32(smmu, 0x800u + 4u * free_idx, 0x80000000u | AUDIO_STREAM_SID);
            u32 rb_smr = elish_rd32(smmu, 0x800u + 4u * free_idx);
            u32 rb_s2  = elish_rd32(smmu, 0xc00u + 4u * free_idx);
            elish_log("sound: SMMU SID 0x1801 idx=%u cb=%u SMR=0x%x S2CR=0x%x\n", free_idx, free_cb, rb_smr, rb_s2);
            ok = (rb_smr == (0x80000000u | AUDIO_STREAM_SID)) && ((rb_s2 & 0x300ffu) == free_cb);
        }
    }
    elish_unmap_io((void *)smmu, SMMU_SIZE);
    return ok;
}

static BOOLEAN apr_cmd(const char *what, u8 svc, u16 port, u32 op, const void *pay, u32 len, u32 wanted, ELISH_APR_ANSWER *out)
{
    ELISH_APR_ANSWER local;
    if (!out) out = &local;
    if (!elish_adsp_apr(svc, port, 0, op, pay, len, 1000, out)) {
        elish_log("sound: %s (op 0x%x) TIMEOUT\n", what, op);
        return FALSE;
    }
    if (out->opcode == APR_BASIC_RSP && out->words[0] == op) {
        if (out->words[1] != 0) elish_log("sound: %s REFUSED err=%u\n", what, out->words[1]);
        return out->words[1] == 0 && wanted == 0;
    }
    return wanted != 0 && out->opcode == wanted;
}

static BOOLEAN asm_events(u8 svc, u16 port, u32 op, u32 tok, const u32 *pay, u32 len)
{
    UNREFERENCED_PARAMETER(port);
    UNREFERENCED_PARAMETER(pay);
    UNREFERENCED_PARAMETER(len);
    if (svc != APR_SVC_ASM) return FALSE;
    if (pipa_dp_event(op, tok, pay)) return TRUE;
    if ((op == ASM_EVT_WR_DONE_V2 || op == APR_BASIC_RSP) && (tok & WRITE_TOKEN)) {
        InterlockedIncrement(&g_written_done);
        InterlockedOr(&g_returned_mask, (LONG)(1u << (tok & 31u)));
        return TRUE;
    }
    if ((op == ASM_EVT_RD_DONE_V2 || op == APR_BASIC_RSP) && (tok & READ_TOKEN)) {
        g_rd_evt_op = op;
        g_rd_evt_w0 = pay ? pay[0] : 0;
        g_rd_evt_w1 = pay ? pay[1] : 0;
        InterlockedOr(&g_cap_returned_mask, (LONG)(1u << (tok & 31u)));
        return TRUE;
    }
    return FALSE;
}

static BOOLEAN pins_enable(void)
{
    static const struct { u32 pin, cfg, io; } pins[4] = {
        { 133, (1u << 2) | CFG_8MA | CFG_OUTPUT, 2 }, /* mi2s2_sck */
        { 135, (1u << 2) | CFG_8MA | CFG_OUTPUT, 2 }, /* mi2s2_ws */
        { 134, (1u << 2) | CFG_8MA, 0 },              /* mi2s2_data0 (SD0) */
        { 137, (3u << 2) | CFG_8MA, 0 },              /* mi2s2_data1 */
    };
    if (!g_tlmm_west) {
        g_tlmm_west = (volatile u8 *)elish_map_io(TLMM_WEST_PHYS, TLMM_SIZE, FALSE);
        if (!g_tlmm_west) return FALSE;
    }
    for (u32 i = 0; i < 4; i++) {
        g_pin_cfg[i] = elish_rd32(g_tlmm_west, GPIO_CFG(pins[i].pin));
        g_pin_io[i]  = elish_rd32(g_tlmm_west, GPIO_IO(pins[i].pin));
        elish_wr32(g_tlmm_west, GPIO_IO(pins[i].pin), pins[i].io);
        elish_wr32(g_tlmm_west, GPIO_CFG(pins[i].pin), pins[i].cfg);
    }
    g_pins_on = TRUE;
    return TRUE;
}

static void pins_disable(void)
{
    static const u32 pins[4] = { 133, 135, 134, 137 };
    if (g_pins_on && g_tlmm_west) {
        for (u32 i = 0; i < 4; i++) {
            elish_wr32(g_tlmm_west, GPIO_CFG(pins[i]), g_pin_cfg[i]);
            elish_wr32(g_tlmm_west, GPIO_IO(pins[i]), g_pin_io[i] & 2u);
        }
        g_pins_on = FALSE;
    }
    if (g_tlmm_west) { elish_unmap_io((void *)g_tlmm_west, TLMM_SIZE); g_tlmm_west = NULL; }
}

/* pipa (11 Dec): the speaker amps are fed over TDM, as Linux sm8250-xiaomi-pipa does:
 * TERTIARY_TDM_RX_0, 4 channels of 16 bit in 8 slots x 32 bit (slot mask 0x0f, slot offsets
 * 0/4/8/12 bytes), sync mode 1, internal sync source, bit clock TER_TDM_IBIT 12.288 MHz.  The
 * amps take slot 0 or 1 (left / right). */
static BOOLEAN afe_set_port_param(u16 port, u32 mod, u32 param, const void *data, u16 sz)
{
    #pragma pack(push, 1)
    struct { u32 mod, param; u16 sz, rsv; } hdr;
    #pragma pack(pop)
    u8 pkt[128];
    if (16u + sizeof(hdr) + sz > sizeof(pkt)) return FALSE;
    RtlZeroMemory(pkt, sizeof(pkt));
    *(u16 *)pkt = port;
    *(u16 *)(pkt + 2) = (u16)(sizeof(hdr) + sz);
    hdr.mod = mod; hdr.param = param; hdr.sz = sz; hdr.rsv = 0;
    RtlCopyMemory(pkt + 16, &hdr, sizeof(hdr));
    RtlCopyMemory(pkt + 16 + sizeof(hdr), data, sz);
    for (u32 r = 0; r < 3; r++) {
        ELISH_APR_ANSWER ans;
        if (elish_adsp_apr(APR_SVC_AFE, 0, 0, AFE_CMD_SET_PARAM2, pkt, 16u + sizeof(hdr) + sz, 400, &ans)) {
            if (ans.opcode == APR_BASIC_RSP && ans.words[1] == 0) return TRUE;
            elish_log("sound: AFE set param 0x%x on port 0x%x refused err=%u\n", param, port, ans.words[1]);
        }
        elish_sleep_ms(100);
    }
    return FALSE;
}

u32 pipa_tune(const char *key, u32 dflt);
static BOOLEAN afe_start(void)
{
    #pragma pack(push, 1)
    struct { u32 ver, nch, rate, bits; u16 fmt, sync_mode, sync_src, nslots, data_out, inv_sync, delay, slot_w; u32 slot_mask; } tdm = {
        1, 4, RATE, 16, 0, 1, 1, 8, 0, 0, 1, 32, 0x0f   /* 0x0003: data delay 1 (pipa DT qcom,tdm-data-delay = 1); 0x0002 had 0 and crackled */
    };
    struct { u32 ver; u16 nch, bits; u32 align; u16 map[8]; } smap = {
        1, 4, 16, 0, { 0, 4, 8, 12, 0xffff, 0xffff, 0xffff, 0xffff }
    };
    struct { u32 mod, param; u16 sz, rsv; } hdr;
    struct { u32 ver, id, hz; u16 attr, root; u32 en; } clk = { 1, AFE_CLK_TER_TDM_IBIT, TDM_BCLK_HZ, 1, 0, 1 };
    #pragma pack(pop)
    u8 pkt[64];

    tdm.sync_mode = (u16)pipa_tune("sync", 1); tdm.delay = (u16)pipa_tune("delay", 1);
    if (!afe_set_port_param(AFE_PORT_TERT_TDM_RX, AFE_MOD_I2S /* AUDIO_DEV_INTERFACE */, AFE_PARAM_TDM_CFG, &tdm, sizeof(tdm)))
        return FALSE;
    if (!afe_set_port_param(AFE_PORT_TERT_TDM_RX, AFE_MOD_TDM, AFE_PARAM_SLOT_MAP, &smap, sizeof(smap)))
        return FALSE;
    elish_log("sound: TDM port 0x%x configured (4 ch, 8x32 slots, mask 0x0f, data delay %u)\n", AFE_PORT_TERT_TDM_RX, (u32)tdm.delay);

    RtlZeroMemory(pkt, sizeof(pkt));
    *(u32 *)pkt = (u32)(sizeof(hdr) + sizeof(clk));
    hdr.mod = AFE_MOD_CLOCK; hdr.param = AFE_PARAM_CLOCK; hdr.sz = sizeof(clk); hdr.rsv = 0;
    RtlCopyMemory(pkt + 16, &hdr, sizeof(hdr));
    RtlCopyMemory(pkt + 16 + sizeof(hdr), &clk, sizeof(clk));
    if (!apr_cmd("AFE CLK on", APR_SVC_AFE, 0, AFE_SVC_SET_PARAM, pkt, 16 + sizeof(hdr) + sizeof(clk), 0, NULL))
        return FALSE;

    u16 st[2] = { AFE_PORT_TERT_TDM_RX, 0 };
    if (!apr_cmd("AFE START", APR_SVC_AFE, 0, AFE_CMD_START, st, sizeof(st), 0, NULL))
        return FALSE;
    elish_log("sound: TDM port started\n");
    g_afe_on = TRUE;
    return TRUE;
}

static u32 g_ch4;
u32 pipa_tune(const char *key, u32 dflt);

static BOOLEAN stream_open_hw(void)
{
    g_ch4 = pipa_tune("ch4", 0);
    PHYSICAL_ADDRESS low = { 0 }, high, bound = { 0 };
    high.QuadPart = 0xFFFFFFFFLL;
    g_dma_va = (u8 *)MmAllocateContiguousMemorySpecifyCache(BUFFER_BYTES, low, high, bound, MmNonCached);
    if (!g_dma_va) return FALSE;
    RtlZeroMemory(g_dma_va, BUFFER_BYTES);
    PHYSICAL_ADDRESS pa = MmGetPhysicalAddress(g_dma_va);
    g_dma_dsp_addr = (u64)pa.QuadPart | AUDIO_STREAM_BITS;

    #pragma pack(push, 1)
    struct { u16 pool, regions; u32 prop; u32 lo, hi, sz; } map = {
        3, 1, 0, (u32)g_dma_dsp_addr, (u32)(g_dma_dsp_addr >> 32), BUFFER_BYTES
    };
    struct { u16 flags, mode, ep1, ep2; u32 topo; u16 ch, bits; u32 rate; u8 chmap[8]; } open = {
        0, 1, AFE_PORT_TERT_TDM_RX, 0xffff, 0x00010312u, 4, 16, RATE, { 1, 2, 4, 5, 0, 0, 0, 0 }   /* pipa: FL FR LS RS like Linux */
    };
    struct { u32 mat, sess; u16 sid, copps; u16 copp[2]; } route = { 0, 1, SESSION, 1, { 0, 0 } };
    struct { u32 flags; u16 sink, bits; u32 topo, fmt; } wr = { 0, 0, 16, 0x00010c68u, 0x00010da5u };
    struct { u32 sz; u16 ch, bits; u32 rate; u16 is_sig, rsv; u8 chmap[8]; } fmt = {
        20, 2, 16, RATE, 1, 0, { 1, 2, 0, 0, 0, 0, 0, 0 }
    };
    #pragma pack(pop)
    if (g_ch4) { fmt.ch = 4; fmt.chmap[2] = 4; fmt.chmap[3] = 5; }
    u32 run[3] = { 0, 0, 0 };
    ELISH_APR_ANSWER ans;

    BOOLEAN map_ok = FALSE;
    for (u32 r = 0; r < 8; r++) {
        if (apr_cmd("ASM MAP", APR_SVC_ASM, 0, ASM_CMD_MAP, &map, sizeof(map), ASM_RSP_MAP, &ans)) {
            map_ok = TRUE;
            break;
        }
        elish_sleep_ms(100);
    }
    if (!map_ok) return FALSE;
    g_mapped = TRUE; g_map_handle = ans.words[0];
#if ELISH_DEBUG_LOG
    elish_log("sound: pb map=0x%x addr=0x%llx\n", g_map_handle, g_dma_dsp_addr);
#endif

    if (!apr_cmd("ADM OPEN", APR_SVC_ADM, AFE_PORT_TERT_TDM_RX, ADM_CMD_OPEN_V5, &open, sizeof(open), ADM_RSP_OPEN_V5, &ans) ||
        ans.words[0] != 0) return FALSE;
    g_copp_open = TRUE; g_copp = ans.words[1] & 0xffffu;
    route.copp[0] = (u16)g_copp;

    if (!apr_cmd("ASM OPEN", APR_SVC_ASM, STREAM_PORT, ASM_CMD_OPEN_WR_V3, &wr, sizeof(wr), 0, NULL)) return FALSE;
    g_stream_open = TRUE;

    return apr_cmd("ADM ROUTE", APR_SVC_ADM, 0, ADM_CMD_ROUTE_V5, &route, sizeof(route), 0, NULL) &&
           apr_cmd("ASM FMT", APR_SVC_ASM, STREAM_PORT, ASM_CMD_FMT_V2, &fmt, sizeof(fmt), 0, NULL) &&
           apr_cmd("ASM RUN", APR_SVC_ASM, STREAM_PORT, ASM_CMD_RUN_V2, run, sizeof(run), 0, NULL);
}


/* ---------------- Stage 1 WCD9380 + SoundWire Probe (opt-in: \SystemRoot\Temp\elish_mic_probe.flag) ---------------- */
#define AFE_CMD_HW_VOTE         0x000100F4u
#define AFE_CMD_HW_DEVOTE       0x000100F6u
#define AFE_HW_MACRO_BLOCK      0x3u
#define AFE_HW_DCODEC_BLOCK     0x4u
#define AFE_CLK_VA_CORE_MCLK    0x30Bu
#define AFE_CLK_TX_CORE_MCLK    0x30Cu
#define AFE_CLK_TX_CORE_NPL     0x30Du
#define AFE_CLK_RX_CORE_MCLK    0x30Eu
#define AFE_CLK_RX_CORE_NPL     0x30Fu
#define AFE_CLK_VA_CORE_2X_MCLK 0x310u
#define TLMM_SOUTH_PHYS         0x0F500000ULL
#define WCD_RST_PIN             32u
#define RXMACRO_PHYS            0x03200000ULL
#define SWR1_PHYS               0x03210000ULL
#define TXMACRO_PHYS            0x03220000ULL
#define SWR2_PHYS               0x03230000ULL
#define VAMACRO_PHYS            0x03370000ULL
#define LPASS_TLMM_PHYS         0x033C0000ULL
#define MACRO_SIZE              0x1000u
#define SWR_SIZE                0x2000u
#define LPASS_TLMM_SIZE         0x10000u

static u32 g_mic_h_macro, g_mic_h_dcodec, g_mic_h_avt;

static BOOLEAN mic_flag_exists(void)
{
    UNICODE_STRING u; OBJECT_ATTRIBUTES oa; IO_STATUS_BLOCK io; HANDLE h;
    RtlInitUnicodeString(&u, L"\\SystemRoot\\Temp\\elish_mic_probe.flag");
    InitializeObjectAttributes(&oa, &u, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    if (NT_SUCCESS(ZwOpenFile(&h, FILE_READ_ATTRIBUTES | SYNCHRONIZE, &oa, &io,
                              FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                              FILE_SYNCHRONOUS_IO_NONALERT))) {
        ZwClose(h);
        return TRUE;
    }
    return FALSE;
}

static BOOLEAN afe_set_lpass_clk(u32 clk_id, u32 hz, u32 en)
{
    #pragma pack(push, 1)
    struct { u32 mod, param; u16 sz, rsv; } hdr;
    struct { u32 ver, id, hz; u16 attr, root; u32 en; } clk = { 1, clk_id, hz, 1, 0, en };
    #pragma pack(pop)
    u8 pkt[64];
    RtlZeroMemory(pkt, sizeof(pkt));
    *(u32 *)pkt = (u32)(sizeof(hdr) + sizeof(clk));
    hdr.mod = AFE_MOD_CLOCK; hdr.param = AFE_PARAM_CLOCK; hdr.sz = sizeof(clk); hdr.rsv = 0;
    RtlCopyMemory(pkt + 16, &hdr, sizeof(hdr));
    RtlCopyMemory(pkt + 16 + sizeof(hdr), &clk, sizeof(clk));
    return elish_adsp_apr(APR_SVC_AFE, 0, 0, AFE_SVC_SET_PARAM, pkt, 16 + sizeof(hdr) + sizeof(clk), 1000, NULL);
}

static s32 read_cap_peak(void)
{
    u32 rd2[5] = { (u32)g_cap_dma_dsp_addr, (u32)(g_cap_dma_dsp_addr >> 32), g_cap_map_handle, 3840u, 0u };
    ELISH_APR_ANSWER a2;
    if (!elish_adsp_apr(APR_SVC_ASM, STREAM_PORT_CAP, READ_TOKEN | 0u, ASM_CMD_READ_V2, rd2, sizeof(rd2), 250, &a2) ||
        a2.opcode != ASM_EVT_RD_DONE_V2) return -1;
    const s16 *sp = (const s16 *)g_cap_dma_va;
    s32 pk = 0;
    for (u32 i = 0; i < 3840u / 2u; i++) {
        s32 v = sp[i] < 0 ? -sp[i] : sp[i];
        if (v > pk) pk = v;
    }
    return pk;
}

static u32 swr_rd_byte(volatile u8 *swr, u16 reg, u8 *cid_io)
{
    u8 cid = *cid_io;
    cid = (cid < 14u) ? (u8)(cid + 1u) : 1u;
    *cid_io = cid;
    /* Drain stale RX FIFO */
    for (u32 d = 0; d < 16u && (((elish_rd32(swr, 0x30Cu) >> 16) & 0x1Fu) > 0u); d++) {
        (void)elish_rd32(swr, 0x318u);
    }
    elish_wr32(swr, 0x304u, (u32)reg | ((u32)cid << 16) | (1u << 20) | (1u << 24));
    for (u32 t = 0; t < 60u; t++) {
        elish_spin_us(50);
        if (((elish_rd32(swr, 0x30Cu) >> 16) & 0x1Fu) > 0u) {
            u32 v = elish_rd32(swr, 0x318u);
            if (((v >> 8) & 0xFu) == cid) return v & 0xFFu;
        }
    }
    return 0xFFu;
}

static void elish_mic_stage1_probe(void)
{
    elish_log("mic-probe: starting Stage 1 (LPASS clk + WCD9380 rst + SoundWire enum)\n");

    #pragma pack(push, 1)
    struct { u32 block_id; char name[8]; } vote = { 0, "elish" };
    struct { u32 block_id; u32 handle; } devote = { 0, 0 };
    #pragma pack(pop)
    ELISH_APR_ANSWER ans;
    u32 h_macro = 0, h_dcodec = 0;
    BOOLEAN vote_ok[2] = { FALSE, FALSE };

    vote.block_id = AFE_HW_MACRO_BLOCK;
    if (elish_adsp_apr(APR_SVC_AFE, 0, 0, AFE_CMD_HW_VOTE, &vote, sizeof(vote), 1000, &ans)) {
        h_macro = ans.words[0];
        vote_ok[0] = (ans.opcode == 0x000100F5u);
        if (!vote_ok[0]) h_macro = 0;
        g_mic_h_macro = h_macro;
        elish_log("mic-probe: MACRO vote rsp op=0x%x handle=0x%x\n", ans.opcode, h_macro);
    } else {
        elish_log("mic-probe: MACRO vote TIMEOUT\n");
    }

    vote.block_id = 2u; /* AFE_HW_AVTIMER_BLOCK */
    if (elish_adsp_apr(APR_SVC_AFE, 0, 0, AFE_CMD_HW_VOTE, &vote, sizeof(vote), 1000, &ans)) {
        g_mic_h_avt = ans.words[0];
        elish_log("mic-probe: AVTIMER vote rsp op=0x%x handle=0x%x\n", ans.opcode, ans.words[0]);
    }
    vote.block_id = AFE_HW_DCODEC_BLOCK;
    if (elish_adsp_apr(APR_SVC_AFE, 0, 0, AFE_CMD_HW_VOTE, &vote, sizeof(vote), 1000, &ans)) {
        h_dcodec = ans.words[0];
        vote_ok[1] = (ans.opcode == 0x000100F5u);
        if (!vote_ok[1]) h_dcodec = 0;
        g_mic_h_dcodec = h_dcodec;
        elish_log("mic-probe: DCODEC vote rsp op=0x%x handle=0x%x\n", ans.opcode, h_dcodec);
    } else {
        elish_log("mic-probe: DCODEC vote TIMEOUT\n");
    }

    /* pipa: the macro registers below hang the bus when LPASS is not voted on: both votes must have
     * returned a handle (0x100F5), a refusal comes back as a basic response. */
    if (!vote_ok[0] || !vote_ok[1]) { elish_log("mic: LPASS votes missing, not touching the macros\n"); return; }

    /* Configure LPASS LPI TLMM pins 0..2 (TX SWR) and 3..5 (RX SWR) to func 1 */
    volatile u8 *lpi = (volatile u8 *)elish_map_io(LPASS_TLMM_PHYS, LPASS_TLMM_SIZE, FALSE);
    if (lpi) {
        static const u32 lpi_cfg[6] = { 0x04u, 0x06u, 0x06u, 0x04u, 0x06u, 0x06u };
        u32 before0 = elish_rd32(lpi, 0x0000u), before3 = elish_rd32(lpi, 0x3000u);
        for (u32 p = 0; p < 6; p++) {
            elish_wr32(lpi, p * 0x1000u, lpi_cfg[p]);
        }
        elish_dsb();
        elish_log("mic-probe: lpi_tlmm p0=0x%x->0x%x p3=0x%x->0x%x\n",
                  before0, elish_rd32(lpi, 0x0000u), before3, elish_rd32(lpi, 0x3000u));
        elish_unmap_io((void *)lpi, LPASS_TLMM_SIZE);
    }

    elish_log("mic-probe: clk tx_mclk=%u tx_npl=%u rx_mclk=%u rx_npl=%u va_mclk=%u va_2x=%u dcdc=%u im0=%u im1=%u\n",
        afe_set_lpass_clk(AFE_CLK_TX_CORE_MCLK, 19200000u, 1),
        afe_set_lpass_clk(AFE_CLK_TX_CORE_NPL,  19200000u, 1),
        afe_set_lpass_clk(AFE_CLK_RX_CORE_MCLK, 19200000u, 1),
        afe_set_lpass_clk(AFE_CLK_RX_CORE_NPL,  19200000u, 1),
        afe_set_lpass_clk(AFE_CLK_VA_CORE_MCLK, 19200000u, 1),
        afe_set_lpass_clk(AFE_CLK_VA_CORE_2X_MCLK, 19200000u, 1),
        afe_set_lpass_clk(0x306u, 19200000u, 1),
        afe_set_lpass_clk(0x307u, 19200000u, 1),
        afe_set_lpass_clk(0x308u, 19200000u, 1));
    volatile u8 *aon = (volatile u8 *)elish_map_io(0x033A0000ULL, 0x1000u, FALSE);
    if (aon) {
        elish_log("mic-probe: aoncc_gfm=0x%x\n", elish_rd32(aon, 0x0000u));
        elish_unmap_io((void *)aon, 0x1000u);
    }
    volatile u8 *vam = (volatile u8 *)elish_map_io(VAMACRO_PHYS, MACRO_SIZE, FALSE);
    if (vam) {
        elish_wr32(vam, 0x0000u, elish_rd32(vam, 0x0000u) | 1u);
        elish_wr32(vam, 0x0004u, elish_rd32(vam, 0x0004u) | 1u);
        elish_wr32(vam, 0x0400u, 0x24u); /* VA TX0_PATH_CTL */
        elish_wr32(vam, 0x0480u, 0x24u); /* VA TX1_PATH_CTL */
        elish_log("mic-probe: vamacro mclk=0x%x fsgen=0x%x p0=0x%x\n",
                  elish_rd32(vam, 0x0000u), elish_rd32(vam, 0x0004u), elish_rd32(vam, 0x0400u));
        elish_unmap_io((void *)vam, MACRO_SIZE);
    }

    volatile u8 *tlmm_s = (volatile u8 *)elish_map_io(TLMM_SOUTH_PHYS, TLMM_SIZE, FALSE);
    if (tlmm_s) {
        elish_wr32(tlmm_s, GPIO_IO(WCD_RST_PIN), 0u);
        elish_wr32(tlmm_s, GPIO_CFG(WCD_RST_PIN), CFG_OUTPUT);
        elish_sleep_ms(20);
        elish_wr32(tlmm_s, GPIO_IO(WCD_RST_PIN), 2u);
        elish_sleep_ms(20);
        elish_unmap_io((void *)tlmm_s, TLMM_SIZE);
        elish_log("mic-probe: WCD9380 GPIO 32 reset pulsed\n");
    }

    /* Enable MCLK + SWR clock/reset inside rxmacro (0x03200000) and txmacro (0x03220000) */
    volatile u8 *rxm = (volatile u8 *)elish_map_io(RXMACRO_PHYS, MACRO_SIZE, FALSE);
    if (rxm) {
        elish_wr32(rxm, 0x0100u, elish_rd32(rxm, 0x0100u) | 1u);
        elish_wr32(rxm, 0x0104u, elish_rd32(rxm, 0x0104u) | 1u);
        elish_wr32(rxm, 0x0108u, 2u);
        elish_sleep_ms(1);
        elish_wr32(rxm, 0x0108u, 1u);
        elish_log("mic-probe: rxmacro mclk=0x%x swr=0x%x\n", elish_rd32(rxm, 0x0100u), elish_rd32(rxm, 0x0108u));
        elish_unmap_io((void *)rxm, MACRO_SIZE);
    }
    volatile u8 *txm = (volatile u8 *)elish_map_io(TXMACRO_PHYS, MACRO_SIZE, FALSE);
    if (txm) {
        elish_wr32(txm, 0x0000u, elish_rd32(txm, 0x0000u) | 1u);
        elish_wr32(txm, 0x0004u, elish_rd32(txm, 0x0004u) | 1u);
        elish_wr32(txm, 0x0008u, 2u);
        elish_sleep_ms(1);
        elish_wr32(txm, 0x0008u, 1u);
        elish_log("mic-probe: txmacro mclk=0x%x fs=0x%x swr=0x%x\n", elish_rd32(txm, 0x0000u), elish_rd32(txm, 0x0004u), elish_rd32(txm, 0x0008u));
        elish_unmap_io((void *)txm, MACRO_SIZE);
    }

    static const struct { const char *name; u64 pa; } swrs[2] = {
        { "swr1(RX)", SWR1_PHYS }, { "swr2(TX)", SWR2_PHYS }
    };
    for (u32 b = 0; b < 2; b++) {
        volatile u8 *swr = (volatile u8 *)elish_map_io(swrs[b].pa, SWR_SIZE, FALSE);
        if (!swr) { elish_log("mic-probe: %s map failed\n", swrs[b].name); continue; }
        u32 ver = elish_rd32(swr, 0x00u);
        u32 par = elish_rd32(swr, 0x100u);
        elish_wr32(swr, 0x101Cu, (b == 1 ? ((1u << 3) | 7u) : ((1u << 3) | 7u))); /* 50 rows x 16 cols (v1.5.1) */
        elish_wr32(swr, 0x500u, 1u);
        elish_wr32(swr, 0x1048u, elish_rd32(swr, 0x1048u) | 0x003FFF00u);
        elish_wr32(swr, 0x1044u, 2u); /* SWRM_MCP_BUS_CLK_START */
        elish_wr32(swr, 0x314u, 0x80000007u); /* SWRM_CMD_FIFO_CFG: retries=7 + continue_on_ignore */
        elish_wr32(swr, 0x04u, elish_rd32(swr, 0x04u) | 3u); /* IRQ_LEVEL_OR_PULSE | ENABLE */
        elish_sleep_ms(50);
        u32 csts = elish_rd32(swr, 0x14u);
        u32 msts = elish_rd32(swr, 0x104Cu);
        u32 slv  = elish_rd32(swr, 0x1090u);
        elish_log("mic-probe: %s ver=0x%x params=0x%x csts=0x%x msts=0x%x slv_sts=0x%x\n",
                  swrs[b].name, ver, par, csts, msts, slv);
        for (u32 m = 0; m < 4; m++) {
            u32 id1 = elish_rd32(swr, 0x530u + 8u * m);
            u32 id2 = elish_rd32(swr, 0x534u + 8u * m);
            if (id1 || id2) elish_log("mic-probe: %s dev[%u] id1=0x%08x id2=0x%08x\n", swrs[b].name, m, id1, id2);
        }
        if (b == 1 && (slv & 0xCu) != 0) {
            /* swr2(TX) dev_num = 1 enumerated: configure WCD9380 + TX_CODEC_DMA_TX_3 */
            u32 wcmd_id = 0;
            elish_wr32(swr, 0x208u, elish_rd32(swr, 0x200u)); /* clear stale interrupts */
            #define SWR_WR(r, v) do { \
                for (u32 _wt = 0; _wt < 100; _wt++) { \
                    if (((elish_rd32(swr, 0x30Cu) >> 8) & 0x1Fu) == 0u) break; \
                    elish_spin_us(100); \
                } \
                wcmd_id = (wcmd_id < 14u) ? (wcmd_id + 1u) : 1u; \
                elish_wr32(swr, 0x300u, ((u32)(r) & 0xFFFFu) | (wcmd_id << 16) | (1u << 20) | (((u32)(v) & 0xFFu) << 24)); \
                for (u32 _wt = 0; _wt < 100; _wt++) { \
                    if (((elish_rd32(swr, 0x30Cu) >> 8) & 0x1Fu) == 0u) break; \
                    elish_spin_us(100); \
                } \
                elish_spin_us(150); \
            } while (0)
            u8 cid = 1;
            u32 r_ch1 = 0, r_mux = 0;
            elish_wr32(swr, 0x304u, 0x300Eu | ((u32)cid << 16) | (1u << 20));
            for (u32 t = 0; t < 20; t++) { elish_spin_us(50); u32 v = elish_rd32(swr, 0x318u); if (((v >> 8) & 0xFu) == cid) { r_ch1 = v & 0xFFu; break; } }
            cid = 2;
            elish_wr32(swr, 0x304u, 0x3127u | ((u32)cid << 16) | (1u << 20));
            for (u32 t = 0; t < 20; t++) { elish_spin_us(50); u32 v = elish_rd32(swr, 0x318u); if (((v >> 8) & 0xFu) == cid) { r_mux = v & 0xFFu; break; } }
            elish_log("mic: wcd9380 pre ch1=0x%02x mux=0x%02x\n", r_ch1, r_mux);

            /* Wake WCD9380 from sleep (WCD938X_SLEEP_CTL 0x3103) + ANA_BIAS + TX clocks */
            u32 slp_pre = 0xFF;
            elish_wr32(swr, 0x304u, 0x3103u | (10u << 16) | (1u << 20) | (1u << 24));
            for (u32 t = 0; t < 40; t++) { elish_spin_us(50); u32 v = elish_rd32(swr, 0x318u); if (((v >> 8) & 0xFu) == 10u) { slp_pre = v & 0xFFu; break; } }
            SWR_WR(0x3103u, 0x1Eu); /* WCD938X_SLEEP_CTL: 0x0E */
            SWR_WR(0x3103u, 0x9Eu); /* WCD938X_SLEEP_CTL: 0x80 */
            elish_sleep_ms(1);
            SWR_WR(0x3103u, 0xDEu); /* WCD938X_SLEEP_CTL: 0x40 */
            elish_sleep_ms(1);
            SWR_WR(0x3001u, 0x80u); /* WCD938X_ANA_BIAS: ANALOG_BIAS_EN */
            SWR_WR(0x3001u, 0xC0u); /* WCD938X_ANA_BIAS: ANALOG_BIAS_EN + PRECHRG */
            elish_sleep_ms(10);
            SWR_WR(0x3001u, 0x80u); /* WCD938X_ANA_BIAS: keep ANALOG_BIAS_EN, clear PRECHRG */
            SWR_WR(0x3405u, 0x00u); /* WCD938X_DIGITAL_SWR_TX_CLK_RATE: 9.6MHz */
            SWR_WR(0x3410u, 0x03u); /* Linux live: TX0=NORMAL(0x3) */
            SWR_WR(0x3411u, 0x30u); /* Linux live: TX3=NORMAL(0x3) */
            SWR_WR(0x3408u, 0x18u); /* Linux live: ANA_CLK_CTL=0x18 */
            SWR_WR(0x3409u, 0xF0u); /* Linux live: DIG_CLK_CTL=0xF0 */
            SWR_WR(0x3417u, 0x1Fu); /* Linux live: ANA_TX_CLK_CTL=0x1F */
            SWR_WR(0x3457u, 0x02u); /* Linux live: CDC_REQ_CTL=0x02 */
            SWR_WR(0x3128u, 0x00u); /* Linux live: WCD938X_LDORXTX_MODE=0x00 (default 0x0C) */
            SWR_WR(0x3129u, 0x0Cu); /* Linux live: WCD938X_LDORXTX_CONFIG=0x0C (default 0x10) */
            SWR_WR(0x3029u, 0x85u); /* Linux live: BIAS_VBG_FINE_ADJ=0x85 */
            SWR_WR(0x306Bu, 0xFAu); /* Linux live: MICB1_TEST_CTL_2=0xFA */
            SWR_WR(0x306Eu, 0xFAu); /* Linux live: MICB2_TEST_CTL_2=0xFA */
            SWR_WR(0x3071u, 0xFAu); /* Linux live: MICB3_TEST_CTL_2=0xFA */
            SWR_WR(0x3074u, 0xFAu); /* Linux live: MICB4_TEST_CTL_2=0xFA */
            SWR_WR(0x308Fu, 0xFAu); /* Linux live: TX_3_4_TEST_BLK_EN2=0xFA (ADC4 enable!) */
            SWR_WR(0x3040u, 0x01u); /* Linux live */
            SWR_WR(0x305Bu, 0x30u); /* Linux live */
            SWR_WR(0x31DFu, 0x08u); /* Linux live */
            SWR_WR(0x31E1u, 0x14u); /* Linux live */
            SWR_WR(0x346Bu, 0x4Cu); /* Linux live */
            SWR_WR(0x3471u, 0x10u); /* Linux live */
            SWR_WR(0x345Bu, 0x06u); /* Linux live: CDC_DMIC_CTL=0x06 */
            u8 pcid = 1u;
            u32 pre3140 = swr_rd_byte(swr, 0x3140u, &pcid);
            u32 pre308f = swr_rd_byte(swr, 0x308Fu, &pcid);
            SWR_WR(0x3140u, 0x95u); /* Linux live: TX_COM_NEW_INT_TXFE_ICTRL_STG2MAIN */
            SWR_WR(0x3141u, 0x95u); /* Linux live: TX_COM_NEW_INT_TXFE_ICTRL_STG2CASC */
            SWR_WR(0x34A4u, 0x08u); /* Linux live */
            SWR_WR(0x31B1u, 0x08u); /* Linux live */
            SWR_WR(0x3022u, 0x63u); /* Linux live: ANA_MICB1=0x63 (2.75V) */
            SWR_WR(0x3023u, 0x23u); /* Linux live: ANA_MICB2=0x23 */
            SWR_WR(0x3024u, 0x90u); /* Linux live: ANA_MICB3=0x90 */
            SWR_WR(0x3025u, 0x63u); /* Linux live: ANA_MICB4=0x63 */
            SWR_WR(0x3026u, 0x63u); /* Linux live: 0x3026=0x63 */
            SWR_WR(0x3127u, 0x00u); /* TX_NEW_AMIC_MUX_CFG=0x00 */
            SWR_WR(0x300Eu, 0x34u); /* Linux live: ANA_TX_CH1=0x34 (ADC1=20) */
            SWR_WR(0x300Fu, 0x80u); /* HPF1_INIT=1 pulse */
            SWR_WR(0x3010u, 0x20u); /* Linux live: ANA_TX_CH3=0x20 */
            SWR_WR(0x3011u, 0x94u); /* HPF4_INIT=1 pulse + ADC4=20 */
            elish_sleep_ms(1);
            SWR_WR(0x300Fu, 0x00u); /* HPF1_INIT=0 */
            SWR_WR(0x3011u, 0x14u); /* HPF4_INIT=0 + ADC4=20 */
            elish_log("mic: wcd_pre 3140=0x%02x 308f=0x%02x -> 3140=0x%02x\n",
                      pre3140, pre308f, swr_rd_byte(swr, 0x3140u, &pcid));
            elish_log("mic: wcd9380 slp_pre=0x%02x\n", slp_pre);

            /* Read back to verify SWR_WR landed */
            u32 rb_bias = 0, rb_clk = 0, rb_ch1 = 0;
            elish_wr32(swr, 0x304u, 0x3001u | (3u << 16) | (1u << 20));
            for (u32 t = 0; t < 20; t++) { elish_spin_us(50); u32 v = elish_rd32(swr, 0x318u); if (((v >> 8) & 0xFu) == 3u) { rb_bias = v & 0xFFu; break; } }
            elish_wr32(swr, 0x304u, 0x3408u | (4u << 16) | (1u << 20));
            for (u32 t = 0; t < 20; t++) { elish_spin_us(50); u32 v = elish_rd32(swr, 0x318u); if (((v >> 8) & 0xFu) == 4u) { rb_clk = v & 0xFFu; break; } }
            elish_wr32(swr, 0x304u, 0x300Eu | (5u << 16) | (1u << 20));
            for (u32 t = 0; t < 20; t++) { elish_spin_us(50); u32 v = elish_rd32(swr, 0x318u); if (((v >> 8) & 0xFu) == 5u) { rb_ch1 = v & 0xFFu; break; } }
            elish_log("mic: wcd9380 post bias=0x%02x clk=0x%02x ch1=0x%02x\n", rb_bias, rb_clk, rb_ch1);

            /* Diagnostic: read SCP (0x40..0x55) + WCD Digital ID/RST (0x3401..0x3421) */
            {
                u8 dcid = 1u;
                u32 scp40 = swr_rd_byte(swr, 0x0040u, &dcid);
                u32 scp41 = swr_rd_byte(swr, 0x0041u, &dcid);
                u32 scp44_pre = swr_rd_byte(swr, 0x0044u, &dcid);
                u32 scp45 = swr_rd_byte(swr, 0x0045u, &dcid);
                u32 scp46 = swr_rd_byte(swr, 0x0046u, &dcid);
                u32 scp48 = swr_rd_byte(swr, 0x0048u, &dcid);
                u32 scp49 = swr_rd_byte(swr, 0x0049u, &dcid);
                u32 id0 = swr_rd_byte(swr, 0x3401u, &dcid);
                u32 id2 = swr_rd_byte(swr, 0x3403u, &dcid);
                u32 id3 = swr_rd_byte(swr, 0x3404u, &dcid);
                u32 rst_a = swr_rd_byte(swr, 0x340Au, &dcid);
                u32 tx_rst = swr_rd_byte(swr, 0x341Eu, &dcid);
                u32 cdc_rst = swr_rd_byte(swr, 0x3420u, &dcid);
                elish_log("mic: wcd_scp 40=%02x 41=%02x 44=%02x 45=%02x 46=%02x pg=%02x/%02x | id=%02x.%02x.%02x swr_rst=%02x tx_rst=%02x cdc_rst=%02x\n",
                          scp40, scp41, scp44_pre, scp45, scp46, scp48, scp49, id0, id2, id3, rst_a, tx_rst, cdc_rst);
            }

            /* Follow Linux stream.c: 1) Program Bank 1 -> 2) Bank Switch B1 -> 3) Prepare -> 4) Program Bank 0 + ChannelEn -> 5) Bank Switch B0 */
            /* Step 1: Program Bank 1 transport on Slave DP1/DP2 + Master Ports 2/3 */
            SWR_WR(0x0102u, 0x00u); SWR_WR(0x0202u, 0x00u);
            SWR_WR(0x0132u, 0x01u); SWR_WR(0x0134u, 0x01u); SWR_WR(0x0135u, 0x00u); SWR_WR(0x0138u, 0x00u);
            SWR_WR(0x0232u, 0x01u); SWR_WR(0x0234u, 0x00u); SWR_WR(0x0235u, 0x00u); SWR_WR(0x0238u, 0x01u);
            elish_wr32(swr, 0x105Cu, (1u << 3) | 7u);
            elish_wr32(swr, 0x122Cu, 0x00u); elish_wr32(swr, 0x1268u, 0x0u); elish_wr32(swr, 0x1274u, 0x00u); elish_wr32(swr, 0x1264u, 0x00000101u);
            elish_wr32(swr, 0x132Cu, 0x00u); elish_wr32(swr, 0x1368u, 0x1u); elish_wr32(swr, 0x1374u, 0x00u); elish_wr32(swr, 0x1364u, 0x00000001u);
            elish_wr32(swr, 0x1424u, 0u); elish_wr32(swr, 0x1464u, 0u);
            elish_wr32(swr, 0x1524u, 0u); elish_wr32(swr, 0x1564u, 0u);

            /* Step 2: Broadcast Bank Switch to Bank 1 (0x70 = 0x0F) */
            elish_wr32(swr, 0x208u, elish_rd32(swr, 0x200u));
            elish_wr32(swr, 0x300u, 0x0070u | (0xFu << 16) | (0xFu << 20) | (0x0Fu << 24));
            elish_sleep_ms(10);

            /* Step 3: Prepare DP1 + DP2 on Slave */
            SWR_WR(0x0105u, 0x03u); SWR_WR(0x0205u, 0x03u);
            elish_sleep_ms(2);
            u8 rcid = 1u;
            u32 dp1ps_pre = swr_rd_byte(swr, 0x0104u, &rcid);
            u32 dp2ps_pre = swr_rd_byte(swr, 0x0204u, &rcid);

            /* Step 4: Program Bank 0 transport + ChannelEn on Slave DP1/DP2 + Master Ports 2/3 */
            SWR_WR(0x0122u, 0x01u); SWR_WR(0x0124u, 0x01u); SWR_WR(0x0125u, 0x00u); SWR_WR(0x0128u, 0x00u);
            SWR_WR(0x0222u, 0x01u); SWR_WR(0x0224u, 0x00u); SWR_WR(0x0225u, 0x00u); SWR_WR(0x0228u, 0x01u);
            SWR_WR(0x0120u, 0x03u); SWR_WR(0x0220u, 0x03u);
            elish_wr32(swr, 0x101Cu, (1u << 3) | 7u);
            elish_wr32(swr, 0x1228u, 0x0u); elish_wr32(swr, 0x1234u, 0x00u); elish_wr32(swr, 0x1224u, 0x03000101u);
            elish_wr32(swr, 0x1328u, 0x1u); elish_wr32(swr, 0x1334u, 0x00u); elish_wr32(swr, 0x1324u, 0x03000001u);
            u32 dp1b0_pre = swr_rd_byte(swr, 0x0120u, &rcid);
            u32 dp2b0_pre = swr_rd_byte(swr, 0x0220u, &rcid);
            elish_log("mic: wcd_pre_bs dp1..2b0=%02x/%02x ps=%x/%x\n", dp1b0_pre, dp2b0_pre, dp1ps_pre, dp2ps_pre);

            /* Step 5: Broadcast Bank Switch to Bank 0 (0x60 = 0x0F) */
            elish_wr32(swr, 0x208u, elish_rd32(swr, 0x200u));
            elish_wr32(swr, 0x300u, 0x0060u | (0xFu << 16) | (0xFu << 20) | (0x0Fu << 24));
            elish_sleep_ms(10);

            u32 dp1ps_post = swr_rd_byte(swr, 0x0104u, &rcid);
            u32 dp2ps_post = swr_rd_byte(swr, 0x0204u, &rcid);
            u32 scp44 = swr_rd_byte(swr, 0x0044u, &rcid);
            u32 dp1b0 = swr_rd_byte(swr, 0x0120u, &rcid);
            u32 dp2b0 = swr_rd_byte(swr, 0x0220u, &rcid);
            u32 rst3406 = swr_rd_byte(swr, 0x3406u, &rcid);
            u32 dig3409 = swr_rd_byte(swr, 0x3409u, &rcid);
            u32 txm3410 = swr_rd_byte(swr, 0x3410u, &rcid);
            u32 sc3417  = swr_rd_byte(swr, 0x3417u, &rcid);
            u32 mb1     = swr_rd_byte(swr, 0x3022u, &rcid);
            u32 ldo_m   = swr_rd_byte(swr, 0x3128u, &rcid);
            u32 ldo_c   = swr_rd_byte(swr, 0x3129u, &rcid);
            u32 blk2    = swr_rd_byte(swr, 0x308Fu, &rcid);
            elish_log("mic: wcd_ldo mode=0x%02x cfg=0x%02x blk2=0x%02x\n", ldo_m, ldo_c, blk2);
            elish_log("mic: swr2 post_bs msts=0x%x dp1ps=0x%x dp2ps=0x%x intr=0x%x p2=0x%x p3=0x%x\n",
                      elish_rd32(swr, 0x104Cu), dp1ps_post, dp2ps_post, elish_rd32(swr, 0x200u),
                      elish_rd32(swr, 0x1224u), elish_rd32(swr, 0x1324u));
            elish_log("mic: wcd_rb scp44=0x%02x dp1b0=0x%02x dp2b0=0x%02x rst=0x%02x dig=0x%02x txm=0x%02x sc=0x%02x mb1=0x%02x\n",
                      scp44, dp1b0, dp2b0, rst3406, dig3409, txm3410, sc3417, mb1);
            #undef SWR_WR
        }
        elish_unmap_io((void *)swr, SWR_SIZE);
    }

    /* Configure TX macro matching live Arch Linux 7.2.0 dump:
     * DEC0: SMIC0=ADC3 (0x0100=4) + SWR_MIC (0x0104=1!)
     * DEC1: SMIC1=ADC0 (0x0108=1) + SWR_MIC (0x010C=1!) */
    txm = (volatile u8 *)elish_map_io(TXMACRO_PHYS, MACRO_SIZE, FALSE);
    if (txm) {
        elish_wr32(txm, 0x0088u, 0x00u);
        elish_wr32(txm, 0x0090u, 0x01u); /* FREQ_MCLK=1 */
        elish_wr32(txm, 0x00A4u, 0x0Cu);
        elish_wr32(txm, 0x00C0u, 0x0Eu); elish_wr32(txm, 0x00C4u, 0x0Eu);
        elish_wr32(txm, 0x00C8u, 0x0Eu); elish_wr32(txm, 0x00CCu, 0x0Eu);
        elish_wr32(txm, 0x00D0u, 0x00u);
        elish_wr32(txm, 0x00D4u, 0x00u);
        elish_wr32(txm, 0x0100u, 0x04u); /* ADC_MUX0_CFG0: SMIC0=ADC3 (WCD ADC4) */
        elish_wr32(txm, 0x0104u, 0x01u); /* ADC_MUX0_CFG1: DEC0=SWR_MIC (1, NOT 0!) */
        elish_wr32(txm, 0x0108u, 0x01u); /* ADC_MUX1_CFG0: SMIC1=ADC0 (WCD ADC1) */
        elish_wr32(txm, 0x010Cu, 0x01u); /* ADC_MUX1_CFG1: DEC1=SWR_MIC (1, NOT 0!) */
        elish_wr32(txm, 0x0110u, 0x00u); elish_wr32(txm, 0x0114u, 0x00u);
        elish_wr32(txm, 0x0118u, 0x00u); elish_wr32(txm, 0x011Cu, 0x00u);
        elish_wr32(txm, 0x0400u, 0x24u); elish_wr32(txm, 0x0404u, 0x10u); elish_wr32(txm, 0x0408u, 0x0Bu);
        elish_wr32(txm, 0x0418u, 0x01u); elish_wr32(txm, 0x041Cu, 0x3Cu); elish_wr32(txm, 0x0420u, 0x20u); elish_wr32(txm, 0x042Cu, 0x0Au);
        elish_wr32(txm, 0x0480u, 0x24u); elish_wr32(txm, 0x0484u, 0x10u); elish_wr32(txm, 0x0488u, 0x0Bu);
        elish_wr32(txm, 0x0498u, 0x01u); elish_wr32(txm, 0x049Cu, 0x3Cu); elish_wr32(txm, 0x04A0u, 0x20u);
        elish_log("mic: txmacro p0=0x%x p1=0x%x cfg0=0x%x sec2=0x%x top=0x%x swrctl=0x%x\n",
                  elish_rd32(txm, 0x0400u), elish_rd32(txm, 0x0480u),
                  elish_rd32(txm, 0x0404u), elish_rd32(txm, 0x0418u),
                  elish_rd32(txm, 0x0080u), elish_rd32(txm, 0x0088u));
        elish_unmap_io((void *)txm, MACRO_SIZE);
    }

    /* Open ADSP TX_CODEC_DMA (0xB021/0xB023/0xB025/0xB031) + MultiMedia2 (Session 2) */
    do {
        PHYSICAL_ADDRESS low = { 0 }, high, bound = { 0 };
        high.QuadPart = 0xFFFFFFFFLL;
        if (!g_cap_dma_va)   /* kept between recordings */
            g_cap_dma_va = (u8 *)MmAllocateContiguousMemorySpecifyCache(49152u, low, high, bound, MmNonCached);
        if (!g_cap_dma_va) break;
        RtlZeroMemory(g_cap_dma_va, 49152u);
        g_cap_dma_dsp_addr = (u64)MmGetPhysicalAddress(g_cap_dma_va).QuadPart | AUDIO_STREAM_BITS;

        #pragma pack(push, 1)
        struct { u16 pool, regions; u32 prop; u32 lo, hi, sz; } cmap = {
            3, 1, 0, (u32)g_cap_dma_dsp_addr, (u32)(g_cap_dma_dsp_addr >> 32), 49152u
        };
        struct { u32 mod, param; u16 sz, rsv; } hdr;
        struct { u32 ver, rate; u16 bits, fmt, ch, ch_mask; } cdc = { 1, RATE, 16, 0, 1, 1 };
        #pragma pack(pop)
        ELISH_APR_ANSWER cans;
        if (!apr_cmd("ASM CAP MAP", APR_SVC_ASM, 0, ASM_CMD_MAP, &cmap, sizeof(cmap), ASM_RSP_MAP, &cans)) break;
        g_cap_mapped = TRUE; g_cap_map_handle = cans.words[0];
        elish_log("mic: cap map=0x%x addr=0x%llx\n", g_cap_map_handle, g_cap_dma_dsp_addr);

        static const struct { u16 port; u16 ch; u16 mask; } cands[] = {
            { 0xB037u, 1u, 1u }, /* TX_CDC_DMA_TX_3 mono (Android verified) */
            { 0xB037u, 2u, 3u },
            { 0xB027u, 2u, 3u },
            { 0xB031u, 2u, 3u },
            { 0xB021u, 2u, 3u },
            { 0xB023u, 2u, 3u },
            { 0xB025u, 2u, 3u },
        };
        u8 pkt[64];
        for (u32 ci = 0; ci < (u32)(sizeof(cands) / sizeof(cands[0])); ci++) {
            u16 cap_port = cands[ci].port;
            u16 cap_ch = cands[ci].ch;
            cdc.ch = cap_ch;
            cdc.ch_mask = cands[ci].mask;
            RtlZeroMemory(pkt, sizeof(pkt));
            *(u16 *)pkt = cap_port;
            *(u16 *)(pkt + 2) = (u16)(sizeof(hdr) + sizeof(cdc));
            hdr.mod = AFE_MOD_I2S; hdr.param = AFE_PARAM_CDC_DMA; hdr.sz = sizeof(cdc); hdr.rsv = 0;
            RtlCopyMemory(pkt + 16, &hdr, sizeof(hdr));
            RtlCopyMemory(pkt + 16 + sizeof(hdr), &cdc, sizeof(cdc));
            ELISH_APR_ANSWER ans;
            if (!elish_adsp_apr(APR_SVC_AFE, 0, 0, AFE_CMD_SET_PARAM2, pkt, 16 + sizeof(hdr) + sizeof(cdc), 1000, &ans) ||
                !(ans.opcode == APR_BASIC_RSP && ans.words[0] == AFE_CMD_SET_PARAM2 && ans.words[1] == 0)) {
                elish_log("mic: probe port=0x%x ch=%u err=%u\n", cap_port, cap_ch, ans.words[1]);
                continue;
            }
            elish_log("mic: probe port=0x%x ch=%u ACCEPTED\n", cap_port, cap_ch);
            g_cap_port = cap_port;
            g_cap_ch = cap_ch;
            u16 st[2] = { cap_port, 0 };
            if (!apr_cmd("AFE CDC_DMA START", APR_SVC_AFE, 0, AFE_CMD_START, st, sizeof(st), 0, NULL)) continue;
            g_cap_afe_on = TRUE;

            #pragma pack(push, 1)
            struct { u16 flags, mode, ep1, ep2; u32 topo; u16 ch, bits; u32 rate; u8 chmap[8]; } copen = {
                0, 2, cap_port, 0xffff, 0x00010312u, cap_ch, 16, RATE, { 1, (u8)(cap_ch > 1 ? 2 : 0), 0, 0, 0, 0, 0, 0 }
            };
            struct { u32 mat, sess; u16 sid, copps; u16 copp[2]; } croute = { 1, 1, SESSION_CAP, 1, { 0, 0 } };
            struct { u32 flags, src, topo, enc; u16 bits, rsv; } crd = { 0, 0, 0x00010C68u, 0x00010DA5u, 16, 0 };
            #pragma pack(pop)
            u32 run[3] = { 0, 0, 0 };
            if (apr_cmd("ADM CAP OPEN", APR_SVC_ADM, cap_port, ADM_CMD_OPEN_V5, &copen, sizeof(copen), ADM_RSP_OPEN_V5, &cans) &&
                cans.words[0] == 0) {
                g_cap_copp_open = TRUE; g_cap_copp = cans.words[1] & 0xffffu;
                croute.copp[0] = (u16)g_cap_copp;
                if (apr_cmd("ASM CAP OPEN_RD", APR_SVC_ASM, STREAM_PORT_CAP, ASM_CMD_OPEN_RD_V3, &crd, sizeof(crd), 0, NULL)) {
                    g_cap_stream_open = TRUE;
                    struct {
                        u32 param_id, param_size, frames_per_buf, enc_cfg_blk_size;
                        u16 ch, bits; u32 rate; u16 is_sig, rsv; u8 chmap[8];
                    } enc = {
                        ASM_PARAM_ENC_CFG, 28u, 0u, 20u, cap_ch, 16u, RATE, 1u, 0u, { 1, (u8)(cap_ch > 1 ? 2 : 0), 0, 0, 0, 0, 0, 0 }
                    };
                    if (apr_cmd("ADM CAP ROUTE", APR_SVC_ADM, 0, ADM_CMD_ROUTE_V5, &croute, sizeof(croute), 0, NULL) &&
                        apr_cmd("ASM CAP ENC", APR_SVC_ASM, STREAM_PORT_CAP, ASM_CMD_ENCDEC_CFG, &enc, sizeof(enc), 0, NULL) &&
                        apr_cmd("ASM CAP RUN", APR_SVC_ASM, STREAM_PORT_CAP, ASM_CMD_RUN_V2, run, sizeof(run), 0, NULL)) {
                        {
                            volatile u8 *txa = (volatile u8 *)elish_map_io(TXMACRO_PHYS, MACRO_SIZE, FALSE);
                            if (txa) {
                                elish_log("mic: post_afe txm clk=%x/%x/%x f=%x a4=%x swr=%x m0=%x/%x m1=%x/%x p0=%x/%x/%x\n",
                                          elish_rd32(txa, 0x0000u), elish_rd32(txa, 0x0004u), elish_rd32(txa, 0x0008u),
                                          elish_rd32(txa, 0x0090u), elish_rd32(txa, 0x00A4u), elish_rd32(txa, 0x0088u),
                                          elish_rd32(txa, 0x0100u), elish_rd32(txa, 0x0104u),
                                          elish_rd32(txa, 0x0108u), elish_rd32(txa, 0x010Cu),
                                          elish_rd32(txa, 0x0400u), elish_rd32(txa, 0x0408u), elish_rd32(txa, 0x0418u));
                                elish_wr32(txa, 0x0000u, elish_rd32(txa, 0x0000u) | 1u);
                                elish_wr32(txa, 0x0004u, elish_rd32(txa, 0x0004u) | 1u);
                                elish_wr32(txa, 0x0008u, 1u);
                                elish_wr32(txa, 0x0088u, 0x00u);
                                elish_wr32(txa, 0x0090u, 0x01u);
                                elish_wr32(txa, 0x00A4u, 0x0Cu);
                                elish_wr32(txa, 0x00C0u, 0x0Eu); elish_wr32(txa, 0x00C4u, 0x0Eu);
                                elish_wr32(txa, 0x00C8u, 0x0Eu); elish_wr32(txa, 0x00CCu, 0x0Eu);
                                elish_wr32(txa, 0x0100u, 0x04u); elish_wr32(txa, 0x0104u, 0x01u);
                                elish_wr32(txa, 0x0108u, 0x01u); elish_wr32(txa, 0x010Cu, 0x01u);
                                elish_wr32(txa, 0x0400u, 0x24u); elish_wr32(txa, 0x0404u, 0x10u); elish_wr32(txa, 0x0408u, 0x0Bu);
                                elish_wr32(txa, 0x0418u, 0x01u); elish_wr32(txa, 0x041Cu, 0x3Cu); elish_wr32(txa, 0x0420u, 0x20u); elish_wr32(txa, 0x042Cu, 0x0Au);
                                elish_wr32(txa, 0x0480u, 0x24u); elish_wr32(txa, 0x0484u, 0x10u); elish_wr32(txa, 0x0488u, 0x0Bu);
                                elish_wr32(txa, 0x0498u, 0x01u); elish_wr32(txa, 0x049Cu, 0x3Cu); elish_wr32(txa, 0x04A0u, 0x20u);
                                elish_unmap_io((void *)txa, MACRO_SIZE);
                            }
                            volatile u8 *swa = (volatile u8 *)elish_map_io(SWR2_PHYS, SWR_SIZE, FALSE);
                            if (swa) {
                                elish_log("mic: post_afe swr2 csts=0x%x msts=0x%x slv=0x%x p2=0x%x p3=0x%x\n",
                                          elish_rd32(swa, 0x14u), elish_rd32(swa, 0x104Cu),
                                          elish_rd32(swa, 0x1090u), elish_rd32(swa, 0x1224u), elish_rd32(swa, 0x1324u));
                                elish_unmap_io((void *)swa, SWR_SIZE);
                            }
                        }
#if ELISH_MIC_LOG
                        u32 trd[5] = { (u32)g_cap_dma_dsp_addr, (u32)(g_cap_dma_dsp_addr >> 32), g_cap_map_handle, 3840u, 0u };
                        ELISH_APR_ANSWER rans;
                        BOOLEAN got = elish_adsp_apr(APR_SVC_ASM, STREAM_PORT_CAP, READ_TOKEN | 0u, ASM_CMD_READ_V2, trd, sizeof(trd), 250, &rans);
                        elish_log("mic: sync read(0x%x) sz=3840 got=%u op=0x%x w0=0x%x w1=0x%x\n",
                                  cap_port, got, got ? rans.opcode : 0, got ? rans.words[0] : 0, got ? rans.words[1] : 0);
                        if (got && rans.opcode == ASM_EVT_RD_DONE_V2) {
                            g_mic_ready = TRUE;
                            break;
                        }
#else
                        g_mic_ready = TRUE;
                        break;
#endif
                    }
                }
            }
            if (g_cap_stream_open) { apr_cmd("ASM CAP CLOSE", APR_SVC_ASM, STREAM_PORT_CAP, ASM_CMD_CLOSE, NULL, 0, 0, NULL); g_cap_stream_open = FALSE; }
            if (g_cap_copp_open)   { apr_cmd("ADM CAP CLOSE", APR_SVC_ADM, (u16)g_cap_copp, ADM_CMD_CLOSE_V5, NULL, 0, 0, NULL); g_cap_copp_open = FALSE; }
            if (g_cap_afe_on)      { apr_cmd("AFE CAP STOP", APR_SVC_AFE, 0, AFE_CMD_STOP, st, sizeof(st), 0, NULL); g_cap_afe_on = FALSE; }
        }
        if (g_mic_ready) elish_log("mic: WCD9380 + port 0x%x capture READY\n", g_cap_port);
    } while (0);
    if (!g_mic_ready) elish_log("mic: capture path not ready (speakers unaffected)\n");

    UNREFERENCED_PARAMETER(devote);
}

/* pipa: undo everything elish_mic_stage1_probe() switched on. */
static void mic_devote(u32 id, u32 *h)
{
    if (*h) { struct { u32 id, h; } d = { id, *h }; elish_adsp_apr(APR_SVC_AFE, 0, 0, AFE_CMD_HW_DEVOTE, &d, sizeof(d), 400, NULL); *h = 0; }
}

static void mic_power_down(void)
{
    BOOLEAN had = g_mic_h_macro || g_mic_h_dcodec || g_mic_h_avt || g_cap_mapped;
    g_mic_ready = FALSE;
    if (g_cap_stream_open) { apr_cmd("ASM CAP CLOSE", APR_SVC_ASM, STREAM_PORT_CAP, ASM_CMD_CLOSE, NULL, 0, 0, NULL); g_cap_stream_open = FALSE; }
    if (g_cap_copp_open)   { apr_cmd("ADM CAP CLOSE", APR_SVC_ADM, (u16)g_cap_copp, ADM_CMD_CLOSE_V5, NULL, 0, 0, NULL); g_cap_copp_open = FALSE; }
    if (g_cap_afe_on)      { u16 st[2] = { g_cap_port, 0 }; apr_cmd("AFE CAP STOP", APR_SVC_AFE, 0, AFE_CMD_STOP, st, sizeof(st), 0, NULL); g_cap_afe_on = FALSE; }
    if (g_cap_mapped)      { u32 h = g_cap_map_handle; apr_cmd("ASM CAP UNMAP", APR_SVC_ASM, 0, ASM_CMD_UNMAP, &h, sizeof(h), 0, NULL); g_cap_mapped = FALSE; }
    if (!had) return;
    /* codec into reset first: it stops driving the SoundWire data line and drops its mic bias */
    volatile u8 *tlmm_s = (volatile u8 *)elish_map_io(TLMM_SOUTH_PHYS, TLMM_SIZE, FALSE);
    if (tlmm_s) { elish_wr32(tlmm_s, GPIO_IO(WCD_RST_PIN), 0u); elish_unmap_io((void *)tlmm_s, TLMM_SIZE); }
    static const u32 clks[9] = { 0x308u, 0x307u, 0x306u, AFE_CLK_VA_CORE_2X_MCLK, AFE_CLK_VA_CORE_MCLK,
                                 AFE_CLK_RX_CORE_NPL, AFE_CLK_RX_CORE_MCLK, AFE_CLK_TX_CORE_NPL, AFE_CLK_TX_CORE_MCLK };
    u32 off = 0;
    for (u32 i = 0; i < 9; i++) off += afe_set_lpass_clk(clks[i], 19200000u, 0) ? 1u : 0u;
    mic_devote(AFE_HW_DCODEC_BLOCK, &g_mic_h_dcodec);
    mic_devote(2u, &g_mic_h_avt);
    mic_devote(AFE_HW_MACRO_BLOCK, &g_mic_h_macro);
    elish_log("mic: powered down (%u/9 clocks off)\n", off);
}

/* pipa (12 Dec) bisect switches: an (empty) file of this name in System32\drivers\pipa-audio */
BOOLEAN elish_flag(const char *name)
{
    u32 sz = 0;
    u8 *b = elish_load_fw(name, &sz);
    if (b) { elish_free_fw(b); elish_log("sound: flag %s set\n", name); return TRUE; }
    return FALSE;
}

BOOLEAN elish_sound_open(void)
{
    if (!g_play_lock_init) {
        KeInitializeMutex(&g_play_lock, 0);
        g_play_lock_init = TRUE;
    }
    if (!g_cap_lock_init) {
        KeInitializeMutex(&g_cap_lock, 0);
        g_cap_lock_init = TRUE;
    }
    if (g_hw_open) return TRUE;
    if (elish_flag("flag_noaudio")) { elish_log("sound: flag_noaudio - ADSP not started\n"); return FALSE; }
    elish_log("sound: opening ADSP + TERTIARY TDM + 4x AW88261 (pipa)\n");
    BOOLEAN stream_ready = FALSE;
    static const u32 retry_wait_ms[4] = { 0u, 3000u, 5000u, 8000u };
    for (u32 attempt = 0; attempt < 4; attempt++) {
        if (InterlockedCompareExchange(&g_init_stop, 0, 0)) return FALSE;
        if (attempt > 0) {
            elish_log("sound: full ADSP cold-start retry %u/3 (wait %ums)...\n", attempt, retry_wait_ms[attempt]);
            elish_sound_close_hw();
            elish_sleep_ms(retry_wait_ms[attempt]);
            if (InterlockedCompareExchange(&g_init_stop, 0, 0)) return FALSE;
        }
        if (!elish_adsp_start()) continue;
        if (elish_flag("flag_adsponly")) { elish_log("sound: flag_adsponly - ADSP up, no TDM port / amps\n"); return TRUE; }
        elish_sleep_ms(350);
        elish_adsp_set_events(asm_events);
        if (!smmu_setup_audio_bypass() || !pins_enable()) {
            elish_sound_close_hw();
            return FALSE;
        }
        if (!afe_start()) continue;
        if (stream_open_hw()) {
            stream_ready = TRUE;
            break;
        }
    }
    if (!stream_ready) {
        elish_sound_close_hw();
        return FALSE;
    }
    if (!elish_speaker_prepare()) {
        elish_sound_close_hw();
        return FALSE;
    }
    g_hw_open = TRUE;
    elish_log("sound: hardware ready for WaveRT playback + capture\n");
    return TRUE;
}

void elish_adsp_watch_tick(u32 seconds);
static BOOLEAN g_watch_started;
static volatile LONG64 g_mic_stopped_at;   /* 0 = in use or already off */
static void mic_idle_check(void)
{
    LARGE_INTEGER t;
    LONG64 s = InterlockedCompareExchange64(&g_mic_stopped_at, 0, 0);
    KeQuerySystemTime(&t);
    if (!s || t.QuadPart - s < (LONG64)MIC_IDLE_MS * 10000) return;
    KeWaitForSingleObject(&g_cap_lock, Executive, KernelMode, FALSE, NULL);
    if (!g_cap_thread) mic_power_down();
    InterlockedExchange64(&g_mic_stopped_at, 0);
    KeReleaseMutex(&g_cap_lock, FALSE);
}

static VOID sound_watch_thread_fn(PVOID ctx)
{
    UNREFERENCED_PARAMETER(ctx);
    LARGE_INTEGER t0, t;
    KeQuerySystemTime(&t0);
    while (!InterlockedCompareExchange(&g_init_stop, 0, 0)) {
        KeQuerySystemTime(&t);
        elish_adsp_watch_tick((u32)((t.QuadPart - t0.QuadPart) / 10000000ll) + 6u);
        mic_idle_check();
        pipa_dp_tick();
        /* pipa: playback and capture service GLINK themselves every 2 ms. With neither running, 20 ms
         * polling only keeps the CPUs from sleeping. */
        elish_sleep_ms(g_play_thread || g_cap_thread ? 20 : 500);
    }
    g_watch_started = FALSE;   /* the next start of the device makes a new one */
    PsTerminateSystemThread(STATUS_SUCCESS);
}

static VOID sound_init_thread_fn(PVOID ctx)
{
    UNREFERENCED_PARAMETER(ctx);
    /* Let SLPI / qcpep / qcsmmu finish early-boot init before first ADSP load */
    for (u32 i = 0; i < 30; i++) {
        if (InterlockedCompareExchange(&g_init_stop, 0, 0)) {
            if (g_init_event_init) KeSetEvent(&g_init_done_event, 0, FALSE);
            PsTerminateSystemThread(STATUS_SUCCESS);
            return;
        }
        elish_sleep_ms(200);
    }
    BOOLEAN ok = elish_sound_open();
    if (!ok) elish_log("sound: async background init failed\n");
    if (ok && !g_watch_started) {   /* pipa: keep GLINK serviced + catch ADSP crashes */
        HANDLE wh;
        if (NT_SUCCESS(IoCreateSystemThread(g_elish_driver, &wh, THREAD_ALL_ACCESS, NULL, NULL, NULL, sound_watch_thread_fn, NULL))) {
            ZwClose(wh);
            g_watch_started = TRUE;
        }
    }
    if (g_init_event_init) KeSetEvent(&g_init_done_event, 0, FALSE);
    PsTerminateSystemThread(STATUS_SUCCESS);
}

BOOLEAN elish_sound_open_async(void)
{
    if (!g_play_lock_init) {
        KeInitializeMutex(&g_play_lock, 0);
        g_play_lock_init = TRUE;
    }
    if (!g_cap_lock_init) {
        KeInitializeMutex(&g_cap_lock, 0);
        g_cap_lock_init = TRUE;
    }
    if (!g_init_event_init) {
        KeInitializeEvent(&g_init_done_event, NotificationEvent, FALSE);
        g_init_event_init = TRUE;
    }
    if (g_hw_open) {
        KeSetEvent(&g_init_done_event, 0, FALSE);
        return TRUE;
    }
    if (g_init_thread) return TRUE;
    InterlockedExchange(&g_init_stop, 0);
    KeClearEvent(&g_init_done_event);
    HANDLE th = NULL;
    NTSTATUS st = IoCreateSystemThread(g_elish_driver, &th, THREAD_ALL_ACCESS, NULL, NULL, NULL, sound_init_thread_fn, NULL);
    if (!NT_SUCCESS(st)) {
        elish_log("sound: async thread create failed st=0x%x, fallback sync\n", (u32)st);
        return elish_sound_open();
    }
    ObReferenceObjectByHandle(th, THREAD_ALL_ACCESS, *PsThreadType, KernelMode, (PVOID *)&g_init_thread, NULL);
    ZwClose(th);
    elish_log("sound: background async init started\n");
    return TRUE;
}

static BOOLEAN elish_sound_wait_ready(void)
{
    if (g_hw_open) return TRUE;
    if (g_init_event_init && g_init_thread) {
        LARGE_INTEGER to;
        to.QuadPart = -250000000LL; /* 25s max */
        KeWaitForSingleObject(&g_init_done_event, Executive, KernelMode, FALSE, &to);
    }
    return g_hw_open;
}

BOOLEAN pipa_sound_ready(void) { if (!elish_sound_wait_ready()) return FALSE; smmu_setup_audio_bypass(); return TRUE; }

/* pipa (1 Jan): test switches. File System32\drivers\pipa-audio\tune, text "key=number" separated by blanks or new
 * lines; number decimal or 0x hex. Without the file: dflt. */
u32 pipa_tune(const char *key, u32 dflt)
{
    u32 sz = 0, r = dflt, kl = 0;
    static LONG none;                       /* no such file (the normal case): do not look again until the next start */
    u8 *b = none ? NULL : elish_load_fw("tune", &sz);
    if (!b) { none = 1; return dflt; }
    while (key[kl]) kl++;
    for (u32 i = 0; i + kl + 1 < sz; i++) {
        u32 k = 0;
        if (i && b[i - 1] > ' ') continue;
        while (k < kl && b[i + k] == (u8)key[k]) k++;
        if (k != kl || b[i + k] != '=') continue;
        u32 o = i + kl + 1, v = 0, base = 10;
        if (o + 1 < sz && b[o] == '0' && b[o + 1] == 'x') { base = 16; o += 2; }
        for (; o < sz; o++) {
            u32 c = b[o], d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : 99;
            if (d >= base) break;
            v = v * base + d;
        }
        r = v;
        elish_log("tune: %s=0x%x\n", key, r);
        break;
    }
    elish_free_fw(b);
    return r;
}
static u32 g_gain_l = 990, g_gain_r = 495, g_swap;

static void fill_period_from_cyclic(u32 p, u32 *read_off)
{
    static s16 tmp[PERIOD_BYTES / 2];   /* one playback thread */
    u8 *dst = g_dma_va + 4096 * p;
    if (!g_cyclic_buf || !g_cyclic_size) {
        RtlZeroMemory(dst, g_ch4 ? PERIOD_BYTES * 2 : PERIOD_BYTES);
    } else {
        u32 off = *read_off;
        u32 first = g_cyclic_size - off;
        if (first >= PERIOD_BYTES) {
            RtlCopyMemory(tmp, g_cyclic_buf + off, PERIOD_BYTES);
            off += PERIOD_BYTES;
            if (off >= g_cyclic_size) off = 0;
        } else {
            RtlCopyMemory(tmp, g_cyclic_buf + off, first);
            RtlCopyMemory((u8 *)tmp + first, g_cyclic_buf, PERIOD_BYTES - first);
            off = PERIOD_BYTES - first;
        }
        /* pipa (1 Jan): the right channel (TDM slot 1) reaches its two amps with twice the level and overflows above half
         * scale: heard by ear, crackle from 51 % of full scale and not at 47.5 %, and right at 40 % as loud as left at
         * 80 %. Where the factor comes from is not known. So: right at half level, which also makes both sides equal. */
        for (u32 i = 0; i + 1 < PERIOD_BYTES / 2; i += 2) {
            s32 l = ((s32)tmp[i] * (s32)g_gain_l) / 1000, r = ((s32)tmp[i + 1] * (s32)g_gain_r) / 1000;
            tmp[i] = (s16)(g_swap ? r : l); tmp[i + 1] = (s16)(g_swap ? l : r);
        }
        if (g_ch4) {
            s16 *d = (s16 *)dst;
            for (u32 i = 0; i + 1 < PERIOD_BYTES / 2; i += 2) { d[i * 2] = d[i * 2 + 2] = tmp[i]; d[i * 2 + 1] = d[i * 2 + 3] = tmp[i + 1]; }
        } else RtlCopyMemory(dst, tmp, PERIOD_BYTES);
        *read_off = off;
        InterlockedExchangeAdd64(&g_play_pos, (LONG64)PERIOD_BYTES);
    }
    elish_dsb();
    u32 wr[8] = { (u32)(g_dma_dsp_addr + 4096 * p), (u32)((g_dma_dsp_addr + 4096 * p) >> 32),
                  g_map_handle, g_ch4 ? PERIOD_BYTES * 2 : PERIOD_BYTES, p, 0, 0, 0 };
    elish_adsp_apr(APR_SVC_ASM, STREAM_PORT, WRITE_TOKEN | p, ASM_CMD_WRITE_V2, wr, sizeof(wr), 0, NULL);
}

static void PlaybackThread(PVOID ctx)
{
    UNREFERENCED_PARAMETER(ctx);
    KeSetPriorityThread(KeGetCurrentThread(), LOW_REALTIME_PRIORITY);
#if ELISH_MIC_LOG
    elish_log("sound: playback thread started\n");
#endif

    g_gain_l = pipa_tune("gl", 990); g_gain_r = pipa_tune("gr", 495); g_swap = pipa_tune("swap", 0);
    if (g_gain_l > 1000) g_gain_l = 1000;
    if (g_gain_r > 1000) g_gain_r = 1000;
    if (!elish_speaker_start()) {
        elish_log("sound: elish_speaker_start failed\n");
        PsTerminateSystemThread(STATUS_UNSUCCESSFUL);
        return;
    }
    elish_speaker_volume((u32)InterlockedCompareExchange(&g_vol_atten, 0, 0), 2);
    InterlockedExchange(&g_vol_dirty, 0);

    InterlockedExchange(&g_returned_mask, 0);
    InterlockedExchange(&g_written_done, 0);
    u32 read_off = 0;
    u32 in_flight = 0;

    for (u32 p = 0; p < PERIODS; p++) {
        fill_period_from_cyclic(p, &read_off);
        in_flight++;
    }

    u32 health_ticks = 0;
    while (!InterlockedCompareExchange(&g_play_stop, 0, 0)) {
        elish_adsp_pump();
        LONG back = InterlockedExchange(&g_returned_mask, 0);
        if (back) {
            for (u32 p = 0; p < PERIODS; p++) {
                if (!(back & (1 << p))) continue;
                in_flight--;
                if (!InterlockedCompareExchange(&g_play_stop, 0, 0)) {
                    fill_period_from_cyclic(p, &read_off);
                    in_flight++;
                }
            }
        }
        if (InterlockedExchange(&g_vol_dirty, 0)) {
            elish_speaker_volume((u32)InterlockedCompareExchange(&g_vol_atten, 0, 0), 1);
        }
        if (++health_ticks >= 500) {
            health_ticks = 0;
            if (!elish_speaker_healthy()) break;
        }
        elish_sleep_ms(2);
    }

    /* Drain remaining in-flight periods briefly (up to 100 ms) */
    for (u32 w = 0; w < 50 && in_flight > 0; w++) {
        elish_adsp_pump();
        LONG back = InterlockedExchange(&g_returned_mask, 0);
        for (u32 p = 0; p < PERIODS; p++) if (back & (1 << p)) in_flight--;
        elish_sleep_ms(2);
    }

    elish_speaker_stop();
    PsTerminateSystemThread(STATUS_SUCCESS);
}

BOOLEAN elish_sound_start_playback(u8 *cyclic_buf, u32 cyclic_size)
{
    if (!elish_sound_wait_ready()) return FALSE;
    smmu_setup_audio_bypass();
    KeWaitForSingleObject(&g_play_lock, Executive, KernelMode, FALSE, NULL);
    if (g_play_thread) {
        KeReleaseMutex(&g_play_lock, FALSE);
        return TRUE;
    }
    g_cyclic_buf = cyclic_buf;
    g_cyclic_size = cyclic_size;
    InterlockedExchange64(&g_play_pos, 0);
    InterlockedExchange(&g_play_stop, 0);
    HANDLE th = NULL;
    NTSTATUS st = IoCreateSystemThread(g_elish_driver, &th, THREAD_ALL_ACCESS, NULL, NULL, NULL, PlaybackThread, NULL);
    if (NT_SUCCESS(st)) {
        ObReferenceObjectByHandle(th, THREAD_ALL_ACCESS, *PsThreadType, KernelMode, (PVOID *)&g_play_thread, NULL);
        ZwClose(th);
    }
    KeReleaseMutex(&g_play_lock, FALSE);
    return NT_SUCCESS(st);
}

void elish_sound_stop_playback(void)
{
    if (!g_play_lock_init) return;
    KeWaitForSingleObject(&g_play_lock, Executive, KernelMode, FALSE, NULL);
    if (g_play_thread) {
        InterlockedExchange(&g_play_stop, 1);
        KeWaitForSingleObject(g_play_thread, Executive, KernelMode, FALSE, NULL);
        ObDereferenceObject(g_play_thread);
        g_play_thread = NULL;
    }
    g_cyclic_buf = NULL;
    g_cyclic_size = 0;
    KeReleaseMutex(&g_play_lock, FALSE);
}

u64 elish_sound_get_position(void)
{
    u64 pos = (u64)InterlockedCompareExchange64(&g_play_pos, 0, 0);
    u32 sz = g_cyclic_size;
    return sz ? (pos % sz) : 0;
}

static void queue_cap_read(u32 p)
{
    u32 rd_bytes = (g_cap_ch == 1u) ? 4096u : 8192u;
    u64 addr = g_cap_dma_dsp_addr + 8192u * p;
    u32 rd[5] = { (u32)addr, (u32)(addr >> 32), g_cap_map_handle, rd_bytes, p };
    elish_adsp_apr(APR_SVC_ASM, STREAM_PORT_CAP, READ_TOKEN | p, ASM_CMD_READ_V2, rd, sizeof(rd), 0, NULL);
}

static void CaptureThread(PVOID ctx)
{
    UNREFERENCED_PARAMETER(ctx);
    KeSetPriorityThread(KeGetCurrentThread(), LOW_REALTIME_PRIORITY);
#if ELISH_MIC_LOG
    elish_log("mic: capture thread started (port=0x%x ch=%u)\n", g_cap_port, g_cap_ch);
#endif
    InterlockedExchange(&g_cap_returned_mask, 0);
    u32 write_off = 0;
    u32 rd_bytes = (g_cap_ch == 1u) ? 4096u : 8192u;

    for (u32 p = 1; p <= 2; p++) queue_cap_read(p);
    u32 peak_logs = 0;

    while (!InterlockedCompareExchange(&g_cap_stop, 0, 0)) {
        elish_adsp_pump();
        LONG back = InterlockedExchange(&g_cap_returned_mask, 0);
        if (back) {
            for (u32 p = 0; p < PERIODS; p++) {
                if (!(back & (1 << p))) continue;
                const u8 *src_buf = g_cap_dma_va + 8192u * p;
#if ELISH_MIC_LOG
                if (peak_logs < 3 || (peak_logs % 25u == 0u && peak_logs < 200u)) {
                    const s16 *sp = (const s16 *)src_buf;
                    s32 pk = 0;
                    for (u32 i = 0; i < rd_bytes / 2u; i++) {
                        s32 a = sp[i] < 0 ? -sp[i] : sp[i];
                        if (a > pk) pk = a;
                    }
                    elish_log("mic: cap[%u] op=0x%x w0=0x%x w1=0x%x peak=%d\n",
                              peak_logs, g_rd_evt_op, g_rd_evt_w0, g_rd_evt_w1, pk);
                    if (peak_logs == 50u) {
                        volatile u8 *txc = (volatile u8 *)elish_map_io(TXMACRO_PHYS, MACRO_SIZE, FALSE);
                        volatile u8 *swc = (volatile u8 *)elish_map_io(SWR2_PHYS, SWR_SIZE, FALSE);
                        if (txc && swc) {
                            u8 lcid = 1u;
                            u32 w_bias = swr_rd_byte(swc, 0x3001u, &lcid);
                            u32 w_ch1  = swr_rd_byte(swc, 0x300Eu, &lcid);
                            u32 w_ch4  = swr_rd_byte(swc, 0x3011u, &lcid);
                            u32 w_mb1  = swr_rd_byte(swc, 0x3022u, &lcid);
                            u32 w_slp  = swr_rd_byte(swc, 0x3103u, &lcid);
                            u32 w_ldo  = swr_rd_byte(swc, 0x3128u, &lcid);
                            u32 w_dp1  = swr_rd_byte(swc, 0x0120u, &lcid);
                            u32 w_dp2  = swr_rd_byte(swc, 0x0220u, &lcid);
                            elish_log("mic: live50 txm m0=%x/%x p0=%x/%x/%x | swr2 csts=%x slv=%x p2=%x p3=%x | wcd b=%02x c1=%02x c4=%02x mb=%02x slp=%02x ldo=%02x dp=%02x/%02x\n",
                                      elish_rd32(txc, 0x0100u), elish_rd32(txc, 0x0104u),
                                      elish_rd32(txc, 0x0400u), elish_rd32(txc, 0x0408u), elish_rd32(txc, 0x0418u),
                                      elish_rd32(swc, 0x14u), elish_rd32(swc, 0x1090u),
                                      elish_rd32(swc, 0x1224u), elish_rd32(swc, 0x1324u),
                                      w_bias, w_ch1, w_ch4, w_mb1, w_slp, w_ldo, w_dp1, w_dp2);
                        }
                        if (txc) elish_unmap_io((void *)txc, MACRO_SIZE);
                        if (swc) elish_unmap_io((void *)swc, SWR_SIZE);
                    }
                }
#endif
                peak_logs++;
                if (g_cap_cyclic_buf && g_cap_cyclic_size) {
                    u32 off = write_off;
                    if (g_cap_ch == 1u) {
                        const s16 *sp = (const s16 *)src_buf;
                        u32 frames = rd_bytes / 2u;
                        for (u32 i = 0; i < frames; i++) {
                            s16 sample = sp[i];
                            s16 *dst = (s16 *)(g_cap_cyclic_buf + off);
                            dst[0] = sample;
                            dst[1] = sample;
                            off += 4u;
                            if (off >= g_cap_cyclic_size) off = 0;
                        }
                        write_off = off;
                        InterlockedExchangeAdd64(&g_cap_pos, (LONG64)(frames * 4u));
                    } else {
                        u32 first = g_cap_cyclic_size - off;
                        if (first >= 8192u) {
                            RtlCopyMemory(g_cap_cyclic_buf + off, src_buf, 8192u);
                            off += 8192u;
                            if (off >= g_cap_cyclic_size) off = 0;
                        } else {
                            RtlCopyMemory(g_cap_cyclic_buf + off, src_buf, first);
                            RtlCopyMemory(g_cap_cyclic_buf, src_buf + first, 8192u - first);
                            off = 8192u - first;
                        }
                        write_off = off;
                        InterlockedExchangeAdd64(&g_cap_pos, (LONG64)8192u);
                    }
                }
                if (!InterlockedCompareExchange(&g_cap_stop, 0, 0)) queue_cap_read(p);
            }
        }
        elish_sleep_ms(2);
    }
    PsTerminateSystemThread(STATUS_SUCCESS);
}

BOOLEAN elish_sound_start_capture(u8 *cyclic_buf, u32 cyclic_size)
{
    if (!elish_sound_wait_ready()) return FALSE;
    if (!elish_flag("flag_mic")) { elish_log("mic: flag_mic missing, microphone off\n"); return FALSE; }
    smmu_setup_audio_bypass();
    KeWaitForSingleObject(&g_cap_lock, Executive, KernelMode, FALSE, NULL);
    if (g_cap_thread) {
        KeReleaseMutex(&g_cap_lock, FALSE);
        return TRUE;
    }
    InterlockedExchange64(&g_mic_stopped_at, 0);
    if (!g_mic_ready) {
        elish_mic_stage1_probe();
        if (!g_mic_ready) { mic_power_down(); KeReleaseMutex(&g_cap_lock, FALSE); return FALSE; }
    }
    g_cap_cyclic_buf = cyclic_buf;
    g_cap_cyclic_size = cyclic_size;
    InterlockedExchange64(&g_cap_pos, 0);
    InterlockedExchange(&g_cap_stop, 0);
    HANDLE th = NULL;
    NTSTATUS st = IoCreateSystemThread(g_elish_driver, &th, THREAD_ALL_ACCESS, NULL, NULL, NULL, CaptureThread, NULL);
    if (NT_SUCCESS(st)) {
        ObReferenceObjectByHandle(th, THREAD_ALL_ACCESS, *PsThreadType, KernelMode, (PVOID *)&g_cap_thread, NULL);
        ZwClose(th);
    }
    KeReleaseMutex(&g_cap_lock, FALSE);
    return NT_SUCCESS(st);
}

void elish_sound_stop_capture(void)
{
    if (!g_cap_lock_init) return;
    KeWaitForSingleObject(&g_cap_lock, Executive, KernelMode, FALSE, NULL);
    if (g_cap_thread) {
        InterlockedExchange(&g_cap_stop, 1);
        KeWaitForSingleObject(g_cap_thread, Executive, KernelMode, FALSE, NULL);
        ObDereferenceObject(g_cap_thread);
        g_cap_thread = NULL;
        LARGE_INTEGER now; KeQuerySystemTime(&now);
        InterlockedExchange64(&g_mic_stopped_at, now.QuadPart);   /* watch thread powers it down */
    }
    g_cap_cyclic_buf = NULL;
    g_cap_cyclic_size = 0;
    KeReleaseMutex(&g_cap_lock, FALSE);
}

u64 elish_sound_get_capture_position(void)
{
    u64 pos = (u64)InterlockedCompareExchange64(&g_cap_pos, 0, 0);
    u32 sz = g_cap_cyclic_size;
    return sz ? (pos % sz) : 0;
}

void elish_sound_set_volume(s32 db_16_16, BOOLEAN muted)
{
    /* Windows volume is in 1/65536 dB (-96*65536 .. 0). CS35L41 attenuation is in 1/8 dB (0 .. 816). */
    u32 atten;
    if (muted || db_16_16 <= -96 * 65536) {
        atten = 816; /* -102 dB mute */
    } else if (db_16_16 >= 0) {
        atten = 0;   /* pipa: full level (13 Dec build) */
    } else {
        u32 neg_db_eighths = (u32)((-(s64)db_16_16) >> 13); /* divide by 8192 = 65536/8 */
        atten = neg_db_eighths;
        if (atten > 816) atten = 816;
    }
    InterlockedExchange(&g_vol_atten, (LONG)atten);
    InterlockedExchange(&g_vol_dirty, 1);
    elish_log("sound: volume %d.%02u dB%s -> attenuation %u/8 dB\n", (int)(db_16_16 / 65536),
              (u32)(((db_16_16 < 0 ? -(s64)db_16_16 : db_16_16) % 65536) * 100 / 65536), muted ? " (muted)" : "", atten);
}

void elish_sound_close(void)
{
    pipa_dp_close();
    InterlockedExchange(&g_init_stop, 1);
    if (g_init_thread && PsGetCurrentThread() != (PVOID)g_init_thread) {
        KeWaitForSingleObject(g_init_thread, Executive, KernelMode, FALSE, NULL);
        ObDereferenceObject(g_init_thread);
        g_init_thread = NULL;
    }
    elish_sound_close_hw();
}

static void elish_sound_close_hw(void)
{
    elish_sound_stop_capture();
    elish_sound_stop_playback();
    elish_speaker_shutdown();
    BOOLEAN adsp_ok = TRUE;
    if (g_stream_open) { if (!apr_cmd("ASM CLOSE", APR_SVC_ASM, STREAM_PORT, ASM_CMD_CLOSE, NULL, 0, 0, NULL)) adsp_ok = FALSE; g_stream_open = FALSE; }
    if (g_copp_open)   { if (adsp_ok && !apr_cmd("ADM CLOSE", APR_SVC_ADM, (u16)g_copp, ADM_CMD_CLOSE_V5, NULL, 0, 0, NULL)) adsp_ok = FALSE; g_copp_open = FALSE; }
    if (g_mapped)      { u32 h = g_map_handle; if (adsp_ok && !apr_cmd("ASM UNMAP", APR_SVC_ASM, 0, ASM_CMD_UNMAP, &h, sizeof(h), 0, NULL)) adsp_ok = FALSE; g_mapped = FALSE; }
    if (g_afe_on)      { u16 st[2] = { AFE_PORT_TERT_TDM_RX, 0 }; if (adsp_ok && !apr_cmd("AFE STOP", APR_SVC_AFE, 0, AFE_CMD_STOP, st, sizeof(st), 0, NULL)) adsp_ok = FALSE; g_afe_on = FALSE; }
    if (adsp_ok) mic_power_down();
    g_mic_h_dcodec = 0; g_mic_h_macro = 0; g_mic_h_avt = 0;
    pins_disable();
    if (g_cap_stream_open) { if (adsp_ok) apr_cmd("ASM CAP CLOSE", APR_SVC_ASM, STREAM_PORT_CAP, ASM_CMD_CLOSE, NULL, 0, 0, NULL); g_cap_stream_open = FALSE; }
    if (g_cap_copp_open)   { if (adsp_ok) apr_cmd("ADM CAP CLOSE", APR_SVC_ADM, (u16)g_cap_copp, ADM_CMD_CLOSE_V5, NULL, 0, 0, NULL); g_cap_copp_open = FALSE; }
    if (g_cap_mapped)      { u32 h = g_cap_map_handle; if (adsp_ok) apr_cmd("ASM CAP UNMAP", APR_SVC_ASM, 0, ASM_CMD_UNMAP, &h, sizeof(h), 0, NULL); g_cap_mapped = FALSE; }
    if (g_cap_afe_on)      { u16 st[2] = { g_cap_port, 0 }; if (adsp_ok) apr_cmd("AFE CAP STOP", APR_SVC_AFE, 0, AFE_CMD_STOP, st, sizeof(st), 0, NULL); g_cap_afe_on = FALSE; }
    g_mic_ready = FALSE;
    if (g_cap_dma_va) { MmFreeContiguousMemorySpecifyCache(g_cap_dma_va, 49152u, MmNonCached); g_cap_dma_va = NULL; }
    if (g_dma_va) { MmFreeContiguousMemorySpecifyCache(g_dma_va, BUFFER_BYTES, MmNonCached); g_dma_va = NULL; }
    elish_adsp_stop();
    g_hw_open = FALSE;
}
