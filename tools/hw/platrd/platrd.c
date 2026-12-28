// pipa: read-only look at how awake the Wi-Fi PCIe link, UFS link and USB controller are.
// Each block is only read when its GCC bus clock and power domain are on.
// Appends to \SystemRoot\pipa-plat.log, then fails DriverEntry so it unloads.
#include <ntddk.h>
#include <ntstrsafe.h>
static ULONG R(PUCHAR b, ULONG o) { return READ_REGISTER_ULONG((volatile ULONG *)(b + o)); }
static PUCHAR M(ULONGLONG pa, SIZE_T n) { PHYSICAL_ADDRESS a; a.QuadPart = (LONGLONG)pa; return (PUCHAR)MmMapIoSpaceEx(a, n, PAGE_READONLY | PAGE_NOCACHE); }
static VOID Log(HANDLE h, const char *fmt, ...)
{
    char line[320]; size_t n = 0; IO_STATUS_BLOCK io; va_list va;
    va_start(va, fmt);
    RtlStringCbVPrintfA(line, sizeof(line), fmt, va);
    va_end(va);
    RtlStringCbLengthA(line, sizeof(line), &n);
    ZwWriteFile(h, NULL, NULL, NULL, &io, line, (ULONG)n, NULL, NULL);
}



static ULONG g_lnk;
static VOID Caps(HANDLE h, const char *tag, PUCHAR c)
{
    ULONG p = R(c, 0x34) & 0xFC, n, v;
    Log(h, "%s id=%08x cmdsts=%08x class=%08x\r\n", tag, R(c, 0), R(c, 4), R(c, 8));
    for (n = 0; p && n < 20; n++) {
        v = R(c, p);
        if ((v & 0xFF) == 0x10) g_lnk = R(c, p + 0x10);
        if ((v & 0xFF) == 0x10)
            Log(h, "%s pcie cap@%x lnkcap=%08x lnkctl/sts=%08x devctl2=%08x lnkctl2=%08x\r\n", tag, p, R(c, p + 0xC), R(c, p + 0x10), R(c, p + 0x28), R(c, p + 0x30));
        if ((v & 0xFF) == 0x01) Log(h, "%s pm cap@%x pmcsr=%08x\r\n", tag, p, R(c, p + 4));
        p = (v >> 8) & 0xFC;
    }
    for (p = 0x100, n = 0; p && n < 30; n++) {
        v = R(c, p);
        if (!v || v == 0xFFFFFFFF) break;
        if ((v & 0xFFFF) == 0x1E) Log(h, "%s l1ss cap@%x cap=%08x ctl1=%08x ctl2=%08x\r\n", tag, p, R(c, p + 4), R(c, p + 8), R(c, p + 12));
        if ((v & 0xFFFF) == 0x18) Log(h, "%s ltr=%08x\r\n", tag, R(c, p + 4));
        p = v >> 20;
    }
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
    UNICODE_STRING name; OBJECT_ATTRIBUTES oa; IO_STATUS_BLOCK io; HANDLE h; NTSTATUS st;
    PUCHAR gcc, b, d; ULONG i, blk = Blocks(reg);
#define ON(o) (!(R(gcc, o) & 0x80000000u))
#define PD(o) ((R(gcc, o) & 0x80000000u) != 0)
    UNREFERENCED_PARAMETER(drv); UNREFERENCED_PARAMETER(reg);
    RtlInitUnicodeString(&name, L"\\SystemRoot\\pipa-plat.log");
    InitializeObjectAttributes(&oa, &name, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    st = ZwCreateFile(&h, FILE_APPEND_DATA | SYNCHRONIZE, &oa, &io, NULL, FILE_ATTRIBUTE_NORMAL,
                      FILE_SHARE_READ, FILE_OPEN_IF, FILE_SYNCHRONOUS_IO_NONALERT | FILE_WRITE_THROUGH, NULL, 0);
    if (!NT_SUCCESS(st)) return st;
    gcc = M(0x00100000ull, 0x1F0000);
    if (!gcc) { ZwClose(h); return STATUS_UNSUCCESSFUL; }
    Log(h, "run now=%llu blocks=%x (1 ufs, 2 pcie controller, 4 root port, 8 wifi config, 16 usb)\r\n", (ULONG64)_ReadStatusReg(ARM64_CNTVCT), blk);
    if ((blk & 1) && PD(0x77004) && ON(0x77018) && ON(0x77010) && (b = M(0x01D84000ull, 0x3000)) != NULL) {
        Log(h, "ufs cap=%08x ver=%08x ahit=%08x is=%08x ie=%08x hcs=%08x hce=%08x uecpa=%08x uecdl=%08x utrldbr=%08x hbr\r\n",
            R(b, 0), R(b, 8), R(b, 0x18), R(b, 0x20), R(b, 0x24), R(b, 0x30), R(b, 0x34), R(b, 0x38), R(b, 0x3C), R(b, 0x58));
        Log(h, "ufs vendor cfg0=%08x cfg1=%08x cfg2=%08x hwver=%08x\r\n", R(b, 0xD8), R(b, 0xDC), R(b, 0xE0), R(b, 0xE4));
        for (i = 0; i < 3; i++) { Log(h, "ufs sample hcs=%08x dbr=%08x\r\n", R(b, 0x30), R(b, 0x58)); KeStallExecutionProcessor(50); }
        MmUnmapIoSpace(b, 0x3000);
    } else Log(h, "ufs off\r\n");
    if ((blk & 14) && PD(0x6b004) && ON(0x6b024) && ON(0x6b014) && ON(0x6b01c) && (b = M(0x01C00000ull, 0x3000)) != NULL) {
        Log(h, "pcie next\r\n");
        if (blk & 2) { Log(h, "pcie parf sysctrl=%08x pmctrl=%08x pmstts=%08x phyctrl=%08x refclk=%08x ltssm=%08x devtype=%08x\r\n",
            R(b, 0), R(b, 0x20), R(b, 0x24), R(b, 0x40), R(b, 0x4C), R(b, 0x1B0), R(b, 0x1000));
        for (i = 0; i < 8; i++) { Log(h, " pmstts=%08x", R(b, 0x24)); KeStallExecutionProcessor(100); }
        Log(h, "\r\n"); }
        if ((blk & 4) && (d = M(0x60000000ull, 0x1000)) != NULL) {
            Caps(h, "root", d);
            Log(h, "root elbi_sys_stts=%08x\r\n", R(d, 0xF28));
            MmUnmapIoSpace(d, 0x1000);
        }
        if ((blk & 8) && (g_lnk & (1u << 29)) && (d = M(0x60100000ull, 0x1000)) != NULL) {
            if (R(d, 0) != 0xFFFFFFFF) Caps(h, "wifi", d); else Log(h, "wifi config reads FF\r\n");
            MmUnmapIoSpace(d, 0x1000);
        }
        MmUnmapIoSpace(b, 0x3000);
    } else Log(h, "pcie off\r\n");
    if ((blk & 16) && PD(0x0f004) && ON(0x0f010) && ON(0x0f07c) && (b = M(0x0A600000ull, 0x10000)) != NULL) {
        ULONG op = R(b, 0) & 0xFF, hcs1 = R(b, 4), ports = hcs1 >> 24;
        Log(h, "usb caplen=%x hcs1=%08x usbcmd=%08x usbsts=%08x gctl=%08x gsts=%08x phycfg2=%08x pipectl3=%08x\r\n",
            op, hcs1, R(b, op), R(b, op + 4), R(b, 0xC110), R(b, 0xC118), R(b, 0xC200), R(b, 0xC2C0));
        for (i = 0; i < ports && i < 4; i++) Log(h, "usb port%u portsc=%08x pls=%u\r\n", i, R(b, op + 0x400 + i * 16), (R(b, op + 0x400 + i * 16) >> 5) & 15);
        MmUnmapIoSpace(b, 0x10000);
    } else Log(h, "usb off\r\n");
    MmUnmapIoSpace(gcc, 0x1F0000);
    Log(h, "end\r\n");
    ZwClose(h);
    return STATUS_UNSUCCESSFUL;
}
