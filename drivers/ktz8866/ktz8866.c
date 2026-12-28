/*
 * ktz8866.c - minimal KMDF SPB client for the Kinetic KTZ8866 backlight on Xiaomi Pad 6 (pipa).
 * Bus: pipa i2c11 (\_SB.IC10, QUP1 SE3), 7-bit address 0x11 (from the stock DTB).
 *
 * Stage 1 goal: prove I2C transfers reach real chips. At D0 the driver reads and logs the
 * chip registers (DbgPrint + device registry key "Ktz*"). It does NOT re-initialise the chip:
 * the bootloader/UEFI already enabled it. Brightness is written only if the device key has a
 * DWORD "Brightness" (0..2047); change it and restart the device to apply.
 * The backlight follows the console display state (power button / screen timeout): off with the panel.
 * Register map: Linux drivers/video/backlight/ktz8866.c.
 */
#include <ntddk.h>
#include <wdf.h>
#include <ntstrsafe.h>
#include <spb.h>
#define RESHUB_USE_HELPER_ROUTINES
#include <reshub.h>

#define KTZ_DEVICE_ID   0x01
#define KTZ_BL_CFG1     0x02
#define KTZ_BL_CFG2     0x03
#define KTZ_BRT_LSB     0x04
#define KTZ_BRT_MSB     0x05
#define KTZ_BL_EN       0x08
#define KTZ_BIAS_CFG1   0x09
#define KTZ_FLAG        0x0F
#define KTZ_MAX_BRT     2047

#define LOG(fmt, ...) DbgPrintEx(DPFLTR_IHVDRIVER_ID, DPFLTR_ERROR_LEVEL, "ktz8866: " fmt "\n", __VA_ARGS__)

typedef struct _DEV_CTX {
    LARGE_INTEGER conn;
    BOOLEAN haveConn;
    WDFIOTARGET spb;
    PVOID dispReg;          /* GUID_CONSOLE_DISPLAY_STATE registration */
    UCHAR savedEn, savedLsb, savedMsb;
    BOOLEAN blanked;
    /* pipa (15 Dec): display on/off from elishrgpu (\Callback\PipaDisplayPower) as well */
    PCALLBACK_OBJECT kmdCbObj;
    PVOID kmdCbReg;
    WDFWORKITEM work;
    WDFWAITLOCK lock;
    volatile LONG want;     /* 1 on, 0 off, -1 nothing pending */
    volatile LONG wantSrc;  /* 1 console display state, 2 elishrgpu monitor power, 3 elishrgpu visibility */
    volatile LONG wantLevel; /* pipa (18 Dec): brightness from the KMD's DXGK_BRIGHTNESS_INTERFACE, -1 none */
} DEV_CTX, *PDEV_CTX;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(DEV_CTX, GetCtx)

DRIVER_INITIALIZE DriverEntry;
EVT_WDF_DRIVER_DEVICE_ADD KtzDeviceAdd;
EVT_WDF_DEVICE_PREPARE_HARDWARE KtzPrepare;
EVT_WDF_DEVICE_RELEASE_HARDWARE KtzRelease;
EVT_WDF_DEVICE_D0_ENTRY KtzD0Entry;

/* GUID_CONSOLE_DISPLAY_STATE (defined locally so no extra GUID library is needed) */
static const GUID KtzGuidDisplayState = { 0x6fe69556, 0x704a, 0x47a0, { 0x8f, 0x24, 0xc2, 0x8d, 0x93, 0x6f, 0xda, 0x47 } };
static NTSTATUS KtzWrite(PDEV_CTX c, UCHAR reg, UCHAR val);
static NTSTATUS KtzRead(PDEV_CTX c, UCHAR reg, UCHAR *val);
static VOID KtzSaveDword(WDFDEVICE d, PCWSTR name, ULONG v);

/* pipa (15 Dec): a small text log in \SystemRoot\Temp\ktz8866.log (fetched by the test cycle), PASSIVE only */
static VOID KtzFileLog(PCSTR fmt, ...)
{
    CHAR line[200]; va_list ap; UNICODE_STRING name; OBJECT_ATTRIBUTES oa; IO_STATUS_BLOCK io; HANDLE h;
    LARGE_INTEGER t, lt; TIME_FIELDS tf; size_t len = 0;
    if (KeGetCurrentIrql() != PASSIVE_LEVEL) return;
    KeQuerySystemTime(&t); ExSystemTimeToLocalTime(&t, &lt); RtlTimeToTimeFields(&lt, &tf);
    RtlStringCbPrintfA(line, sizeof(line), "%02d:%02d:%02d.%03d ", tf.Hour, tf.Minute, tf.Second, tf.Milliseconds);
    RtlStringCbLengthA(line, sizeof(line), &len);
    va_start(ap, fmt);
    RtlStringCbVPrintfA(line + len, sizeof(line) - len - 2, fmt, ap);
    va_end(ap);
    RtlStringCbCatA(line, sizeof(line), "\r\n");
    RtlStringCbLengthA(line, sizeof(line), &len);
    RtlInitUnicodeString(&name, L"\\SystemRoot\\Temp\\ktz8866.log");
    InitializeObjectAttributes(&oa, &name, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    if (NT_SUCCESS(ZwCreateFile(&h, FILE_APPEND_DATA | SYNCHRONIZE, &oa, &io, NULL, FILE_ATTRIBUTE_NORMAL,
                                FILE_SHARE_READ, FILE_OPEN_IF, FILE_SYNCHRONOUS_IO_NONALERT, NULL, 0))) {
        ZwWriteFile(h, NULL, NULL, NULL, &io, line, (ULONG)len, NULL, NULL);
        ZwClose(h);
    }
}
#define FLOG(fmt, ...) do { LOG(fmt, __VA_ARGS__); KtzFileLog(fmt, __VA_ARGS__); } while (0)

/* Turn the backlight off / restore it.  Serialized by c->lock; PASSIVE_LEVEL (work item). */
static VOID KtzApply(PDEV_CTX c, BOOLEAN on, LONG src)
{
    NTSTATUS st = STATUS_SUCCESS;
    if (!c->spb) return;
    WdfWaitLockAcquire(c->lock, NULL);
    if (!on && !c->blanked) {
        if (NT_SUCCESS(KtzRead(c, KTZ_BL_EN, &c->savedEn)) && NT_SUCCESS(KtzRead(c, KTZ_BRT_LSB, &c->savedLsb)) &&
            NT_SUCCESS(KtzRead(c, KTZ_BRT_MSB, &c->savedMsb))) {
            KtzWrite(c, KTZ_BRT_LSB, 0); KtzWrite(c, KTZ_BRT_MSB, 0);
            st = KtzWrite(c, KTZ_BL_EN, (UCHAR)(c->savedEn & ~0x40));   /* bit6 = BL_EN */
            c->blanked = TRUE;
        } else {
            st = STATUS_IO_DEVICE_ERROR;
        }
        FLOG("display off (src %ld) -> backlight off (bl_en was 0x%02X) st=0x%08X", src, c->savedEn, st);
    } else if (on && c->blanked) {
        st = KtzWrite(c, KTZ_BL_EN, c->savedEn);
        KtzWrite(c, KTZ_BRT_LSB, c->savedLsb); KtzWrite(c, KTZ_BRT_MSB, c->savedMsb);
        c->blanked = FALSE;
        FLOG("display on (src %ld) -> backlight restored st=0x%08X", src, st);
    } else {
        FLOG("display %s (src %ld): backlight already %s", on ? "on" : "off", src, c->blanked ? "off" : "on");
    }
    WdfWaitLockRelease(c->lock);
}

EVT_WDF_WORKITEM KtzWork;
VOID KtzWork(WDFWORKITEM w)
{
    PDEV_CTX c = GetCtx(WdfWorkItemGetParentObject(w));
    LONG want = InterlockedExchange(&c->want, -1);
    LONG lvl = InterlockedExchange(&c->wantLevel, -1);
    if (want >= 0)
        KtzApply(c, want != 0, c->wantSrc);
    if (lvl >= 0 && c->spb) {
        /* pipa (18 Dec): Windows brightness slider; 0..2047, never fully dark from here */
        ULONG v = (ULONG)lvl;
        NTSTATUS st = STATUS_SUCCESS;
        if (v > 2047u) v = 2047u;
        if (v < 8u) v = 8u;
        WdfWaitLockAcquire(c->lock, NULL);
        if (c->blanked) {            /* screen is off: the new level applies when it comes back */
            c->savedLsb = (UCHAR)(v & 7u);
            c->savedMsb = (UCHAR)((v >> 3) & 0xFFu);
        } else {
            st = KtzWrite(c, KTZ_BRT_LSB, (UCHAR)(v & 7u));
            if (NT_SUCCESS(st)) st = KtzWrite(c, KTZ_BRT_MSB, (UCHAR)((v >> 3) & 0xFFu));
        }
        WdfWaitLockRelease(c->lock);
        KtzSaveDword(WdfWorkItemGetParentObject(w), L"KtzBrightnessNow", v);
        FLOG("brightness %lu from the display driver st=0x%08X", v, st);
    }
}

static VOID KtzRequest(PDEV_CTX c, BOOLEAN on, LONG src)
{
    c->wantSrc = src;
    InterlockedExchange(&c->want, on ? 1 : 0);
    if (c->work)
        WdfWorkItemEnqueue(c->work);
}

/* Console display on/off (power button, screen timeout): turn the backlight off with the panel.
 * Value: 0 = off, 1 = on, 2 = dimmed. Called at PASSIVE_LEVEL, also once right after registering. */
POWER_SETTING_CALLBACK KtzDisplayState;
NTSTATUS KtzDisplayState(LPCGUID g, PVOID val, ULONG len, PVOID ctx)
{
    PDEV_CTX c = (PDEV_CTX)ctx;
    UNREFERENCED_PARAMETER(g);
    if (len < sizeof(ULONG)) return STATUS_SUCCESS;
    KtzFileLog("console display state %lu", *(PULONG)val);
    KtzRequest(c, *(PULONG)val != 0, 1);
    return STATUS_SUCCESS;
}

/* pipa: elishrgpu notifies \Callback\PipaDisplayPower: Argument1 = 1 on / 0 off, Argument2 = source
 * (2 monitor power D-state, 3 VidPN source visibility).  Any IRQL <= DISPATCH: only queue. */
CALLBACK_FUNCTION KtzKmdDisplay;
VOID KtzKmdDisplay(PVOID ctx, PVOID a1, PVOID a2)
{
    PDEV_CTX c = (PDEV_CTX)ctx;
    if ((ULONG_PTR)a2 == 4u) {       /* pipa (18 Dec): Argument1 = brightness level 0..2047 */
        InterlockedExchange(&c->wantLevel, (LONG)(ULONG_PTR)a1);
        if (c->work)
            WdfWorkItemEnqueue(c->work);
        return;
    }
    KtzRequest(c, (ULONG_PTR)a1 != 0, (LONG)(ULONG_PTR)a2);
}

typedef struct { SPB_TRANSFER_LIST list; SPB_TRANSFER_LIST_ENTRY second; } SEQ2;

static NTSTATUS KtzRead(PDEV_CTX c, UCHAR reg, UCHAR *val)
{
    SEQ2 s; WDF_MEMORY_DESCRIPTOR in; ULONG_PTR got = 0; NTSTATUS st;
    RtlZeroMemory(&s, sizeof(s));
    SPB_TRANSFER_LIST_INIT(&s.list, 2);
    s.list.Transfers[0] = SPB_TRANSFER_LIST_ENTRY_INIT_SIMPLE(SpbTransferDirectionToDevice, 0, &reg, 1);
    s.list.Transfers[1] = SPB_TRANSFER_LIST_ENTRY_INIT_SIMPLE(SpbTransferDirectionFromDevice, 0, val, 1);
    WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&in, &s, sizeof(s));
    st = WdfIoTargetSendIoctlSynchronously(c->spb, NULL, IOCTL_SPB_EXECUTE_SEQUENCE, &in, NULL, NULL, &got);
    return st;
}

static NTSTATUS KtzWrite(PDEV_CTX c, UCHAR reg, UCHAR val)
{
    UCHAR b[2] = { reg, val }; WDF_MEMORY_DESCRIPTOR m; ULONG_PTR n = 0;
    WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&m, b, sizeof(b));
    return WdfIoTargetSendWriteSynchronously(c->spb, NULL, &m, NULL, NULL, &n);
}

static VOID KtzSaveDword(WDFDEVICE d, PCWSTR name, ULONG v)
{
    WDFKEY k; UNICODE_STRING n;
    if (!NT_SUCCESS(WdfDeviceOpenRegistryKey(d, PLUGPLAY_REGKEY_DEVICE, KEY_WRITE, WDF_NO_OBJECT_ATTRIBUTES, &k))) return;
    RtlInitUnicodeString(&n, name);
    WdfRegistryAssignULong(k, &n, v);
    WdfRegistryClose(k);
}


NTSTATUS DriverEntry(PDRIVER_OBJECT drv, PUNICODE_STRING path)
{
    WDF_DRIVER_CONFIG cfg;
    WDF_DRIVER_CONFIG_INIT(&cfg, KtzDeviceAdd);
    return WdfDriverCreate(drv, path, WDF_NO_OBJECT_ATTRIBUTES, &cfg, WDF_NO_HANDLE);
}

NTSTATUS KtzDeviceAdd(WDFDRIVER drv, PWDFDEVICE_INIT init)
{
    WDF_PNPPOWER_EVENT_CALLBACKS pnp; WDF_OBJECT_ATTRIBUTES a; WDFDEVICE dev;
    UNREFERENCED_PARAMETER(drv);
    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnp);
    pnp.EvtDevicePrepareHardware = KtzPrepare;
    pnp.EvtDeviceReleaseHardware = KtzRelease;
    pnp.EvtDeviceD0Entry = KtzD0Entry;
    WdfDeviceInitSetPnpPowerEventCallbacks(init, &pnp);
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&a, DEV_CTX);
    return WdfDeviceCreate(&init, &a, &dev);
}

NTSTATUS KtzPrepare(WDFDEVICE dev, WDFCMRESLIST raw, WDFCMRESLIST xl)
{
    PDEV_CTX c = GetCtx(dev); ULONG i; NTSTATUS st;
    WDF_OBJECT_ATTRIBUTES a; WDF_IO_TARGET_OPEN_PARAMS op; UNICODE_STRING path;
    DECLARE_UNICODE_STRING_SIZE(buf, RESOURCE_HUB_PATH_SIZE);
    UNREFERENCED_PARAMETER(raw);
    for (i = 0; i < WdfCmResourceListGetCount(xl); i++) {
        PCM_PARTIAL_RESOURCE_DESCRIPTOR r = WdfCmResourceListGetDescriptor(xl, i);
        if (r->Type == CmResourceTypeConnection && r->u.Connection.Class == CM_RESOURCE_CONNECTION_CLASS_SERIAL &&
            r->u.Connection.Type == CM_RESOURCE_CONNECTION_TYPE_SERIAL_I2C) {
            c->conn.LowPart = r->u.Connection.IdLowPart; c->conn.HighPart = r->u.Connection.IdHighPart;
            c->haveConn = TRUE; break;
        }
    }
    if (!c->haveConn) { LOG("no I2C connection resource"); return STATUS_INSUFFICIENT_RESOURCES; }
    st = RESOURCE_HUB_CREATE_PATH_FROM_ID(&buf, c->conn.LowPart, c->conn.HighPart);
    if (!NT_SUCCESS(st)) return st;
    path = buf;
    WDF_OBJECT_ATTRIBUTES_INIT(&a); a.ParentObject = dev;
    st = WdfIoTargetCreate(dev, &a, &c->spb);
    if (!NT_SUCCESS(st)) return st;
    WDF_IO_TARGET_OPEN_PARAMS_INIT_OPEN_BY_NAME(&op, &path, GENERIC_READ | GENERIC_WRITE);
    st = WdfIoTargetOpen(c->spb, &op);
    LOG("open SPB target st=0x%08X", st);
    if (NT_SUCCESS(st) && !c->work) {
        WDF_WORKITEM_CONFIG wc; WDF_OBJECT_ATTRIBUTES wa;
        WDF_WORKITEM_CONFIG_INIT(&wc, KtzWork);
        WDF_OBJECT_ATTRIBUTES_INIT(&wa); wa.ParentObject = dev;
        c->want = -1; c->wantLevel = -1;
        (VOID)WdfWaitLockCreate(WDF_NO_OBJECT_ATTRIBUTES, &c->lock);
        (VOID)WdfWorkItemCreate(&wc, &wa, &c->work);
    }
    if (NT_SUCCESS(st) && !c->kmdCbReg) {
        UNICODE_STRING cbn; OBJECT_ATTRIBUTES coa; NTSTATUS cs;
        RtlInitUnicodeString(&cbn, L"\\Callback\\PipaDisplayPower");
        InitializeObjectAttributes(&coa, &cbn, OBJ_CASE_INSENSITIVE | OBJ_PERMANENT | OBJ_KERNEL_HANDLE, NULL, NULL);
        cs = ExCreateCallback(&c->kmdCbObj, &coa, TRUE, TRUE);
        if (NT_SUCCESS(cs))
            c->kmdCbReg = ExRegisterCallback(c->kmdCbObj, KtzKmdDisplay, c);
        FLOG("elishrgpu display callback st=0x%08X reg %p", cs, c->kmdCbReg);
    }
    if (NT_SUCCESS(st) && !c->dispReg) {
        NTSTATUS rs = PoRegisterPowerSettingCallback(WdfDeviceWdmGetDeviceObject(dev), &KtzGuidDisplayState,
                                                     KtzDisplayState, c, &c->dispReg);
        FLOG("display-state callback st=0x%08X", rs);
    }
    return st;
}

NTSTATUS KtzRelease(WDFDEVICE dev, WDFCMRESLIST xl)
{
    PDEV_CTX c = GetCtx(dev); UNREFERENCED_PARAMETER(xl);
    if (c->dispReg) { PoUnregisterPowerSettingCallback(c->dispReg); c->dispReg = NULL; }
    if (c->kmdCbReg) { ExUnregisterCallback(c->kmdCbReg); c->kmdCbReg = NULL; }
    if (c->kmdCbObj) { ObDereferenceObject(c->kmdCbObj); c->kmdCbObj = NULL; }
    if (c->work) WdfWorkItemFlush(c->work);
    if (c->spb) { WdfIoTargetClose(c->spb); WdfObjectDelete(c->spb); c->spb = NULL; }
    return STATUS_SUCCESS;
}

NTSTATUS KtzD0Entry(WDFDEVICE dev, WDF_POWER_DEVICE_STATE prev)
{
    PDEV_CTX c = GetCtx(dev);
    static const UCHAR regs[] = { KTZ_DEVICE_ID, KTZ_BL_CFG1, KTZ_BL_CFG2, KTZ_BRT_LSB, KTZ_BRT_MSB, KTZ_BL_EN, KTZ_BIAS_CFG1, KTZ_FLAG };
    UCHAR v[sizeof(regs)] = { 0 }; ULONG i, okmask = 0, packed = 0; NTSTATUS st, first = STATUS_SUCCESS;
    WDFKEY k; UNICODE_STRING n; ULONG want;
    UNREFERENCED_PARAMETER(prev);

    for (i = 0; i < sizeof(regs); i++) {
        st = KtzRead(c, regs[i], &v[i]);
        if (NT_SUCCESS(st)) okmask |= 1u << i; else if (NT_SUCCESS(first)) first = st;
        LOG("reg 0x%02X = 0x%02X st=0x%08X", regs[i], v[i], st);
    }
    KtzSaveDword(dev, L"KtzReadOkMask", okmask);
    KtzSaveDword(dev, L"KtzFirstError", (ULONG)first);
    KtzSaveDword(dev, L"KtzDeviceId", v[0]);
    KtzSaveDword(dev, L"KtzBlEn", v[5]);
    packed = ((ULONG)v[4] << 3) | (v[3] & 7);
    KtzSaveDword(dev, L"KtzBrightnessNow", packed);
    FLOG("D0Entry id=0x%02X bl_en=0x%02X brightness=%lu okmask=0x%02X", v[0], v[5], packed, okmask);

    if (NT_SUCCESS(WdfDeviceOpenRegistryKey(dev, PLUGPLAY_REGKEY_DEVICE, KEY_READ, WDF_NO_OBJECT_ATTRIBUTES, &k))) {
        RtlInitUnicodeString(&n, L"Brightness");
        if (NT_SUCCESS(WdfRegistryQueryULong(k, &n, &want))) {
            if (want > KTZ_MAX_BRT) want = KTZ_MAX_BRT;
            if (want == 0) want = 1;  /* never blank the panel from here */
            st = KtzWrite(c, KTZ_BRT_LSB, (UCHAR)(want & 7));
            if (NT_SUCCESS(st)) st = KtzWrite(c, KTZ_BRT_MSB, (UCHAR)((want >> 3) & 0xFF));
            LOG("set brightness %lu st=0x%08X", want, st);
            KtzSaveDword(dev, L"KtzLastSetStatus", (ULONG)st);
        }
        WdfRegistryClose(k);
    }
    return STATUS_SUCCESS;  /* never fail start: a dead I2C read must not take the device down */
}
