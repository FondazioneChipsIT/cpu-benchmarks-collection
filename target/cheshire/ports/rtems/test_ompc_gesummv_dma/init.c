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
 * RTEMS -> MAGIA (GVSoC) OpenMP offload of gesummv
 * (out = alpha * A * x + beta * B * y) with the iDMA, with the offload
 * compiled by clang on the host. Copy of test_ompc_gesummv: gesummv() and
 * kernel_1() have the same interface, only the device code changes
 * (gesummv_dma.h: each tile moves x, y and its rows of A and B to its L1 with
 * the iDMA). The same flow as test_omp_gesummv_dma, whose __tgt_rtl_* calls
 * written by hand are here the code that clang generates for the
 * #pragma omp, run by the minimal libomptarget of libopenmptargetmagia:
 *
 *   HERO host flow (main.c)                 | here
 *   kernel_1()  (target nop, runtime init)  | kernel_1(dev)
 *   prepare A, B, x, y + hero_dev_l3_malloc | target data map(to: A, B, x, y)
 *                                           |   map(tofrom: out cold, out hot)
 *   gesummv(out, A, B, x, y, alpha, beta) x2| gesummv(dev, ...) "cold", "hot"
 *   verify out against the host result      | end of target data, verify
 *
 * kernel_1() and gesummv() are the host functions of magia-sdk
 * kernels_gesummv_dma.c and gesummv_dma.h (see kernels.c), with the device as
 * parameter: the whole flow runs on MAGIADEV_MEMCPY (copies to / from the
 * L2 heap) and then on MAGIADEV_SHMMEM (A, B, x, y and out in
 * .omp_offloaded_buffer_L2, used in place; the scalars mapped by gesummv(),
 * on the host stack, are copied). alpha and beta are implicitly
 * firstprivate: clang passes their value.
 *
 * Built only with clang, with the MAGIA test test_omp_gesummv_dma of an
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

#include "kernels_gesummv_dma.h"

const char rtems_test_name[] = "OMPC GESUMMV DMA";

/* MAGIA ELF embedded in the image by magia_elf.c (.incbin) */
extern const unsigned char magia_elf[];
extern const size_t magia_elf_size;

#define HEIGHT    16        /* main.c default */
#define WIDTH     HEIGHT
#define ALPHA     1.0f      /* main.c defaults */
#define BETA      1.0f
#define OUT_UNSET ( -1.0f ) /* out is pre-filled to detect missing writes */

/* Inputs and host result */
static float A_ref[ HEIGHT * WIDTH ], B_ref[ HEIGHT * WIDTH ];
static float x_ref[ WIDTH ], y_ref[ WIDTH ], out_ref[ HEIGHT ];

/*
 * Host buffers of each device, one out per gesummv offload. MEMCPY: any
 * host memory. SHMMEM: .omp_offloaded_buffer_L2 (NOLOAD, initialized in
 * code), so that they are used in place.
 */
struct gesummv_buffers {
  float *A, *B, *x, *y;
  float *out[ 2 ];   /* cold, hot */
};

static float mc_A[ HEIGHT * WIDTH ], mc_B[ HEIGHT * WIDTH ];
static float mc_x[ WIDTH ], mc_y[ WIDTH ], mc_out[ 2 ][ HEIGHT ];

static float shm_A[ HEIGHT * WIDTH ] MAGIA_OMP_SHARED;
static float shm_B[ HEIGHT * WIDTH ] MAGIA_OMP_SHARED;
static float shm_x[ WIDTH ] MAGIA_OMP_SHARED;
static float shm_y[ WIDTH ] MAGIA_OMP_SHARED;
static float shm_out[ 2 ][ HEIGHT ] MAGIA_OMP_SHARED;

static int verify( const char *name, const float *out )
{
  for ( int i = 0; i < HEIGHT; i++ ) {
    if ( out[ i ] != out_ref[ i ] ) {
      printf( "[host] FAIL %s: row %d (%d != %d)\n", name, i, (int) out_ref[ i ],
              (int) out[ i ] );
      return -1;
    }
  }
  printf( "[host] %s: %d rows OK\n", name, HEIGHT );
  return 0;
}

/* main.c on one device: A, B, x, y and both out mapped around the offloads */
static int run_gesummv( int dev, const char *dev_name, const struct gesummv_buffers *b )
{
  static const char *const phase[ 2 ] = { "cold", "hot" };
  const int zero_copy = ( dev == MAGIADEV_SHMMEM );
  float *A = b->A, *B = b->B, *x = b->x, *y = b->y;
  float *out0 = b->out[ 0 ], *out1 = b->out[ 1 ];
  int rc = 0, same = 0;
  char name[ 32 ];

  printf( "[host] --- %s ---\n", dev_name );

  /* Init Hero OpenMP runtime */
  kernel_1( dev );
  printf( "[host] %s kernel_1: done\n", dev_name );

  for ( int i = 0; i < HEIGHT * WIDTH; i++ ) {
    A[ i ] = A_ref[ i ];
    B[ i ] = B_ref[ i ];
  }
  for ( int j = 0; j < WIDTH; j++ ) {
    x[ j ] = x_ref[ j ];
    y[ j ] = y_ref[ j ];
  }
  for ( int i = 0; i < HEIGHT; i++ )
    out0[ i ] = out1[ i ] = OUT_UNSET;

#pragma omp target data device( dev ) \
    map( to : A[ 0:HEIGHT * WIDTH ], B[ 0:HEIGHT * WIDTH ], x[ 0:WIDTH ], y[ 0:WIDTH ] ) \
    map( tofrom : out0[ 0:HEIGHT ], out1[ 0:HEIGHT ] )
  {
    float *A_dev = A, *B_dev = B, *x_dev = x, *y_dev = y;
    float *out0_dev = out0, *out1_dev = out1;

    /* device addresses of the buffers, passed to gesummv() as values */
#pragma omp target data device( dev ) \
    use_device_ptr( A_dev, B_dev, x_dev, y_dev, out0_dev, out1_dev )
    {
      printf( "[host] %s: A at %p, B at %p, x at %p, y at %p, out at %p and %p\n",
              dev_name, (void *) A_dev, (void *) B_dev, (void *) x_dev,
              (void *) y_dev, (void *) out0_dev, (void *) out1_dev );
      same = ( A_dev == A && B_dev == B && x_dev == x && y_dev == y &&
               out0_dev == out0 && out1_dev == out1 );
      rc |= gesummv( dev, (uint32_t) (uintptr_t) out0_dev, (uint32_t) (uintptr_t) A_dev,
                     (uint32_t) (uintptr_t) B_dev, (uint32_t) (uintptr_t) x_dev,
                     (uint32_t) (uintptr_t) y_dev, ALPHA, BETA, WIDTH, HEIGHT );
      rc |= gesummv( dev, (uint32_t) (uintptr_t) out1_dev, (uint32_t) (uintptr_t) A_dev,
                     (uint32_t) (uintptr_t) B_dev, (uint32_t) (uintptr_t) x_dev,
                     (uint32_t) (uintptr_t) y_dev, ALPHA, BETA, WIDTH, HEIGHT );
    }
  }   /* "from" part of tofrom: both out back (no copy on SHMMEM) */

  /* SHMMEM must use the host buffers, MEMCPY its own L2 copies */
  if ( same != zero_copy ) {
    printf( "[host] FAIL: %s: device addresses %s the host ones\n", dev_name,
            zero_copy ? "differ from" : "equal to" );
    return -1;
  }
  if ( rc != 0 ) {
    printf( "[host] FAIL: %s: gesummv() returned %d\n", dev_name, rc );
    return -1;
  }
  for ( int r = 0; r < 2; r++ ) {
    snprintf( name, sizeof name, "%s gesummv %s", dev_name, phase[ r ] );
    if ( verify( name, b->out[ r ] ) )
      return -1;
  }
  return 0;
}

static rtems_task Init( rtems_task_argument ignored )
{
  static const struct gesummv_buffers mc = {
    mc_A, mc_B, mc_x, mc_y, { mc_out[ 0 ], mc_out[ 1 ] }
  };
  static const struct gesummv_buffers shm = {
    shm_A, shm_B, shm_x, shm_y, { shm_out[ 0 ], shm_out[ 1 ] }
  };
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

  /* Prepare data (main.c): x and y select column 0 */
  for ( int i = 0; i < HEIGHT; i++ ) {
    for ( int j = 0; j < WIDTH; j++ ) {
      A_ref[ i * WIDTH + j ] = (float) ( i * WIDTH + j );
      B_ref[ i * WIDTH + j ] = (float) ( i * WIDTH + j );
    }
  }
  for ( int j = 0; j < WIDTH; j++ ) {
    x_ref[ j ] = ( j == 0 ) ? 1.0f : 0.0f;
    y_ref[ j ] = ( j == 0 ) ? 1.0f : 0.0f;
  }

  /* Execution on host (main.c) */
  for ( int i = 0; i < HEIGHT; i++ ) {
    float val = 0.0f;
    for ( int j = 0; j < WIDTH; j++ )
      val += ALPHA * A_ref[ i * WIDTH + j ] * x_ref[ j ] +
             BETA * B_ref[ i * WIDTH + j ] * y_ref[ j ];
    out_ref[ i ] = val;
  }

  if ( omp_get_num_devices() != 2 ||
       run_gesummv( MAGIADEV_MEMCPY, "MEMCPY", &mc ) ||
       run_gesummv( MAGIADEV_SHMMEM, "SHMMEM", &shm ) ) {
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
