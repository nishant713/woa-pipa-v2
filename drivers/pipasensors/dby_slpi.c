/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Xiaomi Pad 5 Pro (elish) ADSP PIL + RPMh + AOSS QMP + SMEM + SMP2P + GLINK + APR (Windows ARM64)
 * Ported from hardware-verified HackiOS elish implementation.
 */
#include "dby_sensors.h"

#define ELISH_SLPI_MEMORY     0x88C00000ULL /* elish pil_slpi_region */
#define ELISH_SLPI_SIZE       0x02F00000u /* pipa: pil_slpi_region 0x88C00000 + 0x2F00000 (stock DTB) */
#define PAS_ADSP            12u

#define SMEM_PHYS           0x80900000ULL
#define SMEM_SIZE           0x00200000u
#define SMEM_US             0u
#define SMEM_ADSP           3u
#define SMEM_GLOBAL         0xFFFEu
#define SMEM_CANARY         0xA5A5u

#define ITEM_SMP2P_OURS         430u
#define ITEM_SMP2P_THEIRS       481u
#define ITEM_GLINK_DESCRIPTOR   478u
#define ITEM_GLINK_OUR_QUEUE    479u
#define ITEM_GLINK_THEIR_QUEUE  480u

#define AOSS_PHYS           0x0C300000ULL
#define AOSS_SIZE           0x00000400u
#define IPCC_PHYS           0x00408000ULL
#define IPCC_SIZE           0x00001000u
#define CMD_DB_PHYS         0x80860000ULL
#define CMD_DB_SIZE         0x00020000u
#define RSC_PHYS            0x18220000ULL
#define RSC_SIZE            0x00010000u
#define SMEM_LOCK_PHYS      0x01F43000ULL
#define SMEM_LOCK_SIZE      0x00001000u

#define IPCC_SEND           0x0Cu
#define IPCC_RECEIVED       0x10u
#define IPCC_ENABLE         0x14u
#define IPCC_DISABLE        0x18u
#define IPCC_CLEAR          0x1Cu
#define IPCC_NOBODY         0xFFFFFFFFu
#define IPCC_AOP            0u
#define IPCC_LPASS          4u
#define IPCC_GLINK          0u
#define IPCC_SMP2P          2u

#define QMP_MAGIC           0x00u
#define QMP_VERSION         0x04u
#define QMP_THEIR_LINK      0x0Cu
#define QMP_THEIR_LINK_ACK  0x10u
#define QMP_THEIR_CHANNEL   0x14u
#define QMP_THEIR_CH_ACK    0x18u
#define QMP_OUR_LINK        0x24u
#define QMP_OUR_LINK_ACK    0x28u
#define QMP_OUR_CHANNEL     0x2Cu
#define QMP_OUR_CH_ACK      0x30u
#define QMP_OUR_BOX_SIZE    0x34u
#define QMP_OUR_BOX         0x38u
#define QMP_MAGIC_VALUE     0x4D41494Cu /* "MAIL" */
#define QMP_UP              0x0000FFFFu
#define QMP_DOWN            0xFFFF0000u
#define QMP_MESSAGE         64u

#define RSC_TCS_BASE        0xD00u
#define RSC_IRQ_STATUS      (RSC_TCS_BASE + 0x04u)
#define RSC_IRQ_CLEAR       (RSC_TCS_BASE + 0x08u)
#define RSC_TCS(n)          (RSC_TCS_BASE + 672u * (n))
#define TCS_WAIT_FOR_DONE   0x10u
#define TCS_CONTROL         0x14u
#define TCS_STATUS          0x18u
#define TCS_ENABLED         0x1Cu
#define TCS_COMMAND(c)      (0x30u + 20u * (c))
#define TCS_ACTIVE_MODE     (1u << 16)
#define TCS_TRIGGER         (1u << 24)
#define MSGID_WRITE_WAITED  (8u | (1u << 8) | (1u << 16))

#define SCM_64              (1ULL << 30)
#define SCM_SIP             (2ULL << 24)
#define SCM_CALL(s, c)      (((u64)(s) << 8) | (c))
#define SCM_PAS_INIT_IMAGE  SCM_CALL(2, 1)
#define SCM_PAS_MEM_SETUP   SCM_CALL(2, 2)
#define SCM_PAS_AUTH_RESET  SCM_CALL(2, 5)
#define SCM_PAS_SHUTDOWN    SCM_CALL(2, 6)
#define SCM_ONE_VALUE       1u
#define SCM_THREE_VALUES    3u
#define SCM_VALUE_AND_BUF   (2u | (2u << 6))
#define SCM_INTERRUPTED     1

#pragma pack(push, 1)
struct cmd_db_slave  { u16 id, header_offset, data_offset, count, version, reserved[3]; };
struct cmd_db_header { u32 version; u8 magic[4]; struct cmd_db_slave slave[8]; u32 checksum, reserved; u8 data[1]; };
struct cmd_db_entry  { char id[8]; u32 priority[2]; u32 address; u16 length, offset; };

struct smem_table_entry { u32 offset, size, flags; u16 host0, host1; u32 cacheline, reserved[7]; };
struct smem_table       { u8 magic[4]; u32 version, count, reserved[5]; };
struct smem_partition   { u8 magic[4]; u16 host0, host1; u32 size, free_uncached, free_cached, reserved[3]; };
struct smem_entry       { u16 canary, item; u32 size; u16 padding_data, padding_header; u32 reserved; };

struct smp2p {
    u32 magic, version;
    u16 local, remote, total, valid;
    u32 flags;
    struct { char name[16]; u32 value; } entry[16];
};

struct elf32_phdr { u32 type, offset, vaddr, paddr, file_size, mem_size, flags, align; };

struct glink_msg { u16 cmd, param1; u32 param2; };

struct apr_header {
    u16 field, size;
    u8  from_service, from_domain;
    u16 from_port;
    u8  to_service, to_domain;
    u16 to_port;
    u32 token, opcode;
};
#pragma pack(pop)

#define SMP2P_MAGIC         0x504D5324u
#define SMP2P_VERSION       1u
#define SMP2P_RESTART_ACKS  1u
#define SMP2P_RESTART_DONE  (1u << 0)
#define SMP2P_RESTART_ACK   (1u << 1)
#define SMP2P_AT_VERSION    4u
#define SMP2P_AT_PROCS      8u
#define SMP2P_AT_COUNTS     12u
#define SMP2P_AT_FLAGS      16u
#define SMP2P_AT_NAME(i)    (20u + 20u * (i))
#define SMP2P_AT_VALUE(i)   (36u + 20u * (i))
#define DSP_FATAL           (1u << 0)
#define DSP_READY           (1u << 1)
#define DSP_HANDOVER        (1u << 2)
#define DSP_STOP_ACK        (1u << 3)
#define DSP_STOP            (1u << 0)

#define GLINK_OUR_TAIL      0u
#define GLINK_OUR_HEAD      4u
#define GLINK_THEIR_TAIL    8u
#define GLINK_THEIR_HEAD    12u
#define GLINK_RESERVE       16u
enum {
    GLINK_VERSION = 0, GLINK_VERSION_ACK = 1, GLINK_OPEN = 2, GLINK_CLOSE = 3,
    GLINK_OPEN_ACK = 4, GLINK_INTENT = 5, GLINK_DONE = 6, GLINK_INTENT_REQ = 7,
    GLINK_INTENT_REQ_ACK = 8, GLINK_DATA = 9, GLINK_CLOSE_ACK = 11,
    GLINK_DATA_MORE = 12, GLINK_READ_NOTIFY = 13, GLINK_DONE_REUSE = 14, GLINK_SIGNALS = 15,
};

#define APR_DOMAIN_ADSP     4u
#define APR_DOMAIN_APPS     5u
#define APR_MSG_TYPE_SEQ    2u
#define APR_HDR_FIELD(t, b) ((u16)(((t) << 8) | (((b) / 4u) << 4)))

static volatile u8 *g_smem, *g_aoss, *g_ipcc, *g_cmd_db, *g_rsc, *g_smem_lock;
static u32 g_our_box, g_our_item;
static BOOLEAN g_dsp_started, g_rails_asked, g_smp2p_agreed, g_smp2p_racks, g_smp2p_racked;
static KMUTEX g_glink_lock, g_apr_lock;
#define LOCK_INIT(m)    KeInitializeMutex(&(m), 0)
#define LOCK_ACQ(m)     KeWaitForSingleObject(&(m), Executive, KernelMode, FALSE, NULL)
#define LOCK_REL(m)     KeReleaseMutex(&(m), FALSE)

typedef struct {
    u32 id, size;
    BOOLEAN there, in_use;
} GLINK_THEIR_INTENT;

typedef struct {
    u32 size, fill;
    u8 *data;
} GLINK_OUR_INTENT;

typedef struct {
    const char *name;
    u32 ours, theirs;
    BOOLEAN asked, acked, open, req_ans, req_ok;
    GLINK_THEIR_INTENT their_intents[64];
    GLINK_OUR_INTENT   our_intents[24];
    u32 our_intent_count;
} GLINK_CHAN;

static struct {
    u32 desc, ours, ours_sz, theirs, theirs_sz;
    BOOLEAN up, broken, agreed;
    u32 features;
    GLINK_CHAN apr_ch;
    GLINK_CHAN frpc_ch;
} g_glink;

static ELISH_APR_EVENT_FN g_apr_events;
static volatile LONG g_apr_answer_ready;
static u32 g_apr_waited_token, g_apr_next_token = 1;
static ELISH_APR_ANSWER g_apr_answer;

#ifdef _MSC_VER
extern void elish_smc_raw(u64 *regs);
#endif

static s32 smc_call(u64 fn, u32 arginfo, u64 a1, u64 a2, u64 a3, u64 *ans)
{
    u64 func = fn | SCM_64 | SCM_SIP;
    u64 session = 0;
    for (u32 i = 0; i < 2000; i++) {
#ifdef _MSC_VER
        u64 r[8];
        r[0] = (i == 0) ? func : (u64)SCM_INTERRUPTED;
        r[1] = (i == 0) ? (u64)arginfo : 0;
        r[2] = (i == 0) ? a1 : 0;
        r[3] = (i == 0) ? a2 : 0;
        r[4] = (i == 0) ? a3 : 0;
        r[5] = 0;
        r[6] = session;
        r[7] = 0;
        elish_smc_raw(r);
        u64 x0 = r[0], x1 = r[1], x6 = r[6];
#else
        register u64 x0 __asm__("x0") = (i == 0) ? func : (u64)SCM_INTERRUPTED;
        register u64 x1 __asm__("x1") = (i == 0) ? (u64)arginfo : 0;
        register u64 x2 __asm__("x2") = (i == 0) ? a1 : 0;
        register u64 x3 __asm__("x3") = (i == 0) ? a2 : 0;
        register u64 x4 __asm__("x4") = (i == 0) ? a3 : 0;
        register u64 x5 __asm__("x5") = 0;
        register u64 x6 __asm__("x6") = session;
        register u64 x7 __asm__("x7") = 0;
        __asm__ volatile("smc #0"
            : "+r"(x0), "+r"(x1), "+r"(x2), "+r"(x3), "+r"(x4), "+r"(x5), "+r"(x6), "+r"(x7)
            :
            : "x8", "x9", "x10", "x11", "x12", "x13", "x14", "x15", "x16", "x17", "memory");
#endif
        session = x6;
        if ((s64)x0 != SCM_INTERRUPTED) {
            if (ans) *ans = x1;
            if (i > 0) elish_log("slpi: smc 0x%llx finished after %u retries (rc=%d)\n", fn, i, (s32)x0);
            return (s32)x0;
        }
        if (i >= 20) elish_spin_us(500);
    }
    elish_log("slpi: smc 0x%llx TIMED OUT after 2000 SCM_INTERRUPTED retries\n", fn);
    return -2;
}

static BOOLEAN smem_peek(u32 off, void *dst, u32 sz)
{
    if (!g_smem || (u64)off + sz > SMEM_SIZE) return FALSE;
    for (u32 i = 0; i < sz; i++) ((u8 *)dst)[i] = g_smem[off + i];
    return TRUE;
}
static u32  smem_word(u32 off) { return elish_rd32(g_smem, off); }
static void smem_poke(u32 off, u32 val) { elish_wr32(g_smem, off, val); }

static u32 smem_partition(u16 h0, u16 h1, u32 *cl, u32 *psz)
{
    struct smem_table tbl;
    struct smem_table_entry e;
    struct smem_partition hdr;
    if (!smem_peek(SMEM_SIZE - 0x1000, &tbl, sizeof(tbl)) ||
        RtlCompareMemory(tbl.magic, "$TOC", 4) != 4 || tbl.version != 1 || tbl.count > 64)
        return 0;
    for (u32 i = 0; i < tbl.count; i++) {
        if (!smem_peek(SMEM_SIZE - 0x1000 + sizeof(tbl) + i * sizeof(e), &e, sizeof(e)) || !e.offset || !e.size)
            continue;
        if (!((e.host0 == h0 && e.host1 == h1) || (e.host0 == h1 && e.host1 == h0))) continue;
        if ((u64)e.offset + e.size > SMEM_SIZE - 0x1000 || !smem_peek(e.offset, &hdr, sizeof(hdr)) ||
            RtlCompareMemory(hdr.magic, "$PRT", 4) != 4 || hdr.size != e.size) return 0;
        if (cl) *cl = e.cacheline;
        if (psz) *psz = e.size;
        return e.offset;
    }
    return 0;
}

static u32 smem_item(u32 item, u32 *out_sz)
{
    static const u16 hosts[2][2] = { { SMEM_US, SMEM_ADSP }, { SMEM_GLOBAL, SMEM_GLOBAL } };
    for (u32 h = 0; h < 2; h++) {
        u32 cl = 0, psz = 0;
        u32 part = smem_partition(hosts[h][0], hosts[h][1], &cl, &psz);
        struct smem_partition hdr;
        struct smem_entry e;
        if (!part || !smem_peek(part, &hdr, sizeof(hdr)) || hdr.free_uncached > hdr.size || hdr.free_cached > hdr.size)
            continue;
        for (u32 at = sizeof(hdr); at + sizeof(e) <= hdr.free_uncached;) {
            if (!smem_peek(part + at, &e, sizeof(e)) || e.canary != SMEM_CANARY || e.size > hdr.size) break;
            if (e.padding_data > e.size || (u64)at + sizeof(e) + e.padding_header + e.size > hdr.size) break;
            if (e.item == item) {
                if (out_sz) *out_sz = e.size - e.padding_data;
                return part + at + sizeof(e) + e.padding_header;
            }
            at += sizeof(e) + e.padding_header + e.size;
        }
        if (cl && !(cl & (cl - 1))) {
            u32 sb = ((u32)sizeof(e) + cl - 1) & ~(cl - 1);
            for (u32 at = hdr.size - sb; at > hdr.free_cached && at < hdr.size;) {
                if (!smem_peek(part + at, &e, sizeof(e)) || e.canary != SMEM_CANARY || e.size > at || e.padding_data > e.size)
                    break;
                if (e.item == item) {
                    if (out_sz) *out_sz = e.size - e.padding_data;
                    return part + at - e.size;
                }
                if (e.size + sb > at) break;
                at -= e.size + sb;
            }
        }
    }
    return 0;
}

static BOOLEAN smem_make_private(u32 part, u32 item, u32 bytes)
{
    struct smem_partition hdr;
    struct smem_entry e;
    u32 item_sz = (bytes + 7u) & ~7u;
    u32 need_b = (u32)sizeof(e) + item_sz;
    u32 owner = ~0u;
    for (u32 ms = 0; ms <= 1000; ms++) {
        elish_wr32(g_smem_lock, 0, 1u);
        owner = elish_rd32(g_smem_lock, 0);
        if (owner == 1u) break;
        elish_sleep_ms(1);
    }
    if (owner != 1u) return FALSE;
    BOOLEAN ok = FALSE;
    if (smem_peek(part, &hdr, sizeof(hdr)) && hdr.free_uncached <= hdr.free_cached && hdr.free_cached <= hdr.size) {
        u32 at = sizeof(hdr);
        while (at < hdr.free_uncached) {
            if (!smem_peek(part + at, &e, sizeof(e)) || e.canary != SMEM_CANARY || e.size > hdr.size) break;
            if (e.item == item) { ok = TRUE; goto out; }
            at += sizeof(e) + e.padding_header + e.size;
        }
        if (at == hdr.free_uncached && at + need_b <= hdr.free_cached) {
            smem_poke(part + at, SMEM_CANARY | (item << 16));
            smem_poke(part + at + 4, item_sz);
            smem_poke(part + at + 8, item_sz - bytes);
            smem_poke(part + at + 12, 0);
            elish_dsb();
            smem_poke(part + FIELD_OFFSET(struct smem_partition, free_uncached), at + need_b);
            elish_dsb();
            ok = TRUE;
        }
    }
out:
    elish_wr32(g_smem_lock, 0, 0);
    return ok;
}

static BOOLEAN qmp_wait(u32 off, u32 val, u32 ms)
{
    for (u32 i = 0; i < ms * 10; i++) {
        if (elish_rd32(g_aoss, off) == val) return TRUE;
        elish_spin_us(100);
    }
    return elish_rd32(g_aoss, off) == val;
}

static BOOLEAN qmp_send(const char *text)
{
    if (g_our_box == 0) {
        if (elish_rd32(g_aoss, QMP_MAGIC) != QMP_MAGIC_VALUE || elish_rd32(g_aoss, QMP_VERSION) != 1) return FALSE;
        u32 box = elish_rd32(g_aoss, QMP_OUR_BOX), sz = elish_rd32(g_aoss, QMP_OUR_BOX_SIZE);
        if (sz < QMP_MESSAGE + 4 || box < 0x3c || box >= AOSS_SIZE || sz > AOSS_SIZE - box) return FALSE;
        if (!(elish_rd32(g_aoss, QMP_OUR_LINK) == QMP_UP && elish_rd32(g_aoss, QMP_OUR_LINK_ACK) == QMP_UP &&
              elish_rd32(g_aoss, QMP_OUR_CHANNEL) == QMP_UP && elish_rd32(g_aoss, QMP_THEIR_CHANNEL) == QMP_UP &&
              elish_rd32(g_aoss, QMP_OUR_CH_ACK) == QMP_UP)) {
            elish_wr32(g_aoss, QMP_THEIR_LINK_ACK, elish_rd32(g_aoss, QMP_THEIR_LINK));
            elish_wr32(g_aoss, QMP_OUR_LINK, QMP_UP);
            elish_wr32(g_ipcc, IPCC_SEND, (IPCC_AOP << 16) | 0);
            if (!qmp_wait(QMP_OUR_LINK_ACK, QMP_UP, 1000)) return FALSE;
            elish_wr32(g_aoss, QMP_OUR_CHANNEL, QMP_UP);
            elish_wr32(g_ipcc, IPCC_SEND, (IPCC_AOP << 16) | 0);
            if (!qmp_wait(QMP_THEIR_CHANNEL, QMP_UP, 1000)) return FALSE;
            elish_wr32(g_aoss, QMP_THEIR_CH_ACK, QMP_UP);
            elish_wr32(g_ipcc, IPCC_SEND, (IPCC_AOP << 16) | 0);
            if (!qmp_wait(QMP_OUR_CH_ACK, QMP_UP, 1000)) return FALSE;
        }
        g_our_box = box;
    }
    if (elish_rd32(g_aoss, g_our_box) != 0 && !qmp_wait(g_our_box, 0, 500)) return FALSE;
    u32 words[QMP_MESSAGE / 4];
    RtlZeroMemory(words, sizeof(words));
    SIZE_T n = 0;
    while (text[n] && n < QMP_MESSAGE - 1) { ((char *)words)[n] = text[n]; n++; }
    for (u32 i = 0; i < QMP_MESSAGE / 4; i++) elish_wr32(g_aoss, g_our_box + 4 + 4 * i, words[i]);
    elish_wr32(g_aoss, g_our_box, QMP_MESSAGE);
    (void)elish_rd32(g_aoss, g_our_box);
    elish_wr32(g_ipcc, IPCC_SEND, (IPCC_AOP << 16) | 0);
    return qmp_wait(g_our_box, 0, 1000);
}

static int rpmh_rail_pos(const char *name, u32 level, u32 *addr)
{
    const struct cmd_db_header *db = (const struct cmd_db_header *)g_cmd_db;
    if (db->magic[0] != 0xdb || db->magic[1] != 0x30 || db->magic[2] != 0x03 || db->magic[3] != 0x0c) return -1;
    char id[8] = { 0 };
    for (u32 i = 0; i < 8 && name[i]; i++) id[i] = name[i];
    for (u32 s = 0; s < 8; s++) {
        const struct cmd_db_slave *sl = &db->slave[s];
        if (!sl->id || sl->count > 512) continue;
        const struct cmd_db_entry *en = (const struct cmd_db_entry *)(db->data + sl->header_offset);
        for (u32 i = 0; i < sl->count; i++) {
            if (RtlCompareMemory(en[i].id, id, 8) != 8) continue;
            const u8 *d = db->data + sl->data_offset + en[i].offset;
            for (u32 l = 0; l < en[i].length / 2u && l < 16; l++) {
                u32 v = (u32)d[2 * l] | ((u32)d[2 * l + 1] << 8);
                if (v >= level) { *addr = en[i].address; return (int)l; }
            }
            return -1;
        }
    }
    return -1;
}

static BOOLEAN rpmh_rails_raw(u32 level);
/* pipa: the raw RSC DRV2 TCS0 write below is what caused the ~6 min silent SoC resets with audio
 * (12 Dec): the PEP's own RPMh client uses TCS0. LCX/LMX are already on (ADSP/audio runs without
 * this vote), so on pipa this is a logged no-op. */
static BOOLEAN rpmh_rails(u32 level)
{
    elish_log("slpi: rpmh rails level=%u skipped on pipa (no raw TCS0 write)\n", level);
    return TRUE;
}

static BOOLEAN rpmh_rails_raw(u32 level)
{
    static const char *const names[2] = { "lcx.lvl", "lmx.lvl" };
    u32 addrs[2] = { 0, 0 }, vals[2] = { 0, 0 };
    for (u32 r = 0; r < 2; r++) {
        int pos = level ? rpmh_rail_pos(names[r], level, &addrs[r]) : 0;
        if (!level) rpmh_rail_pos(names[r], 0, &addrs[r]);
        if (pos < 0 || !addrs[r]) return FALSE;
        vals[r] = (u32)pos;
    }
    for (u32 w = 0; w < 5000 && !(elish_rd32(g_rsc, RSC_TCS(0) + TCS_STATUS) & 1u); w++) elish_spin_us(100);
    if (!(elish_rd32(g_rsc, RSC_TCS(0) + TCS_STATUS) & 1u)) return FALSE;
    elish_wr32(g_rsc, RSC_IRQ_CLEAR, 1u);
    for (u32 r = 0; r < 2; r++) {
        elish_wr32(g_rsc, RSC_TCS(0) + TCS_COMMAND(r), MSGID_WRITE_WAITED);
        elish_wr32(g_rsc, RSC_TCS(0) + TCS_COMMAND(r) + 4, addrs[r]);
        elish_wr32(g_rsc, RSC_TCS(0) + TCS_COMMAND(r) + 8, vals[r]);
    }
    elish_wr32(g_rsc, RSC_TCS(0) + TCS_WAIT_FOR_DONE, 3u);
    elish_wr32(g_rsc, RSC_TCS(0) + TCS_ENABLED, 3u);
    elish_dsb();
    u32 ctrl = elish_rd32(g_rsc, RSC_TCS(0) + TCS_CONTROL);
    elish_wr32(g_rsc, RSC_TCS(0) + TCS_CONTROL, ctrl & ~TCS_TRIGGER);
    elish_wr32(g_rsc, RSC_TCS(0) + TCS_CONTROL, (ctrl & ~TCS_TRIGGER) | TCS_ACTIVE_MODE);
    elish_wr32(g_rsc, RSC_TCS(0) + TCS_CONTROL, (ctrl & ~TCS_TRIGGER) | TCS_ACTIVE_MODE | TCS_TRIGGER);
    elish_dsb();
    elish_spin_us(50);
    u32 done = 0, irq_done = 0, tcs_idle = 0;
    for (u32 i = 0; i < 2000; i++) {
        irq_done = elish_rd32(g_rsc, RSC_IRQ_STATUS) & 1u;
        tcs_idle = elish_rd32(g_rsc, RSC_TCS(0) + TCS_STATUS) & 1u;
        if (irq_done || tcs_idle) { done = 1u; break; }
        elish_spin_us(50);
    }
    if (irq_done) elish_wr32(g_rsc, RSC_IRQ_CLEAR, 1u);
    elish_wr32(g_rsc, RSC_TCS(0) + TCS_CONTROL, elish_rd32(g_rsc, RSC_TCS(0) + TCS_CONTROL) & ~(TCS_TRIGGER | TCS_ACTIVE_MODE));
    elish_wr32(g_rsc, RSC_TCS(0) + TCS_ENABLED, 0);
    elish_log("slpi: rpmh rails level=%u done=%u\n", level, done);
    return done != 0;
}

static int smp2p_find_entry(const struct smp2p *s, const char *name)
{
    u32 n = s->valid < 16 ? s->valid : 16;
    SIZE_T len = 0; while (name[len]) len++;
    for (u32 i = 0; i < n; i++) {
        if (RtlCompareMemory(s->entry[i].name, name, len) == len &&
            (len == 16 || s->entry[i].name[len] == 0)) return (int)i;
    }
    return -1;
}

static BOOLEAN dsp_words(struct smp2p *out)
{
    u32 sz = 0, at = smem_item(ITEM_SMP2P_THEIRS, &sz);
    return at && sz >= sizeof(*out) && smem_peek(at, out, sizeof(*out)) && out->magic == SMP2P_MAGIC;
}

static u32 dsp_state(const struct smp2p *s)
{
    int idx = smp2p_find_entry(s, "slave-kernel");
    return idx >= 0 ? s->entry[idx].value : 0;
}

static void smp2p_listen(const struct smp2p *theirs)
{
    struct smp2p ours;
    if (!g_our_item || !smem_peek(g_our_item, &ours, sizeof(ours)) || ours.magic != SMP2P_MAGIC) return;
    if (!g_smp2p_agreed) {
        if ((theirs->version & 0xff) != (ours.version & 0xff)) return;
        u32 feat = (ours.version >> 8) & (theirs->version >> 8);
        if (feat != (ours.version >> 8)) smem_poke(g_our_item + SMP2P_AT_VERSION, (feat << 8) | (ours.version & 0xff));
        g_smp2p_racks = (feat & SMP2P_RESTART_ACKS) != 0;
        g_smp2p_agreed = TRUE;
    }
    if (g_smp2p_racks && (((theirs->flags & SMP2P_RESTART_DONE) != 0) != g_smp2p_racked)) {
        g_smp2p_racked = !g_smp2p_racked;
        smem_poke(g_our_item + SMP2P_AT_FLAGS, (ours.flags & ~SMP2P_RESTART_ACK) | (g_smp2p_racked ? SMP2P_RESTART_ACK : 0));
        elish_dsb();
        elish_wr32(g_ipcc, IPCC_SEND, (IPCC_LPASS << 16) | IPCC_SMP2P);
    }
}

static void clear_doorbells(void)
{
    for (u32 i = 0; i < 8; i++) {
        u32 who = elish_rd32(g_ipcc, IPCC_RECEIVED);
        if (who == IPCC_NOBODY || (who >> 16) != IPCC_LPASS) return;
        elish_wr32(g_ipcc, IPCC_CLEAR, who);
    }
}

/* ---- GLINK + APR ---- */
static u32 glink_waiting(void)
{
    u32 h = smem_word(g_glink.desc + GLINK_THEIR_HEAD), t = smem_word(g_glink.desc + GLINK_THEIR_TAIL);
    if (h >= g_glink.theirs_sz || t >= g_glink.theirs_sz) return 0;
    return (h >= t) ? (h - t) : (g_glink.theirs_sz - t + h);
}

static void glink_peek(void *dst, u32 off, u32 cnt)
{
    u32 at = (smem_word(g_glink.desc + GLINK_THEIR_TAIL) + off) % g_glink.theirs_sz;
    for (u32 i = 0; i < cnt; i++) ((u8 *)dst)[i] = g_smem[g_glink.theirs + ((at + i) % g_glink.theirs_sz)];
}

static void glink_adv(u32 cnt)
{
    smem_poke(g_glink.desc + GLINK_THEIR_TAIL, (smem_word(g_glink.desc + GLINK_THEIR_TAIL) + cnt) % g_glink.theirs_sz);
}

static u32 glink_room(void)
{
    u32 h = smem_word(g_glink.desc + GLINK_OUR_HEAD), t = smem_word(g_glink.desc + GLINK_OUR_TAIL);
    if (h >= g_glink.ours_sz || t >= g_glink.ours_sz) return 0;
    u32 r = (t <= h) ? (g_glink.ours_sz - h + t) : (t - h);
    return r < GLINK_RESERVE ? 0 : r - GLINK_RESERVE;
}

static BOOLEAN glink_put(const void *a, u32 alen, const void *b, u32 blen)
{
    u32 len = alen + blen, pad = (len + 7u) & ~7u;
    if (!g_glink.up || glink_room() < pad) return FALSE;
    u32 h = smem_word(g_glink.desc + GLINK_OUR_HEAD);
    volatile u8 *q = g_smem + g_glink.ours;
    for (u32 i = 0; i < pad; i++) {
        q[(h + i) % g_glink.ours_sz] = (i < alen) ? ((const u8 *)a)[i] : (i < len ? ((const u8 *)b)[i - alen] : 0);
    }
    elish_dsb();
    smem_poke(g_glink.desc + GLINK_OUR_HEAD, (h + pad) % g_glink.ours_sz);
    elish_dsb();
    elish_wr32(g_ipcc, IPCC_SEND, (IPCC_LPASS << 16) | IPCC_GLINK);
    return TRUE;
}

static void glink_say(u16 cmd, u16 p1, u32 p2, const void *more, u32 mlen)
{
    struct glink_msg m = { cmd, p1, p2 };
    glink_put(&m, sizeof(m), more, mlen);
}

static BOOLEAN glink_offer(GLINK_CHAN *ch, u32 sz)
{
    u32 i = ch->our_intent_count;
    if (i >= 24 || !sz || sz > 0x10000) return FALSE;
    if (!ch->our_intents[i].data) {
        ch->our_intents[i].data = (u8 *)ExAllocatePool2(POOL_FLAG_NON_PAGED, sz, ELISH_TAG);
        if (!ch->our_intents[i].data) return FALSE;
    }
    ch->our_intents[i].size = sz;
    ch->our_intents[i].fill = 0;
    ch->our_intent_count++;
    u32 w[2] = { sz, ch->our_intent_count };
    glink_say(GLINK_INTENT, (u16)ch->ours, 1, w, sizeof(w));
    return TRUE;
}

static ELISH_QRTR_RX_FN g_qrtr_rx = NULL;
static ELISH_FRPC_RX_FN g_frpc_rx = NULL;
void elish_slpi_set_qrtr_rx(ELISH_QRTR_RX_FN fn) { g_qrtr_rx = fn; }
void elish_slpi_set_fastrpc_rx(ELISH_FRPC_RX_FN fn) { g_frpc_rx = fn; }

static BOOLEAN glink_send_ch(GLINK_CHAN *ch, const void *data, u32 len);
static BOOLEAN glink_send_apr(const void *data, u32 len) { return glink_send_ch(&g_glink.apr_ch, data, len); }
BOOLEAN elish_fastrpc_ready(void) { return g_glink.up && g_glink.frpc_ch.open && !g_glink.broken; }
BOOLEAN elish_fastrpc_send(const void *data, u32 len) { return glink_send_ch(&g_glink.frpc_ch, data, len); }

BOOLEAN elish_qrtr_send(u32 type, u32 src_port, u32 dst_node, u32 dst_port, const void *payload, u32 len)
{
    u32 padded = (len + 3u) & ~3u;
    u32 total = 32u + padded;
    u8 *buf = (u8 *)ExAllocatePool2(POOL_FLAG_NON_PAGED, total, ELISH_TAG);
    if (!buf) return FALSE;
    RtlZeroMemory(buf, total);
    u32 *w = (u32 *)buf;
    w[0] = 1u;        /* QRTR_PROTO_VER_1 */
    w[1] = type;
    w[2] = 1u;        /* src_node = APPS */
    w[3] = src_port;
    w[4] = 0u;        /* confirm_rx */
    w[5] = len;
    w[6] = dst_node;
    w[7] = dst_port;
    if (payload && len) RtlCopyMemory(buf + 32, payload, len);
    BOOLEAN ok = glink_send_apr(buf, total);
    ExFreePoolWithTag(buf, ELISH_TAG);
    return ok;
}

static u32 g_qrtr_data_logs = 0;

static void apr_deliver(const u8 *data, u32 len)
{
    if (len < 32) {
        elish_log("slpi: IPCRTR rx short len=%u\n", len);
        return;
    }
    const u32 *w = (const u32 *)data;
    u32 ver = w[0], type = w[1], snode = w[2], sport = w[3];
    u32 confirm = w[4], sz = w[5], dnode = w[6], dport = w[7];
    if (32u + sz > len) sz = len - 32u;
    if (type == 4 && sz >= 20) { /* QRTR_TYPE_NEW_SERVER */
        u32 cmd = w[8], svc = w[9], inst = w[10], node = w[11], port = w[12];
        elish_log("slpi: QRTR NEW_SERVER cmd=%u svc=0x%x inst=0x%x node=%u port=%u\n",
                cmd, svc, inst, node, port);
    } else if (type == 1) {
        if (g_qrtr_data_logs < 12) {
            g_qrtr_data_logs++;
            elish_log("slpi: QRTR DATA %u:%u -> %u:%u sz=%u cf=%u\n", snode, sport, dnode, dport, sz, confirm);
        }
    } else {
        elish_log("slpi: QRTR ver=%u type=%u %u:%u -> %u:%u sz=%u\n",
                ver, type, snode, sport, dnode, dport, sz);
    }
    /* Note: deliver to QRTR handler AFTER releasing glink lock? No, KMUTEX is re-entrant?
     * Wait: KMUTEX in Windows kernel IS recursive for the same thread! So calling elish_qrtr_send
     * inside g_qrtr_rx while g_glink_lock is held is 100% deadlock-free! */
    if (confirm) {
        u32 rtx[5] = { 7u, dnode, dport, 0u, 0u }; /* QRTR_TYPE_RESUME_TX = 7 */
        elish_qrtr_send(7u, 0xFFFFFFFEu, snode, 0xFFFFFFFEu, rtx, sizeof(rtx));
    }
    if (g_qrtr_rx) {
        g_qrtr_rx(type, snode, sport, dport, data + 32, sz);
    }
}

static void glink_pump_locked(void)
{
    struct glink_msg m;
    u32 words[4];
    char name[33];
    clear_doorbells();
    while (g_glink.up && !g_glink.broken) {
        u32 w = glink_waiting();
        if (w < sizeof(m)) return;
        glink_peek(&m, 0, sizeof(m));
        u64 wide = sizeof(m);
        if (m.cmd == GLINK_OPEN) wide += m.param2;
        else if (m.cmd == GLINK_INTENT) wide += 8ULL * m.param2;
        else if (m.cmd == GLINK_DATA || m.cmd == GLINK_DATA_MORE) {
            if (w < 16) return;
            glink_peek(words, 8, 8);
            wide = 16ULL + words[0];
        }
        wide = (wide + 7ULL) & ~7ULL;
        if (wide > g_glink.theirs_sz - 8) { g_glink.broken = TRUE; return; }
        u32 len = (u32)wide;
        if (w < len) return;

        switch (m.cmd) {
        case GLINK_VERSION:
            elish_log("slpi: GLINK_VERSION v=%u features=0x%x\n", m.param1, m.param2);
            if (m.param1 == 1) g_glink.features &= m.param2;
            glink_adv(len);
            glink_say(GLINK_VERSION_ACK, 1, g_glink.features, NULL, 0);
            break;
        case GLINK_VERSION_ACK:
            glink_adv(len);
            if (m.param1 == 1 && m.param2 == g_glink.features) g_glink.agreed = TRUE;
            else if (m.param1) { g_glink.features &= m.param2; glink_say(GLINK_VERSION, 1, g_glink.features, NULL, 0); }
            break;
        case GLINK_OPEN:
            RtlZeroMemory(name, sizeof(name));
            glink_peek(name, sizeof(m), m.param2 < 32 ? m.param2 : 32);
            glink_adv(len);
            elish_log("slpi: GLINK_OPEN ch='%s' id=%u len=%u\n", name, m.param1, m.param2);
            if (RtlCompareMemory(name, "IPCRTR", 7) == 7) {
                g_glink.apr_ch.theirs = m.param1;
                glink_say(GLINK_OPEN_ACK, (u16)g_glink.apr_ch.theirs, 0, NULL, 0);
                if (!g_glink.apr_ch.asked) {
                    u32 nsz = 7;
                    RtlZeroMemory(name, sizeof(name));
                    RtlCopyMemory(name, "IPCRTR", nsz);
                    glink_say(GLINK_OPEN, (u16)g_glink.apr_ch.ours, nsz, name, (nsz + 7u) & ~7u);
                    g_glink.apr_ch.asked = TRUE;
                }
            } else if (RtlCompareMemory(name, "fastrpcglink-apps-dsp", 22) == 22) {
                g_glink.frpc_ch.theirs = m.param1;
                glink_say(GLINK_OPEN_ACK, (u16)g_glink.frpc_ch.theirs, 0, NULL, 0);
                if (!g_glink.frpc_ch.asked) {
                    u32 nsz = 22;
                    RtlZeroMemory(name, sizeof(name));
                    RtlCopyMemory(name, "fastrpcglink-apps-dsp", nsz);
                    glink_say(GLINK_OPEN, (u16)g_glink.frpc_ch.ours, nsz, name, (nsz + 7u) & ~7u);
                    g_glink.frpc_ch.asked = TRUE;
                }
            }
            break;
        case GLINK_OPEN_ACK:
            glink_adv(len);
            if (m.param1 == g_glink.apr_ch.ours) g_glink.apr_ch.acked = TRUE;
            else if (m.param1 == g_glink.frpc_ch.ours) g_glink.frpc_ch.acked = TRUE;
            break;
        case GLINK_INTENT: {
            GLINK_CHAN *ch = (m.param1 == g_glink.apr_ch.theirs) ? &g_glink.apr_ch :
                             (m.param1 == g_glink.frpc_ch.theirs) ? &g_glink.frpc_ch : NULL;
            if (ch) {
                for (u32 i = 0; i < m.param2; i++) {
                    glink_peek(words, 8 + 8 * i, 8);
                    for (u32 n = 0; n < 64; n++) {
                        if (!ch->their_intents[n].there || ch->their_intents[n].id == words[1]) {
                            ch->their_intents[n].there = TRUE;
                            ch->their_intents[n].in_use = FALSE;
                            ch->their_intents[n].size = words[0];
                            ch->their_intents[n].id = words[1];
                            break;
                        }
                    }
                }
            }
            glink_adv(len);
            break;
        }
        case GLINK_DONE:
        case GLINK_DONE_REUSE: {
            GLINK_CHAN *ch = (m.param1 == g_glink.apr_ch.theirs) ? &g_glink.apr_ch :
                             (m.param1 == g_glink.frpc_ch.theirs) ? &g_glink.frpc_ch : NULL;
            if (ch) {
                for (u32 n = 0; n < 64; n++) {
                    if (ch->their_intents[n].there && ch->their_intents[n].id == m.param2) {
                        ch->their_intents[n].in_use = FALSE;
                        ch->their_intents[n].there = (m.cmd == GLINK_DONE_REUSE);
                    }
                }
            }
            glink_adv(len);
            break;
        }
        case GLINK_INTENT_REQ: {
            glink_adv(len);
            GLINK_CHAN *ch = (m.param1 == g_glink.apr_ch.theirs) ? &g_glink.apr_ch :
                             (m.param1 == g_glink.frpc_ch.theirs) ? &g_glink.frpc_ch : NULL;
            if (ch) {
                BOOLEAN gr = glink_offer(ch, m.param2);
                glink_say(GLINK_INTENT_REQ_ACK, (u16)ch->ours, gr ? 1 : 0, NULL, 0);
            }
            break;
        }
        case GLINK_INTENT_REQ_ACK: {
            glink_adv(len);
            GLINK_CHAN *ch = (m.param1 == g_glink.apr_ch.theirs || m.param1 == g_glink.apr_ch.ours) ? &g_glink.apr_ch :
                             (m.param1 == g_glink.frpc_ch.theirs || m.param1 == g_glink.frpc_ch.ours) ? &g_glink.frpc_ch : NULL;
            if (ch) {
                ch->req_ans = TRUE;
                ch->req_ok = (m.param2 != 0);
            }
            break;
        }
        case GLINK_DATA:
        case GLINK_DATA_MORE: {
            GLINK_CHAN *ch = (m.param1 == g_glink.apr_ch.theirs) ? &g_glink.apr_ch :
                             (m.param1 == g_glink.frpc_ch.theirs) ? &g_glink.frpc_ch : NULL;
            u32 idx = m.param2 - 1;
            if (ch && idx < ch->our_intent_count &&
                words[0] <= ch->our_intents[idx].size - ch->our_intents[idx].fill) {
                glink_peek(ch->our_intents[idx].data + ch->our_intents[idx].fill, 16, words[0]);
                ch->our_intents[idx].fill += words[0];
                glink_adv(len);
                if (words[1] == 0) {
                    u32 total = ch->our_intents[idx].fill;
                    ch->our_intents[idx].fill = 0;
                    if (ch == &g_glink.apr_ch) apr_deliver(ch->our_intents[idx].data, total);
                    else if (g_frpc_rx) g_frpc_rx(ch->our_intents[idx].data, total);
                    glink_say(GLINK_DONE_REUSE, (u16)ch->ours, m.param2, NULL, 0);
                }
            } else {
                elish_log("slpi: GLINK_DATA dropped ch=%u iid=%u w0=%u\n", m.param1, m.param2, words[0]);
                glink_adv(len);
            }
            break;
        }
        case GLINK_READ_NOTIFY:
            glink_adv(len);
            elish_wr32(g_ipcc, IPCC_SEND, (IPCC_LPASS << 16) | IPCC_GLINK);
            break;
        case GLINK_CLOSE:
            glink_adv(len);
            glink_say(GLINK_CLOSE_ACK, m.param1, 0, NULL, 0);
            if (m.param1 == g_glink.apr_ch.theirs) { g_glink.apr_ch.open = FALSE; g_glink.apr_ch.theirs = 0; }
            break;
        default:
            glink_adv(len);
            break;
        }
        if (g_glink.apr_ch.theirs && g_glink.apr_ch.acked && !g_glink.apr_ch.open) {
            g_glink.apr_ch.open = TRUE;
            for (u32 k = 0; k < 8; k++) glink_offer(&g_glink.apr_ch, 0x200);
            for (u32 k = 0; k < 4; k++) glink_offer(&g_glink.apr_ch, 0x1000);
            elish_log("slpi: glink IPCRTR OPEN\n");
        }
        if (g_glink.frpc_ch.theirs && g_glink.frpc_ch.acked && !g_glink.frpc_ch.open) {
            g_glink.frpc_ch.open = TRUE;
            for (u32 k = 0; k < 8; k++) glink_offer(&g_glink.frpc_ch, 0x200);
            elish_log("slpi: glink fastrpcglink-apps-dsp OPEN\n");
        }
    }
}

void elish_slpi_pump(void)
{
    LOCK_ACQ(g_glink_lock);
    glink_pump_locked();
    LOCK_REL(g_glink_lock);
}

void elish_slpi_set_events(ELISH_APR_EVENT_FN fn) { g_apr_events = fn; }

static BOOLEAN glink_send_ch(GLINK_CHAN *ch, const void *data, u32 len)
{
    struct { struct glink_msg m; u32 sz, left; } hdr = { { GLINK_DATA, (u16)ch->ours, 0 }, len, 0 };
    BOOLEAN asked = FALSE;
    LOCK_ACQ(g_glink_lock);
    for (u32 w = 0; w < 5000; w++) {
        glink_pump_locked();
        if (!g_glink.up || !ch->open || g_glink.broken) { LOCK_REL(g_glink_lock); return FALSE; }
        int found = -1;
        BOOLEAN fits = FALSE;
        for (u32 n = 0; n < 64; n++) {
            if (!ch->their_intents[n].there || ch->their_intents[n].size < len) continue;
            fits = TRUE;
            if (!ch->their_intents[n].in_use &&
                (found < 0 || ch->their_intents[n].size < ch->their_intents[found].size))
                found = (int)n;
        }
        if (found >= 0 && glink_room() >= ((len + (u32)sizeof(hdr) + 7u) & ~7u)) {
            ch->their_intents[found].in_use = TRUE;
            hdr.m.param2 = ch->their_intents[found].id;
            glink_put(&hdr, sizeof(hdr), data, len);
            LOCK_REL(g_glink_lock);
            return TRUE;
        }
        if (!fits && !asked) {
            ch->req_ans = FALSE;
            glink_say(GLINK_INTENT_REQ, (u16)ch->ours, len, NULL, 0);
            asked = TRUE;
        }
        LOCK_REL(g_glink_lock);
        elish_sleep_ms(1);
        LOCK_ACQ(g_glink_lock);
    }
    LOCK_REL(g_glink_lock);
    return FALSE;
}

BOOLEAN elish_slpi_apr(u8 svc, u16 port, u32 token, u32 opcode, const void *payload, u32 len, u32 ms, ELISH_APR_ANSWER *ans)
{
    u8 pkt[sizeof(struct apr_header) + 256];
    if (len > 256 || !g_glink.apr_ch.open) return FALSE;
    RtlZeroMemory(pkt, sizeof(pkt));
    struct apr_header *h = (struct apr_header *)pkt;
    h->field = APR_HDR_FIELD(APR_MSG_TYPE_SEQ, sizeof(*h));
    h->size  = (u16)(sizeof(*h) + len);
    h->from_service = svc; h->from_domain = APR_DOMAIN_APPS; h->from_port = port;
    h->to_service   = svc; h->to_domain   = APR_DOMAIN_ADSP; h->to_port   = port;
    h->opcode = opcode;
    if (len) RtlCopyMemory(pkt + sizeof(*h), payload, len);
    if (ms == 0) {
        h->token = token;
        return glink_send_apr(pkt, (u32)sizeof(*h) + len);
    }
    LOCK_ACQ(g_apr_lock);
    if (token == 0) { token = g_apr_next_token++; if (g_apr_next_token >= 0x01000000u) g_apr_next_token = 1; }
    h->token = token;
    InterlockedExchange(&g_apr_answer_ready, 0);
    g_apr_waited_token = token;
    BOOLEAN ok = FALSE;
    if (glink_send_apr(pkt, (u32)sizeof(*h) + len)) {
        for (u32 w = 0; w < ms; w++) {
            elish_slpi_pump();
            if (InterlockedCompareExchange(&g_apr_answer_ready, 0, 1) == 1 && g_apr_answer.token == token) {
                if (ans) *ans = g_apr_answer;
                ok = TRUE;
                break;
            }
            elish_sleep_ms(1);
        }
    }
    g_apr_waited_token = 0;
    LOCK_REL(g_apr_lock);
    return ok;
}

BOOLEAN elish_slpi_start(void)
{
    LOCK_INIT(g_glink_lock);
    LOCK_INIT(g_apr_lock);
    g_smem      = (volatile u8 *)elish_map_io(SMEM_PHYS, SMEM_SIZE, TRUE);
    g_aoss      = (volatile u8 *)elish_map_io(AOSS_PHYS, AOSS_SIZE, FALSE);
    g_ipcc      = (volatile u8 *)elish_map_io(IPCC_PHYS, IPCC_SIZE, FALSE);
    g_cmd_db    = (volatile u8 *)elish_map_io(CMD_DB_PHYS, CMD_DB_SIZE, TRUE);
    g_rsc       = (volatile u8 *)elish_map_io(RSC_PHYS, RSC_SIZE, FALSE);
    g_smem_lock = (volatile u8 *)elish_map_io(SMEM_LOCK_PHYS, SMEM_LOCK_SIZE, FALSE);
    if (!g_smem || !g_aoss || !g_ipcc || !g_cmd_db || !g_rsc || !g_smem_lock) {
        elish_log("slpi: MMIO map failed\n");
        return FALSE;
    }

    elish_log("slpi: MMIO mapped, loading adsp.mdt...\n");
    /* 1. Load adsp.mdt */
    u32 mdt_sz = 0;
    u8 *mdt = elish_load_fw("slpi.mdt", &mdt_sz);
    if (!mdt || mdt_sz < 64 || RtlCompareMemory(mdt, "\x7f""ELF\x01", 5) != 5) {
        elish_log("slpi: failed to load adsp.mdt (sz=%u)\n", mdt_sz);
        elish_free_fw(mdt);
        return FALSE;
    }
    u16 phnum = *(u16 *)(mdt + 44);
    if (52u + 32u * (u32)phnum > mdt_sz) { elish_free_fw(mdt); return FALSE; }
    u32 lowest = 0xFFFFFFFFu;
    u64 highest = 0;
    BOOLEAN reloc = FALSE;
    for (u32 i = 0; i < phnum; i++) {
        struct elf32_phdr ph;
        RtlCopyMemory(&ph, mdt + 52 + 32 * i, sizeof(ph));
        if (ph.type != 1 || ((ph.flags & (7u << 24)) == (2u << 24)) || ph.mem_size == 0) continue;
        if (ph.flags & (1u << 27)) reloc = TRUE;
        if (ph.paddr < lowest) lowest = ph.paddr;
        if ((u64)ph.paddr + ph.mem_size > highest) highest = (u64)ph.paddr + ph.mem_size;
    }
    u32 seg_base = reloc ? lowest : (u32)ELISH_SLPI_MEMORY;
    u32 img_sz = (u32)(((highest - seg_base) + 0xFFFu) & ~0xFFFULL);
    if (img_sz == 0 || img_sz > ELISH_SLPI_SIZE) {
        elish_log("slpi: invalid image span 0x%x\n", img_sz);
        elish_free_fw(mdt);
        return FALSE;
    }

    /* pipa: a device restart (e.g. right after install) finds SLPI still running from the previous
     * instance; its GLINK channels are then already open and the new instance never sees the
     * handshake. Stop it first (PAS_SHUTDOWN is harmless when nothing runs). */
    /* 19 Dec 23:2x: NEVER call PAS_SHUTDOWN when SLPI was not started: at cold boot it hung in TZ
     * -> CLOCK_WATCHDOG_TIMEOUT. Only when SLPI's own SMP2P item shows it booted (READY). */
    {
        struct smp2p tw;
        u32 st = 0;
        BOOLEAN running = dsp_words(&tw) && (((st = dsp_state(&tw)) & DSP_READY) != 0);
        elish_log("slpi: previous SLPI %s (smp2p state 0x%x)\n", running ? "is RUNNING" : "not running", st);
        if (running) {
            /* 20 Dec: a stop + restart inside one boot leaves stale SMP2P/GLINK state in SMEM
             * (DSP_READY at once, garbage GLINK, "timed out waiting for IPCRTR"). Do not touch a
             * running SLPI: sensors come back at the next boot. */
            elish_log("slpi: SLPI already running from an earlier driver instance -> REBOOT needed for sensors\n");
            return FALSE;
        }
    }

    /* 2. PAS INIT_IMAGE + MEM_SETUP */
    PHYSICAL_ADDRESS low = { 0 }, high, bound = { 0 };
    high.QuadPart = 0xFFFFFFFFLL;
    SIZE_T hdr_alloc = (mdt_sz + 0xFFFu) & ~0xFFFu;
    u8 *hdr_page = (u8 *)MmAllocateContiguousMemorySpecifyCache(hdr_alloc, low, high, bound, MmNonCached);
    if (!hdr_page) { elish_free_fw(mdt); return FALSE; }
    RtlZeroMemory(hdr_page, hdr_alloc);
    {
        /* pipa: TZ wants ELF header+phdrs (segment 0) followed directly by the hash segment, as
         * Linux qcom_mdt_read_metadata; the raw .mdt (hash at 0x1000) was rejected for Venus. */
        struct elf32_phdr p0, ph; u32 hi = 0xFFFFFFFFu;
        RtlCopyMemory(&p0, mdt + 52, sizeof(p0));
        for (u32 i = 0; i < phnum; i++) {
            RtlCopyMemory(&ph, mdt + 52 + 32 * i, sizeof(ph));
            if ((ph.flags & (7u << 24)) == (2u << 24)) { hi = i; break; }
        }
        if (hi != 0xFFFFFFFFu) RtlCopyMemory(&ph, mdt + 52 + 32 * hi, sizeof(ph));
        if (hi != 0xFFFFFFFFu && p0.file_size && p0.file_size <= mdt_sz &&
            (u64)ph.offset + ph.file_size <= mdt_sz && p0.file_size + ph.file_size <= hdr_alloc) {
            RtlCopyMemory(hdr_page, mdt, p0.file_size);
            RtlCopyMemory(hdr_page + p0.file_size, mdt + ph.offset, ph.file_size);
            elish_log("slpi: compact metadata hdr %u + hash seg %u (%u bytes)\n", p0.file_size, hi, ph.file_size);
        } else {
            RtlCopyMemory(hdr_page, mdt, mdt_sz);
            elish_log("slpi: raw .mdt metadata\n");
        }
    }
    elish_dsb();
    PHYSICAL_ADDRESS hdr_pa = MmGetPhysicalAddress(hdr_page);
    u64 ans = ~0ULL;
    s32 rc = smc_call(SCM_PAS_INIT_IMAGE, SCM_VALUE_AND_BUF, PAS_ADSP, (u64)hdr_pa.QuadPart, 0, &ans);
    MmFreeContiguousMemorySpecifyCache(hdr_page, hdr_alloc, MmNonCached);
    elish_log("slpi: PAS_INIT_IMAGE rc=%d ans=0x%llx\n", rc, ans);
    if (rc != 0 || ans != 0) { elish_free_fw(mdt); return FALSE; }

    rc = smc_call(SCM_PAS_MEM_SETUP, SCM_THREE_VALUES, PAS_ADSP, ELISH_SLPI_MEMORY, img_sz, &ans);
    elish_log("slpi: PAS_MEM_SETUP rc=%d ans=0x%llx (size=0x%x)\n", rc, ans, img_sz);
    if (rc != 0 || ans != 0) { elish_free_fw(mdt); return FALSE; }

    /* 3. Load ELF segments into 0x88000000 */
    volatile u8 *dsp_mem = (volatile u8 *)elish_map_io(ELISH_SLPI_MEMORY, img_sz, TRUE);
    if (!dsp_mem) { elish_free_fw(mdt); return FALSE; }
    for (u32 i = 0; i < phnum; i++) {
        struct elf32_phdr ph;
        RtlCopyMemory(&ph, mdt + 52 + 32 * i, sizeof(ph));
        if (ph.type != 1 || ((ph.flags & (7u << 24)) == (2u << 24)) || ph.mem_size == 0) continue;
        u32 at = ph.paddr - seg_base;
        if (ph.file_size) {
            char name[16];
            name[0]='s'; name[1]='l'; name[2]='p'; name[3]='i'; name[4]='.'; name[5]='b';
            name[6]=(char)('0' + (i / 10)); name[7]=(char)('0' + (i % 10)); name[8]=0;
            u32 fsz = 0;
            u8 *seg = elish_load_fw(name, &fsz);
            if (!seg || fsz != ph.file_size) {
                elish_log("slpi: failed loading %s (got %u exp %u)\n", name, fsz, ph.file_size);
                elish_free_fw(seg); elish_unmap_io((void *)dsp_mem, img_sz); elish_free_fw(mdt);
                return FALSE;
            }
            RtlCopyMemory((void *)(dsp_mem + at), seg, fsz);
            elish_free_fw(seg);
        }
        if (ph.mem_size > ph.file_size) {
            RtlZeroMemory((void *)(dsp_mem + at + ph.file_size), ph.mem_size - ph.file_size);
        }
    }
    elish_dsb();
    elish_unmap_io((void *)dsp_mem, img_sz);
    elish_free_fw(mdt);
    elish_log("slpi: all ELF segments loaded into 0x88000000\n");

    /* 4. Prepare SMEM SMP2P + GLINK host queue */
    u32 part = smem_partition(SMEM_US, SMEM_ADSP, NULL, NULL);
    if (!part) { elish_log("slpi: no SMEM partition 0-2\n"); return FALSE; }
    u32 sz = 0;
    g_our_item = smem_item(ITEM_SMP2P_OURS, &sz);
    if (!g_our_item) {
        if (!smem_make_private(part, ITEM_SMP2P_OURS, sizeof(struct smp2p))) return FALSE;
        g_our_item = smem_item(ITEM_SMP2P_OURS, &sz);
    }
    if (!g_our_item) return FALSE;
    for (u32 o = 0; o < sizeof(struct smp2p); o += 4) smem_poke(g_our_item + o, 0);
    elish_dsb();
    smem_poke(g_our_item, SMP2P_MAGIC);
    smem_poke(g_our_item + SMP2P_AT_PROCS, SMEM_US | (SMEM_ADSP << 16));
    u32 mkw[4] = { 0 };
    RtlCopyMemory(mkw, "master-kernel", 14);
    for (u32 w = 0; w < 4; w++) smem_poke(g_our_item + SMP2P_AT_NAME(0) + 4 * w, mkw[w]);
    smem_poke(g_our_item + SMP2P_AT_COUNTS, 16u | (1u << 16));
    smem_poke(g_our_item + SMP2P_AT_VERSION, (SMP2P_RESTART_ACKS << 8) | SMP2P_VERSION);
    elish_dsb();
    g_smp2p_agreed = g_smp2p_racks = g_smp2p_racked = FALSE;

    u32 q = smem_item(ITEM_GLINK_OUR_QUEUE, &sz);
    if (!q) {
        if (!smem_make_private(part, ITEM_GLINK_OUR_QUEUE, 0x4000)) return FALSE;
    }
    u32 desc = smem_item(ITEM_GLINK_DESCRIPTOR, &sz);
    if (desc && sz == 32) {
        smem_poke(desc + GLINK_OUR_HEAD, 0);
        smem_poke(desc + GLINK_THEIR_TAIL, 0);
        elish_dsb();
    }

    /* 5. Vote LCX/LMX rails, tell AOP, and PAS_AUTH_AND_RESET */
    clear_doorbells();
    elish_wr32(g_ipcc, IPCC_ENABLE, (IPCC_LPASS << 16) | IPCC_SMP2P);
    elish_wr32(g_ipcc, IPCC_ENABLE, (IPCC_LPASS << 16) | IPCC_GLINK);
    if (!rpmh_rails(384)) { elish_log("slpi: rpmh vote failed\n"); return FALSE; }
    g_rails_asked = TRUE;
    BOOLEAN qmp_ok = qmp_send("{class: image, res: load_state, name: slpi, val: on}");
    elish_log("slpi: qmp adsp=on ok=%u\n", qmp_ok);
    if (!qmp_ok) { rpmh_rails(0); g_rails_asked = FALSE; return FALSE; }
    rc = smc_call(SCM_PAS_AUTH_RESET, SCM_ONE_VALUE, PAS_ADSP, 0, 0, &ans);
    elish_log("slpi: PAS_AUTH_AND_RESET rc=%d ans=0x%llx\n", rc, ans);
    if (rc != 0 || ans != 0) { rpmh_rails(0); g_rails_asked = FALSE; return FALSE; }
    g_dsp_started = TRUE;

    /* 6. Wait for SMP2P READY + HANDOVER */
    BOOLEAN ready = FALSE, handed = FALSE;
    for (u32 ms = 0; ms < 5000; ms++) {
        if (ms < 5) { elish_sleep_ms(1); continue; }
        clear_doorbells();
        struct smp2p tw;
        if (dsp_words(&tw)) {
            smp2p_listen(&tw);
            u32 st = dsp_state(&tw);
            if ((st & DSP_FATAL) && ms >= 50) { elish_log("slpi: DSP_FATAL state=0x%x\n", st); return FALSE; }
            if ((st & DSP_READY) && !ready && ms >= 2) { ready = TRUE; elish_log("slpi: DSP_READY at %u ms\n", ms); }
            if ((st & DSP_HANDOVER) && !handed && ready) {
                handed = TRUE;
                rpmh_rails(0);
                g_rails_asked = FALSE;
                elish_log("slpi: DSP_HANDOVER at %u ms\n", ms);
                break;
            }
        }
        elish_sleep_ms(1);
    }
    if (!ready) { elish_log("slpi: timed out waiting for DSP_READY\n"); return FALSE; }

    /* 7. Open GLINK + apr_audio_svc */
    RtlZeroMemory(&g_glink, sizeof(g_glink));
    g_glink.apr_ch.name = "IPCRTR";
    g_glink.apr_ch.ours = 2;
    g_glink.frpc_ch.name = "fastrpcglink-apps-dsp";
    g_glink.frpc_ch.ours = 3;
    g_glink.features = 1u; /* GLINK_INTENT_REUSE */
    for (u32 ms = 0; ms < 5000; ms++) {
        u32 dsz = 0;
        g_glink.desc = smem_item(ITEM_GLINK_DESCRIPTOR, &dsz);
        g_glink.ours = smem_item(ITEM_GLINK_OUR_QUEUE, &g_glink.ours_sz);
        g_glink.theirs = smem_item(ITEM_GLINK_THEIR_QUEUE, &g_glink.theirs_sz);
        if (g_glink.desc && dsz == 32 && g_glink.ours && g_glink.theirs) break;
        elish_sleep_ms(1);
    }
    if (!g_glink.desc || !g_glink.ours || !g_glink.theirs) {
        elish_log("slpi: GLINK SMEM items missing\n");
        return FALSE;
    }
    g_glink.up = TRUE;
    LOCK_ACQ(g_glink_lock);
    glink_say(GLINK_VERSION, 1, g_glink.features, NULL, 0);
    LOCK_REL(g_glink_lock);
    for (u32 ms = 0; ms < 5000; ms++) {
        elish_slpi_pump();
        if (g_glink.apr_ch.open) {
            /* Send QRTR_TYPE_HELLO (v1 header + 20-byte ctrl pkt) so SLPI announces all services */
            u32 hello[13];
            RtlZeroMemory(hello, sizeof(hello));
            hello[0] = 1u;          /* QRTR_PROTO_VER_1 */
            hello[1] = 2u;          /* QRTR_TYPE_HELLO */
            hello[2] = 1u;          /* src_node = 1 (APPS) */
            hello[3] = 0xFFFFFFFEu; /* src_port = QRTR_PORT_CTRL */
            hello[4] = 0u;          /* confirm_rx */
            hello[5] = 20u;         /* size = sizeof(qrtr_ctrl_pkt) */
            hello[6] = 0xFFFFFFFFu; /* dst_node = broadcast */
            hello[7] = 0xFFFFFFFEu; /* dst_port = QRTR_PORT_CTRL */
            hello[8] = 2u;          /* ctrl.cmd = QRTR_TYPE_HELLO */
            BOOLEAN hok = glink_send_apr(hello, sizeof(hello));
            elish_log("slpi: sent QRTR_HELLO ok=%u\n", hok);
            elish_sleep_ms(50);
            elish_slpi_pump();
            return TRUE;
        }
        elish_sleep_ms(1);
    }
    elish_log("slpi: timed out waiting for IPCRTR\n");
    return FALSE;
}

void elish_slpi_stop(void)
{
    g_glink.up = FALSE;
    for (u32 i = 0; i < 24; i++) {
        if (g_glink.apr_ch.our_intents[i].data) {
            ExFreePoolWithTag(g_glink.apr_ch.our_intents[i].data, ELISH_TAG);
            g_glink.apr_ch.our_intents[i].data = NULL;
        }
        if (g_glink.frpc_ch.our_intents[i].data) {
            ExFreePoolWithTag(g_glink.frpc_ch.our_intents[i].data, ELISH_TAG);
            g_glink.frpc_ch.our_intents[i].data = NULL;
        }
    }
    /* Do NOT call SCM_PAS_SHUTDOWN / qmp_send("off") during Windows shutdown/unload:
     * spinning on AOSS QMP / TZ SMC during shutdown causes CLOCK_WATCHDOG_TIMEOUT. */
    g_dsp_started = FALSE;
    g_rails_asked = FALSE;
    elish_unmap_io((void *)g_smem, SMEM_SIZE);         g_smem = NULL;
    elish_unmap_io((void *)g_aoss, AOSS_SIZE);         g_aoss = NULL;
    elish_unmap_io((void *)g_ipcc, IPCC_SIZE);         g_ipcc = NULL;
    elish_unmap_io((void *)g_cmd_db, CMD_DB_SIZE);     g_cmd_db = NULL;
    elish_unmap_io((void *)g_rsc, RSC_SIZE);           g_rsc = NULL;
    elish_unmap_io((void *)g_smem_lock, SMEM_LOCK_SIZE); g_smem_lock = NULL;
}
