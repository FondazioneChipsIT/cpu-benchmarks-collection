// Copyright 2026 Fondazione Chips-IT.
// Licensed under the Apache License, Version 2.0, see LICENSE for details.
// SPDX-License-Identifier: Apache-2.0
//
// Cheshire helpers shared by the benchmark ports:
// - chs_bench_core_freq(): the core frequency, CHS_CORE_FREQ if defined,
//   otherwise measured against the RTC.
// - chs_bench_roi_begin() / chs_bench_roi_end(): set and clear bit 0 of SoC
//   scratch register CHS_ROI_SCRATCH around the timed region, if defined, for
//   a simulation testbench or profiler to gate on.
// - chs_bench_exit(): flush the UART, report the exit code on SoC scratch
//   register 2 as the Cheshire crt0 does, and halt; callable at any depth.

#ifndef CHS_BENCH_H
#define CHS_BENCH_H

#include <stddef.h>
#include <stdint.h>

#include "dif/clint.h"
#include "dif/uart.h"
#include "params.h"
#include "regs/cheshire.h"

#define CHS_BENCH_REGS ((volatile cheshire__regs_t *)offsetof(cheshire_t, regs))

static inline uint64_t chs_bench_core_freq(void) {
#ifdef CHS_CORE_FREQ
    return CHS_CORE_FREQ;
#else
    uint32_t rtc_freq = CHS_BENCH_REGS->rtc_freq.f.ref_freq;
    return clint_get_core_freq(rtc_freq, 2500);
#endif
}

static inline void chs_bench_roi_begin(void) {
#ifdef CHS_ROI_SCRATCH
    CHS_BENCH_REGS->scratch[CHS_ROI_SCRATCH].w = 1;
#endif
}

static inline void chs_bench_roi_end(void) {
#ifdef CHS_ROI_SCRATCH
    CHS_BENCH_REGS->scratch[CHS_ROI_SCRATCH].w = 0;
#endif
}

static inline void __attribute__((noreturn)) chs_bench_exit(int code) {
    uart_write_flush(&__uart_base_addr__);
    CHS_BENCH_REGS->scratch[2].w = ((uint32_t)code << 1) | 1;
    while (1) asm volatile("wfi");
}

#endif
