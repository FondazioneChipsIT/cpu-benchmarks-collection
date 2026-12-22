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
 * RTEMS -> MAGIA (GVSoC) OpenMP offload of a math.h kernel
 * (s = sinf(x), c = cosf(x)), with the offload compiled by clang on the
 * host: the same flow as test_omp_mathf, whose __tgt_rtl_* calls written by
 * hand are here the code that clang generates for the #pragma omp, run by
 * the minimal libomptarget of libopenmptargetmagia. The device uses the
 * picolibc math library built for rv32imc_zfinx (CV32E40P FPU); the host
 * checks known values and sin^2 + cos^2 = 1, without calling libm itself.
 *
 *   fake host flow                          | here
 *   data_alloc x + copy, s and c per run    | target data map(to: x)
 *                                           |   map(tofrom: s, c cold and hot)
 *   mathf() "cold" and "hot" offloads       | mathf(dev, ...) on each s, c pair
 *   verify s and c                          | end of target data, verify
 *
 * mathf() is the host function of magia-sdk kernels_mathf.c (see
 * kernels.c), with the device as parameter: the whole flow runs on
 * MAGIADEV_MEMCPY (copies to / from the L2 heap) and then on MAGIADEV_SHMMEM
 * (x, s and c in .omp_offloaded_buffer_L2, used in place; the scalars mapped
 * by mathf(), on the host stack, are copied).
 *
 * Built only with clang, with the MAGIA test test_omp_mathf of an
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

#include "kernels_mathf.h"

const char rtems_test_name[] = "OMPC MATHF";

/* MAGIA ELF embedded in the image by magia_elf.c (.incbin) */
extern const unsigned char magia_elf[];
extern const size_t magia_elf_size;

#define N       64
#define STEP    0.19634954f  /* pi/16: x = (i - 32) * pi/16, in [-2pi, 2pi) */
#define S_UNSET 2.0f         /* s and c are pre-filled to detect missing writes */
#define TOL     2e-6f        /* float rounding of x and of the result */

/* Input, never written by the device */
static float x_ref[ N ];

/*
 * Host buffers of each device: x and one s, c pair per offload. MEMCPY: any
 * host memory. SHMMEM: .omp_offloaded_buffer_L2 (NOLOAD, initialized in
 * code), so that they are used in place.
 */
struct mathf_buffers {
  float *x;
  float *s[ 2 ];          /* cold, hot */
  float *c[ 2 ];
};

static float mc_x[ N ], mc_s[ 2 ][ N ], mc_c[ 2 ][ N ];
static float shm_x[ N ] MAGIA_OMP_SHARED;
static float shm_s[ 2 ][ N ] MAGIA_OMP_SHARED;
static float shm_c[ 2 ][ N ] MAGIA_OMP_SHARED;

static float absf( float v )
{
  return v < 0.0f ? -v : v;
}

/* Prints a float as a signed fixed-point number with 6 decimals (as
 * test_mathf.c, no %f) */
static void print_f( const char *tag, float v )
{
  int neg = v < 0.0f;
  float a = neg ? -v : v;
  int ip = (int) a;
  int fp = (int) ( ( a - (float) ip ) * 1000000.0f + 0.5f );

  if ( fp >= 1000000 ) {
    ip++;
    fp -= 1000000;
  }
  printf( "%s%s%d.%06d", tag, neg ? "-" : "", ip, fp );
}

/* Known values on the pi/16 grid: index of x and expected sin, cos */
struct ref {
  int i;
  float s, c;
};
static const struct ref refs[] = {
  { 32, 0.0f, 1.0f },                 /* x = 0 */
  { 36, 0.70710678f, 0.70710678f },   /* x = pi/4 */
  { 40, 1.0f, 0.0f },                 /* x = pi/2 */
  { 24, -1.0f, 0.0f },                /* x = -pi/2 */
  { 48, 0.0f, -1.0f },                /* x = pi */
  { 56, -1.0f, 0.0f },                /* x = 3pi/2 */
};

static int verify( const char *name, const float *s, const float *c )
{
  int err = 0;

  for ( int i = 0; i < N; i++ ) {
    float one = s[ i ] * s[ i ] + c[ i ] * c[ i ];
    if ( absf( one - 1.0f ) > TOL || absf( s[ i ] ) > 1.0f + TOL ||
         absf( c[ i ] ) > 1.0f + TOL ) {
      printf( "[host] FAIL %s: i=%d", name, i );
      print_f( " sin=", s[ i ] );
      print_f( " cos=", c[ i ] );
      printf( "\n" );
      err = -1;
    }
  }
  for ( unsigned k = 0; k < sizeof refs / sizeof refs[ 0 ]; k++ ) {
    int i = refs[ k ].i;
    if ( absf( s[ i ] - refs[ k ].s ) > TOL || absf( c[ i ] - refs[ k ].c ) > TOL ) {
      printf( "[host] FAIL %s: ref i=%d", name, i );
      print_f( " sin=", s[ i ] );
      print_f( " cos=", c[ i ] );
      printf( "\n" );
      err = -1;
    }
  }
  if ( err == 0 ) {
    printf( "[host] %s: %d values OK", name, N );
    print_f( " (sin(pi/4)=", s[ 36 ] );
    print_f( ", cos(pi/4)=", c[ 36 ] );
    printf( ")\n" );
  }
  return err;
}

/* The fake host flow on one device: x and both (s, c) pairs mapped around
 * the two offloads */
static int run_mathf( int dev, const char *dev_name, const struct mathf_buffers *b )
{
  static const char *const phase[ 2 ] = { "cold", "hot" };
  const int zero_copy = ( dev == MAGIADEV_SHMMEM );
  float *x = b->x, *s0 = b->s[ 0 ], *s1 = b->s[ 1 ], *c0 = b->c[ 0 ], *c1 = b->c[ 1 ];
  int rc = 0, same = 0;
  char name[ 32 ];

  printf( "[host] --- %s ---\n", dev_name );
  for ( int i = 0; i < N; i++ ) {
    x[ i ] = x_ref[ i ];
    s0[ i ] = s1[ i ] = c0[ i ] = c1[ i ] = S_UNSET;
  }

#pragma omp target data device( dev ) map( to : x[ 0:N ] ) \
    map( tofrom : s0[ 0:N ], c0[ 0:N ], s1[ 0:N ], c1[ 0:N ] )
  {
    float *x_dev = x, *s0_dev = s0, *c0_dev = c0, *s1_dev = s1, *c1_dev = c1;

    /* device addresses of x, s and c, passed to mathf() as values */
#pragma omp target data device( dev ) \
    use_device_ptr( x_dev, s0_dev, c0_dev, s1_dev, c1_dev )
    {
      printf( "[host] %s: x at %p, s at %p and %p, c at %p and %p, n = %d\n",
              dev_name, (void *) x_dev, (void *) s0_dev, (void *) s1_dev,
              (void *) c0_dev, (void *) c1_dev, N );
      same = ( x_dev == x && s0_dev == s0 && c0_dev == c0 && s1_dev == s1 &&
               c1_dev == c1 );
      /* Offload 1 pre-heats the instruction caches, offload 2 is measured */
      rc |= mathf( dev, (uint64_t) (uintptr_t) x_dev, (uint64_t) (uintptr_t) s0_dev,
                   (uint64_t) (uintptr_t) c0_dev, N );
      rc |= mathf( dev, (uint64_t) (uintptr_t) x_dev, (uint64_t) (uintptr_t) s1_dev,
                   (uint64_t) (uintptr_t) c1_dev, N );
    }
  }   /* "from" part of tofrom: s and c back (no copy on SHMMEM) */

  /* SHMMEM must use the host buffers, MEMCPY its own L2 copies */
  if ( same != zero_copy ) {
    printf( "[host] FAIL: %s: device addresses %s the host ones\n", dev_name,
            zero_copy ? "differ from" : "equal to" );
    return -1;
  }
  if ( rc != 0 ) {
    printf( "[host] FAIL: %s: mathf() returned %d\n", dev_name, rc );
    return -1;
  }
  for ( int r = 0; r < 2; r++ ) {
    snprintf( name, sizeof name, "%s mathf %s", dev_name, phase[ r ] );
    if ( verify( name, b->s[ r ], b->c[ r ] ) )
      return -1;
  }
  return 0;
}

static rtems_task Init( rtems_task_argument ignored )
{
  static const struct mathf_buffers mc = {
    mc_x, { mc_s[ 0 ], mc_s[ 1 ] }, { mc_c[ 0 ], mc_c[ 1 ] }
  };
  static const struct mathf_buffers shm = {
    shm_x, { shm_s[ 0 ], shm_s[ 1 ] }, { shm_c[ 0 ], shm_c[ 1 ] }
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

  for ( int i = 0; i < N; ++i )
    x_ref[ i ] = (float) ( i - 32 ) * STEP;

  if ( omp_get_num_devices() != 2 ||
       run_mathf( MAGIADEV_MEMCPY, "MEMCPY", &mc ) ||
       run_mathf( MAGIADEV_SHMMEM, "SHMMEM", &shm ) ) {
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
