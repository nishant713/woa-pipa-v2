/* When may the tablet put 5 V on the USB-C port? Pure logic, tested on the host (tests/port_test.c). */
#ifndef PORT_H
#define PORT_H
#include <stdint.h>
#define MISC_ATTACHED  0x01
#define MISC_CC2       0x02     /* set: plug upside down */
#define MISC_VBUS      0x20     /* voltage on the port */
#define MISC_SOURCE    0x40     /* the other side wants power from us */
#define USBIN_PLUGIN   0x10     /* 0x1310: outside voltage present */
#define SM_VSAFE0V     0x40     /* 0x150A */
typedef struct {
    uint8_t misc, src, usbin, sm;       /* 0x150B 0x1508 0x1310 0x150A */
    int ok;                             /* all registers read, and read twice the same */
    int soc;                            /* 0.1 % */
    int temp;                           /* battery, C */
    int fault;                          /* boost reports overload or failure */
} PORT_IN;
typedef struct { int on; uint64_t since, onAt, retryAt; int faults, locked; const char *why; } PORT;
int port_wants_power(const PORT_IN *i); /* the partner is a device that needs power */
int port_step(PORT *p, const PORT_IN *i, uint64_t now);  /* returns wanted 5 V state */
#endif
