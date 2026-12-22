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
 * RTEMS -> MAGIA (GVSoC) OpenMP offload of axpy (y = alpha * x + y) with the
 * iDMA, with the offload compiled by clang on the host. Copy of
 * test_ompc_axpy for axpy_dma() (same arguments; on the device each tile
 * moves its block of x and y to its L1 with the iDMA): the same flow as
 * test_omp_axpy_dma, whose __tgt_rtl_* calls written by hand are here the
 * code that clang generates for the #pragma omp, run by the minimal
 * libomptarget of libopenmptargetmagia:
 *
 *   HERO host flow (axpy_main.c)            | here
 *   hero_dev_l3_malloc + memcpy (x, y)      | target data map(to: x)
 *                                           |   map(tofrom: y cold, y hot)
 *   axpy() "cold" offload                   | axpy_dma(dev, ...) on y cold
 *   re-copy input (axpy is in place)        | (own copy of y for "hot")
 *   axpy() "hot" offload                    | axpy_dma(dev, ...) on y hot
 *   verify y against the host result        | end of target data, verify
 *
 * axpy_dma() is the host function of magia-sdk kernels_axpy_dma.c (see
 * kernels.c), with the device as parameter: the whole flow runs on
 * MAGIADEV_MEMCPY (copies to / from the L2 heap) and then on MAGIADEV_SHMMEM
 * (x and y in .omp_offloaded_buffer_L2, used in place; the scalars mapped by
 * axpy_dma(), on the host stack, are copied).
 *
 * Built only with clang, with the MAGIA test test_omp_axpy_dma of an
 * omp_tc=llvm23 build of magia-sdk:
 *   make rtems RTEMS_COMPILER=clang MAGIA_BIN_DIR=~/magia-sdk/build_llvm23/bin
 */

#include <rtems.h>
#include <tmacros.h>

#include <stdint.h>
#include <stdio.h>
#include <rtems/magia/magia_api.h>          /* MAGIA_OMP_SHARED */
#include <rtems/magia/omp.h>
#include <rtems/magia/omptarget_minimal.h>  /* MAGIADEV_*, __tgt_unregister_lib */
#include <rtems/magia/omptarget_utils.h>    /* omptarget_register_image */

#include "kernels_axpy_dma.h"

const char rtems_test_name[] = "OMPC AXPY DMA";

/* MAGIA ELF embedded in the image by magia_elf.c (.incbin) */
extern const unsigned char magia_elf[];
extern const size_t magia_elf_size;

#define N     ( 64 * 8 )   /* axpy_main.c default */
#define ALPHA 1.0f

/* HERO apps/omp/common/utils.h: same generator and seed as axpy_main.c */
/*
 * Unsigned state: the multiplication wraps modulo 2^32 (with int it overflows,
 * undefined behaviour). Same bits as the int version, so the same sequence.
 */
static unsigned int global_seed = 2048;
static int fast_rand( void )
{
  global_seed = ( 214013u * global_seed + 2531011u );
  return (int) ( ( global_seed >> 16 ) & 0x7FFF );
}

/* Inputs, never written by the device: used for the host reference */
static float x_ref[ N ], y_ref[ N ];

/*
 * Host buffers of each device. axpy works in place, so cold and hot get
 * their own y. MEMCPY: any host memory. SHMMEM: .omp_offloaded_buffer_L2
 * (NOLOAD, initialized in code), so that they are used in place.
 */
static float mc_x[ N ], mc_y[ 2 ][ N ];
static float shm_x[ N ] MAGIA_OMP_SHARED;
static float shm_y[ 2 ][ N ] MAGIA_OMP_SHARED;

static int verify( const char *name, const float *y )
{
  for ( int i = 0; i < N; i++ ) {
    float ref = ALPHA * x_ref[ i ] + y_ref[ i ];   /* execution on host */
    if ( y[ i ] != ref ) {
      printf( "[host] FAIL %s: element %d (%d != %d)\n", name, i, (int) ref, (int) y[ i ] );
      return -1;
    }
  }
  printf( "[host] %s: %d elements OK\n", name, N );
  return 0;
}

/* axpy_main.c on one device: x and the two y mapped around both offloads */
static int run_axpy( int dev, const char *dev_name, float *x, float *y0, float *y1 )
{
  const int zero_copy = ( dev == MAGIADEV_SHMMEM );
  int rc = 0, same = 0;
  char name[ 32 ];

  printf( "[host] --- %s ---\n", dev_name );
  for ( int i = 0; i < N; i++ ) {
    x[ i ] = x_ref[ i ];
    y0[ i ] = y_ref[ i ];
    y1[ i ] = y_ref[ i ];
  }

#pragma omp target data device( dev ) map( to : x[ 0:N ] ) \
                        map( tofrom : y0[ 0:N ], y1[ 0:N ] )
  {
    float *x_dev = x, *y0_dev = y0, *y1_dev = y1;

    /* device addresses of x and y, passed to axpy_dma() as values */
#pragma omp target data device( dev ) use_device_ptr( x_dev, y0_dev, y1_dev )
    {
      printf( "[host] %s: x at %p, y (cold) at %p, y (hot) at %p, n = %d\n",
              dev_name, (void *) x_dev, (void *) y0_dev, (void *) y1_dev, N );
      same = ( x_dev == x && y0_dev == y0 && y1_dev == y1 );
      /* Offload 1 pre-heats the instruction caches, offload 2 is measured */
      rc |= axpy_dma( dev, (uint64_t) (uintptr_t) x_dev,
                      (uint64_t) (uintptr_t) y0_dev, ALPHA, N );
      rc |= axpy_dma( dev, (uint64_t) (uintptr_t) x_dev,
                      (uint64_t) (uintptr_t) y1_dev, ALPHA, N );
    }
  }   /* "from" part of tofrom: both y back (no copy on SHMMEM) */

  /* SHMMEM must use the host buffers, MEMCPY its own L2 copies */
  if ( same != zero_copy ) {
    printf( "[host] FAIL: %s: device addresses %s the host ones\n", dev_name,
            zero_copy ? "differ from" : "equal to" );
    return -1;
  }
  if ( rc != 0 ) {
    printf( "[host] FAIL: %s: axpy_dma() returned %d\n", dev_name, rc );
    return -1;
  }
  snprintf( name, sizeof name, "%s cold", dev_name );
  if ( verify( name, y0 ) )
    return -1;
  snprintf( name, sizeof name, "%s hot", dev_name );
  return verify( name, y1 );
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

  /* Prepare data (axpy_main.c): small integers, exact in float */
  for ( int i = 0; i < N; ++i ) {
    x_ref[ i ] = (float) ( fast_rand() % 30 / 4 );
    y_ref[ i ] = (float) ( fast_rand() % 30 / 4 );
  }

  if ( omp_get_num_devices() != 2 ||
       run_axpy( MAGIADEV_MEMCPY, "MEMCPY", mc_x, mc_y[ 0 ], mc_y[ 1 ] ) ||
       run_axpy( MAGIADEV_SHMMEM, "SHMMEM", shm_x, shm_y[ 0 ], shm_y[ 1 ] ) ) {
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
