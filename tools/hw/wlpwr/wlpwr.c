// pipa: Wi-Fi part of the QCA6390 off and on again without a restart.
// Off: PERST# (gpio79) low, link training stopped, WLAN_EN (gpio20) low. On: chip power, then the link, three ways in
// turn: the controller's link-down reset; the same plus a PHY restart; power domain off/on plus the whole bring-up of
// uefi/PcieInitDxe steps 2-6. (Without a reset the controller stays in pre-detect; a controller reset alone leaves DBI dead.) Windows' adapter AND root port must be disabled first, and may be enabled again only
// when Parameters\\Result is 3. Parameters\\Mode: 1 look, 2 off, 3 on. Logs to \\SystemRoot\\pipa-wlpwr.log, then unloads.
// Result: 1 looked, 2 off, 3 on with link up and the chip answering, 0x80000000+ refused or failed.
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
#define DBI 0x60000000ull
#define PARF 0x01C00000ull
#define TLMMN 0x0F900000ull
#define SNAP 256
#define NATU 9
static ULONG g_snap[SNAP + 2 * NATU];
static const USHORT g_atu[NATU] = { 0x00, 0x04, 0x08, 0x0C, 0x10, 0x14, 0x18, 0x1C, 0x20 };
#include "phytable.h"
static VOID W(PUCHAR b, ULONG o, ULONG v) { WRITE_REGISTER_ULONG((volatile ULONG *)(b + o), v); }
static VOID Ms(ULONG ms) { LARGE_INTEGER t; t.QuadPart = -10000LL * ms; KeDelayExecutionThread(KernelMode, FALSE, &t); }
static ULONG Snap(PUCHAR d, ULONG i)
{
    return i < SNAP ? R(d, i * 4) : R(d, 0x1000 + ((i - SNAP) / NATU) * 0x200 + g_atu[(i - SNAP) % NATU]);
}
static VOID Rst(PUCHAR gcc, ULONG o) { W(gcc, o, R(gcc, o) | 1u); Ms(1); W(gcc, o, R(gcc, o) & ~1u); Ms(1); }

static void PhyStart(HANDLE h, PUCHAR gcc, PUCHAR phy)
{
    ULONG i;
    Rst(gcc, 0x6C01C);                                            /* PHY: reset, tables, start */
    W(phy, 0x840, R(phy, 0x840) | 3u);
    for (i = 0; i < RTL_NUMBER_OF(g_phy); i++) W(phy, g_phy[i].off, g_phy[i].val);
    W(phy, 0x800, R(phy, 0x800) & ~1u);
    W(phy, 0x844, R(phy, 0x844) | 3u);
    W(gcc, 0x52008, R(gcc, 0x52008) | (1u << 4));                 /* pipe clock */
    Ms(1);
    for (i = 0; i < 100 && (R(phy, 0x814) & (1u << 6)); i++) Ms(1);
    Log(h, " phy status %08x after %u ms\r\n", R(phy, 0x814), i);
}
static BOOLEAN ClocksRun(HANDLE h, PUCHAR gcc)
{
    static const ULONG cbcr[] = { 0x6b024, 0x6b01c, 0x6b014, 0x6b010, 0x6b028, 0x6f004, 0x6f02c };
    ULONG i, k;
    for (i = 0; i < RTL_NUMBER_OF(cbcr); i++) {
        for (k = 0; k < 20 && (R(gcc, cbcr[i]) & 0x80000000u); k++) Ms(1);
        if (R(gcc, cbcr[i]) & 0x80000000u) { Log(h, " clock %x off\r\n", cbcr[i]); return FALSE; }
    }
    return (R(gcc, 0x6b004) & 0x80000000u) != 0;
}
/* steps 2-4 of PcieInitDxe, with the power domain switched off first */
static BOOLEAN FullInit(HANDLE h, PUCHAR gcc, PUCHAR parf, PUCHAR phy)
{
    ULONG i, votes = R(gcc, 0x52008) & 0x3Fu;
    W(gcc, 0x52008, R(gcc, 0x52008) & ~0x3Fu); (VOID)R(gcc, 0x52008); Ms(1);
    W(gcc, 0x6b004, R(gcc, 0x6b004) | 1u);
    for (i = 0; i < 50 && (R(gcc, 0x6b004) & 0x80000000u); i++) Ms(1);
    Log(h, " power domain off: %08x after %u ms\r\n", R(gcc, 0x6b004), i);
    Ms(5);
    W(gcc, 0x6b004, R(gcc, 0x6b004) & ~1u);
    for (i = 0; i < 50 && !(R(gcc, 0x6b004) & 0x80000000u); i++) Ms(1);
    W(gcc, 0x52008, R(gcc, 0x52008) | votes | 0x2Fu); (VOID)R(gcc, 0x52008); Ms(1);
    Log(h, " power domain on: %08x\r\n", R(gcc, 0x6b004));
    if (!ClocksRun(h, gcc)) return FALSE;
    Rst(gcc, 0x6B000);
    W(parf, 0x1000, 4);
    W(parf, 0x40, R(parf, 0x40) & ~1u);
    W(parf, 0x350, 0x60000000u); W(parf, 0x354, 0);
    W(parf, 0x634, 0x60001000u); W(parf, 0x638, 0);
    W(parf, 0x00, R(parf, 0x00) & ~(1u << 29));
    W(parf, 0x174, R(parf, 0x174) | (1u << 4));
    W(parf, 0x20, R(parf, 0x20) & ~(1u << 5));
    W(parf, 0x1A8, R(parf, 0x1A8) | (1u << 31));
    PhyStart(h, gcc, phy);
    return TRUE;
}
static BOOLEAN Pin(PUCHAR p, ULONG hi)
{
    ULONG c = R(p, 0);
    if (!(c & (1u << 9)) || (c & 0x3Cu)) return FALSE;            /* not a plain gpio output: leave it */
    W(p, 4, hi ? 2u : 0u);
    (VOID)R(p, 4);
    return TRUE;
}
NTSTATUS DriverEntry(PDRIVER_OBJECT drv, PUNICODE_STRING reg)
{
    UNICODE_STRING name; OBJECT_ATTRIBUTES oa; IO_STATUS_BLOCK io; HANDLE h; NTSTATUS st;
    RTL_QUERY_REGISTRY_TABLE q[2] = { 0 }; WCHAR path[200];
    ULONG mode = 0, def = 0, res = 0x80000001u, i, n, cap = 0, lnk = 0, id = 0;
    PUCHAR gcc, parf, phy, d, cfg, perst, wlan; LARGE_INTEGER t, l; TIME_FIELDS f;
    UNREFERENCED_PARAMETER(drv);
    RtlStringCbPrintfW(path, sizeof(path), L"%wZ\\Parameters", reg);
    q[0].Flags = RTL_QUERY_REGISTRY_DIRECT | RTL_QUERY_REGISTRY_TYPECHECK; q[0].Name = L"Mode";
    q[0].EntryContext = &mode; q[0].DefaultType = (REG_DWORD << RTL_QUERY_REGISTRY_TYPECHECK_SHIFT) | REG_DWORD;
    q[0].DefaultData = &def; q[0].DefaultLength = 4;
    (VOID)RtlQueryRegistryValues(RTL_REGISTRY_ABSOLUTE, path, q, NULL, NULL);
    RtlInitUnicodeString(&name, L"\\SystemRoot\\pipa-wlpwr.log");
    InitializeObjectAttributes(&oa, &name, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    st = ZwCreateFile(&h, FILE_APPEND_DATA | SYNCHRONIZE, &oa, &io, NULL, FILE_ATTRIBUTE_NORMAL,
                      FILE_SHARE_READ, FILE_OPEN_IF, FILE_SYNCHRONOUS_IO_NONALERT | FILE_WRITE_THROUGH, NULL, 0);
    if (!NT_SUCCESS(st)) return st;
    KeQuerySystemTimePrecise(&t); ExSystemTimeToLocalTime(&t, &l); RtlTimeToTimeFields(&l, &f);
    Log(h, "%02d:%02d:%02d mode=%u\r\n", f.Hour, f.Minute, f.Second, mode);
    gcc = M(0x00100000ull, 0x1F0000, PAGE_READWRITE);
    phy = M(0x01C06000ull, 0x1000, PAGE_READWRITE);
    parf = M(PARF, 0x2000, PAGE_READWRITE);
    d = M(DBI, 0x2000, PAGE_READWRITE);
    cfg = M(DBI + 0x100000, 0x1000, PAGE_READONLY);
    perst = M(TLMMN + 0x1000 * 79, 0x1000, PAGE_READWRITE);
    wlan = M(TLMMN + 0x1000 * 20, 0x1000, PAGE_READWRITE);
    if (!gcc || !phy || !parf || !d || !cfg || !perst || !wlan) goto out;
    /* power domain on, and config, slave AXI and aux clocks running: otherwise any access below stops the bus */
    if (!(R(gcc, 0x6b004) & 0x80000000u) || ((R(gcc, 0x6b024) | R(gcc, 0x6b014) | R(gcc, 0x6b028)) & 0x80000000u)) {
        Log(h, "controller clocks off, nothing done\r\n"); res = 0x80000002u; goto out;
    }
    for (i = R(d, 0x34) & 0xFC, n = 0; i && n < 48; n++) {
        ULONG v = R(d, i);
        if ((v & 0xFF) == 0x10) { cap = i; break; }
        i = (v >> 8) & 0xFC;
    }
    if (!cap) { Log(h, "no PCIe capability, id=%08x\r\n", R(d, 0)); res = 0x80000003u; goto out; }
    Log(h, "id=%08x cmd=%08x bus=%08x cap@%x lnk=%08x ltssm=%08x parf.ltssm=%08x pm=%08x pmsts=%08x perst=%x/%x wlan=%x/%x\r\n",
        R(d, 0), R(d, 4), R(d, 0x18), cap, R(d, cap + 0x10), R(d, 0x728), R(parf, 0x1B0), R(parf, 0x20), R(parf, 0x24),
        R(perst, 0), R(perst, 4), R(wlan, 0), R(wlan, 4));
    if (mode == 1) { res = 1; goto out; }
    if (mode == 2) {
        if (R(d, 4) & 0x4u) { Log(h, "root port still bus master (in use), refused\r\n"); res = 0x80000004u; goto out; }
        for (i = 0; i < RTL_NUMBER_OF(g_snap); i++) g_snap[i] = Snap(d, i);
        st = RtlWriteRegistryValue(RTL_REGISTRY_ABSOLUTE, path, L"Snap", REG_BINARY, g_snap, sizeof(g_snap));
        if (!NT_SUCCESS(st)) { Log(h, "snapshot not saved %08x, refused\r\n", st); res = 0x80000005u; goto out; }
        if (!Pin(perst, 0)) { Log(h, "PERST pin not an output\r\n"); res = 0x80000006u; goto out; }
        Ms(2);
        W(parf, 0x1B0, R(parf, 0x1B0) & ~0x100u);                 /* stop link training */
        Ms(2);
        if (!Pin(wlan, 0)) { Log(h, "WLAN_EN pin not an output\r\n"); res = 0x80000007u; goto out; }
        Ms(10);
        Log(h, "off: lnk=%08x ltssm=%08x parf.ltssm=%08x\r\n", R(d, cap + 0x10), R(d, 0x728), R(parf, 0x1B0));
        res = 2; goto out;
    }
    if (mode == 3) {
        RTL_QUERY_REGISTRY_TABLE b[2] = { 0 };
        struct { LONG size; ULONG type; ULONG v[SNAP + 2 * NATU]; } *s = ExAllocatePool2(POOL_FLAG_PAGED, sizeof(*s), 'rwlW');
        if (!s) goto out;
        s->size = -(LONG)sizeof(s->v);                            /* DIRECT + REG_BINARY: size and type are not returned */
        b[0].Flags = RTL_QUERY_REGISTRY_DIRECT | RTL_QUERY_REGISTRY_REQUIRED | RTL_QUERY_REGISTRY_TYPECHECK;
        b[0].Name = L"Snap"; b[0].EntryContext = s; b[0].DefaultType = (REG_BINARY << RTL_QUERY_REGISTRY_TYPECHECK_SHIFT) | REG_NONE;
        s->size = -(LONG)sizeof(s->v);
        st = RtlQueryRegistryValues(RTL_REGISTRY_ABSOLUTE, path, b, NULL, NULL);
        /* for a value larger than ULONG with a negative size, the data is stored from the start of the buffer */
        if (NT_SUCCESS(st)) RtlCopyMemory(g_snap, s, sizeof(g_snap));
        ExFreePoolWithTag(s, 'rwlW');
        if (!NT_SUCCESS(st) || g_snap[0] != R(d, 0)) { Log(h, "no usable snapshot %08x %08x\r\n", st, g_snap[0]); res = 0x80000008u; goto out; }
        if (R(perst, 4) & 2u) { Log(h, "PERST is not low: was never switched off\r\n"); res = 0x80000009u; goto out; }
        if (!Pin(wlan, 1)) { res = 0x80000007u; goto out; }
        Ms(200);
        if (!ClocksRun(h, gcc)) { res = 0x8000000Du; goto out; }
        res = 0x8000000Au;
        {
            ULONG plan, k, state, last, up;
            for (plan = 0; plan < 3 && res != 3; plan++) {
                Log(h, "plan %u\r\n", plan);
                Pin(perst, 0);
                W(parf, 0x1B0, R(parf, 0x1B0) & ~0x100u); Ms(2);
                if (plan == 0) Rst(gcc, 0x6C014);                 /* GCC_PCIE_0_LINK_DOWN_BCR */
                if (plan == 1) { PhyStart(h, gcc, phy); Rst(gcc, 0x6C014); }
                if (plan == 2 && !FullInit(h, gcc, parf, phy)) { Log(h, " init failed\r\n"); break; }
                Log(h, " id=%08x parf.ltssm=%08x dbi base=%08x size=%08x\r\n", R(d, 0), R(parf, 0x1B0), R(parf, 0x350), R(parf, 0x358));
                if (R(d, 0) != g_snap[0]) { Log(h, " controller registers do not answer\r\n"); continue; }
                W(d, 0x8BC, R(d, 0x8BC) | 1u);                    /* root port, as dw_pcie_setup_rc */
                W(d, 0x10, 4); W(d, 0x14, 0);
                W(d, 0x18, 0x00010100u);
                W(d, 0x08, (R(d, 0x08) & 0xFFFFu) | 0x06040000u);
                W(d, cap + 0x14, R(d, cap + 0x14) & ~(1u << 6));
                W(d, cap + 0x0C, R(d, cap + 0x0C) & ~(1u << 10));
                W(d, 0x8BC, R(d, 0x8BC) & ~1u);
                for (i = 0; i < 2; i++) {                         /* address translation: enable bit last */
                    for (k = 2; k < NATU; k++) W(d, 0x1000 + i * 0x200 + g_atu[k], g_snap[SNAP + i * NATU + k]);
                    W(d, 0x1000 + i * 0x200, g_snap[SNAP + i * NATU]);
                    W(d, 0x1004 + i * 0x200, g_snap[SNAP + i * NATU + 1]);
                }
                for (i = 0, n = 0; i < RTL_NUMBER_OF(g_snap); i++) {
                    ULONG v = Snap(d, i);
                    if (v != g_snap[i] && n++ < 30) Log(h, "  diff %s%x: %08x -> %08x\r\n", i < SNAP ? "" : "atu#", i < SNAP ? i * 4 : i - SNAP, g_snap[i], v);
                }
                Log(h, " %u registers differ\r\n", n);
                Ms(100);
                Pin(perst, 1);
                Ms(20);
                W(parf, 0x1B0, R(parf, 0x1B0) | 0x100u);
                /* the link status register can keep an old "active": go by the training state (0x11 = L0, 0x12-0x15 idle) */
                for (i = 0, n = 0, up = 0, last = 0xFF; i < 150 && !up; i++) {
                    state = R(parf, 0x1B0) & 0x3Fu;
                    if (state != last && n++ < 30) Log(h, "  t=%u ms ltssm=%02x lnk=%08x\r\n", i * 10, state, R(d, cap + 0x10));
                    last = state;
                    if (state >= 0x11 && state <= 0x15 && (R(d, cap + 0x10) & (1u << 29))) up = 1; else Ms(10);
                }
                lnk = R(d, cap + 0x10);
                Log(h, " up=%u lnk=%08x\r\n", up, lnk);
                if (!up) continue;
                Ms(150);
                state = R(parf, 0x1B0) & 0x3Fu;
                if (state < 0x11 || state > 0x15) { Log(h, " link dropped again, ltssm=%02x\r\n", state); continue; }
                W(d, 4, (R(d, 4) & 0xFFFFu) | 6u);                /* memory + bus master, only for this read */
                id = R(cfg, 0);
                W(d, 4, R(d, 4) & 0xFFFFu & ~6u);
                Log(h, " chip id %08x\r\n", id);
                if (id == 0x110117CBu) res = 3;
            }
            if (res != 3) {                                       /* leave a freshly powered chip in reset for the restart */
                Pin(perst, 0); Pin(wlan, 0); Ms(200); Pin(wlan, 1); Ms(50);
            }
        }
    }
out:
    RtlWriteRegistryValue(RTL_REGISTRY_ABSOLUTE, path, L"Result", REG_DWORD, &res, 4);
    Log(h, "result=%08x\r\n", res);
    if (wlan) MmUnmapIoSpace(wlan, 0x1000);
    if (perst) MmUnmapIoSpace(perst, 0x1000);
    if (cfg) MmUnmapIoSpace(cfg, 0x1000);
    if (d) MmUnmapIoSpace(d, 0x2000);
    if (parf) MmUnmapIoSpace(parf, 0x2000);
    if (phy) MmUnmapIoSpace(phy, 0x1000);
    if (gcc) MmUnmapIoSpace(gcc, 0x1F0000);
    ZwClose(h);
    return STATUS_UNSUCCESSFUL;
}
