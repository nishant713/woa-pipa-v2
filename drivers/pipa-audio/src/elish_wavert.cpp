/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Xiaomi Mi Pad 5 Pro (elish) Native Windows 11 ARM64 PortCls WaveRT Stereo Speaker Driver */
#define INITGUID
#include <ntddk.h>
#include <ntstrsafe.h>
#include <portcls.h>
#define _NEW_DELETE_OPERATORS_
#include <stdunk.h>
#include "elish_hw.h"

/* ---- Logging & Firmware Loader (shared with elish_adsp.c, elish_cs35l41.c, elish_sound.c) ---- */
static KMUTEX g_log_lock;
static BOOLEAN g_log_ready = FALSE;

extern "C" void elish_log_init(void)
{
    KeInitializeMutex(&g_log_lock, 0);
    UNICODE_STRING path;
    RtlInitUnicodeString(&path, L"\\SystemRoot\\Temp\\pipa-audio.log");
    OBJECT_ATTRIBUTES oa;
    InitializeObjectAttributes(&oa, &path, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    HANDLE fh = NULL;
    IO_STATUS_BLOCK iosb;
    if (NT_SUCCESS(ZwCreateFile(&fh, GENERIC_WRITE | SYNCHRONIZE, &oa, &iosb, NULL,
                                FILE_ATTRIBUTE_NORMAL, FILE_SHARE_READ | FILE_SHARE_WRITE, FILE_OPEN_IF,
                                FILE_SYNCHRONOUS_IO_NONALERT | FILE_WRITE_THROUGH, NULL, 0))) {
        ZwClose(fh);   /* pipa: append across boots (39 moves the file away), so a reset keeps the last boot's log */
        g_log_ready = TRUE;
    }
}

extern "C" void elish_log_close(void) { g_log_ready = FALSE; }

extern "C" void elish_log(const char *fmt, ...)
{
    char buf[256];
    va_list ap;
    va_start(ap, fmt);
    NTSTATUS st = RtlStringCbVPrintfA(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (!NT_SUCCESS(st)) return;
    DbgPrintEx(DPFLTR_IHVDRIVER_ID, DPFLTR_ERROR_LEVEL, "%s", buf);
    if (g_log_ready && KeGetCurrentIrql() == PASSIVE_LEVEL) {
        SIZE_T len = 0;
        while (buf[len] && len < sizeof(buf)) len++;
        KeWaitForSingleObject(&g_log_lock, Executive, KernelMode, FALSE, NULL);
        UNICODE_STRING path;
        RtlInitUnicodeString(&path, L"\\SystemRoot\\Temp\\pipa-audio.log");
        OBJECT_ATTRIBUTES oa;
        InitializeObjectAttributes(&oa, &path, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
        HANDLE fh = NULL;
        IO_STATUS_BLOCK iosb;
        if (NT_SUCCESS(ZwCreateFile(&fh, FILE_APPEND_DATA | SYNCHRONIZE, &oa, &iosb, NULL,
                                    FILE_ATTRIBUTE_NORMAL, FILE_SHARE_READ | FILE_SHARE_WRITE, FILE_OPEN_IF,
                                    FILE_SYNCHRONOUS_IO_NONALERT | FILE_WRITE_THROUGH, NULL, 0))) {
            ZwWriteFile(fh, NULL, NULL, NULL, &iosb, buf, (ULONG)len, NULL, NULL);
            ZwClose(fh);
        }
        KeReleaseMutex(&g_log_lock, FALSE);
    }
}

extern "C" u8 *elish_load_fw(const char *name, u32 *out_size)
{
    if (out_size) *out_size = 0;
    WCHAR wpath[160];
    static const WCHAR prefix[] = L"\\SystemRoot\\System32\\drivers\\pipa-audio\\";
    SIZE_T p = 0;
    while (prefix[p]) { wpath[p] = prefix[p]; p++; }
    SIZE_T i = 0;
    while (name[i] && p + 1 < 160) { wpath[p++] = (WCHAR)(u8)name[i++]; }
    wpath[p] = 0;

    UNICODE_STRING ustr;
    RtlInitUnicodeString(&ustr, wpath);
    OBJECT_ATTRIBUTES oa;
    InitializeObjectAttributes(&oa, &ustr, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    HANDLE fh = NULL;
    IO_STATUS_BLOCK iosb;
    NTSTATUS st = ZwCreateFile(&fh, GENERIC_READ | SYNCHRONIZE, &oa, &iosb, NULL,
                               FILE_ATTRIBUTE_NORMAL, FILE_SHARE_READ, FILE_OPEN,
                               FILE_SYNCHRONOUS_IO_NONALERT, NULL, 0);
    if (!NT_SUCCESS(st)) {
        elish_log("fw: open %s failed 0x%x\n", name, (u32)st);
        return NULL;
    }
    FILE_STANDARD_INFORMATION fsi;
    st = ZwQueryInformationFile(fh, &iosb, &fsi, sizeof(fsi), FileStandardInformation);
    if (!NT_SUCCESS(st) || fsi.EndOfFile.QuadPart <= 0 || fsi.EndOfFile.QuadPart > 16 * 1024 * 1024) {
        ZwClose(fh);
        return NULL;
    }
    u32 sz = (u32)fsi.EndOfFile.QuadPart;
    u8 *buf = (u8 *)ExAllocatePool2(POOL_FLAG_NON_PAGED, sz, ELISH_TAG);
    if (!buf) { ZwClose(fh); return NULL; }
    st = ZwReadFile(fh, NULL, NULL, NULL, &iosb, buf, sz, NULL, NULL);
    ZwClose(fh);
    if (!NT_SUCCESS(st) || iosb.Information != sz) {
        ExFreePoolWithTag(buf, ELISH_TAG);
        return NULL;
    }
    if (out_size) *out_size = sz;
    return buf;
}

extern "C" void elish_free_fw(u8 *buf)
{
    if (buf) ExFreePoolWithTag(buf, ELISH_TAG);
}

/* Placement / kernel new & sized delete (unsized operator delete is provided by stdunk.lib) */
void *__cdecl operator new(SIZE_T size)
{
    return ExAllocatePool2(POOL_FLAG_NON_PAGED, size, ELISH_TAG);
}
void __cdecl operator delete(void *p, SIZE_T) noexcept
{
    if (p) ExFreePoolWithTag(p, ELISH_TAG);
}

/* ---- Shared Volume/Mute State ---- */
static LONG g_master_vol_db = 0;   /* pipa: Windows changes the volume in software and only writes this value back
                                     * once, so it is the permanent hardware level (13 Dec build had 0 as well) */
static BOOL g_master_mute   = FALSE;

/* ---- WaveRT Stream ---- */
class CElishWaveRTStream : public IMiniportWaveRTStream, public CUnknown
{
    u8      *m_buf;
    u32      m_buf_size;
    KSSTATE  m_state;
    BOOLEAN  m_capture;
    BOOLEAN  m_tv;        /* pipa: DisplayPort instead of the speakers */

    void Stop() { if (m_tv) pipa_dp_stop(); else if (m_capture) elish_sound_stop_capture(); else elish_sound_stop_playback(); }

public:
    DECLARE_STD_UNKNOWN();
    CElishWaveRTStream(PUNKNOWN outer, BOOLEAN capture = FALSE, BOOLEAN tv = FALSE) : CUnknown(outer), m_buf(NULL), m_buf_size(0), m_state(KSSTATE_STOP), m_capture(capture), m_tv(tv) {}
    ~CElishWaveRTStream()
    {
        Stop();
        if (m_buf) { ExFreePoolWithTag(m_buf, ELISH_TAG); m_buf = NULL; }
    }

    STDMETHODIMP_(NTSTATUS) AllocateAudioBuffer(
        _In_ ULONG RequestedSize,
        _Out_ PMDL *AudioBufferMdl,
        _Out_ ULONG *ActualSize,
        _Out_ ULONG *OffsetFromFirstPage,
        _Out_ MEMORY_CACHING_TYPE *CacheType) override
    {
        ULONG sz = (RequestedSize + PAGE_SIZE - 1) & ~(PAGE_SIZE - 1);
        if (sz < 16384) sz = 16384;
        if (sz > 65536) sz = 65536;
        u8 *buf = (u8 *)ExAllocatePool2(POOL_FLAG_NON_PAGED, sz, ELISH_TAG);
        if (!buf) return STATUS_INSUFFICIENT_RESOURCES;
        RtlZeroMemory(buf, sz);
        PMDL mdl = IoAllocateMdl(buf, sz, FALSE, FALSE, NULL);
        if (!mdl) { ExFreePoolWithTag(buf, ELISH_TAG); return STATUS_INSUFFICIENT_RESOURCES; }
        MmBuildMdlForNonPagedPool(mdl);
        m_buf = buf;
        m_buf_size = sz;
        *AudioBufferMdl = mdl;
        *ActualSize = sz;
        *OffsetFromFirstPage = 0;
        *CacheType = MmCached;
        return STATUS_SUCCESS;
    }

    STDMETHODIMP_(VOID) FreeAudioBuffer(_In_opt_ PMDL AudioBufferMdl, _In_ ULONG BufferSize) override
    {
        UNREFERENCED_PARAMETER(BufferSize);
        Stop();
        if (AudioBufferMdl) IoFreeMdl(AudioBufferMdl);
        if (m_buf) { ExFreePoolWithTag(m_buf, ELISH_TAG); m_buf = NULL; m_buf_size = 0; }
    }

    STDMETHODIMP_(VOID) GetHWLatency(_Out_ KSRTAUDIO_HWLATENCY *hwLatency) override
    {
        hwLatency->FifoSize = 3840; /* 20 ms */
        hwLatency->ChipsetDelay = 0;
        hwLatency->CodecDelay = 10;
    }

    STDMETHODIMP_(NTSTATUS) GetPositionRegister(_Out_ KSRTAUDIO_HWREGISTER *Register) override
    {
        UNREFERENCED_PARAMETER(Register);
        return STATUS_NOT_SUPPORTED;
    }

    STDMETHODIMP_(NTSTATUS) GetClockRegister(_Out_ KSRTAUDIO_HWREGISTER *Register) override
    {
        UNREFERENCED_PARAMETER(Register);
        return STATUS_NOT_SUPPORTED;
    }

    STDMETHODIMP_(NTSTATUS) SetFormat(_In_ PKSDATAFORMAT DataFormat) override
    {
        UNREFERENCED_PARAMETER(DataFormat);
        return STATUS_SUCCESS;
    }

    STDMETHODIMP_(NTSTATUS) SetState(_In_ KSSTATE State) override
    {
        if (State == KSSTATE_RUN && m_state != KSSTATE_RUN) {
            if (!m_buf || !m_buf_size) return STATUS_INVALID_DEVICE_STATE;
            BOOLEAN ok = m_tv ? pipa_dp_start(m_buf, m_buf_size) : m_capture ? elish_sound_start_capture(m_buf, m_buf_size) : elish_sound_start_playback(m_buf, m_buf_size);
            if (!ok) return STATUS_UNSUCCESSFUL;
        } else if (State != KSSTATE_RUN && m_state == KSSTATE_RUN) {
            Stop();
        }
        m_state = State;
        return STATUS_SUCCESS;
    }

    STDMETHODIMP_(NTSTATUS) GetPosition(_Out_ PKSAUDIO_POSITION Position) override
    {
        if (m_capture) {
            u64 pos = elish_sound_get_capture_position();
            Position->PlayOffset = pos;
            Position->WriteOffset = pos;
        } else {
            u64 pos = m_tv ? pipa_dp_position() : elish_sound_get_position();
            Position->PlayOffset = pos;
            Position->WriteOffset = m_buf_size ? ((pos + 3840) % m_buf_size) : 0;
        }
        return STATUS_SUCCESS;
    }
};

STDMETHODIMP CElishWaveRTStream::NonDelegatingQueryInterface(REFIID riid, PVOID *ppv)
{
    if (IsEqualGUIDAligned(riid, IID_IUnknown) || IsEqualGUIDAligned(riid, IID_IMiniportWaveRTStream)) {
        *ppv = (PVOID)(IMiniportWaveRTStream *)this;
        AddRef();
        return STATUS_SUCCESS;
    }
    *ppv = NULL;
    return STATUS_INVALID_PARAMETER;
}

/* ---- WaveRT Miniport ---- */
static KSDATARANGE_AUDIO g_WavePinDataRanges[] = {
    {
        {
            sizeof(KSDATARANGE_AUDIO), 0, 0, 0,
            STATICGUIDOF(KSDATAFORMAT_TYPE_AUDIO),
            STATICGUIDOF(KSDATAFORMAT_SUBTYPE_PCM),
            STATICGUIDOF(KSDATAFORMAT_SPECIFIER_WAVEFORMATEX)
        },
        2, 16, 16, 48000, 48000
    }
};
static PKSDATARANGE g_WavePinDataRangePtrs[] = { (PKSDATARANGE)&g_WavePinDataRanges[0] };

static KSDATARANGE g_BridgeDataRanges[] = {
    {
        sizeof(KSDATARANGE), 0, 0, 0,
        STATICGUIDOF(KSDATAFORMAT_TYPE_AUDIO),
        STATICGUIDOF(KSDATAFORMAT_SUBTYPE_ANALOG),
        STATICGUIDOF(KSDATAFORMAT_SPECIFIER_NONE)
    }
};
static PKSDATARANGE g_BridgeDataRangePtrs[] = { &g_BridgeDataRanges[0] };

static PCPIN_DESCRIPTOR g_WavePins[] = {
    /* Pin 0: Render stream sink */
    {
        1, 1, 0, NULL,
        { 0, NULL, 0, NULL, 1, g_WavePinDataRangePtrs, KSPIN_DATAFLOW_IN, KSPIN_COMMUNICATION_SINK, &KSCATEGORY_AUDIO, NULL, 0 }
    },
    /* Pin 1: Bridge to topology */
    {
        0, 0, 0, NULL,
        { 0, NULL, 0, NULL, 1, g_BridgeDataRangePtrs, KSPIN_DATAFLOW_OUT, KSPIN_COMMUNICATION_NONE, &KSCATEGORY_AUDIO, NULL, 0 }
    }
};

static PCNODE_DESCRIPTOR g_WaveNodes[] = {
    { 0, NULL, &KSNODETYPE_DAC, NULL }
};

static PCCONNECTION_DESCRIPTOR g_WaveConns[] = {
    { PCFILTER_NODE, 0, 0, 1 },
    { 0, 0, PCFILTER_NODE, 1 }
};

static PCFILTER_DESCRIPTOR g_WaveFilterDesc = {
    0, NULL,
    sizeof(PCPIN_DESCRIPTOR), 2, g_WavePins,
    sizeof(PCNODE_DESCRIPTOR), 1, g_WaveNodes,
    2, g_WaveConns, 0, NULL
};

class CElishWaveRT : public IMiniportWaveRT, public CUnknown
{
    BOOLEAN m_tv;
public:
    DECLARE_STD_UNKNOWN();
    CElishWaveRT(PUNKNOWN outer, BOOLEAN tv = FALSE) : CUnknown(outer), m_tv(tv) {}
    ~CElishWaveRT() {}

    STDMETHODIMP_(NTSTATUS) GetDescription(_Out_ PPCFILTER_DESCRIPTOR *Description) override
    {
        *Description = &g_WaveFilterDesc;
        return STATUS_SUCCESS;
    }

    STDMETHODIMP_(NTSTATUS) DataRangeIntersection(
        _In_ ULONG PinId, _In_ PKSDATARANGE ClientDataRange, _In_ PKSDATARANGE MyDataRange,
        _In_ ULONG OutputBufferLength, _Out_writes_bytes_to_opt_(OutputBufferLength, *ResultantFormatLength) PVOID ResultantFormat,
        _Out_ PULONG ResultantFormatLength) override
    {
        UNREFERENCED_PARAMETER(PinId);
        UNREFERENCED_PARAMETER(ClientDataRange);
        UNREFERENCED_PARAMETER(MyDataRange);
        *ResultantFormatLength = sizeof(KSDATAFORMAT_WAVEFORMATEX);
        if (OutputBufferLength == 0) return STATUS_BUFFER_OVERFLOW;
        if (OutputBufferLength < sizeof(KSDATAFORMAT_WAVEFORMATEX)) return STATUS_BUFFER_TOO_SMALL;
        PKSDATAFORMAT_WAVEFORMATEX fmt = (PKSDATAFORMAT_WAVEFORMATEX)ResultantFormat;
        RtlZeroMemory(fmt, sizeof(*fmt));
        fmt->DataFormat.FormatSize = sizeof(KSDATAFORMAT_WAVEFORMATEX);
        fmt->DataFormat.MajorFormat = KSDATAFORMAT_TYPE_AUDIO;
        fmt->DataFormat.SubFormat = KSDATAFORMAT_SUBTYPE_PCM;
        fmt->DataFormat.Specifier = KSDATAFORMAT_SPECIFIER_WAVEFORMATEX;
        fmt->WaveFormatEx.wFormatTag = WAVE_FORMAT_PCM;
        fmt->WaveFormatEx.nChannels = 2;
        fmt->WaveFormatEx.nSamplesPerSec = 48000;
        fmt->WaveFormatEx.wBitsPerSample = 16;
        fmt->WaveFormatEx.nBlockAlign = 4;
        fmt->WaveFormatEx.nAvgBytesPerSec = 48000 * 4;
        return STATUS_SUCCESS;
    }

    STDMETHODIMP_(NTSTATUS) Init(_In_ PUNKNOWN UnknownAdapter, _In_ PRESOURCELIST ResourceList, _In_ PPORTWAVERT Port) override
    {
        UNREFERENCED_PARAMETER(UnknownAdapter);
        UNREFERENCED_PARAMETER(ResourceList);
        UNREFERENCED_PARAMETER(Port);
        return STATUS_SUCCESS;
    }

    STDMETHODIMP_(NTSTATUS) NewStream(
        _Out_ PMINIPORTWAVERTSTREAM *Stream, _In_ PPORTWAVERTSTREAM PortStream,
        _In_ ULONG Pin, _In_ BOOLEAN Capture, _In_ PKSDATAFORMAT DataFormat) override
    {
        UNREFERENCED_PARAMETER(PortStream);
        UNREFERENCED_PARAMETER(Pin);
        UNREFERENCED_PARAMETER(DataFormat);
        if (Capture) return STATUS_NOT_SUPPORTED;
        CElishWaveRTStream *s = new CElishWaveRTStream(NULL, FALSE, m_tv);
        if (!s) return STATUS_INSUFFICIENT_RESOURCES;
        s->AddRef();
        *Stream = (PMINIPORTWAVERTSTREAM)s;
        return STATUS_SUCCESS;
    }

    STDMETHODIMP_(NTSTATUS) GetDeviceDescription(_Out_ PDEVICE_DESCRIPTION DeviceDescription) override
    {
        RtlZeroMemory(DeviceDescription, sizeof(*DeviceDescription));
        DeviceDescription->Version = DEVICE_DESCRIPTION_VERSION;
        DeviceDescription->Master = FALSE;
        DeviceDescription->ScatterGather = FALSE;
        DeviceDescription->Dma32BitAddresses = TRUE;
        DeviceDescription->InterfaceType = Internal;
        DeviceDescription->MaximumLength = 65536;
        return STATUS_SUCCESS;
    }
};

STDMETHODIMP CElishWaveRT::NonDelegatingQueryInterface(REFIID riid, PVOID *ppv)
{
    if (IsEqualGUIDAligned(riid, IID_IUnknown) || IsEqualGUIDAligned(riid, IID_IMiniport) ||
        IsEqualGUIDAligned(riid, IID_IMiniportWaveRT)) {
        *ppv = (PVOID)(IMiniportWaveRT *)this;
        AddRef();
        return STATUS_SUCCESS;
    }
    *ppv = NULL;
    return STATUS_INVALID_PARAMETER;
}

/* ---- Topology Miniport (Volume + Mute + Internal Speaker Jack) ---- */
static NTSTATUS PropVolumeHandler(_In_ PPCPROPERTY_REQUEST req)
{
    if (req->Verb & KSPROPERTY_TYPE_BASICSUPPORT) {
        if (req->ValueSize < sizeof(KSPROPERTY_DESCRIPTION) + sizeof(KSPROPERTY_MEMBERSHEADER) + sizeof(KSPROPERTY_STEPPING_LONG)) {
            req->ValueSize = sizeof(KSPROPERTY_DESCRIPTION) + sizeof(KSPROPERTY_MEMBERSHEADER) + sizeof(KSPROPERTY_STEPPING_LONG);
            return STATUS_BUFFER_OVERFLOW;
        }
        PKSPROPERTY_DESCRIPTION desc = (PKSPROPERTY_DESCRIPTION)req->Value;
        desc->AccessFlags = KSPROPERTY_TYPE_GET | KSPROPERTY_TYPE_SET | KSPROPERTY_TYPE_BASICSUPPORT;
        desc->DescriptionSize = sizeof(KSPROPERTY_DESCRIPTION) + sizeof(KSPROPERTY_MEMBERSHEADER) + sizeof(KSPROPERTY_STEPPING_LONG);
        desc->PropTypeSet.Set = KSPROPTYPESETID_General;
        desc->PropTypeSet.Id = VT_I4;
        desc->PropTypeSet.Flags = 0;
        desc->MembersListCount = 1;
        desc->Reserved = 0;
        PKSPROPERTY_MEMBERSHEADER hdr = (PKSPROPERTY_MEMBERSHEADER)(desc + 1);
        hdr->MembersFlags = KSPROPERTY_MEMBER_STEPPEDRANGES;
        hdr->MembersSize = sizeof(KSPROPERTY_STEPPING_LONG);
        hdr->MembersCount = 1;
        hdr->Flags = 0;
        PKSPROPERTY_STEPPING_LONG rng = (PKSPROPERTY_STEPPING_LONG)(hdr + 1);
        rng->SteppingDelta = 65536 / 2; /* 0.5 dB */
        rng->Reserved = 0;
        rng->Bounds.SignedMinimum = -96 * 65536;
        rng->Bounds.SignedMaximum = 0;
        req->ValueSize = desc->DescriptionSize;
        return STATUS_SUCCESS;
    }
    if (req->ValueSize < sizeof(LONG)) { req->ValueSize = sizeof(LONG); return STATUS_BUFFER_TOO_SMALL; }
    if (req->Verb & KSPROPERTY_TYPE_GET) {
        *(PLONG)req->Value = g_master_vol_db;
        req->ValueSize = sizeof(LONG);
        return STATUS_SUCCESS;
    }
    if (req->Verb & KSPROPERTY_TYPE_SET) {
        g_master_vol_db = *(PLONG)req->Value;
        elish_sound_set_volume(g_master_vol_db, g_master_mute ? TRUE : FALSE);
        return STATUS_SUCCESS;
    }
    return STATUS_INVALID_DEVICE_REQUEST;
}

static NTSTATUS PropMuteHandler(_In_ PPCPROPERTY_REQUEST req)
{
    if (req->Verb & KSPROPERTY_TYPE_BASICSUPPORT) {
        if (req->ValueSize < sizeof(ULONG)) { req->ValueSize = sizeof(ULONG); return STATUS_BUFFER_OVERFLOW; }
        *(PULONG)req->Value = KSPROPERTY_TYPE_GET | KSPROPERTY_TYPE_SET | KSPROPERTY_TYPE_BASICSUPPORT;
        req->ValueSize = sizeof(ULONG);
        return STATUS_SUCCESS;
    }
    if (req->ValueSize < sizeof(BOOL)) { req->ValueSize = sizeof(BOOL); return STATUS_BUFFER_TOO_SMALL; }
    if (req->Verb & KSPROPERTY_TYPE_GET) {
        *(PBOOL)req->Value = g_master_mute;
        req->ValueSize = sizeof(BOOL);
        return STATUS_SUCCESS;
    }
    if (req->Verb & KSPROPERTY_TYPE_SET) {
        g_master_mute = *(PBOOL)req->Value;
        elish_sound_set_volume(g_master_vol_db, g_master_mute ? TRUE : FALSE);
        return STATUS_SUCCESS;
    }
    return STATUS_INVALID_DEVICE_REQUEST;
}

static NTSTATUS PropCpuResHandler(_In_ PPCPROPERTY_REQUEST req)
{
    if (req->Verb & KSPROPERTY_TYPE_GET) {
        if (req->ValueSize < sizeof(ULONG)) { req->ValueSize = sizeof(ULONG); return STATUS_BUFFER_TOO_SMALL; }
        *(PULONG)req->Value = KSAUDIO_CPU_RESOURCES_NOT_HOST_CPU;
        req->ValueSize = sizeof(ULONG);
        return STATUS_SUCCESS;
    }
    return STATUS_INVALID_DEVICE_REQUEST;
}

static NTSTATUS PropJackHandler(_In_ PPCPROPERTY_REQUEST req)
{
    if (!(req->Verb & KSPROPERTY_TYPE_GET)) return STATUS_INVALID_DEVICE_REQUEST;
    ULONG needed = sizeof(KSMULTIPLE_ITEM) + sizeof(KSJACK_DESCRIPTION);
    if (req->ValueSize == 0) { req->ValueSize = needed; return STATUS_BUFFER_OVERFLOW; }
    if (req->ValueSize < needed) { req->ValueSize = needed; return STATUS_BUFFER_TOO_SMALL; }
    PKSMULTIPLE_ITEM mi = (PKSMULTIPLE_ITEM)req->Value;
    mi->Size = needed;
    mi->Count = 1;
    PKSJACK_DESCRIPTION jd = (PKSJACK_DESCRIPTION)(mi + 1);
    RtlZeroMemory(jd, sizeof(*jd));
    jd->ChannelMapping = SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT;
    jd->Color = 0;
    jd->ConnectionType = eConnTypeAtapiInternal;
    jd->GeoLocation = eGeoLocInsideMobileLid;
    jd->GenLocation = eGenLocPrimaryBox;
    jd->PortConnection = ePortConnIntegratedDevice;
    jd->IsConnected = TRUE;
    req->ValueSize = needed;
    return STATUS_SUCCESS;
}

static PCPROPERTY_ITEM g_VolProps[] = {
    { &KSPROPSETID_Audio, KSPROPERTY_AUDIO_VOLUMELEVEL, KSPROPERTY_TYPE_GET | KSPROPERTY_TYPE_SET | KSPROPERTY_TYPE_BASICSUPPORT, PropVolumeHandler },
    { &KSPROPSETID_Audio, KSPROPERTY_AUDIO_CPU_RESOURCES, KSPROPERTY_TYPE_GET, PropCpuResHandler }
};
static PCAUTOMATION_TABLE g_VolAuto = { sizeof(PCPROPERTY_ITEM), 2, g_VolProps, 0, 0, NULL, 0, 0, NULL };

static PCPROPERTY_ITEM g_MuteProps[] = {
    { &KSPROPSETID_Audio, KSPROPERTY_AUDIO_MUTE, KSPROPERTY_TYPE_GET | KSPROPERTY_TYPE_SET | KSPROPERTY_TYPE_BASICSUPPORT, PropMuteHandler },
    { &KSPROPSETID_Audio, KSPROPERTY_AUDIO_CPU_RESOURCES, KSPROPERTY_TYPE_GET, PropCpuResHandler }
};
static PCAUTOMATION_TABLE g_MuteAuto = { sizeof(PCPROPERTY_ITEM), 2, g_MuteProps, 0, 0, NULL, 0, 0, NULL };

static PCPROPERTY_ITEM g_TopoFilterProps[] = {
    { &KSPROPSETID_Jack, KSPROPERTY_JACK_DESCRIPTION, KSPROPERTY_TYPE_GET, PropJackHandler }
};
static PCAUTOMATION_TABLE g_TopoFilterAuto = { sizeof(PCPROPERTY_ITEM), 1, g_TopoFilterProps, 0, 0, NULL, 0, 0, NULL };

static PCPIN_DESCRIPTOR g_TopoPins[] = {
    { 0, 0, 0, NULL, { 0, NULL, 0, NULL, 1, g_BridgeDataRangePtrs, KSPIN_DATAFLOW_IN,  KSPIN_COMMUNICATION_NONE, &KSCATEGORY_AUDIO, NULL, 0 } },
    { 0, 0, 0, NULL, { 0, NULL, 0, NULL, 1, g_BridgeDataRangePtrs, KSPIN_DATAFLOW_OUT, KSPIN_COMMUNICATION_NONE, &KSNODETYPE_SPEAKER, NULL, 0 } }
};

static PCNODE_DESCRIPTOR g_TopoNodes[] = {
    { 0, &g_VolAuto,  &KSNODETYPE_VOLUME, NULL },
    { 0, &g_MuteAuto, &KSNODETYPE_MUTE,   NULL }
};

static PCCONNECTION_DESCRIPTOR g_TopoConns[] = {
    { PCFILTER_NODE, 0, 0, 1 },
    { 0, 0, 1, 1 },
    { 1, 0, PCFILTER_NODE, 1 }
};

static PCFILTER_DESCRIPTOR g_TopoFilterDesc = {
    0, &g_TopoFilterAuto,
    sizeof(PCPIN_DESCRIPTOR), 2, g_TopoPins,
    sizeof(PCNODE_DESCRIPTOR), 2, g_TopoNodes,
    3, g_TopoConns, 0, NULL
};

class CElishTopology : public IMiniportTopology, public CUnknown
{
public:
    DECLARE_STD_UNKNOWN();
    CElishTopology(PUNKNOWN outer) : CUnknown(outer) {}
    ~CElishTopology() {}

    STDMETHODIMP_(NTSTATUS) GetDescription(_Out_ PPCFILTER_DESCRIPTOR *Description) override
    {
        *Description = &g_TopoFilterDesc;
        return STATUS_SUCCESS;
    }

    STDMETHODIMP_(NTSTATUS) DataRangeIntersection(
        _In_ ULONG, _In_ PKSDATARANGE, _In_ PKSDATARANGE, _In_ ULONG,
        _Out_writes_bytes_to_opt_(OutputBufferLength, *ResultantFormatLength) PVOID, _Out_ PULONG) override
    {
        return STATUS_NOT_IMPLEMENTED;
    }

    STDMETHODIMP_(NTSTATUS) Init(_In_ PUNKNOWN, _In_ PRESOURCELIST, _In_ PPORTTOPOLOGY) override
    {
        return STATUS_SUCCESS;
    }
};

STDMETHODIMP CElishTopology::NonDelegatingQueryInterface(REFIID riid, PVOID *ppv)
{
    if (IsEqualGUIDAligned(riid, IID_IUnknown) || IsEqualGUIDAligned(riid, IID_IMiniport) ||
        IsEqualGUIDAligned(riid, IID_IMiniportTopology)) {
        *ppv = (PVOID)(IMiniportTopology *)this;
        AddRef();
        return STATUS_SUCCESS;
    }
    *ppv = NULL;
    return STATUS_INVALID_PARAMETER;
}

/* ---- Capture WaveRT & Topology Miniports (Built-in Microphone) ---- */
static PCPIN_DESCRIPTOR g_CapWavePins[] = {
    { 0, 0, 0, NULL, { 0, NULL, 0, NULL, 1, g_BridgeDataRangePtrs, KSPIN_DATAFLOW_IN,  KSPIN_COMMUNICATION_NONE, &KSCATEGORY_AUDIO, NULL, 0 } },
    { 1, 1, 0, NULL, { 0, NULL, 0, NULL, 1, g_WavePinDataRangePtrs, KSPIN_DATAFLOW_OUT, KSPIN_COMMUNICATION_SINK, &KSCATEGORY_AUDIO, NULL, 0 } }
};
static PCNODE_DESCRIPTOR g_CapWaveNodes[] = {
    { 0, NULL, &KSNODETYPE_ADC, NULL }
};
static PCCONNECTION_DESCRIPTOR g_CapWaveConns[] = {
    { PCFILTER_NODE, 0, 0, 1 },
    { 0, 0, PCFILTER_NODE, 1 }
};
static PCFILTER_DESCRIPTOR g_CapWaveFilterDesc = {
    0, NULL,
    sizeof(PCPIN_DESCRIPTOR), 2, g_CapWavePins,
    sizeof(PCNODE_DESCRIPTOR), 1, g_CapWaveNodes,
    2, g_CapWaveConns, 0, NULL
};

class CElishCapWaveRT : public IMiniportWaveRT, public CUnknown
{
public:
    DECLARE_STD_UNKNOWN();
    CElishCapWaveRT(PUNKNOWN outer) : CUnknown(outer) {}
    ~CElishCapWaveRT() {}

    STDMETHODIMP_(NTSTATUS) GetDescription(_Out_ PPCFILTER_DESCRIPTOR *Description) override
    {
        *Description = &g_CapWaveFilterDesc;
        return STATUS_SUCCESS;
    }
    STDMETHODIMP_(NTSTATUS) DataRangeIntersection(
        _In_ ULONG PinId, _In_ PKSDATARANGE ClientDataRange, _In_ PKSDATARANGE MyDataRange,
        _In_ ULONG OutputBufferLength, _Out_writes_bytes_to_opt_(OutputBufferLength, *ResultantFormatLength) PVOID ResultantFormat,
        _Out_ PULONG ResultantFormatLength) override
    {
        UNREFERENCED_PARAMETER(PinId); UNREFERENCED_PARAMETER(ClientDataRange); UNREFERENCED_PARAMETER(MyDataRange);
        *ResultantFormatLength = sizeof(KSDATAFORMAT_WAVEFORMATEX);
        if (OutputBufferLength == 0) return STATUS_BUFFER_OVERFLOW;
        if (OutputBufferLength < sizeof(KSDATAFORMAT_WAVEFORMATEX)) return STATUS_BUFFER_TOO_SMALL;
        PKSDATAFORMAT_WAVEFORMATEX fmt = (PKSDATAFORMAT_WAVEFORMATEX)ResultantFormat;
        RtlZeroMemory(fmt, sizeof(*fmt));
        fmt->DataFormat.FormatSize = sizeof(KSDATAFORMAT_WAVEFORMATEX);
        fmt->DataFormat.MajorFormat = KSDATAFORMAT_TYPE_AUDIO;
        fmt->DataFormat.SubFormat = KSDATAFORMAT_SUBTYPE_PCM;
        fmt->DataFormat.Specifier = KSDATAFORMAT_SPECIFIER_WAVEFORMATEX;
        fmt->WaveFormatEx.wFormatTag = WAVE_FORMAT_PCM;
        fmt->WaveFormatEx.nChannels = 2;
        fmt->WaveFormatEx.nSamplesPerSec = 48000;
        fmt->WaveFormatEx.wBitsPerSample = 16;
        fmt->WaveFormatEx.nBlockAlign = 4;
        fmt->WaveFormatEx.nAvgBytesPerSec = 48000 * 4;
        return STATUS_SUCCESS;
    }
    STDMETHODIMP_(NTSTATUS) Init(_In_ PUNKNOWN, _In_ PRESOURCELIST, _In_ PPORTWAVERT) override { return STATUS_SUCCESS; }
    STDMETHODIMP_(NTSTATUS) NewStream(
        _Out_ PMINIPORTWAVERTSTREAM *Stream, _In_ PPORTWAVERTSTREAM PortStream,
        _In_ ULONG Pin, _In_ BOOLEAN Capture, _In_ PKSDATAFORMAT DataFormat) override
    {
        UNREFERENCED_PARAMETER(PortStream); UNREFERENCED_PARAMETER(Pin); UNREFERENCED_PARAMETER(DataFormat);
        if (!Capture) return STATUS_NOT_SUPPORTED;
        CElishWaveRTStream *s = new CElishWaveRTStream(NULL, TRUE);
        if (!s) return STATUS_INSUFFICIENT_RESOURCES;
        s->AddRef();
        *Stream = (PMINIPORTWAVERTSTREAM)s;
        return STATUS_SUCCESS;
    }
    STDMETHODIMP_(NTSTATUS) GetDeviceDescription(_Out_ PDEVICE_DESCRIPTION DeviceDescription) override
    {
        RtlZeroMemory(DeviceDescription, sizeof(*DeviceDescription));
        DeviceDescription->Version = DEVICE_DESCRIPTION_VERSION;
        DeviceDescription->Dma32BitAddresses = TRUE;
        DeviceDescription->InterfaceType = Internal;
        DeviceDescription->MaximumLength = 65536;
        return STATUS_SUCCESS;
    }
};

STDMETHODIMP CElishCapWaveRT::NonDelegatingQueryInterface(REFIID riid, PVOID *ppv)
{
    if (IsEqualGUIDAligned(riid, IID_IUnknown) || IsEqualGUIDAligned(riid, IID_IMiniport) ||
        IsEqualGUIDAligned(riid, IID_IMiniportWaveRT)) {
        *ppv = (PVOID)(IMiniportWaveRT *)this;
        AddRef();
        return STATUS_SUCCESS;
    }
    *ppv = NULL;
    return STATUS_INVALID_PARAMETER;
}

static NTSTATUS PropCapJackHandler(_In_ PPCPROPERTY_REQUEST req)
{
    if (!(req->Verb & KSPROPERTY_TYPE_GET)) return STATUS_INVALID_DEVICE_REQUEST;
    ULONG needed = sizeof(KSMULTIPLE_ITEM) + sizeof(KSJACK_DESCRIPTION);
    if (req->ValueSize == 0) { req->ValueSize = needed; return STATUS_BUFFER_OVERFLOW; }
    if (req->ValueSize < needed) { req->ValueSize = needed; return STATUS_BUFFER_TOO_SMALL; }
    PKSMULTIPLE_ITEM mi = (PKSMULTIPLE_ITEM)req->Value;
    mi->Size = needed;
    mi->Count = 1;
    PKSJACK_DESCRIPTION jd = (PKSJACK_DESCRIPTION)(mi + 1);
    RtlZeroMemory(jd, sizeof(*jd));
    jd->ChannelMapping = SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT;
    jd->Color = 0;
    jd->ConnectionType = eConnTypeAtapiInternal;
    jd->GeoLocation = eGeoLocFront;
    jd->GenLocation = eGenLocPrimaryBox;
    jd->PortConnection = ePortConnIntegratedDevice;
    jd->IsConnected = TRUE;
    req->ValueSize = needed;
    return STATUS_SUCCESS;
}
static PCPROPERTY_ITEM g_CapTopoProps[] = {
    { &KSPROPSETID_Jack, KSPROPERTY_JACK_DESCRIPTION, KSPROPERTY_TYPE_GET, PropCapJackHandler }
};
static PCAUTOMATION_TABLE g_CapTopoAuto = { sizeof(PCPROPERTY_ITEM), 1, g_CapTopoProps, 0, 0, NULL, 0, 0, NULL };
static PCPIN_DESCRIPTOR g_CapTopoPins[] = {
    { 0, 0, 0, NULL, { 0, NULL, 0, NULL, 1, g_BridgeDataRangePtrs, KSPIN_DATAFLOW_IN,  KSPIN_COMMUNICATION_NONE, &KSNODETYPE_MICROPHONE, NULL, 0 } },
    { 0, 0, 0, NULL, { 0, NULL, 0, NULL, 1, g_BridgeDataRangePtrs, KSPIN_DATAFLOW_OUT, KSPIN_COMMUNICATION_NONE, &KSCATEGORY_AUDIO, NULL, 0 } }
};
static PCCONNECTION_DESCRIPTOR g_CapTopoConns[] = {
    { PCFILTER_NODE, 0, PCFILTER_NODE, 1 }
};
static PCFILTER_DESCRIPTOR g_CapTopoFilterDesc = {
    0, &g_CapTopoAuto,
    sizeof(PCPIN_DESCRIPTOR), 2, g_CapTopoPins,
    sizeof(PCNODE_DESCRIPTOR), 0, NULL,
    1, g_CapTopoConns, 0, NULL
};

class CElishCapTopology : public IMiniportTopology, public CUnknown
{
public:
    DECLARE_STD_UNKNOWN();
    CElishCapTopology(PUNKNOWN outer) : CUnknown(outer) {}
    ~CElishCapTopology() {}
    STDMETHODIMP_(NTSTATUS) GetDescription(_Out_ PPCFILTER_DESCRIPTOR *Description) override { *Description = &g_CapTopoFilterDesc; return STATUS_SUCCESS; }
    STDMETHODIMP_(NTSTATUS) DataRangeIntersection(_In_ ULONG, _In_ PKSDATARANGE, _In_ PKSDATARANGE, _In_ ULONG, _Out_writes_bytes_to_opt_(OutputBufferLength, *ResultantFormatLength) PVOID, _Out_ PULONG) override { return STATUS_NOT_IMPLEMENTED; }
    STDMETHODIMP_(NTSTATUS) Init(_In_ PUNKNOWN, _In_ PRESOURCELIST, _In_ PPORTTOPOLOGY) override { return STATUS_SUCCESS; }
};

STDMETHODIMP CElishCapTopology::NonDelegatingQueryInterface(REFIID riid, PVOID *ppv)
{
    if (IsEqualGUIDAligned(riid, IID_IUnknown) || IsEqualGUIDAligned(riid, IID_IMiniport) ||
        IsEqualGUIDAligned(riid, IID_IMiniportTopology)) {
        *ppv = (PVOID)(IMiniportTopology *)this;
        AddRef();
        return STATUS_SUCCESS;
    }
    *ppv = NULL;
    return STATUS_INVALID_PARAMETER;
}

/* ---- pipa: TV output (DisplayPort over USB-C) ---- */
static PPORTEVENTS g_tv_events;    /* set while the TV topology filter exists */
#define TV_JACK_PIN 1u

static ULONG JackPin(_In_ PPCPROPERTY_REQUEST req)
{
    /* the pin id follows the KSPROPERTY header; PortCls hands over what comes after it */
    return req->InstanceSize >= sizeof(ULONG) ? *(PULONG)req->Instance : TV_JACK_PIN;
}

static NTSTATUS PropTvJackHandler(_In_ PPCPROPERTY_REQUEST req)
{
    if (!(req->Verb & KSPROPERTY_TYPE_GET)) return STATUS_INVALID_DEVICE_REQUEST;
    if (JackPin(req) != TV_JACK_PIN) return STATUS_INVALID_PARAMETER;
    BOOLEAN two = req->PropertyItem->Id == KSPROPERTY_JACK_DESCRIPTION2;
    ULONG needed = sizeof(KSMULTIPLE_ITEM) + (two ? sizeof(KSJACK_DESCRIPTION2) : sizeof(KSJACK_DESCRIPTION));
    if (req->ValueSize == 0) { req->ValueSize = needed; return STATUS_BUFFER_OVERFLOW; }
    if (req->ValueSize < needed) { req->ValueSize = needed; return STATUS_BUFFER_TOO_SMALL; }
    PKSMULTIPLE_ITEM mi = (PKSMULTIPLE_ITEM)req->Value;
    mi->Size = needed; mi->Count = 1;
    if (two) {
        PKSJACK_DESCRIPTION2 j = (PKSJACK_DESCRIPTION2)(mi + 1);
        j->DeviceStateInfo = 0; j->JackCapabilities = JACKDESC2_PRESENCE_DETECT_CAPABILITY;
    } else {
        PKSJACK_DESCRIPTION j = (PKSJACK_DESCRIPTION)(mi + 1);
        RtlZeroMemory(j, sizeof(*j));
        j->ChannelMapping = SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT;
        j->ConnectionType = eConnTypeOtherDigital;
        j->GeoLocation = eGeoLocHDMI; j->GenLocation = eGenLocPrimaryBox; j->PortConnection = ePortConnJack;
        j->IsConnected = pipa_dp_connected();
    }
    req->ValueSize = needed;
    return STATUS_SUCCESS;
}

static NTSTATUS EventTvJack(_In_ PPCEVENT_REQUEST req)
{
    if (req->Verb == PCEVENT_VERB_SUPPORT) return STATUS_SUCCESS;
    if (req->Verb == PCEVENT_VERB_ADD) {
        if (!g_tv_events || !req->EventEntry) return STATUS_UNSUCCESSFUL;
        g_tv_events->AddEventToEventList(req->EventEntry);
    }
    return STATUS_SUCCESS;      /* removal is done by the port driver */
}

extern "C" void pipa_dp_jack_changed(void)
{
    static GUID set = { STATIC_KSEVENTSETID_PinCapsChange };
    elish_log("tv: sound output is now %s\n", pipa_dp_connected() ? "there" : "away");
    if (g_tv_events) g_tv_events->GenerateEventList(&set, KSEVENT_PINCAPS_JACKINFOCHANGE, TRUE, TV_JACK_PIN, FALSE, 0);
}

static PCPROPERTY_ITEM g_TvTopoProps[] = {
    { &KSPROPSETID_Jack, KSPROPERTY_JACK_DESCRIPTION,  KSPROPERTY_TYPE_GET, PropTvJackHandler },
    { &KSPROPSETID_Jack, KSPROPERTY_JACK_DESCRIPTION2, KSPROPERTY_TYPE_GET, PropTvJackHandler }
};
static PCEVENT_ITEM g_TvTopoEvents[] = {
    { &KSEVENTSETID_PinCapsChange, KSEVENT_PINCAPS_JACKINFOCHANGE, KSEVENT_TYPE_ENABLE | KSEVENT_TYPE_BASICSUPPORT, EventTvJack }
};
static PCAUTOMATION_TABLE g_TvTopoAuto = { sizeof(PCPROPERTY_ITEM), 2, g_TvTopoProps, 0, 0, NULL, sizeof(PCEVENT_ITEM), 1, g_TvTopoEvents };
static PCPIN_DESCRIPTOR g_TvTopoPins[] = {
    { 0, 0, 0, NULL, { 0, NULL, 0, NULL, 1, g_BridgeDataRangePtrs, KSPIN_DATAFLOW_IN,  KSPIN_COMMUNICATION_NONE, &KSCATEGORY_AUDIO, NULL, 0 } },
    { 0, 0, 0, NULL, { 0, NULL, 0, NULL, 1, g_BridgeDataRangePtrs, KSPIN_DATAFLOW_OUT, KSPIN_COMMUNICATION_NONE, &KSNODETYPE_HDMI_INTERFACE, NULL, 0 } }
};
static PCCONNECTION_DESCRIPTOR g_TvTopoConns[] = { { PCFILTER_NODE, 0, PCFILTER_NODE, 1 } };
static PCFILTER_DESCRIPTOR g_TvTopoFilterDesc = { 0, &g_TvTopoAuto, sizeof(PCPIN_DESCRIPTOR), 2, g_TvTopoPins, sizeof(PCNODE_DESCRIPTOR), 0, NULL, 1, g_TvTopoConns, 0, NULL };

class CPipaTvTopology : public IMiniportTopology, public CUnknown
{
public:
    DECLARE_STD_UNKNOWN();
    CPipaTvTopology(PUNKNOWN outer) : CUnknown(outer) {}
    ~CPipaTvTopology() { g_tv_events = NULL; }
    STDMETHODIMP_(NTSTATUS) GetDescription(_Out_ PPCFILTER_DESCRIPTOR *Description) override { *Description = &g_TvTopoFilterDesc; return STATUS_SUCCESS; }
    STDMETHODIMP_(NTSTATUS) DataRangeIntersection(_In_ ULONG, _In_ PKSDATARANGE, _In_ PKSDATARANGE, _In_ ULONG, _Out_writes_bytes_to_opt_(OutputBufferLength, *ResultantFormatLength) PVOID, _Out_ PULONG) override { return STATUS_NOT_IMPLEMENTED; }
    STDMETHODIMP_(NTSTATUS) Init(_In_ PUNKNOWN, _In_ PRESOURCELIST, _In_ PPORTTOPOLOGY Port) override
    {
        PPORTEVENTS e = NULL;
        if (NT_SUCCESS(Port->QueryInterface(IID_IPortEvents, (PVOID *)&e))) { e->Release(); g_tv_events = e; }   /* the port owns us: a reference would keep both alive for ever */
        return STATUS_SUCCESS;
    }
};

STDMETHODIMP CPipaTvTopology::NonDelegatingQueryInterface(REFIID riid, PVOID *ppv)
{
    if (IsEqualGUIDAligned(riid, IID_IUnknown) || IsEqualGUIDAligned(riid, IID_IMiniport) || IsEqualGUIDAligned(riid, IID_IMiniportTopology)) {
        *ppv = (PVOID)(IMiniportTopology *)this;
        AddRef();
        return STATUS_SUCCESS;
    }
    *ppv = NULL;
    return STATUS_INVALID_PARAMETER;
}

/* off unless System32\drivers\pipa-audio\flag_tv exists and is not empty; a failure leaves speakers and microphone alone */
static void StartTv(_In_ PDEVICE_OBJECT DeviceObject, _In_ PRESOURCELIST ResourceList)
{
    if (!elish_flag("flag_tv")) return;
    PPORT wp = NULL, tp = NULL; NTSTATUS st = PcNewPort(&wp, CLSID_PortWaveRT);
    if (NT_SUCCESS(st)) st = PcNewPort(&tp, CLSID_PortTopology);
    if (NT_SUCCESS(st)) {
        CElishWaveRT *w = new CElishWaveRT(NULL, TRUE); CPipaTvTopology *t = new CPipaTvTopology(NULL);
        if (w) w->AddRef();
        if (t) t->AddRef();
        st = w && t ? wp->Init(DeviceObject, NULL, (PMINIPORT)(IMiniportWaveRT *)w, NULL, ResourceList) : STATUS_INSUFFICIENT_RESOURCES;
        if (NT_SUCCESS(st)) st = tp->Init(DeviceObject, NULL, (PMINIPORT)(IMiniportTopology *)t, NULL, ResourceList);
        if (NT_SUCCESS(st)) pipa_dp_init();
        if (NT_SUCCESS(st)) st = PcRegisterSubdevice(DeviceObject, (PWSTR)L"WaveTv", wp);
        if (NT_SUCCESS(st)) st = PcRegisterSubdevice(DeviceObject, (PWSTR)L"TopologyTv", tp);
        if (NT_SUCCESS(st)) st = PcRegisterPhysicalConnection(DeviceObject, (PUNKNOWN)wp, 1, (PUNKNOWN)tp, 0);
        if (w) w->Release();
        if (t) t->Release();
    }
    if (wp) wp->Release();
    if (tp) tp->Release();
    elish_log("wavert: TV output st=0x%x\n", (u32)st);
}

/* ---- PortCls Adapter Lifecycle ---- */
static NTSTATUS StartDevice(_In_ PDEVICE_OBJECT DeviceObject, _In_ PIRP Irp, _In_ PRESOURCELIST ResourceList)
{
    UNREFERENCED_PARAMETER(Irp);
    elish_log("=== pipa audio (Xiaomi Pad 6) WaveRT StartDevice, build 0x000a ===\n");
    if (!elish_sound_open_async()) {
        elish_log("wavert: elish_sound_open_async FAILED\n");
        return STATUS_DEVICE_HARDWARE_ERROR;
    }

    PPORT pWavePort = NULL, pTopoPort = NULL;
    CElishWaveRT *waveMini = NULL;
    CElishTopology *topoMini = NULL;
    NTSTATUS st = PcNewPort(&pWavePort, CLSID_PortWaveRT);
    if (!NT_SUCCESS(st)) goto fail;
    waveMini = new CElishWaveRT(NULL);
    if (!waveMini) { st = STATUS_INSUFFICIENT_RESOURCES; goto fail; }
    waveMini->AddRef();
    st = pWavePort->Init(DeviceObject, NULL, (PMINIPORT)waveMini, NULL, ResourceList);
    waveMini->Release();
    if (!NT_SUCCESS(st)) goto fail;
    st = PcRegisterSubdevice(DeviceObject, (PWSTR)L"Wave", pWavePort);
    if (!NT_SUCCESS(st)) goto fail;

    st = PcNewPort(&pTopoPort, CLSID_PortTopology);
    if (!NT_SUCCESS(st)) goto fail;
    topoMini = new CElishTopology(NULL);
    if (!topoMini) { st = STATUS_INSUFFICIENT_RESOURCES; goto fail; }
    topoMini->AddRef();
    st = pTopoPort->Init(DeviceObject, NULL, (PMINIPORT)topoMini, NULL, ResourceList);
    topoMini->Release();
    if (!NT_SUCCESS(st)) goto fail;
    st = PcRegisterSubdevice(DeviceObject, (PWSTR)L"Topology", pTopoPort);
    if (!NT_SUCCESS(st)) goto fail;

    st = PcRegisterPhysicalConnection(DeviceObject, (PUNKNOWN)pWavePort, 1, (PUNKNOWN)pTopoPort, 0);
    pWavePort->Release();
    pTopoPort->Release();

    if (NT_SUCCESS(st)) {
        PPORT pCapWavePort = NULL, pCapTopoPort = NULL;
        CElishCapWaveRT *capWaveMini = NULL;
        CElishCapTopology *capTopoMini = NULL;
        NTSTATUS cst = PcNewPort(&pCapWavePort, CLSID_PortWaveRT);
        if (NT_SUCCESS(cst)) {
            capWaveMini = new CElishCapWaveRT(NULL);
            if (capWaveMini) {
                capWaveMini->AddRef();
                cst = pCapWavePort->Init(DeviceObject, NULL, (PMINIPORT)capWaveMini, NULL, ResourceList);
                capWaveMini->Release();
                if (NT_SUCCESS(cst)) cst = PcRegisterSubdevice(DeviceObject, (PWSTR)L"WaveCap", pCapWavePort);
            } else cst = STATUS_INSUFFICIENT_RESOURCES;
        }
        if (NT_SUCCESS(cst)) {
            cst = PcNewPort(&pCapTopoPort, CLSID_PortTopology);
            if (NT_SUCCESS(cst)) {
                capTopoMini = new CElishCapTopology(NULL);
                if (capTopoMini) {
                    capTopoMini->AddRef();
                    cst = pCapTopoPort->Init(DeviceObject, NULL, (PMINIPORT)capTopoMini, NULL, ResourceList);
                    capTopoMini->Release();
                    if (NT_SUCCESS(cst)) cst = PcRegisterSubdevice(DeviceObject, (PWSTR)L"TopologyCap", pCapTopoPort);
                } else cst = STATUS_INSUFFICIENT_RESOURCES;
            }
        }
        if (NT_SUCCESS(cst)) {
            cst = PcRegisterPhysicalConnection(DeviceObject, (PUNKNOWN)pCapTopoPort, 1, (PUNKNOWN)pCapWavePort, 0);
        }
        if (pCapWavePort) pCapWavePort->Release();
        if (pCapTopoPort) pCapTopoPort->Release();
        elish_log("wavert: Capture subdevice reg st=0x%x\n", (u32)cst);
    }
    if (NT_SUCCESS(st)) StartTv(DeviceObject, ResourceList);
    elish_log("wavert: StartDevice complete st=0x%x\n", (u32)st);
    return st;

fail:
    if (pWavePort) pWavePort->Release();
    if (pTopoPort) pTopoPort->Release();
    elish_sound_close();
    elish_log("wavert: StartDevice failed st=0x%x\n", (u32)st);
    return st;
}

static NTSTATUS AddDevice(_In_ PDRIVER_OBJECT DriverObject, _In_ PDEVICE_OBJECT PhysicalDeviceObject)
{
    return PcAddAdapterDevice(DriverObject, PhysicalDeviceObject, StartDevice, 6, 0);
}

static PDRIVER_DISPATCH g_orig_pnp = NULL;
static NTSTATUS ElishPnpDispatch(_In_ PDEVICE_OBJECT DeviceObject, _In_ PIRP Irp)
{
    PIO_STACK_LOCATION sl = IoGetCurrentIrpStackLocation(Irp);
    if (sl->MinorFunction == IRP_MN_REMOVE_DEVICE || sl->MinorFunction == IRP_MN_STOP_DEVICE ||
        sl->MinorFunction == IRP_MN_SURPRISE_REMOVAL) {
        elish_sound_close();
    }
    return g_orig_pnp(DeviceObject, Irp);
}

extern "C" PDRIVER_OBJECT g_elish_driver;
extern "C" NTSTATUS DriverEntry(_In_ PDRIVER_OBJECT DriverObject, _In_ PUNICODE_STRING RegistryPath)
{
    elish_log_init();
    g_elish_driver = DriverObject;
    NTSTATUS st = PcInitializeAdapterDriver(DriverObject, RegistryPath, AddDevice);
    if (NT_SUCCESS(st)) {
        g_orig_pnp = DriverObject->MajorFunction[IRP_MJ_PNP];
        DriverObject->MajorFunction[IRP_MJ_PNP] = ElishPnpDispatch;
    }
    return st;
}
