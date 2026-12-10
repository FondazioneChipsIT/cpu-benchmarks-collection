/* Board support for the Cheshire SoC: UART, the timed region, and the cycle
   and retired-instruction counts of the timed region

   SPDX-License-Identifier: GPL-3.0-or-later */

#include <stdint.h>

#include "dif/uart.h"
#include "params.h"
#include "printf.h"
#include "support.h"
#include "util.h"

static uint64_t cycles_start, instret_start;

static inline uint64_t
get_minstret (void)
{
  uint64_t minstret;
  asm volatile ("csrr %0, minstret" : "=r"(minstret)::"memory");
  return minstret;
}

void
initialise_board (void)
{
  uart_init (&__uart_base_addr__, chs_bench_core_freq (), __BOOT_BAUDRATE);
}

void __attribute__ ((noinline))
start_trigger (void)
{
  chs_bench_roi_begin ();
  cycles_start = get_mcycle ();
  instret_start = get_minstret ();
}

void __attribute__ ((noinline))
stop_trigger (void)
{
  uint64_t cycles = get_mcycle () - cycles_start;
  uint64_t instret = get_minstret () - instret_start;
  chs_bench_roi_end ();

  printf ("cycles=%llu instret=%llu\r\n", (unsigned long long) cycles,
          (unsigned long long) instret);
  uart_write_flush (&__uart_base_addr__);
}
