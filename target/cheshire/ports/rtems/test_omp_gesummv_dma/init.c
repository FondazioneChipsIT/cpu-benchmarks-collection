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
 * (out = alpha * A * x + beta * B * y) with the iDMA, over the shared memory
 * (UMA).
 *
 * Host side of magia-sdk tests/magia/omp/gesummv_dma. Copy of
 * test_omp_gesummv: the host function gesummv() and its target region (name
 * and arguments) are the same, only the device code changes (gesummv_dma.h):
 * each tile copies x, y and its rows of A and B from L2 to its own L1 with the
 * iDMA, computes its rows of out there and copies them back to L2. RTEMS plays
 * the HERO host (libomptarget + HERO plugin) and follows
 * hero-tools/apps/omp/basic/gesummv/main.c, like the fake host
 * src/test_gesummv_dma.c of the magia-sdk test:
 *
 *   HERO host flow                          | here
 *   kernel_1()  (target nop, runtime init)  | region kernel_1
 *   prepare A, B, x, y + hero_dev_l3_malloc | data_alloc + submit (out pre-filled)
 *   gesummv(out, A, B, x, y, alpha, beta) x2| region gesummv "cold" and "hot",
 *                                           | each with its own out
 *   verify out against the host result      | retrieve + verify both copies of out
 *
 * The whole flow runs on MAGIADEV_MEMCPY (copies to / from the L2 heap) and
 * then on MAGIADEV_SHMMEM (zero copy: buffers and mapped scalars in
 * .omp_offloaded_buffer_L2), as test_omp_axpy. alpha and beta are not in
 * the map clause: they are implicitly firstprivate and the kernel gets
 * their value (float bits), not an address. On the device gesummv calls
 * omp_get_thread_num / omp_get_num_threads / omp_magia_idma_wait directly
 * (SPMD, kmp_magia.h), no __kmpc_* call.
 *
 * Build with the MAGIA test test_omp_gesummv_dma embedded:
 *   make rtems MAGIA_BIN_DIR=~/magia-sdk/build_4tile/bin
 * (any mesh size: tile t computes rows t, t + T, ... with T tiles; the GVSoC
 * mesh must be the one of the MAGIA ELF).
 */

#include <rtems.h>
#include <tmacros.h>

#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <rtems/magia/omptarget_minimal.h>
#include <rtems/magia/magia_api.h>   /* MAGIA_OMP_SHARED */

/* Generated at build time from the MAGIA ELF by gen_magia_omp_entries.py */
#include "magia_omp_entries.h"

const char rtems_test_name[] = "OMP GESUMMV DMA";

/* MAGIA ELF embedded in the image by magia_elf.c (.incbin) */
extern const unsigned char magia_elf[];
extern const size_t magia_elf_size;

// ===========================================================================
// PART 1 - host offloading table (see test_omp_offload/init.c, PART 1).
// One "#pragma omp target" in kernel_1() and one in gesummv() (gesummv_dma.h):
// MAGIA_OMP_KERNEL_1_0 and MAGIA_OMP_GESUMMV_0. The host table lists
// kernel_1 first, then gesummv: K_INIT and K_GESUMMV are their indexes.
// ===========================================================================

#if defined( MAGIA_OMP_KERNEL_1_COUNT ) && MAGIA_OMP_KERNEL_1_COUNT == 1 && \
    defined( MAGIA_OMP_GESUMMV_COUNT ) && MAGIA_OMP_GESUMMV_COUNT == 1
#define REGIONS_IN_ELF 2
#define REGION_NAMES   { MAGIA_OMP_KERNEL_1_0, MAGIA_OMP_GESUMMV_0 }
#else
/* a note, not a #warning: RTEMS builds with -Werror */
#pragma message "MAGIA ELF without the kernel_1() / gesummv() target regions: test_omp_gesummv_dma will fail at run time"
#define REGIONS_IN_ELF 0
#define REGION_NAMES   { "<missing kernel_1() target region>", \
                         "<missing gesummv() target region>" }
#endif

enum { K_INIT, K_GESUMMV, K_USED };

static const char *const region_names[] = REGION_NAMES;
_Static_assert( sizeof( region_names ) / sizeof( region_names[ 0 ] ) == K_USED,
                "one name per region used by the test" );

static char region_ids[ K_USED ];
static struct __tgt_offload_entry host_entries[ K_USED ];

static void build_host_entries( void )
{
  for ( size_t i = 0; i < K_USED; i++ ) {
    host_entries[ i ].addr = &region_ids[ i ];
    host_entries[ i ].name = (char *) region_names[ i ];
    host_entries[ i ].size = 0;       /* function entry */
    host_entries[ i ].flags = 0;
    host_entries[ i ].reserved = 0;
  }
}

// ===========================================================================
// PART 2 - the "host program": main.c, run on both devices. The
// __tgt_rtl_* calls are the ones libomptarget would make for the #pragma of
// kernels_gesummv_dma.c / gesummv_dma.h; only the plugin behaves differently:
//   MAGIADEV_MEMCPY  (device(1) as in the HERO apps): A, B, x, y and out are
//                    copied to / from the L2 heap (HERO: hero_dev_l3_malloc
//                    + memcpy);
//   MAGIADEV_SHMMEM  zero copy: A, B, x, y, out and the mapped scalars are
//                    the host variables themselves, in .omp_offloaded_buffer_L2.
// ===========================================================================

// Devices used by the test, initialized and loaded in this order, released
// in reverse order (the last deinit sends the STOP)
static const int32_t devices[] = { MAGIADEV_MEMCPY, MAGIADEV_SHMMEM };
#define DEVICES_USED ( sizeof( devices ) / sizeof( devices[ 0 ] ) )

static struct __tgt_target_table *table;

#define ENTRY(k) (table->EntriesBegin[(k)].addr)

#define HEIGHT    16        /* main.c default */
#define WIDTH     HEIGHT
#define ALPHA     1.0f      /* main.c defaults */
#define BETA      1.0f
#define OUT_UNSET ( -1.0f ) /* out is pre-filled to detect missing writes */

/* Inputs and host result (main.c: A_test, B_test, x_test, y_test, out_test) */
static float A_ref[ HEIGHT * WIDTH ], B_ref[ HEIGHT * WIDTH ];
static float x_ref[ WIDTH ], y_ref[ WIDTH ], out_ref[ HEIGHT ];

/*
 * Host buffers of each device: A, B, x, y and one out per gesummv offload,
 * plus the mapped scalars of the region. MEMCPY: any host memory. SHMMEM:
 * .omp_offloaded_buffer_L2 (NOLOAD, initialized in code).
 */
struct gesummv_scalars {  /* map(to: n_, d_, out_, A_, B_, x_, y_) */
  uint32_t out, A, B, x, y;
  int32_t n, d;
};

struct gesummv_buffers {
  float *A, *B, *x, *y;
  float *out[ 2 ];        /* cold, hot */
  struct gesummv_scalars *s;
};

static float mc_A[ HEIGHT * WIDTH ], mc_B[ HEIGHT * WIDTH ];
static float mc_x[ WIDTH ], mc_y[ WIDTH ], mc_out[ 2 ][ HEIGHT ];
static struct gesummv_scalars mc_s;

static float shm_A[ HEIGHT * WIDTH ] MAGIA_OMP_SHARED;
static float shm_B[ HEIGHT * WIDTH ] MAGIA_OMP_SHARED;
static float shm_x[ WIDTH ] MAGIA_OMP_SHARED;
static float shm_y[ WIDTH ] MAGIA_OMP_SHARED;
static float shm_out[ 2 ][ HEIGHT ] MAGIA_OMP_SHARED;
static struct gesummv_scalars shm_s MAGIA_OMP_SHARED;

/* firstprivate float: the argument is the value itself, as a 32-bit word */
static void *float_arg( float f )
{
  uint32_t bits;

  memcpy( &bits, &f, sizeof bits );
  return (void *) (uintptr_t) bits;
}

/*
 * #pragma omp target device(dev) map(to: n_, d_, out_, A_, B_, x_, y_)
 * The kernel arguments follow the order in which the region uses the
 * variables (NOT the order of the map clause), as in test_gesummv_dma.c:
 *   out_, A_, B_, x_, y_ : map(to) -> target address of the scalar
 *   alpha_, beta_        : implicitly firstprivate -> value (float bits)
 *   n_, d_               : map(to) -> target address of the scalar
 * Each mapped scalar gets its target copy (MEMCPY) or is used in place
 * (SHMMEM). The kernel receives A, B, x, y and out as L2 addresses.
 */
static int offload_gesummv( int32_t dev, struct gesummv_scalars *s, float alpha, float beta )
{
  enum { NARGS = 9 };
  /* NULL: firstprivate, not mapped */
  void *hst[ NARGS ] = { &s->out, &s->A, &s->B, &s->x, &s->y, NULL, NULL, &s->n, &s->d };
  const int64_t size[ NARGS ] = { sizeof s->out, sizeof s->A, sizeof s->B, sizeof s->x,
                                  sizeof s->y, 0, 0, sizeof s->n, sizeof s->d };
  void *ptrs[ NARGS ];
  ptrdiff_t offs[ NARGS ] = { 0 };

  for ( int i = 0; i < NARGS; i++ ) {
    if ( hst[ i ] == NULL )
      continue;
    ptrs[ i ] = __tgt_rtl_data_alloc( dev, size[ i ], hst[ i ], TARGET_ALLOC_DEFAULT );
    if ( ptrs[ i ] == NULL ||
         __tgt_rtl_data_submit( dev, ptrs[ i ], hst[ i ], size[ i ] ) )
      return -1;
  }
  ptrs[ 5 ] = float_arg( alpha );
  ptrs[ 6 ] = float_arg( beta );
  if ( __tgt_rtl_run_target_region( dev, ENTRY( K_GESUMMV ), ptrs, offs, NARGS ) )
    return -1;
  for ( int i = 0; i < NARGS; i++ ) {     /* "to": nothing to copy back */
    if ( hst[ i ] != NULL && __tgt_rtl_data_delete( dev, ptrs[ i ] ) )
      return -1;
  }
  return 0;
}

static int verify( const char *name, const float *out )
{
  for ( int i = 0; i < HEIGHT; i++ ) {
    if ( out[ i ] != out_ref[ i ] ) {
      printf( "[host] FAIL %s: row %d (%d != %d)\n", name, i, (int) out_ref[ i ], (int) out[ i ] );
      return -1;
    }
  }
  printf( "[host] %s: %d rows OK\n", name, HEIGHT );
  return 0;
}

/*
 * main.c on one device: kernel_1, then A, B, x, y and the two out are mapped
 * as libomptarget would do for a "target data map(to: A, B, x, y)
 * map(tofrom: out)" around each region; the kernel gets their target
 * addresses as values.
 */
static int run_gesummv( int32_t dev, const char *dev_name, const struct gesummv_buffers *b )
{
  static const char *const phase[ 2 ] = { "cold", "hot" };
  const int64_t msize = HEIGHT * WIDTH * sizeof( float );
  const int64_t vsize = WIDTH * sizeof( float );
  const int64_t osize = HEIGHT * sizeof( float );
  const bool zero_copy = ( dev == MAGIADEV_SHMMEM );
  void *A_dev, *B_dev, *x_dev, *y_dev, *out_dev[ 2 ];
  char name[ 32 ];

  printf( "[host] --- %s ---\n", dev_name );

  /* Init Hero OpenMP runtime: kernel_1() */
  if ( __tgt_rtl_run_target_region( dev, ENTRY( K_INIT ), NULL, NULL, 0 ) ) {
    printf( "[host] FAIL: %s: kernel_1 offload\n", dev_name );
    return -1;
  }
  printf( "[host] %s kernel_1: done\n", dev_name );

  for ( int i = 0; i < HEIGHT * WIDTH; i++ ) {
    b->A[ i ] = A_ref[ i ];
    b->B[ i ] = B_ref[ i ];
  }
  for ( int j = 0; j < WIDTH; j++ ) {
    b->x[ j ] = x_ref[ j ];
    b->y[ j ] = y_ref[ j ];
  }
  for ( int k = 0; k < 2; k++ )
    for ( int i = 0; i < HEIGHT; i++ )
      b->out[ k ][ i ] = OUT_UNSET;

  A_dev = __tgt_rtl_data_alloc( dev, msize, b->A, TARGET_ALLOC_DEFAULT );
  B_dev = __tgt_rtl_data_alloc( dev, msize, b->B, TARGET_ALLOC_DEFAULT );
  x_dev = __tgt_rtl_data_alloc( dev, vsize, b->x, TARGET_ALLOC_DEFAULT );
  y_dev = __tgt_rtl_data_alloc( dev, vsize, b->y, TARGET_ALLOC_DEFAULT );
  out_dev[ 0 ] = __tgt_rtl_data_alloc( dev, osize, b->out[ 0 ], TARGET_ALLOC_DEFAULT );
  out_dev[ 1 ] = __tgt_rtl_data_alloc( dev, osize, b->out[ 1 ], TARGET_ALLOC_DEFAULT );
  if ( A_dev == NULL || B_dev == NULL || x_dev == NULL || y_dev == NULL ||
       out_dev[ 0 ] == NULL || out_dev[ 1 ] == NULL ||
       __tgt_rtl_data_submit( dev, A_dev, b->A, msize ) ||
       __tgt_rtl_data_submit( dev, B_dev, b->B, msize ) ||
       __tgt_rtl_data_submit( dev, x_dev, b->x, vsize ) ||
       __tgt_rtl_data_submit( dev, y_dev, b->y, vsize ) ||
       __tgt_rtl_data_submit( dev, out_dev[ 0 ], b->out[ 0 ], osize ) ||
       __tgt_rtl_data_submit( dev, out_dev[ 1 ], b->out[ 1 ], osize ) ) {
    printf( "[host] FAIL: %s: allocation or copy of A / B / x / y / out\n", dev_name );
    return -1;
  }
  printf( "[host] %s: A at %p, B at %p, x at %p, y at %p, out at %p and %p, %dx%d\n",
          dev_name, A_dev, B_dev, x_dev, y_dev, out_dev[ 0 ], out_dev[ 1 ], HEIGHT, WIDTH );

  /* SHMMEM must give back the host buffers, MEMCPY its own L2 copies */
  if ( zero_copy != ( A_dev == (void *) b->A && B_dev == (void *) b->B &&
                      x_dev == (void *) b->x && y_dev == (void *) b->y &&
                      out_dev[ 0 ] == (void *) b->out[ 0 ] &&
                      out_dev[ 1 ] == (void *) b->out[ 1 ] ) ) {
    printf( "[host] FAIL: %s: target pointers %s the host ones\n", dev_name,
            zero_copy ? "differ from" : "equal to" );
    return -1;
  }

  for ( int r = 0; r < 2; r++ ) {
    /* Offload 1 pre-heats the instruction caches, offload 2 is measured */
    b->s->out = (uint32_t) (uintptr_t) out_dev[ r ];
    b->s->A = (uint32_t) (uintptr_t) A_dev;
    b->s->B = (uint32_t) (uintptr_t) B_dev;
    b->s->x = (uint32_t) (uintptr_t) x_dev;
    b->s->y = (uint32_t) (uintptr_t) y_dev;
    b->s->n = WIDTH;
    b->s->d = HEIGHT;
    snprintf( name, sizeof name, "%s gesummv %s", dev_name, phase[ r ] );
    if ( offload_gesummv( dev, b->s, ALPHA, BETA ) ) {
      printf( "[host] FAIL: %s offload\n", name );
      return -1;
    }
    /* "from" part of tofrom: out back into the host buffer (no copy on SHMMEM) */
    if ( __tgt_rtl_data_retrieve( dev, b->out[ r ], out_dev[ r ], osize ) ||
         verify( name, b->out[ r ] ) )
      return -1;
  }

  if ( __tgt_rtl_data_delete( dev, A_dev ) ||
       __tgt_rtl_data_delete( dev, B_dev ) ||
       __tgt_rtl_data_delete( dev, x_dev ) ||
       __tgt_rtl_data_delete( dev, y_dev ) ||
       __tgt_rtl_data_delete( dev, out_dev[ 0 ] ) ||
       __tgt_rtl_data_delete( dev, out_dev[ 1 ] ) )
    return -1;
  return 0;
}

static int regions( void )
{
  static const struct gesummv_buffers mc = {
    mc_A, mc_B, mc_x, mc_y, { mc_out[ 0 ], mc_out[ 1 ] }, &mc_s
  };
  static const struct gesummv_buffers shm = {
    shm_A, shm_B, shm_x, shm_y, { shm_out[ 0 ], shm_out[ 1 ] }, &shm_s
  };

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

  if ( run_gesummv( MAGIADEV_MEMCPY, "MEMCPY", &mc ) ||
       run_gesummv( MAGIADEV_SHMMEM, "SHMMEM", &shm ) )
    return -1;
  return 0;
}

static rtems_task Init( rtems_task_argument ignored )
{
  int errors = 0;
  size_t initialized = 0;
  struct __tgt_device_image image = {
    (void *) magia_elf, (void *) ( magia_elf + magia_elf_size ),
    host_entries, host_entries + K_USED
  };

  (void) ignored;

  TEST_BEGIN();

  build_host_entries();

  if ( REGIONS_IN_ELF != K_USED ) {
    /* no TEST_END(): "*** END OF TEST" means success for the RTEMS tester */
    printf( "[host] FAIL: the MAGIA ELF lacks the kernel_1() / gesummv() "
            "target regions (is it test_omp_gesummv_dma?)\n" );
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
