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
 * RTEMS -> MAGIA (GVSoC) OpenMP offload of matvec (xout = w * x), with the
 * offload compiled by clang on the host: the same flow as test_omp_matvec,
 * whose __tgt_rtl_* calls written by hand are here the code that clang
 * generates for the #pragma omp, run by the minimal libomptarget of
 * libopenmptargetmagia:
 *
 *   HERO host flow (main.c)                 | here
 *   kernel_1()  (target nop, runtime init)  | kernel_1(dev)
 *   hero_dev_l3_malloc C, D, E + init       | target data map(to: C, D)
 *                                           |   map(tofrom: E1, E2)
 *   matvec(E, D, C, width, height)  x2      | matvec(dev, ...) on E1, then E2
 *   verify E against the host result        | end of target data, verify
 *
 * kernel_1() and matvec() are the host functions of magia-sdk
 * kernels_matvec.c and matvec.h (see kernels.c), with the device as
 * parameter: the whole flow runs on MAGIADEV_MEMCPY (copies to / from the
 * L2 heap) and then on MAGIADEV_SHMMEM (C, D and E in
 * .omp_offloaded_buffer_L2, used in place; the scalars mapped by matvec(),
 * on the host stack, are copied). On the device matvec uses
 * "omp parallel for" (__kmpc_fork_call, kmp_magia.c).
 *
 * Built only with clang, with the MAGIA test test_omp_matvec of an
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

#include "kernels_matvec.h"

const char rtems_test_name[] = "OMPC MATVEC";

/* MAGIA ELF embedded in the image by magia_elf.c (.incbin) */
extern const unsigned char magia_elf[];
extern const size_t magia_elf_size;

#define HEIGHT  16        /* main.c default */
#define WIDTH   HEIGHT
#define E_UNSET ( -1.0f ) /* E is pre-filled to detect missing writes */

/* Inputs and host result (main.c: C_test, D_test, E_test) */
static float C_ref[ HEIGHT * WIDTH ], D_ref[ WIDTH ], E_ref[ HEIGHT ];

/*
 * Host buffers of each device: C (matrix w), D (vector x) and one E (xout)
 * per matvec offload. MEMCPY: any host memory. SHMMEM:
 * .omp_offloaded_buffer_L2 (NOLOAD, initialized in code), so that they are
 * used in place.
 */
static float mc_C[ HEIGHT * WIDTH ], mc_D[ WIDTH ], mc_E[ 2 ][ HEIGHT ];
static float shm_C[ HEIGHT * WIDTH ] MAGIA_OMP_SHARED;
static float shm_D[ WIDTH ] MAGIA_OMP_SHARED;
static float shm_E[ 2 ][ HEIGHT ] MAGIA_OMP_SHARED;

/* libhero: records a timestamp of the HERO apps, not used here */
void hero_add_timestamp( const char *name, const char *func, int end )
{
  (void) name;
  (void) func;
  (void) end;
}

static int verify( const char *name, const float *E )
{
  for ( int i = 0; i < HEIGHT; i++ ) {
    if ( E[ i ] != E_ref[ i ] ) {
      printf( "[host] FAIL %s: row %d (%d != %d)\n", name, i, (int) E_ref[ i ],
              (int) E[ i ] );
      return -1;
    }
  }
  printf( "[host] %s: %d rows OK\n", name, HEIGHT );
  return 0;
}

/* main.c on one device: C, D and both E mapped around the two offloads */
static int run_matvec( int dev, const char *dev_name, float *C, float *D,
                       float *E1, float *E2 )
{
  const int zero_copy = ( dev == MAGIADEV_SHMMEM );
  int rc = 0, same = 0;
  char name[ 32 ];

  printf( "[host] --- %s ---\n", dev_name );

  /* Init Hero OpenMP runtime */
  kernel_1( dev );
  printf( "[host] %s kernel_1: done\n", dev_name );

  for ( int i = 0; i < HEIGHT * WIDTH; i++ )
    C[ i ] = C_ref[ i ];
  for ( int j = 0; j < WIDTH; j++ )
    D[ j ] = D_ref[ j ];
  for ( int i = 0; i < HEIGHT; i++ )
    E1[ i ] = E2[ i ] = E_UNSET;

#pragma omp target data device( dev ) map( to : C[ 0:HEIGHT * WIDTH ], D[ 0:WIDTH ] ) \
                        map( tofrom : E1[ 0:HEIGHT ], E2[ 0:HEIGHT ] )
  {
    float *C_dev = C, *D_dev = D, *E1_dev = E1, *E2_dev = E2;

    /* device addresses of C, D and E, passed to matvec() as values */
#pragma omp target data device( dev ) use_device_ptr( C_dev, D_dev, E1_dev, E2_dev )
    {
      printf( "[host] %s: C at %p, D at %p, E at %p and %p, %dx%d\n", dev_name,
              (void *) C_dev, (void *) D_dev, (void *) E1_dev, (void *) E2_dev,
              HEIGHT, WIDTH );
      same = ( C_dev == C && D_dev == D && E1_dev == E1 && E2_dev == E2 );
      rc |= matvec( dev, E1, (uint32_t) (uintptr_t) E1_dev, D,
                    (uint32_t) (uintptr_t) D_dev, C, (uint32_t) (uintptr_t) C_dev,
                    WIDTH, HEIGHT );
      rc |= matvec( dev, E2, (uint32_t) (uintptr_t) E2_dev, D,
                    (uint32_t) (uintptr_t) D_dev, C, (uint32_t) (uintptr_t) C_dev,
                    WIDTH, HEIGHT );
    }
  }   /* "from" part of tofrom: both E back (no copy on SHMMEM) */

  /* SHMMEM must use the host buffers, MEMCPY its own L2 copies */
  if ( same != zero_copy ) {
    printf( "[host] FAIL: %s: device addresses %s the host ones\n", dev_name,
            zero_copy ? "differ from" : "equal to" );
    return -1;
  }
  if ( rc != 0 ) {
    printf( "[host] FAIL: %s: matvec() returned %d\n", dev_name, rc );
    return -1;
  }
  snprintf( name, sizeof name, "%s matvec 1", dev_name );
  if ( verify( name, E1 ) )
    return -1;
  snprintf( name, sizeof name, "%s matvec 2", dev_name );
  return verify( name, E2 );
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

  /* Prepare data (main.c): D selects column 0, so E[i] = C[i][0] */
  for ( int i = 0; i < HEIGHT; i++ )
    for ( int j = 0; j < WIDTH; j++ )
      C_ref[ i * WIDTH + j ] = (float) ( i * WIDTH + j );
  for ( int j = 0; j < WIDTH; j++ )
    D_ref[ j ] = ( j == 0 ) ? 1.0f : 0.0f;

  /* Execution on host */
  for ( int i = 0; i < HEIGHT; i++ ) {
    float val = 0.0f;
    for ( int j = 0; j < WIDTH; j++ )
      val += C_ref[ i * WIDTH + j ] * D_ref[ j ];
    E_ref[ i ] = val;
  }

  if ( omp_get_num_devices() != 2 ||
       run_matvec( MAGIADEV_MEMCPY, "MEMCPY", mc_C, mc_D, mc_E[ 0 ], mc_E[ 1 ] ) ||
       run_matvec( MAGIADEV_SHMMEM, "SHMMEM", shm_C, shm_D, shm_E[ 0 ], shm_E[ 1 ] ) ) {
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
