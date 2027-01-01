/* USB Power Delivery 2.0 policy engine for one port, cut down to what the tablet needs:
 *  - source (tablet powers a dongle): offer 5 V only, accept only that
 *  - sink (charger or dock powers the tablet): only ever ask for the 5 V entry
 *  - as USB host: find DisplayPort alternate mode, enter it, follow the monitor's plug state
 * Portable C, no OS calls: the owner passes time and messages in, and sends through the callbacks. */
#ifndef PE_H
#define PE_H
#include <stdint.h>
enum { PE_TX_OK = 0, PE_TX_FAIL = 1, PE_TX_BUSY = 2 };
typedef struct {
    int  (*send)(void *ctx, uint16_t hdr, const uint32_t *obj, int n);   /* returns when GoodCRC came or not */
    void (*hard_reset)(void *ctx);                                       /* send the hard reset signal */
    void (*vbus)(void *ctx, int on);                                     /* only called as source */
    void (*roles)(void *ctx, int src, int dfp);                          /* roles the PHY puts in GoodCRC */
    void (*dp)(void *ctx, int pins, int hpd, int irq);                   /* pins 0 = no DP; 'C','D','E' */
    void (*log)(void *ctx, const char *what, uint32_t a, uint32_t b);
} PE_OPS;
enum { PE_OFF, PE_SRC_CAPS, PE_SRC_WAIT_REQ, PE_SRC_SUPPLY, PE_SNK_WAIT_CAPS, PE_SNK_WAIT_ACCEPT, PE_SNK_WAIT_RDY, PE_READY,
       PE_HR_VBUS_OFF, PE_HR_VBUS_ON, PE_SOFT_WAIT, PE_NOPD };
enum { VS_IDLE, VS_DRSWAP, VS_ID, VS_SVID, VS_MODE, VS_ENTER, VS_STATUS, VS_CONFIG, VS_DP, VS_NONE };
typedef struct {
    const PE_OPS *ops; void *ctx;
    int st, vs, src, dfp, usbHost;      /* usbHost: the controller really is a host, needed for alternate modes */
    int contract, tries, vtries, hr, softs;
    uint64_t due, vdue;                 /* ms, 0 = none */
    unsigned txid; int rxid;
    uint32_t srcMa, snkMa, dpCap, conf, status, id[4], rdo;
    int objpos, svidBase, sentStatus;
    int pins, hpd;
    int askedSwap;                      /* partner has power now and wants to supply us: the owner re-plugs the port as sink */
} PE;
void pe_init(PE *p, const PE_OPS *ops, void *ctx, uint32_t srcMa, uint32_t snkMa);
void pe_attach(PE *p, int src, uint64_t now);
void pe_detach(PE *p);
void pe_rx(PE *p, uint64_t now, uint16_t hdr, const uint32_t *obj);
void pe_rx_hard_reset(PE *p, uint64_t now);
void pe_tick(PE *p, uint64_t now);
#endif
