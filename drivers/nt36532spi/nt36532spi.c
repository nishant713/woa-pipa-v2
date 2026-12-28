/*
 * nt36532spi.c - pipa touch SPI, stage 1: own GENI SPI (FIFO, polled) on QUP0 SE4 + NT36532 probe.
 *
 * The Kona qcspi8250.sys cannot be used on pipa: in AddDevice it maps a hard-coded 0x03900000
 * (SM8150-style TLMM tile), which on SM8250 is unpowered LPASS space -> CPU stall + watchdog.
 *
 * This driver binds to ACPI\QCOM250F (\_SB.SPI4, repurposed to SE4 @0x990000 by make_pipa_k.py
 * --pipa-spi4). QualcommPEP handles the device's clocks, bus votes and pins (gpio8-11 qup4) on D0.
 * Register programming follows Linux drivers/spi/spi-geni-qcom.c + drivers/soc/qcom/qcom-geni-se.c.
 *
 * Stage 2: NT36532 is flash-less. At D0 the driver loads the touch firmware from
 * \SystemRoot\System32\drivers\nt36532_{csot,tianma}.bin (copied there by phase10, never shipped
 * in the repo), downloads it (port of pipa-mainline nt36xxx_fw_update.c, hw-CRC + cascade path),
 * waits for the FW reset state, reads FW info, then polls the event buffer every 20 ms and logs
 * finger reports ("nt365: touch ..."). No HID yet.
 */
#include <ntddk.h>
#include <wdf.h>
#include <hidport.h>

#define LOG(fmt, ...) DbgPrintEx(DPFLTR_IHVDRIVER_ID, DPFLTR_ERROR_LEVEL, "nt365: " fmt "\n", __VA_ARGS__)

/* GENI common */
#define GENI_FORCE_DEFAULT_REG   0x020
#define GENI_OUTPUT_CTRL         0x024
#define GENI_CGC_CTRL            0x028
#define GENI_STATUS              0x040
#define GENI_SER_M_CLK_CFG       0x048
#define GENI_SER_S_CLK_CFG       0x04C
#define GENI_FW_REVISION_RO      0x068
#define GENI_CLK_SEL             0x07C
#define SE_GENI_BYTE_GRAN        0x254
#define SE_GENI_DMA_MODE_EN      0x258
#define SE_GENI_TX_PACKING_CFG0  0x260
#define SE_GENI_TX_PACKING_CFG1  0x264
#define SE_GENI_RX_PACKING_CFG0  0x284
#define SE_GENI_RX_PACKING_CFG1  0x288
#define SE_GENI_M_CMD0           0x600
#define SE_GENI_M_CMD_CTRL_REG   0x604
#define SE_GENI_M_IRQ_STATUS     0x610
#define SE_GENI_M_IRQ_EN         0x614
#define SE_GENI_M_IRQ_CLEAR      0x618
#define SE_GENI_S_IRQ_CLEAR      0x648
#define SE_GENI_TX_FIFOn         0x700
#define SE_GENI_RX_FIFOn         0x780
#define SE_GENI_TX_FIFO_STATUS   0x800
#define SE_GENI_RX_FIFO_STATUS   0x804
#define SE_GENI_TX_WATERMARK_REG 0x80C
#define SE_GENI_RX_WATERMARK_REG 0x810
#define SE_GENI_RX_RFR_WATERMARK_REG 0x814
#define SE_GSI_EVENT_EN          0xE18
#define SE_IRQ_EN                0xE1C
#define SE_HW_PARAM_0            0xE24
#define SE_DMA_GENERAL_CFG       0xE30
#define SE_DMA_TX_IRQ_CLR        0xC44
#define SE_DMA_RX_IRQ_CLR        0xD44
/* SPI */
#define SE_SPI_CPHA              0x224
#define SE_SPI_LOOPBACK          0x22C
#define SE_SPI_CPOL              0x230
#define SE_SPI_DEMUX_OUTPUT_INV  0x24C
#define SE_SPI_DEMUX_SEL         0x250
#define SE_SPI_TRANS_CFG         0x25C
#define SE_SPI_WORD_LEN          0x268
#define SE_SPI_TX_TRANS_LEN      0x26C
#define SE_SPI_RX_TRANS_LEN      0x270
#define SE_SPI_PRE_POST_CMD_DLY  0x274

#define M_CMD_DONE        (1u << 0)
#define M_CMD_ERR_MASK    (0x3Eu)        /* overrun, illegal, failure, cancel, abort */
#define M_RX_FIFO_WM      (1u << 26)
#define M_RX_FIFO_LAST    (1u << 27)
#define M_TX_FIFO_WM      (1u << 30)
#define SPI_FULL_DUPLEX   3u
#define RX_FIFO_WC_MSK    0x01FFFFFFu
#define RX_LAST           (1u << 31)
#define RX_LAST_BYTE_VALID_SHIFT 28
#define SPI_TX_ONLY       1u
#define TX_FIFO_WC_MSK    0x0FFFFFFFu
#define FIFO_DEPTH        16u
#define NVT_CHUNK         1024u          /* bytes per page-set when writing SRAM */
#define MAX_RD            128u

#pragma pack(push, 1)
typedef struct { UCHAR tip; UCHAR cid; USHORT x; USHORT y; } CONTACT;   /* HID contact (report layout), packed as before */
#pragma pack(pop)

typedef struct _DEV_CTX {
    PUCHAR se;
    ULONG seLen;
    BOOLEAN inited;
    BOOLEAN fwOk;
    volatile BOOLEAN polling;
    WDFTIMER poll;
    ULONG lastFingers;
    ULONG logBudget;
    USHORT absX, absY;
    WDFQUEUE readQ;
    USHORT scan;
    BOOLEAN sentUp;
    UCHAR lastCid[10];
    /* pipa (18 Dec): poll thread + high-resolution timer. The one-shot passive WDF timer ran on the
     * 15.6 ms system tick (10 ms asked -> 15.6/31.2 ms), so finger tracking was ~40 Hz and uneven,
     * and the HID scan time was a fixed +20 ms. Now 8 ms (125 Hz) while touching, real scan time. */
    PKTHREAD thread;
    KEVENT wake;
    KMUTEX pollLock;
    PEX_TIMER hrTimer;
    volatile LONG stop;
    CONTACT trk[10];
    UCHAR trkMiss[10];
    ULONG trkN;
    ULONGLONG lastCheck;
    ULONG dead;
    ULONG wdtCnt;
    ULONGLONG wdtLast;
    /* pipa (26 Dec): no touch while the screen is off */
    PVOID displayNotify;
    volatile LONG displayOff;
    volatile LONG resume;
    /* pipa (28 Dec): host command 0x11 (deep sleep, as in Novatek's own suspend) some time after screen-off */
    ULONGLONG offSince;
    ULONG slept;
    ULONG sl[6];     /* count, state before, write status, state 1 s after, resumes that reloaded, delay */
} DEV_CTX, *PDEV_CTX;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(DEV_CTX, GetCtx)

DRIVER_INITIALIZE DriverEntry;
EVT_WDF_DRIVER_DEVICE_ADD NtDeviceAdd;
EVT_WDF_DEVICE_PREPARE_HARDWARE NtPrepare;
EVT_WDF_DEVICE_RELEASE_HARDWARE NtRelease;
EVT_WDF_DEVICE_D0_ENTRY NtD0Entry;
EVT_WDF_DEVICE_D0_EXIT NtD0Exit;
EVT_WDF_TIMER NtPoll;
static LONG NtPollOnce(PDEV_CTX c);
EVT_WDF_IO_QUEUE_IO_INTERNAL_DEVICE_CONTROL NtIoctl;

static __forceinline ULONG rd(PDEV_CTX c, ULONG o) { return READ_REGISTER_ULONG((volatile ULONG *)(c->se + o)); }

static __forceinline VOID wr(PDEV_CTX c, ULONG o, ULONG v) { WRITE_REGISTER_ULONG((volatile ULONG *)(c->se + o), v); }
static VOID GeniPacking8(PDEV_CTX c)
{
    ULONG cfg[4] = { 0 }, i, idx = 7, cfg0, cfg1;
    for (i = 0; i < 4; i++) {
        cfg[i] = (idx << 5) | (1u << 4) | (7u << 1);
        idx = ((i + 1) * 8) + 7;
    }
    cfg[3] |= 1u;
    cfg0 = cfg[0] | (cfg[1] << 10);
    cfg1 = cfg[2] | (cfg[3] << 10);
    wr(c, SE_GENI_TX_PACKING_CFG0, cfg0); wr(c, SE_GENI_TX_PACKING_CFG1, cfg1);
    wr(c, SE_GENI_RX_PACKING_CFG0, cfg0); wr(c, SE_GENI_RX_PACKING_CFG1, cfg1);
    wr(c, SE_GENI_BYTE_GRAN, 0);  /* bpw / 16 */
}

static ULONG g_d[20];    /* status readout, see NtDiagFlush */
static NTSTATUS GeniInit(PDEV_CTX c)
{
    ULONG fw = rd(c, GENI_FW_REVISION_RO), proto = (fw >> 8) & 0xFF, hw0 = rd(c, SE_HW_PARAM_0);
    LOG("SE fw_rev=%08X proto=%lu hw_param0=%08X tx_fifo_depth=%lu status=%08X", fw, proto, hw0, (hw0 >> 16) & 0x3F, rd(c, GENI_STATUS));
    if (proto != 1) { LOG("SE is not loaded with SPI firmware - refusing"); return STATUS_DEVICE_CONFIGURATION_ERROR; }
    /* geni_se_io_init */
    wr(c, GENI_CGC_CTRL, rd(c, GENI_CGC_CTRL) | 0x7F);
    wr(c, SE_DMA_GENERAL_CFG, rd(c, SE_DMA_GENERAL_CFG) | 0xFu /* DMA_RX|DMA_TX_CLK_CGC_ON, DMA_AHB_SLV_CFG_ON, AHB_SEC_SLV_CLK_CGC_ON */);
    wr(c, GENI_OUTPUT_CTRL, 0x7F);
    wr(c, GENI_FORCE_DEFAULT_REG, 1);
    /* irq clear + FIFO mode */
    wr(c, SE_GENI_M_IRQ_CLEAR, 0xFFFFFFFF); wr(c, SE_GENI_S_IRQ_CLEAR, 0xFFFFFFFF);
    wr(c, SE_DMA_TX_IRQ_CLR, 0xFFFFFFFF); wr(c, SE_DMA_RX_IRQ_CLR, 0xFFFFFFFF);
    wr(c, SE_GENI_RX_WATERMARK_REG, 1);
    wr(c, SE_GENI_RX_RFR_WATERMARK_REG, 14);
    wr(c, SE_GSI_EVENT_EN, 0);
    wr(c, SE_GENI_DMA_MODE_EN, rd(c, SE_GENI_DMA_MODE_EN) & ~1u);
    wr(c, SE_IRQ_EN, rd(c, SE_IRQ_EN) | (1u << 2) | (1u << 3));
    wr(c, SE_GENI_M_IRQ_EN, rd(c, SE_GENI_M_IRQ_EN) | M_CMD_DONE | M_CMD_ERR_MASK | M_RX_FIFO_WM | M_RX_FIFO_LAST | M_TX_FIFO_WM);
    /* SPI mode 0, 8-bit words, CS0, no loopback */
    wr(c, SE_SPI_LOOPBACK, 0);
    wr(c, SE_SPI_DEMUX_SEL, 0);
    wr(c, SE_SPI_DEMUX_OUTPUT_INV, 0);
    wr(c, SE_SPI_CPHA, 0);
    wr(c, SE_SPI_CPOL, 0);
    wr(c, SE_SPI_WORD_LEN, 8 - 4);
    wr(c, SE_SPI_TRANS_CFG, rd(c, SE_SPI_TRANS_CFG) & ~(1u << 1));  /* no CS toggle between words */
    wr(c, SE_SPI_PRE_POST_CMD_DLY, 0);
    GeniPacking8(c);
    /* clock: DFS level 0 (XO 19.2 MHz), divider 2 */
    wr(c, GENI_CLK_SEL, 0);
    wr(c, GENI_SER_M_CLK_CFG, (2u << 4) | 1u);   /* 19.2 MHz / 2 = 9.6 MHz (Android uses 9.6) */
    wr(c, GENI_SER_S_CLK_CFG, (2u << 4) | 1u);
    LOG("SE init done: m_clk=%08X trans_cfg=%08X word_len=%08X", rd(c, GENI_SER_M_CLK_CFG), rd(c, SE_SPI_TRANS_CFG), rd(c, SE_SPI_WORD_LEN));
    return STATUS_SUCCESS;
}

/* Streaming polled transfer of any length. rx == NULL -> TX only. CS held for the whole transfer. */
static NTSTATUS GeniXfer(PDEV_CTX c, const UCHAR *tx, UCHAR *rx, ULONG len)
{
    ULONG txw = 0, words = (len + 3) / 4, got = 0, st, spin = 0;
    if (len == 0) return STATUS_INVALID_PARAMETER;
    wr(c, SE_GENI_M_IRQ_CLEAR, 0xFFFFFFFF);
    wr(c, SE_SPI_TX_TRANS_LEN, len);
    wr(c, SE_SPI_RX_TRANS_LEN, rx ? len : 0);
    wr(c, SE_GENI_M_CMD0, ((rx ? SPI_FULL_DUPLEX : SPI_TX_ONLY) << 27));
    for (;;) {
        /* top up TX FIFO */
        while (txw < words && (rd(c, SE_GENI_TX_FIFO_STATUS) & TX_FIFO_WC_MSK) < FIFO_DEPTH - 1) {
            ULONG w = 0, b;
            for (b = 0; b < 4 && txw * 4 + b < len; b++) w |= (ULONG)tx[txw * 4 + b] << (8 * b);
            wr(c, SE_GENI_TX_FIFOn, w); txw++;
        }
        st = rd(c, SE_GENI_M_IRQ_STATUS);
        if (rx) {
            ULONG wc = rd(c, SE_GENI_RX_FIFO_STATUS) & RX_FIFO_WC_MSK, k;
            for (k = 0; k < wc; k++) {
                ULONG w = rd(c, SE_GENI_RX_FIFOn), b;
                for (b = 0; b < 4 && got < len; b++, got++) rx[got] = (UCHAR)(w >> (8 * b));
            }
            if (st & (M_RX_FIFO_WM | M_RX_FIFO_LAST)) wr(c, SE_GENI_M_IRQ_CLEAR, st & (M_RX_FIFO_WM | M_RX_FIFO_LAST));
        }
        if (st & M_TX_FIFO_WM) wr(c, SE_GENI_M_IRQ_CLEAR, M_TX_FIFO_WM);
        if (st & M_CMD_ERR_MASK) { LOG("xfer error m_irq=%08X len=%lu", st, len); wr(c, SE_GENI_M_IRQ_CLEAR, st); return STATUS_IO_DEVICE_ERROR; }
        if ((st & M_CMD_DONE) && txw >= words && (!rx || got >= len)) { wr(c, SE_GENI_M_IRQ_CLEAR, 0xFFFFFFFF); return STATUS_SUCCESS; }
        if (++spin > 2000000) break;
        KeStallExecutionProcessor(1);
    }
    LOG("xfer timeout len=%lu txw=%lu got=%lu m_irq=%08X rx=%08X tx=%08X", len, txw, got,
        rd(c, SE_GENI_M_IRQ_STATUS), rd(c, SE_GENI_RX_FIFO_STATUS), rd(c, SE_GENI_TX_FIFO_STATUS));
    wr(c, SE_GENI_M_CMD_CTRL_REG, 1u << 2);
    KeStallExecutionProcessor(100);
    wr(c, SE_GENI_M_IRQ_CLEAR, 0xFFFFFFFF);
    return STATUS_IO_TIMEOUT;
}

/* ---------------- Novatek SPI protocol (pipa-mainline nt36xxx.c) ---------------- */
static NTSTATUS NvtSetPage(PDEV_CTX c, ULONG addr)
{
    UCHAR tx[3] = { 0xFF | 0x80, (UCHAR)((addr >> 15) & 0xFF), (UCHAR)((addr >> 7) & 0xFF) };
    return GeniXfer(c, tx, NULL, 3);
}
/* write n bytes at the current page, offset (addr & 0x7F) */
static NTSTATUS NvtWriteRaw(PDEV_CTX c, ULONG addr, const UCHAR *d, ULONG n, UCHAR *scratch)
{
    scratch[0] = (UCHAR)((addr & 0x7F) | 0x80);
    RtlCopyMemory(scratch + 1, d, n);
    return GeniXfer(c, scratch, NULL, n + 1);
}
static NTSTATUS NvtWriteAddr(PDEV_CTX c, ULONG addr, UCHAR v)
{
    UCHAR s[2]; NTSTATUS st = NvtSetPage(c, addr);
    return NT_SUCCESS(st) ? NvtWriteRaw(c, addr, &v, 1, s) : st;
}
/* read n bytes at the current page: cmd, dummy, data */
static NTSTATUS NvtReadRaw(PDEV_CTX c, ULONG addr, UCHAR *out, ULONG n)
{
    UCHAR tx[MAX_RD + 2] = { 0 }, rx[MAX_RD + 2] = { 0 }; NTSTATUS st;
    if (n > MAX_RD) return STATUS_INVALID_PARAMETER;
    tx[0] = (UCHAR)(addr & 0x7F);
    st = GeniXfer(c, tx, rx, n + 2);
    if (NT_SUCCESS(st)) RtlCopyMemory(out, rx + 2, n);
    return st;
}
static NTSTATUS NvtRead(PDEV_CTX c, ULONG addr, UCHAR *out, ULONG n)
{
    NTSTATUS st = NvtSetPage(c, addr);
    return NT_SUCCESS(st) ? NvtReadRaw(c, addr, out, n) : st;
}

/* NT36532 cascade map + hw info (nt36xxx_mem_map.h) */
#define SWRST_N8_ADDR        0x03F0FE      /* pipa DT novatek,swrst-n8-addr */
#define SWRST_SIF_ADDR       0x1FB43E
#define EVENT_BUF_ADDR       0x125800
#define EV_HOST_CMD          0x50
#define EV_RESET_COMPLETE    0x60
#define EV_FWINFO            0x78
#define BOOT_RDY_ADDR        0x1FB50D
#define TX_AUTO_COPY_EN      0x1FC925
#define ILM_LENGTH_ADDR      0x1FB518
#define DLM_LENGTH_ADDR      0x1FB530
#define ILM_DES_ADDR         0x1FB528
#define DLM_DES_ADDR         0x1FB52C
#define G_ILM_CHECKSUM_ADDR  0x1FB500
#define G_DLM_CHECKSUM_ADDR  0x1FB504
#define R_ILM_CHECKSUM_ADDR  0x1FB520
#define R_DLM_CHECKSUM_ADDR  0x1FB524
#define BLD_ILM_DLM_CRC_ADDR 0x1FB533
#define RESET_STATE_INIT     0xA0
#define RESET_STATE_REK      0xA1
#define RESET_STATE_MAX      0xAF

typedef struct { ULONG bin, sram, size, crc; } BINMAP;
#define MAX_PART 32

static ULONG W32(const UCHAR *p) { return p[0] | (p[1] << 8) | (p[2] << 16) | ((ULONG)p[3] << 24); }

/* nvt_bin_header_parser (hw_crc variant) */
static ULONG ParseHeader(const UCHAR *fw, ULONG fwsize, BINMAP *m, BOOLEAN *cascade)
{
    ULONG end = W32(fw), pos, info = 0, ovly = 0, parts, list, ilmdlm = 2;
    BOOLEAN findHdr = FALSE;
    *cascade = (fw[0x20] & 0x02) ? TRUE : FALSE;
    if (*cascade) { for (pos = 0x30; pos < end / 2; pos += 0x10) info++; info++; }
    else { for (pos = 0x30; pos < end; pos += 0x10) info++; }
    if (fw[0x28] & 0x10) ovly = fw[0x28] & 0x0F;
    parts = ilmdlm + ovly + info;
    LOG("fw header: end=0x%lX cascade=%d info=%lu ovly=%lu partitions=%lu", end, *cascade, info, ovly, parts);
    if (parts > MAX_PART) return 0;
    for (list = 0; list < parts; list++) {
        if (list < ilmdlm) {
            m[list].bin = W32(&fw[list * 12]); m[list].sram = W32(&fw[4 + list * 12]);
            m[list].size = W32(&fw[8 + list * 12]); m[list].crc = W32(&fw[0x18 + list * 4]);
        } else if (list < ilmdlm + info) {
            if (!findHdr) pos = 0x30 + 0x10 * (list - ilmdlm);
            else if (*cascade) pos = end - 0x10;
            m[list].sram = W32(&fw[pos]); m[list].size = W32(&fw[pos + 4]);
            m[list].bin = W32(&fw[pos + 8]); m[list].crc = W32(&fw[pos + 12]);
            if (m[list].bin < end && m[list].size != 0) findHdr = TRUE;
        } else {
            pos = m[1].bin + 0x10 * (list - ilmdlm - info);
            m[list].sram = W32(&fw[pos]); m[list].size = W32(&fw[pos + 4]);
            m[list].bin = W32(&fw[pos + 8]); m[list].crc = W32(&fw[pos + 12]);
        }
        if (m[list].bin + m[list].size > fwsize) { LOG("partition %lu out of range", list); return 0; }
    }
    return parts;
}

static VOID SetCrcBank(PDEV_CTX c, ULONG des, ULONG sram, ULONG lenA, ULONG size, ULONG gck, ULONG crc)
{
    UCHAR s[8], d[4];
    NvtSetPage(c, des);
    d[0] = (UCHAR)sram; d[1] = (UCHAR)(sram >> 8); d[2] = (UCHAR)(sram >> 16); NvtWriteRaw(c, des, d, 3, s);
    d[0] = (UCHAR)size; d[1] = (UCHAR)(size >> 8); d[2] = (UCHAR)(size >> 16); NvtWriteRaw(c, lenA, d, 3, s);
    d[0] = (UCHAR)crc; d[1] = (UCHAR)(crc >> 8); d[2] = (UCHAR)(crc >> 16); d[3] = (UCHAR)(crc >> 24); NvtWriteRaw(c, gck, d, 4, s);
}

static NTSTATUS WriteSram(PDEV_CTX c, const UCHAR *fw, ULONG sram, ULONG size, ULONG bin, UCHAR *scratch)
{
    NTSTATUS st = STATUS_SUCCESS;
    while (size) {
        ULONG n = size < NVT_CHUNK ? size : NVT_CHUNK;
        st = NvtSetPage(c, sram);
        if (NT_SUCCESS(st)) st = NvtWriteRaw(c, sram, fw + bin, n, scratch);
        if (!NT_SUCCESS(st)) return st;
        sram += n; bin += n; size -= n;
    }
    return st;
}

static NTSTATUS CheckResetState(PDEV_CTX c, UCHAR want, ULONG tries)
{
    UCHAR b[6]; ULONG i;
    for (i = 0; i < tries; i++) {
        NvtRead(c, EVENT_BUF_ADDR | EV_RESET_COMPLETE, b, 5);
        if (b[0] >= want && b[0] <= RESET_STATE_MAX) { LOG("reset state 0x%02X (want >= 0x%02X) after %lu", b[0], want, i); return STATUS_SUCCESS; }
        KeStallExecutionProcessor(10000);
    }
    LOG("reset state timeout: %02X %02X %02X %02X %02X (want 0x%02X)", b[0], b[1], b[2], b[3], b[4], want);
    return STATUS_IO_TIMEOUT;
}

/* nvt_download_firmware_hw_crc (cascade) */
static NTSTATUS Download(PDEV_CTX c, const UCHAR *fw, ULONG fwsize)
{
    BINMAP m[MAX_PART] = { 0 }; BOOLEAN casc; ULONG parts, i, tries; NTSTATUS st = STATUS_UNSUCCESSFUL;
    UCHAR *scratch; UCHAR b[8];
    LARGE_INTEGER t0, t1, f;
    parts = ParseHeader(fw, fwsize, m, &casc);
    if (!parts) return STATUS_INVALID_IMAGE_FORMAT;
    scratch = (UCHAR *)ExAllocatePool2(POOL_FLAG_NON_PAGED, NVT_CHUNK + 8, 'TN36');
    if (!scratch) return STATUS_INSUFFICIENT_RESOURCES;
    for (tries = 0; tries < 3; tries++) {
        t0 = KeQueryPerformanceCounter(&f);
        NvtWriteAddr(c, 0x7FFF80, 0x5A);               /* eng reset: needed to revive a crashed cascade chip */
        KeStallExecutionProcessor(1000);
        NvtWriteAddr(c, SWRST_N8_ADDR, 0x69);          /* bootloader reset */
        NvtWriteAddr(c, SWRST_SIF_ADDR, 0x69);   /* reset address used by the vendor/XNU path on NT36532 */
        KeStallExecutionProcessor(35000);
        SetCrcBank(c, ILM_DES_ADDR, m[0].sram, ILM_LENGTH_ADDR, m[0].size, G_ILM_CHECKSUM_ADDR, m[0].crc);
        SetCrcBank(c, DLM_DES_ADDR, m[1].sram, DLM_LENGTH_ADDR, m[1].size, G_DLM_CHECKSUM_ADDR, m[1].crc);
        if (casc) NvtWriteAddr(c, TX_AUTO_COPY_EN, 0x56); /* CHECK_TX_AUTO_COPY_EN */
        for (i = 0, st = STATUS_SUCCESS; i < parts && NT_SUCCESS(st); i++)
            if (m[i].size) st = WriteSram(c, fw, m[i].sram, m[i].size + 1, m[i].bin, scratch);
        if (!NT_SUCCESS(st)) { g_d[19] = 0x10000000u | (ULONG)(st & 0xFFFF); LOG("write firmware failed %08X", st); continue; }
        if (casc) {
            for (i = 0; i < 200; i++) { NvtRead(c, TX_AUTO_COPY_EN, b, 1); if (b[0] == 0) break; KeStallExecutionProcessor(1000); }
            LOG("auto copy wait i=%lu val=%02X", i, b[0]);
        }
        /* nvt_fw_crc_enable + nvt_boot_ready */
        NvtSetPage(c, EVENT_BUF_ADDR);
        b[0] = 0x00; NvtWriteRaw(c, EV_RESET_COMPLETE, b, 1, scratch);
        b[0] = 0xAE; NvtWriteRaw(c, EV_HOST_CMD, b, 1, scratch);
        NvtWriteAddr(c, BOOT_RDY_ADDR, 1);
        KeStallExecutionProcessor(5000);
        t1 = KeQueryPerformanceCounter(NULL);
        LOG("download pass %lu took %lu ms", tries, (ULONG)((t1.QuadPart - t0.QuadPart) * 1000 / f.QuadPart));
        st = CheckResetState(c, RESET_STATE_INIT, 30);
        {
            UCHAR q[6] = { 0 }, k[2] = { 0 };
            NvtRead(c, EVENT_BUF_ADDR | EV_RESET_COMPLETE, q, 5); NvtRead(c, BLD_ILM_DLM_CRC_ADDR, k, 1);
            g_d[18] = (ULONG)q[0] | ((ULONG)q[1] << 8) | ((ULONG)k[0] << 16) | (tries << 24);
        }
        if (NT_SUCCESS(st)) break;
        {   /* nvt_read_bld_hw_crc */
            UCHAR g[4], r[4];
            NvtRead(c, BLD_ILM_DLM_CRC_ADDR, b, 1);
            NvtRead(c, G_ILM_CHECKSUM_ADDR, g, 4); NvtRead(c, R_ILM_CHECKSUM_ADDR, r, 4);
            LOG("crc flag=%02X ilm bin=%08lX golden=%08lX result=%08lX", b[0], m[0].crc, W32(g), W32(r));
            NvtRead(c, G_DLM_CHECKSUM_ADDR, g, 4); NvtRead(c, R_DLM_CHECKSUM_ADDR, r, 4);
            LOG("dlm bin=%08lX golden=%08lX result=%08lX", m[1].crc, W32(g), W32(r));
        }
    }
    ExFreePool(scratch);
    return st;
}

static NTSTATUS LoadFile(PCWSTR path, UCHAR **buf, ULONG *len)
{
    UNICODE_STRING us; OBJECT_ATTRIBUTES oa; IO_STATUS_BLOCK io; HANDLE h; NTSTATUS st;
    FILE_STANDARD_INFORMATION fsi;
    RtlInitUnicodeString(&us, path);
    InitializeObjectAttributes(&oa, &us, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    st = ZwCreateFile(&h, GENERIC_READ | SYNCHRONIZE, &oa, &io, NULL, FILE_ATTRIBUTE_NORMAL, FILE_SHARE_READ,
                      FILE_OPEN, FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE, NULL, 0);
    if (!NT_SUCCESS(st)) return st;
    st = ZwQueryInformationFile(h, &io, &fsi, sizeof(fsi), FileStandardInformation);
    if (NT_SUCCESS(st) && (fsi.EndOfFile.QuadPart < 0x1000 || fsi.EndOfFile.QuadPart > 0x100000)) st = STATUS_INVALID_IMAGE_FORMAT;
    if (NT_SUCCESS(st)) {
        *len = fsi.EndOfFile.LowPart;
        *buf = (UCHAR *)ExAllocatePool2(POOL_FLAG_PAGED, *len, 'WF36');
        if (!*buf) st = STATUS_INSUFFICIENT_RESOURCES;
        else {
            st = ZwReadFile(h, NULL, NULL, NULL, &io, *buf, *len, NULL, NULL);
            if (!NT_SUCCESS(st)) { ExFreePool(*buf); *buf = NULL; }
        }
    }
    ZwClose(h);
    return st;
}

/* Status readout: Services\nt36532spi\Diag, value S (REG_BINARY, 20 ULONGs), written about once a second.
 * 0 d0entries 1 geni status 2 chip id 3 fwOk 4 D0 exits 5 polls 6 reads ok 7 read fails 8 last fail status
 * 9 reports with contacts 10 delivered 11 not delivered 12 watchdog state bytes 13 reloads
 * 14 event bytes 0..3 15 polling 16 event bytes 4..7 17 HID read requests */
static VOID NtDiagFlush(PDEV_CTX c)
{
    g_d[3] = c->fwOk; g_d[15] = c->polling;
    if (KeGetCurrentIrql() != PASSIVE_LEVEL) return;
    RtlCreateRegistryKey(RTL_REGISTRY_SERVICES, L"nt36532spi\\Diag");
    RtlWriteRegistryValue(RTL_REGISTRY_SERVICES, L"nt36532spi\\Diag", L"S", REG_BINARY, g_d, sizeof(g_d));
}

/* event buffer: 1 + 6*10 fingers (+pressure at 1+98+i), pen 14 bytes after 65 */
#define POINT_DATA_LEN 65
#define PEN_DATA_LEN   14

/* ---------------- HID multi-touch (mshidkmdf shim; we are its lower filter) ----------------
 * Parallel-mode touch screen: 10 contacts per report. Coordinates are the controller's native
 * portrait space (x 0..17999, y 0..28799 = 1800x2880 * 10). Panel ~14.8 x 23.7 cm. */
#define MAX_CONTACTS 10
#define RID_TOUCH    1
#define RID_MAXCOUNT 2
#define LX 17999
#define LY 28799
#define PX 1480     /* 0.01 cm */
#define PY 2370
#pragma pack(push, 1)
typedef struct { UCHAR rid; CONTACT c[MAX_CONTACTS]; USHORT scan; UCHAR count; } TOUCH_REPORT;
#pragma pack(pop)

#define FINGER_COLL \
    0x05,0x0D, 0x09,0x22, 0xA1,0x02, \
      0x09,0x42, 0x15,0x00, 0x25,0x01, 0x75,0x01, 0x95,0x01, 0x81,0x02, \
      0x95,0x07, 0x81,0x03, \
      0x09,0x51, 0x75,0x08, 0x95,0x01, 0x25,0x0F, 0x81,0x02, \
      0x05,0x01, 0x75,0x10, 0x55,0x0E, 0x65,0x11, \
      0x09,0x30, 0x26,(LX & 0xFF),(LX >> 8), 0x46,(PX & 0xFF),(PX >> 8), 0x81,0x02, \
      0x09,0x31, 0x26,(LY & 0xFF),(LY >> 8), 0x46,(PY & 0xFF),(PY >> 8), 0x81,0x02, \
      0x55,0x00, 0x65,0x00, 0x35,0x00, 0x45,0x00, \
    0xC0
static const UCHAR g_ReportDesc[] = {
    0x05,0x0D, 0x09,0x04, 0xA1,0x01, 0x85,RID_TOUCH,
    FINGER_COLL, FINGER_COLL, FINGER_COLL, FINGER_COLL, FINGER_COLL,
    FINGER_COLL, FINGER_COLL, FINGER_COLL, FINGER_COLL, FINGER_COLL,
    0x05,0x0D, 0x55,0x0C, 0x66,0x01,0x10, 0x47,0xFF,0xFF,0x00,0x00, 0x27,0xFF,0xFF,0x00,0x00,
    0x75,0x10, 0x95,0x01, 0x09,0x56, 0x81,0x02,                     /* scan time (100 us) */
    0x55,0x00, 0x66,0x00,0x00, 0x45,0x00,
    0x09,0x54, 0x15,0x00, 0x25,0x7F, 0x75,0x08, 0x95,0x01, 0x81,0x02, /* contact count */
    0x85,RID_MAXCOUNT, 0x09,0x55, 0x25,MAX_CONTACTS, 0x75,0x08, 0x95,0x01, 0xB1,0x02, /* contact count max */
    0xC0
};
static const HID_DESCRIPTOR g_HidDesc = {
    sizeof(HID_DESCRIPTOR), 0x21, 0x0100, 0x00, 0x01, { 0x22, sizeof(g_ReportDesc) }
};

static NTSTATUS CopyOut(WDFREQUEST r, const VOID *src, size_t len)
{
    WDFMEMORY m; size_t cap; NTSTATUS st = WdfRequestRetrieveOutputMemory(r, &m);
    if (!NT_SUCCESS(st)) return st;
    WdfMemoryGetBuffer(m, &cap);
    if (cap < len) return STATUS_INVALID_BUFFER_SIZE;
    st = WdfMemoryCopyFromBuffer(m, 0, (PVOID)src, len);
    if (NT_SUCCESS(st)) WdfRequestSetInformation(r, len);
    return st;
}

VOID NtIoctl(WDFQUEUE q, WDFREQUEST r, size_t outLen, size_t inLen, ULONG code)
{
    PDEV_CTX c = GetCtx(WdfIoQueueGetDevice(q)); NTSTATUS st = STATUS_NOT_SUPPORTED;
    UNREFERENCED_PARAMETER(outLen); UNREFERENCED_PARAMETER(inLen);
    switch (code) {
    case IOCTL_HID_GET_DEVICE_DESCRIPTOR: st = CopyOut(r, &g_HidDesc, sizeof(g_HidDesc)); break;
    case IOCTL_HID_GET_REPORT_DESCRIPTOR: st = CopyOut(r, g_ReportDesc, sizeof(g_ReportDesc)); break;
    case IOCTL_HID_GET_DEVICE_ATTRIBUTES: {
        HID_DEVICE_ATTRIBUTES a = { sizeof(a), 0x0603 /* Novatek */, 0x6532, 0x0001 };
        st = CopyOut(r, &a, sizeof(a)); break; }
    case IOCTL_HID_READ_REPORT:
        g_d[17]++;
        st = WdfRequestForwardToIoQueue(r, c->readQ);
        if (NT_SUCCESS(st)) return;
        break;
    case IOCTL_HID_GET_FEATURE: {
        /* via mshidkmdf this arrives METHOD_OUT_DIRECT with no input buffer: the caller puts the
         * report ID in byte 0 of the output buffer (HidD_GetFeature convention). */
        WDFMEMORY om; UCHAR *ob; size_t ol;
        st = WdfRequestRetrieveOutputMemory(r, &om);
        if (NT_SUCCESS(st)) {
            ob = (UCHAR *)WdfMemoryGetBuffer(om, &ol);
            if (ol >= 2 && ob[0] == RID_MAXCOUNT) { ob[1] = MAX_CONTACTS; WdfRequestSetInformation(r, 2); st = STATUS_SUCCESS; }
            else st = STATUS_INVALID_PARAMETER;
        }
        break; }
    case IOCTL_HID_GET_STRING: {
        static const WCHAR name[] = L"pipa Touch Screen (NT36532)";
        st = CopyOut(r, name, sizeof(name));
        break; }
    case IOCTL_HID_SET_FEATURE:
    case IOCTL_HID_ACTIVATE_DEVICE:
    case IOCTL_HID_DEACTIVATE_DEVICE:
        st = STATUS_SUCCESS; break;
    case IOCTL_HID_SEND_IDLE_NOTIFICATION_REQUEST:
        /* no selective suspend: completing this immediately lets hidclass drop us to Dx,
         * which stopped polling. The controller has no wake source wired up yet. */
        st = STATUS_NOT_SUPPORTED; break;
    default:
        st = STATUS_NOT_SUPPORTED; break;
    }
    WdfRequestComplete(r, st);
}

static BOOLEAN SendReport(PDEV_CTX c, const TOUCH_REPORT *rep)
{
    WDFREQUEST r;
    if (!c->readQ) return FALSE;
    NTSTATUS st;
    if (!NT_SUCCESS(WdfIoQueueRetrieveNextRequest(c->readQ, &r))) return FALSE;   /* nobody reading */
    st = CopyOut(r, rep, sizeof(*rep));
    if (!NT_SUCCESS(st)) LOG("report delivery failed %08X", st);
    WdfRequestComplete(r, st);
    return NT_SUCCESS(st);
}

VOID NtPoll(WDFTIMER t)
{
    UNREFERENCED_PARAMETER(t);   /* unused since 18 Dec (poll thread) */
}

/* pipa (18 Dec): contact tracking.
 * - a contact missing from ONE read is kept (last position, tip=1): one dropped frame no longer
 *   ends a drag; missing twice -> lifted (tip=0) at its LAST position (was: all-up at x=y=0, and a
 *   single finger leaving a multi-finger touch was never reported up)
 * - a report hidclass had no read pending for is not lost: lifts stay queued until delivered */
static VOID NtLoadTouchFw(PDEV_CTX c);
static LONG NtPollOnce(PDEV_CTX c)
{
    UCHAR d[POINT_DATA_LEN + PEN_DATA_LEN + 1] = { 0 };
    TOUCH_REPORT rep;
    CONTACT cur[MAX_CONTACTS], keep[MAX_CONTACTS];
    UCHAR keepMiss[MAX_CONTACTS];
    ULONG i, j, n = 0, nk = 0, out = 0;
    static ULONG rdfail;
    NTSTATUS rs;
    if (!c->se) return -1;
    if (!c->fwOk) {                 /* a failed download is retried every 5 s */
        if (KeQueryInterruptTime() - c->wdtLast > 50000000ULL) {
            g_d[13]++; NtLoadTouchFw(c); c->wdtLast = KeQueryInterruptTime(); NtDiagFlush(c);
        }
        return 0;
    }
    g_d[5]++;
    rs = NvtRead(c, EVENT_BUF_ADDR, d, POINT_DATA_LEN + PEN_DATA_LEN);
    if (NT_SUCCESS(rs)) { g_d[6]++; RtlCopyMemory(&g_d[14], d, 4); RtlCopyMemory(&g_d[16], d + 4, 4); }
    else { g_d[7]++; g_d[8] = (ULONG)rs; }
    if (!NT_SUCCESS(rs)) { if (++rdfail <= 5) LOG("poll: read failed %08X", rs); return (LONG)c->trkN; }
    /* firmware watchdog tripped (Android nvt_wdt_fw_recovery): the event buffer reads all FD or all FE.
     * The chip stays like this until the firmware is downloaded again. */
    /* byte 0 can read FF while the rest is FD (seen 26 Dec after a standby), so start at 1 like Android */
    for (i = 2; i < 6 && d[i] == d[1]; i++) ;
    if (i == 6 && (d[1] == 0xFD || d[1] == 0xFE)) {
        if (++c->wdtCnt >= 3 && KeQueryInterruptTime() - c->wdtLast > 20000000ULL) {
            c->wdtCnt = 0; g_d[13]++;
            LOG("firmware watchdog (%02X), reloading", d[1]);
            NtLoadTouchFw(c);
            c->wdtLast = KeQueryInterruptTime();
        }
        return (LONG)c->trkN;
    }
    c->wdtCnt = 0;
    for (i = 0; i < 10 && n < MAX_CONTACTS; i++) {
        ULONG p = 6 * i, id = d[p] >> 3, stt = d[p] & 7;
        if (id == 0 || id > 10) continue;
        if (stt == 1 || stt == 2) {
            ULONG x = (d[p + 1] << 8) | d[p + 2], y = (d[p + 3] << 8) | d[p + 4];
            BOOLEAN dup = FALSE;
            if (x > LX + 200 || y > LY + 200) continue;   /* junk */
            if (x > LX) x = LX;                            /* edge contacts can read 18000/28800: clamp, don't drop */
            if (y > LY) y = LY;
            for (j = 0; j < n; j++) if (cur[j].cid == (UCHAR)(id - 1)) dup = TRUE;
            if (dup) continue;
            cur[n].tip = 1; cur[n].cid = (UCHAR)(id - 1); cur[n].x = (USHORT)x; cur[n].y = (USHORT)y;
            n++;
        }
    }
    RtlZeroMemory(&rep, sizeof(rep));
    rep.rid = RID_TOUCH;
    for (i = 0; i < n; i++) {                 /* present now: tip 1 */
        rep.c[out++] = cur[i];
        keep[nk] = cur[i]; keepMiss[nk] = 0; nk++;
    }
    for (i = 0; i < c->trkN; i++) {           /* tracked but not in this read */
        BOOLEAN seen = FALSE;
        for (j = 0; j < n; j++) if (cur[j].cid == c->trk[i].cid) seen = TRUE;
        if (seen || out >= MAX_CONTACTS) continue;
        if (c->trk[i].tip && c->trkMiss[i] < 1) {   /* first miss: hold it */
            rep.c[out++] = c->trk[i];
            keep[nk] = c->trk[i]; keepMiss[nk] = (UCHAR)(c->trkMiss[i] + 1); nk++;
        } else {                                     /* lifted: tip 0 at the last position */
            rep.c[out] = c->trk[i]; rep.c[out].tip = 0; out++;
            keep[nk] = c->trk[i]; keep[nk].tip = 0; keepMiss[nk] = 0xFF; nk++;   /* until delivered */
        }
    }
    if (out) {
        c->scan = (USHORT)(KeQueryInterruptTime() / 1000u);   /* real time, 100 us units */
        rep.scan = c->scan;
        rep.count = (UCHAR)out;
        BOOLEAN sent = SendReport(c, &rep);
        g_d[9]++; g_d[sent ? 10 : 11]++;
        if (sent) {                           /* delivered: lifted contacts are done */
            for (i = 0, j = 0; i < nk; i++) if (keepMiss[i] != 0xFF) { keep[j] = keep[i]; keepMiss[j] = keepMiss[i]; j++; }
            nk = j;
        }
    }
    for (i = 0; i < nk; i++) { c->trk[i] = keep[i]; c->trkMiss[i] = keepMiss[i]; }
    c->trkN = nk;
    return (LONG)nk;
}

static VOID NtWatchdog(PDEV_CTX c);

/* pipa (26 Dec): with the screen off the chip loses its firmware, and the watchdogs then
 * downloaded it again and again (CPU busy all through standby). Stop touching the chip while the
 * display is off, and check it once when the display is back. */
static const GUID NtConsoleDisplayState = /* GUID_CONSOLE_DISPLAY_STATE */
    { 0x6fe69556, 0x704a, 0x47a0, { 0x8f, 0x24, 0xc2, 0x8d, 0x93, 0x6f, 0xda, 0x47 } };

static NTSTATUS NtDisplayState(LPCGUID guid, PVOID value, ULONG length, PVOID context)
{
    PDEV_CTX c = (PDEV_CTX)context;
    ULONG state;
    UNREFERENCED_PARAMETER(guid);
    if (!value || length < sizeof(ULONG)) return STATUS_SUCCESS;
    state = *(ULONG *)value;                 /* 0 off, 1 on, 2 dimmed */
    if (!state) {
        c->offSince = KeQueryInterruptTime();
        if (!InterlockedExchange(&c->displayOff, 1)) LOG("display off - touch paused (state %lu)", state);
    } else if (InterlockedExchange(&c->displayOff, 0)) {
        InterlockedExchange(&c->resume, 1);
        LOG("display on - touch resumed (state %lu)", state);
    }
    KeSetEvent(&c->wake, 0, FALSE);
    return STATUS_SUCCESS;
}

static ULONG NtSleepDelay(VOID)
{
    RTL_QUERY_REGISTRY_TABLE q[2] = { 0 }; ULONG v = 0, def = 0;
    q[0].Flags = RTL_QUERY_REGISTRY_DIRECT | RTL_QUERY_REGISTRY_TYPECHECK; q[0].Name = L"SleepAfterSec";
    q[0].EntryContext = &v; q[0].DefaultType = (REG_DWORD << RTL_QUERY_REGISTRY_TYPECHECK_SHIFT) | REG_DWORD;
    q[0].DefaultData = &def; q[0].DefaultLength = 4;
    if (!NT_SUCCESS(RtlQueryRegistryValues(RTL_REGISTRY_SERVICES, L"nt36532spi\\Parameters", q, NULL, NULL))) return 0;
    return v;
}
/* Poll thread, pollLock held, display off. 0 = off (default). */
static VOID NtSleepChip(PDEV_CTX c)
{
    UCHAR b[6] = { 0 }, cmd = 0x11, s[4];
    LARGE_INTEGER w;
    ULONG sec;
    if (c->slept || !c->fwOk || !c->offSince) return;
    sec = NtSleepDelay();
    if (!sec || KeQueryInterruptTime() - c->offSince < (ULONGLONG)sec * 10000000ULL) return;
    c->slept = 1;
    c->sl[0]++; c->sl[5] = sec;
    NvtRead(c, EVENT_BUF_ADDR | EV_RESET_COMPLETE, b, 5);
    c->sl[1] = (ULONG)b[0] | ((ULONG)b[1] << 8) | ((ULONG)b[2] << 16) | ((ULONG)b[3] << 24);
    NvtSetPage(c, EVENT_BUF_ADDR | EV_HOST_CMD);
    c->sl[2] = (ULONG)NvtWriteRaw(c, EV_HOST_CMD, &cmd, 1, s);
    w.QuadPart = -10000000LL;
    KeDelayExecutionThread(KernelMode, FALSE, &w);
    RtlZeroMemory(b, sizeof(b));
    NvtRead(c, EVENT_BUF_ADDR | EV_RESET_COMPLETE, b, 5);
    c->sl[3] = (ULONG)b[0] | ((ULONG)b[1] << 8) | ((ULONG)b[2] << 16) | ((ULONG)b[3] << 24);
    RtlCreateRegistryKey(RTL_REGISTRY_SERVICES, L"nt36532spi\\Diag");
    RtlWriteRegistryValue(RTL_REGISTRY_SERVICES, L"nt36532spi\\Diag", L"Sleep", REG_BINARY, c->sl, sizeof(c->sl));
}

/* Called by the poll thread with pollLock held, first pass after the display is back. */
static VOID NtResume(PDEV_CTX c)
{
    UCHAR b[6] = { 0 };
    NTSTATUS rs;
    c->trkN = 0; c->dead = 0; c->wdtCnt = 0;
    rs = NvtRead(c, EVENT_BUF_ADDR | EV_RESET_COMPLETE, b, 5);
    if (c->slept) {                          /* only a reset ends the deep sleep: reload always */
        c->slept = 0; c->sl[4]++;
        b[0] = 0;
        RtlWriteRegistryValue(RTL_REGISTRY_SERVICES, L"nt36532spi\\Diag", L"Sleep", REG_BINARY, c->sl, sizeof(c->sl));
    }
    if (!c->fwOk || !NT_SUCCESS(rs) || b[0] < RESET_STATE_INIT || b[0] > RESET_STATE_MAX) {
        LOG("resume: firmware gone (state %02X), reloading", b[0]);
        NtLoadTouchFw(c);
    }
    c->lastCheck = c->wdtLast = KeQueryInterruptTime();
}

EXT_CALLBACK NtHrTimer;
VOID NtHrTimer(PEX_TIMER t, PVOID ctx)
{
    UNREFERENCED_PARAMETER(t);
    KeSetEvent(&((PDEV_CTX)ctx)->wake, 0, FALSE);
}

KSTART_ROUTINE NtPollThread;
VOID NtPollThread(PVOID ctx)
{
    PDEV_CTX c = (PDEV_CTX)ctx;
    LONG n = 0;
    LONGLONG due = 0;                       /* next read while touching, 100 ns units */
    KeSetPriorityThread(KeGetCurrentThread(), LOW_REALTIME_PRIORITY);
    while (!c->stop) {
        LARGE_INTEGER to;
        if (c->polling && !c->displayOff) {
            KeWaitForSingleObject(&c->pollLock, Executive, KernelMode, FALSE, NULL);
            if (c->polling && InterlockedExchange(&c->resume, 0)) NtResume(c);
            if (c->polling) NtWatchdog(c);
            n = c->polling ? NtPollOnce(c) : -1;
            KeReleaseMutex(&c->pollLock, FALSE);
        } else {
            n = -1;
        }
        if (c->stop) break;
        if (n > 0 && c->hrTimer) {          /* touching: fixed 120 Hz cadence to match the panel */
            LONGLONG now = (LONGLONG)KeQueryInterruptTime();
            due += 83333;                   /* from the last deadline, so read time does not add up */
            if (due < now + 20000 || due > now + 83333) due = now + 83333;   /* first touch or overrun */
            ExSetTimer(c->hrTimer, -(due - now), 0, NULL);
            KeWaitForSingleObject(&c->wake, Executive, KernelMode, FALSE, NULL);
        } else if (n >= 0) {                /* idle: 20 ms, normal resolution */
            to.QuadPart = (n > 0) ? -80000LL : -200000LL;
            KeWaitForSingleObject(&c->wake, Executive, KernelMode, FALSE, &to);
        } else if (c->polling && c->displayOff && !c->slept) {
            to.QuadPart = -100000000LL;     /* 10 s: is it time for the chip's deep sleep? */
            KeWaitForSingleObject(&c->wake, Executive, KernelMode, FALSE, &to);
            if (!c->stop) {
                KeWaitForSingleObject(&c->pollLock, Executive, KernelMode, FALSE, NULL);
                if (c->polling && c->displayOff) NtSleepChip(c);
                KeReleaseMutex(&c->pollLock, FALSE);
            }
        } else {                            /* not polling: sleep until D0 entry wakes us */
            KeWaitForSingleObject(&c->wake, Executive, KernelMode, FALSE, NULL);
        }
    }
    PsTerminateSystemThread(STATUS_SUCCESS);
}

static VOID NtThreadStart(PDEV_CTX c)
{
    HANDLE h; NTSTATUS st;
    if (c->thread) return;
    if (!c->hrTimer) {
        c->hrTimer = ExAllocateTimer(NtHrTimer, c, EX_TIMER_HIGH_RESOLUTION);
        if (!c->hrTimer) LOG("high-resolution timer not available - 20 ms polling");
    }
    c->stop = 0;
    st = PsCreateSystemThread(&h, THREAD_ALL_ACCESS, NULL, NULL, NULL, NtPollThread, c);
    if (!NT_SUCCESS(st)) { LOG("poll thread create failed %08X", st); return; }
    ObReferenceObjectByHandle(h, THREAD_ALL_ACCESS, *PsThreadType, KernelMode, (PVOID *)&c->thread, NULL);
    ZwClose(h);
    LOG("poll thread started (120 Hz while touching)");
}

static VOID NtThreadStop(PDEV_CTX c)
{
    if (c->thread) {
        c->stop = 1;
        KeSetEvent(&c->wake, 0, FALSE);
        KeWaitForSingleObject(c->thread, Executive, KernelMode, FALSE, NULL);
        ObDereferenceObject(c->thread);
        c->thread = NULL;
    }
    if (c->hrTimer) { ExDeleteTimer(c->hrTimer, TRUE, TRUE, NULL); c->hrTimer = NULL; }
}

/* stop hardware access: after this returns no poll is running and none starts */
static VOID NtPollQuiesce(PDEV_CTX c)
{
    c->polling = FALSE;
    KeWaitForSingleObject(&c->pollLock, Executive, KernelMode, FALSE, NULL);
    KeReleaseMutex(&c->pollLock, FALSE);
}

static VOID NtLoadTouchFw(PDEV_CTX c)
{
    static const PCWSTR files[] = { L"\\SystemRoot\\System32\\drivers\\nt36532_csot.bin", L"\\SystemRoot\\System32\\drivers\\nt36532_tianma.bin" };
    ULONG i; NTSTATUS st;
    for (i = 0; i < RTL_NUMBER_OF(files) ; i++) {
        UCHAR *fw = NULL; ULONG len = 0;
        st = LoadFile(files[i], &fw, &len);
        LOG("firmware %ws st=%08X len=%lu", files[i], st, len);
        if (!NT_SUCCESS(st)) continue;
        st = Download(c, fw, len);
        ExFreePool(fw);
        LOG("download %ws -> %08X", files[i], st);
        g_d[19] = (ULONG)st;
        if (NT_SUCCESS(st)) { c->fwOk = TRUE; break; }
    }
}

/* pipa (25 Dec): touch died after some time. Once a second, check the firmware is still running
 * (reset state A0..AF); if it is gone twice in a row, download it again. */
static VOID NtWatchdog(PDEV_CTX c)
{
    UCHAR b[6] = { 0 };
    ULONGLONG now = KeQueryInterruptTime();
    if (!c->fwOk || now - c->lastCheck < 10000000ULL) return;
    c->lastCheck = now;
    NtDiagFlush(c);
    NTSTATUS rs = NvtRead(c, EVENT_BUF_ADDR | EV_RESET_COMPLETE, b, 5);
    g_d[12] = (ULONG)b[0] | ((ULONG)b[1] << 8) | ((ULONG)b[2] << 16) | (NT_SUCCESS(rs) ? 0u : 0xFF000000u);
    if (NT_SUCCESS(rs) &&
        b[0] >= RESET_STATE_INIT && b[0] <= RESET_STATE_MAX) { c->dead = 0; return; }
    if (++c->dead < 2) return;
    c->dead = 0;
    g_d[13]++;
    LOG("watchdog: firmware gone (state %02X %02X %02X), reloading", b[0], b[1], b[2]);
    NtLoadTouchFw(c);          /* fwOk stays TRUE, so a failed reload is retried */
    c->lastCheck = KeQueryInterruptTime() + 40000000ULL;   /* at least 5 s before the next check */
}

NTSTATUS DriverEntry(PDRIVER_OBJECT drv, PUNICODE_STRING path)
{
    WDF_DRIVER_CONFIG cfg;
    WDF_DRIVER_CONFIG_INIT(&cfg, NtDeviceAdd);
    return WdfDriverCreate(drv, path, WDF_NO_OBJECT_ATTRIBUTES, &cfg, WDF_NO_HANDLE);
}

NTSTATUS NtDeviceAdd(WDFDRIVER drv, PWDFDEVICE_INIT init)
{
    WDF_PNPPOWER_EVENT_CALLBACKS pnp; WDF_OBJECT_ATTRIBUTES a; WDFDEVICE dev; NTSTATUS st;
    WDF_TIMER_CONFIG tc; WDF_OBJECT_ATTRIBUTES ta;
    UNREFERENCED_PARAMETER(drv);
    WdfFdoInitSetFilter(init);         /* lower filter below mshidkmdf */
    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnp);
    pnp.EvtDevicePrepareHardware = NtPrepare;
    pnp.EvtDeviceReleaseHardware = NtRelease;
    pnp.EvtDeviceD0Entry = NtD0Entry;
    pnp.EvtDeviceD0Exit = NtD0Exit;
    WdfDeviceInitSetPnpPowerEventCallbacks(init, &pnp);
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&a, DEV_CTX);
    st = WdfDeviceCreate(&init, &a, &dev);
    if (!NT_SUCCESS(st)) return st;
    KeInitializeEvent(&GetCtx(dev)->wake, SynchronizationEvent, FALSE);
    KeInitializeMutex(&GetCtx(dev)->pollLock, 0);
    WDF_TIMER_CONFIG_INIT(&tc, NtPoll);   /* passive timers cannot be periodic: one-shot, re-armed in NtPoll */
    tc.AutomaticSerialization = FALSE;
    WDF_OBJECT_ATTRIBUTES_INIT(&ta);
    ta.ParentObject = dev;
    ta.ExecutionLevel = WdfExecutionLevelPassive;
    st = WdfTimerCreate(&tc, &ta, &GetCtx(dev)->poll);
    if (!NT_SUCCESS(st)) LOG("poll timer create failed %08X", st);
    {
        WDF_IO_QUEUE_CONFIG qc; WDFQUEUE q;
        WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&qc, WdfIoQueueDispatchParallel);
        qc.EvtIoInternalDeviceControl = NtIoctl;
        st = WdfIoQueueCreate(dev, &qc, WDF_NO_OBJECT_ATTRIBUTES, &q);
        if (!NT_SUCCESS(st)) { LOG("default queue st=%08X", st); return st; }
        WDF_IO_QUEUE_CONFIG_INIT(&qc, WdfIoQueueDispatchManual);
        qc.PowerManaged = WdfFalse;
        st = WdfIoQueueCreate(dev, &qc, WDF_NO_OBJECT_ATTRIBUTES, &GetCtx(dev)->readQ);
        if (!NT_SUCCESS(st)) { LOG("read queue st=%08X", st); return st; }
    }
    return STATUS_SUCCESS;
}

NTSTATUS NtPrepare(WDFDEVICE dev, WDFCMRESLIST raw, WDFCMRESLIST xl)
{
    PDEV_CTX c = GetCtx(dev); ULONG i;
    UNREFERENCED_PARAMETER(raw);
    for (i = 0; i < WdfCmResourceListGetCount(xl); i++) {
        PCM_PARTIAL_RESOURCE_DESCRIPTOR r = WdfCmResourceListGetDescriptor(xl, i);
        if (r->Type == CmResourceTypeMemory && !c->se) {
            if (r->u.Memory.Start.QuadPart != 0x990000) {   /* only pipa's SE4 - never a Kona MTP DSDT SPI4 */
                LOG("SE mem %I64X is not pipa SE4 (0x990000) - not touching it (old/unpatched DSDT?)", r->u.Memory.Start.QuadPart);
                return STATUS_SUCCESS;
            }
            c->seLen = r->u.Memory.Length;
            c->se = (PUCHAR)MmMapIoSpaceEx(r->u.Memory.Start, c->seLen, PAGE_READWRITE | PAGE_NOCACHE);
            LOG("SE mem %I64X len %lX mapped=%p", r->u.Memory.Start.QuadPart, c->seLen, c->se);
        }
    }
    if (c->se && !c->displayNotify) {
        NTSTATUS st = PoRegisterPowerSettingCallback(WdfDeviceWdmGetDeviceObject(dev), &NtConsoleDisplayState,
                                                     NtDisplayState, c, &c->displayNotify);
        if (!NT_SUCCESS(st)) { c->displayNotify = NULL; LOG("display state callback failed %08X", st); }
    }
    return STATUS_SUCCESS;
}

NTSTATUS NtRelease(WDFDEVICE dev, WDFCMRESLIST xl)
{
    PDEV_CTX c = GetCtx(dev); UNREFERENCED_PARAMETER(xl);
    if (c->displayNotify) { PoUnregisterPowerSettingCallback(c->displayNotify); c->displayNotify = NULL; }
    c->displayOff = 0;
    NtPollQuiesce(c);
    NtThreadStop(c);
    if (c->se) { MmUnmapIoSpace(c->se, c->seLen); c->se = NULL; }
    return STATUS_SUCCESS;
}

NTSTATUS NtD0Exit(WDFDEVICE dev, WDF_POWER_DEVICE_STATE target)
{
    PDEV_CTX c = GetCtx(dev);
    LOG("D0 exit -> D%d (polling stops)", (int)target - 1);
    NtPollQuiesce(c);
    g_d[4]++; NtDiagFlush(c);
    return STATUS_SUCCESS;
}

NTSTATUS NtD0Entry(WDFDEVICE dev, WDF_POWER_DEVICE_STATE prev)
{
    PDEV_CTX c = GetCtx(dev);
    UCHAR b[40]; NTSTATUS st;
    LOG("D0 entry (from D%d)", (int)prev - 1);
    if (!c->se) return STATUS_SUCCESS;
    g_d[0]++;
    st = GeniInit(c); g_d[1] = (ULONG)st; NtDiagFlush(c);
    if (!NT_SUCCESS(st)) return STATUS_SUCCESS;            /* never fail start during bring-up */
    c->inited = TRUE;
    RtlZeroMemory(b, sizeof(b));
    /* a hung chip answers FE FE FE until it is reset: try the bootloader reset, then eng reset first */
    for (ULONG a = 0; a < 6; a++) {
        LARGE_INTEGER w; w.QuadPart = -500000LL;   /* 50 ms */
        if (a) {
            if (a >= 3) { NvtWriteAddr(c, 0x7FFF80, 0x5A); KeDelayExecutionThread(KernelMode, FALSE, &w); }
            NvtWriteAddr(c, SWRST_N8_ADDR, 0x69);
            NvtWriteAddr(c, SWRST_SIF_ADDR, 0x69);   /* reset address used by the vendor/XNU path on NT36532 */
            KeDelayExecutionThread(KernelMode, FALSE, &w);
        }
        RtlZeroMemory(b, sizeof(b));
        st = NvtRead(c, 0x1FB104, b, 7);
        LOG("chip id @1FB104 try %lu st=%08X: %02X %02X %02X %02X %02X %02X %02X", a, st, b[0], b[1], b[2], b[3], b[4], b[5], b[6]);
        g_d[2] = ((ULONG)b[3] << 16) | ((ULONG)b[4] << 8) | b[5]; g_d[18] = a; g_d[19] = (ULONG)b[0] | ((ULONG)b[1] << 8) | ((ULONG)b[2] << 16) | ((ULONG)b[6] << 24);
        NtDiagFlush(c);
        if (b[3] == 0x32 && b[4] == 0x65 && b[5] == 0x03) break;
    }
    if ((b[3] != 0x32 || b[4] != 0x65 || b[5] != 0x03) && b[3] != 0xFD && b[3] != 0xFE) {
        LOG("not an NT36532 - stop"); return STATUS_SUCCESS;   /* FD/FE: crashed firmware, download anyway */
    }

    c->fwOk = FALSE;           /* the chip loses its firmware whenever it is reset or unpowered */
    NtLoadTouchFw(c);
    NtDiagFlush(c);
    if (!c->fwOk) { c->wdtLast = KeQueryInterruptTime(); c->polling = TRUE; NtThreadStart(c); KeSetEvent(&c->wake, 0, FALSE); return STATUS_SUCCESS; }

    CheckResetState(c, RESET_STATE_REK, 50);
    RtlZeroMemory(b, sizeof(b));
    NvtRead(c, EVENT_BUF_ADDR | EV_FWINFO, b, 38);
    c->absX = (USHORT)((b[4] << 8) | b[5]); c->absY = (USHORT)((b[6] << 8) | b[7]);
    LOG("fw info: ver=%02X ~ver=%02X x_num=%u y_num=%u abs_x=%u abs_y=%u buttons=%u cascade=%u",
        b[0], b[1], b[2], b[3], c->absX, c->absY, b[10], b[33] & 1);
    c->lastFingers = 0; c->logBudget = 0; c->trkN = 0;
    c->polling = TRUE;
    NtThreadStart(c);
    KeSetEvent(&c->wake, 0, FALSE);
    LOG("polling started - touch the screen");
    return STATUS_SUCCESS;
}
