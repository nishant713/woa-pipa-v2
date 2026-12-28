// pipa: QCA6390 supplies. Mode 1 reads what the PMICs really output (SPMI observer, read only) and
// the RPMh vote of L16A (vddasd, antenna switch supply). Mode 2 votes L16A on, mode 3 removes that
// vote. Nothing else can be written. Uses APSS RSC TCS 7, which nothing else uses here.
// Stock Android: L16A 3.024-3.304 V, on, high-power mode at 10 mA. Log \SystemRoot\pipa-btrail.log.
#include <ntddk.h>
#include <ntstrsafe.h>
#define OFF(x) (0xD00u + 7u * 0x2A0u + (x))
#define L16A 0x40b00u
static PUCHAR g_r, g_core, g_obs;
static ULONG Rr(PUCHAR b, ULONG o) { return READ_REGISTER_ULONG((volatile ULONG *)(b + o)); }
static VOID Ww(PUCHAR b, ULONG o, ULONG v) { WRITE_REGISTER_ULONG((volatile ULONG *)(b + o), v); }
#define R(o) Rr(g_r, o)
static VOID W(ULONG o, ULONG v) { Ww(g_r, o, v); (void)R(o); }
static PUCHAR M(ULONGLONG pa, SIZE_T n) { PHYSICAL_ADDRESS a; a.QuadPart = (LONGLONG)pa; return (PUCHAR)MmMapIoSpaceEx(a, n, PAGE_READWRITE | PAGE_NOCACHE); }
static VOID Log(HANDLE h, const char *fmt, ...)
{
    char line[256]; size_t n = 0; IO_STATUS_BLOCK io; va_list va;
    va_start(va, fmt); RtlStringCbVPrintfA(line, sizeof(line), fmt, va); va_end(va);
    RtlStringCbLengthA(line, sizeof(line), &n);
    ZwWriteFile(h, NULL, NULL, NULL, &io, line, (ULONG)n, NULL, NULL);
}
/* one RPMh command with response; 0 = done */
static int Cmd(BOOLEAN wr, ULONG addr, ULONG *val)
{
    ULONG i, c;
    if (!(R(OFF(0x18)) & 1)) return 1;
    W(OFF(0x1C), 0); W(OFF(0x10), 0);
    W(OFF(0x30), 0x108u | (wr ? 0x10000u : 0)); W(OFF(0x34), addr); W(OFF(0x38), wr ? *val : 0);
    W(OFF(0x1C), 1);
    c = R(OFF(0x14)) & ~(1u << 24); W(OFF(0x14), c);
    c &= ~(1u << 16); W(OFF(0x14), c);
    c = 1u << 16; W(OFF(0x14), c); W(OFF(0x14), c | (1u << 24));
    for (i = 0; i < 2000 && !(R(OFF(0x3C)) & (1u << 16)); i++) KeStallExecutionProcessor(5);
    if (i < 2000 && !wr) *val = R(OFF(0x40));
    W(OFF(0x14), 0); W(OFF(0x1C), 0);
    if (i == 2000) return 2;
    Ww(g_r, 0xD08, 1u << 7);
    return 0;
}
static BOOLEAN Spmi(UCHAR sid, USHORT addr, UCHAR *buf, ULONG len)
{
    ULONG n, v, off, st = 0, t, d; ULONG ppid = ((ULONG)sid << 8) | (addr >> 8);
    for (n = 0; 0x900 + 4 * n < 0x1100; n++) { v = Rr(g_core, 0x900 + 4 * n); if (v && ((v >> 8) & 0xFFF) == ppid) break; }
    if (0x900 + 4 * n >= 0x1100) return FALSE;
    off = 0x80 * n;
    Ww(g_obs, off, (15u << 27) | ((addr & 0xFFu) << 4) | (len - 1));
    for (t = 0; t < 1000 && !(st = Rr(g_obs, off + 8)); t++) KeStallExecutionProcessor(1);
    if (!(st & 1) || (st & 0xE)) return FALSE;
    d = Rr(g_obs, off + 0x18);
    for (t = 0; t < len; t++) buf[t] = (UCHAR)(d >> (8 * t));
    return TRUE;
}
static const struct { const char *n; UCHAR sid; USHORT base; } g_v[] = {
    { "S4A ", 1, 0x1D00 }, { "S5A ", 1, 0x2000 }, { "S6A ", 1, 0x2300 }, { "S8C ", 5, 0x2900 }, { "L16A", 1, 0x4F00 },
    { "L14A", 1, 0x4D00 }                                    /* display IO 1.8 V: known on, checks the method */
};
static VOID Look(HANDLE h)
{
    ULONG i, v[3] = { 0 };
    for (i = 0; i < RTL_NUMBER_OF(g_v); i++) {
        UCHAR t[2] = { 0 }, s[1] = { 0 }, vs[2] = { 0 }, md[2] = { 0 };
        BOOLEAN a = Spmi(g_v[i].sid, (USHORT)(g_v[i].base + 4), t, 2), b = Spmi(g_v[i].sid, (USHORT)(g_v[i].base + 8), s, 1);
        BOOLEAN c = Spmi(g_v[i].sid, (USHORT)(g_v[i].base + 0x40), vs, 2), d = Spmi(g_v[i].sid, (USHORT)(g_v[i].base + 0x45), md, 2);
        Log(h, "%s type=%02x/%02x status=%02x (ready=%u) vset=%u mV mode=%02x enable=%02x read=%u%u%u%u\r\n", g_v[i].n, t[0], t[1],
            s[0], s[0] >> 7, vs[0] | (vs[1] << 8), md[0], md[1], a, b, c, d);
    }
    for (i = 0; i < 3; i++) if (Cmd(FALSE, L16A + 4 * i, &v[i])) { Log(h, "rpmh read failed\r\n"); return; }
    Log(h, "L16A vote mv=%u en=%u mode=%u\r\n", v[0], v[1], v[2]);
}
NTSTATUS DriverEntry(PDRIVER_OBJECT drv, PUNICODE_STRING reg)
{
    UNICODE_STRING name; OBJECT_ATTRIBUTES oa; IO_STATUS_BLOCK io; HANDLE h; NTSTATUS st; ULONG mode = 0, def = 0;
    RTL_QUERY_REGISTRY_TABLE q[2] = { 0 }; WCHAR path[200]; LARGE_INTEGER t, l; TIME_FIELDS f;
    UNREFERENCED_PARAMETER(drv);
    RtlStringCbPrintfW(path, sizeof(path), L"%wZ\\Parameters", reg);
    q[0].Flags = RTL_QUERY_REGISTRY_DIRECT | RTL_QUERY_REGISTRY_TYPECHECK; q[0].Name = L"Mode"; q[0].EntryContext = &mode;
    q[0].DefaultType = (REG_DWORD << RTL_QUERY_REGISTRY_TYPECHECK_SHIFT) | REG_DWORD; q[0].DefaultData = &def; q[0].DefaultLength = 4;
    (void)RtlQueryRegistryValues(RTL_REGISTRY_ABSOLUTE, path, q, NULL, NULL);
    RtlInitUnicodeString(&name, L"\\SystemRoot\\pipa-btrail.log");
    InitializeObjectAttributes(&oa, &name, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    st = ZwCreateFile(&h, FILE_APPEND_DATA | SYNCHRONIZE, &oa, &io, NULL, FILE_ATTRIBUTE_NORMAL,
                      FILE_SHARE_READ, FILE_OPEN_IF, FILE_SYNCHRONOUS_IO_NONALERT | FILE_WRITE_THROUGH, NULL, 0);
    if (!NT_SUCCESS(st)) return st;
    KeQuerySystemTimePrecise(&t); ExSystemTimeToLocalTime(&t, &l); RtlTimeToTimeFields(&l, &f);
    Log(h, "%02d:%02d:%02d mode=%u\r\n", f.Hour, f.Minute, f.Second, mode);
    g_r = M(0x18220000ull, 0x3000); g_core = M(0x0c440000ull, 0x1100); g_obs = M(0x0e600000ull, 0x10000);
    if (g_r && g_core && g_obs && ((R(0) >> 16) & 0xFF) == 2 && ((R(0xC) >> 12) & 0x3F) == 8 && R(OFF(0x1C)) <= 1 && (R(OFF(0x18)) & 1)) {
        W(OFF(0x14), 0); W(OFF(0x1C), 0);
        Look(h);
        if (mode == 2 || mode == 3) {
            ULONG mv = 3024, md = 7, en = mode == 2; int e = 0;
            if (en) { e = Cmd(TRUE, L16A, &mv); if (!e) e = Cmd(TRUE, L16A + 8, &md); }
            if (!e) e = Cmd(TRUE, L16A + 4, &en);
            Log(h, "L16A %s: %s\r\n", mode == 2 ? "on" : "off", e ? "FAILED" : "sent");
            { LARGE_INTEGER w; w.QuadPart = -100000ll; KeDelayExecutionThread(KernelMode, FALSE, &w); }
            Look(h);
        }
        W(OFF(0x14), 0); W(OFF(0x1C), 0); W(OFF(0x34), 0); W(OFF(0x38), 0); W(OFF(0x30), 0);
    } else Log(h, "not usable\r\n");
    if (g_r) MmUnmapIoSpace(g_r, 0x3000);
    if (g_core) MmUnmapIoSpace(g_core, 0x1100);
    if (g_obs) MmUnmapIoSpace(g_obs, 0x10000);
    Log(h, "end\r\n"); ZwClose(h);
    return STATUS_UNSUCCESSFUL;
}
