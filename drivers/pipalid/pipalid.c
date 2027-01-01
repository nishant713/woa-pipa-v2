// pipalid.sys (pipa, 1 Jan 2027): the magnetic cover as a laptop lid. Windows' power manager opens GUID_DEVICE_SYS_BUTTON, asks for the buttons
// (IOCTL_GET_SYS_BUTTON_CAPS: a lid) and keeps one IOCTL_GET_SYS_BUTTON_EVENT waiting, which is answered when the cover opens or closes. What then
// happens is Windows' own setting "When I close the lid".
// Sensor: TLMM gpio110, low = cover closed (stock device tree "hall_key"); read every 200 ms, never written. gpio121 (cover folded back) is not used.
// Safety: "closed" at the start counts as open until the cover was seen open once. Parameters\Enable = 0 switches the lid off (read every 5 s).
// Log \SystemRoot\pipa-lid.log (newest 60 events).
#include <ntddk.h>
#include <ntstrsafe.h>
#include <initguid.h>
#include <poclass.h>
#define PIN110 (0x0F900000ll + 0x1000ll * 110)

typedef struct _DEV {
    PDEVICE_OBJECT self, lower, pdo;
    UNICODE_STRING link;
    IO_REMOVE_LOCK lock;
    KSPIN_LOCK spin;
    PIRP waiting;
    BOOLEAN initial, closed, changed; // initial: the next answer is the first one; changed: not reported yet
    KEVENT stop;
    PVOID thread;
    PUCHAR pin;
} DEV;

static UNICODE_STRING g_params;
static WCHAR g_path[260];
static CHAR g_log[60][64];
static ULONG g_logged;

static VOID Note(const char *what)
{
    LARGE_INTEGER t; TIME_FIELDS f; UNICODE_STRING n = RTL_CONSTANT_STRING(L"\\SystemRoot\\pipa-lid.log"); OBJECT_ATTRIBUTES oa; IO_STATUS_BLOCK io; HANDLE h; ULONG i, first;
    KeQuerySystemTime(&t); ExSystemTimeToLocalTime(&t, &t); RtlTimeToTimeFields(&t, &f);
    RtlStringCbPrintfA(g_log[g_logged++ % 60], sizeof(g_log[0]), "%02d-%02d %02d:%02d:%02d.%03d %s\r\n", f.Month, f.Day, f.Hour, f.Minute, f.Second, f.Milliseconds, what);
    InitializeObjectAttributes(&oa, &n, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    if (!NT_SUCCESS(ZwCreateFile(&h, FILE_GENERIC_WRITE, &oa, &io, NULL, FILE_ATTRIBUTE_NORMAL, FILE_SHARE_READ, FILE_OVERWRITE_IF, FILE_SYNCHRONOUS_IO_NONALERT, NULL, 0))) return;
    first = g_logged > 60 ? g_logged - 60 : 0;
    for (i = first; i < g_logged; i++) ZwWriteFile(h, NULL, NULL, NULL, &io, g_log[i % 60], (ULONG)strlen(g_log[i % 60]), NULL, NULL);
    ZwClose(h);
}

static ULONG Param(PCWSTR name, ULONG def)
{
    RTL_QUERY_REGISTRY_TABLE q[2]; ULONG v = def;
    RtlZeroMemory(q, sizeof(q));
    q[0].Flags = RTL_QUERY_REGISTRY_DIRECT | RTL_QUERY_REGISTRY_TYPECHECK; q[0].Name = (PWSTR)name; q[0].EntryContext = &v;
    q[0].DefaultType = (REG_DWORD << RTL_QUERY_REGISTRY_TYPECHECK_SHIFT) | REG_NONE;
    return NT_SUCCESS(RtlQueryRegistryValues(RTL_REGISTRY_ABSOLUTE, g_params.Buffer, q, NULL, NULL)) ? v : def;
}

static VOID Finish(PIRP irp, NTSTATUS s, ULONG_PTR info) { irp->IoStatus.Status = s; irp->IoStatus.Information = info; IoCompleteRequest(irp, IO_NO_INCREMENT); }

// answers the waiting request if there is something to say
static VOID Report(DEV *d)
{
    KIRQL q; PIRP irp = NULL; ULONG v = 0;
    KeAcquireSpinLock(&d->spin, &q);
    if (d->waiting && (d->initial || d->changed) && IoSetCancelRoutine(d->waiting, NULL)) {
        irp = d->waiting; d->waiting = NULL;
        v = SYS_BUTTON_LID | (d->closed ? SYS_BUTTON_LID_CLOSED : SYS_BUTTON_LID_OPEN) | (d->initial ? SYS_BUTTON_LID_INITIAL : SYS_BUTTON_LID_CHANGED);
        d->initial = d->changed = FALSE;
    }
    KeReleaseSpinLock(&d->spin, q);
    if (irp) { *(ULONG *)irp->AssociatedIrp.SystemBuffer = v; Finish(irp, STATUS_SUCCESS, sizeof(ULONG)); IoReleaseRemoveLock(&d->lock, irp); }
}

static DRIVER_CANCEL Cancel;
static VOID Cancel(PDEVICE_OBJECT o, PIRP irp)
{
    DEV *d = o->DeviceExtension; KIRQL q;
    IoReleaseCancelSpinLock(irp->CancelIrql);
    KeAcquireSpinLock(&d->spin, &q);
    if (d->waiting == irp) d->waiting = NULL;
    KeReleaseSpinLock(&d->spin, q);
    Finish(irp, STATUS_CANCELLED, 0); IoReleaseRemoveLock(&d->lock, irp);
}

static VOID CancelWaiting(DEV *d)
{
    KIRQL q; PIRP irp = NULL;
    KeAcquireSpinLock(&d->spin, &q);
    if (d->waiting && IoSetCancelRoutine(d->waiting, NULL)) { irp = d->waiting; d->waiting = NULL; }
    KeReleaseSpinLock(&d->spin, q);
    if (irp) { Finish(irp, STATUS_CANCELLED, 0); IoReleaseRemoveLock(&d->lock, irp); }
}

static VOID Watch(PVOID c)
{
    DEV *d = c; LARGE_INTEGER t; BOOLEAN last = FALSE, seenOpen = FALSE, on = (BOOLEAN)(Param(L"Enable", 1) != 0); ULONG n = 0;
    t.QuadPart = -2000000; // 200 ms
    Note(on ? "start" : "start, switched off");
    while (KeWaitForSingleObject(&d->stop, Executive, KernelMode, FALSE, &t) == STATUS_TIMEOUT) {
        BOOLEAN now = (BOOLEAN)!(READ_REGISTER_ULONG((PULONG)(d->pin + 4)) & 1), want; KIRQL q; BOOLEAN send = FALSE;
        if (++n % 25 == 0) { BOOLEAN e = (BOOLEAN)(Param(L"Enable", 1) != 0); if (e != on) { on = e; Note(on ? "switched on" : "switched off"); } }
        if (now != last) { last = now; continue; }      // twice the same: steady for 200 ms
        if (!now && !seenOpen) { seenOpen = TRUE; }
        want = (BOOLEAN)(now && seenOpen && on);
        KeAcquireSpinLock(&d->spin, &q);
        if (want != d->closed) { d->closed = want; d->changed = TRUE; send = TRUE; }
        KeReleaseSpinLock(&d->spin, q);
        if (send) { Report(d); Note(want ? "closed" : "open"); }
    }
    PsTerminateSystemThread(0);
}

static VOID StopWatch(DEV *d)
{
    if (d->thread) { KeSetEvent(&d->stop, 0, FALSE); KeWaitForSingleObject(d->thread, Executive, KernelMode, FALSE, NULL); ObDereferenceObject(d->thread); d->thread = NULL; }
    if (d->pin) { MmUnmapIoSpace(d->pin, 0x1000); d->pin = NULL; }
}

static NTSTATUS StartWatch(DEV *d)
{
    HANDLE h; NTSTATUS s; PHYSICAL_ADDRESS a; a.QuadPart = PIN110;
    if (d->thread) return STATUS_SUCCESS;
    if ((d->pin = MmMapIoSpaceEx(a, 0x1000, PAGE_READONLY | PAGE_NOCACHE)) == NULL) return STATUS_INSUFFICIENT_RESOURCES;
    KeClearEvent(&d->stop);
    s = PsCreateSystemThread(&h, THREAD_ALL_ACCESS, NULL, NULL, NULL, Watch, d);
    if (!NT_SUCCESS(s)) { StopWatch(d); return s; }
    ObReferenceObjectByHandle(h, SYNCHRONIZE, NULL, KernelMode, &d->thread, NULL); ZwClose(h);
    return STATUS_SUCCESS;
}

static IO_COMPLETION_ROUTINE Done;
static NTSTATUS Done(PDEVICE_OBJECT o, PIRP irp, PVOID e) { UNREFERENCED_PARAMETER(o); if (irp->PendingReturned) KeSetEvent((PKEVENT)e, 0, FALSE); return STATUS_MORE_PROCESSING_REQUIRED; }

static DRIVER_DISPATCH Pnp, Power, Other, OpenClose, Control;
static NTSTATUS Pnp(PDEVICE_OBJECT o, PIRP irp)
{
    DEV *d = o->DeviceExtension; PIO_STACK_LOCATION sp = IoGetCurrentIrpStackLocation(irp); NTSTATUS s = IoAcquireRemoveLock(&d->lock, irp); KEVENT e;
    if (!NT_SUCCESS(s)) { Finish(irp, s, 0); return s; }
    switch (sp->MinorFunction) {
    case IRP_MN_START_DEVICE:
        KeInitializeEvent(&e, NotificationEvent, FALSE);
        IoCopyCurrentIrpStackLocationToNext(irp); IoSetCompletionRoutine(irp, Done, &e, TRUE, TRUE, TRUE);
        s = IoCallDriver(d->lower, irp);
        if (s == STATUS_PENDING) { KeWaitForSingleObject(&e, Executive, KernelMode, FALSE, NULL); s = irp->IoStatus.Status; }
        if (NT_SUCCESS(s)) s = StartWatch(d);
        if (NT_SUCCESS(s)) IoSetDeviceInterfaceState(&d->link, TRUE);
        Finish(irp, s, 0); IoReleaseRemoveLock(&d->lock, irp);
        return s;
    case IRP_MN_STOP_DEVICE: case IRP_MN_SURPRISE_REMOVAL:
        IoSetDeviceInterfaceState(&d->link, FALSE); CancelWaiting(d); StopWatch(d);
        irp->IoStatus.Status = STATUS_SUCCESS;
        break;
    case IRP_MN_REMOVE_DEVICE:
        IoSetDeviceInterfaceState(&d->link, FALSE); CancelWaiting(d); StopWatch(d);
        IoReleaseRemoveLockAndWait(&d->lock, irp);
        irp->IoStatus.Status = STATUS_SUCCESS; IoSkipCurrentIrpStackLocation(irp); s = IoCallDriver(d->lower, irp);
        RtlFreeUnicodeString(&d->link); IoDetachDevice(d->lower); IoDeleteDevice(o);
        return s;
    case IRP_MN_QUERY_STOP_DEVICE: case IRP_MN_QUERY_REMOVE_DEVICE: case IRP_MN_CANCEL_STOP_DEVICE: case IRP_MN_CANCEL_REMOVE_DEVICE:
        irp->IoStatus.Status = STATUS_SUCCESS;
        break;
    }
    IoSkipCurrentIrpStackLocation(irp); s = IoCallDriver(d->lower, irp); IoReleaseRemoveLock(&d->lock, irp);
    return s;
}
static NTSTATUS Power(PDEVICE_OBJECT o, PIRP irp) { DEV *d = o->DeviceExtension; PoStartNextPowerIrp(irp); IoSkipCurrentIrpStackLocation(irp); return PoCallDriver(d->lower, irp); }
static NTSTATUS Other(PDEVICE_OBJECT o, PIRP irp) { DEV *d = o->DeviceExtension; IoSkipCurrentIrpStackLocation(irp); return IoCallDriver(d->lower, irp); }
static NTSTATUS OpenClose(PDEVICE_OBJECT o, PIRP irp)
{
    DEV *d = o->DeviceExtension; UCHAR f = IoGetCurrentIrpStackLocation(irp)->MajorFunction;
    if (f == IRP_MJ_CREATE) d->initial = TRUE;
    if (f == IRP_MJ_CLEANUP) CancelWaiting(d);
    Finish(irp, STATUS_SUCCESS, 0);
    return STATUS_SUCCESS;
}
static NTSTATUS Control(PDEVICE_OBJECT o, PIRP irp)
{
    DEV *d = o->DeviceExtension; PIO_STACK_LOCATION sp = IoGetCurrentIrpStackLocation(irp); ULONG code = sp->Parameters.DeviceIoControl.IoControlCode; NTSTATUS s; KIRQL q;
    if (code != IOCTL_GET_SYS_BUTTON_CAPS && code != IOCTL_GET_SYS_BUTTON_EVENT) { Finish(irp, STATUS_INVALID_DEVICE_REQUEST, 0); return STATUS_INVALID_DEVICE_REQUEST; }
    if (sp->Parameters.DeviceIoControl.OutputBufferLength < sizeof(ULONG)) { Finish(irp, STATUS_BUFFER_TOO_SMALL, 0); return STATUS_BUFFER_TOO_SMALL; }
    if (code == IOCTL_GET_SYS_BUTTON_CAPS) { *(ULONG *)irp->AssociatedIrp.SystemBuffer = SYS_BUTTON_LID; Finish(irp, STATUS_SUCCESS, sizeof(ULONG)); return STATUS_SUCCESS; }
    s = IoAcquireRemoveLock(&d->lock, irp);
    if (!NT_SUCCESS(s)) { Finish(irp, s, 0); return s; }
    KeAcquireSpinLock(&d->spin, &q);
    s = STATUS_PENDING;
    if (d->waiting) s = STATUS_DEVICE_BUSY;
    else {
        IoSetCancelRoutine(irp, Cancel);
        if (irp->Cancel && IoSetCancelRoutine(irp, NULL)) s = STATUS_CANCELLED;
        else { IoMarkIrpPending(irp); d->waiting = irp; } // if Cancel already runs it waits for the spin lock and finishes the request
    }
    KeReleaseSpinLock(&d->spin, q);
    if (s != STATUS_PENDING) { Finish(irp, s, 0); IoReleaseRemoveLock(&d->lock, irp); return s; }
    Report(d);
    return STATUS_PENDING;
}

static DRIVER_ADD_DEVICE Add;
static NTSTATUS Add(PDRIVER_OBJECT drv, PDEVICE_OBJECT pdo)
{
    PDEVICE_OBJECT o; DEV *d; NTSTATUS s = IoCreateDevice(drv, sizeof(DEV), NULL, FILE_DEVICE_UNKNOWN, FILE_DEVICE_SECURE_OPEN, FALSE, &o);
    if (!NT_SUCCESS(s)) return s;
    d = o->DeviceExtension; RtlZeroMemory(d, sizeof(*d)); d->self = o; d->pdo = pdo; d->initial = TRUE;
    KeInitializeSpinLock(&d->spin); KeInitializeEvent(&d->stop, NotificationEvent, FALSE); IoInitializeRemoveLock(&d->lock, 'diLP', 0, 0);
    s = IoRegisterDeviceInterface(pdo, &GUID_DEVICE_SYS_BUTTON, NULL, &d->link);
    if (!NT_SUCCESS(s)) { IoDeleteDevice(o); return s; }
    if ((d->lower = IoAttachDeviceToDeviceStack(o, pdo)) == NULL) { RtlFreeUnicodeString(&d->link); IoDeleteDevice(o); return STATUS_NO_SUCH_DEVICE; }
    o->Flags |= d->lower->Flags & (DO_BUFFERED_IO | DO_DIRECT_IO | DO_POWER_PAGABLE);
    o->Flags &= ~DO_DEVICE_INITIALIZING;
    return STATUS_SUCCESS;
}
static VOID Unload(PDRIVER_OBJECT d) { UNREFERENCED_PARAMETER(d); }
NTSTATUS DriverEntry(PDRIVER_OBJECT d, PUNICODE_STRING reg)
{
    ULONG i;
    RtlStringCbPrintfW(g_path, sizeof(g_path), L"%wZ\\Parameters", reg); RtlInitUnicodeString(&g_params, g_path);
    for (i = 0; i <= IRP_MJ_MAXIMUM_FUNCTION; i++) d->MajorFunction[i] = Other;
    d->MajorFunction[IRP_MJ_CREATE] = d->MajorFunction[IRP_MJ_CLOSE] = d->MajorFunction[IRP_MJ_CLEANUP] = OpenClose;
    d->MajorFunction[IRP_MJ_DEVICE_CONTROL] = Control; d->MajorFunction[IRP_MJ_PNP] = Pnp; d->MajorFunction[IRP_MJ_POWER] = Power;
    d->DriverExtension->AddDevice = Add; d->DriverUnload = Unload;
    return STATUS_SUCCESS;
}
