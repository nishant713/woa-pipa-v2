// pipa: PCIe0 BDF-to-SID table (PARF 0x2000, 256 words). It is SRAM without a reset value; our UEFI
// never filled it, so the QCA6390's memory requests were looked up in random data (Wi-Fi code 10).
// Mode 2 does what Linux qcom_pcie_config_sid_1_9_0 does with sm8250's iommu-map
// <0x0 smmu 0x1c00 1>, <0x100 smmu 0x1c01 1>: bypass off, all zero, two entries. Mode 1 only looks.
// Log \SystemRoot\pipa-sidfix.log, Parameters\Result 1 = table as wanted.
#include <ntddk.h>
#include <ntstrsafe.h>
static PUCHAR g_b;
static ULONG R(ULONG o) { return READ_REGISTER_ULONG((volatile ULONG *)(g_b + o)); }
static VOID W(ULONG o, ULONG v) { WRITE_REGISTER_ULONG((volatile ULONG *)(g_b + o), v); }
static VOID Log(HANDLE h, const char *fmt, ...)
{
    char line[256]; size_t n = 0; IO_STATUS_BLOCK io; va_list va;
    va_start(va, fmt); RtlStringCbVPrintfA(line, sizeof(line), fmt, va); va_end(va);
    RtlStringCbLengthA(line, sizeof(line), &n);
    ZwWriteFile(h, NULL, NULL, NULL, &io, line, (ULONG)n, NULL, NULL);
}
/* crc8, polynomial 7, msb first, over the big endian BDF */
static ULONG Hash(ULONG bdf)
{
    ULONG c = 0, i, k; UCHAR b[2]; b[0] = (UCHAR)(bdf >> 8); b[1] = (UCHAR)bdf;
    for (i = 0; i < 2; i++) { c ^= b[i]; for (k = 0; k < 8; k++) c = (c & 0x80) ? ((c << 1) ^ 7) & 0xFF : (c << 1) & 0xFF; }
    return c;
}
static VOID Look(HANDLE h, const char *m)
{
    ULONG i, nz = 0, b, e, n, x;
    for (i = 0; i < 256; i++) nz += R(0x2000 + 4 * i) != 0;
    Log(h, "%s cfg=%08x nonzero=%u", m, R(0x2c00), nz);
    for (b = 0; b <= 0x100; b += 0x100) {        /* follow the lookup for root port (0:0.0) and chip (1:0.0) */
        Log(h, " | bdf %03x:", b);
        for (x = Hash(b), n = 0; n < 12; n++) {
            e = R(0x2000 + 4 * x); Log(h, " [%02x]=%08x", x, e);
            if ((e >> 16) == b && (e || !b)) { Log(h, " sid+%u", (e >> 8) & 0xFF); break; }
            if (!(e & 0xFF)) { Log(h, " end"); break; }
            x = e & 0xFF;
        }
        if (n == 12) Log(h, " ...");
    }
    Log(h, "\r\n");
}
NTSTATUS DriverEntry(PDRIVER_OBJECT drv, PUNICODE_STRING reg)
{
    UNICODE_STRING name; OBJECT_ATTRIBUTES oa; IO_STATUS_BLOCK io; HANDLE h; NTSTATUS st; PHYSICAL_ADDRESS pa;
    RTL_QUERY_REGISTRY_TABLE q[2] = { 0 }; WCHAR path[200]; ULONG mode = 0, def = 0, res = 0, i, on = 0; PUCHAR g;
    LARGE_INTEGER t, l; TIME_FIELDS f;
    UNREFERENCED_PARAMETER(drv);
    RtlStringCbPrintfW(path, sizeof(path), L"%wZ\\Parameters", reg);
    q[0].Flags = RTL_QUERY_REGISTRY_DIRECT | RTL_QUERY_REGISTRY_TYPECHECK; q[0].Name = L"Mode"; q[0].EntryContext = &mode;
    q[0].DefaultType = (REG_DWORD << RTL_QUERY_REGISTRY_TYPECHECK_SHIFT) | REG_DWORD; q[0].DefaultData = &def; q[0].DefaultLength = 4;
    (void)RtlQueryRegistryValues(RTL_REGISTRY_ABSOLUTE, path, q, NULL, NULL);
    RtlInitUnicodeString(&name, L"\\SystemRoot\\pipa-sidfix.log");
    InitializeObjectAttributes(&oa, &name, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    st = ZwCreateFile(&h, FILE_APPEND_DATA | SYNCHRONIZE, &oa, &io, NULL, FILE_ATTRIBUTE_NORMAL,
                      FILE_SHARE_READ, FILE_OPEN_IF, FILE_SYNCHRONOUS_IO_NONALERT | FILE_WRITE_THROUGH, NULL, 0);
    if (!NT_SUCCESS(st)) return st;
    KeQuerySystemTimePrecise(&t); ExSystemTimeToLocalTime(&t, &l); RtlTimeToTimeFields(&l, &f);
    Log(h, "%02d:%02d:%02d mode=%u ", f.Hour, f.Minute, f.Second, mode);
    pa.QuadPart = 0x16B000; g = (PUCHAR)MmMapIoSpaceEx(pa, 0x1000, PAGE_READWRITE | PAGE_NOCACHE);
    if (g) { g_b = g; on = (R(4) >> 31) && !(R(0x24) >> 31) && !(R(0x14) >> 31); MmUnmapIoSpace(g, 0x1000); }
    pa.QuadPart = 0x1C00000; g_b = on ? (PUCHAR)MmMapIoSpaceEx(pa, 0x3000, PAGE_READWRITE | PAGE_NOCACHE) : NULL;
    if (g_b) {
        Look(h, "found");
        if (mode == 2) {
            W(0x2c00, R(0x2c00) & ~1u);
            for (i = 0; i < 256; i++) W(0x2000 + 4 * i, 0);
            W(0x2000 + 4 * Hash(0x000), 0x00000000u);              /* bdf 0:0.0 -> 0x1c00 + 0, all zero as in Linux */
            W(0x2000 + 4 * Hash(0x100), 0x01000100u);              /* bdf 1:0.0 -> 0x1c00 + 1 */
            KeMemoryBarrier();
            for (res = 1, i = 0; i < 256; i++) res &= R(0x2000 + 4 * i) == (i == Hash(0x100) ? 0x01000100u : 0u);
            Look(h, "now  ");
        }
        MmUnmapIoSpace(g_b, 0x3000);
    } else Log(h, "controller not powered\r\n");
    RtlWriteRegistryValue(RTL_REGISTRY_ABSOLUTE, path, L"Result", REG_DWORD, &res, sizeof(res));
    ZwClose(h);
    return STATUS_UNSUCCESSFUL;
}
