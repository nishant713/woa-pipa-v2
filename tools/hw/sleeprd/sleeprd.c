// pipa: read-only evidence of real power-down, from the places Xiaomi's own kernel reads (stock DTB):
//  - APSS profiling units at 0x0B221200 (qcom,rpmh-master-stats): hardware timestamps of the last CPU
//    subsystem power down start/end and power up start/end
//  - AOP sleep records (offset at 0x0C3F0004) and DDR frequency residency (offset at 0x0C3F001C)
// Appends to \SystemRoot\pipa-sleep.log, then fails DriverEntry so it unloads.
#include <ntddk.h>
#include <ntstrsafe.h>
static ULONG R(PUCHAR b, ULONG o) { return READ_REGISTER_ULONG((volatile ULONG *)(b + o)); }
static PUCHAR M(ULONGLONG pa, SIZE_T n) { PHYSICAL_ADDRESS a; a.QuadPart = (LONGLONG)pa; return (PUCHAR)MmMapIoSpaceEx(a, n, PAGE_READONLY | PAGE_NOCACHE); }
static VOID Log(HANDLE h, const char *fmt, ...)
{
    char line[200]; size_t n = 0; IO_STATUS_BLOCK io; va_list va;
    va_start(va, fmt);
    RtlStringCbVPrintfA(line, sizeof(line), fmt, va);
    va_end(va);
    RtlStringCbLengthA(line, sizeof(line), &n);
    ZwWriteFile(h, NULL, NULL, NULL, &io, line, (ULONG)n, NULL, NULL);
}



/* Parameters\\Blocks: which blocks to read, one bit each. Nothing is read without it. */
static ULONG Blocks(PUNICODE_STRING reg)
{
    RTL_QUERY_REGISTRY_TABLE q[2] = { 0 }; WCHAR path[200]; ULONG v = 0, def = 0;
    RtlStringCbPrintfW(path, sizeof(path), L"%wZ\\Parameters", reg);
    q[0].Flags = RTL_QUERY_REGISTRY_DIRECT | RTL_QUERY_REGISTRY_TYPECHECK; q[0].Name = L"Blocks";
    q[0].EntryContext = &v; q[0].DefaultType = (REG_DWORD << RTL_QUERY_REGISTRY_TYPECHECK_SHIFT) | REG_DWORD;
    q[0].DefaultData = &def; q[0].DefaultLength = 4;
    (void)RtlQueryRegistryValues(RTL_REGISTRY_ABSOLUTE, path, q, NULL, NULL);
    return v;
}
NTSTATUS DriverEntry(PDRIVER_OBJECT drv, PUNICODE_STRING reg)
{
    static const char *u[4] = { "down_start", "up_end", "down_end", "up_start" };
    UNICODE_STRING name; OBJECT_ATTRIBUTES oa; IO_STATUS_BLOCK io; HANDLE h; NTSTATUS st;
    PUCHAR p, m; ULONG i, off, n, blk = Blocks(reg);
    UNREFERENCED_PARAMETER(drv); UNREFERENCED_PARAMETER(reg);
    RtlInitUnicodeString(&name, L"\\SystemRoot\\pipa-sleep.log");
    InitializeObjectAttributes(&oa, &name, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    st = ZwCreateFile(&h, FILE_APPEND_DATA | SYNCHRONIZE, &oa, &io, NULL, FILE_ATTRIBUTE_NORMAL,
                      FILE_SHARE_READ, FILE_OPEN_IF, FILE_SYNCHRONOUS_IO_NONALERT | FILE_WRITE_THROUGH, NULL, 0);
    if (!NT_SUCCESS(st)) return st;
    Log(h, "run now=%llu blocks=%x (1 apss, 2 aop records, 4 ddr) cntv_ctl=%llx cntv_cval=%llx\r\n", (ULONG64)_ReadStatusReg(ARM64_CNTVCT), blk,
        (ULONG64)_ReadStatusReg(ARM64_SYSREG(3,3,14,3,1)), (ULONG64)_ReadStatusReg(ARM64_SYSREG(3,3,14,3,2)));
    if (blk & 8) {                                   /* every CPU's own timers */
        ULONG c;
        for (c = 0; c < KeQueryActiveProcessorCountEx(0); c++) {
            GROUP_AFFINITY a, old; ULONG64 now, t[4];
            RtlZeroMemory(&a, sizeof(a)); a.Mask = (KAFFINITY)1 << c;
            KeSetSystemGroupAffinityThread(&a, &old);
            now = (ULONG64)_ReadStatusReg(ARM64_CNTVCT);
            t[0] = (ULONG64)_ReadStatusReg(ARM64_SYSREG(3,3,14,3,1)); t[1] = (ULONG64)_ReadStatusReg(ARM64_SYSREG(3,3,14,3,2));
            t[2] = t[3] = 0;
            if (blk & 16) { t[2] = (ULONG64)_ReadStatusReg(ARM64_SYSREG(3,3,14,2,1)); t[3] = (ULONG64)_ReadStatusReg(ARM64_SYSREG(3,3,14,2,2)); }
            KeRevertToUserGroupAffinityThread(&old);
            Log(h, "cpu%u virt ctl=%llx due=%lld us   phys ctl=%llx due=%lld us\r\n", c, t[0], (LONG64)(t[1] - now) * 10 / 192,
                t[2], (LONG64)(t[3] - now) * 10 / 192);
        }
    }
    if ((blk & 32) && (p = M(0x17C21000ull, 0x1000)) != NULL) {
        ULONG64 now = (ULONG64)_ReadStatusReg(ARM64_CNTVCT);
        Log(h, "frame0 phys ctl=%x due=%lld us virt ctl=%x due=%lld us\r\n", R(p, 0x2C),
            (LONG64)((R(p, 0x20) | ((ULONG64)R(p, 0x24) << 32)) - now) * 10 / 192, R(p, 0x3C), (LONG64)((R(p, 0x30) | ((ULONG64)R(p, 0x34) << 32)) - now) * 10 / 192);
        MmUnmapIoSpace(p, 0x1000);
    }
    if ((blk & 1) && (p = M(0x0B221000ull, 0x1000)) != NULL) {
        for (i = 0; i < 4; i++)
            Log(h, "apss %s en=%08x t=%llu\r\n", u[i], R(p, 0x200 + i * 0x14),
                (ULONG64)R(p, 0x200 + i * 0x14 + 4) | ((ULONG64)R(p, 0x200 + i * 0x14 + 8) << 32));
        for (i = 0; i < 0x60; i += 16) Log(h, "  %03x: %08x %08x %08x %08x\r\n", 0x200 + i, R(p, 0x200 + i), R(p, 0x204 + i), R(p, 0x208 + i), R(p, 0x20C + i));
        MmUnmapIoSpace(p, 0x1000);
    }
    if ((blk & 6) && (m = M(0x0C300000ull, 0x100000)) != NULL) {
        off = R(m, 0xF0004) & 0xFFFFF;
        Log(h, "aoss offset=%x\r\n", off);
        for (i = 0; off && off < 0xFFF00 && i < 3; i++) {
            ULONG b = off + i * 32, t = R(m, b);
            Log(h, "aoss %.4s count=%u in=%llu out=%llu acc=%llu\r\n", (const char *)&t, R(m, b + 4),
                (ULONG64)R(m, b + 8) | ((ULONG64)R(m, b + 12) << 32), (ULONG64)R(m, b + 16) | ((ULONG64)R(m, b + 20) << 32),
                (ULONG64)R(m, b + 24) | ((ULONG64)R(m, b + 28) << 32));
        }
        off = (blk & 4) ? R(m, 0xF001C) & 0xFFFFF : 0;
        Log(h, "ddr table at %x\r\n", off);
        n = off && off < 0xFFE00 ? R(m, off + 4) : 0;
        Log(h, "ddr offset=%x key=%08x entries=%u\r\n", off, off && off < 0xFFE00 ? R(m, off) : 0, n);
        for (i = 0; i < n && i < 24; i++) {
            ULONG b = off + 8 + i * 16;
            Log(h, "ddr name=%08x count=%u ticks=%llu\r\n", R(m, b), R(m, b + 4), (ULONG64)R(m, b + 8) | ((ULONG64)R(m, b + 12) << 32));
        }
        MmUnmapIoSpace(m, 0x100000);
    }
    Log(h, "end\r\n");
    ZwClose(h);
    return STATUS_UNSUCCESSFUL;
}
