// pipa: does a CPU core really lose power in idle? Leaves marker values in per-core registers
// Windows does not use for itself, and counts how often they are gone 2 s later. A power-collapsed
// core comes back with them reset (or re-initialised by the HAL); a core that only did WFI keeps them.
// Run a control without the deep idle states first: it must show 0 losses.
// Log: \SystemRoot\pipa-cpupd.log every 30 s. sc stop cpupd ends it.
#include <ntddk.h>
#include <ntstrsafe.h>

#define NCPU 8
#define NM 5
static const char *g_name[NM] = { "pmev5", "pmselr", "csselr", "cntkctl", "pmtype5" };
typedef struct { ULONG samples, lost[NM], armed[NM]; ULONG64 last[NM], bad[NM], kctl; } CPU;
static CPU g_cpu[NCPU];
static KEVENT g_stop;
static ULONG g_busyN[NCPU], g_busyLost[NCPU][NM];
static PETHREAD g_thread;

#define RD(r) ({ unsigned long long v; __asm__ __volatile__("mrs %0, " #r : "=r"(v)); v; })
#define WR(r, v) __asm__ __volatile__("msr " #r ", %0\n\tisb" :: "r"((unsigned long long)(v)))

static VOID ReadMarkers(ULONG64 *v, BOOLEAN pmu)
{
    v[0] = pmu ? RD(pmevcntr5_el0) : 0; v[1] = RD(pmselr_el0) & 0x1F; v[2] = RD(csselr_el1) & 0xF;
    v[3] = (RD(cntkctl_el1) >> 4) & 0xF; v[4] = pmu ? RD(pmevtyper5_el0) & 0xFFFF : 0;
}

/* DISPATCH_LEVEL, on the core being checked */
static VOID Sample(ULONG c)
{
    CPU *p = &g_cpu[c];
    ULONG64 v[NM], mark[NM], k;
    ULONG i;
    BOOLEAN pmu = ((RD(pmcr_el0) >> 11) & 0x1F) >= 6 && !(RD(pmcntenset_el0) & (1u << 5));

    ReadMarkers(v, pmu);
    for (i = 0; i < NM; i++) {
        if (p->armed[i] && v[i] != p->last[i]) { p->lost[i]++; p->bad[i] = v[i]; }
    }
    p->samples++; p->kctl = RD(cntkctl_el1);
    mark[0] = 0xA5A50000u + c; mark[1] = 0x15; mark[2] = 0x4; mark[3] = 0xA; mark[4] = 0x11;
    if (pmu) { WR(pmevcntr5_el0, mark[0]); WR(pmevtyper5_el0, mark[4]); }
    WR(pmselr_el0, mark[1]); WR(csselr_el1, mark[2]);
    k = RD(cntkctl_el1);
    if (!(k & 4)) WR(cntkctl_el1, (k & ~0xF0ull) | (mark[3] << 4));   /* event stream is off, EVNTI unused */
    KeStallExecutionProcessor(50);          /* still awake: markers must hold */
    ReadMarkers(v, pmu);
    for (i = 0; i < NM; i++) {
        p->armed[i] = v[i] == mark[i]; p->last[i] = mark[i];
    }
}

/* control: keep one core busy (never idle) for 1 s after writing, then look again */
static VOID Busy(ULONG c)
{
    GROUP_AFFINITY a, old; KIRQL q; ULONG64 v[NM], end, i;
    BOOLEAN armed[NM]; ULONG m;
    RtlZeroMemory(&a, sizeof(a)); a.Mask = (KAFFINITY)1 << c;
    KeSetSystemGroupAffinityThread(&a, &old);
    KeRaiseIrql(DISPATCH_LEVEL, &q);
    Sample(c);
    for (m = 0; m < NM; m++) armed[m] = g_cpu[c].armed[m];
    KeLowerIrql(q);
    end = RD(cntvct_el0) + RD(cntfrq_el0);
    while (RD(cntvct_el0) < end) KeStallExecutionProcessor(50);
    KeRaiseIrql(DISPATCH_LEVEL, &q);
    ReadMarkers(v, ((RD(pmcr_el0) >> 11) & 0x1F) >= 6 && !(RD(pmcntenset_el0) & (1u << 5)));
    for (i = 0; i < NM; i++) if (armed[i] && v[i] != g_cpu[c].last[i]) g_busyLost[c][i]++;
    g_busyN[c]++;
    for (i = 0; i < NM; i++) g_cpu[c].armed[i] = 0;
    KeLowerIrql(q);
    KeRevertToUserGroupAffinityThread(&old);
}

static VOID Log(const char *s)
{
    UNICODE_STRING n; OBJECT_ATTRIBUTES oa; IO_STATUS_BLOCK io; HANDLE h; size_t len = 0;
    RtlInitUnicodeString(&n, L"\\SystemRoot\\pipa-cpupd.log");
    InitializeObjectAttributes(&oa, &n, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    if (!NT_SUCCESS(ZwCreateFile(&h, FILE_APPEND_DATA | SYNCHRONIZE, &oa, &io, NULL, FILE_ATTRIBUTE_NORMAL,
            FILE_SHARE_READ, FILE_OPEN_IF, FILE_SYNCHRONOUS_IO_NONALERT | FILE_WRITE_THROUGH, NULL, 0)))
        return;
    RtlStringCbLengthA(s, 2048, &len);
    ZwWriteFile(h, NULL, NULL, NULL, &io, (PVOID)s, (ULONG)len, NULL, NULL);
    ZwClose(h);
}

static VOID Report(const char *tag)
{
    static char b[2048];
    ULONG c, i; LARGE_INTEGER t, l; TIME_FIELDS f;
    char *e = b; size_t left = sizeof(b);
    KeQuerySystemTimePrecise(&t); ExSystemTimeToLocalTime(&t, &l); RtlTimeToTimeFields(&l, &f);
    RtlStringCbPrintfExA(e, left, &e, &left, 0, "== %02d-%02d %02d:%02d:%02d %s samples=%u (lost: %s %s %s %s %s; y=armed)\r\n",
        f.Month, f.Day, f.Hour, f.Minute, f.Second, tag, g_cpu[0].samples, g_name[0], g_name[1], g_name[2], g_name[3], g_name[4]);
    for (c = 0; c < NCPU; c++) {
        CPU *p = &g_cpu[c];
        RtlStringCbPrintfExA(e, left, &e, &left, 0, "cpu%u", c);
        for (i = 0; i < NM; i++)
            RtlStringCbPrintfExA(e, left, &e, &left, 0, " %u(%s)", p->lost[i], p->armed[i] ? "y" : "n");
        RtlStringCbPrintfExA(e, left, &e, &left, 0, " bad=%llx/%llx/%llx/%llx/%llx cntkctl=%llx\r\n",
            p->bad[0], p->bad[1], p->bad[2], p->bad[3], p->bad[4], p->kctl);
    }
    for (c = 0; c < NCPU; c++)
        RtlStringCbPrintfExA(e, left, &e, &left, 0, "busy cpu%u n=%u lost %u %u %u %u %u\r\n", c, g_busyN[c],
            g_busyLost[c][0], g_busyLost[c][1], g_busyLost[c][2], g_busyLost[c][3], g_busyLost[c][4]);
    Log(b);
}

static VOID Thread(PVOID ctx)
{
    LARGE_INTEGER d; ULONG c, n = 0;
    UNREFERENCED_PARAMETER(ctx);
    d.QuadPart = -20000000LL;
    for (;;) {
        for (c = 0; c < NCPU && c < KeQueryActiveProcessorCountEx(0); c++) {
            GROUP_AFFINITY a, old; KIRQL q;
            RtlZeroMemory(&a, sizeof(a)); a.Mask = (KAFFINITY)1 << c;
            KeSetSystemGroupAffinityThread(&a, &old);
            KeRaiseIrql(DISPATCH_LEVEL, &q);
            Sample(c);
            KeLowerIrql(q);
            KeRevertToUserGroupAffinityThread(&old);
        }
        Busy(n % NCPU);
        if (n++ % 15 == 0) Report(n == 1 ? "start" : "run");
        if (KeWaitForSingleObject(&g_stop, Executive, KernelMode, FALSE, &d) == STATUS_SUCCESS) break;
    }
    Report("stop");
    PsTerminateSystemThread(STATUS_SUCCESS);
}

static VOID Unload(PDRIVER_OBJECT drv)
{
    UNREFERENCED_PARAMETER(drv);
    KeSetEvent(&g_stop, 0, FALSE);
    KeWaitForSingleObject(g_thread, Executive, KernelMode, FALSE, NULL);
    ObDereferenceObject(g_thread);
}

NTSTATUS DriverEntry(PDRIVER_OBJECT drv, PUNICODE_STRING reg)
{
    HANDLE h; NTSTATUS st;
    UNREFERENCED_PARAMETER(reg);
    KeInitializeEvent(&g_stop, NotificationEvent, FALSE);
    st = PsCreateSystemThread(&h, THREAD_ALL_ACCESS, NULL, NULL, NULL, Thread, NULL);
    if (!NT_SUCCESS(st)) return st;
    ObReferenceObjectByHandle(h, THREAD_ALL_ACCESS, *PsThreadType, KernelMode, (PVOID *)&g_thread, NULL);
    ZwClose(h);
    drv->DriverUnload = Unload;
    return STATUS_SUCCESS;
}
