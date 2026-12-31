// pipatorch.sys (pipa, 31 Dec 2026): rear flash LED as a flashlight. PM8150L flash module (SPMI SID 5, 0xD300), first LED channel
// (Linux pipa: led-sources = <1>). Register use as Linux leds-qcom-flash.c (3-channel MVFLASH); idea from lgs3137's elish-torch.
// \\.\PipaTorch, IOCTL 0x222000: in = ULONG mA (0 = off, 0xFFFFFFFF = toggle, none = only report), out = ULONG mA now, UCHAR regs[8].
// At most 200 mA (device tree: 300). Goes off by itself after 10 minutes, at shutdown and at unload. Touches nothing until asked.
#include <ntddk.h>

#define CORE_PA 0x0c440000ull
#define CORE_SZ 0x1100
#define CFG_PA  0x0c40a000ull
#define OBS_PA  0x0e600000ull
#define OBS_SZ  0x10000
#define CHN_PA  0x0c600000ull
#define SID     5
#define BASE    0xD300
#define R_TYPE   0x04
#define R_STATUS 0x08
#define R_TIMER  0x40
#define R_ITARG  0x43
#define R_MOD_EN 0x46
#define R_IRES   0x47
#define R_STROBE 0x49
#define R_CH_EN  0x4C
#define MAX_MA     200
#define DEFAULT_MA 100
#define AUTO_OFF_MIN 10

static PUCHAR g_obs, g_chn;     // the flash module's own observer / write channel only
static KSPIN_LOCK g_lock;
static KTIMER g_timer;
static KDPC g_dpc;
static UNICODE_STRING g_name = RTL_CONSTANT_STRING(L"\\Device\\PipaTorch"), g_link = RTL_CONSTANT_STRING(L"\\DosDevices\\PipaTorch");

static ULONG RR(PUCHAR b, ULONG o) { return READ_REGISTER_ULONG((volatile ULONG *)(b + o)); }
static VOID  RW(PUCHAR b, ULONG o, ULONG v) { WRITE_REGISTER_ULONG((volatile ULONG *)(b + o), v); }
static PUCHAR Map(ULONGLONG pa, SIZE_T len)
{
    PHYSICAL_ADDRESS a; a.QuadPart = (LONGLONG)pa;
    return (PUCHAR)MmMapIoSpaceEx(a, len, PAGE_READWRITE | PAGE_NOCACHE);
}

static NTSTATUS Rd(ULONG reg, UCHAR *v)
{
    ULONG r, t, st = 0;
    for (r = 0; r < 4; r++) {
        RW(g_obs, 0, (15u << 27) | (reg << 4));
        for (t = 0; t < 1000; t++) { st = RR(g_obs, 8); if (st) break; KeStallExecutionProcessor(1); }
        if ((st & 0xF) == 1) { *v = (UCHAR)RR(g_obs, 0x18); return STATUS_SUCCESS; }
    }
    return STATUS_IO_DEVICE_ERROR;
}

static NTSTATUS Wr(ULONG reg, UCHAR v)
{
    ULONG t, st = 0;
    RW(g_chn, 0x10, v);
    KeMemoryBarrier();
    RW(g_chn, 0, reg << 4);
    for (t = 0; t < 1000; t++) { st = RR(g_chn, 8); if (st) break; KeStallExecutionProcessor(1); }
    return (st & 0xF) == 1 ? STATUS_SUCCESS : STATUS_IO_DEVICE_ERROR;
}

static NTSTATUS Upd(ULONG reg, UCHAR mask, UCHAR v)
{
    UCHAR c; NTSTATUS st = Rd(reg, &c);
    if (NT_SUCCESS(st) && ((c ^ v) & mask)) st = Wr(reg, (UCHAR)((c & ~mask) | (v & mask)));
    return st;
}

static NTSTATUS Off(VOID)      // every step is tried, the first error is reported
{
    NTSTATUS a = Upd(R_CH_EN, 1, 0), b = Wr(R_STROBE, 1), c = Upd(R_MOD_EN, 0x80, 0);
    return !NT_SUCCESS(a) ? a : !NT_SUCCESS(b) ? b : c;
}

static NTSTATUS Set(ULONG ma)
{
    NTSTATUS st = Off();
    if (!NT_SUCCESS(st) || !ma) return st;
    if (ma < 5) ma = 5;
    if (ma > MAX_MA) ma = MAX_MA;
    if (NT_SUCCESS(st = Wr(R_TIMER, 0)) &&                       // no strobe timer: steady light
        NT_SUCCESS(st = Wr(R_ITARG, (UCHAR)(ma / 5 - 1))) &&     // 5 mA steps
        NT_SUCCESS(st = Upd(R_IRES, 3, 3)) &&
        NT_SUCCESS(st = Upd(R_MOD_EN, 0x80, 0x80)) &&
        NT_SUCCESS(st = Wr(R_STROBE, 1)))                        // software strobe off, level, active high: torch
        st = Upd(R_CH_EN, 1, 1);
    if (!NT_SUCCESS(st)) (void)Off();
    return st;
}

static ULONG Now(UCHAR *r)
{
    static const UCHAR a[8] = { R_TYPE, R_TYPE + 1, R_STATUS, R_ITARG, R_MOD_EN, R_IRES, R_STROBE, R_CH_EN };
    ULONG i;
    for (i = 0; i < 8; i++) if (!NT_SUCCESS(Rd(a[i], &r[i]))) r[i] = 0xEE;
    return (r[4] & 0x80) && (r[7] & 1) && r[7] != 0xEE ? ((r[3] & 0x7F) + 1u) * 5 : 0;
}

static KDEFERRED_ROUTINE AutoOff;
static VOID AutoOff(PKDPC d, PVOID a, PVOID b, PVOID c)
{
    UNREFERENCED_PARAMETER(d); UNREFERENCED_PARAMETER(a); UNREFERENCED_PARAMETER(b); UNREFERENCED_PARAMETER(c);
    KeAcquireSpinLockAtDpcLevel(&g_lock); (void)Off(); KeReleaseSpinLockFromDpcLevel(&g_lock);
}

static VOID OffNow(VOID)
{
    KIRQL q; UCHAR r[8];
    KeCancelTimer(&g_timer); KeFlushQueuedDpcs();
    KeAcquireSpinLock(&g_lock, &q); if (Now(r)) (void)Off(); KeReleaseSpinLock(&g_lock, q);
}

static NTSTATUS Dispatch(PDEVICE_OBJECT dev, PIRP irp)
{
    PIO_STACK_LOCATION s = IoGetCurrentIrpStackLocation(irp); NTSTATUS st = STATUS_SUCCESS; ULONG_PTR info = 0;
    UNREFERENCED_PARAMETER(dev);
    if (s->MajorFunction == IRP_MJ_SHUTDOWN) OffNow();
    else if (s->MajorFunction == IRP_MJ_DEVICE_CONTROL) {
        ULONG *b = (ULONG *)irp->AssociatedIrp.SystemBuffer, in = s->Parameters.DeviceIoControl.InputBufferLength, want, now;
        UCHAR r[8]; KIRQL q; LARGE_INTEGER due;
        if (s->Parameters.DeviceIoControl.IoControlCode != 0x222000) st = STATUS_INVALID_DEVICE_REQUEST;
        else if (s->Parameters.DeviceIoControl.OutputBufferLength < 12) st = STATUS_BUFFER_TOO_SMALL;
        else {
            KeAcquireSpinLock(&g_lock, &q);
            now = Now(r);
            if (in >= 4) {
                want = *b == 0xFFFFFFFF ? (now ? 0 : DEFAULT_MA) : *b;
                KeCancelTimer(&g_timer);
                st = Set(want);
                now = Now(r);
                if (now) { due.QuadPart = -(LONGLONG)AUTO_OFF_MIN * 60 * 10000000; KeSetTimer(&g_timer, due, &g_dpc); }
            }
            KeReleaseSpinLock(&g_lock, q);
            if (NT_SUCCESS(st)) { b[0] = now; RtlCopyMemory(b + 1, r, 8); info = 12; }
        }
    }
    irp->IoStatus.Status = st; irp->IoStatus.Information = info;
    IoCompleteRequest(irp, IO_NO_INCREMENT);
    return st;
}

static VOID Unload(PDRIVER_OBJECT drv)
{
    IoDeleteSymbolicLink(&g_link);
    OffNow();
    IoUnregisterShutdownNotification(drv->DeviceObject);
    IoDeleteDevice(drv->DeviceObject);
    MmUnmapIoSpace(g_obs, 0x80); MmUnmapIoSpace(g_chn, 0x1000);
}

DRIVER_INITIALIZE DriverEntry;
NTSTATUS DriverEntry(PDRIVER_OBJECT drv, PUNICODE_STRING reg)
{
    PUCHAR core, cfg; PDEVICE_OBJECT dev = NULL; NTSTATUS st; ULONG n, apid = ~0u, owner = 7; UCHAR type = 0, sub = 0;
    UNREFERENCED_PARAMETER(reg);
    core = Map(CORE_PA, CORE_SZ); cfg = Map(CFG_PA, 0x1000);
    if (core && cfg) {
        for (n = 0; 0x900 + 4 * n < CORE_SZ; n++) {
            ULONG v = RR(core, 0x900 + 4 * n);
            if (v && ((v >> 8) & 0xFFF) == ((SID << 8) | (BASE >> 8))) { apid = n; break; }
        }
        if (apid != ~0u && 0x700 + 4 * apid < 0x1000) owner = RR(cfg, 0x700 + 4 * apid) & 7;
    }
    if (core) MmUnmapIoSpace(core, CORE_SZ);
    if (cfg) MmUnmapIoSpace(cfg, 0x1000);
    if (apid == ~0u || 0x80 * apid + 0x80 > OBS_SZ) return STATUS_NOT_FOUND;
    if (owner) return STATUS_ACCESS_DENIED;                      // written by another processor: hands off
    g_obs = Map(OBS_PA + 0x80 * apid, 0x80);
    g_chn = Map(CHN_PA + 0x10000ull * apid, 0x1000);
    st = STATUS_INSUFFICIENT_RESOURCES;
    if (!g_obs || !g_chn) goto fail;
    st = STATUS_NO_SUCH_DEVICE;
    if (!NT_SUCCESS(Rd(R_TYPE, &type)) || !NT_SUCCESS(Rd(R_TYPE + 1, &sub)) || type != 0x18 || sub != 0x04) goto fail;
    KeInitializeSpinLock(&g_lock); KeInitializeTimer(&g_timer); KeInitializeDpc(&g_dpc, AutoOff, NULL);
    st = IoCreateDevice(drv, 0, &g_name, FILE_DEVICE_UNKNOWN, FILE_DEVICE_SECURE_OPEN, FALSE, &dev);
    if (!NT_SUCCESS(st)) goto fail;
    st = IoCreateSymbolicLink(&g_link, &g_name);
    if (!NT_SUCCESS(st)) { IoDeleteDevice(dev); goto fail; }
    drv->MajorFunction[IRP_MJ_CREATE] = drv->MajorFunction[IRP_MJ_CLOSE] = Dispatch;
    drv->MajorFunction[IRP_MJ_DEVICE_CONTROL] = drv->MajorFunction[IRP_MJ_SHUTDOWN] = Dispatch;
    drv->DriverUnload = Unload;
    (void)IoRegisterShutdownNotification(dev);
    dev->Flags &= ~DO_DEVICE_INITIALIZING;
    return STATUS_SUCCESS;
fail:
    if (g_obs) MmUnmapIoSpace(g_obs, 0x80);
    if (g_chn) MmUnmapIoSpace(g_chn, 0x1000);
    return st;
}
