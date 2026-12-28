// pipa: memory attributes of the PCIe (Wi-Fi) SMMU context bank that pipapwr set up without
// translation (SCTLR 0xE0). Mode 2: the chip's reads and writes become write-back cacheable and
// inner shareable, so they snoop the CPU caches (what stock Android and Linux rely on with
// dma-coherent). Mode 3: back to 0xE0. Mode 1: only look. Touches no other register, and only the
// bank used by stream ids 0x1c00 and 0x1c01. Run it with the Wi-Fi adapter disabled.
// Log \SystemRoot\pipa-smmu.log, Parameters\Result 1 = value in place, 0 = nothing done.
#include <ntddk.h>
#include <ntstrsafe.h>
#define OLDV 0x000000E0u                       /* CFRE CFIE CFCFG, M=0 */
#define NEWV (OLDV | (0xFu << 16) | (1u << 20) | (2u << 22))   /* MemAttr WB/WB, MTCFG, SHCFG inner */
static PUCHAR g_b;
static ULONG R(ULONG o) { return READ_REGISTER_ULONG((volatile ULONG *)(g_b + o)); }
static VOID Log(HANDLE h, const char *fmt, ...)
{
    char line[256]; size_t n = 0; IO_STATUS_BLOCK io; va_list va;
    va_start(va, fmt); RtlStringCbVPrintfA(line, sizeof(line), fmt, va); va_end(va);
    RtlStringCbLengthA(line, sizeof(line), &n);
    ZwWriteFile(h, NULL, NULL, NULL, &io, line, (ULONG)n, NULL, NULL);
}
NTSTATUS DriverEntry(PDRIVER_OBJECT drv, PUNICODE_STRING reg)
{
    UNICODE_STRING name; OBJECT_ATTRIBUTES oa; IO_STATUS_BLOCK io; HANDLE h; NTSTATUS st; PHYSICAL_ADDRESS pa;
    RTL_QUERY_REGISTRY_TABLE q[2] = { 0 }; WCHAR path[200]; ULONG mode = 0, def = 0, res = 0, i, cb0 = 0xFFFF, cb1 = 0xFFFF;
    LARGE_INTEGER t, l; TIME_FIELDS f;
    UNREFERENCED_PARAMETER(drv);
    RtlStringCbPrintfW(path, sizeof(path), L"%wZ\\Parameters", reg);
    q[0].Flags = RTL_QUERY_REGISTRY_DIRECT | RTL_QUERY_REGISTRY_TYPECHECK; q[0].Name = L"Mode"; q[0].EntryContext = &mode;
    q[0].DefaultType = (REG_DWORD << RTL_QUERY_REGISTRY_TYPECHECK_SHIFT) | REG_DWORD; q[0].DefaultData = &def; q[0].DefaultLength = 4;
    (void)RtlQueryRegistryValues(RTL_REGISTRY_ABSOLUTE, path, q, NULL, NULL);
    RtlInitUnicodeString(&name, L"\\SystemRoot\\pipa-smmu.log");
    InitializeObjectAttributes(&oa, &name, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    st = ZwCreateFile(&h, FILE_APPEND_DATA | SYNCHRONIZE, &oa, &io, NULL, FILE_ATTRIBUTE_NORMAL,
                      FILE_SHARE_READ, FILE_OPEN_IF, FILE_SYNCHRONOUS_IO_NONALERT | FILE_WRITE_THROUGH, NULL, 0);
    if (!NT_SUCCESS(st)) return st;
    KeQuerySystemTimePrecise(&t); ExSystemTimeToLocalTime(&t, &l); RtlTimeToTimeFields(&l, &f);
    pa.QuadPart = 0x15000000ll;
    g_b = (PUCHAR)MmMapIoSpaceEx(pa, 0x100000, PAGE_READWRITE | PAGE_NOCACHE);
    if (g_b) {
        ULONG nsmr = R(0x20) & 0xFF, id1 = R(0x24), ncb = id1 & 0xFF, psz = (id1 >> 31) ? 0x10000u : 0x1000u;
        ULONG c = psz * (1u << (((id1 >> 28) & 7) + 1)), users = 0, old;
        for (i = 0; i < nsmr && nsmr <= 128; i++) {
            ULONG smr = R(0x800 + 4 * i), s2 = R(0xC00 + 4 * i);
            if (!(smr >> 31) || ((s2 >> 16) & 3)) continue;
            if ((smr & 0x7FFF7FFF) == 0x1c00) cb0 = s2 & 0xFF;
            if ((smr & 0x7FFF7FFF) == 0x1c01) cb1 = s2 & 0xFF;
        }
        for (i = 0; i < nsmr && nsmr <= 128; i++)
            if ((R(0x800 + 4 * i) >> 31) && !((R(0xC00 + 4 * i) >> 16) & 3) && (R(0xC00 + 4 * i) & 0xFF) == cb1) users++;
        if (cb0 == cb1 && cb1 < ncb && users == 2 && c + (cb1 + 1) * psz <= 0x100000) {
            ULONG want = mode == 2 ? NEWV : mode == 3 ? OLDV : 0;
            c += cb1 * psz; old = R(c);
            if (want && (old == OLDV || old == NEWV)) {
                WRITE_REGISTER_ULONG((volatile ULONG *)(g_b + c), want);
                KeMemoryBarrier();
                res = R(c) == want;
            }
            Log(h, "%02d:%02d:%02d mode=%u cb%u sctlr %08x -> %08x fsr=%08x result=%u\r\n", f.Hour, f.Minute, f.Second, mode, cb1, old, R(c), R(c + 0x58), res);
        } else Log(h, "bank not as expected: cb %x %x users %u\r\n", cb0, cb1, users);
        MmUnmapIoSpace(g_b, 0x100000);
    }
    RtlWriteRegistryValue(RTL_REGISTRY_ABSOLUTE, path, L"Result", REG_DWORD, &res, sizeof(res));
    ZwClose(h);
    return STATUS_UNSUCCESSFUL;
}
