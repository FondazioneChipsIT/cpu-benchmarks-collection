/* SPDX-License-Identifier: BSD-2-Clause */

/*
 *  COPYRIGHT (c) 1989-2012.
 *  On-Line Applications Research Corporation (OAR).
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 * 1. Redistributions of source code must retain the above copyright
 *    notice, this list of conditions and the following disclaimer.
 * 2. Redistributions in binary form must reproduce the above copyright
 *    notice, this list of conditions and the following disclaimer in the
 *    documentation and/or other materials provided with the distribution.
 *
 * THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS"
 * AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 * IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
 * ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT OWNER OR CONTRIBUTORS BE
 * LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR
 * CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF
 * SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
 * INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN
 * CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE)
 * ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE
 * POSSIBILITY OF SUCH DAMAGE.
 */

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

/*
 * RTEMS ELF loader for MAGIA (GVSoC) over the shared memory (UMA): see the
 * comment before Init() below.
 */

#include <rtems.h>
#include <tmacros.h>

#include <errno.h>
#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <rtems/magia_elf_loader.h>


const char rtems_test_name[] = "ELF LOADER";

/*
 * Generic MAGIA test runner: loads the embedded MAGIA ELF (any magia-sdk test,
 * e.g. the mesh tests) into the shared L2, writes its entry point and enables
 * the fetch, then waits. MAGIA reports the end of the test to the GVSoC kill
 * module, which stops GVSoC; RTEMS is not notified, so the launcher stops QEMU
 * when GVSoC exits (launch_qemu_cheshire_gvsoc_magia_with_elf_loader.py
 * --end-on-gvsoc-exit). The former handshake with the MAGIA test
 * test_uma_sync is gone (that test no longer exists in magia-sdk).
 *
 * Build: make rtems MAGIA_ELF=/path/to/magia.elf [UBSAN=1]
 */

/* MAGIA ELF embedded in the image by magia_elf.c (.incbin) */
extern const unsigned char magia_elf[];
extern const size_t magia_elf_size;

static rtems_task Init( rtems_task_argument ignored )
{
  (void) ignored;

  elf_info_t elf_info;
  memset( &elf_info, 0, sizeof( elf_info ) );

  if ( magia_elf_size == 0 ) {
    printf( "[RTEMS] no MAGIA ELF embedded (make rtems MAGIA_ELF=...)\n" );
    rtems_test_exit( 1 );
  }

  load_elf_from_memory( magia_elf, magia_elf_size, &elf_info );
  set_entry_point_and_enable_fetch( &elf_info );

  printf( "[RTEMS] MAGIA started, entry=0x%08" PRIx32 ", waiting for GVSoC to end the test\n",
          (uint32_t) elf_info.entry );

  while ( true ) {
    /* busy wait: the clock driver is disabled, the launcher stops QEMU */
  }
}

/* NOTICE: the clock driver is explicitly disabled */
#define CONFIGURE_APPLICATION_DOES_NOT_NEED_CLOCK_DRIVER
#define CONFIGURE_APPLICATION_NEEDS_SIMPLE_CONSOLE_DRIVER

#define CONFIGURE_MAXIMUM_TASKS 1

#define CONFIGURE_RTEMS_INIT_TASKS_TABLE

#define CONFIGURE_INIT_TASK_ATTRIBUTES RTEMS_FLOATING_POINT

#define CONFIGURE_INITIAL_EXTENSIONS RTEMS_TEST_INITIAL_EXTENSION

#define CONFIGURE_INIT
#include <rtems/confdefs.h>
