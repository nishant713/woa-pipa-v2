// pipabtn.sys (pipa, 1 Jan 2027): upper filter on hidinterrupt (ACPI0011), below mshidkmdf.
// Reads the real state of power and volume-down from the PMIC (PM8150 PON, 0x0810 bits 0 and 1, read only)
// for every button report, so that a lost interrupt edge can no longer leave a button "held" (bugcheck 0x1C8).
// If its own read request is refused it steps aside and passes everything through unchanged.
// Services\pipabtn\Parameters: Enable (1). Services\pipabtn\State: counters and the last 32 events.
#include <ntddk.h>
#include <hidport.h>
#include "btncore.h"
#define SPMI_CORE 0x0c440000ull
#define SPMI_CORE_SZ 0x1100
#define SPMI_OBS  0x0e600000ull
#define SPMI_OBS_SZ 0x10000
#define TAG 'ntbP'
#define RLEN 32
typedef struct { ULONG Ms; UCHAR Raw, Ok, Truth, Out; } EVT;       /* Out 0x80 = added by the poll, 0x40 = second report of a merged tap */
typedef struct { ULONG Version, Reports, Merged, LateRelease, ReadFail, Passthrough, LastStatus, Len; ULONG Head; EVT E[32]; } STATS;
typedef struct {
    PDEVICE_OBJECT Self, Lower; IO_REMOVE_LOCK Rl; KSPIN_LOCK Lk; LIST_ENTRY Irps; IO_CSQ Csq;
    PIRP Own; PUCHAR Buf; ULONG BufLen; KEVENT Idle; BOOLEAN Running, Stop, Pass, Enable, SaveQueued, PollOn, First, Busy, Again;
    PUCHAR Core, Obs; LONG Apid; BTN_CORE S; UCHAR Id; ULONG RepLen;
    UCHAR Fifo[16]; ULONG FHead, FCount; KTIMER T; KDPC D; PIO_WORKITEM Wi; STATS St;
} EXT;
static WCHAR g_regb[260];
static IO_COMPLETION_ROUTINE OwnDone;

static BOOLEAN Truth(EXT *x, UCHAR *v)      /* KPDPWR_N bit 0, RESIN_N bit 1 -> report bits 0 and 2 */
{
    ULONG off, st = 0, t, a, k, got[2]; PUCHAR o = x->Obs;
    if (!o || x->Apid < 0) return FALSE;
    off = 0x80u * (ULONG)x->Apid;
    for (a = 0; a < 4; a++) {
        for (k = 0; k < 2; k++) {
            WRITE_REGISTER_ULONG((volatile ULONG *)(o + off), (15u << 27) | (0x10u << 4));
            for (t = 0, st = 0; t < 300; t++) { st = READ_REGISTER_ULONG((volatile ULONG *)(o + off + 8)); if (st) break; KeStallExecutionProcessor(1); }
            if (!(st & 1) || (st & 0xE)) break;
            got[k] = READ_REGISTER_ULONG((volatile ULONG *)(o + off + 0x18)) & 0xFF;
        }
        if (k == 2 && got[0] == got[1]) { *v = (UCHAR)((got[0] & 1) | ((got[0] & 2) << 1)); return TRUE; }
    }
    return FALSE;
}
static ULONG NowMs(VOID) { LARGE_INTEGER q; KeQueryTickCount(&q); return (ULONG)(q.QuadPart * KeQueryTimeIncrement() / 10000); }
static VOID Note(EXT *x, UCHAR raw, UCHAR ok, UCHAR tr, UCHAR out)
{
    EVT *e = &x->St.E[x->St.Head++ & 31];
    e->Ms = NowMs(); e->Raw = raw; e->Ok = ok; e->Truth = tr; e->Out = out;
}
static IO_WORKITEM_ROUTINE SaveWork;
static VOID SaveWork(PDEVICE_OBJECT d, PVOID c)
{
    EXT *x = (EXT *)d->DeviceExtension; static STATS s; KIRQL q; UNREFERENCED_PARAMETER(c);
    KeAcquireSpinLock(&x->Lk, &q); x->SaveQueued = FALSE; s = x->St; KeReleaseSpinLock(&x->Lk, q);
    if (NT_SUCCESS(RtlCreateRegistryKey(RTL_REGISTRY_ABSOLUTE, g_regb))) 
        (void)RtlWriteRegistryValue(RTL_REGISTRY_ABSOLUTE, g_regb, L"State", REG_BINARY, &s, sizeof(s));
    IoReleaseRemoveLock(&x->Rl, x->Wi);
}
static VOID QueueSave(EXT *x)               /* lock held */
{
    if (x->SaveQueued || x->Stop || !NT_SUCCESS(IoAcquireRemoveLock(&x->Rl, x->Wi))) return;
    x->SaveQueued = TRUE; IoQueueWorkItem(x->Wi, SaveWork, DelayedWorkQueue, NULL);
}
static VOID Push(EXT *x, UCHAR bits)        /* lock held; on overflow the oldest goes, the newest state always stays */
{
    if (x->FCount == 16) { x->FHead++; x->FCount--; }
    x->Fifo[(x->FHead + x->FCount++) & 15] = bits;
}
static VOID FailAll(EXT *x, NTSTATUS st);
static VOID Deliver(EXT *x)                 /* any IRQL <= DISPATCH, no lock held. One at a time: a release must never overtake its press */
{
    KIRQL q; PIRP i; UCHAR b; ULONG len; PUCHAR u;
    KeAcquireSpinLock(&x->Lk, &q);
    if (x->Busy) { x->Again = TRUE; KeReleaseSpinLock(&x->Lk, q); return; }
    x->Busy = TRUE;
    for (;;) {
        x->Again = FALSE; i = NULL;
        if (x->FCount) { KeReleaseSpinLock(&x->Lk, q); i = IoCsqRemoveNextIrp(&x->Csq, NULL); KeAcquireSpinLock(&x->Lk, &q); }
        if (!i) { if (x->Again) continue; x->Busy = FALSE; KeReleaseSpinLock(&x->Lk, q); return; }
        b = x->Fifo[x->FHead++ & 15]; x->FCount--; len = x->RepLen;      /* only this routine takes entries out, Push keeps the count above 0 */
        KeReleaseSpinLock(&x->Lk, q);
        u = (PUCHAR)i->UserBuffer;
        if (u && IoGetCurrentIrpStackLocation(i)->Parameters.DeviceIoControl.OutputBufferLength >= len) {
            RtlZeroMemory(u, len); u[0] = x->Id; u[1] = b;
            i->IoStatus.Status = STATUS_SUCCESS; i->IoStatus.Information = len;
        } else { i->IoStatus.Status = STATUS_BUFFER_TOO_SMALL; i->IoStatus.Information = 0; }
        IoCompleteRequest(i, IO_KEYBOARD_INCREMENT); IoReleaseRemoveLock(&x->Rl, i);
        KeAcquireSpinLock(&x->Lk, &q);
    }
}
static VOID PollArm(EXT *x)                 /* lock held */
{
    LARGE_INTEGER d; if (x->PollOn || x->Stop || !(x->S.out & BTN_MASK)) return;
    x->PollOn = TRUE; d.QuadPart = -1500000LL; KeSetTimer(&x->T, d, &x->D);
}
static KDEFERRED_ROUTINE PollDpc;
static VOID PollDpc(PKDPC d, PVOID c, PVOID a, PVOID b)
{
    EXT *x = (EXT *)c; UCHAR t = 0, r; BOOLEAN ok; UNREFERENCED_PARAMETER(d); UNREFERENCED_PARAMETER(a); UNREFERENCED_PARAMETER(b);
    KeAcquireSpinLockAtDpcLevel(&x->Lk); x->PollOn = FALSE;
    if (!x->Stop) {
        ok = Truth(x, &t);
        if (BtnOnPoll(&x->S, ok, t, NowMs(), &r)) { x->St.LateRelease++; Note(x, x->S.raw, 1, t, (UCHAR)(r | 0x80)); Push(x, r); QueueSave(x); }
        PollArm(x);
    }
    KeReleaseSpinLockFromDpcLevel(&x->Lk); Deliver(x);
}
static VOID SendOwn(EXT *x, BOOLEAN reuse)
{
    PIO_STACK_LOCATION s;
    if (reuse) IoReuseIrp(x->Own, STATUS_NOT_SUPPORTED);
    RtlZeroMemory(x->Buf, x->BufLen);
    x->Own->UserBuffer = x->Buf; s = IoGetNextIrpStackLocation(x->Own);
    s->MajorFunction = IRP_MJ_INTERNAL_DEVICE_CONTROL; s->Parameters.DeviceIoControl.IoControlCode = IOCTL_HID_READ_REPORT;
    s->Parameters.DeviceIoControl.OutputBufferLength = x->BufLen;
    IoSetCompletionRoutine(x->Own, OwnDone, x, TRUE, TRUE, TRUE);
    (void)IoCallDriver(x->Lower, x->Own);
}
static VOID FailAll(EXT *x, NTSTATUS st)
{
    PIRP i; while ((i = IoCsqRemoveNextIrp(&x->Csq, NULL)) != NULL) { i->IoStatus.Status = st; i->IoStatus.Information = 0; IoCompleteRequest(i, IO_NO_INCREMENT); IoReleaseRemoveLock(&x->Rl, i); }
}
static VOID PassAll(EXT *x)
{
    PIRP i; while ((i = IoCsqRemoveNextIrp(&x->Csq, NULL)) != NULL) { PVOID t = i; IoCopyCurrentIrpStackLocationToNext(i);
        /* released early on purpose: the lower device holds its own lock on the request */
        (void)0; IoReleaseRemoveLock(&x->Rl, t); (void)IoCallDriver(x->Lower, i); }
}
static NTSTATUS OwnDone(PDEVICE_OBJECT dev, PIRP irp, PVOID c)
{
    EXT *x = (EXT *)c; NTSTATUS st = irp->IoStatus.Status; ULONG len = (ULONG)irp->IoStatus.Information; KIRQL q; UCHAR res[2], t = 0; BOOLEAN ok, stop; int n, k;
    UNREFERENCED_PARAMETER(dev);
    KeAcquireSpinLock(&x->Lk, &q); x->St.LastStatus = (ULONG)st;
    if (NT_SUCCESS(st) && len >= 2 && len <= x->BufLen) {
        x->First = FALSE; x->Id = x->Buf[0]; x->RepLen = len; x->St.Len = len; x->St.Reports++;
        ok = Truth(x, &t); if (!ok) x->St.ReadFail++;
        n = BtnOnReport(&x->S, x->Buf[1], ok, t, NowMs(), res); if (n == 2) x->St.Merged++;
        for (k = 0; k < n; k++) { Push(x, res[k]); Note(x, x->Buf[1], ok, t, (UCHAR)(res[k] | (k ? 0x40 : 0))); }
        PollArm(x); QueueSave(x); stop = x->Stop;
        if (stop) x->Running = FALSE;
        KeReleaseSpinLock(&x->Lk, q);
        Deliver(x);
        if (stop) KeSetEvent(&x->Idle, 0, FALSE); else SendOwn(x, TRUE);
        return STATUS_MORE_PROCESSING_REQUIRED;
    }
    /* refused, cancelled or the device is going away */
    x->Running = FALSE; stop = x->Stop;
    if (!stop && x->First) { x->Pass = TRUE; x->St.Passthrough = 1; QueueSave(x); }
    k = x->Pass; KeReleaseSpinLock(&x->Lk, q);
    if (!stop && k) PassAll(x); else FailAll(x, NT_SUCCESS(st) ? STATUS_CANCELLED : st);
    KeSetEvent(&x->Idle, 0, FALSE);
    return STATUS_MORE_PROCESSING_REQUIRED;
}
static VOID Halt(EXT *x)                    /* PASSIVE: stop the own request and the poll */
{
    KIRQL q; BOOLEAN run; LARGE_INTEGER w; w.QuadPart = -200000LL;
    KeAcquireSpinLock(&x->Lk, &q); x->Stop = TRUE; run = x->Running; KeReleaseSpinLock(&x->Lk, q);
    (void)KeCancelTimer(&x->T); KeFlushQueuedDpcs();
    while (run && KeWaitForSingleObject(&x->Idle, Executive, KernelMode, FALSE, &w) == STATUS_TIMEOUT) (void)IoCancelIrp(x->Own);
    FailAll(x, STATUS_DELETE_PENDING);
}
/* cancel-safe queue */
static VOID CInsert(PIO_CSQ c, PIRP i) { InsertTailList(&CONTAINING_RECORD(c, EXT, Csq)->Irps, &i->Tail.Overlay.ListEntry); }
static VOID CRemove(PIO_CSQ c, PIRP i) { UNREFERENCED_PARAMETER(c); RemoveEntryList(&i->Tail.Overlay.ListEntry); }
static PIRP CPeek(PIO_CSQ c, PIRP i, PVOID p)
{
    EXT *x = CONTAINING_RECORD(c, EXT, Csq); PLIST_ENTRY e = i ? i->Tail.Overlay.ListEntry.Flink : x->Irps.Flink; UNREFERENCED_PARAMETER(p);
    return e == &x->Irps ? NULL : CONTAINING_RECORD(e, IRP, Tail.Overlay.ListEntry);
}
static KSPIN_LOCK g_csq;
_IRQL_raises_(DISPATCH_LEVEL) static VOID CLock(PIO_CSQ c, PKIRQL q) { UNREFERENCED_PARAMETER(c); KeAcquireSpinLock(&g_csq, q); }
static VOID CUnlock(PIO_CSQ c, KIRQL q) { UNREFERENCED_PARAMETER(c); KeReleaseSpinLock(&g_csq, q); }
static VOID CDone(PIO_CSQ c, PIRP i)
{
    EXT *x = CONTAINING_RECORD(c, EXT, Csq); i->IoStatus.Status = STATUS_CANCELLED; i->IoStatus.Information = 0;
    IoCompleteRequest(i, IO_NO_INCREMENT); IoReleaseRemoveLock(&x->Rl, i);
}
static NTSTATUS Forward(EXT *x, PIRP i) { IoSkipCurrentIrpStackLocation(i); return IoCallDriver(x->Lower, i); }
static NTSTATUS Fail(PIRP i, NTSTATUS st) { i->IoStatus.Status = st; i->IoStatus.Information = 0; IoCompleteRequest(i, IO_NO_INCREMENT); return st; }
static DRIVER_DISPATCH Any, Ioctl, Pnp, Power;
static NTSTATUS Any(PDEVICE_OBJECT d, PIRP i)
{
    EXT *x = (EXT *)d->DeviceExtension; NTSTATUS st = IoAcquireRemoveLock(&x->Rl, i); if (!NT_SUCCESS(st)) return Fail(i, st);
    st = Forward(x, i); IoReleaseRemoveLock(&x->Rl, i); return st;
}
static NTSTATUS Power(PDEVICE_OBJECT d, PIRP i) { PoStartNextPowerIrp(i); return Any(d, i); }
static NTSTATUS Ioctl(PDEVICE_OBJECT d, PIRP i)
{
    EXT *x = (EXT *)d->DeviceExtension; PIO_STACK_LOCATION s = IoGetCurrentIrpStackLocation(i); KIRQL q; BOOLEAN start = FALSE, pass; NTSTATUS st;
    ULONG want = s->Parameters.DeviceIoControl.OutputBufferLength;
    if (s->Parameters.DeviceIoControl.IoControlCode != IOCTL_HID_READ_REPORT || !x->Enable) return Any(d, i);
    st = IoAcquireRemoveLock(&x->Rl, i); if (!NT_SUCCESS(st)) return Fail(i, st);
    st = IoAcquireRemoveLock(&x->Rl, &q); if (!NT_SUCCESS(st)) { IoReleaseRemoveLock(&x->Rl, i); return Fail(i, st); }   /* keeps x alive until we return */
    KeAcquireSpinLock(&x->Lk, &q);
    pass = x->Pass || want < 2 || want > RLEN || i->UserBuffer == NULL;
    if (x->Stop) { KeReleaseSpinLock(&x->Lk, q); IoReleaseRemoveLock(&x->Rl, i); IoReleaseRemoveLock(&x->Rl, &q); return Fail(i, STATUS_DELETE_PENDING); }
    if (pass && !x->Pass) { x->St.Passthrough = 2; if (!x->Running) x->Pass = TRUE; }
    if (!pass && !x->Running) { x->Running = TRUE; start = TRUE; x->BufLen = want; KeClearEvent(&x->Idle); }
    KeReleaseSpinLock(&x->Lk, q);
    if (pass) { st = Forward(x, i); IoReleaseRemoveLock(&x->Rl, i); IoReleaseRemoveLock(&x->Rl, &q); return st; }
    IoCsqInsertIrp(&x->Csq, i, NULL);       /* marks it pending; i must not be touched after this */
    if (start) SendOwn(x, TRUE);
    Deliver(x);
    if (x->Stop) FailAll(x, STATUS_DELETE_PENDING);
    IoReleaseRemoveLock(&x->Rl, &q);
    return STATUS_PENDING;
}
static NTSTATUS Pnp(PDEVICE_OBJECT d, PIRP i)
{
    EXT *x = (EXT *)d->DeviceExtension; UCHAR m = IoGetCurrentIrpStackLocation(i)->MinorFunction; NTSTATUS st = IoAcquireRemoveLock(&x->Rl, i);
    if (!NT_SUCCESS(st)) return Fail(i, st);
    if (m == IRP_MN_START_DEVICE) { KIRQL q; KeAcquireSpinLock(&x->Lk, &q); x->Stop = FALSE; RtlZeroMemory(&x->S, sizeof(x->S)); KeReleaseSpinLock(&x->Lk, q); }
    if (m == IRP_MN_STOP_DEVICE || m == IRP_MN_SURPRISE_REMOVAL || m == IRP_MN_REMOVE_DEVICE) Halt(x);
    if (m == IRP_MN_REMOVE_DEVICE) {
        i->IoStatus.Status = STATUS_SUCCESS; st = Forward(x, i);
        IoReleaseRemoveLockAndWait(&x->Rl, i);
        IoDetachDevice(x->Lower);
        if (x->Obs) MmUnmapIoSpace(x->Obs, SPMI_OBS_SZ);
        IoFreeIrp(x->Own); ExFreePoolWithTag(x->Buf, TAG); IoFreeWorkItem(x->Wi); IoDeleteDevice(d); return st;
    }
    st = Forward(x, i); IoReleaseRemoveLock(&x->Rl, i); return st;
}
static BOOLEAN FlushKey(PCWSTR path)
{
    OBJECT_ATTRIBUTES oa; UNICODE_STRING u; HANDLE h; NTSTATUS st;
    RtlInitUnicodeString(&u, path); InitializeObjectAttributes(&oa, &u, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    st = ZwOpenKey(&h, KEY_ALL_ACCESS, &oa); if (!NT_SUCCESS(st)) return FALSE;
    st = ZwFlushKey(h); ZwClose(h); return (BOOLEAN)(NT_SUCCESS(st) || st == STATUS_REGISTRY_IO_FAILED);   /* pipa returns the latter although it works, see PORT_umi_a650 */
}
static DRIVER_ADD_DEVICE Add;
static NTSTATUS Add(PDRIVER_OBJECT drv, PDEVICE_OBJECT pdo)
{
    PDEVICE_OBJECT d; EXT *x; NTSTATUS st; PHYSICAL_ADDRESS a; PUCHAR core; ULONG n, v, en = 1, tr = 0; WCHAR p[260];
    RTL_QUERY_REGISTRY_TABLE q[2];
    st = IoCreateDevice(drv, sizeof(EXT), NULL, FILE_DEVICE_UNKNOWN, 0, FALSE, &d); if (!NT_SUCCESS(st)) return st;
    x = (EXT *)d->DeviceExtension; RtlZeroMemory(x, sizeof(*x)); x->Self = d; x->Apid = -1; x->First = TRUE; x->RepLen = 2; x->St.Version = 2;
    RtlZeroMemory(q, sizeof(q));
    RtlCopyMemory(p, g_regb, sizeof(p)); wcscat(p, L"\\Parameters");
    q[0].Flags = RTL_QUERY_REGISTRY_DIRECT | RTL_QUERY_REGISTRY_TYPECHECK; q[0].Name = L"Enable"; q[0].EntryContext = &en; q[0].DefaultType = (REG_DWORD << RTL_QUERY_REGISTRY_TYPECHECK_SHIFT) | REG_NONE;
    (void)RtlQueryRegistryValues(RTL_REGISTRY_ABSOLUTE, p, q, NULL, NULL);
    /* Trial: 0 normal, 1 first start allowed (becomes 2 on disk before anything runs), 2 the last start was never confirmed: stand aside */
    q[0].Name = L"Trial"; q[0].EntryContext = &tr; (void)RtlQueryRegistryValues(RTL_REGISTRY_ABSOLUTE, p, q, NULL, NULL);
    if (tr == 2) { en = 0; x->St.Passthrough = 3; }
    if (tr == 1) { tr = 2; if (!NT_SUCCESS(RtlWriteRegistryValue(RTL_REGISTRY_ABSOLUTE, p, L"Trial", REG_DWORD, &tr, 4)) || !FlushKey(p)) { en = 0; x->St.Passthrough = 4; } }
    x->Enable = (BOOLEAN)(en != 0);
    IoInitializeRemoveLock(&x->Rl, TAG, 0, 0); KeInitializeSpinLock(&x->Lk); InitializeListHead(&x->Irps); KeInitializeEvent(&x->Idle, NotificationEvent, TRUE);
    KeInitializeTimer(&x->T); KeInitializeDpc(&x->D, PollDpc, x); IoCsqInitialize(&x->Csq, CInsert, CRemove, CPeek, CLock, CUnlock, CDone);
    x->Wi = IoAllocateWorkItem(d); x->Buf = (PUCHAR)ExAllocatePool2(POOL_FLAG_NON_PAGED, RLEN, TAG); x->BufLen = RLEN;
    x->Lower = IoAttachDeviceToDeviceStack(d, pdo);
    if (x->Lower) x->Own = IoAllocateIrp((CCHAR)(x->Lower->StackSize + 1), FALSE);
    if (!x->Wi || !x->Buf || !x->Lower || !x->Own) {
        if (x->Own) IoFreeIrp(x->Own); if (x->Lower) IoDetachDevice(x->Lower); if (x->Buf) ExFreePoolWithTag(x->Buf, TAG); if (x->Wi) IoFreeWorkItem(x->Wi);
        IoDeleteDevice(d); return STATUS_INSUFFICIENT_RESOURCES;
    }
    a.QuadPart = SPMI_CORE; core = (PUCHAR)MmMapIoSpaceEx(a, SPMI_CORE_SZ, PAGE_READWRITE | PAGE_NOCACHE);
    a.QuadPart = SPMI_OBS; x->Obs = (PUCHAR)MmMapIoSpaceEx(a, SPMI_OBS_SZ, PAGE_READWRITE | PAGE_NOCACHE);
    if (core) {
        for (n = 0; 0x900 + 4 * n < SPMI_CORE_SZ; n++) { v = READ_REGISTER_ULONG((volatile ULONG *)(core + 0x900 + 4 * n)); if (v && ((v >> 8) & 0xFFF) == 0x008) { x->Apid = (LONG)n; break; } }
        MmUnmapIoSpace(core, SPMI_CORE_SZ);
    }
    if (x->Apid >= 0 && 0x80u * (ULONG)x->Apid + 0x80u > SPMI_OBS_SZ) x->Apid = -1;
    d->DeviceType = x->Lower->DeviceType; d->Characteristics = x->Lower->Characteristics;
    d->Flags |= x->Lower->Flags & (DO_BUFFERED_IO | DO_DIRECT_IO | DO_POWER_PAGABLE | DO_POWER_INRUSH); d->Flags &= ~DO_DEVICE_INITIALIZING;
    return STATUS_SUCCESS;
}
static VOID Unload(PDRIVER_OBJECT d) { UNREFERENCED_PARAMETER(d); }
DRIVER_INITIALIZE DriverEntry;
NTSTATUS DriverEntry(PDRIVER_OBJECT d, PUNICODE_STRING reg)
{
    ULONG k; if (reg->Length > sizeof(g_regb) - 40) return STATUS_NAME_TOO_LONG;
    RtlCopyMemory(g_regb, reg->Buffer, reg->Length); g_regb[reg->Length / 2] = 0;
    KeInitializeSpinLock(&g_csq);
    for (k = 0; k <= IRP_MJ_MAXIMUM_FUNCTION; k++) d->MajorFunction[k] = Any;
    d->MajorFunction[IRP_MJ_INTERNAL_DEVICE_CONTROL] = Ioctl; d->MajorFunction[IRP_MJ_PNP] = Pnp; d->MajorFunction[IRP_MJ_POWER] = Power;
    d->DriverExtension->AddDevice = Add; d->DriverUnload = Unload; return STATUS_SUCCESS;
}
