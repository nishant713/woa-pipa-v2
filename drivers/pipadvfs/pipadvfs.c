// pipadvfs.sys (pipa, 20 Dec 2026): CPU + L3 frequency governor for the SM8250 EPSS.
// Windows on pipa has no CPU DCVS (the Kona PEP's is off), and until now the GPU KMD pinned every
// cluster at its top level.  This non-PnP driver samples per-CPU busy time every PeriodMs and picks
// an EPSS perf-state index per domain (schedutil-like: aim for TargetPct busy, jump straight to the
// top when a core is >= JumpPct busy, step down only after DownHoldMs).  L3 follows the busiest
// cluster.  EPSS LMh thermal limits stay in hardware.
// Registers (Linux qcom-cpufreq-hw "epss"): +0x0B0 dcvs ctrl (bit 0 per-core state), +0x100 + 4*i LUT
// (bits 31:30 src, 7:0 lval, kHz = 19200*lval, 300 MHz when src 0, ends at the first repeat),
// +0x320 (+4*core) perf state.  Domains: L3 0x18590000, silver 0x18591000 (cpu0-3),
// gold 0x18592000 (cpu4-6), prime 0x18593000 (cpu7).
// Services\pipadvfs\Parameters (re-read every 2 s, no reboot needed):
//   Mode 0 = governor (default), 1 = everything at max (old behaviour), 2 = hands off (log only)
//   PeriodMs 40, TargetPct 70, JumpPct 90, DownHoldMs 120,
//   SilverMinMhz 576, GoldMinMhz 0, PrimeMinMhz 0, L3MinMhz 576 (0 = lowest LUT entry),
//   PrimeMaxMhz 0 (0 = top LUT entry)
// Log: \SystemRoot\pipa-dvfs.log (rewritten every 10 s): LUTs, then per 10 s window the average
// MHz and busy % per domain and the number of frequency changes.
#include <ntddk.h>

#define DVFS_VERSION    0x0002u
#define LOG_SIZE        32768u
#define XO_KHZ          19200u
#define LUT_MAX         40u
#define NCPU            8u
#define NDOM            4u          // 0 = L3, 1..3 = clusters

NTSYSAPI NTSTATUS NTAPI ZwFlushBuffersFile(HANDLE FileHandle, PIO_STATUS_BLOCK IoStatusBlock);
NTSYSAPI NTSTATUS NTAPI ZwQuerySystemInformation(ULONG Class, PVOID Info, ULONG Length, PULONG ReturnLength);
#define SystemProcessorPerformanceInformation 8

typedef struct {
    LARGE_INTEGER IdleTime, KernelTime, UserTime, DpcTime, InterruptTime;
    ULONG InterruptCount;
} SPPI;

typedef struct {
    const CHAR *name;
    ULONG64 pa;
    PCWSTR minParam;
    ULONG minDef;
    ULONG firstCpu, cores;
    volatile UCHAR *base;
    ULONG lutKhz[LUT_MAX];
    ULONG lutCnt;
    ULONG perCore;
    ULONG minIdx, maxIdx;
    ULONG cur;                  // index we last set
    ULONG64 downSince;          // interrupt time (100 ns) when a lower index was first wanted
    // stats for the current window
    ULONG64 sumKhz, sumBusy, samples, changes;
} DOMAIN;

static DOMAIN g_dom[NDOM] = {
    { "l3",     0x18590000ull, L"L3MinMhz",     576, 0, 1 },
    { "silver", 0x18591000ull, L"SilverMinMhz", 576, 0, 4 },
    { "gold",   0x18592000ull, L"GoldMinMhz",   0,   4, 3 },
    { "prime",  0x18593000ull, L"PrimeMinMhz",  0,   7, 1 },
};

static CHAR g_log[LOG_SIZE];
static ULONG g_logUsed, g_logKeep;     // the first g_logKeep bytes (header) are kept when the log wraps

static ULONG Append(CHAR *to, ULONG used, const CHAR *s)
{
    while (*s != 0 && used + 1 < LOG_SIZE) {
        to[used++] = *s++;
    }
    return used;
}

static ULONG AppendDec(CHAR *to, ULONG used, ULONG v)
{
    CHAR b[12];
    int i = 11;

    b[i] = 0;
    do {
        b[--i] = (CHAR)('0' + v % 10);
        v /= 10;
    } while (v != 0 && i > 0);
    return Append(to, used, &b[i]);
}

static ULONG AppendHex(CHAR *to, ULONG used, ULONG v)
{
    static const CHAR hex[] = "0123456789ABCDEF";
    CHAR b[9];
    int i;

    for (i = 7; i >= 0; i--) {
        b[i] = hex[v & 0xF];
        v >>= 4;
    }
    b[8] = 0;
    return Append(to, used, b);
}

static VOID LogLine(const CHAR *a, const CHAR *b, ULONG v, BOOLEAN hex)
{
    ULONG used;

    if (g_logUsed + 160 > LOG_SIZE) {
        g_logUsed = g_logKeep;
        g_logUsed = Append(g_log, g_logUsed, "---- log wrapped ----\r\n");
    }
    used = AppendDec(g_log, g_logUsed, (ULONG)(KeQueryInterruptTime() / 10000000ull));
    used = Append(g_log, used, " s  ");
    used = Append(g_log, used, a);
    if (b != NULL) {
        used = Append(g_log, used, " ");
        used = Append(g_log, used, b);
    }
    used = Append(g_log, used, " = ");
    used = hex ? AppendHex(g_log, used, v) : AppendDec(g_log, used, v);
    used = Append(g_log, used, "\r\n");
    g_logUsed = used;
}

static VOID WriteLogFile(VOID)
{
    static const UNICODE_STRING path = RTL_CONSTANT_STRING(L"\\SystemRoot\\pipa-dvfs.log");
    OBJECT_ATTRIBUTES oa;
    IO_STATUS_BLOCK io;
    HANDLE file;

    InitializeObjectAttributes(&oa, (PUNICODE_STRING)&path, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    if (NT_SUCCESS(ZwCreateFile(&file, GENERIC_WRITE | SYNCHRONIZE, &oa, &io, NULL, FILE_ATTRIBUTE_NORMAL,
                                FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, FILE_OVERWRITE_IF,
                                FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE, NULL, 0))) {
        (VOID)ZwWriteFile(file, NULL, NULL, NULL, &io, g_log, g_logUsed, NULL, NULL);
        (VOID)ZwFlushBuffersFile(file, &io);
        ZwClose(file);
    }
}

static ULONG ParamRead(PCWSTR name, ULONG def)
{
    RTL_QUERY_REGISTRY_TABLE q[2];
    ULONG value = def;

    RtlZeroMemory(q, sizeof(q));
    q[0].Flags = RTL_QUERY_REGISTRY_DIRECT | RTL_QUERY_REGISTRY_TYPECHECK;
    q[0].Name = (PWSTR)name;
    q[0].EntryContext = &value;
    q[0].DefaultType = (REG_DWORD << RTL_QUERY_REGISTRY_TYPECHECK_SHIFT) | REG_NONE;
    if (!NT_SUCCESS(RtlQueryRegistryValues(RTL_REGISTRY_SERVICES, L"pipadvfs\\Parameters", q, NULL, NULL))) {
        return def;
    }
    return value;
}

static ULONG Rd(volatile UCHAR *b, ULONG o)
{
    return READ_REGISTER_ULONG((volatile ULONG *)(b + o));
}

static BOOLEAN OpenDomain(DOMAIN *d)
{
    PHYSICAL_ADDRESS pa;
    ULONG i, prev = 0;

    pa.QuadPart = (LONGLONG)d->pa;
    d->base = (volatile UCHAR *)MmMapIoSpaceEx(pa, PAGE_SIZE, PAGE_READWRITE | PAGE_NOCACHE);
    if (d->base == NULL) {
        LogLine(d->name, "map failed", 0, FALSE);
        return FALSE;
    }
    d->perCore = Rd(d->base, 0x0B0) & 1u;
    d->lutCnt = 0;
    for (i = 0; i < LUT_MAX; i++) {
        ULONG v = Rd(d->base, 0x100 + 4 * i);
        ULONG khz = (v >> 30) ? XO_KHZ * (v & 0xFFu) : 300000u;

        if (i > 0 && khz == prev) {
            break;
        }
        d->lutKhz[i] = khz;
        d->lutCnt = i + 1;
        prev = khz;
    }
    // sanity: strictly rising, 300 MHz .. 3.5 GHz, at least 2 entries
    if (d->lutCnt < 2) {
        LogLine(d->name, "lut too short, domain left alone", d->lutCnt, FALSE);
        d->lutCnt = 0;
        return FALSE;
    }
    for (i = 1; i < d->lutCnt; i++) {
        if (d->lutKhz[i] <= d->lutKhz[i - 1] || d->lutKhz[i] > 3500000u) {
            LogLine(d->name, "lut not rising, domain left alone; entry", i, FALSE);
            d->lutCnt = 0;
            return FALSE;
        }
    }
    LogLine(d->name, "per-core state", d->perCore, FALSE);
    for (i = 0; i < d->lutCnt; i++) {
        LogLine(d->name, "lut mhz", d->lutKhz[i] / 1000u, FALSE);
    }
    d->cur = Rd(d->base, 0x320);
    LogLine(d->name, "perf state at start", d->cur, FALSE);
    return TRUE;
}

static ULONG IdxForMhz(const DOMAIN *d, ULONG mhz, BOOLEAN atLeast)
{
    ULONG i;

    if (mhz == 0) {
        return atLeast ? 0 : d->lutCnt - 1;
    }
    if (atLeast) {                          // lowest entry >= mhz
        for (i = 0; i < d->lutCnt; i++) {
            if (d->lutKhz[i] / 1000u >= mhz) {
                return i;
            }
        }
        return d->lutCnt - 1;
    }
    for (i = d->lutCnt; i-- > 0;) {          // highest entry <= mhz
        if (d->lutKhz[i] / 1000u <= mhz) {
            return i;
        }
    }
    return 0;
}

static VOID SetIdx(DOMAIN *d, ULONG idx, BOOLEAN force)
{
    ULONG k, n = d->perCore ? d->cores : 1u;

    if (idx == d->cur && !force) {
        return;
    }
    for (k = 0; k < n; k++) {
        WRITE_REGISTER_ULONG((volatile ULONG *)(d->base + 0x320 + 4 * k), idx);
    }
    if (idx != d->cur) {
        d->changes++;
    }
    d->cur = idx;
}

static VOID LoadLimits(VOID)
{
    ULONG i;

    for (i = 0; i < NDOM; i++) {
        DOMAIN *d = &g_dom[i];

        if (d->lutCnt == 0) {
            continue;
        }
        d->minIdx = IdxForMhz(d, ParamRead(d->minParam, d->minDef), TRUE);
        d->maxIdx = d->lutCnt - 1;
        if (i == 3) {
            d->maxIdx = IdxForMhz(d, ParamRead(L"PrimeMaxMhz", 0), FALSE);
        }
        if (d->minIdx > d->maxIdx) {
            d->minIdx = d->maxIdx;
        }
    }
}

// Screen off: look once a second instead of every 40 ms, so the governor does not keep the CPUs awake.
// {6fe69556-704a-47a0-8f24-c28d936fda47} GUID_CONSOLE_DISPLAY_STATE: 0 off, 1 on, 2 dimmed
static const GUID g_displayGuid = { 0x6fe69556, 0x704a, 0x47a0, { 0x8f, 0x24, 0xc2, 0x8d, 0x93, 0x6f, 0xda, 0x47 } };
static KEVENT g_displayOn;
static volatile LONG g_screenOff;
static PVOID g_displayHandle;
static POWER_SETTING_CALLBACK DisplayChanged;
static NTSTATUS DisplayChanged(LPCGUID guid, PVOID value, ULONG length, PVOID context)
{
    UNREFERENCED_PARAMETER(guid);
    UNREFERENCED_PARAMETER(context);
    if (value != NULL && length >= sizeof(ULONG)) {
        InterlockedExchange(&g_screenOff, *(ULONG UNALIGNED *)value == 0);
        if (*(ULONG UNALIGNED *)value != 0) {
            KeSetEvent(&g_displayOn, IO_NO_INCREMENT, FALSE);
        }
    }
    return STATUS_SUCCESS;
}

static VOID Governor(PVOID context)
{
    static SPPI prev[NCPU], now[NCPU];
    LARGE_INTEGER wait;
    ULONG ncpu = 0, i, len = 0, mode = 0xFFFFFFFFu, period = 40, target = 70, jump = 90, hold = 120;
    ULONG64 lastParams = 0, lastStats = KeQueryInterruptTime(), lastFile = 0;

    UNREFERENCED_PARAMETER(context);
    KeSetPriorityThread(KeGetCurrentThread(), LOW_REALTIME_PRIORITY);   // must run even when every core is busy
    if (NT_SUCCESS(ZwQuerySystemInformation(SystemProcessorPerformanceInformation, prev, sizeof(prev), &len))) {
        ncpu = len / sizeof(SPPI);
    }
    LogLine("cpus reported", NULL, ncpu, FALSE);
    if (ncpu == 0 || ncpu > NCPU) {
        LogLine("unexpected cpu count, governor not started", NULL, ncpu, FALSE);
        WriteLogFile();
        PsTerminateSystemThread(STATUS_SUCCESS);
    }
    for (;;) {
        ULONG64 t = KeQueryInterruptTime();
        ULONG busy[NCPU];

        if (t - lastParams >= (g_screenOff ? 300000000ull : 20000000ull)) {        // 2 s
            ULONG m = ParamRead(L"Mode", 0);

            lastParams = t;
            period = ParamRead(L"PeriodMs", 40);
            target = ParamRead(L"TargetPct", 70);
            jump = ParamRead(L"JumpPct", 90);
            hold = ParamRead(L"DownHoldMs", 120);
            if (period < 10) period = 10;
            if (period > 500) period = 500;
            if (target < 20 || target > 100) target = 70;
            LoadLimits();
            if (m != mode) {
                mode = m;
                LogLine("mode (0 governor, 1 max, 2 hands off)", NULL, mode, FALSE);
                if (mode == 1) {
                    for (i = 0; i < NDOM; i++) {
                        if (g_dom[i].lutCnt != 0) {
                            SetIdx(&g_dom[i], g_dom[i].maxIdx, TRUE);
                        }
                    }
                }
            }
        }
        if (g_screenOff && mode == 0) {
            for (i = 0; i < NDOM; i++) {            // the last interval may have left them high
                if (g_dom[i].lutCnt != 0) {
                    SetIdx(&g_dom[i], g_dom[i].minIdx, FALSE);
                }
            }
            wait.QuadPart = -10000000ll;            // 1 s, or the screen comes back
            KeWaitForSingleObject(&g_displayOn, Executive, KernelMode, FALSE, &wait);
        } else {
            wait.QuadPart = -(LONGLONG)period * 10000ll;
            KeDelayExecutionThread(KernelMode, FALSE, &wait);
        }
        if (!NT_SUCCESS(ZwQuerySystemInformation(SystemProcessorPerformanceInformation, now, ncpu * sizeof(SPPI), &len))) {
            continue;
        }
        for (i = 0; i < ncpu; i++) {
            LONGLONG idle = now[i].IdleTime.QuadPart - prev[i].IdleTime.QuadPart;
            LONGLONG total = (now[i].KernelTime.QuadPart - prev[i].KernelTime.QuadPart) +
                             (now[i].UserTime.QuadPart - prev[i].UserTime.QuadPart);   // kernel includes idle

            busy[i] = (total > 0 && idle < total) ? (ULONG)(((total - idle) * 100) / total) : 0;
            prev[i] = now[i];
        }
        t = KeQueryInterruptTime();
        if (mode == 0) {
            ULONG l3want = 0;

            for (i = 1; i < NDOM; i++) {
                DOMAIN *d = &g_dom[i];
                ULONG k, u = 0, want;

                if (d->lutCnt == 0) {
                    continue;
                }
                for (k = 0; k < d->cores && d->firstCpu + k < ncpu; k++) {
                    if (busy[d->firstCpu + k] > u) {
                        u = busy[d->firstCpu + k];
                    }
                }
                if (u >= jump) {
                    want = d->maxIdx;
                } else {
                    // frequency that would make the busiest core TargetPct busy
                    ULONG need = (ULONG)(((ULONG64)d->lutKhz[d->cur < d->lutCnt ? d->cur : d->maxIdx] * u) / target);
                    want = IdxForMhz(d, need / 1000u + 1, TRUE);
                }
                if (want < d->minIdx) want = d->minIdx;
                if (want > d->maxIdx) want = d->maxIdx;
                if (want >= d->cur) {
                    d->downSince = 0;
                    SetIdx(d, want, FALSE);
                } else if (d->downSince == 0) {
                    d->downSince = t;
                } else if (t - d->downSince >= (ULONG64)hold * 10000ull) {
                    d->downSince = t;           // next step down after another hold time
                    SetIdx(d, want, FALSE);
                }
                // L3 follows the busiest cluster's position in its own table
                if (d->maxIdx > 0) {
                    ULONG pos = (d->cur * 100u) / d->maxIdx;
                    if (pos > l3want) l3want = pos;
                }
                d->sumKhz += d->lutKhz[d->cur];
                d->sumBusy += u;
                d->samples++;
            }
            if (g_dom[0].lutCnt != 0) {
                DOMAIN *l3 = &g_dom[0];
                ULONG idx = (l3want * l3->maxIdx + 99u) / 100u;

                if (idx < l3->minIdx) idx = l3->minIdx;
                if (idx > l3->maxIdx) idx = l3->maxIdx;
                SetIdx(l3, idx, FALSE);
                l3->sumKhz += l3->lutKhz[l3->cur];
                l3->samples++;
            }
            // something else (the GPU KMD at its boot) may write the perf state: re-assert ours
            for (i = 0; i < NDOM; i++) {
                if (g_dom[i].lutCnt != 0 && Rd(g_dom[i].base, 0x320) != g_dom[i].cur) {
                    SetIdx(&g_dom[i], g_dom[i].cur, TRUE);
                }
            }
        }
        if (t - lastStats >= (g_screenOff ? 6000000000ull : 100000000ull)) {        // 10 s window, 10 min in standby
            lastStats = t;
            for (i = 0; i < NDOM; i++) {
                DOMAIN *d = &g_dom[i];

                if (d->samples != 0) {
                    LogLine(d->name, "avg mhz", (ULONG)(d->sumKhz / d->samples / 1000u), FALSE);
                    if (i != 0) {
                        LogLine(d->name, "  avg busy % (busiest core)", (ULONG)(d->sumBusy / d->samples), FALSE);
                    }
                    LogLine(d->name, "  changes", (ULONG)d->changes, FALSE);
                }
                d->sumKhz = d->sumBusy = d->samples = d->changes = 0;
            }
        }
        if (t - lastFile >= (g_screenOff ? 6000000000ull : 100000000ull)) {
            lastFile = t;
            WriteLogFile();
        }
    }
}

NTSTATUS DriverEntry(PDRIVER_OBJECT DriverObject, PUNICODE_STRING RegistryPath)
{
    HANDLE thread;
    ULONG i, ok = 0;

    UNREFERENCED_PARAMETER(DriverObject);
    UNREFERENCED_PARAMETER(RegistryPath);
    LogLine("pipadvfs version", NULL, DVFS_VERSION, TRUE);
    for (i = 0; i < NDOM; i++) {
        if (OpenDomain(&g_dom[i])) {
            ok++;
        }
    }
    LoadLimits();
    g_logKeep = g_logUsed;
    WriteLogFile();
    if (ok == 0) {
        return STATUS_UNSUCCESSFUL;
    }
    KeInitializeEvent(&g_displayOn, SynchronizationEvent, FALSE);
    (VOID)PoRegisterPowerSettingCallback(NULL, &g_displayGuid, DisplayChanged, NULL, &g_displayHandle);
    if (NT_SUCCESS(PsCreateSystemThread(&thread, THREAD_ALL_ACCESS, NULL, NULL, NULL, Governor, NULL))) {
        ZwClose(thread);
    }
    return STATUS_SUCCESS;          // no unload: the thread and mappings live for the whole session
}
