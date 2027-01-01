// pipausbc.sys (pipa, 29 Dec 2026): the USB-C port of the Xiaomi Pad 6 under Windows, through the PM8150B.
//   Mode 0  look only: log plug state and power-delivery receiver state. No PMIC writes at all. (default)
//   Mode 1  5 V for plugged-in devices, never while outside voltage is on the port.
//   Mode 2  Mode 1 + USB power delivery: 5 V contract, DisplayPort alternate mode, plug events for the GPU driver.
// Services\pipausbc\Parameters: Mode, LimitMa (500..3000, 1500), SinkPd (1: talk to power sources too, 5 V only, needed for a hub with its
// own power), Vconn (1), Publish (0), PowerSwap (1: a hub that gets power while in use: reconnect as the side that is charged),
// PcUsb3 (0: as a device of a PC offer USB 2 only; over a full USB-C cable the USB 3 attempt never ends and the PC sees nothing).
// Also: keeps the reference source shared by USB and display on (Refgen 1), and serves pipausbsw.exe, which switches the port
// between host and device mode (plug state, PC-attached signals; ioctls below, administrators and SYSTEM only).
// Log: \SystemRoot\pipa-usbc.log. Register use follows the Linux drivers qcom_pmic_typec_port, qcom_pmic_typec_pdphy
// and qcom_usb_vbus-regulator (facts only, own code).
#include <ntddk.h>
#include <ntstrsafe.h>
#include "pe.h"
#include "port.h"

#define CORE_SZ 0x1100
#define OBS_SZ  0x10000
#define CHN_SZ  0x02000000u
#define SID 2
static PUCHAR g_core, g_obs, g_cfg, g_chn;
static LONG g_ap[256];
static KEVENT g_stop; static PVOID g_thread, g_powerReg; static PCALLBACK_OBJECT g_cb, g_cbReq; static PVOID g_cbReqReg;
static volatile LONG g_display = 1, g_resend;
static CHAR g_log[32768]; static size_t g_len; static BOOLEAN g_dirty;
static ULONG g_mode, g_limit, g_sinkPd, g_vconn, g_publish, g_swap, g_usb3;
static NTSTATUS g_startMode = 0;

static ULONG RR(PUCHAR b, ULONG o) { return READ_REGISTER_ULONG((volatile ULONG *)(b + o)); }
static VOID RW(PUCHAR b, ULONG o, ULONG v) { WRITE_REGISTER_ULONG((volatile ULONG *)(b + o), v); }
static ULONGLONG Ms(VOID) { ULONGLONG q; return KeQueryInterruptTimePrecise(&q) / 10000; }
static VOID Nap(ULONG ms) { LARGE_INTEGER t; t.QuadPart = -10000ll * ms; KeDelayExecutionThread(KernelMode, FALSE, &t); }

static VOID Out(const char *fmt, ...)
{
    va_list ap; ULONGLONG t = Ms(); size_t l = 0;
    if (g_len > sizeof(g_log) - 300) {                  /* keep the first quarter, drop the middle */
        size_t keep = sizeof(g_log) / 4, tail = sizeof(g_log) / 4;
        RtlMoveMemory(g_log + keep, g_log + g_len - tail, tail); g_len = keep + tail; g_log[g_len] = 0;
    }
    (void)RtlStringCbPrintfA(g_log + g_len, sizeof(g_log) - g_len, "%8llu.%03llu ", t / 1000, t % 1000);
    (void)RtlStringCbLengthA(g_log + g_len, sizeof(g_log) - g_len, &l); g_len += l;
    va_start(ap, fmt); (void)RtlStringCbVPrintfA(g_log + g_len, sizeof(g_log) - g_len, fmt, ap); va_end(ap);
    (void)RtlStringCbLengthA(g_log + g_len, sizeof(g_log) - g_len, &l); g_len += l;
    if (g_len < sizeof(g_log) - 3) { g_log[g_len++] = '\r'; g_log[g_len++] = '\n'; g_log[g_len] = 0; }
    g_dirty = TRUE;
}
static VOID SaveLog(VOID)
{
    UNICODE_STRING name = RTL_CONSTANT_STRING(L"\\SystemRoot\\pipa-usbc.log"); OBJECT_ATTRIBUTES oa; IO_STATUS_BLOCK io; HANDLE h;
    if (!g_dirty) return;
    InitializeObjectAttributes(&oa, &name, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    if (NT_SUCCESS(ZwCreateFile(&h, FILE_GENERIC_WRITE, &oa, &io, NULL, FILE_ATTRIBUTE_NORMAL, FILE_SHARE_READ, FILE_OVERWRITE_IF, FILE_SYNCHRONOUS_IO_NONALERT, NULL, 0))) {
        ZwWriteFile(h, NULL, NULL, NULL, &io, g_log, (ULONG)g_len, NULL, NULL); ZwClose(h); g_dirty = FALSE;
    }
}
static ULONG Param(PCWSTR name, ULONG def)
{
    UNICODE_STRING key = RTL_CONSTANT_STRING(L"\\Registry\\Machine\\SYSTEM\\CurrentControlSet\\Services\\pipausbc\\Parameters"), v;
    OBJECT_ATTRIBUTES oa; HANDLE h; ULONG len = 0; ULONG buf[(sizeof(KEY_VALUE_PARTIAL_INFORMATION) + 12) / 4];
    PKEY_VALUE_PARTIAL_INFORMATION i = (PKEY_VALUE_PARTIAL_INFORMATION)buf;
    InitializeObjectAttributes(&oa, &key, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    if (!NT_SUCCESS(ZwOpenKey(&h, KEY_READ, &oa))) return def;
    RtlInitUnicodeString(&v, name);
    if (NT_SUCCESS(ZwQueryValueKey(h, &v, KeyValuePartialInformation, buf, sizeof(buf), &len)) && i->Type == REG_DWORD) def = *(ULONG UNALIGNED *)i->Data;
    ZwClose(h); return def;
}

/* what the source allows in its contract, for pipachg (0: no contract) */
static VOID TellCharger(ULONG ma)
{
    UNICODE_STRING key = RTL_CONSTANT_STRING(L"\\Registry\\Machine\\SYSTEM\\CurrentControlSet\\Services\\pipachg\\Parameters"), v = RTL_CONSTANT_STRING(L"PdMa");
    OBJECT_ATTRIBUTES oa; HANDLE h; static ULONG last = ~0u;
    if (ma == last) return;
    InitializeObjectAttributes(&oa, &key, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    if (!NT_SUCCESS(ZwOpenKey(&h, KEY_SET_VALUE, &oa))) return;
    if (NT_SUCCESS(ZwSetValueKey(h, &v, 0, REG_DWORD, &ma, sizeof(ma)))) { if (ma || last != ~0u) Out("charging contract %lu mA", ma); last = ma; }
    ZwClose(h);
}

/* ---- PMIC bus ---- */
static LONG Apid(USHORT addr)
{
    ULONG n, v, per = addr >> 8;
    if (g_ap[per]) return g_ap[per] - 1;
    for (n = 0; 0x900 + 4 * n < CORE_SZ; n++) { v = RR(g_core, 0x900 + 4 * n); if (v && ((v >> 8) & 0xFFF) == ((SID << 8) | per)) { g_ap[per] = (LONG)n + 1; return (LONG)n; } }
    return -1;
}
static NTSTATUS Rd1(USHORT addr, UCHAR *buf, ULONG len)
{
    LONG a = Apid(addr); ULONG off, st = 0, d, t, i;
    if (a < 0 || (ULONG)a * 0x80 + 0x20 > OBS_SZ || !len || len > 4) return STATUS_NOT_FOUND;
    off = 0x80 * (ULONG)a;
    RW(g_obs, off, (15u << 27) | ((addr & 0xFFu) << 4) | (len - 1));
    for (t = 0; t < 1000; t++) { st = RR(g_obs, off + 8); if (st) break; KeStallExecutionProcessor(1); }
    if (!(st & 1) || (st & 0xE)) return STATUS_IO_DEVICE_ERROR;
    d = RR(g_obs, off + 0x18); for (i = 0; i < len; i++) buf[i] = (UCHAR)(d >> (8 * i));
    return STATUS_SUCCESS;
}
static NTSTATUS Rd(USHORT addr, UCHAR *buf, ULONG len)
{
    ULONG r; NTSTATUS s = STATUS_IO_DEVICE_ERROR;
    for (r = 0; r < 6 && !NT_SUCCESS(s); r++) { if (r) KeStallExecutionProcessor(50); s = Rd1(addr, buf, len); }
    return s;
}
/* pipachg uses the same read channel: a value only counts when two reads agree */
static NTSTATUS Rs(USHORT addr, UCHAR *v)
{
    UCHAR a = 0, b = 0; ULONG r;
    for (r = 0; r < 4; r++) if (NT_SUCCESS(Rd(addr, &a, 1)) && NT_SUCCESS(Rd(addr, &b, 1)) && a == b) { *v = a; return STATUS_SUCCESS; }
    return STATUS_IO_DEVICE_ERROR;
}
static NTSTATUS Wr(USHORT addr, const UCHAR *b, ULONG len)
{
    LONG a = Apid(addr); ULONG off, st = 0, t, d = 0, i;
    if (g_startMode == 0) return STATUS_ACCESS_DENIED;                      /* look only means look only */
    if (a < 0 || !len || len > 4) return STATUS_NOT_FOUND;
    if ((RR(g_cfg, 0x700 + 4 * (ULONG)a) & 7) != 0) return STATUS_ACCESS_DENIED;
    off = 0x10000u * (ULONG)a; if (off + 0x20 > CHN_SZ) return STATUS_BUFFER_OVERFLOW;
    for (i = 0; i < len; i++) d |= (ULONG)b[i] << (8 * i);
    RW(g_chn, off + 0x10, d); KeMemoryBarrier();
    RW(g_chn, off, ((addr & 0xFFu) << 4) | (len - 1));
    for (t = 0; t < 1000; t++) { st = RR(g_chn, off + 8); if (st & 0xF) break; KeStallExecutionProcessor(1); }
    return (st & 0xF) == 1 ? STATUS_SUCCESS : STATUS_IO_DEVICE_ERROR;
}
static NTSTATUS W8(USHORT addr, UCHAR v) { NTSTATUS s = Wr(addr, &v, 1); if (!NT_SUCCESS(s)) Out("write %04X=%02X failed %08X", addr, v, s); return s; }
static NTSTATUS Upd(USHORT addr, UCHAR mask, UCHAR val)
{
    UCHAR o = 0; NTSTATUS s = Rs(addr, &o);
    if (!NT_SUCCESS(s)) return s;
    return (UCHAR)((o & ~mask) | (val & mask)) == o ? STATUS_SUCCESS : W8(addr, (UCHAR)((o & ~mask) | (val & mask)));
}

/* ---- power-delivery transceiver, 0x1700 ---- */
#define I_SIGTX 0x01
#define I_SIGRX 0x02
#define I_TXOK  0x04
#define I_RX    0x08
#define I_TXFAIL 0x10
#define I_TXDISC 0x20
static BOOLEAN g_pdOn, g_pdNoHr; static UCHAR g_pdOldInt, g_pdOldEn, g_pdOldTrig[3]; static ULONG g_pdOldIrq, g_pdHr, g_pdRx, g_pdTx; static ULONGLONG g_pdHrAt;
static VOID PdFilter(BOOLEAN on) { (void)W8(0x1744, 0); (void)W8(0x174C, on ? (g_pdNoHr ? 0x01 : 0x21) : 0); }
static VOID PdLook(const char *why)
{   /* transceiver state, for the log */
    static const USHORT a[] = { 0x1710, 0x1711, 0x1712, 0x1713, 0x1715, 0x1718, 0x1740, 0x1744, 0x1746, 0x1748, 0x174A, 0x174B, 0x174C, 0x1758 };
    UCHAR v[RTL_NUMBER_OF(a)]; ULONG i;
    for (i = 0; i < RTL_NUMBER_OF(a); i++) { v[i] = 0xEE; (void)Rs(a[i], &v[i]); }
    Out("pd %s: rt %02X edge %02X rise %02X fall %02X en %02X latched %02X cfg %02X tx %02X on %02X rxsize %02X rxstat %02X token %02X filter %02X vdd %02X", why,
        v[0], v[1], v[2], v[3], v[4], v[5], v[6], v[7], v[8], v[9], v[10], v[11], v[12], v[13]);
}
static VOID PdOn(BOOLEAN on)
{
    if (on == g_pdOn) return;
    if (on) {
        LONG a = Apid(0x1700);
        (void)Rs(0x1715, &g_pdOldInt); (void)Rs(0x1746, &g_pdOldEn);
        /* qcpmictcc serves this block's interrupts and would clear the events we wait for: keep them from the CPU meanwhile */
        if (a >= 0) { g_pdOldIrq = RR(g_chn, 0x10000u * (ULONG)a + 0x100); RW(g_chn, 0x10000u * (ULONG)a + 0x100, 0); }
        (void)Upd(0x1740, 3, 1);                                            /* PD 2.0 */
        (void)W8(0x1746, 0); Nap(1); (void)W8(0x1746, 1);
        /* events fire on the rising edge only (device tree: every PD interrupt is IRQ_TYPE_EDGE_RISING) */
        { ULONG i; for (i = 0; i < 3; i++) (void)Rs((USHORT)(0x1711 + i), &g_pdOldTrig[i]); }
        PdLook("before");
        (void)W8(0x1716, 0x7F); (void)Upd(0x1711, 0x7F, 0x7F); (void)Upd(0x1712, 0x7F, 0x7F); (void)Upd(0x1713, 0x7F, 0);
        g_pdNoHr = FALSE; g_pdHr = g_pdRx = g_pdTx = 0; g_pdHrAt = Ms();
        (void)W8(0x1714, 0xFF); (void)W8(0x1715, 0x7F);                      /* latch events in the PMIC; masked at the bus above, we poll */
        PdFilter(TRUE); (void)W8(0x174B, 0); PdLook("on");
    } else { PdFilter(FALSE); (void)W8(0x1716, 0x7F); { ULONG i; for (i = 0; i < 3; i++) (void)Upd((USHORT)(0x1711 + i), 0x7F, g_pdOldTrig[i]); }
        (void)W8(0x1714, 0xFF); (void)W8(0x1715, (UCHAR)(0x7F & g_pdOldInt)); (void)W8(0x1746, (UCHAR)(g_pdOldEn & 1));
        { LONG a = Apid(0x1700); if (a >= 0) RW(g_chn, 0x10000u * (ULONG)a + 0x100, g_pdOldIrq); } }
    g_pdOn = on;
}
static int PdSend1(void *ctx, uint16_t hdr, const uint32_t *o, int n)
{
    UCHAR h[2], v = 0, len = (UCHAR)(2 + 4 * n - 1); int i; ULONGLONG end; UNREFERENCED_PARAMETER(ctx);
    if (!g_pdOn) return PE_TX_FAIL;
    if (NT_SUCCESS(Rs(0x174B, &v)) && (v & 1)) return PE_TX_BUSY;           /* something arrived first: read it */
    (void)W8(0x1744, 0); (void)Rd(0x1744, &v, 1); (void)W8(0x1714, I_TXOK | I_TXFAIL | I_TXDISC);
    h[0] = (UCHAR)hdr; h[1] = (UCHAR)(hdr >> 8);
    if (!NT_SUCCESS(Wr(0x1760, h, 2))) return PE_TX_BUSY;
    for (i = 0; i < n; i++) if (!NT_SUCCESS(Wr((USHORT)(0x1762 + 4 * i), (const UCHAR *)&o[i], 4))) return PE_TX_BUSY;
    (void)W8(0x1742, len); (void)W8(0x1744, 0); (void)Rd(0x1744, &v, 1);
    if (!NT_SUCCESS(W8(0x1744, (3 << 5) | 1))) return PE_TX_BUSY;
    for (end = Ms() + 15; Ms() < end;) {
        v = 0; (void)Rd(0x1718, &v, 1);
        if (v & I_TXOK) { (void)W8(0x1714, I_TXOK); return PE_TX_OK; }
        if (v & I_TXFAIL) { (void)W8(0x1714, I_TXFAIL); return PE_TX_FAIL; }
        if (v & I_TXDISC) { (void)W8(0x1714, I_TXDISC); return PE_TX_BUSY; }
        KeStallExecutionProcessor(40);
    }
    (void)W8(0x1744, 0); return PE_TX_FAIL;
}
static int PdSend(void *ctx, uint16_t hdr, const uint32_t *o, int n)
{
    int q = PdSend1(ctx, hdr, o, n);
    if (g_pdTx++ < 60) Out("pd tx %04X %08X %08X -> %s", hdr, n > 0 ? o[0] : 0, n > 1 ? o[1] : 0, q == PE_TX_OK ? "ok" : q == PE_TX_FAIL ? "no answer" : "busy");
    return q;
}
static void PdHardReset(void *ctx) { UNREFERENCED_PARAMETER(ctx); (void)W8(0x1744, 0); (void)W8(0x1744, (3 << 5) | 2); Nap(5); PdFilter(FALSE); PdFilter(TRUE); (void)W8(0x1714, 0xFF); (void)W8(0x174B, 0); }
static void PdRoles(void *ctx, int src, int dfp) { UNREFERENCED_PARAMETER(ctx); (void)Upd(0x1740, 0x0C, (UCHAR)((dfp ? 8 : 0) | (src ? 4 : 0))); }

/* ---- 5 V ---- */
static BOOLEAN g_vbus;
static VOID Vbus(BOOLEAN on)
{
    UCHAR sm = 0, mask = on ? 0x20 : 0x40; ULONGLONG t0 = Ms(), end = t0 + 300;
    if (g_startMode == 0) return;
    if (on) {
        UCHAR in = 0xFF, m = 0xFF;                                          /* last look right before switching */
        if (!NT_SUCCESS(Rs(0x1310, &in)) || !NT_SUCCESS(Rs(0x150B, &m)) || (in & USBIN_PLUGIN) || (m & MISC_VBUS)) { Out("5 V not switched on: usbin %02X misc %02X", in, m); return; }
        (void)Upd(0x1152, 7, (UCHAR)(g_limit / 500 - 1));
        (void)Upd(0x1552, 3, (UCHAR)(g_limit >= 3000 ? 2 : g_limit >= 1500 ? 1 : 0));   /* tell the device how much it may take */
        if (!NT_SUCCESS(Upd(0x1153, 2, 0))) return;
    }
    if (!NT_SUCCESS(W8(0x1140, on ? 1 : 0))) return;
    g_vbus = on;
    while (Ms() < end) { if (NT_SUCCESS(Rd(0x150A, &sm, 1)) && (sm & mask)) break; Nap(2); }
    Out("5 V %s, %s after %llu ms (sm %02X)", on ? "on" : "off", (sm & mask) ? "settled" : "NOT settled", Ms() - t0, sm);
}
static void PeVbus(void *ctx, int on) { UNREFERENCED_PARAMETER(ctx); Vbus((BOOLEAN)(on != 0)); }
static VOID Vconn(BOOLEAN on, UCHAR misc)
{   /* power for the chip in an active cable or dongle, on the unused CC pin */
    if (on) (void)Upd(0x1546, 7, (UCHAR)(((misc & MISC_CC2) ? 0 : 4) | 2 | 1)); else (void)Upd(0x1546, 2, 0);
    Out("cable chip power %s", on ? "on" : "off");
}

/* ---- plug event for the GPU driver ---- */
static UCHAR g_flip; static int g_pins, g_hpd;
static VOID Publish(BOOLEAN irq)
{
    ULONG mux = g_pins == 'C' || g_pins == 'E' ? 2 : g_pins == 'D' ? 3 : 0, pin = g_pins == 'C' ? 3 : g_pins == 'D' ? 4 : g_pins == 'E' ? 5 : 0;
    ULONG e = (0x5Au << 24) | (irq ? 1u << 17 : 0) | (g_hpd ? 1u << 16 : 0) | (pin << 10) | (mux << 6) | ((g_pins ? (g_flip ? 2u : 1u) : 0u) << 4);
    Out("display: pins %c flip %u monitor %d irq %u event %08X%s", g_pins ? g_pins : '-', g_flip, g_hpd, irq, e, g_publish && g_cb ? "" : " (not sent)");
    if (g_publish && g_cb) ExNotifyCallback(g_cb, (PVOID)(ULONG_PTR)e, NULL);
}
static void PeDp(void *ctx, int pins, int hpd, int irq) { UNREFERENCED_PARAMETER(ctx); g_pins = pins; g_hpd = hpd; Publish((BOOLEAN)(irq != 0)); }
static void PeLog(void *ctx, const char *w, uint32_t a, uint32_t b) { UNREFERENCED_PARAMETER(ctx); Out("pd: %s %X %X", w, a, b); }
static const PE_OPS g_ops = { PdSend, PdHardReset, PeVbus, PdRoles, PeDp, PeLog };
static PE g_pe;
static VOID Resync(PVOID c, PVOID a, PVOID b) { UNREFERENCED_PARAMETER(c); UNREFERENCED_PARAMETER(a); UNREFERENCED_PARAMETER(b); InterlockedExchange(&g_resend, 1); }

static VOID PdPoll(VOID)
{
    UCHAR v = 0, sz = 0, ft = 0, b[32]; uint32_t o[7]; ULONG i, n;
    if (!g_pdNoHr && NT_SUCCESS(Rs(0x1718, &v)) && (v & I_SIGRX)) {
        if (g_pdHr++ == 0) PdLook("first hard reset event");
        if (Ms() - g_pdHrAt > 3000) { g_pdHrAt = Ms(); g_pdHr = 1; }
        /* a real partner resets once and then waits; a stream of them is not real: stop listening for them */
        if (g_pdHr >= 4 && !g_pdNoHr) { g_pdNoHr = TRUE; PdLook("hard reset events ignored from here on"); }
        (void)W8(0x1714, 0xFF); PdFilter(FALSE); PdFilter(TRUE); (void)W8(0x174B, 0);
        if (g_pdNoHr) { pe_attach(&g_pe, g_pe.src, Ms()); return; }
        pe_rx_hard_reset(&g_pe, Ms()); return;
    }
    if (!NT_SUCCESS(Rs(0x174B, &v)) || !(v & 1)) return;
    if (!NT_SUCCESS(Rs(0x1748, &sz)) || !NT_SUCCESS(Rs(0x174A, &ft))) return;
    n = (ULONG)sz + 1; RtlZeroMemory(b, sizeof(b)); RtlZeroMemory(o, sizeof(o));
    if (n >= 2 && n <= 30) for (i = 0; i < n; i += 4) if (!NT_SUCCESS(Rd((USHORT)(0x1780 + i), b + i, n - i < 4 ? n - i : 4))) return;
    (void)W8(0x1714, I_RX); (void)W8(0x174B, 0);                             /* buffer back to the receiver */
    if (n < 2 || n > 30 || (ft & 7) || n != 2 + 4u * ((b[1] >> 4) & 7)) { Out("pd: odd frame size %lu type %u hdr %02X%02X", n, ft, b[1], b[0]); return; }
    RtlCopyMemory(o, b + 2, n - 2);
    if (g_pdRx++ < 60) Out("pd rx %02X%02X %08X %08X %08X %08X", b[1], b[0], o[0], o[1], o[2], o[3]);
    pe_rx(&g_pe, Ms(), (uint16_t)(b[0] | b[1] << 8), o);
}

/* ---- device mode: tell the USB controller (DWC3, 0x0A600000) that a PC supplies VBUS ----
 * There is no wire for it on SM8250 (Linux dwc3-qcom.c, dwc3_qcom_vbus_override_enable). Only touched while the
 * controller's power domain and clocks are on; those are read from GCC, which is always reachable. */
#define IOCTL_PIPAUSBC_STATE CTL_CODE(FILE_DEVICE_UNKNOWN, 0x801, METHOD_BUFFERED, FILE_WRITE_DATA)  /* out: ULONG */
#define IOCTL_PIPAUSBC_EVENT CTL_CODE(FILE_DEVICE_UNKNOWN, 0x802, METHOD_BUFFERED, FILE_WRITE_DATA)  /* in: event handle, set on every change */
#define IOCTL_PIPAUSBC_PC    CTL_CODE(FILE_DEVICE_UNKNOWN, 0x803, METHOD_BUFFERED, FILE_WRITE_DATA)  /* in: ULONG 1 attached, 0 gone */
#define ST_OK 1u
#define ST_ATTACHED 2u
#define ST_DEVICE 4u          /* the other side wants power from us */
#define ST_OUTSIDE 8u         /* voltage from outside */
#define ST_APSD_DONE 16u      /* bits 8..15: charger type, 01 PC port, 04 PC charging port, 08 charger, 10 no data lines */
static volatile LONG g_state; static PKEVENT g_event; static FAST_MUTEX g_lock; static BOOLEAN g_pc; static PUCHAR g_gcc, g_dwc;
static VOID SetState(ULONG v)
{
    if ((ULONG)InterlockedExchange(&g_state, (LONG)v) == v) return;
    ExAcquireFastMutex(&g_lock); if (g_event) KeSetEvent(g_event, 0, FALSE); ExReleaseFastMutex(&g_lock);
}
static PUCHAR Map(ULONGLONG pa, SIZE_T n);
static NTSTATUS PcAttached(BOOLEAN on)      /* PASSIVE_LEVEL, one caller at a time (the device is exclusive) */
{
    ULONG gd, m, sl, u, v;
    if (!g_gcc) g_gcc = Map(0x0010F000, 0x1000);
    if (!g_dwc) g_dwc = Map(0x0A6F8000, 0x1000);
    if (!g_gcc || !g_dwc) return STATUS_INSUFFICIENT_RESOURCES;
    gd = RR(g_gcc, 0x04); m = RR(g_gcc, 0x10); sl = RR(g_gcc, 0x18); u = RR(g_gcc, 0x1C);
    if (!(gd >> 31) || !(RR(g_gcc, 0x7C) & 1) || (m & 0x80000001) != 1 || (sl & 0x80000001) != 1 || (u & 0x80000001) != 1) { g_pc = FALSE; return STATUS_DEVICE_NOT_READY; }
    v = RR(g_dwc, 0x830); RW(g_dwc, 0x830, on && g_usb3 ? v | (1u << 24) : v & ~(1u << 24)); (void)RR(g_dwc, 0x830);
    v = RR(g_dwc, 0x810); RW(g_dwc, 0x810, on ? v | (1u << 20) | (1u << 28) : v & ~(1u << 20)); (void)RR(g_dwc, 0x810);   /* bit 28 was set at boot: leave it */
    g_pc = on; return STATUS_SUCCESS;
}
static VOID DropEvent(VOID) { PKEVENT e; ExAcquireFastMutex(&g_lock); e = g_event; g_event = NULL; ExReleaseFastMutex(&g_lock); if (e) ObDereferenceObject(e); }
static NTSTATUS Dispatch(PDEVICE_OBJECT d, PIRP irp)
{
    PIO_STACK_LOCATION sp = IoGetCurrentIrpStackLocation(irp); NTSTATUS st = STATUS_SUCCESS; ULONG_PTR info = 0;
    PVOID b = irp->AssociatedIrp.SystemBuffer; ULONG in = sp->Parameters.DeviceIoControl.InputBufferLength;
    UNREFERENCED_PARAMETER(d);
    if (sp->MajorFunction == IRP_MJ_CLEANUP) { DropEvent(); if (g_pc) (void)PcAttached(FALSE); }
    else if (sp->MajorFunction == IRP_MJ_DEVICE_CONTROL) switch (sp->Parameters.DeviceIoControl.IoControlCode) {
    case IOCTL_PIPAUSBC_STATE:
        if (sp->Parameters.DeviceIoControl.OutputBufferLength < 4) { st = STATUS_BUFFER_TOO_SMALL; break; }
        *(ULONG *)b = (ULONG)g_state; info = 4; break;
    case IOCTL_PIPAUSBC_EVENT: {
        PKEVENT e = NULL; if (in < sizeof(HANDLE)) { st = STATUS_BUFFER_TOO_SMALL; break; }
        st = ObReferenceObjectByHandle(*(HANDLE *)b, EVENT_MODIFY_STATE, *ExEventObjectType, irp->RequestorMode, (PVOID *)&e, NULL);
        if (NT_SUCCESS(st)) { DropEvent(); ExAcquireFastMutex(&g_lock); g_event = e; ExReleaseFastMutex(&g_lock); } break; }
    case IOCTL_PIPAUSBC_PC: if (in < 4) { st = STATUS_BUFFER_TOO_SMALL; break; } st = PcAttached((BOOLEAN)(*(ULONG *)b != 0)); break;
    default: st = STATUS_INVALID_DEVICE_REQUEST; }
    irp->IoStatus.Status = st; irp->IoStatus.Information = info; IoCompleteRequest(irp, IO_NO_INCREMENT); return st;
}
/* The display link's reference source follows the USB block unless told otherwise (Linux qcom-refgen-regulator.c). */
static VOID Refgen(VOID)
{
    PUCHAR r = Map(0x088E7000, 0x1000); ULONG v; if (!r) return;
    v = RR(r, 0x80); if (!(v & 1)) RW(r, 0x80, v | 1);
    Out("display reference source: was %08X, now %08X, status %08X", v, RR(r, 0x80), RR(r, 0x0C)); MmUnmapIoSpace(r, 0x1000);
}

/* ---- look ---- */
static const struct { USHORT a; const char *n; } g_regs[] = {
    {0x1107,"icl status"},{0x110A,"power path"},{0x1110,"dcdc rt"},{0x1140,"otg cmd"},{0x1152,"otg limit"},{0x1153,"otg cfg"},{0x1155,"otg eng"},
    {0x1307,"apsd status"},{0x1308,"apsd result"},{0x1310,"usbin rt"},{0x1340,"usbin cmd"},{0x1342,"icl override"},{0x1370,"icl cfg"},
    {0x1506,"snk status"},{0x1507,"snk debug"},{0x1508,"src status"},{0x1509,"state machine"},{0x150A,"sm status"},{0x150B,"misc"},{0x150D,"legacy"},{0x150F,"usb status"},{0x1510,"typec rt"},
    {0x1515,"typec int en"},{0x1518,"typec latched"},{0x1544,"mode"},{0x1546,"vconn"},{0x1548,"ccout"},{0x154A,"debug snk"},{0x154C,"debug src"},{0x154E,"crude"},{0x1550,"exit"},{0x1552,"rp"},{0x155E,"int1"},{0x1560,"int2"},{0x1562,"debounce"},
    {0x1705,"pd subtype"},{0x1710,"pd rt"},{0x1715,"pd int en"},{0x1718,"pd latched"},{0x1740,"pd config"},{0x1742,"pd tx size"},{0x1744,"pd tx ctrl"},{0x1746,"pd enable"},{0x1748,"pd rx size"},{0x174A,"pd rx status"},{0x174B,"pd rx token"},{0x174C,"pd filter"},{0x1758,"pd vdd"} };
static VOID LookAll(VOID)
{
    ULONG i; static const UCHAR per[] = { 0x11, 0x13, 0x15, 0x17 };
    for (i = 0; i < RTL_NUMBER_OF(per); i++) {
        LONG a = Apid((USHORT)(per[i] << 8));
        if (a >= 0) Out("block %02X: channel %ld owner %lu irq-enable %lX irq-status %lX", per[i], a, RR(g_cfg, 0x700 + 4 * (ULONG)a) & 7, RR(g_chn, 0x10000u * (ULONG)a + 0x100), RR(g_chn, 0x10000u * (ULONG)a + 0x104));
        else Out("block %02X: no channel", per[i]);
    }
    for (i = 0; i < RTL_NUMBER_OF(g_regs); i++) { UCHAR v = 0; NTSTATUS s = Rs(g_regs[i].a, &v); if (NT_SUCCESS(s)) Out("%04X %-14s %02X", g_regs[i].a, g_regs[i].n, v); else Out("%04X %-14s ? %08X", g_regs[i].a, g_regs[i].n, s); }
}

static VOID Worker(PVOID ctx)
{
    PORT port; PORT_IN in, last; BOOLEAN att = FALSE, attSrc = FALSE, vconn = FALSE, fast = FALSE; ULONGLONG nextPort = 0, nextSlow = 0, nextSave = 0, attAt = 0;
    int soc = 0, temp = 99; UCHAR oldMode = 0, oldRp = 0, oldCfg = 0, oldLim = 0, oldVc = 0; BOOLEAN saved = FALSE;
    int re = 0; ULONGLONG reAt = 0, noSwap = 0;                             /* 1 port open, 2 waiting as sink, 3 connected as sink */
    UNREFERENCED_PARAMETER(ctx);
    RtlZeroMemory(&port, sizeof(port)); RtlZeroMemory(&last, sizeof(last)); RtlZeroMemory(&in, sizeof(in));
    pe_init(&g_pe, &g_ops, NULL, g_limit, 3000);
    if (Param(L"Refgen", 1)) Refgen();
    Out("pipausbc 9 mode %lu limit %lu mA sink pd %lu publish %lu", g_mode, g_limit, g_sinkPd, g_publish);
    LookAll(); SaveLog(); TellCharger(0);
    if (g_mode) {
        saved = NT_SUCCESS(Rs(0x1544, &oldMode)) && NT_SUCCESS(Rs(0x1552, &oldRp)) && NT_SUCCESS(Rs(0x1153, &oldCfg)) && NT_SUCCESS(Rs(0x1152, &oldLim)) && NT_SUCCESS(Rs(0x1546, &oldVc));
        if (!saved) { Out("registers unreadable, look only"); g_mode = 0; g_startMode = 0; }
        else {
            UCHAR c = 0;
            if (NT_SUCCESS(Rs(0x1140, &c)) && (c & 1)) { Out("5 V was left on, switching off"); (void)W8(0x1140, 0); }
            if (oldMode & 7) { Out("port was fixed to one role (%02X), now both", oldMode); (void)W8(0x1544, 0x10); }
        }
    }
    for (;;) {
        LARGE_INTEGER w; ULONGLONG now; ULONG ms = g_pdOn ? 1 : g_vbus ? 50 : g_display ? 100 : 1000;
        if (g_pdOn && g_pe.st == PE_READY && !g_pe.vdue && Ms() - attAt > 5000) ms = 5;
        if (port.since) ms = 20;                                              /* just plugged in, waiting for a steady state */
        if ((ms < 15) != fast) { fast = (BOOLEAN)(ms < 15); (void)ExSetTimerResolution(10000, fast); }
        w.QuadPart = -10000ll * ms;
        if (KeWaitForSingleObject(&g_stop, Executive, KernelMode, FALSE, &w) == STATUS_SUCCESS) break;
        now = Ms();
        if (now >= nextSlow) {
            UCHAR b[2] = { 0 }; nextSlow = now + 5000;
            if (NT_SUCCESS(Rd(0x4009, b, 2))) { int raw = b[0] < b[1] ? b[0] : b[1]; soc = raw <= 1 ? 0 : ((raw - 1) * 1000 + 126) / 253; }
            if (NT_SUCCESS(Rd(0x4288, b, 2))) temp = (SHORT)(b[1] << 8 | b[0]);
        }
        if (now >= nextPort) {
            UCHAR rt = 0; BOOLEAN isAtt, src;
            nextPort = now + (g_pdOn ? 20 : 0);
            in.ok = NT_SUCCESS(Rs(0x150B, &in.misc)) && NT_SUCCESS(Rs(0x1508, &in.src)) && NT_SUCCESS(Rs(0x1310, &in.usbin)) && NT_SUCCESS(Rs(0x150A, &in.sm)) && NT_SUCCESS(Rs(0x1110, &rt));
            in.soc = soc; in.temp = temp; in.fault = (rt & 0x07) != 0;       /* otg-fail, oc-disable, oc-hiccup */
            if (!in.ok) SetState((ULONG)g_state & ~ST_OK);
            else {
                ULONG v = ST_OK | ((in.misc & MISC_ATTACHED) ? ST_ATTACHED : 0) | (port_wants_power(&in) ? ST_DEVICE : 0) | ((in.usbin & USBIN_PLUGIN) ? ST_OUTSIDE : 0);
                if ((v & (ST_ATTACHED | ST_DEVICE | ST_OUTSIDE)) == (ST_ATTACHED | ST_OUTSIDE)) {
                    if (g_pdOn && !g_pe.src && g_pe.dfp && g_pe.st == PE_READY) v = ST_OK | ST_ATTACHED | ST_DEVICE;   /* it charges us, but we are the USB host */
                    else { UCHAR as = 0, ar = 0; if (NT_SUCCESS(Rs(0x1307, &as)) && (as & 1) && NT_SUCCESS(Rs(0x1308, &ar))) v |= ST_APSD_DONE | ((ULONG)(ar & 0x7F) << 8); }
                }
                SetState(v);
            }
            /* an empty port flips between its two roles all the time: only changes that mean something are logged */
            if (in.ok && ((((in.misc ^ last.misc) & ((in.misc & last.misc & MISC_ATTACHED) ? 0xF7 : (MISC_ATTACHED | MISC_VBUS))) != 0) || in.src != last.src || in.usbin != last.usbin || in.fault != last.fault)) {
                UCHAR snk = 0; (void)Rs(0x1506, &snk);
                Out("port: misc %02X src %02X snk %02X usbin %02X sm %02X dcdc %02X | %s%s%s", in.misc, in.src, snk, in.usbin, in.sm, rt,
                    (in.misc & MISC_ATTACHED) ? ((in.misc & MISC_SOURCE) ? "device" : "power source") : "empty", (in.misc & MISC_ATTACHED) && (in.misc & MISC_CC2) ? ", flipped" : "", (in.usbin & USBIN_PLUGIN) ? ", outside voltage" : "");
                last = in;
            }
            if (g_mode && g_pe.askedSwap) {
                g_pe.askedSwap = 0;
                if (g_swap && att && attSrc && now >= noSwap) {             /* same as pulling the plug and putting it back, with us as the charged side */
                    Out("reconnecting as the charged side");
                    pe_detach(&g_pe); PdOn(FALSE); if (vconn) { Vconn(FALSE, 0); vconn = FALSE; }
                    Vbus(FALSE); RtlZeroMemory(&port, sizeof(port)); att = attSrc = FALSE;
                    (void)W8(0x1544, 1); re = 1; reAt = now + 400; noSwap = now + 20000;
                } else if (g_pins && g_hpd) { g_hpd = 0; Publish(FALSE); Nap(100); g_hpd = 1; Publish(FALSE); }   /* at least start the picture again */
            }
            if (re == 1) { if (now < reAt) continue; (void)W8(0x1544, 2); re = 2; reAt = now + 4000; continue; }
            if (re == 2 && now >= reAt && !att) { Out("no power came, both roles again"); (void)W8(0x1544, 0x10); re = 0; noSwap = now + 60000; }
            if (g_mode) {
                int hr = g_pe.st == PE_HR_VBUS_OFF || g_pe.st == PE_HR_VBUS_ON, want;
                const char *old = port.why;
                if (hr && port_wants_power(&in)) want = g_vbus;              /* power cycle in progress, the PD part drives it */
                else want = port_step(&port, &in, now);
                if (port.why && port.why != old) Out("5 V rule: %s", port.why);
                if (want != (int)g_vbus && !(hr && port_wants_power(&in))) { Vbus((BOOLEAN)(want != 0)); if (want && !g_vbus) port.on = 0; }
                src = (BOOLEAN)(port_wants_power(&in) && (g_vbus || hr));
                isAtt = (BOOLEAN)(src || (in.ok && (in.misc & (MISC_ATTACHED | MISC_SOURCE)) == MISC_ATTACHED && (in.usbin & USBIN_PLUGIN)));
                if (!in.ok) { isAtt = att; src = attSrc; }
                if (isAtt != att || (att && src != attSrc)) {
                    if (att) { pe_detach(&g_pe); PdOn(FALSE); if (vconn) { Vconn(FALSE, 0); vconn = FALSE; } }
                    att = isAtt; attSrc = src; attAt = now;
                    if (re == 2 && att) re = 3;
                    else if (re == 3 && !att) { (void)W8(0x1544, 0x10); re = 0; }
                    if (att) {
                        g_flip = (UCHAR)((in.misc & MISC_CC2) != 0);
                        if (src && g_vconn && (in.src & 0x1F) == 0x04) { Vconn(TRUE, in.misc); vconn = TRUE; }
                        if (g_mode >= 2 && (src || g_sinkPd)) { PdOn(TRUE); pe_attach(&g_pe, src, Ms()); }
                    }
                }
            } else att = (BOOLEAN)(in.ok && (in.misc & MISC_ATTACHED));
        }
        if (g_pdOn) { PdPoll(); pe_tick(&g_pe, Ms()); if (g_pe.st == PE_NOPD) PdOn(FALSE); }
        if (g_pe.st == PE_READY && !g_pe.src && g_pe.contract) TellCharger(((g_pe.rdo >> 10) & 0x3FF) * 10); else if (g_pe.src || g_pe.st == PE_OFF || g_pe.st == PE_NOPD) TellCharger(0);
        if (InterlockedExchange(&g_resend, 0) && g_pins) Publish(FALSE);
        if (g_dirty && now >= nextSave && (!(g_pdOn && g_pe.st != PE_READY) || Ms() - attAt > 6000)) { SaveLog(); nextSave = now + 2000; }
    }
    pe_detach(&g_pe); PdOn(FALSE);
    if (vconn) Vconn(FALSE, 0);
    if (g_vbus) Vbus(FALSE);
    TellCharger(0);
    if (re) (void)W8(0x1544, 0x10);
    if (saved) { (void)Upd(0x1552, 0xFF, oldRp); (void)Upd(0x1153, 0xFF, oldCfg); (void)Upd(0x1152, 0xFF, oldLim); (void)Upd(0x1546, 0xFF, oldVc); if (oldMode & 7) (void)W8(0x1544, oldMode); }
    if (fast) (void)ExSetTimerResolution(10000, FALSE);
    Out("stopped"); SaveLog();
    PsTerminateSystemThread(STATUS_SUCCESS);
}

static const GUID g_displayState = { 0x6fe69556, 0x704a, 0x47a0, { 0x8f, 0x24, 0xc2, 0x8d, 0x93, 0x6f, 0xda, 0x47 } };
static NTSTATUS Display(LPCGUID g, PVOID v, ULONG l, PVOID c) { UNREFERENCED_PARAMETER(g); UNREFERENCED_PARAMETER(c); if (l == 4 && v) InterlockedExchange(&g_display, *(ULONG *)v != 0); return STATUS_SUCCESS; }
static VOID StopThread(VOID) { PVOID t = InterlockedExchangePointer(&g_thread, NULL); if (!t) return; KeSetEvent(&g_stop, 0, FALSE); KeWaitForSingleObject(t, Executive, KernelMode, FALSE, NULL); ObDereferenceObject(t); }
static VOID Cleanup(PDRIVER_OBJECT drv)
{
    StopThread();
    if (g_powerReg) PoUnregisterPowerSettingCallback(g_powerReg);
    if (g_cbReqReg) ExUnregisterCallback(g_cbReqReg);
    if (g_cbReq) ObDereferenceObject(g_cbReq);
    if (g_cb) ObDereferenceObject(g_cb);
    if (drv->DeviceObject) { IoUnregisterShutdownNotification(drv->DeviceObject); IoDeleteDevice(drv->DeviceObject); }
    DropEvent(); { UNICODE_STRING l = RTL_CONSTANT_STRING(L"\\DosDevices\\pipausbc"); IoDeleteSymbolicLink(&l); }
    if (g_gcc) MmUnmapIoSpace(g_gcc, 0x1000);
    if (g_dwc) MmUnmapIoSpace(g_dwc, 0x1000);
    if (g_core) MmUnmapIoSpace(g_core, CORE_SZ);
    if (g_obs) MmUnmapIoSpace(g_obs, OBS_SZ);
    if (g_cfg) MmUnmapIoSpace(g_cfg, 0x1000);
    if (g_chn) MmUnmapIoSpace(g_chn, CHN_SZ);
}
static NTSTATUS Shutdown(PDEVICE_OBJECT d, PIRP irp) { UNREFERENCED_PARAMETER(d); StopThread(); irp->IoStatus.Status = STATUS_SUCCESS; irp->IoStatus.Information = 0; IoCompleteRequest(irp, IO_NO_INCREMENT); return STATUS_SUCCESS; }
static VOID Unload(PDRIVER_OBJECT drv) { Cleanup(drv); }
static PUCHAR Map(ULONGLONG pa, SIZE_T n)
{ PHYSICAL_ADDRESS a; a.QuadPart = (LONGLONG)pa; return (PUCHAR)MmMapIoSpaceEx(a, n, PAGE_READWRITE | PAGE_NOCACHE); }

DRIVER_INITIALIZE DriverEntry;
NTSTATUS DriverEntry(PDRIVER_OBJECT drv, PUNICODE_STRING reg)
{
    PDEVICE_OBJECT dev = NULL; HANDLE h; NTSTATUS st; UNICODE_STRING n1 = RTL_CONSTANT_STRING(L"\\Callback\\WinShengDpAltMode"), n2 = RTL_CONSTANT_STRING(L"\\Callback\\WinShengDpAltModeReq"),
        dn = RTL_CONSTANT_STRING(L"\\Device\\pipausbc"), dl = RTL_CONSTANT_STRING(L"\\DosDevices\\pipausbc"); OBJECT_ATTRIBUTES oa;
    UNREFERENCED_PARAMETER(reg);
    ExInitializeFastMutex(&g_lock); (void)IoCreateSymbolicLink(&dl, &dn);
    g_mode = Param(L"Mode", 0); if (g_mode > 2) g_mode = 0; g_startMode = (NTSTATUS)g_mode;
    g_limit = Param(L"LimitMa", 1500); if (g_limit < 500) g_limit = 500; if (g_limit > 3000) g_limit = 3000; g_limit -= g_limit % 500;
    g_sinkPd = Param(L"SinkPd", 1); g_swap = Param(L"PowerSwap", 1); g_usb3 = Param(L"PcUsb3", 0); g_vconn = Param(L"Vconn", 1); g_publish = Param(L"Publish", 0);
    g_core = Map(0x0c440000, CORE_SZ); g_obs = Map(0x0e600000, OBS_SZ); g_cfg = Map(0x0c40a000, 0x1000); g_chn = Map(0x0c600000, CHN_SZ);
    if (!g_core || !g_obs || !g_cfg || !g_chn) { Cleanup(drv); return STATUS_INSUFFICIENT_RESOURCES; }
    st = IoCreateDevice(drv, 0, &dn, FILE_DEVICE_UNKNOWN, FILE_DEVICE_SECURE_OPEN, TRUE, &dev);
    if (!NT_SUCCESS(st)) { Cleanup(drv); return st; }
    drv->MajorFunction[IRP_MJ_SHUTDOWN] = Shutdown; drv->MajorFunction[IRP_MJ_CREATE] = drv->MajorFunction[IRP_MJ_CLOSE] = drv->MajorFunction[IRP_MJ_CLEANUP] = drv->MajorFunction[IRP_MJ_DEVICE_CONTROL] = Dispatch; drv->DriverUnload = Unload;
    (void)IoRegisterShutdownNotification(dev); dev->Flags &= ~DO_DEVICE_INITIALIZING;
    KeInitializeEvent(&g_stop, NotificationEvent, FALSE);
    if (g_publish) {
        InitializeObjectAttributes(&oa, &n1, OBJ_CASE_INSENSITIVE | OBJ_PERMANENT, NULL, NULL); if (!NT_SUCCESS(ExCreateCallback(&g_cb, &oa, TRUE, TRUE))) g_cb = NULL;
        InitializeObjectAttributes(&oa, &n2, OBJ_CASE_INSENSITIVE | OBJ_PERMANENT, NULL, NULL); if (!NT_SUCCESS(ExCreateCallback(&g_cbReq, &oa, TRUE, TRUE))) g_cbReq = NULL;
        if (g_cbReq) g_cbReqReg = ExRegisterCallback(g_cbReq, Resync, NULL);
    }
    (void)PoRegisterPowerSettingCallback(NULL, &g_displayState, Display, NULL, &g_powerReg);
    st = PsCreateSystemThread(&h, THREAD_ALL_ACCESS, NULL, NULL, NULL, Worker, NULL);
    if (!NT_SUCCESS(st)) { Cleanup(drv); return st; }
    ObReferenceObjectByHandle(h, THREAD_ALL_ACCESS, NULL, KernelMode, &g_thread, NULL); ZwClose(h);
    return STATUS_SUCCESS;
}
