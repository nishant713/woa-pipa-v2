// pipa: read the live RPMh state (rail levels, bus votes, regulators, clock buffers) with READ
// commands on APSS RSC TCS 7, which neither Windows' PEP (0-2 active, 3-4 sleep, 5-6 wake) nor
// anything else uses here. Nothing is voted. Stops at the first command that does not complete.
// Appends to \SystemRoot\pipa-rpmh.log, then fails DriverEntry so it unloads.
#include <ntddk.h>
#include <ntstrsafe.h>
#include "list.h"
#define T 7u
#define OFF(x) (0xD00u + T * 0x2A0u + (x))
static PUCHAR g_r;
static ULONG R(ULONG o) { return READ_REGISTER_ULONG((volatile ULONG *)(g_r + o)); }
static VOID W(ULONG o, ULONG v) { WRITE_REGISTER_ULONG((volatile ULONG *)(g_r + o), v); (void)R(o); }
static VOID Log(HANDLE h, const char *fmt, ...)
{
    char line[200]; size_t n = 0; IO_STATUS_BLOCK io; va_list va;
    va_start(va, fmt);
    RtlStringCbVPrintfA(line, sizeof(line), fmt, va);
    va_end(va);
    RtlStringCbLengthA(line, sizeof(line), &n);
    ZwWriteFile(h, NULL, NULL, NULL, &io, line, (ULONG)n, NULL, NULL);
}



/* 0 ok, 1 busy, 2 stuck, 3 no answer */
static int Rd1(ULONG addr, ULONG *val)
{
    ULONG i, c;
    if (!(R(OFF(0x18)) & 1)) return 1;
    W(OFF(0x1C), 0); W(OFF(0x10), 0);
    W(OFF(0x30), 0x108); W(OFF(0x34), addr); W(OFF(0x38), 0);       /* 8 bytes, response, read */
    W(OFF(0x1C), 1);
    c = R(OFF(0x14)) & ~(1u << 24); W(OFF(0x14), c);
    c &= ~(1u << 16); W(OFF(0x14), c);
    c = 1u << 16; W(OFF(0x14), c);
    W(OFF(0x14), c | (1u << 24));
    for (i = 0; i < 2000; i++) {
        if (R(OFF(0x3C)) & (1u << 16)) break;      /* IRQ_STATUS only shows enabled TCSs */
        KeStallExecutionProcessor(5);
    }
    if (i == 2000) {
        W(OFF(0x14), 0); W(OFF(0x1C), 0);
        return (R(OFF(0x18)) & 1) ? 3 : 2;          /* 3: nobody there, the TCS is free again */
    }
    *val = R(OFF(0x40));
    W(OFF(0x14), 0);
    W(OFF(0x1C), 0);
    WRITE_REGISTER_ULONG((volatile ULONG *)(g_r + 0xD08), 1u << T);
    return 0;
}

/* Parameters: Short=1 reads only rail levels, MC0, SH0, SN0 and the marker. Mark=1 (within 85 s of boot,
 * before the PEP takes its sleep banks) puts one vote for the unused compute NoC (CO0 x=1 y=1) into sleep
 * TCS 4, with nothing in the wake set. The hardware only sends it when the CPU subsystem really powers
 * down, so CO0 reading back x=1 afterwards proves that it did. Gone after a restart. */
#define MARK_ADDR 0x50058u
#define MARK_DATA 0x60004001u
#define S4(x) (0xD00u + 4u * 0x2A0u + (x))
static ULONG Param(PUNICODE_STRING reg, PCWSTR n)
{
    RTL_QUERY_REGISTRY_TABLE q[2] = { 0 }; WCHAR path[200]; ULONG v = 0, def = 0;
    RtlStringCbPrintfW(path, sizeof(path), L"%wZ\\Parameters", reg);
    q[0].Flags = RTL_QUERY_REGISTRY_DIRECT | RTL_QUERY_REGISTRY_TYPECHECK; q[0].Name = (PWSTR)n;
    q[0].EntryContext = &v; q[0].DefaultType = (REG_DWORD << RTL_QUERY_REGISTRY_TYPECHECK_SHIFT) | REG_DWORD;
    q[0].DefaultData = &def; q[0].DefaultLength = 4;
    (void)RtlQueryRegistryValues(RTL_REGISTRY_ABSOLUTE, path, q, NULL, NULL);
    return v;
}

NTSTATUS DriverEntry(PDRIVER_OBJECT drv, PUNICODE_STRING reg)
{
    UNICODE_STRING name; OBJECT_ATTRIBUTES oa; IO_STATUS_BLOCK io; HANDLE h; NTSTATUS st;
    PHYSICAL_ADDRESS pa; ULONG i, k, v[3], n, miss = 0, brief = Param(reg, L"Short"), mark = Param(reg, L"Mark"), rails = Param(reg, L"Rails"); int e = 0;
    UNREFERENCED_PARAMETER(drv);
    RtlInitUnicodeString(&name, L"\\SystemRoot\\pipa-rpmh.log");
    InitializeObjectAttributes(&oa, &name, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    st = ZwCreateFile(&h, FILE_APPEND_DATA | SYNCHRONIZE, &oa, &io, NULL, FILE_ATTRIBUTE_NORMAL,
                      FILE_SHARE_READ, FILE_OPEN_IF, FILE_SYNCHRONOUS_IO_NONALERT | FILE_WRITE_THROUGH, NULL, 0);
    if (!NT_SUCCESS(st)) return st;
    pa.QuadPart = 0x18220000ull;
    g_r = (PUCHAR)MmMapIoSpaceEx(pa, 0x3000, PAGE_READWRITE | PAGE_NOCACHE);
    if (!g_r) { ZwClose(h); return STATUS_INSUFFICIENT_RESOURCES; }
    Log(h, "run now=%llu id=0x%x cfg=0x%x tcs7 ctl=0x%x status=0x%x enable=0x%x\r\n",
        (ULONG64)_ReadStatusReg(ARM64_CNTVCT), R(0), R(0xC), R(OFF(0x14)), R(OFF(0x18)), R(OFF(0x1C)));
    if (((R(0) >> 16) & 0xFF) == 2 && ((R(0xC) >> 12) & 0x3F) == 8 && R(OFF(0x1C)) <= 1 && (R(OFF(0x18)) & 1)) {
        W(OFF(0x14), 0); W(OFF(0x1C), 0);
        if (mark == 1 && R(S4(0x1C)) == 0 && KeQueryUnbiasedInterruptTime() < 850000000ull) {
            W(S4(0x30), 0x10108); W(S4(0x34), MARK_ADDR); W(S4(0x38), MARK_DATA); W(S4(0x10), 0); W(S4(0x1C), 1);
            Log(h, "marker placed in sleep TCS 4 at %llu ms\r\n", KeQueryUnbiasedInterruptTime() / 10000);
        }
        Log(h, "tcs4 enable=%x addr=%x data=%x status=%x\r\n", R(S4(0x1C)), R(S4(0x34)), R(S4(0x38)), R(S4(0x3C)));
        for (i = 0; i < RTL_NUMBER_OF(g_res) && !e; i++) {
            if (brief && g_res[i].kind != 0 && g_res[i].addr != MARK_ADDR && g_res[i].addr != 0x50000 &&
                g_res[i].addr != 0x50004 && g_res[i].addr != 0x50028) continue;
            /* Rails=1: only the five QCA6390 supplies: S4A, S5A, S6A, S8C, L16A */
            if (rails && g_res[i].addr != 0x40000 && g_res[i].addr != 0x40100 && g_res[i].addr != 0x40200 &&
                g_res[i].addr != 0x40400 && g_res[i].addr != 0x40b00) continue;
            v[0] = v[1] = v[2] = 0;
            n = g_res[i].kind == 2 ? 3 : 1;
            for (k = 0; k < n && !e; k++)
                e = Rd1(g_res[i].addr + (g_res[i].kind == 3 ? 4 : k * 4), &v[k]);
            if (e == 3) { Log(h, "%s: no answer\r\n", g_res[i].name); e = 0; if (++miss > 25) break; continue; }
            if (e) { Log(h, "%s: %s, stopped\r\n", g_res[i].name, e == 1 ? "busy" : "no answer"); break; }
            if (g_res[i].kind == 2) Log(h, "vreg %s mv=%u en=%u mode=%u\r\n", g_res[i].name, v[0], v[1], v[2]);
            else if (g_res[i].kind == 1) Log(h, "bcm %s 0x%08x valid=%u x=%u y=%u\r\n", g_res[i].name, v[0],
                                              (v[0] >> 29) & 1, (v[0] >> 14) & 0x3FFF, v[0] & 0x3FFF);
            else Log(h, "%s %s %u (0x%x)\r\n", g_res[i].kind ? "clk" : "arc", g_res[i].name, v[0], v[0]);
        }
    }
    W(OFF(0x14), 0); W(OFF(0x1C), 0); W(OFF(0x34), 0); W(OFF(0x38), 0);
    MmUnmapIoSpace(g_r, 0x3000);
    Log(h, "end\r\n");
    ZwClose(h);
    return STATUS_UNSUCCESSFUL;
}
