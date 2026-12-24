/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#pragma once
#include <ntddk.h>
#include <stdarg.h>

typedef unsigned char      u8, uint8_t;
typedef unsigned short     u16, uint16_t;
typedef unsigned int       u32, uint32_t;
typedef unsigned long long u64, uint64_t;
typedef signed short       s16;
typedef signed int         s32;
typedef signed long long   s64;

#define ELISH_BIT(n) (1u << (n))
#define ELISH_TAG    'SnBD'

void elish_log_init(void);
void elish_log_close(void);
void elish_log(const char *fmt, ...);

static __inline void elish_spin_us(u32 us) { KeStallExecutionProcessor(us); }
static __inline void elish_sleep_ms(u32 ms) {
    LARGE_INTEGER iv; iv.QuadPart = -(LONGLONG)ms * 10000LL;
    KeDelayExecutionThread(KernelMode, FALSE, &iv);
}
static __inline u64 elish_now_us(void) { return (u64)KeQueryInterruptTime() / 10ULL; }
#ifdef _MSC_VER
#include <intrin.h>
static __inline void elish_dsb(void) { __dsb(_ARM64_BARRIER_SY); }
#else
static __inline void elish_dsb(void) { __asm__ volatile("dsb sy" ::: "memory"); }
#endif
static __inline u32 elish_rd32(volatile void *base, u32 off) {
    return READ_REGISTER_ULONG((volatile ULONG *)((const volatile u8 *)base + off));
}
static __inline void elish_wr32(volatile void *base, u32 off, u32 val) {
    WRITE_REGISTER_ULONG((volatile ULONG *)((volatile u8 *)base + off), val);
}
static __inline void *elish_map_io(u64 phys, SIZE_T size, BOOLEAN wc) {
    PHYSICAL_ADDRESS pa; pa.QuadPart = (LONGLONG)phys;
    return MmMapIoSpace(pa, size, wc ? MmWriteCombined : MmNonCached);
}
static __inline void elish_unmap_io(void *va, SIZE_T size) {
    if (va) MmUnmapIoSpace(va, size);
}

u8  *elish_load_fw(const char *name, u32 *out_size);
void elish_free_fw(u8 *buf);

typedef struct { u32 opcode, token, length; u32 words[64]; } ELISH_APR_ANSWER;
typedef BOOLEAN (*ELISH_APR_EVENT_FN)(u8 service, u16 port, u32 opcode, u32 token, const u32 *payload, u32 length);

typedef void (*ELISH_QRTR_RX_FN)(u32 type, u32 snode, u32 sport, u32 dport, const u8 *payload, u32 len);
typedef void (*ELISH_FRPC_RX_FN)(const u8 *payload, u32 len);

BOOLEAN elish_slpi_start(void);
void    elish_slpi_stop(void);
void    elish_slpi_pump(void);
void    elish_slpi_set_qrtr_rx(ELISH_QRTR_RX_FN fn);
void    elish_slpi_set_fastrpc_rx(ELISH_FRPC_RX_FN fn);
BOOLEAN elish_qrtr_send(u32 type, u32 src_port, u32 dst_node, u32 dst_port, const void *payload, u32 len);
BOOLEAN elish_fastrpc_ready(void);
BOOLEAN elish_fastrpc_send(const void *data, u32 len);

void    elish_sns_init(void);
void    elish_sns_publish_tftp(void);
void    elish_sns_on_qrtr(u32 type, u32 snode, u32 sport, u32 dport, const u8 *payload, u32 len);
void    elish_sns_tick(void);

void    elish_fastrpc_on_rx(const u8 *data, u32 len);
void    elish_fastrpc_try_start(void);
void    elish_fastrpc_stop(void);
void    elish_fastrpc_log_stats(void);

NTSTATUS elish_hid_init(PVOID WdfDevicePtr);
void     elish_hid_stop(void);
void     elish_hid_submit_sensor(u32 kind, s32 v0, s32 v1, s32 v2);
void     elish_hid_submit_quat(s32 qx, s32 qy, s32 qz, s32 qw, u32 accuracy);
