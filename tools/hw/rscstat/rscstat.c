// pipa: read-only dump of the APSS RSC (HLOS DRV2 at 0x18220000, SM8250 layout: TCS base 0xD00,
// stride 0x2A0, command stride 0x14). The RSC runs the sleep TCS by itself when the CPU subsystem
// power-collapses and the wake TCS on the way out; CMD_STATUS (bit 8 issued, bit 16 completed)
// shows whether that ever happened. Appends to \SystemRoot\pipa-rsc.log, then fails DriverEntry
// so it unloads. Reads only.
#include <ntddk.h>
#include <ntstrsafe.h>
static const UCHAR *g_r;
static ULONG R(ULONG off) { return READ_REGISTER_ULONG((volatile ULONG *)(g_r + off)); }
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
    UNICODE_STRING name; OBJECT_ATTRIBUTES oa; IO_STATUS_BLOCK io; HANDLE h; NTSTATUS st;
    PHYSICAL_ADDRESS pa; ULONG t, c, cfg;
    UNREFERENCED_PARAMETER(drv); UNREFERENCED_PARAMETER(reg);

    RtlInitUnicodeString(&name, L"\\SystemRoot\\pipa-rsc.log");
    InitializeObjectAttributes(&oa, &name, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    st = ZwCreateFile(&h, FILE_APPEND_DATA | SYNCHRONIZE, &oa, &io, NULL, FILE_ATTRIBUTE_NORMAL,
                      FILE_SHARE_READ, FILE_OPEN_IF, FILE_SYNCHRONOUS_IO_NONALERT | FILE_WRITE_THROUGH, NULL, 0);
    if (!NT_SUCCESS(st)) return st;
    pa.QuadPart = 0x18220000ull;
    g_r = (const UCHAR *)MmMapIoSpaceEx(pa, 0x3000, PAGE_READONLY | PAGE_NOCACHE);
    if (!g_r) { Log(h, "map failed\r\n"); ZwClose(h); return STATUS_UNSUCCESSFUL; }
    cfg = R(0xC);
    Log(h, "run now=%llu id=0x%08x cfg=0x%08x solver=0x%08x irq_en=0x%x irq_st=0x%x\r\n",
        (ULONG64)_ReadStatusReg(ARM64_CNTVCT), R(0), cfg, R(4), R(0xD00), R(0xD04));
    if (((R(0) >> 16) & 0xFF) == 2 && ((cfg >> 12) & 0x3F) == 8) {
        for (t = 0; t < 8; t++) {
            ULONG b0 = 0xD00 + t * 0x2A0, en = R(b0 + 0x1C);
            Log(h, "tcs%u ctl=0x%x status=0x%x wait=0x%x enable=0x%x\r\n", t, R(b0 + 0x14), R(b0 + 0x18), R(b0 + 0x10), en);
            for (c = 0; c < 16; c++) {
                ULONG m = b0 + c * 0x14, ad = R(m + 0x34), cs = R(m + 0x3C);
                if (ad || cs || (en & (1u << c)))
                    Log(h, "  cmd%u en=%u addr=0x%05x data=0x%08x cmd_status=0x%05x\r\n",
                        c, (en >> c) & 1, ad, R(m + 0x38), cs);
            }
        }
    }
    MmUnmapIoSpace((PVOID)g_r, 0x3000);
    Log(h, "end\r\n");
    ZwClose(h);
    return STATUS_UNSUCCESSFUL;
}
