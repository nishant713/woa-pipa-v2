#if defined(PEP_TARGET_8250)
#define PEP_CPU_DEFAULT_ENABLE 0u /* SM8250: no SCMI/CPUCP; CPU perf/idle off unless opted in */
#else
#define PEP_CPU_DEFAULT_ENABLE 1u
#endif
#include "lpi.h"
#include "acpi.h"
#include "cpu_device.h"
#include "soc_transport.h"
#include "hw_backend_windows_wdf.h"
#include "hw_backend.h"
#include <pepfx.h>
#include "dispatch/node_types.h"
#include "trace.h"
#include "lpi.tmh"

#define LPI_PROCESSORS 64u
#define LPI_STATES 32u
#define LPI_CONFIG ((LONG64)MINLONGLONG)
#define LPI_READER ((LONG64)1 << 32)
#define LPI_IO_CLOSED 0x40000000L

/* pipa: one-shot deep idle trial. Parameters\LpiTrial is cleared as soon as it is read, so
 * any restart goes back to the normal behaviour. 1 = report only, 2 = also allow the CPU
 * cluster state, 3 = also allow the system (container) state. */
#define LPI_TRIAL_REPORT 1u
#define LPI_TRIAL_CLUSTER 2u
#define LPI_TRIAL_SYSTEM 3u
#define LPI_TRIAL_VOTES 4u /* as 3, with the bus/memory votes dropped while asleep */
#define LPI_TRIAL_TIMER 5u /* as 3, and the RSC gets the next wake time (Linux rpmh_rsc_write_next_wakeup) */
#define LPI_TRIAL_FULL 6u  /* 4 and 5 together */
#if defined(PEP_TARGET_8250)
extern volatile LONG pipa_sleep_drop_bcm;
extern volatile uint32_t pipa_sleep_diag[38];
#endif
#define LPI_TRIAL_ARM_100NS (180ull * 10000000ull) /* uptime before cluster/system entry */
#define LPI_PRINT(...) (VOID) DbgPrintEx(DPFLTR_IHVDRIVER_ID, DPFLTR_ERROR_LEVEL, __VA_ARGS__)
NTSTATUS registry_set_u_long(_In_z_ PCWSTR name, _In_ ULONG value);
VOID hw_backend_win_sleep_dump(VOID);
#if defined(PEP_TARGET_8250)
VOID hw_backend_win_holders_dump(VOID);
extern WDFWAITLOCK g_pep_dev_list_lock;
extern pep_devnode_t* g_pep_dev_list_head;
static volatile LONG holders_busy, holders_ticks;
static PIO_WORKITEM holders_item;

/* Knobs, read every 30 s while a trial runs (all are cleared at every start):
 *  LpiX0A/S/W .. LpiX5A/S/W  extra RPMh votes: address, value asleep, value awake
 *  LpiGate                   clock groups that are off only while every CPU sleeps deeply
 *  LpiDropBcm                1 = the driver's own bus votes are 0 while asleep
 * With any knob set, deep sleep needs: screen off (DSI pixel clock gated) and no UFS request pending. */
extern volatile uint32_t pipa_sleep_extra[6][3];
extern volatile uint32_t pipa_sleep_extra_count;
extern volatile uint32_t pipa_sleep_extra_rev;
static ULONG trial;
static volatile ULONG knob_gate;
static volatile LONG knob_any;
static volatile UCHAR *knob_gcc, *knob_ufs, *knob_disp;
static volatile LONG64 gate_entries, gate_screen_on, gate_ufs_busy, gate_ufs_off, gate_slow, gate_stuck;

/* {enable register, enable bit, status register (CBCR)}; from Linux gcc-sm8250.c */
typedef struct { ULONG group, enable, bit, status; } gate_clock_t;
static const gate_clock_t gate_clocks[] = {
    {1u, 0x0F010u, 0u, 0x0F010u},  /* usb30_prim_master */
    {1u, 0x0F01Cu, 0u, 0x0F01Cu},  /* usb30_prim_mock_utmi */
    {1u, 0x0F07Cu, 0u, 0x0F07Cu},  /* cfg_noc_usb3_prim_axi */
    {1u, 0x0F080u, 0u, 0x0F080u},  /* aggre_usb3_prim_axi */
    {1u, 0x0F054u, 0u, 0x0F054u},  /* usb3_prim_phy_aux */
    {1u, 0x0F058u, 0u, 0x0F058u},  /* usb3_prim_phy_com_aux */
    {2u, 0x9000Cu, 0u, 0x9000Cu},  /* aggre_noc_pcie_tbu */
    {2u, 0x8D058u, 0u, 0x8D058u},  /* ddrss_pcie_sf_tbu */
    {2u, 0x52008u, 1u, 0x6B01Cu},  /* pcie_0_mstr_axi */
    {2u, 0x52008u, 0u, 0x6B014u},  /* pcie_0_slv_axi */
    {2u, 0x52008u, 5u, 0x6B010u},  /* pcie_0_slv_q2a_axi */
    {4u, 0x52008u, 19u, 0x23138u}, /* qupv3_wrap1_core */
    {4u, 0x52008u, 18u, 0x23140u}, /* qupv3_wrap1_core_2x */
    {4u, 0x52010u, 0u, 0x23270u},  /* qupv3_wrap2_core */
    {4u, 0x52010u, 3u, 0x23278u},  /* qupv3_wrap2_core_2x */
    {8u, 0x0B024u, 0u, 0x0B024u},  /* video_axi0 */
    {8u, 0x14008u, 0u, 0x14008u},  /* sdcc2_ahb */
    {8u, 0x6F030u, 0u, 0x6F030u},  /* pcie1_phy_refgen */
    {8u, 0x6F034u, 0u, 0x6F034u},  /* pcie2_phy_refgen */
    {8u, 0x750CCu, 0u, 0x750CCu},  /* aggre_ufs_card_axi */
};
static volatile ULONG gate_ufs_db[2];
static ULONG gate_closed; /* what this sleep switched off, bit per table entry; one owner at a time */

static ULONG knob_read(volatile UCHAR* base, ULONG offset)
{
    return READ_REGISTER_ULONG((volatile ULONG*)(base + offset));
}

/* Called by the last CPU on its way down, before anything is prepared. */
static BOOLEAN knob_allows(VOID)
{
    if (!InterlockedCompareExchange(&knob_any, 0, 0))
        return TRUE;
    if (!knob_gcc || !knob_ufs || !knob_disp)
        return FALSE;
    if (!(knob_read(knob_disp, 0x2004u) & 0x80000000u)) { /* pclk0 runs: the screen is on */
        InterlockedIncrement64(&gate_screen_on);
        return FALSE;
    }
    if ((knob_read(knob_gcc, 0x77018u) & 0x80000000u) || !(knob_read(knob_gcc, 0x77004u) & 0x80000000u)) {
        InterlockedIncrement64(&gate_ufs_off); /* the UFS block is off: do not touch its registers */
        return TRUE;
    }
    gate_ufs_db[0] = knob_read(knob_ufs, 0x58u); /* UTRLDBR, UTMRLDBR (UFSHCI 5.4, 5.5) */
    gate_ufs_db[1] = knob_read(knob_ufs, 0x78u);
    if (gate_ufs_db[0] || gate_ufs_db[1]) {
        InterlockedIncrement64(&gate_ufs_busy);
        return FALSE;
    }
    return TRUE;
}

static VOID gate_close(VOID)
{
    ULONG groups = knob_gate, done = 0u;
    if (!groups || !knob_gcc)
        return;
    for (ULONG i = 0u; i < RTL_NUMBER_OF(gate_clocks); ++i) {
        ULONG value;
        if (!(gate_clocks[i].group & groups))
            continue;
        value = knob_read(knob_gcc, gate_clocks[i].enable);
        if (!(value & (1u << gate_clocks[i].bit)))
            continue;
        WRITE_REGISTER_ULONG((volatile ULONG*)(knob_gcc + gate_clocks[i].enable),
                             value & ~(1u << gate_clocks[i].bit));
        done |= 1u << i;
    }
    if (done) {
        (VOID) knob_read(knob_gcc, 0x52008u);
        InterlockedIncrement64(&gate_entries);
    }
    gate_closed = done;
}

static VOID gate_open(VOID)
{
    ULONG closed = gate_closed;
    if (!closed)
        return;
    gate_closed = 0u;
    for (ULONG i = RTL_NUMBER_OF(gate_clocks); i-- > 0u;)
        if (closed & (1u << i))
            WRITE_REGISTER_ULONG((volatile ULONG*)(knob_gcc + gate_clocks[i].enable),
                                 knob_read(knob_gcc, gate_clocks[i].enable) | (1u << gate_clocks[i].bit));
    for (ULONG i = 0u; i < RTL_NUMBER_OF(gate_clocks); ++i) {
        ULONG tries = 0u;
        if (!(closed & (1u << i)))
            continue;
        while ((knob_read(knob_gcc, gate_clocks[i].status) & 0x80000000u) && tries < 200u) {
            KeStallExecutionProcessor(1u);
            ++tries;
        }
        if (tries >= 200u)
            InterlockedIncrement64(&gate_stuck);
        else if (tries > 5u)
            InterlockedIncrement64(&gate_slow);
    }
}

static VOID knobs_map(VOID)
{
    PHYSICAL_ADDRESS a;
    if (knob_gcc)
        return;
    a.QuadPart = 0x00100000ll;
    knob_gcc = (volatile UCHAR*)MmMapIoSpaceEx(a, 0x1F0000u, PAGE_READWRITE | PAGE_NOCACHE);
    a.QuadPart = 0x01D84000ll;
    knob_ufs = (volatile UCHAR*)MmMapIoSpaceEx(a, 0x1000u, PAGE_READONLY | PAGE_NOCACHE);
    a.QuadPart = 0x0AF00000ll;
    knob_disp = (volatile UCHAR*)MmMapIoSpaceEx(a, 0x3000u, PAGE_READONLY | PAGE_NOCACHE);
}

/* PASSIVE_LEVEL. No CPU can be preparing a deep sleep while this one runs at DISPATCH_LEVEL. */
static VOID knobs_poll(BOOLEAN clear)
{
    WCHAR name[8] = L"LpiX0A";
    static const WCHAR kind[3] = {L'A', L'S', L'W'};
    ULONG vote[6][3], count = 0u, gate, drop;
    KIRQL irql;
    BOOLEAN changed;
    for (ULONG i = 0u; i < 6u; ++i) {
        name[4] = (WCHAR)(L'0' + i);
        for (ULONG j = 0u; j < 3u; ++j) {
            name[5] = kind[j];
            vote[i][j] = registry_query_u_long(name, 0u);
            if (clear && vote[i][j])
                (VOID) registry_set_u_long(name, 0u);
        }
    }
    gate = registry_query_u_long(L"LpiGate", 0u);
    drop = registry_query_u_long(L"LpiDropBcm", 0u);
    if (clear) {
        if (gate)
            (VOID) registry_set_u_long(L"LpiGate", 0u);
        if (drop)
            (VOID) registry_set_u_long(L"LpiDropBcm", 0u);
        return;
    }
    /* Rail levels, crystal clock and bus votes only, no gaps, and never "off" for a rail on the way up. */
    for (; count < 6u && vote[count][0]; ++count) {
        ULONG address = vote[count][0];
        BOOLEAN rail = address == 0x30000u || address == 0x30010u || address == 0x300A0u;
        if (!(rail && vote[count][1] <= 8u && vote[count][2] && vote[count][2] <= 8u) &&
            !(address >= 0x50000u && address < 0x51000u && !(address & 3u)))
            break;
    }
    if (count < 6u && vote[count][0]) {
        LPI_PRINT("qcpep-knob: vote %u refused, nothing applied\n", count);
        count = 0u;
        gate = 0u;
        drop = 0u;
    }
    if (count || gate || drop)
        knobs_map();
    irql = KeRaiseIrqlToDpcLevel();
    changed = count != pipa_sleep_extra_count || gate != knob_gate ||
              (trial == LPI_TRIAL_TIMER && (LONG)(drop != 0u) != pipa_sleep_drop_bcm);
    for (ULONG i = 0u; i < count; ++i)
        for (ULONG j = 0u; j < 3u; ++j)
            if (pipa_sleep_extra[i][j] != vote[i][j])
                changed = TRUE;
    if (changed) {
        for (ULONG i = 0u; i < count; ++i)
            for (ULONG j = 0u; j < 3u; ++j)
                pipa_sleep_extra[i][j] = vote[i][j];
        pipa_sleep_extra_count = count;
        knob_gate = gate;
        if (trial == LPI_TRIAL_TIMER)
            pipa_sleep_drop_bcm = drop != 0u;
        InterlockedExchange(&knob_any, count || gate || drop);
        ++pipa_sleep_extra_rev;
        KeMemoryBarrier();
    }
    KeLowerIrql(irql);
    if (changed)
        LPI_PRINT("qcpep-knob: now votes=%u first=%05x/%x/%x gate=%x drop=%u rev=%u uptime=%llu s\n",
                  count, count ? vote[0][0] : 0u, count ? vote[0][1] : 0u, count ? vote[0][2] : 0u,
                  gate, drop, pipa_sleep_extra_rev, KeQueryInterruptTime() / 10000000ull);
    LPI_PRINT("qcpep-knob: gated=%lld screen-on=%lld ufs-busy=%lld ufs-off=%lld slow=%lld stuck=%lld db=%x/%x\n",
              gate_entries, gate_screen_on, gate_ufs_busy, gate_ufs_off, gate_slow, gate_stuck,
              gate_ufs_db[0], gate_ufs_db[1]);
}

/* Report only: rail, power domain and clock holders, and the devices whose power state reaches this PEP. */
static VOID holders_work(PDEVICE_OBJECT object, PVOID context)
{
    LONGLONG no_wait = 0;
    UNREFERENCED_PARAMETER(object);
    UNREFERENCED_PARAMETER(context);
    knobs_poll(FALSE);
    if ((holders_ticks % 20) != 1) { /* the long report every 10 minutes */
        InterlockedExchange(&holders_busy, 0);
        return;
    }
    LPI_PRINT("qcpep-hold: begin uptime=%llu s\n", KeQueryInterruptTime() / 10000000ull);
    hw_backend_win_holders_dump();
    if (g_pep_dev_list_lock && WdfWaitLockAcquire(g_pep_dev_list_lock, &no_wait) == STATUS_SUCCESS) {
        for (pep_devnode_t* n = g_pep_dev_list_head; n; n = n->next)
            LPI_PRINT("qcpep-hold: dev %wZ win=D%d known=%u state=D%u failed=%u comps=%u comp=%u dstate=%u\n",
                      &n->instance_path, (int)n->current_d_state - 1, n->dpm_backend_state.known,
                      n->dpm_backend_state.state, n->dpm_backend_state.failed, n->comp_cnt,
                      n->runtime_comp != NULL, n->runtime_dstate_scope != NULL);
        WdfWaitLockRelease(g_pep_dev_list_lock);
    } else {
        LPI_PRINT("qcpep-hold: device list busy\n");
    }
    LPI_PRINT("qcpep-hold: end\n");
    InterlockedExchange(&holders_busy, 0);
}
#endif

typedef struct lpi_dependency {
    ULONG processor;
    ULONG options;
} lpi_dependency_t;

typedef struct lpi_state {
    BOOLEAN enabled;
    ULONG dependencies;
    lpi_dependency_t dependency[LPI_PROCESSORS];
    ULONGLONG processors;
    volatile LONG phase;
    BOOLEAN platform;
    BOOLEAN owns_io;
    uint64_t backend_serial;
    ULONGLONG start;
    ULONGLONG requests;
    ULONGLONG elapsed;
} lpi_state_t;

typedef struct lpi_catalog {
    ULONG count;
    lpi_state_t states[LPI_STATES];
} lpi_catalog_t;

static volatile LONG enabled;
static volatile LONG advertised;
static volatile LONG firmware_ready;
static volatile LONG firmware_initialized;
static KMUTEX configuration_lock;
static volatile LONG io_users;
static volatile LONG64 sessions;
static ULONG processor_count;
static ULONG processor_states[LPI_PROCESSORS];
static lpi_catalog_t* catalog;
static volatile LONG rejected_entries;
static volatile LONG ignored_completions;
static volatile LONG resume_failures;
static volatile LONG resume_bits; /* 1 banks restored, 2 quiescent, 4 reopened, at the first failure */
static ULONG trial;
static KTIMER trial_timer;
static KDPC trial_dpc;
/* Why a platform request was refused: index is the value of "why" in prepare(). */
static volatile LONG trial_why[10];
static volatile LONG trial_masks[8];
/* The sleep banks were never read on this tablet, so do it late: by then the cleared LpiTrial
 * value can be flushed to disk, and a crash here cannot repeat on the next boot. */
#define LPI_TRIAL_BIND_100NS (90ull * 10000000ull)
static WDFDEVICE trial_device;
static PIO_WORKITEM trial_item;
static volatile LONG trial_queued;
static volatile LONG trial_go;
static volatile LONG64 trial_short, trial_long, trial_capped;
static volatile UCHAR* trial_frame;
/* Shortest sleep worth it, in us. Stock DTB: min-residency 9987 for this cluster state. */
static ULONG trial_min_us = 10000u;
#if defined(PEP_TARGET_8250)
/* Refusing a request makes Windows ask again at once and spin. So never refuse for a reason that will
 * pass: choose the depth instead, by the value fxppm adds to the PSCI state id for this entry.
 * Deep: 0xC240 (Xiaomi's cluster code), or 0x40 + 0xC200 when the system state is requested too.
 * Light: 0x40 alone, which leaves the cluster on. Parsed _LPI container states: 0x38 bytes each,
 * pointer at fxppm+0xCA28, value at +0x20. Only for the exact fxppm build examined. */
#define FXPPM_STAMP 0x1525B076u
#define FXPPM_SIZE 0x3A000u
#define FXPPM_TABLE 0xCA28u
typedef struct {
    HANDLE Section;
    PVOID MappedBase, ImageBase;
    ULONG ImageSize, Flags;
    USHORT Order, Init, Load, NameOff;
    UCHAR Path[256];
} pipa_module_t;
typedef struct {
    ULONG Count;
    pipa_module_t Mod[1];
} pipa_modules_t;
NTSYSAPI NTSTATUS NTAPI ZwQuerySystemInformation(ULONG, PVOID, ULONG, PULONG);
static volatile LONG64* trial_add_cluster;
static volatile LONG64* trial_add_system;
static volatile LONG64 trial_light, trial_deep, trial_fallback;

static VOID trial_find_table(VOID)
{
    ULONG need = 0u;
    pipa_modules_t* list;
    PUCHAR base = NULL, table;
    (void)ZwQuerySystemInformation(11u, NULL, 0u, &need);
    if (!need)
        return;
    need += 0x2000u;
    list = (pipa_modules_t*)ExAllocatePool2(POOL_FLAG_NON_PAGED, need, POOL_TAG);
    if (!list)
        return;
    if (NT_SUCCESS(ZwQuerySystemInformation(11u, list, need, &need)))
        for (ULONG i = 0u; i < list->Count; ++i)
            if (!_stricmp((char*)list->Mod[i].Path + list->Mod[i].NameOff, "fxppm.sys"))
                base = (PUCHAR)list->Mod[i].ImageBase;
    ExFreePool(list);
    if (!base)
        return;
    ULONG pe = *(ULONG*)(base + 0x3Cu);
    if (*(ULONG*)(base + pe + 8u) != FXPPM_STAMP || *(ULONG*)(base + pe + 80u) != FXPPM_SIZE)
        return;
    table = *(PUCHAR*)(base + FXPPM_TABLE);
    if (!table || !MmIsAddressValid(table) || !MmIsAddressValid(table + 3u * 0x38u - 1u))
        return;
    volatile LONG64* cluster = (volatile LONG64*)(table + 0x38u + 0x20u);
    volatile LONG64* system = (volatile LONG64*)(table + 2u * 0x38u + 0x20u);
    if (*(LONG64*)(table + 0x38u) || *(LONG64*)(table + 2u * 0x38u) || *cluster != 0x40 ||
        *system != 0xC300)
        return;
    InterlockedExchange64(system, 0);
    if (!*(LONG64*)table && *(LONG64*)(table + 0x20u) == 0x20) /* first cluster state: same light code */
        InterlockedExchange64((volatile LONG64*)(table + 0x20u), 0x40);
    trial_add_system = system;
    InterlockedExchangePointer((PVOID volatile*)&trial_add_cluster, (PVOID)cluster);
}

/* What ends a deep sleep: how long it lasted, how far from the planned wake, and the interrupt that is
 * pending on this CPU when it comes back (interrupts are still masked then). */
#define LPI_ICC_HPPIR1 ARM64_SYSREG(3, 0, 12, 12, 2)
static ULONGLONG trial_enter_at, trial_wake_at;
static volatile LONG trial_slept[8];    /* <0.5, <1, <2, <4, <8, <16, <64, more ms */
static volatile LONG trial_early[4];    /* late or within 0.5 ms, <2, <5, more ms before the plan */
static volatile LONG trial_irq_id[16], trial_irq_count[16], trial_irq_other;
static LONG64 trial_offset;

static VOID trial_measure(VOID)
{
    static const ULONG limit[7] = {9600u, 19200u, 38400u, 76800u, 153600u, 307200u, 1228800u};
    ULONGLONG now = _ReadStatusReg(ARM64_CNTVCT);
    ULONGLONG slept = now - trial_enter_at;
    LONG64 early = (LONG64)(trial_wake_at - now);
    LONG id = (LONG)(_ReadStatusReg(LPI_ICC_HPPIR1) & 0xFFFFFFu);
    ULONG i = 0u;
    while (i < 7u && slept >= limit[i])
        ++i;
    InterlockedIncrement(&trial_slept[i]);
    InterlockedIncrement(&trial_early[early < 9600 ? 0 : early < 38400 ? 1 : early < 96000 ? 2 : 3]);
    if (early < 9600)
        return; /* count only the interrupts behind an early wake */
    for (i = 0u; i < 16u; ++i) {
        if (trial_irq_count[i] && trial_irq_id[i] != id)
            continue;
        trial_irq_id[i] = id;
        InterlockedIncrement(&trial_irq_count[i]);
        return;
    }
    InterlockedIncrement(&trial_irq_other);
}

static VOID trial_depth(BOOLEAN deep, BOOLEAN system)
{
    if (!trial_add_cluster)
        return;
    InterlockedExchange64(trial_add_cluster, deep && !system ? 0xC240 : 0x40);
    InterlockedExchange64(trial_add_system, deep ? 0xC200 : 0);
    InterlockedIncrement64(deep ? &trial_deep : &trial_light);
}
#endif
static volatile LONG64 trial_from_frame, trial_from_self, trial_from_other, trial_none, trial_last;

static VOID trial_bind(PDEVICE_OBJECT object, PVOID context)
{
    WDFKEY key = NULL;
    NTSTATUS status;
    UNREFERENCED_PARAMETER(object);
    UNREFERENCED_PARAMETER(context);
    status = WdfDriverOpenParametersRegistryKey(WdfDeviceGetDriver(trial_device), KEY_READ,
                                                WDF_NO_OBJECT_ATTRIBUTES, &key);
    if (NT_SUCCESS(status)) {
        status = ZwFlushKey(WdfRegistryWdmGetHandle(key));
        WdfRegistryClose(key);
    }
    LPI_PRINT("qcpep-lpi: disarm flush status=%08X\n", status);
    if (NT_SUCCESS(status)) { /* never touch new hardware if the disarm is not on disk */
        InterlockedExchange(&trial_go, 1);
        status = lpi_firmware_init(trial_device);
#if defined(PEP_TARGET_8250)
        if (NT_SUCCESS(status) && trial >= LPI_TRIAL_TIMER)
            trial_find_table();
        LPI_PRINT("qcpep-lpi: depth table %s\n", trial_add_cluster ? "found" : "NOT found");
#endif
        LPI_PRINT("qcpep-lpi: trial bind done status=%08X ready=%d\n", status, firmware_ready);
    }
    IoFreeWorkItem(trial_item);
}

/* A container dependency means the state sits above the CPU cluster. */
static BOOLEAN system_level(const lpi_state_t* state)
{
    for (ULONG i = 0u; i < state->dependencies; ++i)
        if (state->dependency[i].processor == MAXULONG)
            return TRUE;
    return FALSE;
}

static VOID trial_report(PKDPC dpc, PVOID context, PVOID a1, PVOID a2)
{
    lpi_catalog_t* data = catalog;
    UNREFERENCED_PARAMETER(dpc);
    UNREFERENCED_PARAMETER(context);
    UNREFERENCED_PARAMETER(a1);
    UNREFERENCED_PARAMETER(a2);
    LPI_PRINT("qcpep-lpi: trial=%u ready=%d rejected=%d ignored=%d resumefail=%d states=%u\n",
              trial, firmware_ready, rejected_entries, ignored_completions, resume_failures,
              data ? data->count : 0u);
    if (trial_device && KeQueryInterruptTime() >= LPI_TRIAL_BIND_100NS &&
        !InterlockedCompareExchange(&trial_queued, 1, 0)) {
        trial_item = IoAllocateWorkItem(WdfDeviceWdmGetDeviceObject(trial_device));
        if (trial_item)
            IoQueueWorkItem(trial_item, trial_bind, DelayedWorkQueue, NULL);
    }
    LPI_PRINT("qcpep-lpi: why args=%d state=%d level=%d fw=%d busy=%d fence=%d backend=%d "
              "quiet=%d transport=%d enter=%d\n",
              trial_why[0], trial_why[1], trial_why[2], trial_why[3], trial_why[4], trial_why[5],
              trial_why[6], trial_why[7], trial_why[8], trial_why[9]);
    LPI_PRINT("qcpep-lpi: masks 1=%d 2=%d 3=%d 4=%d 5=%d 6=%d 7=%d\n", trial_masks[1],
              trial_masks[2], trial_masks[3], trial_masks[4], trial_masks[5], trial_masks[6],
              trial_masks[7]);
#if defined(PEP_TARGET_8250)
    /* every 30 s, once the deep idle trial has done its own setup */
    if (trial_device && KeQueryInterruptTime() >= LPI_TRIAL_BIND_100NS + 300000000ull &&
        InterlockedIncrement(&holders_ticks) &&
        !InterlockedCompareExchange(&holders_busy, 1, 0)) {
        if (!holders_item)
            holders_item = IoAllocateWorkItem(WdfDeviceWdmGetDeviceObject(trial_device));
        if (holders_item)
            IoQueueWorkItem(holders_item, holders_work, DelayedWorkQueue, NULL);
        else
            InterlockedExchange(&holders_busy, 0);
    }
    LPI_PRINT("qcpep-lpi: wake timer short=%lld long=%lld capped=%lld min=%u us\n", trial_short,
              trial_long, trial_capped, trial_min_us);
    LPI_PRINT("qcpep-lpi: depth light=%lld deep=%lld fallback=%lld\n", trial_light, trial_deep,
              trial_fallback);
    if (trial_frame) { /* the timer frame shows both counters */
        ULONG pct = READ_REGISTER_ULONG((volatile ULONG*)(trial_frame + 0x00u));
        ULONG vct = READ_REGISTER_ULONG((volatile ULONG*)(trial_frame + 0x08u));
        LPI_PRINT("qcpep-lpi: counters frame pct=%08x vct=%08x cpu vct=%016llx\n", pct, vct,
                  _ReadStatusReg(ARM64_CNTVCT));
        trial_offset = (LONG)(pct - vct);
    }
    LPI_PRINT("qcpep-lpi: counter offset=%lld slept <.5=%d <1=%d <2=%d <4=%d <8=%d <16=%d <64=%d more=%d\n",
              trial_offset, trial_slept[0], trial_slept[1], trial_slept[2], trial_slept[3],
              trial_slept[4], trial_slept[5], trial_slept[6], trial_slept[7]);
    LPI_PRINT("qcpep-lpi: early ontime=%d <2ms=%d <5ms=%d more=%d\n", trial_early[0], trial_early[1],
              trial_early[2], trial_early[3]);
    for (ULONG i = 0u; i < 16u && trial_irq_count[i]; i += 4u)
        LPI_PRINT("qcpep-lpi: early irq %d:%d %d:%d %d:%d %d:%d other=%d\n", trial_irq_id[i],
                  trial_irq_count[i], trial_irq_id[i + 1u], trial_irq_count[i + 1u], trial_irq_id[i + 2u],
                  trial_irq_count[i + 2u], trial_irq_id[i + 3u], trial_irq_count[i + 3u], trial_irq_other);
    LPI_PRINT("qcpep-lpi: wake source frame=%lld self=%lld other=%lld none=%lld last=%lld us\n",
              trial_from_frame, trial_from_self, trial_from_other, trial_none, trial_last * 10 / 192);
    LPI_PRINT("qcpep-lpi: exit bits=%x captures=%u maxtries=%u retried=%u cfg=%08x irqst=%x irqen=%x "
              "quiet=%u auth=%u\n", resume_bits, pipa_sleep_diag[0], pipa_sleep_diag[1],
              pipa_sleep_diag[2], pipa_sleep_diag[3], pipa_sleep_diag[4], pipa_sleep_diag[5],
              pipa_sleep_diag[6], pipa_sleep_diag[7]);
    LPI_PRINT("qcpep-lpi: real power-downs=%u bits=%x\n", pipa_sleep_diag[36], pipa_sleep_diag[37]);
    if (pipa_sleep_diag[0]) {
        for (ULONG i = 0u; i < 8u; ++i)
            LPI_PRINT("qcpep-lpi: exit tcs%u status=%x ctl=%x en=%x\n", i, pipa_sleep_diag[8u + i * 3u],
                      pipa_sleep_diag[9u + i * 3u], pipa_sleep_diag[10u + i * 3u]);
        LPI_PRINT("qcpep-lpi: exit changed reg=%x expected=%08x found=%08x tcs/cmd=%x\n",
                  pipa_sleep_diag[32] - 1u, pipa_sleep_diag[33], pipa_sleep_diag[34], pipa_sleep_diag[35]);
    }
#endif
    for (ULONG i = 0u; data && i < data->count; ++i)
        LPI_PRINT("qcpep-lpi:  state %u system=%u deps=%u\n", i, system_level(&data->states[i]),
                  data->states[i].dependencies);
    for (ULONG i = 0u; data && i < data->count; ++i)
        LPI_PRINT("qcpep-lpi:  state %u en=%u platform=%u cpus=%llx requests=%llu ms=%llu\n", i,
                  data->states[i].enabled, data->states[i].platform, data->states[i].processors,
                  data->states[i].requests, data->states[i].elapsed / 10000u);
}


/* With the CPU subsystem off, its timers do not run: the RSC/PDC has to wake it. Every CPU records its
 * own next timer on the way into idle; the last one down programs the earliest. */
#define LPI_CNTV_CTL ARM64_SYSREG(3, 3, 14, 3, 1)
#define LPI_CNTV_CVAL ARM64_SYSREG(3, 3, 14, 3, 2)
#define LPI_WAKE_CAP (19200000ull) /* never sleep longer than 1 s at a time */
#if defined(PEP_TARGET_8250)
BOOLEAN hw_backend_win_sleep_timer(ULONGLONG wake);
static volatile LONG64 trial_deadline[LPI_PROCESSORS];
/* Windows' always-on timer: virtual timer of GTDT frame 0 (measured on pipa: armed around platform idle). */

static VOID trial_note_deadline(VOID)
{
    ULONG cpu = KeGetCurrentProcessorNumberEx(NULL);
    ULONGLONG ctl = _ReadStatusReg(LPI_CNTV_CTL);
    if (cpu < LPI_PROCESSORS)
        InterlockedExchange64(&trial_deadline[cpu],
                              (ctl & 3u) == 1u ? (LONG64)_ReadStatusReg(LPI_CNTV_CVAL) : 0);
}

/* When the next timer is due; FALSE if there is none or it is too soon for a deep sleep. */
static BOOLEAN trial_pick_wake(ULONGLONG* due_at)
{
    ULONGLONG now = _ReadStatusReg(ARM64_CNTVCT), wake = MAXULONGLONG;
    ULONG self = KeGetCurrentProcessorNumberEx(NULL);
    volatile LONG64* from = &trial_none;
    if (trial_frame && (READ_REGISTER_ULONG((volatile ULONG*)(trial_frame + 0x3Cu)) & 3u) == 1u) {
        ULONGLONG lo = READ_REGISTER_ULONG((volatile ULONG*)(trial_frame + 0x30u));
        wake = lo | ((ULONGLONG)READ_REGISTER_ULONG((volatile ULONG*)(trial_frame + 0x34u)) << 32);
        from = &trial_from_frame;
    }
    for (ULONG i = 0u; i < processor_count && i < LPI_PROCESSORS; ++i) {
        ULONGLONG due = (ULONGLONG)trial_deadline[i];
        /* A time already past belongs to a timer that has fired and moved to another CPU. */
        if (!due || (i != self && due <= now) || due >= wake)
            continue;
        wake = due;
        from = i == self ? &trial_from_self : &trial_from_other;
    }
    InterlockedIncrement64(from);
    if (from == &trial_none)
        return FALSE; /* nothing would wake the CPUs again */
    trial_last = (LONG64)(wake - now);
    if (wake > now + LPI_WAKE_CAP) {
        wake = now + LPI_WAKE_CAP;
        InterlockedIncrement64(&trial_capped);
    }
    if ((LONG64)(wake - now) < (LONG64)trial_min_us * 192ll / 10ll) { /* costs more than it saves */
        InterlockedIncrement64(&trial_short);
        return FALSE;
    }
    InterlockedIncrement64(&trial_long);
    *due_at = wake - 19200ull; /* wake 1 ms early */
    return TRUE;
}
#endif

BOOLEAN lpi_ready(VOID)
{
    return InterlockedCompareExchange(&enabled, 0, 0) != 0;
}

BOOLEAN lpi_io_enter(VOID)
{
    LONG value = InterlockedCompareExchange(&io_users, 0, 0);
    for (;;) {
        if (value < 0 || value >= LPI_IO_CLOSED - 1)
            return FALSE;
        LONG prior = InterlockedCompareExchange(&io_users, value + 1, value);
        if (prior == value)
            return TRUE;
        value = prior;
    }
}

VOID lpi_io_leave(VOID)
{
    InterlockedDecrement(&io_users);
}

BOOLEAN lpi_io_exclusive(VOID)
{
    return InterlockedCompareExchange(&io_users, 0, 0) == LPI_IO_CLOSED;
}

VOID lpi_io_acquire(VOID)
{
    LARGE_INTEGER delay;
    delay.QuadPart = -10000;
    while (!lpi_io_enter())
        (VOID) KeDelayExecutionThread(KernelMode, FALSE, &delay);
}

VOID lpi_mutex_acquire(PKMUTEX mutex)
{
    lpi_io_acquire();
    (VOID) KeWaitForSingleObject(mutex, Executive, KernelMode, FALSE, NULL);
}

VOID lpi_mutex_release(PKMUTEX mutex)
{
    (VOID) KeReleaseMutex(mutex, FALSE);
    lpi_io_leave();
}

VOID lpi_init(ULONG processors)
{
    trial = registry_query_u_long(L"LpiTrial", 0u);
    if (trial && (trial > LPI_TRIAL_FULL || !NT_SUCCESS(registry_set_u_long(L"LpiTrial", 0u))))
        trial = 0u; /* never trial if it cannot be disarmed */
#if defined(PEP_TARGET_8250)
    if (trial == LPI_TRIAL_VOTES || trial == LPI_TRIAL_FULL)
        pipa_sleep_drop_bcm = 1;
#endif
    if (processors && processors <= LPI_PROCESSORS &&
        (trial || registry_query_u_long(L"CpuIdleEnable", PEP_CPU_DEFAULT_ENABLE) == 1u)) {
        processor_count = processors;
        KeInitializeMutex(&configuration_lock, 0);
        InterlockedExchange(&enabled, 1);
        if (trial) {
#if defined(PEP_TARGET_8250)
            knobs_poll(TRUE);
#endif
            LARGE_INTEGER due;
            due.QuadPart = -300000000ll;
#if defined(PEP_TARGET_8250)
            if (trial >= LPI_TRIAL_TIMER) {
                PHYSICAL_ADDRESS frame;
                frame.QuadPart = 0x17C21000ll;
                trial_min_us = registry_query_u_long(L"LpiMinUs", 10000u);
                if (trial_min_us < 5000u || trial_min_us > 1000000u)
                    trial_min_us = 10000u;
                trial_frame = (volatile UCHAR*)MmMapIoSpaceEx(frame, 0x1000u, PAGE_READONLY | PAGE_NOCACHE);
            }
#endif
            KeInitializeDpc(&trial_dpc, trial_report, NULL);
            KeInitializeTimer(&trial_timer);
            KeSetTimerEx(&trial_timer, due, 30000, &trial_dpc);
            LPI_PRINT("qcpep-lpi: trial %u armed for this boot only\n", trial);
        }
    }
}

NTSTATUS lpi_firmware_init(WDFDEVICE device)
{
    NTSTATUS status;
    if (!lpi_ready())
        return STATUS_SUCCESS;
    if (!device || KeGetCurrentIrql() != PASSIVE_LEVEL)
        return STATUS_INVALID_PARAMETER;
    InterlockedExchange(&firmware_ready, 0);
    if (!hw_backend_ready())
        return STATUS_DEVICE_NOT_READY;
    status = acpi_lpi_init(device);
    if (trial) {
        LPI_PRINT("qcpep-lpi: firmware _DSM status=%08X\n", status);
        status = STATUS_SUCCESS;
        if (!InterlockedCompareExchange(&trial_go, 0, 0)) {
            trial_device = device;
            InterlockedExchange(&firmware_initialized, 1);
            return status;
        }
    }
    if (NT_SUCCESS(status)) {
        InterlockedExchange(&firmware_initialized, 1);
        TraceEvents(TRACE_LEVEL_INFORMATION, TRACE_PPM, "lpi: firmware initialization acknowledged");
        status = hw_backend_win_sleep_bind(device);
        if (trial) {
            LPI_PRINT("qcpep-lpi: sleep bank bind status=%08X\n", status);
            hw_backend_win_sleep_dump();
        }
        if (NT_SUCCESS(status))
            InterlockedExchange(&firmware_ready, 1);
    }
    return status;
}

VOID lpi_firmware_resume(WDFDEVICE device)
{
    if (InterlockedCompareExchange(&firmware_initialized, 0, 0)) {
        NTSTATUS status = lpi_firmware_init(device);
        if (!NT_SUCCESS(status))
            TraceEvents(TRACE_LEVEL_WARNING, TRACE_PPM,
                        "lpi: D0 initialization failed status=%08X", status);
    }
}

static BOOLEAN read_enter(VOID)
{
    LONG64 value = InterlockedCompareExchange64(&sessions, 0, 0);
    for (;;) {
        if (value < 0 || (value >> 32) >= 0x10000)
            return FALSE;
        LONG64 prior = InterlockedCompareExchange64(&sessions, value + LPI_READER, value);
        if (prior == value)
            return TRUE;
        value = prior;
    }
}

static VOID read_leave(VOID)
{
    InterlockedAdd64(&sessions, -LPI_READER);
}

static VOID release_states(ULONG mask)
{
    InterlockedAnd64(&sessions, ~(LONG64)mask);
}

static BOOLEAN configure_begin(VOID)
{
    (VOID) KeWaitForSingleObject(&configuration_lock, Executive, KernelMode, FALSE, NULL);
    if (InterlockedCompareExchange64(&sessions, LPI_CONFIG, 0) == 0)
        return TRUE;
    (VOID) KeReleaseMutex(&configuration_lock, FALSE);
    return FALSE;
}

static VOID configure_end(VOID)
{
    InterlockedExchange64(&sessions, 0);
    (VOID) KeReleaseMutex(&configuration_lock, FALSE);
}

/* The ACPI dependency options retain OS state indices, including empty menus. */
static BOOLEAN coverage(lpi_catalog_t* data, ULONG index, ULONG visiting, ULONG* done)
{
    lpi_state_t* state = &data->states[index];
    ULONG bit = 1u << index;
    if (*done & bit)
        return TRUE;
    if (visiting & bit)
        return FALSE;
    for (ULONG i = 0u; i < state->dependencies; ++i) {
        const lpi_dependency_t* dep = &state->dependency[i];
        if (dep->processor != MAXULONG) {
            state->processors |= (ULONGLONG)1 << dep->processor;
            continue;
        }
        for (ULONG j = 0u; j < data->count; ++j) {
            if (!(dep->options & (1u << j)))
                continue;
            if (!coverage(data, j, visiting | bit, done))
                return FALSE;
            state->processors |= data->states[j].processors;
        }
    }
    *done |= bit;
    return TRUE;
}

static BOOLEAN processor_description(ULONG cpu, PPEP_PPM_LPI_PROCESSOR_STATES data)
{
    if (KeGetCurrentIrql() != PASSIVE_LEVEL || cpu >= processor_count ||
        !data->Count || data->Count > LPI_STATES)
        return FALSE;
    if (!configure_begin())
        return FALSE;
    /* Windows owns the entry registers, architectural flags and context restoration. */
    processor_states[cpu] = data->Count;
    configure_end();
    return TRUE;
}

static BOOLEAN coordinated_description(PPEP_PPM_LPI_COORDINATED_STATES data)
{
    lpi_catalog_t* next;
    lpi_catalog_t* previous;
    ULONG done = 0u;
    BOOLEAN valid = FALSE;
    if (KeGetCurrentIrql() != PASSIVE_LEVEL || data->Count > LPI_STATES)
        return FALSE;
    next = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*next), POOL_TAG);
    if (!next)
        return FALSE;
    if (!configure_begin()) {
        ExFreePool(next);
        return FALSE;
    }
    next->count = data->Count;
    for (ULONG i = 0u; i < next->count; ++i) {
        PPEP_PPM_COORDINATED_LPI_STATE source = &data->LpiStates[i];
        lpi_state_t* state = &next->states[i];
        if (source->DependencyCount > LPI_PROCESSORS ||
            (source->DependencyCount && !source->Dependencies))
            goto done;
        state->enabled = source->Flags.Enabled != 0u;
        state->dependencies = source->DependencyCount;
        for (ULONG j = 0u; j < source->DependencyCount; ++j) {
            PPEP_PPM_LPI_COORDINATED_DEPENDENCY input = &source->Dependencies[j];
            lpi_dependency_t* dep = &state->dependency[j];
            dep->processor = input->TargetProcessor
                                 ? cpu_device_dependency(input->TargetProcessor)
                                 : MAXULONG;
            if ((input->TargetProcessor && dep->processor >= processor_count) ||
                input->OptionCount > LPI_STATES || (input->OptionCount && !input->Options))
                goto done;
            ULONG count = input->TargetProcessor ? processor_states[dep->processor] : next->count;
            for (ULONG k = 0u; k < input->OptionCount; ++k) {
                ULONG option = input->Options[k];
                if (option >= count || (dep->options & (1u << option)))
                    goto done;
                dep->options |= 1u << option;
            }
        }
    }
    for (ULONG i = 0u; i < next->count; ++i) {
        if (!coverage(next, i, 0u, &done))
            goto done;
        ULONGLONG all = MAXULONGLONG >> (64u - processor_count);
        next->states[i].platform = next->states[i].processors == all;
    }
    previous = catalog;
    catalog = next;
    next = previous;
    valid = TRUE;
done:
    configure_end();
    if (next)
        ExFreePool(next);
    TraceEvents(valid ? TRACE_LEVEL_INFORMATION : TRACE_LEVEL_WARNING, TRACE_PPM,
                "lpi: coordinated description states=%lu accepted=%u", data->Count, valid);
    return valid;
}

static NTSTATUS prepare(PPEP_PPM_LPI_PRE_EXECUTE request)
{
    ULONG mask = 0u;
    ULONG root = MAXULONG;
    LONG64 value;
    NTSTATUS status = STATUS_INVALID_PARAMETER;
    BOOLEAN fenced = FALSE;
    uint64_t serial = 0u;
    ULONG why = 0u;
#if defined(PEP_TARGET_8250)
    ULONGLONG wake_at = 0u;
    BOOLEAN deep = TRUE;
#endif
    if (!read_enter())
        return STATUS_DEVICE_BUSY;
    if (!InterlockedCompareExchange(&enabled, 0, 0)) {
        status = STATUS_DEVICE_NOT_READY;
        goto done;
    }
#if defined(PEP_TARGET_8250)
    if (trial >= LPI_TRIAL_TIMER)
        trial_note_deadline();
#endif
    if (trial && catalog && request->CoordinatedStates) {
        ULONG seen = 0u;
        for (ULONG i = 0u; i < request->CoordinatedStateCount && i < 8u; ++i)
            if (request->CoordinatedStates[i] < 3u)
                seen |= 1u << request->CoordinatedStates[i];
        InterlockedIncrement(&trial_masks[seen]);
    }
    if (!catalog || request->CoordinatedStateCount > catalog->count ||
        (request->CoordinatedStateCount && !request->CoordinatedStates))
        goto done;
    for (ULONG i = 0u; i < request->CoordinatedStateCount; ++i) {
        ULONG index = request->CoordinatedStates[i];
        why = 1u;
        if (index >= catalog->count || (mask & (1u << index)))
            goto done;
        if (!catalog->states[index].enabled) {
#if defined(PEP_TARGET_8250)
            /* Windows asks for the "disabled" first cluster state all the same: let it have a light sleep */
            if (trial >= LPI_TRIAL_TIMER) {
                mask |= 1u << index;
                deep = FALSE;
                continue;
            }
#endif
            goto done;
        }
        mask |= 1u << index;
        if (catalog->states[index].platform) {
            if (root != MAXULONG) {
                /* pipa has one cluster, so its state covers every CPU as well. */
                if (!trial)
                    goto done;
                if (!system_level(&catalog->states[index]))
                    continue;
            }
            root = index;
        }
    }
#if defined(PEP_TARGET_8250)
    if (trial >= LPI_TRIAL_TIMER && mask) {
        if (root == MAXULONG || !trial_add_cluster ||
            KeQueryInterruptTime() < LPI_TRIAL_ARM_100NS ||
            !InterlockedCompareExchange(&firmware_ready, 0, 0) || !trial_pick_wake(&wake_at) ||
            !knob_allows())
            deep = FALSE;
        if (!deep)
            root = MAXULONG; /* no hardware preparation, no refusal */
    }
#endif
    if (root != MAXULONG && trial &&
        (trial == LPI_TRIAL_REPORT || KeQueryInterruptTime() < LPI_TRIAL_ARM_100NS ||
         (trial < LPI_TRIAL_SYSTEM && system_level(&catalog->states[root])))) {
        status = STATUS_DEVICE_NOT_READY;
        why = 2u;
        goto done;
    }
    why = 3u;
    if (root != MAXULONG && !InterlockedCompareExchange(&firmware_ready, 0, 0)) {
        status = STATUS_DEVICE_NOT_READY;
        goto done;
    }
    why = 4u;
    value = InterlockedCompareExchange64(&sessions, 0, 0);
    for (;;) {
        if ((ULONG)value & mask) {
            status = STATUS_DEVICE_BUSY;
            goto done;
        }
        LONG64 prior = InterlockedCompareExchange64(&sessions, value | mask, value);
        if (prior == value)
            break;
        value = prior;
    }
    if (root != MAXULONG) {
        why = 5u;
        if (InterlockedCompareExchange(&io_users, LPI_IO_CLOSED, 0) != 0) {
#if defined(PEP_TARGET_8250)
            if (trial >= LPI_TRIAL_TIMER)
                goto light;
#endif
            status = STATUS_DEVICE_BUSY;
            goto rollback;
        }
        fenced = TRUE;
        why = 0u;
        if (!hw_backend_idle_begin(&serial))
            why = 6u;
        else if (!hw_backend_win_idle_quiescent())
            why = 7u;
        else if (!molokai_transport_idle_begin())
            why = 8u;
        if (why) {
#if defined(PEP_TARGET_8250)
            if (trial >= LPI_TRIAL_TIMER)
                goto light;
#endif
            status = STATUS_DEVICE_BUSY;
            goto rollback;
        }
#if defined(PEP_TARGET_8250)
        if (trial >= LPI_TRIAL_TIMER && !hw_backend_win_sleep_timer(wake_at)) {
            why = 8u;
            molokai_transport_idle_end();
            goto light;
        }
#endif
        why = 9u;
        if (!hw_backend_win_sleep_enter()) {
            molokai_transport_idle_end();
#if defined(PEP_TARGET_8250)
            if (trial >= LPI_TRIAL_TIMER)
                goto light;
#endif
            status = STATUS_DEVICE_BUSY;
            goto rollback;
        }
    }
#if defined(PEP_TARGET_8250)
    goto ready;
light:
    /* The driver is busy right now: undo what was taken and sleep lightly. */
    InterlockedIncrement(&trial_why[why < 10u ? why : 0u]);
    InterlockedIncrement64(&trial_fallback);
    if (serial && !hw_backend_idle_end(serial))
        InterlockedExchange(&enabled, 0);
    if (fenced)
        InterlockedExchange(&io_users, 0);
    serial = 0u;
    fenced = FALSE;
    root = MAXULONG;
    deep = FALSE;
ready:
    if (trial >= LPI_TRIAL_TIMER && mask) {
        trial_depth(deep, (mask & 4u) != 0u);
        if (deep) {
            gate_close();
            trial_wake_at = wake_at;
            trial_enter_at = _ReadStatusReg(ARM64_CNTVCT);
        }
    }
#endif
    for (ULONG i = 0u; i < catalog->count; ++i) {
        if (!(mask & (1u << i)))
            continue;
        lpi_state_t* state = &catalog->states[i];
        state->start = KeQueryInterruptTime();
        state->owns_io = i == root;
        state->backend_serial = state->owns_io ? serial : 0u;
        ++state->requests;
        InterlockedExchange(&state->phase, 1);
    }
    status = STATUS_SUCCESS;
    goto done;
rollback:
    if (serial && !hw_backend_idle_end(serial))
        InterlockedExchange(&enabled, 0);
    if (fenced)
        InterlockedExchange(&io_users, 0);
    release_states(mask);
done:
    if (!NT_SUCCESS(status)) {
        InterlockedIncrement(&rejected_entries);
        if (trial)
            InterlockedIncrement(&trial_why[why < 10u ? why : 0u]);
    }
    read_leave();
    return status;
}

static VOID complete(PPEP_PPM_LPI_COMPLETE request)
{
    if (!read_enter())
        return;
    if (!catalog || request->CoordinatedStateCount > catalog->count ||
        (request->CoordinatedStateCount && !request->CoordinatedStates)) {
        InterlockedIncrement(&ignored_completions);
        goto done;
    }
    for (ULONG i = 0u; i < request->CoordinatedStateCount; ++i) {
        ULONG index = request->CoordinatedStates[i];
        if (index >= catalog->count) {
            InterlockedIncrement(&ignored_completions);
            continue;
        }
        lpi_state_t* state = &catalog->states[index];
        if (InterlockedCompareExchange(&state->phase, 2, 1) != 1) {
            /* Completions after a declined entry have no active resource lease. */
            InterlockedIncrement(&ignored_completions);
            continue;
        }
        if (state->owns_io) {
#if defined(PEP_TARGET_8250)
            gate_open();
            if (trial >= LPI_TRIAL_TIMER)
                trial_measure();
#endif
            BOOLEAN restored = hw_backend_win_sleep_exit();
            BOOLEAN quiescent = hw_backend_win_idle_quiescent();
            BOOLEAN reopened = hw_backend_idle_end(state->backend_serial) != 0;
            molokai_transport_idle_end();
            if (!restored || !quiescent || !reopened) {
                if (InterlockedIncrement(&resume_failures) == 1)
                    resume_bits = (restored ? 1 : 0) | (quiescent ? 2 : 0) | (reopened ? 4 : 0) | 8;
                InterlockedExchange(&enabled, 0);
            }
            state->backend_serial = 0u;
            state->owns_io = FALSE;
            InterlockedExchange(&io_users, 0);
        }
        /* This measures the callback interval, not hardware DRIPS residency. */
        state->elapsed += KeQueryInterruptTime() - state->start;
        InterlockedExchange(&state->phase, 0);
        release_states(1u << index);
    }
done:
    read_leave();
}

BOOLEAN lpi_notify(PVOID processor, ULONG notification, PVOID data, BOOLEAN* accepted)
{
    if (!accepted)
        return FALSE;
    *accepted = FALSE;
    switch (notification) {
        case PEP_NOTIFY_PPM_LPI_SUPPORTED:
        case PEP_NOTIFY_PPM_LPI_PROCESSOR_STATES:
        case PEP_NOTIFY_PPM_LPI_COORDINATED_STATES:
        case PEP_NOTIFY_PPM_LPI_PRE_EXECUTE:
        case PEP_NOTIFY_PPM_LPI_COMPLETE:
            break;
        default:
            return FALSE;
    }
    if (data && notification == PEP_NOTIFY_PPM_LPI_PRE_EXECUTE &&
        InterlockedCompareExchange(&advertised, 0, 0) && !lpi_ready()) {
        ((PPEP_PPM_LPI_PRE_EXECUTE)data)->Status = STATUS_DEVICE_NOT_READY;
#if defined(PEP_TARGET_8250)
        if (trial >= LPI_TRIAL_TIMER && trial_add_cluster) { /* after a fault: light sleep, no spinning */
            trial_depth(FALSE, FALSE);
            ((PPEP_PPM_LPI_PRE_EXECUTE)data)->Status = STATUS_SUCCESS;
        }
#endif
        *accepted = TRUE;
        return TRUE;
    }
    if (!data || (!InterlockedCompareExchange(&enabled, 0, 0) &&
                  notification != PEP_NOTIFY_PPM_LPI_COMPLETE))
        return TRUE;
    switch (notification) {
        case PEP_NOTIFY_PPM_LPI_SUPPORTED:
            ((PPEP_PPM_LPI_SUPPORTED)data)->OverrideLpiStates = FALSE;
            InterlockedExchange(&advertised, 1);
            *accepted = TRUE;
            break;
        case PEP_NOTIFY_PPM_LPI_PROCESSOR_STATES:
            *accepted = processor_description(cpu_device_index(processor), data);
            break;
        case PEP_NOTIFY_PPM_LPI_COORDINATED_STATES:
            *accepted = coordinated_description(data);
            break;
        case PEP_NOTIFY_PPM_LPI_PRE_EXECUTE:
            ((PPEP_PPM_LPI_PRE_EXECUTE)data)->Status = prepare(data);
            *accepted = TRUE;
            break;
        case PEP_NOTIFY_PPM_LPI_COMPLETE:
            complete(data);
            *accepted = TRUE;
            break;
    }
    return TRUE;
}

VOID lpi_stop(VOID)
{
    if (trial && InterlockedCompareExchange(&enabled, 0, 0)) {
        KeCancelTimer(&trial_timer);
        KeFlushQueuedDpcs();
    }
    InterlockedExchange(&enabled, 0);
    InterlockedExchange(&firmware_ready, 0);
    InterlockedExchange(&firmware_initialized, 0);
    /* Active firmware transitions retain their resident catalog until completion. */
    if (InterlockedCompareExchange64(&sessions, LPI_CONFIG, 0) == 0) {
        lpi_catalog_t* previous = catalog;
        catalog = NULL;
        if (previous)
            ExFreePool(previous);
        InterlockedExchange64(&sessions, 0);
    }
}
