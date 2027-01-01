#include "../port.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static int bad; static uint64_t t = 1000;
#define CK(c) do { if (!(c)) { printf("FAIL line %d\n", __LINE__); bad++; } } while (0)
static int go(PORT *p, PORT_IN *i, int ms) { int r = 0; while (ms > 0) { r = port_step(p, i, t); t += 20; ms -= 20; } return r; }
int main(void)
{
    PORT_IN none = { 0, 0, 0, 0x40, 1, 700, 30, 0 }, dev = { 0x49, 8, 0, 0x40, 1, 700, 30, 0 }, chg = { 0x29, 0, 0x10, 0x20, 1, 700, 30, 0 }, x;
    PORT p; int n; memset(&p, 0, sizeof p);
    CK(!go(&p, &none, 500)); CK(!go(&p, &dev, 100)); CK(go(&p, &dev, 100)); CK(go(&p, &dev, 5000));
    x = dev; x.misc |= MISC_VBUS; x.usbin = 0x10; CK(go(&p, &x, 5000));                     /* our own 5 V must not switch it off */
    CK(!go(&p, &none, 20)); CK(!go(&p, &none, 500));
    memset(&p, 0, sizeof p); CK(!go(&p, &chg, 5000));                                      /* charger: never */
    CK(!go(&p, &x, 5000));                                                                 /* source mode but outside voltage: never */
    memset(&p, 0, sizeof p); x = dev; x.src = 0x10; CK(!go(&p, &x, 1000)); x.src = 1; CK(!go(&p, &x, 1000));   /* debug, audio plug */
    x = dev; x.src = 4; CK(go(&p, &x, 1000));
    memset(&p, 0, sizeof p); CK(go(&p, &dev, 500)); x = dev; x.fault = 1; for (n = 0; n < 5000; n++) { x.fault = p.on; port_step(&p, &x, t); t += 20; } CK(p.locked && !p.on && p.faults == 3);
    go(&p, &none, 100); CK(go(&p, &dev, 500));                                             /* replug clears it */
    x = dev; x.ok = 0; CK(go(&p, &x, 100)); CK(!go(&p, &x, 400));
    memset(&p, 0, sizeof p); x = dev; x.soc = 40; CK(!go(&p, &x, 1000)); x = dev; CK(go(&p, &x, 1000)); x.soc = 29; CK(!go(&p, &x, 40)); x.soc = 90; CK(!go(&p, &x, 1000));
    /* random states: while off, 5 V is never switched on with outside voltage or a charger */
    srand(3); memset(&p, 0, sizeof p);
    for (n = 0; n < 2000000; n++) { PORT_IN r; int was = p.on, on; if (n % 13 == 0) { r.misc = rand(); r.src = 1 << (rand() % 6); r.usbin = rand() & 0x10; r.sm = rand(); r.ok = rand() % 20 != 0; r.soc = rand() % 1000; r.temp = 20 + rand() % 40; r.fault = rand() % 50 == 0; }
        on = port_step(&p, &r, t); t += rand() % 40; if (!was && on) CK(r.ok && !(r.usbin & 0x10) && !(r.misc & 0x20) && port_wants_power(&r)); }
    printf(bad ? "port: FAILED %d\n" : "port: all passed\n", bad); return bad != 0;
}
