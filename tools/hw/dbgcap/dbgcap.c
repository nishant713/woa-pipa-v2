// pipa: writes kernel debug prints that contain "qcpep-" to \SystemRoot\pipa-dbg.log without a
// kernel debugger (a debugger changes how the CPUs idle). Demand start; "sc stop dbgcap" ends it.
#include <ntddk.h>
#include <ntstrsafe.h>
#define RING 65536u
#define MAXLOG (4u * 1024u * 1024u)
static CHAR g_ring[RING];
static ULONG g_head, g_tail, g_total, g_lost;
static KSPIN_LOCK g_lock;
static KEVENT g_stop;
static PVOID g_thread;
typedef VOID (*DBG_CB)(PSTRING, ULONG, ULONG);
NTSYSAPI NTSTATUS NTAPI DbgSetDebugPrintCallback(DBG_CB, BOOLEAN);

static VOID Cb(PSTRING s, ULONG comp, ULONG level)
{
    KIRQL q; USHORT i; BOOLEAN hit = FALSE;
    UNREFERENCED_PARAMETER(comp); UNREFERENCED_PARAMETER(level);
    for (i = 0; !hit && i + 6 <= s->Length && i < 8; i++) hit = RtlCompareMemory(s->Buffer + i, "qcpep-", 6) == 6;
    if (!hit) hit = s->Length > 14 && RtlCompareMemory(s->Buffer, "pipapwr: bt", 11) == 11;   /* Bluetooth signal probes */
    if (!hit) return;
    KeAcquireSpinLock(&g_lock, &q);
    if (RING - (g_head - g_tail) >= s->Length)
        for (i = 0; i < s->Length; i++) g_ring[g_head++ % RING] = s->Buffer[i];
    else g_lost++;
    KeReleaseSpinLock(&g_lock, q);
}

static VOID Drain(VOID)
{
    static CHAR b[8192]; UNICODE_STRING n; OBJECT_ATTRIBUTES oa; IO_STATUS_BLOCK io; HANDLE h; KIRQL q; ULONG c, k = 0;
    LARGE_INTEGER t, l; TIME_FIELDS f; size_t len;
    if (g_head == g_tail || g_total > MAXLOG) return;
    RtlInitUnicodeString(&n, L"\\SystemRoot\\pipa-dbg.log");
    InitializeObjectAttributes(&oa, &n, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    if (!NT_SUCCESS(ZwCreateFile(&h, FILE_APPEND_DATA | SYNCHRONIZE, &oa, &io, NULL, FILE_ATTRIBUTE_NORMAL,
            FILE_SHARE_READ, FILE_OPEN_IF, FILE_SYNCHRONOUS_IO_NONALERT, NULL, 0))) return;
    KeQuerySystemTimePrecise(&t); ExSystemTimeToLocalTime(&t, &l); RtlTimeToTimeFields(&l, &f);
    RtlStringCbPrintfA(b, sizeof(b), "-- %02d-%02d %02d:%02d:%02d lost=%u\r\n", f.Month, f.Day, f.Hour, f.Minute, f.Second, g_lost);
    RtlStringCbLengthA(b, sizeof(b), &len); ZwWriteFile(h, NULL, NULL, NULL, &io, b, (ULONG)len, NULL, NULL);
    do {
        KeAcquireSpinLock(&g_lock, &q);
        for (c = 0; c < sizeof(b) && g_tail != g_head; c++) b[c] = g_ring[g_tail++ % RING];
        KeReleaseSpinLock(&g_lock, q);
        if (c) ZwWriteFile(h, NULL, NULL, NULL, &io, b, c, NULL, NULL);
        g_total += c;
    } while (c == sizeof(b) && ++k < 16);
    ZwClose(h);
}
static VOID Thread(PVOID x)
{
    LARGE_INTEGER w; w.QuadPart = -50000000ll; UNREFERENCED_PARAMETER(x);
    while (KeWaitForSingleObject(&g_stop, Executive, KernelMode, FALSE, &w) == STATUS_TIMEOUT) Drain();
    Drain();
    PsTerminateSystemThread(STATUS_SUCCESS);
}
static VOID Unload(PDRIVER_OBJECT d)
{
    UNREFERENCED_PARAMETER(d);
    DbgSetDebugPrintCallback(Cb, FALSE);
    KeSetEvent(&g_stop, 0, FALSE);
    KeWaitForSingleObject(g_thread, Executive, KernelMode, FALSE, NULL);
    ObDereferenceObject(g_thread);
}
NTSTATUS DriverEntry(PDRIVER_OBJECT drv, PUNICODE_STRING reg)
{
    HANDLE h; NTSTATUS st; UNREFERENCED_PARAMETER(reg);
    KeInitializeSpinLock(&g_lock); KeInitializeEvent(&g_stop, NotificationEvent, FALSE);
    st = DbgSetDebugPrintCallback(Cb, TRUE);
    if (!NT_SUCCESS(st)) return st;
    st = PsCreateSystemThread(&h, THREAD_ALL_ACCESS, NULL, NULL, NULL, Thread, NULL);
    if (!NT_SUCCESS(st)) { DbgSetDebugPrintCallback(Cb, FALSE); return st; }
    ObReferenceObjectByHandle(h, THREAD_ALL_ACCESS, NULL, KernelMode, &g_thread, NULL); ZwClose(h);
    drv->DriverUnload = Unload;
    return STATUS_SUCCESS;
}
