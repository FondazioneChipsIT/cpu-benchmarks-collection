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
 * iDMA, over the shared memory (UMA).
 *
 * Host side of magia-sdk tests/magia/omp/axpy_dma. Copy of test_omp_axpy:
 * the target region has the same arguments, only its name changes (axpy_dma()
 * in kernels_axpy_dma.c). On the device each tile copies its block of x and y
 * from L2 to its own L1 with the iDMA, computes there and copies y back to L2;
 * the host side does not change. RTEMS plays the HERO host (libomptarget +
 * HERO plugin) and follows hero-tools/apps/omp/basic/axpy/axpy_main.c, like
 * the fake host src/test_axpy_dma.c of the magia-sdk test:
 *
 *   HERO host flow                          | here
 *   hero_dev_l3_malloc + memcpy (x, y)      | data_alloc in L2 + submit
 *   axpy_dma() "cold" offload               | region on its own copy of y
 *   re-copy input (axpy is in place)        | second copy of y for "hot"
 *   axpy_dma() "hot" offload                | region on the second copy
 *   verify y against the host result        | retrieve + verify both copies
 *
 * The whole flow runs on MAGIADEV_MEMCPY (copies to / from the L2 heap) and
 * then on MAGIADEV_SHMMEM (zero copy: buffers and mapped scalars in
 * .omp_offloaded_buffer_L2), as the vector sum of test_omp_offload.
 *
 * Build with the MAGIA test test_omp_axpy_dma embedded:
 *   make rtems MAGIA_BIN_DIR=~/magia-sdk/build_4tile/bin
 * (any mesh size: the device splits y among NUM_HARTS tiles; the GVSoC mesh
 * must be the one of the MAGIA ELF).
 */

#include <rtems.h>
#include <tmacros.h>

#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <rtems/magia/omptarget_minimal.h>
#include <rtems/magia/magia_api.h>   /* MAGIA_OMP_SHARED */

/* Generated at build time from the MAGIA ELF by gen_magia_omp_entries.py */
#include "magia_omp_entries.h"

const char rtems_test_name[] = "OMP AXPY DMA";

/* MAGIA ELF embedded in the image by magia_elf.c (.incbin) */
extern const unsigned char magia_elf[];
extern const size_t magia_elf_size;

// ===========================================================================
// PART 1 - host offloading table (see test_omp_offload/init.c, PART 1).
// The kernel is the only "#pragma omp target" of axpy_dma() in kernels_axpy_dma.c:
// MAGIA_OMP_AXPY_DMA_0 = "__omp_offloading_<dev>_<file>_axpy_dma_l<line>".
// ===========================================================================

#if defined( MAGIA_OMP_AXPY_DMA_COUNT ) && MAGIA_OMP_AXPY_DMA_COUNT > 0
#define REGIONS_IN_ELF MAGIA_OMP_AXPY_DMA_COUNT
#define REGION_COUNT   MAGIA_OMP_AXPY_DMA_COUNT
#define REGION_NAMES   MAGIA_OMP_AXPY_DMA_NAMES
#else
/* a note, not a #warning: RTEMS builds with -Werror */
#pragma message "MAGIA ELF without target regions in axpy_dma(): test_omp_axpy_dma will fail at run time"
#define REGIONS_IN_ELF 0
#define REGION_COUNT   1   /* placeholder entry: C has no zero-length arrays */
#define REGION_NAMES   { "<missing axpy_dma() target region>" }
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

// axpy_dma() has a single target region: map(to: x_phys, y_phys, alpha, n)
enum { K_AXPY, K_USED };

// ===========================================================================
// PART 2 - the "host program": axpy_main.c, run on both devices. The
// __tgt_rtl_* calls are the ones libomptarget would make for the #pragma of
// kernels_axpy_dma.c; only the plugin behaves differently:
//   MAGIADEV_MEMCPY  (device(1) as in the HERO apps): x and y are copied to /
//                    from the L2 heap (HERO: hero_dev_l3_malloc + memcpy);
//   MAGIADEV_SHMMEM  zero copy: x, y and the mapped scalars are the host
//                    variables themselves, in .omp_offloaded_buffer_L2.
// ===========================================================================

// Devices used by the test, initialized and loaded in this order, released
// in reverse order (the last deinit sends the STOP)
static const int32_t devices[] = { MAGIADEV_MEMCPY, MAGIADEV_SHMMEM };
#define DEVICES_USED ( sizeof( devices ) / sizeof( devices[ 0 ] ) )

static struct __tgt_target_table *table;

#define ENTRY(k) (table->EntriesBegin[(k)].addr)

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
 * (NOLOAD, initialized in code), including the mapped scalars.
 */
struct axpy_buffers {
  float *x;
  float *y[ 2 ];          /* cold, hot */
  uint64_t *x_phys;
  uint64_t *y_phys;
  float *alpha;
  uint32_t *n;
};

static float mc_x[ N ], mc_y[ 2 ][ N ];
static uint64_t mc_x_phys, mc_y_phys;
static float mc_alpha;
static uint32_t mc_n;

static float shm_x[ N ] MAGIA_OMP_SHARED;
static float shm_y[ 2 ][ N ] MAGIA_OMP_SHARED;
static uint64_t shm_x_phys MAGIA_OMP_SHARED;
static uint64_t shm_y_phys MAGIA_OMP_SHARED;
static float shm_alpha MAGIA_OMP_SHARED;
static uint32_t shm_n MAGIA_OMP_SHARED;

/*
 * #pragma omp target device(dev) map(to: x_phys, y_phys, alpha, n)
 * The kernel receives x and y as L2 addresses (values, not mapped buffers):
 * each mapped scalar gets its target copy (MEMCPY) or is used in place
 * (SHMMEM), and the kernel arguments are their target addresses, in the
 * order of the map clause.
 */
static int offload_axpy( int32_t dev, const struct axpy_buffers *b )
{
  void *hst[ 4 ] = { b->x_phys, b->y_phys, b->alpha, b->n };
  const int64_t size[ 4 ] = { sizeof *b->x_phys, sizeof *b->y_phys,
                              sizeof *b->alpha, sizeof *b->n };
  void *ptrs[ 4 ];
  ptrdiff_t offs[ 4 ] = { 0, 0, 0, 0 };

  for ( int i = 0; i < 4; i++ ) {
    ptrs[ i ] = __tgt_rtl_data_alloc( dev, size[ i ], hst[ i ], TARGET_ALLOC_DEFAULT );
    if ( ptrs[ i ] == NULL ||
         __tgt_rtl_data_submit( dev, ptrs[ i ], hst[ i ], size[ i ] ) )
      return -1;
  }
  if ( __tgt_rtl_run_target_region( dev, ENTRY( K_AXPY ), ptrs, offs, 4 ) )
    return -1;
  for ( int i = 0; i < 4; i++ ) {         /* "to": nothing to copy back */
    if ( __tgt_rtl_data_delete( dev, ptrs[ i ] ) )
      return -1;
  }
  return 0;
}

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

/*
 * axpy_main.c on one device: x and the two y are mapped as libomptarget
 * would do for a "target data map(to: x) map(tofrom: y)" around the region;
 * the kernel gets their target addresses as values.
 */
static int run_axpy( int32_t dev, const char *dev_name, const struct axpy_buffers *b )
{
  static const char *const phase[ 2 ] = { "cold", "hot" };
  const int64_t vsize = N * sizeof( float );
  const bool zero_copy = ( dev == MAGIADEV_SHMMEM );
  void *x_dev, *y_dev[ 2 ];
  char name[ 32 ];

  printf( "[host] --- %s ---\n", dev_name );
  for ( int i = 0; i < N; i++ ) {
    b->x[ i ] = x_ref[ i ];
    b->y[ 0 ][ i ] = y_ref[ i ];
    b->y[ 1 ][ i ] = y_ref[ i ];
  }

  x_dev = __tgt_rtl_data_alloc( dev, vsize, b->x, TARGET_ALLOC_DEFAULT );
  y_dev[ 0 ] = __tgt_rtl_data_alloc( dev, vsize, b->y[ 0 ], TARGET_ALLOC_DEFAULT );
  y_dev[ 1 ] = __tgt_rtl_data_alloc( dev, vsize, b->y[ 1 ], TARGET_ALLOC_DEFAULT );
  if ( x_dev == NULL || y_dev[ 0 ] == NULL || y_dev[ 1 ] == NULL ||
       __tgt_rtl_data_submit( dev, x_dev, b->x, vsize ) ||
       __tgt_rtl_data_submit( dev, y_dev[ 0 ], b->y[ 0 ], vsize ) ||
       __tgt_rtl_data_submit( dev, y_dev[ 1 ], b->y[ 1 ], vsize ) ) {
    printf( "[host] FAIL: %s: allocation or copy of x / y\n", dev_name );
    return -1;
  }
  printf( "[host] %s: x at %p, y (cold) at %p, y (hot) at %p, n = %d\n",
          dev_name, x_dev, y_dev[ 0 ], y_dev[ 1 ], N );

  /* SHMMEM must give back the host buffers, MEMCPY its own L2 copies */
  if ( zero_copy != ( x_dev == (void *) b->x && y_dev[ 0 ] == (void *) b->y[ 0 ] &&
                      y_dev[ 1 ] == (void *) b->y[ 1 ] ) ) {
    printf( "[host] FAIL: %s: target pointers %s the host ones\n", dev_name,
            zero_copy ? "differ from" : "equal to" );
    return -1;
  }

  for ( int r = 0; r < 2; r++ ) {
    /* Offload 1 pre-heats the instruction caches, offload 2 is measured */
    *b->x_phys = (uint64_t) (uintptr_t) x_dev;
    *b->y_phys = (uint64_t) (uintptr_t) y_dev[ r ];
    *b->alpha = ALPHA;
    *b->n = N;
    snprintf( name, sizeof name, "%s %s", dev_name, phase[ r ] );
    if ( offload_axpy( dev, b ) ) {
      printf( "[host] FAIL: axpy_dma %s offload\n", name );
      return -1;
    }
    /* "from" part of tofrom: y back into the host buffer (no copy on SHMMEM) */
    if ( __tgt_rtl_data_retrieve( dev, b->y[ r ], y_dev[ r ], vsize ) ||
         verify( name, b->y[ r ] ) )
      return -1;
  }

  if ( __tgt_rtl_data_delete( dev, x_dev ) ||
       __tgt_rtl_data_delete( dev, y_dev[ 0 ] ) ||
       __tgt_rtl_data_delete( dev, y_dev[ 1 ] ) )
    return -1;
  return 0;
}

static int regions( void )
{
  static const struct axpy_buffers mc = {
    mc_x, { mc_y[ 0 ], mc_y[ 1 ] }, &mc_x_phys, &mc_y_phys, &mc_alpha, &mc_n
  };
  static const struct axpy_buffers shm = {
    shm_x, { shm_y[ 0 ], shm_y[ 1 ] }, &shm_x_phys, &shm_y_phys, &shm_alpha, &shm_n
  };

  /* Prepare data (axpy_main.c): small integers, exact in float */
  for ( int i = 0; i < N; ++i ) {
    x_ref[ i ] = (float) ( fast_rand() % 30 / 4 );
    y_ref[ i ] = (float) ( fast_rand() % 30 / 4 );
  }

  if ( run_axpy( MAGIADEV_MEMCPY, "MEMCPY", &mc ) ||
       run_axpy( MAGIADEV_SHMMEM, "SHMMEM", &shm ) )
    return -1;
  return 0;
}

static rtems_task Init( rtems_task_argument ignored )
{
  int errors = 0;
  size_t initialized = 0;
  struct __tgt_device_image image = {
    (void *) magia_elf, (void *) ( magia_elf + magia_elf_size ),
    host_entries, host_entries + REGION_COUNT
  };

  (void) ignored;

  TEST_BEGIN();

  build_host_entries();

  if ( REGIONS_IN_ELF != K_USED ) {
    /* no TEST_END(): "*** END OF TEST" means success for the RTEMS tester */
    printf( "[host] FAIL: the MAGIA ELF has %u target regions in axpy_dma(), "
            "this test is written for %u (is it test_omp_axpy_dma?)\n",
            (unsigned) REGIONS_IN_ELF, (unsigned) K_USED );
    printf( "[host] TEST FAIL\n" );
    rtems_test_exit( 1 );
  }

  if ( !__tgt_rtl_is_valid_binary( &image ) ) {
    printf( "[host] FAIL: embedded MAGIA ELF is not a valid RISC-V ELF\n" );
    printf( "[host] TEST FAIL\n" );
    rtems_test_exit( 1 );
  }

  /*
   * Mailboxes and "ready" cell first, MAGIA fetch enable (in load_binary)
   * last. The first init_device sets everything up, the next one only
   * enables its device; the first load starts MAGIA, the next one must
   * return the same table (see test_omp_offload).
   */
  while ( initialized < DEVICES_USED &&
          __tgt_rtl_init_device( devices[ initialized ] ) == OFFLOAD_SUCCESS ) {
    initialized++;
  }
  if ( initialized < DEVICES_USED ) {
    printf( "[host] FAIL: init of device %" PRId32 " failed\n",
            devices[ initialized ] );
    errors = 1;
  }
  for ( size_t i = 0; errors == 0 && i < DEVICES_USED; i++ ) {
    struct __tgt_target_table *t = __tgt_rtl_load_binary( devices[ i ], &image );

    if ( t == NULL || ( table != NULL && t != table ) ) {
      printf( "[host] FAIL: MAGIA ELF load on device %" PRId32 " aborted\n",
              devices[ i ] );
      errors = 1;
    }
    table = t;
  }

  if ( errors == 0 && regions() != 0 ) {
    errors = 1;
  }

  /* Always deinit, also on failure, so that MAGIA leaves and GVSoC ends:
   * reverse order, the last one sends the STOP */
  while ( initialized > 0 ) {
    initialized--;
    if ( __tgt_rtl_deinit_device( devices[ initialized ] ) != OFFLOAD_SUCCESS ) {
      errors = 1;
    }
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
