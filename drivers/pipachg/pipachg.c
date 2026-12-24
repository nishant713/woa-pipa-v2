// pipachg.sys (pipa, 24 Dec 2026): raise the PM8150B USB input current limit at 5 V to what the source
// advertises. Nothing else set it under Windows, so the hardware default of 500 mA applied and the
// tablet drained while plugged in. Touches only USBIN ICL_CFG (0x1370) and CMD_ICL_OVERRIDE (0x1342):
// no voltage negotiation, no change to charge current, float voltage or JEITA (hardware keeps those).
// Services\pipachg\Parameters (re-read every 2 s): Enable (1), MaxMa (2000, range 500..2500).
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

static NTSTATUS Rd(PBATT_CTX c, UCHAR sid, USHORT a, UCHAR *b, ULONG len)
{
    ULONG r; NTSTATUS st = STATUS_IO_DEVICE_ERROR;
    for (r = 0; r < 8 && !NT_SUCCESS(st); r++) { if (r) KeStallExecutionProcessor(300); st = SpmiRead(c, sid, a, b, len); }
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

static VOID Monitor(PVOID context)
{
    STATE s = { FALSE, 0x0A, 0 };
    ULONG plugged = 0, ticks = 0, drops = 0, raisedAt = 0;
    BOOLEAN hot = FALSE;
    LARGE_INTEGER wait;
    UNREFERENCED_PARAMETER(context);
    wait.QuadPart = -20000000ll;
    Out("pipachg 1 started\r\n");
    for (;;) {
        UCHAR rt = 0, misc = 0, sink = 0, apsd = 0, cfg = 0, ovr = 0, b[2] = { 0 };
        ULONG want = 0, max = Param(L"MaxMa", 2000);
        LONG temp = 0, ma = 0; BOOLEAN ok, changed = FALSE;

        if (KeWaitForSingleObject(&g_stop, Executive, KernelMode, FALSE, &wait) == STATUS_SUCCESS) break;
        ticks++;
        if (max < 500) max = 500;
        if (max > 2500) max = 2500;
        ok = NT_SUCCESS(Rd(&g_c, 2, 0x1310, &rt, 1)) && NT_SUCCESS(Rd(&g_c, 2, 0x150B, &misc, 1)) &&
             NT_SUCCESS(Rd(&g_c, 2, 0x1506, &sink, 1)) && NT_SUCCESS(Rd(&g_c, 2, 0x1308, &apsd, 1)) &&
             NT_SUCCESS(Rd(&g_c, 2, 0x1370, &cfg, 1)) && NT_SUCCESS(Rd(&g_c, 2, 0x1342, &ovr, 1)) &&
             NT_SUCCESS(Rd(&g_c, 2, 0x4288, b, 2));
        if (!ok) continue;
        temp = (SHORT)(b[1] << 8 | b[0]);
        if (NT_SUCCESS(Rd(&g_c, 2, 0x41A2, b, 2)))
            ma = (LONG)(((LONGLONG)(SHORT)(b[1] << 8 | b[0]) * 488281) / 1000000);
        if (temp >= 43) hot = TRUE; else if (temp <= 40) hot = FALSE;

        if ((rt & 0x10) && !(misc & 0x40)) {
            plugged++;
        } else {
            if (plugged && s.held && ticks - raisedAt < 15) drops++;     /* source gave up soon after */
            plugged = 0;
        }
        if (plugged >= 2 && !hot && drops < 3 && Param(L"Enable", 1)) {  /* 2 ticks: detection done */
            if (sink & 0x02) want = max;                                  /* Type-C Rp 3 A   */
            else if (sink & 0x04) want = 1500;                            /* Type-C Rp 1.5 A */
            else if (apsd & 0x0C) want = 1500;                            /* CDP or DCP      */
            if (want > max) want = max;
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
