// regs[0..6] = x0..x6 in; SMC #0; x0..x6 back.
#include <ntddk.h>
VOID ElishSmc(ULONG64 *regs)
{
    register ULONG64 x0 __asm__("x0") = regs[0];
    register ULONG64 x1 __asm__("x1") = regs[1];
    register ULONG64 x2 __asm__("x2") = regs[2];
    register ULONG64 x3 __asm__("x3") = regs[3];
    register ULONG64 x4 __asm__("x4") = regs[4];
    register ULONG64 x5 __asm__("x5") = regs[5];
    register ULONG64 x6 __asm__("x6") = regs[6];
    __asm__ volatile("smc #0"
                     : "+r"(x0), "+r"(x1), "+r"(x2), "+r"(x3), "+r"(x4), "+r"(x5), "+r"(x6)
                     :
                     : "x7", "x8", "x9", "x10", "x11", "x12", "x13", "x14", "x15", "x16", "x17", "memory");
    regs[0] = x0; regs[1] = x1; regs[2] = x2; regs[3] = x3; regs[4] = x4; regs[5] = x5; regs[6] = x6;
}
