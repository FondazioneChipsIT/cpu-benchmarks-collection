/* Board support for the Cheshire SoC: UART, the timed region and its cycle
   count, and a UART flush after main returns

   SPDX-License-Identifier: GPL-3.0-or-later */

#include <stdint.h>

#include "chs_bench.h"
#include "dif/uart.h"
#include "params.h"
#include "support.h"
#include "util.h"

static uint64_t cycles_start, cycles;

void
init_board (void)
{
  uart_init (&__uart_base_addr__, chs_bench_core_freq (), __BOOT_BAUDRATE);
}

void __attribute__ ((noinline))
start_trigger (void)
{
  chs_bench_roi_begin ();
  cycles_start = get_mcycle ();
}

void __attribute__ ((noinline))
stop_trigger (void)
{
  cycles = get_mcycle () - cycles_start;
  chs_bench_roi_end ();
}

int __attribute__ ((noinline))
get_ccnt (void)
{
  return (int) cycles;
}

int __real_main (int argc, char *argv[]);

int
__wrap_main (int argc, char *argv[])
{
  int ret = __real_main (argc, argv);
  uart_write_flush (&__uart_base_addr__);
  return ret;
}
