// pipallcc.sys (pipa, 31 Dec 2026): sets up the SM8250's 3 MB system cache (LLCC). Windows' firmware tables expect Qualcomm's
// qcsyscache for this; without it every slice was off (llccrd, 31 Dec). Values and order: Linux drivers/soc/qcom/llcc-qcom.c, sm8250_data.
// Services\pipallcc\Parameters\On, looked at every 2 s: bit 0 = processor, memory tables, write cache (slices 1, 13, 31),
// bit 1 = graphics (11, 12), bit 2 = display (16). Slices are switched off again at 0 and at unload. Log \SystemRoot\pipa-llcc-drv.log
#include <ntddk.h>
#include <ntstrsafe.h>
#define BCAST 0x09600000ll
static const struct { UCHAR id; USHORT kb; UCHAR prio, fixed; USHORT bonus, res; UCHAR mode, retain, wren; } T[] = {
    {1, 3072, 1, 1, 0xFFF, 0x0, 0, 1, 0},  // CPUSS, on at start in Linux
    {2, 512, 3, 1, 0xFFF, 0x0, 0, 1, 0},  // VIDSC0
    {6, 1024, 1, 0, 0xFFF, 0x0, 0, 0, 0},  // AUDIO
    {10, 1024, 1, 0, 0xFFF, 0x0, 0, 0, 0},  // CMPT
    {11, 1024, 1, 1, 0xFFF, 0x0, 0, 1, 0},  // GPUHTW
    {12, 1024, 1, 0, 0xFFF, 0x0, 0, 1, 1},  // GPU
    {13, 1024, 1, 1, 0xFFF, 0x0, 0, 0, 0},  // MMUHWT, on at start in Linux
    {15, 1024, 1, 0, 0xFFF, 0x0, 0, 1, 0},  // CMPTDMA
    {16, 3072, 1, 1, 0xFFF, 0x0, 0, 1, 0},  // DISP
    {17, 512, 1, 0, 0xFFF, 0x0, 0, 1, 0},  // VIDFW
    {22, 1024, 1, 1, 0xFFF, 0x0, 0, 1, 0},  // AUDHW
    {23, 3072, 1, 1, 0xFFF, 0x0, 0, 1, 0},  // NPU
    {24, 1024, 1, 0, 0xFFF, 0x0, 0, 1, 0},  // WLHW
    {28, 256, 3, 1, 0xFFF, 0x0, 0, 1, 0},  // CVP
    {30, 128, 3, 0, 0x0, 0x3, 1, 1, 0},  // APTCM
    {31, 256, 1, 1, 0xFFF, 0x0, 0, 0, 0},  // WRCACHE, on at start in Linux
};
static const UCHAR kGroup[3][3] = {{1, 13, 31}, {11, 12, 0}, {16, 0, 0}};
static PUCHAR b;
static KEVENT g_stop;
static PVOID g_thread;
static ULONG g_now;
static ULONG R(ULONG o) { return READ_REGISTER_ULONG((PULONG)(b + o)); }
static VOID W(ULONG o, ULONG v) { WRITE_REGISTER_ULONG((PULONG)(b + o), v); KeMemoryBarrier(); }

static CHAR g_log[4096];
static VOID Out(const char *fmt, ...)
{
    size_t u = strlen(g_log); va_list ap; UNICODE_STRING n = RTL_CONSTANT_STRING(L"\\SystemRoot\\pipa-llcc-drv.log"); OBJECT_ATTRIBUTES oa; IO_STATUS_BLOCK io; HANDLE h;
    if (u > sizeof(g_log) - 200) { u = 0; }
    va_start(ap, fmt); RtlStringCbVPrintfA(g_log + u, sizeof(g_log) - u, fmt, ap); va_end(ap);
    InitializeObjectAttributes(&oa, &n, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    if (NT_SUCCESS(ZwCreateFile(&h, FILE_GENERIC_WRITE | FILE_WRITE_THROUGH, &oa, &io, NULL, FILE_ATTRIBUTE_NORMAL, FILE_SHARE_READ, FILE_OVERWRITE_IF, FILE_SYNCHRONOUS_IO_NONALERT | FILE_WRITE_THROUGH, NULL, 0))) {
        ZwWriteFile(h, NULL, NULL, NULL, &io, g_log, (ULONG)strlen(g_log), NULL, NULL); ZwClose(h);
    }
}

static VOID Bit(ULONG reg, ULONG id, ULONG on) { ULONG v = R(reg); v = on ? v | (1u << id) : v & ~(1u << id); W(reg, v); }

static VOID Setup(VOID)
{
    ULONG i;
    for (i = 0; i < RTL_NUMBER_OF(T); i++) {
        ULONG id = T[i].id, lines = (ULONG)T[i].kb * 1024 / 4 / 64;     // per bank, in 64 byte lines
        W(0x21004 + 8 * id, T[i].mode | (T[i].fixed << 3) | (T[i].prio << 4) | (lines << 16));
        W(0x21000 + 8 * id, T[i].res | ((ULONG)T[i].bonus << 16));
        Bit(0x21F00, id, 0);
        Bit(0x21F04, id, T[i].retain);
        Bit(0x21F20, id, T[i].wren);
    }
}

static VOID Switch(ULONG id, BOOLEAN on)
{
    ULONG op = (on ? 1u : 2u) << 1, wait = on ? 2u : 1u, i, s = 0;
    W(id * 0x1000, op | 1u);
    W(id * 0x1000, op);
    for (i = 0; i < 2000 && ((s = R(id * 0x1000 + 4)) & wait); i++) KeStallExecutionProcessor(5);
    Out("slice %lu %s: status %08lx%s\r\n", id, on ? "on" : "off", s, (s & wait) ? " NOT DONE" : "");
}

static VOID Apply(ULONG want)
{
    ULONG g, k;
    for (g = 0; g < 3; g++)
        if (((want ^ g_now) >> g) & 1)
            for (k = 0; k < 3; k++) if (kGroup[g][k]) Switch(kGroup[g][k], (want >> g) & 1);
    g_now = want;
}

static ULONG Param(VOID)
{
    UNICODE_STRING key = RTL_CONSTANT_STRING(L"\\Registry\\Machine\\SYSTEM\\CurrentControlSet\\Services\\pipallcc\\Parameters"), v = RTL_CONSTANT_STRING(L"On");
    OBJECT_ATTRIBUTES oa; HANDLE h; ULONG len = 0, r = 0; UCHAR buf[sizeof(KEY_VALUE_PARTIAL_INFORMATION) + 8]; PKEY_VALUE_PARTIAL_INFORMATION i = (PVOID)buf;
    InitializeObjectAttributes(&oa, &key, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    if (!NT_SUCCESS(ZwOpenKey(&h, KEY_READ, &oa))) return 0;
    if (NT_SUCCESS(ZwQueryValueKey(h, &v, KeyValuePartialInformation, buf, sizeof(buf), &len)) && i->Type == REG_DWORD) r = *(ULONG UNALIGNED *)i->Data;
    ZwClose(h);
    return r & 7;
}

static VOID Loop(PVOID c)
{
    LARGE_INTEGER t; t.QuadPart = -20000000ll;
    UNREFERENCED_PARAMETER(c);
    do Apply(Param()); while (KeWaitForSingleObject(&g_stop, Executive, KernelMode, FALSE, &t) == STATUS_TIMEOUT);
    Apply(0);
    PsTerminateSystemThread(STATUS_SUCCESS);
}

static VOID Unload(PDRIVER_OBJECT d)
{
    UNREFERENCED_PARAMETER(d);
    KeSetEvent(&g_stop, 0, FALSE);
    KeWaitForSingleObject(g_thread, Executive, KernelMode, FALSE, NULL);
    ObDereferenceObject(g_thread);
    MmUnmapIoSpace(b, 0x40000);
}

DRIVER_INITIALIZE DriverEntry;
NTSTATUS DriverEntry(PDRIVER_OBJECT drv, PUNICODE_STRING reg)
{
    PHYSICAL_ADDRESS pa; PUCHAR b0; ULONG ver, st, on; HANDLE h; NTSTATUS s;
    UNREFERENCED_PARAMETER(reg);
    pa.QuadPart = 0x09200000ll;
    b0 = MmMapIoSpaceEx(pa, 0x40000, PAGE_READONLY | PAGE_NOCACHE);
    if (!b0) return STATUS_INSUFFICIENT_RESOURCES;
    ver = READ_REGISTER_ULONG((PULONG)(b0 + 0x30000)); st = READ_REGISTER_ULONG((PULONG)(b0 + 0x3000C)); on = READ_REGISTER_ULONG((PULONG)(b0 + 0x1004));
    MmUnmapIoSpace(b0, 0x40000);
    Out("version %08lx, %lu banks, processor slice status %lx\r\n", ver, st >> 28, on);
    if (ver != 0x02000000 || (st >> 28) != 4 || (on & 1)) { Out("not as expected, nothing done\r\n"); return STATUS_NOT_SUPPORTED; }
    pa.QuadPart = BCAST;
    b = MmMapIoSpaceEx(pa, 0x40000, PAGE_READWRITE | PAGE_NOCACHE);
    if (!b) return STATUS_INSUFFICIENT_RESOURCES;
    Setup();
    Out("set up: slice 1 %08lx %08lx, slice 12 %08lx %08lx\r\n", R(0x21008), R(0x2100C), R(0x21060), R(0x21064));
    KeInitializeEvent(&g_stop, NotificationEvent, FALSE);
    s = PsCreateSystemThread(&h, THREAD_ALL_ACCESS, NULL, NULL, NULL, Loop, NULL);
    if (!NT_SUCCESS(s)) { MmUnmapIoSpace(b, 0x40000); return s; }
    ObReferenceObjectByHandle(h, THREAD_ALL_ACCESS, NULL, KernelMode, &g_thread, NULL);
    ZwClose(h);
    drv->DriverUnload = Unload;
    return STATUS_SUCCESS;
}
