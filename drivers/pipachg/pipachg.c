// pipachg.sys (pipa, 24 Dec 2026): raise the PM8150B USB input current limit at 5 V to what the source
// advertises. Nothing else set it under Windows, so the hardware default of 500 mA applied and the
// tablet drained while plugged in. Touches only USBIN ICL_CFG (0x1370) and CMD_ICL_OVERRIDE (0x1342):
// no voltage negotiation, no change to charge current, float voltage or JEITA (hardware keeps those).
// DrainTest=N (26 Dec): suspend USB input (USBIN_CMD_IL 0x1340) for N minutes so the tablet runs from
// its battery with the cable in. Ends on time, at 25 % battery, at 43 C, on DrainStop=1, shutdown,
// unload, and every driver start clears it.
// Services\pipachg\Parameters (re-read every 2 s): Enable (1), MaxMa (2000, range 500..3000).
// Above 2000 mA (28 Dec, up to 15 W; the stock device tree allows 3 A): only from a Type-C 3 A source, only
// between 15 C and 38 C, and never again before unplug once the source dropped at the higher limit.
// Log: \SystemRoot\pipa-chg.log
#include <ntddk.h>
#include <ntstrsafe.h>

#define SPMI_CORE     0x0c440000ull
#define SPMI_CORE_SZ  0x1100
#define SPMI_OBS      0x0e600000ull
#define SPMI_OBS_SZ   0x10000

typedef struct { PUCHAR core, obs; } CTX, *PBATT_CTX;
static ULONG RR(PUCHAR b, ULONG o) { return READ_REGISTER_ULONG((volatile ULONG *)(b + o)); }
static VOID  RW(PUCHAR b, ULONG o, ULONG v) { WRITE_REGISTER_ULONG((volatile ULONG *)(b + o), v); }

static PUCHAR MapPhys(ULONGLONG pa, SIZE_T len)
{
    PHYSICAL_ADDRESS a; a.QuadPart = (LONGLONG)pa;
    return (PUCHAR)MmMapIoSpaceEx(a, len, PAGE_READWRITE | PAGE_NOCACHE);
}

static LONG SpmiApid(PBATT_CTX c, USHORT ppid)
{
    ULONG n, v;
    for (n = 0; 0x900 + 4 * n < SPMI_CORE_SZ; n++) {
        v = RR(c->core, 0x900 + 4 * n);
        if (v && ((v >> 8) & 0xFFF) == ppid) return (LONG)n;
    }
    return -1;
}

static NTSTATUS SpmiRead(PBATT_CTX c, UCHAR sid, USHORT addr, UCHAR *buf, ULONG len)
{
    LONG apid = SpmiApid(c, (USHORT)((sid << 8) | (addr >> 8)));
    ULONG off, st = 0, i, d, t;
    if (apid < 0 || len < 1 || len > 4) return STATUS_NOT_FOUND;
    off = 0x80 * (ULONG)apid;
    RW(c->obs, off + 0x00, (15u << 27) | ((addr & 0xFFu) << 4) | (len - 1));
    for (t = 0; t < 1000; t++) { st = RR(c->obs, off + 0x08); if (st) break; KeStallExecutionProcessor(1); }
    if (!(st & 1) || (st & 0xE)) return STATUS_IO_DEVICE_ERROR;
    d = RR(c->obs, off + 0x18);
    for (i = 0; i < len; i++) buf[i] = (UCHAR)(d >> (8 * i));
    return STATUS_SUCCESS;
}

static CHAR g_log[16384];
static VOID Out(const char *fmt, ...)
{
    size_t u = strlen(g_log); va_list ap;
    if (u > sizeof(g_log) - 256) { u = 0; g_log[0] = 0; }
    va_start(ap, fmt);
    RtlStringCbVPrintfA(g_log + u, sizeof(g_log) - u, fmt, ap); va_end(ap);
}

/* pipausbc uses the same read channel: a value only counts when two reads agree (two-byte readings may move a little in between) */
static NTSTATUS Rd(PBATT_CTX c, UCHAR sid, USHORT a, UCHAR *b, ULONG len)
{
    ULONG r; NTSTATUS st = STATUS_IO_DEVICE_ERROR; UCHAR x[4] = { 0 }, y[4] = { 0 };
    for (r = 0; r < 8; r++) {
        if (r) KeStallExecutionProcessor(300);
        st = SpmiRead(c, sid, a, x, len); if (!NT_SUCCESS(st)) continue;
        st = SpmiRead(c, sid, a, y, len); if (!NT_SUCCESS(st)) continue;
        if (len == 2) { LONG d = (LONG)(SHORT)(x[1] << 8 | x[0]) - (LONG)(SHORT)(y[1] << 8 | y[0]); LONG m = a == 0x4009 ? 0 : a == 0x4288 ? 2 : 2048; if (d >= -m && d <= m) break; }   /* charge, degrees C, current or voltage */
        else if (RtlEqualMemory(x, y, len)) break;
        st = STATUS_IO_DEVICE_ERROR;
    }
    if (NT_SUCCESS(st)) RtlCopyMemory(b, y, len);
    return st;
}

#define SPMI_CFG      0x0c40a000ull
#define SPMI_CHN      0x0c600000ull
#define SPMI_CHN_SZ   0x02000000u
static PUCHAR g_cfg, g_chn;

static NTSTATUS SpmiWr(PBATT_CTX c, USHORT addr, UCHAR val)
{
    LONG apid = SpmiApid(c, (USHORT)((2 << 8) | (addr >> 8)));
    ULONG off, st = 0, t, owner;
    if (apid < 0) return STATUS_NOT_FOUND;
    owner = RR(g_cfg, 0x700 + 4 * (ULONG)apid) & 7;
    if (owner != 0) { Out("%04X owned by EE %lu, not written\r\n", addr, owner); return STATUS_ACCESS_DENIED; }
    off = 0x10000u * (ULONG)apid;
    if (off + 0x20 > SPMI_CHN_SZ) return STATUS_BUFFER_OVERFLOW;
    RW(g_chn, off + 0x10, val);
    KeMemoryBarrier();
    RW(g_chn, off + 0x00, (addr & 0xFFu) << 4);
    for (t = 0; t < 1000; t++) { st = RR(g_chn, off + 0x08); if (st & 1) break; KeStallExecutionProcessor(1); }
    st = ((st & 0xF) == 1) ? STATUS_SUCCESS : STATUS_IO_DEVICE_ERROR;
    if (!NT_SUCCESS(st)) Out("write %04X = %02X failed %08X\r\n", addr, val, st);
    return st;
}


static KEVENT g_stop;
static PVOID g_thread;
static CTX g_c;

static ULONG Param(PCWSTR name, ULONG def)
{
    UNICODE_STRING key = RTL_CONSTANT_STRING(L"\\Registry\\Machine\\SYSTEM\\CurrentControlSet\\Services\\pipachg\\Parameters"), v;
    OBJECT_ATTRIBUTES oa; HANDLE h; ULONG len = 0;
    UCHAR buf[sizeof(KEY_VALUE_PARTIAL_INFORMATION) + 8];
    PKEY_VALUE_PARTIAL_INFORMATION i = (PKEY_VALUE_PARTIAL_INFORMATION)buf;
    InitializeObjectAttributes(&oa, &key, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    if (!NT_SUCCESS(ZwOpenKey(&h, KEY_READ, &oa))) return def;
    RtlInitUnicodeString(&v, name);
    if (NT_SUCCESS(ZwQueryValueKey(h, &v, KeyValuePartialInformation, buf, sizeof(buf), &len)) && i->Type == REG_DWORD)
        def = *(ULONG UNALIGNED *)i->Data;
    ZwClose(h);
    return def;
}

static VOID ClearParam(PCWSTR name)
{
    UNICODE_STRING key = RTL_CONSTANT_STRING(L"\\Registry\\Machine\\SYSTEM\\CurrentControlSet\\Services\\pipachg\\Parameters"), v;
    OBJECT_ATTRIBUTES oa; HANDLE h; ULONG zero = 0;
    InitializeObjectAttributes(&oa, &key, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    if (!NT_SUCCESS(ZwOpenKey(&h, KEY_SET_VALUE, &oa))) return;
    RtlInitUnicodeString(&v, name);
    (void)ZwSetValueKey(h, &v, 0, REG_DWORD, &zero, sizeof(zero));
    ZwClose(h);
}

static BOOLEAN g_suspended;
static VOID UsbInput(BOOLEAN suspend)
{
    NTSTATUS st = SpmiWr(&g_c, 0x1340, suspend ? 1 : 0);
    if (NT_SUCCESS(st)) g_suspended = suspend;
    Out("usb input %s, status %08X\r\n", suspend ? "suspended (drain test)" : "restored", st);
}

static VOID WriteLog(VOID)
{
    UNICODE_STRING name = RTL_CONSTANT_STRING(L"\\SystemRoot\\pipa-chg.log");
    OBJECT_ATTRIBUTES oa; IO_STATUS_BLOCK io; HANDLE h;
    InitializeObjectAttributes(&oa, &name, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    if (NT_SUCCESS(ZwCreateFile(&h, FILE_GENERIC_WRITE, &oa, &io, NULL, FILE_ATTRIBUTE_NORMAL, FILE_SHARE_READ,
                                FILE_OVERWRITE_IF, FILE_SYNCHRONOUS_IO_NONALERT, NULL, 0))) {
        ZwWriteFile(h, NULL, NULL, NULL, &io, g_log, (ULONG)strlen(g_log), NULL, NULL);
        ZwClose(h);
    }
}

typedef struct { BOOLEAN held; UCHAR cfg0; ULONG ma; } STATE;

static VOID Release(STATE *s)
{
    if (!s->held) return;
    (void)SpmiWr(&g_c, 0x1342, 0);
    (void)SpmiWr(&g_c, 0x1370, s->cfg0);
    s->held = FALSE; s->ma = 0;
}

/* Power record: one line every 5 minutes, appended to \SystemRoot\pipa-power.log (kept across sleep). */
NTSYSAPI NTSTATUS NTAPI ZwQuerySystemInformation(ULONG Class, PVOID Info, ULONG Length, PULONG ReturnLength);
typedef struct { LARGE_INTEGER Idle, Kernel, User, Dpc, Interrupt; ULONG Count; } CPUPERF;

typedef struct { ULONGLONG start; LONGLONG sumMa; LONG n, minMa, maxMa; CPUPERF prev[8]; } WINDOW;

static VOID PowerSample(WINDOW *w, BOOLEAN plugged)
{
    UCHAR b[2] = { 0 }; CPUPERF now[8]; ULONG i, len = 0, soc = 0, mv = 0, busy = 0, ncpu;
    ULONGLONG t = KeQueryInterruptTime();
    CHAR line[200]; LARGE_INTEGER sys, local; TIME_FIELDS tf;
    UNICODE_STRING name = RTL_CONSTANT_STRING(L"\\SystemRoot\\pipa-power.log");
    OBJECT_ATTRIBUTES oa; IO_STATUS_BLOCK io; HANDLE h; size_t l = 0;

    if (NT_SUCCESS(Rd(&g_c, 2, 0x41A2, b, 2))) {
        LONG ma = (LONG)(((LONGLONG)(SHORT)(b[1] << 8 | b[0]) * 488281) / 1000000);
        if (!w->n || ma < w->minMa) w->minMa = ma;
        if (!w->n || ma > w->maxMa) w->maxMa = ma;
        w->sumMa += ma; w->n++;
    }
    if (w->start && t - w->start < 3000000000ull) return;        /* 5 minutes */
    if (NT_SUCCESS(Rd(&g_c, 2, 0x4009, b, 2))) {
        ULONG raw = b[0] < b[1] ? b[0] : b[1];
        soc = raw <= 1 ? 0 : ((raw - 1) * 1000 + 126) / 253;
    }
    if (NT_SUCCESS(Rd(&g_c, 2, 0x41A0, b, 2))) mv = (ULONG)(((ULONGLONG)(b[1] << 8 | b[0]) * 122070) / 1000000);
    if (NT_SUCCESS(ZwQuerySystemInformation(8, now, sizeof(now), &len))) {
        ncpu = len / sizeof(CPUPERF);
        for (i = 0; i < ncpu && i < 8; i++) {
            LONGLONG idle = now[i].Idle.QuadPart - w->prev[i].Idle.QuadPart;
            LONGLONG tot = now[i].Kernel.QuadPart - w->prev[i].Kernel.QuadPart + now[i].User.QuadPart - w->prev[i].User.QuadPart;
            if (tot > 0 && idle < tot) busy += (ULONG)(((tot - idle) * 1000) / tot);
            w->prev[i] = now[i];
        }
        if (ncpu) busy /= ncpu;
    }
    KeQuerySystemTime(&sys); ExSystemTimeToLocalTime(&sys, &local); RtlTimeToTimeFields(&local, &tf);
    (void)RtlStringCbPrintfA(line, sizeof(line),
        "%02d-%02d %02d:%02d:%02d soc %lu.%lu%% %lu mV avg %ld mA (min %ld max %ld, + = draining) samples %ld cpu busy %lu.%lu%% plugged %u window %llus\r\n",
        tf.Month, tf.Day, tf.Hour, tf.Minute, tf.Second, soc / 10, soc % 10, mv,
        w->n ? (LONG)(w->sumMa / w->n) : 0, w->minMa, w->maxMa, w->n, busy / 10, busy % 10, plugged,
        w->start ? (t - w->start) / 10000000ull : 0ull);
    (void)RtlStringCbLengthA(line, sizeof(line), &l);
    InitializeObjectAttributes(&oa, &name, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    if (NT_SUCCESS(ZwCreateFile(&h, FILE_APPEND_DATA | SYNCHRONIZE, &oa, &io, NULL, FILE_ATTRIBUTE_NORMAL, FILE_SHARE_READ,
                                FILE_OPEN_IF, FILE_SYNCHRONOUS_IO_NONALERT, NULL, 0))) {
        ZwWriteFile(h, NULL, NULL, NULL, &io, line, (ULONG)l, NULL, NULL);
        ZwClose(h);
    }
    w->start = t; w->sumMa = 0; w->n = 0; w->minMa = w->maxMa = 0;
}

static VOID Monitor(PVOID context)
{
    STATE s = { FALSE, 0x0A, 0 };
    ULONG plugged = 0, ticks = 0, drops = 0, raisedAt = 0, unplugged = 0;
    BOOLEAN hot = FALSE, warm = FALSE, noFast = FALSE;
    static WINDOW window;
    LARGE_INTEGER wait;
    UNREFERENCED_PARAMETER(context);
    wait.QuadPart = -20000000ll;
    Out("pipachg 5 started\r\n");
    UsbInput(FALSE);                 /* a drain test must never survive a driver restart */
    ClearParam(L"DrainTest"); ClearParam(L"DrainStop");
    for (;;) {
        UCHAR rt = 0, misc = 0, sink = 0, apsd = 0, cfg = 0, ovr = 0, b[2] = { 0 };
        ULONG want = 0, pd, max = Param(L"MaxMa", 2000);
        LONG temp = 0, ma = 0; BOOLEAN ok, changed = FALSE;

        if (KeWaitForSingleObject(&g_stop, Executive, KernelMode, FALSE, &wait) == STATUS_SUCCESS) break;
        ticks++;
        PowerSample(&window, plugged != 0);
        if (max < 500) max = 500;
        if (max > 3000) max = 3000;
        pd = Param(L"PdMa", 0);                                   /* the source's own limit, written by pipausbc */
        if (pd && pd < max) max = pd < 500 ? 500 : pd;
        ok = NT_SUCCESS(Rd(&g_c, 2, 0x1310, &rt, 1)) && NT_SUCCESS(Rd(&g_c, 2, 0x150B, &misc, 1)) &&
             NT_SUCCESS(Rd(&g_c, 2, 0x1506, &sink, 1)) && NT_SUCCESS(Rd(&g_c, 2, 0x1308, &apsd, 1)) &&
             NT_SUCCESS(Rd(&g_c, 2, 0x1370, &cfg, 1)) && NT_SUCCESS(Rd(&g_c, 2, 0x1342, &ovr, 1)) &&
             NT_SUCCESS(Rd(&g_c, 2, 0x4288, b, 2));
        if (!ok) continue;
        temp = (SHORT)(b[1] << 8 | b[0]);
        if (NT_SUCCESS(Rd(&g_c, 2, 0x41A2, b, 2)))
            ma = (LONG)(((LONGLONG)(SHORT)(b[1] << 8 | b[0]) * 488281) / 1000000);
        if (temp >= 43) hot = TRUE; else if (temp <= 40) hot = FALSE;
        if (temp >= 38 || temp < 15) warm = TRUE; else if (temp <= 35) warm = FALSE;

        {   /* drain test */
            static ULONGLONG until;
            ULONG mins = Param(L"DrainTest", 0), soc = 0;
            UCHAR m[2] = { 0 };
            if (NT_SUCCESS(Rd(&g_c, 2, 0x4009, m, 2))) {
                ULONG raw = m[0] < m[1] ? m[0] : m[1];
                soc = raw <= 1 ? 0 : ((raw - 1) * 1000 + 126) / 253;       /* 0.1 % */
            }
            if (mins) {
                ClearParam(L"DrainTest");
                if (mins > 480) mins = 480;
                if (soc > 300 && !hot) {
                    Release(&s);
                    UsbInput(TRUE);
                    until = KeQueryInterruptTime() + (ULONGLONG)mins * 600000000ull;
                    Out("drain test %lu min, battery %lu.%lu%%\r\n", mins, soc / 10, soc % 10);
                    WriteLog();
                } else {
                    Out("drain test refused, battery %lu.%lu%% hot %u\r\n", soc / 10, soc % 10, hot);
                    WriteLog();
                }
            }
            if (g_suspended) {
                if (KeQueryInterruptTime() >= until || soc < 250 || hot || Param(L"DrainStop", 0)) {
                    ClearParam(L"DrainStop");
                    UsbInput(FALSE);
                    Out("drain test ended, battery %lu.%lu%% %ld C\r\n", soc / 10, soc % 10, temp);
                    WriteLog();
                } else {
                    continue;        /* leave the input limit alone meanwhile */
                }
            }
        }

        if ((rt & 0x10) && !(misc & 0x40)) {
            plugged++; unplugged = 0;
        } else {
            if (plugged && s.held && ticks - raisedAt < 15) {            /* source gave up soon after */
                drops++;
                if (s.ma > 2000) { noFast = TRUE; Out("source dropped at %lu mA, staying at 2000\r\n", s.ma); }
            } else if (!plugged && !s.held && ++unplugged >= 5) {
                noFast = FALSE;                                          /* 10 s without a source: new one */
            }
            plugged = 0;
        }
        if (plugged >= 2 && !hot && drops < 3 && Param(L"Enable", 1)) {  /* 2 ticks: detection done */
            if (sink & 0x02) want = max;                                  /* Type-C Rp 3 A   */
            else if (sink & 0x04) want = 1500;                            /* Type-C Rp 1.5 A */
            else if (apsd & 0x0C) want = 1500;                            /* CDP or DCP      */
            if (pd >= 500 && want < max) want = max;                      /* a contract counts more than the CC pull-up or D+/D- */
            if (want > max) want = max;
            if (want > 2000 && (warm || noFast)) want = 2000;
            want -= want % 50;
        }
        if (s.held && ticks - raisedAt >= 30) drops = 0;
        if (want == 0) {
            if (s.held) { Release(&s); changed = TRUE; Out("released (plugged %u, temp %ld, drops %lu)\r\n", plugged != 0, temp, drops); }
        } else if (!s.held || cfg != want / 50 || !(ovr & 1)) {
            if (!s.held) s.cfg0 = (ovr & 1) ? 0x0A : cfg;
            if (NT_SUCCESS(SpmiWr(&g_c, 0x1370, (UCHAR)(want / 50))) && NT_SUCCESS(SpmiWr(&g_c, 0x1342, 1))) {
                s.held = TRUE; s.ma = want; raisedAt = ticks; changed = TRUE;
                Out("limit %lu mA (typec %02X apsd %02X)\r\n", want, sink, apsd);
            }
        }
        if (changed || ticks % 30 == 3) {
            Out("t=%lus plugged %u limit %lu mA battery %ld mA (+ = draining) %ld C\r\n",
                ticks * 2, plugged != 0, s.held ? s.ma : 500, ma, temp);
            WriteLog();
        }
    }
    Release(&s);
    if (g_suspended) UsbInput(FALSE);
    Out("stopped\r\n");
    WriteLog();
    PsTerminateSystemThread(STATUS_SUCCESS);
}

static VOID StopThread(VOID)
{
    if (!g_thread) return;
    KeSetEvent(&g_stop, 0, FALSE);
    KeWaitForSingleObject(g_thread, Executive, KernelMode, FALSE, NULL);
    ObDereferenceObject(g_thread);
    g_thread = NULL;
}

static NTSTATUS Shutdown(PDEVICE_OBJECT dev, PIRP irp)
{
    UNREFERENCED_PARAMETER(dev);
    StopThread();
    irp->IoStatus.Status = STATUS_SUCCESS;
    irp->IoStatus.Information = 0;
    IoCompleteRequest(irp, IO_NO_INCREMENT);
    return STATUS_SUCCESS;
}

static VOID Unload(PDRIVER_OBJECT drv)
{
    StopThread();
    if (drv->DeviceObject) { IoUnregisterShutdownNotification(drv->DeviceObject); IoDeleteDevice(drv->DeviceObject); }
    MmUnmapIoSpace(g_c.core, SPMI_CORE_SZ); MmUnmapIoSpace(g_c.obs, SPMI_OBS_SZ);
    MmUnmapIoSpace(g_cfg, 0x1000); MmUnmapIoSpace(g_chn, SPMI_CHN_SZ);
}

DRIVER_INITIALIZE DriverEntry;
NTSTATUS DriverEntry(PDRIVER_OBJECT drv, PUNICODE_STRING reg)
{
    PHYSICAL_ADDRESS pa; PDEVICE_OBJECT dev = NULL; HANDLE h; NTSTATUS st;
    UNREFERENCED_PARAMETER(reg);
    g_c.core = MapPhys(SPMI_CORE, SPMI_CORE_SZ); g_c.obs = MapPhys(SPMI_OBS, SPMI_OBS_SZ);
    pa.QuadPart = SPMI_CFG; g_cfg = (PUCHAR)MmMapIoSpaceEx(pa, 0x1000, PAGE_READWRITE | PAGE_NOCACHE);
    pa.QuadPart = SPMI_CHN; g_chn = (PUCHAR)MmMapIoSpaceEx(pa, SPMI_CHN_SZ, PAGE_READWRITE | PAGE_NOCACHE);
    if (!g_c.core || !g_c.obs || !g_cfg || !g_chn) return STATUS_INSUFFICIENT_RESOURCES;
    st = IoCreateDevice(drv, 0, NULL, FILE_DEVICE_UNKNOWN, FILE_DEVICE_SECURE_OPEN, FALSE, &dev);
    if (!NT_SUCCESS(st)) return st;
    drv->MajorFunction[IRP_MJ_SHUTDOWN] = Shutdown;
    drv->DriverUnload = Unload;
    (void)IoRegisterShutdownNotification(dev);
    dev->Flags &= ~DO_DEVICE_INITIALIZING;
    KeInitializeEvent(&g_stop, NotificationEvent, FALSE);
    st = PsCreateSystemThread(&h, THREAD_ALL_ACCESS, NULL, NULL, NULL, Monitor, NULL);
    if (!NT_SUCCESS(st)) return st;
    ObReferenceObjectByHandle(h, THREAD_ALL_ACCESS, NULL, KernelMode, &g_thread, NULL);
    ZwClose(h);
    return STATUS_SUCCESS;
}
