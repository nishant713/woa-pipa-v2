// pipa: drives four known enable pins, for standby power measurements: gpio20 WLAN_EN, gpio21 BT_EN,
// gpio130/131 display bias +/-5.5 V (Linux sm8250-xiaomi-pipa.dts). Parameters\\Low = bit mask of the
// pins to drive low, Parameters\\High = pins to drive high (bit 0 gpio20, 1 gpio21, 2 gpio130, 3 gpio131).
// Only acts on pins that are already plain gpio outputs. Logs to \\SystemRoot\\pipa-pin.log, then unloads.
#include <ntddk.h>
#include <ntstrsafe.h>
static ULONG R(PUCHAR b, ULONG o) { return READ_REGISTER_ULONG((volatile ULONG *)(b + o)); }
static PUCHAR M(ULONGLONG pa, SIZE_T n, ULONG p) { PHYSICAL_ADDRESS a; a.QuadPart = (LONGLONG)pa; return (PUCHAR)MmMapIoSpaceEx(a, n, p | PAGE_NOCACHE); }
static VOID Log(HANDLE h, const char *fmt, ...)
{
    char line[320]; size_t n = 0; IO_STATUS_BLOCK io; va_list va;
    va_start(va, fmt);
    RtlStringCbVPrintfA(line, sizeof(line), fmt, va);
    va_end(va);
    RtlStringCbLengthA(line, sizeof(line), &n);
    ZwWriteFile(h, NULL, NULL, NULL, &io, line, (ULONG)n, NULL, NULL);
}
static ULONG P(PUNICODE_STRING reg, PCWSTR n)
{
    RTL_QUERY_REGISTRY_TABLE q[2] = { 0 }; WCHAR path[200]; ULONG v = 0, def = 0;
    RtlStringCbPrintfW(path, sizeof(path), L"%wZ\\Parameters", reg);
    q[0].Flags = RTL_QUERY_REGISTRY_DIRECT | RTL_QUERY_REGISTRY_TYPECHECK; q[0].Name = (PWSTR)n;
    q[0].EntryContext = &v; q[0].DefaultType = (REG_DWORD << RTL_QUERY_REGISTRY_TYPECHECK_SHIFT) | REG_DWORD;
    q[0].DefaultData = &def; q[0].DefaultLength = 4;
    if (!NT_SUCCESS(RtlQueryRegistryValues(RTL_REGISTRY_ABSOLUTE, path, q, NULL, NULL))) return 0;
    return v;
}
static const struct { ULONG pin; ULONGLONG tile; } g_pin[4] = {
    {20u, 0x0F900000ull},
    {21u, 0x0F900000ull},
    {130u, 0x0F500000ull},
    {131u, 0x0F500000ull}
};
NTSTATUS DriverEntry(PDRIVER_OBJECT drv, PUNICODE_STRING reg)
{
    UNICODE_STRING name; OBJECT_ATTRIBUTES oa; IO_STATUS_BLOCK io; HANDLE h; NTSTATUS st;
    ULONG i, low = P(reg, L"Low"), high = P(reg, L"High"); LARGE_INTEGER t, l, w; TIME_FIELDS f;
    UNREFERENCED_PARAMETER(drv);
    RtlInitUnicodeString(&name, L"\\SystemRoot\\pipa-pin.log");
    InitializeObjectAttributes(&oa, &name, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    st = ZwCreateFile(&h, FILE_APPEND_DATA | SYNCHRONIZE, &oa, &io, NULL, FILE_ATTRIBUTE_NORMAL,
                      FILE_SHARE_READ, FILE_OPEN_IF, FILE_SYNCHRONOUS_IO_NONALERT | FILE_WRITE_THROUGH, NULL, 0);
    if (!NT_SUCCESS(st)) return st;
    KeQuerySystemTimePrecise(&t); ExSystemTimeToLocalTime(&t, &l); RtlTimeToTimeFields(&l, &f);
    Log(h, "%02d:%02d:%02d low=%x high=%x", f.Hour, f.Minute, f.Second, low, high);
    for (i = 4; i-- > 0;) {                                      /* 131 (negative bias) before 130 */
        ULONG c, a, b;
        PUCHAR p = M(g_pin[i].tile + 0x1000ull * g_pin[i].pin, 0x1000, PAGE_READWRITE);
        if (!p) continue;
        c = R(p, 0); b = R(p, 4);
        if (!((low & high) & (1u << i)) && ((low | high) & (1u << i)) && (c & (1u << 9)) && !(c & 0x3Cu)) {
            WRITE_REGISTER_ULONG((volatile ULONG *)(p + 4), (high & (1u << i)) ? 2u : 0u);
            w.QuadPart = -50000LL; KeDelayExecutionThread(KernelMode, FALSE, &w);
        }
        a = R(p, 4);
        Log(h, " | gpio%u ctl=%03x io %x->%x", g_pin[i].pin, c, b, a);
        MmUnmapIoSpace(p, 0x1000);
    }
    Log(h, "\r\n");
    ZwClose(h);
    return STATUS_UNSUCCESSFUL;
}
