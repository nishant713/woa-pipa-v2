#include "pe.h"
/* control messages (no objects) */
enum { C_GOODCRC = 1, C_GOTOMIN, C_ACCEPT, C_REJECT, C_PING, C_PS_RDY, C_GET_SRC, C_GET_SNK, C_DR_SWAP, C_PR_SWAP, C_VCONN_SWAP,
       C_WAIT, C_SOFT_RESET };
enum { D_SRC_CAPS = 1, D_REQUEST = 2, D_BIST = 3, D_SNK_CAPS = 4, D_VDM = 15 };
enum { V_ID = 1, V_SVIDS, V_MODES, V_ENTER, V_EXIT, V_ATTENTION, V_STATUS = 0x10, V_CONFIG = 0x11 };
#define SID_PD 0xFF00u
#define SID_DP 0xFF01u
#define DP_PORT_VDO 0x00001C46u         /* DP source, HBR3, receptacle, pin assignments C D E */
#define T_SRC_CAP   150
#define T_RESP      30                  /* tSenderResponse 24..30 */
#define T_PS        550
#define T_VDM_BUSY  60
#define MAX_CAPS    50
#define T_NO_CAPS   900                 /* nothing offered: ask (the source may still hold a contract from before our start) */
#define MAX_ASK     6                   /* a charger without power delivery never answers */

static void lg(PE *p, const char *w, uint32_t a, uint32_t b) { p->ops->log(p->ctx, w, a, b); }

static int tx(PE *p, int type, const uint32_t *o, int n)
{
    uint16_t h = (uint16_t)(type | (p->dfp ? 1u << 5 : 0) | (1u << 6) | (p->src ? 1u << 8 : 0) | (p->txid << 9) | ((unsigned)n << 12));
    int r = p->ops->send(p->ctx, h, o, n);
    if (r == PE_TX_OK) p->txid = (p->txid + 1) & 7;
    return r;
}
static int ctl(PE *p, int type) { return tx(p, type, 0, 0); }

static void set_dp(PE *p, int pins, int hpd, int irq)
{
    if (pins != p->pins || hpd != p->hpd || irq) { p->pins = pins; p->hpd = hpd; p->ops->dp(p->ctx, pins, hpd, irq); }
}
static uint32_t src_pdo(PE *p)
{   /* fixed 5 V, dual role power, USB communications, dual role data */
    return (1u << 29) | (1u << 26) | (1u << 25) | (100u << 10) | (p->srcMa / 10);
}
static uint32_t snk_pdo(PE *p) { return (1u << 29) | (1u << 26) | (1u << 25) | (100u << 10) | (p->snkMa / 10); }

static void vdm_reset(PE *p) { p->vs = VS_IDLE; p->vdue = 0; p->vtries = 0; p->objpos = 0; p->svidBase = 0; p->conf = 0; p->dpCap = 0; set_dp(p, 0, 0, 0); }
static void proto_reset(PE *p) { p->txid = 0; p->rxid = -1; }

static void start(PE *p, uint64_t now)
{
    proto_reset(p); vdm_reset(p); p->contract = 0; p->tries = 0;
    p->dfp = p->src; p->ops->roles(p->ctx, p->src, p->dfp);
    if (p->src) { p->st = PE_SRC_CAPS; p->due = now + 100; }
    else { p->st = PE_SNK_WAIT_CAPS; p->due = now + T_NO_CAPS; }
}
void pe_init(PE *p, const PE_OPS *ops, void *ctx, uint32_t srcMa, uint32_t snkMa)
{
    unsigned i; for (i = 0; i < sizeof(*p); i++) ((unsigned char *)p)[i] = 0;
    p->ops = ops; p->ctx = ctx; p->srcMa = srcMa; p->snkMa = snkMa; p->usbHost = 1; p->rxid = -1;
}
void pe_attach(PE *p, int src, uint64_t now) { p->src = src; p->hr = 0; p->softs = 0; p->askedSwap = 0; start(p, now); }
void pe_detach(PE *p) { set_dp(p, 0, 0, 0); p->st = PE_OFF; p->due = p->vdue = 0; p->contract = 0; p->vs = VS_IDLE; }

static void do_hard_reset(PE *p, uint64_t now)
{
    vdm_reset(p); p->contract = 0;
    if (++p->hr > 2) { lg(p, "gave up on PD, plain USB", 0, 0); p->st = PE_NOPD; p->due = 0; return; }
    lg(p, "hard reset sent", (uint32_t)p->hr, 0);
    p->ops->hard_reset(p->ctx);
    proto_reset(p);
    if (p->src) { p->st = PE_HR_VBUS_OFF; p->due = now + 30; } else start(p, now);
}
void pe_rx_hard_reset(PE *p, uint64_t now)
{
    if (p->st == PE_OFF) return;
    lg(p, "hard reset received", 0, 0);
    vdm_reset(p); proto_reset(p); p->contract = 0;
    if (p->src) { p->st = PE_HR_VBUS_OFF; p->due = now + 30; } else start(p, now);
}
static void do_soft_reset(PE *p, uint64_t now)
{
    if (++p->softs > 2) { do_hard_reset(p, now); return; }
    proto_reset(p);
    if (ctl(p, C_SOFT_RESET) != PE_TX_OK) { do_hard_reset(p, now); return; }
    p->st = PE_SOFT_WAIT; p->due = now + T_RESP;
}
static void ready(PE *p, uint64_t now)
{
    p->st = PE_READY; p->due = 0; p->contract = 1; p->hr = 0; p->softs = 0;
    if (p->vs == VS_IDLE) p->vdue = now + 50;
}
static uint32_t vh(uint32_t svid, int pos, int typ, int cmd) { return (svid << 16) | (1u << 15) | ((uint32_t)pos << 8) | ((uint32_t)typ << 6) | (uint32_t)cmd; }

static int pick_pins(uint32_t cap, uint32_t status)
{   /* what the monitor side can take as a DP sink, and we can drive (C D E) */
    uint32_t their = (cap & (1u << 6)) ? (cap >> 16) & 0xFF : (cap >> 8) & 0xFF, both = their & 0x1C;
    if (!both) return 0;
    if ((status & (1u << 4)) && (both & 0x08)) return 0x08;             /* wants USB 3 beside DP: D */
    if (both & 0x04) return 0x04;
    if (both & 0x10) return 0x10;
    return 0x08;
}
static void vdm_step(PE *p, uint64_t now);
static void vdm_none(PE *p, const char *why) { lg(p, why, 0, 0); p->vs = VS_NONE; p->vdue = 0; }

static void vdm_send(PE *p, uint64_t now, const uint32_t *o, int n)
{
    int r = tx(p, D_VDM, o, n);
    if (r == PE_TX_OK) p->vdue = now + T_RESP + 10;
    else if (++p->vtries > 5) vdm_none(p, "partner does not take our messages");
    else p->vdue = now + 20;
}
static void vdm_step(PE *p, uint64_t now)
{   /* (re)send the request that belongs to the current step */
    uint32_t o[2];
    if (p->st != PE_READY) { p->vdue = now + 20; return; }
    switch (p->vs) {
    case VS_IDLE:
        if (!p->usbHost) { vdm_none(p, "not USB host, no display mode"); return; }
        p->vs = p->dfp ? VS_ID : VS_DRSWAP; p->vtries = 0; vdm_step(p, now); return;
    case VS_DRSWAP: if (ctl(p, C_DR_SWAP) == PE_TX_OK) p->vdue = now + T_RESP; else p->vdue = now + 20;
        return;
    case VS_ID:     o[0] = vh(SID_PD, 0, 0, V_ID); vdm_send(p, now, o, 1); return;
    case VS_SVID:   o[0] = vh(SID_PD, 0, 0, V_SVIDS); vdm_send(p, now, o, 1); return;
    case VS_MODE:   o[0] = vh(SID_DP, 0, 0, V_MODES); vdm_send(p, now, o, 1); return;
    case VS_ENTER:  o[0] = vh(SID_DP, p->objpos, 0, V_ENTER); vdm_send(p, now, o, 1); return;
    case VS_STATUS: o[0] = vh(SID_DP, p->objpos, 0, V_STATUS); o[1] = 1; vdm_send(p, now, o, 2); return;
    case VS_CONFIG: o[0] = vh(SID_DP, p->objpos, 0, V_CONFIG); o[1] = p->conf; vdm_send(p, now, o, 2); return;
    default: p->vdue = 0; return;
    }
}
static void vdm_next(PE *p, uint64_t now, int vs) { p->vs = vs; p->vtries = 0; vdm_step(p, now); }

static void dp_status(PE *p, uint64_t now, uint32_t s)
{
    int hpd = (s >> 7) & 1, irq = (s >> 8) & 1;
    p->status = s;
    if (s & (1u << 6)) { uint32_t o = vh(SID_DP, p->objpos, 0, V_EXIT); set_dp(p, 0, 0, 0); (void)tx(p, D_VDM, &o, 1); vdm_none(p, "partner left display mode"); return; }
    if (p->vs == VS_DP) {
        if (s & (1u << 5)) { set_dp(p, 0, 0, 0); p->conf = 0; vdm_next(p, now, VS_CONFIG); return; }
        set_dp(p, p->pins, hpd, hpd && irq); return;
    }
    if (!(s & 2)) { p->vs = VS_STATUS; p->vdue = 0; lg(p, "no display connected yet", s, 0); return; }   /* attention will follow */
    p->conf = (uint32_t)pick_pins(p->dpCap, s) << 8;
    if (!p->conf) { vdm_none(p, "no common pin assignment"); return; }
    p->conf |= 2u | ((p->dpCap >> 2 & 1) << 2);
    vdm_next(p, now, VS_CONFIG);
}
static void vdm_reply(PE *p, uint32_t req, int typ, const uint32_t *extra, int n)
{
    uint32_t o[4]; int i; o[0] = (req & ~(3u << 6)) | ((uint32_t)typ << 6);
    for (i = 0; i < n; i++) o[i + 1] = extra[i];
    (void)tx(p, D_VDM, o, n + 1);
}
static void vdm_rx(PE *p, uint64_t now, const uint32_t *o, int n)
{
    uint32_t h = o[0], svid = h >> 16; int cmd = (int)(h & 31), typ = (int)(h >> 6 & 3), i;
    if (!(h & (1u << 15))) return;                       /* unstructured: ignore (allowed in PD 2.0) */
    if (typ == 0) {
        if (cmd == V_ATTENTION) { if (svid == SID_DP && n > 1 && p->objpos) dp_status(p, now, o[1]); return; }
        vdm_reply(p, h, 2, 0, 0);                        /* we are nobody's accessory */
        return;
    }
    p->vdue = 0;
    if (typ == 3) { p->vdue = now + T_VDM_BUSY; return; }     /* pe_tick counts the tries */
    if (typ == 2) {
        lg(p, "partner refused step", (uint32_t)p->vs, h);
        if (p->vs == VS_ID && cmd == V_ID) vdm_next(p, now, VS_SVID);        /* some docks only answer the next one */
        else vdm_none(p, "no display mode");
        return;
    }
    switch (cmd) {
    case V_ID: if (p->vs != VS_ID) return;
        for (i = 0; i < 4; i++) p->id[i] = i + 1 < n ? o[i + 1] : 0;
        lg(p, "partner id, product", p->id[0], p->id[2]);
        vdm_next(p, now, VS_SVID); return;
    case V_SVIDS: if (p->vs != VS_SVID) return;
        for (i = 1; i < n; i++) if ((o[i] >> 16) == SID_DP || (o[i] & 0xFFFF) == SID_DP) { vdm_next(p, now, VS_MODE); return; }
        if (n == 7 && (o[6] & 0xFFFF) && ++p->svidBase < 4) { vdm_next(p, now, VS_SVID); return; }  /* more to come */
        vdm_none(p, "partner has no DisplayPort"); return;
    case V_MODES: if (p->vs != VS_MODE || svid != SID_DP) return;
        for (i = 1; i < n; i++) if (o[i] & 1) break;     /* a mode that can be a DP sink */
        if (i >= n) { vdm_none(p, "DisplayPort, but no sink"); return; }
        p->objpos = i; p->dpCap = o[i]; lg(p, "DisplayPort mode", (uint32_t)i, o[i]);
        vdm_next(p, now, VS_ENTER); return;
    case V_ENTER: if (p->vs == VS_ENTER) vdm_next(p, now, VS_STATUS); return;
    case V_STATUS: if (p->vs == VS_STATUS && n > 1) dp_status(p, now, o[1]); return;
    case V_CONFIG: if (p->vs != VS_CONFIG) return;
        if (!(p->conf >> 8)) { p->vs = VS_STATUS; p->vdue = 0; return; }
        p->vs = VS_DP; p->vdue = 0;
        lg(p, "display mode on, conf, status", p->conf, p->status);
        set_dp(p, (p->conf >> 8) == 4 ? 'C' : (p->conf >> 8) == 8 ? 'D' : 'E', (p->status >> 7) & 1, 0); return;
    default: return;
    }
}
static void snk_request(PE *p, uint64_t now, const uint32_t *o)
{   /* the first entry is always 5 V fixed: never ask for anything else */
    uint32_t have = (o[0] & 0x3FF), want = p->snkMa / 10, r;
    if ((o[0] >> 30) || ((o[0] >> 10) & 0x3FF) != 100) { lg(p, "first source entry is not 5 V", o[0], 0); return; }
    r = have < want ? have : want;
    r = (1u << 28) | (1u << 25) | (have < want ? 1u << 26 : 0) | (r << 10) | r;
    if (tx(p, D_REQUEST, &r, 1) != PE_TX_OK) { do_soft_reset(p, now); return; }
    p->rdo = r; p->st = PE_SNK_WAIT_ACCEPT; p->due = now + T_RESP;
}
void pe_rx(PE *p, uint64_t now, uint16_t h, const uint32_t *o)
{
    int type = h & 0x1F, id = (h >> 9) & 7, n = (h >> 12) & 7;
    if (p->st == PE_OFF || p->st == PE_NOPD || p->st == PE_HR_VBUS_OFF || p->st == PE_HR_VBUS_ON) return;
    if (n == 0 && type == C_GOODCRC) return;
    if (n == 0 && type == C_SOFT_RESET) {
        lg(p, "soft reset received", 0, 0);
        proto_reset(p); p->rxid = id; vdm_reset(p);
        (void)ctl(p, C_ACCEPT);
        if (p->src) { p->st = PE_SRC_CAPS; p->due = now + 5; p->tries = 0; } else { p->st = PE_SNK_WAIT_CAPS; p->due = now + T_NO_CAPS; }
        return;
    }
    if (id == p->rxid) return;                           /* repeated, we already have it */
    p->rxid = id;
    if (n) switch (type) {
    case D_SRC_CAPS:
        if (p->src) { (void)ctl(p, C_REJECT); return; }
        lg(p, "source offers", o[0], (uint32_t)n);
        if (!p->contract && !p->dfp && !(h & (1u << 5))) { p->dfp = 1; p->ops->roles(p->ctx, 0, 1); lg(p, "partner already treats us as USB host", 0, 0); }
        snk_request(p, now, o); return;
    case D_REQUEST: {
        uint32_t ma = ((o[0] >> 10) & 0x3FF) * 10; int pos = (int)(o[0] >> 28 & 7);
        if (!p->src) return;
        if (p->st != PE_SRC_WAIT_REQ && p->st != PE_READY && p->st != PE_SRC_CAPS) return;
        p->rdo = o[0];
        if (pos != 1 || ma > p->srcMa) { lg(p, "request refused, mA", (uint32_t)pos, ma); (void)ctl(p, C_REJECT); if (!p->contract) { p->st = PE_SRC_CAPS; p->due = now + T_SRC_CAP; } return; }
        lg(p, "partner takes 5 V, mA", ma, 0);
        if (ctl(p, C_ACCEPT) != PE_TX_OK) { do_soft_reset(p, now); return; }
        p->st = PE_SRC_SUPPLY; p->due = now + 30; return; }
    case D_VDM: vdm_rx(p, now, o, n); return;
    case D_SNK_CAPS: return;
    case D_BIST: return;
    default: return;                                     /* PD 2.0: unknown messages are ignored */
    }
    switch (type) {
    case C_ACCEPT:
        if (p->st == PE_SNK_WAIT_ACCEPT) { p->st = PE_SNK_WAIT_RDY; p->due = now + T_PS; }
        else if (p->st == PE_SOFT_WAIT) { p->tries = 0; if (p->src) { p->st = PE_SRC_CAPS; p->due = now + 5; } else { p->st = PE_SNK_WAIT_CAPS; p->due = now + T_NO_CAPS; } }
        else if (p->st == PE_READY && p->vs == VS_DRSWAP) { p->dfp = 1; p->ops->roles(p->ctx, p->src, 1); lg(p, "we are USB host now", 0, 0); p->vs = VS_IDLE; p->vdue = now + 20; }
        return;
    case C_REJECT:
        if (p->st == PE_SNK_WAIT_ACCEPT) { if (p->contract) ready(p, now); else { p->st = PE_SNK_WAIT_CAPS; p->due = now + T_NO_CAPS; } }
        else if (p->st == PE_READY && p->vs == VS_DRSWAP) vdm_none(p, "partner keeps the USB host role");
        return;
    case C_WAIT:
        if (p->st == PE_SNK_WAIT_ACCEPT) { if (p->contract) ready(p, now); else { p->st = PE_SNK_WAIT_CAPS; p->due = now + T_NO_CAPS; } }
        else if (p->st == PE_READY && p->vs == VS_DRSWAP) p->vdue = now + 100;
        return;
    case C_PS_RDY: if (p->st == PE_SNK_WAIT_RDY) { lg(p, "5 V contract", p->rdo, 0); ready(p, now); } return;
    case C_GET_SRC: if (p->src) { uint32_t s = src_pdo(p); (void)tx(p, D_SRC_CAPS, &s, 1); } else (void)ctl(p, C_REJECT); return;
    case C_GET_SNK: { uint32_t s = snk_pdo(p); (void)tx(p, D_SNK_CAPS, &s, 1); return; }
    case C_DR_SWAP:                                      /* the controller only works as host */
        if (p->st == PE_READY && !p->dfp && p->vs != VS_DP) { if (ctl(p, C_ACCEPT) == PE_TX_OK) { p->dfp = 1; p->ops->roles(p->ctx, p->src, 1); p->vs = VS_IDLE; p->vdue = now + 20; } }
        else (void)ctl(p, C_REJECT);
        return;
    case C_PR_SWAP:                                      /* no swap under way: refuse, then the owner opens the port and comes back as sink */
        (void)ctl(p, C_REJECT);
        if (p->src && p->st == PE_READY) { p->askedSwap = 1; lg(p, "partner wants to supply the power", 0, 0); }
        return;
    case C_VCONN_SWAP: (void)ctl(p, C_REJECT); return;
    default: return;
    }
}
void pe_tick(PE *p, uint64_t now)
{
    if (p->due && now >= p->due) {
        p->due = 0;
        switch (p->st) {
        case PE_SRC_CAPS: {
            uint32_t s = src_pdo(p);
            if (tx(p, D_SRC_CAPS, &s, 1) == PE_TX_OK) { p->st = PE_SRC_WAIT_REQ; p->due = now + T_RESP; p->tries = 0; }
            else if (++p->tries >= MAX_CAPS) { lg(p, "no PD partner, plain USB", 0, 0); p->st = PE_NOPD; }
            else p->due = now + T_SRC_CAP;
            break; }
        case PE_SRC_WAIT_REQ: do_hard_reset(p, now); break;
        case PE_SRC_SUPPLY: if (ctl(p, C_PS_RDY) == PE_TX_OK) ready(p, now); else do_soft_reset(p, now); break;
        case PE_SNK_WAIT_CAPS:
            proto_reset(p);
            if (ctl(p, C_SOFT_RESET) == PE_TX_OK) {
                if (++p->softs > 2) { do_hard_reset(p, now); break; }
                lg(p, "no offer, asked the source to start again", 0, 0); p->st = PE_SOFT_WAIT; p->due = now + T_RESP;
            } else if (++p->tries >= MAX_ASK) { lg(p, "power source without PD", 0, 0); p->st = PE_NOPD; }
            else p->due = now + T_NO_CAPS;
            break;
        case PE_SNK_WAIT_ACCEPT: case PE_SNK_WAIT_RDY: case PE_SOFT_WAIT: do_hard_reset(p, now); break;
        case PE_HR_VBUS_OFF: p->ops->vbus(p->ctx, 0); p->st = PE_HR_VBUS_ON; p->due = now + 800; break;
        case PE_HR_VBUS_ON: p->ops->vbus(p->ctx, 1); start(p, now); p->due = now + 250; break;
        default: break;
        }
    }
    if (p->vdue && now >= p->vdue && p->st == PE_READY) {
        p->vdue = 0;
        if (p->vs == VS_IDLE) vdm_step(p, now);
        else if (++p->vtries > 8) vdm_none(p, "no answer, no display mode");
        else vdm_step(p, now);
    }
}
