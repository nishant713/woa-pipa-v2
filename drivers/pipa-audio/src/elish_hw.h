/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#pragma once
#include <ntddk.h>
#include <stdarg.h>
#include <intrin.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef unsigned char      u8, uint8_t;
typedef unsigned short     u16, uint16_t;
typedef unsigned int       u32, uint32_t;
typedef unsigned long long u64, uint64_t;
typedef signed short       s16;
typedef signed int         s32;
typedef signed long long   s64;

void elish_smc_raw(u64 regs[8]);

#define ELISH_BIT(n) (1u << (n))
#define ELISH_TAG    'AlEh'

/* Logging to \SystemRoot\Temp\elish-audio.log + DbgPrintEx */
void elish_log_init(void);
void elish_log_close(void);
void elish_log(const char *fmt, ...);

/* Timing */
static __inline void elish_spin_us(u32 us)
{
    KeStallExecutionProcessor(us);
}

static __inline void elish_sleep_ms(u32 ms)
{
    LARGE_INTEGER interval;
    interval.QuadPart = -(LONGLONG)ms * 10000LL;
    KeDelayExecutionThread(KernelMode, FALSE, &interval);
}

static __inline u64 elish_now_us(void)
{
    return (u64)KeQueryInterruptTime() / 10ULL;
}

static __inline void elish_dsb(void)
{
    __dsb(_ARM64_BARRIER_SY);
}

static __inline u32 elish_rd32(volatile void *base, u32 off)
{
    return READ_REGISTER_ULONG((volatile ULONG *)((const volatile u8 *)base + off));
}

static __inline void elish_wr32(volatile void *base, u32 off, u32 val)
{
    WRITE_REGISTER_ULONG((volatile ULONG *)((volatile u8 *)base + off), val);
}

static __inline void *elish_map_io(u64 phys, SIZE_T size, BOOLEAN write_combine)
{
    PHYSICAL_ADDRESS pa;
    pa.QuadPart = (LONGLONG)phys;
    return MmMapIoSpace(pa, size, write_combine ? MmWriteCombined : MmNonCached);
}

static __inline void elish_unmap_io(void *va, SIZE_T size)
{
    if (va) MmUnmapIoSpace(va, size);
}

/* File loader from \SystemRoot\System32\drivers\elish-audio\<name> */
u8 *elish_load_fw(const char *name, u32 *out_size);
void elish_free_fw(u8 *buf);

/* APR answer & event callback */
typedef struct {
    u32 opcode;
    u32 token;
    u32 length;
    u32 words[64];
} ELISH_APR_ANSWER;

typedef BOOLEAN (*ELISH_APR_EVENT_FN)(u8 service, u16 port, u32 opcode, u32 token,
                                    const u32 *payload, u32 length);

/* ADSP / GLINK / APR */
BOOLEAN elish_adsp_start(void);
void    elish_adsp_stop(void);
void    elish_adsp_set_events(ELISH_APR_EVENT_FN fn);
void    elish_adsp_pump(void);
BOOLEAN elish_adsp_apr(u8 service, u16 port, u32 token, u32 opcode,
                     const void *payload, u32 length, u32 timeout_ms,
                     ELISH_APR_ANSWER *answer);

/* CS35L41 Stereo Speakers */
BOOLEAN elish_speaker_prepare(void);
BOOLEAN elish_speaker_start(void);
BOOLEAN elish_speaker_volume(u32 attenuation_eighths_db, u32 step_ms);
BOOLEAN elish_speaker_healthy(void);
void    elish_speaker_stop(void);
void    elish_speaker_shutdown(void);
void    elish_speaker_quiesce(void);

/* Sound (SMMU 0x1801 + MI2S2 + AFE 0x1004 + ADM + ASM + WaveRT streaming) */
BOOLEAN elish_sound_open(void);
BOOLEAN elish_sound_open_async(void);
void    elish_sound_close(void);
BOOLEAN elish_sound_start_playback(u8 *cyclic_buf, u32 cyclic_size);
void    elish_sound_stop_playback(void);
u64     elish_sound_get_position(void);
void    elish_sound_set_volume(s32 db_16_16, BOOLEAN muted);
BOOLEAN elish_sound_start_capture(u8 *cyclic_buf, u32 cyclic_size);
void    elish_sound_stop_capture(void);
u64     elish_sound_get_capture_position(void);

/* pipa: sound on the TV (pipa_dpaudio.c) */
void    pipa_dp_init(void);
void    pipa_dp_close(void);
void    pipa_dp_tick(void);
BOOLEAN pipa_dp_event(u32 op, u32 tok, const u32 *pay);
BOOLEAN pipa_dp_start(u8 *cyclic_buf, u32 cyclic_size);
void    pipa_dp_stop(void);
u64     pipa_dp_position(void);
BOOLEAN pipa_dp_connected(void);
BOOLEAN elish_flag(const char *name);

#ifdef __cplusplus
}
#endif
