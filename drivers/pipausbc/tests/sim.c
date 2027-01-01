/* Runs pe.c against simulated partners: dongles, docks, chargers, silent devices, lossy cables. */
#include "../pe.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static int verbose, fails;
typedef struct { uint16_t h; uint32_t o[7]; uint64_t at; } M;
typedef struct {
    const char *name; int pd, src, dp, receptacle, lateHpd, noId, busy, refuseDr, isDfp, loss, dieAfterCaps, badReq, hv, softreset, prswap, old;
    PE pe; uint64_t now; M q[64]; int qn; unsigned id; int lastRx; int pins, hpd, vbusOff, hr, vbus, busyLeft, sentReqHigh; int entered; uint64_t capsAt; int contract; int swapped;
    unsigned rnd; int maxMaAsked, badVolt;
} S;
static uint32_t rnd(S *s) { s->rnd = s->rnd * 1103515245u + 12345u; return s->rnd >> 16; }
static void post(S *s, int type, const uint32_t *o, int n, int delay)
{
    M *m = &s->q[s->qn++]; if (s->qn >= 64) { printf("queue\n"); exit(1); }
    m->h = (uint16_t)(type | (1u << 6) | (s->isDfp ? 32 : 0) | (s->src ? 256 : 0) | (s->id << 9) | (n << 12)); s->id = (s->id + 1) & 7;
    memset(m->o, 0, sizeof m->o); if (n) memcpy(m->o, o, n * 4); m->at = s->now + delay;
}
#define VH(sv,pos,t,c) (((uint32_t)(sv) << 16) | 0x8000u | ((pos) << 8) | ((t) << 6) | (c))
static int s_send(void *x, uint16_t h, const uint32_t *o, int n)
{
    S *s = x; int type = h & 31, id = h >> 9 & 7; uint32_t r[7];
    if (verbose) printf("  %6llu tx %s%d %08x %08x\n", (unsigned long long)s->now, n ? "D" : "C", type, n ? o[0] : 0, n > 1 ? o[1] : 0);
    if (!s->pd) return PE_TX_FAIL;
    if (s->loss && (int)(rnd(s) % 100) < s->loss) return PE_TX_FAIL;                      /* all retries lost */
    if (n == 0 && type == 13) { s->id = 0; s->lastRx = id; post(s, 3, 0, 0, 3); if (s->old == 2) s->q[--s->qn].at = 0; else if (s->src) { s->contract = 0; s->capsAt = s->now + 20; } return PE_TX_OK; }
    if (id == s->lastRx) return PE_TX_OK;
    s->lastRx = id;
    if (n && type == 1) {
        if (s->dieAfterCaps) return PE_TX_OK;
        if (((o[0] >> 10) & 0x3FF) != 100) s->badVolt = 1;
        r[0] = (1u << 28) | ((s->badReq && !s->sentReqHigh ? 300u : 90u) << 10) | 90u; s->sentReqHigh = 1; post(s, 2, r, 1, 5);
    } else if (n && type == 2) {
        int ma = (o[0] >> 10 & 0x3FF) * 10; if ((o[0] >> 28 & 7) != 1) s->badVolt = 1; if (ma > s->maxMaAsked) s->maxMaAsked = ma;
        post(s, 3, 0, 0, 3); post(s, 6, 0, 0, 40); s->contract = 1;
    } else if (n == 0 && type == 6) s->contract = 1;
    else if (n == 0 && type == 9) { if (s->refuseDr) post(s, 4, 0, 0, 3); else { post(s, 3, 0, 0, 3); s->isDfp = !s->isDfp; s->swapped = 1; } }
    else if (n && type == 15) {
        int cmd = o[0] & 31; uint32_t sv = o[0] >> 16; if ((o[0] >> 6 & 3) != 0 || s->isDfp) return PE_TX_OK;   /* a host does not answer these */
        if (s->busyLeft > 0) { s->busyLeft--; r[0] = (o[0] & ~0xC0u) | 0xC0u; post(s, 15, r, 1, 4); return PE_TX_OK; }
        r[0] = (o[0] & ~0xC0u) | 0x40u;
        switch (cmd) {
        case 1: if (s->noId) { r[0] |= 0x80; r[0] &= ~0x40u; post(s, 15, r, 1, 4); break; } r[1] = 0x6C0005ACu; r[2] = 0; r[3] = 0x14600000; post(s, 15, r, 4, 6); break;
        case 2: r[1] = s->dp ? 0xFF018087u : 0x80870000u; r[2] = 0; post(s, 15, r, 3, 4); break;
        case 3: r[1] = s->receptacle ? 0x000C0045u : 0x00000C05u; post(s, 15, r, 2, 4); break;
        case 4: s->entered = 1; post(s, 15, r, 1, 4); break;
        case 16: r[1] = s->lateHpd ? 0x08 : 0x9A; post(s, 15, r, 2, 4); if (s->lateHpd) { uint32_t a[2] = { VH(0xFF01, 1, 0, 6), 0x9A }; post(s, 15, a, 2, 900); } break;
        case 17: { int pins = o[1] >> 8 & 0xFF; if (pins && !(pins & 0x0C)) printf("bad pins\n"), fails++; post(s, 15, r, 1, 4);
            if (pins && !s->lateHpd) { uint32_t a[2] = { VH(0xFF01, 1, 0, 6), 0x1A }; post(s, 15, a, 2, 1500); a[1] = 0x9A; post(s, 15, a, 2, 1800); a[1] = 0x19A; post(s, 15, a, 2, 2100); } break; }
        default: (void)sv; r[0] = (o[0] & ~0xC0u) | 0x80u; post(s, 15, r, 1, 4);
        }
    }
    return PE_TX_OK;
}
static void s_hr(void *x) { S *s = x; s->hr++; s->qn = 0; s->id = 0; s->lastRx = -1; s->contract = 0; s->isDfp = s->src; if (s->src) { s->capsAt = s->now + 900; } }
static void s_vbus(void *x, int on) { S *s = x; if (!on) { s->vbusOff++; s->qn = 0; s->id = 0; s->lastRx = -1; } s->vbus = on; }
static void s_roles(void *x, int a, int b) { (void)x; (void)a; (void)b; }
static void s_dp(void *x, int p, int h, int i) { S *s = x; s->pins = p; s->hpd = h; if (verbose) printf("  %6llu DP pins %c hpd %d irq %d\n", (unsigned long long)s->now, p ? p : '-', h, i); }
static void s_log(void *x, const char *w, uint32_t a, uint32_t b) { S *s = x; if (verbose) printf("  %6llu %s %x %x\n", (unsigned long long)s->now, w, a, b); }
static const PE_OPS ops = { s_send, s_hr, s_vbus, s_roles, s_dp, s_log };
static void run(S *s, int ms)
{
    int i; pe_init(&s->pe, &ops, s, 1500, 3000); s->lastRx = -1; s->vbus = 1; s->busyLeft = s->busy; s->now = 1000; s->isDfp = s->src;
    if (!s->rnd) s->rnd = 7;
    pe_attach(&s->pe, !s->src, s->now); s->capsAt = s->now + 200;
    for (; ms-- > 0; s->now++) {
        if (s->old && s->now == 1000) { s->contract = 1; s->isDfp = 0; }                    /* contract and host role from before the driver's start */
        if (s->src && s->pd && !s->contract && s->now >= s->capsAt) {                      /* partner is the power source */
            uint32_t c[4] = { 0x2F01912Cu | (1u << 25), 0x0002D12Cu, 0x0003C0E1u, 0 }; s->capsAt = s->now + 150; s->id = s->id; post(s, 1, c, s->hv ? 3 : 1, 0);
        }
        if (s->softreset && s->now == 3000) { s->qn = 0; s->id = 0; s->lastRx = -1; post(s, 13, 0, 0, 0); s->contract = 0; if (s->src) s->capsAt = s->now + 20; }
        if (s->prswap && s->now == 5000) post(s, 10, 0, 0, 0);                              /* hub got its own power */
        for (i = 0; i < s->qn; i++) if (s->q[i].at <= s->now) { M m = s->q[i]; memmove(&s->q[i], &s->q[i + 1], (--s->qn - i) * sizeof(M));
            if (verbose) printf("  %6llu rx %s%d %08x %08x\n", (unsigned long long)s->now, m.h >> 12 ? "D" : "C", m.h & 31, m.o[0], m.o[1]);
            if (s->loss && (int)(rnd(s) % 100) < s->loss) { i--; continue; }
            pe_rx(&s->pe, s->now, m.h, m.o); i--; }
        pe_tick(&s->pe, s->now);
    }
}
static void check(S *s, int ms, int pins, int hpd, int contract)
{
    int ok; if (verbose) printf("== %s\n", s->name); run(s, ms);
    ok = s->pins == pins && s->hpd == hpd && s->pe.contract == contract && !s->badVolt && s->maxMaAsked <= 3000;
    printf("%-46s %s  pins %c hpd %d contract %d st %d vs %d hard resets %d\n", s->name, ok ? "ok  " : "FAIL", s->pins ? s->pins : '-', s->hpd, s->pe.contract, s->pe.st, s->pe.vs, s->hr);
    if (!ok) fails++;
}
int main(int c, char **v)
{
    int i, good = 0; verbose = c > 1 && !strcmp(v[1], "-v");
    { S s = { "USB stick, no PD" }; check(&s, 10000, 0, 0, 0); }
    { S s = { "USB hub with PD, no display", .pd = 1 }; check(&s, 5000, 0, 0, 1); }
    { S s = { "HDMI dongle (receptacle style caps)", .pd = 1, .dp = 1, .receptacle = 1 }; check(&s, 6000, 'D', 1, 1); }
    { S s = { "DP cable (plug style caps)", .pd = 1, .dp = 1 }; check(&s, 6000, 'D', 1, 1); }
    { S s = { "dongle, monitor plugged in later", .pd = 1, .dp = 1, .receptacle = 1, .lateHpd = 1 }; check(&s, 6000, 'D', 1, 1); }
    { S s = { "dongle that refuses identity", .pd = 1, .dp = 1, .noId = 1 }; check(&s, 6000, 'D', 1, 1); }
    { S s = { "dongle that is busy 4 times", .pd = 1, .dp = 1, .busy = 4 }; check(&s, 6000, 'D', 1, 1); }
    { S s = { "asks for 3 A first", .pd = 1, .dp = 1, .badReq = 1 }; check(&s, 6000, 'D', 1, 1); }
    { S s = { "takes caps, never asks (stuck chip)", .pd = 1, .dieAfterCaps = 1 }; check(&s, 12000, 0, 0, 0); }
    { S s = { "charger with 9 V and 15 V", .pd = 1, .src = 1, .hv = 1, .refuseDr = 1 }; check(&s, 5000, 0, 0, 1); }
    { S s = { "dock with charger, gives us the host role", .pd = 1, .src = 1, .hv = 1, .dp = 1, .receptacle = 1 }; check(&s, 6000, 'D', 1, 1); }
    { S s = { "charger without PD", .src = 1 }; check(&s, 5000, 0, 0, 0); }
    { S s = { "soft reset in the middle", .pd = 1, .dp = 1, .softreset = 1 }; check(&s, 8000, 'D', 1, 1); }
    { S s = { "dock soft reset in the middle", .pd = 1, .src = 1, .dp = 1, .softreset = 1 }; check(&s, 8000, 'D', 1, 1); }
    { S s = { "hub gets its own power while in use", .pd = 1, .dp = 1, .receptacle = 1, .prswap = 1 }; check(&s, 8000, 'D', 1, 1); if (!s.pe.askedSwap) { printf("swap wish not seen\n"); fails++; }
      s.qn = 0; s.src = 1; s.isDfp = 1; s.id = 0; s.prswap = 0; pe_detach(&s.pe); if (s.pins) { printf("picture not withdrawn\n"); fails++; }
      s.contract = 0; s.entered = 0; s.maxMaAsked = 0; s.name = "  the same hub, back as power source"; check(&s, 6000, 'D', 1, 1); }
    { S s = { "powered hub, contract from before our start", .pd = 1, .src = 1, .dp = 1, .receptacle = 1, .old = 1 }; check(&s, 8000, 'D', 1, 1); }
    { S s = { "  the same, hub ignores the soft reset", .pd = 1, .src = 1, .dp = 1, .receptacle = 1, .old = 2 }; check(&s, 12000, 'D', 1, 1); }
    { S s = { "plain charger: PD part goes to sleep", .src = 1 }; check(&s, 8000, 0, 0, 0); if (s.pe.st != PE_NOPD) { printf("still polling\n"); fails++; } }
    for (i = 1; i <= 200; i++) { S s = { "lossy", .pd = 1, .dp = 1, .receptacle = 1, .loss = 8, .rnd = (unsigned)i * 77777u, .src = i & 1 }; run(&s, 15000); good += s.pins == 'D' && !s.badVolt; }
    printf("lossy cable (8 %% of messages lost): display mode reached %d of 200\n", good);
    printf(fails ? "FAILED %d\n" : "all passed\n", fails); return fails != 0;
}
