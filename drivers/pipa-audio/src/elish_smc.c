/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* C version of lgs3137's elish_smc.asm (armasm64 is not available in this clang build):
 * x0..x7 in from regs[], SMC #0, x0, x1, x6, x7 back to regs[]. */
#include "elish_hw.h"

void elish_smc_raw(u64 regs[8])
{
    register u64 x0 __asm__("x0") = regs[0];
    register u64 x1 __asm__("x1") = regs[1];
    register u64 x2 __asm__("x2") = regs[2];
    register u64 x3 __asm__("x3") = regs[3];
    register u64 x4 __asm__("x4") = regs[4];
    register u64 x5 __asm__("x5") = regs[5];
    register u64 x6 __asm__("x6") = regs[6];
    register u64 x7 __asm__("x7") = regs[7];

    __asm__ volatile("smc #0"
                     : "+r"(x0), "+r"(x1), "+r"(x2), "+r"(x3), "+r"(x4), "+r"(x5), "+r"(x6), "+r"(x7)
                     :
                     : "x8", "x9", "x10", "x11", "x12", "x13", "x14", "x15", "x16", "x17", "memory");
    regs[0] = x0;
    regs[1] = x1;
    regs[6] = x6;
    regs[7] = x7;
}
