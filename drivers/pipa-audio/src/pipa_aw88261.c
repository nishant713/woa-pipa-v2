/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Xiaomi Pad 6 (pipa, SM8250-AC): 4x Awinic AW88261 smart amps for Windows ARM64.
 *
 * Replaces elish_cs35l41.c of lgs3137's elish-audio and keeps its elish_speaker_* API.
 * The I2C bit-bang helpers (QUP0 SE1 / SE3 pins taken over as GPIOs) come from that file.
 * The amp sequence follows Linux sound/soc/codecs/aw88261.c as patched for pipa (pipa-mainline):
 *   soft reset, profile 0 ("Music") registers from aw88230_2113_pipa.bin (Awinic ACF container),
 *   SYSCTRL / I2SCTRL1 / I2SCTRL2 / I2SCTRL3 forced to the pipa values (TDM, rx slot), then
 *   power up: PWDN off, PLL check, AMPPD off, SYSST check, ULS-HMUTE off, HMUTE off, volume.
 *
 * Bus 0 (QUP0 SE1, gpio4 SDA / gpio5 SCL):  0x36 "pr" (channel 0, rx slot 1, reset gpio144)
 *                                           0x37 "sl" (channel 1, rx slot 1, reset gpio62)
 * Bus 1 (QUP0 SE3, gpio119 SDA / gpio120 SCL): 0x34 "pl" (channel 2, rx slot 0, reset gpio6)
 *                                              0x35 "sr" (channel 3, rx slot 0, reset gpio78)
 * Register access: 8-bit register, 16-bit value, big endian on the wire.
 */
#include "elish_hw.h"
BOOLEAN elish_flag(const char *name);
u32 pipa_tune(const char *key, u32 dflt);

#define TLMM_WEST_PHYS      0x0F100000ULL
#define TLMM_SOUTH_PHYS     0x0F500000ULL
#define TLMM_NORTH_PHYS     0x0F900000ULL
#define TLMM_TILE_SIZE      0x00100000u
#define PIPA_NUM_AMPS       4u

#define GPIO_CFG(pin)       ((pin) * 0x1000u)
#define GPIO_IO(pin)        ((pin) * 0x1000u + 4u)
#define CFG_OUTPUT          (1u << 9)

/* AW88261 registers / bits (Linux aw88261.h) */
#define AW_ID               0x00
#define AW_SYSST            0x01
#define AW_SYSINT           0x02
#define AW_SYSCTRL          0x04
#define AW_SYSCTRL2         0x05
#define AW_I2SCTRL1         0x06
#define AW_I2SCTRL2         0x07
#define AW_I2SCTRL3         0x08
#define AW_CHIP_ID          0x2113
#define AW_SOFT_RESET       0x55aa
#define AW_PWDN             (1u << 0)
#define AW_AMPPD            (1u << 1)
#define AW_HMUTE            (1u << 8)
#define AW_ULS_HMUTE        (1u << 14)
#define AW_PLLS             (1u << 0)
#define AW_NOCLKS           (1u << 5)
#define AW_SYSST_CHECK      ((1u << 9) | (1u << 8) | (1u << 4) | (1u << 0))   /* BSTS SWS CLKS PLLS */
#define AW_VOL_MASK         0x03ffu
#define AW_MUTE_VOL         (90u * 8u)            /* 1/8 dB units */
#define AW_VOL_STEP         (6u * 8u)

typedef struct {
    u8         bus;
    u8         addr;
    const char *name;
    u32        rst_pin;
    u16        channel;    /* awinic,audio-channel: selects the ACF entry */
    u16        rx_slot;
} PIPA_AMP_DESC;

static const PIPA_AMP_DESC g_amps[PIPA_NUM_AMPS] = {
    { 0, 0x36, "pr", 144u, 0, 1 },
    { 0, 0x37, "sl", 62u,  1, 1 },
    { 1, 0x34, "pl", 6u,   2, 0 },
    { 1, 0x35, "sr", 78u,  3, 0 },
};

static const struct { u32 sda, scl; } g_i2c_bus[2] = {
    { 4u,   5u   }, /* QUP0 SE1 */
    { 119u, 120u }, /* QUP0 SE3 */
};

static const char g_tlmm_tile_map[] =
    "SSSSNNNNNNNNNNNNNNNNNNNNSSSSNNNNSSSSSSSSSSSSSSSSSSSSSSSSSSSSSSSSSSNNNSSSSSSSS"
    "NNNNNNNNSSSSSSSNNNNNNNNNNNNNNNNNNNNNNNNNNNNNNNNNSSSSSSSSWWWWWWWWWWWWWWWWWWWWWWW"
    "WWWWWWWWWWWWWWWWWWWWWWWW";

static volatile u8 *g_tlmm[3]; /* 0=WEST, 1=SOUTH, 2=NORTH */
static u32 g_saved_cfg[2][2], g_saved_io[2][2];
static u32 g_reset_cfg[PIPA_NUM_AMPS], g_reset_io[PIPA_NUM_AMPS];
static u16 g_init_vol[PIPA_NUM_AMPS];   /* SYSCTRL2 volume from the profile, 1/8 dB */
static BOOLEAN g_present[PIPA_NUM_AMPS];
static BOOLEAN g_output_ready, g_output_on;
static u32 g_volume_atten = AW_MUTE_VOL;

static volatile u8 *pin_tile(u32 pin)
{
    if (pin >= sizeof(g_tlmm_tile_map) - 1) return g_tlmm[2];
    char t = g_tlmm_tile_map[pin];
    if (t == 'W') return g_tlmm[0];
    if (t == 'S') return g_tlmm[1];
    return g_tlmm[2];
}

static u32 pin_rd_cfg(u32 pin) { return elish_rd32(pin_tile(pin), GPIO_CFG(pin)); }
static u32 pin_rd_io(u32 pin)  { return elish_rd32(pin_tile(pin), GPIO_IO(pin)); }
static void pin_wr_cfg(u32 pin, u32 v) { elish_wr32(pin_tile(pin), GPIO_CFG(pin), v); }
static void pin_wr_io(u32 pin, u32 v)  { elish_wr32(pin_tile(pin), GPIO_IO(pin), v); }

/* ---- bit-banged I2C (from lgs3137 elish_cs35l41.c) ---- */
static void i2c_line(u32 pin, BOOLEAN release)
{
    pin_wr_io(pin, 0);
    pin_wr_cfg(pin, release ? 0 : CFG_OUTPUT);
}

static BOOLEAN i2c_level(u32 pin)
{
    return (pin_rd_io(pin) & 1u) != 0;
}

static BOOLEAN i2c_take(u8 bus)
{
    u32 pins[2] = { g_i2c_bus[bus].sda, g_i2c_bus[bus].scl };
    for (u32 i = 0; i < 2; i++) {
        g_saved_cfg[bus][i] = pin_rd_cfg(pins[i]);
        g_saved_io[bus][i]  = pin_rd_io(pins[i]);
    }
    i2c_line(pins[0], TRUE);
    i2c_line(pins[1], TRUE);
    elish_spin_us(10);
    if (!i2c_level(pins[0]) || !i2c_level(pins[1])) {
        for (u32 i = 0; i < 2; i++) {
            pin_wr_io(pins[i], g_saved_io[bus][i] & 2u);
            pin_wr_cfg(pins[i], g_saved_cfg[bus][i]);
        }
        return FALSE;
    }
    return TRUE;
}

static void i2c_give(u8 bus)
{
    u32 pins[2] = { g_i2c_bus[bus].sda, g_i2c_bus[bus].scl };
    for (u32 i = 0; i < 2; i++) {
        pin_wr_io(pins[i], g_saved_io[bus][i] & 2u);
        pin_wr_cfg(pins[i], g_saved_cfg[bus][i]);
    }
}

static void i2c_start(u8 bus)
{
    u32 sda = g_i2c_bus[bus].sda, scl = g_i2c_bus[bus].scl;
    i2c_line(sda, TRUE);
    i2c_line(scl, TRUE);
    elish_spin_us(2);
    i2c_line(sda, FALSE);
    elish_spin_us(2);
    i2c_line(scl, FALSE);
    elish_spin_us(2);
}

static void i2c_stop(u8 bus)
{
    u32 sda = g_i2c_bus[bus].sda, scl = g_i2c_bus[bus].scl;
    i2c_line(sda, FALSE);
    elish_spin_us(2);
    i2c_line(scl, TRUE);
    elish_spin_us(2);
    i2c_line(sda, TRUE);
    elish_spin_us(2);
}

static BOOLEAN i2c_bit(u8 bus, BOOLEAN out)
{
    u32 sda = g_i2c_bus[bus].sda, scl = g_i2c_bus[bus].scl;
    i2c_line(sda, out);
    elish_spin_us(1);
    i2c_line(scl, TRUE);
    for (u32 t = 0; t < 200 && !i2c_level(scl); t++) elish_dsb();
    if (!i2c_level(scl)) return FALSE;
    elish_spin_us(1);
    i2c_line(scl, FALSE);
    elish_dsb();
    return TRUE;
}

static BOOLEAN i2c_tx(u8 bus, u8 byte)
{
    u32 sda = g_i2c_bus[bus].sda, scl = g_i2c_bus[bus].scl;
    for (int b = 7; b >= 0; b--) {
        if (!i2c_bit(bus, ((byte >> b) & 1) != 0)) return FALSE;
    }
    i2c_line(sda, TRUE);
    elish_spin_us(1);
    i2c_line(scl, TRUE);
    for (u32 t = 0; t < 200 && !i2c_level(scl); t++) elish_dsb();
    if (!i2c_level(scl)) return FALSE;
    BOOLEAN ack = !i2c_level(sda);
    elish_spin_us(1);
    i2c_line(scl, FALSE);
    elish_dsb();
    return ack;
}

static BOOLEAN i2c_rx(u8 bus, u8 *byte, BOOLEAN ack)
{
    u32 sda = g_i2c_bus[bus].sda, scl = g_i2c_bus[bus].scl;
    u8 v = 0;
    i2c_line(sda, TRUE);
    for (int b = 7; b >= 0; b--) {
        elish_spin_us(1);
        i2c_line(scl, TRUE);
        for (u32 t = 0; t < 200 && !i2c_level(scl); t++) elish_dsb();
        if (!i2c_level(scl)) return FALSE;
        if (i2c_level(sda)) v |= (u8)(1u << b);
        elish_spin_us(1);
        i2c_line(scl, FALSE);
        elish_dsb();
    }
    *byte = v;
    return i2c_bit(bus, !ack);
}

/* ---- AW88261 register access ---- */
static BOOLEAN aw_read(u32 idx, u8 reg, u16 *val)
{
    u8 bus = g_amps[idx].bus, addr = g_amps[idx].addr;
    if (!i2c_take(bus)) return FALSE;
    i2c_start(bus);
    BOOLEAN ok = i2c_tx(bus, (u8)(addr << 1)) && i2c_tx(bus, reg);
    if (ok) {
        u8 b[2] = { 0 };
        i2c_start(bus);
        ok = i2c_tx(bus, (u8)((addr << 1) | 1)) && i2c_rx(bus, &b[0], TRUE) && i2c_rx(bus, &b[1], FALSE);
        if (ok) *val = (u16)((b[0] << 8) | b[1]);
    }
    i2c_stop(bus);
    i2c_give(bus);
    return ok;
}

static BOOLEAN aw_write(u32 idx, u8 reg, u16 val)
{
    u8 bus = g_amps[idx].bus, addr = g_amps[idx].addr;
    if (!i2c_take(bus)) return FALSE;
    i2c_start(bus);
    BOOLEAN ok = i2c_tx(bus, (u8)(addr << 1)) && i2c_tx(bus, reg) &&
                 i2c_tx(bus, (u8)(val >> 8)) && i2c_tx(bus, (u8)val);
    i2c_stop(bus);
    i2c_give(bus);
    return ok;
}

static BOOLEAN aw_update(u32 idx, u8 reg, u16 mask, u16 val)
{
    u16 cur = 0;
    return aw_read(idx, reg, &cur) && aw_write(idx, reg, (u16)((cur & ~mask) | (val & mask)));
}

/* Linux DB_TO_REG_VAL: 6 dB steps in bits 9:6, 1/8 dB in bits 5:0 */
static u16 aw_db_to_reg(u32 v)
{
    return (u16)(((v / AW_VOL_STEP) << 6) + (v % AW_VOL_STEP));
}
static u32 aw_reg_to_db(u16 r)
{
    return ((u32)(r >> 6) * AW_VOL_STEP) + (r & 0x3fu);
}

/* pipa (29 Dec): 0 dB in Windows = 0 dB at the amp, as in the 13 Dec build that was lost when this source
 * (0x0006) was used again on 27 Dec: no 3 dB ceiling, no profile offset, no fixed cap on the right pair.
 * Optional per-amp limit for tests: file pipa-audio\\cap_pr (sl, pl, sr) with a number in 1/8 dB, read at every
 * start of playback; 720 = silent. */
static u32 g_cap[PIPA_NUM_AMPS];

static BOOLEAN aw_set_volume(u32 idx, u32 atten)
{
    u32 v = atten < g_cap[idx] ? g_cap[idx] : atten;
    if (v > AW_MUTE_VOL) v = AW_MUTE_VOL;
    return aw_update(idx, AW_SYSCTRL2, AW_VOL_MASK, aw_db_to_reg(v));
}

/* ---- ACF (Awinic config container, header version 1) ----
 * header 80 bytes: ..., ddt_size @0x34, ddt_num @0x38, hdr_offset @0x3C, hdr_version @0x40;
 * entries of 64 bytes: type, dev_name[16], dev_index, dev_bus, dev_addr, dev_profile, data_type,
 * data_size, data_offset, data_crc, reserved[5].  Entry type 2 (DEFAULT_TYPE: by channel),
 * data_type 4 (HDR_REG): a 0x3C-byte bin header, a pair count at 0x3C, then (u16 reg, u16 val). */
static const u8 *acf_profile_regs(const u8 *acf, u32 sz, u16 channel, u32 *pairs)
{
    if (sz < 80) return NULL;
    u32 ddt_num = *(const u32 *)(acf + 0x38), hoff = *(const u32 *)(acf + 0x3C);
    for (u32 i = 0; i < ddt_num; i++) {
        u32 o = hoff + i * 64u;
        if (o + 64u > sz) break;
        const u8 *e = acf + o;
        u32 type = *(const u32 *)e;
        u16 idx = *(const u16 *)(e + 20), prof = *(const u16 *)(e + 26);
        u32 dtype = *(const u32 *)(e + 28), dsz = *(const u32 *)(e + 32), doff = *(const u32 *)(e + 36);
        if (type != 2 || idx != channel || prof != 0 || dtype != 4) continue;
        if (doff + dsz > sz || dsz < 0x40) return NULL;
        u32 n = *(const u32 *)(acf + doff + 0x3C);
        if (0x40u + n * 4u != dsz) {
            elish_log("aw88261: ACF channel %u: pair count %u does not match size %u\n", channel, n, dsz);
            return NULL;
        }
        *pairs = n;
        return acf + doff + 0x40;
    }
    return NULL;
}

static s32 aw_sext10(u32 v) { v &= 0x3ffu; return (v & 0x200u) ? (s32)v - 1024 : (s32)v; }

/* Factory trim of this very chip: current and voltage sense gain -> VCALB; then bypass the amp's DSP if
 * flag_dspby is there (it is, since 13 Dec). */
static void aw_calibrate(u32 idx)
{
    u16 ih = 0, vh = 0, il = 0, vl = 0, ctrl = 0;
    s32 ic, vc;
    u32 vcalb = 0;
    BOOLEAN ok = aw_read(idx, 0x78, &ih);
    ok = aw_read(idx, 0x79, &vh) && ok;
    ok = aw_read(idx, 0x7C, &il) && ok;
    ok = aw_read(idx, 0x7D, &vl) && ok;
    ic = aw_sext10(ih & il) + 1000;
    vc = aw_sext10(vh & vl) + 1000;
    if (ok && vc > 0) {
        vcalb = (u32)((ic * 8192) / vc) & 0xffffu;
        aw_write(idx, 0x50, (u16)vcalb);
    }
    if (elish_flag("flag_dspby") && aw_read(idx, AW_SYSCTRL, &ctrl)) aw_write(idx, AW_SYSCTRL, (u16)(ctrl | 0x0400u));
    aw_read(idx, AW_SYSCTRL, &ctrl);
    elish_log("aw88261: %s: ic=%d vc=%d vcalb=%04x ctrl=%04x\n", g_amps[idx].name, ic, vc, vcalb, ctrl);
}

static void aw_read_caps(void)
{
    static const char *const f[PIPA_NUM_AMPS] = { "cap_pr", "cap_sl", "cap_pl", "cap_sr" };
    for (u32 i = 0; i < PIPA_NUM_AMPS; i++) {
        u32 sz = 0, v = 0;
        u8 *b = elish_load_fw(f[i], &sz);
        if (b) {
            for (u32 k = 0; k < sz && k < 4 && b[k] >= '0' && b[k] <= '9'; k++) v = v * 10 + (b[k] - '0');
            elish_free_fw(b);
        }
        if (v > AW_MUTE_VOL) v = AW_MUTE_VOL;
        if (v != g_cap[i]) elish_log("aw88261: %s: limit %u/8 dB\n", g_amps[i].name, v);
        g_cap[i] = v;
    }
}

static BOOLEAN aw_load_profile(u32 idx, const u8 *acf, u32 acf_sz)
{
    u32 n = 0;
    const u8 *p = acf_profile_regs(acf, acf_sz, g_amps[idx].channel, &n);
    if (!p) {
        elish_log("aw88261: %s: no Music profile for channel %u in the ACF\n", g_amps[idx].name, g_amps[idx].channel);
        return FALSE;
    }
    if (!aw_write(idx, AW_ID, AW_SOFT_RESET)) return FALSE;
    elish_sleep_ms(2);
    u32 written = 0;
    for (u32 i = 0; i < n; i++) {
        u8 reg = p[i * 4];
        u16 val = (u16)(p[i * 4 + 2] | (p[i * 4 + 3] << 8));
        if (reg == AW_ID || reg == AW_SYSST || reg == AW_SYSINT || reg == 0x20 || reg == 0x21 || reg == 0x22 || reg == 0x23)
            continue;                            /* read-only status registers */
        /* every other register goes in as the profile has it (13 Dec build: 57 registers, was 12) */
        if (reg == AW_SYSCTRL)  val = 0x3240 | AW_ULS_HMUTE | AW_HMUTE | AW_AMPPD | AW_PWDN;   /* stay off while loading */
        if (reg == AW_I2SCTRL2) val = (u16)(0x5000u | (idx << 8) | (g_amps[idx].rx_slot << 4) | g_amps[idx].rx_slot);   /* pipa: TDM, tx + rx slot */
        if (reg == AW_SYSCTRL2) g_init_vol[idx] = (u16)aw_reg_to_db(val & AW_VOL_MASK);
        if (!aw_write(idx, reg, val)) {
            elish_log("aw88261: %s: write reg 0x%02x failed\n", g_amps[idx].name, reg);
            return FALSE;
        }
        written++;
    }
    elish_log("aw88261: %s: profile written (%u registers, init volume %u/8 dB, slot %u)\n",
              g_amps[idx].name, written, g_init_vol[idx], g_amps[idx].rx_slot);
    aw_calibrate(idx);
    /* Linux dev_init: clear int, uls hmute, mute, amppd, pwdn */
    u16 dummy;
    aw_read(idx, AW_SYSINT, &dummy);
    aw_update(idx, AW_SYSCTRL, AW_ULS_HMUTE | AW_HMUTE | AW_AMPPD | AW_PWDN,
              AW_ULS_HMUTE | AW_HMUTE | AW_AMPPD | AW_PWDN);
    aw_set_volume(idx, AW_MUTE_VOL);
    return TRUE;
}

void elish_speaker_quiesce(void)
{
    if (!g_tlmm[0] || !g_tlmm[1] || !g_tlmm[2]) return;
    for (u32 i = 0; i < PIPA_NUM_AMPS; i++) {
        if (!g_present[i]) continue;
        aw_update(i, AW_SYSCTRL, AW_ULS_HMUTE | AW_HMUTE, AW_ULS_HMUTE | AW_HMUTE);
        aw_update(i, AW_SYSCTRL, AW_AMPPD | AW_PWDN, AW_AMPPD | AW_PWDN);
    }
    g_output_on = FALSE;
}

BOOLEAN elish_speaker_healthy(void)
{
    if (!g_output_ready || !g_output_on) return FALSE;
    u32 ok = 0;
    for (u32 i = 0; i < PIPA_NUM_AMPS; i++) {
        u16 st = 0;
        if (!g_present[i]) continue;
        if (aw_read(i, AW_SYSST, &st) && (st & AW_PLLS) && !(st & AW_NOCLKS)) ok++;
    }
    return ok > 0;
}

BOOLEAN elish_speaker_prepare(void)
{
    if (!g_tlmm[0]) g_tlmm[0] = (volatile u8 *)elish_map_io(TLMM_WEST_PHYS, TLMM_TILE_SIZE, FALSE);
    if (!g_tlmm[1]) g_tlmm[1] = (volatile u8 *)elish_map_io(TLMM_SOUTH_PHYS, TLMM_TILE_SIZE, FALSE);
    if (!g_tlmm[2]) g_tlmm[2] = (volatile u8 *)elish_map_io(TLMM_NORTH_PHYS, TLMM_TILE_SIZE, FALSE);
    if (!g_tlmm[0] || !g_tlmm[1] || !g_tlmm[2]) return FALSE;

    /* reset-gpios are active high in the pipa DT: drive low (reset), then high (run) */
    for (u32 i = 0; i < PIPA_NUM_AMPS; i++) {
        u32 pin = g_amps[i].rst_pin;
        g_reset_cfg[i] = pin_rd_cfg(pin);
        g_reset_io[i]  = pin_rd_io(pin);
        pin_wr_io(pin, 0);
        pin_wr_cfg(pin, CFG_OUTPUT);
    }
    elish_sleep_ms(2);
    for (u32 i = 0; i < PIPA_NUM_AMPS; i++) pin_wr_io(g_amps[i].rst_pin, 2);
    elish_sleep_ms(10);

    u32 acf_sz = 0, found = 0;
    u8 *acf = elish_load_fw("aw88230_2113_pipa.bin", &acf_sz);
    if (!acf) {
        elish_log("aw88261: aw88230_2113_pipa.bin missing\n");
        return FALSE;
    }
    for (u32 i = 0; i < PIPA_NUM_AMPS; i++) {
        u16 id = 0;
        g_present[i] = FALSE;
        if (!aw_read(i, AW_ID, &id)) {
            elish_log("aw88261: %s (bus %u addr 0x%x): no answer\n", g_amps[i].name, g_amps[i].bus, g_amps[i].addr);
            continue;
        }
        if (id != AW_CHIP_ID) {
            elish_log("aw88261: %s: unexpected chip id 0x%04x\n", g_amps[i].name, id);
            continue;
        }
        if (!aw_load_profile(i, acf, acf_sz)) continue;
        g_present[i] = TRUE;
        found++;
    }
    elish_free_fw(acf);
    elish_log("aw88261: %u of %u amps prepared\n", found, PIPA_NUM_AMPS);
    if (!found) return FALSE;
    g_output_on = FALSE;
    g_output_ready = TRUE;
    return TRUE;
}

/* Linux aw88261_dev_start (the TDM clock is already running when this is called) */
BOOLEAN elish_speaker_start(void)
{
    u32 started = 0;
    if (!g_output_ready) return FALSE;
    if (g_output_on) return TRUE;
    aw_read_caps();
    for (u32 i = 0; i < PIPA_NUM_AMPS; i++) {
        u16 st = 0;
        u32 t;
        if (!g_present[i]) continue;
        {   /* test switches (file tune): TDM slot, I2S set-up, one free register per amp */
            static const char *const ks[PIPA_NUM_AMPS] = { "slot_pr", "slot_sl", "slot_pl", "slot_sr" };
            static const char *const k1[PIPA_NUM_AMPS] = { "i1_pr", "i1_sl", "i1_pl", "i1_sr" };
            static const char *const k2[PIPA_NUM_AMPS] = { "i2_pr", "i2_sl", "i2_pl", "i2_sr" };
            static const char *const k3[PIPA_NUM_AMPS] = { "i3_pr", "i3_sl", "i3_pl", "i3_sr" };
            u32 sl = pipa_tune(ks[i], g_amps[i].rx_slot) & 15u, v1 = pipa_tune(k1[i], 0x10000u), v3 = pipa_tune(k3[i], 0x10000u);
            aw_write(i, AW_I2SCTRL2, (u16)pipa_tune(k2[i], 0x5000u | (i << 8) | (sl << 4) | sl));
            if (v1 <= 0xffffu) aw_write(i, AW_I2SCTRL1, (u16)v1);
            if (v3 <= 0xffffu) aw_write(i, AW_I2SCTRL3, (u16)v3);
            /* w1..w4 = 0xMRRVVVV: amp mask (1 pr, 2 sl, 4 pl, 8 sr), register, value */
            static const char *const kw[4] = { "w1", "w2", "w3", "w4" };
            for (u32 k = 0; k < 4; k++) {
                u32 w = pipa_tune(kw[k], 0), rg = (w >> 16) & 0xffu;
                if (((w >> 24) & (1u << i)) && rg >= 5 && rg < 0x78) {
                    u16 was = 0;
                    aw_read(i, (u8)rg, &was);
                    aw_write(i, (u8)rg, (u16)w);
                    elish_log("aw88261: %s: test reg %02x %04x -> %04x\n", g_amps[i].name, rg, was, w & 0xffffu);
                }
            }
        }
        aw_update(i, AW_SYSCTRL, AW_PWDN, 0);
        elish_sleep_ms(2);
        for (t = 0; t < 40; t++) {
            if (aw_read(i, AW_SYSST, &st) && (st & AW_PLLS) && !(st & AW_NOCLKS)) break;
            elish_sleep_ms(2);
        }
        if (t == 40) {
            elish_log("aw88261: %s: PLL not locked (sysst 0x%04x) - no TDM clock?\n", g_amps[i].name, st);
            aw_update(i, AW_SYSCTRL, AW_PWDN, AW_PWDN);
            continue;
        }
        aw_update(i, AW_SYSCTRL, AW_AMPPD, 0);
        elish_sleep_ms(1);
        for (t = 0; t < 10; t++) {
            if (aw_read(i, AW_SYSST, &st) && (st & AW_SYSST_CHECK) == AW_SYSST_CHECK) break;
            elish_sleep_ms(2);
        }
        if (t == 10) elish_log("aw88261: %s: sysst check 0x%04x (continuing)\n", g_amps[i].name, st);
        aw_update(i, AW_SYSCTRL, AW_ULS_HMUTE, 0);
        aw_update(i, AW_SYSCTRL, AW_HMUTE, 0);
        {   u16 dummy; aw_read(i, AW_SYSINT, &dummy); aw_read(i, AW_SYSINT, &dummy); }
        elish_log("aw88261: %s: started (sysst 0x%04x)\n", g_amps[i].name, st);
        {   u16 r[6] = { 0 };
            for (u32 k = 0; k < 6; k++) aw_read(i, (u8)(AW_SYSCTRL + k), &r[k]);
            elish_log("aw88261: %s: 04..09 = %04x %04x %04x %04x %04x %04x\n", g_amps[i].name, r[0], r[1], r[2], r[3], r[4], r[5]); }
        started++;
    }
    if (!started) return FALSE;
    g_output_on = TRUE;
    g_volume_atten = AW_MUTE_VOL;
    return TRUE;
}

/* attenuation in 1/8 dB (0 = full volume), stepped like the CS35L41 version */
BOOLEAN elish_speaker_volume(u32 below, u32 step_ms)
{
    u32 target = below > AW_MUTE_VOL ? AW_MUTE_VOL : below;
    if (!g_output_ready || !g_output_on) return FALSE;
    for (;;) {
        u32 next = g_volume_atten;
        if (next > target) next = (next - target > 48) ? next - 48 : target;
        else if (next < target) next = (target - next > 48) ? next + 48 : target;
        else break;
        for (u32 i = 0; i < PIPA_NUM_AMPS; i++) {
            if (g_present[i]) aw_set_volume(i, next);
        }
        g_volume_atten = next;
        if (step_ms) elish_sleep_ms(step_ms);
    }
    return TRUE;
}

void elish_speaker_stop(void)
{
    if (!g_tlmm[0] || !g_tlmm[1] || !g_tlmm[2]) return;
    if (g_output_ready && g_output_on) {
        for (u32 i = 0; i < PIPA_NUM_AMPS; i++) {      /* faults collected while playing */
            u16 r[8] = { 0 };
            static const u8 q[8] = { AW_SYSST, AW_SYSINT, 0x20, 0x21, 0x22, 0x23, 0x60, 0x61 };
            if (!g_present[i]) continue;
            for (u32 k = 0; k < 8; k++) aw_read(i, q[k], &r[k]);
            elish_log("aw88261: %s: at stop st %04x int %04x  20..23 %04x %04x %04x %04x  60/61 %04x %04x\n", g_amps[i].name, r[0], r[1], r[2], r[3], r[4], r[5], r[6], r[7]);
        }
        elish_speaker_volume(AW_MUTE_VOL, 1);
        elish_speaker_quiesce();
    }
}

void elish_speaker_shutdown(void)
{
    elish_speaker_stop();
    if (g_tlmm[0] && g_tlmm[1] && g_tlmm[2]) {
        for (u32 i = 0; i < PIPA_NUM_AMPS; i++) {
            pin_wr_io(g_amps[i].rst_pin, g_reset_io[i] & 2u);
            pin_wr_cfg(g_amps[i].rst_pin, g_reset_cfg[i]);
        }
    }
    for (u32 t = 0; t < 3; t++) {
        if (g_tlmm[t]) { elish_unmap_io((void *)g_tlmm[t], TLMM_TILE_SIZE); g_tlmm[t] = NULL; }
    }
    g_output_ready = FALSE;
    g_output_on = FALSE;
}
