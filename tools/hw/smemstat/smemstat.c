// pipa: read-only dump of the low-power "sleep stats" records in shared memory (SMEM),
// layout as Linux drivers/soc/qcom/{smem,qcom_stats}.c. Only touches the partition table, the
// global heap and partitions that APPS is a member of. Writes \SystemRoot\pipa-smem.log,
// then fails DriverEntry so it unloads.
#include <ntddk.h>
#include <ntstrsafe.h>

#define SMEM_PA   0x80900000ull
#define SMEM_SIZE 0x200000u
static const UCHAR *g_smem;

static ULONG R32(ULONG off) { return off + 4 <= SMEM_SIZE ? READ_REGISTER_ULONG((volatile ULONG *)(g_smem + (off & ~3u))) : 0; }
static ULONG64 R64(ULONG off) { return (ULONG64)R32(off) | ((ULONG64)R32(off + 4) << 32); }
static VOID Log(HANDLE h, const char *fmt, ...)
{
    char line[200]; size_t n = 0; IO_STATUS_BLOCK io; va_list va;
    va_start(va, fmt);
    RtlStringCbVPrintfA(line, sizeof(line), fmt, va);
    va_end(va);
    RtlStringCbLengthA(line, sizeof(line), &n);
    ZwWriteFile(h, NULL, NULL, NULL, &io, line, (ULONG)n, NULL, NULL);
}


static const struct { const char *name; ULONG item; } g_items[] = {
    {"apss",631},{"modem",605},{"adsp",606},{"cdsp",607},{"slpi",608},{"gpu",609},{"display",610} };

static VOID Show(HANDLE h, ULONG where, ULONG item, ULONG data)
{
    ULONG i;
    for (i = 0; i < RTL_NUMBER_OF(g_items); i++)
        if (g_items[i].item == item)
            Log(h, "%s hosts=0x%08x off=0x%x count=%u last_in=%llu last_out=%llu total=%llu\r\n",
                g_items[i].name, where, data, R32(data + 4), R64(data + 8), R64(data + 16), R64(data + 24));
}

static VOID Partition(HANDLE h, ULONG base, ULONG size, ULONG cl)
{
    ULONG hosts = R32(base + 4), freeU = R32(base + 12), freeC = R32(base + 16);
    ULONG e, n, hdr;
    if (R32(base) != 0x54525024u || freeU > size || freeC > size) { Log(h, "bad partition at 0x%x\r\n", base); return; }
    for (e = base + 32, n = 0; e < base + freeU && n < 1024; n++) {
        ULONG sz = R32(e + 4), pad = R32(e + 8) >> 16;
        if ((R32(e) & 0xFFFF) != 0xA5A5 || sz > size || pad > size) break;
        Show(h, hosts, R32(e) >> 16, e + 16 + pad);
        e += 16 + pad + sz;
    }
    hdr = cl ? (16 + cl - 1) / cl * cl : 16;
    for (e = base + size - hdr, n = 0; e > base + freeC && n < 1024; n++) {
        ULONG sz = R32(e + 4);
        if ((R32(e) & 0xFFFF) != 0xA5A5 || sz > size || sz + hdr > e - base) break;
        Show(h, hosts, R32(e) >> 16, e - sz);
        e -= sz + hdr;
    }
}
NTSTATUS DriverEntry(PDRIVER_OBJECT drv, PUNICODE_STRING reg)
{
    UNICODE_STRING name; OBJECT_ATTRIBUTES oa; IO_STATUS_BLOCK io; HANDLE h; NTSTATUS st;
    PHYSICAL_ADDRESS pa; ULONG i, num, pt = SMEM_SIZE - 0x1000;
    UNREFERENCED_PARAMETER(drv); UNREFERENCED_PARAMETER(reg);

    RtlInitUnicodeString(&name, L"\\SystemRoot\\pipa-smem.log");
    InitializeObjectAttributes(&oa, &name, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    st = ZwCreateFile(&h, FILE_APPEND_DATA | SYNCHRONIZE, &oa, &io, NULL, FILE_ATTRIBUTE_NORMAL,
                      FILE_SHARE_READ, FILE_OPEN_IF, FILE_SYNCHRONOUS_IO_NONALERT | FILE_WRITE_THROUGH, NULL, 0);
    if (!NT_SUCCESS(st)) return st;

    pa.QuadPart = SMEM_PA;
    g_smem = (const UCHAR *)MmMapIoSpaceEx(pa, SMEM_SIZE, PAGE_READONLY | PAGE_NOCACHE);
    if (!g_smem) { Log(h, "map failed\r\n"); ZwClose(h); return STATUS_UNSUCCESSFUL; }

    num = R32(pt + 8);
    Log(h, "run now=%llu freq=19200000 ptable_magic=0x%08x parts=%u\r\n",
        (ULONG64)_ReadStatusReg(ARM64_CNTVCT), R32(pt), num);
    if (R32(pt) == 0x434F5424u && num <= 64) {
        for (i = 0; i < num; i++) {
            ULONG e = pt + 32 + i * 48, off = R32(e), size = R32(e + 4), hosts = R32(e + 12), cl = R32(e + 16);
            ULONG h0 = hosts & 0xFFFF, h1 = hosts >> 16;
            BOOLEAN mine = h0 == 0 || h1 == 0 || (h0 == 0xFFFE && h1 == 0xFFFE);
            if (!off || !size || off + size > SMEM_SIZE) continue;
            Log(h, "part %u/%u off=0x%x size=0x%x %s\r\n", h0, h1, off, size, mine ? "read" : "skipped");
            if (mine) Partition(h, off, size, cl);
        }
    }
    for (i = 0; i < RTL_NUMBER_OF(g_items); i++) {   /* legacy global heap */
        ULONG t = 208 + g_items[i].item * 16;
        if (g_items[i].item < 512 && R32(t) == 1 && R32(t + 4) < SMEM_SIZE && !(R32(t + 12) & ~3u))
            Show(h, 0, g_items[i].item, R32(t + 4));
    }
    MmUnmapIoSpace((PVOID)g_smem, SMEM_SIZE);
    Log(h, "end\r\n");
    ZwClose(h);
    return STATUS_UNSUCCESSFUL;
}
