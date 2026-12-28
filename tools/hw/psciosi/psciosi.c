// pipa: PSCI suspend mode. Windows picks one "initiator" CPU to ask for the cluster/system state
// (OS-initiated coordination), but nothing in ntoskrnl/fxppm calls PSCI_SET_SUSPEND_MODE, so the
// firmware may still be in platform-coordinated mode, where the cluster only goes down when every
// CPU asks for it. Always logs what the firmware supports. Only with Parameters\\SetOsi=1 (one-shot,
// cleared before use) does it ask for OS-initiated mode, with all other CPUs held in an IPI.
// The mode is lost at restart. Log: \SystemRoot\pipa-psciosi.log; fails DriverEntry to unload.
#include <ntddk.h>
#include <ntstrsafe.h>
VOID ElishSmc(ULONG64 *regs);

static ULONG64 Smc(ULONG fid, ULONG64 a, ULONG64 b)
{
    ULONG64 r[7] = { fid, a, b, 0, 0, 0, 0 };
    ElishSmc(r);
    return r[0];
}

static VOID Log(HANDLE h, const char *fmt, ...)
{
    char line[200]; size_t n = 0; IO_STATUS_BLOCK io; va_list va;
    va_start(va, fmt);
    RtlStringCbVPrintfA(line, sizeof(line), fmt, va);
    va_end(va);
    RtlStringCbLengthA(line, sizeof(line), &n);
    ZwWriteFile(h, NULL, NULL, NULL, &io, line, (ULONG)n, NULL, NULL);
}

/* fxppm.sys keeps the parsed _LPI container states in an array (0x38 bytes each) at Globals+0x648; the
 * value added to the PSCI state id is at +0x20. pipa's DSDT adds 0xC300 for the platform state, but
 * Xiaomi's own kernel (stock DTB, qcom,psci-mode 0xc24) uses 0xC200. Parameters\Platform = 0xC200
 * (one-shot) changes it in memory until the next restart. Only for the exact fxppm build examined. */
#define FXPPM_STAMP 0x1525B076
#define FXPPM_SIZE  0x3A000
#define FXPPM_TABLE 0xCA28
typedef struct { HANDLE Section; PVOID MappedBase, ImageBase; ULONG ImageSize, Flags; USHORT Order, Init, Load, NameOff; UCHAR Path[256]; } MODINFO;
typedef struct { ULONG Count; MODINFO Mod[1]; } MODLIST;
NTSYSAPI NTSTATUS NTAPI ZwQuerySystemInformation(ULONG, PVOID, ULONG, PULONG);

static VOID Table(HANDLE h, ULONG newPlatform, ULONG newCluster)
{
    ULONG need = 0, i; MODLIST *m; PUCHAR base = NULL, t;
    (void)ZwQuerySystemInformation(11, NULL, 0, &need);
    if (!need || !(m = (MODLIST *)ExAllocatePool2(POOL_FLAG_NON_PAGED, need + 0x2000, 'iso1'))) return;
    if (NT_SUCCESS(ZwQuerySystemInformation(11, m, need + 0x2000, &need)))
        for (i = 0; i < m->Count; i++)
            if (!_stricmp((char *)m->Mod[i].Path + m->Mod[i].NameOff, "fxppm.sys")) base = (PUCHAR)m->Mod[i].ImageBase;
    ExFreePool(m);
    if (!base) { Log(h, "fxppm not found\r\n"); return; }
    {
        ULONG pe = *(ULONG *)(base + 0x3C);
        if (*(ULONG *)(base + pe + 8) != FXPPM_STAMP || *(ULONG *)(base + pe + 24 + 56) != FXPPM_SIZE) { Log(h, "other fxppm build, not touched\r\n"); return; }
    }
    t = *(PUCHAR *)(base + FXPPM_TABLE);
    if (!t || !MmIsAddressValid(t) || !MmIsAddressValid(t + 3 * 0x38 - 1)) { Log(h, "no container table\r\n"); return; }
    for (i = 0; i < 3; i++) {
        ULONG64 *e = (ULONG64 *)(t + i * 0x38);
        Log(h, "state %u entry=%llx add=0x%llx decode=%llx flag=%u\r\n", i, e[0] ? 1ull : 0ull, e[4], e[5] ? 1ull : 0ull, *(UCHAR *)(e + 6));
        /* Windows only ever asks for the cluster state here; 0xC240 makes that Xiaomi's 0x4100C244 */
        if (newCluster && e[4] == 0x40 && !e[0]) {
            InterlockedExchange64((volatile LONG64 *)&e[4], newCluster);
            Log(h, "state %u add changed to 0x%llx\r\n", i, e[4]);
        }
        if (newPlatform && e[4] == 0xC300 && !e[0]) {
            InterlockedExchange64((volatile LONG64 *)&e[4], newPlatform);
            Log(h, "state %u add changed to 0x%llx\r\n", i, e[4]);
        }
    }
}

static volatile LONG g_first;
static int g_result;

static ULONG_PTR SetModeIpi(ULONG_PTR ctx)
{
    /* every CPU is here and awake; exactly one issues the call */
    if (InterlockedCompareExchange(&g_first, 1, 0) == 0)
        g_result = (int)Smc(0x8400000F, 1, 0);
    return ctx;
}

NTSTATUS DriverEntry(PDRIVER_OBJECT drv, PUNICODE_STRING reg)
{
    UNICODE_STRING name, val; OBJECT_ATTRIBUTES oa; IO_STATUS_BLOCK io; HANDLE h, k, p; NTSTATUS st;
    ULONG set = 0, plat = 0, clus = 0, zero = 0, n; UCHAR buf[sizeof(KEY_VALUE_PARTIAL_INFORMATION) + 8];
    int fs, fm;
    UNREFERENCED_PARAMETER(drv);

    RtlInitUnicodeString(&name, L"\\SystemRoot\\pipa-psciosi.log");
    InitializeObjectAttributes(&oa, &name, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    st = ZwCreateFile(&h, FILE_APPEND_DATA | SYNCHRONIZE, &oa, &io, NULL, FILE_ATTRIBUTE_NORMAL,
                      FILE_SHARE_READ, FILE_OPEN_IF, FILE_SYNCHRONOUS_IO_NONALERT | FILE_WRITE_THROUGH, NULL, 0);
    if (!NT_SUCCESS(st)) return st;

    InitializeObjectAttributes(&oa, reg, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    if (NT_SUCCESS(ZwOpenKey(&k, KEY_READ, &oa))) {
        RtlInitUnicodeString(&name, L"Parameters");
        InitializeObjectAttributes(&oa, &name, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, k, NULL);
        if (NT_SUCCESS(ZwOpenKey(&p, KEY_READ | KEY_WRITE, &oa))) {
            RtlInitUnicodeString(&val, L"SetOsi");
            if (NT_SUCCESS(ZwQueryValueKey(p, &val, KeyValuePartialInformation, buf, sizeof(buf), &n)) &&
                ((PKEY_VALUE_PARTIAL_INFORMATION)buf)->Type == REG_DWORD &&
                NT_SUCCESS(ZwSetValueKey(p, &val, 0, REG_DWORD, &zero, sizeof(zero))) && NT_SUCCESS(ZwFlushKey(p)))
                set = *(ULONG UNALIGNED *)((PKEY_VALUE_PARTIAL_INFORMATION)buf)->Data;
            RtlInitUnicodeString(&val, L"Platform");
            if (NT_SUCCESS(ZwQueryValueKey(p, &val, KeyValuePartialInformation, buf, sizeof(buf), &n)) &&
                ((PKEY_VALUE_PARTIAL_INFORMATION)buf)->Type == REG_DWORD &&
                NT_SUCCESS(ZwSetValueKey(p, &val, 0, REG_DWORD, &zero, sizeof(zero))) && NT_SUCCESS(ZwFlushKey(p)))
                plat = *(ULONG UNALIGNED *)((PKEY_VALUE_PARTIAL_INFORMATION)buf)->Data;
            if (plat != 0xC200) plat = 0;
            RtlInitUnicodeString(&val, L"Cluster");
            if (NT_SUCCESS(ZwQueryValueKey(p, &val, KeyValuePartialInformation, buf, sizeof(buf), &n)) &&
                ((PKEY_VALUE_PARTIAL_INFORMATION)buf)->Type == REG_DWORD &&
                NT_SUCCESS(ZwSetValueKey(p, &val, 0, REG_DWORD, &zero, sizeof(zero))) && NT_SUCCESS(ZwFlushKey(p)))
                clus = *(ULONG UNALIGNED *)((PKEY_VALUE_PARTIAL_INFORMATION)buf)->Data;
            if (clus != 0xC240) clus = 0;
            ZwClose(p);
        }
        ZwClose(k);
    }

    fs = (int)Smc(0x8400000A, 0xC4000001, 0);
    fm = (int)Smc(0x8400000A, 0x8400000F, 0);
    Log(h, "run uptime_ms=%llu version=0x%x features(CPU_SUSPEND)=%d (bit0 = OSI supported, bit1 = extended id) "
           "features(SET_SUSPEND_MODE)=%d setosi=%u\r\n",
        KeQueryUnbiasedInterruptTime() / 10000, (ULONG)Smc(0x84000000, 0, 0), fs, fm, set);
    Table(h, plat, clus);
    if (set == 1) {
        if (fs >= 0 && (fs & 1) && fm >= 0) {
            Log(h, "asking for OS-initiated mode\r\n");
            g_result = 1;
            KeIpiGenericCall(SetModeIpi, 0);
            Log(h, "SET_SUSPEND_MODE(OSI) = %d (0 ok, -1 unsupported, -2 invalid, -3 denied)\r\n", g_result);
        } else
            Log(h, "not supported, nothing done\r\n");
    }
    ZwClose(h);
    return STATUS_UNSUCCESSFUL;
}
