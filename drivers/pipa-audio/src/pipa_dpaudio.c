/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* pipa: sound over DisplayPort / HDMI (USB-C). A second ADSP stream: ASM session 3 -> ADM -> AFE port DISPLAY_PORT_RX.
 * Port id and set-up as Linux sound/soc/qcom/qdsp6/q6afe.c. The display controller clocks this port, so it may only
 * run while the GPU driver has a picture on the TV with its audio part switched on.
 *
 * The GPU driver (Adreno650 1.0.0.127+) tells us through \Callback\PipaDpAudio, always at PASSIVE_LEVEL:
 *   0x50440001 TV audio is on (48 kHz, 2 channels, 16 bit)
 *   0x50440000 about to be switched off; the port is stopped before our callback returns (or after 400 ms)
 * We send 0x50440010 to ask for the present state (the GPU driver may have started first).
 * With no TV the stream keeps its pace by the clock, so an app never hangs on it. */
#include "elish_hw.h"

#define DPA_ON      0x50440001u
#define DPA_OFF     0x50440000u
#define DPA_QUERY   0x50440010u
#define UNPLUG_MS   2500u       /* the picture goes away for a moment at every mode change: do not report that as unplugged */

#define APR_SVC_AFE 4u
#define APR_SVC_ASM 7u
#define APR_SVC_ADM 8u
#define APR_BASIC_RSP 0x000110E8u
#define PORT_DP_RX  0x6020u
#define SESSION_DP  3u
#define STREAM_DP   ((SESSION_DP << 8) | 1u)
#define TOKEN_DP    0x20000000u
#define PERIODS     6u
#define PERIOD_B    1920u       /* 10 ms, 48 kHz, 2 x 16 bit */
#define DMA_B       (PERIODS * 4096u)

extern PDRIVER_OBJECT g_elish_driver;
void pipa_dp_jack_changed(void);            /* elish_wavert.cpp: tells Windows */
BOOLEAN pipa_sound_ready(void);             /* elish_sound.c */

static PCALLBACK_OBJECT g_cb; static PVOID g_cb_reg;
static volatile LONG g_link, g_jack;        /* picture with audio on the TV; what Windows is told */
static volatile LONG64 g_link_off_at;
static KEVENT g_port_down;                  /* set while the AFE port is not running */
static KMUTEX g_lock; static BOOLEAN g_inited;
static PETHREAD g_thread; static volatile LONG g_stop;
static u8 *g_src; static u32 g_src_size; static volatile LONG64 g_pos;
static u8 *g_dma; static u64 g_dma_dsp; static u32 g_map, g_copp;
static BOOLEAN g_mapped, g_afe, g_copp_open, g_asm_open;
static volatile LONG g_back, g_done, g_refused;

static BOOLEAN cmd(const char *what, u8 svc, u16 port, u32 op, const void *p, u32 len, u32 want, ELISH_APR_ANSWER *out)
{
    ELISH_APR_ANSWER a;
    if (!out) out = &a;
    if (!elish_adsp_apr(svc, port, 0, op, p, len, 1000, out)) { elish_log("tv: %s no answer\n", what); return FALSE; }
    if (out->opcode == APR_BASIC_RSP && out->words[0] == op) {
        if (out->words[1]) elish_log("tv: %s refused, error %u\n", what, out->words[1]);
        return out->words[1] == 0 && want == 0;
    }
    return want != 0 && out->opcode == want;
}

/* from asm_events(): TRUE if it was one of ours */
BOOLEAN pipa_dp_event(u32 op, u32 tok, const u32 *pay)
{
    if ((tok & 0xF0000000u) != TOKEN_DP || (op != 0x00010D99u && op != APR_BASIC_RSP)) return FALSE;
    if (op == APR_BASIC_RSP && pay && pay[1]) InterlockedIncrement(&g_refused);
    InterlockedIncrement(&g_done);
    InterlockedOr(&g_back, (LONG)(1u << (tok & 31u)));
    return TRUE;
}

static void port_down(void)
{
    if (g_asm_open)  { cmd("ASM close", APR_SVC_ASM, STREAM_DP, 0x00010BCDu, NULL, 0, 0, NULL); g_asm_open = FALSE; }
    if (g_copp_open) { cmd("ADM close", APR_SVC_ADM, (u16)g_copp, 0x00010327u, NULL, 0, 0, NULL); g_copp_open = FALSE; }
    if (g_afe)       { u16 st[2] = { PORT_DP_RX, 0 }; cmd("AFE stop", APR_SVC_AFE, 0, 0x000100E6u, st, sizeof(st), 0, NULL); g_afe = FALSE; }
    if (g_mapped)    { cmd("ASM unmap", APR_SVC_ASM, 0, 0x00010D94u, &g_map, sizeof(g_map), 0, NULL); g_mapped = FALSE; }
    KeSetEvent(&g_port_down, 0, FALSE);
}

static BOOLEAN port_up(void)
{
    #pragma pack(push, 1)
    struct { u16 port, len; u32 r[3]; u32 mod, param; u16 sz, rsv; u32 ver; u16 datatype, challoc; u32 rate; u16 bits, r2; } afe =
        { PORT_DP_RX, 28, { 0, 0, 0 }, 0x0001020Cu, 0x00010210u, 16, 0, 1, 0, 0, 48000, 16, 0 };
    struct { u16 pool, regions; u32 prop, lo, hi, sz; } map = { 3, 1, 0, (u32)g_dma_dsp, (u32)(g_dma_dsp >> 32), DMA_B };
    struct { u16 flags, mode, ep1, ep2; u32 topo; u16 ch, bits; u32 rate; u8 chmap[8]; } open = { 0, 1, PORT_DP_RX, 0xffff, 0x00010312u, 2, 16, 48000, { 1, 2, 0 } };
    struct { u32 mat, sess; u16 sid, copps; u16 copp[2]; } route = { 0, 1, SESSION_DP, 1, { 0, 0 } };
    struct { u32 flags; u16 sink, bits; u32 topo, fmt; } wr = { 0, 0, 16, 0x00010c68u, 0x00010da5u };
    struct { u32 sz; u16 ch, bits; u32 rate; u16 is_sig, rsv; u8 chmap[8]; } fmt = { 20, 2, 16, 48000, 1, 0, { 1, 2, 0 } };
    #pragma pack(pop)
    u16 st[2] = { PORT_DP_RX, 0 }; u32 run[3] = { 0, 0, 0 };
    ELISH_APR_ANSWER a;
    C_ASSERT(sizeof(afe) == 44);

    KeClearEvent(&g_port_down);
    if (!g_link) goto fail;     /* switched off between the check and the line above */
    RtlZeroMemory(g_dma, DMA_B);
    if (!cmd("AFE set-up", APR_SVC_AFE, 0, 0x000100EFu, &afe, sizeof(afe), 0, NULL)) goto fail;
    if (!cmd("AFE start", APR_SVC_AFE, 0, 0x000100E5u, st, sizeof(st), 0, NULL)) goto fail;
    g_afe = TRUE;
    if (!cmd("ASM map", APR_SVC_ASM, 0, 0x00010D92u, &map, sizeof(map), 0x00010D93u, &a)) goto fail;
    g_mapped = TRUE; g_map = a.words[0];
    if (!cmd("ADM open", APR_SVC_ADM, PORT_DP_RX, 0x00010326u, &open, sizeof(open), 0x00010329u, &a) || a.words[0]) goto fail;
    g_copp_open = TRUE; g_copp = a.words[1] & 0xffffu; route.copp[0] = (u16)g_copp;
    if (!cmd("ASM open", APR_SVC_ASM, STREAM_DP, 0x00010DB3u, &wr, sizeof(wr), 0, NULL)) goto fail;
    g_asm_open = TRUE;
    if (!cmd("ADM route", APR_SVC_ADM, 0, 0x00010325u, &route, sizeof(route), 0, NULL) ||
        !cmd("ASM format", APR_SVC_ASM, STREAM_DP, 0x00010D98u, &fmt, sizeof(fmt), 0, NULL) ||
        !cmd("ASM run", APR_SVC_ASM, STREAM_DP, 0x00010DAAu, run, sizeof(run), 0, NULL)) goto fail;
    InterlockedExchange(&g_back, 0); InterlockedExchange(&g_done, 0); InterlockedExchange(&g_refused, 0);
    elish_log("tv: port on, mixer %u\n", g_copp);
    return TRUE;
fail:
    port_down();
    return FALSE;
}

/* next 10 ms of the app's sound; p < 0: only move on */
static void take(LONG p)
{
    u32 off = (u32)((u64)g_pos % g_src_size), n = g_src_size - off;
    if (p >= 0) {
        u8 *d = g_dma + 4096u * (u32)p; u64 dsp = g_dma_dsp + 4096u * (u32)p;
        u32 wr[8] = { (u32)dsp, (u32)(dsp >> 32), g_map, PERIOD_B, (u32)p, 0, 0, 0 };
        if (n > PERIOD_B) n = PERIOD_B;
        RtlCopyMemory(d, g_src + off, n);
        if (n < PERIOD_B) RtlCopyMemory(d + n, g_src, PERIOD_B - n);
        elish_dsb();
        elish_adsp_apr(APR_SVC_ASM, STREAM_DP, TOKEN_DP | (u32)p, 0x00010DABu, wr, sizeof(wr), 0, NULL);
    }
    InterlockedExchangeAdd64(&g_pos, PERIOD_B);
}

static void DpAudioThread(PVOID ctx)
{
    BOOLEAN up = FALSE; u32 tries = 0; u64 last = elish_now_us(), retry = 0, said = 0;
    UNREFERENCED_PARAMETER(ctx);
    KeSetPriorityThread(KeGetCurrentThread(), LOW_REALTIME_PRIORITY);
    while (!InterlockedCompareExchange(&g_stop, 0, 0)) {
        u64 now = elish_now_us();
        if (up && !g_link) { port_down(); up = FALSE; tries = 0; elish_log("tv: picture off, port stopped after %d buffers\n", g_done); last = elish_now_us(); continue; }
        if (!up && g_link && tries < 4u && now >= retry) {
            if (port_up()) { up = TRUE; for (LONG p = 0; p < (LONG)PERIODS; p++) take(p); said = now + 1000000u; }
            else { tries++; retry = elish_now_us() + 500000u; }
            last = elish_now_us();
            continue;
        }
        if (up) {
            LONG back;
            elish_adsp_pump();
            back = InterlockedExchange(&g_back, 0);
            for (LONG p = 0; p < (LONG)PERIODS; p++) if (back & (1 << p)) { take(p); last = now; }
            if (said && now > said) { elish_log("tv: first second: %d buffers played, %d refused\n", g_done, g_refused); said = 0; }
            if (now - last > 500000u) {   /* the port gets no clock: give it up, do not hang the app */
                elish_log("tv: no buffer came back for 0.5 s (%d played)\n", g_done);
                port_down(); up = FALSE; tries++; retry = elish_now_us() + 1000000u; last = elish_now_us();
            }
        } else {
            while (now - last >= 10000u) { take(-1); last += 10000u; }
        }
        elish_sleep_ms(2);
    }
    if (up) port_down();
    elish_log("tv: stream ends, %d buffers played\n", g_done);
    PsTerminateSystemThread(STATUS_SUCCESS);
}

BOOLEAN pipa_dp_start(u8 *buf, u32 size)
{
    HANDLE th; NTSTATUS st = STATUS_SUCCESS;
    if (!g_inited || !size || !pipa_sound_ready()) return FALSE;
    KeWaitForSingleObject(&g_lock, Executive, KernelMode, FALSE, NULL);
    if (!g_thread) {
        if (!g_dma) {
            PHYSICAL_ADDRESS lo = { 0 }, hi, no = { 0 }; hi.QuadPart = 0xFFFFFFFFLL;
            g_dma = (u8 *)MmAllocateContiguousMemorySpecifyCache(DMA_B, lo, hi, no, MmNonCached);
            if (g_dma) g_dma_dsp = (u64)MmGetPhysicalAddress(g_dma).QuadPart | (1ULL << 32);
        }
        if (!g_dma) st = STATUS_INSUFFICIENT_RESOURCES;
        else {
            g_src = buf; g_src_size = size; InterlockedExchange64(&g_pos, 0); InterlockedExchange(&g_stop, 0);
            st = IoCreateSystemThread(g_elish_driver, &th, THREAD_ALL_ACCESS, NULL, NULL, NULL, DpAudioThread, NULL);
            if (NT_SUCCESS(st)) { ObReferenceObjectByHandle(th, THREAD_ALL_ACCESS, *PsThreadType, KernelMode, (PVOID *)&g_thread, NULL); ZwClose(th); }
        }
    } else st = STATUS_DEVICE_BUSY;
    KeReleaseMutex(&g_lock, FALSE);
    return NT_SUCCESS(st);
}

void pipa_dp_stop(void)
{
    if (!g_inited) return;
    KeWaitForSingleObject(&g_lock, Executive, KernelMode, FALSE, NULL);
    if (g_thread) {
        InterlockedExchange(&g_stop, 1);
        KeWaitForSingleObject(g_thread, Executive, KernelMode, FALSE, NULL);
        ObDereferenceObject(g_thread); g_thread = NULL;
    }
    g_src = NULL; g_src_size = 0;
    KeReleaseMutex(&g_lock, FALSE);
}

u64 pipa_dp_position(void) { u32 n = g_src_size; return n ? (u64)InterlockedCompareExchange64(&g_pos, 0, 0) % n : 0; }
BOOLEAN pipa_dp_connected(void) { return g_jack != 0; }

/* every 0.5 s from the watch thread: unplugged only after the picture has been away for a while */
void pipa_dp_tick(void)
{
    LONG64 t = g_link_off_at;
    if (g_jack && !g_link && t && elish_now_us() - (u64)t > UNPLUG_MS * 1000ull) {
        InterlockedExchange(&g_jack, 0); elish_log("tv: sound output gone\n"); pipa_dp_jack_changed();
    }
}

static VOID LinkCallback(PVOID ctx, PVOID a1, PVOID a2)
{
    ULONG v = (ULONG)(ULONG_PTR)a1;
    UNREFERENCED_PARAMETER(ctx); UNREFERENCED_PARAMETER(a2);
    if (v == DPA_ON) {
        InterlockedExchange(&g_link, 1);
        if (!InterlockedExchange(&g_jack, 1)) pipa_dp_jack_changed();
    } else if (v == DPA_OFF && InterlockedExchange(&g_link, 0)) {
        LARGE_INTEGER to; to.QuadPart = -4000000LL;
        InterlockedExchange64(&g_link_off_at, (LONG64)elish_now_us());
        if (KeGetCurrentIrql() == PASSIVE_LEVEL) KeWaitForSingleObject(&g_port_down, Executive, KernelMode, FALSE, &to);
    }
}

void pipa_dp_init(void)
{
    UNICODE_STRING n; OBJECT_ATTRIBUTES oa;
    if (g_inited) return;
    KeInitializeMutex(&g_lock, 0); KeInitializeEvent(&g_port_down, NotificationEvent, TRUE);
    RtlInitUnicodeString(&n, L"\\Callback\\PipaDpAudio");
    InitializeObjectAttributes(&oa, &n, OBJ_CASE_INSENSITIVE | OBJ_PERMANENT, NULL, NULL);
    if (!NT_SUCCESS(ExCreateCallback(&g_cb, &oa, TRUE, TRUE))) { g_cb = NULL; elish_log("tv: no callback object\n"); return; }
    g_inited = TRUE;
    g_cb_reg = ExRegisterCallback(g_cb, LinkCallback, NULL);
    ExNotifyCallback(g_cb, (PVOID)(ULONG_PTR)DPA_QUERY, NULL);
    elish_log("tv: ready, TV audio is %s\n", g_link ? "on" : "off");
}

void pipa_dp_close(void)
{
    if (!g_inited) return;
    if (g_cb_reg) { ExUnregisterCallback(g_cb_reg); g_cb_reg = NULL; }
    pipa_dp_stop();
    if (g_cb) { ObDereferenceObject(g_cb); g_cb = NULL; }
    if (g_dma) { MmFreeContiguousMemorySpecifyCache(g_dma, DMA_B, MmNonCached); g_dma = NULL; }
    g_link = 0; g_jack = 0; g_inited = FALSE;
}
