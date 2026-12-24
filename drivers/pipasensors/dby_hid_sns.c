/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Huawei MatePad 11 (DBY-W09) Windows 11 VHF HID Sensor Collection (HUTRR39 Usage Page 0x20)
 * Exposes 3D Accelerometer, Gyrometer, Magnetometer, Compass, and Ambient Light (ST VD6281)
 * with 270-degree landscape axis mapping for DBY-W09.
 */

#include "dby_sensors.h"
#include <wdf.h>
#include <vhf.h>

#define HID_RPT_ACCEL   1u
#define HID_RPT_GYRO    2u
#define HID_RPT_MAG     3u
#define HID_RPT_ALS     4u
#define HID_RPT_ORIENT  5u

#define HID_SNS_FEATURE_PROPS(cs_lo, cs_hi) \
    0x0A, 0x09, 0x03, 0x15, 0x01, 0x25, 0x03, 0x75, 0x08, 0x95, 0x01, \
    0xA1, 0x02, \
      0x0A, 0x30, 0x08, 0x0A, 0x31, 0x08, 0x0A, 0x32, 0x08, \
      0xB1, 0x00, \
    0xC0, \
    0x0A, 0x16, 0x03, 0x15, 0x01, 0x25, 0x06, 0x75, 0x08, 0x95, 0x01, \
    0xA1, 0x02, \
      0x0A, 0x40, 0x08, 0x0A, 0x41, 0x08, 0x0A, 0x42, 0x08, \
      0x0A, 0x43, 0x08, 0x0A, 0x44, 0x08, 0x0A, 0x45, 0x08, \
      0xB1, 0x00, \
    0xC0, \
    0x0A, 0x19, 0x03, 0x15, 0x01, 0x25, 0x06, 0x75, 0x08, 0x95, 0x01, \
    0xA1, 0x02, \
      0x0A, 0x50, 0x08, 0x0A, 0x51, 0x08, 0x0A, 0x52, 0x08, \
      0x0A, 0x53, 0x08, 0x0A, 0x54, 0x08, 0x0A, 0x55, 0x08, \
      0xB1, 0x00, \
    0xC0, \
    0x0A, 0x01, 0x02, 0x15, 0x01, 0x25, 0x07, 0x75, 0x08, 0x95, 0x01, \
    0xA1, 0x02, \
      0x0A, 0x00, 0x08, 0x0A, 0x01, 0x08, 0x0A, 0x02, 0x08, 0x0A, 0x03, 0x08, \
      0x0A, 0x04, 0x08, 0x0A, 0x05, 0x08, 0x0A, 0x06, 0x08, \
      0xB1, 0x00, \
    0xC0, \
    0x0A, 0x0E, 0x03, 0x15, 0x00, 0x27, 0xFF, 0xFF, 0x00, 0x00, 0x55, 0x00, 0x75, 0x10, 0x95, 0x01, 0xB1, 0x02, \
    0x0A, cs_lo, cs_hi, 0x15, 0x00, 0x27, 0xFF, 0xFF, 0x00, 0x00, 0x55, 0x00, 0x75, 0x10, 0x95, 0x01, 0xB1, 0x02

#define HID_SNS_INPUT_HDR \
    0x0A, 0x01, 0x02, 0x15, 0x01, 0x25, 0x07, 0x75, 0x08, 0x95, 0x01, \
    0xA1, 0x02, \
      0x0A, 0x00, 0x08, 0x0A, 0x01, 0x08, 0x0A, 0x02, 0x08, 0x0A, 0x03, 0x08, \
      0x0A, 0x04, 0x08, 0x0A, 0x05, 0x08, 0x0A, 0x06, 0x08, \
      0x81, 0x00, \
    0xC0, \
    0x0A, 0x02, 0x02, 0x15, 0x01, 0x25, 0x06, 0x75, 0x08, 0x95, 0x01, \
    0xA1, 0x02, \
      0x0A, 0x10, 0x08, 0x0A, 0x11, 0x08, 0x0A, 0x12, 0x08, \
      0x0A, 0x13, 0x08, 0x0A, 0x14, 0x08, 0x0A, 0x15, 0x08, \
      0x81, 0x00, \
    0xC0

static const UCHAR g_SensorHidDesc[] = {
    /* ---- Report ID 1: 3D Accelerometer (0x73) ---- */
    0x05, 0x20, 0x09, 0x73, 0xA1, 0x01,
    0x85, HID_RPT_ACCEL,
    HID_SNS_FEATURE_PROPS(0x52, 0x14),
    HID_SNS_INPUT_HDR,
    0x0A, 0x53, 0x04, 0x0A, 0x54, 0x04, 0x0A, 0x55, 0x04,
    0x16, 0x01, 0x80, 0x26, 0xFF, 0x7F, 0x55, 0x0D, 0x75, 0x10, 0x95, 0x03, 0x81, 0x02,
    0xC0,

    /* ---- Report ID 2: 3D Gyrometer (0x76) ---- */
    0x05, 0x20, 0x09, 0x76, 0xA1, 0x01,
    0x85, HID_RPT_GYRO,
    HID_SNS_FEATURE_PROPS(0x56, 0x14),
    HID_SNS_INPUT_HDR,
    0x0A, 0x57, 0x04, 0x0A, 0x58, 0x04, 0x0A, 0x59, 0x04,
    0x16, 0x01, 0x80, 0x26, 0xFF, 0x7F, 0x55, 0x0E, 0x75, 0x10, 0x95, 0x03, 0x81, 0x02,
    0xC0,

    /* ---- Report ID 3: Magnetometer (0xC2) inside Sensor Collection (0x01) — 0.1 mG (Unit Exp -1, +/-327.67 uT) ---- */
    0x05, 0x20, 0x09, 0x01, 0xA1, 0x01,
      0x05, 0x20, 0x09, 0xC2, 0xA1, 0x00,
        0x85, HID_RPT_MAG,
        HID_SNS_FEATURE_PROPS(0x84, 0x14),
        HID_SNS_INPUT_HDR,
        0x0A, 0x85, 0x04, 0x0A, 0x86, 0x04, 0x0A, 0x87, 0x04,
        0x16, 0x01, 0x80, 0x26, 0xFF, 0x7F, 0x55, 0x0F, 0x75, 0x10, 0x95, 0x03, 0x81, 0x02,
        0x0A, 0x88, 0x04, 0x15, 0x01, 0x25, 0x03, 0x55, 0x00, 0x75, 0x08, 0x95, 0x01,
        0xA1, 0x02,
          0x0A, 0xE0, 0x08, 0x0A, 0xE1, 0x08, 0x0A, 0xE2, 0x08,
          0x81, 0x00,
        0xC0,
      0xC0,
    0xC0,

    /* ---- Report ID 4: Ambient Light Sensor (0x41) ---- */
    0x05, 0x20, 0x09, 0x41, 0xA1, 0x01,
    0x85, HID_RPT_ALS,
    HID_SNS_FEATURE_PROPS(0xD1, 0x14),
    HID_SNS_INPUT_HDR,
    0x0A, 0xD1, 0x04,
    0x15, 0x00, 0x27, 0xFF, 0xFF, 0x01, 0x00, 0x55, 0x00, 0x75, 0x20, 0x95, 0x01, 0x81, 0x02,
    0xC0,

    /* ---- Report ID 5: 9-Axis Device Orientation (0x8A) — Quaternion (0x0483) Unit Exp -4 ---- */
    0x05, 0x20, 0x09, 0x8A, 0xA1, 0x01,
    0x85, HID_RPT_ORIENT,
    HID_SNS_FEATURE_PROPS(0x70, 0x14),
    HID_SNS_INPUT_HDR,
    0x0A, 0x83, 0x04,
    0x16, 0xF0, 0xD8, 0x26, 0x10, 0x27, 0x55, 0x0C, 0x75, 0x10, 0x95, 0x04, 0x81, 0x02,
    0x0A, 0x88, 0x04, 0x15, 0x01, 0x25, 0x03, 0x55, 0x00, 0x75, 0x08, 0x95, 0x01,
    0xA1, 0x02,
      0x0A, 0xE0, 0x08, 0x0A, 0xE1, 0x08, 0x0A, 0xE2, 0x08,
      0x81, 0x00,
    0xC0,
    0xC0
};

#pragma pack(push, 1)
typedef struct {
    u8  report_id;
    u8  conn_type;
    u8  report_state;
    u8  power_state;
    u8  sensor_state;
    u16 report_interval;
    u16 change_sens;
} HID_SNS_FEATURE;

typedef struct {
    u8  report_id;
    u8  sensor_state;
    u8  sensor_event;
    s16 x, y, z;
} HID_SNS_3AXIS_IN;

typedef struct {
    u8  report_id;
    u8  sensor_state;
    u8  sensor_event;
    s16 x, y, z;
    u8  accuracy;
} HID_SNS_MAG_IN;

typedef struct {
    u8  report_id;
    u8  sensor_state;
    u8  sensor_event;
    s16 qx, qy, qz, qw;
    u8  accuracy;
} HID_SNS_ORIENT_IN;

typedef struct {
    u8  report_id;
    u8  sensor_state;
    u8  sensor_event;
    u32 val;
} HID_SNS_1VAL_IN;
#pragma pack(pop)

static VHFHANDLE g_Vhf = NULL;
static WDFSPINLOCK g_HidLock = NULL;
static HID_SNS_FEATURE   g_Feat[6];
static HID_SNS_3AXIS_IN  g_Last3[3];
static HID_SNS_MAG_IN    g_LastMag;
static HID_SNS_1VAL_IN   g_LastAls;
static HID_SNS_ORIENT_IN g_LastOrient;

/* {317fc439-3f77-41c8-b09e-08ad63272aa3} = GUID_GPIOBUTTONS_LAPTOPSLATE_INTERFACE */
static const GUID GUID_DBY_LAPTOPSLATE =
    { 0x317fc439, 0x3f77, 0x41c8, { 0xb0, 0x9e, 0x08, 0xad, 0x63, 0x27, 0x2a, 0xa3 } };
/* {cb3a4004-46f0-11d0-b08f-00609713053f} = GUID_DEVICE_INTERFACE_ARRIVAL */
static const GUID GUID_DBY_IFACE_ARRIVAL =
    { 0xcb3a4004, 0x46f0, 0x11d0, { 0xb0, 0x8f, 0x00, 0x60, 0x97, 0x13, 0x05, 0x3f } };

static PVOID       g_SlateNotif = NULL;
static WDFWORKITEM g_SlateWorkItem = NULL;
static WDFTIMER    g_SlateRetryTimer = NULL;
static WCHAR       g_SlateLinkBuf[260];
static USHORT      g_SlateLinkLen = 0;
static ULONG       g_SlateRetryCount = 0;

static VOID EvtSlateWorkItem(WDFWORKITEM WorkItem)
{
    UNREFERENCED_PARAMETER(WorkItem);
    WCHAR localBuf[260];
    USHORT len = 0;
    ULONG retry = 0;

    if (g_HidLock) WdfSpinLockAcquire(g_HidLock);
    len = g_SlateLinkLen;
    if (len > 0 && len < sizeof(localBuf) - sizeof(WCHAR)) {
        RtlCopyMemory(localBuf, g_SlateLinkBuf, len);
        localBuf[len / sizeof(WCHAR)] = L'\0';
    } else {
        len = 0;
    }
    retry = g_SlateRetryCount;
    g_SlateRetryCount++;
    if (g_HidLock) WdfSpinLockRelease(g_HidLock);

    if (len == 0) return;

    UNICODE_STRING us;
    us.Buffer = localBuf;
    us.Length = len;
    us.MaximumLength = (USHORT)(len + sizeof(WCHAR));

    OBJECT_ATTRIBUTES oa;
    InitializeObjectAttributes(&oa, &us, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);

    HANDLE h = NULL;
    IO_STATUS_BLOCK iosb;
    RtlZeroMemory(&iosb, sizeof(iosb));
    NTSTATUS stOpen = ZwCreateFile(
        &h,
        FILE_WRITE_DATA | SYNCHRONIZE,
        &oa,
        &iosb,
        NULL,
        0,
        FILE_SHARE_READ | FILE_SHARE_WRITE,
        FILE_OPEN,
        FILE_SYNCHRONOUS_IO_NONALERT,
        NULL,
        0);

    if (NT_SUCCESS(stOpen)) {
        UCHAR slate = 0; /* 0 = Slate/Tablet mode */
        NTSTATUS stWr = ZwWriteFile(h, NULL, NULL, NULL, &iosb, &slate, 1, NULL, NULL);
        ZwClose(h);
        elish_log("hid: slate(0) injected stWr=0x%x retry=%u\n", (u32)stWr, retry);
    } else {
        elish_log("hid: slate open failed st=0x%x retry=%u\n", (u32)stOpen, retry);
    }

    if (g_SlateRetryTimer) {
        static const ULONG kDelaysSec[] = { 4, 4, 4, 4, 4, 5, 5, 10 };
        if (retry < (sizeof(kDelaysSec) / sizeof(kDelaysSec[0]))) {
            WdfTimerStart(g_SlateRetryTimer, WDF_REL_TIMEOUT_IN_SEC(kDelaysSec[retry]));
        }
    }
}

static VOID EvtSlateRetryTimer(WDFTIMER Timer)
{
    UNREFERENCED_PARAMETER(Timer);
    if (g_SlateWorkItem) {
        WdfWorkItemEnqueue(g_SlateWorkItem);
    }
}

static NTSTATUS EvtSlateInterfaceChange(PVOID NotificationStructure, PVOID Context)
{
    UNREFERENCED_PARAMETER(Context);
    PDEVICE_INTERFACE_CHANGE_NOTIFICATION notif =
        (PDEVICE_INTERFACE_CHANGE_NOTIFICATION)NotificationStructure;

    if (notif &&
        RtlCompareMemory(&notif->Event, &GUID_DBY_IFACE_ARRIVAL, sizeof(GUID)) == sizeof(GUID) &&
        notif->SymbolicLinkName &&
        notif->SymbolicLinkName->Length > 0) {
        USHORT copyBytes = notif->SymbolicLinkName->Length;
        if (copyBytes > (USHORT)(sizeof(g_SlateLinkBuf) - sizeof(WCHAR))) {
            copyBytes = (USHORT)(sizeof(g_SlateLinkBuf) - sizeof(WCHAR));
        }
        if (g_HidLock) WdfSpinLockAcquire(g_HidLock);
        RtlCopyMemory(g_SlateLinkBuf, notif->SymbolicLinkName->Buffer, copyBytes);
        g_SlateLinkBuf[copyBytes / sizeof(WCHAR)] = L'\0';
        g_SlateLinkLen = copyBytes;
        g_SlateRetryCount = 0;
        if (g_HidLock) WdfSpinLockRelease(g_HidLock);

        if (g_SlateWorkItem) {
            WdfWorkItemEnqueue(g_SlateWorkItem);
        }
    }
    return STATUS_SUCCESS;
}

static s16 clamp_s16(s64 v)
{
    if (v > 32767) return 32767;
    if (v < -32767) return -32767;
    return (s16)v;
}

static s16 clamp_q16(s64 v)
{
    if (v > 10000) return 10000;
    if (v < -10000) return -10000;
    return (s16)v;
}

static u32 g_hid_feat_logs = 0;

static VOID EvtVhfGetFeature(PVOID Ctx, VHFOPERATIONHANDLE Op, PVOID Unused, PHID_XFER_PACKET Pkt)
{
    UNREFERENCED_PARAMETER(Ctx); UNREFERENCED_PARAMETER(Unused);
    u8 id = Pkt->reportId;
    if (g_hid_feat_logs < 40) { g_hid_feat_logs++; elish_log("hid: GetFeature id=%u len=%u\n", id, Pkt->reportBufferLen); }
    if (id >= 1 && id <= 5 && Pkt->reportBufferLen >= sizeof(HID_SNS_FEATURE)) {
        RtlCopyMemory(Pkt->reportBuffer, &g_Feat[id], sizeof(HID_SNS_FEATURE));
        VhfAsyncOperationComplete(Op, STATUS_SUCCESS);
    } else {
        VhfAsyncOperationComplete(Op, STATUS_INVALID_PARAMETER);
    }
}

static VOID EvtVhfSetFeature(PVOID Ctx, VHFOPERATIONHANDLE Op, PVOID Unused, PHID_XFER_PACKET Pkt)
{
    UNREFERENCED_PARAMETER(Ctx); UNREFERENCED_PARAMETER(Unused);
    u8 id = Pkt->reportId;
    if (g_hid_feat_logs < 40) { g_hid_feat_logs++; elish_log("hid: SetFeature id=%u len=%u\n", id, Pkt->reportBufferLen); }
    if (id >= 1 && id <= 5 && Pkt->reportBufferLen >= sizeof(HID_SNS_FEATURE)) {
        RtlCopyMemory(&g_Feat[id], Pkt->reportBuffer, sizeof(HID_SNS_FEATURE));
        g_Feat[id].report_id = id;
        g_Feat[id].sensor_state = 2;
        VhfAsyncOperationComplete(Op, STATUS_SUCCESS);
    } else {
        VhfAsyncOperationComplete(Op, STATUS_INVALID_PARAMETER);
    }
}

static VOID EvtVhfGetInputReport(PVOID Ctx, VHFOPERATIONHANDLE Op, PVOID Unused, PHID_XFER_PACKET Pkt)
{
    UNREFERENCED_PARAMETER(Ctx); UNREFERENCED_PARAMETER(Unused);
    u8 id = Pkt->reportId;
    NTSTATUS st = STATUS_SUCCESS;
    if (g_HidLock) WdfSpinLockAcquire(g_HidLock);
    if ((id == HID_RPT_ACCEL || id == HID_RPT_GYRO) && Pkt->reportBufferLen >= sizeof(HID_SNS_3AXIS_IN)) {
        g_Last3[id].sensor_event = 5;
        RtlCopyMemory(Pkt->reportBuffer, &g_Last3[id], sizeof(HID_SNS_3AXIS_IN));
    } else if (id == HID_RPT_MAG && Pkt->reportBufferLen >= sizeof(HID_SNS_MAG_IN)) {
        g_LastMag.sensor_event = 5;
        RtlCopyMemory(Pkt->reportBuffer, &g_LastMag, sizeof(HID_SNS_MAG_IN));
    } else if (id == HID_RPT_ALS && Pkt->reportBufferLen >= sizeof(HID_SNS_1VAL_IN)) {
        g_LastAls.sensor_event = 5;
        RtlCopyMemory(Pkt->reportBuffer, &g_LastAls, sizeof(HID_SNS_1VAL_IN));
    } else if (id == HID_RPT_ORIENT && Pkt->reportBufferLen >= sizeof(HID_SNS_ORIENT_IN)) {
        g_LastOrient.sensor_event = 5;
        RtlCopyMemory(Pkt->reportBuffer, &g_LastOrient, sizeof(HID_SNS_ORIENT_IN));
    } else {
        st = STATUS_INVALID_PARAMETER;
    }
    if (g_HidLock) WdfSpinLockRelease(g_HidLock);
    VhfAsyncOperationComplete(Op, st);
}

NTSTATUS elish_hid_init(PVOID WdfDevicePtr)
{
    WDFDEVICE dev = (WDFDEVICE)WdfDevicePtr;
    if (!g_HidLock) {
        WDF_OBJECT_ATTRIBUTES la;
        WDF_OBJECT_ATTRIBUTES_INIT(&la);
        la.ParentObject = dev;
        WdfSpinLockCreate(&la, &g_HidLock);
    }
    for (u8 id = 1; id <= 5; id++) {
        g_Feat[id].report_id = id;
        g_Feat[id].conn_type = 1;
        g_Feat[id].report_state = 2;
        g_Feat[id].power_state = 2;
        g_Feat[id].sensor_state = 2;
        g_Feat[id].report_interval = 100;
        g_Feat[id].change_sens = 0;
    }
    for (u8 id = 1; id <= 2; id++) {
        g_Last3[id].report_id = id; g_Last3[id].sensor_state = 2; g_Last3[id].sensor_event = 4;
    }
    g_Last3[HID_RPT_ACCEL].z = -1000;
    g_LastMag.report_id = HID_RPT_MAG; g_LastMag.sensor_state = 2; g_LastMag.sensor_event = 4; g_LastMag.accuracy = 3;
    g_LastAls.report_id = HID_RPT_ALS; g_LastAls.sensor_state = 2; g_LastAls.sensor_event = 4;
    g_LastOrient.report_id = HID_RPT_ORIENT; g_LastOrient.sensor_state = 2; g_LastOrient.sensor_event = 4;
    g_LastOrient.qw = 10000; g_LastOrient.accuracy = 3;

    VHF_CONFIG cfg;
    VHF_CONFIG_INIT(&cfg, WdfDeviceWdmGetDeviceObject(dev), sizeof(g_SensorHidDesc), (PUCHAR)g_SensorHidDesc);
    cfg.VendorID = 0x12D1;
    cfg.ProductID = 0x8250;
    cfg.VersionNumber = 3;
    cfg.EvtVhfAsyncOperationGetFeature = EvtVhfGetFeature;
    cfg.EvtVhfAsyncOperationSetFeature = EvtVhfSetFeature;
    cfg.EvtVhfAsyncOperationGetInputReport = EvtVhfGetInputReport;

    NTSTATUS st = VhfCreate(&cfg, &g_Vhf);
    if (!NT_SUCCESS(st)) {
        elish_log("hid: VhfCreate failed 0x%x\n", (u32)st);
        return st;
    }
    st = VhfStart(g_Vhf);
    elish_log("hid: VHF Sensor Collection (HUTRR39 5-sensor native-portrait) started st=0x%x\n", (u32)st);

    /* Register PnP notification on GUID_GPIOBUTTONS_LAPTOPSLATE_INTERFACE to inject Slate(0) mode at boot */
    if (!g_SlateWorkItem) {
        WDF_WORKITEM_CONFIG wiCfg;
        WDF_OBJECT_ATTRIBUTES wiAttr;
        WDF_WORKITEM_CONFIG_INIT(&wiCfg, EvtSlateWorkItem);
        WDF_OBJECT_ATTRIBUTES_INIT(&wiAttr);
        wiAttr.ParentObject = dev;
        WdfWorkItemCreate(&wiCfg, &wiAttr, &g_SlateWorkItem);
    }
    if (!g_SlateRetryTimer) {
        WDF_TIMER_CONFIG tCfg;
        WDF_OBJECT_ATTRIBUTES tAttr;
        WDF_TIMER_CONFIG_INIT(&tCfg, EvtSlateRetryTimer);
        WDF_OBJECT_ATTRIBUTES_INIT(&tAttr);
        tAttr.ParentObject = dev;
        WdfTimerCreate(&tCfg, &tAttr, &g_SlateRetryTimer);
    }
    if (!g_SlateNotif) {
        NTSTATUS stPnP = IoRegisterPlugPlayNotification(
            EventCategoryDeviceInterfaceChange,
            PNPNOTIFY_DEVICE_INTERFACE_INCLUDE_EXISTING_INTERFACES,
            (PVOID)&GUID_DBY_LAPTOPSLATE,
            WdfDriverWdmGetDriverObject(WdfGetDriver()),
            EvtSlateInterfaceChange,
            dev,
            &g_SlateNotif);
        elish_log("hid: slate PnP notify reg st=0x%x\n", (u32)stPnP);
    }
    return st;
}

void elish_hid_stop(void)
{
    if (g_SlateNotif) {
        IoUnregisterPlugPlayNotificationEx(g_SlateNotif);
        g_SlateNotif = NULL;
    }
    if (g_SlateRetryTimer) {
        WdfTimerStop(g_SlateRetryTimer, TRUE);
        g_SlateRetryTimer = NULL;
    }
    if (g_SlateWorkItem) {
        WdfWorkItemFlush(g_SlateWorkItem);
        g_SlateWorkItem = NULL;
    }
    if (g_Vhf) {
        VhfDelete(g_Vhf, TRUE);
        g_Vhf = NULL;
    }
    g_HidLock = NULL;
}

static BOOLEAN g_hid_sub_logged[6] = { 0 };

void elish_hid_submit_sensor(u32 kind, s32 v0, s32 v1, s32 v2)
{
    if (!g_Vhf || kind < 1 || kind > 4) return;
    NTSTATUS st = STATUS_SUCCESS;
    if (g_HidLock) WdfSpinLockAcquire(g_HidLock);
    if (kind == HID_RPT_ACCEL) {
        /* DBY-W09 panel is native portrait (1600x2560, DMDO_DEFAULT=portrait, DMDO_270=landscape).
         * SLPI accel already aligns with native portrait axes (+X right, +Y up, +Z out); HID negates gravity. */
        g_Last3[1].report_id = 1; g_Last3[1].sensor_state = 2; g_Last3[1].sensor_event = 4;
        g_Last3[1].x = clamp_s16(-((s64)v0 * 1000) / 9807);
        g_Last3[1].y = clamp_s16(-((s64)v1 * 1000) / 9807);
        g_Last3[1].z = clamp_s16(-((s64)v2 * 1000) / 9807);
        HID_XFER_PACKET p = { (PUCHAR)&g_Last3[1], sizeof(HID_SNS_3AXIS_IN), 1 };
        st = VhfReadReportSubmit(g_Vhf, &p);
    } else if (kind == HID_RPT_GYRO) {
        /* Native portrait axes: Win_X = +SLPI_X, Win_Y = +SLPI_Y, Win_Z = +SLPI_Z */
        g_Last3[2].report_id = 2; g_Last3[2].sensor_state = 2; g_Last3[2].sensor_event = 4;
        g_Last3[2].x = clamp_s16(((s64)v0 * 5730) / 1000);
        g_Last3[2].y = clamp_s16(((s64)v1 * 5730) / 1000);
        g_Last3[2].z = clamp_s16(((s64)v2 * 5730) / 1000);
        HID_XFER_PACKET p = { (PUCHAR)&g_Last3[2], sizeof(HID_SNS_3AXIS_IN), 2 };
        st = VhfReadReportSubmit(g_Vhf, &p);
    } else if (kind == HID_RPT_MAG) {
        /* Native portrait axes + 0.1 mG (Unit Exp -1 -> v / 10) */
        g_LastMag.report_id = 3; g_LastMag.sensor_state = 2; g_LastMag.sensor_event = 4;
        g_LastMag.x = clamp_s16(v0 / 10);
        g_LastMag.y = clamp_s16(v1 / 10);
        g_LastMag.z = clamp_s16(v2 / 10);
        g_LastMag.accuracy = 3;
        HID_XFER_PACKET p = { (PUCHAR)&g_LastMag, sizeof(HID_SNS_MAG_IN), 3 };
        st = VhfReadReportSubmit(g_Vhf, &p);
    } else if (kind == HID_RPT_ALS) {
        g_LastAls.report_id = 4; g_LastAls.sensor_state = 2; g_LastAls.sensor_event = 4;
        g_LastAls.val = (v0 > 0) ? (u32)(v0 / 1000) : 0u;
        HID_XFER_PACKET p = { (PUCHAR)&g_LastAls, sizeof(HID_SNS_1VAL_IN), 4 };
        st = VhfReadReportSubmit(g_Vhf, &p);
    }
    if (g_HidLock) WdfSpinLockRelease(g_HidLock);
    if (!g_hid_sub_logged[kind]) {
        g_hid_sub_logged[kind] = TRUE;
        elish_log("hid: first report kind=%u st=0x%x\n", kind, (u32)st);
    }
}

void elish_hid_submit_quat(s32 qx, s32 qy, s32 qz, s32 qw, u32 accuracy)
{
    if (!g_Vhf) return;
    /* Native portrait panel quaternion: pass SLPI quaternion directly */
    u8 acc = (accuracy >= 3) ? 3u : ((accuracy == 2) ? 2u : 1u);

    NTSTATUS st = STATUS_SUCCESS;
    if (g_HidLock) WdfSpinLockAcquire(g_HidLock);
    g_LastOrient.report_id = HID_RPT_ORIENT;
    g_LastOrient.sensor_state = 2;
    g_LastOrient.sensor_event = 4;
    g_LastOrient.qx = clamp_q16(qx);
    g_LastOrient.qy = clamp_q16(qy);
    g_LastOrient.qz = clamp_q16(qz);
    g_LastOrient.qw = clamp_q16(qw);
    g_LastOrient.accuracy = acc;
    HID_XFER_PACKET p = { (PUCHAR)&g_LastOrient, sizeof(HID_SNS_ORIENT_IN), HID_RPT_ORIENT };
    st = VhfReadReportSubmit(g_Vhf, &p);
    if (g_HidLock) WdfSpinLockRelease(g_HidLock);
    if (!g_hid_sub_logged[HID_RPT_ORIENT]) {
        g_hid_sub_logged[HID_RPT_ORIENT] = TRUE;
        elish_log("hid: first report kind=%u st=0x%x\n", HID_RPT_ORIENT, (u32)st);
    }
}
