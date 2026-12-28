// pipa: sets the UFS controller's auto-hibernate idle timer (UFSHCI 3.0 AHIT, 0x18) and logs what the link
// does. The controller announces the feature (CAP bit 23) and Linux uses it on this chip; storufs leaves it
// at 0. A host controller reset (storufs' own recovery) clears it again, and so does a restart.
// Parameters\Ahit: value to write; 0xFFFFFFFF or missing = only look. Appends to \SystemRoot\pipa-ufs.log,
// then fails DriverEntry so it unloads.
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
static ULONG Ahit(PUNICODE_STRING reg)
{
    RTL_QUERY_REGISTRY_TABLE q[2] = { 0 }; WCHAR path[200]; ULONG v = 0xFFFFFFFF, def = 0xFFFFFFFF;
    RtlStringCbPrintfW(path, sizeof(path), L"%wZ\\Parameters", reg);
    q[0].Flags = RTL_QUERY_REGISTRY_DIRECT | RTL_QUERY_REGISTRY_TYPECHECK; q[0].Name = L"Ahit";
    q[0].EntryContext = &v; q[0].DefaultType = (REG_DWORD << RTL_QUERY_REGISTRY_TYPECHECK_SHIFT) | REG_DWORD;
    q[0].DefaultData = &def; q[0].DefaultLength = 4;
    if (!NT_SUCCESS(RtlQueryRegistryValues(RTL_REGISTRY_ABSOLUTE, path, q, NULL, NULL))) return 0xFFFFFFFF;
    return v;
}
NTSTATUS DriverEntry(PDRIVER_OBJECT drv, PUNICODE_STRING reg)
{
    UNICODE_STRING name; OBJECT_ATTRIBUTES oa; IO_STATUS_BLOCK io; HANDLE h; NTSTATUS st; KIRQL q;
    PUCHAR gcc, b; ULONG i, want = Ahit(reg), before, after, done = 0, is[8], hcs[8];
    LARGE_INTEGER w; TIME_FIELDS f; LARGE_INTEGER t, l;
    UNREFERENCED_PARAMETER(drv);
    RtlInitUnicodeString(&name, L"\\SystemRoot\\pipa-ufs.log");
    InitializeObjectAttributes(&oa, &name, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    st = ZwCreateFile(&h, FILE_APPEND_DATA | SYNCHRONIZE, &oa, &io, NULL, FILE_ATTRIBUTE_NORMAL,
                      FILE_SHARE_READ, FILE_OPEN_IF, FILE_SYNCHRONOUS_IO_NONALERT | FILE_WRITE_THROUGH, NULL, 0);
    if (!NT_SUCCESS(st)) return st;
    gcc = M(0x00100000ull, 0x1F0000, PAGE_READONLY);
    b = M(0x01D84000ull, 0x1000, PAGE_READWRITE);
    KeQuerySystemTimePrecise(&t); ExSystemTimeToLocalTime(&t, &l); RtlTimeToTimeFields(&l, &f);
    Log(h, "%02d:%02d:%02d want=%08x\r\n", f.Hour, f.Minute, f.Second, want);
    if (gcc && b && (R(gcc, 0x77004) & 0x80000000u) && !(R(gcc, 0x77018) & 0x80000000u) && !(R(gcc, 0x77010) & 0x80000000u)) {
        w.QuadPart = -500000LL;                                  /* 50 ms: let our own log write finish */
        KeDelayExecutionThread(KernelMode, FALSE, &w);
        before = R(b, 0x18);
        if (want != 0xFFFFFFFF && (R(b, 0) & (1u << 23)) && want <= 0x1FFFu) {
            for (i = 0; i < 200 && !done; i++) {
                KeRaiseIrql(DISPATCH_LEVEL, &q);
                if (!R(b, 0x58) && !R(b, 0x78) && (R(b, 0x30) & 0xFu) == 0xFu) {   /* idle, link up, ready */
                    WRITE_REGISTER_ULONG((volatile ULONG *)(b + 0x18), want);
                    done = 1;
                }
                KeLowerIrql(q);
                if (!done) KeDelayExecutionThread(KernelMode, FALSE, &w);
            }
        }
        for (i = 0; i < 8; i++) {                                /* no disk access in here */
            KeDelayExecutionThread(KernelMode, FALSE, &w);
            is[i] = R(b, 0x20); hcs[i] = R(b, 0x30);
        }
        after = R(b, 0x18);
        Log(h, "ahit %08x -> %08x written=%u hce=%08x uecpa=%08x uecdl=%08x uecn=%08x uect=%08x uecdme=%08x\r\n", before, after, done,
            R(b, 0x34), R(b, 0x38), R(b, 0x3C), R(b, 0x40), R(b, 0x44), R(b, 0x48));
        for (i = 0; i < 8; i++) Log(h, " is=%08x hcs=%08x", is[i], hcs[i]);
        Log(h, "\r\n");
    } else Log(h, "ufs block off\r\n");
    if (b) MmUnmapIoSpace(b, 0x1000);
    if (gcc) MmUnmapIoSpace(gcc, 0x1F0000);
    ZwClose(h);
    return STATUS_UNSUCCESSFUL;
}
