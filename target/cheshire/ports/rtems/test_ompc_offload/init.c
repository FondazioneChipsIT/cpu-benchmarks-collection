/* SPDX-License-Identifier: BSD-2-Clause */

/*
 * Copyright (C) 2026 Chips-IT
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
 * RTEMS -> MAGIA (GVSoC) OpenMP offload of the 3 target regions of
 * hero-tools/apps/omp/basic/offload_benchmark, with the offload compiled by
 * clang on the host: regions() of magia-sdk kernels_omp.c (see kernels.c)
 * is the host program itself, with the device as parameter:
 *
 *   #pragma omp target device(dev)                          nop
 *   #pragma omp target device(dev) map(to: tmp_1)           read tmp_1
 *   #pragma omp target device(dev) map(tofrom: tmp_1, tmp_2) tmp_1 = tmp_2
 *
 * test_omp_offload makes the same offloads with __tgt_rtl_* calls written
 * by hand, on MAGIADEV_MEMCPY only; here regions() runs on MAGIADEV_MEMCPY
 * and then on MAGIADEV_SHMMEM, where tmp_1 and tmp_2 (on the host stack,
 * outside .omp_offloaded_buffer_L2) are copied as well.
 *
 * Built only with clang, with the MAGIA test test_omp_offload of an
 * omp_tc=llvm23 build of magia-sdk:
 *   make rtems RTEMS_COMPILER=clang MAGIA_BIN_DIR=~/magia-sdk/build_llvm23/bin
 */

#include <rtems.h>
#include <tmacros.h>

#include <stdio.h>
#include <rtems/magia/omp.h>
#include <rtems/magia/omptarget_minimal.h>  /* MAGIADEV_*, __tgt_unregister_lib */
#include <rtems/magia/omptarget_utils.h>    /* omptarget_register_image */

#include "kernels_offload.h"

const char rtems_test_name[] = "OMPC OFFLOAD";

/* MAGIA ELF embedded in the image by magia_elf.c (.incbin) */
extern const unsigned char magia_elf[];
extern const size_t magia_elf_size;

static int run_regions( int dev, const char *dev_name )
{
  printf( "[host] --- %s ---\n", dev_name );
  /* 1 if the map(tofrom) region copied tmp_2 into tmp_1 */
  if ( regions( dev ) != 1 ) {
    printf( "[host] FAIL: %s: map tofrom, tmp_1 != tmp_2\n", dev_name );
    return -1;
  }
  printf( "[host] %s: 3 regions, map tofrom OK\n", dev_name );
  return 0;
}

static rtems_task Init( rtems_task_argument ignored )
{
  static struct __tgt_bin_desc desc;
  static struct __tgt_device_image image;
  int errors = 0;

  (void) ignored;

  TEST_BEGIN();

  /* What the constructor of clang-linker-wrapper would do: on error the
   * minimal libomptarget prints the reason and exits (TEST FAIL) */
  omptarget_register_image( &desc, &image, magia_elf, magia_elf_size );
  printf( "[host] %d devices, %d host entries\n", omp_get_num_devices(),
          (int) ( desc.HostEntriesEnd - desc.HostEntriesBegin ) );

  if ( omp_get_num_devices() != 2 ||
       run_regions( MAGIADEV_MEMCPY, "MEMCPY" ) ||
       run_regions( MAGIADEV_SHMMEM, "SHMMEM" ) ) {
    errors = 1;
  }

  /* Always: releases the devices, the last one stops MAGIA (GVSoC ends) */
  __tgt_unregister_lib( &desc );

  if ( errors != 0 ) {
    printf( "[host] TEST FAIL\n" );
    rtems_test_exit( 1 );
  }

  printf( "[host] TEST PASS\n" );
  TEST_END();
  rtems_test_exit( 0 );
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
