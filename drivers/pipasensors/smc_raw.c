/* pipa: C version of dby_smc.asm (no armasm64 here). regs[0..7] = x0..x7 in; after SMC #0
 * x0,x1 and x6,x7 are written back, as the asm did. */
#include <ntddk.h>
void elish_smc_raw(unsigned long long *regs)
{
    register unsigned long long x0 __asm__("x0") = regs[0];
    register unsigned long long x1 __asm__("x1") = regs[1];
    register unsigned long long x2 __asm__("x2") = regs[2];
    register unsigned long long x3 __asm__("x3") = regs[3];
    register unsigned long long x4 __asm__("x4") = regs[4];
    register unsigned long long x5 __asm__("x5") = regs[5];
    register unsigned long long x6 __asm__("x6") = regs[6];
    register unsigned long long x7 __asm__("x7") = regs[7];
    __asm__ volatile("smc #0"
                     : "+r"(x0), "+r"(x1), "+r"(x2), "+r"(x3), "+r"(x4), "+r"(x5), "+r"(x6), "+r"(x7)
                     :
                     : "x8", "x9", "x10", "x11", "x12", "x13", "x14", "x15", "x16", "x17", "memory");
    regs[0] = x0; regs[1] = x1; regs[6] = x6; regs[7] = x7;
}
