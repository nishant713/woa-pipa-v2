// pipa: read-only PSCI residency query. Asks the firmware how often each CPU reached each
// low-power state. Writes \SystemRoot\pipa-psci.log, then fails DriverEntry so it unloads.
#include <ntddk.h>
#include <ntstrsafe.h>
VOID ElishSmc(ULONG64 *regs);

static ULONG64 Smc(ULONG fid, ULONG64 a, ULONG64 b)
{
    ULONG64 r[7] = { fid, a, b, 0, 0, 0, 0 };
    ElishSmc(r);
    return r[0];
}

static VOID Log(HANDLE h, const char *fmt, ...)
{
    char line[200]; size_t n = 0; IO_STATUS_BLOCK io; va_list va;
    va_start(va, fmt);
    RtlStringCbVPrintfA(line, sizeof(line), fmt, va);
    va_end(va);
    RtlStringCbLengthA(line, sizeof(line), &n);
    ZwWriteFile(h, NULL, NULL, NULL, &io, line, (ULONG)n, NULL, NULL);
}

NTSTATUS DriverEntry(PDRIVER_OBJECT drv, PUNICODE_STRING reg)
{
    static const ULONG states[] = { 0x40000003, 0x40000004, 0x40000044, 0x41000044,
                                    0x4100C244, 0x4100C344, 0x4000C344, 0x4100B344 };
    UNICODE_STRING name; OBJECT_ATTRIBUTES oa; IO_STATUS_BLOCK io; HANDLE h; NTSTATUS st;
    ULONG cpu, s; int fc, fr;
    UNREFERENCED_PARAMETER(drv); UNREFERENCED_PARAMETER(reg);

    RtlInitUnicodeString(&name, L"\\SystemRoot\\pipa-psci.log");
    InitializeObjectAttributes(&oa, &name, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    st = ZwCreateFile(&h, FILE_APPEND_DATA | SYNCHRONIZE, &oa, &io, NULL, FILE_ATTRIBUTE_NORMAL,
                      FILE_SHARE_READ, FILE_OPEN_IF, FILE_SYNCHRONOUS_IO_NONALERT | FILE_WRITE_THROUGH, NULL, 0);
    if (!NT_SUCCESS(st)) return st;

    fc = (int)Smc(0x8400000A, 0xC4000010, 0);
    fr = (int)Smc(0x8400000A, 0xC4000011, 0);
    Log(h, "run uptime_ms=%llu version=0x%x stat_count=%d stat_residency=%d\r\n",
        KeQueryUnbiasedInterruptTime() / 10000, (ULONG)Smc(0x84000000, 0, 0), fc, fr);

    if (fc >= 0 && fr >= 0) {
        for (cpu = 0; cpu < 8; cpu++) {
            for (s = 0; s < RTL_NUMBER_OF(states); s++) {
                ULONG64 c = Smc(0xC4000010, (ULONG64)cpu << 8, states[s]);
                ULONG64 r = Smc(0xC4000011, (ULONG64)cpu << 8, states[s]);
                if (c || r)
                    Log(h, "cpu%u state=0x%08x count=%llu residency=%llu\r\n", cpu, states[s], c, r);
            }
        }
    }
    Log(h, "end\r\n");
    ZwClose(h);
    return STATUS_UNSUCCESSFUL;
}
