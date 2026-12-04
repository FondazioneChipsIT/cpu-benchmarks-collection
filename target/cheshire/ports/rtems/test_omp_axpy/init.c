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
 * RTEMS -> MAGIA (GVSoC) OpenMP offload of axpy (y = alpha * x + y) over the
 * shared memory (UMA).
 *
 * Host side of magia-sdk tests/magia/omp/axpy, written by hand as in
 * test_omp_offload: RTEMS plays the HERO host (libomptarget + HERO plugin)
 * and follows hero-tools/apps/omp/basic/axpy/axpy_main.c, like the fake host
 * src/test_axpy.c of the magia-sdk test:
 *
 *   HERO host flow                          | here
 *   hero_dev_l3_malloc + memcpy (x, y)      | data_alloc in L2 + submit
 *   axpy() "cold" offload                   | region on its own copy of y
 *   re-copy input (axpy is in place)        | second copy of y for "hot"
 *   axpy() "hot" offload                    | region on the second copy
 *   verify y against the host result        | retrieve + verify both copies
 *
 * Build with the MAGIA test test_omp_axpy embedded:
 *   make rtems MAGIA_ELF=~/magia-sdk/build_4tile/bin/test_omp_axpy
 * (any mesh size: the device splits y among NUM_HARTS tiles).
 */

#include <rtems.h>
#include <tmacros.h>

#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <rtems/magia/omptarget_minimal.h>

/* Generated at build time from the MAGIA ELF by gen_magia_omp_entries.py */
#include "magia_omp_entries.h"

const char rtems_test_name[] = "OMP AXPY";

/* MAGIA ELF embedded in the image by magia_elf.c (.incbin) */
extern const unsigned char magia_elf[];
extern const size_t magia_elf_size;

// ===========================================================================
// PART 1 - host offloading table (see test_omp_offload/init.c, PART 1).
// The kernel is the only "#pragma omp target" of axpy() in kernels_axpy.c:
// MAGIA_OMP_AXPY_0 = "__omp_offloading_<dev>_<file>_axpy_l<line>".
// ===========================================================================

#if defined( MAGIA_OMP_AXPY_COUNT ) && MAGIA_OMP_AXPY_COUNT > 0
#define REGIONS_IN_ELF MAGIA_OMP_AXPY_COUNT
#define REGION_COUNT   MAGIA_OMP_AXPY_COUNT
#define REGION_NAMES   MAGIA_OMP_AXPY_NAMES
#else
/* a note, not a #warning: RTEMS builds with -Werror */
#pragma message "MAGIA ELF without target regions in axpy(): test_omp_axpy will fail at run time"
#define REGIONS_IN_ELF 0
#define REGION_COUNT   1   /* placeholder entry: C has no zero-length arrays */
#define REGION_NAMES   { "<missing axpy() target region>" }
#endif

static const char *const region_names[] = REGION_NAMES;
_Static_assert( sizeof( region_names ) / sizeof( region_names[ 0 ] ) == REGION_COUNT,
                "magia_omp_entries.h: _NAMES and _COUNT disagree" );

static char region_ids[ REGION_COUNT ];
static struct __tgt_offload_entry host_entries[ REGION_COUNT ];

static void build_host_entries( void )
{
  for ( size_t i = 0; i < REGION_COUNT; i++ ) {
    host_entries[ i ].addr = &region_ids[ i ];
    host_entries[ i ].name = (char *) region_names[ i ];
    host_entries[ i ].size = 0;       /* function entry */
    host_entries[ i ].flags = 0;
    host_entries[ i ].reserved = 0;
  }
}

// axpy() has a single target region: map(to: x_phys, y_phys, alpha, n)
enum { K_AXPY, K_USED };

// ===========================================================================
// PART 2 - the "host program": axpy_main.c, on MAGIADEV_MEMCPY (device(1) as
// in the HERO apps). The __tgt_rtl_* calls are the ones libomptarget would
// make for the #pragma of kernels_axpy.c.
// ===========================================================================

#define DEVICE_ID MAGIADEV_MEMCPY

static struct __tgt_target_table *table;

#define ENTRY(k) (table->EntriesBegin[(k)].addr)

#define N     ( 64 * 8 )   /* axpy_main.c default */
#define ALPHA 1.0f

/* HERO apps/omp/common/utils.h: same generator and seed as axpy_main.c */
static int global_seed = 2048;
static int fast_rand( void )
{
  global_seed = ( 214013 * global_seed + 2531011 );
  return ( global_seed >> 16 ) & 0x7FFF;
}

static float x_host[ N ], y_host[ N ];   /* inputs, kept for verification */
static float y_out[ N ];                 /* y read back from the device */

/*
 * #pragma omp target device(1) map(to: x_phys, y_phys, alpha, n)
 * The kernel receives x and y as L2 addresses (values, not mapped buffers):
 * each mapped scalar gets its own device copy and the kernel arguments are
 * the addresses of those copies, in the order of the map clause.
 */
static int offload_axpy( uint64_t x_phys, uint64_t y_phys, float alpha, uint32_t n )
{
  void *hst[ 4 ] = { &x_phys, &y_phys, &alpha, &n };
  const int64_t size[ 4 ] = { sizeof x_phys, sizeof y_phys, sizeof alpha, sizeof n };
  void *ptrs[ 4 ];
  ptrdiff_t offs[ 4 ] = { 0, 0, 0, 0 };

  for ( int i = 0; i < 4; i++ ) {
    ptrs[ i ] = __tgt_rtl_data_alloc( DEVICE_ID, size[ i ], hst[ i ], TARGET_ALLOC_DEFAULT );
    if ( ptrs[ i ] == NULL ||
         __tgt_rtl_data_submit( DEVICE_ID, ptrs[ i ], hst[ i ], size[ i ] ) )
      return -1;
  }
  if ( __tgt_rtl_run_target_region( DEVICE_ID, ENTRY( K_AXPY ), ptrs, offs, 4 ) )
    return -1;
  for ( int i = 0; i < 4; i++ ) {         /* "to": nothing to copy back */
    if ( __tgt_rtl_data_delete( DEVICE_ID, ptrs[ i ] ) )
      return -1;
  }
  return 0;
}

static int verify( const char *name, const float *y )
{
  for ( int i = 0; i < N; i++ ) {
    float ref = ALPHA * x_host[ i ] + y_host[ i ];   /* execution on host */
    if ( y[ i ] != ref ) {
      printf( "[host] FAIL %s: element %d (%d != %d)\n", name, i, (int) ref, (int) y[ i ] );
      return -1;
    }
  }
  printf( "[host] %s: %d elements OK\n", name, N );
  return 0;
}

static int regions( void )
{
  static const char *const names[ 2 ] = { "cold", "hot" };
  const int64_t vsize = N * sizeof( float );
  void *x_dev, *y_dev[ 2 ];

  /* Prepare data (axpy_main.c): small integers, exact in float */
  for ( int i = 0; i < N; ++i ) {
    x_host[ i ] = (float) ( fast_rand() % 30 / 4 );
    y_host[ i ] = (float) ( fast_rand() % 30 / 4 );
  }

  /* Allocate and copy data in L2 (hero_dev_l3_malloc + memcpy): axpy works
   * in place, so cold and hot get their own copy of y */
  x_dev = __tgt_rtl_data_alloc( DEVICE_ID, vsize, x_host, TARGET_ALLOC_DEFAULT );
  y_dev[ 0 ] = __tgt_rtl_data_alloc( DEVICE_ID, vsize, y_host, TARGET_ALLOC_DEFAULT );
  y_dev[ 1 ] = __tgt_rtl_data_alloc( DEVICE_ID, vsize, y_host, TARGET_ALLOC_DEFAULT );
  if ( x_dev == NULL || y_dev[ 0 ] == NULL || y_dev[ 1 ] == NULL ||
       __tgt_rtl_data_submit( DEVICE_ID, x_dev, x_host, vsize ) ||
       __tgt_rtl_data_submit( DEVICE_ID, y_dev[ 0 ], y_host, vsize ) ||
       __tgt_rtl_data_submit( DEVICE_ID, y_dev[ 1 ], y_host, vsize ) ) {
    printf( "[host] FAIL: L2 allocation or copy of x / y\n" );
    return -1;
  }
  printf( "[host] x at %p, y (cold) at %p, y (hot) at %p, n = %d\n",
          x_dev, y_dev[ 0 ], y_dev[ 1 ], N );

  for ( int r = 0; r < 2; r++ ) {
    /* Offload 1 pre-heats the instruction caches, offload 2 is measured */
    if ( offload_axpy( (uint64_t) (uintptr_t) x_dev, (uint64_t) (uintptr_t) y_dev[ r ],
                       ALPHA, N ) ) {
      printf( "[host] FAIL: axpy %s offload\n", names[ r ] );
      return -1;
    }
    if ( __tgt_rtl_data_retrieve( DEVICE_ID, y_out, y_dev[ r ], vsize ) ||
         verify( names[ r ], y_out ) )
      return -1;
  }

  if ( __tgt_rtl_data_delete( DEVICE_ID, x_dev ) ||
       __tgt_rtl_data_delete( DEVICE_ID, y_dev[ 0 ] ) ||
       __tgt_rtl_data_delete( DEVICE_ID, y_dev[ 1 ] ) )
    return -1;
  return 0;
}

static rtems_task Init( rtems_task_argument ignored )
{
  int errors = 0;
  int initialized = 0;
  struct __tgt_device_image image = {
    (void *) magia_elf, (void *) ( magia_elf + magia_elf_size ),
    host_entries, host_entries + REGION_COUNT
  };

  (void) ignored;

  TEST_BEGIN();

  build_host_entries();

  if ( REGIONS_IN_ELF != K_USED ) {
    /* no TEST_END(): "*** END OF TEST" means success for the RTEMS tester */
    printf( "[host] FAIL: the MAGIA ELF has %u target regions in axpy(), "
            "this test is written for %u (is it test_omp_axpy?)\n",
            (unsigned) REGIONS_IN_ELF, (unsigned) K_USED );
    printf( "[host] TEST FAIL\n" );
    rtems_test_exit( 1 );
  }

  if ( !__tgt_rtl_is_valid_binary( &image ) ) {
    printf( "[host] FAIL: embedded MAGIA ELF is not a valid RISC-V ELF\n" );
    printf( "[host] TEST FAIL\n" );
    rtems_test_exit( 1 );
  }

  /* Mailboxes and "ready" cell first, MAGIA fetch enable (load_binary) last */
  if ( __tgt_rtl_init_device( DEVICE_ID ) != OFFLOAD_SUCCESS ) {
    printf( "[host] FAIL: init of device %d failed\n", DEVICE_ID );
    errors = 1;
  } else {
    initialized = 1;
    table = __tgt_rtl_load_binary( DEVICE_ID, &image );
    if ( table == NULL ) {
      printf( "[host] FAIL: MAGIA ELF load aborted\n" );
      errors = 1;
    }
  }

  if ( errors == 0 && regions() != 0 ) {
    errors = 1;
  }

  /* Always deinit, also on failure, so that MAGIA leaves and GVSoC ends */
  if ( initialized && __tgt_rtl_deinit_device( DEVICE_ID ) != OFFLOAD_SUCCESS ) {
    errors = 1;
  }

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
