#pragma once
#include <ntddk.h>
#include <wdf.h>
#include <ntstrsafe.h>

/* Logging */
VOID LogFlush(VOID);
VOID LogLine(PCSTR fmt, ...);

/* MMIO & Sleep */
PUCHAR MapPhys(ULONGLONG pa, SIZE_T len);
VOID   UnmapPhys(PUCHAR p, SIZE_T len);
ULONG  R32(PUCHAR base, ULONG off);
VOID   W32(PUCHAR base, ULONG off, ULONG val);
VOID   MsSleep(ULONG ms);

/* Polling & Clock Helpers */
BOOLEAN PollZeroMask(PUCHAR base, ULONG off, ULONG mask, ULONG maxUs, ULONG *lastVal);
BOOLEAN PollSetMask(PUCHAR base, ULONG off, ULONG mask, ULONG maxUs, ULONG *lastVal);
BOOLEAN EnableBranch(PUCHAR base, PCSTR name, ULONG off, ULONG timeoutUs);
BOOLEAN ConfigRcgRaw(PUCHAR camcc, PCSTR name, ULONG rcgrOff, ULONG cfgVal, BOOLEAN hasMnd);

/* TLMM & PEP */
VOID     TlmmDump(PCSTR tag, ULONG pin);
VOID     TlmmSave(ULONG pin, ULONG *ctl, ULONG *io);
VOID     TlmmRestore(ULONG pin, ULONG ctl, ULONG io);
VOID     TlmmSetFunc(ULONG pin, ULONG func, ULONG pull, ULONG drv);
VOID     TlmmSetGpioOut(ULONG pin, ULONG val, ULONG pull, ULONG drv);
VOID     ProbeCameraPowerRails(VOID);
NTSTATUS PepVoteCameraRail(PCSTR pppName, BOOLEAN enable, ULONG microvolts, ULONG mode);

/* Common Stage 1 clock/CCI bring-up & CCI read/write */
#define GCC_CAM_PA     0x0010B000ull
#define GCC_CAM_SZ     0x1000
#define CAMCC_PA       0x0AD00000ull
#define CAMCC_SZ       0x10000
#define CCI1_PA        0x0AC50000ull
#define CCI1_SZ        0x1000

BOOLEAN  EnableCameraClocksAndPower(PUCHAR gcc, PUCHAR camcc);
BOOLEAN  CciResetAndInit(PUCHAR cci, ULONG master, BOOLEAN fastMode);
NTSTATUS CciReadReg16(PUCHAR cci, ULONG master, UCHAR addr7, USHORT reg16, UCHAR *valOut, ULONG *irqLog);
NTSTATUS CciWriteReg8(PUCHAR cci, ULONG master, UCHAR addr7, USHORT reg16, UCHAR val8, ULONG *irqLog);
NTSTATUS CciWriteReg16(PUCHAR cci, ULONG master, UCHAR addr7, USHORT reg16, USHORT val16, ULONG *irqLog);

/* Stage 2 Entry */
VOID RunStage2Capture(ULONG tpgMode, ULONG skipSmmu);

/* Stage 3 streaming (Claude, 14 Dec 2026) - camss_stage2.c */
#include "pipacam_ioctl.h"
extern volatile LONG g_camHwBusy;
VOID     CamStreamInit(VOID);
NTSTATUS CamStreamStart(const PIPACAM_CTRL *c);
VOID     CamStreamStop(VOID);
VOID     CamStreamSetCtrl(const PIPACAM_CTRL *c);
NTSTATUS CamStreamGetFrame(ULONG lastSeq, PUCHAR out, ULONG outLen, ULONG *written);
VOID     CamStreamGetStatus(PIPACAM_STATUS *s);
VOID     CamStreamCleanup(VOID);
