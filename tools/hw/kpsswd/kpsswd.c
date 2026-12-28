// pipa: safety net for sleep tests. Arms the application processor's own watchdog (KPSS WDT, stock DTB
// qcom,msm-watchdog @17c10000, 32765 Hz): if Windows stops petting it, the chip resets by itself.
// Demand start only; "sc stop kpsswd" or a normal shutdown disarms it, and a reset leaves it off.
// Parameters\Seconds (default 28, 15..28; the registers hold 20 bits = 32 s) = time without a pet until the reset.
// Parameters\MaxPets (one-shot, cleared before use): stop petting after that many, to test the reset.
// Log \SystemRoot\pipa-wd.log.
#include <ntddk.h>
#include <ntstrsafe.h>
#define WDT_PA   0x17c10000ull
#define WDT_RST  0x04
#define WDT_EN   0x08
#define WDT_STS  0x0C
#define WDT_BARK 0x10
#define WDT_BITE 0x14
#define WDT_HZ   32765u

static PUCHAR g_w;
static KEVENT g_stop;
static PVOID g_thread;
static ULONG g_secs = 28, g_max;
static ULONG RR(ULONG o) { return READ_REGISTER_ULONG((volatile ULONG *)(g_w + o)); }
static VOID  RW(ULONG o, ULONG v) { WRITE_REGISTER_ULONG((volatile ULONG *)(g_w + o), v); KeMemoryBarrier(); }

static VOID Log(const char *fmt, ...)
{
    UNICODE_STRING n; OBJECT_ATTRIBUTES oa; IO_STATUS_BLOCK io; HANDLE h; size_t len = 0;
    LARGE_INTEGER t, l; TIME_FIELDS f; CHAR b[256]; va_list ap;
    KeQuerySystemTimePrecise(&t); ExSystemTimeToLocalTime(&t, &l); RtlTimeToTimeFields(&l, &f);
    RtlStringCbPrintfA(b, sizeof(b), "%02d-%02d %02d:%02d:%02d kpsswd ", f.Month, f.Day, f.Hour, f.Minute, f.Second);
    RtlStringCbLengthA(b, sizeof(b), &len);
    va_start(ap, fmt); RtlStringCbVPrintfA(b + len, sizeof(b) - len, fmt, ap); va_end(ap);
    RtlStringCbLengthA(b, sizeof(b), &len);
    RtlInitUnicodeString(&n, L"\\SystemRoot\\pipa-wd.log");
    InitializeObjectAttributes(&oa, &n, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    if (NT_SUCCESS(ZwCreateFile(&h, FILE_APPEND_DATA | SYNCHRONIZE, &oa, &io, NULL, FILE_ATTRIBUTE_NORMAL,
            FILE_SHARE_READ, FILE_OPEN_IF, FILE_SYNCHRONOUS_IO_NONALERT | FILE_WRITE_THROUGH, NULL, 0))) {
        ZwWriteFile(h, NULL, NULL, NULL, &io, b, (ULONG)len, NULL, NULL);
        ZwClose(h);
    }
}

static VOID Pet(PVOID ctx)
{
    LARGE_INTEGER w; ULONG n = 0;
    UNREFERENCED_PARAMETER(ctx);
    KeSetPriorityThread(KeGetCurrentThread(), LOW_REALTIME_PRIORITY);
    w.QuadPart = -70000000ll;                       /* 7 s */
    while (KeWaitForSingleObject(&g_stop, Executive, KernelMode, FALSE, &w) == STATUS_TIMEOUT) {
        if (g_max && n >= g_max) {
            if (n++ == g_max) Log("test: petting stopped, reset expected in %lu s\r\n", g_secs);
            if (n < 40) { Log("test: sts=%lx count=%lu\r\n", RR(WDT_STS), (RR(WDT_STS) >> 1) & 0xFFFFF); n++; }
            continue;
        }
        if (n < 3 || n % 200 == 0) Log("pet %lu sts=%lx count=%lu\r\n", n, RR(WDT_STS), (RR(WDT_STS) >> 1) & 0xFFFFF);
        RW(WDT_RST, 1);
        n++;
    }
    RW(WDT_EN, 0); RW(WDT_RST, 1);
    Log("disarmed after %lu pets, en=%lx sts=%lx\r\n", n, RR(WDT_EN), RR(WDT_STS));
    PsTerminateSystemThread(STATUS_SUCCESS);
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
    MmUnmapIoSpace(g_w, 0x1000);
}

static ULONG Param(HANDLE k, PCWSTR name, ULONG def)
{
    UNICODE_STRING v; UCHAR b[sizeof(KEY_VALUE_PARTIAL_INFORMATION) + 8]; ULONG n;
    RtlInitUnicodeString(&v, name);
    if (!NT_SUCCESS(ZwQueryValueKey(k, &v, KeyValuePartialInformation, b, sizeof(b), &n)) ||
        ((PKEY_VALUE_PARTIAL_INFORMATION)b)->Type != REG_DWORD) return def;
    return *(ULONG UNALIGNED *)((PKEY_VALUE_PARTIAL_INFORMATION)b)->Data;
}

NTSTATUS DriverEntry(PDRIVER_OBJECT drv, PUNICODE_STRING reg)
{
    PHYSICAL_ADDRESS pa; PDEVICE_OBJECT dev = NULL; HANDLE h, k = NULL, p = NULL; NTSTATUS st;
    UNICODE_STRING n; OBJECT_ATTRIBUTES oa; ULONG zero = 0;

    InitializeObjectAttributes(&oa, reg, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    if (NT_SUCCESS(ZwOpenKey(&k, KEY_READ, &oa))) {
        RtlInitUnicodeString(&n, L"Parameters");
        InitializeObjectAttributes(&oa, &n, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, k, NULL);
        if (NT_SUCCESS(ZwOpenKey(&p, KEY_READ | KEY_WRITE, &oa))) {
            g_secs = Param(p, L"Seconds", 28);
            g_max = Param(p, L"MaxPets", 0);
            RtlInitUnicodeString(&n, L"MaxPets");
            if (g_max && (!NT_SUCCESS(ZwSetValueKey(p, &n, 0, REG_DWORD, &zero, sizeof(zero))) || !NT_SUCCESS(ZwFlushKey(p))))
                g_max = 0;                          /* never a test that would repeat */
            ZwClose(p);
        }
        ZwClose(k);
    }
    if (g_secs < 15 || g_secs > 28) g_secs = 28;

    pa.QuadPart = WDT_PA;
    g_w = (PUCHAR)MmMapIoSpaceEx(pa, 0x1000, PAGE_READWRITE | PAGE_NOCACHE);
    if (!g_w) return STATUS_INSUFFICIENT_RESOURCES;
    Log("before en=%lx sts=%lx bark=%lx bite=%lx\r\n", RR(WDT_EN), RR(WDT_STS), RR(WDT_BARK), RR(WDT_BITE));
    if (RR(WDT_EN) & 1) {                           /* somebody else runs it: hands off */
        Log("already running, left alone\r\n");
        MmUnmapIoSpace(g_w, 0x1000);
        return STATUS_DEVICE_BUSY;
    }
    st = IoCreateDevice(drv, 0, NULL, FILE_DEVICE_UNKNOWN, FILE_DEVICE_SECURE_OPEN, FALSE, &dev);
    if (!NT_SUCCESS(st)) { MmUnmapIoSpace(g_w, 0x1000); return st; }
    drv->MajorFunction[IRP_MJ_SHUTDOWN] = Shutdown;
    drv->DriverUnload = Unload;
    (void)IoRegisterShutdownNotification(dev);
    dev->Flags &= ~DO_DEVICE_INITIALIZING;
    KeInitializeEvent(&g_stop, NotificationEvent, FALSE);
    st = PsCreateSystemThread(&h, THREAD_ALL_ACCESS, NULL, NULL, NULL, Pet, NULL);
    if (!NT_SUCCESS(st)) {
        IoUnregisterShutdownNotification(dev); IoDeleteDevice(dev); MmUnmapIoSpace(g_w, 0x1000);
        return st;
    }
    ObReferenceObjectByHandle(h, THREAD_ALL_ACCESS, *PsThreadType, KernelMode, &g_thread, NULL);
    ZwClose(h);
    RW(WDT_EN, 0);
    RW(WDT_BARK, g_secs * WDT_HZ);
    RW(WDT_BITE, (g_secs + 3) * WDT_HZ);
    RW(WDT_RST, 1);
    RW(WDT_EN, 1);
    Log("armed %lu s, maxpets=%lu, en=%lx bark=%lx bite=%lx\r\n", g_secs, g_max, RR(WDT_EN), RR(WDT_BARK), RR(WDT_BITE));
    return STATUS_SUCCESS;
}
