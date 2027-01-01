// Pure decision logic of pipabtn (also compiled by tests/test.c).
// hidinterrupt flips one bit per interrupt and never reads the button, so one lost edge inverts it for good.
// Bits of its report: 0 power, 1 volume up, 2 volume down. TRUTH bits come from the PMIC (power, volume down).
#ifndef BTNCORE_H
#define BTNCORE_H
#define BTN_MASK 0x05u            /* bits with a readable real state */
#define BTN_LATE_MS 1000u         /* a release edge can come this long after the poll already reported the release */
typedef struct { unsigned char raw, out, up, owed; unsigned int owedAt; } BTN_CORE;   /* up: seen released at the last poll; owed: release delivered by the poll, its edge not seen yet */
// one report from hidinterrupt. ok = the real state could be read. Returns the number of reports to deliver (1 or 2)
static __inline int BtnOnReport(BTN_CORE *s, unsigned char raw, int ok, unsigned char truth, unsigned int now, unsigned char res[2])
{
    unsigned char changed = (unsigned char)(raw ^ s->raw), want, missed;
    s->raw = raw; s->up = 0;
    if (s->owed && now - s->owedAt > BTN_LATE_MS) s->owed = 0;
    if (!ok) { s->out = raw; res[0] = raw; return 1; }
    want = (unsigned char)((raw & ~BTN_MASK) | (truth & BTN_MASK));
    missed = (unsigned char)(changed & BTN_MASK & ~(want ^ s->out));   /* an edge came, but the state is what was last delivered: a whole pair was merged */
    missed &= (unsigned char)~(s->owed & ~want);          /* that edge is the late release, not a new tap (seen on the tablet 1 Jan 21:51) */
    s->owed &= (unsigned char)~changed;
    s->out = want; res[0] = want;
    if (!missed) return 1;
    res[0] = (unsigned char)(want ^ missed); res[1] = want;
    return 2;
}
// called while a readable button counts as pressed: 1 = deliver *res (a release was missed)
static __inline int BtnOnPoll(BTN_CORE *s, int ok, unsigned char truth, unsigned int now, unsigned char *res)
{
    unsigned char gone;
    if (!ok) return 0;
    gone = (unsigned char)(s->out & BTN_MASK & ~truth);
    { unsigned char prev = s->up; s->up = gone; gone &= prev; }   /* released at two polls in a row: gives the edge 150 ms to arrive by itself */
    if (!gone) return 0;
    s->owed |= gone; s->owedAt = now;
    s->out = (unsigned char)(s->out & ~gone); *res = s->out; return 1;
}
#endif
