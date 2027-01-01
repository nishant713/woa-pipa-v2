/*
 * Cameras of the Xiaomi Pad 6 (pipa) for Windows: an AVStream capture device with two filters, back and front. From qccamavs8250.c of
 * windows_oem_xiaomi_umi (BSD-2-Clause-Patent, Xiaomi Mi 10), with pipa's hardware in camhw.h. The raw frames are turned into NV12
 * here, see isp.h.
 */
#include <ntddk.h>
#include <windef.h>
#include <ntstrsafe.h>
#include <ks.h>
#include <ksmedia.h>
#include "camhw.h"

#define TAG 'maCU'
#include "isp.h"

struct device {
    struct cam hw;
    PETHREAD thread;
    KEVENT stop;
    PKSPIN pin;
    ULONG width, height;
    BOOLEAN yuy2;            /* the reader wants YUY2, not NV12 */
    BOOLEAN pattern;         /* TestPattern: a drawing instead of the camera */
    struct isp *isp;
    ULONG frames, kelvin, level;
    ULONG64 contrast, light; /* of the middle of the picture; for a focus motor later */
};

/* after each frame: white balance, color matrix, exposure and focus values from the samples of the threads */
static void control(struct device *d)
{
    struct isp *p = d->isp;
    struct statistics s = {0};
    for (ULONG i = 0; i < WORKERS; i++) {
        struct statistics *b = &p->band[i].s;
        for (ULONG c = 0; c < 3; c++) {
            s.all[c] += b->all[c];
            s.neutral[c] += b->neutral[c];
        }
        s.n_all += b->n_all;
        s.n_neutral += b->n_neutral;
        s.clipped += b->clipped;
        s.n_pixels += b->n_pixels;
        s.contrast += b->contrast;
        s.light += b->light;
        RtlZeroMemory(b, sizeof(*b));
    }
    if (!s.n_all)
        return;
    d->contrast = s.contrast;
    d->light = s.light;

    /* white balance: from the nearly neutral spots if there are enough, else from everything (gray world) */
    LONG64 r = s.all[0], g = s.all[1], b = s.all[2];
    if (s.n_neutral > s.n_pixels / 20) {
        r = s.neutral[0];
        g = s.neutral[1];
        b = s.neutral[2];
    }
    if (r > 0 && b > 0 && g > 0) {
        ULONG wr = (ULONG)(g * 256 / r), wb = (ULONG)(g * 256 / b);
        wr = wr < 300 ? 300 : wr > 700 ? 700 : wr; /* what daylight to lamp light needs */
        wb = wb < 300 ? 300 : wb > 720 ? 720 : wb;
        if (d->frames < 8) {
            p->wb_r = wr;
            p->wb_b = wb;
        } else {
            p->wb_r = (p->wb_r * 15 + wr) / 16;
            p->wb_b = (p->wb_b * 15 + wb) / 16;
        }
        d->kelvin = color_matrix(p);
    }

    /* exposure: center weighted mean brightness toward middle gray (lower if much is burnt out). Settings show up two
       frames late, so every third frame. */
    LONG64 sum = (s.all[0] * p->wb_r / 256 * 54 + s.all[1] * 183 + s.all[2] * p->wb_b / 256 * 19) / 256;
    ULONG level = sum > 0 ? (ULONG)(sum / s.n_all) : 0;
    level = level * p->digital / 256; /* as the picture shows it */
    d->level = level;
    ULONG target = s.clipped * 25 > s.n_pixels ? 120 : 165;
    if (d->frames++ % 3 != 2)
        return;
    ULONG64 wanted = p->total * target / (level ? level : 1);
    if (wanted > p->total * 4)
        wanted = p->total * 4;
    if (wanted < p->total / 4)
        wanted = p->total / 4;
    ULONG64 diff = wanted > p->total ? wanted - p->total : p->total - wanted;
    if (diff * 12 < p->total)
        return;
    p->total = wanted > p->total * 2 || wanted < p->total / 2 ? wanted : (p->total + wanted) / 2;
    ULONG64 most = 30000ull * d->hw.sn->max_gain * DIGITAL_MAX / 256, least = 60ull * GAIN_1X;
    p->total = p->total > most ? most : p->total < least ? least : p->total;
    ULONG lines, gain;
    exposure_split(p, &lines, &gain);
    if (lines != d->hw.exposure || gain != d->hw.gain) {
        d->hw.exposure = lines;
        d->hw.gain = gain;
        hw_exposure_group(&d->hw);
    }
}

/* The sensors are upright with the screen in landscape. Windows' orientation: 0 portrait (native), 1 = 90, 2 = 180, 3 = 270 degrees
 * (3: the usual landscape). In portrait the tablet is turned clockwise from there, seen from the front: the back camera's picture needs a
 * turn clockwise, the front camera's, which looks the other way, counterclockwise. HKLM\SOFTWARE\pipacam, DWORD Rotate = 0/90/180/270 overrides it, as for the old virtual camera. */
static ULONG registry_value(PCWSTR path, PCWSTR name, ULONG other)
{
    UNICODE_STRING p, n;
    OBJECT_ATTRIBUTES oa;
    HANDLE h;
    ULONG got = 0;
    UCHAR data[sizeof(KEY_VALUE_PARTIAL_INFORMATION) + 8];
    PKEY_VALUE_PARTIAL_INFORMATION v = (PKEY_VALUE_PARTIAL_INFORMATION)data;
    RtlInitUnicodeString(&p, path);
    RtlInitUnicodeString(&n, name);
    InitializeObjectAttributes(&oa, &p, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    if (!NT_SUCCESS(ZwOpenKey(&h, KEY_READ, &oa)))
        return other;
    if (NT_SUCCESS(ZwQueryValueKey(h, &n, KeyValuePartialInformation, data, sizeof(data), &got)) && v->Type == REG_DWORD && v->DataLength == 4)
        other = *(ULONG UNALIGNED *)v->Data;
    ZwClose(h);
    return other;
}
static ULONG screen_turn(const struct sensor *sn)
{
    ULONG fixed = registry_value(L"\\Registry\\Machine\\SOFTWARE\\pipacam", L"Rotate", ~0u);
    if (fixed != ~0u)
        return fixed % 360 / 90 * 90;
    ULONG o = registry_value(L"\\Registry\\Machine\\SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\AutoRotation", L"LastOrientation", 3) & 3;
    ULONG k = (o + 1) & 3; /* quarter turns away from orientation 3 */
    return (sn == &sensor_rear ? k : (4 - k) & 3) * 90;
}

/* HKLM\SOFTWARE\pipacam, DWORD TestPattern = 1: a drawing with round circles and square boxes instead of the camera, to see what
 * an app does with the picture without filming anybody. A bright bar marks the top, a dark box the top left corner. */
static void pattern(UCHAR *out, LONG w, LONG h)
{
    for (LONG y = 0; y < h; y++)
        for (LONG x = 0; x < w; x++) {
            LONG dx = x - w / 2, dy = y - h / 2, r = dx * dx + dy * dy, big = h * 9 / 20, small = h / 5;
            UCHAR v = (x % 120 < 3 || y % 120 < 3) ? 90 : 50;
            if ((r < big * big && r > (big - 10) * (big - 10)) || (r < small * small && r > (small - 10) * (small - 10)))
                v = 235;
            if (y < 24)
                v = 200;
            if (x < 100 && y < 100)
                v = 16;
            if (x < 6 || x >= w - 6 || y >= h - 6)
                v = 235;
            out[y * w + x] = v;
        }
    RtlFillMemory(out + w * h, (SIZE_T)w * h / 2, 128);
}

/* --- frames to the reader --- */
static void deliver(struct device *d, const UCHAR *raw, LONGLONG *busy)
{
    ULONG size = d->width * d->height * (d->yuy2 ? 4 : 3) / 2;
    PKSSTREAM_POINTER p = KsPinGetLeadingEdgeStreamPointer(d->pin, KSSTREAM_POINTER_STATE_LOCKED);
    if (!p)
        return; /* nobody waiting for a frame */
    if (p->OffsetOut.Data && p->OffsetOut.Remaining >= size) {
        LONGLONG start = KeQueryPerformanceCounter(NULL).QuadPart;
        UCHAR *out = d->yuy2 ? d->isp->nv12 : (UCHAR *)p->OffsetOut.Data;
        if (d->pattern)
            pattern(out, (LONG)d->width, (LONG)d->height);
        else
            convert(d->isp, raw, out);
        if (d->yuy2)
            for (ULONG y = 0; y < d->height; y++)
                pixels_yuy2(out + (SIZE_T)y * d->width, out + (SIZE_T)d->width * (d->height + y / 2), (UCHAR *)p->OffsetOut.Data + (SIZE_T)y * d->width * 2, d->width);
        *busy += KeQueryPerformanceCounter(NULL).QuadPart - start;
        PKSSTREAM_HEADER h = p->StreamHeader;
        LARGE_INTEGER freq, now = KeQueryPerformanceCounter(&freq);
        h->DataUsed = size;
        h->PresentationTime.Time = (LONGLONG)((now.QuadPart / freq.QuadPart) * 10000000 +
                                              (now.QuadPart % freq.QuadPart) * 10000000 / freq.QuadPart);
        h->PresentationTime.Numerator = h->PresentationTime.Denominator = 1;
        h->Duration = 333333;
        h->OptionsFlags |= KSSTREAM_HEADER_OPTIONSF_TIMEVALID | KSSTREAM_HEADER_OPTIONSF_DURATIONVALID;
    }
    KsStreamPointerUnlock(p, TRUE);
}

static void capture_thread(PVOID context)
{
    struct device *d = context;
    ULONG writing = 0, delivered = 0;
    LogOpen();
    Log("stream %s %ux%u %s", d->hw.sn->name, d->width, d->height, d->yuy2 ? "YUY2" : "NV12");
    ExSetTimerResolution(10000, TRUE);
    d->pattern = registry_value(L"\\Registry\\Machine\\SOFTWARE\\pipacam", L"TestPattern", 0) == 1;
    isp_start(d->isp, d->hw.sn, d->width, d->height, screen_turn(d->hw.sn));
    exposure_split(d->isp, &d->hw.exposure, &d->hw.gain);
    d->hw.vts = d->hw.sn->frame_lines;
    d->frames = 0;
    LONGLONG busy = 0, began = 0, frequency;
    KeQueryPerformanceCounter((PLARGE_INTEGER)&frequency);
    if (hw_start(&d->hw)) {
        d->contrast = d->light = 0;
        hw_clear_sof(&d->hw);
        BOOLEAN ok = hw_wait_sof(&d->hw, &d->stop); /* a frame into buffer 0 has begun */
        if (!ok && !KeReadStateEvent(&d->stop))
            ok = hw_try_settle(&d->hw, &d->stop);
        hw_errors(&d->hw);
        while (ok) {
            hw_set_buffer(&d->hw, writing ^ 1);
            hw_clear_sof(&d->hw);
            ok = hw_wait_sof(&d->hw, &d->stop);
            if (!ok)
                break;
            ULONG done = writing; /* the writer has moved on to the other buffer */
            writing ^= 1;
            deliver(d, d->hw.buf[done], &busy);
            if (delivered % 15 == 14) {
                ULONG turn = screen_turn(d->hw.sn);
                if (turn != d->isp->turn) {
                    Log("turned: %u", turn);
                    d->isp->turn = turn;
                    isp_layout(d->isp);
                }
            }
            control(d);
            if (!delivered)
                began = KeQueryPerformanceCounter(NULL).QuadPart;
            if (++delivered % 120 == 0 || delivered == 45)
                Log("%u frames, rx %08x: %u us per frame (converting %u us), %u lines, gain %u, digital %u, level %u, wb %u %u, %u K",
                    delivered, hw_errors(&d->hw), (ULONG)((KeQueryPerformanceCounter(NULL).QuadPart - began) * 1000000 / frequency / (delivered - 1)),
                    (ULONG)(busy * 1000000 / frequency / delivered), d->hw.exposure, d->hw.gain, d->isp->digital, d->level,
                    d->isp->wb_r, d->isp->wb_b, d->kelvin);
        }
        hw_stop(&d->hw);
    }
    isp_end(d->isp);
    Log("stream ends after %u frames", delivered);
    ExSetTimerResolution(0, FALSE);
    if (g_log)
        ZwClose(g_log);
    g_log = NULL;
    PsTerminateSystemThread(STATUS_SUCCESS);
}

static BOOLEAN buffers(struct device *d);

static void stream_stop(struct device *d)
{
    if (!d->thread)
        return;
    KeSetEvent(&d->stop, 0, FALSE);
    KeWaitForSingleObject(d->thread, Executive, KernelMode, FALSE, NULL);
    ObDereferenceObject(d->thread);
    d->thread = NULL;
}

static NTSTATUS stream_start(struct device *d)
{
    HANDLE h;
    OBJECT_ATTRIBUTES oa;
    if (d->thread)
        return STATUS_SUCCESS;
    if (!buffers(d))
        return STATUS_INSUFFICIENT_RESOURCES;
    if (!d->isp)
        d->isp = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*d->isp), TAG);
    if (!d->isp)
        return STATUS_INSUFFICIENT_RESOURCES;
    KeClearEvent(&d->stop);
    InitializeObjectAttributes(&oa, NULL, OBJ_KERNEL_HANDLE, NULL, NULL);
    NTSTATUS st = PsCreateSystemThread(&h, THREAD_ALL_ACCESS, &oa, NULL, NULL, capture_thread, d);
    if (!NT_SUCCESS(st))
        return st;
    st = ObReferenceObjectByHandle(h, THREAD_ALL_ACCESS, *PsThreadType, KernelMode, (PVOID *)&d->thread, NULL);
    ZwClose(h);
    return st;
}

/* --- formats --- */
#define FORMAT_NV12 0x3231564E
#define FORMAT_YUY2 0x32595559
#define GUID_FOURCC(F) {F, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71}}

#define VIDEO_RANGE(W, H, F, BITS)                                                                                     \
    {                                                                                                                  \
        {sizeof(KS_DATARANGE_VIDEO), 0, (W) * (H) * (BITS) / 8, 0, {STATIC_KSDATAFORMAT_TYPE_VIDEO}, GUID_FOURCC(F),   \
         {STATIC_KSDATAFORMAT_SPECIFIER_VIDEOINFO}},                                                                   \
        TRUE, FALSE, 0, 0,                                                                                             \
        {{STATIC_KSDATAFORMAT_SPECIFIER_VIDEOINFO}, 0, {(W), (H)}, {(W), (H)}, {(W), (H)}, 0, 0, 0, 0,                 \
         {(W), (H)}, {(W), (H)}, 0, 0, 0, 0, 0, 0, 333333, 333333, (W) * (H) * (BITS) * 30, (W) * (H) * (BITS) * 30},  \
        {{0, 0, 0, 0}, {0, 0, 0, 0}, (W) * (H) * (BITS) * 30, 0, 333333,                                               \
         {sizeof(KS_BITMAPINFOHEADER), (W), (H), 1, (BITS), F, (W) * (H) * (BITS) / 8, 0, 0, 0, 0}}                    \
    }

/* 4:3: the sensors' own shape. YUY2: Firefox and other DirectShow programs do not know NV12 and see no usable format without it. */
static const KS_DATARANGE_VIDEO video_ranges[] = {
    VIDEO_RANGE(1920, 1080, FORMAT_NV12, 12), VIDEO_RANGE(1280, 720, FORMAT_NV12, 12),  VIDEO_RANGE(1600, 1200, FORMAT_NV12, 12),
    VIDEO_RANGE(1280, 960, FORMAT_NV12, 12),  VIDEO_RANGE(640, 480, FORMAT_NV12, 12),   VIDEO_RANGE(1280, 720, FORMAT_YUY2, 16),
    VIDEO_RANGE(1920, 1080, FORMAT_YUY2, 16), VIDEO_RANGE(1280, 960, FORMAT_YUY2, 16),  VIDEO_RANGE(640, 480, FORMAT_YUY2, 16),
};
#define R(i) (PKSDATARANGE)&video_ranges[i]
static const PKSDATARANGE ranges[] = {R(0), R(1), R(2), R(3), R(4), R(5), R(6), R(7), R(8)};
#undef R

static const KS_DATARANGE_VIDEO *find_range(LONG width, LONG height, ULONG compression)
{
    for (ULONG i = 0; i < SIZEOF_ARRAY(ranges); i++) {
        const KS_BITMAPINFOHEADER *b = &video_ranges[i].VideoInfoHeader.bmiHeader;
        if (b->biWidth == width && b->biHeight == height && b->biCompression == compression)
            return &video_ranges[i];
    }
    return NULL;
}

static NTSTATUS intersect(PVOID filter, PIRP irp, PKSP_PIN pin, PKSDATARANGE caller, PKSDATARANGE ours, ULONG size,
                          PVOID data, PULONG used)
{
    UNREFERENCED_PARAMETER(filter);
    UNREFERENCED_PARAMETER(irp);
    UNREFERENCED_PARAMETER(pin);
    const KS_DATARANGE_VIDEO *mine = (const KS_DATARANGE_VIDEO *)ours, *theirs = (const KS_DATARANGE_VIDEO *)caller;
    if (caller->FormatSize < sizeof(KS_DATARANGE_VIDEO))
        return STATUS_NO_MATCH;
    if (theirs->VideoInfoHeader.bmiHeader.biWidth != mine->VideoInfoHeader.bmiHeader.biWidth ||
        theirs->VideoInfoHeader.bmiHeader.biHeight != mine->VideoInfoHeader.bmiHeader.biHeight)
        return STATUS_NO_MATCH;
    ULONG need = sizeof(KS_DATAFORMAT_VIDEOINFOHEADER);
    *used = need;
    if (!size)
        return STATUS_BUFFER_OVERFLOW;
    if (size < need)
        return STATUS_BUFFER_TOO_SMALL;
    KS_DATAFORMAT_VIDEOINFOHEADER *f = data;
    f->DataFormat = mine->DataRange;
    f->DataFormat.FormatSize = need;
    f->VideoInfoHeader = mine->VideoInfoHeader;
    return STATUS_SUCCESS;
}

/* --- pin --- */
/* the reference strings of the two filters (the same in the INF) */
static const GUID rear_name = {0x7a1d3c50, 0x2b64, 0x4d0e, {0x8f, 0x11, 0x70, 0x69, 0x70, 0x61, 0x00, 0x01}};
static const GUID front_name = {0x7a1d3c50, 0x2b64, 0x4d0e, {0x8f, 0x11, 0x70, 0x69, 0x70, 0x61, 0x00, 0x02}};

static NTSTATUS pin_create(PKSPIN pin, PIRP irp)
{
    struct device *d = KsGetDevice(pin)->Context;
    UNREFERENCED_PARAMETER(irp);
    const KS_DATAFORMAT_VIDEOINFOHEADER *f = (const KS_DATAFORMAT_VIDEOINFOHEADER *)pin->ConnectionFormat;
    if (!f || f->DataFormat.FormatSize < sizeof(*f) ||
        !find_range(f->VideoInfoHeader.bmiHeader.biWidth, f->VideoInfoHeader.bmiHeader.biHeight, f->DataFormat.SubFormat.Data1))
        return STATUS_INVALID_PARAMETER;
    if (d->pin)
        return STATUS_DEVICE_BUSY;
    d->pin = pin;
    const GUID *filter = KsPinGetParentFilter(pin)->Descriptor->ReferenceGuid;
    d->hw.sn = IsEqualGUID(filter, &front_name) ? &sensor_front : &sensor_rear;
    d->width = f->VideoInfoHeader.bmiHeader.biWidth;
    d->height = f->VideoInfoHeader.bmiHeader.biHeight;
    d->yuy2 = f->DataFormat.SubFormat.Data1 == FORMAT_YUY2;
    pin->Context = d;
    return STATUS_SUCCESS;
}

static NTSTATUS pin_close(PKSPIN pin, PIRP irp)
{
    struct device *d = pin->Context;
    UNREFERENCED_PARAMETER(irp);
    if (d && d->pin == pin) {
        stream_stop(d);
        d->pin = NULL;
    }
    return STATUS_SUCCESS;
}

static NTSTATUS pin_process(PKSPIN pin)
{
    UNREFERENCED_PARAMETER(pin);
    return STATUS_PENDING; /* the capture thread takes the frames itself */
}

static NTSTATUS pin_set_state(PKSPIN pin, KSSTATE to, KSSTATE from)
{
    struct device *d = pin->Context;
    if (to == KSSTATE_RUN)
        return stream_start(d);
    if (from == KSSTATE_RUN)
        stream_stop(d);
    return STATUS_SUCCESS;
}

static const KSPIN_DISPATCH pin_dispatch = {
    .Create = pin_create,
    .Close = pin_close,
    .Process = pin_process,
    .SetDeviceState = pin_set_state,
};

DECLARE_SIMPLE_FRAMING_EX(framing, STATIC_KSMEMORY_TYPE_KERNEL_NONPAGED,
                          KSALLOCATOR_REQUIREMENTF_SYSTEM_MEMORY | KSALLOCATOR_REQUIREMENTF_PREFERENCES_ONLY, 4, 0,
                          640 * 480 * 3 / 2, 1920 * 1080 * 2);

static const GUID capture_pin_name = {STATIC_PINNAME_VIDEO_CAPTURE};

static const KSPIN_DESCRIPTOR_EX pins[] = {{
    .Dispatch = &pin_dispatch,
    .PinDescriptor = {
        .DataRangesCount = SIZEOF_ARRAY(ranges),
        .DataRanges = ranges,
        .DataFlow = KSPIN_DATAFLOW_OUT,
        .Communication = KSPIN_COMMUNICATION_BOTH,
        .Category = &capture_pin_name,
        .Name = &capture_pin_name,
    },
    .Flags = KSPIN_FLAG_DO_NOT_INITIATE_PROCESSING,
    .InstancesPossible = 1,
    .InstancesNecessary = 1,
    .AllocatorFraming = &framing,
    .IntersectHandler = intersect,
}};

static const GUID categories[] = {
    {STATIC_KSCATEGORY_VIDEO},
    {STATIC_KSCATEGORY_CAPTURE},
    {STATIC_KSCATEGORY_VIDEO_CAMERA},
};

static const KSFILTER_DESCRIPTOR filter_rear = {
    .Version = KSFILTER_DESCRIPTOR_VERSION,
    .ReferenceGuid = &rear_name,
    .PinDescriptorsCount = SIZEOF_ARRAY(pins),
    .PinDescriptorSize = sizeof(KSPIN_DESCRIPTOR_EX),
    .PinDescriptors = pins,
    .CategoriesCount = SIZEOF_ARRAY(categories),
    .Categories = categories,
};

static const KSFILTER_DESCRIPTOR filter_front = {
    .Version = KSFILTER_DESCRIPTOR_VERSION,
    .ReferenceGuid = &front_name,
    .PinDescriptorsCount = SIZEOF_ARRAY(pins),
    .PinDescriptorSize = sizeof(KSPIN_DESCRIPTOR_EX),
    .PinDescriptors = pins,
    .CategoriesCount = SIZEOF_ARRAY(categories),
    .Categories = categories,
};

/* --- device --- */
/* two frame buffers below 4 GB, cached (the thread invalidates before it reads); kept once allocated */
static BOOLEAN buffers(struct device *d)
{
    PHYSICAL_ADDRESS low = {0}, high = {0}, none = {0};
    high.QuadPart = 0xFFFFFFFF;
    for (ULONG i = 0; i < 2; i++) {
        if (!d->hw.buf[i]) {
            d->hw.buf[i] = MmAllocateContiguousMemorySpecifyCache(BUFFER_BYTES, low, high, none, MmCached);
            if (d->hw.buf[i])
                d->hw.iova[i] = (ULONG)MmGetPhysicalAddress(d->hw.buf[i]).QuadPart;
        }
    }
    return d->hw.buf[0] && d->hw.buf[1];
}

static void release(struct device *d)
{
    stream_stop(d);
    if (d->isp)
        ExFreePool(d->isp);
    d->isp = NULL;
    for (ULONG i = 0; i < 2; i++) {
        if (d->hw.buf[i])
            MmFreeContiguousMemory(d->hw.buf[i]);
        d->hw.buf[i] = NULL;
    }
}

static NTSTATUS device_add(PKSDEVICE ks)
{
    struct device *d = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*d), TAG);
    if (!d)
        return STATUS_INSUFFICIENT_RESOURCES;
    KeInitializeEvent(&d->stop, NotificationEvent, FALSE);
    ks->Context = d;
    KsAcquireDevice(ks);
    NTSTATUS st = KsAddItemToObjectBag(ks->Bag, d, ExFreePool);
    KsReleaseDevice(ks);
    if (!NT_SUCCESS(st))
        ExFreePool(d);
    return st;
}

static NTSTATUS device_start(PKSDEVICE ks, PIRP irp, PCM_RESOURCE_LIST translated, PCM_RESOURCE_LIST raw)
{
    struct device *d = ks->Context;
    UNREFERENCED_PARAMETER(irp);
    UNREFERENCED_PARAMETER(raw);
    release(d); /* in case of a restart */
    d->hw.sn = &sensor_rear;
    LogOpen();
    UNREFERENCED_PARAMETER(translated);
    buffers(d); /* early, while large blocks are easier to get; tried again at a stream start */
    Log("device start: buffers %p %p", d->hw.buf[0], d->hw.buf[1]);
    if (g_log)
        ZwClose(g_log);
    g_log = NULL;
    return STATUS_SUCCESS;
}

static void device_stop(PKSDEVICE ks, PIRP irp)
{
    UNREFERENCED_PARAMETER(irp);
    release(ks->Context);
}

static const KSDEVICE_DISPATCH device_dispatch = {
    .Add = device_add,
    .Start = device_start,
    .Stop = device_stop,
    .Remove = device_stop,
};

static const KSFILTER_DESCRIPTOR *const filters[] = {&filter_rear, &filter_front};
static const KSDEVICE_DESCRIPTOR device_descriptor = {
    .Dispatch = &device_dispatch,
    .FilterDescriptorsCount = SIZEOF_ARRAY(filters),
    .FilterDescriptors = filters,
    .Version = KSDEVICE_DESCRIPTOR_VERSION,
};

DRIVER_INITIALIZE DriverEntry;
NTSTATUS DriverEntry(PDRIVER_OBJECT driver, PUNICODE_STRING registry)
{
    return KsInitializeDriver(driver, registry, &device_descriptor);
}
