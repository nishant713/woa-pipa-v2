/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Huawei MatePad 11 2021 (DBY-W09) SLPI Sensor Hub Driver (dby-sensors.sys) */

#include "dby_sensors.h"
#include <wdf.h>
static const GUID DBY_GUID_CONSOLE_DISPLAY_STATE = { 0x6fe69556, 0x704a, 0x47a0, { 0x8f, 0x24, 0xc2, 0x8d, 0x93, 0x6f, 0xda, 0x47 } };

static HANDLE g_LogHandle = NULL;
static volatile LONG g_DisplayOn = 1;
static KEVENT g_WakeEvent;
static BOOLEAN g_WakeEventInit = FALSE;
static PVOID g_DisplayCallbackHandle = NULL;

void elish_log_init(void)
{
    UNICODE_STRING path;
    OBJECT_ATTRIBUTES oa;
    IO_STATUS_BLOCK iosb;
    RtlInitUnicodeString(&path, L"\\??\\C:\\elish\\dby-sensors.log");
    InitializeObjectAttributes(&oa, &path, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    ZwCreateFile(&g_LogHandle, FILE_GENERIC_WRITE | SYNCHRONIZE, &oa, &iosb, NULL,
                 FILE_ATTRIBUTE_NORMAL, FILE_SHARE_READ | FILE_SHARE_WRITE,
                 FILE_OPEN_IF, FILE_SYNCHRONOUS_IO_NONALERT | FILE_WRITE_THROUGH, NULL, 0);
    if (g_LogHandle) {   /* pipa: append, so a restarted instance does not wipe the first one's log */
        FILE_STANDARD_INFORMATION fsi; FILE_POSITION_INFORMATION fpi;
        if (NT_SUCCESS(ZwQueryInformationFile(g_LogHandle, &iosb, &fsi, sizeof(fsi), FileStandardInformation))) {
            fpi.CurrentByteOffset = fsi.EndOfFile;
            ZwSetInformationFile(g_LogHandle, &iosb, &fpi, sizeof(fpi), FilePositionInformation);
        }
    }
}

void elish_log_close(void)
{
    if (g_LogHandle) { ZwClose(g_LogHandle); g_LogHandle = NULL; }
}

void elish_log(const char *fmt, ...)
{
    char buf[256];
    va_list ap;
    int len = 0;
    va_start(ap, fmt);
    const char *p = fmt;
    while (*p && len < (int)sizeof(buf) - 2) {
        if (*p == '%' && p[1]) {
            p++;
            int is_ll = 0;
            if (*p == 'l' && p[1] == 'l') { is_ll = 1; p += 2; }
            if (*p == 's') {
                const char *s = va_arg(ap, const char *);
                if (!s) s = "(null)";
                while (*s && len < (int)sizeof(buf) - 2) buf[len++] = *s++;
            } else if (*p == 'u' || *p == 'd') {
                int is_signed = (*p == 'd');
                long long v = is_ll ? va_arg(ap, long long) : (is_signed ? (long long)va_arg(ap, int) : (long long)va_arg(ap, unsigned int));
                if (is_signed && v < 0) { buf[len++] = '-'; v = -v; }
                char tmp[24]; int n = 0;
                unsigned long long uv = (unsigned long long)v;
                do { tmp[n++] = (char)('0' + (uv % 10)); uv /= 10; } while (uv && n < 24);
                while (n-- > 0 && len < (int)sizeof(buf) - 2) buf[len++] = tmp[n];
            } else if (*p == 'x' || *p == 'X') {
                unsigned long long v = is_ll ? va_arg(ap, unsigned long long) : (unsigned long long)va_arg(ap, unsigned int);
                const char *hex = (*p == 'X') ? "0123456789ABCDEF" : "0123456789abcdef";
                char tmp[20]; int n = 0;
                do { tmp[n++] = hex[v & 0xF]; v >>= 4; } while (v && n < 20);
                while (n-- > 0 && len < (int)sizeof(buf) - 2) buf[len++] = tmp[n];
            } else {
                buf[len++] = *p;
            }
            p++;
        } else {
            buf[len++] = *p++;
        }
    }
    va_end(ap);
    buf[len] = '\0';
    DbgPrintEx(DPFLTR_IHVDRIVER_ID, DPFLTR_INFO_LEVEL, "dby-sns: %s", buf);
    if (g_LogHandle && KeGetCurrentIrql() == PASSIVE_LEVEL) {
        IO_STATUS_BLOCK iosb;
        ZwWriteFile(g_LogHandle, NULL, NULL, NULL, &iosb, buf, (ULONG)len, NULL, NULL);
    }
}

u8 *elish_load_fw(const char *name, u32 *out_size)
{
    WCHAR wpath[180];
    const WCHAR *prefix = L"\\SystemRoot\\System32\\drivers\\dby-sensors\\";
    u32 idx = 0;
    while (prefix[idx]) { wpath[idx] = prefix[idx]; idx++; }
    for (u32 i = 0; name[i] && idx < 178; i++) wpath[idx++] = (WCHAR)name[i];
    wpath[idx] = 0;

    UNICODE_STRING path;
    OBJECT_ATTRIBUTES oa;
    IO_STATUS_BLOCK iosb;
    HANDLE h = NULL;
    FILE_STANDARD_INFORMATION fsi;
    *out_size = 0;

    RtlInitUnicodeString(&path, wpath);
    InitializeObjectAttributes(&oa, &path, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    NTSTATUS st = ZwCreateFile(&h, FILE_GENERIC_READ | SYNCHRONIZE, &oa, &iosb, NULL,
                               FILE_ATTRIBUTE_NORMAL, FILE_SHARE_READ, FILE_OPEN,
                               FILE_SYNCHRONOUS_IO_NONALERT, NULL, 0);
    if (!NT_SUCCESS(st)) return NULL;

    st = ZwQueryInformationFile(h, &iosb, &fsi, sizeof(fsi), FileStandardInformation);
    if (!NT_SUCCESS(st) || fsi.EndOfFile.QuadPart <= 0 || fsi.EndOfFile.QuadPart > 16 * 1024 * 1024) {
        ZwClose(h); return NULL;
    }
    u32 sz = (u32)fsi.EndOfFile.QuadPart;
    u8 *buf = (u8 *)ExAllocatePool2(POOL_FLAG_NON_PAGED, sz, ELISH_TAG);
    if (!buf) { ZwClose(h); return NULL; }
    st = ZwReadFile(h, NULL, NULL, NULL, &iosb, buf, sz, NULL, NULL);
    ZwClose(h);
    if (!NT_SUCCESS(st) || iosb.Information != sz) {
        ExFreePoolWithTag(buf, ELISH_TAG);
        return NULL;
    }
    *out_size = sz;
    return buf;
}

void elish_free_fw(u8 *buf)
{
    if (buf) ExFreePoolWithTag(buf, ELISH_TAG);
}

static volatile BOOLEAN g_StopThread = FALSE;
static PKTHREAD g_WorkerThread = NULL;

static NTSTATUS DisplayStateCallback(LPCGUID SettingGuid, PVOID Value, ULONG ValueLength, PVOID Context)
{
    UNREFERENCED_PARAMETER(Context);
    if (IsEqualGUID(SettingGuid, &DBY_GUID_CONSOLE_DISPLAY_STATE) && Value && ValueLength >= sizeof(ULONG)) {
        ULONG state = *(PULONG)Value; /* 0=Off, 1=On, 2=Dimmed */
        LONG on = (state != 0) ? 1 : 0;
        LONG prev = InterlockedExchange(&g_DisplayOn, on);
        if (prev != on) {
            elish_log("pwr: display state -> %u (%s)\n", (u32)state, on ? "RESUME" : "PAUSE");
            if (g_WakeEventInit) {
                if (on) KeSetEvent(&g_WakeEvent, IO_NO_INCREMENT, FALSE);
                else    KeClearEvent(&g_WakeEvent);
            }
        }
    }
    return STATUS_SUCCESS;
}

static VOID SensorWorkerThread(PVOID Context)
{
    UNREFERENCED_PARAMETER(Context);

    /* Wait 3.5s so dby-audio ADSP boot finishes DSP_HANDOVER & releases RSC_TCS(0)/lcx/lmx/QMP first */
    elish_sleep_ms(3500);
    if (g_StopThread) {
        PsTerminateSystemThread(STATUS_SUCCESS);
        return;
    }

    elish_sns_init();
    elish_slpi_set_qrtr_rx(elish_sns_on_qrtr);
    elish_slpi_set_fastrpc_rx(elish_fastrpc_on_rx);
    if (!elish_slpi_start()) {
        elish_log("slpi: elish_slpi_start FAILED\n");
        PsTerminateSystemThread(STATUS_SUCCESS);
        return;
    }

    elish_sns_publish_tftp();
    elish_log("slpi: worker thread pumping QRTR + FastRPC + QMI sensors (DRIPS-safe)...\n");

    while (!g_StopThread) {
        if (!g_DisplayOn && g_WakeEventInit) {
            KeWaitForSingleObject(&g_WakeEvent, Executive, KernelMode, FALSE, NULL);
            if (g_StopThread) break;
        }
        elish_slpi_pump();
        elish_fastrpc_try_start();
        elish_sns_tick();
        elish_sleep_ms(10);
    }

    elish_log("slpi: worker thread stopping\n");
    PsTerminateSystemThread(STATUS_SUCCESS);
}

static NTSTATUS EvtDevicePrepareHardware(WDFDEVICE Device, WDFCMRESLIST Raw, WDFCMRESLIST Translated)
{
    UNREFERENCED_PARAMETER(Raw);
    UNREFERENCED_PARAMETER(Translated);

    elish_log_init();
    elish_log("=== dby-sensors.sys v1.0.0.1 PrepareHardware (DBY-W09 21MiB SLPI + PEP-safe + DRIPS-safe + 5-Sensor HUTRR39) ===\n");

    KeInitializeEvent(&g_WakeEvent, NotificationEvent, TRUE);
    g_WakeEventInit = TRUE;
    g_DisplayOn = 1;

    NTSTATUS pst = PoRegisterPowerSettingCallback(
        WdfDeviceWdmGetDeviceObject(Device),
        &DBY_GUID_CONSOLE_DISPLAY_STATE,
        DisplayStateCallback,
        NULL,
        &g_DisplayCallbackHandle);
    elish_log("pwr: PoRegisterPowerSettingCallback st=0x%x\n", (u32)pst);

    elish_hid_init(Device);

    g_StopThread = FALSE;
    HANDLE hThread = NULL;
    NTSTATUS st = PsCreateSystemThread(&hThread, THREAD_ALL_ACCESS, NULL, NULL, NULL, SensorWorkerThread, NULL);
    if (NT_SUCCESS(st) && hThread) {
        ObReferenceObjectByHandle(hThread, THREAD_ALL_ACCESS, *PsThreadType, KernelMode, (PVOID *)&g_WorkerThread, NULL);
        ZwClose(hThread);
    } else {
        elish_log("slpi: PsCreateSystemThread failed 0x%x\n", (u32)st);
    }
    return STATUS_SUCCESS;
}

static NTSTATUS EvtDeviceReleaseHardware(WDFDEVICE Device, WDFCMRESLIST Translated)
{
    UNREFERENCED_PARAMETER(Device);
    UNREFERENCED_PARAMETER(Translated);
    if (g_DisplayCallbackHandle) {
        PoUnregisterPowerSettingCallback(g_DisplayCallbackHandle);
        g_DisplayCallbackHandle = NULL;
    }
    g_StopThread = TRUE;
    if (g_WakeEventInit) {
        KeSetEvent(&g_WakeEvent, IO_NO_INCREMENT, FALSE);
    }
    if (g_WorkerThread) {
        KeWaitForSingleObject(g_WorkerThread, Executive, KernelMode, FALSE, NULL);
        ObDereferenceObject(g_WorkerThread);
        g_WorkerThread = NULL;
    }
    elish_hid_stop();
    elish_fastrpc_stop();
    elish_slpi_stop();
    elish_log_close();
    return STATUS_SUCCESS;
}

static NTSTATUS EvtDriverDeviceAdd(WDFDRIVER Driver, PWDFDEVICE_INIT DeviceInit)
{
    UNREFERENCED_PARAMETER(Driver);
    WDF_PNPPOWER_EVENT_CALLBACKS pnp;
    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnp);
    pnp.EvtDevicePrepareHardware = EvtDevicePrepareHardware;
    pnp.EvtDeviceReleaseHardware = EvtDeviceReleaseHardware;
    WdfDeviceInitSetPnpPowerEventCallbacks(DeviceInit, &pnp);

    WDFDEVICE dev = NULL;
    return WdfDeviceCreate(&DeviceInit, WDF_NO_OBJECT_ATTRIBUTES, &dev);
}

NTSTATUS DriverEntry(PDRIVER_OBJECT DriverObject, PUNICODE_STRING RegistryPath)
{
    WDF_DRIVER_CONFIG cfg;
    WDF_DRIVER_CONFIG_INIT(&cfg, EvtDriverDeviceAdd);
    return WdfDriverCreate(DriverObject, RegistryPath, WDF_NO_OBJECT_ATTRIBUTES, &cfg, WDF_NO_HANDLE);
}
