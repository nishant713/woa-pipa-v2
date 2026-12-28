// pipa: safety net for sleep tests. Arms the PM8150 PMIC watchdog (PON 0x854..0x858, as in Qualcomm's
// qpnp-power-on.c): if Windows stops petting it for S1+S2 seconds the PMIC does a hard reset, so a
// tablet that hangs while asleep restarts by itself. Demand start only; "sc stop pipawd" disarms.
// Parameters\Seconds (default 90, 30..120) = S1; S2 = 10 s. Log \SystemRoot\pipa-wd.log.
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
    LONG apid = SpmiApid(c, (USHORT)((0 << 8) | (addr >> 8)));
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
static ULONG g_secs = 90;

static VOID Flush(VOID)
{
    UNICODE_STRING n; OBJECT_ATTRIBUTES oa; IO_STATUS_BLOCK io; HANDLE h; size_t len = strlen(g_log);
    LARGE_INTEGER t, l; TIME_FIELDS f; CHAR ts[32]; size_t tl = 0;
    RtlInitUnicodeString(&n, L"\\SystemRoot\\pipa-wd.log");
    InitializeObjectAttributes(&oa, &n, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    if (len && NT_SUCCESS(ZwCreateFile(&h, FILE_APPEND_DATA | SYNCHRONIZE, &oa, &io, NULL, FILE_ATTRIBUTE_NORMAL,
            FILE_SHARE_READ, FILE_OPEN_IF, FILE_SYNCHRONOUS_IO_NONALERT | FILE_WRITE_THROUGH, NULL, 0))) {
        KeQuerySystemTimePrecise(&t); ExSystemTimeToLocalTime(&t, &l); RtlTimeToTimeFields(&l, &f);
        RtlStringCbPrintfA(ts, sizeof(ts), "%02d-%02d %02d:%02d:%02d ", f.Month, f.Day, f.Hour, f.Minute, f.Second);
        RtlStringCbLengthA(ts, sizeof(ts), &tl);
        ZwWriteFile(h, NULL, NULL, NULL, &io, ts, (ULONG)tl, NULL, NULL);
        ZwWriteFile(h, NULL, NULL, NULL, &io, g_log, (ULONG)len, NULL, NULL);
        ZwClose(h);
    }
    g_log[0] = 0;
}

static VOID Dump(const char *tag)
{
    UCHAR a[4] = { 0 }, b[4] = { 0 };
    Rd(&g_c, 0, 0x854, a, 4); Rd(&g_c, 0, 0x8C0, b, 4);
    Out("%s wd S1=%02X S2=%02X ctl=%02X en=%02X  reasons c0..c3=%02X %02X %02X %02X\r\n", tag, a[0], a[1], a[2], a[3], b[0], b[1], b[2], b[3]);
}

static NTSTATUS Arm(BOOLEAN on)
{
    NTSTATUS st = SpmiWr(&g_c, 0x857, 0x00);
    KeStallExecutionProcessor(500);
    if (!on || !NT_SUCCESS(st)) return st;
    if (!NT_SUCCESS(st = SpmiWr(&g_c, 0x854, (UCHAR)g_secs)) || !NT_SUCCESS(st = SpmiWr(&g_c, 0x855, 10)) ||
        !NT_SUCCESS(st = SpmiWr(&g_c, 0x856, 0x07)) ||              /* hard reset */
        !NT_SUCCESS(st = SpmiWr(&g_c, 0x858, 0x01))) return st;
    KeStallExecutionProcessor(500);
    return SpmiWr(&g_c, 0x857, 0x80);
}

static VOID Pet(PVOID ctx)
{
    LARGE_INTEGER w; ULONG n = 0, bad = 0;
    UNREFERENCED_PARAMETER(ctx);
    w.QuadPart = -100000000ll;                                       /* 10 s */
    while (KeWaitForSingleObject(&g_stop, Executive, KernelMode, FALSE, &w) == STATUS_TIMEOUT) {
        if (!NT_SUCCESS(SpmiWr(&g_c, 0x858, 0x01))) bad++;
        if (++n % 30 == 0) { Out("pet %lu failed %lu\r\n", n, bad); Flush(); }
    }
    Arm(FALSE);
    Dump("disarmed"); Flush();
    PsTerminateSystemThread(STATUS_SUCCESS);
}

static VOID Unmap(VOID)
{
    if (g_c.core) MmUnmapIoSpace(g_c.core, SPMI_CORE_SZ);
    if (g_c.obs) MmUnmapIoSpace(g_c.obs, SPMI_OBS_SZ);
    if (g_cfg) MmUnmapIoSpace(g_cfg, 0x1000);
    if (g_chn) MmUnmapIoSpace(g_chn, SPMI_CHN_SZ);
}
static VOID StopThread(VOID)
{
    if (!g_thread) return;
    KeSetEvent(&g_stop, 0, FALSE);
    KeWaitForSingleObject(g_thread, Executive, KernelMode, FALSE, NULL);
    ObDereferenceObject(g_thread); g_thread = NULL;
}
static NTSTATUS Shutdown(PDEVICE_OBJECT dev, PIRP irp)
{
    UNREFERENCED_PARAMETER(dev);
    StopThread();
    irp->IoStatus.Status = STATUS_SUCCESS; irp->IoStatus.Information = 0;
    IoCompleteRequest(irp, IO_NO_INCREMENT);
    return STATUS_SUCCESS;
}
static VOID Unload(PDRIVER_OBJECT drv)
{
    StopThread();
    if (drv->DeviceObject) { IoUnregisterShutdownNotification(drv->DeviceObject); IoDeleteDevice(drv->DeviceObject); }
    Unmap();
}

NTSTATUS DriverEntry(PDRIVER_OBJECT drv, PUNICODE_STRING reg)
{
    PHYSICAL_ADDRESS pa; PDEVICE_OBJECT dev = NULL; HANDLE h; NTSTATUS st;
    RTL_QUERY_REGISTRY_TABLE q[2] = { 0 }; WCHAR path[200]; ULONG def = 90;
    RtlStringCbPrintfW(path, sizeof(path), L"%wZ\\Parameters", reg);
    q[0].Flags = RTL_QUERY_REGISTRY_DIRECT | RTL_QUERY_REGISTRY_TYPECHECK; q[0].Name = L"Seconds";
    q[0].EntryContext = &g_secs; q[0].DefaultType = (REG_DWORD << RTL_QUERY_REGISTRY_TYPECHECK_SHIFT) | REG_DWORD;
    q[0].DefaultData = &def; q[0].DefaultLength = 4;
    (void)RtlQueryRegistryValues(RTL_REGISTRY_ABSOLUTE, path, q, NULL, NULL);
    if (g_secs < 30 || g_secs > 120) g_secs = 90;

    g_c.core = MapPhys(SPMI_CORE, SPMI_CORE_SZ); g_c.obs = MapPhys(SPMI_OBS, SPMI_OBS_SZ);
    pa.QuadPart = SPMI_CFG; g_cfg = (PUCHAR)MmMapIoSpaceEx(pa, 0x1000, PAGE_READWRITE | PAGE_NOCACHE);
    pa.QuadPart = SPMI_CHN; g_chn = (PUCHAR)MmMapIoSpaceEx(pa, SPMI_CHN_SZ, PAGE_READWRITE | PAGE_NOCACHE);
    if (!g_c.core || !g_c.obs || !g_cfg || !g_chn) { Unmap(); return STATUS_INSUFFICIENT_RESOURCES; }
    Dump("before");
    st = Arm(TRUE);
    Out("arm %08X\r\n", st);
    Dump("after"); Flush();
    if (!NT_SUCCESS(st)) { Arm(FALSE); Unmap(); return st; }
    st = IoCreateDevice(drv, 0, NULL, FILE_DEVICE_UNKNOWN, FILE_DEVICE_SECURE_OPEN, FALSE, &dev);
    if (NT_SUCCESS(st)) {
        drv->MajorFunction[IRP_MJ_SHUTDOWN] = Shutdown;
        (void)IoRegisterShutdownNotification(dev);
        dev->Flags &= ~DO_DEVICE_INITIALIZING;
        KeInitializeEvent(&g_stop, NotificationEvent, FALSE);
        st = PsCreateSystemThread(&h, THREAD_ALL_ACCESS, NULL, NULL, NULL, Pet, NULL);
    }
    if (!NT_SUCCESS(st)) {
        Arm(FALSE);
        if (dev) { IoUnregisterShutdownNotification(dev); IoDeleteDevice(dev); }
        Unmap(); return st;
    }
    ObReferenceObjectByHandle(h, THREAD_ALL_ACCESS, NULL, KernelMode, &g_thread, NULL);
    ZwClose(h);
    drv->DriverUnload = Unload;
    return STATUS_SUCCESS;
}
