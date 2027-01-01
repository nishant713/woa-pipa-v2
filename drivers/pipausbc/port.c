#include "port.h"
int port_wants_power(const PORT_IN *i)
{
    int s = i->src & 0x1F;
    return i->ok && (i->misc & MISC_ATTACHED) && (i->misc & MISC_SOURCE) && (s == 0x08 || s == 0x04);  /* Rd, or Rd with Ra */
}
int port_step(PORT *p, const PORT_IN *i, uint64_t now)
{
    if (!i->ok) { p->since = 0; if (!p->on) return 0; if (!p->retryAt) p->retryAt = now + 200; if (now < p->retryAt) return 1; p->on = 0; p->retryAt = 0; p->why = "registers unreadable"; return 0; }
    if (p->on) {
        p->retryAt = 0;
        if (!port_wants_power(i)) { p->on = 0; p->since = 0; p->faults = 0; p->why = "unplugged"; return 0; }
        if (i->fault) { p->on = 0; p->since = 0; p->why = "overload"; if (++p->faults >= 3) p->locked = 1; p->retryAt = now + 2000; return 0; }
        if (i->soc < 30) { p->on = 0; p->locked = 1; p->why = "battery low"; return 0; }
        if (i->temp >= 55) { p->on = 0; p->locked = 1; p->why = "battery hot"; return 0; }
        return 1;
    }
    if (!port_wants_power(i)) { p->since = 0; p->locked = 0; p->faults = 0; p->retryAt = 0; return 0; }
    if (p->locked || now < p->retryAt) return 0;
    if ((i->usbin & USBIN_PLUGIN) || (i->misc & MISC_VBUS)) { p->since = 0; p->why = "outside voltage on the port"; return 0; }
    if (i->soc < 50 || i->temp >= 50) { p->why = "battery low or hot"; return 0; }
    if (i->fault) { p->since = 0; return 0; }
    if (!p->since) { p->since = now; return 0; }
    if (now - p->since < 100) return 0;                 /* steady for 100 ms */
    p->on = 1; p->onAt = now; p->retryAt = 0; p->why = "device plugged in";
    return 1;
}
