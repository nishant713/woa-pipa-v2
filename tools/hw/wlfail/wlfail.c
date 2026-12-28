// pipa: read-only look at why the QCA6390 rejects its first firmware image (Wi-Fi code 10).
// Logs the SMMU state of the PCIe stream ids 0x1c00/0x1c01 and a CRC of the image buffer that the
// chip reads (physical 0xFDE80000, 256 KB, address from the driver's own trace). Writes nothing to
// hardware. Also dumps the PCIe controller side (clocks, PARF, stream id table, root port and AER) so a
// good and a failed state can be compared. Appends to \SystemRoot\pipa-wlfail.log, then unloads.
#include <ntddk.h>
#include <ntstrsafe.h>
static PUCHAR g_b;
static ULONG R(ULONG o) { return READ_REGISTER_ULONG((volatile ULONG *)(g_b + o)); }
static VOID Log(HANDLE h, const char *fmt, ...)
{
    char line[256]; size_t n = 0; IO_STATUS_BLOCK io; va_list va;
    va_start(va, fmt); RtlStringCbVPrintfA(line, sizeof(line), fmt, va); va_end(va);
    RtlStringCbLengthA(line, sizeof(line), &n);
    ZwWriteFile(h, NULL, NULL, NULL, &io, line, (ULONG)n, NULL, NULL);
}
static ULONG Crc(ULONG c, const UCHAR *p, SIZE_T n)
{
    ULONG k; c = ~c;
    while (n--) { c ^= *p++; for (k = 0; k < 8; k++) c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1))); }
    return ~c;
}
NTSTATUS DriverEntry(PDRIVER_OBJECT drv, PUNICODE_STRING reg)
{
    UNICODE_STRING name; OBJECT_ATTRIBUTES oa; IO_STATUS_BLOCK io; HANDLE h; NTSTATUS st; PHYSICAL_ADDRESS pa;
    LARGE_INTEGER t, l; TIME_FIELDS f; PUCHAR pg; ULONG i;
    UNREFERENCED_PARAMETER(drv); UNREFERENCED_PARAMETER(reg);
    RtlInitUnicodeString(&name, L"\\SystemRoot\\pipa-wlfail.log");
    InitializeObjectAttributes(&oa, &name, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    st = ZwCreateFile(&h, FILE_APPEND_DATA | SYNCHRONIZE, &oa, &io, NULL, FILE_ATTRIBUTE_NORMAL,
                      FILE_SHARE_READ, FILE_OPEN_IF, FILE_SYNCHRONOUS_IO_NONALERT | FILE_WRITE_THROUGH, NULL, 0);
    if (!NT_SUCCESS(st)) return st;
    KeQuerySystemTimePrecise(&t); ExSystemTimeToLocalTime(&t, &l); RtlTimeToTimeFields(&l, &f);
    Log(h, "%02d:%02d:%02d run\r\n", f.Hour, f.Minute, f.Second);
    pa.QuadPart = 0x15000000ll;
    g_b = (PUCHAR)MmMapIoSpaceEx(pa, 0x100000, PAGE_READWRITE | PAGE_NOCACHE);
    if (g_b) {
        ULONG id0 = R(0x20), id1 = R(0x24), nsmr = id0 & 0xFF, ncb = id1 & 0xFF, psz = (id1 >> 31) ? 0x10000u : 0x1000u;
        ULONG cbo = psz * (1u << (((id1 >> 28) & 7) + 1));
        Log(h, "scr0=%08x gfar=%08x:%08x gfsr=%08x gfsynr=%08x %08x\r\n", R(0), R(0x44), R(0x40), R(0x48), R(0x50), R(0x54));
        for (i = 0; i < nsmr && nsmr <= 128; i++) {
            ULONG smr = R(0x800 + 4 * i), s2 = R(0xC00 + 4 * i), cb = s2 & 0xFF, sid = smr & 0x7FFF, mask = (smr >> 16) & 0x7FFF;
            if (!(smr >> 31) || (((sid ^ 0x1c00) & ~mask) && ((sid ^ 0x1c01) & ~mask))) continue;
            Log(h, "smr%u=%08x s2cr=%08x", i, smr, s2);
            if (((s2 >> 16) & 3) == 0 && cb < ncb && cbo + (cb + 1) * psz <= 0x100000) {
                ULONG c = cbo + cb * psz;
                Log(h, " cb%u cbar=%08x sctlr=%08x fsr=%08x far=%08x:%08x fsynr0=%08x ttbr0=%08x:%08x", cb, R(psz + 4 * cb),
                    R(c), R(c + 0x58), R(c + 0x64), R(c + 0x60), R(c + 0x68), R(c + 0x24), R(c + 0x20));
            }
            Log(h, "\r\n");
        }
        MmUnmapIoSpace(g_b, 0x100000);
    }
    {   /* PCIe host side; clocks first, the rest only if the controller is powered and clocked */
        static const ULONG gcc[] = { 0x6b004, 0x6b010, 0x6b014, 0x6b01c, 0x6b024, 0x6b028, 0x6b02c, 0x6c014, 0x6f02c, 0x8d058, 0x9000c };
        static const ULONG parf[] = { 0x00, 0x20, 0x24, 0x34, 0x38, 0x40, 0x4c, 0x50, 0x168, 0x16c, 0x174, 0x178, 0x1a8, 0x1ac, 0x1b0,
            0x224, 0x22c, 0x230, 0x234, 0x24c, 0x350, 0x358, 0x35c, 0x3d4, 0x634, 0x1000, 0x2c00 };
        PUCHAR save = g_b, g, p, d; ULONG on = 0, k = 0;
        pa.QuadPart = 0x100000; g = (PUCHAR)MmMapIoSpaceEx(pa, 0x91000, PAGE_READWRITE | PAGE_NOCACHE);
        if (g) {
            g_b = g; Log(h, "gcc ");
            for (i = 0; i < RTL_NUMBER_OF(gcc); i++) Log(h, " %05x=%08x", gcc[i], R(gcc[i]));
            on = (R(0x6b004) >> 31) && !(R(0x6b024) >> 31) && !(R(0x6b014) >> 31) && !(R(0x6b01c) >> 31);
            Log(h, " usable=%u\r\n", on); MmUnmapIoSpace(g, 0x91000);
        }
        pa.QuadPart = 0x1C00000; p = on ? (PUCHAR)MmMapIoSpaceEx(pa, 0x3000, PAGE_READWRITE | PAGE_NOCACHE) : NULL;
        if (p) {
            g_b = p; Log(h, "parf");
            for (i = 0; i < RTL_NUMBER_OF(parf); i++) Log(h, " %x=%08x", parf[i], R(parf[i]));
            Log(h, "\r\nsidtab");
            for (i = 0; i < 0x400; i += 4) { ULONG v = R(0x2000 + i); if (v && k < 24) { Log(h, " [%02x]=%08x", i / 4, v); k++; } }
            Log(h, " shown=%u\r\n", k);
            on = (R(0x1b0) & 0x3f) == 0x11 || (R(0x1b0) & 0x3f) >= 0x12;
            MmUnmapIoSpace(p, 0x3000);
        } else on = 0;
        pa.QuadPart = 0x60000000; d = on ? (PUCHAR)MmMapIoSpaceEx(pa, 0x1000, PAGE_READWRITE | PAGE_NOCACHE) : NULL;
        if (d) {
            g_b = d;
            for (i = 0; i < 0x1C0; i += 4) Log(h, "%s%08x", (i & 31) ? " " : i ? "\r\n rp " : " rp ", R(i));
            Log(h, "\r\n pl");
            for (i = 0x700; i < 0x740; i += 4) Log(h, " %08x", R(i));
            Log(h, "\r\n 80c=%08x 8bc=%08x 8e0=%08x %08x %08x\r\n", R(0x80c), R(0x8bc), R(0x8e0), R(0x8e4), R(0x8e8));
            MmUnmapIoSpace(d, 0x1000);
        }
        g_b = save;
    }
    pg = (PUCHAR)ExAllocatePool2(POOL_FLAG_NON_PAGED, 0x1000, 'fliw');
    if (pg) {
        ULONG crc = 0, bad = 0, p4[4] = { 0 }; SIZE_T got; MM_COPY_ADDRESS a;
        for (i = 0; i < 64; i++) {
            a.PhysicalAddress.QuadPart = 0xFDE80000ll + i * 0x1000ll; got = 0;
            if (!NT_SUCCESS(MmCopyMemory(pg, a, 0x1000, MM_COPY_MEMORY_PHYSICAL, &got)) || got != 0x1000) { bad++; continue; }
            if (!i) RtlCopyMemory(p4, pg, 16);
            Log(h, "%s%08x", (i & 7) ? " " : "\r\n page crc ", Crc(0, pg, 0x1000));
            crc = Crc(crc, pg, 0x1000);
        }
        Log(h, "\r\nimage buffer crc=%08x unread=%u first=%08x %08x %08x %08x\r\n", crc, bad, p4[0], p4[1], p4[2], p4[3]);
        ExFreePoolWithTag(pg, 'fliw');
    }
    Log(h, "end\r\n");
    ZwClose(h);
    return STATUS_UNSUCCESSFUL;
}
