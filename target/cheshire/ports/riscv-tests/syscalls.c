// Copyright 2026 Fondazione Chips-IT.
// Licensed under the Apache License, Version 2.0, see LICENSE for details.
// SPDX-License-Identifier: Apache-2.0
//
// Cheshire support for the riscv-tests benchmarks: setStats() counters and
// timed region, UART set-up and flush, thread_entry() before main, exit()
// reporting its code on SoC scratch register 2, and a heap after .bss.

#include <stddef.h>
#include <stdint.h>

#include "chs_bench.h"
#include "dif/uart.h"
#include "params.h"
#include "printf.h"
#include "util.h"

static uint64_t cycles_start, instret_start;

void setStats(int enable)
{
  uint64_t cycles = read_csr(mcycle);
  uint64_t instret = read_csr(minstret);

  if (enable) {
    chs_bench_roi_begin();
    cycles_start = cycles;
    instret_start = instret;
  } else {
    chs_bench_roi_end();
    printf("mcycle = %lu\nminstret = %lu\n", (unsigned long)(cycles - cycles_start),
           (unsigned long)(instret - instret_start));
  }
}

void __attribute__((weak)) thread_entry(int cid, int nc)
{
  (void)cid;
  (void)nc;
}

int __attribute__((weak)) main(int argc, char **argv)
{
  (void)argc;
  (void)argv;
  printf("Implement main(), foo!\n");
  return -1;
}

extern char __bss_end[];

void *__attribute__((used)) _sbrk(ptrdiff_t incr)
{
  static char *brk = __bss_end;
  char *old = brk;
  brk += incr;
  return old;
}

void exit(int code)
{
  uart_write_flush(&__uart_base_addr__);
  CHS_BENCH_REGS->scratch[2].w = ((uint32_t)code << 1) | 1;
  while (1)
    asm volatile("wfi");
}

int __real_main(int argc, char **argv);

int __wrap_main(int argc, char **argv)
{
  uart_init(&__uart_base_addr__, chs_bench_core_freq(), __BOOT_BAUDRATE);
  thread_entry(0, 1);
  int ret = __real_main(argc, argv);
  uart_write_flush(&__uart_base_addr__);
  return ret;
}
